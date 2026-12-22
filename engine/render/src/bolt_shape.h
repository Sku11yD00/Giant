// A lightning bolt's shape (Sky::bolt_top to Sky::bolt_foot, by Sky::bolt_seed),
// made on the CPU once a frame it is lit: the points of its main channel and
// its side channels and a few balls round runs of them, so sky_common.slang's
// bolt_glow hashes nothing and a pixel looks only at the runs its ray passes.
#pragma once

#include "giant/core/math.h"
#include "giant/core/types.h"

namespace giant::render {

inline constexpr u32 k_bolt_knots = 25;                                      // the main channel's knots: its wander
inline constexpr u32 k_bolt_fine = 4;                                        // segments between two knots (each halved twice, its middle thrown aside)
inline constexpr u32 k_bolt_main = (k_bolt_knots - 1) * k_bolt_fine + 1;     // points of the main channel (96 segments)
inline constexpr u32 k_bolt_branches = 3;                                    // side channels
inline constexpr u32 k_bolt_branch_knots = 7;
inline constexpr u32 k_bolt_branch = (k_bolt_branch_knots - 1) * k_bolt_fine + 1; // points of each (24 segments)
inline constexpr u32 k_bolt_points = k_bolt_main + k_bolt_branches * k_bolt_branch; // sky_common.slang k_bolt_points
inline constexpr u32 k_bolt_run = 7;                                         // points of a run (6 segments)
inline constexpr u32 k_bolt_main_runs = (k_bolt_main - 1) / (k_bolt_run - 1);       // 16
inline constexpr u32 k_bolt_branch_runs = (k_bolt_branch - 1) / (k_bolt_run - 1);   // 4
inline constexpr u32 k_bolt_runs = k_bolt_main_runs + k_bolt_branches * k_bolt_branch_runs; // balls
// The bolt's brightness at Sky::bolt_light 1 (sky_common.slang k_bolt_radiance; the sun's disc is 2000 x sun_light).
inline constexpr float k_bolt_radiance = 4000.0f;

struct BoltShape {
    // Camera-relative metres; w: how bright the segment from the point before to this one is
    // (0: none: a channel's first point).
    float points[k_bolt_points][4];
    // A ball round each run's seven points (xyz its middle, w its radius): bolt_run_first.
    float balls[k_bolt_runs][4];
    float bound[4]; // a ball round all of it
    float nearest;  // metres from the camera to the nearest point of any segment
};

// The same shape for the same `seed` and the same line from top to foot (a strike keeps its
// shape while it lasts; moved, it moves whole). The main channel wanders within a quarter of
// its length of the straight line, by its knots; between two knots it is halved twice, each
// middle thrown aside by a share of the piece's length (a real channel is crooked at every
// size: straight from knot to knot, a near bolt was a ruler's zigzag). Side channels leave it
// in its upper two thirds, each from its own stretch of it (two knots at least between two
// starts) and to its own side (72 degrees at least between two: they part, where two from
// neighbouring points to like sides crossed at once in a small loop; seen from the side two
// may still cross farther out), and run down and out a third of its length, fainter, dying
// before the ground. Any line is taken (the wander is across it), though a strike is near upright.
// The first point of run `r`: the main channel's runs first, then each side channel's.
constexpr u32 bolt_run_first(u32 r) {
    return r < k_bolt_main_runs ? r * (k_bolt_run - 1)
                                : k_bolt_main + ((r - k_bolt_main_runs) / k_bolt_branch_runs) * k_bolt_branch +
                                      ((r - k_bolt_main_runs) % k_bolt_branch_runs) * (k_bolt_run - 1);
}

BoltShape bolt_shape(const DVec3& top, const DVec3& foot, u32 seed, const DVec3& camera);

} // namespace giant::render
