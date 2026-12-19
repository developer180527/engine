// ── engine::jobs — the native backend (DR-0036) ─────────────────────────────
//
// A work-stealing scheduler written for this engine. STANDARD C++ ONLY: threads
// through engine::threads::start, parking through std::mutex and
// std::condition_variable, everything else atomics. There is no OS call in this
// file, so a platform layer can supply threads and parking later by replacing
// those two things and nothing else.
//
// THE SHAPE
//   * One queue set per pool thread (the main thread is slot 0, workers 1..N):
//     a lock-free deque per priority (Chase-Lev, in the form proven for weak
//     memory models by Lê, Pop, Cohen and Zappa Nardelli, 2013). The owner
//     pushes and pops at the bottom (the newest job, still warm in its cache)
//     without a lock; thieves take from the top (the oldest) with one
//     compare-and-swap. A locked queue was measured first: with one producer
//     and eleven thieves on one lock, submission cost 1.2 µs a job.
//   * Threads the engine did not start (a kit's, a provider's) have no slot.
//     Their jobs go to a few shared, locked injection queues that every worker
//     also takes from. So there is no registration and no limit on how many
//     such threads there are.
//   * A worker takes the highest priority it can find: its own queue, the
//     injection queue, then a victim's, before looking at the next priority.
//
// WAKING, which is where this backend earns its place
//   * A push wakes at most as many sleepers as it added jobs, never all of them.
//   * A worker that finds nothing keeps looking for a short time (spinMicros)
//     before it sleeps, so work that arrives within a frame finds it awake.
//   * When nothing is submitted, every worker is asleep on a condition variable
//     and the pool costs nothing (DR-0011).
//   The measurements, on six platforms, are in info.md.
//
//   * Nobody is woken while a worker is already LOOKING for work (g_searching):
//     that worker will find the new job sooner than a sleeper could be woken.
//     When the last searcher finds a job and more are queued, it wakes one
//     sleeper to search in its place. (The Go scheduler's rule. Without it one
//     producer feeding short jobs paid for a wake-up on every submission:
//     800 000 of them in the benchmark.)
//
// NO LOST WAKE-UP. A sleeper increments g_sleepers, fences, and THEN looks at
// every queue (anyQueued); a pusher publishes the job in its queue, fences
// (wake() starts with the fence), and THEN reads g_sleepers. With a seq_cst
// fence on both sides at least one of them sees the other: the sleeper sees the
// job, or the pusher sees the sleeper. The sleeper holds g_sleepMu from its
// check until it is inside wait(); the pusher takes and releases that mutex
// before it notifies, so the notify cannot land in between. A searcher stops
// being one (g_searching--) BEFORE that check, so a pusher that skipped the
// wake because it saw a searcher is seen by that searcher's check.
//
// NO SHARED COUNT OF QUEUED JOBS. There was one (g_pending): a seq_cst add on
// every push and a seq_cst subtract on every take, one cache line that every
// core wrote. The queues already say whether they hold anything, so the
// sleeper asks them instead; the cost moved to the side that is about to sleep.
//
// parallelFor ALLOCATES NOTHING. The job lives on the caller's stack; what is
// queued are "tickets" that point at it. Whoever holds a ticket claims ranges
// from a shared counter until none are left. The caller claims too, then takes
// back whatever tickets nobody started, then waits (helping) for the rest.
#include "core/jobs/jobs.h"
#include "core/jobs/jobs_shared.h"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <exception>
#include <memory>
#include <mutex>
#include <cstdlib>
#include <thread>
#include <vector>

#include "core/logger.h"
#include "core/memory/mem.h"
#include "core/profiler.h"
#include "core/thread_qos.h"
#include "core/thread_start.h"

namespace jobs {
namespace {

inline void cpuRelax() { detail::relax(); }

constexpr int      kPriorities = 3;
constexpr uint32_t kRingSize   = 1024;             // per priority, per thread; power of two
constexpr uint32_t kRingMask   = kRingSize - 1;
constexpr int      kDefaultSpinMicros = 100;

struct Task {
    void (*exec)(Task*) = nullptr;
};

struct SpinLock {
    std::atomic_flag f = ATOMIC_FLAG_INIT;
    void lock() {
        int spins = 0;
        while (f.test_and_set(std::memory_order_acquire)) {
            if (++spins < 64) cpuRelax();
            else { std::this_thread::yield(); spins = 0; }   // the holder was descheduled
        }
    }
    void unlock() { f.clear(std::memory_order_release); }
};

// An injection queue: many producers, many consumers, one small lock. `size` is
// read without the lock so an empty one costs a single load.
struct alignas(64) Ring {
    SpinLock              lock;
    uint32_t              head = 0, tail = 0;      // under lock; tail - head == count
    std::atomic<uint32_t> size{0};
    Task*                 items[kRingSize];

    bool push(Task* t) {
        lock.lock();
        if (tail - head == kRingSize) { lock.unlock(); return false; }
        items[tail++ & kRingMask] = t;
        size.store(tail - head, std::memory_order_relaxed);
        lock.unlock();
        return true;
    }
    Task* popTop() {               // oldest
        if (size.load(std::memory_order_relaxed) == 0) return nullptr;
        lock.lock();
        Task* t = nullptr;
        if (tail != head) { t = items[head++ & kRingMask]; size.store(tail - head, std::memory_order_relaxed); }
        lock.unlock();
        return t;
    }
};

// The owner's queue: Chase-Lev, fixed capacity. push() and pop() are called by
// the owning thread only; steal() by anyone. A full deque refuses the push and
// the submitter runs the job itself.
struct Deque {
    alignas(64) std::atomic<int64_t> top{0};
    alignas(64) std::atomic<int64_t> bottom{0};
    alignas(64) std::atomic<Task*>   items[kRingSize];

