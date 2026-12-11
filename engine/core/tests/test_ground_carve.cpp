// Fast water carries ground (core/ground_carve.h): even flow changes
// nothing, water speeding up cuts its bed and slowing builds it, slow and
// shallow water and fixed ground do nothing, and over free ground the
// ground's volume is kept.
#include "giant/core/ground_carve.h"

#include "giant_test.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <numeric>
#include <vector>

using namespace giant;

namespace {

constexpr u32 k_n = 40;

struct Bed {
    std::vector<float> bed = std::vector<float>(k_n * k_n, 0.0f);
    std::vector<float> depth = std::vector<float>(k_n * k_n, 1.0f);
    std::vector<float> vx = std::vector<float>(k_n * k_n, 0.0f);
    std::vector<float> vz = std::vector<float>(k_n * k_n, 0.0f);
    std::vector<u8> loose = std::vector<u8>(k_n * k_n, k_ground_free);
    std::vector<float> total = std::vector<float>(k_n * k_n, 0.0f);
    std::vector<float> moved;
    GroundCarveScratch scratch;
    double pass(const GroundCarveSettings& s = {}, float seconds = 0.125f, GroundSlumpBox box = {}) {
        return carve_ground(k_n, k_n, 1.0f, seconds, bed, depth, vx, vz, loose, 1, s, total, moved, scratch, box);
    }
    double sum() const { return std::accumulate(bed.begin(), bed.end(), 0.0); }
};

} // namespace

GIANT_TEST("ground carve: water flowing evenly, however fast, changes nothing; nor does slow or "
           "shallow water") {
    Bed even;
    std::fill(even.vx.begin(), even.vx.end(), 4.0f);
    std::fill(even.vz.begin(), even.vz.end(), -2.0f);
    GIANT_CHECK(even.pass() == 0.0 && even.sum() == 0.0);
    // Slow water with a jump in speed: nothing (under still_speed on both sides).
    Bed slow;
    for (u32 c = 0; c < k_n * k_n; ++c) slow.vx[c] = c % k_n < 20 ? 0.3f : 0.9f;
    GIANT_CHECK(slow.pass() == 0.0);
    // Fast, but a film: nothing.
    Bed film;
    for (u32 c = 0; c < k_n * k_n; ++c) film.vx[c] = c % k_n < 20 ? 2.0f : 4.0f;
    std::fill(film.depth.begin(), film.depth.end(), 0.02f);
    GIANT_CHECK(film.pass() == 0.0);
}

GIANT_TEST("ground carve: where the water speeds up its bed is cut, where it slows it builds up, "
           "as much built as cut; a cell gives up 10 cm a second at most and still as much is built as cut") {
    // Flowing +x: 1.5 m/s, 3.5 m/s through the middle (x 15 to 24), 1.5 m/s again.
    Bed b;
    for (u32 c = 0; c < k_n * k_n; ++c) b.vx[c] = (c % k_n >= 15 && c % k_n < 25) ? 3.5f : 1.5f;
    GroundCarveSettings s;
    s.most = 1.0f; // (not reached)
    const double moved = b.pass(s);
    GIANT_CHECK(moved > 0.0);
    // Cut where it speeds up (the first fast cell: more leaves than comes), built where it
    // slows (the first slow cell after); between and beyond, nothing.
    const u32 row = 20 * k_n;
    GIANT_CHECK(b.bed[row + 15] < 0.0f && b.bed[row + 25] > 0.0f);
    GIANT_CHECK(b.bed[row + 14] == 0.0f && b.bed[row + 20] == 0.0f && b.bed[row + 26] == 0.0f);
    GIANT_CHECK(b.loose[row + 15] == k_ground_loose && b.loose[row + 20] == k_ground_free);
    // 0.02 x (2.5^2 - 0.5^2) = 0.12 m^2/s more leaves the cell than comes: 1.5 cm in an eighth of a second.
    GIANT_CHECK(std::abs(b.bed[row + 15] + 0.015f) < 1.0e-4f && std::abs(b.bed[row + 25] - 0.015f) < 1.0e-4f);
    GIANT_CHECK(std::abs(b.sum()) < 1.0e-3);
    // As it is usually: the fast water gives up 10 cm a second at most (1.25 cm here), what
    // comes to the cut cell from the slow water before it as it was.
    Bed usual;
    usual.vx = b.vx;
    usual.pass();
    GIANT_CHECK(std::abs(usual.bed[row + 15] + 0.0125f - 0.000625f) < 1.0e-5f &&
                std::abs(usual.bed[row + 25] + usual.bed[row + 15]) < 1.0e-6f && std::abs(usual.sum()) < 1.0e-3);
    GIANT_CHECK(usual.total[row + 15] == usual.bed[row + 15]);
    Bed lng;
    lng.vx = b.vx;
    lng.pass({}, 1.0f);
    GIANT_CHECK(lng.bed[row + 15] >= -0.1f && lng.bed[row + 15] < -0.09f && std::abs(lng.sum()) < 1.0e-3);
    // The other way (flowing -x), and along z: the same, turned.
    Bed back;
    for (u32 c = 0; c < k_n * k_n; ++c) back.vx[c] = (c % k_n >= 15 && c % k_n < 25) ? -3.5f : -1.5f;
    back.pass(s);
    GIANT_CHECK(back.bed[row + 24] < 0.0f && back.bed[row + 14] > 0.0f && std::abs(back.sum()) < 1.0e-3);
    Bed north;
    for (u32 c = 0; c < k_n * k_n; ++c) north.vz[c] = (c / k_n >= 15 && c / k_n < 25) ? 3.5f : 1.5f;
    north.pass(s);
    GIANT_CHECK(north.bed[15 * k_n + 20] < 0.0f && north.bed[25 * k_n + 20] > 0.0f);
}

