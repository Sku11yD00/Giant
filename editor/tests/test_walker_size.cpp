// Walkers at a size: one grown walks as wide, tall and high-stepping as it
// is, by the square root of its size faster, its character made again as it
// grows; past a width it strides, its feet following the fixed world by
// rays (up what is under its step, stopped by what is over it).
#include "../src/editor_commands.h"
#include "../src/nav_state.h"
#include "../src/physics_state.h"
#include "../src/walker_state.h"

#include "giant_test.h"

#include "giant/world/scene.h"

#include <algorithm>
#include <cmath>
#include <map>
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
    std::map<world::EntityId, float> sizes;
    Fixture() {
        state.physics = &physics;
        state.nav = &nav;
        state.walkers = &walkers;
        register_scene_commands(commands, state);
        register_physics_commands(commands, state);
        register_nav_commands(commands, state);
        register_walker_commands(commands, state);
        connect_walkers(state);
        walkers.size_of = [this](world::EntityId id) {
            const auto it = sizes.find(id);
            return it != sizes.end() ? it->second : 1.0f;
        };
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
    // A person-sized box standing on the floor at `size` times its scale (its middle as far up as that puts it).
    world::EntityId person(double x, double z, float size = 1.0f) {
        const world::EntityId id = create({{"shape", "cube"}, {"position", {x, 0.9 * static_cast<double>(size), z}}, {"scale", {0.5, 1.8, 0.5}}, {"body", "none"}});
        if (size != 1.0f) sizes[id] = size;
        return id;
    }
    Json walker(world::EntityId id) { return run("get_walker", {{"id", id}}).value["walker"]; }
    void floor() { create({{"shape", "plane"}, {"position", {64.0, 0.0, 64.0}}, {"scale", {120.0, 1.0, 120.0}}}); }
};

} // namespace

GIANT_TEST("walker size: pace and tempo multiply to the stride; what it steers by is sized") {
    GIANT_CHECK(WalkerState::pace(1.0f) == 1.0f && WalkerState::tempo(1.0f) == 1.0f);
    GIANT_CHECK(std::fabs(WalkerState::pace(100.0f) - 10.0f) < 1e-4f && std::fabs(WalkerState::tempo(100.0f) - 0.1f) < 1e-5f);
    for (const float size : {0.25f, 3.0f, 57.0f}) {
        // (A stride is what is walked in a clip's cycle: pace over tempo.)
        GIANT_CHECK(std::fabs(WalkerState::pace(size) / WalkerState::tempo(size) - size) < 1e-3f * size);
    }
    // Not a size: as 1; out of range: the nearest that is.
    GIANT_CHECK(WalkerState::pace(std::nanf("")) == 1.0f && WalkerState::pace(-4.0f) == WalkerState::pace(0.01f));
    GIANT_CHECK(WalkerState::tempo(1e9f) == WalkerState::tempo(1000.0f));
    WalkerState::Walker w;
    w.settings.speed = 1.4f;
    w.settings.radius = 0.3f;
    const nav::FollowSettings same = WalkerState::sized(w);
    GIANT_CHECK(same.speed == 1.4f && same.radius == 0.3f && same.arrive == w.settings.arrive);
    w.size = 16.0f;
    const nav::FollowSettings big = WalkerState::sized(w);
    GIANT_CHECK(std::fabs(big.speed - 5.6f) < 1e-4f && std::fabs(big.radius - 4.8f) < 1e-4f);
    GIANT_CHECK(std::fabs(big.arrive - 16.0f * w.settings.arrive) < 1e-4f && std::fabs(big.avoid - 16.0f * w.settings.avoid) < 1e-3f);
    GIANT_CHECK(std::fabs(w.radius() - 4.8f) < 1e-4f);
    // As its clips have it: a quarter the speed, for one sixteen times the size.
    w.velocity = {5.6f, 0.0f, -2.8f};
    const Vec3 clip = WalkerState::clip_velocity(w);
    GIANT_CHECK(std::fabs(clip.x - 1.4f) < 1e-4f && std::fabs(clip.z + 0.7f) < 1e-4f && clip.y == 0.0f);
    // Never past the physics' fastest.
    w.settings.speed = 20.0f;
    w.size = 1000.0f;
    GIANT_CHECK(WalkerState::sized(w).speed == 100.0f);
}

