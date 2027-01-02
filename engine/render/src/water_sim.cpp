#include "water_sim.h"

#include "giant/core/log.h"
#include "giant/render/renderer.h"
#include "gpu_layout.h"
#include "render_shaders.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <iterator>

namespace giant::render {

static_assert(k_water_window_cells == k_water_sim_cells, "renderer.h says how big a window may be");

namespace {
constexpr u32 k_group = 8; // water_sim.slang's numthreads(8, 8, 1)
// Frames a kept surface is still given (older: none; as Renderer::water_seen).
constexpr u64 k_kept_frames = 8;
constexpr u32 k_mesh_vertex_bytes = (k_water_mesh_quads + 1) * (k_water_mesh_quads + 1) * 32;
constexpr u32 k_mesh_index_bytes = k_water_mesh_quads * k_water_mesh_quads * 6 * 4;
constexpr u32 k_mesh_extras_bytes = 80 * 1024; // the frame's looks, waves, swell, sea rings and sun shafts

u32 groups(u32 n) {
    return (n + k_group - 1) / k_group;
}
} // namespace

WaterSim::Layout WaterSim::layout_for(u32 width, u32 height) {
    const u32 cells = width * height;
    const u32 faces_x = (width + 1) * height;
    const u32 faces_z = width * (height + 1);
    Layout l;
    u32 at = 0;
    const auto take = [&](u32 count) {
        const u32 offset = at;
        at += count * 4;
        return offset;
    };
    l.bed = take(cells);
    l.lift = take(cells);
    l.depth = take(cells);
    l.share = take(cells);
    l.hold = take(cells);
    l.hold_rate = take(cells);
    l.lift_next = take(cells);
    l.u = take(faces_x);
    l.u2 = take(faces_x);
    l.qx = take(faces_x);
    l.w = take(faces_z);
    l.w2 = take(faces_z);
    l.qz = take(faces_z);
    l.hold_u = take(faces_x);
    l.hold_w = take(faces_z);
    l.end = at;
    return l;
}

WaterSim::WaterSim(rhi::Device& device, PipelineList* list) : m_device(device) {
    PipelineList own;
    PipelineList& pipelines = list != nullptr ? *list : own;
    pipelines.compute(m_carry, shaders::water_sim_carry_cs(), "water sim: carry");
    pipelines.compute(m_accelerate, shaders::water_sim_accelerate_cs(), "water sim: accelerate");
    pipelines.compute(m_flux, shaders::water_sim_flux_cs(), "water sim: flux");
    pipelines.compute(m_share, shaders::water_sim_share_cs(), "water sim: share");
    pipelines.compute(m_scale, shaders::water_sim_scale_cs(), "water sim: scale");
    pipelines.compute(m_apply, shaders::water_sim_apply_cs(), "water sim: apply");
    pipelines.compute(m_sources, shaders::water_sim_sources_cs(), "water sim: sources");
    pipelines.compute(m_lift_pass, shaders::water_sim_lift_cs(), "water sim: lift");
    pipelines.compute(m_lift_end, shaders::water_sim_lift_end_cs(), "water sim: lift's end");
    pipelines.compute(m_mesh_pass, shaders::water_sim_mesh_cs(), "water sim: its surface");
    rhi::BufferDesc desc;
    desc.size = layout_for(k_water_window_cells, k_water_window_cells).end;
    desc.usage = rhi::BufferUsage::shader_read | rhi::BufferUsage::shader_write;
    desc.name = "water sim: window";
    m_state = m_device.create_buffer(desc);
    desc.size = k_mesh_vertex_bytes + k_mesh_index_bytes + k_mesh_extras_bytes;
    desc.name = "water sim: its surface";
    m_mesh = m_device.create_buffer(desc);
    rhi::BufferDesc kept;
    kept.size = k_mesh_vertex_bytes;
    kept.usage = rhi::BufferUsage::none;
    kept.memory = rhi::Memory::readback;
    kept.name = "water sim: its surface, read back";
    for (Kept& k : m_kept) {
        k.buffer = m_device.create_buffer(kept);
    }
    if (list == nullptr) {
        own.make(m_device);
        check_made();
    }
    m_source_words.reserve(2 * k_water_max_sources);
    m_sources_kept.reserve(k_water_max_source_entries);
}

void WaterSim::check_made() const {
    if (!usable()) {
        log_error("render", "could not make the water sim's pipelines or window");
    }
}

WaterSim::~WaterSim() {
    for (const rhi::PipelineHandle p : {m_carry, m_accelerate, m_flux, m_share, m_scale, m_apply,
                                        m_sources, m_mesh_pass, m_lift_pass, m_lift_end}) {
        m_device.destroy(p);
    }
    m_device.destroy(m_state);
    m_device.destroy(m_mesh);
    for (const Kept& k : m_kept) {
        m_device.destroy(k.buffer);
    }
}

bool WaterSim::usable() const {
    return m_carry.valid() && m_accelerate.valid() && m_flux.valid() && m_share.valid() &&
           m_scale.valid() && m_apply.valid() && m_sources.valid() && m_mesh_pass.valid() &&
           m_lift_pass.valid() && m_lift_end.valid() && m_state.valid() && m_mesh.valid();
}

bool WaterSim::upload(rhi::CommandList& cmd, u32 offset, std::span<const float> values) {
    if (values.empty()) {
        return true;
    }
    const rhi::TransientMemory staged = cmd.upload_array(values);
    if (staged.data == nullptr) {
        return false;
    }
    cmd.barrier(m_state, rhi::ResourceState::copy_dest);
    cmd.copy_buffer(m_state, offset, staged.buffer, staged.offset, values.size_bytes());
    return true;
}

bool WaterSim::start(rhi::CommandList& cmd, const ShallowWater& grid) {
    m_width = m_height = 0; // (the window before is gone, started again or not)
    if (!usable() || grid.width() > k_water_window_cells || grid.height() > k_water_window_cells) {
        return false;
    }
    const Layout l = layout_for(grid.width(), grid.height());
    const bool ok = upload(cmd, l.bed, grid.bed()) && upload(cmd, l.lift, grid.lift()) &&
                    upload(cmd, l.depth, grid.depth()) && upload(cmd, l.u, grid.speed_x()) &&
                    upload(cmd, l.w, grid.speed_z()) && upload(cmd, l.qx, grid.flow_x()) &&
                    upload(cmd, l.qz, grid.flow_z()) && upload(cmd, l.hold, grid.hold()) &&
                    upload(cmd, l.hold_rate, grid.hold_rate()) &&
                    upload(cmd, l.hold_u, grid.hold_speed_x()) && upload(cmd, l.hold_w, grid.hold_speed_z());
    // (share: written each step before it is read)
    if (!ok) {
        m_width = m_height = 0;
        return false;
    }
    m_width = grid.width();
    m_height = grid.height();
    m_spacing = grid.spacing();
    m_settings = grid.settings();
    m_edges = 0;
    for (u32 side = 0; side < 4; ++side) {
        if (grid.edge(static_cast<GridSide>(side)) == WaterEdge::open) {
            m_edges |= 1u << side;
        }
    }
    m_layout = l;
    set_sources(grid.sources());
    return true;
}

bool WaterSim::set_lift(rhi::CommandList& cmd, std::span<const float> lift) {
    if (!started() || lift.size() != static_cast<usize>(m_width) * m_height) {
        return false;
    }
    if (!upload(cmd, m_layout.lift_next, lift)) {
        return false;
    }
    // The water pushed off to the rim, then the new depths and lift.
    const gpu::WaterSimPush p = push_for(0.0f);
    for (const rhi::PipelineHandle pass : {m_lift_pass, m_lift_end}) {
        cmd.barrier(m_state, rhi::ResourceState::shader_write);
        cmd.set_pipeline(pass);
        cmd.push(p);
        cmd.dispatch(groups(m_width), groups(m_height));
    }
    return true;
}

bool WaterSim::set_bed(rhi::CommandList& cmd, std::span<const float> bed) {
    if (!started() || bed.size() != static_cast<usize>(m_width) * m_height) {
        return false;
    }
    return upload(cmd, m_layout.bed, bed);
}

bool WaterSim::set_hold(rhi::CommandList& cmd, std::span<const float> hold) {
    if (!started() || hold.size() != static_cast<usize>(m_width) * m_height) {
        return false;
    }
    return upload(cmd, m_layout.hold, hold);
}

u32 WaterSim::set_sources(std::span<const ShallowWater::Source> sources) {
    m_sources_kept.clear();
    m_source_words.clear();
    if (!started()) {
        return 0;
    }
    const usize cells = static_cast<usize>(m_width) * m_height;
    for (const ShallowWater::Source& s : sources) {
        if (s.cell < cells && std::isfinite(s.flow) &&
            m_sources_kept.size() < m_sources_kept.capacity()) {
            m_sources_kept.push_back(s);
        }
    }
    // By cell (in order given within one), then each cell's summed: no
    // allocation (both lists are made at their size once).
    std::stable_sort(m_sources_kept.begin(), m_sources_kept.end(),
                     [](const ShallowWater::Source& a, const ShallowWater::Source& b) {
                         return a.cell < b.cell;
                     });
    for (usize n = 0;
         n < m_sources_kept.size() && m_source_words.size() < 2 * k_water_max_sources;) {
        const usize c = m_sources_kept[n].cell;
        float flow = 0.0f;
        for (; n < m_sources_kept.size() && m_sources_kept[n].cell == c; ++n) {
            flow += m_sources_kept[n].flow;
        }
        m_source_words.push_back(static_cast<u32>(c));
        m_source_words.push_back(std::bit_cast<u32>(flow));
    }
    return static_cast<u32>(m_source_words.size() / 2);
}

gpu::WaterSimPush WaterSim::push_for(float seconds) const {
    gpu::WaterSimPush p{};
    p.state = m_device.write_descriptor(m_state);
    p.width = m_width;
    p.height = m_height;
    p.spacing = m_spacing;
    p.dt = seconds;
    p.gravity = m_settings.gravity;
    p.roughness = m_settings.roughness;
    p.min_depth = m_settings.min_depth;
    p.max_courant = m_settings.max_courant;
    p.edges = m_edges;
    p.bed = m_layout.bed;
    p.lift = m_layout.lift;
    p.depth = m_layout.depth;
    p.u = m_layout.u;
    p.u2 = m_layout.u2;
    p.qx = m_layout.qx;
    p.w = m_layout.w;
    p.w2 = m_layout.w2;
    p.qz = m_layout.qz;
    p.share = m_layout.share;
    p.hold = m_layout.hold;
    p.hold_rate = m_layout.hold_rate;
    p.lift_next = m_layout.lift_next;
    p.hold_u = m_layout.hold_u;
    p.hold_w = m_layout.hold_w;
    p.sources = rhi::k_no_descriptor;
    return p;
}

void WaterSim::step(rhi::CommandList& cmd, float seconds) {
    if (!started() || !(seconds > 0.0f) || !std::isfinite(seconds)) {
        return;
    }
    gpu::WaterSimPush p = push_for(seconds);
    p.sources = rhi::k_no_descriptor;
    const u32 source_count = static_cast<u32>(m_source_words.size() / 2);
    if (source_count > 0) {
        const rhi::TransientMemory staged = cmd.upload_array(std::span<const u32>(m_source_words));
        if (staged.data != nullptr) {
            p.sources = staged.descriptor;
            p.source_offset = staged.offset;
            p.source_count = source_count;
        }
    }
    // Faces reach one past the cells each way.
    const u32 gx = groups(m_width + 1), gy = groups(m_height + 1);
    const auto pass = [&](rhi::PipelineHandle pipeline, u32 x, u32 y) {
        cmd.barrier(m_state, rhi::ResourceState::shader_write); // waits for the pass before
        cmd.set_pipeline(pipeline);
        cmd.push(p);
        cmd.dispatch(x, y);
    };
    pass(m_carry, gx, gy);
    pass(m_accelerate, gx, gy);
    pass(m_flux, gx, gy);
    pass(m_share, groups(m_width), groups(m_height));
    pass(m_scale, gx, gy);
    pass(m_apply, groups(m_width), groups(m_height));
    if (p.source_count > 0) {
        pass(m_sources, (p.source_count + 63) / 64, 1);
    }
}

u32 WaterSim::mesh_stride(u32 width, u32 height) {
    const u32 most = std::max(width, height);
    return std::max(1u, (most + k_water_mesh_quads - 1) / k_water_mesh_quads);
}

WaterSim::Mesh WaterSim::mesh(rhi::CommandList& cmd, const Vec3& origin, u32 look) {
    Mesh m;
    if (!started()) {
        return m;
    }
    const u32 stride = mesh_stride(m_width, m_height);
    gpu::WaterMeshPush p{};
    p.state = m_device.write_descriptor(m_state);
    p.mesh = m_device.write_descriptor(m_mesh);
    p.width = m_width;
    p.height = m_height;
    p.spacing = m_spacing;
    p.stride = stride;
    p.quads_x = (m_width + stride - 1) / stride;
    p.quads_z = (m_height + stride - 1) / stride;
    p.origin[0] = origin.x;
    p.origin[1] = origin.y;
    p.origin[2] = origin.z;
    p.look = look;
    p.min_depth = m_settings.min_depth;
    p.bed = m_layout.bed;
    p.lift = m_layout.lift;
    p.depth = m_layout.depth;
    p.u = m_layout.u;
    p.w = m_layout.w;
    p.indices_offset = k_mesh_vertex_bytes;
    cmd.barrier(m_state, rhi::ResourceState::shader_write); // after the steps
    cmd.barrier(m_mesh, rhi::ResourceState::shader_write);
    cmd.set_pipeline(m_mesh_pass);
    cmd.push(p);
    cmd.dispatch(groups(p.quads_x + 1), groups(p.quads_z + 1));
    m.buffer = m_mesh;
    m.vertices = (p.quads_x + 1) * (p.quads_z + 1);
    m.indices_offset = k_mesh_vertex_bytes;
    m.index_count = p.quads_x * p.quads_z * 6;
    m.extras_offset = k_mesh_vertex_bytes + k_mesh_index_bytes;
    m.extras_room = k_mesh_extras_bytes;
    return m;
}

void WaterSim::keep_surface(rhi::CommandList& cmd, const Vec3& origin, u64 start) {
    if (!started()) {
        return;
    }
    // (One being written, the frames in flight, one to read.)
    static_assert(sizeof(m_kept) / sizeof(Kept) > rhi::Device::k_frames_in_flight);
    const u64 frame = m_device.frames_completed();
    Kept& k = m_kept[frame % std::size(m_kept)];
    if (!k.buffer.valid()) {
        return;
    }
    const u32 stride = mesh_stride(m_width, m_height);
    const u32 quads_x = (m_width + stride - 1) / stride, quads_z = (m_height + stride - 1) / stride;
    cmd.barrier(m_mesh, rhi::ResourceState::copy_source);
    cmd.copy_buffer(k.buffer, 0, m_mesh, 0,
                    static_cast<u64>(quads_x + 1) * (quads_z + 1) * sizeof(gpu::WaterVertex));
    k.frame = frame;
    k.start = start;
    k.pitch = quads_x + 1;
    // (Whole quads only: a last one cut short by the window's edge is left out.)
    k.across = m_width / stride + 1;
    k.down = m_height / stride + 1;
    k.spacing = m_spacing * static_cast<float>(stride);
    k.origin_y = origin.y;
}

bool WaterSim::surface(WaterSimSurface& out) const {
    if (m_device.backend() == rhi::Backend::null) {
        return false; // (nothing runs to read)
    }
    const u64 now = m_device.frames_completed();
    const Kept* best = nullptr;
    for (const Kept& k : m_kept) {
        if (k.frame != ~u64{0} && k.frame + rhi::Device::k_frames_in_flight <= now &&
            now - k.frame <= k_kept_frames && (best == nullptr || k.frame > best->frame)) {
            best = &k;
        }
    }
    const u8* bytes = best != nullptr ? m_device.mapped(best->buffer) : nullptr;
    if (bytes == nullptr || best->across < 2 || best->down < 2) {
        return false;
    }
    out.start = best->start;
    out.across = best->across;
    out.down = best->down;
    out.spacing = best->spacing;
    const usize corners = static_cast<usize>(best->across) * best->down;
    out.level.resize(corners);
    out.flow_x.resize(corners);
    out.flow_z.resize(corners);
    for (u32 j = 0; j < best->down; ++j) {
        for (u32 i = 0; i < best->across; ++i) {
            const u8* v =
                bytes + (static_cast<usize>(j) * best->pitch + i) * sizeof(gpu::WaterVertex);
            float y = 0.0f, flow[2] = {0.0f, 0.0f};
            std::memcpy(&y, v + offsetof(gpu::WaterVertex, position) + 4, 4);
            std::memcpy(flow, v + offsetof(gpu::WaterVertex, flow), 8);
            const usize c = static_cast<usize>(j) * best->across + i;
            out.level[c] = y - best->origin_y;
            out.flow_x[c] = flow[0];
            out.flow_z[c] = flow[1];
        }
    }
    return true;
}

WaterSim::State WaterSim::read(rhi::Device& device) const {
    State s;
    if (!started()) {
        return s;
    }
    const std::vector<u8> bytes = device.read_buffer(m_state);
    if (bytes.size() < m_layout.end) {
        return s;
    }
    const auto take = [&](u32 offset, usize count) {
        std::vector<float> v(count);
        std::memcpy(v.data(), bytes.data() + offset, count * 4);
        return v;
    };
    const usize cells = static_cast<usize>(m_width) * m_height;
    const usize fx = static_cast<usize>(m_width + 1) * m_height,
                fz = static_cast<usize>(m_width) * (m_height + 1);
    s.depth = take(m_layout.depth, cells);
    s.speed_x = take(m_layout.u, fx);
    s.speed_z = take(m_layout.w, fz);
    s.flow_x = take(m_layout.qx, fx);
    s.flow_z = take(m_layout.qz, fz);
    return s;
}

} // namespace giant::render
