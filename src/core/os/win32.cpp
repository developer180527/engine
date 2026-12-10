// ── os, Windows (WO-021) ─────────────────────────────────────────────────────
#if defined(_WIN32)

#include "core/os/os_memory.h"
#include "core/os/os_system.h"
#include "core/thread_qos.h"

#include <chrono>
#include <new>
#include <cstdint>
#include <string>
#include <system_error>
#include <thread>

#ifndef WIN32_LEAN_AND_MEAN
#  define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#  define NOMINMAX
#endif
#include <windows.h>
#include <process.h>   // _beginthreadex: the C runtime set up for the thread
#ifndef CREATE_WAITABLE_TIMER_HIGH_RESOLUTION
#  define CREATE_WAITABLE_TIMER_HIGH_RESOLUTION 0x00000002
#endif

namespace engine::os {
namespace {

// UTF-8 to UTF-16 for the wide APIs: the narrow ones mangle non-ASCII paths.
std::wstring widen(const std::string& s) {
    if (s.empty()) return {};
    const int n = ::MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0);
    std::wstring w((size_t)n, L'\0');
    ::MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), w.data(), n);
    return w;
}

std::string lastErrorText(DWORD e) {
    if (!e) return {};
    char* buf = nullptr;
    ::FormatMessageA(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM |
                     FORMAT_MESSAGE_IGNORE_INSERTS, nullptr, e, 0, (char*)&buf, 0, nullptr);
    std::string s = buf ? buf : ("error " + std::to_string((unsigned long)e));
    if (buf) ::LocalFree(buf);
    while (!s.empty() && (s.back() == '\n' || s.back() == '\r' || s.back() == ' ')) s.pop_back();
    return s;
}

// Quote one argument the way CommandLineToArgvW parses it back: backslashes are
// literal EXCEPT immediately before a quote, where each must be doubled.
// Naive concatenation splits any path holding a space.
void appendQuoted(std::wstring& cmd, const std::wstring& arg) {
    if (!cmd.empty()) cmd.push_back(L' ');
    if (!arg.empty() && arg.find_first_of(L" \t\"") == std::wstring::npos) {
        cmd += arg;
        return;
    }
    cmd.push_back(L'"');
    for (size_t i = 0; i < arg.size(); ++i) {
        size_t slashes = 0;
        while (i < arg.size() && arg[i] == L'\\') { ++slashes; ++i; }
        if (i == arg.size()) { cmd.append(slashes * 2, L'\\'); break; }
        if (arg[i] == L'"') {
            cmd.append(slashes * 2 + 1, L'\\');
            cmd.push_back(L'"');
        } else {
            cmd.append(slashes, L'\\');
            cmd.push_back(arg[i]);
        }
    }
    cmd.push_back(L'"');
}

}  // namespace

// ── Memory ───────────────────────────────────────────────────────────────────
size_t pageSize() noexcept {
    SYSTEM_INFO si;
    ::GetSystemInfo(&si);
    return si.dwPageSize ? (size_t)si.dwPageSize : 4096;
}

// VirtualFree(MEM_RELEASE) releases only a WHOLE reservation, so the POSIX trim
// is impossible: reserve the oversized span, commit only the aligned window,
// and hand back the reservation's base as `raw`. The untouched head and tail
// cost address space, not memory.
Region mapAligned(size_t size, size_t alignment) noexcept {
    if (size == 0 || size > SIZE_MAX - alignment) return {nullptr, nullptr};
    void* raw = ::VirtualAlloc(nullptr, size + alignment, MEM_RESERVE, PAGE_READWRITE);
    if (!raw) return {nullptr, nullptr};
    const uintptr_t base = ((uintptr_t)raw + alignment - 1) & ~(uintptr_t)(alignment - 1);
    if (!::VirtualAlloc((void*)base, size, MEM_COMMIT, PAGE_READWRITE)) {
        ::VirtualFree(raw, 0, MEM_RELEASE);
        return {nullptr, nullptr};
    }
    return {(void*)base, raw};
}

void unmapAligned(void* raw, size_t) noexcept {
    if (raw) ::VirtualFree(raw, 0, MEM_RELEASE);   // MEM_RELEASE wants length 0
}

// MEM_RESET: the pages' contents are no longer wanted, so Windows drops them
// instead of paging them out, and the commit stays (decommitting and committing
// again could fail half way and leave the range unusable). VirtualUnlock on
// pages that are not locked fails, by design, but takes them out of the working
// set now rather than under pressure: the documented companion of MEM_RESET.
bool discardPages(void* addr, size_t size) noexcept {
    if (!addr || !size) return true;
    if (!::VirtualAlloc(addr, size, MEM_RESET, PAGE_READWRITE)) return false;
    ::VirtualUnlock(addr, size);
    return true;
}

