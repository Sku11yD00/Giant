// Trigger zones: made, changed, removed, undone, refused; while playing,
// what each watches going in and coming out runs its commands (an exit only
// answering an enter that fired), once and cooldown, turned off and on for
// a play, a menu holding them, play stopping forgetting them; and many zones
// over many bodies kept cheap.
#include "../src/editor_commands.h"
#include "../src/key_binds.h"
#include "../src/physics_state.h"
#include "../src/play_state.h"
#include "../src/trigger_state.h"

#include "giant_test.h"

#include <chrono>
#include <cstdio>
#include <string>
#include <unordered_map>
#include <vector>

using namespace giant;
using namespace giant::editor;
using ai::Json;

namespace {

// The trigger commands over stand-ins for what zones may run: `grow` (adds
// `by` to `grown`), `speak` (counts, the last `line` kept), `open_menu`
// (ends what may run), `show_toast` (fails), and `save_scene`, which no
// zone may run.
struct Fixture {
    ai::CommandRegistry commands;
    TriggerState triggers;
    PhysicsState physics;
    PlayState play{physics};
    EditorState state;
    double grown = 0.0;
    u32 spoken = 0;
    std::string line;
    bool menu = false;
    std::vector<u64> hit; // impact's ids
    std::unordered_map<world::EntityId, world::Transform> bodies;
    Fixture() {
        state.triggers = &triggers;
        state.play = &play;
        register_trigger_commands(commands, state);
        add("grow", Json{{"type", "object"}, {"additionalProperties", false}, {"required", {"by"}},
                         {"properties", {{"by", {{"type", "number"}, {"minimum", 0}, {"maximum", 1000}}}}}},
            [this](const Json& args, ai::CommandContext&) {
                grown += args["by"].get<double>();
                return ai::CommandResult::success();
            });
        add("speak", Json{{"type", "object"}, {"additionalProperties", false}, {"properties", {{"line", {{"type", "string"}}}}}},
            [this](const Json& args, ai::CommandContext&) {
                ++spoken;
                line = args.value("line", std::string());
                return ai::CommandResult::success();
            });
        add("open_menu", Json{{"type", "object"}, {"additionalProperties", false}}, [this](const Json&, ai::CommandContext&) {
            menu = true;
            return ai::CommandResult::success();
        });
        add("show_toast", Json{{"type", "object"}}, [](const Json&, ai::CommandContext&) { return ai::CommandResult::failure("no UI"); });
        add("save_scene", Json{{"type", "object"}, {"additionalProperties", false}}, [](const Json&, ai::CommandContext&) {
            return ai::CommandResult::success();
        });
        add("load_game", Json{{"type", "object"}}, [](const Json&, ai::CommandContext&) { return ai::CommandResult::success(); });
        add("impact", Json{{"type", "object"}, {"additionalProperties", false}, {"required", {"id"}},
                           {"properties", {{"id", {{"type", "integer"}, {"minimum", 0}}}}}},
            [this](const Json& args, ai::CommandContext&) {
                hit.push_back(args["id"].get<u64>());
                return ai::CommandResult::success();
            });
    }
    void add(const char* name, Json schema, std::function<ai::CommandResult(const Json&, ai::CommandContext&)> run_it) {
        GIANT_CHECK(commands.add({name, "A stand-in.", std::move(schema), false, std::move(run_it)}));
    }
    ai::CommandResult run(const char* name, const Json& args = Json::object()) { return commands.execute(name, args, {}); }
    // A frame of play with the player's middle at `player` (none: not there).
    usize frame(std::optional<DVec3> player, double seconds = 1.0 / 60.0) {
        TriggerWatch watch;
        watch.player = player;
        watch.bodies = &bodies;
        return triggers.update(state.scene, watch, commands, seconds, [this] { return !menu; });
    }
    static Json grow(double by) { return Json::array({{{"command", "grow"}, {"args", {{"by", by}}}}}); }
};

world::Transform at(double x, double y, double z) {
    world::Transform t;
    t.position = {x, y, z};
    return t;
}

} // namespace

