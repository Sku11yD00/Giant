// The editor window's list of panels, Add-menu things and layouts
// (editor_layout.h), and its commands: list_panels, show_panel,
// set_editor_layout.
#include "../src/editor_commands.h"
#include "../src/editor_layout.h"
#include "../src/mesh_library.h"

#include "giant_test.h"

#include <cmath>
#include <cstdio>
#include <string>

using namespace giant;
using namespace giant::editor;
using ai::Json;

namespace {

PanelSpec panel(const char* name, const char* menu, DockSlot slot, bool open = true) {
    PanelSpec p;
    p.name = name;
    p.menu = menu;
    p.slot = slot;
    p.open = open;
    return p;
}

struct Fixture {
    ai::CommandRegistry commands;
    MeshLibrary meshes{nullptr};
    EditorState state;
    Fixture() {
        state.meshes = &meshes;
        register_scene_commands(commands, state);
        register_layout_commands(commands, state);
        state.layout.add_panel(panel("Outliner", "Scene", DockSlot::left));
        state.layout.add_panel(panel("Details", "Scene", DockSlot::right));
        state.layout.add_panel(panel("Log", "Debug", DockSlot::bottom));
        state.layout.add_panel(panel("Engine", "Debug", DockSlot::bottom, false));
        state.layout.add_preset({"Big viewport", "Only the outliner and details.", {"Outliner", "Details"}});
    }
    ai::CommandResult run(const char* name, const Json& args = Json::object()) { return commands.execute(name, args, {}); }
};

} // namespace

GIANT_TEST("editor layout: panels are added once by name, grouped by menu in the order added") {
    EditorLayout layout;
    GIANT_CHECK(layout.add_panel(panel("Outliner", "Scene", DockSlot::left)));
    GIANT_CHECK(!layout.add_panel(panel("Outliner", "World", DockSlot::right))); // taken
    GIANT_CHECK(!layout.add_panel(panel("", "World", DockSlot::right)));
    GIANT_CHECK(layout.add_panel(panel("Lighting", "World", DockSlot::left_bottom)));
    GIANT_CHECK(layout.add_panel(panel("Details", "Scene", DockSlot::right)));
    PanelSpec no_menu = panel("Mine", "", DockSlot::floating);
    GIANT_CHECK(layout.add_panel(no_menu));
    GIANT_CHECK(layout.find("Mine") != nullptr && layout.find("Mine")->menu == "Tools");
    GIANT_CHECK((layout.menus() == std::vector<std::string>{"Scene", "World", "Tools"}));
    GIANT_CHECK(layout.find("Nope") == nullptr);
    GIANT_CHECK(layout.set_open("Lighting", false) && !layout.find("Lighting")->open);
    GIANT_CHECK(!layout.set_open("Nope", true));
}

GIANT_TEST("editor layout: each panel's UI cost is smoothed and listed") {
    EditorLayout layout;
    GIANT_CHECK(layout.add_panel(panel("Outliner", "Scene", DockSlot::left)));
    GIANT_CHECK(layout.ui_ms("Outliner") == 0.0f); // never drawn
    layout.note_ui_ms("Outliner", 2.0f);           // the first frame as it is
    GIANT_CHECK(layout.ui_ms("Outliner") == 2.0f);
    for (int i = 0; i < 200; ++i) layout.note_ui_ms("Outliner", 0.1f);
    GIANT_CHECK(std::abs(layout.ui_ms("Outliner") - 0.1f) < 0.01f); // one slow frame forgotten
    layout.note_ui_ms("(toolbar)", 0.05f);                           // the bars too, under their own names
    GIANT_CHECK(layout.ui_costs().size() == 2);
    const Json listed = layout.to_json();
    GIANT_CHECK(std::abs(listed["panels"][0]["ui_ms"].get<double>() - 0.1) < 0.01);
    GIANT_CHECK(std::abs(listed["ui_ms"]["(toolbar)"].get<double>() - 0.05) < 0.001);
}

