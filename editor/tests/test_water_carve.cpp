// Fast water carving in the water's window (WaterWake's ground pass, piece
// 5b): a hole struck in a running river is cut at the lip the water pours
// over and built up where it slows inside, the terrain taking the change as
// it takes slid ground; water running evenly leaves its bed as it lies.
#include "../src/water_wake.h"
#include "water_surface.h"

#include "giant/world/terrain_brush.h"
#include "giant/world/water.h"
#include "giant_test.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

using namespace giant;
using namespace giant::editor;

namespace {

// Ground falling east a centimetre a metre over 4 x 4 tiles (256 m), a channel 12 m wide and
// 1 m deep along z = 128, and a river down it, full to its banks, `speed` m/s.
double bank(double x) { return 10.0 - 0.01 * x; }
world::Scene river_scene(float speed, float under = 0.0f) {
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
    world::Water river;
    river.name = "beck";
    river.kind = world::WaterKind::river;
    river.flow = speed;
    // (`under`: its surface that far under its banks.)
    river.path = {{4.0, 128.0, 12.0f, static_cast<float>(bank(4.0)) - under},
                  {250.0, 128.0, 12.0f, static_cast<float>(bank(250.0)) - under}};
    scene.water.push_back(river);
    return scene;
}

// A hole struck in the river at x = 100 (the window is x 68 to 132), the window's water moved
// on by the CPU's solver in the GPU's place, read back each frame.
struct Stage {
    world::Scene scene;
    PhysicsState physics;
    WaterWake wake;
    std::unique_ptr<ShallowWater> solver;
    u64 bed_seen = 0, hold_seen = 0;
    float still_seconds = 600.0f; // (not asleep, but where a test sets it)
    u32 cells = 64, stride = 1;
    bool read = true; // (false: no surface comes back, as when the water is not drawn)
    struct Setup {
        bool carve;
        float still;
        u32 cells, stride;
    };
    explicit Stage(const Setup& set, float speed = 3.0f, float under = 0.0f, double radius = 4.0, float depth = 2.0f,
                   double z = 128.0)
        : scene(river_scene(speed, under)), still_seconds(set.still), cells(set.cells), stride(set.stride) {
        start(set.carve, true, radius, depth, z);
    }
    // The water standing in the window's cell at a place (m; 0 before the solver runs).
    float water(double x, double z) const {
        if (!solver) return 0.0f;
        const DVec3& o = wake.input().origin;
        const double cell = 64.0 / cells;
        return solver->depth()[solver->cell(static_cast<u32>(std::floor((x - o.x) / cell)),
                                            static_cast<u32>(std::floor((z - o.z) / cell)))];
    }
    explicit Stage(bool carve, float speed = 1.5f, double radius = 4.0, float depth = 2.0f, bool slump = true,
                   double z = 128.0)
        : scene(river_scene(speed)) {
        start(carve, slump, radius, depth, z);
    }
    void start(bool carve, bool slump, double radius, float depth, double z) {
        physics.set_simulating(true);
        WaterWake::Settings s;
        s.cells = 64;
        s.spacing = 1.0f;
        s.cells = cells;
        s.spacing = 64.0f / static_cast<float>(cells);
        s.still_seconds = still_seconds;
        s.carve = carve;
        s.slump = slump;
        wake.set_settings(s);
        physics.dent(scene, world::Dent{radius, depth, 0.0f}, {100.0, 0.0, z});
        wake.update(scene, physics.take_dents(), {}, 0.05, true);
        GIANT_CHECK(wake.awake());
    }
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
            render::WaterSimSurface surface = surface_of_grid(*solver, in.start, stride);
            wake.float_on(physics.world(), read ? &surface : nullptr);
            wake.update(scene, {}, {}, frame, true);
        }
    }
    // The window's ground at a place in the world, less the river's bed as authored there.
    float bed(double x, double z = 128.0) const {
        const ShallowWater& g = *wake.grid();
        const DVec3& o = wake.input().origin;
        const double cell = 64.0 / cells;
        const u32 i = static_cast<u32>(std::floor((x - o.x) / cell)), j = static_cast<u32>(std::floor((z - o.z) / cell));
        return static_cast<float>(o.y + static_cast<double>(wake.input().bed[g.cell(i, j)]) - (bank(x) - 1.0));
    }
};

} // namespace

