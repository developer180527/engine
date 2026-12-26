// ── EngineRuntime — LIFECYCLE CORE ───────────────────────────────────────────
// EngineRuntime is an ORCHESTRATOR: it owns the subsystems and sequences
// them; it implements as little as possible itself. The implementation is
// split into phase TUs so no single file accretes into a god object:
//   runtime.cpp        — this file: construction, allocator hooks, project
//                        open, plugin attach, shutdown
//   runtime_boot.cpp   — init(): platform + renderer + systems + default scene
//   runtime_frame.cpp  — frameBegin/frameEnd/run/resize + tick entry points
//   runtime_sim.cpp    — play sessions, fixed-timestep loop, system tick
// NO <bgfx/bgfx.h> in any of them — GPU work goes exclusively through
// Renderer / PrimitiveLibrary (audit A.1).
#include "components/mesh_renderer.h"
#include "core/content/content_mount.h"
#include "components/rigid_body.h"
#include "components/transform_hierarchy.h"
#include "runtime/nav_bake.h"
#include "scene/dynamic_schema.h"   // base64
#include "runtime/runtime.h"
#include "runtime/renderer_driver.h"
#include "runtime/renderer_host.h"

#include "render/renderer_null.h"   // the ctor's default renderer
#include "core/logger.h"
#include "runtime/scripting/script_host.h"
#include "runtime/services/anim_service.h"
#include "runtime/scripting/engine_api_binding.h"
#include "runtime/mem_channel.h"
#include "runtime/frame_stats_channel.h"
#include "core/jobs/jobs.h"
#include "runtime/input/input_system.h"
#include "core/memory/mem.h"

#include <algorithm>
#include <cstring>
#include <filesystem>

#include "animation/clip_library.h"
#if ENGINE_WITH_GAME_UI
#include "runtime/ui/game_ui.h"
// The default font, embedded at build time (src/CMakeLists.txt, EmbedFile).
extern "C" const unsigned char engine_game_ui_font[];
extern "C" const unsigned long long engine_game_ui_font_size;
#endif

// ── flecs allocator → tagged heaps ──────────────────────────────────────────
// Hooked BEFORE any world exists: EngineRuntime's member-init list calls
// engine_detail::ensureFlecsAllocatorHooked() immediately before m_ecs
// constructs (see runtime.h). The default impls also maintain flecs's own
// counters (MemoryChannel reads them), so the replacements keep them alive.
namespace {

bool hookFlecsAllocator() {
    ecs_os_set_api_defaults();
    ecs_os_api_t api = ecs_os_api;
    api.malloc_ = [](ecs_size_t size) -> void* {
        ecs_os_api_malloc_count++;
        return mem::alloc((size_t)size, 16, mem::Tag::ECS);
    };
    api.calloc_ = [](ecs_size_t size) -> void* {
        ecs_os_api_calloc_count++;
        void* p = mem::alloc((size_t)size, 16, mem::Tag::ECS);
        if (p) std::memset(p, 0, (size_t)size);
        return p;
    };
    api.realloc_ = [](void* p, ecs_size_t size) -> void* {
        ecs_os_api_realloc_count++;
        if (!p) return mem::alloc((size_t)size, 16, mem::Tag::ECS);
        return mem::realloc(p, (size_t)size);
    };
    api.free_ = [](void* p) {
        ecs_os_api_free_count++;
        mem::free(p);
    };
    ecs_os_set_api(&api);
    return true;
}

} // namespace

namespace engine_detail {
// Sequenced from EngineRuntime's member-init list, immediately before m_ecs
// constructs — declaration order guarantees the hook precedes the first
// world. The old TU-global initializer only ordered correctly because
// EngineRuntime happened to be built inside main(); a static-duration
// flecs::world in any other TU would have raced it (audit M.6). Idempotent.
bool ensureFlecsAllocatorHooked() {
    static const bool hooked = hookFlecsAllocator();
    return hooked;
}
} // namespace engine_detail

