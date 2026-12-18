// The profiler: frames kept whole in a ring, a hitch caught with the frames
// before and after it, paused and cleared, GPU passes summed by name (and their names
// bounded), a Chrome trace written, its commands; a long run kept cheap.
#include "../src/editor_commands.h"
#include "../src/profiler.h"

#include "giant_test.h"

#include "giant/core/text_files.h"

#include <chrono>
#include <cstdio>
#include <filesystem>
#include <string>
#include <vector>

using namespace giant;
using namespace giant::editor;
using ai::Json;

namespace {

FramePhaseMs phases_of(float render, float physics) {
    FramePhaseMs p{};
    p[static_cast<usize>(FramePhase::render)] = render;
    p[static_cast<usize>(FramePhase::physics)] = physics;
    p[k_frame_render_parts] = render * 0.5f; // render's first section
    return p;
}

void frames(Profiler& p, int n, float ms, std::vector<rhi::GpuTiming> gpu = {}) {
    for (int k = 0; k < n; ++k) p.record(ms, phases_of(ms * 0.5f, ms * 0.25f), ms * 0.9f, {}, false, ms * 0.8f, gpu);
}

} // namespace

GIANT_TEST("profiler: frames kept in a ring, a hitch caught with those around it, paused, cleared") {
    Profiler p;
    frames(p, 100, 8.0f, {{"shade", 2.0f}, {"shadows", 1.0f}, {"shade", 0.5f}});
    GIANT_CHECK(p.size() == 100 && p.recorded() == 100 && p.hitches() == 0);
    GIANT_CHECK(std::fabs(p.median_ms() - 8.0f) < 1e-6f && std::fabs(p.line_ms() - 12.0f) < 1e-6f);
    const Profiler::Frame& last = p.frame(99);
    GIANT_CHECK(last.index == 99 && last.gpu_count == 2 && p.gpu_names().size() == 2);
    GIANT_CHECK(std::fabs(last.gpu[0].ms - 2.5f) < 1e-6f); // (shade twice: summed)
    // A 40 ms frame: a hitch, kept with the two before it (and the two after, as they come).
    p.record(40.0f, phases_of(30.0f, 5.0f), 39.0f, {}, false, 9.0f, {});
    GIANT_CHECK(p.hitches() == 1 && p.capture_count() == 1 && p.capture_of(100) == 0u && !p.capture_of(99));
    const Profiler::Capture& c = p.capture(0);
    GIANT_CHECK(c.index == 100 && c.frames.size() == 3 && c.hitch_at == 2 && c.frames[2].ms == 40.0f && c.frames.front().index == 98);
    GIANT_CHECK(c.frames[2].hitch && std::fabs(c.line_ms - 12.0f) < 1e-6f);
    // A set line: 50 ms.
    p.set_hitch_ms(50.0f);
    p.record(45.0f, {}, 0.0f, {}, false, 0.0f, {});
    GIANT_CHECK(p.hitches() == 1);
    GIANT_CHECK(c.frames.size() == 4 && c.frames[3].index == 101); // (one after it)
    p.set_hitch_ms(0.0f);
    // Paused: nothing added (but the frames go on being counted).
    p.set_paused(true);
    frames(p, 10, 100.0f);
    GIANT_CHECK(p.recorded() == 102 && p.hitches() == 1);
    p.set_paused(false);
    frames(p, 1, 8.0f);
    GIANT_CHECK(p.frame(p.size() - 1).index == 112); // (indices count the paused frames too)
    GIANT_CHECK(c.frames.size() == 5 && c.frames[4].index == 112); // (two after: the paused ones not among them)
    // The ring: the oldest let go past 600.
    frames(p, 700, 8.0f);
    GIANT_CHECK(p.size() == Profiler::k_frames && p.frame(0).index == 813 - Profiler::k_frames);
    GIANT_CHECK(p.find(5) == nullptr && p.find(812) != nullptr);
    // Captures: the newest 16.
    for (int k = 0; k < 20; ++k) {
        frames(p, 3, 8.0f);
        p.record(60.0f + static_cast<float>(k), {}, 0.0f, {}, false, 0.0f, {});
    }
    GIANT_CHECK(p.capture_count() == Profiler::k_captures);
    const Profiler::Capture& newest = p.capture(p.capture_count() - 1);
    GIANT_CHECK(newest.frames[newest.hitch_at].ms == 79.0f && newest.frames.size() == newest.hitch_at + 1);
    const Profiler::Capture& oldest = p.capture(0);
    GIANT_CHECK(oldest.frames[oldest.hitch_at].ms == 64.0f && oldest.frames.size() == oldest.hitch_at + 3);
    // Back to back hitches: each in the other's frames, marked.
    p.record(200.0f, {}, 0.0f, {}, false, 0.0f, {});
    const Profiler::Capture& latest = p.capture(p.capture_count() - 1);
    GIANT_CHECK(&p.capture(p.capture_count() - 2) == &newest); // (the 79 ms one: now the one before)
    GIANT_CHECK(newest.frames.size() == newest.hitch_at + 2 && newest.frames.back().hitch && newest.frames.back().ms == 200.0f);
    GIANT_CHECK(latest.frames[latest.hitch_at].ms == 200.0f && latest.frames[latest.hitch_at - 1].hitch);
    p.clear();
    GIANT_CHECK(p.size() == 0 && p.capture_count() == 0 && p.line_ms() == 0.0f);
    // Bad numbers: none.
    p.record(std::numeric_limits<float>::quiet_NaN(), {}, -1.0f, {}, false, std::numeric_limits<float>::infinity(), {});
    GIANT_CHECK(p.frame(0).ms == 0.0f && p.frame(0).cpu_ms == 0.0f && p.frame(0).gpu_ms == 0.0f);
}

