// ── EngineRuntime — SIMULATION phase ─────────────────────────────────────────
// One of runtime's four phase TUs (boot / frame / sim / lifecycle core in
// runtime.cpp). Play-session lifecycle (start/stop, snapshot worlds), the
// fixed-timestep loop, and the per-frame system tick.
// NO <bgfx/bgfx.h> — sim never touches the GPU.
#include "runtime/runtime.h"
#include "runtime/sim_clock.h"
#include "runtime/sim_classification.h"
#include "runtime/sim_command.h"
#include "runtime/sim_hash.h"
#include "runtime/take.h"
#include "core/logger.h"
#include "runtime/scripting/script_host.h"
#include "runtime/scripting/script_services.h"
#include "core/jobs/jobs.h"
#if ENGINE_WITH_GAME_UI
#include "runtime/ui/game_ui.h"
#endif
#include "runtime/input/input_system.h"
#include "runtime/renderer_driver.h"
#include "runtime/services/asset_service.h"
#include "runtime/services/scene_service.h"

#include <exception>
#include <bx/math.h>

#include "assets/asset_storage.h"
#include "scene/scene_serializer.h"
#include "scene/reflected_serde.h"
#include "components/meta_registry.h"
#include "components/prev_transform.h"
#include "components/change_stream.h"     // declared writes (WO-072)
#include "components/camera.h"
#include "components/entity_id.h"
#include "core/transform.h"
#include "scene/entity_serializer.h"
#include "scene/extensions.h"

void EngineRuntime::startGameIds(flecs::world& w) {
    constexpr uint32_t kFirst = 1u << 16;
    ecs_entity_range_set(w, ecs_entity_range_new(w, kFirst, 0));
}

bool EngineRuntime::startSimulation(SimMode mode) {
    if (!m_initialized) {
        m_simError = "startSimulation() before init()";
        LOG_ERROR("Sim", "%s", m_simError.c_str());
        return false;
    }
    if (m_simulating) return true;
    m_simError.clear();
    // Lifecycle order is onAttach -> onSimulationStart; broadcasting sim
    // start to plugins whose onAttach never ran silently violates it. The
    // class enforces every other lifecycle rule loudly — this one too
    // (audit M.5).
    if (!m_pluginsAttached)
        LOG_WARN("Sim", "startSimulation() before attachPlugins() — plugins "
                 "will receive onSimulationStart without onAttach (lifecycle "
                 "violation; call attachPlugins() first)");

    // Before anything is made in the world: its handles are counted from the
    // seed, and a plugin, kit or script may draw a number as it starts. A
    // replay's is the take's; a drawn one is said, so a run seen once can be
    // asked for again (setSimSeed).
    if (m_replaying)        m_simSeed = m_replayTake.seed;
    else if (m_nextSimSeed) m_simSeed = m_nextSimSeed;
    else {
        m_simSeed = generateEntityId();   // 64 random bits, never 0
        LOG_INFO("Sim", "seed %llu", (unsigned long long)m_simSeed);
    }
    m_scriptHost->setSimSeed(m_simSeed);
    if (mode != SimMode::Snapshot) m_ecs.set<SimRandom>({m_simSeed, {}});

    if (mode == SimMode::Snapshot) {
        AssetStorage storage{m_assets, m_textures, m_materials,
                             &m_skeletons, &m_clips};
        // A replay starts from the TAKE's snapshot, not from the edit world as
        // it is now — which may have changed since the take was recorded.
        m_simSnapshot = m_useSnapshotOverride
                      ? m_snapshotOverride
                      : SceneSerializer::saveToString(m_ecs, storage);
        m_gameWorld   = std::make_unique<flecs::world>();
        // Fresh world: engine schemas must exist before the snapshot populates
        // it, or engine reflected components would all land in Pending.
        MetaRegistry::registerAll(*m_gameWorld);
        simhash::registerClassification(*m_gameWorld);
        m_gameWorld->set<SimRandom>({m_simSeed, {}});
        // BEFORE the snapshot is loaded (BUG-0062). The animator's palette
        // release hook is world state, flecs cannot set a hook on a component
        // already in use, and loadIntoWorld puts SkinnedMesh on every skinned
        // entity — so installing it lazily at the first tick aborted Snapshot
        // Play of any scene with an animated character.
        m_animatorSystem.prepareWorld(*m_gameWorld);
        startGameIds(*m_gameWorld);
        SceneSerializer::loadIntoWorld(m_simSnapshot, *m_gameWorld, storage);
        // Scenes loaded while it runs go into this world, not the edited one
        // (BUG-0265), and the snapshot is a loaded scene of its own, so a
        // game can unload it or change it for the next (changeScene).
        std::vector<uint64_t> started;
        m_gameWorld->each([&](flecs::entity e, const EntityId&) { started.push_back(e.id()); });
        m_sceneService->enterWorld(*m_gameWorld);
        m_sceneService->adopt("the scene Play started with", std::move(started));
    }
    // Where the player starts, if the host said: a chosen entity is the
    // snapshot's copy of it, found by its stable id.
    m_hasPlayStart = std::exchange(m_hasNextPlayStart, false);
    m_playStart = m_nextPlayStart;
    if (m_hasPlayStart && m_playStart.entity && m_gameWorld) {
        const flecs::entity chosen(m_ecs, m_playStart.entity);
        const EntityId* id = chosen.is_alive() ? chosen.try_get<EntityId>() : nullptr;
        flecs::entity copy;
        if (id) m_gameWorld->each([&](flecs::entity e, const EntityId& c) { if (!copy && c.value == id->value) copy = e; });
        m_playStart.entity = copy ? copy.id() : 0;
    }

    m_simulating = true;
    m_simElapsed = 0.0;
    m_simFrame   = 0;
    // A fresh session starts with the window shut: between sessions, and
    // between ticks, a submission has no tick to belong to.
    m_commands.clear();
    m_commands.setSubmissionOpen(false);
    // Fresh session, fresh accumulator: a stop mid-step left a stale
    // fraction that fired the new session's first fixed step early and
    // handed the renderer a non-zero interpolation alpha on frame one
    // (visible jump) — audit H.5.
    m_simAccumulator = 0.0f;
    m_simPaused = false;
    // Bind the script surface to the sim world BEFORE plugins start — Lua
    // instantiates script instances during broadcastSimStart.
    m_scriptHost->setWorld(&simWorld());
    // Ids minted from here to Stop are the session's sequence, so a replay
    // mints the same ones (WO-097). Before any kit starts: a kit may spawn.
    simWorld().set<StableIdSequence>({});
    // Locomotion composes only while there is a fixed step to compose it in.
    // Unbound at stop, below, so the editor's preview keeps the direct path.
    m_scriptHost->setCommandBuffer(&m_commands);
    // Intents readable from kits (C ABI) and scripts (Lua) for the session —
    // what makes "simulation code reads intents" a rule code can follow.
    m_scriptHost->setIntentSource(&m_intents, &m_actionSet,
                                  [this](uint64_t id) { setLocalController(id); });
    // Everything declared so far is the host's baseline; what plugins and kits
    // declare from here (broadcastSimStart, below) is this session's, and
    // stopSimulation drops it. See EngineRuntime::m_hostActionCount.
    m_hostActionCount = m_actionSet.size();
    m_stableIdCache.clear();          // a new world reuses flecs ids
    m_movesDispatched = 0;
    m_commandsUnresolved = 0;
    m_teleportsDispatched = 0;
    m_physicsCmdsDispatched = 0;
    m_physicsCmdsUndeliverable = 0;
    m_intents.clear();
    m_intents.setSubmissionOpen(false);
    // A fresh session starts the look queue empty (off between sessions), so
    // tick one never gets the motion the mouse made while the editor was open.
    syncTickLook();
    m_authority.reset();
    m_scriptHost->beginSession();   // invalidate entity refs from prior runs
    // Lazily dlopen the project's kits and attach them — they join the registry
    // BEFORE the broadcast so their onSimulationStart fires with everyone else.
    // The scene's navigation mesh, before a kit runs: one that bakes its own
    // (engNavBuild) replaces it, and one that asks for paths finds it (WO-125).
    loadNavMesh(simWorld());
    m_kits.start(m_project, m_plugins, *m_ctx);
    m_plugins.broadcastSimStart(simWorld());
    // Kits have now registered their component schemas (attach/sim-start) —
    // apply scene data that was waiting for those types. The editor world gets
    // a pass too: kit onAttach registers against it, so after the first Play
    // the editor can author/inspect kit components directly.
    reflected::applyPending(simWorld());
    if (m_gameWorld) reflected::applyPending(m_ecs);
    // The snapshot was loaded before the kits started, so its kit components
    // were kept until they registered (adoptKept): what is kept now, no kit
    // of this run claims.
    EntitySerde::reportKept(simWorld(), "Play, with the project's kits started");
    // The project's extensions, now that its kits have registered their
    // components (scene/extensions.h). A required one missing refuses the run by
    // name; the scene's data for it is kept either way.
    {
        const auto& x = m_project.extensions;
        if (!x.malformed.empty()) {
            m_simError = "project.json \"extensions\": " + x.malformed.front();
            for (std::size_t i = 1; i < x.malformed.size(); ++i) m_simError += "; " + x.malformed[i];
            LOG_ERROR("Sim", "simulation refused: %s", m_simError.c_str());
            stopSimulation();
            return false;
        }
        if (!x.required.empty() || !x.used.empty()) {
            const extensions::Missing miss = extensions::check(
                simWorld(), EntitySerde::schemas(), x.required, x.used);
            for (const std::string& u : miss.used)
                LOG_WARN("Sim", "extension \"%s\" (used by this project) is not in this "
                         "build or its kits — its components are kept, and do nothing; "
                         "available: %s", u.c_str(), miss.have.c_str());
            if (!miss.required.empty()) {
                std::string names;
                for (const std::string& r : miss.required) names += (names.empty() ? "" : ", ") + r;
                m_simError = "the project requires extension(s) " + names
                           + ", which neither this build nor its kits provide; available: "
                           + miss.have;
                LOG_ERROR("Sim", "simulation refused: %s", m_simError.c_str());
                stopSimulation();
                return false;
            }
        }
    }
    // Every component is classified (sim_hash.h), or the run is refused: one
    // that is not is invisible to a take's world hash, so a replay would say
    // "the same" without having looked at it (WO-143).
    if (std::vector<std::string> unknown; !simhash::auditCoverage(simWorld(), unknown)) {
        std::string names;
        for (const std::string& u : unknown) names += (names.empty() ? "" : ", ") + u;
        m_simError = "component(s) not classified as simulation state or exempt from it: " + names
                   + " (simhash::declare or simhash::exempt, runtime/sim_hash.h)";
        LOG_ERROR("Sim", "simulation refused: %s", m_simError.c_str());
        stopSimulation();
        return false;
    }
    // Scripts last: their onStart may use any kit's components, and the scene's
    // data for them. A refused session, above, never starts one.
    try {
        m_scriptHost->startScripts(simWorld());
    } catch (const std::exception& e) {
        LOG_ERROR("Script", "starting the scripts threw: %s", e.what());
    } catch (...) {
        LOG_ERROR("Script", "starting the scripts threw an unknown exception");
    }
    // Behind the contract, the renderer reads the snapshot world while it
    // lasts (contract 7): the Scene and Game Views show the game being played.
    if (m_gameWorld && m_rendererDriver && m_contractWorlds.acquire) {
        m_playWorld = m_contractWorlds.acquire(*m_gameWorld);
        std::string why;
        if (m_playWorld && m_rendererDriver->setWorld(m_playWorld, why) != ENG_OK) {
            LOG_ERROR("Renderer", "the renderer cannot read the Play world: %s; it shows the edited one", why.c_str());
            if (m_contractWorlds.release) m_contractWorlds.release(m_playWorld);
            m_playWorld = nullptr;
        }
    }
    LOG_SUCCESS("Sim", "Simulation started (%s)",
                mode == SimMode::Snapshot ? "snapshot" : "in-place");
    return true;
}

