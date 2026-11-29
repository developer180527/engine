#pragma once
// ── jolt_capacity — how the Jolt provider sizes its world (WO-050) ──────────
// Shared by the provider (src/physics/jolt_provider.cpp), which applies it, and
// JoltPlugin, which reports it (physics_capacity_test reads the tiers). Plain
// arithmetic: no Jolt, no engine header.
//
// Capacity GROWS WITH CONTENT. Nothing is allocated until the first body. Jolt
// cannot resize a PhysicsSystem after Init, so growth is a rebuild at a larger
// tier:
//   * bodies: the next power of two at least twice the count, min 1 024;
//   * contacts from the MOVABLE (dynamic + kinematic) bodies, since two statics
//     never touch. WO-048 measured the worst known case, boxes in dense piles,
//     at ~4 contact constraints per box; the plan is 8 constraints and 16 body
//     pairs per movable body, rounded up to a power of two. The world rebuilds
//     when the movable count outgrows that plan, BEFORE anything overflows;
//   * the temp allocator holds the per-step constraint array, ~1 KB per
//     constraint, with a malloc fallback.
// Proactive, because Jolt asserts on overflow where its asserts are on.
#include <algorithm>
#include <cstdint>

namespace jolt_capacity {

struct Capacity { uint32_t bodies = 0, pairs = 0, constraints = 0; };

constexpr uint32_t kMinBodies = 1024;
constexpr uint32_t kMinPairs = 1024;
constexpr uint32_t kMinConstraints = 512;
constexpr uint32_t kConstraintsPerMovable = 8;
constexpr uint32_t kPairsPerMovable = 16;
constexpr uint32_t kBodyCeiling = 1u << 21;
constexpr uint32_t kPairCeiling = 1u << 21;
constexpr uint32_t kConstraintCeiling = 1u << 20;
constexpr uint32_t kTempBytesPerConstraint = 1024;
constexpr uint32_t kMinTempBytes = 256u * 1024;

inline uint32_t pow2AtLeast(uint32_t n) {
    uint32_t p = 1;
    while (p < n && p < (1u << 31)) p <<= 1;
    return p;
}
inline Capacity capacityFor(uint32_t bodies, uint32_t movable) {
    Capacity c;
    c.bodies = std::min(kBodyCeiling, pow2AtLeast(std::max(kMinBodies, bodies * 2)));
    c.pairs = std::min(kPairCeiling, pow2AtLeast(std::max(kMinPairs, movable * kPairsPerMovable)));
    c.constraints = std::min(kConstraintCeiling, pow2AtLeast(std::max(kMinConstraints, movable * kConstraintsPerMovable)));
    return c;
}
// How many movable bodies a capacity was planned for.
inline uint32_t plannedMovableFor(const Capacity& c) {
    return std::min(c.constraints / kConstraintsPerMovable, c.pairs / kPairsPerMovable);
}

}  // namespace jolt_capacity
