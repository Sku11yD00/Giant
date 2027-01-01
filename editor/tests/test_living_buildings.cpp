// Living buildings (living_building.cpp): made again from their shape and look after any change, as a new one with the
// same shape and look would be; what was changed by hand kept; each change one undo step.
#include "../src/building_commands.h"
#include "../src/editor_commands.h"
#include "../src/living_building.h"
#include "../src/mesh_library.h"

#include "giant/world/scene.h"
#include "giant_test.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <map>
#include <random>
#include <set>
#include <string>
#include <vector>

using namespace giant;
using namespace giant::editor;
using ai::Json;

namespace {

struct Fixture {
    ai::CommandRegistry commands;
    MeshLibrary meshes{nullptr};
    EditorState state;
    Fixture() {
        state.meshes = &meshes;
        register_scene_commands(commands, state);
        register_viewport_commands(commands, state);
        register_building_commands(commands, state);
        register_living_building_commands(commands, state);
        GIANT_CHECK(run("make_grey_box_set").ok);
    }
    ai::CommandResult run(const char* name, const Json& args = Json::object()) { return commands.execute(name, args, {}); }
    const world::Building& building(const char* name) const {
        for (const world::Building& b : state.scene.buildings) {
            if (b.name == name) return b;
        }
        GIANT_CHECK(false);
        return state.scene.buildings.front();
    }
    std::vector<const world::Entity*> pieces(const char* name) const {
        std::vector<const world::Entity*> out;
        const u64 id = building(name).id;
        for (const world::Entity& e : state.scene.entities()) {
            if (e.building.building == id) out.push_back(&e);
        }
        return out;
    }
    const world::Entity* piece(const char* name, const std::string& role) const {
        for (const world::Entity* e : pieces(name)) {
            if (e->name == role) return e;
        }
        return nullptr;
    }
};

Json rectangle(double x, double z, double w, double d) { return {{x, 0.0, z}, {x, 0.0, z + d}, {x + w, 0.0, z + d}, {x + w, 0.0, z}}; }

// What stands: each piece's kit, place (to the millimetre, from `from`) and turn (to a quarter of a degree), sorted.
std::multiset<std::string> standing(const std::vector<const world::Entity*>& pieces, const DVec3& from = {}) {
    std::multiset<std::string> out;
    for (const world::Entity* e : pieces) {
        const DVec3 p = e->transform.position - from;
        // (Where two marks of it stand says how it is turned, whatever the quaternion's sign.)
        const Vec3 x = rotate(e->transform.rotation, Vec3{1, 0, 0}), y = rotate(e->transform.rotation, Vec3{0, 1, 0});
        std::string s = e->kit;
        for (const double v : {p.x, p.y, p.z}) s += " " + std::to_string(std::llround(v * 200.0));
        for (const float v : {x.x, x.y, x.z, y.x, y.y, y.z}) s += " " + std::to_string(std::lround(v * 50.0f));
        out.insert(s);
    }
    return out;
}

} // namespace

