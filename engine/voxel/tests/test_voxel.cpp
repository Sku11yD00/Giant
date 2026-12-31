#include "giant/voxel/brick.h"
#include "giant/voxel/clipmap.h"

#include "giant_test.h"

#include <bit>
#include <cmath>
#include <limits>
#include <set>
#include <tuple>

using namespace giant;
using namespace giant::voxel;

namespace {
const float k_nan = std::numeric_limits<float>::quiet_NaN();
bool near(float a, float b, float eps) { return std::fabs(a - b) <= eps; }
bool near(const Vec3& a, const Vec3& b, float eps) {
    return near(a.x, b.x, eps) && near(a.y, b.y, eps) && near(a.z, b.z, eps);
}
using Key = std::tuple<u32, i32, i32, i32>;
void add_box(std::multiset<Key>& out, const BrickBox& b) {
    for (i32 z = b.min.z; z < b.max.z; ++z)
        for (i32 y = b.min.y; y < b.max.y; ++y)
            for (i32 x = b.min.x; x < b.max.x; ++x) out.insert({b.level, x, y, z});
}
} // namespace

GIANT_TEST("voxel: colours and normals survive packing") {
    const Vec3 colors[] = {{0, 0, 0}, {1, 1, 1}, {0.8f, 0.75f, 0.6f}, {0.02f, 0.3f, 0.12f}};
    for (const Vec3& c : colors) {
        const Vec3 back = unpack_color(pack_voxel(c, {0, 1, 0}));
        // sqrt-encoded 5/6 bits: within a few percent, tighter in the darks.
        GIANT_CHECK(near(back, c, 0.04f));
    }
    const Vec3 normals[] = {{0, 1, 0}, {0, -1, 0}, {1, 0, 0}, {0, 0, -1}, {0.577f, -0.577f, 0.577f},
                            {-0.3f, 0.2f, -0.93f}};
    for (const Vec3& n : normals) {
        const Vec3 unit = normalize_or_zero(n);
        const Vec3 back = unpack_normal(pack_voxel({0.5f, 0.5f, 0.5f}, unit));
        GIANT_CHECK(dot(back, unit) > 0.995f);
    }
    // A zero (or NaN) normal packs as +Y; negative colours as black.
    GIANT_CHECK(near(unpack_normal(pack_voxel({}, {})), {0, 1, 0}, 1e-2f));
    GIANT_CHECK(near(unpack_normal(pack_voxel({}, {k_nan, 0, 0})), {0, 1, 0}, 1e-2f));
    GIANT_CHECK(near(unpack_color(pack_voxel({-1, k_nan, 2}, {0, 1, 0})), {0, 0, 1}, 1e-6f));
    // A NaN in blue (the low bits) leaves the normal alone.
    GIANT_CHECK(pack_voxel({1, 1, k_nan}, {0, 1, 0}) >> 16 == pack_voxel({1, 1, 0}, {0, 1, 0}) >> 16);
    GIANT_CHECK(near(unpack_color(pack_voxel({1, 1, k_nan}, {0, 1, 0})), {1, 1, 0}, 1e-6f));
}

GIANT_TEST("voxel: light packs within a percent, with the sun bit and an unlit state") {
    const Vec3 lights[] = {{0, 0, 0}, {1, 1, 1}, {0.5f, 0.25f, 0.125f}, {3.0f, 2.9f, 2.5f}, {0.002f, 0.01f, 0.001f},
                           {40.0f, 0.5f, 0.0f}, {0.999f, 0.0f, 0.0f}, {0.9995f, 0.0f, 0.0f}};
    for (const Vec3& c : lights) {
        for (const bool sun : {false, true}) {
            const u32 packed = pack_light(c, sun);
            GIANT_CHECK(light_lit(packed) && light_sun(packed) == sun);
            const Vec3 back = unpack_light(packed);
            const float peak = std::max(c.x, std::max(c.y, c.z));
            // Each channel within half a mantissa step of the brightest.
            GIANT_CHECK(near(back, c, peak / 511.0f + 1e-7f));
        }
    }
    GIANT_CHECK(!light_lit(k_unlit) && unpack_light(k_unlit) == Vec3{});
    // Too bright is clamped; negative and NaN are black (still lit).
    GIANT_CHECK(near(unpack_light(pack_light({1000.0f, 0, 0}, false)), {k_max_light, 0, 0}, 0.07f));
    GIANT_CHECK(unpack_light(pack_light({-1.0f, k_nan, 0.0f}, false)) == Vec3{});
    GIANT_CHECK(light_lit(pack_light({-1.0f, k_nan, 0.0f}, false)));
}

GIANT_TEST("voxel: the triangle-box test is exact on simple cases") {
    const Vec3 c{0.5f, 0.5f, 0.5f};
    const Vec3 h{0.5f, 0.5f, 0.5f};
    // Through the middle, touching a face, just outside, crossing a corner.
    GIANT_CHECK(triangle_overlaps_box(c, h, {-1, 0.5f, -1}, {2, 0.5f, -1}, {0.5f, 0.5f, 2}));
    GIANT_CHECK(triangle_overlaps_box(c, h, {-1, 1.0f, -1}, {2, 1.0f, -1}, {0.5f, 1.0f, 2}));
    GIANT_CHECK(!triangle_overlaps_box(c, h, {-1, 1.01f, -1}, {2, 1.01f, -1}, {0.5f, 1.01f, 2}));
    // Their bounding boxes cover the cube, the triangles miss it: a slab
    // beside the cube's corner (x + y = 2.1), then one just touching it.
    GIANT_CHECK(!triangle_overlaps_box(c, h, {-1, 3.1f, 0}, {3.1f, -1, 0}, {-1, 3.1f, 1}));
    GIANT_CHECK(triangle_overlaps_box(c, h, {-1, 2.9f, 0}, {2.9f, -1, 0}, {-1, 2.9f, 1}));
}

GIANT_TEST("voxel: a floor triangle fills one layer of the brick, facing up") {
    BrickBuilder b;
    b.reset(0.5f);
    GIANT_CHECK(b.empty());
    // y = 1.25 is inside voxel row 2 ([1.0, 1.5)); counter-clockwise from above.
    const u32 tested = b.add_triangle({-1, 1.25f, -1}, {-1, 1.25f, 9}, {9, 1.25f, -1}, {0.2f, 0.6f, 0.2f});
    GIANT_CHECK(tested == 64); // the clipped box: one 8x8 layer
    GIANT_CHECK(!b.empty());
    const Brick brick = b.build();
    u32 layer = 0;
    u32 others = 0;
    for (u32 z = 0; z < 8; ++z)
        for (u32 y = 0; y < 8; ++y)
            for (u32 x = 0; x < 8; ++x) {
                const u32 i = voxel_index(x, y, z);
                if (!brick.occupied(i)) continue;
                if (y == 2) {
                    // The triangle covers the lower-left half: x + z < 16 (in voxels) and some more.
                    ++layer;
                    GIANT_CHECK(dot(unpack_normal(brick.voxels[i]), {0, 1, 0}) > 0.99f);
                    GIANT_CHECK(near(unpack_color(brick.voxels[i]), {0.2f, 0.6f, 0.2f}, 0.04f));
                } else {
                    ++others;
                }
            }
    GIANT_CHECK(others == 0);
    // Its hypotenuse x + z = 8 m cuts the 4 m brick nowhere: the whole layer.
    GIANT_CHECK(layer == 64);
    GIANT_CHECK(brick.count() == 64);
}

GIANT_TEST("voxel: a slab thinner than a voxel makes thin voxels; a thick one keeps its faces") {
    // A floor 0.1 m thick inside voxel row 2 ([1.0, 1.5)): its top and underside cancel there.
    // Thin voxels unpack as their axis (up here) and are no water or cut voxel; pack_voxel never
    // makes their code.
    const auto slab = [](float y0, float y1) {
        BrickBuilder b;
        b.reset(0.5f);
        b.add_triangle({-1, y1, -1}, {-1, y1, 9}, {9, y1, -1}, {0.5f, 0.5f, 0.5f});
        b.add_triangle({-1, y0, -1}, {9, y0, -1}, {-1, y0, 9}, {0.5f, 0.5f, 0.5f});
        return b.build();
    };
    const Brick thin = slab(1.2f, 1.3f);
    u32 thins = 0;
    for (u32 i = 0; i < k_brick_voxels; ++i) {
        if (!thin.occupied(i)) continue;
        GIANT_CHECK(thin_voxel(thin.voxels[i]) && !water_voxel(thin.voxels[i]) && !cut_voxel(thin.voxels[i]));
        GIANT_CHECK(dot(unpack_normal(thin.voxels[i]), {0, 1, 0}) > 0.99f);
        ++thins;
    }
    GIANT_CHECK(thins > 0);
    // A wall 0.1 m thick across x (its faces facing -x and +x) and one across z: thin across x and z.
    const auto wall = [](bool across_x) {
        BrickBuilder b;
        b.reset(0.5f);
        const auto at = [&](float a, float y, float c) { return across_x ? Vec3{a, y, c} : Vec3{c, y, a}; };
        b.add_triangle(at(1.2f, -1, -1), at(1.2f, -1, 9), at(1.2f, 9, -1), {0.5f, 0.5f, 0.5f});
        b.add_triangle(at(1.3f, -1, -1), at(1.3f, 9, -1), at(1.3f, -1, 9), {0.5f, 0.5f, 0.5f});
        return b.build();
    };
    for (const bool across_x : {true, false}) {
        const Brick w = wall(across_x);
        u32 walls = 0;
        for (u32 i = 0; i < k_brick_voxels; ++i) {
            if (!w.occupied(i)) continue;
            GIANT_CHECK(thin_voxel(w.voxels[i]) && thin_axis(w.voxels[i]) == (across_x ? 0u : 2u));
            GIANT_CHECK(dot(unpack_normal(w.voxels[i]), across_x ? Vec3{1, 0, 0} : Vec3{0, 0, 1}) > 0.99f);
            ++walls;
        }
        GIANT_CHECK(walls > 0);
    }
    for (u32 axis = 0; axis < 3; ++axis) {
        const u32 v = pack_thin_voxel({0.5f, 0.5f, 0.5f}, axis);
        GIANT_CHECK(thin_voxel(v) && thin_axis(v) == axis && !water_voxel(v) && !cut_voxel(v));
    }
    // 0.6 m thick: its top in row 3, its underside in row 1, each voxel one face's.
    const Brick thick = slab(0.8f, 1.7f);
    u32 faced = 0;
    for (u32 i = 0; i < k_brick_voxels; ++i) {
        if (!thick.occupied(i)) continue;
        GIANT_CHECK(!thin_voxel(thick.voxels[i]));
        ++faced;
    }
    GIANT_CHECK(faced > 0);
    // pack_voxel never makes a thin code, whatever the direction (all around the octahedron's top).
    for (int a = -40; a <= 40; ++a) {
        for (int b = -40; b <= 40; ++b) {
            const Vec3 n{static_cast<float>(a) * 0.001f, 1.0f, static_cast<float>(b) * 0.001f};
            GIANT_CHECK(!thin_voxel(pack_voxel({0.5f, 0.5f, 0.5f}, n)));
        }
    }
    GIANT_CHECK(!thin_voxel(pack_voxel({0.5f, 0.5f, 0.5f}, {})));
    const Vec3 up{0.0f, 1.0f, 0.0f};
    GIANT_CHECK(thin_voxel(pack_faced_voxel({0.5f, 0.5f, 0.5f}, {0.0f, 0.2f, 0.0f}, 1.0f, up)) &&
                !thin_voxel(pack_faced_voxel({0.5f, 0.5f, 0.5f}, {0.7f, 0.7f, 0.0f}, 1.0f, up)));
    GIANT_CHECK(thin_axis(pack_faced_voxel({0.5f, 0.5f, 0.5f}, {0.1f, 0.0f, 0.0f}, 1.0f, {0.9f, 0.1f, 0.2f})) == 0u);
    // Facing nowhere (a crown added as a point): no thin voxel, however little its normal.
    GIANT_CHECK(!thin_voxel(pack_faced_voxel({0.5f, 0.5f, 0.5f}, {0.0f, 0.01f, 0.0f}, 1.0f, {0.0f, 0.01f, 0.0f})));
}

