// Water that moves, on the GPU (living ground, piece 3): core's
// ShallowWater (giant/core/shallow_water.h), step for step, in
// water_sim.slang's seven passes over a window of cells round a
// disturbance (a stomp in a river, a dam let go). The window is a block of
// pages: up to k_water_window_pages x k_water_window_pages pages of 64 x
// 64 cells (512 m a side at 1 m), its buffer made once at load at that
// size and never grown, so waking water never allocates mid-game.
//
//   WaterSim sim(device);                 // at load: pipelines and buffer
//   sim.start(*cmd, cpu_grid);            // a window: its size, ground, water
//   sim.set_lift(*cmd, feet);             // each frame: what stands in it
//   sim.step(*cmd, dt);                   // as often as the budget allows
//
// The CPU reference (ShallowWater) is what the GPU is held to: tests run
// both from the same start and compare. Differences: sources are summed per
// cell before they go (a cell at most once on the GPU), and what leaves by
// open edges and drains is not counted (drained() is the CPU's only).
// Starting a window uploads its arrays (about 8 MB at the largest) in the
// frame it starts; the wake (piece 3b) spreads that over frames.
#pragma once

#include "giant/core/math.h"
#include "giant/core/shallow_water.h"
#include "giant/core/types.h"
#include "giant/rhi/rhi.h"
#include "gpu_layout.h"
#include "pipeline_list.h"

#include <span>
#include <vector>

namespace giant::render {

inline constexpr u32 k_water_page = 64;        // cells a page side
inline constexpr u32 k_water_window_pages = 8; // pages a window side, at most
inline constexpr u32 k_water_window_cells = k_water_page * k_water_window_pages; // 512
inline constexpr u32 k_water_max_sources = 4096; // cells poured into or taken from a step
inline constexpr u32 k_water_mesh_quads = 256;   // the drawn surface's quads a side, at most
inline constexpr u32 k_water_max_source_entries =
    16384; // sources given to set_sources (the rest left out)

struct WaterSimSurface; // giant/render/renderer.h

class WaterSim {
  public:
    // With `list` its pipelines are left there to be made with the renderer's (then check_made says
    // if any failed); without, it makes them now.
    explicit WaterSim(rhi::Device& device, PipelineList* list = nullptr);
    ~WaterSim();
    WaterSim(const WaterSim&) = delete;
    WaterSim& operator=(const WaterSim&) = delete;

    // The pipelines and buffer were made.
    bool usable() const;
    void check_made() const; // logs it when they were not

    // Starts a window as `grid` is now: its size, settings, edges, ground,
    // lift, held cells, water, speeds and last step's flows (so the GPU goes on exactly
    // as the CPU would). False (nothing changes) for a grid wider or taller
    // than k_water_window_cells, or before usable(): the window before is
    // gone either way. Inside a frame.
    bool start(rhi::CommandList& cmd, const ShallowWater& grid);
    bool started() const { return m_width > 0; }
    u32 width() const { return m_width; }
    u32 height() const { return m_height; }
    float spacing() const { return m_spacing; }
    const ShallowWaterSettings& settings() const { return m_settings; }

    // What stands in the water from now on (cells' lift; width() x height()
    // of them; anything else is refused), its water pushed to its rim as
    // ShallowWater::set_lift does. Inside a frame.
    bool set_lift(rhi::CommandList& cmd, std::span<const float> lift);
    // The ground under it from now on (a cell each, as ShallowWater::bed();
    // anything else is refused): the water there as deep as it was, so it
    // falls into a new hole and flows out of one filled. Inside a frame.
    bool set_bed(rhi::CommandList& cmd, std::span<const float> bed);
    // The level each held cell is pulled to from now on (a cell each, as
    // ShallowWater::hold(); anything else is refused; how hard and the
    // speeds held stay as started: hold_rate, hold_speed_x/z): the water beyond the window's edge fallen or
    // risen (a river below a hole running dry: piece 4b). Inside a frame.
    bool set_hold(rhi::CommandList& cmd, std::span<const float> hold);
    // Water poured in (+) or taken (-) each step from now on, in m^3/s;
    // cells outside the window and bad flows left out, each cell's summed;
    // the first k_water_max_source_entries looked at, and at most
    // k_water_max_sources cells (the lowest numbered) kept. Returns the
    // number of cells kept. Allocates nothing.
    u32 set_sources(std::span<const ShallowWater::Source> sources);

