#pragma once
// ── LibguiEditor — the editor on libgui (WO-105, DR-0045) ───────────────────
// The front end every editor window moves to: libgui draws it, EditorSession
// (editor/core/session.h) does everything that is not drawing, and the ImGui
// editor (editor_app.h) shares that session until WO-106 removes it.
//
// The main window, the theme and fonts, the dock in the ImGui editor's default
// layout, the menu bar, Play / Pause / Stop, the Scene and Game views showing
// the renderer's targets with the fly camera in the Scene View, and the panels
// (panels/): Hierarchy, Inspector, Assets, Console, Internal Console, Stats,
// Profiler, Plug-ins, Input Bindings, Project Settings, and a tab for each
// script opened from Assets. A tab dragged onto the desktop becomes a tool
// window of its own (IPlatform::createToolWindow), with its own libgui Ui
// sharing the main one's fonts; dragged back, it docks again. libgui's dock
// says which windows should exist and the editor makes the OS match. Where the
// platform cannot make windows, a torn-off tab floats inside the main window.
// The layout, torn-off windows included, is saved on quit and restored at
// start (~/.engine/editor_layout_libgui.toml); Window > Reset Layout puts the
// default back.
//
// The frame (after frameBegin): the session's frame start; the dock told where
// the pointer and the windows are, and the OS windows made to match it; every
// window's UI events, which also drive the fly camera; the world ticked and the
// Game View rendered; then each window's UI built (shortcuts last), its
// requests to the OS applied, and drawn (ui_draw.h).
#include "components/demo_grid.h"
#include "editor/core/game_screen.h"
#include "editor/core/session.h"
#include "editor/editor_icons.h"
#include "editor/libgui/chrome.h"
#include "editor/libgui/editor_ui.h"
#include "editor/libgui/gizmo_view.h"
#include "editor/libgui/input.h"
#include "editor/libgui/panels/asset_browser_view.h"
#include "editor/libgui/panels/hierarchy_view.h"
#include "editor/libgui/panels/inspector_view.h"
#include "editor/libgui/panels/plugin_view.h"
#include "editor/libgui/panels/scene_files_view.h"
#include "editor/libgui/panels/tool_views.h"
#include "editor/libgui/panels/build_view.h"
#include "editor/core/editor_menus.h"
#include "editor/core/editor_modules.h"
#include "editor/libgui/menu_bar_view.h"
#include "runtime/platform/native_menu.h"
#include "editor/panels/asset_browser/spawn.h"
#include "assets/cookers/mesh/mesh_cooker.h"
#include "editor/libgui/theme.h"
#include "editor/libgui/tool_window_chrome.h"
#include "components/mesh_renderer.h"
#include "editor/libgui/editor_views.h"
#include "editor/libgui/ui_draw.h"
#include "runtime/ui/game_ui.h"

#include <libgui.hpp>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstdio>
#include <ctime>
#include <fstream>
#include <map>
#include <memory>
#include <sstream>
#include <set>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

class LibguiEditor {
public:
    LibguiEditor(EngineRuntime& rt, wsi::WindowHandle window)
        : m_rt(rt), m_s(rt, window), m_window(window), m_bar(rt.platform().nativeWindowHandle()) {}
    ~LibguiEditor() {
        if (m_nativeMenus) platwin::removeNativeMenuBar();
        engineUiSetBackend(nullptr);   // its widgets draw into this editor's Uis
        freeUi();
    }
    LibguiEditor(const LibguiEditor&) = delete;
    LibguiEditor& operator=(const LibguiEditor&) = delete;

    void setRegistry(assetlib::AssetRegistry* r) { m_s.setRegistry(r); }
    void setProjectRoot(const std::filesystem::path& root) { m_s.setProjectRoot(root); }
    void setCookService(CookService* cs) { m_s.setCookService(cs); }
    void setProject(const ProjectContext& ctx) {
        m_console.terminal().setProjectRoot(ctx.projectRoot.string());
        m_s.setProject(ctx);
    }
    void saveScene() { m_s.saveScene(); }
    EditorSession& session() { return m_s; }

    // The session, libgui's renderer, the main window's Ui and the dock.
    // False with the reason logged: the editor cannot draw.
    bool init() {
        // The window's events are the editor's: the game's UI gets its own
        // from the Game View (routeGameInput), never straight from the window.
        m_rt.setInputFromHost(true);
        m_s.init();
        m_rt.platform().enableUiInput(true);
        std::string error;
        if (!m_draw.init(m_rt, error) || !m_views.init(error)) {
            LOG_ERROR("Editor", "the renderer: %s", error.c_str());
            return false;
        }
        if (!makeUi()) return false;
        // Kits' editor parts (eng_editor.h, WO-137): before the dock, so a
        // saved layout finds their windows.
        m_parts.load(m_rt.project());
        for (const edmod::Window& w : m_parts.windows()) m_toolTabs[libgui_id_from_name(w.key.c_str())] = w.key;
        makeDock();
        m_inspector.setAssetPaths(&m_assets.paths());
        edlg::pluginui::installBackend();   // kits' and plugins' onEditorUI, on libgui
        // On the Mac the menus go in the menu bar; a chosen item is queued
        // (it arrives inside the event pump) and run at the next frame.
        m_nativeMenus = platwin::installNativeMenuBar([this] { return menus(); },
                                                      [this](const std::string& c) { m_menuQueue.push_back(c); });
        return true;
    }

    // frameLimit > 0 exits after that many frames, as the ImGui editor does.
    // --play: Play starts once the editor is up (after kPlayOnStartFrame
    // frames), so `--frames N --play` is a timed run of the game in the
    // editor, to profile it as it is played.
    void setPlayOnStart(bool on) { m_playOnStart = on; }
    static constexpr long kPlayOnStartFrame = 30;

    void run(long frameLimit = 0) {
        float dt = 0.0f;
        m_rt.platform().setLiveResizeHook([&] {
            // The poll does not return during a live resize: frames are drawn
            // from here, so the layout follows the drag.
            if (m_rt.frameBegin(dt, /*poll=*/false)) { frame(dt); m_rt.frameEnd(); }
        });
        if (frameLimit <= 0) {
            while (step()) {}
        } else {
            for (long n = 0; n < frameLimit && m_rt.frameBegin(dt); ++n) {
                if (n == kPlayOnStartFrame && m_playOnStart) runMenuCommand(cmd::PlayPause);
                timedFrame(dt);
                m_rt.frameEnd();
            }
            std::printf("editor: %ld frames, frame work %.2f ms (averaged)%s", frameLimit, m_workMs,
                        m_s.playing() ? ", playing" : "");
            // What the game's screen showed: its size, and its UI's frames.
            if (const EngineRuntime::GameScreen* gs = m_rt.gameScreen())
                std::printf(", game screen %.0f x %.0f at %.2f into %d x %d px, game UI %llu frames shown", gs->width,
                            gs->height, gs->scale, (int)m_views.gameW(), (int)m_views.gameH(),
                            (unsigned long long)m_rt.gameUiFramesShown());
            std::printf("\n");
        }
        m_rt.platform().setLiveResizeHook({});
    }

    // --smoke on libgui: the shell opens with the project, both views draw,
    // Play / Pause / Stop work, and an idle editor stops drawing. Each check
    // printed; the return value counts the failures.
    // File > Close Project ended the run: main.cpp opens the hub.
    bool closeProjectAsked() const { return m_closeProject; }

