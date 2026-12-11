// Lakes left that go on filling asleep (src/lakes_filling.h): a crater
// rising slower than counts as moving is left part full, and fills on at
// its inflow on the hydro clock to where its hollow spills; the scene's
// lake is one of those left throughout (out of saves, gone on stopping).
#include "../src/lakes_filling.h"
#include "../src/editor_commands.h"
#include "../src/river_below.h"
#include "water_surface.h"

#include "giant/world/terrain_brush.h"
#include "giant/world/water.h"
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

// A shore's area (m^2).
double area_of(const std::vector<world::WaterPoint>& o) {
    double twice = 0.0;
    for (usize k = 0; k < o.size(); ++k) {
        const world::WaterPoint& a = o[k];
        const world::WaterPoint& b = o[(k + 1) % o.size()];
        twice += a.x * b.z - b.x * a.z;
    }
    return std::abs(twice) * 0.5;
}

// A crater 3 m deep struck just east of the lake's shore, its water standing `rise` m/s higher
// each look (from 2 m under the ground), the lake beside it as it is: watched until the window
// sleeps, and what it leaves given to the physics and to `filling`.
struct Stage {
    world::Scene scene = lake_scene();
    PhysicsState physics;
    WaterWake wake;
    LakesFilling filling;
    double crater_level = -2.0;
    double left_ms = 0.0;
    // `second`: another crater as deep 14 m east of the first (they overlap: a saddle between
    // them), dry unless `both`; `pond`: the scene's own pond standing in that second crater.
    explicit Stage(double rise, u32 cells = 64, float spacing = 1.0f, double radius = 8.0,
                   bool second = false, bool both = false, const world::Water* pond = nullptr) {
        physics.set_simulating(true);
        WaterWake::Settings s;
        s.cells = cells;
        s.spacing = spacing;
        wake.set_settings(s);
        if (pond != nullptr) {
            scene.water.push_back(*pond);
        }
        std::vector<PhysicsState::DentMark> dents{press(scene, 128.0 + radius, 128.0, radius, 3.0f)};
        if (second) {
            dents.push_back(press(scene, 142.0 + radius, 128.0, radius, 3.0f));
        }
        const double wet_to = second && !both ? 135.0 + radius : 1.0e9;
        wake.update(scene, dents, {}, 0.1, true);
        GIANT_CHECK(wake.awake());
        const u32 stride = (wake.grid()->width() + 255) / 256;
        for (int frame = 0; frame < 60 && !wake.settled(); ++frame) {
            crater_level += rise * 0.25;
            const double level = crater_level;
            render::WaterSimSurface surface = surface_of(
                wake, scene,
                [level, wet_to](double x, double) -> std::optional<double> {
                    if (x > wet_to) return std::nullopt;
                    return x <= 128.0 ? 2.0 : level; // (wet where that is over the ground: the crater)
                },
                stride);
            wake.float_on(physics.world(), &surface);
            wake.update(scene, {}, {}, 0.25, true);
        }
        GIANT_CHECK(wake.settled());
        const auto t0 = std::chrono::steady_clock::now();
        std::vector<world::Water> left = wake.leave(scene);
        left_ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
        physics.leave_water(scene, std::move(left));
        filling.add(scene, wake.take_rising());
    }
    void run(double seconds, double frame = 0.05) {
        for (double t = 0.0; t < seconds - 1.0e-9; t += frame) {
            filling.update(scene, physics, frame, physics.simulating());
        }
    }
    const world::Water* pool(const char* name = "lake pool 1") const {
        const auto it = std::ranges::find_if(scene.water, [name](const world::Water& w) { return w.name == name; });
        return it == scene.water.end() ? nullptr : &*it;
    }
};

} // namespace

