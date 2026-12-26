// Find anything and the asset drawer (editor UI plan, piece 7): the fuzzy
// match, the search going on a little at a time, its sources, and the
// find_anything, show_find_anything and show_asset_drawer commands.
#include "../src/asset_index.h"
#include "../src/editor_commands.h"
#include "../src/find_anything.h"

#include "giant_test.h"

#include <filesystem>
#include <fstream>
#include <random>

using namespace giant;
using namespace giant::editor;
using ai::Json;
namespace fs = std::filesystem;

namespace {

struct Editor {
    ai::CommandRegistry commands;
    EditorState state;
    Editor() {
        register_scene_commands(commands, state);
        register_layout_commands(commands, state);
        register_viewport_commands(commands, state);
        register_asset_commands(commands, state);
        register_find_commands(commands, state);
        register_trigger_commands(commands, state);
        register_checkpoint_commands(commands, state);
        register_placed_commands(commands, state);
    }
    ai::CommandResult run(const std::string& name, const Json& args = Json::object()) { return commands.execute(name, args, {}); }
    // As the box does when one is chosen: the best hit's steps run.
    std::string choose(const std::string& text) {
        FindAnything find;
        find.search(text);
        while (!find.step(state.find_sources, 1.0)) {
        }
        if (find.hits().empty()) return {};
        std::string why;
        return run_find_hit(find.hits().front(), commands, state, &why) ? find.hits().front().label : "refused: " + why;
    }
};

// A source of `names`, version `*version`.
FindSource list_source(std::string kind, const std::vector<std::string>* names, const u64* version) {
    return {std::move(kind), 0, [version] { return *version; }, [names] { return names->size(); },
            [names](usize i) { return std::string_view((*names)[i]); },
            [names](usize i) { return FindHit{"", (*names)[i], "", {}, 0}; }};
}

} // namespace

GIANT_TEST("find anything: letters in order match, names and word starts first, every word must match") {
    GIANT_CHECK(fuzzy_score("assets/rocks/rock_big.glb", "rkbig").has_value());
    GIANT_CHECK(!fuzzy_score("assets/rocks/rock_big.glb", "zebra").has_value());
    GIANT_CHECK(!fuzzy_score("anything", "").has_value() && !fuzzy_score("anything", "   ").has_value());
    // The whole word beats the letters scattered; the name's start beats a folder's.
    GIANT_CHECK(*fuzzy_score("oak_tree.glb", "oak") > *fuzzy_score("old_bark.glb", "oak"));
    GIANT_CHECK(*fuzzy_score("assets/oak.glb", "oak") > *fuzzy_score("oak/assets.glb", "oak"));
    GIANT_CHECK(*fuzzy_score("Rock", "ROCK") == *fuzzy_score("rock", "rock")); // any case
    // The split query scores the same as the text one, and only spaces split it.
    GIANT_CHECK(make_fuzzy_query("  Pine   FOREST ").words == (std::vector<std::string>{"pine", "forest"}));
    GIANT_CHECK(fuzzy_score("forest/big_pine.glb", make_fuzzy_query("pine forest")) ==
                fuzzy_score("forest/big_pine.glb", "pine forest"));
    GIANT_CHECK(!fuzzy_score("anything", make_fuzzy_query("  ")).has_value());
    // Words in any order, each must match.
    GIANT_CHECK(fuzzy_score("forest/big_pine.glb", "pine forest").has_value());
    GIANT_CHECK(!fuzzy_score("forest/big_pine.glb", "pine desert").has_value());
    // Shorter names first among equals.
    GIANT_CHECK(*fuzzy_score("Lamp", "lamp") > *fuzzy_score("Lamp post", "lamp"));
}

GIANT_TEST("find anything: a search a little at a time finds what one in one go does, and begins again when a list changes") {
    std::vector<std::string> names;
    for (int i = 0; i < 5000; ++i) names.push_back("assets/props/crate_" + std::to_string(i) + ".glb");
    names.push_back("assets/hero_barrel.glb");
    u64 version = 1;
    std::vector<FindSource> sources;
    GIANT_CHECK(add_find_source(sources, list_source("Asset", &names, &version)));
    GIANT_CHECK(!add_find_source(sources, list_source("Asset", &names, &version))); // kind taken
    GIANT_CHECK(!add_find_source(sources, FindSource{"Broken", 0, nullptr, nullptr, nullptr, nullptr}));

    FindAnything whole;
    whole.search("barrel");
    GIANT_CHECK(whole.step(sources, 10.0));
    GIANT_CHECK(!whole.hits().empty() && whole.hits()[0].label == "assets/hero_barrel.glb" && whole.hits()[0].kind == "Asset");

    FindAnything bits;
    bits.search("crate 49");
    int steps = 0;
    while (!bits.step(sources, 0.0)) ++steps; // (a zero budget: 256 items a step)
    GIANT_CHECK(steps > 5);
    GIANT_CHECK(bits.hits().size() == FindAnything::k_max_hits);
    GIANT_CHECK(bits.hits()[0].label == "assets/props/crate_49.glb"); // the shortest that holds "49" whole

    // A list changed part way: the search starts again and finds what is there now.
    FindAnything changing;
    changing.search("barrel");
    (void)changing.step(sources, 0.0);
    names.back() = "assets/old_cart.glb";
    ++version;
    while (!changing.step(sources, 0.0)) {
    }
    GIANT_CHECK(changing.hits().empty());
    GIANT_CHECK(!changing.out_of_date(sources));
    ++version;
    GIANT_CHECK(changing.out_of_date(sources));
}

