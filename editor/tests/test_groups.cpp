// Groups in the editor (people_commands.cpp: set_group, set_group_relation,
// remove_group, get_groups, spawn_group): making and changing them, undo,
// what follows a rename, what is refused, and many spawned at once.
#include "../src/editor_commands.h"
#include "../src/mesh_library.h"

#include "giant_test.h"

#include "giant/world/people.h"

#include <algorithm>
#include <cmath>
#include <string>
#include <utility>
#include <vector>

using namespace giant;
using namespace giant::editor;
using ai::Json;

namespace {

Json at(double x, double y, double z) { return Json::array({x, y, z}); }
Json share(const char* name, double weight = 1.0) { return {{"name", name}, {"weight", weight}}; }

struct Fixture {
    ai::CommandRegistry commands;
    MeshLibrary meshes{nullptr};
    EditorState state;
    Fixture() {
        state.meshes = &meshes;
        register_scene_commands(commands, state);
        register_people_commands(commands, state);
        for (const char* name : {"thug", "boss"}) {
            world::Entity e;
            e.shape = world::Shape::mesh;
            e.mesh = std::string("people/") + name + ".glb";
            const world::EntityId model = state.scene.add(e);
            GIANT_CHECK(run("set_person_look", {{"name", name}, {"entity", model}}).ok);
            GIANT_CHECK(run("delete_entities", {{"ids", {model}}}).ok);
        }
        GIANT_CHECK(run("set_routine", {{"name", "guard"}, {"entries", {{{"from", 0}, {"activity", "guard"}}}}}).ok);
        GIANT_CHECK(run("set_routine", {{"name", "roam"}, {"entries", {{{"from", 0}, {"activity", "roam"}}}}}).ok);
        GIANT_CHECK(run("set_behaviour", {{"name", "fights"}, {"states", {{{"name", "day"}}}}}).ok);
        for (int i = 0; i < 3; ++i) {
            GIANT_CHECK(run("create_place", {{"name", "bed " + std::to_string(i)}, {"position", at(i * 10.0, 0, 50)}, {"tags", {"bed"}}}).ok);
        }
    }
    ai::CommandResult run(const char* name, const Json& args = Json::object()) { return commands.execute(name, args, {}); }
    usize members(const std::string& group) const {
        return static_cast<usize>(std::count_if(state.scene.people.begin(), state.scene.people.end(),
                                                [&](const world::Person& p) { return p.group == group; }));
    }
};

} // namespace

GIANT_TEST("group commands: made, changed field by field, listed, undone") {
    Fixture f;
    GIANT_CHECK(!f.run("set_group", {{"name", "Red"}}).ok); // a new group needs looks
    const ai::CommandResult made = f.run("set_group", {{"name", "Red"}, {"looks", {share("thug", 3), share("boss")}},
                                                       {"routines", {share("guard")}}, {"player", -40}});
    GIANT_CHECK(made.ok && made.value["people"] == 0 && made.value["player"] == -40.0);
    GIANT_CHECK(f.run("set_group", {{"name", "Blue"}, {"looks", {share("boss")}}, {"relations", {{{"group", "Red"}, {"value", -90}}}}}).ok);
    // Only the fields given change.
    GIANT_CHECK(f.run("set_group", {{"name", "Red"}, {"color", {0.1, 0.2, 0.3}}}).ok);
    const world::Group* red = world::find_group(f.state.scene.groups, "Red");
    GIANT_CHECK(red != nullptr && red->looks.size() == 2 && red->player == -40.0f && red->color.z == 0.3f);
    // What it names must be there.
    GIANT_CHECK(!f.run("set_group", {{"name", "Red"}, {"looks", {share("elf")}}}).ok);
    GIANT_CHECK(!f.run("set_group", {{"name", "Red"}, {"routines", {share("nap")}}}).ok);
    GIANT_CHECK(!f.run("set_group", {{"name", "Red"}, {"relations", {{{"group", "Green"}, {"value", 1}}}}}).ok);
    GIANT_CHECK(!f.run("set_group", {{"name", "Red"}, {"relations", {{{"group", "Red"}, {"value", 1}}}}}).ok);
    GIANT_CHECK(!f.run("set_group", {{"name", "Red"}, {"spawns", {{{"name", "camp"}, {"routines", {share("nap")}}}}}}).ok);
    const ai::CommandResult listed = f.run("get_groups");
    GIANT_CHECK(listed.ok && listed.value["groups"].size() == 2 && listed.value["groups"][1]["relations"][0]["value"] == -90.0);
    GIANT_CHECK(f.run("undo").ok); // the colour
    GIANT_CHECK(world::find_group(f.state.scene.groups, "Red")->color.z != 0.3f);
    GIANT_CHECK(f.run("undo").ok); // Blue
    GIANT_CHECK(f.state.scene.groups.size() == 1);
    GIANT_CHECK(f.run("redo").ok);
    GIANT_CHECK(f.state.scene.groups.size() == 2);
}

