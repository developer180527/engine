// editor_libgui_panels_test — the libgui editor's panels, driven headless (WO-105).
//
// A real libgui Ui with no window and no GPU, over a real project's world (the
// editor's EditorSession, headless). Pointer events go in the way the
// platform would send them; what is checked is what the panel did to the
// world and to the undo stack.
//   - Hierarchy: every root is listed; a click selects; a row dragged onto
//     another becomes its child, and dragged below the rows back to the root;
//     Delete removes the selection and Undo brings it back.
//   - Inspector: a drag on Position X moves the entity, as one undo step that
//     puts it back exactly; a click on a slider (which jumps to the click)
//     undoes to where it was; a checkbox is a step of its own.
//   - Assets: the project's files are listed; a .lua dragged onto the
//     Inspector's Script slot becomes the script (relative to the project),
//     and a file onto the Animation slot its clip asset, each one undo step;
//     a double-click on a script asks to view it.
//   - Right-click: a hierarchy row, the space below the rows, a file and the
//     space below the files each open a menu.
//   - Links (WO-126): a hierarchy row dropped on a kit component's entity
//     field points it at that entity, one undo step.
//   - Build Game (WO-131): the platforms engine_build lists; Build runs a stub
//     tool as a child, its output shows while frames keep drawing, Stop ends it.
//   - A plugin's own window: a kit's onEditorUI, through the engineUi* facade,
//     draws on libgui; its button, slider and checkbox answer clicks; outside
//     the window the facade draws nothing.
#include "capi/eng_internal.h"
#include "editor/core/session.h"
// s_robotoRegularTtf, the editor's face, comes in with project_hub.h (editor_ui.h)
#include "components/animator.h"
#include "components/nav_mesh.h"
#include "components/rigid_body.h"
#include "components/script_component.h"
#include "editor/libgui/input.h"
#include "editor/libgui/tool_window_chrome.h"
#include "editor/libgui/panels/asset_browser_view.h"
#include "editor/libgui/panels/build_view.h"
#include "editor/core/editor_menus.h"
#include "editor/libgui/menu_bar_view.h"
#include "editor/libgui/panels/hierarchy_view.h"
#include "editor/libgui/panels/inspector_view.h"
#include "editor/libgui/panels/plugin_view.h"
#include "editor/libgui/project_hub.h"
#include "project/project_scaffold.h"
#include "runtime/platform/headless_platform.h"

#include <libgui.hpp>

#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdlib>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
#include <thread>

namespace fs = std::filesystem;
namespace { int g_failures = 0; }
#define CHECK(cond, ...) do {                                                       \
    if (!(cond)) { std::printf("  FAIL  " __VA_ARGS__); std::printf("  (%s:%d)\n", __FILE__, __LINE__); ++g_failures; } \
    else { std::printf("  ok    " __VA_ARGS__); std::printf("\n"); }            \
} while (0)

namespace {

// Hierarchy, Inspector and Assets side by side in a 1700 x 800 window, one
// frame at a time.
struct Panels {
    libgui::Ui ui{s_robotoRegularTtf, sizeof(s_robotoRegularTtf)};
    EditorSession& s;
    edlg::HierarchyView hierarchy;
    edlg::InspectorView inspector;
    edlg::AssetBrowserView assets;
    edlg::AssetBrowserView::Env env;
    ab::OpenKind opened = ab::OpenKind::None;   // what Assets last resolved

    explicit Panels(EditorSession& session) : s(session) { inspector.setAssetPaths(&assets.paths()); }

