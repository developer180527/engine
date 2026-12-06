#pragma once
// ── The transform gizmo, UI-free (WO-105) ────────────────────────────────────
// Translate, rotate and scale handles over a 3D view, in local or world space,
// with snapping, and the edit they make: the selection's pose read into
// GizmoState::matrix, written back while a handle is dragged, and one undo step
// when it is let go. No UI library here: a front end gives the view's camera,
// its size and the pointer, and draws the shapes it is given back.
//
//   Manipulator  picking and dragging in screen space; the drag's maths in
//                world space (a ray against the axis or the plane). Shapes
//                come out in the view's own points, (0, 0) at its top left.
//   target/write the edit: which entity, its parent chain, the undo step.
//
// Drawn by the libgui editor (libgui/gizmo_view.h) with libgui's painter; the
// ImGui editor draws with ImGuizmo (editor/gizmo.h) over the same edit.
#include "components/change_stream.h"
#include "components/transform_hierarchy.h"   // getWorldMatrix
#include "core/transform.h"
#include "core/transform_utils.h"             // decomposeMatrix, worldToLocalMatrix
#include "editor/engine_context.h"
#include "editor/gizmo_state.h"

#include <bx/math.h>

#include <cmath>
#include <cstdint>
#include <cstring>
#include <vector>

namespace tgz {

// ── The edit ─────────────────────────────────────────────────────────────────

// What the gizmo edits this frame: the selection, and its parent's world pose
// (the gizmo works in world space; a parented entity's pose is parent * local).
struct Target {
    flecs::entity e;
    float parentWorld[16];
    bool hasParent = false;
};

// The selection's world pose into g.matrix, unless a drag is on (the drag owns
// the matrix then). False: nothing to manipulate — playing (the play boundary:
// no authoring while playing), nothing selected, or no Transform.
inline bool target(EngineContext& ctx, bool dragging, Target& out) {
    GizmoState& g = ctx.gizmoState;
    if (ctx.editor.playing() || !ctx.editor.selected.is_alive()) {
        g.lastSyncedFrom = flecs::entity{};   // re-read on Stop, or on the next selection
        return false;
    }
    if (!ctx.editor.selected.has<Transform>()) return false;
    out.e = ctx.editor.selected;
    const flecs::entity parent = out.e.target(flecs::ChildOf);
    out.hasParent = parent && parent.is_alive() && parent.has<Transform>();
    bx::mtxIdentity(out.parentWorld);
    if (out.hasParent) getWorldMatrix(parent, out.parentWorld);
    if (g.lastSyncedFrom != out.e || !dragging) {
        float local[16];
        out.e.get<Transform>().getMatrix(local);
        if (out.hasParent) bx::mtxMul(g.matrix, local, out.parentWorld);   // world = local * parent
        else std::memcpy(g.matrix, local, sizeof local);
        g.lastSyncedFrom = out.e;
    }
    return true;
}

// g.matrix back into the Transform while dragging; at the end of a drag, one
// undo step from where it began.
inline void write(EngineContext& ctx, const Target& tg, bool dragging) {
    GizmoState& g = ctx.gizmoState;
    Transform& t = tg.e.get_mut<Transform>();
    if (dragging && !g.wasUsing) g.transformBefore = t;
    if (dragging) {
        float local[16];
        // local = world * parent^-1; a singular parent is clamped, not
        // inverted to identity (which jumped the entity by the parent's pose).
        if (tg.hasParent) worldToLocalMatrix(local, g.matrix, tg.parentWorld);
        else std::memcpy(local, g.matrix, sizeof local);
        bx::Vec3 p{0, 0, 0}, s{1, 1, 1};
        bx::Quaternion r{0, 0, 0, 1};
        decomposeMatrix(local, p, r, s);
        switch (g.operation) {
            case GizmoOp::Translate: t.position = p; break;
            case GizmoOp::Rotate:    t.rotation = r; break;
            case GizmoOp::Scale:     t.scale = s; break;
        }
        changes::markChanged<Transform>(tg.e);   // written in place (WO-072)
    }
    if (!dragging && g.wasUsing) {
        ctx.editor.undoStack.pushTransform(tg.e, g.transformBefore, t);
        ctx.editor.sceneDirty = true;
    }
    g.wasUsing = dragging;
}

// ── Picking and dragging ─────────────────────────────────────────────────────

enum class Handle : uint8_t { None, X, Y, Z, YZ, ZX, XY, Uniform };

struct Rgba { float r, g, b, a; };

// What to draw, in the view's points.
struct Shape {
    enum Kind : uint8_t { Line, Polyline, Fill };
    Kind kind = Line;
    std::vector<float> xy;   // x, y pairs
    float width = 1.0f;
    Rgba colour{};
};

// The view: its camera, and its size in points.
struct View {
    float view[16];
    float proj[16];
    float w = 0.0f, h = 0.0f;
};

// The pointer, in the view's points. pressed: a primary press began on the
// view this frame; down: that press is still held. snap: snapping for this
// frame (the toggle, flipped while the platform's snap modifier is held).
struct Pointer {
    float x = 0.0f, y = 0.0f;
    bool pressed = false, down = false, snap = false;
};

class Manipulator {
public:
    static constexpr float kLength = 96.0f;   // an axis, on screen, in points
    static constexpr float kPick = 8.0f;      // how near counts as on a handle

