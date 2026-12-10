// Water that moves on the GPU (src/water_sim.h): what a step records, the
// window's limits, and (on the software adapter) the GPU's water against
// core's ShallowWater from the same start, step for step.
#include "water_sim.h"

#include "giant/core/shallow_water.h"
#include "giant/render/renderer.h"
#include "giant/rhi/rhi.h"
#include "giant_test.h"

#include <algorithm>
#include <cmath>
#include <memory>
#include <vector>

using namespace giant;
using namespace giant::render;

namespace {

std::unique_ptr<rhi::Device> null_device() {
    rhi::DeviceDesc desc;
    desc.backend = rhi::Backend::null;
    return rhi::create_device(desc);
}

// 70 x 41 cells (not a whole number of the shader's 8 x 8 groups): a bumpy
// bed falling to the east, a heap of water let go at the west, a foot
// standing in it, water poured in and drained, the east edge open, the
// north-west edge held at the lake's level with water running in through
// it, and held cells on the west and south walls letting it in and out.
ShallowWater busy_grid() {
    ShallowWater sw(70, 41, 0.75f);
    sw.set_edge(GridSide::east, WaterEdge::open);
    for (u32 j = 0; j < sw.height(); ++j) {
        for (u32 i = 0; i < sw.width(); ++i) {
            const usize c = sw.cell(i, j);
            const float x = static_cast<float>(i), z = static_cast<float>(j);
            sw.bed()[c] = 0.4f * std::sin(0.5f * x) * std::cos(0.3f * z) - 0.02f * x;
            sw.depth()[c] = std::max((i < 20 ? 2.5f : 0.6f) - sw.bed()[c], 0.0f);
        }
    }
    for (u32 j = 18; j < 23; ++j) {
        for (u32 i = 30; i < 34; ++i) {
            sw.lift()[sw.cell(i, j)] = 3.0f;
        }
    }
    for (u32 i = 0; i < 20; ++i) {
        sw.hold()[sw.cell(i, sw.height() - 1)] = 2.5f; // the lake goes on to the north-west
        sw.hold_rate()[sw.cell(i, sw.height() - 1)] = 10.0f;
        sw.hold()[sw.cell(i, sw.height() - 2)] = 2.5f;
        sw.hold_rate()[sw.cell(i, sw.height() - 2)] = 2.5f;
        // (And runs in from there, half a metre a second, through the wall's held cells; a
        // little along it too.)
        sw.hold_speed_z()[static_cast<usize>(sw.height()) * sw.width() + i] = -0.5f;
        sw.hold_speed_z()[static_cast<usize>(sw.height() - 1) * sw.width() + i] = -0.5f;
        if (i > 0) {
            sw.hold_speed_x()[static_cast<usize>(sw.height() - 1) * (sw.width() + 1) + i] = 0.3f;
        }
    }
    // Held cells on the west wall letting water in, on the south wall letting it in and (the
    // last two) out.
    for (u32 j = 8; j < 14; ++j) {
        sw.hold()[sw.cell(0, j)] = 2.5f;
        sw.hold_rate()[sw.cell(0, j)] = 10.0f;
        sw.hold_speed_x()[static_cast<usize>(j) * (sw.width() + 1)] = 0.5f;
    }
    for (u32 i = 4; i < 12; ++i) {
        sw.hold()[sw.cell(i, 0)] = 2.5f;
        sw.hold_rate()[sw.cell(i, 0)] = 10.0f;
        sw.hold_speed_z()[i] = i < 10 ? 0.4f : -0.4f;
    }
    sw.sources().push_back({sw.cell(2, 5), 6.0f});
    sw.sources().push_back({sw.cell(50, 30), -4.0f});
    return sw;
}

float worst(const std::vector<float>& gpu, const std::vector<float>& cpu) {
    if (gpu.size() != cpu.size()) {
        return 1.0e30f;
    }
    float most = 0.0f;
    for (usize k = 0; k < gpu.size(); ++k) {
        most = std::max(most, std::abs(gpu[k] - cpu[k]));
    }
    return most;
}

} // namespace

