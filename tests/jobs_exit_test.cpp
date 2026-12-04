// jobs_exit_test <mode> — exit() with the job pool up ends the process with the
// code it asked for, whichever thread calls it and whatever it was running
// (BUG-0119). One mode per process, because each one ends it. A watchdog turns
// a hang into a failure: on Linux, exit() from any thread but main never
// returned (glibc's pthread_cond_destroy waits for the sleeping workers).
#include "core/jobs/jobs.h"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <thread>

static void ms(int n) { std::this_thread::sleep_for(std::chrono::milliseconds(n)); }
static std::atomic<bool>  s_in{false};
// main_in_for: the body entered again on main after exit() began. Calling exit()
// a second time from there would end the process with code 0 on macOS, so the
// exit code alone cannot see the re-entry; it is counted instead (BUG-0158:
// with the InJob guard removed this mode still passed).
static std::atomic<bool>  s_exiting{false};
static std::atomic<int>   s_reentered{0};
static void failIfReentered() {
    if (s_reentered.load()) {
        std::printf("FAIL the parallelFor body ran %d more time(s) on main after exit()\n", s_reentered.load());
        std::_Exit(4);
    }
}
static jobs::JobHandle    s_a;

int main(int argc, char** argv) {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    std::thread([] { ms(20000); std::printf("FAIL exit() did not end the process (20 s)\n"); std::_Exit(3); }).detach();
    const char* m = argc > 1 ? argv[1] : "";
    auto is = [&](const char* s) { return std::strcmp(m, s) == 0; };
    const auto mainId = std::this_thread::get_id();
    auto onMain = [&] { return std::this_thread::get_id() == mainId; };
    // Before jobs::init, so it runs after the pool's own exit handler.
    if (is("main_in_for")) std::atexit(failIfReentered);
    jobs::init(3, -1);

    if (is("main")) std::exit(0);
    if (is("thread")) std::thread([] { ms(50); std::exit(0); }).detach();
    if (is("worker")) jobs::run("exits", [] { ms(20); std::exit(0); });
    if (is("io_thread")) {
        jobs::wait(jobs::runIo("io", [] {}));   // the lane's threads are up
        std::thread([] { ms(50); std::exit(0); }).detach();
    }
    if (is("io_job")) jobs::runIo("io", [] { std::exit(0); });
    if (is("io_main")) { jobs::wait(jobs::runIo("io", [] {})); std::exit(0); }
    // The main thread calls exit() inside a parallelFor body, with tickets of
    // the same parallelFor still queued: joining re-entered the body.
    if (is("main_in_for"))
        jobs::parallelFor("p", 1000, 1, [&](uint32_t, uint32_t) {
            if (onMain()) {
                if (s_exiting.exchange(true)) { ++s_reentered; return; }
                std::exit(0);
            }
            ms(1);
        });
    // The main thread, helping, runs job A, which exits; workers wait on A.
    if (is("main_in_job")) {
        for (int i = 0; i < 3; ++i) jobs::run("waits on A", [] { while (!s_in) ms(1); ms(5); jobs::wait(s_a); });
        ms(50);   // all three workers are busy, so main must run A
        s_a = jobs::run("A", [] { s_in = true; ms(50); std::exit(0); });
        jobs::wait(s_a);
    }
    for (int i = 0; i < 1000; ++i) ms(10);   // another thread exits
    std::printf("FAIL mode '%s' did not exit\n", m);
    return 1;
}
