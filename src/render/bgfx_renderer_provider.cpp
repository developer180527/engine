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
// mapper. An HDR window (contract 6) is an RGBA16F swap chain in extended
// linear sRGB, its views encoded to it with their headroom. `capture` reads a surface's display half back as the bgfx renderer
// reads its views (a blit, then bgfx::read, a few frames later).
//
// The world it draws is the engine's, copied through the C API at each extract
// (mirror()) into its own by what changed (engSubscribeChanges: the first
// extract copies it whole, a still world costs nothing to read): Transforms
// with their parents, Lights, and MeshRenderers whose mesh it has. It has the built-in meshes, its own,
// matched to the engine's by engGetPrimitiveMesh. A loaded mesh, a material
// override and a view's grade_lut it makes from the bytes it acquires
// (engine-cooked); one still loading is drawn without, as a missing one is.
// A skinned mesh is drawn in the pose the host gives (get_pose), copied each
// extract into a palette of its own. Not yet: cooked LOD levels.
//
// bgfx is one device per process: one forward-bgfx renderer at a time, and
// none while the runtime's own bgfx renderer runs. A second create is refused
// by name.
#include "render/bgfx_renderer_provider.h"
#include "components/change_stream.h"

#include <bgfx/bgfx.h>
#include <flecs.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "animation/skeleton_registry.h"
#include "animation/skin_palette.h"
#include "components/skinned_mesh.h"
#include "components/light.h"
#include "components/mesh_renderer.h"
#include "core/transform.h"
#include "eng/eng_components.h"
#include "eng/eng_world.h"
#include "core/colour.h"
#include "render/asset_registry.h"
#include "core/cube_lut.h"
#include "core/debug_draw.h"
#include "core/logger.h"
#include "render/cooked_upload.h"
#include "render/material.h"
#include "render/primitive_library.h"
#include "render/gpu_bgfx.h"   // toBgfx / fromBgfx: this is the bgfx renderer's own file
#include "render/material_registry.h"
#include "render/renderer.h"
#include "render/renderer_provider_kit.h"
#include "render/texture_registry.h"
#include "render/view_math.h"
#if ENGINE_WITH_GAME_UI
#include "render/ui/libgui_bgfx.h"
#endif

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
// A packet's UI i draws on kFirstUiView + i, over every encode.
constexpr uint32_t kMaxUis = 16;
constexpr bgfx::ViewId kFirstUiView = kFirstOutputView + kMaxViews;
static_assert(kFirstPipelineView + kMaxViews < RenderContext::kFirstOutputView, "pipeline views stay under 190");
static_assert(kFirstUiView + kMaxUis <= kCaptureView, "every encode and UI before the captures");

bool g_live = false;   // one bgfx device per process

#if ENGINE_WITH_GAME_UI
// The packet's UI arrays are libgui's, byte for byte (eng_renderer.h).
static_assert(sizeof(EngUiBatch) == sizeof(LibguiBatch) && offsetof(EngUiBatch, texture_kind) ==
              offsetof(LibguiBatch, texture_kind) && offsetof(EngUiBatch, first) == offsetof(LibguiBatch, first));
static_assert(sizeof(EngUiChunk) == sizeof(LibguiMeshChunk) &&
              offsetof(EngUiChunk, batch_count) == offsetof(LibguiMeshChunk, batch_count));
static_assert(sizeof(EngUiAtlasPage) == sizeof(LibguiAtlasPage) &&
              offsetof(EngUiAtlasPage, size) == offsetof(LibguiAtlasPage, size) &&
              offsetof(EngUiAtlasPage, version) == offsetof(LibguiAtlasPage, version));
#endif

struct Target {
    ::Renderer::SurfaceTarget t;
    bgfx::FrameBufferHandle swapChain = BGFX_INVALID_HANDLE;   // a window's, ours
    bool window = false;
    bool hdr = false;                  // an HDR window: RGBA16F, extended linear sRGB
    void* nativeWindow = nullptr;      // a window's, for its swap chain
    void* nativeDisplay = nullptr;
    uint32_t remakeAt = 0;             // resized: the swap chain is made again at this bgfx frame
    uint32_t w = 0, h = 0;
    uint64_t presented = 0;            // frames presented with a view drawn into it
    // The read-back: a copy of the colour into a CPU-readable texture.
    bgfx::TextureHandle readTex = BGFX_INVALID_HANDLE;
    std::vector<uint8_t> pixels;
    uint32_t readW = 0, readH = 0;
    uint32_t readyFrame = 0;
    uint64_t readOf = 0;               // `presented` when it was copied
    bool pending = false, have = false;
    // A material samples it (contract 5): an sRGB copy of its colour, made
    // after each frame presented into it. The registry owns the texture.
    TextureHandle sampled;
    bgfx::TextureHandle sampledTex = BGFX_INVALID_HANDLE;
    uint64_t sampledOf = 0;            // `presented` when it was copied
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
    // EDITOR: an editor viewport is an offscreen surface here (contract 7).
#if ENGINE_WITH_GAME_UI
    static constexpr EngRendererCaps kCaps = ENG_RENDERER_CAP_WINDOW | ENG_RENDERER_CAP_HEADLESS | ENG_RENDERER_CAP_UI |
                                                 ENG_RENDERER_CAP_SURFACE_TEXTURE | ENG_RENDERER_CAP_HDR_OUTPUT |
                                                 ENG_RENDERER_CAP_EDITOR | ENG_RENDERER_CAP_DEBUG_DRAW;
#else
    // No UI, so no EDITOR: the contract gives the editor both (CAP_EDITOR
    // implies CAP_UI), and the editor is libgui's, which this build cannot
    // link (a TSan build on Apple; the conformance suite's section 8).
    static constexpr EngRendererCaps kCaps = ENG_RENDERER_CAP_WINDOW | ENG_RENDERER_CAP_HEADLESS |
                                                 ENG_RENDERER_CAP_HDR_OUTPUT | ENG_RENDERER_CAP_DEBUG_DRAW;
#endif
    // The engine's cooked formats, as assetlib writes them: a mesh, a
    // texture, a .material. Every renderer that reads these bytes declares it.
    static constexpr const char* kProfileNames[1] = {"engine-cooked"};
    static constexpr const char* const* kProfiles = kProfileNames;
    static constexpr uint32_t kProfileCount = 1;
#if ENGINE_WITH_GAME_UI
    static constexpr uint32_t kMaxUiCount = kMaxUis;   // a view each (kFirstUiView)
#else
    static constexpr uint32_t kMaxUiCount = 0;
#endif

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
    // What changed in the engine's world since the last extract: the copy
    // costs what changed, and a still world costs nothing to read.
    EngChangeStream sTransform = 0, sMesh = 0, sLight = 0;
    std::vector<EngChange> changeBuf;
    // A read of the engine's world failed, so what it told is lost: the next
    // extract drops the copy and subscribes again, which tells every entity
    // as ADDED, and copies the world whole, as the first extract does.
    bool resync = false;
    void resyncLater(const char* what) {
        if (!resync) LOG_WARN("forward-bgfx", "%s failed (%s): the world is copied again whole", what,
                              engGetLastErrorMessage());
        resync = true;
    }
    std::unordered_map<uint32_t, MeshHandle> meshes;   // the built-in meshes: the engine's id, ours

