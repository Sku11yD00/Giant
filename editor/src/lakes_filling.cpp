#include "lakes_filling.h"

#include "giant/world/hydrology.h"

#include <algorithm>
#include <cmath>
#include <utility>

namespace giant::editor {

namespace {
// A shore is traced this near the squares' sides (of a square's side; as WaterWake::leave).
constexpr double k_shore_within = 0.25;

// The volume a hollow holds standing at `level` (level_for_volume's, the other way round).
double volume_for_level(const world::BasinCurve& hollow, float level) {
    if (!(level < hollow.spill_level())) {
        return hollow.capacity();
    }
    double low = 0.0, high = hollow.capacity();
    for (int halved = 0; halved < 48; ++halved) {
        const double mid = 0.5 * (low + high);
        (world::level_for_volume(hollow, mid) < level ? low : high) = mid;
    }
    return 0.5 * (low + high);
}
} // namespace

void LakesFilling::set_settings(const Settings& settings) {
    m_settings = settings;
    m_settings.time_scale =
        std::isfinite(settings.time_scale) ? std::clamp(settings.time_scale, 1.0f, 100.0f) : 10.0f;
}

void LakesFilling::add(const world::Scene& scene, std::vector<WaterWake::Rising> rising) {
    if (scene.identity() != m_scene) {
        m_lakes.clear(); // (another scene's)
        m_scene = scene.identity();
    }
    if (m_lakes.empty()) {
        m_run_known = false;
    }
    for (WaterWake::Rising& r : rising) {
        if (r.hollow.levels.empty() || !(r.rise > 0.0f) || !(r.to > r.level)) {
            continue;
        }
        // (A lake of that name left before, gone since: this one in its place.)
        std::erase_if(m_lakes, [&](const Lake& l) { return l.rising.name == r.name; });
        Lake lake;
        lake.volume = volume_for_level(r.hollow, r.level);
        lake.full = volume_for_level(r.hollow, r.to);
        // What comes in: what raised it that fast over its area as left.
        lake.inflow = static_cast<double>(r.rise) * r.hollow.area.front();
        lake.written = lake.woken = r.level;
        lake.since = k_each;
        lake.rising = std::move(r);
        if (lake.full > lake.volume && lake.inflow > 0.0) {
            m_lakes.push_back(std::move(lake));
        }
    }
}

void LakesFilling::update(world::Scene& scene, PhysicsState& physics, double seconds, bool simulating,
                          bool awake) {
    // (Another run of the simulation too: a game loaded stops and starts it inside one frame,
    // and the game left behind's rise is not the loaded lake's of the same name.)
    if (!m_run_known) {
        m_run = physics.runs();
        m_run_known = true;
    }
    if (!simulating || scene.identity() != m_scene || physics.runs() != m_run) {
        m_lakes.clear();
        m_scene = scene.identity();
        m_run = physics.runs();
        return;
    }
    if (m_lakes.empty()) {
        return;
    }
    if (!m_settings.on) {
        m_lakes.clear(); // (as left)
        return;
    }
    if (awake) {
        return; // (the window's water is what moves now, and the scene's stays as it took it)
    }
    const double moved = std::isfinite(seconds) ? std::clamp(seconds, 0.0, 1.0) : 0.0;
    for (Lake& lake : m_lakes) {
        lake.volume = std::min(lake.full, lake.volume + lake.inflow * moved *
                                                            static_cast<double>(m_settings.time_scale));
        lake.since += moved;
    }
    m_since_write += moved;
    if (m_since_write < k_between) {
        return;
    }
    // One lake a frame, each in its turn: the first that rose a step, or is full.
    for (usize tried = 0; tried < m_lakes.size(); ++tried) {
        const usize at = (m_next + tried) % m_lakes.size();
        Lake& lake = m_lakes[at];
        // (Full once it stands as high as it will: a dip at that level that would fill yet is
        // the other water's.)
        float level = std::min(lake.rising.to, world::level_for_volume(lake.rising.hollow, lake.volume));
        const bool full = lake.volume >= lake.full || level >= lake.rising.to;
        level = full ? lake.rising.to : level;
        if ((!full && level < lake.written + k_step) || lake.since < k_each) {
            continue;
        }
        bool ours = true, raised = level <= lake.written; // (full with nothing more to write)
        if (!raised) {
            world::Pool pool;
            pool.seed = lake.rising.seed;
            pool.level = level;
            std::vector<world::WaterPoint> shore = world::basin_outline(
                lake.rising.ground, pool, k_shore_within * lake.rising.ground.spacing, k_shore_points);
            m_since_write = 0.0; // (raised or not: not tried again at once)
            lake.since = 0.0;
            const bool wake = full || level >= lake.woken + k_wake;
            if (shore.size() < 3) {
                ours = false; // (a shore that cannot be drawn: as it stands)
            } else if (physics.raise_left(scene, lake.rising.name, level, std::move(shore), wake)) {
                lake.written = level;
                lake.woken = wake ? level : lake.woken;
                raised = true;
                ++m_writes;
            } else {
                // Not now (a save has the lakes left out of the scene: tried again after), or
                // not ours any more (its author's, or gone).
                ours = std::ranges::any_of(physics.water_left(), [&](const world::Water& w) {
                    return w.name == lake.rising.name;
                });
            }
        }
        if (!ours || (full && raised)) {
            m_lakes.erase(m_lakes.begin() + static_cast<std::ptrdiff_t>(at));
            m_next = m_lakes.empty() ? 0 : at % m_lakes.size();
        } else {
            m_next = (at + 1) % m_lakes.size();
        }
        break;
    }
}

} // namespace giant::editor