GIANT_TEST("trigger commands: a zone is made, changed field by field, shown, removed, and each step undone") {
    Fixture f;
    // A new one needs a place.
    GIANT_CHECK(!f.run("set_trigger", {{"name", "door"}}).ok && f.state.scene.triggers.empty());
    ai::CommandResult r = f.run("set_trigger", {{"name", "door"}, {"position", {1, 2, 3}}, {"size", 4}, {"on_enter", Fixture::grow(5)}});
    GIANT_CHECK(r.ok && f.state.scene.triggers.size() == 1 && r.value["size"] == Json::array({4.0, 4.0, 4.0}));
    GIANT_CHECK(r.value["who"] == "player" && r.value["shape"] == "box" && r.value["on_enter"][0]["args"]["by"] == 5);
    // Only what is given changes.
    r = f.run("set_trigger", {{"name", "door"}, {"shape", "sphere"}, {"yaw", 45}, {"once", true}});
    const world::TriggerZone& z = f.state.scene.triggers[0];
    GIANT_CHECK(r.ok && z.shape == world::TriggerShape::sphere && z.position.y == 2.0 && z.size.x == 4.0f && z.once &&
                z.on_enter.size() == 1);
    GIANT_CHECK(f.commands.undo() && !f.state.scene.triggers[0].once && f.state.scene.triggers[0].shape == world::TriggerShape::box);
    GIANT_CHECK(f.commands.redo() && f.state.scene.triggers[0].once);
    // The same again: nothing to undo.
    const usize steps = f.commands.undo_names().size();
    GIANT_CHECK(f.run("set_trigger", {{"name", "door"}, {"once", true}}).ok && f.commands.undo_names().size() == steps);
    GIANT_CHECK(f.run("set_trigger", {{"name", "pit"}, {"position", {0, 0, 0}}, {"who", "bodies"}}).ok);
    r = f.run("get_triggers");
    GIANT_CHECK(r.ok && r.value["count"] == 2 && r.value["zones"].size() == 2 && r.value["zones"][1]["name"] == "pit");
    GIANT_CHECK(f.run("get_triggers", {{"limit", 1}, {"offset", 1}}).value["zones"][0]["name"] == "pit");
    GIANT_CHECK(f.run("get_triggers", {{"name", "door"}}).value["zones"].size() == 1 && !f.run("get_triggers", {{"name", "gate"}}).ok);
    // Removed, one and all, undone.
    GIANT_CHECK(!f.run("remove_trigger", {{"name", "gate"}}).ok && !f.run("remove_trigger").ok);
    GIANT_CHECK(f.run("remove_trigger", {{"name", "door"}}).ok && f.state.scene.triggers.size() == 1);
    GIANT_CHECK(f.run("remove_trigger", {{"all", true}}).ok && f.state.scene.triggers.empty());
    GIANT_CHECK(f.commands.undo() && f.commands.undo() && f.state.scene.triggers.size() == 2);
}

GIANT_TEST("trigger commands: refused are commands a zone may not run, args they do not take, and bad zones") {
    Fixture f;
    const auto set = [&f](Json args) {
        args["name"] = "z";
        args["position"] = {0, 0, 0};
        return f.run("set_trigger", args);
    };
    GIANT_CHECK(!set({{"on_enter", Json::array({{{"command", "save_scene"}}})}}).ok); // not a game's
    GIANT_CHECK(!set({{"on_enter", Json::array({{{"command", "fly"}}})}}).ok);        // no such command
    GIANT_CHECK(!set({{"on_exit", Json::array({{{"command", "grow"}, {"args", {{"by", -1}}}}})}}).ok);
    GIANT_CHECK(!set({{"on_enter", Json::array({{{"command", "grow"}, {"args", {{"by", 1}, {"wait", true}}}}})}}).ok);
    GIANT_CHECK(!set({{"who", "entities"}}).ok);              // with no entities
    GIANT_CHECK(!set({{"entities", {4, 4}}, {"who", "entities"}}).ok);
    GIANT_CHECK(!set({{"size", {1, 0, 1}}}).ok && !set({{"cooldown", -1}}).ok);
    // A size: one number or three, each a number in range.
    for (const Json& size : {Json{1, 2}, Json{1, 2, 3, 4}, Json{true, 2, 3}, Json("big"), Json(0), Json(2e5)}) GIANT_CHECK(!set({{"size", size}}).ok);
    const ai::CommandResult load = set({{"on_enter", Json::array({{{"command", "load_game"}}})}}); // (no press: it would load for ever)
    GIANT_CHECK(!load.ok && load.error.find("not for a trigger") != std::string::npos);
    GIANT_CHECK(!f.run("set_trigger", {{"name", "two\nlines"}, {"position", {0, 0, 0}}}).ok);
    GIANT_CHECK(f.state.scene.triggers.empty());
    // enable_trigger: only while playing.
    GIANT_CHECK(set({}).ok && !f.run("enable_trigger", {{"name", "z"}, {"enabled", false}}).ok);
}

