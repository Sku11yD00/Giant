#include "giant/world/water_bed.h"

#include "giant/world/ground_recipe.h"
#include "giant/world/water.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <numbers>
#include <unordered_map>
#include <utility>

namespace giant::world {

namespace {

constexpr double k_reach = 48.0;     // metres past the shore its banks are shaped at most
constexpr double k_raised_side = 0.5; // a raised bank's outer slope, metres a metre
constexpr float k_shore_depth = 0.15f; // metres of water at the shore itself (a narrow river's: `Shore`)
constexpr double k_shore_slope = 0.12;  // the ground's slope at least where it runs through a wide water's surface
// A bank cut back everywhere alike is a road's cutting. So along the water it changes: here it rises at
// WaterBed::bank from the water's edge, there it starts with a strip and climbs so gently that grass holds most of the
// way up, k_bank_set_back metres lower than the other in the end. (Set back 4 m, a cut 8 m high still had its bare band
// from end to end, like a path along the river: PC water_place8.) By the place alone, so dug again it is the same bank.
// (A slope that varied all the way up, not by metres, cut gullies into a high bank.)
constexpr double k_bank_set_back = 14.0;
constexpr double k_bank_gentlest = 0.25; // of `bank`, at the foot of the gentlest
constexpr double k_bank_patch = 38.0;    // metres: about how far apart the gentle and the steep parts are
constexpr double k_bank_strip = 2.0;     // metres the strip at the foot is wider at most
constexpr double k_bank_even_from = 0.5; // of the reach: from there up it comes back to the even bank, or a cut that high would end in a wall

bool in_i32(i64 v) { return v >= std::numeric_limits<i32>::min() && v <= std::numeric_limits<i32>::max(); }
i64 floor_div(i64 a, i64 b) {
    const i64 q = a / b;
    return (a % b != 0 && (a < 0) != (b < 0)) ? q - 1 : q;
}

constexpr double k_shelf = 1.5; // samples: how far out and in from the shore the ground runs evenly through the surface
constexpr double k_lake_side = 0.36; // a lake's bed: silt lies on no steeper slope than about this
constexpr double k_lake_floor = 0.95; // of the way to its middle: as deep as asked by there

double reach_of(const WaterBed& bed, double spacing) {
    // (The gentle shelf by the shore too: a deep lake was left as much too shallow all over.)
    return std::max(k_reach, static_cast<double>(bed.depth) / std::max(0.05, static_cast<double>(bed.side)) + k_shelf * spacing);
}

double smooth01(double v) {
    v = std::clamp(v, 0.0, 1.0);
    return v * v * (3.0 - 2.0 * v);
}

// How high over the foot of its bank the ground may stand `out` metres past it, at (x, z).
double bank_most(const WaterBed& bed, double reach, double x, double z, double out) {
    const auto noise = [&](double apart, u32 seed) { return static_cast<double>(recipe_noise(x / apart, z / apart, seed)); };
    const double gentle = smooth01(0.5 + 0.9 * noise(k_bank_patch, 0x6b616e62u) + 0.3 * noise(0.4 * k_bank_patch, 0x70697274u));
    const double slope = static_cast<double>(bed.bank);
    const double up = std::max(0.0, out - k_bank_strip * gentle);
    const double back = k_bank_set_back * gentle * (1.0 - smooth01((out / reach - k_bank_even_from) / (1.0 - k_bank_even_from)));
    return slope * up - back * (1.0 - std::exp(-(1.0 - k_bank_gentlest) * slope * up / k_bank_set_back));
}

// How the ground runs through the water's surface at a shore. The ground is drawn straight between its samples: where
// it stepped from under the water to over it from one to the next, a shore lying aslant came out as their staircase,
// saw teeth along every bank (PC water_place8). One even slope from `wide` metres inside the shore to as far outside
// comes out as the line it is. A river a few samples wide has no room for that and keeps the step (`even`: 0); so does ground that lay under the
// water already and is dammed: what is deeper stays.
struct Shore {
    double wide = 0.0, slope = 0.0, bed_slope = 0.0, even = 0.0, rim = 0.0, depth = 0.0;

