#pragma once
#include <array>
#include <atomic>
#include <mutex>
#include <filesystem>
#include <memory>

class ShaderLibrary;   // render/shader/shader_library.h
class LibguiBgfx;      // render/ui/libgui_bgfx.h — the UI part, made on first use
#include <unordered_map>
#include <vector>
#include "render/gpu.h"
#include "render/renderer_interface.h"
#include "core/device_select.h"   // rhisel::DeviceRequest (WO-089)
#include <flecs.h>

#include "render/render_pipeline.h"   // IRenderPipeline, RenderView, RenderItem, LightItem, RenderTarget, Mat4, Vec4
#include "render/render_context.h"    // RenderContext + asset/texture/material registries
#include "render/scene_extractor.h"   // the ECS world -> RenderView
#include "core/transform.h"
#include "components/prev_transform.h"   // optional query term in extraction
#include "components/mesh_renderer.h"
#include "components/skinned_mesh.h"
#include "components/lod_mesh.h"         // optional query term in extraction
#include "components/light.h"
#include "animation/skeleton_registry.h"
#include "render/world/cull_stream.h"   // CullStreamStore (extraction fills it)
#include "render/world/render_scene.h"  // the retained scene (P3a)
#include "components/world_query_cache.h"

// Owns the GPU device lifecycle and ALL render-side state: framebuffers,
// fallback textures, reserved view ids, the swappable pipeline, and per-frame
// extraction (RenderView). EngineRuntime holds one and forwards its frame calls
// here. Borrows the ECS world + registries (owned by EngineRuntime).
//
// Four jobs, one translation unit each — start in the one that matches the
// question rather than reading the class top to bottom:
//   renderer.cpp          pipeline ownership: attach/detach, RenderContext
//   renderer/device.cpp   bgfx up and down (+ the Rendering-heap allocator)
//   renderer/targets.cpp  framebuffers and the three render* entry points
//   scene_extractor.cpp   ECS world → RenderView (SceneExtractor, shared)
struct OutputPass;   // render/renderer/output_pass.h — renderer-internal, names bgfx

class Renderer final : public IRenderer {
public:
    // Fixed-timestep render interpolation: extraction lerps
    // PrevTransform -> Transform by alpha (1 = current state, editor default).
    void setSimAlpha(float a) override { m_extract.setSimAlpha(a); }
    Renderer();
    ~Renderer() override;
    Renderer(const Renderer&)            = delete;
    Renderer& operator=(const Renderer&) = delete;

    bool init(void* nwh, int width, int height,
              flecs::world& editorWorld,
              AssetRegistry& assets, TextureRegistry& textures, MaterialRegistry& materials,
              SkeletonRegistry& skeletons) override;
    void shutdown() override;

    void resize(int w, int h) override;          // backend swapchain reset
    void createSceneFB(int w, int h) override;   // (re)create the offscreen scene framebuffer

    // Shadow-map edge length, from project.json's graphics.shadowResolution.
    // The default pipeline's shadow map is the single largest GPU allocation
    // in the engine (size² × 4 B), so this is the main graphics-quality knob:
    // 1024 = 4 MB, 2048 = 16 MB, 4096 = 64 MB.
    //
    // Safe to call before OR after init(): a change after the pipeline is
    // attached re-attaches it, because the shadow map is created at attach
    // time and never resized. That happens on project open, not per frame.
    void setShadowResolution(uint32_t px) override;

    // The transient pools' floor (see renderer_interface.h). The defaults are
    // a game's: an empty game uses none of it, fps_shooter 636 bytes, and the
    // 50k-object stress scene's instance data 1.2 MB, which the pool grows to
    // on its first frame (measured 2026-12-02, WO-062). The editor's ImGui
    // pass sets its own (EngineConfig::transientVbReserve).
    void setTransientReserve(uint32_t vbBytes, uint32_t ibBytes) override {
        if (m_initialized) return;
        m_transientVbReserve = vbBytes;
        m_transientIbReserve = ibBytes;
    }
    static constexpr uint32_t kGameTransientVb = 256u << 10;
    static constexpr uint32_t kGameTransientIb =  64u << 10;

    // Where cooked shaders live (the project's .cache). The runtime sets it
    // BEFORE init() when it already knows the project, so the pipeline attaches
    // once, against the cooked program. Set after init() (the editor hub opens
    // a project later) it re-attaches, exactly as setShadowResolution does, or
    // the programs would stay the compiled-in fallback. Setting the root it
    // already has does nothing (WO-063: that repeat built the program twice).
    void setShaderCacheRoot(const std::filesystem::path& cacheRoot) override;

