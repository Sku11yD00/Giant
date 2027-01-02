// bind_key, unbind_key, press_key, get_key_binds: keys that run commands while playing
// (key_binds.h; kept with the scene as world::KeyBind).
#include "editor_commands.h"
#include "key_binds.h"
#include "play_state.h"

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
    GIANT_ASSERT(added, "a key bind command is registered twice");
}

Json key_schema() { return {{"type", "string"}, {"minLength", 1}, {"maxLength", 16}}; }

Json binds_json(const EditorState& state) {
    Json binds = Json::array();
    for (const world::KeyBind& b : state.scene.key_binds) {
        Json args = Json::parse(b.args, nullptr, false);
        Json one{{"key", b.key}, {"command", b.command}, {"args", args.is_object() ? std::move(args) : Json::object()}};
        if (!b.label.empty()) one["label"] = b.label;
        // (One a file had that bind_key would not have made: it does not run.)
        if (std::string refusal = key_bind_refusal(b); !refusal.empty()) one["refused"] = std::move(refusal);
        binds.push_back(std::move(one));
    }
    Json may = Json::array();
    for (const std::string_view name : key_commands()) may.push_back(std::string(name));
    Json out{{"binds", std::move(binds)}, {"most", world::k_max_key_binds}, {"commands", std::move(may)}};
    if (state.key_binds != nullptr) {
        out["presses"] = state.key_binds->presses();
        if (const auto& last = state.key_binds->last()) {
            Json l{{"key", last->key}, {"command", last->command}, {"ok", last->ok}};
            if (!last->ok) l["error"] = last->error;
            out["last"] = std::move(l);
        }
    }
    return out;
}

// Puts the scene's binds to `to`, undoably.
void put(EditorState& state, CommandContext& context, std::vector<world::KeyBind> to) {
    std::vector<world::KeyBind> before = state.scene.key_binds;
    state.scene.key_binds = to;
    context.record(whole_change(
        state, "key binds", [&state, before = std::move(before)] { state.scene.key_binds = before; },
        [&state, to = std::move(to)] { state.scene.key_binds = to; }));
}

} // namespace

