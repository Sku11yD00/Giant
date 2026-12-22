// A lightning bolt's shape (src/bolt_shape.h): the same for the same strike,
// from its top to its foot, within its reach, its balls round its points.
#include "bolt_shape.h"
#include "giant_test.h"

#include <algorithm>
#include <cmath>
#include <cstdio>

using namespace giant;
using namespace giant::render;

GIANT_TEST("bolt shape: from top to foot, the same for the same seed, moved whole, its balls round its runs") {
    const DVec3 top{1000.0, 1500.0, -3000.0};
    const DVec3 foot{1200.0, 0.0, -3100.0};
    const DVec3 camera{10.0, 2.0, 5.0};
    const BoltShape a = bolt_shape(top, foot, 12345u, camera);
    const auto point = [](const BoltShape& s, u32 i) { return Vec3{s.points[i][0], s.points[i][1], s.points[i][2]}; };
    const Vec3 t{static_cast<float>(top.x - camera.x), static_cast<float>(top.y - camera.y), static_cast<float>(top.z - camera.z)};
    const Vec3 f{static_cast<float>(foot.x - camera.x), static_cast<float>(foot.y - camera.y), static_cast<float>(foot.z - camera.z)};
    GIANT_CHECK(length(point(a, 0) - t) < 0.01f && length(point(a, k_bolt_main - 1) - f) < 0.01f);
    const float len = length(f - t);
    float bent = 0.0f;
    for (u32 i = 0; i < k_bolt_points; ++i) {
        const Vec3 p = point(a, i);
        GIANT_CHECK(std::isfinite(p.x) && std::isfinite(p.y) && std::isfinite(p.z));
        // Within 0.45 of its length of the straight line's middle half... of the line itself.
        const Vec3 u = (f - t) * (1.0f / len);
        const float along = std::clamp(dot(p - t, u), 0.0f, len);
        const float off = length(p - (t + u * along));
        GIANT_CHECK(off <= 0.45f * len);
        if (i < k_bolt_main) bent = std::max(bent, off);
        // A channel's first point starts no segment; the main channel's are full, the side ones fainter and fading.
        const float w = a.points[i][3];
        GIANT_CHECK(length(p - Vec3{a.bound[0], a.bound[1], a.bound[2]}) <= a.bound[3] * 1.0001f + 0.01f); // (the ball round it all)
        if (i == 0 || (i >= k_bolt_main && (i - k_bolt_main) % k_bolt_branch == 0)) {
            GIANT_CHECK(w == 0.0f);
        } else if (i < k_bolt_main) {
            GIANT_CHECK(w == 1.0f);
        } else {
            GIANT_CHECK(w > 0.0f && w <= 0.3f);
        }
    }
    GIANT_CHECK(bent > 0.01f * len); // jagged, not a ruler's line
    GIANT_CHECK(a.bound[3] < 0.75f * len);
    // Crooked at every size (pictures: straight from knot to knot, a bolt 800 m off was a
    // ruler's zigzag): no straight piece longer than a twenty-fifth of it, and most joints turn.
    for (u32 c = 0; c < 1 + k_bolt_branches; ++c) {
        const u32 first = c == 0 ? 0 : k_bolt_main + (c - 1) * k_bolt_branch;
        const u32 count = c == 0 ? k_bolt_main : k_bolt_branch;
        u32 turns = 0;
        for (u32 i = first + 1; i < first + count; ++i) {
            const Vec3 u = point(a, i) - point(a, i - 1);
            GIANT_CHECK(length(u) > 0.0f && length(u) < 0.04f * len);
            if (i + 1 < first + count) {
                const Vec3 v = point(a, i + 1) - point(a, i);
                if (dot(u, v) < 0.996f * length(u) * length(v)) ++turns; // (over 5 degrees)
            }
        }
        GIANT_CHECK(turns * 10 >= (count - 2) * 7);
    }
    // Side channels leave the main one at one of its points, each at its own (pictures: two
    // from neighbouring points crossed, a small loop), and go their own ways.
    u32 left_at[k_bolt_branches] = {};
    for (u32 b = 0; b < k_bolt_branches; ++b) {
        bool joined = false;
        for (u32 i = 0; i < k_bolt_main; ++i) {
            if (length(point(a, k_bolt_main + b * k_bolt_branch) - point(a, i)) < 1e-3f) {
                joined = true;
                left_at[b] = i;
            }
        }
        GIANT_CHECK(joined);
        GIANT_CHECK(left_at[b] >= 3 * k_bolt_fine && left_at[b] <= 15 * k_bolt_fine);
        for (u32 o = 0; o < b; ++o) {
            GIANT_CHECK(left_at[b] != left_at[o]);
            const Vec3 end_b = point(a, k_bolt_main + b * k_bolt_branch + k_bolt_branch - 1) - point(a, left_at[b]);
            const Vec3 end_o = point(a, k_bolt_main + o * k_bolt_branch + k_bolt_branch - 1) - point(a, left_at[o]);
            // (To the side: with the downward part taken off, they point apart.)
            const Vec3 u = (f - t) * (1.0f / len);
            const Vec3 side_b = end_b - u * dot(end_b, u), side_o = end_o - u * dot(end_o, u);
            GIANT_CHECK(dot(side_b, side_o) < 0.8f * length(side_b) * length(side_o));
        }
    }
    // Each run's ball holds its seven points; every segment is in some run.
    bool in_run[k_bolt_points] = {};
    for (u32 r = 0; r < k_bolt_runs; ++r) {
        const u32 first = bolt_run_first(r);
        GIANT_CHECK(first + k_bolt_run <= k_bolt_points);
        const Vec3 mid{a.balls[r][0], a.balls[r][1], a.balls[r][2]};
        for (u32 i = first; i < first + k_bolt_run; ++i) {
            GIANT_CHECK(length(point(a, i) - mid) <= a.balls[r][3] * 1.0001f + 0.01f);
            if (i > first) {
                GIANT_CHECK(!in_run[i] && a.points[i][3] > 0.0f); // (a segment end, in one run only)
                in_run[i] = true;
            }
        }
        GIANT_CHECK(a.balls[r][3] < 0.25f * len);
    }
    for (u32 i = 0; i < k_bolt_points; ++i) GIANT_CHECK(in_run[i] == (a.points[i][3] > 0.0f));
    // The nearest point of the channel to the camera: no farther than any of its points, and a
    // camera beside the middle of a segment is as near as that, not as its ends.
    float nearest_point = 3.0e38f;
    for (u32 i = 0; i < k_bolt_points; ++i) nearest_point = std::min(nearest_point, length(point(a, i)));
    GIANT_CHECK(a.nearest > 0.0f && a.nearest <= nearest_point + 0.01f);
    {
        const Vec3 p0 = point(a, 10), p1 = point(a, 11);
        const Vec3 beside = (p0 + p1) * 0.5f + Vec3{3.0f, 0.0f, 4.0f};
        const DVec3 eye = camera + DVec3{static_cast<double>(beside.x), static_cast<double>(beside.y), static_cast<double>(beside.z)};
        const BoltShape close = bolt_shape(top, foot, 12345u, eye);
        GIANT_CHECK(close.nearest <= 5.01f && close.nearest > 1.0f && length(p1 - p0) > 4.0f);
    }
    // The same again; moved (the wind carries the storm, the camera walks), the same shape moved.
    const BoltShape again = bolt_shape(top, foot, 12345u, camera);
    const DVec3 by{37.0, 0.0, -12.0};
    const BoltShape moved = bolt_shape(top + by, foot + by, 12345u, camera + DVec3{1.0, 0.5, 2.0});
    const Vec3 shift{36.0f, -0.5f, -14.0f};
    for (u32 i = 0; i < k_bolt_points; ++i) {
        GIANT_CHECK(length(point(again, i) - point(a, i)) == 0.0f);
        GIANT_CHECK(length(point(moved, i) - point(a, i) - shift) < 0.01f);
    }
    // Another strike: another shape.
    const BoltShape other = bolt_shape(top, foot, 54321u, camera);
    float differs = 0.0f;
    for (u32 i = 0; i < k_bolt_main; ++i) differs = std::max(differs, length(point(other, i) - point(a, i)));
    GIANT_CHECK(differs > 0.01f * len);
    // No length: numbers still (the renderer draws none so short).
    const BoltShape none = bolt_shape(top, top, 1u, camera);
    for (u32 i = 0; i < k_bolt_points; ++i) GIANT_CHECK(std::isfinite(none.points[i][0]) && std::isfinite(none.points[i][1]));
}

