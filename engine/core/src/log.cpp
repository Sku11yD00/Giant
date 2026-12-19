#include "giant/core/log.h"

#include "giant/core/assert.h"

#include "giant/core/types.h"

#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace giant {

namespace {

struct SinkEntry {
    LogSinkId id;
    LogSink sink;
    LogLevel min_level;
};

struct LogState {
    std::mutex mutex; // protects everything below
    std::vector<SinkEntry> sinks;
    LogSinkId next_id = 1;
    bool console = true;
};

// Deliberately never destroyed (the one allowed `new` outside an allocator):
// jobs and static objects may still log while the program shuts down.
LogState& state() {
    static LogState& s = *new LogState();
    return s;
}

// Set while this thread runs sinks. Logging from inside a sink (for example a
// failed assert) goes straight to stderr instead of deadlocking on the mutex.
thread_local bool t_in_sink = false;

// The console (stderr) is written by a thread of its own: a write to it can block for as
// long as whatever reads it likes (a console window with text selected, a launcher's pipe, a
// shell's redirect: 85 to 2500 ms frames were measured behind the frame-time line every 5 s).
// Lines below a warning are queued for that thread; a warning or an error writes what is
// queued and then itself before log_message returns, so what led to a crash is on the
// console when it happens. flush_console_log() does the same for a normal exit (and is
// registered with atexit when the thread starts).
struct Console {
    std::mutex queue_mutex; // protects queued, dropped, started, the test's output
    std::condition_variable wake;
    std::vector<std::string> queued;
    usize dropped = 0;
    bool started = false;
    void (*output)(std::string_view) = nullptr; // tests: in place of stderr
    std::mutex write_mutex; // held while writing: lines reach the console in the order logged
};

// (Never destroyed, as LogState.)
Console& console() {
    static Console& c = *new Console();
    return c;
}

// More than this many lines waiting (nothing is reading the console): the oldest wait is
// over, further lines are counted and left out, and a line says how many when it moves again.
constexpr usize k_most_queued = 4096;

std::string console_line(LogLevel level, std::string_view channel, std::string_view text) {
    std::string line;
    line.reserve(channel.size() + text.size() + 16);
    line += '[';
    line += to_string(level);
    line += "] ";
    line += channel;
    line += ": ";
    line += text;
    line += '\n';
    return line;
}

// write_mutex held.
void put(void (*output)(std::string_view), std::string_view line) {
    if (output != nullptr) {
        output(line);
    } else {
        std::fwrite(line.data(), 1, line.size(), stderr);
    }
}

// Writes what is queued, then `last` (may be empty), in order. Any thread.
void write_through(std::string_view last) {
    Console& c = console();
    const std::lock_guard writing(c.write_mutex);
    std::vector<std::string> lines;
    usize dropped = 0;
    void (*output)(std::string_view) = nullptr;
    {
        const std::lock_guard lock(c.queue_mutex);
        lines.swap(c.queued);
        dropped = c.dropped;
        c.dropped = 0;
        output = c.output;
    }
    for (const std::string& line : lines) put(output, line);
    if (dropped != 0) {
        put(output, "[warning] log: " + std::to_string(dropped) + " lines left out (the console was not being read)\n");
    }
    if (!last.empty()) put(output, last);
}

void console_thread() {
    Console& c = console();
    for (;;) {
        {
            std::unique_lock lock(c.queue_mutex);
            c.wake.wait(lock, [&] { return !c.queued.empty(); });
        }
        write_through({});
    }
}

void write_console(LogLevel level, std::string_view channel, std::string_view text) {
    std::string line = console_line(level, channel, text);
    if (level >= LogLevel::warning) {
        write_through(line);
        return;
    }
    Console& c = console();
    {
        const std::lock_guard lock(c.queue_mutex);
        if (!c.started) {
            // (No thread to be had: written here, as before.)
            try {
                std::thread(console_thread).detach();
                c.started = true;
                std::atexit([] { flush_console_log(); });
            } catch (...) {
            }
        }
        if (c.started) {
            if (c.queued.size() >= k_most_queued) {
                ++c.dropped;
            } else {
                c.queued.push_back(std::move(line));
            }
            line.clear();
        }
    }
    if (!line.empty()) {
        write_through(line);
    } else {
        c.wake.notify_one();
    }
}

} // namespace

const char* to_string(LogLevel level) {
    switch (level) {
    case LogLevel::trace: return "trace";
    case LogLevel::info: return "info";
    case LogLevel::warning: return "warning";
    case LogLevel::error: return "error";
    }
    return "unknown";
}

LogSinkId add_log_sink(LogSink sink, LogLevel min_level) {
    if (t_in_sink) {
        // Locking here would deadlock on the mutex the sink already holds.
        GIANT_ASSERT(false, "sinks must not add sinks");
        return 0;
    }
    LogState& s = state();
    std::lock_guard lock(s.mutex);
    const LogSinkId id = s.next_id++;
    s.sinks.push_back({id, std::move(sink), min_level});
    return id;
}

void remove_log_sink(LogSinkId id) {
    if (t_in_sink) {
        GIANT_ASSERT(false, "sinks must not remove sinks");
        return;
    }
    LogState& s = state();
    std::lock_guard lock(s.mutex);
    std::erase_if(s.sinks, [id](const SinkEntry& e) { return e.id == id; });
}

void set_console_logging(bool enabled) {
    if (t_in_sink) {
        GIANT_ASSERT(false, "sinks must not change console logging");
        return;
    }
    LogState& s = state();
    std::lock_guard lock(s.mutex);
    s.console = enabled;
}

void flush_console_log() { write_through({}); }

namespace detail {

void set_console_output(void (*output)(std::string_view)) {
    Console& c = console();
    write_through({}); // (what was logged before goes where it was meant to)
    const std::lock_guard writing(c.write_mutex);
    const std::lock_guard lock(c.queue_mutex);
    c.output = output;
}

} // namespace detail

void log_message(LogLevel level, std::string_view channel, std::string_view text) {
    if (t_in_sink) {
        write_console(level, channel, text);
        return;
    }
    LogState& s = state();
    const LogRecord record{level, channel, text};
    // Sinks run under the lock so every sink sees records in the same order.
    std::lock_guard lock(s.mutex);
    if (s.console) {
        write_console(level, channel, text);
    }
    struct InSinkScope {
        InSinkScope() { t_in_sink = true; }
        ~InSinkScope() { t_in_sink = false; }
        InSinkScope(const InSinkScope&) = delete;
        InSinkScope& operator=(const InSinkScope&) = delete;
    } in_sink;
    for (const SinkEntry& entry : s.sinks) {
        if (level >= entry.min_level) {
            entry.sink(record);
        }
    }
}

} // namespace giant
