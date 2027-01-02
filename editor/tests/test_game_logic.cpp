// What a game's logic does to a level and remembers, over the real commands: playing leaves the level as it
// was whatever scripts, keys and zones did to it; a game saved keeps what they changed and the game's values;
// a new game has neither; the game's own screen as a menu; the game's rules; the export window's work.
#include "../src/checkpoint_state.h"
#include "../src/editor_commands.h"
#include "../src/game_menus.h"
#include "../src/game_saves.h"
#include "../src/game_ui.h"
#include "../src/mesh_library.h"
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

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <memory>
#include <random>
#include <string>
#include <thread>
#include <utility>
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

// Where two levels' texts part, for whoever reads the test's output.
void tell_apart(const std::string& a, const std::string& b) {
    const usize at = static_cast<usize>(std::mismatch(a.begin(), a.begin() + static_cast<std::ptrdiff_t>(std::min(a.size(), b.size())), b.begin()).first - a.begin());
    std::printf("    %s\n    | %s\n", a.substr(at > 200 ? at - 200 : 0, 300).c_str(), b.substr(at > 200 ? at - 200 : 0, 300).c_str());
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
    // (16 MB in all: a save holds them.)
    Json large = Json::object();
    for (int i = 0; i < 255; ++i) large["t" + std::to_string(i)] = std::string(65536, 'x');
    GIANT_CHECK(s.run("set_game_values", {{"values", large}}).ok);
    GIANT_CHECK(!s.run("set_game_values", {{"values", {{"more", std::string(65536, 'x')}, {"and", std::string(8192, 'x')}}}}).ok);
    GIANT_CHECK(s.run("set_game_values", {{"values", {{"t1", 1}, {"more", std::string(65536, 'x')}}}}).ok);
    GIANT_CHECK(game_values_problem(s.state.logic.values).empty() && s.run("set_game_values", {{"values", Json::object()}, {"clear", true}}).ok);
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
    // And again from a game that has gone on for a while ("Try again").
    plays.frames(5);
    GIANT_CHECK(plays.game("new_game").ok);
    plays.frame();
    GIANT_CHECK(!plays.play.playing() && plays.menus->menu() == GameMenus::Menu::loading);
    for (int i = 0; i < 400 && !plays.play.playing(); ++i) {
        GIANT_CHECK(plays.menus->menu() == GameMenus::Menu::loading);
        plays.frame();
    }
    GIANT_CHECK(plays.play.playing() && plays.menus->menu() == GameMenus::Menu::none);
}

GIANT_TEST("game logic: a new game asked for is none once the game was stopped, or its scene is gone") {
    Stage s;
    GIANT_CHECK(s.run("play", {{"on", true}}).ok);
    s.frames(3);
    GIANT_CHECK(s.game("new_game").ok && s.run("play", {{"on", false}}).ok);
    s.frames(4);
    GIANT_CHECK(!s.play.playing());
    // Stopped for the new one, and another scene opened in the frame between.
    GIANT_CHECK(s.run("play", {{"on", true}}).ok);
    s.frames(3);
    GIANT_CHECK(s.game("new_game").ok);
    s.frame();
    GIANT_CHECK(!s.play.playing() && s.run("new_scene").ok);
    const DVec3 view = s.state.camera.position;
    s.frames(4);
    GIANT_CHECK(!s.play.playing() && s.state.camera.position == view);
}

GIANT_TEST("game logic: what a game makes never takes the number of the level's own, made later or not in yet") {
    Stage s;
    GIANT_CHECK(s.run("play", {{"on", true}}).ok);
    s.frames(3);
    const u64 key_id = s.game("create_entity", {{"shape", "cube"}, {"name", "Key"}, {"position", {1, 1, 1}}}).value["id"].get<u64>();
    const u64 mine = s.run("create_entity", {{"shape", "cube"}, {"name", "Mine"}, {"position", {2, 1, 1}}}).value["id"].get<u64>();
    GIANT_CHECK(key_id >= world::k_made_entity_base && mine == 6);
    GIANT_CHECK(s.run("save_game", {{"slot", "one"}}).ok);
    s.settle();
    GIANT_CHECK(s.run("play", {{"on", false}}).ok && s.run("save_world").ok);
    const std::string before = s.level();
    for (int i = 0; i < 2; ++i) {
        GIANT_CHECK(s.run("load_game", {{"slot", "one"}}).ok);
        s.settle();
        GIANT_CHECK(s.at(key_id).name == "Key" && s.at(mine).name == "Mine");
        // (One more of the game's: not the loaded one's number either.)
        const auto more = s.game("create_entity", {{"shape", "cube"}, {"name", "More"}, {"position", {3, 1, 1}}});
        GIANT_CHECK(more.ok && more.value["id"].get<u64>() > key_id);
        GIANT_CHECK(s.run("play", {{"on", false}}).ok);
        s.frames(2);
        GIANT_CHECK(s.level() == before && s.run("save_world").ok);
    }
}

