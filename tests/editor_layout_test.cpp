// ── editor_layout_test — laying out a level, headless (WO-126) ──────────────
// editor/core/layout.h, as a front end uses it: the pointer's ray from a
// camera, what it picks (a mesh by its bounds, turned, scaled and parented; a
// marker by a small sphere; the ground when it meets nothing), where a thing
// rests on what was picked, grid snapping, and Duplicate: a tree copied as one
// undo step, and "in a row".
#include <cmath>
#include <cstdio>

#include <flecs.h>

#include "components/entity_id_util.h"
#include "components/mesh_renderer.h"
#include "components/name.h"
#include "core/transform.h"
#include "editor/core/layout.h"
#include "editor/editor_state.h"

static int g_failures = 0;
#define CHECK(cond, ...) do {                                          \
    if (!(cond)) { std::printf("  FAIL  " __VA_ARGS__);                \
                   std::printf("  (line %d)\n", __LINE__); ++g_failures; } \
    else { std::printf("  ok    " __VA_ARGS__); std::printf("\n"); }   \
} while (0)

namespace {

bool near(float a, float b, float eps = 1e-3f) { return std::fabs(a - b) <= eps; }
bool near(const bx::Vec3& a, float x, float y, float z, float eps = 1e-3f) {
    return near(a.x, x, eps) && near(a.y, y, eps) && near(a.z, z, eps);
}

// Mesh 1: a unit cube about its centre. Mesh 2: a 2 x 1 x 1 box standing on
// its origin (y 0..1), as a model exported on the ground is.
const lay::BoundsFn kBounds = [](MeshHandle h, bx::Vec3& lo, bx::Vec3& hi) {
    if (h.id == 1) { lo = {-0.5f, -0.5f, -0.5f}; hi = {0.5f, 0.5f, 0.5f}; return true; }
    if (h.id == 2) { lo = {-1.0f, 0.0f, -0.5f}; hi = {1.0f, 1.0f, 0.5f}; return true; }
    return false;
};

MeshHandle mesh(uint32_t id) { MeshHandle h; h.id = id; return h; }

flecs::entity make(flecs::world& w, const char* name, bx::Vec3 at, uint32_t meshId = 0) {
    flecs::entity e = w.entity().set<Name>({name}).set<Transform>(Transform{at, {0, 0, 0, 1}, {1, 1, 1}});
    if (meshId) e.set<MeshRenderer>({mesh(meshId)});
    ensureEntityId(e);
    return e;
}

// A 1280 x 720 view from (0, 3, 10), looking at the origin.
struct Cam {
    float view[16], proj[16];
    float w = 1280.0f, h = 720.0f;
    Cam() {
        bx::mtxLookAt(view, {0.0f, 3.0f, 10.0f}, {0.0f, 0.0f, 0.0f}, {0.0f, 1.0f, 0.0f}, bx::Handedness::Right);
        bx::mtxProj(proj, 60.0f, w / h, 0.1f, 1000.0f, false, bx::Handedness::Right);
    }
    // The ray through the point where `p` is drawn.
    lay::Ray at(const bx::Vec3& p) const {
        float vp[16];
        bx::mtxMul(vp, view, proj);
        const bx::Vec3 c = bx::mulH(p, vp);
        return lay::pointerRay(view, proj, w, h, (c.x * 0.5f + 0.5f) * w, (0.5f - c.y * 0.5f) * h);
    }
};

}  // namespace

