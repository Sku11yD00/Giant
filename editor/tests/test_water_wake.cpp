// Water that moves where the ground is struck (src/water_wake.h): a dent
// by a lake wakes a window of it, from the water as it stood before the
// dent; dents inside it and feet standing in it change it; the scene's
// water is cut where it is drawn.
#include "../src/water_wake.h"
#include "water_surface.h"

#include "giant/world/terrain_brush.h"
#include "giant_test.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <span>
#include <string>

using namespace giant;
using namespace giant::editor;

namespace {

// Flat ground at 0 over 4 x 4 tiles (64 m, 1 m samples), a lake at 2 m
// over the west half.
world::Scene lake_scene() {
    world::Scene scene;
    scene.terrain.set_samples(64);
    for (i32 tz = 0; tz < 4; ++tz) {
        for (i32 tx = 0; tx < 4; ++tx) {
            scene.terrain.set({tx, tz}, world::Terrain::Heights(64 * 64, 0.0f));
        }
    }
    world::Water lake;
    lake.name = "lake";
    lake.kind = world::WaterKind::lake;
    lake.level = 2.0f;
    lake.outline = {{0, 0}, {128, 0}, {128, 256}, {0, 256}};
    scene.water.push_back(lake);
    return scene;
}

PhysicsState::DentMark press(world::Scene& scene, double x, double z, double radius, float depth) {
    PhysicsState::DentMark m;
    m.dent.radius = radius;
    m.dent.depth = depth;
    m.dent.rim = 0.0f;
    m.x = x;
    m.z = z;
    std::vector<world::CellCoord> changed;
    world::apply_dent(scene.terrain, m.dent, x, z, changed);
    return m;
}

// How long it takes to wake a window by `dents` in `scene`, and in `simple` (the same water told in a few points),
// many times over each. One is judged by the other: the clock alone says how busy the machine is. (Many times in one
// stretch: Windows counts a thread's time in steps of 16 ms, and one wake there is less.)
struct Woken {
    double ms = 0.0, simple_ms = 0.0;
    // Not much longer (a step of that count allowed for).
    bool alike() const { return ms < 2.5 * simple_ms + 17.0; }
};
Woken time_waking(const world::Scene& scene, const world::Scene& simple, const std::vector<PhysicsState::DentMark>& dents) {
    const auto many = [&](const world::Scene& in) {
        const giant::test::Work t0;
        for (int k = 0; k < 12; ++k) {
            WaterWake wake;
            wake.update(in, dents, {}, 0.1, true);
        }
        return t0.ms();
    };
    Woken out;
    out.simple_ms = many(simple);
    out.ms = many(scene);
    return out;
}

} // namespace

GIANT_TEST("water wake: a dent in a lake wakes a window of it from the water before the dent") {
    world::Scene scene = lake_scene();
    WaterWake wake;
    WaterWake::Settings s;
    s.cells = 64;
    wake.set_settings(s);
    // On dry ground far from the lake: nothing.
    std::vector<PhysicsState::DentMark> dents{press(scene, 200.0, 128.0, 8.0, 3.0f)};
    wake.update(scene, dents, {}, 0.1, true);
    GIANT_CHECK(!wake.awake() && !wake.input().on && !wake.cut());
    // In it: a window round it, its cells 2 m (a quarter of the radius 8).
    dents = {press(scene, 60.0, 128.0, 8.0, 3.0f)};
    wake.update(scene, dents, {}, 0.1, true);
    GIANT_CHECK(wake.awake() && wake.wakes() == 1);
    const render::WaterSimInput& in = wake.input();
    GIANT_CHECK(in.on && in.start == 1 && in.grid == wake.grid() && in.seconds == 0.1);
    const ShallowWater& g = *wake.grid();
    GIANT_CHECK(g.width() == 64 && g.spacing() == 2.0f);
    GIANT_CHECK(wake.origin().x == -4.0 && wake.origin().z == 64.0 && wake.origin().y == 2.0);
    const auto cut = wake.cut();
    GIANT_CHECK(cut && cut->x0 == -4.0 && cut->x1 == 124.0 && cut->z1 == 192.0);
    // By the dent's middle (61, 129) the ground is lower by the dent there,
    // and the water stands as it stood before (2 m deep): it falls into the hole.
    const usize middle = g.cell(32, 32);
    GIANT_CHECK(std::fabs(g.bed()[middle] - (-2.0f + world::dent_offset(dents[0].dent, 1.0, 1.0))) <
                1e-4f);
    GIANT_CHECK(g.bed()[middle] < -4.5f);
    GIANT_CHECK(std::fabs(g.depth()[middle] - 2.0f) < 1e-4f);
    // Away from it, the lake as it is; round the edge, held at its level.
    // (Off the ground west of x = 0: no ground, dry.)
    GIANT_CHECK(std::fabs(g.depth()[g.cell(10, 32)] - 2.0f) < 1e-4f);
    GIANT_CHECK(g.depth()[g.cell(1, 32)] == 0.0f && g.bed()[g.cell(1, 32)] > 100.0f);
    GIANT_CHECK(g.hold()[g.cell(32, 0)] == 0.0f && g.hold_rate()[g.cell(32, 0)] == s.pull);
    GIANT_CHECK(!std::isfinite(g.hold()[g.cell(32, 10)]));
}

