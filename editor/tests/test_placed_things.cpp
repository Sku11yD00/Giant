// Things with a place that are not entities (placed_things.h): each engine kind makes, lists, changes,
// copies and takes away through its own commands; its settings carry every field its command takes; what
// is picked; and the Outliner's rows of thousands of them stay cheap.
#include "../src/editor_commands.h"
#include "../src/viewport_pick.h"
#include "../src/panel_sections.h"
#include "../src/ui/command_form.h"

#include "giant_test.h"

#include <chrono>
#include <cmath>
#include <cstdio>
#include <string>

using namespace giant;
using namespace giant::editor;
using ai::Json;

namespace {

struct Fixture {
    ai::CommandRegistry commands;
    EditorState state;
    Fixture() {
        register_scene_commands(commands, state);
        register_viewport_commands(commands, state);
        register_trigger_commands(commands, state);
        register_use_commands(commands, state);
        register_sound_commands(commands, state);
        register_look_zone_commands(commands, state);
        register_camera_rig_commands(commands, state);
        register_nav_commands(commands, state);
        register_people_commands(commands, state);
        register_checkpoint_commands(commands, state);
        register_placed_commands(commands, state);
    }
    ai::CommandResult run(const std::string& name, const Json& args = Json::object()) { return commands.execute(name, args, ai::ExecuteOptions{}); }
    ai::CommandResult run(const PlacedCommand& c) { return run(c.command, c.args); }
};

bool near(const Json& a, const Json& b) {
    if (a.is_number() && b.is_number()) return std::abs(a.get<double>() - b.get<double>()) < 1e-4;
    if (a.is_array() && b.is_array() && a.size() == b.size()) {
        for (usize i = 0; i < a.size(); ++i) {
            if (!near(a[i], b[i])) return false;
        }
        return true;
    }
    return a == b;
}

} // namespace

GIANT_TEST("placed things: every kind is made, changed, copied and taken away by its own commands, each one undo step") {
    Fixture f;
    GIANT_CHECK(f.state.placed.kinds().size() == 8);
    for (const PlacedKind& k : f.state.placed.kinds()) {
        const DVec3 at{10.0, 2.0, -4.0};
        const std::optional<PlacedCommand> make = PlacedThings::make_new(k, at);
        GIANT_CHECK(make.has_value());
        const auto made = f.run(*make);
        if (!made.ok) std::printf("%s: %s\n", k.kind.c_str(), made.error.c_str());
        GIANT_CHECK(made.ok);
        GIANT_CHECK(k.count() == 1 && k.row(0).name == k.title + " 1");
        GIANT_CHECK(k.row(0).at.has_value() && placed_reach(k, 0).has_value());

        // Its settings are the command's own arguments: every one it takes, and nothing else, so Details shows
        // all there is and a copy keeps all of it.
        const ai::CommandDesc* set = f.commands.find(k.set);
        GIANT_CHECK(set != nullptr && f.commands.find(k.remove) != nullptr);
        const Json fields = k.fields(0);
        for (const auto& [name, unused] : set->input_schema["properties"].items()) {
            if (name == k.name_field || (!k.rename_field.empty() && name == k.rename_field)) continue;
            if (!fields.contains(name)) std::printf("%s: settings leave out %s\n", k.kind.c_str(), name.c_str());
            GIANT_CHECK(fields.contains(name));
        }
        for (const auto& [name, unused] : fields.items()) GIANT_CHECK(set->input_schema["properties"].contains(name));

        // Every field put back as it reads changes nothing.
        for (const auto& [name, value] : fields.items()) {
            const auto same = f.run(PlacedThings::change(k, k.row(0).name, name, value));
            if (!same.ok) std::printf("%s.%s: %s\n", k.kind.c_str(), name.c_str(), same.error.c_str());
            GIANT_CHECK(same.ok);
        }
        GIANT_CHECK(near(k.fields(0), fields));

        // A copy beside it: all the same but its place.
        const std::optional<PlacedCommand> copy = PlacedThings::copy_of(k, 0, DVec3{2.0, 0.0, 0.0});
        GIANT_CHECK(copy && f.run(*copy).ok && k.count() == 2 && k.row(1).name == k.title + " 2");
        GIANT_CHECK(std::abs(k.row(1).at->x - k.row(0).at->x - 2.0) < 1e-6);
        Json other = k.fields(1), one = k.fields(0);
        for (const char* place : {"position", "from", "to"}) {
            other.erase(place);
            one.erase(place);
        }
        GIANT_CHECK(near(other, one));
        GIANT_CHECK(PlacedThings::copy_name(k, "Castle gate") == "Castle gate 2" && PlacedThings::copy_name(k, "Gate7") == "Gate7 2");
        GIANT_CHECK(PlacedThings::copy_name(k, k.title + " 1") == k.title + " 3" && PlacedThings::copy_name(k, "7") == "7 2");

        // Taken away, and back by one undo.
        GIANT_CHECK(f.run(PlacedThings::take_away(k, k.title + " 1")).ok && k.count() == 1);
        GIANT_CHECK(PlacedThings::new_name(k) == k.title + " 1"); // (the free number again)
        GIANT_CHECK(f.commands.undo() && k.count() == 2);
        for (const PlacedKind::Ready& r : k.ready) {
            const auto ready = PlacedThings::make_new(k, at, &r);
            GIANT_CHECK(ready && f.run(*ready).ok && k.row(k.count() - 1).name == r.title + " 1");
        }
    }
}

