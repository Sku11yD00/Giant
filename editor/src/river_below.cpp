#include "river_below.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <optional>

namespace giant::editor {

namespace {

// A stretch of the river's model: about the river's width, this at least.
constexpr double k_stretch_least = 4.0;
// The scene's river is changed this often at most, when a level moved this much.
constexpr double k_write_seconds = 0.1;
constexpr float k_write_level = 0.01f;
// A river's depth as saved is taken as this at least (its bed read off the
// ground under its middle).
constexpr float k_depth_least = 0.05f;
// A dry stretch's surface lies this far under its ground (not on it).
constexpr float k_dry_under = 0.1f;
// The step from the river as saved to the river as it runs: this far above the window's side.
constexpr double k_step_above = 0.01;
// Back to all its flow within this: run as saved again.
constexpr double k_settled = 0.99;

world::RiverPoint between(const world::RiverPoint& a, const world::RiverPoint& b, double t) {
    world::RiverPoint p;
    p.x = a.x + t * (b.x - a.x);
    p.z = a.z + t * (b.z - a.z);
    p.width = a.width + static_cast<float>(t) * (b.width - a.width);
    p.level = a.level + static_cast<float>(t) * (b.level - a.level);
    return p;
}

} // namespace

void RiverBelow::set_settings(const Settings& settings) {
    m_settings = settings;
    m_settings.time_scale =
        std::isfinite(settings.time_scale) ? std::clamp(settings.time_scale, 1.0f, 100.0f) : 10.0f;
}

double RiverBelow::flow_below() const {
    return running() && m_network.size() > 0 && m_flow > 0.0 ? m_network.flow(0) / m_flow : 1.0;
}

double RiverBelow::flow_at(usize point) const {
    if (!running() || !(m_flow > 0.0) || point < m_first) return 1.0;
    const double flow = point > m_first ? (point - m_first - 1 < m_network.size() ? m_network.flow(point - m_first - 1) : 0.0)
                                        : m_let_in * m_flow;
    return std::clamp(flow / m_flow, 0.0, 1.0);
}

double RiverBelow::flow_at_end() const {
    return running() && m_network.size() > 0 && m_flow > 0.0
               ? m_network.flow(m_network.size() - 1) / m_flow
               : 1.0;
}

void RiverBelow::begin(world::Scene& scene, const world::Water& river,
                       const WaterWake::Outflow& out, u64 wake) {
    m_name.clear();
    const std::vector<world::RiverPoint>& saved = river.path;
    if (saved.size() < 2) {
        return;
    }
    // Where it leaves the window, on its path as saved (the window may
    // have been woken on it as it ran: more points).
    usize after = 1;
    double along = 0.0, nearest = std::numeric_limits<double>::max();
    for (usize k = 1; k < saved.size(); ++k) {
        const double ax = saved[k - 1].x, az = saved[k - 1].z;
        const double dx = saved[k].x - ax, dz = saved[k].z - az;
        const double length2 = dx * dx + dz * dz;
        const double t = length2 > 0.0
                             ? std::clamp(((out.x - ax) * dx + (out.z - az) * dz) / length2, 0.0, 1.0)
                             : 0.0;
        const double px = ax + t * dx - out.x, pz = az + t * dz - out.z;
        if (px * px + pz * pz < nearest) {
            nearest = px * px + pz * pz;
            after = k;
            along = t;
        }
    }
    // The path as saved down to the window's side, then in stretches.
    m_path.assign(saved.begin(), saved.begin() + static_cast<std::ptrdiff_t>(after));
    const world::RiverPoint side = between(saved[after - 1], saved[after], along);
    // (A point as saved a centimetre above the side, inside the window: the river above stays
    // as it is right up to it, and the step down to a dry bed is where the window's own water is
    // drawn instead.)
    const double above = std::hypot(side.x - saved[after - 1].x, side.z - saved[after - 1].z);
    if (above > 2.0 * k_step_above) {
        m_path.push_back(between(saved[after - 1], saved[after], along * (1.0 - k_step_above / above)));
    }
    m_first = m_path.size();
    m_path.push_back(side);
    double left = 0.0; // the river's length below the side
    {
        const world::RiverPoint* from = &side;
        for (usize k = after; k < saved.size(); from = &saved[k++]) {
            left += std::hypot(saved[k].x - from->x, saved[k].z - from->z);
        }
    }
    const usize used = m_path.size() + (saved.size() - after);
    const usize room = used < world::k_max_water_points ? world::k_max_water_points - used : 0;
    const double stretch = std::max({k_stretch_least, static_cast<double>(side.width),
                                     left / static_cast<double>(std::max<usize>(room, 1))});
    world::RiverPoint from = side;
    for (usize k = after; k < saved.size(); ++k) {
        const double length = std::hypot(saved[k].x - from.x, saved[k].z - from.z);
        const u32 parts = static_cast<u32>(std::ceil(length / stretch));
        for (u32 part = 1; part < parts; ++part) {
            m_path.push_back(between(from, saved[k], static_cast<double>(part) / parts));
        }
        if (length > 0.0 || k + 1 == saved.size()) {
            m_path.push_back(saved[k]);
        }
        from = saved[k];
    }
    if (m_path.size() < m_first + 2 || m_path.size() > world::k_max_water_points) {
        return;
    }
    // Each point's depth as saved, and the river's flow at the side.
    m_depth.resize(m_path.size());
    for (usize k = 0; k < m_path.size(); ++k) {
        const std::optional<double> ground = scene.terrain.height_at(m_path[k].x, m_path[k].z);
        m_depth[k] = ground ? std::max(m_path[k].level - static_cast<float>(*ground), k_depth_least)
                            : k_depth_least;
    }
    m_flow = static_cast<double>(river.flow) * static_cast<double>(side.width) *
             static_cast<double>(m_depth[m_first]);
    if (!(m_flow > 0.0)) {
        return;
    }
    std::vector<world::Reach> reaches(m_path.size() - 1 - m_first);
    for (usize r = 0; r < reaches.size(); ++r) {
        const world::RiverPoint& a = m_path[m_first + r];
        const world::RiverPoint& b = m_path[m_first + r + 1];
        reaches[r].length = std::max(std::hypot(b.x - a.x, b.z - a.z), 0.01);
        reaches[r].drop = std::max(static_cast<double>(a.level - b.level), 0.0);
        reaches[r].next = r + 1 < reaches.size() ? static_cast<i32>(r + 1) : world::k_drains_off;
        reaches[r].base_flow = m_flow;
        reaches[r].width = std::max(0.5 * static_cast<double>(a.width + b.width), 0.5);
    }
    m_network = world::RiverNetwork(std::move(reaches));
    m_name = river.name;
    m_saved = saved;
    m_scene = scene.identity();
    m_wake = wake;
    m_held = false;
    m_running = m_path;
    m_written.clear();
    m_since_write = k_write_seconds; // (the first change at once)
}

// As saved again, and the window's side with it.
void RiverBelow::end(world::Scene& scene, PhysicsState& physics, WaterWake& wake) {
    if (running()) {
        physics.settle_river(scene, m_name);
        if (wake.outflow() != nullptr && m_wake == wake.wakes()) {
            wake.lower_outflow(0.0f);
        }
        wake.follow(scene);
    }
    m_name.clear();
    m_held = false;
}

// The river's levels now, given to the scene when they have moved enough.
// False: the river is no longer ours to run.
bool RiverBelow::write(world::Scene& scene, PhysicsState& physics, WaterWake& wake, bool ours) {
    float moved = 0.0f;
    for (usize k = m_first; k < m_path.size(); ++k) {
        // What comes down to the point: the stretch above it; at the side, what is let in.
        const double flow = k > m_first ? m_network.flow(k - m_first - 1) : m_let_in * m_flow;
        const float part = static_cast<float>(std::clamp(flow / m_flow, 0.0, 1.0));
        const float shallower = 1.0f - std::pow(part, 0.6f);
        m_running[k].level = m_path[k].level - m_depth[k] * shallower - k_dry_under * (1.0f - part);
        // (Nothing given yet: against the river as saved, which the scene has.)
        const float had = m_written.empty() ? m_path[k].level : m_written[k].level;
        moved = std::max(moved, std::abs(m_running[k].level - had));
    }
    if (moved < k_write_level || m_since_write < k_write_seconds) {
        return true;
    }
    if (m_written.empty()) {
        // The first: only if the scene's river is still the one this was cut from.
        const auto river = std::ranges::find_if(scene.water, [&](const world::Water& w) {
            return w.kind == world::WaterKind::river && w.name == m_name;
        });
        if (river == scene.water.end() || river->path != m_saved) {
            return false;
        }
    }
    if (!physics.run_river(scene, m_name, m_running)) {
        return false;
    }
    m_written = m_running;
    m_since_write = 0.0;
    ++m_writes;
    wake.follow(scene);
    if (ours) {
        // The window's water at its side stands as the river beyond it.
        wake.lower_outflow(m_path[m_first].level - m_running[m_first].level);
    }
    return true;
}

void RiverBelow::update(world::Scene& scene, PhysicsState& physics, WaterWake& wake,
                        double seconds, bool simulating) {
    if (!simulating || scene.identity() != m_scene) {
        // Stopped, or another scene: the physics has put the river back (or it is gone).
        m_name.clear();
        m_held = false;
        m_scene = scene.identity();
        m_refused = 0;
        if (!simulating) {
            return;
        }
    }
    if (!m_settings.on) {
        end(scene, physics, wake);
        return;
    }
    // Ours still? (Stopped and started, or its author changed it: not.)
    if (running() && !m_written.empty() && physics.river_as_saved(m_name) == nullptr) {
        m_name.clear();
        m_held = false;
    }
    const WaterWake::Outflow* out = wake.outflow();
    if (out != nullptr && out->running < 1.0 && wake.body() < scene.water.size() &&
        (!running() || m_wake != wake.wakes()) && m_refused != wake.wakes()) {
        // A window in a river holding some of it back: from its side on down.
        end(scene, physics, wake); // (another place, or another river: as saved first)
        begin(scene, scene.water[wake.body()], *out, wake.wakes());
        if (!running()) {
            m_refused = wake.wakes(); // (a river it cannot run: not tried again each frame)
        }
    }
    if (!running()) {
        return;
    }
    const bool ours = out != nullptr && m_wake == wake.wakes();
    m_let_in = ours ? out->running : 1.0;
    if (ours) {
        m_network.hold_inflow(0, m_flow * m_let_in);
        m_held = true;
    } else if (m_held) {
        m_network.release_inflow(0); // (the window sleeps: the river runs through again)
        m_held = false;
    }
    const double moved = std::isfinite(seconds) ? std::clamp(seconds, 0.0, 1.0) : 0.0;
    m_network.step(moved * static_cast<double>(m_settings.time_scale));
    m_since_write += moved;
    // All its flow again, everywhere, and nothing holding any back: as saved.
    bool settled = m_let_in >= 1.0;
    for (usize r = 0; settled && r < m_network.size(); ++r) {
        settled = m_network.flow(r) >= k_settled * m_flow;
    }
    if (settled) {
        end(scene, physics, wake);
        return;
    }
    if (!write(scene, physics, wake, ours)) {
        // Not ours any more (its author's, or gone): let be, the window's side as it was.
        physics.settle_river(scene, m_name);
        if (ours) {
            wake.lower_outflow(0.0f);
        }
        m_name.clear();
        m_held = false;
    }
}

} // namespace giant::editor