GIANT_TEST(
    "water wake: dents inside change its ground, feet stand in it, and it sleeps when stopped") {
    world::Scene scene = lake_scene();
    WaterWake wake;
    WaterWake::Settings s;
    s.cells = 64;
    wake.set_settings(s);
    std::vector<PhysicsState::DentMark> dents{press(scene, 60.0, 128.0, 4.0, 2.0f)}; // 1 m cells
    wake.update(scene, dents, {}, 0.1, true);
    GIANT_CHECK(wake.awake());
    const u64 bed = wake.input().bed_version, lift = wake.input().lift_version;
    // A dent inside: its ground sent again; one outside by the lake: counted.
    dents = {press(scene, 70.0, 120.0, 3.0, 1.0f), press(scene, 20.0, 20.0, 3.0, 1.0f)};
    wake.update(scene, dents, {}, 0.1, true);
    GIANT_CHECK(wake.input().bed_version == bed + 1 && wake.dents_outside() == 1 &&
                wake.wakes() == 1);
    const usize under = wake.grid()->cell(70 - 28, 120 - 96);
    GIANT_CHECK(wake.input().bed[under] < -2.5f);
    // A foot down in the water: a column out of it where its sole is.
    FootfallState::FootNow foot;
    foot.at = {56.0, 0.1, 132.0};
    foot.half_width = 2.0;
    foot.stretch = 2.0f;
    std::vector<FootfallState::FootNow> feet{foot};
    wake.update(scene, {}, feet, 0.1, true);
    GIANT_CHECK(wake.input().lift_version == lift + 1);
    const usize sole = wake.grid()->cell(56 - 28, 132 - 96);
    GIANT_CHECK(wake.input().lift[sole] > 2.0f); // (out of the water by half a metre)
    GIANT_CHECK(wake.input().lift[wake.grid()->cell(56 - 28 + 3, 132 - 96)] ==
                0.0f);                       // (narrower across)
    wake.update(scene, {}, feet, 0.1, true); // the same: not sent again
    GIANT_CHECK(wake.input().lift_version == lift + 1);
    feet[0].at.y = 20.0; // lifted clear
    wake.update(scene, {}, feet, 0.1, true);
    GIANT_CHECK(wake.input().lift_version == lift + 2 && wake.input().lift[sole] == 0.0f);
    // Stopped: asleep.
    wake.update(scene, {}, {}, 0.1, false);
    GIANT_CHECK(!wake.awake() && !wake.input().on);
}

GIANT_TEST("water wake: a long turned footprint's ground before it is found as it was pressed") {
    world::Scene scene = lake_scene();
    WaterWake wake;
    WaterWake::Settings s;
    s.cells = 64;
    s.spacing = 1.0f;
    wake.set_settings(s);
    PhysicsState::DentMark m;
    m.dent.radius = 4.0;
    m.dent.stretch = 2.5f;
    m.dent.yaw = 0.7f;
    m.dent.depth = 2.0f;
    m.x = 64.0;
    m.z = 128.0;
    std::vector<world::CellCoord> changed;
    world::apply_dent(scene.terrain, m.dent, m.x, m.z, changed);
    std::vector<PhysicsState::DentMark> dents{m};
    wake.update(scene, dents, {}, 0.1, true);
    GIANT_CHECK(wake.awake());
    // The water stands 2 m deep as it did before the dent, all along it
    // (cell middles between the ground's samples).
    const ShallowWater& g = *wake.grid();
    usize dented = 0;
    for (u32 j = 0; j < g.height(); ++j) {
        for (u32 i = 0; i < g.width(); ++i) {
            const usize c = g.cell(i, j);
            if (g.bed()[c] < -2.01f) {
                ++dented;
            }
            if (g.bed()[c] < 100.0f) {
                GIANT_CHECK(std::fabs(g.depth()[c] - 2.0f) < 1e-3f);
            }
        }
    }
    GIANT_CHECK(dented > 20);
}

GIANT_TEST("water wake: the foot that woke it stands in it from the first frame; its water "
           "changed, it sleeps") {
    world::Scene scene = lake_scene();
    WaterWake wake;
    WaterWake::Settings s;
    s.cells = 64;
    wake.set_settings(s);
    FootfallState::FootNow foot;
    foot.at = {60.0, 0.3, 128.0};
    foot.half_width = 2.0;
    std::vector<FootfallState::FootNow> feet{foot};
    std::vector<PhysicsState::DentMark> dents{press(scene, 60.0, 128.0, 4.0, 1.0f)};
    wake.update(scene, dents, feet, 0.1, true);
    GIANT_CHECK(wake.awake() &&
                wake.input().lift_version == 1); // (the renderer sends it as it starts)
    GIANT_CHECK(wake.input().lift[wake.grid()->cell(32, 32)] > 0.0f);
    scene.water[0].level = 3.0f;
    wake.update(scene, {}, feet, 0.1, true);
    GIANT_CHECK(!wake.awake());
}

