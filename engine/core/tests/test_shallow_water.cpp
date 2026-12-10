// Water that moves (core/shallow_water.h): the CPU reference the GPU's
// shallow-water pages are held to. Still water stays still over any bed,
// not a drop is made or lost, a dam break runs at the speed it should, a
// hole in a river fills, a foot pushes water off, open edges let it out
// and long steps never blow up.
#include "giant/core/shallow_water.h"

#include "giant_test.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <limits>
#include <vector>

using namespace giant;

namespace {

// A bumpy bed (0 to ~1.6) under water levelled at `level`; cells whose bed
// stands above it stay dry.
ShallowWater bumpy_lake(u32 n, float level) {
    ShallowWater sw(n, n, 1.0f);
    for (u32 j = 0; j < n; ++j) {
        for (u32 i = 0; i < n; ++i) {
            const usize c = sw.cell(i, j);
            sw.bed()[c] =
                0.8f + 0.5f * std::sin(0.7f * static_cast<float>(i)) +
                0.3f * std::cos(1.3f * static_cast<float>(j) + 0.4f * static_cast<float>(i));
            sw.depth()[c] = std::max(level - sw.bed()[c], 0.0f);
        }
    }
    return sw;
}

bool all_finite(const ShallowWater& sw) {
    for (usize c = 0; c < sw.cells(); ++c) {
        if (!std::isfinite(sw.depth()[c]) || sw.depth()[c] < 0.0f) {
            return false;
        }
    }
    for (const float u : sw.speed_x()) {
        if (!std::isfinite(u)) {
            return false;
        }
    }
    for (const float w : sw.speed_z()) {
        if (!std::isfinite(w)) {
            return false;
        }
    }
    return true;
}

// The furthest cell along x (row j) holding more than `wet` metres.
u32 front(const ShallowWater& sw, u32 j, float wet) {
    u32 last = 0;
    for (u32 i = 0; i < sw.width(); ++i) {
        if (sw.depth()[sw.cell(i, j)] > wet) {
            last = i;
        }
    }
    return last;
}

} // namespace

GIANT_TEST("shallow water: a still lake stays exactly still over a bumpy bed, islands and all") {
    ShallowWater sw = bumpy_lake(24, 1.2f);
    const std::vector<float> before = sw.depth();
    usize dry = 0;
    for (const float d : before) {
        dry += d == 0.0f ? 1 : 0;
    }
    GIANT_CHECK(dry > 0); // islands stand out of it
    for (int n = 0; n < 200; ++n) {
        sw.step(0.1f);
    }
    GIANT_CHECK(sw.fastest() < 1.0e-5f);
    for (usize c = 0; c < sw.cells(); ++c) {
        GIANT_CHECK_NEAR(sw.depth()[c], before[c], 1.0e-5);
    }
}

GIANT_TEST("shallow water: water sloshing between walls is neither made nor lost") {
    ShallowWater sw = bumpy_lake(32, 1.5f);
    for (u32 j = 10; j < 16; ++j) {
        for (u32 i = 10; i < 16; ++i) {
            sw.depth()[sw.cell(i, j)] += 2.0f; // a heap of water let go
        }
    }
    const double start = sw.volume();
    float most = 0.0f;
    for (int n = 0; n < 600; ++n) {
        sw.step(sw.stable_step());
        most = std::max(most, sw.fastest());
    }
    GIANT_CHECK(most > 0.5f); // it did move
    GIANT_CHECK(all_finite(sw));
    GIANT_CHECK_NEAR(sw.volume(), start, start * 1.0e-5);
    GIANT_CHECK(sw.drained() == 0.0);
}

GIANT_TEST("shallow water: a dam break's front runs out near 2 sqrt(g h) over a dry bed") {
    ShallowWaterSettings settings;
    settings.roughness = 0.0f;
    ShallowWater sw(400, 3, 0.5f, settings);
    const float h0 = 2.0f;
    for (u32 j = 0; j < 3; ++j) {
        for (u32 i = 0; i < 100; ++i) {
            sw.depth()[sw.cell(i, j)] = h0;
        }
    }
    float t = 0.0f;
    while (t < 4.0f) {
        const float dt = std::min(sw.stable_step(), 4.0f - t);
        sw.step(dt);
        t += dt;
    }
    // Ritter: the front reaches 2 sqrt(g h0) t past the dam (35 m here);
    // a grid's front lags in its last thin film, so count water over 1 cm.
    // Halfway out, 13 m from the dam, Ritter's water is 0.36 m deep.
    const float ritter = 2.0f * std::sqrt(9.81f * h0) * t;
    const float reached = (static_cast<float>(front(sw, 1, 0.01f)) + 1.0f - 100.0f) * sw.spacing();
    GIANT_CHECK(reached > 0.6f * ritter);
    GIANT_CHECK(reached < 1.1f * ritter);
    GIANT_CHECK_NEAR(sw.depth()[sw.cell(126, 1)], 0.357f, 0.06f);
    // Behind the dam the water has fallen: at the dam it stands near 4/9 h0.
    GIANT_CHECK_NEAR(sw.depth()[sw.cell(100, 1)], 4.0f / 9.0f * h0, 0.2f);
    GIANT_CHECK(all_finite(sw));
}

