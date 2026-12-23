// Nav links: set_nav_link makes a way the ground does not give (over a wall
// here), find_path and walk_to take it, a walker hops across in an arc and
// walks on; one way unless it says both; off, removed or with an end off the
// walkable ground it is not taken.
#include "../src/editor_commands.h"
#include "../src/nav_state.h"
#include "../src/physics_state.h"
#include "../src/walker_state.h"

#include "giant_test.h"

#include "giant/world/scene.h"

#include <algorithm>
#include <cmath>
#include <string>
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
        // A floor 40 m a side round (32, 32), a wall right across it at x = 32.
        create({{"shape", "plane"}, {"position", {32.0, 0.0, 32.0}}, {"scale", {40.0, 1.0, 40.0}}});
        create({{"shape", "cube"}, {"position", {32.0, 1.5, 32.0}}, {"scale", {0.5, 3.0, 44.0}}});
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
    Json path(const Json& from, const Json& to) { return run("find_path", {{"from", from}, {"to", to}}).value; }
};

} // namespace

GIANT_TEST("nav links: set_nav_link makes a way over a wall that find_path takes, one way unless both; off or removed it is gone") {
    Fixture f;
    const Json west = {24.0, 0.0, 30.0}, east = {40.0, 0.0, 34.0};
    GIANT_CHECK(f.path(west, east)["state"] == "failed");
    // A new link needs both ends; too long, too short, a bad kind: refused.
    GIANT_CHECK(!f.run("set_nav_link", {{"name", "over"}, {"from", {30.5, 0.0, 32.0}}}).ok);
    GIANT_CHECK(!f.run("set_nav_link", {{"name", "over"}, {"from", {0.0, 0.0, 32.0}}, {"to", {70.0, 0.0, 32.0}}}).ok);
    GIANT_CHECK(!f.run("set_nav_link", {{"name", "over"}, {"from", {30.5, 0.0, 32.0}}, {"to", {30.6, 5.0, 32.0}}}).ok);
    GIANT_CHECK(!f.run("set_nav_link", {{"name", "over"}, {"from", {30.5, 0.0, 32.0}}, {"to", {33.5, 0.0, 32.0}}, {"kind", "swim"}}).ok);
    GIANT_CHECK(f.state.scene.nav_links.empty());
    ai::CommandResult r = f.run("set_nav_link", {{"name", "over"}, {"from", {30.5, 0.0, 32.0}}, {"to", {33.5, 0.0, 32.0}}});
    GIANT_CHECK(r.ok && r.value["kind"] == "jump" && r.value["both_ways"] == false && r.value["enabled"] == true);
    GIANT_CHECK(std::fabs(r.value["length"].get<double>() - 3.0) < 1e-9);
    GIANT_CHECK(r.value["stands"]["from"] == true && r.value["stands"]["to"] == true); // (find_path built the map there)
    Json found = f.path(west, east);
    GIANT_CHECK(found["state"] == "found" && found["links"].size() == 1 && found["links"][0]["name"] == "over");
    const usize corner = found["links"][0]["corner"].get<usize>();
    GIANT_CHECK(corner >= 1 && corner < found["path"].size());
    GIANT_CHECK(found["path"][corner][0].get<double>() > 32.5 && found["path"][corner - 1][0].get<double>() < 31.5);
    // Not back; both ways, back too.
    GIANT_CHECK(f.path(east, west)["state"] == "failed");
    r = f.run("set_nav_link", {{"name", "over"}, {"both_ways", true}, {"cost", 3.0}});
    GIANT_CHECK(r.ok && r.value["both_ways"] == true && r.value["cost"] == 3.0 && r.value["from"][0] == 30.5);
    GIANT_CHECK(f.path(east, west)["state"] == "found" && f.state.scene.nav_links.size() == 1);
    // Off: as if not there. On again. An end in the wall: there, never taken, and it says so.
    GIANT_CHECK(f.run("set_nav_link", {{"name", "over"}, {"enabled", false}}).ok && f.path(west, east)["state"] == "failed");
    GIANT_CHECK(f.run("set_nav_link", {{"name", "over"}, {"enabled", true}}).ok && f.path(west, east)["state"] == "found");
    r = f.run("set_nav_link", {{"name", "over"}, {"from", {32.0, 0.0, 32.0}}});
    GIANT_CHECK(r.ok && r.value["stands"]["from"] == false && f.path(west, east)["state"] == "failed");
    // The list, and one by name; removed, and all removed.
    GIANT_CHECK(f.run("set_nav_link", {{"name", "ladder"}, {"from", {30.5, 0.0, 20.0}}, {"to", {33.5, 0.0, 20.0}}, {"kind", "climb"}}).ok);
    r = f.run("get_nav_links");
    GIANT_CHECK(r.ok && r.value["count"] == 2 && r.value["links"].size() == 2 && r.value["links"][1]["kind"] == "climb" && r.value["most"] == 4096);
    GIANT_CHECK(f.run("get_nav_links", {{"name", "ladder"}}).value["links"].size() == 1 && !f.run("get_nav_links", {{"name", "none"}}).ok);
    GIANT_CHECK(f.path(west, east)["state"] == "found");
    GIANT_CHECK(!f.run("remove_nav_link", {{"name", "none"}}).ok && !f.run("remove_nav_link").ok);
    r = f.run("remove_nav_link", {{"name", "ladder"}});
    GIANT_CHECK(r.ok && r.value["count"] == 1 && f.path(west, east)["state"] == "failed");
    GIANT_CHECK(f.run("remove_nav_link", {{"all", true}}).ok && f.state.scene.nav_links.empty());
    // Undone and redone: one link at a time, in its place in the list.
    GIANT_CHECK(f.commands.undo() && f.state.scene.nav_links.size() == 1 && f.state.scene.nav_links[0].name == "over");
    GIANT_CHECK(f.commands.undo() && f.state.scene.nav_links.size() == 2 && f.state.scene.nav_links[1].name == "ladder");
    GIANT_CHECK(f.path(west, east)["state"] == "found");
    GIANT_CHECK(f.commands.undo() && f.state.scene.nav_links.size() == 1 && f.path(west, east)["state"] == "failed");
    GIANT_CHECK(f.commands.redo() && f.state.scene.nav_links.size() == 2 && f.path(west, east)["state"] == "found");
    GIANT_CHECK(f.commands.redo() && f.commands.redo() && f.state.scene.nav_links.empty());
    // Many links cost a search nothing it can notice: 2,000 far from the way, one on it.
    std::vector<world::NavLink> many;
    for (int k = 0; k < 2000; ++k) {
        world::NavLink l;
        l.name = "far " + std::to_string(k);
        l.from = {1000.0 + k, 0.0, 500.0};
        l.to = {1000.0 + k, 0.0, 510.0};
        many.push_back(l);
    }
    many.push_back({"over", {30.5, 0.0, 32.0}, {33.5, 0.0, 32.0}, false, world::NavLinkKind::jump, 0.0f, true});
    f.state.scene.nav_links = many;
    found = f.path(west, east);
    GIANT_CHECK(found["state"] == "found" && found["links"][0]["name"] == "over" && f.nav.map().links().size() == 2001);
}