GIANT_TEST("voxel: a wall's underside on the ground gives its foot's voxels no facing") {
    // A wall 0.3 m thick standing on the ground (its faces at x = 0.6 and 0.9, its underside at
    // the ground's height), and the same wall hung a voxel and more over the ground.
    const auto foot = [](float under, u32 x, bool stand_in = false) {
        BrickBuilder b;
        b.reset(0.25f);
        const Vec3 green{0.2f, 0.6f, 0.2f};
        const Vec3 wall{0.8f, 0.75f, 0.6f};
        b.add_triangle({-1, 1.1f, -1}, {-1, 1.1f, 9}, {9, 1.1f, -1}, green, false, 1.0f, {}, true);
        b.add_triangle({9, 1.1f, -1}, {-1, 1.1f, 9}, {9, 1.1f, 9}, green, false, 1.0f, {}, true);
        const float x0 = 0.6f, x1 = 0.9f, y1 = 4.0f, z0 = -1.0f, z1 = 3.0f;
        // Underside (down), outer face (+x), inner face (-x).
        b.add_triangle({x0, under, z0}, {x1, under, z0}, {x0, under, z1}, wall, stand_in);
        b.add_triangle({x1, under, z0}, {x1, under, z1}, {x0, under, z1}, wall, stand_in);
        b.add_triangle({x1, under, z0}, {x1, y1, z0}, {x1, under, z1}, wall, stand_in);
        b.add_triangle({x1, y1, z0}, {x1, y1, z1}, {x1, under, z1}, wall, stand_in);
        b.add_triangle({x0, under, z0}, {x0, under, z1}, {x0, y1, z0}, wall, stand_in);
        b.add_triangle({x0, y1, z0}, {x0, under, z1}, {x0, y1, z1}, wall, stand_in);
        const Brick brick = b.build();
        const u32 y = static_cast<u32>(under / 0.25f);
        GIANT_CHECK(brick.occupied(voxel_index(x, y, 3)));
        return unpack_normal(brick.voxels[voxel_index(x, y, 3)]);
    };
    // On the ground: the outer face's voxel (x 3) faces up and out, the inner one's up and in.
    GIANT_CHECK(foot(1.1f, 3).y > 0.3f && foot(1.1f, 3).x > 0.3f);
    GIANT_CHECK(foot(1.1f, 2).y > 0.3f && foot(1.1f, 2).x < -0.3f);
    // Hung clear of the ground's voxels: an underside as any, facing down.
    GIANT_CHECK(foot(1.6f, 3).y < -0.3f);
    // Hung 0.1 m over the ground in the ground's own voxels (a bench's seat, an eave in a coarse
    // voxel): an underside still, its voxel not facing up as the ground alone would.
    GIANT_CHECK(foot(1.2f, 3).y < 0.1f);
    // A stand-in (a house's wall, a crate: what the far field shows as voxels), whose voxels are
    // its own alone: the same, up and out at the foot, an underside over the ground.
    GIANT_CHECK(foot(1.1f, 3, true).y > 0.3f && foot(1.1f, 3, true).x > 0.3f);
    GIANT_CHECK(foot(1.1f, 2, true).y > 0.3f && foot(1.1f, 2, true).x < -0.3f);
    GIANT_CHECK(foot(1.2f, 3, true).y < -0.3f);
    // Sunk 0.05 m in the ground: buried as well.
    GIANT_CHECK(foot(1.05f, 3).y > 0.3f);
}

GIANT_TEST("voxel: a road lying on the ground keeps its own colour in every voxel it shares") {
    // Finely cut green ground (many small triangles a voxel) and a dark road
    // slab 2 cm over it, both in voxel row 2: the road's colour wins
    // wherever it lies, however many ground triangles reach the voxel; the
    // ground beside it stays green.
    const Vec3 green{0.2f, 0.5f, 0.1f};
    const Vec3 road{0.08f, 0.08f, 0.09f};
    for (const bool road_first : {false, true}) {
        BrickBuilder b;
        b.reset(0.5f);
        const auto ground = [&] {
            for (u32 z = 0; z < 32; ++z)
                for (u32 x = 0; x < 32; ++x) {
                    const float x0 = 0.125f * static_cast<float>(x), z0 = 0.125f * static_cast<float>(z);
                    const float x1 = x0 + 0.125f, z1 = z0 + 0.125f;
                    b.add_triangle({x0, 1.2f, z0}, {x0, 1.2f, z1}, {x1, 1.2f, z0}, green, false, 1.0f, {}, true);
                    b.add_triangle({x1, 1.2f, z0}, {x0, 1.2f, z1}, {x1, 1.2f, z1}, green, false, 1.0f, {}, true);
                }
        };
        const auto slab = [&] { // x 0 to 2 m, two big triangles
            b.add_triangle({0.0f, 1.22f, 0.0f}, {0.0f, 1.22f, 4.0f}, {2.0f, 1.22f, 0.0f}, road);
            b.add_triangle({2.0f, 1.22f, 0.0f}, {0.0f, 1.22f, 4.0f}, {2.0f, 1.22f, 4.0f}, road);
        };
        if (road_first) {
            slab();
            ground();
        } else {
            ground();
            slab();
        }
        const Brick brick = b.build();
        for (u32 z = 0; z < 8; ++z) {
            const u32 on = voxel_index(1, 2, z);
            const u32 beside = voxel_index(6, 2, z);
            GIANT_CHECK(brick.occupied(on) && brick.occupied(beside));
            GIANT_CHECK(near(unpack_color(brick.voxels[on]), road, 0.02f));
            GIANT_CHECK(dot(unpack_normal(brick.voxels[on]), {0, 1, 0}) > 0.99f);
            GIANT_CHECK(near(unpack_color(brick.voxels[beside]), green, 0.03f));
        }
    }
    // A wall standing on the ground, or a small flat thing over a corner of
    // the voxel, does not lie across it: the ground still mixes in.
    for (const bool wall : {true, false}) {
        BrickBuilder b;
        b.reset(0.5f);
        b.add_triangle({-1, 1.25f, -1}, {-1, 1.25f, 9}, {9, 1.25f, -1}, green, false, 1.0f, {}, true);
        if (wall) { // x = 0.25 m, upright, through voxel (0, 2, 0)
            b.add_triangle({0.25f, 0.0f, 0.0f}, {0.25f, 4.0f, 0.0f}, {0.25f, 0.0f, 4.0f}, road);
        } else { // a 0.2 m triangle on the ground in that voxel's corner
            b.add_triangle({0.05f, 1.27f, 0.05f}, {0.05f, 1.27f, 0.25f}, {0.25f, 1.27f, 0.05f}, road);
        }
        const Vec3 m = unpack_color(b.build().voxels[voxel_index(0, 2, 0)]);
        GIANT_CHECK(m.y > 0.2f && m.y < 0.45f); // between road and ground
    }
    // Only faces up, and only in fine voxels: an underside alone, or a road
    // slab in a 2 m voxel, leaves the ground mixed in.
    for (const bool coarse : {false, true}) {
        BrickBuilder b;
        const float s = coarse ? 2.0f : 0.5f;
        b.reset(s);
        b.add_triangle({0, 0.5f * s, 0}, {0, 0.5f * s, 8 * s}, {8 * s, 0.5f * s, 0}, green, false, 1.0f, {}, true);
        b.add_triangle({0, 0.51f * s, 0}, {8 * s, 0.51f * s, 0}, {0, 0.51f * s, 8 * s}, road); // facing down
        if (coarse) {
            b.add_triangle({0, 0.52f * s, 0}, {0, 0.52f * s, 8 * s}, {8 * s, 0.52f * s, 0}, road); // and up
        }
        const Vec3 m = unpack_color(b.build().voxels[voxel_index(0, 0, 0)]);
        GIANT_CHECK(m.y > 0.2f && m.y < 0.45f);
    }
    // A cut-out (grass cards) over the ground still mixes with it, as before.
    BrickBuilder b;
    b.reset(0.5f);
    b.add_triangle({-1, 1.25f, -1}, {-1, 1.25f, 9}, {9, 1.25f, -1}, {0.5f, 0.5f, 0.5f}, false, 1.0f, {}, true);
    b.add_triangle({0.1f, 1.25f, 0.1f}, {0.1f, 1.25f, 0.4f}, {0.4f, 1.25f, 0.1f}, {0.0f, 0.9f, 0.0f}, false, 0.5f);
    const Brick mixed = b.build();
    const Vec3 c = unpack_color(mixed.voxels[voxel_index(0, 2, 0)]);
    GIANT_CHECK(c.y > 0.55f && c.x < 0.45f);
}

