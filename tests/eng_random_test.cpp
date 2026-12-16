// eng_random_test — the simulation's random numbers through the C API (WO-143).
//
// They come from the session's seed and a stream's name: the same seed draws
// the same numbers, streams do not move each other, and a range is even.
#include <eng/engine.h>
#include "capi/eng_internal.h"
#include "components/sim_random.h"
#include "runtime/runtime.h"
#include "runtime/sim_hash.h"

#include <cstdint>
#include <cstdio>
#include <vector>

static int g_failures = 0;
#define CHECK(c, ...) do { const bool ok_ = (c); std::printf(ok_ ? "  ok    " : "  FAIL  "); std::printf(__VA_ARGS__); \
                           std::printf("\n"); if (!ok_) ++g_failures; } while (0)

static std::vector<int64_t> draws(EngWorld* w, const char* stream, int n) {
    std::vector<int64_t> v;
    for (int i = 0; i < n; ++i) {
        int64_t x = 0;
        if (engRandomInteger(w, stream, INT64_MIN, INT64_MAX, &x) == ENG_OK) v.push_back(x);
    }
    return v;
}

int main() {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    std::printf("eng_random_test\n");
    EngEngineDesc ed = ENG_INIT(EngEngineDesc);
    ed.api_version = ENG_API_VERSION;
    ed.app_name = "eng_random_test";
    EngEngine* engine = nullptr;
    EngWorld* world = nullptr;
    CHECK(engCreateEngine(&ed, &engine) == ENG_OK && engCreateWorld(engine, nullptr, &world) == ENG_OK,
          "an engine and its world");
    EngineRuntime* rt = engInternalRuntime(engine);
    const auto replay = [&](uint64_t seed) {
        rt->stopSimulation();
        rt->setSimSeed(seed);
        rt->startSimulation();
    };

    replay(42);
    const uint64_t before = simhash::hashWorld(rt->simWorld());
    const auto loot = draws(world, "loot", 50), spawns = draws(world, "spawns", 50), none = draws(world, nullptr, 50);
    CHECK(loot.size() == 50 && loot != spawns && loot != none && spawns != none, "each stream has numbers of its own");
    CHECK(simhash::hashWorld(rt->simWorld()) != before, "a draw is in the world's hash: what comes next has changed");
    replay(42);
    const auto spawnsAlone = draws(world, "spawns", 50);
    CHECK(spawnsAlone == spawns, "the same seed draws the same, whatever the other streams drew");
    CHECK(draws(world, "", 50) == none, "NULL and \"\" name one stream");
    replay(43);
    CHECK(draws(world, "loot", 50) != loot, "another seed draws others");
    // Written down: these may not change, or every take that drew does.
    SimRandom r{42, {}};
    const int64_t first = r.range("loot", 0, 999999), second = r.range("loot", 0, 999999);
    CHECK(first == 90984 && second == 969774, "seed 42's \"loot\" starts %lld, %lld", (long long)first, (long long)second);

    int64_t v = 7;
    int hits[6] = {};
    bool inside = true;
    for (int i = 0; i < 60000; ++i) {
        engRandomInteger(world, "die", 1, 6, &v);
        if (v < 1 || v > 6) { inside = false; break; }
        ++hits[v - 1];
    }
    bool even = true;
    for (const int h : hits) even = even && h > 9500 && h < 10500;
    CHECK(inside && even, "a die falls 1 to 6, each near 10000 times of 60000 (%d %d %d %d %d %d)",
          hits[0], hits[1], hits[2], hits[3], hits[4], hits[5]);
    CHECK(engRandomInteger(world, "one", -5, -5, &v) == ENG_OK && v == -5, "a range of one number");
    bool wide = true;
    for (int i = 0; i < 1000; ++i)
        wide = wide && engRandomInteger(world, "wide", -2, INT64_MAX, &v) == ENG_OK && v >= -2;
    CHECK(wide, "a range over half of all integers stays in it");
    float f = 0, lo = 1, hi = 0;
    for (int i = 0; i < 100000; ++i) { engRandomFloat(world, "f", &f); lo = f < lo ? f : lo; hi = f > hi ? f : hi; }
    CHECK(lo >= 0.0f && lo < 0.001f && hi < 1.0f && hi > 0.999f, "a float is 0 or more and under 1 (%g to %.7g)",
          (double)lo, (double)hi);

    CHECK(engRandomInteger(world, "x", 2, 1, &v) == ENG_ERROR_INVALID_ARGUMENT && v == 0, "low above high is refused: %s",
          engGetLastErrorMessage());
    CHECK(engRandomInteger(world, "x", 0, 1, nullptr) == ENG_ERROR_INVALID_ARGUMENT &&
          engRandomFloat(world, "x", nullptr) == ENG_ERROR_INVALID_ARGUMENT, "no out is refused");
    rt->stopSimulation();
    CHECK(engRandomFloat(world, "x", &f) == ENG_ERROR_UNSUPPORTED && f == 0, "with no simulation there is no seed: %s",
          engGetLastErrorMessage());
    engDestroyWorld(world);
    engDestroyEngine(engine);
    std::printf(g_failures ? "\nFAILED: %d\n" : "\nall passed\n", g_failures);
    return g_failures ? 1 : 0;
}
