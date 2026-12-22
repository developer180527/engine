#pragma once
// ── Made — an entity code makes again each time, never saved (WO-142) ────────
// An entity is authored or made. Authored: placed in the editor, by hand or by
// an editor tool, or read from a scene file; it is saved. Made: created by
// game code, which runs again every time Play starts or the game loads its
// scene (a level built in code, the player, the zombies; the engine's demo
// grid), so saving it would put a second copy in the file at the next load
// (Unity's HideFlags.DontSave, Unreal's transient).
//
// Which one is set where the entity is created, not by a list of names: the C
// API (engCreateEntity, engCloneEntity, engSpawnPrefab, and so Lua's) makes
// made entities in a world that simulates (Play, a game) and authored ones in
// the editor's world, where its callers are editor tools. A scene's load, a
// prefab's expansion and the editor's own commands make authored ones. A tool
// that turns code's output into a scene says so by taking the mark off
// (last_rotor_export_town).
//
// A made entity is not saved, nor copied into a Play snapshot, and neither is
// anything under it: a child is saved with its parent or not at all. A tag, so
// it is no part of the simulation's hash (sim_hash.cpp hashes data only).
#include "components/entity_id_util.h"   // StableIdSequence: the world simulates

#include <flecs.h>

struct Made {};

// What the C API makes in `w` now is made: the world simulates. Its stable ids
// come from the session's sequence for the same reason (engCreateEntity).
inline bool makesMade(const flecs::world& w) { return w.has<StableIdSequence>(); }

// Made itself, or under something made.
inline bool isMade(flecs::entity e) {
    for (int depth = 0; e && e.is_alive() && depth < 1024; ++depth) {   // depth: a cycle of parents ends
        if (e.has<Made>()) return true;
        e = e.target(flecs::ChildOf);
    }
    return false;
}