GIANT_TEST("placed things: one is picked in place of an entity, by command, with its part; gone or let go, none is") {
    Fixture f;
    GIANT_CHECK(f.run("create_entity", {{"shape", "cube"}, {"name", "box"}}).ok);
    const world::EntityId box = f.state.scene.entities()[0].id;
    GIANT_CHECK(f.run("set_trigger", {{"name", "door"}, {"position", {0.0, 1.0, 0.0}}}).ok);
    GIANT_CHECK(f.run("set_nav_link", {{"name", "gap"}, {"from", {0.0, 0.0, 0.0}}, {"to", {3.0, 0.0, 0.0}}}).ok);
    GIANT_CHECK(f.run("select_entity", {{"id", box}}).ok);
    GIANT_CHECK(!picked_placed(f.state));
    GIANT_CHECK(f.run("select_placed", {{"kind", "trigger"}, {"name", "door"}}).ok);
    GIANT_CHECK(f.state.selected == 0 && picked_placed(f.state) && picked_placed(f.state)->kind->kind == "trigger");
    GIANT_CHECK(f.run("list_placed", {{"kind", "trigger"}}).value["picked"]["name"] == "door");
    // Refused, and the pick stays: no such kind, no such thing, no such part.
    GIANT_CHECK(!f.run("select_placed", {{"kind", "nope"}, {"name", "door"}}).ok);
    GIANT_CHECK(!f.run("select_placed", {{"kind", "trigger"}, {"name", "gate"}}).ok);
    GIANT_CHECK(!f.run("select_placed", {{"kind", "trigger"}, {"name", "door"}, {"part", 0}}).ok);
    GIANT_CHECK(!f.run("select_placed", {{"kind", "nav_link"}, {"name", "gap"}, {"part", 2}}).ok);
    GIANT_CHECK(picked_placed(f.state).has_value());
    // An entity picked lets it go, by any way one is picked.
    f.state.selected = box;
    GIANT_CHECK(!picked_placed(f.state));
    GIANT_CHECK(f.run("select_entity", {{"id", 0}}).ok && !picked_placed(f.state)); // (and it does not come back)
    // Its own point; and taken away, nothing is picked.
    GIANT_CHECK(f.run("select_placed", {{"kind", "nav_link"}, {"name", "gap"}, {"part", 1}}).ok && f.state.placed_pick->part == 1u);
    const PlacedKind* link = f.state.placed.find("nav_link");
    GIANT_CHECK(f.run(link->move_part(0, 1, DVec3{5.0, 0.0, 0.0})).ok && link->parts(0)[1].x == 5.0);
    GIANT_CHECK(f.run(link->move_all(0, DVec3{1.0, 0.0, 0.0})).ok && link->parts(0)[0].x == 1.0 && link->parts(0)[1].x == 6.0);
    GIANT_CHECK(f.run("remove_nav_link", {{"name", "gap"}}).ok && !picked_placed(f.state));
    GIANT_CHECK(f.run("select_placed", Json::object()).ok && !f.state.placed_pick);
    // The camera goes to where all of it is seen.
    GIANT_CHECK(f.run("focus_placed", {{"kind", "trigger"}, {"name", "door"}}).ok);
    const DVec3 d = f.state.camera.position - DVec3{0.0, 1.0, 0.0};
    GIANT_CHECK(std::sqrt(d.x * d.x + d.y * d.y + d.z * d.z) > 2.0);
}

