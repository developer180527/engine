#pragma once
// render_scenes — the reference scenes both renderers draw: render_golden_test
// (bgfx against committed images) and renderer_compare_test (bgfx against
// wgpu, WO-146). Each builds a world from the engine's primitives; a scene's
// `dropKeyLight` removes its key light (the golden test's break).
#include <bx/math.h>
#include <flecs.h>

#include "components/light.h"
#include "components/mesh_renderer.h"
#include "core/transform.h"
#include "render/material.h"
#include "render/primitive_library.h"

namespace renderscenes {

struct Scene {
    const char* name;
    void (*build)(flecs::world&, const PrimitiveLibrary&, bool dropKeyLight);
    bx::Vec3 eye, at;
};

// Radians, as a camera turns: pitch (negative is down), then yaw about world Y
// (0 faces -Z, +pi/2 faces -X). A light shines along its local -Z.
inline bx::Quaternion aim(float pitch, float yaw) {
    return bx::mul(bx::fromAxisAngle({0, 1, 0}, yaw), bx::fromAxisAngle({1, 0, 0}, pitch));
}

inline void place(flecs::world& w, MeshHandle mesh, bx::Vec3 pos, bx::Vec3 scale = {1, 1, 1}) {
    Transform t;
    t.position = pos;
    t.scale = scale;
    w.entity().set<Transform>(t).set<MeshRenderer>({mesh, {}});
}

inline void sun(flecs::world& w, float intensity, bool shadows) {
    Transform t;
    t.rotation = aim(-0.7f, 2.31f);   // down, from behind the cube and to the right: its shadow falls toward the camera's left
    Light l;
    l.type = LightType::Directional;
    l.intensity = intensity;
    l.castShadows = shadows;
    w.entity().set<Transform>(t).set<Light>(l);
}

// A cube on a plane, one shadow-casting sun.
inline void litCube(flecs::world& w, const PrimitiveLibrary& p, bool drop) {
    place(w, p.plane(), {0, 0, 0}, {6, 1, 6});
    place(w, p.cube(), {0, 0.5f, 0});
    if (!drop) sun(w, 3.0f, true);
}

// Cube, sphere and plane under a warm point light and a dim sun.
inline void threeShapes(flecs::world& w, const PrimitiveLibrary& p, bool drop) {
    place(w, p.plane(), {0, 0, 0}, {8, 1, 8});
    place(w, p.cube(), {-1.2f, 0.5f, 0});
    place(w, p.sphere(), {1.2f, 0.5f, 0});
    Transform t;
    t.position = {0, 2.0f, 1.5f};
    Light l;
    l.type = LightType::Point;
    l.intensity = 8.0f;
    l.range = 8.0f;
    l.useTemperature = true;
    l.temperatureK = 2700.0f;
    if (!drop) w.entity().set<Transform>(t).set<Light>(l);
    sun(w, 0.4f, false);
}

// A sphere under a spot light, the rest dark: falloff and the cone's edge.
inline void spotSphere(flecs::world& w, const PrimitiveLibrary& p, bool drop) {
    place(w, p.plane(), {0, 0, 0}, {6, 1, 6});
    place(w, p.sphere(), {0, 0.5f, 0});
    Transform t;
    t.position = {0, 3.0f, 0};
    t.rotation = aim(-1.5707963f, 0.0f);   // straight down
    Light l;
    l.type = LightType::Spot;
    l.intensity = 12.0f;
    l.range = 10.0f;
    l.spotInner = 20.0f;
    l.spotOuter = 30.0f;
    if (!drop) w.entity().set<Transform>(t).set<Light>(l);
}

// Five cubes sharing a mesh and a material made in code (as engCreateMaterial
// makes one), and one sphere: the cubes are one instanced run. The material's
// program replaced the instanced one, so the run drew its first cube alone
// (BUG-0256).
inline MaterialHandle g_rowMaterial;
inline void cubeRow(flecs::world& w, const PrimitiveLibrary& p, bool drop) {
    place(w, p.plane(), {0, 0, 0}, {8, 1, 8});
    for (int i = 0; i < 5; ++i)   // the cube is 2 across: 0.8 wide, 0.4 apart
        w.entity()
            .set<Transform>({{-2.4f + 1.2f * (float)i, 0.4f, -0.6f}, {0, 0, 0, 1}, {0.4f, 0.4f, 0.4f}})
            .set<MeshRenderer>({p.cube(), g_rowMaterial});
    place(w, p.sphere(), {0, 0.35f, 1.0f}, {0.7f, 0.7f, 0.7f});
    if (!drop) sun(w, 3.0f, true);
}

inline const Scene kScenes[] = {
    {"lit_cube",     litCube,     {3.0f, 2.5f, 4.0f}, {0, 0.4f, 0}},
    {"three_shapes", threeShapes, {0.0f, 2.5f, 5.0f}, {0, 0.4f, 0}},
    {"spot_sphere",  spotSphere,  {2.5f, 3.0f, 3.5f}, {0, 0.3f, 0}},
    {"cube_row",     cubeRow,     {1.5f, 3.5f, 5.5f}, {0, 0.2f, 0}},
};

}  // namespace renderscenes
