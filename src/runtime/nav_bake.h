#pragma once
// ── What a navigation bake reads, and the bake itself (WO-125) ──────────────
// One place for both callers: the runtime's engNavBuild (EngineRuntime::
// bakeNavMesh) and the editor's Bake Navigation (editor/core/nav_tools.h),
// which bakes a scene's mesh to keep it in the scene's NavMesh.
//
// What counts: each STATIC rigid body at the root, as physics makes it (a
// child has no body), but not a sensor, which nothing walks on or round. A box
// is itself; a sphere or capsule is the box around it in its own frame.
#include "components/mesh_renderer.h"
#include "components/nav_mesh.h"
#include "components/rigid_body.h"
#include "components/transform_hierarchy.h"
#include "runtime/services/nav_service.h"

#include <flecs.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <functional>
#include <vector>

namespace navbake {

// A mesh's local bounds by handle id; false for a mesh with none.
using BoundsFn = std::function<bool(uint32_t mesh, float lo[3], float hi[3])>;

// Sizes every body that fits its mesh (RigidBody::fitToMesh) from that mesh
// now, as physics does when it makes one. One entity, or (0) all of them.
// Returns how many changed.
inline uint32_t fitBodies(flecs::world& world, const BoundsFn& bounds, flecs::entity_t only = 0) {
    uint32_t changed = 0;
    if (!bounds) return 0;
    auto fit = [&](flecs::entity e, RigidBody& rb, const MeshRenderer& mr) {
        float lo[3], hi[3];
        if (!rb.fitToMesh || !mr.mesh.valid() || !bounds(mr.mesh.id, lo, hi)) return;
        RigidBody f = rb;
        if (!fitRigidBodyToBounds(f, {lo[0], lo[1], lo[2]}, {hi[0], hi[1], hi[2]})) return;
        if (std::memcmp(&f, &rb, sizeof f) == 0) return;
        rb = f;
        e.modified<RigidBody>();
        ++changed;
    };
    if (only) {
        flecs::entity e(world, only);
        RigidBody* rb = e.is_alive() ? e.try_get_mut<RigidBody>() : nullptr;
        const MeshRenderer* mr = rb ? e.try_get<MeshRenderer>() : nullptr;
        if (rb && mr) fit(e, *rb, *mr);
        return changed;
    }
    std::vector<flecs::entity> bodies;   // modified() is not for inside the iteration
    world.query_builder<const RigidBody, const MeshRenderer>().build().each(
        [&](flecs::entity e, const RigidBody&, const MeshRenderer&) { bodies.push_back(e); });
    for (flecs::entity e : bodies) fit(e, e.get_mut<RigidBody>(), e.get<MeshRenderer>());
    return changed;
}

// The triangles a bake reads, in world space. Bodies are taken in the order
// the query gives, which is the world's own: the same world gives the same
// triangles.
inline void geometry(flecs::world& world, std::vector<float>& verts, std::vector<int>& tris) {
    verts.clear();
    tris.clear();
    // A box's 8 corners in the body's frame (center offset, unscaled), through
    // the entity's world matrix: scale, rotation and place, as physics has it.
    using Box = std::array<float, 24>;
    auto corners = [](const float wm[16], bx::Vec3 c, bx::Vec3 h) {
        Box out{};
        for (int i = 0; i < 8; ++i) {
            const bx::Vec3 local = {c.x + (i & 1 ? h.x : -h.x), c.y + (i & 2 ? h.y : -h.y), c.z + (i & 4 ? h.z : -h.z)};
            const bx::Vec3 p = bx::mul(local, wm);
            out[i * 3 + 0] = p.x; out[i * 3 + 1] = p.y; out[i * 3 + 2] = p.z;
        }
        return out;
    };
    std::vector<Box> boxes;
    world.query_builder<const RigidBody>().build().each([&](flecs::entity e, const RigidBody& rb) {
        if (rb.bodyType != PhysicsBodyType::Static || rb.sensor || e.target(flecs::ChildOf)) return;
        float wm[16];
        getWorldMatrix(e, wm);
        switch (rb.shape) {
        case PhysicsShape::Sphere: boxes.push_back(corners(wm, rb.center, {rb.radius, rb.radius, rb.radius})); break;
        case PhysicsShape::Capsule: boxes.push_back(corners(wm, rb.center, {rb.radius, rb.halfHeight + rb.radius, rb.radius})); break;
        default: boxes.push_back(corners(wm, rb.center, rb.halfExtent)); break;
        }
    });
    // In an order the geometry itself gives, not the world's: flecs's follows
    // how a scene was loaded, and a stale hash or a bake that followed it read
    // an unchanged scene as changed (a scene saved sorted by id, WO-142, loads
    // in another order; ids are random, so they cannot order it either).
    // total: equal boxes are equal bytes, so their order cannot show.
    std::sort(boxes.begin(), boxes.end(),
              [](const Box& x, const Box& y) { return std::memcmp(x.data(), y.data(), sizeof(Box)) < 0; });
    // Wound counter-clockwise seen from outside (Recast keeps the faces that
    // point up as walkable, the rest as walls).
    static const int faces[12][3] = {{0, 2, 1}, {1, 2, 3}, {4, 5, 6}, {5, 7, 6},   // -z, +z
                                     {0, 1, 4}, {1, 5, 4}, {2, 6, 3}, {3, 6, 7},   // -y, +y
                                     {0, 4, 2}, {2, 4, 6}, {1, 3, 5}, {3, 7, 5}};  // -x, +x
    for (const Box& box : boxes) {
        const int base = (int)(verts.size() / 3);
        verts.insert(verts.end(), box.begin(), box.end());
        for (const auto& f : faces) tris.insert(tris.end(), {base + f[0], base + f[1], base + f[2]});
    }
}

// A scene NavMesh's settings as a bake's.
inline nav::BuildConfig configOf(const NavMesh& n) {
    nav::BuildConfig c;
    c.agentRadius = n.agentRadius;
    c.agentHeight = n.agentHeight;
    c.agentMaxClimb = n.agentMaxClimb;
    c.agentMaxSlope = n.agentMaxSlope;
    c.cellSize = n.cellSize;
    c.cellHeight = c.cellHeight < n.cellSize ? c.cellHeight : n.cellSize;   // as engNavBuild
    return c;
}

// What a bake of `world` with `cfg` would read, as one number: a mesh baked
// from a different one is stale. FNV-1a over the triangles' bytes and the
// settings. Bodies are not fitted first: the editor fits them as they change.
inline uint64_t sourceHash(flecs::world& world, const nav::BuildConfig& cfg) {
    std::vector<float> verts;
    std::vector<int> tris;
    geometry(world, verts, tris);
    uint64_t h = 1469598103934665603ull;
    auto mix = [&](const void* p, size_t n) {
        const auto* b = static_cast<const uint8_t*>(p);
        for (size_t i = 0; i < n; ++i) { h ^= b[i]; h *= 1099511628211ull; }
    };
    mix(verts.data(), verts.size() * sizeof(float));
    mix(tris.data(), tris.size() * sizeof(int));
    const float s[] = {cfg.cellSize, cfg.cellHeight, cfg.agentRadius, cfg.agentHeight, cfg.agentMaxClimb, cfg.agentMaxSlope};
    mix(s, sizeof s);
    return h ? h : 1;   // 0 is "never baked"
}

enum class Result { Baked, NoGeometry, Failed };

// Bakes `world` into `into`, replacing its mesh: bodies fitted first (with
// `bounds`, if any), then the geometry above. NoGeometry: no static body;
// Failed: Recast made nothing walkable (the log says why). Both leave no mesh.
inline Result bake(flecs::world& world, const nav::BuildConfig& cfg, const BoundsFn& bounds, nav::NavService& into) {
    into.clear();
    fitBodies(world, bounds);
    std::vector<float> verts;
    std::vector<int> tris;
    geometry(world, verts, tris);
    if (tris.empty()) return Result::NoGeometry;
    return into.build(verts.data(), (int)(verts.size() / 3), tris.data(), (int)(tris.size() / 3), cfg) ? Result::Baked
                                                                                                        : Result::Failed;
}

}  // namespace navbake
