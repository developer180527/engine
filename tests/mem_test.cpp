// ── mem_test — memory manager regression gauntlet ───────────────────────────
// Exercises every path in mem:: (core/memory/): TLSF small allocs, large
// direct mappings, alignment, MEM_SCOPE attribution, realloc semantics,
// FOREIGN pointer fallback (malloc'd memory through mem::free — the kit/
// pre-routing safety net), cross-thread free, and a churn loop that must
// return to baseline with ZERO heap growth (the syscall-minimization
// invariant). Exits non-zero on the first failure.
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstddef>
#include <cstring>
#include <new>
#include <thread>
#if !defined(_WIN32)
#include <sys/mman.h>
#endif
#include <vector>

#include "core/memory/mem.h"

static int  g_failures = 0;

// ── Post-main gauntlet ──────────────────────────────────────────────────────
// Static destructors run AFTER main() and may allocate/free through the
// routed global new/delete — the cmd+q crash class: heaps with std::mutex
// members died at static destruction and the next lock() threw. With the
// immortal (trivially-destructible) locks this must work; if it regresses,
// this destructor crashes the process and the harness sees a bad exit code.
struct PostMainAllocProbe {
    ~PostMainAllocProbe() {
        volatile int* p = new int[256];
        p[0] = 42; p[255] = 7;
        delete[] p;
        std::printf("  ok    post-main static-destructor allocation survives\n");
    }
} g_postMainProbe;
#define CHECK(cond, ...) do {                                        \
    if (!(cond)) {                                                   \
        std::printf("  FAIL  " __VA_ARGS__);                         \
        std::printf("  (%s:%d)\n", __FILE__, __LINE__);              \
        ++g_failures;                                                \
    } else {                                                         \
        std::printf("  ok    " __VA_ARGS__);                         \
        std::printf("\n");                                           \
    }                                                                \
} while (0)

