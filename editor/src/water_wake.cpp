#include "water_wake.h"

#include "giant/world/hydrology.h"
#include "giant/world/terrain_brush.h"
#include "giant/world/water.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <string>

namespace giant::editor {

namespace {

// The ground under a cell with none: standing far out of any water.
constexpr float k_no_ground = 1000.0f;
// A corner of the surface given to the physics that is dry whatever is by it.
constexpr float k_dry = -1.0e6f;
// Seconds of the game's clock between two looks at whether it is still.
constexpr double k_compare_seconds = 0.5;
// What it leaves: water this deep at least...
constexpr float k_left_depth = 0.05f;
// ...where the scene's own water stands more than this under it (or not at
// all). Squares whose levels are further apart than this are not one lake
// (two ponds a step apart), and a lake left beside the scene's water
// within this of its level stands at that water's level exactly.
constexpr double k_left_under = 0.1;
// A river covers what stands this far over it too: running water heaps up over a hole in its
// bed and behind a bend by its speed (2 m/s is 0.2 m), which is the river still, not a pool
// lying on it.
constexpr double k_left_under_river = 0.5;
// A corner of the surface with no wet cell round it is written half a
// metre under its ground (water_sim_mesh.slang): wet when over half of that.
constexpr float k_corner_dry = 0.25f;
// Thin water (under WaterWake::k_film) keeps the window awake this long (s) past its deeper
// water lying still, no longer.
constexpr double k_film_seconds = 30.0;
// What the hole takes counts from this much of the river's flow.
constexpr double k_taking_least = 0.1;
// A river carrying under this (m^3/s) is not run dry by what a hole takes
// (water rocking in the hole would be more than it brings).
constexpr double k_river_least = 0.5;
// Ground counts as struck (the hole's) where a dent lowered it this much.
constexpr float k_hole_least = 0.01f;
// The held cells lowered with the river beyond: those within this many of
// its widths of where it leaves, along the side.
constexpr double k_out_widths = 3.0;

// A lake left counts as rising still from this (m/s; under still_level, or
// the window would not have slept).
constexpr double k_rising_least = 0.0005;
// Ground sliding this far a pass in some cell (metres) keeps the window awake.
constexpr float k_slump_still = 0.002f;
// A river's window is as rough as keeps the river at its flow (Manning's n), within these.
// (A slow river down steep ground wants a great deal: 1 in 20, 1 m deep at 0.5 m/s is 0.45.)
constexpr double k_rough_least = 0.01, k_rough_most = 1.0;
// Ground cut or built on faster than this (m/s) is still to be seen: not asleep yet (as
// k_slump_still a pass); the bed is cut for k_carve_awake seconds of cutting after the last
// dent at most and then no more, so a river that would cut for ever does not hold its window.
constexpr float k_carve_still = 0.016f;
constexpr double k_carve_awake = 60.0;
// A shore is traced this near the squares' sides (of a square's side).
constexpr double k_shore_within = 0.25;
// Frames the physics keeps the last surface read with no new one.
constexpr u32 k_frames_unread = 8;

// A cell with no ground under it (a tile not there), or a corner over none.
bool no_ground(float height) { return height > 0.5f * k_no_ground; }

// The lake or river at (x, z) (the sea's is the renderer's own; nor where the tide, `tide` metres, has moved it: the
// water that moves is made from where it stands without).
std::optional<world::WaterHere> body_at(const world::Scene& scene, double x, double z, double tide) {
    std::optional<world::WaterHere> here = world::water_at(scene.water, x, z);
    if (here && (here->water == nullptr || here->water->kind == world::WaterKind::sea)) {
        here.reset();
    }
    for (const world::Water& sea : scene.water) {
        if (!here || tide == 0.0 || !world::tidal_river(*here->water, sea, scene.water)) continue;
        const double level = static_cast<double>(here->level);
        if (std::fabs(world::tidal_level(level, static_cast<double>(sea.level), tide) - level) > 0.1) here.reset();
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

// The scene's lakes and rivers at the middles of a grid's squares (square
// (i, j)'s at (x + (i + 0.5) * spacing, z + (j + 0.5) * spacing), `across`
// by `down` of them), as world::water_at tells it (the highest there; the
// sea's is the renderer's own and none hidden), without walking every
// outline for every square: only the bodies whose bounds reach the grid
// are looked at, a lake's shore is crossed along each row once (a
// square is in it when an odd number of crossings lie past it), and a
// river's stretches are sorted by the rows they cross. A wake and
// a sleep are one frame's work each: this keeps them a few milliseconds.
// Looks into `water`: it outlives this.
class WaterOver {
  public:
    WaterOver(std::span<const world::Water> water, double x, double z, double spacing, u32 across,
              u32 down)
        : m_x(x), m_z(z), m_spacing(spacing), m_down(down) {
        const double x_end = x + spacing * across, z_end = z + spacing * down;
        for (const world::Water& w : water) {
            Near near{&w, 0.0, 0.0, 0.0, 0.0};
            if (w.visible && w.kind != world::WaterKind::sea &&
                world::water_bounds(w, near.x0, near.z0, near.x1, near.z1) && near.x1 >= x &&
                near.x0 <= x_end && near.z1 >= z && near.z0 <= z_end) {
                m_near.push_back(near);
            }
        }
        m_crossings.resize(m_near.size() * down);
        m_stretches.resize(m_near.size() * down);
        // Each row's bodies (a window over many lakes looks at the few its row crosses).
        m_rows.resize(down);
        for (usize k = 0; down > 0 && k < m_near.size(); ++k) {
            const double first = std::floor((m_near[k].z0 - z) / spacing - 0.5);
            const double last = std::ceil((m_near[k].z1 - z) / spacing - 0.5);
            const u32 j0 = static_cast<u32>(std::clamp(first, 0.0, static_cast<double>(down - 1)));
            const u32 j1 = static_cast<u32>(std::clamp(last, 0.0, static_cast<double>(down - 1)));
            for (u32 j = j0; j <= j1; ++j) m_rows[j].push_back(static_cast<u32>(k));
        }
        for (usize k = 0; k < m_near.size(); ++k) {
            const std::vector<world::WaterPoint>& shore = m_near[k].water->outline;
            if (m_near[k].water->kind == world::WaterKind::river) {
                // A river's stretches by the rows each one's box crosses (a
                // river cut into thousands of them is still a few a row).
                const std::vector<world::RiverPoint>& path = m_near[k].water->path;
                for (usize i = 0; i + 1 < path.size(); ++i) {
                    const double half =
                        0.5 * static_cast<double>(std::max(path[i].width, path[i + 1].width)) + spacing;
                    const double sx0 = std::min(path[i].x, path[i + 1].x) - half;
                    const double sx1 = std::max(path[i].x, path[i + 1].x) + half;
                    const double sz0 = std::min(path[i].z, path[i + 1].z) - half;
                    const double sz1 = std::max(path[i].z, path[i + 1].z) + half;
                    if (sx1 < x || sx0 > x_end || sz1 < z || sz0 > z_end) {
                        continue;
                    }
                    const double first = std::floor((sz0 - z) / spacing - 0.5);
                    const double last = std::ceil((sz1 - z) / spacing - 0.5);
                    for (u32 j = static_cast<u32>(std::clamp(first, 0.0, static_cast<double>(down - 1)));
                         j <= static_cast<u32>(std::clamp(last, 0.0, static_cast<double>(down - 1))); ++j) {
                        m_stretches[k * down + j].push_back({static_cast<u32>(i), sx0, sx1});
                    }
                }
                continue;
            }
            if (m_near[k].water->kind != world::WaterKind::lake || shore.size() < 3) {
                continue;
            }
            for (u32 j = 0; j < down; ++j) {
                const double row_z = z + (j + 0.5) * spacing;
                if (row_z < m_near[k].z0 || row_z > m_near[k].z1) {
                    continue;
                }
                std::vector<double>& row = m_crossings[k * down + j];
                for (usize e = 0, f = shore.size() - 1; e < shore.size(); f = e++) {
                    const world::WaterPoint& a = shore[e];
                    const world::WaterPoint& b = shore[f];
                    if ((a.z > row_z) != (b.z > row_z)) {
                        row.push_back(a.x + (row_z - a.z) / (b.z - a.z) * (b.x - a.x));
                    }
                }
                std::sort(row.begin(), row.end());
            }
        }
    }

    std::optional<world::WaterHere> at(u32 i, u32 j) const {
        std::optional<world::WaterHere> best;
        any(i, j, [&](const world::WaterHere& here) {
            if (!best || here.level > best->level) best = here; // (the highest, as water_at)
            return false;
        });
        return best;
    }

    // Whether `is` holds for any body's water at a cell's middle (each asked for itself, till one is).
    template <typename Is> bool any(u32 i, u32 j, Is&& is) const {
        if (j >= m_rows.size()) return false;
        const double x = m_x + (i + 0.5) * m_spacing;
        const double z = m_z + (j + 0.5) * m_spacing;
        for (const u32 k : m_rows[j]) {
            const Near& near = m_near[k];
            if (x < near.x0 || x > near.x1 || z < near.z0 || z > near.z1) {
                continue; // (dry, without walking its outline)
            }
            if (const std::optional<world::WaterHere> here = one(k, j, x, z); here && is(*here)) return true;
        }
        return false;
    }

  private:
    struct Near {
        const world::Water* water;
        double x0, z0, x1, z1; // its bounds
    };
    // One body's water at a place in row `j`.
    std::optional<world::WaterHere> one(u32 k, u32 j, double x, double z) const {
        const Near& near = m_near[k];
        if (near.water->kind == world::WaterKind::lake) {
            const std::vector<double>& row = m_crossings[k * m_down + j];
            const auto past = row.end() - std::upper_bound(row.begin(), row.end(), x);
            return past % 2 == 1 ? std::optional(world::WaterHere{near.water, near.water->level}) : std::nullopt;
        }
        // The nearest stretch whose half width reaches the point (as water_at).
        std::optional<world::WaterHere> found;
        double nearest = std::numeric_limits<double>::infinity();
        for (const Stretch& stretch : m_stretches[k * m_down + j]) {
            if (x < stretch.x0 || x > stretch.x1) continue;
            double nearness = 0.0;
            const std::optional<world::WaterHere> here = world::water_part_at(*near.water, stretch.segment, x, z, nearness);
            if (here && nearness < nearest) {
                nearest = nearness;
                found = here;
            }
        }
        return found;
    }
    double m_x, m_z, m_spacing;
    u32 m_down;
    std::vector<Near> m_near;
    std::vector<std::vector<double>> m_crossings; // a lake's shore along a row: [body * down + row]
    std::vector<std::vector<u32>> m_rows;         // the bodies whose bounds a row's cells may lie in
    struct Stretch {
        u32 segment;
        double x0, x1;
    };
    std::vector<std::vector<Stretch>> m_stretches; // a river's stretches crossing a row: likewise
};

} // namespace

void WaterWake::set_settings(const Settings& settings) {
    Settings s = settings;
    s.spacing = std::isfinite(s.spacing) ? std::clamp(s.spacing, 0.0f, 16.0f) : 0.0f;
    s.cells = std::clamp(s.cells, 32u, render::k_water_sim_cells);
    s.sponge = std::clamp(s.sponge, 1u, 16u);
    s.pull = std::isfinite(s.pull) ? std::clamp(s.pull, 0.1f, 100.0f) : 10.0f;
    s.max_speed = std::isfinite(s.max_speed) ? std::clamp(s.max_speed, 1.0f, 100.0f) : 10.0f;
    s.max_steps = std::clamp(s.max_steps, 1u, 64u);
    s.still_level =
        std::isfinite(s.still_level) ? std::clamp(s.still_level, 0.0001f, 1.0f) : 0.005f;
    s.still_flow = std::isfinite(s.still_flow) ? std::clamp(s.still_flow, 0.001f, 10.0f) : 0.05f;
    s.still_seconds =
        std::isfinite(s.still_seconds) ? std::clamp(s.still_seconds, 1.0f, 600.0f) : 5.0f;
    s.edit_pull = std::isfinite(s.edit_pull) ? std::clamp(s.edit_pull, 0.1f, 100.0f) : 1.0f;
    s.edit_speed = std::isfinite(s.edit_speed) ? std::clamp(s.edit_speed, 1.0f, 16.0f) : 8.0f;
    s.slump_seconds =
        std::isfinite(s.slump_seconds) ? std::clamp(s.slump_seconds, 0.05f, 2.0f) : 0.125f;
    const auto slope = [](float v, float or_else) {
        return std::isfinite(v) ? std::clamp(v, 0.05f, 10.0f) : or_else;
    };
    s.slumping.dry_slope = slope(s.slumping.dry_slope, 0.8f);
    s.slumping.wet_slope = std::min(slope(s.slumping.wet_slope, 0.45f), s.slumping.dry_slope);
    s.slumping.no_ground = 0.5f * k_no_ground;
    s.carving.no_ground = 0.5f * k_no_ground;
    m_settings = s;
}

void WaterWake::clear(bool keep_worn) {
    // Ground that slid in it and the terrain has not taken: its to take yet (take_worn), where
    // the window went to sleep in the scene and the run it slid in.
    m_worn_last.cells = 0;
    if (keep_worn && m_grid && m_worn_any && m_worn.size() == m_grid->cells()) {
        m_worn_last.scene = m_scene;
        m_worn_last.x = m_origin.x;
        m_worn_last.z = m_origin.z;
        m_worn_last.spacing = m_grid->spacing();
        m_worn_last.cells = m_grid->width();
        m_worn_last.i0 = m_loose_box.i0;
        m_worn_last.j0 = m_loose_box.j0;
        m_worn_last.i1 = m_loose_box.i1;
        m_worn_last.j1 = m_loose_box.j1;
        m_worn_last.delta.swap(m_worn);
    }
    m_worn.clear();
    m_slid.clear();
    m_carve_sum.clear();
    m_mud = 0.0f;
    m_rush = {};
    m_rest.clear();
    m_loose.clear();
    m_worn_any = false;
    m_worn_since = 0.0;
    m_slump_since = 0.0;
    m_slump_rest = false;
    m_grid.reset();
    m_water.clear();
    m_bed.clear();
    m_lift.clear();
    m_next_lift.clear();
    m_level.clear();
    m_wet.clear();
    m_rise.clear();
    m_still = 0.0;
    m_film = 0.0;
    m_clock = 0.0;
    m_compared_at = 0.0;
    m_read_at = 0.0;
    m_unwatched = 0;
    m_feet_in = false;
    m_out_on = false;
    m_out_first = 0.0;
    m_lack = -1.0;
    m_hole.clear();
    m_woken.clear();
    m_out_cells.clear();
    m_out_held.clear();
    m_hold.clear();
    m_out_drop = 0.0f;
    m_input.on = false;
    m_input.grid = nullptr;
    m_input.lift = {};
    m_input.bed = {};
    m_input.hold = {};
    m_edit = false;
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
        if (no_ground(level)) {
            level = k_dry;
        }
    }
    watch(*surface);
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

// Which corners of a surface the water reaches: the mesh writes a corner
// with no wet cell round it under the lowest ground of its four cells.
void WaterWake::wet_corners(const render::WaterSimSurface& surface, std::vector<u8>& wet) const {
    const u32 n = m_grid->width();
    const u32 per = std::max(1u, static_cast<u32>(std::lround(surface.spacing / m_grid->spacing())));
    wet.assign(surface.level.size(), 0);
    if (wet.size() != static_cast<usize>(surface.across) * surface.down) {
        return;
    }
    for (u32 j = 0; j < surface.down; ++j) {
        const u32 z = std::min(j * per, n);
        const u32 j0 = std::min(z == 0 ? 0 : z - 1, n - 1), j1 = std::min(z, n - 1);
        for (u32 i = 0; i < surface.across; ++i) {
            const u32 x = std::min(i * per, n);
            const u32 i0 = std::min(x == 0 ? 0 : x - 1, n - 1), i1 = std::min(x, n - 1);
            const float ground =
                std::min(std::min(m_bed[m_grid->cell(i0, j0)], m_bed[m_grid->cell(i1, j0)]),
                         std::min(m_bed[m_grid->cell(i0, j1)], m_bed[m_grid->cell(i1, j1)]));
            const usize c = static_cast<usize>(j) * surface.across + i;
            wet[c] = !no_ground(ground) && surface.level[c] > ground - k_corner_dry ? 1 : 0;
            // (2: standing water, over the highest ground round the corner by more than a film.
            // The cells with no ground are no ground to stand over.)
            float high = ground;
            for (const usize cell : {m_grid->cell(i0, j0), m_grid->cell(i1, j0), m_grid->cell(i0, j1), m_grid->cell(i1, j1)}) {
                if (!no_ground(m_bed[cell])) high = std::max(high, m_bed[cell]);
            }
            if (wet[c] != 0 && surface.level[c] > high + k_film) wet[c] = 2;
        }
    }
}

// Whether it has gone still: the surface against the one kept half a
// second of the game's clock before (the camera's place rounds each a
// hundredth of a millimetre: a frame apart that alone reads as moving),
// on the corners wet in both (a shore's corner going dry or wet jumps half
// a metre: thin water coming and going at its edge is not the lake
// moving). Water no more than a film (k_film) over all the ground round a
// corner counts only for k_film_seconds past the deeper water lying still:
// what a blow throws out over a full river's banks lies there thin and
// creeps for minutes. With none read for a while (the water not drawn) the two are
// too far apart to tell: it starts again.
void WaterWake::watch(const render::WaterSimSurface& surface) {
    const usize corners = surface.level.size();
    const bool same =
        m_level.size() == corners && m_across == surface.across && m_down == surface.down;
    const double elapsed = m_clock - m_compared_at;
    m_read_at = m_clock;
    m_unwatched = 0;
    if (same && elapsed < k_compare_seconds) {
        return;
    }
    wet_corners(surface, m_next_wet);
    if (m_out_on) {
        // What the hole took since the last look, of what the river carries.
        const double lacking = lack(surface, m_next_wet);
        if (m_lack >= 0.0 && elapsed > 0.0 && elapsed <= 2.0 * k_compare_seconds) {
            const double taking = std::max(m_lack - lacking, 0.0) / elapsed;
            // (Under a tenth of the river: the water in the hole rocking, not the hole filling.)
            m_out.running =
                1.0 - std::clamp((taking / m_out_first - k_taking_least) / (1.0 - k_taking_least), 0.0, 1.0);
        }
        m_lack = lacking;
    }
    if (same && !m_feet_in && elapsed <= 2.0 * k_compare_seconds) {
        float level = 0.0f, flow = 0.0f; // the most any wet corner changed by
        float deep_level = 0.0f, deep_flow = 0.0f; // the most a corner under more than a film did
        m_rise.assign(corners, 0.0f);
        for (usize c = 0; c < corners; ++c) {
            if (m_wet[c] == 0 || m_next_wet[c] == 0) {
                continue;
            }
            m_rise[c] = static_cast<float>(static_cast<double>(surface.level[c] - m_level[c]) / elapsed);
            const float rose = std::abs(surface.level[c] - m_level[c]);
            const float sped = std::max(std::abs(surface.flow_x[c] - m_flow_x[c]),
                                        std::abs(surface.flow_z[c] - m_flow_z[c]));
            level = std::max(level, rose);
            flow = std::max(flow, sped);
            if (m_wet[c] == 2 && m_next_wet[c] == 2) {
                deep_level = std::max(deep_level, rose);
                deep_flow = std::max(deep_flow, sped);
            }
        }
        const double per = 1.0 / elapsed;
        const auto under = [&](float l, float f) {
            return static_cast<double>(l) * per < static_cast<double>(m_settings.still_level) &&
                   static_cast<double>(f) * per < static_cast<double>(m_settings.still_flow);
        };
        // A film on a bank creeps on and drains for minutes after the water under it lies still,
        // and thin water trickling into a shallow hollow looks the same corner by corner: thin
        // water keeps the window awake, but only k_film_seconds longer than its deep water does.
        m_film = under(deep_level, deep_flow) ? m_film + elapsed : 0.0;
        m_still = under(level, flow) || m_film >= k_film_seconds ? m_still + elapsed : 0.0;
    } else {
        m_still = 0.0;
        m_film = 0.0;
        m_rise.clear();
    }
    m_across = surface.across;
    m_down = surface.down;
    m_corner_spacing = surface.spacing;
    m_level = surface.level; // (their room kept: nothing new each time)
    m_flow_x = surface.flow_x;
    m_flow_z = surface.flow_z;
    m_wet.swap(m_next_wet);
    ++m_read;
    // Where it runs fast (from 2 m/s over the speed the water there was woken at, which is heard
    // as the river already; all of it by 4 m/s more), and how much of it does: 20 m^2 is as loud as 1.
    // (Water white only for falling slowly is not heard.)
    double white = 0.0, wx = 0.0, wz = 0.0;
    const u32 n = m_grid ? m_grid->width() : 0;
    const float cells_per = n > 0 && m_corner_spacing > 0.0f ? m_corner_spacing / m_grid->spacing() : 0.0f;
    const u32 per = std::isfinite(cells_per) ? static_cast<u32>(std::clamp(std::lround(cells_per), 1l, 64l)) : 1u;
    for (u32 j = 0; j < m_down; ++j) {
        for (u32 i = 0; i < m_across; ++i) {
            const usize c = static_cast<usize>(j) * m_across + i;
            if (c >= m_wet.size() || m_wet[c] == 0 || c >= m_flow_x.size() || c >= m_flow_z.size()) {
                continue;
            }
            // (The speed the water there was woken at, the fastest of the cells round the
            // corner: its own river's, a lake's none.)
            float own = 0.0f;
            for (u32 k = 0; k < 4 && n > 0; ++k) {
                const u32 x = std::min(i * per, n), z = std::min(j * per, n);
                const u32 ci = std::min(k % 2 == 0 ? (x == 0 ? 0 : x - 1) : x, n - 1);
                const u32 cj = std::min(k < 2 ? (z == 0 ? 0 : z - 1) : z, n - 1);
                const usize cell = static_cast<usize>(cj) * n + ci;
                own = std::max(own, cell < m_own.size() ? m_own[cell] : 0.0f);
            }
            const float speed = std::sqrt(m_flow_x[c] * m_flow_x[c] + m_flow_z[c] * m_flow_z[c]);
            const double w = std::isfinite(speed) ? std::clamp((static_cast<double>(speed - own) - 2.0) / 4.0, 0.0, 1.0) : 0.0;
            white += w;
            wx += w * i;
            wz += w * j;
        }
    }
    const double corner = static_cast<double>(m_corner_spacing);
    m_rush.loud = static_cast<float>(std::min(white * corner * corner / 20.0, 3.0));
    if (white > 0.0) {
        m_rush.at = {m_origin.x + wx / white * corner, m_origin.y, m_origin.z + wz / white * corner};
    }
    m_compared_at = m_clock;
}

// How much water the struck ground still lacks (cubic metres): over the
// cells a dent lowered, how far the surface stands under the water as it
// was woken there. It falls as the hole fills; how fast is what the hole
// takes of the river. (Measured on the hole alone: what leaves the window
// also carries what its held cells give and take.)
double WaterWake::lack(const render::WaterSimSurface& surface, const std::vector<u8>& wet) const {
    const u32 n = m_grid->width();
    const u32 per = std::max(1u, static_cast<u32>(std::lround(surface.spacing / m_grid->spacing())));
    if (wet.size() != static_cast<usize>(surface.across) * surface.down) {
        return 0.0;
    }
    double lacking = 0.0;
    for (u32 j = 0; j < surface.down; ++j) {
        const u32 cj = std::min(j * per, n - 1);
        for (u32 i = 0; i < surface.across; ++i) {
            const usize cell = m_grid->cell(std::min(i * per, n - 1), cj);
            if (m_hole[cell] == 0) {
                continue;
            }
            const usize c = static_cast<usize>(j) * surface.across + i;
            // (Its ground as struck: what slid or was washed into the hole since is not water it has taken.)
            const float bed = m_bed[cell] - (cell < m_slid.size() ? m_slid[cell] : 0.0f);
            const float stands = wet[c] != 0 ? std::max(surface.level[c], bed) : bed;
            lacking += static_cast<double>(std::max(m_woken[cell] - stands, 0.0f));
        }
    }
    return lacking * static_cast<double>(surface.spacing) * static_cast<double>(surface.spacing);
}

// Where the river that woke it leaves the window: down its path from
// beside the dent to the first side it crosses.
void WaterWake::find_outflow(const world::Water& river, const PhysicsState::DentMark& mark,
                             std::span<const float> flow_x, std::span<const float> flow_z) {
    m_out_on = false;
    const std::vector<world::RiverPoint>& path = river.path;
    if (river.kind != world::WaterKind::river || path.size() < 2 || !(river.flow > 0.0f)) {
        return;
    }
    const u32 n = m_grid->width();
    const double s = static_cast<double>(m_grid->spacing());
    const double x0 = m_origin.x, z0 = m_origin.z, x1 = x0 + s * n, z1 = z0 + s * n;
    // Beside the dent: the nearest place on its path.
    usize first = 1;
    double from = 0.0, nearest = std::numeric_limits<double>::max();
    for (usize k = 1; k < path.size(); ++k) {
        const double ax = path[k - 1].x, az = path[k - 1].z;
        const double dx = path[k].x - ax, dz = path[k].z - az;
        const double length2 = dx * dx + dz * dz;
        const double t = length2 > 0.0
                             ? std::clamp(((mark.x - ax) * dx + (mark.z - az) * dz) / length2, 0.0, 1.0)
                             : 0.0;
        const double px = ax + t * dx - mark.x, pz = az + t * dz - mark.z;
        if (px * px + pz * pz < nearest) {
            nearest = px * px + pz * pz;
            first = k;
            from = t;
        }
    }
    const auto inside = [&](double x, double z) { return x > x0 && x < x1 && z > z0 && z < z1; };
    for (usize k = first; k < path.size(); ++k, from = 0.0) {
        const double ax = path[k - 1].x, az = path[k - 1].z;
        const double dx = path[k].x - ax, dz = path[k].z - az;
        if (!inside(ax + from * dx, az + from * dz)) {
            return; // (beside the window already: not through it)
        }
        if (inside(path[k].x, path[k].z)) {
            continue;
        }
        // The first side crossed on the way out.
        double t = 1.0;
        u32 side = 0;
        const auto cross = [&](double at, double a, double d, u32 which) {
            if (d != 0.0) {
                const double u = (at - a) / d;
                if (u >= from && u <= t) { // (a point on the side itself: that side)
                    t = u;
                    side = which;
                }
            }
        };
        if (dx < 0.0) cross(x0, ax, dx, 0);
        if (dx > 0.0) cross(x1, ax, dx, 1);
        if (dz < 0.0) cross(z0, az, dz, 2);
        if (dz > 0.0) cross(z1, az, dz, 3);
        m_out = {};
        m_out.x = ax + t * dx;
        m_out.z = az + t * dz;
        m_out_side = side;
        // The cells held at its level round there.
        const double width = static_cast<double>(path[k - 1].width) +
                             t * static_cast<double>(path[k].width - path[k - 1].width);
        const double reach = k_out_widths * std::max(width, s);
        const u32 sponge = std::min(m_settings.sponge, n / 4);
        const bool along_x = side >= 2;
        const double middle = along_x ? m_out.x - x0 : m_out.z - z0;
        m_out_cells.clear();
        m_out_held.clear();
        for (u32 depth_in = 0; depth_in < sponge; ++depth_in) {
            const u32 row = side % 2 == 0 ? depth_in : n - 1 - depth_in;
            for (u32 k2 = 0; k2 < n; ++k2) {
                if (std::abs((k2 + 0.5) * s - middle) > reach) {
                    continue;
                }
                const usize c = along_x ? m_grid->cell(k2, row) : m_grid->cell(row, k2);
                if (m_grid->hold_rate()[c] > 0.0f) {
                    m_out_cells.push_back(static_cast<u32>(c));
                    m_out_held.push_back(m_grid->hold()[c]);
                }
            }
        }
        // What the river carries, as woken: through the cells just inside the held ones.
        const u32 line = side % 2 == 0 ? sponge + 1 : n - 2 - sponge;
        const double sign = side % 2 == 0 ? -1.0 : 1.0;
        m_out_first = 0.0;
        for (u32 k2 = 0; k2 < n; ++k2) {
            const usize c = along_x ? m_grid->cell(k2, line) : m_grid->cell(line, k2);
            const double speed = sign * static_cast<double>(along_x ? flow_z[c] : flow_x[c]);
            m_out_first += static_cast<double>(m_grid->depth()[c]) * std::max(speed, 0.0) * s;
        }
        m_out_on = !m_out_cells.empty() && m_out_first > k_river_least;
        return;
    }
}

void WaterWake::lower_outflow(float drop) {
    if (!m_grid || !m_out_on || !std::isfinite(drop)) {
        return;
    }
    drop = std::max(drop, 0.0f);
    if (drop == m_out_drop || (std::abs(drop - m_out_drop) < 0.01f && drop > 0.0f)) {
        return; // (a centimetre at least: each change is an upload)
    }
    m_out_drop = drop;
    for (usize k = 0; k < m_out_cells.size(); ++k) {
        const u32 c = m_out_cells[k];
        m_hold[c] = std::max(m_out_held[k] - drop, std::min(m_out_held[k], m_bed[c]));
    }
    m_input.hold = m_hold;
    ++m_input.hold_version;
}

void WaterWake::follow(const world::Scene& scene) {
    if (m_grid && scene.identity() == m_scene && scene.water.size() == m_water.size()) {
        m_water = scene.water;
    }
}

// One frame's work as it sleeps: 16 ms for the widest window (512 cells:
// 256 squares a side) by a lake of 400 points in a debug build with
// sanitizers (the test's measure; a release build is several times
// faster, a window of 128 cells a quarter of that): the scene's water
// is looked up under the wet squares only (WaterOver), and each lake's
// shore is traced on its own squares. A lake left rising still adds its
// hollow's flood (piece 4c): for a crater 120 m across on that window,
// 27 ms without and 65 ms with (test_lakes_filling's measure, as above).
std::vector<world::Water> WaterWake::leave(const world::Scene& scene) {
    std::vector<world::Water> lakes;
    m_rising.clear();
    if (!settled() || m_level.empty() || m_across < 2 || m_down < 2 ||
        m_wet.size() != m_level.size()) {
        return lakes;
    }
    // A square of the surface each: wet when the water reaches all four of
    // its corners (a wet cell wets the four round it; with one dry the
    // square is the shore's, traced below on its ground), its level its
    // highest corner's (still water is flat), its ground the cell's at its
    // middle; deep enough, and not the scene's already.
    const u32 qx = m_across - 1, qz = m_down - 1;
    const u32 n = m_grid->width();
    const double q = static_cast<double>(m_corner_spacing);
    const u32 per =
        std::max(1u, static_cast<u32>(std::lround(q / static_cast<double>(m_grid->spacing()))));
    const u32 sponge = (std::min(m_settings.sponge, n / 4) + per - 1) / per;
    constexpr u32 k_none = ~0u;       // to be left, in no patch yet
    constexpr u32 k_not = k_none - 1; // not to be left
    constexpr float k_nowhere = std::numeric_limits<float>::quiet_NaN();
    const WaterOver over(scene.water, m_origin.x, m_origin.z, q, qx, qz);
    std::vector<u32> patch(static_cast<usize>(qx) * qz, k_not);
    std::vector<float> level(patch.size(), 0.0f), ground(patch.size(), 0.0f);
    // The scene's water's level over a wet square that is its own already.
    std::vector<float> beside(patch.size(), k_nowhere);
    // How fast its surface was rising still at the last look (m/s; piece 4c).
    std::vector<float> rise(patch.size(), 0.0f);
    const bool rises = m_rise.size() == m_level.size();
    for (u32 j = 0; j < qz; ++j) {
        for (u32 i = 0; i < qx; ++i) {
            const usize at = static_cast<usize>(j) * qx + i;
            const usize c = static_cast<usize>(j) * m_across + i;
            bool wet = true;
            float top = m_level[c];
            for (const usize corner : {c, c + 1, c + m_across, c + m_across + 1}) {
                wet = wet && m_wet[corner] != 0;
                top = std::max(top, m_level[corner]);
                rise[at] += rises ? 0.25f * m_rise[corner] : 0.0f;
            }
            const u32 ci = std::min(i * per + per / 2, n - 1),
                      cj = std::min(j * per + per / 2, n - 1);
            level[at] = top;
            ground[at] = m_bed[m_grid->cell(ci, cj)];
            const u32 in = std::min(std::min(i, j), std::min(qx - 1 - i, qz - 1 - j));
            if (!wet || in < sponge || !(top - ground[at] > k_left_depth) ||
                no_ground(ground[at])) {
                continue; // (dry; the sponge is the scene's water held; no ground)
            }
            const std::optional<world::WaterHere> here = over.at(i, j);
            const bool runs = here && here->water != nullptr && here->water->kind == world::WaterKind::river;
            if (here && static_cast<double>(here->level) >=
                            m_origin.y + static_cast<double>(top) - (runs ? k_left_under_river : k_left_under)) {
                beside[at] = here->level;
                continue; // (the scene's water stands there as high)
            }
            patch[at] = k_none;
        }
    }
    // Joined patches (by their sides, level with each other), the biggest kept.
    struct Patch {
        u32 id = 0;
        usize squares = 0;
        double level = 0.0;
        usize deepest = 0;
        usize lowest = 0; // its lowest ground
        u32 i0 = 0, j0 = 0, i1 = 0, j1 = 0; // the squares it lies in
        double joined = std::numeric_limits<double>::quiet_NaN(); // the scene's water it touches
        double rise = 0.0;                                         // its surface's, m/s
    };
    std::vector<Patch> patches;
    std::vector<usize> open;
    for (usize start = 0; start < patch.size(); ++start) {
        if (patch[start] != k_none) {
            continue;
        }
        Patch p;
        p.id = static_cast<u32>(patches.size());
        p.deepest = start;
        p.lowest = start;
        p.i0 = p.i1 = static_cast<u32>(start % qx);
        p.j0 = p.j1 = static_cast<u32>(start / qx);
        patch[start] = p.id;
        open.assign(1, start);
        while (!open.empty()) {
            const usize at = open.back();
            open.pop_back();
            ++p.squares;
            p.level += static_cast<double>(level[at]);
            p.rise += static_cast<double>(rise[at]);
            if (level[at] - ground[at] > level[p.deepest] - ground[p.deepest]) {
                p.deepest = at;
            }
            if (ground[at] < ground[p.lowest]) {
                p.lowest = at;
            }
            const u32 i = static_cast<u32>(at % qx), j = static_cast<u32>(at / qx);
            p.i0 = std::min(p.i0, i);
            p.i1 = std::max(p.i1, i);
            p.j0 = std::min(p.j0, j);
            p.j1 = std::max(p.j1, j);
            const auto offer = [&](u32 a, u32 b) {
                const usize to = static_cast<usize>(b) * qx + a;
                if (patch[to] == k_none &&
                    static_cast<double>(std::abs(level[to] - level[at])) <= k_left_under) {
                    patch[to] = p.id;
                    open.push_back(to);
                } else if (std::isfinite(beside[to]) &&
                           std::abs(static_cast<double>(beside[to]) - m_origin.y -
                                    static_cast<double>(level[at])) <= k_left_under) {
                    p.joined = static_cast<double>(beside[to]);
                }
            };
            if (i > 0)
                offer(i - 1, j);
            if (i + 1 < qx)
                offer(i + 1, j);
            if (j > 0)
                offer(i, j - 1);
            if (j + 1 < qz)
                offer(i, j + 1);
        }
        p.level = std::isfinite(p.joined) ? p.joined
                                          : m_origin.y + p.level / static_cast<double>(p.squares);
        p.rise /= static_cast<double>(p.squares);
        patches.push_back(p);
    }
    const usize patches_found = patches.size();
    std::erase_if(patches, [&](const Patch& p) {
        return static_cast<double>(p.squares) * q * q < k_left_least;
    });
    std::ranges::sort(patches, [](const Patch& a, const Patch& b) {
        return a.squares != b.squares ? a.squares > b.squares : a.id < b.id;
    });
    if (patches.size() > k_left_most) {
        patches.resize(k_left_most);
    }
    // Named after the water that woke it (a pool left by a pool's water is
    // that water's pool too, not "pool 1 pool 1").
    const world::Water* from = m_body < m_water.size() ? &m_water[m_body] : nullptr;
    std::string base = from != nullptr ? from->name : std::string("water");
    if (const usize pool = base.rfind(" pool ");
        pool != std::string::npos && pool + 6 < base.size() &&
        base.find_first_not_of("0123456789", pool + 6) == std::string::npos) {
        base.resize(pool);
    }
    base += " pool ";
    // The hollow a rising patch stands in, flooded on up from its level as
    // left, the lowest square round it first, through any of a square's
    // eight neighbours (as its shore is traced: world::basin_outline),
    // filling the dips behind a saddle as it comes over it: how much more
    // it holds at each level, up to
    // where it will stand: where it first meets other water (the scene's,
    // looked up as the flood comes to it, or another patch's: it rises to
    // theirs at most), runs off the window or its ground, or stands level
    // with the water that woke it. Its ground is cut to the squares flooded
    // and the ring round them, other water standing in it as walls at
    // their levels (the shore keeps out of them).
    std::vector<u8> kept(patches_found, 0); // by id: the patches that are to be lakes
    for (const Patch& p : patches) {
        kept[p.id] = 1;
    }
    std::vector<u32> flooded;  // the patch each square was last come to for (+ 1)
    std::vector<float> wall;   // the other water's level there (as ground is measured), or none
    std::vector<std::pair<float, u32>> rim;
    const auto hollow_of = [&](const Patch& of, Rising& out) {
        const u32 id = of.id;
        const usize seed = of.lowest;
        flooded.resize(patch.size(), 0);
        wall.resize(patch.size(), k_nowhere);
        const auto higher = [](const std::pair<float, u32>& a, const std::pair<float, u32>& b) {
            return a.first != b.first ? a.first > b.first : a.second > b.second;
        };
        const auto come_to = [&](usize at) {
            flooded[at] = id + 1;
            const u32 i = static_cast<u32>(at % qx), j = static_cast<u32>(at / qx);
            wall[at] = k_nowhere;
            if (patch[at] != id && !no_ground(ground[at])) {
                if (std::isfinite(beside[at])) {
                    wall[at] = static_cast<float>(static_cast<double>(beside[at]) - m_origin.y);
                } else if (patch[at] < k_not && patch[at] < kept.size() && kept[patch[at]] != 0) {
                    wall[at] = level[at]; // (another lake left; a puddle too small to be one is ground)
                } else if (const std::optional<world::WaterHere> here = over.at(i, j)) {
                    const float stands = static_cast<float>(static_cast<double>(here->level) - m_origin.y);
                    wall[at] = stands > ground[at] ? stands : k_nowhere;
                }
            }
            rim.emplace_back(std::isfinite(wall[at]) ? std::max(wall[at], ground[at]) : ground[at],
                             static_cast<u32>(at));
            std::ranges::push_heap(rim, higher);
        };
        // Its own squares stand under water already (how much they hold is not asked for):
        // the flood goes on from the squares round them, at its level as left.
        world::BasinCurve& curve = out.hollow;
        float stands = static_cast<float>(of.level - m_origin.y);
        const float left_at = stands;
        double area = 0.0, holds = 0.0;
        u32 i0 = of.i0, i1 = of.i1, j0 = of.j0, j1 = of.j1;
        if (i0 == 0 || j0 == 0 || i1 + 1 >= qx || j1 + 1 >= qz || !(stands < 0.0f)) {
            return false; // (at the window's side, or as high as the water that woke it)
        }
        rim.clear();
        for (u32 j = j0; j <= j1; ++j) {
            for (u32 i = i0; i <= i1; ++i) {
                const usize at = static_cast<usize>(j) * qx + i;
                if (patch[at] != id) {
                    continue;
                }
                flooded[at] = id + 1;
                wall[at] = k_nowhere; // (its own: no wall, whatever an earlier flood made of it)
                area += q * q;
                for (u32 b = j - 1; b <= j + 1; ++b) {
                    for (u32 a = i - 1; a <= i + 1; ++a) {
                        const usize to = static_cast<usize>(b) * qx + a;
                        if (no_ground(ground[to])) {
                            return false; // (it runs off the ground)
                        }
                        if (patch[to] != id && flooded[to] != id + 1) {
                            come_to(to);
                        }
                    }
                }
            }
        }
        curve.levels.assign(1, stands);
        curve.area.assign(1, area);
        curve.volume.assign(1, 0.0);
        const auto note = [&] {
            const usize n_noted = curve.levels.size();
            if (curve.levels.back() == stands &&
                (curve.volume.back() == holds || (n_noted >= 2 && curve.levels[n_noted - 2] == stands))) {
                curve.volume.back() = holds; // (a dip filling at one level: one step)
                curve.area.back() = area;
            } else {
                curve.levels.push_back(stands);
                curve.area.push_back(area);
                curve.volume.push_back(holds);
            }
        };
        while (!rim.empty()) {
            std::ranges::pop_heap(rim, higher);
            const auto [height, at] = rim.back();
            rim.pop_back();
            if (height > stands) {
                const float up = std::min(height, 0.0f); // (the water that woke it: 0)
                holds += area * static_cast<double>(up - stands);
                stands = up;
                note();
                if (height >= 0.0f) {
                    break;
                }
            }
            const u32 i = at % qx, j = at / qx;
            if (std::isfinite(wall[at]) || i == 0 || j == 0 || i + 1 == qx || j + 1 == qz) {
                break; // other water, or the window's side: no higher
            }
            area += q * q;
            if (ground[at] < stands && stands > left_at) {
                // (A dip beyond a saddle. At the level it was left at: its shore's squares,
                // wet already.)
                holds += static_cast<double>(stands - ground[at]) * q * q;
            }
            note();
            i0 = std::min(i0, i);
            i1 = std::max(i1, i);
            j0 = std::min(j0, j);
            j1 = std::max(j1, j);
            bool off = false;
            for (u32 b = j - 1; b <= j + 1 && !off; ++b) {
                for (u32 a = i - 1; a <= i + 1 && !off; ++a) {
                    const usize to = static_cast<usize>(b) * qx + a;
                    off = no_ground(ground[to]);
                    if (!off && flooded[to] != id + 1) {
                        come_to(to);
                    }
                }
            }
            if (off) {
                break; // (it runs off the ground)
            }
        }
        if (!(holds > 0.0)) {
            return false;
        }
        out.to = static_cast<float>(m_origin.y + static_cast<double>(stands));
        for (float& l : curve.levels) {
            l = static_cast<float>(m_origin.y + static_cast<double>(l));
        }
        curve.levels.back() = out.to;
        const u32 a0 = i0 - 1, a1 = i1 + 1, b0 = j0 - 1, b1 = j1 + 1; // (the flooded are inside the window's ring)
        out.ground.width = a1 - a0 + 1;
        out.ground.height = b1 - b0 + 1;
        out.ground.spacing = q;
        out.ground.origin_x = m_origin.x + (a0 + 0.5) * q;
        out.ground.origin_z = m_origin.z + (b0 + 0.5) * q;
        out.ground.heights.assign(out.ground.size(), k_nowhere);
        for (u32 b = b0; b <= b1; ++b) {
            for (u32 a = a0; a <= a1; ++a) {
                const usize at = static_cast<usize>(b) * qx + a;
                if (no_ground(ground[at])) {
                    continue;
                }
                const bool walled = flooded[at] == id + 1 && std::isfinite(wall[at]);
                out.ground.heights[out.ground.index(a - a0, b - b0)] = static_cast<float>(
                    m_origin.y + static_cast<double>(walled ? std::max(wall[at], ground[at]) : ground[at]));
            }
        }
        out.seed = out.ground.index(static_cast<u32>(seed % qx) - a0, static_cast<u32>(seed / qx) - b0);
        return true;
    };
    world::HydroGrid grid;
    grid.spacing = q;
    usize named = 0;
    for (const Patch& p : patches) {
        if (scene.water.size() + lakes.size() >= world::k_max_waters) {
            break;
        }
        // Its shore on its own squares and the ring round them (not the
        // scene's water beside it, which it is joined to at its level, nor
        // another patch's squares: that one stands at its own).
        const u32 a0 = p.i0 > 0 ? p.i0 - 1 : 0, a1 = std::min(p.i1 + 1, qx - 1);
        const u32 b0 = p.j0 > 0 ? p.j0 - 1 : 0, b1 = std::min(p.j1 + 1, qz - 1);
        grid.width = a1 - a0 + 1;
        grid.height = b1 - b0 + 1;
        grid.origin_x = m_origin.x + (a0 + 0.5) * q;
        grid.origin_z = m_origin.z + (b0 + 0.5) * q;
        grid.heights.assign(grid.size(), k_nowhere);
        for (u32 j = b0; j <= b1; ++j) {
            for (u32 i = a0; i <= a1; ++i) {
                const usize at = static_cast<usize>(j) * qx + i;
                if ((patch[at] != p.id && patch[at] < k_not) || no_ground(ground[at])) {
                    continue;
                }
                bool near = false;
                for (u32 b = j > b0 ? j - 1 : b0; b <= std::min(j + 1, b1) && !near; ++b) {
                    for (u32 a = i > a0 ? i - 1 : a0; a <= std::min(i + 1, a1) && !near; ++a) {
                        near = patch[static_cast<usize>(b) * qx + a] == p.id;
                    }
                }
                if (near) {
                    grid.heights[grid.index(i - a0, j - b0)] =
                        static_cast<float>(m_origin.y + static_cast<double>(ground[at]));
                }
            }
        }
        world::Pool pool;
        pool.seed = grid.index(static_cast<u32>(p.deepest % qx) - a0,
                               static_cast<u32>(p.deepest / qx) - b0);
        pool.level = static_cast<float>(p.level);
        world::Water lake;
        if (from != nullptr) { // (looking as the water it came from)
            lake.color = from->color;
            lake.absorption = from->absorption;
            lake.turbidity = from->turbidity;
            lake.waves = from->waves;
            lake.litter = from->litter;
            lake.plankton = from->plankton;
            lake.fish = 0.0f; // (none swam there)
        }
        lake.kind = world::WaterKind::lake;
        lake.level = pool.level;
        lake.outline = world::basin_outline(grid, pool, k_shore_within * q);
        if (lake.outline.size() < 3) {
            continue;
        }
        const auto taken = [&](const std::string& name) {
            const auto is = [&](const world::Water& w) { return w.name == name; };
            return std::ranges::any_of(scene.water, is) || std::ranges::any_of(lakes, is);
        };
        do {
            lake.name = base + std::to_string(++named);
        } while (taken(lake.name));
        // Rising still (slower than counts as moving), and not yet at the scene's water beside
        // it: it goes on filling asleep (LakesFilling).
        if (p.rise > k_rising_least && !std::isfinite(p.joined)) {
            Rising rising;
            if (hollow_of(p, rising) &&
                rising.to > lake.level + static_cast<float>(k_left_under)) {
                rising.name = lake.name;
                rising.level = lake.level;
                rising.rise = static_cast<float>(p.rise);
                m_rising.push_back(std::move(rising));
            }
        }
        lakes.push_back(std::move(lake));
    }
    m_left += lakes.size();
    clear(true); // (asleep: its ground stays as it slid)
    return lakes;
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
                       bool simulating, u64 run) {
    if (m_edit && m_grid) {
        if (!simulating && m_settings.on && scene.identity() == m_scene) {
            return; // (an edit's: follow_edits moves it)
        }
        clear(false); // (played now, or another scene: an edit's water is the scene's again)
    }
    if (!simulating || !m_settings.on || scene.identity() != m_scene || run != m_run) {
        clear(false); // (another scene, or the ground as authored again: what slid is gone with it)
        m_scene = scene.identity();
        m_run = run;
        if (!simulating || !m_settings.on) {
            return;
        }
    } else if (m_grid && !std::ranges::equal(scene.water, m_water, world::same_but_giants)) {
        clear(true); // (the scene's water changed under it: it sleeps, its ground stays as it slid)
    }
    bool woke_now = false; // (this frame: the dents after the one that woke it are in its bed already)
    for (const PhysicsState::DentMark& mark : dents) {
        if (m_grid) {
            const auto c = cut();
            const double reach = world::dent_reach(mark.dent);
            if (mark.x + reach > c->x0 && mark.x - reach < c->x1 && mark.z + reach > c->z0 &&
                mark.z - reach < c->z1) {
                dent_inside(scene, mark, woke_now);
                m_still = 0.0; // (stirred again)
                m_level.clear();
            } else if (body_at(scene, mark.x, mark.z, m_tide)) {
                ++m_outside;
            }
            continue;
        }
        // In or beside water: its middle, or round its rim.
        const double reach = world::dent_reach(mark.dent);
        std::optional<world::WaterHere> here = body_at(scene, mark.x, mark.z, m_tide);
        for (int k = 0; k < 8 && !here; ++k) {
            const double a = 0.785398163 * k;
            here = body_at(scene, mark.x + reach * std::cos(a), mark.z + reach * std::sin(a), m_tide);
        }
        if (here) {
            wake(scene, mark, *here);
            woke_now = m_grid != nullptr;
        }
    }
    if (!m_grid) {
        m_input.on = false;
        return;
    }
    stand(feet);
    m_input.on = true;
    m_input.seconds = std::isfinite(seconds) ? std::max(seconds, 0.0) : 0.0;
    m_clock += m_input.seconds;
    m_input.max_speed = m_settings.max_speed;
    m_input.max_steps = m_settings.max_steps;
    slump(m_input.seconds);
}

bool WaterWake::take_worn(Worn& out) {
    if (m_worn_last.cells != 0) {
        std::swap(out, m_worn_last);
        m_worn_last.cells = 0;
        return true;
    }
    if (!m_grid || !m_worn_any || m_worn_since < k_worn_every || m_worn.size() != m_grid->cells() ||
        m_loose_box.i1 < m_loose_box.i0) {
        return false;
    }
    // The terrain has it from here (the window's bed is the terrain's own and what slides
    // after): each cell's move of a millimetre and more; less waits for more.
    m_worn_since = 0.0;
    out.scene = m_scene;
    out.x = m_origin.x;
    out.z = m_origin.z;
    out.spacing = m_grid->spacing();
    out.cells = m_grid->width();
    out.i0 = m_loose_box.i0;
    out.j0 = m_loose_box.j0;
    out.i1 = m_loose_box.i1;
    out.j1 = m_loose_box.j1;
    out.delta.assign(m_worn.size(), 0.0f);
    bool any = false, left = false;
    for (u32 j = out.j0; j <= out.j1; ++j) {
        for (u32 i = out.i0; i <= out.i1; ++i) {
            const usize c = m_grid->cell(i, j);
            if (std::abs(m_worn[c]) >= k_worn_least) {
                out.delta[c] = m_worn[c];
                m_worn[c] = 0.0f;
                any = true;
            } else {
                left = left || m_worn[c] != 0.0f;
            }
        }
    }
    m_worn_any = left;
    return any;
}

// Round a dent: the ground it lowered is loose (wet or dry), and the
// ground within k_loose_reach of its reach is free to slide after it; the
// rest of the window stays as authored.
void WaterWake::loosen_round(const world::Scene& scene, const PhysicsState::DentMark& mark) {
    const u32 n = m_grid ? m_grid->width() : 0;
    if (n == 0 || m_loose.size() != static_cast<usize>(n) * n) {
        return;
    }
    const double s = m_grid->spacing();
    const double reach = world::dent_reach(mark.dent);
    const double free = k_loose_reach * reach, past = reach + 2.0 * scene.terrain.spacing();
    const auto first = [&](double at) {
        return static_cast<u32>(std::clamp(std::floor(at / s), 0.0, static_cast<double>(n - 1)));
    };
    const u32 i0 = first(mark.x - free - m_origin.x), i1 = first(mark.x + free - m_origin.x);
    const u32 j0 = first(mark.z - free - m_origin.z), j1 = first(mark.z + free - m_origin.z);
    const bool none = m_free_box.i1 < m_free_box.i0;
    m_free_box = {none ? i0 : std::min(m_free_box.i0, i0), none ? j0 : std::min(m_free_box.j0, j0),
                  none ? i1 : std::max(m_free_box.i1, i1), none ? j1 : std::max(m_free_box.j1, j1)};
    m_carve_held = 0.0;
    m_mud = std::max(m_mud, 0.5f); // (struck: its bed thrown up into the water)
    for (u32 j = j0; j <= j1; ++j) {
        for (u32 i = i0; i <= i1; ++i) {
            const double x = m_origin.x + (i + 0.5) * s, z = m_origin.z + (j + 0.5) * s;
            const double dx = x - mark.x, dz = z - mark.z;
            const double far = dx * dx + dz * dz;
            if (far > free * free) {
                continue;
            }
            const usize c = m_grid->cell(i, j);
            m_loose[c] = std::max(m_loose[c], k_ground_free);
            if (far <= past * past &&
                sampled_offset(mark, scene.terrain.spacing(), x, z) < -k_hole_least) {
                loosen(i, j);
            }
        }
    }
    m_slump_rest = false;
}

void WaterWake::loosen(u32 i, u32 j) {
    const u32 n = m_grid ? m_grid->width() : 0;
    if (n == 0 || m_loose.size() != static_cast<usize>(n) * n) {
        return;
    }
    m_loose[static_cast<usize>(j) * n + i] = k_ground_loose;
    const bool none = m_loose_box.i1 < m_loose_box.i0;
    m_loose_box.i0 = std::min(none ? i : m_loose_box.i0, i > 0 ? i - 1 : 0);
    m_loose_box.j0 = std::min(none ? j : m_loose_box.j0, j > 0 ? j - 1 : 0);
    m_loose_box.i1 = std::max(none ? 0u : m_loose_box.i1, std::min(i + 1, n - 1));
    m_loose_box.j1 = std::max(none ? 0u : m_loose_box.j1, std::min(j + 1, n - 1));
}

// A pass of the loose ground sliding (core/ground_slump.h), on the window's
// bed with the water over each cell as last looked at (its corner's level
// over the cell's ground; none looked at yet: dry). Ground that moved is
// the renderer's bed from the next frame (one upload), and what the
// terrain takes when the window is gone (m_worn). The water follows its
// bed by itself: ground sliding into a pool lifts the water over it, which
// runs off level. Not still while ground moves to be seen.
render::WaterLook WaterWake::muddied(const render::WaterLook& look, float mud) {
    const float m = std::isfinite(mud) ? std::clamp(mud, 0.0f, 1.0f) : 0.0f;
    render::WaterLook out = look;
    // (Wet earth scattered back; as turbid as water gets with all of it stirred in.)
    const Vec3 earth{0.18f, 0.13f, 0.08f};
    out.color = {look.color.x + (earth.x - look.color.x) * m, look.color.y + (earth.y - look.color.y) * m,
                 look.color.z + (earth.z - look.color.z) * m};
    out.turbidity = look.turbidity + (1.0f - look.turbidity) * m;
    return out;
}

bool WaterWake::look_for_frame(std::span<const render::WaterLook> looks, u32 look, float mud,
                               std::vector<render::WaterLook>& out) {
    if (!(mud > 0.01f) || looks.size() >= render::k_max_water_looks) {
        return false;
    }
    out.assign(looks.begin(), looks.end());
    out.push_back(muddied(look < looks.size() ? looks[look] : render::WaterLook{}, mud));
    return true;
}

// What a pass moved, onto what the terrain has yet to take and all that has moved since it woke.
void WaterWake::take_moved(const GroundSlumpBox& box, std::span<const float> moved, float& most) {
    for (u32 j = box.j0; j <= box.j1; ++j) {
        for (u32 i = box.i0; i <= box.i1; ++i) {
            const usize c = m_grid->cell(i, j);
            m_worn[c] += moved[c];
            m_slid[c] += moved[c];
            most = std::max(most, std::abs(moved[c]));
        }
    }
}

// Fast water cuts and builds its bed (core/ground_carve.h) over all the ground free to move,
// once for each surface read anew (its speeds are the water's answer to the bed as it was cut
// last: on the same ones again it would cut on blind), over the seconds since. Each cell's
// water is the surface's corners round its middle, weighed by how near (a corner every `per`
// cells: the nearest alone would give blocks of cells one speed, and all the cutting to their
// edges). Returns the ground moved (m^3).
double WaterWake::carve(u32 border) {
    const u32 n = m_grid->width();
    const usize corners = static_cast<usize>(m_across) * m_down;
    const bool read = m_across >= 2 && m_down >= 2 && m_level.size() == corners && m_wet.size() == corners &&
                      m_flow_x.size() == corners && m_flow_z.size() == corners && m_corner_spacing > 0.0f;
    // (Once cutting has held the window awake as long as it may, k_carve_awake, the bed is cut
    // no more until it is struck again: a river that would cut for ever, a giant's crater in
    // its bed, keeps the walls sliding and the water moving and never lets the window sleep.)
    if (!m_settings.carve || !read || m_free_box.i1 < m_free_box.i0 || m_carve_held >= k_carve_awake) {
        m_carve_rest = true;
        m_carve_seen = false;
        return 0.0;
    }
    if (m_read == m_carve_read) {
        if (m_carve_since > 4.0 * k_compare_seconds) {
            m_carve_rest = true; // (none read for a while: the water not drawn)
        }
        return 0.0;
    }
    const float seconds = static_cast<float>(std::min(m_carve_since, 2.0 * k_compare_seconds));
    m_carve_read = m_read;
    m_carve_since = 0.0;
    const GroundSlumpBox box{std::max(m_free_box.i0, border), std::max(m_free_box.j0, border),
                             std::min(m_free_box.i1, n - border - 1), std::min(m_free_box.j1, n - border - 1)};
    if (border == 0 || box.i1 < box.i0 || box.j1 < box.j0 || !(seconds > 0.0f)) {
        m_carve_rest = true;
        return 0.0;
    }
    m_deep.resize(m_bed.size());
    m_speed_x.resize(m_bed.size());
    m_speed_z.resize(m_bed.size());
    const float per = std::max(1.0f, std::round(m_corner_spacing / m_grid->spacing()));
    // (The ring round the box too: the pass reads it. border >= 1, so inside the grid.)
    for (u32 j = box.j0 - 1; j <= box.j1 + 1; ++j) {
        const float v = std::min((static_cast<float>(j) + 0.5f) / per, static_cast<float>(m_down - 1));
        const u32 cj = std::min(static_cast<u32>(v), m_down - 2);
        const float fv = v - static_cast<float>(cj);
        for (u32 i = box.i0 - 1; i <= box.i1 + 1; ++i) {
            const float u = std::min((static_cast<float>(i) + 0.5f) / per, static_cast<float>(m_across - 1));
            const u32 ci = std::min(static_cast<u32>(u), m_across - 2);
            const float fu = u - static_cast<float>(ci);
            const usize at = static_cast<usize>(cj) * m_across + ci;
            const usize of[4] = {at, at + 1, at + m_across, at + m_across + 1};
            const float weight[4] = {(1.0f - fu) * (1.0f - fv), fu * (1.0f - fv), (1.0f - fu) * fv, fu * fv};
            float wet = 0.0f, level = 0.0f, x = 0.0f, z = 0.0f;
            for (u32 k = 0; k < 4; ++k) {
                if (m_wet[of[k]] != 0) {
                    wet += weight[k];
                    level += weight[k] * m_level[of[k]];
                    x += weight[k] * m_flow_x[of[k]]; // (dry corners: no speed)
                    z += weight[k] * m_flow_z[of[k]];
                }
            }
            const usize c = m_grid->cell(i, j);
            const bool water = wet > 0.0f && !no_ground(m_bed[c]);
            m_deep[c] = water ? std::max(level / wet - m_bed[c], 0.0f) : 0.0f;
            m_speed_x[c] = m_deep[c] > 0.0f ? x : 0.0f;
            m_speed_z[c] = m_deep[c] > 0.0f ? z : 0.0f;
        }
    }
    const double cut = carve_ground(n, n, m_grid->spacing(), seconds, m_bed, m_deep, m_speed_x, m_speed_z, m_loose,
                                    border, m_settings.carving, m_carve_sum, m_cut, m_carve_scratch, box);
    m_carve_rest = !(cut > 0.0);
    if (m_carve_rest) {
        return 0.0;
    }
    float most = 0.0f;
    take_moved(box, m_cut, most);
    // The cells it loosened are the slide's to look at, and the terrain's to take.
    for (u32 j = box.j0; j <= box.j1; ++j) {
        for (u32 i = box.i0; i <= box.i1; ++i) {
            if (m_cut[m_grid->cell(i, j)] != 0.0f) {
                const bool none = m_loose_box.i1 < m_loose_box.i0;
                m_loose_box.i0 = std::min(none ? i : m_loose_box.i0, i > 0 ? i - 1 : 0);
                m_loose_box.j0 = std::min(none ? j : m_loose_box.j0, j > 0 ? j - 1 : 0);
                m_loose_box.i1 = std::max(none ? 0u : m_loose_box.i1, std::min(i + 1, n - 1));
                m_loose_box.j1 = std::max(none ? 0u : m_loose_box.j1, std::min(j + 1, n - 1));
            }
        }
    }
    m_carved += cut;
    ++m_carves;
    m_carve_seen = most > k_carve_still * seconds && m_carve_held < k_carve_awake;
    if (m_carve_seen) {
        m_carve_held += static_cast<double>(seconds);
        m_still = 0.0; // (ground still being cut to be seen: not asleep yet)
    }
    return cut;
}

void WaterWake::slump(double seconds) {
    if (m_grid && seconds > 0.0) {
        // Mud settles: by half in 8 s while ground still moves, in 1.5 s once it rests (or never slides).
        m_mud *= static_cast<float>(std::exp2(-seconds / (m_slump_rest || !m_settings.slump ? 1.5 : 8.0)));
        // No surface read for a second and some frames (the water not drawn; one slow frame is
        // not that): not heard on what it was, and not still on what it was either.
        m_unwatched = std::min(m_unwatched + 1, 1000u);
        if (m_unwatched > 3 && m_clock - m_read_at > 2.0 * k_compare_seconds) {
            m_rush.loud = 0.0f;
            m_still = 0.0;
        }
    }
    if (!m_settings.slump || !m_grid || m_loose.size() != m_bed.size()) {
        return;
    }
    // (At rest: looked at once a second only, for ground the water has reached since.)
    m_slump_since += seconds;
    m_worn_since += seconds;
    m_carve_since += seconds;

    const double every = m_slump_rest ? 1.0 : static_cast<double>(m_settings.slump_seconds);
    if (m_slump_since < every) {
        return;
    }
    // (A pass a frame at most; what is over is kept, so slow frames do not slow the slide much.)
    m_slump_since = std::min(m_slump_since - every, every);
    const u32 n = m_grid->width();
    const u32 border = std::min(m_settings.sponge, n / 4);
    // Fast water first, then what it left too steep slides.
    const double carved_now = carve(border);
    // (The loose cells' box inside the held edge, as the pass has it.)
    const GroundSlumpBox box{std::max(m_loose_box.i0, border), std::max(m_loose_box.j0, border),
                             std::min(m_loose_box.i1, n - border - 1), std::min(m_loose_box.j1, n - border - 1)};
    if (m_loose_box.i1 < m_loose_box.i0 || box.i1 < box.i0 || box.j1 < box.j0) {
        m_slump_rest = m_carve_rest; // (nothing loose: at rest unless water cuts)
        if (carved_now > 0.0 && m_carve_seen) {
            m_mud = std::min(1.0f, m_mud + static_cast<float>(carved_now / k_mud_volume));
        }
        return;
    }
    std::span<const float> over; // (none looked at yet: dry)
    if (m_across >= 2 && m_level.size() == static_cast<usize>(m_across) * m_down &&
        m_wet.size() == m_level.size() && m_corner_spacing > 0.0f) {
        const u32 per = std::max(
            1u, static_cast<u32>(std::lround(m_corner_spacing / m_grid->spacing())));
        m_over.resize(m_bed.size());
        for (u32 j = box.j0; j <= box.j1; ++j) {
            const u32 cj = std::min((j + (per + 1) / 2) / per, m_down - 1);
            for (u32 i = box.i0; i <= box.i1; ++i) {
                const usize corner =
                    static_cast<usize>(cj) * m_across + std::min((i + (per + 1) / 2) / per, m_across - 1);
                const usize c = m_grid->cell(i, j);
                m_over[c] = m_wet[corner] != 0 && !no_ground(m_bed[c])
                                ? std::max(m_level[corner] - m_bed[c], 0.0f)
                                : 0.0f;
            }
        }
        over = m_over;
    }
    const double moved = slump_ground(n, n, m_grid->spacing(), m_bed, over, m_loose, border,
                                      m_settings.slumping, m_moved, box, m_rest);
    m_slump_rest = !(moved > 0.0) && m_carve_rest;
    if (!(moved > 0.0) && !(carved_now > 0.0)) {
        return;
    }
    // (Once carving alone has kept the window awake as long as it may, k_carve_awake, what
    // still moves stirs no more in: a river that cuts for ever does not keep it awake by mud.)
    // (And a bed cut too slowly to be seen, however wide, stirs none in either: mud would hold
    // awake a window its carving does not.)
    // (Nor does ground creeping too slowly to be seen, k_slump_still: over a giant's crater,
    // cells metres wide, such a creep is cubic metres a minute and kept the mud up for good.)
    float most = 0.0f;
    if (moved > 0.0) {
        take_moved(box, m_moved, most);
        m_slumped += moved;
        ++m_slumps;
    }
    {
        const double stirred = (most > k_slump_still ? moved : 0.0) + (m_carve_seen ? carved_now : 0.0);
        m_mud = std::min(1.0f, m_mud + static_cast<float>(stirred / k_mud_volume));
    }
    // Where what slid loosened the box's outermost cells: a cell wider that way from now.
    bool west = false, east = false, south = false, north = false;
    for (u32 j = box.j0; j <= box.j1; ++j) {
        west = west || m_loose[m_grid->cell(box.i0, j)] == k_ground_loose;
        east = east || m_loose[m_grid->cell(box.i1, j)] == k_ground_loose;
    }
    for (u32 i = box.i0; i <= box.i1; ++i) {
        south = south || m_loose[m_grid->cell(i, box.j0)] == k_ground_loose;
        north = north || m_loose[m_grid->cell(i, box.j1)] == k_ground_loose;
    }
    m_loose_box = {box.i0 - (west && box.i0 > 0 ? 1 : 0), box.j0 - (south && box.j0 > 0 ? 1 : 0),
                   std::min(box.i1 + (east ? 1 : 0), n - 1), std::min(box.j1 + (north ? 1 : 0), n - 1)};
    m_worn_any = true;
    if (most > k_slump_still) {
        m_still = 0.0; // (ground still sliding to be seen: not asleep yet; its last creep may be cut short)
    }
    m_input.bed = m_bed;
    ++m_input.bed_version;
}

// The bed as rough as keeps the water at its flow down its own slope (`levels`: its level a
// cell, k_dry where none; `depth` how deep).
void WaterWake::fit_roughness(ShallowWater& grid, const std::vector<float>& levels, const std::vector<float>& depth,
                              const std::vector<float>& flow_x, const std::vector<float>& flow_z) {
    const u32 n = grid.width();
    const float spacing = grid.spacing();
    {
        double rough = 0.0, weight = 0.0;
        bool river_cells = false;
        const float dry = k_dry * 0.5f; // (k_dry where no water)
        for (u32 j = 1; j + 1 < n; ++j) {
            for (u32 i = 1; i + 1 < n; ++i) {
                const usize c = grid.cell(i, j);
                const double speed = std::sqrt(static_cast<double>(flow_x[c]) * flow_x[c] + static_cast<double>(flow_z[c]) * flow_z[c]);
                const double deep = static_cast<double>(depth[c]);
                const float west = levels[c - 1], east = levels[c + 1], south = levels[c - n], north = levels[c + n];
                if (!(speed > 0.1) || !(deep > 0.05) || !std::isfinite(speed) || west <= dry || east <= dry ||
                    south <= dry || north <= dry) {
                    continue;
                }
                river_cells = true;
                // How steeply its surface falls the way it runs.
                const double fall = -(static_cast<double>(east - west) * flow_x[c] + static_cast<double>(north - south) * flow_z[c]) /
                                    (2.0 * static_cast<double>(spacing) * speed);
                if (!(fall > 0.0)) {
                    continue; // (level there, or made running uphill: nothing to learn from)
                }
                // (By depth; each within what a bed can be: one beside another water's level
                // reads a fall that is not there.)
                rough += deep * std::clamp(std::cbrt(deep * deep) * std::sqrt(fall) / speed, k_rough_least, k_rough_most);
                weight += deep;
            }
        }
        if (weight > 0.0) {
            grid.set_roughness(static_cast<float>(std::clamp(rough / weight, k_rough_least, k_rough_most)));
        } else if (river_cells) {
            // A river level all along (or made uphill): it coasts on its held speed.
            grid.set_roughness(static_cast<float>(k_rough_least));
        }
    }
}

// A new window's state, before its cells are filled in (wake, wake_edit).
void WaterWake::begin_window(usize cells) {
    m_woken.assign(cells, k_dry);
    m_hole.assign(cells, 0);
    m_worn.assign(cells, 0.0f);
    m_slid.assign(cells, 0.0f);
    m_rest.assign(cells, 0.0f);
    m_loose.assign(cells, k_ground_fixed);
    m_loose_box = {1, 1, 0, 0}; // (none)
    m_free_box = {1, 1, 0, 0};
    m_carve_sum.assign(cells, 0.0f);
    m_carve_read = m_read;
    m_carve_since = 0.0;
    m_carve_held = 0.0;
    m_carve_rest = true;
    m_mud = 0.0f;
    m_rush = {};
    m_worn_any = false;
    m_slump_since = 0.0;
    m_slump_rest = false;
    m_slumped = 0.0;
    m_carved = 0.0;
    m_lack = -1.0;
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
    begin_window(grid->cells());
    const u32 sponge = std::min(m_settings.sponge, n / 4);
    // The water at a cell's middle: looked up on corners of blocks of
    // k_block cells first; a block whose corners all lie in the same still
    // water (a lake's middle) takes it without looking again, the rest (a
    // shore, a river) cell by cell.
    constexpr u32 k_block = 4;
    const WaterOver over(scene.water, m_origin.x, m_origin.z, spacing, n, n);
    const auto look_up = [&](u32 i, u32 j) { return over.at(i, j); };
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
            // The ground before the dent: the water stood on that, and it lay at rest so.
            const double dx = x - mark.x, dz = z - mark.z;
            const double past = reach + 2.0 * scene.terrain.spacing(); // (the dent's triangles)
            const float before = now - (dx * dx + dz * dz <= past * past
                                            ? sampled_offset(mark, scene.terrain.spacing(), x, z)
                                            : 0.0f);
            m_rest[c] = before;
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
            const float level = static_cast<float>(w->level - m_origin.y);
            m_woken[c] = level;
            m_hole[c] = before - now > k_hole_least ? 1 : 0;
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
    // A river starts at its flow.
    grid->set_velocity(flow_x, flow_z);
    // The band round the window lets it in and out at that flow (calmed to none it would start
    // from rest inside: a step down at the upstream side, a standing wave and a flood further
    // on), and the bed is as rough as keeps it at that flow down its own slope: the river as
    // made is the window's water at rest.
    grid->set_held_velocity(flow_x, flow_z);
    fit_roughness(*grid, m_woken, grid->depth(), flow_x, flow_z);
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
    m_own.resize(flow_x.size());
    for (usize c = 0; c < flow_x.size(); ++c) {
        const float own = std::sqrt(flow_x[c] * flow_x[c] + flow_z[c] * flow_z[c]);
        m_own[c] = std::isfinite(own) ? own : 0.0f;
    }
    m_body = static_cast<u32>(here.water - scene.water.data());
    m_edit = false;
    m_input.lift = m_lift;
    m_input.bed = m_bed;
    m_hold = m_grid->hold();
    m_out_drop = 0.0f;
    find_outflow(*here.water, mark, flow_x, flow_z);
    loosen_round(scene, mark); // (what the dent struck may slide, wet or dry)
}

// A dent struck in the window: its cells' ground lowered (or its rim
// raised) by what the dent did there. (Not read off the terrain again:
// the terrain has taken slid ground between the cells' middles, so it is
// no longer the bed to the centimetre.) `in_bed`: the window woke this
// very frame on ground that had this dent in it already: its bed has it,
// and the ground as it lay at rest was without it.
void WaterWake::dent_inside(const world::Scene& scene, const PhysicsState::DentMark& mark,
                            bool in_bed) {
    const double s = m_grid->spacing();
    const double reach = world::dent_reach(mark.dent);
    const double past = reach + 2.0 * scene.terrain.spacing(); // (the dent's triangles)
    const u32 n = m_grid->width();
    const auto first = [&](double at) {
        return static_cast<u32>(std::clamp(std::floor(at / s), 0.0, static_cast<double>(n - 1)));
    };
    const u32 i0 = first(mark.x - past - m_origin.x), i1 = first(mark.x + past - m_origin.x);
    const u32 j0 = first(mark.z - past - m_origin.z), j1 = first(mark.z + past - m_origin.z);
    for (u32 j = j0; j <= j1; ++j) {
        for (u32 i = i0; i <= i1; ++i) {
            const usize c = m_grid->cell(i, j);
            const double x = m_origin.x + (i + 0.5) * s, z = m_origin.z + (j + 0.5) * s;
            const double dx = x - mark.x, dz = z - mark.z;
            if (no_ground(m_bed[c]) || dx * dx + dz * dz > past * past) {
                continue;
            }
            const float off = sampled_offset(mark, scene.terrain.spacing(), x, z);
            if (off < -k_hole_least) {
                m_hole[c] = 1;
            }
            if (in_bed) {
                m_rest[c] -= off;
            } else {
                m_bed[c] += off;
            }
        }
    }
    m_input.bed = m_bed;
    ++m_input.bed_version;
    m_lack = -1.0; // (more ground struck: what it lacks is looked at afresh, the river running as it did)
    loosen_round(scene, mark);
}

void WaterWake::stand(std::span<const FootfallState::FootNow> feet) {
    std::fill(m_next_lift.begin(), m_next_lift.end(), 0.0f);
    m_feet_in = false;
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
                m_feet_in = m_feet_in || m_next_lift[c] > 0.0f;
            }
        }
    }
    if (m_next_lift != m_lift) {
        m_lift.swap(m_next_lift);
        m_input.lift = m_lift;
        ++m_input.lift_version;
    }
}

