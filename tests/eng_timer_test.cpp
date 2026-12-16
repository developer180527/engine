// eng_timer_test — timers through the C API (WO-110).
//
// A timer counts simulation time, which is fixed-step: it fires on the same
// step on every machine, and not while the simulation is paused. It is asked,
// not called back, and costs nothing between asks.
#include <eng/engine.h>
#include "components/timers.h"

#include <cmath>
#include <cstdio>

static int g_failures = 0;
#define CHECK(c, ...) do { const bool ok_ = (c); std::printf(ok_ ? "  ok    " : "  FAIL  "); std::printf(__VA_ARGS__); \
                           std::printf("\n"); if (!ok_) ++g_failures; } while (0)

static constexpr double kDt = 1.0 / 60.0;

static void steps(EngEngine* e, int n) {
    for (int i = 0; i < n; ++i) engStepWithDelta(e, kDt, nullptr);
}

int main() {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    std::printf("eng_timer_test\n");
    EngEngineDesc ed = ENG_INIT(EngEngineDesc);
    ed.api_version = ENG_API_VERSION;
    ed.app_name = "eng_timer_test";
    EngEngine* engine = nullptr;
    EngWorld* world = nullptr;
    CHECK(engCreateEngine(&ed, &engine) == ENG_OK && engCreateWorld(engine, nullptr, &world) == ENG_OK,
          "an engine and its world");
    steps(engine, 1);

    // 0.5 s is 30 steps of 1/60: the sum of thirty 1/60s is not exactly 0.5.
    EngTimer once = 0, every = 0;
    CHECK(engCreateTimer(world, 0.5, ENG_FALSE, &once) == ENG_OK && once, "a one-shot of 0.5 s");
    CHECK(engCreateTimer(world, 0.25, ENG_TRUE, &every) == ENG_OK && every && every != once, "a repeating one of 0.25 s");
    uint32_t fires = 99;
    CHECK(engTakeTimerFires(world, once, &fires) == ENG_OK && fires == 0, "not yet fired (%u)", fires);
    steps(engine, 29);
    engTakeTimerFires(world, once, &fires);
    CHECK(fires == 0, "29 steps in, the one-shot has not fired (%u)", fires);
    steps(engine, 1);
    double left = -1;
    CHECK(engGetTimerRemaining(world, once, &left) == ENG_OK && left == 0, "a fired one-shot has 0 s left (%g)", left);
    engTakeTimerFires(world, once, &fires);
    CHECK(fires == 1, "on the 30th step it has, exactly then (%u)", fires);
    CHECK(engTakeTimerFires(world, once, &fires) == ENG_ERROR_STALE_HANDLE,
          "and it is said once: its fire taken, it is reclaimed (%s)", engGetLastErrorMessage());

    engTakeTimerFires(world, every, &fires);
    CHECK(fires == 2, "the repeating one fired twice in 0.5 s, both said at one ask (%u)", fires);
    steps(engine, 5);
    CHECK(engGetTimerRemaining(world, every, &left) == ENG_OK && std::fabs(left - 10 * kDt) < 1e-6,
          "and has 10 steps left (%g s)", left);

    // Paused, the simulation's time stands still, and so do its timers.
    engSetSimulationPaused(world, ENG_TRUE);
    steps(engine, 120);
    engTakeTimerFires(world, every, &fires);
    CHECK(fires == 0, "paused for 2 s of frames, it does not fire (%u)", fires);
    engSetSimulationPaused(world, ENG_FALSE);
    steps(engine, 10);
    engTakeTimerFires(world, every, &fires);
    CHECK(fires == 1, "running again, it fires on time (%u)", fires);

    // Refusals, by name.
    EngTimer bad = 7;
    CHECK(engCreateTimer(world, -1, ENG_FALSE, &bad) == ENG_ERROR_INVALID_ARGUMENT && bad == 0,
          "a negative time is refused: %s", engGetLastErrorMessage());
    CHECK(engCreateTimer(world, NAN, ENG_FALSE, &bad) == ENG_ERROR_INVALID_ARGUMENT, "NaN is refused");
    CHECK(engCreateTimer(world, 0, ENG_TRUE, &bad) == ENG_ERROR_INVALID_ARGUMENT,
          "a repeating timer of 0 s is refused: %s", engGetLastErrorMessage());
    CHECK(engCreateTimer(world, 1e-300, ENG_TRUE, &bad) == ENG_ERROR_INVALID_ARGUMENT && bad == 0,
          "a repeating timer under a millisecond is refused (its count would outgrow its integer)");
    CHECK(engCreateTimer(world, 0, ENG_FALSE, &bad) == ENG_OK, "a one-shot of 0 s is allowed");
    engTakeTimerFires(world, bad, &fires);
    CHECK(fires == 1, "and fires at once (%u)", fires);
    CHECK(engTakeTimerFires(world, every, nullptr) == ENG_ERROR_INVALID_ARGUMENT, "no out is refused");
    CHECK(engDestroyTimer(world, every) == ENG_OK, "destroyed");
    CHECK(engTakeTimerFires(world, every, &fires) == ENG_ERROR_STALE_HANDLE, "then stale: %s", engGetLastErrorMessage());
    CHECK(engDestroyTimer(world, every) == ENG_ERROR_STALE_HANDLE, "and not destroyed twice");
    CHECK(engTakeTimerFires(world, 123456, &fires) == ENG_ERROR_STALE_HANDLE, "one never made is refused");

    engDestroyWorld(world);
    engDestroyEngine(engine);

    // The table itself: owners, reclaiming, ids.
    {
        Timers t(1);
        int kitA = 0, kitB = 0;
        const uint32_t a = t.create(&kitA, 0.0, 1.0, true), b = t.create(&kitB, 0.0, 1.0, true),
                       s = t.create(nullptr, 0.0, 1.0, false);
        uint32_t n = 0;
        double r = 0;
        CHECK(a && b && s && a != b && b != s, "three timers, three ids");
        CHECK(!t.take(&kitB, a, 2.0, &n) && !t.remaining(&kitB, a, 2.0, &r) && !t.destroy(&kitB, a),
              "another owner's timer is not one of yours");
        CHECK(!t.take(nullptr, a, 2.0, &n), "nor a script's, of a kit's");
        CHECK(t.take(&kitA, a, 2.0, &n) && n == 2, "its owner's it is (%u)", n);
        CHECK(t.dropOwned(&kitA) == 1 && !t.take(&kitA, a, 3.0, &n) && t.take(&kitB, b, 3.0, &n),
              "an owner stopping takes its timers, and only its");
        CHECK(t.take(nullptr, s, 0.5, &n) && n == 0 && t.live.size() == 2, "a one-shot not yet fired stays");
        CHECK(t.take(nullptr, s, 1.0, &n) && n == 1 && t.live.size() == 1, "taken fired, it is reclaimed");
        // A game making a one-shot per event and taking each: the table stays small.
        for (int i = 0; i < 10000; ++i) {
            const uint32_t id = t.create(nullptr, (double)i, 0.0, false);
            t.take(nullptr, id, (double)i, &n);
        }
        CHECK(t.live.size() == 1, "ten thousand one-shots taken leave nothing behind (%zu)", t.live.size());
        Timers other(2), again(1);   // another Play's world, and a replay of the first
        const uint32_t later = other.create(nullptr, 0.0, 1.0, false);
        CHECK(later != s && !other.take(nullptr, s, 0.0, &n), "another Play's ids are its own; an old handle is stale");
        CHECK(again.create(&kitA, 0.0, 1.0, true) == a && again.create(&kitB, 0.0, 1.0, true) == b,
              "with the same seed they are the same: a replay's script sees the numbers the take's did");
        other.nextId = 0xFFFFFFFFu;
        const uint32_t last = other.create(nullptr, 0.0, 1.0, false);
        CHECK(last == 0xFFFFFFFFu && other.create(nullptr, 0.0, 1.0, false) == 0,
              "the last id is handed out once, then creating is refused, never wrapped");
    }
    std::printf(g_failures ? "\nFAILED: %d\n" : "\nall passed\n", g_failures);
    return g_failures ? 1 : 0;
}
