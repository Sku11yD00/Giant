// Bringing assets in from an Unreal project (unreal_import.h) without Unreal: a Python script of the test's own stands
// in for the exporter, so what is started, stopped, read back and shown is the editor's.
#include "../src/asset_files.h"
#include "../src/asset_index.h"
#include "../src/editor_commands.h"
#include "../src/unreal_import.h"

#include "giant_test.h"
#include "giant/core/text.h"

#include <chrono>
#include <filesystem>
#include <fstream>
#include <random>
#include <string>
#include <thread>

using namespace giant;
using namespace giant::editor;
using ai::Json;
namespace fs = std::filesystem;

namespace {

void write(const fs::path& file, const std::string& text) {
    fs::create_directories(file.parent_path());
    std::ofstream(file, std::ios::binary) << text;
}

// A working folder of its own with a small Unreal project beside it (put back after).
struct Bench {
    fs::path was = fs::current_path();
    fs::path dir = fs::temp_directory_path() / ("giant_unreal_import_" + std::to_string(std::random_device{}()));
    fs::path script = dir / "tools" / "giant_export.py";
    std::string project;
    AssetScanner scanner{default_asset_types()};
    UnrealImport unreal{script};
    ai::CommandRegistry commands;
    EditorState state;
    Bench() {
        fs::create_directories(dir / "work");
        fs::current_path(dir / "work");
        project = path_to_utf8(dir / "My Pack \xc3\xa9" / "My Pack.uproject");
        const fs::path content = path_from_utf8(project).parent_path() / "Content";
        write(path_from_utf8(project), "{\"EngineAssociation\": \"5.8\"}");
        for (const char* f : {"Trees/Meshes/SM_Oak.uasset", "Trees/Meshes/SM_Elm.uasset", "Trees/Textures/T_Bark.UASSET", "Trees Old/SM_Old.uasset",
                              "Trees/A/B/C/D/SM_Deep.uasset", "Maps/World.umap", "Collections/x.uasset", "__ExternalActors__/Maps/y.uasset", "Loose.uasset"}) {
            write(content / f, "x");
        }
        state.assets = &scanner;
        state.unreal = &unreal;
        register_unreal_commands(commands, state);
    }
    ~Bench() {
        unreal.stop();
        unreal.finish();
        scanner.finish();
        fs::current_path(was);
        std::error_code ec;
        fs::remove_all(dir, ec);
    }
    ai::CommandResult run(const std::string& name, const Json& args = Json::object()) { return commands.execute(name, args); }
};

// Writes what the exporter would, saying its arguments back as a problem.
constexpr const char* k_exporter = R"(import json, os, sys
out = sys.argv[sys.argv.index("--out") + 1]
for name in ("SM_Oak.glb", "SM_Leaf.glb", "SM_Rock.glb", "T_Bark.png"):
    open(os.path.join(out, name), "w").close()
with open(os.path.join(out, "SM_Oak.assembly"), "w") as f:
    f.write("giant_assembly 1\npart wood0 SM_Oak.glb Bark\npart leaf SM_Leaf.glb Leaf\n")
meshes = [{"file": "SM_Oak.glb", "ok": True, "assembly": {"file": "SM_Oak.assembly"}}, {"file": "SM_Leaf.glb", "ok": True},
          {"file": "SM_Rock.glb", "ok": True}, {"file": "SM_Lost.glb", "ok": False}]
with open(os.path.join(out, "export.json"), "w") as f:
    json.dump({"meshes": meshes, "textures": [{"ok": True}, {"ok": False}], "errors": [" ".join(sys.argv[1:4])], "done": True}, f)
)";

} // namespace