    // Frame flip + device caps — the runtime orchestrates THROUGH these so
    // runtime*.cpp never touches bgfx directly (the Renderer owns the whole
    // GPU device lifecycle; audit A.1).
    void frame() override;                       // present
    bool homogeneousDepth() const override;      // clip-space depth convention

    void renderScene(const float view[16], const float proj[16]) override;
    void setDisplayTransform(DisplayView view, const DisplayTransform& t) override;
    void requestHdrBackbuffer(bool on) override { m_wantHdrBackbuffer = on; }
    void setVsync(bool on) override;
    bool vsync() const override { return m_vsync; }
    bool hdrBackbufferActive() const override { return m_hdrBackbuffer; }
    // Before init (WO-089): the backends to try, in order, and the device
    // capabilities this renderer's manifest names. Empty order: the platform's.
    void setDevice(rhisel::DeviceRequest d) { m_device = std::move(d); }
    std::string initError() const override { return m_initError; }
    const std::string& backendName() const { return m_backendName; }
    void renderGameView(const float view[16], const float proj[16],
                        const float clearColor[4], flecs::world* gameWorld) override;
    // Standalone-game path: render a world straight to the backbuffer (no
    // offscreen FB, no ImGui composite). world == nullptr renders the world
    // passed at init(). Uses the same view id as the editor's game FB path —
    // call one or the other per frame, not both.
    void renderToBackbuffer(const float view[16], const float proj[16],
                            const float clearColor[4], flecs::world* world) override;

    // ── Bring-your-own-system draw submission ───────────────────────────────
    // Draw a mesh THIS frame with no entity and no component behind it. The
    // engine renders MeshRenderer components; this is the primitive for a
    // system it never anticipated — a kit's particle system, impostors, a
    // custom culler — so that "the engine did not model my thing" stops
    // meaning "fork the engine".
    //
    // Submissions live exactly one frame: buildView appends them to every view
    // it builds (so they appear in the scene AND game views, like anything
    // else) and frame() clears them at the flip. A system therefore re-submits
    // every frame, which is also what makes it safe — nothing outlives the
    // frame that created it, so there is no lifetime to get wrong.
    // THREAD-SAFE, deliberately: the intended callers include kit code running
    // on the job pool (engineJobsParallelFor), so this takes a lock rather than
    // documenting a rule nobody can enforce across a C ABI.
    void submitDraw(MeshHandle mesh, MaterialHandle material,
                    const float model[16]) override;
    uint32_t submittedDrawCount() const override;

    // Per-frame reset for the submission list. DEVICE-FREE, so the headless
    // runtime calls it too — `frame()` cannot serve that purpose because the
    // runtime only calls frame() when it has a window, which is how submissions
    // came to accumulate forever on a dedicated server.
    void endFrame() override;

    // Submissions dropped this frame because the ceiling was hit — non-zero
    // means the frame is incomplete and some caller is unbounded.
    uint32_t droppedExternalDraws() const override;

    // Drop cached queries against the play-mode world — the runtime calls
    // this when that world is destroyed (sim stop).
    void resetWorldCaches() override;

    // Bring-your-own-renderer: swap the pipeline (default is ForwardPipeline).
    // Safe before or after init(); attaches once the device is ready.
    void setPipeline(std::unique_ptr<IRenderPipeline> pipeline);

    // Read-only, for diagnostics: what the active pipeline last submitted.
    // Null before init() or if a pipeline was never attached.
    const IRenderPipeline* pipeline() const override { return m_pipeline.get(); }

    // Debug-line collector (owned by EngineRuntime) drawn into each world view.
    void setDebugDraw(const dbg::DebugDraw* dd) override { m_debugDraw = dd; }

    // LodCensus moved to render/renderer_interface.h when IRenderer was
    // introduced — a diagnostic the interface reports cannot live inside one
    // implementation of it. Its documentation went with it.
    LodCensus lodCensus() const override;

