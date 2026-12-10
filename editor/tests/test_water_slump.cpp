// Loose ground sliding in the water's window (WaterWake::slump, piece 5a):
// a crater's walls under water slide to the slope wet ground holds while
// the window is awake, the water following its bed, and the terrain takes
// the new shape when the window sleeps (PhysicsState::wear_ground), kept
// aside as a dent is.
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
#include <numeric>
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

// The terrain's ground summed over the samples in a square (metres: a volume a square metre).
double ground_sum(const world::Scene& scene, double x0, double z0, double x1, double z1) {
    double sum = 0.0;
    for (double z = z0; z <= z1; z += 1.0) {
        for (double x = x0; x <= x1; x += 1.0) {
            sum += scene.terrain.height_at(x, z).value_or(0.0);
        }
    }
    return sum;
}

std::optional<WaterWake::Worn> take(WaterWake& wake) {
    WaterWake::Worn out;
    return wake.take_worn(out) ? std::optional<WaterWake::Worn>(std::move(out)) : std::nullopt;
}
usize wear(PhysicsState& physics, world::Scene& scene, const WaterWake::Worn& w) {
    return physics.wear_ground(scene, w.x, w.z, w.spacing, w.cells, w.delta, w.i0, w.j0, w.i1, w.j1);
}

// A crater struck in the lake's bed at (96, 128), the window's water moved on by the CPU's
// solver in the GPU's place, read back each frame.
struct Stage {
    world::Scene scene;
    PhysicsState physics;
    WaterWake wake;
    std::unique_ptr<ShallowWater> solver;
    u64 bed_seen = 0;
    double ran = 0.0; // seconds awake
    explicit Stage(bool slump, double radius = 6.0, float depth = 4.0f, world::Scene from = lake_scene(),
                   double x = 96.0)
        : scene(std::move(from)) {
        physics.set_simulating(true);
        WaterWake::Settings s;
        s.cells = 64;
        s.spacing = 1.0f;
        s.slump = slump;
        wake.set_settings(s);
        physics.dent(scene, world::Dent{radius, depth, 0.0f}, {x, 0.0, 128.0});
        wake.update(scene, physics.take_dents(), {}, 0.05, true);
        GIANT_CHECK(wake.awake());
    }
    // Until it sleeps (true) or `seconds` have gone.
    bool run(double seconds, double frame = 0.05) {
        if (!solver) {
            solver = std::make_unique<ShallowWater>(*wake.grid());
            solver->bed() = std::vector<float>(wake.input().bed.begin(), wake.input().bed.end());
            bed_seen = wake.input().bed_version;
        }
        for (double t = 0.0; t < seconds && wake.awake(); t += frame) {
            const render::WaterSimInput& in = wake.input();
            if (in.bed_version != bed_seen) {
                solver->bed().assign(in.bed.begin(), in.bed.end());
                bed_seen = in.bed_version;
            }
            const float dt = solver->settings().max_courant * solver->spacing() / in.max_speed;
            for (double done = 0.0; done < frame; done += static_cast<double>(dt)) {
                solver->step(dt);
            }
            render::WaterSimSurface surface = surface_of_grid(*solver, in.start);
            wake.float_on(physics.world(), &surface);
            wake.update(scene, {}, {}, frame, true);
            ran += frame;
            if (wake.settled()) {
                physics.leave_water(scene, wake.leave(scene));
            }
        }
        return !wake.awake();
    }
    // The steepest pair of cells side by side under water in the window (rise over run).
    float steepest_wet() const {
        const ShallowWater& g = *solver;
        float most = 0.0f;
        for (u32 j = 6; j < 58; ++j) {
            for (u32 i = 6; i < 57; ++i) {
                const usize a = g.cell(i, j), b = g.cell(i + 1, j), c = g.cell(j, i), d = g.cell(j, i + 1);
                if (g.depth()[a] > 0.05f || g.depth()[b] > 0.05f) {
                    most = std::max(most, std::abs(g.bed()[a] - g.bed()[b]));
                }
                if (g.depth()[c] > 0.05f || g.depth()[d] > 0.05f) {
                    most = std::max(most, std::abs(g.bed()[c] - g.bed()[d]));
                }
            }
        }
        return most;
    }
};

} // namespace

