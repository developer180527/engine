#pragma once
// ── InspectorView — the selected entity's components on libgui (WO-105) ─────
// The libgui front end of the inspector; the ImGui one is
// panels/inspector_panel/. The same sections in the same order, over the same
// model (inspector_panel/model.h): Name and parent, Transform, Spinner, Mesh
// and Material, Camera, Light, RigidBody, Character Controller, Script,
// Animation, the reflected (kit) components, the C kits' components, and
// "+ Add Component". Every edit the ImGui inspector puts on the undo stack is
// put there here, one step per continuous edit (inspector_edits.h); what it
// does not undo (materials, Spinner, kit components) this does not either.
//
// A file dragged from the Assets panel drops onto the Script slot (a .lua, kept
// relative to the project root) and the Animation clip slot (bound to this
// entity's skeleton by bone name), as in the ImGui inspector; here each drop
// is an undo step.
#include "editor/libgui/panels/asset_drag.h"
#include "editor/libgui/panels/inspector_edits.h"
#include "editor/core/entity_link.h"
#include "editor/core/nav_tools.h"
#include "editor/panels/inspector_panel/model.h"

#include "animation/clip_library.h"
#include "animation/clip_registry.h"
#include "animation/skeleton_registry.h"
#include "capi/eng_internal.h"
#include "components/animator.h"
#include "components/camera.h"
#include "components/change_stream.h"
#include "components/character_controller.h"
#include "components/character_state.h"
#include "components/editor_addable.h"
#include "components/entity_id_util.h"
#include "components/light.h"
#include "components/made.h"
#include "components/mesh_renderer.h"
#include "components/name.h"
#include "components/rigid_body.h"
#include "components/script_component.h"
#include "components/skinned_mesh.h"
#include "components/spinner.h"
#include "core/transform.h"
#include "render/material.h"
#include "render/mesh.h"
#include "scene/dynamic_schema.h"
#include "scene/reflected_serde.h"
#include "scene/unknown_components.h"

#include <libgui.hpp>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <map>
#include <string>
#include <vector>

namespace edlg {

class InspectorView {
public:
    void draw(libgui::Ui& ui, EngineContext& ctx) {
        using libgui::grow; using libgui::Frame; using libgui::Layout;
        m_ui = &ui;
        m_ctx = &ctx;
        m_rects.clear();
        m_section.clear();
        m_edits.beginFrame();
        {
            auto _c = ui.container(libgui::id("inspector"),
                                   Layout::column().width(grow()).height(grow()).padding(10.0f).gap(6.0f),
                                   Frame::none().clip());
            flecs::entity e = ctx.editor.selected;
            if (!e.is_alive()) {
                ui.label_muted("(no entity selected)");
            } else {
                m_e = e;
                auto _s = ui.scroll_area("inspector_scroll");
                nameAndParent();
                transform();
                spinner();
                meshMaterial();
                camera();
                light();
                rigidBody();
                characterController();
                navigation();
                script();
                animation();
                reflectedComponents();
                kitComponents();
                addComponent();
            }
        }
        m_edits.endFrame(ctx);
        m_ui = nullptr;
        m_ctx = nullptr;
        m_e = {};
    }
    // Edit > Rename: the Name field takes the keyboard at the next draw.
    void focusName() { m_focusName = true; }

private:
    bool m_focusName = false;
    // ── Layout and widgets ────────────────────────────────────────────────────
    // A section is a titled column with its own id, which scopes its widgets'
    // labels (libgui's identity is container + label).
    libgui::ContainerGuard section(const char* title) {
        using libgui::fit; using libgui::grow; using libgui::Frame; using libgui::Layout;
        m_ui->space(4.0f);
        m_ui->section(title);
        m_section = title;
        const std::string key = std::string("insp:") + title;
        return m_ui->container(libgui_id_from_name(key.c_str()), Layout::column().width(grow()).height(fit()).gap(4.0f),
                               Frame::none());
    }
    libgui::ContainerGuard row(const char* key) {
        using libgui::fit; using libgui::grow; using libgui::Frame; using libgui::Layout;
        return m_ui->container(libgui::id(key), Layout::row().width(grow()).height(fit()).gap(6.0f).align(0, 1),
                               Frame::none());
    }

    // Numbers, undone one drag at a time. compKey nullptr: the Transform.
    LibguiResponse drag(const char* label, float& field, float speed, float lo, float hi, const char* compKey,
                        const char* desc) {
        return note(label, m_edits.edit(*m_ctx, m_e, compKey, desc, field,
                                        [&](float& v) { return m_ui->drag_value_range(label, v, speed, lo, hi); },
                                        [&](const float& v) { field = v; }));
    }
    LibguiResponse slider(const char* label, float& field, float lo, float hi, const char* compKey, const char* desc) {
        return note(label, m_edits.edit(*m_ctx, m_e, compKey, desc, field,
                                        [&](float& v) { return m_ui->slider(label, v, lo, hi); },
                                        [&](const float& v) { field = v; }));
    }
    // Where a field was drawn, as "Section.Label" (the panel test drags by it).
    LibguiResponse note(const std::string& label, const LibguiResponse& r) {
        m_rects[m_section + "." + label] = r.rect;
        return r;
    }

public:
    // Where an asset drag's value is turned back into a path (the Assets
    // panel's table); without one, nothing drops.
    void setAssetPaths(const AssetPaths* paths) { m_assetPaths = paths; }

