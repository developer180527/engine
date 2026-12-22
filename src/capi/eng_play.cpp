// ── eng_play — the calls a kit makes beyond the world (WO-096 part 2) ────────
// include/eng/eng_input.h, eng_physics.h, eng_debug.h, eng_audio.h,
// eng_nav.h, engGetPrimitiveMesh (eng_components.h) and engLog (eng_engine.h)
// are the contract; this is their implementation.
//
// Each goes through what the old table (include/engine/engine_api.h) goes
// through, the runtime's ScriptHost and InputManager, so a kit ported from it
// behaves the same: a character's move is a contribution submitted to the
// step's command window, input is the live device, a ray asks the physics
// service. What differs is the handle: the world, which is all a kit in a
// project has (eng_module.h).
#include <eng/engine.h>

#include "capi/eng_internal.h"
#include "components/character_controller.h"
#include "components/entity_id_util.h"
#include "components/made.h"
#include "components/collision_events.h"
#include "components/sim_random.h"
#include "core/debug_draw.h"
#include "core/jobs/jobs.h"
#include "core/logger.h"
#include "components/contact_stream.h"
#include "runtime/input/input_manager.h"
#include "runtime/runtime.h"
#include "runtime/runtime_context.h"
#include "runtime/scripting/script_host.h"
#include "runtime/services/asset_service.h"

#include <flecs.h>

#include <algorithm>
#include <climits>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <exception>
#include <new>
#include <string>

namespace {

EngResult fail(EngResult code, std::string msg) {
    engInternalSetError(std::move(msg));
    return code;
}
template <class R, class F>
R guard(R onError, F&& f) noexcept {
    try {
        return f();
    } catch (const std::bad_alloc&) {
        engInternalSetError("out of memory inside the engine");
    } catch (const std::exception& e) {
        engInternalSetError(std::string("internal error: ") + e.what());
    } catch (...) {
        engInternalSetError("internal error: an exception reached the C boundary");
    }
    return onError;
}

EngResult checkWorld(EngWorld* w) {
    return engInternalCheckWorld(w);
}

// The runtime's script surface, when it is bound to THIS world: the
// simulation that is running. Null between Plays, and in a host with none.
ScriptHost* hostOf(EngWorld* w) {
    EngineRuntime* rt = engInternalWorldRuntime(w);
    if (!rt) return nullptr;
    ScriptHost* h = rt->ctx().scriptHost;
    return h && h->world() == engInternalWorldFlecs(w) ? h : nullptr;
}
input::InputManager* inputOf(EngWorld* w) {
    EngineRuntime* rt = engInternalWorldRuntime(w);
    return rt ? &rt->inputManager() : nullptr;
}
dbg::DebugDraw* drawOf(EngWorld* w) {
    ScriptHost* h = hostOf(w);
    return h ? h->debugDraw() : nullptr;
}
dbg::Color color(EngVec3 c) { return dbg::packRGBA(c.x, c.y, c.z); }
bool finite(EngVec3 v) { return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z); }
// What the simulation takes: finite, and within ScriptHost::kMaxMagnitude
// (1e9). The host refuses anything else with a log line and no result, so a
// call that passed only `finite` reported ENG_OK for a move that never
// happened (BUG-0239). Refused here, where the caller hears about it.
bool usable(float v) { return std::isfinite(v) && std::fabs(v) <= ScriptHost::kMaxMagnitude; }
bool usable(EngVec3 v) { return usable(v.x) && usable(v.y) && usable(v.z); }
std::string notUsable(const char* what) {
    return std::string(what) + " is not finite or is beyond 1e9";
}

// A character to steer: alive, with a CharacterController, in a running
// simulation.
EngResult character(EngWorld* w, EngEntity e, ScriptHost** out) {
    if (EngResult r = engInternalCheckEntity(w, e); r != ENG_OK) return r;
    flecs::entity en(*engInternalWorldFlecs(w), e);
    if (!en.has<CharacterController>())
        return fail(ENG_ERROR_REFUSED, "entity " + std::to_string(e) + " has no core.CharacterController");
    *out = hostOf(w);
    if (!*out) return fail(ENG_ERROR_UNSUPPORTED, "no simulation is running in this world");
    if ((*out)->commandsClosed())
        return fail(ENG_ERROR_REFUSED, "a character is steered in FIXED_UPDATE: at any other time the step does not see it");
    return ENG_OK;
}

// The simulation running in this world, or ENG_ERROR_UNSUPPORTED.
EngResult running(EngWorld* w, ScriptHost** out) {
    if (EngResult r = checkWorld(w); r != ENG_OK) return r;
    *out = hostOf(w);
    return *out ? ENG_OK : fail(ENG_ERROR_UNSUPPORTED, "no simulation is running in this world");
}
EngResult checkPathArg(const char* path) {
    if (!path || !*path) return fail(ENG_ERROR_INVALID_ARGUMENT, "path is NULL or empty");
    return engInternalCheckText(path, "path");
}
// What the engine fills: as much as the caller's struct_size holds.
template <class T>
EngResult writeOut(T* out, T full) {
    if (!out) return fail(ENG_ERROR_INVALID_ARGUMENT, "out is NULL");
    if (out->struct_size < sizeof(uint32_t))
        return fail(ENG_ERROR_INVALID_ARGUMENT, "the output struct's struct_size is not set (start it with ENG_INIT)");
    full.struct_size = out->struct_size;
    std::memcpy(out, &full, std::min<size_t>(out->struct_size, sizeof(T)));
    return ENG_OK;
}

}  // namespace

// ── Input ────────────────────────────────────────────────────────────────────
EngResult engGetActionState(EngWorld* w, const char* action, EngActionState* out) {
    return guard<EngResult>(ENG_ERROR_INTERNAL, [&]() -> EngResult {
        if (EngResult r = checkWorld(w); r != ENG_OK) return r;
        if (!action || !*action) return fail(ENG_ERROR_INVALID_ARGUMENT, "action is NULL or empty");
        if (EngResult r = engInternalCheckText(action, "action"); r != ENG_OK) return r;
        if (!out || out->struct_size < sizeof(uint32_t))
            return fail(ENG_ERROR_INVALID_ARGUMENT, "out is NULL or has no struct_size (start it with ENG_INIT)");
        EngActionState s{};
        s.struct_size = sizeof s;
        if (input::InputManager* in = inputOf(w)) {
            s.held = in->actionDown(action) ? ENG_TRUE : ENG_FALSE;
            s.pressed = in->actionPressed(action) ? ENG_TRUE : ENG_FALSE;
            s.released = in->actionReleased(action) ? ENG_TRUE : ENG_FALSE;
            // axis2 answers only two-axis actions; a one-axis action (Zoom,
            // the wheel) is x alone, as the header says (BUG-0261: it read 0).
            in->axis2(action, &s.x, &s.y);
            if (s.x == 0.0f && s.y == 0.0f) s.x = in->axis1(action);
        }
        // Up to the caller's size: a newer header's fields stay theirs.
        const uint32_t n = out->struct_size < sizeof s ? out->struct_size : (uint32_t)sizeof s;
        const uint32_t theirs = out->struct_size;
        std::memcpy(out, &s, n);
        out->struct_size = theirs;
        return ENG_OK;
    });
}

