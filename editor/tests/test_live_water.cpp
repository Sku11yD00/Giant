// Live water in the editor (src/water_wake.h, piece 3a): an edit to a lake
// or a river wakes the water round what changed; it moves to its new shape
// from the water as it was, and bakes (settle_water) once it lies still.
#include "../src/editor_commands.h"
#include "../src/mesh_library.h"
#include "../src/water_wake.h"
#include "water_surface.h"

#include "giant/core/jobs.h"
#include "giant_test.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <memory>

using namespace giant;
using namespace giant::editor;
using ai::Json;

namespace {

// Ground rising east, a metre every 32 (0 at x 0, 8 at x 256), over 4 x 4
// tiles, between banks 6 m higher (z under 64 and from 192); a lake at 2 m
// whose outline runs to x 200 (its shore where the ground rises over it,
// x 64), its sides the banks.
world::Scene slope_scene() {
    world::Scene scene;
    scene.terrain.set_samples(64);
    for (i32 tz = 0; tz < 4; ++tz) {
        for (i32 tx = 0; tx < 4; ++tx) {
            world::Terrain::Heights h(64 * 64);
            for (u32 j = 0; j < 64; ++j) {
                for (u32 i = 0; i < 64; ++i) {
                    const i32 z = tz * 64 + static_cast<i32>(j);
                    h[j * 64 + i] = static_cast<float>((tx * 64 + static_cast<i32>(i)) / 32.0) + (z < 64 || z >= 192 ? 6.0f : 0.0f);
                }
            }
            scene.terrain.set({tx, tz}, std::move(h));
        }
    }
    world::Water lake;
    lake.name = "lake";
    lake.kind = world::WaterKind::lake;
    lake.level = 2.0f;
    lake.outline = {{0, 64}, {200, 64}, {200, 192}, {0, 192}};
    scene.water.push_back(lake);
    return scene;
}

WaterWake::Settings small_window() {
    WaterWake::Settings s;
    s.cells = 64;
    s.spacing = 4.0f;
    return s;
}

usize cell_at(const WaterWake& wake, double x, double z) {
    const double s = static_cast<double>(wake.grid()->spacing());
    return wake.grid()->cell(static_cast<u32>((x - wake.origin().x) / s), static_cast<u32>((z - wake.origin().z) / s));
}

// The editor's frames: the window's water moved on by the CPU's solver in the GPU's place, read back.
struct Run {
    world::Scene& scene;
    WaterWake& wake;
    sim::PhysicsWorld& physics;
    std::unique_ptr<ShallowWater> solver;
    u64 start = 0;
    u64 hold_version = 0;
    void frames(double seconds, double frame = 0.1) {
        for (double t = 0.0; t < seconds; t += frame) {
            render::WaterSimSurface surface;
            const bool read = wake.awake() && solver && start == wake.input().start;
            if (read && wake.input().hold_version != hold_version) { // (holds moved: uploaded, as the GPU's are)
                hold_version = wake.input().hold_version;
                if (wake.input().hold.size() == solver->hold().size()) solver->hold().assign(wake.input().hold.begin(), wake.input().hold.end());
            }
            if (read) {
                const float dt = solver->settings().max_courant * solver->spacing() / wake.input().max_speed;
                // (The seconds the wake asked for: an edit's water runs faster than real time.)
                const double run = wake.input().seconds;
                for (double done = 0.0; done < run; done += static_cast<double>(dt)) solver->step(dt);
                surface = surface_of_grid(*solver, start);
            }
            wake.float_on(physics, read ? &surface : nullptr);
            wake.update(scene, {}, {}, 0.0, false);
            wake.follow_edits(scene, frame, false, read ? &surface : nullptr);
            if (wake.awake() && wake.input().start != start) { // (woken again: from its start)
                solver = std::make_unique<ShallowWater>(*wake.grid());
                start = wake.input().start;
                hold_version = wake.input().hold_version;
            }
        }
    }
    double level_at(double x, double z) const {
        const usize c = cell_at(wake, x, z);
        return wake.origin().y + static_cast<double>(solver->bed()[c] + solver->depth()[c]);
    }
};

} // namespace

