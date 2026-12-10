// Loose ground that slumps (core/ground_slump.h): a crater's wall slides
// to the slope it holds, flatter under water, not a crumb made or lost;
// ground that is not loose, the border and missing ground stay.
#include "giant/core/ground_slump.h"

#include "giant_test.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <numeric>
#include <vector>

using namespace giant;

namespace {

constexpr u32 k_n = 48;

// Flat ground at 0 with a pit 3 m deep and 8 m across, its walls upright; the pit's cells
// loose, the rest free to be.
struct Pit {
    std::vector<float> bed = std::vector<float>(k_n * k_n, 0.0f);
    std::vector<float> depth = std::vector<float>(k_n * k_n, 0.0f);
    std::vector<u8> loose = std::vector<u8>(k_n * k_n, k_ground_free);
    std::vector<float> scratch;
    Pit() {
        for (u32 j = 20; j < 28; ++j) {
            for (u32 i = 20; i < 28; ++i) {
                bed[j * k_n + i] = -3.0f;
                loose[j * k_n + i] = k_ground_loose;
            }
        }
    }
    double sum() const { return std::accumulate(bed.begin(), bed.end(), 0.0); }
    // The steepest pair side by side (rise over run).
    float steepest() const {
        float most = 0.0f;
        for (u32 j = 0; j < k_n; ++j) {
            for (u32 i = 0; i + 1 < k_n; ++i) {
                most = std::max(most, std::abs(bed[j * k_n + i] - bed[j * k_n + i + 1]));
                most = std::max(most, std::abs(bed[i * k_n + j] - bed[(i + 1) * k_n + j]));
            }
        }
        return most;
    }
    int settle(const GroundSlumpSettings& s, u32 border = 0) {
        int passes = 0;
        while (passes < 2000 && slump_ground(k_n, k_n, 1.0f, bed, depth, loose, border, s, scratch) > 0.0) {
            ++passes;
        }
        return passes;
    }
};

} // namespace

GIANT_TEST("ground slump: a dry pit's upright walls slide to the slope dry ground holds, its "
           "volume kept; flat and gentle ground never moves") {
    Pit pit;
    const GroundSlumpSettings s;
    const double before = pit.sum();
    GIANT_CHECK(pit.steepest() == 3.0f);
    const int passes = pit.settle(s);
    GIANT_CHECK(passes > 5 && passes < 2000);
    GIANT_CHECK(pit.steepest() <= s.dry_slope + s.least + 1.0e-4f);
    GIANT_CHECK(std::abs(pit.sum() - before) < 1.0e-2);
    // Shallower at the foot of the wall, and wider: the rim has slid in.
    GIANT_CHECK(pit.bed[24 * k_n + 20] > -2.9f && pit.bed[24 * k_n + 20] < -0.5f);
    GIANT_CHECK(pit.bed[24 * k_n + 18] < -0.1f && pit.loose[24 * k_n + 18] == k_ground_loose);
    GIANT_CHECK(pit.bed[24 * k_n + 5] == 0.0f && pit.loose[24 * k_n + 5] == k_ground_free);
    // At rest: another pass moves nothing and returns 0.
    const std::vector<float> rest = pit.bed;
    GIANT_CHECK(slump_ground(k_n, k_n, 1.0f, pit.bed, pit.depth, pit.loose, 0, s, pit.scratch) == 0.0);
    GIANT_CHECK(pit.bed == rest);
    // A gentle loose slope (0.3) holds.
    std::vector<float> ramp(k_n * k_n);
    for (u32 c = 0; c < k_n * k_n; ++c) ramp[c] = 0.3f * static_cast<float>(c % k_n);
    std::vector<u8> all(k_n * k_n, k_ground_loose);
    GIANT_CHECK(slump_ground(k_n, k_n, 1.0f, ramp, {}, all, 0, s, pit.scratch) == 0.0);
}