GIANT_TEST("game logic: a slot saved over keeps nothing of what it held, and a game saved outside play has no values") {
    Stage s;
    GIANT_CHECK(s.run("play", {{"on", true}}).ok);
    s.frames(3);
    GIANT_CHECK(s.game("set_entity", {{"id", 3}, {"visible", false}}).ok && s.game("set_game_values", {{"values", {{"a", 1}}}}).ok);
    GIANT_CHECK(s.run("save_game", {{"slot", "one"}}).ok);
    s.settle();
    GIANT_CHECK(s.game("new_game").ok);
    s.frames(4);
    GIANT_CHECK(s.run("save_game", {{"slot", "one"}}).ok);
    s.settle();
    GIANT_CHECK(s.run("load_game", {{"slot", "one"}}).ok);
    s.settle();
    GIANT_CHECK(s.play.playing() && s.at(3).visible && s.state.logic.values.empty());
    GIANT_CHECK(s.game("set_game_values", {{"values", {{"a", 1}}}}).ok && s.run("play", {{"on", false}}).ok);
    s.frames(2);
    GIANT_CHECK(s.run("save_game", {{"slot", "one"}}).ok);
    s.settle();
    GIANT_CHECK(s.run("load_game", {{"slot", "one"}}).ok);
    s.settle();
    GIANT_CHECK(!s.play.playing() && s.state.logic.values.empty());
}

GIANT_TEST("game logic: a scene opened while playing ends the game first, and its undo brings the level back, not what the game made of it") {
    Stage s;
    std::string before = s.level();
    for (const bool mine : {false, true}) {
        GIANT_CHECK(s.run("play", {{"on", true}}).ok);
        s.frames(3);
        GIANT_CHECK(s.game("set_entity", {{"id", 3}, {"visible", false}}).ok && s.game("bind_key", {{"key", "g"}, {"command", "emit_event"}, {"args", {{"name", "door"}}}}).ok);
        GIANT_CHECK((mine ? s.run("new_scene") : s.game("new_scene")).ok && !s.play.playing());
        s.frames(3);
        if (!mine) { // (a script's has no undo: opened again)
            GIANT_CHECK(s.run("open_world", {{"folder", path_to_utf8(s.folder)}, {"discard_unsaved", true}}).ok);
            for (int i = 0; i < 500 && !s.streaming.all_loaded(); ++i) {
                s.frame();
                std::this_thread::sleep_for(std::chrono::milliseconds(1)); // (its cells are read on the workers)
            }
            s.frames(3);
            GIANT_CHECK(s.state.scene.size() == 5 && s.at(3).visible && s.state.scene.key_binds.empty());
            before = s.level(); // (its things in the order their cells came)
            continue;
        }
        // Played, changed, and the step that opened it undone: the play ends first here too.
        world::Entity floor;
        floor.shape = world::Shape::plane;
        floor.transform.scale = {40.0f, 1.0f, 40.0f};
        s.state.scene.add(floor);
        GIANT_CHECK(s.run("play", {{"on", true}}).ok);
        s.frames(3);
        GIANT_CHECK(s.game("create_entity", {{"shape", "cube"}}).ok);
        GIANT_CHECK(s.run("undo").ok && !s.play.playing() && s.level() == before);
        s.frames(3);
        GIANT_CHECK(s.run("redo").ok && s.state.scene.size() == 1);
        GIANT_CHECK(s.run("undo").ok && s.level() == before);
    }
}

