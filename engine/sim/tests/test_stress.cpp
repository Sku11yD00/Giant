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

GIANT_TEST("stress: how far out a block hangs is measured level from what stands, and what may is set by the whole thing") {
    // A column of four, an arm of six out from its top, and a hanger under the arm's end.
    Build b;
    for (int y = 0; y < 4; ++y) b.add({0.0f, 0.5f + static_cast<float>(y), 0.0f}, {1.0f, 1.0f, 1.0f}, y == 0);
    for (int x = 1; x <= 6; ++x) b.add({static_cast<float>(x), 3.5f, 0.0f}, {1.0f, 1.0f, 1.0f});
    const u32 hanger = b.add({6.0f, 2.5f, 0.0f}, {1.0f, 1.0f, 1.0f});
    const u32 on = b.add({2.0f, 4.5f, 0.0f}, {1.0f, 1.0f, 1.0f}); // (stands on the arm: no further out than it)
    b.join();
    const std::vector<float> whole = overhang(b.blocks, b.bonds);
    for (int y = 0; y < 4; ++y) GIANT_CHECK(whole[static_cast<usize>(y)] == 0.0f);
    for (int x = 1; x <= 6; ++x) GIANT_CHECK(std::fabs(whole[static_cast<usize>(3 + x)] - static_cast<float>(x)) < 1e-4f);
    GIANT_CHECK(std::fabs(whole[hanger] - 6.0f) < 1e-4f && std::fabs(whole[on] - 2.0f) < 1e-4f);
    // What may: concrete's 4 m, or a quarter more than it did whole; half as much built shoddy.
    const std::vector<float> may = may_hang(b.blocks, b.bonds, whole);
    GIANT_CHECK(may[0] == 4.0f && may[5] == 4.0f && std::fabs(may[9] - 7.5f) < 1e-4f);
    GIANT_CHECK(may_hang(b.blocks, b.bonds, whole, 0.5f)[0] == 2.0f && may_hang(b.blocks, b.bonds, whole, 0.5f)[5] == 2.5f);
    std::vector<float> holds(b.bonds.size(), 2.0f);
    GIANT_CHECK(may_hang(b.blocks, b.bonds, whole, 1.0f, holds)[0] == 8.0f);
    // The column's second block gone: all above hangs by nothing (it falls: no measure). A second
    // column under the arm's end and the first cut off its foot: the arm is measured from the new one.
    std::vector<u8> alive(b.blocks.size(), 1);
    alive[1] = 0;
    const std::vector<float> off = overhang(b.blocks, b.bonds, alive);
    GIANT_CHECK(off[0] == 0.0f && off[1] >= k_hangs_free && off[3] >= k_hangs_free && off[9] >= k_hangs_free);
    Build c = b;
    c.bonds.clear();
    c.add({6.0f, 1.5f, 0.0f}, {1.0f, 1.0f, 1.0f});
    c.add({6.0f, 0.5f, 0.0f}, {1.0f, 1.0f, 1.0f}, true);
    c.join();
    alive.assign(c.blocks.size(), 1);
    alive[1] = 0;
    const std::vector<float> other = overhang(c.blocks, c.bonds, alive);
    GIANT_CHECK(other[hanger] == 0.0f && other[9] == 0.0f && std::fabs(other[4] - 5.0f) < 1e-4f && std::fabs(other[3] - 6.0f) < 1e-4f);
    GIANT_CHECK(std::fabs(other[2] - 6.0f) < 1e-4f); // (under the arm's root: measured level, not along the way)
    // A cut contact is no way; and lying on its side, down along x, the arm is a column on the hanger's side.
    std::vector<u8> cut(c.bonds.size(), 0);
    for (usize k = 0; k < c.bonds.size(); ++k) {
        const StressBond& j = c.bonds[k];
        if ((j.a == 8 && j.b == 9) || (j.a == 9 && j.b == 8)) cut[k] = 1;
    }
    GIANT_CHECK(overhang(c.blocks, c.bonds, {}, cut)[8] == 5.0f);
    // One that gave and still bears: what lies on it stands, what hung by it does not.
    for (u8& k : cut) k = k_cracked;
    const std::vector<float> cracked = overhang(c.blocks, c.bonds, {}, cut);
    GIANT_CHECK(cracked[2] == 0.0f && cracked[3] == 0.0f && cracked[9] == 0.0f && cracked[5] >= k_hangs_free);
    std::fill(cut.begin(), cut.end(), k_parted);
    GIANT_CHECK(overhang(c.blocks, c.bonds, {}, cut)[2] >= k_hangs_free);
    // And only what lies well on it: a slab with its edge on a wall, its middle 2 m out, hangs by nothing.
    const std::vector<StressBlock> lap{{{0.0f, 0.5f, 0.0f}, 1000.0f, true, {}}, {{2.2f, 1.1f, 0.0f}, 2000.0f, false, {}}};
    const std::vector<StressBond> edge{{0, 1, {0.25f, 1.0f, 0.0f}, {0.1f, 0.0f, 1.0f}, 1, Surface::concrete}};
    GIANT_CHECK(overhang(lap, edge)[1] == 0.0f && overhang(lap, edge, {}, std::vector<u8>{k_cracked})[1] >= k_hangs_free);
    const std::vector<float> side = overhang(b.blocks, b.bonds, {}, {}, {-9.81f, 0.0f, 0.0f});
    GIANT_CHECK(side[0] == 0.0f && std::fabs(side[1] - 1.0f) < 1e-4f && std::fabs(side[3] - 3.0f) < 1e-4f && std::fabs(side[9] - 3.0f) < 1e-4f);
    // Nothing, no weight, bad numbers: an answer, nothing read past its end.
    GIANT_CHECK(overhang({}, {}).empty());
    GIANT_CHECK(overhang(b.blocks, b.bonds, {}, {}, {})[0] >= k_hangs_free);
    std::vector<StressBond> bad = b.bonds;
    bad.push_back({0, 0, {}, {1, 1, 1}, 1, Surface::concrete});
    Build nan = b;
    nan.blocks[5].center.x = std::nanf("");
    const std::vector<float> odd = overhang(nan.blocks, bad);
    GIANT_CHECK(odd.size() == b.blocks.size() && odd[0] == 0.0f);
    GIANT_CHECK(may_hang(nan.blocks, bad, odd).size() == b.blocks.size());
    // Bonds to blocks that are not there, a way through that is none, lists too short: read as far as they go.
    bad.push_back({2, 400, {}, {1, 1, 1}, 1, Surface::concrete});
    bad.push_back({900, 3, {}, {1, 1, 1}, 1, Surface::concrete});
    bad.push_back({4, 5, {}, {1, 1, 1}, 7, Surface::concrete});
    const std::vector<u8> few(3, 1), cut_few(2, 1);
    const std::vector<float> short_of = overhang(b.blocks, bad, few, cut_few);
    GIANT_CHECK(short_of.size() == b.blocks.size() && short_of[0] == 0.0f && short_of[3] >= k_hangs_free && short_of[9] >= k_hangs_free);
    GIANT_CHECK(may_hang(b.blocks, bad, short_of).size() == b.blocks.size());
}

