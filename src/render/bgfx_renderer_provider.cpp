// ── bgfx_renderer_provider — the bgfx renderer behind the contract (WO-099) ──
//
// `forward-bgfx` as an EngRendererProvider. The contract's rules are
// renderer_provider_kit.h's, shared with every renderer; this file is what
// bgfx does with them.
//
// What is here (slices 1 and 2): it owns the bgfx renderer (render/renderer.h)
// on a device made with no window, with registries and a world of its own, so
// the runtime's renderer is untouched. Each surface has its own targets
// (Renderer::SurfaceTarget): an HDR half the forward pipeline draws into and
// a display half the output pass encodes into, an RGBA8 texture or, on a
// window, a bgfx swap chain. Each view of a packet is drawn there through the
// bgfx renderer's own passes: its view matrix, a projection from its lens in
// bgfx's depth convention, its clear, its viewport, its exposure and tone
// mapper. `capture` reads a surface's display half back as the bgfx renderer
// reads its views (a blit, then bgfx::read, a few frames later).
//
// The world it draws is the engine's, read through the C API at each extract
// (mirror()) into its own: Transforms with their parents, Lights, and
// MeshRenderers whose mesh it has. It has the built-in meshes, its own,
// matched to the engine's by engGetPrimitiveMesh. A loaded mesh, a material
// override and a view's grade_lut are assets drawn only from bytes it
// acquires (slice 3); until then they are drawn without, as a missing asset is.
//
// bgfx is one device per process: one forward-bgfx renderer at a time, and
// none while the runtime's own bgfx renderer runs. A second create is refused
// by name.
#include "render/bgfx_renderer_provider.h"

#include <bgfx/bgfx.h>
#include <flecs.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <memory>
#include <unordered_map>
#include <vector>

#include "animation/skeleton_registry.h"
#include "components/light.h"
#include "components/mesh_renderer.h"
#include "core/transform.h"
#include "eng/eng_components.h"
#include "eng/eng_world.h"
#include "render/asset_registry.h"
#include "render/primitive_library.h"
#include "render/gpu_bgfx.h"   // toBgfx / fromBgfx: this is the bgfx renderer's own file
#include "render/material_registry.h"
#include "render/renderer.h"
#include "render/renderer_provider_kit.h"
#include "render/texture_registry.h"
#include "render/view_math.h"

namespace {

// bgfx runs views in id order. A packet's view i draws on pipeline view
// kFirstPipelineView + i (past the bgfx renderer's reserved 0 to 4; its
// shadow pass is view 0, shared) and is encoded on kFirstOutputView + i,
// after every view's passes. The editor's ImGui, which starts at 200, never
// runs behind the contract. Then the captures' copies.
constexpr uint32_t kMaxViews = 32;
constexpr bgfx::ViewId kFirstPipelineView = 5;
constexpr bgfx::ViewId kFirstOutputView = 200;
constexpr bgfx::ViewId kCaptureView = 254;
static_assert(kFirstPipelineView + kMaxViews < RenderContext::kFirstOutputView, "pipeline views stay under 190");
static_assert(kFirstOutputView + kMaxViews < kCaptureView, "every encode before the captures");

bool g_live = false;   // one bgfx device per process

struct Target {
    ::Renderer::SurfaceTarget t;
    bgfx::FrameBufferHandle swapChain = BGFX_INVALID_HANDLE;   // a window's, ours
    bool window = false;
    uint32_t w = 0, h = 0;
    uint64_t presented = 0;            // frames presented with a view drawn into it
    // The read-back: a copy of the colour into a CPU-readable texture.
    bgfx::TextureHandle readTex = BGFX_INVALID_HANDLE;
    std::vector<uint8_t> pixels;
    uint32_t readW = 0, readH = 0;
    uint32_t readyFrame = 0;
    uint64_t readOf = 0;               // `presented` when it was copied
    bool pending = false, have = false;
};

void drop(bgfx::TextureHandle& t) {
    if (bgfx::isValid(t)) bgfx::destroy(t);
    t = BGFX_INVALID_HANDLE;
}
void drop(bgfx::FrameBufferHandle& f) {
    if (bgfx::isValid(f)) bgfx::destroy(f);
    f = BGFX_INVALID_HANDLE;
}

struct BgfxProvider final : rendererkit::Renderer {
    static constexpr const char* kName = "forward-bgfx";
    static constexpr EngRendererCaps kCaps = ENG_RENDERER_CAP_WINDOW | ENG_RENDERER_CAP_HEADLESS;
    static constexpr const char* const* kProfiles = nullptr;   // it acquires nothing yet (slice 3)
    static constexpr uint32_t kProfileCount = 0;