    bool fieldRect(const std::string& key, LibguiRect& out) const {
        const auto it = m_rects.find(key);
        if (it == m_rects.end()) return false;
        out = it->second;
        return true;
    }

private:
    // A Vec3 as X, Y, Z in a labelled row; `write` gets the new value.
    template <class Write>
    void vec3(const char* label, Vec3 value, float speed, float lo, float hi, const char* compKey, const char* desc,
              Write&& write) {
        // The label on its own line and X, Y, Z below it: a field is never
        // narrower than its text, so three beside a label overflow a narrow
        // panel (libgui's C API has no shrink-below-content yet).
        m_ui->label(label);
        auto _r = row(label);
        static const char* kAxes[] = {"X", "Y", "Z"};
        for (int i = 0; i < 3; ++i) {
            float* axis = &value.x + i;
            note(std::string(label) + "." + kAxes[i],
                 m_edits.edit(*m_ctx, m_e, compKey, desc, *axis,
                              [&](float& v) { return m_ui->drag_value_range(kAxes[i], v, speed, lo, hi); },
                              [&](const float& v) { *axis = v; write(value); }));
        }
    }
    // A bool, one undo step a click.
    void check(const char* label, bool& field, const char* compKey, const char* desc) {
        m_edits.step(*m_ctx, m_e, compKey, desc, field, [&](bool& v) { m_ui->checkbox(label, v); },
                     [&](const bool& v) { field = v; });
    }
    // One of `names`, one undo step a choice. `get`/`set` map the field.
    template <class Get, class Set>
    void choice(const char* label, const char* const* names, uint64_t count, const char* compKey, const char* desc,
                Get&& get, Set&& set) {
        auto _r = row(label);
        m_ui->label(label);
        const uint64_t now = get();
        m_edits.step(*m_ctx, m_e, compKey, desc, now,
                     [&](uint64_t& v) { libgui_combo(m_ui->raw(), label, &v, names, count); },
                     [&](const uint64_t& v) { set(v); });
    }
    bool removeButton(const char* what) {
        const std::string text = std::string("Remove ") + what;
        return m_ui->button(text.c_str()).clicked;
    }
    // Remove a hand-written component with its undo step.
    template <class C> void removeWithUndo(const char* compKey, const char* what) {
        if (!removeButton(what)) return;
        m_ctx->editor.undoStack.pushComponentRemove(m_e, compKey, std::string("Remove ") + what);
        m_e.remove<C>();
        m_ctx->editor.sceneDirty = true;
    }

    // ── Sections ─────────────────────────────────────────────────────────────
    void nameAndParent() {
        flecs::entity e = m_e;
        if (e.has<Name>()) {
            // The field edits a copy, which becomes the Name as typed; the
            // undo step ends on Enter, Tab or a click away. Re-seeded when the
            // selection changes or nobody is typing, so an undo shows.
            const bool typing = m_nameEdit.active();
            if (m_nameFor != e || !typing) { m_nameFor = e; m_nameText = e.get<Name>().value; }
            auto _r = row("name_row");
            m_ui->label("Name");
            const LibguiTextResponse r = m_ui->text_input("inspector_name", m_nameText, "Name");
            if (m_focusName) { libgui_set_focus(m_ui->raw(), r.response.id); m_focusName = false; }
            if (r.response.focused && !typing) m_nameEdit.begin(e, "name");
            if (r.changed) e.get_mut<Name>().value = m_nameText;
            if (m_nameEdit.active() && (r.submitted || !r.response.focused)) m_nameEdit.commit(*m_ctx, "Rename");
            if (r.cancelled && m_nameEdit.active()) {
                m_nameEdit.commit(*m_ctx, "Rename");   // Escape: the field put back what was there
            }
        }
        // Game code made it (made.h): it is not saved, whatever is changed here.
        if (isMade(e)) {
            auto _r = row("made_row");
            m_ui->label_muted(e.has<Made>() ? "Made by code: not saved" : "Under something made by code: not saved");
        }
        flecs::entity par = e.target(flecs::ChildOf);
        if (par && par.is_alive()) {
            auto _r = row("parent_row");
            m_ui->label_muted("Parent");
            const Name* pn = par.try_get<Name>();
            m_ui->label(pn ? pn->value.c_str() : "?");
            if (m_ui->button("Clear").clicked) {
                const uint64_t opid = ensureEntityId(par);
                Transform otf{};
                if (const Transform* t = e.try_get<Transform>()) otf = *t;
                e.remove(flecs::ChildOf, flecs::Wildcard);
                Transform ntf{};
                if (const Transform* t = e.try_get<Transform>()) ntf = *t;
                m_ctx->editor.undoStack.pushReparent(e, opid, otf, 0, ntf);
                m_ctx->editor.sceneDirty = true;
            }
        }
    }

    void transform() {
        if (!m_e.has<Transform>()) return;
        auto _s = section("Transform");
        flecs::entity e = m_e;
        const Transform t = e.get<Transform>();
        auto put = [&](auto&& set) {
            set(e.get_mut<Transform>());
            changes::markChanged<Transform>(e);   // written in place (WO-072)
        };
        vec3("Position", {t.position.x, t.position.y, t.position.z}, 0.05f, -1e9f, 1e9f, nullptr, "",
             [&](const Vec3& v) { put([&](Transform& x) { x.position = {v.x, v.y, v.z}; }); });
        const bx::Vec3 eul = inspect::quatToEulerDeg(t.rotation);
        vec3("Rotation", {eul.x, eul.y, eul.z}, 0.5f, -1e9f, 1e9f, nullptr, "",
             [&](const Vec3& v) { put([&](Transform& x) { x.rotation = inspect::eulerDegToQuat({v.x, v.y, v.z}); }); });
        vec3("Scale", {t.scale.x, t.scale.y, t.scale.z}, 0.05f, 0.01f, 100.0f, nullptr, "",
             [&](const Vec3& v) { put([&](Transform& x) { x.scale = {v.x, v.y, v.z}; }); });
    }

    void spinner() {
        if (!m_e.has<Spinner>()) return;
        auto _s = section("Spinner");
        Spinner& s = m_e.get_mut<Spinner>();   // not saved with a scene, so not undone (as ImGui)
        m_ui->drag_value("Yaw speed", s.speedYaw, 0.05f);
        m_ui->drag_value("Pitch speed", s.speedPitch, 0.05f);
    }

