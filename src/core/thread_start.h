#pragma once
// ── engine::threads::start — the one way the engine makes a thread ───────────
//
// Every thread the engine owns starts here (the job pool's workers through
// jobs::init, its I/O lane, the cook thread). Three reasons it is one place:
//
//   * The stack. Every engine thread gets kStackBytes, the size of a main
//     thread, on every OS. The OS default differs sixteen-fold (512 KB on a
//     macOS secondary thread, 1 MB on Windows, 8 MB on Linux), so a job that
//     recursed fine on Linux, or wherever the main thread happened to run it,
//     overflowed on a macOS worker (torture case worker_stack_2mb). It is a
//     reservation: pages are committed as they are touched. The main thread
//     is sized at link time: 8 MB on Windows too (engine_core's /STACK).
//   * It is where a thread is given its scheduling class (core/thread_qos.h).
//     The overload without one keeps the OS default, and is there for threads
//     that classify themselves or have not been classified yet.
//   * The OS. It goes through src/core/os (os::startThread), never to the OS
//     itself (audit rule OS-02).
//
// engine_audit rule THREAD-01: `std::thread(` appears nowhere else in src/.
#include "core/os/os_system.h"
#include "core/thread_qos.h"

#include <cstddef>
#include <exception>
#include <memory>
#include <system_error>
#include <type_traits>
#include <utility>

namespace engine::threads {

inline constexpr size_t kStackBytes = size_t(8) << 20;

// A thread the engine started: join it once. Like std::thread, destroying one
// that was never joined ends the process (the pool keeps its threads in
// globals that are never destroyed for this reason; jobs_shared.h, Immortal).
class Thread {
public:
    Thread() = default;
    explicit Thread(engine::os::ThreadHandle h) : m_h(h) {}
    Thread(Thread&& o) noexcept : m_h(o.m_h) { o.m_h = {}; }
    Thread& operator=(Thread&& o) noexcept {
        if (this != &o) {
            if (joinable()) std::terminate();
            m_h = o.m_h;
            o.m_h = {};
        }
        return *this;
    }
    Thread(const Thread&) = delete;
    Thread& operator=(const Thread&) = delete;
    ~Thread() {
        if (joinable()) std::terminate();
    }
    bool joinable() const noexcept { return m_h.value != 0; }
    void join() noexcept {
        engine::os::joinThread(m_h);
        m_h = {};
    }

private:
    engine::os::ThreadHandle m_h;
};

namespace detail {
// fn runs on the new thread and is freed there. A throw out of it ends the
// process, as it would out of a std::thread.
template <class Fn>
Thread startWith(Fn&& fn) {
    using F = std::decay_t<Fn>;
    auto owned = std::make_unique<F>(std::forward<Fn>(fn));
    engine::os::ThreadHandle h;
    if (!engine::os::startThread(kStackBytes, [](void* p) noexcept {
            std::unique_ptr<F> f(static_cast<F*>(p));
            (*f)();
        }, owned.get(), h))
        throw std::system_error(std::make_error_code(std::errc::resource_unavailable_try_again),
                                "engine::threads::start");
    owned.release();   // the thread owns it now
    return Thread(h);
}
}  // namespace detail

template <class Fn>
Thread start(engine::qos::Class cls, Fn&& fn) {
    return detail::startWith([cls, f = std::forward<Fn>(fn)]() mutable {
        engine::qos::setForCurrentThread(cls);
        f();
    });
}

template <class Fn>
Thread start(Fn&& fn) {
    return detail::startWith(std::forward<Fn>(fn));
}

}  // namespace engine::threads
