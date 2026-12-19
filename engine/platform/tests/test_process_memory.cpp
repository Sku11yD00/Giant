#include "giant/platform/process_memory.h"

#include "giant_test.h"

#include <cstring>
#include <memory>

using namespace giant;
using namespace giant::platform;

GIANT_TEST("process memory: known, and grows with memory the program holds") {
    const ProcessMemory before = process_memory();
    GIANT_CHECK(before.known);
    GIANT_CHECK(before.resident > 0 && before.private_bytes > 0);
    // 64 MB written to (so it is in RAM and the program's own).
    constexpr usize k_bytes = usize{64} << 20;
    const std::unique_ptr<u8[]> held(new u8[k_bytes]);
    std::memset(held.get(), 0x5a, k_bytes);
    const ProcessMemory after = process_memory();
    GIANT_CHECK(after.private_bytes >= before.private_bytes + k_bytes / 2);
    GIANT_CHECK(after.resident >= before.resident + k_bytes / 2);
    GIANT_CHECK(held[k_bytes - 1] == 0x5a);
}

GIANT_TEST("process memory: the computer's RAM is known, and more than the program holds") {
    const u64 ram = physical_memory();
    GIANT_CHECK(ram >= (u64{256} << 20));
    GIANT_CHECK(ram > process_memory().resident);
}