// --- Live water in the editor (piece 3a) ---

std::vector<world::Water> WaterWake::standing(const world::Scene& scene, std::vector<world::Water> lakes, double step) {
    if (!(step > 0.0) || !std::isfinite(step)) step = 1.0;
    // (Water let go goes on draining: what runs into it drains too.)
    // Only bodies near them are looked at (a scene of many is not walked for each point).
    double bx0 = 1e300, bz0 = 1e300, bx1 = -1e300, bz1 = -1e300;
    for (const world::Water& lake : lakes) {
        double x0 = 0.0, z0 = 0.0, x1 = 0.0, z1 = 0.0;
        if (!world::water_bounds(lake, x0, z0, x1, z1)) continue;
        bx0 = std::min(bx0, x0 - 2.0 * step);
        bz0 = std::min(bz0, z0 - 2.0 * step);
        bx1 = std::max(bx1, x1 + 2.0 * step);
        bz1 = std::max(bz1, z1 + 2.0 * step);
    }
    std::vector<world::Water> all;
    for (const world::Water& w : scene.water) {
        double x0 = 0.0, z0 = 0.0, x1 = 0.0, z1 = 0.0;
        if (w.kind == world::WaterKind::sea || (world::water_bounds(w, x0, z0, x1, z1) && x1 >= bx0 && x0 <= bx1 &&
                                                z1 >= bz0 && z0 <= bz1)) {
            all.push_back(w);
        }
    }
    all.insert(all.end(), lakes.begin(), lakes.end());
    bool dropped = true;
    while (dropped && !lakes.empty()) {
        dropped = false;
        for (usize k = 0; k < lakes.size(); ++k) {
            const world::Water& lake = lakes[k];
            const std::span<const world::Water> own(&lakes[k], 1);
            // (Its own level among `all` is never lower than itself: only others' count.)
            bool drains = false;
            const usize every = std::max<usize>(1, lake.outline.size() / 256); // (at most 256 points a lake)
            for (usize v = 0; v < lake.outline.size(); v += every) {
                const world::WaterPoint& p = lake.outline[v];
                for (const auto& [dx, dz] : {std::pair{step, 0.0}, std::pair{-step, 0.0}, std::pair{0.0, step}, std::pair{0.0, -step}}) {
                    const double x = p.x + dx, z = p.z + dz;
                    if (world::water_at(own, x, z)) continue; // (inside it)
                    const std::optional<double> ground = scene.terrain.height_at(x, z);
                    if (!ground || !(*ground < static_cast<double>(lake.level))) continue; // (its rim)
                    const auto there = world::water_at(all, x, z);
                    if (there && there->level < lake.level - 0.02f && static_cast<double>(there->level) > *ground) {
                        drains = true;
                        break;
                    }
                }
                if (drains) break;
            }
            if (drains) {
                lakes.erase(lakes.begin() + static_cast<std::ptrdiff_t>(k));
                dropped = true;
                break;
            }
        }
    }
    return lakes;
}

