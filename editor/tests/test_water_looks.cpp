// How the water that moves looks and sounds (living ground, piece 6): the
// ground stirred into it (WaterWake::mud, muddied), and where it runs white
// heard with the rivers (WaterWake::rush, hear_rush).
#include "../src/audio_state.h"
#include "../src/water_wake.h"
#include "water_surface.h"

#include "giant/world/water.h"
#include "giant_test.h"

#include <cmath>
#include <cstdio>
#include <memory>
#include <optional>

using namespace giant;
using namespace giant::editor;

namespace {

// Flat ground at 0 over 4 x 4 tiles (64 m, 1 m samples), a lake at 2 m over the west half.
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

} // namespace

GIANT_TEST("water looks: mud stirred in makes water more turbid and earth coloured, none leaves it as it is") {
    render::WaterLook clear;
    clear.turbidity = 0.1f;
    const render::WaterLook same = WaterWake::muddied(clear, 0.0f);
    GIANT_CHECK(same.turbidity == clear.turbidity && same.color.x == clear.color.x && same.waves == clear.waves);
    const render::WaterLook half = WaterWake::muddied(clear, 0.5f), all = WaterWake::muddied(clear, 1.0f);
    GIANT_CHECK(half.turbidity > 0.5f && half.turbidity < 0.6f && std::abs(all.turbidity - 1.0f) < 1.0e-6f);
    GIANT_CHECK(all.color.x > all.color.y && all.color.y > all.color.z && half.color.x > clear.color.x);
    GIANT_CHECK(all.absorption.x == clear.absorption.x && all.waves == clear.waves);
    // Out of range, or no number: as 0 to 1.
    GIANT_CHECK(std::abs(WaterWake::muddied(clear, 7.0f).turbidity - 1.0f) < 1.0e-6f &&
                WaterWake::muddied(clear, -1.0f).turbidity == clear.turbidity &&
                WaterWake::muddied(clear, std::nanf("")).turbidity == clear.turbidity);
}

GIANT_TEST("water looks: a dent struck under water throws mud up, sliding walls keep it up, and it settles "
           "once the ground rests; a new window starts clear") {
    world::Scene scene = lake_scene();
    PhysicsState physics;
    physics.set_simulating(true);
    WaterWake wake;
    WaterWake::Settings s;
    s.cells = 64;
    s.spacing = 1.0f;
    wake.set_settings(s);
    GIANT_CHECK(wake.mud() == 0.0f);
    physics.dent(scene, world::Dent{6.0, 4.0f, 0.0f}, {96.0, 0.0, 128.0});
    wake.update(scene, physics.take_dents(), {}, 0.05, true);
    GIANT_CHECK(wake.awake() && wake.mud() >= 0.45f);
    // The crater's walls slide for seconds (the surface standing as the lake: under water): all of it.
    render::WaterSimSurface surface =
        surface_of(wake, scene, [](double, double) -> std::optional<double> { return 2.0; });
    float most = 0.0f;
    for (int frame = 0; frame < 100; ++frame) {
        wake.float_on(physics.world(), &surface);
        wake.update(scene, {}, {}, 0.05, true);
        most = std::max(most, wake.mud());
    }
    GIANT_CHECK(wake.slumped() > 4.0 && most > 0.9f && most <= 1.0f);
    // At rest it settles: a tenth and less within some seconds of the last slide.
    int frames = 0;
    for (; frames < 4000 && wake.mud() > 0.1f; ++frames) {
        wake.float_on(physics.world(), &surface);
        wake.update(scene, {}, {}, 0.05, true);
    }
    std::printf("[info] water looks: mud %.2f at most, under a tenth %.0f s on (%.1f m^3 slid)\n",
                static_cast<double>(most), frames * 0.05, wake.slumped());
    GIANT_CHECK(wake.mud() <= 0.1f && frames * 0.05 < 40.0);
    // Paused (no seconds), or seconds that are no number: as it is.
    const float held = wake.mud();
    wake.update(scene, {}, {}, 0.0, true);
    wake.update(scene, {}, {}, static_cast<double>(std::nanf("")), true);
    GIANT_CHECK(wake.mud() == held);
    // Not asleep with more mud than can go unseen (the surface long still by then); once
    // settled it may. With no surface read for over a second it is not still on what it was.
    bool held_by_mud = false;
    for (int frame = 0; frame < 4000 && !wake.settled(); ++frame) {
        wake.float_on(physics.world(), &surface);
        wake.update(scene, {}, {}, 0.05, true);
        held_by_mud = held_by_mud || (wake.still_for() >= static_cast<double>(s.still_seconds) && !wake.settled());
    }
    GIANT_CHECK(held_by_mud && wake.settled() && wake.mud() < WaterWake::k_mud_asleep);
    for (int frame = 0; frame < 30; ++frame) wake.update(scene, {}, {}, 0.05, true);
    GIANT_CHECK(!wake.settled() && wake.still_for() == 0.0);
    for (int frame = 0; frame < 4000 && !wake.settled(); ++frame) {
        wake.float_on(physics.world(), &surface);
        wake.update(scene, {}, {}, 0.05, true);
    }
    GIANT_CHECK(wake.settled());
    // Asleep and struck again: a new window, half mud from the dent alone; the simulation
    // stopped: none.
    wake.leave(scene);
    GIANT_CHECK(!wake.awake() && wake.mud() == 0.0f);
    physics.dent(scene, world::Dent{3.0, 1.0f, 0.0f}, {80.0, 0.0, 100.0});
    wake.update(scene, physics.take_dents(), {}, 0.05, true);
    GIANT_CHECK(wake.awake() && wake.mud() > 0.45f && wake.mud() <= 0.5f);
    wake.update(scene, {}, {}, 0.05, false);
    GIANT_CHECK(!wake.awake() && wake.mud() == 0.0f && wake.rush().loud == 0.0f);
}