GIANT_TEST("water carve: a hole struck in a fast river is cut at the lip the water pours over and built up "
           "inside where it slows, and comes to rest; the terrain takes it; turned off nothing is carved") {
    Stage off(false, 3.0f), on(true, 3.0f);
    off.run(30.0);
    on.run(30.0);
    GIANT_CHECK(off.wake.carved() == 0.0 && off.wake.carves() == 0);
    GIANT_CHECK(on.wake.carved() > 5.0 && on.wake.carves() > 10);
    std::printf("[info] water carve: a hole 4 m wide and 2 m deep in a 3 m/s river: %.1f m^3 cut and built in "
                "%llu passes; lip %.2f m (%.2f uncarved), upstream wall %.2f m (%.2f)\n",
                on.wake.carved(), static_cast<unsigned long long>(on.wake.carves()),
                static_cast<double>(on.bed(95.0)), static_cast<double>(off.bed(95.0)),
                static_cast<double>(on.bed(97.0)), static_cast<double>(off.bed(97.0)));
    // The lip upstream (x 95, a metre outside the hole) is cut, the wall inside it built on.
    GIANT_CHECK(on.bed(95.0) < off.bed(95.0) - 0.01f);
    GIANT_CHECK(on.bed(97.0) > off.bed(97.0) + 0.1f);
    GIANT_CHECK(on.wake.carves() <= 61); // (once for each surface kept, every half second: not each pass)
    // Nowhere far from the ground as it slid alone, the hole no deeper, the river's bed away
    // from the hole (fixed ground) as authored.
    float hole_on = 0.0f, hole_off = 0.0f;
    for (double z = 118.0; z <= 138.0; z += 1.0) {
        for (double x = 70.0; x <= 130.0; x += 1.0) {
            GIANT_CHECK(std::abs(on.bed(x, z) - off.bed(x, z)) < 1.0f);
            hole_on = std::min(hole_on, on.bed(x, z));
            hole_off = std::min(hole_off, off.bed(x, z));
            if (std::abs(x - 100.0) > 20.0) {
                GIANT_CHECK(on.bed(x, z) == off.bed(x, z));
            }
        }
    }
    GIANT_CHECK(hole_on > hole_off - 0.05f);
    // Slowing as the bed comes to fit the water (a river this fast keeps running through its
    // window at its own speed, so it works on the hole for minutes): less in the next half minute.
    const double carved = on.wake.carved();
    on.run(30.0);
    std::printf("[info] water carve: %.1f m^3 more in the next half minute\n", on.wake.carved() - carved);
    GIANT_CHECK(on.wake.carved() - carved < 0.8 * carved);
    // The terrain takes what was cut and built, as it takes slid ground.
    const double lip = on.scene.terrain.height_at(95.0, 128.0).value_or(0.0);
    WaterWake::Worn worn;
    GIANT_CHECK(on.wake.take_worn(worn));
    GIANT_CHECK(on.physics.wear_ground(on.scene, worn.x, worn.z, worn.spacing, worn.cells, worn.delta, worn.i0,
                                       worn.j0, worn.i1, worn.j1) > 0);
    GIANT_CHECK(on.scene.terrain.height_at(95.0, 128.0).value_or(0.0) < lip - 0.01);
}

GIANT_TEST("water carve: a river too slow to carry leaves a hole nearly as it slid; a fast one running evenly over a "
           "shallow print barely changes its bed") {
    Stage slow(true, 0.8f);
    slow.run(15.0);
    std::printf("[info] water carve: a 0.8 m/s river moved %.2f m^3 round a hole\n", slow.wake.carved());
    GIANT_CHECK(slow.wake.carved() < 3.0); // (what pours into the hole at first runs faster for a moment)
    Stage even(true, 3.0f, 2.0, 0.05f);
    even.run(30.0);
    float most = 0.0f;
    for (double z = 125.0; z <= 131.0; z += 1.0) { // (the channel's middle)
        for (double x = 70.0; x <= 130.0; x += 1.0) {
            most = std::max(most, std::abs(even.bed(x, z)));
        }
    }
    std::printf("[info] water carve: a 3 m/s river over a 5 cm print moved %.2f m^3, %.3f m at most\n",
                even.wake.carved(), static_cast<double>(most));
    GIANT_CHECK(even.wake.carved() < 4.0 && most < 0.08f);
}