    // Its own world, the engine's mirrored into it through the C API at each
    // extract (mirror()), and its own registries: the built-in meshes now,
    // the rest from acquired bytes (slice 3).
    flecs::world world;
    AssetRegistry assets;
    TextureRegistry textures;
    MaterialRegistry materials;
    SkeletonRegistry skeletons;
    std::unique_ptr<::Renderer> renderer;
    PrimitiveLibrary primitives;

    // ── The engine's world, read ──
    EngWorld* engWorld = nullptr;
    EngComponent cTransform = 0, cMesh = 0, cLight = 0;
    EngQuery qTransform = 0, qMesh = 0, qLight = 0;
    std::unordered_map<uint32_t, MeshHandle> meshes;   // the engine's mesh id: ours
    struct Mirrored { flecs::entity e; EngEntity parent = 0; uint64_t seen = 0; bool mesh = false, light = false; };
    std::unordered_map<EngEntity, Mirrored> mirrored;
    uint64_t pass = 0;

    std::unordered_map<EngSurface, Target> targets;
    struct View { EngSurface surface; ::Renderer::SurfaceView v; };
    std::vector<View> frame;           // extract's views, for present
    uint32_t draws = 0;

    ~BgfxProvider() override {
        if (renderer) shutdown();
    }

    EngResult init(const EngRendererCreateDesc& desc, std::string& why) override {
        if (g_live) {
            why = "a forward-bgfx renderer is already alive: bgfx is one device per process";
            return ENG_ERROR_REFUSED;
        }
        renderer = std::make_unique<::Renderer>();
        renderer->setOffscreen(true);
        if (!renderer->init(nullptr, 64, 64, world, assets, textures, materials, skeletons)) {
            why = "no bgfx device: " + renderer->initError();
            renderer.reset();
            return ENG_ERROR_UNSUPPORTED;
        }
        primitives.init(assets);
        engWorld = desc.world;
        g_live = true;
        return ENG_OK;
    }

    // The queries and the built-in meshes' ids, made at the first extract (the
    // world is read during extract only). False: the world has no Transform.
    bool readyToRead() {
        if (qTransform) return true;
        cTransform = engFindComponent(engWorld, "core.Transform");
        cMesh = engFindComponent(engWorld, "core.MeshRenderer");
        cLight = engFindComponent(engWorld, "core.Light");
        if (!cTransform) return false;
        auto query = [&](EngComponent second, uint32_t size, EngQuery& out) {
            const EngQueryTerm terms[2] = {{cTransform, ENG_ACCESS_READ, uint32_t(sizeof(EngTransform)), 0},
                                           {second, ENG_ACCESS_READ, size, 0}};
            const EngQueryDesc d{uint32_t(sizeof d), second ? 2u : 1u, terms};
            if (engCreateQuery(engWorld, &d, &out) != ENG_OK) out = 0;
        };
        query(0, 0, qTransform);
        if (cMesh) query(cMesh, uint32_t(sizeof(EngMeshRenderer)), qMesh);
        if (cLight) query(cLight, uint32_t(sizeof(EngLight)), qLight);
        const struct { EngPrimitive p; MeshHandle h; } prims[] = {
            {ENG_PRIMITIVE_CUBE, primitives.cube()},
            {ENG_PRIMITIVE_PLANE, primitives.plane()},
            {ENG_PRIMITIVE_SPHERE, primitives.sphere()}};
        for (const auto& pr : prims) {
            uint32_t id = 0;
            if (engGetPrimitiveMesh(engWorld, pr.p, &id) == ENG_OK && id) meshes[id] = pr.h;
        }
        return qTransform != 0;
    }