    void frame(int n = 1) {
        using libgui::grow; using libgui::Frame; using libgui::Layout;
        for (int i = 0; i < n; ++i) {
            ui.begin_frame(1700, 800, 1.0f, 1.0f / 60.0f);
            {
                auto _r = ui.container(libgui::id("root"), Layout::row().width(grow()).height(grow()), Frame::none());
                EngineContext ctx = s.buildCtx();
                {
                    auto _a = ui.container(libgui::id("left"), Layout::column().width(grow()).height(grow()),
                                           Frame::none());
                    hierarchy.draw(ui, ctx);
                }
                {
                    auto _b = ui.container(libgui::id("right"), Layout::column().width(grow()).height(grow()),
                                           Frame::none());
                    inspector.draw(ui, ctx);
                }
                {
                    auto _c = ui.container(libgui::id("assets"),
                                           Layout::column().width(libgui::fixed(650.0f)).height(grow()), Frame::none());
                    const ab::OpenRequest r = assets.draw(ui, env);
                    if (r.kind != ab::OpenKind::None) opened = r.kind;
                }
            }
            ui.end_frame();
        }
    }
    // A press and release at (x, y), a frame each.
    void click(float x, float y) {
        ui.pointer_moved(x, y);
        frame();
        ui.pointer_button(LIBGUI_BUTTON_PRIMARY, true);
        frame();
        ui.pointer_button(LIBGUI_BUTTON_PRIMARY, false);
        frame(2);
    }
    // A right press and release at (x, y).
    void rightClick(float x, float y) {
        ui.pointer_moved(x, y);
        frame();
        ui.pointer_button(LIBGUI_BUTTON_SECONDARY, true);
        frame();
        ui.pointer_button(LIBGUI_BUTTON_SECONDARY, false);
        frame(2);
    }
    // Press at a, move to b in steps, release.
    void drag(float ax, float ay, float bx, float by, int steps = 8) {
        ui.pointer_moved(ax, ay);
        frame();
        ui.pointer_button(LIBGUI_BUTTON_PRIMARY, true);
        frame();
        for (int i = 1; i <= steps; ++i) {
            ui.pointer_moved(ax + (bx - ax) * i / steps, ay + (by - ay) * i / steps);
            frame();
        }
        ui.pointer_button(LIBGUI_BUTTON_PRIMARY, false);
        frame(2);
    }
    bool file(const std::string& name, LibguiRect& r) const {
        const auto it = assets.rowRects().find(name);
        if (it == assets.rowRects().end()) return false;
        r = it->second;
        return true;
    }
    bool row(flecs::entity e, LibguiRect& r) const {
        const auto it = hierarchy.rowRects().find(e.id());
        if (it == hierarchy.rowRects().end()) return false;
        r = it->second;
        return true;
    }
};


void setHome(const char* var, const std::string& value) {
#if defined(_WIN32)
    _putenv_s(var, value.c_str());
#else
    if (value.empty()) unsetenv(var);
    else setenv(var, value.c_str(), 1);
#endif
}

// The project hub, alone in a 1000 x 700 window, under a HOME of its own.
struct Hub {
    libgui::Ui ui{s_robotoRegularTtf, sizeof(s_robotoRegularTtf)};
    edlg::ProjectHubView view;
    fs::path picked;
    void frame(int n = 1) {
        using libgui::grow; using libgui::Frame; using libgui::Layout;
        for (int i = 0; i < n; ++i) {
            ui.begin_frame(1000, 700, 1.0f, 1.0f / 60.0f);
            {
                auto _r = ui.container(libgui::id("root"), Layout::column().width(grow()).height(grow()), Frame::none());
                const fs::path p = view.draw(ui);
                if (!p.empty()) picked = p;
            }
            ui.end_frame();
        }
    }
    void click(const char* key, int clicks = 1) {
        LibguiRect r{};
        frame();
        if (!view.rect(key, r)) { std::printf("  (no rect for %s)\n", key); return; }
        ui.pointer_moved(r.x + r.w * 0.5f, r.y + r.h * 0.5f);
        frame();
        for (int i = 0; i < clicks; ++i) {
            ui.pointer_button(LIBGUI_BUTTON_PRIMARY, true);
            frame();
            ui.pointer_button(LIBGUI_BUTTON_PRIMARY, false);
            frame();
        }
        frame();
    }
    void type(const char* key, const char* text) {
        click(key);
        ui.text(text);
        frame(2);
    }
};

float cx(const LibguiRect& r) { return r.x + r.w * 0.5f; }
float cy(const LibguiRect& r) { return r.y + r.h * 0.5f; }

// A kit's tuning panel, as a kit writes it: the engineUi* facade only.
struct TunerPlugin : IEnginePlugin {
    float speed = 2.0f;
    bool enabled = false;
    int resets = 0;
    const char* name() const override { return "Tuner"; }
    const char* version() const override { return "1.0"; }
    void onAttach(RuntimeContext&) override {}
    void onDetach() override {}
    void onSimulationStart(flecs::world&) override {}
    void onSimulationStop() override {}
    void onEditorUI() override {
        engineUiText("speed %.2f", speed);
        if (engineUiButton("Reset")) { ++resets; speed = 2.0f; }
        engineUiSliderFloat("Speed", &speed, 0.0f, 10.0f);
        engineUiCheckbox("Enabled", &enabled);
        engineUiSeparator();
    }
};

// One plugin's window alone in an 800 x 600 window.
struct PluginWin {
    libgui::Ui ui{s_robotoRegularTtf, sizeof(s_robotoRegularTtf)};
    IEnginePlugin* plugin = nullptr;
    void frame(int n = 1) {
        using libgui::grow; using libgui::Frame; using libgui::Layout;
        for (int i = 0; i < n; ++i) {
            ui.begin_frame(800, 600, 1.0f, 1.0f / 60.0f);
            {
                auto _r = ui.container(libgui::id("root"), Layout::column().width(grow()).height(grow()), Frame::none());
                edlg::drawPluginWindow(ui, "Tuner", plugin, false);
            }
            ui.end_frame();
        }
    }
    bool rect(const char* label, LibguiRect& r) {
        const auto it = edlg::pluginui::ids().find(label);
        return it != edlg::pluginui::ids().end() && libgui_rect_of(ui.raw(), it->second, &r) && r.w > 0;
    }
    void clickAt(float x, float y) {
        ui.pointer_moved(x, y);
        frame();
        ui.pointer_button(LIBGUI_BUTTON_PRIMARY, true);
        frame();
        ui.pointer_button(LIBGUI_BUTTON_PRIMARY, false);
        frame(2);
    }
};

}  // namespace

