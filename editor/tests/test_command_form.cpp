// The form a command's schema makes (ui/command_form.h): what kind of control each argument gets, its
// words, and that every command the editor has can be shown and starts from values it takes.
#include "../src/editor_commands.h"
#include "../src/ui/command_form.h"
#include "../src/ui/command_section.h"
#include "../src/ui/file_menu.h"
#include "../src/ui/light_sections.h"
#include "../src/ui/setting_tips.h"

#include "giant_test.h"

#include <cctype>
#include <cstdio>
#include <set>
#include <string>

using namespace giant;
using namespace giant::editor;
using ai::Json;

GIANT_TEST("command form: each argument's control by its schema") {
    const auto kind = [](const char* name, const char* schema) { return field_kind(name, Json::parse(schema)); };
    GIANT_CHECK(kind("on", R"({"type":"boolean"})") == FieldKind::check);
    GIANT_CHECK(kind("shape", R"({"type":"string","enum":["box","sphere"]})") == FieldKind::choice);
    GIANT_CHECK(kind("label", R"({"type":"string"})") == FieldKind::text);
    GIANT_CHECK(kind("count", R"({"type":"integer"})") == FieldKind::whole);
    GIANT_CHECK(kind("entity", R"({"type":"integer","minimum":0})") == FieldKind::entity);
    GIANT_CHECK(kind("wet", R"({"type":["number","null"]})") == FieldKind::number); // (null: automatic)
    GIANT_CHECK(kind("position", R"({"type":"array","minItems":3,"maxItems":3,"items":{"type":"number"}})") == FieldKind::triple);
    GIANT_CHECK(kind("base_color", R"({"type":"array","minItems":3,"maxItems":3,"items":{"type":"number"}})") == FieldKind::colour);
    GIANT_CHECK(kind("from", R"({"type":"array","minItems":2,"maxItems":2,"items":{"type":"number"}})") == FieldKind::pair);
    GIANT_CHECK(kind("size", R"({"type":["array","number"]})") == FieldKind::triple);
    GIANT_CHECK(kind("tags", R"({"type":"array","items":{"type":"string"}})") == FieldKind::words);
    GIANT_CHECK(kind("ids", R"({"type":"array","items":{"type":"integer"}})") == FieldKind::entities);
    GIANT_CHECK(kind("on_enter", R"({"type":"array","items":{"type":"object","properties":{"command":{"type":"string"},"args":{"type":"object"}}}})") == FieldKind::actions);
    GIANT_CHECK(kind("rotation", R"({"type":"object","properties":{"yaw":{"type":"number"}}})") == FieldKind::group);
    GIANT_CHECK(kind("args", R"({"type":"object"})") == FieldKind::json);
    GIANT_CHECK(kind("points", R"({"type":"array","items":{"type":"array"}})") == FieldKind::list);
    GIANT_CHECK(kind("heights", R"({"type":"array","items":{"type":"number"}})") == FieldKind::json); // (thousands)
    GIANT_CHECK(kind("kind", R"({"enum":["lake","river"]})") == FieldKind::choice && kind("samples", R"({"type":"integer","enum":[4,8]})") == FieldKind::choice);
    GIANT_CHECK(kind("leader", R"({"oneOf":[{"type":"integer"},{"type":"string"}]})") == FieldKind::json);
    GIANT_CHECK(kind("anything", "{}") == FieldKind::json);
}

GIANT_TEST("command form: an argument's words come from what the command says of it") {
    GIANT_CHECK(field_label("on_enter") == "On enter" && field_label("") == "");
    const char* about = "Sets a zone: `blend` metres in from its edges (0 to 100; default 1); `wet`: how much. `once` is the last";
    GIANT_CHECK(field_help(about, "blend") == "Metres in from its edges (0 to 100; default 1)"); // (a semicolon in brackets ends nothing)
    GIANT_CHECK(field_help(about, "wet") == "How much");
    GIANT_CHECK(field_help(about, "once") == "Is the last");
    GIANT_CHECK(field_help(about, "end").empty()); // (only as a whole name)
    GIANT_CHECK(field_help("", "blend").empty());
    // Plain words, unless another field has them already.
    const Json zone = {{"yaw", Json::object()}, {"wet", Json::object()}}, key = {{"yaw", Json::object()}, {"rotation", Json::object()}};
    GIANT_CHECK(field_label("yaw", zone) == "Rotation" && field_label("wet", zone) == "Echo amount" && field_label("yaw", key) == "Yaw");
    // What an id is of: an entity, a person, or neither.
    GIANT_CHECK(field_kind("id", {{"type", "integer"}}) == FieldKind::entity);
    GIANT_CHECK(field_kind("id", {{"type", "integer"}, {"x-ref", "person"}}) == FieldKind::person);
    GIANT_CHECK(field_kind("id", {{"type", "integer"}, {"x-ref", "node"}}) == FieldKind::whole);
    GIANT_CHECK(field_start("id", {{"type", "integer"}, {"x-ref", "person"}}, Json(), 7).is_null()); // (never the entity picked)
    GIANT_CHECK(field_start("radius", {{"type", "number"}, {"exclusiveMinimum", 0}}, Json(), 0) > 0.0);
    const char* passing = "A new name makes one, which needs `position`); of `sound` and `position`: say `sound` too. `position` (metres) is its middle.";
    GIANT_CHECK(field_help(passing, "position") == "Say sound too" || field_help(passing, "position") == "(metres) is its middle"); // (not ")")
    GIANT_CHECK(value_text(Json(0.25)) == "0.25" && value_text(Json()) == "none" && value_text(Json("a")) == "a");
    const Json schema = Json::parse(R"({"required":["name"],"properties":{"wet":{},"name":{},"position":{},"enabled":{}}})");
    const std::vector<std::string> order = field_order(schema);
    GIANT_CHECK(order.size() == 4 && order[0] == "name" && order[1] == "enabled" && order[2] == "position" && order[3] == "wet");
}

