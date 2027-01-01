#include "giant_test.h"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#if defined(_MSC_VER)
#include <crtdbg.h>
#include <csignal>
#include <exception>
#endif

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#if defined(_MSC_VER)
#include <dbghelp.h>
#pragma comment(lib, "dbghelp.lib")
#endif
#else
#include <time.h>
#endif

namespace giant::test {

namespace {
// Atomic so checks may run inside jobs on other threads.
std::atomic<int> g_failures_in_current_test{0};

double clock_ms() {
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

// The processor time of the calling thread; the clock's where it cannot be told.
double thread_ms() {
#if defined(_WIN32)
    FILETIME made, ended, kernel, user;
    if (GetThreadTimes(GetCurrentThread(), &made, &ended, &kernel, &user) == 0) return clock_ms();
    const auto of = [](const FILETIME& t) {
        return (static_cast<double>(t.dwHighDateTime) * 4294967296.0 + static_cast<double>(t.dwLowDateTime)) * 1e-4;
    };
    return of(kernel) + of(user);
#else
    timespec t{};
    if (clock_gettime(CLOCK_THREAD_CPUTIME_ID, &t) != 0) return clock_ms();
    return static_cast<double>(t.tv_sec) * 1000.0 + static_cast<double>(t.tv_nsec) * 1e-6;
#endif
}
}

Work::Work() : m_clock_ms(clock_ms()), m_thread_ms(thread_ms()) {}

double Work::ms() const {
    const double clock = clock_ms() - m_clock_ms, thread = thread_ms() - m_thread_ms;
    return thread < clock ? thread : clock;
}

std::vector<TestCase>& registry() {
    static std::vector<TestCase> tests;
    return tests;
}

void report_failure(const char* file, int line, const char* expression) {
    ++g_failures_in_current_test;
    std::fprintf(stderr, "    FAILED %s:%d: %s\n", file, line, expression);
}

} // namespace giant::test

#if defined(_MSC_VER)
namespace {
// An abort (an exception nobody caught, a thread let go unjoined) says nothing there: what it was, and where.
void tell_abort(int) {
    std::fprintf(stderr, "aborted");
    if (const std::exception_ptr thrown = std::current_exception()) {
        try {
            std::rethrow_exception(thrown);
        } catch (const std::exception& e) {
            std::fprintf(stderr, ", thrown: %s", e.what());
        } catch (...) {
            std::fprintf(stderr, ", thrown: something that is no std::exception");
        }
    }
    std::fprintf(stderr, "\n");
    std::fflush(stderr);
    std::fflush(stdout);
    void* at[48] = {};
    const unsigned short count = CaptureStackBackTrace(0, 48, at, nullptr);
    const HANDLE process = GetCurrentProcess();
    SymSetOptions(SYMOPT_LOAD_LINES | SYMOPT_UNDNAME);
    SymInitialize(process, nullptr, TRUE);
    for (unsigned short k = 0; k < count; ++k) {
        alignas(SYMBOL_INFO) char room[sizeof(SYMBOL_INFO) + 512] = {};
        SYMBOL_INFO* symbol = reinterpret_cast<SYMBOL_INFO*>(room);
        symbol->SizeOfStruct = sizeof(SYMBOL_INFO);
        symbol->MaxNameLen = 511;
        IMAGEHLP_LINE64 line{};
        line.SizeOfStruct = sizeof(line);
        DWORD past = 0;
        const DWORD64 address = reinterpret_cast<DWORD64>(at[k]);
        const bool named = SymFromAddr(process, address, nullptr, symbol) != FALSE, placed = SymGetLineFromAddr64(process, address, &past, &line) != FALSE;
        std::fprintf(stderr, "  %s (%s:%lu)\n", named ? symbol->Name : "?", placed ? line.FileName : "?", placed ? line.LineNumber : 0ul);
    }
    std::fflush(stderr);
    std::_Exit(3);
}
} // namespace
#endif

#if defined(__SANITIZE_THREAD__)
#define GIANT_TSAN 1
#elif defined(__has_feature)
#if __has_feature(thread_sanitizer)
#define GIANT_TSAN 1
#endif
#endif
#if defined(GIANT_TSAN)
// Jolt's Mutex (built with its asserts) reads the thread that holds it
// before taking it, to assert a thread never takes it twice: a race only
// in that check, never in what the lock guards.
extern "C" const char* __tsan_default_suppressions() {
    return "race:JPH::Mutex::try_lock\n";
}
#endif

int main(int argc, char** argv) {
    using namespace giant::test;
#if defined(_MSC_VER)
    // The debug runtime's failed checks (and abort) end the test at once, saying why on stderr: by
    // default they open a message box, which on a machine nobody sits at waits out the time limit.
    _set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
    std::signal(SIGABRT, tell_abort);
#if defined(_DEBUG)
    for (const int kind : {_CRT_WARN, _CRT_ERROR, _CRT_ASSERT}) {
        _CrtSetReportMode(kind, _CRTDBG_MODE_FILE);
        _CrtSetReportFile(kind, _CRTDBG_FILE_STDERR);
    }
    _CrtSetReportHook([](int kind, char* message, int* answer) -> int {
        if (kind == _CRT_WARN) return 0;
        std::fprintf(stderr, "%s\n", message);
        std::fflush(stderr);
        std::fflush(stdout);
        *answer = 0;
        std::_Exit(3);
    });
#endif
#endif
    // Arguments: a filter (tests whose name holds it), and --shard=K/N, the Kth (from 1) of N
    // shares of the tests, dealt out in turn as registered: a long suite run as N ctest tests,
    // each under its own time limit, together running every test once.
    const char* filter = nullptr;
    int shard = 1;
    int shards = 1;
    for (int i = 1; i < argc; ++i) {
        if (std::strncmp(argv[i], "--shard=", 8) == 0) {
            char* end = nullptr;
            shard = static_cast<int>(std::strtol(argv[i] + 8, &end, 10));
            const bool split = *end == '/';
            shards = split ? static_cast<int>(std::strtol(end + 1, &end, 10)) : 0;
            if (!split || *end != '\0' || shards < 1 || shard < 1 || shard > shards) {
                std::fprintf(stderr, "bad %s: --shard=K/N with 1 <= K <= N\n", argv[i]);
                return 2;
            }
        } else {
            filter = argv[i];
        }
    }

    int run = 0;
    int failed = 0;
    int index = 0;
    for (const TestCase& test : registry()) {
        if (index++ % shards != shard - 1) {
            continue;
        }
        if (filter != nullptr && std::strstr(test.name, filter) == nullptr) {
            continue;
        }
        g_failures_in_current_test.store(0);
        // Named (and flushed) before it runs: a test that hangs until the
        // ctest timeout kills it is the last one named.
        std::printf("[ run ] %s\n", test.name);
        std::fflush(stdout);
        const auto start = std::chrono::steady_clock::now();
        test.fn();
        const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
        ++run;
        if (g_failures_in_current_test.load() > 0) {
            ++failed;
            std::fprintf(stderr, "[FAIL] %s (%s:%d, %.2f s)\n", test.name, test.file, test.line, seconds);
        } else {
            std::printf("[ ok ] %s (%.2f s)\n", test.name, seconds);
        }
        std::fflush(stdout);
        std::fflush(stderr);
    }

    std::printf("%d tests, %d failed\n", run, failed);
    if (run == 0) {
        std::fprintf(stderr, "no tests matched\n");
        return 1;
    }
    return failed == 0 ? 0 : 1;
}
