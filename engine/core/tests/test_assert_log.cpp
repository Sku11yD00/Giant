#include "giant/core/assert.h"
#include "giant/core/log.h"

#include "giant_test.h"

#include "giant/core/types.h"

#include <atomic>
#include <chrono>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

using namespace giant;

namespace {
int g_assert_count = 0;
void counting_handler(const char*, const char*, const char*, int) { ++g_assert_count; }
} // namespace

GIANT_TEST("assert: a custom handler sees failed asserts only") {
    set_assert_handler(&counting_handler);
    g_assert_count = 0;
    // Runtime values, so MSVC does not warn about constant conditions.
    const int two = g_assert_count + 2;
    GIANT_ASSERT(two == 2, "maths works");
    GIANT_CHECK(g_assert_count == 0);
    GIANT_ASSERT(two == 3, "maths is broken");
    GIANT_CHECK(g_assert_count == 1);
    set_assert_handler(nullptr);
    GIANT_CHECK(assert_handler() == &default_assert_handler);
}

GIANT_TEST("log: sinks receive records at or above their level") {
    set_console_logging(false);
    std::vector<std::string> seen;
    const LogSinkId id = add_log_sink(
        [&seen](const LogRecord& r) {
            seen.push_back(std::string(r.channel) + ":" + std::string(r.text));
        },
        LogLevel::warning);

    log_info("streaming", "cell loaded");
    log_warning("streaming", "cell late");
    log_error("giant", "lost footing");
    remove_log_sink(id);
    log_error("giant", "after removal");
    set_console_logging(true);

    GIANT_CHECK(seen.size() == 2);
    GIANT_CHECK(seen.at(0) == "streaming:cell late");
    GIANT_CHECK(seen.at(1) == "giant:lost footing");
}

GIANT_TEST("log: many threads logging at once deliver every record") {
    set_console_logging(false);
    std::atomic<int> count{0};
    const LogSinkId id = add_log_sink([&count](const LogRecord&) { count.fetch_add(1); });
    std::vector<std::thread> threads;
    for (int t = 0; t < 4; ++t) {
        threads.emplace_back([] {
            for (int i = 0; i < 1000; ++i) {
                log_info("test", "tick");
            }
        });
    }
    for (std::thread& t : threads) {
        t.join();
    }
    remove_log_sink(id);
    set_console_logging(true);
    GIANT_CHECK(count.load() == 4000);
}

// Review finding: a sink that logged (e.g. a failed assert) deadlocked.
GIANT_TEST("log: logging from inside a sink does not deadlock") {
    set_console_logging(false);
    int outer = 0;
    const LogSinkId id = add_log_sink([&outer](const LogRecord& r) {
        if (r.channel == "outer") {
            ++outer;
            log_info("inner", "from inside a sink");
        }
    });
    log_info("outer", "hello");
    remove_log_sink(id);
    set_console_logging(true);
    GIANT_CHECK(outer == 1);
}

// Cross-check finding: with a handler that returns, a sink changing the sink
// list used to deadlock on the log mutex.
GIANT_TEST("log: a sink changing sinks asserts instead of deadlocking") {
    set_assert_handler(&counting_handler);
    g_assert_count = 0;
    set_console_logging(false);
    const LogSinkId id = add_log_sink([](const LogRecord& r) {
        if (r.channel == "meddle") {
            const LogSinkId inner = add_log_sink([](const LogRecord&) {});
            remove_log_sink(inner);
            set_console_logging(true);
        }
    });
    log_info("meddle", "go");
    remove_log_sink(id);
    set_console_logging(true);
    set_assert_handler(nullptr);
    GIANT_CHECK(g_assert_count == 3);
}

namespace {
std::mutex g_console_mutex;
std::vector<std::string> g_console;
std::atomic<bool> g_console_stuck{false};
void console_to_list(std::string_view line) {
    while (g_console_stuck.load()) std::this_thread::sleep_for(std::chrono::milliseconds(1));
    const std::lock_guard lock(g_console_mutex);
    g_console.emplace_back(line);
}
} // namespace

GIANT_TEST("log: a console nobody reads does not hold the thread that logs; lines come in order; a warning waits for all before it") {
    detail::set_console_output(&console_to_list);
    set_console_logging(true);
    {
        const std::lock_guard lock(g_console_mutex);
        g_console.clear();
    }
    // The console stuck (a window with text selected): info lines return at once.
    g_console_stuck = true;
    const auto began = std::chrono::steady_clock::now();
    for (int i = 0; i < 200; ++i) log_info("test", "line " + std::to_string(i));
    const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - began).count();
    GIANT_CHECK(ms < 500.0); // (200 writes to a stuck console would never return)
    g_console_stuck = false;
    // A warning writes what is queued, then itself, before it returns.
    log_warning("test", "last");
    {
        const std::lock_guard lock(g_console_mutex);
        GIANT_CHECK(g_console.size() == 201);
        bool ordered = g_console.size() == 201;
        for (usize i = 0; ordered && i < 200; ++i) ordered = g_console[i] == "[info] test: line " + std::to_string(i) + "\n";
        GIANT_CHECK(ordered);
        GIANT_CHECK(g_console.size() == 201 && g_console[200] == "[warning] test: last\n");
        g_console.clear();
    }
    // From many threads: every line once, and flush_console_log leaves none waiting.
    std::vector<std::thread> threads;
    for (int t = 0; t < 4; ++t) {
        threads.emplace_back([t] {
            for (int i = 0; i < 250; ++i) log_info("test", std::to_string(t) + "/" + std::to_string(i));
        });
    }
    for (std::thread& t : threads) t.join();
    flush_console_log();
    {
        const std::lock_guard lock(g_console_mutex);
        GIANT_CHECK(g_console.size() == 1000);
        // Each thread's own lines in its own order.
        int next[4] = {0, 0, 0, 0};
        bool ordered = true;
        for (const std::string& line : g_console) {
            const usize at = line.find(": ") + 2;
            const int t = line[at] - '0';
            ordered = ordered && t >= 0 && t < 4 && line.substr(at + 2) == std::to_string(next[t]) + "\n";
            if (t >= 0 && t < 4) ++next[t];
        }
        GIANT_CHECK(ordered);
    }
    // Console logging off: nothing is written.
    set_console_logging(false);
    log_info("test", "unseen");
    flush_console_log();
    {
        const std::lock_guard lock(g_console_mutex);
        GIANT_CHECK(g_console.size() == 1000);
    }
    set_console_logging(true);
    detail::set_console_output(nullptr);
}
