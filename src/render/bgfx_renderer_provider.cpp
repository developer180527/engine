// ── bgfx_renderer_provider — the bgfx renderer behind the contract (WO-099) ──
//
// `forward-bgfx` as an EngRendererProvider. The contract's rules are
// renderer_provider_kit.h's, shared with every renderer; this file is what
// bgfx does with them.
//
// Slice 1 (what is here): it owns the bgfx renderer (render/renderer.h) on a
// device made with no window, with registries and a world of its own, so the
// runtime's renderer is untouched. Each surface has its own bgfx target: an
// RGBA8 texture holding sRGB-encoded colour for offscreen surfaces, a bgfx
// frame buffer on the platform window for window surfaces. A view clears its
// surface (or its viewport) to the view's clear colour, encoded; `capture`
// reads a surface back as the bgfx renderer reads its views (a blit, then
// bgfx::read, a few frames later). What it does not draw yet: the scene. The
// forward passes into each surface's target come with slice 2, the world read
// through the C API; assets acquired as bytes with slice 3 (WO-099's log).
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
#include "render/asset_registry.h"
#include "render/material_registry.h"
#include "render/renderer.h"
#include "render/renderer_provider_kit.h"
#include "render/texture_registry.h"

namespace {

// Views past the bgfx renderer's own (0 to its capture view, under 200): the
// editor's ImGui, which starts at 200, never runs behind the contract. One
// per view of a frame; the last is the captures' copies.
constexpr bgfx::ViewId kFirstSurfaceView = 200;
constexpr bgfx::ViewId kCaptureView = 254;
constexpr uint32_t kMaxViews = kCaptureView - kFirstSurfaceView;

bool g_live = false;   // one bgfx device per process

uint8_t encode(float linear) {
    const float c = linear <= 0.0f ? 0.0f : linear >= 1.0f ? 1.0f : linear;
    const float s = c <= 0.0031308f ? c * 12.92f : 1.055f * std::pow(c, 1.0f / 2.4f) - 0.055f;
    return uint8_t(std::lround(s * 255.0f));
}

struct Target {
    bgfx::TextureHandle colour = BGFX_INVALID_HANDLE;   // offscreen: RGBA8, sRGB-encoded
    bgfx::FrameBufferHandle fb = BGFX_INVALID_HANDLE;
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

    // Its own, until the scene is read through the C API (slice 2) and the
    // registries filled from acquired bytes (slice 3).
    flecs::world world;
    AssetRegistry assets;
    TextureRegistry textures;
    MaterialRegistry materials;
    SkeletonRegistry skeletons;
    std::unique_ptr<::Renderer> renderer;

    std::unordered_map<EngSurface, Target> targets;
    struct View { EngSurface surface; uint32_t rect[4]; uint32_t clear; bool clears; };
    std::vector<View> frame;           // extract's views, for present
    uint32_t draws = 0;

    ~BgfxProvider() override {
        if (renderer) shutdown();
    }

    EngResult init(const EngRendererCreateDesc&, std::string& why) override {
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
        g_live = true;
        return ENG_OK;
    }

    void shutdown() override {
        for (auto& [id, t] : targets) release(t);
        targets.clear();
        if (renderer) renderer->shutdown();
        renderer.reset();
        g_live = false;
    }

    void release(Target& t) {
        drop(t.fb);
        drop(t.colour);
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
            if (bgfx::getCaps()->supported & BGFX_CAPS_SWAP_CHAIN) t.fb = bgfx::createFrameBuffer(sc);
        } else {
            t.colour = bgfx::createTexture2D(uint16_t(s.width), uint16_t(s.height), false, 1, bgfx::TextureFormat::RGBA8,
                                             BGFX_TEXTURE_RT);
            if (bgfx::isValid(t.colour)) t.fb = bgfx::createFrameBuffer(1, &t.colour, false);
        }
        if (!bgfx::isValid(t.fb)) {
            release(t);
            return fail(ENG_ERROR_OUT_OF_MEMORY, "create_surface: bgfx made no %ux%u %s target", s.width, s.height,
                        rendererkit::kindName(s.kind));
        }
        return ENG_OK;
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
        frame.clear();
        for (uint32_t i = 0; i < f.view_count; ++i) {
            const EngRenderView& v = f.views[i];
            const Target& t = targets.at(v.surface);
            View out{};
            out.surface = v.surface;
            const bool whole = !v.viewport[0] && !v.viewport[1] && !v.viewport[2] && !v.viewport[3];
            out.rect[0] = whole ? 0 : v.viewport[0];
            out.rect[1] = whole ? 0 : v.viewport[1];
            out.rect[2] = whole ? t.w : v.viewport[2];
            out.rect[3] = whole ? t.h : v.viewport[3];
            out.clears = (v.flags & ENG_VIEW_F_CLEAR) != 0;
            const float a = v.clear_color[3] <= 0.0f ? 0.0f : v.clear_color[3] >= 1.0f ? 1.0f : v.clear_color[3];
            out.clear = uint32_t(encode(v.clear_color[0])) << 24 | uint32_t(encode(v.clear_color[1])) << 16 |
                        uint32_t(encode(v.clear_color[2])) << 8 | uint32_t(std::lround(a * 255.0f));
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
            const bgfx::ViewId id = bgfx::ViewId(kFirstSurfaceView + i);
            bgfx::setViewFrameBuffer(id, t.fb);
            bgfx::setViewRect(id, uint16_t(v.rect[0]), uint16_t(v.rect[1]), uint16_t(std::min(v.rect[2], t.w)),
                              uint16_t(std::min(v.rect[3], t.h)));
            bgfx::setViewClear(id, v.clears ? BGFX_CLEAR_COLOR : BGFX_CLEAR_NONE, v.clear);
            bgfx::touch(id);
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
    from.init(t.colour);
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