// A person edits while a game plays and changes the same things: after play the level is the one the same edits
// alone would have made, and undone they leave the level as it was. (A twin has the edits alone.)
GIANT_TEST("game logic: a person's edits while a game plays are what they would have been without it, and can all be undone") {
    const auto asked = environment_path("GIANT_LOGIC_ROUNDS");
    const int rounds = asked.empty() ? 8 : std::stoi(asked.string());
    for (int round = 0; round < rounds; ++round) {
        Stage s, twin;
        std::mt19937 rng(static_cast<u32>(round) + 1000);
        const auto pick = [&rng](int n) { return static_cast<int>(rng() % static_cast<u32>(n)); };
        const Json zone = Json::parse(R"({"position": [0, 1, 0], "on_enter": [{"command": "emit_event", "args": {"name": "door"}}]})");
        for (Stage* one : {&s, &twin}) {
            Json z = zone;
            z["name"] = "door";
            GIANT_CHECK(one->run("set_trigger", z).ok && one->run("save_world").ok);
        }
        const std::string before = s.level();
        GIANT_CHECK(before == twin.level());
        GIANT_CHECK(s.run("play", {{"on", true}}).ok);
        s.frame();
        int steps = 0;
        u64 group = 0;
        std::string last;
        // (The level's own alone, and what a person can do to both.)
        const auto person = [&](const char* name, const Json& args, bool drag) {
            if (!drag || last != name) ++group;
            last = name;
            const ai::CommandResult r = s.commands.execute(name, args, {drag ? group : 0, true});
            if (r.ok) {
                const ai::CommandResult alone = twin.commands.execute(name, args, {drag ? group : 0, true});
                if (!alone.ok) std::printf("  round %d: %s %s alone: %s\n", round, name, args.dump().c_str(), alone.error.c_str());
                GIANT_CHECK(alone.ok);
                ++steps;
            }
        };
        for (int step = 0; step < 60; ++step) {
            std::vector<u64> own;
            for (const world::Entity& e : s.state.scene.entities())
                if (e.id != 1 && e.id < world::k_made_entity_base) own.push_back(e.id);
            const u64 id = own.empty() ? 0 : own[static_cast<usize>(pick(static_cast<int>(own.size())))];
            const float unique = 0.001f * static_cast<float>(step + 1);
            switch (pick(18)) {
            case 0: if (id != 0) GIANT_CHECK(s.game("set_entity", {{"id", id}, {"position", {pick(30) - 15, 1 + pick(5), pick(30) - 15}}}).ok); break;
            case 1: if (id != 0) GIANT_CHECK(s.game("set_entity", {{"id", id}, {"name", "game's"}, {"visible", false}}).ok); break;
            case 2: if (id != 0 && pick(3) == 0) GIANT_CHECK(s.game("delete_entities", {{"ids", {id}}}).ok); break;
            case 3: GIANT_CHECK(s.game("create_entity", {{"shape", "sphere"}, {"position", {pick(9), 3, 3}}, {"body", "none"}}).ok); break;
            case 4: (void)s.game("set_trigger", {{"name", "door"}, {"enabled", pick(2) == 0}}); break;
            case 5: GIANT_CHECK(s.game("set_trigger", {{"name", "game's"}, {"position", {pick(9), 1, 0}}, {"on_enter", zone["on_enter"]}}).ok); break;
            case 6: GIANT_CHECK(s.game("set_terrain_material", {{"base_color", {unique, 0.5, 0.5}}}).ok); break;
            case 7: GIANT_CHECK(s.game("bind_key", {{"key", "g"}, {"command", "emit_event"}, {"args", {{"name", "door"}}}}).ok); break;
            case 8: if (id != 0) person("set_entity", {{"id", id}, {"name", "mine " + std::to_string(step)}}, pick(2) == 0); break;
            case 9: if (id != 0) person("set_entity", {{"id", id}, {"scale", {1.0f + unique, 1, 1}}}, true); break;
            case 10: if (id != 0) person("set_entity", {{"id", id}, {"roughness", unique}}, true); break;
            case 11: person("create_entity", {{"shape", "cube"}, {"position", {pick(9), 1, 9}}}, false); break;
            case 12: if (id != 0) person("delete_entities", {{"ids", {id}}}, false); break;
            case 13: person("set_trigger", {{"name", pick(2) == 0 ? "door" : "mine"}, {"position", {unique, 1, 0}}, {"on_enter", zone["on_enter"]}}, pick(2) == 0); break;
            case 14: person("set_terrain_material", {{"roughness", unique}}, pick(2) == 0); break;
            case 15: person("bind_key", {{"key", pick(2) == 0 ? "h" : "j"}, {"command", "emit_event"}, {"args", {{"name", "door"}}}, {"label", std::to_string(step)}}, false); break;
            case 16: if (steps > 0) person(pick(3) != 0 ? "undo" : "redo", Json::object(), false); break;
            default: s.frame(); break;
            }
        }
        GIANT_CHECK(s.run("play", {{"on", false}}).ok);
        s.frames(2);
        const bool same = s.level() == twin.level();
        if (!same) {
            std::printf("  round %d: not as without the game\n", round);
            tell_apart(s.level(), twin.level());
        }
        GIANT_CHECK(same);
        // Back step by step, and forward again: the same as without the game at each.
        for (const char* way : {"redo", "undo", "redo", "undo"}) {
            for (int i = 0; i < 100; ++i) {
                const bool went = s.run(way).ok;
                GIANT_CHECK(went == twin.run(way).ok);
                if (!went) break;
                if (s.level() == twin.level()) continue;
                std::printf("  round %d: %s %d is not as without the game\n", round, way, i);
                tell_apart(s.level(), twin.level());
                GIANT_CHECK(false);
                return;
            }
        }
    }
}

