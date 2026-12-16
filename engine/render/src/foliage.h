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
#pragma once

#include "giant/core/math.h"
#include "giant/render/renderer.h"

#include <functional>
#include <optional>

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

} // namespace giant::render