    void meshMaterial() {
        EngineContext& ctx = *m_ctx;
        flecs::entity e = m_e;
        if (!e.has<MeshRenderer>()) {
            // An authored mesh that did not load: say so, rather than look empty.
            const inspect::MissingMesh mm = inspect::missingMesh(e);
            if (mm.path.empty()) return;
            auto _s = section("Mesh Renderer");
            if (mm.loading) {
                m_ui->label_muted(("Loading  " + mm.path).c_str());
            } else {
                m_ui->label(("Mesh missing: " + mm.path).c_str());
                m_ui->label_muted(mm.reason.c_str());
                m_ui->label_muted("The reference is kept and saved unchanged.");
            }
            return;
        }
        const Mesh* mesh = nullptr;
        {
            auto _s = section("Mesh Renderer");
            const MeshRenderer& mr = e.get<MeshRenderer>();
            char line[96];
            std::snprintf(line, sizeof line, "Handle  %u", mr.mesh.id);
            m_ui->label_muted(line);
            mesh = ctx.assets.getMesh(mr.mesh);
            if (mesh) {
                std::snprintf(line, sizeof line, "Indices  %u", mesh->indexCount);
                m_ui->label_muted(line);
                if (!mesh->submeshes.empty()) {
                    std::snprintf(line, sizeof line, "Submeshes  %zu", mesh->submeshes.size());
                    m_ui->label_muted(line);
                }
            }
        }
        MeshRenderer& mr = e.get_mut<MeshRenderer>();
        const MaterialHandle h = mr.materialOverride.valid() ? mr.materialOverride
                                                             : (mesh ? mesh->material : MaterialHandle{});
        Material* mat = h.valid() ? const_cast<Material*>(ctx.materials.getMaterial(h)) : nullptr;
        if (!mat) return;   // a primitive may have none
        auto _s = section("Material");
        {
            auto _r = row("mat_share");
            if (!mr.materialOverride.valid()) {
                m_ui->label("Shared");
                m_ui->label_muted("(edits affect all instances)");
                if (m_ui->button("Make Unique").clicked) {
                    Material copy = *mat;
                    mr.materialOverride = ctx.materials.addMaterial(std::move(copy));
                    changes::markChanged<MeshRenderer>(e);
                    mat = const_cast<Material*>(ctx.materials.getMaterial(mr.materialOverride));
                    ctx.editor.sceneDirty = true;
                }
            } else {
                m_ui->label("Override");
                if (m_ui->button("Revert").clicked) {
                    mr.materialOverride = {};
                    changes::markChanged<MeshRenderer>(e);
                    ctx.editor.sceneDirty = true;
                    // A kept name would come back on save (unresolved_mesh.h).
                    // Last: removing it moves the entity, and mr with it.
                    if (e.has<UnresolvedMaterial>()) e.remove<UnresolvedMaterial>();
                    return;
                }
            }
        }
        // The widgets write the uniform block the renderer uploads. A null is
        // a parameter this material's shader does not declare: said, not drawn.
        // Material edits are not undone (as ImGui); they make the scene dirty.
        if (float* color = mat->baseColorFactor()) {
            auto _r = row("mat_color");
            m_ui->label("Base Color");
            if (m_edits.color(*m_ui, ctx, e, "mat_base_color", color, 4, "meshRenderer", "Edit material"))
                ctx.editor.sceneDirty = true;
        } else {
            m_ui->label_muted(("Base Color: not declared by \"" + mat->shaderName + "\"").c_str());
        }
        auto unit = [&](const char* label, float* v) {
            if (!v) { m_ui->label_muted((std::string(label) + ": not declared").c_str()); return; }
            const float before = *v;
            m_ui->slider(label, *v, 0.0f, 1.0f);
            if (*v != before) ctx.editor.sceneDirty = true;
        };
        unit("Roughness", mat->roughness());
        unit("Metallic", mat->metallic());
        m_ui->label_muted("Textures");
        auto tex = [&](const char* slot, bool loaded, const std::string& name) {
            std::string s = std::string(slot) + (loaded ? "  " + name : "  -  none");
            loaded ? m_ui->label(s.c_str()) : m_ui->label_muted(s.c_str());
        };
        tex("Albedo", mat->textureAt(0).valid(), mat->baseColorName);
        tex("Normal Map", mat->textureAt(1).valid(), mat->normalMapName);
    }

    void camera() {
        if (!m_e.has<Camera>()) return;
        auto _s = section("Camera");
        Camera& cam = m_e.get_mut<Camera>();
        {
            auto _r = row("cam_primary");
            check("Primary", cam.isPrimary, "camera", "Toggle primary camera");
            if (cam.isPrimary) m_ui->label_muted("Game Camera");
        }
        static const char* kProj[] = {"Perspective", "Orthographic"};
        choice("Projection", kProj, 2, "camera", "Change projection", [&] { return (uint64_t)cam.projection; },
               [&](uint64_t v) { cam.projection = (ProjectionType)v; });
        if (cam.projection == ProjectionType::Perspective) slider("FOV", cam.fov, 10.0f, 170.0f, "camera", "Edit FOV");
        else drag("Size", cam.orthoSize, 0.1f, 0.1f, 1000.0f, "camera", "Edit ortho size");
        drag("Near", cam.nearPlane, 0.001f, 0.001f, 100.0f, "camera", "Edit near plane");
        drag("Far", cam.farPlane, 1.0f, 1.0f, 100000.0f, "camera", "Edit far plane");
        auto _r = row("cam_clear");
        m_ui->label("Clear");
        m_edits.color(*m_ui, *m_ctx, m_e, "cam_clear_color", cam.clearColor, 4, "camera", "Edit clear color");
    }

    void light() {
        if (!m_e.has<Light>()) return;
        auto _s = section("Light");
        Light& lt = m_e.get_mut<Light>();
        static const char* kTypes[] = {"Directional", "Point", "Spot"};
        choice("Type", kTypes, 3, "light", "Change Light type", [&] { return (uint64_t)lt.type; },
               [&](uint64_t v) { lt.type = (LightType)v; });
        {
            auto _r = row("light_temp");
            check("Use Temperature", lt.useTemperature, "light", "Toggle temperature mode");
            m_ui->label_muted(lt.useTemperature ? "Kelvin" : "RGB");
        }
        if (lt.useTemperature) {
            slider("Kelvin", lt.temperatureK, 1500.0f, 15000.0f, "light", "Edit Light");
            auto _r = row("light_tint");
            m_ui->label("Tint");
            m_edits.color(*m_ui, *m_ctx, m_e, "light_tint", &lt.color.x, 3, "light", "Edit Light");
        } else {
            auto _r = row("light_color");
            m_ui->label("Color");
            m_edits.color(*m_ui, *m_ctx, m_e, "light_color", &lt.color.x, 3, "light", "Edit Light");
        }
        slider("Intensity", lt.intensity, 0.0f, lt.type == LightType::Directional ? 10.0f : 100.0f, "light",
               "Edit Light");
        if (lt.type != LightType::Directional) drag("Range", lt.range, 0.1f, 0.1f, 1000.0f, "light", "Edit Light");
        if (lt.type == LightType::Spot) {
            slider("Inner", lt.spotInner, 0.0f, lt.spotOuter, "light", "Edit Light");
            slider("Outer", lt.spotOuter, lt.spotInner, 89.0f, "light", "Edit Light");
            m_ui->label_muted("(cone approximate until spot shading lands)");
        }
        {
            auto _r = row("light_shadows");
            check("Shadows", lt.castShadows, "light", "Toggle shadows");
            if (lt.type != LightType::Directional) m_ui->label_muted("(directional only)");
        }
        removeWithUndo<Light>("light", "Light");
    }

