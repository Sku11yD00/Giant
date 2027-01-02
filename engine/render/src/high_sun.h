// The sun's light at a height above the ground, through the air over it: sky_common.slang's
// sun_transmittance, sum for sum. It is one for the whole layer of high clouds, so the frame works
// it out once here (SkyParams::high_sun); every pixel of sky did, and it was most of their cost.
#pragma once

#include "giant/core/types.h"

#include <algorithm>
#include <array>
#include <cmath>

namespace giant::render {

inline constexpr double k_high_cloud_height = 9000.0; // metres above y = 0 (sky_common.slang has the same)

// The share of each colour that comes through to `height` metres, along a way `sun_y` up. None
// where the earth stands before the sun.
inline std::array<float, 3> sun_transmittance(double height, double sun_y, double haze) {
    constexpr double k_earth = 6360000.0, k_top = 100000.0; // (sky_common.slang's, all of these)
    constexpr double k_air[3] = {5.802e-6, 13.558e-6, 33.1e-6};
    constexpr double k_haze = 4.4e-6 * 1.11;
    constexpr u32 k_steps = 6;
    const double out = k_earth + height, along = out * sun_y;
    const double ground = along * along - height * (2.0 * k_earth + height);
    if (along < 0.0 && ground >= 0.0) return {0.0f, 0.0f, 0.0f};
    const double ds = (std::sqrt(std::max(along * along + (k_top - height) * (2.0 * k_earth + k_top + height), 0.0)) - along) / k_steps;
    double air = 0.0, mist = 0.0;
    for (u32 i = 0; i < k_steps; ++i) {
        const double t = (i + 0.5) * ds;
        const double h = std::max(std::sqrt(out * out + 2.0 * along * t + t * t) - k_earth, 0.0);
        air += std::exp(-h / 8000.0) * ds;
        mist += std::exp(-h / 1200.0) * ds;
    }
    std::array<float, 3> through{};
    for (u32 c = 0; c < 3; ++c) through[c] = static_cast<float>(std::exp(-k_air[c] * air - k_haze * haze * mist));
    return through;
}

} // namespace giant::render