void register_key_bind_commands(ai::CommandRegistry& registry, EditorState& state) {
    add(registry,
        {"bind_key",
         "Makes a key run a command while the world is played (play, or a packaged game): how a game gives "
         "its player something to press. `key` is the key by name: a letter (`g`), a digit (`1`), `f1` to "
         "`f12`, `tab`, `enter`, `backspace`, `insert`, `delete`, `home`, `end`, `page_up`, `page_down`, "
         "`left`, `right`, `up`, `down`, `comma`, `period`, `slash`, `semicolon`, `apostrophe`, `minus`, "
         "`equals`, `left_bracket`, `right_bracket`, `backslash`, `grave`. Not the player's own (w a s d, "
         "space, c, shift, escape) and not a modifier. `command` is one of what a game does as it is played: "
         "grow, stop_growth, growth_pulse, order, ride, dismount, follow, stop_following, offer_hand, pick_up, put_down, "
         "withdraw_hand, speak, play_sound, stop_sounds, walk_to, stop_walker, play_animation, blend_animations, "
         "set_morphs, set_footfalls, set_limbs, ragdoll_entity, get_up, stop_ragdoll, impact, swing, kick, "
         "explode, plant_explosive, detonate, chop_tree, fire, dent_ground, "
         "spawn_effect, push_cloth, push_ropes, push_swing, make_noise, carry_player, show_toast, ui_set_values, ui_fade, "
         "save_game, load_game, open_menu, set_player_view, play_cutscene, stop_cutscene (`skip` true: a skip key), play_sound_emitter, use_camera_rig, shake_camera, enable_trigger, set_photo_mode, rumble_gamepad, enable_use, set_checkpoint, respawn (get_key_binds `commands`; never one that writes files where it is "
         "told, swaps or edits the scene, ends the program or talks to Claude: a world's file is data from "
         "anywhere, and a bind in one that bind_key would refuse does not run: get_key_binds `refused`). "
         "`args` are its arguments, without `wait`, `force` or `resolve` (checked now against what the command takes; what they name, an entity "
         "say, is looked for when the key is pressed). A key has one bind: binding it again replaces it. The "
         "command runs once a press (not while held; shift may be down, ctrl, alt or super not), not while a "
         "menu is open or a text field has the keys, in the frame of the press (what it costs is that "
         "frame's), and as a game's own logic does: nothing goes on the undo history, and what it returns is "
         "dropped. A press whose command fails is logged and shown by get_key_binds `last`. `label` says what it "
         "does in the player's words (\"she grows\", at most 80 bytes on one line): the pause menu's Controls page "
         "lists the binds that have one, by key, beside the player's own keys (a label may hold a key of the "
         "game's languages, \"{#bind.grow}\", said in the player's language). At most 64 binds, "
         "args of at most 2048 bytes. Saved with the scene or world. Undoable. Returns get_key_binds's report.",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"required", {"key", "command"}},
              {"properties",
               {{"key", key_schema()},
                {"command", {{"type", "string"}, {"minLength", 1}, {"maxLength", 64}}},
                {"args", {{"type", "object"}}},
                {"label", {{"type", "string"}, {"maxLength", world::k_max_key_bind_label}}}}}},
         false,
         [&state, &registry](const Json& args, CommandContext& context) {
             world::KeyBind bind;
             bind.key = args["key"].get<std::string>();
             bind.command = args["command"].get<std::string>();
             const Json bound_args = args.contains("args") ? args["args"] : Json::object();
             bind.args = bound_args.dump();
             bind.label = args.value("label", std::string());
             const ai::CommandDesc* command = registry.find(bind.command);
             if (command == nullptr) return CommandResult::failure("there is no command '" + bind.command + "'");
             if (std::string refusal = key_bind_refusal(bind); !refusal.empty()) return CommandResult::failure(std::move(refusal));
             if (std::string error = ai::validate_args(command->input_schema, bound_args); !error.empty()) {
                 return CommandResult::failure(bind.command + " does not take these args: " + error);
             }
             if (std::string problem = world::key_bind_problem(bind); !problem.empty()) return CommandResult::failure(std::move(problem));
             std::vector<world::KeyBind> to = state.scene.key_binds;
             const auto by_key = [](const world::KeyBind& a, const world::KeyBind& b) { return a.key < b.key; };
             const auto at = std::find_if(to.begin(), to.end(), [&](const world::KeyBind& b) { return b.key == bind.key; });
             if (at != to.end()) {
                 if (*at == bind) return CommandResult::success(binds_json(state)); // (as it is: nothing to undo)
                 *at = std::move(bind);
             } else {
                 if (to.size() >= world::k_max_key_binds) {
                     return CommandResult::failure("there are " + std::to_string(world::k_max_key_binds) + " binds already (the most): unbind one");
                 }
                 to.push_back(std::move(bind));
             }
             std::sort(to.begin(), to.end(), by_key);
             put(state, context, std::move(to));
             return CommandResult::success(binds_json(state));
         }});

    add(registry,
        {"unbind_key",
         "Takes a key's bind away (bind_key), or every bind with `all` true. Undoable. Returns get_key_binds's report.",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"properties", {{"key", key_schema()}, {"all", {{"type", "boolean"}}}}}},
         false,
         [&state](const Json& args, CommandContext& context) {
             const bool all = args.value("all", false);
             if (all == args.contains("key")) return CommandResult::failure("give a key, or all true");
             std::vector<world::KeyBind> to;
             if (!all) {
                 const std::string key = args["key"].get<std::string>();
                 to = state.scene.key_binds;
                 const auto at = std::find_if(to.begin(), to.end(), [&](const world::KeyBind& b) { return b.key == key; });
                 if (at == to.end()) return CommandResult::failure("'" + key + "' is not bound");
                 to.erase(at);
             }
             if (to != state.scene.key_binds) put(state, context, std::move(to));
             return CommandResult::success(binds_json(state));
         }});

    add(registry,
        {"press_key",
         "Presses a bound `key` as the player would, while playing: its command runs with the next frame's "
         "keys, held to what a real press is (not under a menu; dropped if play stops first), so read "
         "get_key_binds `presses` and `last` a frame later. `key` is the key pressed, as the player's keys are now "
         "(set_player_keys may have moved a bind to another key; a move's key runs no bind, nor does use's while a use point is shown). Fails when not playing, "
         "when the key runs no bind, or when 16 presses wait already. View state. Returns `waiting`, how many presses wait.",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"required", {"key"}},
              {"properties", {{"key", key_schema()}}}},
         false,
         [&state](const Json& args, CommandContext&) {
             if (state.key_binds == nullptr) return CommandResult::failure("keys are not available here");
             if (state.play == nullptr || !state.play->playing()) return CommandResult::failure("not playing (play first): a bound key runs its command only in play");
             const std::string name = args["key"].get<std::string>();
             const std::optional<platform::Key> key = key_from_name(name);
             // (The key as the player presses it now: set_player_keys may have moved binds, and a move's key runs none.)
             if (!key || state.key_binds->keys.bind_of(*key, state.scene.key_binds) == nullptr)
                 return CommandResult::failure("'" + name + "' runs no bind (as the player's keys are now: get_menu `moved_keys`)");
             if (!state.key_binds->press(*key)) return CommandResult::failure("too many presses wait already");
             return CommandResult::success({{"waiting", state.key_binds->waiting()}});
         }});

    add(registry,
        {"get_key_binds",
         "The keys that run commands while playing (bind_key): `binds` (each `key`, `command`, `args`, `label` "
         "when it has one, and `refused` with why for one a file had that does not run), by key; `commands`, what a key may run; `most` (how many there may be); `presses`, how many bound keys were pressed since the program "
         "began; and `last`, what the last one did (`key`, `command`, `ok`, and `error` when it failed).",
         Json{{"type", "object"}, {"additionalProperties", false}},
         true,
         [&state](const Json&, CommandContext&) { return CommandResult::success(binds_json(state)); }});
}

} // namespace giant::editor