    void rigidBody() {
        if (!m_e.has<RigidBody>()) return;
        auto _s = section("RigidBody");
        EngineContext& ctx = *m_ctx;
        RigidBody& rb = m_e.get_mut<RigidBody>();
        static const char* kTypes[] = {"Static", "Kinematic", "Dynamic"};
        choice("Body Type", kTypes, 3, "rigidBody", "Change body type", [&] { return (uint64_t)rb.bodyType; },
               [&](uint64_t v) { rb.bodyType = (PhysicsBodyType)v; });
        static const char* kShapes[] = {"Box", "Sphere", "Capsule"};
        choice("Shape", kShapes, 3, "rigidBody", "Change physics shape", [&] { return (uint64_t)rb.shape; },
               [&](uint64_t v) { rb.shape = (PhysicsShape)v; });
        check("Sensor", rb.sensor, "rigidBody", "Make body a sensor");   // a trigger volume (WO-126)
        check("Fit Mesh", rb.fitToMesh, "rigidBody", "Fit body to mesh");
        // Fit to mesh (WO-124): the sizes come from the mesh, shown, not edited.
        bool fitted = false;
        if (rb.fitToMesh)
            if (const MeshRenderer* mr = m_e.try_get<MeshRenderer>()) {
                bx::Vec3 lo{0, 0, 0}, hi{0, 0, 0};
                RigidBody f = rb;
                if (ctx.assets.meshBounds(mr->mesh, lo, hi) && fitRigidBodyToBounds(f, lo, hi)) {
                    fitted = true;
                    if (std::memcmp(&f, &rb, sizeof f) != 0) { rb = f; ctx.editor.sceneDirty = true; }
                }
            }
        if (rb.fitToMesh && !fitted) m_ui->label_muted("no mesh bounds: the sizes below are used");
        {
            auto _e = m_ui->enabled(!fitted);
            if (rb.shape == PhysicsShape::Box) {
                vec3("Half Extent", rb.halfExtent, 0.01f, 0.01f, 100.0f, "rigidBody", "Edit RigidBody",
                     [&](const Vec3& v) { rb.halfExtent = v; });
            } else {
                drag("Radius", rb.radius, 0.01f, 0.01f, 100.0f, "rigidBody", "Edit RigidBody");
                if (rb.shape == PhysicsShape::Capsule)
                    drag("Half Height", rb.halfHeight, 0.01f, 0.01f, 100.0f, "rigidBody", "Edit RigidBody");
            }
            vec3("Center", rb.center, 0.01f, -100.0f, 100.0f, "rigidBody", "Edit RigidBody",
                 [&](const Vec3& v) { rb.center = v; });
        }
        if (rb.bodyType == PhysicsBodyType::Dynamic) {
            drag("Mass", rb.mass, 0.1f, 0.01f, 10000.0f, "rigidBody", "Edit RigidBody");
            check("Use Gravity", rb.useGravity, "rigidBody", "Toggle gravity");
        }
        slider("Restitution", rb.restitution, 0.0f, 1.0f, "rigidBody", "Edit RigidBody");
        slider("Friction", rb.friction, 0.0f, 1.0f, "rigidBody", "Edit RigidBody");
        removeWithUndo<RigidBody>("rigidBody", "RigidBody");
    }

    // The scene's navigation mesh (WO-125): its agent, whether it is stale,
    // and Bake, which rebakes it from the static bodies, one undo step.
    void navigation() {
        if (!m_e.has<NavMesh>()) return;
        auto _s = section("Navigation");
        NavMesh& nm = m_e.get_mut<NavMesh>();
        const char* k = "navMesh";
        drag("Agent Radius", nm.agentRadius, 0.01f, 0.05f, 10.0f, k, "Edit Navigation");
        drag("Agent Height", nm.agentHeight, 0.01f, 0.1f, 20.0f, k, "Edit Navigation");
        drag("Max Climb", nm.agentMaxClimb, 0.01f, 0.0f, 10.0f, k, "Edit Navigation");
        slider("Max Slope", nm.agentMaxSlope, 1.0f, 89.0f, k, "Edit Navigation");
        drag("Cell Size", nm.cellSize, 0.01f, 0.05f, 5.0f, k, "Edit Navigation");
        if (nm.mesh.empty()) m_ui->label_muted("not baked");
        else {
            const std::string text = std::to_string(nm.polygons) + " polygons";
            m_ui->label(text.c_str());
            flecs::world w = m_e.world();
            if (navt::stale(w, nm)) m_ui->label_muted("stale: the static bodies or agent changed since");
        }
        if (note("Bake", m_ui->button("Bake")).clicked) {
            EngineContext& ctx = *m_ctx;
            std::string why;
            const navbake::BoundsFn bounds = [&ctx](uint32_t mesh, float lo[3], float hi[3]) {
                bx::Vec3 a{0, 0, 0}, b{0, 0, 0};
                if (!ctx.assets.meshBounds(MeshHandle{mesh}, a, b)) return false;
                lo[0] = a.x; lo[1] = a.y; lo[2] = a.z;
                hi[0] = b.x; hi[1] = b.y; hi[2] = b.z;
                return true;
            };
            flecs::world w = m_e.world();
            if (!navt::bake(w, ctx.editor, bounds, &why)) LOG_WARN("Nav", "Bake: %s", why.c_str());
            return;   // the component was replaced
        }
        removeWithUndo<NavMesh>(k, "Navigation");
    }

