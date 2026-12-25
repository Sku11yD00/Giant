// The asset browser's list of files (asset_index.h) and its commands.
#include "../src/asset_index.h"
#include "../src/editor_commands.h"

#include "giant_test.h"

#include "giant/core/text.h"

#include <filesystem>
#include <fstream>
#include <chrono>
#include <random>
#include <thread>

using namespace giant;
using namespace giant::editor;
using ai::Json;

namespace {

// A folder of this run's own (two build trees may test at once), filled with files.
std::filesystem::path asset_folder() {
    namespace fs = std::filesystem;
    const fs::path dir = fs::temp_directory_path() / ("giant_asset_tests_" + std::to_string(std::random_device{}()));
    fs::create_directories(dir);
    const auto file = [&dir](const char* path, const char* text = "x") {
        // As UTF-8 on every system (a plain char path is the code page on Windows).
        const fs::path at = dir / path_from_utf8(path);
        fs::create_directories(at.parent_path());
        std::ofstream(at) << text;
    };
    file("assets/trees/Oak.GLB", "0123456789");
    file("assets/trees/pine.gltf");
    file("assets/trees/bark.png");
    file("assets/rocks/boulder.fbx");
    file("assets/notes.txt");                 // no kind: not listed
    file("sounds/wind.wav");
    file("scripts/Door.cs");
    file("worlds/valley/world.json", "{}");   // a world: one asset, not looked into
    file("worlds/valley/cells/0_0.json", "{}");
    file("build/dev/model.glb");              // a build tree: skipped
    file("giant_cache/textures/a.png");       // a cache: skipped
    file("screenshots/shot_1.png");           // the screenshot command's output: skipped
    file(".git/thing.json");                  // a dot folder: skipped
    file("assets/\xe6\xa0\x91/leaf.png");       // a folder named in Chinese (UTF-8)
    return dir;
}

std::vector<std::string> paths(const AssetIndex& index, const std::vector<u32>& found) {
    std::vector<std::string> out;
    for (const u32 i : found) out.push_back(index.entries[i].path);
    return out;
}

bool has(const std::vector<std::string>& v, const char* s) { return std::find(v.begin(), v.end(), s) != v.end(); }

} // namespace

GIANT_TEST("asset types: a new kind is one add; names and file endings are each one kind's") {
    AssetTypes types = default_asset_types();
    GIANT_CHECK(types.find("model") != nullptr && types.find("world") != nullptr);
    GIANT_CHECK(types.for_file("tree.GLB") == types.for_file("x.glb"));
    GIANT_CHECK(types.all()[*types.for_file("a.png")].name == "texture");
    GIANT_CHECK(!types.for_file("readme.txt") && !types.for_file("noending") && !types.for_file(".glb"));
    GIANT_CHECK(!types.add({"model", "Again", "", {".abc"}, 0, "", "", "", "", nullptr, nullptr, false}));          // its name is taken
    GIANT_CHECK(!types.add({"other", "Other", "", {".glb"}, 0, "", "", "", "", nullptr, nullptr, false}));          // its ending is taken
    GIANT_CHECK(!types.add({"bad", "Bad", "", {"abc"}, 0, "", "", "", "", nullptr, nullptr, false}));               // not an ending
    GIANT_CHECK(types.add({"material", "Material", "MAT", {".GMAT"}, 0, "", "", "", "", nullptr, nullptr, false}));
    GIANT_CHECK(types.all()[*types.for_file("stone.gmat")].name == "material");
}

