// The asset browser's file work and notes (editor UI plan, piece 6):
// favourites and tags (asset_notes.h), copying files in from outside
// (import_files, AssetImporter), renaming assets with the world's references
// following (rename_asset_paths), and their commands.
#include "../src/asset_files.h"
#include "../src/asset_notes.h"
#include "../src/editor_commands.h"

#include "giant_test.h"

#include "giant/core/text.h"

#include <filesystem>
#include <fstream>
#include <random>
#include <string>

using namespace giant;
using namespace giant::editor;
using ai::Json;
namespace fs = std::filesystem;

namespace {

fs::path fresh_dir(const char* what) {
    const fs::path dir = fs::temp_directory_path() / ("giant_asset_files_" + std::string(what) + "_" + std::to_string(std::random_device{}()));
    fs::remove_all(dir);
    fs::create_directories(dir);
    return dir;
}

void write(const fs::path& file, const std::string& text) {
    fs::create_directories(file.parent_path());
    std::ofstream(file, std::ios::binary) << text;
}

std::string read(const fs::path& file) {
    std::ifstream in(file, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

// Runs the asset commands with the working folder a fresh one (put back after).
struct InFolder {
    fs::path was = fs::current_path();
    fs::path dir;
    AssetScanner scanner{default_asset_types()};
    AssetImporter importer;
    ai::CommandRegistry commands;
    EditorState state;
    explicit InFolder(const char* what) : dir(fresh_dir(what)) {
        fs::current_path(dir);
        state.assets = &scanner;
        state.importer = &importer;
        register_scene_commands(commands, state);
        register_asset_commands(commands, state);
        register_asset_file_commands(commands, state);
    }
    ~InFolder() {
        importer.finish();
        scanner.finish();
        fs::current_path(was);
        std::error_code ec;
        fs::remove_all(dir, ec);
    }
    ai::CommandResult run(const std::string& name, const Json& args = Json::object()) { return commands.execute(name, args, {}); }
};

} // namespace

GIANT_TEST("asset notes: tags are kept clean; favourites and tags go to text and back, and follow a rename") {
    GIANT_CHECK(clean_tag("Big Rocks") == "big-rocks" && clean_tag("  ") == "" && clean_tag("Hero_01!") == "hero_01");
    GIANT_CHECK(clean_tag(std::string(80, 'a')).size() == AssetNotes::k_max_tag_bytes);
    AssetNotes notes;
    notes.favorites = {"assets/rock.glb", "assets/trees/oak.glb"};
    notes.tags["assets/trees/oak.glb"] = {"forest", "tree"};
    notes.tags["assets/rock.glb"] = {"stone"};
    AssetNotes back;
    GIANT_CHECK(back.read_json(notes.to_json()).empty() && back == notes);
    GIANT_CHECK(back.all_tags().size() == 3 && back.tags_of("nothing").empty());
    // A bad file changes nothing.
    GIANT_CHECK(!back.read_json(Json{{"favorites", "oops"}}).empty() && back == notes);
    // A folder renamed: what is under it follows; a name only starting the same does not.
    notes.favorites.insert("assets/treesmore.glb");
    notes.rename("assets/trees", "assets/woods");
    GIANT_CHECK(notes.favorite("assets/woods/oak.glb") && !notes.favorite("assets/trees/oak.glb") && notes.favorite("assets/treesmore.glb"));
    GIANT_CHECK(notes.tags_of("assets/woods/oak.glb").size() == 2);
    // Saved beside and renamed; read back the same.
    const fs::path dir = fresh_dir("notes");
    GIANT_CHECK(save_asset_notes(notes, asset_notes_file(dir)));
    std::string error;
    GIANT_CHECK(load_asset_notes(asset_notes_file(dir), &error) == notes && error.empty());
    GIANT_CHECK(!fs::exists(asset_notes_file(dir).string() + ".part"));
    write(asset_notes_file(dir), "{ not json");
    GIANT_CHECK(load_asset_notes(asset_notes_file(dir), &error).favorites.empty() && !error.empty());
    fs::remove_all(dir);
}

GIANT_TEST("asset import: files and folders are copied in, names taken get (2), a glTF brings its own files") {
    const fs::path outside = fresh_dir("outside");
    const fs::path root = fresh_dir("root");
    write(outside / "rock.png", "png");
    write(outside / "pack" / "a.glb", "glb");
    write(outside / "pack" / "build" / "skip.obj", "x");   // a build tree: not brought
    write(outside / "pack" / "sub" / "b.wav", "wav");
    write(outside / "ship.gltf", R"({"buffers":[{"uri":"ship.bin"}],"images":[{"uri":"tex/hull%20paint.png"},{"uri":"data:image/png;base64,AAA"},{"uri":"../secret.png"}]})");
    write(outside / "ship.bin", "bin");
    write(outside / "tex" / "hull paint.png", "png");
    write(outside / "secret.png", "no");
    write(root / "models" / "rock.png", "taken");
    write(root / "here.png", "here");

    const ImportReport r = import_files({outside / "rock.png", outside / "pack", outside / "ship.gltf", root / "here.png", outside / "none.png"},
                                        root, "models");
    GIANT_CHECK(read(root / "models" / "rock (2).png") == "png" && read(root / "models" / "rock.png") == "taken");
    GIANT_CHECK(read(root / "models" / "pack" / "a.glb") == "glb" && read(root / "models" / "pack" / "sub" / "b.wav") == "wav");
    GIANT_CHECK(!fs::exists(root / "models" / "pack" / "build"));
    GIANT_CHECK(read(root / "models" / "ship.bin") == "bin" && read(root / "models" / "tex" / "hull paint.png") == "png");
    GIANT_CHECK(!fs::exists(root / "secret.png") && !fs::exists(root / "models" / "secret.png"));
    GIANT_CHECK(r.already.size() == 1 && r.already[0] == "here.png");
    GIANT_CHECK(r.failed.size() == 1 && r.failed[0].find("none.png") != std::string::npos);
    GIANT_CHECK(std::find(r.copied.begin(), r.copied.end(), "models/rock (2).png") != r.copied.end());
    GIANT_CHECK(r.copied.size() == 6 && !r.stopped);

    // Limits stop it.
    const fs::path small = fresh_dir("small");
    const ImportReport limited = import_files({outside / "pack"}, small, "", {1, 1u << 20});
    GIANT_CHECK(limited.stopped && limited.copied.size() == 1);

    // A tree's .assembly alone brings its parts, and a .glb the images it names; a .glb that lies about its size
    // brings nothing more, and nothing outside its folder comes along.
    const std::string json = R"({"images":[{"uri":"bark.png"},{"uri":"../secret.png"}]})";
    const auto glb = [](const std::string& text, usize says) {
        std::string out("glTF\2\0\0\0\0\0\0\0", 12);
        for (const int shift : {0, 8, 16, 24}) out.push_back(static_cast<char>(says >> shift & 0xff));
        return out + "JSON" + text;
    };
    write(outside / "trees" / "trunk.glb", glb(json, json.size()));
    write(outside / "trees" / "leaf.glb", glb(json, 0xfffffff0u));
    write(outside / "trees" / "bark.png", "bark");
    write(outside / "trees" / "maple.assembly", "assembly 1\npart trunk trunk.glb bark\npart leaf leaf.glb leaf\npart out ../secret.png x\n"
                                                "place trunk 0 0 0 0 0 0 1 1 1 1\nplace leaf 0 0 0 0 0 0 1 1 1 1\n");
    // (Picked with one of its parts: that is not copied again beside it.)
    const ImportReport tree = import_files({outside / "trees" / "bark.png", outside / "trees" / "maple.assembly"}, small, "in");
    GIANT_CHECK(tree.copied.size() == 4 && tree.copied[0] == "in/maple/maple.assembly" && read(small / "in" / "maple" / "bark.png") == "bark");
    GIANT_CHECK(fs::exists(small / "in" / "maple" / "trunk.glb") && fs::exists(small / "in" / "maple" / "leaf.glb") && !fs::exists(small / "in" / "secret.png"));
    // Exported anew: its new parts are with it, the old tree is as it was.
    write(outside / "trees" / "bark.png", "newer bark");
    (void)import_files({outside / "trees" / "maple.assembly"}, small, "in");
    GIANT_CHECK(read(small / "in" / "maple (2)" / "bark.png") == "newer bark" && read(small / "in" / "maple" / "bark.png") == "bark");
    // A model into a folder holding another image of the name it needs: said.
    const ImportReport other = import_files({outside / "trees" / "trunk.glb"}, small, "in/maple");
    GIANT_CHECK(other.copied.size() == 1 && other.failed.size() == 1 && other.failed[0].find("bark.png") != std::string::npos);

    // On the importer's worker: nothing is copied on the caller's thread; poll hands the report over once.
    AssetImporter importer;
    importer.import({outside / "rock.png"}, small, "");
    importer.finish();
    const std::optional<ImportReport> done = importer.poll();
    GIANT_CHECK(done && done->copied.size() == 1 && done->copied[0] == "rock.png" && !importer.poll() && !importer.busy());
    for (const fs::path& d : {outside, root, small}) fs::remove_all(d);
}

GIANT_TEST("asset rename: everything the world names follows a file or a folder renamed") {
    world::Scene scene;
    world::Entity e;
    e.shape = world::Shape::mesh;
    e.mesh = "assets/rocks/big.glb";
    e.material.maps.base_color = "assets/rocks/big.glb#image0";
    e.material.maps.normal = "assets/rocks_other/n.png"; // only starts the same: kept
    world::PartLook part;
    part.material.maps.roughness = "assets/rocks/r.png";
    e.parts.push_back(part);
    const world::EntityId id = scene.add(e);
    world::Kit kit;
    kit.name = "wall";
    world::KitPiece piece;
    piece.mesh = "assets/rocks/brick.glb";
    kit.pieces.push_back(piece);
    scene.kits.push_back(kit);
    world::TerrainLayer layer;
    layer.maps.base_color = "assets/rocks/ground.png";
    scene.terrain.material.layers.push_back(layer);

    scene.ui_fonts = {{"title", "assets/rocks/title.ttf"}};

    GIANT_CHECK(rename_asset_paths(scene, "assets/rocks", "assets/stones") == 6 && scene.ui_fonts[0].path == "assets/stones/title.ttf");
    const world::Entity* after = scene.find(id);
    GIANT_CHECK(after->mesh == "assets/stones/big.glb" && after->material.maps.base_color == "assets/stones/big.glb#image0");
    GIANT_CHECK(after->material.maps.normal == "assets/rocks_other/n.png" && after->parts[0].material.maps.roughness == "assets/stones/r.png");
    GIANT_CHECK(scene.kits[0].pieces[0].mesh == "assets/stones/brick.glb");
    GIANT_CHECK(scene.terrain.material.layers[0].maps.base_color == "assets/stones/ground.png");
    GIANT_CHECK(rename_asset_paths(scene, "assets/stones/big.glb", "assets/boulder.glb") == 2);
    GIANT_CHECK(scene.find(id)->mesh == "assets/boulder.glb");
    GIANT_CHECK(rename_asset_paths(scene, "nothing", "else") == 0);
    {
        // Skin's masks and hair cards' maps follow too.
        world::Scene people;
        world::Entity her;
        her.material.skin = world::SkinLook{};
        her.material.skin->detail_mask = "assets/her/pores_mask.png";
        her.material.skin->spread_mask = "assets/her/spread.png";
        world::PartLook lashes;
        lashes.material.hair_cards = world::HairCardLook{};
        lashes.material.hair_cards->flow_map = "assets/her/flow.png";
        lashes.material.hair_cards->root_map = "assets/her/root.png";
        lashes.material.hair_cards->id_map = "assets/her/id.png";
        lashes.material.hair_cards->shine_mask = "assets/her/shine.png";
        her.parts.push_back(lashes);
        const world::EntityId she = people.add(her);
        GIANT_CHECK(rename_asset_paths(people, "assets/her", "assets/giantess") == 6);
        const world::Entity* now = people.find(she);
        GIANT_CHECK(now->material.skin->detail_mask == "assets/giantess/pores_mask.png" && now->material.skin->spread_mask == "assets/giantess/spread.png" &&
                    now->parts[0].material.hair_cards->flow_map == "assets/giantess/flow.png" &&
                    now->parts[0].material.hair_cards->shine_mask == "assets/giantess/shine.png");
    }
    GIANT_CHECK(free_path(fs::temp_directory_path() / "giant_no_such_file.png") == fs::temp_directory_path() / "giant_no_such_file.png");
}

GIANT_TEST("asset commands: rename and move with undo, new folders, favourites and tags searched and kept") {
    InFolder f("commands");
    write(f.dir / "assets" / "rock.png", "png");
    write(f.dir / "assets" / "tree.glb", "glb");
    // A cube painted with the image: its reference follows the rename.
    const ai::CommandResult cube = f.run("create_entity", Json::object());
    GIANT_CHECK(cube.ok);
    const world::EntityId id = cube.value["id"].get<world::EntityId>();
    f.state.scene.modify(id)->material.maps.base_color = "assets/rock.png";

    // A name without its ending keeps the file's.
    ai::CommandResult r = f.run("rename_asset", {{"path", "assets/rock.png"}, {"to", "assets/stone"}});
    GIANT_CHECK(r.ok && r.value["path"] == "assets/stone.png" && r.value["references"] == 1);
    GIANT_CHECK(fs::exists(f.dir / "assets" / "stone.png") && !fs::exists(f.dir / "assets" / "rock.png"));
    GIANT_CHECK(f.state.scene.find(id)->material.maps.base_color == "assets/stone.png");
    GIANT_CHECK(f.run("undo").ok && fs::exists(f.dir / "assets" / "rock.png") && f.state.scene.find(id)->material.maps.base_color == "assets/rock.png");
    GIANT_CHECK(f.run("redo").ok && fs::exists(f.dir / "assets" / "stone.png"));
    // Refused: taken, outside, inside itself, not there.
    GIANT_CHECK(!f.run("rename_asset", {{"path", "assets/stone.png"}, {"to", "assets/tree.glb"}}).ok);
    GIANT_CHECK(!f.run("rename_asset", {{"path", "assets/stone.png"}, {"to", "../out.png"}}).ok);
    GIANT_CHECK(!f.run("rename_asset", {{"path", "assets/stone.png"}, {"to", "C:/x.png"}}).ok);
    GIANT_CHECK(!f.run("rename_asset", {{"path", "assets"}, {"to", "assets/inner"}}).ok);
    GIANT_CHECK(!f.run("rename_asset", {{"path", "assets/none.png"}, {"to", "assets/x.png"}}).ok);

    // A new folder, a move into it (the panel's drag onto a folder), undone in order.
    GIANT_CHECK(f.run("make_asset_folder", {{"path", "assets/props"}}).ok && fs::is_directory(f.dir / "assets" / "props"));
    GIANT_CHECK(!f.run("make_asset_folder", {{"path", "assets/props"}}).ok);
    GIANT_CHECK(f.run("rename_asset", {{"path", "assets/tree.glb"}, {"to", "assets/props/tree.glb"}}).ok);
    GIANT_CHECK(f.run("undo").ok && f.run("undo").ok && !fs::exists(f.dir / "assets" / "props") && fs::exists(f.dir / "assets" / "tree.glb"));

    // Favourites and tags: undoable, kept in giant_assets.json, searched.
    GIANT_CHECK(f.run("set_asset_favorite", {{"paths", {"assets/tree.glb"}}}).ok);
    GIANT_CHECK(f.run("tag_assets", {{"paths", {"assets/tree.glb", "assets/stone.png"}}, {"add", {"Forest Floor"}}}).ok);
    GIANT_CHECK(!f.run("tag_assets", {{"paths", {"assets/tree.glb"}}, {"add", {"!!!"}}}).ok);
    GIANT_CHECK(read(f.dir / "giant_assets.json").find("forest-floor") != std::string::npos);
    r = f.run("list_asset_tags");
    GIANT_CHECK(r.ok && r.value["tags"][0]["tag"] == "forest-floor" && r.value["tags"][0]["assets"] == 2 && r.value["favorites"] == 1);
    GIANT_CHECK(f.run("rescan_assets", {{"wait", true}}).ok);
    r = f.run("list_assets", {{"favorites", true}});
    GIANT_CHECK(r.ok && r.value["total"] == 1 && r.value["assets"][0]["favorite"] == true);
    r = f.run("list_assets", {{"search", "#forest"}});
    GIANT_CHECK(r.ok && r.value["total"] == 2);
    r = f.run("list_assets", {{"tag", "forest-floor"}, {"type", "model"}});
    GIANT_CHECK(r.ok && r.value["total"] == 1 && r.value["assets"][0]["tags"][0] == "forest-floor");
    // The favourite follows a rename; undoing the tags takes them off the file too.
    GIANT_CHECK(f.run("rename_asset", {{"path", "assets/tree.glb"}, {"to", "assets/oak.glb"}}).ok);
    GIANT_CHECK(f.state.asset_notes->favorite("assets/oak.glb") && f.state.asset_notes->tags_of("assets/oak.glb").size() == 1);
    GIANT_CHECK(f.run("undo").ok && f.run("undo").ok);
    GIANT_CHECK(f.state.asset_notes->tags.empty() && read(f.dir / "giant_assets.json").find("forest") == std::string::npos);

    // Imported from outside, waited for: copied into the folder asked, picked in the panel.
    const fs::path outside = fresh_dir("drop");
    write(outside / "crate.glb", "glb");
    r = f.run("import_assets", {{"files", {path_to_utf8(outside / "crate.glb")}}, {"folder", "assets"}, {"wait", true}});
    GIANT_CHECK(r.ok && r.value["reports"][0]["copied"][0] == "assets/crate.glb" && fs::exists(f.dir / "assets" / "crate.glb"));
    GIANT_CHECK(f.state.asset_view.selected == "assets/crate.glb");
    GIANT_CHECK(!f.run("import_assets", {{"files", {"relative/x.png"}}}).ok);
    fs::remove_all(outside);
}

GIANT_TEST("asset commands: device names, the editor's own files, case-only renames, changed files and failed moves") {
    InFolder f("guards");
    write(f.dir / "assets" / "Rock.png", "png");
    // Names Windows keeps for devices, with or without an ending, any case.
    GIANT_CHECK(!f.run("rename_asset", {{"path", "assets/Rock.png"}, {"to", "assets/con.png"}}).ok);
    GIANT_CHECK(!f.run("make_asset_folder", {{"path", "assets/LPT3"}}).ok);
    GIANT_CHECK(!f.run("make_asset_folder", {{"path", "Aux/x"}}).ok);
    GIANT_CHECK(f.run("make_asset_folder", {{"path", "assets/console"}}).ok); // (only the whole name)
    // The editor's own files stay put.
    write(f.dir / "giant_cache" / "textures" / "a.bin", "x");
    GIANT_CHECK(!f.run("rename_asset", {{"path", "giant_cache"}, {"to", "cache2"}}).ok);
    GIANT_CHECK(!f.run("rename_asset", {{"path", "assets/Rock.png"}, {"to", "giant_cache/Rock.png"}}).ok);
    GIANT_CHECK(f.run("set_asset_favorite", {{"paths", {"assets/Rock.png"}}}).ok && fs::exists(f.dir / "giant_assets.json"));
    GIANT_CHECK(!f.run("rename_asset", {{"path", "giant_assets.json"}, {"to", "notes.json"}}).ok);

    // A rename that only changes case goes through (on Windows the old name answers to the new).
    ai::CommandResult r = f.run("rename_asset", {{"path", "assets/Rock.png"}, {"to", "assets/rock"}});
    GIANT_CHECK(r.ok && r.value["path"] == "assets/rock.png");
    GIANT_CHECK(fs::exists(f.dir / "assets" / "rock.png") && !fs::exists(f.dir / "assets" / "rock.png.giant-rename"));
    GIANT_CHECK(f.state.asset_notes->favorite("assets/rock.png"));

    // Undo leaves alone a different file made at the new name since.
    GIANT_CHECK(f.run("rename_asset", {{"path", "assets/rock.png"}, {"to", "assets/stone.png"}}).ok);
    fs::remove(f.dir / "assets" / "stone.png");
    write(f.dir / "assets" / "stone.png", "a different, longer file");
    GIANT_CHECK(f.run("undo").ok);
    GIANT_CHECK(fs::exists(f.dir / "assets" / "stone.png") && !fs::exists(f.dir / "assets" / "rock.png"));
    GIANT_CHECK(read(f.dir / "assets" / "stone.png") == "a different, longer file");

    // A move that fails leaves no folders behind for it.
    write(f.dir / "assets" / "a.png", "a");
    write(f.dir / "assets" / "b.png", "b");
    GIANT_CHECK(!f.run("rename_asset", {{"path", "assets/missing.png"}, {"to", "new/deep/a.png"}}).ok);
    GIANT_CHECK(!fs::exists(f.dir / "new"));

    // Notes that cannot be read are set aside, not written over.
    write(f.dir / "giant_assets.json", "{ not json");
    std::string error;
    const AssetNotes notes = load_asset_notes(f.dir / "giant_assets.json", &error);
    GIANT_CHECK(!error.empty() && notes.favorites.empty());
    GIANT_CHECK(read(f.dir / "giant_assets.json.bad") == "{ not json" && !fs::exists(f.dir / "giant_assets.json"));
}

GIANT_TEST("asset import: the panel shows the folder imported into, whatever it was filtering by") {
    InFolder f("import_view");
    f.state.asset_view.query.search = "nothing-matches-this";
    f.state.asset_view.query.favorites = true;
    const fs::path outside = fresh_dir("drop_view");
    write(outside / "crate.glb", "glb");
    const ai::CommandResult r = f.run("import_assets", {{"files", {path_to_utf8(outside / "crate.glb")}}, {"folder", "props"}, {"wait", true}});
    GIANT_CHECK(r.ok && fs::exists(f.dir / "props" / "crate.glb"));
    GIANT_CHECK(f.state.asset_view.query.folder == "props" && f.state.asset_view.query.search.empty() && !f.state.asset_view.query.favorites);
    GIANT_CHECK(f.state.asset_view.selected == "props/crate.glb");
    fs::remove_all(outside);
}

GIANT_TEST("asset actions: a tool adds a right-click command for some kinds in one add; {path} becomes the asset") {
    AssetTypes types = default_asset_types();
    GIANT_CHECK(types.add_action({"Make a collision mesh", "make_collision", {{"mesh", "{path}"}, {"parts", {"{path}", 2}}}, {"model"}}));
    GIANT_CHECK(!types.add_action({"Make a collision mesh", "other", Json::object(), {}})); // label taken
    GIANT_CHECK(!types.add_action({"", "x", Json::object(), {}}));
    GIANT_CHECK(!types.add_action({"No command", "", Json::object(), {}}));
    GIANT_CHECK(types.add_action({"Send to the AI", "chat_about", Json::object(), {}}));
    const AssetAction& a = types.actions()[0];
    GIANT_CHECK(a.for_kind("model") && !a.for_kind("texture") && types.actions()[1].for_kind("texture"));
    const Json args = action_args(a, "assets/oak.glb");
    GIANT_CHECK(args["mesh"] == "assets/oak.glb" && args["parts"][0] == "assets/oak.glb" && args["parts"][1] == 2);

    // list_asset_types shows them (the AI sees what the menu offers).
    AssetScanner scanner(std::move(types));
    EditorState state;
    state.assets = &scanner;
    ai::CommandRegistry commands;
    register_asset_commands(commands, state);
    const ai::CommandResult r = commands.execute("list_asset_types", Json::object(), {});
    GIANT_CHECK(r.ok && r.value["actions"].size() == 2 && r.value["actions"][0]["command"] == "make_collision");
    scanner.finish();
}
