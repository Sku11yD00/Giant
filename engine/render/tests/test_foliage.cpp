// GPU foliage's CPU twin (foliage.h): what foliage.slang grows, checked here.
#include "foliage.h"
#include "giant_test.h"

#include <cmath>

using namespace giant;
using namespace giant::render;

namespace {
std::optional<FoliageGround> flat(double, double) { return FoliageGround{}; }
FoliageCrush standing(double, double) { return {}; }

// Points kept of a kind within `r0` to `r1` metres of `eye` (and how many looked at).
std::pair<u32, u32> count(const FoliageKind& k, const DVec3& eye, double r0, double r1) {
    u32 kept = 0, looked = 0;
    const i32 n = static_cast<i32>(std::ceil(k.reach / k.spacing)) + 2;
    const i32 ci = static_cast<i32>(std::floor(eye.x / k.spacing)), cj = static_cast<i32>(std::floor(eye.z / k.spacing));
    for (i32 j = cj - n; j <= cj + n; ++j) {
        for (i32 i = ci - n; i <= ci + n; ++i) {
            const double x = (i + 0.5) * k.spacing - eye.x, z = (j + 0.5) * k.spacing - eye.z;
            const double d = std::hypot(x, z);
            if (d < r0 || d >= r1) continue;
            ++looked;
            if (foliage_point(k, i, j, eye, 1.0f, flat, standing)) ++kept;
        }
    }
    return {kept, looked};
}
} // namespace

GIANT_TEST("foliage: the hash and random numbers are pinned (foliage.slang computes the same)") {
    GIANT_CHECK(foliage_hash(0) == 0u);
    GIANT_CHECK(foliage_hash(1) == foliage_hash(1));
    GIANT_CHECK(foliage_hash(1) != foliage_hash(2));
    for (i32 i = -50; i < 50; ++i) {
        const float u = foliage_unit(7, i, -i * 3, 2);
        GIANT_CHECK(u >= 0.0f && u < 1.0f);
    }
    GIANT_CHECK(foliage_unit(7, 3, 4, 0) != foliage_unit(7, 3, 4, 1)); // salts differ
    GIANT_CHECK(foliage_unit(7, 3, 4, 0) != foliage_unit(8, 3, 4, 0)); // seeds differ
}

GIANT_TEST("foliage: about `density` of the points near the camera are taken, none past the reach") {
    FoliageKind k;
    k.spacing = 0.5f;
    k.density = 0.3f;
    k.reach = 30.0f;
    const DVec3 eye{1234.5, 0.0, -987.25};
    const auto [kept, looked] = count(k, eye, 0.0, 20.0);
    GIANT_CHECK(looked > 4000);
    const double share = static_cast<double>(kept) / looked;
    GIANT_CHECK(share > 0.27 && share < 0.33);
    GIANT_CHECK(count(k, eye, 30.0, 40.0).first == 0);
    // Thinned over the last third: fewer kept there than near.
    const auto [far_kept, far_looked] = count(k, eye, 20.0, 30.0);
    const double far_share = static_cast<double>(far_kept) / far_looked;
    GIANT_CHECK(far_share > 0.08 && far_share < 0.22); // (about half of 0.3)
}

GIANT_TEST("foliage: a point is where it is whichever way the camera stands (a grid fixed in the world)") {
    FoliageKind k;
    k.density = 1.0f;
    k.reach = 50.0f;
    const auto a = foliage_point(k, 10, 12, {0.0, 0.0, 0.0}, 1.0f, flat, standing);
    const auto b = foliage_point(k, 10, 12, {8.0, 0.0, -3.0}, 1.0f, flat, standing);
    GIANT_CHECK(a && b);
    GIANT_CHECK(a->position.x == b->position.x && a->position.z == b->position.z);
    GIANT_CHECK(a->scale.x == b->scale.x);
    // Within its square, jittered.
    GIANT_CHECK(a->position.x >= 10 * 0.5 && a->position.x <= 11 * 0.5);
    GIANT_CHECK(a->position.z >= 12 * 0.5 && a->position.z <= 13 * 0.5);
}

GIANT_TEST("foliage: kept to its height and slope bands; sunk by `sink`") {
    FoliageKind k;
    k.density = 1.0f;
    k.slope_max = 40.0f;
    k.height_max = 100.0f;
    k.sink = 0.1f;
    k.scale_min = k.scale_max = 1.0f;
    const auto steep = [](double, double) {
        const float a = 50.0f * 3.14159265f / 180.0f;
        return std::optional<FoliageGround>{FoliageGround{5.0f, Vec3{std::sin(a), std::cos(a), 0.0f}}};
    };
    const auto high = [](double, double) { return std::optional<FoliageGround>{FoliageGround{150.0f, {0, 1, 0}}}; };
    const auto none = [](double, double) { return std::optional<FoliageGround>{}; };
    const auto low = [](double, double) { return std::optional<FoliageGround>{FoliageGround{5.0f, {0, 1, 0}}}; };
    GIANT_CHECK(!foliage_point(k, 1, 1, {}, 1.0f, steep, standing));
    GIANT_CHECK(!foliage_point(k, 1, 1, {}, 1.0f, high, standing));
    GIANT_CHECK(!foliage_point(k, 1, 1, {}, 1.0f, none, standing));
    const auto p = foliage_point(k, 1, 1, {}, 1.0f, low, standing);
    GIANT_CHECK(p && std::fabs(p->position.y - 4.9) < 1e-5);
}