GIANT_TEST("voxel: stand-in triangles mark their voxels and keep their own colour") {
    BrickBuilder b;
    b.reset(0.5f);
    // A grey floor over the whole layer, then a red stand-in over part of it.
    b.add_triangle({-1, 1.25f, -1}, {-1, 1.25f, 9}, {9, 1.25f, -1}, {0.5f, 0.5f, 0.5f});
    b.add_triangle({0.1f, 1.25f, 0.1f}, {0.1f, 1.25f, 0.4f}, {0.4f, 1.25f, 0.1f}, {0.9f, 0.0f, 0.0f}, true);
    const Brick brick = b.build();
    const u32 corner = voxel_index(0, 2, 0);
    const u32 other = voxel_index(5, 2, 5);
    GIANT_CHECK(brick.occupied(corner) && brick.stands_in(corner));
    GIANT_CHECK(near(unpack_color(brick.voxels[corner]), {0.9f, 0.0f, 0.0f}, 0.05f)); // not mixed with the floor
    GIANT_CHECK(brick.occupied(other) && !brick.stands_in(other));
    u32 stand = 0;
    for (const u32 w : brick.stand_in) stand += static_cast<u32>(std::popcount(w));
    GIANT_CHECK(stand == 1);
    // reset clears the stand-in sums too.
    b.reset(0.5f);
    b.add_triangle({0.1f, 1.25f, 0.1f}, {0.1f, 1.25f, 0.4f}, {0.4f, 1.25f, 0.1f}, {0.5f, 0.5f, 0.5f});
    GIANT_CHECK(!b.build().stands_in(corner));
}

namespace {
// A layer of voxel-sized cut-out cards at y = 1.25 (voxels 0.5 m: layer 2),
// each inset so it touches its own voxel only; `layers` copies stacked.
u32 card_layer(BrickBuilder& b, float coverage, u32 layers, bool stand_in = false) {
    const Vec3 color{0.2f, 0.6f, 0.1f};
    for (u32 l = 0; l < layers; ++l) {
        for (u32 z = 0; z < k_brick_edge; ++z) {
            for (u32 x = 0; x < k_brick_edge; ++x) {
                const float x0 = static_cast<float>(x) * 0.5f + 0.01f;
                const float z0 = static_cast<float>(z) * 0.5f + 0.01f;
                const float x1 = x0 + 0.48f;
                const float z1 = z0 + 0.48f;
                b.add_triangle({x0, 1.25f, z0}, {x0, 1.25f, z1}, {x1, 1.25f, z0}, color, stand_in, coverage);
                b.add_triangle({x1, 1.25f, z0}, {x0, 1.25f, z1}, {x1, 1.25f, z1}, color, stand_in, coverage);
            }
        }
    }
    return b.build().count();
}
} // namespace

GIANT_TEST("voxel: cut-out triangles fill voxels as often as they would hide what is behind") {
    BrickBuilder b;
    // One card of coverage c in a voxel hides about c * 0.92 (its inset
    // area) of it: over many seeds that share of the layer fills.
    for (const float coverage : {0.2f, 0.5f, 0.8f}) {
        u32 filled = 0;
        const u32 seeds = 64;
        for (u32 seed = 0; seed < seeds; ++seed) {
            b.reset(0.5f, seed);
            filled += card_layer(b, coverage, 1);
        }
        const float share = static_cast<float>(filled) / static_cast<float>(seeds * 64);
        const float expected = coverage * 0.48f * 0.48f / 0.25f;
        GIANT_CHECK(near(share, expected, 0.03f));
    }
    // Full coverage is solid: every voxel, whatever the seed.
    b.reset(0.5f, 9);
    GIANT_CHECK(card_layer(b, 1.0f, 1) == 64);
    // Denser (cards stacked) fills more; enough fills every voxel.
    b.reset(0.5f, 5);
    const u32 one = card_layer(b, 0.3f, 1);
    b.reset(0.5f, 5);
    const u32 three = card_layer(b, 0.3f, 3);
    b.reset(0.5f, 5);
    const u32 four = card_layer(b, 0.3f, 4);
    GIANT_CHECK(one < three && three <= four && four == 64);
    // The same seed builds the same brick (a rebuild does not flicker).
    b.reset(0.5f, 11);
    card_layer(b, 0.4f, 1);
    const Brick first = b.build();
    b.reset(0.5f, 11);
    card_layer(b, 0.4f, 1);
    GIANT_CHECK(b.build().occupancy == first.occupancy);
    // Nothing (or NaN) covered adds nothing.
    b.reset(0.5f, 1);
    GIANT_CHECK(b.add_triangle({0, 1.25f, 0}, {0, 1.25f, 4}, {4, 1.25f, 0}, {1, 1, 1}, false, 0.0f) == 0);
    GIANT_CHECK(b.add_triangle({0, 1.25f, 0}, {0, 1.25f, 4}, {4, 1.25f, 0}, {1, 1, 1}, false, k_nan) == 0);
    GIANT_CHECK(b.empty());
    // Thresholds stay in (0, 1].
    bool in_range = true;
    for (u32 i = 0; i < k_brick_voxels; ++i) in_range = in_range && b.threshold(i) > 0.0f && b.threshold(i) <= 1.0f;
    GIANT_CHECK(in_range);
}

GIANT_TEST("voxel: trees and cut-outs carry the leaf bit, walls do not, colours the same") {
    const Vec3 a{0.0f, 0.6f, 0.0f}, b{4.0f, 0.6f, 0.0f}, c{0.0f, 0.6f, 4.0f};
    const Vec3 green{0.1f, 0.4f, 0.1f};
    const auto built = [&](bool stand_in, float coverage, bool canopy, bool leaves, bool bare) {
        BrickBuilder builder;
        builder.reset(0.5f);
        builder.set_canopy(canopy, leaves, bare);
        builder.set_airy(canopy);
        // (Enough layers of a cut-out to fill every voxel it is in.)
        for (int i = 0; i < 12; ++i) builder.add_triangle(a, b, c, green, stand_in, coverage);
        return builder.build().voxels[voxel_index(1, 1, 1)];
    };
    const u32 wall = built(false, 1.0f, false, false, false);
    const u32 crate = built(true, 1.0f, false, false, false);
    const u32 grass = built(false, 0.5f, false, false, false);
    const u32 card = built(true, 0.5f, false, false, false);
    const u32 crown = built(true, 1.0f, true, true, false);
    const u32 trunk = built(true, 1.0f, true, false, true);
    const u32 big_trunk = built(false, 1.0f, true, false, true); // (one that stays a mesh far off)
    for (const u32 v : {wall, crate, grass, card, crown, trunk, big_trunk}) {
        GIANT_CHECK(v != 0 && near(unpack_color(v), green, 0.04f));
        // (But for the step of blue that keeps how a tree's turns with the year, mark_turn: a wall has none.)
        const u32 kept = ~(k_leaf_bit | 31u);
        GIANT_CHECK((v & kept) == (wall & kept) && unpack_normal(v) == unpack_normal(wall));
        const i32 blue = static_cast<i32>(v & 31u) - static_cast<i32>(wall & 31u);
        GIANT_CHECK((v & k_leaf_bit) != 0 ? std::abs(blue) <= 1 : blue == 0);
    }
    GIANT_CHECK((wall & k_leaf_bit) == 0 && (crate & k_leaf_bit) == 0);
    GIANT_CHECK((grass & k_leaf_bit) != 0 && (card & k_leaf_bit) != 0 && (crown & k_leaf_bit) != 0);
    GIANT_CHECK((trunk & k_leaf_bit) != 0 && (big_trunk & k_leaf_bit) != 0);
    // How it turns is kept in the colour, a step off at most and as often up as down; a wall says nothing.
    float off = 0.0f;
    u32 marks = 0;
    for (u32 low = 0; low < 1u << 16; ++low) {
        for (const u32 v : {low | k_leaf_bit | 128u << 16 | 255u << 24, low | 0u << 16 | 15u << 24}) {
            for (const Turn turn : {Turn::leaves, Turn::stays, Turn::grass}) {
                const u32 marked = mark_turn(v, turn);
                const u32 shift = cut_voxel(v) ? 5u : 0u, most = cut_voxel(v) ? 63u : 31u;
                const i32 step = static_cast<i32>((marked >> shift) & most) - static_cast<i32>((v >> shift) & most);
                const u32 was = (v >> shift) & most;
                GIANT_CHECK(turn_of(marked) == turn && mark_turn(marked, turn) == marked && (marked & ~(most << shift)) == (v & ~(most << shift)));
                GIANT_CHECK(std::abs(step) <= (was == 0 || was == most ? 2 : 1));
                off += static_cast<float>(step);
                ++marks;
            }
        }
    }
    GIANT_CHECK(std::fabs(off) / static_cast<float>(marks) < 0.05f);
    GIANT_CHECK(turn_of(wall) == Turn::stays && turn_of(pack_voxel({0.1f, 0.2f, 0.0f}, {0, 1, 0})) == Turn::stays);
    GIANT_CHECK(turn_of(crown) == Turn::leaves);
    for (const int pines : {0, 5, 7, 12}) {
        for (const bool stand_in : {false, true}) {
            BrickBuilder builder;
            builder.reset(0.5f);
            builder.set_canopy(true, true);
            builder.set_airy(true);
            for (int i = 0; i < 12; ++i) {
                builder.set_turn(i < pines ? Turn::stays : Turn::grass);
                builder.add_triangle(a, b, c, green, stand_in, 1.0f);
            }
            GIANT_CHECK(turn_of(builder.build().voxels[voxel_index(1, 1, 1)]) == (pines >= 6 ? Turn::stays : Turn::grass));
        }
    }
    // Leaves on wood that is more triangles than they are: the voxel is the leaves' colour and turns as they
    // do, near (0.5 m) and far (4 m), and a trunk alone under its crown as the leaves over it.
    for (const Turn leaf : {Turn::leaves, Turn::stays}) {
        for (const float size : {0.5f, 4.0f}) {
            BrickBuilder builder;
            builder.reset(size);
            builder.set_airy(true);
            const Vec3 up{0.0f, size, 0.0f};
            builder.set_canopy(true, false, true);
            builder.set_turn(leaf == Turn::leaves ? Turn::stays : Turn::leaves);
            const Vec3 at{1.4f * size, 1.4f * size, 1.4f * size};
            const Vec3 p{at.x + 0.1f * size, at.y, at.z}, q{at.x, at.y + 0.1f * size, at.z};
            for (int i = 0; i < 9; ++i) {
                builder.add_triangle(at, p, q, {0.2f, 0.1f, 0.05f}, true, 1.0f);
                builder.add_triangle(at + up, p + up, q + up, {0.2f, 0.1f, 0.05f}, true, 1.0f);
            }
            builder.set_canopy(true, true);
            builder.set_turn(leaf);
            for (int i = 0; i < 3; ++i) builder.add_triangle(at + up, p + up, q + up, green, true, 0.9f);
            const Brick brick = builder.build();
            GIANT_CHECK(turn_of(brick.voxels[voxel_index(1, 2, 1)]) == leaf);
            const u32 under = brick.voxels[voxel_index(1, 1, 1)];
            GIANT_CHECK(!cut_voxel(under) || turn_of(under) == leaf);
            GIANT_CHECK(cut_voxel(under) == (size > 1.0f));
        }
    }
    for (const Turns turns : {Turns{0.0f, 0.0f}, Turns{0.4f, 0.1f}, Turns{0.6f, 0.0f}, Turns{0.1f, 0.8f}, Turns{1.0f, 0.0f}}) {
        BrickBuilder builder;
        builder.reset(2.0f);
        builder.add_block({0.0f, 0.0f, 0.0f}, {16.0f, 16.0f, 16.0f}, green, 1.0f, turns);
        const u32 v = builder.build().voxels[voxel_index(1, 1, 1)];
        GIANT_CHECK(cut_voxel(v) && turn_of(v) == (turns.stays > 0.5f ? Turn::stays : turns.grass > 0.5f ? Turn::grass : Turn::leaves));
    }
    // A roof with leaves on it, and ground or a floor with grass standing in it, are no leaves.
    for (const bool roof : {true, false}) {
        BrickBuilder builder;
        builder.reset(0.5f);
        builder.add_triangle(a, b, c, green, roof, 1.0f, {}, !roof);
        builder.set_canopy(roof, roof);
        builder.set_airy(roof);
        for (int i = 0; i < 12; ++i) builder.add_triangle(a, b, c, green, true, roof ? 1.0f : 0.5f);
        const Brick brick = builder.build();
        const u32 v = brick.voxels[voxel_index(1, 1, 1)];
        GIANT_CHECK(v != 0 && brick.stands_in(voxel_index(1, 1, 1)) && (v & k_leaf_bit) == 0);
    }
    // (Greys stay grey: as many steps of green as of red and blue.)
    for (float g = 0.0f; g <= 1.0f; g += 0.05f) {
        const Vec3 grey = unpack_color(pack_voxel({g, g, g}, {0, 1, 0}));
        GIANT_CHECK(grey.x == grey.y && grey.y == grey.z);
    }
}

