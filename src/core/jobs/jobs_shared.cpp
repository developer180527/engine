// ── jobs_shared — the parts of engine::jobs no backend owns ─────────────────
// The main-thread queue, the I/O lane, per-thread scratch memory and waiter
// parking. Standard C++ only, like the native backend.
#include "core/jobs/jobs_shared.h"

#include <chrono>
#include <cstdio>
#include <exception>
#include <condition_variable>
#include <deque>
#include <iterator>
#include <memory>
#include <mutex>
#include <system_error>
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
// Immortal, like the pool's globals: a callback nobody pumped before exit()
// used to be destroyed with the queue, and one whose captures call onMain()
// pushed into the vector being destroyed (the process hung at exit, BUG-0219).
detail::Immortal<std::mutex> g_mainMuStore;
detail::Immortal<MainBatch>  g_mainQueueStore;
std::mutex& g_mainMu    = g_mainMuStore.v;
MainBatch&  g_mainQueue = g_mainQueueStore.v;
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

namespace {
// Callbacks that re-queued one from their destructor round after round. Kept,
// never run and never destroyed: destroying one is what queues the next.
detail::Immortal<std::mutex>             g_mainKeptMu;
detail::Immortal<std::vector<MainBatch>> g_mainKept;

// Empties the main-thread queue and returns how many callbacks it dropped. In
// rounds, each swapped out under the lock and destroyed outside it: captures
// run arbitrary destructors, and one that calls onMain() deadlocked on the lock
// its own destruction held (BUG-0208). What a round's destructors queue goes in
// the next. Rounds are bounded, and a queue that is still not empty after them
// is set aside whole rather than destroyed: it used to stay queued, to run at
// the next pump, from the next pool (BUG-0219).
size_t dropQueued() {
    constexpr int kRounds = 8;
    size_t dropped = 0;
    for (int round = 0;; ++round) {
        MainBatch q;
        {
            std::lock_guard<std::mutex> lk(g_mainMu);
            q.swap(g_mainQueue);
        }
        if (q.empty()) return dropped;
        dropped += q.size();
        if (round == kRounds) {
            LOG_WARN("Jobs", "%zu main-thread callback(s) queue another from their destructor every time "
                     "one is dropped; kept, never run, never destroyed", q.size());
            std::lock_guard<std::mutex> lk(g_mainKeptMu.v);
            g_mainKept.v.push_back(std::move(q));   // the vector moves; no callback is touched
            return dropped;
        }
        q.clear();
    }
}
}  // namespace

size_t pumpMain() {
    // Frame-loop only, main thread only.
    if (!detail::onMainThread()) {
        LOG_ERROR("Jobs", "pumpMain() off the main thread — ignoring");
        return 0;
    }
    // NOT FROM INSIDE A JOB. The main thread runs jobs while it waits, so a job
    // that pumped ran main-thread callbacks in the middle of whatever the main
    // thread was waiting in, or not, depending on which thread took it (BUG-0227).
    if (detail::insideJob()) {
        LOG_ERROR("Jobs", "pumpMain() from inside a job — ignoring; the frame loop pumps");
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
    if (const size_t n = dropQueued())
        LOG_WARN("Jobs", "%zu main-thread callback(s) still queued after %d "
                 "drain rounds — DROPPED. Something re-queues itself every "
                 "round; that work will not run.", n, maxRounds);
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
    std::vector<engine::threads::Thread> threads;
    bool                                stop = false;
    bool                                closed = true;   // no pool: runIo runs inline
    // Jobs run on their caller while the lane was open (no lane thread, no
    // memory to queue): pool work, so shutdownShared() waits for them as it
    // joins the lane's threads (BUG-0269). Counted under `mu`, so a call either
    // sees the lane closed or is counted before it closes. A call that finds
    // it closed runs on its caller as the caller's own work, as with no pool
    // (the pool's rule for a call it does not admit).
    int                                 inlineRunning = 0;
    std::condition_variable             inlineDone;
};
detail::Immortal<IoLane> g_ioStore;
IoLane&               g_io = g_ioStore.v;
std::atomic<uint64_t> g_ioRun{0};

// This thread is one of the lane's: what it queues while the lane drains for
// shutdown is still taken (BUG-0226).
thread_local bool t_ioThread = false;

// fn, under the job policy: a throw ends the process with the engine's message.
// One used to escape the lane's thread (std::terminate, no word of which job
// kind threw), or reach runIo's caller when it ran inline (BUG-0228).
void runIoJob(std::function<void()>& fn) {
    try {
        fn();
    } catch (...) {
        detail::terminateJobThrew("runIo()");
    }
}

void ioMain() {
    t_ioThread = true;
    for (;;) {
        IoJob* job = nullptr;
        {
            std::unique_lock<std::mutex> lk(g_io.mu);
            g_io.cv.wait(lk, [] { return g_io.stop || !g_io.queue.empty(); });
            if (g_io.queue.empty()) return;   // stop, and nothing left to run
            job = std::move(g_io.queue.front());
            g_io.queue.pop_front();
        }
        runIoJob(job->fn);
        job->fn = nullptr;
        g_ioRun.fetch_add(1, std::memory_order_relaxed);
        job->done.store(true, std::memory_order_release);
        detail::notifyWaiters();
        job->release();   // the queue's reference; a handle may still hold one
    }
}

// Starts the lane's threads, under g_io.mu. As many as can be had: a thread
// that cannot be created stops the count there, and with none at all runIo
// runs its job on the caller and tries again next time. The vector is reserved
// first, so a push cannot throw with a started thread in hand (its destructor
// would end the process); one that did throw used to escape runIo (BUG-0221).
void startIoThreads() {
    g_io.stop = false;
    uint32_t n = std::thread::hardware_concurrency() / 4;
    if (n < 2) n = 2;
    if (n > 4) n = 4;
    try {
        g_io.threads.reserve(n);
        for (uint32_t i = 0; i < n; ++i) {
            if (detail::allocFailureInjected(detail::AllocSite::IoThread))
                throw std::system_error(std::make_error_code(std::errc::resource_unavailable_try_again));
            g_io.threads.push_back(engine::threads::start(engine::qos::Class::Utility, [] { ioMain(); }));
        }
    } catch (const std::exception& e) {
        LOG_WARN("Jobs", "I/O lane: %zu of %u thread(s) started (%s)", g_io.threads.size(), n, e.what());
    }
}
}  // namespace