    // One frame. Picks the handle under the pointer, starts a drag on a press,
    // moves g.matrix while held, ends on release. Builds the shapes. False
    // when the gizmo is not on screen (behind the camera).
    bool update(GizmoState& g, const View& v, const Pointer& p) {
        m_shapes.clear();
        m_shown = false;
        if (v.w <= 0.0f || v.h <= 0.0f) { end(); return false; }
        bx::mtxMul(m_vp, v.view, v.proj);
        m_v = v;
        const bx::Vec3 o = origin(g.matrix);   // a drag's maths keeps its own start
        float ox, oy, ow;
        if (!project(o, ox, oy, ow)) { end(); return false; }
        m_shown = true;
        m_o = o;
        m_ox = ox; m_oy = oy;
        // World units per kLength points, at the gizmo's depth.
        m_len = kLength * ow / (0.5f * v.h * v.proj[5]);
        axes(g, active() != Handle::None ? m_start : g.matrix);

        if (m_active != Handle::None) {
            if (p.down) drag(g, p);
            else end();
        } else {
            m_hot = pick(g.operation, p.x, p.y);
            if (p.pressed && m_hot != Handle::None) begin(g, p);
        }
        build(g.operation);
        return true;
    }

    bool dragging() const { return m_active != Handle::None; }
    Handle active() const { return m_active; }
    Handle hovered() const { return m_hot; }
    bool shown() const { return m_shown; }
    const std::vector<Shape>& shapes() const { return m_shapes; }
    // Where a handle is grabbed, in the view's points (the tests and the smoke
    // press there). False when it is not drawn.
    bool grabPoint(GizmoOp op, Handle h, float& x, float& y) const {
        if (!m_shown) return false;
        if (h == Handle::Uniform) { x = m_ox; y = m_oy; return op == GizmoOp::Scale; }
        const int i = axisOf(h);
        if (i >= 0) {
            if (!m_axisShown[i]) return false;
            // A ring halfway between its two in-plane axes (where it meets
            // no other ring); an arrow or a box near its tip.
            const bx::Vec3 at = op == GizmoOp::Rotate
                                    ? bx::add(m_o, bx::mul(bx::add(m_axis[(i + 1) % 3], m_axis[(i + 2) % 3]),
                                                           m_len * 0.70710678f))
                                    : bx::add(m_o, bx::mul(m_axis[i], m_len * 0.85f));
            float w;
            return project(at, x, y, w);
        }
        const int n = planeOf(h);
        if (n < 0 || op != GizmoOp::Translate || !m_planeShown[n]) return false;
        const bx::Vec3 a = m_axis[(n + 1) % 3], b = m_axis[(n + 2) % 3];
        const bx::Vec3 at = bx::add(m_o, bx::add(bx::mul(a, m_len * 0.32f), bx::mul(b, m_len * 0.32f)));
        float w;
        return project(at, x, y, w);
    }
    // Drop a drag in progress (the selection changed under it, Play began).
    void end() { m_active = Handle::None; }

private:
    static int axisOf(Handle h) {
        return h == Handle::X ? 0 : h == Handle::Y ? 1 : h == Handle::Z ? 2 : -1;
    }
    // A plane handle by its normal's axis.
    static int planeOf(Handle h) {
        return h == Handle::YZ ? 0 : h == Handle::ZX ? 1 : h == Handle::XY ? 2 : -1;
    }
    static bx::Vec3 origin(const float m[16]) { return {m[12], m[13], m[14]}; }
    static bx::Vec3 row(const float m[16], int i) { return {m[i * 4], m[i * 4 + 1], m[i * 4 + 2]}; }

