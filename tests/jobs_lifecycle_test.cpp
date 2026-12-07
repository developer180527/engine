// jobs_lifecycle_test <mode> — the job system's edges in time: starting,
// stopping, and the main-thread channel around them. One mode per process,
// because the failures these pin are a crash, a hang or std::terminate, and a
// watchdog turns a hang into a failure. Review of 2026-12-05 (BUG-0204..0215).
//
//   submit_vs_shutdown   foreign threads submit, wait and read stats while the
//                        main thread starts and stops the pool, 300 times
//   shutdown_in_job      shutdown() from a pool job is refused, not a self-join
//   shutdown_in_io       the same from an I/O-lane job
//   shutdown_off_main    shutdown() from a thread that did not init is refused
//   onmain_foreign_stopped  engineJobsOnMain from a foreign thread with the pool
//                        stopped runs on the main thread, not the caller's
//   pump_foreign_stopped pumpMain() from a foreign thread with the pool stopped
//                        runs nothing
//   onmain_after_shutdown  a callback a job queues while shutdown drains is not
//                        left queued after shutdown returns
//   clear_deadlock       a dropped callback whose destructor calls onMain does
//                        not deadlock shutdown
//   scratch_inline       inline run() and small parallelFor get a ScratchScope
//   throw_inline         a throwing run() ends the process with or without a pool
//                        (ctest matches the message)
//   arena_warn_race      first FrameArena overflows on several threads at once
//                        (a race only ThreadSanitizer sees)
//   pump_reentrant       pumpMain() from inside a callback runs each callback once
//   pump_throw           a throwing callback reaches the caller; nothing replays
//   init_fail            thread creation failing part way leaves no thread behind
//   stats_reset          stats() count from init, not from the first init
// Second review of 2026-12-05 (BUG-0217..):
//   foreign_steal_shutdown  a job a foreign thread took from the pool finishes
//                        before shutdown() returns, and what it queues for main
//                        is not left queued
//   foreign_pfor_shutdown   the same for a foreign parallelFor's own ranges
//   foreign_inline_shutdown the same for a job a foreign thread runs itself
//                        because its queue was full
//   io_race_shutdown     no I/O-lane job runs after shutdown() returns
// Review of 2026-12-07 (BUG-0268): an admitted foreign call that runs its
// work itself, with nothing queued, is waited for too:
//   foreign_small_pfor_shutdown  a parallelFor no bigger than its grain
//   foreign_full_pfor_shutdown   a parallelFor whose tickets found the queue full
//   foreign_oom_run_shutdown     a run() with no memory for its job block
//   io_inline_shutdown           a runIo() that could not queue (BUG-0269), and
//                                one with no lane thread to run it
// Torture of 2026-12-05 (BUG-0225..):
//   foreign_chain_shutdown  a pool job on a foreign thread that resubmits itself
//                        200000 times through shutdown: queued, not recursed
//   io_chain_shutdown    the same on the I/O lane (the asset loader's shape)
//   pump_inside_job      pumpMain()/drainMain() inside a job run nothing, on
//                        whichever thread runs the job
//   io_throw_inline      a throwing runIo() ends the process with the engine's
//                        message with no pool, as run() does (ctest matches it)
//   reposter_rounds      a callback whose destructor re-queues one, 20 deep, is
//                        not left queued by shutdown() or drainMain(), and one
//                        left queued at exit does not hang the exit
//   alloc_fail           run() and runIo() with the heap exhausted run the work
//                        on the caller; nothing is dereferenced, lost or leaked
//   pfor_chunk_overflow  a count near 2^32 with a huge grain queues no more
//                        tickets than there are ranges
#include "core/frame_arena.h"
#include "core/jobs/jobs.h"
#include "core/jobs/jobs_shared.h"
#include "engine/engine_api.h"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <memory>
#include <stdexcept>
#include <system_error>
#include <thread>
#include <vector>

#if defined(__APPLE__)
#  include <mach/mach.h>
#  include <sys/sysctl.h>
#elif defined(__linux__)
#  include <dirent.h>
#  include <sys/resource.h>
#  include <unistd.h>
#endif

namespace {
int g_failures = 0;
#define CHECK(cond, ...) do {                                         \
    if (!(cond)) { std::printf("  FAIL  " __VA_ARGS__);              \
                   std::printf("  (line %d)\n", __LINE__); ++g_failures; } \
    else { std::printf("  ok    " __VA_ARGS__); std::printf("\n"); }    \
} while (0)

