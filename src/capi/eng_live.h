#pragma once
// ── eng_live — is this pointer ours, alive, and on its own thread? (WO-109) ──
// An EngEngine* or EngWorld* is checked against the live ones BEFORE it is
// read, so one that has ended, or never was one, is refused instead of a crash
// (BUG-0131); and so is a call from any thread but the one that made it
// (BUG-0132). The check takes no lock: a scan that ends at the first match,
// and there are one or two of each.
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <mutex>
#include <new>

namespace englive {

inline std::atomic<uint32_t> g_threads{0};
inline thread_local uint32_t t_thread = 0;
inline uint32_t thisThread() {   // 1, 2, ...: never reused, unlike an OS thread id
    if (!t_thread) t_thread = g_threads.fetch_add(1) + 1;
    return t_thread;
}

enum class State { Live, WrongThread, Unknown };

class Registry {
public:
    static constexpr uint32_t kMax = 64;
    bool add(const void* p) {
        for (Slot& s : m_slots) {
            const void* none = nullptr;
            if (!s.p.compare_exchange_strong(none, &m_slots)) continue;   // taken, matching nothing yet
            s.owner.store(thisThread());
            s.p.store(p, std::memory_order_release);
            return true;
        }
        return false;
    }
    void remove(const void* p) {
        for (Slot& s : m_slots)
            if (s.p.load() == p) { s.p.store(nullptr); return; }
    }
    State check(const void* p) const {
        for (const Slot& s : m_slots)
            if (s.p.load(std::memory_order_acquire) == p)
                return s.owner.load(std::memory_order_relaxed) == thisThread() ? State::Live : State::WrongThread;
        return State::Unknown;
    }
private:
    struct Slot { std::atomic<const void*> p{nullptr}; std::atomic<uint32_t> owner{0}; };
    Slot m_slots[kMax];
};
inline Registry g_engines, g_worlds;

// A freed object's address waits before it can be a new object's, so an old
// pointer is refused rather than taken for the new one.
struct Quarantined {
    static void* operator new(size_t n) { return ::operator new(n); }
    static void operator delete(void* p) {
        struct Queue { std::mutex m; std::deque<void*> q; };
        static Queue& queue = *new Queue;   // never destroyed: statics may free objects at exit
        void* oldest = nullptr;
        {
            std::lock_guard<std::mutex> lk(queue.m);
            queue.q.push_back(p);
            if (queue.q.size() > 64) { oldest = queue.q.front(); queue.q.pop_front(); }
        }
        ::operator delete(oldest);
    }
};

} // namespace englive
