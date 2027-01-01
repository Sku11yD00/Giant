// Water's surfaces for a frame (FrameInput::water_*): checked and packed
// for the GPU, camera-relative (shaders/water.slang draws them), and the
// waves blown by the wind that ripple them. Plain CPU work, kept apart
// from the renderer so it is tested on its own.
#pragma once

#include "giant/core/math.h"
#include "giant/core/types.h"
#include "giant/render/renderer.h"
#include "gpu_layout.h"

#include <array>
#include <span>
#include <vector>

namespace giant::render {

inline constexpr u32 k_water_waves = 8;
// The sun's shafts under water are looked up on round walls about the line to the sun (water.slang's
// k_shaft_walls, metres from it), at so many angles round it.
inline constexpr std::array<float, 8> k_shaft_walls = {0.35f, 0.6f, 1.0f, 1.6f, 2.5f, 3.9f, 6.0f, 9.0f};
inline constexpr u32 k_shaft_angles = 256;
inline constexpr usize k_shaft_beams = k_shaft_walls.size() * k_shaft_angles;
// Running water carries its waves along for this long, from two starts half
// of it apart, each faded in and out (water.slang: a flow map's two phases).
inline constexpr float k_water_flow_period = 2.0f;
// A surface's slope is kept within this (WaterVertex::slope_*), packed to 16 bits each.
inline constexpr float k_water_slope_most = 10.0f;
// The surf: a wave runs in to the shore every this many seconds.
inline constexpr float k_water_surf_period = 6.0f;
// Seconds before the weather's clock on the water starts over (water.slang's
// k_rain_cycle: the rain's drops are hashed by their second within it, and
// the whitecaps' breakup drifts with the wind over it, cross-faded).
inline constexpr float k_water_rain_period = 64.0f;
// gpu::WaterVertex::look's top bit: the vertex rides the swell.
inline constexpr u32 k_water_swell_bit = 0x80000000u;
// gpu::WaterVertex::look's other bits: the look's index in the low nine;
// a waterfall's sheet (WaterVertex::fall_time): bit 30, with how far across
// it is in fifteenths of its width (bits 9 to 12: its corners are at one
// side or the other; only cut ones lie between) and the seconds fallen in
// 256ths (bits 13 to 29: down a chute hundreds of metres long it goes on
// counting); its width goes in gpu::WaterVertex::rapids.
inline constexpr u32 k_water_look_mask = 0x1ffu;
inline constexpr u32 k_water_fall_bit = 0x40000000u;
inline constexpr u32 k_water_fall_across_shift = 9;
inline constexpr u32 k_water_fall_across_most = 15;
inline constexpr u32 k_water_fall_time_shift = 13;
inline constexpr u32 k_water_fall_time_mask = 0x1ffffu;
inline constexpr float k_water_fall_width_most = 1000.0f; // metres
inline constexpr float k_water_fall_time_most = 131071.0f / 256.0f; // seconds
// A river's own place (WaterVertex::course_along; never with the fall bit):
// metres down it in 8191ths of the period it is wrapped to (bits 9 to 21:
// the period's end itself fits, so a wrap's two sides meet), and metres
// across in quarters, plus one (bits 22 to 29: 0 for none).
inline constexpr u32 k_water_course_along_shift = 9;
inline constexpr u32 k_water_course_along_mask = 0x1fffu;
inline constexpr u32 k_water_course_across_shift = 22;
inline constexpr u32 k_water_course_across_mask = 0xffu;
// The sea's rings (SeaSurface): from k_sea_first out to k_sea_near each
// k_sea_near_step times the last (within that the first ring was one fan
// of 4 m triangles, and a breaker's lip there a few flat facets: PC
// water_ocean3 to 5), from there out to k_sea_fine each
// k_sea_fine_step times the last (water.slang's k_swell_mesh and
// k_swell_reach fade the swell by them), then half again each to
// k_sea_radius, then one more at k_sea_edge (past where a flat sea's edge
// shows from any height); k_sea_segments round.
inline constexpr double k_sea_first = 0.5;
inline constexpr double k_sea_near = 4.0;
inline constexpr double k_sea_near_step = 1.05;
inline constexpr double k_sea_fine = 2000.0;
inline constexpr double k_sea_fine_step = 1.03;
inline constexpr double k_sea_radius = 40000.0;
inline constexpr double k_sea_edge = 2.0e6;
inline constexpr u32 k_sea_segments = 256;
// The rings' radii, the first 0 (the camera).
const std::vector<float>& sea_radii();
// A sea's triangles (near to far, its lips far to near: a band of rings after the other,
// then the fan round the camera).
u32 sea_triangles();

struct WaterBatch {
    std::vector<gpu::WaterVertex> vertices;
    std::vector<u32> indices; // three a triangle, each a vertex of `vertices`
    std::vector<gpu::WaterLook> looks; // at least one (the default)
    u32 dropped = 0;       // triangles left out: an index past the vertices, a bad number
    bool overflow = false; // past k_max_water_vertices or k_max_water_triangles
    usize under_seas = 0;  // of `indices`, those from the caller's first `under_seas` (drawn before the seas)
};

// The frame's water, camera-relative to `camera`. Vertices past
// k_max_water_vertices and triangles past k_max_water_triangles are left
// out (overflow); a triangle naming a vertex not there, or a vertex with a
// bad number, is dropped; a look's numbers are kept in range (a bad one:
// the default's); a vertex's look past the looks given takes the default.
// `under_seas`: how many of the caller's indices come before the seas
// (WaterBatch::under_seas: how many of the kept ones those are). `seconds`: the water's
// clock, for how far each look's litter has been carried; `tide`: FrameInput::sea_tide, for those `tidal`.
WaterBatch pack_water(std::span<const WaterVertex> vertices, std::span<const u32> indices,
                      std::span<const WaterLook> looks, const DVec3& camera, usize under_seas = 0, double seconds = 0.0,
                      double tide = 0.0);

// Running water's clock at `seconds`: seconds into its cycle (0 to
// k_water_flow_period; worked out in double, so it keeps its precision late on).
float water_flow_clock(double seconds);
// A clock folded at `period` (> 0) the same way: seconds into its cycle.
float water_clock(double seconds, float period);
// How high the surf runs under wind `velocity` (m/s): a calm's ripples
// lap (0.15) to a strong wind's breakers (1, from 8 m/s over the water).
float water_surf(const Vec3& velocity);
// The wind (its velocity) that gets to raise waves on a sea this much frozen (Sky::sea_ice): all of it over
// open water, none over a closed sea; as world::open_sea.
Vec3 water_open_wind(const Vec3& velocity, float sea_ice);
// The breakers' sizes (water.slang's k_break_depth, k_breaker_height, k_swash: keep in step).
inline constexpr float k_water_break_depth = 1.5f;    // metres of water a whole wave breaks in
inline constexpr float k_water_breaker_height = 0.7f; // a wave's height there, of that depth
// Of a giant wave's length: how far from the camera its lip is drawn (where water.slang's `fine` comes to none: 0.28 of
// k_giant_window over k_swell_mesh).
inline constexpr float k_water_giant_lip = 0.28f * 0.14f / 0.03f;
inline constexpr float k_water_lip_reach = 90.0f;     // metres from the camera past which no lip is thrown (water.slang's k_lip_far, and a ring more: further off the triangles are metres long and lips stood as ticks)
inline constexpr float k_water_swash = 0.35f;         // the swash's run up the beach, of that height
// The share of open water whose crests foam under wind `velocity` (m/s
// over the water): whitecaps, by Monahan and O'Muircheartaigh's fit
// (3.84e-6 U^3.41: about 1 % at 10 m/s, 10 % at 20 m/s), at most 0.3;
// none under 3 m/s.
float water_whitecaps(const Vec3& velocity);
// The standard normal deviate above which `share` (0 to 1) of a normal
// spread lies (the inverse of the upper tail; Abramowitz and Stegun
// 26.2.23, within 5e-4): the whitecaps' line on the crests. 0 for no share.
float water_whitecap_z(float share);

// A look as the GPU holds it, its numbers kept in range (a bad one: the default's).
gpu::WaterLook pack_water_look(const WaterLook& look, double seconds = 0.0);

// Whether any of the near plane lies under the surface `level_relative`
// metres above (or, negative, below) the camera: the view looking along
// `orientation` (-Z, +Y up), `tan_y` the tangent of half its vertical field
// of view, `aspect` its width over its height, `near_plane` metres out.
// (Its lowest corner: the plane is flat.)
bool near_plane_under(const Quat& orientation, float tan_y, float aspect, float near_plane, double level_relative);
// Whether any of it lies over that surface (its highest corner). Both: the waterline crosses the picture.
bool near_plane_over(const Quat& orientation, float tan_y, float aspect, float near_plane, double level_relative);

// The waves at `seconds` under wind `velocity` (m/s; the sea's waves grow
// with it, longest about where a sea under that wind peaks, with a little
// ripple when calm), camera-relative to `camera`: each wave's phase holds
// the camera's place, worked out in double, so far from the origin the
// pattern keeps its millimetres and does not jump as the camera moves.
// Deep water's waves: a wave k radians a metre long moves at sqrt(g k) / k.
std::array<gpu::WaterWave, k_water_waves> water_waves(const Vec3& velocity, double seconds, const DVec3& camera);
// How much the waves bend (their curvature, a metre) where the beam down each wall at each angle came through the
// surface, `level` metres over the eye: k_shaft_beams of them, a wall after another at each angle. `to_sun`: unit, up.
void water_shaft_beams(std::span<const gpu::WaterWave> waves, const Vec3& to_sun, float level, std::span<float> out);
// The wind `velocity` cut to a breath of it, which raises waves of 2 m at most (a bad number: a calm).
Vec3 still_water_wind(const Vec3& velocity);

// The sea's swell (FrameInput::swell) at `seconds` as the GPU takes it,
// camera-relative to `camera`: each wave's phase there worked out in double,
// so the GPU's height at a camera-relative point is the caller's
// (world::swell_at) at the world point. Waves with a bad number, no
// amplitude or no direction are left out; `count` is how many are kept
// (first in the array).
std::array<gpu::SwellWave, k_swell_waves> water_swell(std::span<const SwellWave, k_swell_waves> swell, double seconds,
                                                     const DVec3& camera, u32& count);

} // namespace giant::render