GIANT_TEST("water carve: a window in a fast river still goes to sleep; with no surface read back nothing "
           "more is carved; a surface read every other cell carves much the same") {
    // Asleep as it is usually (still for 5 s), the hole's ground cut and built on or not.
    const auto still_after = [](bool carve) {
        // (0.3 m under its banks: full to them, the hole's wave comes over and the sheet on the
        // bank never stands still.)
        Stage st(Stage::Setup{carve, 5.0f, 64, 1}, 2.0f, 0.3f);
        double t = 0.0;
        for (; t < 240.0 && !st.wake.settled(); t += 1.0) {
            st.run(1.0);
        }
        std::printf("[info] water carve: a hole in a 2 m/s river, carving %s: still after %.0f s (%.1f m^3 carved)\n",
                    carve ? "on" : "off", t, st.wake.carved());
        return t;
    };
    const double plain = still_after(false), carving = still_after(true);
    GIANT_CHECK(plain < 240.0 && carving < 240.0 && carving <= plain + 75.0);
    // No surface any more (the water not drawn): the speeds last read are not cut on again.
    Stage blind(Stage::Setup{true, 600.0f, 64, 1});
    blind.run(3.0);
    const double carved = blind.wake.carved();
    GIANT_CHECK(carved > 0.0);
    blind.read = false;
    blind.run(30.0);
    GIANT_CHECK(blind.wake.carved() == carved);
    // 128 cells of half a metre, the surface a corner each cell and every other: within a third.
    Stage fine(Stage::Setup{true, 600.0f, 128, 1}), coarse(Stage::Setup{true, 600.0f, 128, 2});
    fine.run(10.0);
    coarse.run(10.0);
    std::printf("[info] water carve: at half a metre %.1f m^3 carved with a corner a cell, %.1f every other; "
                "upstream wall %.2f and %.2f m\n",
                fine.wake.carved(), coarse.wake.carved(), static_cast<double>(fine.bed(97.0)),
                static_cast<double>(coarse.bed(97.0)));
    GIANT_CHECK(fine.wake.carved() > 2.0 && std::abs(coarse.wake.carved() - fine.wake.carved()) < fine.wake.carved() / 3.0);
    // No stripes: along the river's middle the bed is the finer surface's within a few centimetres.
    float apart = 0.0f;
    for (double x = 85.0; x < 115.0; x += 0.5) {
        apart = std::max(apart, std::abs(coarse.bed(x) - fine.bed(x)));
    }
    std::printf("[info] water carve: the two beds %.3f m apart at most\n", static_cast<double>(apart));
    GIANT_CHECK(apart < 0.08f);
}

GIANT_TEST("water carve: a pass over a wide hole in a fast river on the widest window is a few milliseconds") {
    world::Scene scene = river_scene(3.0f);
    PhysicsState physics;
    physics.set_simulating(true);
    WaterWake wake;
    WaterWake::Settings s;
    s.cells = 512;
    s.spacing = 0.25f;
    s.still_seconds = 600.0f;
    wake.set_settings(s);
    physics.dent(scene, world::Dent{10.0, 2.0f, 0.0f}, {100.0, 0.0, 128.0});
    wake.update(scene, physics.take_dents(), {}, 0.05, true);
    GIANT_CHECK(wake.awake() && wake.grid()->width() == 512);
    // The river standing as saved but running at 3 m/s everywhere, the hole included.
    render::WaterSimSurface surface = surface_of(
        wake, scene,
        [](double x, double z) -> std::optional<double> {
            return std::abs(z - 128.0) < 6.0 ? std::optional<double>(bank(x)) : std::nullopt;
        },
        1, 3.0f);
    double worst = 0.0;
    u64 passes = wake.carves();
    for (int frame = 0; frame < 40; ++frame) {
        wake.float_on(physics.world(), &surface);
        const auto t0 = std::chrono::steady_clock::now();
        wake.update(scene, {}, {}, 0.0625, true);
        const double ms =
            std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
        if (wake.carves() != passes) {
            worst = std::max(worst, ms);
            passes = wake.carves();
        }
    }
    std::printf("[info] water carve: %llu passes over 512 x 512 cells, the slowest frame %.1f ms\n",
                static_cast<unsigned long long>(passes), worst);
    GIANT_CHECK(passes >= 1);
    GIANT_CHECK(worst < 5000.0); // (a debug build on a loaded runner is far slower than a player's)
}