    void characterController() {
        if (!m_e.has<CharacterController>()) return;
        auto _s = section("Character Controller");
        CharacterController& cc = m_e.get_mut<CharacterController>();
        const char* k = "characterController";
        drag("Radius", cc.radius, 0.01f, 0.05f, 5.0f, k, "Edit Character");
        drag("Height", cc.height, 0.01f, 0.1f, 10.0f, k, "Edit Character");
        slider("Max Slope", cc.maxSlopeDeg, 0.0f, 80.0f, k, "Edit Character");
        drag("Step Up", cc.stepHeight, 0.01f, 0.0f, 2.0f, k, "Edit Character");
        drag("Mass", cc.mass, 1.0f, 1.0f, 1000.0f, k, "Edit Character");
        drag("Gravity x", cc.gravityScale, 0.05f, 0.0f, 5.0f, k, "Edit Character");
        drag("Foot Offset", cc.footOffset, 0.01f, -5.0f, 5.0f, k, "Edit Character");
        if (const CharacterState* cs = m_e.try_get<CharacterState>())
            m_ui->label_muted(cs->grounded ? "Grounded: yes" : "Grounded: no");
        removeWithUndo<CharacterController>(k, "Character Controller");
    }

    // The innermost container as an asset drop zone, noted as `key`: the
    // path dropped on it this frame, or nullptr.
    const std::string* dropped(const char* key) {
        LibguiDropZone z{};
        const char* kinds[] = {kAssetDrag};
        libgui_drop_zone(m_ui->raw(), kinds, 1, &z);
        m_rects[key] = z.rect;
        return z.dropped && m_assetPaths ? m_assetPaths->find(z.value) : nullptr;
    }

    // A clip file onto the Animator: bound to this entity's skeleton by bone
    // name now if the skeleton is loaded, else when the scene loads. One step.
    void assignClip(Animator& anim, const std::string& path, bool hasSkin) {
        EngineContext& ctx = *m_ctx;
        const nlohmann::json before = UndoStack::snapshotComponent(m_e, "animator");
        anim.clipPath = path;
        anim.time = 0.0f;
        if (ctx.clipLibrary && ctx.skeletons && ctx.clips && hasSkin) {
            const SkinnedMesh& sm = m_e.get<SkinnedMesh>();
            if (const Skeleton* sk = ctx.skeletons->get(sm.skeleton)) {
                const AnimClipHandle h = ctx.clipLibrary->load(path, sm.skeleton, *sk, *ctx.clips);
                if (h.valid()) { anim.clip = h; anim.playing = true; }
            }
        }
        ctx.editor.undoStack.pushPropertyEdit(m_e, "animator", before, UndoStack::snapshotComponent(m_e, "animator"),
                                              "Assign clip asset");
        ctx.editor.sceneDirty = true;
    }

    void script() {
        if (!m_e.has<ScriptComponent>()) return;
        namespace fs = std::filesystem;
        auto _s = section("Script");
        EngineContext& ctx = *m_ctx;
        ScriptComponent& sc = m_e.get_mut<ScriptComponent>();
        m_ui->label_muted("Path (relative to project root)");
        const bool typing = m_scriptEdit.active();
        if (m_scriptFor != m_e || !typing) { m_scriptFor = m_e; m_scriptText = sc.scriptPath; }
        {
            // The field's own container is the drop zone: a .lua from Assets.
            auto _d = row("script_drop");
            const LibguiTextResponse r = m_ui->text_input("script_path", m_scriptText, "scripts/thing.lua");
            if (r.response.focused && !typing) m_scriptEdit.begin(m_e, "script");
            if (r.changed) sc.scriptPath = m_scriptText;
            if (m_scriptEdit.active() && (r.submitted || r.cancelled || !r.response.focused))
                m_scriptEdit.commit(ctx, "Edit script path");
            if (const std::string* path = dropped("Script.Drop"); path && fs::path(*path).extension() == ".lua") {
                std::error_code ec;
                const fs::path rel = fs::relative(*path, ctx.project.projectRoot, ec);
                if (!ec)
                    m_edits.step(ctx, m_e, "script", "Assign script", 0, [](int& v) { v = 1; },
                                 [&](const int&) { sc.scriptPath = rel.generic_string(); });
            }
        }
        bool found = false;
        if (!sc.scriptPath.empty()) {
            std::error_code ec;
            found = fs::is_regular_file(ctx.project.projectRoot / sc.scriptPath, ec);
        }
        if (sc.scriptPath.empty()) m_ui->label_muted("Drag a .lua here, or Pick");
        else m_ui->label(found ? "Found" : "Not found at this path");
        if (auto [open, _m] = m_ui->menu("Pick..."); open) {
            if (!m_scriptsListed) { m_scripts = luaScripts(ctx.project.projectRoot); m_scriptsListed = true; }
            if (m_scripts.empty()) m_ui->label_muted("(no .lua files in the project)");
            for (const std::string& p : m_scripts)
                if (m_ui->menu_item(p.c_str()).clicked)
                    m_edits.step(ctx, m_e, "script", "Pick script", 0, [](int& v) { v = 1; },
                                 [&](const int&) { sc.scriptPath = p; });
        } else {
            m_scriptsListed = false;   // listed again the next time it opens
        }
        removeWithUndo<ScriptComponent>("script", "Script");
    }