EngResult engReadLookDelta(EngWorld* w, float* dx, float* dy) {
    return guard<EngResult>(ENG_ERROR_INTERNAL, [&]() -> EngResult {
        if (EngResult r = checkWorld(w); r != ENG_OK) return r;
        if (!dx || !dy) return fail(ENG_ERROR_INVALID_ARGUMENT, "out_dx or out_dy is NULL");
        *dx = *dy = 0.0f;
        if (input::InputManager* in = inputOf(w)) in->consumeLook(dx, dy);
        return ENG_OK;
    });
}

EngResult engGetLookTotal(EngWorld* w, double* x, double* y) {
    return guard<EngResult>(ENG_ERROR_INTERNAL, [&]() -> EngResult {
        if (EngResult r = checkWorld(w); r != ENG_OK) return r;
        if (!x || !y) return fail(ENG_ERROR_INVALID_ARGUMENT, "out_x or out_y is NULL");
        *x = *y = 0.0;
        if (input::InputManager* in = inputOf(w)) in->lookTotal(x, y);
        return ENG_OK;
    });
}

// ── Intents ──────────────────────────────────────────────────────────────────
EngResult engDeclareIntentAction(EngWorld* w, const char* action, uint32_t* out) {
    return guard<EngResult>(ENG_ERROR_INTERNAL, [&]() -> EngResult {
        if (out) *out = 0;
        if (EngResult r = checkWorld(w); r != ENG_OK) return r;
        if (!action || !*action) return fail(ENG_ERROR_INVALID_ARGUMENT, "action is NULL or empty");
        if (EngResult r = engInternalCheckText(action, "action"); r != ENG_OK) return r;
        if (!out) return fail(ENG_ERROR_INVALID_ARGUMENT, "out_bit is NULL");
        ScriptHost* h = hostOf(w);
        EngineRuntime* rt = engInternalWorldRuntime(w);
        if (!h || !rt || !rt->simulating()) return fail(ENG_ERROR_UNSUPPORTED, "no simulation is running in this world");
        const int32_t bit = h->intentDeclareAction(action);
        if (bit < 0)
            return fail(ENG_ERROR_REFUSED, std::string(action) + ": a session has at most " +
                                               std::to_string(simintent::ActionSet::kMaxActions) + " intent actions");
        *out = 1u << bit;
        return ENG_OK;
    });
}

EngResult engSetLocalController(EngWorld* w, EngEntity e) {
    return guard<EngResult>(ENG_ERROR_INTERNAL, [&]() -> EngResult {
        if (EngResult r = checkWorld(w); r != ENG_OK) return r;
        if (e)
            if (EngResult r = engInternalCheckOwnEntity(w, e); r != ENG_OK) return r;
        EngineRuntime* rt = engInternalWorldRuntime(w);
        if (!hostOf(w) || !rt || !rt->simulating()) return fail(ENG_ERROR_UNSUPPORTED, "no simulation is running in this world");
        // An intent names its entity by stable id; the session's are the same in a replay.
        rt->setLocalController(e ? ensureEntityId(flecs::entity(*engInternalWorldFlecs(w), e)) : 0);
        return ENG_OK;
    });
}

EngResult engGetIntent(EngWorld* w, EngEntity e, EngIntent* out) {
    return guard<EngResult>(ENG_ERROR_INTERNAL, [&]() -> EngResult {
        if (!out || out->struct_size < sizeof(uint32_t))
            return fail(ENG_ERROR_INVALID_ARGUMENT, "out is NULL or has no struct_size (start it with ENG_INIT)");
        EngIntent full{};
        // Cleared whatever happens: a caller that ignores the result acts on no input.
        const uint32_t theirs = out->struct_size;
        auto give = [&] {
            std::memcpy(out, &full, theirs < sizeof full ? theirs : sizeof full);
            out->struct_size = theirs;
        };
        give();
        if (EngResult r = engInternalCheckEntity(w, e); r != ENG_OK) return r;
        ScriptHost* h = hostOf(w);
        const simintent::Intent* in = h ? h->intentFor(flecs::entity(*engInternalWorldFlecs(w), e)) : nullptr;
        if (!in) return fail(ENG_ERROR_NOT_FOUND, "entity " + std::to_string(e) + " has no intent this step");
        full.move_x = in->moveX; full.move_y = in->moveY;
        full.look_dx = in->lookDx; full.look_dy = in->lookDy;
        full.held = in->held; full.pressed = in->pressed; full.released = in->released;
        give();
        return ENG_OK;
    });
}

EngResult engSetCursorCaptured(EngWorld* w, EngBool captured) {
    return guard<EngResult>(ENG_ERROR_INTERNAL, [&]() -> EngResult {
        if (EngResult r = checkWorld(w); r != ENG_OK) return r;
        if (ScriptHost* h = hostOf(w)) h->setCursorCaptured(captured != ENG_FALSE);
        return ENG_OK;
    });
}

EngBool engIsCursorCaptured(EngWorld* w) {
    return guard<EngBool>(ENG_FALSE, [&]() -> EngBool {
        ScriptHost* h = checkWorld(w) == ENG_OK ? hostOf(w) : nullptr;
        return h && h->cursorCaptured() ? ENG_TRUE : ENG_FALSE;
    });
}

// ── Physics ──────────────────────────────────────────────────────────────────
EngResult engRaycast(EngWorld* w, const EngRay* rays, uint32_t count, EngRayHit* hits) {
    return guard<EngResult>(ENG_ERROR_INTERNAL, [&]() -> EngResult {
        if (EngResult r = checkWorld(w); r != ENG_OK) return r;
        if (count && (!rays || !hits)) return fail(ENG_ERROR_INVALID_ARGUMENT, "count is not zero but rays or hits is NULL");
        // A NaN or infinity is the caller's mistake, not a miss; an infinite
        // length reached the physics (BUG-0235, as BUG-0128 was for scripts).
        for (uint32_t i = 0; i < count; ++i)
            if (!usable(rays[i].origin) || !finite(rays[i].direction) || !std::isfinite(rays[i].max_distance))
                return fail(ENG_ERROR_INVALID_ARGUMENT, "ray " + std::to_string(i) +
                            " has a number that is not finite, or an origin beyond 1e9");
        ScriptHost* h = hostOf(w);
        for (uint32_t i = 0; i < count; ++i) {
            const EngRay& ray = rays[i];
            EngRayHit& out = hits[i];
            std::memset(&out, 0, sizeof out);
            if (!h || !(ray.max_distance > 0.0f)) continue;
            const float len = std::sqrt(ray.direction.x * ray.direction.x + ray.direction.y * ray.direction.y +
                                        ray.direction.z * ray.direction.z);
            if (!(len > 0.0f)) continue;
            const RaycastHit r = h->raycast(ray.origin.x, ray.origin.y, ray.origin.z, ray.direction.x / len,
                                            ray.direction.y / len, ray.direction.z / len, ray.max_distance);
            if (!r.hit) continue;
            out.hit = ENG_TRUE;
            out.entity = (EngEntity)r.entity;
            out.point = {r.point[0], r.point[1], r.point[2]};
            out.normal = {r.normal[0], r.normal[1], r.normal[2]};
            out.distance = r.distance;
        }
        return ENG_OK;
    });
}