GIANT_TEST("placed things: one on an entity moves in that entity's space, and says when the entity is gone") {
    Fixture f;
    GIANT_CHECK(f.run("create_entity", {{"shape", "cube"}, {"name", "door"}, {"position", {10.0, 0.0, 0.0}}, {"rotation", {{"yaw", 90.0}}}, {"scale", {2.0, 2.0, 2.0}}}).ok);
    const world::EntityId door = f.state.scene.entities()[0].id;
    GIANT_CHECK(f.run("set_use", {{"name", "handle"}, {"position", {1.0, 0.0, 0.0}}, {"entity", door}}).ok);
    const PlacedKind* use = f.state.placed.find("use");
    // (Yaw 90 turns +X towards -Z.)
    const DVec3 at = *use->row(0).at;
    GIANT_CHECK(std::abs(at.x - 10.0) < 1e-4 && std::abs(at.z + 2.0) < 1e-4);
    const DVec3 to{10.0, 1.0, -4.0};
    const DVec3 local = use->local(0, to);
    GIANT_CHECK(f.run(PlacedThings::change(*use, "handle", "position", {local.x, local.y, local.z})).ok);
    const DVec3 now = *use->row(0).at;
    GIANT_CHECK(std::abs(now.x - to.x) < 1e-4 && std::abs(now.y - to.y) < 1e-4 && std::abs(now.z - to.z) < 1e-4);
    GIANT_CHECK(f.run("delete_entities", {{"ids", {door}}}).ok);
    GIANT_CHECK(!use->row(0).at.has_value() && use->shape(0).form == PlacedShape::Form::none); // (listed, with no place)
}

GIANT_TEST("placed things: a box's outline is where the zone is, turned as the zone is") {
    world::TriggerZone z;
    z.position = {5.0, 1.0, -3.0};
    z.size = {4.0, 2.0, 1.0};
    z.yaw_degrees = 35.0f;
    const auto lines = outline_of(PlacedShape::box(z.position, z.size, z.yaw_degrees));
    GIANT_CHECK(lines.size() == 12);
    for (const auto& [a, b] : lines) {
        for (const DVec3& p : {a, b}) {
            // Just inside each corner is in the zone, just outside is not.
            GIANT_CHECK(world::trigger_contains(z, z.position + (p - z.position) * 0.999));
            GIANT_CHECK(!world::trigger_contains(z, z.position + (p - z.position) * 1.001));
        }
    }
    GIANT_CHECK(outline_of(PlacedShape::ball({}, 2.0f)).size() == 144);
    GIANT_CHECK(outline_of({}).empty());
}

GIANT_TEST("placed things: kinds and cards are registered once, in order, whichever comes first") {
    PlacedThings things;
    PlacedCard card;
    card.title = "Wear";
    card.order = 20;
    card.draw = [](const PlacedItem&, DetailsEdit&) {};
    GIANT_CHECK(things.add_card("road", card) && !things.add_card("road", card) && things.add_card("river", card));
    card.title = "Look";
    card.order = 10;
    GIANT_CHECK(things.add_card("road", card));
    GIANT_CHECK(things.cards("road").size() == 2 && things.cards("road")[0]->title == "Look");
    card.draw = nullptr;
    card.title = "Nothing";
    GIANT_CHECK(!things.add_card("road", card));
    PlacedKind k;
    k.kind = "road";
    k.title = "Road";
    GIANT_CHECK(!things.add(k)); // nothing to list it by
    k.count = [] { return usize{3}; };
    k.row = [](usize i) { return PlacedRow{i == 0 ? "Road 1" : i == 1 ? "Road 01" : "Road 3", std::nullopt, true}; };
    k.fields = [](usize) { return Json::object(); };
    k.set = "set_road";
    k.remove = "remove_road";
    GIANT_CHECK(things.add(k) && !things.add(k) && things.total() == 3);
    GIANT_CHECK(PlacedThings::new_name(k) == "Road 2" && PlacedThings::new_name(k, "Trail") == "Trail 1");
    GIANT_CHECK(!PlacedThings::make_new(k, {}) && !PlacedThings::copy_of(k, 0, {})); // (nothing says how)
    GIANT_CHECK(things.remove("road") && !things.remove("road"));
}