GIANT_TEST("stress: what is a little past what it may hang stays, unless it hangs with what is far past it") {
    std::vector<StressBond> row;
    for (u32 i = 0; i + 1 < 6; ++i) row.push_back({i, i + 1, {}, {0.0f, 1.0f, 1.0f}, 0, Surface::concrete});
    const std::vector<float> may(6, 4.0f);
    using Far = std::vector<u8>;
    GIANT_CHECK(hangs_too_far(row, std::vector<float>{0.0f, 4.2f, 5.0f, 5.4f, 5.0f, 0.0f}, may) == (Far{0, 0, 0, 0, 0, 0}));
    GIANT_CHECK(hangs_too_far(row, std::vector<float>{0.0f, 4.2f, 5.0f, 5.6f, 4.3f, 0.0f}, may) == (Far{0, 0, 1, 1, 1, 0}));
    // (Another that is a little past it, parted from those by one that is not; one that nothing holds.)
    GIANT_CHECK(hangs_too_far(row, std::vector<float>{5.0f, 4.0f, 9.0f, k_hangs_free, 5.0f, 5.0f}, may) == (Far{0, 0, 1, 0, 0, 0}));
    GIANT_CHECK(hangs_too_far({}, {}, {}).empty() && hangs_too_far(row, std::vector<float>{9.0f, 9.0f}, {}) == (Far{0, 0}));
    GIANT_CHECK(hangs_too_far(row, std::vector<float>{0.0f, 5.0f, 9.0f, 5.0f, 5.0f, 0.0f}, may, std::vector<u8>{0, k_cracked, 0, k_parted}) == (Far{0, 0, 1, 1, 0, 0}));
    row.push_back({2, 99, {}, {0.0f, 1.0f, 1.0f}, 0, Surface::concrete});
    GIANT_CHECK(hangs_too_far(row, std::vector<float>{0.0f, 0.0f, 9.0f, 0.0f, 0.0f, 0.0f}, may) == (Far{0, 0, 1, 0, 0, 0}));
}