GIANT_TEST("water slump: a crater's walls under water slide to the slope wet ground holds, the "
           "water over them stays level, and the window sleeps once they rest") {
    Stage st(true);
    Stage plain(false);
    plain.run(1.0);
    const float struck = plain.steepest_wet(); // (the dent as pressed: steeper than wet ground holds)
    GIANT_CHECK(struck > 0.6f);
    const double water = [&] {
        st.run(0.05);
        return st.solver->volume() + st.solver->drained();
    }();
    const bool asleep = st.run(180.0);
    std::printf("[info] water slump: walls %.2f as struck, %.2f at rest; %.1f m^3 slid in %llu passes; asleep "
                "after %.0f s (%.0f s with no slump)\n",
                static_cast<double>(struck), static_cast<double>(st.steepest_wet()), st.wake.slumped(),
                static_cast<unsigned long long>(st.wake.slumps()), st.ran, [&] {
                    plain.run(180.0);
                    return plain.ran;
                }());
    GIANT_CHECK(st.wake.slumped() > 5.0 && st.ran < 90.0);
    GIANT_CHECK(asleep);
    GIANT_CHECK(st.wake.slumps() > 10);
    // (Asleep once what still creeps is under 2 mm a pass: a little over the slope it holds.)
    GIANT_CHECK(st.steepest_wet() < 0.45f + 0.1f && st.steepest_wet() < struck - 0.1f);
    // The water: none made or lost by its bed moving (what the lake round it gave or took apart).
    GIANT_CHECK(std::abs(st.solver->volume() + st.solver->drained() - water) < 0.5);
    // Its surface level again over the crater: the lake's.
    const ShallowWater& g = *st.solver;
    GIANT_CHECK(std::abs(g.level(g.cell(32, 32))) < 0.05f && std::abs(g.level(g.cell(38, 32))) < 0.05f);
}

GIANT_TEST("water slump: the terrain takes the slid ground when the window sleeps, as much as "
           "slid, and stopping puts the ground back as authored") {
    Stage st(true);
    const double struck_middle = *st.scene.terrain.height_at(96.0, 128.0);
    const double struck_wall = *st.scene.terrain.height_at(100.0, 128.0);
    const double struck_sum = ground_sum(st.scene, 70.0, 100.0, 122.0, 156.0);
    GIANT_CHECK(st.run(180.0));
    // Handed over once, and taken by the terrain.
    std::optional<WaterWake::Worn> worn = take(st.wake);
    GIANT_CHECK(worn.has_value() && !take(st.wake).has_value());
    if (!worn) return;
    GIANT_CHECK(worn->cells == 64 && worn->spacing == 1.0f && worn->x == 64.0 && worn->z == 96.0);
    GIANT_CHECK(worn->scene == st.scene.identity() && worn->i0 > 10 && worn->i1 < 54 && worn->i0 < worn->i1);
    const double slid = std::accumulate(worn->delta.begin(), worn->delta.end(), 0.0);
    GIANT_CHECK(std::abs(slid) < 0.05); // (what went down came up elsewhere)
    const usize tiles = wear(st.physics, st.scene, *worn);
    GIANT_CHECK(tiles >= 1 && tiles <= 4);
    // The wall is lower at its top, higher at its foot; the ground's volume is the same.
    const double worn_wall = *st.scene.terrain.height_at(100.0, 128.0);
    std::printf("[info] water slump: the terrain 4 m from the middle %.2f m as struck, %.2f m slid\n",
                struck_wall, worn_wall);
    GIANT_CHECK(std::abs(worn_wall - struck_wall) > 0.05);
    GIANT_CHECK(*st.scene.terrain.height_at(96.0, 128.0) >= struck_middle - 0.01);
    GIANT_CHECK(std::abs(ground_sum(st.scene, 70.0, 100.0, 122.0, 156.0) - struck_sum) < 3.0);
    // A save in between sees the ground as authored; after it, slid again.
    {
        const PhysicsState::GroundAsSaved as_saved(&st.physics, st.scene);
        GIANT_CHECK(*st.scene.terrain.height_at(96.0, 128.0) == 0.0);
        GIANT_CHECK(wear(st.physics, st.scene, *worn) == 0);
    }
    GIANT_CHECK(*st.scene.terrain.height_at(100.0, 128.0) == worn_wall);
    // Stopped: as authored.
    st.physics.set_simulating(false);
    st.physics.restore_ground(st.scene);
    GIANT_CHECK(ground_sum(st.scene, 70.0, 100.0, 122.0, 156.0) == 0.0);
    GIANT_CHECK(wear(st.physics, st.scene, *worn) == 0);
}

