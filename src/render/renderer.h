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
#include "core/transform.h"
#include "components/prev_transform.h"   // optional query term in extraction
#include "components/mesh_renderer.h"
#include "components/skinned_mesh.h"
#include "components/lod_mesh.h"         // optional query term in extraction
#include "render/retained_input.h"        // the retained scene's input (WO-072)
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
//   renderer/extract.cpp  ECS world → RenderView — the per-item hot path
struct OutputPass;   // render/renderer/output_pass.h — renderer-internal, names bgfx

class Renderer final : public IRenderer {
public:
    // Fixed-timestep render interpolation: extraction lerps
    // PrevTransform -> Transform by alpha (1 = current state, editor default).
    void setSimAlpha(float a) override { m_simAlpha = a; }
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
    float m_simAlpha = 1.0f;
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
    SkeletonRegistry*  m_skeletons   = nullptr;
    const dbg::DebugDraw* m_debugDraw = nullptr;

    std::unique_ptr<IRenderPipeline>                  m_pipeline;
    bool                                              m_initialized = false;
    uint32_t                                          m_shadowResolution = 2048;
    uint32_t                                          m_transientVbReserve = kGameTransientVb;
    uint32_t                                          m_transientIbReserve = kGameTransientIb;
    // ── Extraction queries: the shape here IS the optimisation ──────────────
    // Renderable items are matched by TWO queries partitioned on whether the
    // entity has a ChildOf parent, and PrevTransform is an OPTIONAL term (the
    // pointer) rather than a lookup. Both exist for one measured reason: over
    // 20 000 objects, extraction cost 15.2 ms and almost none of it was
    // arithmetic — it was per-entity component lookups asking questions the
    // query engine already knows the answer to per archetype.
    //
    //   ~2.2 ms  target(ChildOf) + is_alive() + has<Transform>(), to learn
    //            "no parent" for every entity in a flat scene
    //   ~1.5 ms  try_get<Transform>, for what the query just handed us
    //   ~6.3 ms  try_get<PrevTransform> plus the interpolation
    //   ~1.4 ms  try_get<SkinnedMesh>, also now an optional term
    //
    // So: the parentless set (the overwhelming majority of scene content) takes
    // a path that never asks about parents, and nothing re-looks-up a component
    // the iteration already has. Together the two queries cover exactly what the
    // single query did — a parented entity still gets its full ancestor walk.
    //
    // LodMesh joined the list for the same reason and at the same price: LOD chains
    // are authored on a MINORITY of entities, so an archetype either has one or it
    // does not, and the loop pays a null check per chunk rather than a lookup per
    // entity. An LOD system that cost every non-LOD entity anything would be a
    // regression on the scenes that are already the bottleneck.
    using ItemQuery = flecs::query<const Transform, const MeshRenderer,
                                   const PrevTransform*, const SkinnedMesh*,
                                   const LodMesh*>;
    ItemQuery m_itemQuery;      // editor, parentless
    ItemQuery m_childItemQuery; // editor, parented
    flecs::query<const Transform, const Light> m_lightQuery;     // editor world
    WorldQueryCache<const Transform, const MeshRenderer, const PrevTransform*,
                    const SkinnedMesh*, const LodMesh*> m_gameItemQuery;
    WorldQueryCache<const Transform, const MeshRenderer, const PrevTransform*,
                    const SkinnedMesh*, const LodMesh*> m_gameChildItemQuery;
    WorldQueryCache<const Transform, const Light> m_gameLightQuery;  // sim world
    std::vector<RenderItem> m_items;
    // Externally submitted geometry for this frame — see submitDraw().
    // Guarded by m_externalMtx: submitters may be job threads, while buildView
    // and endFrame read/clear on the main thread.
    struct ExternalDraw { MeshHandle mesh; MaterialHandle material; Mat4 model; };
    // Well under kMaxDrawsPerFrame (4096), which these draws also count against —
    // an external submitter must not be able to starve the scene of its own draw
    // budget, so it gets a quarter of it and no more.
    static constexpr std::size_t kMaxExternalDraws = 1024;
    mutable std::mutex        m_externalMtx;
    std::vector<ExternalDraw> m_externalDraws;
    uint32_t                  m_externalDropped = 0;
    bool                      m_warnedExternalCeiling = false;
    std::vector<LightItem>  m_lights;

    // ── Parallel extraction scratch ─────────────────────────────────────────
    // One archetype's component arrays, sliced to a job-sized range. Extraction
    // collects these serially (a handful of tables — cheap) and then processes
    // them on the job pool, because a chunk is CONTIGUOUS component data with no
    // ECS handle in it: that is what makes the work safe off the main thread.
    //
    // `outBegin` is assigned in table order so the output array comes out in the
    // same order a serial pass would produce — the sort key does not depend on
    // it, but a stable order means the submit counters are comparable run to run.
    // `written` is per-chunk because an item whose mesh is missing produces
    // nothing, so a chunk can write fewer items than it read.
    struct ExtractChunk {
        const flecs::entity_t* ids = nullptr;  // the archetype's entities (P3a capture)
        const Transform*     tr   = nullptr;
        const MeshRenderer*  mr   = nullptr;
        const PrevTransform* prev = nullptr;   // null: absent in this archetype
        const SkinnedMesh*   skin = nullptr;   // null: absent in this archetype
        const LodMesh*       lod  = nullptr;   // null: absent in this archetype
        uint32_t count    = 0;
        uint32_t outBegin = 0;
        uint32_t written  = 0;
    };
    std::vector<ExtractChunk> m_chunks;   // reused for capacity across frames

