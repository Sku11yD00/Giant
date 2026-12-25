// Which rows of the aurora's sky map (sky.slang cs_aurora) a frame draws again. The map holds
// the northern lights by direction (they stand so far off that the camera's place does not
// matter) and every sky pixel reads it, so what the search for the curtains costs does not grow
// with the picture. It drifts slowly: an eighth of it a frame, top to bottom, keeps every row
// younger than the eye can tell; all of it at once where a row left over would show (a first
// map, another pole, the clock set). While its strength changes (the weather turning) all of it
// moves every frame: a second, soft map of half the side, a quarter of the texels, is kept in its
// place, and the two are blended over as a change starts and as it ends, so the sharpness never
// jumps.
#pragma once

#include "giant/core/types.h"

#include <algorithm>
#include <cmath>

namespace giant::render {

inline constexpr u32 k_aurora_map_size = 1536;  // texels a side: 0.04 to 0.16 degrees each (sky_common.slang)
inline constexpr u32 k_aurora_map_strips = 8;   // frames the map takes to go round
inline constexpr double k_aurora_map_age = 0.5; // seconds of the sky's time the oldest row may lag by

inline constexpr u32 k_aurora_soft_size = k_aurora_map_size / 2; // the soft map's side (under the sharp one, in the same texture)
inline constexpr double k_aurora_blend = 0.4;   // seconds the one takes to go over into the other

struct AuroraMap {
    bool made = false;
    bool sharp = false;  // the sharp map is of this strength and pole (else it is drawn whole before it is seen)
    float soft = 0.0f;   // the soft map's share of what is seen, 0 to 1
    float strength = 0.0f;
    float pole[2] = {};  // the way to the stars' pole, x and z
    double time = 0.0;   // the sky's time last frame
    u32 next = 0;        // the row the next frame starts at
    u32 behind = 0;      // rows drawn at a time before the last one
};

struct AuroraRows {
    u32 first = 0;     // of the sharp map
    u32 count = 0;     // 0: it is as it should be, or not seen
    bool soft = false; // the soft map, whole
};

inline AuroraRows aurora_rows(AuroraMap& map, float strength, float pole_x, float pole_z, double time) {
    if (!std::isfinite(time)) time = 0.0; // (as the shader's clock)
    const double step = time - map.time;
    const bool jumped = !map.made || map.pole[0] != pole_x || map.pole[1] != pole_z || step < 0.0 || step >= k_aurora_map_age;
    const bool turning = map.made && map.strength != strength;
    if (jumped || turning) map.sharp = false;
    // (Nothing of before to blend with after a jump; in a pause no time to do it in.)
    const double blend = jumped || step <= 0.0 ? 1.0 : step / k_aurora_blend;
    map.soft = static_cast<float>(std::clamp(static_cast<double>(map.soft) + (turning ? blend : -blend), 0.0, 1.0));
    map.made = true;
    map.strength = strength;
    map.pole[0] = pole_x;
    map.pole[1] = pole_z;
    map.time = time;
    AuroraRows rows;
    rows.soft = map.soft > 0.0f;
    if (map.soft >= 1.0f) {
        map.sharp = false; // (not seen, not kept)
        return rows;
    }
    if (!map.sharp) {
        map.sharp = true;
        map.next = 0;
        map.behind = 0;
        rows.count = k_aurora_map_size;
        return rows;
    }
    if (step > 0.0) map.behind = k_aurora_map_size;
    if (map.behind == 0) return rows;
    // (A strip, or more of them where the frames are long.)
    const u32 strip = k_aurora_map_size / k_aurora_map_strips;
    const u32 strips = std::clamp(static_cast<u32>(std::ceil(step / k_aurora_map_age * k_aurora_map_strips)), 1u, k_aurora_map_strips);
    rows.first = map.next;
    rows.count = std::min(strips * strip, k_aurora_map_size - map.next);
    map.next = (map.next + rows.count) % k_aurora_map_size;
    map.behind -= std::min(map.behind, rows.count);
    return rows;
}

} // namespace giant::render