GIANT_TEST("water carve: a river full to the brim struck still goes to sleep (the film on its banks is not the water moving)") {
    for (const float under : {0.03f, 0.0f}) {
        Stage st(Stage::Setup{true, 5.0f, 64, 1}, 2.0f, under);
        double t = 0.0;
        for (; t < 240.0 && !st.wake.settled(); t += 1.0) {
            st.run(1.0);
        }
        std::printf("[info] water carve: a hole in a 2 m/s river %.2f m under its banks: still after %.0f s\n",
                    static_cast<double>(under), t);
        GIANT_CHECK(t < 180.0);
        // What it leaves: no lake of the film standing on the banks (the hole's sides, slid wider than
        // the river, may be left as pools at the river's level, under the banks there).
        const std::vector<world::Water> left = st.wake.leave(st.scene);
        for (const world::Water& w : left) {
            std::printf("[info] water carve:   left '%s' at %.2f m\n", w.name.c_str(), static_cast<double>(w.level));
            GIANT_CHECK(static_cast<double>(w.level) < bank(100.0) - static_cast<double>(under) - 0.02);
        }
    }
}

GIANT_TEST("water carve: a hollow by a river still trickling full when the window sleeps is left rising to the river's level "
           "(a rise slower than counts as moving does not hold the window awake)") {
    // A print 8 m in radius and 0.66 m deep on the bank, its edge a few metres into the river, which
    // stands 0.3 m under its banks: the sill between them lies a centimetre under the river, and the
    // print takes minutes to fill through it, to 0.36 m in its middle.
    Stage st(Stage::Setup{false, 5.0f, 64, 1}, 2.0f, 0.3f, 8.0, 0.66f, 138.5);
    double t = 0.0;
    for (; t < 600.0 && !st.wake.settled(); t += 1.0) {
        st.run(1.0);
    }
    const double holds = static_cast<double>(st.water(100.0, 139.0));
    std::printf("[info] water carve: a print by a river filling over a sill: still after %.0f s with %.3f m in its middle\n",
                t, holds);
    GIANT_CHECK(t < 180.0);
    GIANT_CHECK(holds > 0.05); // (not asleep before the water came in at all)
    const double river = bank(100.0) - 0.3;
    const std::vector<world::Water> left = st.wake.leave(st.scene);
    double to = holds > 0.3 ? river : 0.0; // (full already: nothing to rise)
    for (const WaterWake::Rising& r : st.wake.take_rising()) {
        std::printf("[info] water carve:   '%s' left at %.3f m rising to %.3f m, %.4f m/s\n", r.name.c_str(),
                    static_cast<double>(r.level), static_cast<double>(r.to), static_cast<double>(r.rise));
        GIANT_CHECK(r.rise > 0.0f);
        to = std::max(to, static_cast<double>(r.to));
    }
    GIANT_CHECK(to > river - 0.1);
    GIANT_CHECK(to < river + 0.02);
}

