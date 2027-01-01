#include "tides.h"

#include <algorithm>
#include <cmath>

namespace giant::editor {
namespace {

// The highest sea that shows and has a tide.
const world::Water* tidal_sea(std::span<const world::Water> water) {
    const world::Water* sea = nullptr;
    for (const world::Water& w : water) {
        if (w.kind != world::WaterKind::sea || !w.visible || !(w.tide > 0.0f) || !std::isfinite(w.tide)) continue;
        if (sea == nullptr || w.level > sea->level) sea = &w;
    }
    return sea;
}

} // namespace

void Tides::update(std::span<const world::Water> water, const world::Clock& clock, double seconds, u64 scene) {
    const world::Water* sea = tidal_sea(water);
    if (sea == nullptr) {
        *this = {};
        return;
    }
    const double range = static_cast<double>(std::min(sea->tide, world::k_most_tide));
    const double to = 0.5 * range * world::tide_share(clock);
    const bool fresh = !m_started || scene != m_scene || sea->tide != m_range || static_cast<double>(sea->level) != m_level;
    if (fresh) {
        m_metres = to;
        m_wet = to;
        m_hours = clock.hours;
    }
    m_started = true;
    m_scene = scene;
    m_range = sea->tide;
    m_level = static_cast<double>(sea->level);
    const double most = k_most_speed * (std::isfinite(seconds) ? std::clamp(seconds, 0.0, 1.0) : 0.0);
    m_metres += std::clamp(to - m_metres, -most, most);
    double hours = clock.hours - m_hours;
    if (hours < 0.0) hours += 24.0; // (past midnight; set back by hand: dried)
    m_hours = clock.hours;
    m_wet = std::clamp(m_wet - k_dries * (std::isfinite(hours) ? hours : 0.0), m_metres, m_metres + k_most_left);
}

i64 Tides::step() const { return static_cast<i64>(std::lround(m_metres * 10.0)); }

std::span<const world::Water> Tides::moved(std::span<const world::Water> water, double by, std::vector<world::Water>& out) {
    const world::Water* sea = by != 0.0 ? tidal_sea(water) : nullptr;
    if (sea == nullptr) return water;
    out.assign(water.begin(), water.end());
    for (world::Water& w : out) {
        if (w.kind == world::WaterKind::sea) {
            if (w.tide > 0.0f) w.level = static_cast<float>(static_cast<double>(w.level) + by);
        } else if (world::tidal_river(w, *sea, water)) {
            for (world::RiverPoint& p : w.path) {
                p.level = static_cast<float>(world::tidal_level(static_cast<double>(p.level), static_cast<double>(sea->level), by));
            }
        }
    }
    return out;
}

} // namespace giant::editor