GIANT_TEST("water looks: with sliding turned off a dent's mud still settles; the frame's looks take the "
           "window's own after the scene's, or none with no mud or no room") {
    world::Scene scene = lake_scene();
    PhysicsState physics;
    physics.set_simulating(true);
    WaterWake wake;
    WaterWake::Settings s;
    s.cells = 64;
    s.spacing = 1.0f;
    s.slump = false;
    wake.set_settings(s);
    physics.dent(scene, world::Dent{6.0, 4.0f, 0.0f}, {96.0, 0.0, 128.0});
    wake.update(scene, physics.take_dents(), {}, 0.05, true);
    GIANT_CHECK(wake.mud() >= 0.45f);
    for (int frame = 0; frame < 200; ++frame) wake.update(scene, {}, {}, 0.05, true);
    GIANT_CHECK(wake.mud() < 0.01f);

    // Leaves and twigs: a river's go at its speed, a lake's lie, a sea has none.
    world::Water water = scene.water[0];
    water.litter = 0.6f;
    water.flow = 2.5f;
    water.kind = world::WaterKind::river;
    GIANT_CHECK(water_look(water).litter == 0.6f && water_look(water).flow == 2.5f);
    water.kind = world::WaterKind::lake;
    GIANT_CHECK(water_look(water).litter == 0.6f && water_look(water).flow == 0.0f);
    water.kind = world::WaterKind::sea;
    GIANT_CHECK(water_look(water).litter == 0.0f);
    // Lily pads grow on lakes alone; any water may glow.
    water.lilies = 0.4f;
    water.plankton = 0.7f;
    GIANT_CHECK(water_look(water).lilies == 0.0f && water_look(water).plankton == 0.7f);
    water.kind = world::WaterKind::lake;
    water.level = 12.0f;
    GIANT_CHECK(water_look(water).lilies == 0.4f && water_look(water).plankton == 0.7f && water_look(water).level == 12.0);

    std::vector<render::WaterLook> looks(3), out;
    looks[1].turbidity = 0.2f;
    GIANT_CHECK(!WaterWake::look_for_frame(looks, 1, 0.0f, out) && !WaterWake::look_for_frame(looks, 1, 0.01f, out));
    GIANT_CHECK(WaterWake::look_for_frame(looks, 1, 0.5f, out) && out.size() == 4);
    GIANT_CHECK(out[1].turbidity == 0.2f && std::abs(out[3].turbidity - 0.6f) < 1.0e-6f);
    // A look past the scene's: the default's, muddied.
    GIANT_CHECK(WaterWake::look_for_frame(looks, 9, 1.0f, out) && out.size() == 4 && std::abs(out[3].turbidity - 1.0f) < 1.0e-6f);
    // As many looks as there can be: none more.
    const std::vector<render::WaterLook> full(render::k_max_water_looks);
    GIANT_CHECK(!WaterWake::look_for_frame(full, 0, 1.0f, out));
    const std::vector<render::WaterLook> nearly(render::k_max_water_looks - 1);
    GIANT_CHECK(WaterWake::look_for_frame(nearly, 0, 1.0f, out) && out.size() == render::k_max_water_looks);
}

