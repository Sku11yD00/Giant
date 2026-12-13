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
    // statm: size resident shared text lib data dt, in pages.
    if (std::FILE* file = std::fopen("/proc/self/statm", "r")) {
        unsigned long long size = 0, resident = 0, shared = 0;
        if (std::fscanf(file, "%llu %llu %llu", &size, &resident, &shared) == 3) {
            const long page = sysconf(_SC_PAGESIZE);
            const u64 bytes = page > 0 ? static_cast<u64>(page) : 4096u;
            out.resident = resident * bytes;
            out.private_bytes = (resident > shared ? resident - shared : 0) * bytes;
            out.known = true;
        }
        std::fclose(file);
    }
#endif
    return out;
}

} // namespace giant::platform