// ── Contacts (WO-052) ────────────────────────────────────────────────────────
// Pointers into the world's ContactStream, which physics rewrites at the next
// step: that is the lifetime the header states.
EngResult engGetContacts(EngWorld* w, const EngContact** out, uint32_t* count) {
    return guard<EngResult>(ENG_ERROR_INTERNAL, [&]() -> EngResult {
        if (out) *out = nullptr;
        if (count) *count = 0;
        if (EngResult r = checkWorld(w); r != ENG_OK) return r;
        if (!out || !count) return fail(ENG_ERROR_INVALID_ARGUMENT, "out or count is NULL");
        const ContactStream* s = engInternalWorldFlecs(w)->try_get<ContactStream>();
        if (s && !s->records.empty()) {
            *out = s->records.data();
            *count = (uint32_t)s->records.size();
        }
        return ENG_OK;
    });
}

EngResult engGetEntityContacts(EngWorld* w, EngEntity e, const EngContact** out, uint32_t* count) {
    return guard<EngResult>(ENG_ERROR_INTERNAL, [&]() -> EngResult {
        if (out) *out = nullptr;
        if (count) *count = 0;
        if (EngResult r = checkWorld(w); r != ENG_OK) return r;
        if (!out || !count) return fail(ENG_ERROR_INVALID_ARGUMENT, "out or count is NULL");
        if (EngResult r = engInternalCheckEntity(w, e); r != ENG_OK) return r;
        flecs::world& fw = *engInternalWorldFlecs(w);
        const CollisionEvents* ce = flecs::entity(fw, e).try_get<CollisionEvents>();
        const ContactStream* s = fw.try_get<ContactStream>();
        if (!ce || !s || ce->tick != s->tick) return ENG_OK;   // nothing this step
        // The C API refuses writes to core.CollisionEvents (WO-113), but C++
        // with the flecs world still can: trust it only as far as the stream
        // agrees, so a bad write is fewer records, never a bad pointer.
        const uint64_t first = ce->first, n = (uint64_t)ce->entered + ce->exited;
        if (!n || first + n > s->records.size()) return ENG_OK;
        const EngContact* r = s->records.data() + first;
        if (r[0].self != e || r[n - 1].self != e) return ENG_OK;
        *out = r;
        *count = (uint32_t)n;
        return ENG_OK;
    });
}

EngResult engMoveCharacter(EngWorld* w, EngEntity e, float vx, float vz) {
    return guard<EngResult>(ENG_ERROR_INTERNAL, [&]() -> EngResult {
        if (!usable(vx) || !usable(vz)) return fail(ENG_ERROR_INVALID_ARGUMENT, notUsable("the velocity"));
        ScriptHost* h = nullptr;
        if (EngResult r = character(w, e, &h); r != ENG_OK) return r;
        h->charMove(flecs::entity(*engInternalWorldFlecs(w), e), vx, vz);
        return ENG_OK;
    });
}

EngResult engJumpCharacter(EngWorld* w, EngEntity e, float speed) {
    return guard<EngResult>(ENG_ERROR_INTERNAL, [&]() -> EngResult {
        if (!usable(speed)) return fail(ENG_ERROR_INVALID_ARGUMENT, notUsable("the speed"));
        ScriptHost* h = nullptr;
        if (EngResult r = character(w, e, &h); r != ENG_OK) return r;
        h->charJump(flecs::entity(*engInternalWorldFlecs(w), e), speed);
        return ENG_OK;
    });
}

// ── Debug draw ───────────────────────────────────────────────────────────────
EngResult engDrawLine(EngWorld* w, EngVec3 from, EngVec3 to, EngVec3 c) {
    return guard<EngResult>(ENG_ERROR_INTERNAL, [&]() -> EngResult {
        if (EngResult r = checkWorld(w); r != ENG_OK) return r;
        if (dbg::DebugDraw* d = drawOf(w)) d->line({from.x, from.y, from.z}, {to.x, to.y, to.z}, color(c));
        return ENG_OK;
    });
}

EngResult engDrawSphere(EngWorld* w, EngVec3 center, float radius, EngVec3 c) {
    return guard<EngResult>(ENG_ERROR_INTERNAL, [&]() -> EngResult {
        if (EngResult r = checkWorld(w); r != ENG_OK) return r;
        if (!(radius >= 0.0f)) return fail(ENG_ERROR_INVALID_ARGUMENT, "radius is negative or not a number");
        if (dbg::DebugDraw* d = drawOf(w)) d->sphere({center.x, center.y, center.z}, radius, color(c));
        return ENG_OK;
    });
}

EngResult engDrawBox(EngWorld* w, EngVec3 center, EngVec3 half, EngVec3 c) {
    return guard<EngResult>(ENG_ERROR_INTERNAL, [&]() -> EngResult {
        if (EngResult r = checkWorld(w); r != ENG_OK) return r;
        if (dbg::DebugDraw* d = drawOf(w)) d->box({center.x, center.y, center.z}, {half.x, half.y, half.z}, color(c));
        return ENG_OK;
    });
}

// ── Sound ────────────────────────────────────────────────────────────────────
EngResult engPlaySound(EngWorld* w, const char* path, EngSound* out) {
    return guard<EngResult>(ENG_ERROR_INTERNAL, [&]() -> EngResult {
        if (out) *out = 0;
        if (EngResult r = checkWorld(w); r != ENG_OK) return r;
        if (EngResult r = checkPathArg(path); r != ENG_OK) return r;
        ScriptHost* h = hostOf(w);
        if (!h) return fail(ENG_ERROR_UNSUPPORTED, "no simulation is running in this world");
        const EngSound s = h->playSound(path);
        if (out) *out = s;
        return ENG_OK;
    });
}

EngResult engPlaySoundAt(EngWorld* w, const char* path, EngVec3 at, EngSound* out) {
    return guard<EngResult>(ENG_ERROR_INTERNAL, [&]() -> EngResult {
        if (out) *out = 0;
        if (EngResult r = checkWorld(w); r != ENG_OK) return r;
        if (EngResult r = checkPathArg(path); r != ENG_OK) return r;
        if (!finite(at)) return fail(ENG_ERROR_INVALID_ARGUMENT, "the position is not finite");
        ScriptHost* h = hostOf(w);
        if (!h) return fail(ENG_ERROR_UNSUPPORTED, "no simulation is running in this world");
        const EngSound s = h->playSoundAt(path, at.x, at.y, at.z);
        if (out) *out = s;
        return ENG_OK;
    });
}

EngResult engStopSound(EngWorld* w, EngSound sound) {
    return guard<EngResult>(ENG_ERROR_INTERNAL, [&]() -> EngResult {
        if (EngResult r = checkWorld(w); r != ENG_OK) return r;
        if (!sound) return ENG_OK;
        if (ScriptHost* h = hostOf(w)) h->stopSound(sound);
        return ENG_OK;
    });
}

// ── Navigation ───────────────────────────────────────────────────────────────
static_assert(sizeof(EngVec3) == 3 * sizeof(float), "EngVec3 is three packed floats, as a waypoint is");