GIANT_TEST("water wake: waking by a big round lake looks its water up in a few milliseconds") {
    world::Scene scene = lake_scene();
    scene.water[0].outline.clear();
    for (int k = 0; k < 400; ++k) { // a round lake of 400 points, 100 m across
        const double a = 6.283185307 * k / 400.0;
        scene.water[0].outline.push_back({128.0 + 50.0 * std::cos(a), 128.0 + 50.0 * std::sin(a)});
    }
    WaterWake wake; // (128 cells a side)
    std::vector<PhysicsState::DentMark> dents{press(scene, 128.0, 128.0, 4.0, 1.0f)};
    world::Scene simple = scene;
    std::erase_if(simple.water[0].outline, [k = 0](const world::WaterPoint&) mutable { return k++ % 50 != 0; });
    const Woken woken = time_waking(scene, simple, dents);
    wake.update(scene, dents, {}, 0.1, true);
    GIANT_CHECK(wake.awake());
    std::printf("[info] water wake: woken 12 times in %.1f ms, %.1f with 8 points\n", woken.ms, woken.simple_ms);
    GIANT_CHECK(woken.alike()); // (asked of every edge at every cell it takes 4 times as long, the river below 60 times)
    // The lake's middle is water, its far edge is not.
    GIANT_CHECK(wake.grid()->depth()[wake.grid()->cell(70, 64)] > 0.5f);
}

GIANT_TEST("water wake: what floats is given the window's surface as read back, only its own, and "
           "the lake "
           "again once it sleeps") {
    world::Scene scene = lake_scene();
    {
        // A pond listed before the lake (the lake is the scene's second water).
        world::Water pond;
        pond.name = "pond";
        pond.kind = world::WaterKind::lake;
        pond.level = 1.0f;
        pond.outline = {{200, 200}, {210, 200}, {210, 210}, {200, 210}};
        scene.water.insert(scene.water.begin(), pond);
    }
    const world::Scene scene_as_made = scene;
    JobSystem jobs(2);
    sim::PhysicsWorld physics(jobs);
    physics.set_water(scene.water);
    WaterWake wake;
    WaterWake::Settings s;
    s.cells = 32;
    s.spacing = 1.0f;
    wake.set_settings(s);
    render::WaterSimSurface surface; // 33 by 33 corners, emptied to 1.5 m under the lake
    surface.across = surface.down = 33;
    surface.spacing = 1.0f;
    surface.level.assign(33 * 33, -1.5f);
    surface.flow_x.assign(33 * 33, 0.5f);
    surface.flow_z.assign(33 * 33, 0.0f);
    // Asleep: nothing given.
    surface.start = 1;
    wake.float_on(physics, &surface);
    GIANT_CHECK(!physics.has_moving_water());

    std::vector<PhysicsState::DentMark> dents{press(scene, 60.0, 128.0, 4.0, 1.0f)};
    wake.update(scene, dents, {}, 0.1, true);
    GIANT_CHECK(wake.awake() && wake.input().start == 1);
    // None read yet: the lake as it is. Another window's: not taken.
    wake.float_on(physics, nullptr);
    GIANT_CHECK(!physics.has_moving_water());
    surface.start = 7;
    wake.float_on(physics, &surface);
    GIANT_CHECK(!physics.has_moving_water());
    // Its own: the surface there is the window's (levels from the lake's).
    surface.start = 1;
    wake.float_on(physics, &surface);
    GIANT_CHECK(physics.has_moving_water());
    const std::optional<world::WaterHere> in = physics.water_at(60.0, 128.0);
    GIANT_CHECK(in && std::abs(in->level - 0.5f) < 1e-4f && std::abs(in->flow_x - 0.5f) < 1e-4f);
    GIANT_CHECK(in && in->water != nullptr && in->water->name == "lake");
    const std::optional<world::WaterHere> out = physics.water_at(100.0, 128.0); // past the window
    GIANT_CHECK(out && out->level == 2.0f);
    // A corner over no ground at all (its cells' 1000 m): dry there, not water up to it.
    surface.level[16 * 33 + 16] = 999.5f; // the corner at the window's middle, (60, 128)
    wake.float_on(physics, &surface);
    GIANT_CHECK(!physics.water_at(60.0, 128.0) || physics.water_at(60.0, 128.0)->level < 0.0f);
    surface.level[16 * 33 + 16] = -1.5f;
    // No new one for a few frames: the last stays; for longer (not drawn): the lake again.
    for (int frame = 0; frame < 8; ++frame) {
        wake.float_on(physics, nullptr);
    }
    GIANT_CHECK(physics.has_moving_water());
    wake.float_on(physics, nullptr);
    GIANT_CHECK(!physics.has_moving_water());
    GIANT_CHECK(physics.water_at(60.0, 128.0)->level == 2.0f);
    wake.float_on(physics, &surface); // (read again: back)
    GIANT_CHECK(physics.has_moving_water());
    // Asleep (the simulation stopped): the lake everywhere again.
    wake.update(scene, {}, {}, 0.1, false);
    GIANT_CHECK(!wake.awake());
    wake.float_on(physics, nullptr);
    GIANT_CHECK(!physics.has_moving_water());
    GIANT_CHECK(physics.water_at(60.0, 128.0)->level == 2.0f);
    // Woken again: the first window's surface left over is not the second's.
    scene = scene_as_made;
    dents = {press(scene, 60.0, 128.0, 4.0, 1.0f)};
    wake.update(scene, dents, {}, 0.1, true);
    GIANT_CHECK(wake.awake() && wake.input().start == 2);
    wake.float_on(physics, &surface);
    GIANT_CHECK(!physics.has_moving_water());
}

