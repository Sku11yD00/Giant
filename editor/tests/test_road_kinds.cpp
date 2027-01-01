// Trails, roads and the props beside them as placed things (road_kinds.h): listed, found by a click, their points
// moved, copied and taken away through the kinds' own commands, and held on to while the recipe changes round them.
#include "../src/editor_commands.h"
#include "../src/road_bake.h"
#include "../src/road_edit.h"
#include "../src/road_kinds.h"
#include "../src/road_props.h"
#include "../src/ui/cards.h"
#include "../src/ui/placed_view.h"
#include "../src/viewport_pick.h"

#include "giant_test.h"

#include <imgui.h>

#include <chrono>
#include <cmath>

using namespace giant;
using namespace giant::editor;
using ai::Json;

namespace {

struct Fixture {
    ai::CommandRegistry commands;
    RoadProps props;
    EditorState state;
    Fixture() {
        state.road_props = &props;
        register_scene_commands(commands, state);
        register_terrain_commands(commands, state);
        register_road_commands(commands, state);
        register_road_edit_commands(commands, state);
        add_road_kinds(state, commands);
        GIANT_CHECK(run("create_terrain", {{"from", {0, 0}}, {"to", {511, 511}}, {"samples", 64}, {"height", 5}}).ok);
    }
    // Two roads and a trail lying east, at z 60, 200 and 340; the first dressed.
    void lay() {
        Json steps = Json::array({{{"kind", "raise"}, {"amount", 1.0}}});
        for (const auto& [name, z, surface] : {std::tuple{"High Street", 60, "road"}, {"", 200, "road"}, {"Goat way", 340, "trail"}}) {
            Json step = {{"kind", "path"}, {"surface", surface}, {"falloff", 6},
                         {"path", {{{"x", 10}, {"z", z}, {"width", 7}}, {{"x", 200}, {"z", z}, {"width", 7}}, {{"x", 480}, {"z", z}, {"width", 7}}}}};
            if (name[0] != '\0') step["name"] = name;
            steps.push_back(std::move(step));
        }
        GIANT_CHECK(run("set_ground_recipe", {{"steps", steps}}).ok);
        GIANT_CHECK(run("dress_road", {{"name", "High Street"}, {"style", "country"}}).ok);
        stand();
    }
    void stand() { props.update(state.scene.recipe, state.scene.terrain, {}, false); }
    ai::CommandResult run(const std::string& name, const Json& args = Json::object()) { return commands.execute(name, args, ai::ExecuteOptions{}); }
    ai::CommandResult run(const PlacedCommand& c) { return run(c.command, c.args); }
    const PlacedKind& kind(const char* name) const { return *state.placed.find(name); }
    std::vector<std::string> names() const {
        std::vector<std::string> out;
        for (usize i = 0; i < kind("road").count(); ++i) out.emplace_back(kind("road").row(i).name);
        return out;
    }
};

Json kept(usize step) {
    Json out = Json::object();
    out["same_as"] = step;
    return out;
}

bool near(double a, double b, double tolerance = 1e-3) { return std::fabs(a - b) <= tolerance; }

Ray down_at(double x, double z) { return {{x, 60.0, z}, {0.0f, -1.0f, 0.0f}}; }

} // namespace

