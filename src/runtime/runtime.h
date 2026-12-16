#pragma once
#include "core/profiler.h"
#include "core/frame_arena.h"
#include "core/debug_draw.h"
#include "scene/reflected_serde.h"
#include "render/primitive_library.h"
#include "runtime/frame_pacer.h"
#include "runtime/services/asset_service.h"
#include "runtime/services/scene_service.h"
#include "runtime/services/nav_service.h"
#include "animation/skeleton_registry.h"
#include "animation/clip_registry.h"
#include <chrono>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include "runtime/platform/platform.h"
#include "core/memory/mem.h"          // mem::Tag — EngineConfig::memBudgetMB
#include "runtime/camera_util.h"
#include "core/content/content_mount.h"
#include "runtime/services/lut_library.h"
#include "runtime/runtime_context.h"
#include "runtime/input/input_manager.h"
#include "runtime/input/input_latency_channel.h"
#include "render/renderer_interface.h"   // IRenderer — NOT the concrete Renderer
#include <eng/eng_renderer.h>
#include "runtime/plugin_registry.h"
#include "runtime/provider_registry.h"
#include "runtime/kit_host.h"
#include "runtime/event_sweeper.h"
#include "runtime/sim_command.h"
#include "runtime/move_compose.h"
#include "runtime/sim_intent.h"
#include "runtime/take.h"
#include "runtime/transform_authority.h"
#include "runtime/still_frame.h"
#include <unordered_map>
#include <vector>
#include <cstdint>
#include "core/transform.h"
#include "components/spinner.h"
#include "systems/animator_system.h"

// Hooks flecs' allocator into the tagged memory manager (idempotent).
// Called from EngineRuntime's member-init sequence so it always precedes
// m_ecs's construction — see runtime.cpp (audit M.6).
namespace engine_detail { bool ensureFlecsAllocatorHooked(); }

class ScriptHost;    // runtime-owned scripting surface (scripting/script_host.h)
class MemoryChannel; // profiler memory channel (runtime/mem_channel.h)
class FrameStatsChannel; // frame-time distribution (runtime/frame_stats_channel.h)
class GameUi;        // a game's UI on libgui (runtime/ui/game_ui.h, WO-067)
class RendererHost;  // runtime/renderer_host.h
class RendererDriver;   // runtime/renderer_driver.h
class AnimService;   // runtime/services/anim_service.h (pulls ClipLibrary/Assimp)
class ClipLibrary;   // standalone animation clips (animation/clip_library.h) —
                     // fwd-declared: it pulls Assimp, which kits don't get

struct EngineConfig {
    // Empty title => use the project name from project.json.
    std::string title;
    // Draw over the title bar instead of under it (the editor does; a game
    // window does not). Keeps a real OS window — see platform/title_bar.h.
    bool        hideTitleBar = false;
    // Create the window hidden; the program shows it when its first frame is
    // ready (the C API's ENG_WINDOW_HIDDEN, WO-070).
    bool        startHidden = false;
    int         width  = 1280;
    int         height = 720;
    float       fov    = 60.0f;

    // Empty => auto-detect (walk up from cwd looking for project.json),
    // unless autoDetectProject is false — then the engine boots with NO
    // project and the app opens one later via openProject() (editor hub).
    std::filesystem::path projectRoot;
    bool autoDetectProject = true;

    // Open <projectRoot>/.cache/registry.db and scan the assets folder at
    // startup. Disable for tools that bring their own database connection.
    bool openAssetDatabase = true;

    // Populate the world with the demo grid: nine spinning cubes, not saved
    // and not listed (components/demo_grid.h). Off unless asked: an empty
    // world costs nothing, and the grid's spinners are a reason to draw every
    // frame, so an editor showing it never went idle (BUG-0272).
    bool defaultScene = false;

    // ── Extended-range (HDR) output for the game window ─────────────────────
    // Colour pipeline stage C. Off by default: it changes what the swapchain IS
    // (RGBA16F, linear, extended range), and an editor compositing ImGui into
    // that surface would draw its UI dim — C4's paper-white problem, which is
    // not built. The standalone player is the supported consumer.
    //
    // Requesting it is not getting it: the platform must be able to configure an
    // extended-range surface AND the backend must present RGBA16F. Ask
    // EngineRuntime::hdrOutputActive() for what happened.
    bool hdrOutput = false;

    // Enable the frame/boot profiler. Defaults on when ENGINE_PROFILE is
    // compiled in (debug); shipping release builds compile it out entirely.
    bool enableProfiler = (ENGINE_PROFILE != 0);

    // The floor of bgfx's transient vertex and index pools, in bytes; 0 keeps
    // the renderer's default, which is sized for a game (Renderer::
    // kGameTransientVb/Ib). The pools grow past it on demand, so this is what
    // an idle frame holds. The editor sets more for its ImGui pass (WO-062).
    uint32_t transientVbReserve = 0;
    uint32_t transientIbReserve = 0;

    // Provider choices that override project.json for this engine, as
    // (kind, name) pairs: the C API's EngEngineDesc.providers. Checked with the
    // project's own choices at init, and refused by name (WO-076).
    std::vector<std::pair<std::string, std::string>> providerOverrides;

    // A game's frame behind EngRendererProvider (WO-099), made over the C
    // world at attachContractRenderer: forward-bgfx's table when the project
    // chooses it (`contractRenderer`; the provider reads the world through the
    // C API, which the runtime is below), engRendererNoneProvider when it
    // chooses `none`; IRenderer is a NullRenderer either way. Unset: the
    // renderer as IRenderer, as before. The C API boot and engine_host set it;
    // the editor stays on IRenderer (WO-105).
    bool rendererContract = false;
    const EngRendererProvider* contractRenderer = nullptr;   // forward-bgfx's, when the build has it

    // Residency budget for async-loaded cooked meshes, in MB. 0 = unbounded
    // (editor default — keep everything). With a budget set, the runtime
    // sweeps least-recently-used unreferenced meshes back to disk residency
    // once per second (audit Q6: the loaded cache grew without bound).
    int meshBudgetMB = 0;

