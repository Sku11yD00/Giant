// A lightning bolt's shape (Sky::bolt_top to Sky::bolt_foot, by Sky::bolt_seed),
// made on the CPU once a frame it is lit: the points of its main channel and
// its side channels and a few balls round runs of them, so sky_common.slang's
// bolt_glow hashes nothing and a pixel looks only at the runs its ray passes.
#pragma once

#include "giant/core/math.h"
#include "giant/core/types.h"

namespace giant::render {

inline constexpr u32 k_bolt_main = 25;                                       // points of the main channel (24 segments)
inline constexpr u32 k_bolt_branches = 3;                                    // side channels
inline constexpr u32 k_bolt_branch = 7;                                      // points of each (6 segments)
inline constexpr u32 k_bolt_points = k_bolt_main + k_bolt_branches * k_bolt_branch; // sky_common.slang k_bolt_points
inline constexpr u32 k_bolt_run = 4;                                        // points of a run (3 segments)
inline constexpr u32 k_bolt_runs = 8 + 2 * k_bolt_branches;                  // balls: the main channel's eight runs, two of each side channel
// The bolt's brightness at Sky::bolt_light 1 (sky_common.slang k_bolt_radiance; the sun's disc is 2000 x sun_light).
inline constexpr float k_bolt_radiance = 4000.0f;

struct BoltShape {
    // Camera-relative metres; w: how bright the segment from the point before to this one is
    // (0: none: a channel's first point).
    float points[k_bolt_points][4];
    // A ball round each run's four points (xyz its middle, w its radius): bolt_run_first.
    float balls[k_bolt_runs][4];
    float nearest; // metres from the camera to the nearest point of any segment
};

// The same shape for the same `seed` and the same line from top to foot (a strike keeps its
// shape while it lasts; moved, it moves whole). The main channel wanders within a quarter of
// its length of the straight line; side channels leave it in its upper two thirds and run down
// and out a third of its length, fainter, dying before the ground.
// The first point of run `r`: the main channel's runs 0 to 7 start at 3r; side channel b's two at
// its first point and its fourth.
constexpr u32 bolt_run_first(u32 r) { return r < 8 ? r * 3 : k_bolt_main + ((r - 8) / 2) * k_bolt_branch + ((r - 8) % 2) * 3; }

BoltShape bolt_shape(const DVec3& top, const DVec3& foot, u32 seed, const DVec3& camera);

} // namespace giant::render