GIANT_TEST("voxel: a cut-out bigger than the brick, or across its edge, counts only its part inside") {
    BrickBuilder b;
    // One huge triangle over the whole layer: each voxel gets a voxel's
    // face of it, so 30% coverage fills about 30%, not all.
    u32 filled = 0;
    const u32 seeds = 64;
    for (u32 seed = 0; seed < seeds; ++seed) {
        b.reset(0.5f, seed);
        b.add_triangle({-50, 1.25f, -50}, {-50, 1.25f, 100}, {100, 1.25f, -50}, {0.2f, 0.6f, 0.1f}, false, 0.3f);
        filled += b.build().count();
    }
    GIANT_CHECK(near(static_cast<float>(filled) / static_cast<float>(seeds * 64), 0.3f, 0.03f));
    // A card half over the brick's +x edge (the last column): half its
    // area is inside, in one voxel, so it fills as a half-sized card does.
    u32 across = 0;
    u32 half = 0;
    for (u32 seed = 0; seed < 256; ++seed) {
        b.reset(0.5f, seed);
        b.add_triangle({3.75f, 1.25f, 0.0f}, {3.75f, 1.25f, 0.5f}, {4.25f, 1.25f, 0.0f}, {1, 1, 1}, false, 0.8f);
        b.add_triangle({4.25f, 1.25f, 0.0f}, {3.75f, 1.25f, 0.5f}, {4.25f, 1.25f, 0.5f}, {1, 1, 1}, false, 0.8f);
        across += b.build().count();
        b.reset(0.5f, seed);
        b.add_triangle({3.75f, 1.25f, 0.0f}, {3.75f, 1.25f, 0.5f}, {4.0f, 1.25f, 0.0f}, {1, 1, 1}, false, 0.8f);
        b.add_triangle({4.0f, 1.25f, 0.0f}, {3.75f, 1.25f, 0.5f}, {4.0f, 1.25f, 0.5f}, {1, 1, 1}, false, 0.8f);
        half += b.build().count();
    }
    GIANT_CHECK(across == half);
    GIANT_CHECK(near(static_cast<float>(across) / 256.0f, 0.4f, 0.08f));
}

GIANT_TEST("voxel: a thin cut-out stand-in over solid ground leaves the ground, not a hole") {
    BrickBuilder b;
    b.reset(0.5f, 3);
    // Grey ground (solid, stays a mesh) and a barely-there green stand-in
    // in every voxel of the layer.
    b.add_triangle({-1, 1.25f, -1}, {-1, 1.25f, 9}, {9, 1.25f, -1}, {0.5f, 0.5f, 0.5f});
    const u32 count = card_layer(b, 0.05f, 1, true);
    GIANT_CHECK(count == 64);
    const Brick brick = b.build();
    u32 stand = 0;
    u32 green = 0;
    for (u32 z = 0; z < k_brick_edge; ++z) {
        for (u32 x = 0; x < k_brick_edge; ++x) {
            const u32 i = voxel_index(x, 2, z);
            if (brick.stands_in(i)) {
                ++stand;
                green += near(unpack_color(brick.voxels[i]), {0.2f, 0.6f, 0.1f}, 0.05f) ? 1u : 0u;
            } else {
                GIANT_CHECK(near(unpack_color(brick.voxels[i]), {0.5f, 0.5f, 0.5f}, 0.05f)); // the ground's own
            }
        }
    }
    GIANT_CHECK(stand < 16 && green == stand); // few, and those keep the grass's colour
}

GIANT_TEST("voxel: a triangle can face another way for lighting (leafy crowns)") {
    BrickBuilder b;
    b.reset(0.5f);
    // A floor triangle (facing up) told to face +x.
    b.add_triangle({0.1f, 1.25f, 0.1f}, {0.1f, 1.25f, 0.4f}, {0.4f, 1.25f, 0.1f}, {1, 1, 1}, false, 1.0f, {3, 0, 0});
    Brick brick = b.build();
    const u32 i = voxel_index(0, 2, 0);
    GIANT_CHECK(brick.occupied(i) && dot(unpack_normal(brick.voxels[i]), {1, 0, 0}) > 0.95f);
    // Zero or not finite: its own facing.
    for (const Vec3& facing : {Vec3{}, Vec3{k_nan, 0, 0}, Vec3{std::numeric_limits<float>::infinity(), 0, 0}}) {
        b.reset(0.5f);
        b.add_triangle({0.1f, 1.25f, 0.1f}, {0.1f, 1.25f, 0.4f}, {0.4f, 1.25f, 0.1f}, {1, 1, 1}, false, 1.0f, facing);
        brick = b.build();
        GIANT_CHECK(brick.occupied(i) && dot(unpack_normal(brick.voxels[i]), {0, 1, 0}) > 0.95f);
    }
}

GIANT_TEST("voxel: an object far smaller than a voxel adds as a point what its triangles would") {
    // A small closed box (12 triangles) well inside voxel (2, 3, 4) of 1 m voxels, tilted so its
    // faces sum to no facing in all.
    const Vec3 lo{2.30f, 3.35f, 4.40f};
    const Vec3 hi{2.55f, 3.60f, 4.70f};
    const std::array<Vec3, 8> c{Vec3{lo.x, lo.y, lo.z}, Vec3{hi.x, lo.y, lo.z}, Vec3{hi.x, hi.y, lo.z}, Vec3{lo.x, hi.y, lo.z},
                                Vec3{lo.x, lo.y, hi.z}, Vec3{hi.x, lo.y, hi.z}, Vec3{hi.x, hi.y, hi.z}, Vec3{lo.x, hi.y, hi.z}};
    const std::array<std::array<u32, 3>, 12> faces{{{0, 2, 1}, {0, 3, 2}, {4, 5, 6}, {4, 6, 7}, {0, 1, 5}, {0, 5, 4},
                                                    {3, 7, 6}, {3, 6, 2}, {0, 4, 7}, {0, 7, 3}, {1, 2, 6}, {1, 6, 5}}};
    float area = 0.0f;
    Vec3 normals{};
    for (const auto& f : faces) {
        const Vec3 n = cross(c[f[1]] - c[f[0]], c[f[2]] - c[f[0]]);
        area += 0.5f * length(n);
        normals += normalize_or_zero(n);
    }
    const Vec3 colour{0.6f, 0.4f, 0.2f};
    const Vec3 middle = (lo + hi) * 0.5f;
    for (const float coverage : {1.0f, 0.4f}) {
        for (u32 seed = 0; seed < 8; ++seed) {
            BrickBuilder by_triangles;
            by_triangles.reset(1.0f, seed);
            for (const auto& f : faces) by_triangles.add_triangle(c[f[0]], c[f[1]], c[f[2]], colour, false, coverage);
            BrickBuilder by_point;
            by_point.reset(1.0f, seed);
            GIANT_CHECK(by_point.add_point(middle, 12, area, normals, colour, false, coverage) == 1);
            const Brick a = by_triangles.build();
            const Brick b = by_point.build();
            GIANT_CHECK(a.occupancy == b.occupancy && a.voxels == b.voxels && a.stand_in == b.stand_in);
        }
    }
    // A stand-in's point is one; outside the brick, nothing covered, no triangles or NaN: nothing.
    BrickBuilder b;
    b.reset(1.0f, 3);
    b.add_point(middle, 12, area, normals, colour, true, 1.0f);
    GIANT_CHECK(b.build().stands_in(voxel_index(2, 3, 4)));
    b.reset(1.0f, 3);
    GIANT_CHECK(b.add_point({8.5f, 1.0f, 1.0f}, 12, area, normals, colour) == 0);
    GIANT_CHECK(b.add_point({-0.1f, 1.0f, 1.0f}, 12, area, normals, colour) == 0);
    GIANT_CHECK(b.add_point(middle, 12, area, normals, colour, false, 0.0f) == 0);
    GIANT_CHECK(b.add_point(middle, 0, area, normals, colour) == 0);
    GIANT_CHECK(b.add_point({k_nan, 1.0f, 1.0f}, 12, area, normals, colour) == 0);
    GIANT_CHECK(b.empty());
}

GIANT_TEST("voxel: a triangle outside the brick, or with no area, adds nothing") {
    BrickBuilder b;
    b.reset(1.0f);
    GIANT_CHECK(b.add_triangle({10, 0, 0}, {11, 0, 0}, {10, 1, 0}, {1, 1, 1}) == 0);
    GIANT_CHECK(b.add_triangle({-3, 0, 0}, {-2, 0, 0}, {-3, 1, 0}, {1, 1, 1}) == 0);
    GIANT_CHECK(b.add_triangle({1, 1, 1}, {2, 2, 2}, {3, 3, 3}, {1, 1, 1}) == 0); // a line
    GIANT_CHECK(b.add_triangle({k_nan, 1, 1}, {2, 2, 2}, {3, 1, 3}, {1, 1, 1}) == 0);
    GIANT_CHECK(b.empty() && b.build().empty());
}