GIANT_TEST("triggers: the player going in runs on_enter, coming out on_exit; once, cooldown, and already inside") {
    Fixture f;
    GIANT_CHECK(f.run("set_trigger", {{"name", "door"}, {"position", {10, 0, 0}}, {"size", {2, 4, 2}},
                                      {"on_enter", Fixture::grow(1)}, {"on_exit", Fixture::grow(100)}}).ok);
    GIANT_CHECK(f.frame(DVec3{0, 0, 0}) == 0 && f.grown == 0.0);
    GIANT_CHECK(f.frame(DVec3{10, 1, 0}) == 1 && f.grown == 1.0);
    GIANT_CHECK(f.frame(DVec3{10.5, 1, 0.5}) == 0 && f.grown == 1.0); // (still in)
    GIANT_CHECK(f.frame(DVec3{20, 0, 0}) == 1 && f.grown == 101.0);
    GIANT_CHECK(f.triggers.zone("door")->enters == 1 && f.triggers.zone("door")->exits == 1);
    ai::CommandResult r = f.run("get_triggers");
    GIANT_CHECK(r.value["zones"][0]["playing"]["inside"] == 0 && r.value["zones"][0]["playing"]["exits"] == 1);
    GIANT_CHECK(r.value["playing"]["runs"] == 2 && r.value["playing"]["last"]["ok"] == true);
    // Once: its enter fires once a play, and an exit answers only that one.
    f.state.scene.triggers[0].once = true;
    f.triggers.stop();
    f.grown = 0.0;
    (void)f.frame(DVec3{10, 0, 0});
    (void)f.frame(DVec3{0, 0, 0});
    (void)f.frame(DVec3{10, 0, 0});
    (void)f.frame(DVec3{0, 0, 0});
    GIANT_CHECK(f.grown == 101.0);
    // Cooldown: 2 s before another enter (exits answer only those that fired).
    f.state.scene.triggers[0].once = false;
    f.state.scene.triggers[0].cooldown = 2.0f;
    f.triggers.stop();
    f.grown = 0.0;
    (void)f.frame(DVec3{10, 0, 0}, 0.5);
    (void)f.frame(DVec3{0, 0, 0}, 0.5);
    (void)f.frame(DVec3{10, 0, 0}, 0.5); // (1.5 s: too soon)
    (void)f.frame(DVec3{0, 0, 0}, 0.5);
    GIANT_CHECK(f.grown == 101.0);
    (void)f.frame(DVec3{10, 0, 0}, 0.5); // (2.5 s)
    GIANT_CHECK(f.grown == 102.0);
    // Play stopped while inside: no exit; started again inside: it goes in.
    f.triggers.stop();
    GIANT_CHECK(f.frame(DVec3{10, 0, 0}) == 1 && f.grown == 103.0);
    // A command that fails is reported, and does not stop the rest.
    f.state.scene.triggers[0].on_enter = {{"show_toast", "{}"}, {"grow", R"({"by":1})"}};
    f.triggers.stop();
    GIANT_CHECK(f.frame(DVec3{10, 0, 0}) == 2 && f.grown == 104.0 && f.triggers.last()->ok);
    // One from a file a zone may not run: refused when its turn comes.
    f.state.scene.triggers[0].on_enter = {{"save_scene", "{}"}};
    f.triggers.stop();
    GIANT_CHECK(f.frame(DVec3{10, 0, 0}) == 1 && !f.triggers.last()->ok && f.triggers.last()->error.find("not for a trigger") != std::string::npos);
    GIANT_CHECK(f.run("get_triggers").value["zones"][0]["on_enter"][0].contains("refused"));
}

