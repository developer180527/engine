// eng_growth_test: an engine component grows, and a kit built before it did
// keeps working (WO-111 step 4). core.Light stands in: it is treated as if its
// last field, the temperature, had been added later.
#include <eng/eng.hpp>

#include "capi/eng_internal.h"
#include "components/light.h"
#include "core/transform.h"
#include "project/project_scaffold.h"
#include "runtime/platform/headless_platform.h"
#include "runtime/runtime.h"

#include <cstddef>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <memory>
#include <string>

static int g_failures = 0;
#define CHECK(c, ...) do { const bool good_ = (c); std::printf(good_ ? "  ok    " : "  FAIL  "); std::printf(__VA_ARGS__); \
                           std::printf("\n"); if (!good_) ++g_failures; } while (0)

// The light as an older kit knows it.
struct OldLight {
    EngLightType type; EngVec3 color; float intensity, range, spot_inner_degrees, spot_outer_degrees;
    uint8_t cast_shadows, use_temperature, reserved[2];
};
static_assert(sizeof(OldLight) == offsetof(EngLight, temperature_kelvin), "today's first bytes");
template <> struct eng::EngineComponent<OldLight> { static constexpr const char* name = "core.Light"; };

static EngQuery query(EngWorld* w, EngComponent c, EngAccess a, uint32_t size, EngResult* r) {
    EngQueryTerm t = {c, a, size, 0};
    EngQueryDesc d = ENG_INIT(EngQueryDesc);
    d.term_count = 1;
    d.terms = &t;
    EngQuery q = 0;
    *r = engCreateQuery(w, &d, &q);
    return q;
}