GIANT_TEST("voxel: a closed box voxelizes as a watertight shell with outward normals") {
    // A 2.6 m cube centred in a 4 m brick of 0.5 m voxels.
    BrickBuilder b;
    b.reset(0.5f);
    const float lo = 0.7f;
    const float hi = 3.3f;
    const Vec3 p[8] = {{lo, lo, lo}, {hi, lo, lo}, {hi, hi, lo}, {lo, hi, lo},
                       {lo, lo, hi}, {hi, lo, hi}, {hi, hi, hi}, {lo, hi, hi}};
    const int faces[6][4] = {{0, 3, 2, 1}, {4, 5, 6, 7}, {0, 1, 5, 4}, {3, 7, 6, 2}, {0, 4, 7, 3}, {1, 2, 6, 5}};
    for (const auto& f : faces) {
        b.add_triangle(p[f[0]], p[f[1]], p[f[2]], {1, 0, 0});
        b.add_triangle(p[f[0]], p[f[2]], p[f[3]], {1, 0, 0});
    }
    const Brick brick = b.build();
    // Voxels 1..6 on each axis are touched by the box's surface; 2..5 inside
    // (the faces at 0.7 and 3.3 sit in voxels 1 and 6).
    bool shell = true;
    bool normals_out = true;
    for (u32 z = 0; z < 8; ++z)
        for (u32 y = 0; y < 8; ++y)
            for (u32 x = 0; x < 8; ++x) {
                const bool in_box = x >= 1 && x <= 6 && y >= 1 && y <= 6 && z >= 1 && z <= 6;
                const bool inside = x >= 2 && x <= 5 && y >= 2 && y <= 5 && z >= 2 && z <= 5;
                const bool expect = in_box && !inside;
                const u32 i = voxel_index(x, y, z);
                shell = shell && brick.occupied(i) == expect;
                if (expect) {
                    const Vec3 out = normalize_or_zero(Vec3{static_cast<float>(x) - 3.5f, static_cast<float>(y) - 3.5f,
                                                            static_cast<float>(z) - 3.5f});
                    normals_out = normals_out && dot(unpack_normal(brick.voxels[i]), out) > 0.3f;
                }
            }
    GIANT_CHECK(shell);
    GIANT_CHECK(normals_out);
    GIANT_CHECK(brick.count() == 6 * 6 * 6 - 4 * 4 * 4);
}

GIANT_TEST("voxel: clipmap levels double, slots are stable and unique") {
    ClipmapDesc desc;
    desc.levels = 4;
    desc.voxel_size = 0.25f;
    desc.bricks_per_axis = 8;
    Clipmap clip(desc);
    GIANT_CHECK(clip.voxel_size(0) == 0.25 && clip.voxel_size(3) == 2.0 && clip.brick_size(1) == 4.0);
    const auto first = clip.recenter({0, 0, 0});
    GIANT_CHECK(first.size() == 4);
    for (const BrickBox& b : first) GIANT_CHECK(b.count() == 512);
    GIANT_CHECK(clip.origin(0) == (BrickCoord{-4, -4, -4}));
    GIANT_CHECK(clip.contains(0, {3, 3, 3}) && !clip.contains(0, {4, 0, 0}) && clip.contains(0, {-4, -4, -4}));
    // Every brick of the window has its own slot.
    std::set<u32> slots;
    for (i32 z = -4; z < 4; ++z)
        for (i32 y = -4; y < 4; ++y)
            for (i32 x = -4; x < 4; ++x) slots.insert(clip.slot(0, {x, y, z}));
    GIANT_CHECK(slots.size() == 512 && *slots.rbegin() == 511);
    // Bricks a box touches, clipped to the window.
    const BrickBox touched = clip.bricks_touching(0, {-0.1, 0.0, 0.0}, {2.1, 0.5, 0.5});
    GIANT_CHECK(touched.min == (BrickCoord{-1, 0, 0}) && touched.max == (BrickCoord{2, 1, 1}));
    GIANT_CHECK(clip.bricks_touching(0, {100, 0, 0}, {101, 1, 1}).count() == 0);
    const BrickBox ground = clip.bricks_touching(0, {-1000, -0.01, -1000}, {1000, 0.01, 1000});
    GIANT_CHECK(ground.count() == 8 * 8 * 2);
    // From level 0's bricks at its corners: the same bricks on every level, either side of zero.
    {
        Clipmap far_clip(ClipmapDesc{});
        far_clip.recenter({-37.3, 12.9, 4001.2});
        const DVec3 boxes[][2] = {{{-40.1, 10.0, 3999.9}, {-33.7, 19.5, 4003.0}}, {{-1.0, -1.0, 3990.0}, {1.0, 1.0, 4010.0}},
                                  {{-300.2, -64.0, 3700.0}, {-299.9, -63.9, 3700.1}}, {{-5000.0, -5000.0, -5000.0}, {5000.0, 5000.0, 9000.0}},
                                  {{-36.0, 12.0, 4000.0}, {-36.0, 12.0, 4000.0}}};
        bool same = true;
        u64 touched_any = 0;
        for (const auto& b : boxes) {
            const BrickCoord lo = far_clip.brick_at(0, b[0]), hi = far_clip.brick_at(0, b[1]);
            for (u32 level = 0; level < far_clip.levels(); ++level) {
                const BrickBox by_place = far_clip.bricks_touching(level, b[0], b[1]);
                const BrickBox by_brick = far_clip.bricks_between(level, lo, hi);
                same = same && by_place.count() == by_brick.count() &&
                       (by_place.count() == 0 || (by_place.min == by_brick.min && by_place.max == by_brick.max));
                touched_any += by_place.count();
            }
        }
        GIANT_CHECK(same && touched_any > 100);
    }
}

GIANT_TEST("voxel: moving the camera brings in exactly the new slabs") {
    ClipmapDesc desc;
    desc.levels = 3;
    desc.voxel_size = 0.5f; // bricks: 4, 8, 16 m
    desc.bricks_per_axis = 8;
    Clipmap clip(desc);
    clip.recenter({1, 1, 1});
    // Within a brick of the centre: nothing moves.
    GIANT_CHECK(clip.recenter({5, 1, 1}).empty()); // level 0: one brick over
    GIANT_CHECK(clip.recenter({1, 1, 1}).empty());
    // Walk diagonally; each step's new bricks are the new window minus the old.
    DVec3 cam{1, 1, 1};
    bool exact = true;
    for (int step = 0; step < 40; ++step) {
        std::vector<BrickCoord> before;
        for (u32 l = 0; l < clip.levels(); ++l) before.push_back(clip.origin(l));
        cam = cam + DVec3{3.7, -1.3, 2.9};
        const auto boxes = clip.recenter(cam);
        std::multiset<Key> got;
        for (const BrickBox& b : boxes) add_box(got, b);
        std::multiset<Key> want;
        for (u32 l = 0; l < clip.levels(); ++l) {
            const BrickCoord o = clip.origin(l);
            const BrickCoord p = before[l];
            for (i32 z = o.z; z < o.z + 8; ++z)
                for (i32 y = o.y; y < o.y + 8; ++y)
                    for (i32 x = o.x; x < o.x + 8; ++x) {
                        const bool was = x >= p.x && x < p.x + 8 && y >= p.y && y < p.y + 8 && z >= p.z && z < p.z + 8;
                        if (!was) want.insert({l, x, y, z});
                    }
            // The camera stays well inside every window.
            const BrickCoord c = clip.brick_at(l, cam);
            exact = exact && c.x - o.x >= 2 && o.x + 8 - c.x >= 3 && c.y - o.y >= 2 && c.z - o.z >= 2;
        }
        exact = exact && got == want; // also: no brick twice
    }
    GIANT_CHECK(exact);
    // A jump past the window refills it whole; reset() refills every level.
    const auto jump = clip.recenter({10000, 0, 0});
    u64 total = 0;
    for (const BrickBox& b : jump) total += b.count();
    GIANT_CHECK(total == 3 * 512);
    clip.reset();
    GIANT_CHECK(clip.recenter({10000, 0, 0}).size() == 3);
}

GIANT_TEST("voxel: far and NaN positions do not overflow brick coordinates") {
    Clipmap clip;
    const BrickCoord far = clip.brick_at(0, {1e300, -1e300, k_nan});
    GIANT_CHECK(far.x == 1 << 29 && far.y == -(1 << 29) && far.z == -(1 << 29));
    clip.recenter({1e300, 0, 0});
    GIANT_CHECK(clip.contains(0, clip.brick_at(0, {1e300, 0, 0})));
    GIANT_CHECK(clip.slot(0, clip.brick_at(0, {1e300, 0, 0})) < clip.slots_per_level());
}