    int runSmoke() {
        int failures = 0;
        auto check = [&](bool ok, const char* what) {
            std::printf("  %s  %s\n", ok ? "ok  " : "FAIL", what);
            if (!ok) ++failures;
        };
        float dt = 0.0f;
        bool alive = true;
        auto frames = [&](int n) {
            for (int i = 0; alive && i < n; ++i) {
                if (!m_rt.frameBegin(dt)) { alive = false; break; }
                frame(dt);
                m_rt.frameEnd();
            }
            return alive;
        };
        std::printf("=== editor --smoke (libgui, %s) ===\n", windowBackendName());
        check(frames(30) && !m_poisoned, "the libgui editor runs its first 30 frames");
        check(m_s.editor().simState == SimState::Editing && !m_rt.simulating(), "it opens editing");
        check(m_sceneRect.w > 16 && m_sceneRect.h > 16, "the Scene View is drawn, in the default layout");
        if (const RendererDriver* d = m_rt.rendererDriver())   // contract 9: 16 on forward-bgfx, 10 of them
            check(m_draw.maxWindows() + 2 + GameUi::kMaxPanels == d->provider()->max_ui_count,
                  "tool windows: the renderer's UI limit less the main window's, the game's and its panels'");
        {
            LibguiDock* d = libgui_dock_new();
            check(libgui_dock_restore_from_toml(d, defaultLayoutToml().c_str()) == 0,
                  "libgui takes the default layout, panes of several tabs as the ImGui editor's");
            libgui_dock_free(d);
        }
        if (!m_rt.plugins().all().empty()) {   // a plugin's own window (the Plug-in Manager's Open)
            const std::string name = m_rt.plugins().all().front()->name();
            openPluginWindow(name);
            frames(3);
            const uint64_t tab = libgui_id_from_name(("plugin:" + name).c_str());
            check(m_docked.count(tab) && tabTitle(tab).find(name) != std::string::npos,
                  "a plugin's window opens as a tab of its own, named for it");
            check(layoutToml().find("# plugin ") != std::string::npos && applyLayout(layoutToml()) && m_pluginTabs.count(tab),
                  "and the saved layout keeps it");
        }
        {   // Edit > Rename, Cut and Paste
            flecs::entity pick;
            m_rt.ctx().ecs.each([&](flecs::entity e, const Name&) {
                if (!pick && !e.has<Camera>() && !e.has<Light>() && e.has<Transform>()) pick = e;
            });
            if (pick) {
                LibguiUi* raw = m_wins.front()->ui().raw();
                m_s.editor().selected = pick;
                runMenuCommand(cmd::Rename);
                frames(3);
                check(libgui_focused(raw) != 0 && m_docked.count(tabId("inspector")),
                      "Rename gives the Inspector's Name field the keyboard");
                libgui_set_focus(raw, 0);
                frames(2);
                const std::string name = pick.get<Name>().value;
                runMenuCommand(cmd::Cut);
                frames(2);
                check(!pick.is_alive() && m_s.canPaste(), "Cut takes the selection away, and keeps it to paste");
                runMenuCommand(cmd::Paste);
                frames(2);
                const flecs::entity back = m_s.editor().selected;
                check(back.is_alive() && back.has<Name>() && back.get<Name>().value == name,
                      "Paste puts it back, named as it was");
                runMenuCommand(cmd::Undo);
                runMenuCommand(cmd::Undo);
                frames(2);
            }
        }
        {   // File > New Scene, Open Scene and Open Recent
            using M = edlg::SceneFilesView::Mode;
            namespace fs = std::filesystem;
            const fs::path root = m_rt.project().projectRoot;
            const std::string first = m_s.sceneRel();
            const std::string made = "assets/scenes/smoke_scene.scene";
            auto forget = [&] {   // the smoke's scene, and its cooked copy, are not the project's
                std::error_code ec;
                fs::remove(root / made, ec);
                fs::remove(root / ".cache" / "scenes" / "smoke_scene.cooked", ec);
            };
            forget();
            auto named = [&] { int n = 0; m_rt.ctx().ecs.each([&](flecs::entity, const Name&) { ++n; }); return n; };
            const int firstCount = named();
            runMenuCommand(cmd::NewScene);
            frames(2);
            const bool asked = m_sceneFiles.open() && m_sceneFiles.mode() == M::New;
            const bool ok = m_sceneFiles.submit(m_s, "smoke_scene");
            frames(2);
            check(asked && ok && !m_sceneFiles.open() && m_s.sceneRel() == made && named() == 0,
                  "File > New Scene asks for a name and opens the empty scene");
            runMenuCommand(cmd::OpenScene);
            frames(2);
            const std::vector<std::string> all = m_sceneFiles.list();
            const bool listed = m_sceneFiles.mode() == M::Open && std::find(all.begin(), all.end(), first) != all.end()
                             && std::find(all.begin(), all.end(), made) != all.end();
            check(listed && m_sceneFiles.choose(m_s, first) && m_s.sceneRel() == first && named() == firstCount,
                  "Open Scene lists the project's scenes and opens one as it was");
            runMenuCommand(cmd::OpenRecent);
            frames(2);
            const std::vector<std::string>& recent = m_sceneFiles.list();
            check(m_sceneFiles.mode() == M::Recent && recent.size() >= 2 && recent[0] == first && recent[1] == made,
                  "Open Recent lists them, newest first");
            m_sceneFiles.close();
            forget();
            frames(2);
        }
        frames(10);   // the scene target follows the view once its size has held
        const float viewAspect = m_sceneRect.h > 0 ? m_sceneRect.w / m_sceneRect.h : 0.0f;
        const float targetAspect = m_views.sceneH() > 0 ? (float)m_views.sceneW() / (float)m_views.sceneH() : 0.0f;
        check(std::fabs(viewAspect - targetAspect) < 0.05f, "the scene target has the Scene View's shape");
        check(m_gameShown, "the Game View shows the scene's primary camera");

        // The gizmo: the X arrow of the selection, pressed where it is drawn
        // and dragged right, moves it along X as one undo step.
        {
            flecs::entity box;
            m_rt.ctx().ecs.each([&](flecs::entity e, const Transform&) {
                // The scene's own, not the demo grid's (never picked, as never listed).
                if (!box && !e.target(flecs::ChildOf) && !e.has<Camera>() && !e.has<Light>() && !e.has<DemoGrid>())
                    box = e;
            });
            if (!box) std::printf("  skip  the gizmo: the scene has nothing to move\n");
            else {
                m_s.editor().selected = box;
                m_s.gizmo().operation = GizmoOp::Translate;
                m_s.gizmo().mode = GizmoSpace::World;
                frames(3);
                float gx = 0, gy = 0;
                const bool grabbable = m_gizmo.grabPoint(GizmoOp::Translate, tgz::Handle::X, gx, gy);
                check(grabbable, "the gizmo is drawn on the selection in the Scene View");
                if (grabbable) {
                    const float x0 = box.get<Transform>().position.x;
                    const size_t steps = m_s.editor().undoStack.stepsDone();
                    auto pointer = [&](uiin::EventKind kind, float x, float y, bool down) {
                        uiin::Event e;
                        e.kind = kind;
                        e.x = x; e.y = y;
                        e.button = uiin::PointerButton::Primary;
                        e.pressed = down;
                        m_inject.push_back(e);
                        frames(1);
                    };
                    pointer(uiin::EventKind::PointerMoved, gx, gy, false);
                    pointer(uiin::EventKind::PointerButton, gx, gy, true);
                    for (int i = 1; i <= 8; ++i) pointer(uiin::EventKind::PointerMoved, gx + 15.0f * i, gy, true);
                    pointer(uiin::EventKind::PointerButton, gx + 120.0f, gy, false);
                    frames(2);
                    const bx::Vec3 at = box.get<Transform>().position;
                    check(at.x > x0 + 0.1f && m_s.editor().undoStack.stepsDone() == steps + 1,
                          "dragging its X arrow moves the selection along X, one undo step");
                    m_s.runCommand(cmd::Undo);
                    frames(2);
                    check(std::fabs(box.get<Transform>().position.x - x0) < 1e-4f, "which undoes");
                }
                runMenuCommand(cmd::GizmoRotate);
                check(m_s.gizmo().operation == GizmoOp::Rotate, "the Rotate command picks the rotate tool");
                runMenuCommand(cmd::GizmoTranslate);

                // Laying out (WO-126): a click on the box where it is drawn
                // selects it, Cmd+D copies it as one step, and pressing on
                // it and dragging slides it over what is under the pointer.
                auto click = [&](uiin::EventKind kind, float x, float y, bool down) {
                    uiin::Event e;
                    e.kind = kind;
                    e.x = x; e.y = y;
                    e.button = uiin::PointerButton::Primary;
                    e.pressed = down;
                    m_inject.push_back(e);
                    frames(1);
                };
                float vp[16];
                bx::mtxMul(vp, m_view, m_proj);
                float bw[16];
                getWorldMatrix(box, bw);
                const bx::Vec3 c = bx::mulH({bw[12], bw[13], bw[14]}, vp);
                const float bx0 = m_sceneRect.x + (c.x * 0.5f + 0.5f) * m_sceneRect.w;
                const float by0 = m_sceneRect.y + (0.5f - c.y * 0.5f) * m_sceneRect.h;
                m_s.editor().selected = {};
                frames(2);
                click(uiin::EventKind::PointerMoved, bx0, by0, false);
                click(uiin::EventKind::PointerButton, bx0, by0, true);
                click(uiin::EventKind::PointerButton, bx0, by0, false);
                frames(2);
                check(m_s.editor().selected == box, "a click on an entity in the Scene View selects it");
                const size_t before = m_s.editor().undoStack.stepsDone();
                runMenuCommand(cmd::Duplicate);
                const flecs::entity copy = m_s.editor().selected;
                check(copy.is_alive() && copy != box && m_s.editor().undoStack.stepsDone() == before + 1,
                      "Duplicate copies it beside itself, selected, one undo step");
                m_s.runCommand(cmd::Undo);
                frames(2);
                check(!copy.is_alive(), "which undoes");
                m_s.editor().selected = box;
                frames(2);
                const bx::Vec3 p0 = box.get<Transform>().position;
                click(uiin::EventKind::PointerMoved, bx0 - 3.0f, by0 + 3.0f, false);
                click(uiin::EventKind::PointerButton, bx0 - 3.0f, by0 + 3.0f, true);
                for (int i = 1; i <= 8; ++i) click(uiin::EventKind::PointerMoved, bx0 - 3.0f - 12.0f * i, by0 + 3.0f, true);
                click(uiin::EventKind::PointerButton, bx0 - 99.0f, by0 + 3.0f, false);
                frames(2);
                const bx::Vec3 p1 = box.get<Transform>().position;
                check(bx::length(bx::sub(p1, p0)) > 0.1f && m_s.editor().undoStack.stepsDone() == before + 1,
                      "dragging the selection slides it over the scene, one undo step");
                m_s.runCommand(cmd::Undo);
                frames(2);
                check(bx::length(bx::sub(box.get<Transform>().position, p0)) < 1e-4f, "which undoes");

                // Prefabs (WO-126): the box made one, then placed again.
                m_s.editor().selected = box;
                const uint64_t boxId = EntitySerde::stableIdOf(box);
                runMenuCommand(cmd::CreatePrefab);
                frames(2);
                const flecs::entity inst = findById(m_rt.ctx().ecs, boxId);
                const PrefabInstance* pi = inst.is_alive() ? inst.try_get<PrefabInstance>() : nullptr;
                check(pi && std::filesystem::exists(m_rt.project().projectRoot / pi->path),
                      "Create Prefab writes the selection as a prefab, and it becomes an instance");
                if (pi) {
                    const bx::Vec3 at{2.0f, 0.0f, -2.0f};
                    const flecs::entity copy = m_s.placePrefab(pi->path, &at);
                    frames(2);
                    check(copy && copy != inst && copy.has<PrefabInstance>() && m_s.editor().selected == copy,
                          "and it is placed again, selected");
                }
            }
        }

        // The views behind the contract (WO-099): pictures read back from the
        // renderer, the Scene View's from the world it reads.
        auto picture = [&](uint32_t surface, std::vector<uint8_t>& px) {
            RendererDriver* d = m_rt.rendererDriver();
            auto* cap = d ? static_cast<const EngRendererCapture*>(d->part(ENG_RENDERER_CAPTURE, 1)) : nullptr;
            for (int n = 0; cap && n < 30 && frames(1); ++n) {
                uint64_t size = 0;
                cap->read_pixels(d->self(), surface, nullptr, &size);
                px.resize(size_t(size));
                if (n >= 3 && cap->read_pixels(d->self(), surface, px.data(), &size) == ENG_OK) return true;
            }
            return false;
        };
        auto differ = [](const std::vector<uint8_t>& a, const std::vector<uint8_t>& b) -> uint64_t {
            if (a.size() != b.size()) return ~uint64_t(0);
            uint64_t n = 0;
            for (size_t i = 0; i < a.size(); ++i) n += uint64_t(std::abs(int(a[i]) - int(b[i])));
            return n;
        };
        std::vector<uint8_t> edited, played, back, game;
        check(picture(m_views.sceneSurface(), edited) && !m_rt.contractFrameDropped(),
              "the renderer behind the contract draws the Scene View, no frame dropped");
        check(picture(m_views.gameSurface(), game), "and the Game View");

        runMenuCommand(cmd::PlayPause);
        frames(60);
        check(m_s.editor().simState == SimState::Playing && m_rt.simulating(), "Play starts the simulation");
        const uint64_t ticks = m_rt.simulationTicks();
        frames(30);
        check(m_rt.simulationTicks() > ticks, "and it advances while playing");
        // Play's world, not the edited one: its meshes taken away show in the
        // Scene View, and the edited world keeps them.
        m_rt.simWorld().remove_all<MeshRenderer>();
        const bool gotPlayed = picture(m_views.sceneSurface(), played);
        check(gotPlayed && differ(edited, played) > edited.size() / 64 && !m_rt.contractFrameDropped(),
              "the Scene View shows Play's world while playing (its meshes taken: gone from the picture)");
        // Mouse-look: Play captures the cursor; Esc frees it and Play goes on.
        if (!wsi::isFocused(m_window)) std::printf("  skip  cursor capture: the window does not have focus\n");
        else {
            check(wsi::cursorMode(m_window) == CursorMode::Captured, "Play captures the cursor for mouse-look");
            uiin::Event esc;
            esc.kind = uiin::EventKind::Key;
            esc.key = Key::Escape;
            esc.pressed = true;
            m_inject.push_back(esc);
            esc.pressed = false;
            m_inject.push_back(esc);
            frames(3);
            check(wsi::cursorMode(m_window) == CursorMode::Normal && m_s.playing(), "Esc frees it, and Play goes on");
        }
        runMenuCommand(cmd::PlayPause);
        const uint64_t paused = m_rt.simulationTicks();
        frames(20);
        check(m_s.editor().simState == SimState::Paused && m_rt.simulationTicks() == paused, "Pause holds it");
        m_s.stop();
        frames(10);
        check(m_s.editor().simState == SimState::Editing && !m_rt.simulating() &&
                  wsi::cursorMode(m_window) == CursorMode::Normal, "Stop returns to editing, the cursor free");
        check(picture(m_views.sceneSurface(), back) && differ(edited, back) * 4 < differ(edited, played) &&
                  !m_rt.contractFrameDropped(),
              "and the Scene View the edited world again, as it was");
        runMenuCommand(cmd::PlayFromHere);
        frames(10);
        check(m_s.playing() && m_rt.playStart() && m_rt.playStart()->fromCamera, "Play from Here plays, from the camera");
        m_s.stop();
        frames(5);
        check(!m_rt.simulating() && !m_rt.playStart(), "and Stops");

        // A tab dragged onto the desktop becomes a tool window, and its
        // window's close sends it back. The pointer is the smoke's own: the
        // Hierarchy's tab sits at the top left of the dock, under the menu bar.
        if (!m_toolWindows) std::printf("  skip  tool windows: this platform makes none\n");
        else {
            float ox = 0, oy = 0;
            m_rt.platform().contentOrigin(ox, oy);
            int ww = 0, wh = 0;
            m_rt.platform().windowSize(ww, wh);
            auto pointer = [&](float x, float y, bool down, bool click) {
                uiin::Event e;
                e.kind = uiin::EventKind::PointerMoved;
                e.x = x; e.y = y;
                m_inject.push_back(e);
                if (click) {
                    e.kind = uiin::EventKind::PointerButton;
                    e.button = uiin::PointerButton::Primary;
                    e.pressed = down;
                    m_inject.push_back(e);
                }
                m_fakePointer = true;
                m_fakeX = ox + x; m_fakeY = oy + y; m_fakeDown = down;
                frames(1);
            };
            const float tx = 40.0f, ty = m_menuBottom + 12.0f;
            pointer(tx, ty, false, false);
            pointer(tx, ty, true, true);
            for (int i = 1; i <= 12; ++i) pointer(tx + (ww + 160.0f - tx) * i / 12.0f, ty + 120.0f * i / 12.0f, true, false);
            pointer(ww + 160.0f, ty + 120.0f, false, true);
            m_fakePointer = false;
            frames(6);
            const bool torn = m_wins.size() == 2 && m_wins[1]->visible;
            check(torn, "a tab dragged onto the desktop becomes a tool window");
            check(torn && m_hierarchyHost == m_wins[1].get(), "and the Hierarchy draws in it");
            // Its tab dragged back over the main window's panes docks it there:
            // the window follows the pointer, and the drop closes it.
            if (torn) {
                float tox = 0, toy = 0;
                m_wins[1]->os->contentOrigin(tox, toy);
                m_injectSurface = m_wins[1]->surface;
                auto toolPointer = [&](float gx, float gy, bool down, bool click) {
                    float wx = 0, wy = 0;
                    if (m_wins.size() == 2) m_wins[1]->os->contentOrigin(wx, wy);
                    uiin::Event e;
                    e.kind = uiin::EventKind::PointerMoved;
                    e.x = gx - wx; e.y = gy - wy;
                    m_inject.push_back(e);
                    if (click) {
                        e.kind = uiin::EventKind::PointerButton;
                        e.button = uiin::PointerButton::Primary;
                        e.pressed = down;
                        m_inject.push_back(e);
                    }
                    m_fakePointer = true;
                    m_fakeX = gx; m_fakeY = gy; m_fakeDown = down;
                    frames(1);
                };
                const float sx = tox + 40.0f + m_wins[1]->chrome.leading(), sy = toy + 12.0f;
                const float dx = ox + ww * 0.5f, dy = oy + wh * 0.5f;   // the middle of the main window's panes
                toolPointer(sx, sy, false, false);
                toolPointer(sx, sy, true, true);
                bool inUse = true;
                for (int i = 1; i <= 12; ++i) {
                    toolPointer(sx + (dx - sx) * i / 12.0f, sy + (dy - sy) * i / 12.0f, true, false);
                    if (i == 6) {   // held still: frames with no events, the drag still on
                        frames(3);
                        inUse = inUse && focused() && libgui_dock_is_dragging(m_dock);
                    }
                }
                check(inUse, "a drag held still is the editor in use, not its unfocused ten frames a second");
                toolPointer(dx, dy, false, true);
                m_fakePointer = false;
                m_injectSurface = 0;
                frames(6);
                check(m_wins.size() == 1 && m_hierarchyHost == m_wins[0].get(),
                      "a torn-off panel's tab dragged back onto the main window docks it there");
                if (m_wins.size() == 1) {   // tear it off again for the close below
                    pointer(tx, ty, false, false);
                    pointer(tx, ty, true, true);
                    for (int i = 1; i <= 12; ++i) pointer(tx + (ww + 160.0f - tx) * i / 12.0f, ty + 120.0f * i / 12.0f, true, false);
                    pointer(ww + 160.0f, ty + 120.0f, false, true);
                    m_fakePointer = false;
                    frames(6);
                }
            }
            if (m_wins.size() == 2) libgui_dock_close_surface(m_dock, m_wins[1]->surface);
            frames(6);
            // It comes back as a tab in the main window's first pane.
            const std::string layout = layoutToml();
            char hex[24];
            std::snprintf(hex, sizeof hex, "\"0x%016llx\"", (unsigned long long)tabId("hierarchy"));
            size_t surfaces = 0;
            for (size_t at = 0; (at = layout.find("[[surfaces]]", at)) != std::string::npos; ++at) ++surfaces;
            check(m_wins.size() == 1 && m_retiring.empty() && surfaces == 1 && layout.find(hex) != std::string::npos,
                  "closing the window docks the tab in the main window again");
        }
        // The layout as saved is the layout restored.
        {
            const std::string saved = layoutToml();
            const bool applied = applyLayout(saved);
            frames(3);
            check(applied && layoutToml() == saved && m_docked.count(tabId("hierarchy")) && !m_poisoned,
                  "the saved layout restores as it was");
        }

        // Left alone it stops drawing (WO-061). The user's mouse crossing the
        // window is a reason too, so the quiet stretch gets three tries.
        if (!m_rt.canPresent()) std::printf("  skip  drawing only for a reason: the window is covered\n");
        else {
            int n = 0;
            double cpu = 0;
            std::map<std::string, int> whys;
            // Nothing in the world but the project's own: no demo grid, whose
            // spinners kept the editor drawing every frame (BUG-0272). The
            // spinners are not stopped here: that hid it.
            check(m_rt.ctx().ecs.count<DemoGrid>() == 0, "the world holds only the project's entities (no demo grid)");
            for (int tries = 0; alive && tries < 3; ++tries) {
                stepFor(2.0, alive);
                const std::clock_t c = std::clock();
                whys.clear();
                n = stepFor(3.0, alive, &whys);
                cpu = 100.0 * (double)(std::clock() - c) / CLOCKS_PER_SEC / 3.0;
                if (n <= 6) break;
            }
            std::string tally;
            for (const auto& [why, k] : whys) tally += (tally.empty() ? "" : ", ") + why + " " + std::to_string(k);
            std::printf("        left alone: %d frames in 3 s, %.1f %% of a core (drawn for: %s)\n", n, cpu,
                        tally.empty() ? "nothing" : tally.c_str());
            check(alive && n <= 6, "left alone it draws about once a second");
            auto spin = m_rt.ctx().ecs.entity().set<Spinner>({1.0f, 0.0f});
            n = stepFor(2.0, alive);
            std::printf("        with a Spinner: %d frames in 2 s\n", n);
            check(alive && n >= 15, "a playing animation is drawn");
            spin.destruct();
        }
        // Last: a tab has no close yet, and an open Profiler is a reason to draw.
        runMenuCommand(cmd::HelpShortcuts);
        runMenuCommand(cmd::Profiler);
        frames(3);
        check(m_docked.count(tabId("shortcuts")) && m_docked.count(tabId("profiler")),
              "Keyboard Shortcuts and the Profiler open as tabs");
        check(alive && !m_poisoned, "the editor keeps running");
        // Very last: it ends the run (main.cpp opens the hub, outside a smoke).
        if (!m_parts.menuItems().empty() && !m_parts.windows().empty()) {   // a kit's editor part (WO-137); last: its tab
            // joins the top-left pane, where the tear-off above drags the Hierarchy's
            const edmod::Window w = m_parts.windows().front();
            const uint64_t tab = libgui_id_from_name(w.key.c_str());
            const std::vector<platwin::Menu> ms = menus();
            bool listed = false;
            for (const platwin::Menu& m : ms)
                if (m.title == "Tools")
                    for (const platwin::MenuItem& i : m.items) listed |= i.label == m_parts.menuItems().front().label;
            check(listed, "a kit's editor part: its item is in the Tools menu");
            runMenuCommand(std::string(cmd::ToolItemPrefix) + "0");
            frames(3);
            check(m_docked.count(tab) && tabTitle(tab).find(w.title) != std::string::npos,
                  "its item opens its window, a tab titled by the part");
            check(layoutToml().find("# tool ") != std::string::npos && applyLayout(layoutToml()) && m_toolTabs.count(tab) &&
                      m_docked.count(tab),
                  "and the saved layout keeps it");
        }
        runMenuCommand(cmd::CloseProject);
        check(closeProjectAsked() && m_rt.platform().shouldClose(), "File > Close Project ends the editor's run, for the hub");
        return failures;
    }