    void animation() {
        const bool hasSkin = m_e.has<SkinnedMesh>();
        const bool hasAnim = m_e.has<Animator>();
        if (!hasSkin && !hasAnim) return;
        auto _s = section("Animation");
        EngineContext& ctx = *m_ctx;
        char line[160];
        if (hasSkin) {
            const SkinnedMesh& skin = m_e.get<SkinnedMesh>();
            int bones = 0;
            const Skeleton* skel = ctx.skeletons && skin.skeleton.valid() ? ctx.skeletons->get(skin.skeleton) : nullptr;
            if (skel) bones = skel->boneCount();
            std::snprintf(line, sizeof line, "Skeleton  handle=%u  %s  %d bones", skin.skeleton.id,
                          skel ? "(loaded)" : "(none)", bones);
            m_ui->label_muted(line);
            m_ui->label_muted(skin.hasSkinMatrices ? "Skin  active" : "Skin  bind pose");
        }
        if (hasAnim) {
            Animator& anim = m_e.get_mut<Animator>();
            const AnimClip* clip = ctx.clips && anim.clip.valid() ? ctx.clips->get(anim.clip) : nullptr;
            const float duration = clip ? clip->duration : 0.0f;
            const char* name = clip ? (clip->name.empty() ? "(unnamed)" : clip->name.c_str()) : "(none)";
            if (duration > 0) std::snprintf(line, sizeof line, "Clip  %s  (%.2fs)", name, duration);
            else std::snprintf(line, sizeof line, "Clip  %s", name);
            m_ui->label_muted(line);
            {
                // The row is the drop zone: an animation file from Assets.
                auto _r = row("anim_clip_asset");
                m_ui->label("Clip asset");
                if (const std::string* path = dropped("Animation.Drop")) assignClip(anim, *path, hasSkin);
                m_ui->label_muted(anim.clipPath.empty() ? "(drop an animation file here)"
                                                        : std::filesystem::path(anim.clipPath).filename().string().c_str());
                if (!anim.clipPath.empty() && m_ui->button("Clear").clicked) {
                    const nlohmann::json before = UndoStack::snapshotComponent(m_e, "animator");
                    anim.clipPath.clear();
                    anim.clip = {};
                    ctx.editor.undoStack.pushPropertyEdit(m_e, "animator", before,
                                                          UndoStack::snapshotComponent(m_e, "animator"),
                                                          "Clear clip asset");
                    ctx.editor.sceneDirty = true;
                }
            }
            {
                auto _r = row("anim_playback");
                m_edits.step(ctx, m_e, "animator", "Toggle animation playback", anim.playing,
                             [&](bool& v) { if (m_ui->button(v ? "Pause" : "Play").clicked) v = !v; },
                             [&](const bool& v) { anim.playing = v; });
                m_edits.step(ctx, m_e, "animator", "Reset animation time", anim.time,
                             [&](float& v) { if (m_ui->button("Reset").clicked) v = 0.0f; },
                             [&](const float& v) { anim.time = v; });
                check("Loop", anim.looping, "animator", "Toggle animation looping");
            }
            if (duration > 0) slider("Time", anim.time, 0.0f, duration, "animator", "Scrub animation time");
            else drag("Time", anim.time, 0.01f, 0.0f, 100.0f, "animator", "Scrub animation time");
            slider("Speed", anim.speed, -2.0f, 4.0f, "animator", "Change animation speed");
            slider("Fade", anim.fade, 0.0f, 1.0f, "animator", "Change crossfade duration");
            removeWithUndo<Animator>("animator", "Animator");
        }
        if (hasSkin && removeButton("SkinnedMesh")) {
            ctx.editor.undoStack.pushComponentRemove(m_e, "skinnedMesh", "Remove SkinnedMesh");
            m_e.remove<SkinnedMesh>();
            if (m_e.has<Animator>()) {   // it depends on the skin
                ctx.editor.undoStack.pushComponentRemove(m_e, "animator", "Remove Animator");
                m_e.remove<Animator>();
            }
            ctx.editor.sceneDirty = true;
        }
    }

    // Meta-registered (kit) components: one widget a field, from the schema.
    // Not undone yet, as in ImGui (the undo snapshot is keyed to the
    // hand-written components).
    void reflectedComponents() {
        flecs::world w = m_e.world();
        for (const inspect::ReflectedComponent& rc : inspect::reflectedComponents(m_e)) {
            auto _s = section(rc.path.c_str());
            void* base = inspect::componentPtr(m_e, rc.type);
            if (!base) continue;
            bool edited = false;
            int i = 0;
            inspect::forEachField(w, rc.type, base, [&](const inspect::Field& f) {
                const std::string key = rc.path + "#" + std::to_string(i++);
                using libgui::fit; using libgui::grow; using libgui::Frame; using libgui::Layout;
                auto _r = m_ui->container(libgui_id_from_name(key.c_str()),
                                          Layout::row().width(grow()).height(fit()).gap(6.0f).align(0, 1)
                                              .padding(12.0f * f.depth, 0, 0, 0),
                                          Frame::none());
                edited |= field(f.name, f.kind, f.ptr);
            });
            if (edited) inspect::markEdited(*m_ctx, m_e, rc.type);
            if (removeButton(rc.path.c_str())) inspect::removeComponent(*m_ctx, m_e, rc.type);
        }
        const auto pending = inspect::pendingComponents(m_e);
        if (!pending.empty()) {
            auto _s = section("Pending components");
            for (const auto& path : pending) m_ui->label_muted((path + "  (kit not loaded: press Play once)").c_str());
        }
    }
    // One reflected field. True if it changed.
    bool field(const char* name, inspect::FieldKind kind, void* p) {
        using K = inspect::FieldKind;
        auto number = [&](double current, auto&& store) {
            float v = (float)current;
            m_ui->drag_value(name, v, 0.05f);
            if ((double)v == current) return false;
            store(v);
            return true;
        };
        switch (kind) {
        case K::F32: return number(*(float*)p, [&](float v) { *(float*)p = v; });
        case K::F64: return number(*(double*)p, [&](float v) { *(double*)p = v; });
        case K::I32: return number(*(int32_t*)p, [&](float v) { *(int32_t*)p = (int32_t)std::lround(v); });
        case K::U32: return number(*(uint32_t*)p, [&](float v) { *(uint32_t*)p = (uint32_t)std::max(0L, std::lround(v)); });
        case K::I64: return number((double)*(int64_t*)p, [&](float v) { *(int64_t*)p = std::llround(v); });
        case K::U64: return number((double)*(uint64_t*)p,
                                   [&](float v) { *(uint64_t*)p = (uint64_t)std::max(0LL, std::llround(v)); });
        case K::Bool: {
            bool b = *(bool*)p;
            if (!m_ui->checkbox(name, b).clicked || b == *(bool*)p) return false;
            *(bool*)p = b;
            return true;
        }
        case K::Struct: m_ui->label(name); return false;
        case K::Unsupported: m_ui->label_muted((std::string(name) + "  (unsupported type)").c_str()); return false;
        }
        return false;
    }

