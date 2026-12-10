// ── EngineRuntime — FRAME phase ──────────────────────────────────────────────
// One of runtime's four phase TUs (boot / frame / sim / lifecycle core in
// runtime.cpp). Per-frame orchestration: begin/end, the host frame loop,
// resize, and the two tick entry points (editor-camera and game-camera).
// NO <bgfx/bgfx.h> — frame flip and caps queries go through Renderer.
#include "runtime/runtime.h"
#include "runtime/renderer_driver.h"
#include "runtime/renderer_host.h"
#include "core/logger.h"
#include "core/jobs/jobs.h"
#include "core/memory/mem.h"
#include "runtime/services/asset_service.h"
#include "runtime/services/scene_service.h"
#include "components/mesh_renderer.h"
#include "components/lod_mesh.h"     // LOD levels are in-use handles too

#include <algorithm>
#include <chrono>
#include <unordered_set>
#if ENGINE_WITH_GAME_UI
#include "runtime/ui/game_ui.h"
#endif

bool EngineRuntime::frameBegin(float& dt, bool poll) {
    if (!m_initialized) {
        LOG_ERROR("Runtime", "frameBegin()/run() before init()");
        return false;
    }
    if (!m_platform || m_platform->shouldClose()) return false;

    if (poll) {
        paceFrame();              // before the events, so input is fresh
        m_platform->pollEvents();
    }

    // A zero-size window has nothing to resize to. The frame still runs: the
    // simulation keeps its rate while nothing can be seen (DR-0040), and
    // paceFrame() above has waited. Hosts skip drawing on !canPresent().
    if (!m_headless) {
        int fbw = 0, fbh = 0;
        m_platform->framebufferSize(fbw, fbh);
        // Inside a live-resize hook: skip a zero-size frame (the caller draws
        // nothing).
        if (!poll && (fbw <= 0 || fbh <= 0)) return false;
        if (m_platform->shouldClose()) return false;
        if (fbw > 0 && fbh > 0) resize(fbw, fbh);   // no-op when unchanged
    }

    // Clamped frame delta — first frame gets 0 so a long init doesn't
    // produce a giant simulation step.
    const auto now = std::chrono::steady_clock::now();
    dt = m_firstFrame ? 0.0f
        : std::chrono::duration<float>(now - m_lastFrameTime).count();
    if (dt > 0.05f) dt = 0.05f;
    m_lastFrameTime = now;
    m_firstFrame    = false;

    frameHousekeeping();
    return true;
}

EngineRuntime::NextFrame EngineRuntime::planNextFrame() {
    NextFrame f;
    if (m_headless || !m_platform) return f;
    WindowState st;
    const bool known = m_platform->windowState(st);
    f.nowNs = steadyNowNs();
    f.untilNs = f.nowNs;
    if (known && st.unseen()) {
        // Nothing is drawn, so nothing paces: sleep until there is work. With no
        // simulation, ten frames a second and not none: finished loads and jobs'
        // main-thread callbacks are picked up by frames, one or more each, and
        // nothing else would wake this (BUG-0121).
        m_pacer.reset();
        f.unseen = true;
        f.untilNs += (int64_t)(1e9 * (m_simulating ? std::max(0.0f, kSimDt - m_simAccumulator) : 0.1));
        return f;
    }
    const int64_t now = f.nowNs;
    // Once a second, or when focus changes: the window may move to another
    // display, and listing the displays every frame is work for nothing.
    if (m_refreshReadNs == 0 || now - m_refreshReadNs > 1000000000 || (known && st.focused != m_pacedFocused)) {
        m_refreshReadNs = now;
        m_pacedFocused = !known || st.focused;
        int milliHz = 0;
        if (known)
            for (const MonitorDesc& m : m_platform->monitors())
                if (m.id == st.monitor) milliHz = m.currentMode.refreshMilliHz;
        static bool logged = false;
        if (milliHz <= 0 && !logged) {
            logged = true;
            LOG_WARN("Runtime", "the display's refresh rate is unknown: pacing at 60 Hz");
        }
        const double cap = (!m_pacedFocused && m_unfocusedCapFps > 0) ? m_unfocusedCapFps : m_capFps;
        m_pacer.setRate(milliHz, cap, m_renderer->vsync());
    }
    f.untilNs = m_pacer.next(now);
    return f;
}

void EngineRuntime::paceFrame() {
    const NextFrame f = planNextFrame();
    if (f.unseen) { m_platform->waitEvents(f.seconds()); return; }
    if (f.untilNs <= f.nowNs) return;
    ENGINE_PROFILE_SCOPE("FramePacer");
    sleepUntilNs(f.untilNs);
}

