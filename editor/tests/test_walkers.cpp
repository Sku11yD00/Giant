// Walkers: entities sent walking with walk_to while simulating walk the
// navigation's way round a wall on a floor, as physics characters, drawn
// where they walk; two crossing keep apart; stopping lets them go.
#include "../src/editor_commands.h"
#include "../src/nav_state.h"
#include "../src/physics_state.h"
#include "../src/walker_state.h"

#include "giant_test.h"

#include "giant/core/text_files.h"
#include "giant/world/scene.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <random>
#include <string>
#include <thread>
#include <vector>

using namespace giant;
using namespace giant::editor;
using ai::Json;

namespace {

struct Fixture {
    PhysicsState physics;
    NavState nav{nullptr, nullptr, nullptr};
    WalkerState walkers{physics, nav};
    ai::CommandRegistry commands;
    EditorState state;
    Fixture() {
        state.physics = &physics;
        state.nav = &nav;
        state.walkers = &walkers;
        register_scene_commands(commands, state);
        register_physics_commands(commands, state);
        register_nav_commands(commands, state);
        register_walker_commands(commands, state);
        connect_walkers(state);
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
    world::EntityId person(double x, double z) {
        return create({{"shape", "cube"}, {"position", {x, 0.9, z}}, {"scale", {0.5, 1.8, 0.5}}, {"body", "none"}});
    }
};

double flat(const Json& a, double x, double z) { return std::hypot(a[0].get<double>() - x, a[2].get<double>() - z); }

} // namespace

GIANT_TEST("walkers: walk_to walks round a wall on a floor and stops there, drawn where it walks") {
    Fixture f;
    f.create({{"shape", "plane"}, {"position", {32.0, 0.0, 32.0}}, {"scale", {40.0, 1.0, 40.0}}});
    f.create({{"shape", "cube"}, {"position", {32.0, 1.5, 32.0}}, {"scale", {0.5, 3.0, 12.0}}});
    const world::EntityId p = f.person(24.0, 32.0);
    // Not simulating: refused. A body of its own: refused.
    GIANT_CHECK(!f.run("walk_to", {{"id", p}, {"to", {40.0, 0.0, 32.0}}}).ok);
    GIANT_CHECK(f.run("simulate", {{"on", true}}).ok);
    const world::EntityId boxed = f.create({{"shape", "cube"}, {"position", {20.0, 0.5, 20.0}}});
    GIANT_CHECK(!f.run("walk_to", {{"id", boxed}, {"to", {40.0, 0.0, 32.0}}}).ok);

    ai::CommandResult r = f.run("walk_to", {{"id", p}, {"to", {40.0, 0.0, 32.0}}});
    GIANT_CHECK(r.ok);
    GIANT_CHECK(f.walkers.take_redraw().empty()); // drawn as moving once it has a pose (not before)
    GIANT_CHECK(r.value["phase"] == "walking"); // the way found at once
    GIANT_CHECK(r.value["path"].size() >= 3);
    // Walked: halfway, it is off the straight line (round the wall), moving at a walk.
    GIANT_CHECK(f.run("step_physics", {{"seconds", 0.1}}).ok);
    GIANT_CHECK(f.walkers.take_redraw() == std::vector<world::EntityId>{p});
    double widest = 0.0;
    for (int k = 0; k < 40 && f.run("get_walker", {{"id", p}}).value["walker"]["phase"] == "walking"; ++k) {
        GIANT_CHECK(f.run("step_physics", {{"seconds", 0.5}}).ok);
        const Json w = f.run("get_walker", {{"id", p}}).value["walker"];
        widest = std::max(widest, std::fabs(w["feet"][2].get<double>() - 32.0));
        GIANT_CHECK(!(std::fabs(w["feet"][0].get<double>() - 32.0) < 0.5 && std::fabs(w["feet"][2].get<double>() - 32.0) < 6.0));
    }
    const Json w = f.run("get_walker", {{"id", p}}).value["walker"];
    GIANT_CHECK(w["phase"] == "arrived");
    GIANT_CHECK(flat(w["feet"], 40.0, 32.0) < 0.7); // (the end snapped to a sample centre, then within `arrive`)
    GIANT_CHECK(std::fabs(w["feet"][1].get<double>()) < 0.1); // on the floor
    GIANT_CHECK(widest > 6.0);
    // Drawn there, its centre above its feet; the scene keeps where it was put.
    const auto pose = f.walkers.poses().find(p);
    GIANT_CHECK(pose != f.walkers.poses().end());
    GIANT_CHECK(std::fabs(pose->second.position.y - 0.9) < 0.15 && std::fabs(pose->second.position.x - 40.0) < 0.6);
    GIANT_CHECK(f.state.scene.find(p)->transform.position.x == 24.0);
    // Stopped: let go, drawn where the scene has it again.
    GIANT_CHECK(f.run("stop_walker", {{"id", p}}).ok);
    GIANT_CHECK(f.walkers.poses().empty() && f.walkers.size() == 0);
    GIANT_CHECK(!f.walkers.take_redraw().empty());
}

GIANT_TEST("walkers: two crossing keep apart and both arrive; stopping the simulation lets every walker go") {
    Fixture f;
    f.create({{"shape", "plane"}, {"position", {32.0, 0.0, 32.0}}, {"scale", {40.0, 1.0, 40.0}}});
    const world::EntityId a = f.person(22.0, 32.0);
    const world::EntityId b = f.person(42.0, 32.0);
    GIANT_CHECK(f.run("simulate", {{"on", true}}).ok);
    GIANT_CHECK(f.run("walk_to", {{"id", a}, {"to", {42.0, 0.0, 32.0}}}).ok);
    GIANT_CHECK(f.run("walk_to", {{"id", b}, {"to", {22.0, 0.0, 32.0}}}).ok);
    double closest = 1e9;
    for (int k = 0; k < 400; ++k) {
        GIANT_CHECK(f.run("step_physics", {{"seconds", 0.1}}).ok);
        const Json wa = f.run("get_walker", {{"id", a}}).value["walker"];
        const Json wb = f.run("get_walker", {{"id", b}}).value["walker"];
        closest = std::min(closest, std::hypot(wa["feet"][0].get<double>() - wb["feet"][0].get<double>(),
                                               wa["feet"][2].get<double>() - wb["feet"][2].get<double>()));
        if (wa["phase"] == "arrived" && wb["phase"] == "arrived") break;
    }
    const Json all = f.run("get_walker").value;
    GIANT_CHECK(all["walkers"] == 2 && all["arrived"] == 2);
    GIANT_CHECK(closest > 0.85); // stepped aside: more than touching (0.5 m: their characters are 0.25 m round)

    // A ray at one names it.
    const Json wa = f.run("get_walker", {{"id", a}}).value["walker"];
    const ai::CommandResult hit = f.run("raycast", {{"origin", {wa["feet"][0].get<double>(), 5.0, wa["feet"][2].get<double>()}},
                                                    {"direction", {0.0, -1.0, 0.0}}});
    GIANT_CHECK(hit.ok && hit.value["entity"] == a);
    // Off and on again at once: let go all the same.
    GIANT_CHECK(f.run("simulate", {{"on", false}}).ok);
    GIANT_CHECK(f.run("simulate", {{"on", true}}).ok);
    f.walkers.before_step(f.state.scene, 1.0 / 60.0);
    GIANT_CHECK(f.walkers.size() == 0 && f.walkers.poses().empty());
    GIANT_CHECK(f.physics.world().stats().characters == 0);
    GIANT_CHECK(f.run("walk_to", {{"id", a}, {"to", {30.0, 0.0, 32.0}}}).ok);
    GIANT_CHECK(f.run("simulate", {{"on", false}}).ok);
    f.walkers.before_step(f.state.scene, 1.0 / 60.0);
    GIANT_CHECK(f.walkers.size() == 0 && f.walkers.poses().empty());
    GIANT_CHECK(f.physics.world().stats().characters == 0);
}

GIANT_TEST("walkers: one walked into a wall is stuck and looks for its way again; a path turning back on itself is walked, not stuck") {
    Fixture f;
    f.create({{"shape", "plane"}, {"position", {32.0, 0.0, 32.0}}, {"scale", {40.0, 1.0, 40.0}}});
    f.create({{"shape", "cube"}, {"position", {32.0, 1.5, 32.0}}, {"scale", {0.5, 3.0, 12.0}}});
    const world::EntityId a = f.person(24.0, 32.0);
    const world::EntityId b = f.person(24.0, 20.0);
    GIANT_CHECK(f.run("simulate", {{"on", true}}).ok);
    // a: a path given straight through the wall. b: 8 m out, a 0.4 m step aside, 8 m back.
    const std::vector<DVec3> through{{24.0, 0.0, 32.0}, {40.0, 0.0, 32.0}};
    const std::vector<DVec3> back{{24.0, 0.0, 20.0}, {32.0, 0.0, 20.0}, {32.0, 0.0, 20.4}, {24.0, 0.0, 20.4}};
    GIANT_CHECK(f.walkers.walk_to(f.state.scene, a, through.back(), 1.4f, &through).empty());
    GIANT_CHECK(f.walkers.walk_to(f.state.scene, b, back.back(), 1.4f, &back).empty());
    const auto step = [&] { // (the way one stuck looks for is found over frames)
        GIANT_CHECK(f.run("step_physics", {{"seconds", 0.5}}).ok);
        f.nav.update(f.state.scene);
    };
    for (int k = 0; k < 20; ++k) step(); // 10 s: a met the wall and was stuck once, b is round its turn
    const WalkerState::Walker* wa = f.walkers.find(a);
    GIANT_CHECK(wa != nullptr && wa->searches == 2);
    const WalkerState::Walker* wb = f.walkers.find(b);
    GIANT_CHECK(wb != nullptr && wb->searches == 1 && wb->phase == WalkerState::Phase::walking);
    for (int k = 0; k < 40 && f.walkers.find(b)->phase != WalkerState::Phase::arrived; ++k) step();
    // b walked its whole way and never looked for another.
    wb = f.walkers.find(b);
    GIANT_CHECK(wb->phase == WalkerState::Phase::arrived && wb->searches == 1);
    GIANT_CHECK(std::hypot(wb->feet.x - 24.0, wb->feet.z - 20.4) < 0.5);
}

GIANT_TEST("walkers: many sent in one frame share its searching; past it they find their way over the next frames") {
    Fixture f;
    f.create({{"shape", "plane"}, {"position", {32.0, 0.0, 32.0}}, {"scale", {40.0, 1.0, 40.0}}});
    f.create({{"shape", "cube"}, {"position", {32.0, 1.5, 32.0}}, {"scale", {0.5, 3.0, 12.0}}});
    const world::EntityId a = f.person(24.0, 32.0);
    const world::EntityId b = f.person(24.0, 28.0);
    GIANT_CHECK(f.run("simulate", {{"on", true}}).ok);
    f.nav.searching_now_per_frame = 200; // less than one way round the wall
    GIANT_CHECK(f.nav.search_now_left() == 200);
    ai::CommandResult r = f.run("walk_to", {{"id", a}, {"to", {40.0, 0.0, 32.0}}});
    GIANT_CHECK(r.ok && r.value["phase"] == "searching"); // its share spent, the way not yet found
    GIANT_CHECK(f.nav.search_now_left() == 0);
    r = f.run("walk_to", {{"id", b}, {"to", {40.0, 0.0, 28.0}}});
    GIANT_CHECK(r.ok && r.value["phase"] == "searching"); // none left this frame: not searched here at all
    // The next frames: both find their way and walk round the wall.
    for (int k = 0; k < 60 && (f.walkers.find(a)->phase != WalkerState::Phase::arrived ||
                               f.walkers.find(b)->phase != WalkerState::Phase::arrived); ++k) {
        f.nav.update(f.state.scene);
        GIANT_CHECK(f.run("step_physics", {{"seconds", 0.5}}).ok);
    }
    GIANT_CHECK(f.walkers.find(a)->phase == WalkerState::Phase::arrived);
    GIANT_CHECK(f.walkers.find(b)->phase == WalkerState::Phase::arrived);
    GIANT_CHECK(std::hypot(f.walkers.find(a)->feet.x - 40.0, f.walkers.find(a)->feet.z - 32.0) < 0.7);
    // A new frame: its share back.
    f.nav.update(f.state.scene);
    GIANT_CHECK(f.nav.search_now_left() == 200);
}

GIANT_TEST("walkers: searches with no way (into a big pen) do not keep a short one waiting behind them") {
    Fixture f;
    f.create({{"shape", "plane"}, {"position", {32.0, 0.0, 32.0}}, {"scale", {64.0, 1.0, 64.0}}});
    // A pen at (40, 40), 28 m a side (too big to be seen closed at once): four walls, no way in.
    for (int k = 0; k < 4; ++k) {
        const double a = k * 1.5707963267948966;
        f.create({{"shape", "cube"}, {"position", {40.0 + 14.0 * std::cos(a), 1.5, 40.0 + 14.0 * std::sin(a)}},
                  {"rotation", {{"yaw", k * 90.0}}}, {"scale", {0.5, 3.0, 28.6}}});
    }
    GIANT_CHECK(f.run("simulate", {{"on", true}}).ok);
    f.nav.follow(f.state.scene, f.state.scene.untaken_changes());
    GIANT_CHECK(f.nav.tile_now(f.state.scene, {0, 0}) != nullptr);
    f.nav.nodes_per_frame = 256; // (a small budget: the hopeless ones' work outlasts the test)
    f.nav.long_search_work = 1024; // (past it, a search waits behind ordinary ones)
    std::vector<NavState::SearchId> hopeless;
    for (int k = 0; k < 4; ++k) hopeless.push_back(f.nav.find_path({6.0 + k, 0.0, 6.0}, {40.0, 0.0, 40.0}));
    for (int k = 0; k < 30; ++k) f.nav.update(f.state.scene); // they have searched a while (and built their tiles)
    const NavState::SearchId shortway = f.nav.find_path({8.0, 0.0, 20.0}, {16.0, 0.0, 24.0});
    // (More of them begun after it: whatever order the searches are kept in, some come before it.)
    for (int k = 0; k < 4; ++k) hopeless.push_back(f.nav.find_path({6.0 + k, 0.0, 8.0}, {40.0, 0.0, 40.0}));
    int frames = 0;
    for (; frames < 40 && !f.nav.settled(shortway); ++frames) f.nav.update(f.state.scene);
    GIANT_CHECK(f.nav.settled(shortway) && f.nav.search(shortway)->state() == nav::SearchState::found);
    GIANT_CHECK(frames < 10);
    for (const NavState::SearchId id : hopeless) GIANT_CHECK(!f.nav.settled(id)); // still at it
}

GIANT_TEST("walkers: a way into a yard whose gate was just opened is found once its tile is built again, not refused") {
    Fixture f;
    f.create({{"shape", "plane"}, {"position", {32.0, 0.0, 32.0}}, {"scale", {64.0, 1.0, 64.0}}});
    // A yard at (32, 32), 8 m a side; the east wall is the gate. Walls keep the search out for long
    // enough that it looks whether the end is walled in (as the map still has it: it is).
    f.create({{"shape", "cube"}, {"position", {28.0, 1.5, 32.0}}, {"scale", {0.5, 3.0, 8.5}}});
    f.create({{"shape", "cube"}, {"position", {32.0, 1.5, 28.0}}, {"scale", {8.5, 3.0, 0.5}}});
    f.create({{"shape", "cube"}, {"position", {32.0, 1.5, 36.0}}, {"scale", {8.5, 3.0, 0.5}}});
    const world::EntityId gate = f.create({{"shape", "cube"}, {"position", {36.0, 1.5, 32.0}}, {"scale", {0.5, 3.0, 8.5}}});
    GIANT_CHECK(f.run("simulate", {{"on", true}}).ok);
    f.nav.follow(f.state.scene, f.state.scene.untaken_changes());
    for (i32 x = -1; x <= 1; ++x) {
        for (i32 z = -1; z <= 1; ++z) f.nav.tile_now(f.state.scene, {x, z});
    }
    // Still shut: refused as walled in, and that stands.
    const NavState::SearchId shut = f.nav.find_path({50.0, 0.0, 32.0}, {32.0, 0.0, 32.0});
    for (int k = 0; k < 300 && !f.nav.settled(shut); ++k) f.nav.update(f.state.scene);
    GIANT_CHECK(f.nav.settled(shut) && f.nav.search(shut)->state() == nav::SearchState::failed && f.nav.search(shut)->walled_in());
    GIANT_CHECK(f.run("delete_entities", {{"ids", {gate}}}).ok); // the gate opened
    f.nav.follow(f.state.scene, f.state.scene.untaken_changes());
    f.nav.nodes_per_frame = 1u << 16; // (searched to its end in the first frame, before the tile is built again)
    const NavState::SearchId id = f.nav.find_path({50.0, 0.0, 32.0}, {32.0, 0.0, 32.0});
    f.nav.update(f.state.scene);
    // Walled in as the map is, but its tile is being built again: not settled, it waits for it.
    const bool refused = f.nav.search(id)->state() == nav::SearchState::failed;
    GIANT_CHECK(!refused || (f.nav.search(id)->walled_in() && !f.nav.settled(id)));
    for (int k = 0; k < 20000 && !f.nav.settled(id); ++k) {
        f.nav.update(f.state.scene);
        std::this_thread::sleep_for(std::chrono::milliseconds(1)); // (the tile is built on a worker)
    }
    GIANT_CHECK(f.nav.settled(id) && f.nav.search(id)->state() == nav::SearchState::found);
}

GIANT_TEST("walkers: one standing where it was sent does not end the walk of another sent on past it; a crowd sent to one spot packs round it") {
    Fixture f;
    f.create({{"shape", "plane"}, {"position", {32.0, 0.0, 32.0}}, {"scale", {60.0, 1.0, 60.0}}});
    // A row standing where each was sent, right across the way of those who come after.
    std::vector<world::EntityId> row, after, crowd;
    for (int k = 0; k < 9; ++k) row.push_back(f.person(30.0, 28.0 + k));
    for (int k = 0; k < 9; ++k) after.push_back(f.person(12.0, 28.0 + k));
    for (int k = 0; k < 24; ++k) crowd.push_back(f.person(8.0 + (k % 6), 44.0 + (k / 6)));
    GIANT_CHECK(f.run("simulate", {{"on", true}}).ok);
    GIANT_CHECK(f.run("step_physics", {{"seconds", 0.1}}).ok);
    for (int k = 0; k < 9; ++k) GIANT_CHECK(f.run("walk_to", {{"id", row[static_cast<usize>(k)]}, {"to", {31.0, 0.0, 26.0 + 1.6 * k}}}).ok);
    for (int k = 0; k < 80; ++k) {
        f.nav.update(f.state.scene);
        GIANT_CHECK(f.run("step_physics", {{"seconds", 0.1}}).ok);
    }
    // Sent 12 m on past the row, each to a spot of its own: every one comes to its own spot.
    for (int k = 0; k < 9; ++k) GIANT_CHECK(f.run("walk_to", {{"id", after[static_cast<usize>(k)]}, {"to", {43.0, 0.0, 24.0 + 2.0 * k}}}).ok);
    // ... and two dozen to one spot: they pack round it and all come to rest.
    for (const world::EntityId id : crowd) GIANT_CHECK(f.run("walk_to", {{"id", id}, {"to", {20.0, 0.0, 52.0}}}).ok);
    usize done = 0;
    for (int k = 0; k < 1200 && done < after.size() + crowd.size(); ++k) {
        f.nav.update(f.state.scene);
        GIANT_CHECK(f.run("step_physics", {{"seconds", 0.1}}).ok);
        done = 0;
        for (const world::EntityId id : after) done += f.walkers.walkers().at(id).phase == WalkerState::Phase::arrived ? usize{1} : usize{0};
        for (const world::EntityId id : crowd) done += f.walkers.walkers().at(id).phase == WalkerState::Phase::arrived ? usize{1} : usize{0};
    }
    double furthest = 0.0, crowd_out = 0.0;
    for (const world::EntityId id : after) {
        const WalkerState::Walker& w = f.walkers.walkers().at(id);
        furthest = std::max(furthest, std::hypot(w.feet.x - w.target.x, w.feet.z - w.target.z));
    }
    for (const world::EntityId id : crowd) {
        const WalkerState::Walker& w = f.walkers.walkers().at(id);
        crowd_out = std::max(crowd_out, std::hypot(w.feet.x - 20.0, w.feet.z - 52.0));
    }
    std::printf("    nine sent past a standing row: the furthest from its own spot %.2f m; two dozen at one spot: the outermost %.2f m from it\n", furthest, crowd_out);
    GIANT_CHECK(done == after.size() + crowd.size());
    GIANT_CHECK(furthest < 0.8); // (before: stopped at the row, 12 m short)
    // (Round the spot, not in a trail behind the first to come: that was 6.6 m out.)
    GIANT_CHECK(crowd_out < 2.5);
    // ... and not piled onto one point: each has its own room.
    double nearest = 100.0;
    for (usize a = 0; a < crowd.size(); ++a) {
        for (usize b = a + 1; b < crowd.size(); ++b) {
            const WalkerState::Walker& p = f.walkers.walkers().at(crowd[a]);
            const WalkerState::Walker& q = f.walkers.walkers().at(crowd[b]);
            nearest = std::min(nearest, std::hypot(p.feet.x - q.feet.x, p.feet.z - q.feet.z));
        }
    }
    GIANT_CHECK(nearest > 0.4);
    // One sent to the very spot another stands on, who was sent elsewhere: it comes as near as it can and
    // rests there (not stuck, its way looked for four times and given up).
    const world::EntityId late = f.person(12.0, 30.0);
    GIANT_CHECK(f.run("step_physics", {{"seconds", 0.1}}).ok);
    const WalkerState::Walker& stander = f.walkers.walkers().at(row[4]);
    GIANT_CHECK(f.run("walk_to", {{"id", late}, {"to", {stander.feet.x, 0.0, stander.feet.z}}}).ok);
    for (int k = 0; k < 600 && f.walkers.walkers().at(late).phase != WalkerState::Phase::arrived && f.walkers.walkers().at(late).phase != WalkerState::Phase::failed; ++k) {
        f.nav.update(f.state.scene);
        GIANT_CHECK(f.run("step_physics", {{"seconds", 0.1}}).ok);
    }
    const WalkerState::Walker& came = f.walkers.walkers().at(late);
    GIANT_CHECK(came.phase == WalkerState::Phase::arrived && std::hypot(came.feet.x - stander.feet.x, came.feet.z - stander.feet.z) < 1.5);
}

// GIANT_ROWS_SEED: other starts.
GIANT_TEST("walkers stress: rows of people standing 0.8 to 1.2 m apart across a lane let those held up by them through, and go back to their places") {
    const std::string seed_text = giant::environment_path("GIANT_ROWS_SEED").string();
#ifdef NDEBUG
    std::vector<u32> seeds = {0, 1, 2, 3, 4, 5};
#else
    std::vector<u32> seeds = {0}; // (with every access checked it takes 20 times as long)
#endif
    if (!seed_text.empty()) seeds = {static_cast<u32>(std::strtoul(seed_text.c_str(), nullptr, 10))};
    usize runs = 0;
    double longest = 0.0, furthest = 0.0;
    for (const u32 seed : seeds) {
        for (const double apart : {0.8, 0.9, 1.0, 1.1, 1.2}) {
            for (const int rows : {1, 3}) {
#ifndef NDEBUG
                if (apart > 0.85 || rows > 1) continue;
#endif
                // (Seed 0: on the grid. The others start up to 2 cm off it: who meets whom at the rows, and
                // where they wedge, turns on less.)
                std::mt19937 rng(seed);
                const auto off_grid = [&] { return seed == 0 ? 0.0 : 0.02 * (static_cast<double>(rng() % 2001) / 1000.0 - 1.0); };
                Fixture f;
                f.create({{"shape", "plane"}, {"position", {32.0, 0.0, 32.0}}, {"scale", {60.0, 1.0, 60.0}}});
                // (No way round: walls on both sides, 8 m apart.)
                for (const double z : {27.5, 36.5}) f.create({{"shape", "cube"}, {"position", {30.0, 1.5, z}}, {"scale", {30.0, 3.0, 1.0}}});
                std::vector<world::EntityId> standing, sent;
                std::vector<DVec3> places;
                for (int r = 0; r < rows; ++r) {
                    for (double z = 28.5; z <= 35.5; z += apart) {
                        standing.push_back(f.person(29.0 + 1.5 * r, z));
                        places.push_back({30.0 + 1.5 * r, 0.0, z});
                    }
                }
                for (int k = 0; k < 10; ++k) {
                    const double x = 17.0 + off_grid() + 1.5 * (k / 5);
                    sent.push_back(f.person(x, 29.0 + off_grid() + 1.5 * (k % 5)));
                }
                GIANT_CHECK(f.run("simulate", {{"on", true}}).ok);
                const auto step = [&f](int tenths) {
                    for (int k = 0; k < tenths; ++k) {
                        f.nav.update(f.state.scene);
                        GIANT_CHECK(f.run("step_physics", {{"seconds", 0.1}}).ok);
                    }
                };
                step(1);
                for (usize k = 0; k < standing.size(); ++k) GIANT_CHECK(f.run("walk_to", {{"id", standing[k]}, {"to", {places[k].x, 0.0, places[k].z}}}).ok);
                step(40);
                for (usize k = 0; k < standing.size(); ++k) places[k] = f.walkers.walkers().at(standing[k]).feet;
                for (usize k = 0; k < sent.size(); ++k) {
                    const double z = 29.0 + 1.5 * static_cast<double>(k * 3 % 5); // (their ways cross)
                    GIANT_CHECK(f.run("walk_to", {{"id", sent[k]}, {"to", {40.0 + 1.5 * static_cast<double>(k / 5), 0.0, z}}}).ok);
                }
                usize arrived = 0, failed = 0;
                int tenths = 0;
                for (; tenths < 1200 && arrived + failed < sent.size(); tenths += 5) {
                    step(5);
                    arrived = failed = 0;
                    for (const world::EntityId id : sent) {
                        const WalkerState::Phase phase = f.walkers.walkers().at(id).phase;
                        arrived += phase == WalkerState::Phase::arrived ? usize{1} : usize{0};
                        failed += phase == WalkerState::Phase::failed ? usize{1} : usize{0};
                    }
                }
                // Those who stood go back, however long each takes (one moved on behind the next row waits a
                // few seconds before it goes through them): until all are back, a minute at most.
                double off = 100.0;
                for (int waited = 0; waited < 600 && off >= 0.25; waited += 10) {
                    step(10);
                    off = 0.0;
                    for (usize k = 0; k < standing.size(); ++k) {
                        const DVec3 at = f.walkers.walkers().at(standing[k]).feet;
                        off = std::max(off, std::hypot(at.x - places[k].x, at.z - places[k].z));
                    }
                }
                // Nobody ends inside another or outside the lane, and nobody goes on slipping through the others.
                std::vector<world::EntityId> all = standing;
                all.insert(all.end(), sent.begin(), sent.end());
                for (usize p = 0; p < all.size(); ++p) {
                    const WalkerState::Walker& w = f.walkers.walkers().at(all[p]);
                    GIANT_CHECK(!w.slips && w.feet.z > 28.2 && w.feet.z < 35.8 && std::fabs(w.feet.y) < 0.1);
                    for (usize q = p + 1; q < all.size(); ++q) {
                        const WalkerState::Walker& o = f.walkers.walkers().at(all[q]);
                        GIANT_CHECK(std::hypot(w.feet.x - o.feet.x, w.feet.z - o.feet.z) > 0.49);
                    }
                }
                ++runs;
                longest = std::max(longest, tenths / 10.0);
                furthest = std::max(furthest, off);
                const bool good = arrived == sent.size() && off < 0.25 && tenths < 600;
                if (!good || seed == 0) {
                    std::printf("    %d rows, %.1f m apart%s: %zu of %zu through in %.0f s, %zu gave up; who stood is at most %.2f m from its place\n", rows, apart,
                                seed == 0 ? "" : (", seed " + std::to_string(seed)).c_str(), arrived, sent.size(), tenths / 10.0, failed, off);
                }
                // (Through within a minute: before one wedged for long slipped by, some took a minute and a half.)
                GIANT_CHECK(good);
            }
        }
    }
    std::printf("    %zu lanes: the slowest through in %.0f s; who stood ends at most %.2f m from its place\n", runs, longest, furthest);
}

GIANT_TEST("walkers: sent down off a roof no way leads from, one or a crowd says so at its edge in seconds; on the roof itself they arrive, and a lift is waited on") {
    std::mt19937 rng(4);
    const auto any = [&](double lo, double hi) { return lo + (hi - lo) * static_cast<double>(rng() % 10001) / 10000.0; };
    double slowest = 0.0;
    int told = 0, all = 0;
    for (const int many : {1, 4, 12}) {
        for (const double off : {0.0, 2.0, 15.0}) { // metres past its edge
            Fixture f;
            f.create({{"shape", "plane"}, {"position", {32.0, 0.0, 32.0}}, {"scale", {60.0, 1.0, 60.0}}});
            const double x = 32.0 + any(-0.5, 0.5), z = 32.0 + any(-0.5, 0.5);
            f.create({{"shape", "cube"}, {"position", {x, 3.9, z}}, {"scale", {8.0, 0.2, 8.0}}, {"rotation", {{"yaw", any(0.0, 90.0)}}}});
            std::vector<world::EntityId> who;
            for (int k = 0; k < many; ++k) who.push_back(f.create({{"shape", "cube"}, {"position", {x - 1.5 + 0.9 * (k % 4), 4.92, z - 1.0 + 0.9 * (k / 4)}}, {"scale", {0.5, 1.8, 0.5}}, {"body", "none"}}));
            GIANT_CHECK(f.run("simulate", {{"on", true}}).ok);
            const auto walk = [&](double most) {
                double t = 0.0;
                for (bool walking = true; walking && t < most; t += 0.1) {
                    f.nav.update(f.state.scene);
                    GIANT_CHECK(f.run("step_physics", {{"seconds", 0.1}}).ok);
                    walking = std::any_of(who.begin(), who.end(), [&](world::EntityId id) {
                        const WalkerState::Phase now = f.walkers.walkers().at(id).phase;
                        return now != WalkerState::Phase::arrived && now != WalkerState::Phase::failed;
                    });
                }
                return t;
            };
            for (const world::EntityId id : who) GIANT_CHECK(f.run("walk_to", {{"id", id}, {"to", {x + 5.0 + off, 0.0, z}}}).ok);
            slowest = std::max(slowest, walk(100.0));
            for (const world::EntityId id : who) {
                const WalkerState::Walker& w = f.walkers.walkers().at(id);
                ++all;
                told += w.phase == WalkerState::Phase::failed && std::fabs(w.short_of + 4.0) < 0.1 && w.reason.rfind("no way down", 0) == 0 && w.feet.y > 3.9 ? 1 : 0;
            }
            // On it they walk as anywhere.
            for (const world::EntityId id : who) GIANT_CHECK(f.run("walk_to", {{"id", id}, {"to", {x - 1.0, 4.0, z}}}).ok);
            walk(100.0);
            for (const world::EntityId id : who) GIANT_CHECK(f.walkers.walkers().at(id).phase == WalkerState::Phase::arrived && f.walkers.walkers().at(id).feet.y > 3.9);
        }
    }
    std::printf("    %d of %d say there is no way down, the slowest crowd after %.0f s\n", told, all, slowest);
    GIANT_CHECK(told == all && slowest < 40.0);

    // On a lift that comes down later: it gets there, driven all along or not before that (a fixed body till then, and it
    // had said that there is no way), from a saved game as well. Told to stay meanwhile, it does.
    for (const int kind : {0, 1, 2, 3}) {
        const bool driven = kind == 0;
        const int wait = driven ? 60 : 200; // tenths of a second
        Fixture f;
        f.create({{"shape", "plane"}, {"position", {32.0, 0.0, 32.0}}, {"scale", {60.0, 1.0, 60.0}}});
        const world::EntityId lift = f.create({{"shape", "cube"}, {"position", {32.0, 3.9, 32.0}}, {"scale", {3.0, 0.2, 3.0}}});
        const world::EntityId p = f.create({{"shape", "cube"}, {"position", {32.0, 4.92, 32.0}}, {"scale", {0.5, 1.8, 0.5}}, {"body", "none"}});
        GIANT_CHECK(f.run("simulate", {{"on", true}}).ok);
        world::Transform at = f.state.scene.find(lift)->transform;
        for (int k = 0; k < wait + 300; ++k) {
            if (k == 5) GIANT_CHECK(f.run("walk_to", {{"id", p}, {"to", {42.0, 0.0, 32.0}}}).ok);
            if (k == 150 && kind >= 2) {
                const WalkerState::Walker w = f.walkers.walkers().at(p);
                GIANT_CHECK(w.phase == WalkerState::Phase::failed && w.short_of < -3.0);
                if (kind == 3) f.walkers.stay(p);
                WalkerState::Resume saved;
                const WalkerState::Walker& now = f.walkers.walkers().at(p);
                saved.feet = now.feet;
                saved.target = now.target;
                saved.phase = now.phase;
                saved.reason = now.reason;
                saved.short_of = now.short_of;
                GIANT_CHECK(f.walkers.resume(f.state.scene, p, saved).empty());
            }
            if (k > wait) at.position.y = std::max(at.position.y - 0.1, -0.05);
            if (driven || k > wait) f.physics.drive_posed(f.state.scene, {{lift, at}}, 0.1);
            f.nav.update(f.state.scene);
            GIANT_CHECK(f.run("step_physics", {{"seconds", 0.1}}).ok);
        }
        const WalkerState::Walker& w = f.walkers.walkers().at(p);
        GIANT_CHECK(w.feet.y < 0.2 && w.phase == WalkerState::Phase::arrived && (kind == 3) == (w.feet.x < 34.0));
    }
}

GIANT_TEST("walkers: landed on a terrace with stairs, its way looked for in the air over the ground beside it, one finds the stairs") {
    int came = 0, landed = 0;
    for (const double x : {38.3, 38.6, 39.0, 39.5}) {
        for (const float speed : {4.0f, 6.0f, 9.0f}) {
            for (const double high : {2.0, 6.0, 8.0, 12.0}) {
                Fixture f;
                const auto box = [&](const DVec3& at, const DVec3& size) { return f.create({{"shape", "cube"}, {"position", {at.x, at.y, at.z}}, {"scale", {size.x, size.y, size.z}}}); };
                box({32.0, -0.5, 32.0}, {80.0, 1.0, 80.0});
                box({32.0, 1.5, 32.0}, {12.0, 3.0, 8.0}); // (3 m high, stairs down its far side)
                for (int k = 0; k < 11; ++k) box({26.0 - 0.35 * (k + 0.5), 0.5 * (2.75 - 0.25 * k), 32.0}, {0.35, 2.75 - 0.25 * k, 3.0});
                const world::EntityId p = f.person(50.0, 50.0);
                GIANT_CHECK(f.run("simulate", {{"on", true}}).ok);
                const auto step = [&] {
                    f.nav.update(f.state.scene);
                    GIANT_CHECK(f.run("step_physics", {{"seconds", 0.05}}).ok);
                };
                f.nav.follow(f.state.scene, f.state.scene.untaken_changes());
                for (int k = 0; k < 20; ++k) step();
                WalkerState::Resume flying;
                flying.feet = {x, 3.0 + high, 32.0};
                flying.velocity = {-speed, 2.0f, 0.0f};
                flying.target = {45.0, 0.0, 32.0};
                flying.phase = WalkerState::Phase::walking;
                GIANT_CHECK(f.walkers.resume(f.state.scene, p, flying).empty());
                bool on_it = false;
                WalkerState::Phase now = WalkerState::Phase::walking;
                // (What the map takes to build, on a slow machine, is no time of its.)
                for (int k = 0; k < 1600 && now != WalkerState::Phase::arrived && now != WalkerState::Phase::failed; k += f.nav.building() != 0 && k > 50 ? 0 : 1) {
                    step();
                    const WalkerState::Walker& w = f.walkers.walkers().at(p);
                    now = w.phase;
                    on_it = on_it || (k > 40 && w.feet.y > 2.9 && w.feet.y < 3.1);
                }
                landed += on_it ? 1 : 0;
                came += on_it && now == WalkerState::Phase::arrived ? 1 : 0;
            }
        }
    }
    std::printf("    %d of %d who landed on it came down by the stairs\n", came, landed);
    GIANT_CHECK(landed >= 30 && came == landed);
}

// GIANT_ROOF_SEED: other roofs.
GIANT_TEST("walkers stress: crowds of 60 and 200 sent down off a roof no way leads from stop behind those at its edge: hardly any is pushed over it, all say so soon") {
    const std::string seed_text = giant::environment_path("GIANT_ROOF_SEED").string();
    std::mt19937 rng(seed_text.empty() ? 7u : static_cast<u32>(std::strtoul(seed_text.c_str(), nullptr, 10)));
    const auto any = [&](double lo, double hi) { return lo + (hi - lo) * static_cast<double>(rng() % 10001) / 10000.0; };
#ifdef NDEBUG
    const std::vector<int> crowds = {60, 60, 60, 60, 200, 200};
#else
    const std::vector<int> crowds = {60};
#endif
    int fell = 0, told = 0, all = 0;
    double slowest = 0.0;
    for (const int many : crowds) {
        Fixture f;
        f.create({{"shape", "plane"}, {"position", {32.0, 0.0, 32.0}}, {"scale", {120.0, 1.0, 120.0}}});
        const int side = static_cast<int>(std::ceil(std::sqrt(static_cast<double>(many))));
        const double wide = 1.35 * side + 3.0, yaw = any(0.0, 90.0);
        f.create({{"shape", "cube"}, {"position", {32.0, 3.9, 32.0}}, {"scale", {wide, 0.2, wide}}, {"rotation", {{"yaw", yaw}}}});
        std::vector<world::EntityId> who;
        for (int k = 0; k < many; ++k) {
            const double x = 32.0 + 0.9 * (k % side - 0.5 * side) + any(-0.1, 0.1);
            const double z = 32.0 + 0.9 * (k / side - 0.5 * side) + any(-0.1, 0.1);
            who.push_back(f.create({{"shape", "cube"}, {"position", {x, 4.92, z}}, {"scale", {0.5, 1.8, 0.5}}, {"body", "none"}}));
        }
        GIANT_CHECK(f.run("simulate", {{"on", true}}).ok);
        for (const world::EntityId id : who) GIANT_CHECK(f.run("walk_to", {{"id", id}, {"to", {32.0 + 0.5 * wide + 3.0, 0.0, 32.0}}}).ok);
        const auto step = [&] {
            f.nav.update(f.state.scene);
            GIANT_CHECK(f.run("step_physics", {{"seconds", 0.05}}).ok);
        };
        double t = 0.0;
        for (bool walking = true; walking && t < 120.0; t += 0.05) {
            step();
            walking = std::any_of(who.begin(), who.end(), [&](world::EntityId id) {
                const WalkerState::Phase now = f.walkers.walkers().at(id).phase;
                return now != WalkerState::Phase::arrived && now != WalkerState::Phase::failed;
            });
        }
        slowest = std::max(slowest, t);
        for (int k = 0; k < 100; ++k) step(); // (and at rest none is shoved over it either)
        for (const world::EntityId id : who) {
            const WalkerState::Walker& w = f.walkers.walkers().at(id);
            ++all;
            fell += w.feet.y < 3.5 ? 1 : 0;
            told += w.phase == WalkerState::Phase::failed && std::fabs(w.short_of + 4.0) < 0.1 && w.feet.y > 3.5 ? 1 : 0;
        }
    }
    std::printf("    %d of %d say there is no way down, %d went over the edge, the slowest crowd after %.0f s\n", told, all, fell, slowest);
    GIANT_CHECK(fell + told == all && 100 * fell <= all && slowest < 90.0);
}

// GIANT_DOOR_SEED: other starts.
GIANT_TEST("walkers stress: two streams meet in a doorway just as wide as two of them: all come through, none is left in another or slipping") {
    const std::string seed_text = giant::environment_path("GIANT_DOOR_SEED").string();
#ifdef NDEBUG
    u32 first = 1, last = 6;
#else
    u32 first = 1, last = 1;
#endif
    if (!seed_text.empty()) first = last = static_cast<u32>(std::strtoul(seed_text.c_str(), nullptr, 10));
    int came = 0, all = 0;
    double nearest = 100.0, slowest = 0.0, fastest = 0.0;
    int flung = 0;
    for (u32 seed = first; seed <= last; ++seed) {
        for (const int each : {1, 3, 8, 15}) {
            // (A thin wall, and one as deep as a passage.)
            for (const double thick : {0.15, 1.2}) {
                std::mt19937 rng(seed * 100 + static_cast<u32>(each));
                const auto any = [&](double lo, double hi) { return lo + (hi - lo) * static_cast<double>(rng() % 10001) / 10000.0; };
                Fixture f;
                f.create({{"shape", "plane"}, {"position", {32.0, 0.0, 32.0}}, {"scale", {60.0, 1.0, 60.0}}});
                const double x = 32.0 + any(-0.25, 0.25), z = 32.0 + any(-0.25, 0.25);
                for (const double side : {-1.0, 1.0}) f.create({{"shape", "cube"}, {"position", {x, 1.5, z + side * 8.0}}, {"scale", {thick, 3.0, 15.0}}});
                std::vector<world::EntityId> who;
                std::vector<double> goes;
                for (int k = 0; k < 2 * each; ++k) {
                    const double side = k % 2 == 0 ? -1.0 : 1.0;
                    who.push_back(f.person(x + side * (2.5 + 0.8 * (k / 6)), z - 1.0 + 0.9 * (k / 2 % 3) + any(-0.1, 0.1)));
                    goes.push_back(-side);
                }
                GIANT_CHECK(f.run("simulate", {{"on", true}}).ok);
                GIANT_CHECK(f.run("step_physics", {{"seconds", 0.1}}).ok);
                for (usize k = 0; k < who.size(); ++k) GIANT_CHECK(f.run("walk_to", {{"id", who[k]}, {"to", {x + goes[k] * 5.0, 0.0, z + any(-3.0, 3.0)}}}).ok);
                int tenths = 0;
                std::vector<DVec3> stood;
                for (const world::EntityId id : who) stood.push_back(f.walkers.walkers().at(id).feet);
                for (bool walking = true; walking && tenths < 1200; ++tenths) {
                    f.nav.update(f.state.scene);
                    // (A step at a time: none flung out of another it was in.)
                    for (int k = 0; k < 6; ++k) {
                        GIANT_CHECK(f.run("step_physics", {{"seconds", 1.0 / 60.0}}).ok);
                        for (usize p = 0; p < who.size(); ++p) {
                            const DVec3 feet = f.walkers.walkers().at(who[p]).feet;
                            const double pace = 60.0 * std::hypot(feet.x - stood[p].x, feet.z - stood[p].z);
                            fastest = std::max(fastest, pace);
                            flung += pace > 4.0 ? 1 : 0;
                            stood[p] = feet;
                        }
                    }
                    walking = false;
                    for (const world::EntityId id : who) {
                        const WalkerState::Phase now = f.walkers.walkers().at(id).phase;
                        walking = walking || (now != WalkerState::Phase::arrived && now != WalkerState::Phase::failed);
                    }
                }
                slowest = std::max(slowest, 0.1 * tenths);
                // (The last to come may be in another still as it arrives: it goes on out of them.)
                const auto parted = [&] {
                    return std::none_of(who.begin(), who.end(), [&](world::EntityId id) {
                        const WalkerState::Walker& w = f.walkers.walkers().at(id);
                        return w.slips || w.past != 0;
                    });
                };
                for (int k = 0; k < 30 && !parted(); ++k) GIANT_CHECK(f.run("step_physics", {{"seconds", 0.1}}).ok);
                for (usize p = 0; p < who.size(); ++p) {
                    const WalkerState::Walker& w = f.walkers.walkers().at(who[p]);
                    const bool there = w.phase == WalkerState::Phase::arrived && (w.feet.x - x) * goes[p] > 0.0 && std::hypot(w.feet.x - w.target.x, w.feet.z - w.target.z) < 2.0;
                    ++all;
                    came += there ? 1 : 0;
                    if (!there) std::printf("    seed %u, %d each way, wall %.2f: one %zu %s %.2f m through (%s)\n", seed, each, thick, p, w.phase == WalkerState::Phase::arrived ? "arrived" : "ended", (w.feet.x - x) * goes[p], w.reason.c_str());
                    GIANT_CHECK(!w.slips && w.past == 0);
                    for (usize q = p + 1; q < who.size(); ++q) {
                        const WalkerState::Walker& o = f.walkers.walkers().at(who[q]);
                        nearest = std::min(nearest, std::hypot(w.feet.x - o.feet.x, w.feet.z - o.feet.z));
                    }
                }
            }
        }
    }
    std::printf("    %d of %d came through, the slowest crowd in %.0f s; the two nearest each other end %.2f m apart; at most %.1f m/s, %d steps over 4\n", came, all, slowest, nearest, fastest, flung);
    // (About one in two thousand comes to rest beside others farther out than that.)
    GIANT_CHECK(came * 100 >= all * 98 && nearest > 0.35 && flung == 0);
}

// GIANT_DOOR_SEED: other starts.
GIANT_TEST("walkers stress: a door shut on a crowd sent through it: all give up before it, nobody past it, nobody left standing in another or slipping") {
    const std::string seed_text = giant::environment_path("GIANT_DOOR_SEED").string();
#ifdef NDEBUG
    std::vector<u32> seeds = {1, 2, 3};
#else
    std::vector<u32> seeds = {1}; // (with every access checked it takes 20 times as long)
#endif
    if (!seed_text.empty()) seeds = {static_cast<u32>(std::strtoul(seed_text.c_str(), nullptr, 10))};
    usize runs = 0;
    double nearest = 100.0;
    for (const u32 seed : seeds) {
        // People standing by the door and ten sent; nobody standing there and thirty sent.
        for (const int crowd : {6, 0}) {
#ifndef NDEBUG
            if (crowd == 0) continue;
#endif
            std::mt19937 rng(seed);
            const auto off_grid = [&] { return 0.03 * (static_cast<double>(rng() % 2001) / 1000.0 - 1.0); };
            Fixture f;
            f.create({{"shape", "plane"}, {"position", {32.0, 0.0, 32.0}}, {"scale", {60.0, 1.0, 60.0}}});
            // (A wall across, with a door two metres wide.)
            for (const double z : {16.5, 47.5}) f.create({{"shape", "cube"}, {"position", {30.0, 1.5, z}}, {"scale", {0.5, 3.0, 29.0}}});
            std::vector<world::EntityId> standing, sent;
            std::vector<DVec3> places;
            for (int k = 0; k < crowd; ++k) {
                standing.push_back(f.person(27.0, 30.0 + 0.8 * k));
                places.push_back({28.6, 0.0, 30.2 + 0.7 * k});
            }
            const int many = crowd == 0 ? 30 : 10;
            for (int k = 0; k < many; ++k) sent.push_back(f.person(18.0 + 1.3 * (k / 6) + off_grid(), 28.5 + 1.3 * (k % 6) + off_grid()));
            GIANT_CHECK(f.run("simulate", {{"on", true}}).ok);
            const auto step = [&f](int tenths) {
                for (int k = 0; k < tenths; ++k) {
                    f.nav.update(f.state.scene);
                    GIANT_CHECK(f.run("step_physics", {{"seconds", 0.1}}).ok);
                }
            };
            step(1);
            for (usize k = 0; k < standing.size(); ++k) GIANT_CHECK(f.run("walk_to", {{"id", standing[k]}, {"to", {places[k].x, 0.0, places[k].z}}}).ok);
            step(40);
            for (const world::EntityId id : sent) GIANT_CHECK(f.run("walk_to", {{"id", id}, {"to", {36.0, 0.0, 32.0}}}).ok);
            // (Shut behind their backs: their ways lead through it still.)
            step(10);
            f.create({{"shape", "cube"}, {"position", {30.0, 1.0, 32.0}}, {"scale", {0.6, 2.0, 2.3}}});
            usize failed = 0;
            for (int tenths = 0; tenths < 6000 && failed < sent.size(); tenths += 5) {
                step(5);
                failed = 0;
                for (const world::EntityId id : sent) failed += f.walkers.walkers().at(id).phase == WalkerState::Phase::failed ? usize{1} : usize{0};
            }
            GIANT_CHECK(failed == sent.size());
            // (One come to rest in another goes back out of it, for a quarter of a minute at most; one who stood
            // there and was moved on tries a few times to get back to its place, half a minute between.)
            step(1500);
            std::vector<world::EntityId> all = standing;
            all.insert(all.end(), sent.begin(), sent.end());
            usize in_others = 0;
            for (usize p = 0; p < all.size(); ++p) {
                const WalkerState::Walker& w = f.walkers.walkers().at(all[p]);
                GIANT_CHECK(!w.slips && w.feet.x < 30.0 && std::fabs(w.feet.y) < 0.1);
                for (usize q = p + 1; q < all.size(); ++q) {
                    const WalkerState::Walker& o = f.walkers.walkers().at(all[q]);
                    const double apart = std::hypot(w.feet.x - o.feet.x, w.feet.z - o.feet.z);
                    nearest = std::min(nearest, apart);
                    // (Thirty pressing on a door push up to some 15 cm into each other, slipping or not; one
                    // that slipped into a crowd with no way on stood half in another, or right on it.)
                    in_others += apart < 0.25 ? usize{1} : usize{0};
                }
            }
            if (in_others > 0) std::printf("    seed %u, %d standing by: %zu pairs stand in each other\n", seed, crowd, in_others);
            GIANT_CHECK(in_others == 0);
            ++runs;
        }
    }
    std::printf("    %zu crowds: the two nearest each other end %.2f m apart\n", runs, nearest);
}

// GIANT_CROWD_SEED: another crowd.
GIANT_TEST("walkers stress: people crossing both ways through rows of people standing: those standing step aside without going to and fro, and all are back in their places") {
    const std::string seed_text = giant::environment_path("GIANT_CROWD_SEED").string();
#ifdef NDEBUG
    std::vector<u32> seeds = {1, 2, 3, 4, 5, 6};
#else
    std::vector<u32> seeds = {1}; // (with every access checked it takes 20 times as long)
#endif
    if (!seed_text.empty()) seeds = {static_cast<u32>(std::strtoul(seed_text.c_str(), nullptr, 10))};
    usize through = 0, sent_in_all = 0, turns = 0, stood = 0, left_off = 0;
    double off = 0.0;
    for (const u32 seed : seeds) {
        std::mt19937 rng(seed);
        const auto unit = [&] { return static_cast<double>(rng() % 100001) / 100000.0; };
        const double apart = seed % 2 == 0 ? 0.9 : 1.0;
        Fixture f;
        f.create({{"shape", "plane"}, {"position", {32.0, 0.0, 32.0}}, {"scale", {60.0, 1.0, 60.0}}});
        for (const double z : {27.5, 36.5}) f.create({{"shape", "cube"}, {"position", {30.0, 1.5, z}}, {"scale", {30.0, 3.0, 1.0}}});
        std::vector<world::EntityId> standing, sent;
        std::vector<DVec3> places;
        for (int r = 0; r < 2; ++r) {
            for (double z = 28.5; z <= 35.5; z += apart) {
                standing.push_back(f.person(29.0 + 1.5 * r, z));
                places.push_back({30.0 + 1.5 * r, 0.0, z});
            }
        }
        for (int k = 0; k < 10; ++k) sent.push_back(f.person((k < 5 ? 16.0 : 42.0) + unit(), 29.0 + 1.5 * (k % 5) + 0.3 * unit()));
        GIANT_CHECK(f.run("simulate", {{"on", true}}).ok);
        std::vector<double> last(standing.size(), 0.0);
        const auto step = [&] {
            f.nav.update(f.state.scene);
            GIANT_CHECK(f.run("step_physics", {{"seconds", 0.05}}).ok);
            for (usize k = 0; k < standing.size(); ++k) {
                const double v = static_cast<double>(f.walkers.walkers().at(standing[k]).velocity.z);
                if (std::fabs(v) < 0.7) continue;
                turns += v * last[k] < 0.0 ? usize{1} : usize{0};
                last[k] = v;
            }
        };
        f.nav.update(f.state.scene);
        GIANT_CHECK(f.run("step_physics", {{"seconds", 0.05}}).ok);
        for (usize k = 0; k < standing.size(); ++k) GIANT_CHECK(f.run("walk_to", {{"id", standing[k]}, {"to", {places[k].x, 0.0, places[k].z}}}).ok);
        for (int k = 0; k < 80; ++k) step();
        for (usize k = 0; k < standing.size(); ++k) places[k] = f.walkers.walkers().at(standing[k]).feet;
        for (usize k = 0; k < sent.size(); ++k) {
            GIANT_CHECK(f.run("walk_to", {{"id", sent[k]}, {"to", {k < 5 ? 43.0 : 17.0, 0.0, 29.0 + 1.5 * static_cast<double>(rng() % 5)}}}).ok);
        }
        const auto still_on = [&] {
            for (const world::EntityId id : sent) {
                const WalkerState::Phase phase = f.walkers.walkers().at(id).phase;
                if (phase != WalkerState::Phase::arrived && phase != WalkerState::Phase::failed) return true;
            }
            return false;
        };
        for (int k = 0; k < 2400 && still_on(); ++k) step();
        for (int k = 0; k < 600; ++k) step();
        for (const world::EntityId id : sent) through += f.walkers.walkers().at(id).phase == WalkerState::Phase::arrived ? usize{1} : usize{0};
        sent_in_all += sent.size();
        stood += standing.size();
        for (usize k = 0; k < standing.size(); ++k) {
            const DVec3 at = f.walkers.walkers().at(standing[k]).feet;
            const double from_place = std::hypot(at.x - places[k].x, at.z - places[k].z);
            off = std::max(off, from_place);
            left_off += from_place > 0.25 ? usize{1} : usize{0};
        }
    }
    std::printf("    %zu of %zu through both ways; %zu of %zu standing are off their place, at most %.2f m; they turned about %zu times\n", through, sent_in_all,
                left_off, stood, off, turns);
    // (One pressed against a wall by several, another standing behind it, has nowhere to go: a few in a hundred.)
    GIANT_CHECK(10 * through >= 8 * sent_in_all && 20 * left_off <= stood + 20 && turns <= 15 * seeds.size() + 15);
}

GIANT_TEST("walkers: one stepping aside goes at its own pace whatever its size, and told to stop stays where it is") {
    Fixture f;
    std::unordered_map<world::EntityId, float> sizes;
    f.walkers.size_of = [&](world::EntityId id) {
        const auto it = sizes.find(id);
        return it != sizes.end() ? it->second : 1.0f;
    };
    f.create({{"shape", "plane"}, {"position", {32.0, 0.0, 32.0}}, {"scale", {60.0, 1.0, 60.0}}});
    for (const double z : {27.5, 36.5}) f.create({{"shape", "cube"}, {"position", {30.0, 3.0, z}}, {"scale", {30.0, 6.0, 1.0}}});
    std::vector<world::EntityId> standing, sent;
    for (double z = 28.5; z <= 35.5; z += 1.0) standing.push_back(f.person(30.0, z));
    const world::EntityId big = f.person(33.0, 32.0);
    sizes[big] = 2.5f;
    for (const double z : {28.6, 30.9, 35.2}) (void)f.person(33.0, z); // (beside it no gap either)
    for (int k = 0; k < 8; ++k) sent.push_back(f.person(20.0 + 1.5 * (k / 4), 30.0 + 1.2 * (k % 4)));
    GIANT_CHECK(f.run("simulate", {{"on", true}}).ok);
    const auto step = [&f] {
        f.nav.update(f.state.scene);
        GIANT_CHECK(f.run("step_physics", {{"seconds", 0.05}}).ok);
    };
    step();
    for (usize k = 0; k < standing.size(); ++k) GIANT_CHECK(f.run("walk_to", {{"id", standing[k]}, {"to", {30.0, 0.0, 28.5 + static_cast<double>(k)}}}).ok);
    GIANT_CHECK(f.run("walk_to", {{"id", big}, {"to", {33.0, 0.0, 32.0}}}).ok);
    for (int k = 0; k < 60; ++k) step();
    for (usize k = 0; k < sent.size(); ++k) GIANT_CHECK(f.run("walk_to", {{"id", sent[k]}, {"to", {42.0, 0.0, 30.0 + 1.2 * static_cast<double>(k % 4)}}}).ok);
    world::EntityId halted = 0;
    bool big_moved = false;
    for (int k = 0; k < 1200; ++k) {
        step();
        for (const auto& [id, w] : f.walkers.walkers()) {
            if (w.phase != WalkerState::Phase::arrived) continue;
            GIANT_CHECK(std::hypot(w.velocity.x, w.velocity.z) <= WalkerState::sized(w).speed * 1.001f);
            big_moved = big_moved || (id == big && w.aside);
            if (big_moved && halted == 0 && w.aside && std::hypot(w.feet.x - w.aside->from.x, w.feet.z - w.aside->from.z) > 0.2) halted = id;
        }
        if (halted != 0) {
            GIANT_CHECK(f.walkers.halt(halted) && !f.walkers.walkers().at(halted).aside);
            break;
        }
    }
    GIANT_CHECK(big_moved && halted != 0);
    // The others called off, nobody is held up: it does not go back.
    for (const world::EntityId id : sent) GIANT_CHECK(f.walkers.halt(id));
    const DVec3 at = f.walkers.walkers().at(halted).feet;
    for (int k = 0; k < 100; ++k) step();
    const DVec3 now = f.walkers.walkers().at(halted).feet;
    GIANT_CHECK(std::hypot(now.x - at.x, now.z - at.z) < 0.1);
}

GIANT_TEST("walkers stress: crowds sent to one spot in the open, against a wall, in a corner, in a room through its door and with giants among them all come to rest close round it") {
    const std::string seed_text = giant::environment_path("GIANT_CROWD_SEED").string();
    std::mt19937 rng(seed_text.empty() ? 4242u : static_cast<u32>(std::strtoul(seed_text.c_str(), nullptr, 10)));
    const auto unit = [&] { return static_cast<double>(rng() % 100001) / 100000.0; };
    const char* const names[] = {"open", "wall", "corner", "room", "giants"};
#ifdef NDEBUG
    constexpr int k_first = 0;
#else
    constexpr int k_first = 2; // (with every access checked it takes 20 times as long: the harder ones)
#endif
    for (int place = k_first; place < 5; ++place) {
        Fixture f;
        std::unordered_map<world::EntityId, float> sizes;
        f.walkers.size_of = [&](world::EntityId id) {
            const auto it = sizes.find(id);
            return it != sizes.end() ? it->second : 1.0f;
        };
        f.create({{"shape", "plane"}, {"position", {32.0, 0.0, 32.0}}, {"scale", {60.0, 1.0, 60.0}}});
        const auto wall = [&](double x, double z, double wx, double wz) {
            f.create({{"shape", "cube"}, {"position", {x, 1.5, z}}, {"scale", {wx, 3.0, wz}}});
        };
        // (A fence round the floor: none is shoved off its edge.)
        wall(2.0, 32.0, 0.5, 60.0);
        wall(62.0, 32.0, 0.5, 60.0);
        wall(32.0, 2.0, 60.0, 0.5);
        wall(32.0, 62.0, 60.0, 0.5);
        const double sx = 32.0, sz = 40.0;
        if (place == 1) wall(sx, sz + 0.8, 24.0, 0.4);
        if (place == 2) {
            wall(sx, sz + 0.8, 20.0, 0.4);
            wall(sx + 0.8, sz - 5.0, 0.4, 12.0);
        }
        if (place == 3) {
            // A room 10 m by 10 m, a door 2 m wide on the side they come from.
            wall(sx, sz + 5.0, 10.4, 0.4);
            wall(sx - 5.0, sz, 0.4, 10.0);
            wall(sx + 5.0, sz, 0.4, 10.0);
            wall(sx - 3.0, sz - 5.0, 4.0, 0.4);
            wall(sx + 3.0, sz - 5.0, 4.0, 0.4);
        }
        const usize count = place == 3 ? 40 : 30 + rng() % 40;
        std::vector<world::EntityId> crowd;
        double room = 0.0;
        for (usize k = 0; k < count; ++k) {
            const world::EntityId id = f.person(8.0 + 1.6 * static_cast<double>(k % 28) + 0.3 * unit(), 8.0 + 2.0 * static_cast<double>(k / 28) + 0.3 * unit());
            if (place == 4 && k % 9 == 4) sizes[id] = 2.0f + static_cast<float>(unit());
            crowd.push_back(id);
        }
        GIANT_CHECK(f.run("simulate", {{"on", true}}).ok);
        for (const world::EntityId id : crowd) GIANT_CHECK(f.run("walk_to", {{"id", id}, {"to", {sx, 0.0, sz}}}).ok);
        usize there = 0;
        double seconds = 0.0;
        for (; seconds < 240.0 && there < count; seconds += 0.1) {
            f.nav.follow(f.state.scene, f.state.scene.untaken_changes());
            f.nav.update(f.state.scene);
            GIANT_CHECK(f.run("step_physics", {{"seconds", 0.1}}).ok);
            there = 0;
            for (const world::EntityId id : crowd) there += f.walkers.walkers().at(id).phase == WalkerState::Phase::arrived ? usize{1} : usize{0};
        }
        // (The last one there may still be going by another as it stops: a few seconds on they stand as they will.)
        for (int k = 0; k < 50; ++k) {
            f.nav.update(f.state.scene);
            GIANT_CHECK(f.run("step_physics", {{"seconds", 0.1}}).ok);
        }
        double out = 0.0, sum = 0.0, closest = 1e9;
        std::vector<double> offs;
        usize failed = 0;
        for (usize a = 0; a < count; ++a) {
            const WalkerState::Walker& w = f.walkers.walkers().at(crowd[a]);
            const double off = std::hypot(w.feet.x - sx, w.feet.z - sz);
            out = std::max(out, off);
            offs.push_back(off);
            sum += off;
            room += nav::room_of(w.radius());
            failed += w.phase == WalkerState::Phase::failed ? usize{1} : usize{0};
            for (usize b = a + 1; b < count; ++b) {
                const WalkerState::Walker& o = f.walkers.walkers().at(crowd[b]);
                closest = std::min(closest, std::hypot(w.feet.x - o.feet.x, w.feet.z - o.feet.z) / static_cast<double>(w.radius() + o.radius()));
            }
        }
        // The disc they fill in the open; half of one against a wall, a quarter in a corner.
        const double share = place == 1 ? 0.5 : (place == 2 ? 0.25 : 1.0);
        const double disc = 0.525 * std::sqrt(room / share);
        std::sort(offs.begin(), offs.end());
        const double most = offs[count * 9 / 10];
        std::printf("    %s: %zu of %zu come to rest in %.0f s (%zu failed), nine of ten within %.1f m, the outermost %.1f m, the mean %.1f m from the spot (a full disc %.1f m), closest %.2f of touching\n",
                    names[place], there, count, seconds, failed, most, out, sum / static_cast<double>(count), disc, closest);
        GIANT_CHECK(there == count);
        // (Along a wall a row of them may be left standing behind each other once those who kept them there have gone
        // round: how far its last one is out is chance.)
        GIANT_CHECK(most < 1.3 * disc + 1.0 && out < 2.2 * disc + 1.0);
        GIANT_CHECK(closest > 0.85);
    }
}

// GIANT_CROWD_SEED: other crowds.
GIANT_TEST("walkers stress: crowds by a ledge, two side by side, one a floor under another and giants too wide for a character all come to rest, none over the edge") {
    const std::string seed_text = giant::environment_path("GIANT_CROWD_SEED").string();
    std::mt19937 rng(seed_text.empty() ? 7u : static_cast<u32>(std::strtoul(seed_text.c_str(), nullptr, 10)));
    const auto unit = [&] { return static_cast<double>(rng() % 100001) / 100000.0; };
    std::unordered_map<world::EntityId, float> sizes;
    const auto prepare = [&](Fixture& f) {
        sizes.clear();
        f.walkers.size_of = [&](world::EntityId id) {
            const auto it = sizes.find(id);
            return it != sizes.end() ? it->second : 1.0f;
        };
    };
    // Steps until all have come to rest or given up: the seconds it took.
    const auto settle = [&](Fixture& f, const std::vector<world::EntityId>& who, double most) {
        double seconds = 0.0;
        for (; seconds < most; seconds += 0.1) {
            f.nav.follow(f.state.scene, f.state.scene.untaken_changes());
            f.nav.update(f.state.scene);
            GIANT_CHECK(f.run("step_physics", {{"seconds", 0.1}}).ok);
            const bool all = std::all_of(who.begin(), who.end(), [&](world::EntityId id) {
                const WalkerState::Phase p = f.walkers.walkers().at(id).phase;
                return p == WalkerState::Phase::arrived || p == WalkerState::Phase::failed;
            });
            if (all) break;
        }
        return seconds;
    };
    const auto arrived = [&](Fixture& f, const std::vector<world::EntityId>& who) {
        return static_cast<usize>(std::count_if(who.begin(), who.end(), [&](world::EntityId id) { return f.walkers.walkers().at(id).phase == WalkerState::Phase::arrived; }));
    };
    // A slab 4 m up, 20 or 40 sent to a spot 0.6 to 3 m from its edge.
    for (const double edge : {0.6, 1.0, 2.0, 3.0}) {
        Fixture f;
        prepare(f);
        f.create({{"shape", "plane"}, {"position", {32.0, 0.0, 32.0}}, {"scale", {60.0, 1.0, 60.0}}});
        f.create({{"shape", "cube"}, {"position", {22.0, 3.9, 32.0}}, {"scale", {20.0, 0.2, 40.0}}}); // (its edge at x 32)
        std::vector<world::EntityId> crowd;
        const int count = edge > 1.5 ? 40 : 24;
        for (int k = 0; k < count; ++k) {
            crowd.push_back(f.create({{"shape", "cube"}, {"position", {14.0 + 1.4 * (k % 8) + 0.3 * unit(), 4.9, 18.0 + 1.4 * (k / 8) + 0.3 * unit()}}, {"scale", {0.5, 1.8, 0.5}}, {"body", "none"}}));
        }
        GIANT_CHECK(f.run("simulate", {{"on", true}}).ok);
        for (const world::EntityId id : crowd) {
            GIANT_CHECK(f.run("walk_to", {{"id", id}, {"to", {32.0 - edge, 4.0, 36.0}}}).ok);
        }
        const double seconds = settle(f, crowd, 200.0);
        usize fell = 0;
        double out = 0.0;
        for (const world::EntityId id : crowd) {
            const WalkerState::Walker& w = f.walkers.walkers().at(id);
            fell += w.feet.y < 3.0 ? usize{1} : usize{0};
            if (w.feet.y >= 3.0) out = std::max(out, std::hypot(w.feet.x - (32.0 - edge), w.feet.z - 36.0));
        }
        std::printf("    %d sent to %.1f m from a ledge: %zu came to rest in %.0f s, the outermost %.1f m, %zu went over it\n", count, edge, arrived(f, crowd), seconds, out, fell);
        GIANT_CHECK(arrived(f, crowd) == crowd.size() && fell == 0 && out < 7.0);
    }
    // Two crowds, their spots 1.2 to 2.1 m apart.
    for (int k = 0; k < 3; ++k) {
        Fixture f;
        prepare(f);
        f.create({{"shape", "plane"}, {"position", {32.0, 0.0, 32.0}}, {"scale", {60.0, 1.0, 60.0}}});
        const double apart = 1.2 + 0.9 * unit();
        std::vector<world::EntityId> crowd;
        for (int n = 0; n < 60; ++n) crowd.push_back(f.person(10.0 + 1.5 * (n % 12) + 0.4 * unit() + (n % 2 == 0 ? 0.0 : 18.0), 10.0 + 1.5 * (n / 12) + 0.4 * unit()));
        GIANT_CHECK(f.run("simulate", {{"on", true}}).ok);
        for (usize n = 0; n < crowd.size(); ++n) GIANT_CHECK(f.run("walk_to", {{"id", crowd[n]}, {"to", {30.0 + (n % 2 == 0 ? 0.0 : apart), 0.0, 40.0}}}).ok);
        const double seconds = settle(f, crowd, 200.0);
        double out = 0.0;
        for (const world::EntityId id : crowd) out = std::max(out, std::hypot(f.walkers.walkers().at(id).feet.x - 30.0, f.walkers.walkers().at(id).feet.z - 40.0));
        std::printf("    two crowds of 30, %.1f m apart: %zu of %zu came to rest in %.0f s, the outermost %.1f m\n", apart, arrived(f, crowd), crowd.size(), seconds, out);
        GIANT_CHECK(arrived(f, crowd) == crowd.size() && out < 9.0);
    }
    // One sent under a crowd standing a floor up: to its spot.
    {
        Fixture f;
        prepare(f);
        f.create({{"shape", "plane"}, {"position", {32.0, 0.0, 32.0}}, {"scale", {60.0, 1.0, 60.0}}});
        f.create({{"shape", "cube"}, {"position", {32.0, 3.9, 32.0}}, {"scale", {20.0, 0.2, 20.0}}});
        std::vector<world::EntityId> crowd;
        for (int k = 0; k < 40; ++k) crowd.push_back(f.create({{"shape", "cube"}, {"position", {26.0 + 1.4 * (k % 8), 4.9, 24.0 + 1.4 * (k / 8)}}, {"scale", {0.5, 1.8, 0.5}}, {"body", "none"}}));
        GIANT_CHECK(f.run("simulate", {{"on", true}}).ok);
        for (const world::EntityId id : crowd) GIANT_CHECK(f.run("walk_to", {{"id", id}, {"to", {32.0, 4.0, 34.0}}}).ok);
        settle(f, crowd, 120.0);
        // (The map has one floor a place, the upper one: it is given its way.)
        const world::EntityId under = f.person(12.0, 34.0);
        GIANT_CHECK(f.run("step_physics", {{"seconds", 0.1}}).ok);
        const std::vector<DVec3> way = {{12.0, 0.0, 34.0}, {32.0, 0.0, 34.0}};
        GIANT_CHECK(f.walkers.walk_to(f.state.scene, under, {32.0, 0.0, 34.0}, 1.4f, &way).empty());
        settle(f, {under}, 60.0);
        const WalkerState::Walker& w = f.walkers.walkers().at(under);
        const double off = std::hypot(w.feet.x - 32.0, w.feet.z - 34.0);
        std::printf("    one sent under %zu standing a floor up: %s %.2f m from its spot, at %.1f m\n", crowd.size(), WalkerState::to_string(w.phase), off, w.feet.y);
        GIANT_CHECK(w.phase == WalkerState::Phase::arrived && off < 0.5 && w.feet.y < 1.0);
    }
    // Giants that stride (seven times a person: 1.75 m from the middle).
    {
        Fixture f;
        prepare(f);
        f.create({{"shape", "plane"}, {"position", {32.0, 0.0, 32.0}}, {"scale", {200.0, 1.0, 200.0}}});
        std::vector<world::EntityId> crowd;
        for (int k = 0; k < 12; ++k) {
            const double size = 7.0 + 2.0 * unit();
            crowd.push_back(f.create({{"shape", "cube"}, {"position", {4.0 + 9.0 * (k % 6) + unit(), 0.9 * size, -30.0 + 9.0 * (k / 6) + unit()}}, {"scale", {0.5, 1.8, 0.5}}, {"body", "none"}}));
            sizes[crowd.back()] = static_cast<float>(size);
        }
        GIANT_CHECK(f.run("simulate", {{"on", true}}).ok);
        for (const world::EntityId id : crowd) GIANT_CHECK(f.run("walk_to", {{"id", id}, {"to", {32.0, 0.0, 40.0}}}).ok);
        const double seconds = settle(f, crowd, 200.0);
        double out = 0.0;
        for (const world::EntityId id : crowd) out = std::max(out, std::hypot(f.walkers.walkers().at(id).feet.x - 32.0, f.walkers.walkers().at(id).feet.z - 40.0));
        std::printf("    twelve giants: %zu came to rest in %.0f s, the outermost %.1f m\n", arrived(f, crowd), seconds, out);
        GIANT_CHECK(arrived(f, crowd) == crowd.size() && out < 16.0);
    }
}

GIANT_TEST("walkers stress: narrow bridges, steps, a small platform and a floating one: nobody walks off, and giants alone reach their spot") {
    const std::string seed_text = giant::environment_path("GIANT_CROWD_SEED").string();
    std::mt19937 rng(seed_text.empty() ? 7u : static_cast<u32>(std::strtoul(seed_text.c_str(), nullptr, 10)));
    const auto unit = [&] { return static_cast<double>(rng() % 100001) / 100000.0; };
    struct Place {
        Fixture f;
        std::vector<world::EntityId> crowd;
        world::EntityId box(double x, double y, double z, double sx, double sy, double sz) {
            return f.create({{"shape", "cube"}, {"position", {x, y, z}}, {"scale", {sx, sy, sz}}});
        }
        void person(double x, double y, double z) {
            crowd.push_back(f.create({{"shape", "cube"}, {"position", {x, y + 0.9, z}}, {"scale", {0.5, 1.8, 0.5}}, {"body", "none"}}));
        }
        // Steps until all have come to rest, and a while on (one left on a lip slides off by and by).
        double settle(double most) {
            double seconds = 0.0;
            for (double after = 0.0; seconds < most && after < 8.0; seconds += 0.1) {
                f.nav.follow(f.state.scene, f.state.scene.untaken_changes());
                f.nav.update(f.state.scene);
                GIANT_CHECK(f.run("step_physics", {{"seconds", 0.1}}).ok);
                const bool all = std::all_of(crowd.begin(), crowd.end(), [&](world::EntityId id) {
                    const WalkerState::Phase p = f.walkers.walkers().at(id).phase;
                    return p == WalkerState::Phase::arrived || p == WalkerState::Phase::failed;
                });
                after = all ? after + 0.1 : 0.0;
            }
            return seconds;
        }
        int count(WalkerState::Phase p) const {
            return static_cast<int>(std::count_if(crowd.begin(), crowd.end(), [&](world::EntityId id) { return f.walkers.walkers().at(id).phase == p; }));
        }
        int below(double y) const {
            return static_cast<int>(std::count_if(crowd.begin(), crowd.end(), [&](world::EntityId id) { return f.walkers.walkers().at(id).feet.y < y; }));
        }
    };
    int total = 0, fell = 0, failed = 0;
    const auto tell = [&](const char* what, Place& p, double floor, double most) {
        const double seconds = p.settle(most);
        const int off = p.below(floor), lost = p.count(WalkerState::Phase::failed), there = p.count(WalkerState::Phase::arrived);
        std::printf("    %s: %d of %zu came to rest in %.0f s, %d gave up, %d fell\n", what, there, p.crowd.size(), seconds, lost, off);
        GIANT_CHECK(there + lost == static_cast<int>(p.crowd.size()));
        total += static_cast<int>(p.crowd.size());
        fell += off;
        failed += lost;
    };
    // Two decks 4 m up, 16 m of bridge between them, nothing under it; both ways at once on the last.
    for (const double wide : {1.0, 1.5, 2.5}) {
        Place p;
        p.box(14.0, 3.9, 32.0, 20.0, 0.2, 20.0);
        p.box(50.0, 3.9, 32.0, 20.0, 0.2, 20.0);
        p.box(32.0, 3.9, 32.0, 16.4, 0.2, wide);
        const int back = wide > 2.0 ? 12 : 0;
        for (int k = 0; k < 20; ++k) p.person(8.0 + 1.3 * (k % 6) + 0.2 * unit(), 4.0, 26.0 + 1.3 * (k / 6) + 0.2 * unit());
        for (int k = 0; k < back; ++k) p.person(48.0 + 1.3 * (k % 6) + 0.2 * unit(), 4.0, 26.0 + 1.3 * (k / 6) + 0.2 * unit());
        GIANT_CHECK(p.f.run("simulate", {{"on", true}}).ok);
        for (usize k = 0; k < p.crowd.size(); ++k) GIANT_CHECK(p.f.run("walk_to", {{"id", p.crowd[k]}, {"to", {k < 20 ? 50.0 : 14.0, 4.0, 32.0}}}).ok);
        tell(wide < 1.2 ? "a bridge 1 m wide" : wide < 2.0 ? "a bridge 1.5 m wide" : "a bridge 2.5 m wide, both ways", p, 3.0, 240.0);
    }
    // Sixteen steps up to a deck, open at both sides.
    {
        Place p;
        p.box(14.0, -0.1, 32.0, 20.0, 0.2, 20.0);
        for (int k = 0; k < 16; ++k) p.box(24.0 + 0.5 * k + 0.25, 0.25 * (k + 1) - 0.1, 32.0, 0.5, 0.2, 3.0);
        p.box(40.0, 3.9, 32.0, 16.0, 0.2, 16.0);
        for (int k = 0; k < 24; ++k) p.person(8.0 + 1.3 * (k % 8) + 0.2 * unit(), 0.0, 26.0 + 1.3 * (k / 8) + 0.2 * unit());
        GIANT_CHECK(p.f.run("simulate", {{"on", true}}).ok);
        for (const world::EntityId id : p.crowd) GIANT_CHECK(p.f.run("walk_to", {{"id", id}, {"to", {38.0, 4.0, 32.0}}}).ok);
        tell("steps up to a deck", p, -1.0, 240.0);
    }
    GIANT_CHECK(fell == 0 && failed * 24 <= total);
    // More than a platform 3 m across holds, by a bridge to it. (KNOWN: one in a crush there may be squeezed
    // over the side by the others, stepping in all the while: 1 in some 600.)
    {
        Place p;
        p.box(14.0, 3.9, 32.0, 16.0, 0.2, 20.0);
        p.box(27.5, 3.9, 32.0, 3.0, 0.2, 3.0);
        p.box(24.0, 3.9, 32.0, 4.4, 0.2, 1.5);
        for (int k = 0; k < 30; ++k) p.person(9.0 + 1.3 * (k % 8) + 0.2 * unit(), 4.0, 26.0 + 1.3 * (k / 8) + 0.2 * unit());
        GIANT_CHECK(p.f.run("simulate", {{"on", true}}).ok);
        for (const world::EntityId id : p.crowd) GIANT_CHECK(p.f.run("walk_to", {{"id", id}, {"to", {27.5, 4.0, 32.0}}}).ok);
        tell("a platform too small for them", p, 3.0, 300.0);
    }
    std::printf("    in all %d of %d fell, %d gave up\n", fell, total, failed);
    GIANT_CHECK(fell <= 1 && failed * 12 <= total);
    // On a slab that is a loose body itself, too high for the floor under it to be the ground.
    {
        Place p;
        p.f.create({{"shape", "plane"}, {"position", {32.0, 0.0, 32.0}}, {"scale", {60.0, 1.0, 60.0}}});
        p.f.create({{"shape", "cube"}, {"position", {32.0, 1.5, 32.0}}, {"scale", {16.0, 3.0, 16.0}}, {"body", "dynamic"}, {"mass", 200000.0}});
        for (int k = 0; k < 20; ++k) p.person(26.0 + 1.2 * (k % 8) + 0.2 * unit(), 3.0, 26.0 + 1.2 * (k / 8) + 0.2 * unit());
        GIANT_CHECK(p.f.run("simulate", {{"on", true}}).ok);
        for (const world::EntityId id : p.crowd) GIANT_CHECK(p.f.run("walk_to", {{"id", id}, {"to", {37.0, 3.0, 37.0}}}).ok);
        const double seconds = p.settle(120.0);
        std::printf("    on a slab that floats free: %d of %zu came to rest in %.0f s, %d fell\n", p.count(WalkerState::Phase::arrived), p.crowd.size(), seconds, p.below(2.0));
        GIANT_CHECK(p.count(WalkerState::Phase::arrived) == 20 && p.below(2.0) == 0);
    }
    // One giant alone: to its spot, not to where ten seconds took it.
    for (const float size : {30.0f, 100.0f}) {
        Place p;
        p.f.walkers.size_of = [size](world::EntityId) { return size; };
        const double big = static_cast<double>(size);
        p.f.create({{"shape", "plane"}, {"position", {0.0, 0.0, 0.0}}, {"scale", {60.0 * big, 1.0, 60.0 * big}}});
        const world::EntityId g = p.f.create({{"shape", "cube"}, {"position", {0.0, 0.9 * big, 0.0}}, {"scale", {0.5, 1.8, 0.5}}, {"body", "none"}});
        p.crowd.push_back(g);
        GIANT_CHECK(p.f.run("simulate", {{"on", true}}).ok);
        GIANT_CHECK(p.f.run("walk_to", {{"id", g}, {"to", {8.0 * big, 0.0, 0.0}}}).ok);
        const double seconds = p.settle(300.0);
        const WalkerState::Walker& w = p.f.walkers.walkers().at(g);
        const double off = std::hypot(w.feet.x - 8.0 * big, w.feet.z);
        std::printf("    a giant %.0f times a person: %s %.1f m from its spot in %.0f s\n", big, WalkerState::to_string(w.phase), off, seconds);
        GIANT_CHECK(w.phase == WalkerState::Phase::arrived && off < 0.35 * big);
    }
}

GIANT_TEST("walkers stress: thrown off the map again and again, walkers are put back where they stood and walk on to their places; crates and rubble thrown after them lie still far below") {
    const std::string seed_text = environment_path("GIANT_CROWD_SEED").string();
    std::mt19937 rng(seed_text.empty() ? 7u : static_cast<u32>(std::strtoul(seed_text.c_str(), nullptr, 10)));
    const auto unit = [&] { return static_cast<double>(rng() % 100001) / 100000.0; };
    // (The floor is 200 m under the decks. The player's fall limit, here over their heads, is nothing to them.)
    for (const bool limit : {false, true}) {
        Fixture f;
        f.create({{"shape", "cube"}, {"position", {32.0, 9.9, 32.0}}, {"scale", {24.0, 0.2, 24.0}}});
        // A deck of its own beside it, taken away under those on it.
        const world::EntityId deck = f.create({{"shape", "cube"}, {"position", {56.0, 9.9, 32.0}}, {"scale", {8.0, 0.2, 8.0}}});
        std::vector<world::EntityId> crowd, crates;
        const auto person = [&](double x, double z) {
            crowd.push_back(f.create({{"shape", "cube"}, {"position", {x, 10.9, z}}, {"scale", {0.5, 1.8, 0.5}}, {"body", "none"}}));
        };
        for (int k = 0; k < 24; ++k) person(26.0 + 1.5 * (k % 8), 28.0 + 1.5 * (k / 8));
        for (int k = 0; k < 6; ++k) person(54.0 + 1.5 * (k % 3), 31.0 + 1.5 * (k / 3));
        for (int k = 0; k < 40; ++k) {
            crates.push_back(f.create({{"shape", "cube"}, {"position", {80.0 + 1.5 * (k % 8), 12.0 + unit(), 28.0 + 1.5 * (k / 8)}}, {"scale", {1.0, 1.0, 1.0}}, {"body", "dynamic"}, {"mass", 50.0}}));
        }
        if (limit) f.state.scene.fall_limit = world::FallLimit{15.0, 0.0f};
        GIANT_CHECK(f.run("simulate", {{"on", true}}).ok);
        const auto step = [&](double seconds) {
            f.nav.follow(f.state.scene, f.state.scene.untaken_changes());
            f.nav.update(f.state.scene);
            GIANT_CHECK(f.run("step_physics", {{"seconds", seconds}}).ok);
        };
        std::vector<DVec3> to(crowd.size());
        const auto send = [&](usize k) {
            to[k] = k < 24 ? DVec3{23.0 + 18.0 * unit(), 10.0, 23.0 + 18.0 * unit()} : DVec3{54.0 + 3.0 * unit(), 10.0, 31.0 + 3.0 * unit()};
            const auto now = f.walkers.walkers().find(crowd[k]);
            const bool falling = now != f.walkers.walkers().end() &&
                                 (now->second.feet.y < 9.9 || std::fabs(now->second.feet.x - 32.0) > 12.0 || std::fabs(now->second.feet.z - 32.0) > 12.0);
            const bool ok = f.run("walk_to", {{"id", crowd[k]}, {"to", {to[k].x, to[k].y, to[k].z}}}).ok;
            GIANT_CHECK(ok || falling); // (no way from the air: looked for once it is put back)
        };
        for (usize k = 0; k < crowd.size(); ++k) send(k);
        // Half a minute of throwing: some walking, some at rest, some falling already, some just put back.
        u32 thrown = 0;
        for (int tenth = 0; tenth < 300; ++tenth) {
            if (tenth % 5 == 2) {
                const usize k = rng() % 24;
                const double way = 6.2832 * unit();
                const WalkerState::Walker& w = f.walkers.walkers().at(crowd[k]);
                // (Clear of the deck, wherever on it: one falling already is only moved.)
                f.physics.world().set_character_position(w.character, w.feet + DVec3{36.0 * std::cos(way), 0.5, 36.0 * std::sin(way)});
                ++thrown;
            }
            if (tenth % 40 == 0) send(rng() % 24);
            if (tenth == 100) GIANT_CHECK(f.run("delete_entities", {{"ids", Json::array({deck})}}).ok);
            step(0.1);
        }
        // (One thrown while at rest stays where it came down: all sent once more.)
        for (int tenth = 0; tenth < 150; ++tenth) step(0.1);
        const u64 mid_fall = f.walkers.fallen();
        for (usize k = 0; k < 24; ++k) send(k);
        for (int tenth = 0; tenth < 900; ++tenth) step(0.1);
        const auto& walkers = f.walkers.walkers();
        u32 there = 0, off = 0, lost = 0;
        for (usize k = 0; k < 24; ++k) {
            const WalkerState::Walker& w = walkers.at(crowd[k]);
            there += w.phase == WalkerState::Phase::arrived && std::hypot(w.feet.x - w.target.x, w.feet.z - w.target.z) < 2.5 ? 1u : 0u;
            off += w.feet.y < 9.0 ? 1u : 0u;
        }
        for (usize k = 24; k < crowd.size(); ++k) lost += walkers.at(crowd[k]).lost ? 1u : 0u;
        const Json physics = f.run("get_physics", {}).value;
        std::printf("    %s: %u throws, %llu put back; %u of 24 at their places, %u off the map; %u of 6 whose ground went are held till it is back; %llu crates let lie, %u bodies awake\n",
                    limit ? "a limit set" : "no limit", thrown, static_cast<unsigned long long>(f.walkers.fallen()), there, off, lost, static_cast<unsigned long long>(physics["fallen"].get<u64>()), physics["active"].get<u32>());
        GIANT_CHECK(f.walkers.fallen() > 20 && there == 24 && off == 0 && lost == 6);
        GIANT_CHECK(physics["fallen"].get<u64>() == crates.size() && physics["active"].get<u32>() == 0);
        GIANT_CHECK(std::fabs(physics["fall_floor"].get<double>() - -190.2) < 0.01);
        GIANT_CHECK(f.walkers.fallen() < mid_fall + 24); // (none falls over and over)
        // Their deck again: they are put back on it.
        f.create({{"shape", "cube"}, {"position", {56.0, 9.9, 32.0}}, {"scale", {8.0, 0.2, 8.0}}});
        for (int tenth = 0; tenth < 100; ++tenth) step(0.1);
        for (usize k = 24; k < crowd.size(); ++k) {
            const WalkerState::Walker& w = walkers.at(crowd[k]);
            // (All six at once: one may be squeezed over the edge, and put back once more.)
            GIANT_CHECK(!w.lost && w.fell >= 1 && w.fell <= 2 && std::fabs(w.feet.y - 10.0) < 0.1);
            send(k);
        }
        for (int tenth = 0; tenth < 150; ++tenth) step(0.1);
        for (usize k = 24; k < crowd.size(); ++k) {
            const WalkerState::Walker& w = walkers.at(crowd[k]);
            GIANT_CHECK(w.phase == WalkerState::Phase::arrived && std::hypot(w.feet.x - to[k].x, w.feet.z - to[k].z) < 2.0);
        }
        // Stopped: all where the scene has them.
        GIANT_CHECK(f.run("simulate", {{"on", false}}).ok && f.physics.poses().empty());
    }
}

GIANT_TEST("walkers: one fallen out of the world comes back to ground it can stand on, and one that falls each time gives its way up") {
    using Phase = WalkerState::Phase;
    const auto box = [](Fixture& f, const DVec3& at, const DVec3& size) {
        return f.create({{"shape", "cube"}, {"position", {at.x, at.y, at.z}}, {"scale", {size.x, size.y, size.z}}});
    };
    const auto person = [](Fixture& f, double x, double feet, double z) {
        return f.create({{"shape", "cube"}, {"position", {x, feet + 0.9, z}}, {"scale", {0.5, 1.8, 0.5}}, {"body", "none"}});
    };
    const auto run = [](Fixture& f, double seconds) {
        for (double t = 0.0; t < seconds - 1e-9; t += 0.1) {
            f.nav.follow(f.state.scene, f.state.scene.untaken_changes());
            f.nav.update(f.state.scene);
            GIANT_CHECK(f.run("step_physics", {{"seconds", 0.1}}).ok);
        }
    };
    const auto go = [](Fixture& f, world::EntityId id, const DVec3& to) { return f.run("walk_to", {{"id", id}, {"to", {to.x, to.y, to.z}}}).ok; };
    const auto throw_to = [](Fixture& f, world::EntityId id, const DVec3& to) {
        f.physics.world().set_character_position(f.walkers.walkers().at(id).character, to);
    };
    const auto off = [](const WalkerState::Walker& w, const DVec3& p) { return std::hypot(w.feet.x - p.x, w.feet.y - p.y, w.feet.z - p.z); };
    // Its ground gone, it hangs where it fell to, at rest; more ground far under, it falls on; its own back, it is put there.
    // (A giant striding waits in the air where there is nothing under it.)
    for (const float size : {1.0f, 10.0f}) {
        Fixture f;
        f.walkers.size_of = [size](world::EntityId) { return size; };
        const bool giant = size > 1.0f;
        box(f, {40.0, 9.9, 40.0}, {20.0, 0.2, 20.0});
        const world::EntityId deck = box(f, {120.0, 9.9, 40.0}, {40.0, 0.2, 40.0});
        const world::EntityId man = person(f, 110.0, 10.0 + 0.9 * static_cast<double>(size - 1.0f), 40.0);
        GIANT_CHECK(f.run("simulate", {{"on", true}}).ok);
        GIANT_CHECK(go(f, man, {130.0, 10.0, 40.0}));
        run(f, 2.0);
        const WalkerState::Walker& w = f.walkers.walkers().at(man);
        GIANT_CHECK(w.striding == giant && w.phase == Phase::walking && std::fabs(w.feet.y - 10.0) < 0.1);
        GIANT_CHECK(f.run("delete_entities", {{"ids", Json::array({deck})}}).ok);
        run(f, 10.0);
        const DVec3 held = w.feet;
        GIANT_CHECK(giant ? !w.lost && std::fabs(held.y - 10.0) < 0.1 : w.lost && held.y < -190.2 && held.y > -196.0 && w.velocity.x == 0.0f && w.velocity.z == 0.0f);
        run(f, 5.0);
        GIANT_CHECK(giant || off(w, held) < 1e-6);
        box(f, {40.0, -99.9, 40.0}, {20.0, 0.2, 20.0});
        run(f, 8.0);
        GIANT_CHECK(giant || (w.lost && w.feet.y < -300.0 && w.feet.y > -306.0));
        box(f, {120.0, 9.9, 40.0}, {40.0, 0.2, 40.0});
        if (giant) GIANT_CHECK(go(f, man, {130.0, 10.0, 40.0})); // (it gave its way up, stuck there)
        run(f, 40.0);
        std::printf("    size %.0f: held at %.1f, on down with ground lower down; its deck back: %s (%s), %.2f m off its target\n", static_cast<double>(size), held.y,
                    WalkerState::to_string(w.phase), w.reason.c_str(), std::hypot(w.feet.x - 130.0, w.feet.z - 40.0));
        GIANT_CHECK(!w.lost && w.fell == (giant ? 0u : 1u) && w.phase == Phase::arrived && std::fabs(w.feet.y - 10.0) < 0.1 && std::hypot(w.feet.x - 130.0, w.feet.z - 40.0) < (giant ? 3.0 : 2.0));
    }
    // Built over where it stood: not put back in the wall, but where the scene has it.
    {
        Fixture f;
        box(f, {40.0, 9.9, 40.0}, {40.0, 0.2, 40.0});
        const world::EntityId man = person(f, 25.0, 10.0, 40.0);
        GIANT_CHECK(f.run("simulate", {{"on", true}}).ok && go(f, man, {50.0, 10.0, 40.0}));
        run(f, 25.0);
        const WalkerState::Walker& w = f.walkers.walkers().at(man);
        GIANT_CHECK(w.phase == Phase::arrived);
        throw_to(f, man, {200.0, 10.0, 40.0});
        run(f, 1.0);
        box(f, {50.0, 13.0, 40.0}, {8.0, 6.0, 8.0});
        run(f, 7.0);
        GIANT_CHECK(w.fell == 1 && off(w, {25.0, 10.0, 40.0}) < 0.2);
        GIANT_CHECK(go(f, man, {30.0, 10.0, 30.0}));
        run(f, 15.0);
        GIANT_CHECK(w.phase == Phase::arrived && off(w, {30.0, 10.0, 30.0}) < 1.0);
    }
    // The raft it stood on falls with it: back to the deck it came from, not to where there was a raft.
    {
        Fixture f;
        box(f, {40.0, 9.9, 40.0}, {10.0, 0.2, 10.0});
        const world::EntityId start = box(f, {30.0, 9.9, 40.0}, {10.0, 0.2, 10.0});
        const world::EntityId pillar = box(f, {60.0, 5.0, 40.0}, {8.0, 9.6, 8.0});
        f.create({{"shape", "cube"}, {"position", {60.0, 9.9, 40.0}}, {"scale", {8.0, 0.2, 8.0}}, {"body", "dynamic"}, {"mass", 5000.0}});
        const world::EntityId man = person(f, 28.0, 10.0, 40.0);
        GIANT_CHECK(f.run("simulate", {{"on", true}}).ok && go(f, man, {42.0, 10.0, 40.0}));
        run(f, 15.0);
        const WalkerState::Walker& w = f.walkers.walkers().at(man);
        const DVec3 stood = w.feet;
        for (const double x : {57.0, 60.0, 62.0}) {
            throw_to(f, man, {x, 10.05, 40.0});
            run(f, 1.0);
        }
        GIANT_CHECK(std::fabs(w.feet.y - 10.0) < 0.2 && w.fell == 0);
        GIANT_CHECK(f.run("delete_entities", {{"ids", Json::array({start, pillar})}}).ok);
        run(f, 12.0);
        std::printf("    off a raft that fell: %.2f m from where it last stood on firm ground\n", off(w, stood));
        GIANT_CHECK(!w.lost && w.fell == 1 && off(w, stood) < 2.0);
    }
    // Grown since the scene put it there: on top of that ground, not in it.
    for (const float big : {2.0f, 3.0f, 4.0f}) {
        Fixture f;
        float size = 1.0f;
        f.walkers.size_of = [&size](world::EntityId) { return size; };
        box(f, {100.0, 9.9, 100.0}, {60.0, 0.2, 60.0});
        const world::EntityId far_deck = box(f, {160.0, 9.9, 100.0}, {60.0, 0.2, 60.0});
        const world::EntityId man = person(f, 120.0, 10.0, 100.0);
        GIANT_CHECK(f.run("simulate", {{"on", true}}).ok && go(f, man, {150.0, 10.0, 100.0}));
        run(f, 30.0);
        const WalkerState::Walker& w = f.walkers.walkers().at(man);
        size = big;
        run(f, 2.0);
        GIANT_CHECK(f.run("delete_entities", {{"ids", Json::array({far_deck})}}).ok);
        run(f, 20.0);
        std::printf("    grown to %.0f: %s, put back %u times, %.2f %.2f %.2f %s %s\n", static_cast<double>(big), WalkerState::to_string(w.phase), w.fell, w.feet.x, w.feet.y, w.feet.z, w.lost ? "lost" : "", w.reason.c_str());
        GIANT_CHECK(!w.lost && w.fell == 1 && off(w, {120.0, 10.0, 100.0}) < 0.5 * static_cast<double>(big));
    }
    // Thrown off seven times on one way: it stands where it was put back. Sent again, it goes.
    {
        Fixture f;
        box(f, {40.0, 9.9, 40.0}, {60.0, 0.2, 20.0});
        const world::EntityId man = person(f, 20.0, 10.0, 40.0);
        GIANT_CHECK(f.run("simulate", {{"on", true}}).ok && go(f, man, {65.0, 10.0, 40.0}));
        const WalkerState::Walker& w = f.walkers.walkers().at(man);
        for (u32 k = 1; k <= WalkerState::k_most_falls + 1; ++k) {
            run(f, 2.0);
            GIANT_CHECK(w.phase == Phase::walking && w.fell == k - 1 && w.searches <= 2);
            throw_to(f, man, {200.0, 10.0, 40.0});
            run(f, 7.5);
        }
        std::printf("    thrown off on its way: put back %u times, then %s: %s\n", w.fell, WalkerState::to_string(w.phase), w.reason.c_str());
        GIANT_CHECK(w.phase == Phase::failed && w.fell == WalkerState::k_most_falls + 1 && std::fabs(w.feet.y - 10.0) < 0.1);
        GIANT_CHECK(go(f, man, {15.0, 10.0, 40.0}));
        run(f, 25.0);
        GIANT_CHECK(w.phase == Phase::arrived && w.falls == 0);
    }
}