GIANT_TEST("road kinds: roads and trails are listed under one heading, drawn by a pen, changed, copied and taken away by name") {
    Fixture f;
    const PlacedKind& road = f.kind("road");
    GIANT_CHECK(road.count() == 0 && road.refuses().empty() && f.kind("trail").count() == 0);
    f.kind("trail").start();
    GIANT_CHECK(f.state.path_draw.enabled && f.state.path_draw.surface == world::PathSurface::trail);
    f.lay();
    GIANT_CHECK((f.names() == std::vector<std::string>{"High Street", "Road 1", "Goat way"}));
    GIANT_CHECK(f.state.placed.total() == 3); // (the props are not listed, the trail's kind lists none twice)
    GIANT_CHECK(near(road.row(1).at->z, 200.0) && near(road.row(1).at->y, 6.1, 0.05));
    GIANT_CHECK(PlacedThings::index_of(road, "Goat way") == usize{2} && !PlacedThings::index_of(road, "none such"));
    // A name given, one setting changed, its row dimmed when it is off.
    GIANT_CHECK(f.run(PlacedThings::change(road, "Road 1", road.rename_field, "Mill Lane")).ok && f.names()[1] == "Mill Lane");
    GIANT_CHECK(f.run(PlacedThings::change(road, "Mill Lane", "enabled", false)).ok && !road.row(1).on);
    GIANT_CHECK(f.run("undo").ok && road.row(1).on);
    // A copy lies beside it, dressed as it is, and is another road.
    const std::optional<PlacedCommand> copy = PlacedThings::copy_of(road, 0, {2.0, 0.0, 0.0});
    GIANT_CHECK(copy && f.run(*copy).ok && road.count() == 4);
    const world::RecipeStep& made = f.state.scene.recipe.steps.back();
    GIANT_CHECK(made.name == "High Street 2" && near(made.path[0].x, 12.0) && near(made.path[0].z, 60.0 + 14.0 + 6.0) && made.props == f.state.scene.recipe.steps[1].props);
    GIANT_CHECK(!f.run(*copy).ok); // (its name is taken now)
    // Taken away: the others keep their names and places in the list.
    GIANT_CHECK(f.run(PlacedThings::take_away(road, "High Street")).ok);
    GIANT_CHECK((f.names() == std::vector<std::string>{"Mill Lane", "Goat way", "High Street 2"}));
    GIANT_CHECK(f.run("undo").ok && f.run("undo").ok && f.names().size() == 3);
}

GIANT_TEST("road kinds: a road is picked by a click on it; its points moved, added, taken out, all of it moved, and its outline follows") {
    Fixture f;
    f.lay();
    const PlacedKind& road = f.kind("road");
    const std::optional<PlacedClick> hit = hit_placed(f.state.placed, down_at(300.0, 202.0), 1000.0);
    GIANT_CHECK(hit && hit->pick.kind == "road" && hit->pick.name == "Road 1");
    GIANT_CHECK(!hit_placed(f.state.placed, down_at(300.0, 270.0), 1000.0));
    f.state.placed_pick = hit->pick;
    const std::optional<PlacedFound> picked = picked_placed(f.state);
    GIANT_CHECK(picked && picked->index == 1 && road.parts(1).size() == 3);
    // While it is dragged: the shape it would have, nothing changed yet.
    const u64 changes = f.commands.changes();
    const PlacedShape would = road.moving(1, usize{1}, {200.0, 5.0, 230.0});
    double farthest = 0.0;
    for (const DVec3& p : would.points) farthest = std::max(farthest, p.z);
    GIANT_CHECK(road.on_release && near(farthest, 230.0, 2.0) && f.commands.changes() == changes);
    GIANT_CHECK(f.run(road.move_part(1, 1, {200.0, 5.0, 230.0})).ok && near(road.parts(1)[1].z, 230.0));
    farthest = 0.0;
    for (const DVec3& p : road.shape(1).points) farthest = std::max(farthest, p.z);
    GIANT_CHECK(near(farthest, 230.0, 2.0));
    GIANT_CHECK(f.run(road.insert_part(1, 0, {100.0, 5.0, 190.0})).ok && road.parts(1).size() == 4 && near(road.parts(1)[1].z, 190.0));
    GIANT_CHECK(f.run(road.remove_part(1, 2)).ok && road.parts(1).size() == 3);
    GIANT_CHECK(f.run(road.move_all(1, {5.0, 0.0, 20.0})).ok && near(road.parts(1)[0].x, 15.0) && near(road.parts(1)[0].z, 220.0));
    // Its outline lies on the ground, also after an undo brings back ground seen before.
    GIANT_CHECK(f.run("set_ground_recipe", {{"steps", Json::array({Json{{"kind", "raise"}, {"amount", 30.0}}, kept(1), kept(2), kept(3)})}}).ok);
    GIANT_CHECK(near(road.shape(1).points[0].y, 35.1, 0.1));
    GIANT_CHECK(f.run("undo").ok && near(road.shape(1).points[0].y, 6.1, 0.1));
    // Out of the list's end, as after a change mid-frame: nothing, not a crash.
    GIANT_CHECK(road.shape(99).form == PlacedShape::Form::none && road.parts(99).empty() && road.row(99).name.empty());
}

