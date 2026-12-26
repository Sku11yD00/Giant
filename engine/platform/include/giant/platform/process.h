// Running another program (a tool such as ffmpeg): by its argument vector,
// never through a shell, so no argument is read as shell syntax whatever it
// holds (a path with spaces, quotes, `;` or `$`). Windows: CreateProcessW
// with each argument quoted as CommandLineToArgvW reads it back, only its
// own handles inherited; elsewhere posix_spawn, every descriptor but its
// standard three closed in it. Blocking: run it on a worker, never on the
// main thread.
#pragma once

#include "giant/core/types.h"

#include <atomic>
#include <filesystem>
#include <mutex>
#include <span>
#include <string>
#include <string_view>

namespace giant::platform {

// The program `name` (a bare name, no folder) in a folder the PATH
// environment variable lists (absolute folders only: a relative one would
// be the working folder's), as a file that can be run (Windows: `name.exe`
// or `name.com`, never the bare name). Empty: not found.
std::filesystem::path find_on_path(std::string_view name);

// The Windows command line for `args` (UTF-8; the program first): each
// quoted so that CommandLineToArgvW and the C runtime read back exactly
// those arguments (backslashes doubled before a quote, quotes escaped).
// Pure, for any platform (tested everywhere).
std::string windows_command_line(std::span<const std::string> args);

struct ProcessResult {
    bool started = false;  // the program ran (false: `error` says why not)
    bool stopped = false;  // ended by `stop` (killed)
    int exit_code = -1;    // its exit code when it ended by itself (a signal: 128 + it)
    std::string error;
};

// A program running: started, fed its input (when it reads it from a pipe),
// waited for. One still running when this goes is killed and waited for.
class Process {
public:
    Process() = default;
    ~Process();
    Process(const Process&) = delete;
    Process& operator=(const Process&) = delete;

    // Starts `program` (a path to it) with `args` (after the program's own
    // name, UTF-8). Its standard output and error go to `log` (made or
    // emptied, never through a link at that path; empty path: thrown away).
    // Its input: with `piped`, a pipe write() fills; else empty. Empty:
    // started; else why not.
    std::string start(const std::filesystem::path& program, std::span<const std::string> args,
                      const std::filesystem::path& log, bool piped = false);
    // All of `bytes` written to its input (waits while it reads behind), with
    // `stop` looked at every 20 ms meanwhile, also while it reads nothing
    // (POSIX: the pipe written without blocking; Windows: a write it never
    // takes ends when kill() is called). False: it no longer reads (ended,
    // killed, or closed its input; no signal raised here), or stopped.
    bool write(std::span<const u8> bytes, const std::atomic<bool>* stop = nullptr);
    // (Any thread, while another writes to it or waits for it.) Kills it, when
    // running: a write() waiting on it ends (false), and wait() says `stopped`.
    void kill();
    // Its input closed: the end of what it reads.
    void close_input();
    // Waits for it to end. While it runs `stop` (when given) is looked at
    // every 20 ms: once true, it is killed and `stopped` set.
    ProcessResult wait(const std::atomic<bool>* stop = nullptr);
    bool running() const;

private:
    void kill_and_reap();
    // Held to change which program this is (started, reaped) and by kill(): it
    // never kills one already reaped (its pid or handle taken by another).
    std::mutex m_mutex;
    std::atomic<bool> m_killed{false};
#if defined(_WIN32)
    void* m_process = nullptr; // HANDLE
    void* m_input = nullptr;   // HANDLE: the pipe's end written here
#else
    int m_pid = -1;
    int m_input = -1;
#endif
};

// Runs `program` with `args` and waits for it to end (Process: start, then
// wait), its input empty.
ProcessResult run_process(const std::filesystem::path& program, std::span<const std::string> args,
                          const std::filesystem::path& log, const std::atomic<bool>* stop = nullptr);

// Ends this program at once, with nothing run on the way out: no destructors, no waiting for other
// threads. Only for when there is nothing to save and a thread that cannot be stopped is at work (a
// graphics driver compiling for tens of seconds after the window was closed). Flush the log before.
[[noreturn]] void end_process_now(int code);

} // namespace giant::platform