int main() {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    std::printf("editor_libgui_panels_test: Hierarchy, Inspector and Assets on libgui, headless\n");

    const fs::path root = fs::temp_directory_path() / "engine_editor_libgui_panels_test";
    fs::remove_all(root);
    std::string error;
    if (!project::create(root, "Panels", "basic3d", error)) {
        std::printf("  FAIL  the project could not be made: %s\n", error.c_str());
        return 1;
    }
    EngineRuntime rt;
    EngineConfig cfg;
    cfg.projectRoot = root;
    cfg.defaultScene = false;
    CHECK(rt.init(cfg, std::make_unique<HeadlessPlatform>()) && rt.hasProject(), "the project opens headless");
    {
        EditorSession s(rt, nullptr);
        s.setRegistry(&rt.assetLib());
        s.setProjectRoot(rt.project().projectRoot);
        s.init();
        s.setProject(rt.project());
        flecs::world& ecs = rt.ctx().ecs;
        EditorState& ed = s.editor();

        Panels p(s);
        CHECK(p.ui.valid(), "a libgui Ui with no window");
        p.frame(3);

        std::printf("\n-- Hierarchy --\n");
        int roots = 0, listed = 0;
        hier::forEachRoot(ecs, [&](flecs::entity e) {
            ++roots;
            LibguiRect r{};
            if (p.row(e, r) && r.w > 0 && r.h > 0) ++listed;
        });
        CHECK(roots >= 2 && listed == roots, "every root entity is a row (%d of %d)", listed, roots);

        // Two of the template's roots: the first to move under the second.
        flecs::entity a, b;
        hier::forEachRoot(ecs, [&](flecs::entity e) {
            if (!a) a = e;
            else if (!b) b = e;
        });
        LibguiRect ra{}, rb{};
        p.row(a, ra);
        p.click(cx(ra), cy(ra));
        CHECK(ed.selected == a, "a click selects the row (%s)", hier::label(a).c_str());
        p.row(b, rb);
        p.rightClick(cx(rb), cy(rb));
        CHECK(libgui_any_popup_open(p.ui.raw()), "a right-click on a row opens its menu");
        libgui_close_popups(p.ui.raw());
        p.frame(2);
        // A quick click: press and release reach libgui in the same frame.
        p.ui.pointer_moved(cx(rb), cy(rb));
        p.frame();
        p.ui.pointer_button(LIBGUI_BUTTON_SECONDARY, true);
        p.ui.pointer_button(LIBGUI_BUTTON_SECONDARY, false);
        p.frame(2);
        CHECK(libgui_any_popup_open(p.ui.raw()), "a quick right-click on a row opens its menu");
        libgui_close_popups(p.ui.raw());
        p.frame(2);
        {
            const LibguiRect bl = p.hierarchy.belowRect();
            p.rightClick(cx(bl), bl.y + std::min(30.0f, bl.h * 0.5f));
            CHECK(libgui_any_popup_open(p.ui.raw()), "a right-click below the rows opens the add menu");
            libgui_close_popups(p.ui.raw());
            p.frame(2);
        }

        p.row(a, ra);
        p.row(b, rb);
        p.drag(cx(ra), cy(ra), cx(rb), cy(rb));
        CHECK(a.target(flecs::ChildOf) == b, "a row dragged onto another becomes its child");

        p.frame();
        p.row(a, ra);
        const LibguiRect below = p.hierarchy.belowRect();
        p.drag(cx(ra), cy(ra), cx(below), below.y + std::min(40.0f, below.h * 0.5f));
        CHECK(!a.target(flecs::ChildOf), "and dragged below the rows, back to the root");

        const std::string name = a.get<Name>().value;
        ed.selected = a;
        {
            EngineContext ctx = s.buildCtx();
            p.hierarchy.deleteSelected(ctx);
        }
        CHECK(!a.is_alive(), "Delete removes the selection");
        s.runCommand(cmd::Undo);
        flecs::entity back;
        ecs.each([&](flecs::entity e, const Name& n) { if (n.value == name) back = e; });
        CHECK(back && back.is_alive(), "and Undo brings it back (%s)", name.c_str());

        {
            // On a Mac, Ctrl+click is the right click; elsewhere it stays itself.
            auto ev = [](bool down, bool ctrl) {
                uiin::Event e; e.kind = uiin::EventKind::PointerButton; e.button = uiin::PointerButton::Primary;
                e.pressed = down; e.mods.ctrl = ctrl; return e;
            };
            bool held = false;
            std::vector<uiin::Event> press{ev(true, true)}, release{ev(false, false)}, plain{ev(true, false)};
            edlg::ctrlClickIsRightClick(press, uiin::KeyboardConvention::Apple, held);
            edlg::ctrlClickIsRightClick(release, uiin::KeyboardConvention::Apple, held);
            edlg::ctrlClickIsRightClick(plain, uiin::KeyboardConvention::Apple, held);
            CHECK(press[0].button == uiin::PointerButton::Secondary && release[0].button == uiin::PointerButton::Secondary &&
                      plain[0].button == uiin::PointerButton::Primary && !held,
                  "on a Mac, Ctrl+click is a right click, press and release (a plain click is not)");
            std::vector<uiin::Event> pc{ev(true, true)};
            edlg::ctrlClickIsRightClick(pc, uiin::KeyboardConvention::Pc, held);
            CHECK(pc[0].button == uiin::PointerButton::Primary, "and elsewhere Ctrl+click stays a click");
        }

        {
            // A torn-off panel's tab bar is its title bar (tool_window_chrome.h):
            // its empty part dragged moves the window, double-clicked zooms it;
            // a tab dragged is the dock's; the close button's end is not bar.
            using Act = edlg::BarGesture::Act;
            auto btn = [](float x, float y, bool down) {
                uiin::Event e; e.kind = uiin::EventKind::PointerButton; e.button = uiin::PointerButton::Primary;
                e.pressed = down; e.x = x; e.y = y; return e;
            };
            auto move = [](float x, float y) { uiin::Event e; e.kind = uiin::EventKind::PointerMoved; e.x = x; e.y = y; return e; };
            const float bar = 28, end = 372;
            edlg::BarGesture g;
            CHECK(g.take({btn(200, 10, true)}, bar, end, false, 1.0) == Act::None, "a press on the bar is not yet a move");
            CHECK(g.take({move(204, 12)}, bar, end, false, 1.05) == Act::None, "nor a few points of it");
            CHECK(g.take({move(215, 14)}, bar, end, false, 1.1) == Act::MoveWindow, "dragged on, it moves the window");
            CHECK(g.take({move(240, 14), btn(240, 14, false)}, bar, end, false, 1.2) == Act::None, "once per press");
            edlg::BarGesture t;
            t.take({btn(40, 10, true)}, bar, end, false, 2.0);
            CHECK(t.take({move(60, 12)}, bar, end, true, 2.1) == Act::None,
                  "a tab dragged is the dock's (it moves and docks the window itself)");
            edlg::BarGesture z;
            z.take({btn(200, 10, true), btn(200, 10, false)}, bar, end, false, 3.0);
            CHECK(z.take({btn(201, 11, true)}, bar, end, false, 3.2) == Act::Zoom, "a double-click zooms");
            edlg::BarGesture slow;
            slow.take({btn(200, 10, true), btn(200, 10, false)}, bar, end, false, 4.0);
            CHECK(slow.take({btn(200, 10, true)}, bar, end, false, 4.6) == Act::None, "two slow clicks do not");
            edlg::BarGesture off;
            off.take({btn(380, 10, true)}, bar, end, false, 5.0);
            CHECK(off.take({move(400, 30)}, bar, end, false, 5.1) == Act::None, "the close button's end is not bar");
            off.take({btn(380, 10, false), btn(200, 60, true)}, bar, end, false, 5.2);
            CHECK(off.take({move(230, 80)}, bar, end, false, 5.3) == Act::None, "nor is the panel below the bar");
        }

        std::printf("\n-- Inspector --\n");
        flecs::entity t;
        ecs.each([&](flecs::entity e, const Transform&) { if (!t && e.has<Name>()) t = e; });
        ed.selected = t;
        p.frame(3);
        LibguiRect rx{};
        CHECK(p.inspector.fieldRect("Transform.Position.X", rx) && rx.w > 0, "the selection's Transform is shown");
        const float x0 = t.get<Transform>().position.x;
        const int steps0 = ed.undoStack.stepsDone();
        p.drag(cx(rx), cy(rx), cx(rx) + 40.0f, cy(rx));
        const float x1 = t.get<Transform>().position.x;
        CHECK(std::fabs(x1 - x0 - 2.0f) < 0.01f, "dragging Position X 40 px moves it 2 m (%g -> %g)", x0, x1);
        CHECK(ed.undoStack.stepsDone() == steps0 + 1, "as one undo step (%d)", ed.undoStack.stepsDone() - steps0);
        s.runCommand(cmd::Undo);
        CHECK(t.get<Transform>().position.x == x0, "which puts it back exactly");
        s.runCommand(cmd::Redo);
        CHECK(std::fabs(t.get<Transform>().position.x - x1) < 1e-6f, "and Redo moves it again");

        // A light: its Intensity slider jumps to the click, so the undo step
        // must start from before the jump.
        flecs::entity l;
        ecs.each([&](flecs::entity e, const Light&) { if (!l) l = e; });
        CHECK(l, "the template has a light");
        if (l) {
            ed.selected = l;
            p.frame(3);
            LibguiRect rs{};
            CHECK(p.inspector.fieldRect("Light.Intensity", rs) && rs.w > 0, "its Intensity slider is shown");
            const float i0 = l.get<Light>().intensity;
            const int n0 = ed.undoStack.stepsDone();
            p.click(rs.x + rs.w * 0.9f, cy(rs));
            const float i1 = l.get<Light>().intensity;
            CHECK(i1 != i0 && ed.undoStack.stepsDone() == n0 + 1,
                  "a click on the slider sets it (%g -> %g), one step", i0, i1);
            s.runCommand(cmd::Undo);
            CHECK(l.get<Light>().intensity == i0, "and Undo returns to before the click");

            // A step at once: the shadows checkbox through the same helper.
            edlg::InspectorEdits edits;
            EngineContext ctx = s.buildCtx();
            const bool sh0 = l.get<Light>().castShadows;
            edits.beginFrame();
            edits.step(ctx, l, "light", "Toggle shadows", sh0, [](bool& v) { v = !v; },
                       [&](const bool& v) { l.get_mut<Light>().castShadows = v; });
            edits.endFrame(ctx);
            CHECK(l.get<Light>().castShadows != sh0 && ed.undoStack.stepsDone() == n0 + 1, "a toggle is one step");
            s.runCommand(cmd::Undo);
            CHECK(l.get<Light>().castShadows == sh0, "and undoes");
        }

        // A drag in progress when the selection changes ends there, with its step.
        ed.selected = t;
        p.frame(2);
        p.inspector.fieldRect("Transform.Position.Y", rx);
        const int n1 = ed.undoStack.stepsDone();
        p.ui.pointer_moved(cx(rx), cy(rx));
        p.frame();
        p.ui.pointer_button(LIBGUI_BUTTON_PRIMARY, true);
        p.frame();
        p.ui.pointer_moved(cx(rx) + 20.0f, cy(rx));
        p.frame();
        ed.selected = flecs::entity{};
        p.frame();
        p.ui.pointer_button(LIBGUI_BUTTON_PRIMARY, false);
        p.frame(2);
        CHECK(ed.undoStack.stepsDone() == n1 + 1, "a drag cut short by a new selection is still one step");

        std::printf("\n-- Assets --\n");
        const fs::path lua = rt.project().assetsRoot / "spin.lua";
        { std::ofstream(lua) << "-- spins\n"; }
        p.env.projectRoot = rt.project().projectRoot;
        p.env.assetsRoot = rt.project().assetsRoot;
        p.env.registry = &rt.assetLib();
        p.env.windowW = 1700;
        p.env.windowH = 800;
        p.frame(3);
        LibguiRect rf{};
        CHECK(p.file("spin.lua", rf) && rf.w > 0, "the project's files are listed (spin.lua)");
        p.rightClick(cx(rf), cy(rf));
        CHECK(libgui_any_popup_open(p.ui.raw()), "a right-click on a file opens its menu");
        libgui_close_popups(p.ui.raw());
        p.frame(2);
        {
            const LibguiRect bg = p.assets.backgroundRect();
            CHECK(bg.w > 0 && bg.h > 0, "the space below the files is there to right-click");
            p.rightClick(cx(bg), bg.y + std::min(20.0f, bg.h * 0.5f));
            CHECK(libgui_any_popup_open(p.ui.raw()), "a right-click below the files opens the folder's menu");
            libgui_close_popups(p.ui.raw());
            p.frame(2);
        }

        // A .lua onto the Script slot.
        t.set<ScriptComponent>({});
        ed.selected = t;
        p.frame(3);
        LibguiRect rd{};
        CHECK(p.inspector.fieldRect("Script.Drop", rd) && rd.w > 0, "the selection's Script slot is shown");
        const int n2 = ed.undoStack.stepsDone();
        p.file("spin.lua", rf);
        p.drag(cx(rf), cy(rf), cx(rd), cy(rd), 12);
        CHECK(t.get<ScriptComponent>().scriptPath == "assets/spin.lua", "a .lua dropped on it is the script (%s)",
              t.get<ScriptComponent>().scriptPath.c_str());
        CHECK(ed.undoStack.stepsDone() == n2 + 1, "as one undo step");
        s.runCommand(cmd::Undo);
        CHECK(t.get<ScriptComponent>().scriptPath.empty(), "which undoes");

        // A file onto the Animation slot: no skeleton here, so the path only.
        t.set<Animator>({});
        p.frame(3);
        CHECK(p.inspector.fieldRect("Animation.Drop", rd) && rd.w > 0, "the Animation clip slot is shown");
        const int n3 = ed.undoStack.stepsDone();
        p.file("spin.lua", rf);
        p.drag(cx(rf), cy(rf), cx(rd), cy(rd), 12);
        CHECK(t.get<Animator>().clipPath == lua.string(), "a file dropped on it is the clip asset");
        CHECK(ed.undoStack.stepsDone() == n3 + 1, "as one undo step");
        s.runCommand(cmd::Undo);
        CHECK(t.get<Animator>().clipPath.empty(), "which undoes");

        // Navigation: the inspector's Bake bakes the static bodies into it.
        {
            RigidBody ground;
            ground.bodyType = PhysicsBodyType::Static;
            ground.fitToMesh = false;
            ground.halfExtent = {5, 0.25f, 5};
            const flecs::entity floor = ecs.entity().set<Name>({"Floor"}).set<Transform>({}).set<RigidBody>(ground);
            const flecs::entity nav = ecs.entity().set<Name>({"Navigation"}).set<Transform>({}).set<NavMesh>({});
            ed.selected = nav;
            p.frame(3);
            LibguiRect rb{};
            CHECK(p.inspector.fieldRect("Navigation.Bake", rb) && rb.w > 0, "a NavMesh's Bake button is shown");
            const int n4 = ed.undoStack.stepsDone();
            p.click(cx(rb), cy(rb));
            p.frame(2);
            CHECK(!nav.get<NavMesh>().mesh.empty() && nav.get<NavMesh>().polygons > 0 && ed.undoStack.stepsDone() == n4 + 1,
                  "Bake: a mesh of %d polygons, one undo step", nav.get<NavMesh>().polygons);
            s.runCommand(cmd::Undo);
            CHECK(nav.get<NavMesh>().mesh.empty(), "which undoes");
            nav.destruct();
            floor.destruct();
            ed.selected = t;
        }

        // A field naming another entity: a hierarchy row dropped on it.
        {
            EngWorld* kit = engInternalAcquireKitWorld(&rt, ecs);
            const EngFieldDesc fields[] = {{"door", ENG_FIELD_ENTITY, 0, 1, 0}};
            EngComponentDesc d = ENG_INIT(EngComponentDesc);
            d.name = "test.Key"; d.size = 8; d.align = 8; d.fields = fields; d.field_count = 1;
            EngComponent c = 0;
            CHECK(engRegisterComponent(kit, &d, &c) == ENG_OK, "a kit's component with an entity field");
            const flecs::entity_t keyId = engInternalComponentId(kit, c);
            flecs::entity door;
            hier::forEachRoot(ecs, [&](flecs::entity e) { if (!door && e != t) door = e; });
            t.remove<ScriptComponent>();   // the sections above: the slot on screen
            t.remove<Animator>();
            ecs_add_id(ecs.c_ptr(), t.id(), keyId);
            ed.selected = t;
            p.frame(3);
            LibguiRect rl{}, rr{};
            CHECK(p.inspector.fieldRect("test.Key.door.Link", rl) && rl.w > 0, "its link slot is shown");
            const int n4 = ed.undoStack.stepsDone();
            CHECK(p.row(door, rr), "the door's row is listed");
            p.drag(cx(rr), cy(rr), cx(rl), cy(rl), 12);
            uint64_t v = 0;
            std::memcpy(&v, ecs_get_id(ecs.c_ptr(), t.id(), keyId), 8);
            CHECK(v == door.id() && ed.selected == t, "a row dropped on it names that entity (%s)", hier::label(door).c_str());
            CHECK(ed.undoStack.stepsDone() == n4 + 1, "as one undo step");
            s.runCommand(cmd::Undo);
            std::memcpy(&v, ecs_get_id(ecs.c_ptr(), t.id(), keyId), 8);
            CHECK(v == 0, "which undoes");
            s.runCommand(cmd::Redo);
            std::memcpy(&v, ecs_get_id(ecs.c_ptr(), t.id(), keyId), 8);
            CHECK(v == door.id(), "and redoes");
            ecs_remove_id(ecs.c_ptr(), t.id(), keyId);
            engInternalReleaseKitWorld(kit);
        }

        // A double-click on a script asks the editor to show it.
        p.file("spin.lua", rf);
        p.ui.pointer_moved(cx(rf), cy(rf));
        p.frame();
        for (int i = 0; i < 2; ++i) {
            p.ui.pointer_button(LIBGUI_BUTTON_PRIMARY, true);
            p.frame();
            p.ui.pointer_button(LIBGUI_BUTTON_PRIMARY, false);
            p.frame();
        }
        CHECK(p.opened == ab::OpenKind::ViewText, "a double-click on a script asks to view it");
        CHECK(!p.ui.poisoned(), "libgui reported no misuse");

        // Build Game (WO-131): the platforms come from the real engine_build
        // beside this test; Build runs a stub tool that prints and hangs, the
        // window keeps drawing, and Stop ends it.
        // The menus as Windows and Linux draw them (editor/libgui/menu_bar_view.h):
        // File opened by a click on its title, its WIP rows (New Scene, Open
        // Scene...) drawn as pills beside working rows, and Edit's too.
        std::printf("\n-- Menus --\n");
        {
            libgui::Ui ui{s_robotoRegularTtf, sizeof(s_robotoRegularTtf)};
            shortcuts::ShortcutMap keys(uiin::KeyboardConvention::Pc);
            shortcuts::defineEditorCommands(keys);
            edmenu::MenuState st;
            st.hasSelection = true;
            const std::vector<platwin::Menu> menus = edmenu::editorMenus(st, keys);
            std::string chosen;
            auto frame = [&](int n = 1) {
                for (int i = 0; i < n; ++i) {
                    ui.begin_frame(1000, 700, 1.0f, 1.0f / 60.0f);
                    {
                        auto _r = ui.container(libgui::id("root"),
                                               libgui::Layout::column().width(libgui::grow()).height(libgui::grow()),
                                               libgui::Frame::none());
                        auto _b = ui.container(libgui::id("bar"), libgui::Layout::row().width(libgui::grow()),
                                               libgui::Frame::none());
                        if (const std::string c = edlg::drawMenus(ui, menus); !c.empty()) chosen = c;
                    }
                    ui.end_frame();
                }
            };
            frame(2);
            // "File" is the bar's first title, at its leading edge.
            ui.pointer_moved(12.0f, 10.0f);
            frame();
            ui.pointer_button(LIBGUI_BUTTON_PRIMARY, true);
            frame();
            ui.pointer_button(LIBGUI_BUTTON_PRIMARY, false);
            frame(3);
            CHECK(libgui_any_popup_open(ui.raw()), "a click on File opens it");
            // Down the open menu: over its rows, WIP ones first (New Scene is the top row).
            for (float y = 30.0f; y < 300.0f; y += 12.0f) { ui.pointer_moved(60.0f, y); frame(); }
            CHECK(chosen.empty(), "hovering the open menu chooses nothing");
            CHECK(!ui.poisoned(), "File, with its WIP rows, drawn open: libgui reported no misuse");
        }

        std::printf("\n-- Build Game --\n");
        {
            libgui::Ui ui{s_robotoRegularTtf, sizeof(s_robotoRegularTtf)};
            edlg::BuildView bv;
            edlg::ToolContext tc;
            tc.runtime = &rt;
            tc.session = &s;
            auto frame = [&](int n = 1) {
                for (int i = 0; i < n; ++i) {
                    bv.tick();
                    ui.begin_frame(1000, 700, 1.0f, 1.0f / 60.0f);
                    {
                        auto _r = ui.container(libgui::id("root"),
                                               libgui::Layout::column().width(libgui::grow()).height(libgui::grow()),
                                               libgui::Frame::none());
                        bv.draw(ui, tc);
                    }
                    ui.end_frame();
                }
            };
            auto clickKey = [&](const char* key) {
                LibguiRect r{};
                frame();
                if (!bv.rect(key, r)) { std::printf("  (no rect for %s)\n", key); return false; }
                ui.pointer_moved(cx(r), cy(r));
                frame();
                ui.pointer_button(LIBGUI_BUTTON_PRIMARY, true);
                frame();
                ui.pointer_button(LIBGUI_BUTTON_PRIMARY, false);
                frame();
                return true;
            };
            frame(2);
#if defined(__APPLE__)
            const std::string host = "macos";
#elif defined(_WIN32)
            const std::string host = "windows";
#else
            const std::string host = "linux";
#endif
            CHECK(bv.targets().error.empty() && bv.targets().platforms.size() >= 3,
                  "engine_build --list-targets fills the platform list (%zu) %s",
                  bv.targets().platforms.size(), bv.targets().error.c_str());
            CHECK(bv.platform() == host, "this machine's platform is chosen (%s)", bv.platform().c_str());
            LibguiRect r{};
            CHECK(bv.rect("platform:" + host, r) && bv.rect("Build", r), "its radio and Build are drawn");
#if !defined(_WIN32)
            const fs::path stub = root.parent_path() / "engine_editor_libgui_build_stub.sh";
            { std::ofstream f(stub); f << "#!/bin/sh\necho '[engine_build] stub started'\nexec sleep 60\n"; }
            fs::permissions(stub, fs::perms::owner_all, fs::perm_options::add);
            bv.setTool(stub);
            CHECK(clickKey("Build") && bv.running(), "Build starts the tool as a child process");
            int frames = 0;
            for (int i = 0; i < 300 && bv.job().lines().empty(); ++i) {
                frame();
                ++frames;
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
            }
            CHECK(!bv.job().lines().empty() && bv.job().lines()[0].find("stub started") != std::string::npos,
                  "its output shows while it runs, the window drawing meanwhile (%d frames)", frames);
            CHECK(bv.running() && bv.rect("Stop", r), "a running build shows Stop");
            clickKey("Stop");
            for (int i = 0; i < 600 && bv.running(); ++i) {
                frame();
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
            }
            CHECK(!bv.running() && bv.job().outcome().state == buildwin::State::Stopped,
                  "Stop ends it (%s)", buildwin::stateName(bv.job().outcome().state));
            frame(2);
            CHECK(bv.rect("Build", r), "and Build is back");
            fs::remove(stub);
#endif
            CHECK(!ui.poisoned(), "libgui reported no misuse in Build Game");
        }
        s.shutdown();
    }
    rt.shutdown();
    fs::remove_all(root);

    // The project hub: make a project from a template, find it listed, open it.
    {
        const fs::path home = fs::temp_directory_path() / "engine_editor_libgui_hub_home";
        fs::remove_all(home);
        fs::create_directories(home);
#if defined(_WIN32)
        const char* kHomeVar = "USERPROFILE";
#else
        const char* kHomeVar = "HOME";
#endif
        const char* oldHome = std::getenv(kHomeVar);
        const std::string savedHome = oldHome ? oldHome : "";
        setHome(kHomeVar, home.string());
        {
            Hub h;
            h.frame(2);
            h.click("New Project");
            h.type("Name", "HubGame");
            h.click("Create");
            const fs::path made = home / "Projects" / "HubGame";
            CHECK(h.picked == made, "New Project, a name and Create make the project and pick it");
            CHECK(project::isProject(made), "the project is on disk");
            bool listed = false;
            for (const auto& kp : project::KnownProjects::load()) listed |= kp.path == made;
            CHECK(listed, "and is a known project");
            CHECK(!h.ui.poisoned(), "libgui reported no misuse in the hub");
        }
        {
            Hub h;
            h.frame(2);
            LibguiRect r{};
            CHECK(h.view.rect("project:HubGame", r), "a new hub lists it");
            h.type("path", (home / "nowhere").string().c_str());
            h.click("Open path");
            CHECK(h.picked.empty() && !h.view.error().empty(), "Open path on a folder with no project says so");
            h.click("project:HubGame", 2);
            CHECK(h.picked == home / "Projects" / "HubGame", "a double-click on a listed project opens it");
        }
        setHome(kHomeVar, savedHome);
        fs::remove_all(home);
    }

    std::printf("-- a plugin's own window: its onEditorUI on libgui --\n");
    {
        edlg::pluginui::installBackend();
        TunerPlugin tuner;
        PluginWin w;
        w.plugin = &tuner;
        w.frame(2);
        LibguiRect r{};
        CHECK(w.rect("Reset", r), "the kit's button is drawn");
        w.clickAt(cx(r), cy(r));
        CHECK(tuner.resets == 1, "and a click on it is the kit's (%d)", tuner.resets);
        CHECK(w.rect("Enabled", r), "its checkbox is drawn");
        w.clickAt(cx(r), cy(r));
        CHECK(tuner.enabled, "and a click ticks the kit's bool");
        CHECK(w.rect("Speed", r), "its slider is drawn");
        w.clickAt(r.x + r.w * 0.9f, cy(r));
        CHECK(tuner.speed > 2.5f, "and a click near its end moves the kit's float (%.2f)", tuner.speed);
        edlg::pluginui::ids().clear();
        CHECK(!engineUiButton("Outside") && edlg::pluginui::ids().empty(),
              "outside a plugin's window the facade draws nothing and answers false");
        w.plugin = nullptr;
        w.frame(2);
        CHECK(!w.rect("Reset", r), "a plugin no longer attached: its window says so, and draws none of its UI");
        engineUiSetBackend(nullptr);
    }

    if (g_failures) {
        std::printf("\neditor_libgui_panels_test: %d FAILURE(S)\n", g_failures);
        return 1;
    }
    std::printf("\neditor_libgui_panels_test: all passed\n");
    return 0;
}
