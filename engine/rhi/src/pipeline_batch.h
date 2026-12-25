// Private: makes a batch of things (pipelines) on threads of its own while the calling thread
// waits, telling how far it is (Device::create_pipelines). Knows nothing of a GPU, so it is
// tested by itself.
#pragma once

#include "giant/core/types.h"
#include "giant/rhi/rhi.h"

#include <functional>
#include <span>
#include <vector>

namespace giant::rhi {

// How many threads a batch takes on a processor of `hardware` threads (0: not known): one is left
// for the window, and more than k_most_pipeline_threads only take memory: the renderer's largest few take
// a driver 25 to 30 s each, side by side or not (a first start on a Ryzen 9950X3D and an RTX 5090, 2026-12-25:
// 1 thread 133 s, 4 threads 51 s, 5 37 s, 6 36 s, 7 31 s, 10 32 s, 16 33 s).
inline constexpr u32 k_most_pipeline_threads = 8;
u32 pipeline_threads(u32 hardware);

// How much of a thing of `bytes` of shader code is made after `seconds`, as a guess for a progress
// bar: rises all the time, never reaches 1.
float pipeline_part_made(u64 bytes, double seconds);

struct BatchResult {
    // Seconds each took; negative: never begun (stopped before it).
    std::vector<double> seconds;
    double total = 0.0;
    u32 threads = 0;
    bool stopped = false;
};

// Calls `make(i)` once for each of `bytes` (how much code each has: the largest are begun first, so
// none is left alone at the end), on `threads` threads (0: by the processor). `progress` is called on
// this thread, first at once, then some sixty times a second, and last when all are done; once it returns
// false no more are begun and the ones under way are waited for (it goes on being called). With one
// thread and no `progress` everything runs on this thread. Neither may throw.
BatchResult run_pipeline_batch(std::span<const u64> bytes, u32 threads, const std::function<void(u32)>& make,
                               const std::function<bool(const PipelineProgress&)>& progress);

} // namespace giant::rhi