GIANT_TEST("water wake: waking in a river cut into thousands of stretches (as one run dry is) finds its water "
           "as a river of two points, in a few milliseconds") {
    world::Scene scene = lake_scene();
    world::Water river;
    river.name = "river";
    river.kind = world::WaterKind::river;
    for (int k = 0; k <= 4000; ++k) { // 16 km east along z = 190 in stretches of 4 m, 12 m wide, 1 m over the ground
        river.path.push_back({-8000.0 + 4.0 * k, 190.0, 12.0f, 1.0f});
    }
    scene.water = {river};
    WaterWake wake; // (128 cells a side)
    std::vector<PhysicsState::DentMark> dents{press(scene, 128.0, 190.0, 2.0, 0.5f)};
    world::Scene simple = scene;
    simple.water[0].path = {river.path.front(), river.path.back()};
    const Woken woken = time_waking(scene, simple, dents);
    wake.update(scene, dents, {}, 0.1, true);
    GIANT_CHECK(wake.awake());
    std::printf("[info] water wake: woken 12 times in a river of 4000 stretches in %.1f ms, %.1f in one\n", woken.ms, woken.simple_ms);
    GIANT_CHECK(woken.alike());
    if (wake.awake()) {
        const ShallowWater& grid = *wake.grid();
        const double spacing = static_cast<double>(grid.spacing());
        for (u32 j = 0; j < grid.height(); j += 3) {
            for (u32 i = 0; i < grid.width(); i += 3) {
                const double x = wake.origin().x + (i + 0.5) * spacing, z = wake.origin().z + (j + 0.5) * spacing;
                const bool in_river = world::water_at(scene.water, x, z).has_value();
                const bool far = std::abs(x - 128.0) > 6.0; // (off the dent)
                if (far) GIANT_CHECK((grid.depth()[grid.cell(i, j)] > 0.5f) == in_river);
            }
        }
    }
}

namespace {

// Still for over five seconds on `surface`: settled.
void settle(WaterWake& wake, sim::PhysicsWorld& physics, const world::Scene& scene,
            render::WaterSimSurface& surface) {
    for (int frame = 0; frame < 30 && !wake.settled(); ++frame) {
        wake.float_on(physics, &surface);
        wake.update(scene, {}, {}, 0.25, true);
    }
}

} // namespace

GIANT_TEST("water wake: still for long enough it sleeps, leaving a lake where its water stands and "
           "the scene "
           "had none; stirred, it stays awake") {
    world::Scene scene = lake_scene(); // the lake at 2 m over x 0 to 128
    JobSystem jobs(2);
    sim::PhysicsWorld physics(jobs);
    physics.set_water(scene.water);
    WaterWake wake;
    WaterWake::Settings s;
    s.cells = 64;
    s.spacing = 1.0f;
    s.slump = false; // (the water's own stillness: its ground slides in the slump tests)
    wake.set_settings(s);
    // A crater just east of the lake's shore (its rim reaching the lake).
    std::vector<PhysicsState::DentMark> dents{press(scene, 134.0, 128.0, 8.0, 3.0f)};
    wake.update(scene, dents, {}, 0.1, true);
    GIANT_CHECK(wake.awake());
    // The lake as it is, and the crater filled from it to the lake's level
    // (within 7 m of its middle).
    const auto filled = [](double x, double z) -> std::optional<double> {
        const bool crater = (x - 134.0) * (x - 134.0) + (z - 128.0) * (z - 128.0) < 49.0;
        return x <= 128.0 || crater ? std::optional<double>(2.0) : std::nullopt;
    };
    render::WaterSimSurface still = surface_of(wake, scene, filled);
    render::WaterSimSurface moving = still;
    // Not settled before its time, and nothing left by asking early.
    for (int frame = 0; frame < 16; ++frame) { // 4 s
        wake.float_on(physics, &still);
        wake.update(scene, {}, {}, 0.25, true);
    }
    GIANT_CHECK(!wake.settled() && wake.still_for() > 2.0);
    GIANT_CHECK(wake.leave(scene).empty() && wake.awake());
    // A wave through it: the count starts again.
    for (float& level : moving.level) {
        level += 0.05f;
    }
    for (int frame = 0; frame < 4; ++frame) {
        wake.float_on(physics, &moving);
        wake.update(scene, {}, {}, 0.25, true);
    }
    GIANT_CHECK(wake.still_for() < 1.0);
    // A dent inside it: again.
    for (int frame = 0; frame < 12; ++frame) {
        wake.float_on(physics, &moving);
        wake.update(scene, {}, {}, 0.25, true);
    }
    GIANT_CHECK(wake.still_for() > 2.0);
    dents = {press(scene, 120.0, 110.0, 2.0, 0.5f)};
    wake.update(scene, dents, {}, 0.0, true);
    GIANT_CHECK(wake.still_for() == 0.0);
    // (Now a few centimetres over the lake's level in the crater: the lake left stands at the
    // lake's level exactly all the same.)
    const auto over = [&](double x, double z) -> std::optional<double> {
        const bool crater = (x - 134.0) * (x - 134.0) + (z - 128.0) * (z - 128.0) < 49.0;
        return crater && x > 128.0 ? std::optional<double>(2.04) : filled(x, z);
    };
    still = surface_of(wake, scene, over);
    // Still for over 5 s: settled.
    for (int frame = 0; frame < 26 && !wake.settled(); ++frame) {
        wake.float_on(physics, &still);
        wake.update(scene, {}, {}, 0.25, true);
    }
    GIANT_CHECK(wake.settled());
    const std::vector<world::Water> left = wake.leave(scene);
    GIANT_CHECK(!wake.awake() && wake.left() == 1);
    GIANT_CHECK(left.size() == 1);
    if (left.size() == 1) {
        const world::Water& pool = left[0];
        GIANT_CHECK(pool.name == "lake pool 1" && pool.kind == world::WaterKind::lake);
        GIANT_CHECK(pool.level == 2.0f);
        GIANT_CHECK(pool.waves == scene.water[0].waves && pool.flow == world::Water{}.flow);
        GIANT_CHECK(pool.color == scene.water[0].color &&
                    pool.turbidity == scene.water[0].turbidity);
        // The crater's middle is in it; the dry ground east of it, and the lake's middle, are not.
        const std::vector<world::Water> only{pool};
        GIANT_CHECK(world::water_at(only, 134.0, 128.0).has_value());
        GIANT_CHECK(world::water_at(only, 138.0, 128.0).has_value());
        GIANT_CHECK(!world::water_at(only, 150.0, 128.0).has_value());
        GIANT_CHECK(!world::water_at(only, 110.0, 128.0).has_value());
        GIANT_CHECK(!world::shore_crosses_itself(pool.outline));
    }
}

