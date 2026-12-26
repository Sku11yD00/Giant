// The threads that make a batch of pipelines (src/pipeline_batch.h), with no GPU: work that only
// sleeps or counts stands in for the driver.
#include "pipeline_batch.h"

#include "giant_test.h"

#include <atomic>
#include <chrono>
#include <mutex>
#include <set>
#include <thread>

using namespace giant;
using namespace giant::rhi;

namespace {
void nap(u32 ms) { std::this_thread::sleep_for(std::chrono::milliseconds(ms)); }
} // namespace

GIANT_TEST("rhi: a pipeline batch leaves the window a thread, on any processor") {
    GIANT_CHECK(pipeline_threads(0) == 3);
    GIANT_CHECK(pipeline_threads(1) == 1);
    GIANT_CHECK(pipeline_threads(2) == 1);
    GIANT_CHECK(pipeline_threads(8) == 7);
    GIANT_CHECK(pipeline_threads(32) == k_most_pipeline_threads);
}

GIANT_TEST("rhi: a pipeline batch makes each once, the largest first, whatever the threads") {
    std::vector<u64> bytes(200);
    for (usize i = 0; i < bytes.size(); ++i) bytes[i] = (i * 7919) % 1000;
    for (const u32 threads : {0u, 1u, 2u, 7u, 64u}) {
        std::vector<std::atomic<u32>> made(bytes.size());
        const BatchResult r = run_pipeline_batch(bytes, threads, [&](u32 i) { ++made[i]; }, {});
        bool once = true, timed = true;
        for (usize i = 0; i < bytes.size(); ++i) {
            once = once && made[i] == 1;
            timed = timed && r.seconds[i] >= 0.0;
        }
        GIANT_CHECK(once && timed && !r.stopped);
        GIANT_CHECK(r.threads >= 1 && (threads == 0 || r.threads <= threads));
    }
    // (The order, where one thread keeps it: with a progress bar, so by a worker, and without.)
    for (const bool bar : {false, true}) {
        u64 last = ~u64{0};
        bool falls = true;
        const auto make = [&](u32 i) {
            falls = falls && bytes[i] <= last;
            last = bytes[i];
        };
        const auto told = [](const PipelineProgress&) { return true; };
        (void)(bar ? run_pipeline_batch(bytes, 1, make, told) : run_pipeline_batch(bytes, 1, make, {}));
        GIANT_CHECK(falls && last == 0);
    }
    const BatchResult none = run_pipeline_batch({}, 4, [](u32) {}, {});
    GIANT_CHECK(none.seconds.empty() && !none.stopped);
}

GIANT_TEST("rhi: a pipeline batch runs side by side and tells how far it is, on the caller's thread") {
    const std::vector<u64> bytes{600'000, 600'000, 600'000, 600'000, 1000, 1000, 0, 0};
    const auto here = std::this_thread::get_id();
    std::mutex lock;
    std::set<std::thread::id> workers;
    std::atomic<u32> at_once{0}, most_at_once{0};
    u32 calls = 0, last_done = 0;
    float fraction = 0.0f;
    bool here_always = true, rose = true;
    std::atomic<bool> under_way_seen{false};
    const BatchResult r = run_pipeline_batch(
        bytes, 4,
        [&](u32 i) {
            const u32 now = ++at_once;
            u32 seen = most_at_once.load();
            while (now > seen && !most_at_once.compare_exchange_weak(seen, now)) {}
            {
                const std::scoped_lock held(lock);
                workers.insert(std::this_thread::get_id());
            }
            // The large ones go on until two are under way and the bar was seen to move (or a minute).
            for (u32 ms = 0; bytes[i] > 1000 && ms < 60'000 && !(most_at_once >= 2 && under_way_seen); ++ms) nap(1);
            --at_once;
        },
        [&](const PipelineProgress& p) {
            ++calls;
            here_always = here_always && std::this_thread::get_id() == here;
            rose = rose && p.fraction >= fraction && p.fraction <= 1.0f && p.done >= last_done && p.total == 8;
            if (p.done == 0 && p.fraction > 0.0f) under_way_seen = true; // moves while nothing is done yet
            fraction = p.fraction;
            last_done = p.done;
            return true;
        });
    GIANT_CHECK(here_always && rose && under_way_seen);
    GIANT_CHECK(calls >= 2 && fraction == 1.0f && last_done == 8); // (one while they were under way, one at the end)
    GIANT_CHECK(most_at_once >= 2 && !workers.contains(here));
    GIANT_CHECK(!r.stopped && r.threads == 4);
}

GIANT_TEST("rhi: a pipeline batch told to stop begins no more and waits for those under way") {
    const std::vector<u64> bytes(100, 1000);
    std::atomic<u32> begun{0}, ended{0};
    bool stopping_seen = false;
    const BatchResult r = run_pipeline_batch(
        bytes, 3,
        [&](u32) {
            ++begun;
            nap(20);
            ++ended;
        },
        [&](const PipelineProgress& p) {
            stopping_seen = stopping_seen || p.stopping;
            return p.done < 5;
        });
    u32 made = 0;
    for (const double s : r.seconds) made += s >= 0.0 ? 1u : 0u;
    GIANT_CHECK(r.stopped && stopping_seen);
    GIANT_CHECK(begun == ended && made == begun && begun >= 5 && begun < 100);

    // Asked to stop from the first call: nothing much is begun, and it still ends.
    const BatchResult at_once = run_pipeline_batch(bytes, 3, [](u32) { nap(5); }, [](const PipelineProgress&) { return false; });
    GIANT_CHECK(at_once.stopped);
}

GIANT_TEST("rhi: the guess for a pipeline under way rises and never says done") {
    float last = 0.0f;
    bool rises = true;
    for (u32 s = 1; s < 200; ++s) {
        const float now = pipeline_part_made(640'000, s);
        rises = rises && now >= last && now < 1.0f;
        last = now;
    }
    GIANT_CHECK(rises && pipeline_part_made(640'000, 0.0) == 0.0f && pipeline_part_made(0, 1.0) < 1.0f);
    GIANT_CHECK(pipeline_part_made(640'000, 10.0) > 0.3f && pipeline_part_made(640'000, 10.0) < 0.7f);
}