std::vector<WaterWake::EditBox> WaterWake::edited_each(std::span<const world::Water> before,
                                                       std::span<const world::Water> after, bool removals) {
    std::vector<EditBox> out;
    const auto take = [](std::optional<EditBox>& box, const world::Water& w) {
        double x0 = 0.0, z0 = 0.0, x1 = 0.0, z1 = 0.0;
        if (!world::water_bounds(w, x0, z0, x1, z1)) return;
        if (!box) {
            box = EditBox{x0, z0, x1, z1, 0, false};
            return;
        }
        box->x0 = std::min(box->x0, x0);
        box->z0 = std::min(box->z0, z0);
        box->x1 = std::max(box->x1, x1);
        box->z1 = std::max(box->z1, z1);
    };
    const auto same_shape = [](const world::Water& a, const world::Water& b) {
        return a.kind == b.kind && a.visible == b.visible && a.level == b.level && a.outline == b.outline &&
               a.path == b.path && a.flow == b.flow;
    };
    for (usize i = 0; i < after.size(); ++i) {
        const world::Water& w = after[i];
        if (w.kind == world::WaterKind::sea || w.from_recipe || !w.visible) continue;
        const auto was = std::ranges::find_if(before, [&](const world::Water& b) { return b.name == w.name; });
        if (was != before.end() && same_shape(*was, w)) continue;
        std::optional<EditBox> box;
        take(box, w);
        if (was != before.end() && was->visible && was->kind != world::WaterKind::sea) take(box, *was);
        if (box) {
            box->body = static_cast<u32>(i);
            out.push_back(*box);
        }
    }
    if (removals) {
        for (const world::Water& w : before) {
            if (w.kind == world::WaterKind::sea || w.from_recipe || !w.visible) continue;
            const bool kept = std::ranges::any_of(after, [&](const world::Water& a) { return a.name == w.name && a.visible; });
            if (kept) continue;
            std::optional<EditBox> box;
            take(box, w);
            if (box) {
                box->removal = true; // (its look: the first body's; the water drains. None left: it stops)
                out.push_back(*box);
            }
        }
    }
    return out;
}