GIANT_TEST("road kinds: a roadside prop picked by a click stays the one held while its road and others change, and goes with it") {
    Fixture f;
    f.lay();
    const PlacedKind& prop = f.kind("roadside_prop");
    GIANT_CHECK(!prop.listed && prop.row(0).name.empty() && !PlacedThings::index_of(prop, "High Street / 0 / 99999"));
    const RoadProp pole = f.props.of_step(1)[3];
    const std::string name = road_prop_name("High Street", pole.rule, pole.slot);
    GIANT_CHECK(PlacedThings::index_of(prop, name) == usize{0} && prop.row(0).name == name);
    Json at = prop.fields(0);
    GIANT_CHECK(near(at["position"][0], pole.x) && near(at["position"][2], pole.z));
    // A click on it finds it, and not the road beyond.
    const Ray aside{{pole.x, f.state.scene.terrain.height_at(pole.x, pole.z).value() + 3.0, pole.z + 25.0}, {0.0f, 0.0f, -1.0f}};
    const std::optional<PlacedClick> hit = hit_placed(f.state.placed, aside, 1000.0);
    GIANT_CHECK(hit && hit->pick.kind == "roadside_prop" && hit->pick.name == name);
    // Moved and turned: read back at once, whether the props are stood again yet or not.
    GIANT_CHECK(f.run(PlacedThings::change(prop, name, "position", {pole.x + 2.0, 0.0, pole.z - 1.0})).ok);
    GIANT_CHECK(near(prop.fields(0)["position"][0], pole.x + 2.0) && near(prop.fields(0)["position"][2], pole.z - 1.0));
    GIANT_CHECK(f.run(PlacedThings::change(prop, name, "yaw", 40.0)).ok && near(std::remainder(prop.fields(0)["yaw"].get<double>() - 40.0, 360.0), 0.0, 0.01));
    // Another road before it gone, and its own look changed: still that one.
    GIANT_CHECK(f.run("set_path", {{"name", "High Street"}, {"wear", 0.7}}).ok && PlacedThings::index_of(prop, name));
    GIANT_CHECK(f.run("set_ground_recipe", {{"steps", Json::array({kept(2), kept(1), kept(3)})}}).ok);
    GIANT_CHECK(near(prop.fields(0)["position"][0], pole.x + 2.0) && PlacedThings::index_of(prop, name));
    // Taken out it is gone, and an undo brings it back; its road renamed, it goes by another name.
    GIANT_CHECK(f.run(PlacedThings::take_away(prop, name)).ok && !PlacedThings::index_of(prop, name) && prop.row(0).name.empty());
    GIANT_CHECK(f.run("undo").ok && PlacedThings::index_of(prop, name));
    GIANT_CHECK(f.run("set_path", {{"name", "High Street"}, {"new_name", "Low Street"}}).ok && !PlacedThings::index_of(prop, name));
    GIANT_CHECK(PlacedThings::index_of(prop, road_prop_name("Low Street", pole.rule, pole.slot)));
    GIANT_CHECK(f.run("remove_path", {{"name", "Low Street"}}).ok && prop.row(0).name.empty() && prop.shape(0).form == PlacedShape::Form::none);
}

