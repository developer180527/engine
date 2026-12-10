#pragma once
// ── Timers: the simulation world's (eng_world.h engCreateTimer, WO-110) ─────
// A world singleton, so a timer is world state: it ends with its simulation's
// world, and anything that copies the world (a rollback, a save) copies it.
//
// Lazy: a timer is its start and period, and an ask works out from the
// simulation's elapsed time how many times it has fired. Nothing ticks them,
// so they cost nothing between asks.
//
// Owned: each timer is its creator's (the C API's current owner: a kit, a
// module; scripts and the program are the null owner). Another owner's handle
// is not one of yours (stale), and an owner's timers go with its systems and
// queries when it stops or reloads (engInternalDropOwned).
//
// Ids are never reused in the process, so a handle from an earlier Play, or
// one already reclaimed, is refused, not aliased. A one-shot is reclaimed when
// its fire is taken: its handle is then stale.

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <unordered_map>

struct Timers {
    // The shortest repeating period: a millisecond, far under a step and far
    // over kSlack, so a timer never fires as it is made and a count never
    // outgrows its integer (engCreateTimer refuses less).
    static constexpr double kMinPeriod = 1e-3;
    // Elapsed time is a sum of fixed steps, and the step is a float
    // (0.016666668): thirty of them are not exactly 0.5, and a timer of 0.5 s
    // must fire on the 30th step, not the 31st. A microsecond, far under a step.
    static constexpr double kSlack = 1e-6;

    struct Timer {
        double start = 0, period = 0;
        bool repeat = false;
        uint64_t taken = 0;
        const void* owner = nullptr;
    };
    std::unordered_map<uint32_t, Timer> live;

    // 0 when every id has been handed out: refused from then on, never wrapped.
    uint32_t create(const void* owner, double now, double seconds, bool repeat) {
        uint32_t id = nextId().load(std::memory_order_relaxed);
        do {
            if (id == 0) return 0;
        } while (!nextId().compare_exchange_weak(id, id + 1, std::memory_order_relaxed));
        live[id] = Timer{now, seconds, repeat, 0, owner};
        return id;
    }
    bool destroy(const void* owner, uint32_t id) {
        auto it = find(owner, id);
        if (it == live.end()) return false;
        live.erase(it);
        return true;
    }
    // Fires since last asked; a one-shot's fire, once taken, ends it.
    bool take(const void* owner, uint32_t id, double now, uint32_t* fires) {
        auto it = find(owner, id);
        if (it == live.end()) return false;
        Timer& t = it->second;
        const uint64_t n = count(t, now);
        *fires = (uint32_t)std::min<uint64_t>(n - t.taken, UINT32_MAX);
        t.taken = n;
        if (!t.repeat && n == 1) live.erase(it);
        return true;
    }
    bool remaining(const void* owner, uint32_t id, double now, double* out) const {
        auto it = live.find(id);
        if (it == live.end() || it->second.owner != owner) return false;
        const Timer& t = it->second;
        const double since = now - t.start;
        if (!t.repeat) *out = since >= t.period - kSlack ? 0.0 : t.period - since;
        // Within kSlack of a fire it has fired: never more than a period.
        else           *out = std::clamp(t.period - (since - (double)count(t, now) * t.period), 0.0, t.period);
        return true;
    }
    // An owner stopping: its timers go. How many.
    uint32_t dropOwned(const void* owner) {
        uint32_t n = 0;
        for (auto it = live.begin(); it != live.end();)
            if (it->second.owner == owner) { it = live.erase(it); ++n; }
            else ++it;
        return n;
    }

    static uint64_t count(const Timer& t, double now) {
        const double since = now - t.start;
        if (!t.repeat) return since >= t.period - kSlack ? 1 : 0;
        if (since < 0) return 0;
        const double n = (since + kSlack) / t.period;
        return n < 1.8e19 ? (uint64_t)n : UINT64_MAX;   // a cast past uint64_t is undefined
    }
    // For tests: as if this many ids had been handed out.
    static void useIdsUpTo(uint32_t next) { nextId().store(next, std::memory_order_relaxed); }

private:
    std::unordered_map<uint32_t, Timer>::iterator find(const void* owner, uint32_t id) {
        auto it = live.find(id);
        return it != live.end() && it->second.owner == owner ? it : live.end();
    }
    static std::atomic<uint32_t>& nextId() {
        static std::atomic<uint32_t> next{1};
        return next;
    }
};
