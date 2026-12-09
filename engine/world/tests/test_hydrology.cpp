// Where water goes on the ground (world/hydrology.h): basins and where they
// spill, how full a basin is at each level, still pools, the flow down the
// land, the river's reaches and a change in flow moving down them.
#include "giant/world/hydrology.h"
#include "giant/world/water.h"

#include "giant_test.h"

#include <cmath>
#include <limits>

using namespace giant;
using namespace giant::world;

namespace {

HydroGrid flat(u32 w, u32 h, float height) {
    HydroGrid g;
    g.width = w;
    g.height = h;
    g.heights.assign(g.size(), height);
    return g;
}

// A 9 x 9 grid: a pit 5 x 5 at height 0 inside a wall at 10, with a notch
// in the wall at (4, 1) 5 high, and a moat at 0 round the outside.
HydroGrid walled_pit() {
    HydroGrid g = flat(9, 9, 0.0f);
    for (u32 j = 1; j < 8; ++j) {
        for (u32 i = 1; i < 8; ++i) {
            const bool wall = i == 1 || i == 7 || j == 1 || j == 7;
            g.heights[g.index(i, j)] = wall ? 10.0f : 0.0f;
        }
    }
    g.heights[g.index(4, 1)] = 5.0f;
    return g;
}

// Follows a sample's water down; how many steps it takes to leave (or
// -1 if it never does within the grid's size).
i64 steps_to_leave(const Drainage& d, usize s) {
    for (i64 n = 0; n <= static_cast<i64>(d.flows_to.size()); ++n) {
        if (d.flows_to[s] == k_drains_off) {
            return n;
        }
        s = static_cast<usize>(d.flows_to[s]);
    }
    return -1;
}

// A valley falling towards x = 0, its sides rising from its middle row:
// streams from either side meet in the middle and run off at x = 0.
HydroGrid valley(u32 w, u32 h) {
    HydroGrid g = flat(w, h, 0.0f);
    const i64 mid = h / 2;
    for (u32 j = 0; j < h; ++j) {
        for (u32 i = 0; i < w; ++i) {
            g.heights[g.index(i, j)] =
                static_cast<float>(i) + 2.0f * static_cast<float>(std::llabs(j - mid));
        }
    }
    return g;
}

} // namespace

GIANT_TEST("hydrology: every sample's water leaves the grid; pits fill to their spill") {
    const HydroGrid g = walled_pit();
    const Drainage d = drain(g);
    GIANT_CHECK(d.order.size() == g.size());
    for (usize s = 0; s < g.size(); ++s) {
        GIANT_CHECK(steps_to_leave(d, s) >= 0);
        GIANT_CHECK(d.filled[s] >= g.heights[s]);
        if (d.flows_to[s] != k_drains_off) {
            GIANT_CHECK(d.filled[static_cast<usize>(d.flows_to[s])] <= d.filled[s]);
        }
    }
    // The pit is filled to the notch exactly, and drains out over it.
    GIANT_CHECK(d.filled[g.index(4, 4)] == 5.0f);
    usize s = g.index(4, 4);
    bool over_notch = false;
    while (d.flows_to[s] != k_drains_off) {
        s = static_cast<usize>(d.flows_to[s]);
        over_notch = over_notch || s == g.index(4, 1);
    }
    GIANT_CHECK(over_notch);
    // The same heights drain the same way.
    const Drainage again = drain(g);
    GIANT_CHECK(again.flows_to == d.flows_to && again.order == d.order);
}

GIANT_TEST("hydrology: a basin holds water up to its notch, then spills over it") {
    const HydroGrid g = walled_pit();
    const auto curve = basin_curve(g, g.index(4, 4));
    GIANT_CHECK(curve.has_value());
    // The moat past the notch (the first of its three samples there).
    GIANT_CHECK(curve->spill == static_cast<i32>(g.index(3, 0)));
    GIANT_CHECK_NEAR(curve->spill_level(), 5.0f, 1e-6f);
    GIANT_CHECK_NEAR(curve->capacity(), 25.0 * 5.0, 1e-9); // 25 square metres, 5 deep
    GIANT_CHECK_NEAR(level_for_volume(*curve, 62.5), 2.5f, 1e-5f);
    GIANT_CHECK_NEAR(volume_at_level(*curve, 2.5f), 62.5, 1e-6);
    GIANT_CHECK_NEAR(level_for_volume(*curve, 0.0), 0.0f, 1e-6f);
    GIANT_CHECK_NEAR(level_for_volume(*curve, 1e6), 5.0f, 1e-6f); // past capacity: at the spill
    GIANT_CHECK_NEAR(volume_at_level(*curve, 50.0f), curve->capacity(), 1e-9);
    // Twice the spacing: four times the area and the volume.
    HydroGrid coarse = g;
    coarse.spacing = 2.0;
    GIANT_CHECK_NEAR(basin_curve(coarse, g.index(4, 4))->capacity(), 4.0 * 125.0, 1e-9);
}