void sleepMs(int n) { std::this_thread::sleep_for(std::chrono::milliseconds(n)); }

// Threads in this process, or -1 where the platform cannot say.
int threadCount() {
#if defined(__APPLE__)
    thread_act_array_t list = nullptr;
    mach_msg_type_number_t n = 0;
    if (task_threads(mach_task_self(), &list, &n) != KERN_SUCCESS) return -1;
    for (mach_msg_type_number_t i = 0; i < n; ++i) mach_port_deallocate(mach_task_self(), list[i]);
    vm_deallocate(mach_task_self(), (vm_address_t)list, n * sizeof(thread_act_t));
    return (int)n;
#elif defined(__linux__)
    DIR* d = opendir("/proc/self/task");
    if (!d) return -1;
    int n = 0;
    while (dirent* e = readdir(d)) if (e->d_name[0] != '.') ++n;
    closedir(d);
    return n;
#else
    return -1;
#endif
}

// ── modes ───────────────────────────────────────────────────────────────────
void submitVsShutdown() {
    std::atomic<bool> stop{false};
    std::atomic<uint64_t> submitted{0}, ran{0}, ranges{0};
    std::vector<std::thread> producers;
    for (int t = 0; t < 4; ++t)
        producers.emplace_back([&] {
            while (!stop.load()) {
                jobs::JobHandle h = jobs::run("foreign", [&] { ran.fetch_add(1); });
                submitted.fetch_add(1);
                jobs::wait(h);
                jobs::parallelFor("foreign.for", 64, 1, [&](uint32_t b, uint32_t e) { ranges.fetch_add(e - b); });
                (void)jobs::stats();
                (void)jobs::workerCount();
            }
        });
    for (int cycle = 0; cycle < 300; ++cycle) {
        jobs::init(3);
        std::this_thread::sleep_for(std::chrono::microseconds((cycle * 37) % 400));
        jobs::shutdown();
    }
    stop.store(true);
    for (auto& t : producers) t.join();
    CHECK(ran.load() == submitted.load(), "every run() from a foreign thread ran once (%llu of %llu)",
          (unsigned long long)ran.load(), (unsigned long long)submitted.load());
    CHECK(ranges.load() % 64 == 0 && ranges.load() > 0, "every parallelFor covered its range (%llu items)",
          (unsigned long long)ranges.load());
}

void shutdownInJob() {
    jobs::init(3);
    jobs::wait(jobs::run("stops", [] { jobs::shutdown(); }));
    CHECK(jobs::initialized(), "shutdown() from a pool job is refused; the pool is still up");
    std::atomic<int> ran{0};
    jobs::wait(jobs::run("after", [&] { ++ran; }));
    CHECK(ran == 1, "and still runs jobs");
    jobs::shutdown();
    CHECK(!jobs::initialized(), "shutdown() from the main thread still works");
}

void shutdownInIo() {
    jobs::init(3);
    jobs::wait(jobs::runIo("stops", [] { jobs::shutdown(); }));
    CHECK(jobs::initialized(), "shutdown() from an I/O job is refused; the pool is still up");
    jobs::shutdown();
    CHECK(!jobs::initialized(), "shutdown() from the main thread still works");
}

void shutdownOffMain() {
    jobs::init(3);
    std::thread([] { jobs::shutdown(); }).join();
    CHECK(jobs::initialized(), "shutdown() from a thread that did not init is refused");
    jobs::shutdown();
    CHECK(!jobs::initialized(), "shutdown() from the main thread still works");
}

std::atomic<std::thread::id> g_ranOn{};
std::atomic<int>             g_calls{0};
void recordThread(void*) { g_ranOn.store(std::this_thread::get_id()); g_calls.fetch_add(1); }

void onMainForeignStopped() {
    jobs::init(2);
    jobs::shutdown();
    const std::thread::id mainId = std::this_thread::get_id();
    std::thread([] { engineJobsOnMain(&recordThread, nullptr); }).join();
    CHECK(g_calls == 0, "with the pool stopped, a foreign thread's callback did not run on that thread (%d call)",
          g_calls.load());
    jobs::pumpMain();
    CHECK(g_calls == 1 && g_ranOn.load() == mainId, "it ran once, at the main thread's pump (%d call, on main: %d)",
          g_calls.load(), (int)(g_ranOn.load() == mainId));
    engineJobsOnMain(&recordThread, nullptr);
    CHECK(g_calls == 2, "on the main thread itself, with no pool, it still runs at once");
}

