// The weather zones a frame draws (render::Sky::zones), checked and packed for
// the shaders (sky_common.slang's zones): camera-relative, in their order. Apart from the renderer so tests can check it.
#pragma once

#include "gpu_layout.h"

#include "giant/render/renderer.h"

#include <algorithm>
#include <cmath>

namespace giant::render {

// Metres from a camera in a zone that what falls there is the fog's; further off it is curtains.
inline constexpr float k_fall_near = 150.0f;

// `curtains`: the cloud pass runs and draws what falls in a zone; else that stays in the zone's fog.
inline void fill_sky_zones(gpu::SkyParams& p, const Sky& sky, const DVec3& camera, bool curtains = true) {
    const auto held = [](float v, float lo, float hi, float otherwise) { return std::isfinite(v) ? std::clamp(v, lo, hi) : otherwise; };
    const auto place = [&held](SkyPlace s) {
        s.cloud_density = held(s.cloud_density, 0.0f, 1.0f, 0.0f);
        s.cloud_cover = s.cloud_density > 0.0f ? held(s.cloud_cover, 0.0f, 1.0f, 0.0f) : 0.0f;
        s.fog_density = held(s.fog_density, 0.0f, 1.0f, 0.0f);
        s.fog_falloff = held(s.fog_falloff, 1e-5f, 10.0f, 0.005f);
        s.wetness = held(s.wetness, 0.0f, 1.0f, 0.0f);
        s.snow_cover = held(s.snow_cover, 0.0f, 1.0f, 0.0f);
        s.ice = held(s.ice, 0.0f, 1.0f, 0.0f);
        s.dust = s.fog_density > 0.0f ? held(s.dust, 0.0f, 1.0f, 0.0f) : 0.0f;
        s.falling_snow = held(s.falling_snow, 0.0f, 1.0f, 0.0f);
        s.falling_rain = held(s.falling_rain, 0.0f, 1.0f, 0.0f);
        s.rest_density = held(s.rest_density, 0.0f, 1.0f, 0.0f);
        s.rest_falloff = held(s.rest_falloff, 1e-5f, 10.0f, 0.005f);
        return s;
    };
    p.zone_count = 0;
    p.zone_clouds = 0;
    p.zone_dust = 0;
    if (sky.zone_count == 0) return;
    const SkyPlace outside = place(sky.outside);
    const auto cloudy = [](const SkyPlace& s) { return s.cloud_cover > 0.0f && s.cloud_density > 0.0f; };
    bool clouds = cloudy(outside);
    p.zone_dust = outside.dust > 0.0f ? 1u : 0u;
    float in_one = 0.0f; // how far the camera is into one where something falls
    for (u32 i = 0; i < std::min(sky.zone_count, k_max_sky_zones); ++i) {
        const SkyZone& z = sky.zones[i];
        const double x = z.x - camera.x, along = z.z - camera.z;
        // (Not a zone, or one past the far clouds: not drawn.)
        if (!(std::abs(x) < 1e6) || !(std::abs(along) < 1e6) || !(z.radius >= 1.0f) || !(z.radius <= 1e6f) || !std::isfinite(z.edge) ||
            !(z.strength > 0.0f)) {
            continue;
        }
        const SkyPlace here = place(z.here);
        gpu::GpuSkyZone& g = p.zones[p.zone_count];
        g = {};
        g.x = static_cast<float>(x);
        g.z = static_cast<float>(along);
        g.radius = z.radius;
        g.edge = std::clamp(z.edge, 1.0f, z.radius);
        g.cloud_cover = here.cloud_cover;
        g.cloud_density = here.cloud_density;
        g.wetness = here.wetness;
        g.snow_cover = here.snow_cover;
        g.fog_density = here.fog_density;
        g.fog_falloff = here.fog_falloff;
        g.ice = here.ice;
        g.dust = here.dust;
        if (g.dust > 0.0f) p.zone_dust = 1u;
        g.strength = std::min(z.strength, 1.0f);
        g.cloud_strength = z.cloud_strength >= 0.0f ? std::min(z.cloud_strength, 1.0f) : g.strength;
        g.bank = held(z.bank, 0.0f, 1.0f, 0.0f);
        const bool falls = curtains && here.falling_snow + here.falling_rain > 0.0f;
        g.falling_snow = falls ? here.falling_snow : 0.0f;
        g.falling_rain = falls ? here.falling_rain : 0.0f;
        g.rest_density = falls ? here.rest_density : here.fog_density;
        g.rest_falloff = falls ? here.rest_falloff : here.fog_falloff;
        // (Over a zone of a few metres its fog ends a few times its width up: no shaft into the sky.)
        const float low = std::clamp(1.0f - g.radius / 300.0f, 0.0f, 1.0f) / (3.0f * g.radius);
        g.fog_falloff += low;
        g.rest_falloff += low;
        clouds = clouds || cloudy(here);
        if (falls) { // (as the shaders' sky_zone_reach)
            const float t = std::clamp((g.radius - std::hypot(g.x, g.z)) / g.edge, 0.0f, 1.0f);
            in_one = std::max(in_one, t * t * (3.0f - 2.0f * t));
        }
        ++p.zone_count;
    }
    if (p.zone_count == 0) {
        p.zone_dust = 0;
        return;
    }
    p.zone_dust |= static_cast<u32>(std::lround(outside.dust * 255.0f)) << 8u;
    p.zone_clouds = clouds ? 1u : 0u;
    p.outside_cloud_cover = outside.cloud_cover;
    p.outside_cloud_density = outside.cloud_density;
    p.outside_wetness = outside.wetness;
    p.outside_snow_cover = outside.snow_cover;
    p.outside_fog_density = outside.fog_density;
    p.outside_fog_falloff = outside.fog_falloff;
    p.outside_ice = outside.ice;
    p.fall_near = k_fall_near * in_one;
}

} // namespace giant::render
