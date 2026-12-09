#pragma once
// ── The shadow light's matrices, shared by every renderer (WO-146) ──────────
//
// One directional light casts (the first in the packed list that asks to):
// an orthographic box 2 x kOrthoRadius wide, centred on the origin, seen
// from kEyeDist along the light. What differs per device is only its
// clip conventions: `homogeneousDepth` (-1..1 depth, OpenGL) and
// `originBottomLeft` (a texture's v grows up, OpenGL). The shadow matrix maps
// a world position to the map's (u, v, depth).
//
// bgfx's shadow pass and wgpu's both call this, so their shadows fall in the
// same place by construction.
#include <cmath>
#include <cstdint>

#include <bx/math.h>

#include "render/view_math.h"
#include "render/world/frustum.h"
#include "render/world/light_packing.h"
#include "render/world/render_world.h"

namespace shadowsetup {

inline constexpr float kOrthoRadius = 22.0f;   // half-width of the light box (world units)
inline constexpr float kEyeDist = 60.0f;       // light-camera distance from the box centre
inline constexpr float kNear = 20.0f;          // tight depth range: precision, less acne
inline constexpr float kFar = 120.0f;
inline constexpr float kBias = 0.0025f;        // normalized-depth slope bias base

struct Caster {
    int index = -1;                 // into the PACKED lights; -1: nothing casts
    float view[16], proj[16];
    float shadowMtx[16];            // world -> (u, v, depth, 1)
    float viewProj[16];             // view * proj: the casters' clip space
    ViewCamera camera;              // the light, for culling casters
};

// The caster, if any. The shader indexes the PACKED array, and packing keeps
// order below its cap, so the two agree; a caster past kMaxLights was never
// uploaded, and shadowing it would point the shader at another light.
inline bool find(const Span<LightItem>& lights, const rworld::PackedLights& packed,
                 bool homogeneousDepth, bool originBottomLeft, Caster& out) {
    const LightItem* sun = nullptr;
    for (uint32_t i = 0; i < (uint32_t)lights.size(); ++i) {
        if (lights[i].type != LightType::Directional || !lights[i].castShadows) continue;
        if (i >= (uint32_t)packed.count) break;
        sun = &lights[i];
        out.index = (int)i;
        break;
    }
    if (!sun) { out.index = -1; return false; }

    const bx::Vec3 toLight = bx::normalize(sun->direction);
    const bx::Vec3 center{0.0f, 0.0f, 0.0f};
    const bx::Vec3 eye = bx::add(center, bx::mul(toLight, kEyeDist));
    const bx::Vec3 up = (std::fabs(toLight.y) > 0.99f) ? bx::Vec3{0.0f, 0.0f, 1.0f} : bx::Vec3{0.0f, 1.0f, 0.0f};
    viewmath::lookAt(out.view, eye, center, up);
    viewmath::orthographic(out.proj, -kOrthoRadius, kOrthoRadius, -kOrthoRadius, kOrthoRadius, kNear, kFar,
                           homogeneousDepth);

    const float sy = originBottomLeft ? 0.5f : -0.5f;
    const float sz = homogeneousDepth ? 0.5f : 1.0f;
    const float tz = homogeneousDepth ? 0.5f : 0.0f;
    const float crop[16] = {
        0.5f, 0.0f, 0.0f, 0.0f,
        0.0f, sy,   0.0f, 0.0f,
        0.0f, 0.0f, sz,   0.0f,
        0.5f, 0.5f, tz,   1.0f,
    };
    float tmp[16];
    bx::mtxMul(tmp, out.proj, crop);
    bx::mtxMul(out.shadowMtx, out.view, tmp);

    // The LIGHT's frustum, not the camera's: a caster behind the camera can
    // still throw a shadow into view. The box bounds it, so anything outside
    // cannot contribute.
    bx::mtxMul(out.viewProj, out.view, out.proj);
    out.camera.view = Mat4::from(out.view);
    out.camera.proj = Mat4::from(out.proj);
    out.camera.camPos = {eye.x, eye.y, eye.z, 1.0f};
    rworld::extractFrustumPlanes(out.viewProj, out.camera.frustum);
    return true;
}

} // namespace shadowsetup
