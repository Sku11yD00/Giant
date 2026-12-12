// Skin relief (architecture.md, "Skin relief"): near the camera a skinned
// character's skin triangles are cut finer and their new corners pushed
// along the normal by the skin's displacement map, so her outline and her
// pores have real depth however large she is drawn.
//
// This is the CPU form of the arithmetic shaders/relief.slang does (the
// shaders mirror it; tests check it here):
//   - Each edge of a triangle is cut into segments from its own length on
//     screen alone (relief_segments), so the two triangles that share it
//     cut it alike: no cracks, whatever else either does.
//   - A triangle is a patch: a grid of N x N triangles, N its edges' most
//     segments (relief_grid_triangle). Grid points on an edge with fewer
//     segments slide along it to that edge's own points
//     (relief_spot): triangles there fold to nothing, none turns over.
//   - A frame has a budget of triangles: the first budget step (each one
//     2^(1/2) coarser on screen) whose triangles fit is used for every
//     skin cluster alike (relief_pick_step), so a budget too small for the
//     view makes everything coarser, never some clusters refined beside
//     others that are not.
//   - An edge both of whose ends are pinned (fixed and flat: a material's
//     or part's border) is never cut (relief_edge_pinned).
#pragma once
#include "giant/core/math.h"
#include "giant/core/types.h"

#include <array>
#include <span>

namespace giant::render {

// At most 2^6 = 64 segments an edge (a patch of 4096 triangles).
inline constexpr u32 k_relief_most_levels = 6;
// A refined edge's length on screen at budget step 0, pixels.
inline constexpr float k_relief_pixels = 4.0f;
// Budget steps (step k: k_relief_pixels * 2^(k/2)); k_relief_no_step: no relief this frame.
inline constexpr u32 k_relief_steps = 8;
inline constexpr u32 k_relief_no_step = k_relief_steps;
// The first raster pass's need is counted this many times over when the
// frame's step is picked: the second pass (what the first found hidden
// behind last frame's depth) refines with the same step and needs room of
// its own, and past the room its clusters are drawn plain beside refined
// ones (a crack for a frame).
inline constexpr float k_relief_first_growth = 1.5f;
// The rounding of a refined triangle toward its corners' normals (Phong
// tessellation's shape factor, Boubekeur and Alexa 2008).
inline constexpr float k_relief_round = 0.75f;

// How many times step k widens the target: 2^(k/2).
float relief_step_scale(u32 step);

// An edge's length on screen: its world length over its middle's distance
// from the eye (never nearer than `near_plane`), times `pixels_per_unit`
// (pixels a metre spans one metre away). The same either way round.
float relief_edge_pixels(const Vec3& a, const Vec3& b, const Vec3& eye, float pixels_per_unit, float near_plane);

// The segments an edge `pixels` long on screen is cut into at budget step
// `step`: its length over the step's target, rounded up, at least 1, at
// most 2^min(levels, k_relief_most_levels) (levels 0: 1, not refined).
u32 relief_segments(float pixels, u32 step, u32 levels);

// A grid point of a patch with N segments a side: its weights (in Nths)
// of the triangle's corners 0, 1 and 2, summing to N.
struct ReliefPoint {
    u32 a = 0;
    u32 b = 0;
    u32 c = 0;
    bool operator==(const ReliefPoint&) const = default;
};
// The patch's triangle `t` (0 to N^2 - 1): its corners, counter-clockwise
// as the triangle's own (row r from corner 2's apex holds 2r + 1).
std::array<ReliefPoint, 3> relief_grid_triangle(u32 n, u32 t);

// Where a grid point goes. Its edges (0: corner 0 to 1, 1: 1 to 2, 2: 2 to
// 0) are cut into `segments`; a point on edge e slides to the nearest of
// that edge's own points: `edge` e, `step` along it from its first corner
// (0 to segments[e]; 0 or segments[e] is a corner itself). A corner:
// `corner` 0 to 2. Inside: neither (`edge` and `corner` 3), weights
// (a, b, c) / N.
struct ReliefSpot {
    u32 edge = 3;
    u32 step = 0;
    u32 corner = 3;
    std::array<float, 3> weights{}; // of the corners, where it lands
};
ReliefSpot relief_spot(ReliefPoint p, u32 n, const std::array<u32, 3>& segments);

// What a frame is expected to take at a step: the larger of its first
// pass's need grown by k_relief_first_growth and last frame's whole need
// (both passes), saturating at 2^32 - 1.
u32 relief_expected_need(u32 first, u32 last);

// The first budget step whose expected need (relief_expected_need) fits
// `capacity`; k_relief_no_step when none does. `first[k]`: the triangles the
// first pass's skin takes at step k; `last[k]`: last frame's whole need
// there (missing: 0).
u32 relief_pick_step(std::span<const u32> first, std::span<const u32> last, u32 capacity);

// Whether an edge whose ends have these relief words (geometry's
// k_relief_*) is pinned: both ends fixed and flat, so it never moves and is
// never cut (no T-junction against a neighbour with another look).
bool relief_edge_pinned(u32 word_a, u32 word_b);

// A patch and a refined triangle as the GPU keeps them (gpu_layout.h):
// the patch's visible-list entry (22 bits) and triangle in its cluster
// (7 bits); its edges' segments less one (6 bits each); a triangle's patch
// (20 bits) and its place in it (12 bits).
inline constexpr u32 k_relief_most_entries = 1u << 22;
inline constexpr u32 k_relief_most_patches = 1u << 20;
// Clusters a raster pass may hold for relief (more in the first: no relief that frame).
inline constexpr u32 k_relief_candidates = 1u << 16;
u32 relief_patch_word(u32 entry, u32 triangle);
u32 relief_segments_word(const std::array<u32, 3>& segments);
u32 relief_triangle_word(u32 patch, u32 local);

} // namespace giant::render
