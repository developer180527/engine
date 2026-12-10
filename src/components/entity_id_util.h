#pragma once
#include <flecs.h>
#include <random>
#include <unordered_map>
#include <vector>
#include "components/entity_id.h"
#include "components/name.h"
#include "core/logger.h"

// Random non-zero 64-bit id. Collision probability is negligible for scene
// sizes; avoids a per-project counter.
inline uint64_t generateEntityId() {
    static std::mt19937_64 rng{ std::random_device{}() };
    static std::uniform_int_distribution<uint64_t> dist;
    uint64_t v = 0;
    while (v == 0) v = dist(rng);
    return v;
}

// ── Ids minted inside a simulation (WO-097) ─────────────────────────────────
// EntityId is simulation state (hashed), so an id given while a simulation runs
// must be the same on every replay of it: not generateEntityId(), which draws
// from std::random_device. While this singleton is on a world (the runtime sets
// it at startSimulation and removes it at stop), ids come from its counter,
// mixed (splitmix64) so they spread over 64 bits like the random ones.
// Outside a simulation, ids stay random: an edited scene's ids must differ
// from every other scene's.
struct StableIdSequence { uint64_t next = 0; };

inline uint64_t mixStableId(uint64_t x) {
    x += 0x9E3779B97F4A7C15ull;
    x = (x ^ (x >> 30)) * 0xBF58476D1CE4E5B9ull;
    x = (x ^ (x >> 27)) * 0x94D049BB133111EBull;
    return x ^ (x >> 31);
}
// A fresh id for an entity of world w: from its sequence while it simulates,
// random otherwise. Never 0.
inline uint64_t mintEntityId(flecs::world w) {
    if (StableIdSequence* s = w.try_get_mut<StableIdSequence>()) {
        uint64_t v = 0;
        while (v == 0) v = mixStableId(0x57AB1E1Dull ^ ++s->next);
        return v;
    }
    return generateEntityId();
}

// Return the entity's id, assigning one if absent. SAFE ONLY outside flecs
// query iteration (it may add a component). For iteration contexts use
// assignMissingIds() first, then read with try_get.
inline uint64_t ensureEntityId(flecs::entity e) {
    if (const EntityId* id = e.try_get<EntityId>())
        if (id->value != 0) return id->value;
    uint64_t v = mintEntityId(e.world());
    e.set<EntityId>({v});
    return v;
}

// ── One entity per stable id (WO-097) ───────────────────────────────────────
// A command, a save file and an entity reference name an entity by its stable
// id, and the id resolves to whichever entity holds it. Two holding one is
// never what anyone meant: it is a copy made outside the engine (flecs'
// clone() copies EntityId), and every command for either then goes to one of
// them. So a world keeps an index of who holds which id, and an entity given
// an id another live entity holds gets a fresh one (mintEntityId), with a
// warning naming both. The first holder keeps it: it is the one the id's
// references were made to.
struct StableIdIndex {
    std::unordered_map<uint64_t, flecs::entity_t> holder;
    uint32_t renumbered = 0;   // how many, for tests and the warning's count
};

inline void onEntityIdSet(flecs::iter& it, size_t row, EntityId& id) {
    flecs::world w = it.world();
    StableIdIndex* ix = w.try_get_mut<StableIdIndex>();
    if (!ix || !id.value) return;
    const flecs::entity e = it.entity(row);
    auto found = ix->holder.find(id.value);
    if (found != ix->holder.end() && found->second != e.id()) {
        const flecs::entity other = w.entity(found->second);
        const EntityId* held = other.is_alive() ? other.try_get<EntityId>() : nullptr;
        if (held && held->value == id.value) {
            const uint64_t was = id.value;
            id.value = mintEntityId(w);   // in place: the value this set leaves
            ++ix->renumbered;
            const Name* a = other.try_get<Name>();
            const Name* b = e.try_get<Name>();
            LOG_WARN("Scene", "entity %llu ('%s') was given stable id %llu, which entity %llu ('%s') holds: "
                     "it gets %llu instead (copied with flecs' clone()? use engCloneEntity)",
                     (unsigned long long)e.id(), b ? b->value.c_str() : "", (unsigned long long)was,
                     (unsigned long long)other.id(), a ? a->value.c_str() : "", (unsigned long long)id.value);
        }
    }
    ix->holder[id.value] = e.id();
}

