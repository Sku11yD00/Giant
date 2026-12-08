// Where water goes on the ground (world/hydrology.h): basins and where they
// spill, how full a basin is at each level, still pools, the flow down the
// land, the river's reaches and a change in flow moving down them.
#include "giant/world/hydrology.h"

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
            GIANT_CHECK(d.filled[static_cast<usize>(d.flows_to[s])] < d.filled[s]);
        }
    }
    // The pit is filled to the notch, a hair over it, and drains out over it.
    GIANT_CHECK_NEAR(d.filled[g.index(4, 4)], 5.0f, 1e-3f);
    GIANT_CHECK(d.filled[g.index(4, 4)] > 5.0f);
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