GIANT_TEST("water carve: a giant's crater in a running river comes to rest (the bed is cut only as long as cutting may "
           "hold the window awake)") {
    // A blow 10 m in radius and 4 m deep in a 2 m/s river: the river cut such a crater for ever, its
    // walls slid after the cutting and the window never slept (found by the stomp gate on a GPU).
    Stage st(Stage::Setup{true, 5.0f, 64, 1}, 2.0f, 0.3f, 10.0, 4.0f);
    double t = 0.0;
    for (; t < 300.0 && !st.wake.settled(); t += 1.0) {
        st.run(1.0);
    }
    std::printf("[info] water carve: a giant's crater in a 2 m/s river: still after %.0f s (%.1f m^3 carved, %.1f slid)\n",
                t, st.wake.carved(), st.wake.slumped());
    GIANT_CHECK(t < 180.0);
    GIANT_CHECK(st.wake.carved() > 10.0); // (cut while it may be)
    // Nothing more is cut once the allowance is spent, however long it is kept awake.
    const double carved = st.wake.carved();
    WaterWake::Settings s = st.wake.settings();
    s.still_seconds = 600.0f;
    st.wake.set_settings(s);
    st.run(20.0);
    GIANT_CHECK(st.wake.carved() == carved);
}

namespace {
// The stomp gate's calm river: 512 m a side, banks 20 - x/100, a channel 12 m wide and 1 m deep
// along z = 256, the river 0.3 m under its banks at 2 m/s.
world::Scene gate_scene() {
    world::Scene scene;
    scene.terrain.set_samples(64);
    for (i32 tz = 0; tz < 8; ++tz) {
        for (i32 tx = 0; tx < 8; ++tx) {
            world::Terrain::Heights heights(64 * 64, 0.0f);
            for (u32 k = 0; k < 64 * 64; ++k) {
                const double x = tx * 64.0 + (k % 64), z = tz * 64.0 + (k / 64);
                heights[k] = static_cast<float>(20.0 - 0.01 * x - (std::abs(z - 256.0) < 6.0 ? 1.0 : 0.0));
            }
            scene.terrain.set({tx, tz}, std::move(heights));
        }
    }
    world::Water river;
    river.name = "beck";
    river.kind = world::WaterKind::river;
    river.flow = 2.0f;
    river.path = {{4.0, 256.0, 12.0f, 20.0f - 0.04f - 0.3f}, {508.0, 256.0, 12.0f, 20.0f - 5.08f - 0.3f}};
    scene.water.push_back(river);
    return scene;
}
} // namespace

GIANT_TEST("water carve: the stomp gate's giant blow goes to sleep (ground creeping too slowly to be seen stirs no mud in)") {
    // (As the gate strikes it on a GPU, where it never slept: 2.5 m cells, a creep of cubic metres a minute.)
    world::Scene scene = gate_scene();
    PhysicsState physics;
    WaterWake wake;
    physics.set_simulating(true);
    WaterWake::Settings s;
    s.cells = 128;
    s.spacing = 2.5f;
    s.still_seconds = 5.0f;
    wake.set_settings(s);
    physics.dent(scene, world::Dent{10.0, 4.0f, 0.25f}, {340.0, 0.0, 256.0});
    wake.update(scene, physics.take_dents(), {}, 0.05, true);
    GIANT_CHECK(wake.awake());
    ShallowWater solver(*wake.grid());
    solver.bed() = std::vector<float>(wake.input().bed.begin(), wake.input().bed.end());
    u64 bed_seen = wake.input().bed_version, hold_seen = wake.input().hold_version;
    double t = 0.0;
    for (; t < 300.0 && wake.awake() && !wake.settled(); t += 0.05) {
        const render::WaterSimInput& in = wake.input();
        if (in.bed_version != bed_seen) {
            solver.bed().assign(in.bed.begin(), in.bed.end());
            bed_seen = in.bed_version;
        }
        if (in.hold_version != hold_seen) {
            solver.hold().assign(in.hold.begin(), in.hold.end());
            hold_seen = in.hold_version;
        }
        const float dt = solver.settings().max_courant * solver.spacing() / in.max_speed;
        for (double done = 0.0; done < 0.05; done += static_cast<double>(dt)) {
            solver.step(dt);
        }
        render::WaterSimSurface surface = surface_of_grid(solver, in.start, 1);
        wake.float_on(physics.world(), &surface);
        wake.update(scene, {}, {}, 0.05, true);
    }
    std::printf("[info] water carve: the gate's giant blow: still after %.0f s, mud %.3f\n", t, static_cast<double>(wake.mud()));
    GIANT_CHECK(t < 180.0);
}
