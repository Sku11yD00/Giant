#include "giant/platform/process.h"

#include "giant/core/text.h"
#include "giant/core/text_files.h"
#include "giant/core/types.h"

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <limits>
#include <thread>
#include <vector>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <cerrno>
#include <csignal>
#include <cstring>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <spawn.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
extern char** environ;
// glibc 2.34 and later close every descriptor from one up in the program started (one action).
#if defined(__GLIBC__) && defined(__GLIBC_PREREQ)
#if __GLIBC_PREREQ(2, 34)
#define GIANT_SPAWN_CLOSEFROM 1
#endif
#endif
#endif

namespace giant::platform {

namespace fs = std::filesystem;

namespace {

bool runnable(const fs::path& p) {
    std::error_code ec;
    if (!fs::is_regular_file(p, ec)) return false;
#if defined(_WIN32)
    return true;
#else
    return ::access(p.c_str(), X_OK) == 0;
#endif
}

constexpr auto k_poll = std::chrono::milliseconds(20);
constexpr usize k_piece = usize{1} << 20; // written to a program's input at a time (stop looked at between)

} // namespace

fs::path find_on_path(std::string_view name) {
    if (name.empty() || name.find('/') != std::string_view::npos || name.find('\\') != std::string_view::npos) return {};
    const fs::path::string_type list = environment_path("PATH").native();
#if defined(_WIN32)
    const fs::path::value_type separator = L';';
#else
    const fs::path::value_type separator = ':';
#endif
    const fs::path file = path_from_utf8(std::string(name));
    usize begin = 0;
    while (begin <= list.size()) {
        usize end = list.find(separator, begin);
        if (end == fs::path::string_type::npos) end = list.size();
        fs::path::string_type folder = list.substr(begin, end - begin);
#if defined(_WIN32)
        // (A folder may be written in quotes there.)
        if (folder.size() >= 2 && folder.front() == L'"' && folder.back() == L'"') folder = folder.substr(1, folder.size() - 2);
#endif
        // (Only absolute folders: an empty or relative one is the working folder, whatever lies there.)
        if (!folder.empty() && fs::path(folder).is_absolute()) {
            const fs::path at = fs::path(folder) / file;
#if defined(_WIN32)
            // (What Windows runs by such a name: name.exe or name.com, never a bare file of that name.)
            for (const wchar_t* extension : {L".exe", L".com"}) {
                fs::path program = at;
                program += extension;
                if (runnable(program)) return program;
            }
#else
            if (runnable(at)) return at;
#endif
        }
        begin = end + 1;
    }
    return {};
}

std::string windows_command_line(std::span<const std::string> args) {
    std::string out;
    for (usize a = 0; a < args.size(); ++a) {
        const std::string& arg = args[a];
        if (a > 0) out += ' ';
        const bool plain = !arg.empty() && arg.find_first_of(" \t\n\v\"") == std::string::npos;
        if (plain) {
            out += arg;
            continue;
        }
        out += '"';
        usize slashes = 0;
        for (const char c : arg) {
            if (c == '\\') {
                ++slashes;
                continue;
            }
            if (c == '"') {
                out.append(slashes * 2 + 1, '\\'); // (those before it, doubled, and one for the quote)
            } else {
                out.append(slashes, '\\');
            }
            slashes = 0;
            out += c;
        }
        out.append(slashes * 2, '\\'); // (before the closing quote: doubled)
        out += '"';
    }
    return out;
}

ProcessResult run_process(const fs::path& program, std::span<const std::string> args, const fs::path& log,
                          const std::atomic<bool>* stop) {
    Process process;
    const std::string error = process.start(program, args, log);
    if (!error.empty()) {
        ProcessResult out;
        out.error = error;
        return out;
    }
    return process.wait(stop);
}

Process::~Process() {
    close_input();
    if (running()) kill_and_reap();
}

#if defined(_WIN32)

namespace {

// `text` (UTF-8) as UTF-16. False: it is not valid UTF-8 (nothing is run then).
bool wide(const std::string& text, std::wstring& out) {
    out.clear();
    if (text.empty()) return true;
    if (text.size() > static_cast<usize>(std::numeric_limits<int>::max())) return false;
    const int size = static_cast<int>(text.size());
    const int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(), size, nullptr, 0);
    if (n <= 0) return false;
    out.assign(static_cast<usize>(n), L'\0');
    return MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(), size, out.data(), n) == n;
}

