// Waterfalls throw up mist and spray at their foot (W4d), made by
// themselves from the scene's rivers, as much as the fall's power gives.
#include "../src/water_falls.h"

#include "giant_test.h"

#include <cmath>
#include <initializer_list>

using namespace giant;
using namespace giant::editor;

namespace {

// A river down x: 0 to 100 at level 50, falling `drop` over `over` metres, then on to x 200.
world::Water falling_river(float drop, double over, float width = 10.0f, float flow = 2.0f) {
    world::Water w;
    w.name = "beck";
    w.kind = world::WaterKind::river;
    w.flow = flow;
    w.path = {{0.0, 0.0, width, 50.0f},
              {100.0, 0.0, width, 50.0f},
              {100.0 + over, 0.0, width, 50.0f - drop},
              {200.0 + over, 0.0, width, 50.0f - drop - 0.5f}};
    return w;
}

const EffectsState::Ground k_flat = [](double, double) { return std::optional<double>(0.0); };

struct Born {
    u32 mist = 0;
    u32 spray = 0;
    double mist_size = 0.0; // the largest
    bool spray_on_water = true;
    bool all_near_foot = true;
};

// `frames` of `seconds` with the camera at `camera`, the particles counted.
Born run(WaterFalls& falls, std::span<const world::Water> water, const DVec3& camera, u32 frames = 30,
         double seconds = 1.0 / 30.0, u64 version = 1) {
    EffectsState fx;
    world::Scene scene;
    Born out;
    for (u32 f = 0; f < frames; ++f) {
        fx.update(scene, camera, seconds, k_flat);
        const u32 mist = fx.style_index("mist").value_or(~0u);
        const u32 spray = fx.style_index("spray").value_or(~0u);
        falls.update(fx, water, version, camera, seconds);
        for (const render::ParticleBurst& b : fx.take()) {
            if (falls.falls().empty()) continue;
            const WaterFalls::Fall& at = falls.falls()[0];
            const double dx = b.position.x - at.at.x, dz = b.position.z - at.at.z;
            if (std::fabs(dz) > 0.5 * at.width + 1e-6 || dx < -1e-6 || dx > at.width + at.drop) {
                out.all_near_foot = false;
            }
            if (b.style == mist) {
                out.mist += b.count;
                out.mist_size = std::max(out.mist_size, static_cast<double>(b.size_scale));
            } else if (b.style == spray) {
                out.spray += b.count;
                if (std::fabs(b.ground - (at.at.y - 0.02)) > 1e-6) out.spray_on_water = false;
            }
        }
    }
    return out;
}

} // namespace

GIANT_TEST("water falls: found where a river drops steeply, at its foot, with its drop, width and way") {
    const world::Water w = falling_river(20.0f, 4.0);
    const std::vector<WaterFalls::Fall> f = WaterFalls::find(std::span(&w, 1));
    GIANT_CHECK(f.size() == 1);
    if (f.size() != 1) return;
    GIANT_CHECK(f[0].top == 1 && f[0].foot == 2);
    GIANT_CHECK(std::fabs(f[0].at.x - 104.0) < 1e-9 && std::fabs(f[0].at.y - 30.0) < 1e-6);
    GIANT_CHECK(std::fabs(f[0].drop - 20.0f) < 1e-5f && f[0].width == 10.0f && f[0].flow == 2.0f);
    GIANT_CHECK(std::fabs(f[0].dir_x - 1.0f) < 1e-5f && std::fabs(f[0].dir_z) < 1e-5f);

    // A sheer fall (two points a hair apart) too.
    const world::Water sheer = falling_river(8.0f, 0.0);
    GIANT_CHECK(WaterFalls::find(std::span(&sheer, 1)).size() == 1);
    // A steep run of stretches is one fall, its drop all of theirs.
    world::Water steps = falling_river(6.0f, 4.0);
    steps.path.insert(steps.path.begin() + 3, world::RiverPoint{108.0, 0.0, 10.0f, 38.0f});
    steps.path.back().level = 37.5f;
    const std::vector<WaterFalls::Fall> s = WaterFalls::find(std::span(&steps, 1));
    GIANT_CHECK(s.size() == 1);
    if (s.size() != 1) return;
    GIANT_CHECK(s[0].foot == 3 && std::fabs(s[0].drop - 12.0f) < 1e-5f);

    // None: a gentle slope (rapids, not a fall), a drop too small, still water, a hidden river, a lake.
    const world::Water gentle = falling_river(20.0f, 100.0); // (0.2 a metre)
    const world::Water small = falling_river(1.0f, 1.0);
    world::Water still = falling_river(20.0f, 4.0, 10.0f, 0.0f);
    world::Water hidden = falling_river(20.0f, 4.0);
    hidden.visible = false;
    world::Water lake;
    lake.kind = world::WaterKind::lake;
    lake.level = 10.0f;
    lake.outline = {{0.0, 0.0}, {10.0, 0.0}, {10.0, 10.0}};
    for (const world::Water* none : std::initializer_list<const world::Water*>{&gentle, &small, &still, &hidden, &lake}) {
        GIANT_CHECK(WaterFalls::find(std::span(none, 1)).empty());
    }
}

