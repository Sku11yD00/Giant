// The colour the year turns what is green to: leaves yellow, orange or red (each tree its own), then
// brown; grass straw. shaders/season_color.slang has the same, line for line (a pixel's), this one for
// what the CPU colours (the far ground's grass) and the tests.
#pragma once

#include "giant/core/math.h"

#include <algorithm>

namespace giant::render {

// `c`: linear. `turned`, `withered`: FrameInput::season_turned, season_withered. `tone`: 0 to 1, which
// colour this tree goes (0 yellow, 1 red). `when`: 0 to 1, how late it starts (season_when: a tree's own,
// by its tone but not by its colour, reds are not all late; what has a tone drifting over the ground must
// give another smooth field, season_when of one would run through its 37 steps in stripes). What is not
// green comes back as it was.
inline float season_when(float tone) { return tone * 37.0f - std::floor(tone * 37.0f); }
inline Vec3 season_color(const Vec3& c, float turned, float withered, float tone, float when, bool grass) {
    const auto smooth = [](float a, float b, float x) {
        const float t = std::clamp((x - a) / (b - a), 0.0f, 1.0f);
        return t * t * (3.0f - 2.0f * t);
    };
    const auto luma = [](const Vec3& v) { return dot(v, Vec3{0.2126f, 0.7152f, 0.0722f}); };
    const float g = std::max(c.y, 1e-4f);
    const float green = smooth(0.0f, 0.2f, (g - c.x) / g) * smooth(0.1f, 0.35f, (g - c.z) / g);
    const float lum = luma(c);
    // (Brighter than the green it was, but giving back no more light than it gets: by its largest channel.)
    const auto held = [](const Vec3& v) { return v * (0.9f / std::max(0.9f, std::max(v.x, std::max(v.y, v.z)))); };
    if (grass) {
        const Vec3 straw = held(Vec3{1.3195f, 0.9790f, 0.4682f} * (lum * 1.25f)); // (its luminance 1)
        return lerp(c, straw, (0.35f * turned + 0.6f * withered) * green);
    }
    const float t = smooth(0.0f, 1.0f, turned * 1.7f - 0.7f * when);
    const float red = smooth(0.65f, 0.95f, tone);
    const Vec3 yellow{0.80f, 0.52f, 0.05f};
    const Vec3 own = lerp(lerp(yellow, Vec3{0.75f, 0.27f, 0.03f}, smooth(0.2f, 0.55f, tone)), Vec3{0.50f, 0.085f, 0.03f}, red);
    const Vec3 hue = lerp(yellow, own, t); // (through yellow on the way)
    Vec3 out = lerp(c, held(hue * (lum * (1.55f - 0.35f * red) / luma(hue))), t);
    out = lerp(out, held(Vec3{1.5802f, 0.8955f, 0.4214f} * (lum * 0.8f)), withered * 0.85f * t); // (brown, its luminance 1)
    return lerp(c, out, green);
}

} // namespace giant::render