GIANT_TEST("walker size: one grown walks as a character of its size, faster by the root of it, made again as it grows") {
    Fixture f;
    f.floor();
    const world::EntityId p = f.person(30.0, 64.0, 4.0f);
    GIANT_CHECK(f.run("simulate", {{"on", true}}).ok);
    GIANT_CHECK(f.run("walk_to", {{"id", p}, {"to", {90.0, 0.0, 64.0}}}).ok);
    const WalkerState::Walker* w = f.walkers.find(p);
    GIANT_CHECK(w != nullptr && w->size == 4.0f && !w->striding);
    const sim::PhysicsWorld& world = f.physics.world();
    sim::CharacterDesc desc = *world.character_desc(w->character);
    GIANT_CHECK(std::fabs(desc.radius - 1.0f) < 1e-4f && std::fabs(desc.height - 7.2f) < 1e-4f);
    GIANT_CHECK(std::fabs(desc.step_height - 4.0f * f.nav.settings().step_height) < 1e-4f && desc.user == p);
    GIANT_CHECK(std::fabs(desc.mass - 80.0f * 64.0f) < 1.0f);
    // Two seconds on: walked at twice a walk.
    GIANT_CHECK(f.run("step_physics", {{"seconds", 1.0}}).ok);
    const double from = f.walker(p)["feet"][0].get<double>();
    GIANT_CHECK(f.run("step_physics", {{"seconds", 2.0}}).ok);
    Json j = f.walker(p);
    const double walked = j["feet"][0].get<double>() - from;
    GIANT_CHECK(walked > 2.0 * 2.8 * 0.9 && walked < 2.0 * 2.8 * 1.05);
    GIANT_CHECK(j["size"] == 4.0f && std::fabs(j["pace"].get<float>() - 2.8f) < 1e-4f && j["striding"] == false);
    GIANT_CHECK(std::fabs(j["radius"].get<float>() - 1.0f) < 1e-4f);
    // Drawn with its centre as far above its feet as its size puts it (the scene's scale: its size goes on top).
    const auto pose = f.walkers.poses().find(p);
    GIANT_CHECK(pose != f.walkers.poses().end());
    GIANT_CHECK(std::fabs(pose->second.position.y - 3.6) < 0.1 && pose->second.scale.y == 1.8f);
    // Grown a hundredth: the same character. A tenth: made again, where it stands, walking on.
    const sim::BodyId body = world.character_body(w->character);
    f.sizes[p] = 4.04f;
    GIANT_CHECK(f.run("step_physics", {{"seconds", 0.1}}).ok);
    GIANT_CHECK(world.character_body(w->character) == body && w->size == 4.04f && w->made_size == 4.0f);
    f.sizes[p] = 4.4f;
    const double before = f.walker(p)["feet"][0].get<double>();
    GIANT_CHECK(f.run("step_physics", {{"seconds", 0.1}}).ok);
    GIANT_CHECK(world.character_body(w->character) != body && w->made_size == 4.4f);
    GIANT_CHECK(std::fabs(world.character_desc(w->character)->height - 1.8f * 4.4f) < 1e-3f);
    j = f.walker(p);
    GIANT_CHECK(j["phase"] == "walking" && j["feet"][0].get<double>() > before + 0.1 &&
                std::fabs(j["feet"][1].get<double>()) < 0.1);
    GIANT_CHECK(world.characters() == 1);
    // It arrives, within what its size counts as there.
    for (int k = 0; k < 60 && f.walker(p)["phase"] == "walking"; ++k) GIANT_CHECK(f.run("step_physics", {{"seconds", 0.5}}).ok);
    j = f.walker(p);
    GIANT_CHECK(j["phase"] == "arrived" && std::fabs(j["feet"][0].get<double>() - 90.0) < 2.5);
    // Back at the scene's size: a person's character again.
    f.sizes.erase(p);
    GIANT_CHECK(f.run("step_physics", {{"seconds", 0.1}}).ok);
    GIANT_CHECK(std::fabs(world.character_desc(w->character)->height - 1.8f) < 1e-4f && !f.walker(p).contains("size"));
}

