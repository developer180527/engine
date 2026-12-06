#include <utility>
#include <cstdio>
#include <ctime>
#include <filesystem>
#include "render/view_math.h"
#include "render/gpu_bgfx.h"   // toBgfx — the editor draws with ImGui/bgfx
#pragma once
#include "runtime/platform/platform.h"   // windowBackendName (--smoke)
#include "runtime/platform/window_ops.h"
#include "runtime/platform/title_bar.h"  // traffic-light inset for the menu bar
#include "runtime/runtime.h"
#include "capi/eng_internal.h"   // engInternalHostCModules: C kits at Play
#include "scene/scene_serializer.h"
#include <imgui.h>
#include <imgui_internal.h>   // DockBuilder (Reset Layout)
#include "editor/editor_icons.h"
#include "editor/editor_prefs.h"
#include "editor/editor_theme.h"
#include "project/project_context.h"

#include "runtime/services/async_loader.h"
#include "runtime/services/scene_assets_host.h"
#include "runtime/plugin_registry.h"
#include "runtime/input/input.h"
#include "components/meta_registry.h"
#include "plugins/stock_plugins.h"
#include "assets/cookers/cook_service.h"
#include <assetlib/asset_registry.h>
#include "editor/engine_context.h"
#include <engine/engine_api.h>
#include "editor/editor_camera.h"
#include "editor/panels/hierarchy_panel.h"
#include "editor/panels/menu_bar_panel.h"
#include "editor/panels/input_bindings_panel.h"
#include "editor/panels/game_view_panel.h"
#include "editor/panels/inspector_panel.h"
#include "editor/panels/asset_browser_panel.h"
#include "editor/panels/console_panel.h"
#include "editor/panels/internal_console_panel.h"
#include "editor/panels/plugins_panel.h"
#include "editor/panels/profiler_panel.h"
#include "editor/panels/project_settings_window.h"
#include "editor/gizmo.h"
#include "editor/core/editor_commands.h"
#include "editor/core/redraw.h"
#include "core/jobs/jobs.h"
#include "components/animator.h"
#include "components/spinner.h"
#include "editor/imgui_shortcuts.h"
#include <fstream>
#include <sstream>
#include "editor/imgui/imgui_bgfx.h"
#include <imgui.h>
#include <ImGuizmo.h>
#include <chrono>
#include <algorithm>

class EditorApp {
public:
    // The window is an opaque handle from whichever platform backend created
    // it; the editor operates on it only through wsi:: (runtime/platform/window_ops.h)
    // for focus, key polling and cursor capture. See that header for why.
    EditorApp(EngineRuntime& rt, wsi::WindowHandle window)
        : m_rt(rt), m_window(window) {}
    ~EditorApp() = default;

    EditorApp(const EditorApp&)            = delete;
    EditorApp& operator=(const EditorApp&) = delete;

    void setRegistry(assetlib::AssetRegistry* r)          { m_assetLib = r; m_loader.setRegistry(r); }
    void setProjectRoot(const std::filesystem::path& root){ m_loader.setProjectRoot(root); }
    // The editor is the "real" cook provider (assets/cook_requests.h): an
    // uncooked asset the loader is asked for becomes a cook request here, with
    // a placeholder on screen until it lands (WO-018).
    void setCookService(CookService* cs) { m_cookService = cs; m_loader.setCookRequests(cs); }
    void requestAssetRefresh() {
        if (m_cookService) m_cookService->requestRefresh();
    }
    void setProject(const ProjectContext& ctx) {
        m_projectRoot = ctx.projectRoot;
        m_scenePath   = ctx.projectRoot / ctx.lastScene;
        getTerminal().setProjectRoot(ctx.projectRoot.string());

        // Restore editor camera first (independent of scene)
        std::string selName;
        EditorPrefs::load(m_projectRoot, m_cam, selName);

        // Load scene ASYNC — JSON parsed immediately, assets stream in.
        // Engine is interactive while meshes/textures load in background.
        AssetStorage storage{m_rt.ctx().assets,
                             m_rt.ctx().textures,
                             m_rt.ctx().materials,
                             m_rt.ctx().skeletons,
                             m_rt.ctx().clips};
        SceneSerializer::loadAsync(m_scenePath,
                                   m_rt.ctx().ecs,
                                   storage,
                                   sceneAssetsFor(m_rt.ctx().assetService, &m_loader),
                                   m_rt.ctx().primitives,
                                   ctx.projectRoot,
                                   m_rt.ctx().assetLib,
                                   &m_rt.clipLibrary());

        // Selection restore: entities with Name exist immediately after
        // loadAsync (transform + name are set synchronously).
        if (!selName.empty()) {
            flecs::entity e = m_rt.ctx().ecs.lookup(selName.c_str());
            if (e.id() != 0 && e.is_alive())
                m_editor.selected = e;
        }
    }

    void saveScene() {
        if (m_scenePath.empty()) return;
        // Bodies that fit their mesh are saved at the mesh's size, so a host
        // without the mesh (a server) makes the same body (WO-124).
        m_rt.fitBodiesToMeshes(m_rt.ctx().ecs);
        const SceneAssets sa = sceneAssetsFor(m_rt.ctx().assetService, nullptr);
        SceneSerializer::save(m_scenePath, m_rt.ctx().ecs, m_rt.ctx().assets,
                              m_assetLib, m_projectRoot, &sa);

        // Auto-cook: JSON → binary so the runtime format is always in sync.
        // Runs on the main thread (fast — just JSON parse + memcpy writes).
        {
            namespace fs = std::filesystem;
            auto cacheDir   = m_projectRoot / ".cache" / "scenes";
            auto cookedPath = cacheDir / (m_scenePath.stem().string() + ".cooked");
            if (SceneSerializer::cookScene(m_scenePath, cookedPath,
                                           m_assetLib, m_projectRoot))
                LOG_INFO("Project", "Binary scene updated → %s",
                         cookedPath.filename().string().c_str());
        }

        // Persist editor state
        std::string selName;
        if (m_editor.selected.is_alive())
            if (const Name* n = m_editor.selected.try_get<Name>())
                selName = n->value;
        EditorPrefs::save(m_projectRoot, m_cam, selName);
        LOG_SUCCESS("Project", "Scene saved");
    }

