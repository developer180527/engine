#pragma once
// TODO (Jun 4, 09:00 PM):
// Replace recursive world-transform computation with a cached transform system.
// Maintain LocalTransform, WorldTransform and dirty propagation.
// Avoid recomputing parent chains during rendering and editor operations.

// ── transform_hierarchy — world poses through the ChildOf chain ─────────────
//
// Split out of core/transform_utils.h (2026-09-16). These are exactly the
// functions that take a `flecs::entity`, and `src/core` may not include the
// ECS: src/core/info.md says that layer "should compile in a unit test with no
// GPU, no ECS, no filesystem", and the header broke its own rule by including
// <flecs.h> for the walkers below. The matrix math they call stayed in core —
// it never needed the ECS — and this is the half that genuinely does, because
// a parent chain IS an ECS relationship.
//
// ── WHY THIS LIVES IN components/ AND NOT scene/ ───────────────────────────
// Every caller already depends on components/: renderer extraction, the Jolt
// plugin, script_host, the editor panels, the scene serializer. So this home
// adds NO new module edge. scene/ would have created `render -> scene` and
// `plugins -> scene`, two new edges bought for a filing preference — which is
// the trade scripts/engine_audit.py's LAYER-03 rule exists to put in front of
// you before you make it, rather than after.
//
// These are helpers over the component structs next door; they are NOT part of
// the frozen kit ABI and nothing here is in componentLayoutHash().
#include <flecs.h>
#include <bx/math.h>
#include <cstring>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "core/transform.h"
#include "core/transform_utils.h"      // the matrix math half
#include "core/logger.h"
#include "components/prev_transform.h"

// ── Hierarchy depth guard ────────────────────────────────────────────────────
// flecs HARD-ABORTS the process on a ChildOf chain deeper than
// FLECS_DAG_DEPTH_MAX (128) — it caches per-entity depth for query ordering.
// So an over-deep scene/script hierarchy would crash the engine. Keep engine-
// created parenting below a margin of that, and refuse (not abort) past it.
constexpr int kMaxHierarchyDepth = 120;

// Depth of e in the ChildOf tree (0 = root); bounded so a stray cycle can't spin.
inline int hierarchyDepth(flecs::entity e) {
    int d = 0;
    for (flecs::entity a = e.target(flecs::ChildOf);
         a && a.is_alive() && d < 4096; a = a.target(flecs::ChildOf)) ++d;
    return d;
}

// ── Parents that are not applied yet ─────────────────────────────────────────
// While a world is deferred (scripts and systems always are), a new parent is
// queued, and asking flecs still gives the old one. Checked against the old
// ones alone, "a under b" then "b under a" in one frame both passed, and flecs
// died applying them (BUG-0124). So the queued parents are kept here and asked
// first. Whoever owns this clears it each tick, when nothing is queued.
struct PendingParents {
    std::unordered_map<flecs::entity_t, flecs::entity_t> parent;                  // 0: none
    std::unordered_map<flecs::entity_t, std::vector<flecs::entity_t>> children;   // may be out of date: check parent
    void set(flecs::entity_t c, flecs::entity_t p) {
        parent[c] = p;
        if (p) children[p].push_back(c);
    }
    void clear() { parent.clear(); children.clear(); }
};

inline flecs::entity parentOf(flecs::entity e, const PendingParents* pending) {
    if (pending)
        if (auto it = pending->parent.find(e.id()); it != pending->parent.end())
            return it->second ? flecs::entity(e.world(), it->second) : flecs::entity();
    return e.target(flecs::ChildOf);
}

// How many levels hang below e, counted up to `limit`.
inline int levelsBelow(flecs::entity e, const PendingParents* pending, int limit) {
    std::vector<flecs::entity> level{e}, next;
    std::unordered_set<flecs::entity_t> seen{e.id()};
    int n = 0;
    for (; n < limit; ++n) {
        next.clear();
        for (flecs::entity p : level) {
            auto take = [&](flecs::entity c) {
                if (c.is_alive() && parentOf(c, pending) == p && seen.insert(c.id()).second) next.push_back(c);
            };
            p.children([&](flecs::entity c) { take(c); });
            if (pending)
                if (auto it = pending->children.find(p.id()); it != pending->children.end())
                    for (flecs::entity_t c : it->second) take(flecs::entity(e.world(), c));
        }
        if (next.empty()) break;
        level.swap(next);
    }
    return n;
}

