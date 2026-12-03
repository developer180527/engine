// eng_api_misuse_test — C API calls that used to crash are refused instead.
//
// Found by an adversarial pass over the C API under ASan+UBSan (2026-12-03,
// BUG-0116). Each case below crashed or was accepted silently before:
//   1. fixed_step_seconds NaN was accepted (NaN fails every comparison)
//   2. engStepWithDelta from inside a system recursed until the stack overflowed
//   3. a step with a query iteration open aborted in flecs ("cannot call
//      progress while world is deferred")
//   4. engDestroyEngine with an iteration open aborted in flecs ("call
//      defer_end before destroying world")
//   5. engDestroyEngine from inside engRun's frame callback: engRun read the
//      freed engine (heap-use-after-free)
//   6. a component of 2 GiB registered, then aborted flecs, whose sizes are
//      int32 ("illegal conversion ... to int32_t")
// Headless; no display needed.
#include <eng/engine.h>
#include <eng/eng_world.h>

#include <cmath>
#include <cstdio>
#include <limits>

static int g_bad = 0;
#define CHECK(c, ...) do { std::printf((c) ? "  ok    " : "  FAIL  "); std::printf(__VA_ARGS__); \
                           std::printf("\n"); if (!(c)) ++g_bad; } while (0)

static EngEngine* mkEngine() {
    EngEngineDesc d = ENG_INIT(EngEngineDesc);
    d.api_version = ENG_API_VERSION; d.app_name = "eng_api_misuse_test"; d.pacing = ENG_PACING_HOST;
    EngEngine* e = nullptr;
    return engCreateEngine(&d, &e) == ENG_OK ? e : nullptr;
}
static EngWorld* mkWorld(EngEngine* e) {
    EngWorldDesc wd = ENG_INIT(EngWorldDesc);
    EngWorld* w = nullptr;
    return engCreateWorld(e, &wd, &w) == ENG_OK ? w : nullptr;
}
static EngComponent mkComp(EngWorld* w) {
    static EngFieldDesc f[] = {{"x", ENG_FIELD_F32, 0, 0, 0}};
    EngComponentDesc c = ENG_INIT(EngComponentDesc);
    c.name = "misuse.X"; c.size = 4; c.align = 4; c.fields = f; c.field_count = 1;
    EngComponent id = 0;
    engRegisterComponent(w, &c, &id);
    return id;
}
static EngQueryIter* openIteration(EngWorld* w, EngComponent c) {
    EngQueryTerm t[] = {{c, ENG_ACCESS_READ, {0, 0}}};
    EngQueryDesc qd = ENG_INIT(EngQueryDesc); qd.term_count = 1; qd.terms = t;
    EngQuery q = 0; engCreateQuery(w, &qd, &q);
    EngQueryIter* it = nullptr; engQueryBegin(w, q, &it);
    return it;
}

static EngEngine* g_engine = nullptr;
static EngResult g_inner = ENG_OK;
static int g_runs = 0;

int main() {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    std::printf("eng_api_misuse_test\n");

    {   // 1. NaN fixed step
        EngEngine* e = mkEngine();
        EngWorldDesc wd = ENG_INIT(EngWorldDesc);
        wd.fixed_step_seconds = std::numeric_limits<double>::quiet_NaN();
        EngWorld* w = nullptr;
        const EngResult r = engCreateWorld(e, &wd, &w);
        CHECK(r < 0 && !w, "fixed_step_seconds NaN is refused (%d)", r);
        if (w) engDestroyWorld(w);
        engDestroyEngine(e);
    }
    {   // 2. a step from inside a system
        g_engine = mkEngine(); EngWorld* w = mkWorld(g_engine);
        EngSystemDesc sd = ENG_INIT(EngSystemDesc);
        sd.name = "misuse.reenter"; sd.phase = ENG_PHASE_UPDATE;
        sd.fn = [](const EngSystemContext*, const EngQueryBatch*) {
            if (g_runs++ == 0) g_inner = engStepWithDelta(g_engine, 1.0 / 60, nullptr);
        };
        EngSystem s = 0; engCreateSystem(w, &sd, &s);
        const EngResult outer = engStepWithDelta(g_engine, 1.0 / 60, nullptr);
        CHECK(outer == ENG_OK && g_inner == ENG_ERROR_REFUSED,
              "engStepWithDelta from inside a system is refused (inner %d, outer %d)", g_inner, outer);
        engDestroyEngine(g_engine);
    }
    {   // 3. a step with an iteration open, then 4. destroying the engine with it open
        EngEngine* e = mkEngine(); EngWorld* w = mkWorld(e);
        EngQueryIter* it = openIteration(w, mkComp(w));
        CHECK(it != nullptr, "an iteration is open");
        EngResult r = engStepWithDelta(e, 1.0 / 60, nullptr);
        CHECK(r == ENG_ERROR_REFUSED, "a step with an iteration open is refused (%d)", r);
        r = engStep(e, nullptr);
        CHECK(r == ENG_ERROR_REFUSED, "engStep too (%d)", r);
        engDestroyEngine(e);
        CHECK(engIsRunning(e) == ENG_TRUE, "engDestroyEngine with an iteration open is refused: the engine is still there");
        engQueryEnd(it);
        CHECK(engStepWithDelta(e, 1.0 / 60, nullptr) == ENG_OK, "after engQueryEnd the engine steps again");
        engDestroyEngine(e);
    }
    {   // 5. engDestroyEngine inside engRun's callback
        EngEngine* e = mkEngine();
        g_runs = 0;
        const EngResult r = engRun(e, [](void*, EngEngine* en) {
            engDestroyEngine(en);                 // refused: engRun is using it
            if (++g_runs == 2) engRequestQuit(en);
        }, nullptr);
        CHECK(r == ENG_OK && g_runs == 2, "engDestroyEngine inside engRun is refused; the run goes on (%d frames)", g_runs);
        engDestroyEngine(e);
    }
    {   // 6. very large components
        EngEngine* e = mkEngine(); EngWorld* w = mkWorld(e);
        const uint32_t sizes[] = {0x80000000u, 0xFFFFFFF0u, (16u << 20) + 16};
        for (uint32_t size : sizes) {
            EngComponentDesc c = ENG_INIT(EngComponentDesc);
            c.name = "misuse.Huge"; c.size = size; c.align = 16;
            EngComponent id = 0;
            const EngResult r = engRegisterComponent(w, &c, &id);
            CHECK(r == ENG_ERROR_INVALID_ARGUMENT && id == 0, "a %u-byte component is refused (%d)", size, r);
        }
        EngComponentDesc c = ENG_INIT(EngComponentDesc);
        c.name = "misuse.Big"; c.size = 16u << 20; c.align = 16;
        EngComponent id = 0;
        CHECK(engRegisterComponent(w, &c, &id) == ENG_OK, "16 MiB, the limit, is accepted");
        engDestroyEngine(e);
    }
    std::printf(g_bad ? "FAILED (%d)\n" : "PASSED (%d failures)\n", g_bad);
    return g_bad ? 1 : 0;
}
