#include "water_wake.h"

#include "giant/world/terrain_brush.h"
#include "giant/world/water.h"

#include <algorithm>
#include <array>
#include <cmath>

namespace giant::editor {

namespace {

// The ground under a cell with none: standing far out of any water.
constexpr float k_no_ground = 1000.0f;
// A corner of the surface given to the physics that is dry whatever is by it.
constexpr float k_dry = -1.0e6f;
// Frames the physics keeps the last surface read with no new one.
constexpr u32 k_frames_unread = 8;

// The lake or river at (x, z) (the sea's is the renderer's own).
std::optional<world::WaterHere> body_at(const world::Scene& scene, double x, double z) {
    std::optional<world::WaterHere> here = world::water_at(scene.water, x, z);
    if (here && (here->water == nullptr || here->water->kind == world::WaterKind::sea)) {
        here.reset();
    }
    return here;
}

// How much a dent changed the ground at (x, z) as the terrain gives it:
// its change at the four samples round the point, blended as
// Terrain::height_at blends them (two triangles a square, meeting on its
// (0, 0)-(1, 1) diagonal), so the ground before it is exactly the ground
// now less this.
float sampled_offset(const PhysicsState::DentMark& mark, double spacing, double x, double z) {
    const double cu = std::cos(static_cast<double>(mark.dent.yaw));
    const double su = std::sin(static_cast<double>(mark.dent.yaw));
    const auto at = [&](double sx, double sz) {
        const double dx = sx - mark.x, dz = sz - mark.z;
        return static_cast<double>(
            world::dent_offset(mark.dent, dx * cu + dz * su, dz * cu - dx * su));
    };
    const double fu = std::floor(x / spacing), fv = std::floor(z / spacing);
    const double a = x / spacing - fu, b = z / spacing - fv;
    const double x0 = fu * spacing, z0 = fv * spacing;
    const double h00 = at(x0, z0), h10 = at(x0 + spacing, z0);
    const double h01 = at(x0, z0 + spacing), h11 = at(x0 + spacing, z0 + spacing);
    return static_cast<float>(b >= a ? h00 + a * (h11 - h01) + b * (h01 - h00)
                                     : h00 + a * (h10 - h00) + b * (h11 - h10));
}

// Its look as WaterMeshes numbers them: the visible bodies' in the scene's order.
u32 look_of(const world::Scene& scene, const world::Water* water) {
    u32 look = 0;
    for (const world::Water& w : scene.water) {
        if (&w == water) {
            return look < render::k_max_water_looks
                       ? look
                       : 0u; // (past the looks: the first's, as WaterMeshes)
        }
        look += w.visible ? 1u : 0u;
    }
    return 0;
}

} // namespace

void WaterWake::set_settings(const Settings& settings) {
    Settings s = settings;
    s.spacing = std::isfinite(s.spacing) ? std::clamp(s.spacing, 0.0f, 16.0f) : 0.0f;
    s.cells = std::clamp(s.cells, 32u, render::k_water_sim_cells);
    s.sponge = std::clamp(s.sponge, 1u, 16u);
    s.pull = std::isfinite(s.pull) ? std::clamp(s.pull, 0.1f, 100.0f) : 10.0f;
    s.max_speed = std::isfinite(s.max_speed) ? std::clamp(s.max_speed, 1.0f, 100.0f) : 10.0f;
    s.max_steps = std::clamp(s.max_steps, 1u, 64u);
    m_settings = s;
}

void WaterWake::clear() {
    m_grid.reset();
    m_water.clear();
    m_bed.clear();
    m_lift.clear();
    m_next_lift.clear();
    m_input.on = false;
    m_input.grid = nullptr;
    m_input.lift = {};
    m_input.bed = {};
}

void WaterWake::float_on(sim::PhysicsWorld& physics, render::WaterSimSurface* surface) {
    if (!awake() || (physics.has_moving_water() && m_floated != m_wakes)) {
        if (physics.has_moving_water()) {
            physics.set_moving_water(nullptr); // (asleep, or another window's)
        }
        if (!awake()) {
            return;
        }
    }
    if (surface == nullptr || surface->start != m_wakes) {
        // None new: the last one stays a few frames, then the scene's water
        // again (the window moves on unseen: better the lake than a
        // surface that stands still).
        if (physics.has_moving_water() && ++m_unread > k_frames_unread) {
            physics.set_moving_water(nullptr);
        }
        return;
    }
    m_unread = 0;
    // Corners over no ground at all (a tile not there) are dry, not water
    // standing on the height its cells were given.
    for (float& level : surface->level) {
        if (level > 0.5f * k_no_ground) {
            level = k_dry;
        }
    }
    sim::PhysicsWorld::MovingWater window;
    window.x = m_origin.x;
    window.z = m_origin.z;
    window.base = m_origin.y;
    window.spacing = surface->spacing;
    window.across = surface->across;
    window.down = surface->down;
    window.level = surface->level;
    window.flow_x = surface->flow_x;
    window.flow_z = surface->flow_z;
    window.water = m_body;
    physics.set_moving_water(&window);
    m_floated = m_wakes;
}

std::optional<WaterMeshes::Cut> WaterWake::cut() const {
    if (!m_grid) {
        return std::nullopt;
    }
    const double s = m_grid->spacing();
    return WaterMeshes::Cut{m_origin.x, m_origin.z, m_origin.x + s * m_grid->width(),
                            m_origin.z + s * m_grid->height()};
}

void WaterWake::update(const world::Scene& scene, std::span<const PhysicsState::DentMark> dents,
                       std::span<const FootfallState::FootNow> feet, double seconds,
                       bool simulating) {
    if (!simulating || !m_settings.on || scene.identity() != m_scene ||
        (m_grid && !std::ranges::equal(scene.water, m_water))) {
        clear();
        m_scene = scene.identity();
        if (!simulating || !m_settings.on) {
            return;
        }
    }
    for (const PhysicsState::DentMark& mark : dents) {
        if (m_grid) {
            const auto c = cut();
            const double reach = world::dent_reach(mark.dent);
            if (mark.x + reach > c->x0 && mark.x - reach < c->x1 && mark.z + reach > c->z0 &&
                mark.z - reach < c->z1) {
                dent_inside(scene, mark);
            } else if (body_at(scene, mark.x, mark.z)) {
                ++m_outside;
            }
            continue;
        }
        // In or beside water: its middle, or round its rim.
        const double reach = world::dent_reach(mark.dent);
        std::optional<world::WaterHere> here = body_at(scene, mark.x, mark.z);
        for (int k = 0; k < 8 && !here; ++k) {
            const double a = 0.785398163 * k;
            here = body_at(scene, mark.x + reach * std::cos(a), mark.z + reach * std::sin(a));
        }
        if (here) {
            wake(scene, mark, *here);
        }
    }
    if (!m_grid) {
        m_input.on = false;
        return;
    }
    stand(feet);
    m_input.on = true;
    m_input.seconds = std::isfinite(seconds) ? std::max(seconds, 0.0) : 0.0;
    m_input.max_speed = m_settings.max_speed;
    m_input.max_steps = m_settings.max_steps;
}

void WaterWake::wake(const world::Scene& scene, const PhysicsState::DentMark& mark,
                     const world::WaterHere& here) {
    const double radius = mark.dent.radius;
    const double reach = world::dent_reach(mark.dent);
    const float spacing = m_settings.spacing > 0.0f
                              ? m_settings.spacing
                              : std::clamp(static_cast<float>(radius / 4.0), 0.5f, 4.0f);
    const u32 n = m_settings.cells;
    auto grid = std::make_unique<ShallowWater>(n, n, spacing);
    const double side = static_cast<double>(spacing) * n;
    m_origin = {mark.x - 0.5 * side, static_cast<double>(here.level), mark.z - 0.5 * side};
    std::vector<float> flow_x(grid->cells(), 0.0f), flow_z(grid->cells(), 0.0f);
    const u32 sponge = std::min(m_settings.sponge, n / 4);
    // Only the bodies that reach the window are looked at (the sea's is the
    // renderer's own); none hidden.
    std::vector<world::Water> near;
    struct Bounds {
        double x0, z0, x1, z1;
    };
    std::vector<Bounds> near_bounds;
    for (const world::Water& w : scene.water) {
        double x0 = 0.0, z0 = 0.0, x1 = 0.0, z1 = 0.0;
        if (w.visible && w.kind != world::WaterKind::sea &&
            world::water_bounds(w, x0, z0, x1, z1) && x1 >= m_origin.x && x0 <= m_origin.x + side &&
            z1 >= m_origin.z && z0 <= m_origin.z + side) {
            near.push_back(w);
            near_bounds.push_back({x0, z0, x1, z1});
        }
    }
    // The water at a cell's middle: looked up on corners of blocks of
    // k_block cells first; a block whose corners all lie in the same still
    // water (a lake's middle) takes it without looking again, the rest (a
    // shore, a river) cell by cell. A wake is one frame's work: this keeps it
    // a few milliseconds.
    constexpr u32 k_block = 4;
    // A lake's shore crossed along each row of cell middles, once: a cell is in
    // it when an odd number of crossings lie past it (as water_at tells it,
    // without walking the outline for every cell).
    std::vector<std::vector<double>> crossings(near.size() * n);
    for (usize k = 0; k < near.size(); ++k) {
        const std::vector<world::WaterPoint>& shore = near[k].outline;
        if (near[k].kind != world::WaterKind::lake || shore.size() < 3) {
            continue;
        }
        for (u32 j = 0; j < n; ++j) {
            const double z = m_origin.z + (j + 0.5) * spacing;
            std::vector<double>& row = crossings[k * n + j];
            for (usize e = 0, f = shore.size() - 1; e < shore.size(); f = e++) {
                const world::WaterPoint& a = shore[e];
                const world::WaterPoint& b = shore[f];
                if ((a.z > z) != (b.z > z)) {
                    row.push_back(a.x + (z - a.z) / (b.z - a.z) * (b.x - a.x));
                }
            }
            std::sort(row.begin(), row.end());
        }
    }
    const auto look_up = [&](u32 i, u32 j) -> std::optional<world::WaterHere> {
        const double x = m_origin.x + (i + 0.5) * spacing;
        const double z = m_origin.z + (j + 0.5) * spacing;
        std::optional<world::WaterHere> best;
        for (usize k = 0; k < near.size(); ++k) {
            const Bounds& b = near_bounds[k];
            if (x < b.x0 || x > b.x1 || z < b.z0 || z > b.z1) {
                continue; // (dry, without walking its outline)
            }
            std::optional<world::WaterHere> found;
            if (near[k].kind == world::WaterKind::lake) {
                const std::vector<double>& row = crossings[k * n + j];
                const auto past = row.end() - std::upper_bound(row.begin(), row.end(), x);
                if (past % 2 == 1) {
                    found = world::WaterHere{&near[k], near[k].level};
                }
            } else {
                found = world::water_at(std::span<const world::Water>(&near[k], 1), x, z);
            }
            if (found && (!best || found->level > best->level)) { // (the highest, as water_at)
                best = found;
            }
        }
        return best;
    };
    const u32 corners = n / k_block + 1;
    std::vector<std::optional<world::WaterHere>> corner(static_cast<usize>(corners) * corners);
    for (u32 b = 0; b < corners; ++b) {
        for (u32 a = 0; a < corners; ++a) {
            corner[static_cast<usize>(b) * corners + a] =
                look_up(std::min(a * k_block, n - 1), std::min(b * k_block, n - 1));
        }
    }
    const auto still_same = [](const std::optional<world::WaterHere>& p,
                               const std::optional<world::WaterHere>& q) {
        return p && q && p->water == q->water && p->level == q->level && p->flow_x == 0.0f &&
               p->flow_z == 0.0f && q->flow_x == 0.0f && q->flow_z == 0.0f;
    };
    for (u32 j = 0; j < n; ++j) {
        for (u32 i = 0; i < n; ++i) {
            const usize c = grid->cell(i, j);
            const double x = m_origin.x + (i + 0.5) * spacing;
            const double z = m_origin.z + (j + 0.5) * spacing;
            const std::optional<double> ground = scene.terrain.height_at(x, z);
            const float now = ground ? static_cast<float>(*ground - m_origin.y) : k_no_ground;
            grid->bed()[c] = now;
            const u32 a = i / k_block, b = j / k_block;
            const auto& c00 = corner[static_cast<usize>(b) * corners + a];
            const bool block_still =
                (b + 1) < corners && (a + 1) < corners &&
                still_same(c00, corner[static_cast<usize>(b) * corners + a + 1]) &&
                still_same(c00, corner[static_cast<usize>(b + 1) * corners + a]) &&
                still_same(c00, corner[static_cast<usize>(b + 1) * corners + a + 1]);
            const std::optional<world::WaterHere> w = block_still ? c00 : look_up(i, j);
            if (!w) {
                continue;
            }
            // The ground before the dent: the water stood on that.
            const double dx = x - mark.x, dz = z - mark.z;
            const double past = reach + 2.0 * scene.terrain.spacing(); // (the dent's triangles)
            const float before = now - (dx * dx + dz * dz <= past * past
                                            ? sampled_offset(mark, scene.terrain.spacing(), x, z)
                                            : 0.0f);
            const float level = static_cast<float>(w->level - m_origin.y);
            grid->depth()[c] = std::max(level - before, 0.0f);
            flow_x[c] = w->flow_x;
            flow_z[c] = w->flow_z;
            const u32 in = std::min(std::min(i, j), std::min(n - 1 - i, n - 1 - j));
            if (in < sponge) {
                const float out = 1.0f - static_cast<float>(in) / static_cast<float>(sponge);
                grid->hold()[c] = level;
                grid->hold_rate()[c] = m_settings.pull * out * out;
            }
        }
    }
    // A river starts at its flow; held higher upstream than down at the
    // window's edge, its slope keeps it running (the sponge itself calms it).
    grid->set_velocity(flow_x, flow_z);
    m_grid = std::move(grid);
    m_water = scene.water; // (changed while awake: it sleeps)
    m_bed = m_grid->bed();
    m_lift.assign(m_grid->cells(), 0.0f);
    m_next_lift = m_lift;
    ++m_wakes;
    m_input = {};
    m_input.start = m_wakes;
    m_input.grid = m_grid.get();
    m_input.origin = m_origin;
    m_input.look = look_of(scene, here.water);
    m_body = static_cast<u32>(here.water - scene.water.data());
    m_input.lift = m_lift;
    m_input.bed = m_bed;
}

void WaterWake::dent_inside(const world::Scene& scene, const PhysicsState::DentMark& mark) {
    const double s = m_grid->spacing();
    const double reach = world::dent_reach(mark.dent);
    const u32 n = m_grid->width();
    const auto first = [&](double at) {
        return static_cast<u32>(std::clamp(std::floor(at / s), 0.0, static_cast<double>(n - 1)));
    };
    const u32 i0 = first(mark.x - reach - m_origin.x), i1 = first(mark.x + reach - m_origin.x);
    const u32 j0 = first(mark.z - reach - m_origin.z), j1 = first(mark.z + reach - m_origin.z);
    for (u32 j = j0; j <= j1; ++j) {
        for (u32 i = i0; i <= i1; ++i) {
            const std::optional<double> ground =
                scene.terrain.height_at(m_origin.x + (i + 0.5) * s, m_origin.z + (j + 0.5) * s);
            m_bed[m_grid->cell(i, j)] =
                ground ? static_cast<float>(*ground - m_origin.y) : k_no_ground;
        }
    }
    m_input.bed = m_bed;
    ++m_input.bed_version;
}

void WaterWake::stand(std::span<const FootfallState::FootNow> feet) {
    std::fill(m_next_lift.begin(), m_next_lift.end(), 0.0f);
    const double s = m_grid->spacing();
    const u32 n = m_grid->width();
    // The water's level as woken is 0 here: a leg stands out of it by half a metre.
    constexpr float k_over = 0.5f;
    for (const FootfallState::FootNow& f : feet) {
        const double half_length = f.half_width * std::max(1.0f, f.stretch);
        const double reach = half_length;
        // Its sole about a quarter of its width under the ankle; lifted out
        // of the water (as it was woken), it stands in none.
        const double sole = f.at.y - 0.5 * f.half_width;
        if (!(f.half_width > 0.0) || sole > m_origin.y + 0.05) {
            continue;
        }
        // Its length's way (yaw: from +z toward +x).
        const double lx = std::sin(static_cast<double>(f.yaw)),
                     lz = std::cos(static_cast<double>(f.yaw));
        const double fx = f.at.x - m_origin.x, fz = f.at.z - m_origin.z;
        const auto cell_of = [&](double at) { return static_cast<i64>(std::floor(at / s)); };
        const i64 i0 = std::max<i64>(cell_of(fx - reach), 0),
                  i1 = std::min<i64>(cell_of(fx + reach), n - 1);
        const i64 j0 = std::max<i64>(cell_of(fz - reach), 0),
                  j1 = std::min<i64>(cell_of(fz + reach), n - 1);
        for (i64 j = j0; j <= j1; ++j) {
            for (i64 i = i0; i <= i1; ++i) {
                const double dx = (static_cast<double>(i) + 0.5) * s - fx;
                const double dz = (static_cast<double>(j) + 0.5) * s - fz;
                const double along = (dx * lx + dz * lz) / half_length;
                const double across = (dz * lx - dx * lz) / f.half_width;
                if (along * along + across * across > 1.0) {
                    continue;
                }
                const usize c = m_grid->cell(static_cast<u32>(i), static_cast<u32>(j));
                m_next_lift[c] = std::max(m_next_lift[c], std::max(k_over - m_bed[c], 0.0f));
            }
        }
    }
    if (m_next_lift != m_lift) {
        m_lift.swap(m_next_lift);
        m_input.lift = m_lift;
        ++m_input.lift_version;
    }
}

} // namespace giant::editor