    // Residency budget for cooked TEXTURES, in MB. 0 = unbounded (editor
    // default). Separate from meshBudgetMB because the two are evicted by
    // different mechanisms — textures by refcount, meshes by an ECS in-use scan
    // — and because texture memory is usually the larger of the two: a 4K BC7
    // is 11 MB and a scene has hundreds.
    //
    // ── IT BOUNDS THE SYNC PATH ONLY, and that is the opposite population to
    //    meshBudgetMB. Read this before setting it. ────────────────────────────
    // Eviction works through `AssetService::m_texCache`, and the ONLY thing that
    // puts a texture in that cache is the synchronous `loadTexture`. The async
    // drain registers with the texture registry directly and records into its
    // own `loadedTextures` map, so async-loaded textures have no refcount, no
    // byte accounting in the cache, and are invisible to eviction.
    //
    // meshBudgetMB is the reverse: it bounds async-loaded meshes. So the two
    // budgets in this struct cover different halves of the loader, which is not
    // what the symmetry of their names suggests.
    //
    // That makes this budget weakest exactly where a residency budget earns its
    // keep — streaming. The real fix is to route the async drain through
    // `m_texCache.acquire()`, which merges the two dedup maps and is a design
    // change rather than a wiring one; until then this is accurate rather than
    // complete.
    int textureBudgetMB = 0;

    // ── Per-tag CPU memory ceilings, in MB. 0 = no budget (default) ─────────
    // Indexed by mem::Tag:
    //
    //     cfg.memBudgetMB[(size_t)mem::Tag::Animation] = 64;
    //
    // SOFT, AND THE DIFFERENCE FROM THE TWO BUDGETS ABOVE IS THE WHOLE POINT.
    // meshBudgetMB and textureBudgetMB EVICT — exceeding them frees something.
    // This one only REPORTS: the allocator logs a warning the first time a tag
    // crosses its ceiling and then keeps allocating. It is a tripwire for "this
    // subsystem is bigger than I thought", not a limit, and nothing here will
    // ever fail an allocation to honour it.
    //
    // That is deliberate. A hard CPU cap means deciding what to do when a
    // gameplay allocation cannot be served, and "crash the game to respect a
    // number in a config file" is not an answer anyone wants. Reporting is.
    int memBudgetMB[(size_t)mem::Tag::Count] = {};
};

// Frame coordinator: owns platform, the ECS world + content systems, plugin
// lifecycle, gameplay tick, and the scene. Render-side state lives in m_renderer;
// the frame entry points forward to it so callers (EditorApp) are unchanged.
class EngineRuntime {
public:
    EngineRuntime();
    ~EngineRuntime();
    EngineRuntime(const EngineRuntime&)            = delete;
    EngineRuntime& operator=(const EngineRuntime&) = delete;

    // Default platform (Sdl3Platform — stock OS window). Pass your own
    // IPlatform to embed the engine elsewhere or run headless: a platform
    // whose nativeWindowHandle() is null skips renderer init entirely.
    bool init(const EngineConfig& cfg = {});
    bool init(const EngineConfig& cfg, std::unique_ptr<IPlatform> platform);
    void shutdown();

    // ── Project lifecycle ───────────────────────────────────────────────────
    // Projects can open at init (cfg.projectRoot / auto-detect) or later —
    // the editor hub boots projectless, then calls openProject() on pick.
    // Opening loads project.json, opens + scans the asset database, points
    // AssetService/SceneService at the project, and retitles the window.
    bool hasProject() const { return !m_project.projectRoot.empty(); }
    bool openProject(const std::filesystem::path& root);

    // ── Frame loop ──────────────────────────────────────────────────────────
    // The runtime owns the loop skeleton; the app supplies the per-frame body.
    //
    //   engine.run([&](float dt) {
    //       engine.tick(dt, view, proj);   // + whatever the app does
    //   });
    //
    // Apps that need finer control (the editor wraps the body with ImGui
    // begin/end) call the building blocks directly:
    //
    //   float dt;
    //   while (engine.frameBegin(dt)) {
    //       const bool present = engine.canPresent();   // false while unseen
    //       ...body (skip drawing when !present)...;
    //       engine.frameEnd(present);
    //   }
    //
    // frameBegin: paces (waiting on events while the window is unseen), polls
    // platform events, computes clamped dt, handles window resize, drains async
    // asset uploads. Returns false when the platform requests close. It does
    // not stop the frame while the window is unseen: the simulation keeps its
    // rate (DR-0040), so the host asks canPresent(). frameEnd(): presents
    // (bgfx::frame); frameEnd(false) ends the frame without presenting. run()
    // does all of this.
    //
    // `poll = false` is for a frame drawn from IPlatform's live-resize hook:
    // that hook runs INSIDE pollEvents (the OS's modal resize loop), so the
    // frame must not pump events again. Everything else is the same.
    bool frameBegin(float& dt, bool poll = true);
    // Sleeps until the next frame is due, at most about the display's refresh
    // rate (WO-061). frameBegin() calls it; a host with its own loop does not.
    // Does nothing headless.
    // While the window is unseen it waits on events until the next simulation
    // step, or 0.1 s with no simulation running.
    void paceFrame();
    // When the next frame is due, without waiting: for a host that schedules
    // its own frames (ENG_PACING_HOST). Call once a frame, at its end; it
    // advances the pacer. Headless: now.
    struct NextFrame {
        int64_t nowNs = 0, untilNs = 0;
        bool    unseen = false;
        double  seconds() const { return untilNs > nowNs ? (untilNs - nowNs) / 1e9 : 0.0; }
    };
    NextFrame planNextFrame();
    // The cap, changeable at any time (a game dropping to 30 on battery); it
    // starts as the project's graphics.maxFps. 0: none. unfocused 0: same.
    void setFrameCap(double fps, double unfocusedFps = 0) {
        m_capFps = fps; m_unfocusedCapFps = unfocusedFps; m_refreshReadNs = 0;
    }
    // Starts as the project's graphics.vsync.
    // To the renderer in use: the old interface's, or the contract's "present"
    // part. Kept, so a renderer attached later starts with it.
    void setVsync(bool on);
    double frameRate() const { return m_pacer.rate(); }   // the rate in use
    void frameEnd();
    void run(const std::function<void(float dt)>& frame);
    uint64_t framesPresented() const { return m_framesPresented; }   // frameEnd(true) calls