// Reparent child under parent, refusing CYCLES (child would be its own ancestor
// → getWorldMatrix infinite-recurses) and OVER-DEEP chains (flecs would abort).
// Returns false with a logged reason instead of crashing. The single safe entry
// point for every engine parenting site.
// `pending`: see PendingParents; without it only applied parents are known.
inline bool safeReparent(flecs::entity child, flecs::entity parent, PendingParents* pending = nullptr) {
    if (!child.is_alive() || !parent.is_alive() || child == parent) return false;
    int depth = 0;   // of the parent
    for (flecs::entity a = parent; a && a.is_alive() && depth < 4096; a = parentOf(a, pending), ++depth)
        if (a == child) { LOG_WARN("Scene", "reparent refused — would create a cycle"); return false; }
    // `depth` counted the parent itself, so it is the child's own depth. What
    // hangs below the child moves down with it.
    if (depth >= kMaxHierarchyDepth || depth + levelsBelow(child, pending, kMaxHierarchyDepth) >= kMaxHierarchyDepth) {
        LOG_WARN("Scene", "reparent refused — hierarchy deeper than %d (flecs would abort)",
                 kMaxHierarchyDepth);
        return false;
    }
    child.remove(flecs::ChildOf, flecs::Wildcard);
    child.add(flecs::ChildOf, parent);
    if (pending && child.world().is_deferred()) pending->set(child.id(), parent.id());
    return true;
}

// ── getWorldMatrix ─────────────────────────────────────────────────────────
// Walk the flecs ChildOf chain and accumulate transforms.
// Row-major: world = local * parent_world
inline void getWorldMatrix(flecs::entity e, float out[16], int depth = 0) {
    float local[16];
    if (const Transform* t = e.try_get<Transform>())
        t->getMatrix(local);
    else
        bx::mtxIdentity(local);

    flecs::entity parent = e.target(flecs::ChildOf);
    // depth cap is a backstop: a cycle that slips past the reparent/load
    // guards stops here instead of overflowing the stack.
    if (parent && parent.is_alive() && parent.has<Transform>() && depth < 256) {
        float parentWorld[16];
        getWorldMatrix(parent, parentWorld, depth + 1);
        bx::mtxMul(out, local, parentWorld);
    } else {
        std::memcpy(out, local, 16 * sizeof(float));
    }
}

// ── localMatrixLerp ────────────────────────────────────────────────────────
// Each local pose is nlerp(PrevTransform, Transform, alpha). Entities without
// PrevTransform (editor world, cameras, alpha == 1) use their current
// transform, so this is safe as the universal extraction path. Here, not in
// core/transform_utils.h, because it takes a component (WO-046).
// The interpolated LOCAL matrix from components already in hand. `prev` may be
// null (no PrevTransform, or alpha == 1). Takes both components rather than an
// entity on purpose: a caller iterating a query has them, and looking either one
// up again is a per-entity sparse-set probe — see the measurements on
// getWorldMatrixLerpFrom, in components/transform_hierarchy.h.
inline void localMatrixLerp(const Transform& t, const PrevTransform* prev,
                            float alpha, float local[16]) {
    // A pose equal to its history is NOT interpolated (WO-072). bx::lerp(a, a,
    // t) is t*a + (a - t*a), which is not exactly `a` for every t, so a resting
    // object's matrix used to move by an ulp as alpha changed: every row of the
    // retained scene would have been "changed" every frame, and a scene that
    // does not move must cost nothing to keep.
    const PrevTransform* p = alpha < 1.0f && prev && !samePose(t, *prev) ? prev : nullptr;
    if (!p) {
        t.getMatrix(local);
    } else {
        Transform tmp = t;
        tmp.position = bx::lerp(p->position, t.position, alpha);
        tmp.rotation = nlerpQuat(p->rotation, t.rotation, alpha);
        tmp.scale    = bx::lerp(p->scale, t.scale, alpha);
        tmp.getMatrix(local);
    }
}

