#pragma once
#include <cstring>
#include <flecs.h>
#include <bx/math.h>

#include "components/camera.h"
#include "components/camera_look.h"
#include "components/colour_grading.h"
#include "core/transform.h"
#include "components/transform_hierarchy.h"
#include "components/world_query_cache.h"
#include "render/view_math.h"

// ── PrimaryCameraFinder ─────────────────────────────────────────────────────
// Finds the primary Camera entity in ANY world (game or editor) and produces
// its view/projection matrices + clear color. Runs every frame on the render
// path, so the underlying flecs query is cached per world (WorldQueryCache).
// Call reset() when a world you've queried gets destroyed (sim stop) — the
// runtime does this for its own instance; the editor does it in onStop().
//
// PURE MATH header (audit A.2): homogeneousDepth is a PARAMETER — the render
// path passes bgfx::getCaps()->homogeneousDepth. This header used to call
// bgfx::getCaps() itself: a live query against an initialized GPU device
// inside an otherwise sim-safe header.
class PrimaryCameraFinder {
public:
    // The primary camera's place and lens: what a renderer behind the
    // contract is handed (EngRenderView, WO-099), and what find() projects.
    struct View {
        flecs::entity entity;
        float view[16];
        Camera camera;
        // The primary camera's grading, or null if it has none. A POINTER into
        // the world, valid until the next structural change — read it this
        // frame, never keep it (a copy would allocate lutPath every frame).
        const ColourGrading* grading = nullptr;
    };
    bool findView(flecs::world& world, View& out) {
        bool found = false;
        m_query.get(world).each(
            [&](flecs::entity e, const Transform&, const Camera& c) {
                if (!c.isPrimary || found) return;
                found = true;
                // Use world matrix so parented cameras inherit parent
                // transform. Row-major bgfx layout:
                //   row0=[Rx,Ry,Rz,0]  row1=[Ux,Uy,Uz,0]
                //   row2=[Bx,By,Bz,0]  row3=[Tx,Ty,Tz,1]
                // Camera looks along -Z locally, so world forward = -row2.
                float wm[16];
                getWorldMatrix(e, wm);
                bx::Vec3 pos = {wm[12], wm[13], wm[14]};
                bx::Vec3 fwd = bx::normalize({-wm[8], -wm[9], -wm[10]});
                bx::Vec3 up  = bx::normalize({ wm[4],  wm[5],  wm[6]});

                // ── CameraLook wins over the Transform's rotation ──────────
                // A camera aimed by a look controller carries CameraLook, and
                // its aim is composed HERE, at render rate, instead of being
                // written into Transform.rotation — which is hashed simulation
                // state, so writing it per frame is BUG-0053's defect class.
                // See components/camera_look.h.
                //
                // POSITION still comes from the world matrix, so a camera
                // parented to a character (or to a mount, a vehicle, a spring
                // arm) is carried by its parent exactly as before. Only the
                // orientation is taken over.
                if (const CameraLook* look = e.try_get<CameraLook>()) {
                    bx::Vec3 right = bx::InitZero;
                    cameraLookBasis(*look, fwd, right, up);
                }
                viewmath::lookAt(out.view, pos, bx::add(pos, fwd), up);
                out.entity = e;
                out.camera = c;
                out.grading = e.try_get<ColourGrading>();
            });
        return found;
    }

    bool find(flecs::world& world,
              float view[16], float proj[16],
              float aspect, float clearColor[4],
              bool homogeneousDepth,
              const ColourGrading** grading = nullptr) {
        if (grading) *grading = nullptr;
        View v;
        if (!findView(world, v)) return false;
        std::memcpy(view, v.view, sizeof v.view);
        const Camera& c = v.camera;
        if (c.projection == ProjectionType::Perspective)
            viewmath::perspective(proj, c.fov, aspect, c.nearPlane, c.farPlane, homogeneousDepth);
        else {
            const float h = c.orthoSize, w = h * aspect;
            viewmath::orthographic(proj, -w, w, -h, h, c.nearPlane, c.farPlane, homogeneousDepth);
        }
        std::memcpy(clearColor, c.clearColor, 16);
        if (grading) *grading = v.grading;
        return true;
    }

    void reset() { m_query.reset(); }

private:
    WorldQueryCache<const Transform, const Camera> m_query;
};

// ── uiPanelHit ──────────────────────────────────────────────────────────────
// Where the camera's ray through a window point meets a UI panel (WO-067,
// docs/contracts/game-ui.md): the pointer reaching a panel the scene shows.
//
// view/proj as PrimaryCameraFinder makes them with homogeneousDepth = false
// (depth 0..1); nx, ny the point in the window, 0..1 from its top-left. The
// panel is its entity's local XZ square, -0.5 to 0.5, facing +Y: the built-in
// plane, whose UV is (x + 0.5, z + 0.5). Out: t along the ray from the near
// plane (0) to the far (1), comparable between panels, and the UV.
//
// Only the front (+Y) is hit, inside the square. bounded = false hits the
// panel's whole plane from either side: a drag held past the edge.
inline bool uiPanelHit(const float view[16], const float proj[16], float nx, float ny,
                       const float panelWorld[16], bool bounded, float& t, float& u, float& v) {
    float vp[16], inv[16], invWorld[16];
    bx::mtxMul(vp, view, proj);
    bx::mtxInverse(inv, vp);
    bx::mtxInverse(invWorld, panelWorld);
    const float x = nx * 2.0f - 1.0f, y = 1.0f - ny * 2.0f;
    const bx::Vec3 nearW = bx::mulH({x, y, 0.0f}, inv);
    const bx::Vec3 farW  = bx::mulH({x, y, 1.0f}, inv);
    // Into the panel's space: affine, so a point's place along the ray is kept.
    const bx::Vec3 o = bx::mul(nearW, invWorld);
    const bx::Vec3 d = bx::sub(bx::mul(farW, invWorld), o);
    if (d.y == 0.0f) return false;                       // along the panel
    if (bounded && !(o.y > 0.0f && d.y < 0.0f)) return false;   // behind it
    const float s = -o.y / d.y;
    if (s < 0.0f || s > 1.0f) return false;              // not between near and far
    const float px = o.x + d.x * s, pz = o.z + d.z * s;
    u = px + 0.5f;
    v = pz + 0.5f;
    if (bounded && (u < 0.0f || u > 1.0f || v < 0.0f || v > 1.0f)) return false;
    t = s;
    return true;
}