int main() {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    std::printf("editor_layout_test\n");
    const Cam cam;

    std::printf("1. picking\n");
    {
        flecs::world w;
        const flecs::entity crate = make(w, "Crate", {0, 0, 0}, 1);
        const flecs::entity behind = make(w, "Behind", {0, -1, -4}, 1);   // where the ray goes on to
        lay::Hit h;
        const lay::Ray r = cam.at({0, 0, 0});
        CHECK(near(bx::length(r.d), 1.0f) && near(r.o, 0, 3, 10), "the ray starts at the eye, unit length");
        CHECK(lay::pick(w, r, kBounds, h) && h.e == crate, "the crate in front is picked, not the one behind");
        CHECK(near(h.normal, 0, 0, 1) && near(h.point.z, 0.5f), "on its front face (z 0.5), facing the camera");
        CHECK(lay::pick(w, r, kBounds, h, crate) && h.e == behind, "left out (being dragged): the one behind");

        // Turned a quarter about y and stretched 3 along its own x: its own x
        // now runs along the world's z, 1.5 each side of the middle.
        const flecs::entity beam = make(w, "Beam", {5, 0, 0}, 1);
        Transform& t = beam.get_mut<Transform>();
        t.rotation = bx::fromAxisAngle({0, 1, 0}, bx::kPiHalf);
        t.scale = {3, 1, 1};
        CHECK(lay::pick(w, cam.at({5, 0, 1.4f}), kBounds, h) && h.e == beam,
              "a turned, stretched mesh is picked where it is drawn, 1.4 m along its length");
        CHECK(!lay::pick(w, cam.at({6, 0, 1.0f}), kBounds, h) || h.e != beam, "and not beside it");

        const flecs::entity parent = make(w, "Parent", {-4, 0, 0});
        const flecs::entity child = make(w, "Child", {0, 2, 0}, 1);
        child.add(flecs::ChildOf, parent);
        CHECK(lay::pick(w, cam.at({-4, 2, 0}), kBounds, h) && h.e == child, "a child is picked where its parent puts it");
        CHECK(lay::pick(w, cam.at({-4, 0, 0}), kBounds, h) && h.e == parent,
              "an entity with no mesh (a marker) by a small sphere at its origin");

        const flecs::entity grid = w.entity().set<Name>({"Grid"}).set<Transform>({}).add<DemoGrid>()
                                       .set<MeshRenderer>({mesh(1)});
        (void)grid;
        CHECK(!lay::pick(w, cam.at({0, 0, 3}), kBounds, h), "empty space (the demo grid is never picked)");
        CHECK(lay::surface(w, cam.at({0, 0, 3}), kBounds, h) && !h.e && near(h.point, 0, 0, 3) &&
                  near(h.normal, 0, 1, 0),
              "and the surface there is the ground, facing up");
    }

    std::printf("2. resting on a surface\n");
    {
        const bx::Vec3 lo{-0.5f, -0.5f, -0.5f}, hi{0.5f, 0.5f, 0.5f};
        CHECK(near(lay::restOn({2, 0, 3}, {0, 1, 0}, lo, hi, {0, 0, 0, 1}, {1, 1, 1}), 2, 0.5f, 3),
              "a unit cube on the floor: its middle half a metre up");
        CHECK(near(lay::restOn({2, 0, 3}, {0, 1, 0}, lo, hi, bx::fromAxisAngle({0, 0, 1}, bx::kPiHalf), {4, 1, 1}),
                   2, 2.0f, 3),
              "stretched 4 along x and stood on end: two metres up");
        CHECK(near(lay::restOn({5, 1, 0}, {1, 0, 0}, lo, hi, {0, 0, 0, 1}, {1, 1, 1}), 5.5f, 1, 0),
              "against a wall facing +x: out from it by half its depth");
        CHECK(near(lay::snapToGrid({1.26f, 0.37f, -0.74f}, {0, 1, 0}, 0.5f), 1.5f, 0.37f, -0.5f),
              "the grid snaps across the surface, not off it");
        CHECK(near(lay::snapToGrid({1.26f, 0.37f, -0.74f}, {1, 0, 0}, 0.5f), 1.26f, 0.5f, -0.5f),
              "on a wall, its height and length");

        flecs::world w;
        const flecs::entity table = make(w, "Table", {0, 0, 0}, 1);
        const flecs::entity cup = make(w, "Cup", {6, 0, 0}, 2);
        lay::Hit h;
        CHECK(lay::pick(w, cam.at({0.1f, 0.5f, 0.1f}), kBounds, h, cup) && h.e == table && near(h.normal, 0, 1, 0),
              "dragging the cup over the table: its top");
        CHECK(near(lay::placeOn(cup, h, kBounds, 0.0f), h.point.x, 0.5f, h.point.z),
              "the cup's origin (its base) goes on the table top");
        CHECK(near(lay::placeOn(cup, h, kBounds, 0.5f), 0.0f, 0.5f, 0.0f), "on the grid: the nearest half metre");

        const flecs::entity shelf = make(w, "Shelf", {10, 0, 0});
        cup.add(flecs::ChildOf, shelf);
        CHECK(near(lay::placeOn(cup, h, kBounds, 0.5f), -10.0f, 0.5f, 0.0f), "under a parent: in the parent's space");
    }

    std::printf("3. names\n");
    {
        flecs::world w;
        make(w, "Crate", {0, 0, 0});
        CHECK(lay::uniqueName(w, "Barrel") == "Barrel", "a free name is kept");
        CHECK(lay::uniqueName(w, "Crate") == "Crate (2)", "a taken one is numbered");
        make(w, "Crate (2)", {0, 0, 0});
        CHECK(lay::uniqueName(w, "Crate (2)") == "Crate (3)", "a copy of a copy counts on, not \"Crate (2) (2)\"");
        w.entity("Lamp");
        CHECK(lay::uniqueName(w, "Lamp") == "Lamp (2)", "a flecs name counts as taken too");
    }

    std::printf("4. duplicate\n");
    {
        flecs::world w;
        EditorState ed;
        lay::DuplicateRow row;
        const flecs::entity door = make(w, "Door", {3, 0, 0});
        const flecs::entity frame = make(w, "Frame", {0, 1, 0}, 1);
        const flecs::entity panel = make(w, "Panel", {0, 0, 0.1f}, 1);
        frame.add(flecs::ChildOf, door);
        panel.add(flecs::ChildOf, frame);
        const int before = (int)w.count<Name>();

        CHECK(!lay::duplicateSelected(w, ed, row), "nothing selected: nothing");
        ed.selected = door;
        ed.simState = SimState::Playing;
        CHECK(!lay::duplicateSelected(w, ed, row), "while playing: nothing");
        ed.simState = SimState::Editing;

        const flecs::entity copy = lay::duplicateSelected(w, ed, row);
        CHECK(copy && copy != door && ed.selected == copy, "a copy, selected");
        CHECK((int)w.count<Name>() == before + 3, "of the whole tree (%d entities more)", (int)w.count<Name>() - before);
        CHECK(copy.get<Name>().value == "Door (2)" && near(copy.get<Transform>().position, 3, 0, 0),
              "named apart, in place");
        CHECK(EntitySerde::stableIdOf(copy) != EntitySerde::stableIdOf(door), "with an id of its own");
        flecs::entity cf, cp;
        copy.children([&](flecs::entity c) { cf = c; });
        if (cf) cf.children([&](flecs::entity c) { cp = c; });
        CHECK(cf && cf != frame && cf.get<Name>().value == "Frame" && cp && cp != panel &&
                  near(cp.get<Transform>().position, 0, 0, 0.1f),
              "its frame and panel copied under it, as they were");
        CHECK(frame.target(flecs::ChildOf) == door && panel.target(flecs::ChildOf) == frame,
              "the original is untouched");
        CHECK(ed.undoStack.undoDescription() == "Duplicate Door (2)", "one step (\"%s\")",
              ed.undoStack.undoDescription().c_str());
        ed.undoStack.undo(w);
        CHECK((int)w.count<Name>() == before && !copy.is_alive(), "undo removes the copy and all under it");
        ed.undoStack.redo(w);
        CHECK((int)w.count<Name>() == before + 3, "redo brings the tree back");
    }

    std::printf("5. in a row\n");
    {
        flecs::world w;
        EditorState ed;
        lay::DuplicateRow row;
        const flecs::entity post = make(w, "Post", {0, 0, 0}, 1);
        ed.selected = post;
        const flecs::entity b = lay::duplicateSelected(w, ed, row);
        b.get_mut<Transform>().position = {2, 0, 0};   // moved by the designer
        const flecs::entity c = lay::duplicateSelected(w, ed, row);
        CHECK(c && near(c.get<Transform>().position, 4, 0, 0), "moved 2 m, duplicated: the next 2 m on");
        const flecs::entity d = lay::duplicateSelected(w, ed, row);
        CHECK(d && near(d.get<Transform>().position, 6, 0, 0), "again: 2 m on again");
        d.get_mut<Transform>().position = {7, 0, 1};
        const flecs::entity e = lay::duplicateSelected(w, ed, row);
        CHECK(e && near(e.get<Transform>().position, 10, 0, 2),
              "the last one nudged 1 m: the step from the one before it (3, 0, 1) is the step");
        ed.selected = post;
        const flecs::entity f = lay::duplicateSelected(w, ed, row);
        CHECK(f && near(f.get<Transform>().position, 0, 0, 0), "another entity: in place again");
    }

    if (g_failures) {
        std::printf("\neditor_layout_test: %d FAILURE(S)\n", g_failures);
        return 1;
    }
    std::printf("\neditor_layout_test: all passed\n");
    return 0;
}
