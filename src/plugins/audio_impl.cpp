// miniaudio implementation unit. This is the only place MA_IMPLEMENTATION is
// defined; everywhere else just includes miniaudio.h for the declarations.
//
// Ogg Vorbis comes from stb_vorbis (third_party/stb), compiled in the way
// miniaudio documents: its header before MA_IMPLEMENTATION, which defines
// MA_HAS_VORBIS inside miniaudio's implementation section only (so no struct
// the provider sees changes), and its implementation after. Before this, the
// provider decoded no Vorbis at all while engine_build shipped .ogg (BUG-0188).
#define STB_VORBIS_HEADER_ONLY
#include "stb_vorbis.c"

#define MA_IMPLEMENTATION
#define MA_NO_ENCODING        // playback only — we never write audio files
#include "miniaudio.h"

#include <atomic>
#include <cstddef>
// Every header stb_vorbis includes, included first, so the malloc/free macros
// below reach only stb_vorbis's own calls, never a system declaration.
#include <assert.h>
#include <limits.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#if defined(_MSC_VER) || defined(__MINGW32__)
  #include <malloc.h>
#endif
#if defined(__linux__) || defined(__linux) || defined(__sun__) || defined(__EMSCRIPTEN__) || defined(__NEWLIB__)
  #include <alloca.h>
#endif

// ── stb_vorbis's heap is the host's ─────────────────────────────────────────
// miniaudio opens stb_vorbis with no buffer of its own, so stb calls malloc
// and free: at open, at close, and when miniaudio reopens it to seek back (a
// looping stream, on the audio thread). The audio contract says every
// allocation goes through the host. So stb's calls come here, and take the
// callbacks of the provider instance created last. Each block keeps a copy of
// the callbacks it came from, so it is freed by the allocator that made it,
// whichever instance is current by then.
namespace {
std::atomic<const ma_allocation_callbacks*> g_stbvHost{nullptr};

struct alignas(16) StbvHeader {
    ma_allocation_callbacks cb;   // all zero: it came from libc
};

// The largest one block stb_vorbis may have. It sizes its setup tables
// straight from the file's header, so a 1.5 KB .ogg asked for 640 MB
// (fuzz_audio_decode, BUG-0189). A real file's tables total a few hundred KB
// (tone.ogg: ~176 KB); a refusal makes stb_vorbis fail the file as out of
// memory, which the provider reports as E_BAD_DATA.
constexpr size_t kStbvMaxBlock = 8u << 20;

void* stbvMalloc(size_t size) {
    if (size > kStbvMaxBlock) return nullptr;
    const ma_allocation_callbacks* host = g_stbvHost.load(std::memory_order_acquire);
    const size_t total = sizeof(StbvHeader) + size;
    void* base = (host && host->onMalloc) ? host->onMalloc(total, host->pUserData) : ::malloc(total);
    if (!base) return nullptr;
    auto* h = static_cast<StbvHeader*>(base);
    if (host && host->onMalloc) h->cb = *host;
    else h->cb = ma_allocation_callbacks{};
    return h + 1;
}

void stbvFree(void* p) {
    if (!p) return;
    StbvHeader* h = static_cast<StbvHeader*>(p) - 1;
    if (h->cb.onFree) {
        const ma_allocation_callbacks cb = h->cb;
        cb.onFree(h, cb.pUserData);
    } else {
        ::free(h);
    }
}
}  // namespace

// Set by the provider at create, cleared at its destroy (if still its own).
extern "C" void engine_stbvorbis_set_host(const ma_allocation_callbacks* cb,
                                          const ma_allocation_callbacks* expected) {
    if (expected) g_stbvHost.compare_exchange_strong(expected, cb, std::memory_order_acq_rel);
    else g_stbvHost.store(cb, std::memory_order_release);
}

#undef STB_VORBIS_HEADER_ONLY
#define malloc(size) stbvMalloc(size)
#define free(ptr)    stbvFree(ptr)
#if defined(__clang__) || defined(__GNUC__)
  #pragma GCC diagnostic push
  #pragma GCC diagnostic ignored "-Wunused-function"
  #pragma GCC diagnostic ignored "-Wunused-parameter"
  #pragma GCC diagnostic ignored "-Wsign-compare"
#endif
#include "stb_vorbis.c"
#if defined(__clang__) || defined(__GNUC__)
  #pragma GCC diagnostic pop
#endif
#undef malloc
#undef free
