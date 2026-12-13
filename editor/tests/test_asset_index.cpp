// The asset browser's list of files (asset_index.h) and its commands.
#include "../src/asset_index.h"
#include "../src/editor_commands.h"

#include "giant_test.h"

#include <filesystem>
#include <fstream>
#include <random>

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
        fs::create_directories((dir / path).parent_path());
        std::ofstream(dir / path) << text;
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
    file(".git/thing.json");                  // a dot folder: skipped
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
    GIANT_CHECK(!types.add({"model", "Again", "", {".abc"}, 0, AssetAction::none, ""}));          // its name is taken
    GIANT_CHECK(!types.add({"other", "Other", "", {".glb"}, 0, AssetAction::none, ""}));          // its ending is taken
    GIANT_CHECK(!types.add({"bad", "Bad", "", {"abc"}, 0, AssetAction::none, ""}));               // not an ending
    GIANT_CHECK(types.add({"material", "Material", "MAT", {".GMAT"}, 0, AssetAction::none, ""}));
    GIANT_CHECK(types.all()[*types.for_file("stone.gmat")].name == "material");
}

GIANT_TEST("asset index: files by folder and kind, worlds as one, build trees and caches skipped") {
    const std::filesystem::path dir = asset_folder();
    const AssetTypes types = default_asset_types();
    const AssetIndex index = scan_assets(dir, types);
    std::vector<std::string> all;
    for (const AssetEntry& e : index.entries) all.push_back(e.path);
    GIANT_CHECK(all.size() == 7);
    GIANT_CHECK(has(all, "assets/trees/Oak.GLB") && has(all, "assets/rocks/boulder.fbx") && has(all, "sounds/wind.wav"));
    GIANT_CHECK(has(all, "worlds/valley") && !has(all, "worlds/valley/cells/0_0.json"));
    GIANT_CHECK(!has(all, "build/dev/model.glb") && !has(all, "giant_cache/textures/a.png") && !has(all, ".git/thing.json"));
    GIANT_CHECK(!has(all, "assets/notes.txt"));
    const std::optional<u32> trees = index.find_folder("assets/trees");
    GIANT_CHECK(trees && index.folders[*trees].assets == 3 && index.folders[0].assets == 7);
    GIANT_CHECK(index.folders[*index.find_folder("assets")].assets == 4);
    GIANT_CHECK(!index.find_folder("build") && !index.find_folder("worlds/valley"));
    for (const AssetEntry& e : index.entries) {
        if (e.name == "Oak.GLB") GIANT_CHECK(e.bytes == 10 && index.types[e.type].name == "model");
    }

    AssetQuery q;
    q.folder = "assets";
    GIANT_CHECK(paths(index, index.query(q)).size() == 4);
    q.below = false;
    GIANT_CHECK(index.query(q).empty()); // nothing right in it
    q.below = true;
    q.type = "model";
    GIANT_CHECK(paths(index, index.query(q)).size() == 3);
    q.folder = "";
    q.type = "";
    q.search = "oak TREES";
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
        GIANT_CHECK(r.ok && r.value["types"].size() == 6 && r.value["types"][0]["action"] == "place");
        r = commands.execute("rescan_assets", {{"wait", true}});
        GIANT_CHECK(r.ok && r.value["assets"] == 7 && r.value["scanning"] == false);
        const u64 version = scanner.version();
        r = commands.execute("list_assets", {{"search", "wind"}});
        GIANT_CHECK(r.ok && r.value["total"] == 1 && r.value["assets"][0]["path"] == "sounds/wind.wav" &&
                    r.value["assets"][0]["type"] == "sound");
        r = commands.execute("list_assets", {{"folder", "assets"}, {"limit", 2}, {"offset", 1}});
        GIANT_CHECK(r.ok && r.value["total"] == 4 && r.value["assets"].size() == 2 && r.value["folders"].size() == 2);
        GIANT_CHECK(!commands.execute("list_assets", {{"type", "nothing"}}).ok);
        GIANT_CHECK(!commands.execute("list_assets", {{"folder", "missing"}}).ok);
        GIANT_CHECK(!commands.can_undo()); // looking changes nothing
        // Nothing new: the same list stays.
        GIANT_CHECK(commands.execute("rescan_assets", {{"wait", true}}).ok);
        GIANT_CHECK(scanner.version() == version);
        std::ofstream("assets/rocks/cliff.glb") << "z";
        GIANT_CHECK(commands.execute("rescan_assets", {{"wait", true}}).ok);
        GIANT_CHECK(scanner.version() == version + 1 && scanner.index().entries.size() == 8);
        // Many asked at once: only the last runs, and it lands.
        for (int i = 0; i < 5; ++i) scanner.rescan(dir);
        scanner.finish();
        (void)scanner.poll();
        GIANT_CHECK(!scanner.scanning() && scanner.index().entries.size() == 8);
    }
    std::filesystem::current_path(was, error);
    std::filesystem::remove_all(dir);
}