    Shore(const WaterBed& bed, double spacing, double half_width) {
        wide = k_shelf * spacing;
        slope = std::max(static_cast<double>(bed.rim) / wide, std::min(k_shore_slope, static_cast<double>(bed.side)));
        bed_slope = std::min(slope, static_cast<double>(bed.side)); // (the bed's own never steeper than `side`)
        even = smooth01(half_width / wide - 1.0);
        rim = static_cast<double>(bed.rim);
        depth = static_cast<double>(k_shore_depth);
    }
    // The bank over the water `out` metres outside the shore, no higher ground to cut; the water's depth `in` metres inside.
    double over(double out) const { return rim + (slope * std::min(out, wide) - rim) * even; }
    double under(double in, double side) const {
        const double step = depth + side * in;
        return step + (bed_slope * std::min(in, wide) + side * std::max(0.0, in - wide) - step) * even;
    }
};

// The bed with every number one to work with.
WaterBed checked(WaterBed bed) {
    const auto within = [](float v, float least, float most, float otherwise) {
        return std::isfinite(v) ? std::clamp(v, least, most) : otherwise;
    };
    const WaterBed usual;
    bed.depth = within(bed.depth, 0.1f, k_most_water_bed, usual.depth);
    bed.side = within(bed.side, 0.05f, 4.0f, usual.side);
    bed.bank = within(bed.bank, 0.05f, 4.0f, usual.bank);
    bed.rim = within(bed.rim, 0.0f, 10.0f, usual.rim);
    return bed;
}

double area_of(std::span<const WaterPoint> outline) {
    double twice = 0.0;
    for (usize k = 0; k < outline.size(); ++k) {
        const WaterPoint& p = outline[k];
        const WaterPoint& q = outline[(k + 1) % outline.size()];
        twice += (p.x - outline[0].x) * (q.z - outline[0].z) - (q.x - outline[0].x) * (p.z - outline[0].z);
    }
    return 0.5 * twice;
}

// Twice a lake's area over the way round it: a round one's radius, a long one's width.
double breadth_of(std::span<const WaterPoint> outline) {
    double round_it = 0.0;
    for (usize k = 0; k < outline.size(); ++k) {
        const WaterPoint& q = outline[(k + 1) % outline.size()];
        round_it += std::hypot(q.x - outline[k].x, q.z - outline[k].z);
    }
    return round_it > 0.0 ? 2.0 * std::abs(area_of(outline)) / round_it : 0.0;
}

// The bed this water gets. A lake's sides are gentle where it is wide enough to be as deep as asked all the same: at
// `side` they were steep enough for ground that is bare where it is steep, a zigzag ring round every pond under the
// water (PC water_place10).
WaterBed bed_for(const Water& water, const WaterBed& given, double spacing) {
    WaterBed bed = checked(given);
    if (water.kind != WaterKind::lake || water.outline.size() < 3) return bed;
    // What the shelf by the shore takes of the way down is made up for past it (`Shore::under`).
    const double wide = k_shelf * spacing;
    const double shelf = std::min(k_lake_side, std::max(static_cast<double>(bed.rim) / wide, k_shore_slope));
    // (Its middle is a radius from the shore of a round one, half its breadth from a long one's: told by its breadth
    // against a round one's of the same area.)
    const double breadth = breadth_of(water.outline);
    const double area = std::abs(area_of(water.outline));
    const double middle = breadth * (area > 0.0 ? 0.5 + 0.5 * std::pow(breadth * breadth * std::numbers::pi / area, 2.0) : 0.0);
    const double room = k_lake_floor * middle - wide;
    const double needed = (static_cast<double>(bed.depth) - shelf * wide) / room;
    if (!(room > 0.0) || !std::isfinite(needed)) return bed;
    // (In steps, so a point of its shore dragged leaves the rest of its bed as it is.)
    bed.side = std::min(bed.side, static_cast<float>(std::max(k_lake_side, 0.06 * std::ceil(needed / 0.06))));
    return bed;
}

struct Box {
    double x0, z0, x1, z1;
};
// The boxes round its parts (a river's stretches; a lake), as far as the ground is shaped: a long river's bounds are
// mostly ground far from it.
std::vector<Box> boxes_of(const Terrain& terrain, const Water& water, const WaterBed& bed) {
    std::vector<Box> out;
    const double reach = reach_of(bed, terrain.spacing()) + 2.0 * terrain.spacing();
    if (water.kind == WaterKind::river) {
        for (usize i = 0; i + 1 < water.path.size(); ++i) {
            const RiverPoint& a = water.path[i];
            const RiverPoint& b = water.path[i + 1];
            const double r = reach + 0.5 * static_cast<double>(std::max(a.width, b.width));
            out.push_back({std::min(a.x, b.x) - r, std::min(a.z, b.z) - r, std::max(a.x, b.x) + r, std::max(a.z, b.z) + r});
        }
    } else if (water.kind == WaterKind::lake && water.outline.size() >= 3) {
        Box b{water.outline[0].x, water.outline[0].z, water.outline[0].x, water.outline[0].z};
        for (const WaterPoint& p : water.outline) {
            b = {std::min(b.x0, p.x), std::min(b.z0, p.z), std::max(b.x1, p.x), std::max(b.z1, p.z)};
        }
        out.push_back({b.x0 - reach, b.z0 - reach, b.x1 + reach, b.z1 + reach});
    }
    return out;
}

// What a place is to the water: metres inside its shore (under 0: outside) and the surface's height by it.
struct Near {
    float inside = -std::numeric_limits<float>::infinity();
    float level = 0.0f;
    float half = 0.0f; // half the water's width there
    // The lowest the ground may stand here to hold the water of every stretch near it (over a bend's inner side two
    // stretches meet at two heights, and the bank is the higher one's).
    float lowest = -std::numeric_limits<float>::infinity();
    bool mouth = false; // past a river's last point
};
using Tile = std::vector<Near>;

// Calls `at(near, x, z)` for the samples of the tiles in `tiles` within `box`.
template <typename F>
void each_sample(const Terrain& terrain, std::unordered_map<CellCoord, Tile, CellCoordHash>& tiles, const Box& box, F&& at) {
    const double s = terrain.spacing();
    const i64 n = terrain.samples();
    const i64 i0 = static_cast<i64>(std::ceil(box.x0 / s)), i1 = static_cast<i64>(std::floor(box.x1 / s));
    const i64 j0 = static_cast<i64>(std::ceil(box.z0 / s)), j1 = static_cast<i64>(std::floor(box.z1 / s));
    for (i64 cz = floor_div(j0, n); cz <= floor_div(j1, n); ++cz) {
        for (i64 cx = floor_div(i0, n); cx <= floor_div(i1, n); ++cx) {
            if (!in_i32(cx) || !in_i32(cz)) continue;
            const auto it = tiles.find({static_cast<i32>(cx), static_cast<i32>(cz)});
            if (it == tiles.end()) continue;
            for (i64 j = std::max(j0, cz * n); j <= std::min(j1, cz * n + n - 1); ++j) {
                for (i64 i = std::max(i0, cx * n); i <= std::min(i1, cx * n + n - 1); ++i) {
                    at(it->second[static_cast<usize>((j - cz * n) * n + (i - cx * n))], static_cast<double>(i) * s,
                       static_cast<double>(j) * s);
                }
            }
        }
    }
}

struct Way {
    double x = 1.0, z = 0.0;
};
Way way_at(std::span<const RiverPoint> path, usize i) {
    const RiverPoint& a = path[i > 0 ? i - 1 : 0];
    const RiverPoint& b = path[std::min(i + 1, path.size() - 1)];
    const double x = b.x - a.x, z = b.z - a.z, l = std::hypot(x, z);
    return l > 1e-9 ? Way{x / l, z / l} : Way{};
}

// The lowest ground across the river at point `i` and along the stretch before it (so a dip between two points is run
// through at its own height, not over on a dam).
std::optional<double> ground_for(const Terrain& terrain, std::span<const RiverPoint> path, usize i) {
    const Way way = way_at(path, i);
    std::optional<double> low = ground_across(terrain, path[i].x, path[i].z, way.x, way.z, path[i].width);
    if (i == 0) return low;
    const RiverPoint& a = path[i - 1];
    const RiverPoint& b = path[i];
    const double length = std::hypot(b.x - a.x, b.z - a.z);
    if (!(length > 1e-9) || !std::isfinite(length)) return low;
    const int steps = static_cast<int>(std::clamp(length / (2.0 * terrain.spacing()), 1.0, 256.0));
    for (int k = 1; k < steps; ++k) {
        const double t = static_cast<double>(k) / steps;
        const auto here = ground_across(terrain, a.x + (b.x - a.x) * t, a.z + (b.z - a.z) * t, (b.x - a.x) / length,
                                        (b.z - a.z) / length, static_cast<double>(a.width) + (static_cast<double>(b.width) - static_cast<double>(a.width)) * t);
        if (here) low = low ? std::min(*low, *here) : *here;
    }
    return low;
}

float level_on(double ground) {
    const double h = k_max_terrain_height;
    return static_cast<float>(std::clamp(ground - static_cast<double>(k_water_bed_under), -h, h));
}

} // namespace

std::optional<double> ground_across(const Terrain& terrain, double x, double z, double way_x, double way_z, double width) {
    std::optional<double> low;
    for (const double side : {0.0, -0.25, 0.25, -0.5, 0.5}) {
        const auto h = terrain.height_at(x - way_z * side * width, z + way_x * side * width);
        if (h && std::isfinite(*h)) low = low ? std::min(*low, *h) : *h;
    }
    return low;
}

void lay_river(const Terrain& terrain, std::vector<RiverPoint>& path) {
    float before = std::numeric_limits<float>::max();
    for (usize i = 0; i < path.size(); ++i) {
        const auto ground = ground_for(terrain, path, i);
        path[i].level = std::min(before, ground ? level_on(*ground) : path[i].level);
        before = path[i].level;
    }
}

float lay_river_point(const Terrain& terrain, std::span<const RiverPoint> path, usize at) {
    if (at >= path.size()) return 0.0f;
    const auto ground = ground_for(terrain, path, at);
    float level = ground ? level_on(*ground) : path[at].level;
    // (Between neighbours that run uphill already, by the one before.)
    if (at + 1 < path.size()) level = std::max(level, path[at + 1].level);
    if (at > 0) level = std::min(level, path[at - 1].level);
    return level;
}

std::optional<float> lay_lake(const Terrain& terrain, std::span<const WaterPoint> outline) {
    std::optional<double> low;
    for (usize i = 0; i < outline.size(); ++i) {
        const WaterPoint& a = outline[i];
        const WaterPoint& b = outline[(i + 1) % outline.size()];
        const double length = std::hypot(b.x - a.x, b.z - a.z);
        if (!std::isfinite(length)) continue;
        const int steps = static_cast<int>(std::clamp(length / terrain.spacing(), 1.0, 256.0));
        for (int k = 0; k < steps; ++k) {
            const double t = static_cast<double>(k) / steps;
            const auto h = terrain.height_at(a.x + (b.x - a.x) * t, a.z + (b.z - a.z) * t);
            if (h && std::isfinite(*h)) low = low ? std::min(*low, *h) : *h;
        }
    }
    if (!low) return std::nullopt;
    return level_on(*low);
}

std::optional<std::vector<CellCoord>> water_bed_cells(const Terrain& terrain, const Water& water, const WaterBed& given,
                                                      std::vector<CellCoord>* missing) {
    const WaterBed bed = bed_for(water, given, terrain.spacing());
    std::vector<CellCoord> cells;
    if (terrain.empty()) return cells;
    std::unordered_map<CellCoord, bool, CellCoordHash> seen;
    const double s = terrain.spacing();
    const i64 n = terrain.samples();
    const double per_tile = static_cast<double>(n) * static_cast<double>(n);
    double samples = 0.0;
    double visited = 0.0;
    for (const Box& b : boxes_of(terrain, water, bed)) {
        // (Counted by box: a stretch's box is looked at for that stretch, those of its neighbours over it again.)
        const double wide = (b.x1 - b.x0) / terrain.tile_size() + 2.0, deep = (b.z1 - b.z0) / terrain.tile_size() + 2.0;
        if (!(wide * deep * per_tile <= 64.0 * static_cast<double>(k_most_bed_samples))) return std::nullopt;
        const i64 x0 = floor_div(static_cast<i64>(std::ceil(b.x0 / s)), n), x1 = floor_div(static_cast<i64>(std::floor(b.x1 / s)), n);
        const i64 z0 = floor_div(static_cast<i64>(std::ceil(b.z0 / s)), n), z1 = floor_div(static_cast<i64>(std::floor(b.z1 / s)), n);
        visited += static_cast<double>(x1 - x0 + 1) * static_cast<double>(z1 - z0 + 1);
        if (visited > static_cast<double>(k_most_bed_cells)) return std::nullopt;
        for (i64 z = z0; z <= z1; ++z) {
            for (i64 x = x0; x <= x1; ++x) {
                if (!in_i32(x) || !in_i32(z)) continue;
                const CellCoord c{static_cast<i32>(x), static_cast<i32>(z)};
                const double left = static_cast<double>(x) * terrain.tile_size(), top = static_cast<double>(z) * terrain.tile_size();
                const double over_x = std::min(b.x1, left + terrain.tile_size()) - std::max(b.x0, left);
                const double over_z = std::min(b.z1, top + terrain.tile_size()) - std::max(b.z0, top);
                if (terrain.find(c) == nullptr) {
                    if (missing != nullptr && seen.emplace(c, true).second) missing->push_back(c);
                    continue;
                }
                samples += std::max(0.0, over_x / s) * std::max(0.0, over_z / s);
                if (samples > static_cast<double>(k_most_bed_samples)) return std::nullopt;
                if (seen.emplace(c, true).second) cells.push_back(c);
            }
        }
    }
    std::sort(cells.begin(), cells.end(), [](CellCoord a, CellCoord b) { return a.z != b.z ? a.z < b.z : a.x < b.x; });
    return cells;
}

void dig_water_bed(Terrain& terrain, const Water& water, const WaterBed& given, std::span<const Water> others,
                   std::vector<CellCoord>& changed) {
    const WaterBed bed = bed_for(water, given, terrain.spacing());
    const auto cells = water_bed_cells(terrain, water, bed);
    if (!cells || cells->empty()) return;
    const double s = terrain.spacing();
    const usize n = terrain.samples();
    const double reach = reach_of(bed, s);
    std::unordered_map<CellCoord, Tile, CellCoordHash> tiles;
    for (const CellCoord c : *cells) tiles.emplace(c, Tile(n * n));
    const std::vector<Box> boxes = boxes_of(terrain, water, bed);
    const double flat = 1.5 * s; // (the ground is drawn between its samples: a bank one wide would dip to the water)
    const auto bank_least = [&](double level, double inside, double half) {
        const Shore shore(bed, s, half);
        // (No higher than `rim`: a wide shelf is for ground that is cut, level ground by the water stays as it is.
        // A dam's crest is as much broader as it takes to rise to it.)
        const double crest = flat + 0.25 * s * shore.even;
        return static_cast<float>(level + std::min(static_cast<double>(bed.rim), shore.over(std::max(0.0, -inside))) - k_raised_side * std::max(0.0, -inside - crest));
    };
    // The other water near it, so a place far from any is not asked about each.
    std::vector<Water> beside;
    for (const Water& o : others) {
        if (!o.visible || o.name == water.name) continue;
        double x0, z0, x1, z1;
        if (water_bounds(o, x0, z0, x1, z1)) {
            const bool near = std::any_of(boxes.begin(), boxes.end(), [&](const Box& b) { return x0 <= b.x1 && x1 >= b.x0 && z0 <= b.z1 && z1 >= b.z0; });
            if (!near) continue;
        }
        beside.push_back(o);
    }
    // A river that begins in other water, or right by it, is as wide there as it is given.
    const bool source = water.kind == WaterKind::river && [&] {
        const RiverPoint& p = water.path[0];
        const Way way = way_at(water.path, 0);
        const double behind = 0.5 * static_cast<double>(p.width) + 2.0 * flat;
        for (int k = 0; k <= 16; ++k) {
            if (water_at(beside, p.x - way.x * behind * k / 16.0, p.z - way.z * behind * k / 16.0)) return false;
        }
        return true;
    }();
    // Ground past its mouth is cut back as its banks are, or it would end in a wall there; not where higher water is
    // near, whose bank that ground may be.
    const bool open_mouth = water.kind == WaterKind::river && [&] {
        const RiverPoint& p = water.path.back();
        const double r = reach + 0.5 * static_cast<double>(p.width);
        return std::none_of(beside.begin(), beside.end(), [&](const Water& o) {
            float level = o.level;
            if (o.kind == WaterKind::river) {
                level = -std::numeric_limits<float>::infinity();
                for (const RiverPoint& q : o.path) level = std::max(level, q.level);
            }
            double x0, z0, x1, z1;
            const bool near = !water_bounds(o, x0, z0, x1, z1) || (x0 <= p.x + r && x1 >= p.x - r && z0 <= p.z + r && z1 >= p.z - r);
            return near && level > p.level;
        });
    }();
    if (water.kind == WaterKind::river) {
        const usize last = water.path.size() - 2;
        for (usize k = 0; k < boxes.size(); ++k) {
            const RiverPoint& a = water.path[k];
            const RiverPoint& b = water.path[k + 1];
            const double dx = b.x - a.x, dz = b.z - a.z, squared = dx * dx + dz * dz;
            if (!(squared > 1e-12)) continue;
            const double length = std::sqrt(squared);
            each_sample(terrain, tiles, boxes[k], [&](Near& near, double x, double z) {
                const double along = ((x - a.x) * dx + (z - a.z) * dz) / squared;
                const double t = std::clamp(along, 0.0, 1.0);
                const double off = std::hypot(x - a.x - dx * t, z - a.z - dz * t);
                // (At least one sample across a river narrower than the ground's own steps.)
                const double half = std::max(0.5 * (static_cast<double>(a.width) + (static_cast<double>(b.width) - static_cast<double>(a.width)) * t), 0.75 * s);
                double inside = half - off;
                bool mouth = false;
                // (It ends square at its first point, with ground behind it, and open at its last.)
                if (k == 0 && along < 0.0) inside = std::min(inside, along * length);
                if (k == last && along > 1.0) {
                    inside = std::min(inside, (1.0 - along) * length);
                    mouth = true;
                }
                // (Past a point inside the river the next stretch has it, at its own width: as water_part_at.)
                const auto past = [&](usize from, usize to) {
                    const RiverPoint& c = water.path[from];
                    const RiverPoint& e = water.path[to];
                    return (x - c.x) * (e.x - c.x) + (z - c.z) * (e.z - c.z) >= 0.0 && (e.x != c.x || e.z != c.z);
                };
                if (along > 1.0 && k != last && past(k + 1, k + 2)) inside = std::min(inside, (1.0 - along) * length);
                if (along < 0.0 && k != 0 && past(k, k - 1)) inside = std::min(inside, along * length);
                const double square = inside;
                // (Its bed is rounded at its source, over half its width, at most half the stretch: a square end is a
                // dock's. Its water is square there all the same, and is held as such: `lowest`.)
                const double round = std::min(half, 0.5 * length);
                if (k == 0 && source && round > 2.0 * s && along * length < round) {
                    const double aside = std::abs((x - a.x) * dz - (z - a.z) * dx) / length;
                    inside = std::min(inside, (1.0 - std::hypot(aside / half, 1.0 - along * length / round)) * round);
                }
                const double level = static_cast<double>(a.level) + (static_cast<double>(b.level) - static_cast<double>(a.level)) * t;
                if (!mouth) near.lowest = std::max(near.lowest, bank_least(level, square >= 0.0 ? std::min(square, inside) : square, half));
                if (static_cast<float>(inside) > near.inside) {
                    near.inside = static_cast<float>(inside);
                    near.level = static_cast<float>(level);
                    near.half = static_cast<float>(half);
                    near.mouth = mouth;
                }
            });
        }
    } else {
        // How far each place is from the shore, an edge at a time; then which side of it, a row at a time.
        const auto half = static_cast<float>(breadth_of(water.outline));
        for (const CellCoord c : *cells) {
            for (Near& near : tiles.at(c)) near.inside = static_cast<float>(-reach), near.level = water.level, near.half = half;
        }
        for (usize k = 0; k < water.outline.size(); ++k) {
            const WaterPoint& a = water.outline[k];
            const WaterPoint& b = water.outline[(k + 1) % water.outline.size()];
            const double dx = b.x - a.x, dz = b.z - a.z, squared = dx * dx + dz * dz;
            const Box round{std::min(a.x, b.x) - reach, std::min(a.z, b.z) - reach, std::max(a.x, b.x) + reach, std::max(a.z, b.z) + reach};
            each_sample(terrain, tiles, round, [&](Near& near, double x, double z) {
                const double t = squared > 1e-12 ? std::clamp(((x - a.x) * dx + (z - a.z) * dz) / squared, 0.0, 1.0) : 0.0;
                near.inside = std::max(near.inside, static_cast<float>(-std::hypot(x - a.x - dx * t, z - a.z - dz * t)));
            });
        }
        Water shown = water;
        shown.visible = true;
        std::vector<double> crossings;
        for (const CellCoord c : *cells) {
            Tile& tile = tiles.at(c);
            for (usize j = 0; j < n; ++j) {
                const double z = (static_cast<double>(c.z) * static_cast<double>(n) + static_cast<double>(j)) * s;
                lake_row(shown, z, crossings);
                usize passed = 0;
                for (usize i = 0; i < n; ++i) {
                    const double x = (static_cast<double>(c.x) * static_cast<double>(n) + static_cast<double>(i)) * s;
                    while (passed < crossings.size() && crossings[passed] <= x) ++passed;
                    if ((crossings.size() - passed) % 2 == 1) tile[j * n + i].inside = -tile[j * n + i].inside;
                }
            }
        }
    }
    const auto most = static_cast<float>(k_max_terrain_height);
    for (const CellCoord c : *cells) {
        const Tile& tile = tiles.at(c);
        const Terrain::Heights* now = terrain.find(c);
        if (now == nullptr) continue;
        Terrain::Heights shaped = *now;
        bool any = false;
        const auto place = [&](usize k) {
            return std::pair{(static_cast<double>(c.x) * static_cast<double>(n) + static_cast<double>(k % n)) * s,
                             (static_cast<double>(c.z) * static_cast<double>(n) + static_cast<double>(k / n)) * s};
        };
        for (usize k = 0; k < shaped.size(); ++k) {
            const Near& near = tile[k];
            const float height = shaped[k];
            if (!(near.inside > -reach) || std::isnan(height)) continue;
            float to = height;
            if (near.inside >= 0.0f) {
                to = std::min(height, near.level - std::min(bed.depth, static_cast<float>(Shore(bed, s, static_cast<double>(near.half)).under(static_cast<double>(near.inside), static_cast<double>(bed.side)))));
            } else {
                if (near.mouth && !open_mouth) continue;
                const float out = std::max(0.0f, -near.inside - static_cast<float>(flat));
                const float lowest = water.kind == WaterKind::lake ? bank_least(static_cast<double>(near.level), static_cast<double>(near.inside), static_cast<double>(near.half)) :
                                     near.mouth                          ? -most :
                                                                           near.lowest;
                // (Most ground stands no higher than the foot, and asks no more.)
                const float foot = near.level + static_cast<float>(Shore(bed, s, static_cast<double>(near.half)).over(static_cast<double>(-near.inside)));
                float highest = std::max(lowest, foot);
                if (height > highest) {
                    const auto [x, z] = place(k);
                    highest = std::max(highest, foot + static_cast<float>(bank_most(bed, reach, x, z, static_cast<double>(out))));
                }
                if (height <= highest && height >= lowest) continue;
                if (!beside.empty()) {
                    const auto [x, z] = place(k);
                    // (Under other water, a sea only where the ground is under it, the ground is that water's.)
                    const auto there = water_at(beside, x, z);
                    if (there && height < there->level) continue;
                }
                to = std::clamp(height, lowest, highest);
            }
            to = std::clamp(to, -most, most);
            if (to != height) {
                shaped[k] = to;
                any = true;
            }
        }
        if (!any) continue;
        if (Terrain::Heights* heights = terrain.modify(c)) {
            *heights = std::move(shaped);
            changed.push_back(c);
        }
    }
}

} // namespace giant::world
