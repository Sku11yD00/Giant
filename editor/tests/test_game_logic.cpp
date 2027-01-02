// What a game's logic does to a level and remembers, over the real commands: playing leaves the level as it
// was whatever scripts, keys and zones did to it; a game saved keeps what they changed and the game's values;
// a new game has neither; the game's own screen as a menu; the game's rules; the export window's work.
#include "../src/checkpoint_state.h"
#include "../src/editor_commands.h"
#include "../src/game_menus.h"
#include "../src/game_saves.h"
#include "../src/game_ui.h"
#include "../src/physics_state.h"
#include "../src/play_state.h"
#include "../src/ui/world_game.h"
#include "../src/weather_state.h"
#include "../src/world_streaming.h"

#include "giant_test.h"

#include "giant/core/text_files.h"
#include "giant/core/text.h"
#include "giant/rhi/rhi.h"
#include "giant/world/scene.h"

#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <random>
#include <string>
#include <vector>

using namespace giant;
using namespace giant::editor;
using ai::Json;

namespace {

std::filesystem::path fresh_folder() {
    static std::atomic<int> n{0};
    const std::filesystem::path p = std::filesystem::temp_directory_path() /
                                    ("giant_logic_test_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + "_" + std::to_string(n++));
    std::filesystem::remove_all(p);
    return p;
}

// A world with a floor, a gate and three lanterns (ids 1 to 5), and all a game played in it works with.
struct Stage {
    std::unique_ptr<rhi::Device> device;
    PhysicsState physics;
    PlayState play{physics};
    WeatherState weather;
    WorldStreaming streaming;
    GameSaves saves;
    std::unique_ptr<GameUi> game_ui;
    EditorState state;
    std::unique_ptr<GameMenus> menus;
    ai::CommandRegistry commands;
    std::vector<platform::InputEvent> input;
    std::filesystem::path folder = fresh_folder();

    explicit Stage(bool game_mode = false) {
        rhi::DeviceDesc desc;
        desc.backend = rhi::Backend::null;
        device = rhi::create_device(desc);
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
        game_ui->pressed = [this](const ui::UiEvent& e) { state.logic.happened("ui.pressed", e.screen + "/" + e.id); };
        register_editor_commands(commands, state);
        leave_level_as_it_was(commands, state);
        world::Entity floor;
        floor.shape = world::Shape::plane;
        floor.transform.scale = {40.0f, 1.0f, 40.0f};
        state.scene.add(floor);
        for (int i = 0; i < 4; ++i) {
            world::Entity e;
            e.name = i == 0 ? "Gate" : "Lantern " + std::to_string(i);
            e.transform.position = {5.0 + 3.0 * i, 1.0, -5.0};
            state.scene.add(e);
        }
        state.scene.player_start = world::PlayerStart{{8.0, 1.7, 8.0}, 90.0f};
        GIANT_CHECK(streaming.create(folder, state.scene, state.scene_generation, {}).error.empty());
        state.camera.position = {0.0, 2.0, 0.0};
        frame();
    }
    ~Stage() {
        state.menus = nullptr;
        menus.reset();
        std::error_code ec;
        std::filesystem::remove_all(folder, ec);
    }
    Stage(const Stage&) = delete;
    Stage& operator=(const Stage&) = delete;

    // As the person does it, and as a script, a key or a zone does (main's ScriptRunner).
    ai::CommandResult run(const char* name, const Json& args = Json::object()) { return commands.execute(name, args, {0, true}); }
    ai::CommandResult game(const char* name, const Json& args = Json::object()) { return run_for_script(commands, name, args.dump()); }

    void frame() {
        const bool took = menus->update(input, 1.0f);
        streaming.update(state.scene, state.scene_generation, state.camera.position, SceneFrame{});
        if (!took) play.handle_input(input, false);
        input.clear();
        const double dt = menus->game_seconds(1.0 / 60.0);
        play.before_step(state.scene, state.camera, state.scene_generation, dt);
        physics.update(state.scene, state.scene.take_changes(), dt);
        if (play.playing()) play.after_step(state.camera, dt);
        saves.update(state, dt);
        game_ui->update(state, 1.0 / 60.0, 1920.0f, 1080.0f);
        follow_game_rules(state);
    }
    void frames(int n) {
        for (int i = 0; i < n; ++i) frame();
    }
    void settle() { // (a save or a load under way, to its end)
        for (int i = 0; i < 1000 && saves.busy(); ++i) {
            saves.wait();
            frame();
        }
        GIANT_CHECK(!saves.busy());
        frames(2);
    }
    // The level as its text (but for the number the next thing made gets, which only goes up).
    std::string level() const {
        std::string text = world::save_scene(state.scene);
        if (const usize at = text.find("\"next_id\""); at != std::string::npos) text.erase(at, text.find('\n', at) - at);
        return text;
    }
    std::vector<std::string> told() const {
        std::vector<std::string> out;
        for (const GameLogic::Event& e : state.logic.recent) out.push_back(e.value.empty() ? e.name : e.name + " " + e.value);
        return out;
    }
    const world::Entity& at(world::EntityId id) const { return *state.scene.find(id); }
};

platform::InputEvent key(platform::Key k) {
    platform::InputEvent e;
    e.type = platform::InputEvent::Type::key;
    e.key = k;
    e.down = true;
    return e;
}

} // namespace

GIANT_TEST("game logic: after play the level is as it was, what the person edited meanwhile stays, and a save keeps what the game did") {
    Stage s;
    const std::string before = s.level();
    GIANT_CHECK(s.run("play", {{"on", true}}).ok);
    s.frames(5);
    GIANT_CHECK(s.game("set_entity", {{"id", 2}, {"position", {5, -3, -5}}}).ok && s.game("set_entity", {{"id", 3}, {"visible", false}}).ok);
    GIANT_CHECK(s.game("delete_entities", {{"ids", {4}}}).ok);
    const auto made = s.game("create_entity", {{"shape", "cube"}, {"name", "Key"}, {"position", {1, 1, 1}}});
    GIANT_CHECK(made.ok && s.game("set_game_values", {{"values", {{"taken", 2}, {"who", "a"}, {"open", true}}}}).ok);
    const u64 made_id = made.value["id"].get<u64>();
    // (The level as it is now is no level to keep.)
    const auto refused = s.run("save_world");
    GIANT_CHECK(!refused.ok && refused.error.find("stop playing first") != std::string::npos);
    GIANT_CHECK(s.run("save_game", {{"slot", "one"}}).ok);
    s.settle();
    // A new game: nothing of it.
    GIANT_CHECK(s.game("new_game").ok);
    s.frames(4);
    GIANT_CHECK(s.play.playing() && s.level() == before && s.state.logic.values.empty());
    GIANT_CHECK(s.play.player() && std::abs(s.play.player()->position.x - 8.0) < 0.01 && std::abs(s.play.player()->position.z - 8.0) < 0.01);
    // The game saved: all of it, entity for entity.
    GIANT_CHECK(s.run("load_game", {{"slot", "one"}}).ok);
    s.settle();
    GIANT_CHECK(s.play.playing() && s.at(2).transform.position.y == -3.0 && !s.at(3).visible && s.state.scene.find(4) == nullptr);
    GIANT_CHECK(s.state.scene.find(made_id) != nullptr && s.at(made_id).name == "Key");
    GIANT_CHECK(s.state.logic.values == Json({{"taken", 2}, {"who", "a"}, {"open", true}}));
    GIANT_CHECK(s.told() == (std::vector<std::string>{"game.started", "game.saved one", "game.stopped", "game.started", "game.stopped", "game.loaded one"}));
    // The person's own edit while it is played: kept, alone.
    GIANT_CHECK(s.run("set_entity", {{"id", 5}, {"name", "Mine"}}).ok);
    GIANT_CHECK(s.run("play", {{"on", false}}).ok);
    s.frames(2);
    GIANT_CHECK(s.at(5).name == "Mine");
    GIANT_CHECK(s.run("undo").ok);
    GIANT_CHECK(s.level() == before);
    GIANT_CHECK(s.streaming.unsaved_cells(s.state.scene) == 0 && s.run("save_world").ok);
}

GIANT_TEST("game logic: whatever a game does, saves, loads and begins anew in any order, the level ends as it began, and a load is what was saved") {
    // (Rounds of a random game: a hundred steps each. GIANT_LOGIC_ROUNDS for more.)
    const auto asked = environment_path("GIANT_LOGIC_ROUNDS");
    const int rounds = asked.empty() ? 6 : std::stoi(asked.string());
    for (int round = 0; round < rounds; ++round) {
        Stage s;
        std::mt19937 rng(static_cast<u32>(round) + 1);
        const auto pick = [&rng](int n) { return static_cast<int>(rng() % static_cast<u32>(n)); };
        const std::string before = s.level();
        std::string saved_level;
        Json saved_values;
        bool have = false;
        GIANT_CHECK(s.run("play", {{"on", true}}).ok);
        s.frame();
        for (int step = 0; step < 100; ++step) {
            const auto& all = s.state.scene.entities();
            const u64 id = all.size() < 2 ? 0 : all[1 + static_cast<usize>(pick(static_cast<int>(all.size()) - 1))].id; // (never the floor)
            switch (pick(12)) {
            case 0:
            case 1:
            case 2: if (id != 0) GIANT_CHECK(s.game("set_entity", {{"id", id}, {"position", {pick(30) - 15, 1 + pick(5), pick(30) - 15}}}).ok); break;
            case 3:
            case 4: if (id != 0) GIANT_CHECK(s.game("set_entity", {{"id", id}, {"visible", pick(2) == 0}}).ok); break;
            case 5: GIANT_CHECK(s.game("create_entity", {{"shape", "sphere"}, {"position", {pick(30) - 15, 3, pick(30) - 15}}, {"body", "none"}}).ok); break;
            case 6: if (id != 0) GIANT_CHECK(s.game("delete_entities", {{"ids", {id}}}).ok); break;
            case 7: GIANT_CHECK(s.game("set_game_values", {{"values", {{"v" + std::to_string(pick(5)), pick(3) == 0 ? Json() : Json(step)}}}}).ok); break;
            case 8: s.frame(); break;
            case 9:
                if (pick(3) != 0) break;
                GIANT_CHECK(s.run("save_game", {{"slot", "one"}}).ok);
                saved_level = s.level();
                saved_values = s.state.logic.values;
                have = true;
                s.settle();
                break;
            case 10:
                if (!have || pick(3) != 0) break;
                GIANT_CHECK(s.run("load_game", {{"slot", "one"}}).ok);
                s.settle();
                if (s.level() != saved_level || s.state.logic.values != saved_values) {
                    std::printf("  round %d step %d: a load is not what was saved\n", round, step);
                    GIANT_CHECK(false);
                    return;
                }
                break;
            default:
                if (pick(6) != 0) break;
                GIANT_CHECK(s.game("new_game").ok);
                s.frames(3);
                GIANT_CHECK(s.level() == before && s.state.logic.values.empty());
                break;
            }
        }
        GIANT_CHECK(s.run("play", {{"on", false}}).ok);
        s.frames(2);
        const bool same = s.level() == before && s.streaming.unsaved_cells(s.state.scene) == 0;
        if (!same) std::printf("  round %d: the level is not as it was\n", round);
        GIANT_CHECK(same);
    }
}

GIANT_TEST("game logic: a save whose level or values are not what a save holds is refused, and the game goes on") {
    Stage s;
    GIANT_CHECK(s.run("play", {{"on", true}}).ok);
    s.frames(3);
    GIANT_CHECK(s.game("set_entity", {{"id", 2}, {"visible", false}}).ok && s.game("set_game_values", {{"values", {{"a", 1}}}}).ok);
    GIANT_CHECK(s.run("save_game", {{"slot", "one"}}).ok);
    s.settle();
    const std::filesystem::path slot = s.folder / "saves" / "one";
    u32 files = 0, refused = 0;
    for (const auto& f : std::filesystem::recursive_directory_iterator(slot)) {
        const std::string name = path_to_utf8(f.path().filename());
        if (!f.is_regular_file() || (name.find("level") == std::string::npos && name.find("values") == std::string::npos)) continue;
        ++files;
        std::ifstream in(f.path(), std::ios::binary);
        const std::string whole{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
        in.close();
        for (const std::string& bad : {std::string("{}x"), whole.substr(0, whole.size() / 2), std::string("{\"values\": {\"a\": []}, \"more\": 1}"), std::string("{\"taken\": [0]}"), std::string("{\"made\": [7]}")}) {
            std::ofstream(f.path(), std::ios::binary | std::ios::trunc) << bad;
            const u64 failures = s.saves.status().failures;
            (void)s.run("load_game", {{"slot", "one"}});
            s.settle();
            refused += s.saves.status().failures > failures ? 1u : 0u;
            GIANT_CHECK(s.play.playing() && !s.at(2).visible && s.state.logic.values["a"] == 1);
        }
        std::ofstream(f.path(), std::ios::binary | std::ios::trunc) << whole;
    }
    GIANT_CHECK(files == 2 && refused == 10);
    GIANT_CHECK(s.run("load_game", {{"slot", "one"}}).ok);
    s.settle();
    GIANT_CHECK(s.play.playing() && !s.at(2).visible && s.state.logic.values["a"] == 1);
}

GIANT_TEST("game logic: values and events have their bounds") {
    Stage s;
    GIANT_CHECK(s.run("play", {{"on", true}}).ok);
    for (const Json& bad : {Json({{"a", Json::array()}}), Json({{"", 1}}), Json({{std::string(129, 'n'), 1}}), Json({{"a", std::string(65537, 'x')}})})
        GIANT_CHECK(!s.run("set_game_values", {{"values", bad}}).ok);
    GIANT_CHECK(s.state.logic.values.empty());
    Json many = Json::object();
    for (int i = 0; i < 4096; ++i) many["v" + std::to_string(i)] = i;
    GIANT_CHECK(s.run("set_game_values", {{"values", many}}).ok && !s.run("set_game_values", {{"values", {{"one more", 1}}}}).ok);
    GIANT_CHECK(s.run("set_game_values", {{"values", {{"v1", nullptr}, {"one more", 1}}}}).value["count"] == 4096);
    GIANT_CHECK(s.run("get_game_values", {{"names", {"v2", "none"}}}).value["values"] == Json({{"v2", 2}}));
    GIANT_CHECK(s.run("set_game_values", {{"values", Json::object()}, {"clear", true}}).value["count"] == 0);
    for (const char* bad : {"game.started", "zone.x", "use.x", "ui.x", "a b", ""}) GIANT_CHECK(!s.run("emit_event", {{"name", bad}}).ok);
    s.state.logic.waiting.clear();
    for (int i = 0; i < 1024; ++i) GIANT_CHECK(s.run("emit_event", {{"name", "door"}, {"value", std::to_string(i)}}).ok);
    GIANT_CHECK(!s.run("emit_event", {{"name", "door"}}).ok && s.state.logic.waiting.size() == 1024 && s.state.logic.waiting[7].value == "7");
    const Json events = s.run("get_game_events").value;
    GIANT_CHECK(events["events"].size() == 64 && events["events"][63]["value"] == "1023");
    GIANT_CHECK(s.run("get_game_events", {{"after", events["count"].get<u64>() - 2}}).value["events"].size() == 2);
}

GIANT_TEST("game logic: the game's own screen is a menu: the game stands still, its buttons are told, Esc closes it if it may") {
    Stage s;
    GIANT_CHECK(!s.run("open_menu", {{"menu", "screen"}, {"screen", "shop"}}).ok);
    const Json screen = Json::parse(R"({"type": "panel", "visible": "menu.open.shop", "children": [{"type": "button", "id": "buy", "text": "Buy", "size": [200, 50]}]})");
    GIANT_CHECK(s.run("ui_load_screen", {{"name", "shop"}, {"screen", screen}}).ok && s.run("play", {{"on", true}}).ok);
    s.frames(20);
    GIANT_CHECK(!s.run("open_menu", {{"menu", "screen"}}).ok && !s.run("open_menu", {{"menu", "pause"}, {"screen", "shop"}}).ok);
    GIANT_CHECK(!s.run("open_menu", {{"menu", "screen"}, {"screen", "menu.pause"}}).ok);
    GIANT_CHECK(s.game("open_menu", {{"menu", "screen"}, {"screen", "shop"}}).ok && s.menus->menu() == GameMenus::Menu::screen && s.menus->paused());
    s.frames(2);
    GIANT_CHECK(s.game_ui->values.truthy("menu.open.shop") && s.game_ui->screen("shop")->shown("buy"));
    s.input = {key(platform::Key::down), key(platform::Key::enter)};
    s.frame();
    GIANT_CHECK(s.told().back() == "ui.pressed shop/buy" && s.menus->paused()); // (the script says what it does)
    s.input = {key(platform::Key::escape)};
    s.frames(2);
    GIANT_CHECK(s.menus->menu() == GameMenus::Menu::none && !s.game_ui->values.truthy("menu.open.shop") && s.play.playing());
    GIANT_CHECK(s.run("open_menu", {{"menu", "screen"}, {"screen", "shop"}, {"closable", false}}).ok);
    s.input = {key(platform::Key::escape)};
    s.frames(2);
    GIANT_CHECK(s.menus->own_screen() == "shop");
    // Taken away, or play stopped: closed.
    GIANT_CHECK(s.run("ui_remove_screen", {{"name", "shop"}}).ok);
    s.frames(2);
    GIANT_CHECK(!s.menus->paused());
}

GIANT_TEST("game logic: a game's new game waits behind its loading screen; the editor's comes back to where the view was") {
    Stage edits;
    const DVec3 view = edits.state.camera.position;
    GIANT_CHECK(edits.run("new_game").ok);
    edits.frames(3);
    GIANT_CHECK(edits.play.playing() && std::abs(edits.state.camera.position.x - 8.0) < 0.01);
    GIANT_CHECK(edits.run("new_game").ok);
    edits.frames(3);
    GIANT_CHECK(edits.play.playing() && edits.run("play", {{"on", false}}).ok && edits.state.camera.position == view);

    Stage plays(true);
    plays.frames(2);
    GIANT_CHECK(plays.menus->menu() == GameMenus::Menu::main && plays.run("new_game").ok);
    for (int i = 0; i < 400 && !plays.play.playing(); ++i) plays.frame();
    GIANT_CHECK(plays.play.playing() && plays.menus->menu() == GameMenus::Menu::none);
    GIANT_CHECK(plays.game("set_entity", {{"id", 2}, {"visible", false}}).ok && plays.game("new_game").ok);
    plays.frame();
    GIANT_CHECK(!plays.play.playing() && plays.menus->menu() == GameMenus::Menu::loading); // (never the main menu between)
    for (int i = 0; i < 400 && !plays.play.playing(); ++i) plays.frame();
    GIANT_CHECK(plays.play.playing() && plays.at(2).visible);
}

GIANT_TEST("game logic: the game's rules are kept with the world, in force at once, and undone") {
    Stage s;
    const float usual = s.play.settings().jump_speed;
    GIANT_CHECK(s.run("set_game_rules", {{"name", "Lanterns"}, {"walk_speed", 2}, {"run_speed", 5}, {"jump_height", 0.5}, {"climb", false}}).ok);
    GIANT_CHECK(s.play.settings().walk_speed == 2.0f && s.play.settings().sprint_speed == 5.0f);
    GIANT_CHECK(std::abs(s.play.settings().jump_speed * s.play.settings().jump_speed / (2.0f * 9.81f) - 0.5f) < 0.001f);
    GIANT_CHECK(s.run("save_world").ok);
    GIANT_CHECK(s.run("undo").ok && s.play.settings().jump_speed == usual && s.state.scene.game_rules == world::GameRules{} && s.run("redo").ok);
    GIANT_CHECK(!s.run("set_game_rules", {{"walk_speed", 51}}).ok && !s.run("set_game_rules", {{"sounds", {{{"name", "a"}, {"path", "b"}}, {{"name", "a"}, {"path", "c"}}}}}).ok);
    GIANT_CHECK(s.run("set_game_rules", {{"walk_speed", nullptr}}).value["walk_speed"] == 4.0 && s.play.settings().walk_speed == 4.0f);
    s.state.scene = {};
    ++s.state.scene_generation;
    follow_game_rules(s.state);
    GIANT_CHECK(s.play.settings().jump_speed == usual);
    GIANT_CHECK(s.run("open_world", {{"folder", path_to_utf8(s.folder)}, {"discard_unsaved", true}}).ok);
    follow_game_rules(s.state);
    GIANT_CHECK(s.state.scene.game_rules.name == "Lanterns" && s.play.settings().walk_speed == 2.0f);
}

GIANT_TEST("game logic: how loud the player has it is kept with the settings, by tenths to silence and back") {
    Stage s;
    GIANT_CHECK(s.run("play", {{"on", true}}).ok);
    for (int i = 0; i < 12; ++i) {
        GIANT_CHECK(s.run("open_menu", {{"menu", "settings"}}).ok);
        GIANT_CHECK(s.run("ui_click", {{"screen", "menu.settings"}, {"id", "volume.down"}}).ok);
        s.frame();
    }
    GIANT_CHECK(s.menus->settings().volume == 0.0f && !s.run("set_game_settings", {{"volume", 1.5}}).ok);
    GIANT_CHECK(s.run("set_game_settings", {{"volume", 0.35}}).ok && std::abs(s.menus->settings().volume - 0.35f) < 1e-6f);
}

GIANT_TEST("export window: a world's folder becomes a game's name; the world's own sections are there once") {
    GIANT_CHECK(game_name_of("my_game-2") == "my_game-2" && game_name_of("  a/b: c! ") == "a b  c" && game_name_of("???") == "My game");
    GIANT_CHECK(game_name_of(std::string(100, 'x')).size() == 64 && game_name_of("\xc3\xa9t\xc3\xa9") == "t");
    Stage s;
    GIANT_CHECK(add_world_game_sections(s.state) && !add_world_game_sections(s.state));
    bool unsaved = false, asked = false;
    ExportWindow window(s.commands, s.state, {[&] { return unsaved; }, [] { return true; }, [&] { asked = true; }});
    window.open();
    // (What can't be a game says why, and nothing is made.)
    GIANT_CHECK(s.run("set_game_rules", {{"scripts", "nowhere/none.dll"}}).ok && s.run("save_world").ok);
    GIANT_CHECK(!window.make() && !window.error().empty() && !asked && !std::filesystem::exists("exports"));
}