GIANT_TEST("group commands: a rename follows into people and others' feelings; a look's rename follows into groups") {
    Fixture f;
    GIANT_CHECK(f.run("set_group", {{"name", "Red"}, {"looks", {share("thug")}}, {"behaviours", {share("fights")}}}).ok);
    GIANT_CHECK(f.run("set_group", {{"name", "Blue"}, {"looks", {share("boss")}}, {"relations", {{{"group", "Red"}, {"value", -90}}}}}).ok);
    GIANT_CHECK(f.run("spawn_group", {{"group", "Red"}, {"count", 5}}).ok);
    GIANT_CHECK(f.run("set_group", {{"name", "Red"}, {"new_name", "Crimson"}}).ok);
    GIANT_CHECK(f.members("Crimson") == 5 && f.members("Red") == 0);
    GIANT_CHECK(world::group_relation(f.state.scene.groups, "Blue", "Crimson") == -90.0f);
    GIANT_CHECK(f.run("undo").ok);
    GIANT_CHECK(f.members("Red") == 5 && world::group_relation(f.state.scene.groups, "Blue", "Red") == -90.0f);
    // A look, routine or behaviour a group lists keeps it listed through a rename, and is not removed.
    GIANT_CHECK(f.run("set_person_look", {{"name", "thug"}, {"new_name", "brute"}}).ok);
    GIANT_CHECK(world::find_group(f.state.scene.groups, "Red")->looks[0].name == "brute");
    GIANT_CHECK(f.run("set_behaviour", {{"name", "fights"}, {"new_name", "brawls"}, {"states", {{{"name", "day"}}}}}).ok);
    GIANT_CHECK(world::find_group(f.state.scene.groups, "Red")->behaviours[0].name == "brawls");
    GIANT_CHECK(f.run("set_person_look", {{"name", "boss"}, {"new_name", "chief"}}).ok);
    GIANT_CHECK(!f.run("remove_person_look", {{"name", "chief"}}).ok); // Blue lists it (nobody has it)
    GIANT_CHECK(f.run("set_group", {{"name", "Blue"}, {"routines", {share("roam")}}}).ok);
    GIANT_CHECK(!f.run("remove_routine", {{"name", "roam"}}).ok);
    GIANT_CHECK(f.run("set_group", {{"name", "Blue"}, {"routines", Json::array()}}).ok);
    GIANT_CHECK(f.run("remove_routine", {{"name", "roam"}}).ok);
    // The scene still loads as saved.
    world::Scene loaded;
    GIANT_CHECK(!world::load_scene(world::save_scene(f.state.scene), loaded).has_value());
}

