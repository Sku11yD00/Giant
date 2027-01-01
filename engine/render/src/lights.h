// Local light binning: which lamps reach which clusters of the view, worked
// out on the CPU each frame (like decals) so shading walks only the few
// lights near each pixel. The screen is cut into k_light_columns x
// k_light_rows tiles and the view's depth into k_light_slices slices,
// spaced evenly in log depth from k_light_near to k_light_far. A light's
// bounding sphere (a spot's is around its cone) gives the tiles and slices
// it may touch; lights are listed nearest first, so when a cluster or the
// frame is full the furthest are the ones left out.
//
// Far lamps are merged (a lamp LOD): a lamp whose sphere is at least
// k_light_merge_distance away and whose radius is at most half a grid cell
// k_light_merge_angle of its distance across (rounded down to a power of two
// metres) is summed with the others in its cell into one point light at
// their power-weighted centre, reaching as far as they all do, its source
// as wide as they are spread, as bright as to light the ground under them
// as much as they all did (a spot as the point light sending as much
// light down its cone). Lamps are grouped by distance alone, in view or not, so turning
// the view never changes a group. A far town's thousand lamps so take a
// few dozen lights, not hundreds in each of its clusters. A group whose
// lamps are packed together (none further from their middle than
// k_light_merge_shadow_spread of the smallest's range), large enough to
// see (its reach at least k_light_merge_shadow_size of its distance) and
// with a lamp that casts shadows casts one shadow, from its middle (where
// the group's light is then put: the plain mean of its lamps' places, which
// does not move as one of them flickers); a group spread wider casts none
// (a casting lamp in it loses its shadow that far away; one alone in its
// cell keeps its own).
#pragma once

#include "giant/core/math.h"
#include "giant/core/types.h"
#include "giant/geometry/clusters.h"
#include "giant/render/renderer.h"
#include "gpu_layout.h"
#include "light_occlusion.h"

#include <span>
#include <vector>

namespace giant::render {

class LocalShadows;

inline constexpr u32 k_light_columns = 16;
inline constexpr u32 k_light_rows = 9;
inline constexpr u32 k_light_slices = 24;
inline constexpr u32 k_light_clusters = k_light_columns * k_light_rows * k_light_slices;
inline constexpr float k_light_near = 0.5f;  // metres: slice 0 reaches from the camera past this
inline constexpr float k_light_far = 4096.0f; // metres: lights wholly further are left out
inline constexpr float k_light_merge_distance = 256.0f; // metres: lamps further may merge
inline constexpr float k_light_merge_angle = 1.0f / 32.0f; // a merge cell across, per metre away
inline constexpr float k_light_merge_shadow_spread = 0.15f; // (of the smallest range: packed lamps cast one shadow)
inline constexpr float k_light_merge_shadow_size = 1.0f / 128.0f; // (reach over distance: smaller groups cast none)
inline constexpr u32 k_merged_light = ~0u; // LightBins::sources of a merged light

struct LightBins {
    std::vector<gpu::Light> lights; // those shaded, nearest first
    std::vector<u32> sources;       // each one's index in the frame's lights (k_merged_light: merged)
    // The merged ones as lamps (one that casts shadows for its group has a shadow_id, made of
    // its lamps' smallest, and a shadow_near past its lamps), and each light's index among
    // them (k_merged_light: not merged).
    std::vector<LocalLight> merged_lamps;
    std::vector<u32> merged_at;
    std::vector<u32> clusters;      // per cluster: first entry, count
    std::vector<u32> entries;       // light indices, cluster by cluster
    bool overflow = false;          // a limit was reached: some lights were left out somewhere
    u32 lamps = 0;                  // lamps the lights shaded stand for (each merged one counted)
    u32 merged = 0;                 // of the lights, far lamps merged into one
    u32 hidden = 0;                 // lights (or merged groups) in the view left out as hidden behind what was drawn
    std::vector<u32> hidden_shadows; // of them, the shadow ids of those that cast (their tiles are kept a while)
    u32 boxed = 0;                  // lamps placed and tested by their lit box (LocalShadows::bound)
    u32 box_hidden = 0;             // of them, those hidden behind what was drawn
    u32 box_untried = 0;            // of them, those shown as the binning's texel tests ran out
};

// The depth slices: slice = floor(log2(depth / k_light_near) * light_slice_scale()).
float light_slice_scale();
// The slice a view depth (metres in front of the camera) falls in
// (k_light_slices: beyond the last).
u32 light_slice(float depth);

// The GPU record of one light (camera-relative).
// A light's range as shaded (clamped; a rect's at least its own size across).
float light_reach(const LocalLight& light);
// Its own radius as the shaders soften it near by (a rect's: half its size), `range` its reach.
float light_source(const LocalLight& light, float range);

gpu::Light to_gpu(const LocalLight& light, const DVec3& camera);

// The sphere around what a light reaches, camera-relative (a spot's around
// its cone).
void light_bounds(const LocalLight& light, const DVec3& camera, Vec3& center, float& radius);

// Cluster index of tile (x, y) in slice z.
constexpr u32 light_cluster(u32 x, u32 y, u32 z) { return (z * k_light_rows + y) * k_light_columns + x; }

// `drawn_depth`: a finished frame's depth pyramid; lights whose reach it hides are
// left out (light_occlusion.h). Null: none are. `lit_boxes`: lamps' lit boxes as their
// shadows tell (LocalShadows::bound): a lamp with one is placed, tested for view and hidden
// by that box (its light goes no further), not its whole sphere. Null: spheres.
void bin_lights(std::span<const LocalLight> lights, const View& view, float aspect,
                const geometry::Frustum& frustum, LightBins& out, const DepthSnapshot* drawn_depth = nullptr,
                const LocalShadows* lit_boxes = nullptr);

} // namespace giant::render