bool EngineRuntime::canPresent() {
    if (!m_platform) return false;
    if (m_headless) return true;
    WindowState st;
    if (m_platform->windowState(st) && st.unseen()) { m_lastUnseen = true; return false; }   // WO-061
    int fbw = 0, fbh = 0;
    m_platform->framebufferSize(fbw, fbh);
    if (fbw <= 0 || fbh <= 0) { m_lastUnseen = true; return false; }
    resize(fbw, fbh);   // no-op when unchanged
    return true;
}

void EngineRuntime::tickNoRender(float dt) {
    m_frameStill = false;
    tickSystems(dt, false);
    tickSimulation(dt);
}

void EngineRuntime::frameHousekeeping() {
    prof::Profiler::get().beginFrame();
    // First, so the workers last frame used are awake by the time this frame's
    // first job is queued; the wake-up overlaps the main-thread work below.
    jobs::frameBegin();
    m_frameArena.reset();   // last frame's transient allocations are freed here
    m_debugDraw.clear();    // debug lines are per-frame — kits re-queue each frame

    // Drain async asset uploads (main-thread GPU upload)
    { ENGINE_PROFILE_SCOPE("AsyncDrain");
      m_uploadDrained = m_assetService && m_assetService->drainUploads(); }

    // Residency sweep (audit Q6: the loaded-mesh cache grew without bound):
    // once per ~second, evict least-recently-used cooked meshes over the
    // configured budget — but never one a live MeshRenderer still points
    // at, in EITHER world (yanking a mesh under the renderer = broken draws).
    //
    // ASK BEFORE SCANNING. The `used` set below costs a full walk of every
    // world — 0.463 ms at 50 000 entities, measured — and evictOverBudget
    // discarded it on its first line whenever no budget was configured or the
    // cache was already under it. The default budget is 0 (unbounded), set only
    // when a project supplies meshBudgetMB, so in the editor and in any default
    // build this ran once a second, forever, and threw the result away
    // (BUG-0047). The guard is O(cached meshes) and touches no ECS.
    //
    // The tick resets whether or not a sweep follows. Folding the guard into
    // this condition with && would short-circuit past the reset, leaving the
    // counter pinned at 60 and running the guard EVERY frame instead of every
    // sixtieth — a cheaper check, sixty times more often.
    if (m_assetService && ++m_residencyTick >= 60) {
        m_residencyTick = 0;
        if (m_assetService->residencySweepNeeded()) {
            ENGINE_PROFILE_SCOPE("AssetResidency");
            std::unordered_set<uint32_t> used;
            auto collect = [&](flecs::world& w) {
                w.each([&](flecs::entity, const MeshRenderer& mr) {
                    if (mr.mesh.valid()) used.insert(mr.mesh.id);
                });
                // LOD LEVELS COUNT AS IN USE. After selection the RenderItem the
                // pipeline dereferences is a level, not MeshRenderer::mesh — so a
                // set built from MeshRenderer alone would let eviction destroy a
                // buffer the very next frame draws from.
                w.each([&](flecs::entity, const LodMesh& lm) {
                    for (uint8_t i = 0; i < lm.count && i < rworld::kMaxLodLevels - 1; ++i)
                        if (lm.mesh[i].valid()) used.insert(lm.mesh[i].id);
                });
            };
            collect(m_ecs);
            if (m_gameWorld) collect(*m_gameWorld);
            m_assetService->evictOverBudget(used);
        }

        // Textures, on the same tick and OUTSIDE the guard above.
        //
        // The guard exists to avoid the mesh sweep's ECS walk; textures have no
        // such walk. m_texCache refcounts them and evictOverBudget refuses to
        // touch a referenced entry, so the in-use question is already answered
        // and the call is O(1) when no budget is set or the cache is under it.
        // Putting it inside residencySweepNeeded() would tie texture eviction to
        // whether MESHES are over their budget, which are unrelated conditions.
        //
        // Only trustworthy since BUG-0051: unloadTexture used to remove from the
        // registry directly, so the refcounts this relies on were wrong, and
        // evicting against wrong counts drops textures that are still in use.
        // That is why the ctor's note said eviction had to wait for them.
        // The scope wraps the CALL, not the log line. It used to sit inside the
        // `if`, which opened it after evictTexturesOverBudget() had already
        // returned — so "TextureResidency" timed a LOG_INFO, and a pass that
        // freed nothing produced no sample at all. Given BUG-0047 was precisely
        // a residency path that ran every second and threw the result away, the
        // zero-freed case is the one most worth being able to see.
        size_t freedTex = 0;
        { ENGINE_PROFILE_SCOPE("TextureResidency");
          freedTex = m_assetService->evictTexturesOverBudget(); }
        if (freedTex)
            LOG_INFO("AssetService", "texture eviction freed %.1f MB",
                     (double)freedTex / (1024.0 * 1024.0));
    }

    // Once a second, by the clock rather than a frame count (a frame count is a
    // tenth of a second at 600 fps and six seconds unseen): heap blocks that
    // have held nothing for a whole second give their pages back. What a
    // system needed once (the navmesh bake's 3 MB of heightfields) is then not
    // resident for the rest of the run. A block in use every frame is never
    // touched, so this is no system call on a steady frame.
    if (const int64_t now = steadyNowNs(); now - m_trimNs >= 1000000000) {
        m_trimNs = now;
        ENGINE_PROFILE_SCOPE("MemTrim");
        mem::trim();
    }
}