GIANT_TEST("road kinds: a picked point or prop that is another one now is let go, and a refused delete leaves the road") {
    Fixture f;
    register_placed_commands(f.commands, f.state);
    f.lay();
    PlacedView view(f.commands, f.state);
    const PlacedKind& road = f.kind("road");
    const auto pick = [&](const char* kind, const std::string& name, std::optional<usize> part) {
        Json args = {{"kind", kind}, {"name", name}};
        if (part) args["part"] = *part;
        GIANT_CHECK(f.run("select_placed", args).ok);
        view.begin_frame();
        GIANT_CHECK(f.state.placed_pick && f.state.placed_pick->part == part);
    };
    // Its points moved: the same one. One more or fewer, by an undo or from elsewhere: which one it is is not known.
    GIANT_CHECK(f.run(road.insert_part(1, 0, {100.0, 5.0, 190.0})).ok);
    pick("road", "Road 1", 2);
    GIANT_CHECK(f.run(road.move_part(1, 2, {210.0, 5.0, 205.0})).ok);
    view.begin_frame();
    GIANT_CHECK(f.state.placed_pick->part == usize{2});
    GIANT_CHECK(f.run("undo").ok && f.run("undo").ok);
    view.begin_frame();
    GIANT_CHECK(f.state.placed_pick && f.state.placed_pick->name == "Road 1" && !f.state.placed_pick->part);
    // Picked and undone within one frame: a point past the end is none.
    GIANT_CHECK(f.run(road.insert_part(1, 0, {100.0, 5.0, 190.0})).ok);
    GIANT_CHECK(f.run("select_placed", {{"kind", "road"}, {"name", "Road 1"}, {"part", 3}}).ok && f.run("undo").ok);
    view.begin_frame();
    GIANT_CHECK(f.state.placed_pick && !f.state.placed_pick->part);
    // Delete takes the point; the last two stay, and so does the pick on one: the next Delete is not the whole road's.
    pick("road", "Road 1", 1);
    view.delete_picked();
    GIANT_CHECK(road.parts(1).size() == 2 && f.state.placed_pick && !f.state.placed_pick->part);
    pick("road", "Road 1", 1);
    for (int i = 0; i < 3; ++i) {
        view.delete_picked();
        view.begin_frame();
    }
    GIANT_CHECK(road.count() == 3 && road.parts(1).size() == 2 && f.state.placed_pick->part == usize{1});
    // A prop: its road's far end moved a little, still that one; its start moved along, the slot stands elsewhere.
    f.stand();
    const RoadProp pole = f.props.of_step(1)[3];
    const std::string name = road_prop_name("High Street", pole.rule, pole.slot);
    pick("roadside_prop", name, std::nullopt);
    GIANT_CHECK(f.run("change_path_point", {{"name", "High Street"}, {"point", 2}, {"x", 480}, {"z", 61}}).ok);
    view.begin_frame();
    GIANT_CHECK(f.state.placed_pick && f.state.placed_pick->name == name);
    GIANT_CHECK(f.run("change_path_point", {{"name", "High Street"}, {"point", 0}, {"x", 27}, {"z", 60}}).ok);
    view.begin_frame();
    GIANT_CHECK(!f.state.placed_pick);
    pick("roadside_prop", name, std::nullopt); // (picked by hand it is that one again, where it stands now)
    // With the recipe full nothing is copied, and nothing is taken away.
    Json steps = Json::array({kept(0), kept(1)});
    while (steps.size() < world::k_max_recipe_steps) steps.push_back({{"kind", "raise"}, {"amount", 0.0}, {"enabled", false}});
    GIANT_CHECK(f.run("set_ground_recipe", {{"steps", steps}}).ok && !PlacedThings::copy_of(road, 0, {2.0, 0.0, 0.0}));
}

GIANT_TEST("road kinds stress: 400 roads of 100 points each are picked by a click, and only those near it are worked out") {
    Fixture f;
    Json steps = Json::array();
    for (int k = 0; k < 400; ++k) {
        Json path = Json::array();
        for (int i = 0; i < 100; ++i) path.push_back({{"x", 4.0 + 25.0 * (k % 20) + 0.15 * i}, {"z", 10.0 + 25.0 * (k / 20) + 2.0 * std::sin(i * 0.1 + k)}, {"width", 2}});
        steps.push_back({{"kind", "path"}, {"surface", "road"}, {"path", path}});
    }
    GIANT_CHECK(f.run("set_ground_recipe", {{"steps", steps}}).ok);
    const auto click = [&](int k, double aside) {
        return hit_placed(f.state.placed, down_at(4.0 + 25.0 * (k % 20) + 7.5, 10.0 + 25.0 * (k / 20) + 2.0 * std::sin(5.0 + k) + aside), 1000.0);
    };
    const auto start = std::chrono::steady_clock::now();
    GIANT_CHECK(click(210, 0.0).has_value());
    log_info("test", "the first click among 400 roads of 100 points: " +
                         std::to_string(std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count()) + " ms");
    for (int k = 0; k < 400; k += 7) {
        const std::optional<PlacedClick> hit = click(k, 0.3);
        GIANT_CHECK(hit && hit->pick.name == "Road " + std::to_string(k + 1));
        GIANT_CHECK(!click(k, 9.0));
    }
}