GIANT_TEST("stress: a bridge cut in the middle hangs no further than it may, one that loses a pier does") {
    // Two piers 12 m apart, a deck of 13 over them and a wall of two courses on the deck.
    Build b;
    for (const float x : {0.0f, 12.0f}) {
        for (int y = 0; y < 3; ++y) b.add({x, 0.5f + static_cast<float>(y), 0.0f}, {1.0f, 1.0f, 1.0f}, y == 0);
    }
    const u32 deck = static_cast<u32>(b.blocks.size());
    for (int x = 0; x <= 12; ++x) b.add({static_cast<float>(x), 3.5f, 0.0f}, {1.0f, 1.0f, 1.0f});
    for (int y = 0; y < 2; ++y) {
        for (int x = 0; x <= 12; ++x) b.add({static_cast<float>(x), 4.5f + static_cast<float>(y), 0.0f}, {1.0f, 1.0f, 1.0f});
    }
    b.join();
    const std::vector<float> whole = overhang(b.blocks, b.bonds);
    const std::vector<float> may = may_hang(b.blocks, b.bonds, whole);
    GIANT_CHECK(whole[deck] == 0.0f && whole[deck + 12] == 0.0f && std::fabs(whole[deck + 6] - 6.0f) < 1e-4f && std::fabs(may[deck + 6] - 7.5f) < 1e-4f);
    GIANT_CHECK(std::fabs(whole[deck + 13 + 6] - 6.0f) < 1e-4f); // (the wall on it: as far out as what it stands on)
    const auto far = [&](std::span<const u8> alive) {
        const std::vector<float> now = overhang(b.blocks, b.bonds, alive);
        usize n = 0;
        for (usize i = 0; i < now.size(); ++i) n += now[i] < k_hangs_free && now[i] > may[i] ? usize{1} : usize{0};
        return n;
    };
    // As built, and with its middle out (deck and wall): two arms of five, each no further out than before.
    std::vector<u8> alive(b.blocks.size(), 1);
    GIANT_CHECK(far(alive) == 0);
    for (int row = 0; row < 3; ++row) alive[deck + static_cast<u32>(13 * row + 6)] = 0;
    GIANT_CHECK(far(alive) == 0);
    // A pier out from under it: what is over 4 m (or a quarter further than as built) from the other goes,
    // the same every time it is measured.
    alive.assign(b.blocks.size(), 1);
    alive[1] = 0;
    const usize gone = far(alive);
    std::printf("  %zu of the deck and wall hang too far with a pier out\n", gone);
    GIANT_CHECK(gone >= 3 * 4 && gone <= 3 * 8 && far(alive) == gone);
    const std::vector<float> now = overhang(b.blocks, b.bonds, alive);
    GIANT_CHECK(now[deck + 12] == 0.0f && now[deck + 9] <= may[deck + 9] && now[deck] > may[deck]);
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