std::optional<WaterWake::EditBox> WaterWake::edited(std::span<const world::Water> before,
                                                    std::span<const world::Water> after, bool removals) {
    const std::vector<EditBox> parts = edited_each(before, after, removals);
    if (parts.empty()) return std::nullopt;
    EditBox box = parts.front();
    for (const EditBox& p : parts) {
        box.x0 = std::min(box.x0, p.x0);
        box.z0 = std::min(box.z0, p.z0);
        box.x1 = std::max(box.x1, p.x1);
        box.z1 = std::max(box.z1, p.z1);
    }
    box.body = parts.front().removal ? 0 : parts.front().body;
    box.removal = false;
    return box;
}

std::optional<WaterWake::EditBox> WaterWake::gather(std::span<const EditBox> parts, const EditBox* moving) {
    std::vector<u8> in(parts.size(), 0);
    std::optional<EditBox> box;
    const auto add = [&](usize k) {
        in[k] = 1;
        if (!box) {
            box = parts[k];
            return;
        }
        box->x0 = std::min(box->x0, parts[k].x0);
        box->z0 = std::min(box->z0, parts[k].z0);
        box->x1 = std::max(box->x1, parts[k].x1);
        box->z1 = std::max(box->z1, parts[k].z1);
        if (box->removal && !parts[k].removal) box->body = parts[k].body; // (a body there now: its look)
        box->removal = box->removal && parts[k].removal;
    };
    if (moving != nullptr) {
        for (usize k = 0; k < parts.size(); ++k) {
            if (near_edit(parts[k], *moving)) add(k);
        }
        if (box) { // (with what moves)
            const u32 body = box->removal ? 0 : box->body; // (removals alone: the first body's look, as edited())
            box->x0 = std::min(box->x0, moving->x0);
            box->z0 = std::min(box->z0, moving->z0);
            box->x1 = std::max(box->x1, moving->x1);
            box->z1 = std::max(box->z1, moving->z1);
            box->body = body;
            box->removal = false;
        }
    }
    if (!box) {
        // The last that changes water there (a removal alone, far from what moves: simply gone).
        for (usize k = parts.size(); k-- > 0;) {
            if (!parts[k].removal) {
                add(k);
                break;
            }
        }
        if (!box && moving == nullptr && !parts.empty()) add(parts.size() - 1);
    }
    if (!box) return box;
    for (bool grew = true; grew;) {
        grew = false;
        for (usize k = 0; k < parts.size(); ++k) {
            if (in[k] == 0 && near_edit(parts[k], *box)) {
                add(k);
                grew = true;
            }
        }
    }
    box->removal = false;
    return box;
}