    // ── Assets, from acquired bytes ──
    // Each acquired, parsed, uploaded and released at once: the GPU holds the
    // copy. Loading: asked again each frame (NOT_READY, or a texture of it
    // still loading). Missing: not asked again until the engine names it in
    // reloaded_assets. A texture is held by every mesh and material using it.
    EngRendererHost host{};
    enum class Got { Loading, Ready, Missing };
    struct HeldTexture { TextureHandle tex; uint32_t users = 0; };
    std::unordered_map<EngAsset, HeldTexture> heldTextures;
    struct MeshEntry { Got got = Got::Loading; cooked::MeshBuild build; std::vector<EngAsset> textures; };
    std::unordered_map<uint32_t, MeshEntry> loadedMeshes;   // the engine's mesh id
    struct MaterialEntry {
        Got got = Got::Loading;
        MaterialHandle h;
        std::vector<EngAsset> textures;
        std::vector<EngSurface> surfaces;   // what it samples: resolved again when one changes
    };
    bool surfaceChanged = false;   // a sampled surface resized or went: every mesh resolved again
    std::unordered_map<uint32_t, MaterialEntry> loadedMaterials;   // the engine's material id
    struct LutEntry { Got got = Got::Loading; std::shared_ptr<const CubeLut> lut; };
    std::unordered_map<EngAsset, LutEntry> loadedLuts;   // a view's grade_lut
    struct Mirrored {
        flecs::entity e;
        EngEntity parent = 0;
        bool posed = false;
        uint32_t palette = anim::SkinPalettePool::kNoSlot;   // its own copy of the host's pose
    };
    std::unordered_map<uint32_t, SkeletonHandle> skeletonsByBones;   // a stand-in with n bones: the count is all
    bool poseWarned = false;
    std::unordered_map<EngEntity, Mirrored> mirrored;
    std::unordered_map<flecs::entity_t, EngEntity> mirrorOf;   // our entity -> the engine's
    // Entities read again next extract with no change told: a mesh or an
    // override still loading. A missing one waits for its asset's reload.
    std::unordered_set<EngEntity> loading;
    std::unordered_set<EngEntity> posing;    // skinned: their pose is read every extract
    std::unordered_set<EngEntity> orphans;   // a parent with no Transform (yet): drawn unparented
    std::vector<EngEntity> touched, meshDirty, lightDirty, told;
    std::vector<EngTransform> toldAt;   // told's Transforms, read at once (engGetComponents)
    std::vector<EngBool> toldFound;
    std::vector<EngEntity> toldParent;

    std::unordered_map<EngSurface, Target> targets;
    // A read-back's pixels, kept past their target (resized or destroyed with
    // a bgfx::read in flight) until the bgfx frame that writes them.
    struct Retired { uint32_t readyFrame; std::vector<uint8_t> pixels; };
    std::vector<Retired> retiredReads;
    struct View { EngSurface surface; ::Renderer::SurfaceView v; };
    std::vector<View> frame;           // extract's views, for present
    uint32_t draws = 0;
    uint64_t triangles = 0;
    dbg::DebugDraw lines;   // the packet's debug lines, drawn into every view (the opaque pass)

#if ENGINE_WITH_GAME_UI
    // ── UI: the packet's draw lists, through the libgui drawer the bgfx
    // renderer uses (its own instance: atlases kept per list's ui) ──
    std::unique_ptr<LibguiBgfx> ui;
    bool uiRefused = false;
    std::unordered_map<uint64_t, bgfx::TextureHandle> uiImages;   // an EngUiTexture's id
    // Extract's lists, taken into this bgfx frame's buffers there (the
    // packet's arrays live during extract only), drawn at present.
    struct UiDraw { EngSurface surface; uint32_t ui; LibguiBgfx::Prepared p; float clear[4]; };
    std::vector<UiDraw> uiFrame;
    uint32_t uiContractWarned = 0;
    // The packet's surface images (contract 7): bound at present, after the
    // frame's views drew, to the surface's colour then; black before any.
    std::vector<EngUiSurfaceImage> uiSurfaceImages;
    bgfx::TextureHandle black = BGFX_INVALID_HANDLE;
    bgfx::TextureHandle blackTexture() {
        if (!bgfx::isValid(black)) {
            const uint8_t px[4] = {0, 0, 0, 255};
            black = bgfx::createTexture2D(1, 1, false, 1, bgfx::TextureFormat::RGBA8,
                                          BGFX_SAMPLER_U_CLAMP | BGFX_SAMPLER_V_CLAMP, bgfx::copy(px, sizeof px));
        }
        return black;
    }
    // Binds a frame's surface images to what they draw now: the surface's
    // colour if a view drew there this frame or a frame was presented into it
    // at its size, else black. A surface gone since extract: not drawn.
    void bindSurfaceImages(LibguiBgfx::Prepared& p, const std::vector<EngSurface>& drawn) {
        for (LibguiBgfx::Prepared::Draw& d : p.draws) {
            if (!d.image) continue;
            const EngUiSurfaceImage* m = nullptr;
            for (const EngUiSurfaceImage& x : uiSurfaceImages)
                if (x.id == d.image) m = &x;
            if (!m) continue;   // an EngUiTexture
            auto it = targets.find(m->surface);
            if (it == targets.end()) { d.tex = BGFX_INVALID_HANDLE; continue; }
            const Target& t = it->second;
            const bool drew = t.presented || std::find(drawn.begin(), drawn.end(), m->surface) != drawn.end();
            d.tex = drew && t.t.colorTex.valid() ? gpu::toBgfx(t.t.colorTex) : blackTexture();
        }
        p.draws.erase(std::remove_if(p.draws.begin(), p.draws.end(),
                                     [](const LibguiBgfx::Prepared::Draw& d) { return !bgfx::isValid(d.tex); }),
                      p.draws.end());
    }

    bool uiReady() {
        if (ui) return true;
        if (uiRefused) return false;
        ui = std::make_unique<LibguiBgfx>();
        std::string error;
        if (!ui->init(error)) {
            LOG_ERROR("forward-bgfx", "UI is not drawn: %s", error.c_str());
            ui->shutdown();
            ui.reset();
            uiRefused = true;
            return false;
        }
        return true;
    }

    // Every listed image uploaded once (its pixels never change), every
    // image no longer listed freed.
    void syncImages(const EngFramePacket& f) {
        std::unordered_map<uint64_t, bgfx::TextureHandle> kept;
        for (uint32_t i = 0; i < f.ui_image_count; ++i) {
            const EngUiTexture& m = f.ui_images[i];
            auto it = uiImages.find(m.id);
            if (it != uiImages.end()) {
                kept[m.id] = it->second;
                uiImages.erase(it);
                continue;
            }
            if (!uiReady()) return;
            const bgfx::TextureHandle t = bgfx::createTexture2D(
                uint16_t(m.width), uint16_t(m.height), false, 1, bgfx::TextureFormat::RGBA8,
                BGFX_SAMPLER_U_CLAMP | BGFX_SAMPLER_V_CLAMP, bgfx::copy(m.rgba8, m.width * m.height * 4u));
            if (!bgfx::isValid(t)) continue;
            kept[m.id] = t;
            ui->setTexture(m.id, t);
        }
        for (auto& [id, t] : uiImages) {
            if (ui) ui->releaseTexture(id);
            bgfx::TextureHandle h = t;
            drop(h);
        }
        uiImages = std::move(kept);
    }