void EngineRuntime::stopSimulation() {
    if (!m_simulating) return;
    m_plugins.broadcastSimStop();
    // The session's own action names end with it, so the next session's list —
    // and its declaration hash — depends on what THAT session declares, not on
    // every session this process has run. The host's baseline stays.
    m_actionSet.truncate(m_hostActionCount);
    // ── Deferred callbacks run BEFORE the code they live in is unmapped ──────
    // engineJobsOnMain lets a kit defer work to the main thread, and the queue
    // holds a function pointer INTO the kit's dylib. pumpMain() only runs in
    // tickSystems, so anything queued after this frame's pump was still sitting
    // there when m_kits.stop() dlclosed the library — and the next frame's pump
    // jumped into unmapped memory. Draining here runs it while the kit is still
    // loaded, which is both safe and what the caller asked for.
    jobs::drainMain();
    // A host's game UI (the editor's Play) ends with the session: what it
    // showed must not stay over the Game View once Play stops, and its last
    // frame may hold paint callbacks in a kit about to be unloaded. While
    // the kits stop, none is made again (gameUi() says null).
    if (m_uiInputFromHost) {
        m_gameUiStopping = true;
#if ENGINE_WITH_GAME_UI
        delete m_gameUi;
#endif
        m_gameUi = nullptr;
    }
    // Kits detach + dlclose AFTER the stop broadcast (so onSimulationStop has
    // fired on them) and before the sim world is torn down below.
    m_kits.stop(m_plugins);
    m_gameUiStopping = false;
    m_scriptHost->forgetCursorWish();   // the next session asks afresh
    m_scriptHost->setWorld(nullptr);            // C API + Lua go dormant
    // The snapshot world dies below — drop every cached query against it
    // (a future world could reuse the same address and false-match).
    m_cameraFinder.reset();
    m_eventSweeper.reset();                     // release queries before world dies
    m_animatorSystem.resetWorldCache();
    m_renderer->resetWorldCaches();
    m_spinnerQuery.reset();          // sim-world query — world dies below
    endPrevStream(simWorld());       // before the world dies, or the editor's keeps paying
    m_prevSnapQuery.reset();         // ditto: PrevTransform snapshot queries
    m_prevSnapAddQuery.reset();
    m_prevCameraQuery.reset();
    m_scriptHost->setPhysicsService(nullptr);
    m_scriptHost->setAudioService(nullptr);
    m_scriptHost->setCommandBuffer(nullptr);   // no fixed step, no composition
    m_scriptHost->setIntentSource(nullptr, nullptr, nullptr);
    m_stableIdCache.clear();                   // entries point into a dead world
    if (!m_gameWorld) {                        // in place: back to random ids for editing
        m_ecs.remove<StableIdSequence>();
        m_ecs.remove<SimRandom>();
    }
    m_authority.reset();                       // its query outlives the world otherwise
    if (m_gameWorld) m_sceneService->leaveWorld();   // its scenes' assets; the edited world's scenes back
    // The renderer back on the attached world while the snapshot still lives:
    // set_world ends what it made through the one it leaves.
    if (m_playWorld) {
        std::string why;
        if (m_rendererDriver && m_contractWorld && m_rendererDriver->setWorld(m_contractWorld, why) != ENG_OK) {
            // It would read a world about to end: it goes, as engDestroyWorld's does.
            LOG_ERROR("Renderer", "the renderer cannot leave the Play world: %s; it is let go", why.c_str());
            detachContractRenderer();
        }
        if (m_contractWorlds.release && m_playWorld) m_contractWorlds.release(m_playWorld);
        m_playWorld = nullptr;
    }
    m_gameWorld.reset();
    m_simSnapshot.clear();
    m_simulating = false;
    m_simPaused = false;
    m_hasPlayStart = false;
    syncTickLook();
    // A take outlives its session (stopTakeRecording returns it after this);
    // recording and replay do not.
    m_takeRecording = false;
    if (m_replaying) m_localController = m_controllerBeforeReplay;
    m_replayTake    = {};           // a loaded take is not kept past its replay
    m_replaying     = false;
    m_replayStatus.active = false;
    LOG_SUCCESS("Sim", "Simulation stopped");
}

