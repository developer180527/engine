// eng_cpp_lifetime_test — eng.hpp's handles when the engine says no, or when
// the thing a handle names is in use (BUG-0139..0143):
//   1. A system whose function ends its own System: the function was freed
//      while it ran.
//   2. reset() refused by the engine: the wrapper dropped its only handle, and
//      the object lived on with nothing able to end it.
//   3. findComponent with a C++ type of another size: add() read past it.
//   4. A field stated as a type its C++ member does not hold: the engine wrote
//      over the fields beside it.
//   5. ENG_NOT_READY came back as a failure, with the message "no error".
#include <eng/eng.hpp>

#include <cstdio>
#include <cstring>
#include <memory>
#include <string>
#include <thread>

static int g_failures = 0;
#define CHECK(c, ...) do { if (!(c)) { std::printf("  FAIL  " __VA_ARGS__); std::printf("  (line %d: %s)\n", __LINE__, engGetLastErrorMessage()); ++g_failures; } \
                           else { std::printf("  ok    " __VA_ARGS__); std::printf("\n"); } } while (0)

struct Score { int value = 0; };
ENG_COMPONENT(Score, "life.Score", eng::field("value", &Score::value))
struct Big { float v[64] = {}; };
ENG_COMPONENT(Big, "life.Big", eng::field("v", &Big::v, ENG_FIELD_F32))
struct Small { int x = 1; };
struct SameSize { float v[64] = {}; };

struct Overlap { float a = 1, b = 2, c = 3; };
ENG_COMPONENT(Overlap, "life.Overlap", eng::field("a", &Overlap::a, ENG_FIELD_VEC3))
struct IntAsFloat { int32_t a = 1; };
ENG_COMPONENT(IntAsFloat, "life.IntAsFloat", eng::field("a", &IntAsFloat::a, ENG_FIELD_F32))
struct DoublesAsVec2 { double a = 1; };
ENG_COMPONENT(DoublesAsVec2, "life.DoublesAsVec2", eng::field("a", &DoublesAsVec2::a, ENG_FIELD_VEC2))
struct NoSuchType { int32_t a = 1; };
ENG_COMPONENT(NoSuchType, "life.NoSuchType", eng::field("a", &NoSuchType::a, 999u))
struct Right {
    uint64_t target = 0;
    uint32_t on = 0;
    float    p[3] = {};
    EngVec3  path[4] = {};
    char     label[16] = "x";
    uint8_t  pad[4] = {};
};
ENG_COMPONENT(Right, "life.Right", eng::field("target", &Right::target, ENG_FIELD_ENTITY),
              eng::field("on", &Right::on, ENG_FIELD_BOOL32), eng::field("p", &Right::p, ENG_FIELD_VEC3),
              eng::field("path", &Right::path, ENG_FIELD_VEC3), eng::field("label", &Right::label, ENG_FIELD_FIXED_STRING),
              eng::field("pad", &Right::pad, ENG_FIELD_U8))

struct Setup {
    eng::Result<eng::Engine> engine = eng::Engine::create("eng_cpp_lifetime_test");
    eng::Result<eng::OwnedWorld> owned = eng::OwnedWorld::create(*engine);
    eng::World w = **owned;
    eng::Component<Score> score = *w.component<Score>();
    eng::Entity e = *w.createEntity("a");
    Setup() { e.add(score); }
    void step() { engine->step(1.0 / 60.0 + 1e-6); }
};
static bool engineHas(eng::World w, EngQuery q) {
    EngQueryIter* it = nullptr;
    if (engQueryBegin(w.get(), q, &it) != ENG_OK) return false;
    engQueryEnd(it);
    return true;
}