    // One list, checked against this renderer's port and taken into bgfx's
    // transient buffers now, while its arrays are alive.
    void takeUi(const EngUiDrawList& u) {
        if (u.libgui_contract != libguicheck::kShaderContract) {
            if (uiContractWarned != u.libgui_contract)
                LOG_ERROR("forward-bgfx", "UI %u not drawn: built by libgui render contract %u, and this "
                          "renderer's shader is a port of contract %u", u.ui, u.libgui_contract,
                          libguicheck::kShaderContract);
            uiContractWarned = u.libgui_contract;
            return;
        }
        if (!uiReady()) return;
        if (u.vertex_count && u.vertex_stride != ui->vertexStride()) {
            LOG_ERROR("forward-bgfx", "UI %u not drawn: its vertex is %u bytes, libgui's is %u", u.ui, u.vertex_stride,
                      ui->vertexStride());
            return;
        }
        LibguiBgfx::Frame fr;
        fr.width = u.width;
        fr.height = u.height;
        fr.scale = u.scale;
        fr.vertices = static_cast<const uint8_t*>(u.vertices);
        fr.indices = u.indices;
        fr.batches = reinterpret_cast<const LibguiBatch*>(u.batches);
        fr.chunks = reinterpret_cast<const LibguiMeshChunk*>(u.chunks);
        fr.pages = reinterpret_cast<const LibguiAtlasPage*>(u.atlas_pages);
        fr.vertexCount = u.vertex_count;
        fr.indexCount = u.index_count;
        fr.batchCount = u.batch_count;
        fr.chunkCount = u.chunk_count;
        fr.pageCount = u.atlas_page_count;
        UiDraw d{u.surface, u.ui, {}, {}};
        std::memcpy(d.clear, u.clear_color, sizeof d.clear);
        ui->prepare(reinterpret_cast<const void*>(uintptr_t(u.ui) + 1), fr, d.p);   // a key no pointer is
        uiFrame.push_back(std::move(d));
    }

    void dropUi() {
        for (auto& [id, t] : uiImages) {
            bgfx::TextureHandle h = t;
            drop(h);
        }
        uiImages.clear();
        uiFrame.clear();
        uiSurfaceImages.clear();
        drop(black);
        if (ui) ui->shutdown();
        ui.reset();
    }
#endif

    ~BgfxProvider() override {
        if (renderer) shutdown();
    }

    EngResult init(const EngRendererCreateDesc& desc, std::string& why) override {
        if (g_live) {
            why = "a forward-bgfx renderer is already alive: bgfx is one device per process";
            return ENG_ERROR_REFUSED;
        }
        // Its block (config_json): {"shadow_resolution": 256 to 8192}, the
        // shadow map's edge. Anything else is refused by name.
        uint32_t shadow = 2048;
        if (desc.config_json) {
            const nlohmann::json j = nlohmann::json::parse(desc.config_json, nullptr, false);
            if (!j.is_object()) {
                why = "config_json is not a JSON object";
                return ENG_ERROR_INVALID_ARGUMENT;
            }
            for (const auto& [key, value] : j.items()) {
                if (key != "shadow_resolution") {
                    why = "config_json: unknown key '" + key + "' (forward-bgfx reads shadow_resolution)";
                    return ENG_ERROR_INVALID_ARGUMENT;
                }
                if (!value.is_number_unsigned() || value.get<uint64_t>() < 256 || value.get<uint64_t>() > 8192) {
                    why = "config_json: shadow_resolution is a whole number from 256 to 8192";
                    return ENG_ERROR_INVALID_ARGUMENT;
                }
                shadow = value.get<uint32_t>();
            }
        }
        renderer = std::make_unique<::Renderer>();
        renderer->setOffscreen(true);
        renderer->setShadowResolution(shadow);
        if (!renderer->init(nullptr, 64, 64, world, assets, textures, materials, skeletons)) {
            why = "no bgfx device: " + renderer->initError();
            renderer.reset();
            return ENG_ERROR_UNSUPPORTED;
        }
        primitives.init(assets);
        renderer->setDebugDraw(&lines);
        engWorld = desc.world;
        host = *desc.host;
        g_live = true;
        return ENG_OK;
    }

    // The streams and the built-in meshes' ids, made at the first extract (the
    // world is read during extract only). False: the world has no Transform.
    // A new stream reports what is already there as ADDED: the first extract
    // copies the whole world, and every later one only what changed.
    bool readyToRead() {
        if (sTransform) return true;
        cTransform = engFindComponent(engWorld, "core.Transform");
        cMesh = engFindComponent(engWorld, "core.MeshRenderer");
        cLight = engFindComponent(engWorld, "core.Light");
        if (!cTransform || engSubscribeChanges(engWorld, cTransform, &sTransform) != ENG_OK) {
            sTransform = 0;
            return false;
        }
        if (cMesh && engSubscribeChanges(engWorld, cMesh, &sMesh) != ENG_OK) sMesh = 0;
        if (cLight && engSubscribeChanges(engWorld, cLight, &sLight) != ENG_OK) sLight = 0;
        const struct { EngPrimitive p; MeshHandle h; } prims[] = {
            {ENG_PRIMITIVE_CUBE, primitives.cube()},
            {ENG_PRIMITIVE_PLANE, primitives.plane()},
            {ENG_PRIMITIVE_SPHERE, primitives.sphere()}};
        for (const auto& pr : prims) {
            uint32_t id = 0;
            if (engGetPrimitiveMesh(engWorld, pr.p, &id) == ENG_OK && id) meshes[id] = pr.h;
        }
        return true;
    }

    // Every change a stream holds, in the order told.
    template <class F> void readChanges(EngChangeStream st, F&& f) {
        if (!st) return;
        if (changeBuf.empty()) changeBuf.resize(4096);
        for (;;) {
            uint32_t n = uint32_t(changeBuf.size());
            if (engReadChanges(engWorld, st, changeBuf.data(), &n) != ENG_OK) {
                resyncLater("reading the world's changes");
                return;
            }
            for (uint32_t i = 0; i < n; ++i) f(changeBuf[i].entity, changeBuf[i].kind);
            if (n < changeBuf.size()) return;
        }
    }

    // An asset's bytes, if they are what we read: the kind asked for, in our
    // profile. Released by the caller (release()); anything else is released
    // here and is Missing, with why in the log.
    EngResult acquire(EngAsset a, EngAssetKind kind, EngAssetBytes& b) {
        b = EngAssetBytes{};
        b.struct_size = sizeof b;
        const EngResult r = host.acquire_asset(host.user, a, &b);
        if (r != ENG_OK) return r == ENG_NOT_READY ? ENG_NOT_READY : ENG_ERROR_NOT_FOUND;
        const char* name = b.name ? b.name : "?";
        if (b.kind != kind || !b.profile || std::strcmp(b.profile, kProfileNames[0]) != 0 || !b.bytes) {
            LOG_WARN("forward-bgfx", "asset %s (0x%08x): kind %u in profile '%s', and it reads kind %u in '%s'", name,
                     a, b.kind, b.profile ? b.profile : "", kind, kProfileNames[0]);
            host.release_asset(host.user, a);
            return ENG_ERROR_NOT_FOUND;
        }
        return ENG_OK;
    }
    void release(EngAsset a) { host.release_asset(host.user, a); }

    // A texture by its path in a cooked asset's bytes, held for `holder`.
    // Invalid: none (the material's fallback), or still loading (`pending`).
    TextureHandle texture(const std::string& path, std::vector<EngAsset>& holder, bool& pending) {
        EngAsset a = 0;
        if (path.empty() || host.find_asset(host.user, ENG_ASSET_KIND_TEXTURE, path.c_str(), &a) != ENG_OK || !a)
            return {};
        auto held = heldTextures.find(a);
        if (held == heldTextures.end()) {
            EngAssetBytes b;
            const EngResult r = acquire(a, ENG_ASSET_KIND_TEXTURE, b);
            if (r == ENG_NOT_READY) pending = true;
            if (r != ENG_OK) return {};
            assetlib::TextureAsset tex;
            std::string why;
            TextureHandle h;
            if (!assetlib::parseTexture(tex, b.bytes, size_t(b.size), b.name ? b.name : path.c_str()))
                why = "not a cooked texture";
            else
                h = cooked::uploadTexture(tex, path.c_str(), textures, why);
            release(a);
            if (!h.valid()) {
                LOG_WARN("forward-bgfx", "texture %s: %s", path.c_str(), why.c_str());
                return {};
            }
            held = heldTextures.emplace(a, HeldTexture{h, 0}).first;
        }
        ++held->second.users;
        holder.push_back(a);
        return held->second.tex;
    }
    void letGo(std::vector<EngAsset>& holder) {
        for (EngAsset a : holder) {
            auto held = heldTextures.find(a);
            if (held == heldTextures.end() || --held->second.users) continue;
            textures.removeTexture(held->second.tex);
            heldTextures.erase(held);
        }
        holder.clear();
    }