    // C kits' components (engRegisterComponent): fields from the kit's list.
    void kitComponents() {
        namespace dyn = EntitySerde::dyn;
        flecs::world w = m_e.world();
        for (const EngInternalKitComponent& k : engInternalKitComponents(w)) {
            if (!ecs_has_id(w, m_e, k.id)) continue;
            auto _s = section(k.name);
            if (k.flags & ENG_COMPONENT_TRANSIENT) m_ui->label_muted("runtime state: not saved with the scene");
            bool edited = false;
            if (uint8_t* base = static_cast<uint8_t*>(ecs_get_mut_id(w, m_e, k.id))) {
                int fi = 0;
                for (const EntitySerde::DynamicField& f : *k.fields) {
                    const std::string key = std::string(k.name) + "#" + std::to_string(fi++);
                    auto _r = row(key.c_str());
                    m_ui->label(f.name.c_str());
                    // A link set moves entities between tables: base is stale
                    // after one, and the rest are drawn next frame.
                    if (f.type == dyn::Entity) { if (entityLinks(k, f)) break; continue; }
                    edited |= kitField(f, base + f.offset);
                }
            }
            if (edited) {
                ecs_modified_id(w, m_e, k.id);
                m_ctx->editor.sceneDirty = true;
            }
            if (removeButton(k.name)) {
                ecs_remove_id(w, m_e, k.id);
                m_ctx->editor.sceneDirty = true;
            }
        }
        // A scene's data this build has not read: kept and saved back unchanged.
        if (const UnknownComponents* u = m_e.try_get<UnknownComponents>(); u && !u->blobs.empty()) {
            auto _s = section("Kept components");
            for (const auto& [key, blob] : u->blobs)
                m_ui->label_muted((key + "  (not loaded here; press Play once if a kit adds it)").c_str());
        }
    }
    // A field naming another entity (WO-126): its target's name, a hierarchy
    // row dropped on it to set it, Select to go there and Clear, each set one
    // undo step. Noted as "<component>.<field>.Link" ("[i]" before ".Link"
    // for one of several). True if one was set.
    static constexpr const char* kEntityDrag = "entity";   // HierarchyView's rows
    bool entityLinks(const EngInternalKitComponent& k, const EntitySerde::DynamicField& f) {
        flecs::world w = m_e.world();
        const uint32_t n = f.count ? f.count : 1;
        for (uint32_t i = 0; i < n; ++i) {
            const uint32_t at = f.offset + 8 * i;
            const std::string name = std::string(k.name) + "." + f.name + (n > 1 ? "[" + std::to_string(i) + "]" : "");
            const std::string rk = name + ".Link";
            const auto* slot = static_cast<const uint8_t*>(ecs_get_id(w, m_e, k.id)) + at;
            const flecs::entity to = elink::target(w, slot);
            uint64_t raw = 0;
            std::memcpy(&raw, slot, 8);
            flecs::entity set;
            bool clear = false;
            {
                using libgui::fit; using libgui::grow; using libgui::Frame; using libgui::Layout;
                auto _c = m_ui->container(libgui_id_from_name(rk.c_str()),
                                          Layout::row().width(grow()).height(fit()).gap(6.0f).align(0, 1), Frame::none());
                if (to) m_ui->label(elink::label(w, slot).c_str());
                else m_ui->label_muted((elink::label(w, slot) + "  (drop an entity here)").c_str());
                if (to && m_ui->button("Select").clicked) m_ctx->editor.selected = to;
                if (raw && m_ui->button("Clear").clicked) clear = true;
                LibguiDropZone z{};
                const char* kinds[] = {kEntityDrag};
                libgui_drop_zone(m_ui->raw(), kinds, 1, &z);
                m_rects[rk] = z.rect;
                if (z.dropped && ecs_is_valid(w.c_ptr(), z.value) && ecs_is_alive(w.c_ptr(), z.value)) set = w.entity(z.value);
            }
            if (set && elink::set(m_ctx->editor, m_e, k.name, k.id, at, set, "Link " + name)) return true;
            if (clear && elink::set(m_ctx->editor, m_e, k.name, k.id, at, flecs::entity{}, "Unlink " + name)) return true;
        }
        return false;
    }

    bool kitField(const EntitySerde::DynamicField& f, uint8_t* p) {
        namespace dyn = EntitySerde::dyn;
        const uint32_t n = f.count ? f.count : 1;
        static const char* kLanes[] = {"x", "y", "z", "w"};
        bool edited = false;
        // Scalars as numbers: read and written through a double.
        auto scalars = [&](uint32_t size, uint32_t count, auto&& get, auto&& set) {
            for (uint32_t i = 0; i < count; ++i) {
                const double cur = get(p + size * i);
                float v = (float)cur;
                // Labels are the widgets' identity in this row: x y z w, or the index.
                const std::string label = count == 1 ? std::string("value")
                                        : count <= 4 ? std::string(kLanes[i]) : std::to_string(i);
                m_ui->drag_value(label.c_str(), v, 0.05f);
                if ((double)v != cur) { set(p + size * i, v); edited = true; }
            }
        };
        auto num = [&](auto zero, uint32_t count) {
            using T = decltype(zero);
            scalars(sizeof(T), count,
                    [](const uint8_t* q) { T x; std::memcpy(&x, q, sizeof x); return (double)x; },
                    [](uint8_t* q, float v) {
                        T x = std::is_floating_point_v<T> ? (T)v : (T)std::llround(v);
                        std::memcpy(q, &x, sizeof x);
                    });
        };
        switch (f.type) {
        case dyn::F32: num(0.0f, n); break;
        case dyn::F64: num(0.0, n); break;
        case dyn::I32: num(int32_t{}, n); break;
        case dyn::U32: num(uint32_t{}, n); break;
        case dyn::I64: num(int64_t{}, n); break;
        case dyn::U64: num(uint64_t{}, n); break;
        case dyn::I16: num(int16_t{}, n); break;
        case dyn::U16: num(uint16_t{}, n); break;
        case dyn::I8: num(int8_t{}, n); break;
        case dyn::U8: num(uint8_t{}, n); break;
        case dyn::Vec2: num(0.0f, 2 * n); break;
        case dyn::Vec3: num(0.0f, 3 * n); break;
        case dyn::Vec4: num(0.0f, 4 * n); break;
        case dyn::Bool32:
            for (uint32_t i = 0; i < n; ++i) {
                uint32_t v;
                std::memcpy(&v, p + 4 * i, 4);
                bool b = v != 0;
                const std::string label = n > 1 ? std::to_string(i) : std::string("on");
                if (m_ui->checkbox(label.c_str(), b).clicked && b != (v != 0)) {
                    v = b ? 1u : 0u;
                    std::memcpy(p + 4 * i, &v, 4);
                    edited = true;
                }
            }
            break;
        case dyn::FixedString: {
            // f.count bytes, NUL included: never written past.
            char* s = reinterpret_cast<char*>(p);
            s[f.count - 1] = '\0';
            std::string text = s;
            const LibguiTextResponse r = m_ui->text_input("text", text, "");
            if (r.changed) {
                const size_t len = std::min<size_t>(text.size(), f.count - 1);
                std::memcpy(s, text.data(), len);
                s[len] = '\0';
                edited = true;
            }
            break;
        }
        case dyn::Blob: m_ui->label_muted("(bytes; set by the kit)"); break;
        default: m_ui->label_muted("(not editable here)"); break;   // Quat, Mat4
        }
        return edited;
    }