GIANT_TEST("lakes filling: a crater rising still as the window sleeps is left with what comes in "
           "and how high it will stand; one standing still is not") {
    {
        Stage st(0.002); // 2 mm/s: under what counts as moving (5 mm/s)
        GIANT_CHECK(st.physics.water_left().size() == 1 && st.filling.filling() == 1);
        const world::Water* pool = st.pool();
        GIANT_CHECK(pool != nullptr);
        if (pool != nullptr) {
            GIANT_CHECK(std::abs(static_cast<double>(pool->level) - st.crater_level) < 0.01);
        }
    }
    {
        // What it was left with: asked of the wake itself.
        world::Scene scene = lake_scene();
        JobSystem jobs(2);
        sim::PhysicsWorld physics(jobs);
        physics.set_water(scene.water);
        WaterWake wake;
        WaterWake::Settings s;
        s.cells = 64;
        s.spacing = 1.0f;
        wake.set_settings(s);
        std::vector<PhysicsState::DentMark> dents{press(scene, 136.0, 128.0, 8.0, 3.0f)};
        wake.update(scene, dents, {}, 0.1, true);
        double level = -2.0;
        for (int frame = 0; frame < 60 && !wake.settled(); ++frame) {
            level += 0.002 * 0.25;
            render::WaterSimSurface surface =
                surface_of(wake, scene, [level](double x, double) -> std::optional<double> {
                    return x <= 128.0 ? 2.0 : level;
                });
            wake.float_on(physics, &surface);
            wake.update(scene, {}, {}, 0.25, true);
        }
        const std::vector<world::Water> left = wake.leave(scene);
        std::vector<WaterWake::Rising> rising = wake.take_rising();
        GIANT_CHECK(left.size() == 1 && rising.size() == 1);
        GIANT_CHECK(wake.take_rising().empty()); // (taken)
        if (left.size() == 1 && rising.size() == 1) {
            const WaterWake::Rising& r = rising[0];
            GIANT_CHECK(r.name == left[0].name && r.level == left[0].level);
            // The flat ground round it is where it spills (the lake beside it stands higher).
            GIANT_CHECK(std::abs(r.to) < 0.01f);
            // How fast it rose, as looked at.
            std::printf("[info] lakes filling: left at %.2f m, %.1f m^2, rising %.4f m/s\n",
                        static_cast<double>(r.level), area_of(left[0].outline), static_cast<double>(r.rise));
            GIANT_CHECK(r.rise > 0.0018f && r.rise < 0.0022f);
        }
    }
    {
        Stage st(0.0);
        GIANT_CHECK(st.physics.water_left().size() == 1 && st.filling.filling() == 0);
    }
}

GIANT_TEST("lakes filling: it fills on asleep ten times as fast as it rose, its shore growing, to "
           "where its hollow spills, and stops there") {
    Stage st(0.002);
    const world::Water* pool = st.pool();
    GIANT_CHECK(pool != nullptr && st.filling.filling() == 1);
    if (pool == nullptr) return;
    const float first = pool->level;
    const double area0 = area_of(pool->outline);
    // Two seconds: nothing raised before a quarter of one, then once it rose 2 cm.
    st.run(0.2);
    GIANT_CHECK(st.filling.writes() == 0 && st.pool()->level == first);
    st.run(1.8);
    pool = st.pool();
    GIANT_CHECK(st.filling.writes() >= 1 && st.filling.writes() <= 2);
    // 2 mm/s on a clock ten times as fast: 2 cm a second (less as it widens).
    GIANT_CHECK(pool->level >= first + 0.02f && pool->level < first + 0.045f);
    // The lake left is the scene's and the physics' alike.
    GIANT_CHECK(st.physics.water_left().size() == 1 && st.physics.water_left()[0] == *pool);
    // Half a minute on: higher and wider, never over where it spills.
    st.run(30.0);
    pool = st.pool();
    GIANT_CHECK(pool->level > first + 0.3f && pool->level <= 0.0f);
    GIANT_CHECK(area_of(pool->outline) > area0 * 1.1);
    GIANT_CHECK(!world::shore_crosses_itself(pool->outline));
    GIANT_CHECK(st.filling.writes() <= 4 * 31 + 1);
    // To the brim (the flat ground at 0) within a few minutes, and no further; then let be.
    st.run(300.0);
    pool = st.pool();
    GIANT_CHECK(st.filling.filling() == 0);
    GIANT_CHECK(std::abs(pool->level) < 0.011f);
    const std::vector<world::Water> only{*pool};
    GIANT_CHECK(world::water_at(only, 136.0, 128.0).has_value());
    GIANT_CHECK(world::water_at(only, 141.0, 128.0).has_value());  // (dry when left: 2 m under)
    GIANT_CHECK(!world::water_at(only, 150.0, 128.0).has_value()); // the flat ground beyond
    GIANT_CHECK(!world::water_at(only, 120.0, 128.0).has_value()); // the lake's own
    const u64 writes = st.filling.writes();
    const world::Water full = *pool;
    st.run(5.0);
    GIANT_CHECK(st.filling.writes() == writes && *st.pool() == full);
}

