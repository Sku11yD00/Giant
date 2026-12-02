// bind_key, unbind_key, get_key_binds: keys that run commands while playing
// (key_binds.h; kept with the scene as world::KeyBind).
#include "editor_commands.h"
#include "key_binds.h"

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
        binds.push_back({{"key", b.key}, {"command", b.command}, {"args", args.is_object() ? std::move(args) : Json::object()}});
    }
    Json out{{"binds", std::move(binds)}, {"most", world::k_max_key_binds}};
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

// The key a bind may take, or why not.
std::string key_problem(const std::string& name) {
    const std::optional<platform::Key> key = key_from_name(name);
    if (!key) return "no key is named '" + name + "' (a letter, a digit, f1 to f12, tab, enter, left, right, up, down, ...)";
    if (key_kept_from_binds(*key)) return "'" + name + "' is the player's own key (w a s d, space, c, shift, escape) or a modifier";
    return {};
}

// Puts the scene's binds to `to`, undoably.
void put(EditorState& state, CommandContext& context, std::vector<world::KeyBind> to) {
    std::vector<world::KeyBind> before = state.scene.key_binds;
    state.scene.key_binds = to;
    context.record(scene_change(
        state, [&state, before = std::move(before)] { state.scene.key_binds = before; },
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
         "space, c, shift, escape) and not a modifier. `command` is any command by name and `args` its "
         "arguments (checked now against what the command takes; what they name, an entity say, is looked "
         "for when the key is pressed). A key has one bind: binding it again replaces it. The command runs "
         "once a press (not while held), not with ctrl, alt or super down, not while a menu is open or a text "
         "field has the keys, and as a game's own logic does: nothing goes on the undo history. A press whose "
         "command fails is logged and shown by get_key_binds `last`. At most 64 binds, args of at most 2048 "
         "bytes. Saved with the scene or world. Undoable. Returns get_key_binds's report.",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"required", {"key", "command"}},
              {"properties",
               {{"key", key_schema()},
                {"command", {{"type", "string"}, {"minLength", 1}, {"maxLength", 64}}},
                {"args", {{"type", "object"}}}}}},
         false,
         [&state, &registry](const Json& args, CommandContext& context) {
             world::KeyBind bind;
             bind.key = args["key"].get<std::string>();
             bind.command = args["command"].get<std::string>();
             const Json bound_args = args.contains("args") ? args["args"] : Json::object();
             bind.args = bound_args.dump();
             if (std::string problem = key_problem(bind.key); !problem.empty()) return CommandResult::failure(std::move(problem));
             const ai::CommandDesc* command = registry.find(bind.command);
             if (command == nullptr) return CommandResult::failure("there is no command '" + bind.command + "'");
             for (const char* no : {"undo", "redo", "bind_key", "unbind_key"}) {
                 if (bind.command == no) return CommandResult::failure(bind.command + " is not for a key");
             }
             if (std::string error = ai::validate_args(command->input_schema, bound_args); !error.empty()) {
                 return CommandResult::failure(bind.command + " does not take these args: " + error);
             }
             if (std::string problem = world::key_bind_problem(bind); !problem.empty()) return CommandResult::failure(std::move(problem));
             std::vector<world::KeyBind> to = state.scene.key_binds;
             const auto at = std::lower_bound(to.begin(), to.end(), bind,
                                              [](const world::KeyBind& a, const world::KeyBind& b) { return a.key < b.key; });
             if (at != to.end() && at->key == bind.key) {
                 *at = std::move(bind);
             } else {
                 if (to.size() >= world::k_max_key_binds) {
                     return CommandResult::failure("there are " + std::to_string(world::k_max_key_binds) + " binds already (the most): unbind one");
                 }
                 to.insert(at, std::move(bind));
             }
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
        {"get_key_binds",
         "The keys that run commands while playing (bind_key): `binds` (each `key`, `command`, `args`), by "
         "key; `most` (how many there may be); `presses`, how many bound keys were pressed since the program "
         "began; and `last`, what the last one did (`key`, `command`, `ok`, and `error` when it failed).",
         Json{{"type", "object"}, {"additionalProperties", false}},
         true,
         [&state](const Json&, CommandContext&) { return CommandResult::success(binds_json(state)); }});
}

} // namespace giant::editor