// A NullRenderer from CONSTRUCTION, not from initRenderer(). The public API —
// resize(), createSceneFB(), renderGameView(), sceneW/H(), renderer() — all
// dereference m_renderer with no init guard, and the old `Renderer m_renderer`
// by value was safe to call at any point in the lifecycle. A unique_ptr is not.
//
// Our own boot path never exposed it (a failed platform init returns before
// initRenderer, and shutdown() early-returns on !m_initialized), but an EMBEDDER
// does: platform-embedder.md gives the host the window and the event loop, so a
// host resize callback arriving around a failed or in-progress init is exactly
// this hazard. initRenderer() replaces this; until then it is a working renderer
// that draws nothing, which makes "never null" a property of the type rather
// than an argument about ordering.
EngineRuntime::EngineRuntime()
    : m_renderer(std::make_unique<NullRenderer>()) {}
// RAII: an engine destroyed without shutdown() (a host's early error return)
// shuts down here. It was `= default`, and the worker threads still running
// into static destruction ended the process in std::terminate instead of its
// own exit code. shutdown() is idempotent, so a host that called it is
// unaffected. runtime_raii_exit_test holds it.
EngineRuntime::~EngineRuntime() { shutdown(); }

GameUi* EngineRuntime::gameUi() {
#if ENGINE_WITH_GAME_UI
    if (m_gameUi) return m_gameUi;
    if (!m_initialized || m_headless || !m_platform || m_gameUiFailed || m_gameUiStopping) return nullptr;
    // With the host's input there is no platform to take events from (nor
    // to set the cursor of): the host routes them in. Behind the contract it
    // draws through the driver alone (useDriver, now or at the attach): the
    // runtime's IRenderer there is a NullRenderer, never handed to it.
    auto* ui = new GameUi(rendererBehindContract() ? nullptr : m_renderer.get(),
                          m_uiInputFromHost ? nullptr : m_platform.get(),
                          engine_game_ui_font, (size_t)engine_game_ui_font_size);
    if (!ui->ok()) {
        LOG_ERROR("UI", "no game UI: %s", ui->error().c_str());
        delete ui;
        m_gameUiFailed = true;
        return nullptr;
    }
    if (m_rendererDriver)
        ui->useDriver(m_rendererDriver.get(), m_gameUiSurface ? m_gameUiSurface : m_windowSurface, &m_ctx->materials);
    if (!ui->drawn() && !m_contractPending)   // a renderer still to attach draws it then
        LOG_WARN("UI", "game UI: this renderer draws no UI; frames are built and not shown");
    // A panel's pointer: the primary camera's ray through the window point,
    // against the panel entity's plane. Only in the world this runtime draws
    // (a panel in any other is not on screen, and its world may be gone).
    ui->setPicker([this](float x, float y, const GameUi::PanelPlace& place, bool bounded,
                         float& t, float& u, float& v) {
        if (place.world != &simWorld()) return false;
        flecs::world& w = simWorld();
        const flecs::entity e(w, (flecs::entity_t)place.entity);
        if (!e.is_alive() || !e.has<Transform>()) return false;
        float ww = 0, wh = 0, scale = 1;
        screenMetrics(ww, wh, scale);
        if (ww <= 0 || wh <= 0) return false;
        float view[16], proj[16], clear[4];
        const float aspect = m_hasGameScreen || m_height <= 0 ? ww / wh : float(m_width) / float(m_height);
        if (!m_cameraFinder.find(w, view, proj, aspect, clear, false)) return false;
        float panel[16];
        getWorldMatrix(e, panel);
        return uiPanelHit(view, proj, x / ww, y / wh, panel, bounded, t, u, v);
    });
    m_gameUi = ui;
    return m_gameUi;
#else
    return nullptr;   // built without game UI (ENGINE_WITH_GAME_UI)
#endif
}

void EngineRuntime::setGameScreen(const GameScreen& s) {
    m_gameScreen = s;
    m_gameScreen.width = std::max(s.width, 1.0f);
    m_gameScreen.height = std::max(s.height, 1.0f);
    if (!(m_gameScreen.scale > 0.0f)) m_gameScreen.scale = 1.0f;
    m_hasGameScreen = true;
    m_renderer->setScreenUiOnGameView(true);
}

void EngineRuntime::clearGameScreen() {
    m_hasGameScreen = false;
    m_renderer->setScreenUiOnGameView(false);
}