    template <class F> void each(EngQuery q, F&& f) {
        if (!q) return;
        EngQueryIter* it = nullptr;
        if (engQueryBegin(engWorld, q, &it) != ENG_OK) return;
        EngQueryBatch b{};
        b.struct_size = sizeof b;
        while (engQueryNext(it, &b))
            for (uint32_t i = 0; i < b.count; ++i) f(b.entities[i], b.columns, i);
        engQueryEnd(it);
    }

    // The engine's world into ours: every entity with a Transform, its parent,
    // its MeshRenderer (a mesh we have; slice 3 brings the rest) and its Light.
    // All of it each extract, for now: the change streams that make it cost
    // only what changed come with the runtime on the table (slice 4).
    void mirror() {
        if (!engWorld || !readyToRead()) return;
        ++pass;
        each(qTransform, [&](EngEntity id, void* const* cols, uint32_t i) {
            const EngTransform& et = static_cast<const EngTransform*>(cols[0])[i];
            Mirrored& m = mirrored[id];
            if (!m.e.is_alive()) m.e = world.entity();
            m.seen = pass;
            Transform t;
            t.position = {et.position.x, et.position.y, et.position.z};
            t.rotation = {et.rotation.x, et.rotation.y, et.rotation.z, et.rotation.w};
            t.scale = {et.scale.x, et.scale.y, et.scale.z};
            m.e.set<Transform>(t);
            const EngEntity parent = engGetEntityParent(engWorld, id);
            if (parent != m.parent) {
                if (m.parent) m.e.remove(flecs::ChildOf, flecs::Wildcard);
                m.parent = parent;
            }
        });
        // Parents after every entity exists; one without a Transform is not mirrored.
        for (auto& [id, m] : mirrored) {
            if (m.seen != pass || !m.parent) continue;
            auto p = mirrored.find(m.parent);
            if (p != mirrored.end() && p->second.seen == pass) {
                if (!m.e.has(flecs::ChildOf, p->second.e)) m.e.child_of(p->second.e);
            } else if (m.e.has(flecs::ChildOf, flecs::Wildcard)) {
                m.e.remove(flecs::ChildOf, flecs::Wildcard);
            }
        }
        for (auto& [id, m] : mirrored) m.mesh = m.light = false;
        each(qMesh, [&](EngEntity id, void* const* cols, uint32_t i) {
            const EngMeshRenderer& emr = static_cast<const EngMeshRenderer*>(cols[1])[i];
            auto m = mirrored.find(id);
            auto mesh = meshes.find(emr.mesh);
            if (m == mirrored.end() || mesh == meshes.end()) return;   // not ours yet: drawn without it
            MeshRenderer mr;
            mr.mesh = mesh->second;   // its override is a material we have not acquired (slice 3)
            m->second.e.set<MeshRenderer>(mr);
            m->second.mesh = true;
        });
        each(qLight, [&](EngEntity id, void* const* cols, uint32_t i) {
            const EngLight& el = static_cast<const EngLight*>(cols[1])[i];
            auto m = mirrored.find(id);
            if (m == mirrored.end()) return;
            Light l;
            l.type = LightType(el.type);
            l.color = {el.color.x, el.color.y, el.color.z};
            l.intensity = el.intensity;
            l.range = el.range;
            l.spotInner = el.spot_inner_degrees;
            l.spotOuter = el.spot_outer_degrees;
            l.castShadows = el.cast_shadows != 0;
            l.useTemperature = el.use_temperature != 0;
            l.temperatureK = el.temperature_kelvin;
            m->second.e.set<Light>(l);
            m->second.light = true;
        });
        for (auto it = mirrored.begin(); it != mirrored.end();) {
            Mirrored& m = it->second;
            if (m.seen != pass) {
                if (m.e.is_alive()) m.e.destruct();
                it = mirrored.erase(it);
                continue;
            }
            if (!m.mesh && m.e.has<MeshRenderer>()) m.e.remove<MeshRenderer>();
            if (!m.light && m.e.has<Light>()) m.e.remove<Light>();
            ++it;
        }
    }