    bool push(Task* t) {
        const int64_t b  = bottom.load(std::memory_order_relaxed);
        const int64_t tp = top.load(std::memory_order_acquire);
        if (b - tp >= (int64_t)kRingSize) return false;
        items[b & kRingMask].store(t, std::memory_order_relaxed);
        bottom.store(b + 1, std::memory_order_release);
        return true;
    }
    Task* pop() {
        const int64_t b = bottom.load(std::memory_order_relaxed) - 1;
        bottom.store(b, std::memory_order_relaxed);
        std::atomic_thread_fence(std::memory_order_seq_cst);
        int64_t tp = top.load(std::memory_order_relaxed);
        Task* t = nullptr;
        if (tp <= b) {
            t = items[b & kRingMask].load(std::memory_order_relaxed);
            if (tp == b) {   // the last one: race the thieves for it
                if (!top.compare_exchange_strong(tp, tp + 1, std::memory_order_seq_cst, std::memory_order_relaxed))
                    t = nullptr;
                bottom.store(b + 1, std::memory_order_relaxed);
            }
        } else {
            bottom.store(b + 1, std::memory_order_relaxed);
        }
        return t;
    }
    // nullptr when empty or when another thief won the race; `lost` says which.
    // A lost race is NOT an empty queue: the caller must try that priority
    // again before looking at a lower one, or under contention a thief that
    // lost on a Frame job takes a Background job instead (jobs_torture_test
    // priority: 106 of 200 Background jobs ran before the Frame jobs).
    Task* steal(bool& lost) {
        int64_t tp = top.load(std::memory_order_acquire);
        std::atomic_thread_fence(std::memory_order_seq_cst);
        const int64_t b = bottom.load(std::memory_order_acquire);
        if (tp >= b) return nullptr;
        Task* t = items[tp & kRingMask].load(std::memory_order_relaxed);
        if (!top.compare_exchange_strong(tp, tp + 1, std::memory_order_seq_cst, std::memory_order_relaxed)) {
            lost = true;
            return nullptr;
        }
        return t;
    }
};

constexpr uint32_t kInjectStripes = 4;   // injection queues per priority, picked per thread

struct alignas(64) Slot {
    Deque    deques[kPriorities];
    // Counters: written by the owning thread only, read by stats().
    std::atomic<uint64_t> jobsRun{0}, steals{0}, parks{0}, inlineRuns{0}, spinNanos{0}, queued{0};
    uint64_t              lastFrameRun = 0;   // jobsRun at the last frameBegin (main thread only)
    uint32_t rng = 0x9E3779B9u;
};

// ── State ───────────────────────────────────────────────────────────────────
// STOPPED -> init() -> RUNNING -> shutdown() -> STOPPING -> (frees) -> STOPPED.
// Only RUNNING admits a thread that has no slot (below); initialized() is
// RUNNING, so a submission that arrives while the pool is being taken down runs
// on its caller, as it would with no pool.
enum : int { kStopped = 0, kRunning = 1, kStopping = 2 };
std::atomic<int>         g_state{kStopped};
std::atomic<bool>        g_stop{false};
// The thread that called init() (or, before any init, the first to pump the
// main queue). Kept after shutdown: "the main thread" does not stop being one
// when the pool does, and main-thread-only callbacks must still wait for it.
std::atomic<std::thread::id> g_mainThread{};
Slot*                    g_slots = nullptr;        // [0] main, [1..] workers
uint32_t                 g_slotCount = 0;
Ring*                    g_inject = nullptr;       // [kInjectStripes * kPriorities], for threads with no slot
detail::Immortal<std::vector<engine::threads::Thread>> g_threadsStore;
std::vector<engine::threads::Thread>& g_threads = g_threadsStore.v;
// Atomic because a waiter on any thread reads it (helpUntil), and init() can
// set it while a thread with no slot is still waiting from the last pool.
std::atomic<int>         g_spinMicros{kDefaultSpinMicros};

std::atomic<int>         g_sleepers{0};
std::atomic<int>         g_searching{0};           // workers awake with nothing to run
// Two phases of looking for work (workerMain). Measured on an M-series Mac,
// jobs_bench frame.paced, 2026-11-14, against everyone looking for the full
// spinMicros: spin 20-23% of a core -> 8-9% (1.3-1.6 ms -> 0.5 ms a frame),
// pfor.small unchanged (4.4-4.9x), worst paced frame lower in every run. A cap
// with no short phase cut pfor.small to 2.8x; a longer short phase (20, 30 µs)
// or a cap of 3 spent more and gained nothing.
constexpr int            g_maxSearchers = 2;       // how many may keep searching past the short phase
constexpr int            g_shortSpinMicros = 10;   // how long every worker looks first
// frameBegin() sets this: until then (steady_clock nanoseconds) the searcher
// cap does not apply, so workers woken ahead of the frame's first job are still
// looking when it arrives instead of parking again after the short phase.
std::atomic<int64_t>     g_primedUntil{0};
detail::Immortal<std::mutex>              g_sleepMuStore;
detail::Immortal<std::condition_variable> g_sleepCvStore;
std::mutex&              g_sleepMu = g_sleepMuStore.v;
std::condition_variable& g_sleepCv = g_sleepCvStore.v;
std::atomic<uint64_t>    g_wakes{0};
std::atomic<uint64_t>    g_foreignRun{0}, g_foreignSteals{0}, g_foreignInline{0}, g_foreignQueued{0};

// A generation, so a thread that had a slot in an earlier init() does not use
// that slot number against a new pool (init, shutdown, init in one process).
std::atomic<uint32_t>    g_generation{0};
thread_local int         t_slot = -1;
thread_local uint32_t    t_slotGeneration = 0;
// How many jobs this thread is inside, for shutdownAtExit.
thread_local int         t_jobDepth = 0;
struct InJob {
    InJob()  { ++t_jobDepth; }
    ~InJob() { --t_jobDepth; }
};

inline int mySlot() {
    return t_slotGeneration == g_generation.load(std::memory_order_relaxed) ? t_slot : -1;
}

// ADMISSION, for threads with no slot. g_slots, g_inject and g_slotCount are
// freed and rewritten by shutdown() and init(); a pool thread (main or worker)
// can never see that happen, because workers are joined first and only the
// main thread may call shutdown(). A thread the pool did not start can be
// anywhere when it happens: it used to check a plain "initialised" flag, see
// true, and then push into, or read stats from, memory shutdown() had just
// freed (BUG-0204). So it registers first (g_users), then checks the state;
// shutdown() publishes STOPPING, then waits for g_users to reach zero before it
// touches anything. Both sides store, then load, seq_cst: at least one sees the
// other, so either the user sees STOPPING and stays out, or shutdown() sees the
// user and waits. An admission lasts a push or a look at the queues, never a job.
std::atomic<int>         g_users{0};
// Pool jobs this thread (one with no slot) is running: see ForeignJob below.
thread_local int         t_foreignJobs = 0;
struct Admission {
    bool ok = true;
    bool counted = false;
    explicit Admission(int slot) {
        // A pool thread, or a thread inside a pool job shutdown() is waiting
        // for: the pool outlives what either does, so what it submits is
        // queued like a worker's, and drained, even while the pool stops. Run
        // inline instead, a job that queues its successor recursed once per
        // job until the stack ran out (BUG-0225).
        if (slot >= 0 || t_foreignJobs > 0) return;
        g_users.fetch_add(1, std::memory_order_seq_cst);
        if (g_state.load(std::memory_order_seq_cst) == kRunning) { counted = true; return; }
        g_users.fetch_sub(1, std::memory_order_release);
        ok = false;
    }
    void leave() { if (counted) { counted = false; g_users.fetch_sub(1, std::memory_order_release); } }
    ~Admission() { leave(); }
    Admission(const Admission&) = delete;
    Admission& operator=(const Admission&) = delete;
};

// POOL WORK ON A THREAD WITH NO SLOT. An admission ends before the job runs,
// so on its own it let shutdown() return while a foreign thread was still
// running a job it had taken from the queues (BUG-0217), or the ranges of its
// own parallelFor (BUG-0218): code the runtime was about to unload, and
// callbacks queued for the next pool. Counted from inside the admission, so
// shutdown(), which waits for g_users to reach zero first, sees every count
// taken before STOPPING; after it nothing is admitted, so nothing new starts.
// shutdown() waits for zero after its last drain.
std::atomic<int>         g_foreignJobs{0};
struct ForeignJob {
    bool on;
    explicit ForeignJob(bool counted) : on(counted) {
        if (on) { g_foreignJobs.fetch_add(1, std::memory_order_seq_cst); ++t_foreignJobs; }
    }
    ~ForeignJob() { if (on) { --t_foreignJobs; g_foreignJobs.fetch_sub(1, std::memory_order_release); } }
    ForeignJob(const ForeignJob&) = delete;
    ForeignJob& operator=(const ForeignJob&) = delete;
};

// A job threw out of run(). There is nowhere to deliver it (wait() returns
// void, and most handles are discarded), so it is a bug in the job: said by
// name, then the same end an escaping exception would have had. Called from a
// catch block; the same policy with or without a pool (BUG-0210).
[[noreturn]] void terminateJobThrew() { detail::terminateJobThrew("run()"); }

// run() with no pool to queue on: on the caller, now, under the same rules as
// a queued job (a ScratchScope, the throw policy, "inside a job" for
// shutdown()'s check), then the callable is destroyed.
void runCallableInline(void* callable, const detail::CallableOps& ops) {
    InJob in;
    try {
        ScratchScope scratch;
        ops.invoke(callable);
    } catch (...) {
        terminateJobThrew();
    }
    ops.destroy(callable);
}

// n new jobs were queued: wake sleepers for the ones no searcher will take.
void wake(int n) {
    // The job is in its queue; this fence orders that before the reads below
    // (see NO LOST WAKE-UP). It used to come free with g_pending's seq_cst add.
    std::atomic_thread_fence(std::memory_order_seq_cst);
    const int need = n - g_searching.load(std::memory_order_seq_cst);
    if (need > 0) {
        const int asleep = g_sleepers.load(std::memory_order_seq_cst);
        if (asleep > 0) {
            { std::lock_guard<std::mutex> lk(g_sleepMu); }   // see NO LOST WAKE-UP
            if (need >= asleep) g_sleepCv.notify_all();
            else for (int i = 0; i < need; ++i) g_sleepCv.notify_one();
            g_wakes.fetch_add(1, std::memory_order_relaxed);
        }
    }
    detail::notifyWaiters();   // a thread parked in wait() can run this too
}

// Queue t. False if the queue was full: the caller runs it itself.
std::atomic<uint32_t> g_stripeCounter{0};
inline uint32_t myStripe() {
    static thread_local uint32_t s = g_stripeCounter.fetch_add(1, std::memory_order_relaxed) % kInjectStripes;
    return s;
}

bool push(Task* t, Priority pr, int slot) {
    const bool ok = slot >= 0 ? g_slots[slot].deques[(int)pr].push(t)
                              : g_inject[myStripe() * kPriorities + (int)pr].push(t);
    return ok;
}

// Whether any queue holds a job. Loads only. A queue mid-pop by its owner can
// read as empty for a moment, which is harmless: that owner is awake and will
// run the job or put it back and see it. Callers that need the no-lost-wake-up
// guarantee fence (seq_cst) before calling.
bool anyQueued() {
    for (uint32_t i = 0; i < g_slotCount; ++i)
        for (int p = 0; p < kPriorities; ++p) {
            const Deque& d = g_slots[i].deques[p];
            if (d.bottom.load(std::memory_order_relaxed) > d.top.load(std::memory_order_relaxed)) return true;
        }
    for (uint32_t r = 0; r < kInjectStripes * kPriorities; ++r)
        if (g_inject[r].size.load(std::memory_order_relaxed) > 0) return true;
    return false;
}

Task* findTask(int slot) {
    // Loads only, so a spinning worker's empty round costs no fences (a steal
    // attempt has one, and there is one per deque).
    if (!anyQueued()) return nullptr;
    uint32_t seed;
    if (slot >= 0) { uint32_t& s = g_slots[slot].rng; s ^= s << 13; s ^= s >> 17; s ^= s << 5; seed = s; }
    else {
        static thread_local uint32_t s = 0x85EBCA6Bu;
        s ^= s << 13; s ^= s >> 17; s ^= s << 5; seed = s;
    }
    for (int p = 0; p < kPriorities; ++p) {
        Task* t = nullptr;
        if (slot >= 0) t = g_slots[slot].deques[p].pop();
        for (uint32_t i = 0; i < kInjectStripes && !t; ++i)
            t = g_inject[((seed + i) % kInjectStripes) * kPriorities + p].popTop();
        // Victims at this priority, one pass. A lost race means this priority
        // still has work, so the thread must not fall through to a lower one:
        // it gives up this pass instead and comes back after its usual pause.
        // (Falling through, eleven thieves on one queue ran 2 410 Background
        // jobs ahead of queued Frame jobs in 30 rounds of jobs_torture_test
        // priority. Retrying on the spot fixed that but made single-producer
        // submission 19% slower: the losers hammered the cache line the
        // producer reads on every push.)
        bool lost = false;
        for (uint32_t i = 0; i < g_slotCount && !t; ++i) {
            const uint32_t v = (seed + i) % g_slotCount;
            if ((int)v == slot) continue;
            t = g_slots[v].deques[p].steal(lost);
        }
        if (!t && lost) return nullptr;
        if (t) {
            if (slot >= 0) g_slots[slot].steals.fetch_add(1, std::memory_order_relaxed);
            else           g_foreignSteals.fetch_add(1, std::memory_order_relaxed);
        }
        if (t) return t;
    }
    return nullptr;
}

inline void runTask(Task* t, int slot) {
    if (slot >= 0) g_slots[slot].jobsRun.fetch_add(1, std::memory_order_relaxed);
    else           g_foreignRun.fetch_add(1, std::memory_order_relaxed);
    InJob in;
    t->exec(t);
}

void workerMain(uint32_t slot, uint32_t generation) {
    t_slot = (int)slot;
    t_slotGeneration = generation;
    using clock = std::chrono::steady_clock;
    bool searching = false, longPhase = false;
    const int spinMicros = g_spinMicros.load(std::memory_order_relaxed);   // fixed for this pool
    clock::time_point searchStart;
    int rounds = 0;
    for (;;) {
        if (Task* t = findTask((int)slot)) {
            if (searching) {
                searching = false;
                g_slots[slot].spinNanos.fetch_add(
                    (uint64_t)std::chrono::duration_cast<std::chrono::nanoseconds>(clock::now() - searchStart).count(),
                    std::memory_order_relaxed);
                // The last searcher is about to be busy: if more is queued,
                // someone has to keep looking.
                // A pusher that saw this searcher skipped its wake; the fence
                // makes this look at the queues see that pusher's job.
                const bool last = g_searching.fetch_sub(1, std::memory_order_seq_cst) == 1;
                std::atomic_thread_fence(std::memory_order_seq_cst);
                if (last && anyQueued()) wake(1);
            }
            runTask(t, (int)slot);
            continue;
        }
        if (g_stop.load(std::memory_order_acquire) && !anyQueued()) break;

        // Look for a while before sleeping. The clock is read every 32 rounds,
        // not every round: reading it is the expensive part of an empty loop.
        // ONLY A FEW SEARCH AT ONCE. When a parallelFor ends, every worker runs
        // dry together; if all of them searched for the full spinMicros, a
        // frame of six parallelFors on eleven workers would burn 6.6 ms of CPU
        // per frame doing nothing (measured: 207% of a core on a Ryzen for a
        // 0.76 ms frame every 4 ms). The rest park at once; a push wakes them
        // when the searchers cannot keep up (wake() counts searchers).
        //
        // TWO PHASES. Everyone looks for a short while (g_shortSpinMicros), which
        // catches work that arrives back to back (a frame's parallelFors, tens
        // of µs apart) without a wake-up. After that only g_maxSearchers keep
        // looking for the full spinMicros; the rest park. A cap alone, without
        // the short phase, cost back-to-back small parallelFors 4.5x -> 2.8x.
        if (spinMicros > 0) {
            if (!searching) {
                searching = true;
                g_searching.fetch_add(1, std::memory_order_seq_cst);
                searchStart = clock::now();
                rounds = 0;
                longPhase = false;
            }
            ++rounds;
            if ((rounds & 31) != 0) { cpuRelax(); continue; }
            const auto elapsed = clock::now() - searchStart;
            if (!longPhase && elapsed >= std::chrono::microseconds(g_shortSpinMicros)) {
                // Too many still looking: this one stops, unless leaving would
                // take the count to or below the cap.
                int n = g_searching.load(std::memory_order_relaxed);
                bool leave = false;
                const bool primed = clock::now().time_since_epoch().count() < g_primedUntil.load(std::memory_order_relaxed);
                while (!primed && n > g_maxSearchers) {
                    if (g_searching.compare_exchange_weak(n, n - 1, std::memory_order_seq_cst)) { leave = true; break; }
                }
                if (leave) {
                    searching = false;
                    g_slots[slot].spinNanos.fetch_add(
                        (uint64_t)std::chrono::duration_cast<std::chrono::nanoseconds>(elapsed).count(),
                        std::memory_order_relaxed);
                } else {
                    longPhase = true;
                }
            }
            if (searching && elapsed < std::chrono::microseconds(spinMicros)) { cpuRelax(); continue; }
        }
        if (searching) {
            searching = false;
            g_slots[slot].spinNanos.fetch_add(
                (uint64_t)std::chrono::duration_cast<std::chrono::nanoseconds>(clock::now() - searchStart).count(),
                std::memory_order_relaxed);
            g_searching.fetch_sub(1, std::memory_order_seq_cst);
        }

        std::unique_lock<std::mutex> lk(g_sleepMu);
        g_sleepers.fetch_add(1, std::memory_order_seq_cst);
        std::atomic_thread_fence(std::memory_order_seq_cst);   // see NO LOST WAKE-UP
        if (!anyQueued() && !g_stop.load(std::memory_order_acquire)) {
            g_slots[slot].parks.fetch_add(1, std::memory_order_relaxed);
            g_sleepCv.wait(lk);
        }
        g_sleepers.fetch_sub(1, std::memory_order_seq_cst);
    }
    if (searching) g_searching.fetch_sub(1, std::memory_order_seq_cst);
}

// ── run() ───────────────────────────────────────────────────────────────────
// One block per job, from a per-thread free list (the engine heap, Tag::Jobs,
// only when the list is empty), holding the reference count and the callable
// together. In steady state run() does not reach the allocator.
struct BlockCache {
    static constexpr int kMax = 256;
    void*  head = nullptr;
    int    count = 0;
    size_t blockSize = 0;
    ~BlockCache() { while (head) { void* n = *(void**)head; mem::free(head); head = n; } }
};
thread_local BlockCache t_blocks;

// The second level. A producer allocates and a worker frees, so one-level
// per-thread lists drain on one side and overflow on the other. A full local
// list hands half of itself here, and an empty one takes a batch back.
struct BlockDepot {
    SpinLock         lock;
    void*            head = nullptr;      // under lock
    std::atomic<int> count{0};            // read without it, to skip an empty depot
    size_t           blockSize = 0;       // under lock
};
BlockDepot g_depot;
constexpr int kDepotMax = 4096;

template <class T>
struct BlockAlloc {
    using value_type = T;
    BlockAlloc() = default;
    template <class U> BlockAlloc(const BlockAlloc<U>&) {}
    T* allocate(size_t n) {
        const size_t bytes = n * sizeof(T);
        BlockCache& c = t_blocks;
        if (n == 1) {
            if (!c.head && g_depot.count.load(std::memory_order_relaxed) > 0) {   // refill a batch
                g_depot.lock.lock();
                if (g_depot.blockSize == bytes)
                    for (int i = 0; i < 64 && g_depot.head; ++i) {
                        void* p = g_depot.head; g_depot.head = *(void**)p;
                        g_depot.count.fetch_sub(1, std::memory_order_relaxed);
                        *(void**)p = c.head; c.head = p; ++c.count;
                    }
                g_depot.lock.unlock();
                c.blockSize = bytes;
            }
            if (c.head && c.blockSize == bytes) {
                void* p = c.head; c.head = *(void**)p; --c.count;
                return (T*)p;
            }
        }
        if (detail::allocFailureInjected(detail::AllocSite::Block)) return nullptr;
        return (T*)mem::alloc(bytes < sizeof(void*) ? sizeof(void*) : bytes, alignof(T) < 16 ? 16 : alignof(T), mem::Tag::Jobs);
    }
    void deallocate(T* p, size_t n) {
        const size_t bytes = n * sizeof(T);
        BlockCache& c = t_blocks;
        if (n == 1 && (c.blockSize == 0 || c.blockSize == bytes)) {
            c.blockSize = bytes;
            *(void**)p = c.head; c.head = p; ++c.count;
            if (c.count >= BlockCache::kMax) {   // hand half to the depot
                g_depot.lock.lock();
                if (g_depot.blockSize == 0) g_depot.blockSize = bytes;
                while (c.count > BlockCache::kMax / 2) {
                    void* q = c.head; c.head = *(void**)q; --c.count;
                    if (g_depot.blockSize == bytes && g_depot.count.load(std::memory_order_relaxed) < kDepotMax) {
                        *(void**)q = g_depot.head; g_depot.head = q;
                        g_depot.count.fetch_add(1, std::memory_order_relaxed);
                    } else {
                        g_depot.lock.unlock(); mem::free(q); g_depot.lock.lock();
                    }
                }
                g_depot.lock.unlock();
            }
            return;
        }
        mem::free(p);
    }
    template <class U> bool operator==(const BlockAlloc<U>&) const { return true; }
    template <class U> bool operator!=(const BlockAlloc<U>&) const { return false; }
};

// One block per run() job: the queue entry, the handle's target and the
// callable, together. Fixed size, so the per-thread block cache recycles it and
// steady-state run() reaches no allocator (a callable over 64 bytes is the one
// exception: InlineCallable puts it on the engine heap).
struct RunJob final : Task, detail::JobRef {
    detail::InlineCallable fn;