void pumpForeignStopped() {
    jobs::init(2);
    jobs::shutdown();
    const std::thread::id mainId = std::this_thread::get_id();
    std::atomic<int> calls{0};
    std::atomic<std::thread::id> on{};
    jobs::onMain([&] { on.store(std::this_thread::get_id()); ++calls; });
    size_t pumped = 99;
    std::thread([&] { pumped = jobs::pumpMain(); }).join();
    CHECK(pumped == 0 && calls == 0, "pumpMain() from a foreign thread with the pool stopped runs nothing (%zu, %d)",
          pumped, calls.load());
    jobs::pumpMain();
    CHECK(calls == 1 && on.load() == mainId, "the main thread's pump runs it, on main");
}

void onMainAfterShutdown() {
    jobs::init(3);
    std::atomic<bool> started{false};
    jobs::run("late", [&] {
        started = true;
        sleepMs(100);
        jobs::onMain([] { std::printf("  FAIL  a callback queued during shutdown ran after it\n"); std::_Exit(5); });
    });
    while (!started) std::this_thread::yield();
    jobs::shutdown();
    CHECK(!jobs::mainPending(), "no callback a job queued while shutdown drained is left queued");
    jobs::pumpMain();
}

void clearDeadlock() {
    struct Reposter { ~Reposter() { jobs::onMain([] {}); } };
    jobs::init(2);
    auto p = std::make_shared<Reposter>();
    jobs::onMain([p] {});
    p.reset();
    jobs::shutdown();   // drops the queued callback, which runs ~Reposter, which calls onMain
    CHECK(true, "dropping a callback whose destructor calls onMain does not deadlock shutdown");
    CHECK(!jobs::mainPending(), "and what that destructor queued is dropped too");
}

void scratchInline() {
    auto sameEveryTime = [](auto submit) {
        void* first = nullptr;
        int moved = 0;
        for (int i = 0; i < 2000; ++i)
            submit([&] {
                void* p = jobs::scratchAlloc(1024);
                if (!first) first = p;
                else if (p != first) ++moved;
            });
        return moved;
    };
    auto runInline = [](auto body) { jobs::wait(jobs::run("scratch", body)); };
    auto smallFor  = [](auto body) { jobs::parallelFor("scratch", 4, 16, [&](uint32_t, uint32_t) { body(); }); };
    int m = sameEveryTime(runInline);
    CHECK(m == 0, "run() with no pool rewinds its scratch (%d of 2000 runs got a new address)", m);
    m = sameEveryTime(smallFor);
    CHECK(m == 0, "parallelFor at or under its grain, no pool, rewinds its scratch (%d moved)", m);
    jobs::init(2);
    m = sameEveryTime(smallFor);
    CHECK(m == 0, "the same with a pool (%d moved)", m);
    jobs::shutdown();
}

void throwInline() {
    // std::terminate is the expected end. ctest counts an abort as a failure
    // whatever the output says, so the handler reports it and exits cleanly;
    // ctest then matches the engine's message and this line.
    std::set_terminate([] {
        std::printf("std::terminate reached, as it must be\n");
        std::fflush(stderr);
        std::_Exit(0);
    });
    auto token = std::make_shared<int>(0);
    std::weak_ptr<int> w = token;
    try {
        jobs::run("throws", [t = std::move(token)] { throw std::runtime_error("boom"); });
    } catch (const std::exception& e) {
        std::printf("  FAIL  a run() job's exception reached its caller (%s) with no pool; "
                    "its captures were %s\n", e.what(), w.expired() ? "destroyed" : "never destroyed");
        std::exit(1);
    }
    std::printf("  FAIL  a throwing run() returned\n");
    std::exit(1);
}

void arenaWarnRace() {
    std::atomic<int> ready{0};
    std::vector<std::thread> ts;
    for (int t = 0; t < 8; ++t)
        ts.emplace_back([&] {
            mem::FrameArena a;
            a.init(64, mem::Tag::Jobs);
            ++ready;
            while (ready.load() < 8) {}
            (void)a.alloc(4096);   // overflow: the one-time warning
        });
    for (auto& t : ts) t.join();
    CHECK(true, "eight first overflows at once (ThreadSanitizer reports the race, if there is one)");
}