GIANT_TEST("editor layout: a preset opens its panels, closes the rest and asks for its docking once") {
    Fixture f;
    EditorLayout& layout = f.state.layout;
    GIANT_CHECK(!layout.take_dock_request());
    GIANT_CHECK(layout.apply_preset("Big viewport"));
    GIANT_CHECK(layout.find("Outliner")->open && layout.find("Details")->open);
    GIANT_CHECK(!layout.find("Log")->open && !layout.find("Engine")->open);
    GIANT_CHECK(layout.preset() == "Big viewport");
    GIANT_CHECK(layout.take_dock_request() == std::optional<std::string>("Big viewport"));
    GIANT_CHECK(!layout.take_dock_request());
    // Default: those open as they were added (Engine was added closed).
    GIANT_CHECK(layout.apply_preset("Default"));
    GIANT_CHECK(layout.find("Log")->open && !layout.find("Engine")->open);
    GIANT_CHECK(!layout.apply_preset("Nope"));
    GIANT_CHECK(layout.preset() == "Default");
}

GIANT_TEST("editor layout: the UI's size is automatic by the window's height, or set") {
    GIANT_CHECK(EditorLayout::auto_ui_scale(1080.0f) == 1.0f);
    GIANT_CHECK(EditorLayout::auto_ui_scale(720.0f) == 1.0f); // never smaller than the base
    GIANT_CHECK_NEAR(EditorLayout::auto_ui_scale(2160.0f), 1.8f, 1e-6f); // 4K at 100%
    GIANT_CHECK_NEAR(EditorLayout::auto_ui_scale(1440.0f), 1.2f, 1e-6f);
    GIANT_CHECK(EditorLayout::auto_ui_scale(100000.0f) == 2.5f);
    GIANT_CHECK(EditorLayout::auto_ui_scale(0.0f) == 1.0f && EditorLayout::auto_ui_scale(NAN) == 1.0f);
    // The system's display scaling (Windows at 125% and more), where it asks for more than the height does...
    GIANT_CHECK(EditorLayout::auto_ui_scale(1080.0f, 1.0f) == 1.0f && EditorLayout::auto_ui_scale(1080.0f, 1.25f) == 1.25f);
    GIANT_CHECK(EditorLayout::auto_ui_scale(1440.0f, 1.5f) == 1.5f && EditorLayout::auto_ui_scale(2160.0f, 3.0f) == 3.0f);
    GIANT_CHECK_NEAR(EditorLayout::auto_ui_scale(2160.0f, 1.5f), 1.8f, 1e-6f);
    // ...and only as far as the window still holds the UI.
    GIANT_CHECK_NEAR(EditorLayout::auto_ui_scale(1080.0f, 3.0f), 1.55f, 1e-6f);
    GIANT_CHECK(EditorLayout::auto_ui_scale(700.0f, 2.0f) == 1.0f && EditorLayout::auto_ui_scale(1080.0f, NAN) == 1.0f);
    // In twentieths: a window being resized does not change it every pixel.
    GIANT_CHECK(EditorLayout::auto_ui_scale(1500.0f) == EditorLayout::auto_ui_scale(1505.0f));
    EditorLayout layout;
    GIANT_CHECK(layout.ui_scale(2160.0f) == EditorLayout::auto_ui_scale(2160.0f));
    GIANT_CHECK(layout.set_ui_scale_setting(1.5f) && layout.ui_scale(2160.0f) == 1.5f);
    GIANT_CHECK(!layout.set_ui_scale_setting(0.2f) && !layout.set_ui_scale_setting(9.0f) && !layout.set_ui_scale_setting(NAN));
    GIANT_CHECK(layout.ui_scale_setting() == 1.5f);
    GIANT_CHECK(layout.set_ui_scale_setting(0.0f) && layout.ui_scale(1080.0f) == 1.0f);
}

