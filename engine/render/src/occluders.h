// Characters in the light (characters plan C2): which of the frame's
// occluders (FrameInput::occluders) the shading uses, as GPU records.
// Those that are not finite, have no size, are past k_occluder_distance
// (times how much thicker than k_occluder_limb they are) or whose reach is
// out of view are left out; of the rest, the k_max_occluders that look
// nearest (distance over that size), those first. occluders.slang then lists, per 8 x 8
// pixel tile, those whose reach (a sphere round the capsule and
// k_occluder_reach radii round it) touches the box of what the tile shows
// (the first 64 in this order: the nearest), and dims each
// pixel's ambient light by them.
#pragma once

#include "giant/core/math.h"
#include "giant/core/types.h"
#include "giant/geometry/clusters.h"
#include "giant/render/renderer.h"
#include "gpu_layout.h"

#include <cmath>
#include <span>
#include <utility>
#include <vector>

namespace giant::render {

// How far round a capsule (in its radii, from its axis) it shades.
inline constexpr float k_occluder_reach = 4.0f;

// `frustum` holds camera-relative positions; `view` turns them to view
// space (Renderer's view_from_orientation: the records are in view space);
// `scratch` is kept between frames (no allocation once it has grown).
// The capsules that shelter from rain and snow (k_cover_body_radius or thicker), camera-
// relative, for the cover pass: those whose reach across the ground touches the square
// of `size` metres with its corner at `origin` (camera-relative x, z), the thickest
// k_cover_bodies of them. Unsound ones are left out, as pick_occluders does.
void pick_cover_bodies(std::span<const Occluder> occluders, const DVec3& camera, const float origin[2], float size,
                       std::vector<gpu::GpuCoverBody>& out);

// The capsules that push the clouds aside (k_cloud_body_radius or thicker): those
// whose part between `low` and `high` (camera-relative heights: the cloud layer)
// comes within `reach` metres across the ground of the camera, that part alone
// (cut at those heights, its ends rounded by the radius), the thickest
// k_cloud_bodies of them. Unsound ones are left out, as pick_occluders does.
void pick_cloud_bodies(std::span<const Occluder> occluders, const DVec3& camera, float low, float high, float reach,
                       std::vector<gpu::GpuCoverBody>& out);

// The cloud stir map heals in steps (each frame's keeping is stored at half
// precision: a sliver a frame would round away and the hole never close):
// `seconds` of the sky's clock join those `pending`; once a tenth of a
// second or more has built up, all of it is given back (to heal by) and
// none is pending; else 0.
inline constexpr double k_stir_heal_step = 0.1;
inline double cloud_stir_heal(double& pending, double seconds) {
    pending += std::isfinite(seconds) && seconds > 0.0 ? seconds : 0.0;
    if (pending < k_stir_heal_step) return 0.0;
    const double due = pending;
    pending = 0.0;
    return due;
}

void pick_occluders(std::span<const Occluder> occluders, const DVec3& camera, const Mat4& view,
                    const geometry::Frustum& frustum, std::vector<gpu::GpuOccluder>& out,
                    std::vector<std::pair<float, u32>>& scratch);

} // namespace giant::render
