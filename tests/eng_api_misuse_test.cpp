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
// And from the hostile cases of native_torture (BUG-0131..0135), what each wrong
// call answers: another thread, an ended world or engine, an ended iteration,
// the engine's own entities, a system that leaves an iteration open or throws.
// Headless; no display needed.
#include <eng/engine.h>
#include <eng/eng_world.h>

#include "core/logger.h"
#include <eng/eng_components.h>

#include <cmath>
#include <cstring>
#include <cstdio>
#include <limits>
#include <stdexcept>
#include <string>
#include <thread>

static int g_bad = 0;
#define CHECK(c, ...) do { const bool good_ = (c); std::printf(good_ ? "  ok    " : "  FAIL  "); std::printf(__VA_ARGS__); \
                           std::printf("\n"); if (!good_) ++g_bad; } while (0)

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
    EngQueryTerm t[] = {{c, ENG_ACCESS_READ, 4, 0}};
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
    {   // 7. another thread: refused, reads too, and nothing happens
        EngEngine* e = mkEngine(); EngWorld* w = mkWorld(e);
        const EngComponent c = mkComp(w);
        EngEntity en = 0; engCreateEntity(w, "mine", &en); engAddComponent(w, en, c, nullptr, 0);
        EngResult made = 0, got = 0, stepped = 0; EngBool alive = ENG_TRUE, running = ENG_TRUE;
        EngQueryIter* it = openIteration(w, c);
        std::thread([&] {
            EngEntity x = 0; float v = 0;
            made = engCreateEntity(w, "theirs", &x);
            got = engGetComponent(w, en, c, &v, 4);
            stepped = engStepWithDelta(e, 1.0 / 60, nullptr);
            alive = engIsEntityAlive(w, en);
            running = engIsRunning(e);
            engQueryEnd(it); engRequestQuit(e); engDestroyWorld(w); engDestroyEngine(e);
        }).join();
        CHECK(made == ENG_ERROR_WRONG_THREAD && got == ENG_ERROR_WRONG_THREAD && stepped == ENG_ERROR_WRONG_THREAD,
              "create, get and step from another thread are WRONG_THREAD (%d %d %d)", made, got, stepped);
        CHECK(!alive && !running, "questions from another thread answer no");
        CHECK(engIsEntityAlive(w, en) && engIsRunning(e) && !engFindEntity(w, "theirs"), "nothing of it happened");
        EngQueryBatch b = ENG_INIT(EngQueryBatch);
        CHECK(engQueryNext(it, &b) && b.count == 1, "another thread could not end the iteration");
        engQueryEnd(it);
        engDestroyEngine(e);
    }
    {   // 8. what has ended
        EngEngine* e = mkEngine(); EngWorld* w = mkWorld(e);
        const EngComponent c = mkComp(w);
        EngQueryIter* it = openIteration(w, c);
        engQueryEnd(it);
        EngQueryBatch b = ENG_INIT(EngQueryBatch);
        CHECK(!engQueryNext(it, &b), "an ended iteration has no next");
        EngQueryIter* again = openIteration(w, c);
        engQueryEnd(it);   // the old one: refused, and not mistaken for the new
        CHECK(again != it && engStepWithDelta(e, 1.0 / 60, nullptr) == ENG_ERROR_REFUSED, "ending it twice does not end another");
        engQueryEnd(again);
        engDestroyWorld(w);
        EngEntity x = 0;
        CHECK(engCreateEntity(w, "x", &x) == ENG_ERROR_STALE_HANDLE, "an ended world is STALE_HANDLE");
        CHECK(!engIsEntityAlive(w, 1000), "and has nothing alive");
        EngWorld* w2 = mkWorld(e);
        CHECK(w2 && w2 != w && engCreateEntity(w, "x", &x) == ENG_ERROR_STALE_HANDLE, "a new world is not mistaken for it");
        engDestroyEngine(e);
        CHECK(engStepWithDelta(e, 1.0 / 60, nullptr) == ENG_ERROR_STALE_HANDLE && !engIsRunning(e), "an ended engine is STALE_HANDLE");
        CHECK(engCreateEntity(w2, "x", &x) == ENG_ERROR_STALE_HANDLE, "and so is its world");
        EngWorld* none = nullptr;
        CHECK(engCreateWorld(e, nullptr, &none) == ENG_ERROR_STALE_HANDLE, "and it makes no world");
    }
    {   // 9. the engine's own entities
        EngEngine* e = mkEngine(); EngWorld* w = mkWorld(e);
        const EngComponent c = mkComp(w);
        int refused = 0, changed = 0;
        float v = 1;
        for (EngEntity x = 1; x < 300; ++x) {
            if (!engIsEntityAlive(w, x)) continue;
            const EngResult r = engAddComponent(w, x, c, nullptr, 0);
            if (r == ENG_ERROR_REFUSED) ++refused; else ++changed;
            if (engSetComponent(w, x, c, &v, 4) == ENG_OK) ++changed;
            if (engSetEntityName(w, x, "mine now") == ENG_OK) ++changed;
            engDestroyEntity(w, x);
            if (!engIsEntityAlive(w, x)) ++changed;
        }
        CHECK(refused > 50 && !changed, "the engine's own entities are refused (%d refused, %d changed)", refused, changed);
        CHECK(engStepWithDelta(e, 1.0 / 60, nullptr) == ENG_OK, "and the engine still steps");
        engDestroyEngine(e);
    }
    {   // 10. systems that leave an iteration open, or let an exception out
        EngEngine* e = mkEngine(); EngWorld* w = mkWorld(e);
        static EngComponent c; c = mkComp(w);
        EngEntity en = 0; engCreateEntity(w, "one", &en); engAddComponent(w, en, c, nullptr, 0);
        static int leaks, throws, good;
        leaks = throws = good = 0;
        EngSystemDesc d = ENG_INIT(EngSystemDesc);
        EngSystem s = 0;
        d.name = "misuse.leaks"; d.fn = [](const EngSystemContext* x, const EngQueryBatch*) { ++leaks; openIteration(x->world, c); };
        CHECK(engCreateSystem(w, &d, &s) == ENG_OK, "a system that leaves its iteration open");
        d.name = "misuse.throws"; d.fn = [](const EngSystemContext*, const EngQueryBatch*) { ++throws; throw std::runtime_error("mine"); };
        CHECK(engCreateSystem(w, &d, &s) == ENG_OK, "a system that throws");
        EngQueryTerm t[] = {{c, ENG_ACCESS_READ, 4, 0}};
        EngQueryDesc qd = ENG_INIT(EngQueryDesc); qd.term_count = 1; qd.terms = t;
        engCreateQuery(w, &qd, &d.query);
        d.name = "misuse.good"; d.fn = [](const EngSystemContext* x, const EngQueryBatch* b) {
            ++good;
            EngQueryBatch n = *b;
            engQueryEnd(x->iter);              // the engine's to end: refused
            if (engQueryNext(x->iter, &n)) good += 1000;
        };
        CHECK(engCreateSystem(w, &d, &s) == ENG_OK, "a system that ends its own iteration");
        int ok = 0;
        for (int i = 0; i < 20; ++i) ok += engStepWithDelta(e, 0.02, nullptr) == ENG_OK;
        CHECK(ok == 20 && leaks >= 20 && leaks == good, "every step works, and the others run in each (%d %d %d)", ok, leaks, good);
        CHECK(throws == 1, "the one that threw is stopped (%d)", throws);
        EngEntity late = 0;
        CHECK(engCreateEntity(w, "late", &late) == ENG_OK && engCloneEntity(w, late, nullptr, &late) == ENG_OK, "the world is not left iterating");
        engDestroyEngine(e);
    }
    {   // A destroyed query's handle never names a later query: a slot at the
        // last generation is retired, not wrapped (BUG-0161).
        EngEngine* e = mkEngine(); EngWorld* w = mkWorld(e);
        EngQueryTerm term{}; term.component = engFindComponent(w, "core.Transform");
        term.access = ENG_ACCESS_READ; term.size = sizeof(EngTransform);
        EngQueryDesc d = ENG_INIT(EngQueryDesc); d.term_count = 1; d.terms = &term;
        EngQuery stale = 0;
        CHECK(engCreateQuery(w, &d, &stale) == ENG_OK && engDestroyQuery(w, stale) == ENG_OK, "a query, destroyed");
        EngQuery q = 0;
        int aliased = 0, made = 0;
        for (int i = 0; i < 70000; ++i) {
            if (engCreateQuery(w, &d, &q) != ENG_OK) break;
            ++made;
            if (q == stale) ++aliased;
            engDestroyQuery(w, q);
        }
        CHECK(made == 70000 && aliased == 0, "70 000 queries made after it, none with its handle (%d made, %d did)", made, aliased);
        CHECK(engDestroyQuery(w, stale) == ENG_ERROR_STALE_HANDLE, "and it is still stale");
        engDestroyEngine(e);
    }
    {   // A destroyed entity's handle never names a later entity. flecs keeps
        // 16 bits of generation and reuses the last freed slot first, so a
        // game that spawns and destroys one thing at a time cycles one slot:
        // at its last generation the slot is retired, not wrapped (WO-114).
        EngEngine* e = mkEngine(); EngWorld* w = mkWorld(e);
        const EngComponent tc = engFindComponent(w, "core.Transform");
        EngEntity stale = 0;
        CHECK(engCreateEntity(w, "stale", &stale) == ENG_OK && engDestroyEntity(w, stale) == ENG_OK, "an entity, destroyed");
        EngEntity x = 0;
        int made = 0, aliased = 0;
        uint32_t slots[4] = {}; int nslots = 0;
        auto note = [&](EngEntity id) {
            for (int k = 0; k < nslots; ++k) if (slots[k] == (uint32_t)id) return;
            if (nslots < 4) slots[nslots] = (uint32_t)id;
            ++nslots;
        };
        for (int i = 0; i < 65535; ++i) {   // every other generation the slot has
            if (engCreateEntity(w, nullptr, &x) != ENG_OK) break;
            ++made; note(x);
            if (x == stale) ++aliased;
            engDestroyEntity(w, x);
        }
        EngEntity live = 0;
        CHECK(engCreateEntity(w, "live", &live) == ENG_OK, "and the 65 536th, kept");
        note(live);
        if (live == stale) ++aliased;
        CHECK(made == 65535 && aliased == 0, "65 536 entities made after it, none with its handle (%d made first, %d did)", made, aliased);
        CHECK(nslots <= 2, "at the cost of one slot: retired, and the next one used (%d slots)", nslots);
        CHECK(!engIsEntityAlive(w, stale), "the stale handle is not alive");
        EngTransform t{}; t.rotation.w = 1; t.scale = {1, 1, 1};
        char name[16]; uint32_t nameLen = 0; uint64_t sid[2]; EngEntity copy = 0;
        CHECK(engSetEntityName(w, stale, "renamed") == ENG_ERROR_STALE_HANDLE, "engSetEntityName refuses it");
        CHECK(engGetEntityName(w, stale, name, sizeof name, &nameLen) == ENG_ERROR_STALE_HANDLE, "engGetEntityName refuses it");
        CHECK(engAddComponent(w, stale, tc, &t, sizeof t) == ENG_ERROR_STALE_HANDLE, "engAddComponent refuses it");
        CHECK(engSetComponent(w, stale, tc, &t, sizeof t) == ENG_ERROR_STALE_HANDLE, "engSetComponent refuses it");
        CHECK(engGetComponent(w, stale, tc, &t, sizeof t) == ENG_ERROR_STALE_HANDLE, "engGetComponent refuses it");
        CHECK(engRemoveComponent(w, stale, tc) == ENG_ERROR_STALE_HANDLE, "engRemoveComponent refuses it");
        CHECK(!engHasComponent(w, stale, tc), "engHasComponent says no");
        CHECK(engSetEntityParent(w, stale, 0) == ENG_ERROR_STALE_HANDLE, "engSetEntityParent refuses it");
        CHECK(engSetEntityParent(w, live, stale) == ENG_ERROR_STALE_HANDLE, "it is refused as a parent");
        CHECK(engGetEntityParent(w, stale) == 0, "engGetEntityParent gives 0");
        CHECK(engGetEntityStableId(w, stale, sid) == ENG_ERROR_STALE_HANDLE, "engGetEntityStableId refuses it");
        CHECK(engCloneEntity(w, stale, nullptr, &copy) == ENG_ERROR_STALE_HANDLE, "engCloneEntity refuses it");
        CHECK(engDestroyEntity(w, stale) == ENG_ERROR_STALE_HANDLE, "engDestroyEntity refuses it");
        CHECK(engIsEntityAlive(w, live) && engSetEntityName(w, live, "still") == ENG_OK, "and the live entity is untouched");
        engDestroyEngine(e);
    }
    {   // A system that ends itself, makes a successor in its slot, then throws:
        // it is the one stopped, not the successor (BUG-0162).
        static EngSystem self = 0, next = 0;
        static int nextCalls = 0;
        EngEngine* e = mkEngine(); EngWorld* w = mkWorld(e);
        EngSystemDesc sd = ENG_INIT(EngSystemDesc);
        sd.name = "misuse.first"; sd.phase = ENG_PHASE_UPDATE;
        sd.fn = [](const EngSystemContext* c, const EngQueryBatch*) {
            engDestroySystem(c->world, self);
            EngSystemDesc n = ENG_INIT(EngSystemDesc);
            n.name = "misuse.next"; n.phase = ENG_PHASE_UPDATE;
            n.fn = [](const EngSystemContext*, const EngQueryBatch*) { ++nextCalls; };
            engCreateSystem(c->world, &n, &next);
            throw std::runtime_error("after making its successor");
        };
        CHECK(engCreateSystem(w, &sd, &self) == ENG_OK, "a system that hands over, then throws");
        for (int i = 0; i < 3; ++i) engStepWithDelta(e, 0.02, nullptr);
        CHECK(nextCalls == 2, "its successor runs in each later step (%d of 2)", nextCalls);
        CHECK(engDestroySystem(w, next) == ENG_OK, "and is still there to destroy");
        engDestroyEngine(e);
    }
    {   // What physics writes is read-only through the C API (WO-113): the
        // header said "read it, do not write it", and every write was taken.
        EngEngine* e = mkEngine(); EngWorld* w = mkWorld(e);
        EngEntity en = 0;
        engCreateEntity(w, "mover", &en);
        const char* names[] = {"core.CharacterState", "core.CollisionEvents"};
        const uint32_t sizes[] = {sizeof(EngCharacterState), sizeof(EngCollisionEvents)};
        for (int i = 0; i < 2; ++i) {
            const EngComponent c = engFindComponent(w, names[i]);
            unsigned char bytes[32] = {1};
            for (EngAccess a : {ENG_ACCESS_WRITE, ENG_ACCESS_WRITE_MARKED}) {
                EngQueryTerm t{}; t.component = c; t.access = a; t.size = sizes[i];
                EngQueryDesc d = ENG_INIT(EngQueryDesc); d.term_count = 1; d.terms = &t;
                EngQuery q = 0;
                const EngResult r = engCreateQuery(w, &d, &q);
                const std::string why = engGetLastErrorMessage();
                CHECK(r == ENG_ERROR_REFUSED && !q && why.find(names[i]) != std::string::npos && why.find("physics") != std::string::npos,
                      "%s: a %s query is refused: %s", names[i], a == ENG_ACCESS_WRITE ? "WRITE" : "WRITE_MARKED", why.c_str());
            }
            CHECK(engAddComponent(w, en, c, bytes, sizes[i]) == ENG_ERROR_REFUSED, "%s: add is refused", names[i]);
            CHECK(engSetComponent(w, en, c, bytes, sizes[i]) == ENG_ERROR_REFUSED, "%s: set is refused", names[i]);
            CHECK(engRemoveComponent(w, en, c) == ENG_ERROR_REFUSED, "%s: remove is refused", names[i]);
            EngQueryTerm t{}; t.component = c; t.access = ENG_ACCESS_READ; t.size = sizes[i];
            EngQueryDesc d = ENG_INIT(EngQueryDesc); d.term_count = 1; d.terms = &t;
            EngQuery q = 0;
            CHECK(engCreateQuery(w, &d, &q) == ENG_OK, "%s: a READ query is taken", names[i]);
        }
        engDestroyEngine(e);
    }
    {   // A run_after name no system has is said once, when the phase first
        // runs; not when a system of that name exists (WO-113).
        // The engine's log ring, from a point on: its run_after lines.
        std::string said;
        auto runAfterLines = [&](uint64_t from) {
            int n = 0;
            elog::Entry en;
            for (uint64_t q = from; q < elog::written(); ++q)
                if (elog::read(q, en) && std::strstr(en.msg, "run_after") && std::strstr(en.msg, "no system")) { ++n; said = en.msg; }
            return n;
        };
        EngEngine* e = mkEngine(); EngWorld* w = mkWorld(e);
        const uint64_t start = elog::written();
        const char* after[] = {"misuse.typo"};
        EngSystemDesc sd = ENG_INIT(EngSystemDesc);
        sd.name = "misuse.waits"; sd.phase = ENG_PHASE_UPDATE;
        sd.fn = [](const EngSystemContext*, const EngQueryBatch*) {};
        sd.run_after = after; sd.run_after_count = 1;
        EngSystem s = 0;
        CHECK(engCreateSystem(w, &sd, &s) == ENG_OK, "a system that runs after a name nobody has");
        for (int i = 0; i < 3; ++i) engStepWithDelta(e, 0.02, nullptr);
        const int logged = runAfterLines(start);
        CHECK(logged == 1 && said.find("misuse.waits") != std::string::npos && said.find("misuse.typo") != std::string::npos,
              "said once, naming both: %s (%d)", said.c_str(), logged);
        EngSystemDesc other = ENG_INIT(EngSystemDesc);
        other.name = "misuse.named"; other.phase = ENG_PHASE_UPDATE;
        other.fn = [](const EngSystemContext*, const EngQueryBatch*) {};
        const char* known[] = {"misuse.later"};
        other.run_after = known; other.run_after_count = 1;
        EngSystem o = 0, later = 0;
        EngSystemDesc ld = ENG_INIT(EngSystemDesc);
        ld.name = "misuse.later"; ld.phase = ENG_PHASE_UPDATE;
        ld.fn = [](const EngSystemContext*, const EngQueryBatch*) {};
        CHECK(engCreateSystem(w, &other, &o) == ENG_OK && engCreateSystem(w, &ld, &later) == ENG_OK,
              "one that names a system made after it, before a step");
        const uint64_t again = elog::written();
        for (int i = 0; i < 3; ++i) engStepWithDelta(e, 0.02, nullptr);
        const int second = runAfterLines(again);
        CHECK(second == 0, "is not said (%d)", second);
        engDestroyEngine(e);
    }
    std::printf(g_bad ? "FAILED (%d)\n" : "PASSED (%d failures)\n", g_bad);
    return g_bad ? 1 : 0;
}