GIANT_TEST("command form: a from-and-to starts where its numbers may be, a scale at 1") {
    const auto pair = [](double lo, double hi) {
        return Json{{"type", "array"}, {"minItems", 2}, {"maxItems", 2}, {"items", {{"type", "number"}, {"minimum", lo}, {"maximum", hi}}}};
    };
    GIANT_CHECK(field_kind("scale", pair(0.0001, 10)) == FieldKind::pair);
    GIANT_CHECK(field_start("scale", pair(0.0001, 10), Json(), 0) == Json::array({1.0, 1.0}));
    GIANT_CHECK(field_start("heights", pair(-5, 5), Json(), 0) == Json::array({0.0, 0.0}));
    GIANT_CHECK(field_start("heights", pair(2, 5), Json(), 0) == Json::array({2.0, 2.0}));
}

GIANT_TEST("command form: every command of the editor has a form whose starting values it takes") {
    ai::CommandRegistry commands;
    EditorState state;
    register_editor_commands(commands, state);
    const Json ahead = {1.0, 2.0, 3.0};
    usize fields = 0, as_json = 0, no_words = 0, shown = 0;
    for (const ai::CommandDesc& c : commands.commands()) {
        const auto properties = c.input_schema.find("properties");
        if (properties == c.input_schema.end()) continue;
        ++shown;
        GIANT_CHECK(field_order(c.input_schema).size() == properties->size());
        Json args = Json::object();
        const auto required = c.input_schema.find("required");
        if (required != c.input_schema.end()) {
            for (const Json& r : *required) args[r.get<std::string>()] = field_start(r.get<std::string>(), (*properties)[r.get<std::string>()], ahead, 7);
        }
        std::set<std::string> labels;
        for (const auto& [name, schema] : properties->items()) {
            ++fields;
            if (field_kind(name, schema) == FieldKind::json) {
                ++as_json;
                std::printf("  as JSON: %s.%s\n", c.name.c_str(), name.c_str());
            }
            GIANT_CHECK(labels.insert(field_label(name, *properties)).second); // (two alike: the second could not be changed)
            const std::string help = field_help(c.description, name);
            if (help.empty() && !schema.contains("description")) ++no_words;
            // (Never the tail of a sentence about something else: ")", "and position)".)
            const bool whole = help.empty() || (std::isalnum(static_cast<unsigned char>(help[0])) != 0 && !(help[0] >= 'a' && help[0] <= 'z')) ||
                               help[0] == '(' || help[0] == '"' || help[0] == '-';
            if (!whole) std::printf("%s.%s: %s\n", c.name.c_str(), name.c_str(), help.c_str());
            GIANT_CHECK(whole);
            // The value a control gives has the type the schema asks for (a list too short to start with, or
            // text still to be written, is what the person fills in).
            const Json start = field_start(name, schema, ahead, 7);
            const FieldKind kind = field_kind(name, schema);
            if (kind == FieldKind::json || kind == FieldKind::text || kind == FieldKind::words || kind == FieldKind::actions || kind == FieldKind::group || kind == FieldKind::list || kind == FieldKind::person) continue;
            Json only = {{"type", "object"}, {"properties", {{name, schema}}}};
            const std::string wrong = ai::validate_args(only, {{name, start}});
            if (!wrong.empty()) std::printf("%s.%s: %s (%s)\n", c.name.c_str(), name.c_str(), wrong.c_str(), start.dump().c_str());
            GIANT_CHECK(wrong.empty());
        }
    }
    std::printf("command form: %zu commands with arguments, %zu fields, %zu of them written as JSON, %zu with no words of their own\n", shown, fields, as_json, no_words);
    GIANT_CHECK(shown > 250 && as_json * 25 < fields); // (nearly all have a control made for them)
}