GIANT_TEST("game logic: a game saved after it changed what a person made meanwhile loads, and the person's stays theirs") {
    Stage s;
    GIANT_CHECK(s.run("play", {{"on", true}}).ok);
    s.frames(3);
    const u64 id = s.run("create_entity", {{"shape", "cube"}, {"name", "Mine"}, {"position", {2, 1, 2}}}).value["id"].get<u64>();
    GIANT_CHECK(id < world::k_made_entity_base);
    GIANT_CHECK(s.game("set_entity", {{"id", id}, {"position", {2, 7, 2}}}).ok);
    GIANT_CHECK(s.run("save_game", {{"slot", "one"}}).ok);
    s.settle();
    GIANT_CHECK(s.game("set_entity", {{"id", id}, {"position", {2, 9, 2}}}).ok);
    GIANT_CHECK(s.run("load_game", {{"slot", "one"}}).ok);
    // (One under way: no new game is begun over it.)
    const auto asked = s.game("new_game");
    GIANT_CHECK(!asked.ok && asked.error.find("loaded") != std::string::npos);
    s.settle();
    GIANT_CHECK(s.saves.status().failures == 0 && s.at(id).transform.position.y == 7.0 && s.state.logic.from_save == "one");
    GIANT_CHECK(s.run("play", {{"on", false}}).ok);
    s.frames(2);
    GIANT_CHECK(s.at(id).name == "Mine" && s.at(id).transform.position.y == 1.0);
    GIANT_CHECK(s.run("play", {{"on", true}}).ok && s.state.logic.from_save.empty());
}

GIANT_TEST("game logic: what a person's edit took from the view or a tool while playing is the same after it") {
    Stage s;
    s.state.camera.position = {50.0, 30.0, 50.0};
    GIANT_CHECK(s.run("play", {{"on", true}}).ok);
    s.frames(20);
    const auto sections = [&s] {
        const Json all = Json::parse(s.level());
        return Json({all.value("weather_zones", Json()), all.value("fall_limit", Json()), all.value("player_start", Json())});
    };
    GIANT_CHECK(s.run("set_weather_zone", {{"name", "storm"}}).ok && s.run("set_fall_limit").ok && s.run("set_player_start").ok);
    s.state.tool.snap_position = 2.0f;
    GIANT_CHECK(s.run("snap_to_grid", {{"ids", {3}}}).ok);
    const Json then = sections();
    const auto stood = s.at(3).transform.position;
    s.state.tool.snap_position = 0.25f;
    GIANT_CHECK(s.game("set_entity", {{"id", 2}, {"visible", false}}).ok);
    GIANT_CHECK(s.run("play", {{"on", false}}).ok);
    s.frames(2);
    GIANT_CHECK(s.state.camera.position == DVec3(50.0, 30.0, 50.0) && s.at(2).visible);
    if (sections() != then) std::printf("    %s\n    %s\n", then.dump().c_str(), sections().dump().c_str());
    GIANT_CHECK(!then[0].is_null() && !then[1].is_null() && !then[2].is_null() && sections() == then);
    GIANT_CHECK(s.at(3).transform.position == stood);
}

GIANT_TEST("game logic: ground a person shapes where a game digs is theirs alone after it, and a day's digging is kept once") {
    Stage s, twin;
    const auto both = [&](const char* name, const Json& args, u64 group) {
        for (Stage* one : {&s, &twin}) GIANT_CHECK(one->commands.execute(name, args, {group, true}).ok);
    };
    both("create_terrain", {{"from", {-64, -64}}, {"to", {63, 63}}, {"samples", 16}, {"height", -2}}, 0);
    const auto same = [&] {
        for (const world::CellCoord c : {world::CellCoord{-1, -1}, {0, -1}, {-1, 0}, {0, 0}}) {
            const auto *a = s.state.scene.terrain.find(c), *b = twin.state.scene.terrain.find(c);
            if ((a == nullptr) != (b == nullptr) || (a != nullptr && *a != *b)) return false;
        }
        return true;
    };
    GIANT_CHECK(same() && s.run("play", {{"on", true}}).ok);
    s.frame();
    std::mt19937 rng(7);
    const auto at = [&rng] { return static_cast<int>(rng() % 100u) - 50; };
    for (int i = 0; i < 400; ++i) {
        const int x = at(), z = at();
        GIANT_CHECK(s.game("sculpt_terrain", {{"points", {{x, z}}}, {"op", i % 3 == 0 ? "raise" : "lower"}, {"radius", 12}, {"strength", 0.5}}).ok);
        if (i % 20 == 7) {
            const int px = at(), pz = at(); // (drags of three, and single ones)
            both("sculpt_terrain", {{"points", {{px, pz}}}, {"op", "raise"}, {"radius", 20}, {"strength", 1}}, static_cast<u64>(1 + i / 60));
        }
    }
    GIANT_CHECK(!same());
    GIANT_CHECK(s.run("play", {{"on", false}}).ok);
    s.frames(2);
    GIANT_CHECK(same());
    for (const char* way : {"undo", "redo"}) {
        for (int i = 0; i < 20; ++i) {
            const bool went = s.run(way).ok;
            GIANT_CHECK(went == twin.run(way).ok && same());
            if (!went) break;
        }
    }
}