    void shutdown() override {
        if (engWorld) {
            for (EngQuery q : {qTransform, qMesh, qLight})
                if (q) engDestroyQuery(engWorld, q);
            qTransform = qMesh = qLight = 0;
        }
        mirrored.clear();
        meshes.clear();
        for (auto& [id, t] : targets) release(t);
        targets.clear();
        // The registries' GPU objects before the device, as the runtime does.
        skeletons.clear();
        materials.clear();
        textures.clear();
        assets.clear();
        if (renderer) renderer->shutdown();
        renderer.reset();
        g_live = false;
    }

    void release(Target& t) {
        renderer->destroySurfaceTarget(t.t);
        drop(t.swapChain);
        drop(t.readTex);
    }

    EngResult make(const rendererkit::Surface& s, Target& t) {
        t.w = s.width;
        t.h = s.height;
        t.window = s.kind == ENG_SURFACE_WINDOW;
        if (t.window) {
            // A swap chain of bgfx's own on the window (BGFX_CAPS_SWAP_CHAIN).
            bgfx::SwapChain sc;
            sc.nwh = s.nativeWindow;
            sc.ndt = s.nativeDisplay;
            sc.width = s.width;
            sc.height = s.height;
            if (bgfx::getCaps()->supported & BGFX_CAPS_SWAP_CHAIN) t.swapChain = bgfx::createFrameBuffer(sc);
        }
        // The targets themselves are made when a view first draws into it
        // (ensure): a surface nothing draws costs nothing.
        if (t.window && !bgfx::isValid(t.swapChain)) {
            release(t);
            return fail(ENG_ERROR_OUT_OF_MEMORY, "create_surface: bgfx made no %ux%u %s target", s.width, s.height,
                        rendererkit::kindName(s.kind));
        }
        return ENG_OK;
    }

    // The surface's targets, made on its first view; false: skipped this frame.
    bool ensure(Target& t) {
        if (t.t.hdrFB.valid()) return true;
        return renderer->makeSurfaceTarget(uint16_t(t.w), uint16_t(t.h), gpu::fromBgfx(t.swapChain), t.t);
    }

    EngResult surfaceMade(EngSurface id, const rendererkit::Surface& s) override {
        if (s.width > 0xffff || s.height > 0xffff)
            return fail(ENG_ERROR_INVALID_ARGUMENT, "create_surface: %ux%u is past bgfx's 65535 a side", s.width, s.height);
        Target t;
        if (EngResult e = make(s, t)) return e;
        targets[id] = std::move(t);
        return ENG_OK;
    }

    EngResult surfaceResized(EngSurface id, const rendererkit::Surface& s) override {
        if (s.width > 0xffff || s.height > 0xffff)
            return fail(ENG_ERROR_INVALID_ARGUMENT, "resize_surface: %ux%u is past bgfx's 65535 a side", s.width, s.height);
        Target& t = targets[id];
        // bgfx keeps a handle alive for a frame already submitted with it.
        release(t);
        const uint64_t presented = t.presented;
        t = Target{};
        t.presented = presented;
        return make(s, t);
    }

    void surfaceGone(EngSurface id) override {
        auto it = targets.find(id);
        if (it == targets.end()) return;
        release(it->second);
        targets.erase(it);
    }