GIANT_TEST("live water: a long river's window is the same looked up on every worker as on one thread") {
    world::Scene scene = slope_scene();
    world::Water river;
    river.name = "river";
    river.kind = world::WaterKind::river;
    river.path = {{10.0, 20.0, 12.0f, 9.0f}, {150.0, 120.0, 20.0f, 5.0f}, {240.0, 230.0, 30.0f, 1.0f}};
    scene.water.push_back(river);
    std::vector<world::Water> before = scene.water;
    before[0].level = 3.0f;
    before[1].path[1].x += 30.0;
    const auto box = WaterWake::edited(before, scene.water);
    GIANT_CHECK(box.has_value());
    if (!box) return;
    WaterWake alone, shared;
    alone.set_settings(small_window()); // (of one spacing: woken again in the same window below)
    shared.set_settings(small_window());
    JobSystem jobs{3};
    shared.set_jobs(&jobs);
    GIANT_CHECK(alone.wake_edit(scene, before, *box, nullptr) && shared.wake_edit(scene, before, *box, nullptr));
    usize wet = 0;
    for (const float d : alone.grid()->depth()) wet += d > 0.0f ? 1u : 0u;
    GIANT_CHECK(wet > 500);
    // (To the bit: a cell held at nothing holds no number.)
    const auto same = [](const std::vector<float>& a, const std::vector<float>& b) {
        return std::ranges::equal(a, b, [](float p, float q) { return std::bit_cast<u32>(p) == std::bit_cast<u32>(q); });
    };
    const ShallowWater& one = *alone.grid();
    const ShallowWater& many = *shared.grid();
    GIANT_CHECK(same(one.bed(), many.bed()) && same(one.depth(), many.depth()));
    GIANT_CHECK(same(one.hold(), many.hold()) && same(one.hold_rate(), many.hold_rate()));
    GIANT_CHECK(one.settings().roughness == many.settings().roughness);
    // Woken again in the same window by what moves: the river drawn back, so that some of it drains.
    std::vector<world::Water> next = scene.water;
    next[1].path[1].x -= 25.0;
    next[1].path[1].width = 8.0f;
    world::Scene moved = scene;
    moved.water = next;
    const auto again = WaterWake::edited(scene.water, next);
    GIANT_CHECK(again.has_value());
    if (!again) return;
    const render::WaterSimSurface from_one = surface_of_grid(one, alone.input().start), from_many = surface_of_grid(many, shared.input().start);
    const u32 across = one.width();
    const double corner = alone.origin().x;
    GIANT_CHECK(alone.wake_edit(moved, scene.water, *again, &from_one) && shared.wake_edit(moved, scene.water, *again, &from_many));
    GIANT_CHECK(alone.grid()->width() == across && alone.origin().x == corner);
    const ShallowWater& one_now = *alone.grid();
    const ShallowWater& many_now = *shared.grid();
    usize drains = 0;
    for (usize c = 0; c < one_now.cells(); ++c) drains += one_now.hold()[c] == one_now.bed()[c] && one_now.depth()[c] > 0.0f ? 1u : 0u;
    GIANT_CHECK(drains > 20);
    GIANT_CHECK(same(one_now.depth(), many_now.depth()) && same(one_now.hold(), many_now.hold()) && same(one_now.hold_rate(), many_now.hold_rate()));
}

GIANT_TEST("live water: what an edit changed is boxed; a look, a removal, the sea and the recipe's water are not") {
    const world::Scene scene = slope_scene();
    std::vector<world::Water> after = scene.water;
    after[0].level = 3.0f;
    const auto box = WaterWake::edited(scene.water, after);
    GIANT_CHECK(box && box->x0 == 0.0 && box->x1 == 200.0 && box->z0 == 64.0 && box->z1 == 192.0 && box->body == 0);
    // Moved east: both where it was and where it is now.
    after = scene.water;
    for (world::WaterPoint& p : after[0].outline) p.x += 100.0;
    const auto moved = WaterWake::edited(scene.water, after);
    GIANT_CHECK(moved && moved->x0 == 0.0 && moved->x1 == 300.0);
    // A look only; removed; nothing live.
    after = scene.water;
    after[0].color = {0.5f, 0.5f, 0.5f};
    after[0].waves = 3.0f;
    GIANT_CHECK(!WaterWake::edited(scene.water, after));
    GIANT_CHECK(!WaterWake::edited(scene.water, std::vector<world::Water>{}));
    // The sea and the ground recipe's own: nothing live either.
    after = scene.water;
    after[0].from_recipe = true;
    after[0].level = 3.0f;
    GIANT_CHECK(!WaterWake::edited(scene.water, after));
    world::Water sea;
    sea.name = "sea";
    sea.kind = world::WaterKind::sea;
    after = scene.water;
    after.push_back(sea);
    GIANT_CHECK(!WaterWake::edited(scene.water, after));
    // Added: it.
    world::Water pond = scene.water[0];
    pond.name = "pond";
    pond.outline = {{220, 0}, {240, 0}, {240, 20}};
    after = scene.water;
    after.push_back(pond);
    const auto added = WaterWake::edited(scene.water, after);
    GIANT_CHECK(added && added->x0 == 220.0 && added->x1 == 240.0 && added->body == 1);
}