GIANT_TEST("walker size: a striding giant steps over people, and they keep clear of it") {
    Fixture f;
    f.floor();
    const world::EntityId giant = f.person(30.0, 64.0, 16.0f);
    const world::EntityId small = f.person(60.0, 64.0);
    GIANT_CHECK(f.run("simulate", {{"on", true}}).ok);
    // The person stands in its way (arrived where it is); the giant walks straight over where it stands.
    GIANT_CHECK(f.run("walk_to", {{"id", small}, {"to", {60.0, 0.0, 64.0}}}).ok);
    GIANT_CHECK(f.run("walk_to", {{"id", giant}, {"to", {60.0, 0.0, 64.0}}}).ok);
    for (int k = 0; k < 200 && f.walker(giant)["phase"] != "arrived"; ++k) {
        GIANT_CHECK(f.run("step_physics", {{"seconds", 0.1}}).ok);
        GIANT_CHECK(std::fabs(f.walker(giant)["feet"][2].get<double>() - 64.0) < 0.01);
    }
    GIANT_CHECK(f.walker(giant)["phase"] == "arrived");
    const double gx = f.walker(giant)["feet"][0].get<double>();
    GIANT_CHECK(std::fabs(gx - 60.0) < 5.0);
    // One walking past where it now stands is steered round it (found though it is squares away).
    const world::EntityId other = f.person(gx, 44.0);
    f.nav.update(f.state.scene); // (a new frame: its share of searching at once)
    GIANT_CHECK(f.run("walk_to", {{"id", other}, {"to", {gx, 0.0, 84.0}}}).ok);
    double nearest = 1e9;
    for (int k = 0; k < 400 && f.walker(other)["phase"] == "walking"; ++k) {
        GIANT_CHECK(f.run("step_physics", {{"seconds", 0.1}}).ok);
        const Json j = f.walker(other);
        nearest = std::min(nearest, std::hypot(j["feet"][0].get<double>() - gx, j["feet"][2].get<double>() - 64.0));
    }
    GIANT_CHECK(f.walker(other)["phase"] == "arrived");
    GIANT_CHECK(nearest > 3.5);
}