GIANT_TEST("foliage: torn out where gone, leant over and squashed where bent") {
    FoliageKind k;
    k.density = 1.0f;
    k.scale_min = k.scale_max = 1.0f;
    const auto gone = [](double, double) { return FoliageCrush{0.0f, true}; };
    const auto flat_out = [](double, double) { return FoliageCrush{1.0f, false}; };
    GIANT_CHECK(!foliage_point(k, 3, 3, {}, 1.0f, flat, gone));
    const auto up = foliage_point(k, 3, 3, {}, 1.0f, flat, standing);
    const auto down = foliage_point(k, 3, 3, {}, 1.0f, flat, flat_out);
    GIANT_CHECK(up && down);
    GIANT_CHECK(std::fabs(up->scale.y - 1.0f) < 1e-6f && down->scale.y < 0.2f);
    // Its up axis leans 80 degrees.
    const Vec3 y_up = rotate(up->rotation, Vec3{0.0f, 1.0f, 0.0f});
    const Vec3 y_down = rotate(down->rotation, Vec3{0.0f, 1.0f, 0.0f});
    GIANT_CHECK(std::fabs(y_up.y - 1.0f) < 1e-4f);
    GIANT_CHECK(std::fabs(y_down.y - std::cos(80.0f * 3.14159265f / 180.0f)) < 1e-3f);
}

GIANT_TEST("foliage: a crush texel bends fully when pressed and stands again over the stand ticks, across the wrap") {
    GIANT_CHECK(foliage_bent(0, 100) == 0.0f);                               // never pressed
    GIANT_CHECK(foliage_bent(100 + k_foliage_stand_ticks, 0) == 0.0f);      // no clock
    GIANT_CHECK(foliage_bent(100 + k_foliage_stand_ticks, 100) == 1.0f);    // just pressed
    GIANT_CHECK(std::fabs(foliage_bent(100 + k_foliage_stand_ticks, 100 + k_foliage_stand_ticks / 2) - 0.5f) < 1e-6f);
    GIANT_CHECK(foliage_bent(100 + k_foliage_stand_ticks, 100 + k_foliage_stand_ticks) == 0.0f); // up
    GIANT_CHECK(foliage_bent(100, 200) == 0.0f);                              // long up
    GIANT_CHECK(foliage_bent(k_foliage_gone_bit | (100 + k_foliage_stand_ticks), 100) == 1.0f); // (gone apart)
    // Pressed just before the clock wraps: up again after it.
    const u32 up = (k_foliage_crush_ticks - 10 + k_foliage_stand_ticks) % k_foliage_crush_ticks;
    GIANT_CHECK(std::fabs(foliage_bent(up, k_foliage_crush_ticks - 10) - 1.0f) < 1e-6f);
    GIANT_CHECK(foliage_bent(up, 5) > 0.9f);
}

GIANT_TEST("foliage: the side looked at covers the reach") {
    FoliageKind k;
    k.spacing = 0.5f;
    k.reach = 40.0f;
    GIANT_CHECK(foliage_side(k, 1.0f) >= 160);
    GIANT_CHECK(foliage_side(k, 2.0f) >= 320);
    k.reach = 10000.0f; // held to the most reach
    GIANT_CHECK(foliage_side(k, 1.0f) <= static_cast<u32>(2 * k_max_foliage_reach / 0.5f) + 2);
}

GIANT_TEST("foliage: a masked kind grows only where its bit of the mask is set, and nowhere without a mask") {
    FoliageKind k;
    k.spacing = 0.5f;
    k.density = 1.0f;
    k.reach = 20.0f;
    k.mask = 3;
    const auto half = [](double x, double) -> std::optional<u16> { return x < 0.0 ? u16{1u << 3} : u16{1u << 2}; };
    const auto none = [](double, double) -> std::optional<u16> { return std::nullopt; };
    u32 west = 0, east = 0, anywhere = 0;
    for (i32 j = -10; j < 10; ++j) {
        for (i32 i = -10; i < 10; ++i) {
            const auto p = foliage_point(k, i, j, {}, 1.0f, flat, standing, half);
            if (p) (p->position.x < 0.0 ? west : east) += 1;
            if (foliage_point(k, i, j, {}, 1.0f, flat, standing, none)) ++anywhere;
        }
    }
    GIANT_CHECK(west > 150 && east == 0 && anywhere == 0); // (of 400 points, half west)
    // Not masked: the mask is not looked at.
    k.mask = k_no_foliage_mask;
    GIANT_CHECK(foliage_point(k, -3, 2, {}, 1.0f, flat, standing, none).has_value());
    GIANT_CHECK(foliage_point(k, -3, 2, {}, 1.0f, flat, standing).has_value());
}
