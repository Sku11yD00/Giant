// The weather zones a frame draws, packed for the shaders: camera-relative, in
// their order, bad ones left out.
#include "../src/sky_zones.h"

#include "giant_test.h"

#include <cmath>
#include <limits>
#include <random>

using namespace giant;
using namespace giant::render;

namespace {

SkyZone zone(double x, double z, float radius, float edge, float fog) {
    SkyZone out;
    out.x = x;
    out.z = z;
    out.radius = radius;
    out.edge = edge;
    out.here.fog_density = fog;
    out.here.fog_falloff = 0.02f;
    out.here.snow_cover = 1.0f;
    return out;
}

} // namespace

GIANT_TEST("sky zones: packed from the camera, in their order; none is none") {
    Sky sky;
    gpu::SkyParams p{};
    p.zone_count = 9;
    fill_sky_zones(p, sky, {});
    GIANT_CHECK(p.zone_count == 0 && p.zone_clouds == 0);
    sky.outside.fog_density = 0.001f;
    sky.outside.fog_falloff = 0.003f;
    sky.zones[0] = zone(1e7 + 100.0, 50.0, 500.0f, 100.0f, 0.05f);
    sky.zones[1] = zone(1e7 + 100.0, 50.0, 50.0f, 10.0f, 0.0f);
    sky.zones[2] = zone(1e7 - 5000.0, 0.0, 400.0f, 1000.0f, 0.01f);
    sky.zone_count = 3;
    fill_sky_zones(p, sky, {1e7, 30.0, 0.0});
    GIANT_CHECK(p.zone_count == 3 && p.zones[0].x == 100.0f && p.zones[0].z == 50.0f && p.zones[2].x == -5000.0f);
    GIANT_CHECK(p.zones[0].fog_density == 0.05f && p.zones[1].fog_density == 0.0f && p.zones[1].radius == 50.0f && p.zones[2].fog_falloff == 0.02f);
    GIANT_CHECK(p.zones[2].edge == 400.0f && p.outside_fog_density == 0.001f && p.zone_clouds == 0);
    // Cloud anywhere is cloud to march; a cover with no density is none.
    sky.zones[2].here.cloud_cover = 0.9f;
    sky.zones[2].here.cloud_density = 0.0f;
    fill_sky_zones(p, sky, {});
    GIANT_CHECK(p.zone_clouds == 0);
    sky.zones[2].here.cloud_density = 0.5f;
    sky.zones[0].x = sky.zones[1].x = sky.zones[2].x = 0.0;
    fill_sky_zones(p, sky, {});
    GIANT_CHECK(p.zone_clouds == 1 && p.zones[2].cloud_cover == 0.9f);
    sky.outside.dust = 1.0f;
    fill_sky_zones(p, sky, {});
    GIANT_CHECK(p.zone_dust == (sky.outside.fog_density > 0.0f ? 0xff01u : 0u)); // (a storm outside, seen from a clear zone)
    sky.outside.dust = 0.0f;
    fill_sky_zones(p, sky, {});
    // Dust is a share of a fog: none without one, whatever comes in held.
    GIANT_CHECK(p.zone_dust == 0);
    sky.zones[1].here.dust = 0.5f;
    fill_sky_zones(p, sky, {});
    GIANT_CHECK(p.zone_dust == 0 && p.zones[1].dust == 0.0f);
    sky.zones[0].here.dust = 7.0f;
    sky.zones[2].here.dust = std::nanf("");
    fill_sky_zones(p, sky, {});
    GIANT_CHECK(p.zone_dust == 1 && p.zones[0].dust == 1.0f && p.zones[2].dust == 0.0f);
}