GIANT_TEST("game logic: a brush drag that comes to ground a game dug meanwhile keeps none of the digging") {
    Stage s;
    GIANT_CHECK(s.run("create_terrain", {{"from", {-64, -64}}, {"to", {63, 63}}, {"samples", 16}, {"height", 0}}).ok && s.run("play", {{"on", true}}).ok);
    s.frame();
    const world::CellCoord near_cell{0, 0}, other_cell{-1, 0};
    const auto lowest = [&s](world::CellCoord c) {
        const auto* h = s.state.scene.terrain.find(c);
        return h == nullptr ? -1000.0f : *std::min_element(h->begin(), h->end());
    };
    const auto drag = [&s](int x) {
        return s.commands.execute("sculpt_terrain", {{"points", {{x, 32}}}, {"op", "raise"}, {"radius", 10}, {"strength", 1}}, {77, true}).ok;
    };
    GIANT_CHECK(drag(32) && s.game("sculpt_terrain", {{"points", {{-50, 50}}}, {"op", "lower"}, {"radius", 8}, {"strength", 2}}).ok);
    GIANT_CHECK(lowest(other_cell) < -0.5f && drag(-20) && drag(-22) && s.run("play", {{"on", false}}).ok);
    s.frames(2);
    GIANT_CHECK(lowest(other_cell) == 0.0f && lowest(near_cell) == 0.0f);
    GIANT_CHECK(s.run("undo").ok && s.state.scene.terrain.find(near_cell) != nullptr); // (one step, as one drag is)
    for (const world::CellCoord c : {near_cell, other_cell}) {
        const auto& h = *s.state.scene.terrain.find(c);
        GIANT_CHECK(std::all_of(h.begin(), h.end(), [](float v) { return v == 0.0f; }));
    }
}

GIANT_TEST("game logic: what a game takes away or changes and nothing else leaves no trace, nor does undoing what was done to its things") {
    Stage s;
    const std::string before = s.level();
    // The person's own, taken away by the game.
    GIANT_CHECK(s.run("play", {{"on", true}}).ok);
    const u64 mine = s.run("create_entity", {{"shape", "cube"}, {"name", "Mine"}, {"position", {2, 1, 2}}}).value["id"].get<u64>();
    GIANT_CHECK(s.game("delete_entities", {{"ids", {mine}}}).ok && s.run("play", {{"on", false}}).ok);
    s.frames(2);
    GIANT_CHECK(s.state.scene.find(mine) != nullptr && s.run("undo").ok && s.level() == before);
    // The game's own, taken away by the person.
    GIANT_CHECK(s.run("play", {{"on", true}}).ok);
    const u64 its = s.game("create_entity", {{"shape", "cube"}, {"position", {2, 1, 2}}}).value["id"].get<u64>();
    GIANT_CHECK(s.run("delete_entities", {{"ids", {its}}}).ok && s.run("play", {{"on", false}}).ok);
    s.frames(2);
    GIANT_CHECK(!s.run("undo").ok && s.level() == before);
    // The game's weather zone and fall limit, changed by the person.
    GIANT_CHECK(s.run("play", {{"on", true}}).ok);
    GIANT_CHECK(s.game("set_weather_zone", {{"name", "g"}, {"position", {500, 0, 500}}}).ok && s.game("set_fall_limit", {{"height", -50}}).ok);
    GIANT_CHECK(s.run("set_weather_zone", {{"name", "g"}, {"strength", 0.5}}).ok && s.run("set_fall_limit", {{"fade", 1}}).ok);
    GIANT_CHECK(!s.run("set_fall_limit", {{"fade", 1}, {"existing", true}}).ok); // (not for anyone to say)
    GIANT_CHECK(s.run("play", {{"on", false}}).ok);
    s.frames(2);
    GIANT_CHECK(s.level() == before);
}

GIANT_TEST("game logic: a person's step on several things, one of them the game's own, is done to the level's as the level has them") {
    Stage s;
    GIANT_CHECK(s.run("play", {{"on", true}}).ok);
    s.frame();
    const u64 made = s.game("create_entity", {{"shape", "cube"}, {"position", {1, 1, 1}}}).value["id"].get<u64>();
    GIANT_CHECK(s.game("set_entity", {{"id", 3}, {"position", {0, 20, 0}}}).ok);
    GIANT_CHECK(s.run("snap_to_grid", {{"ids", {3, made}}, {"step", 2}, {"anchor", "pivot"}}).ok && s.at(3).transform.position.y == 20.0);
    GIANT_CHECK(s.run("play", {{"on", false}}).ok);
    s.frames(2);
    const DVec3 p = s.at(3).transform.position;
    GIANT_CHECK(s.state.scene.find(made) == nullptr && p.x == 8.0 && p.y < 3.0 && p.z != -5.0);
    GIANT_CHECK(s.run("undo").ok && s.at(3).transform.position == DVec3(8.0, 1.0, -5.0) && !s.run("undo").ok);
}

