// The game's menus over play: Esc pauses (the game stands still), the
// pause menu's buttons by mouse, keys or MCP; saves listed (on a job),
// saved new and over, and loaded; settings change the UI scale, the field
// of view and the look speed; held keys act once, focus does not carry
// over, the menus' screens are their own; quitting stops play; outside
// play or with the game UI hidden, menus take no input.
#include "../src/checkpoint_state.h"
#include "../src/editor_commands.h"
#include "../src/game_menus.h"
#include "../src/game_saves.h"
#include "../src/game_ui.h"
#include "../src/translations.h"
#include "../src/key_binds.h"
#include "../src/physics_state.h"
#include "../src/play_state.h"
#include "../src/weather_state.h"
#include "../src/world_streaming.h"

#include "giant_test.h"

#include "giant/core/text.h"
#include "giant/core/text_files.h"
#include "giant/rhi/rhi.h"
#include "giant/world/scene.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <ios>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <system_error>
#include <vector>

using namespace giant;
using namespace giant::editor;
using ai::Json;

namespace {

std::filesystem::path fresh_folder() {
    static std::atomic<int> n{0};
    const std::filesystem::path p =
        std::filesystem::temp_directory_path() /
        ("giant_menus_test_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + "_" +
         std::to_string(n++));
    std::filesystem::remove_all(p);
    return p;
}

platform::InputEvent key(platform::Key k, bool down = true) {
    platform::InputEvent e;
    e.type = platform::InputEvent::Type::key;
    e.key = k;
    e.down = down;
    return e;
}

// A world with a floor to stand on, and everything the menus work with.
struct Stage {
    std::unique_ptr<rhi::Device> device;
    PhysicsState physics;
    PlayState play{physics};
    WeatherState weather;
    WorldStreaming streaming;
    bool streams = true; // (false: the world streams only when the test says)
    GameSaves saves;
    std::unique_ptr<GameUi> game_ui;
    EditorState state;
    std::unique_ptr<GameMenus> menus;
    ai::CommandRegistry commands;
    std::vector<platform::InputEvent> input;

    Stage(const std::filesystem::path& folder, bool game_mode) {
        rhi::DeviceDesc desc;
        desc.backend = rhi::Backend::null;
        device = rhi::create_device(desc);
        if (device == nullptr) return;
        play.escape_stops = false;
        game_ui = std::make_unique<GameUi>(device.get());
        state.physics = &physics;
        state.play = &play;
        state.weather = &weather;
        state.world = &streaming;
        state.saves = &saves;
        state.game_ui = game_ui.get();
        state.game_mode = game_mode;
        menus = std::make_unique<GameMenus>(state);
        state.menus = menus.get();
        register_scene_commands(commands, state);
        register_physics_commands(commands, state);
        register_save_commands(commands, state);
        register_game_ui_commands(commands, state);
        world::Entity floor;
        floor.shape = world::Shape::plane;
        floor.transform.scale = {40.0f, 1.0f, 40.0f};
        state.scene.add(floor);
        GIANT_CHECK(streaming.create(folder, state.scene, state.scene_generation, {}).error.empty());
        state.camera.position = {0.0, 2.0, 0.0};
    }
    ~Stage() {
        state.menus = nullptr;
        menus.reset(); // (before the UI its screens are on)
    }

    ai::CommandResult run(const char* name, const Json& args = Json::object()) { return commands.execute(name, args, {}); }

    // One frame as the program runs it. True: a menu took its input.
    bool frame(float pixels_per_point = 1.0f) {
        const bool took = menus->update(input, pixels_per_point);
        if (streams) streaming.update(state.scene, state.scene_generation, state.camera.position, SceneFrame{});
        if (!took) play.handle_input(input, false);
        input.clear();
        const double dt = menus->game_seconds(1.0 / 60.0);
        play.before_step(state.scene, state.camera, state.scene_generation, dt);
        physics.update(state.scene, state.scene.take_changes(), dt);
        if (play.playing()) play.after_step(state.camera, dt);
        saves.update(state, dt);
        game_ui->update(state, 1.0 / 60.0, 1920.0f, 1080.0f);
        return took;
    }
};

} // namespace

GIANT_TEST("game menus: Esc pauses play; buttons by mouse, keys and MCP; saves made and loaded; settings; quit") {
    const std::filesystem::path folder = fresh_folder();
    {
        Stage stage(folder, false);
        GIANT_CHECK(stage.device != nullptr);
        if (stage.device == nullptr) return;
        PlayState& play = stage.play;
        GameSaves& saves = stage.saves;
        GameUi& game_ui = *stage.game_ui;
        EditorState& state = stage.state;
        GameMenus& menus = *stage.menus;
        std::vector<platform::InputEvent>& input = stage.input;
        const auto run = [&](const char* name, const Json& args = Json::object()) { return stage.run(name, args); };
        const auto frame = [&](float ppp = 1.0f) { return stage.frame(ppp); };
        // The menus' screens are there, hidden.
        GIANT_CHECK(game_ui.screen("menu.pause") != nullptr && game_ui.screen("menu.saves") != nullptr &&
                    game_ui.screen("menu.settings") != nullptr);
        GIANT_CHECK(run("play", {{"on", true}}).ok && play.playing());

        for (int i = 0; i < 30; ++i) frame(); // standing
        GIANT_CHECK(!menus.paused() && state.camera.vertical_fov_degrees == menus.settings().fov_degrees);
        // Esc: paused, the pause menu shown; Esc again goes back to play.
        input.push_back(key(platform::Key::escape));
        frame();
        frame();
        GIANT_CHECK(menus.menu() == GameMenus::Menu::pause && menus.paused() && play.playing());
        GIANT_CHECK(menus.game_seconds(0.5) == 0.0 && game_ui.values.truthy("menu.pause"));
        GIANT_CHECK(game_ui.screen("menu.pause")->shown("resume"));
        // Held W while paused does not walk it.
        input.push_back(key(platform::Key::w));
        frame();
        GIANT_CHECK(play.input().forward == 0.0f);
        input.push_back(key(platform::Key::escape));
        frame();
        GIANT_CHECK(menus.menu() == GameMenus::Menu::none && !menus.paused());
        frame();
        GIANT_CHECK(menus.menu() == GameMenus::Menu::none); // (the Esc that closed it did not open it again)

        // Keys: Down focuses the first button (Resume), Enter presses it.
        input.push_back(key(platform::Key::escape));
        frame();
        frame();
        GIANT_CHECK(menus.menu() == GameMenus::Menu::pause);
        input.push_back(key(platform::Key::down));
        frame();
        GIANT_CHECK(game_ui.screen("menu.pause")->focused() == "resume");
        input.push_back(key(platform::Key::down));
        frame();
        GIANT_CHECK(game_ui.screen("menu.pause")->focused() == "save");
        input.push_back(key(platform::Key::enter));
        frame();
        frame();
        GIANT_CHECK(menus.menu() == GameMenus::Menu::saves && menus.saving());
        // The list is read on a job: until it is in, nothing is pressed.
        GIANT_CHECK(menus.reading() || menus.message().empty());
        menus.wait();
        frame();
        // No saves yet: "New save" makes save-1, and play goes on.
        GIANT_CHECK(menus.slots().empty() && game_ui.values.truthy("saves.new") && game_ui.values.truthy("saves.empty"));
        GIANT_CHECK(run("ui_click", {{"screen", "menu.saves"}, {"id", "new"}}).value["event"]["id"] == "new");
        frame();
        saves.wait();
        frame();
        GIANT_CHECK(menus.menu() == GameMenus::Menu::none && saves.status().error.empty() && saves.status().saves == 1);
        GIANT_CHECK(saves.status().slot == "save-1" && play.playing());

        // The mouse: Esc, then the pointer on "Load game" (points: half the pixels) and a click.
        input.push_back(key(platform::Key::escape));
        frame(2.0f);
        frame(2.0f);
        Json laid = run("get_ui_screen", {{"name", "menu.pause"}}).value;
        Json load;
        for (const Json& w : laid["widgets"]) {
            if (w["id"] == "load") load = w;
        }
        GIANT_CHECK(load["shown"] == true);
        platform::InputEvent move;
        move.type = platform::InputEvent::Type::mouse_move;
        move.x = static_cast<float>(load["rect"][0].get<double>() + 10.0) / 2.0f;
        move.y = static_cast<float>(load["rect"][1].get<double>() + 10.0) / 2.0f;
        platform::InputEvent click = move;
        click.type = platform::InputEvent::Type::mouse_button;
        click.button = platform::MouseButton::left;
        click.down = true;
        input = {move, click};
        frame(2.0f);
        GIANT_CHECK(menus.menu() == GameMenus::Menu::saves && !menus.saving());
        menus.wait();
        // The save is listed, with its date and play time; loading it stops play (as loads do) and the menu goes.
        Json m = run("get_menu").value;
        GIANT_CHECK(m["slots"].size() == 1 && m["slots"][0]["name"] == "save-1" && m["slots"][0]["of_this_world"] == true);
        GIANT_CHECK(m["slots"][0]["info"].get<std::string>().find("min") != std::string::npos);
        frame();
        GIANT_CHECK(game_ui.values.text("slot.0.name") == "save-1" && game_ui.values.truthy("slot.0.shown") &&
                    !game_ui.values.truthy("slot.1.shown"));
        GIANT_CHECK(run("ui_click", {{"screen", "menu.saves"}, {"id", "slot.0"}}).value["event"]["id"] == "slot.0");
        frame();
        GIANT_CHECK(saves.status().doing == "loading" || saves.status().doing == "applying" || saves.status().loads == 1);
        saves.wait();
        for (int i = 0; i < 5; ++i) frame();
        GIANT_CHECK(menus.menu() == GameMenus::Menu::none && saves.status().loads == 1 && saves.status().error.empty());

        // Settings: over MCP and by its buttons.
        if (!play.playing()) GIANT_CHECK(run("play", {{"on", true}}).ok);
        for (int i = 0; i < 3; ++i) frame();
        GIANT_CHECK(run("open_menu", {{"menu", "settings"}}).value["paused"] == true);
        frame();
        GIANT_CHECK(run("ui_click", {{"screen", "menu.settings"}, {"id", "ui_scale.up"}}).ok);
        GIANT_CHECK(run("ui_click", {{"screen", "menu.settings"}, {"id", "fov.up"}}).ok);
        GIANT_CHECK(run("ui_click", {{"screen", "menu.settings"}, {"id", "look.down"}}).ok);
        frame();
        GIANT_CHECK(std::fabs(menus.settings().ui_scale - 1.1f) < 1e-4f && game_ui.ui_scale == menus.settings().ui_scale);
        GIANT_CHECK(menus.settings().fov_degrees == 75.0f && state.camera.vertical_fov_degrees == 75.0f);
        GIANT_CHECK(menus.settings().look_sensitivity == 0.75f && play.look_sensitivity == 0.75f);
        GIANT_CHECK(std::fabs(game_ui.scale() - 1.1f) < 1e-3f);
        Json set = run("set_game_settings", {{"ui_scale", 2}, {"fov", 110}, {"look_sensitivity", 4}}).value;
        GIANT_CHECK(set["settings"]["ui_scale"] == 2.0 && set["settings"]["fov"] == 110.0);
        GIANT_CHECK(run("ui_click", {{"screen", "menu.settings"}, {"id", "fov.up"}}).ok);
        frame();
        GIANT_CHECK(menus.settings().fov_degrees == 110.0f); // (at most 110)
        GIANT_CHECK(!run("set_game_settings", {{"fov", 200}}).ok);
        GIANT_CHECK(run("ui_click", {{"screen", "menu.settings"}, {"id", "back"}}).ok);
        frame();
        GIANT_CHECK(menus.menu() == GameMenus::Menu::pause);

        // Held keys: an Esc repeating does not shut and reopen the menu, nor a held Enter press again.
        platform::InputEvent held = key(platform::Key::escape);
        held.repeat = true;
        input = {held};
        frame();
        frame();
        GIANT_CHECK(menus.menu() == GameMenus::Menu::pause);
        // The focus left on a button goes when a menu opens again (Enter does not press it).
        game_ui.focus("menu.pause", "quit");
        input.push_back(key(platform::Key::escape));
        frame();
        GIANT_CHECK(menus.menu() == GameMenus::Menu::none);
        input.push_back(key(platform::Key::escape));
        frame();
        frame();
        GIANT_CHECK(menus.menu() == GameMenus::Menu::pause && game_ui.screen("menu.pause")->focused().empty());
        input.push_back(key(platform::Key::enter));
        frame();
        GIANT_CHECK(play.playing() && menus.menu() == GameMenus::Menu::pause);
        // The menus' screens are not MCP's to load or remove, and their presses are not get_ui_events'.
        GIANT_CHECK(!run("ui_load_screen", {{"name", "menu.pause"}, {"screen", {{"type", "panel"}}}}).ok);
        GIANT_CHECK(!run("ui_remove_screen", {{"name", "menu.saves"}}).ok);
        GIANT_CHECK(run("ui_remove_screen", {{"all", true}}).ok && game_ui.screen("menu.pause") != nullptr);
        GIANT_CHECK(run("ui_click", {{"screen", "menu.pause"}, {"id", "settings"}}).ok);
        GIANT_CHECK(run("get_ui_events").value["events"].empty());
        frame();
        GIANT_CHECK(menus.menu() == GameMenus::Menu::settings);
        GIANT_CHECK(run("ui_click", {{"screen", "menu.settings"}, {"id", "back"}}).ok);
        frame();
        GIANT_CHECK(menus.menu() == GameMenus::Menu::pause);

        // MCP clearing the values does not take the open menu's away.
        GIANT_CHECK(run("ui_set_values", {{"clear", true}, {"values", {{"x", 1}}}}).ok);
        GIANT_CHECK(game_ui.values.truthy("menu.pause"));
        // A load that fails on its job (after the menu went) is a toast.
        const u64 failed = saves.status().failures;
        GIANT_CHECK(saves.begin_load(state, "not-there", false).empty());
        frame();
        saves.wait();
        frame();
        GIANT_CHECK(saves.status().failures == failed + 1 && !saves.status().error.empty());
        GIANT_CHECK(game_ui.toasts() >= 1);
        // An autosave after it does not say the old error again.
        const usize toasts = game_ui.toasts();
        for (int i = 0; i < 3; ++i) frame();
        GIANT_CHECK(game_ui.toasts() <= toasts);

        // Quit to editor: play stops, the camera goes back, the menu goes.
        GIANT_CHECK(run("ui_click", {{"screen", "menu.pause"}, {"id", "quit"}}).ok);
        frame();
        GIANT_CHECK(!play.playing() && menus.menu() == GameMenus::Menu::none && !menus.paused());
        // The game's own screens' events are left for get_ui_events.
        GIANT_CHECK(run("ui_load_screen", {{"name", "hud"}, {"screen", {{"type", "button"}, {"id", "x"}}}}).ok);
        game_ui.press("hud", "x");
        frame();
        GIANT_CHECK(run("get_ui_events").value["events"].size() == 1);

        // Outside play a menu (opened over MCP) takes no keys, and starting play closes it.
        GIANT_CHECK(run("open_menu", {{"menu", "pause"}}).ok && !menus.paused());
        input.push_back(key(platform::Key::down));
        GIANT_CHECK(!frame());
        GIANT_CHECK(run("play", {{"on", true}}).ok);
        frame();
        GIANT_CHECK(menus.menu() == GameMenus::Menu::none && !menus.paused());
        // The game UI hidden: Esc stops play (no menu to show).
        game_ui.show = GameUi::Show::never;
        for (int i = 0; i < 3; ++i) frame();
        input.push_back(key(platform::Key::escape));
        frame();
        frame();
        GIANT_CHECK(!play.playing() && menus.menu() == GameMenus::Menu::none);
        game_ui.show = GameUi::Show::playing;
    }
    std::error_code ec;
    std::filesystem::remove_all(folder, ec);
}

