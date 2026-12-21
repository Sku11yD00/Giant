// The editor's navigation: tiles built from the scene's terrain and fixed
// bodies on workers, rebuilt when they change; searches over frames that
// wait for missing tiles; find_path and get_nav.
#include "../src/editor_commands.h"
#include "../src/nav_state.h"

#include "giant_test.h"

#include "giant/world/scene.h"

#include <cmath>
#include <cstdio>
#include <chrono>
#include <thread>

using namespace giant;
using namespace giant::editor;
using ai::Json;

namespace {

struct Fixture {
    NavState nav{nullptr, nullptr, nullptr};
    ai::CommandRegistry commands;
    EditorState state;
    Fixture() {
        state.nav = &nav;
        register_scene_commands(commands, state);
        register_nav_commands(commands, state);
    }
    ai::CommandResult run(const char* name, const Json& args = Json::object()) {
        ai::ExecuteOptions options;
        options.record_history = true;
        return commands.execute(name, args, options);
    }
    world::EntityId create(const Json& args) {
        const ai::CommandResult r = run("create_entity", args);
        GIANT_CHECK(r.ok);
        return r.ok ? r.value["id"].get<world::EntityId>() : 0;
    }
    // Frames enough for loose pieces to be followed (NavState::k_loose_quiet and more).
    void quiet() {
        for (int k = 0; k < 12; ++k) {
            nav.follow(state.scene, state.scene.take_changes());
            nav.update(state.scene);
        }
    }
    // Frames until the map has nothing to build (at most `frames`).
    void settle(int frames = 2000) {
        for (int k = 0; k < frames; ++k) {
            nav.follow(state.scene, state.scene.take_changes());
            nav.update(state.scene);
            if (nav.building() == 0 && nav.stale() == 0 && k > 2) return;
            if (nav.building() > 0) std::this_thread::sleep_for(std::chrono::milliseconds(1)); // the workers' turn
        }
    }
};

// Whether the path passes through the box (x, z) grown by `r`.
bool crosses(const Json& path, double cx, double cz, double hx, double hz, double r) {
    for (usize k = 1; k < path.size(); ++k) {
        const double ax = path[k - 1][0].get<double>(), az = path[k - 1][2].get<double>();
        const double bx = path[k][0].get<double>(), bz = path[k][2].get<double>();
        for (int t = 0; t <= 200; ++t) {
            const double x = ax + (bx - ax) * t / 200.0, z = az + (bz - az) * t / 200.0;
            if (std::fabs(x - cx) < hx + r && std::fabs(z - cz) < hz + r) return true;
        }
    }
    return false;
}

} // namespace

GIANT_TEST("editor nav: find_path walks a floor around a wall, and the wall moved, around it there") {
    Fixture f;
    // A floor plane 40 m a side (no terrain), a wall across the way.
    f.create({{"shape", "plane"}, {"position", {32.0, 0.0, 32.0}}, {"scale", {40.0, 1.0, 40.0}}});
    const world::EntityId wall =
        f.create({{"shape", "cube"}, {"position", {32.0, 1.5, 32.0}}, {"scale", {0.5, 3.0, 12.0}}});
    ai::CommandResult r = f.run("find_path", {{"from", {24.0, 0.0, 32.0}}, {"to", {40.0, 0.0, 32.0}}});
    GIANT_CHECK(r.ok);
    GIANT_CHECK(r.value["state"] == "found");
    GIANT_CHECK(r.value["tiles_built"].get<u32>() >= 1);
    const Json& path = r.value["path"];
    GIANT_CHECK(path.size() >= 3); // turns round the wall
    GIANT_CHECK(!crosses(path, 32.0, 32.0, 0.25, 6.0, 0.3));
    GIANT_CHECK(std::fabs(path[0][1].get<double>()) < 1e-3); // stands on the floor
    GIANT_CHECK(r.value["length"].get<double>() > 16.0);

    // The wall turned along the way: straight across now (the tile built again).
    GIANT_CHECK(f.run("set_entity", {{"id", wall}, {"position", {32.0, 1.5, 50.0}}}).ok);
    r = f.run("find_path", {{"from", {24.0, 0.0, 32.0}}, {"to", {40.0, 0.0, 32.0}}});
    GIANT_CHECK(r.value["state"] == "found");
    GIANT_CHECK(r.value["path"].size() == 2);
    GIANT_CHECK(std::fabs(r.value["length"].get<double>() - 16.0) < 0.6);

    // Off the floor: nothing to stand on.
    r = f.run("find_path", {{"from", {24.0, 0.0, 32.0}}, {"to", {5.0, 0.0, 5.0}}});
    GIANT_CHECK(r.value["state"] == "failed");

    // get_nav at a point: on the floor, in the wall.
    r = f.run("get_nav", {{"point", {20.0, 5.0, 20.0}}});
    GIANT_CHECK(r.ok && r.value["point"]["walkable"] == true);
    GIANT_CHECK(std::fabs(r.value["point"]["height"].get<double>()) < 1e-3);
    r = f.run("get_nav", {{"point", {32.0, 0.0, 50.0}}});
    GIANT_CHECK(r.value["point"]["walkable"] == false);
    GIANT_CHECK(r.value["tiles"].get<usize>() >= 1);
}