GIANT_TEST("hydrology: a seed on a slope or at the edge holds nothing; no ground, no basin") {
    const HydroGrid v = valley(16, 9);
    const auto slope = basin_curve(v, v.index(8, 2));
    GIANT_CHECK(slope && slope->capacity() == 0.0 && slope->levels.size() == 1);
    GIANT_CHECK(slope->spill != k_drains_off);
    const auto edge = basin_curve(v, v.index(0, 4));
    GIANT_CHECK(edge && edge->capacity() == 0.0 && edge->spill == k_drains_off);
    HydroGrid holed = walled_pit();
    holed.heights[holed.index(4, 4)] = std::numeric_limits<float>::quiet_NaN();
    GIANT_CHECK(!basin_curve(holed, holed.index(4, 4)));
}

GIANT_TEST("hydrology: a pit beside ground that is not there runs out through it") {
    HydroGrid g = walled_pit();
    g.heights[g.index(6, 1)] = std::numeric_limits<float>::quiet_NaN(); // a hole in the wall
    const auto curve = basin_curve(g, g.index(4, 4));
    GIANT_CHECK(curve && curve->spill == k_drains_off && curve->capacity() == 0.0);
    const Drainage d = drain(g);
    GIANT_CHECK(steps_to_leave(d, g.index(4, 4)) >= 0);
    GIANT_CHECK(d.filled[g.index(4, 4)] < 1e-3f); // nothing to fill: it runs out level
}

GIANT_TEST("hydrology: a pool covers the ground under its level joined to its seed, flat") {
    const HydroGrid g = walled_pit();
    std::vector<float> depth;
    const Pool pools[] = {{g.index(4, 4), 3.0f}};
    pool_depths(g, pools, depth);
    usize wet = 0;
    for (usize s = 0; s < g.size(); ++s) {
        if (depth[s] > 0.0f) {
            ++wet;
            GIANT_CHECK_NEAR(depth[s] + g.heights[s], 3.0f, 1e-6f);
        }
    }
    GIANT_CHECK(wet == 25); // not the moat outside, though it is lower
    // A dry seed or one over no ground: nothing.
    std::vector<float> none;
    const Pool dry[] = {{g.index(1, 1), 3.0f}, {g.size() + 5, 3.0f}};
    pool_depths(g, dry, none);
    for (const float d : none) {
        GIANT_CHECK(d == 0.0f);
    }
}

GIANT_TEST("hydrology: flow adds up down the land and all of it leaves") {
    const HydroGrid g = valley(24, 15);
    const Drainage d = drain(g);
    const WaterSource sources[] = {{g.index(22, 3), 5.0}, {g.index(22, 11), 5.0}};
    const std::vector<double> q = route_flow(g, d, sources);
    double leaving = 0.0;
    for (usize s = 0; s < g.size(); ++s) {
        if (d.flows_to[s] == k_drains_off) {
            leaving += q[s];
        }
    }
    GIANT_CHECK_NEAR(leaving, 10.0, 1e-9);
    GIANT_CHECK_NEAR(q[g.index(0, 7)], 10.0, 1e-9); // both streams leave by the valley's floor
}