// ── Pausing ──────────────────────────────────────────────────────────────────
EngResult engSetSimulationPaused(EngWorld* w, EngBool paused) {
    return guard<EngResult>(ENG_ERROR_INTERNAL, [&]() -> EngResult {
        ScriptHost* h = nullptr;
        if (EngResult r = running(w, &h); r != ENG_OK) return r;
        engInternalWorldRuntime(w)->setSimulationPaused(paused != ENG_FALSE);
        return ENG_OK;
    });
}

EngBool engIsSimulationPaused(EngWorld* w) {
    return guard<EngBool>(ENG_FALSE, [&]() -> EngBool {
        if (checkWorld(w) != ENG_OK || !hostOf(w)) return ENG_FALSE;
        return engInternalWorldRuntime(w)->simulationPaused() ? ENG_TRUE : ENG_FALSE;
    });
}

EngResult engGetPlayStart(EngWorld* w, EngPlayStart* out) {
    return guard<EngResult>(ENG_ERROR_INTERNAL, [&]() -> EngResult {
        if (EngResult r = checkWorld(w); r != ENG_OK) return r;
        if (!out) return fail(ENG_ERROR_INVALID_ARGUMENT, "out is NULL");
        EngineRuntime* rt = engInternalWorldRuntime(w);
        const EngineRuntime::PlayStart* s = rt ? rt->playStart() : nullptr;
        if (!s) return fail(ENG_ERROR_NOT_FOUND, "the session starts as its scene says");
        EngPlayStart full{};
        full.from_camera = s->fromCamera ? ENG_TRUE : ENG_FALSE;
        full.position = {s->position[0], s->position[1], s->position[2]};
        full.yaw_degrees = s->yawDegrees;
        full.entity = s->entity;
        return writeOut(out, full);
    });
}

EngResult engNavBuild(EngWorld* w, const EngNavBuildDesc* desc) {
    return guard<EngResult>(ENG_ERROR_INTERNAL, [&]() -> EngResult {
        if (EngResult r = checkWorld(w); r != ENG_OK) return r;
        nav::BuildConfig cfg;
        if (desc) {
            constexpr size_t kFirst = offsetof(EngNavBuildDesc, cell_size) + sizeof(float);
            if (desc->struct_size < kFirst) return fail(ENG_ERROR_INVALID_ARGUMENT, "desc's struct_size is too small (start it with ENG_INIT)");
            EngNavBuildDesc d{};
            std::memcpy(&d, desc, std::min<size_t>(desc->struct_size, sizeof d));
            auto within = [](float v, float lo, float hi, bool loOpen) { return std::isfinite(v) && (loOpen ? v > lo : v >= lo) && v < hi; };
            if (!within(d.agent_radius, 0, 100, true)) return fail(ENG_ERROR_INVALID_ARGUMENT, "agent_radius is not more than 0 (and under 100)");
            if (!within(d.agent_height, 0, 100, true)) return fail(ENG_ERROR_INVALID_ARGUMENT, "agent_height is not more than 0 (and under 100)");
            if (!within(d.agent_max_climb, 0, 100, false)) return fail(ENG_ERROR_INVALID_ARGUMENT, "agent_max_climb is not 0 or more (and under 100)");
            if (!within(d.agent_max_slope, 0, 90, true)) return fail(ENG_ERROR_INVALID_ARGUMENT, "agent_max_slope is not between 0 and 90 degrees");
            if (!within(d.cell_size, 0.01f, 100, false)) return fail(ENG_ERROR_INVALID_ARGUMENT, "cell_size is not 0.01 or more (and under 100)");
            cfg.agentRadius = d.agent_radius;
            cfg.agentHeight = d.agent_height;
            cfg.agentMaxClimb = d.agent_max_climb;
            cfg.agentMaxSlope = d.agent_max_slope;
            cfg.cellSize = d.cell_size;
            cfg.cellHeight = std::min(cfg.cellHeight, d.cell_size);
        }
        EngineRuntime* rt = engInternalWorldRuntime(w);
        if (!rt) return fail(ENG_ERROR_UNSUPPORTED, "this world has no engine to hold a navigation mesh");
        switch (rt->bakeNavMesh(*engInternalWorldFlecs(w), cfg)) {
        case EngineRuntime::NavBake::Baked: return ENG_OK;
        case EngineRuntime::NavBake::NoGeometry: return fail(ENG_ERROR_NOT_FOUND, "the world has no static body to walk on");
        default: return fail(ENG_ERROR_REFUSED, "the bake made nothing walkable (see the log)");
        }
    });
}

EngBool engNavReady(EngWorld* w) {
    return guard<EngBool>(ENG_FALSE, [&]() -> EngBool {
        ScriptHost* h = checkWorld(w) == ENG_OK ? hostOf(w) : nullptr;
        return h && h->navReady() ? ENG_TRUE : ENG_FALSE;
    });
}

EngResult engNavFindPath(EngWorld* w, EngVec3 from, EngVec3 to, EngVec3* points, uint32_t capacity, uint32_t* count) {
    return guard<EngResult>(ENG_ERROR_INTERNAL, [&]() -> EngResult {
        if (count) *count = 0;
        if (EngResult r = checkWorld(w); r != ENG_OK) return r;
        if (!count) return fail(ENG_ERROR_INVALID_ARGUMENT, "out_count is NULL");
        if (capacity && !points) return fail(ENG_ERROR_INVALID_ARGUMENT, "capacity is not zero but points is NULL");
        if (!finite(from) || !finite(to)) return fail(ENG_ERROR_INVALID_ARGUMENT, "from or to is not finite");
        if (!capacity) return ENG_OK;
        const int cap = capacity > (uint32_t)INT32_MAX ? INT32_MAX : (int)capacity;
        ScriptHost* h = hostOf(w);
        const int n = h ? h->navFindPath(from.x, from.y, from.z, to.x, to.y, to.z, &points[0].x, cap) : 0;
        *count = n > 0 ? (uint32_t)n : 0;
        return ENG_OK;
    });
}

EngResult engNavProject(EngWorld* w, EngVec3 p, EngVec3* out) {
    return guard<EngResult>(ENG_ERROR_INTERNAL, [&]() -> EngResult {
        if (EngResult r = checkWorld(w); r != ENG_OK) return r;
        if (!out) return fail(ENG_ERROR_INVALID_ARGUMENT, "out is NULL");
        if (!finite(p)) return fail(ENG_ERROR_INVALID_ARGUMENT, "the point is not finite");
        ScriptHost* h = hostOf(w);
        float q[3];
        if (!h || !h->navProject(p.x, p.y, p.z, q)) return fail(ENG_ERROR_NOT_FOUND, "no walkable ground near the point");
        *out = {q[0], q[1], q[2]};
        return ENG_OK;
    });
}

