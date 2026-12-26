// GPU foliage (PCG piece 3, renderer.h FoliageKind): what shaders/
// foliage.slang works out for each point of a kind's grid, here on the CPU
// (the shader mirrors it; tests check it here).
//
//   - A kind's points stand `spacing` apart on a grid fixed in the world
//     (point (i, j) about ((i + 0.5) s, (j + 0.5) s), jittered), so the
//     same ones grow wherever the camera is; a frame looks at those within
//     its reach of the camera.
//   - Each is taken by chance (density, thinned in clumps by a value noise
//     `clump_size` across), from integer hashes of (seed, i, j) alone.
//   - Over the last third of the reach a point is kept with a chance
//     falling to 0 at its edge, and grown by 1 / sqrt of it (at most
//     twice) so what is left covers about as much.
//   - Where a stomp tore the foliage out it is gone; where it bent it, it
//     leans over (up to 80 degrees, a way of its own) and is squashed.
//   - A masked kind (FoliageKind::mask) grows only where its bit of the
//     mask texel under the point is set, and nowhere without a mask.
//
// And the grass's shade (foliage.slang's cs_shade, resolve.slang's
// grass_through): grown foliage casts no shadow of its own (the shadow
// pages hold the scene's instances alone), so the light a field of blades
// takes from the ground and from its own lower blades is worked out from
// how much leaf the field holds: each blade kind's expected leaf area a
// square metre (its chance to grow there times a clump's leaf, as wide as
// its mesh and as tall, half filled, over its spacing squared) and how
// tall it stands, over a grid about the camera (k_foliage_shade_side
// texels of foliage_shade_texel metres). A point `above` metres over the
// ground under it has the leaf above it over it (Beer-Lambert through the
// layer, leaves turned every way): the sun gets through exp(-0.5 leaf /
// the sun's height) of that, the sky exp(-0.7 leaf). Smooth, so no blade
// casts a shadow of its own shape: contact shadows add those near.
#pragma once

#include "giant/core/math.h"
#include "giant/render/renderer.h"

#include <algorithm>
#include <functional>
#include <optional>
#include <span>

namespace giant::render {

// Integer hash (lowbias32, Wellons): the same in foliage.slang.
u32 foliage_hash(u32 x);
// A point's random number k (0 to 1) of a kind's seed: from (seed, i, j, k).
float foliage_unit(u32 seed, i32 i, i32 j, u32 k);
// The clump noise at (x, z) metres (0 to 1): a value noise `size` across, smooth between its knots.
float foliage_clump(u32 seed, double x, double z, float size);
// How many points a side of the square about the camera the kind looks at (its reach at `scale`, over spacing).
u32 foliage_side(const FoliageKind& kind, float scale);

struct FoliageGround {
    float height = 0.0f;
    Vec3 normal{0.0f, 1.0f, 0.0f};
};
struct FoliageCrush {
    float bent = 0.0f; // 0 standing, 1 flat
    bool gone = false;
};
// How bent a crush texel is at tick `now` (as world::crush_bent).
float foliage_bent(u32 texel, u32 now);

struct FoliagePoint {
    DVec3 position;
    Quat rotation;
    Vec3 scale;
};
// Point (i, j) of `kind` seen from `eye` (x and z count), its reach times
// `scale`: where it stands and how, or none (not taken, out of reach, off
// the ground given or outside its bands, torn out, masked out). `mask`: the mask texel at (x, z),
// none where there is no mask (only asked for a masked kind).
std::optional<FoliagePoint> foliage_point(const FoliageKind& kind, i32 i, i32 j, const DVec3& eye, float scale,
                                          const std::function<std::optional<FoliageGround>(double, double)>& ground,
                                          const std::function<FoliageCrush(double, double)>& crush,
                                          const std::function<std::optional<u16>(double, double)>& mask = {});

// The grass shade's grid: texels a side, and metres a texel (about the camera, fixed in the world).
inline constexpr u32 k_foliage_shade_side = 256;
inline constexpr double k_foliage_shade_texel = 0.5; // the least
// The grid's texel for kinds reaching `reach` metres: the least that holds them and the edge it fades out over
// (8 m), or a ring of ground between the grid's end and the far look (terrain.slang's far_grass, over the reach's
// last third) stood in full sun among them.
inline double foliage_shade_texel(float reach) {
    return std::max(k_foliage_shade_texel, (static_cast<double>(reach) + 8.0) / (0.5 * k_foliage_shade_side - 1.0));
}

// What the shade needs of a kind's mesh: its top over its foot and its
// bounds' radius (metres, at scale 1), and whether its material is blades
// (only blades shade: pebbles and twigs lie on the ground).
struct FoliageShadeMesh {
    float top = 0.0f;
    float radius = 0.0f;
    bool blades = false;
};
// The leaf over a point of the ground: area a square metre (0: none), and
// how tall it stands (metres over the ground, leaf-weighted).
struct FoliageShade {
    float leaf = 0.0f;
    float top = 0.0f;
};
// The shade at (x, z) seen from `eye`, the kinds' reach times `scale`
// (meshes[k] kind k's; the ground, crush and mask as foliage_point's).
// Over the last third of each kind's reach, as its blades thin and grow (foliage_fade).
FoliageShade foliage_shade_at(std::span<const FoliageKind> kinds, std::span<const FoliageShadeMesh> meshes, double x,
                              double z, const DVec3& eye, float scale,
                              const std::function<std::optional<FoliageGround>(double, double)>& ground,
                              const std::function<FoliageCrush(double, double)>& crush,
                              const std::function<std::optional<u16>(double, double)>& mask = {});
// Over the last third of the reach, a point's chance to be kept and grown (foliage_point): what that
// does to the leaf a square metre (keep x grow^2: 1 until the growth is at its most) and its height.
struct FoliageFade {
    float leaf = 1.0f;
    float grow = 1.0f;
};
FoliageFade foliage_fade(float d, float reach);
// A kind's expected leaf area a square metre at (x, z), before its bands, mask and crush (0 out of reach).
float foliage_leaf(const FoliageKind& kind, const FoliageShadeMesh& mesh, double x, double z, const DVec3& eye, float scale);
// The leaf over a point `above` metres over the ground (none from a top's height under it).
float foliage_leaf_over(const FoliageShade& shade, float above);
// How much of the sun (`sun_up`: the sun direction's y) and of the sky gets
// through the leaf over a point `above` metres over the ground (1: all).
float foliage_sun_through(const FoliageShade& shade, float above, float sun_up);
float foliage_sky_through(const FoliageShade& shade, float above);

} // namespace giant::render