GIANT_TEST("sky zones: what falls in one is the cloud pass's, or its fog's where no cloud pass runs") {
    Sky sky;
    gpu::SkyParams p{};
    sky.zones[0] = zone(0.0, 0.0, 500.0f, 100.0f, 0.03f);
    sky.zones[0].bank = 7.0f;
    sky.zones[1] = sky.zones[0];
    SkyPlace& here = sky.zones[0].here;
    here.falling_snow = 0.02f;
    here.rest_density = 0.01f;
    here.rest_falloff = 0.05f;
    sky.zone_count = 2;
    fill_sky_zones(p, sky, {}, true);
    GIANT_CHECK(p.zones[0].falling_snow == 0.02f && p.zones[0].rest_density == 0.01f && p.zones[0].rest_falloff == 0.05f && p.zones[0].bank == 1.0f);
    // Its clouds are as strong as it is, unless they have a strength of their own.
    GIANT_CHECK(p.zones[0].cloud_strength == p.zones[0].strength);
    sky.zones[0].cloud_strength = 0.25f;
    fill_sky_zones(p, sky, {}, true);
    GIANT_CHECK(p.zones[0].cloud_strength == 0.25f && p.zones[0].strength == 1.0f);
    GIANT_CHECK(p.zones[0].fog_density == 0.03f); // (all of it, for the first metres)
    // Nothing falling: the rest is the whole fog, whatever it says.
    GIANT_CHECK(p.zones[1].falling_snow == 0.0f && p.zones[1].rest_density == 0.03f && p.zones[1].rest_falloff == p.zones[1].fog_falloff);
    // It is fog for the first 150 m of a camera in the zone, half that half way over its edge, none outside.
    GIANT_CHECK(p.fall_near == 150.0f);
    fill_sky_zones(p, sky, {450.0, 0.0, 0.0}, true);
    GIANT_CHECK(std::abs(p.fall_near - 75.0f) < 0.01f);
    fill_sky_zones(p, sky, {501.0, 0.0, 0.0}, true);
    GIANT_CHECK(p.fall_near == 0.0f);
    fill_sky_zones(p, sky, {}, false);
    GIANT_CHECK(p.zones[0].falling_snow == 0.0f && p.zones[0].rest_density == 0.03f && p.zones[0].rest_falloff == p.zones[0].fog_falloff);
}

GIANT_TEST("sky zones: over one of a few metres the fog ends a few times its width up; a wide one's stays") {
    Sky sky;
    gpu::SkyParams p{};
    sky.zones[0] = zone(0.0, 0.0, 10.0f, 5.0f, 0.03f);
    sky.zones[1] = zone(0.0, 0.0, 300.0f, 5.0f, 0.03f);
    sky.zones[0].here.fog_falloff = sky.zones[1].here.fog_falloff = 0.0005f;
    sky.zone_count = 2;
    fill_sky_zones(p, sky, {});
    GIANT_CHECK(p.zones[0].fog_falloff * 30.0f > 0.9f && p.zones[0].rest_falloff == p.zones[0].fog_falloff && p.zones[1].fog_falloff == 0.0005f);
}

GIANT_TEST("sky zones: whatever they hold, what the shaders get is numbers in range (a fuzz)") {
    std::mt19937 rng(11);
    const float bad[] = {std::numeric_limits<float>::quiet_NaN(), std::numeric_limits<float>::infinity(), -std::numeric_limits<float>::infinity(),
                         -1.0f, 0.0f, 0.5f, 1.0f, 3e8f, 500.0f, 1e-30f};
    const auto any = [&] { return bad[rng() % std::size(bad)]; };
    const auto unit = [](float v) { return v >= 0.0f && v <= 1.0f; };
    u32 kept = 0;
    for (int i = 0; i < 20000; ++i) {
        Sky sky;
        const auto place = [&]() -> SkyPlace { return {any(), any(), any(), any(), any(), any(), any(), any(), any(), any(), any()}; };
        sky.outside = place();
        sky.zone_count = static_cast<u32>(rng() % 12); // (more than there are: held)
        for (SkyZone& z : sky.zones) z = {static_cast<double>(any()), static_cast<double>(any()), any(), any(), any(), place(), any()};
        gpu::SkyParams p{};
        fill_sky_zones(p, sky, {static_cast<double>(any()), 0.0, 0.0});
        GIANT_CHECK(p.zone_count <= k_max_sky_zones);
        GIANT_CHECK(p.zone_count == 0 || (p.fall_near >= 0.0f && p.fall_near <= 150.0f));
        kept += p.zone_count;
        GIANT_CHECK(unit(p.outside_cloud_cover) && unit(p.outside_fog_density) && unit(p.outside_snow_cover) && unit(p.outside_ice));
        for (u32 k = 0; k < p.zone_count; ++k) {
            const gpu::GpuSkyZone& g = p.zones[k];
            GIANT_CHECK(std::isfinite(g.x) && std::isfinite(g.z) && g.radius >= 1.0f && g.edge >= 1.0f && g.edge <= g.radius && unit(g.strength));
            GIANT_CHECK(unit(g.cloud_cover) && unit(g.cloud_density) && unit(g.fog_density) && unit(g.wetness) &&
                        unit(g.snow_cover) && unit(g.ice) && g.fog_falloff > 0.0f);
            GIANT_CHECK(unit(g.falling_snow) && unit(g.falling_rain) && unit(g.rest_density) && g.rest_falloff > 0.0f && unit(g.bank));
        }
    }
    GIANT_CHECK(kept > 1000);
}