GIANT_TEST("water sim: a step records its seven passes; windows past the pool's size are refused") {
    auto device = null_device();
    WaterSim sim(*device);
    GIANT_CHECK(sim.usable());
    GIANT_CHECK(!sim.started());
    rhi::CommandList* cmd = device->begin_frame(nullptr);
    sim.step(*cmd, 0.1f); // before start: nothing
    GIANT_CHECK(!sim.start(*cmd, ShallowWater(k_water_window_cells + 1, 4, 1.0f)));
    GIANT_CHECK(!sim.started());
    ShallowWater grid = busy_grid();
    GIANT_CHECK(sim.start(*cmd, grid));
    GIANT_CHECK(sim.started() && sim.width() == 70 && sim.height() == 41);
    device->end_frame();

    cmd = device->begin_frame(nullptr);
    sim.step(*cmd, 0.05f);
    device->end_frame();
    GIANT_CHECK(device->last_frame_stats().dispatches == WaterSim::k_passes); // sources too

    GIANT_CHECK(sim.set_sources({}) == 0);
    cmd = device->begin_frame(nullptr);
    sim.step(*cmd, 0.05f);
    sim.step(*cmd, 0.0f);
    sim.step(*cmd, std::nanf(""));
    sim.step(*cmd, -1.0f);
    device->end_frame();
    GIANT_CHECK(device->last_frame_stats().dispatches ==
                WaterSim::k_passes - 1); // no sources, one step

    cmd = device->begin_frame(nullptr);
    GIANT_CHECK(sim.set_lift(*cmd, grid.lift()));
    GIANT_CHECK(!sim.set_lift(*cmd, std::vector<float>(5, 0.0f)));
    device->end_frame();
    GIANT_CHECK(device->last_frame_stats().dispatches ==
                2); // the water pushed aside, then the new lift

    // The held levels changed mid-run: an upload, no pass; a wrong size is refused.
    cmd = device->begin_frame(nullptr);
    GIANT_CHECK(sim.set_hold(*cmd, grid.hold()));
    GIANT_CHECK(!sim.set_hold(*cmd, std::vector<float>(5, 0.0f)));
    device->end_frame();
    GIANT_CHECK(device->last_frame_stats().dispatches == 0);
}

GIANT_TEST("water sim: sources are summed per cell, bad ones left out, at most the cap kept") {
    auto device = null_device();
    WaterSim sim(*device);
    GIANT_CHECK(sim.set_sources(std::vector<ShallowWater::Source>{{0, 1.0f}}) == 0); // not started
    rhi::CommandList* cmd = device->begin_frame(nullptr);
    GIANT_CHECK(sim.start(*cmd, ShallowWater(100, 100, 1.0f)));
    device->end_frame();
    std::vector<ShallowWater::Source> sources = {{3, 1.0f},     {3, 2.0f},          {7, -1.0f},
                                                 {10000, 1.0f}, {4, std::nanf("")}, {4, INFINITY}};
    GIANT_CHECK(sim.set_sources(sources) == 2);
    sources.clear();
    for (usize c = 0; c < 10000; ++c) {
        sources.push_back({c, 0.5f});
    }
    GIANT_CHECK(sim.set_sources(sources) == k_water_max_sources);
}

