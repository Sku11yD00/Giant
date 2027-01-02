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
#include <filesystem>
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
        sounds.push_back({{"name", s.name}, {"path", s.path}, {"loaded", state.audio != nullptr && state.audio->loaded_from(s.name, s.path)}});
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

usize bytes_of(const std::string& name, const Json& v) {
    return name.size() + (v.is_string() ? v.get_ref<const std::string&>().size() : sizeof(double));
}

Json event_json(const GameLogic::Event& e) { return {{"number", e.number}, {"name", e.name}, {"value", e.value}}; }

} // namespace

std::string game_values_problem(const Json& values) {
    if (!values.is_object() || values.size() > GameLogic::k_most_values) return "not an object of at most 4096 values";
    usize bytes = 0;
    for (const auto& [name, v] : values.items()) {
        if (std::string bad = value_problem(name, v); !bad.empty()) return bad;
        bytes += bytes_of(name, v);
    }
    return bytes > GameLogic::k_most_bytes + GameLogic::k_most_values * GameLogic::k_long_value_bytes ? "too many bytes of values" : std::string();
}

namespace {

// `path` as the rules name one: from the working folder, with '/'.
std::string from_working(std::string path) {
    std::replace(path.begin(), path.end(), '\\', '/');
    while (path.size() > 1 && path.ends_with('/')) path.pop_back();
    if (path.empty()) return path;
    const std::filesystem::path p = path_from_utf8(path).lexically_normal();
    const auto text_of = [](const std::filesystem::path& one) {
        const std::u8string text = one.generic_u8string();
        return std::string(text.begin(), text.end());
    };
    if (!p.is_absolute()) return text_of(p);
    // (Compared as text alone: one on another machine is never looked at.)
    std::error_code error;
    for (const std::filesystem::path& here : {std::filesystem::current_path(error), std::filesystem::canonical(".", error)}) {
        const std::filesystem::path within = p.lexically_relative(here);
        if (!within.empty() && *within.begin() != "..") {
            return text_of(within);
        }
    }
    return path;
}

} // namespace

bool worlds_own_scripts(EditorState& state) {
    EditorState::ScriptsCompared& c = state.scripts_compared;
    if (c.loaded != state.scripts_loaded || c.named != state.scene.game_rules.scripts) {
        c = {state.scripts_loaded, state.scene.game_rules.scripts, false};
        c.same = from_working(c.loaded) == c.named;
        if (!c.same && !c.named.empty()) { // (the same file by another spelling)
            const std::string key = script_file_key(path_from_utf8(c.named));
            c.same = !key.empty() && key == script_file_key(path_from_utf8(c.loaded));
        }
    }
    return c.same;
}

bool worlds_scripts_leave(EditorState& state) {
    if (!state.scripts_by_world && !state.scripts_asked_by_world) return false;
    const u64 session = state.world != nullptr && state.world->active(state.scene_generation) ? state.world->session() : 0;
    // (Saved as another world: the scene and its scripts go on.)
    if (session == state.game_scripts_asked || (session != 0 && state.game_scripts_scene == state.scene_generation)) return false;
    if (state.scripts_asked_by_world) {
        state.scripts_asked_by_world = false;
        state.scripts_request.reset();
        state.scripts_to_load.clear();
    }
    if (!state.scripts_by_world) return false;
    state.scripts_by_world = false;
    state.scripts_unload_requested = true;
    return true;
}