double EngineRuntime::stillWaitSeconds() {
    double wait = m_still.keepAliveIn(steadyNowNs() / 1e9);
#if ENGINE_WITH_GAME_UI
    if (m_gameUi) wait = std::min(wait, m_gameUi->wakeInSeconds());
#endif
    if (jobs::mainPending() || (m_assetService && m_assetService->pendingCount() > 0))
        wait = std::min(wait, 0.1);
    // Running: not drawn is not stopped. Timers, AI and spawns step on at the
    // sim's rate, and the frame cap still holds (the pacer keeps its cadence,
    // so the frame that is drawn next is not a burst). Waiting for input here
    // froze game time until the keep-alive.
    if (m_simulating && !m_simPaused) {
        const double step = std::max(0.0, double(kSimDt - m_simAccumulator));
        wait = std::min(wait, std::max(step, planNextFrame().seconds()));
    }
    return wait;
}

void EngineRuntime::waitWhileStill() {
    if (!m_platform) return;
    if (!m_simulating || m_simPaused)
        m_pacer.reset();   // the next drawn frame starts the rate again, not a burst
    const double wait = stillWaitSeconds();
    if (wait > 0) { ENGINE_PROFILE_SCOPE("StillWait"); m_platform->waitEvents(wait); }
}

void EngineRuntime::frameEnd() { frameEnd(true); }

// The renderer behind the contract: one extract and present, with the primary
// camera's view (tick) and GameUi's frame (queued on the driver). A frame not
// presented hands nothing on. With no camera there is no view, and the UI is
// still drawn (over black), as the IRenderer path draws it: a title screen
// needs no camera.
void EngineRuntime::contractFrame(bool present) {
    const bool viewed = m_contractViewReady;
    m_contractViewReady = false;
    if (!present) {
        m_rendererDriver->dropQueuedUis();
        m_hostViews.clear();
        return;
    }
    RendererDriver::Frame f;
    f.index = ++m_contractFrames;
    f.time = m_simElapsed;
    f.alpha = m_simAlpha;
    f.debug = &m_debugDraw;
    bool presented = false;
    std::string why;
    // The host's views in place of the window's, when it gave them.
    const EngRenderView* views = viewed ? &m_contractView : nullptr;
    uint32_t count = viewed ? 1u : 0u;
    if (!m_hostViews.empty()) {
        views = m_hostViews.data();
        count = uint32_t(m_hostViews.size());
    }
    // Logged once for each run of dropped frames: a frame drawn again ends it.
    const EngResult r = m_rendererDriver->frame(views, count, f, presented, why);
    m_hostViews.clear();
    if (r != ENG_OK) {
        if (!m_contractFrameFailed)
            LOG_ERROR("Renderer", "the renderer behind the contract dropped a frame: %s", why.c_str());
        m_contractFrameFailed = true;
    } else {
        m_contractFrameFailed = false;
    }
}

void EngineRuntime::frameEnd(bool present) {
    finishUiFrame();   // a UI frame left open is ended, and submitted, first
    if (m_frameStill) present = false;   // the last picture stays on screen
    if (m_rendererDriver) contractFrame(present);
    if (!present) {
        // Nothing is shown, but the frame still ends: the submission lists
        // reset (the device-free half) and the profiler frame closes.
        m_renderer->endFrame();
        prof::Profiler::get().endFrame();
        return;
    }
    ++m_framesPresented;
    { ENGINE_PROFILE_SCOPE("Renderer.frame");
      // UNCONDITIONAL, and that is the whole point.
      //
      // This used to read `if (!m_headless) frame(); else endFrame();` — and
      // the reason it had to is instructive: frame() both presents AND resets
      // the external draw-submission list, so gating it on having a window
      // also gated the reset, while engineDrawSubmitBindRenderer() was
      // ungated. A dedicated server's list filled forever at ~480 KB/s
      // (src/runtime/docs/issues.md, 2026-08-10).
      //
      // With a null object there is no branch to get wrong: NullRenderer::frame()
      // presents nothing and Renderer::frame() presents, and BOTH end the frame.
      m_renderer->frame(); }
    prof::Profiler::get().endFrame();
}