GIANT_TEST("game menus: the Controls page lists the player's keys and the world's labelled binds, by key, and goes back") {
    const std::filesystem::path folder = fresh_folder();
    {
        Stage stage(folder, false);
        GIANT_CHECK(stage.device != nullptr);
        if (stage.device == nullptr) return;
        GameMenus& menus = *stage.menus;
        GameUi& game_ui = *stage.game_ui;
        GIANT_CHECK(game_ui.screen("menu.controls") != nullptr);
        // Two labelled binds and one without (not listed); kept by key whatever order they came in.
        stage.state.scene.key_binds = {{"g", "grow", "{}", "she grows"}, {"page_up", "set_player_view", "{}", "the camera further"},
                                       {"t", "speak", "{}", ""}};
        GIANT_CHECK(stage.run("play", {{"on", true}}).ok);
        stage.frame();
        stage.input.push_back(key(platform::Key::escape));
        stage.frame();
        stage.frame();
        GIANT_CHECK(menus.menu() == GameMenus::Menu::pause && game_ui.screen("menu.pause")->shown("controls"));
        GIANT_CHECK(stage.run("ui_click", {{"screen", "menu.pause"}, {"id", "controls"}}).ok);
        stage.frame();
        GIANT_CHECK(menus.menu() == GameMenus::Menu::controls && menus.paused() && game_ui.values.truthy("menu.controls"));
        GIANT_CHECK(game_ui.values.truthy("controls.0.shown") && game_ui.values.truthy("controls.1.shown") &&
                    !game_ui.values.truthy("controls.2.shown") && !game_ui.values.truthy("controls.more"));
        const Json listed = stage.run("get_menu").value["controls"];
        const usize own = menus.player_controls().size();
        GIANT_CHECK(listed.size() == own + 2 && listed[own]["keys"] == "G" && listed[own]["what"] == "she grows" &&
                    listed[own + 1]["keys"] == "Page Up" && listed[own + 1]["bound"] == true && !listed[0].contains("bound"));
        // Followed while it is open: a bind that does not run (no such key) is not listed.
        stage.state.scene.key_binds.push_back({"h", "grow", "{}", "she shrinks"});
        stage.state.scene.key_binds.push_back({"zz", "grow", "{}", "nothing"});
        stage.frame();
        GIANT_CHECK(game_ui.values.truthy("controls.2.shown") && !game_ui.values.truthy("controls.3.shown"));
        // Esc goes back to the pause menu, as Back does.
        stage.input.push_back(key(platform::Key::escape));
        stage.frame();
        GIANT_CHECK(menus.menu() == GameMenus::Menu::pause);
        GIANT_CHECK(stage.run("open_menu", {{"menu", "controls"}}).value["menu"] == "controls");
        stage.frame(); // (laid out: its Back shown)
        GIANT_CHECK(stage.run("ui_click", {{"screen", "menu.controls"}, {"id", "back"}}).ok);
        stage.frame();
        GIANT_CHECK(menus.menu() == GameMenus::Menu::pause);
        // More than the page holds: the rest counted.
        stage.state.scene.key_binds.clear();
        const std::vector<std::string> keys = {"b", "e", "f", "g", "h", "i", "j", "k", "l", "m", "n", "o", "p", "q",
                                               "r", "t", "u", "v", "x", "y", "z", "f1", "f2", "f3", "f4", "f5", "f6"};
        GIANT_CHECK(keys.size() == GameMenus::k_control_rows + 3);
        for (const std::string& k : keys) stage.state.scene.key_binds.push_back({k, "speak", "{}", "speaks " + k});
        menus.open(GameMenus::Menu::controls);
        GIANT_CHECK(game_ui.values.truthy("controls." + std::to_string(GameMenus::k_control_rows - 1) + ".shown") &&
                    game_ui.values.truthy("controls.more"));
    }
    // Names as a player reads them.
    GIANT_CHECK(GameMenus::key_shown("g") == "G" && GameMenus::key_shown("f1") == "F1" && GameMenus::key_shown("f12") == "F12" &&
                GameMenus::key_shown("page_down") == "Page Down" && GameMenus::key_shown("left_bracket") == "Left Bracket" &&
                GameMenus::key_shown("1") == "1" && GameMenus::key_shown("tab") == "Tab");
    std::error_code ec;
    std::filesystem::remove_all(folder, ec);
}

GIANT_TEST("game menus: the menus in the game's language; Language in the settings goes through the world's") {
    const std::filesystem::path folder = fresh_folder();
    {
        Stage stage(folder, false);
        GIANT_CHECK(stage.device != nullptr);
        if (stage.device == nullptr) return;
        GameMenus& menus = *stage.menus;
        GameUi& game_ui = *stage.game_ui;
        Translations translations;
        stage.state.translations = &translations;
        const auto frame = [&] {
            translations.update(stage.state.scene, stage.state.scene_generation, menus.settings().language, game_ui.values);
            stage.frame();
        };
        GIANT_CHECK(stage.run("play", {{"on", true}}).ok);
        frame();
        GIANT_CHECK(stage.run("open_menu", {{"menu", "pause"}}).ok);
        frame();
        GIANT_CHECK(game_ui.screen("menu.pause")->find("resume")->shown_text == "Resume"); // (the engine's English)
        world::Language en{"en", "English", {{"line.hi", "Hi"}}};
        world::Language fr{"fr", "Français", {{"menu.resume", "Reprendre"}, {"menu.settings", "Paramètres"}, {"menu.on", "Oui"}}};
        stage.state.scene.languages = {en, fr};
        ++stage.state.scene.languages_revision;
        frame();
        GIANT_CHECK(game_ui.screen("menu.pause")->find("resume")->shown_text == "Resume");
        // Settings > Language: French. The pause menu, the settings' words and their values follow.
        GIANT_CHECK(stage.run("open_menu", {{"menu", "settings"}}).ok);
        frame();
        GIANT_CHECK(game_ui.values.text("settings.language") == "English");
        GIANT_CHECK(stage.run("ui_click", {{"screen", "menu.settings"}, {"id", "language.toggle"}}).ok);
        frame();
        frame();
        GIANT_CHECK(menus.settings().language == "fr" && game_ui.values.text("settings.language") == "Français");
        GIANT_CHECK(game_ui.values.text("settings.vsync") == "Oui"); // (the words shown follow the language)
        GIANT_CHECK(stage.run("get_menu").value["settings"]["language"] == "fr");
        GIANT_CHECK(stage.run("open_menu", {{"menu", "pause"}}).ok);
        frame();
        GIANT_CHECK(game_ui.screen("menu.pause")->find("resume")->shown_text == "Reprendre" &&
                    game_ui.screen("menu.pause")->find("settings")->shown_text == "Paramètres" &&
                    game_ui.screen("menu.pause")->find("save")->shown_text == "Save game"); // (not given: the English)
        // The Controls page's words follow too: a move's name, a key's name, and what the page says while a key is
        // waited for, said again in the other language when it changes meanwhile.
        {
            world::Language& french = stage.state.scene.languages[1];
            french.strings["controls.move.jump"] = "sauter";
            french.strings["controls.press_for"] = "Appuyez sur une touche pour « {what} »";
            french.strings["controls.press_a_key"] = "appuyez";
            french.strings["key.space"] = "Espace";
            ++stage.state.scene.languages_revision;
            GIANT_CHECK(stage.run("open_menu", {{"menu", "controls"}}).ok);
            frame();
            frame();
            GIANT_CHECK(game_ui.values.text("keys.jump.0") == "Espace" && game_ui.values.text("keys.forward.0") == "W");
            bool named = false;
            const Json listed = stage.run("get_menu").value["controls"];
            for (const Json& row : listed) named = named || (row.value("move", "") == "jump" && row["what"] == "sauter");
            GIANT_CHECK(named);
            GIANT_CHECK(stage.run("ui_click", {{"screen", "menu.controls"}, {"id", "key.jump.0"}}).ok);
            frame();
            GIANT_CHECK(menus.controls_message() == "Appuyez sur une touche pour « sauter »" && game_ui.values.text("keys.jump.0") == "appuyez");
            GIANT_CHECK(stage.run("set_game_settings", {{"language", "en"}}).ok);
            frame();
            frame();
            GIANT_CHECK(menus.listening() && menus.controls_message() == "Press a key for \"jump (held in water: swim up)\" (Esc: leave it as it is)");
            GIANT_CHECK(game_ui.values.text("keys.jump.0") == "press a key");
            stage.input.push_back(key(platform::Key::escape));
            frame();
            GIANT_CHECK(!menus.listening() && menus.controls_message().empty());
            GIANT_CHECK(stage.run("set_game_settings", {{"language", "fr"}}).ok);
            // A bind's label may be a key of the language's ("{#key}"); one with braces of its own is said as written;
            // past the page's rows the count is said in the language; what French does not give stays English.
            const std::vector<world::KeyBind> binds_before = stage.state.scene.key_binds;
            french.strings["bind.grow"] = "grandir";
            french.strings["controls.more_keys"] = "et {n} autres";
            french.strings["controls.set"] = "« {what} » : {key}";
            french.strings["key.k"] = "touche K";
            ++stage.state.scene.languages_revision;
            stage.state.scene.key_binds = {{"k", "grow", "{}", "{#bind.grow}"}, {"l", "grow", "{}", "the {key} one"}};
            frame();
            frame();
            bool grown = false, braces = false, english = false;
            for (const GameMenus::Control& c : menus.bound_controls()) {
                grown = grown || (c.what == "grandir" && c.keys == "touche K");
                braces = braces || c.what == "the {key} one";
            }
            for (const GameMenus::Control& c : menus.player_controls()) english = english || c.what.starts_with("walk forward");
            GIANT_CHECK(grown && braces);
            GIANT_CHECK(english);
            GIANT_CHECK(!game_ui.values.truthy("controls.more"));
            // The bind set to another key: said in French, with the label's own words.
            GIANT_CHECK(stage.run("ui_click", {{"screen", "menu.controls"}, {"id", "bind.0"}}).ok);
            frame();
            stage.input.push_back(key(platform::Key::p));
            frame();
            GIANT_CHECK(menus.controls_message() == "« grandir » : P");
            GIANT_CHECK(stage.run("set_player_keys", {{"reset", true}}).ok);
            const char* const letters[] = {"5", "b", "6", "f", "g", "h", "i", "j", "k", "l", "m", "n", "o", "p", "q", "r", "t", "u", "v", "x", "y", "z",
                                           "1", "2", "3", "4"};
            stage.state.scene.key_binds.clear();
            for (const char* letter : letters) stage.state.scene.key_binds.push_back({letter, "grow", "{}", std::string("bind ") + letter});
            frame();
            frame();
            GIANT_CHECK(menus.bound_controls().size() == 26 && game_ui.values.text("controls.more") == "et 2 autres");
            // Stress: the language switched a hundred times with the page full and a key waited for; the page keeps up.
            GIANT_CHECK(stage.run("ui_click", {{"screen", "menu.controls"}, {"id", "key.jump.0"}}).ok);
            frame();
            const auto began = std::chrono::steady_clock::now();
            for (int i = 0; i < 100; ++i) {
                GIANT_CHECK(stage.run("set_game_settings", {{"language", i % 2 ? "fr" : "en"}}).ok);
                frame();
            }
            const double each_ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - began).count() / 100.0;
            const auto plain_began = std::chrono::steady_clock::now();
            for (int i = 0; i < 100; ++i) frame();
            const double plain_ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - plain_began).count() / 100.0;
            std::printf("[info] controls page: a language switch and its frame %.3f ms, a frame alone %.3f ms (26 binds, listening)\n", each_ms,
                        plain_ms);
            GIANT_CHECK(menus.listening() && menus.controls_message() == "Appuyez sur une touche pour « sauter »" &&
                        game_ui.values.text("controls.more") == "et 2 autres");
            stage.input.push_back(key(platform::Key::escape));
            frame();
            stage.state.scene.key_binds = binds_before;
            frame();
            GIANT_CHECK(stage.run("open_menu", {{"menu", "pause"}}).ok);
            frame();
        }
        // Round it goes; set_game_settings too; a code that is no code refused.
        GIANT_CHECK(stage.run("set_game_settings", {{"language", "en"}}).ok && menus.settings().language == "en");
        GIANT_CHECK(!stage.run("set_game_settings", {{"language", "EN!"}}).ok);
        // Toasts and subtitles: "{#key}" in them.
        game_ui.toast("{#line.hi}!", 2.0);
        frame();
        GIANT_CHECK(game_ui.localized("{#line.hi}!") == "Hi!" && game_ui.localized("plain {text}") == "plain {text}");
        // The language kept in the settings' text (only when one is picked).
        GameMenus::Settings s;
        GIANT_CHECK(settings_text(s).find("language") == std::string::npos);
        s.language = "pt_br";
        std::vector<std::string> problems;
        GIANT_CHECK(settings_from_text(settings_text(s), problems).language == "pt_br" && problems.empty());
        GIANT_CHECK(settings_from_text(R"({"language": "No Good"})", problems).language.empty() && problems.size() == 1);
        stage.state.translations = nullptr;
    }
    std::error_code ec;
    std::filesystem::remove_all(folder, ec);
}