GIANT_TEST("game logic: blocks and models a game makes or reshapes are as they were after it, and a person's work on them stays") {
    Stage s;
    MeshLibrary meshes{nullptr};
    s.state.meshes = &meshes;
    ai::CommandRegistry spare; // (registered once more: it is what tells the meshes where the models are)
    register_model_commands(spare, s.state);
    const auto block = [&](double x) {
        const ai::CommandResult r = s.run("add_block", {{"shape", "box"}, {"size", {2.0, 2.0, 2.0}}, {"position", {x, 0.0, 10.0}}});
        GIANT_CHECK(r.ok);
        return r.ok ? r.value["id"].get<world::EntityId>() : world::EntityId{0};
    };
    const world::EntityId plain = block(0.0), model = block(10.0), both = block(20.0);
    GIANT_CHECK(s.run("make_model", {{"id", model}}).ok && s.run("make_model", {{"id", both}}).ok && s.state.scene.models.size() == 2);
    const auto raise = [](world::EntityId id, double by) {
        return Json{{"id", id}, {"op", "transform"}, {"points", {0, 1}}, {"offset", {0.0, by, 0.0}}};
    };
    const std::string before = s.level();
    // The game alone.
    GIANT_CHECK(s.run("play", {{"on", true}}).ok);
    s.frames(3);
    GIANT_CHECK(s.game("set_block", {{"id", plain}, {"push", {{"face", "+y"}, {"by", 1.0}}}}).ok);
    ai::CommandResult r = s.game("edit_model", raise(model, 0.5));
    GIANT_CHECK(r.ok && s.game("make_model", {{"id", plain}}).ok && s.game("add_block", {{"shape", "ramp"}, {"size", {1.0, 1.0, 1.0}}, {"position", {-5.0, 0.0, 10.0}}}).ok);
    s.frames(3);
    GIANT_CHECK(s.level() != before && s.state.scene.models.size() == 3);
    GIANT_CHECK(s.run("play", {{"on", false}}).ok);
    s.frames(2);
    GIANT_CHECK(s.level() == before);
    // The person's work meanwhile, on one the game reshapes too, is what it would have been without the game.
    GIANT_CHECK(s.run("edit_model", raise(both, 0.25)).ok);
    const std::string wanted = s.level();
    GIANT_CHECK(s.run("undo").ok && s.level() == before && s.run("play", {{"on", true}}).ok);
    s.frames(3);
    GIANT_CHECK(s.game("edit_model", raise(both, 1.0)).ok && s.run("edit_model", raise(both, 0.25)).ok && s.game("edit_model", raise(model, 1.0)).ok);
    GIANT_CHECK(s.run("play", {{"on", false}}).ok);
    s.frames(2);
    GIANT_CHECK(s.level() == wanted);
    GIANT_CHECK(s.run("undo").ok && s.level() == before);
    s.state.meshes = nullptr;
}