    void shutdown() {
        if (m_s.editor().simState != SimState::Editing) m_s.stop();
        saveLayout();
        freeUi();
        m_draw.shutdown();
        m_views.shutdown();
    }

private:
    // ── A libgui::Ui over a handle libgui.hpp did not make ───────────────────
    // libgui.hpp's Ui is built from one font; the editor needs the C API's
    // libgui_ui_new_with_fallbacks (icons, OS symbols) and, for a tool window,
    // libgui_ui_new_sharing_fonts. The wrapper is exactly one LibguiUi*, so a
    // handle is viewed as one (Win::ui, drawTab) and freed here. A stop-gap
    // until libgui.hpp has an adopting constructor (from the sandbox).
    static_assert(sizeof(libgui::Ui) == sizeof(LibguiUi*) && std::is_standard_layout_v<libgui::Ui>,
                  "libgui::Ui is no longer a bare handle: the view below is invalid");

    // The windows: the main one first (surface 0), then the tool windows.
    bool m_playOnStart = false;

    struct Win {
        uint64_t surface = 0;
        std::unique_ptr<IToolWindow> os;   // null for the main window
        LibguiUi* raw = nullptr;
        uint32_t slot = 0;                 // its GPU target (ui_draw.h)
        bool visible = true, textInput = false;
        bool ctrlClick = false;            // a Ctrl+click press turned into a right press (input.h)
        edlg::ToolWindowChrome chrome;     // a tool window's: its tab bar is its title bar
        bool closeAsked = false;           // its close button, this frame
        std::vector<uiin::Event> events, keys;
        libgui::Ui& ui() { return *reinterpret_cast<libgui::Ui*>(&raw); }
    };

    // The tabs. Their ids are kept in saved layouts, so they come from names.
    struct Tab { uint64_t id; const char* title; };
    static const std::vector<Tab>& tabs() {
        static const std::vector<Tab> t = {
            {libgui_id_from_name("scene_view"), ICON_FA_EYE "  Scene View"},
            {libgui_id_from_name("game_view"), ICON_FA_GAMEPAD "  Game View"},
            {libgui_id_from_name("hierarchy"), ICON_FA_SITEMAP "  Hierarchy"},
            {libgui_id_from_name("assets"), ICON_FA_FOLDER_OPEN "  Assets"},
            {libgui_id_from_name("inspector"), ICON_FA_WRENCH "  Inspector"},
            {libgui_id_from_name("console"), ICON_FA_TERMINAL "  Console"},
            {libgui_id_from_name("stats"), ICON_FA_CHART_LINE "  Stats"},
            {libgui_id_from_name("plugins"), ICON_FA_SCREWDRIVER_WRENCH "  Plug-in Manager"},
            // Not in the default layout: the Window menu opens them.
            {libgui_id_from_name("internal_console"), ICON_FA_BUG "  Internal Console"},
            {libgui_id_from_name("profiler"), ICON_FA_CHART_LINE "  Profiler"},
            {libgui_id_from_name("input_bindings"), ICON_FA_GAMEPAD "  Input Bindings"},
            {libgui_id_from_name("project_settings"), ICON_FA_SLIDERS "  Project Settings"},
            {libgui_id_from_name("build_game"), ICON_FA_HAMMER "  Build Game"},
            {libgui_id_from_name("shortcuts"), ICON_FA_KEYBOARD "  Keyboard Shortcuts"},
        };
        return t;
    }
    static uint64_t tabId(const char* name) { return libgui_id_from_name(name); }

