#include "giant/platform/process.h"

#include "giant_test.h"

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <random>
#include <string>
#include <thread>
#include <vector>

#if !defined(_WIN32)
#include <sys/wait.h>
#include <unistd.h>
#endif

using namespace giant;
using namespace giant::platform;
namespace fs = std::filesystem;

GIANT_TEST("process: Windows command lines quote each argument so it reads back whole") {
    const std::vector<std::string> plain = {"ffmpeg", "-i", "a.png"};
    GIANT_CHECK(windows_command_line(plain) == "ffmpeg -i a.png");
    const std::vector<std::string> spaced = {"C:\\Program Files\\ffmpeg.exe", "my file.png", ""};
    GIANT_CHECK(windows_command_line(spaced) == "\"C:\\Program Files\\ffmpeg.exe\" \"my file.png\" \"\"");
    // Quotes escaped, backslashes before a quote (or the closing quote) doubled, others left.
    const std::vector<std::string> tricky = {"a\"b", "c:\\dir\\", "x\\\"y", "a\\b c", "& | ; $(rm) %PATH%"};
    GIANT_CHECK(windows_command_line(tricky) ==
                "\"a\\\"b\" c:\\dir\\ \"x\\\\\\\"y\" \"a\\b c\" \"& | ; $(rm) %PATH%\"");
    const std::vector<std::string> trailing = {"dir with space\\"};
    GIANT_CHECK(windows_command_line(trailing) == "\"dir with space\\\\\"");
}

GIANT_TEST("process: run by its argument vector, its output logged, its exit code kept, killed when stopped") {
    const fs::path dir = fs::temp_directory_path() / ("giant_process_" + std::to_string(std::random_device{}()));
    fs::create_directories(dir);
    const fs::path log = dir / "out.log";
#if defined(_WIN32)
    const fs::path shell = find_on_path("cmd");
    GIANT_CHECK(!shell.empty());
    const std::vector<std::string> says = {"/c", "echo said & exit 3"};
    const std::vector<std::string> waits = {"/c", "ping -n 30 127.0.0.1 > NUL"};
#else
    const fs::path shell = find_on_path("sh");
    GIANT_CHECK(!shell.empty());
    // (The argument with a quote, `;` and `$` reaches the program as one: echoed back as it is.)
    const std::vector<std::string> says = {"-c", "echo said \"$0\"; exit 3", "a \"b\"; $HOME"};
    const std::vector<std::string> waits = {"-c", "sleep 30"};
#endif
    ProcessResult r = run_process(shell, says, log);
    GIANT_CHECK(r.started && !r.stopped && r.exit_code == 3);
    {
        std::ifstream in(log);
        const std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        GIANT_CHECK(text.find("said") != std::string::npos);
#if !defined(_WIN32)
        GIANT_CHECK(text.find("said a \"b\"; $HOME") != std::string::npos);
#endif
    }
    // Stopped: killed within a moment, not after its 30 s.
    std::atomic<bool> stop{false};
    const auto began = std::chrono::steady_clock::now();
    std::thread stopper([&stop] {
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
        stop.store(true);
    });
    r = run_process(shell, waits, {}, &stop);
    stopper.join();
    GIANT_CHECK(r.started && r.stopped);
    GIANT_CHECK(std::chrono::steady_clock::now() - began < std::chrono::seconds(10));
    // No such program: not started, and why.
    r = run_process(dir / "no_such_program", says, {});
    GIANT_CHECK(!r.started || r.exit_code == 127);
    GIANT_CHECK(find_on_path("no_such_program_giant").empty());
    GIANT_CHECK(find_on_path("../sh").empty());
    std::error_code ec;
    fs::remove_all(dir, ec);
}