GIANT_TEST("triggers: bodies, people and listed entities, each one entering and leaving on its own") {
    Fixture f;
    GIANT_CHECK(f.run("set_trigger", {{"name", "pit"}, {"shape", "sphere"}, {"position", {0, 0, 0}}, {"size", 10}, {"who", "bodies"},
                                      {"on_enter", Fixture::grow(1)}, {"on_exit", Fixture::grow(10)}}).ok);
    f.bodies = {{11, at(0, 0, 0)}, {12, at(1, 1, 1)}, {13, at(40, 0, 0)}};
    GIANT_CHECK(f.frame(std::nullopt) == 2 && f.grown == 2.0);
    f.bodies[13] = at(-2, 0, 2);
    f.bodies.erase(11); // (gone: it comes out)
    GIANT_CHECK(f.frame(std::nullopt) == 2 && f.grown == 13.0 && f.triggers.zone("pit")->inside.size() == 2);
    // People: those standing for people near (the scene's last entities), where they are drawn.
    world::Entity ada;
    ada.name = "Ada";
    ada.person = 3;
    ada.transform = at(100, 0, 100);
    const world::EntityId ada_id = f.state.scene.add(ada);
    world::Entity crate;
    crate.name = "crate";
    crate.transform = at(100, 0, 100);
    const world::EntityId crate_id = f.state.scene.add(crate);
    GIANT_CHECK(f.run("set_trigger", {{"name", "square"}, {"position", {100, 0, 100}}, {"size", 6}, {"who", "people"},
                                      {"on_enter", Json::array({{{"command", "speak"}}})}}).ok);
    (void)f.frame(std::nullopt);
    GIANT_CHECK(f.spoken == 1 && f.triggers.zone("square")->inside.size() == 1 && f.triggers.zone("square")->inside[0].first == ada_id);
    // Listed entities: where the scene has them, or where something poses them.
    GIANT_CHECK(f.run("set_trigger", {{"name", "dock"}, {"position", {50, 0, 0}}, {"size", 4}, {"who", "entities"},
                                      {"entities", {crate_id}}, {"on_enter", Fixture::grow(1000)}}).ok);
    (void)f.frame(std::nullopt);
    GIANT_CHECK(f.grown == 13.0);
    std::unordered_map<world::EntityId, world::Transform> posed{{crate_id, at(50, 1, 0)}};
    TriggerWatch watch;
    watch.bodies = &f.bodies;
    watch.drawn.walkers = &posed;
    (void)f.triggers.update(f.state.scene, watch, f.commands, 0.1);
    GIANT_CHECK(f.grown == 1013.0);
}

