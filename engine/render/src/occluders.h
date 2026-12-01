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

void pick_occluders(std::span<const Occluder> occluders, const DVec3& camera, const Mat4& view,
                    const geometry::Frustum& frustum, std::vector<gpu::GpuOccluder>& out,
                    std::vector<std::pair<float, u32>>& scratch);

} // namespace giant::render