    // Records one step of `seconds` (nothing for none, a bad number, or
    // before start()).
    void step(rhi::CommandList& cmd, float seconds);

    // The window's surface as water.slang draws it (gpu::WaterVertex from
    // byte 0 of `buffer`, then `index_count` indices at `indices_offset`,
    // and room from `extras_offset` for the frame's looks and waves, which
    // the caller copies in: the water pass reads all from one buffer).
    struct Mesh {
        rhi::BufferHandle buffer;
        u32 vertices = 0;
        u32 indices_offset = 0;
        u32 index_count = 0;
        u32 extras_offset = 0;
        u32 extras_room = 0;
    };
    // Records making it (a compute pass, before the water pass), `origin`
    // the camera-relative place of cell (0, 0)'s outer corner (its bed's
    // heights measured from origin.y), `look` its WaterLook. Empty (no
    // buffer) before start().
    Mesh mesh(rhi::CommandList& cmd, const Vec3& origin, u32 look);
    // Keeps the surface mesh() just made for the CPU to read some frames on
    // (what floats: living ground, piece 3c): a copy into one of three
    // buffers, `origin` as mesh() had it, `start` the caller's number for
    // this window.
    void keep_surface(rhi::CommandList& cmd, const Vec3& origin, u64 start);
    // The newest kept surface the GPU is done with (none in the last frames,
    // or no GPU: false): corners `across` by `down`, `spacing` apart from
    // cell (0, 0)'s outer corner, rows along x; each one's surface measured
    // from the window's origin.y (under the ground where it is dry) and
    // the water's velocity there. Fills `out`'s vectors (no allocation once
    // they are as big).
    bool surface(WaterSimSurface& out) const;
    // Cells a quad of the drawn surface spans, for a window that size.
    static u32 mesh_stride(u32 width, u32 height);

    // The window's state now, for tests and checks: waits for the GPU (not
    // inside a frame).
    struct State {
        std::vector<float> depth, speed_x, speed_z, flow_x, flow_z;
    };
    State read(rhi::Device& device) const;

    // Passes a step records.
    static constexpr u32 k_passes = 7;

  private:
    struct Layout {
        u32 bed = 0, lift = 0, depth = 0, u = 0, u2 = 0, qx = 0, w = 0, w2 = 0, qz = 0, share = 0;
        u32 hold = 0, hold_rate = 0, lift_next = 0, hold_u = 0, hold_w = 0, end = 0;
    };
    static Layout layout_for(u32 width, u32 height);
    gpu::WaterSimPush push_for(float seconds) const;
    bool upload(rhi::CommandList& cmd, u32 offset, std::span<const float> values);

    rhi::Device& m_device;
    rhi::PipelineHandle m_carry, m_accelerate, m_flux, m_share, m_scale, m_apply, m_sources;
    rhi::PipelineHandle m_mesh_pass, m_lift_pass, m_lift_end;
    rhi::BufferHandle m_state;
    rhi::BufferHandle m_mesh;
    struct Kept {
        rhi::BufferHandle buffer; // (readback: the mesh's vertices)
        u64 frame = ~u64{0};
        u64 start = 0;
        u32 pitch = 0; // vertices a row
        u32 across = 0, down = 0;
        float spacing = 0.0f;
        float origin_y = 0.0f;
    } m_kept[3];
    u32 m_width = 0;
    u32 m_height = 0;
    float m_spacing = 1.0f;
    ShallowWaterSettings m_settings;
    u32 m_edges = 0;
    Layout m_layout;
    std::vector<ShallowWater::Source> m_sources_kept; // set_sources' scratch
    std::vector<u32> m_source_words;                  // (cell, flow bits) pairs
};

} // namespace giant::render
