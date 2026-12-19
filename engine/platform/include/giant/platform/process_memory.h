// The program's own use of the computer's memory, as the OS counts it.
#pragma once

#include "giant/core/types.h"

namespace giant::platform {

struct ProcessMemory {
    // Bytes of the program's memory in RAM now (Windows: working set; Linux: resident).
    u64 resident = 0;
    // Bytes only this program holds, in RAM or paged out (Windows: private
    // bytes, the commit charge; Linux: its own memory in RAM or swap,
    // RssAnon + VmSwap, so memory never touched is not counted). What a leak
    // of the program's own memory grows.
    u64 private_bytes = 0;
    bool known = false; // false where the OS would not say
};

ProcessMemory process_memory();

// The computer's RAM in bytes (0 where the OS would not say): what the
// program's memory must stay well under.
u64 physical_memory();

} // namespace giant::platform