void EngineRuntime::screenMetrics(float& width, float& height, float& scale) {
    if (m_hasGameScreen) {
        width = m_gameScreen.width; height = m_gameScreen.height; scale = m_gameScreen.scale;
        return;
    }
    int ww = 0, wh = 0, fw = 0, fh = 0;
    m_platform->windowSize(ww, wh);
    m_platform->framebufferSize(fw, fh);
    if (ww <= 0 || wh <= 0) { ww = fw; wh = fh; }   // no logical size: one unit per pixel
    const float sc = ww > 0 ? (float)fw / (float)ww : 1.0f;
    width = (float)std::max(ww, 1);
    height = (float)std::max(wh, 1);
    scale = sc > 0.0f ? sc : 1.0f;
}

void EngineRuntime::setInputFromHost(bool on) {
    m_uiInputFromHost = on;
    m_scriptHost->setCursorFromHost(on);
}

bool EngineRuntime::gameCursorWish(bool& asked) const {
    asked = m_scriptHost->cursorAsked();
    return m_scriptHost->cursorCaptured();
}

void EngineRuntime::routeGameUiEvents(std::vector<uiin::Event>& events) {
#if ENGINE_WITH_GAME_UI
    if (m_gameUi) m_gameUi->routeWindowEvents(events);
#endif
    events.clear();
}

uint64_t EngineRuntime::gameUiFramesShown() const {
#if ENGINE_WITH_GAME_UI
    return m_gameUi ? m_gameUi->framesShown() : 0;
#else
    return 0;
#endif
}

void EngineRuntime::finishUiFrame() {
#if ENGINE_WITH_GAME_UI
    if (m_gameUi) m_gameUi->frameDone();
#endif
}

void EngineRuntime::attachPlugins() {
    if (!m_initialized) {
        LOG_ERROR("Runtime", "attachPlugins() before init()");
        return;
    }
    if (m_pluginsAttached) {
        LOG_WARN("Runtime", "attachPlugins() called twice — ignoring "
                 "(plugins added later need manual onAttach)");
        return;
    }
    m_pluginsAttached = true;
    m_plugins.attachAll(*m_ctx);
}

// Out-of-line: ClipLibrary is forward-declared in the header (it pulls Assimp,
// which the kit-facing header surface must not).
ClipLibrary& EngineRuntime::clipLibrary() { return *m_clipLibrary; }

navbake::BoundsFn EngineRuntime::meshBoundsFn() const {
    return [this](uint32_t mesh, float lo[3], float hi[3]) { return meshBounds(mesh, lo, hi); };
}

uint32_t EngineRuntime::fitBodiesToMeshes(flecs::world& world, flecs::entity_t only) {
    return navbake::fitBodies(world, meshBoundsFn(), only);
}

EngineRuntime::NavBake EngineRuntime::bakeNavMesh(flecs::world& world, const nav::BuildConfig& cfg) {
    switch (navbake::bake(world, cfg, meshBoundsFn(), m_nav)) {
    case navbake::Result::Baked: return NavBake::Baked;
    case navbake::Result::NoGeometry: return NavBake::NoGeometry;
    default: return NavBake::Failed;
    }
}

bool EngineRuntime::loadNavMesh(flecs::world& world) {
    m_nav.clear();
    flecs::entity found;
    const NavMesh* nm = nullptr;
    world.each([&](flecs::entity e, const NavMesh& n) {
        if (!found && !n.mesh.empty()) { found = e; nm = &n; }
    });
    if (!found) return false;
    std::vector<uint8_t> bytes;
    std::string why;
    if (!EntitySerde::dyn::unbase64(nm->mesh, bytes) || !m_nav.load(bytes.data(), bytes.size(), &why)) {
        LOG_ERROR("Nav", "the scene's navigation mesh was not loaded: %s; bake it again",
                  why.empty() ? "not base64" : why.c_str());
        return false;
    }
    if (navbake::sourceHash(world, navbake::configOf(*nm)) != nm->sourceHash)
        LOG_WARN("Nav", "the scene's navigation mesh is older than its static bodies or settings: bake it again "
                        "(Edit > Bake Navigation)");
    LOG_INFO("Nav", "navigation mesh from the scene: %d polygons", m_nav.polygons());
    return true;
}