    // Requires ImGui to be initialized already (main.cpp does imguiInit +
    // applyEditorTheme before the project hub, which also draws ImGui).
    void init() {
        initShortcuts();
        // Input system — register window callbacks + default action bindings
        InputSystem::get().init(m_window);
        auto& map = InputMap::get();
        map.bindAction("Jump",        Key::Space);
        map.bindAxis  ("MoveForward", Key::W,    Key::S);
        map.bindAxis  ("MoveRight",   Key::D,    Key::A);
        map.bindAxis  ("MoveUp",      Key::E,    Key::Q);
        map.bindAction("Interact",    Key::F);
        map.bindAction("Sprint",      Key::LeftShift);

        // Component meta schemas are registered by the RUNTIME (initSystems +
        // each fresh game world) — the reflection backbone is engine-owned now.
        // Providers by NAME from the project's "providers" block (see
        // stock_plugins.h); the editor runs whatever the game ships with. A
        // name this build does not have is refused and logged by name, and the
        // editor opens without providers rather than with different ones.
        addProviders(m_rt);
        engInternalHostLua(&m_rt);   // `eng`, the C API, in scripts: before the scripting provider attaches
        m_rt.attachPlugins();
        // The project's C kits (eng_module.h) load at Play beside its C++
        // ones, through the C API (WO-094).
        engInternalHostCModules(&m_rt, nullptr, [this] { m_kitQuit = true; });

        // ── Engine detail becomes demand-driven from here on ─────────────────
        // Armed AFTER init, not before: boot is the one stretch of the session
        // during which nobody can open a panel, and it is also the stretch whose
        // log matters most when a project fails to load. Everything above this
        // line is recorded in full; from here, engine categories record detail
        // only while the Internal Console is open (or pinned). Warnings and
        // errors are never gated, and game-facing categories are untouched.
        elog::armDemandGating();
    }

    // frameLimit > 0 exits after that many frames — for scripted profiling
    // runs, where a session whose length depends on when someone closes the
    // window is not a measurement. 0 runs until the window closes.
    void run(long frameLimit = 0) {
        // The runtime owns the loop skeleton (events, timing, resize, async
        // drain, frame flip); the editor supplies the per-frame body.
        float dt = 0.0f;
        if (frameLimit <= 0) {
            while (step()) {}
            return;
        }
        for (long n = 0; n < frameLimit && m_rt.frameBegin(dt); ++n) {
            frame(dt);
            m_rt.frameEnd();
        }
    }

    // --smoke: a scripted session that checks the editor works on whichever
    // window backend this build uses (WO-102): it opens with the project
    // loaded, Plays, Stops, tears the Scene View off into its own OS window,
    // and quits. Each step is checked and printed; the return value is the
    // number of failed checks. Frame counts, not wall time, so a slow machine
    // runs the same script.
    int runSmoke() {
        int failures = 0;
        auto check = [&](bool ok, const char* what) {
            std::printf("  %s  %s\n", ok ? "ok  " : "FAIL", what);
            if (!ok) ++failures;
        };
        float dt = 0.0f;
        auto frames = [&](int n) {
            for (int i = 0; i < n; ++i) {
                if (!m_rt.frameBegin(dt)) return false;
                frame(dt);
                m_rt.frameEnd();
            }
            return true;
        };
        std::printf("=== editor --smoke (%s) ===\n", windowBackendName());
        bool alive = frames(30);
        check(alive, "the editor runs its first 30 frames");
        check(m_editor.simState == SimState::Editing && !m_rt.simulating(), "it opens editing");
        check(m_sceneHostWindow != nullptr && m_sceneHostWindow == m_window,
              "the Scene View is drawn, in the main window");

        onPlay();
        alive = alive && frames(60);
        check(m_editor.simState == SimState::Playing && m_rt.simulating(), "Play starts the simulation");
        const uint64_t ticks = m_rt.simulationTicks();
        alive = alive && frames(30);
        check(m_rt.simulationTicks() > ticks, "and it advances while playing");

        onStop();
        alive = alive && frames(10);
        check(m_editor.simState == SimState::Editing && !m_rt.simulating(), "Stop returns to editing");

        // Left alone it stops drawing; a Spinner, or work another thread
        // finished, starts it again. The user's mouse crossing the window is a
        // reason too, so the quiet stretch gets three tries.
        if (!anythingVisible()) std::printf("  skip  drawing only for a reason: the window is covered\n");
        else {
            int n = 0;
            double cpu = 0;
            m_rt.ctx().ecs.each([](Spinner& sp) { sp = {}; });   // a template may have one
            for (int tries = 0; alive && tries < 3; ++tries) {
                stepFor(2.0, alive);
                const std::clock_t c = std::clock();   // CPU time; wall time on Windows
                n = stepFor(3.0, alive);
                cpu = 100.0 * (double)(std::clock() - c) / CLOCKS_PER_SEC / 3.0;
                if (n <= 6) break;
            }
            std::printf("        left alone: %d frames in 3 s, %.1f %% of a core (last reason: %s)\n", n, cpu, m_redraw.why());
            check(alive && n <= 6, "left alone it draws about once a second");
            auto spin = m_rt.ctx().ecs.entity().set<Spinner>({1.0f, 0.0f});
            n = stepFor(2.0, alive);
            std::printf("        with a Spinner: %d frames in 2 s\n", n);
            check(alive && n >= 15, "a playing animation is drawn");   // 10 fps unfocused
            spin.destruct();
            stepFor(2.0, alive);
            bool ran = false;
            jobs::onMain([&] { ran = true; });
            stepFor(0.5, alive);
            check(ran, "a job's main-thread callback is picked up while idle");
            m_redraw.continuous = true;
            n = stepFor(2.0, alive);
            m_redraw.continuous = false;
            check(alive && n >= 15, "Update Continuously draws every frame");
        }

        m_smokeDetachScene = true;
        alive = alive && frames(30);
        check(m_sceneHostWindow != nullptr && m_sceneHostWindow != m_window,
              "the Scene View torn off is hosted by its own OS window");
        check(ImGui::GetPlatformIO().Viewports.Size > 1, "which the platform created as a tool window");
        alive = alive && frames(30);
        check(alive, "the editor keeps running with a detached panel");
        return failures;
    }

private:
    // ── Drawing only for a reason (WO-061) ──────────────────────────────────
    // One turn of the editor's loop. False: the window closed.
    bool step() {
        float dt = 0.0f;
        if (!waitForReason()) return true;
        if (!m_rt.frameBegin(dt)) return false;
        drawOrTick(dt);
        return true;
    }
    // --smoke: turns of the loop for a time; the frames drawn.
    int stepFor(double secs, bool& alive) {
        const uint64_t before = m_redraw.frames();
        for (const double end = seconds() + secs; alive && seconds() < end;) alive = step();
        return (int)(m_redraw.frames() - before);
    }
    static double seconds() { return steadyNowNs() / 1e9; }