GIANT_TEST("unreal import: the projects opened lately are read from Unreal's settings, 4's and 5's") {
    const std::string ini = "[/Script/UnrealEd.EditorSettings]\r\n"
                            "RecentlyOpenedProjectFiles=(ProjectName=\"D:/Unreal Projects/A/A.uproject\",LastOpenTime=2026.12.23-03.10.00)\r\n"
                            "RecentlyOpenedProjectFiles=(ProjectName=\"d:/unreal projects/a/A.uproject\",LastOpenTime=2026.12.20-03.10.00)\r\n"
                            "+RecentlyOpenedProjectFiles=C:\\Old\\B.uproject\r\n"
                            "RecentlyOpenedProjectFiles=\r\nCreatedProjectPaths=D:/C.uproject\r\n";
    const std::vector<std::string> found = unreal_projects_in(ini);
    GIANT_CHECK(found.size() == 2 && found[0] == "D:/Unreal Projects/A/A.uproject" && found[1] == "C:/Old/B.uproject");
    GIANT_CHECK(unreal_projects_in("").empty());
}

GIANT_TEST("unreal import: a project's folders are listed with what is under them, Unreal's own left out") {
    Bench b;
    const UnrealContent c = read_unreal_content(b.project);
    GIANT_CHECK(c.error.empty() && !c.cut_short);
    const std::vector<UnrealFolder> want{{"/Game/", 6, 0},          {"/Game/Trees/", 4, 1},      {"/Game/Trees/A/", 1, 2}, {"/Game/Trees/A/B/", 1, 3},
                                         {"/Game/Trees/A/B/C/", 1, 4}, {"/Game/Trees/Meshes/", 2, 2}, {"/Game/Trees/Textures/", 1, 2},
                                         {"/Game/Trees Old/", 1, 1}};
    GIANT_CHECK(c.folders == want);
    GIANT_CHECK(!read_unreal_content("nowhere/x.uproject").error.empty() && !read_unreal_content(path_to_utf8(b.dir)).error.empty());
    // On a worker, and only the one asked for last is kept.
    b.unreal.look_at("nowhere/x.uproject");
    b.unreal.look_at(b.project);
    b.unreal.finish();
    GIANT_CHECK(b.unreal.content() != nullptr && b.unreal.content()->project == b.project && b.unreal.content()->folders == want);
}

GIANT_TEST("unreal import: what the exporter wrote is told and shown, a tree's parts not by themselves") {
    Bench b;
    write(b.script, k_exporter);
    const ai::CommandResult r = b.run("import_unreal", {{"project", b.project}, {"paths", {"/Game/Trees/", "/Game/Trees Old/"}}, {"wait", true}});
    GIANT_CHECK(r.ok);
    if (!r.ok) return;
    GIANT_CHECK(r.value["files"] == Json({"assets/unreal/My_Pack/SM_Oak.assembly", "assets/unreal/My_Pack/SM_Rock.glb"}));
    GIANT_CHECK(r.value["textures"] == 1 && r.value["problems"].size() == 1);
    GIANT_CHECK(r.value["problems"][0] == b.project + " /Game/Trees/ /Game/Trees Old/"); // whole, spaces and accents too
    GIANT_CHECK(b.state.asset_view.query.folder == "assets/unreal/My_Pack" && b.state.asset_view.selected == "assets/unreal/My_Pack/SM_Oak.assembly");
    GIANT_CHECK(b.run("unreal_import_status").value["report"]["files"].size() == 2);
    // The same project keeps its folder; another of the same name has its own, and never this one.
    const std::string other = path_to_utf8(b.dir / "Elsewhere" / "My Pack.uproject");
    write(path_from_utf8(other), "{}");
    GIANT_CHECK(unreal_folder_for(b.project) == "assets/unreal/My_Pack" && unreal_folder_for(other) == "assets/unreal/My_Pack_2");
    GIANT_CHECK(!b.run("import_unreal", {{"project", other}, {"paths", {"/Game/A/"}}, {"folder", "assets/unreal/My_Pack"}}).ok);
    // The lists are read on a worker: asked again once there.
    GIANT_CHECK(b.run("list_unreal_folders", {{"project", b.project}}).value["looking"] == true);
    b.unreal.finish();
    GIANT_CHECK(b.run("list_unreal_folders", {{"project", b.project}}).value["folders"].size() == 8);
}