    void unload(MeshEntry& m) {
        cooked::removeMesh(m.build, assets, materials);
        m.build = cooked::MeshBuild{};
        letGo(m.textures);
    }
    void unload(MaterialEntry& m) {
        if (m.h.valid()) materials.removeMaterial(m.h);
        m.h = {};
        letGo(m.textures);
        m.surfaces.clear();
    }

    // "engine://surface/<id>" (contract 5): that offscreen surface's sRGB
    // copy, made now if no material sampled it yet. Invalid (the fallback)
    // for a window, a surface not alive, or a name that is not one.
    static constexpr const char* kSurfacePrefix = "engine://surface/";
    TextureHandle surfaceTexture(const std::string& path, std::vector<EngSurface>& holder) {
        const char* digits = path.c_str() + std::strlen(kSurfacePrefix);
        char* end = nullptr;
        const unsigned long id = std::strtoul(digits, &end, 10);
        auto it = *digits >= '0' && *digits <= '9' && end && !*end && id <= 0xffffffffu
                      ? targets.find(EngSurface(id)) : targets.end();
        if (it == targets.end() || it->second.window) {
            LOG_WARN("forward-bgfx", "texture %s: no offscreen surface by that id; the material's fallback", path.c_str());
            return {};
        }
        Target& t = it->second;
        holder.push_back(EngSurface(id));
        if (t.sampled.valid()) return t.sampled;
        // Black until a frame presents there (the contract's rule).
        const bgfx::Memory* black = bgfx::alloc(t.w * t.h * 4u);
        for (uint32_t i = 0; i < t.w * t.h; ++i) {
            black->data[i * 4 + 0] = black->data[i * 4 + 1] = black->data[i * 4 + 2] = 0;
            black->data[i * 4 + 3] = 255;
        }
        const uint64_t flags = BGFX_TEXTURE_BLIT_DST | BGFX_TEXTURE_SRGB | BGFX_SAMPLER_U_CLAMP | BGFX_SAMPLER_V_CLAMP;
        t.sampledTex = bgfx::createTexture2D(uint16_t(t.w), uint16_t(t.h), false, 1, bgfx::TextureFormat::RGBA8, flags,
                                             black);
        if (!bgfx::isValid(t.sampledTex)) {
            LOG_WARN("forward-bgfx", "texture %s: no %ux%u copy of it; the material's fallback", path.c_str(), t.w, t.h);
            holder.pop_back();
            return {};
        }
        t.sampled = textures.addTexture(Texture(gpu::fromBgfx(t.sampledTex), uint16_t(t.w), uint16_t(t.h)));
        t.sampledOf = 0;
        return t.sampled;
    }
    // A surface resized or gone: what sampled it goes, made again when drawn.
    void unsample(EngSurface id, Target& t) {
        if (!t.sampled.valid()) return;
        textures.removeTexture(t.sampled);   // and its GPU texture, after the frames using it
        t.sampled = {};
        t.sampledTex = BGFX_INVALID_HANDLE;
        for (auto m = loadedMaterials.begin(); m != loadedMaterials.end();) {
            const auto& sv = m->second.surfaces;
            if (std::find(sv.begin(), sv.end(), id) != sv.end()) {
                unload(m->second);
                m = loadedMaterials.erase(m);
            } else {
                ++m;
            }
        }
        surfaceChanged = true;
    }

    // The mesh the engine calls `id`: a built-in one, or one made from its bytes.
    MeshHandle meshFor(uint32_t id) {
        if (auto p = meshes.find(id); p != meshes.end()) return p->second;
        MeshEntry& m = loadedMeshes[id];
        if (m.got == Got::Ready) return m.build.mesh;
        if (m.got == Got::Missing) return {};
        const EngAsset a = ENG_ASSET(ENG_ASSET_KIND_MESH, id);
        EngAssetBytes b;
        const EngResult r = acquire(a, ENG_ASSET_KIND_MESH, b);
        if (r != ENG_OK) {
            if (r != ENG_NOT_READY) m.got = Got::Missing;
            return {};
        }
        const std::string name = b.name ? b.name : "mesh";
        // A mesh names its materials' textures by a basename beside it.
        const size_t slash = name.find_last_of('/');
        const std::string dir = slash == std::string::npos ? std::string() : name.substr(0, slash + 1);
        bool pending = false;
        assetlib::MeshAsset parsed;
        std::string why;
        bool ok = assetlib::parseMesh(parsed, b.bytes, size_t(b.size), name.c_str());
        if (!ok) why = "not a cooked mesh";
        release(a);
        ok = ok && cooked::buildMesh(parsed, name.c_str(), /*allowSkinned*/ true, /*upload*/ true, assets, materials,
                                     [&](const char* tex) { return texture(dir + tex, m.textures, pending); },
                                     m.build, why);
        if (ok && pending) {   // a texture still loading: the whole mesh again next frame
            unload(m);
            return {};
        }
        if (!ok) {
            letGo(m.textures);
            LOG_WARN("forward-bgfx", "mesh %s: %s", name.c_str(), why.c_str());
            m.got = Got::Missing;
            return {};
        }
        m.got = Got::Ready;
        return m.build.mesh;
    }

    // A material override the engine calls `id`, from its .material's bytes.
    MaterialHandle materialFor(uint32_t id) {
        MaterialEntry& m = loadedMaterials[id];
        if (m.got == Got::Ready) return m.h;
        if (m.got == Got::Missing) return {};
        const EngAsset a = ENG_ASSET(ENG_ASSET_KIND_MATERIAL, id);
        EngAssetBytes b;
        const EngResult r = acquire(a, ENG_ASSET_KIND_MATERIAL, b);
        if (r != ENG_OK) {
            if (r != ENG_NOT_READY) m.got = Got::Missing;
            return {};
        }
        assetlib::MaterialAsset ma;
        const bool ok = assetlib::parseMaterial(ma, b.bytes, size_t(b.size));
        const std::string name = b.name ? b.name : "material";
        release(a);
        if (!ok) {
            LOG_WARN("forward-bgfx", "material %s: not a cooked material", name.c_str());
            m.got = Got::Missing;
            return {};
        }
        bool pending = false;
        // Its textures by their cooked path; a dev project's source path when it has none.
        Material mat = cooked::materialFrom(ma, [&](const assetlib::MaterialTexture& t) {
            if (t.cooked.empty() && t.path.rfind(kSurfacePrefix, 0) == 0) return surfaceTexture(t.path, m.surfaces);
            return texture(t.cooked.empty() ? t.path : t.cooked, m.textures, pending);
        });
        if (pending) {
            letGo(m.textures);
            m.surfaces.clear();
            return {};
        }
        m.h = materials.addMaterial(std::move(mat), ma.name.c_str());
        m.got = m.h.valid() ? Got::Ready : Got::Missing;
        if (!m.h.valid()) {
            letGo(m.textures);
            m.surfaces.clear();
        }
        return m.h;
    }