GIANT_TEST("command form: a lake, a river and a trail are made from points added one by one") {
    ai::CommandRegistry commands;
    EditorState state;
    register_editor_commands(commands, state);
    Json ahead = {10.0, 2.0, 30.0};
    const auto of = [&](const char* command, const char* name) -> const Json& { return commands.find(command)->input_schema["properties"][name]; };
    Json outline = Json::array();
    grow_list("outline", of("create_water", "outline"), outline, ahead, 0);
    while (outline.size() < 3) grow_list("outline", of("create_water", "outline"), outline, ahead, 0);
    GIANT_CHECK(outline[0] == Json::array({10.0, 30.0}));
    const auto lake = commands.execute("create_water", {{"name", "mere"}, {"kind", "lake"}, {"level", 1.0}, {"outline", outline}});
    if (!lake.ok) std::printf("lake: %s %s\n", lake.error.c_str(), outline.dump().c_str());
    GIANT_CHECK(lake.ok);
    // One more stands where the camera went, or past the last while it stays.
    ahead[0] = 60.0;
    grow_list("outline", of("create_water", "outline"), outline, ahead, 0);
    GIANT_CHECK(outline.back() == Json::array({60.0, 30.0}));
    grow_list("outline", of("create_water", "outline"), outline, ahead, 0);
    GIANT_CHECK(outline.back() == Json::array({65.0, 30.0}));

    Json path = Json::array();
    grow_list("path", of("create_water", "path"), path, ahead, 0);
    grow_list("path", of("create_water", "path"), path, ahead, 0);
    GIANT_CHECK(path.size() >= 2 && path[0].is_object());
    const std::string wrong = ai::validate_args(commands.find("create_water")->input_schema, {{"name", "brook"}, {"kind", "river"}, {"path", path}});
    if (!wrong.empty()) std::printf("river: %s %s\n", wrong.c_str(), path.dump().c_str());
    GIANT_CHECK(wrong.empty());

    // Colours of people's clothes are no points, and a list has its limit.
    Json tints = Json::array();
    grow_list("tints", of("set_person_look", "tints"), tints, ahead, 0);
    GIANT_CHECK(tints == Json::parse("[[1.0,1.0,1.0]]"));
    Json two = Json::array({Json::array({0.0, 0.0}), Json::array({1.0, 1.0})});
    grow_list("points", Json::parse(R"({"type":"array","maxItems":2,"items":{"type":"array","minItems":2,"maxItems":2,"items":{"type":"number"}}})"), two, ahead, 0);
    GIANT_CHECK(two.size() == 2);
}

GIANT_TEST("command form: a trigger's command that misses something is said, not run") {
    ai::CommandRegistry commands;
    EditorState state;
    register_editor_commands(commands, state);
    GIANT_CHECK(!action_problem(commands, {{"command", "show_toast"}, {"args", {{"text", ""}}}}).empty());
    GIANT_CHECK(action_problem(commands, {{"command", "show_toast"}, {"args", {{"text", "Hello"}}}}).empty());
    GIANT_CHECK(!action_problem(commands, {{"command", "no_such"}, {"args", Json::object()}}).empty());
    GIANT_CHECK(action_problem(commands, {{"command", "grow"}, {"args", {{"id", "$other"}, {"by", 2.0}}}}).empty()); // (whoever set it off)
    GIANT_CHECK(!action_problem(commands, {{"command", "grow"}, {"args", {{"id", 0}, {"by", 2.0}}}}).empty());
}