bool WaterWake::wake_edit(const world::Scene& scene, std::span<const world::Water> before, const EditBox& box,
                          const render::WaterSimSurface* surface) {
    if (box.body >= scene.water.size()) return false;
    const double wide = std::max({box.x1 - box.x0, box.z1 - box.z0, 1.0});
    const double want = wide * (1.0 + 2.0 * k_edit_margin);
    // Its side: the box, a margin round it of at least 8 cells, a whole number of quads.
    const u32 most = render::k_water_sim_cells;
    const float spacing =
        m_settings.spacing > 0.0f
            ? m_settings.spacing
            : std::clamp(static_cast<float>(want / static_cast<double>(std::max(m_settings.cells, 48u) - 16u)), 0.5f, 4.0f);
    // (A hair under: the spacing made from `want` rounds a whole cell over it.)
    u32 n = std::max(m_settings.cells, static_cast<u32>(std::ceil(want / static_cast<double>(spacing) - 1e-3)) + 16u);
    n += n % 2u;
    if (n > most) return false;
    // Woken already at this spacing, and the box (with its 8 cells) inside: the same window (a drag
    // does not move or grow it).
    const double edge = 8.0 * static_cast<double>(spacing);
    const bool same_window = m_grid && m_edit && m_grid->spacing() == spacing && box.x0 - edge >= m_origin.x &&
                             box.z0 - edge >= m_origin.z &&
                             box.x1 + edge <= m_origin.x + static_cast<double>(spacing) * m_grid->width() &&
                             box.z1 + edge <= m_origin.z + static_cast<double>(spacing) * m_grid->height();
    if (same_window) n = m_grid->width();
    // (Draining already, in this window: it goes on draining.)
    std::vector<u8> was_draining;
    if (same_window) was_draining.swap(m_drain);

    // What was moving, to start from (the window as the GPU last finished it: level and flow).
    const bool from_surface = surface != nullptr && m_grid && surface->start == m_wakes && surface->across >= 2 &&
                              surface->down >= 2 && surface->spacing > 0.0f &&
                              surface->level.size() == static_cast<usize>(surface->across) * surface->down &&
                              surface->flow_x.size() == surface->level.size() &&
                              surface->flow_z.size() == surface->level.size();
    const DVec3 was_origin = m_origin;
    struct Was {
        double level;
        float flow_x, flow_z;
    };
    const auto was_at = [&](double x, double z) -> std::optional<Was> {
        const double u = (x - was_origin.x) / static_cast<double>(surface->spacing);
        const double v = (z - was_origin.z) / static_cast<double>(surface->spacing);
        if (!(u >= 0.0) || !(v >= 0.0) || u > static_cast<double>(surface->across - 1) ||
            v > static_cast<double>(surface->down - 1)) {
            return std::nullopt;
        }
        const u32 i = std::min(static_cast<u32>(u), surface->across - 2);
        const u32 j = std::min(static_cast<u32>(v), surface->down - 2);
        const double fu = u - i, fv = v - j;
        const auto mixed = [&](const std::vector<float>& f) {
            const auto at = [&](u32 a, u32 b) { return static_cast<double>(f[static_cast<usize>(b) * surface->across + a]); };
            return (at(i, j) * (1.0 - fu) + at(i + 1, j) * fu) * (1.0 - fv) +
                   (at(i, j + 1) * (1.0 - fu) + at(i + 1, j + 1) * fu) * fv;
        };
        return Was{was_origin.y + mixed(surface->level), static_cast<float>(mixed(surface->flow_x)),
                   static_cast<float>(mixed(surface->flow_z))};
    };

    const world::Water& body = scene.water[box.body];
    const double base = body.kind == world::WaterKind::river && !body.path.empty()
                            ? static_cast<double>(body.path.front().level)
                            : static_cast<double>(body.level);
    const double side = static_cast<double>(spacing) * n;
    const DVec3 origin = same_window ? DVec3{m_origin.x, m_origin.y, m_origin.z}
                                     : DVec3{0.5 * (box.x0 + box.x1) - 0.5 * side, std::isfinite(base) ? base : 0.0,
                                             0.5 * (box.z0 + box.z1) - 0.5 * side};
    auto grid = std::make_unique<ShallowWater>(n, n, spacing);
    begin_window(grid->cells());
    m_origin = origin;
    const WaterOver old_water(before, m_origin.x, m_origin.z, spacing, n, n);
    const WaterOver new_water(scene.water, m_origin.x, m_origin.z, spacing, n, n);
    // Bodies new since (none of their water before: they fill where they lie) and rivers changed
    // (their ends let water in and out), by their place in the scene's water.
    std::vector<u8> added(scene.water.size(), 0);
    std::vector<const world::Water*> ends;
    for (usize k = 0; k < scene.water.size(); ++k) {
        const world::Water& w = scene.water[k];
        const auto was = std::ranges::find_if(before, [&](const world::Water& b) { return b.name == w.name; });
        if (was == before.end() || !was->visible) added[k] = 1;
        if (w.kind == world::WaterKind::river && w.visible && w.path.size() >= 2 && (was == before.end() || !(*was == w))) {
            ends.push_back(&w);
        }
    }
    std::vector<float> flow_x(grid->cells(), 0.0f), flow_z(grid->cells(), 0.0f);
    std::vector<float> held_x(grid->cells(), 0.0f), held_z(grid->cells(), 0.0f);
    std::vector<float> after_level(grid->cells(), k_dry), after_depth(grid->cells(), 0.0f);
    m_hold_of.assign(grid->cells(), k_held_by_none);
    m_drain.assign(grid->cells(), 0);
    // Whether the water here before was a body's that is gone from here now: every body that stood over
    // the ground here before (by name) is gone, or its new outline leaves it out. (A lake lowered keeps
    // its outline: what a hollow in it holds stays; a pond taken away inside a lake under its level goes.)
    const auto gone_from = [&](u32 i, u32 j, float bed) {
        return !old_water.any(i, j, [&](const world::WaterHere& was) {
            return static_cast<double>(was.level) - m_origin.y > static_cast<double>(bed) &&
                   new_water.any(i, j, [&](const world::WaterHere& now) { return now.water->name == was.water->name; });
        });
    };
    const u32 sponge = std::min(m_settings.sponge, n / 4);
    // (Each row writes its own cells alone: on every worker, or a river a kilometre long stood the frame still at
    // each step of a drag.)
    const auto rows = [&](usize from, usize to) {
        for (u32 j = static_cast<u32>(from); j < to; ++j) {
            for (u32 i = 0; i < n; ++i) {
                const usize c = grid->cell(i, j);
                const double x = m_origin.x + (i + 0.5) * spacing;
                const double z = m_origin.z + (j + 0.5) * spacing;
                const std::optional<double> ground = scene.terrain.height_at(x, z);
                const float bed = ground ? static_cast<float>(*ground - m_origin.y) : k_no_ground;
                grid->bed()[c] = bed;
                m_rest[c] = bed;
                // The water before: as it was moving, else as the scene had it.
                const std::optional<world::WaterHere> old = old_water.at(i, j);
                std::optional<double> start;
                if (from_surface) {
                    if (const std::optional<Was> was = was_at(x, z)) {
                        start = was->level;
                        flow_x[c] = was->flow_x;
                        flow_z[c] = was->flow_z;
                    }
                }
                if (!start && old) {
                    start = static_cast<double>(old->level);
                    flow_x[c] = old->flow_x;
                    flow_z[c] = old->flow_z;
                }
                const float start_level = start ? static_cast<float>(*start - m_origin.y) : bed;
                const float deep = ground ? std::max(start_level - bed, 0.0f) : 0.0f;
                grid->depth()[c] = deep;
                if (deep > 0.0f) {
                    m_woken[c] = start_level;
                } else {
                    flow_x[c] = flow_z[c] = 0.0f;
                }
                const std::optional<world::WaterHere> now = new_water.at(i, j);
                if (!ground) continue;
                const float level = now ? static_cast<float>(static_cast<double>(now->level) - m_origin.y) : k_dry;
                if (!now || !(level > bed)) {
                    // Water a body had here before that no body stands over now (a shore drawn in, a lake moved
                    // or taken away, also inside another's outline over its level), or draining already: drained.
                    // (A lake lowered keeps its outline: what a hollow in it holds stays.)
                    const bool gone = old && deep > 0.0f && gone_from(i, j, bed);
                    const bool draining = c < was_draining.size() && was_draining[c] != 0;
                    if (deep > 0.0f && (gone || draining)) {
                        grid->hold()[c] = bed;
                        grid->hold_rate()[c] = m_settings.edit_pull;
                        m_drain[c] = 1;
                    }
                    continue;
                }
                // After: its new level where it stands over the ground (an outline over higher ground holds none).
                const usize at = static_cast<usize>(now->water - scene.water.data());
                after_level[c] = level;
                after_depth[c] = level - bed;
                held_x[c] = now->flow_x;
                held_z[c] = now->flow_z;
                // Held at it where it was water before too, or the body is new (it fills where it lies);
                // round the window's side, at the scene's.
                float rate = deep > 0.0f || (at < added.size() && added[at] != 0) ? m_settings.edit_pull : 0.0f;
                const u32 in = std::min(std::min(i, j), std::min(n - 1 - i, n - 1 - j));
                if (in < sponge) {
                    const float out = 1.0f - static_cast<float>(in) / static_cast<float>(sponge);
                    rate = std::max(rate, m_settings.pull * out * out);
                }
                if (rate > 0.0f) {
                    grid->hold()[c] = level;
                    grid->hold_rate()[c] = rate;
                    m_hold_of[c] = static_cast<u32>(at);
                }
            }
        }
    };
    if (m_jobs != nullptr) m_jobs->parallel_for(n, 16, rows);
    else rows(0, n);
    // A river changed: water comes in at its first point and goes out at its last, at its own level
    // and flow there (a new bed fills from upstream and runs on).
    for (const world::Water* river : ends) {
        for (const world::RiverPoint* p : {&river->path.front(), &river->path.back()}) {
            const double reach = 0.5 * static_cast<double>(p->width) + static_cast<double>(spacing);
            const double fi0 = (p->x - reach - m_origin.x) / spacing, fi1 = (p->x + reach - m_origin.x) / spacing;
            const double fj0 = (p->z - reach - m_origin.z) / spacing, fj1 = (p->z + reach - m_origin.z) / spacing;
            if (fi1 < 0.0 || fj1 < 0.0 || fi0 >= n || fj0 >= n) continue;
            const u32 i0 = static_cast<u32>(std::max(fi0, 0.0)), i1 = std::min(static_cast<u32>(fi1), n - 1);
            const u32 j0 = static_cast<u32>(std::max(fj0, 0.0)), j1 = std::min(static_cast<u32>(fj1), n - 1);
            for (u32 j = j0; j <= j1; ++j) {
                for (u32 i = i0; i <= i1; ++i) {
                    const usize c = grid->cell(i, j);
                    if (after_level[c] <= k_dry * 0.5f) continue;
                    grid->hold()[c] = after_level[c];
                    grid->hold_rate()[c] = std::max(grid->hold_rate()[c], m_settings.pull);
                    m_hold_of[c] = static_cast<u32>(river - scene.water.data());
                }
            }
        }
    }
    grid->set_velocity(flow_x, flow_z);
    grid->set_held_velocity(held_x, held_z);
    fit_roughness(*grid, after_level, after_depth, held_x, held_z);
    m_grid = std::move(grid);
    m_scene = scene.identity();
    m_water = scene.water;
    m_bed = m_grid->bed();
    m_lift.assign(m_grid->cells(), 0.0f);
    m_next_lift = m_lift;
    ++m_wakes;
    ++m_edit_wakes;
    m_input = {};
    m_input.start = m_wakes;
    m_input.grid = m_grid.get();
    m_input.origin = m_origin;
    m_input.look = look_of(scene, &body);
    m_own.assign(m_grid->cells(), 0.0f);
    for (usize c = 0; c < m_own.size(); ++c) {
        const float own = std::sqrt(held_x[c] * held_x[c] + held_z[c] * held_z[c]);
        m_own[c] = std::isfinite(own) ? own : 0.0f;
    }
    m_body = box.body;
    m_input.lift = m_lift;
    m_input.bed = m_bed;
    m_hold = m_grid->hold();
    m_input.hold = m_hold;
    m_out_drop = 0.0f;
    m_still = 0.0;
    m_film = 0.0;
    m_level.clear();
    m_edit = true;
    m_edit_box = box;
    m_since_wake = 0.0;
    return true;
}