    // World to the view's points; w is the clip w (the depth). False behind
    // the camera.
    bool project(const bx::Vec3& p, float& x, float& y, float& w) const {
        float c[4];
        for (int j = 0; j < 4; ++j) c[j] = p.x * m_vp[j] + p.y * m_vp[4 + j] + p.z * m_vp[8 + j] + m_vp[12 + j];
        w = c[3];
        if (w < 1e-4f) return false;
        x = (c[0] / w * 0.5f + 0.5f) * m_v.w;
        y = (0.5f - c[1] / w * 0.5f) * m_v.h;
        return true;
    }
    // The pointer's ray, in world space.
    void ray(float px, float py, bx::Vec3& ro, bx::Vec3& rd) const {
        float inv[16], invView[16];
        bx::mtxInverse(inv, m_vp);
        bx::mtxInverse(invView, m_v.view);
        ro = {invView[12], invView[13], invView[14]};
        const bx::Vec3 ndc{px / m_v.w * 2.0f - 1.0f, 1.0f - py / m_v.h * 2.0f, 0.5f};
        rd = bx::normalize(bx::sub(bx::mulH(ndc, inv), ro));
    }

    // The axes the handles follow: the world's, or the object's own rows.
    // Scale is always along the object's own.
    void axes(const GizmoState& g, const float m[16]) {
        const bool local = g.mode == GizmoSpace::Local || g.operation == GizmoOp::Scale;
        for (int i = 0; i < 3; ++i) {
            const bx::Vec3 r = row(m, i);
            const float l = bx::length(r);
            m_axis[i] = local && l > 1e-6f ? bx::mul(r, 1.0f / l)
                                           : bx::Vec3{i == 0 ? 1.0f : 0.0f, i == 1 ? 1.0f : 0.0f, i == 2 ? 1.0f : 0.0f};
        }
        // An axis pointing at the camera is a dot on screen: not drawn, not picked.
        for (int i = 0; i < 3; ++i) {
            float x, y, w;
            m_axisShown[i] = project(bx::add(m_o, bx::mul(m_axis[i], m_len)), x, y, w) &&
                             std::hypot(x - m_ox, y - m_oy) > kLength * 0.12f;
            m_tip[i][0] = x; m_tip[i][1] = y;
        }
        for (int n = 0; n < 3; ++n) {
            // A plane seen edge-on is a line: not drawn, not picked.
            bx::Vec3 ro{0, 0, 0}, rd{0, 0, 1};
            ray(m_ox, m_oy, ro, rd);
            m_planeShown[n] = std::fabs(bx::dot(rd, m_axis[n])) > 0.2f;
        }
    }

