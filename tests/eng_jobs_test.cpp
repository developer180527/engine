// ── eng_jobs_test — the C API's three job calls (engGetWorkerCount,
// engParallelFor, engRunOnMain), with no pool and with the engine's ──────────
//
// The same three calls as the kit ABI's EngineApiJobsV1, so the promises are
// the same: at least one worker; every item of a parallelFor exactly once, the
// calling thread helping; a main-thread callback on the main thread, at once
// only there and only with no pool, otherwise at the next frame.
#include <eng/engine.h>

#include <atomic>
#include <cstdio>
#include <memory>
#include <thread>
#include <vector>

static int g_failures = 0;
#define CHECK(c, ...) do { if(!(c)){std::printf("  FAIL  " __VA_ARGS__);std::printf("\n");++g_failures;} \
                           else {std::printf("  ok    " __VA_ARGS__);std::printf("\n");} } while(0)

namespace {

struct Cover {
    std::vector<std::atomic<int>> hits;
    std::atomic<uint32_t> calls{0};
    explicit Cover(uint32_t n) : hits(n) {}
    static void fn(void* user, uint32_t b, uint32_t e) {
        auto* c = static_cast<Cover*>(user);
        c->calls.fetch_add(1);
        for (uint32_t i = b; i < e; ++i) c->hits[i].fetch_add(1);
    }
    bool once() const {
        for (const auto& h : hits)
            if (h.load() != 1) return false;
        return true;
    }
};

struct OnMain {
    std::atomic<int> ran{0};
    std::thread::id where;
    static void fn(void* user) {
        auto* m = static_cast<OnMain*>(user);
        m->where = std::this_thread::get_id();
        m->ran.fetch_add(1);
    }
};

void coverage(const char* when, uint32_t count, uint32_t grain) {
    auto c = std::make_unique<Cover>(count);
    const EngResult r = engParallelFor(count, grain, &Cover::fn, c.get());
    CHECK(r == ENG_OK && c->once(), "%s: engParallelFor(%u, grain %u) covers each item once", when, count, grain);
}

}  // namespace

int main() {
    const std::thread::id mainId = std::this_thread::get_id();

    // ── No engine, so no pool: the caller does it all ──
    CHECK(engGetWorkerCount() >= 1, "no pool: engGetWorkerCount is at least 1 (%u)", engGetWorkerCount());
    CHECK(engParallelFor(10, 1, nullptr, nullptr) == ENG_ERROR_INVALID_ARGUMENT, "NULL fn is refused");
    CHECK(engRunOnMain(nullptr, nullptr) == ENG_ERROR_INVALID_ARGUMENT, "NULL main-thread fn is refused");
    {
        Cover c(1);
        CHECK(engParallelFor(0, 0, &Cover::fn, &c) == ENG_OK && c.calls == 0, "count 0 calls nothing");
    }
    coverage("no pool", 1000, 7);
    {
        OnMain m;
        CHECK(engRunOnMain(&OnMain::fn, &m) == ENG_OK && m.ran == 1 && m.where == mainId,
              "no pool, on the main thread: engRunOnMain runs at once");
    }

    // ── A headless engine, so the pool is up ──
    EngEngineDesc d = ENG_INIT(EngEngineDesc);
    d.api_version = ENG_API_VERSION;
    d.app_name = "eng_jobs_test";
    EngEngine* engine = nullptr;
    CHECK(engCreateEngine(&d, &engine) == ENG_OK && engine, "a headless engine");
    if (!engine) return 1;
    CHECK(engStepWithDelta(engine, 1.0 / 60.0, nullptr) == ENG_OK, "its first step starts it");
    CHECK(engGetWorkerCount() >= 1, "with the pool: engGetWorkerCount %u", engGetWorkerCount());
    coverage("pool", 100000, 0);
    coverage("pool", 4097, 1);
    {
        // From many threads at once, the main one among them.
        std::vector<std::thread> ts;
        std::atomic<int> good{0};
        for (int t = 0; t < 4; ++t)
            ts.emplace_back([&] {
                auto c = std::make_unique<Cover>(5000);
                if (engParallelFor(5000, 3, &Cover::fn, c.get()) == ENG_OK && c->once()) good.fetch_add(1);
            });
        for (auto& t : ts) t.join();
        CHECK(good == 4, "four other threads' parallelFors, each item once");
    }
    {
        OnMain fromMain;
        CHECK(engRunOnMain(&OnMain::fn, &fromMain) == ENG_OK && fromMain.ran == 0,
              "with the pool, even from the main thread, it waits for the frame");
        OnMain fromOther;
        std::thread([&] { (void)engRunOnMain(&OnMain::fn, &fromOther); }).join();
        CHECK(fromOther.ran == 0, "from another thread it has not run yet");
        CHECK(engStepWithDelta(engine, 1.0 / 60.0, nullptr) == ENG_OK, "a frame");
        CHECK(fromMain.ran == 1 && fromMain.where == mainId, "the main thread's ran once, on the main thread");
        CHECK(fromOther.ran == 1 && fromOther.where == mainId, "the other thread's ran once, on the main thread");
    }
    CHECK(engDestroyEngine(engine) == ENG_OK, "destroyed");

    std::printf(g_failures ? "eng_jobs_test: %d FAILURE(S)\n" : "eng_jobs_test: ALL PASS\n", g_failures);
    return g_failures ? 1 : 0;
}