    // gpu:: handles since G1c. The editor converts with gpu::toBgfx() when it
    // hands one to ImGui; that is a renderer-side concern and it is allowed
    // to name a backend. runtime.h is not, and it includes this file.
    gpu::TextureHandle sceneColorTexture() const override { return m_sceneColorTex; }
    gpu::TextureHandle gameColorTex()      const override { return m_gameColorTex; }
    int sceneW() const override { return m_sceneW; }
    int sceneH() const override { return m_sceneH; }
    void setGameViewSize(int w, int h) override { m_gameW = std::max(w, 0); m_gameH = std::max(h, 0); }
    int gameViewW() const override { return m_gameW > 0 && m_gameH > 0 ? m_gameW : m_sceneW; }
    int gameViewH() const override { return m_gameW > 0 && m_gameH > 0 ? m_gameH : m_sceneH; }
    void setScreenUiOnGameView(bool on) override { m_screenUiOnGameView = on; }

    // The Scene and Game views' display targets, read back (renderer_interface.h).
    // The copy runs on kCaptureView, after the output pass has encoded the view,
    // and bgfx delivers it some frames later. The standalone player's backbuffer
    // is not a target this renderer can copy from: ENG_ERROR_UNSUPPORTED.
    EngResult readPixels(DisplayView view, void* rgba8, uint64_t* size) override;

    // A libgui Ui over the backbuffer (renderer_interface.h; WO-067). Drawn on
    // kUiView at frame(). An offscreen device has no backbuffer: false. A
    // panel draws into its own texture, offscreen too.
    bool prepareUi(LibguiUi* ui) override;
    // A panel's texture is RGBA8 sRGB, drawn on its own view after kUiView.
    uint32_t prepareUiPanel(LibguiUi* ui, uint16_t width, uint16_t height) override;
    void releaseUi(LibguiUi* ui) override;
    void submitUi(LibguiUi* ui) override;
    // An RGBA8 texture, not sRGB: libgui's shader takes its values as they are.
    uint64_t createUiImage(uint16_t width, uint16_t height, const void* rgba) override;
    void destroyUiImage(uint64_t image) override;

    // Before init(): make the device with no window and no swap chain, for
    // tests and tools that only draw into the offscreen views and read them
    // back. init() then accepts a null window handle, which it otherwise
    // refuses by name.
    void setOffscreen(bool on) { if (!m_initialized) m_offscreen = on; }
    // What bgfx::frame() last returned: when a bgfx::readTexture has landed.
    uint32_t bgfxFrameNumber() const { return m_bgfxFrame; }

    // ── A caller's targets (WO-099): forward-bgfx's surfaces ────────────────
    // Each an HDR half the pipeline draws into, with its depth, and a display
    // half the output pass encodes into: an RGBA8 texture, or a window's swap
    // chain the caller made (not owned here). The same two steps as the
    // scene, game and backbuffer views, at any size, as many as there are.
    struct SurfaceTarget {
        gpu::FrameBufferHandle hdrFB;
        gpu::TextureHandle hdrTex, depthTex;
        gpu::FrameBufferHandle fb;      // the display half
        gpu::TextureHandle colorTex;    // its RGBA8 texture; invalid on a window
        bool window = false;            // fb is the caller's swap chain
        uint16_t w = 0, h = 0;
    };
    // False, nothing left made, when bgfx refuses a piece (or before init).
    // windowFB: a swap chain's frame buffer, or invalid for a texture.
    bool makeSurfaceTarget(uint16_t w, uint16_t h, gpu::FrameBufferHandle windowFB, SurfaceTarget& out);
    void destroySurfaceTarget(SurfaceTarget& t);   // not the caller's swap chain
    // One view of `world` into a target's rect (x, y, w x h; the target's
    // whole when w is 0): cleared first, colour and depth, when `clears`, else
    // depth only, drawing over the HDR half as it is; encoded for the display
    // as `display` says, into the same rect. `base` is its pipeline view,
    // `output` its encode, after every pipeline view of the frame.
    struct SurfaceView {
        float view[16], proj[16];
        float clear[4] = {0, 0, 0, 1};   // linear
        bool clears = true;
        uint16_t x = 0, y = 0, w = 0, h = 0;
        DisplayTransform display;
    };
    void renderToSurface(const SurfaceView& v, flecs::world& world, SurfaceTarget& t, gpu::ViewId base,
                         gpu::ViewId output);

private:
    // One read back per view (Scene, Game). `pixels` is what bgfx writes into
    // when the copy reaches the CPU, so it is not resized while `pending`.
    struct Readback {
        gpu::TextureHandle   tex;            // BLIT_DST | READ_BACK, at w x h
        uint16_t             w = 0, h = 0;
        std::vector<uint8_t> pixels;
        uint32_t             readyFrame = 0; // bgfx's frame number when it lands
        uint64_t             presented  = 0; // m_presented[view] it was taken from
        bool                 pending    = false;
        bool                 have       = false;   // pixels hold a finished copy
    };
    std::array<Readback, 2> m_readback;
    std::array<uint64_t, 2> m_presented{};       // frames presented with the view drawn
    std::array<bool, 2>     m_drawnThisFrame{};
    uint32_t                m_bgfxFrame = 0;     // what bgfx::frame() last returned
    bool                    m_offscreen = false;
    void destroyReadbacks();
    RenderView    buildView(flecs::world& world, const float view[16],
                            const float proj[16], const RenderTarget& target,
                            gpu::ViewId baseViewId);
    RenderContext makeContext();
    // Destroys the scene AND game FBs with their attachments, leaving every
    // handle invalid. Shared by createSceneFB and shutdown, because a resize
    // that forgets the game FB instead of destroying it leaks one per drag
    // until the backend's texture pool runs out.
    void destroyTargets();
    // Lazily (re)created at gameViewW() x gameViewH(); false = skip the view.
    bool ensureGameFB();
    // The standalone-game path's HDR target, at BACKBUFFER size. Lazily created,
    // dropped on resize(): renderToBackbuffer renders into it and the output
    // pass encodes it onto the backbuffer. False = skip the frame's scene.
    bool ensureBackHdrFB();