    // ── The step primitives (WO-070, the C API's engStep) ────────────────────
    // frameBegin() = pace + pump events + resize + dt + THIS.
    // engStep must not pump or wait (DR-0030: the host owns the loop), so it
    // calls the housekeeping on its own: profiler frame, frame arena, debug
    // draw reset, async uploads, residency sweep. It also applies a resize.
    void frameHousekeeping();
    // Whether the main window can show a frame now: false while it is unseen
    // (minimised, hidden or covered) or has a zero-size framebuffer. Headless: true (nothing to present, nothing
    // skipped). Applies a pending resize when it can.
    bool canPresent();
    // Ends the frame. present=false: the frame's lists are reset and the
    // profiler frame closes, but nothing is presented (a minimised window).
    void frameEnd(bool present);
    // tick(dt) without drawing: systems and simulation run, rendering is
    // skipped. What a frame is while the window cannot be seen: the simulation
    // keeps its rate (DR-0030).
    void tickNoRender(float dt);
    uint64_t simulationTicks() const { return m_simFrame; }

    // ── Simulation lifecycle ────────────────────────────────────────────────
    // Owns plugin sim broadcasts + the optional snapshot game world. A game
    // boots straight into simulation; the editor's Play button does the same
    // with Snapshot mode so editing state survives Stop.
    //
    //   InPlace  — simulate the runtime's own world (game usage: boot = play)
    //   Snapshot — serialize the world, simulate a fresh copy, restore on stop
    enum class SimMode { InPlace, Snapshot };

    bool startSimulation(SimMode mode = SimMode::InPlace);
    // From here on `w`'s entities count from a fixed id, far above the engine's
    // own types and systems. They used to follow on from those, so a build with
    // another set (no game UI) gave every entity another id, which scripts see
    // and contacts are ordered by (BUG-0308).
    static void startGameIds(flecs::world& w);
    void stopSimulation();
    // The session's seed: what its random numbers come from (a script's
    // math.random). Not set, each session draws its own, logs it, and a take
    // records it. Set (any value but 0), every later session uses that one;
    // 0 goes back to drawing. A running session keeps the one it has.
    void     setSimSeed(uint64_t seed) { m_nextSimSeed = seed; }
    uint64_t simSeed() const { return m_simSeed; }   // this session's, or the last one's
    // Plugin phases (update -> physics -> post-physics) on the sim world.
    // No-op unless simulating — the host decides pause by not calling it.
    void tickSimulation(float dt);

    // Where the player starts (WO-126, the editor's Play from Here): the
    // editor camera's eye, or a chosen entity's place, facing yaw (degrees
    // about +Y; 0 looks down -Z, 90 down -X). Set before startSimulation,
    // which takes it for that session (a chosen entity becomes its copy in a
    // snapshot); the game reads it (engGetPlayStart) and decides. Without
    // one, a session starts as its scene says. Stop forgets it.
    struct PlayStart {
        float position[3] = {0, 0, 0};
        float yawDegrees = 0;
        bool fromCamera = true;       // the camera's eye, not an entity's place
        flecs::entity_t entity = 0;   // the chosen entity; 0 for the camera, or one not found
    };
    void setPlayStart(const PlayStart* start) { m_nextPlayStart = start ? *start : PlayStart{}; m_hasNextPlayStart = start != nullptr; }
    const PlayStart* playStart() const { return m_simulating && m_hasPlayStart ? &m_playStart : nullptr; }

    bool          simulating() const { return m_simulating; }
    // Paused, the simulation takes no step: the fixed-step systems, physics,
    // animation and the simulation clock stand still, while frames, rendering,
    // the per-frame systems and the UI go on. Input is folded per frame, as
    // with no simulation, and the look made while paused is dropped, so
    // nothing pressed or moved in a pause menu reaches the first step after
    // it. Starting or stopping a simulation unpauses it.
    void          setSimulationPaused(bool paused);
    bool          simulationPaused() const { return m_simPaused; }
    // The world being simulated: the snapshot game world if one exists,
    // otherwise the runtime's own world. Always safe to call.
    flecs::world& simWorld() { return m_gameWorld ? *m_gameWorld : m_ecs; }

    // ── Per-frame work ──────────────────────────────────────────────────────
    // Game-facing tick: gameplay systems + simulation + primary-camera render
    // to the backbuffer. Returns false if no primary Camera entity was found
    // (systems still ticked; nothing rendered).
    bool tick(float dt);
    // A frame is drawn only for a reason (runtime/still_frame.h): with none,
    // tick(dt) draws nothing, frameEnd presents nothing, and the host waits
    // for input instead of pacing (waitWhileStill). Off by default; a
    // program's engine turns it on (the C API), the editor has its own.
    void setDrawOnlyOnChange(bool on) { m_drawOnChange = on; }
    // The last tick(dt) found nothing to draw.
    bool frameWasStill() const { return m_frameStill; }
    // Why the last frame was drawn (StillFrame's reason); nullptr when still
    // or when the check is off.
    const char* drawReason() const { return m_drawOnChange ? m_still.why() : nullptr; }
    // How long a still frame may wait for input: until the keep-alive frame,
    // the UI's own wake-up, or a tenth of a second while loads or main-thread
    // callbacks are pending (nothing else would wake the loop for them).
    // A running simulation is not stopped by a still picture: it wakes for
    // its next step, no sooner than the frame cap allows.
    double stillWaitSeconds();
    // Waits that long for an event (they are held for the next pump).
    void waitWhileStill();
    // Editor/custom-camera tick: systems + render with explicit matrices into
    // the offscreen scene framebuffer. Does NOT tick simulation.
    void tick(float dt, const float view[16], const float proj[16], bool pauseSystems = false);

    void resize(int w, int h);
    void createSceneFB(int w, int h) { m_renderer->createSceneFB(w, h); }

    // GPU-typed accessors (scene/game color textures, etc.) live on
    // renderer() — EngineRuntime's own API names no bgfx types (audit A.1).
    void renderGameView(const float view[16], const float proj[16],
                        const float clearColor[4], flecs::world* gameWorld = nullptr) {
        m_renderer->renderGameView(view, proj, clearColor, gameWorld);
    }
    int sceneW() const { return m_renderer->sceneW(); }
    int sceneH() const { return m_renderer->sceneH(); }

