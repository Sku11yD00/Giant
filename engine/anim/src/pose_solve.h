// What bends a sampled pose (reach.cpp, kick.cpp): a joint's place and turn in
// the model's space, and turning one there.
#pragma once

#include "giant/anim/reach.h"

#include <algorithm>
#include <cmath>
#include <span>

namespace giant::anim::pose_solve {

inline Vec3 place_of(const Mat4& m) { return {m.at(0, 3), m.at(1, 3), m.at(2, 3)}; }

// A matrix's rotation (its columns' lengths taken out; a mirrored one is not expected).
inline Quat rotation_of(const Mat4& m) {
    Vec3 x{m.at(0, 0), m.at(1, 0), m.at(2, 0)};
    Vec3 y{m.at(0, 1), m.at(1, 1), m.at(2, 1)};
    Vec3 z{m.at(0, 2), m.at(1, 2), m.at(2, 2)};
    x = normalize_or_zero(x);
    y = normalize_or_zero(y);
    z = normalize_or_zero(z);
    const float trace = x.x + y.y + z.z;
    Quat q;
    if (trace > 0.0f) {
        const float s = std::sqrt(trace + 1.0f) * 2.0f;
        q = {(y.z - z.y) / s, (z.x - x.z) / s, (x.y - y.x) / s, 0.25f * s};
    } else if (x.x > y.y && x.x > z.z) {
        const float s = std::sqrt(std::max(1.0f + x.x - y.y - z.z, 1e-12f)) * 2.0f;
        q = {0.25f * s, (y.x + x.y) / s, (z.x + x.z) / s, (y.z - z.y) / s};
    } else if (y.y > z.z) {
        const float s = std::sqrt(std::max(1.0f + y.y - x.x - z.z, 1e-12f)) * 2.0f;
        q = {(y.x + x.y) / s, 0.25f * s, (z.y + y.z) / s, (z.x - x.z) / s};
    } else {
        const float s = std::sqrt(std::max(1.0f + z.z - x.x - y.y, 1e-12f)) * 2.0f;
        q = {(z.x + x.z) / s, (z.y + y.z) / s, 0.25f * s, (x.y - y.x) / s};
    }
    return normalize(q);
}

inline float scale_of(const Mat4& m) {
    const float s = length(Vec3{m.at(0, 0), m.at(1, 0), m.at(2, 0)});
    return s > 1e-6f ? s : 1.0f;
}

// The shortest turn that takes `from` to `to` (neither need be a unit).
inline Quat turn_between(const Vec3& from, const Vec3& to) {
    const Vec3 a = normalize_or_zero(from);
    const Vec3 b = normalize_or_zero(to);
    const float d = dot(a, b);
    if (!(length_squared(a) > 0.0f) || !(length_squared(b) > 0.0f) || d > 0.999999f) return {};
    if (d < -0.999999f) {
        // Opposite: half a turn about anything across them.
        Vec3 across = cross(a, Vec3{1.0f, 0.0f, 0.0f});
        if (length_squared(across) < 1e-6f) across = cross(a, Vec3{0.0f, 1.0f, 0.0f});
        return quat_from_axis_angle(normalize_or_zero(across), k_pi);
    }
    const Vec3 axis = cross(a, b);
    return normalize(Quat{axis.x, axis.y, axis.z, 1.0f + d});
}

// The model-space rotation of joint `j`'s parent (the skeleton's root for a root joint).
inline Quat parent_rotation(const Skeleton& skeleton, u32 j, std::span<const Mat4> model) {
    const i32 p = skeleton.parents[j];
    return rotation_of(p >= 0 ? model[static_cast<usize>(p)] : skeleton.root);
}

// Joint `j` turned by `turn` (model space) about itself.
inline void turn_joint(const Skeleton& skeleton, u32 j, const Quat& turn, std::span<JointTransform> local,
                std::span<const Mat4> model) {
    const Quat p = parent_rotation(skeleton, j, model);
    local[j].rotation = normalize(conjugate(p) * turn * p * local[j].rotation);
}

inline bool in(u32 j, usize n) { return j != k_no_reach_joint && j < n; }

} // namespace giant::anim::pose_solve