GIANT_TEST("road kinds: every card of a road, a trail and a prop draws, and asks for nothing untouched") {
    ImGuiContext* ctx = ImGui::CreateContext();
    ImGui::GetIO().BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
    ImGui::GetIO().IniFilename = nullptr;
    Fixture f;
    f.lay();
    const RoadProp pole = f.props.of_step(1)[3];
    const std::string prop = road_prop_name("High Street", pole.rule, pole.slot);
    usize given = 0;
    DetailsEdit edit;
    edit.set = [&](std::string_view, Json) { ++given; };
    edit.run = [&](std::string_view, Json) { ++given; };
    Cards frames;
    for (int i = 0; i < 3; ++i) {
        ImGuiIO& io = ImGui::GetIO();
        io.DisplaySize = ImVec2(400, 2400);
        io.DeltaTime = 1.0f / 60.0f;
        ImGui::NewFrame();
        ImGui::Begin("Details");
        for (const auto& [kind, name] : {std::pair<const char*, std::string>{"road", "High Street"}, {"road", "Goat way"}, {"roadside_prop", prop}}) {
            const std::optional<usize> index = PlacedThings::index_of(f.kind(kind), name);
            GIANT_CHECK(index.has_value());
            if (!index) continue;
            const Json fields = f.kind(kind).fields(*index);
            const std::vector<const PlacedCard*> cards = f.state.placed.cards(kind);
            GIANT_CHECK(cards.size() == (std::string_view(kind) == "road" ? 5u : 1u));
            for (const PlacedCard* c : cards) {
                ImGui::PushID((name + c->title).c_str());
                if (frames.begin(c->title, c->icon, std::span<const std::string>(c->settings), c->about)) {
                    const float top = ImGui::GetCursorPosY();
                    c->draw({kind, name, *index, fields, std::nullopt}, edit);
                    GIANT_CHECK(ImGui::GetCursorPosY() > top);
                    frames.end();
                }
                ImGui::PopID();
            }
        }
        ImGui::End();
        ImGui::Render();
    }
    GIANT_CHECK(given == 0);
    ImGui::DestroyContext(ctx);
}

GIANT_TEST("road kinds stress: 500 roads listed, found by name and the picked one drawn: the list made once a change, not each frame") {
    Fixture f;
    Json steps = Json::array();
    for (int k = 0; k < 500; ++k) {
        Json path = Json::array();
        for (int i = 0; i < 9; ++i) path.push_back({{"x", 8.0 + 20.0 * (k % 25) + 1.5 * i}, {"z", 8.0 + 24.0 * (k / 25) + 3.0 * std::sin(i * 0.9 + k)}, {"width", 2}});
        steps.push_back({{"kind", "path"}, {"surface", "road"}, {"path", path}});
    }
    GIANT_CHECK(f.run("set_ground_recipe", {{"steps", steps}}).ok);
    const PlacedKind& road = f.kind("road");
    GIANT_CHECK(road.count() == 500 && !road.refuses().size());
    // A frame's asks: the picked one found by name a few times, its outline and points, forty rows.
    const auto frame = [&] {
        usize seen = 0;
        for (int i = 0; i < 6; ++i) seen += PlacedThings::index_of(road, "Road 437").value_or(0);
        seen += road.shape(436).points.size() + road.parts(436).size();
        for (usize i = 200; i < 240; ++i) seen += road.row(i).name.size();
        return seen;
    };
    // The list and its names are made once, on the first ask after a change: a row's name lies where it lay the
    // frame before (made anew it is in a new place, the old list still there as the new one is made).
    const auto lies = [&] { return static_cast<const void*>(road.row(436).name.data()); };
    const usize once = frame();
    const void* at = lies();
    usize made = 0;
    for (int i = 0; i < 100; ++i) {
        GIANT_CHECK(frame() == once);
        made += lies() != at ? usize{1} : usize{0};
        at = lies();
    }
    GIANT_CHECK(made == 0);
    GIANT_CHECK(f.run("set_path", {{"name", "Road 1"}, {"wear", 0.5}}).ok && lies() != at);
    // Fewer of them changed at random, taken out and put back: the list is the recipe's paths by their names at every step.
    steps.erase(steps.begin() + 40, steps.end());
    GIANT_CHECK(f.run("set_ground_recipe", {{"steps", steps}}).ok && road.count() == 40);
    u32 seed = 7;
    const auto next = [&seed](u32 n) { return (seed = seed * 1664525u + 1013904223u) / 65536u % n; };
    for (int i = 0; i < 40; ++i) {
        const std::string name(road.row(next(static_cast<u32>(road.count()))).name);
        switch (next(4)) {
        case 0: GIANT_CHECK(f.run("remove_path", {{"name", name}}).ok); break;
        case 1: GIANT_CHECK(f.run("set_path", {{"name", name}, {"new_name", "N" + std::to_string(i)}}).ok); break;
        case 2: GIANT_CHECK(f.run("set_path", {{"name", name}, {"wear", 0.5}}).ok); break;
        default: GIANT_CHECK(f.run("undo").ok); break;
        }
        std::vector<std::string> paths = path_names(f.state.scene.recipe);
        std::erase(paths, std::string());
        GIANT_CHECK(f.names() == paths);
    }
}
