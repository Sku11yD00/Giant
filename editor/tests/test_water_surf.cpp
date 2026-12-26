// A sea's breakers throw up spray where their lips land: on the band of
// depths a lip lands in, where a crest stands now, thrown toward the shore.
#include "../src/water_surf.h"

#include "giant_test.h"

#include <cmath>
#include <cstdio>
#include <limits>

using namespace giant;
using namespace giant::editor;

namespace {

// A beach falling east: the ground `slope` a metre lower each metre of x, at the sea's level (0) at x 0.
WaterSurf::Ground beach(double slope) {
    return [slope](double x, double) { return std::optional<double>(-slope * x); };
}
// The same turned a quarter: falling south (z), the shore to the north.
WaterSurf::Ground beach_south(double slope) {
    return [slope](double, double z) { return std::optional<double>(-slope * z); };
}

struct Born {
    u32 particles = 0;
    u32 bursts = 0;
    u32 across = 0; // (of them, thrown more along x than z by twice)
    bool in_band = true;
    bool on_crest = true;
    bool shoreward = true;
    bool over_water = true;
    double x_min = 1e9, x_max = -1e9;
};

Born run(WaterSurf& surf, const WaterSurf::Ground& ground, const render::WaterBreakers& b, const DVec3& camera,
         u32 frames = 120, double seconds = 1.0 / 60.0, double slope = 0.07, bool south = false) {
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
            if (std::fabs(p.direction.x) > 2.0f * std::fabs(p.direction.z)) ++out.across;
            if (p.count != 6 && p.count != 12) out.in_band = false;
            // (Born where the lip lands: on from the crest by its lean and throw. The crest is that far back.)
            const double wavelength = b.spacing / slope;
            const double stands = std::min(static_cast<double>(b.height), WaterSurf::k_steepest * wavelength);
            const double on = WaterSurf::k_lean * wavelength + WaterSurf::k_throw * stands;
            const double along = south ? p.position.z : p.position.x;
            const double across_way = south ? p.direction.x : p.direction.z;
            const double shore_way = south ? p.direction.z : p.direction.x;
            const double water = slope * (along + on);
            if (water <= b.lands * b.depth || water >= (b.lands + WaterSurf::k_band) * b.depth) out.in_band = false;
            const double cycles = water / b.spacing + b.cycles;
            double a = cycles - std::floor(cycles);
            if (a > 0.5) a -= 1.0;
            if (std::fabs(a) >= WaterSurf::k_crest) out.on_crest = false;
            // (The shore is where the ground rises, x or z falling: thrown up and toward it.)
            if (!(shore_way < 0.0) || !(p.direction.y > 0.5f) || std::fabs(across_way) > 1e-4) out.shoreward = false;
            if (p.position.y - static_cast<double>(p.spread) < -1e-6 || p.ground > 0.0 || slope * along <= 0.0) out.over_water = false;
            if (p.size_scale > 1.0f) out.over_water = false;
            out.x_min = std::min(out.x_min, along);
            out.x_max = std::max(out.x_max, along);
        }
    }
    return out;
}

render::WaterBreakers breakers_at(double seconds) { return render::water_breakers(1.0f, 1.0f, {9.0f, 0.0f, 0.0f}, seconds); }

} // namespace

