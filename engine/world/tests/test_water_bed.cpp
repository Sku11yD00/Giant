// Ground and water fitted to each other (world/water_bed.h).
#include "giant/world/water_bed.h"

#include "giant/world/water.h"
#include "giant_test.h"

#include <algorithm>
#include <array>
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
    int leaks = 0, dry = 0, steep = 0, asked = 0, corners = 0;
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
                    // (The corners at a river's source are the ground's: its bed is round there.)
                    if (is_river && g >= here->level && std::hypot(x - w.path[0].x, z - w.path[0].z) < 0.8 * std::max(w.path[0].width, w.path[1].width) + s) {
                        ++corners;
                        continue;
                    }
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
    std::printf("    of %d places under water %d dry, %d leaks, %d cliffs, %d in a source's corners\n", asked, dry, leaks, steep, corners);
    GIANT_CHECK(asked > 8000 && dry == 0 && leaks == 0 && steep == 0 && corners * 100 < asked);
}

GIANT_TEST("water bed: a river cut through a hill has banks that change, a round source and no wall at its end") {
    Terrain t = ground(4, [](double x, double z) { return 30.0 + 8.0 * std::sin(x / 40.0) + 0.05 * z; });
    const auto before = [](double x, double z) { return 30.0 + 8.0 * std::sin(x / 40.0) + 0.05 * z; };
    Water w = river({{-100, 0, 20, 0}, {-40, 0, 20, 0}, {40, 0, 20, 0}, {100, 0, 20, 0}});
    for (RiverPoint& p : w.path) p.level = 18.0f;
    std::vector<CellCoord> changed;
    dig_water_bed(t, w, {}, {}, changed);
    GIANT_CHECK(!changed.empty());
    const double s = t.spacing();
    // How far from the shore the cut reaches, and how steep its foot is, along both banks.
    double nearest = 1e9, farthest = 0.0;
    int gentle = 0, bare = 0, places = 0;
    for (const double side : {-1.0, 1.0}) {
        for (double x = -84; x <= 84; x += s) {
            double out = 2.0;
            while (out < 46.0 && std::abs(height(t, x, side * (10.0 + out)) - before(x, side * (10.0 + out))) > 0.05) out += 0.5;
            // (By the cut's height, as the hill's own waves change its width too.)
            const double cut = before(x, side * (10.0 + out)) - 18.25;
            if (cut > 4.0) {
                const double spread = out - cut / 0.7;
                nearest = std::min(nearest, spread);
                farthest = std::max(farthest, spread);
            }
            const double foot = (height(t, x, side * 18.0) - height(t, x, side * 14.0)) / 4.0;
            ++places;
            if (foot < 0.42) ++gentle;
            if (foot > 0.58) ++bare;
        }
    }
    std::printf("    the cut's edge between %.1f and %.1f m past an even one's; its foot gentle at %d and bare at %d of %d\n", nearest, farthest, gentle, bare, places);
    GIANT_CHECK(farthest - nearest > 3.0);
    GIANT_CHECK(gentle * 6 > places && bare * 12 > places);
    // In a cut 7 m high the bare band is broken: grass (under 24 degrees) from the water to the top in places, bare
    // most of the way in others.
    {
        Terrain low = ground(4, [](double, double) { return 25.25; });
        dig_water_bed(low, w, {}, {}, changed);
        int grassy = 0, banded = 0, asked = 0;
        const double step = low.spacing();
        for (const double side : {-1.0, 1.0}) {
            for (double x = -84; x <= 84; x += step) {
                double steep = 0.0;
                for (double z = 14.0; z < 40.0; z += step) {
                    const double up = (height(low, x, side * (z + step)) - height(low, x, side * z)) / step;
                    const double along = (height(low, x + step, side * z) - height(low, x, side * z)) / step;
                    if (std::hypot(up, along) > 0.445) steep += step;
                }
                ++asked;
                if (steep < 2.0) ++grassy;
                if (steep >= 6.0) ++banded;
            }
        }
        std::printf("    a cut 7 m high: grass all the way up at %d of %d, bare over 6 m or more at %d\n", grassy, asked, banded);
        GIANT_CHECK(grassy * 10 > asked && banded * 10 > asked);
    }
    // Nowhere a wall: at the ends too.
    double steepest = 0.0;
    for (double z = -50; z <= 50; z += s) {
        for (double x = -160; x <= 160; x += s) {
            for (const double d : {std::abs(height(t, x + s, z) - height(t, x, z)), std::abs(height(t, x, z + s) - height(t, x, z))}) steepest = std::max(steepest, d / s);
        }
    }
    std::printf("    at its steepest %.2f m a metre\n", steepest);
    GIANT_CHECK(steepest < 1.45);
    // Its source: open in the middle, closed at the corners.
    GIANT_CHECK(height(t, -97, 0) < 18.0);
    GIANT_CHECK(height(t, -99, 9) > 18.0 && height(t, -99, -9) > 18.0);
}