GIANT_TEST("water slump: while ground slides the terrain takes it each second, and the window's "
           "bed stays the terrain's own with what slid since") {
    Stage st(true);
    GIANT_CHECK(!take(st.wake).has_value()); // (nothing slid yet)
    usize taken = 0;
    double slid = 0.0;
    for (int tenth = 0; tenth < 100 && st.wake.awake(); ++tenth) {
        st.run(0.1);
        if (const auto worn = take(st.wake)) {
            ++taken;
            for (const float d : worn->delta) slid += std::abs(static_cast<double>(d));
            wear(st.physics, st.scene, *worn);
        }
    }
    // Once a second at most, while it slid.
    GIANT_CHECK(taken >= 5 && taken <= 10 && slid > 10.0);
    // The terrain under the wall follows the window's bed (straight between the cells' middles,
    // and without what slid in the last second: within a few centimetres on a wall).
    GIANT_CHECK(st.wake.awake());
    const ShallowWater& g = *st.wake.grid();
    double apart = 0.0;
    for (u32 i = 26; i <= 38; ++i) {
        const double ground = *st.scene.terrain.height_at(64.0 + i + 0.5, 128.5) - st.wake.origin().y;
        apart = std::max(apart, std::abs(ground - static_cast<double>(st.wake.input().bed[g.cell(i, 32)])));
    }
    std::printf("[info] water slump: terrain and bed %.3f m apart at most across the crater\n", apart);
    GIANT_CHECK(apart < 0.3);
}

GIANT_TEST("water slump: a footprint on a bed steeper than wet ground holds slides round itself "
           "only: the bank beyond stays as authored, and the window sleeps") {
    // A lake's bank falling west at 0.6 (steeper than the 0.45 wet ground holds) from 1 m over
    // its shore at x = 128 to 3.6 m under the ground, all along it.
    world::Scene scene = lake_scene();
    for (i32 tz = 0; tz < 4; ++tz) {
        for (i32 tx = 0; tx < 4; ++tx) {
            world::Terrain::Heights heights(64 * 64);
            for (u32 k = 0; k < 64 * 64; ++k) {
                heights[k] = static_cast<float>(std::clamp(2.0 + 0.6 * (tx * 64.0 + (k % 64) - 128.0), -3.6, 3.0));
            }
            scene.terrain.set({tx, tz}, std::move(heights));
        }
    }
    const world::Scene authored = scene;
    Stage st(true, 3.0, 1.0f, std::move(scene), 122.0); // (cells of 0.75 m: a window of 48 m)
    const bool asleep = st.run(240.0);
    std::printf("[info] water slump: on a steep bed %.1f m^3 slid in %llu passes; asleep after %.0f s\n",
                st.wake.slumped(), static_cast<unsigned long long>(st.wake.slumps()), st.ran);
    GIANT_CHECK(asleep && st.wake.slumps() > 0 && st.wake.slumped() < 100.0);
    if (const auto worn = take(st.wake)) {
        wear(st.physics, st.scene, *worn);
    }
    // Slid by the footprint; as authored from twice its reach out (4.5 m reach: 9 m, and a
    // cell's width).
    double near_moved = 0.0, far_moved = 0.0;
    for (double z = 108.0; z <= 148.0; z += 1.0) {
        for (double x = 104.0; x <= 140.0; x += 1.0) {
            const double moved = std::abs(*st.scene.terrain.height_at(x, z) - *authored.terrain.height_at(x, z));
            const double far = std::hypot(x - 122.0, z - 128.0);
            (far > 11.0 ? far_moved : near_moved) = std::max(far > 11.0 ? far_moved : near_moved, moved);
        }
    }
    GIANT_CHECK(near_moved > 0.3 && far_moved == 0.0);
}