std::string last_error_text(const char* what) { return std::string(what) + " failed (error " + std::to_string(GetLastError()) + ")"; }

HANDLE as_handle(void* h) { return static_cast<HANDLE>(h); }

void close_handle(HANDLE h) {
    if (h != INVALID_HANDLE_VALUE && h != nullptr) CloseHandle(h);
}

} // namespace

std::string Process::start(const fs::path& program, std::span<const std::string> args, const fs::path& log, bool piped) {
    if (running()) return "a program is running already";
    close_input();
    std::vector<std::string> all;
    all.reserve(args.size() + 1);
    all.push_back(path_to_utf8(program));
    all.insert(all.end(), args.begin(), args.end());
    std::wstring command;
    if (!wide(windows_command_line(all), command) || command.empty()) return "an argument is not valid UTF-8";
    if (command.size() >= 32767) return "the command line is too long";

    SECURITY_ATTRIBUTES inherit{};
    inherit.nLength = sizeof(inherit);
    inherit.bInheritHandle = TRUE;
    HANDLE input = INVALID_HANDLE_VALUE;
    HANDLE feed = INVALID_HANDLE_VALUE; // the pipe's end written here (not inherited)
    if (piped) {
        // (Made with neither end inheritable; then only the end the program reads is: the one
        // written here is never inheritable, not even for a moment.)
        HANDLE read_end = nullptr, write_end = nullptr;
        if (!CreatePipe(&read_end, &write_end, nullptr, 1u << 20)) return last_error_text("CreatePipe");
        if (!SetHandleInformation(read_end, HANDLE_FLAG_INHERIT, HANDLE_FLAG_INHERIT)) {
            const std::string why = last_error_text("SetHandleInformation");
            close_handle(read_end);
            close_handle(write_end);
            return why;
        }
        input = read_end;
        feed = write_end;
    } else {
        input = CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, &inherit, OPEN_EXISTING,
                            FILE_ATTRIBUTE_NORMAL, nullptr);
    }
    // (The log opened as itself, never through a link or other reparse point at its path.)
    HANDLE output = log.empty() ? CreateFileW(L"NUL", GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, &inherit, OPEN_EXISTING,
                                              FILE_ATTRIBUTE_NORMAL, nullptr)
                                : CreateFileW(log.c_str(), GENERIC_WRITE, FILE_SHARE_READ, &inherit, CREATE_ALWAYS,
                                              FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    const auto close_all = [&] {
        close_handle(input);
        close_handle(output);
        close_handle(feed);
    };
    if (input == INVALID_HANDLE_VALUE || output == INVALID_HANDLE_VALUE) {
        const std::string why = input != INVALID_HANDLE_VALUE && !log.empty() ? "the log " + path_to_utf8(log) + " could not be made"
                                                                              : "NUL could not be opened";
        close_all();
        return why;
    }

    // Only these two handles are inherited (not every inheritable one the editor holds).
    HANDLE handles[2] = {input, output};
    SIZE_T list_bytes = 0;
    InitializeProcThreadAttributeList(nullptr, 1, 0, &list_bytes);
    std::vector<unsigned char> list_storage(list_bytes);
    auto* list = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(list_storage.data());
    if (!InitializeProcThreadAttributeList(list, 1, 0, &list_bytes)) {
        const std::string why = last_error_text("InitializeProcThreadAttributeList");
        close_all();
        return why;
    }
    if (!UpdateProcThreadAttribute(list, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, handles, sizeof(handles), nullptr, nullptr)) {
        const std::string why = last_error_text("UpdateProcThreadAttribute");
        DeleteProcThreadAttributeList(list);
        close_all();
        return why;
    }
    STARTUPINFOEXW startup{};
    startup.StartupInfo.cb = sizeof(startup);
    startup.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
    startup.StartupInfo.hStdInput = input;
    startup.StartupInfo.hStdOutput = output;
    startup.StartupInfo.hStdError = output;
    startup.lpAttributeList = list;
    PROCESS_INFORMATION process{};
    const std::wstring application = program.wstring();
    const BOOL made = CreateProcessW(application.c_str(), command.data(), nullptr, nullptr, TRUE,
                                     EXTENDED_STARTUPINFO_PRESENT | CREATE_NO_WINDOW, nullptr, nullptr,
                                     &startup.StartupInfo, &process);
    const std::string why = made ? std::string() : last_error_text("CreateProcessW");
    DeleteProcThreadAttributeList(list);
    close_handle(input); // (the program's now)
    close_handle(output);
    if (!made) {
        close_handle(feed);
        return why;
    }
    CloseHandle(process.hThread);
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_process = process.hProcess;
        m_killed.store(false, std::memory_order_release);
    }
    m_input = piped ? feed : nullptr;
    return {};
}