void EngineRuntime::setSimulationPaused(bool paused) {
    if (!m_simulating || paused == m_simPaused) return;
    m_simPaused = paused;
    m_simAccumulator = 0.0f;
}

// The top of a step: each moving entity's Transform into its PrevTransform,
// what the renderer interpolates from. An entity that did not move since the
// last step has the two equal already, so once anything exists to copy, a
// Transform stream says which moved and only those are visited: a 50 000-entity
// world with a quarter moving copied all 50 000 every step (frame-graph.md,
// stage 0). Until then every Transform is visited, which in an empty game is
// none and makes no stream (empty_game_budget_test). The copy is in place, and
// a MARKED write (WO-072): only rows whose history moves are reported.
void EngineRuntime::snapshotPrevTransforms(flecs::world& w) {
    changes::Streams* streams = changes::Streams::of(w.c_ptr());
    if (m_prevStream && (!streams || streams->epoch() != m_prevStreamEpoch)) m_prevStream = 0;   // another world
    const changes::Marks<PrevTransform> prevMarks(w);
    auto copy = [&prevMarks](flecs::entity e, const Transform& t, PrevTransform& p) {
        if (prevMarks.on() && !samePose(t, p)) prevMarks.entity(e.id());
        p.position = t.position;
        p.rotation = t.rotation;
        p.scale    = t.scale;
    };
    bool any = false;
    if (m_prevStream) {
        if (m_prevChanges.size() < 1024) m_prevChanges.resize(1024);
        const flecs::id_t camera = w.id<Camera>();
        for (;;) {
            const uint32_t n = streams->read(m_prevStream, m_prevChanges.data(), (uint32_t)m_prevChanges.size());
            for (uint32_t i = 0; i < n; ++i) {
                if (m_prevChanges[i].kind == changes::Kind::Removed) continue;
                const flecs::entity e(w, m_prevChanges[i].entity);
                if (!e.is_alive() || e.has(camera)) continue;
                const Transform* t = e.try_get<Transform>();
                PrevTransform* p = t ? e.try_get_mut<PrevTransform>() : nullptr;
                if (p) copy(e, *t, *p);   // none yet: given one below
            }
            if (n < m_prevChanges.size()) break;
        }
    } else {
        m_prevSnapQuery.get(w, [](auto& b) { b.template without<Camera>(); })
            .each([&](flecs::entity e, const Transform& t, PrevTransform& p) { any = true; copy(e, t, p); });
    }
    // Newcomers: the only structural add, and normally none. Deferred: set<>
    // during iteration is structural. Cached (WorldQueryCache), so finding
    // none costs nothing however many Transform tables exist.
    auto& addQ = m_prevSnapAddQuery.get(w, [](auto& b) {
        b.template without<PrevTransform>().template without<Camera>(); });
    auto& camQ = m_prevCameraQuery.get(w);
    w.defer_begin();
    addQ.each([&any](flecs::entity e, const Transform& t) {
        any = true;
        e.set<PrevTransform>({ t.position, t.rotation, t.scale });
    });
    camQ.each([](flecs::entity e, const Camera&, const PrevTransform&) { e.remove<PrevTransform>(); });
    w.defer_end();
    if (any && !m_prevStream) {
        // From now on, what moved. Its first read is every Transform (ADDED),
        // copied again next step: once, and equal.
        changes::Streams& st = changes::Streams::ensure(w.c_ptr());
        m_prevStream = st.subscribe(w.id<Transform>());
        m_prevStreamEpoch = st.epoch();
    }
}

void EngineRuntime::endPrevStream(flecs::world& w) {
    if (!m_prevStream) return;
    if (changes::Streams* st = changes::Streams::of(w.c_ptr()); st && st->epoch() == m_prevStreamEpoch)
        st->unsubscribe(m_prevStream);
    m_prevStream = 0;
}