    // A view's grade_lut: a .cube's text (kind OTHER), parsed and checked as
    // LutLibrary checks a file. Null while loading or when refused: ungraded.
    std::shared_ptr<const CubeLut> lutFor(EngAsset a) {
        LutEntry& e = loadedLuts[a];
        if (e.got != Got::Loading) return e.lut;
        EngAssetBytes b;
        const EngResult r = acquire(a, ENG_ASSET_KIND_OTHER, b);
        if (r != ENG_OK) {
            if (r != ENG_NOT_READY) e.got = Got::Missing;
            return nullptr;
        }
        auto lut = std::make_shared<CubeLut>();
        std::string why;
        const bool ok = parseCubeLut(std::string_view(static_cast<const char*>(b.bytes), size_t(b.size)), *lut, &why) &&
                        cubeLutGradesDisplay(*lut, &why);
        const std::string name = b.name ? b.name : "lut";
        release(a);
        if (!ok) {
            LOG_WARN("forward-bgfx", "grading LUT %s refused: %s; drawn ungraded", name.c_str(), why.c_str());
            e.got = Got::Missing;
            return nullptr;
        }
        e.lut = std::move(lut);
        e.got = Got::Ready;
        return e.lut;
    }

    // What the engine says changed: made again from its bytes when next drawn.
    // A texture's change remakes every mesh and material holding it.
    void reloaded(const EngFramePacket& f) {
        for (uint32_t i = 0; i < f.reloaded_asset_count; ++i) {
            const EngAsset a = f.reloaded_assets[i];
            const uint32_t id = ENG_ASSET_ID_OF(a);
            switch (ENG_ASSET_KIND_OF(a)) {
                case ENG_ASSET_KIND_MESH:
                    if (auto m = loadedMeshes.find(id); m != loadedMeshes.end()) {
                        unload(m->second);
                        loadedMeshes.erase(m);
                    }
                    break;
                case ENG_ASSET_KIND_MATERIAL:
                    if (auto m = loadedMaterials.find(id); m != loadedMaterials.end()) {
                        unload(m->second);
                        loadedMaterials.erase(m);
                    }
                    break;
                case ENG_ASSET_KIND_OTHER: loadedLuts.erase(a); break;
                case ENG_ASSET_KIND_TEXTURE: {
                    auto holds = [a](const std::vector<EngAsset>& v) {
                        return std::find(v.begin(), v.end(), a) != v.end();
                    };
                    for (auto m = loadedMeshes.begin(); m != loadedMeshes.end();)
                        if (holds(m->second.textures)) { unload(m->second); m = loadedMeshes.erase(m); } else ++m;
                    for (auto m = loadedMaterials.begin(); m != loadedMaterials.end();)
                        if (holds(m->second.textures)) { unload(m->second); m = loadedMaterials.erase(m); } else ++m;
                    break;
                }
                default: break;
            }
        }
    }

    // The engine's pose for a skinned mesh's entity, copied into the mirror's
    // own palette and SkinnedMesh, as the bgfx renderer reads a pose. None
    // (NOT_FOUND), or past what a palette holds: drawn in its bind pose.
    void pose(EngEntity id, Mirrored& m) {
        const float* mats = nullptr;
        uint32_t bones = 0;
        const EngResult r = host.get_pose(host.user, id, &mats, &bones);
        auto& pool = anim::skinPalettes();
        if (r != ENG_OK || !mats || !bones || bones > uint32_t(anim::SkinPalettePool::kMaxBones)) {
            if (r == ENG_OK && bones > uint32_t(anim::SkinPalettePool::kMaxBones) && !poseWarned) {
                LOG_WARN("forward-bgfx", "a pose of %u bones is past the %d a palette holds: drawn in its bind pose",
                         bones, anim::SkinPalettePool::kMaxBones);
                poseWarned = true;
            }
            return;
        }
        if (m.palette != anim::SkinPalettePool::kNoSlot &&
            anim::SkinPalettePool::bonesAt(m.palette) < int(bones)) {
            pool.release(m.palette);
            m.palette = anim::SkinPalettePool::kNoSlot;
        }
        if (m.palette == anim::SkinPalettePool::kNoSlot) m.palette = pool.acquire(int(bones));
        float* dst = pool.at(m.palette);
        if (!dst) return;   // the pool's ceiling: bind pose
        std::memcpy(dst, mats, size_t(bones) * 16u * sizeof(float));
        SkeletonHandle& skel = skeletonsByBones[bones];
        if (!skel.valid()) {
            Skeleton k;
            k.bones.resize(bones);
            skel = skeletons.add(std::move(k));
        }
        SkinnedMesh sm;
        sm.skeleton = skel;
        sm.paletteSlot = m.palette;
        sm.hasSkinMatrices = true;
        m.e.set<SkinnedMesh>(sm);
        m.posed = true;
    }

    void unpose(Mirrored& m) {
        if (m.palette != anim::SkinPalettePool::kNoSlot) anim::skinPalettes().release(m.palette);
        m.palette = anim::SkinPalettePool::kNoSlot;
    }

    // The engine's world into ours, by what changed: an entity with a
    // Transform, its parent, its MeshRenderer and its Light. A Transform's
    // stream also tells a new parent (eng_world.h).
    void mirror(bool reloadedAny) {
        if (!engWorld) return;
        if (resync) {
            resync = false;
            for (EngChangeStream st : {sTransform, sMesh, sLight})
                if (st) engUnsubscribeChanges(engWorld, st);
            sTransform = sMesh = sLight = 0;
            std::vector<EngEntity> all;
            all.reserve(mirrored.size());
            for (const auto& [id, m] : mirrored) all.push_back(id);
            for (EngEntity id : all) forget(id);
        }
        if (!readyToRead()) return;
        touched.clear();
        bool added = false;
        // What the stream told, then every Transform of it in one read.
        told.clear();
        readChanges(sTransform, [&](EngEntity id, EngChangeKind k) {
            if (k == ENG_CHANGE_REMOVED) forget(id);
            else told.push_back(id);
        });
        toldAt.resize(told.size());
        toldFound.resize(told.size());
        toldParent.resize(told.size());
        if (!told.empty() &&
            (engGetComponents(engWorld, told.data(), uint32_t(told.size()), cTransform, toldAt.data(),
                              uint32_t(sizeof(EngTransform)), toldFound.data()) != ENG_OK ||
             engGetEntityParents(engWorld, told.data(), uint32_t(told.size()), toldParent.data()) != ENG_OK)) {
            told.clear();
            resyncLater("reading the changed transforms");
        }
        const flecs::id_t transformId = world.id<Transform>();
        const changes::Marks<Transform> moved(world);   // the render list's stream sees it
        for (size_t n = 0; n < told.size(); ++n) {
            const EngEntity id = told[n];
            if (!toldFound[n]) {   // gone since it was told
                forget(id);
                continue;
            }
            const EngTransform& et = toldAt[n];
            auto [it, fresh] = mirrored.try_emplace(id);
            Mirrored& m = it->second;
            if (fresh) {   // a copy dies only in forget(), which erases it
                m.e = world.entity();
                mirrorOf[m.e.id()] = id;
            }
            Transform t;
            t.position = {et.position.x, et.position.y, et.position.z};
            t.rotation = {et.rotation.x, et.rotation.y, et.rotation.z, et.rotation.w};
            t.scale = {et.scale.x, et.scale.y, et.scale.z};
            // In place when it has one, and DECLARED (change_stream.h): a
            // set's notification was a third of the copy's cost at 12 500
            // moves a frame, and the extractor's render list reads a Transform
            // stream of this world to know what moved.
            if (auto* cur = static_cast<Transform*>(ecs_get_mut_id(world.c_ptr(), m.e.id(), transformId))) {
                *cur = t;
                if (moved.on()) moved.entity(m.e.id());
            } else {
                m.e.set<Transform>(t);
            }
            const EngEntity parent = toldParent[n];
            if (fresh || parent != m.parent) {
                m.parent = parent;
                touched.push_back(id);
            }
            if (fresh) {   // what it had before it had a Transform
                meshDirty.push_back(id);
                lightDirty.push_back(id);
                added = true;
            }
        }
        // Parents once every entity told is here; a child waiting for its
        // parent's Transform is linked when one arrives.
        for (EngEntity id : touched) link(id);
        if (added && !orphans.empty()) {
            const std::vector<EngEntity> waiting(orphans.begin(), orphans.end());
            for (EngEntity id : waiting) link(id);
        }

        readChanges(sMesh, [&](EngEntity id, EngChangeKind) { meshDirty.push_back(id); });
        // An asset made again: every mesh resolved again (a texture remakes
        // what holds it, and a missing one may be there now). Rare: a reload.
        if (reloadedAny)
            for (const auto& [id, m] : mirrored) meshDirty.push_back(id);
        meshDirty.insert(meshDirty.end(), loading.begin(), loading.end());
        loading.clear();
        for (EngEntity id : meshDirty) resolveMesh(id);
        meshDirty.clear();

        readChanges(sLight, [&](EngEntity id, EngChangeKind) { lightDirty.push_back(id); });
        for (EngEntity id : lightDirty) resolveLight(id);
        lightDirty.clear();

        // A pose moves every frame: read for each skinned entity.
        for (EngEntity id : posing) {
            Mirrored& m = mirrored[id];
            m.posed = false;
            pose(id, m);
            if (!m.posed) {
                if (m.e.has<SkinnedMesh>()) m.e.remove<SkinnedMesh>();
                unpose(m);
            }
        }
    }