    // ── LOD selection census ────────────────────────────────────────────────
    // How many items extraction placed at each level this frame, and how many
    // asked for a level whose mesh is missing (a broken chain, which falls back
    // to a finer level rather than dropping the item).
    //
    // Counted because LOD is the one render feature whose whole job is to be
    // invisible: if the thresholds are wrong the frame still looks right from the
    // camera that authored them and merely costs too much, or looks subtly coarse
    // and costs too little. Without a per-level count there is no way to tell
    // which — and a census that nobody can read is how the draw ceiling stayed
    // invisible on stderr for weeks.
    //
    // Written from the PARALLEL extraction loop, so these are relaxed atomics.
    // A per-chunk tally reduced afterwards would avoid the atomics, but the
    // increment happens once per LOD-bearing item, not once per item, and it is
    // a diagnostic — the honest trade is the simpler code until it measures.
    std::atomic<uint32_t> m_lodCount[rworld::kMaxLodLevels] = {};
    std::atomic<uint32_t> m_lodBroken = 0;
    // Entities per level says LOD is RUNNING. Triangles say whether it is worth
    // running — which is the exact question R20 could not answer, because
    // nothing could decimate and every level had the parent's triangle count.
    // Both are accumulated at extraction, where the level is chosen, so the
    // saving is the real one and not an estimate from cooked file sizes.
    std::atomic<uint64_t> m_lodTrisDrawn = 0;   // what the chosen levels cost
    std::atomic<uint64_t> m_lodTrisFull  = 0;   // what level 0 would have cost
    // Latched, like every other renderer log site (see render/info.md): a broken
    // chain is per-item and per-frame, so an unlatched warning would fire tens of
    // thousands of times and cost more than the thing it reports. The count above
    // is how you learn the scale; this is how you learn it happened at all.
    std::atomic_flag m_warnedLodBroken = ATOMIC_FLAG_INIT;

    // The cull's SoA working set, filled alongside m_items and kept parallel to it.
    // Owned here rather than by the pipeline because extraction is what produces
    // it — and producing it here is the point: the bounding sphere is built once,
    // while the model matrix is hot, instead of once per view inside each cull.
    rworld::CullStreamStore m_cull;

    // ── The retained scene, P3a (WO-019, src/render/world/info.md) ────────────
    // One RenderScene per world drawn. On the FIRST view of a frame for a world
    // (§9.3: one apply point), extraction also captures each item's
    // view-independent row (level 0's mesh and key, before LOD) into
    // m_capture, parallel to m_items, and applies it wholesale. NOTHING READS
    // THE TABLE YET: P3a proves the lifetime and the diff while the table is a
    // mirror; P3c makes extraction read it.
    //
    // OFF unless ENGINE_RENDER_TABLE=1 (or ENGINE_RENDER_TABLE_DIFF=1, which
    // also rebuilds and diffs every applied frame and aborts on the first
    // mismatch, naming the entity and column). Off, the hot path pays one
    // branch per chunk; on, it pays the capture and one serial apply, which
    // WO-019 measures. It turns on by default when something reads it (P3c).
    bool     m_tableOn   = false;
    bool     m_tableDiff = false;
    uint64_t m_frameNo   = 1;   // advanced by endFrame(); the fence's clock
    //
    // P3b (WO-072): the table is written INCREMENTALLY, from the world's
    // change streams. render/retained_input.h decides which rows; in diff
    // mode every row is still captured, for the oracle, and only the dirty
    // ones are written, so a writer that forgot to mark shows up as a stale
    // column.
    struct RetainedWorld {
        std::unique_ptr<rworld::RenderScene> scene;
        rworld::RetainedInput input;
        uint64_t rowsWritten = 0;   // last apply: rows written (tests, the log)
        bool     full = true;       // last apply rewrote the whole table
        // Logged every 300 applies, so a run shows the table is written
        // incrementally and not rebuilt: rows written against rows held.
        uint64_t windowWritten = 0, windowRows = 0, windowFrames = 0, windowFull = 0;
    };
    std::unordered_map<const flecs::world*, RetainedWorld> m_scenes;
    std::vector<rworld::CapturedRow> m_capture;
public:
    // For tests and tools: the retained scene of `world`, or null when the
    // table is off or the world has not been drawn yet.
    const rworld::RenderScene* renderScene(const flecs::world& world) const {
        auto it = m_scenes.find(&world);
        return it == m_scenes.end() ? nullptr : it->second.scene.get();
    }
    // Rows the last apply of `world` wrote, and whether it rewrote them all.
    uint64_t retainedRowsWritten(const flecs::world& world) const {
        auto it = m_scenes.find(&world);
        return it == m_scenes.end() ? 0 : it->second.rowsWritten;
    }
    bool retainedFullRewrite(const flecs::world& world) const {
        auto it = m_scenes.find(&world);
        return it != m_scenes.end() && it->second.full;
    }
    void setRetainedTable(bool on, bool diff = false) { m_tableOn = on || diff; m_tableDiff = diff; }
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