GIANT_TEST("asset index: files by folder and kind, worlds as one, build trees and caches skipped") {
    const std::filesystem::path dir = asset_folder();
    const AssetTypes types = default_asset_types();
    const AssetIndex index = scan_assets(dir, types);
    std::vector<std::string> all;
    for (const AssetEntry& e : index.entries) all.push_back(e.path);
    GIANT_CHECK(all.size() == 8);
    GIANT_CHECK(has(all, "assets/trees/Oak.GLB") && has(all, "assets/rocks/boulder.fbx") && has(all, "sounds/wind.wav"));
    GIANT_CHECK(has(all, "worlds/valley") && !has(all, "worlds/valley/cells/0_0.json"));
    GIANT_CHECK(!has(all, "build/dev/model.glb") && !has(all, "giant_cache/textures/a.png") && !has(all, ".git/thing.json"));
    GIANT_CHECK(!has(all, "screenshots/shot_1.png"));
    GIANT_CHECK(!has(all, "assets/notes.txt"));
    const std::optional<u32> trees = index.find_folder("assets/trees");
    GIANT_CHECK(trees && index.folders[*trees].assets == 3 && index.folders[0].assets == 8);
    GIANT_CHECK(index.folders[*index.find_folder("assets")].assets == 5);
    GIANT_CHECK(has(all, "assets/\xe6\xa0\x91/leaf.png"));
    GIANT_CHECK(!index.find_folder("build") && !index.find_folder("worlds/valley"));
    for (const AssetEntry& e : index.entries) {
        if (e.name() == "Oak.GLB") GIANT_CHECK(e.bytes == 10 && index.types[e.type].name == "model");
    }

    AssetQuery q;
    q.folder = "assets/";
    GIANT_CHECK(paths(index, index.query(q)).size() == 5);
    q.below = false;
    GIANT_CHECK(index.query(q).empty()); // nothing right in it
    q.folder = "assets/trees";
    GIANT_CHECK(index.query(q).size() == 3); // right in it
    q.folder = "assets";
    q.below = true;
    q.type = "model";
    GIANT_CHECK(paths(index, index.query(q)).size() == 3);
    q.folder = "";
    q.type = "";
    q.search = "OAK\ttrees";
    GIANT_CHECK(paths(index, index.query(q)) == std::vector<std::string>{"assets/trees/Oak.GLB"});
    q.search = "oak rocks";
    GIANT_CHECK(index.query(q).empty());
    q.search = "";
    q.type = "nothing";
    GIANT_CHECK(index.query(q).empty());
    q.type = "";
    q.folder = "assets/tre"; // not a folder: not a prefix of one either
    GIANT_CHECK(index.query(q).empty());

    // The same files again: the same list.
    GIANT_CHECK(scan_assets(dir, types).same_files(index));
    std::ofstream(dir / "assets/trees/birch.glb") << "y";
    GIANT_CHECK(!scan_assets(dir, types).same_files(index));
    std::filesystem::remove_all(dir);
}