GIANT_TEST("ground slump: under water the walls slide flatter and further than dry") {
    const GroundSlumpSettings s;
    Pit dry, wet;
    for (u32 c = 0; c < k_n * k_n; ++c) {
        wet.depth[c] = std::max(-0.2f - wet.bed[c], 0.0f); // standing 20 cm under the rim
    }
    dry.settle(s);
    // (The water over each cell as it slides: its level stays.)
    int passes = 0;
    while (passes++ < 2000) {
        for (u32 c = 0; c < k_n * k_n; ++c) wet.depth[c] = std::max(-0.2f - wet.bed[c], 0.0f);
        if (slump_ground(k_n, k_n, 1.0f, wet.bed, wet.depth, wet.loose, 0, s, wet.scratch) == 0.0) break;
    }
    GIANT_CHECK(passes < 2000);
    // Under the water nothing steeper than the wet slope; the slid ground reaches further in.
    float steepest_wet = 0.0f;
    for (u32 j = 0; j < k_n; ++j) {
        for (u32 i = 0; i + 1 < k_n; ++i) {
            const u32 a = j * k_n + i, b = a + 1;
            if (wet.depth[a] > s.wet_depth || wet.depth[b] > s.wet_depth) {
                steepest_wet = std::max(steepest_wet, std::abs(wet.bed[a] - wet.bed[b]));
            }
        }
    }
    GIANT_CHECK(steepest_wet <= s.wet_slope + s.least + 1.0e-4f);
    std::printf("[info] ground slump: two metres in from the pit's wall %.2f m dry, %.2f m under water (%d passes)\n",
                static_cast<double>(dry.bed[24 * k_n + 22]), static_cast<double>(wet.bed[24 * k_n + 22]), passes);
    GIANT_CHECK(wet.bed[24 * k_n + 22] > dry.bed[24 * k_n + 22] + 0.1f);
    GIANT_CHECK(std::abs(wet.sum() - dry.sum()) < 2.0e-2);
}