    // The INTERFACE, not the concrete renderer. In a headless process this is a
    // NullRenderer, so every diagnostic below reports "nothing" rather than the
    // caller needing to ask whether a renderer exists.
    IRenderer&       renderer()     { return *m_renderer; }
    // The renderer behind the contract (EngineConfig::rendererContract):
    // waiting for the world it reads until attachContractRenderer, then live.
    bool rendererBehindContract() const { return m_contractPending || m_rendererDriver; }
    bool contractRendererPending() const { return m_contractPending; }
    // Makes it over `world` (the C world of simWorld()) and the window: the
    // engine's host, uploads off, the window surface, GameUi on it. False
    // with why; the frame then draws nothing.
    bool attachContractRenderer(EngWorld* world, std::string& why);
    // The world it reads ends (engDestroyWorld): the game UI goes (that
    // world's panels and images, whichever renderer draws them), and the
    // renderer behind the contract with its window surface, waiting again for
    // the next world. Kept, it read the ended world and drew nothing of the
    // next, and its panels held the limit (BUG-0298).
    void detachContractRenderer();
    RendererDriver* rendererDriver() { return m_rendererDriver.get(); }
    EngSurface windowSurface() const { return m_windowSurface; }
    // The C world of a flecs world, for the renderer to read Play's snapshot
    // world (contract 7's set_world): the C API's, which is above the runtime.
    // Set, a snapshot Play switches the renderer to that world once it has
    // started, and back to the attached world before it ends (the editor).
    struct ContractWorlds {
        std::function<EngWorld*(flecs::world&)> acquire;
        std::function<void(EngWorld*)> release;
    };
    void setContractWorlds(ContractWorlds w) { m_contractWorlds = std::move(w); }
    // The views of the next frame behind the contract, the host's (the
    // editor's Scene and Game Views) in place of the primary camera's over the
    // window. Copied; taken by that frame.
    void setHostViews(const EngRenderView* views, uint32_t count) { m_hostViews.assign(views, views + count); }
    // The surface a game's UI draws over behind the contract: the window's
    // (0), or another (the editor's Game View).
    void setGameUiSurface(EngSurface s);
    // The primary camera of the world being simulated (simWorld()) as a view
    // of `surface`, with its grade; false when there is none or no renderer
    // behind the contract. The runtime's camera query, dropped when Play ends.
    bool primaryView(EngSurface surface, EngRenderView& out);
    // The last frame behind the contract was refused by the renderer (logged).
    bool contractFrameDropped() const { return m_contractFrameFailed; }
    uint64_t contractFrames() const { return m_contractFrames; }   // handed to it, presented or not
    IPlatform&       platform()     { return *m_platform; }
    bool             headless() const { return m_headless; }
    // A game's UI (WO-067, docs/contracts/game-ui.md), made on the first call
    // with the default font. Null with no window, in a build without game UI,
    // or when libgui refused (logged once). Main thread only.
    GameUi*          gameUi();
    // The host's input for the game's UI (setInputFromHost), in the game
    // screen's units: routed as the window's own would be. Dropped when no
    // game has made its UI. Empties `events`.
    void routeGameUiEvents(std::vector<uiin::Event>& events);
    // Frames the game's UI has been on screen in; 0 with none made.
    uint64_t gameUiFramesShown() const;
    // The game's screen when it is not this runtime's window: the editor's
    // Game View during Play. width x height in the game's logical units,
    // scale its pixels per unit. The screen UI is sized from it (eng_ui.h),
    // its panels are picked through it, and the renderer draws the screen UI
    // into the Game View. clearGameScreen: the window is the screen again.
    struct GameScreen { float width = 0.0f, height = 0.0f, scale = 1.0f; };
    void setGameScreen(const GameScreen& s);
    void clearGameScreen();
    const GameScreen* gameScreen() const { return m_hasGameScreen ? &m_gameScreen : nullptr; }
    // The screen in logical units and pixels per unit: the game screen when
    // set, else the window's.
    void screenMetrics(float& width, float& height, float& scale);
    // The host owns the window's input (the editor, which takes the
    // window's events and sets the cursor itself): set before gameUi() first
    // makes the game's UI. Its events then arrive only through
    // routeGameUiEvents, and the game's engSetCursorCaptured is a wish the
    // host reads (gameCursorWish) instead of a change to the cursor.
    void setInputFromHost(bool on);
    // What the game asked of the cursor this session: false in `asked` when
    // it never said (the host then decides alone).
    bool gameCursorWish(bool& asked) const;
    RuntimeContext&  ctx()          { return *m_ctx; }
    ProjectContext&  project()      { return m_project; }
    static constexpr float kSimDt = 1.0f / 60.0f;   // fixed simulation step
    assetlib::AssetRegistry& assetLib() { return m_assetLib; }
    // A mesh's local bounds by handle id, GPU buffers or not (a body that fits
    // its mesh, RigidBody::fitToMesh). False for a mesh with none.
    bool meshBounds(uint32_t mesh, float lo[3], float hi[3]) const {
        bx::Vec3 a{0, 0, 0}, b{0, 0, 0};
        if (!m_assets.meshBounds(MeshHandle{mesh}, a, b)) return false;
        lo[0] = a.x; lo[1] = a.y; lo[2] = a.z;
        hi[0] = b.x; hi[1] = b.y; hi[2] = b.z;
        return true;
    }
    // Sizes every body that fits its mesh (RigidBody::fitToMesh) from that
    // mesh now, as physics does when it makes one: the editor, before a save,
    // so a host without the mesh reads the same sizes. One entity, or (0)
    // all of them. Returns how many changed.
    uint32_t fitBodiesToMeshes(flecs::world& world, flecs::entity_t only = 0);
    // meshBounds as a function, for navbake.
    std::function<bool(uint32_t, float*, float*)> meshBoundsFn() const;   // navbake::BoundsFn

    // Bakes the navigation mesh from the world's STATIC bodies, as physics
    // makes them, sensors left out (runtime/nav_bake.h says what counts).
    // Replaces the mesh there was. NoGeometry: no static body; Failed:
    // Recast made nothing walkable (the log says why). Both leave no mesh.
    enum class NavBake { Baked, NoGeometry, Failed };
    NavBake bakeNavMesh(flecs::world& world, const nav::BuildConfig& cfg);
    // The world's navigation mesh from the scene's NavMesh (WO-125): what a
    // simulation starts with, before any kit runs. False, and no mesh, when
    // the scene has none or it does not load (logged); a mesh older than the
    // static bodies loads, with a warning.
    bool loadNavMesh(flecs::world& world);
    // The next area: every scene loaded now (the one the simulation started
    // with included) is unloaded and `cookedPath` loaded in their place, with
    // its navigation mesh, or none. What the game made itself stays: its
    // player, and what it carries. The next is loaded first: one that does not
    // load changes nothing. Its handle, or 0 with the reason in `why`.
    uint32_t changeScene(const char* cookedPath, std::string* why = nullptr);
    nav::NavService& navMesh() { return m_nav; }