GIANT_TEST("live water: a lake raised in the editor climbs its shore from where it stood, held at its new "
           "level where it was; still and left alone it bakes, and nothing wakes for the bake") {
    JobSystem jobs(2);
    sim::PhysicsWorld physics(jobs);
    WaterWake wake;
    wake.set_settings(small_window());
    MeshLibrary meshes{nullptr};
    EditorState state;
    state.meshes = &meshes;
    state.scene = slope_scene();
    state.water_wake = &wake;
    ai::CommandRegistry commands;
    register_scene_commands(commands, state);
    register_water_commands(commands, state);
    world::Scene& scene = state.scene;
    Run run{scene, wake, physics, nullptr, 0};
    run.frames(0.3);
    GIANT_CHECK(!wake.awake()); // (nothing edited)
    scene.water[0].level = 3.0f;  // its shore from x 64 to x 96
    run.frames(0.1);
    GIANT_CHECK(wake.editing() && wake.edit_wakes() == 1);
    if (!wake.editing()) return;
    // Started as it stood: 0.75 m deep at x 40 (ground 1.25), dry at x 80 (ground 2.5).
    const ShallowWater& g = *wake.grid();
    const usize wet = cell_at(wake, 40.0, 128.0), flood = cell_at(wake, 80.0, 128.0);
    GIANT_CHECK(std::fabs(g.depth()[wet] - (2.0f - (g.bed()[wet] + static_cast<float>(wake.origin().y)))) < 1e-4f);
    GIANT_CHECK(g.depth()[flood] == 0.0f);
    // Held at its new level where it was water before; the new shore free to fill.
    GIANT_CHECK(std::fabs(static_cast<double>(g.hold()[wet]) + wake.origin().y - 3.0) < 1e-5 && g.hold_rate()[wet] > 0.0f);
    GIANT_CHECK(g.hold_rate()[flood] == 0.0f);
    // It runs on the editor's clock, the game's standing still.
    GIANT_CHECK(wake.input().on && wake.input().seconds > 0.0);
    // Some seconds later the water has climbed the shore to about the new level.
    run.frames(20.0);
    GIANT_CHECK(run.level_at(80.0, 128.0) > 2.9);
    // Still, and nothing edited: ready, then baked by settle_water (no lake left: the lake covers it).
    for (int k = 0; k < 200 && wake.editing() && !wake.ready_to_bake(); ++k) run.frames(0.1);
    GIANT_CHECK(wake.ready_to_bake());
    ai::CommandResult r = commands.execute("settle_water", Json::object(), {});
    GIANT_CHECK(r.ok && r.value["lakes"].empty() && !wake.awake() && wake.bakes() == 1);
    GIANT_CHECK(!commands.execute("settle_water", Json::object(), {}).ok); // (nothing moving)
    run.frames(1.0);
    GIANT_CHECK(!wake.awake()); // (the bake is no edit)
}

GIANT_TEST("live water: water an edit leaves in a hollow is baked as a lake, one undo step; undone, nothing wakes") {
    world::Scene scene = slope_scene();
    // A hollow 2 m deep at x 150 (ground there 4.7 m): outside the lake's water.
    for (i32 tz = 1; tz < 3; ++tz) {
        world::Terrain::Heights h = *scene.terrain.find({2, tz});
        for (u32 j = 0; j < 64; ++j) {
            for (u32 i = 16; i < 32; ++i) h[j * 64 + i] -= 2.0f;
        }
        scene.terrain.set({2, tz}, std::move(h));
    }
    JobSystem jobs(2);
    sim::PhysicsWorld physics(jobs);
    WaterWake wake;
    wake.set_settings(small_window());
    MeshLibrary meshes{nullptr};
    EditorState state;
    state.meshes = &meshes;
    state.scene = scene;
    state.water_wake = &wake;
    ai::CommandRegistry commands;
    register_scene_commands(commands, state);
    register_water_commands(commands, state);
    Run run{state.scene, wake, physics, nullptr, 0};
    run.frames(0.2);
    // The lake raised over the hollow (5.5 m: it reaches x 176), then lowered back to 2 m: the hollow
    // keeps what ran into it (to its west rim, about 4.47 m).
    GIANT_CHECK(commands.execute("set_water", {{"name", "lake"}, {"level", 5.5}}, {}).ok);
    run.frames(30.0);
    GIANT_CHECK(wake.editing());
    GIANT_CHECK(commands.execute("set_water", {{"name", "lake"}, {"level", 2.0}}, {}).ok);
    for (int k = 0; k < 2400 && wake.editing() && !wake.ready_to_bake(); ++k) run.frames(0.1);
    GIANT_CHECK(wake.ready_to_bake());
    const usize bodies = state.scene.water.size();
    const ai::CommandResult r = commands.execute("settle_water", Json::object(), {});
    GIANT_CHECK(r.ok && r.value["lakes"].size() == 1 && state.scene.water.size() == bodies + 1);
    if (state.scene.water.size() == bodies + 1) {
        const world::Water& pool = state.scene.water.back();
        GIANT_CHECK(world::water_at(std::span(&pool, 1), 150.0, 128.0).has_value());
        GIANT_CHECK(!world::water_at(std::span(&pool, 1), 40.0, 128.0).has_value());
        GIANT_CHECK(pool.level > 4.3f && pool.level < 4.5f); // (to its west rim)
    }
    // (The sheet still draining down the bank the lake drew back from is not left as lakes.)
    run.frames(1.0);
    GIANT_CHECK(!wake.awake()); // (the bake is no edit)
    // Undone: the lake gone again, and nothing wakes for a removal.
    GIANT_CHECK(commands.execute("undo", Json::object(), {}).ok && state.scene.water.size() == bodies);
    run.frames(1.0);
    GIANT_CHECK(!wake.awake());
}

