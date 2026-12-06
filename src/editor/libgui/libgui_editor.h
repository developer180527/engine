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
// script opened from Assets. A tab dragged out floats inside the main window
// until tool windows come (libgui_dock_set_in_app_floating).
//
// The frame (after frameBegin): the session's frame start; this window's UI
// events, which also drive the fly camera; the world ticked and the Game View
// rendered; the dock told where the pointer is; the UI built, shortcuts last;
// libgui's requests to the OS; the UI drawn over the backbuffer (ui_draw.h).
#include "editor/core/session.h"
#include "editor/editor_icons.h"
#include "editor/imgui/fa_solid_900.ttf.h"   // the ImGui editor's fonts: data only,
#include "editor/imgui/roboto_regular.ttf.h" // no ImGui in them
#include "editor/libgui/input.h"
#include "editor/libgui/panels/asset_browser_view.h"
#include "editor/libgui/panels/hierarchy_view.h"
#include "editor/libgui/panels/inspector_view.h"
#include "editor/libgui/panels/tool_views.h"
#include "editor/panels/asset_browser/spawn.h"
#include "assets/cookers/mesh/mesh_cooker.h"
#include "editor/libgui/theme.h"
#include "editor/libgui/ui_draw.h"

#include <libgui.hpp>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <ctime>
#include <map>
#include <set>
#include <string>
#include <type_traits>
#include <vector>

class LibguiEditor {
public:
    LibguiEditor(EngineRuntime& rt, wsi::WindowHandle window) : m_rt(rt), m_s(rt, window), m_window(window) {}
    ~LibguiEditor() { freeUi(); }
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
        m_s.init();
        m_rt.platform().enableUiInput(true);
        std::string error;
        if (!m_draw.init(error)) {
            LOG_ERROR("Editor", "libgui's renderer: %s", error.c_str());
            return false;
        }
        if (!makeUi()) return false;
        makeDock();
        m_inspector.setAssetPaths(&m_assets.paths());
        return true;
    }

    // frameLimit > 0 exits after that many frames, as the ImGui editor does.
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
                frame(dt);
                m_rt.frameEnd();
            }
        }
        m_rt.platform().setLiveResizeHook({});
    }

    // --smoke on libgui: the shell opens with the project, both views draw,
    // Play / Pause / Stop work, and an idle editor stops drawing. Each check
    // printed; the return value counts the failures.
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
        frames(10);   // the scene target follows the view once its size has held
        const float viewAspect = m_sceneRect.h > 0 ? m_sceneRect.w / m_sceneRect.h : 0.0f;
        const float targetAspect = m_rt.sceneH() > 0 ? (float)m_rt.sceneW() / (float)m_rt.sceneH() : 0.0f;
        check(std::fabs(viewAspect - targetAspect) < 0.05f, "the scene target has the Scene View's shape");
        check(m_gameShown, "the Game View shows the scene's primary camera");

        runMenuCommand(cmd::PlayPause);
        frames(60);
        check(m_s.editor().simState == SimState::Playing && m_rt.simulating(), "Play starts the simulation");
        const uint64_t ticks = m_rt.simulationTicks();
        frames(30);
        check(m_rt.simulationTicks() > ticks, "and it advances while playing");
        runMenuCommand(cmd::PlayPause);
        const uint64_t paused = m_rt.simulationTicks();
        frames(20);
        check(m_s.editor().simState == SimState::Paused && m_rt.simulationTicks() == paused, "Pause holds it");
        m_s.stop();
        frames(10);
        check(m_s.editor().simState == SimState::Editing && !m_rt.simulating(), "Stop returns to editing");

        // Left alone it stops drawing (WO-061). The user's mouse crossing the
        // window is a reason too, so the quiet stretch gets three tries.
        if (!m_rt.canPresent()) std::printf("  skip  drawing only for a reason: the window is covered\n");
        else {
            int n = 0;
            double cpu = 0;
            m_rt.ctx().ecs.each([](Spinner& sp) { sp = {}; });   // a template may have one
            for (int tries = 0; alive && tries < 3; ++tries) {
                stepFor(2.0, alive);
                const std::clock_t c = std::clock();
                n = stepFor(3.0, alive);
                cpu = 100.0 * (double)(std::clock() - c) / CLOCKS_PER_SEC / 3.0;
                if (n <= 6) break;
            }
            std::printf("        left alone: %d frames in 3 s, %.1f %% of a core (last reason: %s)\n", n, cpu,
                        m_s.redraw().why());
            check(alive && n <= 6, "left alone it draws about once a second");
            auto spin = m_rt.ctx().ecs.entity().set<Spinner>({1.0f, 0.0f});
            n = stepFor(2.0, alive);
            std::printf("        with a Spinner: %d frames in 2 s\n", n);
            check(alive && n >= 15, "a playing animation is drawn");
            spin.destruct();
        }
        check(alive && !m_poisoned, "the editor keeps running");
        return failures;
    }

    void shutdown() {
        if (m_s.editor().simState != SimState::Editing) m_s.stop();
        m_s.shutdown();
        freeUi();
        m_draw.shutdown();
    }