GIANT_TEST("lakes filling: over a saddle it fills the dry crater beyond before it rises on; two "
           "craters each with water rise to the saddle between them; the scene's own water in the "
           "way is as high as it goes") {
    {
        // Water in the west crater only: up to the saddle, waiting there while the east one
        // fills, then both as one lake to the brim.
        Stage st(0.002, 64, 1.0f, 8.0, true);
        const float saddle = static_cast<float>(*st.scene.terrain.height_at(143.0, 128.0));
        GIANT_CHECK(saddle < -0.3f && saddle > -2.5f);
        GIANT_CHECK(st.filling.filling() == 1);
        const world::Water* pool = st.pool();
        GIANT_CHECK(pool != nullptr);
        if (pool == nullptr) return;
        const std::vector<world::Water> left{*pool};
        GIANT_CHECK(!world::water_at(left, 150.0, 128.0).has_value());
        double waited = 0.0, last = static_cast<double>(pool->level);
        bool over = false;
        for (int second = 0; second < 900 && st.filling.filling() == 1; ++second) {
            st.run(1.0);
            const double now = static_cast<double>(st.pool()->level);
            GIANT_CHECK(now >= last);
            if (!over && now > static_cast<double>(saddle) - 0.15 && now == last) {
                waited += 1.0; // (standing at the saddle: the crater beyond is filling)
            }
            over = over || now > static_cast<double>(saddle) + 0.15;
            last = now;
        }
        std::printf("[info] lakes filling: saddle at %.2f m, waited there %.0f s, full at %.2f m\n",
                    static_cast<double>(saddle), waited, last);
        GIANT_CHECK(waited >= 3.0 && over);
        GIANT_CHECK(st.filling.filling() == 0 && std::abs(last) < 0.011);
        const std::vector<world::Water> full{*st.pool()};
        GIANT_CHECK(world::water_at(full, 136.0, 128.0).has_value());
        GIANT_CHECK(world::water_at(full, 150.0, 128.0).has_value());
        GIANT_CHECK(!world::shore_crosses_itself(full[0].outline));
    }
    {
        // Water in both, under the saddle: two lakes, each raised in its turn, each to the saddle.
        Stage st(0.002, 64, 1.0f, 8.0, true, true);
        const float saddle = static_cast<float>(*st.scene.terrain.height_at(143.0, 128.0));
        GIANT_CHECK(st.physics.water_left().size() == 2 && st.filling.filling() == 2);
        st.run(2.0);
        GIANT_CHECK(st.filling.writes() >= 2 && st.filling.writes() <= 8);
        st.run(600.0);
        GIANT_CHECK(st.filling.filling() == 0);
        const world::Water* a = st.pool("lake pool 1");
        const world::Water* b = st.pool("lake pool 2");
        GIANT_CHECK(a != nullptr && b != nullptr);
        if (a == nullptr || b == nullptr) return;
        GIANT_CHECK(std::abs(a->level - saddle) < 0.3f && std::abs(b->level - saddle) < 0.3f);
        // Each on its own side.
        const std::vector<world::Water> one{*a}, other{*b};
        const bool a_west = world::water_at(one, 136.0, 128.0).has_value();
        GIANT_CHECK(world::water_at(a_west ? one : other, 136.0, 128.0).has_value());
        GIANT_CHECK(!world::water_at(a_west ? one : other, 150.0, 128.0).has_value());
        GIANT_CHECK(world::water_at(a_west ? other : one, 150.0, 128.0).has_value());
        GIANT_CHECK(!world::water_at(a_west ? other : one, 136.0, 128.0).has_value());
    }
    {
        // The scene's own pond in the east crater, standing a metre under the ground: the lake
        // comes over the saddle, rises to the pond's level and no further, and keeps out of it.
        world::Water pond;
        pond.name = "pond";
        pond.level = -1.0f;
        pond.outline = {{151, 124}, {156, 124}, {156, 132}, {151, 132}};
        Stage st(0.002, 64, 1.0f, 8.0, true, false, &pond);
        const float saddle = static_cast<float>(*st.scene.terrain.height_at(143.0, 128.0));
        GIANT_CHECK(st.filling.filling() == 1);
        st.run(900.0);
        const world::Water* pool = st.pool();
        GIANT_CHECK(st.filling.filling() == 0 && pool != nullptr);
        if (pool == nullptr) return;
        // (The saddle as the window's squares have it: a little under the terrain's own.)
        GIANT_CHECK(std::abs(pool->level - saddle) < 0.2f && pool->level > -1.0f);
        const std::vector<world::Water> only{*pool};
        GIANT_CHECK(world::water_at(only, 136.0, 128.0).has_value());
        GIANT_CHECK(!world::water_at(only, 153.0, 128.0).has_value());
    }
}