GIANT_TEST("triggers: turned off and on for a play, held by a menu, at most 64 a frame, renamed or removed forgotten") {
    Fixture f;
    GIANT_CHECK(f.run("set_trigger", {{"name", "door"}, {"position", {0, 0, 0}}, {"size", 4}, {"on_enter", Fixture::grow(1)},
                                      {"on_exit", Fixture::grow(100)}}).ok);
    GIANT_CHECK(f.play.start(f.state.scene, f.state.camera, f.state.scene_generation) && f.play.playing());
    (void)f.frame(DVec3{0, 0, 0});
    GIANT_CHECK(f.grown == 1.0);
    // Off: forgotten, no exit; the saved zone untouched. On again while inside: it goes in.
    ai::CommandResult r = f.run("enable_trigger", {{"name", "door"}, {"enabled", false}});
    GIANT_CHECK(r.ok && r.value["name"] == "door" && r.value["enabled"] == false && f.state.scene.triggers[0].enabled);
    GIANT_CHECK(f.run("get_triggers").value["zones"][0]["playing"]["enabled"] == false);
    (void)f.frame(DVec3{0, 0, 0});
    GIANT_CHECK(f.grown == 1.0 && f.triggers.zone("door")->inside.empty());
    GIANT_CHECK(f.run("enable_trigger", {{"name", "door"}}).ok && !f.run("enable_trigger", {{"name", "gate"}}).ok);
    (void)f.frame(DVec3{0, 0, 0});
    GIANT_CHECK(f.grown == 2.0);
    // A zone's own command may turn another off (a lever arming a trap).
    GIANT_CHECK(f.run("set_trigger", {{"name", "lever"}, {"position", {30, 0, 0}}, {"size", 2},
                                      {"on_enter", Json::array({{{"command", "enable_trigger"}, {"args", {{"name", "door"}, {"enabled", false}}}}})}}).ok);
    (void)f.frame(DVec3{30, 0, 0}); // (out of the door: its exit)
    GIANT_CHECK(f.grown == 102.0 && !f.triggers.enabled(f.state.scene.triggers[0]));
    // Stopping play forgets what a play turned off.
    f.triggers.stop();
    GIANT_CHECK(f.triggers.enabled(f.state.scene.triggers[0]));
    // A menu opened by one: the rest wait for the next frame it is closed.
    f.state.scene.triggers[1].on_enter = {{"open_menu", "{}"}, {"speak", "{}"}};
    (void)f.frame(DVec3{30, 0, 0});
    GIANT_CHECK(f.menu && f.spoken == 0 && f.triggers.waiting() == 1);
    (void)f.frame(DVec3{30, 0, 0});
    GIANT_CHECK(f.spoken == 0);
    f.menu = false;
    (void)f.frame(DVec3{30, 0, 0});
    GIANT_CHECK(f.spoken == 1 && f.triggers.waiting() == 0);
    // Many at once: a zone queues 32 a frame (the rest dropped, counted), 64 run a frame, the rest after.
    for (const char* name : {"pit", "pit2", "pit3"}) {
        GIANT_CHECK(f.run("set_trigger", {{"name", name}, {"position", {500, 0, 0}}, {"size", 100}, {"who", "bodies"},
                                          {"on_enter", Json::array({{{"command", "speak"}}})}}).ok);
    }
    for (u64 i = 1; i <= 100; ++i) f.bodies[i] = at(500.0 + static_cast<double>(i) * 0.1, 0, 0);
    f.spoken = 0;
    GIANT_CHECK(f.frame(std::nullopt) == TriggerState::k_most_runs_a_frame && f.triggers.waiting() == 32);
    GIANT_CHECK(f.triggers.zone("pit")->dropped == 68 && f.triggers.zone("pit")->inside.size() == 100);
    GIANT_CHECK(f.frame(std::nullopt) == 32 && f.spoken == 96);
    GIANT_CHECK(f.run("get_triggers", {{"name", "pit"}}).value["zones"][0]["playing"]["dropped"] == 68);
    // Renamed (as a new zone) or removed: what the old one held is forgotten.
    f.state.scene.triggers[2].name = "hole";
    (void)f.frame(std::nullopt);
    GIANT_CHECK(f.triggers.zone("pit") == nullptr && f.triggers.zone("hole")->inside.size() == 100);
}