GIANT_TEST("editor layout: open panels, the preset and the UI's size are kept and read back; bad lines are ignored") {
    Fixture f;
    f.state.layout.set_open("Log", false);
    f.state.layout.set_open("Engine", true);
    (void)f.state.layout.set_ui_scale_setting(1.25f);
    (void)f.state.layout.apply_preset("Big viewport");
    f.state.layout.set_open("Engine", true);
    const std::vector<std::string> lines = f.state.layout.settings_lines();

    Fixture g;
    for (const std::string& line : lines) g.state.layout.read_setting_line(line);
    GIANT_CHECK(g.state.layout.find("Outliner")->open && g.state.layout.find("Details")->open);
    GIANT_CHECK(g.state.layout.find("Engine")->open && !g.state.layout.find("Log")->open);
    GIANT_CHECK(g.state.layout.preset() == "Big viewport");
    GIANT_CHECK(g.state.layout.ui_scale_setting() == 1.25f);
    GIANT_CHECK(!g.state.layout.take_dock_request()); // the saved docking is ImGui's own: not rebuilt

    g.state.layout.read_setting_line("UiScale=banana");
    g.state.layout.read_setting_line("UiScale=99");
    g.state.layout.read_setting_line("Preset=Nope");
    g.state.layout.read_setting_line("no equals sign");
    g.state.layout.read_setting_line("Unknown=1");
    GIANT_CHECK(g.state.layout.ui_scale_setting() == 1.25f && g.state.layout.preset() == "Big viewport");
    g.state.layout.read_setting_line("Open= Log , Nope,");
    g.state.layout.read_setting_line("Closed=Outliner");
    GIANT_CHECK(g.state.layout.find("Log")->open && !g.state.layout.find("Outliner")->open);
    GIANT_CHECK(g.state.layout.settings_read());
    // What the docked places were sized for.
    GIANT_CHECK(!g.state.layout.dock_frame().valid());
    f.state.layout.set_dock_frame({3765.5f, 2003.0f, 27.0f});
    for (const std::string& line : f.state.layout.settings_lines()) g.state.layout.read_setting_line(line);
    GIANT_CHECK((g.state.layout.dock_frame() == DockFrame{3765.5f, 2003.0f, 27.0f}));
    for (const char* bad : {"Docked=", "Docked=1,2", "Docked=1600,900,15,3", "Docked=nan,900,15", "Docked=0,0,0", "Docked=1600,900,x"}) {
        g.state.layout.read_setting_line(bad);
        GIANT_CHECK((g.state.layout.dock_frame() == DockFrame{3765.5f, 2003.0f, 27.0f}));
    }
    GIANT_CHECK(!Fixture().state.layout.settings_read());
}

GIANT_TEST("editor layout: muting is kept between runs; a run started muted is not kept") {
    Fixture f;
    GIANT_CHECK(!f.state.layout.muted());
    f.state.layout.set_muted(true);
    Fixture g;
    for (const std::string& line : f.state.layout.settings_lines()) g.state.layout.read_setting_line(line);
    GIANT_CHECK(g.state.layout.muted());
    g.state.layout.read_setting_line("Muted=banana");
    GIANT_CHECK(g.state.layout.muted());

    // --muted: muted for the run alone, what is kept unchanged.
    Fixture h;
    h.state.layout.mute_for_run();
    GIANT_CHECK(h.state.layout.muted() && !h.state.layout.muted_setting());
    Fixture i;
    for (const std::string& line : h.state.layout.settings_lines()) i.state.layout.read_setting_line(line);
    GIANT_CHECK(!i.state.layout.muted());
    // Set by the person or a command: that is what holds, and is kept.
    h.state.layout.set_muted(false);
    GIANT_CHECK(!h.state.layout.muted());
    GIANT_CHECK(f.state.layout.to_json()["muted"] == true);
}

