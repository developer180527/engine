#pragma once
#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <thread>
#include "core/thread_start.h"

// ── ScriptWatchdog ─────────────────────────────────────────────────────────
// Notices when a script call has run longer than its limit (WO-108). It only
// asks for an interrupt: `request(true)` is called from its thread, and the
// script's own thread stops itself when it sees that.
//
// The thread starts with the first call, looks a few times a second while
// scripts run, and sleeps without waking when none has run for a second. A
// call costs two clock reads and two atomic stores.
class ScriptWatchdog {
public:
    using Request = void (*)(int on);   // lua_requestinterrupt
    explicit ScriptWatchdog(Request r) : m_request(r) {}
    ~ScriptWatchdog() {
        { std::lock_guard<std::mutex> lk(m_mutex); m_quit = true; }
        m_cv.notify_all();
        if (m_thread.joinable()) m_thread.join();
        if (m_asked) count(-1);
    }
    ScriptWatchdog(const ScriptWatchdog&) = delete;
    ScriptWatchdog& operator=(const ScriptWatchdog&) = delete;

    // Around one call into a script. One inside another shares its limit.
    // seconds <= 0: no limit.
    class Guard {
    public:
        Guard(ScriptWatchdog& w, double seconds) : m_w(w.begin(seconds) ? &w : nullptr) {}
        ~Guard() { if (m_w) m_w->end(); }
        Guard(const Guard&) = delete;
        Guard& operator=(const Guard&) = delete;
    private:
        ScriptWatchdog* m_w;
    };

    // Script thread only.
    bool   expired() const { const int64_t d = m_deadline.load(std::memory_order_relaxed); return d && now() >= d; }
    double limit() const { return m_limit; }
    void   noteStopped() { m_stopped = true; }
    bool   stopped() const { return m_stopped; }   // the current call was stopped

private:
    static int64_t now() {
        return std::chrono::duration_cast<std::chrono::nanoseconds>(
                   std::chrono::steady_clock::now().time_since_epoch()).count();
    }
    bool begin(double seconds) {
        if (seconds <= 0 || m_deadline.load(std::memory_order_relaxed)) return false;
        m_limit = seconds;
        m_stopped = false;
        m_deadline.store(now() + (int64_t)(seconds * 1e9));
        m_calls.store(m_calls.load(std::memory_order_relaxed) + 1);
        if (!m_awake.load()) wake();
        return true;
    }
    void end() {
        m_deadline.store(0);
        if (m_askedHint.load(std::memory_order_relaxed)) {
            std::lock_guard<std::mutex> lk(m_mutex);
            setAsked(false);
        }
    }
    void wake() {
        std::lock_guard<std::mutex> lk(m_mutex);
        m_awake.store(true);
        if (!m_thread.joinable()) m_thread = engine::threads::start([this] { run(); });
        m_cv.notify_all();
    }
    // With m_mutex held. Several runtimes share Lua's one flag: it is up while
    // any of them wants it.
    void setAsked(bool on) {
        if (m_asked == on) return;
        m_asked = on;
        m_askedHint.store(on, std::memory_order_relaxed);
        count(on ? 1 : -1);
    }
    void count(int by) {
        static std::mutex mutex;
        static int wanted = 0;
        std::lock_guard<std::mutex> lk(mutex);
        wanted += by;
        m_request(wanted > 0);
    }
    void run() {
        using namespace std::chrono;
        std::unique_lock<std::mutex> lk(m_mutex);
        uint64_t seen = 0;
        int quiet = 0;
        while (!m_quit) {
            const int64_t d = m_deadline.load();
            setAsked(d && now() >= d);   // also takes back one that came too late
            const uint64_t calls = m_calls.load();
            quiet = (calls == seen && !d) ? quiet + 1 : 0;
            seen = calls;
            if (quiet >= kQuietRounds) {
                m_awake.store(false);
                // begin() counts its call before it looks at m_awake, so one
                // of the two sees the other.
                if (m_calls.load() == seen) m_cv.wait(lk, [this] { return m_quit || m_awake.load(); });
                m_awake.store(true);
                quiet = 0;
                continue;
            }
            m_cv.wait_for(lk, kPeriod, [this] { return m_quit; });
        }
    }

    static constexpr std::chrono::milliseconds kPeriod{100};
    static constexpr int kQuietRounds = 10;

    Request m_request;
    std::atomic<int64_t>  m_deadline{0};   // 0: no call running
    std::atomic<uint64_t> m_calls{0};
    std::atomic<bool>     m_awake{false};
    std::atomic<bool>     m_askedHint{false};
    double m_limit = 0;
    bool   m_stopped = false;
    std::mutex m_mutex;              // below
    std::condition_variable m_cv;
    engine::threads::Thread m_thread;
    bool m_quit = false;
    bool m_asked = false;
};