    EngResult extracted(const EngFramePacket& f) override {
        if (f.view_count > kMaxViews)
            return fail(ENG_ERROR_INVALID_ARGUMENT, "extract: %u views, and forward-bgfx draws at most %u a frame",
                        f.view_count, kMaxViews);
        mirror();
        frame.clear();
        const bool homogeneous = renderer->homogeneousDepth();
        for (uint32_t i = 0; i < f.view_count; ++i) {
            const EngRenderView& v = f.views[i];
            const Target& t = targets.at(v.surface);
            View out{};
            out.surface = v.surface;
            ::Renderer::SurfaceView& sv = out.v;
            const bool whole = !v.viewport[0] && !v.viewport[1] && !v.viewport[2] && !v.viewport[3];
            sv.x = uint16_t(whole ? 0 : v.viewport[0]);
            sv.y = uint16_t(whole ? 0 : v.viewport[1]);
            sv.w = uint16_t(whole ? t.w : v.viewport[2]);
            sv.h = uint16_t(whole ? t.h : v.viewport[3]);
            std::memcpy(sv.view, v.view, sizeof sv.view);
            // The renderer builds its own projection from the lens, in its own
            // depth convention (the contract's rule): bgfx's, from its caps.
            const float aspect = float(sv.w) / float(sv.h);
            if (v.projection == ENG_PROJECTION_ORTHOGRAPHIC) {
                const float hh = v.ortho_height * 0.5f, hw = hh * aspect;
                viewmath::orthographic(sv.proj, -hw, hw, -hh, hh, v.near_plane, v.far_plane, homogeneous);
            } else {
                viewmath::perspective(sv.proj, v.fov_y_degrees, aspect, v.near_plane, v.far_plane, homogeneous);
            }
            std::memcpy(sv.clear, v.clear_color, sizeof sv.clear);
            sv.clears = (v.flags & ENG_VIEW_F_CLEAR) != 0;
            sv.display.exposure = v.exposure;
            sv.display.toneMapper = v.tone_mapper == ENG_TONE_MAPPER_NONE ? display::ToneMapper::None
                                                                           : display::ToneMapper::PbrNeutral;
            frame.push_back(out);
        }
        return ENG_OK;
    }

    EngResult presented(EngPresentInfo& info) override {
        draws = 0;
        bool window = false;
        std::vector<EngSurface> drawn;
        for (size_t i = 0; i < frame.size(); ++i) {
            const View& v = frame[i];
            auto it = targets.find(v.surface);
            if (it == targets.end()) continue;   // destroyed since extract: drawn without it
            Target& t = it->second;
            // A surface resized since extract: the view's rect clipped to it.
            ::Renderer::SurfaceView sv = v.v;
            if (sv.x >= t.w || sv.y >= t.h || !ensure(t)) continue;
            sv.w = uint16_t(std::min<uint32_t>(sv.w, t.w - sv.x));
            sv.h = uint16_t(std::min<uint32_t>(sv.h, t.h - sv.y));
            renderer->renderToSurface(sv, world, t.t, bgfx::ViewId(kFirstPipelineView + i),
                                      bgfx::ViewId(kFirstOutputView + i));
            window = window || t.window;
            if (std::find(drawn.begin(), drawn.end(), v.surface) == drawn.end()) drawn.push_back(v.surface);
        }
        draws = uint32_t(frame.size());
        frame.clear();
        for (EngSurface s : drawn) ++targets[s].presented;
        renderer->frame();   // bgfx::frame, as the bgfx renderer presents
        info.presented = window ? ENG_TRUE : ENG_FALSE;
        return ENG_OK;
    }