GIANT_TEST("voxel: a cut voxel keeps its slab in sixteenths, at least one, facing up") {
    const Vec3 c{0.2f, 0.6f, 0.1f};
    const u32 v = pack_cut_voxel(c, 0.3f, 0.55f);
    GIANT_CHECK(cut_voxel(v) && !water_voxel(v) && cut_bottom(v) == 4.0f / 16.0f && cut_top(v) == 9.0f / 16.0f);
    GIANT_CHECK(unpack_normal(v) == (Vec3{0.0f, 1.0f, 0.0f}) && std::fabs(unpack_color(v).y - 0.6f) < 0.05f);
    // The least from the bottom is an eighth (0, 0 is water's); elsewhere a sixteenth.
    const u32 thin = pack_cut_voxel(c, 0.0f, 0.01f);
    GIANT_CHECK(cut_voxel(thin) && !water_voxel(thin) && cut_bottom(thin) == 0.0f && cut_top(thin) == 2.0f / 16.0f);
    const u32 high = pack_cut_voxel(c, 0.99f, 0.995f);
    GIANT_CHECK(cut_bottom(high) == 15.0f / 16.0f && cut_top(high) == 1.0f);
    // A top under its bottom, or what is no number: never less than the bottom's sixteenth; the whole height.
    const float nan = std::numeric_limits<float>::quiet_NaN();
    const u32 upside = pack_cut_voxel(c, 0.5f, 0.2f);
    GIANT_CHECK(cut_bottom(upside) == 0.5f && cut_top(upside) == 9.0f / 16.0f);
    const u32 unknown = pack_cut_voxel(c, nan, nan);
    GIANT_CHECK(cut_voxel(unknown) && cut_bottom(unknown) == 0.0f && cut_top(unknown) == 1.0f);
    // A thin wood's crowns kept, in quarters, in the colour's lowest red and blue bits: all by
    // default and for any share from 7/8 up or under 1/8; the slab and colour as without.
    GIANT_CHECK(cut_keep(v) == 1.0f && cut_keep(pack_cut_voxel(c, 0.3f, 0.55f, 0.9f)) == 1.0f &&
                cut_keep(pack_cut_voxel(c, 0.3f, 0.55f, 0.1f)) == 1.0f && cut_keep(pack_cut_voxel(c, 0.3f, 0.55f, nan)) == 1.0f);
    for (const float keep : {0.25f, 0.5f, 0.75f}) {
        for (const Vec3 shade : {Vec3{0.0f, 0.0f, 0.0f}, c, Vec3{1.0f, 1.0f, 1.0f}}) {
            const u32 k = pack_cut_voxel(shade, 0.3f, 0.55f, keep);
            GIANT_CHECK(cut_keep(k) == keep && cut_voxel(k) && !water_voxel(k) && cut_bottom(k) == 4.0f / 16.0f &&
                        cut_top(k) == 9.0f / 16.0f);
            const Vec3 got = unpack_color(k);
            GIANT_CHECK(std::fabs(got.x - shade.x) < 0.07f && std::fabs(got.y - shade.y) < 0.05f && std::fabs(got.z - shade.z) < 0.07f);
        }
    }
    // Rounded alike whatever is kept: a dark wood's colour the same in each (no seams of hue
    // where woods kept by different shares meet).
    const Vec3 dark{0.04f, 0.09f, 0.025f};
    const Vec3 all = unpack_color(pack_cut_voxel(dark, 0.0f, 1.0f));
    for (const float keep : {0.25f, 0.5f, 0.75f}) {
        GIANT_CHECK(unpack_color(pack_cut_voxel(dark, 0.0f, 1.0f, keep)) == all);
    }
    GIANT_CHECK(std::fabs(all.x - dark.x) < 0.3f * dark.x && std::fabs(all.y - dark.y) < 0.1f * dark.y &&
                std::fabs(all.z - dark.z) < 0.5f * dark.z);
    GIANT_CHECK(cut_keep(pack_voxel(c, {0.0f, 1.0f, 0.0f})) == 1.0f && cut_keep(pack_voxel({1.0f, 1.0f, 1.0f}, {0.0f, 1.0f, 0.0f})) == 1.0f);
    // Not cut: the whole of it.
    GIANT_CHECK(cut_bottom(pack_voxel(c, {0.0f, 1.0f, 0.0f})) == 0.0f && cut_top(pack_voxel(c, {0.0f, 1.0f, 0.0f})) == 1.0f);
}

GIANT_TEST("voxel: water voxels have their own normal code, facing up; no other normal makes it") {
    const u32 w = pack_water_voxel({0.02f, 0.05f, 0.06f});
    GIANT_CHECK(water_voxel(w) && unpack_normal(w) == (Vec3{0.0f, 1.0f, 0.0f}));
    GIANT_CHECK(std::fabs(unpack_color(w).z - 0.06f) < 0.01f);
    // Every direction, near -Z most of all (where the code lies), packs as something else.
    for (int i = 0; i < 2000; ++i) {
        const float a = static_cast<float>(i) * 0.731f;
        const float b = static_cast<float>(i) * 0.377f;
        const Vec3 n{std::cos(a) * std::sin(b) * 1e-3f, std::sin(a) * std::sin(b) * 1e-3f, i % 2 == 0 ? -1.0f : std::cos(b)};
        GIANT_CHECK(!water_voxel(pack_voxel({0.5f, 0.5f, 0.5f}, n)));
        // (Nor a cut voxel's, -X most of all: the first octahedral byte 0.)
        const Vec3 m{-1.0f, n.x, n.y};
        GIANT_CHECK(!cut_voxel(pack_voxel({0.5f, 0.5f, 0.5f}, n)) && !cut_voxel(pack_voxel({0.5f, 0.5f, 0.5f}, m)));
    }
    GIANT_CHECK(!water_voxel(pack_voxel({1.0f, 0.0f, 0.0f}, {-1e-9f, -1e-9f, -1.0f})));
    GIANT_CHECK(unpack_normal(pack_voxel({1.0f, 0.0f, 0.0f}, {-1e-9f, -1e-9f, -1.0f})).z < -0.99f);
}

GIANT_TEST("voxel: water's surface wins over the bed at the shore, a stand-in over the water") {
    BrickBuilder builder;
    builder.reset(1.0f);
    // A sloping bed through the brick, water level at 4 m, a stand-in at one corner.
    builder.add_triangle({0.0f, 2.0f, 0.0f}, {0.0f, 6.0f, 8.0f}, {8.0f, 2.0f, 0.0f}, {0.6f, 0.5f, 0.4f});
    builder.add_triangle({8.0f, 2.0f, 0.0f}, {0.0f, 6.0f, 8.0f}, {8.0f, 6.0f, 8.0f}, {0.6f, 0.5f, 0.4f});
    builder.add_water_triangle({0.0f, 4.2f, 0.0f}, {8.0f, 4.2f, 0.0f}, {0.0f, 4.2f, 8.0f}, {0.02f, 0.05f, 0.06f});
    builder.add_water_triangle({8.0f, 4.2f, 0.0f}, {8.0f, 4.2f, 8.0f}, {0.0f, 4.2f, 8.0f}, {0.02f, 0.05f, 0.06f});
    builder.add_triangle({7.1f, 4.1f, 7.1f}, {7.9f, 4.1f, 7.1f}, {7.1f, 4.9f, 7.9f}, {0.1f, 0.5f, 0.1f}, true);
    const Brick brick = builder.build();
    u32 water = 0;
    for (u32 x = 0; x < 8; ++x) {
        for (u32 z = 0; z < 8; ++z) {
            const u32 i = voxel_index(x, 4, z);
            GIANT_CHECK(brick.occupied(i));
            water += water_voxel(brick.voxels[i]) ? 1u : 0u;
        }
    }
    // Every voxel of the level layer water but the stand-in's.
    GIANT_CHECK(water == 63 && brick.stands_in(voxel_index(7, 4, 7)) && !water_voxel(brick.voxels[voxel_index(7, 4, 7)]));
    // The bed elsewhere stays the bed.
    GIANT_CHECK(brick.occupied(voxel_index(3, 2, 0)) && !water_voxel(brick.voxels[voxel_index(3, 2, 0)]));
}

GIANT_TEST("voxel: a narrow river in a coarse voxel gives way to the valley, water alone stays") {
    BrickBuilder builder;
    builder.reset(16.0f);
    // A valley floor at 8 m across the brick, a river 4 m wide along z at
    // 8.5 m in the first column of voxels, and a pond alone higher up.
    builder.add_triangle({0.0f, 8.0f, 0.0f}, {0.0f, 8.0f, 128.0f}, {128.0f, 8.0f, 0.0f}, {0.4f, 0.4f, 0.3f});
    builder.add_triangle({128.0f, 8.0f, 0.0f}, {0.0f, 8.0f, 128.0f}, {128.0f, 8.0f, 128.0f}, {0.4f, 0.4f, 0.3f});
    builder.add_water_triangle({6.0f, 8.5f, 0.0f}, {10.0f, 8.5f, 0.0f}, {6.0f, 8.5f, 128.0f}, {0.0f, 0.1f, 0.1f});
    builder.add_water_triangle({10.0f, 8.5f, 0.0f}, {10.0f, 8.5f, 128.0f}, {6.0f, 8.5f, 128.0f}, {0.0f, 0.1f, 0.1f});
    // Wide water over the valley's other side (it covers the voxel): water.
    builder.add_water_triangle({64.0f, 9.0f, 0.0f}, {128.0f, 9.0f, 0.0f}, {64.0f, 9.0f, 128.0f}, {0.0f, 0.1f, 0.1f});
    builder.add_water_triangle({128.0f, 9.0f, 0.0f}, {128.0f, 9.0f, 128.0f}, {64.0f, 9.0f, 128.0f}, {0.0f, 0.1f, 0.1f});
    // A sliver of water with nothing else in its voxels, up high: water.
    builder.add_water_triangle({0.0f, 100.0f, 0.0f}, {2.0f, 100.0f, 0.0f}, {0.0f, 100.0f, 2.0f}, {0.0f, 0.1f, 0.1f});
    const Brick brick = builder.build();
    GIANT_CHECK(brick.occupied(voxel_index(0, 0, 3)) && !water_voxel(brick.voxels[voxel_index(0, 0, 3)]));
    GIANT_CHECK(brick.occupied(voxel_index(6, 0, 3)) && water_voxel(brick.voxels[voxel_index(6, 0, 3)]));
    GIANT_CHECK(brick.occupied(voxel_index(0, 6, 0)) && water_voxel(brick.voxels[voxel_index(0, 6, 0)]));
}