GIANT_TEST("ground slump: ground that is not loose, the border and missing ground stay as they are") {
    const GroundSlumpSettings s;
    {
        // A cliff with nothing loose (all free, or all fixed): stays.
        Pit pit;
        std::fill(pit.loose.begin(), pit.loose.end(), k_ground_free);
        GIANT_CHECK(pit.settle(s) == 0 && pit.steepest() == 3.0f);
        std::fill(pit.loose.begin(), pit.loose.end(), k_ground_fixed);
        GIANT_CHECK(pit.settle(s) == 0 && pit.steepest() == 3.0f);
    }
    {
        // Fixed ground from two cells west of the pit: the slide stops there, that ground as
        // it was however steep the step left against it; the east side slides as far as it will.
        Pit pit;
        for (u32 j = 0; j < k_n; ++j) {
            for (u32 i = 0; i < 18; ++i) pit.loose[j * k_n + i] = k_ground_fixed;
        }
        GIANT_CHECK(pit.settle(s) > 0);
        for (u32 j = 0; j < k_n; ++j) {
            for (u32 i = 0; i < 18; ++i) GIANT_CHECK(pit.bed[j * k_n + i] == 0.0f);
        }
        GIANT_CHECK(pit.bed[24 * k_n + 19] < -0.1f && pit.bed[24 * k_n + 28] < -0.1f);
    }
    {
        // Only a box of it looked at: nothing outside the box moves, and what is in it keeps
        // its volume.
        Pit pit;
        const std::vector<float> before = pit.bed;
        const double sum = pit.sum();
        const GroundSlumpBox box{22, 10, 40, 40};
        int passes = 0;
        while (passes++ < 2000 &&
               slump_ground(k_n, k_n, 1.0f, pit.bed, pit.depth, pit.loose, 0, s, pit.scratch, box) > 0.0) {
        }
        GIANT_CHECK(passes > 5 && passes < 2000);
        for (u32 j = 0; j < k_n; ++j) {
            for (u32 i = 0; i < k_n; ++i) {
                if (i < 22 || i > 40 || j < 10 || j > 40) {
                    GIANT_CHECK(pit.bed[j * k_n + i] == before[j * k_n + i]);
                }
            }
        }
        GIANT_CHECK(pit.bed[24 * k_n + 28] < -0.1f && std::abs(pit.sum() - sum) < 1.0e-2);
    }
    {
        // A slope that lay steep at rest (1.2 all the way) holds that steep: a notch cut in it
        // slides only where it made the slope steeper than it was.
        std::vector<float> rest(k_n * k_n), bed(k_n * k_n), scratch;
        std::vector<u8> loose(k_n * k_n, k_ground_free);
        for (u32 c = 0; c < k_n * k_n; ++c) rest[c] = bed[c] = 1.2f * static_cast<float>(c % k_n);
        for (u32 j = 20; j < 28; ++j) {
            for (u32 i = 22; i < 26; ++i) {
                bed[j * k_n + i] -= 2.0f;
                loose[j * k_n + i] = k_ground_loose;
            }
        }
        int passes = 0;
        while (passes++ < 4000 &&
               slump_ground(k_n, k_n, 1.0f, bed, {}, loose, 0, s, scratch, {}, rest) > 0.0) {
        }
        GIANT_CHECK(passes > 5 && passes < 4000);
        double moved_far = 0.0, moved_near = 0.0;
        for (u32 j = 0; j < k_n; ++j) {
            for (u32 i = 0; i < k_n; ++i) {
                const double moved = std::abs(static_cast<double>(bed[j * k_n + i] - rest[j * k_n + i]));
                // (Well to its sides. Up and down the slope it goes on, ever thinner: ground at
                // the very slope it holds gives way above a cut and sheds what lands on it; the
                // caller's free ground is what ends that.)
                const bool far = j < 8 || j > 40;
                (far ? moved_far : moved_near) = std::max(far ? moved_far : moved_near, moved);
            }
        }
        std::printf("[info] ground slump: a notch in a steep slope: %.2f m moved by it, %.3f m well aside (%d passes)\n", moved_near, moved_far, passes);
        GIANT_CHECK(moved_near > 0.3 && moved_far < 0.01);
        // (Without its rest it would all slide to 0.8.)
        std::vector<float> all = rest;
        std::vector<u8> every(k_n * k_n, k_ground_loose);
        GIANT_CHECK(slump_ground(k_n, k_n, 1.0f, all, {}, every, 0, s, scratch) > 0.0);
        all = rest;
        GIANT_CHECK(slump_ground(k_n, k_n, 1.0f, all, {}, every, 0, s, scratch, {}, rest) == 0.0);
    }
    {
        // Settings that are no numbers, or under 0: as the defaults (never uphill, never stuck).
        Pit pit;
        GroundSlumpSettings bad;
        bad.share = std::nanf("");
        bad.least = -1.0f;
        bad.wet_depth = std::nanf("");
        bad.dry_slope = std::nanf("");
        for (int pass = 0; pass < 400; ++pass) {
            slump_ground(k_n, k_n, 1.0f, pit.bed, pit.depth, pit.loose, 0, bad, pit.scratch);
        }
        GIANT_CHECK(pit.steepest() <= s.dry_slope + 1.0e-2f);
        for (const float h : pit.bed) GIANT_CHECK(h <= 1.0e-4f && h >= -3.0f - 1.0e-4f);
    }
    {
        // A border reaching the pit's rim all round: nothing moves; a cell narrower, it does,
        // and the border's cells are as they were.
        Pit pit;
        GIANT_CHECK(pit.settle(s, 20) == 0 && pit.steepest() == 3.0f);
        const std::vector<float> before = pit.bed;
        GIANT_CHECK(pit.settle(s, 19) > 0);
        for (u32 j = 0; j < k_n; ++j) {
            for (u32 i = 0; i < 19; ++i) {
                GIANT_CHECK(pit.bed[j * k_n + i] == before[j * k_n + i]);
                GIANT_CHECK(pit.bed[i * k_n + j] == before[i * k_n + j]);
            }
        }
        GIANT_CHECK(pit.bed[24 * k_n + 19] < -0.1f); // (the rim's own cell slid in)
    }
    {
        // No ground beside the pit (and a hole in it that is not a number): never given to.
        Pit pit;
        for (u32 j = 0; j < k_n; ++j) pit.bed[j * k_n + 29] = 1.0e6f;
        pit.bed[24 * k_n + 22] = std::nanf("");
        pit.settle(s);
        for (u32 j = 0; j < k_n; ++j) GIANT_CHECK(pit.bed[j * k_n + 29] == 1.0e6f);
        GIANT_CHECK(std::isnan(pit.bed[24 * k_n + 22]));
    }
}
