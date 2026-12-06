// The transform gizmo without a UI (WO-105, editor/core/transform_gizmo.h):
// its handles picked and dragged from a camera, in local and world space, with
// snapping, on a parented entity, each drag one undo step, nothing while
// playing. The pointer is placed where the gizmo says a handle is grabbed and
// moved in the view's points, as a front end would.
#include "editor/core/session.h"
#include "editor/core/transform_gizmo.h"
#include "project/project_scaffold.h"
#include "render/view_math.h"
#include "runtime/platform/headless_platform.h"

#include <cmath>
#include <cstdio>
#include <filesystem>

namespace fs = std::filesystem;
namespace { int g_failures = 0; }

#define CHECK(cond, ...) do {                                                       \
    if (!(cond)) { std::printf("  FAIL  " __VA_ARGS__); std::printf("  (%s:%d)\n", __FILE__, __LINE__); ++g_failures; } \
    else { std::printf("  ok    " __VA_ARGS__); std::printf("\n"); }            \
} while (0)

namespace {

bool near(float a, float b, float eps = 1e-3f) { return std::fabs(a - b) <= eps; }

// A 1280 x 720 view from (0, 3, 10), looking at the origin.
struct Rig {
    EditorSession& s;
    tgz::Manipulator m;
    tgz::View v;
    tgz::Pointer p;

    explicit Rig(EditorSession& session) : s(session) {
        v.w = 1280.0f; v.h = 720.0f;
        bx::mtxLookAt(v.view, {0.0f, 3.0f, 10.0f}, {0.0f, 0.0f, 0.0f}, {0.0f, 1.0f, 0.0f}, viewmath::kHandedness);
        viewmath::perspective(v.proj, 60.0f, v.w / v.h, 0.1f, 1000.0f, false);
    }
    // One frame, in the order a front end runs it.
    void frame() {
        EngineContext ctx = s.buildCtx();
        tgz::Target t;
        if (!tgz::target(ctx, m.dragging(), t)) { m.end(); return; }
        m.update(ctx.gizmoState, v, p);
        tgz::write(ctx, t, m.dragging());
        p.pressed = false;
    }
    // Press on a handle, move by (dx, dy) in steps, let go.
    bool drag(tgz::Handle h, float dx, float dy, bool snap = false) {
        frame();
        float x, y;
        if (!m.grabPoint(s.gizmo().operation, h, x, y)) return false;
        p = {x, y, false, false, snap};
        frame();
        if (m.hovered() != h) return false;
        p.pressed = p.down = true;
        frame();
        if (!m.dragging()) return false;
        for (int i = 1; i <= 8; ++i) {
            p.x = x + dx * i / 8.0f;
            p.y = y + dy * i / 8.0f;
            frame();
        }
        p.down = false;
        frame();
        return !m.dragging();
    }
};

}  // namespace