GIANT_TEST("ground carve: fixed ground, the border, missing ground and cells outside the box "
           "never change; what fast water brings out of fixed ground it brings as it carries") {
    Bed b;
    for (u32 c = 0; c < k_n * k_n; ++c) {
        b.vx[c] = (c % k_n >= 15 && c % k_n < 25) ? 3.5f : 1.5f;
        if (c % k_n < 17) b.loose[c] = k_ground_fixed; // (the speeding-up side is fixed)
    }
    b.bed[20 * k_n + 25] = 1.0e6f; // (a hole in the ground where it would build)
    const std::vector<float> before = b.bed;
    GIANT_CHECK(b.pass() > 0.0);
    for (u32 j = 0; j < k_n; ++j) {
        for (u32 i = 0; i < 17; ++i) GIANT_CHECK(b.bed[j * k_n + i] == before[j * k_n + i]);
        GIANT_CHECK(b.bed[j * k_n] == 0.0f && b.bed[j * k_n + k_n - 1] == 0.0f);
    }
    GIANT_CHECK(b.bed[20 * k_n + 25] == 1.0e6f && b.bed[21 * k_n + 25] > 0.0f);
    // Free ground just inside the fast stretch, fed by fixed ground as fast: nothing to cut.
    GIANT_CHECK(b.bed[20 * k_n + 17] == 0.0f);
    // A box: only inside it.
    Bed boxed;
    boxed.vx = b.vx;
    boxed.pass({}, 0.125f, GroundSlumpBox{20, 10, 30, 30});
    GIANT_CHECK(boxed.bed[20 * k_n + 15] == 0.0f && boxed.bed[20 * k_n + 25] > 0.0f &&
                boxed.bed[5 * k_n + 25] == 0.0f);
    // Settings that are no numbers: as the defaults.
    Bed odd;
    odd.vx = b.vx;
    GroundCarveSettings bad;
    bad.carry = std::nanf("");
    bad.most = -1.0f;
    bad.least = 0.0f;
    bad.still_speed = std::nanf("");
    bad.deepest = std::nanf("");
    odd.pass(bad);
    for (float h : odd.bed) GIANT_CHECK(std::isfinite(h) && std::abs(h) <= 1.3e-4f); // (most: its least, 1 mm a second)
}