void EngineRuntime::tickSimulation(float dt) {
    if (!m_simulating) return;
    flecs::world& w = simWorld();

    // Hot-reload any kit whose .so changed on disk — before the broadcasts, so
    // the registry is stable while they iterate.
    m_kits.poll(dt, m_plugins, *m_ctx, w);

    // Script-facing frame state + late service discovery (physics/audio
    // publish refs into the sim world during their onSimulationStart).
    if (const PhysicsServiceRef* pr = w.try_get<PhysicsServiceRef>())
        m_scriptHost->setPhysicsService(pr->svc);
    if (const AudioServiceRef* ar = w.try_get<AudioServiceRef>())
        m_scriptHost->setAudioService(ar->svc);

    // ── FIXED-TIMESTEP simulation ───────────────────────────────────────────
    // Gameplay/scripts/physics step at a constant kSimDt regardless of frame
    // rate: stable integration, deterministic sim, and tick-aligned
    // InputSnapshots (the netcode contract). Accumulator pattern; clamped so
    // a hitch can't death-spiral into ever more catch-up steps. Rendering
    // still runs per frame off the latest state (interpolation between the
    // last two sim states is the planned follow-up); camera look stays fresh
    // via the late-latch channel.
    // Paused: no step, and no time owed for the pause when it ends.
    m_simAccumulator = m_simPaused ? 0.0f : m_simAccumulator + dt;
    if (m_simAccumulator > 4.0f * kSimDt) m_simAccumulator = 4.0f * kSimDt;
    // The frame's one clock reading: when input was pumped. Each step's input
    // window ends where sim_clock.h says, so the step reads no clock (DET-01)
    // and a catch-up frame hands each step its own slice of the input.
    const uint64_t pumpNs = m_input.lastPumpNs();
    while (m_simAccumulator >= kSimDt) {
        m_simAccumulator -= kSimDt;
        m_inputTickEndNs = simclock::inputTickEndNs(pumpNs, m_simAccumulator, m_inputTickEndNs);
        // Age event components BEFORE any broadcast: a message written last tick
        // is guaranteed present for this whole tick regardless of who wrote or
        // reads it first (see event_sweeper.h), decoupling kits from load order.
        { ENGINE_PROFILE_SCOPE("Sim.events"); m_eventSweeper.sweep(w); }
        // Interpolation snapshot: remember where everything WAS before this
        // step so rendering can lerp. Cameras are excluded — their rotation
        // is late-latched at render rate (onFrame) and must not lag.
        { ENGINE_PROFILE_SCOPE("Sim.prevSnapshot"); snapshotPrevTransforms(w); }
        m_input.beginTick(m_inputTickEndNs);   // fold staged events -> snapshot
        m_simElapsed += kSimDt;
        ++m_simFrame;
        m_scriptHost->setFrame(kSimDt, m_simElapsed, m_simFrame);
        // Explicit phase order so script intent lands in the SAME physics
        // step: scripts set intent -> physics applies it -> contacts dispatch.
        // ── The command window ─────────────────────────────────────────────
        // Open ONLY across broadcastUpdate. A submission from onFrame or an
        // editor panel would otherwise land in whichever tick's buffer was
        // open when the caller ran, making the tick's command set depend on
        // the frame rate — BUG-0053's defect class inside the subsystem meant
        // to remove it. Outside this window submit() refuses and counts.
        // ── Device -> Intent, ONCE PER TICK ────────────────────────────────
        // Before onUpdate, so gameplay reads intent that was sampled at the
        // simulation's rate rather than a device at the frame's. This is what
        // stage 4 said it did not fix: CameraLook stopped the render-rate write
        // reaching hashed state, and the SIMULATION still read a frame-rate
        // accumulation. See runtime/sim_intent.h.
        m_intents.setSubmissionOpen(true);
        m_sampledThisTick.clear();
        // During a replay the recorded sampler output takes the sampler's place
        // — same point in the step, same buffer, same submission order — and
        // the device is not read at all.
        { ENGINE_PROFILE_SCOPE("Sim.intent");
          const bool lastOfFrame = m_simAccumulator < kSimDt;
          if (m_replaying) { injectReplayIntents();   // the device is not read, and
                             m_input.takeTickLook(input::InputManager::kAllLook, nullptr, nullptr); }  // not left to pile up
          else             sampleLocalIntent(lastOfFrame); }
        m_intents.sortForExecution();

        m_commands.setSubmissionOpen(true);
        // ── The authority baseline ─────────────────────────────────────────
        // Re-based around every LEGITIMATE writer and checked after every phase
        // that must not write, so a violation names the phase that made it
        // rather than "the world differs". See runtime/transform_authority.h.
        m_authority.rebase(w);
        { ENGINE_PROFILE_SCOPE("Sim.update");  m_plugins.broadcastUpdate(w, kSimDt); }
        m_commands.setSubmissionOpen(false);
        m_authority.check(w, "onUpdate");

        // ── The tick's commands become canonical HERE ───────────────────────
        // Everything gameplay asked for during onUpdate is now in the buffer,
        // and this puts it in an order that is a function of the commands —
        // (entity, source, kind, seq) — rather than of who submitted first.
        // That independence is the property last-writer-wins lacked.
        //
        // Ordered HERE rather than at the point of execution, deliberately: the
        // record and the execution must not be able to disagree, so what the
        // replay ring stores below is the sequence that actually ran. The
        // executor is dispatchMoves(), immediately after.
        m_commands.sortForExecution();

        // ── Stage 2: locomotion is COMPOSED, then dispatched ───────────────
        // Every MoveContribution aimed at a character folds into one movement
        // for that character, by the rule in runtime/move_compose.h, and the
        // physics service is called once per entity in ascending EntityId
        // order. Before this, JoltPlugin::charMove stored its argument and the
        // last caller in the tick erased the rest.
        // Teleport writes Transform, and legitimately: it is the command that
        // exists so gameplay does not have to write the field directly.
        { ENGINE_PROFILE_SCOPE("Sim.moves"); dispatchMoves(w); }
        m_authority.rebase(w);

        { ENGINE_PROFILE_SCOPE("Sim.physics"); m_plugins.broadcastPhysicsStep(w, kSimDt); }
        m_authority.rebase(w);          // physics owns these fields; it just wrote them
        { ENGINE_PROFILE_SCOPE("Sim.post");    m_plugins.broadcastPostPhysics(w); }
        m_authority.check(w, "onPostPhysics");

        // ── Gameplay clocks, at kSimDt, INSIDE the step ────────────────────
        // Both of these used to run once per FRAME with the frame's dt, so the
        // components they write — Transform for the spinner, Animator::time for
        // the animator — advanced at render rate. The same content simulated at
        // 1 frame/tick and 2 frames/tick produced different world state on the
        // very first tick.
        //
        // tests/determinism_gate_test.cpp measures BOTH, in separate tiers, and
        // both are in its gating lane. The spinner is what it found first, and
        // it is the engine's ONE demo gameplay system; the animator tier was
        // added afterwards, when a review pointed out that this comment had
        // been claiming measurement for a tier that did not exist.
        //
        // ADVANCE only. Sampling the pose is presentation and stays on the
        // frame (see AnimatorSystem::advance/sample) — which also means a hitch
        // that runs four fixed steps advances four clocks and samples one pose,
        // instead of doing the expensive half four times over.
        { ENGINE_PROFILE_SCOPE("Sim.spinner"); stepSpinners(w, kSimDt); }
        m_authority.check(w, "stepSpinners");
        { ENGINE_PROFILE_SCOPE("Sim.animClock");
          if (m_gameWorld) m_animatorSystem.advance(w, kSimDt);
          else             m_animatorSystem.advance(kSimDt); }
        // The flecs pipeline is part of the simulation, so it belongs here at a
        // fixed dt rather than outside at the frame's. Zero systems are
        // registered today, which is exactly why moving it is cheap now.
        { ENGINE_PROFILE_SCOPE("Sim.progress"); w.progress(kSimDt); }

        // Record what this tick was told to do, then start the next tick's
        // buffer empty. The ring is bounded; see EngineRuntime::m_cmdRing.
        // Before the buffers clear: the command digest is of this tick's
        // canonical record, and the world hash of the state it produced.
        { ENGINE_PROFILE_SCOPE("Sim.take"); takeTick(w); }
        recordTickCommands();
        m_commands.clear();
        // Intents stay open across onUpdate — a kit or an AI system submits its
        // own alongside the sampled one — and close with the tick.
        m_intents.clear();
    }

    m_input.endTicks();   // from here, actions answer for the frame
    // The leftover fraction; paused, the last step as it ended (0 would draw
    // the step before it).
    m_simAlpha = m_simPaused ? 1.0f : m_simAccumulator / kSimDt;
    m_renderer->setSimAlpha(m_simAlpha);

    // Render-rate hook: presentation work (late-latched camera) runs once
    // per FRAME with real dt, after the fixed steps — this is what keeps
    // look latency at frame rate even when sim ticks slower.
    { ENGINE_PROFILE_SCOPE("Sim.frame"); m_plugins.broadcastFrame(w, dt); }
    // Render rate, so a write here is frame-rate-coupled as well as
    // unauthorised — BUG-0053's class on top of an ownership violation.
    m_authority.check(w, "onFrame");

    // Snapshot mode runs in a separate world that tickSystems never touches —
    // run animation and the flecs pipeline here so play mode behaves exactly
    // like in-place simulation. (In-place mode: simWorld() == m_ecs, which
    // tickSystems already animates and progresses — don't double-tick.)
    if (m_gameWorld) {
        // SAMPLE only — the clock advanced inside the fixed loop above, and
        // m_gameWorld->progress() moved there with it. Calling tick() here
        // would advance Animator::time a second time, at frame rate, which is
        // the defect this change exists to remove.
        m_animatorSystem.sample(*m_gameWorld);
    }
}