int main() {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    std::printf("editor_gizmo_test: the transform gizmo, headless\n");

    const fs::path root = fs::temp_directory_path() / "engine_editor_gizmo_test";
    fs::remove_all(root);
    std::string error;
    if (!project::create(root, "Gizmo", "basic3d", error)) {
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
        GizmoState& g = s.gizmo();
        using tgz::Handle;

        flecs::entity box = ecs.entity("GizmoBox").set<Transform>({});
        ed.selected = box;
        Rig r(s);
        const auto pos = [&] { return box.get<Transform>().position; };

        // Translate.
        r.frame();
        CHECK(r.m.shown() && r.m.hovered() == Handle::None && !r.m.shapes().empty(),
              "the gizmo is drawn on the selection, nothing under a pointer elsewhere");
        size_t steps = ed.undoStack.stepsDone();
        CHECK(r.drag(Handle::X, 120.0f, 0.0f), "the X arrow is picked where it is drawn, and dragged");
        CHECK(pos().x > 0.5f && near(pos().y, 0.0f) && near(pos().z, 0.0f),
              "dragging it right moves the box along X only (x = %.3f)", pos().x);
        CHECK(ed.undoStack.stepsDone() == steps + 1, "as one undo step");
        s.runCommand(cmd::Undo);
        CHECK(near(pos().x, 0.0f), "which undoes to where it was");

        CHECK(r.drag(Handle::X, 97.0f, 0.0f, /*snap*/ true), "a snapped drag");
        const float sx = pos().x / g.snapMove;
        CHECK(pos().x > 0.0f && near(sx, std::round(sx)), "moves in whole steps of %.1f (x = %.3f)", g.snapMove, pos().x);
        box.set<Transform>({});

        CHECK(r.drag(Handle::ZX, 60.0f, 40.0f), "the ZX plane handle is picked and dragged");
        CHECK(near(pos().y, 0.0f) && (std::fabs(pos().x) > 0.1f || std::fabs(pos().z) > 0.1f),
              "and moves the box in that plane only (%.2f, %.2f, %.2f)", pos().x, pos().y, pos().z);
        box.set<Transform>({});

        // Local and world space, on a box turned 90 degrees about Y: its own X
        // is the world's -Z (or +Z).
        {
            Transform t;
            t.rotation = bx::fromAxisAngle({0.0f, 1.0f, 0.0f}, bx::kPiHalf);
            box.set<Transform>(t);
        }
        g.mode = GizmoSpace::Local;
        r.frame();   // the turned pose into the gizmo
        CHECK(r.drag(Handle::X, 0.0f, 80.0f) && near(pos().x, 0.0f) && std::fabs(pos().z) > 0.1f,
              "in local space its X arrow moves it along its own X, the world's Z (z = %.2f)", pos().z);
        box.set<Transform>(Transform{{0, 0, 0}, box.get<Transform>().rotation, {1, 1, 1}});
        g.mode = GizmoSpace::World;
        CHECK(r.drag(Handle::X, 120.0f, 0.0f) && pos().x > 0.5f && near(pos().z, 0.0f),
              "in world space the same arrow moves it along the world's X");
        box.set<Transform>({});

        // Rotate.
        g.operation = GizmoOp::Rotate;
        steps = ed.undoStack.stepsDone();
        CHECK(r.drag(Handle::Y, 60.0f, 30.0f), "the Y ring is picked where it is drawn, and turned");
        {
            const bx::Vec3 x = bx::mul(bx::Vec3{1.0f, 0.0f, 0.0f}, box.get<Transform>().rotation);
            CHECK(near(x.y, 0.0f) && !near(x.x, 1.0f), "it turns the box about Y only (X goes to %.2f, %.2f, %.2f)",
                  x.x, x.y, x.z);
            CHECK(near(bx::length(box.get<Transform>().position), 0.0f), "and does not move it");
        }
        CHECK(ed.undoStack.stepsDone() == steps + 1, "as one undo step");
        box.set<Transform>({});
        CHECK(r.drag(Handle::Y, 60.0f, 30.0f, /*snap*/ true), "a snapped turn");
        {
            const bx::Quaternion q = box.get<Transform>().rotation;
            const float deg = bx::toDeg(2.0f * std::acos(std::fmin(1.0f, std::fabs(q.w))));
            CHECK(deg > 1.0f && near(std::fmod(deg + 0.01f, g.snapAngle), 0.01f, 0.05f),
                  "turns in whole steps of %.0f degrees (%.2f)", g.snapAngle, deg);
        }
        box.set<Transform>({});

        // Scale.
        g.operation = GizmoOp::Scale;
        CHECK(r.drag(Handle::X, 60.0f, 0.0f), "the X scale handle is picked and dragged");
        {
            const bx::Vec3 sc = box.get<Transform>().scale;
            CHECK(sc.x > 1.2f && near(sc.y, 1.0f) && near(sc.z, 1.0f), "it scales X only (%.2f, %.2f, %.2f)", sc.x, sc.y, sc.z);
        }
        box.set<Transform>({});
        CHECK(r.drag(Handle::Uniform, 40.0f, -40.0f, /*snap*/ true), "the centre box scales all three");
        {
            const bx::Vec3 sc = box.get<Transform>().scale;
            CHECK(sc.x > 1.2f && near(sc.x, sc.y) && near(sc.y, sc.z) && near(sc.x * 10.0f, std::round(sc.x * 10.0f)),
                  "evenly, in steps of %.1f (%.2f)", g.snapScale, sc.x);
        }
        box.set<Transform>({});

        // A child: the gizmo sits on its world pose and edits its local one.
        g.operation = GizmoOp::Translate;
        flecs::entity parent = ecs.entity("GizmoParent").set<Transform>(Transform{{2.0f, 0.0f, 0.0f}, {0, 0, 0, 1}, {1, 1, 1}});
        flecs::entity child = ecs.entity("GizmoChild").set<Transform>({});
        child.add(flecs::ChildOf, parent);
        ed.selected = child;
        r.frame();
        CHECK(near(g.matrix[12], 2.0f), "on a child the gizmo sits at its world position");
        CHECK(r.drag(Handle::Y, 0.0f, -80.0f), "its Y arrow dragged");
        const Transform& ct = child.get<Transform>();
        CHECK(near(ct.position.x, 0.0f) && ct.position.y > 0.3f, "moves it up in its parent's space (local %.2f, %.2f)",
              ct.position.x, ct.position.y);

        // The play boundary.
        ed.selected = box;
        s.play();
        {
            EngineContext ctx = s.buildCtx();
            tgz::Target t;
            CHECK(!tgz::target(ctx, false, t), "nothing to manipulate while playing");
        }
        s.stop();
        s.shutdown();
    }
    rt.shutdown();
    fs::remove_all(root);

    if (g_failures) {
        std::printf("\neditor_gizmo_test: %d FAILURE(S)\n", g_failures);
        return 1;
    }
    std::printf("\neditor_gizmo_test: all passed\n");
    return 0;
}