GIANT_TEST("lakes filling: a save in between does not hold the lake, stopping takes it out, and "
           "one its author changed is let be") {
    {
        Stage st(0.002);
        st.run(5.0);
        const world::Water raised = *st.pool();
        GIANT_CHECK(raised.level > -1.95f);
        {
            const PhysicsState::GroundAsSaved as_saved(&st.physics, st.scene);
            GIANT_CHECK(st.scene.water.size() == 1 && st.pool() == nullptr);
            // (Running on meanwhile changes nothing: tried again after.)
            st.run(1.0);
            GIANT_CHECK(st.scene.water.size() == 1);
        }
        GIANT_CHECK(st.pool() != nullptr && *st.pool() == raised);
        st.run(2.0);
        GIANT_CHECK(st.pool()->level > raised.level && st.filling.filling() == 1);
        // A new dent in the lake wakes a window: the lake waits (the window would sleep at
        // once were the scene's water changed under it), and fills on when it sleeps.
        const world::Water before = *st.pool();
        std::vector<PhysicsState::DentMark> dents{press(st.scene, 110.0, 100.0, 2.0, 0.5f)};
        st.wake.update(st.scene, dents, {}, 0.05, true);
        GIANT_CHECK(st.wake.awake());
        for (int frame = 0; frame < 40; ++frame) {
            st.wake.update(st.scene, {}, {}, 0.05, true);
            st.filling.update(st.scene, st.physics, 0.05, true, st.wake.awake());
        }
        GIANT_CHECK(st.wake.awake() && *st.pool() == before && st.filling.filling() == 1);
        st.run(2.0);
        GIANT_CHECK(st.pool()->level > before.level);
        // Stopped: gone from the scene, and forgotten.
        st.physics.set_simulating(false);
        st.physics.restore_ground(st.scene);
        st.filling.update(st.scene, st.physics, 0.05, false);
        GIANT_CHECK(st.scene.water.size() == 1 && st.filling.filling() == 0);
    }
    {
        // Stopped and started with no frame between (a game loaded does): the run before's
        // rise is forgotten, not written onto a lake of the same name left in the new run.
        Stage st(0.002);
        st.run(2.0);
        GIANT_CHECK(st.filling.filling() == 1);
        const world::Water was = *st.pool();
        st.physics.set_simulating(false);
        st.physics.restore_ground(st.scene);
        st.physics.set_simulating(true);
        st.physics.leave_water(st.scene, {was});
        st.filling.update(st.scene, st.physics, 0.05, true);
        GIANT_CHECK(st.filling.filling() == 0);
        for (int frame = 0; frame < 40; ++frame) st.filling.update(st.scene, st.physics, 0.05, true);
        GIANT_CHECK(st.pool() != nullptr && *st.pool() == was);
    }
    {
        // Its author renames it: the scene's own from then.
        Stage st(0.002);
        st.run(1.0);
        world::Water* pool = const_cast<world::Water*>(st.pool());
        GIANT_CHECK(pool != nullptr);
        if (pool == nullptr) return;
        pool->name = "my pond";
        const world::Water mine = *pool;
        st.run(5.0);
        GIANT_CHECK(st.filling.filling() == 0 && st.physics.water_left().empty());
        GIANT_CHECK(st.scene.water.back() == mine);
    }
    {
        // Turned off: as left.
        Stage st(0.002);
        LakesFilling::Settings off;
        off.on = false;
        st.filling.set_settings(off);
        const world::Water left = *st.pool();
        st.run(5.0);
        GIANT_CHECK(*st.pool() == left && st.filling.filling() == 0);
    }
}

