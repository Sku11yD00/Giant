#include "bolt_shape.h"

#include <algorithm>
#include <cmath>

namespace giant::render {

namespace {

// 0 to 1 by the bolt's number and two more.
float unit(u32 seed, u32 a, u32 b) {
    u32 h = seed ^ (a * 0x9E3779B9u) ^ (b * 0x85EBCA6Bu);
    h ^= h >> 16;
    h *= 0x7FEB352Du;
    h ^= h >> 15;
    h *= 0x846CA68Bu;
    h ^= h >> 16;
    return static_cast<float>(h >> 8) / 16777215.0f;
}

} // namespace

BoltShape bolt_shape(const DVec3& top, const DVec3& foot, u32 seed, const DVec3& camera) {
    BoltShape out{};
    const DVec3 span = foot - top;
    const float len = static_cast<float>(length(span));
    // Offsets from the top, in floats (a bolt is some kilometres at most); the top itself
    // taken from the camera in doubles.
    Vec3 rel[k_bolt_points];
    const Vec3 line{static_cast<float>(span.x), static_cast<float>(span.y), static_cast<float>(span.z)};
    for (u32 i = 0; i < k_bolt_main; ++i) {
        const float t = static_cast<float>(i) / static_cast<float>(k_bolt_main - 1);
        // The wander: 6 knots along it, smoothed between; a fine jag on top; none at either end.
        const float k = t * 6.0f;
        const u32 k0 = std::min(static_cast<u32>(k), 5u);
        const float f = k - static_cast<float>(k0);
        const float w = f * f * (3.0f - 2.0f * f);
        const float ax = unit(seed, k0, 11) - 0.5f, az = unit(seed, k0, 12) - 0.5f;
        const float bx = unit(seed, k0 + 1, 11) - 0.5f, bz = unit(seed, k0 + 1, 12) - 0.5f;
        const float jx = unit(seed, i, 13) - 0.5f, jz = unit(seed, i, 14) - 0.5f;
        const float ends = std::clamp(t * 8.0f, 0.0f, 1.0f) * std::clamp((1.0f - t) * 6.0f, 0.0f, 1.0f);
        const float ox = ((ax + (bx - ax) * w) * 0.22f + jx * 0.02f) * len * ends;
        const float oz = ((az + (bz - az) * w) * 0.22f + jz * 0.02f) * len * ends;
        rel[i] = line * t + Vec3{ox, (jx + jz) * 0.005f * len * ends, oz};
        out.points[i][3] = i == 0 ? 0.0f : 1.0f;
    }
    const Vec3 down = len > 0.0f ? line * (1.0f / len) : Vec3{0.0f, -1.0f, 0.0f};
    for (u32 b = 0; b < k_bolt_branches; ++b) {
        const u32 first = k_bolt_main + b * k_bolt_branch;
        const u32 from = 3u + std::min(static_cast<u32>(unit(seed, b, 21) * 13.0f), 12u); // 3 to 15 of 24
        const float turn = unit(seed, b, 22) * 6.2831853f;
        Vec3 heading = down + Vec3{std::cos(turn), 0.0f, std::sin(turn)} * 0.9f;
        heading = heading * (1.0f / std::max(length(heading), 1e-3f));
        const float step = len * 0.3f / static_cast<float>(k_bolt_branch - 1);
        Vec3 p = rel[from];
        rel[first] = p;
        out.points[first][3] = 0.0f;
        for (u32 j = 1; j < k_bolt_branch; ++j) {
            const float jx = unit(seed, j, 23 + b) - 0.5f, jz = unit(seed, j, 27 + b) - 0.5f;
            p = p + (heading + Vec3{jx, 0.0f, jz} * 0.9f) * step;
            rel[first + j] = p;
            out.points[first + j][3] = 0.3f * (1.0f - static_cast<float>(j - 1) / static_cast<float>(k_bolt_branch - 1));
        }
    }
    const DVec3 from_camera = top - camera;
    const Vec3 base{static_cast<float>(from_camera.x), static_cast<float>(from_camera.y), static_cast<float>(from_camera.z)};
    for (u32 i = 0; i < k_bolt_points; ++i) {
        const Vec3 q = base + rel[i];
        out.points[i][0] = q.x;
        out.points[i][1] = q.y;
        out.points[i][2] = q.z;
    }
    for (u32 r = 0; r < k_bolt_runs; ++r) {
        const u32 first = bolt_run_first(r);
        Vec3 low = base + rel[first], high = low;
        for (u32 i = first; i < first + k_bolt_run; ++i) {
            const Vec3 q = base + rel[i];
            low = {std::min(low.x, q.x), std::min(low.y, q.y), std::min(low.z, q.z)};
            high = {std::max(high.x, q.x), std::max(high.y, q.y), std::max(high.z, q.z)};
        }
        const Vec3 middle = (low + high) * 0.5f;
        float radius = 0.0f;
        for (u32 i = first; i < first + k_bolt_run; ++i) radius = std::max(radius, length(base + rel[i] - middle));
        out.balls[r][0] = middle.x;
        out.balls[r][1] = middle.y;
        out.balls[r][2] = middle.z;
        out.balls[r][3] = radius;
    }
    // The nearest point of any segment to the camera (the origin).
    float nearest2 = 3.0e38f;
    for (u32 i = 1; i < k_bolt_points; ++i) {
        if (out.points[i][3] <= 0.0f) continue; // (a channel's first point: no segment ends here)
        const Vec3 a = base + rel[i - 1];
        const Vec3 u = base + rel[i] - a;
        const float uu = dot(u, u);
        const float t = uu > 1e-12f ? std::clamp(-dot(a, u) / uu, 0.0f, 1.0f) : 0.0f;
        const Vec3 q = a + u * t;
        nearest2 = std::min(nearest2, dot(q, q));
    }
    out.nearest = std::sqrt(nearest2);
    return out;
}

} // namespace giant::render