GIANT_TEST("profiler: GPU pass names are bounded; a Chrome trace of frames; its commands") {
    Profiler p;
    for (int k = 0; k < 400; ++k) frames(p, 1, 8.0f, {{"pass" + std::to_string(k), 0.1f}});
    GIANT_CHECK(p.gpu_names().size() == Profiler::k_gpu_names && p.gpu_names().back() == "other");
    GIANT_CHECK(p.frame(p.size() - 1).gpu[0].name == Profiler::k_gpu_names - 1);
    // The trace: frames end to end, the phases inside, render's section inside render, the GPU on its own track.
    const Profiler::Frame* two[] = {&p.frame(p.size() - 2), &p.frame(p.size() - 1)};
    const Json trace = Json::parse(p.chrome_trace(two));
    usize slices = 0, nested = 0, gpu = 0;
    double frame2 = -1.0;
    for (const Json& e : trace["traceEvents"]) {
        if (e["ph"] != "X") continue;
        ++slices;
        if (e["tid"] == 2) ++gpu;
        if (e["name"].get<std::string>().rfind("render/", 0) == 0) ++nested;
        if (e["cat"] == "frame" && e["args"]["index"] == p.frame(p.size() - 1).index) frame2 = e["ts"].get<double>();
    }
    GIANT_CHECK(slices == 2 * (1 + 3) + 2 && nested == 2 && gpu == 2); // frame, render, physics, render/section; a pass each
    GIANT_CHECK(std::fabs(frame2 - 8000.0) < 1e-6);

    // The commands.
    ai::CommandRegistry commands;
    EditorState state;
    state.profiler = &p;
    register_profiler_commands(commands, state);
    ai::CommandResult r = commands.execute("get_profiler", {{"frames", 2}}, {});
    GIANT_CHECK(r.ok && r.value["frames"].size() == 2 && r.value["kept"] == p.size());
    GIANT_CHECK(r.value["frames"][1]["phases"][0]["name"] == "render" && r.value["frames"][1]["phases"][0]["ms"] == 4.0);
    p.record(80.0f, phases_of(70.0f, 1.0f), 80.0f, {}, false, 0.0f, {});
    r = commands.execute("get_profiler", {{"hitches", true}, {"frame", p.frame(p.size() - 1).index}}, {});
    GIANT_CHECK(r.ok && r.value["captures_kept"].size() == 1 && r.value["frame"]["hitch"] == true);
    GIANT_CHECK(r.value["captures_kept"][0]["hitch_at"] == 2);
    frames(p, 2, 8.0f); // (the two after it)
    GIANT_CHECK(!commands.execute("get_profiler", {{"frame", 100000}}, {}).ok);
    r = commands.execute("set_profiler", {{"paused", true}, {"hitch_ms", 20.0}}, {});
    GIANT_CHECK(r.ok && r.value["paused"] == true && r.value["line_ms"] == 20.0);
    const std::filesystem::path path = std::filesystem::temp_directory_path() / "giant_profile_test.json";
    r = commands.execute("save_profile", {{"path", path.string()}, {"hitch", 0}}, {});
    GIANT_CHECK(r.ok && r.value["frames"] == 5);
    const auto text = read_text_file(path);
    GIANT_CHECK(text && Json::parse(*text, nullptr, false).contains("traceEvents"));
    GIANT_CHECK(!commands.execute("save_profile", {{"path", path.string()}, {"hitch", 5}}, {}).ok);
    std::filesystem::remove(path);
    GIANT_CHECK(commands.execute("set_profiler", {{"clear", true}}, {}).ok && p.size() == 0);
    GIANT_CHECK(!commands.execute("save_profile", {{"path", path.string()}}, {}).ok); // (nothing kept)
}

GIANT_TEST("profiler: an hour of frames, each with 48 GPU passes, kept cheap") {
    Profiler p;
    std::vector<rhi::GpuTiming> gpu;
    for (int k = 0; k < 48; ++k) gpu.push_back({"pass" + std::to_string(k), 0.1f});
    FramePhaseMs phases = phases_of(4.0f, 1.0f);
    const int n = 60 * 60 * 10; // ten minutes at 60 (an hour's cost is six times this)
    const auto start = std::chrono::steady_clock::now();
    for (int k = 0; k < n; ++k) p.record(k % 997 == 0 ? 50.0f : 8.0f, phases, 7.0f, {}, false, 6.0f, gpu);
    const double us = std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - start).count() / n;
    std::printf("    a frame recorded in %.2f us (48 GPU passes), %llu hitches\n", us, static_cast<unsigned long long>(p.hitches()));
    GIANT_CHECK(p.hitches() >= 30 && p.capture_count() == Profiler::k_captures && p.size() == Profiler::k_frames);
    GIANT_CHECK(us < 200.0); // (debug and sanitizers; a release build is a few microseconds)
}