GIANT_TEST("living buildings: one is made as build_building makes it, kept in the scene, undone and redone whole") {
    Fixture f;
    const std::string empty = world::save_scene(f.state.scene);
    const Json shape{{"set", "grey box"}, {"points", rectangle(3, -7, 12, 8)}, {"storeys", 2}, {"roof", "gable"}};
    const ai::CommandResult r = f.run("add_building", shape);
    GIANT_CHECK(r.ok);
    GIANT_CHECK(r.value["name"] == "Building 1" && r.value["storeys"] == 2 && r.value["pieces"].get<usize>() == f.pieces("Building 1").size());
    GIANT_CHECK(f.pieces("Building 1").size() == f.state.scene.entities().size() && picked_building(f.state) != nullptr);
    std::set<u64> keys;
    for (const world::Entity* e : f.pieces("Building 1")) keys.insert(e->building.key);
    GIANT_CHECK(keys.size() == f.state.scene.entities().size());
    const std::string made = world::save_scene(f.state.scene);
    world::Scene again;
    GIANT_CHECK(!world::load_scene(made, again) && again.buildings == f.state.scene.buildings && world::save_scene(again) == made);
    GIANT_CHECK(f.run("undo").ok && world::save_scene(f.state.scene) == empty && f.state.selected == 0);
    GIANT_CHECK(f.run("redo").ok && world::save_scene(f.state.scene) == made && picked_building(f.state) != nullptr);

    // The grey box has one variant a role: the plain command builds the very same.
    Fixture plain;
    GIANT_CHECK(plain.run("build_building", shape).ok);
    std::vector<const world::Entity*> all;
    for (const world::Entity& e : plain.state.scene.entities()) all.push_back(&e);
    GIANT_CHECK(standing(all) == standing(f.pieces("Building 1")));
    // Names are its own; nothing is made of a bad shape.
    GIANT_CHECK(!f.run("add_building", {{"set", "grey box"}, {"name", "Building 1"}, {"points", rectangle(40, 0, 8, 8)}}).ok);
    GIANT_CHECK(!f.run("add_building", {{"set", "grey box"}, {"points", {{0, 0, 0}, {8, 0, 8}, {8, 0, 0}, {0, 0, 8}}}}).ok);
    GIANT_CHECK(!f.run("add_building", {{"set", "no such set"}, {"points", rectangle(40, 0, 8, 8)}}).ok);
    GIANT_CHECK(world::save_scene(f.state.scene) == made);
}

GIANT_TEST("living buildings: pushed, raised, restyled and turned at random, one stands as a new one of its shape and look would") {
    std::mt19937 random(11);
    const auto pick = [&](int n) { return static_cast<int>(random() % static_cast<unsigned>(n)); };
    for (int round = 0; round < 6; ++round) {
        Fixture f;
        const std::string empty = world::save_scene(f.state.scene);
        const bool other_way = round % 2 == 1; // (the outline wound the other way round)
        Json points = rectangle(0, 0, 16, 12);
        if (other_way) std::reverse(points.begin(), points.end());
        GIANT_CHECK(f.run("add_building", {{"set", "grey box"}, {"points", points}, {"storeys", 2}}).ok);
        std::vector<std::string> states{world::save_scene(f.state.scene)};
        for (int step = 0; step < 14; ++step) {
            const world::Building before = f.building("Building 1");
            const std::string was = world::save_scene(f.state.scene);
            Json args{{"building", "Building 1"}};
            switch (pick(8)) {
            case 0:
            case 1:
            case 2: args["push"] = {{"side", pick(static_cast<int>(before.points.size()))}, {"by", 4.0 * (pick(5) - 2)}}; break;
            case 3: args["push"] = {{"side", pick(static_cast<int>(before.points.size()))}, {"by", 4.0 * (1 + pick(2))}, {"wing", true}}; break;
            case 4: args["storeys"] = 1 + pick(4); break;
            case 5: args["roof"] = Json::array({"auto", "gable", "hip", "flat", "none"})[static_cast<usize>(pick(5))]; break;
            case 6: args["windows"] = pick(4); args["door"] = pick(2) == 0; args["stairs"] = pick(2) == 0; break;
            default: args["yaw"] = 15.0 * pick(24); args["position"] = {1.5 * pick(9), 0.25 * pick(4), 1.5 * pick(9)}; break;
            }
            const ai::CommandResult r = f.run("set_building", args);
            if (!r.ok) {
                GIANT_CHECK(world::save_scene(f.state.scene) == was);
                continue;
            }
            const world::Building& b = f.building("Building 1");
            GIANT_CHECK(b.pieces == f.pieces("Building 1").size() && outline_problem(b.points).empty());
            if (world::save_scene(f.state.scene) != was) states.push_back(world::save_scene(f.state.scene));
            // A new one in a scene of its own, where its plan is straight to the world, then put in the same place.
            Fixture fresh;
            Json own = Json::array();
            for (const world::BuildingPoint& p : b.points) own.push_back({p.x, 0.0, p.z});
            GIANT_CHECK(fresh.run("add_building", {{"set", "grey box"}, {"points", own}, {"storeys", b.storeys}, {"roof", b.look.roof}, {"windows", b.look.windows}, {"door", b.look.door},
                                                   {"stairs", b.look.stairs}, {"seed", b.seed}}).ok);
            const Json place{{"building", "Building 1"}, {"yaw", b.yaw}};
            GIANT_CHECK(fresh.run("set_building", place).ok);
            // (Its frame is at its first point; ours may have moved off that.)
            const DVec3 ours = building_outline(b)[0], theirs = building_outline(fresh.building("Building 1"))[0];
            const auto a = standing(f.pieces("Building 1"), ours), c = standing(fresh.pieces("Building 1"), theirs);
            if (a != c) {
                usize off = 0;
                for (const std::string& s : a) off += c.contains(s) ? usize{0} : usize{1};
                std::printf("round %d step %d: %s: %zu pieces, %zu in a new one, %zu of ours not in it\n", round, step, args.dump().c_str(), a.size(), c.size(), off);
            }
            // (Rounding may put a piece a step of the marks off: nearly all the same, as many.)
            usize off = 0;
            for (const std::string& s : a) off += c.contains(s) ? usize{0} : usize{1};
            GIANT_CHECK(a.size() == c.size() && off <= a.size() / 20);
        }
        // Back through every step, and forth again.
        for (usize i = states.size(); i-- > 0;) {
            GIANT_CHECK(world::save_scene(f.state.scene) == states[i]);
            GIANT_CHECK(f.run("undo").ok);
        }
        GIANT_CHECK(world::save_scene(f.state.scene) == empty);
        for (const std::string& s : states) GIANT_CHECK(f.run("redo").ok && world::save_scene(f.state.scene) == s);
    }
}

