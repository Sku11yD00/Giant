#include "pipeline_batch.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <exception>
#include <mutex>
#include <numeric>
#include <thread>

namespace giant::rhi {

u32 pipeline_threads(u32 hardware) {
    if (hardware == 0) return 3;
    return std::clamp(hardware - 1, 1u, k_most_pipeline_threads);
}

float pipeline_part_made(u64 bytes, double seconds) {
    if (!(seconds > 0.0)) return 0.0f;
    // A resolve shader of 600 KB takes a graphics driver some 20 s, more beside others (NVIDIA, PC measurement of
    // 2026-12-25): two thirds of the bar after about as long as it takes, creeping on past that.
    constexpr double k_seconds_a_byte = 3.0e-5;
    const double expected = std::max(static_cast<double>(bytes) * k_seconds_a_byte, 0.02);
    return static_cast<float>(std::min(1.0 - std::exp(-seconds / expected), 0.98));
}

BatchResult run_pipeline_batch(std::span<const u64> bytes, u32 threads, const std::function<void(u32)>& make,
                               const std::function<bool(const PipelineProgress&)>& progress) {
    using Clock = std::chrono::steady_clock;
    const auto began = Clock::now();
    const auto since = [](Clock::time_point from) { return std::chrono::duration<double>(Clock::now() - from).count(); };
    const u32 total = static_cast<u32>(bytes.size());

    BatchResult out;
    out.seconds.assign(total, -1.0);
    if (threads == 0) threads = pipeline_threads(std::thread::hardware_concurrency());
    threads = std::min(threads, total);

    std::vector<u32> order(total);
    std::iota(order.begin(), order.end(), 0u);
    std::stable_sort(order.begin(), order.end(), [&](u32 a, u32 b) { return bytes[a] > bytes[b]; });

    if (total == 0 || (threads == 1 && !progress)) {
        out.threads = std::min(total, 1u);
        for (const u32 i : order) {
            const auto from = Clock::now();
            make(i);
            out.seconds[i] = since(from);
        }
        out.total = since(began);
        return out;
    }

    // Everything below `lock` is read and written with it held; the making itself runs without.
    std::mutex lock;
    std::condition_variable one_done;
    std::vector<Clock::time_point> started(total);
    enum class State : u8 { waiting, making, made };
    std::vector<State> states(total, State::waiting);
    u32 next = 0, done = 0, running = 0;
    bool stop = false;

    // Makes the next one: called and returns with the lock held, open while it works.
    const auto make_next = [&](std::unique_lock<std::mutex>& held) {
        const u32 i = order[next++];
        const auto from = Clock::now();
        started[i] = from;
        states[i] = State::making;
        held.unlock();
        make(i);
        const double took = since(from);
        held.lock();
        states[i] = State::made;
        out.seconds[i] = took;
        ++done;
    };
    const auto work = [&] {
        std::unique_lock held(lock);
        while (!stop && next < total) {
            make_next(held);
        }
        --running;
        one_done.notify_one();
    };

    std::vector<std::thread> workers;
    workers.reserve(threads);
    for (u32 t = 0; t < threads; ++t) {
        {
            const std::scoped_lock held(lock);
            ++running;
        }
        try {
            workers.emplace_back(work);
        } catch (const std::exception&) {
            // (The system has no thread to give, or no memory: those there are do it all, or this one.)
            const std::scoped_lock held(lock);
            --running;
            break;
        }
    }
    out.threads = std::max(static_cast<u32>(workers.size()), 1u);
    const bool alone = workers.empty(); // this thread makes them itself, one between two calls of `progress`

    double all_bytes = 0.0;
    for (const u64 b : bytes) all_bytes += static_cast<double>(b);
    std::unique_lock held(lock);
    for (;;) {
        const bool over = alone ? stop || next == total : running == 0;
        if (progress) {
            PipelineProgress p;
            p.done = done;
            p.total = total;
            p.threads = out.threads;
            p.seconds = since(began);
            p.stopping = stop;
            double part = 0.0;
            for (u32 i = 0; i < total; ++i) {
                if (states[i] == State::waiting) continue;
                part += static_cast<double>(bytes[i]) *
                        (states[i] == State::made ? 1.0 : pipeline_part_made(bytes[i], since(started[i])));
            }
            p.fraction = done == total ? 1.0f : all_bytes > 0.0 ? static_cast<float>(part / all_bytes) : 0.0f;
            held.unlock();
            const bool go_on = progress(p);
            held.lock();
            // (A stop asked for once everything is made stops nothing.)
            if (!go_on && done < total) stop = true;
        }
        if (over) break;
        if (alone) {
            if (!stop) make_next(held);
        } else if (progress) {
            one_done.wait_for(held, std::chrono::milliseconds(16), [&] { return running == 0; });
        } else {
            one_done.wait(held, [&] { return running == 0; });
        }
    }
    held.unlock();
    for (std::thread& t : workers) t.join();
    out.stopped = done < total;
    out.total = since(began);
    return out;
}

} // namespace giant::rhi
