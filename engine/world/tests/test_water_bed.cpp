// Ground and water fitted to each other (world/water_bed.h).
#include "giant/world/water_bed.h"

#include "giant/world/water.h"
#include "giant_test.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <random>

using namespace giant;
using namespace giant::world;

namespace {

// `tiles` x `tiles` of ground round the origin, its height by `at`.
template <typename F>
Terrain ground(int tiles, F&& at) {
    Terrain t(64.0);
    t.set_samples(32);
    const double s = t.spacing();
    for (int cz = -tiles; cz < tiles; ++cz) {
        for (int cx = -tiles; cx < tiles; ++cx) {
            Terrain::Heights h(32u * 32u);
            for (u32 j = 0; j < 32; ++j) {
                for (u32 i = 0; i < 32; ++i) {
                    h[j * 32u + i] = static_cast<float>(at((cx * 32.0 + i) * s, (cz * 32.0 + j) * s));
                }
            }
            t.set({cx, cz}, std::move(h));
        }
    }
    return t;
}

double height(const Terrain& t, double x, double z) { return t.height_at(x, z).value_or(-1e9); }

Water river(std::vector<RiverPoint> path) {
    Water w;
    w.name = "river";
    w.kind = WaterKind::river;
    w.path = std::move(path);
    return w;
}

} // namespace

GIANT_TEST("water bed: a river laid over a hillside runs down it, never up, under the ground beside it") {
    const Terrain t = ground(4, [](double x, double z) { return 20.0 - 0.1 * x + 0.02 * z; });
    std::vector<RiverPoint> path{{-150, 0, 8, 99}, {-50, 10, 8, 99}, {50, -10, 8, 99}, {150, 0, 8, 99}};
    lay_river(t, path);
    for (usize i = 0; i < path.size(); ++i) {
        GIANT_CHECK(path[i].level < height(t, path[i].x, path[i].z) - 0.29);
        GIANT_CHECK(path[i].level > height(t, path[i].x, path[i].z) - 1.0);
        if (i > 0) GIANT_CHECK(path[i].level < path[i - 1].level);
    }
    // Laid the other way it cuts in rather than climbs.
    std::reverse(path.begin(), path.end());
    lay_river(t, path);
    for (usize i = 1; i < path.size(); ++i) GIANT_CHECK(path[i].level <= path[i - 1].level);
    // A dip between two points is run through at its own height.
    const Terrain dip = ground(4, [](double x, double) { return std::abs(x) < 10.0 ? 2.0 : 10.0; });
    std::vector<RiverPoint> over{{-100, 0, 8, 0}, {100, 0, 8, 0}};
    lay_river(dip, over);
    GIANT_CHECK(over[0].level > 9.0f && over[1].level < 2.0f);
    // No ground: kept.
    std::vector<RiverPoint> away{{5000, 0, 8, 7}, {5100, 0, 8, 9}};
    lay_river(t, away);
    GIANT_CHECK(away[0].level == 7.0f && away[1].level == 7.0f);
}

GIANT_TEST("water bed: one point moved takes its level between its neighbours'") {
    const Terrain t = ground(4, [](double x, double) { return 20.0 - 0.1 * x; });
    std::vector<RiverPoint> path{{-150, 0, 8, 0}, {0, 0, 8, 0}, {150, 0, 8, 0}};
    lay_river(t, path);
    path[1].x = -140.0;
    GIANT_CHECK(std::abs(lay_river_point(t, path, 1) - path[0].level) < 1.5f && lay_river_point(t, path, 1) <= path[0].level);
    path[1].x = 200.0; // past the last: no lower than it
    GIANT_CHECK(lay_river_point(t, path, 1) == path[2].level);
    GIANT_CHECK(lay_river_point(t, path, 7) == 0.0f);
}