    bool makeUi() {
        m_ui = edlg::makeEditorUi(m_symbols, m_rt.platform().keyboardConvention());
        if (!m_ui) return false;
        m_draw.prepareUi(m_ui);   // the mesh form, 16-bit chunks, its own atlas
        auto main = std::make_unique<Win>();
        main->raw = m_ui;
        m_wins.clear();
        m_wins.push_back(std::move(main));
        return true;
    }
    // A tool window's Ui: the main one's fonts, theme and keymap.
    LibguiUi* makeToolUi() {
        LibguiUi* u = libgui_ui_new_sharing_fonts(m_ui);
        if (!u) return nullptr;
        if (libgui_set_theme_toml(u, edlg::kThemeToml) != 0)
            LOG_WARN("Editor", "the libgui theme: %s", libgui_last_error());
        libgui_install_keymap(u, edlg::libguiKeymapFor(m_rt.platform().keyboardConvention()));
        m_draw.prepareUi(u);
        return u;
    }
    void freeUi() {
        while (m_wins.size() > 1) closeWindow(m_wins.size() - 1);
        m_wins.clear();
        m_retiring.clear();
        if (m_dock) { libgui_dock_free(m_dock); m_dock = nullptr; }
        if (m_ui) {
            m_draw.releaseUi(m_ui);
            libgui_ui_free(m_ui);
            m_ui = nullptr;
        }
    }

    // The ImGui editor's default layout (its buildDefaultLayout): Hierarchy on
    // the left; Scene and Game stacked in the middle over Assets and Console
    // stacked, beside the Plug-in Manager; Inspector and Stats stacked on the
    // right. Stacked, not side by side: at 1280 by 720 eight panes in a row
    // clipped the Console, the Stats and the asset toolbar.
    void makeDock() {
        m_viewer.user = this;
        m_viewer.title = [](uint64_t tab, char* buf, uint64_t cap, void* user) {
            const std::string t = static_cast<LibguiEditor*>(user)->tabTitle(tab);
            std::snprintf(buf, (size_t)cap, "%s", t.c_str());
        };
        m_viewer.scroll = [](uint64_t, void*) -> uint8_t { return 0; };   // panels scroll themselves
        m_viewer.ui = [](LibguiUi* ui, uint64_t tab, void* user) { static_cast<LibguiEditor*>(user)->drawTab(ui, tab); };
        if (!restoreLayout()) defaultDock();
    }
    LibguiDock* newDock() {
        LibguiDock* d = libgui_dock_new();
        // Tool windows where the platform can make them; else inside the main window.
        libgui_dock_set_in_app_floating(d, m_toolWindows ? 0 : 1);
        return d;
    }
    void defaultDock() {
        // A pane of several tabs is said in the layout's TOML, which libgui
        // reads as it reads a saved layout; its C API builds a pane from one.
        if (applyLayout(defaultLayoutToml())) return;
        LOG_ERROR("Editor", "the default layout was refused: %s", libgui_last_error());
        if (m_dock) return;   // the one in use stays
        m_dock = newDock();   // a first run: every panel as a tab of one pane
        libgui_dock_set_root(m_dock, 0, libgui_dock_leaf(m_dock, tabId("scene_view")));
        m_docked = {tabId("scene_view")};
        for (const char* t : {"game_view", "hierarchy", "inspector", "assets", "console", "plugins", "stats"})
            if (m_docked.insert(tabId(t)).second) libgui_dock_add_tab(m_dock, 0, tabId(t));
    }
    std::string defaultLayoutToml() const {
        std::string t = "version = 2\n\n[[surfaces]]\nfloating = false\n\n"
                        "[surfaces.size]\nx = 1280.0\ny = 720.0\n\n"
                        "[surfaces.rect]\nx = 0.0\ny = 0.0\nw = 1280.0\nh = 720.0\n\n";
        auto split = [&](const std::string& at, const char* axis, float f) {
            char b[64];
            std::snprintf(b, sizeof b, "%.4f", f);
            t += "[" + at + ".split]\naxis = \"" + axis + "\"\nfraction = " + b + "\n\n";
        };
        auto leaf = [&](const std::string& at, std::initializer_list<const char*> names) {
            std::string tabs, titles;
            for (const char* n : names) {
                char hex[24];
                std::snprintf(hex, sizeof hex, "0x%016llx", (unsigned long long)tabId(n));
                tabs += std::string("\"") + hex + "\", ";
                titles += "\"\", ";
            }
            t += "[" + at + ".leaf]\ntabs = [" + tabs + "]\nactive = 0\ntitles = [" + titles + "]\n\n";
        };
        const std::string r = "surfaces.root", rest = r + ".split.second", mid = rest + ".split.first",
                          bottom = mid + ".split.second";
        split(r, "x", 0.18f);
        leaf(r + ".split.first", {"hierarchy"});
        split(rest, "x", 0.70f);                     // the right column: wide enough for X, Y, Z in a row
        split(mid, "y", 0.68f);
        leaf(mid + ".split.first", {"scene_view", "game_view"});
        split(bottom, "x", 0.60f);
        leaf(bottom + ".split.first", {"assets", "console"});
        leaf(bottom + ".split.second", {"plugins"});
        leaf(rest + ".split.second", {"inspector", "stats"});
        return t;
    }
    std::string tabTitle(uint64_t tab) const {
        for (const Tab& x : tabs())
            if (x.id == tab) return x.title;
        if (const auto it = m_codeTabs.find(tab); it != m_codeTabs.end())
            return std::string(ICON_FA_CODE "  ") + std::filesystem::path(it->second).filename().string();
        if (const auto it = m_pluginTabs.find(tab); it != m_pluginTabs.end())
            return std::string(ICON_FA_SCREWDRIVER_WRENCH "  ") + it->second;
        if (const auto it = m_toolTabs.find(tab); it != m_toolTabs.end()) {
            const edmod::Window* w = m_parts.window(it->second);
            return std::string(ICON_FA_SCREWDRIVER_WRENCH "  ") + (w ? w->title : it->second);
        }
        return "?";
    }

    // ── The saved layout ─────────────────────────────────────────────────────
    // libgui's TOML (the split tree, which tabs are where, the torn-off
    // windows' sizes and places), per user as the ImGui editor's layout is.
    // A script's tab is an id libgui cannot name, so each is written above
    // the layout as a comment, "# code <id> <path>", and reopened from it; a
    // plugin's window likewise, "# plugin <id> <name>".
    static std::filesystem::path layoutPath() {
        return ProjectContext::homeDir() / ".engine" / "editor_layout_libgui.toml";
    }
    std::string layoutToml() const {
        const int64_t n = libgui_dock_layout_to_toml(m_dock, nullptr, 0);
        if (n <= 0) return {};
        std::string text((size_t)n + 1, '\0');
        libgui_dock_layout_to_toml(m_dock, text.data(), (uint64_t)text.size());
        text.resize((size_t)n);
        std::string head;
        for (const auto& [id, path] : m_codeTabs) {
            char hex[24];
            std::snprintf(hex, sizeof hex, "0x%016llx", (unsigned long long)id);
            if (m_docked.count(id)) head += std::string("# code ") + hex + " " + path + "\n";
        }
        for (const auto& [id, name] : m_pluginTabs) {
            char hex[24];
            std::snprintf(hex, sizeof hex, "0x%016llx", (unsigned long long)id);
            if (m_docked.count(id)) head += std::string("# plugin ") + hex + " " + name + "\n";
        }
        for (const auto& [id, key] : m_toolTabs) {
            char hex[24];
            std::snprintf(hex, sizeof hex, "0x%016llx", (unsigned long long)id);
            if (m_docked.count(id)) head += std::string("# tool ") + hex + " " + key + "\n";
        }
        return head + text;
    }
    void saveLayout() {
        if (!m_dock) return;
        const std::string text = layoutToml();
        if (text.empty()) return;
        std::error_code ec;
        std::filesystem::create_directories(layoutPath().parent_path(), ec);
        std::ofstream(layoutPath(), std::ios::binary) << text;
    }
    bool restoreLayout() {
        std::ifstream in(layoutPath(), std::ios::binary);
        if (!in) return false;
        std::stringstream ss;
        ss << in.rdbuf();
        return applyLayout(ss.str());
    }
    // A layout from text: false, and the dock as it was, if libgui refuses it
    // (a newer version's, or not a layout).
    bool applyLayout(const std::string& text) {
        LibguiDock* d = newDock();
        if (libgui_dock_restore_from_toml(d, text.c_str()) != 0) {
            LOG_WARN("Editor", "the saved layout was not used: %s", libgui_last_error());
            libgui_dock_free(d);
            return false;
        }
        if (m_dock) libgui_dock_free(m_dock);
        m_dock = d;
        // Which tabs it holds: the ids it names. A tab this version added that
        // the layout never mentioned is not placed; the Window menu has it.
        m_docked.clear();
        auto has = [&](uint64_t id) {
            char hex[24];
            std::snprintf(hex, sizeof hex, "\"0x%016llx\"", (unsigned long long)id);
            return text.find(hex) != std::string::npos;
        };
        for (const Tab& t : tabs())
            if (has(t.id)) m_docked.insert(t.id);
        std::istringstream lines(text);
        for (std::string line; std::getline(lines, line);) {
            if (line.rfind("# tool 0x", 0) == 0 && line.size() >= 27) {
                const uint64_t id = std::strtoull(line.c_str() + 7, nullptr, 16);
                if (!has(id)) continue;
                m_toolTabs[id] = line.substr(26);   // drawn as not loaded until a part adds it
                m_docked.insert(id);
                continue;
            }
            if (line.rfind("# plugin 0x", 0) == 0 && line.size() >= 29) {
                const uint64_t id = std::strtoull(line.c_str() + 9, nullptr, 16);
                if (!has(id)) continue;
                m_pluginTabs[id] = line.substr(28);   // drawn as not attached until it is
                m_docked.insert(id);
                continue;
            }
            if (line.rfind("# code 0x", 0) != 0 || line.size() < 27) continue;
            const uint64_t id = std::strtoull(line.c_str() + 7, nullptr, 16);
            const std::string path = line.substr(26);
            if (!has(id)) continue;
            m_codeTabs[id] = path;
            m_codeDocs.open(path);   // a file since deleted shows empty
            m_docked.insert(id);
        }
        return true;
    }

    // ── The loop ─────────────────────────────────────────────────────────────
    // frame(), timed: its work, without the wait for the next frame or for
    // the display (frameBegin's pacing, frameEnd's drawable). Averaged so the
    // Stats line holds still.
    void timedFrame(float dt) {
        const double t0 = EditorSession::seconds();
        frame(dt);
        const float ms = float((EditorSession::seconds() - t0) * 1000.0);
        m_workMs = m_workMs > 0 ? m_workMs + (ms - m_workMs) * 0.1f : ms;
    }

    bool step() {
        float dt = 0.0f;
        if (!m_s.waitForReason([this] { return uiActivity(); })) return true;
        if (!m_rt.frameBegin(dt)) return false;
        if (m_rt.canPresent()) {
            m_s.findReasons(uiActivity());   // what frameBegin's events brought
            m_s.redraw().drawn(EditorSession::seconds());
            timedFrame(dt);
            m_rt.frameEnd();
        } else {
            m_s.tickHidden(dt, focused());
        }
        return !m_poisoned;
    }
    // Steps for `secs`; the frames drawn. `whys`, if given, gets each frame's
    // reason counted, so a smoke that draws too much says what kept it drawing.
    int stepFor(double secs, bool& alive, std::map<std::string, int>* whys = nullptr) {
        const uint64_t before = m_s.redraw().frames();
        for (const double end = EditorSession::seconds() + secs; alive && EditorSession::seconds() < end;) {
            const uint64_t was = m_s.redraw().frames();
            alive = step();
            if (whys && m_s.redraw().frames() != was) ++(*whys)[m_s.redraw().why()];
        }
        return (int)(m_s.redraw().frames() - before);
    }
    // The editor is in use while any of its windows has focus: a torn-off
    // panel's included, and through a dock drag, whichever window the pointer
    // is over. Counting only the main window (and a tool window only on a
    // frame its events arrived) dropped a drag from a torn-off panel to the
    // unfocused editor's ten frames a second on every quiet frame.
    bool focused() const {
        if (wsi::isFocused(m_window) || m_toolInput || (m_dock && libgui_dock_is_dragging(m_dock))) return true;
        for (const auto& w : m_wins)
            if (w->os && w->os->focused()) return true;
        return false;
    }