GIANT_TEST("group commands: relations both ways in one undo step; a removed group leaves no feelings behind") {
    Fixture f;
    GIANT_CHECK(f.run("set_group", {{"name", "Red"}, {"looks", {share("thug")}}}).ok);
    GIANT_CHECK(f.run("set_group", {{"name", "Blue"}, {"looks", {share("boss")}}}).ok);
    GIANT_CHECK(f.run("set_group", {{"name", "Green"}, {"looks", {share("boss")}}}).ok);
    GIANT_CHECK(f.run("set_group_relation", {{"group", "Red"}, {"other", "Blue"}, {"value", -75}}).ok);
    GIANT_CHECK(world::group_relation(f.state.scene.groups, "Red", "Blue") == -75.0f &&
                world::group_relation(f.state.scene.groups, "Blue", "Red") == -75.0f);
    GIANT_CHECK(f.run("set_group_relation", {{"group", "Green"}, {"other", "Red"}, {"value", 60}, {"both", false}}).ok);
    GIANT_CHECK(world::group_relation(f.state.scene.groups, "Red", "Green") == 0.0f);
    GIANT_CHECK(f.run("undo").ok);
    GIANT_CHECK(world::group_relation(f.state.scene.groups, "Green", "Red") == 0.0f);
    GIANT_CHECK(f.run("undo").ok);
    GIANT_CHECK(world::group_relation(f.state.scene.groups, "Red", "Blue") == 0.0f &&
                world::group_relation(f.state.scene.groups, "Blue", "Red") == 0.0f);
    GIANT_CHECK(f.run("redo").ok);
    GIANT_CHECK(!f.run("set_group_relation", {{"group", "Red"}, {"other", "Red"}, {"value", 5}}).ok);
    GIANT_CHECK(!f.run("set_group_relation", {{"group", "Red"}, {"other", "Pink"}, {"value", 5}}).ok);

    // Refused while it has members, unless they go with it; others' feelings about it go too, and come back.
    GIANT_CHECK(f.run("spawn_group", {{"group", "Blue"}, {"count", 40}}).ok);
    GIANT_CHECK(!f.run("remove_group", {{"name", "Blue"}}).ok);
    GIANT_CHECK(f.run("remove_group", {{"name", "Blue"}, {"with_people", true}}).ok);
    GIANT_CHECK(f.members("Blue") == 0 && f.state.scene.people.empty());
    GIANT_CHECK(world::find_group(f.state.scene.groups, "Red")->relations.empty());
    world::Scene loaded;
    GIANT_CHECK(!world::load_scene(world::save_scene(f.state.scene), loaded).has_value());
    GIANT_CHECK(f.run("undo").ok);
    GIANT_CHECK(f.members("Blue") == 40 && world::group_relation(f.state.scene.groups, "Red", "Blue") == -75.0f);
    GIANT_CHECK(!world::load_scene(world::save_scene(f.state.scene), loaded).has_value());
    GIANT_CHECK(f.run("redo").ok);
    GIANT_CHECK(f.members("Blue") == 0 && world::find_group(f.state.scene.groups, "Red")->relations.empty());
}

GIANT_TEST("group commands: spawns by rule and by hand, people join and leave by set_person") {
    Fixture f;
    GIANT_CHECK(f.run("set_group", {{"name", "Red"}, {"looks", {share("thug"), share("boss")}}, {"routines", {share("guard"), share("roam")}},
                                    {"spawns", {{{"name", "beds"}, {"count", 6}, {"tag", "bed"}},
                                                {{"name", "street"}, {"count", 25}, {"centre", at(500, 3, 0)}, {"radius", 30}}}}}).ok);
    const world::Group& red = *world::find_group(f.state.scene.groups, "Red");
    GIANT_CHECK(red.spawns[0].radius == 0.0f && red.spawns[1].radius == 30.0f); // (with a tag: any place, by default)
    const ai::CommandResult beds = f.run("spawn_group", {{"group", "Red"}, {"spawn", "beds"}});
    GIANT_CHECK(beds.ok && beds.value["ids"].size() == 6);
    for (const world::Person& p : f.state.scene.people) GIANT_CHECK(p.home.rfind("bed ", 0) == 0 && p.group == "Red");
    const ai::CommandResult street = f.run("spawn_group", {{"group", "Red"}, {"spawn", "street"}, {"count", 10}});
    GIANT_CHECK(street.ok && street.value["ids"].size() == 10 && f.members("Red") == 16);
    const world::Person& last = f.state.scene.people.back();
    GIANT_CHECK(std::hypot(last.position.x - 500.0, last.position.z) <= 30.0 && last.name == "Red 16");
    GIANT_CHECK(!f.run("spawn_group", {{"group", "Red"}, {"spawn", "camp"}}).ok);
    GIANT_CHECK(!f.run("spawn_group", {{"group", "Pink"}}).ok);
    GIANT_CHECK(!f.run("spawn_group", {{"group", "Red"}, {"tag", "barracks"}}).ok);
    GIANT_CHECK(!f.run("spawn_group", {{"group", "Red"}, {"routines", {share("nap")}}}).ok);
    // One undo takes a spawn away; ids are not given again.
    const world::PersonId next = f.state.scene.next_person_id;
    GIANT_CHECK(f.run("undo").ok && f.members("Red") == 6 && f.state.scene.next_person_id == next);
    // By hand.
    const world::PersonId one = f.state.scene.people.front().id;
    GIANT_CHECK(f.run("set_person", {{"id", one}, {"group", ""}}).ok && f.members("Red") == 5);
    GIANT_CHECK(!f.run("set_person", {{"id", one}, {"group", "Pink"}}).ok);
    GIANT_CHECK(f.run("create_people", {{"people", {{{"look", "thug"}, {"position", at(0, 0, 0)}, {"group", "Red"}}}}}).ok && f.members("Red") == 6);
    GIANT_CHECK(f.run("get_people", {{"group", "Red"}, {"limit", 0}}).value["count"] == 6);
    GIANT_CHECK(f.run("get_people", {{"text", "red"}, {"limit", 0}}).value["count"] == 7); // (the one who left keeps its name)
}