GIANT_TEST("game menus: the Controls page rebinds the player's moves and the world's keys; play and binds follow; reset") {
    const std::filesystem::path folder = fresh_folder();
    {
        Stage stage(folder, false);
        GIANT_CHECK(stage.device != nullptr);
        if (stage.device == nullptr) return;
        GameMenus& menus = *stage.menus;
        GameUi& game_ui = *stage.game_ui;
        KeyBinds key_binds;
        stage.state.key_binds = &key_binds;
        stage.state.scene.key_binds = {{"g", "grow", "{}", "she grows"}, {"h", "speak", "{}", "hello"}};
        GIANT_CHECK(stage.run("play", {{"on", true}}).ok);
        stage.frame();
        GIANT_CHECK(stage.run("open_menu", {{"menu", "controls"}}).ok);
        stage.frame(); // (laid out: its buttons shown)
        GIANT_CHECK(game_ui.values.text("keys.forward.0") == "W" && game_ui.values.text("keys.forward.1") == "-");
        // Click forward's second key, press Up: taken. Its button said so meanwhile.
        GIANT_CHECK(stage.run("ui_click", {{"screen", "menu.controls"}, {"id", "key.forward.1"}}).ok);
        stage.frame();
        GIANT_CHECK(menus.listening() && menus.listening()->action == PlayerAction::forward && menus.listening()->slot == 1);
        GIANT_CHECK(game_ui.values.text("keys.forward.1") == "press a key" && stage.run("get_menu").value["listening"]["slot"] == 1);
        stage.input.push_back(key(platform::Key::up));
        stage.frame();
        GIANT_CHECK(!menus.listening() && menus.settings().keys.actions[0][1] == platform::Key::up);
        GIANT_CHECK(game_ui.values.text("keys.forward.1") == "Up" && menus.menu() == GameMenus::Menu::controls); // (Up: no focus moved)
        // Jump onto G, the world's "she grows": the bind takes Space.
        GIANT_CHECK(stage.run("ui_click", {{"screen", "menu.controls"}, {"id", "key.jump.0"}}).ok);
        stage.frame();
        stage.input.push_back(key(platform::Key::g));
        stage.frame();
        GIANT_CHECK(menus.settings().keys.actions[static_cast<usize>(PlayerAction::jump)][0] == platform::Key::g);
        GIANT_CHECK(game_ui.values.text("controls.0.keys") == "Space" && game_ui.values.text("controls.0.what") == "she grows");
        GIANT_CHECK(key_binds.keys == menus.settings().keys && stage.play.keys == menus.settings().keys);
        const Json menu = stage.run("get_menu").value;
        GIANT_CHECK(menu["keys"]["jump"][0] == "g" && menu["moved_keys"]["g"] == "space" && menu["controls"].back()["bind"] == "h");
        // Esc while a key waits: left as it was, and the page stays.
        GIANT_CHECK(stage.run("ui_click", {{"screen", "menu.controls"}, {"id", "bind.1"}}).ok);
        stage.frame();
        GIANT_CHECK(menus.listening() && menus.listening()->bind == "h");
        stage.input.push_back(key(platform::Key::escape));
        stage.frame();
        GIANT_CHECK(!menus.listening() && menus.menu() == GameMenus::Menu::controls && menus.settings().keys.bind_key("h") == platform::Key::h);
        // A key the engine has no name for (numpad, caps lock): still waiting, nothing cleared.
        GIANT_CHECK(stage.run("ui_click", {{"screen", "menu.controls"}, {"id", "key.forward.0"}}).ok);
        stage.frame();
        stage.input.push_back(key(platform::Key::unknown));
        stage.frame();
        GIANT_CHECK(menus.listening() && menus.settings().keys.actions[0][0] == platform::Key::w && !menus.controls_message().empty());
        stage.input.push_back(key(platform::Key::escape));
        stage.frame();
        // At UI scale 2 the page is made smaller to fit the window, Back and all.
        GIANT_CHECK(stage.run("set_game_settings", {{"ui_scale", 2.0}}).ok);
        stage.frame();
        stage.frame();
        const ui::Widget* back = game_ui.screen("menu.controls")->find("back");
        const ui::Widget* first = game_ui.screen("menu.controls")->find("key.forward.0");
        GIANT_CHECK(back != nullptr && first != nullptr && back->rect.y + back->rect.h <= 1080.0f && first->rect.y >= 0.0f);
        GIANT_CHECK(stage.run("set_game_settings", {{"ui_scale", 1.0}}).ok);
        stage.frame();
        stage.frame();
        GIANT_CHECK(game_ui.screen("menu.controls")->find("back")->rect.h > 30.0f); // (back to its own size)
        // A bind onto a modifier: refused, said on the page.
        GIANT_CHECK(stage.run("ui_click", {{"screen", "menu.controls"}, {"id", "bind.1"}}).ok);
        stage.frame();
        stage.input.push_back(key(platform::Key::left_ctrl));
        stage.frame();
        GIANT_CHECK(menus.settings().keys.bind_key("h") == platform::Key::h && !menus.controls_message().empty() &&
                    game_ui.values.truthy("controls.message"));
        GIANT_CHECK(menus.controls_message().starts_with("'Left Ctrl' cannot be the key for")); // (the refusal by its code, in the language)
        // Play follows: Up walks forward as W does; Space runs "she grows" now, G (jump's) runs no bind.
        stage.input.push_back(key(platform::Key::escape)); // (back to the pause menu)
        stage.frame();
        GIANT_CHECK(menus.menu() == GameMenus::Menu::pause);
        menus.close();
        stage.frame();
        stage.input.push_back(key(platform::Key::up));
        stage.frame();
        GIANT_CHECK(stage.play.input().forward == 1.0f);
        stage.input.push_back(key(platform::Key::up, false));
        stage.frame();
        GIANT_CHECK(stage.play.input().forward == 0.0f);
        stage.input.push_back(key(platform::Key::w));
        stage.input.push_back(key(platform::Key::up));
        stage.input.push_back(key(platform::Key::w, false));
        stage.frame();
        GIANT_CHECK(stage.play.input().forward == 1.0f); // (one of its two keys let go: still held)
        stage.input.push_back(key(platform::Key::up, false));
        stage.frame();
        GIANT_CHECK(!key_binds.keys.bind_of(platform::Key::g, stage.state.scene.key_binds) &&
                    key_binds.keys.bind_of(platform::Key::space, stage.state.scene.key_binds) == &stage.state.scene.key_binds[0]);
        // press_key presses the key as the player has it now: Space runs "she grows", G (jump's) runs none.
        register_key_bind_commands(stage.commands, stage.state);
        GIANT_CHECK(!stage.run("press_key", {{"key", "g"}}).ok && stage.run("press_key", {{"key", "space"}}).ok);
        key_binds.drop_waiting();
        // set_player_keys: the same changes over MCP; refusals said; reset puts every key back.
        GIANT_CHECK(stage.run("set_player_keys", {{"move", "run"}, {"key", "left_alt"}}).ok);
        GIANT_CHECK(menus.settings().keys.actions[static_cast<usize>(PlayerAction::run)][0] == platform::Key::left_alt);
        GIANT_CHECK(!stage.run("set_player_keys", {{"move", "back"}, {"key", "escape"}}).ok);
        GIANT_CHECK(!stage.run("set_player_keys", {{"bind", "h"}, {"key", "nope"}}).ok);
        GIANT_CHECK(!stage.run("set_player_keys", {{"bind", "h"}, {"slot", 1}, {"key", "j"}}).ok);
        GIANT_CHECK(stage.run("set_player_keys", {{"bind", "h"}, {"key", "j"}}).value["moved_keys"]["h"] == "j");
        GIANT_CHECK(stage.run("open_menu", {{"menu", "controls"}}).ok);
        stage.frame();
        GIANT_CHECK(stage.run("ui_click", {{"screen", "menu.controls"}, {"id", "reset"}}).ok);
        stage.frame();
        GIANT_CHECK(menus.settings().keys == PlayerKeys::defaults() && key_binds.keys == PlayerKeys::defaults());
        GIANT_CHECK(stage.run("set_player_keys", {{"reset", true}}).ok);
        stage.state.key_binds = nullptr;
    }
    std::error_code ec;
    std::filesystem::remove_all(folder, ec);
}

GIANT_TEST("game menus: a new game begins at the world's player start, the main menu standing over the view from it") {
    const std::filesystem::path folder = fresh_folder();
    {
        Stage stage(folder, true);
        GIANT_CHECK(stage.device != nullptr);
        if (stage.device == nullptr) return;
        GameMenus& menus = *stage.menus;
        PlayState& play = stage.play;
        stage.state.scene.player_start = world::PlayerStart{{12.0, 6.0, -9.0}, 90.0f};
        stage.state.camera.pitch_degrees = -40.0f;
        menus.wait();
        GIANT_CHECK(stage.frame() && menus.menu() == GameMenus::Menu::main);
        // The menu's view is the start's: what a new game needs comes in behind it.
        // (Where the eyes will be: over the floor under the point, once the floor's body is in.)
        GIANT_CHECK(std::fabs(stage.state.camera.position.x - 12.0) < 0.01 && std::fabs(stage.state.camera.position.z + 9.0) < 0.01 &&
                    stage.state.camera.position.y <= 6.0 && stage.state.camera.yaw_degrees == 90.0f &&
                    stage.state.camera.pitch_degrees == 0.0f);
        const auto new_game = [&] {
            GIANT_CHECK(stage.run("ui_click", {{"screen", "menu.main"}, {"id", "new"}}).ok);
            for (u32 i = 0; i < GameMenus::k_quiet_frames + 6 && !play.playing(); ++i) stage.frame();
            stage.frame();
            GIANT_CHECK(play.playing() && menus.menu() == GameMenus::Menu::none);
            for (int i = 0; i < 30; ++i) stage.frame();
            return stage.run("get_player").value;
        };
        Json player = new_game();
        // On the floor under the start, looking along it.
        GIANT_CHECK(std::fabs(player["position"][0].get<double>() - 12.0) < 0.05 && std::fabs(player["position"][2].get<double>() + 9.0) < 0.05 &&
                    std::fabs(player["position"][1].get<double>()) < 0.05 && player["on_ground"] == true && player["yaw"] == 90.0);
        // Walked off, back at the main menu, the start moved meanwhile: the next new game begins at the new one.
        const auto to_the_menu = [&] {
            GIANT_CHECK(stage.run("open_menu", {{"menu", "pause"}}).ok);
            stage.frame();
            GIANT_CHECK(stage.run("ui_click", {{"screen", "menu.pause"}, {"id", "quit"}}).ok);
            for (int i = 0; i < 4; ++i) stage.frame();
            menus.wait();
            stage.frame();
            GIANT_CHECK(menus.menu() == GameMenus::Menu::main && !play.playing());
        };
        GIANT_CHECK(stage.run("set_player_input", {{"forward", 1}}).ok);
        for (int i = 0; i < 60; ++i) stage.frame();
        to_the_menu();
        stage.state.scene.player_start = world::PlayerStart{{-15.0, 4.0, 3.0}, -45.0f};
        player = new_game();
        GIANT_CHECK(std::fabs(player["position"][0].get<double>() + 15.0) < 0.05 && std::fabs(player["position"][2].get<double>() - 3.0) < 0.05 &&
                    player["on_ground"] == true && player["yaw"] == -45.0);
        // The start taken away: the next new game begins under the view the program opened with.
        to_the_menu();
        GIANT_CHECK(stage.run("set_player_start", {{"clear", true}}).ok);
        player = new_game();
        GIANT_CHECK(std::fabs(player["position"][0].get<double>()) < 0.05 && std::fabs(player["position"][2].get<double>()) < 0.05 &&
                    player["on_ground"] == true);
    }
    std::error_code ec;
    std::filesystem::remove_all(folder, ec);
}