void pumpReentrant() {
    jobs::init(2);
    int a = 0, b = 0, c = 0, d = 0;
    jobs::onMain([&] { ++a; jobs::onMain([&] { ++d; }); jobs::pumpMain(); });
    jobs::onMain([&] { ++b; });
    jobs::onMain([&] { ++c; });
    for (int i = 0; i < 4; ++i) jobs::pumpMain();
    CHECK(a == 1 && b == 1 && c == 1 && d == 1, "pumpMain() inside a callback: each callback ran once (%d %d %d %d)",
          a, b, c, d);
    CHECK(!jobs::mainPending(), "and nothing is left queued");
    jobs::shutdown();
}

void pumpThrow() {
    jobs::init(2);
    int a = 0, b = 0, c = 0, caught = 0;
    jobs::onMain([&] { ++a; });
    jobs::onMain([&] { ++b; throw std::runtime_error("callback"); });
    jobs::onMain([&] { ++c; });
    for (int i = 0; i < 4; ++i) {
        try { jobs::pumpMain(); } catch (const std::runtime_error&) { ++caught; }
    }
    CHECK(caught == 1, "the callback's exception reached pumpMain()'s caller once (%d)", caught);
    CHECK(a == 1 && b == 1 && c == 1, "no callback ran twice, none was lost (%d %d %d)", a, b, c);
    jobs::shutdown();
}

void initFail() {
    uint32_t workers = 0;
#if defined(__APPLE__) && defined(__has_feature)
#  if __has_feature(thread_sanitizer)
    // Here the failure is forced by starting ~6000 threads; each one spins
    // under ThreadSanitizer's instrumentation, and the flood outlasts the
    // watchdog. Linux fails the first thread (RLIMIT_NPROC), so TSan runs it there.
    std::printf("  skip  thread flood under ThreadSanitizer on macOS\n");
    return;
#  endif
#endif
#if defined(__APPLE__)
    int limit = 0;
    size_t len = sizeof limit;
    if (sysctlbyname("kern.num_taskthreads", &limit, &len, nullptr, 0) != 0 || limit <= 0) {
        std::printf("  skip  no kern.num_taskthreads\n");
        return;
    }
    workers = (uint32_t)limit + 16;
#elif defined(__linux__)
    if (geteuid() == 0) { std::printf("  skip  root ignores RLIMIT_NPROC\n"); return; }
    rlimit old{};
    getrlimit(RLIMIT_NPROC, &old);
    rlimit one = old;
    one.rlim_cur = 1;   // every new thread fails: this user already has a process
    setrlimit(RLIMIT_NPROC, &one);
    workers = 4;
#else
    std::printf("  skip  no way to make thread creation fail here\n");
    return;
#endif
    const int before = threadCount();
    bool threw = false;
    try {
        jobs::init(workers);
    } catch (const std::system_error&) {
        threw = true;
    }
#if defined(__linux__)
    setrlimit(RLIMIT_NPROC, &old);
#endif
    CHECK(threw, "init() that cannot start its workers says so (std::system_error)");
    CHECK(!jobs::initialized(), "and leaves the pool stopped");
    sleepMs(200);
    const int after = threadCount();
    CHECK(before < 0 || after == before, "no worker it did start is left running (%d threads before, %d after)",
          before, after);
    jobs::init(2);
    std::atomic<int> ran{0};
    jobs::wait(jobs::run("after", [&] { ++ran; }));
    jobs::parallelFor("after.for", 1000, 1, [&](uint32_t b, uint32_t e) { ran += (int)(e - b); });
    CHECK(ran == 1001, "a later init() gives a working pool (%d)", ran.load());
    jobs::shutdown();
}

void statsReset() {
    jobs::init(2);
    sleepMs(20);   // let the workers park, so a submission asks for a wake-up
    for (int i = 0; i < 20; ++i) { jobs::wait(jobs::run("w", [] {})); sleepMs(1); }
    jobs::wait(jobs::runIo("io", [] {}));
    std::thread([] { for (int i = 0; i < 50; ++i) jobs::wait(jobs::run("f", [] {})); }).join();
    const jobs::Stats s0 = jobs::stats();
    jobs::shutdown();
    jobs::init(2);
    const jobs::Stats s = jobs::stats();
    CHECK(s0.wakes > 0 && s0.ioJobs > 0, "the first pool woke workers and ran I/O (%llu wakes, %llu I/O)",
          (unsigned long long)s0.wakes, (unsigned long long)s0.ioJobs);
    CHECK(s.jobsRun == 0 && s.steals == 0 && s.parks <= 4 && s.wakes == 0 && s.inlineRuns == 0 && s.ioJobs == 0,
          "a new pool's stats start at zero (jobs %llu, steals %llu, wakes %llu, inline %llu, I/O %llu)",
          (unsigned long long)s.jobsRun, (unsigned long long)s.steals, (unsigned long long)s.wakes,
          (unsigned long long)s.inlineRuns, (unsigned long long)s.ioJobs);
    jobs::shutdown();
}

