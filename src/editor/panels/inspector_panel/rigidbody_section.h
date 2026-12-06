#pragma once

#include <imgui.h>
#include <flecs.h>

#include "editor/engine_context.h"
#include "components/rigid_body.h"
#include "components/mesh_renderer.h"
#include "render/asset_registry.h"

#include <cstring>
#include "components/character_controller.h"
#include "editor/panels/inspector_panel/utils.h"

namespace inspector_detail {

inline void drawRigidBodySection(EngineContext& ctx, flecs::entity e) {
    if (e.has<RigidBody>()) {
        sectionHeader("RigidBody");
        RigidBody& rb = e.get_mut<RigidBody>();

        // Body type
        const char* bodyTypes[] = {"Static", "Kinematic", "Dynamic"};
        int bti = (int)rb.bodyType;
        ImGui::Text("Body Type"); ImGui::SameLine(100.f); ImGui::SetNextItemWidth(-1);
        { auto bk = UndoStack::snapshotComponent(e, "rigidBody");
          if (ImGui::Combo("##btype", &bti, bodyTypes, 3)) {
              rb.bodyType = (PhysicsBodyType)bti;
              ctx.editor.undoStack.pushPropertyEdit(e, "rigidBody", bk,
                  UndoStack::snapshotComponent(e, "rigidBody"), "Change body type");
              ctx.editor.sceneDirty = true;
          }
        }

        // Shape
        const char* shapes[] = {"Box", "Sphere", "Capsule"};
        int si = (int)rb.shape;
        ImGui::Text("Shape"); ImGui::SameLine(100.f); ImGui::SetNextItemWidth(-1);
        { auto bk = UndoStack::snapshotComponent(e, "rigidBody");
          if (ImGui::Combo("##shape", &si, shapes, 3)) {
              rb.shape = (PhysicsShape)si;
              ctx.editor.undoStack.pushPropertyEdit(e, "rigidBody", bk,
                  UndoStack::snapshotComponent(e, "rigidBody"), "Change physics shape");
              ctx.editor.sceneDirty = true;
          }
        }

        // A trigger volume (WO-126): reports what enters and leaves, stops nothing.
        ImGui::Text("Sensor"); ImGui::SameLine(100.f);
        { auto bk = UndoStack::snapshotComponent(e, "rigidBody");
          if (ImGui::Checkbox("##sensor", &rb.sensor)) {
              ctx.editor.undoStack.pushPropertyEdit(e, "rigidBody", bk,
                  UndoStack::snapshotComponent(e, "rigidBody"), "Make body a sensor");
              ctx.editor.sceneDirty = true;
          }
        }

        // Fit to mesh (WO-124): the sizes come from the entity's mesh, shown
        // as found and not edited; off, they are yours.
        ImGui::Text("Fit Mesh"); ImGui::SameLine(100.f);
        { auto bk = UndoStack::snapshotComponent(e, "rigidBody");
          if (ImGui::Checkbox("##fit", &rb.fitToMesh)) {
              ctx.editor.undoStack.pushPropertyEdit(e, "rigidBody", bk,
                  UndoStack::snapshotComponent(e, "rigidBody"), "Fit body to mesh");
              ctx.editor.sceneDirty = true;
          }
        }
        bool fitted = false;
        if (rb.fitToMesh)
            if (const MeshRenderer* mr = e.try_get<MeshRenderer>()) {
                bx::Vec3 lo{0, 0, 0}, hi{0, 0, 0};
                RigidBody f = rb;
                if (ctx.assets.meshBounds(mr->mesh, lo, hi) && fitRigidBodyToBounds(f, lo, hi)) {
                    fitted = true;
                    if (std::memcmp(&f, &rb, sizeof f) != 0) { rb = f; ctx.editor.sceneDirty = true; }
                }
            }
        if (rb.fitToMesh && !fitted) ImGui::TextDisabled("no mesh bounds: the sizes below are used");
        ImGui::BeginDisabled(fitted);

        // Shape-specific parameters
        if (rb.shape == PhysicsShape::Box) {
            ImGui::Text("Half Ext"); ImGui::SameLine(100.f); ImGui::SetNextItemWidth(-1);
            ImGui::DragFloat3("##hext", &rb.halfExtent.x, 0.01f, 0.01f, 100.f);
            propEdit(ctx, e, "rigidBody", "Edit RigidBody");
        } else if (rb.shape == PhysicsShape::Sphere) {
            ImGui::Text("Radius"); ImGui::SameLine(100.f); ImGui::SetNextItemWidth(-1);
            ImGui::DragFloat("##srad", &rb.radius, 0.01f, 0.01f, 100.f);
            propEdit(ctx, e, "rigidBody", "Edit RigidBody");
        } else {
            ImGui::Text("Radius"); ImGui::SameLine(100.f); ImGui::SetNextItemWidth(-1);
            ImGui::DragFloat("##crad", &rb.radius, 0.01f, 0.01f, 100.f);
            propEdit(ctx, e, "rigidBody", "Edit RigidBody");
            ImGui::Text("Half H"); ImGui::SameLine(100.f); ImGui::SetNextItemWidth(-1);
            ImGui::DragFloat("##chh", &rb.halfHeight, 0.01f, 0.01f, 100.f);
            propEdit(ctx, e, "rigidBody", "Edit RigidBody");
        }
        ImGui::Text("Center"); ImGui::SameLine(100.f); ImGui::SetNextItemWidth(-1);
        ImGui::DragFloat3("##center", &rb.center.x, 0.01f, -100.f, 100.f);
        propEdit(ctx, e, "rigidBody", "Edit RigidBody");
        ImGui::EndDisabled();

        // Physics properties
        if (rb.bodyType == PhysicsBodyType::Dynamic) {
            ImGui::Text("Mass"); ImGui::SameLine(100.f); ImGui::SetNextItemWidth(-1);
            ImGui::DragFloat("##mass", &rb.mass, 0.1f, 0.01f, 10000.f, "%.2f kg");
            propEdit(ctx, e, "rigidBody", "Edit RigidBody");
            { auto bk = UndoStack::snapshotComponent(e, "rigidBody");
              if (ImGui::Checkbox("Use Gravity", &rb.useGravity)) {
                  ctx.editor.undoStack.pushPropertyEdit(e, "rigidBody", bk,
                      UndoStack::snapshotComponent(e, "rigidBody"), "Toggle gravity");
                  ctx.editor.sceneDirty = true;
              }
            }
        }
        ImGui::Text("Restitution"); ImGui::SameLine(100.f); ImGui::SetNextItemWidth(-1);
        ImGui::SliderFloat("##rest", &rb.restitution, 0.f, 1.f);
        propEdit(ctx, e, "rigidBody", "Edit RigidBody");
        ImGui::Text("Friction"); ImGui::SameLine(100.f); ImGui::SetNextItemWidth(-1);
        ImGui::SliderFloat("##fric", &rb.friction, 0.f, 1.f);
        propEdit(ctx, e, "rigidBody", "Edit RigidBody");

        // Remove button
        ImGui::Spacing();
        ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.5f,0.1f,0.1f,1.f));
        if (ImGui::Button("Remove RigidBody", {-1, 0})) {
            ctx.editor.undoStack.pushComponentRemove(e, "rigidBody", "Remove RigidBody");
            e.remove<RigidBody>(); ctx.editor.sceneDirty = true;
        }
        ImGui::PopStyleColor();
    }
    // Adding is handled by the unified "+ Add Component" menu (add_component.h).
}

} // namespace inspector_detail
