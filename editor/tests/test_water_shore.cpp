// The shore map (water_shore.h): the level of the water near each place round the camera.
#include "../src/water_shore.h"

#include "giant_test.h"

#include "giant/world/water.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <vector>

using namespace giant;
using namespace giant::editor;

namespace {
world::Water lake_at(double x0, double z0, double x1, double z1, float level) {
    world::Water w;
    w.name = "lake";
    w.kind = world::WaterKind::lake;
    w.level = level;
    w.outline = {{x0, z0}, {x1, z0}, {x1, z1}, {x0, z1}};
    return w;
}
const double none = static_cast<double>(WaterShore::k_none);
} // namespace

GIANT_TEST("water shore: the map holds a lake's level over it and a few cells up its banks, none farther") {
    std::vector<world::Water> water{lake_at(10.0, 10.0, 40.0, 30.0, 105.25f)};
    WaterShore s;
    GIANT_CHECK(s.levels().empty() && s.version() == 0 && !s.any());
    s.build_now(water, 1, DVec3{20.0, 110.0, 20.0});
    GIANT_CHECK(s.levels().size() == static_cast<usize>(WaterShore::k_cells) * WaterShore::k_cells && s.version() == 1 && s.any());
    // (Its corner on the 32 m grid, the camera within the middle of it.)
    GIANT_CHECK(std::fmod(s.origin_x(), 32.0) == 0.0 && std::fmod(s.origin_z(), 32.0) == 0.0);
    GIANT_CHECK(s.origin_x() <= 20.0 - 96.0 && s.origin_x() + 256.0 >= 20.0 + 96.0);
    GIANT_CHECK(std::fabs(s.level_near(25.0, 20.0) - 105.25) < 1e-4);
    // Up the banks: within 3 cells of the water, on every side and at the corners.
    GIANT_CHECK(std::fabs(s.level_near(7.5, 20.0) - 105.25) < 1e-4 && std::fabs(s.level_near(42.5, 20.0) - 105.25) < 1e-4);
    GIANT_CHECK(std::fabs(s.level_near(25.0, 7.5) - 105.25) < 1e-4 && std::fabs(s.level_near(25.0, 32.5) - 105.25) < 1e-4);
    GIANT_CHECK(std::fabs(s.level_near(8.5, 8.5) - 105.25) < 1e-4);
    // Each cell knows how far from the water it is: 0 under it, 1 to 3 up the bank, 4 none.
    GIANT_CHECK(s.ring_near(25.0, 20.0) == 0 && s.ring_near(9.5, 20.0) == 1 && s.ring_near(8.5, 20.0) == 2 && s.ring_near(7.5, 20.0) == 3);
    GIANT_CHECK(s.ring_near(8.5, 8.5) == 2 && s.ring_near(5.5, 20.0) == 4 && s.ring_near(1.0e6, 0.0) == 4);
    for (const float cell : s.levels()) {
        GIANT_CHECK(cell == WaterShore::k_none || (WaterShore::ring_of(cell) <= 3 && std::fabs(WaterShore::level_of(cell) - (105.25f - 64.0f)) < 1e-3f));
    }
    // Farther: none; outside the map: none.
    GIANT_CHECK(s.level_near(5.5, 20.0) == none && s.level_near(25.0, 35.5) == none);
    GIANT_CHECK(s.level_near(1.0e6, 0.0) == none && s.level_near(std::numeric_limits<double>::quiet_NaN(), 0.0) == none);
}