    // `id` under its parent's copy, or under none while its parent has no
    // Transform (then it waits, an orphan).
    void link(EngEntity id) {
        auto it = mirrored.find(id);
        if (it == mirrored.end()) { orphans.erase(id); return; }
        Mirrored& m = it->second;
        auto p = m.parent ? mirrored.find(m.parent) : mirrored.end();
        if (p != mirrored.end()) {
            if (!m.e.has(flecs::ChildOf, p->second.e)) m.e.child_of(p->second.e);
            orphans.erase(id);
            return;
        }
        if (m.e.has(flecs::ChildOf, flecs::Wildcard)) m.e.remove(flecs::ChildOf, flecs::Wildcard);
        if (m.parent) orphans.insert(id);
        else orphans.erase(id);
    }

    // `id` no longer drawn: its copy goes, and its children's copies stay
    // (the engine tells what becomes of them), unparented until told.
    void forget(EngEntity id) {
        auto it = mirrored.find(id);
        if (it == mirrored.end()) return;
        Mirrored& m = it->second;
        unpose(m);
        if (m.e.is_alive()) {
            std::vector<flecs::entity> kids;
            m.e.children([&](flecs::entity c) { kids.push_back(c); });
            for (flecs::entity c : kids) {
                c.remove(flecs::ChildOf, m.e);
                if (auto o = mirrorOf.find(c.id()); o != mirrorOf.end()) orphans.insert(o->second);
            }
            mirrorOf.erase(m.e.id());
            m.e.destruct();
        }
        loading.erase(id);
        posing.erase(id);
        orphans.erase(id);
        mirrored.erase(it);
    }

    // Its MeshRenderer, read again: drawn with a mesh we have, waiting for one
    // still loading, or not drawn.
    void resolveMesh(EngEntity id) {
        auto it = mirrored.find(id);
        if (it == mirrored.end()) return;   // no Transform: not drawn
        Mirrored& m = it->second;
        EngMeshRenderer emr{};
        const bool has = cMesh && engGetComponent(engWorld, id, cMesh, &emr, uint32_t(sizeof emr)) == ENG_OK;
        MeshRenderer mr;
        if (has) mr.mesh = meshFor(emr.mesh);
        if (!mr.mesh.valid()) {
            if (m.e.has<MeshRenderer>()) m.e.remove<MeshRenderer>();
            if (has && stillLoading(loadedMeshes, emr.mesh)) loading.insert(id);
            unskin(id, m);
            return;
        }
        // An override still loading draws with the mesh's own material meanwhile.
        if (emr.material_override) {
            mr.materialOverride = materialFor(emr.material_override);
            if (!mr.materialOverride.valid() && stillLoading(loadedMaterials, emr.material_override))
                loading.insert(id);
        }
        m.e.set<MeshRenderer>(mr);
        auto l = loadedMeshes.find(emr.mesh);
        if (l != loadedMeshes.end() && l->second.build.skinned) posing.insert(id);
        else unskin(id, m);
    }
    template <class Map> static bool stillLoading(const Map& map, uint32_t id) {
        auto e = map.find(id);
        return e != map.end() && e->second.got == Got::Loading;
    }
    void unskin(EngEntity id, Mirrored& m) {
        if (!posing.erase(id)) return;
        if (m.e.has<SkinnedMesh>()) m.e.remove<SkinnedMesh>();
        unpose(m);
    }

    void resolveLight(EngEntity id) {
        auto it = mirrored.find(id);
        if (it == mirrored.end()) return;
        Mirrored& m = it->second;
        EngLight el{};
        if (!cLight || engGetComponent(engWorld, id, cLight, &el, uint32_t(sizeof el)) != ENG_OK) {
            if (m.e.has<Light>()) m.e.remove<Light>();
            return;
        }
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
        m.e.set<Light>(l);
    }

    // Another world (contract 7): the old one's streams end and its copy goes;
    // the new one is read whole at the next extract, as the first world was.
    // The assets uploaded stay: their ids are the engine's, not a world's.
    EngResult worldChanged(EngWorld* w) override {
        if (engWorld)
            for (EngChangeStream st : {sTransform, sMesh, sLight})
                if (st) engUnsubscribeChanges(engWorld, st);
        sTransform = sMesh = sLight = 0;
        cTransform = cMesh = cLight = 0;
        std::vector<EngEntity> all;
        all.reserve(mirrored.size());
        for (const auto& [id, m] : mirrored) all.push_back(id);
        for (EngEntity id : all) forget(id);
        loading.clear();
        orphans.clear();
        meshes.clear();   // the built-in meshes' ids, asked of the new world
        resync = false;
        engWorld = w;
        return ENG_OK;
    }

    void shutdown() override {
        if (engWorld) {
            for (EngChangeStream st : {sTransform, sMesh, sLight})
                if (st) engUnsubscribeChanges(engWorld, st);
            sTransform = sMesh = sLight = 0;
        }
        for (auto& [id, m] : mirrored) unpose(m);
        mirrored.clear();
        mirrorOf.clear();
        loading.clear();
        posing.clear();
        orphans.clear();
        skeletonsByBones.clear();
        meshes.clear();
        // Every acquire was released when it was uploaded; the GPU copies go
        // with the registries below.
        loadedMeshes.clear();
        loadedMaterials.clear();
        loadedLuts.clear();
        heldTextures.clear();
#if ENGINE_WITH_GAME_UI
        dropUi();
#endif
        for (auto& [id, t] : targets) release(t);
        targets.clear();
        // The registries' GPU objects before the device, as the runtime does.
        skeletons.clear();
        materials.clear();
        textures.clear();
        assets.clear();
        if (renderer) renderer->shutdown();
        renderer.reset();
        retiredReads.clear();   // bgfx is down: nothing writes them now
        g_live = false;
    }

