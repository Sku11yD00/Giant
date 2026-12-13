// The shadow terminator's lift (src/terminator.h; shaders/resolve.slang's terminator_point).
#include "relief.h"
#include "terminator.h"

#include "giant_test.h"

#include <cmath>

using namespace giant;
using namespace giant::render;

namespace {
Vec3 point_of(const std::array<Vec3, 3>& c, const std::array<float, 3>& w) {
    return c[0] * w[0] + c[1] * w[1] + c[2] * w[2];
}
Vec3 unit(Vec3 v) { return v / length(v); }
constexpr std::array<std::array<float, 3>, 5> k_weights{{{1.0f / 3, 1.0f / 3, 1.0f / 3},
                                                         {0.5f, 0.5f, 0.0f},
                                                         {0.6f, 0.2f, 0.2f},
                                                         {0.1f, 0.45f, 0.45f},
                                                         {0.25f, 0.25f, 0.5f}}};
} // namespace

GIANT_TEST("terminator: a flat triangle and its corners are not moved") {
    const std::array<Vec3, 3> c{Vec3{0, 0, 0}, Vec3{3, 0, 0}, Vec3{0, 3, 0}};
    const std::array<Vec3, 3> up{Vec3{0, 0, 1}, Vec3{0, 0, 1}, Vec3{0, 0, 1}};
    for (const auto& w : k_weights) {
        const Vec3 p = point_of(c, w);
        GIANT_CHECK(length(terminator_point(p, c, up, w) - p) < 1e-6f);
    }
    // A curved one: its corners stay where they are.
    const std::array<Vec3, 3> round{unit({-1, -1, 2}), unit({1, -1, 2}), unit({-1, 1, 2})};
    for (usize i = 0; i < 3; ++i) {
        std::array<float, 3> w{0, 0, 0};
        w[i] = 1.0f;
        GIANT_CHECK(length(terminator_point(c[i], c, round, w) - c[i]) < 1e-6f);
    }
}

GIANT_TEST("terminator: a surface bending outward is lifted along its normals, at least as far as relief rounds it") {
    // A triangle cut from a sphere of radius 10 (a giant's breast, say): normals out from the middle.
    const Vec3 middle{0, 0, -10};
    const std::array<Vec3, 3> c{Vec3{-2, -1, std::sqrt(100.0f - 5) - 10}, Vec3{2, -1, std::sqrt(100.0f - 5) - 10},
                                Vec3{0, 2.2f, std::sqrt(100.0f - 4.84f) - 10}};
    const std::array<Vec3, 3> n{unit(c[0] - middle), unit(c[1] - middle), unit(c[2] - middle)};
    const Vec3 face = unit(cross(c[1] - c[0], c[2] - c[0]));
    for (const auto& w : k_weights) {
        const Vec3 p = point_of(c, w);
        const Vec3 lifted = terminator_point(p, c, n, w);
        const float lift = dot(lifted - p, face);
        GIANT_CHECK(lift > 0.0f); // out, toward the sphere
        const float rounded = k_relief_round * dot(phong_point(p, c, n, w) - p, face);
        GIANT_CHECK(lift >= rounded - 1e-5f); // relief's rounded caster stays under it
    }
}

GIANT_TEST("terminator: a surface bending inward is not lifted") {
    // The inside of the same sphere: normals toward the middle.
    const Vec3 middle{0, 0, 10};
    const std::array<Vec3, 3> c{Vec3{-2, -1, 10 - std::sqrt(100.0f - 5)}, Vec3{2, -1, 10 - std::sqrt(100.0f - 5)},
                                Vec3{0, 2.2f, 10 - std::sqrt(100.0f - 4.84f)}};
    const std::array<Vec3, 3> n{unit(middle - c[0]), unit(middle - c[1]), unit(middle - c[2])};
    for (const auto& w : k_weights) {
        const Vec3 p = point_of(c, w);
        GIANT_CHECK(length(terminator_point(p, c, n, w) - p) < 1e-6f);
    }
}