// ONE body for the spinner, called from two places at two rates: the fixed step
// during a session, the frame when previewing in the editor. Two copies of this
// loop is how the two would drift — the same argument extraction makes for
// "ONE body, serial or parallel".
// ── The replay ring ─────────────────────────────────────────────────────────
// A bounded copy of what each recent tick was told to do. Bounded because an
// unbounded record of a long session is a leak with a respectable name; a ring
// is also exactly the shape rollback wants (re-simulate the last N ticks).
//
// OFF BY DEFAULT. Recording every tick costs a vector copy per tick and is only
// wanted by a test, a replay tool, or a netcode client — the same reasoning
// that keeps the profiler and the memory counters opt-in.
void EngineRuntime::setCommandRecording(bool on, size_t ticks) {
    m_cmdRecording = on;
    MEM_SCOPE(mem::Tag::Sim);
    m_cmdRing.assign(on ? (ticks ? ticks : 1) : 0, {});
    m_cmdRingHead = 0;
}

// ── Resolving a command's target ────────────────────────────────────────────
// Commands name entities by EntityId because a command stream outlives the
// process; the simulation needs the flecs entity. findById is O(n) and says in
// its own header never to call it in a loop, so this memoises.
//
// A cached entry can go stale two ways — the entity is destroyed, or its
// EntityId changes — and both are checked on every hit rather than trusted,
// because a stale hit would silently move the WRONG entity. That is a worse
// failure than the miss it saves.
flecs::entity EngineRuntime::resolveStableId(flecs::world& w, uint64_t id) {
    if (id == 0) return flecs::entity{};
    auto it = m_stableIdCache.find(id);
    if (it != m_stableIdCache.end()) {
        flecs::entity e = w.entity(it->second);
        if (e.is_alive()) {
            const EntityId* got = e.try_get<EntityId>();
            if (got && got->value == id) return e;
        }
        m_stableIdCache.erase(it);
    }
    flecs::entity found = findById(w, id);
    if (found) m_stableIdCache[id] = found.id();
    return found;
}

// ── Device -> Intent, once per fixed step ───────────────────────────────────
// The whole point of the layer: this runs INSIDE the fixed step, so what a
// controller reads is a function of the tick and not of how many frames the
// tick happened to be split into.
//
// It is a no-op until a game names its controller (setLocalController) — a
// headless server has no local device, and a host driving intent from the
// network wants to fill the buffer itself rather than have a device
// contribute alongside it.
void EngineRuntime::sampleLocalIntent(bool lastOfFrame) {
    if (m_localController == 0) return;

    simintent::Intent in{};
    in.entity = m_localController;
    in.source = 0;                       // simcmd::Source::Gameplay — the player

    // ── The look delta: this step's slice, by timestamp (WO-045) ────────────
    // NOT consumeLook(), which drains a cursor shared with kits, and no longer
    // a per-tick diff of lookTotal either. That was frame-rate independent
    // across ordinary frames, but the total grows at pump time, so in a
    // catch-up frame the first step took the whole frame's motion and the
    // rest took none: a heading that feeds movement turned in one step, not
    // three. The tick-look queue is this sampler's own (input_manager.h).
    //
    // A step that is NOT the frame's last takes the motion stamped inside its
    // window, as keys and buttons already do (WO-043). The LAST step takes all
    // that was pumped, including motion stamped after its boundary, which is
    // what diffing the total gave. An ordinary frame (one step) is therefore
    // unchanged, and look stays as late as it was.
    m_input.takeTickLook(lastOfFrame ? input::InputManager::kAllLook : m_inputTickEndNs,
                         &in.lookDx, &in.lookDy);

    // Axes and actions through the action map, so intent is in the GAME's terms
    // — a recorded stream survives a re-bind, and an AI can produce the same
    // struct with no device at all.
    m_input.axis2("Move", &in.moveX, &in.moveY);

    const auto& names = m_actionSet.names();
    for (size_t i = 0; i < names.size(); ++i) {
        const char* n = names[i].c_str();
        const uint32_t bit = 1u << i;
        if (m_input.actionDown(n))     in.held     |= bit;
        if (m_input.actionPressed(n))  in.pressed  |= bit;
        if (m_input.actionReleased(n)) in.released |= bit;
    }

    m_intents.submit(in);
    if (m_takeRecording) m_sampledThisTick.push_back(in);
}