    void release(Target& t) {
        // bgfx writes a pending read into these pixels at its frame: they
        // outlive the target until then.
        if (t.pending) retiredReads.push_back({t.readyFrame, std::move(t.pixels)});
        t.pending = false;
        renderer->destroySurfaceTarget(t.t);
        drop(t.swapChain);
        drop(t.readTex);
    }

    EngResult make(const rendererkit::Surface& s, Target& t) {
        t.w = s.width;
        t.h = s.height;
        t.window = s.kind == ENG_SURFACE_WINDOW;
        t.hdr = (s.flags & ENG_SURFACE_F_HDR) != 0;
        t.nativeWindow = s.nativeWindow;
        t.nativeDisplay = s.nativeDisplay;
        if (t.hdr) {   // made or refused, never quietly SDR (contract 6)
            const bgfx::Caps& c = *bgfx::getCaps();
            if (!(c.formats[bgfx::TextureFormat::RGBA16F] & BGFX_CAPS_FORMAT_TEXTURE_BACKBUFFER))
                return fail(ENG_ERROR_UNSUPPORTED, "create_surface: HDR: %s cannot present RGBA16F",
                            bgfx::getRendererName(c.rendererType));
            // bgfx's HDR10 cap: the display shows extended range (Metal: the
            // main screen's EDR potential; D3D: an HDR output; Vulkan: an HDR
            // colour space).
            if (!(c.supported & BGFX_CAPS_HDR10))
                return fail(ENG_ERROR_UNSUPPORTED, "create_surface: HDR: the display shows no extended range");
        }
        if (t.window) makeSwapChain(t);
        // The targets themselves are made when a view first draws into it
        // (ensure): a surface nothing draws costs nothing.
        if (t.window && !bgfx::isValid(t.swapChain)) {
            release(t);
            return fail(ENG_ERROR_OUT_OF_MEMORY, "create_surface: bgfx made no %ux%u %s target", s.width, s.height,
                        rendererkit::kindName(s.kind));
        }
        return ENG_OK;
    }

    // A swap chain of bgfx's own on the window (BGFX_CAPS_SWAP_CHAIN).
    void makeSwapChain(Target& t) {
        bgfx::SwapChain sc;
        sc.nwh = t.nativeWindow;
        sc.ndt = t.nativeDisplay;
        sc.width = t.w;
        sc.height = t.h;
        if (t.hdr) {
            // Extended linear sRGB: the engine's primaries, 1.0 SDR white.
            // HDR10 with RGBA16F is that colour space on each backend: Metal's
            // layer ExtendedLinearSRGB with EDR, D3D's scRGB (G10 P709).
            sc.formatColor = bgfx::TextureFormat::RGBA16F;
            sc.flags |= BGFX_SWAP_CHAIN_HDR10;
        }
        if (bgfx::getCaps()->supported & BGFX_CAPS_SWAP_CHAIN) t.swapChain = bgfx::createFrameBuffer(sc);
    }

    // The surface's targets, made on its first view; false: skipped this frame.
    bool ensure(Target& t) {
        if (t.window && !bgfx::isValid(t.swapChain)) {
            // Resized: bgfx destroys the old swap chain at the end of the frame
            // after the one that asked, and on Metal that destroy resets the
            // window's layer. One made on the same window before then is left
            // with no drawable, and the next submit crashes.
            if (renderer->bgfxFrameNumber() < t.remakeAt) return false;
            makeSwapChain(t);
            if (!bgfx::isValid(t.swapChain)) return false;
        }
        if (t.t.hdrFB.valid()) return true;
        return renderer->makeSurfaceTarget(uint16_t(t.w), uint16_t(t.h), gpu::fromBgfx(t.swapChain), t.t);
    }

    // A size bgfx and this GPU can draw at: nothing is made or let go before.
    EngResult fits(const char* call, uint32_t w, uint32_t h) {
        const uint32_t most = std::min<uint32_t>(0xffff, bgfx::getCaps()->limits.maxTextureSize);
        if (w > most || h > most)
            return fail(ENG_ERROR_INVALID_ARGUMENT, "%s: %ux%u is past the %u a side this GPU draws at", call, w, h, most);
        return ENG_OK;
    }

    EngResult surfaceMade(EngSurface id, const rendererkit::Surface& s) override {
        if (EngResult e = fits("create_surface", s.width, s.height)) return e;
        Target t;
        if (EngResult e = make(s, t)) return e;
        targets[id] = std::move(t);
        return ENG_OK;
    }

    // The new made before the old goes: a failure leaves the surface drawing at
    // its old size (the kit keeps the old size too). bgfx keeps a handle alive
    // for a frame already submitted with it; nothing is presented at the new
    // size yet, so a capture waits for it.
    EngResult surfaceResized(EngSurface id, const rendererkit::Surface& s) override {
        if (EngResult e = fits("resize_surface", s.width, s.height)) return e;
        Target& t = targets[id];
        if (s.kind != ENG_SURFACE_WINDOW) {
            Target next;
            if (EngResult e = make(s, next)) return e;
            // Drawn before: its targets now, so a refusal is said here, not as
            // frames that silently skip it.
            if (t.t.hdrFB.valid() && !renderer->makeSurfaceTarget(uint16_t(s.width), uint16_t(s.height), {}, next.t))
                return fail(ENG_ERROR_OUT_OF_MEMORY, "resize_surface: bgfx made no %ux%u target; it stays %ux%u",
                            s.width, s.height, t.w, t.h);
            unsample(id, t);
            release(t);
            t = std::move(next);
            return ENG_OK;
        }
        // A window cannot keep its old swap chain: bgfx must destroy it before
        // another is made on the same window (Metal resets the layer), so the
        // new one is made two bgfx frames on, and ensure() retries it each
        // frame until bgfx makes it. Nothing here can fail.
        unsample(id, t);
        release(t);
        const bool hdr = t.hdr;
        t = Target{};
        t.w = s.width;
        t.h = s.height;
        t.window = true;
        t.hdr = hdr;
        t.nativeWindow = s.nativeWindow;
        t.nativeDisplay = s.nativeDisplay;
        t.remakeAt = renderer->bgfxFrameNumber() + 2;   // ensure() makes it then
        return ENG_OK;
    }

    // bgfx's vsync is one flag for the device; a window's swap chain takes it
    // when made, so each is made again, as a resize does.
    EngResult setVsync(bool on) {
        if (on == renderer->vsync()) return ENG_OK;
        renderer->setVsync(on);
        for (auto& [id, t] : targets) {
            if (!t.window) continue;
            unsample(id, t);
            release(t);
            const bool hdr = t.hdr;
            const uint32_t w = t.w, h = t.h;
            void* nw = t.nativeWindow;
            void* nd = t.nativeDisplay;
            t = Target{};
            t.w = w; t.h = h; t.window = true; t.hdr = hdr;
            t.nativeWindow = nw; t.nativeDisplay = nd;
            t.remakeAt = renderer->bgfxFrameNumber() + 2;
        }
        return ENG_OK;
    }

    void surfaceGone(EngSurface id) override {
        auto it = targets.find(id);
        if (it == targets.end()) return;
        unsample(id, it->second);
        release(it->second);
        targets.erase(it);
    }

