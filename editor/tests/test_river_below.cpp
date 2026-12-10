// The river below a hole that takes its water (src/river_below.h): the
// window's outflow is measured at its side, the river beyond runs dry and
// fills again with it, and the scene's river is the saved one whenever it
// is saved, edited or stopped.
#include "../src/river_below.h"
#include "water_surface.h"

#include "giant/world/terrain_brush.h"
#include "giant/world/water.h"
#include "giant_test.h"

#include <cmath>

using namespace giant;
using namespace giant::editor;

namespace {

// Ground falling east a centimetre a metre over 4 x 4 tiles (256 m), a
// channel 12 m wide and 1 m deep along z = 128, and a river down it, full
// to its banks, 1.5 m/s.
double bank(double x) { return 10.0 - 0.01 * x; }
world::Scene river_scene() {
    world::Scene scene;
    scene.terrain.set_samples(64);
    for (i32 tz = 0; tz < 4; ++tz) {
        for (i32 tx = 0; tx < 4; ++tx) {
            world::Terrain::Heights heights(64 * 64, 0.0f);
            for (u32 k = 0; k < 64 * 64; ++k) {
                const double x = tx * 64.0 + (k % 64), z = tz * 64.0 + (k / 64);
                heights[k] = static_cast<float>(bank(x) - (std::abs(z - 128.0) < 6.0 ? 1.0 : 0.0));
            }
            scene.terrain.set({tx, tz}, std::move(heights));
        }
    }
    world::Water lake; // (a body before it: the river is not the first)
    lake.name = "tarn";
    lake.level = 20.0f;
    lake.outline = {{0, 0}, {4, 0}, {4, 4}, {0, 4}};
    scene.water.push_back(lake);
    world::Water river;
    river.name = "beck";
    river.kind = world::WaterKind::river;
    river.flow = 1.5f;
    river.path = {{4.0, 128.0, 12.0f, static_cast<float>(bank(4.0))},
                  {250.0, 128.0, 12.0f, static_cast<float>(bank(250.0))}};
    scene.water.push_back(river);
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

// The river as saved standing in the window, flowing east at `flow`.
render::WaterSimSurface flowing(const WaterWake& wake, const world::Scene& scene, float flow) {
    return surface_of(
        wake, scene,
        [](double x, double z) -> std::optional<double> {
            return std::abs(z - 128.0) < 6.0 ? std::optional<double>(bank(x)) : std::nullopt;
        },
        1, flow);
}

struct Stage {
    world::Scene scene = river_scene();
    PhysicsState physics;
    WaterWake wake;
    RiverBelow below;
    Stage() {
        physics.set_simulating(true);
        WaterWake::Settings s;
        s.cells = 64;
        s.spacing = 1.0f;
        s.still_seconds = 600.0f; // (not asleep in these)
        wake.set_settings(s);
        // A footprint in the river at x = 100: the window is x 68 to 132.
        std::vector<PhysicsState::DentMark> dents{press(scene, 100.0, 128.0, 4.0, 1.0f)};
        wake.update(scene, dents, {}, 0.1, true);
    }
    void frames(int count, render::WaterSimSurface& surface, double seconds = 0.05) {
        for (int k = 0; k < count; ++k) {
            wake.float_on(physics.world(), &surface);
            wake.update(scene, {}, {}, seconds, true);
            below.update(scene, physics, wake, seconds, true);
        }
    }
    const world::Water& river() const { return scene.water[1]; }
    // The river's surface over its bed at x (under 0: dry).
    double depth_at(double x) const {
        const auto here = world::water_at(std::span<const world::Water>(&scene.water[1], 1), x, 128.0);
        return here ? static_cast<double>(here->level) - (bank(x) - 1.0) : -1.0;
    }
};

} // namespace

GIANT_TEST("water wake: where its river leaves the window its flow out is measured against what it was as woken, "
           "and the cells held there are lowered with the river beyond") {
    Stage st;
    GIANT_CHECK(st.wake.awake() && st.wake.body() == 1);
    const WaterWake::Outflow* out = st.wake.outflow();
    GIANT_CHECK(out != nullptr);
    if (out == nullptr) return;
    GIANT_CHECK(std::abs(out->x - 132.0) < 1e-6 && std::abs(out->z - 128.0) < 1e-6 && out->running == 1.0);
    render::WaterSimSurface full = flowing(st.wake, st.scene, 1.5f);
    render::WaterSimSurface most = flowing(st.wake, st.scene, 1.05f);  // 70 %: all of it
    render::WaterSimSurface some = flowing(st.wake, st.scene, 0.525f); // 35 %: half way from 10 to 60 %
    render::WaterSimSurface none = flowing(st.wake, st.scene, 0.0f);
    render::WaterSimSurface back = flowing(st.wake, st.scene, -1.5f); // drawn back in
    const auto read = [&](render::WaterSimSurface& s) {
        for (int k = 0; k < 3; ++k) { // (over half a second: a new look)
            st.wake.float_on(st.physics.world(), &s);
            st.wake.update(st.scene, {}, {}, 0.25, true);
        }
        return st.wake.outflow()->running;
    };
    GIANT_CHECK(read(full) == 1.0);
    GIANT_CHECK(read(most) == 1.0);
    // (About: the corners' flow reads some 8 % over the cells' it is measured against.)
    GIANT_CHECK(std::abs(read(some) - 0.5) < 0.1);
    GIANT_CHECK(read(none) == 0.0);
    GIANT_CHECK(read(back) == 0.0);
    GIANT_CHECK(read(full) == 1.0);
    // Held half a metre lower at the east side, in the channel; the west side as it was.
    const ShallowWater& grid = *st.wake.grid();
    const usize east = grid.cell(63, 32), west = grid.cell(0, 32);
    GIANT_CHECK(st.wake.input().hold_version == 0 && st.wake.input().hold.empty());
    st.wake.lower_outflow(0.5f);
    GIANT_CHECK(st.wake.input().hold_version == 1 && st.wake.input().hold.size() == grid.cells());
    GIANT_CHECK(std::abs(st.wake.input().hold[east] - (grid.hold()[east] - 0.5f)) < 1e-5f);
    GIANT_CHECK(st.wake.input().hold[west] == grid.hold()[west]);
    st.wake.lower_outflow(0.505f); // (under a centimetre more: no upload)
    GIANT_CHECK(st.wake.input().hold_version == 1);
    st.wake.lower_outflow(5.0f); // (never under its ground)
    GIANT_CHECK(st.wake.input().hold[east] == grid.bed()[east]);
    st.wake.lower_outflow(0.0f);
    GIANT_CHECK(st.wake.input().hold[east] == grid.hold()[east]);
}

GIANT_TEST("river below: while the hole takes the river's water the river beyond the window runs dry from "
           "its side on down, and fills again after; the window stays awake and the saved river is kept") {
    Stage st;
    const std::vector<world::RiverPoint> saved = st.river().path;
    render::WaterSimSurface full = flowing(st.wake, st.scene, 1.5f);
    render::WaterSimSurface none = flowing(st.wake, st.scene, 0.0f);
    // Running as it did: nothing changed.
    st.frames(20, full);
    GIANT_CHECK(!st.below.running() && st.below.writes() == 0);
    GIANT_CHECK(st.river().path == saved && st.below.flow_below() > 0.99);
    // The hole takes it all: a second later (ten of the river's) it is dry just below the window,
    // not yet at its end; the window is still awake (the river's change is not its author's).
    st.frames(20, none);
    GIANT_CHECK(st.wake.awake() && st.below.running() && st.below.river() == "beck");
    GIANT_CHECK(st.below.flow_below() < 0.2 && st.below.flow_at_end() > st.below.flow_below());
    GIANT_CHECK(st.depth_at(140.0) < 0.5 && st.depth_at(60.0) > 0.98);
    GIANT_CHECK(st.wake.input().hold_version > 0); // (the window's side follows it down)
    GIANT_CHECK(st.physics.river_as_saved("beck") != nullptr && *st.physics.river_as_saved("beck") == saved);
    // Ten times a second at most.
    GIANT_CHECK(st.below.writes() > 2 && st.below.writes() <= 11);
    // A save or a command in between sees the river as saved; after, it runs on.
    const std::vector<world::RiverPoint> running = st.river().path;
    {
        const PhysicsState::GroundAsSaved as_saved(&st.physics, st.scene);
        GIANT_CHECK(st.river().path == saved);
    }
    GIANT_CHECK(st.river().path == running);
    // Dry to its end in time, its surface under its bed.
    st.frames(400, none);
    GIANT_CHECK(st.below.flow_at_end() < 0.05);
    GIANT_CHECK(st.depth_at(140.0) < 0.0 && st.depth_at(240.0) < 0.05 && st.depth_at(60.0) > 0.98);
    // Full: the water runs out of the window again, and down the dry bed: first below the window.
    st.frames(20, full);
    GIANT_CHECK(st.below.flow_below() > 0.8 && st.below.flow_at_end() < st.below.flow_below());
    st.frames(400, full);
    // All of it again: the river is the saved one, point for point, and nothing runs it.
    GIANT_CHECK(st.river().path == saved && st.physics.river_as_saved("beck") == nullptr);
    GIANT_CHECK(st.wake.awake() && st.wake.outflow()->running == 1.0);
}

GIANT_TEST("river below: the window asleep, the river runs through again; stopped, or changed by its author, "
           "it is let be") {
    {
        Stage st;
        const std::vector<world::RiverPoint> saved = st.river().path;
        render::WaterSimSurface none = flowing(st.wake, st.scene, 0.0f);
        st.frames(60, none);
        GIANT_CHECK(st.below.flow_below() < 0.05);
        // Asleep (here: put to sleep): released, it fills from the window's side down and ends as saved.
        st.wake.clear();
        for (int k = 0; k < 400 && st.below.running(); ++k) {
            st.wake.update(st.scene, {}, {}, 0.05, true);
            st.below.update(st.scene, st.physics, st.wake, 0.05, true);
        }
        GIANT_CHECK(!st.below.running() && st.river().path == saved);
    }
    {
        // Stopped while dry: the physics puts the river back, and it is forgotten.
        Stage st;
        const std::vector<world::RiverPoint> saved = st.river().path;
        render::WaterSimSurface none = flowing(st.wake, st.scene, 0.0f);
        st.frames(60, none);
        GIANT_CHECK(st.river().path != saved);
        st.physics.set_simulating(false);
        st.physics.restore_ground(st.scene);
        st.wake.update(st.scene, {}, {}, 0.05, false);
        st.below.update(st.scene, st.physics, st.wake, 0.05, false);
        GIANT_CHECK(st.river().path == saved && !st.below.running());
    }
    {
        // Its author moves it while it runs dry: theirs from then on.
        Stage st;
        render::WaterSimSurface none = flowing(st.wake, st.scene, 0.0f);
        st.frames(60, none);
        std::vector<world::RiverPoint> theirs = st.river().path;
        theirs.back().z += 20.0;
        st.scene.water[1].path = theirs;
        st.below.update(st.scene, st.physics, st.wake, 0.05, true);
        st.below.update(st.scene, st.physics, st.wake, 0.05, true);
        GIANT_CHECK(st.river().path == theirs && st.physics.river_as_saved("beck") == nullptr);
        st.physics.set_simulating(false);
        st.physics.restore_ground(st.scene);
        GIANT_CHECK(st.river().path == theirs);
    }
}