GIANT_TEST("walker size: past a width it strides, straight there over what is under its step, stopped by what is over it") {
    Fixture f;
    f.floor();
    // A house under its knee across its way, and beyond it a wall over it.
    f.create({{"shape", "cube"}, {"position", {50.0, 1.5, 64.0}}, {"scale", {8.0, 3.0, 30.0}}});
    f.create({{"shape", "cube"}, {"position", {100.0, 20.0, 64.0}}, {"scale", {4.0, 40.0, 60.0}}});
    const world::EntityId p = f.person(20.0, 64.0, 16.0f);
    GIANT_CHECK(f.run("simulate", {{"on", true}}).ok);
    ai::CommandResult r = f.run("walk_to", {{"id", p}, {"to", {80.0, 0.0, 64.0}}});
    GIANT_CHECK(r.ok);
    const WalkerState::Walker* w = f.walkers.find(p);
    GIANT_CHECK(w != nullptr && w->striding && w->character == sim::k_no_character);
    GIANT_CHECK(f.physics.world().characters() == 0);
    GIANT_CHECK(r.value["phase"] == "walking" && r.value["path"].size() == 2 && r.value["striding"] == true);
    // Over the house: up onto it (not at once: at the rate it climbs) and down again, never through it.
    double highest = 0.0, on_house = 0.0, last_x = 20.0;
    bool popped = false;
    double last_y = 0.0;
    for (int k = 0; k < 400 && f.walker(p)["phase"] == "walking"; ++k) {
        GIANT_CHECK(f.run("step_physics", {{"seconds", 0.05}}).ok);
        const Json j = f.walker(p);
        const double x = j["feet"][0].get<double>(), y = j["feet"][1].get<double>();
        highest = std::max(highest, y);
        if (std::fabs(x - 50.0) < 1.0) on_house = y;
        popped = popped || std::fabs(y - last_y) > 4.0 * 6.4 * 0.05 + 0.02;
        GIANT_CHECK(x >= last_x - 1e-6 && std::fabs(j["feet"][2].get<double>() - 64.0) < 0.01);
        last_x = x;
        last_y = y;
    }
    Json j = f.walker(p);
    GIANT_CHECK(j["phase"] == "arrived" && std::fabs(j["feet"][0].get<double>() - 80.0) < 5.0);
    GIANT_CHECK(std::fabs(highest - 3.0) < 0.01 && std::fabs(on_house - 3.0) < 0.01 && !popped);
    GIANT_CHECK(std::fabs(j["feet"][1].get<double>()) < 0.01); // down on the floor again
    GIANT_CHECK(std::fabs(j["pace"].get<float>() - 5.6f) < 1e-4f);
    // Drawn where it strides; where it stands and how it moves is told.
    const auto pose = f.walkers.poses().find(p);
    GIANT_CHECK(pose != f.walkers.poses().end() && std::fabs(pose->second.position.x - j["feet"][0].get<double>()) < 0.2);
    GIANT_CHECK(std::fabs(pose->second.position.y - 0.9 * 16.0) < 0.05);
    const auto standing = f.walkers.standing(p);
    GIANT_CHECK(standing && std::fabs(standing->feet.x - j["feet"][0].get<double>()) < 1e-6);
    // Into the wall: stopped short of it by its width, and it fails (its way would be the same again).
    GIANT_CHECK(f.run("walk_to", {{"id", p}, {"to", {120.0, 0.0, 64.0}}}).ok);
    for (int k = 0; k < 200 && f.walker(p)["phase"] == "walking"; ++k) GIANT_CHECK(f.run("step_physics", {{"seconds", 0.1}}).ok);
    j = f.walker(p);
    GIANT_CHECK(j["phase"] == "failed" && j["reason"] == "stuck");
    GIANT_CHECK(j["feet"][0].get<double>() < 98.0 - 4.0 + 0.2 && j["feet"][0].get<double>() > 90.0);
    // Shrunk under the width: a character again where it stands; grown again: striding from there.
    f.sizes[p] = 2.0f;
    GIANT_CHECK(f.run("step_physics", {{"seconds", 0.1}}).ok);
    GIANT_CHECK(!w->striding && f.physics.world().characters() == 1);
    GIANT_CHECK(std::fabs(f.physics.world().character_state(w->character)->position.x - j["feet"][0].get<double>()) < 0.1);
    f.sizes[p] = 16.0f;
    GIANT_CHECK(f.run("step_physics", {{"seconds", 0.1}}).ok);
    GIANT_CHECK(w->striding && f.physics.world().characters() == 0 && w->character == sim::k_no_character);
    // Stopped: let go.
    GIANT_CHECK(f.run("stop_walker", {{"id", p}}).ok);
    GIANT_CHECK(f.walkers.size() == 0 && f.walkers.poses().empty());
}

