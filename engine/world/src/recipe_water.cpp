#include "giant/world/recipe_water.h"

#include "giant/world/hydrology.h"
#include "giant/world/water.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <set>
#include <string>

namespace giant::world {

namespace {

constexpr double k_manning_n = 0.035; // a natural stream
constexpr double k_rough_n = 0.07;    // steps, boulders
constexpr double k_pool_margin = 256.0; // metres round a pool its basin is looked for
constexpr float k_least_pool_depth = 0.25f;
// How far along the channel from a pool's end its walls are looked at for where a river must run
// to (a channel's half width reaches no further, short of one over 400 m wide).
constexpr double k_wall_look = 200.0;
constexpr double k_lip_wait = 30.0;    // metres past where a point was due that it may wait for a step's lip
constexpr double k_level_bend = 0.05; // how much its fall changes at a point kept for that alone (metres a metre)
constexpr float k_level_step = 0.1f; // metres of fall between a river's points at most (river_bodies)
// Whether channel sample `m` walls off the lake over the pool of samples [from, to): every sample
// but the pool's own and those standing level with its lake (`level`, from level_with_lake: the lake
// spreads round the river there, and a wall would leave a dry ring round it inside the lake).
bool walls_lake(const std::vector<usize>& level, usize m, usize from, usize to) {
    return !(m >= from && m < to) && level[m] != from;
}
constexpr u64 k_most_pool_samples = u64{16} << 20; // ~64 MB of heights at most for one pool's basin

double planar(double dx, double dz) { return std::sqrt(dx * dx + dz * dz); }

// How wide a channel is at its water: the bed rises as a parabola from its middle to an edge
// 0.3 m over the water at half its width.
float water_width(const RecipeChannel::Sample& s) {
    const double deep = static_cast<double>(s.level - s.bed), edge = deep + 0.3;
    if (!(deep > 0.0)) return 0.5f;
    return std::max(0.5f, s.width * static_cast<float>(std::sqrt(deep / edge)));
}

bool rough(ChannelType t) { return t == ChannelType::step_pool || t == ChannelType::cascade; }

// A river body over samples [from, to] (both kept): points a width apart (4 m at least), and every
// sample where the class changes and the one before it, so a fall runs from its lip to its foot;
// split where there is no ground under it. Its speed by Manning's rule, from the mean depth of its
// channel (two thirds of the middle's, a parabola) and its fall leaving falls out, n weighted by
// length (rough where steps or boulders), over [run_from, run_to] alone (the samples past them are
// the pools' either side, which it reaches into so it meets their lakes).
void river_bodies(const std::vector<RecipeChannel::Sample>& s, usize from, usize to, usize run_from, usize run_to,
                  float lake_after, usize wide_to, usize wide_from, const Terrain& terrain, std::vector<Water>& out) {
    const double length = s[to].along - s[from].along;
    // Three eighths of the points at most kept by distance, as many by fall and a quarter where its fall
    // bends, so a body keeps within k_max_water_points (with the samples where the class changes).
    const double half_points = 0.375 * static_cast<double>(k_max_water_points - 64);
    constexpr usize k_most_bends = (k_max_water_points - 64) / 4;
    const double spacing = std::max({4.0, static_cast<double>(s[from].width), length / half_points});
    const double fall_step =
        std::max(static_cast<double>(k_level_step), std::fabs(static_cast<double>(s[from].level - s[to].level)) / half_points);
    Water w;
    w.kind = WaterKind::river;
    w.from_recipe = true;
    w.waves = 0.5f; // as its lakes' (pool_lake), so where it runs into one the two look alike
    double depth = 0.0, run = 0.0, drop = 0.0, n_sum = 0.0;
    usize depths = 0;
    const auto finish = [&] {
        if (w.path.size() >= 2) {
            const double slope = std::max(run > 0.0 ? drop / run : 0.0, 1.0e-4);
            const double r = 2.0 / 3.0 * depth / static_cast<double>(std::max<usize>(depths, 1));
            const double n = run > 0.0 ? n_sum / run : k_manning_n;
            w.flow = static_cast<float>(std::clamp(std::cbrt(r * r) * std::sqrt(slope) / n, 0.2, 8.0));
            out.push_back(w);
        }
        w.path.clear();
        depth = run = drop = n_sum = 0.0;
        depths = 0;
    };
    double next = s[from].along;
    usize bends = 0;  // points kept only where the water's fall bends
    // How much the water falls a metre along from sample `m` to the next.
    const auto fall_at = [&s](usize m) {
        const double apart = s[m + 1].along - s[m].along;
        return apart > 0.0 ? static_cast<double>(s[m].level - s[m + 1].level) / apart : 0.0;
    };
    bool unbent = false; // a bend since the last point was left out, those allowed spent
    bool gap = false; // the sample before had no ground under it
    for (usize m = from; m <= to; ++m) {
        const bool running = m >= run_from && m <= run_to;
        if (m > from && m > run_from && running) {
            const double d = s[m].along - s[m - 1].along;
            if (s[m].type != ChannelType::falls && s[m - 1].type != ChannelType::falls) {
                run += d;
                drop += static_cast<double>(s[m - 1].level - s[m].level);
                n_sum += d * (rough(s[m].type) ? k_rough_n : k_manning_n);
            }
        }
        // Every sample is looked at for ground, not only the kept ones, so no gap is bridged.
        if (!terrain.height_at(s[m].x, s[m].z)) {
            if (!gap) finish(); // no ground: the water stops here and begins again past it
            gap = true;
            continue;
        }
        const bool change = (m > from && s[m].type != s[m - 1].type) || (m < to && s[m].type != s[m + 1].type);
        // A point too where the level has fallen k_level_step since the last (the surface is drawn
        // straight between points, so over a fall that bends it would stand off the banks).
        const bool falls = !w.path.empty() && std::fabs(static_cast<double>(s[m].level - w.path.back().level)) >= fall_step;
        const bool edge = m + 1 == wide_to || m == wide_to || m + 1 == wide_from || m == wide_from;
        // (Where the steps are too many to be drawn, from lip to lip, their even slope: from one's lip to another's
        // foot is steeper than the river, a waterfall that is not there.)
        const bool lip = m > 0 && m < to && fall_at(m) - fall_at(m - 1) >= k_level_bend;
        const bool wait = unbent && !lip && m > from && m < to && !w.path.empty() && s[m].along - next < k_lip_wait;
        const bool asked = gap || m == from || m == to || change || edge || ((falls || s[m].along >= next) && !wait);
        // Where the water breaks over a step or comes to its foot (the surface drawn straight past them cut
        // across the pool).
        if (!asked) {
            // (As many of them so far as of the way: a long steep river's all went to its first kilometres.)
            const double way = length > 0.0 ? (s[m].along - s[from].along) / length : 1.0;
            // (Once one is left out, the next kept is a lip again.)
            if (m == 0 || (unbent && !lip) || static_cast<double>(bends) >= std::min(1.0, way + 0.05) * static_cast<double>(k_most_bends) || std::abs(fall_at(m) - fall_at(m - 1)) < k_level_bend) {
                unbent = unbent || (m > 0 && std::abs(fall_at(m) - fall_at(m - 1)) >= k_level_bend);
                continue;
            }
            ++bends;
        }
        unbent = false;
        gap = false;
        // Into the pools either side (and where it runs level with their lakes, wide_to and
        // wide_from), the river covers the walls' reach across (the lake is walled off a disk of
        // half the channel's width and a sample round each sample outside the pool off its level;
        // the river is only as wide as its water, so a lake spreading wider there would leave dry
        // notches beside it), and meets the lakes flat: the pool upstream at its
        // lake's level (its last sample's; a pool's level never rises, so the ones before stand
        // at or over it), the pool downstream falling from its first sample's level to its lake's
        // (its last sample's, `lake_after`) over the reach.
        RiverPoint p{s[m].x, s[m].z, water_width(s[m]), s[m].level};
        if (m < wide_to || m >= wide_from) {
            p.width = std::max(p.width, static_cast<float>(static_cast<double>(s[m].width) + 6.0 * terrain.spacing()));
        }
        if (m < run_from) p.level = s[run_from].level;
        if (m > run_to && std::isfinite(lake_after) && s[to].along > s[run_to].along) {
            const double t = (s[m].along - s[run_to].along) / (s[to].along - s[run_to].along);
            p.level = std::min(p.level, static_cast<float>(s[run_to].level + (lake_after - s[run_to].level) * t));
        }
        if (!w.path.empty() && w.path.back().x == p.x && w.path.back().z == p.z) continue;
        w.path.push_back(p);
        if (running) {
            depth += static_cast<double>(s[m].level - s[m].bed);
            ++depths;
        }
        next = s[m].along + spacing;
    }
    finish();
}

// The lake over a pool: the basin its lowest level fills (a pool's level falls a little along it,
// and its banks stand only the freeboard over it) from its deepest sample, the river's channel
// outside the pool walled off (so the water does not run down it), its shore traced as hydrology
// traces a basin's. Left out, with the reason in `why`, when it is too shallow, too big to look
// at, has no sample of its own off the walls, spreads to the edge of the ground looked at or onto
// missing ground, or its shore crosses itself.
std::optional<Water> pool_lake(const std::vector<RecipeChannel::Sample>& s, const std::vector<usize>& level_with,
                               usize from, usize to, const Terrain& terrain, std::string& why) {
    const float level = s[to - 1].level; // never rising: the last is the lowest
    double x0 = s[from].x, z0 = s[from].z, x1 = x0, z1 = z0;
    float depth = 0.0f;
    for (usize m = from; m < to; ++m) {
        x0 = std::min(x0, s[m].x), z0 = std::min(z0, s[m].z), x1 = std::max(x1, s[m].x), z1 = std::max(z1, s[m].z);
        const auto under = terrain.height_at(s[m].x, s[m].z);
        if (under) depth = std::max(depth, level - static_cast<float>(*under));
    }
    if (depth < k_least_pool_depth) {
        why = "too shallow for a lake";
        return std::nullopt;
    }
    x0 -= k_pool_margin, z0 -= k_pool_margin, x1 += k_pool_margin, z1 += k_pool_margin;
    const CellCoord lo = terrain.tile_of(x0, z0), hi = terrain.tile_of(x1, z1);
    const u64 n = terrain.samples();
    const u64 samples = static_cast<u64>(i64{hi.x} - lo.x + 1) * static_cast<u64>(i64{hi.z} - lo.z + 1) * n * n;
    if (samples > k_most_pool_samples) {
        why = "too long or wide a pool to look for its basin (split it with a step in the river)";
        return std::nullopt;
    }
    HydroGrid grid = hydro_grid(terrain, lo, hi);
    if (grid.size() == 0) {
        why = "no ground under it";
        return std::nullopt;
    }
    const double gx1 = grid.origin_x + static_cast<double>(grid.width) * grid.spacing;
    const double gz1 = grid.origin_z + static_cast<double>(grid.height) * grid.spacing;
    // The channel upstream and downstream: a wall over the level. Disks of the channel's half width
    // at most a quarter of a width apart (and the samples either side of the pool) cover it, where
    // its water is off the lake's level (walls_lake).
    double walled_at = -1.0e30;
    for (usize m = 0; m < s.size(); ++m) {
        if (m >= from && m < to) continue;
        if (!walls_lake(level_with, m, from, to)) continue;
        const double half = 0.5 * static_cast<double>(s[m].width) + grid.spacing;
        const bool beside = m + 1 == from || m == to || m + 1 == s.size() || m == 0;
        if (!beside && s[m].along - walled_at < std::max(grid.spacing, 0.5 * half) &&
            walled_at <= s[m].along) {
            continue;
        }
        if (s[m].x + half < grid.origin_x || s[m].x - half > gx1 || s[m].z + half < grid.origin_z ||
            s[m].z - half > gz1) {
            continue;
        }
        walled_at = s[m].along;
        const i64 i0 = static_cast<i64>(std::floor((s[m].x - half - grid.origin_x) / grid.spacing));
        const i64 i1 = static_cast<i64>(std::ceil((s[m].x + half - grid.origin_x) / grid.spacing));
        const i64 j0 = static_cast<i64>(std::floor((s[m].z - half - grid.origin_z) / grid.spacing));
        const i64 j1 = static_cast<i64>(std::ceil((s[m].z + half - grid.origin_z) / grid.spacing));
        for (i64 j = std::max<i64>(j0, 0); j <= std::min<i64>(j1, i64{grid.height} - 1); ++j) {
            for (i64 i = std::max<i64>(i0, 0); i <= std::min<i64>(i1, i64{grid.width} - 1); ++i) {
                const double gx = grid.origin_x + static_cast<double>(i) * grid.spacing;
                const double gz = grid.origin_z + static_cast<double>(j) * grid.spacing;
                if (planar(gx - s[m].x, gz - s[m].z) > half) continue;
                float& h = grid.heights[grid.index(static_cast<u32>(i), static_cast<u32>(j))];
                if (!std::isnan(h)) h = std::max(h, level + 1.0f);
            }
        }
    }
    // The seed: the pool's deepest sample the walls left under the level.
    std::optional<usize> seed;
    float deepest = 0.0f;
    for (usize m = from; m < to; ++m) {
        const auto c = grid.sample_at(s[m].x, s[m].z);
        if (!c || std::isnan(grid.heights[*c]) || !(grid.heights[*c] < level)) continue;
        if (!seed || level - grid.heights[*c] > deepest) {
            seed = c;
            deepest = level - grid.heights[*c];
        }
    }
    if (!seed) {
        why = "too short a pool to hold a lake of its own (the river's channel either side covers it)";
        return std::nullopt;
    }
    const Pool pool{*seed, level};
    for (const u32 c : pool_extent(grid, pool)) {
        const u32 i = c % grid.width, j = c / grid.width;
        bool open = i == 0 || j == 0 || i + 1 == grid.width || j + 1 == grid.height;
        for (int dj = -1; dj <= 1 && !open; ++dj) {
            for (int di = -1; di <= 1 && !open; ++di) {
                open = std::isnan(grid.heights[grid.index(static_cast<u32>(static_cast<i64>(i) + di),
                                                          static_cast<u32>(static_cast<i64>(j) + dj))]);
            }
        }
        if (open) {
            why = "its basin does not close: the water would spread past " + std::to_string(static_cast<int>(k_pool_margin)) +
                  " m round the pool or onto missing ground";
            return std::nullopt;
        }
    }
    Water lake;
    lake.kind = WaterKind::lake;
    lake.from_recipe = true;
    lake.level = level;
    lake.waves = 0.5f;
    lake.outline = basin_outline(grid, pool, 0.5 * grid.spacing);
    if (lake.outline.size() < 3 || shore_crosses_itself(lake.outline)) {
        why = "its shore could not be traced without crossing itself";
        return std::nullopt;
    }
    return lake;
}

} // namespace

std::vector<Water> recipe_waters(const GroundRecipe& recipe, const RecipePrepared& prepared, const Terrain& terrain,
                                 std::span<const std::string> taken, std::vector<std::string>* left_out) {
    std::vector<Water> out;
    std::set<std::string> names(taken.begin(), taken.end());
    const auto name_of = [&](const std::string& wanted) {
        std::string name = wanted;
        for (int k = 2; names.contains(name); ++k) name = wanted + " (" + std::to_string(k) + ")";
        names.insert(name);
        return name;
    };
    const auto leave_out = [&](const std::string& what) {
        if (left_out != nullptr) left_out->push_back(what);
    };
    usize river_no = 0;
    for (usize k = 0; k < recipe.steps.size() && k < prepared.channels.size(); ++k) {
        const RecipeStep& step = recipe.steps[k];
        if (step.kind != RecipeStepKind::river) continue;
        ++river_no;
        const RecipeChannel& c = prepared.channels[k];
        if (!step.water || c.samples.size() < 2) continue;
        const std::string label = step.name.empty() ? "river " + std::to_string(river_no) : step.name;
        if (step.strength < 1.0f) {
            leave_out(label + ": a river at less than full strength carries no water (its banks are not all built)");
            continue;
        }
        const std::vector<RecipeChannel::Sample>& s = c.samples;
        // Each pool's lake first (the rivers either side reach into it only if it is made), kept at
        // its first sample; pool_start gives a pool's first sample from any of its samples.
        const std::vector<usize> level_with = level_with_lake(s);
        std::vector<std::optional<Water>> lakes(s.size());
        std::vector<std::string> why_not(s.size());
        std::vector<usize> pool_start(s.size(), 0);
        for (usize i = 0; i < s.size();) {
            usize j = i + 1;
            while (j < s.size() && (s[j].type == ChannelType::pool) == (s[i].type == ChannelType::pool)) ++j;
            if (s[i].type == ChannelType::pool) {
                for (usize m = i; m < j; ++m) pool_start[m] = i;
                lakes[i] = pool_lake(s, level_with, i, j, terrain, why_not[i]);
                if (lakes[i]) {
                    lakes[i]->name = label + " pool"; // (checked with a name; named when kept, below)
                    if (const auto bad = check_water(*lakes[i])) {
                        why_not[i] = *bad;
                        lakes[i].reset();
                    }
                }
            }
            i = j;
        }
        usize runs = 0, pools = 0;
        for (usize i = 0; i < s.size();) {
            const bool pool = s[i].type == ChannelType::pool;
            usize j = i + 1;
            while (j < s.size() && (s[j].type == ChannelType::pool) == pool) ++j;
            if (!pool) {
                // From the pool before's last sample to the pool after's first, and on into each pool
                // past where its lake is walled off from the channel (pool_lake's walls: disks of half
                // the channel's width and a sample round each sample outside the pool), until the
                // river's end is clear of every wall near it by two samples more (the grid's rounding
                // and the shore traced half a sample out, with a sample to spare). Measured straight,
                // so a bend or a widening channel by the pool is followed. The river's surface is laid
                // over the lake's edge, so no dry slit between (water is drawn with no depth of its
                // own: where two bodies overlap one shows, no flicker); where the drawn river lies in a lake
                // its current carries out as a plume that spreads and fades past the river's end
                // (WaterMeshes river_plume), and its flow is the running stretch's alone.
                const usize run_from = i > 0 ? i - 1 : i, run_to = j < s.size() ? j : j - 1;
                const double sp = terrain.spacing();
                // Whether pool sample `m` lies in (or within two samples of) the wall of the
                // channel's samples from `edge` on, going `way` (1 downstream, -1 up), for a lake
                // at `lake` (none where the river runs level with it).
                const auto walled = [&](usize m, usize edge, int way, usize pool_from, usize pool_to) {
                    for (usize e = edge; e < s.size() && s[e].type != ChannelType::pool;
                         e = static_cast<usize>(static_cast<i64>(e) + way)) {
                        if (std::fabs(s[e].along - s[edge].along) > k_wall_look) break;
                        if (!walls_lake(level_with, e, pool_from, pool_to)) {
                            if (way < 0 && e == 0) break;
                            continue;
                        }
                        const double reach = 0.5 * static_cast<double>(s[e].width) + 3.0 * sp;
                        if (planar(s[m].x - s[e].x, s[m].z - s[e].z) <= reach) return true;
                        if (way < 0 && e == 0) break;
                    }
                    return false;
                };
                // Only into a pool whose lake was made (none: the river stops at its first or last
                // sample, as wide as its water).
                const bool lake_before = i > 0 && lakes[pool_start[i - 1]].has_value();
                const bool lake_ahead = j < s.size() && lakes[j].has_value();
                const usize before_from = i > 0 ? pool_start[i - 1] : 0;
                usize after_to = j;
                while (after_to < s.size() && s[after_to].type == ChannelType::pool) ++after_to;
                const float lake_after = lake_ahead ? s[after_to - 1].level : std::numeric_limits<float>::quiet_NaN();
                usize from = run_from, to = run_to;
                if (lake_before) {
                    while (from > 0 && s[from - 1].type == ChannelType::pool &&
                           walled(from, i, 1, before_from, i)) {
                        --from;
                    }
                }
                if (lake_ahead) {
                    while (to + 1 < s.size() && s[to + 1].type == ChannelType::pool &&
                           walled(to, j - 1, -1, j, after_to)) {
                        ++to;
                    }
                }
                std::vector<Water> bodies;
                // As wide as the walls reach (river_bodies) from each pool's end for as long as the
                // river runs level with its lake: the samples before `wide_to` and from `wide_from`.
                usize wide_to = 0, wide_from = s.size();
                if (lake_before) {
                    wide_to = run_from + 1;
                    while (wide_to <= run_to && !walls_lake(level_with, wide_to, before_from, i)) ++wide_to;
                }
                if (lake_ahead) {
                    wide_from = run_to;
                    while (wide_from > run_from && !walls_lake(level_with, wide_from - 1, j, after_to)) --wide_from;
                }
                river_bodies(s, from, to, run_from, run_to, lake_after, wide_to, wide_from, terrain, bodies);
                for (Water& w : bodies) {
                    w.name = name_of(runs == 0 ? label : label + " " + std::to_string(runs + 1));
                    ++runs;
                    if (const auto bad = check_water(w)) {
                        leave_out(w.name + ": " + *bad);
                    } else {
                        out.push_back(std::move(w));
                    }
                }
            } else {
                const std::string name = label + " pool " + std::to_string(++pools);
                if (!lakes[i]) {
                    leave_out(name + ": " + why_not[i]);
                } else {
                    lakes[i]->name = name_of(name);
                    out.push_back(std::move(*lakes[i]));
                }
            }
            i = j;
        }
    }
    return out;
}

} // namespace giant::world
