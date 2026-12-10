// Water that moves where the ground is struck (src/water_wake.h): a dent
// by a lake wakes a window of it, from the water as it stood before the
// dent; dents inside it and feet standing in it change it; the scene's
// water is cut where it is drawn.
#include "../src/water_wake.h"

#include "giant/world/terrain_brush.h"
#include "giant_test.h"

#include <chrono>
#include <cmath>
#include <cstdio>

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
    const auto t0 = std::chrono::steady_clock::now();
    wake.update(scene, dents, {}, 0.1, true);
    const double ms =
        std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    GIANT_CHECK(wake.awake());
    std::printf("[info] water wake: woken in %.1f ms\n", ms);
    // (45 ms in a debug build with sanitizers; a release build is several times faster)
    GIANT_CHECK(ms < 150.0);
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

namespace {

// The window's surface as the GPU would give it for `wake` (one corner a
// cell's corner): `level_at` the water's level at a place, or none where
// it is dry (the ground less half a metre, as the renderer writes it).
template <typename LevelAt>
render::WaterSimSurface surface_of(const WaterWake& wake, const world::Scene& scene,
                                   LevelAt level_at) {
    render::WaterSimSurface s;
    const u32 n = wake.grid()->width();
    const double spacing = static_cast<double>(wake.grid()->spacing());
    s.start = wake.input().start;
    s.across = s.down = n + 1;
    s.spacing = wake.grid()->spacing();
    for (u32 j = 0; j <= n; ++j) {
        for (u32 i = 0; i <= n; ++i) {
            const double x = wake.origin().x + i * spacing, z = wake.origin().z + j * spacing;
            const std::optional<double> level = level_at(x, z);
            const double ground = scene.terrain.height_at(x, z).value_or(0.0);
            s.level.push_back(static_cast<float>(
                (level && *level > ground ? *level : ground - 0.5) - wake.origin().y));
            s.flow_x.push_back(0.0f);
            s.flow_z.push_back(0.0f);
        }
    }
    return s;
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
    still = surface_of(wake, scene, filled);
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
        GIANT_CHECK(std::abs(pool.level - 2.0f) < 0.01f);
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