    // Whether any of the editor can be seen: the main window, or a detached
    // panel, which can be on another display while the main window is covered.
    bool anythingVisible() {
        if (m_rt.canPresent()) return true;
        const auto& vps = ImGui::GetPlatformIO().Viewports;
        for (int i = 1; i < vps.Size; ++i)
            if (!(vps[i]->Flags & ImGuiViewportFlags_IsMinimized)) return true;
        return false;
    }

    // False: nothing to draw yet, and a wait has passed. With no reason to
    // draw this waits for an event, waking ten times a second to look for work
    // other threads finished.
    bool waitForReason() {
        findReasons();
        if (m_editor.simState == SimState::Playing || m_redraw.active(seconds()) ||
            m_rt.platform().shouldClose()) return true;
        if (m_rt.platform().waitEvents(0.1)) m_redraw.request(seconds(), "event");
        findReasons();
        // A blinking text cursor needs a few frames a second.
        return m_rt.platform().shouldClose() ||
               m_redraw.due(seconds(), ImGui::GetIO().WantTextInput ? 0.25 : edui::Redraw::kKeepAlive);
    }

    // Everything that changes the picture, or that a frame must pick up. It is
    // asked ten times a second while idle, so each question is cheap.
    void findReasons() {
        const double now = seconds();
        const ImGuiContext& g = *ImGui::GetCurrentContext();
        bool key = false;
        for (const ImGuiKeyData& k : g.IO.KeysData) key = key || k.Down;
        // Held keys and buttons (a fly camera, a drag) send no events.
        if (g.InputEventsQueue.Size > 0 || key || ImGui::IsAnyMouseDown()) m_redraw.request(now, "input");
        if (m_editor.simState == SimState::Playing) m_redraw.request(now, "playing");
        if (m_editor.simState != m_redrawnState) { m_redrawnState = m_editor.simState; m_redraw.request(now, "play state"); }
        if (m_showProfiler) m_redraw.request(now, "profiler");
        if (m_loader.pendingCount() > 0 || m_loader.parkedCount() > 0 ||
            m_rt.assetService().pendingCount() > 0) m_redraw.request(now, "loading");
        if (m_cookService && m_cookService->isCooking()) m_redraw.request(now, "cooking");
        if (jobs::mainPending()) m_redraw.request(now, "job finished");
        if (const uint64_t n = elog::written(); n != m_logSeen) { m_logSeen = n; m_redraw.request(now, "log"); }
        // Spinners and animators play in the viewport while editing.
        if (m_editor.simState == SimState::Editing && !m_redraw.active(now) && animating()) m_redraw.request(now, "animation");
    }
    bool animating() {
        bool on = false;
        auto& ecs = m_rt.ctx().ecs;
        ecs.each([&](const Spinner& s) { on = on || s.speedYaw != 0.0f || s.speedPitch != 0.0f; });
        if (!on) ecs.each([&](const Animator& a) { on = on || a.playing; });
        return on;
    }

    // One frame, after frameBegin. Nothing of it can be seen: no drawing, but
    // loading and a running simulation go on.
    void drawOrTick(float dt) {
        if (anythingVisible()) {
            findReasons();   // what frameBegin's events brought
            m_redraw.drawn(seconds());
            frame(dt);
            m_rt.frameEnd();
            return;
        }
        updateFrameCap();
        InputSystem::get().processEvents();
        drainLoader();
        if (m_editor.simState == SimState::Playing) m_rt.tickNoRender(dt);
        else                                        jobs::pumpMain();
        m_rt.frameEnd(false);
    }
    void drainLoader() {
        AssetStorage storage{m_rt.ctx().assets, m_rt.ctx().textures, m_rt.ctx().materials,
                             m_rt.ctx().skeletons, m_rt.ctx().clips};
        m_loader.drainOne(storage);   // legacy loader — one per frame
    }
    edui::Redraw m_redraw;
    uint64_t     m_logSeen = 0;
    SimState     m_redrawnState = SimState::Editing;

