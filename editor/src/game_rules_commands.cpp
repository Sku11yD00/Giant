// The game a world is (world::GameRules): set_game_rules, get_game_rules; its values and what happens in it
// (game_logic.h): set_game_values, get_game_values, emit_event, get_game_events.
#include "audio_state.h"
#include "editor_commands.h"
#include "play_state.h"
#include "world_streaming.h"

#include "giant/core/assert.h"
#include "giant/core/log.h"
#include "giant/core/text.h"

#include <algorithm>
#include <cmath>
#include <string>
#include <utility>

namespace giant::editor {

using ai::CommandContext;
using ai::CommandResult;
using ai::Json;
using world::GameRules;

namespace {

void add(ai::CommandRegistry& registry, ai::CommandDesc desc) {
    const bool added = registry.add(std::move(desc));
    GIANT_ASSERT(added, "game rules command could not be registered");
}

Json rules_json(const EditorState& state) {
    const GameRules& g = state.scene.game_rules;
    Json sounds = Json::array();
    for (const GameRules::Sound& s : g.sounds)
        sounds.push_back({{"name", s.name}, {"path", s.path}, {"loaded", state.audio != nullptr && state.audio->find(s.name).has_value()}});
    return {{"name", g.name},
            {"version", g.version},
            {"scripts", g.scripts},
            {"include", g.include},
            {"sounds", std::move(sounds)},
            {"climb", g.climb},
            {"walk_speed", g.walk_speed},
            {"run_speed", g.run_speed},
            {"jump_height", g.jump_height}};
}

std::string value_problem(const std::string& name, const Json& v) {
    if (name.empty() || name.size() > GameLogic::k_most_name_bytes) return "a value's name is 1 to 128 bytes";
    if (!v.is_number() && !v.is_string() && !v.is_boolean()) return "\"" + name + "\" is a number, text or true/false";
    if (v.is_number_float() && !std::isfinite(v.get<double>())) return "\"" + name + "\" is not a finite number";
    if (v.is_string() && v.get_ref<const std::string&>().size() > GameLogic::k_most_value_bytes) return "\"" + name + "\" is at most 65536 bytes";
    return {};
}

Json event_json(const GameLogic::Event& e) { return {{"number", e.number}, {"name", e.name}, {"value", e.value}}; }

} // namespace

std::string game_values_problem(const Json& values) {
    if (!values.is_object() || values.size() > GameLogic::k_most_values) return "not an object of at most 4096 values";
    for (const auto& [name, v] : values.items()) {
        if (std::string bad = value_problem(name, v); !bad.empty()) return bad;
    }
    return {};
}

void follow_game_rules(EditorState& state) {
    const GameRules& to = state.scene.game_rules;
    if (!(to == state.game_followed)) {
        if (state.play != nullptr) {
            // (The usual height is the usual push, to the last digit: 5 metres a second.)
            const GameRules plain;
            const double push = to.jump_height == plain.jump_height ? static_cast<double>(PlayerSettings{}.jump_speed)
                                                                    : std::sqrt(2.0 * 9.81 * to.jump_height);
            state.play->set_rules(static_cast<float>(to.walk_speed), static_cast<float>(to.run_speed), static_cast<float>(push), to.climb);
        }
        if (state.audio != nullptr) {
            for (const GameRules::Sound& sound : to.sounds) {
                if (std::find(state.game_followed.sounds.begin(), state.game_followed.sounds.end(), sound) != state.game_followed.sounds.end()) continue;
                if (const std::string error = state.audio->load(sound.name, sound.path); !error.empty())
                    log_warning("audio", "the world's sound " + sound.name + ": " + error);
            }
        }
        state.game_followed = to;
    }
    // Its scripts: once an opening of the world, when none are loaded (a game's own are named by its game.json).
    const u64 session = state.world != nullptr && state.world->active(state.scene_generation) ? state.world->session() : 0;
    if (session == 0 || session == state.game_scripts_asked) return;
    state.game_scripts_asked = session;
    if (to.scripts.empty() || state.game_mode || !state.scripts_loaded.empty() || !state.scripts_to_load.empty() || state.scripts_request) return;
    if (const CommandResult asked = request_scripts(state, to.scripts, false); !asked.ok)
        log_warning("script", "the world's scripts were not loaded: " + asked.error);
}

void register_game_rules_commands(ai::CommandRegistry& registry, EditorState& state) {
    const Json text = {{"type", "string"}, {"maxLength", 1024}};
    add(registry,
        {"set_game_rules",
         "The game this world is, kept with it: `name` and `version` it is exported under (package_game), its C# `scripts` (the .dll's path "
         "from the working folder; loaded, once the person allows it, whenever the world is opened in the editor, and packed with the game), "
         "`include` (files and folders its scripts load by name, packed with the game), `sounds` (each `name` and `path` of a WAV file, loaded as "
         "load_sound would whenever the world opens, and packed), and how the player moves: `climb` (walls walked into; default true), "
         "`walk_speed` (4) and `run_speed` (8) in metres a second, and `jump_height` (1.3 m). Only what is given changes; null puts a default back. "
         "In force at once. Undoable. Returns get_game_rules.",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"properties",
               {{"name", {{"type", {"string", "null"}}, {"maxLength", 64}}},
                {"version", {{"type", {"string", "null"}}, {"maxLength", 32}}},
                {"scripts", {{"type", {"string", "null"}}, {"maxLength", 1024}}},
                {"include", {{"type", {"array", "null"}}, {"maxItems", world::k_max_game_includes}, {"items", text}}},
                {"sounds",
                 {{"type", {"array", "null"}},
                  {"maxItems", world::k_max_game_sounds},
                  {"items",
                   {{"type", "object"},
                    {"additionalProperties", false},
                    {"required", {"name", "path"}},
                    {"properties", {{"name", {{"type", "string"}, {"minLength", 1}, {"maxLength", 64}}}, {"path", text}}}}}}},
                {"climb", {{"type", {"boolean", "null"}}}},
                {"walk_speed", {{"type", {"number", "null"}}, {"minimum", 0}, {"maximum", world::k_max_player_speed}}},
                {"run_speed", {{"type", {"number", "null"}}, {"minimum", 0}, {"maximum", world::k_max_player_speed}}},
                {"jump_height", {{"type", {"number", "null"}}, {"minimum", 0}, {"maximum", world::k_max_jump_height}}}}}},
         false,
         [&state](const Json& args, CommandContext& context) {
             const GameRules before = state.scene.game_rules, plain;
             GameRules after = before;
             const auto take = [&args]<typename T>(const char* key, T& to, const T& usual) {
                 if (const auto it = args.find(key); it != args.end()) to = it->is_null() ? usual : it->template get<T>();
             };
             take("name", after.name, plain.name);
             take("version", after.version, plain.version);
             take("scripts", after.scripts, plain.scripts);
             take("include", after.include, plain.include);
             take("climb", after.climb, plain.climb);
             take("walk_speed", after.walk_speed, plain.walk_speed);
             take("run_speed", after.run_speed, plain.run_speed);
             take("jump_height", after.jump_height, plain.jump_height);
             if (const auto it = args.find("sounds"); it != args.end()) {
                 after.sounds.clear();
                 if (!it->is_null())
                     for (const Json& s : *it) after.sounds.push_back({s["name"].get<std::string>(), s["path"].get<std::string>()});
             }
             if (const auto problem = world::game_rules_problem(after)) return CommandResult::failure(*problem);
             const auto put = [&state](const GameRules& to) {
                 state.scene.game_rules = to;
                 follow_game_rules(state);
             };
             put(after);
             if (!(after == before))
                 context.record(whole_change(state, "game rules", [put, before] { put(before); }, [put, after] { put(after); }));
             return CommandResult::success(rules_json(state));
         }});
    add(registry,
        {"get_game_rules",
         "The game this world is (set_game_rules): `name`, `version`, `scripts`, `include`, `sounds` (each with `loaded`), and how its player "
         "moves: `climb`, `walk_speed`, `run_speed`, `jump_height`.",
         Json{{"type", "object"}, {"additionalProperties", false}, {"properties", Json::object()}}, true,
         [&state](const Json&, CommandContext&) { return CommandResult::success(rules_json(state)); }});

    add(registry,
        {"set_game_values",
         "Sets what the game remembers: `values` an object of name (1 to 128 bytes) to a number, a text (at most 65536 bytes) or true/false; "
         "null forgets it. Kept in every game save and put back by its load; a new game begins with none. At most 4096. Not undoable. "
         "Returns how many there are (`count`).",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"required", {"values"}},
              {"properties", {{"values", {{"type", "object"}}}, {"clear", {{"type", "boolean"}, {"description", "Forget them all first."}}}}}},
         false,
         [&state](const Json& args, CommandContext&) {
             Json after = args.value("clear", false) ? Json::object() : state.logic.values;
             for (const auto& [name, v] : args["values"].items()) {
                 if (v.is_null()) {
                     after.erase(name);
                     continue;
                 }
                 if (std::string bad = value_problem(name, v); !bad.empty()) return CommandResult::failure(bad);
                 after[name] = v;
             }
             if (after.size() > GameLogic::k_most_values) return CommandResult::failure("at most 4096 values");
             state.logic.values = std::move(after);
             return CommandResult::success({{"count", state.logic.values.size()}});
         }});
    add(registry,
        {"get_game_values",
         "What the game remembers (set_game_values): `values`, all of them or those in `names` (one not set is left out).",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"properties", {{"names", {{"type", "array"}, {"maxItems", 4096}, {"items", {{"type", "string"}, {"maxLength", 128}}}}}}}},
         true,
         [&state](const Json& args, CommandContext&) {
             if (!args.contains("names")) return CommandResult::success({{"values", state.logic.values}});
             Json out = Json::object();
             for (const Json& name : args["names"]) {
                 if (const auto it = state.logic.values.find(name.get<std::string>()); it != state.logic.values.end()) out[it.key()] = *it;
             }
             return CommandResult::success({{"values", std::move(out)}});
         }});
    add(registry,
        {"emit_event",
         "Tells the C# scripts that something happened (Script.OnEvent, before their next update): `name` (1 to 64 of letters, digits, '.', '-' and '_'; "
         "not beginning with game., zone., use. or ui., which are the engine's own) and a `value`, any text. For a key (bind_key), a trigger "
         "zone, a use point, a cutscene or another script to call a script. The engine tells them by itself: game.started, game.loaded (the slot), game.saved "
         "(the slot), game.stopped, zone.entered and zone.left (the zone's name), use.used (the point's) and ui.pressed (\"screen/button\"). Returns its `number`.",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"required", {"name"}},
              {"properties",
               {{"name", {{"type", "string"}, {"minLength", 1}, {"maxLength", 64}}}, {"value", {{"type", "string"}, {"maxLength", 4096}}}}}},
         false,
         [&state](const Json& args, CommandContext&) {
             const std::string name = args["name"].get<std::string>();
             if (!std::all_of(name.begin(), name.end(), [](char c) {
                     return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '.' || c == '-' || c == '_';
                 }))
                 return CommandResult::failure("an event's name is letters, digits, '.', '-' and '_'");
             for (const char* own : {"game.", "zone.", "use.", "ui."})
                 if (name.starts_with(own)) return CommandResult::failure(std::string("names beginning with ") + own + " are the engine's own events");
             if (state.logic.waiting.size() >= GameLogic::k_most_waiting) return CommandResult::failure("too many events in one frame");
             state.logic.happened(name, args.value("value", std::string()));
             return CommandResult::success({{"number", state.logic.events}});
         }});
    add(registry,
        {"get_game_events",
         "What last happened in the game (emit_event, and the engine's own): `events`, the last 64, oldest first (`number`, `name`, `value`), those "
         "after `after` if given; `count` since the program began; `dropped`, not told to the scripts (over 1024 in one frame).",
         Json{{"type", "object"}, {"additionalProperties", false}, {"properties", {{"after", {{"type", "integer"}, {"minimum", 0}}}}}}, true,
         [&state](const Json& args, CommandContext&) {
             const u64 after = args.value("after", u64{0});
             Json list = Json::array();
             for (const GameLogic::Event& e : state.logic.recent)
                 if (e.number > after) list.push_back(event_json(e));
             return CommandResult::success({{"events", std::move(list)}, {"count", state.logic.events}, {"dropped", state.logic.dropped}});
         }});
}

} // namespace giant::editor
