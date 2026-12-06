// eng_cpp_exceptions_test — eng.hpp in a kit built WITH exceptions.
//
// eng_cpp_test builds without exceptions, as a game may. A kit may also keep
// them (MSVC's default, /EHsc), and then an exception thrown by its own code
// inside Query::each unwinds through the wrapper: plain C++, no C boundary
// crossed. The wrapper must still end the C iteration it began, or the world
// believes it is iterating forever: a clone is refused, the query cannot be
// destroyed, structural changes wait for an end that never comes.
//
// And one that leaves a system or a kit's own class must not end the program
// (BUG-0137): the system is stopped, the kit's call has failed. Each is a case,
// run alone with its name as the argument.
#include <eng/eng.hpp>

#include <cstdio>
#include <cstring>
#include <stdexcept>

static int g_failures = 0;
#define CHECK(c, ...) do { if (!(c)) { std::printf("  FAIL  " __VA_ARGS__); std::printf("  (line %d: %s)\n", __LINE__, engGetLastErrorMessage()); ++g_failures; } \
                           else { std::printf("  ok    " __VA_ARGS__); std::printf("\n"); } } while (0)

struct Score { int value = 0; };
ENG_COMPONENT(Score, "exctest.Score", eng::field("value", &Score::value))

static const char* g_only = nullptr;
static bool wanted(const char* name) {
    if (g_only && std::strcmp(g_only, name)) return false;
    std::printf("-- %s\n", name);
    return true;
}

// A kit that throws where it is told to.
static const char* g_throwAt = "";
static void maybeThrow(const char* here) { if (!std::strcmp(g_throwAt, here)) throw std::runtime_error("a kit's bug"); }
struct ThrowingKit {
    ThrowingKit() { maybeThrow("kit_make"); }
    eng::Result<void> start(eng::World) { maybeThrow("kit_start"); return {}; }
    void stop(eng::World) { maybeThrow("kit_stop"); }
};

// The system that throws is stopped after its first call; a good one, and the
// world, go on.
template <class Make>
static void systemCase(const char* name, Make make) {
    if (!wanted(name)) return;
    auto engine = eng::Engine::create({"eng_cpp_exceptions_test"});
    auto owned = eng::OwnedWorld::create(*engine);
    eng::World w = **owned;
    auto score = w.component<Score>();
    auto e = w.createEntity("player");
    e->add(*score);
    int calls = 0, good = 0, ok = 0;
    {
        eng::Query<eng::Write<Score>> q(w, *score);
        eng::SystemOptions bad, fine;
        bad.name = "exctest.bad"; fine.name = "exctest.good";
        eng::System b = make(w, q, bad, calls);
        eng::System g = eng::System::every(w, fine, [&](const eng::Step&) { ++good; });
        CHECK(b && g, "both systems are made");
        for (int i = 0; i < 10; ++i) ok += engine->step(1.0 / 60).ok();
        EngEntity copy = 0;
        CHECK(engCloneEntity(w.get(), e->id(), nullptr, &copy) == ENG_OK, "a clone works after it");
    }
    CHECK(calls == 1, "the system that threw ran once, and was stopped (%d)", calls);
    CHECK(ok == 10 && good == 10, "every step works, the good system in each (%d, %d)", ok, good);
}

static void kitCase(const char* name, EngResult engineWant, EngResult worldWant) {
    if (!wanted(name)) return;
    g_throwAt = name;
    const EngModuleDesc* modules[] = {eng::module<ThrowingKit>("throwing", "1.0")};
    EngEngineDesc d = ENG_INIT(EngEngineDesc);
    d.api_version = ENG_API_VERSION;
    d.modules = modules; d.module_count = 1;
    EngEngine* e = nullptr;
    EngResult r = engCreateEngine(&d, &e);
    CHECK((r == ENG_OK) == (engineWant == ENG_OK), "the engine: %d", r);
    if (e) {
        EngWorld* w = nullptr;
        r = engCreateWorld(e, nullptr, &w);
        CHECK((r == ENG_OK) == (worldWant == ENG_OK), "the world: %d", r);
        CHECK(engStepWithDelta(e, 1.0 / 60, nullptr) == ENG_OK, "the engine still steps");
        if (w) engDestroyWorld(w);
        engDestroyEngine(e);
        CHECK(engStepWithDelta(e, 1.0 / 60, nullptr) == ENG_ERROR_STALE_HANDLE, "and ends");
    }
    g_throwAt = "";
}

