// GPU foliage's CPU twin (foliage.h): what foliage.slang grows, checked here.
#include "foliage.h"
#include "giant_test.h"

#include <cmath>
#include <cstdio>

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

GIANT_TEST("foliage: the grass's shade is the blades' expected leaf, as tall as they stand, and none from non-blades") {
    FoliageKind grass;
    grass.spacing = 0.5f;
    grass.density = 0.8f;
    grass.scale_min = 1.0f;
    grass.scale_max = 1.0f;
    grass.reach = 30.0f;
    const FoliageKind kinds[] = {grass, grass};
    const FoliageShadeMesh blades{0.5f, 0.3f, true};
    const FoliageShadeMesh pebbles{0.1f, 0.1f, false};
    const DVec3 eye{0.0, 1.7, 0.0};
    // One kind of blades: 0.8 clumps a spacing squared, each 0.3 x 0.5 m of leaf.
    const FoliageShadeMesh one[] = {blades, pebbles};
    const FoliageShade s = foliage_shade_at(kinds, one, 3.0, 2.0, eye, 1.0f, flat, standing);
    GIANT_CHECK(std::fabs(s.leaf - 0.8f * 0.15f / 0.25f) < 1e-4f);
    GIANT_CHECK(std::fabs(s.top - 0.5f) < 1e-5f);
    // Two: twice the leaf, as tall.
    const FoliageShadeMesh two[] = {blades, blades};
    const FoliageShade d = foliage_shade_at(kinds, two, 3.0, 2.0, eye, 1.0f, flat, standing);
    GIANT_CHECK(std::fabs(d.leaf - 2.0f * s.leaf) < 1e-4f);
    GIANT_CHECK(std::fabs(d.top - 0.5f) < 1e-5f);
    // No blades: none.
    const FoliageShadeMesh none[] = {pebbles, pebbles};
    GIANT_CHECK(foliage_shade_at(kinds, none, 3.0, 2.0, eye, 1.0f, flat, standing).leaf == 0.0f);
    // No ground known: none.
    const auto nowhere = [](double, double) -> std::optional<FoliageGround> { return std::nullopt; };
    GIANT_CHECK(foliage_shade_at(kinds, one, 3.0, 2.0, eye, 1.0f, nowhere, standing).leaf == 0.0f);
}

GIANT_TEST("foliage: the grass's shade follows its blades thinned and grown over the last third of the reach, and follows bands, masks and crush") {
    FoliageKind grass;
    grass.spacing = 0.5f;
    grass.reach = 30.0f;
    grass.height_max = 5.0f;
    const FoliageKind kinds[] = {grass};
    const FoliageShadeMesh mesh[] = {{0.5f, 0.3f, true}};
    const DVec3 eye{0.0, 1.7, 0.0};
    const float near = foliage_shade_at(kinds, mesh, 5.0, 0.0, eye, 1.0f, flat, standing).leaf;
    GIANT_CHECK(near > 0.0f);
    GIANT_CHECK(foliage_shade_at(kinds, mesh, 19.0, 0.0, eye, 1.0f, flat, standing).leaf == near);
    // Half kept at 25 m, grown by 1.41: as much leaf, standing 1.41 times as tall.
    const FoliageShade mid = foliage_shade_at(kinds, mesh, 25.0, 0.0, eye, 1.0f, flat, standing);
    GIANT_CHECK(std::fabs(mid.leaf - near) < 1e-4f);
    GIANT_CHECK(std::fabs(mid.top - 0.5f * std::sqrt(2.0f)) < 1e-4f);
    // A twentieth kept at 29.5 m, grown by 2 at most: a fifth of the leaf.
    const FoliageShade edge = foliage_shade_at(kinds, mesh, 29.5, 0.0, eye, 1.0f, flat, standing);
    GIANT_CHECK(std::fabs(edge.leaf - 0.2f * near) < 1e-3f);
    GIANT_CHECK(std::fabs(edge.top - 1.0f) < 1e-4f);
    GIANT_CHECK(foliage_shade_at(kinds, mesh, 30.5, 0.0, eye, 1.0f, flat, standing).leaf == 0.0f);
    // Twice the distance setting: twice the reach.
    GIANT_CHECK(foliage_shade_at(kinds, mesh, 30.5, 0.0, eye, 2.0f, flat, standing).leaf == near);
    // Above its height band: none.
    const auto high = [](double, double) -> std::optional<FoliageGround> { return FoliageGround{6.0f, {0.0f, 1.0f, 0.0f}}; };
    GIANT_CHECK(foliage_shade_at(kinds, mesh, 5.0, 0.0, eye, 1.0f, high, standing).leaf == 0.0f);
    // Torn out: none; half bent: lower.
    const auto torn = [](double, double) { return FoliageCrush{0.0f, true}; };
    GIANT_CHECK(foliage_shade_at(kinds, mesh, 5.0, 0.0, eye, 1.0f, flat, torn).leaf == 0.0f);
    const auto half = [](double, double) { return FoliageCrush{0.5f, false}; };
    const FoliageShade bent = foliage_shade_at(kinds, mesh, 5.0, 0.0, eye, 1.0f, flat, half);
    GIANT_CHECK(bent.leaf == near);
    GIANT_CHECK(std::fabs(bent.top - 0.5f * (1.0f - 0.85f * 0.5f)) < 1e-5f);
    // Masked: only where its bit is set, none without a mask.
    FoliageKind masked = grass;
    masked.mask = 2;
    const FoliageKind masked_kinds[] = {masked};
    const auto bit2 = [](double, double) -> std::optional<u16> { return u16{4}; };
    const auto bit1 = [](double, double) -> std::optional<u16> { return u16{2}; };
    GIANT_CHECK(foliage_shade_at(masked_kinds, mesh, 5.0, 0.0, eye, 1.0f, flat, standing, bit2).leaf == near);
    GIANT_CHECK(foliage_shade_at(masked_kinds, mesh, 5.0, 0.0, eye, 1.0f, flat, standing, bit1).leaf == 0.0f);
    GIANT_CHECK(foliage_shade_at(masked_kinds, mesh, 5.0, 0.0, eye, 1.0f, flat, standing).leaf == 0.0f);
}