void follow_game_rules(EditorState& state) {
    const GameRules& to = state.scene.game_rules;
    const u64 session = state.world != nullptr && state.world->active(state.scene_generation) ? state.world->session() : 0;
    const bool opened = session != state.game_scripts_asked;
    if (!(to == state.game_followed) || opened) {
        if (state.play != nullptr) {
            // (The usual height is the usual push, to the last digit: 5 metres a second.)
            const GameRules plain;
            const double push = to.jump_height == plain.jump_height ? static_cast<double>(PlayerSettings{}.jump_speed)
                                                                    : std::sqrt(2.0 * 9.81 * to.jump_height);
            state.play->set_rules(static_cast<float>(to.walk_speed), static_cast<float>(to.run_speed), static_cast<float>(push), to.climb);
        }
        if (state.audio != nullptr) {
            for (const GameRules::Sound& sound : to.sounds) {
                // (Opened anew: all of them, each read only if its file is another now.)
                if (!opened && std::find(state.game_followed.sounds.begin(), state.game_followed.sounds.end(), sound) != state.game_followed.sounds.end()) continue;
                if (const std::string error = state.audio->load_in_place(sound.name, sound.path); !error.empty())
                    log_warning("audio", "the world's sound " + sound.name + ": " + error);
            }
        }
        state.game_followed = to;
    }
    // Its scripts: once an opening of the world, when none are loaded (a game's own are named by its game.json).
    // They go with the world: those of the one before, and the question whether they may run, are not this one's.
    if (!opened) return;
    (void)worlds_scripts_leave(state);
    state.game_scripts_asked = session;
    const bool same_scene = state.game_scripts_scene == state.scene_generation;
    state.game_scripts_scene = state.scene_generation;
    if (same_scene && session != 0) return; // (saved as another world: the scene and its scripts go on)
    const bool none = (state.scripts_loaded.empty() || state.scripts_unload_requested) && state.scripts_to_load.empty() && !state.scripts_request;
    if (session == 0 || to.scripts.empty() || state.game_mode || !none) return;
    if (state.scripts_consent == ScriptsConsent::by_command) {
        // (Allowed to whoever gives the commands, not to whoever made the world.)
        log_info("script", "the world names its scripts: " + to.scripts + " (load_scripts loads them)");
        return;
    }
    const bool others = state.scripts_unload_requested;
    if (const CommandResult asked = request_scripts(state, to.scripts, true); asked.ok) state.scripts_asked_by_world = true;
    else log_warning("script", "the world's scripts were not loaded: " + asked.error);
    state.scripts_unload_requested = others; // (those of the world before go first, whether these load or not)
}

void register_game_rules_commands(ai::CommandRegistry& registry, EditorState& state) {
    const Json text = {{"type", "string"}, {"maxLength", 1024}};
    add(registry,
        {"set_game_rules",
         "The game this world is, kept with it: `name` and `version` it is exported under (package_game), its C# `scripts` (the .dll's path "
         "from the working folder; loaded, once the person allows it, while the world is open in the editor, and packed with the game), "
         "`include` (files and folders its scripts load by name, packed with the game), `sounds` (each `name` and `path` of a WAV file, loaded as "
         "load_sound would whenever the world opens, and packed), and how the player moves: `climb` (walls walked into; default true), "
         "`walk_speed` (4) and `run_speed` (8) in metres a second, and `jump_height` (1.3 m). Only what is given changes; null puts a default back. "
         "Every path is one in the working folder (an absolute one in it is taken as that). In force at once. Undoable. Returns get_game_rules.",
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
             after.scripts = from_working(std::move(after.scripts));
             for (std::string& path : after.include) path = from_working(std::move(path));
             for (GameRules::Sound& s : after.sounds) s.path = from_working(std::move(s.path));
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
         "null forgets it. Kept in every game save and put back by its load; a new game begins with none. At most 4096, and 16 MB in all. Not undoable. "
         "Returns how many there are (`count`).",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"required", {"values"}},
              {"properties", {{"values", {{"type", "object"}}}, {"clear", {{"type", "boolean"}, {"description", "Forget them all first."}}}}}},
         false,
         [&state](const Json& args, CommandContext&) {
             const Json& given = args["values"];
             Json& values = state.logic.values;
             const bool clear = args.value("clear", false);
             // (Checked first, then set in place: a script sets a few of many each frame.)
             usize count = clear ? 0 : values.size(), bytes = 0;
             bool long_text = false;
             for (const auto& [name, v] : given.items()) {
                 const bool there = !clear && values.contains(name);
                 if (v.is_null()) {
                     if (there) --count;
                     continue;
                 }
                 if (std::string bad = value_problem(name, v); !bad.empty()) return CommandResult::failure(bad);
                 if (!there) ++count;
                 const usize b = bytes_of(name, v);
                 long_text = long_text || b > GameLogic::k_long_value_bytes;
                 bytes += b;
             }
             // (All of them are added up only for a long text: 4096 short ones are never many bytes.)
             if (long_text && !clear)
                 for (auto it = values.begin(); it != values.end(); ++it)
                     if (!given.contains(it.key())) bytes += bytes_of(it.key(), *it);
             if (count > GameLogic::k_most_values) return CommandResult::failure("at most 4096 values");
             if (bytes > GameLogic::k_most_bytes) return CommandResult::failure("at most 16 MB of names and texts in all");
             if (clear) values = Json::object();
             for (const auto& [name, v] : given.items()) {
                 if (v.is_null()) values.erase(name);
                 else values[name] = v;
             }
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