GIANT_TEST("triggers: what went in handed to its command, a group's first in and last out, and enable_trigger before the first look") {
    Fixture f;
    // "$other": the id of what went in (checked at set time with an id in its place).
    GIANT_CHECK(f.run("set_trigger", {{"name", "pit"}, {"position", {0, 0, 0}}, {"size", 10}, {"who", "bodies"},
                                      {"on_enter", Json::array({{{"command", "impact"}, {"args", {{"id", "$other"}}}}})}}).ok);
    GIANT_CHECK(!f.run("set_trigger", {{"name", "pit"}, {"on_enter", Json::array({{{"command", "impact"}, {"args", {{"id", "$someone"}}}}})}}).ok);
    f.bodies = {{21, at(1, 0, 0)}, {22, at(-1, 0, 0)}};
    (void)f.frame(std::nullopt);
    GIANT_CHECK(f.hit == (std::vector<u64>{21, 22}));
    // The player's: 0.
    GIANT_CHECK(f.run("set_trigger", {{"name", "gate"}, {"position", {0, 50, 0}}, {"size", 2},
                                      {"on_enter", Json::array({{{"command", "impact"}, {"args", {{"id", "$other"}}}}})}}).ok);
    (void)f.frame(DVec3{0, 50, 0});
    GIANT_CHECK(f.hit == (std::vector<u64>{21, 22, 0}));
    // As a group (a door): in as the first goes in, out as the last comes out.
    GIANT_CHECK(f.run("set_trigger", {{"name", "door"}, {"position", {100, 0, 0}}, {"size", 10}, {"who", "bodies"}, {"each", false},
                                      {"on_enter", Fixture::grow(1)}, {"on_exit", Fixture::grow(100)}}).ok);
    f.bodies[31] = at(100, 0, 0);
    (void)f.frame(std::nullopt);
    f.bodies[32] = at(101, 0, 0);
    (void)f.frame(std::nullopt);
    GIANT_CHECK(f.grown == 1.0);
    f.bodies.erase(31);
    (void)f.frame(std::nullopt);
    GIANT_CHECK(f.grown == 1.0);
    f.bodies.erase(32);
    (void)f.frame(std::nullopt);
    GIANT_CHECK(f.grown == 101.0 && f.triggers.zone("door")->enters == 1 && f.triggers.zone("door")->exits == 1);
    // Play started, the zone turned off before the frame's look: it stays off.
    f.triggers.stop();
    GIANT_CHECK(f.play.start(f.state.scene, f.state.camera, f.state.scene_generation) && f.play.playing());
    GIANT_CHECK(f.run("enable_trigger", {{"name", "door"}, {"enabled", false}}).ok);
    f.bodies[33] = at(100, 0, 0);
    (void)f.frame(std::nullopt);
    GIANT_CHECK(f.grown == 101.0 && f.triggers.zone("door")->inside.empty());
    // Turned off with its commands waiting: they do not run.
    GIANT_CHECK(f.run("enable_trigger", {{"name", "door"}}).ok);
    f.menu = true; // (held)
    (void)f.frame(std::nullopt);
    GIANT_CHECK(f.triggers.waiting() == 1 && f.run("enable_trigger", {{"name", "door"}, {"enabled", false}}).ok);
    GIANT_CHECK(f.triggers.waiting() == 0 && f.run("enable_trigger", {{"name", "door"}}).ok); // (on again before its turn: still dropped)
    f.menu = false;
    (void)f.frame(std::nullopt);
    GIANT_CHECK(f.grown == 101.0 && f.triggers.waiting() == 0);
}