GIANT_TEST("process: its input a pipe written a megabyte at a time; a reader gone is no signal, only false") {
    const fs::path dir = fs::temp_directory_path() / ("giant_process_pipe_" + std::to_string(std::random_device{}()));
    fs::create_directories(dir);
    const fs::path log = dir / "count.log";
#if defined(_WIN32)
    const fs::path shell = find_on_path("cmd");
    // (findstr reads its input to the end; /c:"x" matches nothing in zeros, so nothing is written.)
    const std::vector<std::string> counts = {"/c", "findstr /c:\"x\" & echo read"};
    const std::vector<std::string> leaves = {"/c", "exit 0"};
#else
    const fs::path shell = find_on_path("sh");
    const std::vector<std::string> counts = {"-c", "wc -c"};
    const std::vector<std::string> leaves = {"-c", "exit 0"};
#endif
    GIANT_CHECK(!shell.empty());
    {
        Process p;
        GIANT_CHECK(p.start(shell, counts, log, true).empty());
        GIANT_CHECK(p.running());
        const std::vector<u8> bytes(3 * 1024 * 1024 + 17, 0);
        GIANT_CHECK(p.write(bytes));
        const ProcessResult r = p.wait(); // (its input closed first: the end of what it reads)
        GIANT_CHECK(r.started && r.exit_code == 0 && !p.running());
        std::ifstream in(log);
        const std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
#if defined(_WIN32)
        GIANT_CHECK(text.find("read") != std::string::npos);
#else
        GIANT_CHECK(text.find(std::to_string(bytes.size())) != std::string::npos);
#endif
    }
    {
        // It ends without reading: writing fails (EPIPE, no SIGPIPE ending this test), its end still waited for.
        Process p;
        GIANT_CHECK(p.start(shell, leaves, {}, true).empty());
        const std::vector<u8> bytes(8 * 1024 * 1024, 1);
        GIANT_CHECK(!p.write(bytes));
        const ProcessResult r = p.wait();
        GIANT_CHECK(r.started && r.exit_code == 0);
    }
    {
        // Stopped while writing: false within a moment.
        Process p;
#if defined(_WIN32)
        const std::vector<std::string> sleeps = {"/c", "ping -n 30 127.0.0.1 > NUL"};
#else
        const std::vector<std::string> sleeps = {"-c", "sleep 30"};
#endif
        GIANT_CHECK(p.start(shell, sleeps, {}, true).empty());
        std::atomic<bool> stop{true};
        GIANT_CHECK(!p.write(std::vector<u8>(4 * 1024 * 1024, 2), &stop));
        const ProcessResult r = p.wait(&stop);
        GIANT_CHECK(r.stopped);
    }
    {
        // One left running when its Process goes: killed and waited for (no wait in the destructor's caller).
        const auto began = std::chrono::steady_clock::now();
        {
            Process p;
#if defined(_WIN32)
            GIANT_CHECK(p.start(shell, std::vector<std::string>{"/c", "ping -n 30 127.0.0.1 > NUL"}, {}).empty());
#else
            GIANT_CHECK(p.start(shell, std::vector<std::string>{"-c", "sleep 30"}, {}).empty());
#endif
        }
        GIANT_CHECK(std::chrono::steady_clock::now() - began < std::chrono::seconds(10));
    }
    std::error_code ec;
    fs::remove_all(dir, ec);
}

#if !defined(_WIN32)
GIANT_TEST("process: the log is never opened through a link; PATH's relative folders are skipped") {
    const fs::path dir = fs::temp_directory_path() / ("giant_process_link_" + std::to_string(std::random_device{}()));
    fs::create_directories(dir);
    const fs::path shell = find_on_path("sh");
    {
        std::ofstream(dir / "target.txt") << "kept";
    }
    fs::create_symlink(dir / "target.txt", dir / "link.log");
    const ProcessResult r = run_process(shell, std::vector<std::string>{"-c", "echo through"}, dir / "link.log");
    GIANT_CHECK(!r.started || r.exit_code != 0);
    {
        std::ifstream in(dir / "target.txt");
        const std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        GIANT_CHECK(text == "kept");
    }
    // A program in a relative PATH folder is not found; the same folder given whole is.
    fs::create_directories(dir / "bin");
    {
        std::ofstream(dir / "bin" / "giant_probe_tool") << "#!/bin/sh\n";
    }
    fs::permissions(dir / "bin" / "giant_probe_tool", fs::perms::owner_all);
    const char* was = std::getenv("PATH");
    const std::string before = was != nullptr ? was : "";
    const fs::path cwd = fs::current_path();
    fs::current_path(dir);
    setenv("PATH", "bin", 1);
    GIANT_CHECK(find_on_path("giant_probe_tool").empty());
    setenv("PATH", (dir / "bin").c_str(), 1);
    GIANT_CHECK(find_on_path("giant_probe_tool") == dir / "bin" / "giant_probe_tool");
    setenv("PATH", before.c_str(), 1);
    fs::current_path(cwd);
    std::error_code ec;
    fs::remove_all(dir, ec);
}
#endif