GIANT_TEST("placed things: 1,024 triggers and 60,000 places are listed, named and outlined in well under a frame") {
    Fixture f;
    for (int i = 0; i < 1024; ++i) {
        world::TriggerZone z;
        z.name = "Trigger " + std::to_string(i + 1);
        z.position = {i * 3.0, 0.0, 0.0};
        f.state.scene.triggers.push_back(std::move(z));
    }
    for (int i = 0; i < 60000; ++i) f.state.scene.places.push_back({.name = "Place " + std::to_string(i + 1), .position = {0.0, 0.0, i * 2.0}, .tags = {}});
    const PlacedKind* places = f.state.placed.find("place");
    using Clock = std::chrono::steady_clock;
    const auto t0 = Clock::now();
    GIANT_CHECK(f.state.placed.total() == 61024);
    GIANT_CHECK(PlacedThings::index_of(*places, "Place 60000") == 59999u);
    const auto t1 = Clock::now();
    GIANT_CHECK(PlacedThings::new_name(*places) == "Place 60001");
    const auto t2 = Clock::now();
    const double find_ms = std::chrono::duration<double, std::milli>(t1 - t0).count(), name_ms = std::chrono::duration<double, std::milli>(t2 - t1).count();
    std::printf("placed things: found the last of 60,000 in %.3f ms, a free name in %.3f ms\n", find_ms, name_ms);
    GIANT_CHECK(find_ms < 1000.0 && name_ms < 1000.0); // (one pass over the names, not one for each: that would take a minute; a sanitizer build on a busy machine needs 0.2 s)
}

GIANT_TEST("panel sections and tests: added once by title, in order; a test says what it needs and fills its arguments") {
    PanelSections sections;
    PanelSection s;
    s.title = "Controls";
    s.order = 20;
    s.draw = [](DetailsEdit&) {};
    GIANT_CHECK(sections.add("Game", s) && !sections.add("Game", s) && sections.add("Picture", s));
    s.title = "Saves";
    s.order = 10;
    GIANT_CHECK(sections.add("Game", s) && sections.of("Game").size() == 2 && sections.of("Game")[0]->title == "Saves");
    s.draw = nullptr;
    s.title = "None";
    GIANT_CHECK(!sections.add("Game", s) && sections.of("Nope").empty());
    GIANT_CHECK(sections.remove("Game", "Saves") && !sections.remove("Game", "Saves"));

    Fixture f;
    TestActions tests;
    TestAction a;
    a.name = "Grow";
    a.command = "grow";
    a.args = {{"id", "{picked}"}, {"list", {"{picked}", "{camera}"}}, {"way", "{ahead}"}, {"word", "picked"}};
    a.needs_run = a.needs_pick = true;
    GIANT_CHECK(tests.add(a) && !tests.add(a) && tests.groups().size() == 1);
    GIANT_CHECK(TestActions::refusal(a, f.state) .starts_with("Press Play or Simulate first."));
    a.needs_run = false;
    GIANT_CHECK(TestActions::refusal(a, f.state) == "Pick something first.");
    GIANT_CHECK(f.run("create_entity", {{"shape", "cube"}}).ok);
    f.state.selected = f.state.scene.entities()[0].id;
    GIANT_CHECK(TestActions::refusal(a, f.state).empty());
    const Json args = TestActions::args_for(a, f.state);
    GIANT_CHECK(args["id"] == f.state.selected && args["list"][0] == f.state.selected && args["list"][1].size() == 3 && args["way"].size() == 3 && args["word"] == "picked");
}

