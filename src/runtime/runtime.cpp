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
#include "components/rigid_body.h"
#include "components/transform_hierarchy.h"
#include "runtime/runtime.h"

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
    if (!m_initialized || m_headless || !m_platform || m_gameUiFailed) return nullptr;
    auto* ui = new GameUi(m_renderer.get(), m_platform.get(), engine_game_ui_font,
                          (size_t)engine_game_ui_font_size);
    if (!ui->ok()) {
        LOG_ERROR("UI", "no game UI: %s", ui->error().c_str());
        delete ui;
        m_gameUiFailed = true;
        return nullptr;
    }
    if (!ui->drawn())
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
        int ww = 0, wh = 0;
        m_platform->windowSize(ww, wh);
        if (ww <= 0 || wh <= 0) return false;
        float view[16], proj[16], clear[4];
        const float aspect = m_height > 0 ? float(m_width) / float(m_height) : float(ww) / float(wh);
        if (!m_cameraFinder.find(w, view, proj, aspect, clear, false)) return false;
        float panel[16];
        getWorldMatrix(e, panel);
        return uiPanelHit(view, proj, x / float(ww), y / float(wh), panel, bounded, t, u, v);
    });
    m_gameUi = ui;
    return m_gameUi;
#else
    return nullptr;   // built without game UI (ENGINE_WITH_GAME_UI)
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

uint32_t EngineRuntime::fitBodiesToMeshes(flecs::world& world, flecs::entity_t only) {
    uint32_t changed = 0;
    auto fit = [&](flecs::entity e, RigidBody& rb, const MeshRenderer& mr) {
        float lo[3], hi[3];
        if (!rb.fitToMesh || !mr.mesh.valid() || !meshBounds(mr.mesh.id, lo, hi)) return;
        RigidBody f = rb;
        if (!fitRigidBodyToBounds(f, {lo[0], lo[1], lo[2]}, {hi[0], hi[1], hi[2]})) return;
        if (std::memcmp(&f, &rb, sizeof f) == 0) return;
        rb = f;
        e.modified<RigidBody>();
        ++changed;
    };
    if (only) {
        flecs::entity e(world, only);
        RigidBody* rb = e.is_alive() ? e.try_get_mut<RigidBody>() : nullptr;
        const MeshRenderer* mr = rb ? e.try_get<MeshRenderer>() : nullptr;
        if (rb && mr) fit(e, *rb, *mr);
        return changed;
    }
    std::vector<flecs::entity> bodies;   // modified() is not for inside the iteration
    world.query_builder<const RigidBody, const MeshRenderer>().build().each(
        [&](flecs::entity e, const RigidBody&, const MeshRenderer&) { bodies.push_back(e); });
    for (flecs::entity e : bodies) fit(e, e.get_mut<RigidBody>(), e.get<MeshRenderer>());
    return changed;
}

EngineRuntime::NavBake EngineRuntime::bakeNavMesh(flecs::world& world, const nav::BuildConfig& cfg) {
    m_nav.clear();
    fitBodiesToMeshes(world);   // the sizes physics makes, whether or not it has yet
    std::vector<float> verts;
    std::vector<int> tris;
    // A box's 8 corners in the body's frame (center offset, unscaled), through
    // the entity's world matrix: scale, rotation and place, as physics has it.
    auto box = [&](const float wm[16], bx::Vec3 c, bx::Vec3 h) {
        const int base = (int)(verts.size() / 3);
        for (int i = 0; i < 8; ++i) {
            const bx::Vec3 local = {c.x + (i & 1 ? h.x : -h.x), c.y + (i & 2 ? h.y : -h.y), c.z + (i & 4 ? h.z : -h.z)};
            const bx::Vec3 p = bx::mul(local, wm);
            verts.insert(verts.end(), {p.x, p.y, p.z});
        }
        // Wound counter-clockwise seen from outside (Recast keeps the faces
        // that point up as walkable, the rest as walls).
        static const int faces[12][3] = {{0, 2, 1}, {1, 2, 3}, {4, 5, 6}, {5, 7, 6},   // -z, +z
                                         {0, 1, 4}, {1, 5, 4}, {2, 6, 3}, {3, 6, 7},   // -y, +y
                                         {0, 4, 2}, {2, 4, 6}, {1, 3, 5}, {3, 7, 5}};  // -x, +x
        for (const auto& f : faces) tris.insert(tris.end(), {base + f[0], base + f[1], base + f[2]});
    };
    world.query_builder<const RigidBody>().build().each([&](flecs::entity e, const RigidBody& rb) {
        if (rb.bodyType != PhysicsBodyType::Static || e.target(flecs::ChildOf)) return;   // physics makes no body for a child
        float wm[16];
        getWorldMatrix(e, wm);
        switch (rb.shape) {
        case PhysicsShape::Sphere: box(wm, rb.center, {rb.radius, rb.radius, rb.radius}); break;
        case PhysicsShape::Capsule: box(wm, rb.center, {rb.radius, rb.halfHeight + rb.radius, rb.radius}); break;
        default: box(wm, rb.center, rb.halfExtent); break;
        }
    });
    if (tris.empty()) return NavBake::NoGeometry;
    return m_nav.build(verts.data(), (int)(verts.size() / 3), tris.data(), (int)(tris.size() / 3), cfg) ? NavBake::Baked
                                                                                                          : NavBake::Failed;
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
    m_project = ProjectContext::load(root);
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
    // Same reason as in stopSimulation(): a queued main-thread callback may live
    // in a plugin about to be detached (and, for a kit, unloaded). Run it while
    // its code is still mapped — jobs::shutdown() below would otherwise drop
    // it (with a warning), and any pump in between would call into freed code.
    jobs::drainMain();
    m_plugins.detachAll(); // plugins may hold services — detach before teardown
    jobs::shutdown();      // after plugins: Jolt's adapter schedules here
    mem::shutdown();       // report-only: final per-tag residency dump
    m_clips.clear();
    m_skeletons.clear();
    m_materials.clear();
    m_textures.clear();
    m_assets.clear();
    m_renderer->shutdown();
    if (m_platform) { m_platform->shutdown(); m_platform.reset(); }
}