GIANT_TEST("game menus: run as a game the main menu leads: new game, quit to menu, continue, load, and out only by Quit") {
    const std::filesystem::path folder = fresh_folder();
    const std::filesystem::path other = fresh_folder();
    {
        Stage stage(folder, true);
        GIANT_CHECK(stage.device != nullptr);
        if (stage.device == nullptr) return;
        GameMenus& menus = *stage.menus;
        GameUi& ui = *stage.game_ui;
        PlayState& play = stage.play;
        const auto settle = [&] {
            menus.wait();
            stage.frame();
        };
        // (Through the loading screen: a few frames more than its quiet ones.)
        const auto into_play = [&] {
            for (u32 i = 0; i < GameMenus::k_quiet_frames + 4 && !play.playing(); ++i) stage.frame();
            stage.frame(); // (the frame the menus see play begun in)
        };
        // From the first frame the main menu stands, named for the world, and its input is the menu's.
        GIANT_CHECK(stage.frame() && menus.menu() == GameMenus::Menu::main && !play.playing() && !menus.paused());
        settle();
        GIANT_CHECK(ui.values.truthy("menu.main") && ui.showing(stage.state) && ui.screen("menu.main")->shown("new"));
        GIANT_CHECK(ui.values.text("menu.title") == folder.filename().string());
        GIANT_CHECK(!ui.values.truthy("menu.continue") && !ui.values.truthy("menu.message")); // no game saved yet; nothing wrong
        // Esc does not leave it; the keys move through it.
        stage.input.push_back(key(platform::Key::escape));
        stage.frame();
        GIANT_CHECK(menus.menu() == GameMenus::Menu::main && !stage.state.quit_requested);
        // Settings and back; the saves and back (Esc): to the main menu, not out of the menus.
        GIANT_CHECK(stage.run("ui_click", {{"screen", "menu.main"}, {"id", "settings"}}).ok);
        stage.frame();
        GIANT_CHECK(menus.menu() == GameMenus::Menu::settings);
        GIANT_CHECK(stage.run("ui_click", {{"screen", "menu.settings"}, {"id", "back"}}).ok);
        stage.frame();
        GIANT_CHECK(menus.menu() == GameMenus::Menu::main);
        GIANT_CHECK(stage.run("ui_click", {{"screen", "menu.main"}, {"id", "load"}}).ok);
        stage.frame();
        GIANT_CHECK(menus.menu() == GameMenus::Menu::saves && !menus.saving());
        stage.input.push_back(key(platform::Key::escape));
        stage.frame();
        GIANT_CHECK(menus.menu() == GameMenus::Menu::main);
        settle();
        // New game by the keys: Down to it (Continue is not shown), Enter.
        stage.input.push_back(key(platform::Key::down));
        stage.frame();
        GIANT_CHECK(ui.screen("menu.main")->focused() == "new");
        stage.input.push_back(key(platform::Key::enter));
        stage.frame();
        // First the loading screen, over everything, while the world round the player comes in: here it
        // is all in, so it stands for the quiet frames and no longer. Esc does not leave it, and it is not play.
        GIANT_CHECK(menus.menu() == GameMenus::Menu::loading && menus.loading().on && !play.playing() && !menus.paused());
        GIANT_CHECK(stage.run("get_menu").value["menu"] == "loading" && stage.run("get_menu").value["loading"]["on"] == true);
        stage.input.push_back(key(platform::Key::escape));
        GIANT_CHECK(stage.frame()); // (its input is the screen's, not play's)
        GIANT_CHECK(ui.values.truthy("menu.loading") && !ui.values.truthy("menu.main") && ui.screen("menu.loading") != nullptr);
        for (u32 i = 3; i < GameMenus::k_quiet_frames; ++i) stage.frame();
        GIANT_CHECK(menus.menu() == GameMenus::Menu::loading && !play.playing());
        GIANT_CHECK(ui.values.number("loading.progress") > 0.5 && ui.values.number("loading.progress") < 1.0);
        into_play();
        GIANT_CHECK(play.playing() && menus.menu() == GameMenus::Menu::none && !menus.loading().on);
        GIANT_CHECK(!ui.values.truthy("menu.loading"));
        for (int i = 0; i < 30; ++i) stage.frame();
        // Esc pauses; the pause menu's Quit says where it leads, and leads there: play over, the main menu again.
        stage.input.push_back(key(platform::Key::escape));
        stage.frame();
        stage.frame();
        GIANT_CHECK(menus.menu() == GameMenus::Menu::pause && ui.values.text("menu.quit") == "Quit to menu");
        // A game saved first (from the pause menu).
        GIANT_CHECK(stage.run("ui_click", {{"screen", "menu.pause"}, {"id", "save"}}).ok);
        stage.frame();
        settle();
        GIANT_CHECK(stage.run("ui_click", {{"screen", "menu.saves"}, {"id", "new"}}).ok);
        stage.frame();
        stage.saves.wait();
        stage.frame();
        GIANT_CHECK(play.playing() && menus.menu() == GameMenus::Menu::none);
        stage.input.push_back(key(platform::Key::escape));
        stage.frame();
        stage.frame();
        GIANT_CHECK(stage.run("ui_click", {{"screen", "menu.pause"}, {"id", "quit"}}).ok);
        stage.frame();
        stage.frame();
        GIANT_CHECK(!play.playing() && menus.menu() == GameMenus::Menu::main && !stage.state.quit_requested);
        // Continue is there now, and plays the saved game.
        settle();
        GIANT_CHECK(ui.values.truthy("menu.continue") && ui.screen("menu.main")->shown("continue"));
        GIANT_CHECK(stage.run("ui_click", {{"screen", "menu.main"}, {"id", "continue"}}).ok);
        stage.frame();
        // The loading screen at once, over the game being read (not the world it is about to replace).
        GIANT_CHECK(menus.menu() == GameMenus::Menu::loading && menus.loading().on && menus.loading().shown == 2);
        stage.saves.wait();
        // The loaded game was saved in play, so it plays as soon as it is in, held still behind the
        // loading screen until its world is in too: then it goes on.
        for (int i = 0; i < 8 && !play.playing(); ++i) {
            stage.frame();
            GIANT_CHECK(menus.menu() == GameMenus::Menu::loading);
        }
        stage.frame(); // (the frame the menus see it playing in: the screen stays)
        GIANT_CHECK(menus.menu() == GameMenus::Menu::loading && menus.loading().on && play.playing() && menus.paused());
        GIANT_CHECK(menus.game_seconds(1.0) == 0.0);
        for (u32 i = 0; i < GameMenus::k_quiet_frames + 4 && menus.menu() != GameMenus::Menu::none; ++i) stage.frame();
        stage.frame();
        GIANT_CHECK(play.playing() && menus.menu() == GameMenus::Menu::none && !menus.paused() && !menus.loading().on);
        // Play stopped by anything else (a command) leads to the main menu too, never to nothing.
        GIANT_CHECK(stage.run("play", {{"on", false}}).ok);
        stage.saves.wait();
        for (int i = 0; i < 64 && menus.menu() != GameMenus::Menu::main; ++i) stage.frame(); // (once the loaded game is all in)
        GIANT_CHECK(menus.menu() == GameMenus::Menu::main);
        // A new game is the world as authored: nothing of the game played before is in it.
        settle();
        GIANT_CHECK(!stage.saves.status().base_slot.empty()); // (the loaded game's)
        stage.state.camera.position = {9.0, 2.0, 9.0};        // (wherever the last game left the view)
        GIANT_CHECK(stage.run("ui_click", {{"screen", "menu.main"}, {"id", "new"}}).ok);
        into_play();
        GIANT_CHECK(play.playing() && stage.saves.status().base_slot.empty());
        GIANT_CHECK(play.player() && std::abs(play.player()->position.x) < 0.5); // from where the program opened, not from there
        const auto to_the_menu = [&] {
            GIANT_CHECK(stage.run("open_menu", {{"menu", "pause"}}).ok);
            stage.frame();
            GIANT_CHECK(stage.run("ui_click", {{"screen", "menu.pause"}, {"id", "quit"}}).ok);
            stage.frame();
            stage.frame();
            GIANT_CHECK(!play.playing() && menus.menu() == GameMenus::Menu::main);
            settle();
        };
        to_the_menu();
        // A game saved outside play (as the editor saves one), loaded from the pause menu's saves, is played:
        // the load stops the play it was begun in, and the menus start the loaded game.
        GIANT_CHECK(stage.run("save_game", {{"slot", "outside"}, {"wait", true}}).ok);
        GIANT_CHECK(stage.run("ui_click", {{"screen", "menu.main"}, {"id", "new"}}).ok);
        into_play();
        GIANT_CHECK(play.playing());
        GIANT_CHECK(stage.run("open_menu", {{"menu", "pause"}}).ok);
        stage.frame();
        GIANT_CHECK(stage.run("ui_click", {{"screen", "menu.pause"}, {"id", "load"}}).ok);
        stage.frame();
        settle();
        GIANT_CHECK(!menus.slots().empty() && menus.slots()[0].name == "outside");
        // Back from the saves in play leads to the pause menu, as in the editor.
        GIANT_CHECK(stage.run("ui_click", {{"screen", "menu.saves"}, {"id", "back"}}).ok);
        stage.frame();
        GIANT_CHECK(menus.menu() == GameMenus::Menu::pause && play.playing());
        GIANT_CHECK(stage.run("ui_click", {{"screen", "menu.pause"}, {"id", "load"}}).ok);
        stage.frame();
        settle();
        GIANT_CHECK(stage.run("ui_click", {{"screen", "menu.saves"}, {"id", "slot.0"}}).ok);
        stage.frame();
        // (The game played is held still under it, until the load is in and has stopped it: within this frame, if read that fast.)
        GIANT_CHECK(menus.menu() == GameMenus::Menu::loading && (menus.paused() || !stage.saves.busy()));
        stage.frame();
        stage.saves.wait();
        for (int i = 0; i < 64 && (stage.saves.busy() || !play.playing()); ++i) {
            GIANT_CHECK(menus.menu() == GameMenus::Menu::loading); // (through the load stopping the play it was begun in)
            stage.frame();
        }
        stage.frame();
        GIANT_CHECK(play.playing() && menus.menu() == GameMenus::Menu::none && menus.notice().empty());
        to_the_menu();
        // A save that cannot be loaded after all (its files damaged): no game is begun in its place; the
        // main menu stands and says why, and goes on saying it once the saves are read.
        for (const auto& entry : std::filesystem::recursive_directory_iterator(GameSaves::root(stage.state) / "outside")) {
            if (!entry.is_regular_file() || entry.path().filename().string().starts_with("save")) continue;
            std::ofstream(entry.path(), std::ios::binary | std::ios::trunc) << "not what was saved";
        }
        GIANT_CHECK(stage.run("ui_click", {{"screen", "menu.main"}, {"id", "continue"}}).ok); // (the newest: that one)
        stage.frame();
        GIANT_CHECK(menus.menu() == GameMenus::Menu::loading);
        stage.saves.wait();
        for (int i = 0; i < 64 && (stage.saves.busy() || menus.menu() != GameMenus::Menu::main); ++i) stage.frame();
        GIANT_CHECK(!play.playing() && menus.menu() == GameMenus::Menu::main);
        GIANT_CHECK(menus.notice().starts_with("That game could not be loaded") && ui.values.truthy("menu.message"));
        settle();
        GIANT_CHECK(!menus.notice().empty() && ui.values.truthy("menu.message"));
        // Quit ends the program.
        settle();
        GIANT_CHECK(stage.run("ui_click", {{"screen", "menu.main"}, {"id", "quit"}}).ok);
        stage.frame();
        GIANT_CHECK(stage.state.quit_requested);
    }
    {
        // The editor has no main menu: it cannot be opened there, and its pause menu says where its Quit leads.
        Stage stage(other, false);
        GIANT_CHECK(stage.device != nullptr);
        if (stage.device != nullptr) {
            stage.frame();
            GIANT_CHECK(stage.menus->menu() == GameMenus::Menu::none);
            stage.menus->open(GameMenus::Menu::main);
            GIANT_CHECK(stage.menus->menu() == GameMenus::Menu::none && stage.game_ui->values.text("menu.quit") == "Quit to editor");
        }
    }
    std::error_code ec;
    std::filesystem::remove_all(folder, ec);
    std::filesystem::remove_all(other, ec);
}

