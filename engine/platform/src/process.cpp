#include "giant/platform/process.h"

#include "giant/core/text.h"
#include "giant/core/text_files.h"
#include "giant/core/types.h"

#include <chrono>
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
#include <spawn.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
extern char** environ;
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
        if (!folder.empty()) {
            const fs::path at = fs::path(folder) / file;
            if (runnable(at)) return at;
#if defined(_WIN32)
            fs::path exe = at;
            exe += L".exe";
            if (runnable(exe)) return exe;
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

#if defined(_WIN32)

namespace {

std::wstring wide(const std::string& text) {
    if (text.empty()) return {};
    const int n = MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0);
    if (n <= 0) return {};
    std::wstring out(static_cast<usize>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), out.data(), n);
    return out;
}

std::string last_error_text(const char* what) { return std::string(what) + " failed (error " + std::to_string(GetLastError()) + ")"; }

} // namespace

ProcessResult run_process(const fs::path& program, std::span<const std::string> args, const fs::path& log,
                          const std::atomic<bool>* stop) {
    ProcessResult out;
    std::vector<std::string> all;
    all.reserve(args.size() + 1);
    all.push_back(path_to_utf8(program));
    all.insert(all.end(), args.begin(), args.end());
    std::wstring command = wide(windows_command_line(all));
    if (command.size() >= 32767) {
        out.error = "the command line is too long";
        return out;
    }

    SECURITY_ATTRIBUTES inherit{};
    inherit.nLength = sizeof(inherit);
    inherit.bInheritHandle = TRUE;
    HANDLE input = CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, &inherit, OPEN_EXISTING,
                               FILE_ATTRIBUTE_NORMAL, nullptr);
    HANDLE output = log.empty() ? CreateFileW(L"NUL", GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, &inherit, OPEN_EXISTING,
                                              FILE_ATTRIBUTE_NORMAL, nullptr)
                                : CreateFileW(log.c_str(), GENERIC_WRITE, FILE_SHARE_READ, &inherit, CREATE_ALWAYS,
                                              FILE_ATTRIBUTE_NORMAL, nullptr);
    const auto close = [](HANDLE h) {
        if (h != INVALID_HANDLE_VALUE && h != nullptr) CloseHandle(h);
    };
    if (input == INVALID_HANDLE_VALUE || output == INVALID_HANDLE_VALUE) {
        out.error = output == INVALID_HANDLE_VALUE ? "the log " + path_to_utf8(log) + " could not be made" : "NUL could not be opened";
        close(input);
        close(output);
        return out;
    }

    // Only these two handles are inherited (not every inheritable one the editor holds).
    HANDLE handles[2] = {input, output};
    SIZE_T list_bytes = 0;
    InitializeProcThreadAttributeList(nullptr, 1, 0, &list_bytes);
    std::vector<unsigned char> list_storage(list_bytes);
    auto* list = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(list_storage.data());
    if (!InitializeProcThreadAttributeList(list, 1, 0, &list_bytes)) {
        out.error = last_error_text("InitializeProcThreadAttributeList");
        close(input);
        close(output);
        return out;
    }
    if (!UpdateProcThreadAttribute(list, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, handles, sizeof(handles), nullptr, nullptr)) {
        out.error = last_error_text("UpdateProcThreadAttribute");
        DeleteProcThreadAttributeList(list);
        close(input);
        close(output);
        return out;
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
    if (!made) out.error = last_error_text("CreateProcessW");
    DeleteProcThreadAttributeList(list);
    close(input);
    close(output);
    if (!made) return out;
    out.started = true;
    CloseHandle(process.hThread);
    for (;;) {
        const DWORD waited = WaitForSingleObject(process.hProcess, static_cast<DWORD>(k_poll.count()));
        if (waited == WAIT_OBJECT_0) break;
        if (waited != WAIT_TIMEOUT) {
            out.error = last_error_text("WaitForSingleObject");
            TerminateProcess(process.hProcess, 1);
            WaitForSingleObject(process.hProcess, INFINITE);
            break;
        }
        if (stop != nullptr && stop->load(std::memory_order_acquire)) {
            TerminateProcess(process.hProcess, 1);
            WaitForSingleObject(process.hProcess, INFINITE);
            out.stopped = true;
            break;
        }
    }
    DWORD code = 0;
    if (!out.stopped && GetExitCodeProcess(process.hProcess, &code)) out.exit_code = static_cast<int>(code);
    CloseHandle(process.hProcess);
    return out;
}

#else

ProcessResult run_process(const fs::path& program, std::span<const std::string> args, const fs::path& log,
                          const std::atomic<bool>* stop) {
    ProcessResult out;
    std::vector<std::string> all;
    all.reserve(args.size() + 1);
    all.push_back(program.native());
    all.insert(all.end(), args.begin(), args.end());
    std::vector<char*> argv;
    argv.reserve(all.size() + 1);
    for (std::string& a : all) argv.push_back(a.data());
    argv.push_back(nullptr);

    posix_spawn_file_actions_t actions;
    if (posix_spawn_file_actions_init(&actions) != 0) {
        out.error = "posix_spawn_file_actions_init failed";
        return out;
    }
    const std::string log_path = log.empty() ? std::string("/dev/null") : log.native();
    int failed = posix_spawn_file_actions_addopen(&actions, 0, "/dev/null", O_RDONLY, 0);
    if (failed == 0) failed = posix_spawn_file_actions_addopen(&actions, 1, log_path.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (failed == 0) failed = posix_spawn_file_actions_adddup2(&actions, 1, 2);
    pid_t pid = 0;
    if (failed == 0) failed = posix_spawn(&pid, program.c_str(), &actions, nullptr, argv.data(), environ);
    posix_spawn_file_actions_destroy(&actions);
    if (failed != 0) {
        out.error = std::string("posix_spawn failed: ") + std::strerror(failed);
        return out;
    }
    out.started = true;
    int status = 0;
    for (;;) {
        const pid_t done = waitpid(pid, &status, WNOHANG);
        if (done == pid) break;
        if (done < 0 && errno != EINTR) {
            out.error = std::string("waitpid failed: ") + std::strerror(errno);
            return out;
        }
        if (stop != nullptr && stop->load(std::memory_order_acquire)) {
            kill(pid, SIGKILL);
            while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {
            }
            out.stopped = true;
            return out;
        }
        std::this_thread::sleep_for(k_poll);
    }
    if (WIFEXITED(status)) {
        out.exit_code = WEXITSTATUS(status);
    } else if (WIFSIGNALED(status)) {
        out.exit_code = 128 + WTERMSIG(status);
    }
    return out;
}

#endif

} // namespace giant::platform