GIANT_TEST("hydrology: two streams make three reaches, the joined one carrying both") {
    const HydroGrid g = valley(24, 15);
    const Drainage d = drain(g);
    const WaterSource sources[] = {{g.index(22, 3), 5.0}, {g.index(22, 11), 4.0}};
    const std::vector<double> q = route_flow(g, d, sources);
    const RiverNetwork river = river_network(g, d, q, 1.0);
    GIANT_CHECK(river.size() == 3);
    usize last = river.size();
    for (usize r = 0; r < river.size(); ++r) {
        if (river.reaches()[r].next == k_drains_off) {
            last = r;
        }
    }
    GIANT_CHECK(last < river.size());
    const Reach& main = river.reaches()[last];
    GIANT_CHECK_NEAR(main.base_flow, 9.0, 1e-9);
    GIANT_CHECK_NEAR(main.width, river_width(9.0), 1e-12);
    GIANT_CHECK(main.length > 0.0 && main.drop > 0.0);
    for (usize r = 0; r < river.size(); ++r) {
        if (r != last) {
            GIANT_CHECK(river.reaches()[r].next == static_cast<i32>(last));
            GIANT_CHECK(river.reaches()[r].drop > 0.0);
        }
        GIANT_CHECK_NEAR(river.flow(r), river.reaches()[r].base_flow, 1e-12);
    }
    // Settled, stepping changes nothing.
    RiverNetwork settled = river;
    for (int k = 0; k < 600; ++k) {
        settled.step(1.0);
    }
    for (usize r = 0; r < river.size(); ++r) {
        GIANT_CHECK_NEAR(settled.flow(r), river.flow(r), 1e-9);
    }
}

GIANT_TEST("hydrology: a river cut off upstream dries from the top down, then fills again") {
    // A chain of four reaches, 500 m each, 30 m^3/s from the top.
    std::vector<Reach> reaches(4);
    for (usize r = 0; r < reaches.size(); ++r) {
        reaches[r].length = 500.0;
        reaches[r].drop = 1.0;
        reaches[r].base_flow = 30.0;
        reaches[r].width = river_width(30.0);
        reaches[r].next = r + 1 < reaches.size() ? static_cast<i32>(r + 1) : k_drains_off;
    }
    RiverNetwork river(reaches);
    river.hold_inflow(0, 0.0); // a crater takes it all
    river.step(60.0);
    GIANT_CHECK(river.flow(0) < 30.0);
    GIANT_CHECK(river.flow(3) > river.flow(0)); // the bottom has not felt it yet as much
    for (int k = 0; k < 480; ++k) {
        river.step(30.0); // four hours: the last trickle drains slowly, as a real river's does
    }
    for (usize r = 0; r < river.size(); ++r) {
        GIANT_CHECK(river.flow(r) < 0.5);
        GIANT_CHECK(river.depth(r) < manning_depth(30.0, reaches[r].width, 1.0 / 500.0) * 0.2);
    }
    river.release_inflow(0); // it spills again
    river.step(30.0);
    GIANT_CHECK(river.flow(0) > river.flow(3));
    for (int k = 0; k < 240; ++k) {
        river.step(30.0);
    }
    for (usize r = 0; r < river.size(); ++r) {
        GIANT_CHECK_NEAR(river.flow(r), 30.0, 0.05);
    }
}

GIANT_TEST("hydrology: Manning's depth and a river's width") {
    // Q = w d^(5/3) sqrt(S) / n, solved for d.
    const double d = manning_depth(50.0, 20.0, 0.001, 0.035);
    GIANT_CHECK_NEAR(20.0 * std::pow(d, 5.0 / 3.0) * std::sqrt(0.001) / 0.035, 50.0, 1e-9);
    GIANT_CHECK(manning_depth(100.0, 20.0, 0.001) > d);
    GIANT_CHECK(manning_depth(0.0, 20.0, 0.001) == 0.0);
    GIANT_CHECK(manning_depth(10.0, 5.0, 0.0) ==
                manning_depth(10.0, 5.0, 1e-4)); // level still moves
    GIANT_CHECK_NEAR(river_width(100.0), 30.0, 1e-12);
    GIANT_CHECK(river_width(0.0) == 1.0);
}

