// The shadow terminator's lift (Hanika, "Hacking the shadow terminator", Ray Tracing Gems II,
// ch. 4): a point of a flat triangle moved out to the curved surface its corners' normals
// describe, where skin looks its shadows up (shaders/resolve.slang's terminator_point does the
// same on the GPU; tests/test_terminator.cpp is the proof). Each corner's tangent plane is
// taken only where the point lies below it, so a surface bending inward is not lifted at all.
#pragma once

#include "giant/core/math.h"
#include "giant/core/types.h"

#include <algorithm>
#include <array>

namespace giant::render {

// `p` on the triangle `c` (corners) by the weights `w`, with the corners' unit normals `n`.
inline Vec3 terminator_point(const Vec3& p, const std::array<Vec3, 3>& c, const std::array<Vec3, 3>& n,
                             const std::array<float, 3>& w) {
    Vec3 out = p;
    for (usize i = 0; i < 3; ++i) {
        out -= n[i] * (std::min(0.0f, dot(p - c[i], n[i])) * w[i]);
    }
    return out;
}

// Phong tessellation's point for the same (each corner's tangent plane, below or above it):
// skin relief's rounding of the surface the view draws moves a refined point k_relief_round of
// the way to it (relief.slang).
inline Vec3 phong_point(const Vec3& p, const std::array<Vec3, 3>& c, const std::array<Vec3, 3>& n,
                        const std::array<float, 3>& w) {
    Vec3 out{};
    for (usize i = 0; i < 3; ++i) {
        out += (p - n[i] * dot(p - c[i], n[i])) * w[i];
    }
    return out;
}

} // namespace giant::render