GIANT_TEST("foliage: the grass's expected leaf is what its grown clumps hold, on average") {
    FoliageKind grass;
    grass.spacing = 0.4f;
    grass.density = 0.6f;
    grass.scale_min = 0.6f;
    grass.scale_max = 1.4f;
    grass.clumping = 0.7f;
    grass.clump_size = 4.0f;
    grass.reach = 60.0f;
    const FoliageShadeMesh mesh{0.5f, 0.3f, true};
    const DVec3 eye{0.0, 1.7, 0.0};
    // The clumps grown in a 20 m square well within reach, and in a strip across the last third of
    // it (thinned and grown), against the expected leaf over them.
    const double s = grass.spacing;
    const auto compare = [&](i32 i0, i32 i1, i32 j0, i32 j1, const char* where) {
        double grown = 0.0, expected = 0.0;
        for (i32 j = j0; j < j1; ++j) {
            for (i32 i = i0; i < i1; ++i) {
                const std::optional<FoliagePoint> p = foliage_point(grass, i, j, eye, 1.0f, flat, standing);
                if (p) grown += double(mesh.radius) * mesh.top * double(p->scale.x) * p->scale.x;
                expected += double(foliage_leaf(grass, mesh, (i + 0.5) * s, (j + 0.5) * s, eye, 1.0f)) * s * s;
            }
        }
        std::printf("    leaf %s: %.2f m2 grown, %.2f expected\n", where, grown, expected);
        GIANT_CHECK(std::fabs(grown - expected) < 0.06 * expected);
    };
    compare(0, 50, 0, 50, "over a 20 m square");
    compare(100, 150, -25, 25, "40 to 60 m out (the last third)");
}

GIANT_TEST("foliage: the shade's grid holds every reach and its fading edge: no ring of sunlit ground before the far look") {
    const double texels = 0.5 * k_foliage_shade_side - 1.0; // from the camera to the grid's end
    for (const float reach : {1.0f, 40.0f, 55.0f, 60.0f, 100.0f, k_max_foliage_reach}) {
        const double texel = foliage_shade_texel(reach);
        GIANT_CHECK(texel >= k_foliage_shade_texel && texels * texel - 8.0 >= static_cast<double>(reach) - 1e-6);
    }
    GIANT_CHECK(foliage_shade_texel(40.0f) == k_foliage_shade_texel); // (grass as it was)
}

GIANT_TEST("foliage: the grass lets through less sun and sky the deeper in it, and less of a low sun") {
    const FoliageShade s{1.2f, 0.5f};
    GIANT_CHECK(foliage_sun_through(s, 0.0f, 1.0f) < foliage_sun_through(s, 0.25f, 1.0f));
    GIANT_CHECK(foliage_sun_through(s, 0.25f, 1.0f) < 1.0f);
    GIANT_CHECK(foliage_sun_through(s, 0.5f, 1.0f) == 1.0f);
    GIANT_CHECK(foliage_sun_through(s, 2.0f, 1.0f) == 1.0f);
    GIANT_CHECK(std::fabs(foliage_sun_through(s, 0.0f, 1.0f) - std::exp(-0.6f)) < 1e-6f);
    GIANT_CHECK(foliage_sun_through(s, 0.0f, 0.3f) < foliage_sun_through(s, 0.0f, 1.0f));
    GIANT_CHECK(foliage_sun_through(s, 0.0f, 0.01f) == foliage_sun_through(s, 0.0f, 0.15f)); // (no lower than that)
    GIANT_CHECK(std::fabs(foliage_sky_through(s, 0.0f) - std::exp(-0.84f)) < 1e-6f);
    GIANT_CHECK(foliage_sky_through(s, 0.25f) > foliage_sky_through(s, 0.0f));
    // Under the ground: fading out a top's height down.
    GIANT_CHECK(std::fabs(foliage_leaf_over(s, -0.25f) - 0.6f) < 1e-6f);
    GIANT_CHECK(foliage_sun_through(s, -0.5f, 1.0f) == 1.0f);
    GIANT_CHECK(foliage_sky_through(s, -3.0f) == 1.0f);
    GIANT_CHECK(foliage_sun_through(FoliageShade{}, 0.0f, 1.0f) == 1.0f);
    GIANT_CHECK(foliage_sky_through(FoliageShade{}, 0.0f) == 1.0f);
}
