#include "game_menus.h"

#include "audio_state.h"
#include "checkpoint_state.h"

#include "photo_mode.h"

#include "editor_commands.h"
#include "far_ground.h"
#include "game_saves.h"
#include "key_binds.h"
#include "translations.h"
#include "game_ui.h"
#include "play_state.h"
#include "pose_bakes.h"
#include "scatter_placer.h"
#include "terrain_meshes.h"
#include "ground_relief.h"
#include "texture_library.h"
#include "world_streaming.h"

#include "giant/ai/json.h"
#include "giant/core/log.h"
#include "giant/core/text.h"
#include "giant/core/text_files.h"
#include "giant/platform/window.h"
#include "giant/save/slot.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <ctime>
#include <filesystem>
#include <initializer_list>
#include <system_error>

namespace giant::editor {

namespace {
bool same_place(const DVec3& a, const DVec3& b) { return a.x == b.x && a.y == b.y && a.z == b.z; }
} // namespace


namespace {

using Json = ai::Json;

constexpr int k_layer = 900; // over the game's own screens
constexpr const char* k_back = "#0b0e12b8";
constexpr const char* k_button = "#1d232be6";
constexpr const char* k_lit = "#3d4b5cff";

Json button(const std::string& id, const std::string& text, float width = 380.0f) {
    return {{"type", "button"}, {"id", id},         {"text", text},     {"size", {width, 54}}, {"align", "center"},
            {"font_size", 26},  {"background", k_button}, {"hover", k_lit}};
}

Json title(const std::string& text) {
    return {{"type", "text"}, {"text", text}, {"font_size", 44}, {"anchor", {0.5, 0}}, {"shadow", 2}};
}

Json menu_screen(const std::string& shown_by, Json column) {
    return {{"type", "panel"},
            {"visible", shown_by},
            {"background", k_back},
            {"children",
             {{{"type", "panel"}, {"anchor", {0.5, 0.5}}, {"layout", "column"}, {"gap", 14}, {"children", std::move(column)}}}}};
}

Json pause_screen() {
    return menu_screen("menu.pause", {title("{#menu.paused}"),
                                      {{"type", "panel"}, {"size", {0, 12}}},
                                      button("resume", "{#menu.resume}"),
                                      button("save", "{#menu.save_game}"),
                                      button("load", "{#menu.load_game}"),
                                      button("respawn", "{#menu.respawn}"),
                                      button("photo", "{#menu.photo}"),
                                      button("controls", "{#menu.controls}"),
                                      button("settings", "{#menu.settings}"),
                                      button("quit", "{menu.quit}")});
}

// What a menu says when something asked of it could not be done.
Json message(const std::string& value) {
    return {{"type", "text"},  {"text", "{" + value + "}"}, {"visible", value},      {"anchor", {0.5, 0}}, {"color", "#ffd27a"},
            {"font_size", 22}, {"wrap", true},              {"size", {720, 0}},      {"align", "center"}};
}

Json main_screen() {
    Json again = button("continue", "{#menu.continue}");
    again["visible"] = "menu.continue";
    return menu_screen("menu.main", {title("{menu.title}"),
                                     message("menu.message"),
                                     {{"type", "panel"}, {"size", {0, 12}}},
                                     std::move(again),
                                     button("new", "{#menu.new_game}"),
                                     button("load", "{#menu.load_game}"),
                                     button("controls", "{#menu.controls}"),
                                     button("settings", "{#menu.settings}"),
                                     button("quit", "{#menu.quit}")});
}

// Over everything while the world round the player comes in: nothing of the half-made world shows.
Json loading_screen() {
    return {{"type", "panel"},
            {"visible", "menu.loading"},
            {"background", "#07090cff"},
            {"children",
             {{{"type", "panel"},
               {"anchor", {0.5, 0.5}},
               {"layout", "column"},
               {"gap", 18},
               {"children",
                {title("{menu.title}"),
                 {{"type", "text"}, {"text", "{#menu.loading}"}, {"font_size", 26}, {"anchor", {0.5, 0}}},
                 {{"type", "bar"},
                  {"id", "progress"},
                  {"value", "loading.progress"},
                  {"max", 1},
                  {"size", {480, 10}},
                  {"anchor", {0.5, 0}},
                  {"background", k_button},
                  {"color", "#c9d4e0ff"}}}}}}}};
}

const char* screen_of(GameMenus::Menu menu) {
    switch (menu) {
    case GameMenus::Menu::pause: return "menu.pause";
    case GameMenus::Menu::saves: return "menu.saves";
    case GameMenus::Menu::settings: return "menu.settings";
    case GameMenus::Menu::main: return "menu.main";
    case GameMenus::Menu::loading: return "menu.loading";
    case GameMenus::Menu::controls: return "menu.controls";
    case GameMenus::Menu::access: return "menu.access";
    case GameMenus::Menu::graphics: return "menu.graphics";
    case GameMenus::Menu::screen: // (GameMenus::screen_now)
    case GameMenus::Menu::none: break;
    }
    return "";
}

Json saves_screen() {
    Json column = {title("{saves.title}"),
                   message("saves.message"),
                   {{"type", "text"},
                    {"text", "{#saves.none}"},
                    {"visible", "saves.empty"},
                    {"anchor", {0.5, 0}},
                    {"color", "#a0a8b0"},
                    {"font_size", 22}}};
    for (usize i = 0; i < GameMenus::k_rows; ++i) {
        const std::string n = "slot." + std::to_string(i);
        Json row = button(n, "{" + n + ".name}", 720.0f);
        row["align"] = "left";
        row["padding"] = 18;
        row["visible"] = n + ".shown";
        row["children"] = {{{"type", "text"},
                            {"text", "{" + n + ".info}"},
                            {"anchor", {1, 0.5}},
                            {"offset", {-18, 0}},
                            {"font_size", 20},
                            {"color", "#b8c0c8"}}};
        column.push_back(std::move(row));
    }
    Json fresh = button("new", "{#saves.new}", 720.0f);
    fresh["visible"] = "saves.new";
    column.push_back(std::move(fresh));
    column.push_back({{"type", "panel"}, {"size", {0, 8}}});
    column.push_back(button("back", "{#menu.back}"));
    return menu_screen("menu.saves", std::move(column));
}

Json setting_row(const std::string& id, const std::string& label, const std::string& value, float label_width = 260.0f, float value_width = 140.0f) {
    return {{"type", "panel"},
            {"layout", "row"},
            {"gap", 12},
            {"anchor", {0.5, 0}},
            {"children",
             {{{"type", "text"}, {"text", label}, {"size", {label_width, 54}}, {"font_size", 26}},
              button(id + ".down", "-", 64.0f),
              {{"type", "text"}, {"text", value}, {"size", {value_width, 54}}, {"font_size", 26}, {"align", "center"}},
              button(id + ".up", "+", 64.0f)}}};
}

// A setting that is on or off: its name, which it is, and a button that changes it.
Json toggle_row(const std::string& id, const std::string& label, const std::string& value, float label_width = 260.0f, float value_width = 128.0f) {
    return {{"type", "panel"},
            {"layout", "row"},
            {"gap", 12},
            {"anchor", {0.5, 0}},
            {"children",
             {{{"type", "text"}, {"text", label}, {"size", {label_width, 54}}, {"font_size", 26}},
              {{"type", "text"}, {"text", value}, {"size", {value_width, 54}}, {"font_size", 26}, {"align", "center"}},
              button(id + ".toggle", "{#menu.change}", 152.0f)}}};
}

Json settings_screen() {
    return menu_screen("menu.settings", {title("{#menu.settings}"),
                                         {{"type", "panel"}, {"size", {0, 12}}},
                                         setting_row("ui_scale", "{#settings.ui_scale_label}", "{settings.ui_scale:2}"),
                                         setting_row("volume", "{#settings.volume_label}", "{settings.volume}"),
                                         setting_row("fov", "{#settings.fov_label}", "{settings.fov:0}"),
                                         setting_row("look", "{#settings.look_label}", "{settings.look:2}"),
                                         setting_row("stick", "{#settings.stick_label}", "{settings.stick:2}"),
                                         toggle_row("invert", "{#settings.invert_label}", "{settings.invert}"),
                                         toggle_row("fullscreen", "{#settings.fullscreen_label}", "{settings.fullscreen}"),
                                         toggle_row("vsync", "{#settings.vsync_label}", "{settings.vsync}"),
                                         toggle_row("vibration", "{#settings.vibration_label}", "{settings.vibration}"),
                                         toggle_row("language", "{#settings.language_label}", "{settings.language}"),
                                         {{"type", "panel"}, {"size", {0, 8}}},
                                         button("graphics", "{#menu.graphics}"),
                                         button("access", "{#menu.access}"),
                                         button("back", "{#menu.back}")});
}

// The graphics level: Auto (picked for this PC) or one picked by hand, what the PC was found to
// have and what it is recommended, and Detect again. Opened from the settings, and back to them.
Json graphics_screen() {
    const auto line = [](const std::string& value, const char* colour) {
        return Json{{"type", "text"},  {"text", "{" + value + "}"}, {"visible", value}, {"anchor", {0.5, 0}}, {"color", colour},
                    {"font_size", 22}, {"wrap", true},              {"size", {720, 0}}, {"align", "center"}};
    };
    return menu_screen("menu.graphics", {title("{#menu.graphics}"),
                                         {{"type", "panel"}, {"size", {0, 12}}},
                                         setting_row("quality", "{#graphics.quality_label}", "{graphics.quality}", 260.0f, 240.0f),
                                         line("graphics.pc", "#b8c0c8"),
                                         line("graphics.note", "#ffd27a"),
                                         {{"type", "panel"}, {"size", {0, 8}}},
                                         button("detect", "{#graphics.detect}"),
                                         button("back", "{#menu.back}")});
}

// What helps a player see, read and press: opened from the settings, and back to them.
Json access_screen() {
    return menu_screen("menu.access", {title("{#menu.access}"),
                                       {{"type", "panel"}, {"size", {0, 12}}},
                                       toggle_row("filter", "{#access.filter_label}", "{access.filter}", 300.0f, 340.0f),
                                       setting_row("strength", "{#access.strength_label}", "{access.strength:0}%", 300.0f),
                                       toggle_row("subtitles", "{#access.subtitles_label}", "{access.subtitles}", 300.0f),
                                       setting_row("subtitle_size", "{#access.subtitle_size_label}", "{access.subtitle_size:2}", 300.0f),
                                       setting_row("subtitle_back", "{#access.subtitle_back_label}", "{access.subtitle_back:0}%", 300.0f),
                                       toggle_row("names", "{#access.names_label}", "{access.names}", 300.0f),
                                       toggle_row("run", "{#access.run_label}", "{access.run}", 300.0f),
                                       {{"type", "panel"}, {"size", {0, 8}}},
                                       button("back", "{#menu.back}")});
}

// One line of the Controls page: the keys, then what they do.
Json control_row(const std::string& keys, const std::string& what, const std::string& shown_by = {}) {
    Json row = {{"type", "panel"},
                {"layout", "row"},
                {"gap", 16},
                {"children",
                 {{{"type", "text"}, {"text", keys}, {"size", {150, 34}}, {"font_size", 21}, {"color", "#ffd27a"}},
                  {{"type", "text"}, {"text", what}, {"size", {420, 0}}, {"font_size", 21}, {"wrap", true}}}}};
    if (!shown_by.empty()) row["visible"] = shown_by;
    return row;
}

// A key on the Controls page: click it, then press the key it is to be.
Json key_button(const std::string& id, const std::string& text) {
    return {{"type", "button"}, {"id", id},         {"text", text},     {"size", {150, 34}}, {"align", "center"},
            {"font_size", 21},  {"background", k_button}, {"hover", k_lit}, {"color", "#ffd27a"}};
}

Json controls_heading(const std::string& text) {
    return {{"type", "text"}, {"text", text}, {"font_size", 24}, {"color", "#c9d4e0"}};
}

Json controls_screen() {
    Json own = Json::array({controls_heading("{#controls.moving}")});
    for (usize a = 0; a < k_player_actions; ++a) {
        const std::string name(player_action_name(static_cast<PlayerAction>(a)));
        Json row = {{"type", "panel"}, {"layout", "row"}, {"gap", 10}, {"children", Json::array()}};
        row["children"].push_back({{"type", "text"},
                                   {"text", "{#controls.move." + name + "}"},
                                   {"size", {250, 34}},
                                   {"font_size", 21},
                                   {"wrap", true}});
        for (usize slot = 0; slot < PlayerKeys::k_slots; ++slot) {
            const std::string id = "key." + name + "." + std::to_string(slot);
            row["children"].push_back(key_button(id, "{keys." + name + "." + std::to_string(slot) + "}"));
        }
        own.push_back(std::move(row));
    }
    own.push_back({{"type", "panel"}, {"size", {0, 6}}});
    own.push_back(control_row("{#controls.mouse}", "{#controls.mouse_what}"));
    own.push_back(control_row("{#controls.wheel}", "{#controls.wheel_what}"));
    own.push_back(control_row("{#controls.esc}", "{#controls.esc_what}"));
    Json bound = Json::array({controls_heading("{controls.title}")});
    for (usize i = 0; i < GameMenus::k_control_rows; ++i) {
        const std::string n = "controls." + std::to_string(i);
        bound.push_back({{"type", "panel"},
                         {"layout", "row"},
                         {"gap", 16},
                         {"visible", n + ".shown"},
                         {"children",
                          {key_button("bind." + std::to_string(i), "{" + n + ".keys}"),
                           {{"type", "text"}, {"text", "{" + n + ".what}"}, {"size", {420, 0}}, {"font_size", 21}, {"wrap", true}}}}});
    }
    bound.push_back({{"type", "text"}, {"text", "{controls.more}"}, {"visible", "controls.more"}, {"font_size", 19}, {"color", "#a0a8b0"}});
    return menu_screen("menu.controls",
                       {title("{#menu.controls}"),
                        {{"type", "panel"}, {"size", {0, 8}}},
                        {{"type", "panel"},
                         {"layout", "row"},
                         {"gap", 48},
                         {"anchor", {0.5, 0}},
                         {"children",
                          {{{"type", "panel"}, {"layout", "column"}, {"gap", 4}, {"children", std::move(own)}},
                           {{"type", "panel"}, {"layout", "column"}, {"gap", 4}, {"children", std::move(bound)}}}}},
                        {{"type", "text"},
                         {"text", "{controls.message}"},
                         {"visible", "controls.message"},
                         {"font_size", 22},
                         {"color", "#ffd27a"},
                         {"anchor", {0.5, 0}}},
                        {{"type", "panel"}, {"size", {0, 8}}},
                        {{"type", "panel"},
                         {"layout", "row"},
                         {"gap", 16},
                         {"anchor", {0.5, 0}},
                         {"children", {button("reset", "{#controls.reset}", 260.0f), button("back", "{#menu.back}", 260.0f)}}}});
}

// A string with its parts put in ({what}, {key}, {other}, {n}...), in one pass: what a part puts in is not looked
// through again. At most 4096 bytes, cut at a character's start.
std::string with_parts(std::string_view text, std::initializer_list<std::pair<std::string_view, std::string>> parts) {
    constexpr usize k_most = 4096;
    std::string out;
    usize at = 0;
    while (at < text.size() && out.size() < k_most) {
        bool put = false;
        if (text[at] == '{') {
            for (const auto& [name, value] : parts) {
                if (text.size() - at >= name.size() + 2 && text.substr(at + 1, name.size()) == name && text[at + 1 + name.size()] == '}') {
                    out += value;
                    at += name.size() + 2;
                    put = true;
                    break;
                }
            }
        }
        if (!put) out += text[at++];
    }
    if (out.size() > k_most) {
        usize cut = k_most;
        while (cut > 0 && (static_cast<unsigned char>(out[cut]) & 0xC0u) == 0x80u) --cut;
        out.resize(cut);
    }
    return out;
}

std::string when(i64 unix_seconds) {
    if (unix_seconds <= 0) return "?";
    const std::time_t t = static_cast<std::time_t>(unix_seconds);
    std::tm tm{};
#ifdef _WIN32
    if (localtime_s(&tm, &t) != 0) return "?";
#else
    if (localtime_r(&t, &tm) == nullptr) return "?";
#endif
    char buffer[32];
    if (std::strftime(buffer, sizeof(buffer), "%Y-%m-%d %H:%M", &tm) == 0) return "?";
    return buffer;
}

// How long a game was played, in the language's words.
std::string played(const ui::Values* values, double seconds) {
    if (!std::isfinite(seconds) || seconds < 0.0) seconds = 0.0;
    const i64 minutes = static_cast<i64>(std::min(seconds / 60.0, 1e15));
    if (minutes < 60) return with_parts(said(values, "saves.played_min"), {{"n", std::to_string(minutes)}});
    const i64 m = minutes % 60;
    return with_parts(said(values, "saves.played_h"), {{"h", std::to_string(minutes / 60)}, {"m", (m < 10 ? "0" : "") + std::to_string(m)}});
}

// N of "save-N" (1 to 999999999), else 0.
i64 save_number(const std::string& name) {
    if (!name.starts_with("save-") || name.size() < 6 || name.size() > 14) return 0;
    i64 n = 0;
    for (usize i = 5; i < name.size(); ++i) {
        if (name[i] < '0' || name[i] > '9') return 0;
        n = n * 10 + (name[i] - '0');
    }
    return n <= 999999999 ? n : 0;
}

} // namespace

const char* GameMenus::to_string(Menu menu) {
    switch (menu) {
    case Menu::none: return "none";
    case Menu::pause: return "pause";
    case Menu::saves: return "saves";
    case Menu::settings: return "settings";
    case Menu::main: return "main";
    case Menu::loading: return "loading";
    case Menu::controls: return "controls";
    case Menu::access: return "access";
    case Menu::graphics: return "graphics";
    case Menu::screen: return "screen";
    }
    return "none";
}

namespace {

// A key as the player reads it: the language's `key.<name>` string when it has one ("key.space": "Espace"), else its
// name with capitals.
std::string key_text(const ui::Values* values, platform::Key key) {
    const std::string_view n = key_name(key);
    if (n.empty()) return "-";
    if (values != nullptr) {
        if (const std::string* s = values->string("key." + std::string(n))) return *s;
    }
    return GameMenus::key_shown(n);
}

std::string keys_shown(const ui::Values* values, std::initializer_list<platform::Key> keys) {
    std::string out;
    for (const platform::Key k : keys) {
        if (key_name(k).empty()) continue;
        if (!out.empty()) out += " / ";
        out += key_text(values, k);
    }
    return out.empty() ? std::string("-") : out;
}

// A bind's label: "{#key}" in it is the language's string, as in a toast.
std::string label_text(const ui::Values* values, const std::string& label) {
    return values != nullptr && label.find("{#") != std::string::npos ? ui::fill_text(label, *values) : label;
}

} // namespace

std::vector<GameMenus::Control> GameMenus::player_controls() const {
    const ui::Values* v = ui_values();
    std::vector<Control> list = {{said(v, "controls.mouse"), said(v, "controls.mouse_what"), {}}};
    for (usize a = 0; a < k_player_actions; ++a) {
        const auto& k = m_settings.keys.actions[a];
        const std::string name(player_action_name(static_cast<PlayerAction>(a)));
        list.push_back({keys_shown(v, {k[0], k[1]}), said(v, "controls.move." + name), name});
    }
    list.push_back({said(v, "controls.wheel"), said(v, "controls.wheel_what"), {}});
    list.push_back({said(v, "controls.esc"), said(v, "controls.esc_what"), {}});
    return list;
}

std::string GameMenus::key_shown(std::string_view name) {
    std::string out;
    bool word_start = true;
    for (const char ch : name) {
        if (ch == '_') {
            out += ' ';
            word_start = true;
            continue;
        }
        // (One letter, or a word's first: upper case. "f1" is "F1".)
        const bool upper = word_start || name.size() == 1 || (name.size() <= 3 && name[0] == 'f');
        out += upper && ch >= 'a' && ch <= 'z' ? static_cast<char>(ch - 'a' + 'A') : ch;
        word_start = false;
    }
    return out;
}

std::vector<GameMenus::Control> GameMenus::bound_controls() const {
    std::vector<Control> out;
    const ui::Values* values = ui_values();
    for (const world::KeyBind& b : m_state.scene.key_binds) {
        // (Not one a file had that does not run: key_bind_refusal.)
        if (b.label.empty() || !key_bind_refusal(b).empty()) continue;
        // (By key as authored, as the scene keeps them; shown with the key it is pressed with now: none when a move took it.)
        const platform::Key k = m_settings.keys.bind_of(m_settings.keys.bind_key(b.key), m_state.scene.key_binds) == &b
                                    ? m_settings.keys.bind_key(b.key)
                                    : platform::Key::unknown;
        out.push_back({keys_shown(values, {k}), label_text(values, b.label), b.key});
    }
    return out;
}

GameMenus::GameMenus(EditorState& state) : m_state(state) {
    load_screens();
    set_settings(m_settings);
}

GameMenus::~GameMenus() { m_jobs.wait(m_group); }

void GameMenus::wait() {
    m_jobs.wait(m_group);
    take_read();
}

void GameMenus::load_screens() {
    if (m_state.game_ui == nullptr) return;
    for (const auto& [name, screen] : {std::pair{"menu.pause", pause_screen()}, std::pair{"menu.saves", saves_screen()},
                                       std::pair{"menu.settings", settings_screen()}, std::pair{"menu.main", main_screen()},
                                       std::pair{"menu.loading", loading_screen()}, std::pair{"menu.controls", controls_screen()},
                                       std::pair{"menu.access", access_screen()}, std::pair{"menu.graphics", graphics_screen()}}) {
        std::string error;
        // (The loading screen over every screen a game may load: nothing of the half-made world shows.)
        const int layer = std::string_view(name) == "menu.loading" ? GameUi::k_top_layer : k_layer;
        if (!m_state.game_ui->load_screen(name, screen.dump(), layer, error))
            log_error("editor", std::string("the game's menu ") + name + ": " + error);
        else
            m_state.game_ui->fit_to_window(name); // (UI scale 2 on a small window: the page smaller, not cut off)
    }
    show_values();
}

GameMenus::Settings GameMenus::clamped(const Settings& s) {
    const auto pick = [](float v, float lo, float hi, float otherwise) { return std::isfinite(v) ? std::clamp(v, lo, hi) : otherwise; };
    Settings out = s;
    out.ui_scale = pick(s.ui_scale, 0.5f, 2.0f, 1.0f);
    out.fov_degrees = pick(s.fov_degrees, 40.0f, 110.0f, 70.0f);
    out.volume = pick(s.volume, 0.0f, 1.0f, 1.0f);
    out.look_sensitivity = pick(s.look_sensitivity, 0.25f, 4.0f, 1.0f);
    out.stick_sensitivity = pick(s.stick_sensitivity, 0.25f, 4.0f, 1.0f);
    if (static_cast<u32>(s.colour_filter) >= render::k_colour_filter_count) out.colour_filter = render::ColourFilter::none;
    out.colour_filter_strength = pick(s.colour_filter_strength, 0.1f, 1.0f, 1.0f);
    out.subtitle_size = pick(s.subtitle_size, 0.5f, 2.0f, 1.0f);
    out.subtitle_background = pick(s.subtitle_background, 0.0f, 1.0f, 0.6f);
    if (!out.language.empty() && !world::language_code_problem(out.language).empty()) out.language.clear();
    out.keys = s.keys.cleaned();
    if (static_cast<u32>(s.graphics) >= render::k_graphics_quality_count) out.graphics = render::GraphicsQuality::high;
    if (!out.graphics_auto) out.graphics_checked = 0; // (a level by hand is not watched)
    if (out.graphics_picked_for.size() > k_most_hardware_key) out.graphics_picked_for.clear(); // (picked again)
    if (s.window_width == 0 || s.window_height == 0) { // (none kept: as the program makes it)
        out.window_width = 0;
        out.window_height = 0;
    } else {
        out.window_width = std::clamp<u32>(s.window_width, 320, 7680);
        out.window_height = std::clamp<u32>(s.window_height, 240, 4320);
    }
    return out;
}

void GameMenus::lay_colour_filter(render::RenderSettings& onto, const Settings& settings) {
    if (settings.colour_filter == render::ColourFilter::none) return;
    onto.colour_filter = settings.colour_filter;
    onto.colour_filter_strength = settings.colour_filter_strength;
}

void GameMenus::set_settings(const Settings& s) {
    const bool was_fullscreen = m_settings.fullscreen;
    const PlayerKeys keys_were = m_settings.keys;
    m_settings = clamped(s);
    // (A game's window: the editor's own is left as it is, the setting only shown there.)
    if (m_settings.fullscreen != was_fullscreen && m_state.game_mode && m_state.window != nullptr &&
        !m_state.window->request_fullscreen(m_settings.fullscreen))
        m_settings.fullscreen = was_fullscreen; // (the OS would not: the setting says what the window is)
    if (m_state.game_ui != nullptr) {
        m_state.game_ui->ui_scale = m_settings.ui_scale;
        m_state.game_ui->subtitles = {m_settings.subtitles, m_settings.subtitle_size, m_settings.subtitle_names, m_settings.subtitle_background};
    }
    if (m_state.play != nullptr) {
        m_state.play->run_toggles = m_settings.run_toggle;
        m_state.play->look_sensitivity = m_settings.look_sensitivity;
        m_state.play->stick_sensitivity = m_settings.stick_sensitivity;
        m_state.play->stick_inverted = m_settings.invert_stick_y;
    }
    if (m_state.play != nullptr && !(m_settings.keys == m_state.play->keys)) {
        m_state.play->keys = m_settings.keys;
        if (!(keys_were == m_settings.keys)) m_state.play->release_keys(); // (none held by a key it no longer is)
    }
    if (m_state.key_binds != nullptr) m_state.key_binds->keys = m_settings.keys;
    if (m_state.play != nullptr && m_state.play->playing()) m_state.camera.vertical_fov_degrees = m_settings.fov_degrees;
    if (m_state.audio != nullptr) m_state.audio->set_player_volume(m_settings.volume);
    show_values();
    if (!(m_settings == m_written)) write_later();
}

void GameMenus::keep_in(std::string file) {
    m_jobs.wait(m_group); // (nothing still on its way to the last file)
    m_file = std::move(file);
    m_written = m_settings;
    const std::lock_guard lock(m_keeper->mutex);
    m_keeper->text.reset();
    m_keeper->failed = false;
}

void GameMenus::note_window(u32 width, u32 height) {
    if (m_settings.fullscreen || width == 0 || height == 0) return;
    m_settings.window_width = std::clamp<u32>(width, 320, 7680);
    m_settings.window_height = std::clamp<u32>(height, 240, 4320);
}

namespace {

bool write_settings(const std::string& file, const std::string& text) {
    std::error_code ec;
    const std::filesystem::path path = path_from_utf8(file);
    if (path.has_parent_path()) std::filesystem::create_directories(path.parent_path(), ec); // (the first run: no folder yet)
    if (write_text_file(path, text)) return true;
    log_warning("game", "the settings could not be written to " + file);
    return false;
}

} // namespace

void GameMenus::write_later() {
    if (m_file.empty()) return;
    // (A window dragged to another size is no change of the person's to write for: `store` writes it.)
    Settings but_window = m_settings;
    but_window.window_width = m_written.window_width;
    but_window.window_height = m_written.window_height;
    if (but_window == m_written) return;
    m_written = m_settings;
    // On a job (no wait on the disk on the frame). Each job writes the newest text asked for, under
    // the keeper's lock: a thread waiting on the group runs jobs too, beside the jobs' own thread.
    {
        const std::lock_guard lock(m_keeper->mutex);
        m_keeper->text = settings_text(m_settings);
    }
    m_jobs.submit(m_group, [file = m_file, keeper = m_keeper] {
        const std::lock_guard lock(keeper->mutex);
        if (!keeper->text) return; // (a job before this one wrote it)
        const std::string text = std::move(*keeper->text);
        keeper->text.reset();
        keeper->failed = !write_settings(file, text);
    });
}

bool GameMenus::store() {
    m_jobs.wait(m_group);
    take_read();
    if (m_file.empty()) return true;
    const std::lock_guard lock(m_keeper->mutex); // (no job is left: the lock is for the rule, not a wait)
    if (m_settings == m_written && !m_keeper->failed) return true;
    m_written = m_settings;
    m_keeper->failed = !write_settings(m_file, settings_text(m_settings));
    return !m_keeper->failed;
}

namespace {

// The moves' keys: {"forward": ["w", ""], ...} ("": none).
Json keys_json(const PlayerKeys& keys) {
    Json out = Json::object();
    for (usize a = 0; a < k_player_actions; ++a) {
        Json list = Json::array();
        for (const platform::Key k : keys.actions[a]) list.push_back(std::string(key_name(k)));
        out[std::string(player_action_name(static_cast<PlayerAction>(a)))] = std::move(list);
    }
    return out;
}

// The binds moved: {"g": "h", ...} (the key as authored: the key it is pressed with; "": none).
Json moved_json(const PlayerKeys& keys) {
    Json out = Json::object();
    for (const PlayerKeys::Moved& m : keys.moved) out[m.from] = std::string(key_name(m.to));
    return out;
}

} // namespace

std::string settings_text(const GameMenus::Settings& s) {
    // By hand: a key a line in this order, numbers as a person would write them (1.1, not the float's 1.100000023841858).
    const auto number = [](float v) { return Json(std::round(static_cast<double>(v) * 1000.0) / 1000.0).dump(); };
    const auto flag = [](bool v) { return std::string(v ? "true" : "false"); };
    return "{\n  \"ui_scale\": " + number(s.ui_scale) + ",\n  \"fov\": " + number(s.fov_degrees) + (s.volume == 1.0f ? std::string() : ",\n  \"volume\": " + number(s.volume)) + ",\n  \"look_sensitivity\": " +
           number(s.look_sensitivity) + ",\n  \"fullscreen\": " + flag(s.fullscreen) + ",\n  \"vsync\": " + flag(s.vsync) + ",\n  \"vibration\": " + flag(s.vibration) +
           (s.stick_sensitivity == 1.0f ? std::string() : ",\n  \"stick_sensitivity\": " + number(s.stick_sensitivity)) +
           (s.invert_stick_y ? std::string(",\n  \"invert_stick_y\": true") : std::string()) +
           // (The Accessibility page's only where the player changed them.)
           (s.colour_filter == render::ColourFilter::none
                ? std::string()
                : ",\n  \"colour_filter\": \"" + std::string(render::k_colour_filter_names[static_cast<u32>(s.colour_filter) % render::k_colour_filter_count]) + "\"") +
           (s.colour_filter_strength == 1.0f ? std::string() : ",\n  \"colour_filter_strength\": " + number(s.colour_filter_strength)) +
           (s.subtitles ? std::string() : std::string(",\n  \"subtitles\": false")) +
           (s.subtitle_size == 1.0f ? std::string() : ",\n  \"subtitle_size\": " + number(s.subtitle_size)) +
           (s.subtitle_background == 0.6f ? std::string() : ",\n  \"subtitle_background\": " + number(s.subtitle_background)) +
           (s.subtitle_names ? std::string() : std::string(",\n  \"subtitle_names\": false")) +
           (s.run_toggle ? std::string(",\n  \"run_toggle\": true") : std::string()) +
           ",\n  \"window\": [" + std::to_string(s.window_width) + ", " + std::to_string(s.window_height) + "]" +
           (s.language.empty() ? std::string() : ",\n  \"language\": " + Json(s.language).dump()) +
           // (The keys only when the player changed them: a file of a game whose keys are as it made them says nothing of them.)
           (s.keys.actions == PlayerKeys::defaults().actions ? std::string() : ",\n  \"keys\": " + keys_json(s.keys).dump()) +
           (s.keys.moved.empty() ? std::string() : ",\n  \"moved_keys\": " + moved_json(s.keys).dump()) +
           // (Auto, and the level picked for the hardware it names; or the player's own level. Nothing before
           // a level was picked: Auto, picked when the game starts.)
           (s.graphics_auto && s.graphics_picked_for.empty()
                ? std::string()
                : ",\n  \"graphics\": " +
                      Json{{"auto", s.graphics_auto}, {"level", render::to_string(s.graphics)}, {"picked_for", s.graphics_picked_for}, {"checked", s.graphics_checked}}.dump()) +
           "\n}\n";
}

GameMenus::Settings settings_from_text(std::string_view text, std::vector<std::string>& problems) {
    GameMenus::Settings s;
    const Json json = Json::parse(text, nullptr, false);
    if (!json.is_object()) {
        problems.emplace_back("not a JSON object");
        return s;
    }
    const auto number = [&](const char* key, float& out) {
        const auto found = json.find(key);
        if (found == json.end()) return;
        if (found->is_number()) {
            // (Beyond what a float holds: its nearest end, not a number that is none.)
            out = static_cast<float>(std::clamp(found->get<double>(), -1.0e9, 1.0e9));
        } else {
            problems.emplace_back(std::string(key) + " is not a number");
        }
    };
    const auto boolean = [&](const char* key, bool& out) {
        const auto found = json.find(key);
        if (found == json.end()) return;
        if (found->is_boolean()) {
            out = found->get<bool>();
        } else {
            problems.emplace_back(std::string(key) + " is not true or false");
        }
    };
    number("ui_scale", s.ui_scale);
    number("fov", s.fov_degrees);
    number("volume", s.volume);
    number("look_sensitivity", s.look_sensitivity);
    boolean("fullscreen", s.fullscreen);
    boolean("vsync", s.vsync);
    boolean("vibration", s.vibration);
    boolean("invert_stick_y", s.invert_stick_y);
    number("stick_sensitivity", s.stick_sensitivity);
    if (const auto filter = json.find("colour_filter"); filter != json.end()) {
        const auto* const names = std::begin(render::k_colour_filter_names);
        const auto* const named = filter->is_string() ? std::find(names, std::end(render::k_colour_filter_names), filter->get<std::string>())
                                                      : std::end(render::k_colour_filter_names);
        if (named != std::end(render::k_colour_filter_names))
            s.colour_filter = static_cast<render::ColourFilter>(named - names);
        else
            problems.emplace_back("colour_filter is not a filter's name");
    }
    number("colour_filter_strength", s.colour_filter_strength);
    boolean("subtitles", s.subtitles);
    number("subtitle_size", s.subtitle_size);
    number("subtitle_background", s.subtitle_background);
    boolean("subtitle_names", s.subtitle_names);
    boolean("run_toggle", s.run_toggle);
    // (None: a file from before the Graphics page, or a first start: Auto, picked when the game starts.)
    if (const auto graphics = json.find("graphics"); graphics != json.end()) {
        const auto level = graphics->is_object() ? graphics->find("level") : graphics->end();
        const std::optional<render::GraphicsQuality> named = graphics->is_object() && level != graphics->end() && level->is_string()
                                                                 ? render::graphics_quality_from_string(level->get<std::string>())
                                                                 : std::nullopt;
        const auto is_auto = graphics->is_object() ? graphics->find("auto") : graphics->end();
        const auto picked_for = graphics->is_object() ? graphics->find("picked_for") : graphics->end();
        if (!named || is_auto == graphics->end() || !is_auto->is_boolean() || (picked_for != graphics->end() && !picked_for->is_string())) {
            problems.emplace_back("graphics is not {\"auto\": true or false, \"level\": low, medium, high or ultra}: Auto, picked again");
        } else {
            s.graphics_auto = is_auto->get<bool>();
            s.graphics = *named;
            // (Not there, or no count of pixels: the game watches again, no harm done.)
            if (const auto checked = graphics->find("checked"); checked != graphics->end() && checked->is_number_unsigned())
                s.graphics_checked = static_cast<u32>(std::min<u64>(checked->get<u64>(), 0xffffffffu));
            if (picked_for != graphics->end()) s.graphics_picked_for = picked_for->get<std::string>().substr(0, GameMenus::k_most_hardware_key + 1);
        }
    }
    if (const auto language = json.find("language"); language != json.end()) {
        if (language->is_string() && (language->get<std::string>().empty() || world::language_code_problem(language->get<std::string>()).empty()))
            s.language = language->get<std::string>();
        else
            problems.emplace_back("language is not a language's code");
    }
    if (const auto window = json.find("window"); window != json.end()) {
        const auto whole = [](const Json& v) { return v.is_number_unsigned() && v.get<u64>() <= 100000; };
        if (window->is_array() && window->size() == 2 && whole((*window)[0]) && whole((*window)[1])) {
            s.window_width = (*window)[0].get<u32>();
            s.window_height = (*window)[1].get<u32>();
        } else {
            problems.emplace_back("window is not [width, height]");
        }
    }
    // The keys: a move left out keeps its keys as the game made them; a name that is no key's is said and none.
    const auto key_of = [&](const Json& v, const std::string& where) {
        if (!v.is_string()) {
            problems.emplace_back(where + " is not a key's name");
            return platform::Key::unknown;
        }
        const std::string n = v.get<std::string>();
        if (n.empty()) return platform::Key::unknown;
        const std::optional<platform::Key> k = key_from_name(n);
        if (!k) problems.emplace_back(where + ": no key is named '" + n.substr(0, 32) + "'");
        return k.value_or(platform::Key::unknown);
    };
    if (const auto keys = json.find("keys"); keys != json.end()) {
        if (!keys->is_object()) {
            problems.emplace_back("keys is not an object");
        } else {
            // (A file from before the use move, read below: where one of its moves has a key use is made
            // with, use takes the first free one of a few, so it is never left without a key unsaid.)
            const bool no_use = !keys->contains(std::string(player_action_name(PlayerAction::use)));
            for (const auto& [name, list] : keys->items()) {
                const std::optional<PlayerAction> a = player_action_from_name(name);
                if (!a) {
                    problems.emplace_back("keys: no move is named '" + name.substr(0, 32) + "'");
                    continue;
                }
                if (!list.is_array() || list.empty() || list.size() > PlayerKeys::k_slots) {
                    problems.emplace_back("keys." + name + " is not a list of 1 to 3 keys");
                    continue;
                }
                // (A list of one or two: a file from before gamepads. Its third key, the pad's, stays as the game makes it.)
                auto& slots = s.keys.actions[static_cast<usize>(*a)];
                const platform::Key pad = slots[PlayerKeys::k_slots - 1];
                slots = {};
                if (list.size() < PlayerKeys::k_slots) slots[PlayerKeys::k_slots - 1] = pad;
                for (usize i = 0; i < list.size(); ++i) slots[i] = key_of(list[i], "keys." + name);
            }
            if (no_use) {
                auto& use = s.keys.actions[static_cast<usize>(PlayerAction::use)];
                const auto taken = [&](platform::Key k) {
                    const auto move = s.keys.action_of(k);
                    return move && *move != PlayerAction::use;
                };
                const auto free_of = [&](std::initializer_list<platform::Key> from) {
                    for (const platform::Key k : from)
                        if (!taken(k) && std::find(use.begin(), use.end(), k) == use.end()) return k;
                    return platform::Key::unknown;
                };
                for (platform::Key& k : use) {
                    if (k == platform::Key::unknown || !taken(k)) continue;
                    k = platform::Key::unknown; // (the older move keeps it)
                }
                if (use[0] == platform::Key::unknown && use[1] == platform::Key::unknown) {
                    use[0] = free_of({platform::Key::e, platform::Key::f, platform::Key::r, platform::Key::t, platform::Key::g});
                }
                if (use[PlayerKeys::k_slots - 1] == platform::Key::unknown) {
                    use[PlayerKeys::k_slots - 1] = free_of({platform::Key::pad_x, platform::Key::pad_y, platform::Key::pad_right_shoulder});
                }
            }
        }
    }
    if (const auto moved = json.find("moved_keys"); moved != json.end()) {
        if (!moved->is_object()) {
            problems.emplace_back("moved_keys is not an object");
        } else {
            for (const auto& [from, to] : moved->items()) {
                if (s.keys.moved.size() >= PlayerKeys::k_most_moved) {
                    problems.emplace_back("moved_keys: more than " + std::to_string(PlayerKeys::k_most_moved));
                    break;
                }
                if (!key_from_name(from)) {
                    problems.emplace_back("moved_keys: no key is named '" + from.substr(0, 32) + "'");
                    continue;
                }
                s.keys.moved.push_back({from, key_of(to, "moved_keys." + from)});
            }
        }
    }
    return GameMenus::clamped(s);
}

bool GameMenus::paused() const { return m_menu != Menu::none && m_state.play != nullptr && m_state.play->playing(); }

void GameMenus::open(Menu menu, bool saving) {
    if (menu == Menu::main && !m_state.game_mode) menu = Menu::none; // (the editor has none: its Quit would end the program)
    if (menu == Menu::loading && !m_arriving.on) menu = Menu::none;   // (the menus' own to show: nothing else would end it)
    if (menu != Menu::none && m_menu == Menu::none && m_state.play != nullptr) m_state.play->release_keys();
    if (!m_own.empty() && m_state.game_ui != nullptr) m_state.game_ui->values.set("menu.open." + m_own, false);
    m_own.clear();
    m_menu = menu;
    m_saving = saving;
    m_message_key.clear();
    m_message.clear();
    m_listening.reset();
    m_controls_message.clear();
    m_controls_said.reset();
    m_notice.clear();
    m_notice_says.clear();
    m_notice_why.clear();
    m_reading = false;
    ++m_read_id; // (a read still under way for an earlier opening is dropped)
    // No focus kept from the last time (Enter must not press what was left focused).
    if (m_state.game_ui != nullptr && menu != Menu::none) m_state.game_ui->focus(screen_of(menu), {});
    if (menu == Menu::saves || menu == Menu::main) read_slots(); // (the main menu's Continue is the newest of them)
    show_values(); // (shown from the next layout: Down or Tab then focuses its first button)
}

std::string GameMenus::screen_now() const { return m_menu == Menu::screen ? m_own : std::string(screen_of(m_menu)); }

std::string GameMenus::open_screen(const std::string& screen, bool closable) {
    if (m_state.game_ui == nullptr || m_state.game_ui->screen(screen) == nullptr) return "no screen \"" + screen + "\"";
    if (screen.starts_with("menu.")) return "the engine's own menus are opened by `menu`";
    if (m_arriving.on || m_menu == Menu::main || (m_state.game_mode && (m_state.play == nullptr || !m_state.play->playing())))
        return "the game is not being played yet (the main menu or the loading screen stands)";
    open(Menu::none);
    if (m_state.play != nullptr) m_state.play->release_keys();
    m_menu = Menu::screen;
    m_own = screen;
    m_own_closes = closable;
    m_state.game_ui->values.set("menu.open." + screen, true);
    m_state.game_ui->focus(screen, {});
    show_values();
    return {};
}

void GameMenus::read_slots() {
    m_slots.clear();
    m_names.clear();
    m_newest.clear();
    if (m_state.saves == nullptr || m_state.world == nullptr) {
        say("saves.no_world");
        return;
    }
    const std::filesystem::path root = GameSaves::root(m_state);
    if (root.empty()) {
        say("saves.no_world");
        return;
    }
    const u64 hash = GameSaves::world_identity(*m_state.world);
    const std::string world_name = m_state.world->folder().filename().string(); // (as a save names its world)
    m_reading = true;
    say("saves.reading");
    // On a job: every slot's manifest opened (no wait on the disk on the frame).
    m_jobs.submit(m_group, [this, root, hash, world_name, saving = m_saving, id = m_read_id] {
        struct Row {
            Slot slot;
            i64 saved = 0;
        };
        Read read;
        read.id = id;
        std::vector<Row> rows;
        for (const save::Listed& l : save::list_slots(root)) {
            read.names.push_back(l.name);
            if (saving && l.name == GameSaves::k_autosave_slot) continue; // (the autosave's own)
            Row r;
            r.slot.name = l.name;
            if (!l.opened.error.empty()) {
                r.slot.readable = false;
            } else {
                const save::Manifest& m = l.opened.manifest;
                r.saved = m.saved_unix;
                r.slot.of_this_world = m.world_hash == hash && m.world_name == world_name; // (what a load asks of it)
                r.slot.saved_unix = m.saved_unix; // (its line is made where the language is known: slot_info)
                r.slot.play_seconds = m.play_seconds;
            }
            rows.push_back(std::move(r));
        }
        std::stable_sort(rows.begin(), rows.end(), [](const Row& a, const Row& b) { return a.saved > b.saved; });
        for (Row& r : rows) {
            if (read.newest.empty() && r.slot.readable && r.slot.of_this_world) read.newest = r.slot.name;
            if (read.slots.size() < k_rows) read.slots.push_back(std::move(r.slot));
        }
        const std::lock_guard lock(m_read_mutex);
        if (!m_read || m_read->id <= read.id) m_read = std::move(read); // (the newest opening's kept)
    });
}

void GameMenus::take_read() {
    std::optional<Read> read;
    {
        const std::lock_guard lock(m_read_mutex);
        read.swap(m_read);
    }
    if (!read || !m_reading || read->id != m_read_id) return;
    m_reading = false;
    m_slots = std::move(read->slots);
    for (Slot& slot : m_slots) slot.info = slot_info(ui_values(), slot);
    m_names = std::move(read->names);
    m_newest = std::move(read->newest);
    m_message_key.clear();
    m_message = std::move(read->message);
    show_values();
}

void GameMenus::say(std::string key) {
    m_message = said(ui_values(), key);
    m_message_key = std::move(key);
}

ui::Values* GameMenus::ui_values() const { return m_state.game_ui != nullptr ? &m_state.game_ui->values : nullptr; }

std::string GameMenus::language_shown() const {
    const std::vector<world::Language>& list = m_state.scene.languages;
    if (list.empty()) return "English"; // (the engine's own: the world has none)
    const world::Language* in_use = &list.front();
    for (const world::Language& l : list)
        if (l.code == m_settings.language) in_use = &l;
    return in_use->name.empty() ? in_use->code : in_use->name;
}

std::string GameMenus::next_language() const {
    const std::vector<world::Language>& list = m_state.scene.languages;
    if (list.empty()) return m_settings.language;
    usize at = 0;
    for (usize i = 0; i < list.size(); ++i)
        if (list[i].code == m_settings.language) at = i;
    return list[(at + 1) % list.size()].code;
}

void GameMenus::show_values() {
    if (m_state.game_ui == nullptr) return;
    ui::Values& v = m_state.game_ui->values;
    m_strings_shown = v.strings();
    m_languages_shown = {m_state.scene_generation, m_state.scene.languages_revision};
    if (!m_message_key.empty()) m_message = said(&v, m_message_key); // (in the language as it is now)
    v.set("menu.pause", m_menu == Menu::pause);
    v.set("menu.saves", m_menu == Menu::saves);
    v.set("menu.settings", m_menu == Menu::settings);
    v.set("menu.main", m_menu == Menu::main);
    v.set("menu.loading", m_menu == Menu::loading);
    v.set("menu.controls", m_menu == Menu::controls);
    v.set("menu.access", m_menu == Menu::access);
    v.set("menu.graphics", m_menu == Menu::graphics);
    // The Controls page: the world's labelled keys as they are when it opens (and as values are set again).
    {
        const std::vector<Control> bound = m_menu == Menu::controls ? bound_controls() : std::vector<Control>{};
        m_controls_shown = m_menu == Menu::controls ? m_state.scene.key_binds : std::vector<world::KeyBind>{};
        v.set("controls.title", bound.empty() ? std::string() : said(&v, "controls.this_game"));
        for (usize i = 0; i < k_control_rows; ++i) {
            const std::string n = "controls." + std::to_string(i);
            const bool shown = i < bound.size();
            v.set(n + ".shown", shown);
            v.set(n + ".keys", shown ? bound[i].keys : std::string());
            v.set(n + ".what", shown ? bound[i].what : std::string());
        }
        for (usize a = 0; a < k_player_actions; ++a) {
            const std::string name(player_action_name(static_cast<PlayerAction>(a)));
            for (usize slot = 0; slot < PlayerKeys::k_slots; ++slot) {
                const bool waiting = m_listening && m_listening->action == static_cast<PlayerAction>(a) && m_listening->slot == slot;
                v.set("keys." + name + "." + std::to_string(slot),
                      waiting ? said(&v, "controls.press_a_key") : keys_shown(&v, {m_settings.keys.actions[a][slot]}));
            }
        }
        for (usize i = 0; i < k_control_rows && i < bound.size(); ++i) {
            if (m_listening && m_listening->bind == bound[i].id) v.set("controls." + std::to_string(i) + ".keys", said(&v, "controls.press_a_key"));
        }
        m_controls_message = controls_text(&v); // (in the language as it is now)
        v.set("controls.message", m_controls_message);
        v.set("controls.more", bound.size() > k_control_rows
                                   ? with_parts(said(&v, "controls.more_keys"), {{"n", std::to_string(bound.size() - k_control_rows)}})
                                   : std::string());
    }
    v.set("loading.progress", static_cast<double>(m_arriving.progress));
    // The main menu: the game's name over it (else the world's), Continue when a game of this world can be loaded, and
    // what went wrong (not the saves' own "Reading saves...").
    const std::string world = !m_state.scene.game_rules.name.empty() ? m_state.scene.game_rules.name : m_state.world != nullptr ? path_to_utf8(m_state.world->folder().filename()) : std::string();
    v.set("menu.title", world.empty() ? std::string("Giant") : world);
    v.set("menu.continue", !m_reading && !m_newest.empty());
    if (!m_notice_says.empty()) m_notice = with_parts(said(&v, m_notice_says), {{"why", m_notice_why}}); // (in the language as it is now)
    // (A game whose rules do not run says so for as long as its main menu stands: it would play, and never end.)
    m_problem_shown = m_state.game_problem;
    v.set("menu.message", m_notice.empty() && !m_problem_shown.empty() ? with_parts(said(&v, "menu.no_scripts"), {{"why", m_problem_shown}}) : m_notice);
    v.set("menu.quit", said(&v, m_state.game_mode ? "menu.quit_to_menu" : "menu.quit_to_editor"));
    v.set("menu.open", m_menu != Menu::none);
    v.set("saves.title", said(&v, m_saving ? "menu.save_game" : "menu.load_game"));
    v.set("saves.message", m_message);
    v.set("saves.empty", m_menu == Menu::saves && m_slots.empty() && m_message.empty());
    v.set("saves.new", m_saving && m_message.empty() && m_state.world != nullptr);
    for (Slot& slot : m_slots) slot.info = slot_info(&v, slot); // (in the language as it is now)
    for (usize i = 0; i < k_rows; ++i) {
        const std::string n = "slot." + std::to_string(i);
        const bool shown = i < m_slots.size();
        v.set(n + ".shown", shown);
        v.set(n + ".name", shown ? m_slots[i].name : std::string());
        v.set(n + ".info", shown ? m_slots[i].info : std::string());
    }
    v.set("settings.ui_scale", static_cast<double>(m_settings.ui_scale));
    v.set("settings.fov", static_cast<double>(m_settings.fov_degrees));
    v.set("settings.volume", std::to_string(std::lround(m_settings.volume * 100.0f)) + " %");
    v.set("settings.look", static_cast<double>(m_settings.look_sensitivity));
    v.set("settings.stick", static_cast<double>(m_settings.stick_sensitivity));
    v.set("settings.invert", said(&v, m_settings.invert_stick_y ? "menu.on" : "menu.off"));
    v.set("settings.fullscreen", said(&v, m_settings.fullscreen ? "menu.on" : "menu.off"));
    v.set("settings.vsync", said(&v, m_settings.vsync ? "menu.on" : "menu.off"));
    v.set("settings.vibration", said(&v, m_settings.vibration ? "menu.on" : "menu.off"));
    v.set("settings.language", language_shown());
    v.set("access.filter", said(&v, std::string("access.filter.") + render::k_colour_filter_names[static_cast<u32>(m_settings.colour_filter) % render::k_colour_filter_count]));
    v.set("access.strength", std::round(static_cast<double>(m_settings.colour_filter_strength) * 100.0));
    v.set("access.subtitles", said(&v, m_settings.subtitles ? "menu.on" : "menu.off"));
    v.set("access.subtitle_size", static_cast<double>(m_settings.subtitle_size));
    v.set("access.subtitle_back", std::round(static_cast<double>(m_settings.subtitle_background) * 100.0));
    v.set("access.names", said(&v, m_settings.subtitle_names ? "menu.on" : "menu.off"));
    v.set("access.run", said(&v, m_settings.run_toggle ? "menu.on" : "menu.off"));
    v.set("graphics.quality", graphics_shown());
    v.set("graphics.pc", m_hardware.gpu.empty() ? std::string() : with_parts(said(&v, "graphics.this_pc"), {{"pc", render::hardware_text(m_hardware)}}));
    // (Not what this PC is recommended: picked by hand, or on Auto lowered as it was too slow: said.)
    v.set("graphics.note", m_hardware.gpu.empty() || m_settings.graphics == m_pick.quality || (m_settings.graphics_auto && m_settings.graphics > m_pick.quality)
                               ? std::string()
                               : with_parts(said(&v, m_settings.graphics_auto ? "graphics.lowered" : "graphics.recommended"),
                                            {{"level", said(&v, std::string("graphics.") + render::to_string(m_pick.quality))}}));
}

std::string GameMenus::graphics_shown() const {
    const ui::Values* v = ui_values();
    const std::string level = said(v, std::string("graphics.") + render::to_string(m_settings.graphics));
    return m_settings.graphics_auto ? with_parts(said(v, "graphics.auto"), {{"level", level}}) : level;
}

void GameMenus::lay_graphics(render::RenderSettings& onto, const Settings& settings, bool game) {
    if (game || !settings.graphics_auto) render::lay_graphics_quality(onto, settings.graphics);
}

std::optional<render::GraphicsQuality> GameMenus::graphics_in_force(bool playing) const {
    if (m_state.game_mode || (playing && !m_settings.graphics_auto)) return m_settings.graphics;
    return std::nullopt;
}

void GameMenus::lay_graphics_now(render::RenderSettings& onto, bool playing, bool exporting) const {
    if ((m_state.game_mode || playing) && !exporting) lay_graphics(onto, m_settings, m_state.game_mode);
}

void GameMenus::detect_graphics(const render::Hardware& hardware, bool again) {
    m_hardware = hardware;
    m_pick = render::pick_graphics(hardware);
    const std::string key = render::hardware_key(hardware);
    Settings s = m_settings;
    if (again) s.graphics_auto = true;
    if (s.graphics_auto && (again || s.graphics_picked_for != key)) {
        s.graphics = m_pick.quality;
        s.graphics_picked_for = key;
        s.graphics_checked = 0;
        m_frame_check.restart();
        m_lower_wait = -1.0;
        std::string why;
        for (const std::string& w : m_pick.why) why += (why.empty() ? "" : "; ") + w;
        log_info("graphics", "this PC: " + render::hardware_text(hardware) + ". Picked " + render::to_string(m_pick.quality) + " (" + why + ")");
    } else if (!s.graphics_auto) {
        log_info("graphics", "this PC: " + render::hardware_text(hardware) + ". The player's own " + render::to_string(s.graphics) +
                                 " (recommended: " + render::to_string(m_pick.quality) + ")");
    }
    set_settings(s);
    show_values();
}

void GameMenus::lower_graphics() {
    m_lower_wait = -1.0;
    m_frame_check.restart();
    Settings s = m_settings;
    s.graphics = static_cast<render::GraphicsQuality>(static_cast<u32>(s.graphics) - 1);
    log_info("graphics", std::string("this PC does not hold ") + render::to_string(m_settings.graphics) + ": " + render::to_string(s.graphics) + " from now on");
    set_settings(s);
}

void GameMenus::check_frame(const TimedFrame& frame) {
    if (!m_state.game_mode || !m_settings.graphics_auto || m_settings.graphics == render::GraphicsQuality::low) {
        m_lower_wait = -1.0;
        return;
    }
    // (A tenth more or less is the same size: a window's edge dragged a little.)
    const auto larger = [](u32 a, u32 b) { return static_cast<u64>(a) * 10 > static_cast<u64>(b) * 11; };
    if (m_settings.graphics_checked != 0 && !larger(frame.pixels, m_settings.graphics_checked)) return;
    if (frame.pixels == 0) return; // (minimized)
    if (larger(frame.pixels, m_checked_pixels) || larger(m_checked_pixels, frame.pixels)) {
        m_checked_pixels = frame.pixels;
        m_lower_wait = -1.0;
        m_frame_check.restart();
    }
    const bool covered = m_menu != Menu::none || m_arriving.on || m_state.play == nullptr || !m_state.play->playing();
    if (m_lower_wait >= 0.0) {
        m_lower_wait -= static_cast<double>(frame.frame_ms) / 1000.0;
        if (covered || !(m_lower_wait > 0.0)) lower_graphics();
        return;
    }
    if (!frame.watched || covered) {
        m_frame_check.interrupted();
        return;
    }
    switch (m_frame_check.frame(frame.frame_ms, frame.gpu_ms, frame.refresh_hz)) {
    case FrameCheck::Verdict::watching: break;
    case FrameCheck::Verdict::too_slow: m_lower_wait = k_lower_within; break;
    case FrameCheck::Verdict::holds: {
        Settings s = m_settings;
        s.graphics_checked = frame.pixels;
        log_info("graphics", std::string("this PC holds ") + render::to_string(s.graphics));
        set_settings(s);
        break;
    }
    }
}

GameMenus::Menu GameMenus::before() const {
    if (m_state.play != nullptr && m_state.play->playing()) return Menu::pause;
    return m_state.game_mode ? Menu::main : Menu::none;
}

bool GameMenus::load(const std::string& slot) {
    const std::string error = m_state.saves->begin_load(m_state, slot, false);
    if (!error.empty()) {
        m_message_key.clear();
        m_message = error;
        show_values();
        return false;
    }
    m_loading = true;
    m_failures_before = m_state.saves->status().failures;
    // The game it was is gone from here. A game: the loading screen stands from now, over the game
    // being read and then over its world coming in (in play too: that game is held still).
    if (m_state.game_mode && m_state.game_ui != nullptr) show_loading();
    else close();
    return true;
}

void GameMenus::lead(std::string notice, std::string says, std::string why) {
    open(Menu::main);
    m_notice_says = std::move(says);
    m_notice_why = std::move(why);
    m_notice = m_notice_says.empty() ? std::move(notice) : with_parts(said(ui_values(), m_notice_says), {{"why", m_notice_why}});
    show_values();
}

void GameMenus::restore_view() {
    if (m_arriving_view && same_place(m_state.camera.position, m_arriving_eye)) m_state.camera.position = *m_arriving_view;
    m_arriving_view.reset();
}

void GameMenus::show_loading() {
    restore_view();
    const u32 shown = m_arriving.shown + 1;
    m_arriving = Loading{};
    m_arriving.on = true;
    m_arriving.shown = shown;
    m_arriving_before = 0;
    m_arriving_done = 0;
    m_arriving_quiet = 0;
    m_arriving_world_quiet = 0;
    m_arriving_seconds = m_arriving_bodies = m_arriving_gpu = m_arriving_gpu_in_all = 0.0;
    m_arriving_frame = std::chrono::steady_clock::now();
    m_arriving_streamed = 0;
    open(Menu::loading);
}

void GameMenus::view_from_start() {
    const std::optional<world::PlayerStart>& start = m_state.scene.player_start;
    if (!start) return;
    // (Where the eyes will be, as far as what is under the point is in already: the loading screen
    // finds the rest.)
    m_state.camera.position = m_state.play != nullptr ? m_state.play->eye_at_start(m_state.scene, start->position) : start->position;
    m_state.camera.yaw_degrees = start->yaw_degrees;
    m_state.camera.pitch_degrees = 0.0f;
}

void GameMenus::player_travelled() {
    PlayState* play = m_state.play;
    if (play == nullptr || !play->playing() || !m_state.game_mode || m_state.game_ui == nullptr) return;
    if (m_menu != Menu::none) return; // (travel_player refuses under a menu; a screen standing stands on)
    play->release_keys(); // (no key stays held behind the screen; what set_player_input asked for goes on)
    show_loading();
}

std::string GameMenus::ask_new_game() {
    if (m_state.play == nullptr) return "there is no play here";
    if (m_loading || m_arriving.on) return "a game is being begun or loaded";
    if (m_state.saves != nullptr && m_state.saves->loading()) return "a game is being loaded";
    m_new_asked = true;
    m_new_from = {m_state.scene_generation, m_state.play->playing() ? m_state.play->plays() : 0};
    return {};
}

void GameMenus::new_game() {
    PlayState* play = m_state.play;
    if (play != nullptr && play->playing()) {
        play->stop(m_state.camera);
        m_was_playing = false; // (or the loading screen would be taken for a menu left from the play that ended)
        // What follows the simulation (use points used, zones entered, people sent) forgets the game that ended
        // in a frame in which none runs: the next one begins after it. (A game's loading screen is such a frame.)
        if (!m_state.game_mode) {
            m_new_view = std::make_unique<EditorCamera>(m_state.camera);
            view_from_start();
            m_new_asked = true;
            m_new_from = {m_state.scene_generation, 0};
            return;
        }
    }
    const EditorCamera view = m_new_view != nullptr ? *m_new_view : m_state.camera;
    m_new_view.reset();
    if (m_state.saves != nullptr) m_state.saves->close(m_state); // the world as it is authored: nothing of a game played before
    if (m_start != nullptr) m_state.camera = *m_start;
    view_from_start(); // (the world's start as it is now)
    if (begin_play() && !m_state.game_mode && play != nullptr) play->return_to(view);
    else if (!m_state.game_mode) m_state.camera = view;
}

bool GameMenus::begin_play() {
    m_state.follow.person = 0; // the camera is the player's eyes from here
    // A game: first the world round the player comes in, behind the loading screen (play then
    // begins without the hitches of its arriving, and with ground to stand on).
    if (m_state.game_mode && m_state.game_ui != nullptr) {
        if (!m_arriving.on) show_loading();
        return true;
    }
    return start_play();
}

bool GameMenus::start_play() {
    // (Glass shatters by itself: cut before the game begins, behind the loading screen where there is one.)
    if (m_state.physics != nullptr && !m_state.physics->simulating()) (void)shatter_glass_by_default(m_state);
    if (m_state.play != nullptr && m_state.play->start(m_state.scene, m_state.camera, m_state.scene_generation)) {
        close();
        return true;
    }
    lead({}, "menu.no_ground");
    return false;
}

void GameMenus::arrive() {
    // The frame's seconds, as the frames have them: a window put away (no frames) is no time passed.
    const auto now = std::chrono::steady_clock::now();
    const double real = std::max(std::chrono::duration<double>(now - m_arriving_frame).count(), 0.0);
    const double frame = std::min(real, 0.1);
    m_arriving_frame = now;
    const WorldStreaming* streaming = m_state.world;
    const bool streamed = streaming != nullptr && streaming->active(m_state.scene_generation);
    const bool playing = m_state.play != nullptr && m_state.play->playing();
    m_arriving.game = m_state.saves != nullptr && m_state.saves->busy(); // (the game being read; a save being written too)
    // (A frame streaming has not looked at the world in, as when nothing could be drawn, says nothing of what is to come.)
    const bool looked = !streamed || streaming->updates() != m_arriving_streamed;
    if (streamed) m_arriving_streamed = streaming->updates();
    m_arriving.cells = streamed ? streaming->coming() : 0;
    m_arriving.textures = m_state.textures != nullptr ? static_cast<u32>(std::min<usize>(m_state.textures->pending(), 1u << 30)) : 0;
    // (A loaded game's dented tiles are put in as their cells come, and built then: not counted while they
    // wait, since those of cells far from the player never come.)
    // (Tiles built and waiting for room in the renderer's geometry pool are the GPU's own, below: a pool
    // too small may never take them.)
    u32 ground_waiting = 0;
    m_arriving.ground = 0;
    if (m_state.terrain_meshes != nullptr) {
        const TerrainMeshStats ground = m_state.terrain_meshes->stats();
        m_arriving.ground = ground.building - ground.waiting;
        ground_waiting = ground.waiting;
    }
    // (The ground's relief round the player: there when the screen lifts, not changing underfoot after.)
    if (m_state.ground_relief != nullptr && !m_state.ground_relief->settled()) ++m_arriving.ground;
    m_arriving.scatter = m_state.scatter != nullptr ? m_state.scatter->stats().building : 0u;
    m_arriving.far_ground = 0;
    if (m_state.far_ground != nullptr) {
        const FarGroundStats far = m_state.far_ground->stats();
        m_arriving.far_ground = far.reading + far.wanted;
        for (u32 l = 0; l < far.building.size(); ++l) {
            m_arriving.far_ground += far.building[l] - far.waiting[l];
            ground_waiting += far.waiting[l];
        }
    }
    m_arriving.poses = m_state.poses != nullptr ? static_cast<u32>(std::min<usize>(m_state.poses->baking(), 1u << 30)) : 0u;
    const u32 counted = m_arriving.cells + m_arriving.textures + m_arriving.ground + m_arriving.scatter + m_arriving.far_ground +
                        m_arriving.poses + (m_arriving.game ? 1u : 0u);
    // The bodies, once the rest is in, and for no longer than play itself would wait for them.
    // (A player already put down by a loaded game waits for its own, held still.)
    // (So does one that travelled: held where it was put.)
    const bool travelled = playing && m_state.play->travelling();
    m_arriving.bodies = (!playing || travelled) && m_state.play != nullptr &&
                        m_state.play->world_waits(m_state.scene, playing ? m_state.play->eyes() : m_state.camera.position);
    bool bodies = false;
    if (counted == 0 && m_arriving.bodies) {
        m_arriving_bodies += frame;
        bodies = m_arriving_bodies <= PlayState::k_most_placing_seconds;
    }
    // A player that travelled is put down once the world round the point is in (nothing coming
    // for the quiet frames, as the screen's own end: in its first frames nothing is known to come
    // yet, and the ground there may not be read), the view with it: what the GPU still has to
    // make is made round where it stands, as below for one about to start, and waited for afresh.
    if (counted != 0 || bodies) m_arriving_world_quiet = 0;
    else if (looked) ++m_arriving_world_quiet;
    if (travelled && m_arriving_world_quiet >= k_quiet_frames) {
        m_state.play->land(m_state.scene, m_state.camera);
        m_arriving_quiet = 0;
    }
    // The view goes to where the player's eyes will be (a new game's is the world's player start, or with none wherever the world's view was
    // left, play's a body's height over the ground under it): what the GPU still has to make round
    // the view (the voxel world's window, the shadows) is then made for play's first frame, not
    // for a view play never has.
    // (Always from the view the screen found, kept: what is under it may still be coming in, a roof
    // after its ground, and play is started from that view itself. A view something else set
    // meanwhile, a game read in, is the one found from there on.)
    if (m_arriving_view && !same_place(m_state.camera.position, m_arriving_eye)) m_arriving_view.reset();
    if (!playing && m_state.play != nullptr && counted == 0 && !m_arriving.bodies) {
        if (!m_arriving_view) m_arriving_view = m_state.camera.position;
        m_arriving_eye = m_state.play->eye_at_start(m_state.scene, *m_arriving_view);
        m_state.camera.position = m_arriving_eye;
    }
    // The GPU's own, the same: once the rest is in, for no longer than k_most_gpu_seconds, of the clock:
    // on a slow device (a software one: seconds a frame) what is behind is not worth waiting for
    // frame by frame, and a window put away does nothing for it either.
    const render::RenderStats& drawn = m_state.scene_stats;
    // (The voxel world's count is kept as it was when it is turned off: not counted then. Shadow pages:
    // those never drawn or long behind, not the backlog of what moves on them, which may never end.)
    const bool voxels = m_state.render_settings.voxel_world;
    m_arriving.voxels = voxels ? drawn.voxel_pending : 0u;
    m_arriving.light = voxels ? drawn.gi_waiting : 0u;
    m_arriving.shadows = drawn.shadow_behind;
    m_arriving.geometry = drawn.waiting + ground_waiting;
    const u32 gpu = m_arriving.voxels + m_arriving.light + m_arriving.shadows + m_arriving.geometry;
    bool gpu_waited = false;
    if (counted == 0 && gpu != 0) {
        // (While the voxel world's bricks are being built or lit, the last frame's among them, it is
        // waited for on: k_most_gpu_seconds is for what is not getting done, a pool too small say,
        // k_most_gpu_seconds_in_all for a device too slow to wait for and for work that never ends.
        // The counts themselves say less: bricks built become bricks to light, changes become bricks.)
        const bool at_work = (m_arriving.voxels != 0 && drawn.voxel_built != 0) || (m_arriving.light != 0 && drawn.gi_lit != 0);
        if (at_work) m_arriving_gpu = 0.0;
        m_arriving_gpu += real;
        m_arriving_gpu_in_all += real;
        gpu_waited = m_arriving_gpu <= k_most_gpu_seconds && m_arriving_gpu_in_all <= k_most_gpu_seconds_in_all;
    } else if (gpu == 0) {
        m_arriving_gpu = 0.0; // (what comes after, the view moved say, has its own wait)
    }
    const u32 coming = counted + (bodies ? 1u : 0u) + (gpu_waited ? 1u : 0u);
    // What has come in since the screen stood, of all that was ever to come: more found to come
    // later (a cell in brings its textures) holds the bar where it is, never back.
    if (coming < m_arriving_before) m_arriving_done += m_arriving_before - coming;
    m_arriving_before = coming;
    if (coming != 0) m_arriving_quiet = 0;
    else if (looked) ++m_arriving_quiet;
    const double all = static_cast<double>(m_arriving_done) + static_cast<double>(coming);
    const float in = all > 0.0 ? static_cast<float>(static_cast<double>(m_arriving_done) / all) : 1.0f;
    // (The bar's last tenth is the quiet frames, but the first two: what a cell just in asks for is asked a
    // frame later, and nothing is known to come in the first frames the screen stands.)
    const u32 held = 2;
    const float quiet = static_cast<float>(std::clamp(m_arriving_quiet, held, k_quiet_frames) - held) / static_cast<float>(k_quiet_frames - held);
    // (Rounded: a value the screen and get_menu show.)
    const float progress = std::max(m_arriving.progress, std::round((coming != 0 ? 0.9f * in : quiet > 0.0f || m_arriving_done != 0 ? 0.9f + 0.1f * quiet : 0.0f) * 1000.0f) / 1000.0f);
    if (progress != m_arriving.progress) {
        m_arriving.progress = progress;
        if (m_state.game_ui != nullptr) m_state.game_ui->values.set("loading.progress", static_cast<double>(progress));
    }
    if (m_arriving.game) return; // (the game itself still being read: its own end, counted as no time of the world's)
    m_arriving_seconds += frame;
    const bool in_time = m_arriving_quiet >= k_quiet_frames;
    if (!in_time && m_arriving_seconds <= k_most_loading_seconds) return;
    if (!in_time)
        log_warning("game", "the world was still coming in after " + std::to_string(static_cast<int>(k_most_loading_seconds)) + " s (" +
                                std::to_string(m_arriving.cells) + " cells, " + std::to_string(m_arriving.textures) + " textures, " +
                                std::to_string(m_arriving.ground) + " ground tiles, " + std::to_string(m_arriving.scatter) +
                                " scatter cells, " + std::to_string(m_arriving.far_ground) + " far ground chunks, " +
                                std::to_string(m_arriving.poses) + " poses" + (m_arriving.bodies ? ", bodies" : "") + "; " + gpu_left() +
                                "): play begins without them");
    else if (m_arriving.voxels + m_arriving.light + m_arriving.shadows + m_arriving.geometry != 0)
        log_info("game", "play begins with the GPU still at it after " + std::to_string(static_cast<int>(m_arriving_gpu_in_all)) + " s (" +
                             gpu_left() + ")");
    m_arriving.on = false;
    // (A loaded game that was saved in play is playing already, held still behind the screen: it goes on.)
    if (playing) {
        close();
    } else {
        restore_view(); // (play starts from the view found, and returns to it)
        start_play();
    }
}

void GameMenus::say_controls(std::optional<ControlsSaid> said_now) {
    m_controls_said = std::move(said_now);
    m_controls_message = controls_text(ui_values()); // (at once: show_values says it again, in the language as it is then)
    show_values();
}

std::string GameMenus::controls_text(const ui::Values* values) const {
    if (!m_controls_said) return {};
    const ControlsSaid& c = *m_controls_said;
    std::string what;
    if (!c.move.empty()) {
        what = said(values, "controls.move." + c.move);
    } else if (!c.bind.empty()) {
        // (The bind as the page lists it, by its words as they are now.)
        for (const world::KeyBind& b : m_state.scene.key_binds) {
            if (b.key != c.bind || b.label.empty() || !key_bind_refusal(b).empty()) continue;
            what = label_text(values, b.label);
            break;
        }
    } else {
        what = label_text(values, c.label);
    }
    return with_parts(said(values, c.says), {{"what", what}, {"key", key_text(values, c.pressed)}, {"other", key_text(values, c.other)}});
}

std::string GameMenus::slot_info(const ui::Values* values, const Slot& slot) const {
    if (!slot.readable) return said(values, "saves.cannot_read");
    return when(slot.saved_unix) + "   " + played(values, slot.play_seconds) + (slot.of_this_world ? std::string() : "   " + said(values, "saves.older_world"));
}

std::string GameMenus::gpu_left() const {
    return std::to_string(m_arriving.voxels) + " voxel bricks, " + std::to_string(m_arriving.light) + " unlit, " +
           std::to_string(m_arriving.shadows) + " shadow pages, " + std::to_string(m_arriving.geometry) + " geometry";
}

void GameMenus::take_key(platform::Key key) {
    if (!m_listening) return;
    if (key == platform::Key::unknown) { // (one the engine has no name for: numpad, caps lock... still waiting)
        say_controls(ControlsSaid{"controls.cannot_use", {}, {}, {}});
        return;
    }
    const Listening l = std::move(*m_listening);
    m_listening.reset();
    if (key == platform::Key::escape) {
        say_controls(std::nullopt);
        return;
    }
    Settings s = m_settings;
    KeyRefusal refusal;
    const std::string why = l.action ? s.keys.set_action(*l.action, l.slot, key, m_state.scene.key_binds, &refusal)
                                     : s.keys.set_bind(l.bind, key, m_state.scene.key_binds, &refusal);
    if (!why.empty()) {
        // (About the move or bind being set; bind_cannot_take: about the bind that has the key, by its words.)
        ControlsSaid c{{}, l.action ? std::string(player_action_name(*l.action)) : std::string(), l.bind, {}, refusal.key, refusal.other};
        switch (refusal.code) {
        case KeyRefusalCode::not_for_move: c.says = "controls.not_for_move"; break;
        case KeyRefusalCode::not_for_bind: c.says = "controls.not_for_bind"; break;
        case KeyRefusalCode::too_many: c.says = "controls.too_many"; break;
        case KeyRefusalCode::bind_cannot_take:
            c.says = "controls.bind_cannot_take";
            c.move.clear();
            c.bind.clear();
            c.label = refusal.what;
            break;
        case KeyRefusalCode::other: c.says = "controls.not_set"; break;
        }
        say_controls(std::move(c));
        return;
    }
    m_controls_said = ControlsSaid{"controls.set", l.action ? std::string(player_action_name(*l.action)) : std::string(), l.bind, {}, key};
    set_settings(s); // (shows the values)
}

void GameMenus::press(const std::string& screen, const std::string& id) {
    PlayState* play = m_state.play;
    const bool playing = play != nullptr && play->playing();
    if (screen == "menu.main") {
        if (id == "continue") {
            if (m_state.saves == nullptr || m_reading || m_newest.empty()) return;
            if (!load(std::string(m_newest))) lead(m_message);
        } else if (id == "new") {
            if (m_state.saves != nullptr && m_state.saves->busy()) return; // (a game still being saved or loaded: once it is done)
            new_game();
        } else if (id == "load") open(Menu::saves, false);
        else if (id == "controls") open(Menu::controls);
        else if (id == "settings") open(Menu::settings);
        else if (id == "quit") m_state.quit_requested = true;
    } else if (screen == "menu.pause") {
        if (id == "resume") close();
        else if (id == "respawn") {
            // Back to the last checkpoint (the menu closed first: the loading screen may stand next).
            close();
            if (const std::string why = respawn_player(m_state, CheckpointState::k_default_fade); !why.empty()) open(Menu::pause);
        }
        else if (id == "photo") {
            // (The game stays stopped: photo mode holds it from here.)
            close();
            if (const std::string why = begin_photo_mode(m_state, PhotoMode::k_default_reach); !why.empty()) open(Menu::pause);
        }
        else if (id == "save") open(Menu::saves, true);
        else if (id == "load") open(Menu::saves, false);
        else if (id == "controls") open(Menu::controls);
        else if (id == "settings") open(Menu::settings);
        else if (id == "quit") {
            close();
            if (playing) play->stop(m_state.camera);
        }
    } else if (screen == "menu.saves") {
        if (id == "back") {
            open(before());
            return;
        }
        if (m_state.saves == nullptr || m_reading) return;
        std::string slot;
        if (id == "new") {
            if (!m_saving) return;
            // The first "save-N" past those there.
            i64 most = 0;
            for (const std::string& name : m_names) most = std::max(most, save_number(name));
            slot = "save-" + std::to_string(most + 1);
        } else if (id.starts_with("slot.") && id.size() == 6 && id[5] >= '0' && id[5] <= '9') {
            const usize i = static_cast<usize>(id[5] - '0');
            if (i >= m_slots.size()) return;
            const Slot& row = m_slots[i];
            if (!m_saving && (!row.readable || !row.of_this_world)) {
                say(!row.readable ? "saves.unreadable" : "saves.older");
                show_values();
                return;
            }
            slot = row.name;
        } else {
            return;
        }
        if (!m_saving) {
            load(slot);
            return;
        }
        const std::string error = m_state.saves->begin_save(m_state, slot);
        if (!error.empty()) {
            m_message_key.clear();
            m_message = error;
            show_values();
            return;
        }
        close(); // back to the game ("Saved" shows when it is written)
    } else if (screen == "menu.controls") {
        if (id == "back") {
            open(before());
        } else if (id == "reset") {
            Settings s = m_settings;
            s.keys = PlayerKeys::defaults();
            m_listening.reset();
            m_controls_said = ControlsSaid{"controls.reset_done", {}, {}, {}};
            set_settings(s);
        } else if (id.starts_with("key.") && id.size() > 6) {
            // key.<move>.<slot>
            const usize dot = id.rfind('.');
            if (dot <= 4 || dot + 2 != id.size() || id[dot + 1] < '0' || id[dot + 1] >= static_cast<char>('0' + PlayerKeys::k_slots)) return;
            const std::optional<PlayerAction> a = player_action_from_name(std::string_view(id).substr(4, dot - 4));
            const usize slot = static_cast<usize>(id[dot + 1] - '0');
            if (!a) return;
            m_listening = Listening{a, slot, {}};
            say_controls(ControlsSaid{"controls.press_for", std::string(player_action_name(*a)), {}, {}});
        } else if (id.starts_with("bind.")) {
            const std::vector<Control> bound = bound_controls();
            usize i = 0;
            for (const char ch : std::string_view(id).substr(5)) {
                if (ch < '0' || ch > '9' || i > k_control_rows) return;
                i = i * 10 + static_cast<usize>(ch - '0');
            }
            if (id.size() == 5 || i >= bound.size() || i >= k_control_rows) return;
            m_listening = Listening{std::nullopt, 0, bound[i].id};
            say_controls(ControlsSaid{"controls.press_for", {}, bound[i].id, {}});
        }
    } else if (screen == "menu.settings") {
        Settings s = m_settings;
        if (id == "back") {
            open(before());
            return;
        }
        if (id == "access") {
            open(Menu::access);
            return;
        }
        if (id == "graphics") {
            open(Menu::graphics);
            return;
        }
        if (id == "ui_scale.down") s.ui_scale -= 0.1f;
        if (id == "ui_scale.up") s.ui_scale += 0.1f;
        if (id == "fov.down") s.fov_degrees -= 5.0f;
        if (id == "fov.up") s.fov_degrees += 5.0f;
        // (By tenths, exactly: ten presses from full are silence.)
        if (id == "volume.down") s.volume = std::round(s.volume * 10.0f - 1.0f) / 10.0f;
        if (id == "volume.up") s.volume = std::round(s.volume * 10.0f + 1.0f) / 10.0f;
        if (id == "look.down") s.look_sensitivity -= 0.25f;
        if (id == "look.up") s.look_sensitivity += 0.25f;
        if (id == "stick.down") s.stick_sensitivity -= 0.25f;
        if (id == "stick.up") s.stick_sensitivity += 0.25f;
        if (id == "invert.toggle") s.invert_stick_y = !s.invert_stick_y;
        if (id == "fullscreen.toggle") s.fullscreen = !s.fullscreen;
        if (id == "vsync.toggle") s.vsync = !s.vsync;
        if (id == "vibration.toggle") s.vibration = !s.vibration;
        if (id == "language.toggle") s.language = next_language();
        s.ui_scale = std::round(s.ui_scale * 20.0f) / 20.0f;
        set_settings(s);
    } else if (screen == "menu.graphics") {
        if (id == "back") {
            open(Menu::settings);
            return;
        }
        if (id == "detect") {
            detect_graphics(m_hardware, true);
            return;
        }
        // A level by hand, one step from the one in use (never through the others: each change of level
        // draws the shadows again and remakes the mirrors' images); Detect again is Auto.
        if (id == "quality.down" || id == "quality.up") {
            Settings s = m_settings;
            const u32 at = static_cast<u32>(s.graphics);
            const u32 to = id == "quality.up" ? std::min(at + 1, render::k_graphics_quality_count - 1) : (at == 0 ? 0 : at - 1);
            s.graphics_auto = false;
            s.graphics = static_cast<render::GraphicsQuality>(to);
            set_settings(s);
        }
    } else if (screen == "menu.access") {
        Settings s = m_settings;
        if (id == "back") {
            open(Menu::settings);
            return;
        }
        if (id == "filter.toggle")
            s.colour_filter = static_cast<render::ColourFilter>((static_cast<u32>(s.colour_filter) + 1) % render::k_colour_filter_count);
        // (Steps of a tenth and a fifth land on them: 0.6 stays the 0.6 the file leaves out.)
        if (id == "strength.down") s.colour_filter_strength = std::round((s.colour_filter_strength - 0.1f) * 10.0f) / 10.0f;
        if (id == "strength.up") s.colour_filter_strength = std::round((s.colour_filter_strength + 0.1f) * 10.0f) / 10.0f;
        if (id == "subtitles.toggle") s.subtitles = !s.subtitles;
        if (id == "subtitle_size.down") s.subtitle_size -= 0.25f;
        if (id == "subtitle_size.up") s.subtitle_size += 0.25f;
        if (id == "subtitle_back.down") s.subtitle_background = std::round((s.subtitle_background - 0.2f) * 5.0f) / 5.0f;
        if (id == "subtitle_back.up") s.subtitle_background = std::round((s.subtitle_background + 0.2f) * 5.0f) / 5.0f;
        if (id == "names.toggle") s.subtitle_names = !s.subtitle_names;
        if (id == "run.toggle") s.run_toggle = !s.run_toggle;
        set_settings(s);
    }
}

bool GameMenus::update(const std::vector<platform::InputEvent>& events, float pixels_per_point) {
    PlayState* play = m_state.play;
    GameUi* ui = m_state.game_ui;
    if (m_new_asked && !(m_state.saves != nullptr && m_state.saves->busy())) { // (one being saved is written first)
        m_new_asked = false;
        // (Not one asked for in a game that was stopped since, nor in a scene that is gone.)
        const std::pair<u64, u64> now{m_state.scene_generation, play != nullptr && play->playing() ? play->plays() : 0};
        if (now == m_new_from) {
            if (m_menu != Menu::none) close();
            new_game();
        } else {
            m_new_view.reset();
        }
    }
    const bool playing = play != nullptr && play->playing();
    take_read();
    // The game's language changed (picked, or the world's languages): what the menus show in words again.
    if (ui != nullptr && (ui->values.strings() != m_strings_shown ||
                          m_problem_shown != m_state.game_problem || m_languages_shown != std::pair{m_state.scene_generation, m_state.scene.languages_revision}))
        show_values();
    // Play stopped (Quit, a load, a new scene, MCP) or started: a menu open goes.
    // (Not the loading screen over a game being loaded: the load itself stops the play there was and
    // may begin the loaded game's.)
    if (m_was_playing != playing && m_menu != Menu::none && !(m_menu == Menu::loading && m_loading)) close();
    m_was_playing = playing;
    // (The main menu stands over the view from the world's start, so that what a new game needs
    // is already coming in, and in, behind it.)
    if (m_state.game_mode && m_start == nullptr) {
        m_start = std::make_unique<EditorCamera>(m_state.camera);
        view_from_start();
    }
    if (playing) m_state.camera.vertical_fov_degrees = m_settings.fov_degrees;
    // Only drawn menus pause the game and take the input (the game UI hidden: Esc stops play).
    const bool can_show = ui != nullptr && ui->showing(m_state);
    if (!can_show && m_menu != Menu::none && playing) close();
    if (m_menu == Menu::screen && (ui == nullptr || ui->screen(m_own) == nullptr)) close(); // (taken away)
    // The Controls page follows the binds while it is open (bind_key, undo, a load).
    if (m_menu == Menu::controls && m_state.scene.key_binds != m_controls_shown) show_values();
    // Esc in play: the pause menu.
    if (playing && play->take_escape() && m_menu == Menu::none) {
        if (can_show) open(Menu::pause);
        else play->stop(m_state.camera);
    }
    // A load begun from the menus is in, or has failed. A game plays it (one saved in play goes on
    // by itself), or leads back to the main menu saying why not (in play the game goes on, and the
    // saves' own toast says it).
    const bool busy = m_state.saves != nullptr && m_state.saves->busy();
    if (m_loading && !busy) {
        m_loading = false;
        const bool failed = m_state.saves == nullptr || m_state.saves->status().failures != m_failures_before;
        if (m_state.game_mode) {
            // (In play the game there was goes on, and the saves' own toast says what failed.)
            if (failed && playing) close();
            else if (failed) lead({}, "menu.not_loaded", m_state.saves != nullptr ? m_state.saves->status().error : std::string());
            else {
                // (The loading screen stands on, now for the game's world: then it is played, or goes on. Over
                // another menu a command opened meanwhile too: the game that is in is to be played.)
                if (m_menu != Menu::loading) m_arriving.on = false;
                begin_play();
            }
        }
    }
    // A game about to be played: the world round the player comes in behind the loading screen.
    if (m_arriving.on) {
        if (m_menu != Menu::loading) {
            m_arriving.on = false; // (another menu opened, or play begun or ended, by a command)
            if (!(play != nullptr && play->playing())) restore_view();
            m_arriving_view.reset();
        } else {
            arrive();
        }
    }
    // A game, outside play (and not while a game is being loaded): the main menu stands.
    if (m_state.game_mode && !(play != nullptr && play->playing()) && m_menu == Menu::none && can_show && !busy) open(Menu::main);
    const bool took = (playing || m_state.game_mode) && m_menu != Menu::none;

    if (took) {
        if (!std::isfinite(pixels_per_point) || pixels_per_point <= 0.0f) pixels_per_point = 1.0f;
        std::string screen = screen_now();
        for (const platform::InputEvent& e : events) {
            const ui::Vec2 at{e.x * pixels_per_point, e.y * pixels_per_point};
            switch (e.type) {
            case platform::InputEvent::Type::mouse_move: ui->point(at); break;
            case platform::InputEvent::Type::mouse_button:
                if (e.down && e.button == platform::MouseButton::left) ui->click(at);
                break;
            case platform::InputEvent::Type::key: {
                if (!e.down) break;
                // Held Enter, Space or Esc: once (not pressing again, nor toggling the pause menu).
                if (e.repeat && (e.key == platform::Key::enter || e.key == platform::Key::space || e.key == platform::Key::escape))
                    break;
                // A key clicked on the Controls page waits for this one (not to move the focus nor go back).
                if (m_menu == Menu::controls && m_listening) {
                    if (!e.repeat) take_key(e.key);
                    break;
                }
                const bool shift = (e.modifiers & platform::modifier::shift) != 0;
                switch (e.key) {
                // (A gamepad: its d-pad, or its left stick flicked, moves the focus; A presses, B goes back.)
                case platform::Key::up:
                case platform::Key::pad_up:
                case platform::Key::w: ui->move_focus(screen, -1); break;
                case platform::Key::down:
                case platform::Key::pad_down:
                case platform::Key::s: ui->move_focus(screen, +1); break;
                case platform::Key::tab: ui->move_focus(screen, shift ? -1 : +1); break;
                case platform::Key::pad_a:
                    // (A pad has no pointer: its first press takes the menu's first button into focus.)
                    if (const ui::Screen* shown = ui->screen(screen); shown != nullptr && shown->focused().empty()) {
                        ui->move_focus(screen, +1);
                        break;
                    }
                    [[fallthrough]];
                case platform::Key::enter:
                case platform::Key::space: ui->activate(screen); break;
                case platform::Key::pad_b:
                case platform::Key::escape:
                    if (m_menu == Menu::screen) {
                        if (m_own_closes) close();
                    } else if (m_menu == Menu::pause) close();
                    // (The main menu is left by its buttons only; the loading screen when the world is in.)
                    else if (m_menu == Menu::access || m_menu == Menu::graphics) open(Menu::settings); // (the page it was opened from)
                    else if (m_menu != Menu::main && m_menu != Menu::loading) open(before());
                    break;
                default: break;
                }
                if (m_menu == Menu::none) break; // (closed: the rest is play's, next frame)
                screen = screen_now();
                break;
            }
            default: break;
            }
            if (m_menu == Menu::none) break;
        }
    }
    // The buttons pressed (by the window's input or MCP's ui_click and ui_key).
    if (ui != nullptr) {
        for (const ui::UiEvent& e : ui->take_events_of("menu.")) press(e.screen, e.id);
    }
    return took; // (values set as they change: open, press, settings, a read in)
}

} // namespace giant::editor