bool WaterWake::shift_levels(std::span<const world::Water> before, std::span<const world::Water> after) {
    if (!editing() || before.size() != after.size() || m_hold_of.size() != m_hold.size()) return false;
    // (The bodies its held cells name are the wake's: by place, so the same names in the same order.)
    if (m_water.size() != before.size()) return false;
    for (usize k = 0; k < before.size(); ++k) {
        if (m_water[k].name != before[k].name) return false;
    }
    // Only lakes' levels changed (the same bodies, in the same order, all else the same).
    std::vector<float> lift(after.size(), 0.0f);
    bool any = false;
    for (usize k = 0; k < after.size(); ++k) {
        const world::Water& a = before[k];
        const world::Water& b = after[k];
        world::Water same = a;
        same.level = b.level;
        if (!(same == b)) return false;
        if (a.level == b.level) continue;
        if (b.kind != world::WaterKind::lake || b.from_recipe) return false;
        lift[k] = b.level - a.level;
        any = true;
    }
    if (!any) return false;
    // Its held cells follow (none a lake held comes to stand under: then it wakes again instead,
    // the water there let go).
    for (usize c = 0; c < m_hold.size(); ++c) {
        const u32 at = m_hold_of[c];
        if (at >= lift.size() || lift[at] == 0.0f) continue;
        if (!(m_hold[c] + lift[at] > m_bed[c])) return false;
    }
    for (usize c = 0; c < m_hold.size(); ++c) {
        const u32 at = m_hold_of[c];
        if (at < lift.size()) m_hold[c] += lift[at];
    }
    m_input.hold = m_hold;
    ++m_input.hold_version;
    m_water.assign(after.begin(), after.end());
    m_still = 0.0;
    m_level.clear();
    return true;
}