GIANT_TEST("water wake: a hole inside its lake leaves nothing (the lake covers it); with a foot "
           "standing in it "
           "it does not sleep") {
    world::Scene scene = lake_scene();
    JobSystem jobs(2);
    sim::PhysicsWorld physics(jobs);
    physics.set_water(scene.water);
    WaterWake wake;
    WaterWake::Settings s;
    s.cells = 64;
    s.spacing = 1.0f;
    wake.set_settings(s);
    std::vector<PhysicsState::DentMark> dents{press(scene, 60.0, 128.0, 6.0, 2.0f)};
    wake.update(scene, dents, {}, 0.1, true);
    const auto lake = [](double x, double) -> std::optional<double> {
        return x <= 128.0 ? std::optional<double>(2.0) : std::nullopt;
    };
    render::WaterSimSurface still = surface_of(wake, scene, lake);
    // A grown foot planted in it the whole time: awake.
    FootfallState::FootNow foot;
    foot.at = {60.0, 1.0, 128.0};
    foot.half_width = 1.0;
    const std::vector<FootfallState::FootNow> feet{foot};
    for (int frame = 0; frame < 30; ++frame) {
        wake.float_on(physics, &still);
        wake.update(scene, {}, feet, 0.25, true);
    }
    GIANT_CHECK(wake.awake() && !wake.settled());
    // Lifted out: still, settled, and nothing to leave.
    for (int frame = 0; frame < 30 && !wake.settled(); ++frame) {
        wake.float_on(physics, &still);
        wake.update(scene, {}, {}, 0.25, true);
    }
    GIANT_CHECK(wake.settled());
    GIANT_CHECK(wake.leave(scene).empty());
    GIANT_CHECK(!wake.awake() && wake.left() == 0);
}

GIANT_TEST("water wake: with no surface read for a while it does not sleep on the first one after") {
    world::Scene scene = lake_scene();
    JobSystem jobs(2);
    sim::PhysicsWorld physics(jobs);
    physics.set_water(scene.water);
    WaterWake wake;
    WaterWake::Settings s;
    s.cells = 64;
    s.spacing = 1.0f;
    s.slump = false; // (the water's own stillness: its ground slides in the slump tests)
    wake.set_settings(s);
    std::vector<PhysicsState::DentMark> dents{press(scene, 134.0, 128.0, 8.0, 3.0f)};
    wake.update(scene, dents, {}, 0.1, true);
    const auto lake = [](double x, double) -> std::optional<double> {
        return x <= 128.0 ? std::optional<double>(2.0) : std::nullopt;
    };
    render::WaterSimSurface still = surface_of(wake, scene, lake);
    for (int frame = 0; frame < 18; ++frame) { // 4.5 s still
        wake.float_on(physics, &still);
        wake.update(scene, {}, {}, 0.25, true);
    }
    GIANT_CHECK(wake.still_for() > 4.0 && !wake.settled());
    // Looked away for a minute (nothing read back), then the same surface again: what it did
    // meanwhile was not seen, so the count starts from nothing.
    for (int frame = 0; frame < 240; ++frame) {
        wake.float_on(physics, nullptr);
        wake.update(scene, {}, {}, 0.25, true);
    }
    wake.float_on(physics, &still);
    GIANT_CHECK(wake.still_for() == 0.0 && !wake.settled() && wake.awake());
    settle(wake, physics, scene, still);
    GIANT_CHECK(wake.settled());
}