GIANT_TEST("live water: off, simulating, too wide an edit, or another scene: nothing moves; edits close "
           "together wake it again from what was moving") {
    world::Scene scene = slope_scene();
    JobSystem jobs(2);
    sim::PhysicsWorld physics(jobs);
    WaterWake wake;
    WaterWake::Settings s = small_window();
    s.live_edits = false;
    wake.set_settings(s);
    Run run{scene, wake, physics, nullptr, 0};
    run.frames(0.2);
    scene.water[0].level = 3.0f;
    run.frames(0.5);
    GIANT_CHECK(!wake.awake());
    s.live_edits = true;
    wake.set_settings(s);
    // Simulating: an edit is the game's (nothing live).
    scene.water[0].level = 2.5f;
    wake.follow_edits(scene, 0.1, true, nullptr);
    GIANT_CHECK(!wake.awake());
    // Too wide (5 km at 4 m cells is past 512 of them): the new shape stands at once.
    scene.water[0].outline[1].x = 5000.0;
    scene.water[0].outline[2].x = 5000.0;
    run.frames(0.3);
    GIANT_CHECK(!wake.awake());
    scene.water[0].outline[1].x = 200.0; // (put back: as wide an edit again)
    scene.water[0].outline[2].x = 200.0;
    run.frames(0.3);
    GIANT_CHECK(!wake.awake());
    scene.water[0].level = 2.55f;
    run.frames(0.3);
    GIANT_CHECK(wake.editing());
    // A lake's level dragged on: its held cells follow, nothing woken again.
    const u64 woken = wake.edit_wakes();
    run.frames(2.0);
    scene.water[0].level = 2.6f;
    run.frames(0.1);
    scene.water[0].level = 2.7f;
    run.frames(0.1);
    GIANT_CHECK(wake.edit_wakes() == woken && wake.editing() && !wake.edit_waiting());
    // Its outline dragged on: woken again no sooner than k_rewake_seconds, from what was moving (its
    // surface), in the same window.
    const DVec3 at = wake.origin();
    scene.water[0].outline[1].x = 204.0;
    run.frames(0.1);
    scene.water[0].outline[2].x = 204.0;
    run.frames(0.1);
    GIANT_CHECK(wake.edit_wakes() == woken + 1);
    run.frames(0.3);
    GIANT_CHECK(wake.edit_wakes() == woken + 2 && wake.editing());
    GIANT_CHECK(wake.origin().x == at.x && wake.origin().z == at.z);
    // Played: the edit's water is the scene's again.
    wake.update(scene, {}, {}, 0.1, true);
    GIANT_CHECK(!wake.awake());
    // Another scene: what it has is seen, nothing wakes.
    world::Scene other = slope_scene();
    other.water[0].level = 2.2f;
    wake.follow_edits(other, 0.1, false, nullptr);
    GIANT_CHECK(!wake.awake());
}