    // Plugins — register via plugins().add(...) after init(), then call
    // attachPlugins() once. detachAll happens automatically in shutdown().
    PluginRegistry&  plugins()      { return m_plugins; }
    // Providers — which ones this build has, by kind and name (WO-076).
    // init() registers the runtime's renderers and checks the renderer choice;
    // addProviders() (plugins/stock_plugins.h) registers the build's list and
    // adds the chosen ones. A host may add its own, or inject() one, before.
    providers::Registry&       providerRegistry()       { return m_providers; }
    const providers::Registry& providerRegistry() const { return m_providers; }
    // Why init() or addProviders() refused, by name; empty when nothing was.
    const std::string& bootError() const { return m_bootError; }
    // Why the last startSimulation() returned false (empty: it did not).
    const std::string& simulationError() const { return m_simError; }
    void setBootError(std::string why) { m_bootError = std::move(why); }
    // Checks every provider choice in the project (and the overrides) against
    // the registry: an unknown kind, an unknown name, a value that is not a
    // name. Fills `why` with the first refusal. init() checks kinds and the
    // renderer only (renderersOnly); addProviders() checks all of them.
    bool checkProviderChoices(std::string& why, bool renderersOnly = false) const;
    // The renderers this build has: `forward-bgfx` (not in a server build) and
    // `none`. Called from the build's provider list.
    static void registerRenderers(providers::Registry& r);
    // The chosen renderer's name, after init().
    const std::string& rendererName() const { return m_rendererName; }
    // The last provider resolution as a table: what was chosen for this
    // machine, by which key, and why every other provider was not.
    const std::string& providerResolution() const { return m_providerResolution; }
    // The tick's command buffer. Gameplay submits here instead of mutating
    // simulation state directly; see runtime/sim_command.h.
    simcmd::Buffer&  commands()     { return m_commands; }

    // ── The tick's intents — what controllers ASKED for ─────────────────────
    // Sampled ONCE PER TICK inside the fixed step, before onUpdate, so a
    // controller reading this is tick-driven by construction rather than
    // reading a device at render rate and feeding the result into simulation.
    // See runtime/sim_intent.h for why this is a second record and not a
    // replacement for the command buffer.
    simintent::Buffer&    intents()   { return m_intents; }
    // The actions sampled into Intent::held/pressed/released, in bit order.
    // A game declares its list once; the order is the bit index, and the set's
    // declarationHash travels with a recorded stream so a mismatch is detected.
    simintent::ActionSet& actionSet() { return m_actionSet; }
    // Whose intent the engine samples from the local device each tick. 0 (the
    // default) means none — a headless server, or a host feeding intent from
    // the network instead. EntityId::value, not a flecs id.
    void     setLocalController(uint64_t entityId) { m_localController = entityId; syncTickLook(); }
    uint64_t localController() const { return m_localController; }
    // Replay capture. Off by default: recording every tick of a long session
    // is only wanted by a test, a replay tool or a netcode client.
    void  setCommandRecording(bool on, size_t ticks = 4096);

    // ── Takes: record a session, replay it, get the same world (R1) ─────────
    // See runtime/take.h for what a take is and the rules a replayable session
    // depends on.
    //
    // startTakeRecording: a SNAPSHOT session, before its first tick. Snapshot
    // because the take's start IS the snapshot Play loads; before the first
    // tick because a take that began mid-session would claim a start its first
    // recorded tick did not come from. During a replay it records that: the same
    // start, seed and intents with this build's results, for a take whose game
    // has changed on purpose.
    bool       startTakeRecording();
    take::Take stopTakeRecording();          // valid after stopSimulation too
    bool       takeRecording() const { return m_takeRecording; }
    // True when the action list changed after the take captured its hash — a
    // name declared after onSimulationStart (lazily, in onUpdate). Existing
    // bits stay valid (declare appends), but the late names are covered by no
    // check: a replay declaring different late names is not refused. Warned
    // once; reset when recording or a replay starts, kept after it stops.
    bool       takeActionListChanged() const { return m_takeActionListChanged; }