GIANT_TEST("water wake: a shore's corners going wet and dry do not keep it awake") {
    world::Scene scene = lake_scene();
    JobSystem jobs(2);
    sim::PhysicsWorld physics(jobs);
    physics.set_water(scene.water);
    WaterWake wake;
    WaterWake::Settings s;
    s.cells = 64;
    s.spacing = 1.0f;
    s.slump = false; // (the water's own stillness: its ground slides in the slump tests)
    wake.set_settings(s);
    std::vector<PhysicsState::DentMark> dents{press(scene, 134.0, 128.0, 8.0, 3.0f)};
    wake.update(scene, dents, {}, 0.1, true);
    // The crater filled to 2 m; a film on the flat ground east of it comes and goes.
    const auto filled = [](double x, double z) -> std::optional<double> {
        const bool crater = (x - 134.0) * (x - 134.0) + (z - 128.0) * (z - 128.0) < 49.0;
        return x <= 128.0 || crater ? std::optional<double>(2.0) : std::nullopt;
    };
    const auto film = [&](double x, double z) -> std::optional<double> {
        return x > 150.0 && x < 152.0 ? std::optional<double>(0.01) : filled(x, z);
    };
    render::WaterSimSurface a = surface_of(wake, scene, filled);
    render::WaterSimSurface b = surface_of(wake, scene, film);
    for (int frame = 0; frame < 30 && !wake.settled(); ++frame) {
        wake.float_on(physics, (frame / 2) % 2 == 0 ? &a : &b);
        wake.update(scene, {}, {}, 0.25, true);
    }
    GIANT_CHECK(wake.settled());
}

GIANT_TEST("water wake: the biggest eight holes are left as lakes; one too small, and more than eight, "
           "are let go") {
    world::Scene scene = lake_scene();
    scene.water[0].name = "lake pool 1"; // (itself left by a wake once: its pools are "lake pool N" too)
    JobSystem jobs(2);
    sim::PhysicsWorld physics(jobs);
    physics.set_water(scene.water);
    WaterWake wake;
    WaterWake::Settings s;
    s.cells = 128;
    s.spacing = 1.0f;
    wake.set_settings(s);
    // Ten holes on the dry ground east of the lake, each wider than the last, and a tiny one.
    struct Hole {
        double x, z, radius;
    };
    std::vector<Hole> holes;
    for (int p = 0; p < 10; ++p) {
        holes.push_back({p % 2 == 0 ? 152.0 : 172.0, 72.0 + 16.0 * (p / 2), 3.0 + 0.4 * p});
        press(scene, holes.back().x, holes.back().z, holes.back().radius, 1.5f);
    }
    press(scene, 188.0, 72.0, 0.8, 1.5f);
    std::vector<PhysicsState::DentMark> dents{press(scene, 126.0, 128.0, 3.0, 1.0f)};
    wake.update(scene, dents, {}, 0.1, true);
    GIANT_CHECK(wake.awake());
    const auto level_at = [&](double x, double) -> std::optional<double> {
        if (x <= 128.0) return 2.0;
        return -0.3;
    };
    render::WaterSimSurface still = surface_of(wake, scene, level_at);
    settle(wake, physics, scene, still);
    GIANT_CHECK(wake.settled());
    const std::vector<world::Water> left = wake.leave(scene);
    GIANT_CHECK(left.size() == WaterWake::k_left_most);
    const auto pool_at = [&](double x, double z) -> const world::Water* {
        for (const world::Water& w : left) {
            if (world::water_at(std::span<const world::Water>(&w, 1), x, z)) return &w;
        }
        return nullptr;
    };
    // Of the ten, the eight widest; the narrowest two and the tiny one are let go.
    for (usize p = 0; p < holes.size(); ++p) {
        GIANT_CHECK((pool_at(holes[p].x, holes[p].z) != nullptr) == (p >= 2));
        if (const world::Water* pool = pool_at(holes[p].x, holes[p].z)) {
            GIANT_CHECK(std::abs(pool->level + 0.3f) < 0.01f);
        }
    }
    GIANT_CHECK(pool_at(188.0, 72.0) == nullptr);
    for (usize k = 0; k < left.size(); ++k) {
        GIANT_CHECK(left[k].name == "lake pool " + std::to_string(k + 2)); // ("lake pool 1" is taken)
        GIANT_CHECK(!world::shore_crosses_itself(left[k].outline));
        GIANT_CHECK(left[k].path.empty() && left[k].visible);
    }
}

GIANT_TEST("water wake: water a step apart in one hole (still running from one half to the other) is "
           "left as two lakes, each at its own level") {
    world::Scene scene = lake_scene();
    JobSystem jobs(2);
    sim::PhysicsWorld physics(jobs);
    physics.set_water(scene.water);
    WaterWake wake;
    WaterWake::Settings s;
    s.cells = 64;
    s.spacing = 1.0f;
    wake.set_settings(s);
    press(scene, 146.0, 128.0, 8.0, 3.0f);
    std::vector<PhysicsState::DentMark> dents{press(scene, 126.0, 128.0, 3.0, 1.0f)};
    wake.update(scene, dents, {}, 0.1, true);
    const auto level_at = [&](double x, double) -> std::optional<double> {
        return x <= 128.0 ? 2.0 : x < 146.0 ? -0.5 : -1.5;
    };
    render::WaterSimSurface still = surface_of(wake, scene, level_at);
    settle(wake, physics, scene, still);
    const std::vector<world::Water> left = wake.leave(scene);
    const auto pool_at = [&](double x, double z) -> const world::Water* {
        for (const world::Water& w : left) {
            if (world::water_at(std::span<const world::Water>(&w, 1), x, z)) return &w;
        }
        return nullptr;
    };
    const world::Water* west = pool_at(142.5, 128.5);
    const world::Water* east = pool_at(149.5, 128.5);
    GIANT_CHECK(west != nullptr && east != nullptr && west != east);
    if (west != nullptr && east != nullptr) {
        GIANT_CHECK(std::abs(west->level + 0.5f) < 0.01f && std::abs(east->level + 1.5f) < 0.01f);
    }
}