GIANT_TEST("live water: switched by command; no bake while it moves, an edit waits or for another scene; "
           "a lake taken away or drawn in drains, an added one fills; no wake for stopping play") {
    JobSystem jobs(2);
    sim::PhysicsWorld physics(jobs);
    WaterWake wake;
    WaterWake::Settings s = small_window();
    s.on = false;
    wake.set_settings(s);
    MeshLibrary meshes{nullptr};
    EditorState state;
    state.meshes = &meshes;
    state.scene = slope_scene();
    state.water_wake = &wake;
    ai::CommandRegistry commands;
    register_scene_commands(commands, state);
    register_water_commands(commands, state);
    world::Scene& scene = state.scene;
    Run run{scene, wake, physics, nullptr, 0};
    // Switched on by command: the moving water with it.
    ai::CommandResult r = commands.execute("set_live_water", {{"on", true}, {"edit_pull", 2.0}}, {});
    GIANT_CHECK(r.ok && wake.settings().on && wake.settings().live_edits && wake.settings().edit_pull == 2.0f);
    r = commands.execute("get_live_water", Json::object(), {});
    GIANT_CHECK(r.ok && r.value["on"] == true && r.value["moving"] == false);
    run.frames(0.2);
    // Its shore drawn in (x 200 to 120): it wakes; its water within is held at its level.
    scene.water[0].outline[1].x = 120.0;
    scene.water[0].outline[2].x = 120.0;
    run.frames(0.1);
    GIANT_CHECK(wake.editing());
    if (!wake.editing()) return;
    GIANT_CHECK(wake.grid()->hold_rate()[cell_at(wake, 40.0, 128.0)] > 0.0f); // (still its water: held)
    // Moving: no bake yet, and none while an edit waits.
    GIANT_CHECK(!commands.execute("settle_water", Json::object(), {}).ok);
    r = commands.execute("get_live_water", Json::object(), {});
    GIANT_CHECK(r.ok && r.value["moving"] == true);
    // A pond added on dry ground at x 150 (ground 4.7): it fills from nothing to about its level.
    world::Water pond = scene.water[0];
    pond.name = "pond";
    pond.level = 5.5f;
    pond.outline = {{136, 100}, {164, 100}, {164, 156}, {136, 156}};
    scene.water.push_back(pond);
    run.frames(0.05);
    GIANT_CHECK(!commands.execute("settle_water", Json::object(), {}).ok); // (an edit waits, or it moves)
    run.frames(30.0);
    GIANT_CHECK(wake.editing() && run.level_at(150.0, 128.0) > 5.2);
    // The pond taken away: it drains (its water was there only for it).
    scene.water.pop_back();
    run.frames(30.0);
    GIANT_CHECK(wake.editing() && run.level_at(150.0, 128.0) < 5.0);
    // Another scene's water moving: not baked into this one.
    {
        EditorState other_state;
        other_state.meshes = &meshes;
        other_state.scene = slope_scene();
        other_state.water_wake = &wake;
        ai::CommandRegistry other;
        register_scene_commands(other, other_state);
        register_water_commands(other, other_state);
        const ai::CommandResult o = other.execute("settle_water", Json::object(), {});
        GIANT_CHECK(!o.ok);
    }
    // Played and stopped: the physics' water put back is no edit.
    wake.update(scene, {}, {}, 0.1, true);
    wake.follow_edits(scene, 0.1, true, nullptr);
    GIANT_CHECK(!wake.awake());
    scene.water[0].level = 2.1f; // (as the game left it)
    run.frames(1.0);
    GIANT_CHECK(!wake.awake());
    // Edited again afterwards: it wakes.
    scene.water[0].level = 2.4f;
    run.frames(0.1);
    GIANT_CHECK(wake.editing());
}

GIANT_TEST("live water: a pond taken away inside a lake's outline drains, and goes on draining when "
           "another edit wakes it again; the only body taken away stops it") {
    world::Scene scene = slope_scene();
    // A hollow 2 m deep at x 150 (ground there 4.7 m): inside the lake's outline, over its level.
    for (i32 tz = 1; tz < 3; ++tz) {
        world::Terrain::Heights h = *scene.terrain.find({2, tz});
        for (u32 j = 0; j < 64; ++j) {
            for (u32 i = 16; i < 32; ++i) h[j * 64 + i] -= 2.0f;
        }
        scene.terrain.set({2, tz}, std::move(h));
    }
    JobSystem jobs(2);
    sim::PhysicsWorld physics(jobs);
    WaterWake wake;
    wake.set_settings(small_window());
    Run run{scene, wake, physics, nullptr, 0};
    run.frames(0.2);
    world::Water pond = scene.water[0];
    pond.name = "pond";
    pond.level = 4.0f;
    pond.outline = {{136, 100}, {164, 100}, {164, 156}, {136, 156}};
    scene.water.push_back(pond);
    run.frames(30.0);
    GIANT_CHECK(wake.editing() && run.level_at(150.0, 128.0) > 3.8);
    // Taken away, then the lake's level nudged a moment later (woken again before it has drained).
    scene.water.pop_back();
    run.frames(0.3);
    scene.water[0].outline[1].x = 204.0;
    scene.water[0].outline[2].x = 204.0;
    run.frames(0.3);
    run.frames(60.0);
    // Drained to its ground (2.69 m there), a film at most.
    GIANT_CHECK(wake.editing() && run.level_at(150.0, 128.0) < 2.8);
    // The pond again, then the only bodies taken away while it moves: it stops, nothing to bake.
    scene.water.push_back(pond);
    run.frames(5.0);
    GIANT_CHECK(wake.editing());
    scene.water.clear();
    run.frames(0.5);
    GIANT_CHECK(!wake.awake());
}