    // Editing in no focused window: ten frames a second (DR-0040). A detached
    // panel is a window too. Playing, it is the game, under the game's caps.
    void updateFrameCap() {
        const bool playing = m_editor.simState == SimState::Playing;
        bool focused = wsi::isFocused(m_window);
        for (ImGuiViewport* vp : ImGui::GetPlatformIO().Viewports)
            if (wsi::WindowHandle w = imguiViewportWindow(vp)) focused = focused || wsi::isFocused(w);
        const auto& g = m_rt.project().graphics;
        const double cap  = playing ? g.maxFps : 0.0;
        const double away = playing ? g.unfocusedMaxFps : focused ? 0.0 : kUnfocusedEditorFps;
        // The game's vsync choice is for the game, not for editing it.
        if (const bool vs = !playing || g.vsync; vs != m_vsync) { m_vsync = vs; m_rt.setVsync(vs); }
        if (cap == m_cap && away == m_unfocusedCap) return;
        m_cap = cap; m_unfocusedCap = away;
        m_rt.setFrameCap(cap, away);
    }
    static constexpr double kUnfocusedEditorFps = 10.0;
    bool   m_vsync = false;   // as last set; the first frame sets it
    double m_cap = -1.0, m_unfocusedCap = -1.0;   // as last set

    bool   m_kitQuit = false;   // a kit asked to quit: its Play stops between frames