GIANT_TEST("game menus: the loading screen stands while the world round the player comes in, and no longer than it may") {
    const std::filesystem::path folder = fresh_folder();
    {
        Stage stage(folder, true);
        GIANT_CHECK(stage.device != nullptr);
        if (stage.device == nullptr) return;
        GameMenus& menus = *stage.menus;
        PlayState& play = stage.play;
        GameUi& ui = *stage.game_ui;
        SceneFrame frame;
        stage.streams = false;
        const auto stream = [&] { stage.streaming.update(stage.state.scene, stage.state.scene_generation, stage.state.camera.position, frame); };
        // The world as authored and opened again: nothing of it in the scene (and nothing streams here
        // but when the test says so), the main menu standing.
        const auto reopened = [&](bool first) {
            if (!first) GIANT_CHECK(stage.run("play", {{"on", false}}).ok);
            GIANT_CHECK(stage.run("open_world", {{"folder", path_to_utf8(folder)}, {"discard_unsaved", true}}).ok);
            GIANT_CHECK(stage.state.scene.size() == 0);
            for (int i = 0; i < 4; ++i) stage.frame();
            menus.wait();
            stage.frame();
            GIANT_CHECK(menus.menu() == GameMenus::Menu::main);
        };
        // Two cells: the floor's, and one beside it with a thing in it.
        world::Entity thing;
        thing.shape = world::Shape::cube;
        thing.transform.position = {world::k_cell_size + 8.0, 1.0, 8.0};
        stage.state.scene.add(thing);
        GIANT_CHECK(stage.run("save_world").ok);
        reopened(true);
        GIANT_CHECK(stage.run("ui_click", {{"screen", "menu.main"}, {"id", "new"}}).ok);
        stage.frame();
        // The screen is over every other (a layer no screen a game loads can have), and the bar starts empty.
        GIANT_CHECK(ui.layer("menu.loading") == GameUi::k_top_layer && menus.loading().shown == 1);
        std::string refused;
        GIANT_CHECK(!ui.load_screen("over", R"({"type": "panel"})", GameUi::k_top_layer, refused) && !refused.empty());
        GIANT_CHECK(ui.load_screen("over", R"({"type": "panel"})", GameUi::k_max_layer, refused) && ui.screen_names().back() == "menu.loading");
        // Frames in which streaming has not looked at the world are not quiet ones: the screen stands.
        for (u32 i = 0; i < GameMenus::k_quiet_frames * 2; ++i) stage.frame();
        GIANT_CHECK(menus.menu() == GameMenus::Menu::loading && menus.loading().cells == 0 && menus.loading().progress == 0.0f);
        // Its cells being read, not yet taken: the screen stands, however many frames pass, and says what is to come.
        stream();
        for (u32 i = 0; i < GameMenus::k_quiet_frames * 4; ++i) stage.frame();
        GIANT_CHECK(menus.menu() == GameMenus::Menu::loading && menus.loading().on && !play.playing());
        GIANT_CHECK(menus.loading().cells == 2 && menus.loading().progress == 0.0f && !menus.loading().game);
        Json told = stage.run("get_menu").value;
        GIANT_CHECK(told["menu"] == "loading" && told["loading"]["on"] == true && told["loading"]["cells"] == 2);
        GIANT_CHECK(told["loading"]["game"] == false && told["loading"]["textures"] == 0 && told["loading"]["ground"] == 0);
        GIANT_CHECK(told["loading"]["progress"] == 0.0 && told["loading"]["shown"] == 1);
        // The cells stream in: the bar goes forward and never back, and a few quiet frames after the
        // last, play begins, on the ground that came.
        float before = 0.0f;
        bool between = false, forward = true;
        for (int i = 0; i < 400 && !play.playing(); ++i) {
            stage.streaming.finish_reads();
            stream();
            stage.frame();
            forward = forward && menus.loading().progress >= before;
            before = menus.loading().progress;
            between = between || (before > 0.0f && before < 1.0f && menus.loading().on);
            if (menus.loading().on && menus.loading().cells != 0) GIANT_CHECK(before <= 0.9f);
        }
        GIANT_CHECK(forward && between && menus.loading().progress == 1.0f);
        GIANT_CHECK(ui.values.number("loading.progress") == 1.0);
        stage.frame();
        GIANT_CHECK(play.playing() && menus.menu() == GameMenus::Menu::none && !menus.loading().on && stage.state.scene.size() == 2);
        GIANT_CHECK(menus.notice().empty() && stage.streaming.coming() == 0);
        told = stage.run("get_menu").value;
        GIANT_CHECK(told["menu"] == "none" && told["loading"]["on"] == false && told["loading"]["shown"] == 1);

        // Fast travel in play: the loading screen stands again while the world round the new place
        // comes in (here the voxel world, as the last frame said), the player there already and
        // still playing behind it; once it is in, play goes on.
        GIANT_CHECK(!stage.run("travel_player", {{"position", {0.0, std::numeric_limits<double>::infinity(), 0.0}}}).ok);
        GIANT_CHECK(!menus.loading().on);
        stage.state.scene_stats.voxel_pending = 5;
        stage.state.scene_stats.voxel_built = 1;
        play.world_coming = true; // (as the program says each frame while the screen stands)
        const ai::CommandResult went = stage.run("travel_player", {{"position", {world::k_cell_size + 8.0, 30.0, 40.0}}, {"yaw", 90}});
        GIANT_CHECK(went.ok && went.value["playing"] == true);
        GIANT_CHECK(std::fabs(went.value["position"][0].get<double>() - (world::k_cell_size + 8.0)) < 0.01 &&
                    std::fabs(went.value["position"][2].get<double>() - 40.0) < 0.01 && went.value["yaw"] == 90.0);
        stage.frame();
        GIANT_CHECK(menus.menu() == GameMenus::Menu::loading && menus.loading().on && menus.loading().shown == 2 && play.playing());
        // (Not put down in the screen's first frames, when nothing is known to come yet: held at the point.)
        GIANT_CHECK(play.travelling() && play.waiting_for_ground());
        stage.frame();
        GIANT_CHECK(play.travelling() && std::fabs(stage.state.camera.position.y - 30.0) < 0.01);
        // (Behind the screen no second travel: it stands on, shown once.)
        GIANT_CHECK(!stage.run("travel_player", {{"position", {0.0, 30.0, 0.0}}}).ok && menus.loading().shown == 2);
        for (u32 i = 0; i < GameMenus::k_quiet_frames * 4; ++i) {
            stream();
            stage.frame();
        }
        GIANT_CHECK(menus.menu() == GameMenus::Menu::loading && menus.loading().voxels == 5 && play.playing());
        // (The rest in: put down behind the screen, which waits on for the GPU's part round where it stands.)
        GIANT_CHECK(!play.travelling());
        GIANT_CHECK(std::fabs(stage.state.camera.position.x - (world::k_cell_size + 8.0)) < 0.01); // (the view is the player's)
        stage.state.scene_stats.voxel_pending = 0;
        stage.state.scene_stats.voxel_built = 0;
        for (u32 i = 0; i < GameMenus::k_quiet_frames * 2; ++i) {
            stream();
            stage.frame();
        }
        stage.frame();
        play.world_coming = false;
        GIANT_CHECK(play.playing() && menus.menu() == GameMenus::Menu::none && !menus.loading().on);
        GIANT_CHECK(std::fabs(stage.state.camera.position.x - (world::k_cell_size + 8.0)) < 0.01);
        GIANT_CHECK(!play.travelling() && !play.waiting_for_ground()); // (put down)
        // Under a menu no travel: the menu stays, the player where it was, no screen shown.
        GIANT_CHECK(stage.run("open_menu", {{"menu", "pause"}}).ok);
        GIANT_CHECK(!stage.run("travel_player", {{"position", {0.0, 30.0, 0.0}}}).ok);
        GIANT_CHECK(menus.menu() == GameMenus::Menu::pause && menus.loading().shown == 2);
        GIANT_CHECK(std::fabs(stage.state.camera.position.x - (world::k_cell_size + 8.0)) < 0.01);
        GIANT_CHECK(stage.run("open_menu", {{"menu", "none"}}).ok && menus.menu() == GameMenus::Menu::none);

        // The GPU still at it once the rest is in (voxel bricks to build, as the last frame said): the
        // screen stands for it, and says so; once done, play begins.
        const auto streamed_in = [&] {
            for (int i = 0; i < 400 && menus.loading().cells + static_cast<u32>(menus.loading().progress == 0.0f) != 0; ++i) {
                stage.streaming.finish_reads();
                stream();
                stage.frame();
            }
        };
        reopened(false);
        stage.state.scene_stats.voxel_pending = 7;
        GIANT_CHECK(stage.run("ui_click", {{"screen", "menu.main"}, {"id", "new"}}).ok);
        stage.frame();
        const DVec3 found = stage.state.camera.position; // the view the screen found
        streamed_in();
        for (u32 i = 0; i < GameMenus::k_quiet_frames * 4; ++i) {
            stream();
            stage.frame();
        }
        GIANT_CHECK(menus.menu() == GameMenus::Menu::loading && !play.playing() && menus.loading().cells == 0);
        GIANT_CHECK(menus.loading().voxels == 7 && menus.loading().progress < 1.0f);
        told = stage.run("get_menu").value;
        GIANT_CHECK(told["loading"]["voxels"] == 7 && told["loading"]["light"] == 0 && told["loading"]["shadows"] == 0 &&
                    told["loading"]["geometry"] == 0);
        GIANT_CHECK(told["loading"]["scatter"] == 0 && told["loading"]["far_ground"] == 0 && told["loading"]["poses"] == 0);
        // What the GPU makes round the view is made round where the player's eyes will be: the view
        // is there already while the screen stands, and play's first frame looks from the same place
        // (else the voxel world's window moves as play begins, and a slab of it is to build again).
        const DVec3 made_for = stage.state.camera.position;
        GIANT_CHECK(length(made_for - found) > 0.1 && length(made_for - play.eye_at_start(stage.state.scene, found)) < 1e-6);
        // (With the voxel world turned off, what it last said is not waited for.)
        stage.state.render_settings.voxel_world = false;
        for (u32 i = 0; i < GameMenus::k_quiet_frames * 2 && !play.playing(); ++i) {
            stream();
            stage.frame();
        }
        stage.frame();
        GIANT_CHECK(play.playing() && menus.menu() == GameMenus::Menu::none && menus.loading().progress == 1.0f);
        GIANT_CHECK(length(stage.state.camera.position - made_for) < 0.05);
        // (Play was started from the view found: stopped, the view is back there.)
        GIANT_CHECK(stage.run("play", {{"on", false}}).ok);
        GIANT_CHECK(length(stage.state.camera.position - found) < 1e-6);
        GIANT_CHECK(stage.run("play", {{"on", true}}).ok);
        stage.frame();
        GIANT_CHECK(menus.loading().voxels == 0);
        stage.state.render_settings.voxel_world = true;
        stage.state.scene_stats.voxel_pending = 0;
        // Shadow pages that are never drawn (a pool too small): waited for no longer than the GPU's most,
        // and the loading still ends in full (they are not the world's, which is in).
        reopened(false);
        stage.state.scene_stats.shadow_behind = 3;
        GIANT_CHECK(stage.run("ui_click", {{"screen", "menu.main"}, {"id", "new"}}).ok);
        stage.frame();
        streamed_in();
        for (u32 i = 0; i < GameMenus::k_quiet_frames * 4; ++i) {
            stream();
            stage.frame();
        }
        GIANT_CHECK(menus.menu() == GameMenus::Menu::loading && !play.playing() && menus.loading().shadows == 3);
        menus.loading_gpu_waited(GameMenus::k_most_gpu_seconds + 1.0);
        for (u32 i = 0; i < GameMenus::k_quiet_frames * 2 && !play.playing(); ++i) {
            stream();
            stage.frame();
        }
        stage.frame();
        GIANT_CHECK(play.playing() && menus.menu() == GameMenus::Menu::none && menus.loading().progress == 1.0f);
        stage.state.scene_stats.shadow_behind = 0;
        // The voxel world still being built (bricks built in the last frame) is waited for past that,
        // and no longer than the GPU's most in all (work that never ends, a device too slow).
        reopened(false);
        stage.state.scene_stats.voxel_pending = 9;
        stage.state.scene_stats.voxel_built = 1;
        GIANT_CHECK(stage.run("ui_click", {{"screen", "menu.main"}, {"id", "new"}}).ok);
        stage.frame();
        streamed_in();
        for (u32 i = 0; i < GameMenus::k_quiet_frames * 4; ++i) {
            stream();
            stage.frame();
        }
        GIANT_CHECK(menus.menu() == GameMenus::Menu::loading && !play.playing() && menus.loading().voxels == 9);
        menus.loading_gpu_waited(GameMenus::k_most_gpu_seconds + 1.0);
        for (u32 i = 0; i < GameMenus::k_quiet_frames * 2; ++i) {
            stream();
            stage.frame();
        }
        GIANT_CHECK(menus.menu() == GameMenus::Menu::loading && !play.playing());
        menus.loading_gpu_waited(GameMenus::k_most_gpu_seconds_in_all);
        for (u32 i = 0; i < GameMenus::k_quiet_frames * 2 && !play.playing(); ++i) {
            stream();
            stage.frame();
        }
        stage.frame();
        GIANT_CHECK(play.playing() && menus.menu() == GameMenus::Menu::none && menus.loading().progress == 1.0f);
        stage.state.scene_stats.voxel_pending = 0;
        stage.state.scene_stats.voxel_built = 0;

        // A world that never comes in (read, never taken): the screen stands up to the longest it may,
        // in seconds of frames, and then play is begun anyway.
        reopened(false);
        GIANT_CHECK(stage.run("ui_click", {{"screen", "menu.main"}, {"id", "new"}}).ok);
        stage.frame();
        stream();
        for (u32 i = 0; i < GameMenus::k_quiet_frames * 2; ++i) stage.frame();
        GIANT_CHECK(menus.menu() == GameMenus::Menu::loading && menus.loading().cells == 2 && menus.loading().shown == 6);
        menus.loading_waited(GameMenus::k_most_loading_seconds - 5.0);
        stage.frame();
        GIANT_CHECK(menus.menu() == GameMenus::Menu::loading && !play.playing());
        menus.loading_waited(6.0);
        stage.frame();
        stage.frame();
        GIANT_CHECK(play.playing() && menus.menu() == GameMenus::Menu::none && !menus.loading().on && menus.loading().progress < 1.0f);

        // Another menu opened by a command while it loads: the loading is off, and play does not begin behind it.
        reopened(false);
        GIANT_CHECK(stage.run("ui_click", {{"screen", "menu.main"}, {"id", "new"}}).ok);
        stage.frame();
        GIANT_CHECK(menus.loading().on && menus.loading().shown == 7);
        GIANT_CHECK(stage.run("open_menu", {{"menu", "settings"}}).ok);
        for (u32 i = 0; i < GameMenus::k_quiet_frames * 2; ++i) {
            stage.streaming.finish_reads();
            stream();
            stage.frame();
        }
        GIANT_CHECK(menus.menu() == GameMenus::Menu::settings && !menus.loading().on && !play.playing());
        menus.open(GameMenus::Menu::main);
        stage.frame();

        // Play begun by a command while it loads: the screen goes, the game is played.
        reopened(false);
        GIANT_CHECK(stage.run("ui_click", {{"screen", "menu.main"}, {"id", "new"}}).ok);
        stage.frame();
        GIANT_CHECK(menus.menu() == GameMenus::Menu::loading);
        GIANT_CHECK(stage.run("play", {{"on", true}}).ok);
        stage.frame();
        stage.frame();
        GIANT_CHECK(play.playing() && menus.menu() == GameMenus::Menu::none && !menus.loading().on);

        // A cell whose file cannot be read is not waited for: play begins with the rest.
        std::filesystem::path damaged;
        for (const auto& entry : std::filesystem::directory_iterator(folder / "cells")) {
            const auto text = read_text_file(entry.path());
            if (text && text->find("cube") != std::string::npos) damaged = entry.path();
        }
        GIANT_CHECK(!damaged.empty());
        std::ofstream(damaged, std::ios::binary | std::ios::trunc) << "{ not a cell";
        reopened(false);
        GIANT_CHECK(stage.run("ui_click", {{"screen", "menu.main"}, {"id", "new"}}).ok);
        for (int i = 0; i < 400 && !play.playing(); ++i) {
            stage.streaming.finish_reads();
            stream();
            stage.frame();
        }
        GIANT_CHECK(play.playing() && stage.streaming.stats().failed == 1 && stage.state.scene.size() == 1);
    }
    {
        // The loading screen is the menus' own to show: it cannot be opened by name (nothing would end it).
        Stage stage(folder / "editor", false);
        GIANT_CHECK(stage.device != nullptr);
        if (stage.device != nullptr) {
            stage.frame();
            stage.menus->open(GameMenus::Menu::loading);
            stage.frame();
            GIANT_CHECK(stage.menus->menu() == GameMenus::Menu::none && !stage.menus->loading().on && stage.menus->loading().shown == 0);
        }
    }
    std::error_code ec;
    std::filesystem::remove_all(folder, ec);
}

