// Look zones (Unity's local Volumes, Godot's WorldEnvironment per place): a
// box or a sphere that gives the picture its own look while the camera is
// inside: a cave goes cool and dim, a desert warm, a dream soft-cornered.
// Plain data kept with the world; the editor lays what the camera stands in
// over the view's render settings each frame (nothing made, nothing kept).
#pragma once

#include "giant/core/types.h"
#include "giant/core/math.h"
#include "giant/world/soundscape.h"

#include <span>
#include <string>
#include <vector>

namespace giant::world {

inline constexpr usize k_max_look_zones = 256;

// What a zone lays over the picture, each value its "nothing" by default:
// the white balance moved, the tone mapped image's darks, middle and all a
// channel, the corners, grain, and the exposure, colour and contrast.
struct ZoneLook {
    float temperature = 0.0f; // added, -1 cool to 1 warm
    float tint = 0.0f;        // added, -1 green to 1 magenta
    Vec3 lift{0.0f, 0.0f, 0.0f};  // added, -0.5 to 0.5
    Vec3 gamma{1.0f, 1.0f, 1.0f}; // times, 0.25 to 4
    Vec3 gain{1.0f, 1.0f, 1.0f};  // times, 0 to 4
    float vignette = 0.0f;        // 0 to 1, laid over the view's
    float vignette_start = 0.4f;  // 0 to 0.95 (taken as the zone's vignette comes in)
    float film_grain = 0.0f;      // 0 to 1, laid over the view's
    float exposure = 0.0f;        // stops added, -8 to 8: at once, whatever auto exposure does
    float saturation = 1.0f;      // times, 0 to 2
    float contrast = 1.0f;        // times, 0.5 to 2
    bool operator==(const ZoneLook&) const = default;
};

// Faded in over `blend` metres in from its edges (0: at once), `strength`
// of it at most (0 to 1). Zones the camera is in together all apply, one
// over the other (their sums and products: the order does not matter).
struct LookZone {
    std::string name;
    ReverbShape shape = ReverbShape::box;
    DVec3 position{};
    float yaw_degrees = 0.0f;      // a box turned about up
    Vec3 size{10.0f, 4.0f, 10.0f}; // a box's sides (a sphere: x across), 0.01 to k_max_reverb_zone_size
    float blend = 2.0f;            // metres, 0 to 100
    float strength = 1.0f;         // 0 to 1
    bool enabled = true;
    ZoneLook look;
    bool operator==(const LookZone&) const = default;
};

// What is wrong with one (empty: nothing).
std::string look_zone_problem(const LookZone& zone);
// How much it has a camera at `point`: 0 outside to its strength at `blend` in or deeper.
float look_zone_weight(const LookZone& zone, const DVec3& point);
// The zones' looks at `point`, laid one over the other (none there: the
// default, which changes nothing) and held to a zone's own ranges (so many
// together never ask for more than one could). `inside`: how many had the
// point. The vignette begins at the zones' starts weighed by their
// vignettes; whatever the order, the same look.
ZoneLook look_at(std::span<const LookZone> zones, const DVec3& point, usize* inside = nullptr);

} // namespace giant::world