GIANT_TEST("voxel: a block of small things fills voxels by its cover, as stand-ins") {
    BrickBuilder b;
    b.reset(2.0f, 7);
    const Vec3 green{0.1f, 0.5f, 0.1f};
    // Wholly covered: every voxel under it, from the ground to its top, and no other.
    GIANT_CHECK(b.add_block({0.0f, 2.0f, 0.0f}, {8.0f, 7.0f, 4.0f}, green, 1.0f) == 4 * 3 * 2);
    Brick brick = b.build();
    GIANT_CHECK(brick.count() == 4 * 3 * 2);
    const u32 inside = voxel_index(1, 2, 1);
    GIANT_CHECK(brick.occupied(inside) && brick.stands_in(inside) && !brick.occupied(voxel_index(1, 0, 1)) &&
                !brick.occupied(voxel_index(1, 4, 1)) && !brick.occupied(voxel_index(1, 2, 2)) && !brick.occupied(voxel_index(4, 2, 1)));
    GIANT_CHECK(unpack_normal(brick.voxels[inside]).y > 0.99f && std::fabs(unpack_color(brick.voxels[inside]).y - 0.5f) < 0.05f);
    // Closed (k_wood_closed): whole (a far wood's gaps are too small to see from afar; picked out at
    // random they showed as a checker of cubes), all its crowns kept. Just under it: a thin wood
    // still, three quarters kept (whole, it stood as a pale panel among its neighbours' crowns).
    // Thinly covered (from a quarter of
    // k_wood_whole): every voxel, keeping its share of crowns, in quarters (so its voxels are
    // crowns with the ground between, not pale blocks). Thinner still: about that share of a
    // quarter's columns, each whole up its height (filled or not by squares), the same ones each
    // time, keeping a quarter; none: nothing; outside or empty: nothing.
    b.reset(2.0f, 7);
    b.add_block({0.0f, 0.0f, 0.0f}, {16.0f, 16.0f, 16.0f}, green, 0.7f);
    brick = b.build();
    GIANT_CHECK(brick.count() == 512 && cut_keep(brick.voxels[inside]) == 1.0f);
    b.reset(2.0f, 7);
    b.add_block({0.0f, 0.0f, 0.0f}, {16.0f, 16.0f, 16.0f}, green, k_wood_closed);
    brick = b.build();
    GIANT_CHECK(brick.count() == 512 && cut_keep(brick.voxels[inside]) == 1.0f);
    b.reset(2.0f, 7);
    b.add_block({0.0f, 0.0f, 0.0f}, {16.0f, 16.0f, 16.0f}, green, k_wood_closed - 0.02f);
    brick = b.build();
    GIANT_CHECK(brick.count() == 512 && cut_keep(brick.voxels[inside]) == 0.75f);
    b.reset(2.0f, 7);
    b.add_block({0.0f, 0.0f, 0.0f}, {16.0f, 16.0f, 16.0f}, green, 0.2f);
    brick = b.build();
    GIANT_CHECK(brick.count() == 512 && cut_keep(brick.voxels[inside]) == 0.5f); // (0.2 / 0.35: about 0.57)
    GIANT_CHECK(std::fabs(unpack_color(brick.voxels[inside]).y - 0.5f) < 0.05f);
    b.reset(2.0f, 7);
    b.add_block({0.0f, 0.0f, 0.0f}, {16.0f, 16.0f, 16.0f}, green, 0.3f);
    GIANT_CHECK(cut_keep(b.build().voxels[inside]) == 0.75f);
    b.reset(2.0f, 7);
    b.add_block({0.0f, 0.0f, 0.0f}, {16.0f, 16.0f, 16.0f}, green, 0.04f);
    brick = b.build();
    GIANT_CHECK(brick.count() > 512 / 5 && brick.count() < 512 * 8 / 10 && brick.count() % 8 == 0);
    for (u32 k = 0; k < k_brick_voxels; ++k) {
        GIANT_CHECK(!brick.occupied(k) || cut_keep(brick.voxels[k]) == 0.25f);
    }
    // As coarse as k_thin_voxel: no gaps (they would sparkle), a lower slab coloured towards its
    // ground by what is not wood, all kept.
    b.reset(k_thin_voxel, 7);
    const Vec3 soil{0.3f, 0.2f, 0.1f};
    b.add_triangle({0.0f, 0.5f * k_thin_voxel, 0.0f}, {0.0f, 0.5f * k_thin_voxel, k_thin_voxel},
                   {k_thin_voxel, 0.5f * k_thin_voxel, 0.0f}, soil, false, 1.0f, {}, true);
    b.add_block({0.0f, 0.5f * k_thin_voxel, 0.0f}, {k_thin_voxel, 0.5f * k_thin_voxel + 12.0f, k_thin_voxel}, green, 0.15f);
    const Brick coarse_brick = b.build();
    const u32 coarse = coarse_brick.voxels[voxel_index(0, 0, 0)];
    GIANT_CHECK(coarse_brick.occupied(voxel_index(0, 0, 0)) && cut_voxel(coarse) && cut_keep(coarse) == 1.0f);
    GIANT_CHECK(cut_top(coarse) < 0.5f + 12.0f / k_thin_voxel - 1.0f / 16.0f);
    GIANT_CHECK(unpack_color(coarse).x > 0.08f && unpack_color(coarse).y < 0.45f);
    // A wood going on up into the next voxel: whole to it there (no gap between the two).
    b.reset(k_thin_voxel, 7);
    b.add_block({0.0f, 0.75f * k_thin_voxel, 0.0f}, {k_thin_voxel, 1.25f * k_thin_voxel, k_thin_voxel}, green, 0.15f);
    const Brick across = b.build();
    GIANT_CHECK(cut_top(across.voxels[voxel_index(0, 0, 0)]) == 1.0f && cut_bottom(across.voxels[voxel_index(0, 1, 0)]) == 0.0f &&
                cut_top(across.voxels[voxel_index(0, 1, 0)]) < 0.25f);
    for (u32 z = 0; z < 8; ++z) {
        for (u32 x = 0; x < 8; ++x) {
            for (u32 y = 1; y < 8; ++y) {
                GIANT_CHECK(brick.occupied(voxel_index(x, y, z)) == brick.occupied(voxel_index(x, 0, z)));
            }
        }
    }
    BrickBuilder again;
    again.reset(2.0f, 7);
    again.add_block({0.0f, 0.0f, 0.0f}, {16.0f, 16.0f, 16.0f}, green, 0.04f);
    GIANT_CHECK(again.build().occupancy == brick.occupancy);
    b.reset(2.0f, 7);
    GIANT_CHECK(b.add_block({0.0f, 0.0f, 0.0f}, {16.0f, 16.0f, 16.0f}, green, 0.0f) == 0 &&
                b.add_block({16.0f, 0.0f, 0.0f}, {20.0f, 4.0f, 4.0f}, green, 1.0f) == 0 &&
                b.add_block({4.0f, 4.0f, 4.0f}, {4.0f, 8.0f, 8.0f}, green, 1.0f) == 0 && b.empty());
    // What is no number is nothing; a block partly outside is its part inside.
    const float nan = std::numeric_limits<float>::quiet_NaN();
    GIANT_CHECK(b.add_block({nan, 0.0f, 0.0f}, {4.0f, 4.0f, 4.0f}, green, 1.0f) == 0 &&
                b.add_block({0.0f, 0.0f, 0.0f}, {4.0f, nan, 4.0f}, green, 1.0f) == 0 &&
                b.add_block({0.0f, 0.0f, 0.0f}, {4.0f, 4.0f, 4.0f}, green, nan) == 0 && b.empty());
    GIANT_CHECK(b.add_block({-6.0f, -6.0f, 12.0f}, {2.0f, 2.0f, 40.0f}, green, 1.0f) == 2 && b.build().count() == 2);
    // A wood lower than a voxel: a slab of it, cut at the wood's bottom and top (not a 64 m cube
    // standing over 20 m of trees), facing up: 10 m to 30 m is 8 m to 32 m (bottom down, top up,
    // in sixteenths).
    b.reset(64.0f, 7);
    b.add_block({0.0f, 10.0f, 0.0f}, {64.0f, 30.0f, 64.0f}, green, 1.0f);
    brick = b.build();
    const u32 low = brick.voxels[voxel_index(0, 0, 0)];
    GIANT_CHECK(brick.count() == 1 && brick.stands_in(voxel_index(0, 0, 0)) && cut_voxel(low) && !water_voxel(low));
    GIANT_CHECK(cut_bottom(low) == 2.0f / 16.0f && cut_top(low) == 0.5f && unpack_normal(low) == (Vec3{0.0f, 1.0f, 0.0f}));
    GIANT_CHECK(std::fabs(unpack_color(low).y - 0.5f) < 0.05f);
    // Across a voxel's top: the slab in each (50 m to 82 m: 48 m to 64 m, then 64 m to 84 m); a
    // sliver under a sixteenth where it goes on into the next is left to that one (62 m to 82 m:
    // only 64 m to 84 m), not where the block ends in it (1 m to 3 m: the least slab, an eighth).
    b.reset(64.0f, 7);
    b.add_block({0.0f, 50.0f, 0.0f}, {64.0f, 82.0f, 64.0f}, green, 1.0f);
    brick = b.build();
    const u32 under = brick.voxels[voxel_index(0, 0, 0)];
    const u32 over = brick.voxels[voxel_index(0, 1, 0)];
    GIANT_CHECK(brick.count() == 2 && cut_voxel(under) && cut_voxel(over));
    GIANT_CHECK(cut_bottom(under) == 12.0f / 16.0f && cut_top(under) == 1.0f);
    GIANT_CHECK(cut_bottom(over) == 0.0f && cut_top(over) == 5.0f / 16.0f);
    b.reset(64.0f, 7);
    b.add_block({0.0f, 62.0f, 0.0f}, {64.0f, 82.0f, 64.0f}, green, 1.0f);
    brick = b.build();
    GIANT_CHECK(brick.count() == 1 && brick.occupied(voxel_index(0, 1, 0)));
    b.reset(64.0f, 7);
    b.add_block({0.0f, 1.0f, 0.0f}, {64.0f, 3.0f, 64.0f}, green, 1.0f);
    brick = b.build();
    GIANT_CHECK(brick.count() == 1 && cut_top(brick.voxels[voxel_index(0, 0, 0)]) == 2.0f / 16.0f);
    // Voxels it fills whole: cut voxels still, their slab the whole voxel (in 8 m voxels, 0 m to
    // 24 m: so a far wood's voxels are known as such, its top found over a thin slab).
    b.reset(8.0f, 7);
    b.add_block({0.0f, 0.0f, 0.0f}, {8.0f, 24.0f, 8.0f}, green, 1.0f);
    brick = b.build();
    GIANT_CHECK(brick.count() == 3);
    for (u32 y = 0; y < 3; ++y) {
        const u32 whole = brick.voxels[voxel_index(0, y, 0)];
        GIANT_CHECK(cut_voxel(whole) && cut_bottom(whole) == 0.0f && cut_top(whole) == 1.0f);
    }
    // Small blocks in one coarse voxel add up: four quarter-plan blocks, wholly covered, fill it
    // (0 m to 16 m whole, then 16 m to 20 m as a slab).
    b.reset(16.0f, 7);
    for (int k = 0; k < 4; ++k) {
        const float x = static_cast<float>(k % 2) * 8.0f, z = static_cast<float>(k / 2) * 8.0f;
        b.add_block({x, 0.0f, z}, {x + 8.0f, 20.0f, z + 8.0f}, green, 1.0f);
    }
    brick = b.build();
    GIANT_CHECK(brick.count() == 2 && brick.stands_in(voxel_index(0, 0, 0)) && cut_voxel(brick.voxels[voxel_index(0, 0, 0)]) &&
                cut_top(brick.voxels[voxel_index(0, 0, 0)]) == 1.0f);
    GIANT_CHECK(cut_voxel(brick.voxels[voxel_index(0, 1, 0)]) && cut_top(brick.voxels[voxel_index(0, 1, 0)]) == 0.25f);
    // Blocks of different heights in one voxel: their bottom and top by share (half the plan at
    // 0 m to 16 m, half at 0 m to 32 m: 0 m to 24 m of 64 m).
    b.reset(64.0f, 7);
    b.add_block({0.0f, 0.0f, 0.0f}, {32.0f, 16.0f, 64.0f}, green, 1.0f);
    b.add_block({32.0f, 0.0f, 0.0f}, {64.0f, 32.0f, 64.0f}, green, 1.0f);
    brick = b.build();
    GIANT_CHECK(brick.count() == 1 && cut_top(brick.voxels[voxel_index(0, 0, 0)]) == 6.0f / 16.0f);
    // On a slope (one half's wood 0 m to 16 m, the other's 32 m to 48 m): from the lowest bottom, as
    // thick as they are (0 m to 16 m), not a band over the low side (16 m to 32 m) nor the whole span.
    b.reset(64.0f, 7);
    b.add_block({0.0f, 0.0f, 0.0f}, {32.0f, 16.0f, 64.0f}, green, 1.0f);
    b.add_block({32.0f, 32.0f, 0.0f}, {64.0f, 48.0f, 64.0f}, green, 1.0f);
    brick = b.build();
    GIANT_CHECK(cut_bottom(brick.voxels[voxel_index(0, 0, 0)]) == 0.0f && cut_top(brick.voxels[voxel_index(0, 0, 0)]) == 0.25f);
    // Its ground in it too (a mesh's own triangles): the slab down to the floor, so the ground is still met.
    b.reset(64.0f, 7);
    b.add_triangle({0.0f, 8.0f, 0.0f}, {0.0f, 8.0f, 128.0f}, {128.0f, 8.0f, 0.0f}, {0.4f, 0.3f, 0.2f});
    b.add_block({0.0f, 8.0f, 0.0f}, {64.0f, 28.0f, 64.0f}, green, 1.0f);
    brick = b.build();
    GIANT_CHECK(brick.stands_in(voxel_index(0, 0, 0)) && cut_bottom(brick.voxels[voxel_index(0, 0, 0)]) == 0.0f &&
                cut_top(brick.voxels[voxel_index(0, 0, 0)]) == 7.0f / 16.0f);
    // Over a lake (water over half the voxel): the water, not a slab of wood.
    b.reset(64.0f, 7);
    b.add_water_triangle({0.0f, 8.0f, 0.0f}, {0.0f, 8.0f, 128.0f}, {128.0f, 8.0f, 0.0f}, {0.02f, 0.05f, 0.06f});
    b.add_block({0.0f, 8.0f, 0.0f}, {64.0f, 28.0f, 64.0f}, green, 1.0f);
    brick = b.build();
    GIANT_CHECK(water_voxel(brick.voxels[voxel_index(0, 0, 0)]) && !brick.stands_in(voxel_index(0, 0, 0)));
    // A tree's leaves standing in (set_canopy): a far wood's voxel, facing up, a slab up to the
    // leaves' highest point in it (7 m of 8: 7/8), whole where they reach its top; a stand-in not
    // leafy (a far house): a plain voxel with its own facing.
    b.reset(8.0f, 7);
    b.set_canopy(true);
    b.add_triangle({1.0f, 1.0f, 1.0f}, {1.0f, 7.0f, 1.0f}, {7.0f, 1.0f, 1.0f}, green, true);
    brick = b.build();
    GIANT_CHECK(brick.count() == 1 && brick.stands_in(voxel_index(0, 0, 0)) && cut_voxel(brick.voxels[voxel_index(0, 0, 0)]) &&
                cut_bottom(brick.voxels[voxel_index(0, 0, 0)]) == 0.0f &&
                std::fabs(cut_top(brick.voxels[voxel_index(0, 0, 0)]) - 0.875f) <= 1.0f / 16.0f);
    b.reset(8.0f, 7);
    b.set_canopy(true);
    b.add_triangle({1.0f, 1.0f, 1.0f}, {1.0f, 12.0f, 1.0f}, {7.0f, 1.0f, 1.0f}, green, true);
    brick = b.build();
    GIANT_CHECK(cut_voxel(brick.voxels[voxel_index(0, 0, 0)]) && cut_top(brick.voxels[voxel_index(0, 0, 0)]) == 1.0f &&
                cut_voxel(brick.voxels[voxel_index(0, 1, 0)]) && cut_top(brick.voxels[voxel_index(0, 1, 0)]) < 1.0f);
    // A low crown under another crown's voxel (two trees on a slope): whole, no gap between them.
    b.reset(8.0f, 7);
    b.set_canopy(true);
    b.add_triangle({1.0f, 1.0f, 1.0f}, {1.0f, 4.0f, 1.0f}, {7.0f, 1.0f, 1.0f}, green, true);
    b.add_triangle({1.0f, 9.0f, 1.0f}, {1.0f, 13.0f, 1.0f}, {7.0f, 9.0f, 1.0f}, green, true);
    brick = b.build();
    GIANT_CHECK(cut_top(brick.voxels[voxel_index(0, 0, 0)]) == 1.0f && cut_top(brick.voxels[voxel_index(0, 1, 0)]) < 1.0f);
    b.reset(8.0f, 7);
    b.add_triangle({1.0f, 1.0f, 1.0f}, {1.0f, 7.0f, 1.0f}, {7.0f, 1.0f, 1.0f}, green, true);
    GIANT_CHECK(!cut_voxel(b.build().voxels[voxel_index(0, 0, 0)])); // (reset: not leafy)
    // Leaves made as triangles with the wood that carries them (leafy too, three triangles to their
    // one): the voxel is the leaves' colour alone; without such leaves, the triangles' mean.
    const Vec3 bark{0.4f, 0.1f, 0.1f};
    for (const bool made : {true, false}) {
        b.reset(8.0f, 7);
        b.set_canopy(true, made);
        b.add_triangle({1.0f, 1.0f, 1.0f}, {1.0f, 7.0f, 1.0f}, {7.0f, 1.0f, 1.0f}, green, true);
        b.set_canopy(true); // (their wood, leafy too)
        for (int twig = 0; twig < 3; ++twig) {
            b.add_triangle({1.0f, 1.0f, 2.0f}, {1.0f, 7.0f, 2.0f}, {7.0f, 1.0f, 2.0f}, bark, true);
        }
        brick = b.build();
        GIANT_CHECK(cut_voxel(brick.voxels[voxel_index(0, 0, 0)]));
        const Vec3 seen = unpack_color(brick.voxels[voxel_index(0, 0, 0)]);
        GIANT_CHECK(made ? seen.y > 2.0f * seen.x : seen.x > seen.y);
    }
    // A voxel of wood alone, its tree's leaves elsewhere in the brick (a trunk under its crown): their
    // colour too, not a bark-coloured crown among the green.
    b.reset(8.0f, 7);
    b.set_canopy(true, true);
    b.add_triangle({1.0f, 1.0f, 1.0f}, {1.0f, 7.0f, 1.0f}, {7.0f, 1.0f, 1.0f}, green, true);
    b.set_canopy(true, false, true);
    b.add_triangle({9.0f, 1.0f, 1.0f}, {9.0f, 7.0f, 1.0f}, {15.0f, 1.0f, 1.0f}, bark, true);
    // (A closed crown, leafy with a bend of its own, keeps its colour beside them.)
    b.set_canopy(true);
    b.add_triangle({17.0f, 1.0f, 1.0f}, {17.0f, 7.0f, 1.0f}, {23.0f, 1.0f, 1.0f}, bark, true);
    brick = b.build();
    GIANT_CHECK(cut_voxel(brick.voxels[voxel_index(1, 0, 0)]) && cut_voxel(brick.voxels[voxel_index(2, 0, 0)]));
    GIANT_CHECK(unpack_color(brick.voxels[voxel_index(1, 0, 0)]).y > 2.0f * unpack_color(brick.voxels[voxel_index(1, 0, 0)]).x);
    GIANT_CHECK(unpack_color(brick.voxels[voxel_index(2, 0, 0)]).x > unpack_color(brick.voxels[voxel_index(2, 0, 0)]).y);
    // In voxels finer than the far field shows (k_crown_voxel) leafy stand-ins are plain voxels with
    // their own light: they light what is drawn near them (a trunk under its canopy).
    b.reset(1.0f, 7);
    b.set_canopy(true, true);
    b.add_triangle({0.1f, 0.1f, 0.1f}, {0.1f, 0.9f, 0.1f}, {0.9f, 0.1f, 0.1f}, green, true);
    brick = b.build();
    GIANT_CHECK(brick.count() == 1 && !cut_voxel(brick.voxels[voxel_index(0, 0, 0)]));
    // (Their colour is still the leaves' alone, three twigs' triangles in it or not.)
    b.reset(1.0f, 7);
    b.set_canopy(true, true);
    b.add_triangle({0.1f, 0.1f, 0.1f}, {0.1f, 0.9f, 0.1f}, {0.9f, 0.1f, 0.1f}, green, true);
    b.set_canopy(true, false, true);
    for (int twig = 0; twig < 3; ++twig) {
        b.add_triangle({0.1f, 0.1f, 0.2f}, {0.1f, 0.9f, 0.2f}, {0.9f, 0.1f, 0.2f}, bark, true);
    }
    brick = b.build();
    GIANT_CHECK(brick.count() == 1 && !cut_voxel(brick.voxels[voxel_index(0, 0, 0)]) &&
                unpack_color(brick.voxels[voxel_index(0, 0, 0)]).y > 2.0f * unpack_color(brick.voxels[voxel_index(0, 0, 0)]).x);
    // A far tree's triangles in it as well (an instance standing in at a tile's edge): a wood still, its
    // slab the blocks' (shaded as the woods around it, not a square of its own).
    b.reset(64.0f, 7);
    b.add_block({0.0f, 0.0f, 0.0f}, {64.0f, 20.0f, 64.0f}, green, 1.0f);
    b.add_triangle({1.0f, 1.0f, 1.0f}, {1.0f, 30.0f, 1.0f}, {30.0f, 1.0f, 1.0f}, green, true);
    brick = b.build();
    GIANT_CHECK(brick.count() == 1 && cut_voxel(brick.voxels[voxel_index(0, 0, 0)]) &&
                cut_top(brick.voxels[voxel_index(0, 0, 0)]) == 5.0f / 16.0f);
    // Over the ground's own voxel it shows (a far wood stays green over its ground).
    b.reset(2.0f, 7);
    b.add_triangle({0.0f, 1.0f, 0.0f}, {0.0f, 1.0f, 4.0f}, {4.0f, 1.0f, 0.0f}, {0.4f, 0.3f, 0.2f});
    b.add_block({0.0f, 0.0f, 0.0f}, {2.0f, 2.0f, 2.0f}, green, 1.0f);
    brick = b.build();
    GIANT_CHECK(brick.stands_in(voxel_index(0, 0, 0)) && unpack_color(brick.voxels[voxel_index(0, 0, 0)]).y > 0.4f);
}