GIANT_TEST("shallow water: a river fills a hole stamped in it, then flows on out") {
    // A channel falling 1 in 100 along x, 1 m of river poured in at the
    // west end, open at the east; a 3 m hole stamped in its middle.
    ShallowWater sw(80, 6, 1.0f);
    sw.set_edge(GridSide::east, WaterEdge::open);
    for (u32 j = 0; j < 6; ++j) {
        for (u32 i = 0; i < 80; ++i) {
            sw.bed()[sw.cell(i, j)] = 0.01f * static_cast<float>(80 - i);
        }
    }
    for (u32 j = 0; j < 6; ++j) {
        sw.sources().push_back({sw.cell(0, j), 0.5f}); // 3 m^3/s
    }
    for (u32 j = 1; j < 5; ++j) {
        for (u32 i = 36; i < 44; ++i) {
            sw.bed()[sw.cell(i, j)] -= 3.0f;
        }
    }
    double poured = 0.0;
    float first_out = -1.0f;
    float t = 0.0f;
    while (t < 200.0f) { // (full and flowing on by ~120 s; at 900 s it is the same)
        const float dt = std::min(sw.stable_step(), 0.5f);
        sw.step(dt);
        t += dt;
        poured += 3.0 * static_cast<double>(dt);
        if (first_out < 0.0f && sw.drained() > 0.0) {
            first_out = t;
        }
    }
    GIANT_CHECK(all_finite(sw));
    // Nothing got past the hole while it filled (96 m^3 to fill): without
    // it the river reaches the east end at ~44 s; with it, ~77 s...
    GIANT_CHECK(first_out > 60.0f);
    // ...it is full now, its surface up with the river's on either side...
    // (its lip downstream at 0.36 m, the river on it ~0.2 m deep).
    const float in_hole = sw.level(sw.cell(40, 3));
    GIANT_CHECK(in_hole > sw.bed()[sw.cell(44, 3)] + 0.05f);
    GIANT_CHECK(in_hole < sw.bed()[sw.cell(35, 3)] + 1.0f);
    GIANT_CHECK(sw.depth()[sw.cell(40, 3)] > 3.0f);
    // ...and the river runs on out of the east end as it comes in.
    GIANT_CHECK(sw.drained() > 0.0);
    GIANT_CHECK_NEAR(sw.volume() + sw.drained(), poured, poured * 1.0e-4);
}

GIANT_TEST("shallow water: a foot set down in a lake pushes its water off and up round it") {
    ShallowWater sw(20, 20, 1.0f);
    for (float& d : sw.depth()) {
        d = 1.0f;
    }
    const double start = sw.volume();
    for (u32 j = 9; j < 12; ++j) {
        for (u32 i = 9; i < 12; ++i) {
            sw.lift()[sw.cell(i, j)] = 2.0f; // stands out of the water
        }
    }
    float most = 0.0f;
    for (int n = 0; n < 2000; ++n) {
        sw.step(sw.stable_step());
        most = std::max(most, sw.fastest());
    }
    GIANT_CHECK(most > 0.1f);
    GIANT_CHECK(all_finite(sw));
    GIANT_CHECK_NEAR(sw.volume(), start, start * 1.0e-5);
    // Under the foot it is dry, and the lake round it stands higher by the
    // water the foot took the place of: 9 m^3 over 391 m^2.
    GIANT_CHECK(sw.depth()[sw.cell(10, 10)] < 0.01f);
    GIANT_CHECK_NEAR(sw.level(sw.cell(2, 2)), 1.0f + 9.0f / 391.0f, 0.01f);
}

