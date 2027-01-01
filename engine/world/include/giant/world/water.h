// Lakes, rivers and the sea (world::Water in scene.h): checking a body
// and asking where water is. A point is in a lake when it is inside its
// shore, in a river when it is within half the river's width of its path
// (level, width and flow taken along it), and in the sea anywhere: what
// is under the water there is the caller's (water over the ground is the
// level above the ground, none where the ground rises over it). Hidden
// bodies are not there. Where bodies overlap the highest surface wins.
#pragma once

#include "giant/core/math.h"
#include "giant/core/types.h"
#include "giant/world/scene.h"

#include <array>
#include <optional>
#include <vector>
#include <span>
#include <string>
#include <string_view>

namespace giant::world {

// What is wrong with a body (limits as the editor's commands and the
// scene's loading keep them), or nothing.
std::optional<std::string> check_water(const Water& water);

std::string_view water_kind_name(WaterKind kind);

// Twice the signed area of a, b, c (x, z; positive turning anticlockwise),
// measured from `o` (kept near the points, so far from the origin the
// products stay exact enough).
double shore_turn(const WaterPoint& o, const WaterPoint& a, const WaterPoint& b, const WaterPoint& c);
// Whether any two edges of a closed shore that are not neighbours meet
// (touching counts; points in a straight line within a 1e-12 share of
// its area squared count as on it). What the editor refuses to draw.
bool shore_crosses_itself(std::span<const WaterPoint> shore);
// Whether a lake's outline can be drawn (none for other kinds): refused
// where it has no area (its points in a line) or crosses itself, points on
// top of the one before (or the first) left out first, as the editor draws
// it. Not in check_water, so a scene saved with such a lake still opens
// (the lake is just not drawn); what the editor's water commands refuse.
std::optional<std::string> check_lake_shore(const Water& w);
std::optional<WaterKind> water_kind_from_name(std::string_view name);

// The water at a point (x, z metres).
struct WaterHere {
    const Water* water = nullptr;
    float level = 0.0f;  // the surface's height
    float flow_x = 0.0f; // its flow (metres a second; rivers only)
    float flow_z = 0.0f;
    float width = 0.0f;  // rivers: the width there
    // The surface's slope there (rise a metre along x and z): the sea's
    // swell (physics' water; water_at's: level, 0).
    float slope_x = 0.0f;
    float slope_z = 0.0f;
};
std::optional<WaterHere> water_at(std::span<const Water> waters, double x, double z);

// One part of a body, for a caller keeping its own index of where the parts
// are (physics): a lake's shore or the sea (`segment` not looked at), or a
// river's stretch from path point `segment` to the next. `nearness` is a
// river's distance from its middle over its half width there (0 to 1):
// water_at takes the nearest stretch. A river ends square across at its first
// and last points, as it is drawn (none past them). Hidden: none.
std::optional<WaterHere> water_part_at(const Water& water, usize segment, double x, double z, double& nearness);
// A lake's shore crossed by the line along x at `z`: where, lowest x first (`out` filled anew). A place on
// the line is in the lake (water_part_at's answer, to the bit) when the crossings at an x over its own are
// odd in number. For a caller asking of a whole row of places (the shore map): a row's cost is the shore's
// points once, not once a place. Not a lake, hidden or under three points: none.
void lake_row(const Water& lake, double z, std::vector<double>& out);

// The ground a body covers, x and z (a sea: everywhere, false).
bool water_bounds(const Water& water, double& min_x, double& min_z, double& max_x, double& max_z);

// The sea's swell (water plan W5a): a few long waves the wind raises,
// the surface rising and falling under them. Physics floats bodies and
// swimmers on it and the renderer draws it, from the same waves, so what
// floats rides what is seen. A sea's `waves` scales it (0: still).
// Each wave's height at (x, z) at `seconds` is
//   amplitude * sin(k (dir_x x + dir_z z) - sqrt(g k) seconds + phase)
// (deep water's waves: k radians a metre move at sqrt(g k) / k). A wave
// with a bad number, no amplitude, no length or no direction is not there.
// A swell holds the wind's set of waves (k_swell_set, sea_swell) and,
// while the wind changes, the set before it fading out (SwellTrack).
inline constexpr u32 k_swell_set = 4;
inline constexpr u32 k_swell_waves = 2 * k_swell_set;
inline constexpr double k_swell_gravity = 9.81;
struct SwellWave {
    float dir_x = 1.0f; // where it runs (unit, level)
    float dir_z = 0.0f;
    float k = 0.0f;         // radians a metre (2 pi over its length)
    float amplitude = 0.0f; // metres up and down (0: none)
    float phase = 0.0f;     // radians at the origin at 0 seconds
    bool operator==(const SwellWave&) const = default;
};
struct Swell {
    std::array<SwellWave, k_swell_waves> waves{};
    bool operator==(const Swell&) const = default;
};

// The swell under wind `velocity` (m/s, its level part), in the first
// k_swell_set waves: longer and higher the stronger the wind (a fully
// grown sea's, Pierson-Moskowitz: its peak about 0.83 U^2 metres long,
// kept within 40 to 250 m, the fourth wave, from far off, 1.4 times that;
// significant height 0.21 U^2 / g, kept within 0.3 to 4 m), the main waves
// running with it. A calm keeps a low swell from far off (0.3 m).
Swell sea_swell(const Vec3& velocity);

// The swell following a changing wind without its waves jumping: a
// wave's length and direction held while the wind's own stay near them
// (within a tenth of the length, 15 degrees), only its height following
// (easing towards the wind's, k_swell_ease seconds to come most of the way);
// past that a new set starts, faded in over k_swell_fade seconds as the
// old one fades out (the same sines throughout: a wave's phase never
// moves but by its own speed). A change while a fade runs waits for it.
inline constexpr double k_swell_fade = 20.0;
inline constexpr double k_swell_ease = 10.0;
class SwellTrack {
public:
    // The wind at `seconds` (the water's clock). `sea_ice` (Ground::sea_ice): ice lies on the swell and
    // puts it down, all but a twentieth under a closed sea's.
    void update(const Vec3& velocity, double seconds, float sea_ice = 0.0f);
    const Swell& swell() const { return m_swell; }

private:
    std::array<SwellWave, k_swell_set> m_now{};
    std::array<SwellWave, k_swell_set> m_old{};
    double m_fade_start = 0.0;
    double m_last_seconds = 0.0;
    bool m_started = false;
    bool m_fading = false;
    Swell m_swell;
};
// The swell's height at (x, z) at `seconds` (metres above the still level,
// before the sea's `waves`; worked out in double, so far out and late on it
// keeps its millimetres). Not a number in: 0.
double swell_height(const Swell& swell, double x, double z, double seconds);
// Its height and slope (rise a metre along x and z) there.
struct SwellHere {
    double height = 0.0;
    double slope_x = 0.0;
    double slope_z = 0.0;
};
SwellHere swell_at(const Swell& swell, double x, double z, double seconds);
// The most it rises (its waves' amplitudes summed).
float swell_most(const Swell& swell);
// How much of the swell a sea raises (its `waves`, 0 to 4; a bad number: 0).
float swell_scale(const Water& water);
// The share of a sea's waves (scaled by `scale`, swell_scale's) left over water `depth` metres deep: 1 over deep
// water, a little more as they start to feel the bed, 0 where the ground stands over the level (as water.slang's
// shoaling draws them; a bad number: 0).
float shoal_share(float depth, float scale);

// The tide (Water::tide): a sea stands `tide` metres (over or under 0) off its `level`, the same everywhere. A river
// that runs out into it (tidal_river) rises and falls with it at its mouth, the less the higher it lies over the
// sea: tidal_level, its surface where it stood at `level`. A rising sea backs up into it, level.
inline constexpr float k_most_tide = 20.0f;
inline constexpr float k_tidal_over = 1.0f; // metres its end may lie over the sea (as WaterMeshes meets them)
// (One whose end lies in a lake of `all` runs out there, however near the sea's level.)
bool tidal_river(const Water& river, const Water& sea, std::span<const Water> all = {});
// The same water but for its giant waves, which move nothing that is made of it.
bool same_but_giants(const Water& a, const Water& b);
double tidal_level(double level, double sea_level, double tide);
// The highest a body's still water comes (its level; a sea's at a spring tide's high water): what grows stays over it.
float high_water(const Water& water);

// A giant wave (GiantWave) at a moment, and what it does at a place. The renderer draws the same from the same
// numbers (water.slang's giant_at) and physics floats, throws and carries by it.
//
// Its crest stands `at` the middle, `progress` (-1 to 1) of its run past its place, and runs down `dir`. It rises over
// the first of its run, leans on as it nears its place until its front stands nearly upright, throws its lip over (while
// it falls, `falls` of the run) and runs on as a bore, lower, to nothing. Away from its middle all of that comes later
// (k_giant_peel): it breaks from the middle out. Bad numbers: none (`height` 0).
struct GiantWaveNow {
    double x = 0.0;
    double z = 0.0;
    float dir_x = 0.0f;
    float dir_z = -1.0f;
    float height = 0.0f;
    float length = 0.0f;
    float half_width = 0.0f;
    float progress = 0.0f;
    float falls = 0.0f;
    float speed = 0.0f; // m/s it runs at (deep water's, of its length)
    float seconds = 0.0f; // it has been there
};
inline constexpr float k_giant_peel = 0.25f;  // of its run, how much later its ends break than its middle
inline constexpr float k_giant_front = 0.1f;  // of its length: how broad its front is, and
inline constexpr float k_giant_back = 0.2f;   // its back
inline constexpr float k_giant_lean = 0.93f;  // of what stands its front upright: how far on its crest is pushed as it breaks
inline constexpr float k_giant_trough = 0.1f; // of its height: the water drawn down ahead of it
GiantWaveNow giant_wave_now(const GiantWave& wave, double seconds);
// How long one takes from first to last, and how long from one to the next (the longer of that and `every`).
double giant_wave_takes(const GiantWave& wave);
struct GiantHere {
    double height = 0.0;  // metres over the sea there
    double slope = 0.0;   // its rise a metre down `dir`
    double flow = 0.0;    // m/s the water runs down `dir` (carried on in the bore, a little as an unbroken one passes)
    double broken = 0.0;  // 0 to 1: white water
};
GiantHere giant_wave_at(const GiantWaveNow& now, double x, double z);
// What is wrong with one, or nothing.
std::optional<std::string> check_giant_wave(const GiantWave& wave);

// How far the wind runs over a body's open water (its fetch, metres): what
// lets waves grow high enough to break on a shore (wave height grows about
// as the fetch's square root, JONSWAP). A lake's: 4 x area / shore length
// (a round lake's width; twice a long strip's width); a river's: twice its
// mean width; the sea's: unlimited (infinity).
double water_fetch(const Water& water);
// The share of the shore's surf a body has (0 to 1): none under
// k_surf_fetch_least metres of fetch (ripples break on no shore), all of it
// from k_surf_fetch_full (growing with the fetch's square root, as the waves' height).
inline constexpr double k_surf_fetch_least = 40.0;
inline constexpr double k_surf_fetch_full = 400.0;
float surf_share(const Water& water);

// Water running round what stands in it (water plan W4e: rocks, piers, a
// giant's leg left standing): the current parts round it as potential flow
// round a cylinder does (ideal flow, the water never through it: faster at
// its sides, still at its nose and tail), piles up against its nose (the
// bow wave: Bernoulli's U^2 / 2g at the stagnation point) and dips at its
// sides; behind it a wake runs slower (near it, back up against it), and
// eddies leave it in turn from either side (a Karman vortex street: one
// each side every 1 / f seconds, f = St U / D with Strouhal number
// k_obstacle_strouhal, carried off at k_obstacle_carry of the current and
// fading as they go), each spinning the water round its core (a
// Lamb-Oseen vortex: its core widening as it goes) and dipping the surface
// there (as a whirlpool does: the spin's pressure). One whose top is under
// the surface (a boulder just covered) parts the current less, the more
// so the deeper it is, and sheds no eddies (the water over it rises at its
// nose and tail and dips at its sides; in fast water a boil of foam is drawn).
//
// The renderer draws the same (water.slang's obstacle_flow, from
// render::WaterObstacle) and physics carries what floats and swims by it.
inline constexpr double k_obstacle_strouhal = 0.2;  // eddies shed a second (each side): St U / D
inline constexpr double k_obstacle_carry = 0.8;     // of the current the eddies are carried off at
inline constexpr double k_obstacle_eddies = 4.0;    // eddies a side behind it before they have faded out
inline constexpr double k_obstacle_least_speed = 0.15; // m/s: slower water sheds no eddies (and has no wake)
inline constexpr double k_obstacle_reach = 6.0;     // of its radius round it the parting is felt (faded from 4)
inline constexpr double k_obstacle_covered = 1.0;   // of its radius its top may be under the surface and still felt
// Water whose surface is farther from its own level than k_obstacle_rise, and
// k_obstacle_rise_per a metre away (a river falling past it: rapids up to
// a fall's slope, WaterFalls::k_fall_slope), is other water (a pool under a
// fall, a stretch above it): not parted, faded out over k_obstacle_rise_fade.
inline constexpr double k_obstacle_rise = 1.0;
inline constexpr double k_obstacle_rise_per = 0.35;
inline constexpr double k_obstacle_rise_fade = 0.5;
struct WaterObstacle {
    double x = 0.0;      // where it meets the surface (its middle there)
    double z = 0.0;
    float level = 0.0f;  // the water's surface there
    float radius = 0.0f; // metres, at the surface (a covered one: its widest)
    float flow_x = 0.0f; // the current coming at it (m/s), as the water has it there without it
    float flow_z = 0.0f;
    float covered = 0.0f; // metres its top is under the surface (0: it stands through)
    bool operator==(const WaterObstacle&) const = default;
};
// What it does to the water at (x, z): the change to the flow there (added
// to the water's own), and to the surface's height. `seconds`: the clock
// its eddies are shed by. Inside it (what drifts in where it has no body of
// its own to keep things out): its rim's, and a push out to the rim.
struct ObstacleFlow {
    double flow_x = 0.0;
    double flow_z = 0.0;
    double height = 0.0;
};
ObstacleFlow obstacle_flow(const WaterObstacle& o, double x, double z, double seconds);
// The eddies' phase (0 to 1: how far through shedding one; the next on the
// near side starts at 0, the far side's at 0.5) at `seconds`; worked out in
// double, so late on it still moves smoothly.
double obstacle_phase(const WaterObstacle& o, double seconds);
// The same, from a phase (what the renderer is given).
ObstacleFlow obstacle_flow_at_phase(const WaterObstacle& o, double x, double z, double phase);
// How much water at (x, z) whose surface is at `level` is its water (k_obstacle_rise): 1 its own,
// 0 other water, between where it fades. What it does there is taken this much.
double obstacle_water(const WaterObstacle& o, double x, double z, double level);
// The box round it where it does anything (x0, z0, x1, z1).
void obstacle_bounds(const WaterObstacle& o, double& x0, double& z0, double& x1, double& z1);

} // namespace giant::world
