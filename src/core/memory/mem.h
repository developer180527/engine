#pragma once
// ── mem:: — the engine memory manager ───────────────────────────────────────
//
// Tagged heaps over a 2MB-block OS backend. The design goal is the same as
// engine::jobs: the OS is a boot/growth-time concern, never a frame concern.
//
//   Layer 0  Block backend — 2MB-ALIGNED regions mmap'd on heap growth.
//            Alignment is the whole trick: for any pointer we own,
//            `ptr & ~(2MB-1)` is its block base, where a header names the
//            owning heap — O(1) provenance with zero per-allocation metadata
//            of our own.
//
//            POOL BLOCKS ARE NEVER RETURNED, AND NEVER RECYCLED AS BLOCKS.
//            This used to say "recycled through a free list"; there is no such
//            list. TLSF reuses memory WITHIN its pools, but a 2MB block, once
//            mapped into a shard, stays mapped and stays in that shard's pool
//            list for the life of the process. Two consequences worth knowing
//            before you budget against these numbers:
//              * mapped memory is the historical HIGH-WATER of every
//                (tag, shard) pair, not the current live set. RESIDENT memory
//                is not: trim() gives back the pages of an empty block with no
//                allocation for a whole trim interval; the block stays mapped.
//              * pools are striped kShards ways, so a tag allocated from by
//                many threads holds up to kShards separate 2MB blocks even
//                when very little is live.
//            Large blocks (>= ~1MB) ARE unmapped on free — they own their
//            mapping outright. See docs/architecture/platform-efficiency.md:
//            on a phone this is a survival question, not a tidiness one.
//   Layer 1  TagHeap per Tag — a TLSF allocator (third_party/tlsf: O(1)
//            malloc/free, bounded fragmentation, the industry embedded/game
//            standard) growing 2MB at a time. Allocations >= ~1MB bypass
//            TLSF and get dedicated aligned mappings (LARGE blocks).
//   Layer 2  Tags + MEM_SCOPE — every allocation belongs to a Tag. Explicit
//            calls pass it; routed global new (global_new.cpp) reads the
//            thread-local scope stack: MEM_SCOPE(Tag::Assets) attributes
//            every std::string/vector/map underneath it, no container
//            rewrites (the Naughty Dog trick).
//   Layer 3  Telemetry — per-tag current/peak/counts + soft budgets, read by
//            MemoryChannel each frame; mapEventCount() is the syscall-
//            minimization metric (steady state target: 0 growth per frame).
//
// LIFECYCLE: lazy-initialized on first use (static-init allocations route
// correctly), intentionally never torn down (like the profiler hub) — statics
// destroyed after main() may still free through us. shutdown() only reports.
//
// FOREIGN POINTERS: free()/realloc() of memory we don't own (allocated before
// routing, or by a kit dylib's system new) detects the registry miss and
// forwards to std::free/std::realloc. The REVERSE direction — our pointer
// reaching a kit's libc++ delete — would crash; kits therefore must not
// free/resize engine-owned containers (already the C-API-first rule; the real
// fix is a shared engine core dylib, tracked in Future Work).

#include <cstddef>
#include <cstdint>