    // What the UI is doing, for the session's reasons to draw. Held keys and
    // buttons send no events, so they count; so does libgui's own animation
    // (a hover fading, a caret) and a dock drag.
    UiActivity uiActivity() {
        UiActivity a;
        const float since = (float)(EditorSession::seconds() - m_lastFrame);
        a.input = !m_held.empty() || m_buttons != 0 || m_looking || m_toolInput ||
                  (m_dock && libgui_dock_is_dragging(m_dock));
        a.textInput = false;
        for (const auto& w : m_wins) {
            a.input = a.input || (w->raw && libgui_needs_frame(w->raw, since)) ||
                      (m_dock && libgui_dock_needs_frame(m_dock, w->surface));
            a.textInput = a.textInput || w->textInput;
        }
        a.profilerOpen = m_profilerShown;   // it plots every frame while shown
        a.input = a.input || !m_menuQueue.empty();   // an item chosen in the Mac's menu bar
        // A build running beside the editor: a frame when it printed or ended.
        a.input = m_build.tick() || a.input;
        return a;
    }

    void frame(float dt) {
        m_s.beginFrame(focused());
        for (const std::string& c : std::exchange(m_menuQueue, {})) runMenuCommand(c);
        IPlatform& platform = m_rt.platform();

        // The dock: where the pointer and each window are, in desktop points.
        float gx = 0, gy = 0;
        bool down = false;
        if (m_fakePointer) libgui_dock_set_pointer(m_dock, m_fakeX, m_fakeY, m_fakeDown ? 1 : 0);
        else if (platform.globalPointer(gx, gy, down)) libgui_dock_set_pointer(m_dock, gx, gy, down ? 1 : 0);
        for (const auto& w : m_wins) {
            float ox = 0, oy = 0;
            if (w->os) w->os->contentOrigin(ox, oy); else platform.contentOrigin(ox, oy);
            libgui_dock_set_surface_frame(m_dock, w->surface, ox, oy, 1.0f);
        }
        libgui_dock_update(m_dock);
        syncWindows();

        // Every window's events; the camera's from the one showing the Scene View.
        m_toolInput = false;
        for (const auto& w : m_wins) {
            if (w->os) {
                w->os->takeUiEvents(w->events);
                if (w->surface == m_injectSurface) {
                    w->events.insert(w->events.end(), m_inject.begin(), m_inject.end());
                    m_inject.clear();
                }
                m_toolInput = m_toolInput || !w->events.empty();
            } else {
                platform.takeUiEvents(w->events);
                if (m_injectSurface == 0) {
                    w->events.insert(w->events.end(), m_inject.begin(), m_inject.end());
                    m_inject.clear();
                }
                // A captured cursor is the game's: the panels do not see it.
                if (m_cursorLocked)
                    w->events.erase(std::remove_if(w->events.begin(), w->events.end(),
                                                   [](const uiin::Event& e) {
                                                       return e.kind == uiin::EventKind::PointerMoved ||
                                                              e.kind == uiin::EventKind::PointerButton ||
                                                              e.kind == uiin::EventKind::Wheel;
                                                   }),
                                    w->events.end());
            }
            edlg::ctrlClickIsRightClick(w->events, platform.keyboardConvention(), w->ctrlClick);
            readCameraInput(*w);
        }
        showGameOnPlay();
        // The Game View is the game's screen: its size and shape, then what
        // the player does inside it, before the world ticks and the game
        // builds its UI.
        fitGameView();
        routeGameInput();

        // The editor camera, then the world, then the Game View.
        {
            FlyInput fly;
            if (m_looking) { fly.lookDx = m_lookDx; fly.lookDy = m_lookDy; }
            if ((m_looking || m_sceneHovered) && !m_s.playing()) {
                auto held = [&](Key k) { return m_held.count(k) != 0; };
                fly.forward = held(Key::W); fly.back = held(Key::S);
                fly.left = held(Key::A);    fly.right = held(Key::D);
                fly.up = held(Key::E);      fly.down = held(Key::Q);
                fly.fast = held(Key::LeftShift) || held(Key::RightShift);
            }
            EditorCamera& cam = m_s.camera();
            applyFly(cam, fly, dt);
            if (m_wheel != 0.0f && m_sceneHovered)
                cam.position = bx::add(cam.position, bx::mul(cam.forward(), m_wheel * 0.5f));
            m_lookDx = m_lookDy = m_wheel = 0.0f;
        }
        captureCursor();
        // The game's input: while playing, the game has the keyboard and the
        // pointer when the pointer is over the Game View or captured.
        const bool gameHasInput = m_s.playing() && (m_gameHovered || m_cursorLocked);
        InputSystem::get().setActiveWindow(m_window);
        InputSystem::get().setUICapture(!gameHasInput, !gameHasInput);

        // The Scene View's camera, kept for the gizmo; the views go to the
        // renderer with the frame.
        m_s.camera().getViewMatrix(m_view);
        m_views.sceneProjection(m_rt.fov(), m_proj);
        m_s.tickWorld(dt, m_view, m_proj, m_gizmo.dragging());
        m_gameShown = m_views.submit(m_view, m_rt.fov());

        // Each window's UI.
        m_sceneSeen = m_gameSeen = false;
        m_internalSeen = m_profilerSeen = false;
        m_hierarchyHost = nullptr;
        m_frameMs = dt * 1000.0f;
        m_open = {};
        for (size_t i = 0; i < m_wins.size(); ++i) {
            Win& w = *m_wins[i];
            if (w.visible && !drawWindow(w, dt)) return;
        }
        m_lastFrame = EditorSession::seconds();
        if (!m_sceneSeen) { m_sceneHovered = false; m_sceneHost = nullptr; }
        if (!m_gameSeen) { m_gameHovered = false; m_gameHost = nullptr; }
        if (!m_internalSeen) m_internal.setOpen(false);   // engine detail is recorded only while shown
        m_profilerShown = m_profilerSeen;
        openRequested();
        // The scene target follows the Scene View, in its own points (the
        // session supersamples, as for the ImGui editor).
        if (m_sceneSeen && m_sceneRect.w > 16 && m_sceneRect.h > 16)
            m_views.setSceneViewSize((int)m_sceneRect.w, (int)m_sceneRect.h);
        if (m_resetLayout) {
            m_resetLayout = false;
            defaultDock();   // the tool windows go at the next sync: their surfaces are gone
        }
        // OS windows retired a few frames ago: the GPU is done with them.
        for (auto it = m_retiring.begin(); it != m_retiring.end();)
            it = (--it->second <= 0) ? m_retiring.erase(it) : std::next(it);
    }

    // Play's cursor capture for a game's mouse-look, as the ImGui editor: Play
    // captures it when the Game View is in the main window (a tool window's
    // cursor cannot be captured through IToolWindow yet); the first Esc frees
    // it and the next stops Play; losing focus frees it, so a hidden cursor
    // never strands the editor. Here a click on the Game View captures it
    // again, which the ImGui editor does not do.
    // A game that says what it wants of the cursor (engSetCursorCaptured,
    // a wish here: the editor owns the cursor) gets it while the Game View is
    // in the main window: captured in play, free over its menus. Esc is then
    // the game's (its pause menu), and Stop is the Play menu's or its key.
    void captureCursor() {
        const bool playing = m_s.playing();
        const bool inMain = m_gameHost && m_gameHost == m_wins.front().get();
        bool asked = false;
        const bool wish = m_rt.gameCursorWish(asked);
        m_gameOwnsCursor = playing && asked;
        // Play captures it once the Game View is in the main window: a frame
        // after Play, when Play brought it forward from behind the Scene View.
        // A game that says what it wants gets that instead.
        if (playing && !m_wasPlaying) m_capturePending = true;
        if (!playing) m_capturePending = false;
        if (m_capturePending && inMain) { m_cursorLocked = !m_gameOwnsCursor || wish; m_capturePending = false; }
        if (m_gameOwnsCursor) {
            if (wish != m_gameWish || !m_gameWishSeen) m_cursorLocked = wish && inMain;
            if (m_gameClicked && inMain && wish) m_cursorLocked = true;
            m_gameWish = wish;
            m_gameWishSeen = true;
        } else {
            m_gameWishSeen = false;
            if (playing && m_gameClicked && inMain) m_cursorLocked = true;
        }
        m_gameClicked = false;
        if (m_cursorLocked && (!playing || !inMain || !wsi::isFocused(m_window))) m_cursorLocked = false;
        const CursorMode want = m_cursorLocked ? CursorMode::Captured : CursorMode::Normal;
        if (wsi::cursorMode(m_window) != want) wsi::setCursorMode(m_window, want);
        m_wasPlaying = playing;
    }

    // One window's frame: false if libgui reported misuse (the editor stops).
    bool drawWindow(Win& w, float dt) {
        IPlatform& platform = m_rt.platform();
        int ww = 0, wh = 0, fbw = 0, fbh = 0;
        if (w.os) { w.os->windowSize(ww, wh); w.os->framebufferSize(fbw, fbh); }
        else { platform.windowSize(ww, wh); platform.framebufferSize(fbw, fbh); }
        if (ww <= 0 || wh <= 0 || fbw <= 0 || fbh <= 0) return true;

        libgui::Ui& u = w.ui();
        w.keys.clear();
        if (w.os) w.chrome.takeEvents(w.events, (float)ww, libgui_dock_is_dragging(m_dock) != 0, EditorSession::seconds());
        edlg::feed(u, w.events, &w.keys);
        m_drawing = &w;
        m_drawScale = (float)fbw / (float)ww;
        u.begin_frame((float)ww, (float)wh, (float)fbw / (float)ww, dt);
        {
            using libgui::grow; using libgui::Frame; using libgui::Layout;
            auto _r = u.container(libgui::id("root"), Layout::column().width(grow()).height(grow()), Frame::none());
            if (!w.os) menuBar(u);
            {
                auto _a = u.container(libgui::id("dock_area"), Layout::column().width(grow()).height(grow()),
                                      Frame::none());
                libgui_dock_show(m_dock, u.raw(), w.surface, &m_viewer);
            }
            if (!w.os) m_sceneFiles.draw(u, m_s, (float)ww, (float)wh);
            // Where the OS's close went with its title bar (Windows), this one
            // sends the window's tabs back to the main window, as it did.
            if (w.os && w.chrome.closeButton(u)) w.closeAsked = true;   // closed in syncWindows
            shortcuts(u, w.keys);   // last: libgui_consume_shortcut asks the widgets first
        }
        u.end_frame();
        m_drawing = nullptr;
        if (u.poisoned()) {
            LOG_ERROR("Editor", "libgui: %s", libgui_last_error());
            m_poisoned = true;
            return false;
        }
        w.textInput = u.platform().has_text_input != 0;
        if (w.os) {
            edlg::applyOutput(u, *w.os, platform);
            m_draw.drawWindow(w.slot, w.raw, w.os->nativeWindowHandle(), w.os->nativeDisplayHandle(), (uint32_t)fbw,
                              (uint32_t)fbh);
        } else {
            edlg::applyOutput(u, platform);
            m_draw.drawMain(w.raw);
        }
        return true;
    }

