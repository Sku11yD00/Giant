#include "giant/core/free_later.h"

#include "giant/core/thread_time.h"
#include "giant/core/types.h"

#include <condition_variable>
#include <mutex>
#include <thread>
#include <vector>

namespace giant {

namespace {

class Freer {
public:
    ~Freer() {
        {
            const std::lock_guard lock(m_mutex);
            m_stop = true;
        }
        m_wake.notify_all();
        if (m_thread.joinable()) m_thread.join();
    }

    void take(std::shared_ptr<const void>& held) {
        {
            const std::lock_guard lock(m_mutex);
            // (The program is ending, or the thread has been kept off its core while a
            // backlog grew: `held` goes on the caller's thread, as it would have.)
            if (m_stop || m_held.size() >= k_most_waiting) return;
            if (!m_thread.joinable()) m_thread = std::thread([this] { run(); });
            m_held.push_back(std::move(held));
        }
        m_wake.notify_one();
    }

    void wait() {
        std::unique_lock lock(m_mutex);
        m_idle.wait(lock, [this] { return m_held.empty() && !m_freeing; });
    }

private:
    void run() {
        defer_this_thread();
        std::vector<std::shared_ptr<const void>> mine;
        std::unique_lock lock(m_mutex);
        for (;;) {
            m_wake.wait(lock, [this] { return m_stop || !m_held.empty(); });
            if (m_held.empty()) return; // (stopping, and nothing left)
            mine.swap(m_held);
            m_freeing = true;
            lock.unlock();
            mine.clear(); // the frees themselves, outside the lock
            lock.lock();
            m_freeing = false;
            if (m_held.empty()) m_idle.notify_all();
        }
    }

    // More than this waiting (the thread is a step behind the others: with every core busy it
    // can be kept off for a while) and the caller frees its own, so memory let go of is not
    // held for long, whatever the machine is doing.
    static constexpr usize k_most_waiting = 64;

    std::mutex m_mutex; // guards all below but m_thread's own running
    std::condition_variable m_wake;
    std::condition_variable m_idle;
    std::vector<std::shared_ptr<const void>> m_held;
    bool m_freeing = false;
    bool m_stop = false;
    std::thread m_thread;
};

Freer& freer() {
    static Freer f;
    return f;
}

} // namespace

void free_later(std::shared_ptr<const void> held) noexcept {
    if (!held) return;
    try {
        freer().take(held);
    } catch (...) { // (no thread to be had, no memory for the list: freed here, below)
    }
}

void wait_for_freed() { freer().wait(); }

} // namespace giant