GIANT_TEST("living buildings: a side pushed changes only what it must; the other pieces keep their entities") {
    Fixture f;
    GIANT_CHECK(f.run("add_building", {{"set", "grey box"}, {"points", rectangle(0, 0, 16, 12)}, {"storeys", 3}, {"roof", "flat"}}).ok);
    std::map<world::EntityId, world::Transform> before;
    for (const world::Entity* e : f.pieces("Building 1")) before.emplace(e->id, e->transform);
    const ai::CommandResult r = f.run("set_building", {{"building", "Building 1"}, {"push", {{"side", 2}, {"by", 4}}}});
    GIANT_CHECK(r.ok && r.value["added"].get<usize>() > 0);
    usize same = 0;
    for (const world::Entity* e : f.pieces("Building 1")) {
        const auto at = before.find(e->id);
        same += at != before.end() && at->second == e->transform ? usize{1} : usize{0};
    }
    GIANT_CHECK(same * 2 > before.size()); // (more than half stands untouched)
    // The same again changes nothing and is no undo step.
    const u64 step = f.commands.undo_step();
    const ai::CommandResult none = f.run("set_building", {{"building", "Building 1"}, {"storeys", 3}});
    GIANT_CHECK(none.ok && none.value["added"] == 0 && none.value["changed"] == 0 && none.value["removed"] == 0 && f.commands.undo_step() == step);
    const ai::CommandResult again = f.run("set_building", {{"building", "Building 1"}, {"again", true}});
    GIANT_CHECK(again.ok && again.value["added"] == 0 && again.value["changed"] == 0 && again.value["removed"] == 0);
    // Too far: refused, nothing changed.
    const std::string was = world::save_scene(f.state.scene);
    GIANT_CHECK(!f.run("set_building", {{"building", "Building 1"}, {"push", {{"side", 2}, {"by", -60}}}}).ok && world::save_scene(f.state.scene) == was);
    GIANT_CHECK(!f.run("set_building", {{"building", "nobody"}, {"storeys", 2}}).ok);
}