// Over many strikes and lines (one seed proved nothing: at first one bolt in thirty had a
// straight piece of 70 m or more, one in fifty two side channels going the same way, and a
// level line put all three to one side).
GIANT_TEST("bolt shape: every strike is crooked all along, its side channels start apart and part, on any line") {
    const DVec3 camera{0.0, 2.0, 0.0};
    const DVec3 lines[4][2] = {{{0.0, 1300.0, -3000.0}, {100.0, 0.0, -3000.0}},
                               {{1000.0, 1500.0, -3000.0}, {1200.0, 0.0, -3100.0}},
                               {{0.0, 1000.0, 0.0}, {1000.0, 0.0, 0.0}},
                               {{0.0, 1000.0, 0.0}, {2000.0, 1000.0, 300.0}}};
    float longest = 0.0f, farthest = 0.0f, closest_ways = -1.0f;
    u32 nearest_starts = 1000;
    bool finite = true, held = true;
    for (u32 g = 0; g < 4; ++g) {
        const Vec3 line{static_cast<float>(lines[g][1].x - lines[g][0].x), static_cast<float>(lines[g][1].y - lines[g][0].y),
                        static_cast<float>(lines[g][1].z - lines[g][0].z)};
        const float len = length(line);
        const Vec3 u = line * (1.0f / len);
        for (u32 seed = 0; seed < 3000; ++seed) {
            const BoltShape a = bolt_shape(lines[g][0], lines[g][1], seed * 2654435761u + g, camera);
            const auto point = [&](u32 i) { return Vec3{a.points[i][0], a.points[i][1], a.points[i][2]}; };
            const Vec3 top = point(0);
            for (u32 i = 0; i < k_bolt_points; ++i) {
                const Vec3 p = point(i);
                finite = finite && std::isfinite(p.x) && std::isfinite(p.y) && std::isfinite(p.z);
                const float along = std::clamp(dot(p - top, u), 0.0f, len);
                farthest = std::max(farthest, length(p - (top + u * along)) / len);
                held = held && length(p - Vec3{a.bound[0], a.bound[1], a.bound[2]}) <= a.bound[3] * 1.0001f + 0.01f;
                if (a.points[i][3] > 0.0f) longest = std::max(longest, length(p - point(i - 1)) / len);
            }
            u32 left_at[k_bolt_branches] = {};
            Vec3 side[k_bolt_branches];
            for (u32 b = 0; b < k_bolt_branches; ++b) {
                const u32 first = k_bolt_main + b * k_bolt_branch;
                for (u32 i = 0; i < k_bolt_main; ++i) {
                    if (length(point(first) - point(i)) < 1e-3f) left_at[b] = i;
                }
                const Vec3 way = point(first + k_bolt_branch - 1) - point(first);
                side[b] = way - u * dot(way, u);
                for (u32 o = 0; o < b; ++o) {
                    const u32 gap = left_at[b] > left_at[o] ? left_at[b] - left_at[o] : left_at[o] - left_at[b];
                    nearest_starts = std::min(nearest_starts, gap / k_bolt_fine);
                    closest_ways = std::max(closest_ways, dot(side[b], side[o]) / std::max(length(side[b]) * length(side[o]), 1e-6f));
                }
            }
        }
    }
    std::printf("bolts: longest piece %.4f of the length, farthest %.3f, side channels %u knots apart at least, ways' cosine %.3f at most\n",
                static_cast<double>(longest), static_cast<double>(farthest), nearest_starts, static_cast<double>(closest_ways));
    GIANT_CHECK(finite && held);
    GIANT_CHECK(longest < 0.045f);      // the worst of 12,000: 55 m of a 1300 m bolt, most a third of that (every piece was 67 m and more)
    GIANT_CHECK(farthest <= 0.45f);
    GIANT_CHECK(nearest_starts >= 3);
    GIANT_CHECK(closest_ways < 0.8f);   // 37 degrees apart at least, seen down the line
}