GIANT_TEST("live water: windows up to the most cells wake at the spacing they are given or made") {
    world::Scene scene = slope_scene();
    for (u32 cells : {496u, 504u, 512u}) {
        WaterWake wake;
        WaterWake::Settings s;
        s.cells = cells;
        s.spacing = 0.0f;
        wake.set_settings(s);
        int woke = 0, tried = 0;
        for (double wide = 250.0; wide <= 1400.0; wide += 50.0) {
            world::Scene edit = scene;
            const auto before = edit.water;
            edit.water[0].outline[1].x = wide;
            edit.water[0].outline[2].x = wide;
            const auto box = WaterWake::edited(before, edit.water);
            ++tried;
            if (box && wake.wake_edit(edit, before, *box, nullptr)) ++woke;
        }
        GIANT_CHECK(woke == tried);
    }
}

GIANT_TEST("live water: an edit far from what moves wakes its own window; one near shares it") {
    using Box = WaterWake::EditBox;
    // Overlapping, or within 32 m / a quarter of the larger side: near.
    GIANT_CHECK(WaterWake::near_edit(Box{0, 0, 100, 100}, Box{50, 50, 150, 150}));
    GIANT_CHECK(WaterWake::near_edit(Box{0, 0, 100, 100}, Box{130, 0, 160, 100}));
    GIANT_CHECK(WaterWake::near_edit(Box{0, 0, 400, 400}, Box{490, 0, 500, 10})); // (a quarter of 400)
    GIANT_CHECK(!WaterWake::near_edit(Box{0, 0, 100, 100}, Box{140, 0, 160, 100}));
    GIANT_CHECK(!WaterWake::near_edit(Box{0, 0, 40, 40}, Box{1000, 1000, 1040, 1040}));
    GIANT_CHECK(!WaterWake::near_edit(Box{1000, 1000, 1040, 1040}, Box{0, 0, 40, 40}));

    world::Scene scene = slope_scene();
    JobSystem jobs(2);
    sim::PhysicsWorld physics(jobs);
    WaterWake wake;
    wake.set_settings(small_window());
    Run run{scene, wake, physics, nullptr, 0};
    run.frames(0.2);
    // A pond made on the south bank (high ground): a window over it.
    const auto pond = [](const char* name, double x, double z, float level) {
        world::Water w;
        w.name = name;
        w.kind = world::WaterKind::lake;
        w.level = level;
        w.outline = {{x, z}, {x + 24, z}, {x + 24, z + 24}, {x, z + 24}};
        return w;
    };
    scene.water.push_back(pond("near", 4, 4, 8.0f));
    run.frames(0.3);
    GIANT_CHECK(wake.editing() && wake.grid()->width() == 64);
    // Another on the north bank's far corner while it still moves: far (some 170 m off), so a window
    // of its own, not one stretched over both (that one would start west of the first pond).
    scene.water.push_back(pond("far", 200, 200, 14.0f));
    run.frames(0.3);
    GIANT_CHECK(wake.editing() && wake.grid()->width() == 64);
    GIANT_CHECK(wake.origin().x > 28.0 && wake.origin().z > 28.0);
    // A third beside it: near, woken again in the same window (it fits), not one of its own.
    const DVec3 far_at = wake.origin();
    const u64 woken = wake.edit_wakes();
    scene.water.push_back(pond("beside", 170, 200, 14.0f));
    run.frames(0.3);
    GIANT_CHECK(wake.editing() && wake.edit_wakes() > woken);
    GIANT_CHECK(wake.origin().x == far_at.x && wake.origin().z == far_at.z);
    // The first pond taken away while these move: far, so simply gone (nothing woken to drain it), and
    // what moves goes on in its window.
    const u64 woken_again = wake.edit_wakes();
    scene.water.erase(scene.water.begin() + 1);
    run.frames(0.3);
    GIANT_CHECK(wake.editing() && wake.edit_wakes() == woken_again && wake.origin().x == far_at.x);
}