GIANT_TEST("living buildings: what is changed by hand stays through a rebuild, until it is let go of") {
    Fixture f;
    GIANT_CHECK(f.run("add_building", {{"set", "grey box"}, {"points", rectangle(0, 0, 16, 12)}, {"storeys", 2}, {"windows", 0}, {"door", false}}).ok);
    const world::Entity* wall = f.piece("Building 1", "wall");
    GIANT_CHECK(wall != nullptr);
    const world::EntityId swapped = wall->id;
    const u64 swapped_key = wall->building.key;
    GIANT_CHECK(f.run("swap_building_pieces", {{"ids", {swapped}}, {"role", "window"}}).ok);
    const std::string window = f.state.scene.find(swapped)->kit;
    world::EntityId moved = 0, deleted = 0;
    for (const world::Entity* e : f.pieces("Building 1")) {
        if (e->name != "wall" || e->id == swapped) continue;
        (moved == 0 ? moved : deleted) = e->id;
        if (deleted != 0) break;
    }
    const DVec3 to = f.state.scene.find(moved)->transform.position + DVec3{0.5, 0.0, 0.25};
    GIANT_CHECK(f.run("set_entity", {{"id", moved}, {"position", {to.x, to.y, to.z}}}).ok);
    const u64 gone = f.state.scene.find(deleted)->building.key;
    const u32 pieces = f.building("Building 1").pieces;
    GIANT_CHECK(f.run("delete_entities", {{"ids", {deleted}}}).ok);
    GIANT_CHECK(f.building("Building 1").pieces == pieces - 1 && f.building("Building 1").gone == std::vector<u64>{gone});
    GIANT_CHECK(f.run("undo").ok && f.building("Building 1").gone.empty() && f.building("Building 1").pieces == pieces);
    GIANT_CHECK(f.run("redo").ok);

    const auto by_hand = [&] {
        bool empty = true;
        for (const world::Entity* e : f.pieces("Building 1")) empty = empty && e->building.key != gone;
        const world::Entity* s = f.state.scene.find(swapped);
        const world::Entity* m = f.state.scene.find(moved);
        return empty && s != nullptr && s->kit == window && s->building.key == swapped_key && m != nullptr;
    };
    GIANT_CHECK(f.run("set_building", {{"building", "Building 1"}, {"storeys", 3}}).ok && by_hand());
    GIANT_CHECK(f.run("set_building", {{"building", "Building 1"}, {"roof", "hip"}}).ok && by_hand());
    GIANT_CHECK(f.run("set_building", {{"building", "Building 1"}, {"seed", 77}}).ok && by_hand());
    const DVec3 d = f.state.scene.find(moved)->transform.position - to;
    GIANT_CHECK(std::abs(d.x) + std::abs(d.y) + std::abs(d.z) < 1e-3);
    // Moved as a whole, a piece moved by hand goes along.
    const DVec3 at = f.building("Building 1").position;
    GIANT_CHECK(f.run("set_building", {{"building", "Building 1"}, {"position", {at.x + 10.0, at.y, at.z}}}).ok && by_hand());
    GIANT_CHECK(std::abs(f.state.scene.find(moved)->transform.position.x - to.x - 10.0) < 1e-3);
    // Let go of: as a new one.
    GIANT_CHECK(f.run("set_building", {{"building", "Building 1"}, {"forget", true}}).ok && !by_hand());
    GIANT_CHECK(f.building("Building 1").gone.empty() && f.piece("Building 1", "window") == nullptr);
    for (const world::Entity* e : f.pieces("Building 1")) {
        const DVec3 own = f.building("Building 1").position + DVec3{e->building.at.x, e->building.at.y, e->building.at.z};
        const DVec3 off = e->transform.position - own;
        GIANT_CHECK(std::abs(off.x) + std::abs(off.y) + std::abs(off.z) < 1e-3);
    }
}