GIANT_TEST("unreal import: a failure says the exporter's last words, a stop ends it, one at a time") {
    Bench b;
    const Json ask{{"project", b.project}, {"paths", {"/Game/Trees/"}}, {"wait", true}};
    GIANT_CHECK(b.run("import_unreal", ask).error.find("giant_export.py") != std::string::npos); // no exporter there
    write(b.script, "import sys\nprint('starting')\nsys.exit('could not find Unreal Engine 5.8')\n");
    GIANT_CHECK(b.run("import_unreal", ask).error.find("could not find Unreal Engine 5.8") != std::string::npos);
    GIANT_CHECK(!b.run("import_unreal", {{"project", b.project}, {"paths", {"Trees"}}}).ok);
    GIANT_CHECK(!b.run("import_unreal", {{"project", b.project}, {"paths", {"/Game/A;/Game/B"}}}).ok);
    GIANT_CHECK(!b.run("import_unreal", {{"project", "x.txt"}, {"paths", {"/Game/A"}}}).ok);
    GIANT_CHECK(!b.run("import_unreal", {{"project", b.project}, {"paths", {"/Game/A"}}, {"folder", "../out"}}).ok);
    GIANT_CHECK(!b.run("stop_unreal_import").ok);
    GIANT_CHECK(b.run("show_unreal_import").ok && b.state.show_unreal_import);
    b.state.show_unreal_import = false;
    b.state.unreal = nullptr; // (an editor that cannot bring assets from Unreal has no window to open)
    GIANT_CHECK(!b.run("show_unreal_import").ok && !b.state.show_unreal_import);
    b.state.unreal = &b.unreal;
    // It waits for the stop file, as the exporter does.
    write(b.script, "import os, sys, time\nout = sys.argv[sys.argv.index('--out') + 1]\nopen(os.path.join(out, 'a.glb'), 'w').close()\n"
                    "stop = sys.argv[sys.argv.index('--stop-file') + 1]\nwhile not os.path.exists(stop): time.sleep(0.02)\n"
                    "open(os.path.join(out, 'heard'), 'w').close()\nsys.exit('stopped')\n");
    GIANT_CHECK(b.run("import_unreal", {{"project", b.project}, {"paths", {"/Game/Trees/"}}}).ok);
    GIANT_CHECK(!b.run("import_unreal", ask).ok); // one at a time
    for (int i = 0; i < 3000 && b.unreal.files_written() == 0; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(20));
    GIANT_CHECK(b.unreal.files_written() == 1 && b.run("unreal_import_status").value["running"] == true);
    // Counted once more (every two seconds) it is still that one file: not the project's mark, nor what the imports before
    // left a moment ago. (A slow machine used to see two here.)
    const u32 counted = b.unreal.counts();
    for (int i = 0; i < 3000 && b.unreal.counts() == counted; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(20));
    GIANT_CHECK(b.unreal.counts() > counted);
    GIANT_CHECK(b.unreal.files_written() == 1);
    GIANT_CHECK(b.run("stop_unreal_import").ok);
    b.unreal.finish();
    take_unreal_import(b.state);
    GIANT_CHECK(b.run("unreal_import_status").value["report"]["stopped"] == true && fs::exists("assets/unreal/My_Pack/heard"));
    // The next one is not stopped by the last one's file.
    write(b.script, k_exporter);
    GIANT_CHECK(b.run("import_unreal", ask).ok);
}

GIANT_TEST("unreal import: an export cut off or broken is told as such") {
    Bench b;
    write("half/export.json", R"({"meshes": [{"file": "a.glb", "ok": true}, 3, {"ok": "yes"}], "textures": 4})");
    const UnrealReport half = read_unreal_export("half", "half");
    GIANT_CHECK(half.error.empty() && half.files == std::vector<std::string>{"half/a.glb"} && half.problems.size() == 1);
    write("half/export.json", "{\"meshes\": [");
    GIANT_CHECK(!read_unreal_export("half", "half").error.empty() && !read_unreal_export("none", "none").error.empty());
}