    void frame(float dt) {
            if (std::exchange(m_kitQuit, false)) onStop();
            updateFrameCap();
            // ---- Events (platform polled by runtime in frameBegin) ----
            InputSystem::get().processEvents(); // drain queue → update double-buffer

            // ---- Drain legacy async loader (runtime drains AssetService) ----
            drainLoader();

            // ---- ImGui frame start (must come before any ImGui calls) ----
            imguiNewFrame();
            // Gate gameplay input when ImGui owns the keyboard/mouse. EXCEPT
            // when the game has locked the cursor (FPS capture): the game owns
            // the mouse exclusively, so don't let ImGui's WantCaptureMouse
            // (which flickers true on the frozen cursor) eat clicks — that was
            // silently disabling shooting mid-play. Freeing the cursor (Esc)
            // restores normal ImGui gating so panels stay clickable.
            { auto& io = ImGui::GetIO();
              const bool __playing = (m_editor.simState == SimState::Playing);
              const bool __cursorLocked =
                  wsi::cursorMode(m_window) == CursorMode::Captured;
              InputSystem::get().setUICapture(
                  __playing ? io.WantTextInput : io.WantCaptureKeyboard,
                  __cursorLocked ? false : io.WantCaptureMouse);
              // Captured play-mode cursor is GAME input: ImGui must not see
              // the invisible mouse at all, or panels stay clickable and
              // steal edits mid-play. Esc (release) restores editor UI.
              const bool __capFocused = wsi::isFocused(m_lastCaptureWin);
              if (__playing && __cursorLocked && __capFocused)
                  io.ConfigFlags |=  ImGuiConfigFlags_NoMouse;
              else
                  io.ConfigFlags &= ~ImGuiConfigFlags_NoMouse; }
            // BeginFrame MUST be outside any Begin/End block —
            // it creates an internal transparent overlay window.
            gizmoBeginFrame();
            { auto ctx = buildCtx(); gizmoHandleHotkeys(m_window, ctx); }

            // ---- Editor camera ----
            // Use the OS window that currently hosts the Scene View panel.
            // When docked: main window. When detached: the OS child window.
            wsi::WindowHandle camWin = m_sceneHostWindow ? m_sceneHostWindow : m_window;
            updateEditorCamera(m_cam, m_input, camWin, dt, m_sceneViewHovered);
            // ---- Play-mode cursor capture (FPS mouse-look) ----
            {
                // Capture on the window that HOSTS the Game View — detached
                // panels are separate OS windows and own the play input.
                wsi::WindowHandle gw = m_gameHostWindow ? m_gameHostWindow : m_window;
                if (m_lastCaptureWin && m_lastCaptureWin != gw)
                    wsi::setCursorMode(m_lastCaptureWin, CursorMode::Normal);
                m_lastCaptureWin = gw;
                const bool playing = (m_editor.simState == SimState::Playing);
                if (playing && !m_wasPlaying) m_playCursorLocked = true;
                // FAIL-SAFE: losing focus always releases the cursor (the
                // alt-tab rule) — a hidden cursor can never strand the UI.
                if (playing && m_playCursorLocked && !wsi::isFocused(gw))
                    m_playCursorLocked = false;
                if (playing) {
                    InputSystem::get().setActiveWindow(gw);
                    const bool escNow = wsi::isKeyDown(gw, Key::Escape);
                    if (escNow && !m_escPrev) {
                        if (m_playCursorLocked) m_playCursorLocked = false; // 1st Esc: free mouse
                        else onStop();                                       // 2nd Esc: stop play
                    }
                    m_escPrev = escNow;
                    const CursorMode want = m_playCursorLocked ? CursorMode::Captured
                                                : CursorMode::Normal;
                    if (wsi::cursorMode(gw) != want)
                        wsi::setCursorMode(gw, want);
                } else {
                    m_escPrev = false;
                    InputSystem::get().setActiveWindow(m_window);
                    if (m_playCursorLocked) { m_playCursorLocked = false;
                        wsi::setCursorMode(gw, CursorMode::Normal); }
                }
                m_wasPlaying = playing;

            }

            // ---- Camera matrices ----
            float view[16], proj[16];
            m_cam.getViewMatrix(view);
            // Guarded like the game-view path below. Unreachable while the
            // editor always has a device, but sceneH() is 0 on any renderer
            // without a framebuffer (render/renderer_null.h), and the two
            // paths disagreeing was a latent divide by zero.
            const float sceneAspect = m_rt.sceneH() > 0
                ? float(m_rt.sceneW()) / float(m_rt.sceneH()) : 16.0f / 9.0f;
            viewmath::perspective(proj, m_rt.fov(), sceneAspect,
                                  0.1f, 1000.0f,
                                  bgfx::getCaps()->homogeneousDepth);

            // ---- Runtime tick (ECS systems + scene render) ----
            // Resize scene FB before rendering — avoids race condition
            // where tick() renders to old FB while panel shows new empty FB.
            // The FB aspect MUST equal the panel aspect: the Scene View
            // stretches the texture to fill the panel, so any mismatch
            // distorts the image (a strip-shaped panel squishes the scene).
            // Supersample by a UNIFORM factor (capped 2x) for free SSAA —
            // per-axis max() would change the aspect.
            const float ssaa = std::min(2.0f, std::max(1.0f,
                std::min((float)m_rt.width()  / (float)m_desiredSceneW,
                         (float)m_rt.height() / (float)m_desiredSceneH)));
            const int renderW = (int)(m_desiredSceneW * ssaa);
            const int renderH = (int)(m_desiredSceneH * ssaa);
            // Debounce: recreate the FB only once the panel size has been
            // stable for a few frames (a live drag changes it every frame —
            // recreating per frame churns 6 GPU resources each time), and
            // only when it differs by > 8px (resize-animation hysteresis).
            if (m_desiredSceneW == m_lastDesiredW &&
                m_desiredSceneH == m_lastDesiredH) {
                if (m_desiredStableFrames < 1000) ++m_desiredStableFrames;
            } else {
                m_desiredStableFrames = 0;
                m_lastDesiredW = m_desiredSceneW;
                m_lastDesiredH = m_desiredSceneH;
            }
            const int dw = std::abs(renderW - m_rt.sceneW());
            const int dh = std::abs(renderH - m_rt.sceneH());
            if ((dw > 8 || dh > 8) && m_desiredStableFrames >= 5)
                m_rt.createSceneFB(renderW, renderH);

            m_rt.tick(dt, view, proj, ImGuizmo::IsUsing());

            // ---- Game world update (plugins tick during play) ----
            // Paused skips this — the runtime no-ops only when not simulating,
            // so pause is purely "don't call tickSimulation".
            if (m_editor.simState == SimState::Playing)
                m_rt.tickSimulation(dt);

            // ---- Editor UI (all ImGui panel draws) ----
            renderUI(view, proj);

            // ---- Submit ImGui draw data (runtime flips in frameEnd) ----
            imguiRender();
            imguiRenderViewports();
    }

public:
    void shutdown() {
        // Cached world queries must die BEFORE the runtime destroys their
        // worlds (cmd+q during play crashed here: query_fini on a dead world).
        m_cameraFinder.reset();
        // Plugins detach in EngineRuntime::shutdown() — runtime owns them.
        imguiShutdown();
    }

private:
    EngineRuntime&  m_rt;
    wsi::WindowHandle m_window = nullptr; // owned by the runtime's platform
    std::filesystem::path m_projectRoot;
    std::filesystem::path m_scenePath;
    AsyncLoader      m_loader;
    assetlib::AssetRegistry* m_assetLib    = nullptr;
    CookService*             m_cookService = nullptr;
    EditorCamera   m_cam;
    EditorInput    m_input;
    PrimaryCameraFinder m_cameraFinder; // game-view camera (cached query)
    EditorState    m_editor;
    GizmoState     m_gizmo;
    bool           m_sceneViewHovered = true;
    bool           m_playCursorLocked = false;
    bool           m_escPrev          = false;
    bool           m_wasPlaying       = false;
    float          m_sceneAspect      = 16.0f / 9.0f;
    wsi::WindowHandle m_sceneHostWindow = nullptr; // window hosting Scene View
    bool           m_smokeDetachScene = false;      // --smoke: tear the Scene View off
    wsi::WindowHandle m_gameHostWindow  = nullptr; // window hosting Game View
    wsi::WindowHandle m_lastCaptureWin  = nullptr; // un-hide cursor on host switch
    int            m_desiredSceneW    = 1280;
    int            m_desiredSceneH    = 720;
    int            m_lastDesiredW     = 0;    // FB-recreate debounce
    int            m_lastDesiredH     = 0;
    int            m_desiredStableFrames = 0;
    // Play mode — sim state/world owned by the runtime (m_rt.simWorld()).
    bool                          m_showProjectSettings = false;
    bool                          m_showProfiler        = false;
    bool                          m_showPlugins         = true;
    bool                          m_focusPlugins        = false;
    bool                          m_showKitErrorModal   = false;
    PluginWindows                 m_pluginWindows;   // per-plugin dockable windows
    PanelVisibility               m_panels;          // View > Panels toggles
    bool                          m_resetLayout      = false;
    // Commands and their chords, per keyboard convention (editor/core). The
    // same map the libgui front end uses; ImGui feeds it through
    // imgui_shortcuts.h.
    shortcuts::ShortcutMap        m_shortcuts;
    ProjectSettingsState          m_projectSettingsState;