GIANT_TEST("water shore: a river's level follows it down; of two waters at a place the higher; hidden water and none leave no map to read") {
    world::Water r;
    r.name = "river";
    r.kind = world::WaterKind::river;
    r.flow = 2.0f;
    r.path = {{-60.0, 0.0, 6.0f, 110.0f}, {60.0, 0.0, 6.0f, 104.0f}};
    std::vector<world::Water> water{r, lake_at(20.0, -20.0, 50.0, 20.0, 103.0f)};
    WaterShore s;
    s.build_now(water, 1, DVec3{0.0, 100.0, 0.0});
    // (Down the river: 0.05 m a metre; a cell's level is its middle's.)
    GIANT_CHECK(std::fabs(s.level_near(-30.5, 0.5) - (110.0 - 0.05 * 29.5)) < 1e-3);
    // (Its bank: the level of the water nearest it, never the level 3 cells upstream.)
    GIANT_CHECK(std::fabs(s.level_near(0.5, 5.5) - (110.0 - 0.05 * 60.5)) < 2e-3 && s.ring_near(0.5, 5.5) == 3);
    GIANT_CHECK(s.level_near(0.5, 8.5) == none);
    // Where the river runs over the lake: the river's, the higher. In the lake clear of it: the lake's.
    GIANT_CHECK(s.level_near(40.5, 0.5) > 104.5 && std::fabs(s.level_near(40.5, 15.5) - 103.0) < 1e-4);

    water[0].visible = false;
    water[1].visible = false;
    s.build_now(water, 2, DVec3{0.0, 100.0, 0.0});
    GIANT_CHECK(s.version() == 2 && !s.any() && s.level_near(40.5, 15.5) == none);
    s.build_now({}, 3, DVec3{0.0, 100.0, 0.0});
    GIANT_CHECK(!s.any());
    // A camera nowhere: left as it was.
    s.build_now(water, 4, DVec3{std::numeric_limits<double>::infinity(), 0.0, 0.0});
    GIANT_CHECK(s.version() == 3);
}