// Installs the index and its observers on w. Once per world (MetaRegistry).
inline void watchStableIds(flecs::world& w) {
    if (w.has<StableIdIndex>()) return;
    w.set<StableIdIndex>({});
    w.observer<EntityId>("StableIdIndex.set").event(flecs::OnSet).each(
        [](flecs::iter& it, size_t row, EntityId& id) { onEntityIdSet(it, row, id); });
    w.observer<const EntityId>("StableIdIndex.remove").event(flecs::OnRemove).each(
        [](flecs::iter& it, size_t row, const EntityId& id) {
            StableIdIndex* ix = it.world().try_get_mut<StableIdIndex>();
            if (!ix || !id.value) return;
            auto found = ix->holder.find(id.value);
            if (found != ix->holder.end() && found->second == it.entity(row).id()) ix->holder.erase(found);
        });
}

// Assign ids to every named entity that lacks one. Collects first, then sets
// outside iteration — safe to call before a serialization query.
inline void assignMissingIds(flecs::world& w) {
    std::vector<flecs::entity> need;
    w.query_builder<const Name>().build()
        .each([&](flecs::entity e, const Name&) {
            const EntityId* id = e.try_get<EntityId>();
            if (!id || id->value == 0) need.push_back(e);
        });
    for (auto e : need) e.set<EntityId>({ generateEntityId() });
}

// ── EntityIdIndex — the thing to use instead of findById in a LOOP ──────────
//
// findById below is O(n). Its comment used to say "used by load (one pass)", and
// that was the bug: scene load called it PER ENTITY as a collision check, so
// loading n entities cost O(n^2). Sampling a 50 000-object load put **97.6% of the
// whole 22 seconds** inside findById, reached from EntitySerde::createEntity.
//
// Build this once per load, then ask it. Seeded from the world so pre-existing
// entities still collide, and inserted into as entities are created so ids
// assigned within one load collide with each other too — both of which the
// per-entity findById gave for free and which a naive map would lose.
struct EntityIdIndex {
    std::unordered_map<uint64_t, flecs::entity> map;

    // One query over the world. Call before the create loop.
    void build(flecs::world& w) {
        map.clear();
        w.query_builder<const EntityId>().build()
            .each([&](flecs::entity e, const EntityId& eid) {
                if (eid.value) map.emplace(eid.value, e);
            });
    }
    bool taken(uint64_t id) const {
        if (id == 0) return true;                  // 0 is never a valid id
        auto it = map.find(id);
        return it != map.end() && it->second.is_alive();
    }
    void add(uint64_t id, flecs::entity e) { if (id) map[id] = e; }

    // The wanted id if it is free, otherwise a freshly generated free one.
    // Returns 0 never.
    uint64_t unique(uint64_t wanted) {
        uint64_t id = wanted;
        while (taken(id)) id = generateEntityId();
        return id;
    }
};

// Resolve an entity by stable id. Through the world's StableIdIndex when it
// names a live holder of the id (O(1)); else a scan, O(n) — fine for a ONE-OFF
// lookup (undo, an editor click, an id no one holds). NEVER call it in a loop
// over entities: use EntityIdIndex, or the loop is quadratic. See the note above.
inline flecs::entity findById(flecs::world& w, uint64_t id) {
    if (id == 0) return flecs::entity{};
    if (const StableIdIndex* ix = w.try_get<StableIdIndex>())
        if (auto it = ix->holder.find(id); it != ix->holder.end()) {
            const flecs::entity e(w, it->second);
            if (e.is_alive())
                if (const EntityId* held = e.try_get<EntityId>(); held && held->value == id) return e;
        }
    flecs::entity found{};
    w.query_builder<const EntityId>().build()
        .each([&](flecs::entity e, const EntityId& eid) {
            if (!found && eid.value == id) found = e;
        });
    return found;
}
