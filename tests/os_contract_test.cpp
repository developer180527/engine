// ── os_contract_test — every engine::os function does what os_system.h and
// os_memory.h promise, on whichever OS runs it (WO-021) ─────────────────────
//
// The engine calls the OS only through src/core/os (audit rule OS-02), so this
// is the one test that has to pass on a new port before anything above it is
// worth running. It runs itself as the child process for runProcess, which
// also holds executablePath: the path it returns must start this program.
#include "core/os/os_memory.h"
#include "core/os/os_system.h"
#include "core/thread_qos.h"
#include "core/thread_stack.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <thread>
#include <type_traits>
#include <vector>

namespace os = engine::os;
namespace fs = std::filesystem;

static int g_failures = 0;
#define CHECK(cond)                                                              \
    do {                                                                         \
        if (!(cond)) {                                                           \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
            ++g_failures;                                                        \
        }                                                                        \
    } while (0)

static void spawned(const fs::path& exe);

// ── The child: what runProcess starts ────────────────────────────────────────
static int child(int argc, char** argv) {
    const std::string mode = argv[2];
    if (mode == "echo") {
        // Every argument back, one per line, on stdout; one line on stderr.
        for (int i = 3; i < argc; ++i) std::printf("arg[%s]\n", argv[i]);
        std::printf("pid %lu\n", os::processId());
        std::fflush(stdout);
        std::fprintf(stderr, "to stderr\n");
        return 7;
    }
    if (mode == "background") return os::backgroundThisProcess() ? 0 : 3;
    if (mode == "limit") {
        const bool applied = os::limitThisProcessMemory(uint64_t(1) << 62);   // above any sanitizer's reservation
#if defined(_WIN32)
        return applied ? 4 : 0;    // a Windows process cannot cap itself
#else
        return applied == os::kCanLimitMemory ? 0 : 4;   // nor a sanitized one
#endif
    }
    if (mode == "cwd") {
        std::printf("cwd[%s]\n", fs::current_path().string().c_str());
        return 0;
    }
    if (mode == "tree" && argc >= 4) {
        // A grandchild in this child's group that, if it outlives a stop, says
        // so in argv[3]; then wait on it forever.
        std::printf("tree started\n");
        std::fflush(stdout);
        os::runProcess(os::executablePath(), {"--child", "late", argv[3]}, fs::path(argv[3]).concat(".log"));
        return 0;
    }
    if (mode == "late" && argc >= 4) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1500));
        std::ofstream(argv[3]) << "survived\n";
        return 0;
    }
    if (mode == "crash") {
#if defined(_WIN32)
        *(volatile int*)nullptr = 0;   // ends with STATUS_ACCESS_VIOLATION
#else
        std::raise(SIGKILL);           // no sanitizer turns this into an exit code
#endif
    }
    return 99;
}

// A child's output, lines ending in "\n": on Windows the child's stdio is in
// text mode and writes "\r\n", which is the child's choice, not runProcess's.
static std::string slurp(const fs::path& p) {
    std::ifstream f(p, std::ios::binary);
    std::stringstream ss;
    ss << f.rdbuf();
    std::string s = ss.str();
    s.erase(std::remove(s.begin(), s.end(), '\r'), s.end());
    return s;
}

// ── Memory ───────────────────────────────────────────────────────────────────
static void memory() {
    const size_t page = os::pageSize();
    CHECK(page >= 4096 && (page & (page - 1)) == 0);

    constexpr size_t kAlign = size_t(2) << 20;
    for (const size_t size : {kAlign, 3 * page, kAlign * 3 + page * 5}) {
        const os::Region r = os::mapAligned(size, kAlign);
        CHECK(r.base != nullptr && r.raw != nullptr);
        if (!r.base) continue;
        CHECK(((uintptr_t)r.base & (kAlign - 1)) == 0);
        auto* bytes = static_cast<unsigned char*>(r.base);
        bool zero = true;
        for (size_t i = 0; i < size; i += 64) zero &= bytes[i] == 0;
        CHECK(zero);
        std::memset(bytes, 0xAB, size);   // every byte writable
        CHECK(bytes[size - 1] == 0xAB);
        os::unmapAligned(r.raw, size);
    }
    // An impossible size fails cleanly rather than crashing.
    const os::Region huge = os::mapAligned(~size_t(0) / 2, kAlign);
    CHECK(huge.base == nullptr);
}