    // ── Tool windows: make the OS match the dock's surfaces ──────────────────
    void syncWindows() {
        if (!m_toolWindows) return;
        const uint64_t n = libgui_dock_surface_count(m_dock);
        std::vector<LibguiSurface> surfaces(n);
        for (uint64_t i = 0; i < n; ++i) libgui_dock_surface_at(m_dock, i, &surfaces[i]);
        auto surfaceOf = [&](uint64_t id) -> const LibguiSurface* {
            for (const auto& s : surfaces) if (s.id == id) return &s;
            return nullptr;
        };
        // A window whose surface is gone goes (its tabs went back to the main one).
        for (size_t i = 1; i < m_wins.size();)
            if (!surfaceOf(m_wins[i]->surface)) closeWindow(i); else ++i;
        // A surface torn onto the desktop gets a window. libgui makes a dragged
        // tab a hidden surface at once and shows it only if it is dropped
        // outside every window, so windows are made for visible ones only.
        for (const LibguiSurface& s : surfaces) {
            if (!s.floating || !s.visible) continue;
            bool have = false;
            for (const auto& w : m_wins) have = have || w->surface == s.id;
            if (have) continue;
            PlatformConfig cfg;
            cfg.title = "Editor";
            cfg.width = std::max(200, (int)s.window_size.x);
            cfg.height = std::max(150, (int)s.window_size.y);
            auto os = m_rt.platform().createToolWindow(cfg);
            if (!os) {
                // This platform makes no windows: panels float inside the main one.
                m_toolWindows = false;
                libgui_dock_set_in_app_floating(m_dock, 1);
                return;
            }
            const uint32_t slot = m_draw.addWindow();
            LibguiUi* u = slot ? makeToolUi() : nullptr;
            if (!u) {
                // Its tabs go back into the main window: left floating with no
                // window, it was shown nowhere and asked for one every frame.
                if (slot) m_draw.removeWindow(slot);
                libgui_dock_close_surface(m_dock, s.id);
                const RendererDriver* d = m_rt.rendererDriver();
                LOG_WARN("Editor", "no room for another tool window: '%s' draws %u UIs a frame, %u of them tool windows; "
                         "the panel is back in the main window",
                         d ? d->provider()->name : "the renderer", d ? d->provider()->max_ui_count : 0u,
                         m_draw.maxWindows());
                continue;
            }
            auto w = std::make_unique<Win>();
            w->surface = s.id;
            w->chrome.adopt(os->nativeWindowHandle());
            w->os = std::move(os);
            w->raw = u;
            w->slot = slot;
            w->visible = false;
            m_wins.push_back(std::move(w));
        }
        for (const auto& w : m_wins) {
            if (!w->os) continue;
            const LibguiSurface* s = surfaceOf(w->surface);
            if (!s) continue;
            if (s->has_window_pos) w->os->setContentOrigin(s->window_pos.x, s->window_pos.y);
            // The tab bar is the title: its tabs clear the window's buttons.
            libgui_dock_set_bar_insets(m_dock, w->surface, w->chrome.leading(), w->chrome.trailing());
            if ((s->visible != 0) != w->visible) {
                w->visible = s->visible != 0;
                w->os->setVisible(w->visible);
            }
            // The OS close button: the window's tabs go back to the main window.
            if (w->os->closeRequested() || std::exchange(w->closeAsked, false))
                libgui_dock_close_surface(m_dock, w->surface);
        }
    }
    // The Ui and the GPU target now; the OS window a few frames later.
    void closeWindow(size_t i) {
        Win& w = *m_wins[i];
        m_draw.removeWindow(w.slot);
        if (w.raw) {
            m_draw.releaseUi(w.raw);
            libgui_ui_free(w.raw);
            w.raw = nullptr;
        }
        if (w.os) {
            w.os->setVisible(false);
            m_retiring.push_back({std::move(w.os), 3});
        }
        if (m_sceneHost == &w) m_sceneHost = nullptr;
        if (m_gameHost == &w) m_gameHost = nullptr;
        if (m_hierarchyHost == &w) m_hierarchyHost = nullptr;
        m_wins.erase(m_wins.begin() + (long)i);
    }

    // Camera input from this frame's events: the right button over the Scene
    // View starts a look; held keys drive WASD/QE. Also what is held, for the
    // reasons to draw.
    // The game's screen from the project's window and the panel the Game
    // View had last frame: the target's size, and the screen the game's UI
    // is built for (game_screen.h). The monitor a fullscreen game fills is
    // the primary one, read once a Play and while editing at most once a
    // second (asking the OS each frame costs).
    void fitGameView() {
        const double now = EditorSession::seconds();
        if (m_monitorW <= 0.0f || (m_s.playing() && !m_wasPlaying) || (!m_s.playing() && now - m_monitorRead > 1.0)) {
            m_monitorRead = now;
            for (const MonitorDesc& m : m_rt.platform().monitors())
                if (m.primary || m_monitorW <= 0.0f) { m_monitorW = (float)m.width; m_monitorH = (float)m.height; }
        }
        const GameScreenFit f = fitGameScreen(m_rt.project().window, m_monitorW, m_monitorH,
                                              m_gameStage.w, m_gameStage.h, m_gameStageScale);
        if (!f.valid()) return;
        m_gameFit = f;
        m_views.setGameSize(f.targetW, f.targetH);
        m_rt.setGameScreen({f.screenW, f.screenH, f.uiScale});
    }

    // While playing, what the player does in the Game View goes to the
    // game's UI, in its screen's units: the pointer inside the picture (not
    // while the game has captured it), the keys while the game has them.
    // Leaving the picture is the pointer leaving the game's window.
    void routeGameInput() {
        if (!m_s.playing() || !m_gameHost || !m_gameFit.valid()) { m_gamePointerIn = false; return; }
        const Win& w = *m_gameHost;
        const bool keys = m_gameHovered || m_cursorLocked;
        const float bx = m_gameRect.x, by = m_gameRect.y;
        m_gameEvents.clear();
        for (const uiin::Event& e : w.events) {
            switch (e.kind) {
            case uiin::EventKind::PointerMoved:
            case uiin::EventKind::PointerButton: {
                if (m_cursorLocked) break;
                float gx = 0, gy = 0;
                const bool in = toGameScreen(m_gameFit, bx, by, e.x, e.y, gx, gy);
                // A release outside still reaches it, so a drag begun in the
                // game does not stay held.
                if (in || (e.kind == uiin::EventKind::PointerButton && !e.pressed && m_gamePointerIn)) {
                    uiin::Event g = e;
                    g.x = gx; g.y = gy;
                    m_gameEvents.push_back(std::move(g));
                } else if (m_gamePointerIn && e.kind == uiin::EventKind::PointerMoved) {
                    uiin::Event g;
                    g.kind = uiin::EventKind::PointerLeft;
                    m_gameEvents.push_back(g);
                }
                if (e.kind == uiin::EventKind::PointerMoved) m_gamePointerIn = in;
                break;
            }
            case uiin::EventKind::PointerLeft:
                if (m_gamePointerIn) m_gameEvents.push_back(e);
                m_gamePointerIn = false;
                break;
            case uiin::EventKind::Wheel:
                if (!m_cursorLocked && m_gamePointerIn) m_gameEvents.push_back(e);
                break;
            case uiin::EventKind::Key:
            case uiin::EventKind::Text:
            case uiin::EventKind::ImePreedit:
                if (keys) m_gameEvents.push_back(e);
                break;
            case uiin::EventKind::FocusLost:
                m_gameEvents.push_back(e);
                break;
            }
        }
        if (!m_gameEvents.empty()) m_rt.routeGameUiEvents(m_gameEvents);
    }

    void readCameraInput(const Win& w) {
        const LibguiRect& r = m_sceneRect;
        const bool host = m_sceneHost == &w;
        for (const uiin::Event& e : w.events) {
            const bool inScene = host && e.x >= r.x && e.y >= r.y && e.x < r.x + r.w && e.y < r.y + r.h;
            switch (e.kind) {
            case uiin::EventKind::PointerButton:
                if (e.pressed) m_buttons |= 1u << (int)e.button; else m_buttons &= ~(1u << (int)e.button);
                if (e.button == uiin::PointerButton::Secondary) {
                    if (e.pressed && inScene) { m_looking = true; m_lastX = e.x; m_lastY = e.y; }
                    if (!e.pressed) m_looking = false;
                }
                break;
            case uiin::EventKind::PointerMoved:
                if (m_looking && host) {
                    m_lookDx += e.x - m_lastX; m_lookDy += e.y - m_lastY;
                    m_lastX = e.x; m_lastY = e.y;
                }
                break;
            case uiin::EventKind::Wheel:
                if (inScene) m_wheel += e.y;
                break;
            case uiin::EventKind::Key:
                if (e.pressed) m_held.insert(e.key); else m_held.erase(e.key);
                break;
            case uiin::EventKind::FocusLost:
                m_held.clear(); m_buttons = 0; m_looking = false;
                break;
            default: break;
            }
        }
    }

    // ── The menu bar ─────────────────────────────────────────────────────────
    void menuBar(libgui::Ui& u) {
        using libgui::fit; using libgui::grow; using libgui::Frame; using libgui::Layout;
        // Where the title bar was (chrome.h): the band's height, past the
        // window buttons, with the empty stretches moving the window.
        const float band = m_bar.height();
        auto bar = Layout::row().width(grow()).height(band > 0 ? libgui::fixed(band) : fit())
                       .padding(8.0f + m_bar.inset(), 0.0f, band > 0 ? 0.0f : 4.0f, band > 0 ? 0.0f : 4.0f)
                       .gap(4.0f).align(0, 1);
        auto _b = u.container(libgui::id("menu_bar"), bar, Frame::none());
        EditorState& ed = m_s.editor();
        // The menus, where the Mac's menu bar does not hold them.
        if (!m_nativeMenus)
            if (const std::string c = edlg::drawMenus(u, menus()); !c.empty()) runMenuCommand(c);

        // Play / Pause / Stop, and what the world is doing.
        {
            const std::string name = (m_nativeMenus ? "" : "  |  ") + m_rt.project().name;
            u.label_muted(name.c_str());
        }
        m_bar.dragStrip(u, "menu_drag");
        const SimState st = ed.simState;
        {
            auto _e = u.enabled(st != SimState::Playing);
            const LibguiResponse r =
                u.button_primary(st == SimState::Paused ? ICON_FA_PLAY "  Resume" : ICON_FA_PLAY "  Play");
            m_menuBottom = r.rect.y + r.rect.h + 4.0f;   // the bar's bottom padding
            if (r.clicked) st == SimState::Paused ? m_s.pause() : play();
        }
        {
            auto _e = u.enabled(st == SimState::Playing);
            if (u.button(ICON_FA_PAUSE "  Pause").clicked) m_s.pause();
        }
        {
            auto _e = u.enabled(st != SimState::Editing);
            if (u.button(ICON_FA_STOP "  Stop").clicked) m_s.stop();
        }
        u.label_muted(st == SimState::Playing ? "Playing" : st == SimState::Paused ? "Paused"
                      : ed.sceneDirty ? "Editing, not saved" : "Editing");
        m_bar.dragStrip(u, "menu_drag2");
        m_bar.windowButtons(u, [this] { m_rt.platform().requestClose(); });
    }