// ── second review ───────────────────────────────────────────────────────────
// One worker, kept busy, so the only thread that can take the next job is a
// thread the pool did not start, waiting on it.
void foreignStealShutdown() {
    jobs::init(1);
    std::atomic<bool> hold{true}, held{false}, started{false}, finished{false};
    jobs::run("occupy", [&] { held = true; while (hold) std::this_thread::yield(); });
    while (!held) std::this_thread::yield();
    std::atomic<jobs::detail::JobRef*> ref{nullptr};
    jobs::JobHandle h = jobs::run("long", [&] {
        started = true;
        sleepMs(200);
        finished = true;
        jobs::onMain([] { std::printf("  FAIL  a stale callback from the last pool ran\\n"); std::_Exit(5); });
    });
    ref = h.ref;
    std::thread foreign([&] { jobs::JobHandle mine = h; jobs::wait(mine); });
    while (!started) std::this_thread::yield();
    hold = false;
    jobs::shutdown();
    const bool doneAtReturn = finished.load();
    CHECK(doneAtReturn, "a job a foreign thread took had finished when shutdown() returned");
    CHECK(!jobs::mainPending(), "and the callback it queued is not left for the next pump");
    foreign.join();
    h = {};
    jobs::pumpMain();
}

void foreignPforShutdown() {
    jobs::init(1);
    const std::thread::id mainId = std::this_thread::get_id();
    std::atomic<bool> started{false};
    std::atomic<int> done{0};
    std::thread foreign([&] {
        const std::thread::id me = std::this_thread::get_id();
        jobs::parallelFor("foreign.long", 8, 1, [&](uint32_t b, uint32_t e) {
            for (uint32_t i = b; i < e; ++i) {
                if (std::this_thread::get_id() == me) { started = true; sleepMs(300); }
                else sleepMs(10);
                ++done;
            }
        });
    });
    while (!started) std::this_thread::yield();
    jobs::shutdown();
    const int atReturn = done.load();
    CHECK(atReturn == 8, "a foreign parallelFor's ranges had all finished when shutdown() returned (%d of 8)",
          atReturn);
    foreign.join();
    (void)mainId;
}

void foreignInlineShutdown() {
    jobs::init(1);
    std::atomic<bool> hold{true}, held{false}, started{false}, finished{false};
    jobs::run("occupy", [&] { held = true; while (hold) std::this_thread::yield(); });
    while (!held) std::this_thread::yield();
    // Nothing takes from the foreign thread's injection queue while the worker
    // is held and the main thread is not waiting, so it fills: 1024 entries.
    std::thread foreign([&] {
        for (int i = 0; i < 1024; ++i) jobs::run("filler", [] {});
        jobs::run("long", [&] { started = true; sleepMs(200); finished = true; });   // runs right here
    });
    while (!started) std::this_thread::yield();
    hold = false;
    jobs::shutdown();
    const bool doneAtReturn = finished.load();
    CHECK(doneAtReturn, "a job a foreign thread ran itself, its queue full, had finished when shutdown() returned");
    foreign.join();
}

// A foreign thread runs `work` (which sets `started`, then takes ~300 ms and
// sets `finished`) while the main thread shuts the pool down: shutdown() must
// not return before it has finished. `prepare` runs on the foreign thread first.
template <class Prepare, class Work>
void foreignShutdownRace(const char* what, Prepare prepare, Work work) {
    std::atomic<bool> started{false}, finished{false};
    std::thread foreign([&] { prepare(); work(started, finished); });
    while (!started) std::this_thread::yield();
    jobs::shutdown();
    const bool doneAtReturn = finished.load();
    CHECK(doneAtReturn, "%s had finished when shutdown() returned", what);
    foreign.join();
}

void foreignSmallPforShutdown() {
    jobs::init(1);
    foreignShutdownRace("a foreign parallelFor no bigger than its grain, run inline,", [] {},
        [](std::atomic<bool>& started, std::atomic<bool>& finished) {
            jobs::parallelFor("small", 1, 8, [&](uint32_t, uint32_t) { started = true; sleepMs(300); finished = true; });
        });
}