    // ── + Add Component ─────────────────────────────────────────────────────
    // The components the entity can still take, as the ImGui menu lists
    // them, filtered by what is typed.
    struct Addable {
        const char* label;
        const char* key;   // the undo key
        bool (*canAdd)(flecs::entity);
        void (*add)(flecs::entity);
    };
    static const std::vector<Addable>& addables() {
        static const std::vector<Addable> list = {
            {"Light", "light", [](flecs::entity e) { return !e.has<Light>(); },
             [](flecs::entity e) { e.set<Light>({}); }},
            {"Rigid Body", "rigidBody", [](flecs::entity e) { return !e.has<RigidBody>() && !e.has<CharacterController>(); },
             [](flecs::entity e) { e.set<RigidBody>({}); }},
            {"Character Controller", "characterController",
             [](flecs::entity e) { return !e.has<CharacterController>() && !e.has<RigidBody>(); },
             [](flecs::entity e) { e.set<CharacterController>({}); }},
            {"Animator", "animator", [](flecs::entity e) { return !e.has<Animator>(); },
             [](flecs::entity e) { e.set<Animator>({}); }},
            {"Script", "script", [](flecs::entity e) { return !e.has<ScriptComponent>(); },
             [](flecs::entity e) { e.set<ScriptComponent>({}); }},
        };
        return list;
    }
    static bool matches(const std::string& label, const std::string& filter) {
        if (filter.empty()) return true;
        std::string h = label, n = filter;
        for (char& c : h) c = (char)std::tolower((unsigned char)c);
        for (char& c : n) c = (char)std::tolower((unsigned char)c);
        return h.find(n) != std::string::npos;
    }
    void addComponent() {
        EngineContext& ctx = *m_ctx;
        flecs::entity e = m_e;
        m_ui->space(8.0f);
        m_ui->separator();
        auto [open, _m] = m_ui->menu("+ Add Component");
        if (!open) { m_addFilter.clear(); return; }
        m_ui->text_input("add_component_search", m_addFilter, "Search...");
        m_ui->menu_separator();
        bool any = false;
        for (const Addable& c : addables()) {
            if (!c.canAdd(e) || !matches(c.label, m_addFilter)) continue;
            any = true;
            if (m_ui->menu_item(c.label).clicked) {
                c.add(e);
                ctx.editor.undoStack.pushComponentAdd(e, c.key, std::string("Add ") + c.label);
                ctx.editor.sceneDirty = true;
            }
        }
        // Reflected components marked EditorAddable (a kit's, after its first
        // Play): added with defaults, not undone yet (as ImGui).
        flecs::world w = e.world();
        std::vector<flecs::entity> reflectedAddable;
        w.query_builder().with<EditorAddable>().with<flecs::Struct>().build().each([&](flecs::entity comp) {
            const std::string path = reflected::componentPath(comp);
            if (reflected::isHandwritten(path) || ecs_has_id(w, e, comp) || !matches(path, m_addFilter)) return;
            reflectedAddable.push_back(comp);
        });
        for (flecs::entity comp : reflectedAddable) {
            any = true;
            if (m_ui->menu_item(reflected::componentPath(comp).c_str()).clicked) {
                ecs_add_id(w, e, comp);
                ctx.editor.sceneDirty = true;
            }
        }
        // C kits' components marked ENG_COMPONENT_EDITOR_ADDABLE.
        for (const EngInternalKitComponent& k : engInternalKitComponents(w)) {
            if (!(k.flags & ENG_COMPONENT_EDITOR_ADDABLE) || ecs_has_id(w, e, k.id) || !matches(k.name, m_addFilter))
                continue;
            any = true;
            if (m_ui->menu_item(k.name).clicked && engInternalAddKitComponent(w, e, k.id)) ctx.editor.sceneDirty = true;
        }
        if (!any) m_ui->label_muted(m_addFilter.empty() ? "All components added" : "No matching component");
    }

    static std::vector<std::string> luaScripts(const std::filesystem::path& root) {
        namespace fs = std::filesystem;
        std::vector<std::string> out;
        std::error_code ec;
        fs::recursive_directory_iterator it(root, fs::directory_options::skip_permission_denied, ec), end;
        for (; it != end; it.increment(ec)) {
            if (ec) { ec.clear(); continue; }
            const fs::path& q = it->path();
            std::error_code dec;
            if (fs::is_directory(q, dec)) {
                const std::string nm = q.filename().string();
                if (nm == ".cache" || nm == ".git" || nm == "build" || nm == "node_modules") it.disable_recursion_pending();
                continue;
            }
            if (q.extension() == ".lua") {
                std::error_code rec;
                const fs::path rel = fs::relative(q, root, rec);
                if (!rec) out.push_back(rel.generic_string());
            }
        }
        std::sort(out.begin(), out.end());
        return out;
    }

    libgui::Ui* m_ui = nullptr;
    EngineContext* m_ctx = nullptr;
    flecs::entity m_e;
    InspectorEdits m_edits;
    inspect::PropertyEdit m_nameEdit, m_scriptEdit;
    flecs::entity m_nameFor, m_scriptFor;   // whose text the fields hold
    std::string m_nameText, m_scriptText, m_addFilter;
    std::vector<std::string> m_scripts;
    bool m_scriptsListed = false;
    std::string m_section;
    std::map<std::string, LibguiRect> m_rects;
    const AssetPaths* m_assetPaths = nullptr;
};

}  // namespace edlg
