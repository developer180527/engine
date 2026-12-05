// ── os: an OS with no implementation fails here, with its to-do list (WO-021) ─
// Each family file compiles to nothing off its own OS, so without this a new
// port would fail at link time naming one symbol at a time. Every line below
// is also a row of docs/process/porting.md.
#include "core/os_family.h"

#if !defined(_WIN32) && !ENGINE_OS_POSIX
#  error "port: src/core/os/os_memory.h: page size, aligned map/unmap, a zero-initialised lock"
#  error "port: src/core/os/os_system.h: shared libraries, process id, child processes, sleep"
#  error "port: core/thread_stack.h: a thread whose stack size can be set"
#endif
#if !defined(_WIN32) && !defined(__APPLE__) && !defined(__linux__)
#  error "port: src/core/os/os_memory.h: RawMutex lock and unlock (posix.cpp does not; see apple.cpp, linux.cpp)"
#  error "port: core/thread_qos.h: thread classes for the OS scheduler"
#  error "port: src/core/os/os_system.h: executablePath, physicalMemoryBytes, backgroundThisProcess"
#endif