GIANT_TEST("editor layout: a panel added since the kept settings were written keeps its own default") {
    Fixture f;
    (void)f.state.layout.apply_preset("Big viewport");
    const std::vector<std::string> lines = f.state.layout.settings_lines();
    Fixture g;
    PanelSpec added = panel("Asset browser", "Tools", DockSlot::bottom);
    GIANT_CHECK(g.state.layout.add_panel(added));
    for (const std::string& line : lines) g.state.layout.read_setting_line(line);
    GIANT_CHECK(g.state.layout.find("Asset browser")->open); // new: open, as it was added
    GIANT_CHECK(!g.state.layout.find("Log")->open);           // closed when the settings were kept
    GIANT_CHECK(g.state.layout.find("Outliner")->open);
}

GIANT_TEST("editor layout: the automatic UI size follows a resized window once it has held still") {
    EditorLayout layout;
    GIANT_CHECK(layout.settled_ui_scale(1080.0f, 10.0) == 1.0f); // the first height at once
    GIANT_CHECK(layout.settled_ui_scale(2160.0f, 10.1) == 1.0f); // being resized
    GIANT_CHECK(layout.settled_ui_scale(1800.0f, 10.2) == 1.0f);
    GIANT_CHECK(layout.settled_ui_scale(2160.0f, 10.3) == 1.0f);
    GIANT_CHECK(layout.settled_ui_scale(2160.0f, 10.3 + EditorLayout::k_resize_settle_seconds) == EditorLayout::auto_ui_scale(2160.0f));
    // Dragged onto a screen at 200%, and back before it held still: nothing is made anew on the way.
    GIANT_CHECK(layout.settled_ui_scale(1440.0f, 12.0) == EditorLayout::auto_ui_scale(2160.0f));
    GIANT_CHECK(layout.settled_ui_scale(1440.0f, 12.4) == 1.2f);
    GIANT_CHECK(layout.settled_ui_scale(1440.0f, 13.0, 2.0f) == 1.2f);
    GIANT_CHECK(layout.settled_ui_scale(1440.0f, 13.1) == 1.2f);
    GIANT_CHECK(layout.settled_ui_scale(1440.0f, 14.0, 2.0f) == 1.2f);
    GIANT_CHECK(layout.settled_ui_scale(1440.0f, 14.4, 2.0f) == 2.0f);
    (void)layout.set_ui_scale_setting(2.0f);
    GIANT_CHECK(layout.settled_ui_scale(1080.0f, 20.0) == 2.0f); // set: the window's height does not matter
}

GIANT_TEST("layout commands: list, show and hide a panel, pick a layout and the UI's size") {
    Fixture f;
    ai::CommandResult r = f.run("list_panels");
    GIANT_CHECK(r.ok && r.value["panels"].size() == 4 && r.value["panels"][0]["name"] == "Outliner");
    GIANT_CHECK(r.value["panels"][3]["open"] == false && r.value["panels"][2]["slot"] == "bottom");
    GIANT_CHECK(r.value["presets"].size() == 2 && r.value["preset"] == "Default");

    r = f.run("show_panel", {{"name", "Engine"}});
    GIANT_CHECK(r.ok && f.state.layout.find("Engine")->open);
    r = f.run("show_panel", {{"name", "Engine"}, {"open", false}});
    GIANT_CHECK(r.ok && !f.state.layout.find("Engine")->open);
    r = f.run("show_panel", {{"name", "Nope"}});
    GIANT_CHECK(!r.ok);

    r = f.run("set_editor_layout", {{"preset", "Big viewport"}, {"ui_scale", 2.0}});
    GIANT_CHECK(r.ok && r.value["preset"] == "Big viewport" && f.state.layout.ui_scale_setting() == 2.0f);
    GIANT_CHECK(!f.state.layout.find("Log")->open);
    r = f.run("set_editor_layout", {{"ui_scale", 0.3}});
    GIANT_CHECK(!r.ok && f.state.layout.ui_scale_setting() == 2.0f);
    r = f.run("set_editor_layout", {{"preset", "Nope"}});
    GIANT_CHECK(!r.ok && f.state.layout.preset() == "Big viewport");
    // Refused as a whole: a good size with a bad layout changes nothing.
    r = f.run("set_editor_layout", {{"preset", "Nope"}, {"ui_scale", 1.5}});
    GIANT_CHECK(!r.ok && f.state.layout.ui_scale_setting() == 2.0f);
    // Docked again as they are: nothing opened or closed.
    (void)f.state.layout.take_dock_request();
    f.state.layout.set_open("Log", true);
    r = f.run("set_editor_layout", {{"redock", true}});
    GIANT_CHECK(r.ok && f.state.layout.find("Log")->open && f.state.layout.take_dock_request() == std::optional<std::string>("Big viewport"));
    // View state: nothing to undo.
    GIANT_CHECK(!f.commands.can_undo());
}