// ── Animation ────────────────────────────────────────────────────────────────
namespace {
// An entity whose model can be animated, in a running simulation.
EngResult animated(EngWorld* w, EngEntity e, ScriptHost** out) {
    if (EngResult r = engInternalCheckOwnEntity(w, e); r != ENG_OK) return r;
    *out = hostOf(w);
    if (!*out) return fail(ENG_ERROR_UNSUPPORTED, "no simulation is running in this world");
    switch ((*out)->animState(flecs::entity(*engInternalWorldFlecs(w), e))) {
    case AnimState::None:
        return fail(ENG_ERROR_NOT_FOUND, "entity " + std::to_string(e) + " has no animated model (or its model failed to load: see the log)");
    case AnimState::Loading: return fail(ENG_NOT_READY, "the model of entity " + std::to_string(e) + " is still loading");
    default: return ENG_OK;
    }
}
// And with a clip.
EngResult playing(EngWorld* w, EngEntity e, ScriptHost** out) {
    if (EngResult r = animated(w, e, out); r != ENG_OK) return r;
    if ((*out)->animState(flecs::entity(*engInternalWorldFlecs(w), e)) != AnimState::Animated)
        return fail(ENG_ERROR_NOT_FOUND, "entity " + std::to_string(e) + " plays no clip");
    return ENG_OK;
}
} // namespace

EngResult engPlayAnimation(EngWorld* w, EngEntity e, const char* clip, float fade) {
    return guard<EngResult>(ENG_ERROR_INTERNAL, [&]() -> EngResult {
        if (!clip || !*clip) return fail(ENG_ERROR_INVALID_ARGUMENT, "clip is NULL or empty");
        if (EngResult r = engInternalCheckText(clip, "clip"); r != ENG_OK) return r;
        if (!std::isfinite(fade) || fade < 0.0f) return fail(ENG_ERROR_INVALID_ARGUMENT, "fade_seconds is negative or not a number");
        ScriptHost* h = nullptr;
        if (EngResult r = animated(w, e, &h); r != ENG_OK) return r;
        if (!h->animPlay(flecs::entity(*engInternalWorldFlecs(w), e), clip, fade))
            return fail(ENG_ERROR_NOT_FOUND, std::string("'") + clip + "' does not play on entity " + std::to_string(e) +
                                                 ": no such clip, or it does not fit the skeleton (see the log)");
        return ENG_OK;
    });
}

EngResult engSetAnimationLooping(EngWorld* w, EngEntity e, EngBool looping) {
    return guard<EngResult>(ENG_ERROR_INTERNAL, [&]() -> EngResult {
        ScriptHost* h = nullptr;
        if (EngResult r = playing(w, e, &h); r != ENG_OK) return r;
        h->animSetLooping(flecs::entity(*engInternalWorldFlecs(w), e), looping != ENG_FALSE);
        return ENG_OK;
    });
}

EngResult engGetAnimationDuration(EngWorld* w, EngEntity e, float* out) {
    return guard<EngResult>(ENG_ERROR_INTERNAL, [&]() -> EngResult {
        if (out) *out = 0.0f;
        ScriptHost* h = nullptr;
        if (EngResult r = playing(w, e, &h); r != ENG_OK) return r;
        if (!out) return fail(ENG_ERROR_INVALID_ARGUMENT, "out_seconds is NULL");
        const float seconds = h->animDuration(flecs::entity(*engInternalWorldFlecs(w), e));
        if (seconds <= 0.0f) return fail(ENG_ERROR_NOT_FOUND, "entity " + std::to_string(e) + " plays no clip");
        *out = seconds;
        return ENG_OK;
    });
}

// ── Materials ────────────────────────────────────────────────────────────────
EngResult engLoadMaterial(EngWorld* w, const char* name, uint32_t* out) {
    return guard<EngResult>(ENG_ERROR_INTERNAL, [&]() -> EngResult {
        if (out) *out = 0;
        if (EngResult r = checkWorld(w); r != ENG_OK) return r;
        if (!out) return fail(ENG_ERROR_INVALID_ARGUMENT, "out_material is NULL");
        if (!name || !*name) return fail(ENG_ERROR_INVALID_ARGUMENT, "name is NULL or empty");
        if (EngResult r = engInternalCheckText(name, "name"); r != ENG_OK) return r;
        ScriptHost* h = hostOf(w);
        if (!h) return fail(ENG_ERROR_UNSUPPORTED, "no simulation is running in this world");
        const uint32_t m = h->assetLoadMaterial(name);
        if (!m) return fail(ENG_ERROR_NOT_FOUND, std::string("no material named '") + name + "' in this project");
        *out = m;
        return ENG_OK;
    });
}

EngResult engCreateMaterial(EngWorld* w, const EngMaterialDesc* desc, uint32_t* out) {
    return guard<EngResult>(ENG_ERROR_INTERNAL, [&]() -> EngResult {
        if (out) *out = 0;
        if (EngResult r = checkWorld(w); r != ENG_OK) return r;
        if (!out) return fail(ENG_ERROR_INVALID_ARGUMENT, "out_material is NULL");
        if (!desc) return fail(ENG_ERROR_INVALID_ARGUMENT, "desc is NULL");
        // The first desc ends at metallic: every caller has at least that. A
        // field appended later is defaulted here for a caller built before it.
        constexpr size_t kFirst = offsetof(EngMaterialDesc, metallic) + sizeof(float);
        if (desc->struct_size < kFirst) return fail(ENG_ERROR_INVALID_ARGUMENT, "desc's struct_size is too small (start it with ENG_INIT)");
        EngMaterialDesc d{};
        std::memcpy(&d, desc, std::min<size_t>(desc->struct_size, sizeof d));
        const EngVec3 c = d.base_color;
        if (!usable(c) || c.x < 0 || c.y < 0 || c.z < 0)
            return fail(ENG_ERROR_INVALID_ARGUMENT, "base_color is not finite, is negative or is beyond 1e9");
        if (!(d.roughness >= 0 && d.roughness <= 1)) return fail(ENG_ERROR_INVALID_ARGUMENT, "roughness is not within 0 to 1");
        if (!(d.metallic >= 0 && d.metallic <= 1)) return fail(ENG_ERROR_INVALID_ARGUMENT, "metallic is not within 0 to 1");
        EngineRuntime* rt = engInternalWorldRuntime(w);
        if (!rt) return fail(ENG_ERROR_UNSUPPORTED, "this world has no engine to hold a material");
        const float color[4] = {c.x, c.y, c.z, 1.0f};
        const MaterialHandle m = rt->assetService().addStandardMaterial(color, d.roughness, d.metallic, "engCreateMaterial");
        if (!m.valid()) return fail(ENG_ERROR_REFUSED, "the engine holds as many materials as a draw can tell apart; unload some first");
        *out = m.id;
        return ENG_OK;
    });
}

// ── Built-in meshes ──────────────────────────────────────────────────────────
EngResult engGetPrimitiveMesh(EngWorld* w, EngPrimitive kind, uint32_t* out) {
    return guard<EngResult>(ENG_ERROR_INTERNAL, [&]() -> EngResult {
        if (out) *out = 0;
        if (EngResult r = checkWorld(w); r != ENG_OK) return r;
        if (!out) return fail(ENG_ERROR_INVALID_ARGUMENT, "out_mesh is NULL");
        if (kind > ENG_PRIMITIVE_SPHERE) return fail(ENG_ERROR_INVALID_ARGUMENT, "primitive " + std::to_string(kind) + " is not an EngPrimitive");
        EngineRuntime* rt = engInternalWorldRuntime(w);
        const MeshHandle m = rt ? rt->primitiveMesh(kind == ENG_PRIMITIVE_CUBE    ? "cube"
                                                    : kind == ENG_PRIMITIVE_PLANE ? "plane"
                                                                                  : "sphere")
                                : MeshHandle{};
        if (!m.valid()) return fail(ENG_ERROR_UNSUPPORTED, "this host draws nothing: it has no meshes");
        *out = m.id;
        return ENG_OK;
    });
}