GIANT_TEST("water looks: where the window's water runs white is heard as a river is, from there, fainter "
           "the further; still water makes no sound") {
    world::Scene scene = lake_scene();
    PhysicsState physics;
    physics.set_simulating(true);
    WaterWake wake;
    WaterWake::Settings s;
    s.cells = 64;
    s.spacing = 1.0f;
    wake.set_settings(s);
    physics.dent(scene, world::Dent{6.0, 4.0f, 0.0f}, {96.0, 0.0, 128.0});
    wake.update(scene, physics.take_dents(), {}, 0.05, true);
    GIANT_CHECK(wake.awake() && wake.rush().loud == 0.0f);
    // Standing still: none.
    render::WaterSimSurface still =
        surface_of(wake, scene, [](double, double) -> std::optional<double> { return 2.0; });
    wake.float_on(physics.world(), &still);
    wake.update(scene, {}, {}, 0.05, true);
    GIANT_CHECK(wake.rush().loud == 0.0f);
    // Running 6 m/s in a patch 6 m square round (100, 130), still elsewhere.
    render::WaterSimSurface fast = still;
    usize white = 0;
    for (u32 j = 0; j < fast.down; ++j) {
        for (u32 i = 0; i < fast.across; ++i) {
            const double x = wake.origin().x + i * static_cast<double>(fast.spacing);
            const double z = wake.origin().z + j * static_cast<double>(fast.spacing);
            if (std::abs(x - 100.0) <= 3.0 && std::abs(z - 130.0) <= 3.0) {
                fast.flow_x[static_cast<usize>(j) * fast.across + i] = 6.0f;
                ++white;
            }
        }
    }
    GIANT_CHECK(white == 49);
    for (int frame = 0; frame < 15; ++frame) { // (looked at every half second)
        wake.float_on(physics.world(), &fast);
        wake.update(scene, {}, {}, 0.05, true);
    }
    // (One slow frame is not the water gone unseen: still heard.)
    wake.float_on(physics.world(), &fast);
    wake.update(scene, {}, {}, 1.5, true);
    const WaterWake::Rush rush = wake.rush();
    GIANT_CHECK(std::abs(rush.loud - 49.0f / 20.0f) < 0.01f);
    GIANT_CHECK(std::abs(rush.at.x - 100.0) < 0.01 && std::abs(rush.at.z - 130.0) < 0.01);
    // Heard: by 1 over its distance, from its side; with a river already heard, both.
    WaterHeard none;
    hear_rush(none, {110.0, 2.0, 130.0}, rush.at, rush.loud);
    GIANT_CHECK(std::abs(none.river - rush.loud / 10.0f) < 1.0e-4f && none.river_dir.x < -0.99f && none.river_spread < 0.01f);
    WaterHeard full;
    full.river = 1.5f;
    full.river_dir = {0.0f, 0.0f, 1.0f};
    full.river_spread = 0.0f;
    hear_rush(full, {110.0, 2.0, 130.0}, rush.at, rush.loud);
    GIANT_CHECK(full.river == 1.5f && full.river_dir.x < 0.0f && full.river_dir.z > 0.9f); // (no louder than rivers get)
    WaterHeard far_off;
    hear_rush(far_off, {200.0, 2.0, 130.0}, rush.at, rush.loud);
    GIANT_CHECK(far_off.river < 0.2f * none.river && far_off.river > 0.0f);
    WaterHeard close;
    hear_rush(close, {100.0, 2.5, 130.0}, rush.at, rush.loud); // (over it: 2 m at least; all round)
    GIANT_CHECK(std::abs(close.river - rush.loud / 2.0f) < 1.0e-4f && close.river_spread > 0.99f);
    WaterHeard both;
    both.river = 0.3f;
    both.river_dir = {0.0f, 0.0f, 1.0f};
    both.river_spread = 0.0f;
    hear_rush(both, {110.0, 2.0, 130.0}, rush.at, rush.loud);
    GIANT_CHECK(std::abs(both.river - (0.3f + rush.loud / 10.0f)) < 1.0e-4f && both.river_dir.x < 0.0f &&
                both.river_dir.z > 0.0f && both.river_spread > 0.1f && both.river_spread < 0.5f);
    // None, or no number: as it was.
    WaterHeard kept = both;
    hear_rush(kept, {110.0, 2.0, 130.0}, rush.at, 0.0f);
    hear_rush(kept, {110.0, 2.0, 130.0}, rush.at, std::nanf(""));
    GIANT_CHECK(kept.river == both.river && kept.river_spread == both.river_spread);
    // No surface read for a second (the water not drawn): not heard on what it was.
    for (int frame = 0; frame < 30; ++frame) wake.update(scene, {}, {}, 0.05, true);
    GIANT_CHECK(wake.rush().loud == 0.0f);
}