    static void execute(Task* t) {
        RunJob* j = static_cast<RunJob*>(t);
        try {
            ScratchScope scratch;
            j->fn.invoke();
        } catch (...) {
            terminateJobThrew();
        }
        j->fn.reset();                                  // captures die on the thread that ran them
        j->done.store(true, std::memory_order_release);
        detail::notifyWaiters();
        j->release();   // the queue's reference: the block goes here unless a handle holds it
    }
    static void free(detail::JobRef* r) {
        RunJob* j = static_cast<RunJob*>(r);
        j->~RunJob();
        BlockAlloc<RunJob>().deallocate(j, 1);
    }
};

// ── parallelFor ─────────────────────────────────────────────────────────────
struct ForJob final : Task {
    const std::function<void(uint32_t, uint32_t)>* fn = nullptr;
    const char*           name = nullptr;
    uint32_t              count = 0, chunk = 1;
    // 64-bit on purpose. Every thread adds one chunk past the end before it
    // sees the end, so a 32-bit counter over a count near 2^32 wrapped back to
    // small values and ranges ran again, forever (jobs_torture_test huge).
    std::atomic<uint64_t> next{0};
    std::atomic<int>      tickets{0};    // queued or running, not counting the caller
    // The first exception a range threw, on any thread. The rest of the ranges
    // are abandoned, the caller waits for every ticket (they point at its stack
    // frame), then rethrows it. Thrown on a worker it used to end the process;
    // thrown on the caller, it unwound past tickets still queued.
    std::atomic<bool>     failed{false};
    std::exception_ptr    error;          // written once, by whoever set `failed`