// The same for what is modelled: a game and a person work on the same blocks, models and living buildings at random.
// (A building's pieces are judged by what stands: those a person's step makes anew get numbers of their own.)
GIANT_TEST("game logic: blocks, models and living buildings a person and a game both work on are as the person's work alone makes them") {
    const auto standing = [](const Stage& s) {
        Json j = Json::parse(s.level());
        std::map<u64, std::string> names; // (a building made again has another number, its name is its own)
        for (Json& b : j["buildings"]) {
            names[b["id"].get<u64>()] = b["name"].get<std::string>();
            b.erase("id");
        }
        std::vector<std::string> things;
        for (Json& e : j["entities"]) {
            if (e.contains("building")) {
                e.erase("id");
                e["building"]["id"] = names[e["building"]["id"].get<u64>()];
            }
            things.push_back(e.dump());
        }
        std::sort(things.begin(), things.end());
        j.erase("entities");
        std::string out = j.dump(1);
        for (const std::string& t : things) out += "\n" + t;
        return out;
    };
    const auto asked = environment_path("GIANT_LOGIC_ROUNDS");
    const int rounds = asked.empty() ? 6 : std::stoi(asked.string());
    for (int round = 0; round < rounds; ++round) {
        MeshLibrary meshes{nullptr}, twins{nullptr};
        ai::CommandRegistry spare;
        ai::CommandRegistry other;
        Stage s, twin;
        s.state.meshes = &meshes;
        twin.state.meshes = &twins;
        register_model_commands(spare, s.state); // (registered once more: it is what tells the meshes where the models are)
        register_model_commands(other, twin.state);
        std::mt19937 rng(static_cast<u32>(round) + 2000);
        const auto pick = [&rng](int n) { return static_cast<int>(rng() % static_cast<u32>(n)); };
        std::vector<u64> blocks, models;
        for (Stage* one : {&s, &twin}) {
            blocks.clear();
            models.clear();
            for (int i = 0; i < 4; ++i) {
                const ai::CommandResult r = one->run("add_block", {{"shape", "box"}, {"size", {2.0, 2.0, 2.0}}, {"position", {10.0 * i, 0.0, 10.0}}});
                GIANT_CHECK(r.ok);
                (i < 2 ? blocks : models).push_back(r.value["id"].get<u64>());
            }
            for (const u64 id : models) GIANT_CHECK(one->run("make_model", {{"id", id}}).ok);
            GIANT_CHECK(one->run("make_grey_box_set").ok);
            for (const double x : {40.0, 70.0}) {
                const Json points{{x, 0.0, 0.0}, {x, 0.0, 8.0}, {x + 12.0, 0.0, 8.0}, {x + 12.0, 0.0, 0.0}};
                GIANT_CHECK(one->run("add_building", {{"set", "grey box"}, {"points", points}, {"storeys", 2}, {"roof", "gable"}}).ok);
            }
        }
        const std::string before = s.level();
        GIANT_CHECK(before == twin.level());
        GIANT_CHECK(s.run("play", {{"on", true}}).ok);
        s.frame();
        usize steps = 0;
        u64 group = 0;
        std::string last;
        const bool buildings_too = round % 2 == 0; // (else the game leaves them alone)
        const auto person = [&](const char* name, const Json& args, bool drag) {
            if (!drag || last != name) ++group;
            last = name;
            if (!s.commands.execute(name, args, {drag ? group : 0, true}).ok) return;
            const ai::CommandResult alone = twin.commands.execute(name, args, {drag ? group : 0, true});
            if (!alone.ok) std::printf("  round %d: %s %s alone: %s\n", round, name, args.dump().c_str(), alone.error.c_str());
            GIANT_CHECK(alone.ok);
            ++steps;
        };
        const auto raise = [](u64 id, double by) { return Json{{"id", id}, {"op", "transform"}, {"points", {0, 1}}, {"offset", {0.0, by, 0.0}}}; };
        for (int step = 0; step < 40; ++step) {
            const u64 block = blocks[static_cast<usize>(pick(2))], model = models[static_cast<usize>(pick(2))];
            const std::string building = pick(2) == 0 ? "Building 1" : "Building 2";
            const double unique = 0.001 * (step + 1);
            u64 piece = 0;
            for (const world::Entity& e : s.state.scene.entities())
                if (e.building.building != 0 && e.id < world::k_made_entity_base && pick(40) == 0) piece = e.id;
            switch (pick(14)) {
            case 0: (void)s.game("set_block", {{"id", block}, {"push", {{"face", "+y"}, {"by", 0.5 + unique}}}}); break;
            case 1: GIANT_CHECK(s.game("edit_model", raise(model, 0.5 + unique)).ok); break;
            case 2: // (not there: the person's undo went back past it)
                if (buildings_too && s.run("get_buildings").value.dump().find(building) != std::string::npos)
                    GIANT_CHECK(s.game("set_building", {{"building", building}, {"storeys", 1 + pick(4)}, {"seed", 5000 + step}}).ok);
                break;
            case 3: if (buildings_too && piece != 0) GIANT_CHECK(s.game("delete_entities", {{"ids", {piece}}}).ok); break;
            case 4: if (buildings_too && piece != 0) GIANT_CHECK(s.game("set_entity", {{"id", piece}, {"visible", false}}).ok); break;
            case 5: (void)s.game("make_model", {{"id", block}}); break; // (no block any more: a model)
            case 6: person("set_block", {{"id", block}, {"push", {{"face", "+x"}, {"by", 0.1 + unique}}}}, pick(2) == 0); break;
            case 7:
            case 8: person("edit_model", raise(model, 0.1 + unique), pick(2) == 0); break;
            case 9: person("set_building", {{"building", building}, {"seed", step + 1}, {"storeys", 1 + pick(4)}}, pick(2) == 0); break;
            case 10: person("set_building", {{"building", building}, {"push", {{"side", 2}, {"by", 0.5 + unique}}}}, pick(2) == 0); break;
            case 11: person("duplicate_building", {{"building", building}, {"same", true}}, false); break;
            case 12: if (steps > 0) person(pick(3) != 0 ? "undo" : "redo", Json::object(), false); break;
            default: s.frame(); break;
            }
        }
        GIANT_CHECK(s.run("play", {{"on", false}}).ok);
        s.frames(2);
        const auto same = [&](const char* when, int i) {
            const std::string is = standing(s), should = standing(twin);
            if (is == should) return true;
            std::printf("  round %d, %s %d: not as without the game\n", round, when, i);
            tell_apart(is, should);
            return false;
        };
        bool all = same("stopped", 0);
        for (const char* way : {"undo", "redo", "undo"}) {
            for (int i = 0; i < 100 && all; ++i) {
                const bool went = s.run(way).ok;
                GIANT_CHECK(went == twin.run(way).ok);
                if (!went) break;
                all = same(way, i);
            }
        }
        GIANT_CHECK(all);
        s.state.meshes = nullptr;
        twin.state.meshes = nullptr;
    }
}

GIANT_TEST("game logic: a world is opened while a game plays without asking about what only the game changed") {
    Stage s;
    GIANT_CHECK(s.run("save_world").ok && s.run("play", {{"on", true}}).ok);
    s.frame();
    GIANT_CHECK(s.game("set_entity", {{"id", 2}, {"visible", false}}).ok);
    GIANT_CHECK(!s.run("open_world", {{"folder", path_to_utf8(s.folder / "none")}}).ok && s.play.playing());
    GIANT_CHECK(s.run("open_world", {{"folder", path_to_utf8(s.folder)}}).ok && !s.play.playing());
}

