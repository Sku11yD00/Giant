// The river below a hole that takes its water (src/river_below.h): the
// window's outflow is measured at its side, the river beyond runs dry and
// fills again with it, and the scene's river is the saved one whenever it
// is saved, edited or stopped.
#include "../src/river_below.h"
#include "water_surface.h"

#include "giant/world/terrain_brush.h"
#include "giant/world/water.h"
#include "giant_test.h"

#include <algorithm>
#include <cmath>
#include <memory>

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

// The river as saved standing in the window, but `under` metres lower within 4 m of the dent.
render::WaterSimSurface standing(const WaterWake& wake, const world::Scene& scene, double under) {
    return surface_of(
        wake, scene,
        [under](double x, double z) -> std::optional<double> {
            if (std::abs(z - 128.0) >= 6.0) return std::nullopt;
            const bool hole = (x - 100.0) * (x - 100.0) + (z - 128.0) * (z - 128.0) < 16.0;
            return bank(x) - (hole ? under : 0.0);
        },
        1, 1.5f);
}

// Held levels the same (free cells are not numbers in both).
bool same_hold(std::span<const float> a, std::span<const float> b) {
    return std::ranges::equal(a, b, [](float x, float y) { return x == y || (std::isnan(x) && std::isnan(y)); });
}

struct Stage {
    world::Scene scene = river_scene();
    PhysicsState physics;
    WaterWake wake;
    RiverBelow below;
    explicit Stage(double radius = 4.0, float depth = 1.0f) {
        physics.set_simulating(true);
        WaterWake::Settings s;
        s.cells = 64;
        s.spacing = 1.0f;
        s.still_seconds = 600.0f; // (not asleep in these)
        wake.set_settings(s);
        // A footprint in the river at x = 100: the window is x 68 to 132.
        std::vector<PhysicsState::DentMark> dents{press(scene, 100.0, 128.0, radius, depth)};
        wake.update(scene, dents, {}, 0.1, true);
    }
    // The window's water moved on by the CPU's solver in the GPU's place (its ground and held
    // levels as the wake gives them), read back each frame: the whole loop as it runs.
    std::unique_ptr<ShallowWater> solver;
    u64 bed_seen = 0, hold_seen = 0;
    void run(double seconds, double frame = 0.05) {
        if (!solver) {
            solver = std::make_unique<ShallowWater>(*wake.grid());
            solver->bed() = std::vector<float>(wake.input().bed.begin(), wake.input().bed.end());
            bed_seen = wake.input().bed_version;
            hold_seen = wake.input().hold_version;
        }
        for (double t = 0.0; t < seconds && wake.awake(); t += frame) {
            const render::WaterSimInput& in = wake.input();
            if (in.bed_version != bed_seen) {
                solver->bed().assign(in.bed.begin(), in.bed.end());
                bed_seen = in.bed_version;
            }
            if (in.hold_version != hold_seen) {
                solver->hold().assign(in.hold.begin(), in.hold.end());
                hold_seen = in.hold_version;
            }
            const float dt = solver->settings().max_courant * solver->spacing() / in.max_speed;
            for (double done = 0.0; done < frame; done += static_cast<double>(dt)) {
                solver->step(dt);
            }
            render::WaterSimSurface surface = surface_of_grid(*solver, in.start);
            wake.float_on(physics.world(), &surface);
            wake.update(scene, {}, {}, frame, true);
            below.update(scene, physics, wake, frame, true);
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

GIANT_TEST("water wake: where its river leaves the window is found; what the hole takes of the river is "
           "read off the struck ground's water rising; the cells held there are lowered with the river beyond") {
    Stage st;
    GIANT_CHECK(st.wake.awake() && st.wake.body() == 1);
    const WaterWake::Outflow* out = st.wake.outflow();
    GIANT_CHECK(out != nullptr);
    if (out == nullptr) return;
    GIANT_CHECK(std::abs(out->x - 132.0) < 1e-6 && std::abs(out->z - 128.0) < 1e-6 && out->running == 1.0);
    const auto read = [&](double under) {
        render::WaterSimSurface s = standing(st.wake, st.scene, under);
        for (int k = 0; k < 2; ++k) { // (half a second: one new look)
            st.wake.float_on(st.physics.world(), &s);
            st.wake.update(st.scene, {}, {}, 0.25, true);
        }
        return st.wake.outflow()->running;
    };
    // The river carries some 18 m^3/s (12 m wide, 1 m deep, 1.5 m/s); the hole is some 50 m^2.
    GIANT_CHECK(read(0.8) == 1.0);  // the first look: nothing to compare
    GIANT_CHECK(read(0.8) == 1.0);  // standing as low: it takes nothing
    GIANT_CHECK(read(0.4) == 0.0);  // 0.4 m up in under a second: more than the river brings
    const double some = read(0.3);  // 0.1 m: about half of it
    GIANT_CHECK(some > 0.3 && some < 0.7);
    GIANT_CHECK(read(0.29) == 1.0); // a centimetre: the water rocking, not the hole filling
    GIANT_CHECK(read(0.5) == 1.0);  // falling: it takes nothing
    GIANT_CHECK(read(0.0) == 0.0 && read(0.0) == 1.0); // full: nothing more
    // Another dent in the window while a hole takes the river: the river runs as it did until
    // the next look but one (the new hole is not "nothing taken").
    GIANT_CHECK(read(0.8) == 1.0 && read(0.4) == 0.0);
    std::vector<PhysicsState::DentMark> more{press(st.scene, 110.0, 128.0, 2.0, 0.5f)};
    st.wake.update(st.scene, more, {}, 0.0, true);
    GIANT_CHECK(st.wake.outflow()->running == 0.0 && read(0.4) == 0.0 && read(0.4) == 1.0);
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

GIANT_TEST("water wake: a river that leaves by another side, with a path point on the side itself, is found "
           "there; one that ends inside the window, or does not flow, has no way out") {
    // South down x = 128, a point exactly on the window's south side (z = 160 for a dent at 128).
    world::Scene scene = river_scene();
    scene.water[1].path = {{128.0, 20.0, 12.0f, 9.5f}, {128.0, 160.0, 12.0f, 9.0f}, {128.0, 250.0, 12.0f, 8.5f}};
    WaterWake wake;
    WaterWake::Settings s;
    s.cells = 64;
    s.spacing = 1.0f;
    wake.set_settings(s);
    std::vector<PhysicsState::DentMark> dents{press(scene, 128.0, 128.0, 3.0, 0.5f)};
    wake.update(scene, dents, {}, 0.1, true);
    GIANT_CHECK(wake.awake() && wake.outflow() != nullptr);
    if (wake.outflow() != nullptr) {
        GIANT_CHECK(std::abs(wake.outflow()->x - 128.0) < 1e-6 && std::abs(wake.outflow()->z - 160.0) < 1e-6);
        wake.lower_outflow(0.3f);
        const ShallowWater& grid = *wake.grid();
        GIANT_CHECK(wake.input().hold[grid.cell(32, 63)] < grid.hold()[grid.cell(32, 63)]); // south: lowered
        GIANT_CHECK(wake.input().hold[grid.cell(32, 0)] == grid.hold()[grid.cell(32, 0)]);  // north: as it was
    }
    // Ending inside the window.
    scene.water[1].path = {{128.0, 20.0, 12.0f, 9.5f}, {128.0, 140.0, 12.0f, 9.0f}};
    wake.clear();
    wake.update(scene, dents, {}, 0.1, true);
    GIANT_CHECK(wake.awake() && wake.outflow() == nullptr);
    // Not flowing.
    scene.water[1].path = {{128.0, 20.0, 12.0f, 9.5f}, {128.0, 250.0, 12.0f, 8.5f}};
    scene.water[1].flow = 0.0f;
    wake.clear();
    wake.update(scene, dents, {}, 0.1, true);
    GIANT_CHECK(wake.awake() && wake.outflow() == nullptr);
}

GIANT_TEST("river below: a crater takes the whole river: the bed beyond the window runs dry from its side "
           "down and fills again once the crater is full (the water moved by the solver itself); the window "
           "stays awake and the saved river is kept throughout") {
    Stage st(8.0, 3.0f);
    const std::vector<world::RiverPoint> saved = st.river().path;
    st.run(4.0);
    GIANT_CHECK(st.wake.awake() && st.below.running() && st.below.river() == "beck");
    GIANT_CHECK(st.wake.outflow() != nullptr && st.wake.outflow()->running < 0.2);
    GIANT_CHECK(st.below.flow_below() < 0.1 && st.below.flow_at_end() > st.below.flow_below());
    GIANT_CHECK(st.depth_at(140.0) < 0.1 && st.depth_at(60.0) > 0.98); // dry below, as saved above
    GIANT_CHECK(st.wake.input().hold_version > 0); // (the window's side follows it down)
    GIANT_CHECK(st.physics.river_as_saved("beck") != nullptr && *st.physics.river_as_saved("beck") == saved);
    GIANT_CHECK(st.below.writes() > 10 && st.below.writes() <= 41); // ten times a second at most
    // A save or a command in between sees the river as saved; after, it runs on.
    const std::vector<world::RiverPoint> running = st.river().path;
    {
        const PhysicsState::GroundAsSaved as_saved(&st.physics, st.scene);
        GIANT_CHECK(st.river().path == saved);
    }
    GIANT_CHECK(st.river().path == running);
    // The crater full: the river runs out of the window again and down its bed, and is in the end
    // the saved one, point for point, with nothing running it.
    st.run(36.0);
    GIANT_CHECK(st.wake.awake() && st.wake.outflow()->running == 1.0);
    GIANT_CHECK(!st.below.running() && st.river().path == saved && st.physics.river_as_saved("beck") == nullptr);
    GIANT_CHECK(same_hold(st.wake.input().hold, st.wake.grid()->hold())); // its side as it was
}

GIANT_TEST("river below: a footprint that takes next to nothing of the river leaves it alone") {
    Stage st(1.5, 0.3f);
    st.run(12.0);
    GIANT_CHECK(st.wake.awake() && !st.below.running() && st.below.writes() == 0);
    GIANT_CHECK(st.wake.input().hold_version == 0);
}

GIANT_TEST("river below: the window asleep, the river runs through again; stopped, turned off, or changed by "
           "its author, it is let be") {
    {
        Stage st(8.0, 3.0f);
        const std::vector<world::RiverPoint> saved = st.river().path;
        st.run(3.0);
        GIANT_CHECK(st.below.flow_below() < 0.2 && st.river().path != saved);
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
        Stage st(8.0, 3.0f);
        const std::vector<world::RiverPoint> saved = st.river().path;
        st.run(3.0);
        GIANT_CHECK(st.river().path != saved);
        st.physics.set_simulating(false);
        st.physics.restore_ground(st.scene);
        st.wake.update(st.scene, {}, {}, 0.05, false);
        st.below.update(st.scene, st.physics, st.wake, 0.05, false);
        GIANT_CHECK(st.river().path == saved && !st.below.running());
    }
    {
        // Turned off while dry: as saved at once, the window awake still and its side as it was.
        Stage st(8.0, 3.0f);
        const std::vector<world::RiverPoint> saved = st.river().path;
        st.run(3.0);
        RiverBelow::Settings off;
        off.on = false;
        st.below.set_settings(off);
        st.below.update(st.scene, st.physics, st.wake, 0.05, true);
        st.wake.update(st.scene, {}, {}, 0.05, true);
        GIANT_CHECK(st.river().path == saved && !st.below.running() && st.wake.awake());
        GIANT_CHECK(same_hold(st.wake.input().hold, st.wake.grid()->hold()));
    }
    {
        // Its author moves it while it runs dry: theirs from then on (and the window sleeps).
        Stage st(8.0, 3.0f);
        st.run(3.0);
        std::vector<world::RiverPoint> theirs = st.river().path;
        theirs.back().z += 20.0;
        st.scene.water[1].path = theirs;
        st.wake.update(st.scene, {}, {}, 0.05, true);
        st.below.update(st.scene, st.physics, st.wake, 0.05, true);
        st.wake.update(st.scene, {}, {}, 0.05, true);
        st.below.update(st.scene, st.physics, st.wake, 0.05, true);
        GIANT_CHECK(!st.wake.awake() && !st.below.running());
        GIANT_CHECK(st.river().path == theirs && st.physics.river_as_saved("beck") == nullptr);
        st.physics.set_simulating(false);
        st.physics.restore_ground(st.scene);
        GIANT_CHECK(st.river().path == theirs);
    }
}