    // ── Picking ──
    static float segmentDistance(float px, float py, float ax, float ay, float bx_, float by) {
        const float dx = bx_ - ax, dy = by - ay;
        const float l2 = dx * dx + dy * dy;
        float t = l2 > 0.0f ? ((px - ax) * dx + (py - ay) * dy) / l2 : 0.0f;
        t = t < 0.0f ? 0.0f : t > 1.0f ? 1.0f : t;
        return std::hypot(px - (ax + dx * t), py - (ay + dy * t));
    }
    static bool inside(const std::vector<float>& xy, float px, float py) {
        bool in = false;
        const size_t n = xy.size() / 2;
        for (size_t i = 0, j = n - 1; i < n; j = i++) {
            const float xi = xy[i * 2], yi = xy[i * 2 + 1], xj = xy[j * 2], yj = xy[j * 2 + 1];
            if ((yi > py) != (yj > py) && px < (xj - xi) * (py - yi) / (yj - yi) + xi) in = !in;
        }
        return in;
    }
    std::vector<float> planeQuad(int n) const {
        const bx::Vec3 a = m_axis[(n + 1) % 3], b = m_axis[(n + 2) % 3];
        const float lo = m_len * 0.2f, hi = m_len * 0.44f;
        const float corners[4][2] = {{lo, lo}, {hi, lo}, {hi, hi}, {lo, hi}};
        std::vector<float> xy;
        for (const auto& c : corners) {
            float x, y, w;
            project(bx::add(m_o, bx::add(bx::mul(a, c[0]), bx::mul(b, c[1]))), x, y, w);
            xy.push_back(x);
            xy.push_back(y);
        }
        return xy;
    }
    std::vector<float> ring(int i) const {
        const bx::Vec3 a = m_axis[(i + 1) % 3], b = m_axis[(i + 2) % 3];
        std::vector<float> xy;
        constexpr int kSegments = 64;
        for (int s = 0; s <= kSegments; ++s) {
            const float t = 2.0f * bx::kPi * (float)s / (float)kSegments;
            float x, y, w;
            if (!project(bx::add(m_o, bx::add(bx::mul(a, std::cos(t) * m_len), bx::mul(b, std::sin(t) * m_len))), x, y, w))
                continue;
            xy.push_back(x);
            xy.push_back(y);
        }
        return xy;
    }
    Handle pick(GizmoOp op, float px, float py) const {
        static constexpr Handle kAxes[3] = {Handle::X, Handle::Y, Handle::Z};
        static constexpr Handle kPlanes[3] = {Handle::YZ, Handle::ZX, Handle::XY};
        if (op == GizmoOp::Rotate) {
            Handle best = Handle::None;
            float bestD = kPick;
            for (int i = 0; i < 3; ++i) {
                const std::vector<float> xy = ring(i);
                for (size_t k = 2; k + 1 < xy.size(); k += 2) {
                    const float d = segmentDistance(px, py, xy[k - 2], xy[k - 1], xy[k], xy[k + 1]);
                    if (d < bestD) { bestD = d; best = kAxes[i]; }
                }
            }
            return best;
        }
        if (op == GizmoOp::Scale && std::fabs(px - m_ox) <= 8.0f && std::fabs(py - m_oy) <= 8.0f) return Handle::Uniform;
        Handle best = Handle::None;
        float bestD = kPick;
        for (int i = 0; i < 3; ++i) {
            if (!m_axisShown[i]) continue;
            const float d = segmentDistance(px, py, m_ox, m_oy, m_tip[i][0], m_tip[i][1]);
            if (d < bestD) { bestD = d; best = kAxes[i]; }
        }
        if (best != Handle::None || op != GizmoOp::Translate) return best;
        for (int n = 0; n < 3; ++n)
            if (m_planeShown[n] && inside(planeQuad(n), px, py)) return kPlanes[n];
        return Handle::None;
    }

    // ── Dragging ──
    // Where the pointer's ray meets the handle: the parameter along an axis,
    // or the point on a plane (a ring's plane for rotate). False when the ray
    // runs along it.
    bool axisParam(int i, float px, float py, float& t) const {
        bx::Vec3 ro{0, 0, 0}, rd{0, 0, 1};
        ray(px, py, ro, rd);
        const bx::Vec3 a = m_axis[i];
        const float b = bx::dot(a, rd);
        const float denom = 1.0f - b * b;
        if (denom < 1e-6f) return false;
        const bx::Vec3 w0 = bx::sub(m_startOrigin, ro);
        t = (b * bx::dot(rd, w0) - bx::dot(a, w0)) / denom;
        return true;
    }
    bool planeHit(const bx::Vec3& n, float px, float py, bx::Vec3& hit) const {
        bx::Vec3 ro{0, 0, 0}, rd{0, 0, 1};
        ray(px, py, ro, rd);
        const float d = bx::dot(rd, n);
        if (std::fabs(d) < 1e-4f) return false;
        const float s = bx::dot(bx::sub(m_startOrigin, ro), n) / d;
        if (s < 0.0f) return false;
        hit = bx::add(ro, bx::mul(rd, s));
        return true;
    }
    static float snapTo(float v, float step) { return step > 0.0f ? std::round(v / step) * step : v; }
    // v turned about the unit axis k by theta (Rodrigues).
    static bx::Vec3 turn(const bx::Vec3& v, const bx::Vec3& k, float theta) {
        const float c = std::cos(theta), s = std::sin(theta);
        return bx::add(bx::add(bx::mul(v, c), bx::mul(bx::cross(k, v), s)), bx::mul(k, bx::dot(k, v) * (1.0f - c)));
    }

