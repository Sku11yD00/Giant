// Waterfalls throw up mist and spray at their foot (W4d), made by
// themselves from the scene's rivers, as much as the fall's power gives.
#include "../src/water_falls.h"
#include "../src/water_meshes.h"

#include "giant_test.h"

#include <cmath>
#include <initializer_list>
#include <limits>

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
    u32 splash = 0;
    double splash_size = 0.0; // the largest
    bool splash_on_water = true;
    double mist_size = 0.0; // the largest
    bool spray_on_water = true;
    bool all_near_foot = true;
    double mist_out = 0.0;  // the furthest mist was born past the fall's side, of the most it may be
    double mist_back = 0.0; // metres: the furthest behind where it lands
};

// `frames` of `seconds` with the camera at `camera`, the particles counted.
Born run(WaterFalls& falls, std::span<const world::Water> water, const DVec3& camera, u32 frames = 30,
         double seconds = 1.0 / 30.0, u64 version = 1, WaterFalls::RiverFlow running = {}) {
    EffectsState fx;
    world::Scene scene;
    Born out;
    for (u32 f = 0; f < frames; ++f) {
        fx.update(scene, camera, seconds, k_flat);
        const u32 mist = fx.style_index("mist").value_or(~0u);
        const u32 spray = fx.style_index("spray").value_or(~0u);
        const u32 splash = fx.style_index("splash").value_or(~0u);
        falls.update(fx, water, version, camera, seconds, running);
        for (const render::ParticleBurst& b : fx.take()) {
            if (falls.falls().empty()) continue;
            const WaterFalls::Fall& at = falls.falls()[0];
            const double dx = b.position.x - at.at.x, dz = b.position.z - at.at.z;
            // (Mist alone is born out past the fall's sides, three quarters of its puff's size, and back over
            // its foot as far as its sheet was thrown, no further.)
            const double wide = b.style == mist ? WaterFalls::k_mist_wide * static_cast<double>(b.size_scale) : 0.0;
            const double back = std::min(wide, static_cast<double>(at.thrown));
            if (b.style == mist) {
                out.mist_out = std::max(out.mist_out, (std::fabs(dz) - 0.5 * at.width) / std::max(wide, 1e-9));
                out.mist_back = std::max(out.mist_back, -dx);
            }
            if (std::fabs(dz) > 0.5 * at.width + wide + 1e-6 || dx < -back - 1e-6 || dx > at.width + at.drop || b.position.y < at.at.y - 1e-9 ||
                b.position.y > at.at.y + 0.1 + WaterFalls::k_mist_climb * at.drop + 0.3 * WaterFalls::k_mist_size_most + 1e-6) {
                out.all_near_foot = false;
            }
            if (b.style == mist) {
                out.mist += b.count;
                out.mist_size = std::max(out.mist_size, static_cast<double>(b.size_scale));
            } else if (b.style == spray) {
                out.spray += b.count;
                if (std::fabs(b.ground - at.land) > 1e-9) out.spray_on_water = false;
            } else if (b.style == splash) {
                out.splash += b.count;
                out.splash_size = std::max(out.splash_size, static_cast<double>(b.size_scale));
                if (std::fabs(b.ground - (at.at.y - 0.02)) > 1e-9 || b.position.y - b.spread < at.at.y - 1e-9) out.splash_on_water = false;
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
    // (Where its sheet lands: thrown off the lip at 100, past the rock's foot at 104.)
    const double thrown = 100.0 + WaterMeshes::fall_lip_speed(2.0) * std::sqrt(2.0 * 20.0 / 9.81);
    // (The river below falls 5 mm a metre: it lands a hair further on and lower, on its level there.)
    GIANT_CHECK(thrown > 104.0 && f[0].at.x >= thrown && f[0].at.x < thrown + 0.01);
    GIANT_CHECK(std::fabs(f[0].at.y - (30.0 - 0.005 * (f[0].at.x - 104.0))) < 1e-3);
    GIANT_CHECK(std::fabs(f[0].drop - (50.0 - f[0].at.y)) < 1e-4 && f[0].width == 10.0f && f[0].flow == 2.0f);
    GIANT_CHECK(std::fabs(f[0].dir_x - 1.0f) < 1e-5f && std::fabs(f[0].dir_z) < 1e-5f);

    // A sheer fall (two points a hair apart) too.
    const world::Water sheer = falling_river(8.0f, 0.01);
    GIANT_CHECK(WaterFalls::find(std::span(&sheer, 1)).size() == 1);
    // A long chute (0.4 a metre) below a sheer drop: the sheer one's foot where its sheet lands on the
    // chute, the chute's own at its end.
    world::Water below = falling_river(20.0f, 0.5);
    below.path.insert(below.path.begin() + 3, world::RiverPoint{200.5, 0.0, 10.0f, -10.0f});
    below.path.back() = {300.5, 0.0, 10.0f, -10.5f};
    const std::vector<WaterFalls::Fall> two = WaterFalls::find(std::span(&below, 1));
    GIANT_CHECK(two.size() == 2);
    if (two.size() != 2) return;
    GIANT_CHECK(two[0].top == 1 && two[0].foot == 3 && two[0].at.x > 105.0 && two[0].at.x < 108.0);
    GIANT_CHECK(std::fabs(two[0].at.y - (30.0 - 0.4 * (two[0].at.x - 100.5))) < 1e-3 && std::fabs(two[0].drop - (50.0 - two[0].at.y)) < 1e-4);
    GIANT_CHECK(two[1].top == 2 && two[1].foot == 3 && std::fabs(two[1].drop - (two[0].at.y + 10.0)) < 1e-3);
    GIANT_CHECK(std::fabs(two[1].at.x - 200.5) < 1e-6 && std::fabs(two[1].at.y + 10.0) < 1e-6);
    // A cascade, then a sheer lip: one fall, down all of it (the cascade too steep to be a foot).
    world::Water lip = falling_river(20.0f, 20.0); // (slope 1)
    lip.path.insert(lip.path.begin() + 3, world::RiverPoint{120.01, 0.0, 10.0f, 29.5f});
    lip.path.back() = {220.01, 0.0, 10.0f, 29.0f};
    const std::vector<WaterFalls::Fall> cascade = WaterFalls::find(std::span(&lip, 1));
    GIANT_CHECK(cascade.size() == 1 && cascade[0].top == 1 && cascade[0].foot == 3 && std::fabs(cascade[0].drop - 20.5f) < 0.01f);
    // A fall, a chute, a steeper fall, all one run of rock: where the water comes down off the first
    // on to the chute (if it drops enough before), and at the end.
    world::Water three;
    three.name = "steps";
    three.kind = world::WaterKind::river;
    three.path = {{0.0, 0.0, 10.0f, 50.0f},
                  {10.0, 0.0, 10.0f, 50.0f},
                  {13.0, 0.0, 10.0f, 47.0f},  // slope 1: 3 m
                  {23.0, 0.0, 10.0f, 43.0f},  // 0.4: 4 m
                  {25.0, 0.0, 10.0f, 39.0f},  // 2: 4 m
                  {125.0, 0.0, 10.0f, 38.5f}};
    const std::vector<WaterFalls::Fall> t = WaterFalls::find(std::span(&three, 1));
    GIANT_CHECK(!t.empty() && t.size() <= 2 && t.back().foot == 4);
    double all = 0.0;
    for (const WaterFalls::Fall& part : t) all += static_cast<double>(part.drop);
    GIANT_CHECK(std::fabs(all - (50.0 - t.back().at.y)) < 1e-3 && t.back().at.y <= 39.0 && t.back().at.y > 38.9);
    // Its spray lands on the lowest water a little downstream.
    // (20 m on from where it lands, down the chute falling 40 in 100: 8 m lower.)
    GIANT_CHECK(std::fabs(two[0].land - (two[0].at.y - 8.0 - 0.02)) < 1e-6);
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

GIANT_TEST("water falls: mist, spray and splash off the foot; spray and splash by its power, mist as thick as its foot is big") {
    const DVec3 camera{150.0, 40.0, 60.0}; // (near)
    const world::Water small = falling_river(4.0f, 2.0, 4.0f, 1.0f);
    const world::Water big = falling_river(40.0f, 8.0, 30.0f, 3.0f);
    WaterFalls a, b;
    const Born little = run(a, std::span(&small, 1), camera, 90);
    const Born lots = run(b, std::span(&big, 1), camera, 90);
    GIANT_CHECK(little.mist > 0 && little.spray > 0);
    GIANT_CHECK(lots.mist > little.mist && lots.spray > little.spray * 4);
    GIANT_CHECK(lots.mist_size > little.mist_size * 2.0); // (a great fall stands in a cloud of its own)
    GIANT_CHECK(lots.all_near_foot && little.all_near_foot);
    // The cloud is wider than the fall: mist born well out past its sides; behind its landing only as far as
    // it was thrown.
    GIANT_CHECK(lots.mist_out > 0.6 && lots.mist_out <= 1.0 + 1e-9 && little.mist_out > 0.2);
    GIANT_CHECK(b.falls()[0].thrown > 0.0f && lots.mist_back > 0.0 && lots.mist_back <= static_cast<double>(b.falls()[0].thrown) + 1e-6);
    GIANT_CHECK(lots.spray_on_water && little.spray_on_water);
    // White billows churned up all along the foot, by its power, bigger under a great fall.
    GIANT_CHECK(little.splash > 0 && lots.splash > little.splash * 4);
    GIANT_CHECK(lots.splash_size > little.splash_size * 1.5 && lots.splash_on_water && little.splash_on_water);
    GIANT_CHECK(b.stats().falls == 1 && b.stats().near == 1);

    // Ten times the flow over the same foot: ten times the spray (to its most), the same mist
    // (as thick as the foot holds: the overdraw standing in it bounded).
    const world::Water slow = falling_river(40.0f, 8.0, 30.0f, 0.2f);
    const world::Water fast = falling_river(40.0f, 8.0, 30.0f, 2.0f);
    WaterFalls c, d;
    const Born slower = run(c, std::span(&slow, 1), camera, 90);
    const Born faster = run(d, std::span(&fast, 1), camera, 90);
    GIANT_CHECK(faster.spray > slower.spray * 2 && std::abs(static_cast<int>(faster.mist) - static_cast<int>(slower.mist)) <= 1);
    // Puffs over its cloud's ground at most k_mist_layers deep, as alive (6 s of them).
    const double size = static_cast<double>(lots.mist_size);
    // (Its width and three quarters of a puff past each side; half its width, a quarter of its drop out, back
    // over its foot as far as it was thrown, and a puff.)
    const double ground = (30.0 + 1.5 * size) * (15.0 + 10.0 + std::min(0.75 * size, static_cast<double>(b.falls()[0].thrown)) + size);
    GIANT_CHECK(static_cast<double>(lots.mist) / 3.0 * WaterFalls::k_mist_life <=
                WaterFalls::k_mist_layers * ground / (7.07 * size * size) + 1.0);

    // Off: none; twice the amount: about twice.
    WaterFalls off, twice;
    off.set_settings({false, 1.0f});
    twice.set_settings({true, 2.0f});
    const Born none = run(off, std::span(&big, 1), camera, 90);
    GIANT_CHECK(none.spray == 0 && none.splash == 0 && off.stats().falls == 1);
    const Born doubled = run(twice, std::span(&slow, 1), camera, 90);
    GIANT_CHECK(doubled.spray > slower.spray * 3 / 2 && doubled.mist >= slower.mist);
    // (Never past the most its foot holds, whatever the amount: as the check above.)
    GIANT_CHECK(static_cast<double>(doubled.mist) / 3.0 * WaterFalls::k_mist_life <=
                WaterFalls::k_mist_layers * ground / (7.07 * size * size) + 1.0);
    twice.set_settings({true, std::numeric_limits<float>::quiet_NaN()});
    GIANT_CHECK(twice.settings().amount == 1.0f);
}

GIANT_TEST("water falls: a river RiverBelow runs falls with what still comes down; its window step is none") {
    const DVec3 camera{150.0, 40.0, 60.0};
    const world::Water w = falling_river(20.0f, 4.0);
    WaterFalls all, half, dry;
    const auto at = [](double s) { return [s](usize) { return s; }; };
    const Born full = run(all, std::span(&w, 1), camera, 90, 1.0 / 30.0, 1, {"beck", at(1.0)});
    const Born halved = run(half, std::span(&w, 1), camera, 90, 1.0 / 30.0, 1, {"beck", at(0.5)});
    const Born none = run(dry, std::span(&w, 1), camera, 90, 1.0 / 30.0, 1, {"beck", at(0.0)});
    GIANT_CHECK(full.spray > 0 && halved.spray < full.spray * 3 / 4 && halved.spray > full.spray / 4);
    GIANT_CHECK(none.spray == 0 && none.mist == 0);
    // Another river running: this one at its full flow.
    WaterFalls other;
    GIANT_CHECK(run(other, std::span(&w, 1), camera, 90, 1.0 / 30.0, 1, {"other", at(0.0)}).spray == full.spray);
    // Its share is the one at the fall's foot: a fall above the window (dry only below) at its full flow.
    WaterFalls above;
    const auto below_only = [](usize point) { return point >= 3 ? 0.0 : 1.0; }; // (the foot is point 2)
    GIANT_CHECK(run(above, std::span(&w, 1), camera, 90, 1.0 / 30.0, 1, {"beck", below_only}).spray == full.spray);
    // The step RiverBelow puts in at the window's side (a centimetre long): no fall while it runs.
    const world::Water step = falling_river(3.0f, 0.01);
    WaterFalls stepped, plain;
    GIANT_CHECK(run(stepped, std::span(&step, 1), camera, 30, 1.0 / 30.0, 1, {"beck", at(1.0)}).spray == 0);
    GIANT_CHECK(run(plain, std::span(&step, 1), camera, 30).spray > 0);
}

GIANT_TEST("water falls: none paused or far off; fewer, bigger mist far, no spray; found again when the water changes") {
    const world::Water w = falling_river(20.0f, 4.0);
    WaterFalls falls;
    const Born paused = run(falls, std::span(&w, 1), {120.0, 40.0, 0.0}, 30, 0.0);
    GIANT_CHECK(paused.mist == 0 && paused.spray == 0 && falls.stats().falls == 1);

    WaterFalls near_f, far_f, gone_f;
    const Born near = run(near_f, std::span(&w, 1), {150.0, 40.0, 0.0}, 600);
    const Born far = run(far_f, std::span(&w, 1), {104.0, 40.0, 1500.0}, 600);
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
    GIANT_CHECK(std::fabs(near_f.falls()[0].drop - 30.0f) < 0.05f);
    // Same version: kept as found (the water is not looked at again).
    (void)run(near_f, std::span(&w, 1), {150.0, 40.0, 0.0}, 1, 1.0 / 30.0, 2);
    GIANT_CHECK(std::fabs(near_f.falls()[0].drop - 30.0f) < 0.05f);
}

GIANT_TEST("water falls: the same frames give the same bursts (deterministic)") {
    const world::Water w = falling_river(20.0f, 4.0);
    WaterFalls a, b;
    const Born x = run(a, std::span(&w, 1), {150.0, 40.0, 0.0});
    const Born y = run(b, std::span(&w, 1), {150.0, 40.0, 0.0});
    GIANT_CHECK(x.mist == y.mist && x.spray == y.spray && x.mist_size == y.mist_size);
}

GIANT_TEST("water falls: their own share of the particle budget, apart from the weather's") {
    EffectsState fx;
    world::Scene scene;
    fx.update(scene, {}, 0.1, k_flat);
    render::ParticleBurst b;
    b.count = fx.water_births_per_frame;
    GIANT_CHECK(fx.add_burst("mist", b, EffectsState::Share::water));
    GIANT_CHECK(!fx.add_burst("mist", b, EffectsState::Share::water)); // (its own spent)
    b.count = fx.weather_births_per_frame;
    GIANT_CHECK(fx.add_burst("leaves", b)); // (the weather's untouched)
    GIANT_CHECK(fx.stats().water == fx.water_births_per_frame && fx.stats().water_cut == fx.water_births_per_frame);
    GIANT_CHECK(fx.stats().weather == fx.weather_births_per_frame && fx.stats().weather_cut == 0);
    (void)fx.take();
    fx.update(scene, {}, 0.1, k_flat); // (a new frame: its own again)
    b.count = fx.water_births_per_frame;
    GIANT_CHECK(fx.add_burst("mist", b, EffectsState::Share::water));
    // Landing ones within its own landing share.
    b.count = fx.water_grounded_per_frame + 1;
    b.ground = 0.0;
    fx.water_births_per_frame = 1u << 20;
    GIANT_CHECK(!fx.add_burst("spray", b, EffectsState::Share::water));
}