GIANT_TEST("water slump: another scene, or the simulation stopped and started between two frames, "
           "and what slid is gone with the window; the scene's water changed, and it is kept") {
    {
        Stage st(true);
        st.run(5.0);
        GIANT_CHECK(st.wake.awake() && st.wake.slumps() > 0);
        world::Scene other = lake_scene();
        st.wake.update(other, {}, {}, 0.05, true);
        GIANT_CHECK(!st.wake.awake() && !take(st.wake).has_value());
    }
    {
        Stage st(true);
        st.run(5.0);
        st.wake.update(st.scene, {}, {}, 0.05, true, 7); // (another run of the simulation)
        GIANT_CHECK(!st.wake.awake() && !take(st.wake).has_value());
    }
    {
        Stage st(true);
        st.run(0.9); // (under the second after which the terrain takes it awake)
        GIANT_CHECK(st.wake.awake() && st.wake.slumps() > 0);
        st.scene.water[0].level = 2.5f;
        st.wake.update(st.scene, {}, {}, 0.05, true);
        const auto worn = take(st.wake);
        GIANT_CHECK(!st.wake.awake() && worn.has_value() && !take(st.wake).has_value());
    }
}

GIANT_TEST("water slump: the terrain takes slid ground across tiles and under 0, and where its "
           "samples lie further apart than the cells no ground is made or lost") {
    world::Scene scene;
    scene.terrain.set_samples(64);
    for (i32 tz = -1; tz <= 0; ++tz) {
        for (i32 tx = -1; tx <= 0; ++tx) {
            scene.terrain.set({tx, tz}, world::Terrain::Heights(64 * 64, 0.0f));
        }
    }
    PhysicsState physics;
    physics.set_simulating(true);
    // Cells of half a metre (the terrain's samples a metre apart) round the origin: a block up
    // 1 m in the west, as much down in the east.
    const u32 n = 40;
    std::vector<float> delta(n * n, 0.0f);
    for (u32 j = 10; j < 30; ++j) {
        for (u32 i = 4; i < 36; ++i) delta[j * n + i] = i < 20 ? 1.0f : -1.0f;
    }
    GIANT_CHECK(physics.wear_ground(scene, -10.0, -10.0, 0.5f, n, delta, 4, 10, 35, 29) == 4);
    double sum = 0.0, up = 0.0;
    for (double z = -12.0; z <= 12.0; z += 1.0) {
        for (double x = -12.0; x <= 12.0; x += 1.0) {
            const double h = *scene.terrain.height_at(x, z);
            sum += h;
            up += std::max(h, 0.0);
        }
    }
    GIANT_CHECK(std::abs(sum) < 1.0e-3);                // (what went up came down)
    // (16 x 20 cells of a quarter square metre 1 m up, less the column whose samples' squares
    // hold as many cells that went down.)
    GIANT_CHECK(std::abs(up - 15.0 * 20.0 * 0.25) < 1.0e-3);
    GIANT_CHECK(*scene.terrain.height_at(-5.0, 0.0) == 1.0 && *scene.terrain.height_at(5.0, -3.0) == -1.0);
    // Cells as far apart as the samples, half a sample off: straight between their middles.
    std::vector<float> ramp(16 * 16, 0.0f);
    for (u32 j = 0; j < 16; ++j) {
        for (u32 i = 0; i < 16; ++i) ramp[j * 16 + i] = static_cast<float>(i);
    }
    world::Scene flat;
    flat.terrain.set_samples(64);
    flat.terrain.set({-1, 0}, world::Terrain::Heights(64 * 64, 0.0f));
    PhysicsState other;
    other.set_simulating(true);
    GIANT_CHECK(other.wear_ground(flat, -40.0, 8.0, 1.0f, 16, ramp) == 1);
    GIANT_CHECK(std::abs(*flat.terrain.height_at(-30.0, 16.0) - 9.5) < 1.0e-4);
    // Stopped: as authored.
    physics.set_simulating(false);
    physics.restore_ground(scene);
    GIANT_CHECK(*scene.terrain.height_at(-5.0, 0.0) == 0.0);
}