GIANT_TEST("hydrology: a grid copies the terrain's tiles; a missing tile has no ground") {
    Terrain t;
    GIANT_CHECK(t.set_samples(8));
    Terrain::Heights a(64);
    for (usize k = 0; k < a.size(); ++k) {
        a[k] = static_cast<float>(k);
    }
    t.set({2, 3}, a);
    const HydroGrid g = hydro_grid(t, {2, 3}, {3, 3}); // (3, 3) missing
    GIANT_CHECK(g.width == 16 && g.height == 8);
    GIANT_CHECK_NEAR(g.spacing, 8.0, 1e-12);
    GIANT_CHECK_NEAR(g.origin_x, 128.0, 1e-12);
    GIANT_CHECK_NEAR(g.origin_z, 192.0, 1e-12);
    GIANT_CHECK(g.heights[g.index(5, 6)] == a[6 * 8 + 5]);
    GIANT_CHECK(std::isnan(g.heights[g.index(9, 2)]));
    GIANT_CHECK(g.sample_at(128.0 + 5 * 8.0 + 3.0, 192.0 + 6 * 8.0 - 3.0) == g.index(5, 6));
    GIANT_CHECK(!g.sample_at(100.0, 192.0));
}

GIANT_TEST(
    "hydrology: a high flat drains every sample with no rise; a full lake stands at its spill") {
    // Review: an epsilon tilt in floats rose 25 cm over a flat at 9000 m.
    const HydroGrid g = flat(64, 64, 9000.0f);
    const Drainage d = drain(g);
    for (usize s = 0; s < g.size(); ++s) {
        GIANT_CHECK(d.filled[s] == 9000.0f);
        GIANT_CHECK(steps_to_leave(d, s) >= 0);
    }
    HydroGrid lake = flat(64, 64, 8990.0f);
    for (u32 i = 0; i < 64; ++i) {
        for (const u32 j : {0u, 63u}) {
            lake.heights[lake.index(i, j)] = 9000.0f;
            lake.heights[lake.index(j, i)] = 9000.0f;
        }
    }
    lake.heights[lake.index(0, 30)] = 8999.0f; // the outlet
    const Drainage ld = drain(lake);
    GIANT_CHECK(ld.filled[lake.index(32, 32)] == 8999.0f);
    GIANT_CHECK(steps_to_leave(ld, lake.index(40, 40)) >= 0);
    GIANT_CHECK(basin_curve(lake, lake.index(32, 32))->spill_level() == 8999.0f);
}

GIANT_TEST("hydrology: a river coming in at the grid's edge runs down into it") {
    // Review: an edge sample always drained off, so a source there was lost.
    const HydroGrid g = valley(24, 15);
    const Drainage d = drain(g);
    GIANT_CHECK(d.flows_to[g.index(23, 7)] != k_drains_off); // the high edge runs inland
    GIANT_CHECK(d.flows_to[g.index(0, 7)] == k_drains_off);  // the low edge leaves
    const WaterSource in[] = {{g.index(23, 7), 5.0}};
    const std::vector<double> q = route_flow(g, d, in);
    GIANT_CHECK_NEAR(q[g.index(0, 7)], 5.0, 1e-9);
    const RiverNetwork river = river_network(g, d, q, 1.0);
    GIANT_CHECK(river.size() == 1 && river.reaches()[0].samples.size() == 24);
}

GIANT_TEST("hydrology: a source with no ground, no flow or a bad sample adds nothing") {
    HydroGrid g = valley(24, 15);
    g.heights[g.index(10, 3)] = std::numeric_limits<float>::quiet_NaN();
    const Drainage d = drain(g);
    const WaterSource sources[] = {{g.index(10, 3), 5.0},
                                   {g.index(12, 3), -5.0},
                                   {g.size(), 5.0},
                                   {g.index(12, 4), std::numeric_limits<double>::infinity()}};
    for (const double q : route_flow(g, d, sources)) {
        GIANT_CHECK(q == 0.0);
    }
}

GIANT_TEST("hydrology: a basin with steps in its floor fills by each step's area") {
    HydroGrid g = walled_pit();
    for (u32 j = 2; j < 7; ++j) {
        for (u32 i = 2; i < 7; ++i) {
            g.heights[g.index(i, j)] = i < 4 ? 0.0f : (i == 4 ? 1.0f : 2.0f); // 10, 5 and 10 m^2
        }
    }
    const auto curve = basin_curve(g, g.index(2, 4));
    GIANT_CHECK(curve && curve->levels.size() == 4); // 0, 1, 2, then the notch at 5
    GIANT_CHECK_NEAR(volume_at_level(*curve, 1.0f), 10.0, 1e-9);
    GIANT_CHECK_NEAR(volume_at_level(*curve, 2.0f), 10.0 + 15.0, 1e-9);
    GIANT_CHECK_NEAR(volume_at_level(*curve, 1.5f), 10.0 + 7.5, 1e-9);
    GIANT_CHECK_NEAR(curve->capacity(), 25.0 + 25.0 * 3.0, 1e-9);
    for (const double v : {3.0, 10.0, 17.5, 40.0, 99.0}) {
        GIANT_CHECK_NEAR(volume_at_level(*curve, level_for_volume(*curve, v)), v, 1e-4);
    }
}

