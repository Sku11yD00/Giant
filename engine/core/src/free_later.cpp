#include "giant/core/free_later.h"

#include "giant/core/thread_time.h"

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

    void take(std::shared_ptr<const void> held) {
        {
            const std::lock_guard lock(m_mutex);
            if (m_stop) return; // (the program is ending: `held` goes here, as it would have)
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

    std::mutex m_mutex;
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

void free_later(std::shared_ptr<const void> held) {
    if (held) freer().take(std::move(held));
}

void wait_for_freed() { freer().wait(); }

} // namespace giant