int main() {
    // Unbuffered: ctest redirects stdout, which makes it block-buffered,
    // and a test killed on timeout loses everything still in the buffer.
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    std::printf("mem_test: memory manager gauntlet\n");

    // ── Basic alloc/free + ownership ────────────────────────────────────────
    {
        void* p = mem::alloc(128, 16, mem::Tag::Core);
        CHECK(p != nullptr, "small alloc returns memory");
        CHECK(mem::owns(p), "small alloc is registry-owned");
        CHECK(mem::allocSize(p) >= 128, "allocSize covers request");
        std::memset(p, 0xAB, 128);
        mem::free(p);
    }

    // ── Alignment (TLSF memalign + over-aligned large) ──────────────────────
    {
        for (size_t a : {8u, 16u, 64u, 256u, 4096u}) {
            void* p = mem::alloc(100, a, mem::Tag::Core);
            CHECK(((uintptr_t)p & (a - 1)) == 0, "alignment %zu honored", a);
            mem::free(p);
        }
    }

    // ── MEM_SCOPE attribution ───────────────────────────────────────────────
    {
        const uint64_t before = mem::stats(mem::Tag::Assets).currentBytes;
        void* p;
        {
            MEM_SCOPE(mem::Tag::Assets);
            CHECK(mem::currentTag() == mem::Tag::Assets, "scope tag active");
            p = mem::alloc(10000, 16);   // no explicit tag: reads the scope
        }
        CHECK(mem::currentTag() == mem::Tag::Core, "scope pops to Core");
        const uint64_t during = mem::stats(mem::Tag::Assets).currentBytes;
        CHECK(during >= before + 10000, "scoped alloc lands in Assets heap");
        mem::free(p);
        CHECK(mem::stats(mem::Tag::Assets).currentBytes == before,
              "Assets returns to baseline after free");
    }

    // ── Large allocation (direct 2MB-aligned mapping) ───────────────────────
    {
        const uint64_t mapped0 = mem::mappedBytes();
        void* p = mem::alloc(8 * 1024 * 1024, 16, mem::Tag::Assets);
        CHECK(p != nullptr, "8MB large alloc");
        CHECK(mem::owns(p), "large alloc is registry-owned");
        CHECK(mem::allocSize(p) == 8 * 1024 * 1024, "large allocSize exact");
        std::memset(p, 0xCD, 8 * 1024 * 1024);   // touch every page
        CHECK(mem::mappedBytes() > mapped0, "large alloc mapped new memory");
        mem::free(p);
        CHECK(mem::mappedBytes() == mapped0, "large free returns mapping to OS");
    }

    // ── Realloc: grow preserves contents, shrink keeps in place ─────────────
    {
        char* p = (char*)mem::alloc(64, 8, mem::Tag::Core);
        std::memcpy(p, "0123456789", 10);
        char* q = (char*)mem::realloc(p, 300000);   // grow (stays sub-large)
        CHECK(q && std::memcmp(q, "0123456789", 10) == 0,
              "realloc grow preserves contents");
        char* r = (char*)mem::realloc(q, 32);
        CHECK(r == q, "realloc shrink keeps the block in place");
        mem::free(r);
    }

    // ── Realloc keeps alignment (WO-038) ───────────────────────────────────
    // It reallocated at 8. Jolt grows arrays of 16-byte-aligned types through
    // realloc, so its CharacterVirtual contacts landed on 8-byte boundaries:
    // tolerated on arm64, a segfault in SSE code on x86-64. Many sizes, because
    // whether a given TLSF block happens to be 16-aligned depends on placement.
    {
        int plain = 0, explicit16 = 0, explicit64 = 0;
        void* a = mem::alloc(24, 16, mem::Tag::Physics);
        void* b = mem::alloc(24, 16, mem::Tag::Physics);
        void* c = mem::alloc(24, 64, mem::Tag::Physics);
        for (size_t n = 40; n < 20000; n = n * 5 / 4 + 8) {
            a = mem::realloc(a, n);
            b = mem::realloc(b, n, 16);
            c = mem::realloc(c, n, 64);
            plain      += ((uintptr_t)a % alignof(std::max_align_t)) != 0;
            explicit16 += ((uintptr_t)b % 16) != 0;
            explicit64 += ((uintptr_t)c % 64) != 0;
        }
        CHECK(plain == 0, "realloc keeps alignof(max_align_t), as std::realloc does (%d misaligned)", plain);
        CHECK(explicit16 == 0, "realloc(p, n, 16) keeps 16-byte alignment (%d misaligned)", explicit16);
        CHECK(explicit64 == 0, "realloc(p, n, 64) keeps 64-byte alignment (%d misaligned)", explicit64);
        c = mem::realloc(c, 16, 64);
        CHECK(((uintptr_t)c % 64) == 0, "and a shrink keeps it too");
        mem::free(a); mem::free(b); mem::free(c);
    }

    // ── A foreign pointer beside a short large block is still foreign ───────
    // A 1.2 MB large block maps only what it needs; the rest of its 2MB window
    // belongs to the OS. Memory mapped there masked down to the block's base,
    // passed the registry, and freeing it unmapped the engine's block.
#if !defined(_WIN32)
    {
        const size_t sz = 1200 * 1024;
        char* big = (char*)mem::alloc(sz, 16, mem::Tag::Assets);
        const uintptr_t base = (uintptr_t)big & ~uintptr_t((1u << 21) - 1);
        void* want = (void*)(base + (1u << 21) - 64 * 1024);
        // A HINT, not MAP_FIXED. MAP_FIXED replaces whatever is already mapped
        // there without saying so, and on Linux arm64 that address often held
        // the process's own memory: the test clobbered it, then unmapped it,
        // and the process crashed at exit about one run in three (nightly
        // 2026-11-20 on; reproduced in a Debian arm64 container). With a hint
        // the kernel gives that address only if it is free.
        void* other = mmap(want, 64 * 1024, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
        if (other == MAP_FAILED) other = nullptr;
        if (other == want) {
            CHECK(!mem::owns((char*)other + 128), "a pointer in that tail is foreign");
            CHECK(mem::allocSize((char*)other + 128) == 0, "and has no engine size");
        } else {
            std::printf("  skip  the large block's tail was not free to map here; the foreign-tail check did not run\n");
        }
        CHECK(mem::owns(big) && mem::allocSize(big) == sz, "the large block itself is still owned");
        big[0] = 1; big[sz - 1] = 2;
        if (other) munmap(other, 64 * 1024);
        mem::free(big);
    }
#endif

    // ── Sizes nothing can satisfy are refused, not wrapped ─────────────────
    {
        CHECK(mem::alloc(SIZE_MAX - 4, 8, mem::Tag::Core) == nullptr,
              "alloc(SIZE_MAX-4) is refused (it returned a 24-byte block)");
        CHECK(mem::alloc(SIZE_MAX - 100, 8, mem::Tag::Core) == nullptr,
              "alloc(SIZE_MAX-100) is refused (it crashed in the allocator)");
#if !defined(ENGINE_MEM_ROUTE) || ENGINE_MEM_ROUTE   // a heap sanitizer owns new and aborts on this
        bool threw = false;
        // The pointer escapes to a volatile: an unused `new` may be removed by
        // the optimiser (it was, in Release), and then nothing throws.
        static char* volatile g_sink = nullptr;
        try { volatile size_t n = SIZE_MAX - 64; g_sink = new char[n]; }
        catch (const std::bad_alloc&) { threw = true; }
        CHECK(threw, "new char[SIZE_MAX-64] throws std::bad_alloc");
#endif
    }

    // ── mem::SystemNewScope: what the system's C++ library will free ────────
#if !defined(ENGINE_MEM_ROUTE) || ENGINE_MEM_ROUTE   // not routed under a heap sanitizer
    {
        int* mine = new int(1);
        CHECK(mem::owns(mine), "global new is the engine's heap");
        int* theirs = nullptr;
        { mem::SystemNewScope s; theirs = new int(2); CHECK(mem::systemNewActive(), "scope is active"); }
        CHECK(!mem::owns(theirs), "inside SystemNewScope global new is the system allocator");
        CHECK(!mem::systemNewActive(), "and the scope ends");
        int* again = new int(3);
        CHECK(mem::owns(again), "after it, the engine's heap again");
        delete mine; delete theirs; delete again;   // delete handles both
    }
#endif

    // ── Foreign pointers: the kit / pre-routing safety net ──────────────────
    {
        void* m = std::malloc(64);
        CHECK(!mem::owns(m), "malloc'd pointer is foreign");
        mem::free(m);   // must forward to std::free, not crash
        CHECK(true, "foreign free forwards to std::free");
        char* s = (char*)std::malloc(16);
        std::memcpy(s, "hello", 6);
        s = (char*)mem::realloc(s, 4096);
        CHECK(s && std::memcmp(s, "hello", 6) == 0,
              "foreign realloc forwards to std::realloc");
        std::free(s);
    }

    // ── Cross-thread: alloc on worker, free on main (and reverse) ───────────
    {
        void* fromWorker = nullptr;
        void* toWorker   = mem::alloc(512, 16, mem::Tag::Jobs);
        std::thread t([&] {
            fromWorker = mem::alloc(512, 16, mem::Tag::Jobs);
            mem::free(toWorker);
        });
        t.join();
        CHECK(fromWorker && mem::owns(fromWorker), "worker-thread alloc owned");
        mem::free(fromWorker);
        CHECK(true, "cross-thread alloc/free both directions");
    }

    // ── Churn: steady state must not grow the heap (syscall invariant) ──────
    {
        // Warm the Core heap with the worst case of the loop below…
        std::vector<void*> warm;
        for (int i = 0; i < 512; ++i)
            warm.push_back(mem::alloc(1024 + (i * 37) % 4096, 16, mem::Tag::Core));
        for (void* p : warm) mem::free(p);

        const uint64_t maps0 = mem::mapEventCount();
        const uint64_t live0 = mem::stats(mem::Tag::Core).currentBytes;
        for (int frame = 0; frame < 1000; ++frame) {
            void* ptrs[64];
            for (int i = 0; i < 64; ++i)
                ptrs[i] = mem::alloc(64 + (i * 97 + frame * 13) % 2048, 16,
                                     mem::Tag::Core);
            for (int i = 0; i < 64; ++i) mem::free(ptrs[i]);
        }
        CHECK(mem::mapEventCount() == maps0,
              "64k-alloc churn: ZERO heap growth (no syscalls)");
        CHECK(mem::stats(mem::Tag::Core).currentBytes == live0,
              "churn returns to live baseline");
    }

    // ── Budgets: soft warning fires (visually) without failing ──────────────
    {
        mem::setBudget(mem::Tag::Audio, 1024);
        void* p = mem::alloc(4096, 16, mem::Tag::Audio);   // exceeds → warns
        mem::free(p);
        mem::setBudget(mem::Tag::Audio, 0);
        CHECK(true, "budget warning path exercised (see [mem] line above)");
    }

    // ── Global new routing (this binary links the routed overrides) ─────────
    // ENGINE_MEM_ROUTE is 0 in the heap-sanitizer lanes: ASan/LSan need
    // allocations to keep SYSTEM provenance, or a use-after-free inside a
    // recycled TLSF pool block is invisible to them. The root CMakeLists flips
    // it automatically, so this assertion has to know which world it is in —
    // it FAILED the first time the ASan lane was ever run, which is the whole
    // argument for running the lane.
    //
    // Both branches assert something real. Routed: the container's storage is
    // registry-owned, which is what makes std containers land in tagged heaps
    // with zero rewrites. Unrouted: the pointer is FOREIGN and mem::free must
    // still accept it, which is the property that lets the switch be flipped at
    // all without mismatching an existing pointer.
    {
        auto* v = new std::vector<int>();
        v->resize(100000);
#if defined(ENGINE_MEM_ROUTE) && ENGINE_MEM_ROUTE == 0
        CHECK(!mem::owns(v->data()),
              "ENGINE_MEM_ROUTE=0: std::vector storage is FOREIGN, so the heap "
              "sanitizer owns it");
#else
        CHECK(mem::owns(v->data()), "std::vector storage routed to mem::");
#endif
        delete v;
    }

    // ── A shrinking LARGE realloc must correct the accounting ───────────────
    // Large blocks are charged at the REQUESTED size, and the in-place shrink
    // path used to return without updating it — so stats over-reported until the
    // free, and allocSize() claimed more than the caller owned. Pool blocks are
    // charged at tlsf_block_size() and must NOT change, so both are asserted:
    // the fix has to touch one and leave the other alone.
    {
        const uint64_t live0 = mem::stats(mem::Tag::Core).currentBytes;
        void* big = mem::alloc(4u << 20, 8, mem::Tag::Core);        // large: 4 MB
        CHECK(big && mem::allocSize(big) == (4u << 20),
              "a 4 MB block reports its requested size (%zu)", mem::allocSize(big));
        const uint64_t liveBig = mem::stats(mem::Tag::Core).currentBytes;
        CHECK(liveBig >= live0 + (4u << 20), "and is charged to the tag");

        void* small = mem::realloc(big, 1u << 20);                 // shrink to 1 MB
        CHECK(small == big, "a large shrink keeps the block in place");
        CHECK(mem::allocSize(small) == (1u << 20),
              "allocSize follows the shrink (%zu, expected %u)",
              mem::allocSize(small), 1u << 20);
        CHECK(mem::stats(mem::Tag::Core).currentBytes <= liveBig - (3u << 20),
              "and the tag is credited the 3 MB given back (%llu -> %llu)",
              (unsigned long long)liveBig,
              (unsigned long long)mem::stats(mem::Tag::Core).currentBytes);
        mem::free(small);
        CHECK(mem::stats(mem::Tag::Core).currentBytes == live0,
              "a shrink then free balances exactly, with no double-credit (%llu vs %llu)",
              (unsigned long long)mem::stats(mem::Tag::Core).currentBytes,
              (unsigned long long)live0);

        // The pool case, which must be left alone: same block, same accounting.
        const uint64_t poolBefore = mem::stats(mem::Tag::Core).currentBytes;
        void* a = mem::alloc(4096, 8, mem::Tag::Core);
        const uint64_t withA = mem::stats(mem::Tag::Core).currentBytes;
        void* b = mem::realloc(a, 64);
        CHECK(b == a && mem::stats(mem::Tag::Core).currentBytes == withA,
              "a POOL shrink changes nothing: TLSF still holds the same block");
        mem::free(b);
        CHECK(mem::stats(mem::Tag::Core).currentBytes == poolBefore,
              "and it still balances on free");
    }

    // ── A non-power-of-two alignment is REFUSED, not masked ─────────────────
    // Reachable from outside the engine: engineMemAlloc forwards a kit's align
    // straight through. The masks in the allocator are only correct for powers of
    // two, and a bad one can hand back a pointer overlapping its own header.
    {
        CHECK(mem::alloc(64, 24, mem::Tag::Core) == nullptr,
              "align=24 is refused");
        CHECK(mem::alloc(64, 3, mem::Tag::Core) == nullptr, "align=3 is refused");
        void* ok = mem::alloc(64, 64, mem::Tag::Core);
        CHECK(ok && ((uintptr_t)ok % 64) == 0,
              "...while a real power of two still works and is aligned");
        mem::free(ok);
    }

    // ── MEM_SCOPE deeper than the stack must not corrupt OUTER scopes ────────
    // A dropped push used to leave the matching pop consuming an outer frame, so
    // every allocation in the ENCLOSING scope was misattributed from then on —
    // the imbalance propagated outward and the last pop clamped at zero, hiding
    // it. Nest past the limit and assert the tag we come back to.
    {
        MEM_SCOPE(mem::Tag::Assets);
        CHECK(mem::currentTag() == mem::Tag::Assets, "outer scope is Assets");
        {
            // 40 levels against a 16-deep stack: 24 pushes get dropped.
            struct Nest {
                static void go(int depth) {
                    if (depth == 0) return;
                    MEM_SCOPE(mem::Tag::Physics);
                    go(depth - 1);
                }
            };
            Nest::go(40);
        }
        CHECK(mem::currentTag() == mem::Tag::Assets,
              "after 40 nested scopes unwind, the OUTER tag is intact (got '%s')",
              mem::tagName(mem::currentTag()));
        void* p = mem::alloc(128, 8);
        CHECK(mem::owns(p), "and allocation still works in the restored scope");
        mem::free(p);
    }

    mem::logStats("mem_test end");
    // ── Budgets are SOFT, and that is a contract, not an omission ──────────
    // EngineConfig::memBudgetMB reaches mem::setBudget at boot. What it does
    // NOT do is enforce: exceeding a tag's ceiling logs once and the allocation
    // still succeeds. A test is the right place to pin that, because "the
    // budget did nothing" and "the budget is soft" look identical from outside
    // and only one of them is the design.
    //
    // Deliberately different from the TEXTURE budget wired the same week, which
    // really does evict. Two things called "budget" in one config, one of which
    // frees memory and one of which does not, is exactly the pair worth having
    // an assertion between.
    {
        std::printf("\n-- soft budgets --\n");
        constexpr mem::Tag kTag = mem::Tag::Nav;   // quiet in this test process

        mem::setBudget(kTag, 1);                   // one byte
        CHECK(mem::stats(kTag).budgetBytes == 1,
              "the budget is recorded (%llu)",
              (unsigned long long)mem::stats(kTag).budgetBytes);

        void* p = mem::alloc(64 * 1024, alignof(max_align_t), kTag);
        CHECK(p != nullptr,
              "an allocation 65536x over the ceiling still SUCCEEDS — the "
              "budget reports, it does not enforce, and nothing fails an "
              "allocation to honour a number in a config file");
        CHECK(mem::stats(kTag).currentBytes >= 64 * 1024,
              "and the bytes are counted against the tag regardless (%llu)",
              (unsigned long long)mem::stats(kTag).currentBytes);
        mem::free(p);

        mem::setBudget(kTag, 0);
        CHECK(mem::stats(kTag).budgetBytes == 0, "0 clears the budget");
    }

    // ── trim(): an empty block gives its pages back, a used one does not ────
    // A block qualifies when it is empty and nothing has been allocated in it
    // since before the previous trim. A block with one live allocation keeps
    // every byte, and a block given back still serves allocations: it stays
    // mapped and in its pool.
    {
        std::printf("\n-- trim --\n");
        constexpr mem::Tag kTag = mem::Tag::NavBake;   // nothing else here bakes
        std::vector<void*> ps;
        for (int i = 0; i < 24; ++i) {                 // 1.5 MB: one 2 MB block
            ps.push_back(mem::alloc(64 * 1024, alignof(max_align_t), kTag));
            std::memset(ps.back(), 0xAB, 64 * 1024);
        }
        // Same tag, same thread: the same block as the 24.
        unsigned char* keep = (unsigned char*)mem::alloc(4096, alignof(max_align_t), kTag);
        std::memset(keep, 0x5A, 4096);
        for (void* p : ps) mem::free(p);
        mem::trim();
        mem::trim();
        bool intact = true;
        for (int i = 0; i < 4096; ++i) intact &= keep[i] == 0x5A;
        CHECK(intact, "a block with one live allocation keeps its bytes through trims");

        mem::free(keep);
        const uint64_t mapped = mem::mappedBytes();
        // Nothing was allocated in it since before the trims above, so the
        // first trim after the last free may already take it.
        const uint64_t given = mem::trim() + mem::trim();
        CHECK(given >= 1024 * 1024,
              "an empty block with no allocation for a whole interval gives its pages back (%llu bytes)",
              (unsigned long long)given);
        CHECK(mem::mappedBytes() == mapped, "and stays mapped: trim is not an unmap");
        void* again = mem::alloc(64 * 1024, alignof(max_align_t), kTag);
        CHECK(again && mem::owns(again), "a block given back still allocates");
        std::memset(again, 0xCD, 64 * 1024);
        CHECK(((unsigned char*)again)[64 * 1024 - 1] == 0xCD, "and its memory is writable");
        mem::free(again);
    }

    if (g_failures) {
        std::printf("mem_test: FAIL — %d failure(s)\n", g_failures);
        return 1;
    }
    std::printf("mem_test: PASS — all paths green\n");
    return 0;
}