int main() {
    {
        std::printf("-- 1. a system that ends itself\n");
        Setup s;
        auto token = std::make_shared<std::string>(100, 'x');
        std::weak_ptr<std::string> watch = token;
        int calls = 0;
        char seen = 0;
        eng::System sys;
        eng::SystemOptions o; o.name = "life.self";
        sys = eng::System::every(s.w, o, [&, token](const eng::Step&) {
            ++calls;
            sys.reset();
            seen = (*token)[50];   // the function's own data, after it ended its System
        });
        token.reset();
        s.step(); s.step();
        CHECK(calls == 1 && seen == 'x', "it ran once, and to its end (%d calls)", calls);
        CHECK(!sys && watch.expired(), "then it and its data were freed");

        // The same with a query of its own, dropped with it: the engine's query
        // is mid-iteration, and goes when the function returns.
        calls = 0;
        eng::Query<eng::Write<Score>> q(s.w, s.score);
        const EngQuery raw = q.get();
        o.name = "life.selfq";
        sys = eng::System::over(s.w, q, o, [&](const eng::Step&, auto& b) {
            ++calls;
            sys.reset();
            q.reset();
            b.template column<0>()[0].value = 7;
        });
        s.step(); s.step();
        CHECK(calls == 1 && s.e.get(s.score)->value == 7, "with a query: ran once, its batch good to the end");
        CHECK(!q && !engineHas(s.w, raw), "and its query is gone from the engine");
        CHECK(s.w.createEntity("after") && s.engine->step(0.0), "the world goes on");
        CHECK(s.owned->reset() && s.engine->reset(), "and ends");
    }
    {
        std::printf("-- 2. the engine refuses\n");
        Setup s;
        eng::Query<eng::Read<Score>> q(s.w, s.score);
        const EngQuery raw = q.get();
        eng::SystemOptions o; o.name = "life.q";
        int n = 0;
        eng::System sys = eng::System::over(s.w, q, o, [&](const eng::Step&, auto&) { ++n; });
        CHECK(q.reset() && !q, "a Query ended before its system");
        s.step();
        CHECK(n == 1 && engineHas(s.w, raw), "the system still runs it");
        CHECK(sys.reset() && !engineHas(s.w, raw), "and it ends with the system");

        eng::Query<eng::Read<Score>> q2(s.w, s.score);
        EngQueryIter* it = nullptr;
        engQueryBegin(s.w.get(), q2.get(), &it);
        eng::Result<void> r = q2.reset();
        CHECK(!r && r.code() == ENG_ERROR_REFUSED && q2, "an open iteration: reset says so, and the Query is kept");
        r = s.owned->reset();
        CHECK(!r && r.code() == ENG_ERROR_REFUSED && (*s.owned)->get(), "the world is kept");
        r = s.engine->reset();
        CHECK(!r && r.code() == ENG_ERROR_REFUSED && *s.engine, "the engine is kept");
        engQueryEnd(it);
        const EngQuery raw2 = q2.get();
        CHECK(q2.reset() && !engineHas(s.w, raw2), "the iteration over, the Query ends");

        eng::Query<eng::Read<Score>> q3(s.w, s.score);
        const EngQuery raw3 = q3.get();
        int rows = 0;
        q3.each([&](auto& b) { q3.reset(); rows += (int)b.count(); });
        CHECK(rows == 1 && !q3 && !engineHas(s.w, raw3), "reset inside its own each: it ends after it");

        // From another thread everything is refused, and nothing is lost.
        eng::System other = eng::System::every(s.w, [] { eng::SystemOptions p; p.name = "life.thread"; return p; }(),
                                               [&](const eng::Step&) { ++n; });
        eng::Query<eng::Read<Score>> q4(s.w, s.score);
        eng::ChangeStream cs(s.w, s.score);
        EngResult codes[4] = {};
        std::thread([&] {
            codes[0] = other.reset().code(); codes[1] = q4.reset().code();
            codes[2] = cs.reset().code();    codes[3] = s.engine->reset().code();
        }).join();
        bool all = true;
        for (EngResult c : codes) all = all && c == ENG_ERROR_WRONG_THREAD;
        CHECK(all && other && q4 && cs && *s.engine, "another thread: refused, and every handle kept");
        // A System destroyed there: the engine still calls its function.
        auto* lost = new eng::System(std::move(other));
        std::thread([&] { delete lost; }).join();
        n = 0;
        s.step();
        CHECK(n == 1, "a System destroyed on another thread still runs, safely");

        CHECK(s.e.destroy() && !s.e.alive(), "an entity is destroyed");
        CHECK(s.e.destroy().code() == ENG_ERROR_STALE_HANDLE, "twice is refused by name");
        CHECK(engDestroyEngine(nullptr) == ENG_OK && engDestroyWorld(nullptr) == ENG_OK, "ending nothing is nothing");
        CHECK(engDestroySystem(s.w.get(), 999) == ENG_ERROR_STALE_HANDLE && engDestroyQuery(s.w.get(), 999) == ENG_ERROR_STALE_HANDLE &&
              engUnsubscribeChanges(s.w.get(), 999) == ENG_ERROR_STALE_HANDLE, "no such handle is an error the caller sees");
    }
    {
        std::printf("-- the engine goes first\n");
        Setup s;
        eng::Query<eng::Read<Score>> q(s.w, s.score);
        eng::SystemOptions o; o.name = "life.first";
        eng::System sys = eng::System::over(s.w, q, o, [](const eng::Step&, auto&) {});
        eng::ChangeStream cs(s.w, s.score);
        CHECK(s.engine->reset() && !*s.engine, "the engine ends with everything in it");
        CHECK(sys.reset() && q.reset() && cs.reset() && s.owned->reset(), "and what is left over ends quietly");
    }
    {
        std::printf("-- 3. a component found by name\n");
        Setup s;
        auto big = s.w.component<Big>();
        auto bad = s.w.findComponent<Small>("life.Big");
        CHECK(big && !bad && bad.code() == ENG_ERROR_REFUSED, "another size is refused: %s", bad.error().message.c_str());
        auto same = s.w.findComponent<SameSize>("life.Big");
        CHECK(same && s.e.add(*same, SameSize{}), "the same size is found, and added");
        uint32_t size = 0;
        CHECK(engGetComponentSize(s.w.get(), big->id, &size) == ENG_OK && size == sizeof(Big), "its size is asked for");
        CHECK(engGetComponentSize(s.w.get(), 9999, &size) != ENG_OK && size == 0, "of no component: an error, and 0");
        CHECK(engGetComponentSize(s.w.get(), big->id, nullptr) == ENG_ERROR_INVALID_ARGUMENT, "into nothing: an error");
        // A handle built by hand, with a type of another size (BUG-0144).
        eng::Component<Small> byHand{big->id};
        auto* heap = new Small;
        auto made = s.w.createEntity("by hand");
        CHECK(made->add(byHand, *heap).code() == ENG_ERROR_REFUSED && !made->has(byHand), "a handle built by hand: add is refused");
        delete heap;
        eng::Component<Big> wide{s.score.id};
        eng::Query<eng::Write<Big>> wrong(s.w, wide);
        CHECK(!wrong && wrong.error().code == ENG_ERROR_REFUSED, "and so is a query: %s", wrong.error().message.c_str());
        eng::Query<eng::WriteMarked<Big>> wrong2(s.w, wide);
        eng::Query<eng::Read<Score>, eng::Write<Big>> wrong3(s.w, s.score, wide);
        CHECK(!wrong2 && !wrong3, "for every kind of column");
        eng::Query<eng::Read<Score>, eng::Without<Small>> filter(s.w, s.score, byHand);
        CHECK(filter, "a filter has no column, and no size");
        eng::Query<eng::Read<Score>> none(s.w, eng::Component<Score>{});
        CHECK(!none && made->add(eng::Component<Score>{}, Score{}).failed(), "no component is refused too");
        CHECK(s.w.component<EngTransform>() && s.w.component<EngCamera>() && s.w.component<EngLight>() && s.w.component<EngRigidBody>() &&
              s.w.component<EngMeshRenderer>() && s.w.component<EngCharacterController>(), "the engine's own are their size");
    }
    {
        std::printf("-- 4. a field's type\n");
        Setup s;
        auto o = s.w.component<Overlap>();
        CHECK(!o && o.error().message.find("'a'") != std::string::npos, "a float as a VEC3 is refused: %s", o.error().message.c_str());
        CHECK(!s.w.component<IntAsFloat>(), "an integer as a float is refused");
        CHECK(!s.w.component<DoublesAsVec2>(), "a double as two floats is refused");
        CHECK(!s.w.component<NoSuchType>(), "a type there is not is refused");
        auto right = s.w.component<Right>();
        CHECK(right, "the right ones are taken");
        const auto& f = eng::ComponentInfo<Right>::fields();
        CHECK(f[2].count == 1 && f[3].count == 4 && f[4].count == 16 && f[5].count == 4,
              "with as many values as each member holds (%u %u %u %u)", f[2].count, f[3].count, f[4].count, f[5].count);
    }
    {
        std::printf("-- 5. not ready\n");
        eng::Result<void> r = eng::check(ENG_NOT_READY);
        CHECK(!r.ok() && r.pending() && !r.failed() && r.error().message != "no error", "is pending, not failed: %s", r.error().message.c_str());
        eng::Result<int> v = eng::lastError(ENG_NOT_READY);
        CHECK(v.pending() && !v.failed(), "for a value too");
        CHECK(eng::check(ENG_ERROR_NOT_FOUND).failed() && !eng::check(ENG_ERROR_NOT_FOUND).pending(), "an error is failed");
        CHECK(!eng::check(ENG_OK).pending() && !eng::check(ENG_OK).failed(), "and success is neither");
    }
    {
        std::printf("-- 6. a system over a query that was not made\n");
        // It was made with no query and run with no batch: a crash on the
        // first step (BUG-0160).
        Setup s;
        int calls = 0;
        eng::SystemOptions o; o.name = "life.noquery";
        eng::Query<eng::Write<Score>> none;
        eng::System a = eng::System::over(s.w, none, o, [&](const eng::Step&, eng::Batch<eng::Write<Score>>&) { ++calls; });
        CHECK(!a && a.error().code != ENG_OK && !a.error().message.empty(), "over a Query never built is refused: %s",
              a.error().message.c_str());
        eng::Query<eng::Write<Score>> gone(s.w, s.score);
        CHECK(gone && gone.reset().ok(), "a Query, reset");
        eng::System b = eng::System::over(s.w, gone, o, [&](const eng::Step&, eng::Batch<eng::Write<Score>>&) { ++calls; });
        CHECK(!b, "over a reset Query is refused: %s", b.error().message.c_str());
        eng::Component<Score> wrong;   // a handle that names no component
        eng::Query<eng::Write<Score>> refused(s.w, wrong);
        eng::System c = eng::System::over(s.w, refused, o, [&](const eng::Step&, eng::Batch<eng::Write<Score>>&) { ++calls; });
        CHECK(!refused && !c && c.error().message.find(refused.error().message) != std::string::npos,
              "over a refused Query is refused with its reason: %s", c.error().message.c_str());
        s.step(); s.step();
        CHECK(calls == 0, "and nothing runs (%d)", calls);
    }
    std::printf(g_failures ? "FAILED: %d\n" : "all passed\n", g_failures);
    return g_failures ? 1 : 0;
}
