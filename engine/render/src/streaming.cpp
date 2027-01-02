#include "streaming.h"

#include "giant/core/assert.h"
#include "giant/core/free_later.h"
#include "giant/core/log.h"

#include <algorithm>
#include <bit>
#include <chrono>
#include <cstring>
#include <queue>
#include <string>

namespace giant::render {

// --- PoolAllocator -------------------------------------------------------------------

PoolAllocator::PoolAllocator(u64 capacity) : m_capacity(capacity) {
    if (capacity > 0) {
        insert(0, capacity);
    }
}

void PoolAllocator::insert(u64 offset, u64 units) {
    m_by_offset.emplace(offset, units);
    m_by_size.emplace(units, offset);
}

void PoolAllocator::erase(std::map<u64, u64>::iterator at) {
    const auto [first, last] = m_by_size.equal_range(at->second);
    for (auto it = first; it != last; ++it) {
        if (it->second == at->first) {
            m_by_size.erase(it);
            break;
        }
    }
    m_by_offset.erase(at);
}

u64 PoolAllocator::allocate(u64 units) {
    if (units == 0) {
        return k_none;
    }
    const auto best = m_by_size.lower_bound(units); // the smallest range that fits
    if (best == m_by_size.end()) {
        return k_none;
    }
    const u64 size = best->first;
    const u64 offset = best->second;
    m_by_size.erase(best);
    m_by_offset.erase(offset);
    if (size > units) {
        insert(offset + units, size - units);
    }
    m_used += units;
    return offset;
}

void PoolAllocator::free(u64 offset, u64 units) {
    GIANT_ASSERT(units > 0 && offset + units <= m_capacity && units <= m_used, "freeing what was not allocated");
    m_used -= units;
    u64 start = offset;
    u64 size = units;
    // Merge with the free range after, then the one before.
    auto next = m_by_offset.lower_bound(offset);
    GIANT_ASSERT(next == m_by_offset.end() || next->first >= offset + units, "double free");
    if (next != m_by_offset.end() && next->first == offset + units) {
        size += next->second;
        auto gone = next++;
        erase(gone);
    }
    if (next != m_by_offset.begin()) {
        auto prev = std::prev(next);
        GIANT_ASSERT(prev->first + prev->second <= offset, "double free");
        if (prev->first + prev->second == offset) {
            start = prev->first;
            size += prev->second;
            erase(prev);
        }
    }
    insert(start, size);
}

u64 PoolAllocator::largest_free() const { return m_by_size.empty() ? 0 : m_by_size.rbegin()->first; }

// --- GeometryStreamer ----------------------------------------------------------------

namespace {

constexpr u64 k_no_unit = ~u64{0};

// Whether frame number `a` is after `b` (wrapping).
bool later(u32 a, u32 b) { return static_cast<i32>(a - b) > 0; }

} // namespace

namespace {
// Residency tables hold byte offsets as u32.
constexpr u64 k_max_pool_bytes = (u64{1} << 32) - GeometryStreamer::k_unit;
u64 pool_size(u64 bytes) { return std::min(bytes, k_max_pool_bytes) / GeometryStreamer::k_unit * GeometryStreamer::k_unit; }
} // namespace

GeometryStreamer::GeometryStreamer(rhi::Device& device, u64 pool_bytes)
    : m_device(device), m_pool_bytes(pool_size(pool_bytes)), m_alloc(pool_size(pool_bytes) / k_unit) {}

GeometryStreamer::~GeometryStreamer() {
    for (MeshState& m : m_meshes) {
        m_device.destroy(m.table);
    }
    for (const rhi::BufferHandle b : {m_pool, m_requests, m_request_readback[0], m_request_readback[1],
                                      m_request_readback[2], m_usage, m_usage_readback}) {
        m_device.destroy(b);
    }
}

bool GeometryStreamer::init() {
    const auto make = [this](u64 size, rhi::BufferUsage usage, rhi::Memory memory, const char* name) {
        rhi::BufferDesc desc;
        desc.size = size;
        desc.usage = usage;
        desc.memory = memory;
        desc.name = name;
        return m_device.create_buffer(desc);
    };
    // Written in shaders too: skinned meshes' vertices, posed (renderer.h).
    m_pool = make(std::max<u64>(m_pool_bytes, k_unit), rhi::BufferUsage::shader_read | rhi::BufferUsage::shader_write,
                  rhi::Memory::gpu, "geometry pool (streamed clusters)");
    m_requests = make(u64{k_request_capacity} * sizeof(gpu::Entry),
                      rhi::BufferUsage::shader_read | rhi::BufferUsage::shader_write, rhi::Memory::gpu,
                      "streaming requests");
    for (rhi::BufferHandle& r : m_request_readback) {
        r = make(u64{k_request_capacity} * sizeof(gpu::Entry), rhi::BufferUsage::none, rhi::Memory::readback,
                 "streaming requests (read back)");
    }
    for (const rhi::BufferHandle b : {m_pool, m_requests, m_request_readback[0], m_request_readback[1],
                                      m_request_readback[2]}) {
        if (!b.valid()) {
            log_error("render", "could not create the geometry pool (out of GPU memory?)");
            return false;
        }
    }
    m_stats.pool_bytes = m_pool_bytes;
    return grow_usage(nullptr);
}

void ClusterPacking::pack(const geometry::ClusterMesh& data, u32 cluster) {
    if (mesh != &data || seen.size() != data.vertices.size()) {
        mesh = &data;
        seen.assign(data.vertices.size(), ~0u);
        local.assign(data.vertices.size(), 0);
    }
    const geometry::Cluster& c = data.clusters[cluster];
    order.clear();
    triangles.clear();
    triangles.reserve(c.triangle_count);
    for (u32 t = 0; t < c.triangle_count; ++t) {
        u32 corner[3];
        for (u32 k = 0; k < 3; ++k) {
            const u32 v = data.indices[c.first_index + t * 3 + k];
            if (seen[v] != cluster) {
                seen[v] = cluster;
                local[v] = static_cast<u32>(order.size());
                order.push_back(v);
            }
            corner[k] = local[v];
        }
        triangles.push_back(corner[0] | (corner[1] << 8) | (corner[2] << 16));
    }
    for (const u32 v : order) {
        seen[v] = ~0u; // clean for any next call (the same cluster again too)
    }
}

bool GeometryStreamer::add(u32 mesh, const geometry::ClusterMesh& data, std::vector<gpu::Cluster>& clusters,
                           bool posed) {
    return add(mesh, lay_out(data, clusters), posed);
}

bool GeometryStreamer::add(u32 mesh, std::shared_ptr<const Layout> lay, bool posed) {
    if (!lay) return false;
    MeshState m;
    m.lay = std::move(lay);
    return start(mesh, std::move(m), posed);
}

std::shared_ptr<const GeometryStreamer::Layout> GeometryStreamer::lay_out(const geometry::ClusterMesh& data,
                                                                          std::vector<gpu::Cluster>& clusters) {
    GIANT_ASSERT(clusters.size() == data.clusters.size(), "one gpu cluster per cluster");
    const std::shared_ptr<Layout> lay = std::make_shared<Layout>();
    Layout& L = *lay;
    const usize groups = data.groups.size();
    L.blob_offsets.reserve(groups + 1);
    ClusterPacking packing;
    const auto append = [&L](const void* bytes, usize size) {
        const auto* p = static_cast<const u8*>(bytes);
        L.blob.insert(L.blob.end(), p, p + size);
    };
    for (u32 g = 0; g < groups; ++g) {
        const u64 start = L.blob.size();
        L.blob_offsets.push_back(start);
        const geometry::ClusterGroup& group = data.groups[g];
        for (u32 i = 0; i < group.cluster_count; ++i) {
            const u32 ci = group.first_cluster + i;
            const geometry::Cluster& c = data.clusters[ci];
            gpu::Cluster& out = clusters[ci];
            // Its distinct vertices, then its triangles as local indices.
            packing.pack(data, ci);
            const std::vector<u32>& order = packing.order;
            const std::vector<u32>& triangles = packing.triangles;
            if (order.size() > geometry::k_cluster_max_vertices ||
                c.triangle_count > geometry::k_cluster_max_triangles) {
                log_error("render", "a cluster is over 128 vertices or triangles; mesh not added");
                return nullptr;
            }
            out.vertex_count = static_cast<u32>(order.size());
            out.triangle_count = c.triangle_count;
            out.vertex_offset = static_cast<u32>(L.blob.size() - start);
            for (const u32 v : order) {
                const geometry::PackedVertex packed =
                    geometry::pack_vertex(data.vertices[v], v < data.grow.size() ? data.grow[v] : 0u);
                append(&packed, sizeof(packed));
            }
            out.triangle_offset = static_cast<u32>(L.blob.size() - start);
            append(triangles.data(), triangles.size() * 4);
        }
        L.blob.resize((L.blob.size() + k_unit - 1) / k_unit * k_unit, 0);
    }
    L.blob_offsets.push_back(L.blob.size());
    L.links = geometry::link_groups(data);
    L.depth.resize(groups);
    L.error.resize(groups);
    L.root.resize(groups);
    for (u32 g = 0; g < groups; ++g) {
        L.depth[g] = data.groups[g].depth;
        L.error[g] = data.groups[g].simplified.error;
        L.root[g] = geometry::is_root_group(data.groups[g]) ? 1 : 0;
    }
    for (u32 g = 0; g < groups; ++g) {
        L.coarsest = std::max(L.coarsest, L.depth[g]);
    }
    return lay;
}

bool GeometryStreamer::add_copy(u32 mesh, u32 of) {
    if (of >= m_meshes.size() || !m_meshes[of].live || mesh == of) {
        return false;
    }
    MeshState m;
    m.lay = m_meshes[of].lay;
    return start(mesh, std::move(m), m_meshes[of].posed);
}

bool GeometryStreamer::start(u32 mesh, MeshState m, bool posed) {
    const usize groups = m.lay->depth.size();
    m.resident.assign(groups, 0);
    m.shown.assign(groups, 0);
    m.hidden_at.assign(groups, 0);
    // A posed mesh starts coarsest: views that want more ask for it.
    m.posed = posed;
    m.floor = posed ? m.lay->coarsest : 0;
    m.aim = m.floor;
    m.pool_unit.assign(groups, k_no_unit);
    m.last_used.assign(groups, 0);
    m.loaded_children.assign(groups, 0);
    m.wanted_mark.assign(groups, 0);
    const std::vector<u32> empty(std::max<usize>(groups, 1), gpu::k_not_resident);
    rhi::BufferDesc desc;
    desc.size = empty.size() * 4;
    desc.usage = rhi::BufferUsage::shader_read;
    desc.name = "mesh residency table";
    m.table = m_device.create_buffer(desc, {reinterpret_cast<const u8*>(empty.data()), empty.size() * 4});
    if (!m.table.valid()) {
        log_error("render", "could not create a mesh's residency table (out of GPU memory?)");
        return false;
    }
    m.group_base = take_groups(static_cast<u32>(groups));
    m_stats.total_groups += static_cast<u32>(groups);
    m.live = true;
    m.table_dirty = false; // made all "not loaded"
    m.added = ++m_added;
    if (mesh >= m_meshes.size()) {
        m_meshes.resize(mesh + 1);
    }
    remove(mesh); // (a live mesh at this id: added again without a remove)
    m_meshes[mesh] = std::move(m);
    m_pending_roots.insert(std::lower_bound(m_pending_roots.begin(), m_pending_roots.end(), mesh), mesh);
    if (posed) m_posed.push_back(mesh);
    return true;
}

u32 GeometryStreamer::take_groups(u32 count) {
    for (auto it = m_free_groups.begin(); it != m_free_groups.end(); ++it) {
        if (it->second < count) continue;
        const u32 base = it->first;
        const u32 rest = it->second - count;
        m_free_groups.erase(it);
        if (rest > 0) m_free_groups[base + count] = rest;
        return base;
    }
    const u32 base = m_total_groups;
    m_total_groups += count;
    return base;
}

void GeometryStreamer::give_groups(u32 base, u32 count) {
    if (count == 0) return;
    auto next = m_free_groups.lower_bound(base);
    if (next != m_free_groups.end() && next->first == base + count) {
        count += next->second;
        next = m_free_groups.erase(next);
    }
    if (next != m_free_groups.begin()) {
        const auto before = std::prev(next);
        if (before->first + before->second == base) {
            base = before->first;
            count += before->second;
            m_free_groups.erase(before);
        }
    }
    if (base + count == m_total_groups) {
        m_total_groups = base; // the last range: hand the numbers back
    } else {
        m_free_groups[base] = count;
    }
}

void GeometryStreamer::forget(u32 mesh) {
    if (mesh >= m_meshes.size() || !m_meshes[mesh].live) return;
    const auto at = std::lower_bound(m_pending_roots.begin(), m_pending_roots.end(), mesh);
    if (at != m_pending_roots.end() && *at == mesh) m_pending_roots.erase(at);
    std::erase(m_posed, mesh);
    // (m_dirty may keep it: an entry whose mesh is no longer dirty is passed over.)
}

void GeometryStreamer::remove(u32 mesh) {
    if (mesh >= m_meshes.size() || !m_meshes[mesh].live) {
        return;
    }
    forget(mesh);
    MeshState& m = m_meshes[mesh];
    for (u32 g = 0; g < m.resident.size(); ++g) {
        if (m.resident[g] != 0) {
            m_alloc.free(m.pool_unit[g], units_of(m, g));
            --m_stats.resident_groups;
        }
    }
    m_stats.total_groups -= static_cast<u32>(m.resident.size());
    give_groups(m.group_base, static_cast<u32>(m.resident.size()));
    m_stats.used_bytes = m_alloc.used() * k_unit;
    m_device.destroy(m.table); // deferred by the device past frames in flight
    free_later(std::move(m.lay)); // (megabytes of a big mesh's, when this is its last holder: free_later.h)
    m = {};
}

bool GeometryStreamer::ready(u32 mesh) const { return mesh < m_meshes.size() && m_meshes[mesh].roots_loaded; }

const std::vector<u8>& GeometryStreamer::resident(u32 mesh) const {
    static const std::vector<u8> none;
    return mesh < m_meshes.size() ? m_meshes[mesh].resident : none;
}

const std::vector<u8>& GeometryStreamer::shown(u32 mesh) const {
    static const std::vector<u8> none;
    return mesh < m_meshes.size() ? m_meshes[mesh].shown : none;
}

void GeometryStreamer::aim_floor(u32 mesh, u32 depth) {
    if (mesh < m_meshes.size() && m_meshes[mesh].live && m_meshes[mesh].posed) {
        m_meshes[mesh].aim = std::min(depth, m_meshes[mesh].lay->coarsest);
    }
}

u32 GeometryStreamer::floor(u32 mesh) const { return mesh < m_meshes.size() ? m_meshes[mesh].floor : 0; }

u32 GeometryStreamer::shown_version(u32 mesh) const {
    return mesh < m_meshes.size() ? m_meshes[mesh].shown_version : 0;
}

const std::vector<GeometryStreamer::Shown>& GeometryStreamer::take_shown() {
    m_shown_out.clear();
    for (const u32 mesh : m_came) {
        if (mesh < m_meshes.size() && m_meshes[mesh].came >= 0.0f) {
            MeshState& m = m_meshes[mesh];
            m_shown_out.push_back({mesh, m.came, m.came_since});
            m.came = -1.0f;
        }
    }
    m_came.clear();
    return m_shown_out;
}

void GeometryStreamer::came_to_show(MeshState& m, u32 group) {
    const u32 hidden = group < m.hidden_at.size() ? m.hidden_at[group] : 0;
    if (m.came < 0.0f) {
        m_came.push_back(static_cast<u32>(&m - m_meshes.data()));
        m.came_since = hidden;
    }
    m.came_since = std::min(m.came_since, hidden);
    // (NaN counts as never replaced: what stood in is unknown.)
    const float e = m.lay->error[group];
    m.came = std::max(m.came, e >= 0.0f ? e : geometry::k_terminal_error);
}

void GeometryStreamer::mark_dirty(MeshState& m) {
    m.table_dirty = true;
    if (!m.listed_dirty) {
        m.listed_dirty = true;
        m_dirty.push_back(static_cast<u32>(&m - m_meshes.data()));
    }
}

void GeometryStreamer::note_copy(u64 bytes, double ms) {
    if (bytes == 0 || !(ms >= 0.0)) return;
    const double rate = std::clamp(static_cast<double>(bytes) / std::max(ms, 1e-3), 1.0e5, 1.0e8);
    m_copy_rate = m_copy_rate * 0.75 + rate * 0.25;
}

u64 GeometryStreamer::bytes_this_frame() const {
    if (!(m_budget.ms_per_frame > 0.0)) return m_budget.bytes_per_frame;
    const u64 least = std::min(m_budget.least_bytes_per_frame, m_budget.bytes_per_frame);
    const double timed = m_budget.ms_per_frame * m_copy_rate;
    const u64 cap = timed >= static_cast<double>(m_budget.bytes_per_frame) ? m_budget.bytes_per_frame
                                                                            : static_cast<u64>(timed);
    return std::max(cap, least);
}

void GeometryStreamer::set_floor(MeshState& m, u32 floor) {
    if (floor == m.floor) {
        return;
    }
    if (floor < m.floor) {
        ++m.shown_version; // groups come to show, holding whatever pose they had
    }
    m.floor = floor;
    for (u32 g = 0; g < m.shown.size(); ++g) {
        const u8 shown = shows(m, g) ? 1 : 0;
        if (shown > m.shown[g]) {
            came_to_show(m, g);
        }
        m.shown[g] = shown;
    }
    mark_dirty(m);
}

void GeometryStreamer::move_floors(u32 frame_number) {
    // Raising looks at every group of a mesh: only every few updates.
    const bool raise = m_updates % k_usage_interval == 0;
    for (const u32 mesh : m_posed) {
        MeshState& m = m_meshes[mesh];
        if (m.aim < m.floor) {
            set_floor(m, m.aim);
            continue;
        }
        if (m.aim == m.floor || !raise || later(m.held_until, m_updates)) continue;
        // As high as the aim, but not over a group in use or asked for of late.
        u32 floor = m.aim;
        for (u32 g = 0; g < m.lay->depth.size(); ++g) {
            if (m.lay->depth[g] < floor && m.lay->root[g] == 0 && m.last_used[g] != 0 &&
                !(frame_number - m.last_used[g] > k_keep_frames && later(frame_number, m.last_used[g]))) {
                floor = m.lay->depth[g];
            }
        }
        set_floor(m, std::max(floor, m.floor));
    }
}

rhi::BufferHandle GeometryStreamer::residency_table(u32 mesh) const {
    return mesh < m_meshes.size() ? m_meshes[mesh].table : rhi::BufferHandle{};
}

u32 GeometryStreamer::group_base(u32 mesh) const { return mesh < m_meshes.size() ? m_meshes[mesh].group_base : 0; }

void GeometryStreamer::want(u32 mesh, std::span<const u32> groups) {
    for (const u32 g : groups) {
        m_wanted.push_back({mesh, g, m_added});
    }
}

void GeometryStreamer::touch(u32 mesh, std::span<const u32> groups, u32 frame_number) {
    if (mesh >= m_meshes.size()) {
        return;
    }
    MeshState& m = m_meshes[mesh];
    for (const u32 g : groups) {
        if (g < m.last_used.size()) {
            m.last_used[g] = frame_number;
        }
    }
}

void GeometryStreamer::take_gpu_requests(u32 slot, u32 count) {
    const u8* bytes = m_device.mapped(m_request_readback[slot % 3]);
    if (bytes == nullptr) {
        return;
    }
    const u32 n = std::min(count, k_request_capacity);
    for (u32 i = 0; i < n; ++i) {
        u32 pair[2];
        std::memcpy(pair, bytes + u64{i} * sizeof(pair), sizeof(pair));
        m_wanted.push_back({pair[0], pair[1], m_request_asked[slot % 3]}); // checked in update
    }
}

u64 GeometryStreamer::units_of(const MeshState& m, u32 group) const {
    return (m.lay->blob_offsets[group + 1] - m.lay->blob_offsets[group]) / k_unit;
}

bool GeometryStreamer::load(rhi::CommandList& cmd, MeshState& m, u32 mesh, u32 group, u32 frame_number,
                            bool& pool_writable) {
    (void)mesh;
    const u64 units = units_of(m, group);
    if (units == 0) {
        return false; // a group always holds a cluster, so never
    }
    m_room_capped = false;
    u64 at = m_alloc.allocate(units);
    if (at == PoolAllocator::k_none && make_room(units, frame_number)) {
        at = m_alloc.allocate(units);
    }
    if (at == PoolAllocator::k_none) {
        return false;
    }
    for (const u32 p : m.lay->links.parents_of(group)) {
        if (m.resident[p] == 0) { // never (parents were in use, so kept): stay whole regardless
            m_alloc.free(at, units);
            return false;
        }
    }
    const u64 bytes = units * k_unit;
    // (Timed alone, copying into staging: what the copy rate is of.)
    const auto copy_began = std::chrono::steady_clock::now();
    const rhi::TransientMemory upload =
        cmd.upload({m.lay->blob.data() + m.lay->blob_offsets[group], static_cast<usize>(bytes)});
    m_copy_ms += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - copy_began).count();
    m_copy_bytes += bytes;
    if (upload.data == nullptr) {
        m_alloc.free(at, units);
        return false;
    }
    if (!pool_writable) {
        cmd.barrier(m_pool, rhi::ResourceState::copy_dest);
        pool_writable = true;
    }
    cmd.copy_buffer(m_pool, at * k_unit, upload.buffer, upload.offset, bytes);
    m.resident[group] = 1;
    m.shown[group] = shows(m, group) ? 1 : 0;
    m.shown_version += m.shown[group];
    if (m.shown[group] != 0) {
        came_to_show(m, group);
    }
    ++m_stats.resident_groups;
    m.pool_unit[group] = at;
    m.last_used[group] = frame_number;
    for (const u32 p : m.lay->links.parents_of(group)) {
        ++m.loaded_children[p];
    }
    m.detail_resident += m.lay->root[group] == 0 ? 1u : 0u;
    mark_dirty(m);
    ++m_stats.loaded;
    return true;
}

