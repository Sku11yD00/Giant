#include "relief.h"

#include "giant/geometry/mesh.h"

#include <algorithm>
#include <cmath>

namespace giant::render {

float relief_step_scale(u32 step) { return std::exp2(0.5f * static_cast<float>(step)); }

float relief_edge_pixels(const Vec3& a, const Vec3& b, const Vec3& eye, float pixels_per_unit, float near_plane) {
    const float d = length((a + b) * 0.5f - eye);
    return length(b - a) * pixels_per_unit / std::max(d, near_plane);
}

u32 relief_segments(float pixels, u32 step, u32 levels) {
    const float s = pixels / (k_relief_pixels * relief_step_scale(step));
    const u32 most = 1u << std::min(levels, k_relief_most_levels);
    if (!(s > 1.0f)) return 1u; // (and not a number)
    if (s >= static_cast<float>(most)) return most;
    return static_cast<u32>(std::ceil(s));
}

std::array<ReliefPoint, 3> relief_grid_triangle(u32 n, u32 t) {
    u32 r = static_cast<u32>(std::sqrt(static_cast<float>(t)));
    while ((r + 1) * (r + 1) <= t) ++r;
    while (r * r > t) --r;
    const u32 k = t - r * r;
    const u32 top = n - r; // corner 2's weight on the row's upper line
    const auto at = [n](u32 c, u32 b) { return ReliefPoint{n - c - b, b, c}; };
    if ((k & 1u) == 0u) {
        const u32 j = k / 2;
        return {at(top - 1, j), at(top - 1, j + 1), at(top, j)};
    }
    const u32 j = k / 2;
    return {at(top - 1, j + 1), at(top, j + 1), at(top, j)};
}

namespace {

// A point `p` Nths along an edge, slid to the nearest of its `segments` (halves up).
u32 snap(u32 p, u32 n, u32 segments) { return (2 * p * segments + n) / (2 * n); }

} // namespace

ReliefSpot relief_spot(ReliefPoint p, u32 n, const std::array<u32, 3>& segments) {
    ReliefSpot s;
    const float inv = 1.0f / static_cast<float>(n);
    if (p.a == n || p.b == n || p.c == n) {
        s.corner = p.a == n ? 0u : p.b == n ? 1u : 2u;
        s.weights[s.corner] = 1.0f;
        return s;
    }
    // (Edge e runs from corner e to corner e + 1.)
    u32 along = 0;
    if (p.c == 0) {
        s.edge = 0;
        along = p.b;
    } else if (p.a == 0) {
        s.edge = 1;
        along = p.c;
    } else if (p.b == 0) {
        s.edge = 2;
        along = p.a;
    } else {
        s.weights = {static_cast<float>(p.a) * inv, static_cast<float>(p.b) * inv, static_cast<float>(p.c) * inv};
        return s;
    }
    const u32 m = segments[s.edge];
    s.step = snap(along, n, m);
    const float t = static_cast<float>(s.step) / static_cast<float>(m);
    s.weights[s.edge] = 1.0f - t;
    s.weights[(s.edge + 1) % 3] = t;
    return s;
}

u32 relief_expected_need(u32 first, u32 last) {
    const float grown = static_cast<float>(first) * k_relief_first_growth;
    const u32 scaled = grown >= 4294967040.0f ? 0xFFFF'FFFFu : static_cast<u32>(std::ceil(grown));
    return std::max(scaled, last);
}

u32 relief_pick_step(std::span<const u32> first, std::span<const u32> last, u32 capacity) {
    for (u32 k = 0; k < std::min<usize>(first.size(), k_relief_steps); ++k) {
        if (relief_expected_need(first[k], k < last.size() ? last[k] : 0u) <= capacity) return k;
    }
    return k_relief_no_step;
}

bool relief_edge_pinned(u32 word_a, u32 word_b) {
    constexpr u32 pin = geometry::k_relief_fixed | geometry::k_relief_flat;
    return (word_a & word_b & pin) == pin;
}

u32 relief_patch_word(u32 entry, u32 triangle) { return (entry & (k_relief_most_entries - 1)) | ((triangle & 127u) << 22); }

u32 relief_segments_word(const std::array<u32, 3>& segments) {
    return ((segments[0] - 1) & 63u) | (((segments[1] - 1) & 63u) << 6) | (((segments[2] - 1) & 63u) << 12);
}

u32 relief_triangle_word(u32 patch, u32 local) { return (patch << 12) | (local & 0xFFFu); }

} // namespace giant::render