// ── Takes (R1) ──────────────────────────────────────────────────────────────
bool EngineRuntime::startTakeRecording() {
    if (!m_simulating || !m_gameWorld) {
        LOG_ERROR("Take", "startTakeRecording() needs a SNAPSHOT session — a "
                  "take's start is the snapshot Play loads, and InPlace Play "
                  "has none");
        return false;
    }
    if (m_simFrame != 0) {
        LOG_ERROR("Take", "startTakeRecording() after tick %llu — a take must "
                  "begin before the first tick, or its start is not the state "
                  "its first recorded tick came from",
                  (unsigned long long)m_simFrame);
        return false;
    }
    if (m_replaying) {
        LOG_ERROR("Take", "cannot record a take during a replay");
        return false;
    }
    // ── Take memory is Tag::Replay, and it is reserved HERE, not per tick ──
    // A minute of ticks up front, so a recording of that length makes no
    // allocation inside the fixed step at all; past it the arrays double.
    // sim_replay_test asserts zero Replay allocations across recorded ticks.
    MEM_SCOPE(mem::Tag::Replay);
    constexpr size_t kReserveTicks = 60 * 60;
    m_take = {};
    m_take.actionHash      = m_actionSet.declarationHash();
    m_take.localController = m_localController;
    m_take.simDt           = kSimDt;
    m_take.seed            = m_simSeed;
    m_take.start           = m_simSnapshot;
    m_take.ticks.reserve(kReserveTicks);
    m_take.intents.reserve(kReserveTicks);
    m_takeActionListChanged = false;
    m_takeRecording        = true;
    return true;
}

take::Take EngineRuntime::stopTakeRecording() {
    m_takeRecording = false;
    return std::move(m_take);
}

bool EngineRuntime::startReplay(const take::Take& t) {
    if (m_simulating) {
        LOG_ERROR("Take", "startReplay() during a session — stop it first");
        return false;
    }
    if (t.simDt != kSimDt) {
        LOG_ERROR("Take", "take recorded at a fixed step of %.6f s, this "
                  "runtime steps at %.6f s — refused", (double)t.simDt,
                  (double)kSimDt);
        return false;
    }
    if (t.start.empty()) {
        LOG_ERROR("Take", "take has no start snapshot — refused");
        return false;
    }
    // A MALFORMED take is refused up front: its ticks must be numbered 1..N,
    // or "diverged at tick K" would name a tick the take does not describe, and
    // its intent runs must tile the intent array, or a tick would be fed
    // another tick's input.
    std::string why;
    if (!take::wellFormed(t, &why)) {
        LOG_ERROR("Take", "malformed take — %s; refused", why.c_str());
        return false;
    }
    // Restored when the replay ends (stopSimulation), or here if it fails to
    // start — a replay must not leave the runtime driving a different entity.
    m_controllerBeforeReplay = m_localController;
    {
        MEM_SCOPE(mem::Tag::Replay);
        m_replayTake = t;
    }
    m_replayStatus  = {};
    m_replayStatus.active = true;
    m_replaying     = true;
    m_localController = t.localController;

    m_snapshotOverride    = t.start;
    m_useSnapshotOverride = true;
    const bool ok = startSimulation(SimMode::Snapshot);
    m_useSnapshotOverride = false;
    m_snapshotOverride.clear();
    if (!ok) {
        m_replaying = false;
        m_replayStatus.active = false;
        m_localController = m_controllerBeforeReplay;
        return false;
    }

    // ── The action list is checked AFTER the session starts, deliberately ──
    // Kits declare their actions in onSimulationStart, which runs inside the
    // startSimulation call above. Checked before it, a take recorded by a kit
    // would be compared against an empty list and refused every time — the
    // first version of this function did exactly that, and only a kit-shaped
    // consumer (not the test driver holding EngineRuntime&) could expose it.
    if (t.actionHash != m_actionSet.declarationHash()) {
        LOG_ERROR("Take", "take recorded against a different action list "
                  "(hash %llu, this session %llu) — its intent bits would be "
                  "read as other actions; refused",
                  (unsigned long long)t.actionHash,
                  (unsigned long long)m_actionSet.declarationHash());
        stopSimulation();
        m_replayStatus = {};
        return false;
    }
    m_takeActionListChanged = false;
    return true;
}

void EngineRuntime::injectReplayIntents() {
    const uint64_t idx = m_simFrame - 1;          // ticks count from 1
    if (idx >= m_replayTake.ticks.size()) return; // past the end: no input
    for (const simintent::Intent& in :
         take::intentsOf(m_replayTake, m_replayTake.ticks[idx]))
        m_intents.submit(in);
}

void EngineRuntime::takeTick(flecs::world& w) {
    if (!m_takeRecording && !m_replaying) return;
    // Both digests, computed identically in both runs — which is the whole
    // point: the recording and the replay are the same code at the same point
    // of the same step.
    const uint64_t cmd   = m_commands.digest();
    const uint64_t world = simhash::hashWorld(w);

    // ── Actions must be declared by onSimulationStart ───────────────────────
    // A take carries ONE action hash, captured when recording starts (and
    // checked when a replay starts). A name declared after that — lazily, in
    // onUpdate — is covered by no check: its bit is recorded, and a replay
    // declaring something else in its place is not refused. Compared as a
    // hash, not hooked at a call, so every path (C ABI, Lua, a C++ host) is
    // seen. A warning, not a refusal: existing bits stay valid, since declare
    // only appends.
    if (!m_takeActionListChanged) {
        const uint64_t expected = m_takeRecording ? m_take.actionHash
                                                  : m_replayTake.actionHash;
        if (m_actionSet.declarationHash() != expected) {
            m_takeActionListChanged = true;
            LOG_WARN("Take", "an action was declared at tick %llu, after the "
                     "take's action list was captured — declare every action "
                     "in onSimulationStart, or a replay cannot check it",
                     (unsigned long long)m_simFrame);
        }
    }

    if (m_takeRecording) {
        // Scoped to the appends ONLY: hashWorld above allocates scratch every
        // tick, and scoping it too would report hashing as take growth.
        MEM_SCOPE(mem::Tag::Replay);
        const size_t first = m_take.intents.size();
        m_take.intents.insert(m_take.intents.end(),
                              m_sampledThisTick.begin(), m_sampledThisTick.end());
        m_take.ticks.push_back({ m_simFrame, cmd, world,
                                 static_cast<uint32_t>(first),
                                 static_cast<uint32_t>(m_sampledThisTick.size()) });
    }

    if (m_replaying && !m_replayStatus.complete) {
        const uint64_t idx = m_simFrame - 1;
        if (idx >= m_replayTake.ticks.size()) { m_replayStatus.complete = true; return; }
        const take::Tick& rec = m_replayTake.ticks[idx];
        ++m_replayStatus.ticksCompared;
        if (m_replayStatus.firstDivergentTick == 0) {
            // COMMANDS FIRST. If the logic decided something different, the
            // world will differ too, and reporting the world would point at
            // physics for what is a gameplay divergence.
            using D = ReplayStatus::Divergence;
            D kind = D::None;
            // A tick-number mismatch is a MALFORMED take, not a gameplay
            // decision, and startReplay refuses one — this is the backstop.
            if (rec.tick != m_simFrame)         kind = D::Malformed;
            else if (cmd != rec.commandDigest)  kind = D::Commands;
            else if (world != rec.worldHash)    kind = D::World;
            if (kind != D::None) {
                m_replayStatus.firstDivergentTick = m_simFrame;
                m_replayStatus.kind = kind;
                const char* what =
                    kind == D::Malformed ? "recorded tick numbers (malformed take)"
                  : kind == D::Commands  ? "commands the tick was told"
                                         : "world states it produced";
                LOG_WARN("Take", "replay diverged at tick %llu — the %s differ "
                         "from the recording",
                         (unsigned long long)m_simFrame, what);
            }
        }
        if (idx + 1 == m_replayTake.ticks.size()) m_replayStatus.complete = true;
    }
}