    void begin(GizmoState& g, const Pointer& p) {
        std::memcpy(m_start, g.matrix, sizeof m_start);
        m_startOrigin = m_o;
        m_px = p.x; m_py = p.y;
        const int i = axisOf(m_hot), n = planeOf(m_hot);
        bool ok = true;
        if (g.operation == GizmoOp::Translate) {
            if (i >= 0) ok = axisParam(i, p.x, p.y, m_t0);
            else if (n >= 0) ok = planeHit(m_axis[n], p.x, p.y, m_hit0);
        } else if (g.operation == GizmoOp::Rotate) {
            ok = i >= 0 && planeHit(m_axis[i], p.x, p.y, m_hit0);
        }
        if (ok) { m_active = m_hot; m_angle = 0.0f; }
    }

    void drag(GizmoState& g, const Pointer& p) {
        float m[16];
        std::memcpy(m, m_start, sizeof m);
        const int i = axisOf(m_active), n = planeOf(m_active);
        switch (g.operation) {
            case GizmoOp::Translate: {
                bx::Vec3 d{0, 0, 0};
                if (i >= 0) {
                    float t;
                    if (!axisParam(i, p.x, p.y, t)) return;
                    d = bx::mul(m_axis[i], p.snap ? snapTo(t - m_t0, g.snapMove) : t - m_t0);
                } else {
                    bx::Vec3 hit{0, 0, 0};
                    if (!planeHit(m_axis[n], p.x, p.y, hit)) return;
                    d = bx::sub(hit, m_hit0);
                    if (p.snap) {
                        const bx::Vec3 a = m_axis[(n + 1) % 3], b = m_axis[(n + 2) % 3];
                        d = bx::add(bx::mul(a, snapTo(bx::dot(d, a), g.snapMove)),
                                    bx::mul(b, snapTo(bx::dot(d, b), g.snapMove)));
                    }
                }
                m[12] += d.x; m[13] += d.y; m[14] += d.z;
                break;
            }
            case GizmoOp::Rotate: {
                bx::Vec3 hit{0, 0, 0};
                if (!planeHit(m_axis[i], p.x, p.y, hit)) return;
                const bx::Vec3 k = m_axis[i];
                const bx::Vec3 v0 = bx::sub(m_hit0, m_startOrigin), v1 = bx::sub(hit, m_startOrigin);
                float theta = std::atan2(bx::dot(k, bx::cross(v0, v1)), bx::dot(v0, v1));
                if (p.snap) theta = bx::toRad(snapTo(bx::toDeg(theta), g.snapAngle));
                m_angle = theta;
                for (int r = 0; r < 3; ++r) {
                    const bx::Vec3 v = turn(row(m_start, r), k, theta);
                    m[r * 4] = v.x; m[r * 4 + 1] = v.y; m[r * 4 + 2] = v.z;
                }
                break;
            }
            case GizmoOp::Scale: {
                // In screen space: along the axis as drawn, or up-and-right
                // for all three.
                float f;
                if (i >= 0) {
                    const float sx = m_tip[i][0] - m_ox, sy = m_tip[i][1] - m_oy;
                    const float l = std::hypot(sx, sy);
                    if (l < 1.0f) return;
                    f = 1.0f + ((p.x - m_px) * sx + (p.y - m_py) * sy) / (l * l);
                } else {
                    f = 1.0f + ((p.x - m_px) - (p.y - m_py)) / kLength;
                }
                if (p.snap) f = snapTo(f, g.snapScale);
                if (f < 0.01f) f = 0.01f;
                for (int r = 0; r < 3; ++r) {
                    if (i >= 0 && r != i) continue;
                    m[r * 4] *= f; m[r * 4 + 1] *= f; m[r * 4 + 2] *= f;
                }
                break;
            }
        }
        std::memcpy(g.matrix, m, sizeof m);
    }

    // ── Shapes ──
    static Rgba axisColour(int i, float a = 1.0f) {
        static constexpr Rgba k[3] = {{0.91f, 0.26f, 0.26f, 1}, {0.40f, 0.80f, 0.27f, 1}, {0.27f, 0.48f, 0.96f, 1}};
        return {k[i].r, k[i].g, k[i].b, a};
    }
    static constexpr Rgba kHot{1.0f, 0.82f, 0.22f, 1.0f};