    // Build a fresh EngineContext for this frame's panels.
    // Stack-allocated — valid only for the duration of renderUI().
    EngineContext buildCtx() {
        auto& rc = m_rt.ctx();
        return EngineContext{
            rc.ecs, rc.assets, rc.textures,
            rc.materials, rc.project,
            m_editor, m_gizmo, rc.assetLib, rc.primitives,
            rc.assetService, rc.sceneService,
            rc.skeletons, rc.clips, rc.clipLibrary
        };
    }

    // The platform says which keyboard convention it follows (Cmd vs Ctrl);
    // the user's rebindings live in ~/.engine/shortcuts.json. A bad file is
    // reported and ignored whole — the defaults still work.
    void initShortcuts() {
        m_shortcuts.setConvention(m_rt.platform().keyboardConvention());
        shortcuts::defineEditorCommands(m_shortcuts);
        const auto path = ProjectContext::homeDir() / ".engine" / "shortcuts.json";
        if (std::ifstream in{path}) {
            std::stringstream ss; ss << in.rdbuf();
            std::string err;
            if (!m_shortcuts.overridesFromJson(ss.str(), err))
                LOG_WARN("Editor", "%s ignored: %s", path.string().c_str(), err.c_str());
        }
        for (const auto& c : m_shortcuts.conflicts())
            LOG_WARN("Editor", "shortcut %s is bound to both %s and %s",
                     m_shortcuts.spell(c.chord).c_str(), c.first.c_str(), c.second.c_str());
    }

    void onPlay() {
        if (m_editor.simState == SimState::Paused) {
            m_editor.simState = SimState::Playing; return;
        }
        if (m_editor.simState != SimState::Editing) return;
        // Assets still streaming in snapshot WITHOUT their meshes — the game
        // world is populated instantly and won't receive late async fixups.
        if (m_loader.pendingCount() > 0)
            LOG_WARN("Sim", "%d asset(s) still loading — they will be missing "
                     "from this play session", m_loader.pendingCount());
        // Snapshot mode: the runtime serializes the editor world and
        // simulates a fresh copy, so Stop restores editing state untouched.
        if (m_rt.startSimulation(EngineRuntime::SimMode::Snapshot)) {
            m_editor.simState = SimState::Playing;
            // Surface any kit that failed to load (bad path, ABI mismatch).
            if (m_rt.kits().anyFailed()) m_showKitErrorModal = true;
        }
    }
    void onPause() {
        if (m_editor.simState == SimState::Playing)
            m_editor.simState = SimState::Paused;
        else if (m_editor.simState == SimState::Paused)
            m_editor.simState = SimState::Playing;
    }
    void onStop() {
        if (m_editor.simState == SimState::Editing) return;
        m_rt.stopSimulation();
        m_cameraFinder.reset(); // sim world died — drop its cached query
        m_editor.simState = SimState::Editing;
    }
    // Rebuild the dockspace to a sane default (View > Reset Layout). Also
    // un-hides every panel, so this recovers a lost/broken layout in one click.
    void buildDefaultLayout(ImGuiID root) {
        ImGui::DockBuilderRemoveNode(root);
        ImGui::DockBuilderAddNode(root, ImGuiDockNodeFlags_DockSpace);
        ImGui::DockBuilderSetNodeSize(root, ImGui::GetMainViewport()->WorkSize);

        ImGuiID center = root, left, right, bottom, bottomR;
        left    = ImGui::DockBuilderSplitNode(center, ImGuiDir_Left,  0.18f, nullptr, &center);
        right   = ImGui::DockBuilderSplitNode(center, ImGuiDir_Right, 0.24f, nullptr, &center);
        bottom  = ImGui::DockBuilderSplitNode(center, ImGuiDir_Down,  0.30f, nullptr, &center);
        bottomR = ImGui::DockBuilderSplitNode(bottom, ImGuiDir_Right, 0.40f, nullptr, &bottom);

        ImGui::DockBuilderDockWindow(ICON_FA_SITEMAP " Hierarchy",  left);
        ImGui::DockBuilderDockWindow(ICON_FA_EYE " Scene View",     center);
        ImGui::DockBuilderDockWindow(ICON_FA_GAMEPAD " Game View",  center);
        ImGui::DockBuilderDockWindow(ICON_FA_WRENCH " Inspector",   right);
        ImGui::DockBuilderDockWindow(ICON_FA_CHART_LINE " Stats",   right);
        ImGui::DockBuilderDockWindow(ICON_FA_TERMINAL " Console",   bottom);
        ImGui::DockBuilderDockWindow(ICON_FA_FOLDER_OPEN " Assets", bottom);
        ImGui::DockBuilderDockWindow(ICON_FA_SCREWDRIVER_WRENCH " Plug-in Manager", bottomR);
        ImGui::DockBuilderFinish(root);

        m_panels = PanelVisibility{};   // reveal everything again
        m_showPlugins = true;
    }