    // Starts a Snapshot session from take.start with the device sampler OFF and
    // the recorded intents fed in at the same point in the step, comparing each
    // tick's command digest and world hash with the recording. Refused while a
    // session runs, and refused if the take's action list or fixed step differ
    // from this runtime's — replaying intent bits against a different action
    // list would act on the wrong actions and look like a logic bug.
    bool startReplay(const take::Take& take);
    struct ReplayStatus {
        enum class Divergence { None, Commands, World, Malformed };
        bool       active   = false;   // a replay session is running
        bool       complete = false;   // every recorded tick was compared
        uint64_t   ticksCompared      = 0;
        uint64_t   firstDivergentTick = 0;   // 0 = none (ticks count from 1)
        Divergence kind = Divergence::None;
    };
    const ReplayStatus& replayStatus() const { return m_replayStatus; }
    bool  commandRecording() const { return m_cmdRecording; }
    // Composed movements actually driven into physics since the session began,
    // and commands that named an entity nothing could resolve. Diagnostics, and
    // the difference between "the tick submitted commands" and "the simulation
    // acted on them" — a test that can only see the first is measuring the
    // buffer rather than the subsystem.
    uint64_t movesDispatched() const { return m_movesDispatched; }
    // Commands of ANY kind that named an entity nothing could resolve (it was
    // `movesUnresolved`, which undersold it once the physics verbs counted too).
    uint64_t commandsUnresolved() const { return m_commandsUnresolved; }
    // Movement and physics-verb commands accepted with NO physics backend
    // attached — recorded, and impossible to execute. Teleports still run.
    uint64_t physicsCommandsUndeliverable() const { return m_physicsCmdsUndeliverable; }
    uint64_t teleportsDispatched() const { return m_teleportsDispatched; }
    // SetVelocity / Impulse / Jump commands executed this session.
    uint64_t physicsCommandsDispatched() const { return m_physicsCmdsDispatched; }
    // The authority backstop: who wrote a pose field physics owns. Compiled out
    // in release (ENGINE_TRANSFORM_AUTHORITY 0); a backstop, not the mechanism —
    // stages 1-3a removed the reasons to write these fields at all.
    authority::Watcher& transformAuthority() { return m_authority; }
    // One recorded tick: what was ASKED, what it was TOLD to do, and WHICH
    // tick it was. Both records, because they answer different questions —
    // replay needs the commands, rollback needs the intents (sim_intent.h).
    struct RecordedTick {
        uint64_t                        tick = 0;   // m_simFrame at execution
        // ── The action list those intent bits were declared against ─────────
        // Intent::held/pressed/released are BIT INDICES into ActionSet's
        // declaration order, so they mean nothing without the list that
        // assigned them. sim_intent.h says the hash "travels with a recorded
        // stream" so a replay against a different list is a DETECTED mismatch
        // rather than a controller acting on the wrong bits — which would
        // present as a logic or physics bug and be debugged as one. It was
        // computed and unit-tested for sensitivity, and then not attached to
        // anything: this is what makes the claim true.
        //
        // 0 when the game declared no actions, which is distinct from any real
        // hash for the same reason tick numbering starts at 1.
        uint64_t                        actionHash = 0;
        std::vector<simintent::Intent>  intents;
        std::vector<simcmd::SimCommand> cmds;
    };
    // The tick recorded `ticksAgo` steps back (0 = the tick just completed).
    // `tick == 0` means the slot is empty: recording was off, or that depth is
    // older than the ring — tick numbering starts at 1 so the two are distinct.
    const RecordedTick& recordedTick(size_t ticksAgo) const;
    KitHost&         kits()         { return m_kits; }   // manifest kits + load status
    // Mid-play single-kit control (Plug-in Manager Load/Unload buttons).
    // No-ops while not simulating — kits only exist during Play.
    bool kitLoad(const std::string& name) {
        if (!m_simulating) return false;
        if (!m_kits.loadOne(name, m_project, m_plugins, *m_ctx, simWorld())) return false;
        reflected::applyPending(simWorld());   // scene data waiting for its types
        return true;
    }
    bool kitUnload(const std::string& name) {
        return m_simulating && m_kits.unloadOne(name, m_plugins);
    }
    void attachPlugins();
    SkeletonRegistry& skeletons()  { return m_skeletons; }
    AnimClipRegistry& clips()      { return m_clips; }
    ClipLibrary&      clipLibrary();   // standalone-clip loader + bind cache
    PrimitiveLibrary& primitives() { return m_primitives; }
    // A built-in mesh by name ("cube", "plane", "sphere"); invalid when there
    // is none (headless, or no such name). For callers outside src/render.
    MeshHandle primitiveMesh(const std::string& name) const { return m_primitives.byName(name); }
    // Per-frame transient allocator — reset at the start of every frame.
    // Memory is valid ONLY within the current frame (see core/frame_arena.h).
    mem::FrameArena&  frameArena() { return m_frameArena; }
    input::InputManager& inputManager() { return m_input; }
    LutLibrary&          luts()         { return m_luts; }
    // True when the window really is an extended-range surface (stage C).
    bool                 hdrOutputActive() const { return m_hdrOutput; }
    InputLatencyChannel* inputLatency() { return m_inputLatency.get(); }
    // Frame-time distribution — the "is there actually a hitch?" channel.
    // Reports at shutdown on its own; grab it to dump mid-run or export CSV.
    FrameStatsChannel*   frameStats()   { return m_frameStats.get(); }
    // Immediate-mode debug lines — queue via engineDraw*/this, drawn this frame,
    // cleared at the next frameBegin.
    dbg::DebugDraw&   debugDraw()  { return m_debugDraw; }
    AssetService&   assetService() { return *m_assetService; }
    SceneService&   sceneService() { return *m_sceneService; }
    int             width()  const { return m_width; }
    int             height() const { return m_height; }
    float           fov()    const { return m_fov; }

private:
    // Platform — abstract; default is Sdl3Platform, swappable at init()
    std::unique_ptr<IPlatform> m_platform;
    // gameUi(): owned, deleted in shutdown() before the renderer and the
    // window. A pointer in every build, so this header's layout never depends
    // on ENGINE_WITH_GAME_UI (a server's runtime.cpp is built without it).
    GameUi* m_gameUi = nullptr;
    bool    m_gameUiFailed = false;
    bool    m_uiInputFromHost = false;
    bool    m_gameUiStopping = false;   // stopSimulation, while the kits stop
    bool    m_hasGameScreen = false;
    GameScreen m_gameScreen;
    void    finishUiFrame();   // frameEnd(): before the renderer's frame
    // Lifecycle guards — misuse (tick before init, double attach, ...) is
    // reported loudly instead of corrupting state silently.
    bool  m_initialized     = false;
    bool  m_pluginsAttached = false;
    bool  m_headless = false;
    bool  m_openAssetDatabase = true;
    int   m_width  = 1280;
    int   m_height = 720;
    float m_fov    = 60.0f;

    // Frame-loop timing
    std::chrono::steady_clock::time_point m_lastFrameTime;
    bool m_firstFrame = true;
    FramePacer m_pacer;                 // paceFrame()
    double     m_capFps = 0, m_unfocusedCapFps = 0;
    bool       m_pacedFocused = true;
    int64_t    m_refreshReadNs = 0;     // when the display's rate was last read
    int64_t    m_trimNs = 0;            // when mem::trim() last ran (frameHousekeeping)
    uint64_t   m_framesPresented = 0;   // frameEnd(true) calls, for tests
    int  m_residencyTick = 0;   // frames since the last eviction sweep

    // Content systems — stable addresses, declared before m_ctx and m_renderer.
    PrimitiveLibrary m_primitives;
    // Declared IMMEDIATELY before m_ecs: member-init order sequences the
    // flecs allocator hook ahead of the first world construction (M.6).
    bool m_flecsHooked = engine_detail::ensureFlecsAllocatorHooked();
    flecs::world     m_ecs;
    AssetRegistry    m_assets;
    TextureRegistry  m_textures;
    MaterialRegistry m_materials;
    SkeletonRegistry m_skeletons;
    AnimClipRegistry m_clips;
    ProjectContext   m_project;
    content::MountHold m_mount;   // the project's packs, from openProject to shutdown
    // Asset database (SQLite, WAL) — read connection for the main thread.
    // CookService and other writers open their own connections.
    assetlib::AssetRegistry m_assetLib;