void GeometryStreamer::evict(MeshState& m, u32 group, u32 frame_number) {
    GIANT_ASSERT(m.resident[group] != 0 && m.lay->root[group] == 0 && m.loaded_children[group] == 0,
                 "evicting a group that must stay");
    m_alloc.free(m.pool_unit[group], units_of(m, group));
    m.resident[group] = 0;
    if (m.shown[group] != 0) {
        m.hidden_at[group] = std::max(frame_number, 1u); // (0: never shown)
    }
    m.shown[group] = 0;
    --m_stats.resident_groups;
    m.pool_unit[group] = k_no_unit;
    for (const u32 p : m.lay->links.parents_of(group)) {
        --m.loaded_children[p];
    }
    --m.detail_resident; // (never a terminal group)
    mark_dirty(m);
    ++m_stats.evicted;
}

bool GeometryStreamer::evictable(const MeshState& m, u32 g, u32 frame_number) {
    return m.resident[g] != 0 && m.lay->root[g] == 0 && m.loaded_children[g] == 0 &&
           frame_number - m.last_used[g] > k_keep_frames && later(frame_number, m.last_used[g]);
}

bool GeometryStreamer::make_room(u64 units, u32 frame_number) {
    // Leaves of what is loaded (no loaded children), not terminal, and unused
    // for a while: oldest first. Evicting one can make its parents leaves.
    // The candidates are gathered once per update (entries that stopped
    // qualifying are skipped when they come up).
    if (!m_candidates_built) {
        m_candidates_built = true;
        m_candidates.clear();
        for (u32 mi = 0; mi < m_meshes.size(); ++mi) {
            const MeshState& m = m_meshes[mi];
            if (!m.live || m.detail_resident == 0) continue; // (terminal groups never go)
            for (u32 g = 0; g < m.resident.size(); ++g) {
                if (evictable(m, g, frame_number)) m_candidates.push_back({frame_number - m.last_used[g], mi, g});
            }
        }
        std::make_heap(m_candidates.begin(), m_candidates.end(), candidate_order);
    }
    // Free holes need not touch: give up after freeing a few times what was
    // asked, rather than flush the pool for one load.
    u64 freed = 0;
    m_room_capped = false;
    while (m_alloc.largest_free() < units && !m_candidates.empty() && freed < 4 * units + 4096) {
        std::pop_heap(m_candidates.begin(), m_candidates.end(), candidate_order);
        const Candidate c = m_candidates.back();
        m_candidates.pop_back();
        MeshState& m = m_meshes[c.mesh];
        if (!m.live || c.group >= m.resident.size() || !evictable(m, c.group, frame_number)) continue;
        freed += units_of(m, c.group);
        evict(m, c.group, frame_number);
        for (const u32 p : m.lay->links.parents_of(c.group)) {
            if (evictable(m, p, frame_number)) {
                m_candidates.push_back({frame_number - m.last_used[p], c.mesh, p});
                std::push_heap(m_candidates.begin(), m_candidates.end(), candidate_order);
            }
        }
    }
    const bool room = m_alloc.largest_free() >= units;
    m_room_capped = !room && !m_candidates.empty(); // more could go next frame
    return room;
}