// ── Assets (eng_assets.h) ────────────────────────────────────────────────────
namespace {
template <class Load>
EngResult loadInto(EngWorld* w, const char* path, uint32_t* out, const char* what, Load load) {
    return guard<EngResult>(ENG_ERROR_INTERNAL, [&]() -> EngResult {
        if (out) *out = 0;
        ScriptHost* h = nullptr;
        if (EngResult r = running(w, &h); r != ENG_OK) return r;
        if (!out) return fail(ENG_ERROR_INVALID_ARGUMENT, "out is NULL");
        if (EngResult r = checkPathArg(path); r != ENG_OK) return r;
        const uint32_t id = load(h, path);
        if (!id) return fail(ENG_ERROR_NOT_FOUND, std::string(what) + " '" + path + "' did not load (see the log)");
        *out = id;
        return ENG_OK;
    });
}
template <class Unload>
EngResult unloadIt(EngWorld* w, uint32_t id, const char* what, Unload unload) {
    return guard<EngResult>(ENG_ERROR_INTERNAL, [&]() -> EngResult {
        ScriptHost* h = nullptr;
        if (EngResult r = running(w, &h); r != ENG_OK) return r;
        if (!id || !unload(h, id)) return fail(ENG_ERROR_NOT_FOUND, std::string(what) + " " + std::to_string(id) + " is not loaded");
        return ENG_OK;
    });
}
template <class Request>
EngResult requestIt(EngWorld* w, const char* path, Request request) {
    return guard<EngResult>(ENG_ERROR_INTERNAL, [&]() -> EngResult {
        ScriptHost* h = nullptr;
        if (EngResult r = running(w, &h); r != ENG_OK) return r;
        if (EngResult r = checkPathArg(path); r != ENG_OK) return r;
        request(h, path);
        return ENG_OK;
    });
}
template <class Query>
EngResult loadedInto(EngWorld* w, const char* path, uint32_t* out, Query query) {
    return guard<EngResult>(ENG_ERROR_INTERNAL, [&]() -> EngResult {
        if (out) *out = 0;
        ScriptHost* h = nullptr;
        if (EngResult r = running(w, &h); r != ENG_OK) return r;
        if (!out) return fail(ENG_ERROR_INVALID_ARGUMENT, "out is NULL");
        if (EngResult r = checkPathArg(path); r != ENG_OK) return r;
        *out = query(h, path);
        return ENG_OK;
    });
}
}  // namespace

EngResult engLoadMesh(EngWorld* w, const char* path, uint32_t* out) {
    return loadInto(w, path, out, "mesh", [](ScriptHost* h, const char* p) { return h->assetLoadMesh(p); });
}
EngResult engLoadTexture(EngWorld* w, const char* path, uint32_t* out) {
    return loadInto(w, path, out, "texture", [](ScriptHost* h, const char* p) { return h->assetLoadTexture(p); });
}
EngResult engUnloadMesh(EngWorld* w, uint32_t mesh) {
    return unloadIt(w, mesh, "mesh", [](ScriptHost* h, uint32_t id) { return h->assetUnloadMesh(id); });
}
EngResult engUnloadTexture(EngWorld* w, uint32_t texture) {
    return unloadIt(w, texture, "texture", [](ScriptHost* h, uint32_t id) { return h->assetUnloadTexture(id); });
}
// A material is the engine's, not the simulation's: one made before Play, or
// with no Play at all (engCreateMaterial), is released the same way.
EngResult engUnloadMaterial(EngWorld* w, uint32_t material) {
    return guard<EngResult>(ENG_ERROR_INTERNAL, [&]() -> EngResult {
        if (EngResult r = checkWorld(w); r != ENG_OK) return r;
        EngineRuntime* rt = engInternalWorldRuntime(w);
        if (!rt || !material || !rt->ctx().materials.getMaterial(MaterialHandle{material}))
            return fail(ENG_ERROR_NOT_FOUND, "material " + std::to_string(material) + " is not loaded");
        // A model's or a UI panel's is its owner's: freed here, its slot would go
        // to the next material made, and the owner would free that instead.
        if (!rt->assetService().unloadMaterial(MaterialHandle{material}))
            return fail(ENG_ERROR_REFUSED, "material " + std::to_string(material) +
                        " is the engine's (a model's or a UI panel's), not one engLoadMaterial or engCreateMaterial gave");
        return ENG_OK;
    });
}
EngResult engRequestMesh(EngWorld* w, const char* path) {
    return requestIt(w, path, [](ScriptHost* h, const char* p) { h->assetLoadMeshAsync(p); });
}
EngResult engRequestTexture(EngWorld* w, const char* path) {
    return requestIt(w, path, [](ScriptHost* h, const char* p) { h->assetLoadTextureAsync(p); });
}
EngResult engGetLoadedMesh(EngWorld* w, const char* path, uint32_t* out) {
    return loadedInto(w, path, out, [](ScriptHost* h, const char* p) { return h->assetQueryMesh(p); });
}
EngResult engGetLoadedTexture(EngWorld* w, const char* path, uint32_t* out) {
    return loadedInto(w, path, out, [](ScriptHost* h, const char* p) { return h->assetQueryTexture(p); });
}
EngBool engIsAssetLoading(EngWorld* w, const char* path) {
    return guard<EngBool>(ENG_FALSE, [&]() -> EngBool {
        ScriptHost* h = checkWorld(w) == ENG_OK ? hostOf(w) : nullptr;
        return h && checkPathArg(path) == ENG_OK && h->assetIsLoading(path) ? ENG_TRUE : ENG_FALSE;
    });
}
EngResult engGetAssetCounts(EngWorld* w, EngAssetCounts* out) {
    return guard<EngResult>(ENG_ERROR_INTERNAL, [&]() -> EngResult {
        ScriptHost* h = nullptr;
        if (EngResult r = running(w, &h); r != ENG_OK) return r;
        EngAssetCounts c{};
        c.meshes = (uint32_t)h->assetMeshCount();
        c.textures = (uint32_t)h->assetTextureCount();
        c.materials = (uint32_t)h->assetMaterialCount();
        return writeOut(out, c);
    });
}