GIANT_TEST("water shore: built a few rows a frame, the map in use kept until the next is whole; begun again when the water changes or the camera leaves its square") {
    std::vector<world::Water> water{lake_at(10.0, 10.0, 40.0, 30.0, 105.0f)};
    WaterShore s;
    u32 frames = 0;
    while (s.version() == 0 && frames < 100) {
        s.update(water, 1, DVec3{20.0, 110.0, 20.0});
        ++frames;
    }
    // (A frame to begin, one for so small a lake (the work, not the rows, is what is rationed), then the rings
    // out over its banks: three, k_ring_rows of one a frame.)
    const u32 whole = 3 + 3 * (WaterShore::k_cells / WaterShore::k_ring_rows);
    GIANT_CHECK(frames >= 3 && frames <= whole);
    GIANT_CHECK(std::fabs(s.level_near(25.0, 20.0) - 105.0) < 1e-4);
    // Nothing changed, the camera within its square (the corner snaps at the half grid): nothing built.
    for (u32 k = 0; k < 40; ++k) s.update(water, 1, DVec3{30.0, 111.0, 26.0});
    GIANT_CHECK(s.version() == 1);
    // The water changed: a map is begun from a copy of it, the old one in use until the new is whole.
    water[0].level = 107.0f;
    s.update(water, 2, DVec3{20.0, 110.0, 20.0});
    GIANT_CHECK(s.building() && s.version() == 1 && std::fabs(s.level_near(25.0, 20.0) - 105.0) < 1e-4);
    // ...and changed again before it is: the one begun is built to its end as it was begun (never a map half
    // of each, and never begun again for ever), then the next.
    water[0].level = 108.0f;
    for (u32 k = 0; k < whole && s.version() == 1; ++k) s.update(water, 3, DVec3{20.0, 110.0, 20.0});
    GIANT_CHECK(s.version() == 2 && std::fabs(s.level_near(25.0, 20.0) - 107.0) < 1e-4);
    for (u32 k = 0; k < whole && s.version() == 2; ++k) s.update(water, 3, DVec3{20.0, 110.0, 20.0});
    GIANT_CHECK(s.version() == 3 && std::fabs(s.level_near(25.0, 20.0) - 108.0) < 1e-4);
    // Water that changes every few frames for good (a lake filling), a camera crossing a square every few
    // frames: maps keep coming.
    {
        WaterShore busy;
        u64 before = 0, made = 0;
        for (u32 k = 0; k < 600; ++k) {
            water[0].level = 108.0f + 0.001f * static_cast<float>(k / 2);
            busy.update(water, 10 + k / 2, DVec3{20.0 + 20.0 * k, 110.0, 20.0});
            if (busy.version() != before) ++made;
            before = busy.version();
        }
        GIANT_CHECK(made >= 600 / (whole + 1));
    }
    water[0].level = 108.0f;
    // The camera in another square: a new map round it, the lake still in it where it is.
    const double before = s.origin_x();
    for (u32 k = 0; k < whole && s.version() == 3; ++k) s.update(water, 3, DVec3{120.0, 110.0, 20.0});
    GIANT_CHECK(s.version() == 4 && s.origin_x() > before && std::fabs(s.level_near(25.0, 20.0) - 108.0) < 1e-4);
    // The sea: everywhere.
    world::Water sea;
    sea.name = "sea";
    sea.kind = world::WaterKind::sea;
    sea.level = 2.0f;
    water.push_back(sea);
    s.build_now(water, 4, DVec3{120.0, 10.0, 20.0});
    GIANT_CHECK(std::fabs(s.level_near(200.0, 100.0) - 2.0) < 1e-4 && std::fabs(s.level_near(25.0, 20.0) - 108.0) < 1e-4);
    // The lake's banks have the lake's level still, by their rings (not the sea's far under them: a bank
    // would never be wet); past them the sea, as water itself (ring 0).
    {
        double edge = 25.0;
        while (s.ring_near(edge, 20.0) == 0 && std::fabs(s.level_near(edge, 20.0) - 108.0) < 1e-4) edge += 1.0;
        GIANT_CHECK(edge < 80.0 && s.ring_near(edge, 20.0) == 1 && std::fabs(s.level_near(edge, 20.0) - 108.0) < 1e-4);
        GIANT_CHECK(s.ring_near(edge + 2.0, 20.0) == 3 && std::fabs(s.level_near(edge + 2.0, 20.0) - 108.0) < 1e-4);
        GIANT_CHECK(s.ring_near(edge + 3.0, 20.0) == 0 && std::fabs(s.level_near(edge + 3.0, 20.0) - 2.0) < 1e-4);
    }
    // ...as high as its swell's crest (rounded to a tenth of a metre; a change builds anew), the lake's not.
    for (u32 k = 0; k < whole; ++k) s.update(water, 4, DVec3{120.0, 10.0, 20.0}, 1.23);
    GIANT_CHECK(std::fabs(s.level_near(200.0, 100.0) - 3.2) < 1e-4 && std::fabs(s.level_near(25.0, 20.0) - 108.0) < 1e-4);
    const u64 at = s.version();
    for (u32 k = 0; k < whole; ++k) s.update(water, 4, DVec3{120.0, 10.0, 20.0}, 1.21);
    GIANT_CHECK(s.version() == at);
    // Another scene: the map forgotten at once.
    s.clear();
    GIANT_CHECK(s.levels().empty() && !s.any() && s.version() == at + 1 && s.level_near(200.0, 100.0) == none);
}