GIANT_TEST("editor nav: a search over frames waits for its tiles; edits make built tiles stale, rebuilt on workers") {
    Fixture f;
    world::Scene& scene = f.state.scene;
    scene.terrain.set_samples(8);
    for (int x = 0; x < 3; ++x) scene.terrain.set({x, 0}, world::Terrain::Heights(64, 2.0f));
    const NavState::SearchId id = f.nav.find_path({10.0, 0.0, 20.0}, {170.0, 0.0, 20.0});
    for (int k = 0; k < 5000; ++k) {
        f.nav.follow(scene, scene.take_changes());
        f.nav.update(scene);
        GIANT_CHECK(f.nav.building() <= f.nav.tiles_in_flight);
        if (f.nav.building() > 0) std::this_thread::sleep_for(std::chrono::milliseconds(1));
        const nav::PathSearch* s = f.nav.search(id);
        if (s->state() == nav::SearchState::found || s->state() == nav::SearchState::failed) break;
    }
    const nav::PathSearch* s = f.nav.search(id);
    GIANT_CHECK(s->state() == nav::SearchState::found);
    GIANT_CHECK(s->path().size() == 2 && std::fabs(s->path().back().y - 2.0) < 1e-4);
    GIANT_CHECK(f.nav.map().find({1, 0}) != nullptr);
    f.nav.cancel(id);
    GIANT_CHECK(f.nav.searches() == 0);

    // A terrain tile raised: the tile and its neighbours built again on their own.
    f.settle();
    const u64 before = f.nav.tiles_built();
    scene.terrain.set({1, 0}, world::Terrain::Heights(64, 5.0f));
    f.settle();
    GIANT_CHECK(f.nav.tiles_built() >= before + 3); // (0,0), (1,0), (2,0): their edges see it
    GIANT_CHECK(std::fabs(f.nav.map().at(100.0, 20.0).height - 5.0f) < 1e-4f);

    // A crate put down: its cell built again, blocked there.
    const u64 crate_before = f.nav.tiles_built();
    f.create({{"shape", "cube"}, {"position", {100.0, 6.0, 20.0}}, {"scale", {2.0, 2.0, 2.0}}});
    f.settle();
    GIANT_CHECK(f.nav.tiles_built() > crate_before);
    GIANT_CHECK(!f.nav.map().at(100.0, 20.0).walkable);
    // Undone: walkable again.
    GIANT_CHECK(f.run("undo").ok);
    f.settle();
    GIANT_CHECK(f.nav.map().at(100.0, 20.0).walkable);

    // Dynamic bodies stand in nobody's way; hidden fixed ones do (they collide).
    f.create({{"shape", "cube"}, {"position", {110.0, 6.0, 20.0}}, {"scale", {2.0, 2.0, 2.0}}, {"body", "dynamic"}});
    f.create({{"shape", "cube"}, {"position", {120.0, 6.0, 20.0}}, {"scale", {2.0, 2.0, 2.0}}, {"visible", false}});
    f.settle();
    GIANT_CHECK(f.nav.map().at(110.0, 20.0).walkable && !f.nav.map().at(120.0, 20.0).walkable);
}

