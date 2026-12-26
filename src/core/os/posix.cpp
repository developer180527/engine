// ── os, POSIX family: what macOS and Linux share (WO-021) ───────────────────
// apple.cpp and linux.cpp hold what they do not share.
#include "core/os_family.h"

#if ENGINE_OS_POSIX

#include "core/os/os_memory.h"
#include "core/os/os_system.h"

#include <cerrno>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <limits.h>
#include <new>
#include <thread>

#include <dlfcn.h>
#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <spawn.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/wait.h>
#include <unistd.h>

extern char** environ;

namespace engine::os {

// ── Memory ───────────────────────────────────────────────────────────────────
size_t pageSize() noexcept {
    const long s = ::sysconf(_SC_PAGESIZE);
    return s > 0 ? (size_t)s : 4096;
}

// Over-allocate by `alignment`, then unmap the head and the tail: POSIX can
// unmap a sub-range, so what is left IS the mapping and raw == base.
Region mapAligned(size_t size, size_t alignment) noexcept {
    if (size == 0 || size > SIZE_MAX - alignment) return {nullptr, nullptr};
    const size_t over = size + alignment;
    void* raw = ::mmap(nullptr, over, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
    if (raw == MAP_FAILED) return {nullptr, nullptr};
    const uintptr_t base = ((uintptr_t)raw + alignment - 1) & ~(uintptr_t)(alignment - 1);
    const size_t head = base - (uintptr_t)raw;
    const size_t tail = over - head - size;
    if (head) ::munmap(raw, head);
    if (tail) ::munmap((void*)(base + size), tail);
    return {(void*)base, (void*)base};
}

void unmapAligned(void* raw, size_t size) noexcept {
    if (raw) ::munmap(raw, size);
}

// A fresh anonymous mapping over the range replaces its pages with zero-fill
// ones in one call, on macOS and Linux alike. madvise would be lighter but
// differs: Linux's MADV_DONTNEED zero-fills, macOS's MADV_FREE_REUSABLE keeps
// the old bytes in some pages and wants a matching MADV_FREE_REUSE before
// reuse, which a pool that TLSF writes into at any moment cannot promise.
bool discardPages(void* addr, size_t size) noexcept {
    if (!addr || !size) return true;
    return ::mmap(addr, size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON | MAP_FIXED, -1, 0) == addr;
}

// ── Shared libraries ─────────────────────────────────────────────────────────
Library openLibrary(const std::filesystem::path& path) noexcept {
    return ::dlopen(path.c_str(), RTLD_NOW | RTLD_LOCAL);
}
void* librarySymbol(Library lib, const char* name) noexcept {
    return lib && name ? ::dlsym(lib, name) : nullptr;
}
void closeLibrary(Library lib) noexcept {
    if (lib) ::dlclose(lib);
}
std::string libraryError() {
    const char* e = ::dlerror();
    return e ? e : "";
}

// ── This process ─────────────────────────────────────────────────────────────
unsigned long processId() noexcept { return (unsigned long)::getpid(); }
bool userAndGroupIds(uint32_t& uid, uint32_t& gid) noexcept {
    uid = (uint32_t)::getuid();
    gid = (uint32_t)::getgid();
    return true;
}

// RLIMIT_AS is a no-op on macOS and RLIMIT_DATA works there (and on Linux
// covers the heap): both, best effort.
bool limitThisProcessMemory(uint64_t bytes) noexcept {
    if (bytes == 0 || !kCanLimitMemory) return false;
    const rlimit rl{(rlim_t)bytes, (rlim_t)bytes};
    const bool data = ::setrlimit(RLIMIT_DATA, &rl) == 0;
    const bool as   = ::setrlimit(RLIMIT_AS, &rl) == 0;
    return data || as;
}

// posix_spawn, not a shell: paths with spaces stay one argument. Output goes to
// a FILE rather than a pipe, which would have to be drained while the child
// runs or the child blocks once the pipe fills.
bool spawnProcess(const std::filesystem::path& exe, const std::vector<std::string>& args,
                  const SpawnOptions& opt, Child& out, std::string& why) {
    out = {};
    std::string exeStr = exe.string();
    std::vector<std::string> owned;
    owned.reserve(args.size() + 1);
    owned.push_back(exeStr);
    for (const auto& a : args) owned.push_back(a);
    std::vector<char*> argv;
    argv.reserve(owned.size() + 1);
    for (auto& a : owned) argv.push_back(a.data());
    argv.push_back(nullptr);

    posix_spawn_file_actions_t fa;
    if (int rc = posix_spawn_file_actions_init(&fa); rc != 0) {
        why = std::strerror(rc);
        return false;
    }
    posix_spawnattr_t attr;
    if (int rc = posix_spawnattr_init(&attr); rc != 0) {
        posix_spawn_file_actions_destroy(&fa);
        why = std::strerror(rc);
        return false;
    }
    // Its own process group, led by the child: stopProcessTree signals the
    // group, so the compilers a build started end with it.
    if (opt.ownGroup) {
        posix_spawnattr_setflags(&attr, POSIX_SPAWN_SETPGROUP);
        posix_spawnattr_setpgroup(&attr, 0);
    }
    if (!opt.cwd.empty()) {
#if defined(__ANDROID__) && __ANDROID_API__ < 34
        // Bionic has addchdir_np from Android 14 (API 34) only, and the engine
        // targets 29: there a child cannot be given a working directory, so it
        // is refused by name rather than started in the wrong one.
        posix_spawnattr_destroy(&attr);
        posix_spawn_file_actions_destroy(&fa);
        why = "a child's working directory needs Android 14 (API 34)";
        return false;
#else   // any OS: every other POSIX libc (glibc, musl, macOS) has addchdir_np
        posix_spawn_file_actions_addchdir_np(&fa, opt.cwd.c_str());
#endif
    }
    if (!opt.outputLog.empty()) {
        posix_spawn_file_actions_addopen(&fa, STDOUT_FILENO, opt.outputLog.c_str(),
                                         O_WRONLY | O_CREAT | O_TRUNC, 0644);
        posix_spawn_file_actions_adddup2(&fa, STDOUT_FILENO, STDERR_FILENO);
    }
    pid_t pid = -1;
    const int rc = posix_spawn(&pid, exeStr.c_str(), &fa, &attr, argv.data(), environ);
    posix_spawn_file_actions_destroy(&fa);
    posix_spawnattr_destroy(&attr);
    if (rc != 0) {
        why = std::strerror(rc);
        return false;
    }
    out.value = (uintptr_t)pid;
    return true;
}

static bool reap(Child& c, ProcessResult& out, bool block) {
    const pid_t pid = (pid_t)c.value;
    int status = 0;
    for (;;) {
        const pid_t r = ::waitpid(pid, &status, block ? 0 : WNOHANG);
        if (r == 0) return false;          // still running
        if (r == pid) break;
        // EINTR interrupts the WAIT, not the child: retrying is mandatory, or
        // a benign signal reads as a crash and leaks the process.
        if (r < 0 && errno == EINTR) continue;
        out.started = true;
        out.error = std::string("waitpid: ") + std::strerror(errno);
        c = {};
        return true;
    }
    out.started = true;
    out.exited = WIFEXITED(status);
    if (out.exited) out.exitCode = WEXITSTATUS(status);
    c = {};
    return true;
}

bool pollProcess(Child& c, ProcessResult& out) {
    if (!c.running()) return false;
    return reap(c, out, false);
}

ProcessResult waitProcess(Child& c) {
    ProcessResult res;
    if (c.running()) reap(c, res, true);
    return res;
}

void stopProcessTree(const Child& c, bool force) noexcept {
    if (!c.running()) return;
    // The group when the child leads one, else the child alone.
    const pid_t pid = (pid_t)c.value;
    if (::kill(-pid, force ? SIGKILL : SIGTERM) != 0) ::kill(pid, force ? SIGKILL : SIGTERM);
}

ProcessResult runProcess(const std::filesystem::path& exe,
                         const std::vector<std::string>& args,
                         const std::filesystem::path& outputLog) {
    Child c;
    SpawnOptions opt;
    opt.outputLog = outputLog;
    opt.ownGroup = false;
    ProcessResult res;
    if (!spawnProcess(exe, args, opt, c, res.error)) return res;
    return waitProcess(c);
}

// ── Threads ──────────────────────────────────────────────────────────────────
bool startThread(size_t stackBytes, void (*fn)(void*), void* ctx, ThreadHandle& out) noexcept {
    pthread_attr_t attr;
    if (pthread_attr_init(&attr) != 0) return false;
    // Whole pages, and at least what the OS accepts.
    const size_t page = pageSize();
    size_t bytes = (stackBytes + page - 1) / page * page;
    if (bytes < (size_t)PTHREAD_STACK_MIN) bytes = (size_t)PTHREAD_STACK_MIN;
    pthread_t t;
    struct Call { void (*fn)(void*); void* ctx; };
    auto* call = new (std::nothrow) Call{fn, ctx};
    bool made = call && pthread_attr_setstacksize(&attr, bytes) == 0 &&
                pthread_create(&t, &attr, [](void* p) noexcept -> void* {
                    const Call c = *static_cast<Call*>(p);
                    delete static_cast<Call*>(p);
                    c.fn(c.ctx);
                    return nullptr;
                }, call) == 0;
    pthread_attr_destroy(&attr);
    if (!made) {
        delete call;
        return false;
    }
    static_assert(sizeof(pthread_t) <= sizeof(uintptr_t), "a pthread_t fits a handle");
    out.value = (uintptr_t)t;
    return true;
}

void joinThread(ThreadHandle h) noexcept {
    if (h.value) pthread_join((pthread_t)h.value, nullptr);
}

// ── Time ─────────────────────────────────────────────────────────────────────
void sleepFor(int64_t ns) noexcept {
    if (ns > 0) std::this_thread::sleep_for(std::chrono::nanoseconds(ns));
}

}  // namespace engine::os

#endif  // ENGINE_OS_POSIX