GIANT_TEST("find anything: a list that changes is searched again alone; one that shrank without saying is never read past") {
    std::vector<std::string> things{"guard_a", "guard_b", "guard_c"};
    std::vector<std::string> panels{"Guards panel"};
    u64 things_version = 1;
    u64 panels_version = 1;
    std::vector<FindSource> sources;
    GIANT_CHECK(add_find_source(sources, list_source("Thing", &things, &things_version)));
    GIANT_CHECK(add_find_source(sources, list_source("Panel", &panels, &panels_version)));
    FindAnything find;
    find.search("guard");
    GIANT_CHECK(find.step(sources, 1.0) && find.hits().size() == 4);
    // A person despawned: its list shorter, its version moved. Searched again, the other kept.
    things.pop_back();
    ++things_version;
    GIANT_CHECK(find.out_of_date(sources));
    GIANT_CHECK(find.step(sources, 1.0) && find.hits().size() == 3 && !find.out_of_date(sources));
    // A list that shrank and did not say so: its gone items are left out, not read.
    things.pop_back();
    (void)find.step(sources, 1.0);
    things.clear();
    find.search("guard");
    GIANT_CHECK(find.step(sources, 1.0) && find.hits().size() == 1 && find.hits()[0].kind == "Panel");
}

GIANT_TEST("find anything: a word naming a kind puts that kind first; the short lists are searched first") {
    std::vector<std::string> commands{"show_log", "log_level"};
    std::vector<std::string> panels{"Log"};
    std::vector<std::string> files;
    for (int i = 0; i < 3000; ++i) files.push_back("logs/log_" + std::to_string(i) + ".txt");
    const u64 v = 1;
    std::vector<FindSource> sources;
    GIANT_CHECK(add_find_source(sources, list_source("Asset", &files, &v)));
    GIANT_CHECK(add_find_source(sources, list_source("Command", &commands, &v)));
    GIANT_CHECK(add_find_source(sources, list_source("Panel", &panels, &v)));
    FindAnything find;
    find.search("panel log");
    (void)find.step(sources, 0.0); // one step: the two short lists are done before the files begin
    GIANT_CHECK(!find.hits().empty() && find.hits()[0].kind == "Panel" && find.hits()[0].label == "Log");
    while (!find.step(sources, 0.0)) {
    }
    GIANT_CHECK(find.hits()[0].kind == "Panel");
    // The best place a word is found counts ("log" is this file's name, not only inside "catalog").
    GIANT_CHECK(*fuzzy_score("catalog/log.txt", "log") > *fuzzy_score("dialog_box.png", "log"));
}

