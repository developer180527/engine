#pragma once
// ── ContactStream — the world's contacts of the last physics step (WO-052) ──
// A singleton on the simulation world, written by PhysicsPlugin after each
// step and read by everyone else: the C API (engGetContacts,
// engGetEntityContacts), Lua's onCollisionEnter/Exit and the determinism hash.
//
// Each contact that began or ended is two records, one from each side, sorted
// by self, then by the step inside the simulation step that made it, then by
// other, an end before a begin. So one entity's records are contiguous, and
// its CollisionEvents names them: records[first .. first + entered + exited).
//
// Valid until the next physics step. Nothing here outlives a Play.
#include <eng/eng_physics.h>

#include <cstdint>
#include <vector>

#include <flecs.h>

#include "components/collision_events.h"

struct ContactStream {
    uint64_t tick = 0;                  // the simulation step that wrote it
    std::vector<EngContact> records;
};
static_assert(sizeof(EngContact) == 48, "EngContact is 48 bytes (eng_physics.h)");

// Calls fn(const EngContact&) for each of entity e's records this step, in
// the stream's order; none if it touched nothing. The engine's own way in
// (tests, tools); kits use engGetEntityContacts, which checks the same way.
template <class F>
void forEachContact(const flecs::world& w, flecs::entity_t e, F&& fn) {
    const ContactStream* s = w.try_get<ContactStream>();
    const CollisionEvents* ce = w.is_alive(e) ? flecs::entity(w, e).try_get<CollisionEvents>() : nullptr;
    if (!s || !ce || ce->tick != s->tick) return;
    const uint64_t first = ce->first, n = ce->count();
    if (!n || first + n > s->records.size()) return;
    for (uint64_t i = first; i < first + n; ++i)
        if (s->records[i].self == e) fn(s->records[i]);
}