GIANT_TEST("hydrology: overlapping pools keep the deeper; a reused buffer is set afresh") {
    const HydroGrid g = walled_pit();
    std::vector<float> depth(g.size(), 7.0f); // left over from before
    const Pool pools[] = {{g.index(4, 4), 2.0f}, {g.index(3, 3), 3.0f}, {g.index(5, 5), 1.0f}};
    pool_depths(g, pools, depth);
    GIANT_CHECK(depth[g.index(4, 4)] == 3.0f);
    GIANT_CHECK(depth[g.index(0, 0)] == 0.0f);
    const Pool one[] = {{g.index(4, 4), 1.0f}};
    pool_depths(g, one, depth);
    GIANT_CHECK(depth[g.index(4, 4)] == 1.0f);
}

GIANT_TEST("hydrology: a flood wave takes about a reach's length over its speed to pass") {
    Reach reach;
    reach.length = 1000.0;
    reach.drop = 1.0;
    reach.base_flow = 20.0;
    reach.width = river_width(20.0);
    RiverNetwork river({reach});
    const double d = manning_depth(20.0, reach.width, reach.slope());
    const double travel = reach.length / ((5.0 / 3.0) * 20.0 / (reach.width * d));
    river.hold_inflow(0, 40.0); // a surge: the step's speed is the incoming water's
    const double d40 = manning_depth(40.0, reach.width, reach.slope());
    const double travel40 = reach.length / ((5.0 / 3.0) * 40.0 / (reach.width * d40));
    river.step(travel40);
    // A linear reservoir passes 1 - 1/e of a change in its delay.
    GIANT_CHECK_NEAR(river.flow(0), 20.0 + 20.0 * (1.0 - std::exp(-1.0)), 0.5);
    GIANT_CHECK(travel40 < travel); // more water, faster wave
    river.step(0.0);
    river.step(-5.0); // nothing
    GIANT_CHECK_NEAR(river.flow(0), 20.0 + 20.0 * (1.0 - std::exp(-1.0)), 0.5);
}

GIANT_TEST("hydrology: holding a reach below a fork takes what both bring") {
    // Review: a hold replaced only the reach's own inflow, not what came from above.
    const HydroGrid g = valley(24, 15);
    const Drainage d = drain(g);
    const WaterSource sources[] = {{g.index(22, 3), 5.0}, {g.index(22, 11), 4.0}};
    const std::vector<double> q = route_flow(g, d, sources);
    RiverNetwork river = river_network(g, d, q, 1.0);
    usize main = 0;
    for (usize r = 0; r < river.size(); ++r) {
        if (river.reaches()[r].next == k_drains_off) {
            main = r;
        }
    }
    river.hold_inflow(main, 0.0);
    for (int k = 0; k < 2000; ++k) {
        river.step(10.0);
    }
    GIANT_CHECK(river.flow(main) < 0.05);
    for (usize r = 0; r < river.size(); ++r) {
        if (r != main) {
            GIANT_CHECK_NEAR(river.flow(r), river.reaches()[r].base_flow,
                             1e-6); // above it, untouched
        }
    }
    river.release_inflow(main);
    for (int k = 0; k < 2000; ++k) {
        river.step(10.0);
    }
    GIANT_CHECK_NEAR(river.flow(main), 9.0, 0.01);
}