    // Borrowed (owned by EngineRuntime)
    flecs::world*      m_editorWorld = nullptr;
    AssetRegistry*     m_assets      = nullptr;
    std::filesystem::path m_shaderCacheRoot;
    // Owns every program built from a .cshader; content-keyed and refcounted,
    // so two materials on one variant share a program. Destroyed in shutdown()
    // BEFORE the device goes down.
    std::unique_ptr<ShaderLibrary> m_shaderLib;
    TextureRegistry*   m_textures    = nullptr;
    MaterialRegistry*  m_materials   = nullptr;
    const dbg::DebugDraw* m_debugDraw = nullptr;

    std::unique_ptr<IRenderPipeline>                  m_pipeline;
    bool                                              m_initialized = false;
    uint32_t                                          m_shadowResolution = 2048;
    uint32_t                                          m_transientVbReserve = kGameTransientVb;
    uint32_t                                          m_transientIbReserve = kGameTransientIb;
    // ECS world -> RenderView: shared with every renderer (scene_extractor.h).
    SceneExtractor m_extract;
public:
    // For tests and tools: the retained scene (see SceneExtractor).
    SceneExtractor&       extractor()       { return m_extract; }
    const SceneExtractor& extractor() const { return m_extract; }
private:

    bool               m_viewRendered  = false;  // any view built this frame (frame())
    static constexpr int kBlankFrames  = 4;      // more than any swap chain's buffers
    int                m_blankFrames   = kBlankFrames;  // clears left (frame())
    gpu::ViewId        m_viewCursor    = 5; // first free view past reserved 0..4
    gpu::TextureHandle m_flatNormalTex;
    gpu::TextureHandle m_whiteTex;

