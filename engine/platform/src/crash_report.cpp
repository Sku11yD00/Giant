#include "giant/platform/crash_report.h"

#include "giant/core/log.h"

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <cstdio>
#endif

namespace giant::platform {

#if defined(_WIN32)
namespace {

// (Nothing here allocates: the heap may be what broke. The search goes on
// after, so the system ends the program as it would have.)
LONG WINAPI report(EXCEPTION_POINTERS* info) {
    const EXCEPTION_RECORD* record = info != nullptr ? info->ExceptionRecord : nullptr;
    if (record == nullptr) {
        return EXCEPTION_CONTINUE_SEARCH;
    }
    char module[MAX_PATH] = "?";
    unsigned long long offset = 0;
    HMODULE handle = nullptr;
    if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           static_cast<LPCSTR>(record->ExceptionAddress), &handle) != 0 &&
        handle != nullptr) {
        if (GetModuleFileNameA(handle, module, MAX_PATH) == 0) {
            module[0] = '?';
            module[1] = 0;
        }
        module[MAX_PATH - 1] = 0;
        offset = static_cast<unsigned long long>(static_cast<const char*>(record->ExceptionAddress) -
                                                 reinterpret_cast<const char*>(handle));
    }
    // (An access violation says what it read or wrote, and where.)
    unsigned long long touched = 0;
    if (record->ExceptionCode == EXCEPTION_ACCESS_VIOLATION && record->NumberParameters >= 2) {
        touched = static_cast<unsigned long long>(record->ExceptionInformation[1]);
    }
    char text[768];
    const int length =
        std::snprintf(text, sizeof(text), "[error] crash: exception 0x%08lX at %s+0x%llX, touching 0x%llX%s\n",
                      static_cast<unsigned long>(record->ExceptionCode), module, offset, touched,
                      record->ExceptionCode == EXCEPTION_STACK_OVERFLOW ? " (the stack ran out)" : "");
    try_flush_console_log(); // (the lines that led here, where the console's writer is not in the way)
    if (length > 0) {
        DWORD written = 0;
        WriteFile(GetStdHandle(STD_ERROR_HANDLE), text, static_cast<DWORD>(length < 767 ? length : 767), &written, nullptr);
    }
    return EXCEPTION_CONTINUE_SEARCH;
}

} // namespace

void report_crashes() {
    // (Room for the report itself when it is the stack that ran out.)
    ULONG room = 64 * 1024;
    SetThreadStackGuarantee(&room);
    SetUnhandledExceptionFilter(report);
}
#else
void report_crashes() {}
#endif

} // namespace giant::platform