GIANT_TEST("water looks: a river running at its own speed in the window is the river heard already, not "
           "a rush; faster than that it is") {
    world::Scene scene = lake_scene();
    scene.water[0].kind = world::WaterKind::river;
    scene.water[0].outline.clear();
    scene.water[0].flow = 3.0f;
    scene.water[0].path = {{4.0, 128.0, 40.0f, 2.0f}, {250.0, 128.0, 40.0f, 2.0f}};
    PhysicsState physics;
    physics.set_simulating(true);
    WaterWake wake;
    WaterWake::Settings s;
    s.cells = 64;
    s.spacing = 1.0f;
    wake.set_settings(s);
    physics.dent(scene, world::Dent{4.0, 1.0f, 0.0f}, {96.0, 0.0, 128.0});
    wake.update(scene, physics.take_dents(), {}, 0.05, true);
    GIANT_CHECK(wake.awake());
    const auto level = [](double, double z) -> std::optional<double> {
        return std::abs(z - 128.0) < 20.0 ? std::optional<double>(2.0) : std::nullopt;
    };
    render::WaterSimSurface own = surface_of(wake, scene, level, 1, 3.0f);
    for (int frame = 0; frame < 15; ++frame) {
        wake.float_on(physics.world(), &own);
        wake.update(scene, {}, {}, 0.05, true);
    }
    GIANT_CHECK(wake.rush().loud == 0.0f);
    render::WaterSimSurface faster = surface_of(wake, scene, level, 1, 7.0f);
    for (int frame = 0; frame < 15; ++frame) {
        wake.float_on(physics.world(), &faster);
        wake.update(scene, {}, {}, 0.05, true);
    }
    GIANT_CHECK(wake.rush().loud > 1.0f);
}

GIANT_TEST("water looks: a river in a window a lake woke is the river heard already where it runs, "
           "corner by corner; faster than that it is a rush") {
    world::Scene scene = lake_scene();
    world::Water river;
    river.name = "river";
    river.kind = world::WaterKind::river;
    river.level = 2.0f;
    river.flow = 3.0f;
    river.path = {{160.0, 4.0, 30.0f, 2.0f}, {160.0, 250.0, 30.0f, 2.0f}};
    scene.water.push_back(river);
    PhysicsState physics;
    physics.set_simulating(true);
    WaterWake wake;
    WaterWake::Settings s;
    s.cells = 64;
    s.spacing = 1.0f;
    wake.set_settings(s);
    physics.dent(scene, world::Dent{4.0, 1.0f, 0.0f}, {120.0, 0.0, 128.0}); // (in the lake)
    wake.update(scene, physics.take_dents(), {}, 0.05, true);
    GIANT_CHECK(wake.awake());
    const auto level = [](double x, double) -> std::optional<double> {
        return x < 128.0 || x > 145.0 ? std::optional<double>(2.0) : std::nullopt;
    };
    const auto running = [&](float speed) {
        render::WaterSimSurface surface = surface_of(wake, scene, level);
        for (u32 j = 0; j < surface.down; ++j) {
            for (u32 i = 0; i < surface.across; ++i) {
                const double x = wake.origin().x + i * static_cast<double>(surface.spacing);
                if (x >= 148.0 && x <= 151.0) {
                    surface.flow_z[static_cast<usize>(j) * surface.across + i] = speed;
                }
            }
        }
        for (int frame = 0; frame < 15; ++frame) {
            wake.float_on(physics.world(), &surface);
            wake.update(scene, {}, {}, 0.05, true);
        }
        return wake.rush().loud;
    };
    GIANT_CHECK(running(4.5f) == 0.0f); // (1.5 m/s over the river's own 3: not 4.5 over a lake's none)
    GIANT_CHECK(running(7.5f) > 1.0f);
}
