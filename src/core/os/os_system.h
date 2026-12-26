#pragma once
// ── os — what the engine asks of the operating system, said once (WO-021) ────
//
// The engine's code outside src/core/os never includes an OS header (audit rule
// OS-02): it calls these, and each OS family implements them in
// src/core/os/<family>.cpp (posix, apple, linux, win32). Windowing and input
// are the platform backends' (src/runtime/platform, over SDL3); threads
// start in core/thread_start.h, are classified by core/thread_qos.h and given
// a stack by core/thread_stack.h, all three implemented here too. Memory is
// os_memory.h. An OS that implements none of it fails to compile with the list
// (src/core/os/port.cpp, docs/process/porting.md).
//
// os_contract_test holds every function on every CI platform.
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace engine::os {

// ── Shared libraries ─────────────────────────────────────────────────────────
// Symbols resolved at once and kept to the library (RTLD_NOW | RTLD_LOCAL).
// nullptr on failure; libraryError() then says why, on the same thread.
using Library = void*;
Library     openLibrary(const std::filesystem::path& path) noexcept;
void*       librarySymbol(Library lib, const char* name) noexcept;
void        closeLibrary(Library lib) noexcept;
std::string libraryError();

// ── This process ─────────────────────────────────────────────────────────────
unsigned long processId() noexcept;
// This process's user and group ids, for a child that must write files as
// this user (engine_build's build container: docker run -u uid:gid). False
// where the OS has none (Windows).
bool userAndGroupIds(uint32_t& uid, uint32_t& gid) noexcept;
// The running executable, canonical. Empty when the OS cannot say (a masked
// /proc). Never throws: it runs inside static initialisers.
std::filesystem::path executablePath() noexcept;
// Physical memory installed, in bytes; 0 when unknown.
uint64_t physicalMemoryBytes() noexcept;
// Keep this process off the foreground scheduler: a cook or build child. Call
// it first in main(), before any thread starts. false when not applied.
bool backgroundThisProcess() noexcept;
// A hard cap on this process's memory, best effort (RLIMIT_DATA and RLIMIT_AS
// on POSIX). false where a process cannot cap itself: on Windows the parent
// caps a child with a job object before it runs (assetlib's cook dispatch);
// in a build with ASan, TSan or MSan (kCanLimitMemory).
bool limitThisProcessMemory(uint64_t bytes) noexcept;
// A sanitizer reserves terabytes of address space (its shadow), and Linux
// counts that against both limits: a capped sanitized process dies at its
// start (ASan: "Perhaps you're using ulimit -v"). macOS ignores RLIMIT_AS, so
// only Linux showed it (2026-12-22). assetlib's cook dispatch asks the same.
#if defined(__SANITIZE_ADDRESS__) || defined(__SANITIZE_THREAD__)
inline constexpr bool kCanLimitMemory = false;
#elif defined(__has_feature)
#if __has_feature(address_sanitizer) || __has_feature(thread_sanitizer) || __has_feature(memory_sanitizer)
inline constexpr bool kCanLimitMemory = false;
#else
inline constexpr bool kCanLimitMemory = true;
#endif
#else
inline constexpr bool kCanLimitMemory = true;
#endif

// ── Child processes ──────────────────────────────────────────────────────────
// Runs `exe` with `args` (no shell: arguments are never split or expanded),
// its stdout and stderr both written to the file `outputLog`, and waits for it.
struct ProcessResult {
    bool        started  = false;  // false: `error` says why
    bool        exited   = false;  // returned from main or called exit; false: killed
    int         exitCode = -1;     // when `exited`
    std::string error;
};
ProcessResult runProcess(const std::filesystem::path& exe,
                         const std::vector<std::string>& args,
                         const std::filesystem::path& outputLog);

// A child that runs while the caller does other work (WO-131: the editor's
// Build window runs engine_build as one). Its output goes to a file the caller
// reads as it grows: a pipe would have to be drained or the child blocks. The
// child leads its own process group (POSIX) or job object (Windows), so
// stopping it stops every process it started: cmake, the compilers, a cook.
struct Child {
    uintptr_t value = 0;   // pid, or the process handle
    uintptr_t group = 0;   // Windows: the job object
    bool running() const { return value != 0; }
};
struct SpawnOptions {
    std::filesystem::path cwd;         // empty: the caller's
    std::filesystem::path outputLog;   // stdout and stderr, truncated; empty: the caller's
    // Its own group, so stopProcessTree reaches what it starts. runProcess
    // keeps its children in the caller's, so a terminal's Ctrl-C ends them too.
    bool ownGroup = true;
};
bool spawnProcess(const std::filesystem::path& exe, const std::vector<std::string>& args,
                  const SpawnOptions& opt, Child& out, std::string& why);
// Without waiting: true once the child has ended, with `out` filled and the
// Child released (running() false). False while it runs.
bool pollProcess(Child& c, ProcessResult& out);
// Waits for the end; the Child is released.
ProcessResult waitProcess(Child& c);
// Asks the child and everything it started to end (SIGTERM to the group);
// `force` ends them at once (SIGKILL; Windows always ends the job at once).
// Still poll or wait afterwards to release the Child.
void stopProcessTree(const Child& c, bool force) noexcept;

// ── Threads ──────────────────────────────────────────────────────────────────
// Only core/thread_start.h and core/thread_stack.h call these. Starts fn(ctx)
// on a new thread with a stack of `stackBytes`, a reservation: pages are
// committed as they are touched. false: no thread, and fn will not run.
// joinThread waits for it to end and frees it; once per handle.
struct ThreadHandle {
    uintptr_t value = 0;
};
bool startThread(size_t stackBytes, void (*fn)(void*), void* ctx, ThreadHandle& out) noexcept;
void joinThread(ThreadHandle h) noexcept;

// ── Time ─────────────────────────────────────────────────────────────────────
// Sleeps the calling thread for `ns` nanoseconds, as finely as the OS allows
// (Windows's default sleep is 15.6 ms coarse; a high-resolution timer is used).
void sleepFor(int64_t ns) noexcept;

}  // namespace engine::os
