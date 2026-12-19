#include "giant/platform/process_memory.h"

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
// After windows.h. K32GetProcessMemoryInfo is in kernel32: no psapi.lib.
#include <psapi.h>
#else
#include <cstdio>
#include <unistd.h>
#endif

namespace giant::platform {

ProcessMemory process_memory() {
    ProcessMemory out;
#if defined(_WIN32)
    PROCESS_MEMORY_COUNTERS_EX counters{};
    counters.cb = sizeof(counters);
    if (K32GetProcessMemoryInfo(GetCurrentProcess(),
                                reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&counters), sizeof(counters))) {
        out.resident = counters.WorkingSetSize;
        out.private_bytes = counters.PrivateUsage;
        out.known = true;
    }
#else
    // status: VmRSS (in RAM), RssAnon (the program's own memory in RAM) and
    // VmSwap (its own paged out), in kB. Memory never touched counts nowhere.
    if (std::FILE* file = std::fopen("/proc/self/status", "r")) {
        char line[256];
        u64 rss = 0, anon = 0, swap = 0;
        bool have_rss = false, have_anon = false;
        while (std::fgets(line, sizeof(line), file) != nullptr) {
            unsigned long long kb = 0;
            if (std::sscanf(line, "VmRSS: %llu", &kb) == 1) {
                rss = kb * 1024;
                have_rss = true;
            } else if (std::sscanf(line, "RssAnon: %llu", &kb) == 1) {
                anon = kb * 1024;
                have_anon = true;
            } else if (std::sscanf(line, "VmSwap: %llu", &kb) == 1) {
                swap = kb * 1024;
            }
        }
        std::fclose(file);
        if (have_rss && have_anon) {
            out.resident = rss;
            out.private_bytes = anon + swap;
            out.known = true;
        }
    }
#endif
    return out;
}

u64 physical_memory() {
#if defined(_WIN32)
    MEMORYSTATUSEX status{};
    status.dwLength = sizeof(status);
    return GlobalMemoryStatusEx(&status) ? static_cast<u64>(status.ullTotalPhys) : 0;
#else
    const long pages = sysconf(_SC_PHYS_PAGES), size = sysconf(_SC_PAGE_SIZE);
    return pages > 0 && size > 0 ? static_cast<u64>(pages) * static_cast<u64>(size) : 0;
#endif
}

} // namespace giant::platform