GIANT_TEST("water sim: d3d12 the GPU's water follows the CPU's step for step") {
    rhi::DeviceDesc desc;
    desc.backend = rhi::Backend::d3d12;
    desc.software_adapter = true;
    desc.debug_layer = true;
    auto device = rhi::create_device(desc);
    if (device == nullptr) {
        return; // not on Windows
    }
    WaterSim sim(*device);
    GIANT_CHECK(sim.usable());
    ShallowWater cpu = busy_grid();
    rhi::CommandList* cmd = device->begin_frame(nullptr);
    GIANT_CHECK(cmd != nullptr);
    if (cmd == nullptr) {
        return;
    }
    GIANT_CHECK(sim.start(*cmd, cpu));
    device->end_frame();
    // 120 steps at the CPU's stable steps, a frame of 20 at a time.
    float most_speed = 0.0f;
    for (int frame = 0; frame < 6; ++frame) {
        cmd = device->begin_frame(nullptr);
        GIANT_CHECK(cmd != nullptr);
        if (cmd == nullptr) {
            return;
        }
        if (frame == 2 || frame == 4) {
            // The foot lifts out, then comes down again further on (its
            // water pushed to its rim, on both).
            std::vector<float> lift(cpu.cells(), 0.0f);
            for (u32 j = 18; j < 23 && frame == 4; ++j) {
                for (u32 i = 40; i < 46; ++i) {
                    lift[cpu.cell(i, j)] = 2.0f;
                }
            }
            cpu.set_lift(lift);
            GIANT_CHECK(sim.set_lift(*cmd, lift));
        }
        for (int n = 0; n < 20; ++n) {
            const float dt = std::min(cpu.stable_step(), 0.1f);
            cpu.step(dt);
            sim.step(*cmd, dt);
            most_speed = std::max(most_speed, cpu.fastest());
        }
        device->end_frame();
    }
    GIANT_CHECK(most_speed > 1.0f); // the water did move
    const WaterSim::State gpu = sim.read(*device);
    // Float arithmetic in another order (fused multiply-adds, the GPU's
    // pow): millimetres after 120 steps of a dam break.
    GIANT_CHECK(worst(gpu.depth, cpu.depth()) < 2.0e-3f);
    GIANT_CHECK(worst(gpu.speed_x, cpu.speed_x()) < 2.0e-2f);
    GIANT_CHECK(worst(gpu.speed_z, cpu.speed_z()) < 2.0e-2f);
    GIANT_CHECK(worst(gpu.flow_x, cpu.flow_x()) < 2.0e-2f);

    // Its surface kept for the CPU (what floats): none before the GPU is
    // done with a kept one, then each corner the mean of the wet cells
    // round it, measured from the window's own height.
    WaterSimSurface surface;
    GIANT_CHECK(!sim.surface(surface));
    cmd = device->begin_frame(nullptr);
    GIANT_CHECK(cmd != nullptr);
    if (cmd == nullptr) {
        return;
    }
    const Vec3 origin{100.0f, 5.0f, -40.0f};
    GIANT_CHECK(sim.mesh(*cmd, origin, 0).index_count > 0);
    sim.keep_surface(*cmd, origin, 9);
    device->end_frame();
    for (u32 n = 0; n < rhi::Device::k_frames_in_flight + 1; ++n) {
        GIANT_CHECK(device->begin_frame(nullptr) != nullptr);
        device->end_frame();
    }
    GIANT_CHECK(sim.surface(surface));
    GIANT_CHECK(surface.start == 9 && surface.across == cpu.width() + 1 && surface.down == cpu.height() + 1);
    GIANT_CHECK(surface.spacing == cpu.spacing());
    float worst_level = 0.0f, worst_flow = 0.0f;
    u32 compared = 0;
    for (u32 j = 1; j < cpu.height(); ++j) {
        for (u32 i = 1; i < cpu.width(); ++i) {
            if (i >= 39 && i <= 47 && j >= 17 && j <= 24) {
                continue; // (by the foot: its lift is in the surface)
            }
            float level = 0.0f, flow_x = 0.0f;
            bool wet = true;
            for (u32 n = 0; n < 4; ++n) {
                const u32 ci = i - 1 + n % 2, cj = j - 1 + n / 2;
                const usize c = cpu.cell(ci, cj);
                wet = wet && cpu.depth()[c] > 0.05f;
                level += 0.25f * (cpu.bed()[c] + cpu.depth()[c]);
                flow_x += 0.125f * (cpu.speed_x()[static_cast<usize>(cj) * (cpu.width() + 1) + ci] +
                                    cpu.speed_x()[static_cast<usize>(cj) * (cpu.width() + 1) + ci + 1]);
            }
            if (!wet) {
                continue;
            }
            const usize at = static_cast<usize>(j) * surface.across + i;
            worst_level = std::max(worst_level, std::abs(surface.level[at] - level));
            worst_flow = std::max(worst_flow, std::abs(surface.flow_x[at] - flow_x));
            ++compared;
        }
    }
    GIANT_CHECK(compared > 100);
    GIANT_CHECK(worst_level < 5.0e-3f);
    GIANT_CHECK(worst_flow < 3.0e-2f);
    // Old ones are not given: eight frames on, none.
    for (u32 n = 0; n < 9; ++n) {
        GIANT_CHECK(device->begin_frame(nullptr) != nullptr);
        device->end_frame();
    }
    GIANT_CHECK(!sim.surface(surface));
    GIANT_CHECK(!device->device_lost());
    GIANT_CHECK(device->validation_errors() == 0);
}

