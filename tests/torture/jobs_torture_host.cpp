// jobs_torture_host — absurd, hostile and exotic use of the job system, one case
// per process: the engine's own API (core/jobs/jobs.h) and the kit API over it
// (engineJobs*, engine_api.h). scripts/native_torture.py runs it (same output as
// native_torture_host) and says what happened to the pool and to a witness: a
// frame of known work (parallelFor, run, runIo, onMain, the kit parallelFor)
// whose results are checked, 60 times after the case.
//
//   jobs_torture_host --list | <case>
//
// JOBS_TORTURE_WORKERS=n starts the pool with n workers instead of one per
// core but one: a CI runner has 3 cores, and a case written on 12 can depend
// on chunks a pool that size never makes (BUG-0244).
//
// The wild_ group misuses the pool in ways nothing can survive (a job waiting
// for itself, a throwing run()); those show what it looks like.
#include "core/jobs/jobs.h"
#include "engine/engine_api.h"

#include <array>
#include <atomic>
#include <chrono>
#include <climits>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <memory>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace {

void initPool() {
    const char* n = std::getenv("JOBS_TORTURE_WORKERS");
    jobs::init(n ? (uint32_t)std::strtoul(n, nullptr, 10) : 0);
}

// A worker's stack is 8 MB on every OS (core/thread_start.h), as the main
// thread's is, and a sanitizer's frames are several times larger: deep
// recursion inside a job is cut by this much in a sanitized build.
#if defined(__has_feature)
#  if __has_feature(address_sanitizer) || __has_feature(thread_sanitizer)
#    define TORTURE_SANITIZED 1
#  endif
#endif
#if defined(TORTURE_SANITIZED) || defined(__SANITIZE_ADDRESS__) || defined(__SANITIZE_THREAD__)
constexpr int kStackScale = 20;
#else
constexpr int kStackScale = 1;
#endif

int g_ok = 0, g_refused = 0;
// One line per check: "CALL what -> 0" when it held, "-> -99" (LOST DATA to the
// runner) when work was lost, duplicated or wrong.
void expect(const char* what, bool held) {
    held ? ++g_ok : ++g_refused;
    std::printf("CALL %s -> %d\n", what, held ? 0 : -99);
}
void sleepMs(int n) { std::this_thread::sleep_for(std::chrono::milliseconds(n)); }

// Help the pool until pred() holds (the main thread's wait, without a handle).
template <class P> void until(P pred) {
    while (!pred()) jobs::wait(jobs::run("until", [] {}));
}

// Fn on n plain threads at once (threads the pool did not start).
template <class F> void onThreads(int n, F fn) {
    std::vector<std::thread> ts;
    for (int t = 0; t < n; ++t) ts.emplace_back([&fn, t] { fn(t); });
    for (auto& t : ts) t.join();
}

// ── The witness: one frame of known work, true if every result was right ──
bool witnessFrame() {
    if (!jobs::initialized()) initPool();
    jobs::frameBegin();
    std::atomic<uint64_t> sum{0};
    jobs::parallelFor("witness", 10000, 64, [&](uint32_t b, uint32_t e) {
        uint64_t s = 0;
        for (uint32_t i = b; i < e; ++i) s += i;
        sum += s;
    });
    std::atomic<int> ran{0};
    std::vector<jobs::JobHandle> hs;
    for (int i = 0; i < 16; ++i) hs.push_back(jobs::run("witness.run", [&] { ++ran; }));
    for (auto& h : hs) jobs::wait(h);
    std::atomic<int> io{0};
    jobs::wait(jobs::runIo("witness.io", [&] { ++io; }));
    int mainRan = 0;
    jobs::onMain([&] { ++mainRan; });
    jobs::pumpMain();
    std::atomic<uint64_t> kit{0};
    engineJobsParallelFor("witness.kit", 1000, 10, [](void* u, uint32_t b, uint32_t e) {
        *static_cast<std::atomic<uint64_t>*>(u) += e - b;
    }, &kit);
    return sum == 49995000ull && ran == 16 && io == 1 && mainRan == 1 && kit == 1000;
}

// A main-thread callback whose destructor queues another, n deep.
struct Chain {
    int n;
    explicit Chain(int k) : n(k) {}
    ~Chain() { if (n > 0) { auto next = std::make_shared<Chain>(n - 1); jobs::onMain([next] {}); } }
};

std::atomic<uint64_t> g_count{0};