GIANT_TEST("living buildings: copied, dressed alike, taken away and let go of") {
    Fixture f;
    GIANT_CHECK(f.run("add_building", {{"set", "grey box"}, {"name", "one"}, {"points", rectangle(0, 0, 12, 8)}, {"storeys", 2}, {"roof", "hip"}, {"windows", 3}}).ok);
    const ai::CommandResult copy = f.run("duplicate_building", {{"building", "one"}, {"name", "two"}});
    GIANT_CHECK(copy.ok && f.state.scene.buildings.size() == 2 && f.building("two").seed != f.building("one").seed);
    GIANT_CHECK(f.building("two").id != f.building("one").id && f.pieces("two").size() == f.pieces("one").size());
    GIANT_CHECK(f.building("two").position.x >= f.building("one").position.x + 12.0);
    GIANT_CHECK(f.run("add_building", {{"set", "grey box"}, {"name", "three"}, {"points", rectangle(0, 40, 20, 12)}}).ok);
    const u32 storeys = f.building("three").storeys;
    GIANT_CHECK(f.run("copy_building_look", {{"from", "one"}, {"to", {"two", "three"}}}).ok);
    GIANT_CHECK(f.building("three").look == f.building("one").look && f.building("three").storeys == storeys);
    GIANT_CHECK(f.run("undo").ok && !(f.building("three").look == f.building("one").look));
    GIANT_CHECK(!f.run("copy_building_look", {{"from", "one"}, {"to", {"two", "nobody"}}}).ok);

    // The set's module changed: made again only when asked, and the height follows.
    const std::string was = world::save_scene(f.state.scene);
    GIANT_CHECK(f.run("rebuild_buildings").ok && world::save_scene(f.state.scene) == was);

    // A piece copied by itself is a plain piece; a whole one taken away comes back with undo.
    const usize pieces = f.pieces("one").size();
    GIANT_CHECK(f.run("duplicate_entities", {{"ids", {f.pieces("one").front()->id}}, {"offset", {0, 20, 0}}}).ok && f.pieces("one").size() == pieces);
    GIANT_CHECK(f.run("undo").ok);
    GIANT_CHECK(f.run("delete_building", {{"building", "one"}}).ok && f.state.scene.buildings.size() == 2);
    for (const world::Entity& e : f.state.scene.entities()) GIANT_CHECK(building_of(f.state.scene, e) != nullptr);
    GIANT_CHECK(f.run("undo").ok && world::save_scene(f.state.scene) == was);
    // All its pieces deleted one by one: it goes too.
    Json ids = Json::array();
    for (const world::Entity* e : f.pieces("two")) ids.push_back(e->id);
    GIANT_CHECK(f.run("delete_entities", {{"ids", ids}}).ok && f.state.scene.buildings.size() == 2);
    GIANT_CHECK(f.run("undo").ok && world::save_scene(f.state.scene) == was);
    const usize all = f.state.scene.entities().size();
    GIANT_CHECK(f.run("release_building", {{"building", "one"}}).ok && f.state.scene.entities().size() == all && f.state.scene.buildings.size() == 2);
    GIANT_CHECK(f.run("undo").ok && world::save_scene(f.state.scene) == was);

    // Picked: a piece stands for the whole until it is picked alone.
    f.state.selected = f.pieces("one").front()->id;
    GIANT_CHECK(picked_building(f.state) == &f.building("one"));
    GIANT_CHECK(f.run("pick_building_part", {{"alone", true}}).ok && picked_building(f.state) == nullptr);
    GIANT_CHECK(f.run("pick_building_part", {{"alone", false}}).ok && picked_building(f.state) != nullptr);
}

GIANT_TEST("living buildings: a drag's many steps are one undo step") {
    Fixture f;
    GIANT_CHECK(f.run("add_building", {{"set", "grey box"}, {"points", rectangle(0, 0, 16, 12)}, {"storeys", 2}}).ok);
    const std::string was = world::save_scene(f.state.scene);
    const world::Building from = f.building("Building 1");
    for (const double by : {4.0, 8.0, 12.0, 8.0, -4.0, 0.0, 4.0}) {
        world::Building b = from;
        if (by != 0.0) b.points = *push_building_side(from, 1, by);
        Json points = Json::array(), sides = Json::array();
        for (const DVec3& p : building_outline(b)) points.push_back({p.x, p.y, p.z});
        for (const world::BuildingPoint& p : b.points) sides.push_back(p.side);
        GIANT_CHECK(f.commands.execute("set_building", {{"building", "Building 1"}, {"points", points}, {"side_numbers", sides}}, {77, true}).ok);
        if (by == 0.0) GIANT_CHECK(standing(f.pieces("Building 1")).size() == f.building("Building 1").pieces);
    }
    const std::string now = world::save_scene(f.state.scene);
    GIANT_CHECK(now != was && f.run("undo").ok && world::save_scene(f.state.scene) == was);
    GIANT_CHECK(f.run("redo").ok && world::save_scene(f.state.scene) == now);
}

