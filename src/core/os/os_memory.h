#pragma once
// ── os memory — address space and the allocator's own lock (WO-021) ──────────
//
// The memory manager (core/memory/mem.cpp) sits under the global operator new,
// so nothing here may allocate through it: no std::string, no containers, no
// exceptions. Implemented once per OS family in src/core/os/<family>.cpp; this
// header includes no OS header, and audit rule OS-02 keeps it that way.
#include <cstddef>

namespace engine::os {

// The OS page size in bytes. Never 0.
size_t pageSize() noexcept;

// `size` bytes of read/write memory whose first byte is aligned to `alignment`
// (a power of two, at least the page size). Zero-filled. `base` is the aligned
// block; `raw` is what goes back to unmapAligned with the same `size`. They
// differ on Windows, which can release only a whole reservation; POSIX trims
// the over-allocation, so there they are equal. {nullptr, nullptr} on failure.
struct Region {
    void* base;
    void* raw;
};
Region mapAligned(size_t size, size_t alignment) noexcept;
void   unmapAligned(void* raw, size_t size) noexcept;
// Give the pages of [addr, addr + size) back to the OS and leave the range
// mapped. Their contents are undefined afterwards (zeros on POSIX, where the
// next touch takes a fresh zero page; Windows may keep old bytes).
// For memory whose contents nobody needs any more but whose address must stay
// valid (an empty pool block of the allocator). `addr` and `size` are
// page-aligned and inside one region from mapAligned. False if the OS refused,
// in which case the range is unchanged.
bool   discardPages(void* addr, size_t size) noexcept;

// A lock that needs no constructor and no destructor: all zero bytes is an
// unlocked lock, on every OS (Apple's os_unfair_lock, Linux's pthread_mutex_t,
// Windows's SRWLOCK). The allocator's locks are taken by destructors of other
// statics after main() returns, so a lock with a real destructor (std::mutex)
// would already be gone. Not recursive.
struct RawMutex {
    alignas(16) unsigned char storage[64];
};
void lock(RawMutex& m) noexcept;
void unlock(RawMutex& m) noexcept;

}  // namespace engine::os
