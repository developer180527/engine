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
#include "components/demo_grid.h"
#include "editor/core/session.h"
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
        : m_rt(rt), m_window(window), m_s(rt, window) {}
    ~EditorApp() = default;

    EditorApp(const EditorApp&)            = delete;
    EditorApp& operator=(const EditorApp&) = delete;

    void setRegistry(assetlib::AssetRegistry* r)           { m_s.setRegistry(r); }
    void setProjectRoot(const std::filesystem::path& root) { m_s.setProjectRoot(root); }
    void setCookService(CookService* cs)                   { m_s.setCookService(cs); }
    void requestAssetRefresh()                             { m_s.requestAssetRefresh(); }
    void setProject(const ProjectContext& ctx) {
        getTerminal().setProjectRoot(ctx.projectRoot.string());
        m_s.setProject(ctx);
    }
    void saveScene() { m_s.saveScene(); }

    // Requires ImGui to be initialized already (main.cpp does imguiInit +
    // applyEditorTheme before the project hub, which also draws ImGui).
    void init() { m_s.init(); }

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
        check(m_s.editor().simState == SimState::Editing && !m_rt.simulating(), "it opens editing");
        check(m_sceneHostWindow != nullptr && m_sceneHostWindow == m_window,
              "the Scene View is drawn, in the main window");

        onPlay();
        alive = alive && frames(60);
        check(m_s.editor().simState == SimState::Playing && m_rt.simulating(), "Play starts the simulation");
        const uint64_t ticks = m_rt.simulationTicks();
        alive = alive && frames(30);
        check(m_rt.simulationTicks() > ticks, "and it advances while playing");

        onStop();
        alive = alive && frames(10);
        check(m_s.editor().simState == SimState::Editing && !m_rt.simulating(), "Stop returns to editing");

        // Left alone it stops drawing; a Spinner, or work another thread
        // finished, starts it again. The user's mouse crossing the window is a
        // reason too, so the quiet stretch gets three tries.
        if (!anythingVisible()) std::printf("  skip  drawing only for a reason: the window is covered\n");
        else {
            int n = 0;
            double cpu = 0;
            // Nothing in the world but the project's own: no demo grid, whose
            // spinners kept the editor drawing every frame (BUG-0272). The
            // spinners are not stopped here: that hid it.
            check(m_rt.ctx().ecs.count<DemoGrid>() == 0, "the world holds only the project's entities (no demo grid)");
            for (int tries = 0; alive && tries < 3; ++tries) {
                stepFor(2.0, alive);
                const std::clock_t c = std::clock();   // CPU time; wall time on Windows
                n = stepFor(3.0, alive);
                cpu = 100.0 * (double)(std::clock() - c) / CLOCKS_PER_SEC / 3.0;
                if (n <= 6) break;
            }
            std::printf("        left alone: %d frames in 3 s, %.1f %% of a core (last reason: %s)\n", n, cpu, m_s.redraw().why());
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
            m_s.redraw().continuous = true;
            n = stepFor(2.0, alive);
            m_s.redraw().continuous = false;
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
        if (!m_s.waitForReason([this] { return uiActivity(); })) return true;
        if (!m_rt.frameBegin(dt)) return false;
        drawOrTick(dt);
        return true;
    }
    // --smoke: turns of the loop for a time; the frames drawn.
    int stepFor(double secs, bool& alive) {
        const uint64_t before = m_s.redraw().frames();
        for (const double end = seconds() + secs; alive && seconds() < end;) alive = step();
        return (int)(m_s.redraw().frames() - before);
    }
    static double seconds() { return EditorSession::seconds(); }

    // Whether any of the editor can be seen: the main window, or a detached
    // panel, which can be on another display while the main window is covered.
    bool anythingVisible() {
        if (m_rt.canPresent()) return true;
        const auto& vps = ImGui::GetPlatformIO().Viewports;
        for (int i = 1; i < vps.Size; ++i)
            if (!(vps[i]->Flags & ImGuiViewportFlags_IsMinimized)) return true;
        return false;
    }

    // What ImGui is doing, for the session's redraw reasons. Held keys and
    // buttons (a fly camera, a drag) send no events, so they count too.
    UiActivity uiActivity() {
        const ImGuiContext& g = *ImGui::GetCurrentContext();
        bool key = false;
        for (const ImGuiKeyData& k : g.IO.KeysData) key = key || k.Down;
        UiActivity a;
        a.input = g.InputEventsQueue.Size > 0 || key || ImGui::IsAnyMouseDown();
        a.textInput = ImGui::GetIO().WantTextInput;
        a.profilerOpen = m_showProfiler;
        return a;
    }

    // One frame, after frameBegin. Nothing of it can be seen: no drawing, but
    // loading and a running simulation go on.
    void drawOrTick(float dt) {
        if (anythingVisible()) {
            m_s.findReasons(uiActivity());   // what frameBegin's events brought
            m_s.redraw().drawn(seconds());
            frame(dt);
            m_rt.frameEnd();
            return;
        }
        m_s.tickHidden(dt, anyFocused());
    }
    // Whether the main window or a detached panel's window has focus.
    bool anyFocused() {
        bool focused = wsi::isFocused(m_window);
        for (ImGuiViewport* vp : ImGui::GetPlatformIO().Viewports)
            if (wsi::WindowHandle w = imguiViewportWindow(vp)) focused = focused || wsi::isFocused(w);
        return focused;
    }

    void frame(float dt) {
            // A kit's quit, the frame cap, input, one loaded asset.
            m_s.beginFrame(anyFocused());

            // ---- ImGui frame start (must come before any ImGui calls) ----
            imguiNewFrame();
            // Gate gameplay input when ImGui owns the keyboard/mouse. EXCEPT
            // when the game has locked the cursor (FPS capture): the game owns
            // the mouse exclusively, so don't let ImGui's WantCaptureMouse
            // (which flickers true on the frozen cursor) eat clicks — that was
            // silently disabling shooting mid-play. Freeing the cursor (Esc)
            // restores normal ImGui gating so panels stay clickable.
            { auto& io = ImGui::GetIO();
              const bool __playing = m_s.playing();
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

            // ---- Editor camera ----
            // Use the OS window that currently hosts the Scene View panel.
            // When docked: main window. When detached: the OS child window.
            wsi::WindowHandle camWin = m_sceneHostWindow ? m_sceneHostWindow : m_window;
            updateEditorCamera(m_s.camera(), m_input, camWin, dt, m_sceneViewHovered);
            // ---- Play-mode cursor capture (FPS mouse-look) ----
            {
                // Capture on the window that HOSTS the Game View — detached
                // panels are separate OS windows and own the play input.
                wsi::WindowHandle gw = m_gameHostWindow ? m_gameHostWindow : m_window;
                if (m_lastCaptureWin && m_lastCaptureWin != gw)
                    wsi::setCursorMode(m_lastCaptureWin, CursorMode::Normal);
                m_lastCaptureWin = gw;
                const bool playing = m_s.playing();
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

            // ---- The scene target, the world, the simulation ----
            float view[16], proj[16];
            m_s.sceneCamera(view, proj);
            m_s.tickWorld(dt, view, proj, ImGuizmo::IsUsing());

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
        m_s.shutdown();
        // Plugins detach in EngineRuntime::shutdown() — runtime owns them.
        imguiShutdown();
    }

private:
    EngineRuntime&  m_rt;
    wsi::WindowHandle m_window = nullptr; // owned by the runtime's platform
    EditorSession  m_s;   // the editor without its UI: project, Play, redraw, the world
    EditorInput    m_input;
    bool           m_sceneViewHovered = true;
    bool           m_playCursorLocked = false;
    bool           m_escPrev          = false;
    bool           m_wasPlaying       = false;
    float          m_sceneAspect      = 16.0f / 9.0f;
    wsi::WindowHandle m_sceneHostWindow = nullptr; // window hosting Scene View
    bool           m_smokeDetachScene = false;      // --smoke: tear the Scene View off
    wsi::WindowHandle m_gameHostWindow  = nullptr; // window hosting Game View
    wsi::WindowHandle m_lastCaptureWin  = nullptr; // un-hide cursor on host switch
    // Play mode — sim state/world owned by the runtime (m_rt.simWorld()).
    bool                          m_showProjectSettings = false;
    bool                          m_showProfiler        = false;
    bool                          m_showPlugins         = true;
    bool                          m_focusPlugins        = false;
    bool                          m_showKitErrorModal   = false;
    PluginWindows                 m_pluginWindows;   // per-plugin dockable windows
    PanelVisibility               m_panels;          // View > Panels toggles
    bool                          m_resetLayout      = false;
    ProjectSettingsState          m_projectSettingsState;

    EngineContext buildCtx() { return m_s.buildCtx(); }

    void onPlay() {
        m_s.play();
        if (m_s.takeKitLoadFailed()) m_showKitErrorModal = true;   // a kit that failed to load: say which
    }
    void onPause() { m_s.pause(); }
    void onStop()  { m_s.stop(); }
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
        m_s.setSceneViewSize((int)avail.x, (int)avail.y);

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
            // No dockspace node: no saved layout (a first run), so the default
            // one, not every panel floating where ImGui first puts it.
            if (m_resetLayout || !ImGui::DockBuilderGetNode(dsid)) { buildDefaultLayout(dsid); m_resetLayout = false; }
            ImGui::DockSpace(dsid, ImVec2(0,0),
                ImGuiDockNodeFlags_None);

            ImGui::End();
        }

        // ── Menu bar ─────────────────────────────────────────────
        drawMenuBar({
            [this]{ saveScene(); },
            [this]{ m_s.reloadScene(); },
            [this]{ wsi::requestClose(m_window); },
            [this]{ m_showProjectSettings = true; },
            [this]{ m_s.runCommand(cmd::Undo); },
            [this]{ m_s.runCommand(cmd::Redo); },
            m_s.editor().undoStack.canUndo(),
            m_s.editor().undoStack.canRedo(),
            m_s.editor().undoStack.undoDescription(),
            m_s.editor().undoStack.redoDescription(),
            m_s.projectRoot().empty() ? std::string{}
                : m_s.projectRoot().filename().string(),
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
            &m_s.shortcuts(),
            &m_s.redraw().continuous
        });

        // Editor commands (editor/core/editor_commands.h). These were
        // "LeftSuper + key" checks, i.e. Cmd on a Mac and the Windows key
        // everywhere else — so none of them worked off macOS. Escape (stop)
        // is handled with the cursor-capture logic above.
        imgui_shortcuts::dispatch(m_s.shortcuts(), [this](std::string_view id) {
            // A plain-key tool switch is a letter typed while a field has the keyboard.
            if (cmd::isGizmoCommand(id) && ImGui::GetIO().WantTextInput) return;
            if (id == cmd::PlayPause)     m_s.editor().simState == SimState::Editing ? onPlay() : onPause();
            else if (id == cmd::Settings) m_showProjectSettings = true;
            else                          m_s.runCommand(id);
        });

        auto ctx = buildCtx();

        if (m_panels.sceneView) drawSceneViewPanel(view, proj, ctx);
        if (m_panels.inputBindings)
            drawInputBindingsPanel(m_s.projectRoot(), m_rt.inputManager(),
                                   &m_panels.inputBindings);

        // ── Game view ────────────────────────────────────────────
        const bool hasCam = m_s.renderGameView();
        drawGameViewPanel(gpu::toBgfx(m_rt.renderer().gameColorTex()), hasCam,
                         m_s.editor().simState,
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
        ImGui::Text("Redraw: %c  %s", "|/-\\"[m_s.redraw().frames() % 4], m_s.redraw().why());
#endif
        ImGui::Text("Renderer: Metal");
        ImGui::Text("Camera: (%.2f, %.2f, %.2f)",
                    m_s.camera().position.x, m_s.camera().position.y, m_s.camera().position.z);
        ImGui::Text("Yaw: %.2f  Pitch: %.2f", m_s.camera().yaw, m_s.camera().pitch);
        ImGui::Separator();
        ImGui::TextDisabled("Hold RMB + WASD/QE to fly. Shift = faster.");
        if (m_s.cookService()) {
            auto cs = m_s.cookService()->stats();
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
        drawAssetBrowserPanel(ctx, m_s.loader(), m_s.cookService(), &m_panels.assets);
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
                            m_s.editor().simState,
                            m_projectSettingsState);
    }
};
