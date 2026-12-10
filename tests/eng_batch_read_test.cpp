// eng_batch_read_test — many entities read in one call (WO-099).
//
// engGetComponents and engGetEntityParents: what a change stream told, read at
// once, as engGetComponent and engGetEntityParent read each. An entity that is
// 0, destroyed or without the component is not an error: zeroed, and not
// found. A bad world, component, size or array fails the call, writing
// nothing. Then a thousand entities, each read both ways, agree.
#include <eng/engine.h>

#include <cstdio>
#include <cstring>
#include <vector>

static int g_failures = 0;
#define CHECK(c, ...) do { const bool ok_ = (c); std::printf(ok_ ? "  ok    " : "  FAIL  "); std::printf(__VA_ARGS__); \
                           std::printf("\n"); if (!ok_) ++g_failures; } while (0)

static EngTransform at(float x) { return {{x, 2 * x, -x}, {0, 0, 0, 1}, {1, 1, 1}}; }

int main() {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    std::printf("eng_batch_read_test\n");
    EngEngineDesc ed = ENG_INIT(EngEngineDesc);
    ed.api_version = ENG_API_VERSION;
    ed.app_name = "eng_batch_read_test";
    EngEngine* engine = nullptr;
    EngWorld* world = nullptr;
    CHECK(engCreateEngine(&ed, &engine) == ENG_OK && engCreateWorld(engine, nullptr, &world) == ENG_OK,
          "an engine and its world");
    const EngComponent cT = engFindComponent(world, "core.Transform");
    const EngComponent cL = engFindComponent(world, "core.Light");

    std::printf("1. what is found, and what is not\n");
    EngEntity a = 0, b = 0, gone = 0, bare = 0;
    engCreateEntity(world, "a", &a);
    engCreateEntity(world, "b", &b);
    engCreateEntity(world, "gone", &gone);
    engCreateEntity(world, "bare", &bare);   // no Transform
    const EngTransform ta = at(1), tb = at(2);
    engAddComponent(world, a, cT, &ta, sizeof ta);
    engAddComponent(world, b, cT, &tb, sizeof tb);
    engAddComponent(world, gone, cT, &ta, sizeof ta);
    engSetEntityParent(world, b, a);
    engDestroyEntity(world, gone);

    const EngEntity ask[5] = {a, b, gone, 0, bare};
    EngTransform out[5];
    std::memset(out, 0xAB, sizeof out);
    EngBool found[5] = {ENG_FALSE, ENG_FALSE, ENG_TRUE, ENG_TRUE, ENG_TRUE};
    CHECK(engGetComponents(world, ask, 5, cT, out, sizeof(EngTransform), found) == ENG_OK, "read in one call");
    CHECK(found[0] && found[1] && std::memcmp(&out[0], &ta, sizeof ta) == 0 && std::memcmp(&out[1], &tb, sizeof tb) == 0,
          "each found, its bytes as engGetComponent gives them");
    const EngTransform zero{};
    bool zeroed = true;
    for (int i = 2; i < 5; ++i) zeroed = zeroed && !found[i] && std::memcmp(&out[i], &zero, sizeof zero) == 0;
    CHECK(zeroed, "destroyed, 0 and one without it: not found, zeroed, not an error");
    CHECK(engGetComponents(world, ask, 2, cT, out, sizeof(EngTransform), nullptr) == ENG_OK, "found may be NULL");

    EngEntity parents[5];
    std::memset(parents, 0xAB, sizeof parents);
    CHECK(engGetEntityParents(world, ask, 5, parents) == ENG_OK, "parents in one call");
    CHECK(parents[0] == 0 && parents[1] == a && parents[2] == 0 && parents[3] == 0 && parents[4] == 0,
          "b's is a; none, destroyed and 0 are 0");

    std::printf("2. a bad call fails, writing nothing\n");
    std::memset(out, 0xAB, sizeof out);
    std::memset(found, 7, sizeof found);
    const EngTransform untouched = out[0];
    const EngBool foundBefore = found[0];
    auto unwritten = [&] { return std::memcmp(&out[0], &untouched, sizeof untouched) == 0 && found[0] == foundBefore; };
    CHECK(engGetComponents(world, ask, 5, cT, out, 3, found) == ENG_ERROR_INVALID_ARGUMENT && unwritten(),
          "a wrong size: %s", engGetLastErrorMessage());
    CHECK(engGetComponents(world, ask, 5, 0xdead, out, sizeof(EngTransform), found) == ENG_ERROR_INVALID_ARGUMENT &&
              unwritten(), "a component not registered");
    CHECK(engGetComponents(world, nullptr, 5, cT, out, sizeof(EngTransform), found) == ENG_ERROR_INVALID_ARGUMENT &&
              unwritten(), "no entities with a count");
    CHECK(engGetComponents(world, ask, 5, cT, nullptr, sizeof(EngTransform), found) == ENG_ERROR_INVALID_ARGUMENT,
          "no out with a count");
    CHECK(engGetComponents(world, nullptr, 0, cT, nullptr, sizeof(EngTransform), nullptr) == ENG_OK,
          "a count of 0 needs no arrays");
    CHECK(engGetComponents(nullptr, ask, 5, cT, out, sizeof(EngTransform), found) != ENG_OK && unwritten(),
          "no world");
    std::memset(parents, 0xAB, sizeof parents);
    const EngEntity p0 = parents[0];
    CHECK(engGetEntityParents(world, nullptr, 5, parents) == ENG_ERROR_INVALID_ARGUMENT && parents[0] == p0,
          "parents: no children with a count");
    CHECK(engGetEntityParents(world, ask, 5, nullptr) == ENG_ERROR_INVALID_ARGUMENT, "parents: no out with a count");
    CHECK(engGetEntityParents(world, nullptr, 0, nullptr) == ENG_OK, "parents: a count of 0 needs no arrays");

    std::printf("3. a thousand, each read both ways, agree\n");
    std::vector<EngEntity> many(1000);
    for (size_t i = 0; i < many.size(); ++i) {
        engCreateEntity(world, nullptr, &many[i]);
        if (i % 3) { const EngTransform t = at(float(i)); engAddComponent(world, many[i], cT, &t, sizeof t); }
        if (i % 7 == 0) engAddComponent(world, many[i], cL, nullptr, 0);
        if (i && i % 5 == 0) engSetEntityParent(world, many[i], many[i - 1]);
    }
    for (size_t i = 0; i < many.size(); i += 11) engDestroyEntity(world, many[i]);
    std::vector<EngTransform> tAll(many.size());
    std::vector<EngLight> lAll(many.size());
    std::vector<EngBool> tFound(many.size()), lFound(many.size());
    std::vector<EngEntity> pAll(many.size());
    const uint32_t n = uint32_t(many.size());
    const bool read = engGetComponents(world, many.data(), n, cT, tAll.data(), sizeof(EngTransform), tFound.data()) == ENG_OK &&
                      engGetComponents(world, many.data(), n, cL, lAll.data(), sizeof(EngLight), lFound.data()) == ENG_OK &&
                      engGetEntityParents(world, many.data(), n, pAll.data()) == ENG_OK;
    int disagree = 0;
    for (size_t i = 0; i < many.size(); ++i) {
        EngTransform t{};
        EngLight l{};
        const bool hasT = engGetComponent(world, many[i], cT, &t, sizeof t) == ENG_OK;
        const bool hasL = engGetComponent(world, many[i], cL, &l, sizeof l) == ENG_OK;
        if (hasT != (tFound[i] != ENG_FALSE) || (hasT && std::memcmp(&t, &tAll[i], sizeof t) != 0)) ++disagree;
        if (hasL != (lFound[i] != ENG_FALSE) || (hasL && std::memcmp(&l, &lAll[i], sizeof l) != 0)) ++disagree;
        if (engGetEntityParent(world, many[i]) != pAll[i]) ++disagree;
    }
    CHECK(read && disagree == 0, "Transform, Light and parent, batch and one by one: %d disagree", disagree);

    engDestroyWorld(world);
    engDestroyEngine(engine);
    std::printf(g_failures ? "\nFAILED: %d\n" : "\nall passed\n", g_failures);
    return g_failures ? 1 : 0;
}