GIANT_TEST("game menus: the Accessibility page sets the colour-blind filter, the subtitles and run pressed once; kept as text; back to the settings") {
    const std::filesystem::path folder = std::filesystem::temp_directory_path() / "giant_menus_access";
    std::error_code gone;
    std::filesystem::remove_all(folder, gone);
    {
        Stage st(folder, false);
        if (st.device == nullptr) return;
        GameMenus& menus = *st.menus;
        GameUi& ui = *st.game_ui;
        const auto click = [&](const char* id) {
            GIANT_CHECK(st.run("ui_click", {{"screen", "menu.access"}, {"id", id}}).ok);
            st.frame();
        };
        // As it starts: nothing changed, the subtitles exactly as they always were, and the file says nothing of it.
        const GameMenus::Settings fresh = menus.settings();
        GIANT_CHECK(fresh.colour_filter == render::ColourFilter::none && fresh.subtitles && fresh.subtitle_background == 0.6f && !fresh.run_toggle);
        GIANT_CHECK(settings_text(fresh).find("colour") == std::string::npos && settings_text(fresh).find("subtitle") == std::string::npos &&
                    settings_text(fresh).find("run_toggle") == std::string::npos);
        render::RenderSettings frame_settings;
        GameMenus::lay_colour_filter(frame_settings, fresh);
        GIANT_CHECK(frame_settings.colour_filter == render::ColourFilter::none);
        // Opened from the settings, over play.
        GIANT_CHECK(st.run("play", {{"on", true}}).ok);
        st.frame();
        GIANT_CHECK(st.run("open_menu", {{"menu", "settings"}}).ok);
        st.frame();
        GIANT_CHECK(st.run("ui_click", {{"screen", "menu.settings"}, {"id", "access"}}).ok);
        st.frame();
        GIANT_CHECK(menus.menu() == GameMenus::Menu::access && menus.paused());
        GIANT_CHECK(st.run("get_menu").value["menu"] == "access");
        GIANT_CHECK(ui.values.text("access.filter") == "Off" && ui.values.text("access.subtitles") == "On");
        // The filter goes through its kinds and round to none.
        click("filter.toggle");
        GIANT_CHECK(menus.settings().colour_filter == render::ColourFilter::protanopia && ui.values.text("access.filter") == "Protanopia (red-weak)");
        click("strength.down");
        click("strength.down");
        GIANT_CHECK(std::abs(menus.settings().colour_filter_strength - 0.8f) < 1.0e-6f);
        GameMenus::lay_colour_filter(frame_settings, menus.settings());
        GIANT_CHECK(frame_settings.colour_filter == render::ColourFilter::protanopia && std::abs(frame_settings.colour_filter_strength - 0.8f) < 1.0e-6f);
        for (int i = 0; i < 20; ++i) click("strength.down");
        GIANT_CHECK(std::abs(menus.settings().colour_filter_strength - 0.1f) < 1.0e-6f); // (never none: Off is the kind's)
        for (int i = 0; i < 3; ++i) click("filter.toggle");
        GIANT_CHECK(menus.settings().colour_filter == render::ColourFilter::none);
        click("filter.toggle");
        click("filter.toggle");
        // The subtitles: what the game's UI draws follows at once.
        click("subtitle_size.up");
        click("subtitle_back.up");
        click("subtitle_back.up");
        click("subtitle_back.up");
        click("names.toggle");
        GIANT_CHECK(ui.subtitles.on && ui.subtitles.size == 1.25f && ui.subtitles.background == 1.0f && !ui.subtitles.speaker_names);
        click("subtitles.toggle");
        GIANT_CHECK(!ui.subtitles.on && ui.values.text("access.subtitles") == "Off");
        // Run pressed once: play is told.
        click("run.toggle");
        GIANT_CHECK(st.play.run_toggles && menus.settings().run_toggle);
        // As text and back, only what changed.
        std::vector<std::string> problems;
        const std::string text = settings_text(menus.settings());
        GIANT_CHECK(text.find("\"colour_filter\": \"deuteranopia\"") != std::string::npos && text.find("\"colour_filter_strength\": 0.1") != std::string::npos &&
                    text.find("\"subtitles\": false") != std::string::npos && text.find("\"subtitle_size\": 1.25") != std::string::npos &&
                    text.find("\"subtitle_background\": 1.0") != std::string::npos && text.find("\"subtitle_names\": false") != std::string::npos &&
                    text.find("\"run_toggle\": true") != std::string::npos);
        GIANT_CHECK(settings_from_text(text, problems) == menus.settings() && problems.empty());
        // What is wrong in the text is named and left alone; numbers are brought in range.
        const GameMenus::Settings odd = settings_from_text(
            R"({"colour_filter": "sepia", "colour_filter_strength": 7, "subtitles": 1, "subtitle_size": 0, "subtitle_background": -3, "run_toggle": "yes"})", problems);
        GIANT_CHECK(problems.size() == 3 && odd.colour_filter == render::ColourFilter::none && odd.subtitles && !odd.run_toggle);
        const GameMenus::Settings in_range = GameMenus::clamped(odd);
        GIANT_CHECK(in_range.colour_filter_strength == 1.0f && in_range.subtitle_size == 0.5f && in_range.subtitle_background == 0.0f);
        GameMenus::Settings wild;
        wild.colour_filter = static_cast<render::ColourFilter>(99);
        wild.subtitle_background = std::numeric_limits<float>::quiet_NaN();
        GIANT_CHECK(GameMenus::clamped(wild).colour_filter == render::ColourFilter::none && GameMenus::clamped(wild).subtitle_background == 0.6f);
        // MCP: the same settings, read back; a filter of no name is refused.
        GIANT_CHECK(st.run("set_game_settings", {{"colour_filter", "tritanopia"}, {"colour_filter_strength", 0.5}, {"subtitles", true}, {"subtitle_size", 2.0},
                                                 {"subtitle_background", 0.2}, {"subtitle_names", true}, {"run_toggle", false}}).ok);
        const Json got = st.run("get_menu").value["settings"];
        GIANT_CHECK(got["colour_filter"] == "tritanopia" && got["subtitle_size"] == 2.0 && got["run_toggle"] == false && got["subtitles"] == true);
        GIANT_CHECK(ui.subtitles.on && ui.subtitles.size == 2.0f && ui.subtitles.speaker_names && !st.play.run_toggles);
        GIANT_CHECK(!st.run("set_game_settings", {{"colour_filter", "sepia"}}).ok && !st.run("set_game_settings", {{"subtitle_size", 3.0}}).ok);
        // A value off the page's steps (a command's, a file's) is left alone by the page's other buttons.
        problems.clear();
        GIANT_CHECK(st.run("set_game_settings", {{"colour_filter_strength", 0.55}, {"subtitle_background", 0.5}}).ok);
        click("names.toggle");
        click("names.toggle");
        GIANT_CHECK(menus.settings().subtitle_background == 0.5f && menus.settings().colour_filter_strength == 0.55f && ui.subtitles.background == 0.5f);
        GIANT_CHECK(settings_text(menus.settings()).find("\"subtitle_background\": 0.5") != std::string::npos);
        // Every step of the page as text and back; 0.6 reached again by its buttons is the 0.6 left out.
        for (int i = 0; i < 6; ++i) click("subtitle_back.down");
        for (int i = 0; i <= 5; ++i) {
            if (i > 0) click("subtitle_back.up");
            const std::string stepped = settings_text(menus.settings());
            GIANT_CHECK(settings_from_text(stepped, problems) == menus.settings() && problems.empty());
            GIANT_CHECK((stepped.find("subtitle_background") == std::string::npos) == (i == 3));
        }
        // Back, and Esc, go to the settings it was opened from (then Esc to the pause menu).
        click("back");
        GIANT_CHECK(menus.menu() == GameMenus::Menu::settings);
        GIANT_CHECK(st.run("open_menu", {{"menu", "access"}}).ok);
        st.frame();
        st.input.push_back(key(platform::Key::escape));
        st.frame();
        GIANT_CHECK(menus.menu() == GameMenus::Menu::settings);
        st.input.push_back(key(platform::Key::escape));
        st.frame();
        GIANT_CHECK(menus.menu() == GameMenus::Menu::pause);
    }
    std::error_code ec;
    std::filesystem::remove_all(folder, ec);
}

GIANT_TEST("game menus: the pause menu's Respawn puts the player back at the checkpoint and play goes on; respawn is refused under a menu") {
    const std::filesystem::path folder = std::filesystem::temp_directory_path() / "giant_menus_respawn";
    std::error_code gone;
    std::filesystem::remove_all(folder, gone);
    {
        Stage st(folder, false);
        if (st.device == nullptr) return;
        CheckpointState checkpoints;
        st.state.checkpoints = &checkpoints;
        register_checkpoint_commands(st.commands, st.state);
        const auto frame = [&] {
            st.frame();
            checkpoints.update(st.state);
        };
        GIANT_CHECK(st.run("play", {{"on", true}}).ok);
        for (int i = 0; i < 30; ++i) frame();
        const usize toasts = st.game_ui->toasts();
        GIANT_CHECK(st.run("set_checkpoint", {{"name", "door"}, {"position", {12.0, 2.0, -9.0}}, {"yaw", 45}}).ok);
        GIANT_CHECK(st.game_ui->toasts() == toasts + 1); // "Checkpoint reached"
        GIANT_CHECK(st.run("set_checkpoint", {{"name", "door"}}).ok && st.game_ui->toasts() == toasts + 1); // (again: nothing said)
        // Paused: the command waits for play; the button does it and closes the menu.
        GIANT_CHECK(st.run("open_menu", {{"menu", "pause"}}).ok);
        frame();
        GIANT_CHECK(st.menus->paused() && !st.run("respawn").ok && checkpoints.respawns() == 0);
        GIANT_CHECK(st.game_ui->screen("menu.pause")->shown("respawn"));
        GIANT_CHECK(st.run("ui_click", {{"screen", "menu.pause"}, {"id", "respawn"}}).ok);
        frame();
        GIANT_CHECK(st.menus->menu() == GameMenus::Menu::none && checkpoints.respawns() == 1);
        GIANT_CHECK(st.game_ui->fade_alpha() > 0.5f && st.game_ui->fade_target() == 0.0f); // from black, coming back
        for (int i = 0; i < 60; ++i) frame();
        const sim::CharacterState me = *st.play.player();
        GIANT_CHECK(std::fabs(me.position.x - 12.0) < 0.05 && std::fabs(me.position.z + 9.0) < 0.05 && me.on_ground);
        GIANT_CHECK(st.play.yaw() == 45.0f && st.game_ui->fade_alpha() == 0.0f);
    }
    std::filesystem::remove_all(folder, gone);
}

GIANT_TEST("game menus: a fall under the world's fall limit waits while the game is paused, and is taken up when play goes on") {
    const std::filesystem::path folder = std::filesystem::temp_directory_path() / "giant_menus_fall";
    std::error_code gone;
    std::filesystem::remove_all(folder, gone);
    {
        Stage st(folder, false);
        if (st.device == nullptr) return;
        CheckpointState checkpoints;
        st.state.checkpoints = &checkpoints;
        register_checkpoint_commands(st.commands, st.state);
        int back = 0;
        const auto frame = [&] {
            st.frame();
            checkpoints.update(st.state);
            if (respawn_fallen(st.state)) ++back;
        };
        GIANT_CHECK(st.run("play", {{"on", true}}).ok);
        for (int i = 0; i < 30; ++i) frame();
        GIANT_CHECK(st.run("set_checkpoint", {{"name", "door"}, {"position", {12.0, 2.0, -9.0}}, {"yaw", 45}, {"toast", false}}).ok);
        GIANT_CHECK(st.run("set_fall_limit", {{"height", -30.0}, {"fade", 1.0}}).ok);
        for (int i = 0; i < 30; ++i) frame();
        GIANT_CHECK(back == 0);
        // Paused, and the limit lifted over the player: nothing while the menu is up.
        GIANT_CHECK(st.run("open_menu", {{"menu", "pause"}}).ok);
        frame();
        GIANT_CHECK(st.run("set_fall_limit", {{"height", 50.0}}).ok);
        for (int i = 0; i < 30; ++i) frame();
        GIANT_CHECK(st.menus->paused() && back == 0 && checkpoints.falls() == 0);
        // Play goes on: put back, the view coming back from black.
        GIANT_CHECK(st.run("open_menu", {{"menu", "none"}}).ok);
        frame();
        frame();
        GIANT_CHECK(st.menus->menu() == GameMenus::Menu::none && back == 1 && checkpoints.falls() == 1 && checkpoints.respawns() == 1);
        GIANT_CHECK(st.game_ui->fade_alpha() > 0.5f && st.game_ui->fade_target() == 0.0f);
        for (int i = 0; i < 90; ++i) frame();
        const sim::CharacterState me = *st.play.player();
        GIANT_CHECK(std::fabs(me.position.x - 12.0) < 0.05 && std::fabs(me.position.z + 9.0) < 0.05 && me.on_ground);
        GIANT_CHECK(back == 1 && st.game_ui->fade_alpha() == 0.0f); // (the checkpoint is under this limit: once)
    }
    std::filesystem::remove_all(folder, gone);
}

GIANT_TEST("game menus: a game's settings as text and back; what is wrong in the text is named and left at its default") {
    GameMenus::Settings s;
    s.ui_scale = 1.25f;
    s.fov_degrees = 95.0f;
    s.look_sensitivity = 0.5f;
    s.fullscreen = true;
    s.vsync = false;
    s.window_width = 1920;
    s.window_height = 1080;
    std::vector<std::string> problems;
    const std::string text = settings_text(s);
    GIANT_CHECK(settings_from_text(text, problems) == s && problems.empty());
    // Text a person can read and change: a key a line.
    GIANT_CHECK(text.find("\"fov\": 95") != std::string::npos && text.find("\"fullscreen\": true") != std::string::npos &&
                text.back() == '\n' && std::count(text.begin(), text.end(), '\n') >= 7);
    // Exactly this: the keys in this order, one a line, a step of the menu's (1.1 as a float) as a person would write it.
    GameMenus::Settings stepped;
    stepped.ui_scale = 1.1f;
    stepped.look_sensitivity = 0.35f;
    stepped.window_width = 1280;
    stepped.window_height = 720;
    GIANT_CHECK(settings_text(stepped) == "{\n  \"ui_scale\": 1.1,\n  \"fov\": 70.0,\n  \"look_sensitivity\": 0.35,\n"
                                          "  \"fullscreen\": false,\n  \"vsync\": true,\n  \"vibration\": true,\n  \"window\": [1280, 720]\n}\n");
    // The keys only when changed: moves' as lists of names, the binds moved by their keys as authored.
    GameMenus::Settings rebound;
    GIANT_CHECK(rebound.keys.set_action(PlayerAction::jump, 1, platform::Key::j, {}).empty());
    const std::vector<world::KeyBind> binds = {{"g", "grow", "{}", ""}};
    GIANT_CHECK(rebound.keys.set_bind("g", platform::Key::f5, binds).empty());
    const std::string rebound_text = settings_text(rebound);
    GIANT_CHECK(rebound_text.find("\"jump\":[\"space\",\"j\",\"pad_a\"]") != std::string::npos &&
                rebound_text.find("\"moved_keys\": {\"g\":\"f5\"}") != std::string::npos);
    GIANT_CHECK(settings_from_text(rebound_text, problems) == rebound && problems.empty());
    // Keys of no name, moves there are none of, a key on two moves: said, or cleaned.
    const GameMenus::Settings odd = settings_from_text(
        R"({"keys": {"jump": ["w"], "fly": ["f"], "back": ["nope", 3], "run": []}, "moved_keys": {"zz": "g", "g": "space"}})", problems);
    GIANT_CHECK(problems.size() == 5);
    GIANT_CHECK(odd.keys.actions[static_cast<usize>(PlayerAction::jump)][0] == platform::Key::unknown); // (W: forward's, first)
    GIANT_CHECK(odd.keys.moved.size() == 1 && odd.keys.moved[0].to == platform::Key::space); // (space: no move's now)
    problems.clear();
    // A number beyond what a float holds is brought in as any too large is, not taken for none.
    const GameMenus::Settings huge = settings_from_text(R"({"ui_scale": 1e300, "fov": -1e300})", problems);
    GIANT_CHECK(huge.ui_scale == 2.0f && huge.fov_degrees == 40.0f && problems.empty());
    // Keys left out keep their defaults; others are not minded.
    GIANT_CHECK(settings_from_text(R"({"fov": 60, "later": [1, 2]})", problems).fov_degrees == 60.0f && problems.empty());
    GIANT_CHECK(settings_from_text("{}", problems) == GameMenus::Settings{} && problems.empty());
    // Values out of range are brought in; a window too small or too large too, one of no size is none.
    const GameMenus::Settings wide = settings_from_text(
        R"({"ui_scale": 9, "fov": 1, "look_sensitivity": 100, "window": [100, 99999]})", problems);
    GIANT_CHECK(wide.ui_scale == 2.0f && wide.fov_degrees == 40.0f && wide.look_sensitivity == 4.0f && problems.empty());
    GIANT_CHECK(wide.window_width == 320 && wide.window_height == 4320);
    const GameMenus::Settings none = settings_from_text(R"({"window": [0, 900]})", problems);
    GIANT_CHECK(none.window_width == 0 && none.window_height == 0 && problems.empty());
    // What is of the wrong kind is named and keeps its default; the rest is taken.
    const GameMenus::Settings mixed = settings_from_text(
        R"({"ui_scale": "big", "fov": 80, "fullscreen": 1, "vsync": "no", "window": [800], "look_sensitivity": null})", problems);
    GIANT_CHECK(mixed.ui_scale == 1.0f && mixed.fov_degrees == 80.0f && !mixed.fullscreen && mixed.vsync && mixed.window_width == 0);
    GIANT_CHECK(problems.size() == 5);
    problems.clear();
    GIANT_CHECK(settings_from_text(R"({"window": [800, -600]})", problems).window_width == 0 && problems.size() == 1);
    // No JSON, or no object: the defaults, and it says so.
    for (const char* bad : {"", "fov = 90", "[1, 2]", "{\"fov\": "}) {
        problems.clear();
        GIANT_CHECK(settings_from_text(bad, problems) == GameMenus::Settings{} && problems.size() == 1);
    }
}