// SRWLOCK_INIT is all zero, and there is no destroy call in the API at all.
static_assert(sizeof(SRWLOCK) <= sizeof(RawMutex::storage), "RawMutex too small");
void lock(RawMutex& m) noexcept   { ::AcquireSRWLockExclusive(reinterpret_cast<PSRWLOCK>(m.storage)); }
void unlock(RawMutex& m) noexcept { ::ReleaseSRWLockExclusive(reinterpret_cast<PSRWLOCK>(m.storage)); }

// ── Shared libraries ─────────────────────────────────────────────────────────
Library openLibrary(const std::filesystem::path& path) noexcept {
    return (Library)::LoadLibraryW(path.c_str());
}
void* librarySymbol(Library lib, const char* name) noexcept {
    return lib && name ? (void*)::GetProcAddress((HMODULE)lib, name) : nullptr;
}
void closeLibrary(Library lib) noexcept {
    if (lib) ::FreeLibrary((HMODULE)lib);
}
std::string libraryError() { return lastErrorText(::GetLastError()); }

// ── This process ─────────────────────────────────────────────────────────────
unsigned long processId() noexcept { return (unsigned long)::GetCurrentProcessId(); }

// Wide and growing: GetModuleFileNameA mangles non-ASCII install paths and, on
// truncation, does not null-terminate.
std::filesystem::path executablePath() noexcept {
    try {
        std::wstring buf(1024, L'\0');
        for (;;) {
            const DWORD n = ::GetModuleFileNameW(nullptr, buf.data(), (DWORD)buf.size());
            if (n == 0) return {};
            if (n < buf.size()) {
                buf.resize(n);
                std::error_code ec;
                auto c = std::filesystem::canonical(buf, ec);
                return ec ? std::filesystem::path{} : c;
            }
            if (buf.size() >= (1u << 16)) return {};
            buf.resize(buf.size() * 2);
        }
    } catch (...) {
        return {};
    }
}

uint64_t physicalMemoryBytes() noexcept {
    MEMORYSTATUSEX ms{};
    ms.dwLength = sizeof(ms);
    return ::GlobalMemoryStatusEx(&ms) ? (uint64_t)ms.ullTotalPhys : 0;
}

bool backgroundThisProcess() noexcept {
    return ::SetPriorityClass(::GetCurrentProcess(), BELOW_NORMAL_PRIORITY_CLASS) != 0;
}

// A process cannot usefully cap itself: the parent assigns a suspended child to
// a job object with JOB_OBJECT_LIMIT_PROCESS_MEMORY (assetlib's cook dispatch),
// so the limit predates the child's first instruction.
bool limitThisProcessMemory(uint64_t) noexcept { return false; }

// No uid and gid: Docker Desktop maps a Windows user's files itself.
bool userAndGroupIds(uint32_t&, uint32_t&) noexcept { return false; }

// CreateProcessW with no shell; stdout and stderr both to the log FILE (a pipe
// would have to be drained while the child runs, or it blocks once full). With
// ownGroup the child starts suspended inside a job object that ends it, and
// everything it starts, when stopped or when the last handle closes.
bool spawnProcess(const std::filesystem::path& exe, const std::vector<std::string>& args,
                  const SpawnOptions& opt, Child& out, std::string& why) {
    out = {};
    std::wstring cmd;
    appendQuoted(cmd, exe.wstring());
    for (const auto& a : args) appendQuoted(cmd, widen(a));

    HANDLE log = INVALID_HANDLE_VALUE;
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    if (!opt.outputLog.empty()) {
        SECURITY_ATTRIBUTES sa{};
        sa.nLength        = sizeof(sa);
        sa.bInheritHandle = TRUE;   // the child must inherit the log
        log = ::CreateFileW(opt.outputLog.wstring().c_str(), GENERIC_WRITE,
                            FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, &sa,
                            CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (log == INVALID_HANDLE_VALUE) {
            why = "cannot open the output log: " + lastErrorText(::GetLastError());
            return false;
        }
        si.dwFlags    = STARTF_USESTDHANDLES;
        si.hStdOutput = log;
        si.hStdError  = log;
        si.hStdInput  = ::GetStdHandle(STD_INPUT_HANDLE);
    }
    HANDLE job = nullptr;
    if (opt.ownGroup) {
        job = ::CreateJobObjectW(nullptr, nullptr);
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION li{};
        li.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        if (!job || !::SetInformationJobObject(job, JobObjectExtendedLimitInformation, &li, sizeof li)) {
            why = "cannot make a job object: " + lastErrorText(::GetLastError());
            if (job) ::CloseHandle(job);
            if (log != INVALID_HANDLE_VALUE) ::CloseHandle(log);
            return false;
        }
    }
    const std::wstring cwd = opt.cwd.wstring();
    PROCESS_INFORMATION pi{};
    const BOOL made = ::CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, log != INVALID_HANDLE_VALUE,
                                       job ? CREATE_SUSPENDED : 0, nullptr,
                                       cwd.empty() ? nullptr : cwd.c_str(), &si, &pi);
    const DWORD err = made ? 0 : ::GetLastError();
    // The child holds its own copy now; ours is closed so the file is complete
    // once the child ends.
    if (log != INVALID_HANDLE_VALUE) ::CloseHandle(log);
    if (!made) {
        why = lastErrorText(err);
        if (job) ::CloseHandle(job);
        return false;
    }
    if (job) {
        if (!::AssignProcessToJobObject(job, pi.hProcess)) {
            why = "cannot put the child in its job object: " + lastErrorText(::GetLastError());
            ::TerminateProcess(pi.hProcess, 1);
            ::CloseHandle(pi.hThread);
            ::CloseHandle(pi.hProcess);
            ::CloseHandle(job);
            return false;
        }
        ::ResumeThread(pi.hThread);
    }
    ::CloseHandle(pi.hThread);
    out.value = (uintptr_t)pi.hProcess;
    out.group = (uintptr_t)job;
    return true;
}

