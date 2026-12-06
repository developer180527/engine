#pragma once

// ── The transform gizmo on ImGui (ImGuizmo) ─────────────────────────────────
// Deprecated with the ImGui editor (DR-0045); the libgui editor's is
// libgui/gizmo_view.h over the same core/transform_gizmo.h.
#include "editor/core/transform_gizmo.h"
#include "editor/engine_context.h"
#include "editor/gizmo_state.h"

#include <imgui.h>
#include <ImGuizmo.h>

inline void gizmoBeginFrame() {
    ImGuizmo::BeginFrame();
    const ImGuiIO& io = ImGui::GetIO();
    ImGuizmo::SetRect(0.0f, 0.0f, io.DisplaySize.x, io.DisplaySize.y);
    ImGuizmo::SetOrthographic(false);
}

// The ImGui editor's gizmo: ImGuizmo draws and drags; which entity, its
// parent chain and the undo step are the shared edit (core/transform_gizmo.h).
// The tool and space are editor commands (gizmo.translate, ...).
inline void drawGizmo(EngineContext& ctx,
                      const float view[16],
                      const float proj[16]) {
    tgz::Target target;
    if (!tgz::target(ctx, ImGuizmo::IsUsing(), target)) return;
    GizmoState& g = ctx.gizmoState;
    const ImGuizmo::OPERATION op =
        g.operation == GizmoOp::Rotate ? ImGuizmo::ROTATE
      : g.operation == GizmoOp::Scale  ? ImGuizmo::SCALE
                                       : ImGuizmo::TRANSLATE;
    const ImGuizmo::MODE mode = g.mode == GizmoSpace::World ? ImGuizmo::WORLD : ImGuizmo::LOCAL;
    // Snapping: the toggle, flipped while the platform's primary modifier is held.
#if defined(__APPLE__)
    const bool held = ImGui::GetIO().KeySuper;
#else
    const bool held = ImGui::GetIO().KeyCtrl;
#endif
    const bool snap = g.snap != held;
    const float step = g.operation == GizmoOp::Rotate ? g.snapAngle
                     : g.operation == GizmoOp::Scale  ? g.snapScale : g.snapMove;
    const float snapValues[3] = {step, step, step};
    ImGuizmo::Manipulate(view, proj, op, mode, g.matrix, nullptr, snap ? snapValues : nullptr);
    tgz::write(ctx, target, ImGuizmo::IsUsing());
}