GIANT_TEST("shallow water: an open edge lets water out and counts it, never in") {
    ShallowWater sw(30, 10, 1.0f);
    sw.set_edge(GridSide::north, WaterEdge::open);
    for (u32 j = 0; j < 10; ++j) {
        for (u32 i = 0; i < 30; ++i) {
            sw.bed()[sw.cell(i, j)] = -0.05f * static_cast<float>(j); // falls to the north
            sw.depth()[sw.cell(i, j)] = 0.5f;
        }
    }
    const double start = sw.volume();
    for (int n = 0; n < 1000; ++n) {
        sw.step(sw.stable_step());
    }
    GIANT_CHECK(sw.volume() < 0.5 * start);
    GIANT_CHECK(sw.drained() > 0.0);
    GIANT_CHECK_NEAR(sw.volume() + sw.drained(), start, start * 1.0e-5);
    for (u32 i = 0; i < 30; ++i) {
        GIANT_CHECK(sw.speed_z()[static_cast<usize>(10) * 30 + i] >= 0.0f);
        GIANT_CHECK(sw.speed_z()[i] == 0.0f); // the south wall
    }
}

GIANT_TEST("shallow water: steps far past the stable one never make a bad number") {
    ShallowWater sw = bumpy_lake(16, 1.0f);
    sw.set_edge(GridSide::east, WaterEdge::open);
    for (u32 j = 0; j < 16; ++j) {
        for (u32 i = 0; i < 4; ++i) {
            sw.depth()[sw.cell(i, j)] += 8.0f;
        }
    }
    sw.sources().push_back({sw.cell(1, 1), 50.0f});
    sw.sources().push_back({sw.cell(8, 8), -50.0f}); // a drain: takes what is there
    const double start = sw.volume();
    for (int n = 0; n < 300; ++n) {
        sw.step(5.0f);
        GIANT_CHECK(all_finite(sw));
    }
    sw.step(0.0f);
    sw.step(std::nanf(""));
    sw.step(-1.0f);
    GIANT_CHECK(all_finite(sw));
    GIANT_CHECK_NEAR(sw.volume() + sw.drained(), start + 50.0 * 1500.0, (start + 75000.0) * 1.0e-4);
}

GIANT_TEST("shallow water: a hole stamped in a lake fills from the lake round the window, held at "
           "its level") {
    // A window 40 x 40 cut from a lake 2 m deep, a sponge 4 cells wide
    // round it held at the lake's level; a hole 4 m deeper stamped in its
    // middle.
    ShallowWater sw(40, 40, 1.0f);
    for (u32 j = 0; j < 40; ++j) {
        for (u32 i = 0; i < 40; ++i) {
            const usize c = sw.cell(i, j);
            const bool hole = i >= 16 && i < 24 && j >= 16 && j < 24;
            sw.bed()[c] = hole ? -6.0f : -2.0f;
            sw.depth()[c] = 2.0f; // the hole just made: its water has not fallen in yet
            const u32 in =
                std::min(std::min(i, j), std::min(39 - i, 39 - j)); // cells in from the edge
            if (in < 4) {
                const float out = 1.0f - static_cast<float>(in) / 4.0f;
                sw.hold()[c] = 0.0f;
                sw.hold_rate()[c] = 10.0f * out * out;
            }
        }
    }
    const double start = sw.volume();
    float t = 0.0f;
    while (t < 120.0f) {
        const float dt = sw.stable_step();
        sw.step(dt);
        t += dt;
    }
    GIANT_CHECK(all_finite(sw));
    // Filled to the lake's level, calm, the lake beyond having given the 256 m^3 it took.
    GIANT_CHECK_NEAR(sw.level(sw.cell(20, 20)), 0.0f, 0.02f);
    GIANT_CHECK_NEAR(sw.level(sw.cell(8, 30)), 0.0f, 0.02f);
    GIANT_CHECK(sw.fastest() < 0.1f);
    GIANT_CHECK_NEAR(sw.volume() - start, 256.0, 1.0);
    GIANT_CHECK_NEAR(sw.volume() + sw.drained(), start, start * 1.0e-5);
}