GIANT_TEST("water surf: the breakers' numbers follow the sea's waves, its surf and the wind") {
    const render::WaterBreakers full = breakers_at(0.0);
    // (water.slang's k_break_depth 1.5, k_breaker_height 0.7, k_surf_spacing 0.8, k_lip_to 0.55, k_surf_period 6.)
    GIANT_CHECK(std::fabs(full.depth - 1.5f) < 1e-5f && std::fabs(full.height - 1.05f) < 1e-5f && full.spacing == 0.8f && full.lands == 0.55f);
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
    GIANT_CHECK(born.bursts > 20 && born.particles >= born.bursts * 6 && born.particles <= born.bursts * 12);
    GIANT_CHECK(born.in_band && born.on_crest && born.shoreward && born.over_water);
    GIANT_CHECK(surf.stats().tried > 0 && surf.stats().tried <= WaterSurf::k_most_tries);
    GIANT_CHECK(surf.stats().given == born.bursts);
    // The same again from the start: deterministic.
    WaterSurf again;
    const Born twin = run(again, beach(0.07), b, {12.0, 2.0, 0.0});
    GIANT_CHECK(twin.bursts == born.bursts && twin.x_min == born.x_min && twin.x_max == born.x_max);
    // A beach facing the other way round the compass: the same, toward its own shore.
    WaterSurf turned;
    const Born south = run(turned, beach_south(0.07), b, {0.0, 2.0, 12.0}, 120, 1.0 / 60.0, 0.07, true);
    GIANT_CHECK(south.bursts > 20 && south.in_band && south.on_crest && south.shoreward && south.over_water);
    // The same shelving bed as the side of a channel 20 m wide, its other side as high: no wave comes in over
    // that, no spray. A wide one's (its far side past the reach) and a bar lower than the breakers: as the beach.
    const auto channel = [](double wide, double far_top) {
        return [wide, far_top](double x, double) { return std::optional<double>(x < wide ? -0.07 * x : std::min(-0.07 * wide + (x - wide) * 0.3, far_top)); };
    };
    WaterSurf narrow, broad, bar;
    GIANT_CHECK(run(narrow, channel(25.0, 0.0), b, {12.0, 2.0, 0.0}).bursts == 0);
    GIANT_CHECK(run(broad, channel(70.0, 0.0), b, {12.0, 2.0, 0.0}).bursts == born.bursts);
    GIANT_CHECK(run(bar, channel(25.0, -1.4), b, {12.0, 2.0, 0.0}).bursts == born.bursts);
    // Level shallows with a channel through them, their brim included: none along it; and a lone rock 20 m out, 6 m
    // across, holds nothing back.
    const WaterSurf::Ground shallows = [](double x, double) {
        return std::optional<double>(x < 9.0 ? -0.9 : x < 14.0 ? -0.9 - 0.2 * (x - 9.0) : x < 34.0 ? -1.9 : x < 39.0 ? -1.9 + 0.2 * (x - 34.0) : -0.9);
    };
    const WaterSurf::Ground rock = [](double x, double) { return std::optional<double>(x > 29.0 && x < 35.0 ? 1.0 : -0.07 * x); };
    WaterSurf brim, lone;
    GIANT_CHECK(run(brim, shallows, b, {12.0, 2.0, 0.0}).bursts == 0);
    GIANT_CHECK(run(lone, rock, b, {12.0, 2.0, 0.0}).bursts == born.bursts);
    // A river's channel run out through a beach that rises north (the ground falls to its middle from both sides, its
    // far side lower than the breakers, so nothing there holds the sea back): none along its side, which rises east.
    const WaterSurf::Ground cut = [](double x, double z) {
        const double side = x < 4.0 ? -0.9 : x < 9.0 ? -0.9 - 0.2 * (x - 4.0) : x < 25.0 ? -1.9 : std::min(-1.9 + 0.2 * (x - 25.0), -1.4);
        return std::optional<double>(side + 0.05 * (z - 2.0));
    };
    const WaterSurf::Ground one_side = [](double x, double z) {
        return std::optional<double>((x < 4.0 ? -0.9 : std::max(-0.9 - 0.2 * (x - 4.0), -6.0)) + 0.05 * (z - 2.0));
    };
    WaterSurf mouth, open_side;
    const u32 up_the_side = run(mouth, cut, b, {7.0, 2.0, 0.0}, 1200).across, on_a_shelf = run(open_side, one_side, b, {7.0, 2.0, 0.0}, 1200).across;
    std::printf("    spray: %u bursts along a shelf's edge, %u with a channel's far side past it\n", on_a_shelf, up_the_side);
    GIANT_CHECK(on_a_shelf > 20 && up_the_side * 2 < on_a_shelf);
    // Nor where what is known of the ground ends close by, on any one side.
    for (const double ends : {30.0, 45.0})
        for (int side = 0; side < 4; ++side) {
            const WaterSurf::Ground edge = [&, ends, side](double x, double z) {
                const double out = side == 0 ? x : side == 1 ? -x : side == 2 ? z : -z;
                return out < ends ? cut(x, z) : std::nullopt;
            };
            WaterSurf by_edge;
            GIANT_CHECK(run(by_edge, edge, b, {7.0, 2.0, 0.0}, 1200).across * 2 < on_a_shelf);
        }
    // Every straight beach keeps its own whichever way of the compass it faces, however steep; so do islands and coves.
    // (Spray leaves about as often: the points tried differ with the way it faces.)
    for (const double rises : {0.1, 0.2, 0.3}) {
        u32 least = ~0u, most = 0;
        for (double deg = 0.0; deg <= 90.0; deg += 5.0) {
            const double cx = std::cos(deg * 0.017453292519943295), cz = std::sin(deg * 0.017453292519943295);
            const WaterSurf::Ground plane = [=](double x, double z) { return std::optional<double>(-rises * (x * cx + z * cz)); };
            WaterSurf facing;
            const u32 got = run(facing, plane, b, {4.0 * cx, 2.0, 4.0 * cz}, 480).bursts;
            least = std::min(least, got);
            most = std::max(most, got);
        }
        std::printf("    spray: %u to %u bursts on a beach of %.1f, by the way it faces\n", least, most, rises);
        GIANT_CHECK(least > 10 && least * 2 > most);
    }
    for (const double round : {40.0, -40.0}) { // (an island's radius; a cove's)
        const auto ground_at = [round](double off) { return [round, off](double x, double z) {
            const double out = std::hypot(x + (round > 0.0 ? off : -off), z) - std::fabs(round);
            return std::optional<double>(-0.2 * (round > 0.0 ? out : -out));
        }; };
        WaterSurf curved;
        const u32 got = run(curved, ground_at(40.0), b, {4.0, 2.0, 0.0}).bursts;
        std::printf("    spray: %u bursts %s\n", got, round > 0.0 ? "about an island" : "in a cove");
        GIANT_CHECK(got > 10);
    }
    // But a beach beside a cliff, or with a tall rock 24 m along it, keeps its own.
    const WaterSurf::Ground cliff = [](double x, double z) { return std::optional<double>(z > 20.0 ? 15.0 : -0.07 * x); };
    const WaterSurf::Ground stack = [](double x, double z) { return std::optional<double>(z > 20.0 && z < 28.0 ? 8.0 : -0.07 * x); };
    const auto near_it = [](double x, double z) { return std::fabs(z) < 19.0 ? std::optional<double>(-0.07 * x) : std::nullopt; };
    WaterSurf beside, by_rock, alone;
    const u32 kept = run(beside, cliff, b, {12.0, 2.0, 0.0}).bursts, rock_kept = run(by_rock, stack, b, {12.0, 2.0, 0.0}).bursts;
    const u32 without = run(alone, near_it, b, {12.0, 2.0, 0.0}).bursts;
    std::printf("    spray: %u bursts beside a cliff, %u by a rock, %u on the beach short of it\n", kept, rock_kept, without);
    GIANT_CHECK(kept >= without && rock_kept >= without && without > 10);
    // As much a second whatever the frame rate (two seconds at 30 and at 120 frames a second).
    WaterSurf slow, fast;
    const Born at30 = run(slow, beach(0.07), b, {12.0, 2.0, 0.0}, 60, 1.0 / 30.0);
    const Born at120 = run(fast, beach(0.07), b, {12.0, 2.0, 0.0}, 240, 1.0 / 120.0);
    GIANT_CHECK(at30.bursts == born.bursts && at120.bursts == born.bursts);
    // None where the sea's mesh is too coarse to carry a lip: from 50 m out at sea (still within reach).
    WaterSurf far;
    GIANT_CHECK(run(far, beach(0.07), b, {70.0, 2.0, 0.0}).bursts == 0);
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
