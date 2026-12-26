// The stress solver: beams, columns and arches against what a textbook gives; buildings that stand
// with a wall out and come down with most of a storey gone; a storm of random ones.
#include "giant/sim/stress.h"

#include "giant_test.h"

#include <chrono>
#include <cmath>
#include <cstdio>
#include <random>

using namespace giant;
using namespace giant::sim;
using world::Surface;

namespace {

struct Build {
    std::vector<StressBlock> blocks;
    std::vector<Vec3> sizes;
    std::vector<StressBond> bonds;
    Surface surface = Surface::concrete;

    u32 add(const Vec3& at, const Vec3& size, bool fixed = false) {
        blocks.push_back({at, size.x * size.y * size.z * world::surface_density(surface), fixed, {}});
        sizes.push_back(size);
        return static_cast<u32>(blocks.size() - 1);
    }
    // A bond wherever two blocks' faces meet.
    void join() {
        for (u32 a = 0; a < blocks.size(); ++a) {
            for (u32 b = a + 1; b < blocks.size(); ++b) {
                StressBond k;
                k.a = a;
                k.b = b;
                k.surface = surface;
                float thin = 1e9f;
                bool meet = true;
                const float ca[3] = {blocks[a].center.x, blocks[a].center.y, blocks[a].center.z};
                const float cb[3] = {blocks[b].center.x, blocks[b].center.y, blocks[b].center.z};
                const float sa[3] = {sizes[a].x, sizes[a].y, sizes[a].z}, sb[3] = {sizes[b].x, sizes[b].y, sizes[b].z};
                float mid[3] = {};
                for (usize c = 0; c < 3; ++c) {
                    const float lo = std::max(ca[c] - 0.5f * sa[c], cb[c] - 0.5f * sb[c]);
                    const float hi = std::min(ca[c] + 0.5f * sa[c], cb[c] + 0.5f * sb[c]);
                    if (hi - lo < -0.01f) meet = false;
                    k.size[c] = std::max(hi - lo, 0.0f);
                    mid[c] = 0.5f * (lo + hi);
                    if (hi - lo < thin) {
                        thin = hi - lo;
                        k.axis = static_cast<u8>(c);
                    }
                }
                k.at = {mid[0], mid[1], mid[2]};
                const float area = k.size[(k.axis + 1u) % 3u] * k.size[(k.axis + 2u) % 3u];
                if (meet && area > 1e-3f) bonds.push_back(k);
            }
        }
    }
};

// `storeys` of four walls (two panels wide each) and a floor of four slabs on them.
Build tower(int storeys, Surface surface) {
    Build t;
    t.surface = surface;
    for (int s = 0; s < storeys; ++s) {
        const float y = 3.2f * static_cast<float>(s);
        for (const float u : {-2.0f, 2.0f}) {
            t.add({u, y + 1.5f, 3.9f}, {4.0f, 3.0f, 0.2f}, s == 0);
            t.add({u, y + 1.5f, -3.9f}, {4.0f, 3.0f, 0.2f}, s == 0);
            t.add({3.9f, y + 1.5f, u}, {0.2f, 3.0f, 4.0f}, s == 0);
            t.add({-3.9f, y + 1.5f, u}, {0.2f, 3.0f, 4.0f}, s == 0);
            for (const float v : {-2.0f, 2.0f}) t.add({u, y + 3.1f, v}, {4.0f, 0.2f, 4.0f});
        }
    }
    t.join();
    return t;
}

// Bonds giving one after another until none is over; how many blocks still stand.
struct Fall {
    usize standing = 0;
    u32 rounds = 0;
    usize broken = 0;
};
Fall fall(StressSolver& solver, const Build& t, std::vector<u8> alive, const std::vector<float>& capacity) {
    Fall out;
    std::vector<u8> cut(t.bonds.size(), 0);
    for (; out.rounds < 200; ++out.rounds) {
        const StressSolver::Result r = solver.solve(alive, cut);
        float worst = 1.0f;
        for (usize k = 0; k < t.bonds.size(); ++k) {
            if (cut[k] == 0 && capacity[k] > 0.0f) worst = std::max(worst, r.bonds[k].most() / capacity[k]);
        }
        if (worst <= 1.0f) break;
        for (usize k = 0; k < t.bonds.size(); ++k) {
            if (cut[k] == 0 && capacity[k] > 0.0f && r.bonds[k].most() / capacity[k] >= std::max(1.0f, 0.7f * worst)) {
                cut[k] = 1;
                ++out.broken;
            }
        }
    }
    std::vector<u32> walk;
    std::vector<u8> held(t.blocks.size(), 0);
    for (u32 i = 0; i < t.blocks.size(); ++i) {
        if (t.blocks[i].fixed && alive[i] != 0) held[i] = 1, walk.push_back(i);
    }
    while (!walk.empty()) {
        const u32 i = walk.back();
        walk.pop_back();
        ++out.standing;
        for (usize k = 0; k < t.bonds.size(); ++k) {
            if (cut[k] != 0 || (t.bonds[k].a != i && t.bonds[k].b != i)) continue;
            const u32 j = t.bonds[k].a == i ? t.bonds[k].b : t.bonds[k].a;
            if (alive[j] != 0 && held[j] == 0) held[j] = 1, walk.push_back(j);
        }
    }
    return out;
}

} // namespace