GIANT_TEST("hydrology: a grid over cells below zero sits where they are") {
    Terrain t;
    GIANT_CHECK(t.set_samples(8));
    Terrain::Heights a(64, 3.0f);
    t.set({-2, -1}, a);
    const HydroGrid g = hydro_grid(t, {-2, -1}, {-2, -1});
    GIANT_CHECK_NEAR(g.origin_x, -128.0, 1e-12);
    GIANT_CHECK_NEAR(g.origin_z, -64.0, 1e-12);
    GIANT_CHECK(g.sample_at(-128.0 + 7.0 * 8.0 + 3.9, -64.0) == g.index(7, 0));
    GIANT_CHECK(!g.sample_at(-128.0 + 7.0 * 8.0 + 4.1, -64.0)); // past the last sample's half
    GIANT_CHECK(!g.sample_at(std::numeric_limits<double>::quiet_NaN(), -64.0));
}

namespace {

double ring_area(const std::vector<WaterPoint>& ring) {
    double a = 0.0;
    for (usize k = 0; k < ring.size(); ++k) {
        const WaterPoint& p = ring[k];
        const WaterPoint& q = ring[(k + 1) % ring.size()];
        a += p.x * q.z - q.x * p.z;
    }
    return 0.5 * a;
}

} // namespace

GIANT_TEST(
    "hydrology: a filled basin's shore is the edge of the squares under water, anticlockwise") {
    const HydroGrid g = walled_pit();
    const auto shore = basin_outline(g, {g.index(4, 4), 3.0f}, 0.0);
    GIANT_CHECK(shore.size() == 4);
    GIANT_CHECK_NEAR(ring_area(shore), 25.0, 1e-9); // positive: anticlockwise
    for (const WaterPoint& p : shore) {
        GIANT_CHECK((p.x == 1.5 || p.x == 6.5) && (p.z == 1.5 || p.z == 6.5));
    }
    // An island stays in (water is only drawn over lower ground).
    HydroGrid island = g;
    island.heights[island.index(4, 4)] = 10.0f;
    GIANT_CHECK_NEAR(ring_area(basin_outline(island, {island.index(3, 3), 3.0f}, 0.0)), 25.0, 1e-9);
    // Dry, or no ground: none.
    GIANT_CHECK(basin_outline(g, {g.index(1, 1), 3.0f}, 0.0).empty());
    GIANT_CHECK(basin_outline(g, {g.size(), 3.0f}, 0.0).empty());
}

GIANT_TEST("hydrology: squares under water meeting at a corner are one shore") {
    HydroGrid g = flat(6, 6, 10.0f);
    g.heights[g.index(1, 1)] = 0.0f;
    g.heights[g.index(2, 2)] = 0.0f;
    g.heights[g.index(3, 1)] = 0.0f;
    // Review: the shore passed the touching corners twice at the same point,
    // which the editor refuses to draw as crossing itself.
    for (const double tolerance : {0.0, 0.5}) {
        const auto shore = basin_outline(g, {g.index(1, 1), 1.0f}, tolerance);
        GIANT_CHECK(tolerance > 0.0 ? ring_area(shore) > 1.0
                                    : std::abs(ring_area(shore) - 3.0) < 0.01);
        GIANT_CHECK(!shore_crosses_itself(shore));
    }
    GIANT_CHECK(pool_extent(g, {g.index(1, 1), 1.0f}).size() == 3);
    GIANT_CHECK(pool_extent(g, {g.index(0, 0), 1.0f}).empty());
}

GIANT_TEST(
    "hydrology: shores of rough basins never cross themselves, however few points they may hold") {
    // Review: 165 of 200 noisy basins gave shores the editor would not draw.
    u32 hash = 12345;
    const auto noise = [&] {
        hash = hash * 1664525u + 1013904223u;
        return static_cast<float>(hash >> 8) / static_cast<float>(1u << 24) - 0.5f;
    };
    for (int trial = 0; trial < 60; ++trial) {
        HydroGrid g = flat(48, 48, 0.0f);
        const float rough = trial % 2 == 0 ? 1.0f : 4.0f;
        for (u32 j = 0; j < 48; ++j) {
            for (u32 i = 0; i < 48; ++i) {
                const double r =
                    std::hypot(static_cast<double>(i) - 24.0, static_cast<double>(j) - 24.0);
                g.heights[g.index(i, j)] = static_cast<float>(0.4 * r) + rough * noise();
            }
        }
        g.heights[g.index(24, 24)] = -5.0f;
        const Pool pool{g.index(24, 24), 5.0f};
        for (const usize most : {usize{k_max_water_points}, usize{12}, usize{3}}) {
            const auto shore = basin_outline(g, pool, 0.5, most);
            GIANT_CHECK(shore.size() <= most);
            if (!shore.empty()) {
                GIANT_CHECK(shore.size() >= 3 && !shore_crosses_itself(shore) &&
                            ring_area(shore) > 0.0);
            }
        }
        GIANT_CHECK(basin_outline(g, pool, 0.5).size() >= 3); // with room, always a shore
    }
}