GIANT_TEST("water wake: on the widest window (a corner every two cells) a steep dry slope leaves no lake, "
           "and going to sleep by a big round lake is a few milliseconds") {
    // Flat ground at 0, a round lake of 400 points 100 m across at 2 m in its middle, and in the
    // west a bank falling east at 2 m a metre (x 20 to 30), dry.
    world::Scene scene;
    scene.terrain.set_samples(64);
    for (i32 tz = 0; tz < 4; ++tz) {
        for (i32 tx = 0; tx < 4; ++tx) {
            world::Terrain::Heights heights(64 * 64, 0.0f);
            for (u32 k = 0; k < 64 * 64; ++k) {
                const double x = tx * 64.0 + (k % 64);
                heights[k] = static_cast<float>(std::clamp(2.0 * (30.0 - x), 0.0, 20.0));
            }
            scene.terrain.set({tx, tz}, std::move(heights));
        }
    }
    world::Water lake;
    lake.name = "lake";
    lake.kind = world::WaterKind::lake;
    lake.level = 2.0f;
    for (int k = 0; k < 400; ++k) {
        const double a = 6.283185307 * k / 400.0;
        lake.outline.push_back({128.0 + 50.0 * std::cos(a), 128.0 + 50.0 * std::sin(a)});
    }
    scene.water.push_back(lake);
    JobSystem jobs(2);
    sim::PhysicsWorld physics(jobs);
    physics.set_water(scene.water);
    WaterWake wake;
    WaterWake::Settings s;
    s.cells = 512;
    s.spacing = 0.5f;
    s.slump = false; // (the water's own stillness: its ground slides in the slump tests)
    wake.set_settings(s);
    // A crater on the lake's east shore, filled from it.
    std::vector<PhysicsState::DentMark> dents{press(scene, 184.0, 128.0, 8.0, 3.0f)};
    wake.update(scene, dents, {}, 0.1, true);
    GIANT_CHECK(wake.awake() && wake.grid()->width() == 512);
    const auto filled = [](double x, double z) -> std::optional<double> {
        const double lx = x - 128.0, lz = z - 128.0, cx = x - 184.0;
        return lx * lx + lz * lz < 2500.0 || cx * cx + lz * lz < 49.0 ? std::optional<double>(2.0)
                                                                      : std::nullopt;
    };
    render::WaterSimSurface still = surface_of(wake, scene, filled, 2);
    GIANT_CHECK(still.across == 257);
    settle(wake, physics, scene, still);
    GIANT_CHECK(wake.settled());
    const giant::test::Work t0;
    const std::vector<world::Water> left = wake.leave(scene);
    const double ms =
        t0.ms();
    std::printf("[info] water wake: asleep, its lakes left, in %.1f ms\n", ms);
    GIANT_CHECK(ms < 100.0); // (a debug build with sanitizers; a release build is several times faster)
    // The crater's lake only: nothing on the bank.
    GIANT_CHECK(left.size() == 1);
    if (left.size() == 1) {
        GIANT_CHECK(world::water_at(left, 186.0, 128.0).has_value());
        GIANT_CHECK(!world::water_at(left, 25.0, 128.0).has_value());
        GIANT_CHECK(left[0].level == 2.0f); // (beside the lake: at its level exactly)
    }
}

