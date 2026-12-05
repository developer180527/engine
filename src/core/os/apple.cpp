// ── os, Apple: the lock, thread classes, the executable, the machine (WO-021) ─
#if defined(__APPLE__)

#include "core/os/os_memory.h"
#include "core/os/os_system.h"
#include "core/thread_qos.h"

#include <cstdint>
#include <string>
#include <system_error>

#include <mach-o/dyld.h>     // _NSGetExecutablePath
#include <os/lock.h>
#include <pthread.h>         // pthread_self, which pthread_get_qos_class_np needs
#include <pthread/qos.h>
#include <sys/sysctl.h>

namespace engine::os {

// os_unfair_lock: OS_UNFAIR_LOCK_INIT is all zero, it has no destroy call, and
// it is what Apple's own malloc locks with. A zero pthread_mutex_t is not a
// mutex on Apple (its initializer carries a signature), which is why the
// allocator does not use one here.
static_assert(sizeof(os_unfair_lock) <= sizeof(RawMutex::storage), "RawMutex too small");
void lock(RawMutex& m) noexcept   { os_unfair_lock_lock(reinterpret_cast<os_unfair_lock_t>(m.storage)); }
void unlock(RawMutex& m) noexcept { os_unfair_lock_unlock(reinterpret_cast<os_unfair_lock_t>(m.storage)); }

std::filesystem::path executablePath() noexcept {
    try {
        // Needs a buffer of the exact size; on overflow it returns non-zero and
        // writes the size it needs.
        uint32_t size = 1024;
        std::string buf(size, '\0');
        if (_NSGetExecutablePath(buf.data(), &size) != 0) {
            buf.assign(size, '\0');
            if (_NSGetExecutablePath(buf.data(), &size) != 0) return {};
        }
        buf.resize(std::char_traits<char>::length(buf.c_str()));
        std::error_code ec;
        auto c = std::filesystem::canonical(buf, ec);
        return ec ? std::filesystem::path{} : c;
    } catch (...) {
        return {};
    }
}

uint64_t physicalMemoryBytes() noexcept {
    uint64_t bytes = 0;
    size_t len = sizeof(bytes);
    return sysctlbyname("hw.memsize", &bytes, &len, nullptr, 0) == 0 ? bytes : 0;
}

// A spawned child does not inherit its parent's demoted class; this demotes
// the calling (main) thread, and threads it starts take their own class.
bool backgroundThisProcess() noexcept {
    return pthread_set_qos_class_self_np(QOS_CLASS_UTILITY, 0) == 0;
}

}  // namespace engine::os

// ── Thread classes (core/thread_qos.h) ───────────────────────────────────────
// Apple is the one OS that reports a thread's class faithfully.
namespace engine::qos {

bool setForCurrentThread(Class c) {
    qos_class_t q = QOS_CLASS_USER_INITIATED;
    switch (c) {
        case Class::Interactive:  q = QOS_CLASS_USER_INTERACTIVE; break;
        case Class::Initiated:    q = QOS_CLASS_USER_INITIATED;   break;
        case Class::Utility:      q = QOS_CLASS_UTILITY;          break;
        case Class::Unclassified: return false;   // read-only; see the enum
    }
    return pthread_set_qos_class_self_np(q, 0) == 0;
}

Class currentThreadClass() {
    qos_class_t q = QOS_CLASS_UNSPECIFIED;
    if (pthread_get_qos_class_np(pthread_self(), &q, nullptr) != 0) return Class::Unclassified;
    switch (q) {
        case QOS_CLASS_USER_INTERACTIVE: return Class::Interactive;
        case QOS_CLASS_USER_INITIATED:   return Class::Initiated;
        case QOS_CLASS_UTILITY:
        case QOS_CLASS_BACKGROUND:       return Class::Utility;
        // QOS_CLASS_DEFAULT (21) is what pthread_create hands out: below the
        // main thread's USER_INTERACTIVE (33). Reporting it as Unclassified is
        // what lets a test tell "we set this" from "nobody did".
        default:                         return Class::Unclassified;
    }
}

bool classIsObservable() { return true; }

}  // namespace engine::qos

#endif  // __APPLE__