    std::unique_ptr<AssetService>   m_assetService;
    std::unique_ptr<SceneService>   m_sceneService;
    std::unique_ptr<ScriptHost>     m_scriptHost;   // canonical script surface
    std::unique_ptr<MemoryChannel>  m_memChannel;   // profiler memory channel
    std::unique_ptr<ClipLibrary>    m_clipLibrary;  // standalone-clip loader/cache
    std::unique_ptr<AnimService>    m_animService;  // gameplay anim control (IAnimService)
    nav::NavService                 m_nav;          // engine navmesh (Recast/Detour)
    std::unique_ptr<RuntimeContext> m_ctx;

    // Render subsystem — owns the device + all render state. Declared after the
    // systems it borrows, so it is destroyed before them.
    //
    // A POINTER TO THE INTERFACE, not a Renderer by value, and never null: boot
    // installs either a Renderer or a NullRenderer before anything can call
    // through it. That is what deleted the `if (!m_headless)` guards around
    // render calls — the runtime no longer decides whether a renderer is there,
    // only what it does. See docs/rhi/headless.md §4 for the 480 KB/s leak that
    // design produced.
    //
    // It also means runtime.h names no concrete renderer, so this header no
    // longer reaches a graphics API even transitively (G1c, pinned by
    // tests/headless_include_probe.cpp).
    std::unique_ptr<IRenderer> m_renderer;
    // ── The renderer behind the contract (WO-099) ──
    void contractFrame(bool present);   // frameEnd's extract and present
    bool m_contractPending = false;
    const EngRendererProvider* m_contractProvider = nullptr;
    bool m_contractHdr = false;   // the game asked for an HDR window (EngineConfig::hdrOutput)
    std::unique_ptr<RendererHost> m_rendererHost;
    std::unique_ptr<RendererDriver> m_rendererDriver;
    bool m_vsync = true;   // what setVsync last asked
    EngSurface m_windowSurface = 0;
    EngSurface m_gameUiSurface = 0;   // 0: the window's
    EngWorld* m_contractWorld = nullptr;   // attachContractRenderer's
    EngWorld* m_playWorld = nullptr;       // Play's snapshot world, read while it lasts
    ContractWorlds m_contractWorlds;
    std::vector<EngRenderView> m_hostViews;
    EngRenderView m_contractView{};
    bool m_contractViewReady = false;
    uint64_t m_contractFrames = 0;
    bool m_contractFrameFailed = false;

    // Gameplay-tick query on the RENDERED world (simWorld(): the game world
    // during Snapshot play, the edit world otherwise). Cached per world and
    // reset in stopSimulation like the other world caches (audit H.2 — a
    // query built once on m_ecs left Snapshot-play spinners frozen).
    WorldQueryCache<Transform, const Spinner> m_spinnerQuery;

    // ── Interpolation-snapshot queries (Sim.prevSnapshot) ───────────────────
    // Two, because writing PrevTransform has two completely different costs.
    // Overwriting one that EXISTS is a plain memory write; ADDING one is a
    // structural change that moves the entity to another archetype and must go
    // through the deferred command buffer. The old code did the structural form
    // for every entity every fixed step, which measured 12.7 ms per step on a
    // 50 000-object scene — ~25 ms of a 34 ms frame (issues.md H.0).
    //
    // Cameras are excluded at the QUERY, not with a per-entity has<Camera>():
    // their rotation is late-latched at render rate in onFrame and must never be
    // dragged back by a lerp. Both are cached per world and reset in
    // stopSimulation with the others — a query outliving its world is a crash.
    WorldQueryCache<const Transform, PrevTransform> m_prevSnapQuery;   // overwrite
    WorldQueryCache<const Transform>                m_prevSnapAddQuery; // first step
    // A camera keeps no history: one given a Camera has it taken, so when the
    // Camera goes it is a newcomer above and starts from its pose. Kept, it
    // stayed what it was before the Camera until the entity next moved, and a
    // mesh on it was lerped from there every frame (BUG-0297). Matches
    // nothing in a game whose cameras stay cameras.
    WorldQueryCache<const Camera, const PrevTransform> m_prevCameraQuery;
    // What moved since the last step: the copy above visits only these once
    // the world has something to copy (frame-graph.md stage 0). 0: not yet,
    // and each step copies every Transform, which in an empty game is none.
    changes::StreamId m_prevStream = 0;
    uint64_t          m_prevStreamEpoch = 0;
    std::vector<changes::Change> m_prevChanges;
    void snapshotPrevTransforms(flecs::world& w);
    void endPrevStream(flecs::world& w);
    AnimatorSystem m_animatorSystem;
    PluginRegistry m_plugins;
    providers::Registry m_providers;
    std::string m_bootError;
    std::string m_simError;
    std::string m_rendererName;
    std::vector<std::pair<std::string, std::string>> m_providerOverrides;   // EngineConfig's
    std::string m_providerChoiceError;   // the last resolution's refusal, if any
    std::string m_providerResolution;    // the last resolution, as a table (for the log)
    bool        m_canRender = false;     // the platform has a window to draw to
    // The project's provider choice for this machine (WO-086), into
    // m_project.providers. Called at init (after the platform) and after every
    // project load. In a shipped game (ENGINE_PROVIDERS_FIXED) it only takes
    // engine_build's choice and the overrides.
    bool resolveProviderChoices(std::string& why);
    void abortInit();                    // undo a failed init (BUG-0076)
    KitHost        m_kits;              // project kits — dlopened lazily at Play
    PrimaryCameraFinder m_cameraFinder; // cached camera query (game tick)
    LutLibrary          m_luts;         // grading LUTs by path (colour stage B)
    bool                m_hdrOutput = false;  // extended-range window (stage C)
    // Two steps, not a frame counter: there is no render-frame count on the
    // runtime, and the state worth logging is the one AFTER a frame has been
    // presented — the swapchain format reaches the layer only then.
    bool                m_hdrFramePresented = false;
    bool                m_hdrSurfaceLogged  = false;
    mem::FrameArena     m_frameArena;   // per-frame transient allocator
    input::InputManager m_input;        // action layer over raw input
    std::unique_ptr<InputLatencyChannel> m_inputLatency;   // profiler channel
    std::unique_ptr<FrameStatsChannel>   m_frameStats;     // profiler channel
    float m_simAccumulator = 0.0f;
    float m_simAlpha = 1.0f;   // what the renderer was last given (StillFrame reads it)
    uint64_t m_inputTickEndNs = 0;     // the last fixed step's input boundary (sim_clock.h)
    dbg::DebugDraw      m_debugDraw;     // per-frame debug lines (engineDraw*)