GIANT_TEST("water wake: a window woken in a river running down its slope keeps the river as it was made "
           "(its depth, its speed, inside its banks), a lake's stays at rest") {
    // Ground falling 1 in 100 along + x, a channel 12 m wide and 1.5 m deep, the river 1.2 m deep
    // in it at 2 m/s.
    const auto bank = [](double x) { return 10.0 - 0.01 * x; };
    world::Scene scene;
    scene.terrain.set_samples(64);
    for (i32 tz = 0; tz < 4; ++tz) {
        for (i32 tx = 0; tx < 4; ++tx) {
            world::Terrain::Heights heights(64 * 64, 0.0f);
            for (u32 k = 0; k < 64 * 64; ++k) {
                const double x = tx * 64.0 + (k % 64), z = tz * 64.0 + (k / 64);
                heights[k] = static_cast<float>(bank(x) - (std::abs(z - 128.0) < 6.0 ? 1.5 : 0.0));
            }
            scene.terrain.set({tx, tz}, std::move(heights));
        }
    }
    world::Water river;
    river.name = "beck";
    river.kind = world::WaterKind::river;
    river.flow = 2.0f;
    river.path = {{4.0, 128.0, 12.0f, static_cast<float>(bank(4.0) - 0.3)},
                  {250.0, 128.0, 12.0f, static_cast<float>(bank(250.0) - 0.3)}};
    scene.water.push_back(river);
    WaterWake wake;
    WaterWake::Settings s;
    s.cells = 128;
    s.spacing = 1.0f;
    wake.set_settings(s);
    // A toe's dent at its edge wakes it (hardly a hole).
    std::vector<PhysicsState::DentMark> dents{press(scene, 100.0, 124.0, 1.0, 0.05f)};
    wake.update(scene, dents, {}, 0.05, true);
    GIANT_CHECK(wake.awake());
    if (!wake.awake()) {
        return;
    }
    // As rough as keeps it at 2 m/s down 1 in 100: n = 1.2^(2/3) x 0.1 / 2.
    const float rough = wake.grid()->settings().roughness;
    GIANT_CHECK(std::abs(rough - 0.0565f) < 0.006f);
    ShallowWater solver(*wake.grid());
    const u32 n = solver.width(), mid = n / 2;
    GIANT_CHECK(solver.hold_speed_x()[static_cast<usize>(mid) * (n + 1)] > 1.5f); // (in at the edge)
    for (int step = 0; step < 30 * 40; ++step) {
        solver.step(0.025f);
    }
    float shallowest = 1.0e9f, deepest = 0.0f, slowest = 1.0e9f, fastest = 0.0f, over = 0.0f;
    for (u32 i = 0; i < n; ++i) {
        const usize c = solver.cell(i, mid + 3); // (z 127.5: the channel's middle; the window is round z 124)
        shallowest = std::min(shallowest, solver.depth()[c]);
        deepest = std::max(deepest, solver.depth()[c]);
        slowest = std::min(slowest, solver.velocity_x(c));
        fastest = std::max(fastest, solver.velocity_x(c));
        for (u32 j = 0; j < n; ++j) {
            // (Cells' middles at z 60.5 + j: the channel is z 122 to 134.)
            if (j < mid - 2 || j > mid + 9) {
                over = std::max(over, solver.depth()[solver.cell(i, j)]);
            }
        }
    }
    std::printf("[info] water wake: river in its window after 30 s: depth %.2f to %.2f m, speed %.2f to %.2f m/s, "
                "n %.4f\n",
                static_cast<double>(shallowest), static_cast<double>(deepest), static_cast<double>(slowest),
                static_cast<double>(fastest), static_cast<double>(rough));
    GIANT_CHECK(shallowest > 1.1f && deepest < 1.3f && slowest > 1.75f && fastest < 2.25f);
    GIANT_CHECK(over == 0.0f); // (the banks stay dry)

    // A hole struck in it, its water gone still a hand higher over the hole than the river as
    // made (the river heaping up over it as it runs): no pool is left lying on the river. Dammed
    // well over it, one is.
    for (const double over_it : {0.2, 0.9}) {
        world::Scene struck = scene;
        JobSystem jobs(2);
        sim::PhysicsWorld world_physics(jobs);
        world_physics.set_water(struck.water);
        WaterWake holed;
        WaterWake::Settings quick = s;
        quick.slump = false;
        holed.set_settings(quick);
        std::vector<PhysicsState::DentMark> hole{press(struck, 100.0, 128.0, 4.0, 2.0f)};
        holed.update(struck, hole, {}, 0.05, true);
        GIANT_CHECK(holed.awake());
        render::WaterSimSurface heaped = surface_of(holed, struck, [&](double x, double z) -> std::optional<double> {
            if (std::abs(z - 128.0) > 6.5) return std::nullopt;
            return bank(x) - 0.3 + (x > 81.0 && x < 106.0 ? over_it : 0.0);
        });
        for (int frame = 0; frame < 200 && !holed.settled(); ++frame) {
            holed.float_on(world_physics, &heaped);
            holed.update(struck, {}, {}, 0.25, true);
        }
        GIANT_CHECK(holed.settled());
        const usize left = holed.leave(struck).size();
        GIANT_CHECK(over_it < 0.5 ? left == 0 : left == 1);
    }

    // A slow river down steep ground (1 in 100 at 0.15 m/s) is kept too: a very rough bed.
    scene.water[0].flow = 0.15f;
    WaterWake slow;
    slow.set_settings(s);
    std::vector<PhysicsState::DentMark> again{press(scene, 100.0, 124.0, 1.0, 0.05f)};
    slow.update(scene, again, {}, 0.05, true);
    GIANT_CHECK(slow.awake() && slow.grid()->settings().roughness > 0.5f);
    if (slow.awake()) {
        ShallowWater slowly(*slow.grid());
        for (int step = 0; step < 30 * 40; ++step) {
            slowly.step(0.025f);
        }
        const usize c = slowly.cell(mid, mid + 3);
        GIANT_CHECK(std::abs(slowly.depth()[c] - 1.2f) < 0.1f && std::abs(slowly.velocity_x(c) - 0.15f) < 0.05f);
    }

    // A lake's window: nothing held runs, the bed as rough as any.
    world::Scene still = lake_scene();
    WaterWake lake;
    lake.set_settings(s);
    std::vector<PhysicsState::DentMark> in_lake{press(still, 64.0, 128.0, 2.0, 0.5f)};
    lake.update(still, in_lake, {}, 0.05, true);
    GIANT_CHECK(lake.awake() && lake.grid()->settings().roughness == ShallowWaterSettings{}.roughness);
    for (float held : lake.grid()->hold_speed_x()) GIANT_CHECK(held == 0.0f);
}