bool GeometryStreamer::grow_usage(rhi::CommandList* cmd) {
    if (m_total_groups <= m_usage_capacity && m_usage.valid()) {
        return true;
    }
    const u32 capacity = std::bit_ceil(std::max(m_total_groups, 4096u));
    const std::vector<u8> zeros(u64{capacity} * 4, 0);
    rhi::BufferDesc desc;
    desc.size = zeros.size();
    desc.usage = rhi::BufferUsage::shader_read | rhi::BufferUsage::shader_write;
    desc.name = "streaming usage marks";
    const rhi::BufferHandle grown = m_device.create_buffer(desc, zeros);
    desc.usage = rhi::BufferUsage::none;
    desc.memory = rhi::Memory::readback;
    desc.name = "streaming usage marks (read back)";
    const rhi::BufferHandle readback = m_device.create_buffer(desc);
    if (!grown.valid() || !readback.valid()) {
        m_device.destroy(grown);
        m_device.destroy(readback);
        return false;
    }
    if (m_usage.valid() && cmd != nullptr) {
        cmd->barrier(m_usage, rhi::ResourceState::copy_source);
        cmd->barrier(grown, rhi::ResourceState::copy_dest);
        cmd->copy_buffer(grown, 0, m_usage, 0, u64{m_usage_capacity} * 4);
    }
    m_device.destroy(m_usage);
    m_device.destroy(m_usage_readback);
    m_usage = grown;
    m_usage_readback = readback;
    m_usage_capacity = capacity;
    m_usage_readback_frame = ~u64{0}; // a pending copy went to the old buffer
    return true;
}