GIANT_TEST("shallow water: set_lift pushes a foot's water off to its rim at once, not a drop lost") {
    ShallowWater sw(12, 12, 1.0f);
    for (float& d : sw.depth()) {
        d = 1.0f;
    }
    const double start = sw.volume();
    std::vector<float> lift(sw.cells(), 0.0f);
    for (u32 j = 4; j < 7; ++j) {
        for (u32 i = 4; i < 7; ++i) {
            lift[sw.cell(i, j)] = 2.0f;
        }
    }
    sw.set_lift(lift);
    GIANT_CHECK_NEAR(sw.volume(), start, 1.0e-4);
    GIANT_CHECK(sw.lift()[sw.cell(5, 5)] == 2.0f);
    // The foot's edge cells are dry; its middle, with nothing beside it
    // left to take its water, keeps it on top.
    GIANT_CHECK(sw.depth()[sw.cell(4, 4)] == 0.0f && sw.depth()[sw.cell(5, 4)] == 0.0f);
    GIANT_CHECK(sw.depth()[sw.cell(5, 5)] == 1.0f);
    // The rim took the rest: the corner outside, (3, 3), from (4, 4) alone
    // (one of its five free cells beside: a fifth of a metre).
    GIANT_CHECK_NEAR(sw.depth()[sw.cell(3, 3)], 1.2f, 1.0e-5);
    GIANT_CHECK(sw.depth()[sw.cell(0, 0)] == 1.0f);
    // Lifted again to the same: nothing moves; lowered: the water stays.
    sw.set_lift(lift);
    GIANT_CHECK_NEAR(sw.depth()[sw.cell(3, 3)], 1.2f, 1.0e-5);
    std::vector<float> none(sw.cells(), 0.0f);
    sw.set_lift(none);
    GIANT_CHECK(sw.depth()[sw.cell(4, 4)] == 0.0f && sw.lift()[sw.cell(4, 4)] == 0.0f);
    GIANT_CHECK_NEAR(sw.volume(), start, 1.0e-4);
}

namespace {

// A channel 12 m wide and 1.5 m deep down ground falling 1 in 100 along + x, its water 1.2 m deep
// running 2 m/s, cut by a window of 128 x 32 cells a metre a side with a band of 4 held cells
// round it; `held`: the band lets the river through at its speed.
ShallowWater river_window(float roughness, bool held) {
    ShallowWaterSettings settings;
    settings.roughness = roughness;
    const u32 across = 128, down = 32;
    ShallowWater g(across, down, 1.0f, settings);
    std::vector<float> vx(g.cells(), 0.0f), vz(g.cells(), 0.0f);
    for (u32 j = 0; j < down; ++j) {
        for (u32 i = 0; i < across; ++i) {
            const usize c = g.cell(i, j);
            const float bank = 10.0f - 0.01f * (static_cast<float>(i) + 0.5f);
            const bool in = std::abs(static_cast<float>(j) + 0.5f - 16.0f) < 6.0f;
            g.bed()[c] = bank - (in ? 1.5f : 0.0f);
            g.depth()[c] = in ? 1.2f : 0.0f;
            vx[c] = in ? 2.0f : 0.0f;
            const u32 edge = std::min(std::min(i, j), std::min(across - 1 - i, down - 1 - j));
            if (edge < 4 && in) {
                const float out = 1.0f - static_cast<float>(edge) / 4.0f;
                g.hold()[c] = bank - 0.3f;
                g.hold_rate()[c] = 10.0f * out * out;
            }
        }
    }
    g.set_velocity(vx, vz);
    if (held) {
        g.set_held_velocity(vx, vz);
    }
    return g;
}

void run_for(ShallowWater& g, float seconds) {
    for (float left = seconds; left > 1.0e-5f;) {
        const float dt = std::min(left, g.stable_step());
        g.step(dt);
        left -= dt;
    }
}

} // namespace

GIANT_TEST("shallow water: a river cut by a window whose band holds its speed, on a bed as rough as "
           "keeps it at that speed, stays as it was made from end to end") {
    // n = depth^(2/3) sqrt(slope) / speed.
    const float rough = std::cbrt(1.2f * 1.2f) * std::sqrt(0.01f) / 2.0f;
    ShallowWater g = river_window(rough, true);
    const double before = g.volume();
    run_for(g, 30.0f);
    float shallowest = 1.0e9f, deepest = 0.0f, slowest = 1.0e9f, fastest = 0.0f, bank = 0.0f;
    for (u32 i = 0; i < g.width(); ++i) {
        const usize c = g.cell(i, 16);
        shallowest = std::min(shallowest, g.depth()[c]);
        deepest = std::max(deepest, g.depth()[c]);
        slowest = std::min(slowest, g.velocity_x(c));
        fastest = std::max(fastest, g.velocity_x(c));
        bank = std::max(bank, std::max(g.depth()[g.cell(i, 8)], g.depth()[g.cell(i, 23)]));
    }
    std::printf("[info] shallow water: river through a window: depth %.3f to %.3f m, speed %.2f to %.2f m/s\n",
                static_cast<double>(shallowest), static_cast<double>(deepest), static_cast<double>(slowest),
                static_cast<double>(fastest));
    GIANT_CHECK(shallowest > 1.17f && deepest < 1.23f && slowest > 1.9f && fastest < 2.1f);
    GIANT_CHECK(bank == 0.0f); // (not over its banks)
    GIANT_CHECK(std::abs(g.volume() - before) < 0.01 * before);
    // What ran in at one end and out at the other, and what the band gave and took, is counted:
    // nothing made or lost.
    GIANT_CHECK(std::abs(g.volume() + g.drained() - before) < 1.0e-5 * before);
}

