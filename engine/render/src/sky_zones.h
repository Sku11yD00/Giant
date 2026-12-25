// The weather zones a frame draws (render::Sky::zones), checked and packed for
// the shaders (sky_common.slang's zones): camera-relative, in their order, each
// with the fog it takes the place of. Apart from the renderer so tests can check it.
#pragma once

#include "gpu_layout.h"

#include "giant/render/renderer.h"

#include <algorithm>
#include <cmath>

namespace giant::render {

// How much of a zone is at a place `x`, `z` from its middle (as world::weather_zone_reach).
inline float sky_zone_reach(double x, double z, float radius, float edge) {
    const double t = std::clamp((static_cast<double>(radius) - std::sqrt(x * x + z * z)) / std::max(static_cast<double>(edge), 1.0), 0.0, 1.0);
    return static_cast<float>(t * t * (3.0 - 2.0 * t));
}

inline void fill_sky_zones(gpu::SkyParams& p, const Sky& sky, const DVec3& camera) {
    const auto held = [](float v, float lo, float hi, float otherwise) { return std::isfinite(v) ? std::clamp(v, lo, hi) : otherwise; };
    const auto place = [&held](SkyPlace s) {
        s.cloud_density = held(s.cloud_density, 0.0f, 1.0f, 0.0f);
        s.cloud_cover = s.cloud_density > 0.0f ? held(s.cloud_cover, 0.0f, 1.0f, 0.0f) : 0.0f;
        s.fog_density = held(s.fog_density, 0.0f, 1.0f, 0.0f);
        s.fog_falloff = held(s.fog_falloff, 1e-5f, 10.0f, 0.005f);
        s.wetness = held(s.wetness, 0.0f, 1.0f, 0.0f);
        s.snow_cover = held(s.snow_cover, 0.0f, 1.0f, 0.0f);
        s.ice = held(s.ice, 0.0f, 1.0f, 0.0f);
        return s;
    };
    p.zone_count = 0;
    p.zone_clouds = 0;
    if (sky.zone_count == 0) return;
    const SkyPlace outside = place(sky.outside);
    const auto cloudy = [](const SkyPlace& s) { return s.cloud_cover > 0.0f && s.cloud_density > 0.0f; };
    bool clouds = cloudy(outside);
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
        g.strength = std::min(z.strength, 1.0f);
        g.under_density = outside.fog_density;
        g.under_falloff = outside.fog_falloff;
        for (u32 k = 0; k < p.zone_count; ++k) {
            const gpu::GpuSkyZone& o = p.zones[k];
            const float share = o.strength * sky_zone_reach(static_cast<double>(g.x) - o.x, static_cast<double>(g.z) - o.z, o.radius, o.edge);
            g.under_density += (o.fog_density - g.under_density) * share;
            g.under_falloff += (o.fog_falloff - g.under_falloff) * share;
        }
        clouds = clouds || cloudy(here);
        ++p.zone_count;
    }
    if (p.zone_count == 0) return;
    p.zone_clouds = clouds ? 1u : 0u;
    p.outside_cloud_cover = outside.cloud_cover;
    p.outside_cloud_density = outside.cloud_density;
    p.outside_wetness = outside.wetness;
    p.outside_snow_cover = outside.snow_cover;
    p.outside_fog_density = outside.fog_density;
    p.outside_fog_falloff = outside.fog_falloff;
    p.outside_ice = outside.ice;
}

} // namespace giant::render