GIANT_TEST("lakes filling: raising a wide lake on the widest window takes a few milliseconds") {
    Stage st(0.002, 512, 0.5f, 60.0); // a crater 120 m across in a window of 256 m
    std::printf("[info] lakes filling: the window slept (leave) in %.1f ms\n", st.left_ms);
    GIANT_CHECK(st.left_ms < 2000.0); // (65 ms here; a loaded runner is far slower)
    {
        Stage still(0.0, 512, 0.5f, 60.0);
        std::printf("[info] lakes filling: (not rising: %.1f ms)\n", still.left_ms);
    }
    GIANT_CHECK(st.filling.filling() == 1);
    double worst = 0.0;
    u64 writes = 0;
    for (int frame = 0; frame < 400; ++frame) {
        const auto t0 = std::chrono::steady_clock::now();
        st.filling.update(st.scene, st.physics, 0.05, true);
        const double ms =
            std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
        if (st.filling.writes() != writes) {
            worst = std::max(worst, ms);
            writes = st.filling.writes();
        }
    }
    std::printf("[info] lakes filling: %llu raised, the slowest in %.1f ms\n",
                static_cast<unsigned long long>(writes), worst);
    GIANT_CHECK(writes > 10);
    GIANT_CHECK(worst < 1000.0); // (5 ms in a debug build with sanitizers; a loaded runner is far slower)
}

GIANT_TEST("lakes filling: get_physics's moving_water tells of the window awake, then of the lake it left rising") {
    // Awake: a crater struck by the lake.
    world::Scene scene = lake_scene();
    PhysicsState physics;
    physics.set_simulating(true);
    WaterWake wake;
    LakesFilling filling;
    RiverBelow below;
    EditorState state;
    state.water_wake = &wake;
    state.lakes_filling = &filling;
    state.river_below = &below;
    std::vector<PhysicsState::DentMark> dents{press(scene, 136.0, 128.0, 8.0, 3.0f)};
    wake.update(scene, dents, {}, 0.1, true);
    ai::Json told = moving_water_json(state);
    GIANT_CHECK(told["awake"] == true && told["wakes"] == 1 && told["lakes_left"] == 0 && told["filling"] == 0);
    GIANT_CHECK(told["still_seconds"] == 0.0 && told["mud"].get<float>() > 0.0f); // (a dent struck in it stirs mud)
    GIANT_CHECK(told["running"].is_null() && told["river_below"].is_null()); // (woken by a lake: no river leaves it)
    // Asleep, a lake left rising.
    Stage st(0.002);
    state.water_wake = &st.wake;
    state.lakes_filling = &st.filling;
    told = moving_water_json(state);
    GIANT_CHECK(told["awake"] == false && told["wakes"] == 1 && told["lakes_left"] == 1 && told["filling"] == 1);
    GIANT_CHECK(told["still_seconds"] == 0.0 && told["mud"] == 0.0 && told["raises"] == 0);
    st.run(30.0);
    GIANT_CHECK(moving_water_json(state)["raises"].get<u64>() >= 1);
    // None to tell of.
    state.water_wake = nullptr;
    GIANT_CHECK(moving_water_json(state).is_null());
}
