// Footprints as the foot that makes them is: the sole a character's file has
// (anim::FootSole: the underside of its foot, or of whatever is worn on it,
// as the mesh has it), posed as it is when the foot comes down, pressed into
// the ground as far as the ground gives (world::GroundGive: snow deep and
// crisp, mud with a rim pushed up, sand soft-edged, rock not at all).
//
// So a bare foot leaves its toes apart and its arch shallow, a flat sole the
// whole sole, a high heel its heel's tip and the ball of the foot; a heel
// that lands first digs deeper at the heel; the print lies under the sole,
// not the ankle; and a bigger foot, or a bigger shoe, leaves a bigger print.
// A character whose clothes change is another file, and so another sole.
#pragma once

#include "giant/anim/skeleton.h"
#include "giant/core/math.h"
#include "giant/world/terrain.h"
#include "giant/world/scene.h"
#include "giant/world/terrain_brush.h"

#include <optional>
#include <span>
#include <vector>

namespace giant::editor {

// A sole as it is posed now: its points (world axes, +y up) metres from `origin`, the way its
// toes point (world axes) and how far apart its points are (metres, at its drawn size).
struct PosedSole {
    DVec3 origin{};
    std::vector<Vec3> points;
    Vec3 forward{};
    float cell = 0.0f;
};

// `sole` posed: its points through their joints' model matrices (`model`, one a joint), then the
// entity's (`at`: its position, turn and scale; even scale or not). None when the sole has no
// points or a joint is past `model`.
std::optional<PosedSole> pose_sole(const anim::FootSole& sole, std::span<const Mat4> model, const world::Transform& at);

// Where a posed sole lies on the ground (x, z: the middle of its outline along and across the way
// its toes point, as press_sole lays the print out; y: its lowest point).
DVec3 sole_middle(const PosedSole& sole);

// How long it is along the way its toes point, over the ground (metres; 0: no points).
double sole_length(const PosedSole& sole);

// The print it presses: a dent (world::Dent with its stamp) centred on sole_middle. Its lowest point
// sinks `depth` metres times the ground's give into the ground (k_max_print_depth at most), every
// other point as much less as it stands higher (the arch, a heel's waist, a toe lifted: none once
// higher than that); the ground round it is pushed up by the ground's rim and its edge slumped by
// its softening; and the whole is smoothed over the ground's `spacing` (what the terrain can hold:
// so everything that reads the dent at a point, foliage and water too, finds the ground it made).
// The grid is the sole's own spacing (at most k_max_print_side samples a side: a bigger sole is
// made coarser). None when it presses nothing, points straight up or down, or reaches past
// k_max_print_reach (as far as a person's print at a thousand times: the caller presses that).
inline constexpr u32 k_max_print_side = 96;
inline constexpr float k_max_print_depth = 100.0f;
inline constexpr double k_max_print_reach = 300.0;
std::optional<world::Dent> press_sole(const PosedSole& sole, float depth, const world::GroundGive& ground, double spacing = 0.0);

} // namespace giant::editor