int main() {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    EngineConfig cfg;
    cfg.openAssetDatabase = cfg.autoDetectProject = cfg.defaultScene = false;
    cfg.projectRoot = std::filesystem::temp_directory_path() / "eng_growth_test";
    {   // a real project, made fresh: the runtime opens nothing else (WO-107)
        std::string why;
        std::filesystem::remove_all(cfg.projectRoot);
        if (!project::create(cfg.projectRoot, "EngGrowth", "empty", why)) {
            std::printf("  FAIL  the project could not be made: %s\n", why.c_str());
            return 1;
        }
    }
    EngineRuntime rt;
    if (!rt.init(cfg, std::make_unique<HeadlessPlatform>())) return 1;
    CHECK(rt.startSimulation(EngineRuntime::SimMode::Snapshot), "a session");
    EngWorld* w = engInternalAcquireKitWorld(&rt, rt.simWorld());
    const EngComponent light = engFindComponent(w, "core.Light");
    const uint32_t old = sizeof(OldLight), now = sizeof(EngLight);
    EngResult r = ENG_OK;
    EngEntity e = 0;
    engCreateEntity(w, "e", &e);

    std::printf("-- a size the engine never had is refused --\n");
    OldLight ol{};
    CHECK(engCheckComponentSize(w, light, now) == ENG_OK && engCheckComponentSize(w, light, old) == ENG_ERROR_INVALID_ARGUMENT, "today's size only");
    CHECK(engAddComponent(w, e, light, &ol, old) == ENG_ERROR_INVALID_ARGUMENT && !engHasComponent(w, e, light), "add: refused, nothing added");
    query(w, light, ENG_ACCESS_READ, old, &r);
    CHECK(r == ENG_ERROR_INVALID_ARGUMENT, "query: refused");
    query(w, light, ENG_ACCESS_READ, 0, &r);
    CHECK(r == ENG_ERROR_INVALID_ARGUMENT && std::strstr(engGetLastErrorMessage(), "sizeof"), "query with no size: refused (%s)", engGetLastErrorMessage());
    query(w, light, ENG_ACCESS_READ, now + 4, &r);
    CHECK(r == ENG_ERROR_INVALID_ARGUMENT && std::strstr(engGetLastErrorMessage(), "newer"), "a newer kit's size: refused, and said so (%s)", engGetLastErrorMessage());
    query(w, light, ENG_ACCESS_WITH, 0, &r);
    CHECK(r == ENG_OK, "WITH has no column, so needs no size");

    std::printf("-- the light grows --\n");
    engInternalAddOlderSize(w, light, old);
    CHECK(engCheckComponentSize(w, light, old) == ENG_OK && engCheckComponentSize(w, light, now) == ENG_OK &&
          engCheckComponentSize(w, light, old - 4) != ENG_OK, "both sizes, and no other");

    ol.intensity = 5.0f; ol.use_temperature = 7; ol.type = ENG_LIGHT_POINT;
    CHECK(engAddComponent(w, e, light, &ol, old) == ENG_OK, "an older kit adds one");
    EngLight l{};
    engGetComponent(w, e, light, &l, now);
    CHECK(l.intensity == 5.0f && l.use_temperature == 1 && l.temperature_kelvin == 6500.0f, "its fields, checked as ever, and the new one's default (%g)", l.temperature_kelvin);
    l.temperature_kelvin = 2000.0f;
    engSetComponent(w, e, light, &l, now);
    ol.intensity = 6.0f;
    CHECK(engSetComponent(w, e, light, &ol, old) == ENG_OK, "an older kit sets it");
    engGetComponent(w, e, light, &l, now);
    CHECK(l.intensity == 6.0f && l.temperature_kelvin == 2000.0f, "the new field keeps its value (%g)", l.temperature_kelvin);
    ol.type = 99;
    CHECK(engSetComponent(w, e, light, &ol, old) == ENG_ERROR_INVALID_ARGUMENT, "a bad value is still refused");
    struct { OldLight l; uint32_t canary; } guarded;
    std::memset(&guarded, 0xEE, sizeof guarded);
    CHECK(engGetComponent(w, e, light, &guarded, old) == ENG_OK && guarded.l.intensity == 6.0f && guarded.canary == 0xEEEEEEEEu, "an older kit gets it, and nothing past its struct");

    std::printf("-- queries, over two tables of lights --\n");
    EngEntity more[9];
    const EngComponent tc = engFindComponent(w, "core.Transform");
    for (int i = 0; i < 9; ++i) {
        engCreateEntity(w, nullptr, &more[i]);
        if (i % 2) engAddComponent(w, more[i], tc, nullptr, 0);
        EngLight v = l;
        v.intensity = 10.0f + (float)i;
        v.temperature_kelvin = 3000.0f + (float)i;
        engAddComponent(w, more[i], light, &v, now);
    }
    auto visit = [&](EngAccess a, auto&& fn) {
        const EngQuery q = query(w, light, a, old, &r);
        EngQueryIter* it = nullptr;
        engQueryBegin(w, q, &it);
        EngQueryBatch b = ENG_INIT(EngQueryBatch);
        while (engQueryNext(it, &b)) fn(b, static_cast<OldLight*>(b.columns[0]), it);
        engQueryEnd(it);
        engDestroyQuery(w, q);
    };
    int rows = 0, right = 0;
    visit(ENG_ACCESS_READ, [&](EngQueryBatch& b, OldLight* c, EngQueryIter*) {
        for (uint32_t i = 0; i < b.count; ++i) {
            EngLight v{};
            engGetComponent(w, b.entities[i], light, &v, now);
            ++rows;
            right += c[i].intensity == v.intensity && c[i].type == v.type;
        }
    });
    CHECK(rows == 10 && right == 10, "every row is the older struct, one after the other (%d of %d)", right, rows);
    visit(ENG_ACCESS_WRITE, [&](EngQueryBatch& b, OldLight* c, EngQueryIter*) {
        for (uint32_t i = 0; i < b.count; ++i) c[i].intensity *= 2.0f;
    });
    auto check = [&](int i, float intensity, float kelvin, const char* what) {
        EngLight v{};
        engGetComponent(w, more[i], light, &v, now);
        CHECK(v.intensity == intensity && v.temperature_kelvin == kelvin, "%s (%g, %g)", what, v.intensity, v.temperature_kelvin);
    };
    check(0, 20.0f, 3000.0f, "what it wrote is there, and the new field is untouched");
    check(8, 36.0f, 3008.0f, "in the last row too");
    check(7, 34.0f, 3007.0f, "and in the other table");
    EngChangeStream stream = 0;
    engSubscribeChanges(w, light, &stream);
    EngChange ch[32];
    uint32_t n = 32;
    engReadChanges(w, stream, ch, &n);
    visit(ENG_ACCESS_WRITE_MARKED, [&](EngQueryBatch& b, OldLight* c, EngQueryIter* it) {
        for (uint32_t i = 0; i < b.count; ++i)
            if (b.entities[i] == more[3]) { c[i].range = 77.0f; engMarkChanged(it, 0, i, 1); }
    });
    EngLight v{};
    engGetComponent(w, more[3], light, &v, now);
    n = 32;
    engReadChanges(w, stream, ch, &n);
    CHECK(v.range == 77.0f && n == 1 && ch[0].entity == more[3], "marked writes: one row written, one reported (%u)", n);
    visit(ENG_ACCESS_WRITE, [&](EngQueryBatch& b, OldLight*, EngQueryIter*) {
        for (uint32_t i = 0; i < b.count; ++i)
            if (b.entities[i] == more[4]) {
                EngLight s{};
                engGetComponent(w, more[4], light, &s, now);
                s.intensity = 99.0f;
                engSetComponent(w, more[4], light, &s, now);
            }
    });
    check(4, 99.0f, 3004.0f, "a set during the loop is not undone by a row left alone");
    visit(ENG_ACCESS_WRITE, [&](EngQueryBatch& b, OldLight* c, EngQueryIter*) {
        for (uint32_t i = 0; i < b.count; ++i) {
            if (b.entities[i] == more[5]) engDestroyEntity(w, more[5]);
            c[i].range = 1.0f;
        }
    });
    CHECK(!engIsEntityAlive(w, more[5]), "an entity destroyed during the loop goes");

    std::printf("-- eng.hpp, as an older kit --\n");
    {
        eng::World cw(w);
        auto c = cw.component<OldLight>();
        CHECK((bool)c, "the light, found with the older struct");
        eng::Query<eng::Write<OldLight>> q(cw, *c);
        CHECK((bool)q, "a query");
        q.each([](auto& b) { auto col = b.template column<0>(); for (uint32_t i = 0; i < b.count(); ++i) col[i].intensity = 1.0f; });
        check(2, 1.0f, 3002.0f, "written");
        auto fresh = cw.createEntity("fresh");
        CHECK(fresh && fresh->add(*c, OldLight{}), "and added");
        struct Wrong { float x[3]; };
        auto bad = cw.findComponent<Wrong>("core.Light");
        CHECK(!bad && bad.code() == ENG_ERROR_REFUSED, "a size it never had is refused (%s)", bad.error().message.c_str());
    }
    engInternalReleaseKitWorld(w);
    rt.stopSimulation();
    rt.shutdown();
    std::printf(g_failures ? "%d FAILED\n" : "all passed\n", g_failures);
    return g_failures != 0;
}