bool Process::write(std::span<const u8> bytes, const std::atomic<bool>* stop) {
    if (m_input == nullptr) return false;
    usize at = 0;
    while (at < bytes.size()) {
        if (stop != nullptr && stop->load(std::memory_order_acquire)) return false;
        if (m_killed.load(std::memory_order_acquire)) return false;
        const DWORD n = static_cast<DWORD>(std::min(bytes.size() - at, k_piece));
        DWORD wrote = 0;
        // (Its reader gone: ERROR_BROKEN_PIPE or ERROR_NO_DATA, no signal. Blocked while it reads
        // nothing, kill() from another thread ends it so: its end of the pipe goes with it.)
        if (!WriteFile(as_handle(m_input), bytes.data() + at, n, &wrote, nullptr) || wrote == 0) return false;
        at += wrote;
    }
    return true;
}

void Process::close_input() {
    if (m_input == nullptr) return;
    CloseHandle(as_handle(m_input));
    m_input = nullptr;
}

bool Process::running() const { return m_process != nullptr; }

void Process::kill() {
    std::lock_guard<std::mutex> lock(m_mutex);
    if (m_process == nullptr) return;
    m_killed.store(true, std::memory_order_release);
    TerminateProcess(as_handle(m_process), 1);
}

void Process::kill_and_reap() {
    std::lock_guard<std::mutex> lock(m_mutex);
    if (m_process == nullptr) return;
    TerminateProcess(as_handle(m_process), 1);
    WaitForSingleObject(as_handle(m_process), INFINITE);
    CloseHandle(as_handle(m_process));
    m_process = nullptr;
}

ProcessResult Process::wait(const std::atomic<bool>* stop) {
    ProcessResult out;
    close_input();
    if (m_process == nullptr) {
        out.error = "no program is running";
        return out;
    }
    out.started = true;
    for (;;) {
        const DWORD waited = WaitForSingleObject(as_handle(m_process), static_cast<DWORD>(k_poll.count()));
        if (waited == WAIT_OBJECT_0) break;
        if (waited != WAIT_TIMEOUT) {
            out.error = last_error_text("WaitForSingleObject");
            kill_and_reap();
            return out;
        }
        if (stop != nullptr && stop->load(std::memory_order_acquire)) {
            kill_and_reap();
            out.stopped = true;
            return out;
        }
    }
    std::lock_guard<std::mutex> lock(m_mutex);
    out.stopped = m_killed.load(std::memory_order_acquire); // (killed by kill(): no exit code of its own)
    DWORD code = 0;
    if (!out.stopped && GetExitCodeProcess(as_handle(m_process), &code)) out.exit_code = static_cast<int>(code);
    CloseHandle(as_handle(m_process));
    m_process = nullptr;
    return out;
}

#else

namespace {

std::string errno_text(const char* what, int error) { return std::string(what) + " failed: " + std::strerror(error); }

} // namespace

