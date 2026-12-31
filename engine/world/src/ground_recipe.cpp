#include "giant/world/ground_recipe.h"

#include <algorithm>
#include <cmath>
#include <iterator>
#include <limits>
#include <utility>

// The same heights on every machine: no fused multiply-adds here (CMake sets -ffp-contract=off
// for this file on the other compilers).
#if defined(_MSC_VER) && !defined(__clang__)
#pragma fp_contract(off)
#endif

namespace giant::world {

namespace {

constexpr const char* k_kind_names[] = {"import", "stamp", "noise", "terrace", "raise", "flatten", "river", "path", "erode"};
constexpr const char* k_channel_names[] = {"pool", "pool_riffle", "plane_bed", "step_pool", "cascade", "falls"};

bool takes_map(RecipeStepKind kind) { return kind == RecipeStepKind::import || kind == RecipeStepKind::stamp; }
constexpr const char* k_surface_names[] = {"plain", "trail", "road"};

bool takes_path(RecipeStepKind kind) { return kind == RecipeStepKind::river || kind == RecipeStepKind::path; }
// Steps that read the ground the steps before leave over all their area (so a change anywhere under
// them may move all of it).
bool reads_ground(RecipeStepKind kind) { return takes_path(kind) || kind == RecipeStepKind::erode; }

constexpr double k_path_step = 1.0;      // metres between a spline's samples
// A river's water steps down its slope as its bed does (stepped_levels): a drop, then a pool all but level.
constexpr double k_step_widths = 2.5;    // widths from one step of a step-pool stretch to the next
constexpr double k_step_most = 1.2;      // metres a step drops at most (a wide or steep river: steps closer together)
constexpr double k_step_least_run = 4.0; // metres from step to step at least
constexpr double k_step_slope = 0.7;     // how steeply it drops: over its rocks in a metre or two
constexpr double k_step_slope_tall = 0.3; // a drop taller than k_step_tall: under a fall's 0.35 (WaterFalls::k_fall_slope), or it would be one
constexpr double k_step_tall = 1.35;     // metres (under a fall's least, WaterFalls::k_fall_least 1.5)
constexpr double k_step_steepest = 0.35; // metres a metre: water falling more evenly than this has no steps, it is a fall already
constexpr double k_step_uneven = 0.3;    // how much longer or shorter than the rest a step may be, of its length
constexpr double k_step_fall = 0.96;     // how much of the fall the drops take (the pools between, the rest)
constexpr double k_step_whole_width = 7.0; // metres: a river no wider steps from bank to bank, its boulders wedged across it
constexpr double k_step_wide_width = 13.0; // and one this wide or wider runs down as its slope does, no steps in it (even a
                                           // third of one was a line from bank to bank, and at its mouth a wall: PC water_mouth3)
constexpr double k_riffle_widths = 6.0;  // widths from riffle to riffle
constexpr double k_riffle_run = 0.3;     // how much of that the riffle is
constexpr double k_riffle_fall = 0.75;   // how much of the fall it takes
constexpr float k_river_freeboard = 0.4f; // metres a river's water lies under the ground its level follows
constexpr float k_river_bank = 0.3f;      // metres over its water its channel's edge stands

// A length on the ground: sqrt is exact on every machine (hypot is not).
double planar(double dx, double dz) { return std::sqrt(dx * dx + dz * dz); }

double smooth01(double t) {
    t = std::clamp(t, 0.0, 1.0);
    return t * t * (3.0 - 2.0 * t);
}

struct SplinePoint {
    double x, z, along;
    float width;
};

// The centripetal Catmull-Rom spline through a river's or path's points, about a metre apart.
std::vector<SplinePoint> spline_of(const std::vector<RecipePathPoint>& path) {
    std::vector<SplinePoint> out;
    if (path.size() < 2) return out;
    const auto at = [&](i64 i) -> const RecipePathPoint& {
        return path[static_cast<usize>(std::clamp<i64>(i, 0, static_cast<i64>(path.size()) - 1))];
    };
    double along = 0.0;
    for (usize k = 0; k + 1 < path.size(); ++k) {
        const RecipePathPoint &p0 = at(static_cast<i64>(k) - 1), &p1 = path[k], &p2 = path[k + 1], &p3 = at(static_cast<i64>(k) + 2);
        const auto knot = [](const RecipePathPoint& a, const RecipePathPoint& b) {
            return std::max(std::sqrt(planar(b.x - a.x, b.z - a.z)), 1.0e-3);
        };
        const double t0 = 0.0, t1 = t0 + knot(p0, p1), t2 = t1 + knot(p1, p2), t3 = t2 + knot(p2, p3);
        const double chord = planar(p2.x - p1.x, p2.z - p1.z);
        const usize n = std::max<usize>(1, static_cast<usize>(std::ceil(chord / k_path_step)));
        for (usize j = (k == 0 ? 0 : 1); j <= n; ++j) {
            const double u = static_cast<double>(j) / static_cast<double>(n);
            const double t = t1 + (t2 - t1) * u;
            const auto lerp = [](double a, double b, double ta, double tb, double tt) {
                return tb - ta > 0.0 ? (a * (tb - tt) + b * (tt - ta)) / (tb - ta) : a;
            };
            double xs[2];
            for (int c = 0; c < 2; ++c) {
                const double v0 = c == 0 ? p0.x : p0.z, v1 = c == 0 ? p1.x : p1.z, v2 = c == 0 ? p2.x : p2.z,
                             v3 = c == 0 ? p3.x : p3.z;
                const double a1 = lerp(v0, v1, t0, t1, t), a2 = lerp(v1, v2, t1, t2, t), a3 = lerp(v2, v3, t2, t3, t);
                const double b1 = lerp(a1, a2, t0, t2, t), b2 = lerp(a2, a3, t1, t3, t);
                xs[c] = lerp(b1, b2, t1, t2, t);
            }
            if (!out.empty()) along += planar(xs[0] - out.back().x, xs[1] - out.back().z);
            const float width = p1.width + (p2.width - p1.width) * static_cast<float>(u);
            out.push_back({xs[0], xs[1], along, width});
            if (along > k_max_recipe_path_length) return out;
        }
    }
    return out;
}

// The best levels that never rise (least squares, pool-adjacent-violators), for a river's water.
std::vector<double> never_rising(const std::vector<double>& y) {
    struct Block {
        double sum;
        usize count;
    };
    std::vector<Block> blocks;
    for (const double v : y) {
        blocks.push_back({v, 1});
        while (blocks.size() > 1) {
            const Block& b = blocks.back();
            const Block& a = blocks[blocks.size() - 2];
            if (a.sum / static_cast<double>(a.count) >= b.sum / static_cast<double>(b.count)) break;
            const Block merged{a.sum + b.sum, a.count + b.count};
            blocks.pop_back();
            blocks.back() = merged;
        }
    }
    std::vector<double> out;
    out.reserve(y.size());
    for (const Block& b : blocks) out.insert(out.end(), b.count, b.sum / static_cast<double>(b.count));
    return out;
}

bool finite(double v) { return std::isfinite(v); }

// How far inside a polygon a place lies (metres to its nearest edge), negative outside.
double inside_outline(std::span<const GroundPoint> outline, double x, double z) {
    bool in = false;
    double nearest = std::numeric_limits<double>::max();
    for (usize i = 0, j = outline.size() - 1; i < outline.size(); j = i++) {
        const GroundPoint& a = outline[j];
        const GroundPoint& b = outline[i];
        if ((a.z > z) != (b.z > z) && x < (b.x - a.x) * (z - a.z) / (b.z - a.z) + a.x) {
            in = !in;
        }
        const double ex = b.x - a.x, ez = b.z - a.z;
        const double length = ex * ex + ez * ez;
        const double t = length > 0.0 ? std::clamp(((x - a.x) * ex + (z - a.z) * ez) / length, 0.0, 1.0) : 0.0;
        const double dx = x - (a.x + t * ex), dz = z - (a.z + t * ez);
        nearest = std::min(nearest, dx * dx + dz * dz);
    }
    const double d = std::sqrt(nearest);
    return in ? d : -d;
}

// How far inside the step's rectangle a place lies, negative outside.
double inside_rectangle(const RecipeStep& step, double x, double z) {
    const double x0 = std::min(step.from.x, step.to.x), x1 = std::max(step.from.x, step.to.x);
    const double z0 = std::min(step.from.z, step.to.z), z1 = std::max(step.from.z, step.to.z);
    return std::min(std::min(x - x0, x1 - x), std::min(z - z0, z1 - z));
}

u32 mix(u32 a, u32 b, u32 seed) {
    u32 h = a * 0x9E3779B1u ^ (b * 0x85EBCA77u + seed * 0xC2B2AE3Du);
    h ^= h >> 15;
    h *= 0x2C1B3C6Du;
    h ^= h >> 12;
    h *= 0x297A2D39u;
    h ^= h >> 15;
    return h;
}

// A lattice point's value, -1 to 1.
double lattice(i64 i, i64 j, u32 seed) {
    return static_cast<double>(mix(static_cast<u32>(i), static_cast<u32>(j), seed) >> 8) * (2.0 / 16777215.0) - 1.0;
}

} // namespace

const char* recipe_step_kind_name(RecipeStepKind kind) { return k_kind_names[static_cast<usize>(kind)]; }

std::optional<RecipeStepKind> recipe_step_kind_of(std::string_view name) {
    for (usize i = 0; i < std::size(k_kind_names); ++i) {
        if (name == k_kind_names[i]) return static_cast<RecipeStepKind>(i);
    }
    return std::nullopt;
}

const char* path_surface_name(PathSurface surface) { return k_surface_names[static_cast<usize>(surface)]; }

std::optional<PathSurface> path_surface_of(std::string_view name) {
    for (usize i = 0; i < std::size(k_surface_names); ++i) {
        if (name == k_surface_names[i]) return static_cast<PathSurface>(i);
    }
    return std::nullopt;
}

bool in_baked(std::span<const BakedStretch> baked, double along) {
    // (In order, none overlapping: the first ending past it is the only one it may be in.)
    const auto it = std::upper_bound(baked.begin(), baked.end(), along,
                                     [](double a, const BakedStretch& b) { return a < b.to; });
    return it != baked.end() && along >= it->from;
}

namespace {

std::optional<std::string> check_baked(const RecipeStep& step) {
    if (step.baked.empty()) return std::nullopt;
    if (step.kind != RecipeStepKind::path) return "only a path has baked stretches";
    if (step.baked.size() > k_max_baked_stretches) {
        return "a path has at most " + std::to_string(k_max_baked_stretches) + " baked stretches";
    }
    usize decals = 0, items = 0;
    double end = 0.0;
    for (const BakedStretch& b : step.baked) {
        if (!(b.from >= end && b.to > b.from && b.to <= k_max_recipe_path_length)) {
            return "a path's baked stretches must lie along it (0 to " + std::to_string(static_cast<i64>(k_max_recipe_path_length)) +
                   " metres), in order, none overlapping";
        }
        end = b.to;
        decals += b.decals.size();
        items += b.items.size();
        for (const BakedDecal& d : b.decals) {
            const bool fits = std::isfinite(d.x) && std::isfinite(d.z) && std::abs(d.x) <= k_world_reach && std::abs(d.z) <= k_world_reach &&
                              std::isfinite(d.yaw) && d.along > 0.0f && d.along <= 64.0f && d.across > 0.0f &&
                              d.across <= 64.0f && (d.shape <= 4 || d.shape == 6) && d.opacity >= 0.0f && d.opacity <= 1.0f &&
                              d.roughness >= 0.0f && d.roughness <= 1.0f && d.softness >= 0.0f && d.softness <= 1.0f &&
                              d.depth >= 0.0f && d.depth <= 100.0f;
            if (!fits) return "a baked decal is out of range";
            for (const float c : {d.color.x, d.color.y, d.color.z}) {
                if (!(c >= 0.0f && c <= 4.0f)) return "a baked decal's colour must be 0 to 4";
            }
        }
        if (b.layers.size() > k_max_baked_layers) {
            return "a baked stretch names at most " + std::to_string(k_max_baked_layers) + " layers";
        }
        for (const std::string& l : b.layers) {
            if (l.empty() || l.size() > k_max_recipe_name) return "a baked stretch's layer names must be 1 to 128 bytes";
        }
        for (const BakedItem& it : b.items) {
            const bool fits = it.layer < b.layers.size() && std::isfinite(it.x) && std::isfinite(it.z) &&
                              std::abs(it.x) <= k_world_reach && std::abs(it.z) <= k_world_reach && it.scale > 0.0f && it.scale <= 1000.0f &&
                              std::isfinite(it.yaw) && it.align >= 0.0f && it.align <= 1.0f && std::isfinite(it.sink) &&
                              std::abs(it.sink) <= 1000.0f;
            if (!fits) return "a baked item is out of range (or names no layer of its stretch)";
        }
    }
    if (decals > k_max_baked_decals) return "a path has at most " + std::to_string(k_max_baked_decals) + " baked decals";
    if (items > k_max_baked_items) return "a path has at most " + std::to_string(k_max_baked_items) + " baked items";
    return std::nullopt;
}

} // namespace

std::optional<std::string> check_recipe_step(const RecipeStep& step) {
    if (const auto bad = check_baked(step)) return *bad;
    if (static_cast<usize>(step.kind) >= std::size(k_kind_names)) return "kind is not a step's";
    if (step.name.size() > k_max_recipe_name) return "name must be at most " + std::to_string(k_max_recipe_name) + " bytes";
    if (step.seed > k_max_recipe_seed) return "seed must be 0 to " + std::to_string(k_max_recipe_seed);
    if (!(step.strength >= 0.0f && step.strength <= 1.0f)) return "strength must be 0 to 1";
    if (!(step.falloff >= 0.0f && step.falloff <= k_max_recipe_falloff)) {
        return "falloff must be 0 to " + std::to_string(static_cast<int>(k_max_recipe_falloff)) + " metres";
    }
    if (!step.outline.empty() && (step.outline.size() < 3 || step.outline.size() > k_max_recipe_outline)) {
        return "outline must be 3 to " + std::to_string(k_max_recipe_outline) + " points (or none)";
    }
    for (const GroundPoint& p : step.outline) {
        if (!finite(p.x) || !finite(p.z) || std::abs(p.x) > k_world_reach || std::abs(p.z) > k_world_reach) {
            return "outline points must be within 100,000 km of the origin";
        }
    }
    const auto height_ok = [](float v) { return std::isfinite(v) && std::abs(v) <= 10000.0f; };
    if (takes_map(step.kind)) {
        if (step.file.empty() || step.file.size() > 1024) return "file must be 1 to 1024 characters";
        for (const double v : {step.from.x, step.from.z, step.to.x, step.to.z}) {
            if (!finite(v) || std::abs(v) > k_world_reach) return "from and to must be within 100,000 km of the origin";
        }
        if (step.from.x == step.to.x || step.from.z == step.to.z) return "from and to must differ on x and on z";
        if (!height_ok(step.low) || !height_ok(step.high)) return "low and high must be within 10000 metres";
    }
    if (!height_ok(step.amount)) return "amount must be within 10000 metres";
    if (!height_ok(step.height)) return "height must be within 10000 metres";
    if (step.kind == RecipeStepKind::noise) {
        if (!(step.wavelength >= 0.5f && step.wavelength <= k_max_recipe_wavelength)) {
            return "wavelength must be 0.5 to " + std::to_string(static_cast<int>(k_max_recipe_wavelength)) + " metres";
        }
        if (step.octaves < 1 || step.octaves > k_max_recipe_octaves) {
            return "octaves must be 1 to " + std::to_string(k_max_recipe_octaves);
        }
    }
    if (takes_path(step.kind)) {
        if (step.path.size() < 2 || step.path.size() > k_max_recipe_path) {
            return "a " + std::string(recipe_step_kind_name(step.kind)) + " needs a path of 2 to " +
                   std::to_string(k_max_recipe_path) + " points";
        }
        if (!step.outline.empty()) return "a river or path lies along its path: give it no outline";
        if (step.falloff > 256.0f) return "a river's or path's falloff must be at most 256 metres";
        double length = 0.0;
        for (usize i = 0; i < step.path.size(); ++i) {
            const RecipePathPoint& p = step.path[i];
            if (!finite(p.x) || !finite(p.z) || std::abs(p.x) > k_world_reach || std::abs(p.z) > k_world_reach) {
                return "path points must be within 100,000 km of the origin";
            }
            if (!(p.width >= 0.5f && p.width <= k_max_recipe_path_width)) {
                return "a path point's width must be 0.5 to " + std::to_string(static_cast<int>(k_max_recipe_path_width)) +
                       " metres";
            }
            if (i > 0) length += planar(p.x - step.path[i - 1].x, p.z - step.path[i - 1].z);
        }
        if (!(length >= 1.0)) return "a path must be a metre long or more";
        if (const std::vector<SplinePoint> spline = spline_of(step.path);
            length > k_max_recipe_path_length || spline.empty() || spline.back().along > k_max_recipe_path_length) {
            return "a path must be at most " + std::to_string(static_cast<int>(k_max_recipe_path_length)) + " metres long";
        }
        if (step.kind == RecipeStepKind::river && !(step.amount >= 0.1f && step.amount <= 50.0f)) {
            return "a river's amount (its water's depth) must be 0.1 to 50 metres";
        }
        if (step.kind == RecipeStepKind::path && !(step.amount >= 0.01f && step.amount <= 1.0f)) {
            return "a path's amount (its steepest grade, rise over run) must be 0.01 to 1";
        }
        if (step.kind == RecipeStepKind::path) {
            if (static_cast<usize>(step.surface) >= std::size(k_surface_names)) return "surface is not a path's";
            if (step.layer > 7) return "a path's layer must be 0 (none) to 7";
            if (!(step.edge >= 0.0f && step.edge <= k_max_path_edge)) {
                return "a path's edge must be 0 to " + std::to_string(static_cast<int>(k_max_path_edge)) + " metres";
            }
            if (!(step.dip >= 0.0f && step.dip <= k_max_path_dip)) {
                return "a path's dip must be 0 to " + std::to_string(static_cast<int>(k_max_path_dip)) + " metres";
            }
            for (const float c : {step.road_color.x, step.road_color.y, step.road_color.z}) {
                if (!(c >= 0.0f && c <= 1.0f)) return "a road's colour must be 0 to 1";
            }
            if (!(step.road_roughness >= 0.0f && step.road_roughness <= 1.0f)) return "a road's roughness must be 0 to 1";
            if (!(step.wear >= 0.0f && step.wear <= 1.0f)) return "a path's wear must be 0 to 1";
            if (step.wear_pictures.size() > k_max_wear_pictures) {
                return "a path takes at most " + std::to_string(k_max_wear_pictures) + " wear pictures";
            }
            for (const WearPicture& w : step.wear_pictures) {
                // (Up to 8 m: as long as a drawn stamp, whose stray on a bend the wear allows for.)
                if (!(w.size >= 0.1f && w.size <= 8.0f)) return "a wear picture's size must be 0.1 to 8 metres";
                if (!(w.aspect >= 0.1f && w.aspect <= 10.0f)) return "a wear picture's aspect must be 0.1 to 10";
                if (!(w.spread >= 0.0f && w.spread <= 0.9f)) return "a wear picture's spread must be 0 to 0.9";
                if (!(w.every >= 1.0f && w.every <= 1000.0f)) return "a wear picture's every must be 1 to 1000 metres";
                if (!(w.turn >= 0.0f && w.turn <= 1.0f)) return "a wear picture's turn must be 0 to 1";
                if (!(w.depth >= 0.0f && w.depth <= 2.0f)) return "a wear picture's depth must be 0 to 2 metres";
                if (!(w.height_surface >= 0.01f && w.height_surface <= 1.0f)) return "a wear picture's height_surface must be 0.01 to 1";
                if (!(w.roughness >= 0.0f && w.roughness <= 1.0f)) return "a wear picture's roughness must be 0 to 1";
                if (!(w.opacity >= 0.0f && w.opacity <= 1.0f)) return "a wear picture's opacity must be 0 to 1";
                for (const float c : {w.color.x, w.color.y, w.color.z}) {
                    if (!(c >= 0.0f && c <= 1.0f)) return "a wear picture's colour must be 0 to 1";
                }
            }
            if (!step.wear_pictures.empty()) {
                // No more of them than cover the path twice over (each pixel shades every picture
                // over it): their area a metre of path against twice its narrowest width.
                float area = 0.0f, narrowest = 64.0f;
                for (const WearPicture& w : step.wear_pictures) area += w.size * w.size * std::min(w.aspect, 1.0f / w.aspect) / w.every;
                for (const RecipePathPoint& p : step.path) narrowest = std::min(narrowest, std::max(p.width, 1.0f));
                if (area > 2.0f * narrowest) {
                    return "a path's wear pictures would cover it more than twice over: fewer, smaller or further apart (a larger every)";
                }
            }
            if (!(step.road_soft_edge >= 0.0f && step.road_soft_edge <= 1.0f)) return "a road's soft edge must be 0 to 1";
            if (!(step.road_puddles >= 0.0f && step.road_puddles <= k_max_road_puddles)) return "a road's puddles must be 0 to 2";
            if (!(step.road_snow_tracks >= 0.0f && step.road_snow_tracks <= 1.0f)) return "a road's snow tracks must be 0 to 1";
            if (!(step.road_dry_roughness <= 1.0f) || (step.road_dry_roughness < 0.0f && step.road_dry_roughness != -1.0f)) {
                return "a road's dry roughness must be 0 to 1";
            }
            if (!(step.road_image_length >= 0.0f && step.road_image_length <= k_max_road_image_length)) {
                return "a road's image length must be 0 to 1000";
            }
            if (!step.props.empty() || !step.prop_changes.empty()) {
                if (step.surface == PathSurface::plain) return "only a trail or road takes roadside props";
                if (std::string problem = road_props_problem(step.props, step.prop_changes); !problem.empty()) return problem;
            }
            if (!(step.road_tiling >= k_min_road_tiling && step.road_tiling <= k_max_road_tiling)) {
                return "a road's tiling must be 0.1 to 1000 metres";
            }
            if (step.surface != PathSurface::plain) {
                for (const RecipePathPoint& p : step.path) {
                    if (p.width > k_max_surfaced_path_width) {
                        return "a trail's or road's width must be at most " +
                               std::to_string(static_cast<int>(k_max_surfaced_path_width)) + " metres";
                    }
                }
            }
        }
    } else if (!step.path.empty()) {
        return "only a river or a path takes a path";
    }
    if (step.kind == RecipeStepKind::erode) {
        if (step.outline.size() < 3) return "an erode step needs an outline (the rain falls inside it)";
        double x0 = step.outline[0].x, z0 = step.outline[0].z, x1 = x0, z1 = z0;
        for (const GroundPoint& p : step.outline) {
            x0 = std::min(x0, p.x), z0 = std::min(z0, p.z), x1 = std::max(x1, p.x), z1 = std::max(z1, p.z);
        }
        if (x1 - x0 > k_max_recipe_erode_side || z1 - z0 > k_max_recipe_erode_side) {
            return "an erode step's outline must span at most " + std::to_string(static_cast<int>(k_max_recipe_erode_side)) +
                   " metres each way";
        }
        if (!(step.amount >= 0.05f && step.amount <= 4.0f)) {
            return "an erode step's amount (drops a square metre) must be 0.05 to 4";
        }
    }
    if (step.kind == RecipeStepKind::terrace) {
        if (!(step.amount >= 0.05f)) return "a terrace's amount (its step's height) must be 0.05 metres or more";
        if (!(step.sharpness >= 0.0f && step.sharpness <= 1.0f)) return "sharpness must be 0 to 1";
    }
    return std::nullopt;
}

void RecipeArea::add(const RecipeArea& other) {
    if (everywhere || other.nowhere()) return; // (all already, or nothing to add)
    if (other.everywhere) {
        everywhere = true;
        return;
    }
    if (nowhere()) {
        *this = other;
        return;
    }
    x0 = std::min(x0, other.x0);
    z0 = std::min(z0, other.z0);
    x1 = std::max(x1, other.x1);
    z1 = std::max(z1, other.z1);
}

namespace {
constexpr RecipeArea k_nowhere{false, 0.0, 0.0, -1.0, -1.0};
}

RecipeArea recipe_step_area(const RecipeStep& step) {
    if (!step.enabled || !(step.strength > 0.0f)) return k_nowhere;
    RecipeArea area;
    if (takes_map(step.kind)) {
        area = {false, std::min(step.from.x, step.to.x), std::min(step.from.z, step.to.z),
                std::max(step.from.x, step.to.x), std::max(step.from.z, step.to.z)};
    }
    if (takes_path(step.kind)) {
        const std::vector<SplinePoint> spline = spline_of(step.path);
        if (spline.empty()) return k_nowhere;
        float widest = 0.0f;
        for (const RecipePathPoint& p : step.path) widest = std::max(widest, p.width);
        const double reach = static_cast<double>(widest) * 0.5 + static_cast<double>(step.falloff) + k_path_step;
        area = {false, spline[0].x, spline[0].z, spline[0].x, spline[0].z};
        for (const SplinePoint& p : spline) {
            area.x0 = std::min(area.x0, p.x);
            area.z0 = std::min(area.z0, p.z);
            area.x1 = std::max(area.x1, p.x);
            area.z1 = std::max(area.z1, p.z);
        }
        area.x0 -= reach;
        area.z0 -= reach;
        area.x1 += reach;
        area.z1 += reach;
        return area;
    }
    if (step.outline.size() >= 3) {
        RecipeArea box{false, step.outline[0].x, step.outline[0].z, step.outline[0].x, step.outline[0].z};
        for (const GroundPoint& p : step.outline) {
            box.x0 = std::min(box.x0, p.x);
            box.z0 = std::min(box.z0, p.z);
            box.x1 = std::max(box.x1, p.x);
            box.z1 = std::max(box.z1, p.z);
        }
        if (area.everywhere) {
            area = box;
        } else { // (a map's rectangle cut by the outline)
            area = {false, std::max(area.x0, box.x0), std::max(area.z0, box.z0), std::min(area.x1, box.x1),
                    std::min(area.z1, box.z1)};
            if (area.x1 < area.x0 || area.z1 < area.z0) return k_nowhere;
        }
    }
    return area;
}

bool recipe_steps_alike(const RecipeStep& a, const RecipeStep& b) {
    if (a.kind != b.kind || a.enabled != b.enabled || a.strength != b.strength || a.outline != b.outline ||
        a.falloff != b.falloff) {
        return false;
    }
    switch (a.kind) {
    case RecipeStepKind::import:
    case RecipeStepKind::stamp:
        return a.file == b.file && a.from == b.from && a.to == b.to && a.low == b.low && a.high == b.high;
    case RecipeStepKind::noise:
        return a.amount == b.amount && a.wavelength == b.wavelength && a.octaves == b.octaves && a.seed == b.seed &&
               a.ridged == b.ridged;
    case RecipeStepKind::terrace:
        return a.amount == b.amount && a.sharpness == b.sharpness;
    case RecipeStepKind::raise:
        return a.amount == b.amount;
    case RecipeStepKind::flatten:
        return a.height == b.height;
    case RecipeStepKind::river:
        return a.amount == b.amount && a.path == b.path && a.seed == b.seed;
    case RecipeStepKind::path:
        // (A trail's dip is its ground; a road's ground is a plain path's; layer and edge are paint.)
        return a.amount == b.amount && a.path == b.path &&
               (a.surface == PathSurface::trail) == (b.surface == PathSurface::trail) &&
               (a.surface != PathSurface::trail || a.dip == b.dip);
    case RecipeStepKind::erode:
        return a.amount == b.amount && a.seed == b.seed;
    }
    return false;
}

bool RecipeStep::operator==(const RecipeStep& other) const {
    return name == other.name && (!takes_map(kind) || made_with == other.made_with) && water == other.water &&
           (kind != RecipeStepKind::path ||
            (surface == other.surface && layer == other.layer && edge == other.edge && dip == other.dip &&
             road_color == other.road_color && road_roughness == other.road_roughness && road_maps == other.road_maps &&
             road_tiling == other.road_tiling && road_soft_edge == other.road_soft_edge &&
             road_puddles == other.road_puddles && road_snow_tracks == other.road_snow_tracks && road_dry_roughness == other.road_dry_roughness &&
             road_image == other.road_image && road_image_way == other.road_image_way && road_image_flipped == other.road_image_flipped &&
             road_image_length == other.road_image_length && road_clear_crossings == other.road_clear_crossings && wear == other.wear && wear_pictures == other.wear_pictures &&
             baked == other.baked && props == other.props && prop_changes == other.prop_changes)) &&
           recipe_steps_alike(*this, other);
}

RecipeChange recipe_change(const GroundRecipe& before, const GroundRecipe& after) {
    RecipeChange change;
    const usize shared = std::min(before.steps.size(), after.steps.size());
    while (change.first < shared && recipe_steps_alike(before.steps[change.first], after.steps[change.first])) {
        ++change.first;
    }
    while (change.last < shared - change.first &&
           recipe_steps_alike(before.steps[before.steps.size() - 1 - change.last],
                              after.steps[after.steps.size() - 1 - change.last])) {
        ++change.last;
    }
    return change;
}

RecipeArea recipe_changed_area(const GroundRecipe& before, const GroundRecipe& after) {
    // The steps both lists start with leave the same ground, and those both end with are each a
    // rule of the place and the height under it: the ground differs only where a step between
    // them lies, in either list.
    const RecipeChange change = recipe_change(before, after);
    RecipeArea area = k_nowhere;
    for (usize i = change.first; i + change.last < before.steps.size(); ++i) area.add(recipe_step_area(before.steps[i]));
    for (usize i = change.first; i + change.last < after.steps.size(); ++i) area.add(recipe_step_area(after.steps[i]));
    // A river, path or erode step among those both end with reads the ground all over it: where
    // the change reaches what it reads, all its area may change (and so on for those after it).
    for (usize k = change.last; k-- > 0;) {
        const RecipeStep& step = after.steps[after.steps.size() - 1 - k];
        const RecipeArea reads = recipe_step_reads(step);
        if (!area.nowhere() && !reads.nowhere() && area.touches(reads.x0, reads.z0, reads.x1, reads.z1)) {
            area.add(recipe_step_area(step));
        }
    }
    return area;
}

float recipe_step_weight(const RecipeStep& step, double x, double z) {
    if (!step.enabled || !(step.strength > 0.0f)) return 0.0f;
    double inside = std::numeric_limits<double>::max();
    if (takes_map(step.kind)) inside = inside_rectangle(step, x, z);
    if (step.outline.size() >= 3) inside = std::min(inside, inside_outline(step.outline, x, z));
    if (inside < 0.0) return 0.0f;
    if (!(step.falloff > 0.0f) || inside >= static_cast<double>(step.falloff)) return step.strength;
    const double t = inside / static_cast<double>(step.falloff);
    return step.strength * static_cast<float>(t * t * (3.0 - 2.0 * t));
}

float recipe_noise(double x, double z, u32 seed) {
    const double fx = std::floor(x), fz = std::floor(z);
    const i64 i = static_cast<i64>(fx), j = static_cast<i64>(fz);
    const double a = x - fx, b = z - fz;
    const double u = a * a * a * (a * (a * 6.0 - 15.0) + 10.0);
    const double v = b * b * b * (b * (b * 6.0 - 15.0) + 10.0);
    const double near = lattice(i, j, seed) + (lattice(i + 1, j, seed) - lattice(i, j, seed)) * u;
    const double far = lattice(i, j + 1, seed) + (lattice(i + 1, j + 1, seed) - lattice(i, j + 1, seed)) * u;
    return static_cast<float>(near + (far - near) * v);
}

std::vector<usize> level_with_lake(const std::vector<RecipeChannel::Sample>& s) {
    const usize n = s.size();
    std::vector<usize> out(n, n);
    for (usize i = 0; i < n;) {
        usize j = i + 1;
        while (j < n && (s[j].type == ChannelType::pool) == (s[i].type == ChannelType::pool)) ++j;
        if (s[i].type == ChannelType::pool) {
            const float lake = s[j - 1].level;
            const auto level = [&](usize m, usize end) {
                return m > 0 && m + 1 < n && s[m].type != ChannelType::pool &&
                       std::abs(s[m].along - s[end].along) <= k_lake_level_reach &&
                       std::abs(s[m].level - lake) <= k_level_with_lake;
            };
            for (usize m = i; m > 0 && level(m - 1, i); --m) out[m - 1] = i;
            for (usize m = j; m < n && level(m, j - 1); ++m) {
                if (out[m] == n) out[m] = i; // (one level with the pool upstream too keeps that one)
            }
        }
        i = j;
    }
    return out;
}

const char* channel_type_name(ChannelType type) { return k_channel_names[static_cast<usize>(type)]; }

ChannelType channel_type_of(double slope) {
    if (slope > 0.5) return ChannelType::falls;
    if (slope >= 0.075) return ChannelType::cascade;
    if (slope >= 0.03) return ChannelType::step_pool;
    if (slope >= 0.015) return ChannelType::plane_bed;
    if (slope >= 0.001) return ChannelType::pool_riffle;
    return ChannelType::pool;
}

namespace {

// Metres from one step (or riffle) to the next where a stretch of `type` falling `slope` is `width` wide; none (0)
// where its water runs even.
double step_spacing(ChannelType type, double width, double slope) {
    const double steep = std::max(slope, 1.0e-6);
    switch (type) {
    case ChannelType::pool_riffle: return std::max(k_step_least_run, std::min(k_riffle_widths * width, k_step_most / steep));
    case ChannelType::step_pool: return std::max(k_step_least_run, std::min(k_step_widths * width, k_step_most / steep));
    case ChannelType::cascade: return std::max(k_step_least_run, std::min(width, 0.5 * k_step_most / steep));
    default: return 0.0;
    }
}

// A river's steps and riffles: for each sample the first of its own (`from`) and the first of the next (`to`: the
// stretch's last sample at its end); both the sample itself in a stretch that has none. Each is as long as the
// river is wide where it starts, so they stay whole where the width changes, and water and bed step together.
struct RiverStep {
    usize from = 0, to = 0;
};
// (A step ends where it has dropped k_step_most too, however short: the ground's own slope is not even.)
std::vector<RiverStep> river_steps(const std::vector<RecipeChannel::Sample>& s, const std::vector<RecipeChannel::Stretch>& stretches, u32 seed) {
    std::vector<RiverStep> out(s.size());
    for (usize i = 0; i < s.size(); ++i) out[i] = {i, i};
    for (const RecipeChannel::Stretch& st : stretches) {
        const usize last = st.to - 1;
        for (usize a = st.from; a < last;) {
            double spacing = step_spacing(st.type, static_cast<double>(s[a].width), st.slope);
            if (!(spacing > 0.0)) break;
            // (No two alike: rocks lie as they fell.)
            const bool steps = st.type != ChannelType::pool_riffle;
            if (steps) spacing = std::max(k_step_least_run, spacing * (1.0 + k_step_uneven * static_cast<double>(recipe_noise(s[a].x * 0.31, s[a].z * 0.31, seed))));
            usize b = a + 1;
            while (b < last && s[b].along - s[a].along < spacing) {
                if (steps && s[b].along - s[a].along >= k_step_least_run && s[a].level - s[b].level >= k_step_most) break;
                ++b;
            }
            if (s[last].along - s[b].along < 0.5 * spacing) b = last; // (no scrap of a step at the end)
            for (usize i = a; i < b; ++i) out[i] = {a, b};
            if (b == last) out[last] = {a, b};
            a = b;
        }
    }
    return out;
}

// How much of a step a river `width` metres wide takes: boulders wedge from bank to bank across a brook, not across
// a wide river. (Whole at any width, a river 18 m wide ran to the sea down straight white stairs.)
double step_share(double width) {
    return 1.0 - smooth01((width - k_step_whole_width) / (k_step_wide_width - k_step_whole_width));
}

// The water of a river stepped down its slope, as real water runs: over a step's or a riffle's lip it drops, then
// it stands all but level to the next. It meets the even slope it had at the end of every pool and is under it in
// between (by a step's drop at most), so it never rises over a bank the even water kept within.
// (An even slope of water over a stepped bed was one tilted sheet, everywhere as fast and as white.)
void stepped_levels(std::vector<RecipeChannel::Sample>& s, const std::vector<RiverStep>& steps) {
    // The ground's own small falls: water already coming down k_step_tall or more steeply enough to be one. A step
    // over any of one is left as it is (it cut the fall in two, neither half tall enough to be drawn as a fall).
    std::vector<usize> ledges(s.size() + 1, 0); // (samples of one, before each)
    for (usize i = 0; i + 1 < s.size();) {
        usize j = i;
        while (j + 1 < s.size() && static_cast<double>(s[j].level) - static_cast<double>(s[j + 1].level) >= k_step_steepest * (s[j + 1].along - s[j].along) &&
               s[j + 1].along > s[j].along) ++j;
        if (j > i && static_cast<double>(s[i].level) - static_cast<double>(s[j].level) >= k_step_tall) {
            for (usize k = i + 1; k <= j; ++k) ledges[k] = 1;
        }
        i = std::max(j, i + 1);
    }
    for (usize i = 1; i < ledges.size(); ++i) ledges[i] += ledges[i - 1];
    for (usize a = 0; a < s.size();) {
        const usize b = steps[a].to;
        if (b <= a) {
            ++a;
            continue;
        }
        const double run = s[b].along - s[a].along;
        const double top = static_cast<double>(s[a].level), drop = top - static_cast<double>(s[b].level);
        // (How far the drop reaches: a riffle its share of the way, a step as long as its slope needs.)
        const bool riffle = s[a].type == ChannelType::pool_riffle;
        const double share = riffle ? k_riffle_fall : k_step_fall;
        // (With what the water has just fallen as steeply above it, on ground steep there by itself.)
        double fallen_by = share * drop;
        for (usize i = a; !riffle && i > 0 && fallen_by <= k_step_tall; --i) {
            const double fell = static_cast<double>(s[i - 1].level) - static_cast<double>(s[i].level);
            if (fell < k_step_steepest * (s[i].along - s[i - 1].along)) break;
            fallen_by += fell;
        }
        const double reach = riffle ? k_riffle_run * run : share * drop / (fallen_by > k_step_tall ? k_step_slope_tall : k_step_slope);
        // (Steep already, or level: as it is.)
        const bool ledge = ledges[b] > ledges[a];
        if (run > 0.0 && drop > 0.02 && reach < 0.7 * share * run && !ledge &&
            (riffle ? share * drop < k_step_steepest * reach : drop < k_step_steepest * run)) {
            // (One share for the whole step: changing along it with the width, the water rose.)
            const double taken = riffle ? 1.0 : step_share(static_cast<double>(s[a].width));
            for (usize i = a + 1; i < b; ++i) {
                const double along = s[i].along - s[a].along;
                const double fallen = along < reach ? share * along / reach : share + (1.0 - share) * (along - reach) / (run - reach);
                const double even = static_cast<double>(s[i].level);
                s[i].level = static_cast<float>(even + taken * std::min(top - fallen * drop - even, 0.0));
            }
        }
        a = b;
    }
}

// A river's levels and bed, or a path's surface, from the ground under its spline.
void shape_channel(const RecipeStep& step, RecipeChannel& c) {
    std::vector<RecipeChannel::Sample>& s = c.samples;
    const usize n = s.size();
    std::vector<double> ground(n);
    // (Heights in whole 2^-20 m, a millionth: their running sums are then exact, so an average is of its own window
    // alone, and ground changed at one end of a road leaves the levels at the other as they were, to the last bit.)
    const auto whole = [](double v) { return std::floor(v * 1048576.0 + 0.5) / 1048576.0; };
    for (usize i = 0; i < n; ++i) ground[i] = whole(s[i].ground);
    // The level along it, averaged over `half` samples either side (prefix sums).
    const auto averaged = [n](const std::vector<double>& v, usize half) {
        std::vector<double> sums(n + 1, 0.0), out(n);
        for (usize i = 0; i < n; ++i) sums[i + 1] = sums[i] + v[i];
        for (usize i = 0; i < n; ++i) {
            const usize a = i >= half ? i - half : 0, b = std::min(n, i + half + 1);
            out[i] = (sums[b] - sums[a]) / static_cast<double>(b - a);
        }
        return out;
    };
    if (step.kind == RecipeStepKind::path) {
        // A level smoothed over a few widths, then no steeper than the grade asked, both ways.
        float widest = 0.0f;
        for (const RecipeChannel::Sample& p : s) widest = std::max(widest, p.width);
        std::vector<double> level = averaged(ground, static_cast<usize>(std::max(5.0, 2.0 * static_cast<double>(widest)) / k_path_step));
        const double grade = static_cast<double>(step.amount);
        for (int pass = 0; pass < 2; ++pass) {
            for (usize i = 1; i < n; ++i) {
                const double run = s[i].along - s[i - 1].along;
                level[i] = std::clamp(level[i], level[i - 1] - grade * run, level[i - 1] + grade * run);
            }
            for (usize i = n - 1; i-- > 0;) {
                const double run = s[i + 1].along - s[i].along;
                level[i] = std::clamp(level[i], level[i + 1] - grade * run, level[i + 1] + grade * run);
            }
        }
        for (usize i = 0; i < n; ++i) s[i].level = s[i].bed = static_cast<float>(level[i]);
        c.stretches.push_back({0, n, ChannelType::plane_bed, 0.0});
        return;
    }
    // A river: water that never runs uphill, a little under the ground it follows.
    const std::vector<double> water = never_rising(ground);
    for (usize i = 0; i < n; ++i) s[i].level = static_cast<float>(water[i]) - k_river_freeboard;
    // Each sample's class by the fall of the water over five widths about it (20 m at least), and
    // falls where it drops more steeply than 1 in 2 over a width (4 m at least).
    // The first sample at or past `along`, the last if none.
    const auto index_at = [&](double along) {
        const auto it = std::lower_bound(s.begin(), s.end(), along,
                                         [](const RecipeChannel::Sample& q, double v) { return q.along < v; });
        return std::min(static_cast<usize>(it - s.begin()), n - 1);
    };
    const auto fall_over = [&](usize i, double half_length) {
        usize a = index_at(s[i].along - half_length), b = index_at(s[i].along + half_length);
        if (a > 0 && s[a].along > s[i].along - half_length) --a;
        const double run = s[b].along - s[a].along;
        return run > 0.0 ? static_cast<double>(s[a].level - s[b].level) / run : 0.0;
    };
    for (usize i = 0; i < n; ++i) {
        const double w = static_cast<double>(s[i].width);
        const double steep = fall_over(i, std::max(2.0, 0.5 * w));
        s[i].type = steep > 0.5 ? ChannelType::falls : channel_type_of(fall_over(i, std::max(10.0, 2.5 * w)));
    }
    // Stretches, those shorter than a width taken into the one before.
    for (usize i = 0; i < n;) {
        usize j = i + 1;
        while (j < n && s[j].type == s[i].type) ++j;
        const bool short_one = s[j - 1].along - s[i].along < static_cast<double>(s[i].width) && s[i].type != ChannelType::falls;
        if (short_one && !c.stretches.empty() && c.stretches.back().type != ChannelType::falls) {
            for (usize k = i; k < j; ++k) s[k].type = c.stretches.back().type;
            c.stretches.back().to = j;
        } else {
            c.stretches.push_back({i, j, s[i].type, 0.0});
        }
        i = j;
    }
    for (RecipeChannel::Stretch& st : c.stretches) {
        const double run = s[st.to - 1].along - s[st.from].along;
        st.slope = run > 0.0 ? static_cast<double>(s[st.from].level - s[st.to - 1].level) / run : 0.0;
    }
    const std::vector<RiverStep> steps = river_steps(s, c.stretches, step.seed);
    stepped_levels(s, steps);
    // The bed, carved by class: pools deeper; pools and riffles, and steps with a pool below each; a rough bed of boulders; a plunge pool
    // below a fall.
    const double depth = static_cast<double>(step.amount);
    for (const RecipeChannel::Stretch& st : c.stretches) {
        for (usize i = st.from; i < st.to; ++i) {
            RecipeChannel::Sample& p = s[i];
            const double w = static_cast<double>(p.width), level = static_cast<double>(p.level);
            double bed = level - depth;
            switch (st.type) {
            case ChannelType::pool:
                bed = level - 1.5 * depth;
                break;
            case ChannelType::pool_riffle: {
                // (A smoothed triangle wave, 1 at a riffle and 0 at a pool: cos would differ between machines. The
                // riffle, shallowest, is in the middle of the reach its water falls over.)
                const double run = s[steps[i].to].along - s[steps[i].from].along;
                const double phase = run > 0.0 ? (p.along - s[steps[i].from].along) / run - 0.5 * k_riffle_run + 0.5 : 0.0;
                const double tri = 1.0 - std::abs(2.0 * (phase - std::floor(phase)) - 1.0);
                bed = level - depth * (1.0 + 0.35 * (1.0 - 2.0 * smooth01(tri)));
                break;
            }
            case ChannelType::plane_bed:
            case ChannelType::falls:
                break;
            case ChannelType::step_pool: {
                // The step's lip: the end of its run downstream; the bed level with it, and
                // scoured deeper just below the step before.
                const usize lip = steps[i].to;
                const double run = s[lip].along - s[steps[i].from].along;
                const double frac = run > 0.0 ? (p.along - s[steps[i].from].along) / run : 1.0;
                // (As much of it as the water steps: a wide river's lies more evenly under it.)
                const double carved = static_cast<double>(s[lip].level) - depth - 0.5 * depth * (1.0 - smooth01(frac * 2.0));
                bed = level - depth + step_share(static_cast<double>(s[steps[i].from].width)) * (carved - (level - depth));
                break;
            }
            case ChannelType::cascade:
                bed = level - 0.7 * depth +
                      0.35 * depth * static_cast<double>(recipe_noise(p.x / (0.5 * w), p.z / (0.5 * w), step.seed));
                break;
            }
            p.bed = static_cast<float>(bed);
        }
    }
    // Where one class meets another the beds are blended over a width either side (but at a
    // fall, which drops as its water does).
    {
        std::vector<double> bed(n), sums(n + 1, 0.0);
        for (usize i = 0; i < n; ++i) bed[i] = s[i].bed;
        for (usize i = 0; i < n; ++i) sums[i + 1] = sums[i] + whole(bed[i]);
        for (usize k = 1; k < c.stretches.size(); ++k) {
            const RecipeChannel::Stretch &up = c.stretches[k - 1], &down = c.stretches[k];
            if (up.type == ChannelType::falls || down.type == ChannelType::falls) continue;
            const double at = s[down.from].along, w = static_cast<double>(s[down.from].width);
            const usize from = index_at(at - w), to = index_at(at + w);
            const usize half = std::max<usize>(1, static_cast<usize>(0.5 * w / k_path_step));
            for (usize i = from; i <= to; ++i) {
                const usize a = i >= half ? i - half : 0, b = std::min(n, i + half + 1);
                const double average = (sums[b] - sums[a]) / static_cast<double>(b - a);
                const double ramp = std::max(0.0, 1.0 - std::abs(s[i].along - at) / w); // (no step where it starts)
                const double mixed = bed[i] + (average - bed[i]) * ramp;
                // Boundaries a width apart: the nearer one's blend.
                if (ramp > 0.0 && std::abs(static_cast<double>(s[i].bed) - bed[i]) <= std::abs(mixed - bed[i])) {
                    s[i].bed = static_cast<float>(mixed);
                }
            }
        }
    }
    // (Blended across a drop, a shallow river's bed stood out of its water.)
    for (RecipeChannel::Sample& p : s) p.bed = std::min(p.bed, static_cast<float>(static_cast<double>(p.level) - 0.3 * depth));
    // How much each sample is a pool (water standing over its banks): blended over a width, so a
    // pool's edges fade into the channel's.
    {
        std::vector<double> sums(n + 1, 0.0);
        for (usize i = 0; i < n; ++i) sums[i + 1] = sums[i] + (s[i].type == ChannelType::pool ? 1.0 : 0.0);
        for (usize i = 0; i < n; ++i) {
            const usize half = std::max<usize>(1, static_cast<usize>(0.5 * static_cast<double>(s[i].width) / k_path_step));
            const usize a = i >= half ? i - half : 0, b = std::min(n, i + half + 1);
            s[i].pool = static_cast<float>((sums[b] - sums[a]) / static_cast<double>(b - a));
        }
    }
    for (const RecipeChannel::Stretch& st : c.stretches) {
        // Below a fall, a plunge pool a width and a half long, as deep as half the drop (up to
        // three times the water's depth).
        if (st.type == ChannelType::falls && st.to < n) {
            const double drop = static_cast<double>(s[st.from].level - s[st.to - 1].level);
            const double scour = std::min(0.5 * drop, 3.0 * depth);
            const double length = 1.5 * static_cast<double>(s[st.to].width);
            for (usize i = st.to; i < n && s[i].along - s[st.to].along < length; ++i) {
                const double t = (s[i].along - s[st.to].along) / length;
                s[i].bed = std::min(s[i].bed, static_cast<float>(static_cast<double>(s[i].level) - depth - scour * (1.0 - smooth01(t))));
            }
        }
    }
}

u64 square_key(i64 i, i64 j) {
    // (Each half offset so the keys sort as (i, j) do, below zero too: the squares of one i
    // from j - 1 to j + 1 lie together.)
    const auto half = [](i64 v) { return static_cast<u64>(static_cast<u32>(static_cast<i32>(v)) ^ 0x80000000u); };
    return (half(i) << 32) | half(j);
}

void index_channel(RecipeChannel& c) {
    const std::vector<RecipeChannel::Sample>& s = c.samples;
    c.bin = std::max(c.reach + k_path_step, 4.0);
    c.squares.clear();
    c.squares.reserve(s.size());
    for (usize k = 0; k < s.size(); ++k) {
        const i64 i = static_cast<i64>(std::floor(s[k].x / c.bin)), j = static_cast<i64>(std::floor(s[k].z / c.bin));
        c.squares.push_back({square_key(i, j), static_cast<u32>(k)});
    }
    std::sort(c.squares.begin(), c.squares.end());
}

// Calls `each(a, b, t, d2)` for the nearest place on each stretch of a channel's spline near (x, z)
// (the samples either side, how far between, and the distance squared).
template <typename Each>
void near_spline(const RecipeChannel& c, double x, double z, const Each& each) {
    const std::vector<RecipeChannel::Sample>& s = c.samples;
    const i64 ci = static_cast<i64>(std::floor(x / c.bin)), cj = static_cast<i64>(std::floor(z / c.bin));
    {
        for (i64 i = ci - 1; i <= ci + 1; ++i) {
            // (One search a column: its three squares' samples lie together.)
            const u64 last = square_key(i, cj + 1);
            auto it = std::lower_bound(c.squares.begin(), c.squares.end(), std::pair<u64, u32>{square_key(i, cj - 1), 0});
            for (; it != c.squares.end() && it->first <= last; ++it) {
                const usize at = it->second;
                for (usize other : {at > 0 ? at - 1 : at, at + 1 < s.size() ? at + 1 : at}) {
                    const usize a = std::min(at, other), b = std::max(at, other);
                    const double ex = s[b].x - s[a].x, ez = s[b].z - s[a].z;
                    const double length = ex * ex + ez * ez;
                    const double t = length > 0.0 ? std::clamp(((x - s[a].x) * ex + (z - s[a].z) * ez) / length, 0.0, 1.0) : 0.0;
                    const double dx = x - (s[a].x + t * ex), dz = z - (s[a].z + t * ez);
                    each(a, b, t, dx * dx + dz * dz);
                }
            }
        }
    }
}

} // namespace

bool recipe_channel_near(const RecipeChannel& c, double x, double z) {
    const std::vector<RecipeChannel::Sample>& s = c.samples;
    if (s.size() < 2) return false;
    // channel_height's own rule (it leaves the height alone past the reach of every stretch
    // near_spline shows it), stopping at the first stretch within reach: with a wide falloff
    // most places are, and are found at once.
    const double reach2 = c.reach * c.reach;
    const i64 ci = static_cast<i64>(std::floor(x / c.bin)), cj = static_cast<i64>(std::floor(z / c.bin));
    for (i64 i = ci - 1; i <= ci + 1; ++i) {
        const u64 last = square_key(i, cj + 1);
        auto it = std::lower_bound(c.squares.begin(), c.squares.end(), std::pair<u64, u32>{square_key(i, cj - 1), 0});
        for (; it != c.squares.end() && it->first <= last; ++it) {
            const usize at = it->second;
            // (A sample within reach is on both its stretches; else each is tried.)
            const double px = x - s[at].x, pz = z - s[at].z;
            if (px * px + pz * pz <= reach2) return true;
            for (usize other : {at > 0 ? at - 1 : at, at + 1 < s.size() ? at + 1 : at}) {
                const usize a = std::min(at, other), b = std::max(at, other);
                const double ex = s[b].x - s[a].x, ez = s[b].z - s[a].z;
                const double length = ex * ex + ez * ez;
                const double t = length > 0.0 ? std::clamp(((x - s[a].x) * ex + (z - s[a].z) * ez) / length, 0.0, 1.0) : 0.0;
                const double dx = x - (s[a].x + t * ex), dz = z - (s[a].z + t * ez);
                if (dx * dx + dz * dz <= reach2) return true;
            }
        }
    }
    return false;
}

namespace {

// The height a river or path leaves at a place where the steps before left `h`.
float channel_height(const RecipeStep& step, const RecipeChannel& c, double x, double z, float h) {
    if (c.samples.size() < 2) return h;
    const double here = static_cast<double>(h), falloff = static_cast<double>(step.falloff);
    const double reach2 = c.reach * c.reach;
    // What the channel makes of the place, seen from one place on its spline.
    const auto shaped = [&](usize ia, usize ib, double t, double d2) {
        const RecipeChannel::Sample &a = c.samples[ia], &b = c.samples[ib];
        const auto mid = [&](float u, float v) { return static_cast<double>(u) + (static_cast<double>(v) - static_cast<double>(u)) * t; };
        const double half = 0.5 * mid(a.width, b.width);
        const double level = mid(a.level, b.level), bed = mid(a.bed, b.bed);
        const double r = std::sqrt(d2);
        if (step.kind == RecipeStepKind::path) {
            // Flat across but for a slight crown (a trail: worn down in its middle, rising to its
            // sides); cut into the ground beside it and built over dips, both fading out over the
            // falloff.
            double surface = level - 0.02 * std::min(r, half);
            if (step.surface == PathSurface::trail) {
                const double u = half > 0.0 ? std::min(r / half, 1.0) : 1.0;
                surface = level - static_cast<double>(step.dip) * (1.0 - u * u);
            }
            if (r <= half) return surface;
            if (falloff > 0.0 && r < half + falloff) return surface + (here - surface) * smooth01((r - half) / falloff);
            return here;
        }
        // The channel: its bed in the middle rising to its edge a little over the water; beside
        // it the ground brought to that edge, fading out. Where it runs, banks lower than the
        // edge are built up to it (so the water stays in its channel); where it pools, the ground
        // is only cut, and the water stands over it as a lake.
        const double edge = level + static_cast<double>(k_river_bank);
        const double pool = mid(a.pool, b.pool);
        double running = here, pooled = here;
        if (r <= half) {
            const double u = r / half;
            running = bed + (edge - bed) * u * u;
            pooled = std::min(here, running);
        } else if (falloff > 0.0 && r < half + falloff) {
            const double f = smooth01((r - half) / falloff);
            running = edge + (here - edge) * f;
            pooled = here > edge ? running : here;
        }
        return running + (pooled - running) * pool;
    };
    double to = here;
    if (step.kind == RecipeStepKind::path) {
        // The nearest place on the path.
        double best = std::numeric_limits<double>::max();
        usize ba = 0, bb = 0;
        double bt = 0.0;
        near_spline(c, x, z, [&](usize a, usize b, double t, double d2) {
            if (d2 < best) best = d2, ba = a, bb = b, bt = t;
        });
        if (!(best <= reach2)) return h;
        to = shaped(ba, bb, bt, best);
    } else {
        // A river lowers more than it builds: the lowest of what each place near it on its
        // spline makes (places square on to the spline, and the nearest), so where two bends
        // come close the ground has no seam between them. Building banks follows the nearest
        // place, so where a bend that builds meets one that cuts a small seam is left.
        double best = std::numeric_limits<double>::max(), lowest = std::numeric_limits<double>::max();
        double nearest_to = here;
        bool any = false;
        near_spline(c, x, z, [&](usize a, usize b, double t, double d2) {
            if (!(d2 <= reach2)) return;
            any = true;
            const double v = shaped(a, b, t, d2);
            // (Not a sample's round end: that would reach upstream of a fall.)
            if (t > 0.0 && t < 1.0) lowest = std::min(lowest, v);
            if (d2 < best) best = d2, nearest_to = v;
        });
        if (!any) return h;
        lowest = std::min(lowest, nearest_to);
        to = std::min(lowest, here) + std::max(nearest_to - here, 0.0);
    }
    return h + static_cast<float>(to - here) * step.strength;
}

// Rain wearing the ground (an erode step): drops that run downhill, take soil where they speed up
// and lay it down where they slow, after Beyer's "Implementation of a method for hydraulic erosion"
// (2015). Every number is worked with + - * / and sqrt alone, the drops placed by a counter hash,
// so the same ground comes out on every machine.
constexpr double k_erode_spacing = 1.0;   // metres between the grid's samples
constexpr int k_drop_steps = 64;          // the most steps a drop runs
constexpr int k_drop_radius = 3;          // samples round a drop it wears
// (Drops that kept a twentieth of their way, ran 32 steps and wore two samples round them left
// no gullies at a drop a square metre: pits and mounds a few metres across, a steep slope
// bumpy all over from afar, the owner's PC 2026-12-18.)
constexpr double k_drop_inertia = 0.3;    // how much a drop keeps its way
constexpr double k_drop_capacity = 1.0;   // soil a drop can carry, for its fall, speed and water
constexpr double k_drop_least_capacity = 0.01;
constexpr double k_drop_erode = 0.1;      // of what it could still carry, taken a step
constexpr double k_drop_deposit = 0.3;    // of what it carries over that, laid down a step
constexpr double k_drop_evaporate = 0.02; // of its water lost a step
constexpr double k_drop_gravity = 4.0;
constexpr double k_drop_most_cut = 0.5;   // metres a drop takes a step at most (so it never digs a pit)
constexpr int k_worn_smooth = 2;          // times what the rain did is smoothed (1 2 1 each way: the lone drops' marks)

u32 drop_hash(u32 seed, u32 n) {
    u32 h = seed * 0x9E3779B9u ^ (n + 0x7F4A7C15u) * 0x85EBCA6Bu;
    h ^= h >> 16;
    h *= 0x7FEB352Du;
    h ^= h >> 15;
    h *= 0x846CA68Bu;
    h ^= h >> 16;
    return h;
}

double drop_unit(u32 seed, u32 n) { return static_cast<double>(drop_hash(seed, n) >> 8) / 16777216.0; }

struct ErodeGrid {
    double x0 = 0.0, z0 = 0.0;
    u32 width = 0, height = 0;
    usize size() const { return static_cast<usize>(width) * height; }
};

// The grid an erode step works on: its outline's box and the drop's reach round it.
ErodeGrid erode_grid(const RecipeStep& step) {
    ErodeGrid g;
    if (step.outline.size() < 3) return g;
    double x0 = step.outline[0].x, z0 = step.outline[0].z, x1 = x0, z1 = z0;
    for (const GroundPoint& p : step.outline) {
        x0 = std::min(x0, p.x), z0 = std::min(z0, p.z), x1 = std::max(x1, p.x), z1 = std::max(z1, p.z);
    }
    if (!(x1 - x0 <= k_max_recipe_erode_side && z1 - z0 <= k_max_recipe_erode_side)) return g;
    const double pad = static_cast<double>(k_drop_radius + 1) * k_erode_spacing;
    g.x0 = std::floor((x0 - pad) / k_erode_spacing) * k_erode_spacing;
    g.z0 = std::floor((z0 - pad) / k_erode_spacing) * k_erode_spacing;
    g.width = static_cast<u32>(std::ceil((x1 + pad - g.x0) / k_erode_spacing)) + 1;
    g.height = static_cast<u32>(std::ceil((z1 + pad - g.z0) / k_erode_spacing)) + 1;
    return g;
}

usize erode_drops(const RecipeStep& step, usize inside) {
    return static_cast<usize>(std::llround(static_cast<double>(step.amount) * static_cast<double>(inside) *
                                           k_erode_spacing * k_erode_spacing));
}

// Rains `drops` drops on the samples listed in `inside` of heights `h` (width x height), wearing it.
void rain_on(std::vector<double>& h, u32 width, u32 height, const std::vector<u32>& inside, usize drops, u32 seed) {
    struct Touch {
        i32 di, dj;
        double weight;
    };
    std::vector<Touch> brush;
    double total = 0.0;
    for (i32 dj = -k_drop_radius; dj <= k_drop_radius; ++dj) {
        for (i32 di = -k_drop_radius; di <= k_drop_radius; ++di) {
            const double w = static_cast<double>(k_drop_radius) - std::sqrt(static_cast<double>(di * di + dj * dj));
            if (w > 0.0) {
                brush.push_back({di, dj, w});
                total += w;
            }
        }
    }
    for (Touch& b : brush) b.weight /= total;
    const auto at = [&](u32 i, u32 j) -> double& { return h[static_cast<usize>(j) * width + i]; };
    // The height at a place and its slope (bilinear over the cell it is in).
    const auto ground = [&](double x, double z, double& gx, double& gz) {
        const u32 i = static_cast<u32>(x), j = static_cast<u32>(z);
        const double u = x - static_cast<double>(i), v = z - static_cast<double>(j);
        const double a = at(i, j), b = at(i + 1, j), c = at(i, j + 1), d = at(i + 1, j + 1);
        gx = (b - a) * (1.0 - v) + (d - c) * v;
        gz = (c - a) * (1.0 - u) + (d - b) * u;
        return a * (1.0 - u) * (1.0 - v) + b * u * (1.0 - v) + c * (1.0 - u) * v + d * u * v;
    };
    const double right = static_cast<double>(width) - 1.0, far = static_cast<double>(height) - 1.0;
    for (usize n = 0; n < drops && !inside.empty(); ++n) {
        const u32 k = static_cast<u32>(n);
        const u32 cell = inside[drop_hash(seed, 3 * k) % inside.size()];
        double x = static_cast<double>(cell % width) + drop_unit(seed, 3 * k + 1) - 0.5;
        double z = static_cast<double>(cell / width) + drop_unit(seed, 3 * k + 2) - 0.5;
        if (!(x >= 0.0 && x < right && z >= 0.0 && z < far)) continue;
        double dx = 0.0, dz = 0.0, speed = 1.0, water = 1.0, soil = 0.0;
        // Soil laid at the corners of the cell (i, j) by how near (u, v) each is.
        const auto lay = [&](u32 i, u32 j, double u, double v, double amount) {
            at(i, j) += amount * (1.0 - u) * (1.0 - v);
            at(i + 1, j) += amount * u * (1.0 - v);
            at(i, j + 1) += amount * (1.0 - u) * v;
            at(i + 1, j + 1) += amount * u * v;
        };
        bool gone = false;
        for (int life = 0; life < k_drop_steps; ++life) {
            const u32 i = static_cast<u32>(x), j = static_cast<u32>(z);
            const double u = x - static_cast<double>(i), v = z - static_cast<double>(j);
            double gx = 0.0, gz = 0.0;
            const double here = ground(x, z, gx, gz);
            dx = dx * k_drop_inertia - gx * (1.0 - k_drop_inertia);
            dz = dz * k_drop_inertia - gz * (1.0 - k_drop_inertia);
            const double length = std::sqrt(dx * dx + dz * dz);
            if (!(length > 1.0e-9)) break;
            dx /= length;
            dz /= length;
            x += dx;
            z += dz;
            if (!(x >= 0.0 && x < right && z >= 0.0 && z < far)) {
                // Its soil stays at the grid's edge, where it left. (Carried off with it, the
                // edge was only ever cut: under heavy rain a trench tens of metres deep that
                // ate back into the outline.)
                lay(i, j, u, v, soil);
                gone = true;
                break;
            }
            double nx = 0.0, nz = 0.0;
            const double fall = ground(x, z, nx, nz) - here; // negative downhill
            const double capacity = std::max(-fall * speed * water * k_drop_capacity, k_drop_least_capacity);
            if (soil > capacity || fall > 0.0) {
                // Laid down at the corners of the cell it left, by how near each is.
                const double laid = fall > 0.0 ? std::min(fall, soil) : (soil - capacity) * k_drop_deposit;
                soil -= laid;
                lay(i, j, u, v, laid);
            } else {
                // Taken from round the place it left, never more than it fell.
                // (Past the grid's edge nothing is taken: the drop carries only what it took.)
                const double taken = std::min({(capacity - soil) * k_drop_erode, -fall, k_drop_most_cut});
                for (const Touch& b : brush) {
                    const i64 bi = static_cast<i64>(i) + b.di, bj = static_cast<i64>(j) + b.dj;
                    if (bi < 0 || bj < 0 || bi >= static_cast<i64>(width) || bj >= static_cast<i64>(height)) continue;
                    at(static_cast<u32>(bi), static_cast<u32>(bj)) -= taken * b.weight;
                    soil += taken * b.weight;
                }
            }
            speed = std::sqrt(std::max(speed * speed - fall * k_drop_gravity, 0.0));
            water *= 1.0 - k_drop_evaporate;
        }
        // A drop that dries out or comes to rest on the grid lays what it still carries there.
        if (!gone && soil > 0.0) {
            const u32 i = std::min(static_cast<u32>(x), width - 2), j = std::min(static_cast<u32>(z), height - 2);
            lay(i, j, std::min(x - static_cast<double>(i), 1.0), std::min(z - static_cast<double>(j), 1.0), soil);
        }
    }
}

// The change an erode step makes to the ground `before(x, z)` gives (the steps before it).
template <typename Before>
RecipeChannel::Change worn_ground(const RecipeStep& step, const Before& before) {
    RecipeChannel::Change out;
    const ErodeGrid g = erode_grid(step);
    if (g.size() == 0) return out;
    std::vector<double> h(g.size());
    std::vector<u32> inside;
    for (u32 j = 0; j < g.height; ++j) {
        for (u32 i = 0; i < g.width; ++i) {
            const double x = g.x0 + static_cast<double>(i) * k_erode_spacing, z = g.z0 + static_cast<double>(j) * k_erode_spacing;
            h[static_cast<usize>(j) * g.width + i] = static_cast<double>(before(x, z));
            if (recipe_step_weight(step, x, z) > 0.0f) inside.push_back(j * g.width + i);
        }
    }
    const std::vector<double> was = h;
    rain_on(h, g.width, g.height, inside, erode_drops(step, inside.size()), step.seed);
    // What the rain did, smoothed: a gully is many drops' work and wider than the smoothing, a
    // lone drop's pit or the mound it left is not, and goes. (Sums and halves alone: the same
    // on every machine. At the grid's edge, the edge's own sample again.)
    std::vector<double> did(g.size()), across(g.size());
    for (usize k = 0; k < g.size(); ++k) did[k] = h[k] - was[k];
    for (int pass = 0; pass < k_worn_smooth; ++pass) {
        for (u32 j = 0; j < g.height; ++j) {
            const usize row = static_cast<usize>(j) * g.width;
            for (u32 i = 0; i < g.width; ++i) {
                across[row + i] = 0.25 * did[row + (i > 0 ? i - 1 : i)] + 0.5 * did[row + i] +
                                  0.25 * did[row + (i + 1 < g.width ? i + 1 : i)];
            }
        }
        for (u32 j = 0; j < g.height; ++j) {
            const usize row = static_cast<usize>(j) * g.width;
            const usize up = static_cast<usize>(j > 0 ? j - 1 : j) * g.width;
            const usize down = static_cast<usize>(j + 1 < g.height ? j + 1 : j) * g.width;
            for (u32 i = 0; i < g.width; ++i) did[row + i] = 0.25 * across[up + i] + 0.5 * across[row + i] + 0.25 * across[down + i];
        }
    }
    out.x0 = g.x0;
    out.z0 = g.z0;
    out.width = g.width;
    out.height = g.height;
    out.metres.resize(g.size());
    for (usize k = 0; k < g.size(); ++k) out.metres[k] = static_cast<float>(did[k]);
    return out;
}

// What an erode step's grid says the rain did at a place (bilinear; 0 off it).
float worn_at(const RecipeChannel::Change& c, double x, double z) {
    if (c.metres.empty()) return 0.0f;
    const double fx = (x - c.x0) / k_erode_spacing, fz = (z - c.z0) / k_erode_spacing;
    if (!(fx >= 0.0 && fz >= 0.0 && fx <= static_cast<double>(c.width - 1) && fz <= static_cast<double>(c.height - 1))) {
        return 0.0f;
    }
    const u32 i = std::min(static_cast<u32>(fx), c.width - 2), j = std::min(static_cast<u32>(fz), c.height - 2);
    const double u = fx - static_cast<double>(i), v = fz - static_cast<double>(j);
    const auto m = [&](u32 a, u32 b) { return static_cast<double>(c.metres[static_cast<usize>(b) * c.width + a]); };
    return static_cast<float>(m(i, j) * (1.0 - u) * (1.0 - v) + m(i + 1, j) * u * (1.0 - v) + m(i, j + 1) * (1.0 - u) * v +
                              m(i + 1, j + 1) * u * v);
}

} // namespace

std::vector<RecipePathSample> recipe_path_spline(const std::vector<RecipePathPoint>& path) {
    std::vector<RecipePathSample> out;
    for (const SplinePoint& p : spline_of(path)) out.push_back({p.x, p.z, p.along, p.width});
    return out;
}

usize recipe_step_samples(const RecipeStep& step) {
    if (!reads_ground(step.kind) || !step.enabled || !(step.strength > 0.0f)) return 0;
    if (step.kind == RecipeStepKind::erode) return erode_grid(step).size();
    return spline_of(step.path).size();
}

RecipeArea recipe_step_reads(const RecipeStep& step) {
    if (!reads_ground(step.kind)) return k_nowhere;
    const RecipeArea area = recipe_step_area(step);
    if (step.kind != RecipeStepKind::erode || area.nowhere()) return area;
    // (Drops run over the whole grid, past the outline's box.)
    const ErodeGrid g = erode_grid(step);
    if (g.size() == 0) return area;
    return {false, g.x0, g.z0, g.x0 + static_cast<double>(g.width - 1) * k_erode_spacing,
            g.z0 + static_cast<double>(g.height - 1) * k_erode_spacing};
}

usize recipe_step_rain(const RecipeStep& step) {
    if (step.kind != RecipeStepKind::erode || !step.enabled || !(step.strength > 0.0f)) return 0;
    // (Drops fall only inside the outline: the box is the most.)
    return erode_drops(step, erode_grid(step).size()) * static_cast<usize>(k_drop_steps);
}

RecipeChannel recipe_channel(const GroundRecipe& recipe, RecipeMaps maps, usize i, std::span<const usize> before,
                             std::span<const RecipeChannel* const> channels) {
    RecipeChannel c;
    const RecipeStep& step = recipe.steps[i];
    if (!reads_ground(step.kind) || !step.enabled || !(step.strength > 0.0f)) return c;
    std::vector<RecipeArea> areas;
    areas.reserve(before.size());
    for (const usize k : before) areas.push_back(recipe_step_area(recipe.steps[k]));
    // The ground the steps before leave at (x, z).
    const auto ground_before = [&](double x, double z) {
        float g = 0.0f;
        for (usize b = 0; b < before.size(); ++b) {
            if (!areas[b].touches(x, z, x, z)) continue;
            const usize k = before[b];
            g = recipe_step_height(recipe.steps[k], k < maps.size() ? maps[k] : nullptr, x, z, g, channels[b]);
        }
        return g;
    };
    if (step.kind == RecipeStepKind::erode) {
        c.change = worn_ground(step, ground_before);
        return c;
    }
    const std::vector<SplinePoint> spline = spline_of(step.path);
    if (spline.size() < 2) return c;
    c.samples.reserve(spline.size());
    float widest = 0.0f;
    for (const SplinePoint& p : spline) {
        // The ground the steps before leave here (their rivers and paths too).
        const float g = ground_before(p.x, p.z);
        RecipeChannel::Sample sample;
        sample.x = p.x;
        sample.z = p.z;
        sample.along = p.along;
        sample.width = p.width;
        sample.ground = g;
        c.samples.push_back(sample);
        widest = std::max(widest, p.width);
    }
    c.reach = 0.5 * static_cast<double>(widest) + static_cast<double>(step.falloff);
    shape_channel(step, c);
    index_channel(c);
    return c;
}

RecipePrepared prepare_recipe(const GroundRecipe& recipe, RecipeMaps maps, std::span<const u8> only) {
    RecipePrepared out;
    out.channels.resize(recipe.steps.size());
    std::vector<RecipeArea> areas;
    areas.reserve(recipe.steps.size());
    for (const RecipeStep& s : recipe.steps) areas.push_back(recipe_step_area(s));
    std::vector<usize> before;
    std::vector<const RecipeChannel*> channels;
    for (usize i = 0; i < recipe.steps.size(); ++i) {
        const RecipeStep& step = recipe.steps[i];
        if (!reads_ground(step.kind) || (!only.empty() && (i >= only.size() || only[i] == 0))) continue;
        // (The steps before it that share its box.)
        before.clear();
        channels.clear();
        const RecipeArea reads = recipe_step_reads(step);
        for (usize k = 0; k < i; ++k) {
            if (!areas[k].touches(reads.x0, reads.z0, reads.x1, reads.z1)) continue;
            before.push_back(k);
            channels.push_back(out.channels[k].empty() ? nullptr : &out.channels[k]);
        }
        out.channels[i] = recipe_channel(recipe, maps, i, before, channels);
    }
    return out;
}

float recipe_step_height(const RecipeStep& step, const HeightMap* map, double x, double z, float h,
                         const RecipeChannel* channel) {
    if (takes_path(step.kind)) {
        if (!step.enabled || !(step.strength > 0.0f) || channel == nullptr) return h;
        return channel_height(step, *channel, x, z, h);
    }
    const float weight = recipe_step_weight(step, x, z);
    if (!(weight > 0.0f)) return h;
    if (step.kind == RecipeStepKind::erode) return channel == nullptr ? h : h + worn_at(channel->change, x, z) * weight;
    float to = h;
    switch (step.kind) {
    case RecipeStepKind::import:
    case RecipeStepKind::stamp: {
        if (map == nullptr || map->width == 0 || map->height == 0) return h;
        const double u = (x - step.from.x) / (step.to.x - step.from.x);
        const double v = (z - step.from.z) / (step.to.z - step.from.z);
        const float grey = map->at(u, v);
        const float metres = step.low + (step.high - step.low) * grey;
        to = step.kind == RecipeStepKind::import ? metres : h + metres;
        break;
    }
    case RecipeStepKind::noise: {
        double sum = 0.0, high = 0.0, scale = 1.0 / static_cast<double>(step.wavelength), gain = 1.0;
        for (u32 o = 0; o < step.octaves; ++o) {
            double n = static_cast<double>(recipe_noise(x * scale, z * scale, step.seed + o * 7919u));
            if (step.ridged) n = 1.0 - 2.0 * std::abs(n);
            sum += n * gain;
            high += gain;
            scale *= 2.0;
            gain *= 0.5;
        }
        to = h + step.amount * static_cast<float>(sum / high);
        break;
    }
    case RecipeStepKind::terrace: {
        const double tread = static_cast<double>(step.amount);
        const double at = static_cast<double>(h) / tread;
        const double floor = std::floor(at), part = at - floor;
        // Sharp: the riser in the last (1 - sharpness) of the step, the tread level before it.
        const double riser = std::max(1.0 - static_cast<double>(step.sharpness), 1.0e-3);
        const double t = std::clamp((part - (1.0 - riser)) / riser, 0.0, 1.0);
        to = static_cast<float>((floor + t * t * (3.0 - 2.0 * t)) * tread);
        break;
    }
    case RecipeStepKind::raise:
        to = h + step.amount;
        break;
    case RecipeStepKind::flatten:
        to = step.height;
        break;
    case RecipeStepKind::river:
    case RecipeStepKind::path:
    case RecipeStepKind::erode:
        break;
    }
    return h + (to - h) * weight;
}

float recipe_height(const GroundRecipe& recipe, RecipeMaps maps, double x, double z, float base,
                    const RecipePrepared* prepared) {
    RecipePrepared own;
    if (prepared == nullptr) {
        own = prepare_recipe(recipe, maps);
        prepared = &own;
    }
    float h = base;
    for (usize i = 0; i < recipe.steps.size(); ++i) {
        const RecipeChannel* channel =
            i < prepared->channels.size() && !prepared->channels[i].empty() ? &prepared->channels[i] : nullptr;
        h = recipe_step_height(recipe.steps[i], i < maps.size() ? maps[i] : nullptr, x, z, h, channel);
    }
    return h;
}

} // namespace giant::world