    EngResult readPixels(EngSurface s, void* rgba8, uint64_t* size);
    const void* part(const char* name, uint32_t version) override;
};

EngResult BgfxProvider::readPixels(EngSurface s, void* rgba8, uint64_t* size) {
    if (!size) return fail(ENG_ERROR_INVALID_ARGUMENT, "capture.read_pixels: size is NULL");
    auto it = targets.find(s);
    if (it == targets.end())
        return fail(s ? ENG_ERROR_STALE_HANDLE : ENG_ERROR_INVALID_ARGUMENT, "capture.read_pixels: surface %u is not alive", s);
    Target& t = it->second;
    const uint64_t need = uint64_t(t.w) * t.h * 4u;
    if (!rgba8 || *size < need) {
        *size = need;
        return fail(ENG_ERROR_BUFFER_TOO_SMALL, "capture.read_pixels: %llu bytes needed", (unsigned long long)need);
    }
    *size = need;
    if (t.window) return fail(ENG_ERROR_UNSUPPORTED, "capture.read_pixels: forward-bgfx reads offscreen surfaces only");
    auto handOver = [&] {
        // OpenGL's textures are stored bottom row first; the contract is top first.
        const bool flip = bgfx::getCaps()->originBottomLeft;
        const size_t row = size_t(t.w) * 4u;
        auto* out = static_cast<uint8_t*>(rgba8);
        for (uint32_t y = 0; y < t.h; ++y)
            std::memcpy(out + size_t(y) * row, t.pixels.data() + size_t(flip ? t.h - 1 - y : y) * row, row);
        return ENG_OK;
    };
    if (t.pending) {
        if (renderer->bgfxFrameNumber() < t.readyFrame) return ENG_NOT_READY;
        t.pending = false;
        t.have = true;
        if (t.readW == t.w && t.readH == t.h) return handOver();
    }
    if (t.have && t.readW == t.w && t.readH == t.h && t.readOf == t.presented) return handOver();
    if (t.presented == 0) return ENG_NOT_READY;   // nothing presented to it yet
    if (t.readW != t.w || t.readH != t.h || !bgfx::isValid(t.readTex)) {
        drop(t.readTex);
        t.readTex = bgfx::createTexture2D(uint16_t(t.w), uint16_t(t.h), false, 1, bgfx::TextureFormat::RGBA8,
                                          BGFX_TEXTURE_BLIT_DST | BGFX_TEXTURE_READ_BACK);
        if (!bgfx::isValid(t.readTex)) return fail(ENG_ERROR_OUT_OF_MEMORY, "capture.read_pixels: no read-back texture");
        t.readW = t.w;
        t.readH = t.h;
        t.pixels.assign(size_t(need), 0);
    }
    bgfx::TextureRegion dst, from, back;
    dst.init(t.readTex);
    from.init(gpu::toBgfx(t.t.colorTex));
    bgfx::blit(kCaptureView, dst, from);
    back.init(t.readTex);
    t.readyFrame = bgfx::read(back, t.pixels.data());
    t.readOf = t.presented;
    t.pending = true;
    t.have = false;
    return ENG_NOT_READY;
}

EngResult capture(void* p, EngSurface s, void* rgba8, uint64_t* size) {
    EngResult e;
    BgfxProvider* r = rendererkit::enter<BgfxProvider>(p, e);
    return r ? r->readPixels(s, rgba8, size) : e;
}

EngResult stats(void* p, EngRendererFrameStats* out) {
    EngResult e;
    BgfxProvider* r = rendererkit::enter<BgfxProvider>(p, e);
    if (!r) return e;
    if (!out || out->struct_size < sizeof(EngRendererFrameStats))
        return r->fail(ENG_ERROR_INVALID_ARGUMENT, "stats.get: out is NULL or its struct_size is too small");
    out->draws = r->draws;
    out->triangles = out->gpu_time_ns = out->gpu_memory_bytes = 0;
    return ENG_OK;
}

const EngRendererCapture kCapture = {(uint32_t)sizeof(EngRendererCapture), 1u, capture};
const EngRendererStats kStats = {(uint32_t)sizeof(EngRendererStats), 1u, stats};

const void* BgfxProvider::part(const char* name, uint32_t version) {
    if (version != 1) return nullptr;
    if (std::strcmp(name, ENG_RENDERER_CAPTURE) == 0) return &kCapture;
    if (std::strcmp(name, ENG_RENDERER_STATS) == 0) return &kStats;
    return nullptr;
}

}  // namespace

extern "C" const EngRendererProvider* engRendererForwardBgfxProvider(void) {
    return rendererkit::table<BgfxProvider>();
}
