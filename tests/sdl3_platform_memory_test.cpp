// ── sdl3_platform_memory_test — SDL's own allocations are the engine's (WO-102)
// The window backend allocated through libc, invisible to the tagged heaps, the
// census and a project's per-tag budgets (open-questions.md, "the window
// backend allocates outside the engine"). Sdl3Platform now hands SDL the
// engine's allocator before SDL's first allocation through it, under
// mem::Tag::Platform. Only registered on sdl3 builds.
//
//   1. SDL_malloc / SDL_realloc / SDL_free land in Tag::Platform and leave it
//      as they found it (needs no display: the platform routes before it asks
//      for video)
//   2. with a display, SDL's video init itself is counted there
#include "runtime/platform/platform.h"
#include "core/memory/mem.h"

#include <SDL3/SDL.h>

#include <cstdio>
#include <cstring>

namespace { int g_failures = 0; }

#define CHECK(cond, ...) do {                                    \
    if (!(cond)) { std::printf("  FAIL  " __VA_ARGS__);          \
                   std::printf("\n"); ++g_failures; }            \
    else         { std::printf("  ok    " __VA_ARGS__);          \
                   std::printf("\n"); }                         \
} while (0)

static uint64_t platformBytes() { return mem::stats(mem::Tag::Platform).currentBytes; }

int main() {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    std::printf("=== sdl3_platform_memory_test ===\n");
    CHECK(std::strcmp(windowBackendName(), "sdl3") == 0,
          "built against the sdl3 backend (%s)", windowBackendName());

    auto platform = makeDefaultPlatform();
    const uint64_t before = platformBytes();
    // Monitor listing is the first thing a game may ask, before any window,
    // so it is where the platform first touches SDL.
    const size_t monitors = platform->monitors().size();
    const uint64_t afterVideo = platformBytes();

    // 1. A round trip through SDL's allocator, twice.
    // The tag also counts SDL's own blocks, which SDL may allocate or free during
    // a round once video is up: Windows CI once kept 224 bytes (2026-12-02), and
    // once had 32 fewer (Windows arm64, 2026-12-03). So every check allows
    // kSlack either way. It is half the smallest block the round trip makes
    // (8000 bytes), so a block that bypassed the engine is still caught. Each
    // round prints what it left: a residue that repeats would be an accounting
    // bug, not SDL's own work.
    constexpr int64_t kSlack = 4000;
    for (int round = 1; round <= 2; ++round) {
        const uint64_t base = platformBytes();
        void* p = SDL_malloc(64 * 1024);
        const uint64_t held = platformBytes();
        CHECK(p && (int64_t)(held - base) >= 64 * 1024 - kSlack,
              "round %d: SDL_malloc(64 KB) is counted in Tag::Platform (+%llu bytes)",
              round, (unsigned long long)(held - base));
        CHECK(((uintptr_t)p % 16) == 0, "round %d: and is 16-byte aligned, as malloc's is", round);
        p = SDL_realloc(p, 256 * 1024);
        CHECK(p && (int64_t)(platformBytes() - base) >= 256 * 1024 - kSlack,
              "round %d: SDL_realloc to 256 KB stays in Tag::Platform (+%llu bytes)",
              round, (unsigned long long)(platformBytes() - base));
        void* z = SDL_calloc(1000, 8);
        bool zeroed = z != nullptr;
        for (size_t i = 0; zeroed && i < 8000; ++i) zeroed = ((unsigned char*)z)[i] == 0;
        CHECK(zeroed, "round %d: SDL_calloc returns zeroed memory", round);
        const uint64_t peak = platformBytes();
        SDL_free(z);
        SDL_free(p);
        const uint64_t after = platformBytes();
        const int64_t residue = (int64_t)after - (int64_t)base;
        CHECK((int64_t)(peak - base) >= 256 * 1024 + 8000 - kSlack &&
                  residue < kSlack && residue > -kSlack,
              "round %d: SDL_free gives the round trip's blocks back (%lld bytes left of %llu)",
              round, (long long)residue, (unsigned long long)(peak - base));
    }

    // 2. SDL's own allocations.
    if (monitors == 0) {
        std::printf("  skip  no display: SDL's video init was not counted (%llu -> %llu bytes)\n",
                    (unsigned long long)before, (unsigned long long)afterVideo);
    } else {
        CHECK(afterVideo > before,
              "SDL's video init is counted in Tag::Platform (%llu bytes for %zu monitor(s))",
              (unsigned long long)(afterVideo - before), monitors);
    }

    platform.reset();
    std::printf("%s (%d failure%s)\n", g_failures ? "FAILED" : "PASSED",
                g_failures, g_failures == 1 ? "" : "s");
    return g_failures ? 1 : 0;
}