std::string Process::start(const fs::path& program, std::span<const std::string> args, const fs::path& log, bool piped) {
    if (running()) return "a program is running already";
    close_input();
    std::vector<std::string> all;
    all.reserve(args.size() + 1);
    all.push_back(program.native());
    all.insert(all.end(), args.begin(), args.end());
    std::vector<char*> argv;
    argv.reserve(all.size() + 1);
    for (std::string& a : all) argv.push_back(a.data());
    argv.push_back(nullptr);

    // Its input: a pipe (both ends kept from any other program started meanwhile), or nothing.
    int pipe_ends[2] = {-1, -1};
    const auto close_pipe = [&pipe_ends] {
        for (int& end : pipe_ends) {
            if (end >= 0) ::close(end);
            end = -1;
        }
    };
    if (piped) {
#if defined(__linux__)
        if (pipe2(pipe_ends, O_CLOEXEC) != 0) return errno_text("pipe2", errno);
#else
        if (pipe(pipe_ends) != 0) return errno_text("pipe", errno);
        (void)fcntl(pipe_ends[0], F_SETFD, FD_CLOEXEC);
        (void)fcntl(pipe_ends[1], F_SETFD, FD_CLOEXEC);
#endif
        // (Both above the standard three: the read end at 0 would be dup2'd onto itself, its
        // close-on-exec kept, and closed in the program; at 1 or 2 the log would replace it.)
        for (int& end : pipe_ends) {
            if (end > 2) continue;
            const int moved = fcntl(end, F_DUPFD_CLOEXEC, 3);
            if (moved < 0) {
                const int error = errno;
                close_pipe();
                return errno_text("fcntl(F_DUPFD_CLOEXEC)", error);
            }
            ::close(end);
            end = moved;
        }
        // (The end written here never blocks: write() waits in poll, `stop` looked at. The
        // program's end is another open file, still blocking.)
        const int flags = fcntl(pipe_ends[1], F_GETFL);
        if (flags < 0 || fcntl(pipe_ends[1], F_SETFL, flags | O_NONBLOCK) != 0) {
            const int error = errno;
            close_pipe();
            return errno_text("fcntl(O_NONBLOCK)", error);
        }
#if defined(F_SETNOSIGPIPE)
        (void)fcntl(pipe_ends[1], F_SETNOSIGPIPE, 1); // (its reader gone: EPIPE, no signal)
#endif
    }

    posix_spawn_file_actions_t actions;
    if (posix_spawn_file_actions_init(&actions) != 0) {
        close_pipe();
        return "posix_spawn_file_actions_init failed";
    }
    posix_spawnattr_t attributes;
    if (posix_spawnattr_init(&attributes) != 0) {
        posix_spawn_file_actions_destroy(&actions);
        close_pipe();
        return "posix_spawnattr_init failed";
    }
    const std::string log_path = log.empty() ? std::string("/dev/null") : log.native();
    int failed = piped ? posix_spawn_file_actions_adddup2(&actions, pipe_ends[0], 0)
                       : posix_spawn_file_actions_addopen(&actions, 0, "/dev/null", O_RDONLY, 0);
    // (The log never opened through a link at its path.)
    if (failed == 0) {
        failed = posix_spawn_file_actions_addopen(&actions, 1, log_path.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW, 0644);
    }
    if (failed == 0) failed = posix_spawn_file_actions_adddup2(&actions, 1, 2);
    // Every other descriptor the editor holds (files, sockets, other pipes) closed in it.
#if defined(GIANT_SPAWN_CLOSEFROM)
    if (failed == 0) failed = posix_spawn_file_actions_addclosefrom_np(&actions, 3);
#elif defined(__APPLE__)
    if (failed == 0) failed = posix_spawnattr_setflags(&attributes, POSIX_SPAWN_CLOEXEC_DEFAULT);
#else
    {
        const long most = sysconf(_SC_OPEN_MAX);
        const int last = static_cast<int>(std::clamp<long>(most, 3, 65536));
        for (int fd = 3; fd < last && failed == 0; ++fd) {
            if (fcntl(fd, F_GETFD) != -1) failed = posix_spawn_file_actions_addclose(&actions, fd);
        }
    }
#endif
    pid_t pid = 0;
    if (failed == 0) failed = posix_spawn(&pid, program.c_str(), &actions, &attributes, argv.data(), environ);
    posix_spawn_file_actions_destroy(&actions);
    posix_spawnattr_destroy(&attributes);
    if (pipe_ends[0] >= 0) {
        ::close(pipe_ends[0]); // (the program's now)
        pipe_ends[0] = -1;
    }
    if (failed != 0) {
        close_pipe();
        return errno_text("posix_spawn", failed);
    }
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_pid = static_cast<int>(pid);
        m_killed.store(false, std::memory_order_release);
    }
    m_input = pipe_ends[1];
    return {};
}