void GeometryStreamer::note_usage(MeshState& m, u32 g, u32 mark) {
    if (mark == 0 || !later(mark, m.last_used[g])) {
        return;
    }
    m.last_used[g] = mark;
    // A view reached a posed mesh's loaded group hidden under its floor
    // (shadows ask for no loads, but mark it so): it shows at the update.
    if (m.posed && m.resident[g] != 0 && m.shown[g] == 0) {
        m.aim = std::min(m.aim, m.lay->depth[g]);
        m.held_until = m_updates + 1 + k_keep_frames;
    }
}

void GeometryStreamer::mark_used(u32 mesh, u32 group, u32 mark) {
    if (mesh < m_meshes.size() && m_meshes[mesh].live && group < m_meshes[mesh].last_used.size()) {
        note_usage(m_meshes[mesh], group, mark);
    }
}

void GeometryStreamer::read_usage() {
    if (m_usage_readback_frame == ~u64{0} ||
        m_usage_readback_frame + rhi::Device::k_frames_in_flight > m_device.frames_completed()) {
        return;
    }
    const u8* bytes = m_device.mapped(m_usage_readback);
    m_usage_readback_frame = ~u64{0};
    if (bytes == nullptr) {
        return;
    }
    for (MeshState& m : m_meshes) {
        // Marks decide which loaded detail goes first, and where a posed mesh's
        // floor is: a mesh with only its terminal groups loaded (most of a
        // streamed world, far off) has nothing they decide.
        if (!m.live || (!m.posed && m.detail_resident == 0)) continue;
        for (u32 g = 0; g < m.last_used.size(); ++g) {
            const u64 global = u64{m.group_base} + g;
            if (global >= m_usage_readback_groups) break;
            u32 mark;
            std::memcpy(&mark, bytes + global * 4, 4);
            note_usage(m, g, mark);
        }
    }
}