GIANT_TEST("water bed: a lake on a slope is dug in, and banked where the ground falls away") {
    Terrain t = ground(3, [](double x, double) { return 10.0 + 0.1 * x; });
    Water lake;
    lake.name = "lake";
    for (int k = 0; k < 16; ++k) lake.outline.push_back({30.0 * std::cos(k * 0.3927), 30.0 * std::sin(k * 0.3927)});
    const auto level = lay_lake(t, lake.outline);
    GIANT_CHECK(level && *level > 6.4f && *level < 7.0f);
    lake.level = 8.0f; // over the low side's ground
    std::vector<CellCoord> changed;
    dig_water_bed(t, lake, {}, {}, changed);
    GIANT_CHECK(!changed.empty());
    GIANT_CHECK(std::abs(height(t, 0, 0) - 6.5) < 0.01);       // 1.5 m deep
    GIANT_CHECK(height(t, -32, 0) >= 8.2 && height(t, 32, 0) >= 8.2); // its banks
    GIANT_CHECK(height(t, -90, 0) < 1.1 && height(t, 90, 0) > 18.9);  // the ground far off as it was
    // Dug again, nothing moves.
    changed.clear();
    dig_water_bed(t, lake, {}, {}, changed);
    GIANT_CHECK(changed.empty());
    GIANT_CHECK(!lay_lake(t, std::vector<WaterPoint>{{5000, 0}, {5010, 0}, {5000, 10}}));
}

GIANT_TEST("water bed: a sea, no ground, a river of one point: nothing; bad numbers are put right; holes stay") {
    Terrain t = ground(2, [](double, double) { return 5.0; });
    std::vector<CellCoord> changed;
    Water sea;
    sea.name = "sea";
    sea.kind = WaterKind::sea;
    sea.level = 9.0f;
    dig_water_bed(t, sea, {}, {}, changed);
    dig_water_bed(t, river({{0, 0, 8, 4}}), {}, {}, changed);
    dig_water_bed(t, river({{9000, 0, 8, 4}, {9100, 0, 8, 4}}), {}, {}, changed);
    Terrain none;
    dig_water_bed(none, river({{0, 0, 8, 4}, {50, 0, 8, 4}}), {}, {}, changed);
    GIANT_CHECK(changed.empty());
    (*t.modify({0, 0}))[0] = std::numeric_limits<float>::quiet_NaN();
    const float bad = std::numeric_limits<float>::quiet_NaN();
    dig_water_bed(t, river({{-50, 0, 8, 4}, {50, 0, 8, 4}}), {bad, bad, bad, bad}, {}, changed);
    GIANT_CHECK(std::isnan((*t.find({0, 0}))[0]));
    usize holes = 0;
    for (const auto& [cell, h] : t.tiles()) {
        for (const float v : h) holes += std::isnan(v) ? 1u : 0u;
    }
    GIANT_CHECK(holes == 1);
    // Too much ground at once is refused before any of it is looked at.
    GIANT_CHECK(!water_bed_cells(t, river({{-4e7, -4e7, 2000, 4}, {4e7, 4e7, 2000, 4}}), {}));
}

GIANT_TEST("water bed: a river's mouth is left open in the lake it runs into, and the lake's shore by the river") {
    Terrain t = ground(3, [](double, double) { return 5.0; });
    Water lake;
    lake.name = "lake";
    lake.level = 4.7f;
    lake.outline = {{0, -30}, {60, -30}, {60, 30}, {0, 30}};
    std::vector<CellCoord> changed;
    dig_water_bed(t, lake, {}, {}, changed);
    const Water brook = river({{-120, 0, 8, 6.0f}, {10, 0, 8, 4.7f}});
    const std::vector<Water> all{lake, brook};
    dig_water_bed(t, brook, {}, all, changed);
    for (double x = -110; x < 50; x += 2.0) GIANT_CHECK(height(t, x, 0) < 4.7); // open water all the way
    GIANT_CHECK(height(t, 6, 12) < 4.7);  // no dam beside the mouth in the lake
    dig_water_bed(t, lake, {}, all, changed);
    for (double x = -110; x < 50; x += 2.0) GIANT_CHECK(height(t, x, 0) < 6.0);
    GIANT_CHECK(height(t, -4, 0) < 4.85); // the lake's bank does not cross the river
}