GIANT_TEST("living buildings: outlines that cross, fold or vanish are refused; an L's side in line with its neighbour steps out") {
    using P = world::BuildingPoint;
    GIANT_CHECK(outline_problem({P{0, 0, 1}, P{8, 0, 2}, P{8, 8, 3}, P{0, 8, 4}}).empty());
    GIANT_CHECK(!outline_problem({P{0, 0, 1}, P{8, 8, 2}, P{8, 0, 3}, P{0, 8, 4}}).empty());       // a bow tie
    GIANT_CHECK(!outline_problem({P{0, 0, 1}, P{8, 0, 2}, P{4, 0, 3}, P{4, 8, 4}}).empty());       // folds back
    GIANT_CHECK(!outline_problem({P{0, 0, 1}, P{8, 0, 2}, P{8, 0.01, 3}, P{0, 8, 4}}).empty());    // a side of 1 cm
    GIANT_CHECK(!outline_problem({P{0, 0, 1}, P{4, 0, 2}, P{8, 0, 3}}).empty());                   // a line
    GIANT_CHECK(!outline_problem({P{0, 0, 1}, P{8, 0, 2}, P{8, 8, 3}, P{4, 0, 4}, P{0, 8, 5}}).empty()); // touches a side
    world::Building b;
    b.points = {{0, 0, 1}, {4, 0, 2}, {8, 0, 3}, {8, 8, 4}, {0, 8, 5}}; // (its first side in two halves)
    const auto out = push_building_side(b, 1, 4.0);
    GIANT_CHECK(out && out->size() == 6);
    std::set<u32> sides;
    for (const P& p : *out) sides.insert(p.side);
    GIANT_CHECK(sides.size() == 6 && outline_problem(*out).empty());
    for (usize i = 0; i < b.points.size(); ++i) {
        // Every side goes out by what it is pushed, whichever way the outline is wound.
        world::Building turned = b;
        std::reverse(turned.points.begin(), turned.points.end());
        for (const world::Building* w : {&b, &turned}) {
            const DVec3 way = building_side_out(*w, i);
            const DVec3 mid = (building_outline(*w)[i] + building_outline(*w)[(i + 1) % 5]) * 0.5, c{4, 0, 4};
            GIANT_CHECK(way.x * (mid.x - c.x) + way.z * (mid.z - c.z) > 0.0);
            GIANT_CHECK(push_building_side(*w, i, 2.0) && !push_building_side(*w, i, -40.0));
        }
    }
}

GIANT_TEST("living buildings: a big one, pushed and restyled, stays whole") {
    Fixture f;
    GIANT_CHECK(f.run("add_building", {{"set", "grey box"}, {"points", rectangle(0, 0, 100, 80)}, {"storeys", 12}, {"roof", "flat"}}).ok);
    GIANT_CHECK(f.pieces("Building 1").size() > 5000);
    const std::string was = world::save_scene(f.state.scene);
    for (const int storeys : {13, 11}) GIANT_CHECK(f.run("set_building", {{"building", "Building 1"}, {"storeys", storeys}}).ok);
    GIANT_CHECK(f.run("set_building", {{"building", "Building 1"}, {"push", {{"side", 0}, {"by", 8}, {"wing", true}}}}).ok);
    GIANT_CHECK(f.building("Building 1").points.size() == 8 && f.building("Building 1").pieces == f.pieces("Building 1").size());
    for (int i = 0; i < 3; ++i) GIANT_CHECK(f.run("undo").ok);
    GIANT_CHECK(world::save_scene(f.state.scene) == was);
}