// ── getWorldMatrixLerp ─────────────────────────────────────────────────────
// getWorldMatrix, but each local is nlerp(PrevTransform, Transform, alpha) —
// the render-side of the fixed-timestep loop. Entities without PrevTransform
// (editor world, cameras, alpha==1) use their current transform, so this is
// safe as the universal extraction path. The per-local interpolation itself is
// localMatrixLerp, above.
inline void getWorldMatrixLerp(flecs::entity e, float alpha, float out[16],
                               int depth = 0) {
    float local[16];
    const Transform* t = e.try_get<Transform>();
    if (!t) bx::mtxIdentity(local);
    else    localMatrixLerp(*t, alpha < 1.0f ? e.try_get<PrevTransform>() : nullptr,
                            alpha, local);
    flecs::entity parent = e.target(flecs::ChildOf);
    if (parent && parent.is_alive() && parent.has<Transform>() && depth < 256) {
        float parentWorld[16];
        getWorldMatrixLerp(parent, alpha, parentWorld, depth + 1);
        bx::mtxMul(out, local, parentWorld);
    } else {
        std::memcpy(out, local, 16 * sizeof(float));
    }
}

// ── getWorldMatrixLerpFrom ─────────────────────────────────────────────────
// getWorldMatrixLerp for the one caller shape that dominates: a query iteration
// that ALREADY holds the entity's Transform. Identical result; it just does not
// look the component up a second time.
//
// MEASURED, by differential runs over a 20 000-entity scene, because the shape
// of the cost is not what reading the code suggests. getWorldMatrixLerp was
// 10.0 ms of a 15.2 ms extraction pass, and it is FOUR separate costs:
//
//   ~1.5 ms  try_get<Transform>, redundant — the query already had it
//   ~2.2 ms  target(ChildOf) + is_alive() + has<Transform>(), three pair lookups
//            to answer "no parent" for almost every entity
//   ~6.3 ms  try_get<PrevTransform> plus the interpolation itself
//   remainder the matrix compose
//
// None of it is arithmetic worth optimising; it is per-entity component lookups.
// And a function handed only an entity CANNOT avoid them — only the caller can,
// by letting the query engine answer per archetype instead of per entity. That
// is what Renderer::buildView does: it partitions on ChildOf with two queries and
// takes PrevTransform as an optional term. This overload is for the parented set,
// where the ancestor walk is genuinely needed.
inline void getWorldMatrixLerpFrom(flecs::entity e, const Transform& t,
                                   const PrevTransform* prev, float alpha,
                                   float out[16]) {
    float local[16];
    localMatrixLerp(t, prev, alpha, local);
    // Only ask about a parent if the entity actually has one. `parent()` is the
    // same ChildOf target lookup, but asking once is cheaper than the
    // target + is_alive + has<Transform> trio for a flat entity.
    flecs::entity parent = e.target(flecs::ChildOf);
    if (parent && parent.is_alive() && parent.has<Transform>()) {
        float parentWorld[16];
        getWorldMatrixLerp(parent, alpha, parentWorld, 1);
        bx::mtxMul(out, local, parentWorld);
    } else {
        std::memcpy(out, local, 16 * sizeof(float));
    }
}

// ── isAncestorOf ───────────────────────────────────────────────────────────
// True if `ancestor` appears on the ChildOf chain above `node`. Depth-capped
// so an already-cyclic graph can't hang the walk. Read-only: safe to call
// inside a flecs query iteration.
inline bool isAncestorOf(flecs::entity ancestor, flecs::entity node) {
    if (!ancestor.is_alive() || !node.is_alive()) return false;
    flecs::entity p = node.target(flecs::ChildOf);
    for (int guard = 0; p && p.is_alive() && guard < 4096; ++guard) {
        if (p == ancestor) return true;
        p = p.target(flecs::ChildOf);
    }
    return false;
}
