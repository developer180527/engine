#pragma once
// ── audio_test_host.h — the host side of an audio provider, for tests ───────
//
// Shared by audio_provider_asan_test and fuzz_audio_decode: a malloc-backed,
// counting allocator (so ASan has redzones to guard, and a leak or a foreign
// free is counted), inline jobs, a clock, and the module loader. Both tests
// dlopen the shipping provider module, not a copy of its code.
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <mutex>

#include <engine/engine_audio_provider.h>

#if defined(_WIN32)
  #define WIN32_LEAN_AND_MEAN
  #include <windows.h>
#else
  #include <dlfcn.h>
#endif

// ── A malloc-backed host allocator, on purpose ──────────────────────────────
// The engine's real allocator is TLSF over a few large mappings, which is what
// made the over-read invisible. This one gives ASan something to guard.
namespace host {

struct Counters {
    // ── EVERY FIELD BELOW IS TOUCHED FROM MORE THAN ONE THREAD ───────────────
    // The provider is explicitly allowed to allocate off the game thread — the
    // ABI hands it parallelFor and tells it to decode and refill streams there —
    // so a host allocator that keeps unsynchronised bookkeeping is the HOST's
    // bug, not the provider's. This one kept a std::map and plain counters, and
    // TSan reported races inside libc++'s red-black tree the first time the
    // suite ran under the thread sanitizer: __tree_remove, __find_equal,
    // __insert_node_at. A corrupted tree would eventually have been read as
    // "the provider freed a pointer we never handed out" — the test accusing the
    // code it was written to vindicate.
    //
    // One mutex over the whole record, not atomics per counter: `live`, `peak`
    // and `blocks` have to move TOGETHER or the peak is nonsense, and this is a
    // test fixture where contention costs nothing.
    std::mutex m;
    uint64_t allocs = 0, frees = 0, bytes = 0, peak = 0, live = 0;
    // Sizes of every live block, so a free of an address we never handed out —
    // or of an interior pointer — is caught here rather than by the allocator
    // going quietly wrong later.
    std::map<void*, uint64_t> blocks;
    uint64_t badFrees = 0;
    // The largest block ever seen. If the decode never grows anything, this
    // test is not exercising realloc and says so.
    uint64_t largest = 0;
    // 0: no cap. Otherwise a request above it is refused (nullptr) and
    // counted, so a hostile header that asks for gigabytes is seen, not run.
    uint64_t refuseAbove = 0, refused = 0, largestRefused = 0;
};

inline void* alloc(void* ud, uint64_t bytes, uint64_t alignment) {
    auto* c = static_cast<Counters*>(ud);
    if (bytes == 0) return nullptr;
    if (c->refuseAbove && bytes > c->refuseAbove) {
        std::lock_guard<std::mutex> lk(c->m);
        ++c->refused;
        if (bytes > c->largestRefused) c->largestRefused = bytes;
        return nullptr;
    }
    // Over-allocate and hand back an aligned interior pointer, storing the base
    // so free() can recover it. aligned_alloc is avoided deliberately: its size
    // must be a multiple of the alignment, which miniaudio's sizes are not, and
    // getting that wrong is undefined rather than merely wasteful.
    const uint64_t extra = alignment + sizeof(void*);
    void* base = std::malloc((size_t)(bytes + extra));
    if (!base) return nullptr;
    auto raw = reinterpret_cast<uintptr_t>(base) + sizeof(void*);
    auto aligned = (raw + (alignment - 1)) & ~(uintptr_t)(alignment - 1);
    std::memcpy(reinterpret_cast<void*>(aligned - sizeof(void*)), &base,
                sizeof(void*));
    void* p = reinterpret_cast<void*>(aligned);

    // The malloc above is deliberately OUTSIDE the lock: it is thread-safe on
    // its own, and holding our mutex across it would serialise the very
    // parallel decode this test exists to exercise.
    {
        std::lock_guard<std::mutex> lk(c->m);
        ++c->allocs;
        c->bytes += bytes;
        c->live  += bytes;
        if (c->live > c->peak) c->peak = c->live;
        if (bytes > c->largest) c->largest = bytes;
        c->blocks[p] = bytes;
    }
    return p;
}

inline void freeFn(void* ud, void* p) {
    auto* c = static_cast<Counters*>(ud);
    if (!p) return;
    {
        std::lock_guard<std::mutex> lk(c->m);
        auto it = c->blocks.find(p);
        if (it == c->blocks.end()) {
            // The provider handed back something we never gave it. With a
            // size-prefixed allocator inside the provider, an off-by-one on the
            // prefix arithmetic lands exactly here.
            ++c->badFrees;
            return;
        }
        c->live -= it->second;
        c->blocks.erase(it);
        ++c->frees;
    }
    void* base = nullptr;
    std::memcpy(&base, reinterpret_cast<char*>(p) - sizeof(void*), sizeof(void*));
    std::free(base);
}

inline void parallelFor(void*, const char*, uint32_t count, uint32_t,
                 void (*fn)(void*, uint32_t, uint32_t), void* ctx) {
    if (fn && count) fn(ctx, 0, count);   // inline; this test is not about jobs
}
inline uint32_t workerCount(void*) { return 1; }
inline uint64_t nowNs(void*) {
    // Monotonic enough for a decode test; the clock's contract is the Rust
    // suite's business.
    static std::atomic<uint64_t> t{0};
    return t += 1000000;
}

} // namespace host

// ── Loading the module ──────────────────────────────────────────────────────
inline const EngineAudioProviderV1* loadProvider(const char* path) {
#if defined(_WIN32)
    HMODULE h = LoadLibraryA(path);
    if (!h) { std::printf("LoadLibrary failed (%lu)\n", GetLastError()); return nullptr; }
    auto sym = (const EngineAudioProviderV1* (*)())
        GetProcAddress(h, ENGINE_AUDIO_PROVIDER_ENTRY);
#else
    void* h = dlopen(path, RTLD_NOW | RTLD_LOCAL);
    if (!h) { std::printf("dlopen failed: %s\n", dlerror()); return nullptr; }
    auto sym = (const EngineAudioProviderV1* (*)())
        dlsym(h, ENGINE_AUDIO_PROVIDER_ENTRY);
#endif
    // Deliberately never closed: the table's function pointers live as long as
    // this process uses them.
    if (!sym) { std::printf("module exports no %s\n", ENGINE_AUDIO_PROVIDER_ENTRY); return nullptr; }
    return sym();
}