GIANT_TEST("walker size: a striding giant walks right up to what is breakable, held there while it stands, through once it is down") {
    Fixture f;
    f.floor();
    Json blocks = Json::array();
    for (int y = 0; y < 5; ++y) {
        for (int z = -2; z < 2; ++z) blocks.push_back({{"shape", "cube"}, {"position", {0.0, 2.0 + 4 * y, 2.0 + 4 * z}}, {"scale", {1.0, 4.0, 4.0}}});
    }
    // One no giant wears through in the time she pushes at it, and one she does.
    GIANT_CHECK(f.run("create_kit", {{"name", "wall"}, {"pieces", blocks}, {"breakable", true}}).ok);
    GIANT_CHECK(f.run("set_kit_breakable", {{"name", "wall"}, {"breakable", true}, {"strength", 1e9}}).ok);
    f.create({{"kit", "wall"}, {"position", {60.0, 0.0, 64.0}}});
    const world::EntityId p = f.person(30.0, 64.0, 16.0f); // 4 m round, stopped 4 m short of a wall that never breaks
    GIANT_CHECK(f.run("simulate", {{"on", true}}).ok && f.run("walk_to", {{"id", p}, {"to", {100.0, 0.0, 64.0}}}).ok);
    double furthest = 0.0;
    int pushing = 0;
    for (int k = 0; k < 400 && f.walker(p)["phase"] == "walking"; ++k) {
        GIANT_CHECK(f.run("step_physics", {{"seconds", 0.1}}).ok);
        pushing += f.walkers.find(p)->shoving ? 1 : 0;
        furthest = std::max(furthest, f.walker(p)["feet"][0].get<double>());
    }
    GIANT_CHECK(furthest > 59.5 - 1.8 && furthest < 59.5 - 1.0); // (her body's depth: k_core_share of it)
    // She pushes for a good while, then gives up; nothing broke.
    GIANT_CHECK(pushing > 50 && f.walker(p)["phase"] == "failed" && f.physics.bodies().stats().broken_kits == 0);
    GIANT_CHECK(f.physics.blow_count(PhysicsState::BlowKind::limb) > 0);
    GIANT_CHECK(f.run("set_kit_breakable", {{"name", "wall"}, {"breakable", true}, {"strength", 20000}}).ok);
    GIANT_CHECK(f.run("walk_to", {{"id", p}, {"to", {100.0, 0.0, 64.0}}}).ok);
    for (int k = 0; k < 300 && f.walker(p)["phase"] == "walking"; ++k) GIANT_CHECK(f.run("step_physics", {{"seconds", 0.1}}).ok);
    GIANT_CHECK(f.walker(p)["phase"] == "arrived" && f.physics.bodies().stats().broken_kits == 1);
}