GIANT_TEST("game menus: a game's settings are kept in a file as they change, the window's size as the program ends") {
    const std::filesystem::path folder = fresh_folder();
    const std::filesystem::path file = folder / "settings" / "deeper" / "game_settings.json"; // (a folder not there yet)
    const auto kept = [&] {
        std::vector<std::string> problems;
        const std::optional<std::string> text = read_text_file(file);
        GIANT_CHECK(text.has_value());
        const GameMenus::Settings s = settings_from_text(text.value_or(""), problems);
        GIANT_CHECK(problems.empty());
        return s;
    };
    {
        Stage stage(folder, false);
        GIANT_CHECK(stage.device != nullptr);
        if (stage.device == nullptr) return;
        GameMenus& menus = *stage.menus;
        const auto run = [&](const char* name, const Json& args = Json::object()) { return stage.run(name, args); };
        // Kept nowhere: nothing is written, whatever changes (the editor's own menus).
        GIANT_CHECK(run("set_game_settings", {{"fov", 100}}).value["settings"]["kept_in"] == "");
        GIANT_CHECK(menus.store() && !std::filesystem::exists(folder / "settings"));
        // Kept in a file from now on: what is set now is taken as what it holds, so nothing is written yet.
        menus.keep_in(path_to_utf8(file));
        GIANT_CHECK(menus.store() && !std::filesystem::exists(file));
        GIANT_CHECK(run("get_menu").value["settings"]["kept_in"] == path_to_utf8(file));
        // The menu's buttons and the command change them: written (on a job; store waits for it).
        GIANT_CHECK(run("play", {{"on", true}}).ok);
        for (int i = 0; i < 3; ++i) stage.frame();
        GIANT_CHECK(run("open_menu", {{"menu", "settings"}}).ok);
        stage.frame();
        GIANT_CHECK(run("ui_click", {{"screen", "menu.settings"}, {"id", "fullscreen.toggle"}}).ok);
        GIANT_CHECK(run("ui_click", {{"screen", "menu.settings"}, {"id", "vsync.toggle"}}).ok);
        stage.frame();
        GIANT_CHECK(menus.settings().fullscreen && !menus.settings().vsync);
        GIANT_CHECK(stage.game_ui->values.text("settings.fullscreen") == "On" && stage.game_ui->values.text("settings.vsync") == "Off");
        GIANT_CHECK(menus.store());
        GIANT_CHECK(kept() == menus.settings() && kept().fullscreen && !kept().vsync && kept().fov_degrees == 100.0f);
        const Json set = run("set_game_settings", {{"fullscreen", false}, {"vsync", true}, {"look_sensitivity", 2}}).value;
        GIANT_CHECK(set["settings"]["fullscreen"] == false && set["settings"]["vsync"] == true);
        GIANT_CHECK(menus.store() && kept() == menus.settings() && kept().look_sensitivity == 2.0f);
        // The window's size: noted while it is a window, not written until the program ends; not noted fullscreen.
        const auto written = std::filesystem::last_write_time(file);
        menus.note_window(1280, 720);
        stage.frame();
        GIANT_CHECK(menus.settings().window_width == 1280 && kept().window_width == 0);
        GIANT_CHECK(std::filesystem::last_write_time(file) == written);
        // A setting set to what it is, the window's size other than the file's: still no reason to write.
        GIANT_CHECK(run("set_game_settings", {{"look_sensitivity", 2}}).ok);
        menus.wait();
        GIANT_CHECK(kept().window_width == 0);
        // Many changes one after another, the program ending at once: the file holds the last (each
        // write is the newest text, one at a time, whichever thread runs the job).
        for (int i = 0; i < 60; ++i) GIANT_CHECK(run("set_game_settings", {{"fov", 41 + i}, {"vsync", i % 2 == 0}}).ok);
        GIANT_CHECK(menus.store() && kept() == menus.settings() && kept().fov_degrees == 100.0f && !kept().vsync);
        GIANT_CHECK(kept().window_width == 1280); // (written with the change: the size as noted)
        GIANT_CHECK(run("set_game_settings", {{"vsync", true}}).ok);
        GIANT_CHECK(run("set_game_settings", {{"fullscreen", true}}).ok);
        menus.note_window(3840, 2160);
        menus.note_window(0, 0);
        GIANT_CHECK(menus.settings().window_width == 1280 && menus.settings().window_height == 720);
        GIANT_CHECK(menus.store() && kept() == menus.settings() && kept().window_width == 1280 && kept().fullscreen);
    }
    // The next run: read, set and kept in the same file, they are as they were left.
    const std::filesystem::path second = fresh_folder(), third = fresh_folder();
    {
        Stage stage(second, false);
        if (stage.device == nullptr) return;
        stage.menus->set_settings(kept());
        stage.menus->keep_in(path_to_utf8(file));
        const GameMenus::Settings& s = stage.menus->settings();
        GIANT_CHECK(s.fullscreen && s.vsync && s.fov_degrees == 100.0f && s.look_sensitivity == 2.0f && s.window_height == 720);
        GIANT_CHECK(stage.game_ui->ui_scale == s.ui_scale && stage.play.look_sensitivity == 2.0f);
    }
    // A file that cannot be written (its name is a folder's): store says so, and the settings hold.
    {
        Stage stage(third, false);
        if (stage.device == nullptr) return;
        stage.menus->keep_in(path_to_utf8(folder));
        GIANT_CHECK(stage.run("set_game_settings", {{"fov", 50}}).ok);
        // (The job's write failed: store tries again, and says it could not, each time.)
        GIANT_CHECK(!stage.menus->store() && stage.menus->settings().fov_degrees == 50.0f);
        GIANT_CHECK(!stage.menus->store());
        // Kept in a file that can be written from now on: nothing is owed to the old one, and a change is written.
        const std::filesystem::path good = third / "kept" / "game_settings.json";
        stage.menus->keep_in(path_to_utf8(good));
        GIANT_CHECK(stage.menus->store() && !std::filesystem::exists(good));
        GIANT_CHECK(stage.run("set_game_settings", {{"fov", 51}}).ok);
        GIANT_CHECK(stage.menus->store());
        std::vector<std::string> problems;
        GIANT_CHECK(settings_from_text(read_text_file(good).value_or(""), problems).fov_degrees == 51.0f && problems.empty());
    }
    std::error_code ec;
    for (const std::filesystem::path& made : {folder, second, third}) std::filesystem::remove_all(made, ec);
}

namespace {

render::Hardware a_pc(const char* gpu, double vram_gib, u32 width, u32 height) {
    render::Hardware h;
    h.gpu = gpu;
    h.gpu_vendor = render::k_vendor_nvidia;
    h.video_memory = static_cast<u64>(vram_gib * static_cast<double>(1ull << 30));
    h.system_memory = 16ull << 30;
    h.cpu_threads = 12;
    h.screen_width = width;
    h.screen_height = height;
    h.refresh_hz = 144;
    return h;
}

} // namespace

GIANT_TEST("game menus: the Graphics page: Auto picks for the PC and again on another; a level by hand is kept; as text; MCP") {
    const std::filesystem::path folder = fresh_folder();
    {
        Stage st(folder, false);
        if (st.device == nullptr) return;
        GameMenus& menus = *st.menus;
        GameUi& ui = *st.game_ui;
        // As it starts: Auto, nothing picked yet, and the file says nothing of it.
        GIANT_CHECK(menus.settings().graphics_auto && menus.settings().graphics_picked_for.empty());
        GIANT_CHECK(settings_text(menus.settings()).find("graphics") == std::string::npos);
        // The most common Steam PC: High (the world as authored).
        const render::Hardware common = a_pc("NVIDIA GeForce RTX 3060", 12, 1920, 1080);
        menus.detect_graphics(common);
        GIANT_CHECK(menus.settings().graphics_auto && menus.settings().graphics == render::GraphicsQuality::high);
        GIANT_CHECK(menus.settings().graphics_picked_for == render::hardware_key(common));
        GIANT_CHECK(ui.values.text("graphics.quality") == "Auto (High)");
        GIANT_CHECK(ui.values.text("graphics.pc").find("RTX 3060, 12 GB") != std::string::npos);
        // Started again on the same PC: the pick kept, not picked anew (a level the file had stays).
        GameMenus::Settings same = menus.settings();
        same.graphics = render::GraphicsQuality::medium; // (as if picked so before)
        menus.set_settings(same);
        menus.detect_graphics(common);
        GIANT_CHECK(menus.settings().graphics == render::GraphicsQuality::medium);
        // On another PC (a 1440p screen): picked anew.
        const render::Hardware wide = a_pc("NVIDIA GeForce RTX 3060", 12, 2560, 1440);
        menus.detect_graphics(wide);
        GIANT_CHECK(menus.settings().graphics == render::GraphicsQuality::medium && menus.settings().graphics_picked_for == render::hardware_key(wide));
        const render::Hardware big = a_pc("NVIDIA GeForce RTX 5090", 32, 3840, 2160);
        menus.detect_graphics(big);
        GIANT_CHECK(menus.settings().graphics == render::GraphicsQuality::ultra);
        // The page, from the settings over play: - and + step a level by hand from the one in use (never
        // through the others); Detect again is Auto.
        GIANT_CHECK(st.run("play", {{"on", true}}).ok);
        st.frame();
        GIANT_CHECK(st.run("open_menu", {{"menu", "settings"}}).ok);
        st.frame();
        GIANT_CHECK(st.run("ui_click", {{"screen", "menu.settings"}, {"id", "graphics"}}).ok);
        st.frame();
        GIANT_CHECK(menus.menu() == GameMenus::Menu::graphics && menus.paused() && st.run("get_menu").value["menu"] == "graphics");
        GIANT_CHECK(ui.values.text("graphics.quality") == "Auto (Ultra)" && ui.values.text("graphics.note").empty());
        const auto click = [&](const char* id) {
            GIANT_CHECK(st.run("ui_click", {{"screen", "menu.graphics"}, {"id", id}}).ok);
            st.frame();
        };
        const char* names[] = {"Low", "Medium", "High", "Ultra"};
        for (int i = 2; i >= -1; --i) { // (Ultra to High, Medium, Low, and Low stays)
            click("quality.down");
            const int at = i < 0 ? 0 : i;
            GIANT_CHECK(!menus.settings().graphics_auto && menus.settings().graphics == static_cast<render::GraphicsQuality>(at));
            GIANT_CHECK(ui.values.text("graphics.quality") == names[at]);
            // (By hand and not what this PC is recommended: said.)
            GIANT_CHECK(ui.values.text("graphics.note") == "Recommended for this PC: Ultra");
        }
        for (int i = 0; i < 5; ++i) click("quality.up");
        GIANT_CHECK(!menus.settings().graphics_auto && menus.settings().graphics == render::GraphicsQuality::ultra && ui.values.text("graphics.note").empty());
        click("detect");
        GIANT_CHECK(menus.settings().graphics_auto && menus.settings().graphics == render::GraphicsQuality::ultra && ui.values.text("graphics.quality") == "Auto (Ultra)");
        // A level by hand is kept whatever PC the game starts on next; Detect again goes back to Auto.
        for (int i = 0; i < 3; ++i) click("quality.down");
        GIANT_CHECK(!menus.settings().graphics_auto && menus.settings().graphics == render::GraphicsQuality::low);
        GIANT_CHECK(menus.graphics_in_force(true) == render::GraphicsQuality::low); // (what destruction goes by)
        menus.detect_graphics(common);
        GIANT_CHECK(!menus.settings().graphics_auto && menus.settings().graphics == render::GraphicsQuality::low);
        GIANT_CHECK(ui.values.text("graphics.note") == "Recommended for this PC: High");
        // As text and back.
        std::vector<std::string> problems;
        const std::string text = settings_text(menus.settings());
        GIANT_CHECK(text.find("\"graphics\": {\"auto\":false,\"checked\":0,\"level\":\"low\"") != std::string::npos);
        GIANT_CHECK(settings_from_text(text, problems) == menus.settings() && problems.empty());
        click("detect");
        GIANT_CHECK(menus.settings().graphics_auto && menus.settings().graphics == render::GraphicsQuality::high);
        GIANT_CHECK(settings_from_text(settings_text(menus.settings()), problems) == menus.settings() && problems.empty());
        // What is wrong in the text: said, and Auto (picked again as the game starts).
        for (const char* bad : {R"({"graphics": "ultra"})", R"({"graphics": {"auto": false, "level": "epic"}})", R"({"graphics": {"level": "low"}})",
                                R"({"graphics": {"auto": 1, "level": "low"}})", R"({"graphics": {"auto": false, "level": "low", "picked_for": 3}})"}) {
            problems.clear();
            const GameMenus::Settings odd = settings_from_text(bad, problems);
            GIANT_CHECK(problems.size() == 1 && odd.graphics_auto && odd.graphics_picked_for.empty());
        }
        GameMenus::Settings wild;
        wild.graphics = static_cast<render::GraphicsQuality>(77);
        wild.graphics_picked_for = std::string(5000, 'x');
        GIANT_CHECK(GameMenus::clamped(wild).graphics == render::GraphicsQuality::high && GameMenus::clamped(wild).graphics_picked_for.empty());
        // Laid over a frame: a game's always; the editor's play only a level by hand.
        const render::RenderSettings world;
        render::RenderSettings frame = world;
        GameMenus::Settings on_auto;
        on_auto.graphics = render::GraphicsQuality::low;
        GameMenus::lay_graphics(frame, on_auto, false);
        GIANT_CHECK(frame.cloud_steps == world.cloud_steps);
        GameMenus::lay_graphics(frame, on_auto, true);
        GIANT_CHECK(frame.cloud_steps < world.cloud_steps);
        frame = world;
        on_auto.graphics_auto = false;
        GameMenus::lay_graphics(frame, on_auto, false);
        GIANT_CHECK(frame.cloud_steps < world.cloud_steps);
        // MCP: get_graphics, another PC's pick (nothing changes), set_graphics.
        Json got = st.run("get_graphics").value;
        GIANT_CHECK(got["level"] == "high" && got["auto"] == true && got["recommended"] == "high" && got["gpu_matched"] == "rtx 3060" &&
                    got["hardware"]["screen"] == Json::array({1920, 1080}) && got["applied"] == false); // (Auto in the editor's play: the world as authored)
        const Json other = st.run("get_graphics", {{"hardware", {{"gpu", "NVIDIA GeForce RTX 4090"}, {"video_memory_gb", 24}, {"system_memory_gb", 32},
                                                                  {"cpu_threads", 24}, {"screen", {3840, 2160}}}}}).value;
        GIANT_CHECK(other["recommended"] == "high" && other["by_gpu"] == "high");
        GIANT_CHECK(st.run("get_graphics").value["hardware"]["gpu"] == "NVIDIA GeForce RTX 3060");
        got = st.run("set_graphics", {{"level", "medium"}}).value;
        GIANT_CHECK(got["level"] == "medium" && got["auto"] == false && got["applied"] == true && ui.values.text("graphics.quality") == "Medium");
        GIANT_CHECK(st.run("get_menu").value["settings"]["graphics"] == "medium");
        got = st.run("set_graphics", {{"level", "auto"}}).value;
        GIANT_CHECK(got["level"] == "high" && got["auto"] == true);
        GIANT_CHECK(!st.run("set_graphics", {{"level", "epic"}}).ok && !st.run("set_graphics").ok);
        // Back and Esc go to the settings.
        GIANT_CHECK(st.run("open_menu", {{"menu", "graphics"}}).ok);
        st.frame();
        st.input.push_back(key(platform::Key::escape));
        st.frame();
        GIANT_CHECK(menus.menu() == GameMenus::Menu::settings);
        GIANT_CHECK(st.run("open_menu", {{"menu", "graphics"}}).ok);
        st.frame();
        click("back");
        GIANT_CHECK(menus.menu() == GameMenus::Menu::settings);
    }
    std::error_code ec;
    std::filesystem::remove_all(folder, ec);
}