    void drawSceneViewPanel(const float view[16], const float proj[16],
                            EngineContext& ctx) {
        // Set position/size on first run (no ini file = always first run)
        ImGuiViewport* _vp = ImGui::GetMainViewport();
        ImGui::SetNextWindowPos(
            ImVec2(_vp->WorkPos.x + 250, _vp->WorkPos.y + 30),
            ImGuiCond_FirstUseEver);
        ImGui::SetNextWindowSize(
            ImVec2(_vp->WorkSize.x - 500, _vp->WorkSize.y - 60),
            ImGuiCond_FirstUseEver);
        if (m_smokeDetachScene) {
            // Straddle the main window's right edge: a window not wholly inside
            // a host viewport gets an OS window of its own, as a drag would.
            m_smokeDetachScene = false;
            ImGui::SetNextWindowDockID(0, ImGuiCond_Always);
            ImGui::SetNextWindowPos(ImVec2(_vp->Pos.x + _vp->Size.x - 160.0f, _vp->Pos.y + 80.0f),
                                    ImGuiCond_Always);
            ImGui::SetNextWindowSize(ImVec2(480.0f, 320.0f), ImGuiCond_Always);
        }
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
        ImGui::Begin(ICON_FA_EYE " Scene View", &m_panels.sceneView);
        ImGui::PopStyleVar();

        // Track which OS window hosts this panel for camera input.
        if (ImGuiViewport* vp = ImGui::GetWindowViewport())
            m_sceneHostWindow = imguiViewportWindow(vp);

        ImVec2 avail = ImGui::GetContentRegionAvail();
        if (avail.x < 16.0f) avail.x = 16.0f;
        if (avail.y < 16.0f) avail.y = 16.0f;

        // Free aspect — FB and projection both adapt to panel dimensions.
        // Projection matrix uses sceneW/sceneH so circles are always circles.
        // A portrait panel shows less horizontal content (narrower hFOV),
        // a wide panel shows more. No distortion, just different FOV coverage.
        m_desiredSceneW = std::max((int)avail.x, 64);
        m_desiredSceneH = std::max((int)avail.y, 64);

        ImTextureID tid = (ImTextureID)(uintptr_t)m_rt.renderer().sceneColorTexture().idx;
        ImVec2 cursorPos = ImGui::GetCursorScreenPos();
        ImGui::Image(tid, avail);
        const ImVec2 dispSize = avail;

        // Gizmo overlays the scene image — SetRect here overrides the one
        // set in gizmoBeginFrame(), giving it the correct panel coordinates
        ImGuizmo::SetDrawlist(); // use Scene View draw list, not gizmo overlay
        ImGuizmo::SetRect(cursorPos.x, cursorPos.y, dispSize.x, dispSize.y);
        drawGizmo(ctx, view, proj);
        m_sceneViewHovered = ImGui::IsWindowHovered() || m_input.rightMouseHeld;

        // Camera is active when this panel is hovered OR while right-dragging
        // (dragging keeps hover true so camera doesn't cut out mid-drag)

        ImGui::End();
    }

    void renderUI(const float view[16], const float proj[16]) {
        // ── Fullscreen DockSpace host ────────────────────────────
        // Covers the entire window. PassthruCentralNode lets the bgfx
        // 3D scene show through the undocked center area.
        {
            ImGuiViewport* vp = ImGui::GetMainViewport();
            ImGui::SetNextWindowPos(vp->WorkPos);
            ImGui::SetNextWindowSize(vp->WorkSize);
            ImGui::SetNextWindowViewport(vp->ID);
            ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding,   0.0f);
            ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
            ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding,    ImVec2(0,0));

            constexpr ImGuiWindowFlags kHostFlags =
                ImGuiWindowFlags_NoDocking         |
                ImGuiWindowFlags_NoTitleBar         |
                ImGuiWindowFlags_NoCollapse         |
                ImGuiWindowFlags_NoResize           |
                ImGuiWindowFlags_NoMove             |
                ImGuiWindowFlags_NoBringToFrontOnFocus |
                ImGuiWindowFlags_NoNavFocus         |
                ImGuiWindowFlags_NoBackground;

            ImGui::Begin("##DockHost", nullptr, kHostFlags);
            ImGui::PopStyleVar(3);

            ImGuiID dsid = ImGui::GetID("MainDockSpace");
            if (m_resetLayout) { buildDefaultLayout(dsid); m_resetLayout = false; }
            ImGui::DockSpace(dsid, ImVec2(0,0),
                ImGuiDockNodeFlags_None);

