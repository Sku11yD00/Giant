// Where the moon stands before the sun in an eclipse of it (Sky::eclipse).
#pragma once

#include "giant/core/math.h"

#include <algorithm>
#include <cmath>

namespace giant::render {

// The two discs, radians in radius (sky_common.slang draws them, world/clock.h's eclipse_light works out what they leave).
inline constexpr float k_sun_radius = 0.00465f;
inline constexpr float k_eclipse_moon_radius = 0.005f;

// Towards the moon's middle, `to_sun` (unit) towards the sun's: `eclipse` 0 its edge touches the sun's, 1 (or -1)
// they lie on each other; it comes from the sun's upper right (above 0) and goes to its lower left.
inline Vec3 eclipse_moon(const Vec3& to_sun, float eclipse) {
    const float e = std::clamp(eclipse, -1.0f, 1.0f);
    const float apart = (1.0f - std::abs(e)) * (k_sun_radius + k_eclipse_moon_radius) * (e < 0.0f ? -1.0f : 1.0f);
    // (To its right as it is looked at, level; a sun straight up has any way as right.)
    Vec3 right = normalize_or_zero(Vec3{-to_sun.z, 0.0f, to_sun.x});
    if (dot(right, right) < 0.5f) right = {1.0f, 0.0f, 0.0f};
    const Vec3 up = cross(right, to_sun);
    return normalize_or_zero(to_sun + (right * 0.9063f + up * 0.4226f) * apart);
}

} // namespace giant::render