GIANT_TEST("nav links: a walker hops a jump link in an arc and walks on; a crowd crosses one after another") {
    Fixture f;
    GIANT_CHECK(f.run("set_nav_link", {{"name", "over"}, {"from", {30.5, 0.0, 32.0}}, {"to", {33.5, 0.0, 32.0}}}).ok);
    const world::EntityId p = f.person(24.0, 32.0);
    GIANT_CHECK(f.run("simulate", {{"on", true}}).ok);
    ai::CommandResult r = f.run("walk_to", {{"id", p}, {"to", {40.0, 0.0, 32.0}}});
    GIANT_CHECK(r.ok && r.value["phase"] == "walking" && r.value["links"].size() == 1);
    double highest = 0.0;
    bool crossing_seen = false, in_wall_on_ground = false;
    for (int k = 0; k < 400 && f.run("get_walker", {{"id", p}}).value["walker"]["phase"] == "walking"; ++k) {
        GIANT_CHECK(f.run("step_physics", {{"seconds", 0.05}}).ok);
        const Json w = f.run("get_walker", {{"id", p}}).value["walker"];
        const double x = w["feet"][0].get<double>(), y = w["feet"][1].get<double>();
        highest = std::max(highest, y);
        if (w.contains("crossing")) {
            crossing_seen = true;
            // (A save, or a way asked for now, goes by where it lands.)
            const auto stands = f.walkers.standing(p);
            GIANT_CHECK(stands && stands->feet.x > 33.0 && std::fabs(stands->feet.y) < 0.05);
            GIANT_CHECK(f.walkers.feet_of(f.state.scene, p)->x > 33.0);
            GIANT_CHECK(w["crossing"]["kind"] == "jump" && w["crossing"]["to"][0].get<double>() > 33.0);
        } else if (std::fabs(x - 32.0) < 0.2 && y < 0.05) {
            in_wall_on_ground = true;
        }
    }
    const Json w = f.run("get_walker", {{"id", p}}).value["walker"];
    GIANT_CHECK(w["phase"] == "arrived" && !w.contains("crossing"));
    GIANT_CHECK(std::hypot(w["feet"][0].get<double>() - 40.0, w["feet"][2].get<double>() - 32.0) < 0.7);
    GIANT_CHECK(std::fabs(w["feet"][1].get<double>()) < 0.1); // on the floor again
    GIANT_CHECK(crossing_seen && highest > 0.3 && highest < 3.0 && !in_wall_on_ground);
    GIANT_CHECK(f.walkers.crossed() == 1 && f.run("get_nav_links").value["crossed"] == 1);
    // Thirty-two at once: every one over and arrived.
    std::vector<world::EntityId> crowd;
    for (int k = 0; k < 32; ++k) crowd.push_back(f.person(18.0 + (k % 8) * 1.2, 26.0 + (k / 8) * 1.5));
    GIANT_CHECK(f.run("step_physics", {{"seconds", 0.1}}).ok);
    for (usize k = 0; k < crowd.size(); ++k) {
        GIANT_CHECK(f.run("walk_to", {{"id", crowd[k]}, {"to", {38.0 + static_cast<double>(k % 8), 0.0, 24.0 + static_cast<double>(k / 8) * 3.0}}}).ok);
    }
    usize arrived = 0;
    for (int k = 0; k < 480 && arrived < crowd.size(); ++k) {
        f.nav.update(f.state.scene); // (a frame: the ways still looked for are moved on)
        GIANT_CHECK(f.run("step_physics", {{"seconds", 0.25}}).ok);
        arrived = 0;
        for (const world::EntityId id : crowd) {
            const Json one = f.run("get_walker", {{"id", id}}).value["walker"];
            arrived += one["phase"] == "arrived" && one["feet"][0].get<double>() > 32.25 ? usize{1} : usize{0}; // (past the wall's far face: a crowd packs up to it)
        }
    }
    GIANT_CHECK(arrived == crowd.size() && f.walkers.crossed() == 33);
}

