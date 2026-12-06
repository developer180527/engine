#pragma once
// ── Bake Navigation, and the mesh shown (WO-125, WO-126) ────────────────────
// The editor bakes a scene's navigation mesh from its static bodies (what
// counts: runtime/nav_bake.h) and keeps it in the scene's NavMesh, on an
// entity named "Navigation", made by the first bake. It is saved, cooked and
// loaded with the scene, and a simulation starts with it (EngineRuntime::
// loadNavMesh). GUI-free: the session's command, the inspector's button and
// the tests call the same functions. The entity has a Transform, which does
// nothing for it, because a scene saves the entities with a name and one.
//
// A mesh is STALE when the static bodies or the agent changed since its bake
// (navbake::sourceHash): it is drawn in another colour, and the inspector says
// so. Nothing rebakes by itself: a bake can take a while for a large world.
#include "components/entity_id_util.h"
#include "components/name.h"
#include "components/nav_mesh.h"
#include "core/transform.h"
#include "editor/editor_state.h"
#include "editor/undo_stack.h"
#include "runtime/nav_bake.h"
#include "runtime/services/nav_service.h"
#include "scene/dynamic_schema.h"   // base64

#include <flecs.h>

#include <cstdint>
#include <string>
#include <vector>

namespace navt {

// The scene's navigation entity: the first with a NavMesh, or none.
inline flecs::entity find(flecs::world& w) {
    flecs::entity found;
    w.each([&](flecs::entity e, const NavMesh&) { if (!found) found = e; });
    return found;
}

// Bakes the scene's navigation mesh with its NavMesh's agent (the defaults
// for the first), into that NavMesh: one undo step, the entity selected. The
// first bake makes the entity. Empty, nothing changed, and the reason in
// `why`, when there is no static body or nothing walkable.
inline flecs::entity bake(flecs::world& w, EditorState& ed, const navbake::BoundsFn& bounds, std::string* why = nullptr) {
    flecs::entity e = find(w);
    NavMesh nm = e ? e.get<NavMesh>() : NavMesh{};
    const nlohmann::json before = e ? UndoStack::snapshotComponent(e, "navMesh") : nlohmann::json{};
    const nav::BuildConfig cfg = navbake::configOf(nm);
    nav::NavService baked;
    switch (navbake::bake(w, cfg, bounds, baked)) {
    case navbake::Result::Baked: break;
    case navbake::Result::NoGeometry: if (why) *why = "the scene has no static body to walk on"; return {};
    default: if (why) *why = "the bake made nothing walkable (the log says why)"; return {};
    }
    const std::vector<uint8_t> bytes = baked.save();
    nm.mesh = EntitySerde::dyn::base64(bytes.data(), bytes.size());
    nm.sourceHash = navbake::sourceHash(w, cfg);
    nm.polygons = baked.polygons();
    if (!e) {
        e = w.entity().set<Name>({"Navigation"}).set<Transform>({}).set<NavMesh>(nm);   // a scene keeps what has both
        ensureEntityId(e);
        ed.undoStack.pushEntityAdd(e, "Bake");
    } else {
        e.set<NavMesh>(nm);
        ed.undoStack.pushPropertyEdit(e, "navMesh", before, UndoStack::snapshotComponent(e, "navMesh"), "Bake Navigation");
    }
    ed.selected = e;
    ed.sceneDirty = true;
    return e;
}

// Whether `nm` is not what a bake of `w` now would make: never baked, or the
// static bodies or agent changed since.
inline bool stale(flecs::world& w, const NavMesh& nm) {
    return nm.mesh.empty() || navbake::sourceHash(w, navbake::configOf(nm)) != nm.sourceHash;
}

// A NavMesh's polygon edges as lines (xyz xyz), decoded once per bake (known
// by its hash, size and polygons, not by comparing the mesh each frame): what
// the Scene View draws. Empty for a mesh that is not one.
class Outline {
public:
    const std::vector<float>& of(const NavMesh& nm) {
        if (nm.sourceHash == m_hash && nm.mesh.size() == m_size && nm.polygons == m_polygons) return m_lines;
        m_hash = nm.sourceHash;
        m_size = nm.mesh.size();
        m_polygons = nm.polygons;
        m_lines.clear();
        std::vector<uint8_t> bytes;
        nav::NavService decoded;
        if (EntitySerde::dyn::unbase64(nm.mesh, bytes) && decoded.load(bytes.data(), bytes.size()))
            decoded.edges(m_lines);
        return m_lines;
    }
private:
    uint64_t m_hash = 0;
    size_t m_size = SIZE_MAX;
    int32_t m_polygons = -1;
    std::vector<float> m_lines;
};

}  // namespace navt