// Zero bytes are an unlocked lock, with no constructor and no destructor.
static_assert(std::is_trivially_destructible_v<os::RawMutex>);
static_assert(std::is_trivially_default_constructible_v<os::RawMutex>);
static os::RawMutex g_lock;   // zero-initialised static, as the allocator's are

static void rawMutex() {
    constexpr int kThreads = 8, kEach = 50000;
    long counter = 0;   // deliberately not atomic: the lock is all that guards it
    std::vector<std::thread> ts;
    for (int t = 0; t < kThreads; ++t)
        ts.emplace_back([&] {
            for (int i = 0; i < kEach; ++i) {
                os::lock(g_lock);
                ++counter;
                os::unlock(g_lock);
            }
        });
    for (auto& t : ts) t.join();
    CHECK(counter == long(kThreads) * kEach);
    os::RawMutex local{};   // and one on the stack
    os::lock(local);
    os::unlock(local);
}

// ── Threads ──────────────────────────────────────────────────────────────────
static int deep(int n) {
    volatile char frame[16 * 1024];   // 16 KB a level: 200 levels is 3.2 MB
    frame[0] = (char)n;
    frame[sizeof(frame) - 1] = (char)n;
    return n == 0 ? frame[0] : deep(n - 1) + (frame[sizeof(frame) - 1] & 1);
}

static void threads() {
    // More stack than any OS's default secondary thread has (512 KB on macOS,
    // 1 MB on Windows), and room for a sanitizer's larger frames.
    int got = -1;
    CHECK(engine::threads::runWithStack(size_t(64) << 20, [&] { got = deep(200); }));
    CHECK(got >= 0);

    std::thread([] {
        CHECK(engine::qos::setForCurrentThread(engine::qos::Class::Utility) ||
              !engine::qos::classIsObservable());
        CHECK(engine::qos::currentThreadClass() == engine::qos::Class::Utility);
        CHECK(!engine::qos::setForCurrentThread(engine::qos::Class::Unclassified));
    }).join();
}

// ── Libraries ────────────────────────────────────────────────────────────────
static void libraries() {
    os::Library lib = os::openLibrary(OS_LIBRARY_FIXTURE);
    CHECK(lib != nullptr);
    if (lib) {
        auto answer = reinterpret_cast<int (*)()>(os::librarySymbol(lib, "os_fixture_answer"));
        CHECK(answer && answer() == 42);
        CHECK(os::librarySymbol(lib, "no_such_symbol_here") == nullptr);
        CHECK(os::librarySymbol(lib, nullptr) == nullptr);
        os::closeLibrary(lib);
    }
    CHECK(os::librarySymbol(nullptr, "os_fixture_answer") == nullptr);
    os::closeLibrary(nullptr);   // a no-op, not a crash
    const fs::path missing = fs::temp_directory_path() / "os_contract_no_such_library.dylib";
    CHECK(os::openLibrary(missing) == nullptr);
    CHECK(!os::libraryError().empty());
}

// ── This process and child processes ────────────────────────────────────────
static void processes() {
    CHECK(os::processId() != 0);
    CHECK(os::physicalMemoryBytes() > (uint64_t(256) << 20));

    const fs::path exe = os::executablePath();
    CHECK(exe.is_absolute());
    CHECK(fs::exists(exe));
    CHECK(exe.filename().string().find("os_contract_test") != std::string::npos);

    const fs::path log = fs::temp_directory_path() /
                         ("os_contract_" + std::to_string(os::processId()) + ".log");
    // Arguments with spaces, quotes and a trailing backslash arrive unsplit:
    // there is no shell.
    const std::vector<std::string> args = {"--child", "echo", "two words", "quote\"d",
                                           "trail\\", "", "semi;colon"};
    os::ProcessResult r = os::runProcess(exe, args, log);
    CHECK(r.started && r.error.empty());
    CHECK(r.exited && r.exitCode == 7);
    const std::string out = slurp(log);
    CHECK(out.find("arg[two words]\n") != std::string::npos);
    CHECK(out.find("arg[quote\"d]\n") != std::string::npos);
    CHECK(out.find("arg[trail\\]\n") != std::string::npos);
    CHECK(out.find("arg[]\n") != std::string::npos);
    CHECK(out.find("arg[semi;colon]\n") != std::string::npos);
    CHECK(out.find("to stderr\n") != std::string::npos);
    CHECK(out.find("pid " + std::to_string(os::processId()) + "\n") == std::string::npos);
    if (g_failures) std::fprintf(stderr, "child output:\n%s\n", out.c_str());

    r = os::runProcess(exe, {"--child", "background"}, log);
    CHECK(r.exited && r.exitCode == 0);
    r = os::runProcess(exe, {"--child", "limit"}, log);
    CHECK(r.exited && r.exitCode == 0);
    r = os::runProcess(exe, {"--child", "crash"}, log);
    CHECK(r.started && !r.exited);

    r = os::runProcess(fs::temp_directory_path() / "os_contract_no_such_program", {}, log);
    CHECK(!r.started && !r.error.empty());
    std::error_code ec;
    fs::remove(log, ec);
    spawned(exe);
}

