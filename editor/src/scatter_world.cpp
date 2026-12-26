#include "scatter_world.h"

#include <algorithm>
#include <cmath>

namespace giant::editor {

namespace {

u64 mix(u64 h, u64 v) {
    h ^= v + 0x9E3779B97F4A7C15ull + (h << 6) + (h >> 2);
    h ^= h >> 31;
    return h * 0xBF58476D1CE4E5B9ull;
}

// Changes kept for changed_since; past it the oldest go (a caller from before looks at every cell).
constexpr usize k_max_changes = 256;
// Cells an area may mark one by one; a larger change is everything's (every stamp changes).
constexpr double k_max_marked = 1u << 16;

} // namespace

ScatterWorld::ScatterWorld() = default;
ScatterWorld::~ScatterWorld() { m_jobs.wait(m_done); }

void ScatterWorld::take_made() {
    if (!m_in_flight) return;
    Features made;
    {
        const std::lock_guard lock(m_mutex);
        made = std::move(m_made);
    }
    if (made == nullptr) return;
    m_in_flight = false;
    m_features = std::move(made);
    note(m_pending, m_pending_all, m_reach);
    m_pending.clear();
}

void ScatterWorld::mark(std::span<const world::ScatterArea> areas, double reach) {
    if (areas.empty()) return;
    note(areas, false, reach);
}

void ScatterWorld::note(std::span<const world::ScatterArea> areas, bool all, double reach) {
    ++m_serial;
    bool everything = all;
    for (world::ScatterArea a : areas) {
        if (everything) break;
        a.from_x -= reach, a.from_z -= reach, a.to_x += reach, a.to_z += reach;
        const world::CellCoord lo = world::cell_of({a.from_x, 0.0, a.from_z}), hi = world::cell_of({a.to_x, 0.0, a.to_z});
        if ((double(hi.x) - lo.x + 1.0) * (double(hi.z) - lo.z + 1.0) > k_max_marked) {
            everything = true;
            break;
        }
        for (i64 z = lo.z; z <= hi.z; ++z) {
            for (i64 x = lo.x; x <= hi.x; ++x) m_marked[{static_cast<i32>(x), static_cast<i32>(z)}] = m_serial;
        }
        m_changes.push_back({a, m_serial});
    }
    if (everything || m_marked.size() > (usize{1} << 20)) {
        m_everything = m_serial;
        m_marked.clear();
        m_changes.clear();
        m_changes_from = m_serial;
    } else if (m_changes.size() > k_max_changes) {
        const usize drop = m_changes.size() - k_max_changes / 2;
        m_changes_from = m_changes[drop - 1].serial;
        m_changes.erase(m_changes.begin(), m_changes.begin() + static_cast<std::ptrdiff_t>(drop));
    }
}

void ScatterWorld::update(const world::Scene& scene, std::span<const world::ScatterLayer> layers) {
    // The layers may reach further than when the making in flight started (their placements are
    // made again with what is in now): its changes are grown by the furthest.
    if (m_in_flight) m_reach = std::max(m_reach, world::scatter_world_reach(layers));
    take_made();
    if (m_in_flight) return;
    if (!world::scatter_world_changed(m_seen, scene, layers)) {
        world::scatter_world_share(m_seen, scene, layers); // (an alike copy of a bake: a pointer to compare from now)
        return;
    }
    world::ScatterFeatureInputs inputs = world::scatter_feature_inputs(scene, layers);
    // Other kinds looked at (the layers changed): everything; else where the shapes differ. (A
    // layer keeping off paths, as any does by default, is no such kind: the paths' boxes say where.)
    const auto kinds = [](const world::ScatterFeatureInputs& i) {
        bool sea = false;
        for (const world::Water& w : i.water) sea = sea || w.kind == world::WaterKind::sea;
        return std::tuple{!i.water.empty(), i.looks && !i.lines.empty(), !i.places.empty(), sea};
    };
    m_pending_all = kinds(inputs) != kinds(m_seen);
    m_pending = world::scatter_world_changes(m_seen, inputs);
    m_reach = world::scatter_world_reach(layers);
    m_seen = inputs;
    m_in_flight = true;
    m_jobs.submit(m_done, [this, inputs = std::move(inputs)] {
        Features made = std::make_shared<const world::ScatterFeatures>(world::make_scatter_features(inputs));
        const std::lock_guard lock(m_mutex);
        m_made = std::move(made);
    });
}

void ScatterWorld::finish(const world::Scene& scene, std::span<const world::ScatterLayer> layers) {
    for (int k = 0; k < 2; ++k) { // (a change seen while one was being made is made next)
        update(scene, layers);
        m_jobs.wait(m_done);
        take_made();
    }
}

ScatterWorld::Features ScatterWorld::current(const world::Scene& scene, std::span<const world::ScatterLayer> layers) const {
    if (m_in_flight || world::scatter_world_changed(m_seen, scene, layers)) return nullptr;
    return m_features;
}

std::optional<std::vector<world::ScatterArea>> ScatterWorld::changed_since(u64 serial) const {
    if (serial < m_everything || serial < m_changes_from) return std::nullopt;
    std::vector<world::ScatterArea> out;
    for (const Change& c : m_changes) {
        if (c.serial > serial) out.push_back(c.area);
    }
    // (A change joined with older ones carries a newer serial: listed, as it should be.)
    return out;
}

u64 ScatterWorld::stamp(double x0, double z0, double x1, double z1) const {
    u64 newest = 0;
    if (!m_marked.empty()) {
        // The cells the box overlaps (its far edges are the next cells' near ones: not theirs).
        const world::CellCoord lo = world::cell_of({x0, 0.0, z0});
        const world::CellCoord hi = world::cell_of({std::nextafter(x1, x0), 0.0, std::nextafter(z1, z0)});
        for (i64 z = lo.z; z <= hi.z; ++z) {
            for (i64 x = lo.x; x <= hi.x; ++x) {
                const auto it = m_marked.find({static_cast<i32>(x), static_cast<i32>(z)});
                if (it != m_marked.end()) newest = std::max(newest, it->second);
            }
        }
    }
    return mix(mix(0x5CA77E2Du, m_everything), newest);
}

} // namespace giant::editor