GIANT_TEST("water bed: a source holds its water at every width, on a dam or in a cutting") {
    const auto level_ground = [](double h) { return ground(4, [h](double, double) { return h; }); };
    for (const float width : {10.0f, 20.0f, 40.0f, 60.0f, 100.0f}) {
        // Raised 4 m over the ground: every place beside its water stands over it, the source's corners too.
        Terrain t = level_ground(10.0);
        Water w = river({{-60, 0, width, 14}, {60, 0, width, 14}});
        std::vector<CellCoord> changed;
        dig_water_bed(t, w, {}, {}, changed);
        const double s = t.spacing();
        int leaks = 0;
        for (double z = -70; z <= 70; z += s) {
            for (double x = -80; x < 40; x += s) {
                if (water_at({&w, 1}, x, z)) continue;
                bool beside = false;
                for (const auto& [dx, dz] : {std::pair{s, 0.0}, {-s, 0.0}, {0.0, s}, {0.0, -s}}) beside = beside || water_at({&w, 1}, x + dx, z + dz).has_value();
                if (beside && height(t, x, z) < 14.0) ++leaks;
            }
        }
        GIANT_CHECK(leaks == 0);
        // Cut 12 m into it: no fin or wall behind the corners.
        t = level_ground(30.0);
        for (RiverPoint& p : w.path) p.level = 18.0f;
        dig_water_bed(t, w, {}, {}, changed);
        double steepest = 0.0;
        for (double z = -110; z <= 110; z += s) {
            for (double x = -120; x <= 40; x += s) {
                steepest = std::max({steepest, std::abs(height(t, x + s, z) - height(t, x, z)) / s, std::abs(height(t, x, z + s) - height(t, x, z)) / s});
            }
        }
        std::printf("    %.0f m wide: at its steepest %.2f m a metre\n", static_cast<double>(width), steepest);
        GIANT_CHECK(steepest < 1.7);
    }
}

GIANT_TEST("water bed: a mouth cuts no bank of higher water, and a river out of a lake begins as wide as it is") {
    // A lake 9 m over the river's end, its shore 8 to 30 m past it.
    for (const double gap : {8.0, 16.0, 30.0}) {
        Terrain t = ground(4, [](double, double) { return 17.0; });
        Water lake;
        lake.name = "lake";
        lake.kind = WaterKind::lake;
        lake.level = 16.0f;
        lake.outline = {{gap, -40}, {80, -40}, {80, 40}, {gap, 40}};
        const Water w = river({{-100, 0, 12, 8}, {0, 0, 12, 7}});
        const std::vector<Water> both{lake, w};
        std::vector<CellCoord> changed;
        dig_water_bed(t, lake, {}, both, changed);
        const Terrain held = t;
        dig_water_bed(t, w, {}, both, changed);
        for (double z = -40; z <= 40; z += 2.0) {
            for (double x = 2; x <= gap; x += 2.0) GIANT_CHECK(height(t, x, z) >= height(held, x, z) - 1e-6);
        }
    }
    // Out of a lake: from its shore on, or from 5 m inside it.
    for (const double start : {0.0, -5.0}) {
        Terrain t = ground(4, [](double, double) { return 5.0; });
        Water lake;
        lake.name = "lake";
        lake.kind = WaterKind::lake;
        lake.level = 4.7f;
        lake.outline = {{-80, -40}, {0, -40}, {0, 40}, {-80, 40}};
        const Water w = river({{start, 0, 20, 4.7f}, {100, 0, 20, 4.5f}});
        const std::vector<Water> both{lake, w};
        std::vector<CellCoord> changed;
        dig_water_bed(t, lake, {}, both, changed);
        dig_water_bed(t, w, {}, both, changed);
        for (double z = -8; z <= 8; z += 2.0) {
            for (double x = -8; x <= 40; x += 2.0) GIANT_CHECK(height(t, x, z) < 4.6);
        }
    }
}

