#include "core/thread_stack.h"

#include "core/os/os_system.h"

namespace engine::threads {

bool runWithStack(size_t bytes, void (*fn)(void*), void* ctx) {
    engine::os::ThreadHandle t;
    if (!engine::os::startThread(bytes, fn, ctx, t)) return false;
    engine::os::joinThread(t);
    return true;
}

}  // namespace engine::threads
