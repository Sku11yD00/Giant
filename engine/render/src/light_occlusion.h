// Lamps hidden behind walls and floors (lights part L6): the CPU bins local
// lights each frame (lights.h), so it cannot read this frame's depth. It reads
// a coarse copy of the depth pyramid (HZB) of a frame the GPU has finished, a
// few frames ago, with the camera that drew it, and leaves out a light whose
// whole reach (its bounding sphere) lay behind what that frame drew. A light
// whose sphere is hidden lights no pixel that shows: every surface it reaches
// is inside the sphere and so behind the wall too (fog in front of the wall
// is nearer than the wall, so outside the sphere as well). Left out, it is not
// shaded, nor listed in the clusters, nor does it take shadow tiles; a tower's
// hundred offices behind walls and slabs cost what the few in view cost.
//
// The copy is old by the frames in flight, so it is used warily: the sphere is
// widened by how far the camera has gone since (and a margin), one that
// crosses the edge of that frame's view, or reaches its near plane, is never
// called hidden, and a copy too old, or a camera that has gone further than
// k_light_occlusion_reach, tests nothing. Glass, water, hair and particles
// are not in the pyramid (they are drawn later, in front of it), so a lamp
// behind a window is never hidden by the glass.
#pragma once

#include "giant/core/math.h"
#include "giant/core/types.h"

#include <vector>

namespace giant::render {

inline constexpr float k_light_occlusion_margin = 0.25f; // metres every sphere is widened by
inline constexpr float k_light_occlusion_reach = 4.0f;   // metres: a camera gone further than this since tests nothing
inline constexpr u32 k_light_occlusion_width = 256;      // the finest level copied is at most this wide (and tall)

// A finished frame's depth pyramid, from its first level at most
// k_light_occlusion_width across down to 1 x 1, as drawn (reverse Z with no
// far plane: depth = near / distance, 0 the sky; each texel the farthest of
// what it covers), with the camera that drew it.
struct DepthSnapshot {
    bool valid = false;
    DVec3 camera{};
    Mat4 view{};       // view_from_orientation of that camera
    float p00 = 1.0f;  // its projection's x and y scales
    float p11 = 1.0f;
    float near_plane = 0.1f;
    u32 width = 0;     // the pyramid's full size (level 0), as the GPU built it
    u32 height = 0;
    u32 first = 0;     // the first level copied
    u32 levels = 0;    // the pyramid's levels (level 0 included)
    std::vector<float> depths; // levels first .. levels - 1, packed in that order
    // The same levels, each texel the nearest of the first level's texels under it (made on the
    // CPU, light_occlusion_nearest): how near what a moving camera's parallax swings may be.
    std::vector<float> nearest;
};

// Fills `snapshot.nearest` from its depths.
void light_occlusion_nearest(DepthSnapshot& snapshot);

// The level of the pyramid to copy for the CPU: the first at most
// k_light_occlusion_width wide and tall.
u32 light_occlusion_first_level(u32 width, u32 height, u32 levels);
// Texels in levels first .. levels - 1.
u64 light_occlusion_texels(u32 width, u32 height, u32 first, u32 levels);
// Texels before level `first` (where the copy starts in the GPU's pyramid).
u64 light_occlusion_offset(u32 width, u32 height, u32 first);

// True when the sphere (centre relative to `camera`, the camera drawing now)
// was wholly hidden in the snapshot, widened as above. False whenever unsure.
bool light_hidden(const DepthSnapshot& snapshot, const DVec3& camera, const Vec3& center, float radius);
// The same for a box (camera-relative, world axes): a lamp's lit box (local_shadows.h).
// Tested texel by texel down the pyramid (a box's part over a texel against what that texel
// drew; finer where they meet), so a box behind a slab or a wall that it lies along (the floor
// above, a room beside) is hidden though its nearest point is nearer than the farthest drawn
// over it. `edges_seen` (light_view_within): the view now looks nowhere that frame did not, so
// a box's part off that frame's view is off this one's too (else a box crossing the edge is
// never hidden).
// `tests_left`: texel tests the caller still allows (spent here; none left: not hidden).
bool light_hidden_box(const DepthSnapshot& snapshot, const DVec3& camera, const Vec3& lo, const Vec3& hi,
                      bool edges_seen = false, u32* tests_left = nullptr);
// Whether a view (its axes, world, and projection scales) looks nowhere the snapshot's did not.
// (Its near plane no nearer than the snapshot's either.)
bool light_view_within(const DepthSnapshot& snapshot, const Vec3& right, const Vec3& up, const Vec3& forward, float p00,
                       float p11, float near_plane);

inline constexpr float k_light_edge_ratio = 2.0f;  // farthest past nearest round a texel: an edge there
inline constexpr float k_light_box_margin = 0.02f; // metres a lit box is widened by (it is measured, not guessed: rounding)
inline constexpr u32 k_light_box_tests = 4096;     // texels a box may be tried against (more: not hidden)
inline constexpr u32 k_light_box_frame_tests = 40000; // all lamps' in a binning, nearest first (under a millisecond)

} // namespace giant::render