EngResult engLoadScene(EngWorld* w, const char* path, EngScene* out) {
    return loadInto(w, path, out, "scene", [](ScriptHost* h, const char* p) { return h->sceneLoad(p); });
}
EngResult engSpawnPrefab(EngWorld* w, const char* path, EngEntity* out) {
    return guard<EngResult>(ENG_ERROR_INTERNAL, [&]() -> EngResult {
        if (out) *out = 0;
        ScriptHost* h = nullptr;
        if (EngResult r = running(w, &h); r != ENG_OK) return r;
        if (!out) return fail(ENG_ERROR_INVALID_ARGUMENT, "out_root is NULL");
        if (EngResult r = checkPathArg(path); r != ENG_OK) return r;
        // A copy is made at once (SceneService::spawnPrefab), and inside a
        // query's iteration a table is locked: as engCloneEntity.
        if (engInternalOpenIterations(w))
            return fail(ENG_ERROR_REFUSED, "not between engQueryBegin and engQueryEnd (a system with no query may spawn)");
        std::string why;
        const uint64_t root = h->prefabSpawn(path, why);
        if (!root) return fail(ENG_ERROR_NOT_FOUND, why);
        // Spawned by game code: the copy and its parts are never saved (made.h).
        if (flecs::world* fw = engInternalWorldFlecs(w); fw && makesMade(*fw)) flecs::entity(*fw, root).add<Made>();
        *out = root;
        return ENG_OK;
    });
}
EngResult engUnloadScene(EngWorld* w, EngScene scene) {
    return unloadIt(w, scene, "scene", [](ScriptHost* h, uint32_t id) { return h->sceneUnload(id); });
}
EngResult engPreloadScene(EngWorld* w, const char* path) {
    return requestIt(w, path, [](ScriptHost* h, const char* p) { h->scenePreload(p); });
}
EngBool engIsSceneReady(EngWorld* w, const char* path) {
    return guard<EngBool>(ENG_FALSE, [&]() -> EngBool {
        ScriptHost* h = checkWorld(w) == ENG_OK ? hostOf(w) : nullptr;
        return h && checkPathArg(path) == ENG_OK && h->sceneIsReady(path) ? ENG_TRUE : ENG_FALSE;
    });
}
EngResult engGetSceneEntityCount(EngWorld* w, EngScene scene, uint32_t* out) {
    return guard<EngResult>(ENG_ERROR_INTERNAL, [&]() -> EngResult {
        if (out) *out = 0;
        ScriptHost* h = nullptr;
        if (EngResult r = running(w, &h); r != ENG_OK) return r;
        if (!out) return fail(ENG_ERROR_INVALID_ARGUMENT, "out is NULL");
        const uint32_t n = scene ? h->sceneEntityCount(scene) : 0;
        if (!n && !h->sceneLoaded(scene)) return fail(ENG_ERROR_NOT_FOUND, "scene " + std::to_string(scene) + " is not loaded");
        *out = n;
        return ENG_OK;
    });
}
EngResult engChangeScene(EngWorld* w, const char* path, EngScene* out) {
    return guard<EngResult>(ENG_ERROR_INTERNAL, [&]() -> EngResult {
        if (out) *out = 0;
        ScriptHost* h = nullptr;
        if (EngResult r = running(w, &h); r != ENG_OK) return r;
        if (!out) return fail(ENG_ERROR_INVALID_ARGUMENT, "out is NULL");
        if (EngResult r = checkPathArg(path); r != ENG_OK) return r;
        EngineRuntime* rt = engInternalWorldRuntime(w);
        if (!rt) return fail(ENG_ERROR_UNSUPPORTED, "this world has no engine to load a scene into");
        if (engInternalWorldFlecs(w)->is_deferred())
            return fail(ENG_ERROR_REFUSED, "not while a query is being iterated: call it outside the batch loop");
        std::string why;
        const uint32_t id = rt->changeScene(path, &why);
        if (!id) return fail(ENG_ERROR_NOT_FOUND, why);
        *out = id;
        return ENG_OK;
    });
}
uint32_t engGetLoadedSceneCount(EngWorld* w) {
    return guard<uint32_t>(0, [&]() -> uint32_t {
        ScriptHost* h = checkWorld(w) == ENG_OK ? hostOf(w) : nullptr;
        return h ? h->sceneActiveCount() : 0;
    });
}

// ── Time (eng_world.h) ───────────────────────────────────────────────────────
EngResult engGetTime(EngWorld* w, EngTime* out) {
    return guard<EngResult>(ENG_ERROR_INTERNAL, [&]() -> EngResult {
        ScriptHost* h = nullptr;
        if (EngResult r = running(w, &h); r != ENG_OK) return r;
        EngTime t{};
        t.delta_seconds = h->dt();
        t.elapsed_seconds = h->elapsed();
        t.frame = h->frame();
        return writeOut(out, t);
    });
}

// ── Random numbers (eng_world.h, WO-143; components/sim_random.h) ────────────
namespace {
EngResult randomOf(EngWorld* w, SimRandom** out) {
    ScriptHost* h = nullptr;
    if (EngResult r = running(w, &h); r != ENG_OK) return r;
    flecs::world* fw = engInternalWorldFlecs(w);
    *out = fw ? fw->try_get_mut<SimRandom>() : nullptr;
    return *out ? ENG_OK : fail(ENG_ERROR_INTERNAL, "this simulation's world has no random streams");
}
}  // namespace
EngResult engRandomFloat(EngWorld* w, const char* stream, float* out) {
    return guard<EngResult>(ENG_ERROR_INTERNAL, [&]() -> EngResult {
        if (out) *out = 0;
        SimRandom* r = nullptr;
        if (EngResult e = randomOf(w, &r); e != ENG_OK) return e;
        if (!out) return fail(ENG_ERROR_INVALID_ARGUMENT, "out is NULL");
        *out = r->unit(stream ? stream : "");
        return ENG_OK;
    });
}
EngResult engRandomInteger(EngWorld* w, const char* stream, int64_t low, int64_t high, int64_t* out) {
    return guard<EngResult>(ENG_ERROR_INTERNAL, [&]() -> EngResult {
        if (out) *out = 0;
        SimRandom* r = nullptr;
        if (EngResult e = randomOf(w, &r); e != ENG_OK) return e;
        if (!out) return fail(ENG_ERROR_INVALID_ARGUMENT, "out is NULL");
        if (low > high)
            return fail(ENG_ERROR_INVALID_ARGUMENT, "low is " + std::to_string(low) + ", above high, " +
                        std::to_string(high));
        *out = r->range(stream ? stream : "", low, high);
        return ENG_OK;
    });
}