GIANT_TEST("group commands: stress, 65,536 people spawned in 4,096s stay quick to make, list, save and undo") {
    Fixture f;
    GIANT_CHECK(f.run("set_group", {{"name", "Horde"}, {"looks", {share("thug", 9), share("boss")}}, {"routines", {share("guard"), share("roam")}},
                                    {"behaviours", {share("fights")}}}).ok);
    double worst_ms = 0.0;
    for (int call = 0; call < 16; ++call) {
        const test::Work work;
        const ai::CommandResult r = f.run("spawn_group", {{"group", "Horde"}, {"count", 4096}, {"centre", at(call * 1000.0, 0, 0)}, {"radius", 400}});
        worst_ms = std::max(worst_ms, work.ms());
        GIANT_CHECK(r.ok);
    }
    GIANT_CHECK(f.state.scene.people.size() == world::k_max_people && f.members("Horde") == world::k_max_people);
    GIANT_CHECK(!f.run("spawn_group", {{"group", "Horde"}, {"count", 1}}).ok); // the scene is full
    // A call of 4,096 is a command, not a frame's work, but it must never be a long stall: well under
    // 400 ms on a slow machine with sanitizers (it is a few ms in a release build).
    GIANT_CHECK(worst_ms < 400.0);
    {
        const test::Work work;
        GIANT_CHECK(f.run("get_groups").value["groups"][0]["people"] == world::k_max_people);
        GIANT_CHECK(work.ms() < 400.0);
    }
    world::Scene loaded;
    const std::string text = world::save_scene(f.state.scene);
    GIANT_CHECK(!world::load_scene(text, loaded).has_value() && loaded.people == f.state.scene.people);
    {
        const test::Work work;
        GIANT_CHECK(f.run("set_group", {{"name", "Horde"}, {"new_name", "Swarm"}}).ok);
        GIANT_CHECK(f.members("Swarm") == world::k_max_people && work.ms() < 400.0);
    }
    for (int step = 0; step < 17; ++step) GIANT_CHECK(f.run("undo").ok); // the rename, then each spawn
    GIANT_CHECK(f.state.scene.people.empty() && world::find_group(f.state.scene.groups, "Horde") != nullptr);
}

GIANT_TEST("group commands: review findings: a rename never lists itself, big groups go in steps, a tag given means any place") {
    Fixture f;
    GIANT_CHECK(f.run("set_group", {{"name", "Red"}, {"looks", {share("thug")}}}).ok);
    // Renamed while listing its own old name: refused (it would list itself and the scene would not load).
    GIANT_CHECK(!f.run("set_group", {{"name", "Red"}, {"new_name", "Crimson"}, {"relations", {{{"group", "Red"}, {"value", 5}}}}}).ok);
    GIANT_CHECK(world::find_group(f.state.scene.groups, "Red") != nullptr);
    // A rule with a radius and no tag; another tag given for one call, no radius: any place with it.
    GIANT_CHECK(f.run("set_group", {{"name", "Red"}, {"spawns", {{{"name", "street"}, {"count", 3}, {"centre", at(0, 0, 0)}, {"radius", 5}}}}}).ok);
    const ai::CommandResult beds = f.run("spawn_group", {{"group", "Red"}, {"spawn", "street"}, {"tag", "bed"}});
    GIANT_CHECK(beds.ok);
    for (const world::Person& p : f.state.scene.people) GIANT_CHECK(p.home.starts_with("bed "));
    // More members than one step takes: refused, saying how.
    for (int i = 0; i < 2; ++i) GIANT_CHECK(f.run("spawn_group", {{"group", "Red"}, {"count", 4096}}).ok);
    const ai::CommandResult big = f.run("remove_group", {{"name", "Red"}, {"with_people", true}});
    GIANT_CHECK(!big.ok && big.error.find("remove_people") != std::string::npos);
    // A multi-byte name near the limit: members' names stay whole letters and the scene saves and loads.
    std::string long_name;
    for (int i = 0; i < 63; ++i) long_name += "\xc3\xa9";
    GIANT_CHECK(f.run("set_group", {{"name", long_name}, {"looks", {share("boss")}}}).ok);
    GIANT_CHECK(f.run("spawn_group", {{"group", long_name}, {"count", 12}}).ok);
    world::Scene loaded;
    GIANT_CHECK(!world::load_scene(world::save_scene(f.state.scene), loaded).has_value() && loaded.people.size() == f.state.scene.people.size());
}