GIANT_TEST("live water: ground dug beside a lake wakes it and the lake runs into the hole; ground edited far "
           "from water, or while playing, wakes nothing") {
    world::Scene scene = slope_scene();
    scene.terrain.set({10, 10}, world::Terrain::Heights(64 * 64, 1.0f)); // (far from any water)
    JobSystem jobs(2);
    sim::PhysicsWorld physics(jobs);
    WaterWake wake;
    wake.set_settings(small_window());
    Run run{scene, wake, physics, nullptr, 0};
    run.frames(0.2);
    GIANT_CHECK(!wake.awake());
    // Far ground raised: nothing.
    (*scene.terrain.modify({10, 10}))[0] = 3.0f;
    run.frames(0.3);
    GIANT_CHECK(!wake.awake() && wake.edit_wakes() == 0);
    // A channel dug into the south bank from the lake's shallows (x 30 to 50, the bank's ground 7 m up,
    // down to 0 from z 30 to the lake at 64): outside the lake's outline, dry, until the lake runs in.
    {
        world::Terrain::Heights& h = *scene.terrain.modify({0, 0});
        for (u32 j = 30; j < 64; ++j) {
            for (u32 i = 30; i <= 50; ++i) h[j * 64 + i] = 0.0f;
        }
    }
    run.frames(0.3);
    GIANT_CHECK(wake.editing() && wake.edit_wakes() == 1);
    run.frames(15.0);
    GIANT_CHECK(run.level_at(40.0, 45.0) > 1.0); // (water in the channel, the lake's level 2 drawing it)
    GIANT_CHECK(run.level_at(40.0, 45.0) < 2.2);
    // Played: the game's ground moves (a stomp), and stopping is no ground edit.
    wake.follow_edits(scene, 0.1, true, nullptr);
    (*scene.terrain.modify({1, 0}))[5] = 0.5f;
    wake.update(scene, {}, {}, 0.1, true);
    GIANT_CHECK(!wake.awake());
    const u64 woken = wake.edit_wakes();
    for (int k = 0; k < 6; ++k) wake.follow_edits(scene, 0.1, false, nullptr);
    GIANT_CHECK(wake.edit_wakes() == woken && !wake.awake());
}

GIANT_TEST("live water: edits waiting together wake as clusters: the last one's and those near it, or those near "
           "what moves; far ones stand at once") {
    using Box = WaterWake::EditBox;
    // Three lakes made all over a map in one quarter second: the last one's window alone.
    std::vector<Box> parts{{0, 0, 80, 80, 1, false}, {1000, 0, 1080, 80, 2, false}, {2000, 0, 2080, 80, 3, false}};
    std::optional<Box> b = WaterWake::gather(parts, nullptr);
    GIANT_CHECK(b && b->x0 == 2000.0 && b->x1 == 2080.0 && b->body == 3);
    // A ground tile beside the first and the first: together (the last one's cluster grows over those near it).
    parts = {{2000, 0, 2080, 80, 3, false}, {0, 0, 80, 80, 1, false}, {90, 0, 154, 64, 1, false}};
    b = WaterWake::gather(parts, nullptr);
    GIANT_CHECK(b && b->x0 == 0.0 && b->x1 == 154.0 && b->body == 1);
    // A chain: each near the next, all gathered.
    parts = {{0, 0, 64, 64, 0, false}, {80, 0, 144, 64, 0, false}, {160, 0, 224, 64, 0, false}};
    b = WaterWake::gather(parts, nullptr);
    GIANT_CHECK(b && b->x0 == 0.0 && b->x1 == 224.0);
    // Moving: those near it join it (its box kept in); far ones alone wake a window of their own.
    const Box moving{0, 0, 100, 100, 5, false};
    parts = {{110, 0, 150, 40, 2, false}, {3000, 0, 3040, 40, 4, false}};
    b = WaterWake::gather(parts, &moving);
    GIANT_CHECK(b && b->x0 == 0.0 && b->x1 == 150.0 && b->body == 2);
    parts = {{3000, 0, 3040, 40, 4, false}};
    b = WaterWake::gather(parts, &moving);
    GIANT_CHECK(b && b->x0 == 3000.0 && b->body == 4);
    // A body taken away near what moves drains with it; far from it, it is simply gone.
    parts = {{20, 20, 40, 40, 0, true}};
    b = WaterWake::gather(parts, &moving);
    GIANT_CHECK(b && b->x0 == 0.0 && b->x1 == 100.0 && b->body == 0 && !b->removal);
    parts = {{3000, 0, 3040, 40, 0, true}};
    GIANT_CHECK(!WaterWake::gather(parts, &moving));
    GIANT_CHECK(!WaterWake::gather({}, &moving) && !WaterWake::gather({}, nullptr));
}

