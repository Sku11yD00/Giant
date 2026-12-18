// set_language, remove_language, get_languages: the game's text in other
// languages (world::Language, kept with the world; translations.h shows it).
#include "editor_commands.h"
#include "game_menus.h"
#include "game_ui.h"
#include "translations.h"

#include "giant/core/assert.h"

#include <algorithm>
#include <optional>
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
    GIANT_ASSERT(added, "a language command is registered twice");
}

std::optional<usize> find(const world::Scene& scene, std::string_view code) {
    for (usize i = 0; i < scene.languages.size(); ++i)
        if (scene.languages[i].code == code) return i;
    return std::nullopt;
}

// The language `code` put to `to` (none: removed) at `at` (when it is not there yet: at the end), undoably.
void put(EditorState& state, CommandContext& context, const std::string& code, std::optional<world::Language> to, usize at) {
    const std::optional<usize> was_at = find(state.scene, code);
    std::optional<world::Language> before;
    if (was_at) before = state.scene.languages[*was_at];
    const usize before_at = was_at.value_or(0);
    const auto apply = [&state, code](const std::optional<world::Language>& l, usize where) {
        std::vector<world::Language>& list = state.scene.languages;
        if (const std::optional<usize> i = find(state.scene, code)) list.erase(list.begin() + static_cast<std::ptrdiff_t>(*i));
        if (l) list.insert(list.begin() + static_cast<std::ptrdiff_t>(std::min(where, list.size())), *l);
        ++state.scene.languages_revision;
    };
    apply(to, at);
    context.record(scene_change(
        state, [apply, before = std::move(before), before_at] { apply(before, before_at); },
        [apply, to = std::move(to), at] { apply(to, at); }));
}

Json languages_json(const EditorState& state) {
    Json list = Json::array();
    for (const world::Language& l : state.scene.languages)
        list.push_back({{"code", l.code}, {"name", l.name}, {"strings", l.strings.size()}});
    Json out{{"languages", std::move(list)}, {"most", world::k_max_languages}, {"most_strings", world::k_max_language_strings}};
    // (In use as it will be shown, worked out now: the strings are made in the frame, after the commands.)
    const std::string picked = state.menus != nullptr ? state.menus->settings().language : std::string();
    std::string in_use = state.scene.languages.empty() ? std::string() : state.scene.languages.front().code;
    for (const world::Language& l : state.scene.languages)
        if (l.code == picked) in_use = l.code;
    out["picked"] = picked;
    out["in_use"] = in_use;
    return out;
}

} // namespace