GIANT_TEST("nav links: a crossing's line: a jump arcs, a drop falls faster and faster, a climb goes straight") {
    WalkerState::Walker::Crossing c;
    c.from = {0.0, 0.0, 0.0};
    c.to = {4.0, 0.0, 0.0};
    c.arc = 1.0f;
    c.kind = world::NavLinkKind::jump;
    GIANT_CHECK(WalkerState::crossing_point(c, 0.0) == c.from && WalkerState::crossing_point(c, 1.0) == c.to);
    GIANT_CHECK(std::fabs(WalkerState::crossing_point(c, 0.5).y - 1.0) < 1e-9 && std::fabs(WalkerState::crossing_point(c, 0.5).x - 2.0) < 1e-9);
    GIANT_CHECK(WalkerState::crossing_point(c, 7.0) == c.to && WalkerState::crossing_point(c, -1.0) == c.from);
    c.kind = world::NavLinkKind::drop;
    c.to = {2.0, -8.0, 0.0};
    GIANT_CHECK(std::fabs(WalkerState::crossing_point(c, 0.5).y + 2.0) < 1e-9 && std::fabs(WalkerState::crossing_point(c, 0.5).x - 1.0) < 1e-9);
    GIANT_CHECK(WalkerState::crossing_point(c, 1.0) == c.to);
    c.kind = world::NavLinkKind::climb;
    GIANT_CHECK(std::fabs(WalkerState::crossing_point(c, 0.5).y + 4.0) < 1e-9);
}

