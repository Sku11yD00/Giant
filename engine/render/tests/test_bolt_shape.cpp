// A lightning bolt's shape (src/bolt_shape.h): the same for the same strike,
// from its top to its foot, within its reach, its balls round its points.
#include "bolt_shape.h"
#include "giant_test.h"

#include <algorithm>
#include <cmath>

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
        if (i == 0 || (i >= k_bolt_main && (i - k_bolt_main) % k_bolt_branch == 0)) {
            GIANT_CHECK(w == 0.0f);
        } else if (i < k_bolt_main) {
            GIANT_CHECK(w == 1.0f);
        } else {
            GIANT_CHECK(w > 0.0f && w <= 0.3f);
        }
    }
    GIANT_CHECK(bent > 0.01f * len); // jagged, not a ruler's line
    // Side channels leave the main one at one of its points.
    for (u32 b = 0; b < k_bolt_branches; ++b) {
        bool joined = false;
        for (u32 i = 3; i < 16; ++i) joined = joined || length(point(a, k_bolt_main + b * k_bolt_branch) - point(a, i)) < 1e-3f;
        GIANT_CHECK(joined);
    }
    // Each run's ball holds its four points; every segment is in some run.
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
        GIANT_CHECK(close.nearest <= 5.01f && close.nearest > 1.0f && length(p1 - p0) > 20.0f);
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
