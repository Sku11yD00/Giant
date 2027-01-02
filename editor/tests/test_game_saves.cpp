// Game saves in the editor: what simulating broke saved beside the world
// (never in its files), shown again on loading over a whole world, with
// the camera and the weather; only changes written again; another world's
// save refused unless forced; slots listed and deleted; the game closed.
#include "../src/animation_state.h"
#include "../src/clock_state.h"
#include "../src/editor_commands.h"
#include "../src/far_ground.h"
#include "../src/checkpoint_state.h"
#include "../src/game_saves.h"
#include "../src/hand_state.h"
#include "../src/ride_state.h"
#include "../src/follower_state.h"
#include "../src/growth_state.h"
#include "../src/hit_targets.h"
#include "../src/mesh_library.h"
#include "../src/nav_state.h"
#include "../src/people_routines.h"
#include "../src/people_state.h"
#include "../src/people_travel.h"
#include "../src/physics_state.h"
#include "../src/play_state.h"
#include "../src/ragdoll_state.h"
#include "../src/scatter_placer.h"
#include "../src/trigger_state.h"
#include "../src/use_state.h"
#include "../src/wet_characters.h"
#include "../src/walker_state.h"
#include "../src/weather_state.h"
#include "../src/world_streaming.h"

#include "gltf_test_files.h"
#include "giant_test.h"

#include "giant/world/people.h"
#include "giant/world/scene.h"
#include "giant/world/weather.h"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <thread>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <string>
#include <utility>
#include <vector>

using namespace giant;
using namespace giant::editor;
using ai::Json;

namespace {

std::filesystem::path fresh_folder() {
    static std::atomic<int> n{0};
    const std::filesystem::path p =
        std::filesystem::temp_directory_path() /
        ("giant_game_save_test_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + "_" +
         std::to_string(n++));
    std::filesystem::remove_all(p);
    return p;
}

std::string read_all(const std::filesystem::path& p) {
    std::ifstream f(p, std::ios::binary);
    return {std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>()};
}

// The world's own files (not its saves), by path.
std::map<std::string, std::string> world_files(const std::filesystem::path& folder) {
    std::map<std::string, std::string> out;
    for (const auto& e : std::filesystem::recursive_directory_iterator(folder)) {
        if (!e.is_regular_file()) continue;
        const std::string rel = std::filesystem::relative(e.path(), folder).generic_string();
        if (rel.rfind("saves/", 0) == 0) continue;
        out[rel] = read_all(e.path());
    }
    return out;
}

} // namespace

GIANT_TEST("game saves: what simulating broke is saved beside the world and shown again on loading") {
    const std::filesystem::path folder = fresh_folder();
    {
        PhysicsState physics;
        WeatherState weather;
        WorldStreaming streaming;
        GameSaves saves;
        EditorState state;
        state.physics = &physics;
        state.weather = &weather;
        state.world = &streaming;
        state.saves = &saves;
        ai::CommandRegistry commands;
        register_scene_commands(commands, state);
        register_physics_commands(commands, state);
        register_save_commands(commands, state);
        const auto run = [&](const char* name, const Json& args = Json::object()) {
            return commands.execute(name, args, {});
        };
        world::Scene& scene = state.scene;
        scene.terrain.set_samples(16);
        for (i32 x = 0; x <= 3; ++x) scene.terrain.set({x, 0}, world::Terrain::Heights(256, 0.0f));
        world::ScatterLayer l;
        l.name = "pines";
        l.spacing = 16.0f;
        l.jitter = 0.0f;
        world::ScatterItem item;
        item.shape = world::Shape::cube;
        item.tree = world::ScatterTree{};
        l.items = {item};
        l.area = world::ScatterArea{128.0, 0.0, 256.0, 64.0}; // cells 2 and 3
        scene.scatter.push_back(l);
        world::Kit tower;
        tower.name = "tower";
        tower.breakable = true;
        for (int i = 0; i < 3; ++i) {
            world::KitPiece p;
            p.transform.position = {0.0, 0.5 + i, 0.0};
            tower.pieces.push_back(p);
        }
        scene.kits.push_back(tower);
        world::Entity e;
        e.shape = world::Shape::kit;
        e.kit = "tower";
        e.transform.position = {32.0, 0.0, 32.0};
        scene.add(e);
        GIANT_CHECK(!run("save_game", {{"slot", "one"}}).ok); // no world open
        // The world keeps a fallen tree in cell 3 (the forest knows it; play never touches it).
        world::CellDamage kept3;
        world::KeptTree t3;
        t3.x = 250.0;
        t3.z = 10.0;
        t3.position = {250.0, 0.0, 10.0};
        kept3.trees.push_back(t3);
        scene.set_damage({3, 0}, kept3);
        GIANT_CHECK(streaming.create(folder, scene, state.scene_generation, {}).error.empty());
        const std::map<std::string, std::string> files = world_files(folder);
        ScatterPlacer placer;
        placer.finish(scene, scene.terrain.take_changes());
        const DVec3 far{3000.0, 10.0, 32.0}; // rubble and laid trees, no bodies
        const auto frame = [&] {
            physics.feed_forest(scene, placer, far);
            physics.update(scene, scene.take_changes(), 1.0 / 60.0);
            saves.update(state, 1.0 / 60.0); // (before the weather, as the main loop has it)
            weather.update(saves.weather() != nullptr ? *saves.weather() : scene.weather, 1.0 / 60.0, far,
                           state.scene_generation);
        };
        scene.weather = world::weather_preset("rain");
        frame();
        // Broken and felled while simulating.
        GIANT_CHECK(run("simulate", {{"on", true}}).ok);
        ai::CommandResult r = run("impact", {{"point", {32.6, 1.5, 32.0}}, {"radius", 0.3}, {"impulse", 6000.0}});
        GIANT_CHECK(r.ok && r.value["loosened"] == 2);
        r = run("impact", {{"point", {160.0, 1.0, 32.0}}, {"radius", 20.0}, {"impulse", 1e6}});
        const u64 felled = r.value["felled"].get<u64>();
        GIANT_CHECK(felled > 2);
        frame();
        state.camera.position = {40.0, 3.0, 20.0};
        state.camera.yaw_degrees = 33.0f;
        weather.set_ground({0.3f, 0.0f, 0.6f, 0.4f}); // (ice kept too)
        r = run("save_game", {{"slot", "one"}, {"wait", true}});
        GIANT_CHECK(r.ok && r.value["saves"] == 1 && r.value["error"] == "" && r.value["base_slot"] == "one");
        const u64 cells = r.value["cells"].get<u64>();
        GIANT_CHECK(cells >= 2 && r.value["written"] == cells + 10); // the cells and the sections (camera, weather, bodies, walkers, growth, followers, hands, ragdolls, people)
        // The world itself is untouched.
        GIANT_CHECK(scene.damage().size() == 1 && scene.game_damage().empty() && world_files(folder) == files);
        GIANT_CHECK(std::filesystem::exists(folder / "saves" / "one" / "save.json"));

        // Stopped: whole again; elsewhere, other weather.
        GIANT_CHECK(run("simulate", {{"on", false}}).ok);
        scene.weather = world::weather_preset("clear");
        frame();
        r = run("get_physics");
        GIANT_CHECK(r.value["broken_kits"] == 0 && r.value["trees"]["fallen"] == 0);
        state.camera.position = {0.0, 50.0, 0.0};
        // Loaded: the save's damage shows as the game's, the camera and the weather come back.
        r = run("load_game", {{"slot", "one"}, {"wait", true}});
        GIANT_CHECK(r.ok && r.value["loads"] == 1 && r.value["game_cells"] == cells && r.value["weather_override"] == true);
        GIANT_CHECK(state.camera.position == DVec3(40.0, 3.0, 20.0) && state.camera.yaw_degrees == 33.0f);
        GIANT_CHECK(saves.weather() != nullptr && *saves.weather() == *world::weather_preset("rain"));
        for (int i = 0; i < 3; ++i) frame();
        physics.flush(scene);
        r = run("get_physics");
        GIANT_CHECK(r.value["kept"]["pieces_down"] == 2 && r.value["kept"]["trees_down"] == felled);
        GIANT_CHECK(r.value["kept"]["cells"] == 1 && r.value["kept"]["game"]["cells"] == cells);
        GIANT_CHECK(weather.shown() && *weather.shown() == *world::weather_preset("rain"));
        GIANT_CHECK(std::fabs(weather.ground().ice - 0.6f) < 0.01f && std::fabs(weather.ground().sea_ice - 0.4f) < 0.01f);
        GIANT_CHECK(!run("keep_damage").ok); // the game's is not the world's
        // Saved again, nothing changed: only the sections are written.
        r = run("save_game", {{"slot", "one"}, {"wait", true}});
        GIANT_CHECK(r.ok && r.value["written"] == 10 && r.value["cells"] == cells);
        GIANT_CHECK(world_files(folder) == files);
        GIANT_CHECK(scene.game_damage_in({3, 0}) == nullptr); // the world's alone there: not the save's
        // The scene's weather changed: it shows again.
        scene.weather = world::weather_preset("fog");
        frame();
        GIANT_CHECK(saves.weather() == nullptr && weather.shown() && *weather.shown() == *world::weather_preset("fog"));
        // A base slot deleted on the disk: the next save there is whole, not refused.
        GIANT_CHECK(run("delete_save", {{"slot", "one"}, {"wait", true}}).ok);
        GIANT_CHECK(run("get_save").value["base_slot"] == "");
        r = run("save_game", {{"slot", "one"}, {"wait", true}});
        GIANT_CHECK(r.ok && r.value["written"] == cells + 10);

        // Another slot (whole), then made to look of another world: refused unless forced.
        r = run("save_game", {{"slot", "two"}, {"wait", true}});
        GIANT_CHECK(r.ok && r.value["written"] == cells + 10);
        const std::filesystem::path manifest = folder / "saves" / "two" / "save.json";
        std::string text = read_all(manifest);
        const usize at = text.find("\"hash\": \"");
        GIANT_CHECK(at != std::string::npos);
        text[at + 9] = text[at + 9] == '0' ? '1' : '0';
        {
            std::ofstream out(manifest, std::ios::binary | std::ios::trunc);
            out << text;
        }
        r = run("list_saves");
        GIANT_CHECK(r.ok && r.value["slots"].size() == 2 && r.value["slots"][0]["of_this_world"] == true &&
                    r.value["slots"][1]["of_this_world"] == false);
        r = run("load_game", {{"slot", "two"}, {"wait", true}});
        GIANT_CHECK(!r.ok && r.error.find("force") != std::string::npos);
        GIANT_CHECK(scene.game_damage().size() == cells); // left as it was
        r = run("load_game", {{"slot", "two"}, {"force", true}, {"wait", true}});
        GIANT_CHECK(r.ok && r.value["game_cells"] == cells);
        GIANT_CHECK(!run("load_game", {{"slot", "none"}, {"wait", true}}).ok);
        GIANT_CHECK(!run("load_game", {{"slot", "Bad"}}).ok);
        // Deleted; closed: the world shows as it is kept (whole).
        GIANT_CHECK(run("delete_save", {{"slot", "two"}, {"wait", true}}).ok && !run("delete_save", {{"slot", "two"}}).ok);
        GIANT_CHECK(run("list_saves").value["slots"].size() == 1);
        r = run("close_game");
        GIANT_CHECK(r.ok && r.value["game_cells"] == 0 && r.value["base_slot"] == "");
        for (int i = 0; i < 3; ++i) frame();
        r = run("get_physics");
        GIANT_CHECK(r.value["kept"]["pieces_down"] == 0 && r.value["kept"]["trees_down"] == 0);
        // Not waited for: started, and done by the frames.
        r = run("load_game", {{"slot", "one"}});
        GIANT_CHECK(r.ok && r.value["doing"] == "loading");
        GIANT_CHECK(!run("save_game", {{"slot", "one"}}).ok); // one at a time
        for (int i = 0; i < 200 && saves.busy(); ++i) {
            saves.wait();
            frame();
        }
        GIANT_CHECK(!saves.busy() && scene.game_damage().size() == cells && saves.status().loads == 3);
        // A new scene: the game is not its.
        GIANT_CHECK(run("new_scene").ok);
        frame();
        GIANT_CHECK(saves.status().base_slot.empty() && scene.game_damage().empty());
        GIANT_CHECK(!run("save_game", {{"slot", "one"}}).ok);
    }
    std::error_code error;
    std::filesystem::remove_all(folder, error);
}

GIANT_TEST("game saves: a cell's kept trees stay with a new break there; set_weather ends a game's weather; the time comes back") {
    const std::filesystem::path folder = fresh_folder();
    {
        PhysicsState physics;
        WeatherState weather;
        ClockState clock;
        WorldStreaming streaming;
        GameSaves saves;
        EditorState state;
        state.physics = &physics;
        state.weather = &weather;
        state.clock = &clock;
        state.world = &streaming;
        state.saves = &saves;
        ai::CommandRegistry commands;
        register_scene_commands(commands, state);
        register_physics_commands(commands, state);
        register_weather_commands(commands, state);
        register_save_commands(commands, state);
        const auto run = [&](const char* name, const Json& args = Json::object()) {
            return commands.execute(name, args, {});
        };
        world::Scene& scene = state.scene;
        scene.terrain.set_samples(16);
        scene.terrain.set({0, 0}, world::Terrain::Heights(256, 0.0f));
        world::Kit tower;
        tower.name = "tower";
        tower.breakable = true;
        for (int i = 0; i < 3; ++i) {
            world::KitPiece p;
            p.transform.position = {0.0, 0.5 + i, 0.0};
            tower.pieces.push_back(p);
        }
        scene.kits.push_back(tower);
        world::Entity e;
        e.shape = world::Shape::kit;
        e.kit = "tower";
        e.transform.position = {32.0, 0.0, 32.0};
        scene.add(e);
        // A kept tree record in the tower's cell (the world's; no forest knows the cell: no scatter).
        world::CellDamage kept;
        world::KeptTree t;
        t.x = 10.0;
        t.z = 10.0;
        t.position = {10.0, 0.0, 10.0};
        kept.trees.push_back(t);
        scene.set_damage({0, 0}, kept);
        scene.weather = world::weather_preset("clear");
        scene.clock.on = true;
        scene.clock.hours = 9.0;
        scene.clock.speed = 3600.0f; // an hour a second
        GIANT_CHECK(streaming.create(folder, scene, state.scene_generation, {}).error.empty());
        ScatterPlacer placer;
        placer.finish(scene, scene.terrain.take_changes());
        const DVec3 far{3000.0, 10.0, 32.0};
        const auto frame = [&] {
            physics.feed_forest(scene, placer, far);
            physics.update(scene, scene.take_changes(), 1.0 / 60.0);
            saves.update(state, 1.0 / 60.0);
            weather.update(saves.weather() != nullptr ? *saves.weather() : scene.weather, 1.0 / 60.0, far,
                           state.scene_generation);
            clock.update(scene.clock, 1.0 / 60.0, true, state.scene_generation); // (as if playing)
        };
        frame();
        GIANT_CHECK(run("simulate", {{"on", true}}).ok);
        GIANT_CHECK(run("impact", {{"point", {32.6, 1.5, 32.0}}, {"radius", 0.3}, {"impulse", 6000.0}}).value["loosened"] == 2);
        frame();
        GIANT_CHECK(run("save_game", {{"slot", "mixed"}, {"wait", true}}).ok);
        const world::Clock saved_time = clock.shown();
        GIANT_CHECK(saved_time.hours > 9.0);
        for (int i = 0; i < 30; ++i) frame(); // half an hour on
        GIANT_CHECK(clock.shown().hours > saved_time.hours + 0.4);
        GIANT_CHECK(run("simulate", {{"on", false}}).ok);
        scene.weather = world::weather_preset("storm"); // (a value the save's is not)
        frame();
        GIANT_CHECK(run("load_game", {{"slot", "mixed"}, {"wait", true}}).ok);
        // The game's cell holds the break and the world's tree both.
        const world::CellDamage* shown = scene.shown_damage_in({0, 0});
        GIANT_CHECK(shown != nullptr && scene.game_damage_in({0, 0}) == shown);
        GIANT_CHECK(shown->kits.size() == 1 && shown->kits[0].pieces.size() == 2 && shown->trees.size() == 1);
        // The time of day the save had, and play goes on from it.
        GIANT_CHECK(std::fabs(clock.shown().hours - saved_time.hours) < 1e-9 && clock.shown().day == saved_time.day);
        frame();
        GIANT_CHECK(std::fabs(clock.shown().hours - (saved_time.hours + 1.0 / 60.0)) < 1e-6);
        // The save's weather shows; set_weather (to the scene's own, even) ends it.
        frame();
        GIANT_CHECK(saves.weather() != nullptr && *saves.weather() == *world::weather_preset("clear"));
        GIANT_CHECK(run("set_weather", {{"preset", "storm"}}).ok && saves.weather() == nullptr);
        frame();
        GIANT_CHECK(weather.shown() && *weather.shown() == *world::weather_preset("storm"));
        // Closing the game: the scene's own time again.
        GIANT_CHECK(clock.shown().hours > 9.0 && !(clock.shown() == scene.clock));
        GIANT_CHECK(run("close_game").ok && clock.shown() == scene.clock);
    }
    std::error_code error;
    std::filesystem::remove_all(folder, error);
}

GIANT_TEST("game saves: the ground dented is saved and pressed in again, never into the world's files") {
    const std::filesystem::path folder = fresh_folder();
    {
        PhysicsState physics;
        WorldStreaming streaming;
        GameSaves saves;
        EditorState state;
        state.physics = &physics;
        state.world = &streaming;
        state.saves = &saves;
        ai::CommandRegistry commands;
        register_scene_commands(commands, state);
        register_physics_commands(commands, state);
        register_save_commands(commands, state);
        const auto run = [&](const char* name, const Json& args = Json::object()) {
            return commands.execute(name, args, {});
        };
        world::Scene& scene = state.scene;
        scene.terrain.set_samples(16);
        for (i32 x = 0; x <= 2; ++x) scene.terrain.set({x, 0}, world::Terrain::Heights(256, 1.0f));
        GIANT_CHECK(streaming.create(folder, scene, state.scene_generation, {}).error.empty());
        const std::map<std::string, std::string> files = world_files(folder);
        const world::Terrain::Heights authored = *scene.terrain.find({0, 0});
        const u64 v0 = scene.terrain.version({0, 0});
        const auto frame = [&] {
            physics.update(scene, scene.take_changes(), 1.0 / 60.0);
            saves.update(state, 1.0 / 60.0);
        };
        frame();
        // A crater over the edge of tiles 0 and 1 while simulating.
        GIANT_CHECK(run("simulate", {{"on", true}}).ok);
        world::Dent crater;
        crater.radius = 6.0;
        crater.depth = 2.0f;
        GIANT_CHECK(physics.dent(scene, crater, {64.0, 1.0, 32.0}) == 2);
        const world::Terrain::Heights dented0 = *scene.terrain.find({0, 0});
        const world::Terrain::Heights dented1 = *scene.terrain.find({1, 0});
        GIANT_CHECK(dented0 != authored);
        ai::CommandResult r = run("save_game", {{"slot", "dug"}, {"wait", true}});
        GIANT_CHECK(r.ok && r.value["tiles"] == 2 && r.value["cells"] == 2);
        GIANT_CHECK(world_files(folder) == files);
        // Stopped: the ground as authored again.
        GIANT_CHECK(run("simulate", {{"on", false}}).ok);
        frame();
        GIANT_CHECK(*scene.terrain.find({0, 0}) == authored && scene.terrain.version({0, 0}) == v0);
        // Loaded: the save's ground pressed in, the world's files never written with it.
        saves.ground_tiles_per_frame = 1;
        r = run("load_game", {{"slot", "dug"}});
        GIANT_CHECK(r.ok);
        saves.wait();
        frame();
        GIANT_CHECK(physics.game_ground().tiles() == 1 && saves.busy()); // a tile a frame
        frame();
        frame();
        GIANT_CHECK(!saves.busy() && physics.game_ground().tiles() == 2);
        GIANT_CHECK(*scene.terrain.find({0, 0}) == dented0 && *scene.terrain.find({1, 0}) == dented1);
        GIANT_CHECK(!run("keep_damage").ok && !run("clear_damage").ok); // a game's ground is shown
        r = run("save_world");
        GIANT_CHECK(r.ok);
        GIANT_CHECK(world_files(folder) == files);
        GIANT_CHECK(*scene.terrain.find({0, 0}) == dented0); // (still shown)
        // Simulating over it: stopping goes back to the game's ground, not the world's.
        GIANT_CHECK(run("simulate", {{"on", true}}).ok);
        GIANT_CHECK(physics.dent(scene, crater, {20.0, 1.0, 20.0}) == 1);
        GIANT_CHECK(*scene.terrain.find({0, 0}) != dented0);
        r = run("save_game", {{"slot", "dug"}, {"wait", true}});
        GIANT_CHECK(r.ok && r.value["tiles"] == 2 && r.value["written"] == 11); // tile 0's cell, camera, weather, bodies, walkers, growth, followers, hands, ragdolls, people
        GIANT_CHECK(run("simulate", {{"on", false}}).ok);
        frame();
        GIANT_CHECK(*scene.terrain.find({0, 0}) == dented0);
        // Sculpted over: that tile's game ground goes (the edit is the world's now), the other stays.
        scene.terrain.modify({1, 0})->at(0) = 5.0f;
        r = run("save_game", {{"slot", "dug"}, {"wait", true}});
        GIANT_CHECK(r.ok && r.value["tiles"] == 1);
        scene.terrain.restore({1, 0}, dented1, 0);
        // Closed: the ground as authored, with its versions (nothing reads as edited).
        GIANT_CHECK(run("close_game").ok);
        GIANT_CHECK(*scene.terrain.find({0, 0}) == authored && scene.terrain.version({0, 0}) == v0);
        GIANT_CHECK(physics.game_ground().tiles() == 0 && run("keep_damage").ok);
        // A tile not in the scene yet waits for it (a first save has tile 0's dents only now).
        r = run("load_game", {{"slot", "dug"}, {"wait", true}});
        GIANT_CHECK(r.ok && r.value["tiles"] == 1);
        GIANT_CHECK(run("close_game").ok);
        std::optional<world::Terrain::Heights> gone = scene.terrain.remove({0, 0});
        r = run("load_game", {{"slot", "dug"}, {"wait", true}});
        GIANT_CHECK(r.ok && r.value["ground_waiting"] == 1 && r.value["game_tiles"] == 0);
        GIANT_CHECK(!run("keep_damage").ok);
        scene.terrain.set({0, 0}, std::move(*gone));
        frame();
        GIANT_CHECK(saves.ground_waiting() == 0 && physics.game_ground().tiles() == 1);
        GIANT_CHECK(*scene.terrain.find({0, 0}) == dented0);
        GIANT_CHECK(run("close_game").ok);
        GIANT_CHECK(*scene.terrain.find({0, 0}) == authored);
    }
    std::error_code error;
    std::filesystem::remove_all(folder, error);
}

