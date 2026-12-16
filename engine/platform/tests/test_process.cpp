#include "giant/platform/process.h"

#include "giant_test.h"

#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <random>
#include <string>
#include <thread>
#include <vector>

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
