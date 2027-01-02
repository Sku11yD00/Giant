// Game UI commands: get_game_ui, set_game_ui, show_toast, and screens:
// ui_load_screen, ui_remove_screen, ui_set_values, ui_click, ui_key,
// get_ui_events, get_ui_screen; its typefaces: set_ui_font, remove_ui_font
// (kept with the world, undoable); HUD pieces: ui_set_marker,
// ui_remove_marker, get_ui_markers, ui_fade (game_ui.h): view state, not
// undoable.
#include "editor_commands.h"
#include "game_menus.h"
#include "play_state.h"
#include "game_ui.h"
#include "key_binds.h"
#include "mesh_library.h"

#include "giant/core/assert.h"
#include "giant/core/text.h"
#include "giant/platform/window.h"

#include <algorithm>
#include <cmath>
#include <optional>
#include <string>
#include <vector>

namespace giant::editor {

namespace {

using ai::CommandContext;
using ai::CommandResult;
using ai::Json;

void add(ai::CommandRegistry& registry, ai::CommandDesc desc) {
    const bool added = registry.add(std::move(desc));
    GIANT_ASSERT(added, "game UI command could not be registered");
}

CommandResult no_ui() { return CommandResult::failure("the game UI is not available"); }

Json status_json(const GameUi& g) {
    Json font = nullptr;
    if (const ui::Font* f = g.font()) {
        font = {{"glyphs", f->glyph_count()},
                {"atlas", {f->atlas_width(), f->atlas_height()}},
                {"pixel_size", f->pixel_size()},
                {"on_gpu", f->texture != 0},
                {"pages", f->pages().size()},
                {"added", f->put_count()},
                {"to_come", f->wanted() + (g.glyphs() != nullptr ? g.glyphs()->in_flight() : 0) + (g.asking() ? 1 : 0)},
                {"missing", f->missing_count()},
                {"no_room", f->no_room_count()}};
        Json files = Json::array();
        if (g.glyphs() != nullptr) {
            for (const ui::FontFile& file : g.glyphs()->files()) files.push_back(path_to_utf8(path_from_utf8(file.path).filename()));
        }
        font["falls_back_on"] = std::move(files);
    }
    Json typefaces = Json::array();
    for (const GameUi::FontStatus& f : g.fonts()) {
        Json one{{"name", f.name}, {"path", f.path}, {"on", f.font != nullptr}, {"coming", f.font == nullptr && f.error.empty()}};
        if (!f.error.empty()) one["error"] = f.error;
        if (f.font != nullptr) {
            one["glyphs"] = f.font->glyph_count() + f.font->put_count();
            one["missing"] = f.font->missing_count();
        }
        typefaces.push_back(std::move(one));
    }
    Json screens = Json::array();
    for (const std::string& name : g.screen_names()) {
        const ui::Screen* screen = g.screen(name);
        screens.push_back({{"name", name}, {"layer", g.layer(name)}, {"widgets", screen->widgets()}, {"focused", screen->focused()}});
    }
    return {{"show", GameUi::to_string(g.show)},
            {"shown", g.shown()},
            {"scale", g.scale()},
            {"toasts", g.toasts()},
            {"screens", screens},
            {"values", g.values.size()},
            {"images", g.images()},
            {"events", g.events()},
            {"markers", g.markers.size()},
            {"fade", {{"alpha", g.fade_alpha()}, {"to", g.fade_target()}}},
            {"vertices", g.vertices()},
            {"draw_calls", g.commands()},
            {"build_ms", g.build_ms()},
            {"font", font},
            {"typefaces", typefaces},
            {"error", g.error()}};
}

Json event_json(const std::optional<ui::UiEvent>& e) {
    if (!e) return nullptr;
    return {{"screen", e->screen}, {"id", e->id}};
}

const char* type_name(ui::WidgetType t) {
    switch (t) {
    case ui::WidgetType::panel: return "panel";
    case ui::WidgetType::text: return "text";
    case ui::WidgetType::bar: return "bar";
    case ui::WidgetType::image: return "image";
    case ui::WidgetType::button: return "button";
    case ui::WidgetType::compass: return "compass";
    }
    return "panel";
}

// Every widget as last laid out, in the order written (depth first).
void widgets_json(const ui::Widget& w, const ui::Values& values, usize depth, Json& out) {
    out.push_back({{"id", w.id},
                   {"type", type_name(w.type)},
                   {"depth", depth},
                   {"shown", w.shown},
                   {"rect", {w.rect.x, w.rect.y, w.rect.w, w.rect.h}}});
    if (!w.text.empty()) out.back()["text"] = ui::fill_text(w.text, values);
    for (const ui::Widget& c : w.children) widgets_json(c, values, depth + 1, out);
}

constexpr const char* k_screen_help =
    "A screen is a tree of widgets: {\"type\": panel|text|bar|image|button, \"id\", \"anchor\": [x,y] (0 to 1 in its "
    "parent), \"pivot\": [x,y] (its own point there; default the anchor), \"offset\": [x,y] units, \"size\": [w,h] "
    "units (0: fit what it holds), \"stretch\": [bool,bool], \"layout\": none|column|row, \"gap\", \"padding\", "
    "\"clip\", \"visible\": \"name\" or \"!name\" (a value), \"background\"/\"border_color\"/\"color\"/\"hover\": "
    "\"#rrggbb[aa]\", \"border\", \"text\": \"Ammo {ammo}\" ({name:2}: two decimals), \"font\": a typeface's name (set_ui_font), \"font_size\", \"align\": "
    "left|center|right, \"wrap\", \"outline\", \"outline_color\", \"shadow\", \"value\"/\"max\": a number or a "
    "value's name (a bar), \"direction\": right|left|up|down, \"image\": a name the game gave, \"span\": a compass's degrees "
    "(type compass: its value the heading, e.g. \"heading\"; markers on it), \"fade\": seconds it eases in and "
    "out as visible changes, \"children\": [...]}. The editor sets the values heading, playing, player.speed, "
    "player.on_ground, player.climbing. "
    "Units are pixels at 1080 lines high. Unknown keys are refused; a button needs an id; ids are one widget each.";

} // namespace

void register_game_ui_commands(ai::CommandRegistry& registry, EditorState& state) {
    add(registry,
        {"get_game_ui",
         "The game's own UI (drawn over the scene, under the editor's panels): `show` (playing, always, never), "
         "`shown` this frame, `scale` (window height / 1080), `toasts` showing, `screens` (drawn first to last: "
         "`name`, `layer`, `widgets`, `focused` button), how many `values`, `images` and queued `events`, last "
         "frame's `vertices`, "
         "`draw_calls` and `build_ms` (CPU), and its `font` (`glyphs`, `atlas` [width, height], `pixel_size` "
         "the glyphs were made at, `on_gpu`; every alphabet's letters are made as they are needed: `pages` of the "
         "atlas, letters `added`, `to_come` (a screenshot right after a new text or language wants 0), `missing` "
         "(in no font: drawn as '?'), `no_room`, `falls_back_on` the system's fonts, in order), the game's own `typefaces` (set_ui_font: `name`, `path`, `on`, `coming`, `glyphs`, `missing`, `error`) or `error`.",
         Json{{"type", "object"}, {"additionalProperties", false}, {"properties", Json::object()}},
         true,
         [&state](const Json&, CommandContext&) {
             if (state.game_ui == nullptr) return no_ui();
             return CommandResult::success(status_json(*state.game_ui));
         }});

    add(registry,
        {"set_game_ui",
         "When the game's UI shows: `show` \"playing\" (the default: while playing), \"always\" (in the editor "
         "too: to look at it in a screenshot) or \"never\". View state. Returns get_game_ui.",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"required", Json::array({"show"})},
              {"properties", {{"show", {{"type", "string"}, {"enum", Json::array({"playing", "always", "never"})}}}}}},
         false,
         [&state](const Json& args, CommandContext&) {
             if (state.game_ui == nullptr) return no_ui();
             const std::string show = args["show"].get<std::string>();
             state.game_ui->show = show == "always"  ? GameUi::Show::always
                                   : show == "never" ? GameUi::Show::never
                                                     : GameUi::Show::playing;
             return CommandResult::success(status_json(*state.game_ui));
         }});

    // The game's typefaces put to `to`, undoably.
    const auto put_fonts = [&state](CommandContext& context, std::vector<world::UiFont> to) {
        const auto apply = [&state](const std::vector<world::UiFont>& fonts) { 
            state.scene.ui_fonts = fonts;
            ++state.scene.ui_fonts_revision;
        };
        std::vector<world::UiFont> before = state.scene.ui_fonts;
        apply(to);
        context.record(whole_change(
            state, "fonts", [apply, before = std::move(before)] { apply(before); }, [apply, to = std::move(to)] { apply(to); }));
    };
    const auto fonts_json = [&state] {
        Json list = Json::array();
        for (const world::UiFont& f : state.scene.ui_fonts) list.push_back({{"name", f.name}, {"path", f.path}});
        return Json{{"ui_fonts", std::move(list)}, {"most", world::k_max_ui_fonts}};
    };
    add(registry,
        {"set_ui_font",
         "Gives the game's UI a typeface of its own, kept with the world and packaged with the game: `path` of a "
         ".ttf, .otf or .ttc file (from the working folder, as a mesh's), `name` how a screen's widget asks for it "
         "(\"font\": \"title\"; lower-case letters, digits and '_'). The one named \"text\" (the default) is what "
         "everything with no \"font\" is written in: menus, subtitles, toasts, markers. Letters it has not come from "
         "the game's others in the order given, then the engine's, then the system's. At most 8; the same name is "
         "replaced, and its file read again. Refused when the file is not there or is no font (only for fonts you trust: one with bytes changed inside may crash). On within a second (get_game_ui `typefaces`). "
         "Undoable. Returns `ui_fonts`.",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"required", Json::array({"path"})},
              {"properties",
               {{"name", {{"type", "string"}, {"minLength", 1}, {"maxLength", world::k_max_ui_font_name}}},
                {"path", {{"type", "string"}, {"minLength", 1}, {"maxLength", world::k_max_mesh_path_bytes}}}}}},
         false,
         [&state, put_fonts, fonts_json](const Json& args, CommandContext& context) {
             world::UiFont font{args.value("name", std::string(world::k_text_font)), args["path"].get<std::string>()};
             try {
                 font.path = MeshLibrary::normalize(font.path);
             } catch (const std::exception&) {
                 return CommandResult::failure("not a path");
             }
             if (std::string p = world::ui_font_problem(font); !p.empty()) return CommandResult::failure(p);
             std::vector<world::UiFont> fonts = state.scene.ui_fonts;
             const auto at = std::find_if(fonts.begin(), fonts.end(), [&](const world::UiFont& f) { return f.name == font.name; });
             if (at == fonts.end() && fonts.size() >= world::k_max_ui_fonts)
                 return CommandResult::failure("at most " + std::to_string(world::k_max_ui_fonts) + " typefaces");
             std::string error;
             if (read_ui_font(font.path, error) == nullptr) return CommandResult::failure(error);
             if (at == fonts.end()) fonts.push_back(std::move(font));
             else *at = std::move(font);
             if (fonts != state.scene.ui_fonts) put_fonts(context, std::move(fonts));
             else ++state.scene.ui_fonts_revision; // (its file may be another: read again)
             return CommandResult::success(fonts_json());
         }});

    add(registry,
        {"remove_ui_font",
         "Takes the typeface `name` (set_ui_font) from the game's UI: what asked for it is written in \"text\", or the "
         "engine's own. Undoable. Returns `ui_fonts`.",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"required", Json::array({"name"})},
              {"properties", {{"name", {{"type", "string"}, {"minLength", 1}, {"maxLength", world::k_max_ui_font_name}}}}}},
         false,
         [&state, put_fonts, fonts_json](const Json& args, CommandContext& context) {
             const std::string name = args["name"].get<std::string>();
             std::vector<world::UiFont> fonts = state.scene.ui_fonts;
             if (std::erase_if(fonts, [&](const world::UiFont& f) { return f.name == name; }) == 0)
                 return CommandResult::failure("no typeface '" + name + "'");
             put_fonts(context, std::move(fonts));
             return CommandResult::success(fonts_json());
         }});

    add(registry,
        {"show_toast",
         "Shows `text` (UTF-8, at most 256 bytes; any alphabet the system has a font for but those read right to left) at the "
         "bottom of the game's UI for `seconds` (default 3, 0.1 to 30; the last half second fading), newest "
         "lowest, at most 4 at once. Shown when the game UI is (set_game_ui). View state. Returns get_game_ui.",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"required", Json::array({"text"})},
              {"properties",
               {{"text", {{"type", "string"}, {"minLength", 1}, {"maxLength", 256}}},
                {"seconds", {{"type", "number"}, {"minimum", 0.1}, {"maximum", 30}}}}}},
         false,
         [&state](const Json& args, CommandContext&) {
             if (state.game_ui == nullptr) return no_ui();
             const std::string text = args["text"].get<std::string>();
             if (text.size() > GameUi::k_max_toast_bytes) return CommandResult::failure("at most 256 bytes");
             state.game_ui->toast(text, args.value("seconds", 3.0));
             return CommandResult::success(status_json(*state.game_ui));
         }});

    add(registry,
        {"ui_load_screen",
         std::string("Loads a screen of the game's UI under `name` (1 to 64 bytes; the same name replaced, its focus "
                     "kept), drawn by `layer` (-1000 to 1000, default 0; higher on top) when the game UI is shown. "
                     "`screen` is the JSON (an object, or text). At most 32 screens and 16384 widgets in all. ") +
             k_screen_help + " Returns get_game_ui, or where the screen is wrong.",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"required", Json::array({"name", "screen"})},
              {"properties",
               {{"name", {{"type", "string"}, {"minLength", 1}, {"maxLength", 64}}},
                {"screen", {{"type", Json::array({"object", "string"})}}},
                {"layer", {{"type", "integer"}, {"minimum", -1000}, {"maximum", 1000}}}}}},
         false,
         [&state](const Json& args, CommandContext&) {
             if (state.game_ui == nullptr) return no_ui();
             const Json& screen = args["screen"];
             const std::string json = screen.is_string() ? screen.get<std::string>() : screen.dump();
             std::string error;
             if (GameUi::reserved(args["name"].get<std::string>()))
                 return CommandResult::failure("names starting \"menu.\" are the game's own menus");
             if (!state.game_ui->load_screen(args["name"].get<std::string>(), json, args.value("layer", 0), error))
                 return CommandResult::failure(error);
             return CommandResult::success(status_json(*state.game_ui));
         }});

    add(registry,
        {"ui_remove_screen",
         "Removes the game UI's screen `name`, or every screen (`all`: true) but the game's own menus (\"menu.*\"). Returns get_game_ui.",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"properties",
               {{"name", {{"type", "string"}, {"minLength", 1}, {"maxLength", 64}}}, {"all", {{"type", "boolean"}}}}}},
         false,
         [&state](const Json& args, CommandContext&) {
             if (state.game_ui == nullptr) return no_ui();
             if (args.value("all", false)) {
                 state.game_ui->clear_screens();
             } else if (!args.contains("name")) {
                 return CommandResult::failure("give a `name`, or `all`: true");
             } else if (GameUi::reserved(args["name"].get<std::string>())) {
                 return CommandResult::failure("names starting \"menu.\" are the game's own menus");
             } else if (!state.game_ui->remove_screen(args["name"].get<std::string>())) {
                 return CommandResult::failure("no screen \"" + args["name"].get<std::string>() + "\"");
             }
             return CommandResult::success(status_json(*state.game_ui));
         }});

    add(registry,
        {"ui_set_values",
         "Sets the values the game UI's screens show: `values` an object of name (1 to 128 bytes) to a number, "
         "text (at most 4096 bytes) or true/false (null forgets it); `clear` first forgets them all. At most "
         "4096 values. The editor sets heading, playing and (while playing) player.speed, player.on_ground and "
         "player.climbing itself each frame, and the menus menu.*, saves.*, slot.N.* and settings.* (kept through `clear`): those names are its, and are overwritten. Returns those given as they are now (`values`) and how many there are (`count`).",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"properties", {{"values", {{"type", "object"}}}, {"clear", {{"type", "boolean"}}}}}},
         false,
         [&state](const Json& args, CommandContext&) {
             if (state.game_ui == nullptr) return no_ui();
             ui::Values& values = state.game_ui->values;
             if (args.contains("values")) {
                 for (const auto& [name, v] : args["values"].items()) {
                     if (name.empty() || name.size() > 128) return CommandResult::failure("a value's name is 1 to 128 bytes");
                     if (!v.is_null() && !v.is_number() && !v.is_string() && !v.is_boolean())
                         return CommandResult::failure("\"" + name + "\" is a number, text, true/false or null");
                     if (v.is_string() && v.get_ref<const std::string&>().size() > 4096)
                         return CommandResult::failure("\"" + name + "\" is at most 4096 bytes");
                 }
                 // The count after: what is kept, plus new names, less those forgotten.
                 const bool clear = args.value("clear", false);
                 usize after = clear ? 0 : values.size();
                 for (const auto& [name, v] : args["values"].items()) {
                     const bool there = !clear && values.find(name) != nullptr;
                     if (v.is_null() && there) --after;
                     if (!v.is_null() && !there) ++after;
                 }
                 if (after > ui::Values::k_max_values)
                     return CommandResult::failure("at most " + std::to_string(ui::Values::k_max_values) + " values");
             }
             if (args.value("clear", false)) values.clear();
             if (args.contains("values")) {
                 // Those forgotten first, so they make room.
                 for (const auto& [name, v] : args["values"].items()) {
                     if (v.is_null()) values.erase(name);
                 }
                 for (const auto& [name, v] : args["values"].items()) {
                     if (v.is_boolean()) {
                         values.set(name, v.get<bool>());
                     } else if (v.is_number()) {
                         values.set(name, v.get<double>());
                     } else if (v.is_string()) {
                         values.set(name, v.get<std::string>());
                     }
                 }
             }
             // Those given, as they are now (null: not set), and how many in all.
             Json out = Json::object();
             if (args.contains("values")) {
                 for (const auto& [name, given] : args["values"].items()) {
                     (void)given;
                     const ui::Value* v = values.find(name);
                     if (v == nullptr) out[name] = nullptr;
                     else if (const double* d = std::get_if<double>(v)) out[name] = *d;
                     else if (const bool* b = std::get_if<bool>(v)) out[name] = *b;
                     else out[name] = std::get<std::string>(*v);
                 }
             }
             if (state.menus != nullptr) state.menus->show_values(); // (the menus' own names: theirs again)
             return CommandResult::success({{"values", out}, {"count", values.size()}});
         }});

    add(registry,
        {"ui_click",
         "Clicks the game UI: at `x`, `y` (pixels, as last laid out: the top button there, on the top screen "
         "with one; a screen showing a background there takes it from those under it), or the button `id` on `screen` (if shown). Only while the game UI is shown. The click is "
         "queued as an event (get_ui_events) and returned as `event` {screen, id} (null: no button).",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"properties",
               {{"x", {{"type", "number"}, {"minimum", -1e6}, {"maximum", 1e6}}},
                {"y", {{"type", "number"}, {"minimum", -1e6}, {"maximum", 1e6}}},
                {"screen", {{"type", "string"}, {"minLength", 1}, {"maxLength", 64}}},
                {"id", {{"type", "string"}, {"minLength", 1}, {"maxLength", 128}}}}}},
         false,
         [&state](const Json& args, CommandContext&) {
             if (state.game_ui == nullptr) return no_ui();
             GameUi& g = *state.game_ui;
             if (args.contains("x") && args.contains("y")) {
                 if (args.contains("screen") || args.contains("id")) return CommandResult::failure("x and y, or screen and id");
                 if (!g.showing(state)) return CommandResult::success({{"event", nullptr}});
                 return CommandResult::success({{"event", event_json(g.click({args["x"].get<float>(), args["y"].get<float>()}))}});
             }
             if (args.contains("screen") && args.contains("id")) {
                 if (args.contains("x") || args.contains("y")) return CommandResult::failure("x and y, or screen and id");
                 if (g.screen(args["screen"].get<std::string>()) == nullptr)
                     return CommandResult::failure("no screen \"" + args["screen"].get<std::string>() + "\"");
                 if (!g.showing(state)) return CommandResult::success({{"event", nullptr}});
                 return CommandResult::success(
                     {{"event", event_json(g.press(args["screen"].get<std::string>(), args["id"].get<std::string>()))}});
             }
             return CommandResult::failure("x and y, or screen and id");
         }});

    add(registry,
        {"ui_key",
         "Keys on a screen of the game UI: `key` \"next\" or \"previous\" moves its focus through the buttons shown "
         "(in the order written, round the ends; as last laid out), \"activate\" presses the focused one (queued "
         "as an event, returned as `event`; null while the game UI is not shown). Returns `focused` and `event`.",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"required", Json::array({"screen", "key"})},
              {"properties",
               {{"screen", {{"type", "string"}, {"minLength", 1}, {"maxLength", 64}}},
                {"key", {{"type", "string"}, {"enum", Json::array({"next", "previous", "activate"})}}}}}},
         false,
         [&state](const Json& args, CommandContext&) {
             if (state.game_ui == nullptr) return no_ui();
             GameUi& g = *state.game_ui;
             const std::string name = args["screen"].get<std::string>(), key = args["key"].get<std::string>();
             if (g.screen(name) == nullptr) return CommandResult::failure("no screen \"" + name + "\"");
             std::optional<ui::UiEvent> e;
             if (key == "activate") {
                 if (g.showing(state)) e = g.activate(name);
             } else {
                 g.move_focus(name, key == "next" ? 1 : -1);
             }
             return CommandResult::success({{"focused", g.screen(name)->focused()}, {"event", event_json(e)}});
         }});

    add(registry,
        {"get_ui_events",
         "The game UI's button clicks and activations since last asked, oldest first (`events`: [{screen, id}], "
         "at most 64 kept); taken, so the next call has only newer ones.",
         Json{{"type", "object"}, {"additionalProperties", false}, {"properties", Json::object()}},
         false,
         [&state](const Json&, CommandContext&) {
             if (state.game_ui == nullptr) return no_ui();
             Json events = Json::array();
             for (const ui::UiEvent& e : state.game_ui->take_events()) events.push_back({{"screen", e.screen}, {"id", e.id}});
             return CommandResult::success({{"events", events}});
         }});

    add(registry,
        {"get_ui_screen",
         "One screen of the game UI as last laid out: `widgets` in the order written (`id`, `type`, `depth`, "
         "`shown`, `rect` [x, y, w, h] pixels, `text` as it reads now), its `focused` button and `layer`. Laid out only while the game "
         "UI is shown (set_game_ui show \"always\" to see it in the editor).",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"required", Json::array({"name"})},
              {"properties", {{"name", {{"type", "string"}, {"minLength", 1}, {"maxLength", 64}}}}}},
         true,
         [&state](const Json& args, CommandContext&) {
             if (state.game_ui == nullptr) return no_ui();
             const std::string name = args["name"].get<std::string>();
             const ui::Screen* screen = state.game_ui->screen(name);
             if (screen == nullptr) return CommandResult::failure("no screen \"" + name + "\"");
             Json widgets = Json::array();
             widgets_json(screen->root(), state.game_ui->values, 0, widgets);
             return CommandResult::success(
                 {{"name", name}, {"layer", state.game_ui->layer(name)}, {"focused", screen->focused()}, {"widgets", widgets}});
         }});

    add(registry,
        {"ui_set_marker",
         "Puts a marker in the world on the game UI (or changes the one with that `id`, 1 to 64 bytes): at "
         "`position` [x, y, z] (metres), `label` under it (at most 128 bytes), `color` \"#rrggbb[aa]\" (default "
         "amber), `clamp` (default true: off the screen or behind, drawn at the edge with an arrow the way), "
         "`compass` (default true: also on compass widgets), `distance` (default true: \"123 m\" under it), "
         "`max_distance` metres (default 0: always; further not shown, fading over the last tenth). At most 256. "
         "Drawn under the screens. Returns get_game_ui.",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"required", Json::array({"id", "position"})},
              {"properties",
               {{"id", {{"type", "string"}, {"minLength", 1}, {"maxLength", 64}}},
                {"position", {{"type", "array"}, {"minItems", 3}, {"maxItems", 3}, {"items", {{"type", "number"}, {"minimum", -1e9}, {"maximum", 1e9}}}}},
                {"label", {{"type", "string"}, {"maxLength", 128}}},
                {"color", {{"type", "string"}, {"minLength", 7}, {"maxLength", 9}}},
                {"clamp", {{"type", "boolean"}}},
                {"compass", {{"type", "boolean"}}},
                {"distance", {{"type", "boolean"}}},
                {"max_distance", {{"type", "number"}, {"minimum", 0}, {"maximum", 1e7}}}}}},
         false,
         [&state](const Json& args, CommandContext&) {
             if (state.game_ui == nullptr) return no_ui();
             ui::Marker m;
             m.id = args["id"].get<std::string>();
             const Json& p = args["position"];
             m.position = {p[0].get<double>(), p[1].get<double>(), p[2].get<double>()};
             m.label = args.value("label", std::string());
             if (args.contains("color")) {
                 const std::optional<u32> c = ui::parse_color(args["color"].get<std::string>());
                 if (!c) return CommandResult::failure("color is \"#rrggbb\" or \"#rrggbbaa\"");
                 m.color = *c;
             }
             m.clamp = args.value("clamp", true);
             m.compass = args.value("compass", true);
             m.distance = args.value("distance", true);
             m.max_distance = args.value("max_distance", 0.0);
             if (!state.game_ui->markers.set(std::move(m)))
                 return CommandResult::failure("at most " + std::to_string(ui::Markers::k_max) + " markers");
             return CommandResult::success(status_json(*state.game_ui));
         }});

    add(registry,
        {"ui_remove_marker",
         "Removes the game UI's marker `id`, or every marker (`all`: true). Returns get_game_ui.",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"properties", {{"id", {{"type", "string"}, {"minLength", 1}, {"maxLength", 64}}}, {"all", {{"type", "boolean"}}}}}},
         false,
         [&state](const Json& args, CommandContext&) {
             if (state.game_ui == nullptr) return no_ui();
             if (args.value("all", false)) {
                 state.game_ui->markers.clear();
             } else if (!args.contains("id")) {
                 return CommandResult::failure("give an `id`, or `all`: true");
             } else if (!state.game_ui->markers.erase(args["id"].get<std::string>())) {
                 return CommandResult::failure("no marker \"" + args["id"].get<std::string>() + "\"");
             }
             return CommandResult::success(status_json(*state.game_ui));
         }});

    add(registry,
        {"get_ui_markers",
         "The game UI's markers as last drawn: `id`, `position`, `label`, `shown`, `on_screen` (at its place; "
         "else at the edge, or not shown), `at` [x, y] pixels, `distance` metres, `bearing` degrees clockwise "
         "from north. Drawn only while the game UI is shown (not shown, none are).",
         Json{{"type", "object"}, {"additionalProperties", false}, {"properties", Json::object()}},
         true,
         [&state](const Json&, CommandContext&) {
             if (state.game_ui == nullptr) return no_ui();
             const ui::Markers& markers = state.game_ui->markers;
             Json out = Json::array();
             const std::vector<ui::PlacedMarker>& placed = markers.placed(); // (in id order, as all())
             usize next = 0;
             for (const auto& [id, m] : markers.all()) {
                 Json j = {{"id", id}, {"position", {m.position.x, m.position.y, m.position.z}}, {"label", m.label},
                           {"shown", false}, {"on_screen", false}, {"at", nullptr}, {"distance", nullptr}, {"bearing", nullptr}};
                 while (next < placed.size() && placed[next].id < id) ++next;
                 if (next < placed.size() && placed[next].id == id) {
                     const ui::PlacedMarker& p = placed[next];
                     j["shown"] = p.shown;
                     j["on_screen"] = p.on_screen;
                     if (p.shown) j["at"] = {p.at.x, p.at.y};
                     j["distance"] = p.distance;
                     j["bearing"] = p.bearing;
                 }
                 out.push_back(std::move(j));
             }
             return CommandResult::success({{"markers", out}});
         }});

    add(registry,
        {"ui_fade",
         "Fades the game UI (and the scene under it) to `color` \"#rrggbb\" (default: the colour it is, black at "
         "first) at `alpha` (0 clear, 1 solid) over `seconds` (0 to 30, default 1; 0 at once): to black before a "
         "load, back to clear after. Over the screens and toasts, under the saving mark; drawn only while the "
         "game UI is shown (it goes on fading while hidden). Returns get_game_ui.",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"required", Json::array({"alpha"})},
              {"properties",
               {{"alpha", {{"type", "number"}, {"minimum", 0}, {"maximum", 1}}},
                {"color", {{"type", "string"}, {"minLength", 7}, {"maxLength", 7}}},
                {"seconds", {{"type", "number"}, {"minimum", 0}, {"maximum", 30}}}}}},
         false,
         [&state](const Json& args, CommandContext&) {
             if (state.game_ui == nullptr) return no_ui();
             u32 color = state.game_ui->fade_color(); // (unless given: the colour it fades from)
             if (args.contains("color")) {
                 const std::optional<u32> c = ui::parse_color(args["color"].get<std::string>());
                 if (!c) return CommandResult::failure("color is \"#rrggbb\"");
                 color = *c;
             }
             state.game_ui->fade_to(color, args["alpha"].get<float>(), args.value("seconds", 1.0));
             return CommandResult::success(status_json(*state.game_ui));
         }});

    const auto menu_json = [&state]() {
        const GameMenus& m = *state.menus;
        Json controls = Json::array();
        for (const GameMenus::Control& c : m.player_controls()) {
            Json row = {{"keys", c.keys}, {"what", c.what}};
            if (!c.id.empty()) row["move"] = c.id;
            controls.push_back(std::move(row));
        }
        for (const GameMenus::Control& c : m.bound_controls())
            controls.push_back({{"keys", c.keys}, {"what", c.what}, {"bound", true}, {"bind", c.id}});
        Json keys = Json::object();
        for (usize a = 0; a < k_player_actions; ++a) {
            Json list = Json::array();
            for (const platform::Key k : m.settings().keys.actions[a]) list.push_back(std::string(key_name(k)));
            keys[std::string(player_action_name(static_cast<PlayerAction>(a)))] = std::move(list);
        }
        Json moved = Json::object();
        for (const PlayerKeys::Moved& mv : m.settings().keys.moved) moved[mv.from] = std::string(key_name(mv.to));
        Json listening = nullptr;
        if (const auto& l = m.listening()) {
            listening = l->action ? Json{{"move", std::string(player_action_name(*l->action))}, {"slot", l->slot}} : Json{{"bind", l->bind}};
        }
        Json slots = Json::array();
        for (const GameMenus::Slot& slot : m.slots())
            slots.push_back({{"name", slot.name}, {"info", slot.info}, {"of_this_world", slot.of_this_world}});
        const GameMenus::Settings& s = m.settings();
        return Json{{"menu", GameMenus::to_string(m.menu())},
                    {"screen", m.own_screen()},
                    {"game", state.game_mode},
                    {"saving", m.saving()},
                    {"paused", m.paused()},
                    {"slots", slots},
                    {"controls", controls},
                    {"keys", std::move(keys)},
                    {"moved_keys", std::move(moved)},
                    {"listening", std::move(listening)},
                    {"controls_message", m.controls_message()},
                    {"message", m.message()},
                    {"notice", m.notice()},
                    {"loading",
                     {{"on", m.loading().on},
                      {"game", m.loading().game},
                      {"cells", m.loading().cells},
                      {"textures", m.loading().textures},
                      {"ground", m.loading().ground},
                      {"scatter", m.loading().scatter},
                      {"far_ground", m.loading().far_ground},
                      {"poses", m.loading().poses},
                      {"bodies", m.loading().bodies},
                      {"voxels", m.loading().voxels},
                      {"light", m.loading().light},
                      {"shadows", m.loading().shadows},
                      {"geometry", m.loading().geometry},
                      {"progress", std::round(static_cast<double>(m.loading().progress) * 1000.0) / 1000.0},
                      {"shown", m.loading().shown}}},
                    {"settings",
                     {{"ui_scale", s.ui_scale},
                      {"fov", s.fov_degrees},
                      {"volume", s.volume},
                      {"look_sensitivity", s.look_sensitivity},
                      {"fullscreen", s.fullscreen},
                      {"vsync", s.vsync},
                      {"vibration", s.vibration},
                      {"stick_sensitivity", s.stick_sensitivity},
                      {"invert_stick_y", s.invert_stick_y},
                      {"colour_filter", render::k_colour_filter_names[static_cast<u32>(s.colour_filter) % render::k_colour_filter_count]},
                      {"colour_filter_strength", s.colour_filter_strength},
                      {"subtitles", s.subtitles},
                      {"subtitle_size", s.subtitle_size},
                      {"subtitle_background", s.subtitle_background},
                      {"subtitle_names", s.subtitle_names},
                      {"run_toggle", s.run_toggle},
                      {"fullscreen_now", state.window != nullptr && state.window->fullscreen()},
                      {"vsync_now", state.vsync_now},
                      {"window", {s.window_width, s.window_height}},
                      {"language", s.language},
                      {"graphics", s.graphics_auto ? std::string("auto") : std::string(render::to_string(s.graphics))},
                      {"graphics_level", render::to_string(s.graphics)},
                      {"kept_in", m.kept_in()}}}};
    };

    // get_graphics: the level, the PC as found and why the pick is what it is.
    const auto hardware_json = [](const render::Hardware& h) {
        return Json{{"gpu", h.gpu},
                    {"gpu_vendor", h.gpu_vendor},
                    {"video_memory_gb", static_cast<double>(h.video_memory) / static_cast<double>(1ull << 30)},
                    {"software", h.software},
                    {"system_memory_gb", static_cast<double>(h.system_memory) / static_cast<double>(1ull << 30)},
                    {"cpu_threads", h.cpu_threads},
                    {"screen", {h.screen_width, h.screen_height}},
                    {"refresh_hz", h.refresh_hz},
                    {"mesh_shaders", h.mesh_shaders},
                    {"text", render::hardware_text(h)}};
    };
    const auto pick_json = [](const render::GraphicsPick& p) {
        return Json{{"recommended", render::to_string(p.quality)},
                    {"by_gpu", render::to_string(p.by_gpu)},
                    {"gpu_score", p.gpu.score},
                    {"gpu_known", p.gpu.known},
                    {"gpu_matched", p.gpu.matched},
                    {"integrated", p.gpu.integrated},
                    {"laptop", p.gpu.laptop},
                    {"why", p.why}};
    };
    const auto graphics_json = [&state, hardware_json, pick_json]() {
        const GameMenus& m = *state.menus;
        const GameMenus::Settings& s = m.settings();
        Json out = pick_json(m.graphics_pick());
        out["level"] = render::to_string(s.graphics);
        out["auto"] = s.graphics_auto;
        out["picked_for"] = s.graphics_picked_for;
        out["checked"] = s.graphics_checked != 0;
        out["lowered"] = s.graphics_auto && s.graphics < m.graphics_pick().quality;
        out["applied"] = state.game_mode || (!s.graphics_auto && state.play != nullptr && state.play->playing());
        out["hardware"] = hardware_json(m.hardware());
        out["hardware_key"] = render::hardware_key(m.hardware());
        return out;
    };

    add(registry,
        {"get_menu",
         "The game's menus over play: `menu` open (none, pause, saves, settings, main, loading, controls, access, graphics, or screen: the game's own `screen`; Esc in play opens pause), "
         "`controls` (what the Controls page lists: the player's own keys, then the world's binds with a label, each `keys` and "
         "`what`, `move` the move's name for the player's moves, `bound` true and `bind` its key as authored for a bind's), "
         "`keys` (each move's keys, \"\" none: forward, back, left, right, run, jump, down), `moved_keys` (the binds the player moved: "
         "key as authored to the key pressed now), `listening` (a key clicked on the Controls page waiting for the next key "
         "pressed: {move, slot} or {bind}; null), `controls_message`, "
         "`loading` (a game being loaded from a menu or about to be played, one loaded in play held still, while it and the "
         "world round the player come in behind the screen menu.loading: `on`, `game` the saved game itself still being read, "
         "the `cells` streaming is still bringing, the `textures` cooking, uploading or reading finer levels, the `ground` "
         "tiles whose mesh is still to build, `bodies` what the player would stand on still being made, `progress` 0 to 1 and "
         "never back, `shown` how many times the screen has stood; play begins once nothing has been coming for some frames, "
         "or after 120 s of frames whatever is; the editor, the play command and load_game have none), "
         "`game` (the program runs as a game, started with --game <world folder>: outside play its main menu "
         "stands, `menu` main, with the buttons continue (the newest save of this world that can be loaded, shown "
         "when there is one), new (the world as authored, played from the view the program opened with), load, "
         "settings and quit, which ends the program, on the screen menu.main; the pause menu's quit leads "
         "back to it; no editor panels are drawn; `notice` is what the main menu says went wrong, as when a game "
         "could not be loaded), `saving` (the saves menu saves, else loads), `paused` (a menu over play: the game stands still), the "
         "saves menu's `slots` (newest first: `name`, `info` date and play time, `of_this_world`) and "
         "`message`, and `settings` (`ui_scale`, `fov`, `volume`, `look_sensitivity`, `fullscreen`, `vsync`, the `window`'s "
         "[width, height] in points as last seen while a plain window, `language` the picked one (get_languages), the Accessibility page's "
         "`colour_filter`, `colour_filter_strength`, `subtitles`, `subtitle_size`, `subtitle_background`, `subtitle_names` and `run_toggle`, the Graphics page's "
         "`graphics` (auto or the level picked by hand) and `graphics_level` (the level in use: get_graphics), `kept_in` the file a game keeps them in, "
         "empty in the editor, and what the program has now: `fullscreen_now` its window's, `vsync_now` as it "
         "started). Its buttons are on the screens "
         "menu.pause (resume, save, load, respawn: back to the last checkpoint, photo, controls, settings, quit), menu.controls (key.<move>.0 and .1, bind.0 to bind.23, reset, back), menu.saves (slot.0 to slot.7, new, back) and "
         "menu.settings (ui_scale.down/up, fov.down/up, volume.down/up, look.down/up, fullscreen.toggle, vsync.toggle, language.toggle, graphics, access, back), "
         "menu.graphics (quality.down/up: a level by hand, one step from the one in use; detect: Auto, picked anew; back; get_graphics) and "
         "menu.access (filter.toggle, strength.down/up, subtitles.toggle, subtitle_size.down/up, subtitle_back.down/up, names.toggle, run.toggle, back): press them with ui_click.",
         Json{{"type", "object"}, {"additionalProperties", false}, {"properties", Json::object()}},
         true,
         [&state, menu_json](const Json&, CommandContext&) {
             if (state.menus == nullptr) return CommandResult::failure("the game's menus are not available");
             return CommandResult::success(menu_json());
         }});

    add(registry,
        {"open_menu",
         "Opens one of the game's menus (as Esc and its buttons would): `menu` none (closes: play goes on), "
         "pause, saves (`saving` true to save, default false to load: the slots are read now), settings, controls (the player's keys and the world's labelled binds) "
         "or access (the settings' Accessibility page: colour-blind filter, subtitles, run pressed once; back goes to settings) "
         "or graphics (the settings' Graphics page: the quality level; back goes to settings). "
         "With `menu` \"screen\", a `screen` of the game's own (ui_set_screen) is the menu: the pointer and the keys are its (Up, Down, Tab, Enter, "
         "a gamepad's), the game stands still, and its buttons are told to the scripts (ui.pressed, get_ui_events); Esc closes it unless `closable` is "
         "false; the value menu.open.<screen> is true while it is open (for its `visible`). Over play it pauses the game. Returns get_menu.",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"required", Json::array({"menu"})},
              {"properties",
               {{"menu", {{"type", "string"}, {"enum", Json::array({"none", "pause", "saves", "settings", "controls", "access", "graphics", "screen"})}}},
                {"saving", {{"type", "boolean"}}},
                {"screen", {{"type", "string"}, {"minLength", 1}, {"maxLength", 64}}},
                {"closable", {{"type", "boolean"}, {"description", "Esc closes the game's own screen. Default true."}}}}}},
         false,
         [&state, menu_json](const Json& args, CommandContext&) {
             if (state.menus == nullptr) return CommandResult::failure("the game's menus are not available");
             const std::string m = args["menu"].get<std::string>();
             if ((m == "screen") != args.contains("screen")) return CommandResult::failure("menu \"screen\" goes with the `screen` to open, and no other does");
             if (m == "screen") {
                 if (std::string why = state.menus->open_screen(args["screen"].get<std::string>(), args.value("closable", true)); !why.empty())
                     return CommandResult::failure(why);
                 return CommandResult::success(menu_json());
             }
             state.menus->open(m == "pause"      ? GameMenus::Menu::pause
                               : m == "saves"    ? GameMenus::Menu::saves
                               : m == "settings" ? GameMenus::Menu::settings
                               : m == "controls" ? GameMenus::Menu::controls
                               : m == "access"   ? GameMenus::Menu::access
                               : m == "graphics" ? GameMenus::Menu::graphics
                                                 : GameMenus::Menu::none,
                               args.value("saving", false));
             return CommandResult::success(menu_json());
         }});

    add(registry,
        {"new_game",
         "Begins the game anew with the next frame, as the main menu's New game: what is played now ends, the level is as it is authored again, "
         "the game's values are forgotten, and play begins at the world's player start (set_player_start). For a script's \"Try again\", and to play "
         "from the start in the editor (`play` begins under the view). The scripts are told game.stopped and game.started. Not undoable. Returns `asked`.",
         Json{{"type", "object"}, {"additionalProperties", false}, {"properties", Json::object()}}, false,
         [&state](const Json&, CommandContext&) {
             if (state.menus == nullptr) return CommandResult::failure("the game's menus are not available");
             if (std::string why = state.menus->ask_new_game(); !why.empty()) return CommandResult::failure(why);
             return CommandResult::success({{"asked", true}});
         }});
    add(registry,
        {"set_game_settings",
         "The player's settings (as the settings menu sets them; they last while the program runs, and a "
         "game keeps them between runs as text: get_menu's `settings.kept_in`): `ui_scale` "
         "(0.5 to 2, times the window's), `fov` (vertical degrees while playing, 40 to 110), `volume` (how loud all sound is, 0 to 1), "
         "(`fullscreen` and `vsync` are a game's: the editor shows them and leaves its own window and frames as they are) "
         "`look_sensitivity` (mouse look speed, 0.25 to 4), `fullscreen` (the window borderless over its "
         "whole screen, at once), `vsync` (taken up when the program next starts) and `language` (a code of "
         "get_languages: the game's text in it; \"\" or one the world has not: the game's own). "
         "The Accessibility page's: `colour_filter` (none, protanopia, deuteranopia, tritanopia: colours such eyes confuse are pushed apart "
         "in the game's picture and in its UI over it (HUD, menus, images and text alike), greys untouched, at no extra pass; not in photos or exported cutscenes; a filter the world's own "
         "set_render_settings asks for stays when this is none), `colour_filter_strength` (0.1 to 1), `subtitles`, `subtitle_size` (0.5 to 2), "
         "`subtitle_background` (the band behind them, 0 none to 1 solid, default 0.6), `subtitle_names` and `run_toggle` (run is pressed "
         "once, not held: it runs the walk, or the next one when standing, until pressed again or the player has stood still a moment). Returns get_menu.",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"properties",
               {{"ui_scale", {{"type", "number"}, {"minimum", 0.5}, {"maximum", 2}}},
                {"fov", {{"type", "number"}, {"minimum", 40}, {"maximum", 110}}},
                {"volume", {{"type", "number"}, {"minimum", 0}, {"maximum", 1}}},
                {"look_sensitivity", {{"type", "number"}, {"minimum", 0.25}, {"maximum", 4}}},
                {"fullscreen", {{"type", "boolean"}}},
                {"vsync", {{"type", "boolean"}}},
                {"vibration", {{"type", "boolean"}, {"description", "A gamepad shakes with what the game wants felt."}}},
                {"stick_sensitivity", {{"type", "number"}, {"minimum", 0.25}, {"maximum", 4}, {"description", "A gamepad's look stick speed."}}},
                {"invert_stick_y", {{"type", "boolean"}, {"description", "A gamepad's look stick pushed forward looks down."}}},
                {"colour_filter", {{"type", "string"}, {"enum", std::vector<std::string>(std::begin(render::k_colour_filter_names), std::end(render::k_colour_filter_names))}}},
                {"colour_filter_strength", {{"type", "number"}, {"minimum", 0.1}, {"maximum", 1}}},
                {"subtitles", {{"type", "boolean"}}},
                {"subtitle_size", {{"type", "number"}, {"minimum", 0.5}, {"maximum", 2}}},
                {"subtitle_background", {{"type", "number"}, {"minimum", 0}, {"maximum", 1}}},
                {"subtitle_names", {{"type", "boolean"}}},
                {"run_toggle", {{"type", "boolean"}, {"description", "Run is pressed once, not held."}}},
                {"language", {{"type", "string"}, {"maxLength", 16}}}}}},
         false,
         [&state, menu_json](const Json& args, CommandContext&) {
             if (state.menus == nullptr) return CommandResult::failure("the game's menus are not available");
             GameMenus::Settings s = state.menus->settings();
             if (args.contains("language")) {
                 const std::string code = args["language"].get<std::string>();
                 if (!code.empty() && !world::language_code_problem(code).empty())
                     return CommandResult::failure(world::language_code_problem(code));
                 s.language = code;
             }
             s.ui_scale = args.value("ui_scale", s.ui_scale);
             s.fov_degrees = args.value("fov", s.fov_degrees);
             s.volume = args.value("volume", s.volume);
             s.look_sensitivity = args.value("look_sensitivity", s.look_sensitivity);
             s.fullscreen = args.value("fullscreen", s.fullscreen);
             s.vsync = args.value("vsync", s.vsync);
             s.vibration = args.value("vibration", s.vibration);
             s.stick_sensitivity = args.value("stick_sensitivity", s.stick_sensitivity);
             s.invert_stick_y = args.value("invert_stick_y", s.invert_stick_y);
             if (args.contains("colour_filter")) {
                 const auto* const names = std::begin(render::k_colour_filter_names);
                 const auto* const named = std::find(names, std::end(render::k_colour_filter_names), args["colour_filter"].get<std::string>());
                 if (named == std::end(render::k_colour_filter_names))
                     return CommandResult::failure("unknown colour_filter: " + args["colour_filter"].get<std::string>());
                 s.colour_filter = static_cast<render::ColourFilter>(named - names);
             }
             s.colour_filter_strength = args.value("colour_filter_strength", s.colour_filter_strength);
             s.subtitles = args.value("subtitles", s.subtitles);
             s.subtitle_size = args.value("subtitle_size", s.subtitle_size);
             s.subtitle_background = args.value("subtitle_background", s.subtitle_background);
             s.subtitle_names = args.value("subtitle_names", s.subtitle_names);
             s.run_toggle = args.value("run_toggle", s.run_toggle);
             state.menus->set_settings(s);
             return CommandResult::success(menu_json());
         }});

    add(registry,
        {"get_graphics",
         "The game's graphics level (render/graphics_quality.h): `level` (low, medium, high, ultra) in use, `auto` (true: "
         "picked for this PC as the program started, again whenever it starts on another; false: the player's own, kept), "
         "`applied` (laid over the frames now: a game always; the editor's play only a level picked by hand), `hardware` as found (`gpu`, `gpu_vendor`, "
         "`video_memory_gb`, `system_memory_gb`, `cpu_threads`, `screen` in pixels, `refresh_hz`, `mesh_shaders`), `recommended` for it, "
         "`checked` (on Auto: the game was played 10 minutes at the level and the card kept up; until then it is watched, and goes "
         "a level down where the card keeps the frames over their time for 20 s on end, at the next menu or loading screen or within 2 minutes: `lowered`), "
         "`by_gpu` (what the card alone holds at the screen's size), `gpu_score` (against an RTX 3060's 100, by the card's name: "
         "`gpu_known`, `gpu_matched`; else guessed from its memory), `integrated`, `laptop` and `why` (each reason, in words). "
         "High is the world's own render settings as authored (for an RTX 3060 at 1080p, 60 fps); Medium and Low only lower "
         "what frames cost (Medium leaves out multisampling, Low also screen reflections, contact shadows, shadows' soft edges and water's mirror), Ultra only raises it; every level draws at the screen's own size (no upscaling) and blends no "
         "frames. Give `hardware` (as returned: gpu, video_memory_gb, system_memory_gb, cpu_threads, screen, gpu_vendor, "
         "software) to see what would be picked for another PC: nothing changes.",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"properties",
               {{"hardware",
                 {{"type", "object"},
                  {"additionalProperties", false},
                  {"properties",
                   {{"gpu", {{"type", "string"}, {"maxLength", 256}}},
                    {"gpu_vendor", {{"type", "integer"}, {"minimum", 0}, {"maximum", 65535}}},
                    {"video_memory_gb", {{"type", "number"}, {"minimum", 0}, {"maximum", 1024}}},
                    {"system_memory_gb", {{"type", "number"}, {"minimum", 0}, {"maximum", 65536}}},
                    {"cpu_threads", {{"type", "integer"}, {"minimum", 0}, {"maximum", 4096}}},
                    {"screen", {{"type", "array"}, {"items", {{"type", "integer"}, {"minimum", 0}, {"maximum", 32768}}}, {"minItems", 2}, {"maxItems", 2}}},
                    {"refresh_hz", {{"type", "integer"}, {"minimum", 0}, {"maximum", 1000}}},
                    {"software", {{"type", "boolean"}}},
                    {"mesh_shaders", {{"type", "boolean"}}}}}}}}}},
         true,
         [&state, graphics_json, hardware_json, pick_json](const Json& args, CommandContext&) {
             if (state.menus == nullptr) return CommandResult::failure("the game's menus are not available");
             if (const auto h = args.find("hardware"); h != args.end()) {
                 render::Hardware hw;
                 constexpr double k_gib = static_cast<double>(1ull << 30);
                 hw.gpu = h->value("gpu", std::string());
                 hw.gpu_vendor = h->value("gpu_vendor", 0u);
                 hw.video_memory = static_cast<u64>(h->value("video_memory_gb", 0.0) * k_gib);
                 hw.system_memory = static_cast<u64>(h->value("system_memory_gb", 0.0) * k_gib);
                 hw.cpu_threads = h->value("cpu_threads", 0u);
                 if (const auto screen = h->find("screen"); screen != h->end()) {
                     hw.screen_width = (*screen)[0].get<u32>();
                     hw.screen_height = (*screen)[1].get<u32>();
                 }
                 hw.refresh_hz = h->value("refresh_hz", 0u);
                 hw.software = h->value("software", false);
                 hw.mesh_shaders = h->value("mesh_shaders", true);
                 Json out = pick_json(render::pick_graphics(hw));
                 out["hardware"] = hardware_json(hw);
                 out["hardware_key"] = render::hardware_key(hw);
                 return CommandResult::success(out);
             }
             return CommandResult::success(graphics_json());
         }});

    add(registry,
        {"set_graphics",
         "The game's graphics level, as the settings' Graphics page sets it (kept with the game's settings): `level` auto "
         "(picked for this PC now, and again whenever the game starts on another), or low, medium, high or ultra (the "
         "player's own, kept whatever the PC). At once. Returns get_graphics.",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"required", Json::array({"level"})},
              {"properties", {{"level", {{"type", "string"}, {"enum", Json::array({"auto", "low", "medium", "high", "ultra"})}}}}}},
         false,
         [&state, graphics_json](const Json& args, CommandContext&) {
             if (state.menus == nullptr) return CommandResult::failure("the game's menus are not available");
             const std::string level = args["level"].get<std::string>();
             if (level == "auto") {
                 state.menus->detect_graphics(state.menus->hardware(), true);
             } else {
                 GameMenus::Settings s = state.menus->settings();
                 s.graphics_auto = false;
                 s.graphics = render::graphics_quality_from_string(level).value_or(render::GraphicsQuality::high);
                 state.menus->set_settings(s);
                 state.menus->show_values();
             }
             return CommandResult::success(graphics_json());
         }});

    add(registry,
        {"set_player_keys",
         "The player's keys (Godot's InputMap; the Controls page sets them, clicking a key then pressing another): "
         "`move` (forward, back, left, right, run, jump, down, use) with `slot` 0, 1 or 2 (default 0; the third is a gamepad's button as the game makes it), or `bind` (a world bind's "
         "key as it was authored, get_key_binds), takes `key` (a key's name as bind_key takes them, or \"\" for none). "
         "No key does two things: what had `key` takes the key this one had (a swap), or the change is refused when it "
         "cannot (a bind takes no modifier, Esc is the menus'). Use alone may share its key with a bind, which runs while no use point is shown. `reset` true: every key back as the game made it. Kept "
         "with the game's settings (not the world: its binds keep the keys they were authored with). Returns get_menu.",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"properties",
               {{"move", {{"type", "string"}, {"enum", [] {
                              Json names = Json::array();
                              for (usize a = 0; a < k_player_actions; ++a) names.push_back(std::string(player_action_name(static_cast<PlayerAction>(a))));
                              return names;
                          }()}}},
                {"slot", {{"type", "integer"}, {"minimum", 0}, {"maximum", PlayerKeys::k_slots - 1}}},
                {"bind", {{"type", "string"}, {"minLength", 1}, {"maxLength", 16}}},
                {"key", {{"type", "string"}, {"maxLength", 16}}},
                {"reset", {{"type", "boolean"}}}}}},
         false,
         [&state, menu_json](const Json& args, CommandContext&) {
             if (state.menus == nullptr) return CommandResult::failure("the game's menus are not available");
             GameMenus::Settings s = state.menus->settings();
             const bool reset = args.value("reset", false);
             if (reset) {
                 if (args.contains("move") || args.contains("bind") || args.contains("key")) {
                     return CommandResult::failure("give `reset` alone");
                 }
                 s.keys = PlayerKeys::defaults();
                 state.menus->set_settings(s);
                 return CommandResult::success(menu_json());
             }
             if (args.contains("move") == args.contains("bind")) return CommandResult::failure("give `move` or `bind` (or `reset`)");
             if (!args.contains("key")) return CommandResult::failure("give `key` (\"\": none)");
             if (args.contains("slot") && !args.contains("move")) return CommandResult::failure("`slot` is a move's");
             const std::string name = args["key"].get<std::string>();
             platform::Key key = platform::Key::unknown;
             if (!name.empty()) {
                 const std::optional<platform::Key> k = key_from_name(name);
                 if (!k) return CommandResult::failure("no key is named '" + name + "' (as bind_key takes them: g, 1, f5, left, page_up, left_shift, ...)");
                 key = *k;
             }
             std::string why;
             if (args.contains("move")) {
                 const std::optional<PlayerAction> a = player_action_from_name(args["move"].get<std::string>());
                 if (!a) return CommandResult::failure("no such move");
                 why = s.keys.set_action(*a, args.value("slot", usize{0}), key, state.scene.key_binds);
             } else {
                 why = s.keys.set_bind(args["bind"].get<std::string>(), key, state.scene.key_binds);
             }
             if (!why.empty()) return CommandResult::failure(why);
             state.menus->set_settings(s);
             return CommandResult::success(menu_json());
         }});
}

} // namespace giant::editor