GIANT_TEST("shallow water: held water runs in through a wall on any side, every drop "
           "counted; a held speed that is no number or past the step's reach does no harm") {
    for (u32 side = 0; side < 4; ++side) {
        ShallowWater g(32, 32, 1.0f);
        std::fill(g.depth().begin(), g.depth().end(), 1.0f);
        const double before = g.volume();
        for (u32 k = 0; k < 32; ++k) {
            const u32 i = side == 0 ? 0 : side == 1 ? 31 : k, j = side == 2 ? 0 : side == 3 ? 31 : k;
            g.hold()[g.cell(i, j)] = 1.0f;
            g.hold_rate()[g.cell(i, j)] = 10.0f;
            // (In: + from the west and south, - from the east and north.)
            if (side == 0) g.hold_speed_x()[static_cast<usize>(j) * 33] = 1.5f;
            if (side == 1) g.hold_speed_x()[static_cast<usize>(j) * 33 + 32] = -1.5f;
            if (side == 2) g.hold_speed_z()[i] = 1.5f;
            if (side == 3) g.hold_speed_z()[static_cast<usize>(32) * 32 + i] = -1.5f;
        }
        run_for(g, 10.0f);
        // (What ran in the held cells took again, pulled back to their level: both counted.)
        GIANT_CHECK(g.fastest() > 1.0f && g.volume() > before);
        GIANT_CHECK(std::abs(g.volume() + g.drained() - before) < 1.0e-5 * before);
    }
    // A face not held is not looked at; a held one is kept under the step's reach.
    ShallowWater g(16, 16, 1.0f);
    std::fill(g.depth().begin(), g.depth().end(), 1.0f);
    g.hold_speed_x()[5 * 17 + 8] = std::nanf("");
    g.hold_speed_z()[5 * 16 + 8] = std::numeric_limits<float>::infinity();
    g.hold()[g.cell(2, 2)] = 1.0f;
    g.hold_rate()[g.cell(2, 2)] = 10.0f;
    g.hold_speed_x()[2 * 17 + 2] = 1.0e6f;
    g.hold()[g.cell(0, 9)] = 1.0f; // (and one on the wall, out through it)
    g.hold_rate()[g.cell(0, 9)] = 10.0f;
    g.hold_speed_x()[9 * 17] = -1.0e6f;
    for (int step = 0; step < 200; ++step) {
        g.step(0.02f);
    }
    GIANT_CHECK(std::isfinite(g.volume()) && g.fastest() <= g.settings().max_courant * 1.0f / 0.02f + 1.0e-3f);
}

GIANT_TEST("shallow water: with the band calming it to rest the same river drops at its upstream side "
           "and piles up further on (why the band holds its speed); held speeds start at none, and "
           "bad ones or a bad roughness change nothing") {
    ShallowWater g = river_window(0.03f, false);
    for (float held : g.hold_speed_x()) GIANT_CHECK(held == 0.0f);
    for (float held : g.hold_speed_z()) GIANT_CHECK(held == 0.0f);
    run_for(g, 30.0f);
    GIANT_CHECK(g.depth()[g.cell(16, 16)] < 0.8f && g.depth()[g.cell(120, 16)] > 1.4f);

    ShallowWater h = river_window(0.03f, true);
    GIANT_CHECK(h.hold_speed_x()[16 * 129] == 2.0f && h.hold_speed_x()[16 * 129 + 64] == 2.0f &&
                h.hold_speed_x()[16 * 129 + 128] == 2.0f); // (the edge's faces too)
    GIANT_CHECK(h.hold_speed_x()[2 * 129 + 64] == 0.0f); // (dry bank)
    std::vector<float> bad(h.cells(), std::nanf("")), none(h.cells(), 0.0f);
    h.set_held_velocity(bad, none);
    GIANT_CHECK(h.hold_speed_x()[16 * 129 + 64] == 0.0f); // (no number: none)
    h.set_roughness(std::nanf(""));
    GIANT_CHECK(h.settings().roughness == 0.03f);
    h.set_roughness(-1.0f);
    GIANT_CHECK(h.settings().roughness == 0.0f);
    h.set_roughness(0.05f);
    GIANT_CHECK(h.settings().roughness == 0.05f);
}