// eng::Engine::run (WO-124): the frame is a lambda, called until it quits; one
// that throws is logged, ends the run, and the run says so.
static void runCase() {
    if (!wanted("engine_run")) return;
    {
        auto engine = eng::Engine::create({"eng_cpp_exceptions_test run", nullptr, ENG_PACING_HOST});
        int frames = 0;
        const eng::Result<void> r = engine->run([&](eng::Engine& e) {
            if (++frames == 3) e.requestQuit();
        });
        CHECK(r.ok() && frames == 3 && !engine->running(), "run: three frames, then the quit the frame asked for (%d)", frames);
    }
    {   // A named lambda: Fn is then a reference, which run once could not take.
        auto engine = eng::Engine::create({"eng_cpp_exceptions_test named", nullptr, ENG_PACING_HOST});
        int frames = 0;
        auto frame = [&](eng::Engine& e) { if (++frames == 2) e.requestQuit(); };
        const eng::Result<void> r = engine->run(frame);
        CHECK(r.ok() && frames == 2, "run takes a named lambda too (%d frames)", frames);
    }
    {
        auto engine = eng::Engine::create({"eng_cpp_exceptions_test throw", nullptr, ENG_PACING_HOST});
        int frames = 0;
        const eng::Result<void> r = engine->run([&](eng::Engine&) {
            if (++frames == 2) throw std::runtime_error("a game's bug");
        });
        CHECK(!r.ok() && r.code() == ENG_ERROR_INTERNAL && frames == 2 && !engine->running(),
              "a frame that throws ends the run, which returns the error (%d frames)", frames);
    }
}

int main(int argc, char** argv) {
    if (argc > 1) g_only = argv[1];
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    std::printf("eng_cpp_exceptions_test: a kit's exception through eng.hpp\n");
    auto engine = eng::Engine::create({"eng_cpp_exceptions_test"});
    auto owned = eng::OwnedWorld::create(*engine);
    CHECK(engine.ok() && owned.ok(), "an engine and a world");
    eng::World w = **owned;
    auto score = w.component<Score>();
    CHECK(score.ok(), "a component");
    auto e = w.createEntity("player");
    CHECK(e.ok() && e->add(*score).ok(), "an entity with it");

    {
        eng::Query<eng::Write<Score>> q(w, *score);
        bool caught = false;
        try {
            q.each([&](auto&) { throw std::runtime_error("a kit's bug"); });
        } catch (const std::runtime_error&) {
            caught = true;
        }
        CHECK(caught, "the exception reaches the kit's handler");
        EngEntity copy = 0;
        CHECK(engCloneEntity(w.get(), e->id(), nullptr, &copy) == ENG_OK,
              "and the iteration it was in has ended: a clone works");
        uint32_t rows = 0;
        q.each([&](auto& b) { rows += b.count(); });
        CHECK(rows == 2, "the query iterates again: %u rows", rows);
    }

    owned->reset();   // one world to an engine: end it before the cases
    engine->reset();
    systemCase("system_over", [](eng::World w, eng::Query<eng::Write<Score>>& q, const eng::SystemOptions& o, int& calls) {
        return eng::System::over(w, q, o, [&calls](const eng::Step&, auto&) { ++calls; throw std::runtime_error("a kit's bug"); });
    });
    systemCase("system_every", [](eng::World w, eng::Query<eng::Write<Score>>&, const eng::SystemOptions& o, int& calls) {
        return eng::System::every(w, o, [&calls](const eng::Step&) { ++calls; throw std::runtime_error("a kit's bug"); });
    });
    systemCase("system_throws_an_int", [](eng::World w, eng::Query<eng::Write<Score>>&, const eng::SystemOptions& o, int& calls) {
        return eng::System::every(w, o, [&calls](const eng::Step&) { ++calls; throw 7; });
    });
    systemCase("system_throws_inside_each", [](eng::World w, eng::Query<eng::Write<Score>>& q, const eng::SystemOptions& o, int& calls) {
        return eng::System::every(w, o, [&calls, &q](const eng::Step&) { ++calls; q.each([](auto&) { throw std::runtime_error("inside"); }); });
    });
    runCase();
    kitCase("kit_make", ENG_ERROR_INTERNAL, ENG_OK);
    kitCase("kit_start", ENG_OK, ENG_ERROR_INTERNAL);
    kitCase("kit_stop", ENG_OK, ENG_OK);

    std::printf(g_failures ? "\nFAILED: %d\n" : "\nall passed\n", g_failures);
    return g_failures ? 1 : 0;
}
