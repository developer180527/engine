// eng_cpp_exceptions_test — eng.hpp in a kit built WITH exceptions.
//
// eng_cpp_test builds without exceptions, as a game may. A kit may also keep
// them (MSVC's default, /EHsc), and then an exception thrown by its own code
// inside Query::each unwinds through the wrapper: plain C++, no C boundary
// crossed. The wrapper must still end the C iteration it began, or the world
// believes it is iterating forever: a clone is refused, the query cannot be
// destroyed, structural changes wait for an end that never comes.
#include <eng/eng.hpp>

#include <cstdio>
#include <stdexcept>

static int g_failures = 0;
#define CHECK(c, ...) do { if (!(c)) { std::printf("  FAIL  " __VA_ARGS__); std::printf("  (line %d: %s)\n", __LINE__, engGetLastErrorMessage()); ++g_failures; } \
                           else { std::printf("  ok    " __VA_ARGS__); std::printf("\n"); } } while (0)

struct Score { int value = 0; };
ENG_COMPONENT(Score, "exctest.Score", eng::field("value", &Score::value))

int main() {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    std::printf("eng_cpp_exceptions_test: a kit's exception through eng.hpp\n");
    auto engine = eng::Engine::create("eng_cpp_exceptions_test");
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

    std::printf(g_failures ? "\nFAILED: %d\n" : "\nall passed\n", g_failures);
    return g_failures ? 1 : 0;
}