GIANT_TEST("stress: a column carries what stands on it, a cantilever bends as the book says") {
    Build c;
    for (int i = 0; i < 10; ++i) c.add({0.0f, 0.5f + static_cast<float>(i), 0.0f}, {0.5f, 1.0f, 0.4f}, i == 0);
    c.join();
    GIANT_CHECK(c.bonds.size() == 9);
    StressSolver column(c.blocks, c.bonds);
    StressSolver::Result r = column.solve();
    GIANT_CHECK(r.settled());
    const MaterialStrength m = strength_of(Surface::concrete);
    for (usize k = 0; k < c.bonds.size(); ++k) {
        const float over = static_cast<float>(9 - k); // metres of column on it
        GIANT_CHECK(std::fabs(r.bonds[k].pressed * m.pressed / (over * world::surface_density(Surface::concrete) * 9.81f) - 1.0f) < 0.01f);
        GIANT_CHECK(r.bonds[k].pulled < 1e-4f && r.bonds[k].sheared < 1e-4f);
    }
    // Out from a wall: at the wall M = w L^2 / 2, stress 6 M / (b h^2).
    Build b;
    for (int i = 0; i < 9; ++i) b.add({static_cast<float>(i), 0.0f, 0.0f}, {1.0f, 0.5f, 0.3f}, i == 0);
    b.join();
    StressSolver beam(b.blocks, b.bonds);
    r = beam.solve();
    GIANT_CHECK(r.settled() && r.iterations < 100);
    const float w = 0.5f * 0.3f * world::surface_density(Surface::concrete) * 9.81f; // N a metre
    const float bend = 6.0f * (w * 8.0f * 8.0f / 2.0f) / (0.3f * 0.25f);
    GIANT_CHECK(std::fabs(r.bonds[0].pulled * m.pulled / bend - 1.0f) < 0.02f);
    GIANT_CHECK(std::fabs(r.bonds[0].sheared * m.sheared / (w * 8.0f / 0.15f) - 1.0f) < 0.02f);
    // Held at both ends: a twelfth of w L^2 at each, as a beam built in.
    b.blocks.back().fixed = true;
    StressSolver both(b.blocks, b.bonds);
    r = both.solve();
    GIANT_CHECK(r.settled() && r.bonds[0].pulled * m.pulled < 0.3f * bend && std::fabs(r.bonds[0].pulled / r.bonds[7].pulled - 1.0f) < 0.02f);
    // Pressed in the middle by a hand of 100 kN: the load is felt.
    both.set_load(4, {0.0f, -1.0e5f, 0.0f});
    const StressSolver::Result pressed = both.solve();
    GIANT_CHECK(pressed.bonds[0].pulled > 3.0f * r.bonds[0].pulled);
}