GIANT_TEST("water bed: the shore of a wide river lying aslant is a line, not the stairs of the ground's samples") {
    // On level ground, in a cutting and on a dam: where the ground comes out of the water, looked for across the shore.
    for (const double over : {0.3, 8.0, -3.0}) {
        for (const float width : {10.0f, 18.0f, 24.0f, 60.0f}) {
            const double level = 20.0;
            Terrain t = ground(4, [&](double, double) { return level + over; });
            const double angle = 0.47, cx = std::cos(angle), cz = std::sin(angle);
            const Water w = river({{-110 * cx, -110 * cz, width, 20}, {110 * cx, 110 * cz, width, 20}});
            std::vector<CellCoord> changed;
            dig_water_bed(t, w, {}, {}, changed);
            double most = 0.0, sum = 0.0;
            int places = 0;
            for (const double side : {-1.0, 1.0}) {
                for (double along = -60; along <= 60; along += 0.37) {
                    double out = -3.0;
                    const auto dry = [&](double o) {
                        const double off = side * (0.5 * static_cast<double>(width) + o);
                        return height(t, along * cx - off * cz, along * cz + off * cx) >= level;
                    };
                    while (out < 3.0 && !dry(out)) out += 0.02;
                    most = std::max(most, std::abs(out));
                    sum += out * out;
                    ++places;
                }
            }
            const double mean = std::sqrt(sum / places);
            std::printf("    ground %+.1f m, %.0f m wide: the shore %.2f m off its line, %.2f at most\n", over, static_cast<double>(width), mean, most);
            // (The ground's samples are 2 m apart: 0.35 m off with a step at the shore. On a dam the bed stays as deep as the ground was.)
            if (over > 0.0 && width >= 18.0f) GIANT_CHECK(mean < 0.15 && most < 0.5);
            if (over > 0.0 && width < 18.0f) GIANT_CHECK(mean < 0.25 && most < 0.5); // (five samples across: half of each)
        }
    }
}