namespace {

// Steps until `id` is over a link (true) or `steps` are up.
bool step_to_crossing(Fixture& f, world::EntityId id, int steps = 400) {
    for (int k = 0; k < steps; ++k) {
        if (f.run("get_walker", {{"id", id}}).value["walker"].contains("crossing")) return true;
        f.nav.update(f.state.scene);
        GIANT_CHECK(f.run("step_physics", {{"seconds", 0.05}}).ok);
    }
    return false;
}

// Steps until `id` is neither looking for a way nor walking; its walker then.
Json step_to_rest(Fixture& f, world::EntityId id, int steps = 1200) {
    for (int k = 0; k < steps; ++k) {
        const Json w = f.run("get_walker", {{"id", id}}).value["walker"];
        if (w["phase"] != "walking" && w["phase"] != "searching" && !w.contains("crossing")) break;
        f.nav.update(f.state.scene);
        GIANT_CHECK(f.run("step_physics", {{"seconds", 0.05}}).ok);
    }
    return f.run("get_walker", {{"id", id}}).value["walker"];
}

// On the floor, and not in the wall at x = 32 (half a metre thick).
bool on_floor_clear_of_wall(const Json& w) {
    return std::fabs(w["feet"][1].get<double>()) < 0.1 && std::fabs(w["feet"][0].get<double>() - 32.0) > 0.25;
}

} // namespace

GIANT_TEST("nav links: sent elsewhere in mid-air a walker lands first, then goes; one way over, there is no way back") {
    Fixture f;
    GIANT_CHECK(f.run("set_nav_link", {{"name", "over"}, {"from", {30.5, 0.0, 32.0}}, {"to", {33.5, 0.0, 32.0}}}).ok);
    const world::EntityId p = f.person(26.0, 32.0);
    GIANT_CHECK(f.run("simulate", {{"on", true}}).ok);
    GIANT_CHECK(f.run("walk_to", {{"id", p}, {"to", {40.0, 0.0, 32.0}}}).ok);
    GIANT_CHECK(step_to_crossing(f, p));
    // Sent on to another place on the far side while over the wall: it lands where the link ends and walks there.
    GIANT_CHECK(f.run("walk_to", {{"id", p}, {"to", {36.0, 0.0, 40.0}}}).ok);
    Json w = f.run("get_walker", {{"id", p}}).value["walker"];
    GIANT_CHECK(w.contains("crossing")); // still over it
    w = step_to_rest(f, p);
    GIANT_CHECK(w["phase"] == "arrived" && on_floor_clear_of_wall(w));
    GIANT_CHECK(std::hypot(w["feet"][0].get<double>() - 36.0, w["feet"][2].get<double>() - 40.0) < 0.7 && f.walkers.crossed() == 1);
    // Back over a one-way link: no way, and it stays on the floor where it is.
    const ai::CommandResult back = f.run("walk_to", {{"id", p}, {"to", {24.0, 0.0, 32.0}}});
    w = step_to_rest(f, p);
    GIANT_CHECK((!back.ok || w["phase"] == "failed") && on_floor_clear_of_wall(w) && w["feet"][0].get<double>() > 32.25);
    GIANT_CHECK(f.walkers.crossed() == 1);
}