void register_language_commands(ai::CommandRegistry& registry, EditorState& state) {
    add(registry,
        {"set_language",
         "Adds or changes a language of the game's text (Godot's and Unity's string tables), kept with the "
         "world: `code` (en, fr, pt_br: lower-case letters, digits, '_'), `name` as the player picks it "
         "(\"Français\"), `strings` {key: text} put in (keys: lower-case letters, digits, '_', '.', '-', at most 96 "
         "bytes; text at most 2048 bytes, new lines allowed; values filled in: \"and {n} more\"), `remove` keys taken "
         "out, `first` true: it becomes the game's own language (what any other leaves out shows in). The game UI "
         "shows a string with \"{#key}\" in a screen's text, a subtitle or a toast; the engine's menus use the keys "
         "get_languages `engine_keys` lists (in English until a language gives them). At most 32 languages of 16384 "
         "strings. Undoable. Returns get_languages.",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"required", {"code"}},
              {"properties",
               {{"code", {{"type", "string"}, {"minLength", 1}, {"maxLength", 16}}},
                {"name", {{"type", "string"}, {"maxLength", world::k_max_language_name}}},
                {"strings", {{"type", "object"}}},
                {"remove", {{"type", "array"}, {"items", {{"type", "string"}}}, {"maxItems", world::k_max_language_strings}}},
                {"first", {{"type", "boolean"}}}}}},
         false,
         [&state](const Json& args, CommandContext& context) {
             const std::string code = args["code"].get<std::string>();
             if (std::string p = world::language_code_problem(code); !p.empty()) return CommandResult::failure(p);
             const std::optional<usize> at = find(state.scene, code);
             if (!at && state.scene.languages.size() >= world::k_max_languages)
                 return CommandResult::failure("at most " + std::to_string(world::k_max_languages) + " languages");
             world::Language l = at ? state.scene.languages[*at] : world::Language{code, {}, {}};
             if (args.contains("name")) l.name = args["name"].get<std::string>();
             if (args.contains("remove"))
                 for (const Json& k : args["remove"])
                     if (k.is_string()) l.strings.erase(k.get<std::string>());
             if (args.contains("strings")) {
                 const Json& strings = args["strings"];
                 if (strings.size() > world::k_max_language_strings)
                     return CommandResult::failure("at most " + std::to_string(world::k_max_language_strings) + " strings");
                 for (const auto& [key, text] : strings.items()) {
                     if (!text.is_string()) return CommandResult::failure("'" + key.substr(0, 96) + "' is not text");
                     if (std::string p = world::string_key_problem(key); !p.empty()) return CommandResult::failure(p);
                     if (std::string p = world::string_text_problem(text.get<std::string>()); !p.empty())
                         return CommandResult::failure("'" + key + "': " + p);
                     l.strings[key] = text.get<std::string>();
                 }
             }
             if (std::string p = world::language_problem(l); !p.empty()) return CommandResult::failure(p);
             const usize where = args.value("first", false) ? 0 : at.value_or(state.scene.languages.size());
             if (at && *at == where && state.scene.languages[*at] == l) return CommandResult::success(languages_json(state));
             put(state, context, code, std::move(l), where);
             return CommandResult::success(languages_json(state));
         }});

    add(registry,
        {"remove_language",
         "Removes a language of the game's text (set_language) by `code`; the next becomes the game's own when it "
         "was first. A player who picked it sees the game's own. Undoable. Returns get_languages.",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"required", {"code"}},
              {"properties", {{"code", {{"type", "string"}, {"minLength", 1}, {"maxLength", 16}}}}}},
         false,
         [&state](const Json& args, CommandContext& context) {
             const std::string code = args["code"].get<std::string>();
             if (!find(state.scene, code)) return CommandResult::failure("there is no language '" + code + "' (get_languages)");
             put(state, context, code, std::nullopt, 0);
             return CommandResult::success(languages_json(state));
         }});

    add(registry,
        {"get_languages",
         "The languages of the game's text (set_language): `languages` (each `code`, `name`, how many `strings`; the "
         "game's own first), `picked` (the player's, set_game_settings `language`), `in_use` (the one shown; empty: "
         "the world has none, the engine's English). With `code`: its `strings` (those whose key starts with "
         "`prefix`, at most `most`, default 500) and `missing`, the keys the game's own language has that it does "
         "not (up to 500). `engine_keys` true: the engine's own text (its menus) by key, in English. `text`: that "
         "text as the game UI would show it now (\"{#key}\" filled in).",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"properties",
               {{"code", {{"type", "string"}, {"minLength", 1}, {"maxLength", 16}}},
                {"prefix", {{"type", "string"}, {"maxLength", 96}}},
                {"most", {{"type", "integer"}, {"minimum", 1}, {"maximum", world::k_max_language_strings}}},
                {"engine_keys", {{"type", "boolean"}}},
                {"text", {{"type", "string"}, {"maxLength", 4096}}}}}},
         true,
         [&state](const Json& args, CommandContext&) {
             Json out = languages_json(state);
             if (args.contains("code")) {
                 const std::optional<usize> at = find(state.scene, args["code"].get<std::string>());
                 if (!at) return CommandResult::failure("there is no language '" + args["code"].get<std::string>() + "'");
                 const world::Language& l = state.scene.languages[*at];
                 const std::string prefix = args.value("prefix", std::string());
                 const usize most = args.value("most", usize{500});
                 Json strings = Json::object();
                 for (auto it = l.strings.lower_bound(prefix); it != l.strings.end() && strings.size() < most; ++it) {
                     if (!it->first.starts_with(prefix)) break;
                     strings[it->first] = it->second;
                 }
                 Json missing = Json::array();
                 if (*at != 0) {
                     for (const auto& [key, text] : state.scene.languages.front().strings) {
                         (void)text;
                         if (missing.size() >= 500) break;
                         if (!l.strings.contains(key)) missing.push_back(key);
                     }
                 }
                 out["strings"] = std::move(strings);
                 out["missing"] = std::move(missing);
             }
             if (args.value("engine_keys", false)) {
                 Json keys = Json::object();
                 for (const auto& [key, text] : Translations::engine_strings()) keys[key] = text;
                 out["engine_keys"] = std::move(keys);
             }
             if (args.contains("text")) {
                 const std::string text = args["text"].get<std::string>();
                 if (state.game_ui != nullptr) {
                     if (state.translations != nullptr) // (as it will be: made now if a change waits for the frame)
                         state.translations->update(state.scene, state.scene_generation,
                                                    state.menus != nullptr ? state.menus->settings().language : std::string(),
                                                    state.game_ui->values);
                     out["shown"] = ui::fill_text(text, state.game_ui->values);
                 } else {
                     ui::Values values;
                     values.set_strings(state.translations != nullptr ? state.translations->strings() : Translations::engine_strings_shared());
                     out["shown"] = ui::fill_text(text, values);
                 }
             }
             return CommandResult::success(std::move(out));
         }});
}

} // namespace giant::editor