GIANT_TEST("game saves: the bodies simulating moved are put back where they were; autosave while playing") {
    const std::filesystem::path folder = fresh_folder();
    {
        PhysicsState physics;
        PlayState play{physics};
        WorldStreaming streaming;
        GameSaves saves;
        EditorState state;
        state.physics = &physics;
        state.play = &play;
        state.world = &streaming;
        state.saves = &saves;
        ai::CommandRegistry commands;
        register_scene_commands(commands, state);
        register_physics_commands(commands, state);
        register_save_commands(commands, state);
        const auto run = [&](const char* name, const Json& args = Json::object()) {
            return commands.execute(name, args, {});
        };
        world::Scene& scene = state.scene;
        world::Entity floor;
        floor.shape = world::Shape::plane;
        floor.transform.position = {32.0, 0.0, 32.0};
        floor.transform.scale = {60.0f, 1.0f, 60.0f};
        scene.add(floor);
        world::Entity crate;
        crate.shape = world::Shape::cube;
        crate.body = world::BodyKind::dynamic;
        crate.transform.position = {30.0, 3.0, 30.0};
        const world::EntityId id = scene.add(crate);
        GIANT_CHECK(streaming.create(folder, scene, state.scene_generation, {}).error.empty());
        const auto frame = [&](double seconds = 1.0 / 60.0) {
            physics.update(scene, scene.take_changes(), 1.0 / 60.0);
            saves.update(state, seconds);
        };
        frame();
        // Simulating (not playing): the crate falls and is pushed aside.
        GIANT_CHECK(run("simulate", {{"on", true}}).ok);
        GIANT_CHECK(run("step_physics", {{"seconds", 2}}).ok);
        const world::Transform* pose = &physics.bodies().poses().at(id);
        GIANT_CHECK(std::fabs(pose->position.y - 0.5) < 0.05);
        const Quat turned = normalize(Quat{0.0f, 0.38268343f, 0.0f, 0.92387953f});
        GIANT_CHECK(physics.place_body(id, {40.0, 0.5, 25.0}, turned));
        const DVec3 saved_at{40.0, 0.5, 25.0};
        ai::CommandResult r = run("save_game", {{"slot", "crate"}, {"wait", true}});
        GIANT_CHECK(r.ok && r.value["bodies"] == 1);
        // Stopped: the crate back where the scene has it.
        GIANT_CHECK(run("simulate", {{"on", false}}).ok);
        frame();
        GIANT_CHECK(physics.bodies().poses().empty());
        // Loaded: simulating again, the crate where it was saved (a share a frame, once its body is made).
        r = run("load_game", {{"slot", "crate"}, {"wait", true}});
        GIANT_CHECK(r.ok && r.value["bodies"] == 1 && physics.simulating());
        for (int i = 0; i < 4 && saves.bodies_waiting() > 0; ++i) frame();
        GIANT_CHECK(saves.bodies_waiting() == 0 && saves.status().bodies_applied == 1);
        GIANT_CHECK(physics.bodies().poses().count(id) == 1);
        const DVec3 now = physics.bodies().poses().at(id).position;
        GIANT_CHECK(std::fabs(now.x - saved_at.x) < 0.01 && std::fabs(now.z - saved_at.z) < 0.01);
        // Moved in the world since: not put back (not this save's).
        GIANT_CHECK(run("simulate", {{"on", false}}).ok);
        GIANT_CHECK(run("set_entity", {{"id", id}, {"position", {20.0, 3.0, 20.0}}}).ok);
        frame();
        r = run("load_game", {{"slot", "crate"}, {"wait", true}});
        GIANT_CHECK(r.ok && saves.bodies_waiting() == 0 && saves.status().bodies_skipped == 1);
        GIANT_CHECK(physics.bodies().poses().count(id) == 0);
        // Deleted from the world since: it waits (it may yet stream in) and holds nothing else back.
        GIANT_CHECK(run("delete_entities", {{"ids", {id}}}).ok);
        frame();
        r = run("load_game", {{"slot", "crate"}, {"wait", true}});
        GIANT_CHECK(r.ok && saves.bodies_waiting() == 1 && physics.simulating());
        // Autosave: while playing, every autosave_seconds of play, its own base (a user's save stays of changes).
        r = run("save_game", {{"slot", "mine"}, {"wait", true}});
        GIANT_CHECK(r.ok && r.value["base_slot"] == "mine");
        GIANT_CHECK(run("set_autosave", {{"seconds", 10}}).ok && !run("set_autosave", {{"seconds", -1}}).ok);
        state.camera.position = {32.0, 5.0, 32.0};
        GIANT_CHECK(run("play", {{"on", true}}).ok);
        for (int i = 0; i < 30 && play.waiting_for_ground(); ++i) frame();
        frame(5.0);
        GIANT_CHECK(saves.status().autosaves == 0 && !saves.busy()); // 5 s of play
        frame(6.0);
        saves.wait();
        frame();
        GIANT_CHECK(saves.status().autosaves == 1 && saves.status().autosave_error.empty());
        GIANT_CHECK(saves.status().bodies == 1 && saves.bodies_waiting() == 1); // (the waiting body kept in it)
        GIANT_CHECK(std::filesystem::exists(folder / "saves" / "autosave" / "save.json"));
        frame(1.0);
        GIANT_CHECK(saves.status().autosaves == 1); // not again until 10 s more
        r = run("save_game", {{"slot", "mine"}, {"wait", true}});
        GIANT_CHECK(r.ok && r.value["saves"] == 3 && r.value["base_slot"] == "mine");
        GIANT_CHECK(run("set_autosave", {{"seconds", 0}}).ok);
        frame(100.0);
        GIANT_CHECK(saves.status().autosaves == 1 && !saves.busy());
        // A bad bodies section is refused whole.
        GIANT_CHECK(run("play", {{"on", false}}).ok);
        const std::filesystem::path sections = folder / "saves" / "mine" / "sections";
        for (const auto& e : std::filesystem::directory_iterator(sections)) {
            if (e.path().filename().string().rfind("bodies.", 0) != 0) continue;
            std::ofstream(e.path(), std::ios::binary) << "{\"simulating\": true, \"poses\": [{\"entity\": 1, "
                                                          "\"position\": [0, 0, 0], \"rotation\": [0, 0, 0, 2], "
                                                          "\"of\": {\"position\": [0, 0, 0], \"rotation\": [0, 0, 0, 1]}}]}";
        }
        r = run("load_game", {{"slot", "mine"}, {"wait", true}});
        GIANT_CHECK(!r.ok);
    }
    std::error_code error;
    std::filesystem::remove_all(folder, error);
}

GIANT_TEST("game saves: the player is put back as it was: on a wall, in the air, and where stopping returns to") {
    const std::filesystem::path folder = fresh_folder();
    {
        PhysicsState physics;
        PlayState play{physics};
        WorldStreaming streaming;
        GameSaves saves;
        EditorState state;
        state.physics = &physics;
        state.play = &play;
        state.world = &streaming;
        state.saves = &saves;
        ai::CommandRegistry commands;
        register_scene_commands(commands, state);
        register_physics_commands(commands, state);
        register_save_commands(commands, state);
        const auto run = [&](const char* name, const Json& args = Json::object()) {
            return commands.execute(name, args, {});
        };
        world::Scene& scene = state.scene;
        world::Entity floor;
        floor.shape = world::Shape::plane;
        floor.transform.position = {32.0, 0.0, 32.0};
        floor.transform.scale = {60.0f, 1.0f, 60.0f};
        scene.add(floor);
        world::Entity wall; // a 6 m block, its -x face at x = 38
        wall.shape = world::Shape::cube;
        wall.transform.position = {40.0, 3.0, 32.0};
        wall.transform.scale = {4.0f, 6.0f, 8.0f};
        scene.add(wall);
        GIANT_CHECK(streaming.create(folder, scene, state.scene_generation, {}).error.empty());
        const auto frame = [&] {
            play.before_step(scene, state.camera, state.scene_generation, 1.0 / 60.0);
            physics.update(scene, scene.take_changes(), 1.0 / 60.0);
            play.after_step(state.camera, 1.0 / 60.0);
            saves.update(state, 1.0 / 60.0);
        };
        frame();
        state.camera.position = {20.0, 5.0, 32.0};
        const EditorCamera before = state.camera; // where stopping goes back to
        GIANT_CHECK(run("play", {{"on", true}}).ok);
        for (int i = 0; i < 30 && play.waiting_for_ground(); ++i) frame();
        GIANT_CHECK(!play.waiting_for_ground());
        // On the wall, 2 m up.
        sim::PhysicsWorld& w = physics.world();
        const auto character = [&] { return *play.player(); };
        ai::CommandResult r = run("step_player", {{"seconds", 0.2}});
        GIANT_CHECK(r.ok);
        // (The player's handle is PlayState's own: put it there by its character.)
        const auto put = [&](const DVec3& at) {
            for (sim::CharacterId c = 1; c < 16; ++c) {
                if (!w.contains_character(c)) continue;
                w.set_character_position(c, at);
                return c;
            }
            return sim::k_no_character;
        };
        const sim::CharacterId me = put({37.65, 2.0, 32.0});
        GIANT_CHECK(me != sim::k_no_character && w.take_hold(me, {-1.0f, 0.0f, 0.0f}));
        GIANT_CHECK(character().climbing);
        r = run("save_game", {{"slot", "wall"}, {"wait", true}});
        GIANT_CHECK(r.ok);
        GIANT_CHECK(run("play", {{"on", false}}).ok);
        GIANT_CHECK(!play.playing() && !physics.simulating());
        state.camera.position = {0.0, 50.0, 0.0};
        r = run("load_game", {{"slot", "wall"}, {"wait", true}});
        GIANT_CHECK(r.ok && play.playing());
        for (int i = 0; i < 30 && play.waiting_for_ground(); ++i) frame();
        sim::CharacterState s = character();
        GIANT_CHECK(s.climbing && std::fabs(s.position.x - 37.65) < 0.05 && std::fabs(s.position.y - 2.0) < 0.1);
        // Stopping goes back where the saved game's play began, simulating as it was then.
        GIANT_CHECK(run("play", {{"on", false}}).ok);
        GIANT_CHECK(state.camera.position == before.position && !physics.simulating());
        // In the air, falling: it goes on falling from there.
        GIANT_CHECK(run("play", {{"on", true}}).ok);
        for (int i = 0; i < 30 && play.waiting_for_ground(); ++i) frame();
        const sim::CharacterId me2 = put({25.0, 10.0, 32.0});
        w.set_character_velocity(me2, {2.0f, -6.0f, 0.0f});
        r = run("save_game", {{"slot", "air"}, {"wait", true}});
        GIANT_CHECK(r.ok);
        GIANT_CHECK(run("play", {{"on", false}}).ok);
        r = run("load_game", {{"slot", "air"}, {"wait", true}});
        GIANT_CHECK(r.ok && play.playing());
        for (int i = 0; i < 30 && play.waiting_for_ground(); ++i) frame();
        s = character();
        GIANT_CHECK(!s.on_ground && std::fabs(s.position.y - 10.0) < 0.3 && s.velocity.y < -5.0f && s.velocity.x > 1.5f);
        // A bad player section is refused whole.
        GIANT_CHECK(run("play", {{"on", false}}).ok);
        for (const auto& e : std::filesystem::directory_iterator(folder / "saves" / "air" / "sections")) {
            if (e.path().filename().string().rfind("player.", 0) == 0)
                std::ofstream(e.path(), std::ios::binary) << "{\"feet\": [0, 0, 0]}"; // (missing keys: refused)
        }
        GIANT_CHECK(!run("load_game", {{"slot", "air"}, {"wait", true}}).ok);
    }
    std::error_code error;
    std::filesystem::remove_all(folder, error);
}