GIANT_TEST("water bed: 120 random rivers and lakes on random hills hold their water") {
    std::mt19937 rng(11);
    const auto u = [&](double lo, double hi) { return std::uniform_real_distribution<double>(lo, hi)(rng); };
    int leaks = 0, dry = 0, steep = 0, asked = 0;
    for (int round = 0; round < 120; ++round) {
        const double a = u(0.0, 9.0), b = u(0.0, 9.0), lx = u(40, 200), lz = u(40, 200), tilt = u(-0.1, 0.1);
        Terrain t = ground(3, [&](double x, double z) { return tilt * x + a * std::sin(x / lx * 6.28) + b * std::cos(z / lz * 6.28); });
        Water w;
        w.name = "w";
        const bool is_river = round % 2 == 0;
        if (is_river) {
            w.kind = WaterKind::river;
            const int points = 2 + round % 5;
            double turn = u(0, 6.28);
            RiverPoint p{u(-90, 90), u(-90, 90), static_cast<float>(u(1.5, 24.0)), 0.0f};
            for (int k = 0; k < points; ++k) {
                w.path.push_back(p);
                turn += u(-0.7, 0.7);
                p.x += std::cos(turn) * u(20, 60);
                p.z += std::sin(turn) * u(20, 60);
                p.width = static_cast<float>(u(1.5, 24.0));
            }
            lay_river(t, w.path);
        } else {
            const double x = u(-90, 90), z = u(-90, 90), r = u(6, 50);
            for (int k = 0; k < 12; ++k) {
                const double rk = r * u(0.7, 1.2);
                w.outline.push_back({x + rk * std::cos(k * 0.5236), z + rk * std::sin(k * 0.5236)});
            }
            w.level = lay_lake(t, w.outline).value_or(0.0f) + static_cast<float>(u(-1.0, 2.0));
        }
        WaterBed bed;
        bed.depth = static_cast<float>(u(0.3, 6.0));
        std::vector<CellCoord> changed;
        dig_water_bed(t, w, bed, {}, changed);
        for (const auto& [cell, h] : t.tiles()) {
            for (const float v : h) GIANT_CHECK(std::isfinite(v));
        }
        std::vector<CellCoord> again;
        dig_water_bed(t, w, bed, {}, again);
        GIANT_CHECK(again.empty());
        // Every sample under it is under water, and those a step outside its shore stand over it.
        const double s = t.spacing();
        double steepest = 0.0; // (the bank by a place one step up a steep river is that much higher)
        for (usize k = 1; k < w.path.size(); ++k) {
            const RiverPoint& p = w.path[k - 1];
            const RiverPoint& q = w.path[k];
            steepest = std::max(steepest, static_cast<double>(p.level - q.level) / std::hypot(q.x - p.x, q.z - p.z));
        }
        double x0, z0, x1, z1;
        GIANT_CHECK(water_bounds(w, x0, z0, x1, z1));
        const auto from = [&](double v) { return s * std::max(-94.0, std::floor(v / s) - 2.0); };
        for (double z = from(z0); z < std::min(188.0, z1 + 2 * s); z += s) {
            for (double x = from(x0); x < std::min(188.0, x1 + 2 * s); x += s) {
                const auto here = water_at({&w, 1}, x, z);
                const double g = height(t, x, z);
                if (here) {
                    ++asked;
                    if (g >= here->level) ++dry;
                    continue;
                }
                if (is_river) {
                    const RiverPoint& end = w.path.back();
                    if (std::hypot(x - end.x, z - end.z) < 0.5 * end.width + 3.0 * s) continue; // (its mouth is open)
                }
                for (const auto& [dx, dz] : {std::pair{s, 0.0}, {-s, 0.0}, {0.0, s}, {0.0, -s}}) {
                    const auto beside = water_at({&w, 1}, x + dx, z + dz);
                    if (!beside) continue;
                    // (A river narrower than the ground's steps gets a ditch of a step's width.)
                    if (g < beside->level - 0.02 - s * steepest && !(is_river && beside->width < 1.5 * s)) {
                        if (++leaks < 6) std::printf("      leak %d: %.2f under at (%.0f, %.0f), width %.1f of %zu points\n", round, beside->level - g, x, z, beside->width, w.path.size());
                    }
                    if (g > beside->level + 0.25 + 0.7 * s + 1.0) ++steep;
                }
            }
        }
    }
    std::printf("    of %d places under water %d dry, %d leaks, %d cliffs\n", asked, dry, leaks, steep);
    GIANT_CHECK(asked > 8000 && dry == 0 && leaks == 0 && steep == 0);
}