    void claim() {
        ENGINE_PROFILE_SCOPE(name);
        for (;;) {
            const uint64_t b = next.fetch_add(chunk, std::memory_order_relaxed);
            if (b >= count) return;
            const uint64_t e = b + chunk < count ? b + chunk : count;
            try {
                ScratchScope scratch;
                (*fn)((uint32_t)b, (uint32_t)e);
            } catch (...) {
                if (!failed.exchange(true, std::memory_order_acq_rel)) error = std::current_exception();
                next.store(count, std::memory_order_relaxed);   // nobody starts another range
                return;
            }
        }
    }
    static void execute(Task* t) {
        ForJob* j = static_cast<ForJob*>(t);
        j->claim();
        // After this decrement the caller may return and the job (on its stack)
        // is gone: nothing below may touch `j`.
        if (j->tickets.fetch_sub(1, std::memory_order_acq_rel) == 1) detail::notifyWaiters();
    }
};

} // namespace

// ── What jobs_shared.cpp needs from a backend ───────────────────────────────
namespace detail {
bool tryRunOne() {
    const int slot = mySlot();
    Admission adm(slot);
    if (!adm.ok) return false;
    Task* t = findTask(slot);
    if (!t) return false;
    ForeignJob running(slot < 0);   // taken while admitted: shutdown() waits for it
    adm.leave();                    // the job is this thread's now; running it touches no queue
    runTask(t, slot);
    return true;
}
bool hasPending() {   // parkWaiter fences before it asks
    Admission adm(mySlot());
    return adm.ok && anyQueued();
}
int  spinMicros() { return g_spinMicros.load(std::memory_order_relaxed); }
bool insideJob() { return t_jobDepth > 0; }
} // namespace detail

const char* backendName() { return "native"; }

void shutdown();

namespace {
// exit() with the pool up (a program that never shut the engine down). On the
// main thread, outside any job, the queue is drained and the workers joined.
// Anywhere else a join could wait for the very job that called exit(), so the
// threads are left as they are: the process is ending, and the pool's globals
// are never destroyed (Immortal), so nothing aborts or blocks on them.
// BUG-0117, BUG-0119.
void shutdownAtExit() {
    if (g_state.load() != kRunning) return;
    if (std::this_thread::get_id() == g_mainThread.load() && t_jobDepth == 0) shutdown();
}

// Frees the slots and injection queues. Nothing may be queued and no thread
// may be using them (shutdown() and a failed init() make sure of both).
void freeQueues() {
    if (g_slots) {
        for (uint32_t i = 0; i < g_slotCount; ++i) g_slots[i].~Slot();
        mem::free(g_slots);
    }
    if (g_inject) {
        for (uint32_t p = 0; p < kInjectStripes * kPriorities; ++p) g_inject[p].~Ring();
        mem::free(g_inject);
    }
    g_slots = nullptr;
    g_inject = nullptr;
    g_slotCount = 0;
}

// Tells the workers to leave once nothing is queued, and waits for them.
void stopWorkers() {
    g_stop.store(true, std::memory_order_release);
    { std::lock_guard<std::mutex> lk(g_sleepMu); }
    g_sleepCv.notify_all();
    for (engine::threads::Thread& t : g_threads) t.join();
    g_threads.clear();
}
} // namespace

void init(uint32_t numWorkers, int spinMicros) {
    if (g_state.load() != kStopped) return;
    static const bool atExitRegistered = (std::atexit(shutdownAtExit), true);
    (void)atExitRegistered;
    g_mainThread.store(std::this_thread::get_id());
    g_spinMicros.store(spinMicros < 0 ? kDefaultSpinMicros : spinMicros, std::memory_order_relaxed);
    g_stop.store(false);
    g_searching.store(0);
    g_sleepers.store(0);
    // Stats count from this init (BUG-0215); the slot counters are new below.
    g_wakes.store(0);
    g_foreignRun.store(0); g_foreignSteals.store(0); g_foreignInline.store(0); g_foreignQueued.store(0);

    uint32_t hw = std::thread::hardware_concurrency();
    if (hw == 0) hw = 2;
    const uint32_t workers = numWorkers > 0 ? numWorkers : (hw > 1 ? hw - 1 : 1);

    // TRANSACTIONAL: either the whole pool is up, or nothing is left behind and
    // the error reaches the caller. A thread that could not be created used to
    // leave the ones before it running forever, spinning and parking on queues
    // nobody would free or fill (BUG-0214).
    g_slots  = static_cast<Slot*>(mem::alloc(sizeof(Slot) * (workers + 1), alignof(Slot), mem::Tag::Jobs));
    g_inject = static_cast<Ring*>(mem::alloc(sizeof(Ring) * kInjectStripes * kPriorities, alignof(Ring), mem::Tag::Jobs));
    if (!g_slots || !g_inject) {
        mem::free(g_slots);  g_slots = nullptr;
        mem::free(g_inject); g_inject = nullptr;
        LOG_ERROR("Jobs", "init(): no memory for %u worker queues; the pool stays down", workers + 1);
        throw std::bad_alloc();
    }
    g_slotCount = workers + 1;
    for (uint32_t i = 0; i < g_slotCount; ++i) { new (&g_slots[i]) Slot(); g_slots[i].rng = 0x9E3779B9u * (i + 1); }
    for (uint32_t p = 0; p < kInjectStripes * kPriorities; ++p) new (&g_inject[p]) Ring();

    const uint32_t generation = g_generation.fetch_add(1) + 1;
    try {
        g_threads.reserve(workers);   // so push_back below cannot throw with a live thread in hand
        for (uint32_t i = 1; i <= workers; ++i)
            g_threads.push_back(engine::threads::start(engine::qos::Class::Initiated,
                                                       [i, generation] { workerMain(i, generation); }));
    } catch (const std::exception& e) {
        const size_t started = g_threads.size();
        stopWorkers();               // nothing is queued, so each leaves at once
        freeQueues();
        g_generation.fetch_add(1);   // no thread keeps a slot of this pool
        LOG_ERROR("Jobs", "init(): could not start worker %zu of %u (%s); the %zu started were "
                  "stopped and the pool stays down", started + 1, workers, e.what(), started);
        throw;
    }
    t_slot = 0;
    t_slotGeneration = generation;
    detail::startShared();
    g_state.store(kRunning, std::memory_order_seq_cst);
    LOG_INFO("Jobs", "worker pool up: %u task threads (workers + main), spawned once", g_slotCount);
}

void shutdown() {
    if (g_state.load() != kRunning) return;
    // ONLY THE THREAD THAT CALLED init(), AND NOT FROM INSIDE A JOB. From a
    // worker, or from a job the main thread was running while it waited, the
    // join below would wait for the calling thread itself: std::thread::join
    // threw "Resource deadlock avoided" and the process terminated. From any
    // other thread it raced the main thread's own use of the pool (BUG-0205).
    if (std::this_thread::get_id() != g_mainThread.load() || t_jobDepth > 0) {
        LOG_ERROR("Jobs", "shutdown() %s: refused, the pool stays up. Shut the pool down from the "
                  "thread that called init(), outside any job.",
                  t_jobDepth > 0 ? "from inside a job" : "from a thread that did not call init()");
        return;
    }
    // The I/O lane first, while the pool can still take what its jobs submit.
    detail::shutdownShared();
    // No thread without a slot gets in from here on (it runs its work itself),
    // and the ones already in finish what they started: a push or a look.
    g_state.store(kStopping, std::memory_order_seq_cst);
    while (g_users.load(std::memory_order_seq_cst) != 0) std::this_thread::yield();
    // Everything queued still runs: workers leave only once nothing is pending,
    // and this thread helps them get there.
    while (detail::tryRunOne()) {}
    stopWorkers();
    // A job that was running when the workers looked may have queued one more
    // after they left: it runs here, so no job is ever dropped.
    while (detail::tryRunOne()) {}
    // Threads with no slot finish the pool jobs they took (BUG-0217, BUG-0218),
    // and what those jobs queue meanwhile runs here (BUG-0225). Nobody else
    // can queue now, so once none is running and nothing is queued, nothing
    // ever will be. A job that waits for the main thread never ends: said
    // once, by count, after a second.
    {
        const auto since = std::chrono::steady_clock::now();
        bool said = false;
        for (;;) {
            while (detail::tryRunOne()) {}
            const int n = g_foreignJobs.load(std::memory_order_seq_cst);
            if (n == 0) {
                std::atomic_thread_fence(std::memory_order_seq_cst);
                if (!anyQueued()) break;
                continue;
            }
            if (!said && std::chrono::steady_clock::now() - since > std::chrono::seconds(1)) {
                LOG_WARN("Jobs", "shutdown() is waiting for %d pool job(s) running on threads the pool did "
                         "not start; a job that waits for the main thread will never finish", n);
                said = true;
            }
            std::this_thread::yield();
        }
    }
    {   // the block depot goes back to the heap
        g_depot.lock.lock();
        while (g_depot.head) { void* n = *(void**)g_depot.head; mem::free(g_depot.head); g_depot.head = n; }
        g_depot.count.store(0); g_depot.blockSize = 0;
        g_depot.lock.unlock();
    }
    freeQueues();
    g_generation.fetch_add(1);   // this thread's slot 0 is no longer a slot
    // Last, once no job is left to queue one: main-thread callbacks are dropped
    // (the runtime drains them before it unloads anything, and runs none after).
    // A job still running when shutdown() used to clear them could queue one
    // after the clear, left for whatever pumped next (BUG-0207).
    detail::dropMainQueue();
    g_state.store(kStopped, std::memory_order_seq_cst);
    LOG_INFO("Jobs", "worker pool down");
}

bool initialized() { return g_state.load() == kRunning; }

uint32_t workerCount() {
    Admission adm(mySlot());
    return adm.ok && g_state.load(std::memory_order_relaxed) != kStopped ? g_slotCount : 1u;
}

bool isMainThread() {
    const std::thread::id m = g_mainThread.load(std::memory_order_acquire);
    return m == std::thread::id() || m == std::this_thread::get_id();
}

JobHandle detail::runErased(const char* /*name*/, void* callable, size_t size, size_t align,
                            const CallableOps& ops, Priority priority) {
    const int slot = mySlot();
    Admission adm(slot);
    // No pool (headless tools, early boot, shutting down): run inline. A
    // default handle is "already complete", so callers' wait() is still correct.
    if (!adm.ok) {
        runCallableInline(callable, ops);
        return {};
    }

    // NO MEMORY: the heap could not grow (mem::alloc returns null). The work
    // still runs, on its caller, as with a full queue; the callable is intact
    // until take() succeeds. It used to be constructed at address zero (BUG-0220).
    void* block = BlockAlloc<RunJob>().allocate(1);
    RunJob* job = block ? new (block) RunJob() : nullptr;
    if (job && !job->fn.take(callable, size, align, ops)) {
        job->~RunJob();
        BlockAlloc<RunJob>().deallocate(job, 1);
        job = nullptr;
    }
    if (!job) {
        if (slot >= 0) g_slots[slot].inlineRuns.fetch_add(1, std::memory_order_relaxed);
        else           g_foreignInline.fetch_add(1, std::memory_order_relaxed);
        // Admitted, so pool work like a queued job: shutdown() waits for it
        // (BUG-0268). Counted before the admission ends, or shutdown() could
        // look between the two and see neither.
        ForeignJob running(adm.counted);
        adm.leave();
        runCallableInline(callable, ops);
        return {};
    }
    job->exec    = &RunJob::execute;
    job->destroy = &RunJob::free;
    job->retain();              // the handle's; the queue holds the first
    JobHandle h(job, 0);

    if (push(job, priority, slot)) {
        if (slot >= 0) g_slots[slot].queued.fetch_add(1, std::memory_order_relaxed);
        else           g_foreignQueued.fetch_add(1, std::memory_order_relaxed);
        wake(1);
    } else {
        // The queue is full: the submitter runs it. The work still happens, and
        // a producer that outruns the pool is slowed down, which is the point.
        if (slot >= 0) g_slots[slot].inlineRuns.fetch_add(1, std::memory_order_relaxed);
        else           g_foreignInline.fetch_add(1, std::memory_order_relaxed);
        ForeignJob running(adm.counted);
        adm.leave();
        InJob in;
        RunJob::execute(job);
    }
    return h;
}

void parallelFor(const char* name, uint32_t count, uint32_t grain,
                 const std::function<void(uint32_t, uint32_t)>& fn, Priority priority) {
    if (count == 0) return;
    const uint32_t g = grain > 0 ? grain : 1;
    // Not worth a dispatch (or no pool): run the whole range inline, in a
    // scratch scope like any range (BUG-0209).
    const int slot = mySlot();
    Admission adm(slot);
    if (!adm.ok || count <= g) {
        // Admitted, the ranges are pool work even run here: shutdown() waits
        // for them (BUG-0268). Not admitted (no pool, or one stopping), they
        // are the caller's own call, as with no job system at all.
        ForeignJob running(adm.counted);
        adm.leave();
        InJob in;
        ScratchScope scratch;
        fn(0, count);
        return;
    }

    ForJob job;
    job.exec  = &ForJob::execute;
    job.fn    = &fn;
    job.name  = name;
    job.count = count;
    // Ranges of at least `grain`, and about 8 per thread when the work is big,
    // so threads that finish early have something left to take.
    const uint32_t even = count / (g_slotCount * 8u);
    job.chunk = even > g ? even : g;
    // Not (count + chunk - 1) / chunk: near 2^32 the sum wrapped, chunks came
    // out 0, and every thread got a ticket for ranges that did not exist (BUG-0222).
    const uint32_t chunks = 1u + (count - 1u) / job.chunk;

    // One ticket per other thread that could usefully join, never more than
    // there are ranges beyond the caller's own.
    uint32_t want = chunks - 1;
    if (want > g_slotCount - 1) want = g_slotCount - 1;
    int pushed = 0;
    job.tickets.store((int)want, std::memory_order_relaxed);
    if (slot >= 0) {
        // Counted once for all of them: every shared counter a ticket touches
        // is a cache line eleven other cores are reading.
        Deque& d = g_slots[slot].deques[(int)priority];
        for (uint32_t i = 0; i < want; ++i) {
            if (!d.push(&job)) break;
            ++pushed;
        }
    } else {
        for (uint32_t i = 0; i < want; ++i) {
            if (!push(&job, priority, slot)) break;
            ++pushed;
        }
    }
    if (pushed < (int)want) job.tickets.fetch_sub((int)want - pushed, std::memory_order_relaxed);
    if (pushed > 0) {
        if (slot >= 0) g_slots[slot].queued.fetch_add((uint64_t)pushed, std::memory_order_relaxed);
        else           g_foreignQueued.fetch_add((uint64_t)pushed, std::memory_order_relaxed);
        wake(pushed);
    }
    // A thread with no slot is done with the queues: its tickets are in them,
    // and shutdown() runs everything queued before it frees anything. Its own
    // ranges are pool work too, so shutdown() waits for them (BUG-0218), all
    // of them when no ticket could be queued (BUG-0268).
    ForeignJob running(adm.counted);
    adm.leave();

    { InJob in; job.claim(); }

    // Take back the tickets nobody started: they are the newest entries in this
    // thread's own queue. Anything else found there on the way is a job like any
    // other, and is run. Then help until the tickets that were taken finish.
    if (slot >= 0) {
        Deque& d = g_slots[slot].deques[(int)priority];
        while (job.tickets.load(std::memory_order_acquire) > 0) {
            Task* t = d.pop();
            if (!t) break;
            if (t == &job) job.tickets.fetch_sub(1, std::memory_order_acq_rel);
            else           runTask(t, slot);
        }
    }
    detail::helpUntil([&job] { return job.tickets.load(std::memory_order_acquire) <= 0; });
    // Every ticket has finished, so nothing points at `job` any more.
    if (job.failed.load(std::memory_order_acquire)) std::rethrow_exception(job.error);
}

// ── frameBegin ──────────────────────────────────────────────────────────────
// Wake, ahead of the frame's first job, as many workers as did work in the
// previous frame. A paced game idles between frames long enough for the whole
// pool to park, so its first parallelFor otherwise pays a wake-up (tens of µs)
// on its critical path; called at the top of the frame, that wake-up overlaps
// the main thread's own work (input, scripts) instead.
//
// Sized by last frame, so the cost follows the content: a frame that ran no
// jobs wakes nobody, and an empty game pays one pass over the slot counters.
// A woken worker that finds nothing spins out spinMicros and parks again;
// that spin is counted in Stats::spinNanos like any other.
void frameBegin() {
    // The main thread's, like pumpMain: it writes each slot's lastFrameRun
    // unguarded, and from two threads at once that was a data race (BUG-0230).
    if (std::this_thread::get_id() != g_mainThread.load(std::memory_order_acquire)) return;
    const int self = mySlot();
    Admission adm(self);
    const int spinMicros = g_spinMicros.load(std::memory_order_relaxed);
    if (!adm.ok || spinMicros <= 0) return;
    int busy = 0;
    for (uint32_t i = 0; i < g_slotCount; ++i) {
        const uint64_t r = g_slots[i].jobsRun.load(std::memory_order_relaxed);
        if ((int)i != self && r != g_slots[i].lastFrameRun) ++busy;
        g_slots[i].lastFrameRun = r;
    }
    if (busy == 0) return;
    using clock = std::chrono::steady_clock;
    g_primedUntil.store((clock::now() + std::chrono::microseconds(spinMicros)).time_since_epoch().count(),
                        std::memory_order_relaxed);
    const int asleep = g_sleepers.load(std::memory_order_seq_cst);
    const int need = busy - g_searching.load(std::memory_order_seq_cst);
    if (asleep <= 0 || need <= 0) return;
    { std::lock_guard<std::mutex> lk(g_sleepMu); }
    if (need >= asleep) g_sleepCv.notify_all();
    else for (int i = 0; i < need; ++i) g_sleepCv.notify_one();
    g_wakes.fetch_add(1, std::memory_order_relaxed);
}

void wait(JobHandle h) {
    if (!h.valid()) return;
    detail::JobRef* r = h.ref;
    detail::helpUntil([r] { return r->done.load(std::memory_order_acquire); });
}

// pumpMain's check. Before any init() the first thread to pump becomes the main
// thread. It used to be "any thread, while the pool is down": a foreign thread
// pumping then ran main-thread-only callbacks on itself (BUG-0206).
bool detail::onMainThread() {
    std::thread::id none;
    if (g_mainThread.load(std::memory_order_acquire) == none)
        g_mainThread.compare_exchange_strong(none, std::this_thread::get_id());
    return g_mainThread.load(std::memory_order_acquire) == std::this_thread::get_id();
}

Stats stats() {
    Stats s{};
    Admission adm(mySlot());
    const uint32_t slots = adm.ok && g_state.load(std::memory_order_relaxed) != kStopped ? g_slotCount : 0;
    for (uint32_t i = 0; i < slots; ++i) {
        s.jobsRun    += g_slots[i].jobsRun.load(std::memory_order_relaxed);
        s.steals     += g_slots[i].steals.load(std::memory_order_relaxed);
        s.parks      += g_slots[i].parks.load(std::memory_order_relaxed);
        s.inlineRuns += g_slots[i].inlineRuns.load(std::memory_order_relaxed);
        s.spinNanos  += g_slots[i].spinNanos.load(std::memory_order_relaxed);
        s.queued     += g_slots[i].queued.load(std::memory_order_relaxed);
    }
    s.queued     += g_foreignQueued.load(std::memory_order_relaxed);
    s.jobsRun    += g_foreignRun.load(std::memory_order_relaxed);
    s.steals     += g_foreignSteals.load(std::memory_order_relaxed);
    s.inlineRuns += g_foreignInline.load(std::memory_order_relaxed);
    s.wakes       = g_wakes.load(std::memory_order_relaxed);
    s.ioJobs      = detail::ioJobsRun();
    return s;
}

} // namespace jobs