GIANT_TEST("nav links: stopped in mid-air a walker is let go where the link lands or began, never left in the air or the wall") {
    Fixture f;
    GIANT_CHECK(f.run("set_nav_link", {{"name", "over"}, {"from", {30.5, 0.0, 32.0}}, {"to", {33.5, 0.0, 32.0}}}).ok);
    const world::EntityId p = f.person(26.0, 32.0);
    GIANT_CHECK(f.run("simulate", {{"on", true}}).ok);
    GIANT_CHECK(f.run("walk_to", {{"id", p}, {"to", {40.0, 0.0, 32.0}}}).ok);
    GIANT_CHECK(step_to_crossing(f, p));
    GIANT_CHECK(f.run("step_physics", {{"seconds", 0.1}}).ok); // (a little way up)
    GIANT_CHECK(f.run("stop_walker", {{"id", p}}).ok);
    GIANT_CHECK(!f.run("get_walker", {{"id", p}}).value.contains("walker") || !f.run("get_walker", {{"id", p}}).value["walker"].contains("crossing"));
    // The entity is where a walker let go is put: on the ground, clear of the wall.
    const world::Entity* e = f.state.scene.find(p);
    GIANT_CHECK(e != nullptr);
    if (e == nullptr) return;
    std::printf("    stopped over a link: let go at (%.2f, %.2f, %.2f)\n", e->transform.position.x, e->transform.position.y, e->transform.position.z);
    GIANT_CHECK(std::fabs(e->transform.position.y - 0.9) < 0.15 && std::fabs(e->transform.position.x - 32.0) > 0.5);
    // And it can be sent again from there.
    const ai::CommandResult again = f.run("walk_to", {{"id", p}, {"to", {40.0, 0.0, 32.0}}});
    GIANT_CHECK(again.ok);
    const Json w = step_to_rest(f, p);
    GIANT_CHECK(w["phase"] == "arrived" && on_floor_clear_of_wall(w));
}

GIANT_TEST("nav links: a link taken away or switched off before a walker reaches it is not leapt; in mid-air it still lands") {
    for (const bool removed : {true, false}) {
        Fixture f;
        GIANT_CHECK(f.run("set_nav_link", {{"name", "over"}, {"from", {30.5, 0.0, 32.0}}, {"to", {33.5, 0.0, 32.0}}}).ok);
        const world::EntityId p = f.person(22.0, 32.0);
        GIANT_CHECK(f.run("simulate", {{"on", true}}).ok);
        GIANT_CHECK(f.run("walk_to", {{"id", p}, {"to", {40.0, 0.0, 32.0}}}).ok);
        for (int k = 0; k < 20; ++k) GIANT_CHECK(f.run("step_physics", {{"seconds", 0.05}}).ok); // on its way, not there yet
        GIANT_CHECK(!f.run("get_walker", {{"id", p}}).value["walker"].contains("crossing"));
        if (removed) {
            GIANT_CHECK(f.run("remove_nav_link", {{"name", "over"}}).ok);
        } else {
            GIANT_CHECK(f.run("set_nav_link", {{"name", "over"}, {"from", {30.5, 0.0, 32.0}}, {"to", {33.5, 0.0, 32.0}}, {"enabled", false}}).ok);
        }
        double highest = 0.0, furthest = 0.0;
        for (int k = 0; k < 1200; ++k) {
            const Json w = f.run("get_walker", {{"id", p}}).value["walker"];
            highest = std::max(highest, w["feet"][1].get<double>());
            furthest = std::max(furthest, w["feet"][0].get<double>());
            GIANT_CHECK(!w.contains("crossing"));
            if (w["phase"] != "walking" && w["phase"] != "searching") break;
            f.nav.update(f.state.scene);
            GIANT_CHECK(f.run("step_physics", {{"seconds", 0.05}}).ok);
        }
        const Json w = f.run("get_walker", {{"id", p}}).value["walker"];
        std::printf("    link %s on the way: ends %s at x %.2f, highest %.2f\n", removed ? "removed" : "switched off",
                    w["phase"].get<std::string>().c_str(), w["feet"][0].get<double>(), highest);
        // No leap, no walking through the wall: it gives up on the near side (there is no other way).
        GIANT_CHECK(w["phase"] == "failed" && highest < 0.2 && furthest < 31.75 && f.walkers.crossed() == 0);
    }
    // Taken away while one is over it: that one lands where it was going and walks on.
    Fixture f;
    GIANT_CHECK(f.run("set_nav_link", {{"name", "over"}, {"from", {30.5, 0.0, 32.0}}, {"to", {33.5, 0.0, 32.0}}}).ok);
    const world::EntityId p = f.person(26.0, 32.0);
    GIANT_CHECK(f.run("simulate", {{"on", true}}).ok);
    GIANT_CHECK(f.run("walk_to", {{"id", p}, {"to", {40.0, 0.0, 32.0}}}).ok);
    GIANT_CHECK(step_to_crossing(f, p));
    GIANT_CHECK(f.run("remove_nav_link", {{"name", "over"}}).ok);
    const Json w = step_to_rest(f, p);
    GIANT_CHECK(w["phase"] == "arrived" && on_floor_clear_of_wall(w) && w["feet"][0].get<double>() > 39.0 && f.walkers.crossed() == 1);
}

