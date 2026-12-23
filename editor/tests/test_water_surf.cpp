// A sea's breakers throw up spray where their lips land: on the band of
// depths a lip lands in, where a crest stands now, thrown toward the shore.
#include "../src/water_surf.h"

#include "giant_test.h"

#include <cmath>
#include <limits>

using namespace giant;
using namespace giant::editor;

namespace {

// A beach falling east: the ground `slope` a metre lower each metre of x, at the sea's level (0) at x 0.
WaterSurf::Ground beach(double slope) {
    return [slope](double x, double) { return std::optional<double>(-slope * x); };
}

struct Born {
    u32 particles = 0;
    u32 bursts = 0;
    bool in_band = true;
    bool on_crest = true;
    bool shoreward = true;
    bool over_water = true;
    double x_min = 1e9, x_max = -1e9;
};

Born run(WaterSurf& surf, const WaterSurf::Ground& ground, const render::WaterBreakers& b, const DVec3& camera,
         u32 frames = 120, double seconds = 1.0 / 60.0, double slope = 0.07) {
    EffectsState fx;
    world::Scene scene;
    Born out;
    const EffectsState::Ground flat = [](double, double) { return std::optional<double>(0.0); };
    for (u32 f = 0; f < frames; ++f) {
        fx.update(scene, camera, seconds, flat);
        surf.update(fx, ground, 0.0, b, camera, seconds);
        for (const render::ParticleBurst& p : fx.take()) {
            ++out.bursts;
            out.particles += p.count;
            const double water = slope * p.position.x;
            if (water <= WaterSurf::k_band_from * b.depth || water >= WaterSurf::k_band_to * b.depth) out.in_band = false;
            const double cycles = water / b.spacing + b.cycles;
            double a = cycles - std::floor(cycles);
            if (a > 0.5) a -= 1.0;
            if (std::fabs(a) >= WaterSurf::k_crest) out.on_crest = false;
            // (The shore is west: thrown up and toward it.)
            if (!(p.direction.x < 0.0f) || !(p.direction.y > 0.5f) || std::fabs(p.direction.z) > 1e-4f) out.shoreward = false;
            if (p.position.y < 0.0 || p.ground > 0.0) out.over_water = false;
            out.x_min = std::min(out.x_min, p.position.x);
            out.x_max = std::max(out.x_max, p.position.x);
        }
    }
    return out;
}

render::WaterBreakers breakers_at(double seconds) { return render::water_breakers(1.0f, 1.0f, {9.0f, 0.0f, 0.0f}, seconds); }

} // namespace

GIANT_TEST("water surf: the breakers' numbers follow the sea's waves, its surf and the wind") {
    const render::WaterBreakers full = breakers_at(0.0);
    GIANT_CHECK(std::fabs(full.depth - 1.5f) < 1e-5f && std::fabs(full.height - 1.05f) < 1e-5f && full.spacing == 0.8f);
    GIANT_CHECK(std::fabs(full.cycles + 0.25f) < 1e-6f);
    // (The surf's clock: a wave every 6 seconds.)
    GIANT_CHECK(std::fabs(breakers_at(3.0).cycles - 0.25f) < 1e-5f && std::fabs(breakers_at(6.0).cycles + 0.25f) < 1e-5f);
    GIANT_CHECK(render::water_breakers(0.0f, 1.0f, {9.0f, 0.0f, 0.0f}, 0.0).depth == 0.0f);
    GIANT_CHECK(render::water_breakers(1.0f, 0.0f, {9.0f, 0.0f, 0.0f}, 0.0).depth == 0.0f);
    const render::WaterBreakers calm = render::water_breakers(1.0f, 1.0f, {0.0f, 0.0f, 0.0f}, 0.0);
    GIANT_CHECK(calm.depth > 0.0f && calm.depth < 0.5f * full.depth);
    const render::WaterBreakers bad =
        render::water_breakers(std::numeric_limits<float>::quiet_NaN(), 2.0f, {0.0f, 0.0f, 0.0f}, std::numeric_limits<double>::infinity());
    GIANT_CHECK(bad.depth == 0.0f && std::isfinite(bad.cycles));
}

GIANT_TEST("water surf: spray is born on the band a lip lands in, under a crest, thrown toward the shore") {
    WaterSurf surf;
    // (Over two seconds with the clock held: the crests stand still, the spray along them.)
    const render::WaterBreakers b = breakers_at(1.0);
    const Born born = run(surf, beach(0.07), b, {12.0, 2.0, 0.0});
    GIANT_CHECK(born.bursts > 20 && born.particles == born.bursts * 3);
    GIANT_CHECK(born.in_band && born.on_crest && born.shoreward && born.over_water);
    GIANT_CHECK(surf.stats().tried > 0 && surf.stats().tried <= WaterSurf::k_most_tries);
    // The same again from the start: deterministic.
    WaterSurf again;
    const Born twin = run(again, beach(0.07), b, {12.0, 2.0, 0.0});
    GIANT_CHECK(twin.bursts == born.bursts && twin.x_min == born.x_min && twin.x_max == born.x_max);
}

GIANT_TEST("water surf: none paused, with no breakers, over a flat or sheer bed, far from the surf, or with bad numbers") {
    const render::WaterBreakers b = breakers_at(1.0);
    {
        WaterSurf surf;
        GIANT_CHECK(run(surf, beach(0.07), b, {12.0, 2.0, 0.0}, 120, 0.0).bursts == 0);
    }
    {
        WaterSurf surf;
        GIANT_CHECK(run(surf, beach(0.07), render::WaterBreakers{}, {12.0, 2.0, 0.0}).bursts == 0);
        // (Waves too small to throw anything.)
        GIANT_CHECK(run(surf, beach(0.07), render::water_breakers(0.2f, 1.0f, {0.0f, 0.0f, 0.0f}, 1.0), {12.0, 2.0, 0.0}).bursts == 0);
    }
    {
        WaterSurf surf;
        // (A bed nearly level: the waves spill. A sheer one: an edge.)
        GIANT_CHECK(run(surf, beach(0.01), b, {90.0, 2.0, 0.0}, 120, 1.0 / 60.0, 0.01).bursts == 0);
        GIANT_CHECK(run(surf, beach(0.8), b, {1.0, 2.0, 0.0}, 120, 1.0 / 60.0, 0.8).bursts == 0);
    }
    {
        WaterSurf surf;
        GIANT_CHECK(run(surf, beach(0.07), b, {2000.0, 2.0, 0.0}).bursts == 0);
        // No ground, no function, a camera nowhere.
        GIANT_CHECK(run(surf, [](double, double) { return std::optional<double>(); }, b, {12.0, 2.0, 0.0}).bursts == 0);
        GIANT_CHECK(run(surf, WaterSurf::Ground{}, b, {12.0, 2.0, 0.0}).bursts == 0);
        GIANT_CHECK(run(surf, beach(0.07), b, {std::numeric_limits<double>::quiet_NaN(), 2.0, 0.0}).bursts == 0);
    }
    {
        // A stalled frame gives no more than a frame's tries.
        WaterSurf surf;
        EffectsState fx;
        world::Scene scene;
        fx.update(scene, {12.0, 2.0, 0.0}, 5.0, [](double, double) { return std::optional<double>(0.0); });
        surf.update(fx, beach(0.07), 0.0, b, {12.0, 2.0, 0.0}, 5.0);
        GIANT_CHECK(surf.stats().tried <= WaterSurf::k_most_tries);
    }
}
