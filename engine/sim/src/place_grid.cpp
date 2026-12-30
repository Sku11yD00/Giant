#include "giant/sim/place_grid.h"

#include <algorithm>
#include <cmath>

namespace giant::sim {

PlaceGrid::Cell PlaceGrid::cell_at(u32 level, double x, double z) {
    const auto along = [&](double v) {
        const double c = std::floor(v / side(level));
        return std::isfinite(c) ? static_cast<i64>(std::clamp(c, -1e15, 1e15)) : i64{0};
    };
    return {along(x), along(z)};
}

void PlaceGrid::put(u64 id, const DVec3& at, double reach) {
    Where to;
    while (to.level < k_levels && !(reach <= side(to.level))) ++to.level;
    if (to.level < k_levels) to.cell = cell_at(to.level, at.x, at.z);
    const Place place{id, at.x, at.z, reach};
    const auto it = m_of.find(id);
    if (it != m_of.end()) {
        if (it->second.level == to.level && it->second.cell == to.cell) {
            std::vector<Place>& places = to.level < k_levels ? m_levels[to.level].at(to.cell) : m_wide;
            for (Place& p : places) {
                if (p.id == id) p = place;
            }
            return;
        }
        drop(id);
    }
    (to.level < k_levels ? m_levels[to.level][to.cell] : m_wide).push_back(place);
    m_of[id] = to;
}

void PlaceGrid::drop(u64 id) {
    const auto it = m_of.find(id);
    if (it == m_of.end()) return;
    const Where from = it->second;
    m_of.erase(it);
    const auto take = [&](std::vector<Place>& places) {
        const auto p = std::find_if(places.begin(), places.end(), [&](const Place& q) { return q.id == id; });
        *p = places.back();
        places.pop_back();
    };
    if (from.level == k_levels) {
        take(m_wide);
        return;
    }
    const auto cell = m_levels[from.level].find(from.cell);
    take(cell->second);
    if (cell->second.empty()) m_levels[from.level].erase(cell);
}

void PlaceGrid::clear() {
    for (auto& level : m_levels) level.clear();
    m_wide.clear();
    m_of.clear();
}

bool PlaceGrid::in(const std::vector<Place>& places, const DVec3& at) {
    return std::any_of(places.begin(), places.end(), [&](const Place& p) { return p.holds(at); });
}

bool PlaceGrid::any(const DVec3& at) const {
    if (m_of.empty()) return false;
    if (in(m_wide, at)) return true;
    for (u32 level = 0; level < k_levels; ++level) {
        if (m_levels[level].empty()) continue;
        const Cell c = cell_at(level, at.x, at.z);
        // (Its own cell first: most often there.)
        for (const auto& [dx, dz] : {std::pair{0, 0}, {-1, 0}, {1, 0}, {0, -1}, {0, 1}, {-1, -1}, {1, -1}, {-1, 1}, {1, 1}}) {
            const auto it = m_levels[level].find({c.x + dx, c.z + dz});
            if (it != m_levels[level].end() && in(it->second, at)) return true;
        }
    }
    return false;
}

} // namespace giant::sim