    // The menus' state, read as a menu opens (editor/core/editor_menus.h).
    edmenu::MenuState menuState() {
        edmenu::MenuState st;
#if defined(__APPLE__)
        st.apple = true;
#endif
        EditorState& ed = m_s.editor();
        st.canUndo = ed.undoStack.canUndo();
        st.canRedo = ed.undoStack.canRedo();
        st.undoWhat = ed.undoStack.undoDescription();
        st.redoWhat = ed.undoStack.redoDescription();
        st.editing = ed.simState == SimState::Editing;
        st.paused = ed.simState == SimState::Paused;
        st.hasSelection = ed.selected.is_alive();
        if (st.hasSelection) {
            st.selectionIsRoot = hier::isRoot(ed.selected);
            st.selectionInPrefab = ed.selected.has<PrefabPart>();
            st.prefabInstance = (bool)pfe::instanceRoot(m_rt.ctx().ecs, ed.selected);
        }
        {
            EngineContext ctx = m_s.buildCtx();
            st.primitivesReady = m_hierarchy.canAdd(ctx, hier::AddKind::Cube);
        }
        st.building = m_build.running();
        st.canPaste = m_s.canPaste();
        st.tool = m_s.gizmo().operation == GizmoOp::Rotate ? edmenu::MenuState::Tool::Rotate
                : m_s.gizmo().operation == GizmoOp::Scale  ? edmenu::MenuState::Tool::Scale
                                                           : edmenu::MenuState::Tool::Move;
        st.localSpace = m_s.gizmo().mode == GizmoSpace::Local;
        st.snap = m_s.gizmo().snap;
        for (const Tab& t : tabs()) {
            // The title without its icon: the Mac's menu font has no icon glyphs.
            std::string title = t.title;
            if (const size_t at = title.find("  "); at != std::string::npos) title = title.substr(at + 2);
            st.panels.push_back({std::to_string(t.id), title, m_docked.count(t.id) != 0});
        }
        for (const edmod::Window& w : m_parts.windows()) {
            const uint64_t id = libgui_id_from_name(w.key.c_str());
            st.panels.push_back({std::to_string(id), w.title, m_docked.count(id) != 0});
        }
        for (const edmod::MenuItem& m : m_parts.menuItems()) st.toolItems.push_back(m.label);
        return st;
    }
    std::vector<platwin::Menu> menus() { return edmenu::editorMenus(menuState(), m_s.shortcuts()); }

    // A command from the menu, a button or a shortcut.
    void runMenuCommand(std::string_view id) {
        if (id == cmd::Quit) { m_rt.platform().requestClose(); return; }
        if (id.substr(0, cmd::WindowTabPrefix.size()) == cmd::WindowTabPrefix) {
            addTab(std::strtoull(std::string(id.substr(cmd::WindowTabPrefix.size())).c_str(), nullptr, 10));
            return;
        }
        if (id.substr(0, cmd::ToolItemPrefix.size()) == cmd::ToolItemPrefix) {
            m_parts.run(std::strtoull(std::string(id.substr(cmd::ToolItemPrefix.size())).c_str(), nullptr, 10));
            return;
        }
        if (id == cmd::ResetLayout) { m_resetLayout = true; return; }
        if (id == cmd::BuildGame) { addTab(tabId("build_game")); return; }
        if (id == cmd::Profiler) { showTab("profiler"); return; }
        if (id == cmd::HelpShortcuts) { showTab("shortcuts"); return; }
        if (id == cmd::Rename) {   // the Inspector's Name field, with the keyboard
            if (m_s.editor().simState != SimState::Editing || !m_s.editor().selected.is_alive()) return;
            showTab("inspector");
            m_inspector.focusName();
            return;
        }
        if (id == cmd::Cut) {   // Copy, then Delete: it undoes as a Delete
            if (m_s.editor().simState != SimState::Editing || !m_s.copySelection()) return;
            EngineContext ctx = m_s.buildCtx();
            m_hierarchy.deleteSelected(ctx);
            return;
        }
        if (id == cmd::Deselect) { m_s.editor().selected = flecs::entity{}; return; }
        if (id == cmd::NewScene || id == cmd::OpenScene || id == cmd::OpenRecent || id == cmd::SaveAs) {
            using M = edlg::SceneFilesView::Mode;
            if (id != cmd::SaveAs && m_s.editor().simState != SimState::Editing) return;
            m_sceneFiles.show(id == cmd::NewScene ? M::New : id == cmd::OpenScene ? M::Open
                              : id == cmd::OpenRecent ? M::Recent : M::SaveAs, m_s);
            return;
        }
        if (id == cmd::CloseProject) { m_closeProject = true; m_rt.platform().requestClose(); return; }
        if (id == cmd::GizmoSnap) { m_s.gizmo().snap = !m_s.gizmo().snap; return; }
        if (!edmenu::builtCommand(id)) {
            std::string label(id);
            for (const auto& c : m_s.shortcuts().commands())
                if (c.id == id) label = c.label;
            LOG_INFO("Editor", "%s is not built yet (WIP)", label.c_str());
            return;
        }
        // Authoring: never while playing (the play boundary).
        if (id == cmd::ReloadScene || id == cmd::AddRigidBody || id == cmd::Unparent ||
            id.substr(0, 14) == "entity.create.") {
            if (m_s.editor().playing()) return;
            EngineContext ctx = m_s.buildCtx();
            if (id == cmd::ReloadScene) m_s.reloadScene();
            else if (id == cmd::AddRigidBody) m_hierarchy.addRigidBodyToSelected(ctx);
            else if (id == cmd::Unparent) { if (ctx.editor.selected.is_alive()) m_hierarchy.unparent(ctx.editor.selected); }
            else {
                using hier::AddKind;
                const AddKind k = id == cmd::CreateCamera ? AddKind::Camera
                                : id == cmd::CreateCube ? AddKind::Cube
                                : id == cmd::CreateSphere ? AddKind::Sphere
                                : id == cmd::CreatePlane ? AddKind::Plane
                                : id == cmd::CreateDirLight ? AddKind::DirectionalLight
                                : id == cmd::CreatePointLight ? AddKind::PointLight
                                : AddKind::Empty;
                m_hierarchy.add(ctx, k);
            }
            return;
        }
        if (id == cmd::PlayPause && m_s.editor().simState == SimState::Editing) { play(); return; }
        if (id == cmd::Delete) {
            if (m_s.editor().playing()) return;   // the play boundary: no authoring while playing
            EngineContext ctx = m_s.buildCtx();
            m_hierarchy.deleteSelected(ctx);
            return;
        }
        if (id == cmd::Settings) { addTab(tabId("project_settings")); return; }
        if (m_s.runCommand(id)) {
            if ((id == cmd::PlayFromHere || id == cmd::PlayFromSelection) && m_s.takeKitLoadFailed())
                LOG_ERROR("Editor", "a kit did not load: Play runs without it (see the log above)");
            return;
        }
        LOG_INFO("Editor", "%.*s is not handled by the libgui editor", (int)id.size(), id.data());
    }
    // Play shows the Game View: a game drawn on a tab behind another is a
    // game whose title screen and menus nobody sees. Stop gives the Scene View
    // back. Watched here rather than in play() so every way in (the button,
    // the keys, Play from Here, --play) and out (Stop, the game quitting) is.
    void showGameOnPlay() {
        const bool playing = m_s.editor().simState != SimState::Editing;
        if (playing == m_playShown) return;
        m_playShown = playing;
        if (playing) {
            addTab(tabId("game_view"));
            libgui_dock_focus_tab(m_dock, tabId("game_view"));
        } else if (m_docked.count(tabId("scene_view"))) {
            libgui_dock_focus_tab(m_dock, tabId("scene_view"));
        }
    }
    void play() {
        m_s.play();
        if (m_s.takeKitLoadFailed())
            LOG_ERROR("Editor", "a kit did not load: Play runs without it (see the log above)");
    }

    // Shortcuts, after the widgets: a key a text field took is not a command.
    void shortcuts(libgui::Ui& u, const std::vector<uiin::Event>& keys) {
        for (const uiin::Event& k : keys) {
            if (!k.pressed) continue;
            if (k.key == Key::Escape && m_s.editor().simState != SimState::Editing) {
                // A game managing its cursor takes Esc itself (it went to it
                // with the Game View's keys). Otherwise the first Esc frees a
                // captured cursor and the next stops Play.
                if (m_gameOwnsCursor) continue;
                if (m_cursorLocked) m_cursorLocked = false; else m_s.stop();
                continue;
            }
            const std::string_view id = m_s.shortcuts().match(k.key, k.mods, k.repeat);
            if (id.empty()) continue;
            const uint32_t lk = edlg::toLibguiKey(k.key);
            if (lk && !libgui_consume_shortcut(u.raw(), lk, edlg::toLibguiMods(k.mods))) continue;
            runMenuCommand(id);
        }
    }

    // ── The tabs ─────────────────────────────────────────────────────────────
    // `raw` is the drawing window's own Ui (libgui_dock_show's borrow).
    void drawTab(LibguiUi* raw, uint64_t tab) {
        libgui::Ui& u = *reinterpret_cast<libgui::Ui*>(&raw);
        if (tab == tabId("scene_view")) {
            EngineContext ctx = m_s.buildCtx();
            m_gizmo.toolbar(u, m_s.gizmo(), m_s.playing(), m_s.shortcuts(), [this](std::string_view id) { runMenuCommand(id); });
            if (m_gizmo.takeSnapToggle()) m_s.gizmo().snap = !m_s.gizmo().snap;
            const LibguiResponse r = m_gizmo.view(u, m_views.sceneImage(), ctx, m_view, m_proj);
            dropOnScene(ctx);
            m_sceneHost = m_drawing;   // the camera's input comes from this window
            m_sceneRect = r.rect;
            m_sceneHovered = r.hovered;
            m_sceneSeen = true;
        } else if (tab == tabId("game_view")) {
            if (m_gameShown) {
                // The panel is the desk the game's screen sits on: the
                // screen centred in it at its own shape, bars around it.
                using libgui::fixed; using libgui::grow; using libgui::Frame; using libgui::Layout;
                const uint64_t stage = libgui::id("game_stage");
                LibguiRect sr{};
                if (libgui_rect_of(u.raw(), stage, &sr) && sr.w >= 1.0f && sr.h >= 1.0f) {
                    m_gameStage = sr;
                    m_gameStageScale = m_drawScale;
                }
                auto _s = u.container(stage, Layout::column().width(grow()).height(grow()).align(1, 1),
                                      Frame::none().fill(LibguiColor{0.0f, 0.0f, 0.0f, 1.0f}));
                const bool boxed = m_gameFit.valid();
                auto _b = u.container(libgui::id("game_box"),
                                      Layout::column()
                                          .width(boxed ? fixed(m_gameFit.boxW) : grow())
                                          .height(boxed ? fixed(m_gameFit.boxH) : grow()),
                                      Frame::none());
                const LibguiResponse r = u.viewport("game_view", m_views.gameImage());
                m_gameHovered = r.hovered;
                m_gameRect = r.rect;
                m_gameSeen = true;
                m_gameHost = m_drawing;
                m_gameClicked = m_gameClicked || r.pressed;
            } else {
                u.label_muted("No primary camera in the scene.");
            }
        } else if (tab == tabId("hierarchy")) {
            m_hierarchyHost = m_drawing;
            EngineContext ctx = m_s.buildCtx();
            m_hierarchy.draw(u, ctx);
        } else if (tab == tabId("inspector")) {
            EngineContext ctx = m_s.buildCtx();
            m_inspector.draw(u, ctx);
        } else if (tab == tabId("assets")) {
            m_open = m_assets.draw(u, assetEnv());
        } else if (tab == tabId("console")) {
            m_console.draw(u);
        } else if (tab == tabId("internal_console")) {
            m_internal.draw(u, true);
            m_internalSeen = true;
        } else if (tab == tabId("stats")) {
            m_stats.draw(u, toolContext());
        } else if (tab == tabId("profiler")) {
            m_profiler.draw(u, toolContext());
            m_profilerSeen = true;
        } else if (tab == tabId("plugins")) {
            m_plugins.draw(u, toolContext());
        } else if (tab == tabId("input_bindings")) {
            m_bindings.draw(u, toolContext());
        } else if (tab == tabId("project_settings")) {
            m_settings.draw(u, toolContext());
        } else if (tab == tabId("shortcuts")) {
            m_shortcutsView.draw(u, m_s.shortcuts());
        } else if (tab == tabId("build_game")) {
            m_build.draw(u, toolContext());
        } else if (const auto it = m_codeTabs.find(tab); it != m_codeTabs.end()) {
            for (const code::Doc& d : m_codeDocs.docs())
                if (d.path == it->second) edlg::drawCodeDoc(u, d);
        } else if (const auto pt = m_pluginTabs.find(tab); pt != m_pluginTabs.end()) {
            edlg::drawPluginWindow(u, pt->second, findPlugin(pt->second), m_rt.simulating());
        } else if (const auto tt = m_toolTabs.find(tab); tt != m_toolTabs.end()) {
            auto _c = u.container(libgui::id(tt->second.c_str()), edlg::tv::col(), libgui::Frame::none().clip());
            auto _s = u.scroll_area(("scroll:" + tt->second).c_str());
            if (!m_parts.draw(tt->second, u.raw()))
                u.label_muted((tt->second.substr(5) + " is not loaded: its kit's editor part is not in this project, "
                               "or did not load (see the console).").c_str());
        }
    }

