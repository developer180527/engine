#pragma once
// ── C kits' components section (WO-096 part 2) ───────────────────────────────
// A component a C kit registers through engRegisterComponent has no flecs
// meta, so the reflected section never sees it. Its fields are the list the
// kit registered (EntitySerde::DynamicField), and this draws them: numbers and
// vectors as drag widgets, a BOOL32 as a checkbox, a fixed string as text. An
// entity reference, a blob, a quaternion and a matrix are shown, not edited
// here.
//
// They appear once the kit has run in a Play: a C kit runs in the simulation
// world only, and its components are registered in the edited world when it
// starts (engInternalMirrorComponents). Until then a scene's data for them is
// kept unread, listed at the end. Like the reflected section, edits do not
// reach the undo stack yet.
#include <imgui.h>
#include <flecs.h>
#include <cstdint>
#include <cstring>
#include <string>

#include "capi/eng_internal.h"
#include "editor/engine_context.h"
#include "editor/panels/inspector_panel/utils.h"
#include "scene/dynamic_schema.h"
#include "scene/unknown_components.h"

namespace inspector_detail {

// Widgets for one C component's bytes. True if a value changed.
inline bool drawKitFields(const std::vector<EntitySerde::DynamicField>& fields, uint8_t* base) {
    namespace dyn = EntitySerde::dyn;
    bool edited = false;
    int i = 0;
    for (const EntitySerde::DynamicField& f : fields) {
        ImGui::PushID(i++);
        ImGui::Text("%s", f.name.c_str());
        ImGui::SameLine(110.f);
        ImGui::SetNextItemWidth(-1);
        uint8_t* p = base + f.offset;
        const int n = (int)(f.count ? f.count : 1);
        switch (f.type) {
            case dyn::F32:  edited |= ImGui::DragScalarN("##v", ImGuiDataType_Float, p, n, 0.05f); break;
            case dyn::F64:  edited |= ImGui::DragScalarN("##v", ImGuiDataType_Double, p, n, 0.05f); break;
            case dyn::I32:  edited |= ImGui::DragScalarN("##v", ImGuiDataType_S32, p, n); break;
            case dyn::U32:  edited |= ImGui::DragScalarN("##v", ImGuiDataType_U32, p, n); break;
            case dyn::I64:  edited |= ImGui::DragScalarN("##v", ImGuiDataType_S64, p, n); break;
            case dyn::U64:  edited |= ImGui::DragScalarN("##v", ImGuiDataType_U64, p, n); break;
            case dyn::I16:  edited |= ImGui::DragScalarN("##v", ImGuiDataType_S16, p, n); break;
            case dyn::U16:  edited |= ImGui::DragScalarN("##v", ImGuiDataType_U16, p, n); break;
            case dyn::I8:   edited |= ImGui::DragScalarN("##v", ImGuiDataType_S8, p, n); break;
            case dyn::U8:   edited |= ImGui::DragScalarN("##v", ImGuiDataType_U8, p, n); break;
            case dyn::Vec2: edited |= ImGui::DragScalarN("##v", ImGuiDataType_Float, p, 2 * n, 0.05f); break;
            case dyn::Vec3: edited |= ImGui::DragScalarN("##v", ImGuiDataType_Float, p, 3 * n, 0.05f); break;
            case dyn::Vec4: edited |= ImGui::DragScalarN("##v", ImGuiDataType_Float, p, 4 * n, 0.05f); break;
            case dyn::Bool32: {
                // Each value a uint32 that is 0 or 1 (the C API's BOOL32).
                for (int k = 0; k < n; ++k) {
                    uint32_t v;
                    std::memcpy(&v, p + 4 * k, 4);
                    bool b = v != 0;
                    if (k) ImGui::SameLine();
                    ImGui::PushID(k);
                    if (ImGui::Checkbox("##b", &b)) { v = b ? 1u : 0u; std::memcpy(p + 4 * k, &v, 4); edited = true; }
                    ImGui::PopID();
                }
                break;
            }
            case dyn::FixedString: {
                // f.count bytes, NUL included; the widget never writes past them.
                char* s = reinterpret_cast<char*>(p);
                s[f.count - 1] = '\0';
                edited |= ImGui::InputText("##v", s, f.count);
                break;
            }
            case dyn::Entity: {
                uint64_t id;
                std::memcpy(&id, p, 8);
                ImGui::TextDisabled(id ? "entity %llu" : "(none)", (unsigned long long)id);
                break;
            }
            case dyn::Blob:
                ImGui::TextDisabled("(bytes; set by the kit)");
                break;
            default:   // Quat, Mat4: shown by the kit's own tools, not here
                ImGui::TextDisabled("(not editable here)");
                break;
        }
        ImGui::PopID();
    }
    return edited;
}

inline void drawKitComponentSections(EngineContext& ctx, flecs::entity e) {
    flecs::world w = e.world();
    for (const EngInternalKitComponent& k : engInternalKitComponents(w)) {
        if (!ecs_has_id(w, e, k.id)) continue;
        ImGui::PushID((int)(uintptr_t)k.id);
        sectionHeader(k.name);
        if (k.flags & ENG_COMPONENT_TRANSIENT) ImGui::TextDisabled("runtime state: not saved with the scene");
        if (void* ptr = ecs_get_mut_id(w, e, k.id); ptr && drawKitFields(*k.fields, static_cast<uint8_t*>(ptr))) {
            ecs_modified_id(w, e, k.id);
            ctx.editor.sceneDirty = true;
        }
        ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.5f, 0.1f, 0.1f, 1.f));
        if (ImGui::Button((std::string("Remove ") + k.name).c_str(), {-1, 0})) {
            ecs_remove_id(w, e, k.id);
            ctx.editor.sceneDirty = true;
        }
        ImGui::PopStyleColor();
        ImGui::PopID();
    }

    // A scene's data this engine has not read: a C kit not run yet, or a
    // component from a newer engine or a provider not in this build. Saved
    // back unchanged.
    if (const UnknownComponents* u = e.try_get<UnknownComponents>(); u && !u->blobs.empty()) {
        sectionHeader("Kept components");
        for (const auto& [key, blob] : u->blobs) {
            ImGui::BulletText("%s", key.c_str());
            ImGui::SameLine();
            ImGui::TextDisabled("(not loaded here; press Play once if a kit adds it)");
        }
    }
}

} // namespace inspector_detail