GIANT_TEST("asset commands: list, search and look again; the scanner swaps in a new list only when the files change") {
    const std::filesystem::path dir = asset_folder();
    std::error_code error;
    const std::filesystem::path was = std::filesystem::current_path();
    std::filesystem::current_path(dir, error);
    GIANT_CHECK(!error);
    {
        AssetScanner scanner(default_asset_types());
        ai::CommandRegistry commands;
        EditorState state;
        register_asset_commands(commands, state);
        GIANT_CHECK(!commands.execute("list_assets").ok); // no browser here
        state.assets = &scanner;
        ai::CommandResult r = commands.execute("list_asset_types");
        GIANT_CHECK(r.ok && r.value["types"].size() == 7 && r.value["types"][0]["command"] == "create_entity");
        r = commands.execute("rescan_assets", {{"wait", true}});
        GIANT_CHECK(r.ok && r.value["assets"] == 8 && r.value["scanning"] == false);
        const u64 version = scanner.version();
        r = commands.execute("list_assets", {{"search", "wind"}});
        GIANT_CHECK(r.ok && r.value["total"] == 1 && r.value["assets"][0]["path"] == "sounds/wind.wav" &&
                    r.value["assets"][0]["type"] == "sound");
        r = commands.execute("list_assets", {{"folder", "assets"}, {"limit", 2}, {"offset", 1}});
        GIANT_CHECK(r.ok && r.value["total"] == 5 && r.value["assets"].size() == 2 && r.value["folders"].size() == 3);
        GIANT_CHECK(!commands.execute("list_assets", {{"type", "nothing"}}).ok);
        GIANT_CHECK(!commands.execute("list_assets", {{"folder", "missing"}}).ok);
        GIANT_CHECK(!commands.can_undo()); // looking changes nothing
        // Nothing new: the same list stays.
        GIANT_CHECK(commands.execute("rescan_assets", {{"wait", true}}).ok);
        GIANT_CHECK(scanner.version() == version);
        std::ofstream("assets/rocks/cliff.glb") << "z";
        GIANT_CHECK(commands.execute("rescan_assets", {{"wait", true}}).ok);
        GIANT_CHECK(scanner.version() == version + 1 && scanner.index().entries.size() == 9);
        // Many asked at once: only the last runs, and it lands.
        for (int i = 0; i < 5; ++i) scanner.rescan(dir);
        scanner.finish();
        (void)scanner.poll();
        GIANT_CHECK(!scanner.scanning() && scanner.index().entries.size() == 9);
        GIANT_CHECK(!scanner.add_type({"late", "Late", "", {".late"}, 0, "", "", "", "", nullptr, nullptr, false})); // after the first look

        // What the panel shows, set by command: folder, words, kind, the picked one.
        r = commands.execute("show_assets", {{"folder", "assets/trees/"}, {"search", "oak"}, {"type", "model"}, {"select", "assets/trees/Oak.GLB"}});
        GIANT_CHECK(r.ok && state.asset_view.query.folder == "assets/trees" && state.asset_view.query.search == "oak" &&
                    state.asset_view.selected == "assets/trees/Oak.GLB");
        GIANT_CHECK(!commands.execute("show_assets", {{"folder", "nowhere"}}).ok);
        GIANT_CHECK(!commands.execute("show_assets", {{"type", "nothing"}}).ok);
        GIANT_CHECK(state.asset_view.query.folder == "assets/trees"); // a refused one changes nothing
        GIANT_CHECK(commands.execute("show_assets", {{"search", ""}}).ok && state.asset_view.query.type == "model");

        // A search on the worker: its answer comes with the list it indexes.
        scanner.ask(state.asset_view.query);
        for (int i = 0; i < 2000 && (scanner.searching() || scanner.answer() == nullptr); ++i) {
            (void)scanner.poll();
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        (void)scanner.poll();
        const AssetAnswer* answer = scanner.answer();
        GIANT_CHECK(answer != nullptr && answer->query == state.asset_view.query && answer->found.size() == 2);
        if (answer != nullptr) {
            for (const u32 i : answer->found) GIANT_CHECK(answer->index->entries[i].path.rfind("assets/trees/", 0) == 0);
        }
    }
    std::filesystem::current_path(was, error);
    std::filesystem::remove_all(dir);
}

GIANT_TEST("asset index: double-clicking runs the kind's command; limits stop a scan; linked folders are not followed") {
    const AssetTypes types = default_asset_types();
    const std::optional<AssetUse> place = asset_use(*types.find("model"), "assets/oak.glb", DVec3{1.0, 2.0, 3.0});
    GIANT_CHECK(place && place->command == "create_entity" && place->args["mesh"] == "assets/oak.glb" &&
                place->args["shape"] == "mesh" && place->args["position"][2] == 3.0);
    const std::optional<AssetUse> open = asset_use(*types.find("world"), "worlds/valley", DVec3{});
    GIANT_CHECK(open && open->command == "open_world" && open->args["folder"] == "worlds/valley");
    GIANT_CHECK(!asset_use(*types.find("texture"), "a.png", DVec3{}));

    const std::filesystem::path dir = asset_folder();
    AssetLimits few;
    few.assets = 3;
    const AssetIndex cut = scan_assets(dir, types, few);
    GIANT_CHECK(cut.truncated && cut.entries.size() == 3);
    few = {};
    few.folders = 2;
    GIANT_CHECK(scan_assets(dir, types, few).truncated);
    std::error_code error;
    std::filesystem::create_directory_symlink(dir / "assets", dir / "linked", error);
    if (!error) {
        const AssetIndex index = scan_assets(dir, types);
        GIANT_CHECK(!index.find_folder("linked") && index.entries.size() == 8);
    }
    std::atomic<bool> stop{true};
    GIANT_CHECK(scan_assets(dir, types, {}, &stop).entries.empty());
    std::filesystem::remove_all(dir);
}