GIANT_TEST("water shore: round a river's bend each cell has the nearest stretch's level, as the water itself; a stream thinner than the cells is found; many big lakes are built within the frame's work") {
    // 24 m wide, falling a metre in ten, bending 35 degrees every 20 m.
    world::Water r;
    r.name = "river";
    r.kind = world::WaterKind::river;
    r.flow = 2.0f;
    double x = -100.0, z = -60.0, heading = 0.3;
    float level = 140.0f;
    for (int k = 0; k < 12; ++k) {
        r.path.push_back({x, z, 24.0f, level});
        heading += (k % 2 == 0 ? 0.6 : -0.6);
        x += 20.0 * std::cos(heading);
        z += 20.0 * std::sin(heading);
        level -= 2.0f;
    }
    std::vector<world::Water> water{r};
    WaterShore s;
    s.build_now(water, 1, DVec3{0.0, 120.0, 0.0});
    usize under = 0;
    for (double cz = -100.5; cz < 100.0; cz += 1.0) {
        for (double cx = -110.5; cx < 110.0; cx += 1.0) {
            const auto here = world::water_at(water, cx, cz);
            GIANT_CHECK(here.has_value() == (s.ring_near(cx, cz) == 0));
            if (!here) continue;
            ++under;
            GIANT_CHECK(std::fabs(s.level_near(cx, cz) - static_cast<double>(here->level)) < 1e-3);
        }
    }
    GIANT_CHECK(under > 3000);
    // A stream 0.6 m wide running between the cells' middles (down x = 10.0, the middles at 9.5 and 10.5).
    world::Water thin;
    thin.name = "thin";
    thin.kind = world::WaterKind::river;
    thin.flow = 1.0f;
    thin.path = {{10.0, -40.0, 0.6f, 90.0f}, {10.0, 40.0, 0.6f, 90.0f}};
    water = {thin};
    s.build_now(water, 2, DVec3{0.0, 100.0, 0.0});
    for (double cz = -30.5; cz < 30.0; cz += 1.0) {
        GIANT_CHECK(std::fabs(s.level_near(9.5, cz) - 90.0) < 1e-3 || std::fabs(s.level_near(10.5, cz) - 90.0) < 1e-3);
        GIANT_CHECK(s.ring_near(10.5, cz) <= 1 && s.ring_near(14.5, cz) == 4);
    }
    // 40 lakes over the whole map, 200 points round each: many frames' work, and the same map as at once.
    water.clear();
    for (int k = 0; k < 40; ++k) {
        world::Water l = lake_at(0.0, 0.0, 1.0, 1.0, 50.0f + static_cast<float>(k));
        l.outline.clear();
        for (int q = 0; q < 200; ++q) {
            const double a = 6.283185307179586 * q / 200.0;
            l.outline.push_back({(150.0 + k) * std::cos(a), (150.0 + k) * std::sin(a)});
        }
        water.push_back(l);
    }
    WaterShore slow, fast;
    u32 frames = 0;
    while (slow.version() == 0 && frames < 100000) {
        slow.update(water, 1, DVec3{0.0, 60.0, 0.0});
        ++frames;
    }
    fast.build_now(water, 1, DVec3{0.0, 60.0, 0.0});
    // (A lake's row: its shore's 200 points and a share of its cells; 40 lakes of 256 rows, k_work_a_frame a
    // frame and a row over at most; then three rings, k_ring_rows of one a frame, and the frame that starts.)
    const u64 least = u64{40} * 256 * 200, most = u64{40} * 256 * (200 + 256 + 8) + u64{40} * 65536;
    const u32 ring_frames = 2 + 3 * (WaterShore::k_cells / WaterShore::k_ring_rows);
    GIANT_CHECK(frames >= least / (WaterShore::k_work_a_frame + 464) && frames <= ring_frames + 2 + most / WaterShore::k_work_a_frame);
    GIANT_CHECK(slow.levels().size() == fast.levels().size() && std::equal(slow.levels().begin(), slow.levels().end(), fast.levels().begin()));
    GIANT_CHECK(std::fabs(slow.level_near(0.5, 0.5) - 89.0) < 1e-3);
}

GIANT_TEST("water shore: built anew where the tide has the sea, kept while it stands there") {
    world::Water sea;
    sea.name = "sea";
    sea.kind = world::WaterKind::sea;
    sea.level = 2.0f;
    std::vector<world::Water> water{sea};
    WaterShore s;
    const auto built = [&](i64 tide) {
        for (int i = 0; i < 2000; ++i) s.update(water, 1, DVec3{0.0, 5.0, 0.0}, 0.0, false, tide);
        return s.version();
    };
    const u64 first = built(0);
    GIANT_CHECK(first != 0 && built(0) == first && std::fabs(s.level_near(0.5, 0.5) - 2.0) < 1e-4);
    water[0].level = 2.3f;
    GIANT_CHECK(built(3) == first + 1 && std::fabs(s.level_near(0.5, 0.5) - 2.3) < 1e-4);
}