GIANT_TEST("engine sections: each settings card's command, and each test's arguments, are ones the editor has") {
    ai::CommandRegistry commands;
    EditorState state;
    register_editor_commands(commands, state);
    add_engine_sections(commands, state);
    add_engine_placed_cards(commands, state);
    std::printf("engine sections: %zu cards on the Game panel, %zu tests\n", state.sections.of("Game").size(), state.tests.actions().size());
    GIANT_CHECK(state.sections.of("Game").size() == 11 && state.tests.actions().size() == 19);
    GIANT_CHECK(state.placed.cards("trigger").size() == 1 && state.placed.cards("camera_rig").size() == 1);
    for (const TestAction& a : state.tests.actions()) {
        const ai::CommandDesc* c = commands.find(a.command);
        GIANT_CHECK(c != nullptr);
        Json args = TestActions::args_for(a, state);
        if (args.contains("id")) args["id"] = 7; // (something picked)
        const std::string wrong = ai::validate_args(c->input_schema, args);
        if (!wrong.empty()) std::printf("%s: %s\n", a.name.c_str(), wrong.c_str());
        GIANT_CHECK(wrong.empty());
    }
    // The footprints' settings each say what they are when pointed at.
    const ai::CommandDesc* prints = commands.find("set_footprints");
    GIANT_CHECK(prints != nullptr);
    for (const char* field : {"on", "depth", "reach", "most"}) {
        const Json& schema = prints->input_schema["properties"][field];
        GIANT_CHECK(schema.contains("description") && !schema["description"].get<std::string>().empty());
    }
    PanelSpec panel;
    panel.name = "Commands";
    GIANT_CHECK(state.layout.add_panel(std::move(panel)));
    GIANT_CHECK(commands.execute("show_command", {{"name", "grow"}}, {}).ok && state.command_form == "grow");
    GIANT_CHECK(!commands.execute("show_command", {{"name", "no_such"}}, {}).ok);
    GIANT_CHECK(!commands.execute("find_setting", {{"text", "Sway"}}, {}).ok); // no Details panel yet
    PanelSpec details;
    details.name = "Details";
    GIANT_CHECK(state.layout.add_panel(std::move(details)));
    // find_setting hands the Details panel's find box its text, an empty one too.
    GIANT_CHECK(commands.execute("find_setting", {{"text", "Sway"}}, {}).ok && state.find_setting == "Sway");
    GIANT_CHECK(commands.execute("find_setting", {{"text", ""}}, {}).ok && state.find_setting == "");
    GIANT_CHECK(!commands.execute("find_setting", {{"text", std::string(64, 'a')}}, {}).ok);
}

GIANT_TEST("light sections: the Lighting panel has bounce light, glowing things, shadows and shafts, each setting with its tip") {
    EditorState state;
    add_light_sections(state);
    const std::vector<const PanelSection*> sections = state.sections.of("Lighting");
    GIANT_CHECK(sections.size() == 4 && sections[0]->title == "Bounce light" && sections[1]->title == "Glowing things" && sections[2]->title == "Shadows" &&
                sections[3]->title == "Light shafts");
    for (const PanelSection* s : sections) {
        for (const std::string& setting : s->settings) GIANT_CHECK(!setting_tip("Lighting", setting).empty());
    }
    add_light_sections(state); // (twice adds nothing)
    GIANT_CHECK(state.sections.of("Lighting").size() == 4);
}

GIANT_TEST("file menu: work not saved is asked about before it could be lost, and what was asked for goes on after") {
    ai::CommandRegistry commands;
    EditorState state;
    int opened = 0, closed = 0, made = 0;
    std::string folder;
    (void)commands.add({"open_world", "Opens.", Json{{"type", "object"}}, false, [&](const Json& args, ai::CommandContext&) {
                      ++opened;
                      folder = args.value("folder", std::string());
                      return ai::CommandResult::success({});
                  }});
    (void)commands.add({"quit_editor", "Quits.", Json{{"type", "object"}}, false, [&](const Json&, ai::CommandContext&) {
                      ++closed;
                      return ai::CommandResult::success({});
                  }});
    (void)commands.add({"new_scene", "Empties.", Json{{"type", "object"}}, false, [&](const Json&, ai::CommandContext&) {
                            ++made;
                            return ai::CommandResult::success({});
                        }});
    bool unsaved = false, world = false;
    FileMenu menu(commands, state, {[&] { return unsaved; }, [] { return true; }, [&] { return world; }, [] {}});
    menu.open("worlds/a");
    GIANT_CHECK(opened == 1 && folder == "worlds/a" && !menu.ask_to_close()); // (nothing to lose: at once)
    unsaved = true;
    menu.open("worlds/b");
    GIANT_CHECK(opened == 1); // (asked first)
    menu.saved_as(true);
    GIANT_CHECK(opened == 2 && folder == "worlds/b");
    GIANT_CHECK(menu.ask_to_close() && closed == 0);
    menu.saved_as(false); // (called off)
    menu.saved_as(true);  // (a save later of its own closes nothing)
    GIANT_CHECK(closed == 0 && opened == 2);
    GIANT_CHECK(menu.ask_to_close());
    menu.saved_as(true);
    GIANT_CHECK(closed == 1);
    // A new scene: a world with work not saved is asked about, a scene that is none comes back with Undo.
    menu.fresh();
    GIANT_CHECK(made == 1);
    world = true;
    menu.fresh();
    GIANT_CHECK(made == 1);
    menu.saved_as(true);
    GIANT_CHECK(made == 2);
}

GIANT_TEST("command form: the commands about people ask for a person, not for an entity") {
    ai::CommandRegistry commands;
    EditorState state;
    register_editor_commands(commands, state);
    for (const char* name : {"set_person", "follow_person", "send_person", "stop_person", "get_travel"}) {
        const ai::CommandDesc* c = commands.find(name);
        GIANT_CHECK(c != nullptr);
        if (c != nullptr) GIANT_CHECK(field_kind("id", c->input_schema["properties"]["id"]) == FieldKind::person);
    }
}
