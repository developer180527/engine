#pragma once
// ── JoltPlugin — physics on Jolt, through EnginePhysicsProviderV1 ───────────
// WO-074, DR-0038. The engine's physics plugin (physics_plugin.h) bound to the
// Jolt provider (src/physics/jolt_provider.cpp). Nothing of Jolt is included
// here: the simulation, its capacity tiers, its job adapter and its contact
// bookkeeping are the provider's. What this adds is the Jolt provider's
// capacity, read through its stats, in the shape the tools and tests read it.
#include "physics/jolt_capacity.h"
#include "physics/physics_plugin.h"

class JoltPlugin final : public PhysicsPlugin {
public:
    JoltPlugin() : PhysicsPlugin(enginePhysicsJoltProvider(), "0.2.0-jolt5") {}
    explicit JoltPlugin(const providers::ProviderContext& c)
        : PhysicsPlugin(enginePhysicsJoltProvider(), "0.2.0-jolt5", c) {}

    // What the world is sized for now: zeroes before it exists (WO-050).
    using Capacity = jolt_capacity::Capacity;
    static constexpr uint32_t kMinBodies = jolt_capacity::kMinBodies;
    static uint32_t plannedMovableFor(const Capacity& c) { return jolt_capacity::plannedMovableFor(c); }
    Capacity capacity() const {
        const EnginePhysicsStats s = stats();
        Capacity c;
        c.bodies = s.capacityBodies;
        c.pairs = s.capacityPairs;
        c.constraints = s.capacityConstraints;
        return c;
    }
    uint32_t plannedMovable() const { return plannedMovableFor(capacity()); }
    uint32_t rebuildCount() const { return stats().rebuilds; }
};