GIANT_TEST("editor nav: the oldest unused tiles go past max_tiles; a new scene's tiles go") {
    Fixture f;
    world::Scene& scene = f.state.scene;
    scene.terrain.set_samples(8);
    for (int x = 0; x < 12; ++x) scene.terrain.set({x, 0}, world::Terrain::Heights(64, 1.0f));
    for (int x = 0; x < 12; ++x) f.nav.tile_now(scene, {x, 0});
    GIANT_CHECK(f.nav.map().size() == 12);
    f.nav.max_tiles = 4;
    for (int k = 0; k < 300; ++k) f.nav.update(scene); // past the recent-use guard
    GIANT_CHECK(f.nav.map().size() == 4);

    // Another scene: the tiles go, built again from it as asked for.
    world::Scene other = scene;
    other.terrain.set({0, 0}, world::Terrain::Heights(64, 3.0f));
    f.state.scene = other;
    f.settle();
    GIANT_CHECK(f.nav.map().size() == 0);
    GIANT_CHECK(std::fabs(f.nav.tile_now(f.state.scene, {0, 0})->height[0] - 3.0f) < 1e-4f);
}

GIANT_TEST("editor nav: a search found over a tile not yet rebuilt is searched again; a new scene drops the tiles") {
    Fixture f;
    world::Scene& scene = f.state.scene;
    scene.terrain.set_samples(8);
    for (int x = 0; x < 3; ++x) scene.terrain.set({x, 0}, world::Terrain::Heights(64, 2.0f));
    f.settle();
    for (int x = 0; x < 3; ++x) f.nav.tile_now(scene, {x, 0});
    f.nav.tiles_in_flight = 0; // nothing rebuilt for now
    // A wall across the way, its tile stale: the search finds the old way...
    f.create({{"shape", "cube"}, {"position", {100.0, 3.0, 32.0}}, {"scale", {1.0, 4.0, 64.0}}});
    f.nav.follow(scene, scene.take_changes());
    const NavState::SearchId id = f.nav.find_path({10.0, 0.0, 32.0}, {170.0, 0.0, 32.0});
    for (int k = 0; k < 50; ++k) f.nav.update(scene);
    // ...and is searched again once the tile is built: no way through.
    f.nav.tiles_in_flight = 2;
    for (int k = 0; k < 3000; ++k) {
        f.nav.update(scene);
        const nav::SearchState st = f.nav.search(id)->state();
        if ((st == nav::SearchState::found || st == nav::SearchState::failed) && f.nav.building() == 0 && f.nav.stale() == 0) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    const nav::PathSearch* s = f.nav.search(id);
    GIANT_CHECK(s->state() == nav::SearchState::failed); // the wall spans the tiles there are
    // find_path builds the stale tile now: the wall is there.
    ai::CommandResult r = f.run("find_path", {{"from", {10.0, 0.0, 32.0}}, {"to", {170.0, 0.0, 32.0}}, {"max_tiles", 16}});
    GIANT_CHECK(r.value["state"] == "failed");

    world::Scene other = scene;
    f.state.scene = other;
    f.nav.follow(f.state.scene, f.state.scene.take_changes());
    GIANT_CHECK(f.nav.map().size() == 0);
}

GIANT_TEST("editor nav: a lake left on the ground is deep water once its tile is built again, and walked round; a lake "
           "rising a little builds nothing, a step of its level does; its shore changed and drained, followed") {
    Fixture f;
    world::Scene& scene = f.state.scene;
    scene.terrain.set_samples(8);
    for (int x = 0; x < 3; ++x) scene.terrain.set({x, 0}, world::Terrain::Heights(64, 2.0f));
    f.settle(4); // (the scene followed first: a new scene's tiles go)
    GIANT_CHECK(f.nav.tile_now(scene, {1, 0}) != nullptr && f.nav.tile_now(scene, {0, 0}) != nullptr);
    f.settle();
    GIANT_CHECK(f.nav.map().at(100.0, 20.0).walkable);
    // A lake 1.25 m deep over cell 1 (as play leaves one in a crater: the scene's water, not tracked).
    world::Water lake;
    lake.name = "crater lake";
    lake.kind = world::WaterKind::lake;
    lake.level = 3.25f;
    lake.outline = {{90.0, 10.0}, {110.0, 10.0}, {110.0, 30.0}, {90.0, 30.0}};
    const u64 before = f.nav.tiles_built();
    scene.water.push_back(lake);
    f.settle();
    std::printf("    a lake over one cell: %llu tiles built again\n", static_cast<unsigned long long>(f.nav.tiles_built() - before));
    GIANT_CHECK(f.nav.tiles_built() == before + 1); // its cell's alone, once
    GIANT_CHECK(f.nav.map().at(100.0, 20.0).deep && !f.nav.map().at(80.0, 20.0).deep && f.nav.map().at(80.0, 20.0).walkable && f.nav.map().at(20.0, 20.0).walkable);
    ai::CommandResult r = f.run("find_path", {{"from", {80.0, 2.0, 20.0}}, {"to", {120.0, 2.0, 20.0}}});
    GIANT_CHECK(r.ok && r.value["state"] == "found" && r.value["path"].size() >= 3);
    GIANT_CHECK(!crosses(r.value["path"], 100.0, 20.0, 10.0, 10.0, 0.0));
    // Rising a few millimetres a write (as a lake filling does): nothing built; past a step of its level: once.
    const u64 risen = f.nav.tiles_built();
    for (int k = 0; k < 20; ++k) {
        scene.water[0].level += 0.002f;
        f.settle(8);
    }
    GIANT_CHECK(f.nav.tiles_built() == risen);
    scene.water[0].level += 0.25f;
    f.settle();
    std::printf("    a step of its level: %llu\n", static_cast<unsigned long long>(f.nav.tiles_built() - risen));
    GIANT_CHECK(f.nav.tiles_built() == risen + 1);
    // Down to wading depth, then gone: walked through again.
    scene.water[0].level = 2.5f;
    f.settle();
    GIANT_CHECK(f.nav.map().at(100.0, 20.0).walkable && !f.nav.map().at(100.0, 20.0).deep);
    scene.water[0].level = 3.25f;
    f.settle();
    GIANT_CHECK(f.nav.map().at(100.0, 20.0).deep);
    // Its shore pulled in inside the same box: the tile follows.
    scene.water[0].outline = {{90.0, 10.0}, {110.0, 10.0}, {110.0, 30.0}, {104.0, 30.0}, {104.0, 14.0}, {90.0, 14.0}};
    f.settle();
    GIANT_CHECK(!f.nav.map().at(100.0, 20.0).deep && f.nav.map().at(107.0, 20.0).deep);
    // To a place in it: reached (get_nav says it is swum).
    r = f.run("find_path", {{"from", {80.0, 2.0, 20.0}}, {"to", {107.0, 2.0, 20.0}}});
    GIANT_CHECK(r.ok && r.value["state"] == "found");
    r = f.run("get_nav", {{"point", {107.0, 2.0, 20.0}}});
    GIANT_CHECK(r.ok && r.value["point"]["deep"] == true && r.value["point"]["walkable"] == true);
    scene.water.clear();
    f.settle();
    GIANT_CHECK(f.nav.map().at(107.0, 20.0).walkable && !f.nav.map().at(107.0, 20.0).deep);
}

GIANT_TEST("editor nav: a kit's pieces knocked loose while simulating are walked through; whole again, in the way") {
    Fixture f;
    LoosePieces loose;
    f.nav.set_loose(&loose);
    f.create({{"shape", "plane"}, {"position", {32.0, 0.0, 32.0}}, {"scale", {40.0, 1.0, 40.0}}});
    // A breakable wall kit of two pieces across the way.
    GIANT_CHECK(f.run("create_kit", {{"name", "wall"},
                                     {"breakable", true},
                                     {"pieces",
                                      {{{"name", "a"}, {"shape", "cube"}, {"position", {0.0, 1.5, -3.0}}, {"scale", {0.5, 3.0, 6.0}}},
                                       {{"name", "b"}, {"shape", "cube"}, {"position", {0.0, 1.5, 3.0}}, {"scale", {0.5, 3.0, 6.0}}}}}})
                    .ok);
    const world::EntityId wall = f.create({{"kit", "wall"}, {"position", {32.0, 0.0, 32.0}}});
    const Json ends = {{"from", {24.0, 0.0, 32.0}}, {"to", {40.0, 0.0, 32.0}}};
    ai::CommandResult r = f.run("find_path", ends);
    GIANT_CHECK(r.value["state"] == "found" && r.value["path"].size() >= 3); // round it
    // Both pieces knocked loose (lying elsewhere): straight across once the tile is built again.
    sim::PiecePose p0;
    p0.piece = 0;
    sim::PiecePose p1;
    p1.piece = 1;
    loose[wall] = {p0, p1};
    f.quiet(); // (loose pieces followed once they stop coming loose a while)
    f.settle();
    r = f.run("find_path", ends);
    GIANT_CHECK(r.value["state"] == "found");
    GIANT_CHECK(r.value["path"].size() == 2);
    // One put back (a count changed: looked at again): round it on that side.
    loose[wall] = {p1};
    f.quiet(); // (loose pieces followed once they stop coming loose a while)
    f.settle();
    r = f.run("find_path", ends);
    GIANT_CHECK(r.value["state"] == "found");
    GIANT_CHECK(!crosses(r.value["path"], 32.0, 29.0, 0.25, 3.0, 0.3));
    // Simulating stopped (none loose): in the way again.
    loose.clear();
    f.quiet(); // (loose pieces followed once they stop coming loose a while)
    f.settle();
    r = f.run("find_path", ends);
    GIANT_CHECK(r.value["state"] == "found" && r.value["path"].size() >= 3);
    GIANT_CHECK(!crosses(r.value["path"], 32.0, 32.0, 0.25, 6.0, 0.3));
}

GIANT_TEST("editor nav: a long way is searched over the coarse maps; its tiles are kept while it is searched, "
           "however few the map may keep") {
    Fixture f;
    // A floor 1 km long and 40 m wide (no terrain).
    f.create({{"shape", "plane"}, {"position", {512.0, 0.0, 32.0}}, {"scale", {1000.0, 1.0, 40.0}}});
    ai::CommandResult r = f.run("find_path", {{"from", {20.0, 0.0, 32.0}}, {"to", {1000.0, 0.0, 32.0}}, {"max_tiles", 128}});
    GIANT_CHECK(r.ok && r.value["state"] == "found" && r.value["long"] == true && r.value["regions"].get<u32>() > 100);
    GIANT_CHECK(std::fabs(r.value["length"].get<double>() - 980.0) < 1.0);
    GIANT_CHECK(r.value["nodes"].get<u32>() < 4000); // (the samples along it, not a million)
    r = f.run("find_path", {{"from", {20.0, 0.0, 32.0}}, {"to", {60.0, 0.0, 32.0}}});
    GIANT_CHECK(r.ok && r.value["state"] == "found" && r.value["long"] == false && r.value["regions"] == 0);

    // Over frames, a few samples' worth a frame, with a map that keeps 6 tiles: the search takes hundreds of
    // frames, and the tiles it has read stay under it (dropped, it would start again each time).
    GIANT_CHECK(f.run("new_scene").ok);
    f.create({{"shape", "plane"}, {"position", {512.0, 0.0, 32.0}}, {"scale", {1000.0, 1.0, 40.0}}});
    f.nav.max_tiles = 6;
    f.nav.nodes_per_frame = 16;
    const NavState::SearchId id = f.nav.find_path({20.0, 0.0, 32.0}, {1000.0, 0.0, 32.0});
    int frames = 0;
    for (; frames < 20000 && !f.nav.settled(id); ++frames) {
        f.nav.follow(f.state.scene, f.state.scene.take_changes());
        f.nav.update(f.state.scene);
        if (f.nav.building() > 0) std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    const nav::PathSearch* s = f.nav.search(id);
    GIANT_CHECK(s != nullptr && s->state() == nav::SearchState::found && s->long_trip());
    GIANT_CHECK(frames > 400 && s != nullptr && s->restarts() == 0);
    GIANT_CHECK(f.nav.map().size() > 6); // (kept past max_tiles while it ran)
}