    // ── Two targets per view since colour stage A ───────────────────────────
    // The pipeline renders LINEAR light into an HDR target (RGBA16F where the
    // backend allows); the output pass then encodes it to sRGB in a display
    // target. The display target is what the public accessors return, so the
    // editor's panels and anything else showing sceneColorTexture() receive a
    // finished image and never see linear values.
    //   scene  : m_sceneHdrFB [hdr + depth]  -> m_sceneFB [RGBA8 display]
    //   game   : m_gameHdrFB  [hdr + depth]  -> m_gameFB  [RGBA8 display]
    //   player : m_backHdrFB  [hdr + depth]  -> the backbuffer
    gpu::FrameBufferHandle m_sceneHdrFB;
    gpu::TextureHandle     m_sceneHdrTex;
    gpu::FrameBufferHandle m_sceneFB;
    gpu::TextureHandle     m_sceneColorTex;
    gpu::TextureHandle     m_sceneDepthTex;
    gpu::FrameBufferHandle m_gameHdrFB;
    gpu::TextureHandle     m_gameHdrTex;
    gpu::FrameBufferHandle m_gameFB;
    gpu::TextureHandle     m_gameColorTex;
    gpu::TextureHandle     m_gameDepthTex;
    gpu::FrameBufferHandle m_backHdrFB;
    gpu::TextureHandle     m_backHdrTex;
    gpu::TextureHandle     m_backHdrDepthTex;
    int m_backHdrW = 0, m_backHdrH = 0;
    std::unique_ptr<OutputPass> m_output;
    // Colour stage C: requested before init, resolved against the backend's
    // caps during it. resize() must keep the format or the swapchain silently
    // reverts to 8-bit on the first window resize.
    bool m_wantHdrBackbuffer = false;
    bool m_vsync = true;
    uint32_t resetFlags() const;
    rhisel::DeviceRequest m_device;       // WO-089
    std::string m_initError;              // why init() failed, by name
    std::string m_backendName;            // the backend that made the device
    bool m_hdrBackbuffer     = false;
    // Stage B: what each display output applies — indexed by DisplayView.
    std::array<DisplayTransform, (size_t)DisplayView::Count> m_display;
    int m_sceneW = 1280, m_sceneH = 720;
    int m_gameW = 0, m_gameH = 0;           // setGameViewSize; 0 follows the scene
    int m_gameFbW = 0, m_gameFbH = 0;       // what the game targets were made at
    bool m_screenUiOnGameView = false;
    int m_backW  = 1280, m_backH  = 720; // backbuffer (window) size

    static constexpr gpu::ViewId kShadowView  = 0; // depth-from-light (renders first)
    static constexpr gpu::ViewId kSceneView   = 1;
    static constexpr gpu::ViewId kBgView      = 2; // clears backbuffer
    static constexpr gpu::ViewId kResolveView = 3; // MSAA blit resolve
    static constexpr gpu::ViewId kGameView    = 4; // game camera view
    // Output encode views: after every engine view (0..4, then allocView from 5)
    // and before the editor's ImGui (200). The first is RenderContext's
    // ceiling, which allocView asserts, so the two numbers cannot drift apart.
    static constexpr gpu::ViewId kSceneOutputView = RenderContext::kFirstOutputView;
    static constexpr gpu::ViewId kGameOutputView  = kSceneOutputView + 1;
    static constexpr gpu::ViewId kBackOutputView  = kSceneOutputView + 2;
    // A game's UI: over everything the frame drew, before the editor's ImGui.
    // Its panels follow it, one view each (kUiView + 1 + slot).
    static constexpr gpu::ViewId kUiView          = kSceneOutputView + 3;
    static constexpr uint32_t kMaxUiPanels = 4;
    // readPixels' copies: after the encodes and the UI (the Game View's
    // picture is read with the game's screen UI on it, as the editor shows
    // it), before ImGui's first view (200).
    static constexpr gpu::ViewId kCaptureView     = (gpu::ViewId)(kUiView + 1 + kMaxUiPanels);
    static_assert(kCaptureView < 200, "the capture copy must run before the editor's ImGui views");
    // UI panels, each on its own view after the screen's UI.

    // The UI part (render/renderer/ui.cpp). libgui's renderer is made on the
    // first prepareUi, so a game with no UI never compiles its program or
    // loads its shaders. A pointer, not a member: this header names no libgui.
    void drawUi();       // frame(): the submitted Ui, if any
    void shutdownUi();   // shutdown(): before bgfx goes down
    LibguiBgfx*         m_ui = nullptr;
    LibguiUi*           m_uiFrame = nullptr;   // submitted this frame
    struct UiPanel {
        LibguiUi*              ui = nullptr;
        gpu::FrameBufferHandle fb;
        TextureHandle          texture;    // in *m_textures, which owns the GPU texture
        MaterialHandle         material;   // in *m_materials
        uint16_t               width = 0, height = 0;
        uint32_t               slot = 0;   // its view: kUiView + 1 + slot
        bool                   pending = false;   // submitted, not yet drawn
    };
    std::vector<UiPanel> m_uiPanels;
    UiPanel* uiPanel(LibguiUi* ui);
    bool prepareUiRenderer(LibguiUi* ui);   // libgui's renderer made, and this Ui's atlas: screen or panel
    bool makeUiRenderer();                  // libgui's renderer, made once; false if it was refused
    static constexpr size_t kMaxUiImages = 64;
    std::unordered_map<uint64_t, gpu::TextureHandle> m_uiImages;   // libgui's index -> the texture, owned here
    bool                m_uiRefused = false;   // init failed once: say so once
};