GIANT_TEST("ground carve: over free ground the volume is kept whatever the water does, clamped or not; "
           "ground is not built on dry cells; a cell is cut and built on `deepest` in all at most") {
    // Water turning and changing speed all over the middle, still near the border (nothing
    // crosses into the river beyond), with dry and shallow patches and speeds that are no numbers.
    Bed b;
    for (u32 j = 4; j < k_n - 4; ++j) {
        for (u32 i = 4; i < k_n - 4; ++i) {
            const usize c = j * k_n + i;
            b.vx[c] = 4.0f * std::sin(0.7f * static_cast<float>(i) + 0.3f * static_cast<float>(j));
            b.vz[c] = 5.0f * std::cos(0.4f * static_cast<float>(i) - 0.9f * static_cast<float>(j));
            if ((i * 7 + j * 3) % 11 == 0) b.depth[c] = 0.0f;
            if ((i * 5 + j) % 13 == 0) b.depth[c] = 0.03f;
            if ((i + j * 9) % 29 == 0) b.vx[c] = std::nanf("");
            if ((i * 3 + j) % 31 == 0) b.vz[c] = 3.0e38f;
        }
    }
    GroundCarveSettings s;
    s.deepest = 0.3f;
    double moved = 0.0;
    for (int pass = 0; pass < 60; ++pass) {
        moved += b.pass(s, pass % 2 == 0 ? 0.125f : 1.0f);
        GIANT_CHECK(std::abs(b.sum()) < 2.0e-2); // (of some hundred cubic metres moved: rounding)
    }
    GIANT_CHECK(moved > 50.0);
    for (u32 c = 0; c < k_n * k_n; ++c) {
        GIANT_CHECK(std::isfinite(b.bed[c]) && b.bed[c] == b.total[c]);
        // (Cut no more than deepest; built on until it has deepest, so one pass's worth over: 4 sides.)
        GIANT_CHECK(b.bed[c] >= -0.3f - 1.0e-4f && b.bed[c] <= 0.3f + 0.4f);
        if (b.depth[c] <= s.wet_depth) GIANT_CHECK(b.bed[c] == 0.0f); // (neither carries nor takes)
    }
    // Fast water running at a dry bank: the bank is not built on, the wet cell before it keeps its own.
    Bed bank;
    std::fill(bank.vx.begin(), bank.vx.end(), 3.0f);
    for (u32 c = 0; c < k_n * k_n; ++c) {
        if (c % k_n >= 20) bank.depth[c] = 0.0f;
    }
    bank.pass();
    GIANT_CHECK(bank.bed[20 * k_n + 20] == 0.0f && bank.bed[20 * k_n + 19] > 0.0f);
    // A fixed bank the same: it swallows nothing.
    Bed fixed_bank;
    fixed_bank.vx = bank.vx;
    fixed_bank.depth = bank.depth;
    for (u32 c = 0; c < k_n * k_n; ++c) {
        if (c % k_n >= 20) fixed_bank.loose[c] = k_ground_fixed;
    }
    fixed_bank.pass();
    GIANT_CHECK(fixed_bank.bed[20 * k_n + 20] == 0.0f && fixed_bank.bed[20 * k_n + 19] == bank.bed[20 * k_n + 19]);
    // Water gently speeding up through the speed at which it starts to carry: no cell cut far
    // more than the next (no trench where the load first counts).
    Bed ramp;
    for (u32 c = 0; c < k_n * k_n; ++c) ramp.vx[c] = 1.0f + 0.02f * static_cast<float>(c % k_n);
    for (int pass = 0; pass < 120; ++pass) ramp.pass({}, 0.5f);
    for (u32 i = 3; i < k_n - 3; ++i) {
        GIANT_CHECK(std::abs(ramp.bed[20 * k_n + i] - ramp.bed[20 * k_n + i + 1]) < 0.01f);
    }
    // `deepest` under what a pass may take: even water still changes nothing in a tight box.
    Bed shallow;
    std::fill(shallow.vx.begin(), shallow.vx.end(), 4.0f);
    GroundCarveSettings thin;
    thin.deepest = 0.02f;
    GIANT_CHECK(shallow.pass(thin, 1.0f, GroundSlumpBox{12, 12, 20, 20}) == 0.0);
    // A box tight inside free ground in even flow, called as the wake calls it: nothing at its edge.
    Bed tight;
    std::fill(tight.vx.begin(), tight.vx.end(), 3.0f);
    std::fill(tight.vz.begin(), tight.vz.end(), 1.0f);
    GIANT_CHECK(tight.pass({}, 0.5f, GroundSlumpBox{12, 12, 20, 20}) == 0.0 && tight.sum() == 0.0);
}
