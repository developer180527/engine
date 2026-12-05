// ── os, Linux (and Android): the lock, thread classes, the executable (WO-021) ─
#if defined(__linux__)

#include "core/os/os_memory.h"
#include "core/os/os_system.h"
#include "core/thread_qos.h"

#include <cerrno>
#include <cstdint>
#include <system_error>

#include <pthread.h>
#include <sys/resource.h>
#include <sys/syscall.h>
#include <unistd.h>

namespace engine::os {

// glibc, musl and bionic all define PTHREAD_MUTEX_INITIALIZER as all zero, so
// RawMutex's zero bytes are an unlocked default mutex.
static_assert(sizeof(pthread_mutex_t) <= sizeof(RawMutex::storage), "RawMutex too small");
static_assert(alignof(pthread_mutex_t) <= alignof(RawMutex), "RawMutex under-aligned");
void lock(RawMutex& m) noexcept   { ::pthread_mutex_lock(reinterpret_cast<pthread_mutex_t*>(m.storage)); }
void unlock(RawMutex& m) noexcept { ::pthread_mutex_unlock(reinterpret_cast<pthread_mutex_t*>(m.storage)); }

std::filesystem::path executablePath() noexcept {
    try {
        std::error_code ec;
        auto c = std::filesystem::canonical("/proc/self/exe", ec);
        return ec ? std::filesystem::path{} : c;
    } catch (...) {
        return {};
    }
}

uint64_t physicalMemoryBytes() noexcept {
    const long pages = ::sysconf(_SC_PHYS_PAGES), size = ::sysconf(_SC_PAGE_SIZE);
    return pages > 0 && size > 0 ? (uint64_t)pages * (uint64_t)size : 0;
}

// nice() applies to the calling thread on Linux; threads started after it
// inherit it, which is why it comes first in main().
bool backgroundThisProcess() noexcept {
    errno = 0;
    return ::nice(10) != -1 || errno == 0;
}

}  // namespace engine::os

// ── Thread classes (core/thread_qos.h) ───────────────────────────────────────
// Linux has no read-back that matches what was written, so the getter echoes
// the setter, per thread.
namespace engine::qos {
namespace { thread_local Class t_last = Class::Unclassified; }

bool setForCurrentThread(Class c) {
    if (c == Class::Unclassified) return false;   // read-only; see the enum
    t_last = c;
    // Raising nice needs privileges we will not have, so Interactive is a no-op
    // rather than a failure: a warning on every boot for something working as
    // intended helps nobody.
    int nice = 0;
    switch (c) {
        case Class::Interactive:  return true;
        case Class::Initiated:    nice = 0;  break;
        case Class::Utility:      nice = 10; break;
        case Class::Unclassified: return false;
    }
    // PRIO_PROCESS with a TID is per THREAD on Linux. 0 would nice the whole
    // process, demoting the main thread with the pool.
    const auto tid = static_cast<id_t>(::syscall(SYS_gettid));
    return ::setpriority(PRIO_PROCESS, tid, nice) == 0;
}

Class currentThreadClass() { return t_last; }
bool classIsObservable() { return false; }

}  // namespace engine::qos

#endif  // __linux__