GIANT_TEST("water sim: the renderer steps the window by the game's clock, within its steps a "
           "frame, and draws it") {
    auto device = null_device();
    auto renderer = Renderer::create(*device);
    GIANT_CHECK(renderer != nullptr);
    if (renderer == nullptr) {
        return;
    }
    rhi::TextureDesc t;
    t.width = 64;
    t.height = 48;
    t.format = rhi::Format::rgba8_srgb;
    t.usage = rhi::TextureUsage::render_target;
    const rhi::TextureHandle target = device->create_texture(t);
    const ShallowWater grid = busy_grid();
    FrameInput frame;
    frame.water_sim.on = true;
    frame.water_sim.start = 1;
    frame.water_sim.grid = &grid;
    frame.water_sim.max_speed = 7.5f; // steps of 0.5 * 0.75 / 7.5 = 0.05 s
    const auto draw = [&](double seconds) {
        frame.water_sim.seconds = seconds;
        rhi::CommandList* cmd = device->begin_frame(nullptr);
        renderer->render(*cmd, target, frame);
        device->end_frame();
        return renderer->last_stats();
    };
    RenderStats s = draw(0.12); // two steps, 0.02 s owed
    GIANT_CHECK(s.water_sim_cells == 70 * 41);
    GIANT_CHECK(s.water_sim_steps == 2 && !s.water_sim_behind);
    s = draw(0.04); // with what was owed (0.02 s): one more
    GIANT_CHECK(s.water_sim_steps == 1);
    GIANT_CHECK(s.water_triangles >=
                2 * 70 * 41 / (WaterSim::mesh_stride(70, 41) * WaterSim::mesh_stride(70, 41)));
    s = draw(1.0); // 20 steps wanted, 8 a frame: slower than real time
    GIANT_CHECK(s.water_sim_steps == 8 && s.water_sim_behind);
    frame.water_sim.grid = nullptr; // (read only as it starts)
    s = draw(0.0); // paused: still drawn, not moved
    GIANT_CHECK(s.water_sim_steps == 0 && s.water_triangles > 0);
    s = draw(0.06); // the step still the window's own
    GIANT_CHECK(s.water_sim_steps == 1 && s.water_sim_cells == 70 * 41);
    // A grid too big to start: the window before is gone.
    const ShallowWater huge(k_water_sim_cells + 1, 8, 1.0f);
    frame.water_sim.grid = &huge;
    frame.water_sim.start = 2;
    s = draw(0.1);
    GIANT_CHECK(s.water_sim_cells == 0 && s.water_sim_steps == 0);
    frame.water_sim.on = false;
    s = draw(0.1);
    GIANT_CHECK(s.water_sim_steps == 0 && s.water_sim_cells == 0);
    device->destroy(target);
}
