// eng_two_worlds_test: a handle belongs to the world that made it. Given to
// another world (a kit that kept one from the last Play, a tool with two
// worlds) it is refused, and never means whatever that world has in the same
// place (BUG-0151). And every call that can fail says so (BUG-0152).
#include <eng/eng.hpp>

#include "capi/eng_internal.h"
#include "project/project_scaffold.h"
#include "runtime/platform/headless_platform.h"
#include "runtime/runtime.h"

#include <cstdio>
#include <cstring>
#include <filesystem>
#include <memory>
#include <string>

static int g_failures = 0;
#define CHECK(c, ...) do { const bool good_ = (c); std::printf(good_ ? "  ok    " : "  FAIL  "); std::printf(__VA_ARGS__); \
                           std::printf("\n"); if (!good_) ++g_failures; } while (0)

struct Handles {
    EngComponent component = 0;
    EngQuery query = 0;
    EngSystem system = 0;
    EngChangeStream stream = 0;
    EngBlob blob = 0;
};
static void nothing(const EngSystemContext*, const EngQueryBatch*) {}
// The same calls in each world: their handles would be the same numbers.
static Handles make(EngWorld* w, const char* name) {
    Handles h;
    EngComponentDesc cd = ENG_INIT(EngComponentDesc);
    EngFieldDesc f = {"v", ENG_FIELD_U32, 0, 1, 0};
    cd.name = name; cd.size = 4; cd.align = 4; cd.fields = &f; cd.field_count = 1; cd.flags = ENG_COMPONENT_TRANSIENT;
    engRegisterComponent(w, &cd, &h.component);
    EngQueryTerm t = ENG_TERM(h.component, ENG_ACCESS_WRITE_MARKED, uint32_t);
    EngQueryDesc qd = ENG_INIT(EngQueryDesc);
    qd.term_count = 1; qd.terms = &t;
    engCreateQuery(w, &qd, &h.query);
    EngSystemDesc sd = ENG_INIT(EngSystemDesc);
    sd.name = "two.system"; sd.phase = ENG_PHASE_UPDATE; sd.fn = nothing;
    engCreateSystem(w, &sd, &h.system);
    engSubscribeChanges(w, h.component, &h.stream);
    engCreateBlob(w, "abcd", 4, &h.blob);
    CHECK(h.component && h.query && h.system && h.stream && h.blob, "%s: a component, query, system, stream and blob", name);
    return h;
}
static bool refused(EngResult r) { return r == ENG_ERROR_STALE_HANDLE || r == ENG_ERROR_INVALID_ARGUMENT; }

// `h` is another world's: every call with it is refused in `w`, whose own is `mine`.
static void otherWorlds(EngWorld* w, const Handles& h, const Handles& mine, const char* which) {
    std::printf("-- %s --\n", which);
    EngEntity e = 0;
    engCreateEntity(w, "e", &e);
    uint32_t v = 7;
    CHECK(refused(engAddComponent(w, e, h.component, &v, 4)) && !engHasComponent(w, e, mine.component), "its component: refused, nothing added (%s)", engGetLastErrorMessage());
    EngQueryIter* it = nullptr;
    const EngResult r = engQueryBegin(w, h.query, &it);
    CHECK(refused(r) && !it, "its query: refused (%s)", engGetLastErrorMessage());
    if (it) engQueryEnd(it);
    CHECK(refused(engDestroyQuery(w, h.query)), "and not destroyed");
    CHECK(refused(engDestroySystem(w, h.system)), "its system: not destroyed (%s)", engGetLastErrorMessage());
    EngChange c[2];
    uint32_t n = 2;
    CHECK(refused(engReadChanges(w, h.stream, c, &n)), "its change stream: refused (%s)", engGetLastErrorMessage());
    CHECK(refused(engUnsubscribeChanges(w, h.stream)), "and not ended");
    const void* bytes = nullptr;
    CHECK(refused(engGetBlob(w, h.blob, &bytes, &n)) && refused(engSetBlob(w, h.blob, "x", 1)), "its blob: refused (%s)", engGetLastErrorMessage());
    n = 2;
    CHECK(engAddComponent(w, e, mine.component, &v, 4) == ENG_OK && engReadChanges(w, mine.stream, c, &n) == ENG_OK && n == 1 &&
          engQueryBegin(w, mine.query, &it) == ENG_OK, "its own all work");
    EngQueryBatch b = ENG_INIT(EngQueryBatch);
    engQueryNext(it, &b);
    CHECK(engMarkChanged(it, 0, 0, b.count) == ENG_OK, "rows marked");
    CHECK(engMarkChanged(it, 0, b.count, 1) == ENG_ERROR_INVALID_ARGUMENT, "rows outside the batch: INVALID_ARGUMENT");
    CHECK(engMarkChanged(it, 5, 0, 1) == ENG_ERROR_INVALID_ARGUMENT, "no such term: INVALID_ARGUMENT");
    CHECK(engQueryEnd(it) == ENG_OK, "the iteration ended");
    CHECK(engQueryEnd(it) == ENG_ERROR_STALE_HANDLE && engMarkChanged(it, 0, 0, 1) == ENG_ERROR_STALE_HANDLE, "used again: STALE_HANDLE");
    engDestroyEntity(w, e);
    n = 2;
    engReadChanges(w, mine.stream, c, &n);
}

int main() {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    EngineConfig cfg;
    cfg.openAssetDatabase = cfg.autoDetectProject = cfg.defaultScene = false;
    cfg.projectRoot = std::filesystem::temp_directory_path() / "eng_two_worlds_test";
    {   // a real project, made fresh: the runtime opens nothing else (WO-107)
        std::string why;
        std::filesystem::remove_all(cfg.projectRoot);
        if (!project::create(cfg.projectRoot, "EngTwoWorlds", "empty", why)) {
            std::printf("  FAIL  the project could not be made: %s\n", why.c_str());
            return 1;
        }
    }
    EngineRuntime rt;
    if (!rt.init(cfg, std::make_unique<HeadlessPlatform>())) return 1;

    flecs::world& edited = rt.simWorld();   // before a Play: the world being edited
    CHECK(rt.startSimulation(EngineRuntime::SimMode::Snapshot), "a Play");
    EngWorld* w = engInternalAcquireKitWorld(&rt, rt.simWorld());
    const Handles first = make(w, "two.Health");
    engInternalReleaseKitWorld(w);
    rt.stopSimulation();

    CHECK(rt.startSimulation(EngineRuntime::SimMode::Snapshot), "the next Play");
    w = engInternalAcquireKitWorld(&rt, rt.simWorld());
    const Handles second = make(w, "two.Armour");
    otherWorlds(w, first, second, "kept from the last Play");

    EngWorld* edit = engInternalAcquireKitWorld(&rt, edited);
    const Handles third = make(edit, "two.Speed");
    otherWorlds(edit, second, third, "two worlds alive: the second's, in the third");
    otherWorlds(w, third, second, "and the other way");

    CHECK(engQueryEnd(nullptr) == ENG_ERROR_INVALID_ARGUMENT && engMarkChanged(nullptr, 0, 0, 0) == ENG_ERROR_INVALID_ARGUMENT, "NULL: INVALID_ARGUMENT");
    engInternalReleaseKitWorld(edit);
    engInternalReleaseKitWorld(w);
    rt.stopSimulation();
    rt.shutdown();
    std::printf(g_failures ? "eng_two_worlds_test: %d FAILED\n" : "eng_two_worlds_test: passed\n", g_failures);
    return g_failures ? 1 : 0;
}