struct Case { const char* name; void (*run)(); };
#define CASE(n) {#n, []
const Case kCases[] = {
// ── parallelFor at the edges of its arguments ──
CASE(pfor_count_max_grain_1) {
    std::atomic<uint64_t> items{0};
    jobs::parallelFor("max", UINT32_MAX, 1, [&](uint32_t b, uint32_t e) { items += e - b; });
    expect("every one of 2^32-1 items once", items == UINT32_MAX);
}},
CASE(pfor_count_max_grain_max) {
    std::atomic<int> calls{0}; std::atomic<uint64_t> items{0};
    jobs::parallelFor("max", UINT32_MAX, UINT32_MAX, [&](uint32_t b, uint32_t e) { ++calls; items += e - b; });
    expect("one call for all of it", calls == 1 && items == UINT32_MAX);
}},
CASE(pfor_grain_above_count_and_zero) {
    for (uint32_t c : {0u, 1u, 2u, 7u, 1000u})
        for (uint32_t g : {0u, 1u, 3u, 1000u, UINT32_MAX - 1, UINT32_MAX}) {
            std::atomic<uint64_t> items{0};
            jobs::parallelFor("edges", c, g, [&](uint32_t b, uint32_t e) { items += e - b; });
            if (items != c) { expect("a count/grain pair covered its range", false); return; }
        }
    expect("every count/grain pair covered its range", true);
}},
CASE(pfor_nested_8_deep) {
    std::atomic<uint64_t> leaves{0};
    std::function<void(int)> level = [&](int d) {
        if (d == 8) { ++leaves; return; }
        jobs::parallelFor("nest", 4, 1, [&](uint32_t b, uint32_t e) { for (uint32_t i = b; i < e; ++i) level(d + 1); });
    };
    level(0);
    expect("4^8 leaves from parallelFor nested 8 deep", leaves == 65536);
}},
CASE(pfor_recursive_split_16) {
    std::atomic<uint64_t> leaves{0};
    std::function<void(int)> split = [&](int d) {
        if (d == 16) { ++leaves; return; }
        jobs::parallelFor("split", 2, 1, [&](uint32_t b, uint32_t e) { for (uint32_t i = b; i < e; ++i) split(d + 1); });
    };
    split(0);
    expect("2^16 leaves from a binary fork 16 deep", leaves == 65536);
}},
CASE(pfor_every_range_throws) {
    int caught = 0;
    for (int i = 0; i < 200; ++i) {
        try { jobs::parallelFor("throws", 10000, 1, [](uint32_t, uint32_t) { throw std::runtime_error("range"); }); }
        catch (const std::runtime_error&) { ++caught; }
    }
    expect("each of 200 throwing parallelFors threw to its caller once", caught == 200);
}},
CASE(pfor_throw_through_nesting) {
    int caught = 0;
    try {
        // A range is [b, e), not b: on a small pool the chunks are 2 or more,
        // so a range starting at 13 never comes (BUG-0244).
        jobs::parallelFor("outer", 64, 1, [](uint32_t b, uint32_t e) {
            for (uint32_t o = b; o < e; ++o)
                jobs::parallelFor("inner", 64, 1, [o](uint32_t ib, uint32_t ie) {
                    for (uint32_t i = ib; i < ie; ++i) if (o == 13 && i == 7) throw 13;
                });
        });
    } catch (int v) { caught = v; }
    expect("an inner range's throw reached the outer caller", caught == 13);
}},
CASE(pfor_ranges_wait_on_run_and_io) {
    std::atomic<uint64_t> n{0};
    jobs::parallelFor("waits", 256, 1, [&](uint32_t b, uint32_t e) {
        for (uint32_t i = b; i < e; ++i) {
            jobs::wait(jobs::run("inner", [&] { ++n; }));
            jobs::wait(jobs::runIo("inner.io", [&] { ++n; }));
        }
    });
    expect("ranges that wait on run() and runIo() all finished", n == 512);
}},
CASE(pfor_one_range_sleeps) {
    std::atomic<uint64_t> items{0};
    jobs::parallelFor("imbalance", 100000, 1, [&](uint32_t b, uint32_t e) { if (b == 0) sleepMs(300); items += e - b; });
    expect("a range 300 ms long beside instant ones", items == 100000);
}},
CASE(pfor_from_64_foreign_threads) {
    std::atomic<uint64_t> items{0};
    onThreads(64, [&](int) { for (int i = 0; i < 50; ++i) jobs::parallelFor("foreign", 5000, 7, [&](uint32_t b, uint32_t e) { items += e - b; }); });
    expect("64 threads x 50 parallelFors of 5000", items == 64ull * 50 * 5000);
}},
CASE(pfor_from_onmain) {
    std::atomic<uint64_t> items{0};
    for (int i = 0; i < 100; ++i) jobs::onMain([&] { jobs::parallelFor("main", 1000, 1, [&](uint32_t b, uint32_t e) { items += e - b; }); });
    jobs::pumpMain();
    expect("parallelFor inside 100 main-thread callbacks", items == 100000);
}},
// ── run() ──
CASE(run_flood_1m_unwaited) {
    g_count = 0;
    for (int i = 0; i < 1000000; ++i) jobs::run("flood", [] { ++g_count; });
    until([] { return g_count.load() == 1000000; });
    const jobs::Stats s = jobs::stats();
    std::printf("NOTE inline runs (queue full) %llu\n", (unsigned long long)s.inlineRuns);
    expect("a million unwaited jobs each ran once", g_count == 1000000);
}},
CASE(run_flood_from_32_foreign_threads) {
    g_count = 0;
    onThreads(32, [](int) { for (int i = 0; i < 30000; ++i) jobs::run("foreign", [] { ++g_count; }); });
    until([] { return g_count.load() >= 960000; });
    expect("32 threads x 30000 jobs each ran once", g_count == 960000);
}},
CASE(run_self_resubmit_1m) {
    g_count = 0;
    struct Self { static void go() { if (++g_count < 1000000) jobs::run("again", [] { go(); }); } };
    jobs::run("first", [] { Self::go(); });
    until([] { return g_count.load() >= 1000000; });
    expect("a job that resubmits itself a million times", g_count == 1000000);
}},
CASE(run_wait_chain) {
    // Job i waits for job i+1 from inside itself, each wait on the stack of
    // whichever thread helps: 8 MB, a worker's or the main thread's. Under a
    // sanitizer frames are several times larger (kStackScale).
    constexpr int kDepth = 2000 / kStackScale;
    std::function<int(int)> chain = [&](int d) -> int {
        if (d == kDepth) return 0;
        std::atomic<int> got{-1};
        jobs::wait(jobs::run("chain", [&] { got = chain(d + 1) + 1; }));
        return got.load();
    };
    expect("nested run+wait, a job waiting inside each", chain(0) == kDepth);
}},
CASE(worker_stack_2mb) {
    // Two megabytes of stack in a job that can only run on a worker: the main
    // thread spins without helping. A worker's stack is the engine's own (8 MB
    // reserved, core/thread_start.h), not the OS default: 512 KB on macOS and
    // 1 MB on Windows overflowed here, 8 MB on Linux did not. Not scaled for a
    // sanitizer: the fixed size is the point.
    struct Deep {
        static int dive(int d) {
            volatile char frame[1024];
            frame[0] = (char)d;
            frame[1023] = (char)d;
            return d == 0 ? 0 : dive(d - 1) + (frame[1023] == (char)d) - (frame[0] != (char)d);
        }
    };
    std::atomic<int> got{-1};
    std::atomic<bool> onMain{false};
    (void)jobs::run("deep", [&] { onMain = jobs::isMainThread(); got = Deep::dive(2000); });
    while (got.load() < 0) std::this_thread::yield();
    expect("2 MB of recursion on a worker", got == 2000 && !onMain);
}},
CASE(run_huge_captures) {
    g_count = 0;
    std::vector<jobs::JobHandle> hs;
    for (int i = 0; i < 200; ++i) {
        auto big = std::make_unique<std::array<char, 1 << 16>>();
        (*big)[0] = 1;
        std::array<char, 4096> onStack{}; onStack[4095] = 1;
        hs.push_back(jobs::run("big", [onStack, b = std::shared_ptr<std::array<char, 1 << 16>>(std::move(big))] {
            g_count += (uint64_t)(onStack[4095] + (*b)[0]);
        }));
    }
    for (auto& h : hs) jobs::wait(h);
    expect("200 jobs with 4 KB captured by value", g_count == 400);
}},
CASE(run_capture_destructors_submit) {
    g_count = 0;
    // The job a destructor submits can run before that destructor reaches
    // onMain: 10000 counted jobs did not mean 10000 queued callbacks, and the
    // drain missed the last (1 run in 5). So wait for the destructors too;
    // the sleep holds that window open on every run.
    static std::atomic<int> dtors;
    dtors = 0;
    struct Noisy { ~Noisy() { jobs::run("from dtor", [] { ++g_count; }); sleepMs(1); jobs::onMain([] { ++g_count; }); ++dtors; } };
    for (int i = 0; i < 10000; ++i) jobs::run("noisy", [n = std::make_shared<Noisy>()] { (void)n; });
    until([] { return dtors.load() == 10000 && g_count.load() >= 10000; });
    jobs::drainMain(64);
    expect("destructors of 10000 captures each submitted a job and a callback", g_count == 20000);
}},
CASE(run_handles_outlive_pools) {
    std::vector<jobs::JobHandle> hs;
    for (int i = 0; i < 1000; ++i) hs.push_back(jobs::run("kept", [] {}));
    jobs::shutdown();
    for (auto& h : hs) jobs::wait(h);
    std::vector<jobs::JobHandle> copies = hs;
    initPool();
    hs.clear();
    for (auto& h : copies) jobs::wait(h);
    copies.clear();
    expect("handles waited, copied and freed across shutdown and init", true);
}},
CASE(run_priority_storm) {
    std::atomic<int> bg{0}, fr{0};
    for (int i = 0; i < 300000; ++i)
        jobs::run("p", [&, i] { (i % 3 == 2 ? bg : fr)++; }, (jobs::Priority)(i % 3));
    until([&] { return bg + fr == 300000; });
    expect("300000 jobs of three priorities each ran", bg == 100000 && fr == 200000);
}},
// ── The I/O lane ──
CASE(io_flood_200k) {
    g_count = 0;
    for (int i = 0; i < 200000; ++i) jobs::runIo("io", [] { ++g_count; });
    until([] { return g_count.load() >= 200000; });
    expect("200000 I/O jobs each ran once", g_count == 200000);
}},
CASE(io_self_chain_100k) {
    g_count = 0;
    struct Self { static void go() { if (++g_count < 100000) jobs::runIo("chain", [] { go(); }); } };
    jobs::runIo("first", [] { Self::go(); });
    until([] { return g_count.load() >= 100000; });
    expect("an I/O job that queues the next, 100000 times", g_count == 100000);
}},
CASE(io_self_chain_through_shutdown) {
    // The asset loader's shape: each I/O job queues the next. Shut down mid-way.
    g_count = 0;
    struct Self { static void go() { if (++g_count < 200000) jobs::runIo("chain", [] { go(); }); } };
    jobs::runIo("first", [] { Self::go(); });
    until([] { return g_count.load() >= 1000; });
    jobs::shutdown();
    std::printf("NOTE chain at %llu when shutdown returned\n", (unsigned long long)g_count.load());
    expect("a self-chaining I/O job ran to its end through shutdown", g_count == 200000);
    initPool();
}},
CASE(io_jobs_use_the_pool) {
    std::atomic<uint64_t> items{0};
    std::vector<jobs::JobHandle> hs;
    for (int i = 0; i < 64; ++i)
        hs.push_back(jobs::runIo("io.pool", [&] {
            jobs::parallelFor("from io", 1000, 1, [&](uint32_t b, uint32_t e) { items += e - b; });
            jobs::wait(jobs::run("from io", [&] { ++items; }));
        }));
    for (auto& h : hs) jobs::wait(h);
    expect("I/O jobs running parallelFor and run+wait", items == 64ull * 1001);
}},
CASE(io_slow_job_at_shutdown) {
    std::atomic<bool> done{false};
    jobs::runIo("slow", [&] { sleepMs(500); done = true; });
    sleepMs(20);
    jobs::shutdown();
    expect("shutdown waited for an I/O job 500 ms long", done.load());
    initPool();
}},
// ── The main-thread channel ──
CASE(main_onmain_flood_from_threads) {
    std::atomic<uint64_t> n{0};
    onThreads(16, [&](int) { for (int i = 0; i < 50000; ++i) jobs::onMain([&] { ++n; }); });
    while (jobs::pumpMain()) {}
    expect("800000 callbacks from 16 threads each ran once", n == 800000);
}},
CASE(main_onmain_reposts_forever) {
    struct Again { static void go() { ++g_count; jobs::onMain([] { go(); }); } };
    g_count = 0;
    jobs::onMain([] { Again::go(); });
    for (int i = 0; i < 1000; ++i) jobs::pumpMain();
    jobs::drainMain(4);
    expect("a callback re-queueing itself: one per pump, then dropped", g_count == 1004 && !jobs::mainPending());
}},
CASE(main_destructor_chain_left_at_shutdown) {
    auto c = std::make_shared<Chain>(100);
    jobs::onMain([c] {});
    c.reset();
    jobs::shutdown();
    expect("a destructor chain 100 deep is not left queued by shutdown", !jobs::mainPending());
    initPool();
}},
CASE(main_pump_nested_1000) {
    int depth = 0, most = 0;
    std::function<void()> dive = [&] { ++depth; if (depth > most) most = depth; if (depth < 1000) { jobs::onMain(dive); jobs::pumpMain(); } --depth; };
    jobs::onMain(dive);
    jobs::pumpMain();
    expect("pumpMain nested 1000 deep", most == 1000 && depth == 0);
}},
CASE(main_pump_and_drain_off_main) {
    int ran = 0;
    jobs::onMain([&] { ++ran; });
    size_t pumped = 9;
    std::thread([&] { pumped = jobs::pumpMain(); jobs::drainMain(); }).join();
    jobs::wait(jobs::run("drain in job", [] { jobs::drainMain(); }));
    expect("pumpMain and drainMain off the main thread run nothing", pumped == 0 && ran == 0);
    jobs::pumpMain();
    expect("and the main thread's pump still does", ran == 1);
}},
CASE(main_shutdown_inside_callback) {
    int after = 0;
    jobs::onMain([] { jobs::shutdown(); });
    jobs::onMain([&] { ++after; });
    jobs::pumpMain();
    expect("shutdown from a main-thread callback: pool down, the rest of the batch ran", !jobs::initialized() && after == 1);
    initPool();
}},
CASE(main_left_queued_at_exit) {
    auto c = std::make_shared<Chain>(5);
    jobs::onMain([c] {});
    // The host shuts the pool down at the end; this one is queued after that.
    std::thread([c] { jobs::onMain([c] {}); }).detach();
    expect("queued", true);
}},
// ── Starting and stopping ──
CASE(life_churn_with_foreign_load) {
    std::atomic<bool> stop{false};
    std::atomic<uint64_t> sub{0}, ran{0};
    std::vector<std::thread> ts;
    for (int t = 0; t < 6; ++t)
        ts.emplace_back([&] {
            while (!stop) {
                jobs::run("f", [&] { ++ran; }); ++sub;
                jobs::runIo("f.io", [&] { ++ran; }); ++sub;
                jobs::parallelFor("f.for", 100, 1, [](uint32_t, uint32_t) {});
                jobs::onMain([] {});
                (void)jobs::stats(); (void)jobs::workerCount(); (void)engineJobsWorkerCount();
                jobs::frameBegin();
            }
        });
    for (int i = 0; i < 300; ++i) { jobs::shutdown(); jobs::init(1 + i % 5); jobs::pumpMain(); }
    stop = true;
    for (auto& t : ts) t.join();
    until([&] { return ran.load() >= sub.load(); });
    expect("300 restarts under six threads of every call: every job ran once", ran == sub);
}},
CASE(life_shutdown_from_everywhere) {
    jobs::wait(jobs::run("j", [] { jobs::shutdown(); }));
    jobs::wait(jobs::runIo("io", [] { jobs::shutdown(); }));
    std::thread([] { jobs::shutdown(); }).join();
    jobs::parallelFor("p", 100, 1, [](uint32_t, uint32_t) { jobs::shutdown(); });
    expect("shutdown from a job, an I/O job, a thread and a range is refused", jobs::initialized());
}},
CASE(life_init_twice_shutdown_twice) {
    jobs::init(3); jobs::init(7);
    const uint32_t n = jobs::workerCount();
    jobs::shutdown(); jobs::shutdown();
    expect("a second init() and a second shutdown() do nothing", !jobs::initialized());
    std::printf("NOTE workers after init twice: %u\n", n);
    initPool();
}},
CASE(life_init_from_job_and_thread) {
    jobs::wait(jobs::run("init", [] { jobs::init(2); }));
    std::thread([] { jobs::init(2); }).join();
    expect("init() while the pool is up, from a job or a thread, does nothing", jobs::initialized());
}},
CASE(life_many_workers) {
    jobs::shutdown();
    jobs::init(512);
    std::atomic<uint64_t> items{0};
    jobs::parallelFor("wide", 1u << 20, 1, [&](uint32_t b, uint32_t e) { items += e - b; });
    expect("512 workers", items == (1u << 20) && jobs::workerCount() == 513);
    jobs::shutdown();
    initPool();
}},
CASE(life_spin_extremes) {
    for (int spin : {-1000000, 0, 1, INT_MAX}) {
        jobs::shutdown();
        jobs::init(4, spin);
        std::atomic<uint64_t> items{0};
        jobs::parallelFor("spin", 100000, 1, [&](uint32_t b, uint32_t e) { items += e - b; });
        if (items != 100000) { expect("a spin setting worked", false); return; }
    }
    expect("spinMicros of -10^6, 0, 1 and INT_MAX all work", true);
    jobs::shutdown();
    initPool();
}},
CASE(life_no_pool_at_all) {
    jobs::shutdown();
    std::atomic<uint64_t> n{0};
    jobs::wait(jobs::run("none", [&] { ++n; }));
    jobs::wait(jobs::runIo("none", [&] { ++n; }));
    jobs::parallelFor("none", 1000, 1, [&](uint32_t b, uint32_t e) { n += e - b; });
    engineJobsParallelFor("none", 10, 0, [](void* u, uint32_t b, uint32_t e) { *static_cast<std::atomic<uint64_t>*>(u) += e - b; }, &n);
    jobs::frameBegin();
    (void)jobs::stats();
    expect("every call with no pool runs its work on the caller", n == 1012);
    expect("workerCount() with no pool is 1", jobs::workerCount() == 1 && engineJobsWorkerCount() == 1);
    initPool();
}},
// ── The kit API (engine_api.h) ──
CASE(kit_null_and_zero) {
    engineJobsParallelFor(nullptr, 100, 0, nullptr, nullptr);
    engineJobsParallelFor(nullptr, 0, 0, [](void*, uint32_t, uint32_t) { std::abort(); }, nullptr);
    engineJobsOnMain(nullptr, nullptr);
    std::atomic<uint64_t> n{0};
    engineJobsParallelFor(nullptr, 1000, 0, [](void* u, uint32_t b, uint32_t e) { *static_cast<std::atomic<uint64_t>*>(u) += e - b; }, &n);
    expect("null name, grain 0", n == 1000);
}},
CASE(kit_nested_and_from_threads) {
    static std::atomic<uint64_t> n; n = 0;
    onThreads(16, [](int) {
        engineJobsParallelFor("kit.outer", 64, 1, [](void*, uint32_t b, uint32_t e) {
            for (uint32_t i = b; i < e; ++i)
                engineJobsParallelFor("kit.inner", 64, 1, [](void*, uint32_t ib, uint32_t ie) { n += ie - ib; }, nullptr);
        }, nullptr);
    });
    expect("the kit parallelFor nested, from 16 threads", n == 16ull * 64 * 64);
}},
CASE(kit_onmain_from_ranges_and_threads) {
    static std::atomic<uint64_t> n; n = 0;
    engineJobsParallelFor("kit", 10000, 1, [](void*, uint32_t b, uint32_t e) {
        for (uint32_t i = b; i < e; ++i) engineJobsOnMain([](void*) { ++n; }, nullptr);
    }, nullptr);
    onThreads(8, [](int) { for (int i = 0; i < 10000; ++i) engineJobsOnMain([](void*) { ++n; }, nullptr); });
    while (jobs::pumpMain()) {}
    expect("90000 kit callbacks from ranges and threads each ran once", n == 90000);
}},
CASE(kit_onmain_no_pool) {
    jobs::shutdown();
    static std::atomic<int> here, there; here = 0; there = 0;
    const std::thread::id mainId = std::this_thread::get_id();
    static std::thread::id s_main; s_main = mainId;
    engineJobsOnMain([](void*) { ++here; }, nullptr);
    std::thread([] { engineJobsOnMain([](void*) { if (std::this_thread::get_id() == s_main) ++there; }, nullptr); }).join();
    expect("no pool: on main it runs now", here == 1 && there == 0);
    jobs::pumpMain();
    expect("no pool: from a thread it runs at main's pump, on main", there == 1);
    initPool();
}},
CASE(kit_scratch_in_ranges) {
    static std::atomic<int> moved; moved = 0;
    for (int pool = 0; pool < 2; ++pool) {
        if (!pool) jobs::shutdown(); else initPool();
        static void* first; first = nullptr;
        for (int i = 0; i < 1000; ++i)
            engineJobsParallelFor("kit.scratch", 1, 1, [](void*, uint32_t, uint32_t) {
                void* p = jobs::scratchAlloc(4096);
                if (!first) first = p; else if (p != first) ++moved;
            }, nullptr);
    }
    expect("a kit range's scratch is rewound, with and without a pool", moved == 0);
}},
// ── Scratch ──
CASE(scratch_absurd_sizes) {
    std::atomic<int> ok{0};
    jobs::parallelFor("scratch", 8, 1, [&](uint32_t, uint32_t) {
        void* a = jobs::scratchAlloc(0);
        void* b = jobs::scratchAlloc(1u << 30);          // past the arena: spills to the heap
        void* c = jobs::scratchAlloc(64, 1u << 16);      // huge alignment
        void* d = jobs::scratchAlloc(SIZE_MAX / 2);      // impossible
        if (b) std::memset(b, 1, 4096);
        if (c && ((uintptr_t)c & 0xffff) == 0) ++ok;
        (void)a; (void)d;
    });
    std::printf("NOTE aligned 64K allocations %d of 8\n", ok.load());
    expect("absurd scratch sizes did not take the pool down", true);
}},
CASE(scratch_scopes_nested_deep) {
    std::function<void(int)> dive = [&](int d) {
        jobs::ScratchScope s;
        (void)jobs::scratchAlloc(512);
        if (d < 5000 / kStackScale) dive(d + 1);
    };
    jobs::wait(jobs::run("deep", [&] { dive(0); }));
    expect("thousands of nested scratch scopes in a job", true);
}},
// ── Observers ──
CASE(observers_from_everywhere) {
    std::atomic<bool> stop{false};
    std::thread churn([&] { while (!stop) jobs::parallelFor("c", 1000, 1, [](uint32_t, uint32_t) {}); });
    onThreads(32, [](int) { for (int i = 0; i < 20000; ++i) { (void)jobs::stats(); (void)jobs::workerCount(); jobs::frameBegin(); (void)jobs::isMainThread(); (void)jobs::mainPending(); } });
    stop = true; churn.join();
    expect("stats, frameBegin and friends from 32 threads", true);
}},
// ── Wild: misuse nothing survives ──
CASE(wild_job_waits_for_itself) {
    static jobs::JobHandle self;
    std::atomic<bool> go{false};
    self = jobs::run("self", [&] { while (!go) {} jobs::wait(self); });
    go = true;
    jobs::wait(self);
}},
CASE(wild_run_throws) { jobs::wait(jobs::run("throws", [] { throw std::runtime_error("from a job"); })); }},
CASE(wild_io_throws) { jobs::wait(jobs::runIo("throws", [] { throw std::runtime_error("from an I/O job"); })); }},
CASE(wild_exit_inside_job) { jobs::wait(jobs::run("exit", [] { std::exit(0); })); }},
CASE(wild_job_waits_for_main) {
    std::atomic<bool> mainRan{false};
    jobs::run("waits for main", [&] { jobs::onMain([&] { mainRan = true; }); while (!mainRan) std::this_thread::yield(); });
    sleepMs(50);
    jobs::shutdown();   // never pumps: the job never finishes
}},
};

} // namespace

int main(int argc, char** argv) {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    if (argc > 1 && std::string(argv[1]) == "--list") { for (const Case& c : kCases) std::printf("%s\n", c.name); return 0; }
    const Case* run = nullptr;
    for (const Case& c : kCases) if (argc > 1 && std::string(argv[1]) == c.name) run = &c;
    if (!run) { std::fprintf(stderr, "usage: jobs_torture_host --list | <case>\n"); return 2; }

    initPool();
    int before = 0;
    for (int i = 0; i < 10; ++i) before += witnessFrame();
    std::printf("HOST witness before %d\n", before);
    run->run();
    std::printf("HOST case done\n");
    int after = 0;
    for (int i = 0; i < 60; ++i) after += witnessFrame();
    std::printf("HOST witness after %d\n", after);
    jobs::shutdown();
    std::printf("HOST destroyed: pool %s\n", jobs::initialized() ? "STILL UP" : "down");
    std::printf("HOST clean exit %d %d\n", g_ok, g_refused);
    return 0;
}
