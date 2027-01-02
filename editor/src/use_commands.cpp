// set_use, remove_use, get_uses, enable_use, use: spots the player can use
// while playing ("[E] open the gate"; use_state.h; kept with the scene as
// world::UsePoint).
#include "editor_commands.h"
#include "key_binds.h"
#include "play_state.h"
#include "trigger_state.h"
#include "use_state.h"

#include "giant/core/assert.h"

#include <algorithm>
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
    GIANT_ASSERT(added, "a use command is registered twice");
}

Json name_schema() { return {{"type", "string"}, {"minLength", 1}, {"maxLength", world::k_max_name_bytes}}; }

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

Json point_json(const EditorState& state, const world::UsePoint& u) {
    Json one{{"name", u.name},
             {"position", Json::array({u.position.x, u.position.y, u.position.z})},
             {"entity", u.entity},
             {"reach", u.reach},
             {"label", u.label},
             {"actions", actions_json(u.actions)},
             {"enabled", u.enabled},
             {"once", u.once},
             {"cooldown", u.cooldown},
             {"look", u.look},
             {"through_walls", u.through_walls}};
    if (u.entity != 0 && state.scene.find(u.entity) == nullptr) one["entity_missing"] = true;
    if (state.uses != nullptr && state.play != nullptr && state.play->playing()) {
        Json playing{{"enabled", state.uses->enabled(u)}, {"shown", state.uses->shown() == u.name}, {"used", 0}};
        if (const UseState::Point* now = state.uses->point(u.name)) playing["used"] = now->used;
        one["playing"] = std::move(playing);
    }
    return one;
}

Json report(const EditorState& state, const Json& args = Json::object()) {
    const usize limit = args.value("limit", usize{100});
    const usize offset = args.value("offset", usize{0});
    const std::string only = args.value("name", std::string());
    Json points = Json::array();
    usize shown = 0;
    for (usize i = 0; i < state.scene.uses.size(); ++i) {
        const world::UsePoint& u = state.scene.uses[i];
        if (!only.empty()) {
            if (u.name == only) points.push_back(point_json(state, u));
            continue;
        }
        if (i < offset || shown >= limit) continue;
        points.push_back(point_json(state, u));
        ++shown;
    }
    Json out{{"points", std::move(points)}, {"count", state.scene.uses.size()}, {"most", world::k_max_uses}};
    if (state.uses != nullptr && state.play != nullptr && state.play->playing()) {
        Json playing{{"shown", state.uses->shown()}, {"label", state.uses->shown_label()}, {"runs", state.uses->runs()},
                     {"sight_checks", state.uses->sight_checks()}};
        if (const auto& last = state.uses->last()) {
            Json l{{"point", last->point}, {"command", last->command}, {"ok", last->ok}};
            if (!last->ok) l["error"] = last->error;
            playing["last"] = std::move(l);
        }
        out["playing"] = std::move(playing);
    }
    return out;
}

void put(EditorState& state, CommandContext& context, std::vector<world::UsePoint> to) {
    std::vector<world::UsePoint> before = state.scene.uses;
    state.scene.uses = to;
    context.record(whole_change(
        state, "use points", [&state, before = std::move(before)] { state.scene.uses = before; },
        [&state, to = std::move(to)] { state.scene.uses = to; }));
}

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
        // (Checked with an id where "$other" stands: the point's entity, known when it runs.)
        if (std::string error = ai::validate_args(command->input_schema, trigger_args_with_other(args, 1)); !error.empty()) {
            return a.command + " does not take these args: " + error;
        }
        out.push_back(std::move(a));
    }
    return {};
}

} // namespace