    void line(float ax, float ay, float bx_, float by, float width, Rgba c) {
        m_shapes.push_back({Shape::Line, {ax, ay, bx_, by}, width, c});
    }
    void fill(std::vector<float> xy, Rgba c) { m_shapes.push_back({Shape::Fill, std::move(xy), 1.0f, c}); }
    void box(float x, float y, float half, Rgba c) {
        fill({x - half, y - half, x + half, y - half, x + half, y + half, x - half, y + half}, c);
    }

    void build(GizmoOp op) {
        static constexpr Handle kAxes[3] = {Handle::X, Handle::Y, Handle::Z};
        static constexpr Handle kPlanes[3] = {Handle::YZ, Handle::ZX, Handle::XY};
        const Handle lit = m_active != Handle::None ? m_active : m_hot;
        if (op == GizmoOp::Rotate) {
            for (int i = 0; i < 3; ++i) {
                const bool hot = lit == kAxes[i];
                if (m_active != Handle::None && !hot) continue;   // only the ring being turned
                m_shapes.push_back({Shape::Polyline, ring(i), hot ? 3.5f : 2.5f, hot ? kHot : axisColour(i)});
            }
            if (m_active != Handle::None) {   // the turn so far, from where it was grabbed
                float x, y, w;
                if (project(m_hit0, x, y, w)) line(m_ox, m_oy, x, y, 1.0f, {1, 1, 1, 0.6f});
                const int i = axisOf(m_active);
                const bx::Vec3 v0 = bx::sub(m_hit0, m_startOrigin);
                const bx::Vec3 now = bx::add(m_startOrigin, turn(v0, m_axis[i], m_angle));
                if (project(now, x, y, w)) line(m_ox, m_oy, x, y, 1.5f, kHot);
            }
            return;
        }
        if (op == GizmoOp::Translate)
            for (int n = 0; n < 3; ++n) {
                if (!m_planeShown[n] || (m_active != Handle::None && lit != kPlanes[n])) continue;
                fill(planeQuad(n), lit == kPlanes[n] ? Rgba{kHot.r, kHot.g, kHot.b, 0.55f} : axisColour(n, 0.35f));
            }
        for (int i = 0; i < 3; ++i) {
            if (!m_axisShown[i]) continue;
            const bool hot = lit == kAxes[i] || (op == GizmoOp::Scale && lit == Handle::Uniform);
            if (m_active != Handle::None && !hot) continue;
            const Rgba c = hot ? kHot : axisColour(i);
            const float tx = m_tip[i][0], ty = m_tip[i][1];
            line(m_ox, m_oy, tx, ty, hot ? 3.5f : 2.5f, c);
            if (op == GizmoOp::Translate) {
                const float l = std::hypot(tx - m_ox, ty - m_oy);
                const float dx = (tx - m_ox) / l, dy = (ty - m_oy) / l;
                fill({tx + dx * 14.0f, ty + dy * 14.0f, tx - dy * 6.0f, ty + dx * 6.0f, tx + dy * 6.0f, ty - dx * 6.0f}, c);
            } else {
                box(tx, ty, 5.5f, c);
            }
        }
        if (op == GizmoOp::Scale) box(m_ox, m_oy, 7.0f, lit == Handle::Uniform ? kHot : Rgba{0.9f, 0.9f, 0.9f, 1.0f});
        else box(m_ox, m_oy, 3.0f, {0.9f, 0.9f, 0.9f, 1.0f});
    }

    View m_v{};
    float m_vp[16]{};
    bx::Vec3 m_o{0, 0, 0}, m_axis[3]{{1, 0, 0}, {0, 1, 0}, {0, 0, 1}};
    float m_ox = 0, m_oy = 0, m_len = 1.0f;
    float m_tip[3][2]{};
    bool m_axisShown[3]{}, m_planeShown[3]{}, m_shown = false;
    Handle m_hot = Handle::None, m_active = Handle::None;
    // The drag: the matrix and pointer it began from, and where it was grabbed.
    float m_start[16]{};
    bx::Vec3 m_startOrigin{0, 0, 0}, m_hit0{0, 0, 0};
    float m_t0 = 0.0f, m_px = 0.0f, m_py = 0.0f, m_angle = 0.0f;
    std::vector<Shape> m_shapes;
};

}  // namespace tgz