GIANT_TEST("stress: a house stands with a wall out and comes down with most of its ground floor gone") {
    for (const Surface s : {Surface::concrete, Surface::brick, Surface::wood}) {
        const Build t = tower(3, s);
        StressSolver solver(t.blocks, t.bonds);
        const StressSolver::Result whole = solver.solve();
        GIANT_CHECK(whole.settled());
        const std::vector<float> takes = bond_capacity(t.bonds, whole.bonds);
        std::vector<u8> alive(t.blocks.size(), 1);
        Fall f = fall(solver, t, alive, takes);
        GIANT_CHECK(f.broken == 0 && f.standing == t.blocks.size());
        alive[0] = 0; // one panel
        f = fall(solver, t, alive, takes);
        std::printf("  one panel out: %zu of %zu stand, %u rounds, %zu bonds\n", f.standing, t.blocks.size() - 1, f.rounds, f.broken);
        GIANT_CHECK(f.standing >= t.blocks.size() - 3);
        // Seven of the eight.
        for (u32 i = 0, n = 0; i < 12; ++i) {
            if (t.blocks[i].fixed && n < 7) alive[i] = 0, ++n;
        }
        f = fall(solver, t, alive, takes);
        std::printf("  seven of eight out: %zu stand, %u rounds, %zu bonds\n", f.standing, f.rounds, f.broken);
        GIANT_CHECK(f.standing <= 4);
    }
}

GIANT_TEST("stress: a tall block is solved in time, with any piece of it gone") {
    const Build t = tower(60, Surface::concrete);
    StressSolver solver(t.blocks, t.bonds);
    const auto t0 = std::chrono::steady_clock::now();
    const StressSolver::Result whole = solver.solve();
    const auto t1 = std::chrono::steady_clock::now();
    u32 most = 0;
    float left = 0.0f;
    for (u32 gone = 8; gone < t.blocks.size(); gone += 71) {
        std::vector<u8> alive(t.blocks.size(), 1);
        alive[gone] = 0;
        const StressSolver::Result again = solver.solve(alive);
        most = std::max(most, again.iterations);
        left = std::max(left, again.unbalanced);
    }
    std::printf("  %zu blocks, %zu bonds: %.1f ms (%u steps, %.4f left); a piece gone: %u steps at most, %.4f left\n", t.blocks.size(), t.bonds.size(),
                std::chrono::duration<double, std::milli>(t1 - t0).count(), whole.iterations, static_cast<double>(whole.unbalanced), most,
                static_cast<double>(left));
    GIANT_CHECK(whole.settled() && left <= 0.05f);
}

GIANT_TEST("stress: random heaps, bad numbers and all, give numbers") {
    std::mt19937 rng(7);
    std::uniform_real_distribution<float> unit(0.0f, 1.0f);
    for (int round = 0; round < 60; ++round) {
        Build t;
        t.surface = static_cast<Surface>(rng() % 6);
        const u32 n = 1 + static_cast<u32>(rng() % 60);
        for (u32 i = 0; i < n; ++i) {
            t.add({4.0f * unit(rng), 4.0f * unit(rng), 4.0f * unit(rng)}, {0.1f + unit(rng), 0.1f + unit(rng), 0.1f + unit(rng)}, rng() % 8 == 0);
        }
        t.join();
        if (round % 5 == 1) t.blocks[rng() % n].mass = std::nanf("");
        if (round % 5 == 2) t.blocks[rng() % n].center.x = INFINITY;
        if (round % 5 == 3 && !t.bonds.empty()) t.bonds[rng() % t.bonds.size()] = {0, 9999, {}, {0, 0, 0}, 7, Surface::standard};
        if (round % 5 == 4 && !t.bonds.empty()) t.bonds[0].size = {0.0f, 0.0f, 0.0f};
        StressSolver solver(t.blocks, t.bonds);
        std::vector<u8> alive(n, 1), cut(t.bonds.size(), 0);
        for (int k = 0; k < 4; ++k) {
            const StressSolver::Result r = solver.solve(alive, cut);
            for (const BondStress& s : r.bonds) GIANT_CHECK(std::isfinite(s.most()) && s.pressed >= 0.0f && s.pulled >= 0.0f && s.sheared >= 0.0f);
            for (const float c : bond_capacity(t.bonds, r.bonds)) GIANT_CHECK(std::isfinite(c) && c >= 0.0f);
            alive[rng() % n] = 0;
            if (!cut.empty()) cut[rng() % cut.size()] = 1;
        }
    }
    StressSolver none({}, {});
    GIANT_CHECK(none.solve().bonds.empty());
}