GIANT_TEST("editor layout: everything the Add menu places is an entity the scene accepts") {
    Fixture f;
    for (const Placeable& p : default_placeables()) GIANT_CHECK(f.state.layout.add_placeable(p));
    GIANT_CHECK(!f.state.layout.add_placeable(default_placeables().front())); // taken
    GIANT_CHECK(f.state.layout.placeable_groups().front() == "Shapes");
    for (const Placeable& p : f.state.layout.placeables()) {
        Json args = p.args;
        args["position"] = Json::array({0.0, 1.0, 0.0});
        const ai::CommandResult r = f.run("create_entity", args);
        if (!r.ok) std::fprintf(stderr, "%s: %s\n", p.name.c_str(), r.error.c_str());
        GIANT_CHECK(r.ok);
    }
    GIANT_CHECK(f.state.scene.entities().size() == default_placeables().size());
    // A pane of glass is among them, under Surface beside the mirror: clear, uncoated glass.
    bool pane = false;
    for (const Placeable& p : default_placeables()) {
        if (p.name != "Glass pane") continue;
        pane = p.group == "Surface" && p.args.value("glass", false) && !p.args.contains("metallic");
    }
    GIANT_CHECK(pane);
}

GIANT_TEST("editor layout: list_details_cards lists the built-in cards and those added, or those a thing shows") {
    Fixture f;
    DetailsCardSpec wet;
    wet.title = "Wetness";
    wet.settings = {"Wetness"};
    wet.shows = [](const world::Entity& e) { return e.shape == world::Shape::plane; };
    wet.draw = [](const world::Entity&, DetailsEdit&) {};
    GIANT_CHECK(f.state.details_cards.add(wet));
    ai::CommandResult r = f.run("list_details_cards");
    GIANT_CHECK(r.ok && r.value["cards"].size() == 2 && r.value["cards"][0]["title"] == "Grime" &&
                r.value["cards"][1]["title"] == "Wetness"); // (Grime: the scene commands' own, grime_card.h)
    GIANT_CHECK(r.value["built_in"].size() == 7);
    r = f.run("create_entity", {{"shape", "cube"}});
    GIANT_CHECK(r.ok);
    const Json cube = r.value["id"];
    r = f.run("list_details_cards", {{"id", cube}});
    GIANT_CHECK(r.ok && r.value["cards"].size() == 1 && r.value["cards"][0]["title"] == "Grime"); // a cube is not a plane
    r = f.run("create_entity", {{"shape", "decal"}});
    GIANT_CHECK(r.ok && f.run("list_details_cards", {{"id", r.value["id"]}}).value["cards"].empty()); // (no grime of its own)
    GIANT_CHECK(!f.run("list_details_cards", {{"id", 999999}}).ok);
    GIANT_CHECK(f.state.details_cards.remove("Wetness") && !f.state.details_cards.remove("Wetness"));
    GIANT_CHECK(f.run("list_details_cards").value["cards"].size() == 1);
}