void register_use_commands(ai::CommandRegistry& registry, EditorState& state) {
    add(registry,
        {"set_use",
         "Makes or changes a use point (s&box's use, Godot's interaction area): a spot the player can use while the "
         "world is played (play, or a packaged game). Within `reach` metres of the player's eyes (0.1 to 1000, default "
         "2; a giant's lever wants more) and looked at (within 25 degrees of the middle of the view, or within 0.6 m "
         "of the line of sight), the game shows `label` beside the player's use key (\"[E] open the gate\"; E and a "
         "gamepad's X as the game makes them, the player's own on the Controls page); the key pressed runs `actions`: "
         "at most 8 commands, {command, args}, each one a trigger zone may run (bind_key's list but load_game: "
         "play_animation, show_toast, play_cutscene, enable_trigger, enable_use, save_game, ...; never `wait`, `force` "
         "or `resolve`), as a game's own logic (nothing on the undo history). `name` names it (a new name makes one, "
         "which needs `position`); only the fields given change. `position` [x, y, z] metres; with `entity` (an id; 0 "
         "takes it off) the position is in that entity's own space and the point goes with it where it is drawn (a "
         "handle on a door, a lever on a cart, a giant's hand), and an arg whose value is the text \"$other\" is given "
         "that entity's id. `label` at most 80 bytes on one line, with keys of the game's languages (`{#use.gate}`) "
         "said in the player's; empty shows the key alone. `look` false: usable without looking at it (nearest "
         "first, after any point looked at). `through_walls` false (default): not while something solid other than "
         "its own entity stands between the eyes and it. `once` true: used once a play; `cooldown` seconds (0 to "
         "3600) before it may be used again; `enabled` false: not there. One point is shown at a time: the one "
         "nearest the middle of the view. At most 1024. Saved with the scene or world. Undoable. Returns the point "
         "as get_uses shows it.",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"required", {"name"}},
              {"properties",
               {{"name", name_schema()},
                {"position", {{"type", "array"}, {"minItems", 3}, {"maxItems", 3}, {"items", {{"type", "number"}, {"minimum", -1e8}, {"maximum", 1e8}}}}},
                {"entity", {{"type", "integer"}, {"minimum", 0}}},
                {"reach", {{"type", "number"}, {"minimum", 0.1}, {"maximum", 1000}}},
                {"label", {{"type", "string"}, {"maxLength", world::k_max_use_label}}},
                {"actions",
                 {{"type", "array"},
                  {"maxItems", world::k_max_trigger_actions},
                  {"items",
                   {{"type", "object"},
                    {"additionalProperties", false},
                    {"required", {"command"}},
                    {"properties", {{"command", {{"type", "string"}, {"minLength", 1}, {"maxLength", 64}}}, {"args", {{"type", "object"}}}}}}}}},
                {"enabled", {{"type", "boolean"}}},
                {"once", {{"type", "boolean"}}},
                {"cooldown", {{"type", "number"}, {"minimum", 0}, {"maximum", 3600}}},
                {"look", {{"type", "boolean"}}},
                {"through_walls", {{"type", "boolean"}}}}}},
         false,
         [&state, &registry](const Json& args, CommandContext& context) {
             const std::string name = args["name"].get<std::string>();
             std::vector<world::UsePoint> to = state.scene.uses;
             auto at = std::find_if(to.begin(), to.end(), [&](const world::UsePoint& u) { return u.name == name; });
             if (at == to.end()) {
                 if (!args.contains("position")) return CommandResult::failure("a new use point needs a `position`");
                 if (to.size() >= world::k_max_uses) {
                     return CommandResult::failure("there are " + std::to_string(world::k_max_uses) + " use points already (the most): remove one");
                 }
                 to.push_back({});
                 at = to.end() - 1;
                 at->name = name;
             }
             world::UsePoint& u = *at;
             if (args.contains("position")) {
                 const Json& p = args["position"];
                 u.position = {p[0].get<double>(), p[1].get<double>(), p[2].get<double>()};
             }
             if (args.contains("entity")) {
                 u.entity = args["entity"].get<u64>();
                 if (u.entity != 0 && state.scene.find(u.entity) == nullptr) {
                     return CommandResult::failure("there is no entity " + std::to_string(u.entity));
                 }
             }
             if (args.contains("reach")) u.reach = args["reach"].get<float>();
             if (args.contains("label")) u.label = args["label"].get<std::string>();
             if (args.contains("actions")) {
                 if (std::string error = read_actions(registry, args["actions"], u.actions); !error.empty()) {
                     return CommandResult::failure("actions: " + error);
                 }
             }
             if (args.contains("enabled")) u.enabled = args["enabled"].get<bool>();
             if (args.contains("once")) u.once = args["once"].get<bool>();
             if (args.contains("cooldown")) u.cooldown = args["cooldown"].get<float>();
             if (args.contains("look")) u.look = args["look"].get<bool>();
             if (args.contains("through_walls")) u.through_walls = args["through_walls"].get<bool>();
             if (std::string problem = world::use_problem(u); !problem.empty()) return CommandResult::failure(std::move(problem));
             const world::UsePoint made = u;
             if (to != state.scene.uses) put(state, context, std::move(to));
             return CommandResult::success(point_json(state, made));
         }});

    add(registry,
        {"remove_use",
         "Takes a use point away (set_use) by `name`, or every one with `all` true. Undoable. Returns get_uses's report.",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"properties", {{"name", name_schema()}, {"all", {{"type", "boolean"}}}}}},
         false,
         [&state](const Json& args, CommandContext& context) {
             std::vector<world::UsePoint> to;
             if (args.value("all", false)) {
                 if (args.contains("name")) return CommandResult::failure("give `name` or `all`, not both");
             } else {
                 if (!args.contains("name")) return CommandResult::failure("give the use point's `name` (or `all` true)");
                 const std::string name = args["name"].get<std::string>();
                 to = state.scene.uses;
                 const auto at = std::find_if(to.begin(), to.end(), [&](const world::UsePoint& u) { return u.name == name; });
                 if (at == to.end()) return CommandResult::failure("there is no use point '" + name + "'");
                 to.erase(at);
             }
             if (to != state.scene.uses) put(state, context, std::move(to));
             return CommandResult::success(report(state));
         }});

    add(registry,
        {"get_uses",
         "The use points (set_use), in the order they were made: each one's place, entity (`entity_missing`: not in "
         "the scene now, so not usable), reach, label, actions (`refused`: one from a file that would not run), "
         "enabled, once, cooldown, look, through_walls; while playing, `playing` {enabled now (enable_use's), shown, "
         "used: times this play}. `name`: that point only; else `limit` (default 100) from `offset`. With them "
         "`count`, `most` and, while playing, `playing` {shown: the point the player could use now (\"\": none), its "
         "label, runs, sight_checks: rays the last frame cast, last: the last action run and whether it worked}.",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"properties",
               {{"name", name_schema()},
                {"limit", {{"type", "integer"}, {"minimum", 1}, {"maximum", world::k_max_uses}}},
                {"offset", {{"type", "integer"}, {"minimum", 0}, {"maximum", world::k_max_uses}}}}}},
         true,
         [&state](const Json& args, CommandContext&) {
             if (args.contains("name")) {
                 const std::string name = args["name"].get<std::string>();
                 if (std::none_of(state.scene.uses.begin(), state.scene.uses.end(), [&](const world::UsePoint& u) { return u.name == name; })) {
                     return CommandResult::failure("there is no use point '" + name + "'");
                 }
             }
             return CommandResult::success(report(state, args));
         }});

    add(registry,
        {"enable_use",
         "Turns a use point (set_use) on or off for this play only, as a game does (a key, a trigger zone or another "
         "use point may run it: a lever that unlocks a door): `name`, `enabled` (default true). The saved point is "
         "left as it is (set_use `enabled` for that); play stopping forgets it. Fails when not playing. Returns "
         "{name, enabled}.",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"required", {"name"}},
              {"properties", {{"name", name_schema()}, {"enabled", {{"type", "boolean"}}}}}},
         false,
         [&state](const Json& args, CommandContext&) {
             if (state.uses == nullptr) return CommandResult::failure("use points are not available here");
             if (state.play == nullptr || !state.play->playing()) return CommandResult::failure("not playing (set_use `enabled` changes the saved point)");
             const std::string name = args["name"].get<std::string>();
             if (!state.uses->set_enabled(state.scene, name, args.value("enabled", true))) {
                 return CommandResult::failure("there is no use point '" + name + "'");
             }
             return CommandResult::success(Json{{"name", name}, {"enabled", args.value("enabled", true)}});
         }});

    add(registry,
        {"use",
         "Uses the point the game shows now (get_uses `playing.shown`), as the player's use key does: its actions "
         "run in the next frame (get_uses `playing.last` says how the last went). Fails when not playing or when no "
         "point is shown (out of reach, not looked at, behind something, used up or cooling down). Returns {used: "
         "the point's name}.",
         Json{{"type", "object"}, {"additionalProperties", false}, {"properties", Json::object()}},
         false,
         [&state](const Json&, CommandContext&) {
             if (state.uses == nullptr) return CommandResult::failure("use points are not available here");
             if (state.play == nullptr || !state.play->playing()) return CommandResult::failure("not playing");
             if (state.uses->shown().empty()) return CommandResult::failure("no use point is shown (get_uses `playing.shown`)");
             state.uses->ask();
             return CommandResult::success(Json{{"used", state.uses->shown()}});
         }});
}

} // namespace giant::editor