    void addTab(uint64_t tab) {
        if (m_docked.insert(tab).second) libgui_dock_add_tab(m_dock, 0, tab);
    }
    // A panel, shown and brought forward.
    void showTab(const char* name) {
        addTab(tabId(name));
        libgui_dock_focus_tab(m_dock, tabId(name));
    }

    edlg::ToolContext toolContext() {
        edlg::ToolContext tc;
        tc.runtime = &m_rt;
        tc.session = &m_s;
        tc.cook = m_s.cookService();
        tc.keys = m_drawing ? &m_drawing->keys : nullptr;
        tc.frameMs = m_frameMs;
        tc.workMs = m_workMs;
        return tc;
    }

    edlg::AssetBrowserView::Env assetEnv() {
        edlg::AssetBrowserView::Env env;
        // A file spawns if the mesh cooker takes it: spawning loads its cooked
        // version, cooking it first if needed (WO-018). As the ImGui browser.
        static const std::vector<std::string> kExt = MeshCooker().extensions();
        env.spawnable = [](const std::string& ext) {
            return ext == prefab::kExtension || std::find(kExt.begin(), kExt.end(), ext) != kExt.end();
        };
        const ProjectContext& project = m_rt.project();
        env.registry = m_rt.ctx().assetLib;
        env.projectRoot = project.projectRoot;
        env.assetsRoot = project.assetsRoot;
        env.cook = m_s.cookService();
        env.isLoaded = [this](const std::string& p) { return m_s.loader().isLoaded(p); };
        int ww = 0, wh = 0;   // the modal covers the window the panel is in
        if (m_drawing && m_drawing->os) m_drawing->os->windowSize(ww, wh);
        else m_rt.platform().windowSize(ww, wh);
        env.windowW = (float)ww;
        env.windowH = (float)wh;
        return env;
    }

    // What opening an entry in Assets resolved to, after the frame: a model
    // spawns into the scene (not while playing), a text file opens in a tab.
    // A model from the Assets panel dropped on the Scene View: spawned where
    // it was dropped, resting on what is there (WO-126).
    void dropOnScene(EngineContext& ctx) {
        const edlg::SceneGizmo::Drop d = m_gizmo.takeDrop();
        if (!d.dropped) return;
        const std::string* path = m_assets.paths().find(d.value);
        if (!path) return;
        if (m_s.editor().playing()) {
            m_assets.setStatus("Stop Play to add to the scene");
            return;
        }
        static const std::vector<std::string> kExt = MeshCooker().extensions();
        ab::FileEntry f;
        f.fullPath = *path;
        f.name = std::filesystem::path(*path).filename().string();
        f.ext = std::filesystem::path(*path).extension().string();
        std::transform(f.ext.begin(), f.ext.end(), f.ext.begin(), [](unsigned char c) { return (char)std::tolower(c); });
        if (f.ext == prefab::kExtension) {   // a prefab: its instance, its root where it was dropped
            const GizmoState& g = m_s.gizmo();
            const bx::Vec3 at = lay::snapToGrid(d.hit.point, d.hit.normal, g.snap ? g.snapMove : 0.0f);
            if (m_s.placePrefab(projectRelative(*path), d.onSurface ? &at : nullptr))
                m_assets.setStatus("Placed " + f.name);
            return;
        }
        if (std::find(kExt.begin(), kExt.end(), f.ext) == kExt.end()) {
            m_assets.setStatus(f.name + " is not a model");
            return;
        }
        const GizmoState& g = m_s.gizmo();
        ab::spawnFile(f, ctx, m_s.loader(), d.onSurface ? &d.hit : nullptr, g.snap ? g.snapMove : 0.0f);
        ctx.editor.sceneDirty = true;
        m_assets.setStatus("Placed " + f.name);
    }

    // A path as the scene names it: from the project's root, '/' between parts.
    std::string projectRelative(const std::string& path) const {
        std::error_code ec;
        const std::filesystem::path rel = std::filesystem::relative(path, m_rt.project().projectRoot, ec);
        return ec || rel.empty() ? path : rel.generic_string();
    }

    // A plugin's own window: a tab, brought forward (the Plug-in Manager's
    // Open). One per plugin, by name, so a kit reloaded finds its window.
    void openPluginWindow(const std::string& name) {
        const uint64_t tab = libgui_id_from_name(("plugin:" + name).c_str());
        m_pluginTabs[tab] = name;
        addTab(tab);
        libgui_dock_focus_tab(m_dock, tab);
    }
    IEnginePlugin* findPlugin(const std::string& name) {
        for (auto& p : m_rt.plugins().all())
            if (name == p->name()) return p.get();
        return nullptr;
    }

    void openRequested() {
        if (const std::string plugin = m_plugins.takeOpen(); !plugin.empty()) openPluginWindow(plugin);
        for (const std::string& key : m_parts.takeOpenRequests()) {   // engEditorOpenWindow
            const uint64_t tab = libgui_id_from_name(key.c_str());
            m_toolTabs[tab] = key;
            addTab(tab);
            libgui_dock_focus_tab(m_dock, tab);
        }
        const ab::OpenRequest req = m_open;
        m_open = {};
        if (req.kind == ab::OpenKind::ViewText) {
            m_codeDocs.open(req.path);
            const uint64_t tab = libgui_id_from_name(("code:" + req.path).c_str());
            m_codeTabs.emplace(tab, req.path);
            addTab(tab);
        } else if (req.kind == ab::OpenKind::Spawn && req.entry) {
            if (m_s.editor().playing()) {
                m_assets.setStatus("Stop Play to add to the scene");
                return;
            }
            if (req.entry->ext == prefab::kExtension) {
                if (m_s.placePrefab(projectRelative(req.entry->fullPath), nullptr))
                    m_assets.setStatus("Placed " + req.entry->name);
                return;
            }
            EngineContext ctx = m_s.buildCtx();
            ab::spawnFile(*req.entry, ctx, m_s.loader());
            ctx.editor.sceneDirty = true;
            m_assets.setStatus("Spawned " + req.entry->name);
        }
    }

    EngineRuntime& m_rt;
    edlg::EditorViews m_views{m_rt};   // after m_rt: made from it
    EditorSession m_s;
    wsi::WindowHandle m_window = nullptr;
    EditorUiDraw m_draw;
    edlg::HierarchyView m_hierarchy;
    edlg::InspectorView m_inspector;
    edlg::AssetBrowserView m_assets;
    edlg::ConsoleView m_console;
    edlg::InternalConsoleView m_internal;
    edlg::StatsView m_stats;
    edlg::ProfilerView m_profiler;
    edlg::PluginsView m_plugins;
    edlg::ShortcutsView m_shortcutsView;
    edlg::SceneFilesView m_sceneFiles;   // File's scene items
    bool m_closeProject = false;         // File > Close Project: the hub next (main.cpp)
    edlg::InputBindingsView m_bindings;
    edlg::BuildView m_build;   // File > Build Game… (WO-131)
    edlg::ProjectSettingsView m_settings;
    code::DocSet m_codeDocs;                    // scripts opened from Assets
    std::map<uint64_t, std::string> m_codeTabs;   // their tabs, to their paths
    std::map<uint64_t, std::string> m_pluginTabs; // plugins' own windows, to the plugins' names
    edmod::Host m_parts;                          // kits' editor parts (eng_editor.h, WO-137)
    std::map<uint64_t, std::string> m_toolTabs;   // their windows' tabs, to their keys
    std::set<uint64_t> m_docked;                // every tab in the dock
    ab::OpenRequest m_open;                     // what Assets resolved this frame
    float m_frameMs = 0;
    float m_workMs = 0;   // frame()'s cost, averaged (timedFrame)
    bool m_internalSeen = false, m_profilerSeen = false, m_profilerShown = false;
    LibguiUi* m_ui = nullptr;      // the main window's; each Win has its own
    LibguiDock* m_dock = nullptr;
    LibguiTabViewer m_viewer{};
    std::vector<char> m_symbols;   // the OS symbol font, kept while the Ui reads it
    double m_lastFrame = 0;
    bool m_poisoned = false;

    std::vector<std::unique_ptr<Win>> m_wins;
    std::vector<std::pair<std::unique_ptr<IToolWindow>, int>> m_retiring;   // OS windows, frames left
    Win* m_drawing = nullptr;     // the window being built
    Win* m_sceneHost = nullptr;   // the window showing the Scene View
    bool m_toolWindows = true;    // the platform makes them (else tabs float inside)
    bool m_toolInput = false;     // a tool window had input this frame
    bool m_capturePending = false;   // Play's capture, until the Game View is in the main window
    bool m_resetLayout = false;   // Window > Reset Layout, after the frame
    float m_menuBottom = 0;       // where the dock starts in the main window
    bool m_nativeMenus = false;   // the menus are in the Mac's menu bar, not the strip
    std::vector<std::string> m_menuQueue;   // chosen there, run at the next frame
    Win* m_hierarchyHost = nullptr;
    edlg::TitleBar m_bar;          // the main window's band where the title bar was
    Win* m_gameHost = nullptr;     // the window showing the Game View
    bool m_cursorLocked = false, m_wasPlaying = false, m_gameClicked = false;
    bool m_gameOwnsCursor = false, m_gameWish = false, m_gameWishSeen = false;   // captureCursor

    // The smoke's own pointer: events into the main window, and where the
    // dock thinks the pointer is (it tears a tab off by the desktop position).
    std::vector<uiin::Event> m_inject;
    uint64_t m_injectSurface = 0;   // the smoke's events go to this surface's window (0: the main one)
    bool m_fakePointer = false, m_fakeDown = false;
    float m_fakeX = 0, m_fakeY = 0;

    // The views, as laid out last frame.
    LibguiRect m_sceneRect{};
    edlg::SceneGizmo m_gizmo;
    float m_view[16]{}, m_proj[16]{};
    bool m_sceneHovered = false, m_sceneSeen = false;
    bool m_gameShown = false, m_gameHovered = false, m_gameSeen = false;
    bool m_playShown = false;   // showGameOnPlay: the Game View brought forward for this Play
    // The game's screen (fitGameView): the panel last frame, the fit, the
    // primary monitor, the picture's rect, the game's input this frame.
    LibguiRect m_gameStage{}, m_gameRect{};
    float m_gameStageScale = 1.0f, m_drawScale = 1.0f;
    GameScreenFit m_gameFit;
    float m_monitorW = 0.0f, m_monitorH = 0.0f;
    double m_monitorRead = 0.0;
    bool m_gamePointerIn = false;
    std::vector<uiin::Event> m_gameEvents;

    // The fly camera's input, and what is held.
    std::set<Key> m_held;
    uint32_t m_buttons = 0;
    bool m_looking = false;
    float m_lookDx = 0, m_lookDy = 0, m_wheel = 0, m_lastX = 0, m_lastY = 0;
};