JobHandle runIo(const char* /*name*/, std::function<void()> fn) {
    // The caller runs it when the lane cannot: no pool, the pool shutting down
    // (from outside the lane: shutdown() joins a lane that has finished
    // everything it took), no lane thread, or no memory to queue.
    IoJob* job = nullptr;
    bool counted = false;
    if (initialized()) {
        std::unique_lock<std::mutex> lk(g_io.mu);
        if (!g_io.closed && g_io.threads.empty()) startIoThreads();   // on first use: no files, no lane
        // Closed, the lane still takes from its own threads: they are draining
        // it, and leave only once it is empty. Run inline instead, a job that
        // queues its successor (the asset loader does) recursed once per job,
        // and the thread's stack ran out (BUG-0226).
        if (g_io.closed ? t_ioThread : !g_io.threads.empty()) {
            // Owned until the queue holds it, and fn moved in only then: a
            // failed push used to leak the job and the callable in it (BUG-0221).
            try {
                std::unique_ptr<IoJob> owned(new IoJob());
                if (detail::allocFailureInjected(detail::AllocSite::IoQueue)) throw std::bad_alloc();
                g_io.queue.push_back(owned.get());
                job = owned.release();
                job->fn = std::move(fn);
                job->retain();   // the handle's reference
            } catch (const std::bad_alloc&) {
                job = nullptr;
            }
        }
        if (!job && !g_io.closed) { ++g_io.inlineRunning; counted = true; }
    }
    if (!job) {
        if (!counted) { runIoJob(fn); return {}; }
        struct Done {   // and when runIoJob ends the process: nobody is left to wait
            ~Done() {
                std::lock_guard<std::mutex> lk(g_io.mu);
                if (--g_io.inlineRunning == 0) g_io.inlineDone.notify_all();
            }
        } done;
        runIoJob(fn);
        return {};
    }
    g_io.cv.notify_one();
    return JobHandle(job, 1);
}

bool detail::InlineCallable::take(void* src, size_t size, size_t align, const CallableOps& o) {
    void* to = (size <= kInline && align <= 16) ? (void*)inl
             : allocFailureInjected(AllocSite::Callable) ? nullptr
             : mem::alloc(size, align < 16 ? 16 : align, mem::Tag::Jobs);
    if (!to) return false;   // relocated into null, before (BUG-0220)
    o.relocate(to, src);
    ops = &o;
    fn  = to;
    return true;
}
void detail::InlineCallable::reset() {
    if (!ops) return;
    ops->destroy(fn);
    if (fn != (void*)inl) mem::free(fn);
    ops = nullptr; fn = nullptr;
}

namespace {
std::atomic<int> g_failNext[(int)detail::AllocSite::Count];
}
void detail::failNextAllocsForTest(AllocSite site, int n) {
    g_failNext[(int)site].store(n, std::memory_order_relaxed);
}
bool detail::allocFailureInjected(AllocSite site) {
    std::atomic<int>& c = g_failNext[(int)site];
    int n = c.load(std::memory_order_relaxed);
    while (n > 0)
        if (c.compare_exchange_weak(n, n - 1, std::memory_order_relaxed)) return true;
    return false;
}

[[noreturn]] void detail::terminateJobThrew(const char* entry) {
    try {
        throw;
    } catch (const std::exception& e) {
        std::fprintf(stderr, "[Jobs] a %s job threw: %s. Jobs must not throw; terminating.\n", entry, e.what());
    } catch (...) {
        std::fprintf(stderr, "[Jobs] a %s job threw a non-std exception. Jobs must not throw; terminating.\n", entry);
    }
    std::terminate();
}

uint64_t detail::ioJobsRun() { return g_ioRun.load(std::memory_order_relaxed); }

void detail::startShared() {
    std::lock_guard<std::mutex> lk(g_io.mu);
    g_io.closed = false;
    g_io.stop = false;
    g_ioRun.store(0, std::memory_order_relaxed);   // stats count from init (BUG-0215)
}

void detail::shutdownShared() {
    std::vector<engine::threads::Thread> threads;
    {
        std::lock_guard<std::mutex> lk(g_io.mu);
        g_io.stop = true;
        g_io.closed = true;
        threads.swap(g_io.threads);
    }
    g_io.cv.notify_all();
    for (engine::threads::Thread& t : threads) t.join();   // each drains the queue before it leaves
    // And what ran on a caller while the lane was open (BUG-0269).
    std::unique_lock<std::mutex> lk(g_io.mu);
    g_io.inlineDone.wait(lk, [] { return g_io.inlineRunning == 0; });
}

void detail::dropMainQueue() {
    if (const size_t dropped = dropQueued())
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
