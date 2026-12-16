// Running another program (a tool such as ffmpeg): by its argument vector,
// never through a shell, so no argument is read as shell syntax whatever it
// holds (a path with spaces, quotes, `;` or `$`). Windows: CreateProcessW
// with each argument quoted as CommandLineToArgvW reads it back; elsewhere
// posix_spawn. Blocking: run it on a worker, never on the main thread.
#pragma once

#include <atomic>
#include <filesystem>
#include <span>
#include <string>
#include <string_view>

namespace giant::platform {

// The program `name` (a bare name, no folder) in a folder the PATH
// environment variable lists, as a file that can be run (Windows: `name`
// and `name.exe`). Empty: not found.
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

// Runs `program` (a path to it) with `args` (after the program's own name,
// UTF-8) and waits for it to end. Its standard output and error go to `log`
// (made or emptied; empty path: thrown away), its input is empty. While it
// runs `stop` (when given) is looked at every 20 ms: once true, the program
// is killed and `stopped` set.
ProcessResult run_process(const std::filesystem::path& program, std::span<const std::string> args,
                          const std::filesystem::path& log, const std::atomic<bool>* stop = nullptr);

} // namespace giant::platform