GIANT_TEST("game logic: a world's scripts go with it, as does the question about them; those loaded by hand stay") {
    Stage s;
    const std::string dir = "giant_logic_scripts_" + path_to_utf8(s.folder.filename());
    const std::string file = dir + "/Game.dll", other = dir + "/Other.dll";
    std::filesystem::create_directories(dir);
    GIANT_CHECK(write_text_file(file, "not an assembly") && write_text_file(other, "nor this"));
    s.state.dotnet_available = true;
    s.state.scripts_consent = ScriptsConsent::ask;
    // (Given in full, or as Windows writes it: kept from the working folder.)
    GIANT_CHECK(s.run("set_game_rules", {{"scripts", path_to_utf8(std::filesystem::absolute(file))}}).value["scripts"] == file);
    GIANT_CHECK(s.run("set_game_rules", {{"scripts", "./" + dir + "/../" + dir + "//Game.dll"}}).value["scripts"] == file);
    GIANT_CHECK(!s.run("set_game_rules", {{"include", {"./"}}}).ok && !s.run("set_game_rules", {{"include", {dir + "/.."}}}).ok);
    GIANT_CHECK(!s.run("set_game_rules", {{"scripts", "//server/share/Game.dll"}}).ok && !s.run("set_game_rules", {{"scripts", "../" + file}}).ok);
    GIANT_CHECK(!s.run("set_ui_font", {{"name", "text"}, {"path", "//server/share/a.ttf"}}).ok);
    GIANT_CHECK(s.run("set_game_rules", {{"scripts", dir + "\\Game.dll"}}).value["scripts"] == file && s.run("save_world").ok);
    const Json open = {{"folder", path_to_utf8(s.folder)}, {"discard_unsaved", true}};
    const auto opened = [&] {
        GIANT_CHECK(s.run("open_world", open).ok);
        s.frames(2);
    };
    opened();
    GIANT_CHECK(s.state.scripts_request == script_file_key(path_from_utf8(file)) && s.state.scripts_asked_by_world);
    // Another scene: the question is withdrawn.
    GIANT_CHECK(s.run("new_scene").ok);
    s.frames(2);
    GIANT_CHECK(!s.state.scripts_request && !s.state.scripts_by_world && !s.state.scripts_asked_by_world);
    // Allowed and loaded: gone with the world too.
    opened();
    (void)answer_scripts_request(s.state, true);
    const auto load = [&] { // (as the main loop does)
        if (s.state.scripts_unload_requested) s.state.scripts_loaded.clear();
        if (s.state.scripts_unload_requested) s.state.scripts_by_world = false;
        s.state.scripts_unload_requested = false;
        if (!s.state.scripts_to_load.empty()) {
            s.state.scripts_loaded = std::move(s.state.scripts_to_load);
            s.state.scripts_by_world = std::exchange(s.state.scripts_asked_by_world, false);
        }
        s.state.scripts_to_load.clear();
    };
    load();
    GIANT_CHECK(!s.state.scripts_loaded.empty() && worlds_own_scripts(s.state));
    // Built again and read again: the world's still. Another world that names the same: read afresh, those before gone first.
    GIANT_CHECK(s.run("load_scripts", {{"path", s.state.scripts_loaded}}).ok && s.state.scripts_by_world);
    load();
    // Asked about another and told no: the world's are its still.
    GIANT_CHECK(worlds_own_scripts(s.state) && s.state.scripts_by_world && s.run("load_scripts", {{"path", other}}).value["asked"] == true);
    (void)answer_scripts_request(s.state, false);
    GIANT_CHECK(s.state.scripts_by_world && !worlds_scripts_leave(s.state));
    opened();
    GIANT_CHECK(s.state.scripts_asked_by_world && !s.state.scripts_by_world && s.state.scripts_unload_requested && s.state.scripts_fresh && !s.state.scripts_to_load.empty());
    load();
    GIANT_CHECK(worlds_own_scripts(s.state));
    GIANT_CHECK(s.run("new_scene").ok);
    s.frames(2);
    load();
    GIANT_CHECK(s.state.scripts_loaded.empty());
    // By hand: they stay, and the world's are not loaded over them.
    GIANT_CHECK(s.run("load_scripts", {{"path", other}}).ok);
    (void)answer_scripts_request(s.state, true);
    load();
    opened();
    load();
    GIANT_CHECK(s.state.scripts_loaded == script_file_key(path_from_utf8(other)) && !worlds_own_scripts(s.state) && !s.state.scripts_request);
    // Where commands may load scripts unasked, a world's still run only when one says so.
    GIANT_CHECK(s.run("unload_scripts").ok);
    load();
    s.state.scripts_consent = ScriptsConsent::by_command;
    opened();
    GIANT_CHECK(s.state.scripts_to_load.empty() && !s.state.scripts_request);
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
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