void EngineRuntime::dispatchMoves(flecs::world& w) {
    if (m_commands.size() == 0) return;
    const PhysicsServiceRef* pr = w.try_get<PhysicsServiceRef>();
    IPhysicsService* phys = (pr && pr->svc) ? pr->svc : nullptr;

    // ── NO PHYSICS BACKEND: count what cannot run, and still teleport ──────
    // This used to `return` here, before the teleport loop below — so with no
    // physics plugin every accepted command was recorded and never executed,
    // contradicting submit()'s own promise, and a plain entity could not be
    // teleported at all even though the teleport comment below says it can.
    // Replay stayed consistent (both runs skipped the same commands), so it was
    // a false statement rather than a determinism bug — found by review, since
    // every test of this path loaded JoltPlugin. Movement and the physics verbs
    // genuinely need a backend; they are now COUNTED as undeliverable.
    if (!phys)
        for (const simcmd::SimCommand& c : m_commands.commands())
            if (c.kind != simcmd::Cmd::Teleport) ++m_physicsCmdsUndeliverable;

    if (phys) simcmd::composeMoves(m_commands.commands(), m_resolvedMoves);
    else      m_resolvedMoves.clear();
    for (const simcmd::ResolvedMove& r : m_resolvedMoves) {
        flecs::entity e = resolveStableId(w, r.entity);
        if (!e) { ++m_commandsUnresolved; continue; }   // named a dead entity
        if (r.exclusiveConflicts || r.overrideConflicts) {
            // Two systems at the SAME priority fighting over one character.
            // The fold resolved it the same way it always will, so this is not
            // a determinism problem — it is a content bug, and the only place
            // it can be seen is here.
            LOG_WARN("SimCmd", "entity %llu received %u conflicting exclusive "
                     "and %u conflicting override movement contributions at "
                     "equal priority — lower seq won",
                     (unsigned long long)r.entity,
                     (unsigned)r.exclusiveConflicts,
                     (unsigned)r.overrideConflicts);
        }
        // NOTE: r.vertical is composed and NOT delivered. charMove carries only
        // the horizontal pair, and vertical velocity is owned by charJump and
        // gravity inside the character update. Root motion needs it, and it
        // arrives with the physics service group stage 3 adds — composing it
        // now costs nothing and keeps the rule whole; claiming it works would
        // not be true.
        ++m_movesDispatched;
        phys->charMove(w, e.id(), r.horizX, r.horizZ);
    }

    // ── The physics verbs, in a fixed PHASE order ───────────────────────────
    // The canonical sort orders a tick's commands by (entity, source, kind,
    // seq), and that decides DETERMINISM. It does not decide MEANING. Impulse is
    // kind 2 and SetVelocity kind 3, so executing in sort order would let a
    // SetVelocity erase an impulse submitted in the same tick — a knockback
    // landing on the same tick as a script setting speed would simply vanish.
    // So the verbs run in phases whose order is chosen, and canonical order
    // applies WITHIN each phase:
    //   SetVelocity  establishes the base,
    //   Impulse      adds on top of it (Jolt sums impulses),
    //   Jump         sets a grounded character's vertical speed,
    //   Teleport     last, below — a discontinuity that clears velocity.
    auto runPhase = [&](simcmd::Cmd kind, auto&& exec) {
        if (!phys) return;                    // counted above
        for (const simcmd::SimCommand& c : m_commands.commands()) {
            if (c.kind != kind) continue;
            flecs::entity e = resolveStableId(w, c.entity);
            if (!e) { ++m_commandsUnresolved; continue; }
            exec(e, c);
            ++m_physicsCmdsDispatched;
        }
    };
    using simcmd::phys::kSlotX; using simcmd::phys::kSlotY;
    using simcmd::phys::kSlotZ; using simcmd::phys::kSlotSpeed;
    runPhase(simcmd::Cmd::SetVelocity,
        [&](flecs::entity e, const simcmd::SimCommand& c) {
            phys->setVelocity(w, e.id(), c.a[kSlotX], c.a[kSlotY], c.a[kSlotZ]);
        });
    runPhase(simcmd::Cmd::Impulse,
        [&](flecs::entity e, const simcmd::SimCommand& c) {
            phys->applyImpulse(w, e.id(), c.a[kSlotX], c.a[kSlotY], c.a[kSlotZ]);
        });
    runPhase(simcmd::Cmd::Jump,
        [&](flecs::entity e, const simcmd::SimCommand& c) {
            phys->charJump(w, e.id(), c.a[kSlotSpeed]);
        });

    // ── Teleports ───────────────────────────────────────────────────────────
    // In the buffer's canonical order, so two teleports of one entity in one
    // tick resolve the same way every run. Executed AFTER the movement fold on
    // purpose: a teleport is a discontinuity, and the tick's steering should
    // not be applied on top of a destination it was never computed for.
    for (const simcmd::SimCommand& c : m_commands.commands()) {
        if (c.kind != simcmd::Cmd::Teleport) continue;
        flecs::entity e = resolveStableId(w, c.entity);
        if (!e) { ++m_commandsUnresolved; continue; }

        const float x = c.a[simcmd::tele::kSlotX];
        const float y = c.a[simcmd::tele::kSlotY];
        const float z = c.a[simcmd::tele::kSlotZ];
        const bool  haveRot = simcmd::tele::hasRotation(c);
        const float q[4] = { c.a[simcmd::tele::kSlotQX], c.a[simcmd::tele::kSlotQY],
                             c.a[simcmd::tele::kSlotQZ], c.a[simcmd::tele::kSlotQW] };

        // The backend moves its own body; the ECS state below is this layer's
        // to write, because a plugin writing Transform is the second authority
        // this architecture exists to remove. A teleport of an entity with no
        // body is still a legal teleport — it just moves the Transform.
        if (phys) phys->teleport(w, e.id(), x, y, z, haveRot ? q : nullptr);

        if (Transform* t = e.try_get_mut<Transform>()) {
            t->position = { x, y, z };
            if (haveRot) t->rotation = { q[0], q[1], q[2], q[3] };
            // ── AND THE INTERPOLATION HISTORY, which is the whole reason this
            // is atomic. PrevTransform is snapshotted at the TOP of the fixed
            // step, so without this the renderer would blend from where the
            // entity was to where it now is and draw it sliding across the gap
            // — the streak that makes a teleport look like a bug even when the
            // simulation is correct.
            if (PrevTransform* p = e.try_get_mut<PrevTransform>()) {
                p->position = t->position;
                p->rotation = t->rotation;
                changes::markChanged<PrevTransform>(e);
            }
            changes::markChanged<Transform>(e);   // in place: declared (WO-072)
        }
        ++m_teleportsDispatched;
    }
}

