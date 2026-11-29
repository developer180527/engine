#pragma once
// ── physics_host_services — the engine's side of EnginePhysicsHostServices ──
// DR-0038. What a physics provider may use of the engine: the Physics heap
// (so its footprint shows under mem::Tag::Physics, as Jolt's always has), the
// one job pool (a second pool oversubscribes the cores) and the log. The same
// shape as audio's (src/audio/audio_host_services.h).
#include <engine/engine_physics_provider.h>

#include "core/jobs/jobs.h"
#include "core/logger.h"
#include "core/memory/mem.h"

namespace physics {

namespace detail {

inline void* hostAlloc(void*, uint64_t size, uint64_t alignment) {
    return mem::alloc((size_t)size, (size_t)alignment, mem::Tag::Physics);
}
inline void* hostRealloc(void*, void* p, uint64_t size, uint64_t alignment) {
    return p ? mem::realloc(p, (size_t)size, (size_t)alignment)
             : mem::alloc((size_t)size, (size_t)alignment, mem::Tag::Physics);
}
inline void hostFree(void*, void* p) { mem::free(p); }
// jobs::run, as Jolt's job adapter always called it: it may run fn inline on
// this thread (a full queue), which the header tells the provider.
inline void hostSubmit(void*, const char* name, void (*fn)(void*), void* ctx) {
    jobs::run(name ? name : "physics.job", [fn, ctx] { fn(ctx); });
}
inline uint32_t hostWorkerCount(void*) { return jobs::workerCount(); }
inline void hostLog(void*, uint32_t level, const char* msg) {
    if (level >= 2)      LOG_ERROR("Physics", "%s", msg);
    else if (level == 1) LOG_WARN("Physics", "%s", msg);
    else                 LOG_INFO("Physics", "%s", msg);
}

}  // namespace detail

inline EnginePhysicsHostServices hostServices() {
    EnginePhysicsHostServices s{};
    s.structSize  = (uint32_t)sizeof(EnginePhysicsHostServices);
    s.alloc       = detail::hostAlloc;
    s.realloc     = detail::hostRealloc;
    s.free        = detail::hostFree;
    s.submit      = detail::hostSubmit;
    s.workerCount = detail::hostWorkerCount;
    s.log         = detail::hostLog;
    return s;
}

}  // namespace physics