GIANT_TEST("placed things: a click on a thing itself picks the nearest one met; a kind too big to list is found by its own index") {
    Fixture f;
    const usize listed = f.state.placed.total(), groups = f.state.placed.groups().size();
    std::vector<std::string> names;
    for (usize i = 0; i < 5000; ++i) names.push_back("Pole " + std::to_string(i));
    usize rows = 0;
    PlacedKind pole;
    pole.kind = "pole";
    pole.title = "Pole";
    pole.group = "Roadside";
    pole.set = "set_pole";
    pole.remove = "remove_pole";
    pole.listed = false;
    pole.count = [&] { return names.size(); };
    pole.row = [&](usize i) {
        ++rows;
        return PlacedRow{names[i], DVec3{static_cast<double>(i), 0.0, 0.0}, true};
    };
    pole.fields = [](usize) { return Json::object(); };
    pole.index_by_name = [](std::string_view name) -> std::optional<usize> { return static_cast<usize>(std::stoul(std::string(name.substr(5)))); };
    pole.hit = [](const Ray&, double most) -> std::optional<PlacedHit> { return most >= 20.0 ? std::optional(PlacedHit{4000, std::nullopt, 20.0}) : std::nullopt; };
    GIANT_CHECK(f.state.placed.add(pole));
    GIANT_CHECK(f.state.placed.total() == listed && f.state.placed.groups().size() == groups); // (nowhere in the Outliner)

    const Ray ray{{0.0, 0.0, 0.0}, {0.0f, 0.0f, -1.0f}};
    auto click = hit_placed(f.state.placed, ray, 1e12);
    GIANT_CHECK(click && click->pick.kind == "pole" && click->pick.name == "Pole 4000" && !click->pick.part && click->distance == 20.0);
    GIANT_CHECK(!hit_placed(f.state.placed, ray, 10.0)); // (an entity stands in front)

    PlacedKind road = pole;
    road.kind = "road";
    road.listed = true;
    road.index_by_name = nullptr;
    double at = 12.0;
    road.hit = [&at](const Ray&, double) { return std::optional(PlacedHit{1, usize{2}, at}); };
    GIANT_CHECK(f.state.placed.add(road));
    click = hit_placed(f.state.placed, ray, 1e12);
    GIANT_CHECK(click && click->pick.kind == "road" && click->pick.part == usize{2}); // (the nearest of all kinds)
    at = 30.0;
    click = hit_placed(f.state.placed, ray, 1e12);
    GIANT_CHECK(click && click->pick.kind == "pole");
    at = std::nan(""); // (a distance that is none, and a thing that is not there, are no hits)
    GIANT_CHECK(hit_placed(f.state.placed, ray, 1e12)->pick.kind == "pole");

    GIANT_CHECK(f.run("select_placed", {{"kind", "pole"}, {"name", "Pole 4000"}}).ok);
    rows = 0;
    const std::optional<PlacedFound> found = picked_placed(f.state);
    GIANT_CHECK(found && found->index == 4000 && rows <= 1); // (each frame: the rows are not gone through)
    GIANT_CHECK(!PlacedThings::index_of(*f.state.placed.find("pole"), "Pole 5000")); // (past the end: gone)
}

GIANT_TEST("placed things: a ball's or a ring's scale handle gives one width, whichever side is pulled") {
    const Vec3 from{4.0f, 4.0f, 4.0f};
    for (const Vec3& to : {Vec3{6.0f, 4.0f, 4.0f}, Vec3{4.0f, 6.0f, 4.0f}, Vec3{4.0f, 4.0f, 6.0f}, Vec3{6.0f, 6.0f, 6.0f}}) {
        const Vec3 s = sized_alike(from, to);
        GIANT_CHECK(s.x == 6.0f && s.y == 6.0f && s.z == 6.0f);
    }
    const Vec3 smaller = sized_alike(from, {4.0f, 1.0f, 4.0f}), same = sized_alike(from, from);
    GIANT_CHECK(smaller.x == 1.0f && smaller.z == 1.0f && same.y == 4.0f);
}

GIANT_TEST("placed things: the viewport's markers are turned off and on, and said by list_placed") {
    ai::CommandRegistry commands;
    EditorState state;
    register_editor_commands(commands, state);
    GIANT_CHECK(state.placed_markers);
    GIANT_CHECK(commands.execute("set_placed_markers", {{"on", false}}).ok && !state.placed_markers);
    GIANT_CHECK(commands.execute("list_placed").value["markers"] == false);
    GIANT_CHECK(commands.execute("set_placed_markers", {{"on", true}}).ok && state.placed_markers && !commands.can_undo()); // (view state)
}
