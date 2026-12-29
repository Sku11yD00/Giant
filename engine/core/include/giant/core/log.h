// Thread-safe logging with pluggable sinks, so the editor and the AI layer can
// read the same log a person sees.
#pragma once

#include <functional>
#include <string>
#include <string_view>

namespace giant {

enum class LogLevel { trace, info, warning, error };

const char* to_string(LogLevel level);

struct LogRecord {
    LogLevel level;
    std::string_view channel; // e.g. "render", "streaming", "giant"
    std::string_view text;
};

using LogSink = std::function<void(const LogRecord&)>;
using LogSinkId = int;

// Adds a sink that receives every record at or above `min_level`.
// Sinks must not call add_log_sink, remove_log_sink or set_console_logging
// (that asserts and is ignored); logging from inside a sink goes to stderr.
LogSinkId add_log_sink(LogSink sink, LogLevel min_level = LogLevel::trace);
void remove_log_sink(LogSinkId id);

// Turns the built-in stderr sink on or off (on by default).
void set_console_logging(bool enabled);

// The console's lines are written by a thread of their own, so that a console nobody reads
// (a window with text selected, a slow pipe) never holds the log: every line is queued, and
// only an error waits, by itself, until all that is queued and its own line are written.
// flush_console_log() writes what is queued now (a normal exit does it by itself, then ends the thread).
// try_flush_console_log(): the same without waiting for anything, for a crash handler
// (false: the writer was busy, nothing written). Sinks are still run by the thread that
// logs, in order, as before.
void flush_console_log();
bool try_flush_console_log() noexcept;

namespace detail {
// Tests: the console's lines go to `output` instead of stderr (null: stderr again).
void set_console_output(void (*output)(std::string_view));
} // namespace detail

void log_message(LogLevel level, std::string_view channel, std::string_view text);

inline void log_info(std::string_view channel, std::string_view text) {
    log_message(LogLevel::info, channel, text);
}
inline void log_warning(std::string_view channel, std::string_view text) {
    log_message(LogLevel::warning, channel, text);
}
inline void log_error(std::string_view channel, std::string_view text) {
    log_message(LogLevel::error, channel, text);
}

} // namespace giant