    // Simulation state — game world only exists in Snapshot mode.
    bool                          m_simulating = false;
    bool                          m_simPaused = false;   // see setSimulationPaused
    PlayStart m_nextPlayStart, m_playStart;   // see setPlayStart
    bool m_hasNextPlayStart = false, m_hasPlayStart = false;
    StillFrame                    m_still;               // see setDrawOnlyOnChange
    bool                          m_drawOnChange = false;
    bool                          m_frameStill = false;
    bool                          m_lastUnseen = false;  // canPresent said no last time
    bool                          m_uploadDrained = false;
    std::unique_ptr<flecs::world> m_gameWorld;
    std::string                   m_simSnapshot;
    // Takes (R1). The override lets startReplay hand startSimulation the take's
    // start instead of snapshotting the edit world — one load path for both.
    uint64_t                       m_nextSimSeed = 0;   // setSimSeed; 0: drawn
    uint64_t                       m_simSeed = 0;
    bool                           m_takeRecording = false;
    take::Take                     m_take;
    bool                           m_replaying = false;
    take::Take                     m_replayTake;
    ReplayStatus                   m_replayStatus;
    std::vector<simintent::Intent> m_sampledThisTick;
    std::string                    m_snapshotOverride;
    bool                           m_useSnapshotOverride = false;
    uint64_t                       m_controllerBeforeReplay = 0;
    bool                           m_takeActionListChanged = false;
    double                        m_simElapsed = 0.0;  // script-facing sim clock
    uint64_t                      m_simFrame   = 0;
    EventSweeper                  m_eventSweeper;      // ages event components / tick

    // ── The tick command record ─────────────────────────────────────────────
    // What the simulation was TOLD to do, kept separate from the state it
    // produced. Submitted during onUpdate, sorted into a canonical order
    // before physics consumes it, recorded, then cleared.
    //
    // The ring is what makes replay and rollback ONE mechanism rather than
    // two: `same initial state + same commands => same resulting state` is the
    // invariant, and tests/determinism_gate_test.cpp already measures the
    // right-hand side. Bounded, because an unbounded record of a long session
    // is a leak with a respectable name.
    //
    // Each slot carries ITS TICK NUMBER. Indexing the ring by depth answers
    // "what did we do N ticks ago", which is what rollback wants — but a replay
    // file and a server resimulation both need (tick -> commands), and a tick
    // stream has GAPS: the accumulator runs zero fixed steps on some frames and
    // four on others, so depth cannot be converted to a tick after the fact
    // without assuming a regularity that a hitch destroys. m_simFrame is
    // already maintained; storing it is 8 bytes and makes this a record.
    simcmd::Buffer                m_commands;
    simintent::Buffer             m_intents;
    simintent::ActionSet          m_actionSet;
    // ── How many of m_actionSet's names belong to the HOST, not a session ────
    // Captured at startSimulation, restored at stopSimulation. Names declared
    // outside any session (a C++ host calling actionSet().declare) are a fixed
    // baseline; names declared inside one (a kit's onSimulationStart, through
    // engineIntentDeclareAction) are that session's and are dropped when it
    // stops.
    //
    // Without this the set was never cleared, so it grew with process HISTORY:
    // a session that declared "Jump", stopped, then a kit declaring "Fire" and
    // "Move" produced [Jump, Fire, Move] — Fire on bit 1 instead of 0, and a
    // declaration hash no fresh process could reproduce. Measured: that hash
    // differs from a fresh process's, and startReplay refuses a take whose hash
    // differs — so a take recorded that way could not be replayed in a new
    // process, which is the take's whole use case. Clearing outright would
    // have fixed that and broken every host that declares before a session;
    // scoping keeps both.
    size_t                        m_hostActionCount = 0;
    uint64_t                      m_localController = 0;
    // Reused across ticks so composing a tick's movement allocates nothing in
    // the steady state — the same reason the PrevTransform queries are cached.
    std::vector<simcmd::ResolvedMove> m_resolvedMoves;
    // EntityId::value -> flecs entity, filled ON DEMAND. findById is O(n) and
    // its own header says never to call it in a loop, so a tick driving k
    // characters would otherwise cost O(k*n). Memoised: O(n) the first time an
    // entity is commanded, O(1) after, and re-resolved if the entry goes stale.
    // Hashed rather than ordered on purpose — it is only ever looked up, never
    // iterated, so its order cannot reach the simulation (the same argument
    // JoltPlugin's m_charState is kept hashed under).
    std::unordered_map<uint64_t, flecs::entity_t> m_stableIdCache;
    uint64_t                      m_movesDispatched = 0;
    uint64_t                      m_commandsUnresolved = 0;
    uint64_t                      m_physicsCmdsUndeliverable = 0;
    uint64_t                      m_teleportsDispatched = 0;
    uint64_t                      m_physicsCmdsDispatched = 0;
    authority::Watcher            m_authority;
    std::vector<RecordedTick>     m_cmdRing;
    size_t                        m_cmdRingHead  = 0;
    bool                          m_cmdRecording = false;

    bool initRenderer(const EngineConfig& cfg);
    bool initSystems(const EngineConfig& cfg);
    void buildDefaultScene();
    void tickSystems(float dt, bool paused);
    // Spinner's one body — fixed step during a session, frame when previewing.
    void stepSpinners(flecs::world& w, float dt);
    // Copy this tick's commands into the replay ring. Called at the end of
    // every fixed step, before the buffer is cleared.
    void recordTickCommands();
    // Composes the tick's MoveContributions and drives the physics character
    // service once per entity, in ascending EntityId order.
    void dispatchMoves(flecs::world& w);
    // Device -> Intent, once per fixed step. See sim_intent.h. `lastOfFrame`:
    // this step is the frame's last, and takes all the look motion pumped.
    void sampleLocalIntent(bool lastOfFrame);
    // The input manager's tick-look queue is read only by sampleLocalIntent,
    // so it is on exactly while that can run: simulating, with a controller.
    void syncTickLook() { m_input.setTickLook(m_simulating && m_localController != 0); }
    // Replay: the recorded sampler output for this tick, in the sampler's place.
    void injectReplayIntents();
    // After the step: record, or compare against, this tick's two digests.
    void takeTick(flecs::world& w);
    // EntityId::value -> live entity, or an empty entity. See m_stableIdCache.
    flecs::entity resolveStableId(flecs::world& w, uint64_t id);
};