GIANT_TEST("walker size: what is breakable holds a striding giant across her whole width; brushed along it is hardly pushed") {
    // A tower that never breaks, off her line: she is stopped by it as by one that is not breakable.
    for (const bool breakable : {false, true}) {
        Fixture f;
        f.floor();
        GIANT_CHECK(f.run("create_kit", {{"name", "tower"}, {"pieces", {{{"shape", "cube"}, {"position", {0.0, 15.0, 0.0}}, {"scale", {4.0, 30.0, 4.0}}}}}}).ok);
        GIANT_CHECK(f.run("set_kit_breakable", {{"name", "tower"}, {"breakable", breakable}, {"strength", 1e9}}).ok);
        f.create({{"kit", "tower"}, {"position", {60.0, 0.0, 68.0}}}); // (her side at 0.7 of 4 m)
        const world::EntityId p = f.person(30.0, 64.0, 16.0f);
        GIANT_CHECK(f.run("simulate", {{"on", true}}).ok && f.run("walk_to", {{"id", p}, {"to", {110.0, 0.0, 64.0}}}).ok);
        for (int k = 0; k < 400 && f.walker(p)["phase"] == "walking"; ++k) GIANT_CHECK(f.run("step_physics", {{"seconds", 0.1}}).ok);
        GIANT_CHECK(f.walker(p)["phase"] == "failed" && f.walker(p)["feet"][0].get<double>() < 58.0);
    }
    // Along a long wall, a few degrees into it: a small share of what she pushes with head on.
    float felt[2] = {};
    for (const int way : {0, 1}) {
        Fixture f;
        f.floor();
        Json blocks = Json::array();
        for (int i = 0; i < 12; ++i) blocks.push_back({{"shape", "cube"}, {"position", {8.0 * i, 10.0, 0.0}}, {"scale", {8.0, 20.0, 1.0}}});
        GIANT_CHECK(f.run("create_kit", {{"name", "wall"}, {"pieces", blocks}}).ok);
        GIANT_CHECK(f.run("set_kit_breakable", {{"name", "wall"}, {"breakable", true}, {"strength", 1e9}}).ok);
        f.create({{"kit", "wall"}, {"position", {15.0, 0.0, 70.0}}});
        const world::EntityId p = f.person(30.0, 67.5, 16.0f);
        GIANT_CHECK(f.run("simulate", {{"on", true}}).ok);
        GIANT_CHECK(f.run("walk_to", {{"id", p}, {"to", way == 0 ? Json{100.0, 0.0, 71.0} : Json{30.0, 0.0, 110.0}}}).ok);
        double total = 0.0;
        for (int k = 0; k < 30; ++k) {
            GIANT_CHECK(f.run("step_physics", {{"seconds", 0.1}}).ok);
            for (const PhysicsState::Blow& b : f.physics.take_blows()) {
                total += static_cast<double>(b.impulse);
                GIANT_CHECK(b.direction.z > 0.99f); // into the wall, not along it
            }
        }
        felt[way] = static_cast<float>(total);
        if (way == 1) {
            // Shrunk while she pushes: a person again, not pushing any more.
            GIANT_CHECK(f.walkers.find(p)->shoving);
            f.sizes[p] = 1.0f;
            GIANT_CHECK(f.run("step_physics", {{"seconds", 0.1}}).ok);
            GIANT_CHECK(!f.walkers.find(p)->striding && !f.walkers.find(p)->shoving);
        }
    }
    GIANT_CHECK(felt[1] > 0.0f && felt[0] < 0.1f * felt[1]);
}

GIANT_TEST("walker size: one striding off an edge falls and lands; along a wall it slides") {
    Fixture f;
    f.floor();
    // A terrace 20 m up it starts on, ending at x = 40.
    f.create({{"shape", "cube"}, {"position", {20.0, 10.0, 64.0}}, {"scale", {40.0, 20.0, 40.0}}});
    const world::EntityId p = f.create({{"shape", "cube"}, {"position", {30.0, 29.0, 64.0}}, {"scale", {0.5, 1.8, 0.5}}, {"body", "none"}});
    f.sizes[p] = 10.0f; // 2.5 m round, a 4 m step
    GIANT_CHECK(f.run("simulate", {{"on", true}}).ok);
    GIANT_CHECK(f.run("walk_to", {{"id", p}, {"to", {70.0, 0.0, 64.0}}}).ok);
    bool fell = false;
    double fastest_drop = 0.0, last_y = 20.0;
    for (int k = 0; k < 1500 && f.walker(p)["phase"] == "walking"; ++k) {
        GIANT_CHECK(f.run("step_physics", {{"seconds", 1.0 / 60.0}}).ok);
        const double y = f.walker(p)["feet"][1].get<double>();
        fastest_drop = std::max(fastest_drop, (last_y - y) * 60.0);
        fell = fell || (y < 15.0 && y > 1.0);
        last_y = y;
    }
    Json j = f.walker(p);
    GIANT_CHECK(j["phase"] == "arrived" && fell && std::fabs(j["feet"][1].get<double>()) < 0.01);
    GIANT_CHECK(fastest_drop > 10.0); // fallen (20 m: near 20 m/s at the end), not let down at the rate of a step
    // A wall slanted across its way: it slides along it rather than stopping.
    Fixture g;
    g.floor();
    g.create({{"shape", "cube"}, {"position", {60.0, 20.0, 64.0}}, {"scale", {2.0, 40.0, 40.0}}, {"rotation", {{"pitch", 0.0}, {"yaw", 45.0}, {"roll", 0.0}}}});
    const world::EntityId q = g.person(30.0, 64.0, 10.0f);
    GIANT_CHECK(g.run("simulate", {{"on", true}}).ok);
    GIANT_CHECK(g.run("walk_to", {{"id", q}, {"to", {110.0, 0.0, 64.0}}}).ok);
    for (int k = 0; k < 100; ++k) GIANT_CHECK(g.run("step_physics", {{"seconds", 0.1}}).ok);
    j = g.walker(q);
    GIANT_CHECK(std::fabs(j["feet"][2].get<double>() - 64.0) > 3.0); // slid sideways along it
}

