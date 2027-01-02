// set_trigger, remove_trigger, get_triggers, enable_trigger: zones that run
// commands as things go in or come out while playing (trigger_state.h; kept
// with the scene as world::TriggerZone).
#include "editor_commands.h"
#include "key_binds.h"
#include "play_state.h"
#include "trigger_state.h"

#include "giant/core/assert.h"

#include <algorithm>
#include <cmath>
#include <string>
#include <utility>
#include <vector>

namespace giant::editor {

namespace {

using ai::CommandContext;
using ai::CommandResult;
using ai::Json;

void add(ai::CommandRegistry& registry, ai::CommandDesc desc) {
    const bool added = registry.add(std::move(desc));
    GIANT_ASSERT(added, "a trigger command is registered twice");
}

Json name_schema() { return {{"type", "string"}, {"minLength", 1}, {"maxLength", world::k_max_name_bytes}}; }

Json vec3_schema(double lo, double hi) {
    return {{"type", "array"}, {"minItems", 3}, {"maxItems", 3}, {"items", {{"type", "number"}, {"minimum", lo}, {"maximum", hi}}}};
}

Json actions_schema() {
    return {{"type", "array"},
            {"maxItems", world::k_max_trigger_actions},
            {"items",
             {{"type", "object"},
              {"additionalProperties", false},
              {"required", {"command"}},
              {"properties", {{"command", {{"type", "string"}, {"minLength", 1}, {"maxLength", 64}}}, {"args", {{"type", "object"}}}}}}}};
}

Json actions_json(const std::vector<world::TriggerAction>& actions) {
    Json list = Json::array();
    for (const world::TriggerAction& a : actions) {
        Json args = Json::parse(a.args, nullptr, false);
        Json one{{"command", a.command}, {"args", args.is_object() ? std::move(args) : Json::object()}};
        if (std::string why = trigger_action_refusal(a); !why.empty()) one["refused"] = std::move(why);
        list.push_back(std::move(one));
    }
    return list;
}

Json zone_json(const EditorState& state, const world::TriggerZone& z) {
    Json one{{"name", z.name},
             {"shape", world::to_string(z.shape)},
             {"position", Json::array({z.position.x, z.position.y, z.position.z})},
             {"size", Json::array({z.size.x, z.size.y, z.size.z})},
             {"yaw", z.yaw_degrees},
             {"who", world::to_string(z.who)},
             {"on_enter", actions_json(z.on_enter)},
             {"on_exit", actions_json(z.on_exit)},
             {"enabled", z.enabled},
             {"once", z.once},
             {"cooldown", z.cooldown},
             {"each", z.each}};
    if (z.who == world::TriggerWho::entities) one["entities"] = z.entities;
    if (state.triggers != nullptr) {
        if (const TriggerState::Zone* now = state.triggers->zone(z.name)) {
            one["playing"] = Json{{"inside", now->inside.size()},
                                  {"enters", now->enters},
                                  {"exits", now->exits},
                                  {"dropped", now->dropped},
                                  {"enabled", state.triggers->enabled(z)}};
        }
    }
    return one;
}

Json report(const EditorState& state, const Json& args = Json::object()) {
    const usize limit = args.value("limit", usize{100});
    const usize offset = args.value("offset", usize{0});
    const std::string only = args.value("name", std::string());
    Json zones = Json::array();
    usize shown = 0;
    for (usize i = 0; i < state.scene.triggers.size(); ++i) {
        const world::TriggerZone& z = state.scene.triggers[i];
        if (!only.empty()) {
            if (z.name == only) zones.push_back(zone_json(state, z));
            continue;
        }
        if (i < offset || shown >= limit) continue;
        zones.push_back(zone_json(state, z));
        ++shown;
    }
    Json out{{"zones", std::move(zones)}, {"count", state.scene.triggers.size()}, {"most", world::k_max_triggers}};
    if (state.triggers != nullptr) {
        Json playing{{"runs", state.triggers->runs()}, {"waiting", state.triggers->waiting()}, {"dropped", state.triggers->dropped()}};
        if (const auto& last = state.triggers->last()) {
            Json l{{"zone", last->zone}, {"command", last->command}, {"enter", last->enter}, {"ok", last->ok}};
            if (!last->ok) l["error"] = last->error;
            playing["last"] = std::move(l);
        }
        out["playing"] = std::move(playing);
    }
    return out;
}

void put(EditorState& state, CommandContext& context, std::vector<world::TriggerZone> to) {
    std::vector<world::TriggerZone> before = state.scene.triggers;
    state.scene.triggers = to;
    context.record(whole_change(
        state, "triggers", [&state, before = std::move(before)] { state.scene.triggers = before; },
        [&state, to = std::move(to)] { state.scene.triggers = to; }));
}

// The actions in `list`, each checked as bind_key checks a key's command.
std::string read_actions(const ai::CommandRegistry& registry, const Json& list, std::vector<world::TriggerAction>& out) {
    out.clear();
    for (const Json& one : list) {
        world::TriggerAction a;
        a.command = one["command"].get<std::string>();
        const Json args = one.contains("args") ? one["args"] : Json::object();
        a.args = args.dump();
        const ai::CommandDesc* command = registry.find(a.command);
        if (command == nullptr) return "there is no command '" + a.command + "'";
        if (std::string why = trigger_action_refusal(a); !why.empty()) return why;
        // (Checked with an id where "$other" stands: what went in, known when it runs.)
        if (std::string error = ai::validate_args(command->input_schema, trigger_args_with_other(args, 1)); !error.empty()) {
            return a.command + " does not take these args: " + error;
        }
        out.push_back(std::move(a));
    }
    return {};
}

} // namespace

void register_trigger_commands(ai::CommandRegistry& registry, EditorState& state) {
    add(registry,
        {"set_trigger",
         "Makes or changes a trigger zone (Godot's Area3D, s&box's trigger): a box or sphere in the world that runs "
         "commands while the world is played (play, or a packaged game) when something goes in (`on_enter`) or comes "
         "out (`on_exit`): a door that opens as the player nears, a toast in a cave, a cutscene at a ridge, a growth "
         "pulse when she steps into the square. `name` names it (a new name makes one, which needs `position`); only "
         "the fields given change. `shape` box (default) or sphere; `position` its middle [x, y, z] metres; `size` "
         "[x, y, z] a box's sides (a sphere: x across), or one number for all three (default 2); `yaw` degrees a box is "
         "turned about up. `who` it watches: player (default; its middle), bodies (what physics moves), people (those "
         "near, given entities), entities (those in `entities`, by id, at most 64: a giant, a cart; where each is drawn). "
         "`on_enter` and `on_exit` are at most 8 commands each, {command, args}, each one a key may run but load_game (bind_key's "
         "list: grow, speak, show_toast, play_cutscene, enable_trigger, ...; never `wait`, `force` or `resolve`); an arg "
         "whose value is the text \"$other\" is given the id of what went in or came out (the player's: 0, which a command wanting an entity refuses): run for "
         "each thing that goes in and each that comes out (an exit only answers an enter that fired), or with `each` "
         "false as a group (on_enter as the first goes in, on_exit as the last comes out: a door), as a game's own "
         "logic (nothing on the undo history), at most 64 a frame (more wait, at most 1024; a zone queues at most 32 a "
         "frame, more dropped and counted; get_triggers `playing`). "
         "Things already inside when play starts go in then. `once` true: it fires its enter once a play; `cooldown` "
         "seconds (0 to 3600) before it may fire an enter again. `enabled` false: it watches nothing (on again: what is "
         "inside goes in). At most 1024 zones. Saved with the scene or world. Undoable. Returns the zone as get_triggers "
         "shows it.",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"required", {"name"}},
              {"properties",
               {{"name", name_schema()},
                {"shape", {{"type", "string"}, {"enum", {"box", "sphere"}}}},
                {"position", vec3_schema(-1e8, 1e8)},
                {"size", {{"type", {"array", "number"}}}}, // (one number, or three: checked below)
                {"yaw", {{"type", "number"}, {"minimum", -360}, {"maximum", 360}}},
                {"who", {{"type", "string"}, {"enum", {"player", "bodies", "people", "entities"}}}},
                {"entities", {{"type", "array"}, {"maxItems", world::k_max_trigger_entities}, {"items", {{"type", "integer"}, {"minimum", 1}}}}},
                {"on_enter", actions_schema()},
                {"on_exit", actions_schema()},
                {"enabled", {{"type", "boolean"}}},
                {"once", {{"type", "boolean"}}},
                {"cooldown", {{"type", "number"}, {"minimum", 0}, {"maximum", 3600}}},
                {"each", {{"type", "boolean"}}}}}},
         false,
         [&state, &registry](const Json& args, CommandContext& context) {
             const std::string name = args["name"].get<std::string>();
             std::vector<world::TriggerZone> to = state.scene.triggers;
             auto at = std::find_if(to.begin(), to.end(), [&](const world::TriggerZone& z) { return z.name == name; });
             if (at == to.end()) {
                 if (!args.contains("position")) return CommandResult::failure("a new zone needs a `position`");
                 if (to.size() >= world::k_max_triggers) {
                     return CommandResult::failure("there are " + std::to_string(world::k_max_triggers) + " zones already (the most): remove one");
                 }
                 to.push_back({});
                 at = to.end() - 1;
                 at->name = name;
             }
             world::TriggerZone& z = *at;
             if (args.contains("shape")) z.shape = *world::trigger_shape_from_string(args["shape"].get<std::string>());
             if (args.contains("position")) {
                 const Json& p = args["position"];
                 z.position = {p[0].get<double>(), p[1].get<double>(), p[2].get<double>()};
             }
             if (args.contains("size")) {
                 const Json& s = args["size"];
                 const auto side = [](const Json& v) {
                     return v.is_number() && v.get<double>() >= 0.001 && v.get<double>() <= world::k_max_trigger_size;
                 };
                 if (side(s)) {
                     z.size = Vec3{s.get<float>(), s.get<float>(), s.get<float>()};
                 } else if (s.is_array() && s.size() == 3 && side(s[0]) && side(s[1]) && side(s[2])) {
                     z.size = Vec3{s[0].get<float>(), s[1].get<float>(), s[2].get<float>()};
                 } else {
                     return CommandResult::failure("`size` is one number or three, each 0.001 to 100000 m");
                 }
             }
             if (args.contains("yaw")) z.yaw_degrees = args["yaw"].get<float>();
             if (args.contains("who")) z.who = *world::trigger_who_from_string(args["who"].get<std::string>());
             if (args.contains("entities")) z.entities = args["entities"].get<std::vector<u64>>();
             if (z.who != world::TriggerWho::entities) z.entities.clear(); // (kept only while it watches them)
             if (args.contains("on_enter")) {
                 if (std::string error = read_actions(registry, args["on_enter"], z.on_enter); !error.empty()) {
                     return CommandResult::failure("on_enter: " + error);
                 }
             }
             if (args.contains("on_exit")) {
                 if (std::string error = read_actions(registry, args["on_exit"], z.on_exit); !error.empty()) {
                     return CommandResult::failure("on_exit: " + error);
                 }
             }
             if (args.contains("enabled")) z.enabled = args["enabled"].get<bool>();
             if (args.contains("once")) z.once = args["once"].get<bool>();
             if (args.contains("cooldown")) z.cooldown = args["cooldown"].get<float>();
             if (args.contains("each")) z.each = args["each"].get<bool>();
             if (z.who == world::TriggerWho::entities && z.entities.empty()) {
                 return CommandResult::failure("a zone that watches `entities` needs their ids in `entities`");
             }
             if (std::string problem = world::trigger_problem(z); !problem.empty()) return CommandResult::failure(std::move(problem));
             const world::TriggerZone made = z;
             if (to != state.scene.triggers) put(state, context, std::move(to));
             return CommandResult::success(zone_json(state, made));
         }});

    add(registry,
        {"remove_trigger",
         "Takes a trigger zone away (set_trigger) by `name`, or every zone with `all` true. Undoable. Returns "
         "get_triggers's report.",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"properties", {{"name", name_schema()}, {"all", {{"type", "boolean"}}}}}},
         false,
         [&state](const Json& args, CommandContext& context) {
             std::vector<world::TriggerZone> to;
             if (args.value("all", false)) {
                 if (args.contains("name")) return CommandResult::failure("give `name` or `all`, not both");
             } else {
                 if (!args.contains("name")) return CommandResult::failure("give the zone's `name` (or `all` true)");
                 const std::string name = args["name"].get<std::string>();
                 to = state.scene.triggers;
                 const auto at = std::find_if(to.begin(), to.end(), [&](const world::TriggerZone& z) { return z.name == name; });
                 if (at == to.end()) return CommandResult::failure("there is no zone '" + name + "'");
                 to.erase(at);
             }
             if (to != state.scene.triggers) put(state, context, std::move(to));
             return CommandResult::success(report(state));
         }});

    add(registry,
        {"get_triggers",
         "The trigger zones (set_trigger), in the order they were made: each one's shape, place, size, yaw, who it "
         "watches, its commands (`refused`: one from a file that would not run), enabled, once, cooldown; while "
         "playing, `playing` {inside: how many things are in it, enters and exits fired this play, enabled now "
         "(enable_trigger's)}. `name`: that zone only; else `limit` (default 100) from `offset`. With them `count`, "
         "`most` and, while play is possible, `playing` {runs, waiting, dropped, last: the last command a zone ran "
         "and whether it worked}.",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"properties",
               {{"name", name_schema()},
                {"limit", {{"type", "integer"}, {"minimum", 1}, {"maximum", world::k_max_triggers}}},
                {"offset", {{"type", "integer"}, {"minimum", 0}, {"maximum", world::k_max_triggers}}}}}},
         true,
         [&state](const Json& args, CommandContext&) {
             if (args.contains("name")) {
                 const std::string name = args["name"].get<std::string>();
                 if (std::none_of(state.scene.triggers.begin(), state.scene.triggers.end(),
                                  [&](const world::TriggerZone& z) { return z.name == name; })) {
                     return CommandResult::failure("there is no zone '" + name + "'");
                 }
             }
             return CommandResult::success(report(state, args));
         }});

    add(registry,
        {"enable_trigger",
         "Turns a trigger zone (set_trigger) on or off for this play only, as a game does (a key or another zone may "
         "run it: a lever that arms a trap): `name`, `enabled` (default true). Off, it watches nothing and what was in "
         "it is forgotten without exits; on again, what is inside goes in; off, what it had waiting does not "
         "run. The saved zone is left as it is (set_trigger `enabled` for that); play stopping forgets it. Fails when "
         "not playing. Returns {name, enabled}.",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"required", {"name"}},
              {"properties", {{"name", name_schema()}, {"enabled", {{"type", "boolean"}}}}}},
         false,
         [&state](const Json& args, CommandContext&) {
             if (state.triggers == nullptr) return CommandResult::failure("trigger zones are not available here");
             if (state.play == nullptr || !state.play->playing()) return CommandResult::failure("not playing (set_trigger `enabled` changes the saved zone)");
             const std::string name = args["name"].get<std::string>();
             if (!state.triggers->set_enabled(state.scene, name, args.value("enabled", true))) {
                 return CommandResult::failure("there is no zone '" + name + "'");
             }
             return CommandResult::success(Json{{"name", name}, {"enabled", args.value("enabled", true)}});
         }});
}

} // namespace giant::editor