namespace mem {

// Extend freely; keep kTagNames in mem.cpp in sync.
enum class Tag : uint8_t {
    Core = 0,     // untagged engine allocations (default scope)
    Frame,        // per-frame transient (FrameArena backing)
    Assets,       // import/cook/loader CPU-side data
    Rendering,    // bgfx/bx + renderer-side buffers
    Animation,    // ozz runtime + skeleton/clip registries
    Physics,      // Jolt
    Scripting,    // Lua states + script host
    ECS,          // flecs
    Audio,        // miniaudio
    Jobs,         // the scheduler's queues, job blocks and scratch
    Editor,       // ImGui + editor-only state
    Nav,          // the Detour navmesh and query: what a bake leaves behind
    Sim,          // the tick's command/intent buffers and the command ring
    Replay,       // takes: recording, a loaded take, encode/decode
    Platform,     // the window backend's own allocations (SDL3, WO-102)
    NavBake,      // Recast's build scratch: empty once a bake ends, so its
                  // blocks hold nothing the navmesh needs and trim() frees them
    Count
};
const char* tagName(Tag t);

// ── Explicit allocation API ─────────────────────────────────────────────────
// tag defaults to the current MEM_SCOPE (Tag::Core at the bottom of stack).
void* alloc(size_t size, size_t align = alignof(max_align_t));
void* alloc(size_t size, size_t align, Tag tag);
void  free(void* p);
// realloc keeps at least alignof(max_align_t), as std::realloc does. With `align`,
// the grown block keeps that alignment: pass what the block was allocated with
// when it was more (Jolt's 16-byte types, SIMD data). It used to reallocate at 8,
// so a grown array of 16-byte-aligned elements landed on 8-byte boundaries:
// tolerated by ARM, a segfault in SSE code on x86-64 (WO-038).
void* realloc(void* p, size_t newSize);   // foreign pointers forwarded to std
void* realloc(void* p, size_t newSize, size_t align);
bool  owns(void* p);                      // registry hit?
size_t allocSize(void* p);                // usable size; 0 if foreign/null

// ── Tag scopes (thread-local stack) ─────────────────────────────────────────
Tag currentTag();
void pushTag(Tag t);
void popTag();

struct ScopedTag {
    explicit ScopedTag(Tag t) { pushTag(t); }
    ~ScopedTag() { popTag(); }
    ScopedTag(const ScopedTag&)            = delete;
    ScopedTag& operator=(const ScopedTag&) = delete;
};
#define MEM_SCOPE_CONCAT2(a, b) a##b
#define MEM_SCOPE_CONCAT(a, b)  MEM_SCOPE_CONCAT2(a, b)
#define MEM_SCOPE(tag) ::mem::ScopedTag MEM_SCOPE_CONCAT(_memScope, __LINE__)(tag)

// ── Memory the SYSTEM's C++ library will free ───────────────────────────────
// Routed global new hands out engine memory. That is right for everything the
// engine's own code frees. A few objects are made by `new` in inline library
// code here and deleted INSIDE the system's C++ library, which uses the system
// allocator: the bookkeeping std::thread makes for each thread, freed at
// thread exit. In a program that links the engine statically the engine's
// operator delete replaces the system's and it works. In a shared library
// (libeng) nothing can replace it, and the process aborted with "pointer being
// freed was not allocated".
//
// While one of these is alive on a thread, global new on THAT thread uses the
// system allocator. Everything else stays in the engine's heaps. The engine's
// own threads no longer use std::thread (core/thread_start.h starts them
// through src/core/os); only code that must, the hid module, holds one.
//
// 2026-12-02: this covered ONE case of a general fault. A Release libeng
// aborted the same way inside std::string, which libc++ grows out of line, so
// any std type can cross. libeng now defines its own global new on the system
// allocator (capi/eng_global_new.cpp) and engine-heap memory never reaches
// libc++ there. In a program that links the engine statically the engine's
// delete is the process's, so the scope is no longer load-bearing anywhere; it
// stays until it is removed on its own, with the audit rule that names it.
struct SystemNewScope {
    SystemNewScope();
    ~SystemNewScope();
    SystemNewScope(const SystemNewScope&)            = delete;
    SystemNewScope& operator=(const SystemNewScope&) = delete;
};
bool systemNewActive();
// The scope's depth on this thread, read by global new (core/global_new.cpp).
// Defined in mem_counters.cpp so that using a scope never pulls the engine's
// operator new into an image that defines its own.
extern constinit thread_local int t_systemNewDepth;

// ── Telemetry ───────────────────────────────────────────────────────────────
struct TagStats {
    uint64_t currentBytes;   // live user bytes
    uint64_t peakBytes;
    uint64_t allocCount;     // lifetime
    uint64_t freeCount;
    uint64_t budgetBytes;    // 0 = no budget; exceeding logs a warning once
};
TagStats stats(Tag t);
void     setBudget(Tag t, uint64_t bytes);
uint64_t mappedBytes();      // total OS memory held (blocks + large)
uint64_t mapEventCount();    // lifetime mmap calls — THE syscall metric
// Give back the pages of every pool block that is empty and has had nothing
// allocated in it since before the previous trim(); the blocks stay mapped and
// in their pools. Returns the
// bytes given back. Called about once a second by the runtime: a block that
// empties and refills within an interval is never touched, so a steady frame
// makes no system call, and memory a system needed once (a navmesh bake, a
// level load) is not held for the rest of the run.
uint64_t trim();
void     logStats(const char* label);   // one-line-per-active-tag dump

// Optional explicit warmup (EngineRuntime::init calls it to pay first-touch
// costs at boot and to apply default budgets). Safe to skip — everything
// lazy-initializes.
void init();
void shutdown();   // report-only (see LIFECYCLE above)

} // namespace mem