GIANT_TEST("game menus: a game's first start picks its graphics and keeps the pick in its file; a new card picks again") {
    const std::filesystem::path folder = fresh_folder();
    const std::filesystem::path file = folder / "kept" / "settings.json";
    const auto kept = [&] {
        std::vector<std::string> problems;
        const GameMenus::Settings s = settings_from_text(read_text_file(file).value_or(""), problems);
        GIANT_CHECK(problems.empty());
        return s;
    };
    {
        Stage st(folder, false);
        if (st.device == nullptr) return;
        // As main does: the file's settings (none yet), kept there, then the PC found.
        st.menus->keep_in(path_to_utf8(file));
        st.menus->detect_graphics(a_pc("NVIDIA GeForce RTX 4060", 8, 1920, 1080));
        GIANT_CHECK(st.menus->store());
        GIANT_CHECK(kept().graphics_auto && kept().graphics == render::GraphicsQuality::high && !kept().graphics_picked_for.empty());
    }
    {
        // The player put in a stronger card: picked again, and kept.
        Stage st(fresh_folder(), false);
        if (st.device == nullptr) return;
        st.menus->set_settings(kept());
        st.menus->keep_in(path_to_utf8(file));
        st.menus->detect_graphics(a_pc("NVIDIA GeForce RTX 5080", 16, 1920, 1080));
        GIANT_CHECK(st.menus->store());
        GIANT_CHECK(kept().graphics_auto && kept().graphics == render::GraphicsQuality::ultra);
    }
    std::error_code ec;
    std::filesystem::remove_all(folder, ec);
}

namespace {

// `seconds` of frames of `frame_ms` with the card's `gpu_ms`; the first verdict that is not watching.
FrameCheck::Verdict fed(FrameCheck& check, double seconds, float frame_ms, float gpu_ms, u32 hz = 60) {
    const int frames = static_cast<int>(seconds * 1000.0 / static_cast<double>(frame_ms));
    for (int i = 0; i < frames; ++i)
        if (const FrameCheck::Verdict v = check.frame(frame_ms, gpu_ms, hz); v != FrameCheck::Verdict::watching) return v;
    return FrameCheck::Verdict::watching;
}

} // namespace

GIANT_TEST("frame check: too slow only when the card is over a frame's time for long; hitches, the CPU, vsync and slow screens are not that") {
    using Verdict = FrameCheck::Verdict;
    const auto over = [](double seconds, float frame_ms, float gpu_ms, u32 hz) {
        FrameCheck check;
        return fed(check, seconds, frame_ms, gpu_ms, hz);
    };
    // 40 a second by the card: told after the settling and four windows, not before.
    GIANT_CHECK(over(28.0, 25.0f, 24.0f, 144) == Verdict::watching);
    GIANT_CHECK(over(32.0, 25.0f, 24.0f, 144) == Verdict::too_slow);
    GIANT_CHECK(over(32.0, 25.0f, 24.0f, 0) == Verdict::too_slow); // (the screen's rate not known: 60)
    // Slow by the CPU; at 60 by vsync with a card clocked down to just that; over 60 on a fast screen; a 30 Hz screen.
    GIANT_CHECK(over(300.0, 40.0f, 9.0f, 60) == Verdict::watching);
    GIANT_CHECK(over(300.0, 16.7f, 17.0f, 60) == Verdict::watching);
    GIANT_CHECK(over(300.0, 12.0f, 11.9f, 240) == Verdict::watching);
    GIANT_CHECK(over(300.0, 33.4f, 30.0f, 30) == Verdict::watching);
    // Held to 30 by a driver's cap, the card clocked down (or slow by the CPU so): neither too slow nor held.
    GIANT_CHECK(over(1500.0, 33.3f, 17.0f, 60) == Verdict::watching);
    // Just under 60 by the card (57): not held, too slow. A hair over a frame's time: held.
    GIANT_CHECK(over(32.0, 17.5f, 17.3f, 60) == Verdict::too_slow);
    GIANT_CHECK(over(700.0, 16.9f, 16.0f, 60) == Verdict::holds);
    // 10 a second, by the card.
    GIANT_CHECK(over(32.0, 100.0f, 98.0f, 60) == Verdict::too_slow);
    // Frames of one and two refreshes by turns, 40 a second: too slow.
    FrameCheck turns;
    Verdict by_turns = Verdict::watching;
    for (int i = 0; i < 40 * 32 && by_turns == Verdict::watching; ++i) by_turns = turns.frame(i % 2 == 0 ? 16.7f : 33.3f, 24.5f, 60);
    GIANT_CHECK(by_turns == Verdict::too_slow);
    // No time of the card's, or nonsense: nothing told.
    GIANT_CHECK(over(300.0, 40.0f, 0.0f, 60) == Verdict::watching);
    GIANT_CHECK(over(300.0, 40.0f, std::numeric_limits<float>::quiet_NaN(), 60) == Verdict::watching);
    FrameCheck odd;
    GIANT_CHECK(odd.frame(std::numeric_limits<float>::quiet_NaN(), 40.0f, 60) == Verdict::watching && odd.frame(-1.0f, 40.0f, 60) == Verdict::watching);
    // A heavy place of 15 s, again and again with a good stretch between: no.
    FrameCheck places;
    for (int i = 0; i < 10; ++i) {
        GIANT_CHECK(fed(places, 14.0, 25.0f, 24.0f) == Verdict::watching);
        GIANT_CHECK(fed(places, 12.0, 10.0f, 9.0f, 144) == Verdict::watching);
    }
    // A hitch every tenth frame: not too slow (nor held); every two hundredth: it holds.
    FrameCheck many;
    for (int i = 0; i < 60 * 60 * 5; ++i)
        GIANT_CHECK((i % 10 == 0 ? many.frame(80.0f, 70.0f, 60) : many.frame(16.7f, 12.0f, 60)) == Verdict::watching);
    FrameCheck hitches;
    Verdict told = Verdict::watching;
    for (int i = 0; i < 60 * 60 * 30 && told == Verdict::watching; ++i) told = i % 200 == 0 ? hitches.frame(80.0f, 70.0f, 60) : hitches.frame(16.7f, 12.0f, 60);
    GIANT_CHECK(told == Verdict::holds);
    // A menu every 20 s: never four windows on end.
    FrameCheck menus_often;
    for (int i = 0; i < 20; ++i) {
        GIANT_CHECK(fed(menus_often, 20.0, 25.0f, 24.0f) == Verdict::watching);
        menus_often.interrupted();
    }
    // Held time adds up across menus.
    FrameCheck held;
    told = Verdict::watching;
    int stretches = 0;
    for (; stretches < 100 && told == Verdict::watching; ++stretches) {
        told = fed(held, 60.0, 16.7f, 12.0f);
        held.interrupted();
    }
    GIANT_CHECK(told == Verdict::holds && stretches >= 11 && stretches <= 14);
}

static constexpr u32 k_window = 1600 * 900; // (a window's pixels)

GIANT_TEST("game menus: a game on Auto the PC cannot hold goes a level down and keeps it; not in menus, by hand or in the editor") {
    const std::filesystem::path folder = fresh_folder();
    const auto slow = [](GameMenus& m, double seconds, bool watched = true, u32 pixels = k_window) {
        for (int i = 0; i < static_cast<int>(seconds * 40.0); ++i) m.check_frame({25.0f, 24.0f, pixels, 60, watched});
    };
    const auto smooth = [](GameMenus& m, double seconds, u32 pixels) {
        for (int i = 0; i < static_cast<int>(seconds * 120.0); ++i) m.check_frame({8.33f, 7.0f, pixels, 120, true});
    };
    {
        Stage st(folder, true);
        if (st.device == nullptr) return;
        GameMenus& menus = *st.menus;
        const render::Hardware pc = a_pc("NVIDIA GeForce RTX 5090", 32, 2560, 1440);
        menus.detect_graphics(pc);
        GIANT_CHECK(menus.settings().graphics == render::GraphicsQuality::ultra && menus.settings().graphics_checked == 0);
        // Under the main menu, not playing: nothing.
        slow(menus, 100.0);
        GIANT_CHECK(menus.settings().graphics == render::GraphicsQuality::ultra);
        GIANT_CHECK(st.run("play", {{"on", true}}).ok);
        menus.close();
        GIANT_CHECK(st.play.playing() && menus.menu() == GameMenus::Menu::none);
        // Not watched (behind another window, photo mode, an export, on a battery): nothing.
        slow(menus, 100.0, false);
        GIANT_CHECK(menus.settings().graphics == render::GraphicsQuality::ultra);
        // A menu over play: nothing.
        menus.open(GameMenus::Menu::pause);
        slow(menus, 100.0);
        GIANT_CHECK(menus.settings().graphics == render::GraphicsQuality::ultra);
        menus.close();
        // Played: too slow after some 30 s, and a level down with the next menu, not in the midst of play;
        // still Auto, for this PC, said on the page.
        slow(menus, 40.0);
        GIANT_CHECK(menus.settings().graphics == render::GraphicsQuality::ultra);
        menus.open(GameMenus::Menu::pause);
        slow(menus, 0.1);
        GIANT_CHECK(menus.settings().graphics == render::GraphicsQuality::high && menus.settings().graphics_auto);
        GIANT_CHECK(st.game_ui->values.text("graphics.note") == "Lowered from Ultra to keep the game smooth");
        const Json got = st.run("get_graphics").value;
        GIANT_CHECK(got["lowered"] == true && got["checked"] == false && got["recommended"] == "ultra" && got["level"] == "high");
        // Kept: the file says it, and the next start on this PC does not pick over it.
        std::vector<std::string> problems;
        const GameMenus::Settings kept = settings_from_text(settings_text(menus.settings()), problems);
        GIANT_CHECK(problems.empty() && kept == menus.settings());
        menus.detect_graphics(pc);
        GIANT_CHECK(menus.settings().graphics == render::GraphicsQuality::high);
        menus.close();
        // No menu for long: after two minutes of play all the same.
        slow(menus, 100.0);
        GIANT_CHECK(menus.settings().graphics == render::GraphicsQuality::high);
        slow(menus, 60.0);
        GIANT_CHECK(menus.settings().graphics == render::GraphicsQuality::medium);
        // Down to Low and no further, however slow.
        slow(menus, 400.0);
        GIANT_CHECK(menus.settings().graphics == render::GraphicsQuality::low);
        // Detect again: anew. Held ten minutes: checked, kept as text, and slow after that changes nothing.
        menus.detect_graphics(pc, true);
        GIANT_CHECK(menus.settings().graphics == render::GraphicsQuality::ultra && menus.settings().graphics_checked == 0);
        // (Half of it in a window, half over the whole screen: neither ten minutes.)
        smooth(menus, 400.0, k_window);
        smooth(menus, 400.0, 2560 * 1440);
        GIANT_CHECK(menus.settings().graphics_checked == 0);
        smooth(menus, 640.0, k_window);
        GIANT_CHECK(menus.settings().graphics_checked == k_window);
        GIANT_CHECK(settings_from_text(settings_text(menus.settings()), problems) == menus.settings() && problems.empty());
        slow(menus, 200.0);
        GIANT_CHECK(menus.settings().graphics == render::GraphicsQuality::ultra);
        // Made larger than it was held at: watched again. (Minimized: no picture, nothing.)
        slow(menus, 200.0, true, 0);
        GIANT_CHECK(menus.settings().graphics == render::GraphicsQuality::ultra);
        slow(menus, 155.0, true, 2560 * 1440);
        GIANT_CHECK(menus.settings().graphics == render::GraphicsQuality::high);
        // Detect again while a lower level waits: what was picked stands.
        menus.detect_graphics(pc, true);
        slow(menus, 60.0);
        menus.detect_graphics(pc, true);
        menus.open(GameMenus::Menu::pause);
        slow(menus, 1.0);
        GIANT_CHECK(menus.settings().graphics == render::GraphicsQuality::ultra);
        menus.close();
        // Another PC: picked and watched anew.
        menus.detect_graphics(a_pc("NVIDIA GeForce RTX 3060", 12, 1920, 1080));
        GIANT_CHECK(menus.settings().graphics == render::GraphicsQuality::high && menus.settings().graphics_checked == 0);
        // A level by hand is the player's: left.
        GIANT_CHECK(st.run("set_graphics", {{"level", "ultra"}}).ok);
        slow(menus, 100.0);
        GIANT_CHECK(menus.settings().graphics == render::GraphicsQuality::ultra && !menus.settings().graphics_auto);
    }
    std::error_code ec;
    std::filesystem::remove_all(folder, ec);
    const std::filesystem::path second = fresh_folder();
    {
        // The editor's play: never.
        Stage st(second, false);
        if (st.device == nullptr) return;
        st.menus->detect_graphics(a_pc("NVIDIA GeForce RTX 5090", 32, 2560, 1440));
        GIANT_CHECK(st.run("play", {{"on", true}}).ok);
        slow(*st.menus, 100.0);
        GIANT_CHECK(st.menus->settings().graphics == render::GraphicsQuality::ultra);
    }
    std::filesystem::remove_all(second, ec);
}