GIANT_TEST("nav links: over a link both ways, walkers from each side pass and all arrive") {
    Fixture f;
    GIANT_CHECK(f.run("set_nav_link", {{"name", "over"}, {"from", {30.5, 0.0, 32.0}}, {"to", {33.5, 0.0, 32.0}}, {"both_ways", true}}).ok);
    std::vector<world::EntityId> west, east;
    for (int k = 0; k < 6; ++k) {
        west.push_back(f.person(24.0, 28.0 + 1.5 * k));
        east.push_back(f.person(40.0, 28.0 + 1.5 * k));
    }
    GIANT_CHECK(f.run("simulate", {{"on", true}}).ok);
    GIANT_CHECK(f.run("step_physics", {{"seconds", 0.1}}).ok);
    for (int k = 0; k < 6; ++k) {
        GIANT_CHECK(f.run("walk_to", {{"id", west[static_cast<usize>(k)]}, {"to", {40.0, 0.0, 26.0 + 2.0 * k}}}).ok);
        GIANT_CHECK(f.run("walk_to", {{"id", east[static_cast<usize>(k)]}, {"to", {24.0, 0.0, 26.0 + 2.0 * k}}}).ok);
    }
    usize arrived = 0;
    for (int k = 0; k < 600 && arrived < 12; ++k) {
        f.nav.update(f.state.scene);
        GIANT_CHECK(f.run("step_physics", {{"seconds", 0.25}}).ok);
        arrived = 0;
        for (const world::EntityId id : west) {
            const Json w = f.run("get_walker", {{"id", id}}).value["walker"];
            arrived += w["phase"] == "arrived" && w["feet"][0].get<double>() > 32.25 ? usize{1} : usize{0};
        }
        for (const world::EntityId id : east) {
            const Json w = f.run("get_walker", {{"id", id}}).value["walker"];
            arrived += w["phase"] == "arrived" && w["feet"][0].get<double>() < 31.75 ? usize{1} : usize{0};
        }
    }
    std::printf("    six from each side over one link: %zu of 12 arrived, %llu crossings\n", arrived, static_cast<unsigned long long>(f.walkers.crossed()));
    GIANT_CHECK(arrived == 12 && f.walkers.crossed() == 12);
}
