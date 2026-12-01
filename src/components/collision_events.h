#pragma once
#include <cstdint>

// ── CollisionEvents ────────────────────────────────────────────────────────
// Which of this physics step's contacts are this entity's: a view into the
// world's contact stream (components/contact_stream.h, WO-052). In the C API it
// is core.CollisionEvents (EngCollisionEvents), and the records are read with
// engGetEntityContacts or engGetContacts (eng_physics.h).
//
//   tick     the step these counts belong to (ContactStream::tick)
//   first    this entity's first record in the stream; meaningless when both
//            counts are zero
//   entered  records that began this step
//   exited   records that ended this step
//
// The records of one entity are contiguous: stream[first .. first + entered +
// exited), in step order, ends before begins within a step. They are valid
// until the next physics step.
//
// Set by PhysicsPlugin at an entity's first contact and KEPT from then on, so
// no step makes a structural change (WO-048). A quiet step has both counts
// zero: the flush zeroes the counts of the entities the previous step wrote,
// which costs what that step's contacts cost, not what every body costs.
// "Has CollisionEvents" means "has touched something, ever".
//
// Written by physics: read it, do not write it.
struct CollisionEvents {
    // The MEANING of this component in the kit ABI (WO-051). Bump it when the same
    // bytes start to mean something else, and add a note to docs/guides/kit-abi-revisions.md.
    // Revision 1 (WO-048): the component stays on with empty lists, where
    // revision 0 removed it on a quiet tick.
    // Revision 2 (WO-052): plain data, counts into the contact stream; the
    // two std::vectors are gone (the layout changed too).
    static constexpr uint32_t kAbiRevision = 2;

    uint64_t tick     = 0;
    uint32_t first    = 0;
    uint32_t entered  = 0;
    uint32_t exited   = 0;
    uint32_t reserved = 0;

    uint32_t count() const { return entered + exited; }
    bool hasEnter() const { return entered != 0; }
    bool hasExit()  const { return exited != 0; }
};
static_assert(sizeof(CollisionEvents) == 24, "CollisionEvents is 24 plain bytes (core.CollisionEvents)");