uint32_t EngineRuntime::changeScene(const char* cookedPath, std::string* why) {
    auto no = [&](std::string text) -> uint32_t { if (why) *why = std::move(text); return 0; };
    if (!m_simulating) return no("no simulation is running");
    flecs::world& world = simWorld();
    if (world.is_deferred()) return no("not while a query is being iterated: from a system's step, or after its loop");
    // The next first: a scene that does not load changes nothing.
    const std::vector<uint32_t> before = m_sceneService->handles();
    const uint32_t next = m_sceneService->loadScene(cookedPath);
    if (!next) return no(std::string("the scene '") + (cookedPath ? cookedPath : "") + "' did not load (see the log)");
    for (uint32_t h : before) m_sceneService->unloadScene(h);
    // The next scene's navigation mesh, or none: the last one's ground is gone.
    loadNavMesh(world);
    LOG_INFO("Scene", "changed to %s: %u entities", cookedPath, m_sceneService->sceneEntityCount(next));
    return next;
}

bool EngineRuntime::openProject(const std::filesystem::path& root) {
    namespace fs = std::filesystem;
    if (!m_initialized) {
        // init() calls this internally AFTER systems exist but BEFORE the
        // flag flips — allow that path; reject true pre-init external calls.
        if (!m_assetService) {
            LOG_ERROR("Project", "openProject() before init()");
            return false;
        }
    }
    if (!fs::exists(root / "project.json")) {
        LOG_WARN("Project", "No project.json at: %s", root.string().c_str());
        return false;
    }
    // Read, and refused by name, before anything of the open project is let go.
    ProjectContext next = ProjectContext::load(root);
    if (!next.errors.empty()) {
        LOG_ERROR("Project", "%s cannot open: %s", root.string().c_str(), next.errorText().c_str());
        return false;
    }
    // Every read from here on goes through the mount (WO-128): the project's
    // packs when it is a shipped game, its loose files otherwise. Mounted
    // again only for another folder, so the C API's early mount is kept.
    {
        std::string why;
        if (!m_mount.take(root, why)) {
            LOG_ERROR("Project", "the content of %s is damaged: %s", root.string().c_str(), why.c_str());
            return false;
        }
        content::installAssetlibReader();
    }
    m_project = std::move(next);
    if (m_scriptHost) m_scriptHost->setTimeLimit(m_project.scripting.timeLimitSeconds);
    // The provider choice again, for this project; the host's overrides
    // outlive a reload (WO-076). A refusal is kept for addProviders() to report.
    { std::string why;
      if (!resolveProviderChoices(why)) LOG_ERROR("Providers", "%s", why.c_str()); }
    LOG_INFO("Project", "Opened: %s", m_project.projectRoot.string().c_str());
    // The editor boots projectless — input bindings arrive WITH the project.
    m_input.loadProjectBindings(m_project.projectRoot);
    if (m_clipLibrary) {
        // Packaged clips (a shipped build has no registry) live here...
        m_clipLibrary->setCacheRoot(m_project.projectRoot / ".cache" / "anim");
        // ...and in a project the registry knows where each clip was cooked
        // (WO-016). The path a scene or the asset browser hands over may be
        // absolute; the registry keys by project-relative path.
        if (m_openAssetDatabase)
            m_clipLibrary->setCookedLocator([this](const std::string& source) -> fs::path {
                std::error_code ec;
                fs::path rel(source);
                if (rel.is_absolute()) rel = fs::relative(rel, m_project.projectRoot, ec);
                if (ec || rel.empty()) return {};
                const auto rec = m_assetLib.findBySourcePath(rel.generic_string());
                if (!rec || rec->state != assetlib::AssetState::Ready || rec->cookedPath.empty()) return {};
                return m_project.projectRoot / ".cache" / rec->cookedPath;
            });
    }

    // Asset database — open + scan so handles resolve immediately.
    const auto cacheRoot = m_project.projectRoot / ".cache";
    if (m_openAssetDatabase) {
        const auto dbPath = cacheRoot / "registry.db";
        fs::create_directories(cacheRoot);
        if (m_assetLib.open(dbPath)) {
            int n = 0;
            if (fs::exists(m_project.assetsRoot))
                n = m_assetLib.scan(m_project.assetsRoot, m_project.projectRoot);
            LOG_INFO("AssetLib", "Registry ready — %zu asset(s), %d new/updated",
                     m_assetLib.all().size(), n);
        } else {
            LOG_WARN("AssetLib", "Could not open registry at: %s",
                     dbPath.string().c_str());
        }
    }

    // Point the content services at the project.
    if (m_assetService) {
        m_assetService->setAssetLib(&m_assetLib);
        m_assetService->setProjectRoot(m_project.projectRoot);
    }
    // Cooked shaders resolve by NAME from .cache/shaders — no registry lookup,
    // because a shipped dist has none (engine_player sets
    // openAssetDatabase=false and resolves everything by baked paths).
    m_renderer->setShaderCacheRoot(cacheRoot);

    if (m_sceneService) m_sceneService->setCacheRoot(cacheRoot);
    if (m_platform)     m_platform->setTitle(m_project.name);
    return true;
}