GIANT_TEST("hydrology: a round lake's shore is cut down to the points it may hold") {
    HydroGrid g = flat(80, 80, 10.0f);
    for (u32 j = 0; j < 80; ++j) {
        for (u32 i = 0; i < 80; ++i) {
            const double r =
                std::hypot(static_cast<double>(i) - 40.0, static_cast<double>(j) - 40.0);
            g.heights[g.index(i, j)] = static_cast<float>(r < 30.0 ? 0.1 * r : 10.0);
        }
    }
    const Pool pool{g.index(40, 40), 2.5f}; // under 2.5: r < 25
    const auto fine = basin_outline(g, pool, 0.5);
    const auto coarse = basin_outline(g, pool, 0.5, 16);
    GIANT_CHECK(coarse.size() >= 3 && coarse.size() <= 16 && fine.size() > 16);
    const double circle = 3.14159265358979 * 25.0 * 25.0;
    GIANT_CHECK(std::abs(ring_area(fine) - circle) < 0.05 * circle);
    GIANT_CHECK(std::abs(ring_area(coarse) - circle) < 0.15 * circle);
    Water lake;
    lake.name = "round";
    lake.level = pool.level;
    lake.outline = fine;
    GIANT_CHECK(!check_water(lake));
    GIANT_CHECK(water_at(std::span<const Water>(&lake, 1), 40.0, 40.0).has_value());
}

GIANT_TEST("hydrology: a reach becomes a river's path that joins the one below") {
    const HydroGrid g = valley(48, 31);
    const Drainage d = drain(g);
    const WaterSource sources[] = {{g.index(46, 5), 5.0}, {g.index(46, 25), 4.0}};
    const std::vector<double> q = route_flow(g, d, sources);
    const RiverNetwork river = river_network(g, d, q, 1.0);
    GIANT_CHECK(river.size() == 3);
    for (usize r = 0; r < river.size(); ++r) {
        const auto path = river_path(g, d, river, r, 6.0);
        GIANT_CHECK(path.size() >= 2);
        for (usize k = 1; k < path.size(); ++k) {
            GIANT_CHECK(path[k].x != path[k - 1].x || path[k].z != path[k - 1].z);
            GIANT_CHECK(path[k].level <= path[k - 1].level + 1e-4f); // downhill
            GIANT_CHECK(std::hypot(path[k].x - path[k - 1].x, path[k].z - path[k - 1].z) <
                        6.0 * 1.6 + 1.5);
        }
        const Reach& reach = river.reaches()[r];
        GIANT_CHECK_NEAR(path.front().width, reach.width, 1e-5);
        GIANT_CHECK_NEAR(path.front().level, d.filled[reach.samples.front()] + river.depth(r),
                         1e-4);
        if (reach.next != k_drains_off) {
            const auto below = river_path(g, d, river, static_cast<usize>(reach.next), 6.0);
            GIANT_CHECK(path.back().x == below.front().x && path.back().z == below.front().z);
        }
        Water w;
        w.name = "r";
        w.kind = WaterKind::river;
        w.path = path;
        GIANT_CHECK(!check_water(w));
    }
}

GIANT_TEST("hydrology: a river across a full basin runs at the basin's level") {
    const HydroGrid g = walled_pit();
    const Drainage d = drain(g);
    const WaterSource in[] = {{g.index(4, 6), 2.0}};
    const std::vector<double> q = route_flow(g, d, in);
    const RiverNetwork river = river_network(g, d, q, 1.0);
    GIANT_CHECK(river.size() == 1);
    const auto path = river_path(g, d, river, 0, 1.0);
    GIANT_CHECK(path.size() >= 2 && path.front().level >= 5.0f); // the pit, full to its notch
}