// ── Timers (eng_world.h, WO-110; components/timers.h) ───────────────────────
namespace {
EngResult timerStale(EngTimer t) {
    return fail(ENG_ERROR_STALE_HANDLE, "timer " + std::to_string(t) +
                " is not one of yours in this simulation (destroyed, a one-shot whose fire was taken, "
                "another kit's, or made in an earlier Play)");
}
// The simulation's timers, its world's (made when the simulation's world was
// given to the script host, outside any deferred scope).
EngResult timersOf(EngWorld* w, ScriptHost** h, Timers** out) {
    if (EngResult r = running(w, h); r != ENG_OK) return r;
    flecs::world* fw = engInternalWorldFlecs(w);
    *out = fw ? fw->try_get_mut<Timers>() : nullptr;
    return *out ? ENG_OK : fail(ENG_ERROR_INTERNAL, "this simulation's world has no timer table");
}
}  // namespace
EngResult engCreateTimer(EngWorld* w, double seconds, EngBool repeat, EngTimer* out) {
    return guard<EngResult>(ENG_ERROR_INTERNAL, [&]() -> EngResult {
        if (out) *out = 0;
        ScriptHost* h = nullptr;
        Timers* t = nullptr;
        if (EngResult r = timersOf(w, &h, &t); r != ENG_OK) return r;
        if (!out) return fail(ENG_ERROR_INVALID_ARGUMENT, "out is NULL");
        if (!std::isfinite(seconds) || seconds < 0)
            return fail(ENG_ERROR_INVALID_ARGUMENT, "seconds is " + std::to_string(seconds) +
                        ", and it is a finite number, 0 or more");
        if (repeat && seconds < Timers::kMinPeriod)
            return fail(ENG_ERROR_INVALID_ARGUMENT, "seconds is " + std::to_string(seconds) +
                        ", and a repeating timer's is 0.001 or more");
        const uint32_t id = t->create(engInternalOwner(w), h->elapsed(), seconds, repeat != ENG_FALSE);
        if (!id) return fail(ENG_ERROR_OUT_OF_MEMORY, "every timer id has been used");
        *out = id;
        return ENG_OK;
    });
}
EngResult engDestroyTimer(EngWorld* w, EngTimer timer) {
    return guard<EngResult>(ENG_ERROR_INTERNAL, [&]() -> EngResult {
        ScriptHost* h = nullptr;
        Timers* t = nullptr;
        if (EngResult r = timersOf(w, &h, &t); r != ENG_OK) return r;
        return t->destroy(engInternalOwner(w), timer) ? ENG_OK : timerStale(timer);
    });
}
EngResult engTakeTimerFires(EngWorld* w, EngTimer timer, uint32_t* out) {
    return guard<EngResult>(ENG_ERROR_INTERNAL, [&]() -> EngResult {
        if (out) *out = 0;
        ScriptHost* h = nullptr;
        Timers* t = nullptr;
        if (EngResult r = timersOf(w, &h, &t); r != ENG_OK) return r;
        if (!out) return fail(ENG_ERROR_INVALID_ARGUMENT, "out_fires is NULL");
        return t->take(engInternalOwner(w), timer, h->elapsed(), out) ? ENG_OK : timerStale(timer);
    });
}
EngResult engGetTimerRemaining(EngWorld* w, EngTimer timer, double* out) {
    return guard<EngResult>(ENG_ERROR_INTERNAL, [&]() -> EngResult {
        if (out) *out = 0;
        ScriptHost* h = nullptr;
        Timers* t = nullptr;
        if (EngResult r = timersOf(w, &h, &t); r != ENG_OK) return r;
        if (!out) return fail(ENG_ERROR_INVALID_ARGUMENT, "out_seconds is NULL");
        return t->remaining(engInternalOwner(w), timer, h->elapsed(), out) ? ENG_OK : timerStale(timer);
    });
}

// ── Bodies (eng_physics.h) ───────────────────────────────────────────────────
namespace {
template <class Do>
EngResult body(EngWorld* w, EngEntity e, EngVec3 v, const char* what, Do act) {
    return guard<EngResult>(ENG_ERROR_INTERNAL, [&]() -> EngResult {
        if (!usable(v)) return fail(ENG_ERROR_INVALID_ARGUMENT, notUsable((std::string("the ") + what).c_str()));
        if (EngResult r = engInternalCheckEntity(w, e); r != ENG_OK) return r;
        ScriptHost* h = nullptr;
        if (EngResult r = running(w, &h); r != ENG_OK) return r;
        flecs::entity en(*engInternalWorldFlecs(w), e);
        if (ScriptHost::isEngineEntity(en)) return fail(ENG_ERROR_REFUSED, "entity " + std::to_string(e) + " is the engine's own");
        return act(h, en, v);
    });
}
}  // namespace

EngResult engSetVelocity(EngWorld* w, EngEntity e, EngVec3 v) {
    return body(w, e, v, "velocity", [](ScriptHost* h, flecs::entity en, EngVec3 x) {
        h->setVelocity(en, x.x, x.y, x.z);
        return ENG_OK;
    });
}
EngResult engApplyImpulse(EngWorld* w, EngEntity e, EngVec3 v) {
    return body(w, e, v, "impulse", [](ScriptHost* h, flecs::entity en, EngVec3 x) {
        h->applyImpulse(en, x.x, x.y, x.z);
        return ENG_OK;
    });
}
EngResult engTeleport(EngWorld* w, EngEntity e, EngVec3 v) {
    return body(w, e, v, "position", [](ScriptHost* h, flecs::entity en, EngVec3 x) -> EngResult {
        // false means no body moved; the Transform is still set (the kit
        // ABI's contract), and with no body that is the whole teleport.
        if (h->teleport(en, x.x, x.y, x.z) || en.has<Transform>()) return ENG_OK;
        return fail(ENG_ERROR_REFUSED, "entity " + std::to_string(en.id()) + " has no body and no core.Transform");
    });
}

// ── Jobs: the pool, as the kit ABI's EngineApiJobsV1 gives it ───────────────
uint32_t engGetWorkerCount(void) { return jobs::workerCount(); }

EngResult engParallelFor(uint32_t count, uint32_t grain, EngParallelFn fn, void* user) {
    return guard<EngResult>(ENG_ERROR_INTERNAL, [&]() -> EngResult {
        if (!fn) return fail(ENG_ERROR_INVALID_ARGUMENT, "engParallelFor: fn is NULL");
        if (count == 0) return ENG_OK;
        // With no pool it runs on the caller, still as a job (a scratch scope),
        // as engineJobsParallelFor does (BUG-0229).
        jobs::parallelFor("eng", count, grain, [fn, user](uint32_t b, uint32_t e) { fn(user, b, e); });
        return ENG_OK;
    });
}

EngResult engRunOnMain(EngMainFn fn, void* user) {
    return guard<EngResult>(ENG_ERROR_INTERNAL, [&]() -> EngResult {
        if (!fn) return fail(ENG_ERROR_INVALID_ARGUMENT, "engRunOnMain: fn is NULL");
        // As engineJobsOnMain: at once only on the main thread with no pool;
        // from any other thread it waits for the pump (BUG-0206).
        if (!jobs::initialized() && jobs::isMainThread()) { fn(user); return ENG_OK; }
        jobs::onMain([fn, user] { fn(user); });
        return ENG_OK;
    });
}

// ── The log ──────────────────────────────────────────────────────────────────
void engLog(EngLogLevel level, const char* category, const char* message) {
    guard<int>(0, [&] {
        if (!message) return 0;
        // Refused, not written: a log line that is not UTF-8 breaks every
        // reader of the log (the editor's console, a JSON sink). Said, so the
        // message is not lost without a word.
        if (engInternalCheckText(category, "category") != ENG_OK || engInternalCheckText(message, "message") != ENG_OK) {
            LOG_WARN("engLog", "a message was refused: %s", engGetLastErrorMessage());
            return 0;
        }
        elog::Level l;
        switch (level) {
        case ENG_LOG_TRACE: l = elog::Level::Trace; break;
        case ENG_LOG_DEBUG: l = elog::Level::Debug; break;
        case ENG_LOG_INFO: l = elog::Level::Info; break;
        case ENG_LOG_SUCCESS: l = elog::Level::Success; break;
        case ENG_LOG_WARN: l = elog::Level::Warning; break;
        default: l = elog::Level::Error; break;
        }
#if !defined(ENGINE_LOG_TRACE)
        if (l == elog::Level::Trace) return 0;
#endif
        elog::Category* c = elog::categoryCopied(category);   // a kit's string need not outlive the call
        if (elog::enabled(c, l)) elog::write(c, l, "%s", message);
        return 0;
    });
}