            ImGui::End();
        }

        // ── Menu bar ─────────────────────────────────────────────
        drawMenuBar({
            [this]{ saveScene(); },
            [this]{ setProject(m_rt.ctx().project); },
            [this]{ wsi::requestClose(m_window); },
            [this]{ m_showProjectSettings = true; },
            [this]{ m_editor.undoStack.undo(m_rt.ctx().ecs); },
            [this]{ m_editor.undoStack.redo(m_rt.ctx().ecs); },
            m_editor.undoStack.canUndo(),
            m_editor.undoStack.canRedo(),
            m_editor.undoStack.undoDescription(),
            m_editor.undoStack.redoDescription(),
            m_projectRoot.empty() ? std::string{}
                : m_projectRoot.filename().string(),
            &m_showProfiler,
            &m_showPlugins,
            &m_focusPlugins,
            &m_panels,
            [this]{ m_resetLayout = true; },
            // MEASURED each frame, not cached: the traffic lights move with
            // the system appearance and accessibility settings, and the user
            // can change those while the editor is running.
            platwin::titleBarInset(m_rt.platform().nativeWindowHandle()),
            platwin::titleBarHeight(m_rt.platform().nativeWindowHandle()),
            [this]{ platwin::beginWindowDrag(m_rt.platform().nativeWindowHandle()); },
            [this]{ platwin::toggleWindowZoom(m_rt.platform().nativeWindowHandle()); },
            [this]{ platwin::minimizeWindow(m_rt.platform().nativeWindowHandle()); },
            platwin::titleBarNeedsCustomButtons(),
            &m_shortcuts,
            &m_redraw.continuous
        });

        // Editor commands (editor/core/editor_commands.h). These were
        // "LeftSuper + key" checks, i.e. Cmd on a Mac and the Windows key
        // everywhere else — so none of them worked off macOS. Escape (stop)
        // is handled with the cursor-capture logic above.
        imgui_shortcuts::dispatch(m_shortcuts, [this](std::string_view id) {
            if      (id == cmd::Save)     saveScene();
            else if (id == cmd::Undo)     m_editor.undoStack.undo(m_rt.ctx().ecs);
            else if (id == cmd::Redo)     m_editor.undoStack.redo(m_rt.ctx().ecs);
            else if (id == cmd::Settings) m_showProjectSettings = true;
            else if (id == cmd::PlayPause) {
                if (m_editor.simState == SimState::Editing) onPlay();
                else onPause();
            }
        });

        auto ctx = buildCtx();

        if (m_panels.sceneView) drawSceneViewPanel(view, proj, ctx);
        if (m_panels.inputBindings)
            drawInputBindingsPanel(m_projectRoot, m_rt.inputManager(),
                                   &m_panels.inputBindings);

        // ── Game view ────────────────────────────────────────────
        float gameView[16], gameProj[16], gameClear[4];
        float aspect = m_rt.sceneW() > 0
            ? (float)m_rt.sceneW() / (float)m_rt.sceneH() : 16.0f/9.0f;
        // During play: use sim world camera + render sim world entities
        // During edit: use editor world camera (simWorld() == editor world)
        const bool inSim = m_editor.simState != SimState::Editing
                           && m_rt.simulating();
        flecs::world& camWorld = inSim ? m_rt.simWorld() : m_rt.ctx().ecs;
        const ColourGrading* gameGrading = nullptr;
        bool hasCam = m_cameraFinder.find(camWorld, gameView, gameProj,
                                          aspect, gameClear,
                                          bgfx::getCaps()->homogeneousDepth,
                                          &gameGrading);
        if (hasCam) {
            // Colour stage B: the game view shows the camera's grade, exactly as
            // the standalone player will. The scene viewport keeps the defaults.
            m_rt.renderer().setDisplayTransform(
                DisplayView::Game,
                resolveDisplayTransform(gameGrading, m_rt.luts(),
                                        m_rt.project().projectRoot));
            flecs::world* renderWorld = inSim ? &m_rt.simWorld() : nullptr;
            m_rt.renderGameView(gameView, gameProj, gameClear, renderWorld);
        }
        drawGameViewPanel(gpu::toBgfx(m_rt.renderer().gameColorTex()), hasCam,
                         m_editor.simState,
                         m_rt.sceneW(), m_rt.sceneH(),
                         [this]{ onPlay(); },
                         [this]{ onPause(); },
                         [this]{ onStop(); },
                         &m_panels.gameView,
                         (void**)&m_gameHostWindow);

        // Stats
        if (m_panels.stats) {
        ImGui::Begin(ICON_FA_CHART_LINE " Stats", &m_panels.stats);
        ImGui::Text("FPS: %.1f",      ImGui::GetIO().Framerate);
        ImGui::Text("Frame: %.2f ms", 1000.0f / std::max(ImGui::GetIO().Framerate, 1.0f));
#if !defined(NDEBUG)
        // The redraw indicator: it turns once a frame, so drawing for nothing
        // shows at once, and it names the reason.
        ImGui::Text("Redraw: %c  %s", "|/-\\"[m_redraw.frames() % 4], m_redraw.why());
#endif
        ImGui::Text("Renderer: Metal");
        ImGui::Text("Camera: (%.2f, %.2f, %.2f)",
                    m_cam.position.x, m_cam.position.y, m_cam.position.z);
        ImGui::Text("Yaw: %.2f  Pitch: %.2f", m_cam.yaw, m_cam.pitch);
        ImGui::Separator();
        ImGui::TextDisabled("Hold RMB + WASD/QE to fly. Shift = faster.");
        if (m_cookService) {
            auto cs = m_cookService->stats();
            ImGui::Separator();
            if (cs.active) {
                ImGui::TextColored({1.0f,0.8f,0.2f,1.0f},
                    "Cooking: %s", cs.currentAsset.c_str());
                ImGui::Text("Progress: %d / %d", cs.cooked, cs.total);
            } else {
                ImGui::TextColored({0.4f,1.0f,0.4f,1.0f}, "Assets ready");
            }
            if (cs.failed > 0)
                ImGui::TextColored({1.0f,0.3f,0.3f,1.0f},
                    "Failed: %d", cs.failed);
        }
        ImGui::End();
        }

        drawHierarchyPanel(ctx, &m_panels.hierarchy);
        drawInspectorPanel(ctx, &m_panels.inspector);
        drawAssetBrowserPanel(ctx, m_loader, m_cookService, &m_panels.assets);
        drawConsolePanel(&m_panels.console);
        drawInternalConsolePanel(&m_panels.internalConsole);
        drawPluginsPanel(&m_showPlugins, &m_focusPlugins, m_rt.plugins(),
                         m_rt.project(), m_rt.kits(), m_rt.simulating(),
                         m_pluginWindows,
                         [this](const std::string& n){ m_rt.kitLoad(n);   },
                         [this](const std::string& n){ m_rt.kitUnload(n); });
        drawPluginWindows(m_rt.plugins(), m_pluginWindows, m_rt.simulating());
        drawKitErrorModal(&m_showKitErrorModal, m_rt.kits());
        drawProfilerPanel(&m_showProfiler, m_rt.frameArena());
        drawProjectSettings(&m_showProjectSettings,
                            m_editor.simState,
                            m_projectSettingsState);
    }
};
