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

constexpr const char* k_kind_names[] = {"import", "stamp", "noise", "terrace", "raise", "flatten", "river", "path"};
constexpr const char* k_channel_names[] = {"pool", "pool_riffle", "plane_bed", "step_pool", "cascade", "falls"};

bool takes_map(RecipeStepKind kind) { return kind == RecipeStepKind::import || kind == RecipeStepKind::stamp; }
bool takes_path(RecipeStepKind kind) { return kind == RecipeStepKind::river || kind == RecipeStepKind::path; }

constexpr double k_path_step = 1.0;      // metres between a spline's samples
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

std::optional<std::string> check_recipe_step(const RecipeStep& step) {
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
        if (!finite(p.x) || !finite(p.z) || std::abs(p.x) > 1.0e7 || std::abs(p.z) > 1.0e7) {
            return "outline points must be within 10000 km of the origin";
        }
    }
    const auto height_ok = [](float v) { return std::isfinite(v) && std::abs(v) <= 10000.0f; };
    if (takes_map(step.kind)) {
        if (step.file.empty() || step.file.size() > 1024) return "file must be 1 to 1024 characters";
        for (const double v : {step.from.x, step.from.z, step.to.x, step.to.z}) {
            if (!finite(v) || std::abs(v) > 1.0e7) return "from and to must be within 10000 km of the origin";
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
            if (!finite(p.x) || !finite(p.z) || std::abs(p.x) > 1.0e7 || std::abs(p.z) > 1.0e7) {
                return "path points must be within 10000 km of the origin";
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
    } else if (!step.path.empty()) {
        return "only a river or a path takes a path";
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
        return a.amount == b.amount && a.path == b.path;
    }
    return false;
}

bool RecipeStep::operator==(const RecipeStep& other) const {
    return name == other.name && (!takes_map(kind) || made_with == other.made_with) && water == other.water &&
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
    // A river or path among those both end with reads the ground along its whole length: where the
    // change reaches it, all of it may change (and so on for those after it).
    for (usize k = change.last; k-- > 0;) {
        const RecipeStep& step = after.steps[after.steps.size() - 1 - k];
        if (!takes_path(step.kind)) continue;
        const RecipeArea its = recipe_step_area(step);
        if (!area.nowhere() && !its.nowhere() && area.touches(its.x0, its.z0, its.x1, its.z1)) area.add(its);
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

// A river's levels and bed, or a path's surface, from the ground under its spline.
void shape_channel(const RecipeStep& step, RecipeChannel& c) {
    std::vector<RecipeChannel::Sample>& s = c.samples;
    const usize n = s.size();
    std::vector<double> ground(n);
    for (usize i = 0; i < n; ++i) ground[i] = s[i].ground;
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
    // The bed, carved by class: pools deeper; pools and riffles every six widths; steps every
    // two and a half widths with a pool below each; a rough bed of boulders; a plunge pool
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
                // (A smoothed triangle wave, 1 at a pool and -1 at a riffle: cos would differ between machines.)
                const double phase = p.along / (6.0 * w);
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
                const double spacing = 2.5 * w;
                const double from = s[st.from].along;
                const double step_no = std::floor((p.along - from) / spacing);
                const double lip_along = std::min(from + (step_no + 1.0) * spacing, s[st.to - 1].along);
                const usize lip = std::clamp(index_at(lip_along), i, st.to - 1);
                const double frac = (p.along - from - step_no * spacing) / spacing;
                bed = static_cast<double>(s[lip].level) - depth - 0.5 * depth * (1.0 - smooth01(frac * 2.0));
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
        for (usize i = 0; i < n; ++i) sums[i + 1] = sums[i] + bed[i];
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
    return (static_cast<u64>(static_cast<u32>(static_cast<i32>(i))) << 32) | static_cast<u64>(static_cast<u32>(static_cast<i32>(j)));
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
    for (i64 j = cj - 1; j <= cj + 1; ++j) {
        for (i64 i = ci - 1; i <= ci + 1; ++i) {
            const u64 key = square_key(i, j);
            auto it = std::lower_bound(c.squares.begin(), c.squares.end(), std::pair<u64, u32>{key, 0});
            for (; it != c.squares.end() && it->first == key; ++it) {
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
            // Flat across but for a slight crown; cut into the ground beside it and built over dips,
            // both fading out over the falloff.
            const double surface = level - 0.02 * std::min(r, half);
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

} // namespace

usize recipe_step_samples(const RecipeStep& step) {
    if (!takes_path(step.kind) || !step.enabled || !(step.strength > 0.0f)) return 0;
    return spline_of(step.path).size();
}

RecipePrepared prepare_recipe(const GroundRecipe& recipe, RecipeMaps maps) {
    RecipePrepared out;
    out.channels.resize(recipe.steps.size());
    for (usize i = 0; i < recipe.steps.size(); ++i) {
        const RecipeStep& step = recipe.steps[i];
        if (!takes_path(step.kind) || !step.enabled || !(step.strength > 0.0f)) continue;
        const std::vector<SplinePoint> spline = spline_of(step.path);
        if (spline.size() < 2) continue;
        RecipeChannel& c = out.channels[i];
        c.samples.reserve(spline.size());
        float widest = 0.0f;
        for (const SplinePoint& p : spline) {
            // The ground the steps before leave here (their rivers and paths too).
            float g = 0.0f;
            for (usize k = 0; k < i; ++k) {
                g = recipe_step_height(recipe.steps[k], k < maps.size() ? maps[k] : nullptr, p.x, p.z, g,
                                       out.channels[k].samples.empty() ? nullptr : &out.channels[k]);
            }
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
            i < prepared->channels.size() && !prepared->channels[i].samples.empty() ? &prepared->channels[i] : nullptr;
        h = recipe_step_height(recipe.steps[i], i < maps.size() ? maps[i] : nullptr, x, z, h, channel);
    }
    return h;
}

} // namespace giant::world