GIANT_TEST("water slump: turned off nothing slides; a later dent lowers slid ground from where it "
           "slid to; two feet in one frame both slide") {
    {
        Stage st(false);
        GIANT_CHECK(st.run(60.0));
        GIANT_CHECK(st.wake.slumps() == 0 && !take(st.wake).has_value());
    }
    {
        Stage st(true);
        st.run(10.0);
        GIANT_CHECK(st.wake.awake() && st.wake.slumps() > 0);
        // The terrain has taken what slid; then a small dent on the slid wall, 4 m from the
        // middle: the bed there is lower by what the dent did, from where it had slid to (not
        // the terrain read again, which lies between the cells' middles).
        if (const auto worn = take(st.wake)) {
            wear(st.physics, st.scene, *worn);
        }
        const usize c = st.wake.grid()->cell(36, 32);
        const float slid = st.wake.input().bed[c];
        const u64 bed_version = st.wake.input().bed_version;
        st.physics.dent(st.scene, world::Dent{2.0, 0.5f, 0.0f}, {100.5, 0.0, 128.5});
        st.wake.update(st.scene, st.physics.take_dents(), {}, 0.0, true);
        GIANT_CHECK(st.wake.input().bed_version != bed_version);
        // (Half a metre at its middle on the terrain's samples; between four of them a little less.)
        const float lowered = slid - st.wake.input().bed[c];
        GIANT_CHECK(lowered > 0.25f && lowered < 0.52f);
        // Two cells on, outside the dent and its rim: as it had slid.
        const usize beside = st.wake.grid()->cell(40, 32);
        GIANT_CHECK(std::abs(st.wake.input().bed[beside] - st.solver->bed()[beside]) < 1.0e-6f);
    }
    {
        // Two feet in one frame: the window woken by the first has the second's dent in its
        // bed already, loose as the first's (its walls slide too).
        world::Scene scene = lake_scene();
        PhysicsState physics;
        physics.set_simulating(true);
        WaterWake wake;
        WaterWake::Settings s;
        s.cells = 64;
        s.spacing = 1.0f;
        wake.set_settings(s);
        physics.dent(scene, world::Dent{6.0, 4.0f, 0.0f}, {90.0, 0.0, 128.0});
        physics.dent(scene, world::Dent{6.0, 4.0f, 0.0f}, {108.0, 0.0, 128.0});
        wake.update(scene, physics.take_dents(), {}, 0.05, true);
        GIANT_CHECK(wake.awake());
        const std::vector<float> struck(wake.input().bed.begin(), wake.input().bed.end());
        for (int frame = 0; frame < 80; ++frame) {
            wake.update(scene, {}, {}, 0.0625, true);
        }
        // (Dry in this loop, no surface read: the dry slope, which both craters' walls pass.)
        const auto moved = [&](u32 i) {
            return std::abs(wake.input().bed[wake.grid()->cell(i, 32)] - struck[wake.grid()->cell(i, 32)]);
        };
        float first = 0.0f, second = 0.0f;
        for (u32 i = 20; i < 34; ++i) first = std::max(first, moved(i));
        for (u32 i = 38; i < 52; ++i) second = std::max(second, moved(i));
        std::printf("[info] water slump: two craters struck in one frame slid %.2f m and %.2f m at most\n",
                    static_cast<double>(first), static_cast<double>(second));
        GIANT_CHECK(first > 0.02f && second > 0.02f && std::abs(first - second) < 0.5f * first);
    }
}

GIANT_TEST("water slump: a pass over a wide loose crater on the widest window is a few milliseconds") {
    world::Scene scene = lake_scene();
    PhysicsState physics;
    physics.set_simulating(true);
    WaterWake wake;
    WaterWake::Settings s;
    s.cells = 512;
    s.spacing = 0.25f;
    s.slumping.dry_slope = s.slumping.wet_slope = 0.1f; // (so that the whole crater slides)
    wake.set_settings(s);
    physics.dent(scene, world::Dent{20.0, 8.0f, 0.0f}, {64.0, 0.0, 128.0});
    wake.update(scene, physics.take_dents(), {}, 0.05, true);
    GIANT_CHECK(wake.awake() && wake.grid()->width() == 512);
    double worst = 0.0;
    u64 passes = wake.slumps();
    for (int frame = 0; frame < 80; ++frame) {
        const auto t0 = std::chrono::steady_clock::now();
        wake.update(scene, {}, {}, 0.0625, true);
        const double ms =
            std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
        if (wake.slumps() != passes) {
            worst = std::max(worst, ms);
            passes = wake.slumps();
        }
    }
    std::printf("[info] water slump: %llu passes over 512 x 512 cells, the slowest frame %.1f ms\n",
                static_cast<unsigned long long>(passes), worst);
    GIANT_CHECK(passes >= 30 && passes <= 41); // (every other frame: 8 a second of the game's clock)
    GIANT_CHECK(worst < 5000.0);               // (8 ms here; a debug build on a loaded runner is far slower)
}