    EngResult extracted(const EngFramePacket& f) override {
        if (f.view_count > kMaxViews)
            return fail(ENG_ERROR_INVALID_ARGUMENT, "extract: %u views, and forward-bgfx draws at most %u a frame",
                        f.view_count, kMaxViews);
        reloaded(f);
        lines.clear();
        for (uint32_t i = 0; i < f.debug_line_count; ++i) {
            const EngDebugLine& l = f.debug_lines[i];
            lines.line({l.from.x, l.from.y, l.from.z}, {l.to.x, l.to.y, l.to.z},
                       dbg::packRGBA(l.color.x, l.color.y, l.color.z));
        }
        mirror(f.reloaded_asset_count != 0 || surfaceChanged);
        surfaceChanged = false;
        frame.clear();
#if ENGINE_WITH_GAME_UI
        syncImages(f);
        uiFrame.clear();
        // A surface image's id is known while the lists are prepared (an
        // unknown id draws nothing); what it draws is bound at present.
        // A UI the packet says ended lets its atlas go (contract 8); one only
        // absent from `uis` keeps it: a panel redrawn when it changes is drawn
        // in some frames and not others, and each redraw uploaded its whole
        // atlas again while absence meant gone.
        if (ui)
            for (uint32_t i = 0; i < f.ended_ui_count; ++i)
                ui->releaseKey(reinterpret_cast<const void*>(uintptr_t(f.ended_uis[i]) + 1));
        uiSurfaceImages.assign(f.ui_surface_images, f.ui_surface_images + f.ui_surface_image_count);
        if (!uiSurfaceImages.empty() && uiReady())
            for (const EngUiSurfaceImage& m : uiSurfaceImages) ui->setTexture(m.id, blackTexture());
        for (uint32_t i = 0; i < f.ui_count; ++i) takeUi(f.uis[i]);
        if (ui)
            for (const EngUiSurfaceImage& m : uiSurfaceImages) ui->releaseTexture(m.id);
#endif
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
            if (v.grade_lut) sv.display.lut = lutFor(v.grade_lut);
            if (t.hdr) {   // stage C: what the window shows, this frame
                sv.display.output.encoding = display::OutputEncoding::ExtendedLinear;
                sv.display.output.headroom = std::max(1.0f, v.output_headroom);
                sv.display.output.unitScale = 1.0f;   // 1.0 is SDR white already
            }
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
            ++draws;   // views drawn, not those skipped
            window = window || t.window;
            if (std::find(drawn.begin(), drawn.end(), v.surface) == drawn.end()) drawn.push_back(v.surface);
        }
        frame.clear();
#if ENGINE_WITH_GAME_UI
        for (size_t i = 0; i < uiFrame.size(); ++i) {
            const UiDraw& u = uiFrame[i];
            auto it = targets.find(u.surface);
            if (it == targets.end() || !ensure(it->second)) continue;   // destroyed since extract
            Target& t = it->second;
            const bgfx::ViewId view = bgfx::ViewId(kFirstUiView + i);
            bgfx::setViewFrameBuffer(view, gpu::toBgfx(t.t.fb));
            // Over what the frame's views drew; over its clear colour when none
            // drew there (sRGB-encoded, as the target holds it).
            const bool viewed = std::find(drawn.begin(), drawn.end(), u.surface) != drawn.end();
            // An HDR window holds linear colour: the clear decoded, and the
            // UI's shader writes linear (SDR white is 1.0 there too).
            auto u8 = [](float c) { return uint32_t(std::lround(std::clamp(c, 0.0f, 1.0f) * 255.0f)); };
            auto lin = [&](float c) { return t.hdr ? colour::srgbToLinear(c) : c; };
            const uint32_t rgba = (u8(lin(u.clear[0])) << 24) | (u8(lin(u.clear[1])) << 16) |
                                  (u8(lin(u.clear[2])) << 8) | u8(u.clear[3]);
            bgfx::setViewClear(view, viewed ? BGFX_CLEAR_NONE : BGFX_CLEAR_COLOR, rgba);
            if (!uiSurfaceImages.empty()) bindSurfaceImages(uiFrame[i].p, drawn);
            ui->submit(u.p, view, uint16_t(t.w), uint16_t(t.h),
                       t.hdr ? LibguiBgfx::Output::SrgbTexture : LibguiBgfx::Output::Screen);
            window = window || t.window;
            if (!viewed) drawn.push_back(u.surface);
        }
        uiFrame.clear();
        uiSurfaceImages.clear();
#endif
        for (EngSurface s : drawn) ++targets[s].presented;
        // What a material samples: this frame's picture, copied after every
        // encode and UI, read by the scene from the next frame on.
        for (auto& [id, t] : targets) {
            if (!t.sampled.valid() || t.sampledOf == t.presented || !t.t.colorTex.valid()) continue;
            bgfx::TextureRegion to, from;
            to.init(t.sampledTex);
            from.init(gpu::toBgfx(t.t.colorTex));
            bgfx::blit(kCaptureView, to, from);
            t.sampledOf = t.presented;
        }
        renderer->frame();   // bgfx::frame, as the bgfx renderer presents
        // The triangles of the last frame bgfx finished: every pass's (shadow,
        // depth, the views' own, the UI), as the GPU was given them.
        if (const bgfx::Stats* st = bgfx::getStats())
            triangles = st->numPrims[bgfx::Topology::TriList] + st->numPrims[bgfx::Topology::TriStrip];
        const uint32_t now = renderer->bgfxFrameNumber();
        retiredReads.erase(std::remove_if(retiredReads.begin(), retiredReads.end(),
                                          [now](const Retired& r) { return now >= r.readyFrame; }),
                           retiredReads.end());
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
    // Nothing presented to it (at this size) yet: no colour texture to copy.
    if (t.presented == 0 || !t.t.colorTex.valid()) return ENG_NOT_READY;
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
    return rendererkit::call<BgfxProvider>(p, "capture.read_pixels",
                                           [&](BgfxProvider* r) { return r->readPixels(s, rgba8, size); });
}

EngResult stats(void* p, EngRendererFrameStats* out) {
    return rendererkit::call<BgfxProvider>(p, "stats.get", [&](BgfxProvider* r) -> EngResult {
        if (!out || out->struct_size < sizeof(EngRendererFrameStats))
            return r->fail(ENG_ERROR_INVALID_ARGUMENT, "stats.get: out is NULL or its struct_size is too small");
        out->draws = r->draws;
        out->triangles = r->triangles;
        out->gpu_time_ns = out->gpu_memory_bytes = 0;
        return ENG_OK;
    });
}

EngResult setVsync(void* p, EngBool on) {
    return rendererkit::call<BgfxProvider>(p, "present.set_vsync",
                                           [&](BgfxProvider* r) { return r->setVsync(on != ENG_FALSE); });
}

const EngRendererPresent kPresent = {(uint32_t)sizeof(EngRendererPresent), 1u, setVsync};
const EngRendererCapture kCapture = {(uint32_t)sizeof(EngRendererCapture), 1u, capture};
const EngRendererStats kStats = {(uint32_t)sizeof(EngRendererStats), 1u, stats};

const void* BgfxProvider::part(const char* name, uint32_t version) {
    if (version != 1) return nullptr;
    if (std::strcmp(name, ENG_RENDERER_CAPTURE) == 0) return &kCapture;
    if (std::strcmp(name, ENG_RENDERER_STATS) == 0) return &kStats;
    if (std::strcmp(name, ENG_RENDERER_PRESENT) == 0) return &kPresent;
    return nullptr;
}

}  // namespace

extern "C" const EngRendererProvider* engRendererForwardBgfxProvider(void) {
    return rendererkit::table<BgfxProvider>();
}

ForwardBgfxUiAtlases forwardBgfxUiAtlases(void* self) {
    ForwardBgfxUiAtlases out;
#if ENGINE_WITH_GAME_UI
    if (const auto* r = static_cast<BgfxProvider*>(self); r && r->ui) {
        out.kept = r->ui->atlasCount();
        out.uploads = r->ui->atlasPageUploads();
    }
#else
    (void)self;
#endif
    return out;
}