#if !defined(_WIN32)
GIANT_TEST("process: a program that reads nothing, never ending: write ends on stop or kill() within a moment") {
    using clock = std::chrono::steady_clock;
    const fs::path shell = find_on_path("sh");
    GIANT_CHECK(!shell.empty());
    const std::vector<std::string> deaf = {"-c", "exec sleep 30"}; // (its input never read)
    const std::vector<u8> bytes(64 * 1024 * 1024, 3);
    {
        Process p;
        GIANT_CHECK(p.start(shell, deaf, {}, true).empty());
        std::atomic<bool> stop{false};
        std::atomic<clock::rep> stopped_at{0};
        std::thread stopper([&] {
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
            stopped_at.store(clock::now().time_since_epoch().count());
            stop.store(true, std::memory_order_release);
        });
        const auto began = clock::now();
        GIANT_CHECK(!p.write(bytes, &stop));
        const auto returned = clock::now();
        stopper.join();
        const auto after_stop = returned - clock::time_point(clock::duration(stopped_at.load()));
        const double ms = std::chrono::duration<double, std::milli>(after_stop).count();
        std::printf("  write stopped %.1f ms after stop (%.1f ms in all)\n", ms,
                    std::chrono::duration<double, std::milli>(returned - began).count());
        GIANT_CHECK(ms < 10000.0); // (some 10 ms; a busy machine may take its time)
        const ProcessResult r = p.wait(&stop);
        GIANT_CHECK(r.started && r.stopped);
        GIANT_CHECK(clock::now() - began < std::chrono::seconds(20)); // (not its 30 s)
    }
    {
        // Killed from another thread (cancel): the write ends, wait says stopped.
        Process p;
        GIANT_CHECK(p.start(shell, deaf, {}, true).empty());
        std::thread killer([&p] {
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
            p.kill();
        });
        const auto began = clock::now();
        GIANT_CHECK(!p.write(bytes));
        killer.join();
        const ProcessResult r = p.wait();
        GIANT_CHECK(r.started && r.stopped && !p.running());
        GIANT_CHECK(clock::now() - began < std::chrono::seconds(20));
        p.kill(); // (reaped: nothing to kill, no pid another program may have now)
    }
}

GIANT_TEST("process: the pipe works with the standard input closed (its ends never 0, 1 or 2)") {
    const fs::path dir = fs::temp_directory_path() / ("giant_process_fd0_" + std::to_string(std::random_device{}()));
    fs::create_directories(dir);
    const int saved = ::dup(0);
    ::close(0); // (the pipe's read end would be made at 0)
    {
        Process p;
        GIANT_CHECK(p.start(find_on_path("sh"), std::vector<std::string>{"-c", "wc -c"}, dir / "count.log", true).empty());
        GIANT_CHECK(p.write(std::vector<u8>(100000, 4)));
        const ProcessResult r = p.wait();
        GIANT_CHECK(r.started && r.exit_code == 0);
    }
    if (saved >= 0) {
        ::dup2(saved, 0);
        ::close(saved);
    }
    std::ifstream in(dir / "count.log");
    const std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    GIANT_CHECK(text.find("100000") != std::string::npos);
    in.close();
    std::error_code ec;
    fs::remove_all(dir, ec);
}
#endif

#if defined(__linux__)
GIANT_TEST("process: descriptors the editor holds are not the program's") {
    const fs::path dir = fs::temp_directory_path() / ("giant_process_fd_" + std::to_string(std::random_device{}()));
    fs::create_directories(dir);
    // (Opened without close-on-exec, as a library might.)
    std::FILE* held = std::fopen((dir / "held.txt").c_str(), "w");
    GIANT_CHECK(held != nullptr);
    const int fd = fileno(held);
    const std::string script = "if [ -e /proc/$$/fd/" + std::to_string(fd) + " ]; then echo open; else echo closed; fi";
    const ProcessResult r = run_process(find_on_path("sh"), std::vector<std::string>{"-c", script}, dir / "fd.log");
    GIANT_CHECK(r.started && r.exit_code == 0);
    std::ifstream in(dir / "fd.log");
    const std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    GIANT_CHECK(text.find("closed") != std::string::npos);
    std::fclose(held);
    std::error_code ec;
    fs::remove_all(dir, ec);
}
#endif

#if !defined(_WIN32)
GIANT_TEST("process: ended at once, with a thread at work and nothing run on the way out") {
    const pid_t child = ::fork();
    GIANT_CHECK(child >= 0);
    if (child == 0) {
        struct Slow {
            ~Slow() { std::this_thread::sleep_for(std::chrono::seconds(60)); }
        };
        static const Slow slow; // (an ordinary exit would wait for it)
        (void)slow;
        end_process_now(7);
    }
    const auto began = std::chrono::steady_clock::now();
    int status = 0;
    GIANT_CHECK(::waitpid(child, &status, 0) == child);
    GIANT_CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 7);
    GIANT_CHECK(std::chrono::steady_clock::now() - began < std::chrono::seconds(30));
}
#endif