void WaterWake::let_go(const world::Scene& scene) {
    clear(false);
    m_seen = scene.water;
    m_seen_scene = scene.identity();
    m_pending = false;
    m_pending_from.clear();
}

bool WaterWake::near_edit(const EditBox& a, const EditBox& b) {
    const double side = std::max({a.x1 - a.x0, a.z1 - a.z0, b.x1 - b.x0, b.z1 - b.z0});
    const double gap = std::max(k_edit_near, 0.25 * side);
    return a.x0 - gap <= b.x1 && b.x0 - gap <= a.x1 && a.z0 - gap <= b.z1 && b.z0 - gap <= a.z1;
}

namespace {

// A lake or river whose ground edits wake the water (as edited() takes them).
bool watched_body(const world::Water& w) {
    return w.visible && !w.from_recipe && w.kind != world::WaterKind::sea;
}

// The boxes of ground a body's water lies on: a lake's bounds, a river's stretches (each with its
// half width), so a long winding river is not its whole bounding box.
template <typename F>
void body_boxes(const world::Water& w, F&& each) {
    if (w.kind == world::WaterKind::river) {
        for (usize i = 0; i + 1 < w.path.size(); ++i) {
            const world::RiverPoint& a = w.path[i];
            const world::RiverPoint& b = w.path[i + 1];
            const double half = 0.5 * static_cast<double>(std::max(a.width, b.width));
            each(std::min(a.x, b.x) - half, std::min(a.z, b.z) - half, std::max(a.x, b.x) + half,
                 std::max(a.z, b.z) + half);
        }
        return;
    }
    double x0 = 0.0, z0 = 0.0, x1 = 0.0, z1 = 0.0;
    if (world::water_bounds(w, x0, z0, x1, z1)) each(x0, z0, x1, z1);
}

} // namespace