void foreignFullPforShutdown() {
    jobs::init(1);
    std::atomic<bool> hold{true}, held{false};
    jobs::run("occupy", [&] { held = true; while (hold) std::this_thread::yield(); });
    while (!held) std::this_thread::yield();
    foreignShutdownRace("a foreign parallelFor that could queue no ticket, its ranges all its own,",
        [] { for (int i = 0; i < 1024; ++i) jobs::run("filler", [] {}); },   // its injection queue, full
        [&](std::atomic<bool>& started, std::atomic<bool>& finished) {
            std::atomic<int> ranges{0};
            jobs::parallelFor("full", 8, 1, [&](uint32_t b, uint32_t e) {
                started = true;
                hold = false;
                for (uint32_t i = b; i < e; ++i) { sleepMs(40); ++ranges; }
            });
            finished = ranges == 8;
        });
}

void foreignOomRunShutdown() {
    using jobs::detail::AllocSite;
    jobs::init(1);
    foreignShutdownRace("a foreign run() with no memory for its job block, run inline,",
        [] { jobs::detail::failNextAllocsForTest(AllocSite::Block, 1); },
        [](std::atomic<bool>& started, std::atomic<bool>& finished) {
            jobs::run("no block", [&] { started = true; sleepMs(300); finished = true; });
        });
}

void ioInlineShutdown() {
    using jobs::detail::AllocSite;
    jobs::init(1);
    jobs::wait(jobs::runIo("start the lane", [] {}));
    foreignShutdownRace("a runIo() that could not queue, run on its caller,",
        [] { jobs::detail::failNextAllocsForTest(AllocSite::IoQueue, 1); },
        [](std::atomic<bool>& started, std::atomic<bool>& finished) {
            jobs::runIo("no queue", [&] { started = true; sleepMs(300); finished = true; });
        });
    jobs::init(1);   // a new pool, whose lane has no threads yet: none can be had
    foreignShutdownRace("a runIo() with no lane thread, run on its caller,",
        [] { jobs::detail::failNextAllocsForTest(AllocSite::IoThread, 100); },
        [](std::atomic<bool>& started, std::atomic<bool>& finished) {
            jobs::runIo("no thread", [&] { started = true; sleepMs(300); finished = true; });
        });
    jobs::detail::failNextAllocsForTest(AllocSite::IoThread, 0);
}

std::atomic<int> g_chain{0};
void foreignChainShutdown() {
    jobs::init(1);
    std::atomic<bool> hold{true}, held{false}, started{false};
    jobs::run("occupy", [&] { held = true; while (hold) std::this_thread::yield(); });
    while (!held) std::this_thread::yield();
    struct Self { static void go() { if (++g_chain < 200000) jobs::run("again", [] { go(); }); } };
    jobs::JobHandle h = jobs::run("first", [&] { started = true; sleepMs(100); Self::go(); });
    std::thread foreign([h] { jobs::wait(h); });
    while (!started) std::this_thread::yield();
    hold = false;
    jobs::shutdown();
    CHECK(g_chain == 200000, "a job resubmitting itself on a foreign thread ran to its end by shutdown (%d)",
          g_chain.load());
    foreign.join();
}

void ioChainShutdown() {
    jobs::init(2);
    struct Self { static void go() { if (++g_chain < 200000) jobs::runIo("again", [] { go(); }); } };
    jobs::runIo("first", [] { Self::go(); });
    while (g_chain < 1000) std::this_thread::yield();
    jobs::shutdown();
    CHECK(g_chain == 200000, "an I/O job queueing the next ran to its end by shutdown (%d)", g_chain.load());
}

void pumpInsideJob() {
    jobs::init(2);
    int ran = 0;
    for (int i = 0; i < 200; ++i) {
        jobs::onMain([&] { ++ran; });
        // Whichever thread takes these, the main one included (it helps while
        // it waits), a job is not the frame loop.
        jobs::wait(jobs::run("pumps", [] { jobs::pumpMain(); jobs::drainMain(); }));
        jobs::parallelFor("pumps", 8, 1, [](uint32_t, uint32_t) { jobs::pumpMain(); });
    }
    CHECK(ran == 0, "pumpMain() inside a job ran no callback (%d did)", ran);
    jobs::pumpMain();
    CHECK(ran == 200, "the frame loop's pump ran them all (%d)", ran);
    jobs::shutdown();
}