GIANT_TEST("walker size: growing past the width mid-walk it goes straight on; shrunk again it looks for the map's way") {
    Fixture f;
    f.floor();
    f.create({{"shape", "cube"}, {"position", {64.0, 1.5, 64.0}}, {"scale", {0.5, 3.0, 24.0}}}); // a wall across its way
    const world::EntityId p = f.person(50.0, 64.0);
    GIANT_CHECK(f.run("simulate", {{"on", true}}).ok);
    ai::CommandResult r = f.run("walk_to", {{"id", p}, {"to", {80.0, 0.0, 64.0}}});
    GIANT_CHECK(r.ok && r.value["path"].size() >= 3); // round the wall
    GIANT_CHECK(f.run("step_physics", {{"seconds", 2.0}}).ok);
    const WalkerState::Walker* w = f.walkers.find(p);
    GIANT_CHECK(w != nullptr && !w->striding && std::fabs(w->feet.z - 64.0) > 0.5); // on its way round
    // Grown: striding, straight there from where it is (over the wall, under its knee now).
    f.sizes[p] = 16.0f;
    GIANT_CHECK(f.run("step_physics", {{"seconds", 0.05}}).ok);
    Json j = f.walker(p);
    GIANT_CHECK(w->striding && j["phase"] == "walking" && j["path"].size() == 2);
    GIANT_CHECK(std::fabs(j["path"][1][0].get<double>() - 80.0) < 1e-6);
    // Shrunk part way: a character again, its way the map's from there.
    GIANT_CHECK(f.run("step_physics", {{"seconds", 1.0}}).ok);
    f.sizes[p] = 1.0f;
    GIANT_CHECK(f.run("step_physics", {{"seconds", 0.05}}).ok);
    GIANT_CHECK(!w->striding && f.physics.world().characters() == 1);
    GIANT_CHECK(f.walker(p)["phase"] == "searching");
    for (int k = 0; k < 40 && f.walker(p)["phase"] == "searching"; ++k) {
        f.nav.update(f.state.scene); // (the search goes on with the frames)
        GIANT_CHECK(f.run("step_physics", {{"seconds", 0.05}}).ok);
    }
    for (int k = 0; k < 200 && f.walker(p)["phase"] == "walking"; ++k) GIANT_CHECK(f.run("step_physics", {{"seconds", 0.25}}).ok);
    j = f.walker(p);
    GIANT_CHECK(j["phase"] == "arrived" && std::hypot(j["feet"][0].get<double>() - 80.0, j["feet"][2].get<double>() - 64.0) < 0.8);
}