bool Process::write(std::span<const u8> bytes, const std::atomic<bool>* stop) {
    if (m_input < 0) return false;
#if !defined(F_SETNOSIGPIPE)
    // (Its reader gone, a write raises SIGPIPE, which would end the editor: held back on this
    // thread meanwhile, and the one raised taken before it is let through again.)
    sigset_t pipe_signal, before;
    sigemptyset(&pipe_signal);
    sigaddset(&pipe_signal, SIGPIPE);
    pthread_sigmask(SIG_BLOCK, &pipe_signal, &before);
#endif
    bool ok = true, broken = false;
    usize at = 0;
    while (at < bytes.size()) {
        if ((stop != nullptr && stop->load(std::memory_order_acquire)) || m_killed.load(std::memory_order_acquire)) {
            ok = false;
            break;
        }
        const usize n = std::min(bytes.size() - at, k_piece);
        const ssize_t wrote = ::write(m_input, bytes.data() + at, n); // (as much as the pipe has room for)
        if (wrote >= 0) {
            at += static_cast<usize>(wrote);
            continue;
        }
        const int error = errno;
        if (error == EINTR) continue;
#if EAGAIN != EWOULDBLOCK
        const bool full = error == EAGAIN || error == EWOULDBLOCK;
#else
        const bool full = error == EAGAIN;
#endif
        if (full) {
            // The pipe full: waited for room, 20 ms at most, then `stop` looked at again (a program
            // that reads nothing more, never ending, is not waited for forever). Its reader gone,
            // the next write says so.
            pollfd room{m_input, POLLOUT, 0};
            if (::poll(&room, 1, static_cast<int>(k_poll.count())) < 0 && errno != EINTR) {
                ok = false;
                break;
            }
            continue;
        }
        broken = error == EPIPE;
        ok = false;
        break;
    }
#if !defined(F_SETNOSIGPIPE)
    if (broken) {
        const timespec none{0, 0};
        while (sigtimedwait(&pipe_signal, nullptr, &none) == SIGPIPE) {
        }
    }
    pthread_sigmask(SIG_SETMASK, &before, nullptr);
#else
    (void)broken;
#endif
    return ok;
}

void Process::close_input() {
    if (m_input < 0) return;
    ::close(m_input);
    m_input = -1;
}

bool Process::running() const { return m_pid > 0; }

void Process::kill() {
    std::lock_guard<std::mutex> lock(m_mutex);
    if (m_pid <= 0) return; // (not started, or reaped: its pid may be another program's now)
    m_killed.store(true, std::memory_order_release);
    ::kill(static_cast<pid_t>(m_pid), SIGKILL);
}

void Process::kill_and_reap() {
    std::lock_guard<std::mutex> lock(m_mutex);
    if (m_pid <= 0) return;
    const pid_t pid = static_cast<pid_t>(m_pid);
    ::kill(pid, SIGKILL);
    int status = 0;
    while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {
    }
    m_pid = -1;
}

ProcessResult Process::wait(const std::atomic<bool>* stop) {
    ProcessResult out;
    close_input();
    if (m_pid <= 0) {
        out.error = "no program is running";
        return out;
    }
    out.started = true;
    const pid_t pid = static_cast<pid_t>(m_pid);
    int status = 0;
    for (;;) {
        bool ended = false;
        int failed = 0;
        {
            // (Reaped under the lock: kill() never sends to its pid once another program may have it.)
            std::lock_guard<std::mutex> lock(m_mutex);
            const pid_t done = waitpid(pid, &status, WNOHANG);
            if (done == pid) {
                m_pid = -1;
                ended = true;
            } else if (done < 0 && errno != EINTR) {
                failed = errno;
            }
        }
        if (ended) break;
        if (failed != 0) {
            // (Not left running unwatched: killed and waited for.)
            out.error = errno_text("waitpid", failed);
            kill_and_reap();
            return out;
        }
        if (stop != nullptr && stop->load(std::memory_order_acquire)) {
            kill_and_reap();
            out.stopped = true;
            return out;
        }
        std::this_thread::sleep_for(k_poll);
    }
    if (m_killed.load(std::memory_order_acquire)) {
        out.stopped = true; // (killed by kill(): no exit code of its own)
    } else if (WIFEXITED(status)) {
        out.exit_code = WEXITSTATUS(status);
    } else if (WIFSIGNALED(status)) {
        out.exit_code = 128 + WTERMSIG(status);
    }
    return out;
}

#endif

void end_process_now(int code) {
#if defined(_WIN32)
    ::TerminateProcess(::GetCurrentProcess(), static_cast<UINT>(code)); // (ExitProcess would run the driver's own way out)
#endif
    std::_Exit(code);
}

} // namespace giant::platform