std::optional<u32> WaterWake::ground_body(const world::Scene& scene, const EditBox& box) const {
    const double r = k_ground_reach;
    for (usize k = 0; k < scene.water.size(); ++k) {
        const world::Water& w = scene.water[k];
        if (!watched_body(w)) continue;
        bool near = false;
        body_boxes(w, [&](double x0, double z0, double x1, double z1) {
            near = near || (x0 - r <= box.x1 && box.x0 <= x1 + r && z0 - r <= box.z1 && box.z0 <= z1 + r);
        });
        if (near) return static_cast<u32>(k);
    }
    if (editing() && m_edit_box.body < scene.water.size() && m_edit_box.x0 - r <= box.x1 && box.x0 <= m_edit_box.x1 + r &&
        m_edit_box.z0 - r <= box.z1 && box.z0 <= m_edit_box.z1 + r) {
        return m_edit_box.body;
    }
    return std::nullopt;
}

void WaterWake::watch_ground(const world::Scene& scene) {
    m_ground_stale = false;
    m_ground_valid = true;
    std::unordered_map<world::CellCoord, GroundSeen, world::CellCoordHash> was;
    was.swap(m_ground);
    const world::Terrain& t = scene.terrain;
    m_ground_since = world::Terrain::latest_version();
    m_ground_edits = t.edits();
    m_ground_terrain = t.identity();
    m_ground_tiles = t.size();
    if (t.empty()) return;
    usize copied = 0;
    const usize tile_bytes = static_cast<usize>(t.samples()) * t.samples() * sizeof(float);
    const auto keep = [&](world::CellCoord c) {
        if (m_ground.contains(c)) return;
        const world::Terrain::Heights* h = t.find(c);
        if (h == nullptr) return;
        GroundSeen seen;
        seen.version = t.version(c);
        // (Seen already as it is: its copy kept, not made again each wake.)
        if (const auto it = was.find(c); it != was.end() && it->second.version == seen.version) {
            seen.heights.swap(it->second.heights);
        }
        if (seen.heights.empty() && copied + tile_bytes <= k_ground_copy_bytes) seen.heights.assign(h->begin(), h->end());
        if (!seen.heights.empty() && copied + tile_bytes > k_ground_copy_bytes) seen.heights.clear();
        if (!seen.heights.empty()) copied += tile_bytes;
        m_ground.emplace(c, std::move(seen));
    };
    const auto watch = [&](double x0, double z0, double x1, double z1) {
        if (m_ground.size() >= k_ground_tiles_most) return;
        const world::CellCoord a = t.tile_of(x0 - k_ground_reach, z0 - k_ground_reach);
        const world::CellCoord b = t.tile_of(x1 + k_ground_reach, z1 + k_ground_reach);
        // (Wider than the cap: only its tiles there are, looked up one by one, never the whole span.)
        const double span = (static_cast<double>(b.x) - a.x + 1.0) * (static_cast<double>(b.z) - a.z + 1.0);
        if (span > static_cast<double>(k_ground_tiles_most)) {
            for (const auto& [cell, heights] : t.tiles()) {
                (void)heights;
                if (m_ground.size() >= k_ground_tiles_most) return;
                if (cell.x >= a.x && cell.x <= b.x && cell.z >= a.z && cell.z <= b.z) keep(cell);
            }
            return;
        }
        for (i32 z = a.z; z <= b.z; ++z) {
            for (i32 x = a.x; x <= b.x; ++x) {
                if (m_ground.size() >= k_ground_tiles_most) return;
                keep({x, z});
            }
        }
    };
    // What moves first (its own surroundings never left out), then the bodies' ground.
    if (editing()) watch(m_edit_box.x0, m_edit_box.z0, m_edit_box.x1, m_edit_box.z1);
    for (const world::Water& w : scene.water) {
        if (watched_body(w)) body_boxes(w, watch);
    }
}

std::vector<WaterWake::EditBox> WaterWake::ground_edited(const world::Scene& scene) {
    const world::Terrain& t = scene.terrain;
    std::vector<EditBox> out;
    if (t.edits() == m_ground_edits && t.identity() == m_ground_terrain) return out; // (nothing changed: no look)
    m_ground_edits = t.edits();
    m_ground_terrain = t.identity();
    const bool streamed = t.size() != m_ground_tiles;
    if (streamed) m_ground_stale = true; // (tiles streamed in or out: watched afresh, no edit)
    const double ts = t.tile_size();
    const double sp = t.spacing();
    const u32 n = t.samples();
    const usize whole = static_cast<usize>(n) * n;
    // Tiles changed, and, where what changed reaches a tile's side, the tile past it if it changed
    // since the last look too (a channel dug out in one stroke, past the tiles watched).
    std::vector<world::CellCoord> look;
    for (const auto& [cell, seen] : m_ground) {
        if (t.version(cell) != seen.version) look.push_back(cell);
    }
    std::vector<world::CellCoord> gone;
    usize past = 0;
    for (usize q = 0; q < look.size(); ++q) {
        const world::CellCoord cell = look[q];
        const world::Terrain::Heights* h = t.find(cell);
        auto it = m_ground.find(cell);
        if (h == nullptr) { // (streamed out or taken away: no ground, no edit)
            if (it != m_ground.end()) gone.push_back(cell);
            continue;
        }
        if (it == m_ground.end()) it = m_ground.emplace(cell, GroundSeen{}).first; // (found past a side)
        GroundSeen& seen = it->second;
        seen.version = t.version(cell);
        EditBox box{cell.x * ts - sp, cell.z * ts - sp, (cell.x + 1) * ts, (cell.z + 1) * ts, 0, false};
        bool sides[4] = {true, true, true, true}; // (-x, +x, -z, +z: what changed reaches it)
        if (seen.heights.size() == whole && h->size() == whole) {
            u32 i0 = n, j0 = n, i1 = 0, j1 = 0;
            for (u32 j = 0; j < n; ++j) {
                for (u32 i = 0; i < n; ++i) {
                    const usize k = static_cast<usize>(j) * n + i;
                    if ((*h)[k] != seen.heights[k]) {
                        i0 = std::min(i0, i);
                        i1 = std::max(i1, i);
                        j0 = std::min(j0, j);
                        j1 = std::max(j1, j);
                    }
                }
            }
            std::copy(h->begin(), h->end(), seen.heights.begin());
            if (i0 > i1) continue; // (no height changed: paint)
            // (A sample's heights are its surface's out to the next sample on each side, and the tile's
            // first row and column are also the surface of the tiles before it.)
            box = EditBox{cell.x * ts + (static_cast<double>(i0) - 1.0) * sp, cell.z * ts + (static_cast<double>(j0) - 1.0) * sp,
                          cell.x * ts + (static_cast<double>(i1) + 1.0) * sp, cell.z * ts + (static_cast<double>(j1) + 1.0) * sp,
                          0, false};
            sides[0] = i0 <= 1;
            sides[1] = i1 + 2 >= n;
            sides[2] = j0 <= 1;
            sides[3] = j1 + 2 >= n;
        } else {
            seen.heights.clear(); // (no copy to tell: the whole tile)
        }
        out.push_back(box);
        const world::CellCoord next[4] = {{cell.x - 1, cell.z}, {cell.x + 1, cell.z}, {cell.x, cell.z - 1}, {cell.x, cell.z + 1}};
        for (int k = 0; k < 4; ++k) {
            if (!sides[k] || streamed || past >= 256 || m_ground.contains(next[k]) ||
                std::find(look.begin(), look.end(), next[k]) != look.end()) {
                continue;
            }
            if (t.find(next[k]) != nullptr && t.version(next[k]) > m_ground_since) {
                look.push_back(next[k]);
                ++past;
            }
        }
    }
    for (const world::CellCoord c : gone) m_ground.erase(c);
    m_ground_since = world::Terrain::latest_version(); // (tiles past a side count only if changed since this look)
    return out;
}

void WaterWake::follow_edits(const world::Scene& scene, double seconds, bool simulating,
                             const render::WaterSimSurface* surface) {
    if (!std::isfinite(seconds) || seconds < 0.0) seconds = 0.0;
    if (simulating) {
        // (Played: the game's water. Nothing copied while it plays; its first frames after are no edit:
        // the physics puts back the water as saved.)
        m_after_play = 2;
        m_pending = false;
        m_pending_from.clear();
        m_ground_stale = true; // (the game's ground moves: what it left is no edit)
        m_ground_valid = false;
        m_ground_boxes.clear();
        return;
    }
    if (!m_settings.on || !m_settings.live_edits || scene.identity() != m_seen_scene || m_after_play > 0) {
        // (Off, another scene, or just stopped: nothing moves for an edit, and what is seen is now.)
        if (m_edit && m_grid) clear(false);
        if (!std::ranges::equal(scene.water, m_seen)) m_seen = scene.water; // (no copy each frame)
        m_seen_scene = scene.identity();
        m_pending = false;
        m_pending_from.clear();
        m_ground_stale = true;
        m_ground_valid = false;
        m_ground_boxes.clear();
        if (m_after_play > 0) --m_after_play;
        return;
    }
    // Ground edited near water, against the ground as last watched (before the watch is made afresh
    // for water changed this frame too, which would take it as seen).
    std::vector<EditBox> ground = m_ground_valid ? ground_edited(scene) : std::vector<EditBox>{};
    if (!std::ranges::equal(scene.water, m_seen)) {
        m_quiet = 0.0;
        if (!m_pending && shift_levels(m_seen, scene.water)) {
            m_seen = scene.water; // (a lake's level dragged: its held cells follow, nothing woken)
        } else {
            if (!m_pending) m_pending_from = m_seen; // (the water before this edit)
            m_pending = true;
            m_seen = scene.water;
        }
        m_ground_stale = true; // (other bodies: other ground to watch)
    } else {
        m_quiet += seconds;
    }
    // Woken as an edit to it is, the water as it stands on the new ground (only near water, or near
    // what moves).
    std::erase_if(ground, [&](const EditBox& b) { return !ground_body(scene, b); });
    if (!ground.empty()) {
        m_quiet = 0.0;
        if (!m_pending) m_pending_from = m_seen;
        m_pending = true;
        m_ground_boxes.insert(m_ground_boxes.end(), ground.begin(), ground.end());
    }
    m_since_wake += seconds;
    if (m_pending && (!editing() || m_since_wake >= k_rewake_seconds)) {
        // What changed, body by body (moving already, a body taken away counts too: its water drains),
        // and the ground edited: those near what moves wake it again with it, else the last edit and
        // those near it wake a window of their own (what moved stands as its shape); edits far from
        // those stand as their shape at once (one window over edits all over a map would be wide,
        // coarse and slow to make).
        std::vector<EditBox> parts = edited_each(m_pending_from, scene.water, editing());
        for (EditBox g : m_ground_boxes) { // (bodies found now: the water may have changed since)
            if (const std::optional<u32> body = ground_body(scene, g)) {
                g.body = *body;
                parts.push_back(g);
            }
        }
        std::optional<EditBox> box = gather(parts, editing() ? &m_edit_box : nullptr);
        if (box && editing() && !near_edit(*box, m_edit_box)) {
            clear(false);
        }
        if (box && !wake_edit(scene, m_pending_from, *box, editing() ? surface : nullptr)) {
            clear(false); // (too wide: the new shape stands at once)
        } else if (!box && editing()) {
            m_water = scene.water; // (a look changed: what moves goes on)
        }
        m_pending = false;
        m_pending_from.clear();
        m_ground_boxes.clear();
        m_ground_stale = true; // (round the new window too)
    }
    if (m_ground_stale) watch_ground(scene);
    if (!editing()) {
        m_input.on = false;
        return;
    }
    m_input.on = true;
    // Faster than real time (piece 3c): an edit's water runs edit_speed times as fast, as far as
    // k_edit_cell_steps a frame allow (never behind: the GPU takes every step asked, so the clock
    // still tells true seconds of the water's own to look for it lying still by).
    const float max_speed = std::isfinite(m_settings.max_speed) ? std::clamp(m_settings.max_speed, 0.1f, 1000.0f) : 10.0f;
    const double dt = static_cast<double>(m_grid->settings().max_courant * m_grid->spacing() / max_speed);
    const u32 most = m_settings.edit_speed > 1.0f
                         ? std::clamp(static_cast<u32>(k_edit_cell_steps / std::max<usize>(m_grid->cells(), 1)),
                                      m_settings.max_steps, 64u)
                         : m_settings.max_steps;
    double run = seconds * static_cast<double>(m_settings.edit_speed);
    // (And under k_edit_most_seconds a frame: a slow frame's run would be past what the renderer takes
    // in one, 1 s, and past watch()'s compare, which starts lying still over again.)
    if (run > seconds) run = std::max(seconds, std::min({run, 0.9 * most * dt, k_edit_most_seconds}));
    m_input.seconds = run;
    m_clock += run;
    m_input.max_speed = m_settings.max_speed;
    m_input.max_steps = most;
}

} // namespace giant::editor