void EngineRuntime::recordTickCommands() {
    if (!m_cmdRecording || m_cmdRing.empty()) return;
    // Already sorted into canonical order, so what is stored is the order the
    // tick will EXECUTE in, not the order things happened to be submitted.
    // The tick number goes in with it: a stream whose slots cannot say which
    // tick they are can only be checked against per-tick state hashes by
    // assuming no gaps, and gaps are exactly what a hitch produces.
    // The action list goes in alongside them: the intent bits are indices into
    // its declaration order and are uninterpretable without it. Read here
    // rather than once at session start because a game may declare actions
    // lazily, and a stream that spans a change should record the change.
    // Assigned INTO the slot's existing vectors, not replaced by a brace-built
    // temporary: the temporary allocated two fresh vectors every tick and freed
    // the old pair, so an enabled ring churned the heap per tick forever.
    // assign() reuses the slot's capacity; once each slot has seen a tick's
    // worth, recording allocates nothing. The scope covers the WHOLE slot
    // update, so if per-tick allocation ever comes back here it is charged to
    // Tag::Sim — where sim_replay_test §2b's zero-growth check can see it —
    // rather than disappearing into Core.
    MEM_SCOPE(mem::Tag::Sim);
    RecordedTick& slot = m_cmdRing[m_cmdRingHead];
    slot.tick       = m_simFrame;
    slot.actionHash = m_actionSet.declarationHash();
    slot.intents.assign(m_intents.intents().begin(), m_intents.intents().end());
    slot.cmds.assign(m_commands.commands().begin(), m_commands.commands().end());
    m_cmdRingHead = (m_cmdRingHead + 1) % m_cmdRing.size();
}

const EngineRuntime::RecordedTick&
EngineRuntime::recordedTick(size_t ticksAgo) const {
    static const RecordedTick kEmpty;
    if (!m_cmdRecording || m_cmdRing.empty() || ticksAgo >= m_cmdRing.size())
        return kEmpty;
    // head points at the NEXT slot to write, so the tick just completed is
    // head-1. Unsigned arithmetic, hence the += size before the modulo.
    const size_t i = (m_cmdRingHead + m_cmdRing.size() - 1 - ticksAgo)
                   % m_cmdRing.size();
    return m_cmdRing[i];
}

void EngineRuntime::stepSpinners(flecs::world& w, float dt) {
    // Every spinner turns every step: the whole column is written (WO-072).
    const changes::Marks<Transform> marks(w);
    m_spinnerQuery.get(w)
        .each([dt, &marks](flecs::entity e, Transform& t, const Spinner& s) {
            marks.entity(e.id());
            const bx::Quaternion qY = bx::fromAxisAngle({0,1,0}, s.speedYaw   * dt);
            const bx::Quaternion qP = bx::fromAxisAngle({1,0,0}, s.speedPitch * dt);
            t.rotation = bx::normalize(bx::mul(qP, bx::mul(qY, t.rotation)));
        });
}

void EngineRuntime::tickSystems(float dt, bool paused) {
    if (!m_initialized) { LOG_ERROR("Runtime", "tick() before init()"); return; }
    jobs::pumpMain();   // drain job->main-thread requests; sweep finished jobs
    // Input: drain sources, mirror UI/focus gates, fold a tick snapshot.
    // (Per-frame tick today; slots into the fixed-timestep loop when it lands.)
    // ── A HEADLESS HOST HAS NO WINDOW TO BE FOCUSED ─────────────────────────
    // wsi::isFocused on a null window reads as "not focused", and
    // InputManager::accept drops every press and every motion event while
    // unfocused (correctly — a game must not act on input meant for another
    // window). So a headless host silently discarded ALL input, with no
    // diagnostic: a server replaying a recorded stream, or a determinism tier
    // driving one, would receive nothing and look like it simply did nothing.
    // Found by the stage-5 intent test, which measured zero motion through a
    // ReplaySource that was delivering plenty.
    //
    // Without a window there is no other window for the input to belong to,
    // so the gate has nothing to protect and the honest answer is "focused".
    m_input.setFocused(m_headless ? true : InputSystem::get().windowFocused());
    m_input.setUICapture(InputSystem::get().uiCapturesKeyboard(),
                         InputSystem::get().uiCapturesMouse());
    m_input.pump();
    // Editor preview: one snapshot per frame, ending when input was pumped.
    if (!m_simulating || m_simPaused) m_input.beginTick(m_inputTickEndNs = std::max(m_inputTickEndNs, m_input.lastPumpNs()));
    // Paused: the look the fixed step would take is dropped, not kept for the
    // first step after the pause.
    if (m_simPaused) m_input.takeTickLook(input::InputManager::kAllLook, nullptr, nullptr);
    // ── EDITOR PREVIEW ONLY, and the guard is the whole point ───────────────
    // Spinner writes Transform, a component the determinism gate hashes. Run at
    // FRAME dt it advanced at render rate, so identical content simulated at
    // two different frame rates diverged on the first tick. While a simulation
    // is running it now advances in the fixed step (tickSimulation), once per
    // kSimDt.
    //
    // It still runs here when NOT simulating, because that is the editor
    // viewport preview and there is no fixed step to hang it on — the same
    // split animation has always had ("animation runs even when gameplay
    // systems are paused"). Nothing hashes the edit world outside a session.
    if (!paused && !m_simulating) {
        // Spin in the world the user is LOOKING AT: the snapshot game world
        // during Play, the edit world otherwise. The old query was built
        // once on m_ecs, so Snapshot-play spinners froze while the hidden
        // edit world kept animating (audit H.2).
        stepSpinners(simWorld(), dt);
    }
    // Animation runs even when gameplay systems are paused — the editor
    // scrubber and preview should always animate. During Snapshot play the
    // game world is animated per fixed step in tickSimulation; sampling the
    // hidden edit world's animators too was pure waste (audit H.2).
    // SAMPLE at frame rate; ADVANCE only when there is no fixed step to do it
    // (editor preview). During a session the clock moved in tickSimulation.
    { ENGINE_PROFILE_SCOPE("Animation");
      if (!m_gameWorld) {
          if (m_simulating) m_animatorSystem.sample();
          else              m_animatorSystem.tick(dt);
      } }
    // Edit world stays serviced even during Snapshot play — editor panels
    // still operate on it (deferred ops, observers); progress when idle is
    // near-free. The game world progresses at fixed dt in tickSimulation.
    // An EXPLICIT dt. progress() with no argument means delta_time = 0, which
    // flecs documents as "automatically measure the time passed since the last
    // frame" — a wall clock reaching the ECS pipeline. During a session the sim
    // world progresses in the fixed step instead; this call keeps servicing the
    // EDIT world (deferred ops, observers, editor panels), which is why it is
    // skipped when the edit world IS the sim world.
    if (!(m_simulating && !m_gameWorld)) {
        ENGINE_PROFILE_SCOPE("ECS.progress");
        m_ecs.progress(dt);
    }
}
