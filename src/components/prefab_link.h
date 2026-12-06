#pragma once
// ── What ties an entity to a prefab (WO-126) ────────────────────────────────
// A prefab is a file of entities (assets/prefab.h). Placing one makes a copy of
// its tree in the world, an instance: its root carries PrefabInstance (which
// file), and every entity of it, the root too, carries PrefabPart (which
// instance, and which of the prefab's entities it is a copy of). A scene saves
// an instance as its root alone, with what differs from the file; loading,
// cooking and the editor expand it again (assets/prefab.h says how).
//
// Saved as "prefab" and "prefabPart" in memory (undo, Play's snapshot), so an
// instance stays one through both. On disk only the root's "prefab" remains.
#include <cstdint>
#include <string>

struct PrefabInstance {
    std::string path;   // the prefab file, project-relative ("assets/prefabs/Door.prefab")
};

struct PrefabPart {
    uint64_t root = 0;     // the stable id (EntityId) of the instance's root
    uint64_t source = 0;   // the id of the prefab's entity this one copies
};