void ioThrowInline() {
    std::set_terminate([] {
        std::printf("std::terminate reached, as it must be\n");
        std::fflush(stderr);
        std::_Exit(0);
    });
    try {
        jobs::runIo("throws", [] { throw std::runtime_error("io boom"); });
    } catch (const std::exception& e) {
        std::printf("  FAIL  a runIo() job's exception reached its caller (%s) with no pool\n", e.what());
        std::exit(1);
    }
    std::printf("  FAIL  a throwing runIo() returned\n");
    std::exit(1);
}

void ioRaceShutdown() {
    std::atomic<bool> stop{false}, down{true};
    std::atomic<uint64_t> submitted{0}, ran{0}, late{0};
    std::vector<std::thread> producers;
    for (int t = 0; t < 4; ++t)
        producers.emplace_back([&] {
            const std::thread::id me = std::this_thread::get_id();
            while (!stop.load()) {
                jobs::JobHandle h = jobs::runIo("io", [&] {
                    std::this_thread::sleep_for(std::chrono::microseconds(300));
                    if (std::this_thread::get_id() != me && down.load()) ++late;
                    ++ran;
                });
                ++submitted;
                if (submitted.load() % 3 == 0) jobs::wait(h);
            }
        });
    for (int cycle = 0; cycle < 60; ++cycle) {
        down = false;
        jobs::init(2);
        std::this_thread::sleep_for(std::chrono::microseconds((cycle * 53) % 3000));
        jobs::shutdown();
        down = true;
    }
    stop = true;
    for (auto& t : producers) t.join();
    CHECK(late.load() == 0, "no I/O-lane job ran after shutdown() returned (%llu did)",
          (unsigned long long)late.load());
    CHECK(ran.load() == submitted.load(), "every runIo() ran once (%llu of %llu)",
          (unsigned long long)ran.load(), (unsigned long long)submitted.load());
}

std::atomic<int> g_chainLeft{0}, g_chainRan{0};
struct Chain {
    int n;
    explicit Chain(int k) : n(k) {}
    ~Chain() {
        if (n <= 0) return;
        --g_chainLeft;
        auto next = std::make_shared<Chain>(n - 1);
        jobs::onMain([next] { ++g_chainRan; });
    }
};
void postChain(int depth) {
    auto c = std::make_shared<Chain>(depth);
    jobs::onMain([c] { ++g_chainRan; });
}

void reposterRounds() {
    jobs::init(2);
    postChain(20);
    jobs::shutdown();
    CHECK(!jobs::mainPending(), "shutdown() leaves no callback queued when each one's destructor queues "
          "another, 20 deep");
    g_chainRan = 0;
    jobs::pumpMain();
    CHECK(g_chainRan == 0, "and the next pump runs none of them (%d ran)", g_chainRan.load());

    postChain(20);
    jobs::drainMain(2);
    CHECK(!jobs::mainPending(), "drainMain() leaves none queued either");

    // And one left queued at exit: destroying it then queues another into the
    // queue being destroyed (the process hung). The watchdog says so.
    postChain(3);
}

void allocFail() {
    using jobs::detail::AllocSite;
    jobs::init(2);
    // Each case on a new thread: its block cache is empty, so run() reaches
    // the heap.
    {
        std::atomic<int> ran{0};
        std::thread([&] {
            jobs::detail::failNextAllocsForTest(AllocSite::Block, 1);
            jobs::JobHandle h = jobs::run("no block", [&] { ++ran; });
            jobs::wait(h);
        }).join();
        CHECK(ran == 1, "run() with no memory for its job block still runs the job (%d)", ran.load());
    }
    {
        std::atomic<int> ran{0};
        auto token = std::make_shared<int>(0);
        std::weak_ptr<int> w = token;
        struct Big { char bytes[256]; };
        std::thread([&, t = std::move(token)]() mutable {
            jobs::detail::failNextAllocsForTest(AllocSite::Callable, 1);
            Big big{};
            jobs::JobHandle h = jobs::run("no callable", [&ran, big, t = std::move(t)] { ran += 1 + big.bytes[0]; });
            jobs::wait(h);
        }).join();
        CHECK(ran == 1, "run() with no memory for a large callable still runs it (%d)", ran.load());
        CHECK(w.expired(), "and its captures are destroyed");
    }
    {
        std::atomic<int> ran{0};
        auto token = std::make_shared<int>(0);
        std::weak_ptr<int> w = token;
        bool threw = false;
        jobs::detail::failNextAllocsForTest(AllocSite::IoQueue, 1);
        try {
            jobs::wait(jobs::runIo("no queue", [&ran, t = std::move(token)] { ++ran; }));
        } catch (const std::bad_alloc&) { threw = true; }
        CHECK(!threw && ran == 1, "runIo() that cannot queue runs the job on its caller (threw %d, ran %d)",
              (int)threw, ran.load());
        CHECK(w.expired(), "and nothing of it is leaked");
    }
    jobs::shutdown();
    jobs::init(2);   // a new pool: its I/O lane has no threads yet
    {
        std::atomic<int> ran{0};
        bool threw = false;
        jobs::detail::failNextAllocsForTest(AllocSite::IoThread, 100);
        try {
            jobs::wait(jobs::runIo("no thread", [&] { ++ran; }));
        } catch (const std::exception&) { threw = true; }
        jobs::detail::failNextAllocsForTest(AllocSite::IoThread, 0);
        CHECK(!threw && ran == 1, "runIo() that cannot start a lane thread runs the job on its caller "
              "(threw %d, ran %d)", (int)threw, ran.load());
        jobs::wait(jobs::runIo("later", [&] { ++ran; }));
        CHECK(ran == 2, "and the lane starts once threads can be had (%d)", ran.load());
    }
    jobs::shutdown();
}