GIANT_TEST("game saves: a use point and a trigger zone that work once stay used after a load; counts, switches and cooldowns come back") {
    const std::filesystem::path folder = fresh_folder();
    {
        PhysicsState physics;
        PlayState play{physics};
        WorldStreaming streaming;
        GameSaves saves;
        UseState uses;
        TriggerState triggers;
        EditorState state;
        state.physics = &physics;
        state.play = &play;
        state.world = &streaming;
        state.saves = &saves;
        state.uses = &uses;
        state.triggers = &triggers;
        ai::CommandRegistry commands;
        register_scene_commands(commands, state);
        register_physics_commands(commands, state);
        register_save_commands(commands, state);
        const auto run = [&](const char* name, const Json& args = Json::object()) {
            return commands.execute(name, args, {});
        };
        world::Scene& scene = state.scene;
        world::Entity floor;
        floor.shape = world::Shape::plane;
        floor.transform.position = {32.0, 0.0, 32.0};
        floor.transform.scale = {60.0f, 1.0f, 60.0f};
        scene.add(floor);
        // Where the player stands: a lever that works once (the nearest, so it is the one shown), a bell with a
        // cooldown, a button the game turns off; a gate zone that fires once (with a command, to be counted), a
        // zone that fires each time with a way out, and an alarm the game turns off.
        const auto point = [&](const char* name, bool once, float cooldown, double off, float reach) {
            world::UsePoint u;
            u.name = name;
            u.position = {20.0 + off, 1.0, 32.0};
            u.reach = reach;
            u.once = once;
            u.cooldown = cooldown;
            u.look = false;
            u.through_walls = true;
            scene.uses.push_back(u);
        };
        point("lever", true, 0.0f, 0.0, 50.0f);
        point("bell", false, 30.0f, 3.0, 50.0f);
        point("button", false, 0.0f, 6.0, 50.0f);
        const world::TriggerAction counted{"stop_sounds", "{}"}; // (not known here: asked for and counted all the same)
        const auto zone = [&](const char* name, bool once, double x, float cooldown) {
            world::TriggerZone z;
            z.name = name;
            z.position = {x, 1.0, 32.0};
            z.size = {30.0f, 30.0f, 30.0f};
            z.once = once;
            z.cooldown = cooldown;
            z.on_enter.push_back(counted);
            z.on_exit.push_back(counted);
            scene.triggers.push_back(z);
        };
        zone("gate", true, 20.0, 0.0f);
        zone("alarm", false, 20.0, 0.0f);
        zone("room", false, 20.0, 0.0f);
        {
            // A camp off to one side that saves the game as he walks in, and then has one more thing to do; a
            // shrine there that does the same when used.
            world::TriggerZone camp;
            camp.name = "camp";
            camp.position = {50.0, 1.0, 55.0};
            camp.size = {6.0f, 6.0f, 6.0f};
            camp.once = true;
            camp.on_enter.push_back({"save_game", "{\"slot\": \"camp\"}"});
            camp.on_enter.push_back(counted);
            scene.triggers.push_back(camp);
            world::UsePoint shrine;
            shrine.name = "shrine";
            shrine.position = {50.0, 1.0, 55.0};
            shrine.reach = 2.5f;
            shrine.once = true;
            shrine.look = false;
            shrine.through_walls = true;
            shrine.actions.push_back({"save_game", "{\"slot\": \"shrine\"}"});
            shrine.actions.push_back(counted);
            scene.uses.push_back(shrine);
        }
        // And a crowd of others far off, to be saved used, turned and cooling: with these as many as a scene may hold.
        const u32 crowd_uses = static_cast<u32>(world::k_max_uses) - 4, crowd_zones = static_cast<u32>(world::k_max_triggers) - 4;
        for (u32 i = 0; i < std::max(crowd_uses, crowd_zones); ++i) {
            char name[32];
            std::snprintf(name, sizeof(name), "point %04u", static_cast<unsigned>(i));
            if (i < crowd_uses) point(name, i % 2 == 0, 0.0f, 5000.0 + 10.0 * i, 1.0f);
            std::snprintf(name, sizeof(name), "zone %04u", static_cast<unsigned>(i));
            if (i < crowd_zones) {
                world::TriggerZone z;
                z.name = name;
                z.position = {5000.0 + 10.0 * i, 1.0, 5000.0};
                scene.triggers.push_back(z);
            }
        }
        GIANT_CHECK(streaming.create(folder, scene, state.scene_generation, {}).error.empty());
        // (As the editor's frame: with nothing playing, what a play held of them is dropped every frame.)
        const auto frame = [&] {
            play.before_step(scene, state.camera, state.scene_generation, 1.0 / 60.0);
            physics.update(scene, scene.take_changes(), 1.0 / 60.0);
            play.after_step(state.camera, 1.0 / 60.0);
            saves.update(state, 1.0 / 60.0);
            if (play.playing() && play.player()) {
                UseWatch watch;
                watch.eyes = play.player()->position;
                uses.update(scene, watch, 1.0 / 60.0);
                TriggerWatch in;
                in.player = play.player()->position;
                triggers.update(scene, in, commands, 1.0 / 60.0);
            } else {
                uses.stop();
                triggers.stop();
            }
        };
        const auto settle = [&] {
            for (int i = 0; i < 30 && play.waiting_for_ground(); ++i) frame();
            frame();
            frame();
        };
        // A load as the game's: not waited for, the frames going on while it comes in.
        const auto load = [&](const char* slot) {
            const ai::CommandResult r = run("load_game", {{"slot", slot}});
            for (int i = 0; i < 2000 && saves.busy(); ++i) {
                frame();
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
            return r.ok && !saves.busy();
        };
        frame();
        state.camera.position = {20.0, 5.0, 32.0};
        GIANT_CHECK(run("play", {{"on", true}}).ok);
        GIANT_CHECK(triggers.set_enabled(scene, "alarm", false)); // (before he is in it)
        GIANT_CHECK(uses.set_enabled(scene, "button", false));
        settle();
        // He stands in the gate and the room: each has fired, its command run. The lever can be used.
        GIANT_CHECK(triggers.zone("gate") != nullptr && triggers.zone("gate")->fired_once && triggers.zone("gate")->enters == 1);
        GIANT_CHECK(triggers.zone("room")->enters == 1 && triggers.runs() == 2);
        GIANT_CHECK(uses.shown() == "lever");
        // Saved before he pulls it.
        GIANT_CHECK(run("save_game", {{"slot", "before"}, {"wait", true}}).ok);
        GIANT_CHECK(uses.press(scene, commands));
        frame();
        GIANT_CHECK(uses.point("lever")->fired_once && uses.point("lever")->used == 1 && uses.shown() == "bell");
        GIANT_CHECK(uses.press(scene, commands)); // the bell: cooling now for half a minute
        frame();
        GIANT_CHECK(uses.shown().empty()); // (the button is off)
        // The crowd, each its own way. What is expected back, by name as kept() gives them.
        std::vector<UseState::Kept> want_uses;
        std::vector<TriggerState::Kept> want_zones;
        for (u32 i = 0; i < std::max(crowd_uses, crowd_zones); ++i) {
            char name[32];
            if (i < crowd_uses) {
                std::snprintf(name, sizeof(name), "point %04u", static_cast<unsigned>(i));
                // (Some only used, some only turned, some only cooling: each alone is worth keeping.)
                UseState::Kept u{name, i % 4 == 0, i % 4 == 1 ? std::optional<bool>(i % 8 == 1) : std::nullopt, i % 4 == 2 ? u64{i} * 1000003u : 0u, i % 4 == 3 ? 2.5 * i : 0.0};
                uses.restore(u);
                want_uses.push_back(u);
            }
            if (i < crowd_zones) {
                std::snprintf(name, sizeof(name), "zone %04u", static_cast<unsigned>(i));
                TriggerState::Kept z{name, i % 2 == 1, i % 4 == 0 ? std::optional<bool>(i % 8 == 0) : std::nullopt, u64{i} + 1, u64{i} * 7u, i % 7 == 0 ? 1.25 * i : 0.0, false};
                triggers.restore(z);
                want_zones.push_back(z);
            }
        }
        want_uses.push_back({"lever", true, std::nullopt, 1, 0.0});
        want_uses.push_back({"bell", true, std::nullopt, 1, 30.0});
        want_uses.push_back({"button", false, false, 0, 0.0});
        want_zones.push_back({"gate", true, std::nullopt, 1, 0, 0.0, true});
        want_zones.push_back({"alarm", false, false, 0, 0, 0.0, false});
        want_zones.push_back({"room", true, std::nullopt, 1, 0, 0.0, true});
        std::sort(want_uses.begin(), want_uses.end(), [](const auto& x, const auto& y) { return x.name < y.name; });
        std::sort(want_zones.begin(), want_zones.end(), [](const auto& x, const auto& y) { return x.name < y.name; });
        // (`slow`: how far a cooldown may have run on, seconds.)
        const auto same = [&](double slow) {
            const std::vector<UseState::Kept> now_uses = uses.kept();
            const std::vector<TriggerState::Kept> now_zones = triggers.kept();
            bool all = now_uses.size() == want_uses.size() && now_zones.size() == want_zones.size();
            for (usize i = 0; all && i < now_uses.size(); ++i) {
                const UseState::Kept& x = now_uses[i];
                const UseState::Kept& y = want_uses[i];
                all = x.name == y.name && x.fired_once == y.fired_once && x.enabled == y.enabled && x.used == y.used && x.quiet_for <= y.quiet_for + 1e-9 &&
                      x.quiet_for >= y.quiet_for - slow;
                if (!all) std::printf("    use point %s differs\n", y.name.c_str());
            }
            for (usize i = 0; all && i < now_zones.size(); ++i) {
                const TriggerState::Kept& x = now_zones[i];
                const TriggerState::Kept& y = want_zones[i];
                all = x.name == y.name && x.fired_once == y.fired_once && x.enabled == y.enabled && x.enters == y.enters && x.exits == y.exits &&
                      x.occupied == y.occupied && x.quiet_for <= y.quiet_for + 1e-9 && x.quiet_for >= y.quiet_for - slow;
                if (!all) std::printf("    zone %s differs\n", y.name.c_str());
            }
            return all;
        };
        GIANT_CHECK(same(0.1));
        GIANT_CHECK(run("save_game", {{"slot", "after"}, {"wait", true}}).ok);
        const u64 ran_by_then = triggers.runs();
        // Stopped: forgotten. Loaded: as it was, for the play the load starts.
        GIANT_CHECK(run("play", {{"on", false}}).ok);
        frame();
        GIANT_CHECK(uses.kept().empty() && triggers.kept().empty());
        GIANT_CHECK(load("after") && play.playing());
        settle();
        GIANT_CHECK(same(2.0));
        // The lever stays pulled, the bell still cools, the button is still off: nothing can be used.
        GIANT_CHECK(uses.shown().empty() && !uses.press(scene, commands));
        // The gate and the room do not fire again though he stands in them (no command of theirs ran), the alarm stays off.
        GIANT_CHECK(triggers.zone("gate")->enters == 1 && triggers.zone("room")->enters == 1 && triggers.runs() == ran_by_then);
        GIANT_CHECK(triggers.zone("alarm")->enters == 0 && !triggers.enabled(scene.triggers[1]) && !uses.enabled(scene.uses[2]));
        // The bell's cooldown runs out when its time has passed, not before and not never.
        uses.hide(25.0);
        frame();
        GIANT_CHECK(uses.shown().empty());
        uses.hide(6.0);
        frame();
        GIANT_CHECK(uses.shown() == "bell");
        // He walks out of the room: its exit fires, though he went in before the save. (The gate's too.)
        GIANT_CHECK(run("travel_player", {{"position", {50.0, 3.0, 32.0}}}).ok);
        settle();
        frame();
        GIANT_CHECK(triggers.zone("room")->exits == 1 && triggers.zone("gate")->exits == 1 && triggers.runs() == ran_by_then + 2);
        // The save from before he pulled it: the lever can be pulled, once.
        u64 ran_before = triggers.runs();
        GIANT_CHECK(load("before") && play.playing());
        settle();
        GIANT_CHECK(uses.shown() == "lever" && uses.point("lever") == nullptr);
        GIANT_CHECK(triggers.zone("gate")->fired_once && triggers.zone("gate")->enters == 1 && triggers.runs() == ran_before);
        GIANT_CHECK(uses.press(scene, commands));
        frame();
        GIANT_CHECK(uses.shown() == "bell" && uses.point("lever")->used == 1);
        // A save from before this was kept (written with neither known): loads, as a new game's.
        state.uses = nullptr;
        state.triggers = nullptr;
        GIANT_CHECK(run("save_game", {{"slot", "old"}, {"wait", true}}).ok);
        state.uses = &uses;
        state.triggers = &triggers;
        ran_before = triggers.runs();
        GIANT_CHECK(load("old") && play.playing());
        settle();
        // (All three zones fire: the alarm too, nothing having turned it off.)
        GIANT_CHECK(uses.shown() == "lever" && triggers.zone("gate")->enters == 1 && triggers.runs() == ran_before + 3);
        // He walks into the camp: it saves the game with one of its commands still to run. That save has the camp
        // as not yet fired, so a load of it runs them all (kept as fired, the last would never run again).
        const auto idle = [&] {
            for (int i = 0; i < 2000 && saves.busy(); ++i) {
                frame();
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
        };
        GIANT_CHECK(run("travel_player", {{"position", {50.0, 3.0, 55.0}}}).ok);
        settle();
        idle();
        GIANT_CHECK(triggers.zone("camp")->fired_once && triggers.zone("camp")->enters == 1);
        ran_before = triggers.runs();
        GIANT_CHECK(load("camp") && play.playing());
        settle();
        idle();
        GIANT_CHECK(triggers.zone("camp")->enters == 2 && triggers.runs() == ran_before + 2);
        // The shrine, used: the same. Its save has it as not used, so after a load it can be used again; a save
        // made after its actions are through has it used.
        GIANT_CHECK(uses.shown() == "shrine" && uses.press(scene, commands));
        idle();
        frame();
        GIANT_CHECK(uses.shown() != "shrine" && uses.point("shrine")->used == 1 && uses.runs() >= 2);
        GIANT_CHECK(run("save_game", {{"slot", "prayed"}, {"wait", true}}).ok);
        GIANT_CHECK(load("shrine") && play.playing());
        settle();
        idle();
        GIANT_CHECK(uses.shown() == "shrine" && (uses.point("shrine") == nullptr || uses.point("shrine")->used == 0));
        GIANT_CHECK(load("prayed") && play.playing());
        settle();
        idle();
        GIANT_CHECK(uses.shown() != "shrine" && uses.point("shrine")->fired_once && uses.point("shrine")->used == 1);
        // Saved with nothing playing over a slot that had it all: none is kept, and none comes back.
        GIANT_CHECK(run("play", {{"on", false}}).ok);
        frame();
        GIANT_CHECK(run("save_game", {{"slot", "after"}, {"wait", true}}).ok);
        GIANT_CHECK(load("after"));
        frame();
        GIANT_CHECK(uses.kept().empty() && triggers.kept().empty());
        // A bad section is refused whole, each way it can be bad; the most a scene may hold is taken.
        std::string too_many = "{\"zones\": [], \"uses\": [", just_enough;
        for (usize i = 0; i <= world::k_max_uses; ++i) {
            if (i == world::k_max_uses) just_enough = too_many + "]}";
            too_many += std::string(i > 0 ? "," : "") + "{\"name\": \"n" + std::to_string(i) + "\", \"fired\": true}";
        }
        too_many += "]}";
        const std::string long_name(world::k_max_name_bytes + 1, 'n');
        const std::string bad[] = {
            "{\"uses\": 3}",
            "{\"uses\": [], \"zones\": [], \"more\": 1}",
            "{\"uses\": [{\"fired\": true}]}",
            "{\"uses\": [{\"name\": \"\", \"fired\": true}]}",
            "{\"uses\": [{\"name\": \"" + long_name + "\", \"fired\": true}]}",
            "{\"uses\": [{\"name\": \"a\"}]}",
            "{\"uses\": [{\"name\": \"a\", \"fired\": 1}]}",
            "{\"uses\": [{\"name\": \"a\", \"fired\": true, \"used\": -1}]}",
            "{\"uses\": [{\"name\": \"a\", \"fired\": true, \"used\": 1.5}]}",
            "{\"uses\": [{\"name\": \"a\", \"fired\": true, \"used\": 9007199254740994}]}",
            "{\"uses\": [{\"name\": \"a\", \"fired\": true, \"quiet\": -1}]}",
            "{\"uses\": [{\"name\": \"a\", \"fired\": true, \"quiet\": 1e10}]}",
            "{\"uses\": [{\"name\": \"a\", \"fired\": true, \"enabled\": 1}]}",
            "{\"uses\": [{\"name\": \"a\", \"fired\": true, \"exits\": 1}]}",
            "{\"uses\": [{\"name\": \"a\", \"fired\": true, \"inside\": true}]}",
            "{\"zones\": [{\"name\": \"a\", \"fired\": true, \"used\": 1}]}",
            "{\"zones\": [{\"name\": \"a\", \"fired\": true, \"inside\": 1}]}",
            "{\"zones\": [3]}",
            too_many,
        };
        const auto with_section = [&](const std::string& text) {
            usize written = 0;
            for (const auto& e : std::filesystem::directory_iterator(folder / "saves" / "after" / "sections")) {
                if (e.path().filename().string().rfind("used.", 0) != 0) continue;
                std::ofstream(e.path(), std::ios::binary) << text;
                ++written;
            }
            GIANT_CHECK(written >= 1); // (the slot was saved twice: both of its copies)
            return run("load_game", {{"slot", "after"}, {"wait", true}}).ok;
        };
        for (const std::string& text : bad) {
            const bool refused = !with_section(text);
            if (!refused) std::printf("    taken, and should not be: %.80s\n", text.c_str());
            GIANT_CHECK(refused);
        }
        GIANT_CHECK(with_section(just_enough));
        GIANT_CHECK(with_section("{}"));
        GIANT_CHECK(with_section("{\"uses\": [{\"name\": \"a\", \"fired\": true, \"used\": 9007199254740992, \"quiet\": 1e9, \"enabled\": false}], "
                                 "\"zones\": [{\"name\": \"a\", \"fired\": false, \"enters\": 2, \"exits\": 1, \"inside\": true}]}"));
        frame();
        GIANT_CHECK(uses.kept().empty() && triggers.kept().empty()); // (nothing plays: none of it is taken up)
    }
    std::error_code error;
    std::filesystem::remove_all(folder, error);
}

GIANT_TEST("game saves: a save taken in mid fall, or fallen on under the fall limit, loads into one respawn and no more") {
    const std::filesystem::path folder = fresh_folder();
    {
        PhysicsState physics;
        PlayState play{physics};
        WorldStreaming streaming;
        GameSaves saves;
        CheckpointState checkpoints;
        EditorState state;
        state.physics = &physics;
        state.play = &play;
        state.world = &streaming;
        state.saves = &saves;
        state.checkpoints = &checkpoints;
        ai::CommandRegistry commands;
        register_scene_commands(commands, state);
        register_physics_commands(commands, state);
        register_save_commands(commands, state);
        register_checkpoint_commands(commands, state);
        const auto run = [&](const char* name, const Json& args = Json::object()) { return commands.execute(name, args, {}); };
        world::Scene& scene = state.scene;
        world::Entity floor;
        floor.shape = world::Shape::plane;
        floor.transform.position = {32.0, 0.0, 32.0};
        floor.transform.scale = {60.0f, 1.0f, 60.0f};
        scene.add(floor);
        scene.fall_limit = world::FallLimit{-40.0, 0.0f};
        GIANT_CHECK(streaming.create(folder, scene, state.scene_generation, {}).error.empty());
        int back = 0;
        const auto frame = [&] {
            play.before_step(scene, state.camera, state.scene_generation, 1.0 / 60.0);
            physics.update(scene, scene.take_changes(), 1.0 / 60.0);
            play.after_step(state.camera, 1.0 / 60.0);
            checkpoints.update(state);
            if (respawn_fallen(state)) ++back;
            saves.update(state, 1.0 / 60.0);
        };
        const auto frames = [&](int n) {
            for (int i = 0; i < n; ++i) frame();
        };
        frame();
        state.camera.position = {20.0, 5.0, 32.0};
        GIANT_CHECK(run("play", {{"on", true}}).ok);
        frames(40);
        GIANT_CHECK(run("set_checkpoint", {{"name", "well"}, {"position", {40.0, 3.0, 40.0}}, {"yaw", 75}}).ok);
        // Off the floor, and saved in mid fall, over the limit still.
        GIANT_CHECK(run("travel_player", {{"position", {150.0, 3.0, 32.0}}}).ok);
        for (int i = 0; i < 600 && play.player()->position.y > -15.0; ++i) frame();
        GIANT_CHECK(back == 0 && play.player()->position.y < -15.0 && play.player()->position.y > -40.0);
        GIANT_CHECK(run("save_game", {{"slot", "falling"}, {"wait", true}}).ok);
        frames(300);
        GIANT_CHECK(back == 1 && checkpoints.falls() == 1 && std::fabs(play.player()->position.x - 40.0) < 0.05 && play.player()->on_ground);
        // Loaded: falling again, put back once, at the save's checkpoint; the falls counted are this load's.
        back = 0;
        GIANT_CHECK(run("load_game", {{"slot", "falling"}, {"wait", true}}).ok && play.playing());
        frame();
        GIANT_CHECK(checkpoints.falls() == 0);
        frames(400);
        GIANT_CHECK(back == 1 && checkpoints.falls() == 1 && std::fabs(play.player()->position.x - 40.0) < 0.05 && play.player()->on_ground);
        // A checkpoint in a pit under the limit: put there once and falling on; saved so and loaded, once
        // again and no more.
        GIANT_CHECK(run("set_checkpoint", {{"name", "pit"}, {"position", {150.0, -60.0, 32.0}}}).ok);
        GIANT_CHECK(run("travel_player", {{"position", {150.0, 3.0, 32.0}}}).ok);
        back = 0;
        frames(400);
        GIANT_CHECK(back == 1 && play.player()->position.y < -60.0);
        GIANT_CHECK(run("save_game", {{"slot", "pit"}, {"wait", true}}).ok);
        frames(120);
        GIANT_CHECK(back == 1);
        back = 0;
        GIANT_CHECK(run("load_game", {{"slot", "pit"}, {"wait", true}}).ok && play.playing());
        frames(400);
        GIANT_CHECK(back == 1 && checkpoints.falls() == 1 && play.player()->position.y < -60.0);
        // In mid fall under the limit with no checkpoint and no start: nowhere to go back to (where it began
        // is not taken down there), so nothing is counted and it is not held in a loop.
        GIANT_CHECK(run("set_checkpoint", {{"clear", true}}).ok);
        GIANT_CHECK(run("save_game", {{"slot", "lost"}, {"wait", true}}).ok);
        back = 0;
        GIANT_CHECK(run("load_game", {{"slot", "lost"}, {"wait", true}}).ok && play.playing());
        const double from = play.player()->position.y;
        frames(200);
        GIANT_CHECK(back == 0 && checkpoints.falls() == 0 && play.player()->position.y < from - 20.0);
        // ... and a start given then takes it.
        scene.player_start = world::PlayerStart{{20.0, 3.0, 32.0}, 0.0f};
        frames(120);
        GIANT_CHECK(back == 1 && std::fabs(play.player()->position.x - 20.0) < 0.05 && play.player()->on_ground);
    }
    std::error_code gone;
    std::filesystem::remove_all(folder, gone);
}

GIANT_TEST("game saves: the checkpoint reached and the respawns counted come back; a save from before any has none") {
    const std::filesystem::path folder = fresh_folder();
    {
        PhysicsState physics;
        PlayState play{physics};
        WorldStreaming streaming;
        GameSaves saves;
        CheckpointState checkpoints;
        EditorState state;
        state.physics = &physics;
        state.play = &play;
        state.world = &streaming;
        state.saves = &saves;
        state.checkpoints = &checkpoints;
        ai::CommandRegistry commands;
        register_scene_commands(commands, state);
        register_physics_commands(commands, state);
        register_save_commands(commands, state);
        register_checkpoint_commands(commands, state);
        const auto run = [&](const char* name, const Json& args = Json::object()) {
            return commands.execute(name, args, {});
        };
        world::Scene& scene = state.scene;
        world::Entity floor;
        floor.shape = world::Shape::plane;
        floor.transform.position = {32.0, 0.0, 32.0};
        floor.transform.scale = {60.0f, 1.0f, 60.0f};
        scene.add(floor);
        GIANT_CHECK(streaming.create(folder, scene, state.scene_generation, {}).error.empty());
        const auto frame = [&] {
            play.before_step(scene, state.camera, state.scene_generation, 1.0 / 60.0);
            physics.update(scene, scene.take_changes(), 1.0 / 60.0);
            play.after_step(state.camera, 1.0 / 60.0);
            checkpoints.update(state);
            saves.update(state, 1.0 / 60.0);
        };
        const auto settle = [&] {
            for (int i = 0; i < 30 && play.waiting_for_ground(); ++i) frame();
            frame();
        };
        frame();
        state.camera.position = {20.0, 5.0, 32.0};
        GIANT_CHECK(run("play", {{"on", true}}).ok);
        settle();
        // Saved before any checkpoint: a load of it has none.
        GIANT_CHECK(run("save_game", {{"slot", "early"}, {"wait", true}}).ok);
        ai::CommandResult r = run("set_checkpoint", {{"name", "well"}, {"position", {40.0, 3.0, 40.0}}, {"yaw", 75}});
        GIANT_CHECK(r.ok && r.value["changed"] == true);
        GIANT_CHECK(run("respawn", {{"fade", 0}}).ok && run("respawn", {{"fade", 0}}).ok);
        settle();
        GIANT_CHECK(run("save_game", {{"slot", "late"}, {"wait", true}}).ok);
        // Stopped: forgotten. Loaded: there again, for the play the load starts.
        GIANT_CHECK(run("play", {{"on", false}}).ok);
        frame();
        GIANT_CHECK(!checkpoints.reached());
        r = run("load_game", {{"slot", "late"}, {"wait", true}});
        GIANT_CHECK(r.ok && play.playing());
        settle();
        r = run("get_checkpoint");
        GIANT_CHECK(r.ok && r.value["checkpoint"]["name"] == "well" && r.value["checkpoint"]["yaw"] == 75.0 && r.value["respawns"] == 2);
        GIANT_CHECK_NEAR(r.value["checkpoint"]["position"][0].get<double>(), 40.0, 1e-6);
        // A respawn after the load goes there.
        GIANT_CHECK(run("travel_player", {{"position", {10.0, 3.0, 10.0}}}).ok);
        r = run("respawn", {{"fade", 0}});
        GIANT_CHECK(r.ok && r.value["from"] == "checkpoint" && r.value["respawns"] == 3);
        settle();
        GIANT_CHECK(std::fabs(play.player()->position.x - 40.0) < 0.05 && std::fabs(play.player()->position.z - 40.0) < 0.05);
        // The earlier save over it: none again.
        r = run("load_game", {{"slot", "early"}, {"wait", true}});
        GIANT_CHECK(r.ok && play.playing());
        settle();
        r = run("get_checkpoint");
        GIANT_CHECK(r.ok && r.value["checkpoint"].is_null() && r.value["respawns"] == 0 && r.value["from"] == "began");
        // Loaded while playing on with another checkpoint: the save's, not the one the play before it had.
        GIANT_CHECK(run("set_checkpoint", {{"name", "other"}, {"position", {12.0, 3.0, 12.0}}}).ok);
        r = run("load_game", {{"slot", "late"}, {"wait", true}});
        GIANT_CHECK(r.ok && play.playing());
        settle();
        r = run("get_checkpoint");
        GIANT_CHECK(r.ok && r.value["checkpoint"]["name"] == "well" && r.value["respawns"] == 2);
        // ... and it ends with that play: stopped, then played again, none.
        GIANT_CHECK(run("play", {{"on", false}}).ok);
        frame();
        GIANT_CHECK(run("play", {{"on", true}}).ok);
        settle();
        GIANT_CHECK(!checkpoints.reached() && checkpoints.respawns() == 0);
        // The slot saved over while not playing keeps nothing of the checkpoint it held.
        GIANT_CHECK(run("play", {{"on", false}}).ok);
        frame();
        GIANT_CHECK(run("save_game", {{"slot", "late"}, {"wait", true}}).ok);
        r = run("load_game", {{"slot", "late"}, {"wait", true}});
        GIANT_CHECK(r.ok && !play.playing());
        frame();
        GIANT_CHECK(run("play", {{"on", true}}).ok);
        settle();
        GIANT_CHECK(!checkpoints.reached() && checkpoints.respawns() == 0);
        // A bad checkpoint section is refused whole.
        GIANT_CHECK(run("play", {{"on", false}}).ok);
        for (const auto& e : std::filesystem::directory_iterator(folder / "saves" / "late" / "sections")) {
            if (e.path().filename().string().rfind("checkpoint.", 0) == 0)
                std::ofstream(e.path(), std::ios::binary) << "{\"reached\": {\"name\": \"x\", \"position\": [0, 0, 0], \"yaw\": 900}, \"respawns\": 0}";
        }
        GIANT_CHECK(!run("load_game", {{"slot", "late"}, {"wait", true}}).ok);
    }
    std::error_code error;
    std::filesystem::remove_all(folder, error);
}

GIANT_TEST("game saves: walkers walk on from where the save had them; one arrived stays; one moved since is skipped") {
    const std::filesystem::path folder = fresh_folder();
    {
        PhysicsState physics;
        NavState nav{nullptr, nullptr, nullptr};
        WalkerState walkers{physics, nav};
        WorldStreaming streaming;
        GameSaves saves;
        EditorState state;
        state.physics = &physics;
        state.nav = &nav;
        state.walkers = &walkers;
        state.world = &streaming;
        state.saves = &saves;
        ai::CommandRegistry commands;
        register_scene_commands(commands, state);
        register_physics_commands(commands, state);
        register_nav_commands(commands, state);
        register_walker_commands(commands, state);
        register_save_commands(commands, state);
        connect_walkers(state);
        const auto run = [&](const char* name, const Json& args = Json::object()) {
            return commands.execute(name, args, {});
        };
        world::Scene& scene = state.scene;
        world::Entity floor;
        floor.shape = world::Shape::plane;
        floor.transform.position = {32.0, 0.0, 32.0};
        floor.transform.scale = {40.0f, 1.0f, 40.0f};
        scene.add(floor);
        const auto person = [&](double x, double z) {
            world::Entity e;
            e.shape = world::Shape::cube;
            e.body = world::BodyKind::none;
            e.transform.position = {x, 0.9, z};
            e.transform.scale = {0.5f, 1.8f, 0.5f};
            return scene.add(e);
        };
        const world::EntityId a = person(16.0, 30.0); // walks far
        const world::EntityId b = person(16.0, 36.0); // arrives near
        const world::EntityId c = person(16.0, 40.0); // moved in the world after the save
        const world::EntityId u = person(16.0, 48.0); // stands under a floor no way leads up to
        world::Entity deck;
        deck.shape = world::Shape::cube;
        deck.body = world::BodyKind::fixed;
        deck.transform.position = {18.0, 2.9, 48.0};
        deck.transform.scale = {5.0f, 0.2f, 3.0f};
        scene.add(deck);
        GIANT_CHECK(streaming.create(folder, scene, state.scene_generation, {}).error.empty());
        // One standing for a person (people_state.h) walks its trip: its walker is not the save's.
        world::Entity standing;
        standing.shape = world::Shape::cube;
        standing.body = world::BodyKind::none;
        standing.person = 7;
        standing.transform.position = {16.0, 0.9, 44.0};
        standing.transform.scale = {0.5f, 1.8f, 0.5f};
        const world::EntityId d = scene.add(standing);
        const auto frame = [&] { // as the editor's frame has them
            walkers.before_step(scene, 1.0 / 60.0);
            physics.update(scene, scene.take_changes(), 1.0 / 60.0);
            walkers.after_step();
            nav.update(scene);
            saves.update(state, 1.0 / 60.0);
        };
        const auto feet = [&](world::EntityId id) { return *walkers.feet_of(scene, id); };
        frame();
        GIANT_CHECK(run("simulate", {{"on", true}}).ok);
        GIANT_CHECK(run("walk_to", {{"id", a}, {"to", {48.0, 0.0, 30.0}}}).ok);
        GIANT_CHECK(run("walk_to", {{"id", b}, {"to", {18.0, 0.0, 36.0}}}).ok);
        GIANT_CHECK(run("walk_to", {{"id", c}, {"to", {30.0, 0.0, 40.0}}}).ok);
        GIANT_CHECK(run("walk_to", {{"id", u}, {"to", {18.0, 3.0, 48.0}}}).ok);
        GIANT_CHECK(run("walk_to", {{"id", d}, {"to", {30.0, 0.0, 44.0}}}).ok);
        for (int i = 0; i < 180; ++i) frame(); // 3 s: a about 4 m on, b there
        GIANT_CHECK(walkers.find(b)->phase == WalkerState::Phase::arrived);
        GIANT_CHECK(walkers.find(a)->phase == WalkerState::Phase::walking);
        const double short_of = walkers.find(u)->short_of;
        GIANT_CHECK(short_of > 2.5 && walkers.find(u)->phase == WalkerState::Phase::failed);
        const DVec3 a_at = feet(a), b_at = feet(b);
        GIANT_CHECK(a_at.x > 18.0 && a_at.x < 40.0);
        ai::CommandResult r = run("save_game", {{"slot", "walk"}, {"wait", true}});
        GIANT_CHECK(walkers.size() == 5 && r.ok && r.value["walkers"] == 4); // (not the person's)
        // Stopped (all let go), c moved in the world, then loaded.
        GIANT_CHECK(run("simulate", {{"on", false}}).ok);
        frame();
        GIANT_CHECK(walkers.size() == 0);
        scene.modify(c)->transform.position.z = 41.0;
        r = run("load_game", {{"slot", "walk"}, {"wait", true}});
        GIANT_CHECK(r.ok && physics.simulating());
        // Not at once: each waits a frame after its entity is in (the physics to see its cell).
        GIANT_CHECK(saves.walkers_waiting() == 4 && walkers.size() == 0);
        for (int i = 0; i < 4 && saves.walkers_waiting() > 0; ++i) frame();
        GIANT_CHECK(saves.walkers_waiting() == 0);
        GIANT_CHECK(walkers.find(u) != nullptr && walkers.find(u)->phase == WalkerState::Phase::failed && walkers.find(u)->short_of == short_of);
        GIANT_CHECK(saves.status().walkers_applied == 3 && saves.status().walkers_skipped == 1);
        GIANT_CHECK(walkers.find(c) == nullptr);
        // b stands where it got to, arrived; a walks on from where it was, not from where the scene has it.
        GIANT_CHECK(walkers.find(b) != nullptr && walkers.find(b)->phase == WalkerState::Phase::arrived);
        const DVec3 a_now = feet(a), b_now = feet(b);
        GIANT_CHECK(std::fabs(a_now.x - a_at.x) < 0.3 && std::fabs(a_now.z - a_at.z) < 0.3);
        GIANT_CHECK(std::fabs(b_now.x - b_at.x) < 0.1 && std::fabs(b_now.z - b_at.z) < 0.1);
        for (int i = 0; i < 2400 && walkers.find(a)->phase != WalkerState::Phase::arrived; ++i) frame();
        GIANT_CHECK(walkers.find(a)->phase == WalkerState::Phase::arrived);
        GIANT_CHECK(std::hypot(feet(a).x - 48.0, feet(a).z - 30.0) < 0.8);
        // A bad walkers section is refused whole.
        GIANT_CHECK(run("simulate", {{"on", false}}).ok);
        for (const auto& e : std::filesystem::directory_iterator(folder / "saves" / "walk" / "sections")) {
            if (e.path().filename().string().rfind("walkers.", 0) == 0)
                std::ofstream(e.path(), std::ios::binary) << "{\"walkers\": [{\"entity\": 1}]}";
        }
        GIANT_CHECK(!run("load_game", {{"slot", "walk"}, {"wait", true}}).ok);
    }
    std::error_code error;
    std::filesystem::remove_all(folder, error);
}

GIANT_TEST("game saves: who is wet is as wet when loaded; a save without it is dry, a bad one refused") {
    const std::filesystem::path folder = fresh_folder();
    {
        PhysicsState physics;
        WorldStreaming streaming;
        GameSaves saves;
        WetCharacters wet;
        EditorState state;
        state.physics = &physics;
        state.world = &streaming;
        state.saves = &saves;
        state.wet_characters = &wet;
        ai::CommandRegistry commands;
        register_scene_commands(commands, state);
        register_physics_commands(commands, state);
        register_save_commands(commands, state);
        const auto run = [&](const char* name, const Json& args = Json::object()) { return commands.execute(name, args, {}); };
        world::Entity e;
        e.transform.position = {20.0, 1.0, 64.0};
        const world::EntityId a = state.scene.add(e);
        GIANT_CHECK(streaming.create(folder, state.scene, state.scene_generation, {}).error.empty());
        const auto frame = [&] {
            physics.update(state.scene, state.scene.take_changes(), 1.0 / 60.0);
            saves.update(state, 1.0 / 60.0);
        };
        frame();
        GIANT_CHECK(run("simulate", {{"on", true}}).ok);
        frame();
        GIANT_CHECK(run("save_game", {{"slot", "dry"}, {"wait", true}}).ok);
        WetCharacters::Wet w;
        w.line = 1.05f;
        w.since = 20.0f;
        w.rain = 0.5f;
        w.rain_since = 3.0f;
        w.snow = 0.25f;
        w.frost = 0.125f;
        wet.set(a, w);
        GIANT_CHECK(run("save_game", {{"slot", "wet"}, {"wait", true}}).ok);
        wet.clear();
        GIANT_CHECK(run("load_game", {{"slot", "wet"}, {"wait", true}}).ok);
        GIANT_CHECK(wet.find(a) != nullptr && *wet.find(a) == w);
        // What is wet in the game left does not stay in the one loaded.
        GIANT_CHECK(run("load_game", {{"slot", "dry"}, {"wait", true}}).ok && wet.find(a) == nullptr);
        usize spoiled = 0;
        for (const auto& f : std::filesystem::directory_iterator(folder / "saves" / "wet" / "sections")) {
            if (f.path().filename().string().rfind("wet.", 0) != 0) continue;
            std::ofstream(f.path(), std::ios::binary) << "{\"wet\": [{\"entity\": 1, \"line\": -5}]}";
            ++spoiled;
        }
        GIANT_CHECK(spoiled == 1 && !run("load_game", {{"slot", "wet"}, {"wait", true}}).ok);
    }
    std::error_code error;
    std::filesystem::remove_all(folder, error);
}

GIANT_TEST("game saves: a giant striding walks on at its size from where the save had it") {
    const std::filesystem::path folder = fresh_folder();
    {
        PhysicsState physics;
        NavState nav{nullptr, nullptr, nullptr};
        WalkerState walkers{physics, nav};
        GrowthState growth;
        WorldStreaming streaming;
        GameSaves saves;
        EditorState state;
        state.physics = &physics;
        state.nav = &nav;
        state.walkers = &walkers;
        state.growth = &growth;
        state.world = &streaming;
        state.saves = &saves;
        walkers.size_of = [&growth](world::EntityId id) { return growth.size(id); };
        ai::CommandRegistry commands;
        register_scene_commands(commands, state);
        register_physics_commands(commands, state);
        register_nav_commands(commands, state);
        register_walker_commands(commands, state);
        register_growth_commands(commands, state);
        register_save_commands(commands, state);
        connect_walkers(state);
        connect_growth(state);
        const auto run = [&](const char* name, const Json& args = Json::object()) {
            return commands.execute(name, args, {});
        };
        world::Scene& scene = state.scene;
        world::Entity floor;
        floor.shape = world::Shape::plane;
        floor.transform.position = {64.0, 0.0, 64.0};
        floor.transform.scale = {120.0f, 1.0f, 120.0f};
        scene.add(floor);
        world::Entity e;
        e.shape = world::Shape::cube;
        e.body = world::BodyKind::none;
        e.transform.position = {20.0, 0.9 * 16.0, 64.0}; // (its middle, standing on the floor at 16 times its size)
        e.transform.scale = {0.5f, 1.8f, 0.5f};
        const world::EntityId a = scene.add(e);
        GIANT_CHECK(streaming.create(folder, scene, state.scene_generation, {}).error.empty());
        const auto frame = [&] { // as the editor's frame has them
            walkers.before_step(scene, 1.0 / 60.0);
            physics.update(scene, scene.take_changes(), 1.0 / 60.0);
            walkers.after_step();
            growth.update(scene, physics.simulating(), physics.runs(), 1.0 / 60.0);
            nav.update(scene);
            saves.update(state, 1.0 / 60.0);
        };
        frame();
        GIANT_CHECK(run("simulate", {{"on", true}}).ok);
        GIANT_CHECK(run("grow", {{"id", a}, {"size", 16.0}, {"seconds", 0.0}}).ok);
        GIANT_CHECK(run("walk_to", {{"id", a}, {"to", {100.0, 0.0, 64.0}}}).ok);
        for (int i = 0; i < 180; ++i) frame(); // 3 s at 5.6 m/s
        const WalkerState::Walker* w = walkers.find(a);
        GIANT_CHECK(w != nullptr && w->striding && w->phase == WalkerState::Phase::walking);
        const DVec3 at = *walkers.feet_of(scene, a);
        GIANT_CHECK(at.x > 30.0 && at.x < 40.0);
        ai::CommandResult r = run("save_game", {{"slot", "giant"}, {"wait", true}});
        GIANT_CHECK(r.ok && r.value["walkers"] == 1 && r.value["grown"] == 1);
        GIANT_CHECK(run("simulate", {{"on", false}}).ok);
        frame();
        GIANT_CHECK(walkers.size() == 0 && growth.size(a) == 1.0f);
        r = run("load_game", {{"slot", "giant"}, {"wait", true}});
        GIANT_CHECK(r.ok && physics.simulating() && growth.size(a) == 16.0f);
        for (int i = 0; i < 4 && saves.walkers_waiting() > 0; ++i) frame();
        GIANT_CHECK(saves.walkers_waiting() == 0 && saves.status().walkers_applied == 1);
        w = walkers.find(a);
        GIANT_CHECK(w != nullptr && w->striding && w->size == 16.0f && physics.world().characters() == 0);
        if (w != nullptr) {
            const DVec3 now = *walkers.feet_of(scene, a);
            GIANT_CHECK(std::fabs(now.x - at.x) < 0.6 && std::fabs(now.z - at.z) < 0.01);
            for (int i = 0; i < 2400 && walkers.find(a)->phase != WalkerState::Phase::arrived; ++i) frame();
            GIANT_CHECK(walkers.find(a)->phase == WalkerState::Phase::arrived);
            GIANT_CHECK(std::fabs(walkers.feet_of(scene, a)->x - 100.0) < 5.0);
        }
    }
    std::error_code error;
    std::filesystem::remove_all(folder, error);
}

GIANT_TEST("game saves: what had grown is the size it was, part way through its spurt, and grows on") {
    const std::filesystem::path folder = fresh_folder();
    {
        PhysicsState physics;
        GrowthState growth;
        WorldStreaming streaming;
        GameSaves saves;
        EditorState state;
        state.physics = &physics;
        state.growth = &growth;
        state.world = &streaming;
        state.saves = &saves;
        ai::CommandRegistry commands;
        register_scene_commands(commands, state);
        register_physics_commands(commands, state);
        register_growth_commands(commands, state);
        register_save_commands(commands, state);
        connect_growth(state);
        const auto run = [&](const char* name, const Json& args = Json::object()) {
            return commands.execute(name, args, {});
        };
        world::Scene& scene = state.scene;
        const auto person = [&](double x, double z) {
            world::Entity e;
            e.shape = world::Shape::cube;
            e.body = world::BodyKind::none;
            e.transform.position = {x, 0.9, z};
            e.transform.scale = {0.5f, 1.8f, 0.5f};
            return scene.add(e);
        };
        const world::EntityId a = person(16.0, 30.0); // part way through a spurt
        const world::EntityId b = person(16.0, 36.0); // grown and done
        const world::EntityId c = person(16.0, 40.0); // never grown
        GIANT_CHECK(streaming.create(folder, scene, state.scene_generation, {}).error.empty());
        const GrowthState::SeenFrom seen_from = [](const world::Entity& e) { return std::optional<float>(1000.0f * e.transform.scale.y); };
        const auto frame = [&] { // as the editor's frame has them
            physics.update(scene, scene.take_changes(), 1.0 / 60.0);
            growth.update(scene, physics.simulating(), physics.runs(), 1.0 / 60.0);
            (void)growth.seen_more(scene, seen_from, 1024.0f, 65536.0f); // (as main tells the streaming)
            saves.update(state, 1.0 / 60.0);
        };
        frame();
        GIANT_CHECK(run("simulate", {{"on", true}}).ok);
        GIANT_CHECK(run("grow", {{"id", a}, {"size", 16.0}, {"seconds", 4.0}, {"linear", true}}).ok);
        GIANT_CHECK(run("grow", {{"id", b}, {"size", 3.0}, {"seconds", 0.0}}).ok);
        for (int i = 0; i < 120; ++i) frame(); // 2 s: half way, 4 times
        const float a_size = growth.size(a);
        GIANT_CHECK(a_size > 3.9f && a_size < 4.1f && growth.size(b) == 3.0f);
        ai::CommandResult r = run("save_game", {{"slot", "grown"}, {"wait", true}});
        GIANT_CHECK(r.ok && r.value["grown"] == 2);
        // Stopped (everything its own size again), then loaded.
        GIANT_CHECK(run("simulate", {{"on", false}}).ok);
        frame();
        GIANT_CHECK(growth.growing().empty());
        r = run("load_game", {{"slot", "grown"}, {"wait", true}});
        GIANT_CHECK(r.ok && physics.simulating() && saves.status().grown == 2);
        GIANT_CHECK(growth.size(a) == a_size && growth.size(b) == 3.0f && growth.size(c) == 1.0f);
        // With where each is kept and from how far it was seen (1800 m at its own size, 4 and 3 times that).
        GIANT_CHECK(growth.seen_of(a) != nullptr && growth.seen_of(a)->cell == world::cell_of(scene.find(a)->transform.position) &&
                    growth.seen_of(a)->metres >= 7200.0f && growth.seen_of(a)->metres < 7200.0f + 300.0f);
        GIANT_CHECK(growth.seen_of(b) != nullptr && growth.seen_of(b)->metres == 5632.0f && growth.seen_of(c) == nullptr);
        GIANT_CHECK(growth.find(a) != nullptr && growth.find(a)->growing() && !growth.find(b)->growing());
        for (int i = 0; i < 150; ++i) frame(); // the rest of its spurt
        GIANT_CHECK(growth.size(a) == 16.0f && !growth.find(a)->growing());
        // Loaded over a game in which others had grown: only the save's.
        GIANT_CHECK(run("grow", {{"id", c}, {"size", 2.0}, {"seconds", 0.0}}).ok);
        r = run("load_game", {{"slot", "grown"}, {"wait", true}});
        GIANT_CHECK(r.ok && growth.size(c) == 1.0f && growth.size(a) == a_size);
        // Saved while not simulating: nothing grown is kept.
        GIANT_CHECK(run("simulate", {{"on", false}}).ok);
        frame();
        r = run("save_game", {{"slot", "still"}, {"wait", true}});
        GIANT_CHECK(r.ok && r.value["grown"] == 0);
        // A bad growth section is refused whole.
        for (const auto& e : std::filesystem::directory_iterator(folder / "saves" / "grown" / "sections")) {
            if (e.path().filename().string().rfind("growth.", 0) == 0)
                std::ofstream(e.path(), std::ios::binary) << "{\"growing\": [{\"entity\": 1, \"size\": 1e9}]}";
        }
        GIANT_CHECK(!run("load_game", {{"slot", "grown"}, {"wait", true}}).ok);
        // (A cell without how far, and a cell that is no cell.)
        for (const char* bad : {"{\"growing\": [{\"entity\": 1, \"size\": 2, \"from\": 1, \"to\": 2, \"seconds\": 0, \"elapsed\": 0, \"cell\": [1, 2]}]}",
                                "{\"growing\": [{\"entity\": 1, \"size\": 2, \"from\": 1, \"to\": 2, \"seconds\": 0, \"elapsed\": 0, \"cell\": [1.5, 2], \"seen\": 2048}]}",
                                "{\"growing\": [{\"entity\": 1, \"size\": 2, \"from\": 1, \"to\": 2, \"seconds\": 0, \"elapsed\": 0, \"cell\": [1, 18446744073709551615], \"seen\": 2048}]}"}) {
            for (const auto& e : std::filesystem::directory_iterator(folder / "saves" / "grown" / "sections")) {
                if (e.path().filename().string().rfind("growth.", 0) == 0) std::ofstream(e.path(), std::ios::binary) << bad;
            }
            GIANT_CHECK(!run("load_game", {{"slot", "grown"}, {"wait", true}}).ok);
        }
    }
    std::error_code error;
    std::filesystem::remove_all(folder, error);
}

GIANT_TEST("game saves: who followed whom follows again after loading") {
    const std::filesystem::path folder = fresh_folder();
    {
        PhysicsState physics;
        FollowerState followers;
        WorldStreaming streaming;
        GameSaves saves;
        EditorState state;
        state.physics = &physics;
        state.followers = &followers;
        state.world = &streaming;
        state.saves = &saves;
        ai::CommandRegistry commands;
        register_scene_commands(commands, state);
        register_physics_commands(commands, state);
        register_save_commands(commands, state);
        const auto run = [&](const char* name, const Json& args = Json::object()) {
            return commands.execute(name, args, {});
        };
        world::Scene& scene = state.scene;
        const auto person = [&](double x, double z) {
            world::Entity e;
            e.shape = world::Shape::cube;
            e.body = world::BodyKind::none;
            e.transform.position = {x, 0.9, z};
            e.transform.scale = {0.5f, 1.8f, 0.5f};
            return scene.add(e);
        };
        const world::EntityId a = person(16.0, 30.0);
        const world::EntityId b = person(16.0, 36.0);
        const world::EntityId c = person(16.0, 40.0);
        GIANT_CHECK(streaming.create(folder, scene, state.scene_generation, {}).error.empty());
        const auto frame = [&] {
            physics.update(scene, scene.take_changes(), 1.0 / 60.0);
            saves.update(state, 1.0 / 60.0);
        };
        frame();
        GIANT_CHECK(run("simulate", {{"on", true}}).ok);
        FollowerState::Settings how;
        how.distance = 2.5f;
        how.speed = 2.0f;
        how.run_speed = 6.0f;
        how.run_from = 4.0f;
        how.back_off = false;
        GIANT_CHECK(followers.follow(scene, physics, a, 0, how).empty() && followers.follow(scene, physics, b, a, {}).empty());
        ai::CommandResult r = run("save_game", {{"slot", "led"}, {"wait", true}});
        GIANT_CHECK(r.ok && r.value["followers"] == 2);
        // Stopped (all let go), then loaded: the same two, as they were told.
        GIANT_CHECK(run("simulate", {{"on", false}}).ok);
        frame();
        followers.current(scene, physics);
        GIANT_CHECK(followers.followers().empty());
        r = run("load_game", {{"slot", "led"}, {"wait", true}});
        GIANT_CHECK(r.ok && physics.simulating() && saves.status().followers == 2 && followers.followers().size() == 2);
        const FollowerState::Follower* fa = followers.find(a);
        const FollowerState::Follower* fb = followers.find(b);
        GIANT_CHECK(fa != nullptr && fa->leader == 0 && fa->settings.distance == 2.5f && fa->settings.speed == 2.0f &&
                    fa->settings.run_speed == 6.0f && fa->settings.run_from == 4.0f && !fa->settings.back_off);
        GIANT_CHECK(fb != nullptr && fb->leader == a && fb->settings.distance == 1.0f);
        // Loaded over a game in which another followed: only the save's.
        GIANT_CHECK(followers.follow(scene, physics, c, 0, {}).empty());
        r = run("load_game", {{"slot", "led"}, {"wait", true}});
        GIANT_CHECK(r.ok && followers.followers().size() == 2 && followers.find(c) == nullptr);
        // Saved while not simulating: none kept.
        GIANT_CHECK(run("simulate", {{"on", false}}).ok);
        frame();
        r = run("save_game", {{"slot", "still"}, {"wait", true}});
        GIANT_CHECK(r.ok && r.value["followers"] == 0);
        // Bad sections are refused whole: a speed out of range, one following itself, one twice.
        for (const char* bad : {"{\"followers\": [{\"entity\": 1, \"leader\": 0, \"distance\": 1, \"speed\": 500, \"run_speed\": 4, \"run_from\": 3}]}",
                                "{\"followers\": [{\"entity\": 1, \"leader\": 1, \"distance\": 1, \"speed\": 1, \"run_speed\": 4, \"run_from\": 3}]}",
                                "{\"followers\": [{\"entity\": 1, \"leader\": 0, \"distance\": 1, \"speed\": 1, \"run_speed\": 4, \"run_from\": 3}, "
                                "{\"entity\": 1, \"leader\": 2, \"distance\": 1, \"speed\": 1, \"run_speed\": 4, \"run_from\": 3}]}",
                                "{\"followers\": [{\"entity\": 1, \"leader\": 0}]}"}) {
            for (const auto& e : std::filesystem::directory_iterator(folder / "saves" / "led" / "sections")) {
                if (e.path().filename().string().rfind("followers.", 0) == 0) std::ofstream(e.path(), std::ios::binary) << bad;
            }
            GIANT_CHECK(!run("load_game", {{"slot", "led"}, {"wait", true}}).ok);
        }
    }
    std::error_code error;
    std::filesystem::remove_all(folder, error);
}

GIANT_TEST("game saves: a hand offered, and one holding the player, reach and hold again after loading") {
    const std::filesystem::path folder = fresh_folder();
    {
        const std::filesystem::path dir = std::filesystem::temp_directory_path() / "giant_save_hand_tests";
        std::filesystem::create_directories(dir);
        const std::string file = (dir / "reacher.glb").generic_string();
        {
            const std::vector<u8> bytes = geometry::testing::skinned_reacher();
            std::ofstream(file, std::ios::binary).write(reinterpret_cast<const char*>(bytes.data()),
                                                        static_cast<std::streamsize>(bytes.size()));
        }
        PhysicsState physics;
        PlayState play{physics};
        MeshLibrary meshes{nullptr};
        AnimationState animation{nullptr};
        GrowthState growth;
        HandState hands;
        RideState ride_state;
        WorldStreaming streaming;
        GameSaves saves;
        EditorState state;
        state.physics = &physics;
        state.play = &play;
        state.meshes = &meshes;
        state.animation = &animation;
        state.growth = &growth;
        state.hands = &hands;
        state.rides = &ride_state;
        state.world = &streaming;
        state.saves = &saves;
        ai::CommandRegistry commands;
        register_scene_commands(commands, state);
        register_physics_commands(commands, state);
        register_animation_commands(commands, state);
        register_hand_commands(commands, state);
        register_ride_commands(commands, state);
        register_save_commands(commands, state);
        const auto run = [&](const char* name, const Json& args = Json::object()) {
            return commands.execute(name, args, {});
        };
        world::Scene& scene = state.scene;
        world::Entity floor;
        floor.shape = world::Shape::plane;
        floor.transform.position = {32.0, 0.0, 32.0};
        floor.transform.scale = {64.0f, 1.0f, 64.0f};
        scene.add(floor);
        const auto giant = [&](double x, double z) {
            const ai::CommandResult made = run("create_entity", {{"shape", "mesh"}, {"mesh", file}, {"position", {x, 0.0, z}}});
            GIANT_CHECK(made.ok);
            const world::EntityId id = made.ok ? made.value["id"].get<world::EntityId>() : 0;
            GIANT_CHECK(run("set_animation", {{"id", id}, {"clip", "idle"}}).ok);
            return id;
        };
        const world::EntityId a = giant(20.0, 16.0);
        const world::EntityId b = giant(44.0, 16.0);
        GIANT_CHECK(streaming.create(folder, scene, state.scene_generation, {}).error.empty());
        const auto frame = [&] {
            const double dt = 1.0 / 60.0;
            const world::SceneChanges changes = scene.take_changes();
            const bool playing = play.before_step(scene, state.camera, state.scene_generation, dt);
            physics.update(scene, changes, dt);
            if (playing) play.after_step(state.camera, dt);
            growth.place(scene, {&physics.poses()}, nullptr);
            const HandState::Around around{scene, physics, animation, meshes, &growth, nullptr, &play};
            hands.update(around, dt);
            animation.update(scene, meshes, changes, dt);
            hands.follow(around, dt);
            ride_state.update({around, hands, nullptr}, dt);
            growth.update(scene, physics.simulating(), physics.runs(), dt);
            saves.update(state, dt);
        };
        const auto frames = [&](int count) {
            for (int i = 0; i < count; ++i) frame();
        };
        frame();
        GIANT_CHECK(run("simulate", {{"on", true}}).ok);
        growth.follow(scene, true, physics.runs());
        GIANT_CHECK(growth.grow(scene, a, 20.0f, 0.0).empty() && growth.grow(scene, b, 20.0f, 0.0).empty());
        state.camera.position = {16.0, 1.7, 28.0};
        GIANT_CHECK(run("play", {{"on", true}}).ok);
        for (int i = 0; i < 120 && play.waiting_for_ground(); ++i) frame();
        frames(30);
        // One holds the player before its chest; the other's hand lies offered.
        GIANT_CHECK(run("offer_hand", {{"id", a}, {"seconds", 0.3}}).ok && run("pick_up", {{"id", a}}).ok);
        GIANT_CHECK(run("offer_hand", {{"id", b}, {"to", {40.0, 0.0, 27.0}}, {"hand", "right"}, {"seconds", 0.3}}).ok);
        frames(120);
        GIANT_CHECK(hands.find(a) != nullptr && hands.find(a)->stage == HandState::Stage::holding && hands.find(a)->carrying);
        GIANT_CHECK(hands.find(b) != nullptr && hands.find(b)->stage == HandState::Stage::offered);
        const DVec3 rode = play.player()->position;
        GIANT_CHECK(rode.y > 20.0);
        ai::CommandResult r = run("save_game", {{"slot", "held"}, {"wait", true}});
        GIANT_CHECK(r.ok && r.value["hands"] == 2);
        // Stopped: every hand let go. Loaded: both again, the player on the first one's palm where they rode.
        GIANT_CHECK(run("play", {{"on", false}}).ok && run("simulate", {{"on", false}}).ok);
        frame();
        GIANT_CHECK(hands.hands().empty() && !animation.reaches(a));
        r = run("load_game", {{"slot", "held"}, {"wait", true}});
        GIANT_CHECK(r.ok && physics.simulating() && saves.status().hands == 2);
        for (int i = 0; i < 240 && (!play.playing() || play.waiting_for_ground() || hands.find(a) == nullptr || !hands.find(a)->carrying); ++i) {
            frame();
        }
        frames(30);
        const HandState::Hand* ha = hands.find(a);
        const HandState::Hand* hb = hands.find(b);
        GIANT_CHECK(ha != nullptr && ha->stage == HandState::Stage::holding && ha->carrying && ha->side == 1);
        GIANT_CHECK(ha != nullptr && play.carrier() == ha->palm && ha->palm != sim::k_no_body);
        GIANT_CHECK(hb != nullptr && hb->stage == HandState::Stage::offered && !hb->carrying && hb->side == 1 && hb->seconds == 0.3f);
        GIANT_CHECK(hb != nullptr && hb->to.x == 40.0 && hb->to.z == 27.0);
        const DVec3 rides = play.player()->position;
        GIANT_CHECK(std::fabs(rides.y - rode.y) < 0.5 && std::hypot(rides.x - rode.x, rides.z - rode.z) < 2.0);
        // Set on her shoulder and saved: loaded, they ride it again, on the same shoulder, steered or not as they were.
        GIANT_CHECK(run("ride", {{"id", a}, {"steer", false}}).ok);
        for (int i = 0; i < 1200 && (state.rides->riding() == nullptr || state.rides->riding()->stage != RideState::Stage::riding); ++i) {
            frame();
        }
        frames(60);
        GIANT_CHECK(state.rides->riding() != nullptr && state.rides->riding()->stage == RideState::Stage::riding);
        const DVec3 sat = play.player()->position;
        GIANT_CHECK(sat.y > rode.y + 1.0);
        r = run("save_game", {{"slot", "ridden"}, {"wait", true}});
        GIANT_CHECK(r.ok && r.value["riding"] == true);
        GIANT_CHECK(run("play", {{"on", false}}).ok && run("simulate", {{"on", false}}).ok);
        frame();
        GIANT_CHECK(state.rides->riding() == nullptr);
        r = run("load_game", {{"slot", "ridden"}, {"wait", true}});
        GIANT_CHECK(r.ok && saves.status().riding);
        for (int i = 0; i < 480 && (!play.playing() || play.waiting_for_ground() || state.rides->riding() == nullptr ||
                                    state.rides->riding()->restoring); ++i) {
            frame();
        }
        frames(30);
        const RideState::Ride* ridden = state.rides->riding();
        GIANT_CHECK(ridden != nullptr && ridden->entity == a && ridden->side == 1 && !ridden->steer &&
                    ridden->stage == RideState::Stage::riding && play.carrier() == ridden->seat);
        GIANT_CHECK(std::fabs(play.player()->position.y - sat.y) < 0.5 &&
                    std::hypot(play.player()->position.x - sat.x, play.player()->position.z - sat.z) < 3.0);
        // Off into her hand again (what follows puts them down from it).
        GIANT_CHECK(run("dismount").ok);
        for (int i = 0; i < 2400 && (state.rides->riding() != nullptr || hands.find(a) == nullptr || !hands.find(a)->carrying ||
                                     hands.find(a)->stage != HandState::Stage::holding); ++i) {
            frame();
        }
        GIANT_CHECK(state.rides->riding() == nullptr && hands.find(a) != nullptr && hands.find(a)->carrying);
        // Saved while it is putting them down (its hand on its way to the ground, they on it still): loaded,
        // its hand lies there and they stand on it, free; and it is taken back as it was going to be.
        GIANT_CHECK(run("withdraw_hand", {{"id", b}}).ok);
        r = run("put_down", {{"id", a}});
        GIANT_CHECK(r.ok && r.value["stage"] == "lowering");
        frames(6);
        GIANT_CHECK(hands.find(a)->stage == HandState::Stage::lowering && hands.find(a)->carrying);
        r = run("save_game", {{"slot", "lowering"}, {"wait", true}});
        GIANT_CHECK(r.ok && r.value["hands"] == 1); // (the one being taken back is not kept)
        GIANT_CHECK(run("play", {{"on", false}}).ok && run("simulate", {{"on", false}}).ok);
        frame();
        r = run("load_game", {{"slot", "lowering"}, {"wait", true}});
        GIANT_CHECK(r.ok && saves.status().hands == 1);
        for (int i = 0; i < 240 && (!play.playing() || play.waiting_for_ground() || hands.find(a) == nullptr || !hands.find(a)->palm_made); ++i) {
            frame();
        }
        frames(20);
        ha = hands.find(a);
        GIANT_CHECK(ha != nullptr && ha->stage == HandState::Stage::offered && !ha->carrying && hands.find(b) == nullptr);
        GIANT_CHECK(play.carrier() == sim::k_no_body);
        const auto freed = play.player();
        GIANT_CHECK(freed && ha != nullptr && freed->ground == ha->palm && freed->position.y < 2.0);
        // (They do not step off: after four seconds it takes its hand back all the same; the hand that
        // came for them on her shoulder moves at her size's pace, five seconds a move.)
        frames(700);
        GIANT_CHECK(hands.hands().empty());
        // A save made before a loaded hand's character is in keeps that hand.
        GIANT_CHECK(run("load_game", {{"slot", "held"}, {"wait", true}}).ok);
        GIANT_CHECK(hands.saved().size() == 2);
        // Saved while not simulating: none kept.
        GIANT_CHECK(run("play", {{"on", false}}).ok && run("simulate", {{"on", false}}).ok);
        frame();
        r = run("save_game", {{"slot", "still"}, {"wait", true}});
        GIANT_CHECK(r.ok && r.value["hands"] == 0);
        // Bad sections are refused whole: no such hand, a time out of range, one reaching twice, no place.
        for (const char* bad : {"{\"hands\": [{\"entity\": 1, \"hand\": \"third\", \"to\": [0, 0, 0], \"seconds\": 1}]}",
                                "{\"hands\": [{\"entity\": 1, \"hand\": \"left\", \"to\": [0, 0, 0], \"seconds\": 500}]}",
                                "{\"hands\": [{\"entity\": 1, \"hand\": \"left\", \"to\": [0, 0, 0], \"seconds\": 1}, "
                                "{\"entity\": 1, \"hand\": \"right\", \"to\": [0, 0, 0], \"seconds\": 1}]}",
                                "{\"hands\": [{\"entity\": 1, \"hand\": \"left\", \"seconds\": 1}]}"}) {
            for (const auto& e : std::filesystem::directory_iterator(folder / "saves" / "held" / "sections")) {
                if (e.path().filename().string().rfind("hands.", 0) == 0) std::ofstream(e.path(), std::ios::binary) << bad;
            }
            GIANT_CHECK(!run("load_game", {{"slot", "held"}, {"wait", true}}).ok);
        }
    }
    std::error_code error;
    std::filesystem::remove_all(folder, error);
}

GIANT_TEST("game saves: ragdolls lie again as the save had them, asleep or still falling; one moved since is skipped") {
    const std::filesystem::path folder = fresh_folder();
    {
        const std::filesystem::path dir = std::filesystem::temp_directory_path() / "giant_save_ragdoll_tests";
        std::filesystem::create_directories(dir);
        const std::string file = (dir / "person.glb").generic_string();
        {
            const std::vector<u8> bytes = geometry::testing::skinned_person();
            std::ofstream(file, std::ios::binary).write(reinterpret_cast<const char*>(bytes.data()),
                                                        static_cast<std::streamsize>(bytes.size()));
        }
        HitTargets hits; // before the physics, which reads its shapes
        PhysicsState physics;
        NavState nav{nullptr, nullptr, nullptr};
        WalkerState walkers{physics, nav};
        MeshLibrary meshes{nullptr};
        AnimationState animation{nullptr};
        RagdollState ragdolls{physics, animation, &walkers};
        WorldStreaming streaming;
        GameSaves saves;
        EditorState state;
        state.physics = &physics;
        state.nav = &nav;
        state.walkers = &walkers;
        state.meshes = &meshes;
        state.animation = &animation;
        state.hits = &hits;
        state.ragdolls = &ragdolls;
        state.world = &streaming;
        state.saves = &saves;
        physics.set_hit_targets(&hits);
        ai::CommandRegistry commands;
        register_scene_commands(commands, state);
        register_physics_commands(commands, state);
        register_animation_commands(commands, state);
        register_nav_commands(commands, state);
        register_walker_commands(commands, state);
        register_ragdoll_commands(commands, state);
        register_save_commands(commands, state);
        connect_walkers(state);
        connect_ragdolls(state);
        const auto run = [&](const char* name, const Json& args = Json::object()) {
            return commands.execute(name, args, {});
        };
        world::Scene& scene = state.scene;
        GIANT_CHECK(run("create_entity", {{"shape", "plane"}, {"position", {32.0, 0.0, 32.0}}, {"scale", {40.0, 1.0, 40.0}}}).ok);
        const auto person = [&](double x, double z) {
            const ai::CommandResult r =
                run("create_entity", {{"shape", "mesh"}, {"mesh", file}, {"position", {x, 0.0, z}}, {"body", "none"}});
            GIANT_CHECK(r.ok);
            const world::EntityId id = r.ok ? r.value["id"].get<world::EntityId>() : 0;
            GIANT_CHECK(run("set_animation", {{"id", id}, {"clip", "idle"}}).ok);
            return id;
        };
        const world::EntityId a = person(24.0, 30.0); // lies asleep when saved
        const world::EntityId b = person(30.0, 30.0); // thrown up as it is saved
        const world::EntityId c = person(36.0, 30.0); // moved in the world after the save
        const world::EntityId d = person(24.0, 30.6); // lies asleep against a
        const world::EntityId g = person(42.0, 30.0); // scaled in the world after the save
        GIANT_CHECK(streaming.create(folder, scene, state.scene_generation, {}).error.empty());
        const auto frame = [&] { // as the editor's frame has them
            const world::SceneChanges changed = scene.take_changes();
            walkers.before_step(scene, 1.0 / 60.0);
            ragdolls.before_step(scene, meshes, 1.0 / 60.0);
            physics.update(scene, changed, 1.0 / 60.0);
            walkers.after_step();
            ragdolls.after_step();
            animation.update(scene, meshes, changed, 1.0 / 60.0);
            hits.update(scene, meshes, animation);
            nav.update(scene);
            saves.update(state, 1.0 / 60.0);
        };
        frame();
        GIANT_CHECK(run("simulate", {{"on", true}}).ok);
        frame();
        GIANT_CHECK(run("ragdoll_entity", {{"id", a}}).ok);
        GIANT_CHECK(run("ragdoll_entity", {{"id", c}}).ok);
        GIANT_CHECK(run("ragdoll_entity", {{"id", d}}).ok);
        GIANT_CHECK(run("ragdoll_entity", {{"id", g}}).ok);
        const auto still = [&](world::EntityId id) { return ragdolls.find(id)->asleep && ragdolls.find(id)->lying > 0.5; };
        for (int i = 0; i < 1200 && !(still(a) && still(d)); ++i) frame();
        GIANT_CHECK(still(a) && still(d));
        GIANT_CHECK(run("ragdoll_entity", {{"id", b}, {"velocity", {0.0, 6.0, 0.0}}}).ok);
        for (int i = 0; i < 6; ++i) frame(); // 0.1 s: b on its way up
        const RagdollState::Resume a_lay = *ragdolls.lies(scene, a);
        const RagdollState::Resume d_lay = *ragdolls.lies(scene, d);
        const RagdollState::Resume b_flew = *ragdolls.lies(scene, b);
        GIANT_CHECK(!a_lay.bones.front().active && a_lay.bones.size() >= 2);
        GIANT_CHECK(b_flew.bones.front().active && b_flew.bones.front().linear_velocity.y > 3.0f);
        ai::CommandResult r = run("save_game", {{"slot", "lie"}, {"wait", true}});
        GIANT_CHECK(r.ok && r.value["ragdolls"] == 5);
        // Stopped (all let go: standing where the scene has them), then loaded.
        GIANT_CHECK(run("simulate", {{"on", false}}).ok);
        frame();
        GIANT_CHECK(ragdolls.size() == 0);
        r = run("load_game", {{"slot", "lie"}, {"wait", true}});
        GIANT_CHECK(r.ok && physics.simulating());
        // Not at once: each waits a frame after its entity is in (the physics to see its cell).
        GIANT_CHECK(saves.ragdolls_waiting() == 5 && ragdolls.size() == 0);
        // Saved before they lie again: those waiting are kept as the save had them.
        r = run("save_game", {{"slot", "again"}, {"wait", true}});
        GIANT_CHECK(r.ok && r.value["ragdolls"] == 5);
        int frames = 0;
        for (; frames < 8 && saves.ragdolls_waiting() > 0; ++frames) frame();
        GIANT_CHECK(saves.ragdolls_waiting() == 0);
        GIANT_CHECK(saves.status().ragdolls_applied == 5 && saves.status().ragdolls_skipped == 0);
        r = run("get_save");
        GIANT_CHECK(r.ok && r.value["ragdolls"] == 5 && r.value["ragdolls_applied"] == 5 && r.value["ragdolls_skipped"] == 0 &&
                    r.value["ragdolls_waiting"] == 0);
        // a and d, lying against each other, lie bone for bone where they lay, asleep still, their time lying
        // kept: neither woke the other as it was made standing beside it.
        for (const auto& [id, lay] : {std::pair{a, &a_lay}, std::pair{d, &d_lay}}) {
            GIANT_CHECK(ragdolls.find(id) != nullptr && ragdolls.find(id)->asleep);
            GIANT_CHECK(ragdolls.find(id)->lying >= lay->lying && ragdolls.find(id)->lying < lay->lying + 0.2);
            const RagdollState::Resume now = *ragdolls.lies(scene, id);
            GIANT_CHECK(now.joints == lay->joints);
            for (usize i = 0; i < now.bones.size() && i < lay->bones.size(); ++i) {
                GIANT_CHECK(length(now.bones[i].position - lay->bones[i].position) < 1e-4 && !now.bones[i].active);
                const Quat& q = now.bones[i].rotation;
                const Quat& w = lay->bones[i].rotation;
                GIANT_CHECK(std::fabs(q.x * w.x + q.y * w.y + q.z * w.z + q.w * w.w) > 0.99999f);
            }
            // Drawn there, not standing where the scene has it.
            GIANT_CHECK(ragdolls.poses().count(id) == 1 && animation.holds_pose(id));
        }
        // b flies on from where it was, as it flew (a frame or two of flight since), and comes down.
        const RagdollState::Resume b_now = *ragdolls.lies(scene, b);
        GIANT_CHECK(b_now.bones.front().active);
        GIANT_CHECK(std::fabs(b_now.bones.front().position.y - b_flew.bones.front().position.y) < 0.4 &&
                    b_now.bones.front().position.y > 0.8);
        GIANT_CHECK(b_now.bones.front().linear_velocity.y > 2.0f);
        for (int i = 0; i < 1200 && !ragdolls.find(b)->asleep; ++i) frame();
        GIANT_CHECK(ragdolls.find(b)->asleep && ragdolls.lies(scene, b)->bones.front().position.y < 1.1);
        // One put back can get up as any other.
        GIANT_CHECK(run("get_up", {{"id", a}}).ok);
        GIANT_CHECK(ragdolls.find(a) == nullptr && walkers.find(a) != nullptr);
        // Loaded again with c moved, g scaled and d hidden in the world since: those three are not the save's
        // (each skipped the first time it is looked at; no ragdoll is made and let go for them).
        GIANT_CHECK(run("simulate", {{"on", false}}).ok);
        frame();
        scene.modify(c)->transform.position.z = 31.0;
        scene.modify(g)->transform.scale = {1.5f, 1.5f, 1.5f};
        scene.modify(d)->visible = false;
        r = run("load_game", {{"slot", "lie"}, {"wait", true}});
        GIANT_CHECK(r.ok && physics.simulating() && saves.ragdolls_waiting() == 5 && walkers.find(a) == nullptr);
        saves.ragdolls_per_frame = 1; // one made a frame
        for (frames = 0; frames < 8 && saves.ragdolls_waiting() > 0; ++frames) {
            frame();
            GIANT_CHECK(physics.world().ragdolls() == ragdolls.size() && ragdolls.size() <= static_cast<usize>(frames) + 1);
        }
        GIANT_CHECK(saves.ragdolls_waiting() == 0 && frames >= 2);
        GIANT_CHECK(saves.status().ragdolls_applied == 2 && saves.status().ragdolls_skipped == 3);
        GIANT_CHECK(ragdolls.find(a) != nullptr && ragdolls.find(b) != nullptr && ragdolls.size() == 2);
        // The simulation stopped while some wait: they are let be, and counted.
        GIANT_CHECK(run("simulate", {{"on", false}}).ok);
        frame();
        r = run("load_game", {{"slot", "lie"}, {"wait", true}});
        GIANT_CHECK(r.ok && saves.ragdolls_waiting() == 5);
        GIANT_CHECK(run("simulate", {{"on", false}}).ok);
        frame();
        GIANT_CHECK(saves.ragdolls_waiting() == 0 && saves.status().ragdolls_skipped == 5 && ragdolls.size() == 0);
        // With a moved in the world since (skipped first, its id the lowest), what d slept against may be gone:
        // d is made awake where it lay, to settle on what is there, its time lying begun again.
        scene.modify(d)->visible = true;
        scene.modify(a)->transform.position.x += 0.25;
        frame();
        r = run("load_game", {{"slot", "lie"}, {"wait", true}});
        GIANT_CHECK(r.ok && saves.ragdolls_waiting() == 5);
        saves.ragdolls_per_frame = 4;
        for (frames = 0; frames < 8 && saves.ragdolls_waiting() > 0; ++frames) frame();
        GIANT_CHECK(saves.ragdolls_waiting() == 0 && saves.status().ragdolls_applied == 2 && saves.status().ragdolls_skipped == 3);
        GIANT_CHECK(ragdolls.find(a) == nullptr && ragdolls.find(d) != nullptr && ragdolls.find(b) != nullptr);
        GIANT_CHECK(!ragdolls.find(d)->asleep);
        frame();
        GIANT_CHECK(d_lay.lying > 0.5 && ragdolls.find(d)->lying < 0.2);
        GIANT_CHECK(length(ragdolls.lies(scene, d)->bones.front().position - d_lay.bones.front().position) < 0.2);
        for (int i = 0; i < 1200 && !ragdolls.find(d)->asleep; ++i) frame();
        GIANT_CHECK(ragdolls.find(d)->asleep);
        // A bad ragdolls section is refused whole.
        GIANT_CHECK(run("simulate", {{"on", false}}).ok);
        for (const auto& e : std::filesystem::directory_iterator(folder / "saves" / "lie" / "sections")) {
            if (e.path().filename().string().rfind("ragdolls.", 0) == 0)
                std::ofstream(e.path(), std::ios::binary) << "{\"ragdolls\": [{\"entity\": 1}]}";
        }
        GIANT_CHECK(!run("load_game", {{"slot", "lie"}, {"wait", true}}).ok);
        std::error_code gone;
        std::filesystem::remove_all(dir, gone);
    }
    std::error_code error;
    std::filesystem::remove_all(folder, error);
}

GIANT_TEST("game saves: people are where the save had them, travel on, and are not sent a second time by their routines") {
    const std::filesystem::path folder = fresh_folder();
    {
        PhysicsState physics;
        MeshLibrary meshes{nullptr};
        WorldStreaming streaming;
        GameSaves saves;
        PeopleTravel travel;
        PeopleRoutines routines;
        EditorState state;
        state.physics = &physics;
        state.meshes = &meshes;
        state.world = &streaming;
        state.saves = &saves;
        state.travel = &travel;
        state.routines = &routines;
        ai::CommandRegistry commands;
        register_scene_commands(commands, state);
        register_physics_commands(commands, state);
        register_people_commands(commands, state);
        register_route_commands(commands, state);
        register_save_commands(commands, state);
        const auto run = [&](const char* name, const Json& args = Json::object()) {
            return commands.execute(name, args, {});
        };
        const auto at = [](double x, double y, double z) { return Json::array({x, y, z}); };
        world::Scene& scene = state.scene;
        world::Entity model;
        model.shape = world::Shape::mesh;
        model.mesh = "people/villager.glb";
        const world::EntityId model_id = scene.add(model);
        GIANT_CHECK(run("set_person_look", {{"name", "villager"}, {"entity", model_id}}).ok);
        GIANT_CHECK(run("delete_entities", {{"ids", {model_id}}}).ok);
        // A road 400 m east; a cottage by its start, a mill past its end.
        GIANT_CHECK(run("create_route", {{"points", {at(0, 0, 0), at(400, 0, 0)}}, {"kind", "road"}}).ok);
        GIANT_CHECK(run("create_place", {{"name", "cottage"}, {"position", at(0, 0, -5)}, {"tags", {"home"}}}).ok);
        GIANT_CHECK(run("create_place", {{"name", "mill"}, {"position", at(400, 0, 5)}, {"radius", 4.0}, {"tags", {"work"}}}).ok);
        GIANT_CHECK(run("set_routine", {{"name", "day"}, {"entries", {{{"from", 6}, {"activity", "work"}, {"at", "tag"}, {"name", "work"}, {"speed", 20.0}},
                                                                      {{"from", 20}, {"activity", "sleep"}, {"at", "home"}, {"speed", 20.0}}}}}).ok);
        routines.settings.spread_minutes = 0.0f;
        const auto person = [&](const char* routine) {
            Json one = {{"look", "villager"}, {"home", "cottage"}};
            if (routine[0] != 0) one["routine"] = routine;
            const ai::CommandResult made = run("create_people", {{"people", {one}}});
            GIANT_CHECK(made.ok);
            return made.ok ? made.value["ids"][0].get<world::PersonId>() : world::PersonId{0};
        };
        const world::PersonId a = person("day"); // on its way to work when saved
        const world::PersonId b = person("day"); // the same
        const world::PersonId c = person("");    // sent by command, on its way
        const world::PersonId d = person("");    // sent by command, there
        const world::PersonId e = person("");    // never moved
        const world::PersonId f = person("day"); // gone from the world before the load
        GIANT_CHECK(streaming.create(folder, scene, state.scene_generation, {}).error.empty());
        double hours = 7.0;
        const auto frame = [&] { // as the editor's frame has them
            physics.update(scene, scene.take_changes(), 1.0 / 60.0);
            saves.update(state, 1.0 / 60.0);
            const PeopleTravel::Clock clock = PeopleTravel::clock_of(physics);
            travel.update(scene, clock.run, clock.seconds);
            routines.update(scene, travel, hours);
        };
        const auto where = [&](world::PersonId id) { return travel.where(*world::find_person(scene.people, id)); };
        frame();
        // Not simulating: a save has nobody.
        ai::CommandResult r = run("save_game", {{"slot", "still"}, {"wait", true}});
        GIANT_CHECK(r.ok && r.value["people"] == 0);
        GIANT_CHECK(run("simulate", {{"on", true}}).ok);
        frame();
        GIANT_CHECK(run("send_person", {{"id", c}, {"to", at(300, 0, 0)}, {"speed", 5.0}}).ok);
        GIANT_CHECK(run("send_person", {{"id", d}, {"to", at(100, 0, 0)}, {"speed", 100.0}}).ok);
        for (int i = 0; i < 300; ++i) frame(); // 5 s: a, b and f some 100 m on, c 25 m, d there
        GIANT_CHECK(routines.stats().sent == 3 && travel.trip(d) == nullptr);
        GIANT_CHECK(travel.trip(a) != nullptr && travel.trip(a)->phase == PeopleTravel::Phase::travelling);
        GIANT_CHECK(travel.trip(c) != nullptr && travel.trip(c)->phase == PeopleTravel::Phase::travelling);
        r = run("save_game", {{"slot", "town"}, {"wait", true}});
        GIANT_CHECK(r.ok && r.value["people"] == 5); // (not e)
        const PeopleTravel::Where a_at = where(a), b_at = where(b), c_at = where(c), d_at = where(d), e_at = where(e);
        const DVec3 a_to = travel.trip(a)->to;
        GIANT_CHECK(a_at.position.x > 50.0 && a_at.position.x < 150.0 && c_at.position.x > 5.0 && c_at.position.x < 60.0);
        GIANT_CHECK(std::fabs(d_at.position.x - 100.0) < 1e-6 && e_at.position.z == -5.0);
        const auto same_spot = [](const PeopleTravel::Where& x, const PeopleTravel::Where& y) {
            return std::hypot(x.position.x - y.position.x, x.position.z - y.position.z) < 1e-6;
        };
        // Stopped: everyone is back. f leaves the world. Loaded, a few a frame.
        GIANT_CHECK(run("simulate", {{"on", false}}).ok);
        frame();
        GIANT_CHECK(where(a).position.z == -5.0 && travel.trip(a) == nullptr);
        GIANT_CHECK(run("remove_people", {{"ids", {f}}}).ok);
        saves.people_per_frame = 2;
        r = run("load_game", {{"slot", "town"}, {"wait", true}});
        GIANT_CHECK(r.ok && physics.simulating() && r.value["people"] == 5 && r.value["people_waiting"] == 3);
        GIANT_CHECK(saves.people_waiting() == 3 && routines.hold);
        // Until all are back nobody is sent by a routine (a and b are back, sent on; nobody else looked at).
        frame();
        GIANT_CHECK(routines.stats().sent == 0 && saves.people_waiting() == 1 && routines.hold);
        // Saved while some still wait: they are in it as the save they came from had them.
        r = run("save_game", {{"slot", "again"}, {"wait", true}});
        GIANT_CHECK(r.ok && r.value["people"] == 4);
        frame();
        GIANT_CHECK(saves.people_waiting() == 0 && !routines.hold);
        GIANT_CHECK(saves.status().people_applied == 4 && saves.status().people_skipped == 1);
        const auto check = [&] {
            // Each where it was: a and b on their way again to the same spot at the same speed, c too, d and e at rest.
            for (int i = 0; i < 4; ++i) frame();
            GIANT_CHECK(travel.trip(a) != nullptr && travel.trip(a)->place == "mill" && travel.trip(a)->speed == 20.0);
            GIANT_CHECK(travel.trip(a)->to == a_to && travel.trip(b) != nullptr);
            GIANT_CHECK(travel.trip(c) != nullptr && travel.trip(c)->speed == 5.0 && travel.trip(c)->to == DVec3(300.0, 0.0, 0.0));
            GIANT_CHECK(std::hypot(where(a).position.x - a_at.position.x, where(a).position.z - a_at.position.z) < 10.0);
            GIANT_CHECK(std::hypot(where(b).position.x - b_at.position.x, where(b).position.z - b_at.position.z) < 10.0);
            GIANT_CHECK(std::hypot(where(c).position.x - c_at.position.x, where(c).position.z - c_at.position.z) < 1.0);
            GIANT_CHECK(travel.trip(d) == nullptr && same_spot(where(d), d_at) && where(d).yaw == d_at.yaw);
            GIANT_CHECK(travel.trip(e) == nullptr && where(e) == e_at);
            // The routines know what each had acted on: nobody is sent a second time, and what each does is told.
            // (Told, not looked at afresh and found on their way: nobody counted as staying.)
            GIANT_CHECK(routines.stats().sent == 0 && routines.stats().failed == 0 && routines.stats().stayed == 0);
            const Json doing = run("get_people", {{"ids", {a}}}).value["people"][0]["doing"];
            GIANT_CHECK(doing["activity"] == "work" && doing["place"] == "mill" && doing["failed"] == false);
        };
        check();
        // a gets to the mill (its trip is the routine's: arriving is not failing), and goes home in the evening.
        for (int i = 0; i < 1800 && travel.trip(a) != nullptr; ++i) frame();
        GIANT_CHECK(travel.trip(a) == nullptr && std::hypot(where(a).position.x - 400.0, where(a).position.z - 5.0) < 4.0);
        GIANT_CHECK(routines.stats().sent == 0 && routines.stats().failed == 0);
        hours = 20.0;
        for (int i = 0; i < 4; ++i) frame();
        GIANT_CHECK(routines.stats().sent == 2 && travel.trip(a) != nullptr && travel.trip(a)->place == "cottage");
        hours = 7.0;
        // A slot saved again with nobody moved (a new run) has nobody: the people it had are not loaded from it.
        GIANT_CHECK(run("save_game", {{"slot", "twice"}, {"wait", true}}).value["people"] == 4);
        GIANT_CHECK(run("simulate", {{"on", false}}).ok);
        frame();
        routines.settings.on = false;
        GIANT_CHECK(run("simulate", {{"on", true}}).ok);
        frame();
        r = run("save_game", {{"slot", "twice"}, {"wait", true}});
        GIANT_CHECK(r.ok && r.value["people"] == 0);
        r = run("load_game", {{"slot", "twice"}, {"wait", true}});
        GIANT_CHECK(r.ok && r.value["people"] == 0 && where(a).position.z == -5.0 && travel.trip(a) == nullptr);
        routines.settings.on = true;
        // The save made while some waited has them all the same.
        saves.people_per_frame = 1024;
        r = run("load_game", {{"slot", "again"}, {"wait", true}});
        GIANT_CHECK(r.ok && r.value["people"] == 4 && r.value["people_applied"] == 4 && r.value["people_waiting"] == 0);
        check();
        // Of those put back a frame only so many are sent on (each a trip made): a, then b, then c and d.
        saves.people_sent_per_frame = 1;
        r = run("load_game", {{"slot", "again"}, {"wait", true}});
        GIANT_CHECK(r.ok && r.value["people_applied"] == 1 && r.value["people_waiting"] == 3);
        frame();
        GIANT_CHECK(saves.people_waiting() == 2 && routines.hold);
        frame();
        GIANT_CHECK(saves.people_waiting() == 0 && !routines.hold);
        saves.people_sent_per_frame = 64;
        check();
        // The simulation stopped before all are back: the rest are skipped, everyone is where the scene has them.
        saves.people_per_frame = 1;
        r = run("load_game", {{"slot", "town"}, {"wait", true}});
        GIANT_CHECK(r.ok && saves.people_waiting() == 4 && routines.hold);
        GIANT_CHECK(run("simulate", {{"on", false}}).ok);
        frame();
        GIANT_CHECK(saves.people_waiting() == 0 && !routines.hold && saves.status().people_applied == 1 &&
                    saves.status().people_skipped == 4);
        GIANT_CHECK(where(a).position.z == -5.0 && travel.trip(a) == nullptr);
        // A game closed while some wait: forgotten, the routines go on.
        r = run("load_game", {{"slot", "town"}, {"wait", true}});
        GIANT_CHECK(r.ok && saves.people_waiting() == 4);
        GIANT_CHECK(run("close_game").ok);
        frame();
        GIANT_CHECK(saves.people_waiting() == 0 && !routines.hold);
        // Bad people sections are refused whole.
        GIANT_CHECK(run("simulate", {{"on", false}}).ok);
        const auto write = [&](const char* text) {
            for (const auto& entry : std::filesystem::directory_iterator(folder / "saves" / "town" / "sections")) {
                if (entry.path().filename().string().rfind("people.", 0) == 0) std::ofstream(entry.path(), std::ios::binary) << text;
            }
        };
        for (const char* bad : {"{\"people\": [{\"id\": 2}, {\"id\": 1}]}", "{\"people\": [{\"id\": 1, \"at\": [0, 0, 0]}]}",
                                "{\"people\": [{\"id\": 1, \"at\": [0, 1e30, 0, 0]}]}",
                                "{\"people\": [{\"id\": 1, \"trip\": {\"to\": [0, 0, 0], \"speed\": 0}}]}",
                                "{\"people\": [{\"id\": 1, \"did\": {\"said\": 0, \"entry\": 0}}]}",
                                "{\"people\": [{\"id\": 1, \"did\": {\"said\": 5, \"entry\": 4096}}]}",
                                "{\"people\": [{\"id\": 1, \"other\": 1}]}", "{\"people\": 3}",
                                "{\"people\": [{\"id\": \"1\"}]}", "{\"people\": [{\"id\": 4294967296}]}",
                                "{\"people\": [{\"id\": 1, \"at\": [0, 0, 0, 400]}]}",
                                "{\"people\": [{\"id\": 1, \"trip\": {\"to\": [0, 0], \"speed\": 1}}]}",
                                "{\"people\": [{\"id\": 1, \"trip\": {\"to\": [0, 0, 0], \"speed\": 1, \"within\": -1}}]}",
                                "{\"people\": [{\"id\": 1, \"trip\": {\"to\": [0, 0, 0], \"speed\": 1, \"place\": 3}}]}",
                                "{\"people\": [{\"id\": 1, \"did\": {\"said\": 5, \"entry\": 0, \"failed\": 1}}]}"}) {
            write(bad);
            GIANT_CHECK(!run("load_game", {{"slot", "town"}, {"wait", true}}).ok);
        }
    }
    std::error_code error;
    std::filesystem::remove_all(folder, error);
}

GIANT_TEST("game saves: one far along a long road goes on; a trip of its own stays its own; a routine changed since is acted on afresh") {
    const std::filesystem::path folder = fresh_folder();
    {
        PhysicsState physics;
        MeshLibrary meshes{nullptr};
        WorldStreaming streaming;
        GameSaves saves;
        PeopleTravel travel;
        PeopleRoutines routines;
        PeopleState people;
        EditorState state;
        state.physics = &physics;
        state.meshes = &meshes;
        state.world = &streaming;
        state.saves = &saves;
        state.travel = &travel;
        state.routines = &routines;
        state.people = &people;
        ai::CommandRegistry commands;
        register_scene_commands(commands, state);
        register_physics_commands(commands, state);
        register_people_commands(commands, state);
        register_route_commands(commands, state);
        register_save_commands(commands, state);
        const auto run = [&](const char* name, const Json& args = Json::object()) {
            return commands.execute(name, args, {});
        };
        const auto at = [](double x, double y, double z) { return Json::array({x, y, z}); };
        world::Scene& scene = state.scene;
        world::Entity model;
        model.shape = world::Shape::mesh;
        model.mesh = "people/villager.glb";
        const world::EntityId model_id = scene.add(model);
        GIANT_CHECK(run("set_person_look", {{"name", "villager"}, {"entity", model_id}}).ok);
        GIANT_CHECK(run("delete_entities", {{"ids", {model_id}}}).ok);
        // One stretch of road 3 km long: its only nodes are its ends.
        GIANT_CHECK(run("create_route", {{"points", {at(0, 0, 0), at(3000, 0, 0)}}, {"kind", "road"}}).ok);
        GIANT_CHECK(run("create_place", {{"name", "cottage"}, {"position", at(0, 0, -5)}, {"tags", {"home"}}}).ok);
        GIANT_CHECK(run("create_place", {{"name", "mill"}, {"position", at(3000, 0, 5)}, {"radius", 4.0}, {"tags", {"work"}}}).ok);
        const auto day = [&](double speed) {
            return run("set_routine", {{"name", "day"}, {"entries", {{{"from", 6}, {"activity", "work"}, {"at", "tag"}, {"name", "work"}, {"speed", speed}},
                                                                     {{"from", 20}, {"activity", "sleep"}, {"at", "home"}}}}}).ok;
        };
        GIANT_CHECK(day(20.0));
        routines.settings.spread_minutes = 0.0f;
        const auto person = [&] {
            const ai::CommandResult made = run("create_people", {{"people", {{{"look", "villager"}, {"home", "cottage"}, {"routine", "day"}}}}});
            GIANT_CHECK(made.ok);
            return made.ok ? made.value["ids"][0].get<world::PersonId>() : world::PersonId{0};
        };
        const world::PersonId a = person(); // on the long road to work
        const world::PersonId b = person(); // sent elsewhere by command on the way
        GIANT_CHECK(streaming.create(folder, scene, state.scene_generation, {}).error.empty());
        const DVec3 far_off{1.0e6, 0.0, 0.0}; // (nobody near the camera: all travel by the clock)
        const auto frame = [&] {
            physics.update(scene, scene.take_changes(), 1.0 / 60.0);
            saves.update(state, 1.0 / 60.0);
            const PeopleTravel::Clock clock = PeopleTravel::clock_of(physics);
            travel.update(scene, clock.run, clock.seconds);
            routines.update(scene, travel, 7.0);
            people.update(scene, far_off, nullptr);
        };
        const auto where = [&](world::PersonId id) { return travel.where(*world::find_person(scene.people, id)).position; };
        const auto doing = [&](world::PersonId id) { return run("get_people", {{"ids", {id}}}).value["people"][0]["doing"]; };
        frame();
        GIANT_CHECK(run("simulate", {{"on", true}}).ok);
        for (int i = 0; i < 3600; ++i) frame(); // a minute: some 1200 m on, over a kilometre from either node
        GIANT_CHECK(routines.stats().sent == 2 && where(a).x > 1050.0 && where(a).x < 1950.0);
        GIANT_CHECK(run("send_person", {{"id", b}, {"to", at(1000, 0, 300)}, {"speed", 5.0}, {"within", 4000.0}}).ok);
        for (int i = 0; i < 8; ++i) frame();
        const PeopleTravel::Trip* own = travel.trip(b);
        GIANT_CHECK(own != nullptr && own->speed == 5.0 && own->within == 4000.0);
        const Json a_did = doing(a), b_did = doing(b);
        const u64 sent_before = routines.stats().sent;
        const DVec3 a_at = where(a), b_at = where(b);
        ai::CommandResult r = run("save_game", {{"slot", "road"}, {"wait", true}});
        GIANT_CHECK(r.ok && r.value["people"] == 2);
        GIANT_CHECK(run("simulate", {{"on", false}}).ok);
        frame();
        // Loaded one a frame: nobody is given an entity or looked at by a routine until both are back.
        saves.people_per_frame = 1;
        r = run("load_game", {{"slot", "road"}, {"wait", true}});
        GIANT_CHECK(r.ok && saves.people_waiting() == 1 && routines.hold && people.hold);
        // (b is not back yet: looked at now it would be sent from its home. Held, nobody is.)
        routines.update(scene, travel, 7.0);
        GIANT_CHECK(routines.stats().sent == 0 && travel.trip(b) == nullptr && where(b).z == -5.0);
        frame();
        GIANT_CHECK(saves.people_waiting() == 0 && !routines.hold && !people.hold && saves.status().people_applied == 2);
        for (int i = 0; i < 8; ++i) frame();
        // a goes on to the mill from where it was (no node within its 500 m: looked for farther off).
        GIANT_CHECK(travel.trip(a) != nullptr && travel.trip(a)->phase == PeopleTravel::Phase::travelling &&
                    travel.trip(a)->place == "mill");
        GIANT_CHECK(std::fabs(where(a).z - a_at.z) < 1.0 && where(a).x > 1000.0 && where(a).x < 2000.0);
        // b is on its own trip still, and its routine says of it what it said.
        GIANT_CHECK(travel.trip(b) != nullptr && travel.trip(b)->to == DVec3(1000.0, 0.0, 300.0) && travel.trip(b)->speed == 5.0);
        GIANT_CHECK(std::hypot(where(b).x - b_at.x, where(b).z - b_at.z) < 60.0);
        GIANT_CHECK(routines.stats().sent == 0 && doing(a) == a_did && doing(b) == b_did && sent_before == 2);
        // The routine changed after the save (another speed: it says something else): acted on afresh.
        GIANT_CHECK(run("simulate", {{"on", false}}).ok);
        frame();
        GIANT_CHECK(day(10.0));
        saves.people_per_frame = 1024;
        r = run("load_game", {{"slot", "road"}, {"wait", true}});
        GIANT_CHECK(r.ok && saves.people_waiting() == 0);
        for (int i = 0; i < 8; ++i) frame();
        GIANT_CHECK(routines.stats().sent == 2 && travel.trip(a) != nullptr && travel.trip(a)->speed == 10.0);
        GIANT_CHECK(where(a).x > 1000.0 && where(a).x < 2000.0); // (from where it was, not from home)
    }
    std::error_code error;
    std::filesystem::remove_all(folder, error);
}

GIANT_TEST("game saves: each person's behaviour is in the state it was in, for as long as it had left; one changed since begins afresh") {
    const std::filesystem::path folder = fresh_folder();
    {
        PhysicsState physics;
        MeshLibrary meshes{nullptr};
        WorldStreaming streaming;
        GameSaves saves;
        PeopleTravel travel;
        PeopleRoutines routines;
        EditorState state;
        state.physics = &physics;
        state.meshes = &meshes;
        state.world = &streaming;
        state.saves = &saves;
        state.travel = &travel;
        state.routines = &routines;
        ai::CommandRegistry commands;
        register_scene_commands(commands, state);
        register_physics_commands(commands, state);
        register_people_commands(commands, state);
        register_route_commands(commands, state);
        register_save_commands(commands, state);
        const auto run = [&](const char* name, const Json& args = Json::object()) { return commands.execute(name, args, {}); };
        const auto at = [](double x, double y, double z) { return Json::array({x, y, z}); };
        world::Scene& scene = state.scene;
        world::Entity model;
        model.shape = world::Shape::mesh;
        model.mesh = "people/villager.glb";
        const world::EntityId model_id = scene.add(model);
        GIANT_CHECK(run("set_person_look", {{"name", "villager"}, {"entity", model_id}}).ok);
        GIANT_CHECK(run("delete_entities", {{"ids", {model_id}}}).ok);
        GIANT_CHECK(run("create_route", {{"points", {at(0, 0, 0), at(400, 0, 0)}}, {"kind", "road"}}).ok);
        GIANT_CHECK(run("create_place", {{"name", "cottage"}, {"position", at(0, 0, -5)}}).ok);
        GIANT_CHECK(run("create_place", {{"name", "mill"}, {"position", at(400, 0, 5)}, {"radius", 4.0}}).ok);
        // Waits 2 s; goes to the mill; there, rests 30 s; then home.
        const auto when = [](Json condition) { return Json::array({std::move(condition)}); };
        const Json errand = Json::array(
            {{{"name", "wait"}, {"transitions", Json::array({{{"to", "go"}, {"when", when({{"is", "after"}, {"value", 2}})}}})}},
             {{"name", "go"}, {"activity", "walk"}, {"at", "place"}, {"place", "mill"}, {"speed", 20.0},
              {"transitions", Json::array({{{"to", "rest"}, {"when", when({{"is", "arrived"}})}}})}},
             {{"name", "rest"}, {"activity", "sit"}, {"transitions", Json::array({{{"to", "back"}, {"when", when({{"is", "after"}, {"value", 30}})}}})}},
             {{"name", "back"}, {"activity", "walk"}, {"at", "home"}, {"speed", 20.0}}});
        GIANT_CHECK(run("set_behaviour", {{"name", "errand"}, {"states", errand}}).ok);
        GIANT_CHECK(run("set_behaviour", {{"name", "idle"}, {"states", Json::array({{{"name", "only"}}})}}).ok);
        // One whose state leaves it to its routine, until it has arrived.
        GIANT_CHECK(run("set_behaviour", {{"name", "commute"},
                                          {"states", Json::array({{{"name", "travel"}, {"transitions", Json::array({{{"to", "there"}, {"when", when({{"is", "arrived"}})}}})}},
                                                                  {{"name", "there"}}})}})
                        .ok);
        GIANT_CHECK(run("set_routine", {{"name", "work"}, {"entries", {{{"from", 0}, {"activity", "work"}, {"at", "place"}, {"name", "mill"}, {"speed", 10.0}}}}}).ok);
        routines.settings.spread_minutes = 0.0f;
        const auto person = [&](const char* behaviour, Json position, const char* routine = "") {
            Json one = {{"look", "villager"}, {"home", "cottage"}, {"behaviour", behaviour}};
            if (routine[0] != 0) one["routine"] = routine;
            if (!position.is_null()) one["position"] = std::move(position);
            const ai::CommandResult made = run("create_people", {{"people", {one}}});
            GIANT_CHECK(made.ok);
            return made.ok ? made.value["ids"][0].get<world::PersonId>() : world::PersonId{0};
        };
        const world::PersonId walker = person("errand", nullptr);          // on its way to the mill when saved
        const world::PersonId sitter = person("errand", at(399, 0, 5));    // at the mill already: resting when saved, never moved
        const world::PersonId idler = person("idle", nullptr);             // in its first state, at home: not written
        const world::PersonId commuter = person("commute", nullptr, "work"); // in its first state, on its routine's way
        GIANT_CHECK(streaming.create(folder, scene, state.scene_generation, {}).error.empty());
        const auto frame = [&] {
            physics.update(scene, scene.take_changes(), 1.0 / 60.0);
            saves.update(state, 1.0 / 60.0);
            const PeopleTravel::Clock clock = PeopleTravel::clock_of(physics);
            travel.update(scene, clock.run, clock.seconds);
            routines.update(scene, travel, 12.0);
        };
        const auto told = [&](world::PersonId id) { return run("get_people", {{"ids", {id}}}).value["people"][0]; };
        const auto in = [&](world::PersonId id) {
            const Json t = told(id)["state"];
            return t.is_null() ? std::string() : t["name"].get<std::string>();
        };
        GIANT_CHECK(run("simulate", {{"on", true}}).ok);
        for (int i = 0; i < 360; ++i) frame(); // 6 s: the walker some 80 m on, the sitter resting some 4 s
        GIANT_CHECK(in(walker) == "go" && travel.trip(walker) != nullptr && in(sitter) == "rest" && in(idler) == "only");
        GIANT_CHECK(routines.stats().sent == 2 && travel.trip(sitter) == nullptr && in(commuter) == "travel");
        const double rested = told(sitter)["state"]["seconds"].get<double>(), walked = told(walker)["state"]["seconds"].get<double>();
        GIANT_CHECK(rested > 3.0 && rested < 4.5 && walked > 3.0 && walked < 4.5);
        const double walker_x = travel.where(*world::find_person(scene.people, walker)).position.x;
        ai::CommandResult r = run("save_game", {{"slot", "errands"}, {"wait", true}});
        GIANT_CHECK(r.ok && r.value["people"] == 3); // (not the idler)
        // The save's text says the states.
        std::string text;
        for (const auto& entry : std::filesystem::directory_iterator(folder / "saves" / "errands" / "sections")) {
            if (entry.path().filename().string().rfind("people.", 0) != 0) continue;
            std::ifstream file(entry.path(), std::ios::binary);
            text.assign(std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>());
        }
        GIANT_CHECK(text.find("\"state\": \"rest\"") != std::string::npos && text.find("\"state\": \"go\"") != std::string::npos);
        usize owns = 0;
        for (usize found = text.find("\"own\": true"); found != std::string::npos; found = text.find("\"own\": true", found + 1)) ++owns;
        GIANT_CHECK(owns == 2 && text.find("\"behaviour\": \"errand\"") != std::string::npos); // (the walker's and the sitter's, not the commuter's)
        GIANT_CHECK(text.find("\"state\": \"travel\"") != std::string::npos);
        // Stopped, and loaded: each in its state, the seconds going on; the walker's trip is its state's still, and nobody is sent again.
        GIANT_CHECK(run("simulate", {{"on", false}}).ok);
        frame();
        GIANT_CHECK(in(sitter).empty());
        const u64 before = routines.changes();
        r = run("load_game", {{"slot", "errands"}, {"wait", true}});
        GIANT_CHECK(r.ok && physics.simulating() && r.value["people"] == 3);
        for (int i = 0; i < 6; ++i) frame();
        GIANT_CHECK(saves.people_waiting() == 0 && saves.status().people_applied == 3);
        GIANT_CHECK(in(commuter) == "travel" && travel.trip(commuter) != nullptr && travel.trip(commuter)->speed == 10.0);
        GIANT_CHECK(told(commuter)["doing"]["activity"] == "work" && told(commuter)["doing"]["own"] == false);
        GIANT_CHECK(in(walker) == "go" && in(sitter) == "rest" && in(idler) == "only");
        GIANT_CHECK(routines.stats().sent == 0 && routines.stats().failed == 0 && routines.stats().changed == 0);
        GIANT_CHECK(travel.trip(walker) != nullptr && travel.trip(walker)->place == "mill" && travel.trip(walker)->speed == 20.0);
        GIANT_CHECK(std::fabs(travel.where(*world::find_person(scene.people, walker)).position.x - walker_x) < 10.0);
        Json doing = told(walker)["doing"];
        GIANT_CHECK(doing["activity"] == "walk" && doing["own"] == true && doing["place"] == "mill" && doing["failed"] == false);
        doing = told(sitter)["doing"];
        GIANT_CHECK(doing["activity"] == "sit" && doing["own"] == true);
        const double again = told(sitter)["state"]["seconds"].get<double>();
        GIANT_CHECK(again >= rested && again < rested + 0.5);
        GIANT_CHECK(told(walker)["state"]["seconds"].get<double>() >= walked);
        // (Found in their states, not begun: only the idler is told of as beginning.)
        GIANT_CHECK(routines.changes() == before + 1);
        // The sitter rests the rest of its 30 s, not 30 s anew: then home.
        int frames = 0;
        for (; frames < 2400 && in(sitter) != "back"; ++frames) frame();
        const double left = 30.0 - again;
        GIANT_CHECK(in(sitter) == "back" && frames > static_cast<int>((left - 1.0) * 60.0) && frames < static_cast<int>((left + 1.0) * 60.0));
        GIANT_CHECK(travel.trip(sitter) != nullptr && travel.trip(sitter)->place == "cottage");
        // The walker gets there (arriving is not failing) and rests.
        for (int i = 0; i < 1200 && in(walker) == "go"; ++i) frame();
        GIANT_CHECK(in(walker) == "rest" && routines.stats().failed == 0);

        // The behaviour changed since the save (no such state now): that one begins it afresh; the other is in its state.
        GIANT_CHECK(run("simulate", {{"on", false}}).ok);
        frame();
        Json fewer = errand;
        fewer[2]["name"] = "pause"; // (the state the sitter was in has another name)
        fewer[1]["transitions"][0]["to"] = "pause";
        GIANT_CHECK(run("set_behaviour", {{"name", "errand"}, {"states", fewer}}).ok);
        r = run("load_game", {{"slot", "errands"}, {"wait", true}});
        GIANT_CHECK(r.ok);
        for (int i = 0; i < 6; ++i) frame();
        GIANT_CHECK(in(walker) == "go" && in(sitter) == "wait" && told(sitter)["state"]["seconds"].get<double>() < 1.0);
        // Its behaviour taken away since: it is in no state, and the trip that was the state's is not gone on with.
        GIANT_CHECK(run("simulate", {{"on", false}}).ok);
        frame();
        GIANT_CHECK(run("set_person", {{"id", walker}, {"behaviour", ""}}).ok);
        r = run("load_game", {{"slot", "errands"}, {"wait", true}});
        GIANT_CHECK(r.ok);
        for (int i = 0; i < 6; ++i) frame();
        GIANT_CHECK(in(walker).empty() && travel.trip(walker) == nullptr && told(walker)["doing"].is_null());

        // Its routine says something else since (another speed): what it had done is not put back, and it has
        // not arrived by that; it is in its state still, and sent afresh.
        GIANT_CHECK(run("simulate", {{"on", false}}).ok);
        frame();
        GIANT_CHECK(run("set_routine", {{"name", "work"}, {"entries", {{{"from", 0}, {"activity", "work"}, {"at", "place"}, {"name", "mill"}, {"speed", 12.0}}}}}).ok);
        r = run("load_game", {{"slot", "errands"}, {"wait", true}});
        GIANT_CHECK(r.ok);
        frame();
        frame();
        GIANT_CHECK(in(commuter) == "travel");
        for (int i = 0; i < 6; ++i) frame();
        GIANT_CHECK(in(commuter) == "travel" && travel.trip(commuter) != nullptr && travel.trip(commuter)->speed == 12.0);
        GIANT_CHECK(run("simulate", {{"on", false}}).ok);
        frame();
        GIANT_CHECK(run("set_routine", {{"name", "work"}, {"entries", {{{"from", 0}, {"activity", "work"}, {"at", "place"}, {"name", "mill"}, {"speed", 10.0}}}}}).ok);

        // Bad states are refused with the whole load; a save with none (an older one) loads.
        GIANT_CHECK(run("simulate", {{"on", false}}).ok);
        const auto write = [&](const char* bad) {
            for (const auto& entry : std::filesystem::directory_iterator(folder / "saves" / "errands" / "sections")) {
                if (entry.path().filename().string().rfind("people.", 0) == 0) std::ofstream(entry.path(), std::ios::binary) << bad;
            }
        };
        for (const char* bad : {"{\"people\": [{\"id\": 1, \"in\": {\"behaviour\": \"errand\", \"state\": \"go\"}}]}",
                                "{\"people\": [{\"id\": 1, \"in\": {\"behaviour\": \"\", \"state\": \"go\", \"seconds\": 1}}]}",
                                "{\"people\": [{\"id\": 1, \"in\": {\"behaviour\": \"errand\", \"state\": 3, \"seconds\": 1}}]}",
                                "{\"people\": [{\"id\": 1, \"in\": {\"behaviour\": \"errand\", \"state\": \"go\", \"seconds\": -1}}]}",
                                "{\"people\": [{\"id\": 1, \"in\": {\"behaviour\": \"errand\", \"state\": \"go\", \"seconds\": 1, \"settled\": 1}}]}",
                                "{\"people\": [{\"id\": 1, \"in\": {\"behaviour\": \"errand\", \"state\": \"go\", \"seconds\": 1, \"more\": 1}}]}",
                                "{\"people\": [{\"id\": 1, \"did\": {\"said\": 5, \"entry\": 0, \"own\": true}}]}"}) {
            write(bad);
            GIANT_CHECK(!run("load_game", {{"slot", "errands"}, {"wait", true}}).ok);
        }
        write("{\"people\": [{\"id\": 2, \"in\": {\"behaviour\": \"errand\", \"state\": \"back\", \"seconds\": 7.5}}]}");
        r = run("load_game", {{"slot", "errands"}, {"wait", true}});
        GIANT_CHECK(r.ok);
        for (int i = 0; i < 6; ++i) frame();
        // (In the state, its own not acted on yet: acted on now, and sent home.)
        GIANT_CHECK(in(sitter) == "back" && told(sitter)["state"]["seconds"].get<double>() >= 7.5 && travel.trip(sitter) != nullptr);
        // A trip that was its routine's and cannot be sent again (nowhere near a road): it is in its state
        // still, with its seconds, has not arrived by that, and its routine sends it afresh.
        GIANT_CHECK(run("simulate", {{"on", false}}).ok);
        frame();
        write("{\"people\": [{\"id\": 4, \"trip\": {\"to\": [50000, 0, 50000], \"speed\": 10, \"within\": 1},"
              " \"did\": {\"said\": 5, \"entry\": 0, \"own_trip\": true},"
              " \"in\": {\"behaviour\": \"commute\", \"state\": \"travel\", \"seconds\": 3.5, \"settled\": true}}]}");
        GIANT_CHECK(commuter == 4);
        r = run("load_game", {{"slot", "errands"}, {"wait", true}});
        GIANT_CHECK(r.ok);
        frame();
        frame();
        GIANT_CHECK(in(commuter) == "travel");
        for (int i = 0; i < 6; ++i) frame();
        GIANT_CHECK(in(commuter) == "travel" && told(commuter)["state"]["seconds"].get<double>() >= 3.5);
        GIANT_CHECK(travel.trip(commuter) != nullptr && travel.trip(commuter)->place == "mill");
    }
    std::error_code error;
    std::filesystem::remove_all(folder, error);
}

GIANT_TEST("game saves: a lake play left in a crater is saved with it and left again on loading, once its "
           "ground is in and the simulation runs; never in the world's files") {
    const std::filesystem::path folder = fresh_folder();
    {
        PhysicsState physics;
        WorldStreaming streaming;
        GameSaves saves;
        EditorState state;
        state.physics = &physics;
        state.world = &streaming;
        state.saves = &saves;
        FarGround far_ground(nullptr); // (the game's ground is the far ground's to show too: 7b)
        state.far_ground = &far_ground;
        ai::CommandRegistry commands;
        register_scene_commands(commands, state);
        register_physics_commands(commands, state);
        register_save_commands(commands, state);
        const auto run = [&](const char* name, const Json& args = Json::object()) {
            return commands.execute(name, args, {});
        };
        world::Scene& scene = state.scene;
        scene.terrain.set_samples(16);
        for (i32 x = 0; x <= 2; ++x) scene.terrain.set({x, 0}, world::Terrain::Heights(256, 1.0f));
        GIANT_CHECK(streaming.create(folder, scene, state.scene_generation, {}).error.empty());
        const std::map<std::string, std::string> files = world_files(folder);
        const auto frame = [&] {
            physics.update(scene, scene.take_changes(), 1.0 / 60.0);
            saves.update(state, 1.0 / 60.0);
        };
        const auto has_lake = [&] {
            return std::ranges::any_of(scene.water, [](const world::Water& w) { return w.name == "crater lake"; });
        };
        frame();
        GIANT_CHECK(run("simulate", {{"on", true}}).ok);
        world::Dent crater;
        crater.radius = 6.0;
        crater.depth = 2.0f;
        GIANT_CHECK(physics.dent(scene, crater, {32.0, 1.0, 32.0}) == 1);
        world::Water lake;
        lake.name = "crater lake";
        lake.kind = world::WaterKind::lake;
        lake.level = 0.4f;
        lake.turbidity = 0.7f;
        lake.outline = {{28.0, 28.0}, {36.0, 28.0}, {36.0, 36.0}, {28.0, 36.0}};
        physics.leave_water(scene, {lake});
        GIANT_CHECK(has_lake() && physics.water_left().size() == 1);
        ai::CommandResult r = run("save_game", {{"slot", "pond"}, {"wait", true}});
        GIANT_CHECK(r.ok);
        GIANT_CHECK(world_files(folder) == files);
        // Stopped: the lake goes with its crater.
        GIANT_CHECK(run("simulate", {{"on", false}}).ok);
        frame();
        GIANT_CHECK(!has_lake());
        // Loaded: simulating again as it was, the crater pressed in, then the lake left on it as it stood.
        r = run("load_game", {{"slot", "pond"}, {"wait", true}});
        GIANT_CHECK(r.ok);
        for (int n = 0; n < 8; ++n) frame();
        GIANT_CHECK(physics.simulating() && physics.game_ground().tiles() == 1 && saves.water_waiting() == 0);
        GIANT_CHECK(far_ground.game_cells() == 1);
        GIANT_CHECK(has_lake() && physics.water_left().size() == 1);
        if (has_lake()) {
            const world::Water& back = *std::ranges::find_if(scene.water, [](const world::Water& w) { return w.name == "crater lake"; });
            GIANT_CHECK(back.level == 0.4f && back.turbidity == 0.7f && back.outline == lake.outline);
        }
        // Saved again from there: still one lake in it; the world's files never.
        r = run("save_game", {{"slot", "pond"}, {"wait", true}});
        GIANT_CHECK(r.ok && world_files(folder) == files);
        r = run("save_world");
        GIANT_CHECK(r.ok && world_files(folder) == files);
        // Closed: gone with the game's ground.
        GIANT_CHECK(run("close_game").ok);
        frame();
        GIANT_CHECK(!has_lake() && saves.water_waiting() == 0 && far_ground.game_cells() == 0);
        // Its tile not in the scene yet: the lake waits for its crater.
        GIANT_CHECK(run("simulate", {{"on", false}}).ok);
        frame();
        std::optional<world::Terrain::Heights> gone = scene.terrain.remove({0, 0});
        r = run("load_game", {{"slot", "pond"}, {"wait", true}});
        GIANT_CHECK(r.ok);
        for (int n = 0; n < 4; ++n) frame();
        GIANT_CHECK(saves.water_waiting() == 1 && !has_lake() && far_ground.game_cells() == 1);
        scene.terrain.set({0, 0}, std::move(*gone));
        for (int n = 0; n < 4; ++n) frame();
        GIANT_CHECK(saves.water_waiting() == 0 && has_lake());
        // Stopped in the loaded game: the lake goes with what the simulation left and waits
        // (its crater is the game's and stays); simulating again it is left again, and saved.
        GIANT_CHECK(run("simulate", {{"on", false}}).ok);
        frame();
        GIANT_CHECK(!has_lake() && saves.water_waiting() == 1 && physics.game_ground().tiles() == 1);
        r = run("save_game", {{"slot", "stopped"}, {"wait", true}});
        GIANT_CHECK(r.ok);
        GIANT_CHECK(run("simulate", {{"on", true}}).ok);
        for (int n = 0; n < 4; ++n) frame();
        GIANT_CHECK(has_lake() && saves.water_waiting() == 0 && physics.water_left().size() == 1);
        // A lake play leaves on the game's ground since, and one off it under the loaded one's
        // name once that is taken: closing takes those on the game's ground with it.
        world::Water later = lake;
        later.name = "later lake";
        later.outline = {{40.0, 40.0}, {44.0, 40.0}, {44.0, 44.0}, {40.0, 44.0}};
        world::Water far = lake;
        far.name = "far lake";
        far.outline = {{150.0, 28.0}, {158.0, 28.0}, {158.0, 36.0}, {150.0, 36.0}};
        physics.leave_water(scene, {later, far});
        GIANT_CHECK(physics.water_left().size() == 3);
        // (Saved running: each lake once.)
        r = run("save_game", {{"slot", "three"}, {"wait", true}});
        GIANT_CHECK(r.ok);
        GIANT_CHECK(run("close_game").ok);
        frame();
        GIANT_CHECK(!has_lake() && physics.water_left().size() == 1 && scene.water.size() == 1 &&
                    scene.water[0].name == "far lake");
        // (Stopped: the simulation's own goes too.)
        GIANT_CHECK(run("simulate", {{"on", false}}).ok);
        frame();
        GIANT_CHECK(scene.water.empty());
        r = run("load_game", {{"slot", "three"}, {"wait", true}});
        GIANT_CHECK(r.ok);
        for (int n = 0; n < 8; ++n) frame();
        GIANT_CHECK(scene.water.size() == 3 && has_lake() && saves.water_waiting() == 0);
        // Stopped and started with no frame between, the saves looked at before the physics (as
        // the editor's frame has them): left again under their own names, each once.
        GIANT_CHECK(run("simulate", {{"on", false}}).ok);
        GIANT_CHECK(run("simulate", {{"on", true}}).ok);
        for (int n = 0; n < 4; ++n) {
            saves.update(state, 1.0 / 60.0);
            physics.update(scene, scene.take_changes(), 1.0 / 60.0);
        }
        GIANT_CHECK(scene.water.size() == 3 && has_lake() && saves.water_waiting() == 0);
        GIANT_CHECK(run("close_game").ok);
        frame();
        GIANT_CHECK(run("simulate", {{"on", false}}).ok);
        frame();
        GIANT_CHECK(run("simulate", {{"on", true}}).ok);
        frame();
        GIANT_CHECK(!has_lake() && physics.water_left().empty() && scene.water.empty());
        // Saved over with no lake left: the slot's old lake is not kept (a load puts none back).
        r = run("save_game", {{"slot", "pond"}, {"wait", true}});
        GIANT_CHECK(r.ok);
        r = run("load_game", {{"slot", "pond"}, {"wait", true}});
        GIANT_CHECK(r.ok);
        for (int n = 0; n < 8; ++n) frame();
        GIANT_CHECK(!has_lake() && saves.water_waiting() == 0 && scene.water.empty());
        // The game saved while stopped holds its lake; a lake of that name in the scene by
        // then (the world's own) keeps its name and the loaded one takes a free one.
        GIANT_CHECK(run("close_game").ok);
        world::Water own = lake;
        own.outline = {{100.0, 28.0}, {108.0, 28.0}, {108.0, 36.0}, {100.0, 36.0}};
        scene.water.push_back(own);
        r = run("load_game", {{"slot", "stopped"}, {"wait", true}});
        GIANT_CHECK(r.ok);
        GIANT_CHECK(run("simulate", {{"on", true}}).ok);
        for (int n = 0; n < 8; ++n) frame();
        const auto named = [&](const char* name) {
            return std::ranges::count_if(scene.water, [&](const world::Water& w) { return w.name == name; });
        };
        GIANT_CHECK(saves.water_waiting() == 0 && named("crater lake") == 1 && named("crater lake 2") == 1);
        GIANT_CHECK(run("close_game").ok);
        frame();
        GIANT_CHECK(named("crater lake") == 1 && named("crater lake 2") == 0);
    }
    std::error_code error;
    std::filesystem::remove_all(folder, error);
}

GIANT_TEST("game saves: each weather zone's ground is kept; one a save does not have starts again") {
    const std::filesystem::path folder = fresh_folder();
    {
        PhysicsState physics;
        WeatherState weather;
        WorldStreaming streaming;
        GameSaves saves;
        EditorState state;
        state.physics = &physics;
        state.weather = &weather;
        state.world = &streaming;
        state.saves = &saves;
        ai::CommandRegistry commands;
        register_scene_commands(commands, state);
        register_physics_commands(commands, state);
        register_save_commands(commands, state);
        register_weather_commands(commands, state);
        register_weather_zone_commands(commands, state);
        const auto run = [&](const char* name, const Json& args = Json::object()) { return commands.execute(name, args, {}); };
        const auto settle = [&](int frames) {
            for (int i = 0; i < frames; ++i) {
                saves.update(state, 1.0 / 60.0);
                weather.update(saves.weather() != nullptr ? *saves.weather() : state.scene.weather, 1.0 / 60.0, state.camera.position,
                               state.scene_generation, state.scene.weather_zones, saves.weather_zones_on(state.scene));
            }
        };
        GIANT_CHECK(run("set_weather", {{"preset", "fair"}}).ok);
        GIANT_CHECK(run("set_weather_zone", {{"name", "pass"}, {"preset", "snow"}, {"snow_cover", 0}, {"x", 5000}, {"z", 0}}).ok);
        GIANT_CHECK(streaming.create(folder, state.scene, state.scene_generation, {}).error.empty());
        settle(2);
        weather.set_ground({0.25f, 0.0f, 0.0f});
        weather.set_zone_ground("pass", {0.0f, 0.75f, 0.5f});
        auto r = run("save_game", {{"slot", "one"}, {"wait", true}});
        GIANT_CHECK(r.ok && r.value["error"] == "");
        // Play goes on: all of it changes, another zone is made and snowed in; then the game is loaded.
        GIANT_CHECK(run("set_weather_zone", {{"name", "late"}, {"preset", "snow"}, {"snow_cover", 0}, {"x", -5000}, {"z", 0}}).ok);
        settle(1);
        weather.set_ground({1.0f, 1.0f, 1.0f});
        weather.set_zone_ground("pass", {});
        weather.set_zone_ground("late", {0.0f, 1.0f, 1.0f});
        GIANT_CHECK(run("load_game", {{"slot", "one"}, {"wait", true}}).ok);
        settle(5);
        GIANT_CHECK(weather.zones().size() == 2);
        if (weather.zones().size() == 2) {
            const world::Ground pass = weather.zones()[0].ground, late = weather.zones()[1].ground;
            GIANT_CHECK(std::abs(pass.snow_cover - 0.75f) < 0.01f && std::abs(pass.ice - 0.5f) < 0.01f);
            GIANT_CHECK(late.snow_cover < 0.01f);
        }
        GIANT_CHECK(std::abs(weather.scene_ground().wetness - 0.25f) < 0.01f && weather.scene_ground().snow_cover < 0.01f);
        // Saved with the same weather everywhere (a game's setting): so after a load, until told otherwise, the
        // scene's own switch left alone; a save with the zones there has them there.
        GIANT_CHECK(run("use_weather_zones", {{"on", false}}).ok);
        r = run("save_game", {{"slot", "everywhere"}, {"wait", true}});
        GIANT_CHECK(r.ok && r.value["error"] == "" && run("use_weather_zones", {{"on", true}}).ok);
        settle(1);
        GIANT_CHECK(weather.zones_share() == 1.0f);
        GIANT_CHECK(run("load_game", {{"slot", "everywhere"}, {"wait", true}}).ok);
        settle(5);
        GIANT_CHECK(weather.zones_share() == 0.0f && !state.scene.weather_everywhere && run("get_weather_zones").value["on"] == false);
        // The scene's own switch changed (an undo of the last command, then a redo): it shows again.
        GIANT_CHECK(run("undo").ok && state.scene.weather_everywhere);
        settle(1);
        GIANT_CHECK(weather.zones_share() == 0.0f && run("redo").ok);
        settle(1);
        GIANT_CHECK(weather.zones_share() == 1.0f);
        // Loaded while the zones are on their way out: as the save has it at once.
        GIANT_CHECK(run("use_weather_zones", {{"on", false}, {"over_seconds", 600}}).ok);
        settle(2);
        GIANT_CHECK(weather.zones_share() > 0.9f && run("load_game", {{"slot", "everywhere"}, {"wait", true}}).ok);
        settle(2);
        GIANT_CHECK(weather.zones_share() == 0.0f);
        GIANT_CHECK(run("use_weather_zones", {{"on", true}}).ok);
        settle(1);
        GIANT_CHECK(weather.zones_share() == 1.0f);
        GIANT_CHECK(run("load_game", {{"slot", "everywhere"}, {"wait", true}}).ok && run("load_game", {{"slot", "one"}, {"wait", true}}).ok);
        settle(5);
        GIANT_CHECK(weather.zones_share() == 1.0f && saves.weather_zones_on(state.scene));
        // A save's zone since removed is no matter.
        GIANT_CHECK(run("remove_weather_zone", {{"all", true}}).ok);
        GIANT_CHECK(run("load_game", {{"slot", "one"}, {"wait", true}}).ok);
        settle(5);
        GIANT_CHECK(weather.zones().empty() && weather.shown().has_value());
        // Brought back by an undo it has the ground it was saved with.
        GIANT_CHECK(run("undo").ok);
        settle(1);
        GIANT_CHECK(!weather.zones().empty() && std::abs(weather.zones()[0].ground.snow_cover - 0.75f) < 0.01f);
    }
    std::error_code ignored;
    std::filesystem::remove_all(folder, ignored);
}