private:
    // ── A libgui::Ui over a handle libgui.hpp did not make ───────────────────
    // libgui.hpp's Ui is built from one font; the editor needs the C API's
    // libgui_ui_new_with_fallbacks (icons, OS symbols). The wrapper is exactly
    // one LibguiUi*, so the handle is viewed as one and freed here. A stop-gap
    // until libgui.hpp has an adopting constructor (from the sandbox).
    static_assert(sizeof(libgui::Ui) == sizeof(LibguiUi*) && std::is_standard_layout_v<libgui::Ui>,
                  "libgui::Ui is no longer a bare handle: the view below is invalid");
    libgui::Ui& ui() { return *reinterpret_cast<libgui::Ui*>(&m_ui); }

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
        };
        return t;
    }
    static uint64_t tabId(const char* name) { return libgui_id_from_name(name); }

    bool makeUi() {
        // Roboto with FontAwesome as a fallback face, as the ImGui editor; a
        // third from the OS, if it has one, for the shortcut glyphs (⌘ ⇧ ⌥ ⌃).
        for (const char* path : {"/System/Library/Fonts/Apple Symbols.ttf",
                                 "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf",
                                 "C:\\Windows\\Fonts\\seguisym.ttf"}) {
            if (std::ifstream in{path, std::ios::binary}) {
                m_symbols.assign(std::istreambuf_iterator<char>(in), {});
                if (!m_symbols.empty()) break;
            }
        }
        const uint8_t* data[] = {s_robotoRegularTtf, s_faSolid900Ttf, (const uint8_t*)m_symbols.data()};
        const uint64_t lens[] = {sizeof(s_robotoRegularTtf), sizeof(s_faSolid900Ttf), m_symbols.size()};
        m_ui = libgui_ui_new_with_fallbacks(data, lens, m_symbols.empty() ? 2 : 3);
        if (!m_ui) {
            LOG_ERROR("Editor", "libgui: %s", libgui_last_error());
            return false;
        }
        if (libgui_set_theme_toml(m_ui, edlg::kThemeToml) != 0)
            LOG_WARN("Editor", "the libgui theme: %s", libgui_last_error());
        libgui_install_keymap(m_ui, edlg::libguiKeymapFor(m_rt.platform().keyboardConvention()));
        m_draw.prepareUi(m_ui);   // the mesh form, 16-bit chunks, its own atlas
        return true;
    }
    void freeUi() {
        if (m_dock) { libgui_dock_free(m_dock); m_dock = nullptr; }
        if (m_ui) {
            m_draw.releaseUi(m_ui);
            libgui_ui_free(m_ui);
            m_ui = nullptr;
        }
    }

    // The ImGui editor's default layout: Hierarchy on the left; Scene and Game
    // in the middle over Assets | Console | Plug-in Manager; Inspector over
    // Stats on the right. Scene and Game start side by side: the C API builds
    // a pane from one tab. Drag one onto the other's bar to stack them.
    void makeDock() {
        m_dock = libgui_dock_new();
        libgui_dock_set_in_app_floating(m_dock, 1);
        auto L = [&](const char* name) { return libgui_dock_leaf(m_dock, tabId(name)); };
        auto S = [&](uint32_t axis, float f, uint64_t a, uint64_t b) { return libgui_dock_split(m_dock, axis, f, a, b); };
        const uint64_t views = S(0, 0.5f, L("scene_view"), L("game_view"));
        const uint64_t bottom = S(0, 0.55f, L("assets"), S(0, 0.55f, L("console"), L("plugins")));
        const uint64_t middle = S(1, 0.66f, views, bottom);
        const uint64_t right = S(1, 0.62f, L("inspector"), L("stats"));
        const uint64_t rest = S(0, 0.70f, middle, right);   // wide enough for X, Y, Z in a row
        libgui_dock_set_root(m_dock, 0, S(0, 0.16f, L("hierarchy"), rest));
        for (const char* t : {"scene_view", "game_view", "assets", "console", "plugins", "inspector", "stats", "hierarchy"})
            m_docked.insert(tabId(t));

        m_viewer.user = this;
        m_viewer.title = [](uint64_t tab, char* buf, uint64_t cap, void* user) {
            std::string t = "?";
            for (const Tab& x : tabs()) if (x.id == tab) t = x.title;
            const auto& code = static_cast<LibguiEditor*>(user)->m_codeTabs;
            if (const auto it = code.find(tab); it != code.end())
                t = std::string(ICON_FA_CODE "  ") + std::filesystem::path(it->second).filename().string();
            std::snprintf(buf, (size_t)cap, "%s", t.c_str());
        };
        m_viewer.scroll = [](uint64_t, void*) -> uint8_t { return 0; };   // panels scroll themselves
        m_viewer.ui = [](LibguiUi*, uint64_t tab, void* user) { static_cast<LibguiEditor*>(user)->drawTab(tab); };
    }

    // ── The loop ─────────────────────────────────────────────────────────────
    bool step() {
        float dt = 0.0f;
        if (!m_s.waitForReason([this] { return uiActivity(); })) return true;
        if (!m_rt.frameBegin(dt)) return false;
        if (m_rt.canPresent()) {
            m_s.findReasons(uiActivity());   // what frameBegin's events brought
            m_s.redraw().drawn(EditorSession::seconds());
            frame(dt);
            m_rt.frameEnd();
        } else {
            m_s.tickHidden(dt, focused());
        }
        return !m_poisoned;
    }
    int stepFor(double secs, bool& alive) {
        const uint64_t before = m_s.redraw().frames();
        for (const double end = EditorSession::seconds() + secs; alive && EditorSession::seconds() < end;)
            alive = step();
        return (int)(m_s.redraw().frames() - before);
    }
    bool focused() const { return wsi::isFocused(m_window); }

    // What the UI is doing, for the session's reasons to draw. Held keys and
    // buttons send no events, so they count; so does libgui's own animation
    // (a hover fading, a caret) and a dock drag.
    UiActivity uiActivity() {
        UiActivity a;
        const float since = (float)(EditorSession::seconds() - m_lastFrame);
        a.input = !m_held.empty() || m_buttons != 0 || m_looking ||
                  (m_ui && libgui_needs_frame(m_ui, since)) ||
                  (m_dock && (libgui_dock_needs_frame(m_dock, 0) || libgui_dock_is_dragging(m_dock)));
        a.textInput = m_textInput;
        a.profilerOpen = m_profilerShown;   // it plots every frame while shown
        return a;
    }

    void frame(float dt) {
        m_s.beginFrame(focused());
        IPlatform& platform = m_rt.platform();
        platform.takeUiEvents(m_events);
        readCameraInput();

        // The editor camera, then the world, then the Game View.
        {
            FlyInput fly;
            if (m_looking) { fly.lookDx = m_lookDx; fly.lookDy = m_lookDy; }
            if ((m_looking || m_sceneHovered) && !m_s.playing()) {
                auto down = [&](Key k) { return m_held.count(k) != 0; };
                fly.forward = down(Key::W); fly.back = down(Key::S);
                fly.left = down(Key::A);    fly.right = down(Key::D);
                fly.up = down(Key::E);      fly.down = down(Key::Q);
                fly.fast = down(Key::LeftShift) || down(Key::RightShift);
            }
            EditorCamera& cam = m_s.camera();
            applyFly(cam, fly, dt);
            if (m_wheel != 0.0f && m_sceneHovered)
                cam.position = bx::add(cam.position, bx::mul(cam.forward(), m_wheel * 0.5f));
            m_lookDx = m_lookDy = m_wheel = 0.0f;
        }
        // The game's input: while playing, the game has the keyboard and the
        // pointer when the pointer is over the Game View.
        const bool gameHasInput = m_s.playing() && m_gameHovered;
        InputSystem::get().setActiveWindow(m_window);
        InputSystem::get().setUICapture(!gameHasInput, !gameHasInput);

        float view[16], proj[16];
        m_s.sceneCamera(view, proj);
        m_s.tickWorld(dt, view, proj, /*gizmoInUse=*/false);
        m_gameShown = m_s.renderGameView();
        m_draw.updateViewTextures(m_rt.renderer());

        // The dock: where the pointer and the main window are, in desktop
        // points. In-app floating tabs live in surface 0.
        float gx = 0, gy = 0;
        bool down = false;
        if (platform.globalPointer(gx, gy, down)) libgui_dock_set_pointer(m_dock, gx, gy, down ? 1 : 0);
        float ox = 0, oy = 0;
        platform.contentOrigin(ox, oy);
        libgui_dock_set_surface_frame(m_dock, 0, ox, oy, 1.0f);
        libgui_dock_update(m_dock);

        int ww = 0, wh = 0, fbw = 0, fbh = 0;
        platform.windowSize(ww, wh);
        platform.framebufferSize(fbw, fbh);
        if (ww <= 0 || wh <= 0 || fbw <= 0 || fbh <= 0) return;

        libgui::Ui& u = ui();
        m_keys.clear();
        edlg::feed(u, m_events, &m_keys);
        m_sceneSeen = m_gameSeen = false;
        m_internalSeen = m_profilerSeen = false;
        m_frameMs = dt * 1000.0f;
        m_open = {};
        u.begin_frame((float)ww, (float)wh, (float)fbw / (float)ww, dt);
        {
            using libgui::grow; using libgui::Frame; using libgui::Layout;
            auto _r = u.container(libgui::id("root"), Layout::column().width(grow()).height(grow()), Frame::none());
            menuBar();
            {
                auto _a = u.container(libgui::id("dock_area"), Layout::column().width(grow()).height(grow()),
                                      Frame::none());
                libgui_dock_show(m_dock, u.raw(), 0, &m_viewer);
            }
            shortcuts();   // last: libgui_consume_shortcut asks the widgets first
        }
        u.end_frame();
        m_lastFrame = EditorSession::seconds();
        if (u.poisoned()) {
            LOG_ERROR("Editor", "libgui: %s", libgui_last_error());
            m_poisoned = true;
            return;
        }
        if (!m_sceneSeen) m_sceneHovered = false;
        if (!m_gameSeen) m_gameHovered = false;
        if (!m_internalSeen) m_internal.setOpen(false);   // engine detail is recorded only while shown
        m_profilerShown = m_profilerSeen;
        openRequested();
        // The scene target follows the Scene View, in its own points (the
        // session supersamples, as for the ImGui editor).
        if (m_sceneSeen && m_sceneRect.w > 16 && m_sceneRect.h > 16)
            m_s.setSceneViewSize((int)m_sceneRect.w, (int)m_sceneRect.h);

        const LibguiPlatformOutput po = u.platform();
        m_textInput = po.has_text_input != 0;
        edlg::applyOutput(u, platform);
        m_draw.drawMain(m_ui, (uint16_t)fbw, (uint16_t)fbh);
    }

    // Camera input from this frame's events: the right button over the Scene
    // View starts a look; held keys drive WASD/QE. Also what is held, for the
    // reasons to draw.
    void readCameraInput() {
        const LibguiRect& r = m_sceneRect;
        for (const uiin::Event& e : m_events) {
            const bool inScene = e.x >= r.x && e.y >= r.y && e.x < r.x + r.w && e.y < r.y + r.h;
            switch (e.kind) {
            case uiin::EventKind::PointerButton:
                if (e.pressed) m_buttons |= 1u << (int)e.button; else m_buttons &= ~(1u << (int)e.button);
                if (e.button == uiin::PointerButton::Secondary) {
                    if (e.pressed && inScene) { m_looking = true; m_lastX = e.x; m_lastY = e.y; }
                    if (!e.pressed) m_looking = false;
                }
                break;
            case uiin::EventKind::PointerMoved:
                if (m_looking) {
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
    void menuBar() {
        using libgui::fit; using libgui::grow; using libgui::Frame; using libgui::Layout;
        libgui::Ui& u = ui();
        auto bar = Layout::row().width(grow()).height(fit()).padding(8.0f, 8.0f, 4.0f, 4.0f).gap(4.0f).align(0, 1);
        auto _b = u.container(libgui::id("menu_bar"), bar, Frame::none());
        auto item = [&](const char* label, std::string_view command, bool enabled = true) {
            const std::string text = std::string(label) + "    " + m_s.shortcuts().spell(command);
            auto _e = u.enabled(enabled);
            if (u.menu_item(text.c_str()).clicked) runMenuCommand(command);
        };
        EditorState& ed = m_s.editor();
        if (auto [open, _m] = u.menu("File"); open) {
            item("Save Scene", cmd::Save);
            u.menu_separator();
            item("Quit", cmd::Quit);
        }
        if (auto [open, _m] = u.menu("Edit"); open) {
            item("Undo", cmd::Undo, ed.undoStack.canUndo());
            item("Redo", cmd::Redo, ed.undoStack.canRedo());
        }
        if (auto [open, _m] = u.menu("Window"); open)
            for (const Tab& t : tabs()) {
                // The dock has no close button yet, so a tab once added stays;
                // adding it again would show it twice.
                auto _e = u.enabled(!m_docked.count(t.id));
                if (u.menu_item(t.title).clicked) addTab(t.id);
            }

        // Play / Pause / Stop, and what the world is doing.
        { auto _g = u.container(libgui::id("menu_gap"), Layout::row().width(grow()).height(fit()), Frame::none()); }
        const SimState st = ed.simState;
        {
            auto _e = u.enabled(st != SimState::Playing);
            if (u.button_primary(st == SimState::Paused ? ICON_FA_PLAY "  Resume" : ICON_FA_PLAY "  Play").clicked)
                st == SimState::Paused ? m_s.pause() : play();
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
        { auto _g = u.container(libgui::id("menu_gap2"), Layout::row().width(grow()).height(fit()), Frame::none()); }
    }

    // A command from the menu, a button or a shortcut.
    void runMenuCommand(std::string_view id) {
        if (id == cmd::Quit) { m_rt.platform().requestClose(); return; }
        if (id == cmd::PlayPause && m_s.editor().simState == SimState::Editing) { play(); return; }
        if (id == cmd::Delete) {
            if (m_s.editor().playing()) return;   // the play boundary: no authoring while playing
            EngineContext ctx = m_s.buildCtx();
            m_hierarchy.deleteSelected(ctx);
            return;
        }
        if (id == cmd::Settings) { addTab(tabId("project_settings")); return; }
        if (m_s.runCommand(id)) return;
        LOG_INFO("Editor", "%.*s is not on the libgui editor yet (WO-105)", (int)id.size(), id.data());
    }
    void play() {
        m_s.play();
        if (m_s.takeKitLoadFailed())
            LOG_ERROR("Editor", "a kit did not load: Play runs without it (see the log above)");
    }

    // Shortcuts, after the widgets: a key a text field took is not a command.
    void shortcuts() {
        for (const uiin::Event& k : m_keys) {
            if (!k.pressed) continue;
            if (k.key == Key::Escape && m_s.editor().simState != SimState::Editing) { m_s.stop(); continue; }
            const std::string_view id = m_s.shortcuts().match(k.key, k.mods, k.repeat);
            if (id.empty()) continue;
            const uint32_t lk = edlg::toLibguiKey(k.key);
            if (lk && !libgui_consume_shortcut(m_ui, lk, edlg::toLibguiMods(k.mods))) continue;
            runMenuCommand(id);
        }
    }

    // ── The tabs ─────────────────────────────────────────────────────────────
    void drawTab(uint64_t tab) {
        libgui::Ui& u = ui();
        if (tab == tabId("scene_view")) {
            const LibguiResponse r = u.viewport("scene_view", m_draw.sceneTexture());
            m_sceneRect = r.rect;
            m_sceneHovered = r.hovered;
            m_sceneSeen = true;
        } else if (tab == tabId("game_view")) {
            if (m_gameShown) {
                const LibguiResponse r = u.viewport("game_view", m_draw.gameTexture());
                m_gameHovered = r.hovered;
                m_gameSeen = true;
            } else {
                u.label_muted("No primary camera in the scene.");
            }
        } else if (tab == tabId("hierarchy")) {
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
        } else if (const auto it = m_codeTabs.find(tab); it != m_codeTabs.end()) {
            for (const code::Doc& d : m_codeDocs.docs())
                if (d.path == it->second) edlg::drawCodeDoc(u, d);
        }
    }

    void addTab(uint64_t tab) {
        if (m_docked.insert(tab).second) libgui_dock_add_tab(m_dock, 0, tab);
    }

    edlg::ToolContext toolContext() {
        edlg::ToolContext tc;
        tc.runtime = &m_rt;
        tc.session = &m_s;
        tc.cook = m_s.cookService();
        tc.keys = &m_keys;
        tc.frameMs = m_frameMs;
        return tc;
    }

    edlg::AssetBrowserView::Env assetEnv() {
        edlg::AssetBrowserView::Env env;
        // A file spawns if the mesh cooker takes it: spawning loads its cooked
        // version, cooking it first if needed (WO-018). As the ImGui browser.
        static const std::vector<std::string> kExt = MeshCooker().extensions();
        env.spawnable = [](const std::string& ext) { return std::find(kExt.begin(), kExt.end(), ext) != kExt.end(); };
        const ProjectContext& project = m_rt.project();
        env.registry = m_rt.ctx().assetLib;
        env.projectRoot = project.projectRoot;
        env.assetsRoot = project.assetsRoot;
        env.cook = m_s.cookService();
        env.isLoaded = [this](const std::string& p) { return m_s.loader().isLoaded(p); };
        int ww = 0, wh = 0;
        m_rt.platform().windowSize(ww, wh);
        env.windowW = (float)ww;
        env.windowH = (float)wh;
        return env;
    }

    // What opening an entry in Assets resolved to, after the frame: a model
    // spawns into the scene (not while playing), a text file opens in a tab.
    void openRequested() {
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
            EngineContext ctx = m_s.buildCtx();
            ab::spawnFile(*req.entry, ctx, m_s.loader());
            ctx.editor.sceneDirty = true;
            m_assets.setStatus("Spawned " + req.entry->name);
        }
    }

    EngineRuntime& m_rt;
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
    edlg::InputBindingsView m_bindings;
    edlg::ProjectSettingsView m_settings;
    code::DocSet m_codeDocs;                    // scripts opened from Assets
    std::map<uint64_t, std::string> m_codeTabs;   // their tabs, to their paths
    std::set<uint64_t> m_docked;                // every tab in the dock
    ab::OpenRequest m_open;                     // what Assets resolved this frame
    float m_frameMs = 0;
    bool m_internalSeen = false, m_profilerSeen = false, m_profilerShown = false;
    LibguiUi* m_ui = nullptr;
    LibguiDock* m_dock = nullptr;
    LibguiTabViewer m_viewer{};
    std::vector<char> m_symbols;   // the OS symbol font, kept while the Ui reads it
    std::vector<uiin::Event> m_events, m_keys;
    double m_lastFrame = 0;
    bool m_poisoned = false, m_textInput = false;

    // The views, as laid out last frame.
    LibguiRect m_sceneRect{};
    bool m_sceneHovered = false, m_sceneSeen = false;
    bool m_gameShown = false, m_gameHovered = false, m_gameSeen = false;

    // The fly camera's input, and what is held.
    std::set<Key> m_held;
    uint32_t m_buttons = 0;
    bool m_looking = false;
    float m_lookDx = 0, m_lookDy = 0, m_wheel = 0, m_lastX = 0, m_lastY = 0;
};