GIANT_TEST("water bed: a pond is as deep as asked, meadows stay as they are, and a dam's crest stands over the water") {
    const auto lake = [](double radius, float level) {
        Water w;
        w.name = "lake";
        w.kind = WaterKind::lake;
        w.level = level;
        for (int k = 0; k < 16; ++k) w.outline.push_back({radius * std::cos(k * 0.3927), radius * std::sin(k * 0.3927)});
        return w;
    };
    std::vector<CellCoord> changed;
    WaterBed bed;
    bed.depth = 0.6f;
    for (const double radius : {2.0, 3.0, 4.0, 9.0, 40.0}) {
        // Dug into a meadow: as deep in the middle as before there was a gentle shore, no ground raised round it.
        Terrain t = ground(2, [](double, double) { return 10.0; });
        dig_water_bed(t, lake(radius, 9.7f), bed, {}, changed);
        GIANT_CHECK(height(t, 0, 0) < 9.7 - 0.55);
        for (double x = -60; x <= 60; x += 2.0) {
            for (double z = -60; z <= 60; z += 2.0) GIANT_CHECK(height(t, x, z) <= 10.0 + 1e-6);
        }
    }
    // A lake wide enough for it slopes gently all the way down (no bare ring in ground that is bare from 24 degrees);
    // one that is narrow for its depth is steep and as deep as asked all the same.
    for (const auto& [radius, deep] : {std::pair{18.0, 1.2}, std::pair{60.0, 4.0}, std::pair{7.0, 1.2}, std::pair{9.0, 3.5}}) {
        Terrain t = ground(2, [](double, double) { return 10.0; });
        WaterBed asked;
        asked.depth = static_cast<float>(deep);
        dig_water_bed(t, lake(radius, 9.7f), asked, {}, changed);
        double steepest = 0.0;
        for (double x = 0.0; x + 1.0 < radius; x += 0.5) {
            for (double z = 0.0; std::hypot(x + 1.0, z + 1.0) < radius; z += 0.5) {
                steepest = std::max(steepest, std::hypot(height(t, x + 1.0, z) - height(t, x, z), height(t, x, z + 1.0) - height(t, x, z)));
            }
        }
        std::printf("    a lake of %.0f m, %.1f m deep: %.2f at its steepest, %.2f in the middle\n", radius, deep, steepest, 9.7 - height(t, 0, 0));
        GIANT_CHECK(9.7 - height(t, 0, 0) > deep - 0.05);
        if (deep < 0.25 * radius) GIANT_CHECK(steepest < 0.445); // (24 degrees)
    }
    // Long ones, whose middle is half their width from the shore, and one deeper than the banks' reach.
    for (const auto& [length, width, deep] : {std::array{300.0, 10.0, 1.4}, std::array{300.0, 16.0, 3.0}, std::array{300.0, 20.0, 4.2}, std::array{60.0, 30.0, 5.0}, std::array{240.0, 240.0, 20.0}}) {
        Terrain t = ground(3, [](double, double) { return 10.0; });
        Water w = lake(1.0, 9.7f);
        w.outline = {{-length / 2, -width / 2}, {length / 2, -width / 2}, {length / 2, width / 2}, {-length / 2, width / 2}};
        WaterBed asked;
        asked.depth = static_cast<float>(deep);
        dig_water_bed(t, w, asked, {}, changed);
        std::printf("    a lake of %.0f by %.0f m, %.1f m deep: %.2f in the middle\n", length, width, deep, 9.7 - height(t, 0, 0));
        GIANT_CHECK(9.7 - height(t, 0, 0) > deep - 0.05);
    }
    // Held up 3 m over the ground: all round it, the highest ground on the way out is over the water by most of the rim.
    for (const double radius : {9.0, 40.0}) {
        Terrain t = ground(2, [](double, double) { return 10.0; });
        dig_water_bed(t, lake(radius, 13.0f), {}, {}, changed);
        double lowest = 1e9;
        for (double a = 0.0; a < 6.28; a += 0.01) {
            double crest = -1e9;
            for (double r = radius * 0.95; r < radius + 12.0; r += 0.1) crest = std::max(crest, height(t, r * std::cos(a), r * std::sin(a)));
            lowest = std::min(lowest, crest);
        }
        std::printf("    a dam round a lake of %.0f m: %.2f m over the water at its lowest\n", radius, lowest - 13.0);
        GIANT_CHECK(lowest > 13.12);
    }
    // The corners of a dammed river's source: over its water, not level with it.
    {
        Terrain t = ground(2, [](double, double) { return 8.0; });
        dig_water_bed(t, river({{-60, 0, 24, 10}, {60, 0, 24, 10}}), {}, {}, changed);
        int level = 0;
        for (double x = -59; x < -48; x += 0.25) {
            for (double z = -11; z <= 11; z += 0.25) level += std::abs(height(t, x, z) - 10.0) < 0.01 ? 1 : 0;
        }
        std::printf("    a dammed source: %d places level with the water\n", level);
        GIANT_CHECK(level < 60);
    }
}

GIANT_TEST("water bed: a brook keeps the depth it is usually given, however narrow") {
    std::vector<CellCoord> changed;
    for (const float width : {3.0f, 5.0f, 6.0f, 8.0f}) {
        Terrain t = ground(1, [](double, double) { return 10.3; });
        WaterBed bed;
        bed.depth = 0.7f;
        dig_water_bed(t, river({{-60, 0, width, 10}, {60, 0, width, 10}}), bed, {}, changed);
        double deepest = 0.0;
        for (double z = -4; z <= 4; z += 0.25) deepest = std::max(deepest, 10.0 - height(t, 0, z));
        std::printf("    %.0f m wide: %.2f m deep\n", static_cast<double>(width), deepest);
        GIANT_CHECK(deepest > 0.6);
    }
}