GIANT_TEST("walker size: a plain shape let go and sent again at its size starts on its feet; one standing stays put; past the world's edge it waits") {
    Fixture f;
    f.floor(); // from 4 to 124 each way
    const world::EntityId p = f.person(30.0, 64.0, 4.0f);
    GIANT_CHECK(f.run("simulate", {{"on", true}}).ok);
    // Where it would be drawn standing (its middle 3.6 m up): its feet are on the floor.
    f.state.scene.modify(p)->transform.position.y = 3.6;
    GIANT_CHECK(std::fabs(f.walkers.feet_of(f.state.scene, p)->y) < 1e-6);
    GIANT_CHECK(f.run("walk_to", {{"id", p}, {"to", {40.0, 0.0, 64.0}}}).ok);
    GIANT_CHECK(std::fabs(f.walkers.find(p)->feet.y) < 1e-6);
    GIANT_CHECK(f.run("step_physics", {{"seconds", 0.5}}).ok);
    GIANT_CHECK(std::fabs(f.walker(p)["feet"][1].get<double>()) < 0.05); // not dropped from the air
    // A giant arrived stands where it is, step after step.
    const world::EntityId g = f.person(60.0, 30.0, 16.0f);
    GIANT_CHECK(f.run("walk_to", {{"id", g}, {"to", {80.0, 0.0, 30.0}}}).ok);
    for (int k = 0; k < 200 && f.walker(g)["phase"] == "walking"; ++k) GIANT_CHECK(f.run("step_physics", {{"seconds", 0.1}}).ok);
    GIANT_CHECK(f.walker(g)["phase"] == "arrived" && f.walkers.find(g)->grounded);
    const DVec3 stood = f.walkers.find(g)->feet;
    GIANT_CHECK(f.run("step_physics", {{"seconds", 2.0}}).ok);
    const DVec3 still = f.walkers.find(g)->feet;
    GIANT_CHECK(stood.x == still.x && stood.y == still.y && stood.z == still.z);
    const auto pose = f.walkers.poses().find(g);
    GIANT_CHECK(pose != f.walkers.poses().end() && std::fabs(pose->second.position.x - still.x) < 1e-6);
    // Sent past the floor's edge: it does not fall out of the world; it waits at the edge and fails.
    GIANT_CHECK(f.run("walk_to", {{"id", g}, {"to", {160.0, 0.0, 30.0}}}).ok);
    for (int k = 0; k < 400 && f.walker(g)["phase"] == "walking"; ++k) GIANT_CHECK(f.run("step_physics", {{"seconds", 0.1}}).ok);
    const Json j = f.walker(g);
    GIANT_CHECK(j["phase"] == "failed" && j["reason"] == "stuck");
    GIANT_CHECK(std::fabs(j["feet"][1].get<double>()) < 0.01 && j["feet"][0].get<double>() > 115.0 && j["feet"][0].get<double>() < 130.0);
}

GIANT_TEST("walker size: a giant sent before the ground under it is in waits for it, and is not stuck") {
    // (A terrain's bodies are made on workers, a tile at a time: sent at once, it may find nothing under it yet.)
    for (int run = 0; run < 3; ++run) {
        Fixture f;
        f.state.scene.terrain.set_samples(64);
        for (i32 z = 0; z <= 1; ++z) {
            for (i32 x = 0; x <= 1; ++x) f.state.scene.terrain.set({x, z}, world::Terrain::Heights(64 * 64, 0.0f));
        }
        const world::EntityId g = f.person(20.0, 64.0, 20.0f);
        GIANT_CHECK(f.run("simulate", {{"on", true}}).ok);
        GIANT_CHECK(f.run("walk_to", {{"id", g}, {"to", {60.0, 0.0, 64.0}}}).ok);
        for (int k = 0; k < 3000 && f.walker(g)["phase"] == "walking"; ++k) GIANT_CHECK(f.run("step_physics", {{"seconds", 0.1}}).ok);
        const Json j = f.walker(g);
        GIANT_CHECK(j["phase"] == "arrived" && j["feet"][0].get<double>() > 50.0 && std::fabs(j["feet"][1].get<double>()) < 0.05);
    }
}