GIANT_TEST("find anything commands: things, assets, panels, the Add menu and commands, chosen by the commands they run") {
    const fs::path was = fs::current_path();
    const fs::path dir = fs::temp_directory_path() / ("giant_find_" + std::to_string(std::random_device{}()));
    fs::create_directories(dir / "assets" / "rocks");
    std::ofstream(dir / "assets" / "rocks" / "boulder_big.glb") << "glb";
    fs::current_path(dir);
    {
        Editor e;
        // The panels and the Add menu as the editor's window gives them.
        for (const char* name : {"Log", "Assets", "Commands"}) GIANT_CHECK(e.state.layout.add_panel({name, "Tools", "", DockSlot::right, true, 0, nullptr, nullptr, ""}));
        for (Placeable& p : default_placeables()) GIANT_CHECK(e.state.layout.add_placeable(std::move(p)));
        AssetScanner scanner(default_asset_types());
        e.state.assets = &scanner;
        GIANT_CHECK(e.run("rescan_assets", {{"wait", true}}).ok);

        const ai::CommandResult made = e.run("create_entity", {{"name", "Watchtower"}});
        GIANT_CHECK(made.ok);
        const world::EntityId tower = made.value["id"].get<world::EntityId>();

        // A thing in the scene: picked and framed.
        ai::CommandResult r = e.run("find_anything", {{"text", "wtchtwr"}});
        GIANT_CHECK(r.ok && r.value["hits"][0]["kind"] == "Thing" && r.value["hits"][0]["label"] == "Watchtower");
        GIANT_CHECK(e.choose("watchtower") == "Watchtower" && e.state.selected == tower);

        // An asset: shown in its folder, no filter hiding it, picked.
        e.state.asset_view.query.search = "something else";
        r = e.run("find_anything", {{"text", "boulder"}});
        GIANT_CHECK(r.ok && r.value["hits"][0]["kind"] == "Asset");
        GIANT_CHECK(e.choose("boulder") == "boulder_big.glb");
        GIANT_CHECK(e.state.asset_view.selected == "assets/rocks/boulder_big.glb" && e.state.asset_view.query.folder == "assets/rocks" &&
                    e.state.asset_view.query.search.empty());

        // A panel: opened.
        GIANT_CHECK(e.state.layout.set_open("Log", false));
        r = e.run("find_anything", {{"text", "log"}, {"max", 5}});
        GIANT_CHECK(r.ok && r.value["hits"].size() <= 5);
        bool panel = false;
        for (const Json& h : r.value["hits"]) panel = panel || (h["kind"] == "Panel" && h["label"] == "Log");
        GIANT_CHECK(panel);

        // The Add menu: made ahead of the camera, then picked.
        const usize before = e.state.scene.entities().size();
        r = e.run("find_anything", {{"text", "add cube"}});

        GIANT_CHECK(r.ok && r.value["hits"][0]["steps"][0]["args"]["position"].is_array()); // (the point ahead, filled in)
        GIANT_CHECK(e.choose("add cube") == "Add Cube" && e.state.scene.entities().size() == before + 1);
        GIANT_CHECK(e.state.selected == e.state.scene.entities().back().id);

        // Zones, sounds and places too: made there, then picked.
        GIANT_CHECK(e.choose("add checkpoint") == "Add Checkpoint" && e.state.scene.triggers.size() == 1);
        GIANT_CHECK(e.state.placed_pick && e.state.placed_pick->name == "Checkpoint 1");
        GIANT_CHECK(e.choose("checkpoint 1") == "Checkpoint 1");
        TestAction test;
        test.name = "Drop it all";
        test.command = "list_panels";
        test.needs_run = true;
        GIANT_CHECK(e.state.tests.add(test) && e.choose("test drop it all").starts_with("refused")); // (not running: said)

        // A command needing nothing runs; one needing arguments opens its form in the Commands panel.
        r = e.run("find_anything", {{"text", "command select_entity"}});
        GIANT_CHECK(r.ok && r.value["hits"][0]["kind"] == "Command" && r.value["hits"][0]["label"] == "select_entity" &&
                    r.value["hits"][0]["steps"][0]["command"] == "show_command" &&
                    r.value["hits"][0]["steps"][0]["args"]["name"] == "select_entity");
        r = e.run("find_anything", {{"text", "list_panels"}});
        GIANT_CHECK(r.ok && r.value["hits"][0]["label"] == "list_panels" && r.value["hits"][0]["steps"][0]["command"] == "list_panels");
        r = e.run("find_anything", {{"text", "qqqqzzzz"}});
        GIANT_CHECK(r.ok && r.value["hits"].empty() && e.choose("qqqqzzzz").empty());

        // The box and the drawer, opened by command.
        GIANT_CHECK(e.run("show_find_anything", {{"text", "rock"}}).ok && e.state.find_request == "rock");
        GIANT_CHECK(e.run("show_asset_drawer").ok && e.state.asset_drawer);
        GIANT_CHECK(e.run("show_asset_drawer", {{"open", false}}).ok && !e.state.asset_drawer);
        // The drawer's browser changes what is shown without opening the Assets panel.
        GIANT_CHECK(e.state.layout.set_open("Assets", false));
        GIANT_CHECK(e.run("show_assets", {{"folder", "assets"}, {"open_panel", false}}).ok && !e.state.layout.find("Assets")->open);
        GIANT_CHECK(e.run("show_assets", {{"folder", "assets"}}).ok && e.state.layout.find("Assets")->open); // (by default it opens)
        // The preview's lookup: by folder, then a binary search by name.
        const AssetIndex& index = scanner.index();
        const std::optional<u32> at = index.find_entry("assets/rocks/boulder_big.glb");
        GIANT_CHECK(at && index.entries[*at].path == "assets/rocks/boulder_big.glb");
        GIANT_CHECK(!index.find_entry("assets/rocks/boulder.glb") && !index.find_entry("nowhere/boulder_big.glb") && !index.find_entry(""));
        scanner.finish();
    }
    fs::current_path(was);
    std::error_code ec;
    fs::remove_all(dir, ec);
}