GIANT_TEST("water falls: mist and spray off the foot, more and bigger the more power falls there") {
    const DVec3 camera{150.0, 40.0, 60.0}; // (near)
    const world::Water small = falling_river(4.0f, 2.0, 4.0f, 1.0f);
    const world::Water big = falling_river(40.0f, 8.0, 30.0f, 3.0f);
    WaterFalls a, b;
    const Born little = run(a, std::span(&small, 1), camera);
    const Born lots = run(b, std::span(&big, 1), camera);
    GIANT_CHECK(little.mist > 0 && little.spray > 0);
    GIANT_CHECK(lots.mist > little.mist * 4 && lots.spray > little.spray * 4);
    GIANT_CHECK(lots.mist_size > little.mist_size * 2.0); // (a great fall stands in a cloud of its own)
    GIANT_CHECK(lots.all_near_foot && little.all_near_foot);
    GIANT_CHECK(lots.spray_on_water && little.spray_on_water);
    // About the rate asked for: small power 4 x 1 x 4 = 16, a second of it.
    const double want = WaterFalls::k_mist_per_power * 16.0;
    GIANT_CHECK(std::fabs(static_cast<double>(little.mist) - want) <= 1.0);
    GIANT_CHECK(b.stats().falls == 1 && b.stats().near == 1);
}

GIANT_TEST("water falls: none paused or far off; fewer, bigger mist far, no spray; found again when the water changes") {
    const world::Water w = falling_river(20.0f, 4.0);
    WaterFalls falls;
    const Born paused = run(falls, std::span(&w, 1), {120.0, 40.0, 0.0}, 30, 0.0);
    GIANT_CHECK(paused.mist == 0 && paused.spray == 0 && falls.stats().falls == 1);

    WaterFalls near_f, far_f, gone_f;
    const Born near = run(near_f, std::span(&w, 1), {150.0, 40.0, 0.0}, 60);
    const Born far = run(far_f, std::span(&w, 1), {104.0, 40.0, 1500.0}, 60);
    const Born gone = run(gone_f, std::span(&w, 1), {104.0, 40.0, WaterFalls::k_reach + 10.0}, 60);
    GIANT_CHECK(far.mist > 0 && far.mist < near.mist && far.mist_size > near.mist_size);
    GIANT_CHECK(far.spray == 0 && near.spray > 0);
    GIANT_CHECK(gone.mist == 0 && gone.spray == 0 && gone_f.stats().near == 0);

    // The same water, a new version: found again (here, the fall raised).
    world::Water higher = w;
    higher.path[2].level -= 10.0f;
    higher.path[3].level -= 10.0f;
    (void)run(near_f, std::span(&higher, 1), {150.0, 40.0, 0.0}, 1, 1.0 / 30.0, 2);
    GIANT_CHECK(near_f.falls().size() == 1);
    if (near_f.falls().size() != 1) return;
    GIANT_CHECK(std::fabs(near_f.falls()[0].drop - 30.0f) < 1e-5f);
    // Same version: kept as found (the water is not looked at again).
    (void)run(near_f, std::span(&w, 1), {150.0, 40.0, 0.0}, 1, 1.0 / 30.0, 2);
    GIANT_CHECK(std::fabs(near_f.falls()[0].drop - 30.0f) < 1e-5f);
}

GIANT_TEST("water falls: the same frames give the same bursts (deterministic)") {
    const world::Water w = falling_river(20.0f, 4.0);
    WaterFalls a, b;
    const Born x = run(a, std::span(&w, 1), {150.0, 40.0, 0.0});
    const Born y = run(b, std::span(&w, 1), {150.0, 40.0, 0.0});
    GIANT_CHECK(x.mist == y.mist && x.spray == y.spray && x.mist_size == y.mist_size);
}