void pforChunkOverflow() {
    jobs::init(8);
    sleepMs(20);
    const uint64_t before = jobs::stats().jobsRun;
    std::atomic<int> ranges{0};
    jobs::parallelFor("huge.grain", UINT32_MAX, 1u << 31, [&](uint32_t, uint32_t) { ++ranges; sleepMs(50); });
    const uint64_t tickets = jobs::stats().jobsRun - before;
    CHECK(ranges == 2, "2^32-1 items at a grain of 2^31 are two ranges (%d)", ranges.load());
    CHECK(tickets <= 1, "and at most one ticket ran on a worker (%llu did)", (unsigned long long)tickets);
    jobs::shutdown();
}

struct Mode { const char* name; void (*fn)(); };
const Mode kModes[] = {
    {"submit_vs_shutdown", submitVsShutdown}, {"shutdown_in_job", shutdownInJob},
    {"shutdown_in_io", shutdownInIo},         {"shutdown_off_main", shutdownOffMain},
    {"onmain_foreign_stopped", onMainForeignStopped}, {"pump_foreign_stopped", pumpForeignStopped},
    {"onmain_after_shutdown", onMainAfterShutdown},   {"clear_deadlock", clearDeadlock},
    {"scratch_inline", scratchInline},        {"throw_inline", throwInline},
    {"arena_warn_race", arenaWarnRace},       {"pump_reentrant", pumpReentrant},
    {"pump_throw", pumpThrow},                {"init_fail", initFail},
    {"stats_reset", statsReset},
    {"foreign_steal_shutdown", foreignStealShutdown}, {"foreign_pfor_shutdown", foreignPforShutdown},
    {"io_race_shutdown", ioRaceShutdown},     {"reposter_rounds", reposterRounds},
    {"foreign_inline_shutdown", foreignInlineShutdown},
    {"foreign_small_pfor_shutdown", foreignSmallPforShutdown}, {"foreign_full_pfor_shutdown", foreignFullPforShutdown},
    {"foreign_oom_run_shutdown", foreignOomRunShutdown}, {"io_inline_shutdown", ioInlineShutdown},
    {"alloc_fail", allocFail},
    {"foreign_chain_shutdown", foreignChainShutdown}, {"io_chain_shutdown", ioChainShutdown},
    {"pump_inside_job", pumpInsideJob},       {"io_throw_inline", ioThrowInline},                {"pfor_chunk_overflow", pforChunkOverflow},
};
}  // namespace

int main(int argc, char** argv) {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    const char* m = argc > 1 ? argv[1] : "";
    for (const Mode& mode : kModes) {
        if (std::strcmp(m, mode.name) != 0) continue;
        std::thread([n = mode.name] {
            sleepMs(90000);
            std::printf("  FAIL  %s hung (90 s)\n", n);
            std::_Exit(3);
        }).detach();
        std::printf("jobs_lifecycle_test %s\n", mode.name);
        mode.fn();
        if (g_failures) { std::printf("%d FAILURE(S)\n", g_failures); return 1; }
        std::printf("PASS\n");
        return 0;
    }
    std::printf("usage: jobs_lifecycle_test <mode>; modes:");
    for (const Mode& mode : kModes) std::printf(" %s", mode.name);
    std::printf("\n");
    return 2;
}