void EngineRuntime::run(const std::function<void(float)>& frame) {
    float dt = 0.0f;
    while (frameBegin(dt)) {
        // frameBegin no longer waits while the window is unseen (DR-0040: the
        // simulation keeps its rate), so the frame runs and is not presented.
        // It used to call frameEnd() and present ten times a second while
        // minimised or covered (BUG-0157).
        const bool present = canPresent();
        frame(dt);
        frameEnd(present);
    }
}

void EngineRuntime::resize(int w, int h) {
    if (w == m_width && h == m_height) return;
    m_width = w; m_height = h;
    m_renderer->resize(w, h);
    if (m_rendererDriver && m_windowSurface && w > 0 && h > 0)
        m_rendererDriver->resize(m_windowSurface, uint32_t(w), uint32_t(h));
}

bool EngineRuntime::primaryView(EngSurface surface, EngRenderView& out) {
    return m_rendererDriver && RendererDriver::primaryView(m_cameraFinder, simWorld(), surface, m_luts,
                                                           m_project.projectRoot, m_rendererHost.get(), out);
}

void EngineRuntime::tick(float dt, const float view[16],
                         const float proj[16], bool pauseSystems) {
    tickSystems(dt, pauseSystems);
    m_renderer->renderScene(view, proj);
}

bool EngineRuntime::tick(float dt) {
    tickSystems(dt, false);
    const uint64_t ticksBefore = m_simFrame;
    tickSimulation(dt);
    m_frameStill = false;
    if (m_headless) return false;
    if (m_drawOnChange) {
        StillFrame::Frame f;
        f.now = steadyNowNs() / 1e9;
        f.stepped = m_simFrame != ticksBefore;
        f.alpha = m_simAlpha;
#if ENGINE_WITH_GAME_UI
        f.uiRevision = m_gameUi ? m_gameUi->revision() : 0;
#endif
        f.meshRevision = m_assets.revision();
        f.skeletonRevision = m_skeletons.revision();
        f.materialRevision = m_materials.revision();
        f.uploadDrained = m_uploadDrained;
        f.externalDraws = m_renderer->submittedDrawCount() > 0 || !m_debugDraw.empty();
        f.width = m_width;
        f.height = m_height;
        f.wasUnseen = m_lastUnseen;
        m_lastUnseen = false;
        if (!m_still.needed(simWorld(), f)) {
            m_frameStill = true;
            return false;
        }
    }

    if (m_rendererDriver) {   // behind the contract: the view now, the frame at frameEnd
        m_contractViewReady = primaryView(m_windowSurface, m_contractView);
        // Stage C on an HDR window: the headroom, read each frame as the
        // IRenderer path's is (it moves with the screen's brightness).
        if (m_hdrOutput) {
            m_contractView.output_headroom = m_platform->hdrHeadroom();
            if (!m_hdrSurfaceLogged && m_hdrFramePresented) {
                m_hdrSurfaceLogged = true;
                LOG_INFO("Renderer", "HDR surface in use: %s", m_platform->hdrSurfaceDescription().c_str());
            }
            m_hdrFramePresented = true;
        }
        return m_contractViewReady;
    }

    float view[16], proj[16], clear[4];
    const float aspect = m_height > 0
        ? float(m_width) / float(m_height) : 16.0f / 9.0f;
    const ColourGrading* grading = nullptr;
    if (!m_cameraFinder.find(simWorld(), view, proj, aspect, clear,
                             m_renderer->homogeneousDepth(), &grading))
        return false;
    // Colour stage B: the primary camera's exposure, tone map and grade.
    DisplayTransform display =
        resolveDisplayTransform(grading, m_luts, m_project.projectRoot);
    // Stage C: and what the surface at the other end can show. The headroom is
    // read EVERY FRAME because it moves with the user's screen brightness.
    if (m_hdrOutput) {
        display.output.encoding  = display::OutputEncoding::ExtendedLinear;
        display.output.headroom  = m_platform->hdrHeadroom();
        display.output.unitScale = 1.0f;   // EDR: 1.0 already means SDR white
        // Once, after the first presented frame — the swapchain format reaches
        // the LAYER on the frame after the reset, so a description taken at init
        // still shows the old pixel format. This is the state that matters, and
        // it is reported rather than assumed.
        if (!m_hdrSurfaceLogged && m_hdrFramePresented) {
            m_hdrSurfaceLogged = true;
            LOG_INFO("Renderer", "HDR surface in use: %s",
                     m_platform->hdrSurfaceDescription().c_str());
        }
    }
    m_renderer->setDisplayTransform(DisplayView::Backbuffer, display);
    m_hdrFramePresented = m_hdrOutput;

    flecs::world* world = m_gameWorld ? m_gameWorld.get() : nullptr;
    ENGINE_PROFILE_SCOPE("Render");
    m_renderer->renderToBackbuffer(view, proj, clear, world);
    return true;
}
