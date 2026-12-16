// ── null_physics_provider — EnginePhysicsProviderV1 that simulates nothing ──
// DR-0038. The provider a project gets with "physics": "none", and the floor
// the conformance suite holds every provider to. Bodies are kept, with the
// poses and velocities written to them, and never move on their own: no
// gravity, no contacts, every raycast misses, no character group.
// ENGINE_PHYSICS_CAP_SIMULATES is clear, which is how the engine and the suite
// know the difference from a provider that is broken.
//
// Plain C++ over the header and the standard library: no engine header, no
// flecs, no third party.
#include <engine/engine_physics_provider.h>

#include <algorithm>
#include <cstring>
#include <map>
#include <new>
#include <vector>

namespace {

struct Body {
    EnginePhysicsBodyDesc desc;
    float velocity[3] = {0, 0, 0};
};

struct NullWorld {
    EnginePhysicsHostServices host;
    std::map<EnginePhysicsBodyId, Body> bodies;   // body order: creation order
    std::vector<EnginePhysicsBodyId> moved;       // dynamic bodies teleported since the last read
    EnginePhysicsBodyId next = 1;
    EnginePhysicsBodyId allCursor = 0;            // READ_ALL: the last body of the pass so far
};

NullWorld* self(void* p) { return static_cast<NullWorld*>(p); }

template <class T> T* row(void* base, uint32_t i, uint32_t stride) {
    return reinterpret_cast<T*>(static_cast<unsigned char*>(base) + (size_t)i * stride);
}
template <class T> const T* row(const void* base, uint32_t i, uint32_t stride) {
    return reinterpret_cast<const T*>(static_cast<const unsigned char*>(base) + (size_t)i * stride);
}

// A struct from the caller, read up to the caller's structSize; the rest zero.
template <class T> T readStruct(const T* in) {
    T out;
    std::memset(&out, 0, sizeof out);
    const uint32_t n = in->structSize < sizeof(T) ? in->structSize : (uint32_t)sizeof(T);
    std::memcpy(&out, in, n);
    return out;
}

void fillState(EnginePhysicsBodyId id, const Body& b, EnginePhysicsBodyState& s) {
    std::memset(&s, 0, sizeof s);
    s.body = id;
    s.userId = b.desc.userId;
    std::memcpy(s.position, b.desc.position, sizeof s.position);
    std::memcpy(s.rotation, b.desc.rotation, sizeof s.rotation);
    std::memcpy(s.linearVelocity, b.velocity, sizeof s.linearVelocity);
}

EnginePhysicsResult create(const EnginePhysicsDesc* desc, const EnginePhysicsHostServices* host, void** out) {
    if (!desc || !host || !out || desc->structSize < sizeof(uint32_t)) return ENGINE_PHYSICS_E_INVALID;
    NullWorld* w = new (std::nothrow) NullWorld();
    if (!w) return ENGINE_PHYSICS_E_OUT_OF_MEMORY;
    w->host = readStruct(host);
    *out = w;
    return ENGINE_PHYSICS_OK;
}
void destroy(void* p) { delete self(p); }

EnginePhysicsResult createBody(void* p, const EnginePhysicsBodyDesc* desc, EnginePhysicsBodyId* out) {
    if (!p || !desc || !out) return ENGINE_PHYSICS_E_INVALID;
    const EnginePhysicsBodyDesc d = readStruct(desc);
    if (d.motion > ENGINE_PHYSICS_MOTION_DYNAMIC || d.shape > ENGINE_PHYSICS_SHAPE_CAPSULE)
        return ENGINE_PHYSICS_E_INVALID;
    NullWorld* w = self(p);
    const EnginePhysicsBodyId id = w->next++;
    w->bodies[id].desc = d;
    *out = id;
    return ENGINE_PHYSICS_OK;
}
EnginePhysicsResult destroyBody(void* p, EnginePhysicsBodyId id) {
    NullWorld* w = self(p);
    if (!w || !w->bodies.erase(id)) return ENGINE_PHYSICS_E_NOT_FOUND;
    return ENGINE_PHYSICS_OK;
}

EnginePhysicsResult writeBodies(void* p, const EnginePhysicsBodyWrite* rows, uint32_t count, uint32_t stride) {
    if (!p || (count && (!rows || stride < sizeof(EnginePhysicsBodyWrite)))) return ENGINE_PHYSICS_E_INVALID;
    NullWorld* w = self(p);
    EnginePhysicsResult r = ENGINE_PHYSICS_OK;
    for (uint32_t i = 0; i < count; ++i) {
        const EnginePhysicsBodyWrite& wr = *row<EnginePhysicsBodyWrite>(rows, i, stride);
        auto it = w->bodies.find(wr.body);
        if (it == w->bodies.end()) { r = ENGINE_PHYSICS_E_NOT_FOUND; continue; }
        Body& b = it->second;
        switch (wr.op) {
        case ENGINE_PHYSICS_WRITE_MOVE_KINEMATIC:
            // Nothing steps, so a kinematic target is where it is now: the
            // gameplay pose is the pose.
            if (b.desc.motion != ENGINE_PHYSICS_MOTION_KINEMATIC) break;
            std::memcpy(b.desc.position, wr.position, sizeof wr.position);
            std::memcpy(b.desc.rotation, wr.rotation, sizeof wr.rotation);
            break;
        case ENGINE_PHYSICS_WRITE_SET_VELOCITY:
            if (b.desc.motion == ENGINE_PHYSICS_MOTION_DYNAMIC) std::memcpy(b.velocity, wr.vector, sizeof b.velocity);
            break;
        case ENGINE_PHYSICS_WRITE_ADD_IMPULSE:
            if (b.desc.motion == ENGINE_PHYSICS_MOTION_DYNAMIC && b.desc.mass > 0)
                for (int k = 0; k < 3; ++k) b.velocity[k] += wr.vector[k] / b.desc.mass;
            break;
        case ENGINE_PHYSICS_WRITE_TELEPORT:
            std::memcpy(b.desc.position, wr.position, sizeof wr.position);
            std::memcpy(b.desc.rotation, wr.rotation, sizeof wr.rotation);
            std::memset(b.velocity, 0, sizeof b.velocity);
            if (b.desc.motion == ENGINE_PHYSICS_MOTION_DYNAMIC) w->moved.push_back(wr.body);
            break;
        default:
            r = ENGINE_PHYSICS_E_INVALID;
        }
    }
    return r;
}

EnginePhysicsResult step(void* p, float dt) {
    if (!p || !(dt > 0)) return ENGINE_PHYSICS_E_INVALID;
    return ENGINE_PHYSICS_OK;   // nothing moves on its own
}

uint32_t readBodies(void* p, uint32_t flags, EnginePhysicsBodyState* out, uint32_t max, uint32_t stride) {
    NullWorld* w = self(p);
    if (!w || !out || stride < sizeof(EnginePhysicsBodyState)) return 0;
    uint32_t n = 0;
    if (flags & ENGINE_PHYSICS_READ_ALL) {
        // A pass over every dynamic body, paged: it continues after the last
        // body the previous call returned, and ends with a short page.
        for (auto it = w->bodies.upper_bound(w->allCursor); it != w->bodies.end() && n < max; ++it) {
            if (it->second.desc.motion != ENGINE_PHYSICS_MOTION_DYNAMIC) continue;
            fillState(it->first, it->second, *row<EnginePhysicsBodyState>(out, n++, stride));
            w->allCursor = it->first;
        }
        if (n < max) w->allCursor = 0;
        return n;
    }
    // Moved: teleported dynamic bodies, each once, in body order.
    std::vector<EnginePhysicsBodyId>& m = w->moved;
    // total: plain handles.
    std::sort(m.begin(), m.end());
    m.erase(std::unique(m.begin(), m.end()), m.end());
    uint32_t used = 0;
    for (; used < m.size() && n < max; ++used) {
        auto it = w->bodies.find(m[used]);
        if (it != w->bodies.end()) fillState(it->first, it->second, *row<EnginePhysicsBodyState>(out, n++, stride));
    }
    m.erase(m.begin(), m.begin() + used);
    return n;
}

uint32_t readContacts(void*, EnginePhysicsContact*, uint32_t, uint32_t) { return 0; }

EnginePhysicsResult getBodyState(void* p, const EnginePhysicsBodyId* ids, uint32_t count,
                                 EnginePhysicsBodyState* out, uint32_t stride) {
    NullWorld* w = self(p);
    if (!w || (count && (!ids || !out || stride < sizeof(EnginePhysicsBodyState)))) return ENGINE_PHYSICS_E_INVALID;
    for (uint32_t i = 0; i < count; ++i) {
        EnginePhysicsBodyState& s = *row<EnginePhysicsBodyState>(out, i, stride);
        auto it = w->bodies.find(ids[i]);
        if (it == w->bodies.end()) std::memset(&s, 0, sizeof s);
        else fillState(it->first, it->second, s);
    }
    return ENGINE_PHYSICS_OK;
}

EnginePhysicsResult raycast(void* p, const EnginePhysicsRay* rays, uint32_t count, uint32_t rayStride,
                            EnginePhysicsRayHit* hits, uint32_t hitStride) {
    if (!p || (count && (!rays || !hits || rayStride < sizeof(EnginePhysicsRay) ||
                         hitStride < sizeof(EnginePhysicsRayHit))))
        return ENGINE_PHYSICS_E_INVALID;
    for (uint32_t i = 0; i < count; ++i) std::memset(row<EnginePhysicsRayHit>(hits, i, hitStride), 0, sizeof(EnginePhysicsRayHit));
    return ENGINE_PHYSICS_OK;   // no shapes: every ray misses
}

uint32_t readBounds(void*, EnginePhysicsBounds*, uint32_t, uint32_t) { return 0; }

void getStats(void* p, EnginePhysicsStats* out) {
    if (!p || !out) return;
    EnginePhysicsStats s;
    std::memset(&s, 0, sizeof s);
    s.structSize = out->structSize;
    s.bodies = (uint32_t)self(p)->bodies.size();
    const uint32_t n = out->structSize < sizeof s ? out->structSize : (uint32_t)sizeof s;
    std::memcpy(out, &s, n);
}

EnginePhysicsResult setParam(void*, uint64_t, uint32_t, double) { return ENGINE_PHYSICS_E_UNSUPPORTED; }

const EnginePhysicsProviderV1 kTable = {
    (uint32_t)sizeof(EnginePhysicsProviderV1), ENGINE_PHYSICS_PROVIDER_V, "none",
    0u,   // no caps: deterministic trivially, but it simulates nothing, so it does not claim it
    0u,
    create, destroy, createBody, destroyBody, writeBodies, step, readBodies, readContacts,
    getBodyState, raycast, readBounds, getStats, setParam,
    nullptr, nullptr, nullptr, nullptr,
};

}  // namespace

extern "C" const EnginePhysicsProviderV1* enginePhysicsNullProvider(void) { return &kTable; }
