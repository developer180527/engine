// ── jobs_shared — the parts of engine::jobs no backend owns ─────────────────
// The main-thread queue, the I/O lane, per-thread scratch memory and waiter
// parking. Standard C++ only, like the native backend.
#include "core/jobs/jobs_shared.h"

#include <chrono>
#include <condition_variable>
#include <deque>
#include <iterator>
#include <memory>
#include <mutex>
#include <vector>

#include "core/frame_arena.h"
#include "core/logger.h"
#include "core/memory/mem.h"
#include "core/thread_qos.h"
#include "core/thread_start.h"

namespace jobs {

// ── Waiters ─────────────────────────────────────────────────────────────────
// A thread in wait() helps first and parks last, with no timeout. The
// handshake is the same store-then-load on both sides as the workers' park
// (enkiTS, the backend before, lost a wake-up on ARM without them): the waiter
// increments g_waiters then reads its condition; a completer stores its result
// then reads g_waiters. A seq_cst fence on each side guarantees one of them
// sees the other, and the mutex makes the notify land after the waiter is in
// wait(). When nobody is parked, notify costs a fence and one load.
namespace {
std::atomic<int>        g_waiters{0};
detail::Immortal<std::mutex>              g_waitMuStore;
detail::Immortal<std::condition_variable> g_waitCvStore;
std::mutex&              g_waitMu = g_waitMuStore.v;
std::condition_variable& g_waitCv = g_waitCvStore.v;
}

void detail::notifyWaiters() {
    std::atomic_thread_fence(std::memory_order_seq_cst);   // the completer's half
    if (g_waiters.load(std::memory_order_relaxed) <= 0) return;
    { std::lock_guard<std::mutex> lk(g_waitMu); }
    g_waitCv.notify_all();
}

void detail::parkWaiter(bool (*done)(void*), void* ctx) {
    std::unique_lock<std::mutex> lk(g_waitMu);
    g_waiters.fetch_add(1, std::memory_order_seq_cst);
    std::atomic_thread_fence(std::memory_order_seq_cst);   // the waiter's half
    // One wait, then back to helpUntil, which re-checks and helps: a spurious
    // wake-up costs a loop, never a missed completion.
    if (!done(ctx) && !hasPending()) g_waitCv.wait(lk);
    g_waiters.fetch_sub(1, std::memory_order_seq_cst);
}

// ── Main-thread channel ─────────────────────────────────────────────────────
namespace {
using MainBatch = std::vector<std::function<void()>>;
std::mutex g_mainMu;
MainBatch  g_mainQueue;
// An empty vector whose capacity the outermost pumpMain() reuses, so a
// steady-state pump allocates nothing. Never holds a batch while it runs.
MainBatch  g_mainSpare;
thread_local int t_pumpDepth = 0;   // pumpMain() calls this thread is inside
}

void onMain(std::function<void()> fn) {
    std::lock_guard<std::mutex> lk(g_mainMu);
    g_mainQueue.push_back(std::move(fn));
}

bool mainPending() {
    std::lock_guard<std::mutex> lk(g_mainMu);
    return !g_mainQueue.empty();
}

size_t pumpMain() {
    // Frame-loop only, main thread only.
    if (!detail::onMainThread()) {
        LOG_ERROR("Jobs", "pumpMain() off the main thread — ignoring");
        return 0;
    }
    // EACH CALL OWNS ITS BATCH. There was one shared batch: a callback that
    // pumped swapped it out from under the loop still walking it, and the outer
    // loop then re-ran what the inner one had queued (BUG-0212).
    MainBatch batch;
    if (t_pumpDepth == 0) batch.swap(g_mainSpare);   // capacity only; it is empty
    {
        std::lock_guard<std::mutex> lk(g_mainMu);
        batch.swap(g_mainQueue);
    }
    ++t_pumpDepth;
    size_t i = 0;
    try {
        for (; i < batch.size(); ++i) batch[i]();
    } catch (...) {
        // batch[i] threw: [0, i] ran, the rest did not. Those go back to the
        // FRONT of the queue, ahead of anything the batch queued, and the
        // exception goes to the caller. A throw used to leave the whole batch
        // in place, to be run again by the next pump (BUG-0213).
        MainBatch rest(std::make_move_iterator(batch.begin() + (std::ptrdiff_t)i + 1),
                       std::make_move_iterator(batch.end()));
        if (!rest.empty()) {
            std::lock_guard<std::mutex> lk(g_mainMu);
            g_mainQueue.insert(g_mainQueue.begin(), std::make_move_iterator(rest.begin()),
                               std::make_move_iterator(rest.end()));
        }
        batch.clear();   // what ran (and the moved-from rest) dies outside the lock
        --t_pumpDepth;
        throw;
    }
    const size_t ran = batch.size();
    batch.clear();       // captures' destructors may pump or queue: still "inside"
    --t_pumpDepth;
    if (t_pumpDepth == 0 && batch.capacity() > g_mainSpare.capacity()) batch.swap(g_mainSpare);
    return ran;
}

void drainMain(int maxRounds) {
    // Rounds, not one pass: pumpMain() swaps the queue before running anything,
    // so a callback that queues more work leaves that work behind — and "behind"
    // means "still queued when the dylib it points into is unloaded".
    for (int i = 0; i < maxRounds; ++i)
        if (pumpMain() == 0) return;
    // DROPPED, not merely reported (tests/jobs_test.cpp pumps afterwards and
    // asserts nothing is left).
    std::vector<std::function<void()>> abandoned;
    {
        std::lock_guard<std::mutex> lk(g_mainMu);
        abandoned.swap(g_mainQueue);
    }
    if (!abandoned.empty())
        LOG_WARN("Jobs", "%zu main-thread callback(s) still queued after %d "
                 "drain rounds — DROPPED. Something re-queues itself every "
                 "round; that work will not run.", abandoned.size(), maxRounds);
    // Destroyed here, outside the lock: a callback's captures may run arbitrary
    // destructors, and holding the queue lock through them invites a deadlock
    // against a worker calling onMain.
    abandoned.clear();
}

// ── The I/O lane ────────────────────────────────────────────────────────────
// A few threads that exist to be blocked. A plain mutex and condition variable:
// these jobs take milliseconds, so the queue's cost does not matter, and its
// simplicity does.
namespace {
struct IoJob final : detail::JobRef {
    std::function<void()> fn;
    IoJob() { destroy = [](detail::JobRef* r) { delete static_cast<IoJob*>(r); }; }
};
struct IoLane {
    std::mutex                          mu;
    std::condition_variable             cv;
    std::deque<IoJob*>                  queue;   // each holds the queue's reference
    std::vector<std::thread>            threads;
    bool                                stop = false;
    bool                                closed = true;   // no pool: runIo runs inline
};
detail::Immortal<IoLane> g_ioStore;
IoLane&               g_io = g_ioStore.v;
std::atomic<uint64_t> g_ioRun{0};

void ioMain() {
    for (;;) {
        IoJob* job = nullptr;
        {
            std::unique_lock<std::mutex> lk(g_io.mu);
            g_io.cv.wait(lk, [] { return g_io.stop || !g_io.queue.empty(); });
            if (g_io.queue.empty()) return;   // stop, and nothing left to run
            job = std::move(g_io.queue.front());
            g_io.queue.pop_front();
        }
        job->fn();
        job->fn = nullptr;
        g_ioRun.fetch_add(1, std::memory_order_relaxed);
        job->done.store(true, std::memory_order_release);
        detail::notifyWaiters();
        job->release();   // the queue's reference; a handle may still hold one
    }
}
}  // namespace

JobHandle runIo(const char* /*name*/, std::function<void()> fn) {
    if (!initialized()) { fn(); return {}; }
    IoJob* job = nullptr;
    {
        std::unique_lock<std::mutex> lk(g_io.mu);
        if (g_io.closed) {   // shutting down: the lane takes no more, the caller runs it
            lk.unlock();
            fn();
            return {};
        }
        if (g_io.threads.empty()) {
            // Started on first use: a game that never reads a file has no lane.
            g_io.stop = false;
            uint32_t n = std::thread::hardware_concurrency() / 4;
            if (n < 2) n = 2;
            if (n > 4) n = 4;
            for (uint32_t i = 0; i < n; ++i)
                g_io.threads.push_back(engine::threads::start(engine::qos::Class::Utility, [] { ioMain(); }));
        }
        job = new IoJob();
        job->fn = std::move(fn);
        job->retain();   // the handle's reference
        g_io.queue.push_back(job);
    }
    g_io.cv.notify_one();
    return JobHandle(job, 1);
}

void detail::InlineCallable::take(void* src, size_t size, size_t align, const CallableOps& o) {
    ops = &o;
    fn  = (size <= kInline && align <= 16) ? (void*)inl
                                           : mem::alloc(size, align < 16 ? 16 : align, mem::Tag::Jobs);
    o.relocate(fn, src);
}
void detail::InlineCallable::reset() {
    if (!ops) return;
    ops->destroy(fn);
    if (fn != (void*)inl) mem::free(fn);
    ops = nullptr; fn = nullptr;
}

uint64_t detail::ioJobsRun() { return g_ioRun.load(std::memory_order_relaxed); }

void detail::startShared() {
    std::lock_guard<std::mutex> lk(g_io.mu);
    g_io.closed = false;
    g_io.stop = false;
    g_ioRun.store(0, std::memory_order_relaxed);   // stats count from init (BUG-0215)
}

void detail::shutdownShared() {
    std::vector<std::thread> threads;
    {
        std::lock_guard<std::mutex> lk(g_io.mu);
        g_io.stop = true;
        g_io.closed = true;
        threads.swap(g_io.threads);
    }
    g_io.cv.notify_all();
    for (std::thread& t : threads) t.join();   // each drains the queue before it leaves
}

void detail::dropMainQueue() {
    // Swapped out under the lock, destroyed outside it: a callback's captures
    // run arbitrary destructors, and one that calls onMain() used to deadlock
    // on the lock its own destruction was holding (BUG-0208). What those
    // destructors queue is dropped by the next round. Bounded, like drainMain.
    size_t dropped = 0;
    for (int round = 0; round < 8; ++round) {
        MainBatch q;
        {
            std::lock_guard<std::mutex> lk(g_mainMu);
            q.swap(g_mainQueue);
        }
        if (q.empty()) break;
        dropped += q.size();
        q.clear();
    }
    if (dropped)
        LOG_WARN("Jobs", "shutdown dropped %zu main-thread callback(s) nobody pumped", dropped);
}

// ── Scratch ─────────────────────────────────────────────────────────────────
namespace {
constexpr size_t kScratchBytes = 256 * 1024;
thread_local mem::FrameArena t_scratch;
}

void* scratchAlloc(size_t bytes, size_t align) {
    if (!t_scratch.initialised()) t_scratch.init(kScratchBytes, mem::Tag::Jobs);
    return t_scratch.alloc(bytes, align);
}

ScratchScope::ScratchScope() {
    const mem::FrameArena::Mark m = t_scratch.mark();
    m_offset = m.offset;
    m_overflow = m.overflowCount;
}
ScratchScope::~ScratchScope() {
    if (t_scratch.initialised()) t_scratch.rewind({m_offset, m_overflow});
}

}  // namespace jobs