void GeometryStreamer::update(rhi::CommandList& cmd, u32 frame_number) {
    m_stats.loaded = 0;
    m_stats.loaded_bytes = 0;
    m_stats.evicted = 0;
    m_stats.waiting = 0;
    m_tables_current = true;
    m_candidates_built = false;
    read_usage();
    if (!grow_usage(&cmd) && !m_usage_logged) {
        m_usage_logged = true; // the old buffer stays: new meshes' marks are dropped
        log_error("render", "could not grow the streaming usage buffer (out of GPU memory?)");
    }
    bool pool_writable = false;

    // What culling asked for, with any missing parents (which must load
    // first), coarse before fine. Gathered before the terminal groups load,
    // so the ancestors are marked in use before anything makes room.
    std::vector<Request> todo;
    std::vector<Request> stack;
    const u32 mark = ++m_updates; // per update, even if a frame number repeats
    for (const Request& r : m_wanted) {
        if (r.mesh >= m_meshes.size()) continue;
        MeshState& m = m_meshes[r.mesh];
        // (Asked of a mesh removed since, whose id another took: not this one's.)
        if (!m.live || r.group >= m.resident.size() || static_cast<i32>(r.asked - m.added) < 0) continue;
        stack.push_back(r);
        while (!stack.empty()) {
            const Request q = stack.back();
            stack.pop_back();
            if (m.wanted_mark[q.group] == mark) continue;
            m.wanted_mark[q.group] = mark;
            // Culling went through the ancestors of what it asked for: they
            // are in use, whatever the (later) usage marks say, so making
            // room never evicts the parent of a group about to load.
            if (m.resident[q.group] != 0) {
                m.last_used[q.group] = frame_number;
            } else {
                todo.push_back(q);
            }
            // Asked for under a posed mesh's floor: it shows once loaded.
            if (m.posed && m.lay->root[q.group] == 0 && m.lay->depth[q.group] < m.floor) {
                m.aim = std::min(m.aim, m.lay->depth[q.group]);
                m.held_until = mark + k_keep_frames;
            }
            for (const u32 p : m.lay->links.parents_of(q.group)) {
                stack.push_back({q.mesh, p});
            }
        }
    }
    m_wanted.clear();
    // Posed meshes' floors, before loading: a group loaded under the floor
    // stays hidden, so what was asked for shows the update it loads.
    move_floors(frame_number);
    // This frame's loads, terminal groups and detail alike, stay within the
    // budget; the first load of a frame always goes, so a group larger than
    // the budget still loads (alone).
    u64 bytes = 0;
    u32 groups = 0;
    const u64 byte_budget = bytes_this_frame();
    const auto fits = [&](u64 size) {
        return groups == 0 || (groups < m_budget.groups_per_frame && bytes + size <= byte_budget);
    };
    // Terminal groups first: without them a mesh is not drawn (ready() stays
    // false, so neither culling path sees its instances). Many meshes added
    // at once take several frames, in the order they were added: once one
    // does not fit the budget, the rest wait (a mesh part loaded continues
    // next frame). A mesh the pool cannot hold yet does not block the rest.
    // While any terminal group waits for the budget, detail waits too.
    bool roots_full = false;
    usize still_pending = 0;
    for (usize k = 0; k < m_pending_roots.size(); ++k) {
        const u32 mi = m_pending_roots[k];
        MeshState& m = m_meshes[mi];
        bool all = true;
        bool no_room = false;
        for (u32 g = 0; g < m.lay->root.size(); ++g) {
            if (m.lay->root[g] == 0 || m.resident[g] != 0) continue;
            const u64 size = units_of(m, g) * k_unit;
            if (roots_full || !fits(size)) {
                roots_full = true;
                all = false;
                ++m_stats.waiting;
                continue;
            }
            if (load(cmd, m, mi, g, frame_number, pool_writable)) {
                bytes += size;
                ++groups;
            } else {
                all = false;
                ++m_stats.waiting;
                no_room = no_room || !m_room_capped;
                // Room was made but capped: keep it for this terminal group
                // next frame instead of handing it to detail now.
                roots_full = roots_full || m_room_capped;
            }
        }
        m.roots_loaded = all;
        if (!all) m_pending_roots[still_pending++] = mi;
        if (no_room && !m_roots_logged) {
            m_roots_logged = true;
            log_error("render", "the geometry pool cannot hold a mesh's coarsest level; it is not drawn "
                                "(raise the pool size)");
        }
    }
    m_pending_roots.resize(still_pending);

    std::sort(todo.begin(), todo.end(), [this](const Request& a, const Request& b) {
        const u32 da = m_meshes[a.mesh].lay->depth[a.group];
        const u32 db = m_meshes[b.mesh].lay->depth[b.group];
        return da != db ? da > db : (a.mesh != b.mesh ? a.mesh < b.mesh : a.group < b.group);
    });
    bool full = roots_full;
    for (const Request& r : todo) {
        MeshState& m = m_meshes[r.mesh];
        if (m.resident[r.group] != 0) continue; // a terminal group the loop above loaded
        const u64 size = units_of(m, r.group) * k_unit;
        bool parents_in = true;
        for (const u32 p : m.lay->links.parents_of(r.group)) {
            parents_in = parents_in && m.resident[p] != 0;
        }
        if (full || !m.roots_loaded || !parents_in || !fits(size)) {
            ++m_stats.waiting;
            continue;
        }
        if (load(cmd, m, r.mesh, r.group, frame_number, pool_writable)) {
            bytes += size;
            ++groups;
        } else if (m_room_capped) {
            ++m_stats.waiting; // made what room one load may this frame; smaller ones may fit
        } else {
            ++m_stats.waiting;
            full = true; // nothing old enough to evict: try again next frame
            if (!m_full_logged) {
                m_full_logged = true;
                log_warning("render", "the geometry pool is full of geometry in use; some detail waits "
                                      "(raise the pool size)");
            }
        }
    }

    m_stats.loaded_bytes = bytes;
    m_stats.budget_bytes = byte_budget;
    // Copies are timed once a megabyte has gone, over as many frames as
    // that takes (less is too short to time well, and a low budget still
    // gets timed again).
    if (m_copy_bytes >= (1u << 20)) {
        note_copy(m_copy_bytes, m_copy_ms);
        m_copy_bytes = 0;
        m_copy_ms = 0.0;
    }

    // Residency tables of meshes whose groups changed.
    std::vector<u32> table;
    usize kept_dirty = 0;
    for (usize k = 0; k < m_dirty.size(); ++k) {
        MeshState& m = m_meshes[m_dirty[k]];
        if (!m.live || !m.table_dirty || !m.listed_dirty) continue;
        m.listed_dirty = false; // (an id listed twice, removed and added again between updates: once)
        table.assign(m.resident.size(), gpu::k_not_resident);
        for (u32 g = 0; g < m.resident.size(); ++g) {
            if (m.shown[g] != 0) {
                table[g] = static_cast<u32>(m.pool_unit[g] * k_unit);
            }
        }
        const rhi::TransientMemory upload = cmd.upload_array(std::span<const u32>(table));
        if (upload.data == nullptr) {
            // Out of memory (the device is as good as lost): the GPU's table
            // no longer matches the pool, so nothing may draw this frame.
            m_tables_current = false;
            m.listed_dirty = true;
            m_dirty[kept_dirty++] = m_dirty[k]; // tried again next update
            continue;
        }
        cmd.barrier(m.table, rhi::ResourceState::copy_dest);
        cmd.copy_buffer(m.table, 0, upload.buffer, upload.offset, table.size() * 4);
        cmd.barrier(m.table, rhi::ResourceState::shader_read);
        m.table_dirty = false;
    }
    m_dirty.resize(kept_dirty);
    cmd.barrier(m_pool, rhi::ResourceState::shader_read);

    m_stats.used_bytes = m_alloc.used() * k_unit;
}

void GeometryStreamer::after_cull(rhi::CommandList& cmd, u32 slot, u64 frame_index) {
    cmd.barrier(m_requests, rhi::ResourceState::copy_source);
    cmd.copy_buffer(m_request_readback[slot % 3], 0, m_requests, 0, u64{k_request_capacity} * sizeof(gpu::Entry));
    m_request_asked[slot % 3] = m_added;
    ++m_culls_since_usage;
    const u32 groups = std::min(m_total_groups, m_usage_capacity);
    if (m_usage.valid() && m_usage_readback.valid() && m_usage_readback_frame == ~u64{0} &&
        m_culls_since_usage >= k_usage_interval && groups > 0) {
        cmd.barrier(m_usage, rhi::ResourceState::copy_source);
        cmd.copy_buffer(m_usage_readback, 0, m_usage, 0, u64{groups} * 4);
        m_usage_readback_frame = frame_index;
        m_usage_readback_groups = groups;
        m_culls_since_usage = 0;
    }
}

} // namespace giant::render