static void release(Child& c, ProcessResult& out) {
    DWORD code = 1;
    ::GetExitCodeProcess((HANDLE)c.value, &code);
    ::CloseHandle((HANDLE)c.value);
    if (c.group) ::CloseHandle((HANDLE)c.group);
    c = {};
    out.started = true;
    // A crash ends a Windows process with its exception code (0xC0000005 and
    // the like) as the exit code; there is no separate "killed" state.
    out.exited   = code < 0xC0000000u;
    out.exitCode = (int)code;
}

bool pollProcess(Child& c, ProcessResult& out) {
    if (!c.running()) return false;
    if (::WaitForSingleObject((HANDLE)c.value, 0) != WAIT_OBJECT_0) return false;
    release(c, out);
    return true;
}

ProcessResult waitProcess(Child& c) {
    ProcessResult res;
    if (!c.running()) return res;
    ::WaitForSingleObject((HANDLE)c.value, INFINITE);
    release(c, res);
    return res;
}

void stopProcessTree(const Child& c, bool) noexcept {
    if (!c.running()) return;
    if (c.group) ::TerminateJobObject((HANDLE)c.group, 1);
    else         ::TerminateProcess((HANDLE)c.value, 1);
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
    struct Call { void (*fn)(void*); void* ctx; };
    auto* call = new (std::nothrow) Call{fn, ctx};
    if (!call) return false;
    const uintptr_t t = ::_beginthreadex(nullptr, (unsigned)stackBytes, [](void* p) noexcept -> unsigned {
        const Call c = *static_cast<Call*>(p);
        delete static_cast<Call*>(p);
        c.fn(c.ctx);
        return 0;
    }, call, STACK_SIZE_PARAM_IS_A_RESERVATION, nullptr);
    if (!t) {
        delete call;
        return false;
    }
    out.value = t;
    return true;
}

void joinThread(ThreadHandle h) noexcept {
    if (!h.value) return;
    ::WaitForSingleObject((HANDLE)h.value, INFINITE);
    ::CloseHandle((HANDLE)h.value);
}

// ── Time ─────────────────────────────────────────────────────────────────────
// The default sleep is 15.6 ms coarse: too coarse for a frame. One
// high-resolution timer per thread, since two threads setting one timer would
// wake each other at the wrong time.
void sleepFor(int64_t ns) noexcept {
    if (ns <= 0) return;
    struct Timer {
        HANDLE h = ::CreateWaitableTimerExW(nullptr, nullptr,
                       CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
        ~Timer() { if (h) ::CloseHandle(h); }
    };
    static thread_local Timer timer;
    if (timer.h) {
        LARGE_INTEGER due;
        due.QuadPart = -(ns / 100);   // relative, in 100 ns units
        if (due.QuadPart != 0 && ::SetWaitableTimer(timer.h, &due, 0, nullptr, nullptr, FALSE)) {
            ::WaitForSingleObject(timer.h, INFINITE);
            return;
        }
    }
    std::this_thread::sleep_for(std::chrono::nanoseconds(ns));
}

}  // namespace engine::os

// ── Thread classes (core/thread_qos.h) ───────────────────────────────────────
// Windows has no QoS classes; thread priority is the nearest thing. Its read
// (GetThreadPriority) reports the offset passed, not the effective class, so
// the getter echoes the setter, per thread. AvSetMmThreadCharacteristics
// ("Games") is the fuller answer for the frame thread and is deliberately not
// called: it needs a matching revert, and so an owner with a lifetime.
namespace engine::qos {
namespace { thread_local Class t_last = Class::Unclassified; }

bool setForCurrentThread(Class c) {
    int prio = THREAD_PRIORITY_NORMAL;
    switch (c) {
        case Class::Interactive:  prio = THREAD_PRIORITY_ABOVE_NORMAL; break;
        case Class::Initiated:    prio = THREAD_PRIORITY_NORMAL;       break;
        case Class::Utility:      prio = THREAD_PRIORITY_BELOW_NORMAL; break;
        case Class::Unclassified: return false;   // read-only; see the enum
    }
    t_last = c;
    return ::SetThreadPriority(::GetCurrentThread(), prio) != 0;
}

Class currentThreadClass() { return t_last; }
bool classIsObservable() { return false; }

}  // namespace engine::qos

#endif  // _WIN32