// spawnProcess, pollProcess, stopProcessTree (WO-131): a child in another
// folder, polled without waiting, and a stop that reaches the grandchild.
static void spawned(const fs::path& exe) {
    const fs::path tmp = fs::temp_directory_path() / ("os_contract_spawn_" + std::to_string(os::processId()));
    std::error_code ec;
    fs::create_directories(tmp, ec);
    const fs::path log = tmp / "out.log";

    os::Child c;
    os::SpawnOptions opt;
    opt.cwd = tmp;
    opt.outputLog = log;
    std::string why;
    CHECK(os::spawnProcess(exe, {"--child", "cwd"}, opt, c, why) && c.running());
    os::ProcessResult r = os::waitProcess(c);
    CHECK(!c.running() && r.exited && r.exitCode == 0);
    {   // The same directory, not the same spelling: Windows' temp directory is
        // an 8.3 short name (C:\Users\RUNNER~1\...) that canonical expands and
        // the child's working directory does not, and macOS's /var is /private/var.
        const std::string out = slurp(log);
        // The line's last ']': a path may hold one, and Windows' text-mode
        // stdout ends the line "\r\n".
        const size_t a = out.find("cwd[");
        const size_t b = a == std::string::npos ? a : out.rfind(']', out.find('\n', a));
        std::error_code eq;
        CHECK(a != std::string::npos && b != std::string::npos && b > a &&
              fs::equivalent(fs::path(out.substr(a + 4, b - a - 4)), tmp, eq));
    }

    CHECK(!os::spawnProcess(tmp / "no_such_program", {}, opt, c, why) && !why.empty() && !c.running());

    const fs::path flag = tmp / "grandchild";
    CHECK(os::spawnProcess(exe, {"--child", "tree", flag.string()}, opt, c, why));
    bool ended = os::pollProcess(c, r);
    CHECK(!ended && c.running());               // still running: poll did not wait
    for (int i = 0; i < 200 && slurp(log).find("tree started") == std::string::npos; ++i)
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    std::this_thread::sleep_for(std::chrono::milliseconds(200));   // the grandchild starts
    os::stopProcessTree(c, false);
    for (int i = 0; i < 500 && !ended; ++i) {
        ended = os::pollProcess(c, r);
        if (!ended) std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    CHECK(ended && !c.running());
    CHECK(!(r.exited && r.exitCode == 0));
    std::this_thread::sleep_for(std::chrono::milliseconds(2000));  // past the grandchild's 1.5 s
    CHECK(!fs::exists(flag));                    // the stop reached it
    fs::remove_all(tmp, ec);
}

// ── Time ─────────────────────────────────────────────────────────────────────
static void time() {
    using clock = std::chrono::steady_clock;
    const auto t0 = clock::now();
    os::sleepFor(2'000'000);   // 2 ms
    const auto took = clock::now() - t0;
    CHECK(took >= std::chrono::milliseconds(2));
    CHECK(took < std::chrono::seconds(1));
    os::sleepFor(0);
    os::sleepFor(-5);   // the past: returns at once
}

int main(int argc, char** argv) {
    if (argc >= 3 && std::strcmp(argv[1], "--child") == 0) return child(argc, argv);
    memory();
    rawMutex();
    threads();
    libraries();
    processes();
    time();
    if (g_failures) {
        std::fprintf(stderr, "os_contract_test: %d failure(s)\n", g_failures);
        return 1;
    }
    std::printf("os_contract_test: ok\n");
    return 0;
}
