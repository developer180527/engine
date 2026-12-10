// renderer_conformance_test — the null renderer passes the renderer contract
// (include/eng/eng_renderer.h, DR-0039, WO-075).
//
// The suite itself is tests/renderer_conformance/, and uses the C API only.
// This test gives it a headless engine's world, the null renderer's table and
// manifest, and the engine's simulation hash, which the suite checks unchanged
// across thirty frames on top of its own byte compare.
#include "renderer_conformance/renderer_conformance.h"

#include "capi/eng_internal.h"
#include "render/null_renderer_provider.h"
#include "runtime/runtime.h"
#include "runtime/sim_hash.h"

#include <cstdio>

#ifndef ENGINE_SOURCE_DIR
#error "ENGINE_SOURCE_DIR is the repository root (tests/CMakeLists.txt)"
#endif

namespace {
uint64_t hashWorld(void* engine) {
    return simhash::hashWorld(engInternalRuntime(static_cast<EngEngine*>(engine))->simWorld());
}
}  // namespace

int main() {
    EngEngineDesc ed = ENG_INIT(EngEngineDesc);
    ed.api_version = ENG_API_VERSION;
    EngEngine* engine = nullptr;
    EngWorld* world = nullptr;
    if (engCreateEngine(&ed, &engine) != ENG_OK || engCreateWorld(engine, nullptr, &world) != ENG_OK) {
        std::printf("FAIL: no headless engine: %s\n", engGetLastErrorMessage());
        return 1;
    }
    // A second engine's world for set_world: an engine holds one world.
    EngEngine* engine2 = nullptr;
    EngWorld* other = nullptr;
    if (engCreateEngine(&ed, &engine2) != ENG_OK || engCreateWorld(engine2, nullptr, &other) != ENG_OK) {
        std::printf("FAIL: no second headless engine: %s\n", engGetLastErrorMessage());
        return 1;
    }
    RendererConformance c;
    c.provider = engRendererNoneProvider();
    c.world = world;
    c.other_world = other;
    c.manifest_path = ENGINE_SOURCE_DIR "/src/runtime/renderer-none.provider.json";
    c.hash_world = hashWorld;
    c.hash_user = engine;
    const int failures = runRendererConformance(c);
    engDestroyWorld(other);
    engDestroyEngine(engine2);
    engDestroyWorld(world);
    engDestroyEngine(engine);
    std::printf(failures ? "\nFAILED: %d\n" : "\nall passed\n", failures);
    return failures ? 1 : 0;
}
