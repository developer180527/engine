#pragma once
// ── A field that names another entity, as the editor edits it (WO-126) ──────
// "This key opens that door": a kit component's ENG_FIELD_ENTITY field holds
// the target's flecs id in memory and its stable id (EntityId) on disk, so it
// holds through save and load. Duplicate and prefabs move a reference that
// points inside what they copy, and keep one that points outside
// (core/layout.h, assets/prefab.h).
//
// What the inspector shows and does with one: the target's name, set by
// dropping a hierarchy row on it, cleared, each set one undo step.
#include "components/entity_id_util.h"
#include "components/name.h"
#include "editor/editor_state.h"
#include "editor/undo_stack.h"

#include <flecs.h>

#include <cstdint>
#include <cstring>
#include <string>

namespace elink {

// What `slot` (8 bytes, an EngEntity) names: an empty entity when it names
// nothing or something no longer alive.
inline flecs::entity target(flecs::world& w, const uint8_t* slot) {
    uint64_t raw = 0;
    std::memcpy(&raw, slot, 8);
    if (!raw || !ecs_is_valid(w.c_ptr(), raw) || !ecs_is_alive(w.c_ptr(), raw)) return {};
    return w.entity(raw);
}

// The field's text: the target's name, "(none)", or "(gone)" for an id that
// names nothing alive.
inline std::string label(flecs::world& w, const uint8_t* slot) {
    uint64_t raw = 0;
    std::memcpy(&raw, slot, 8);
    if (!raw) return "(none)";
    const flecs::entity t = target(w, slot);
    if (!t) return "(gone)";
    if (const Name* n = t.try_get<Name>(); n && !n->value.empty()) return n->value;
    return "entity " + std::to_string(EntitySerde::stableIdOf(t));
}

// Points the field at `offset` of kit component `comp` (saved under `key`) on
// `e` at `to`, or at nothing for an empty `to`: one undo step, named `desc`.
// Both ends get a stable id first, so the reference is saved and undone by
// it. False, and nothing changed, if `e` lacks the component, `to` is not
// alive, or the field already says so.
inline bool set(EditorState& ed, flecs::entity e, const char* key, flecs::entity_t comp, uint32_t offset,
                flecs::entity to, const std::string& desc) {
    flecs::world_t* w = e.world().c_ptr();
    if (!e.is_alive() || !ecs_has_id(w, e.id(), comp)) return false;
    if (to && !to.is_alive()) return false;
    // Before the pointer below: giving an entity its id moves it to another
    // table, and the target may be e itself.
    if (to) ensureEntityId(to);
    ensureEntityId(e);
    const uint64_t value = to ? to.id() : 0;
    uint64_t current = 0;
    std::memcpy(&current, static_cast<const uint8_t*>(ecs_get_id(w, e.id(), comp)) + offset, 8);
    if (current == value) return false;
    const nlohmann::json before = UndoStack::snapshotComponent(e, key);
    uint8_t* base = static_cast<uint8_t*>(ecs_get_mut_id(w, e.id(), comp));
    std::memcpy(base + offset, &value, 8);
    ecs_modified_id(w, e.id(), comp);
    ed.undoStack.pushPropertyEdit(e, key, before, UndoStack::snapshotComponent(e, key), desc);
    ed.sceneDirty = true;
    return true;
}

}  // namespace elink