GIANT_TEST("live water: ground edits that are not near water, or only stream in or out, wake nothing; a channel "
           "dug in one stroke is followed past the tiles watched; a dig with a water edit in the same frame "
           "still counts") {
    world::Scene scene = slope_scene();
    JobSystem jobs(2);
    sim::PhysicsWorld physics(jobs);
    WaterWake wake;
    wake.set_settings(small_window());
    Run run{scene, wake, physics, nullptr, 0};
    run.frames(0.2);
    // A pond on the north bank woken: what moves.
    world::Water pond;
    pond.name = "pond";
    pond.kind = world::WaterKind::lake;
    pond.level = 14.0f;
    pond.outline = {{200, 200}, {224, 200}, {224, 224}, {200, 224}};
    scene.water.push_back(pond);
    run.frames(0.3);
    GIANT_CHECK(wake.editing());
    const u64 woken = wake.edit_wakes();
    const DVec3 at = wake.origin();
    // One sample changed in a watched tile, 40 m and more from any water and from what moves: nothing.
    (*scene.terrain.modify({3, 1}))[20 * 64 + 60] += 0.5f; // (x 252, z 84)
    run.frames(0.4);
    GIANT_CHECK(wake.edit_wakes() == woken && wake.origin().x == at.x && wake.origin().z == at.z);
    // A tile streamed out beside the lake, and back: no edit either.
    world::Terrain::Heights kept = *scene.terrain.find({1, 2});
    scene.terrain.remove({1, 2});
    run.frames(0.3);
    scene.terrain.set({1, 2}, kept);
    run.frames(0.3);
    GIANT_CHECK(wake.edit_wakes() == woken);
    // ...but dug in once back (the lake's tile, x 64 to 128, z 128 to 192, under its level beside it).
    (*scene.terrain.modify({1, 2}))[10 * 64 + 10] -= 1.0f;
    run.frames(0.4);
    GIANT_CHECK(wake.edit_wakes() == woken + 1);
    // The lake's level changed and a hollow dug beside the pond in the same frame: both seen.
    const u64 before_both = wake.edit_wakes();
    scene.water[0].level = 2.2f;
    (*scene.terrain.modify({3, 3}))[2 * 64 + 2] -= 1.0f; // (x 194, z 194: beside the pond)
    run.frames(0.4);
    GIANT_CHECK(wake.edit_wakes() > before_both);
    // A channel dug in one stroke from the lake's shallows (x 30) east along z 130 to x 250: the window
    // grows along it, tile by tile, past the tiles first watched.
    run.frames(1.0);
    for (i32 tx = 0; tx < 4; ++tx) {
        world::Terrain::Heights& h = *scene.terrain.modify({tx, 2});
        for (u32 j = 0; j < 6; ++j) {
            for (u32 i = 0; i < 64; ++i) {
                const double x = tx * 64.0 + i;
                if (x >= 30.0 && x <= 250.0) h[j * 64 + i] = 0.0f;
            }
        }
    }
    run.frames(2.0);
    GIANT_CHECK(wake.editing());
    GIANT_CHECK(wake.origin().x + static_cast<double>(wake.grid()->spacing()) * wake.grid()->width() >= 250.0);
}

GIANT_TEST("live water: an edit's water runs faster than real time (edit_speed), so it is ready to bake sooner, "
           "and never asks for more steps than a frame may take") {
    const auto settle = [](float speed) {
        world::Scene scene = slope_scene();
        JobSystem jobs(2);
        sim::PhysicsWorld physics(jobs);
        WaterWake wake;
        WaterWake::Settings s = small_window();
        s.edit_speed = speed;
        wake.set_settings(s);
        Run run{scene, wake, physics, nullptr, 0};
        run.frames(0.2);
        scene.water[0].level = 2.5f;
        double t = 0.0;
        for (; t < 120.0 && !wake.ready_to_bake(); t += 0.1) {
            run.frames(0.1);
            if (wake.editing()) {
                const float dt = wake.grid()->settings().max_courant * wake.grid()->spacing() / wake.input().max_speed;
                GIANT_CHECK(wake.input().seconds <= wake.input().max_steps * static_cast<double>(dt) + 1e-9);
            }
        }
        GIANT_CHECK(wake.ready_to_bake());
        // (Climbed as at real time: the lake's level on its new shore.)
        GIANT_CHECK(std::abs(run.level_at(70.0, 128.0) - 2.5) < 0.1);
        return t;
    };
    const double real = settle(1.0f);
    const double fast = settle(8.0f);
    GIANT_CHECK(fast * 3.0 < real);
    // Slow frames (a third of a second): never more than 0.9 s of the water's own a frame, so it still
    // comes to lie still and bakes.
    {
        world::Scene scene = slope_scene();
        JobSystem jobs(2);
        sim::PhysicsWorld physics(jobs);
        WaterWake wake;
        wake.set_settings(small_window());
        Run run{scene, wake, physics, nullptr, 0};
        run.frames(0.2);
        scene.water[0].level = 2.5f;
        double t = 0.0;
        for (; t < 60.0 && !wake.ready_to_bake(); t += 0.33) {
            run.frames(0.33, 0.33);
            GIANT_CHECK(!wake.editing() || wake.input().seconds <= WaterWake::k_edit_most_seconds + 1e-9);
        }
        GIANT_CHECK(wake.ready_to_bake());
    }
}
