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

    // 1. A round trip through SDL's allocator.
    const uint64_t base = platformBytes();
    void* p = SDL_malloc(64 * 1024);
    const uint64_t held = platformBytes();
    CHECK(p && held >= base + 64 * 1024,
          "SDL_malloc(64 KB) is counted in Tag::Platform (+%llu bytes)",
          (unsigned long long)(held - base));
    CHECK(((uintptr_t)p % 16) == 0, "and is 16-byte aligned, as malloc's is");
    p = SDL_realloc(p, 256 * 1024);
    CHECK(p && platformBytes() >= base + 256 * 1024,
          "SDL_realloc to 256 KB stays in Tag::Platform (+%llu bytes)",
          (unsigned long long)(platformBytes() - base));
    void* z = SDL_calloc(1000, 8);
    bool zeroed = z != nullptr;
    for (size_t i = 0; zeroed && i < 8000; ++i) zeroed = ((unsigned char*)z)[i] == 0;
    CHECK(zeroed, "SDL_calloc returns zeroed memory");
    SDL_free(z);
    SDL_free(p);
    CHECK(platformBytes() == base, "SDL_free gives it all back (%llu -> %llu)",
          (unsigned long long)base, (unsigned long long)platformBytes());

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
