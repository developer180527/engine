// ── libeng's global operator new and delete: the system allocator ───────────
//
// Only in the shared C API library. Every program that links the engine
// statically takes core/global_new.cpp instead, which routes into the tagged
// heaps; that works there because the program's operator delete is the
// process's, and the system's C++ library frees through it too.
//
// A shared library cannot do that. Its replacement is private to it (libeng
// exports eng* and nothing else, and exporting the operators did not change
// which ones libc++ calls: tried, WO-070), so libc++.dylib keeps the system's.
// Any std object that one side allocates and the other frees then crosses
// allocators: std::thread's bookkeeping (2026-11-11), and std::string grown
// out of line inside libc++, which aborted a Release libeng at engine start
// (2026-12-02, eng_shared_test). Inlining decides which std members run on
// which side, so it was not one call site but every std type.
//
// So here global new is malloc. It is still counted when ENGINE_MEM_COUNT is
// on; it is not in the tagged heaps. Explicit mem:: allocations still are.
// Delete goes through mem::free, which hands anything it does not own to
// std::free, so a pointer from either allocator is released correctly.
//
// EVERY form is defined here. One left out would make the linker pull
// core/global_new.cpp out of engine_core for it, and with it the rest.
#include "core/mem_counters.h"
#include "core/memory/mem.h"

#include <cstdlib>
#include <new>

namespace {

void* systemAlloc(std::size_t n, std::size_t align) noexcept {
    if (n == 0) n = 1;
    void* p = nullptr;
    if (align <= __STDCPP_DEFAULT_NEW_ALIGNMENT__) {
        p = std::malloc(n);   // malloc's alignment is the default new alignment on every target libeng builds for
    } else if (posix_memalign(&p, align, n) != 0) {
        p = nullptr;
    }
#if ENGINE_MEM_COUNT
    if (p) {
        auto& c = prof::memCounters();
        c.allocCount.fetch_add(1, std::memory_order_relaxed);
        c.allocBytes.fetch_add(n, std::memory_order_relaxed);
    }
#endif
    return p;
}

void systemFree(void* p) noexcept {
#if ENGINE_MEM_COUNT
    if (p) prof::memCounters().freeCount.fetch_add(1, std::memory_order_relaxed);
#endif
    mem::free(p);   // not mem-owned (every pointer from above): std::free
}

void* orThrow(void* p) {
    if (!p) throw std::bad_alloc();
    return p;
}

} // namespace

void* operator new(std::size_t n)   { return orThrow(systemAlloc(n, __STDCPP_DEFAULT_NEW_ALIGNMENT__)); }
void* operator new[](std::size_t n) { return orThrow(systemAlloc(n, __STDCPP_DEFAULT_NEW_ALIGNMENT__)); }
void* operator new(std::size_t n, const std::nothrow_t&) noexcept   { return systemAlloc(n, __STDCPP_DEFAULT_NEW_ALIGNMENT__); }
void* operator new[](std::size_t n, const std::nothrow_t&) noexcept { return systemAlloc(n, __STDCPP_DEFAULT_NEW_ALIGNMENT__); }
void* operator new(std::size_t n, std::align_val_t al)   { return orThrow(systemAlloc(n, (std::size_t)al)); }
void* operator new[](std::size_t n, std::align_val_t al) { return orThrow(systemAlloc(n, (std::size_t)al)); }
void* operator new(std::size_t n, std::align_val_t al, const std::nothrow_t&) noexcept   { return systemAlloc(n, (std::size_t)al); }
void* operator new[](std::size_t n, std::align_val_t al, const std::nothrow_t&) noexcept { return systemAlloc(n, (std::size_t)al); }

void operator delete(void* p) noexcept                       { systemFree(p); }
void operator delete[](void* p) noexcept                     { systemFree(p); }
void operator delete(void* p, std::size_t) noexcept          { systemFree(p); }
void operator delete[](void* p, std::size_t) noexcept        { systemFree(p); }
void operator delete(void* p, const std::nothrow_t&) noexcept   { systemFree(p); }
void operator delete[](void* p, const std::nothrow_t&) noexcept { systemFree(p); }
void operator delete(void* p, std::align_val_t) noexcept     { systemFree(p); }
void operator delete[](void* p, std::align_val_t) noexcept   { systemFree(p); }
void operator delete(void* p, std::size_t, std::align_val_t) noexcept   { systemFree(p); }
void operator delete[](void* p, std::size_t, std::align_val_t) noexcept { systemFree(p); }
void operator delete(void* p, std::align_val_t, const std::nothrow_t&) noexcept   { systemFree(p); }
void operator delete[](void* p, std::align_val_t, const std::nothrow_t&) noexcept { systemFree(p); }