GIANT_TEST("triggers stress: a hostile world of 1024 zones as wide as can be over 5000 bodies spreads over frames, never stalling one") {
    Fixture f;
    for (int i = 0; i < 1024; ++i) {
        world::TriggerZone z;
        z.name = "huge" + std::to_string(i);
        z.position = {0.0, 0.0, 0.0};
        z.size = {100000.0f, 100000.0f, 100000.0f};
        z.yaw_degrees = 30.0f;
        z.who = world::TriggerWho::bodies;
        z.on_enter = std::vector<world::TriggerAction>(8, world::TriggerAction{"speak", "{}"});
        f.state.scene.triggers.push_back(z);
    }
    for (u64 i = 1; i <= 5000; ++i) f.bodies[i] = at(static_cast<double>(i % 70) * 10.0, 0, static_cast<double>(i / 70) * 10.0);
    usize most_looked = 0;
    usize frames = 0;
    while (frames < 200 && !(f.triggers.zone("huge1023") != nullptr && f.triggers.zone("huge1023")->inside.size() == 5000)) {
        (void)f.frame(std::nullopt);
        most_looked = std::max(most_looked, f.triggers.looked());
        ++frames;
        GIANT_CHECK(f.triggers.waiting() <= TriggerState::k_most_waiting);
    }
    // (5000 a zone, 2^16 looks a frame: 14 zones a frame, every zone reached in about 75 frames.)
    std::printf("    1024 huge zones x 5000 bodies: every zone reached in %zu frames, at most %zu zones a frame, dropped %llu\n", frames,
                most_looked, static_cast<unsigned long long>(f.triggers.dropped()));
    GIANT_CHECK(frames < 100 && most_looked < 20);
    GIANT_CHECK(f.triggers.zone("huge0")->dropped > 0 && f.spoken <= frames * TriggerState::k_most_runs_a_frame);
}

GIANT_TEST("triggers stress: 1000 zones over 5000 bodies moving, with zones of every size, stay cheap and exact") {
    Fixture f;
    // Zones on a 32 x 32 grid 40 m apart, small boxes, turned ones and spheres, and one wide as the world.
    for (int i = 0; i < 1000; ++i) {
        world::TriggerZone z;
        z.name = "z" + std::to_string(i);
        z.shape = i % 3 == 0 ? world::TriggerShape::sphere : world::TriggerShape::box;
        z.position = {static_cast<double>(i % 32) * 40.0, 0.0, static_cast<double>(i / 32) * 40.0};
        z.size = {12.0f, 8.0f, 6.0f};
        z.yaw_degrees = static_cast<float>((i * 37) % 360) - 180.0f;
        z.who = world::TriggerWho::bodies;
        z.on_enter = {{"speak", "{}"}};
        if (i == 999) z.size = {5000.0f, 100.0f, 5000.0f};
        f.state.scene.triggers.push_back(z);
    }
    u32 seed = 7;
    const auto rnd = [&seed] {
        seed = seed * 1664525u + 1013904223u;
        return static_cast<double>(seed >> 8) / static_cast<double>(1u << 24);
    };
    for (u64 i = 1; i <= 5000; ++i) f.bodies[i] = at(rnd() * 1280.0, rnd() * 6.0 - 3.0, rnd() * 1280.0);
    double worst = 0.0;
    double total = 0.0;
    constexpr int k_frames = 30;
    for (int frame = 0; frame < k_frames; ++frame) {
        for (auto& [id, t] : f.bodies) t.position.x += (rnd() - 0.5) * 4.0; // (all of them moving)
        const auto t0 = std::chrono::steady_clock::now();
        TriggerWatch watch;
        watch.bodies = &f.bodies;
        (void)f.triggers.update(f.state.scene, watch, f.commands, 1.0 / 60.0);
        const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
        worst = std::max(worst, ms);
        total += ms;
        // Exact: what each zone holds is what a plain look at every body finds.
        if (frame == k_frames - 1) {
            for (const world::TriggerZone& z : f.state.scene.triggers) {
                usize n = 0;
                for (const auto& [id, t] : f.bodies) n += world::trigger_contains(z, t.position) ? 1u : 0u;
                GIANT_CHECK(f.triggers.zone(z.name)->inside.size() == n);
            }
        }
    }
    std::printf("    1000 zones x 5000 bodies: %.3f ms a frame on average, worst %.3f ms (runs %llu, waiting %zu, dropped %llu)\n",
                total / k_frames, worst, static_cast<unsigned long long>(f.triggers.runs()), f.triggers.waiting(),
                static_cast<unsigned long long>(f.triggers.dropped()));
    GIANT_CHECK(f.triggers.zone("z999")->inside.size() == 5000 && f.triggers.looked() == 1000);
    // (Debug and sanitizers run it far slower than a game's build: a loose bound that still catches a quadratic look.)
    GIANT_CHECK(total / k_frames < 250.0);
}