void EngineRuntime::shutdown() {
    if (!m_initialized) return;   // idempotent / never-initialized safe
    m_initialized = false;
    if (m_memChannel) { prof::Profiler::get().removeChannel(m_memChannel.get());
                        m_memChannel.reset(); }
    if (m_inputLatency) { prof::Profiler::get().removeChannel(m_inputLatency.get());
                          m_inputLatency.reset(); }
    // Frame-time distribution, printed once at exit: every windowed app gets
    // the report without its own code, and it is the only place present/vsync
    // cost is real. Report BEFORE unregistering.
    if (m_frameStats) {
        if (prof::Profiler::get().enabled() && m_frameStats->totalFrames() > 0)
            m_frameStats->logDistribution("shutdown");
        prof::Profiler::get().removeChannel(m_frameStats.get());
        m_frameStats.reset();
    }
    stopSimulation();      // broadcasts onSimulationStop if still running
    engineApiBindHost(nullptr);
    engineInputBindManager(nullptr);
    // Unbind before the owners die: a kit ticking during shutdown would
    // otherwise submit into a destroyed renderer or a freed arena.
    engineMemBindFrameArena(nullptr);
    engineDrawSubmitBindRenderer(nullptr);
    m_input.shutdown();
#if ENGINE_WITH_GAME_UI
    delete m_gameUi;   // releases its atlas from the renderer, before the renderer goes
#endif
    m_gameUi = nullptr;
    m_gameUiFailed = false;
    // The renderer behind the contract, after the UI it drew and before the
    // registries its host reads.
    m_rendererDriver.reset();
    m_rendererHost.reset();
    m_windowSurface = 0;
    m_contractPending = false;
    // Same reason as in stopSimulation(): a queued main-thread callback may live
    // in a plugin about to be detached (and, for a kit, unloaded). Run it while
    // its code is still mapped — jobs::shutdown() below would otherwise drop
    // it (with a warning), and any pump in between would call into freed code.
    jobs::drainMain();
    m_plugins.detachAll(); // plugins may hold services — detach before teardown
    jobs::shutdown();      // after plugins: Jolt's adapter schedules here
    // The asset loads' own thread, which is not the pool's: it reads through
    // the mount released below, so it stops here, not in ~AssetService.
    if (m_assetService) m_assetService->stopWorker();
    mem::shutdown();       // report-only: final per-tag residency dump
    m_clips.clear();
    m_skeletons.clear();
    m_materials.clear();
    m_textures.clear();
    m_assets.clear();
    // The project's asset database, after everything that reads it: a stopped
    // engine holds no file of its project (Windows refuses to delete one).
    if (m_assetService) m_assetService->setAssetLib(nullptr);
    m_assetLib.close();
    m_renderer->shutdown();
    if (m_platform) { m_platform->shutdown(); m_platform.reset(); }
    // The project's packs, open since it was mounted: an engine that has shut
    // down holds no file of its project. Windows refuses to delete an open
    // file, so a shipped game's folder could not be removed (WO-157). Only this
    // runtime's share: another engine may be reading them (BUG-0304).
    m_mount.release();
}
