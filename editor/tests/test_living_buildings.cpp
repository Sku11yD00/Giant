// Living buildings (living_building.cpp): made again from their shape and look after any change, as a new one with the
// same shape and look would be; what was changed by hand kept; each change one undo step.
#include "../src/audio_state.h"
#include "../src/break_effects.h"
#include "../src/building_commands.h"
#include "../src/editor_commands.h"
#include "../src/effects_state.h"
#include "../src/explosives.h"
#include "../src/living_building.h"
#include "../src/mesh_library.h"
#include "../src/nav_state.h"
#include "../src/physics_state.h"
#include "../src/play_state.h"
#include "../src/scene_render.h"
#include "../src/world_streaming.h"

#include "giant/core/text.h"
#include "giant/render/renderer.h"
#include "giant/rhi/rhi.h"
#include "giant/world/scene.h"
#include "giant_test.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <map>
#include <memory>
#include <optional>
#include <random>
#include <set>
#include <string>
#include <vector>

using namespace giant;
using namespace giant::editor;
using ai::Json;
namespace fs = std::filesystem;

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

// The scene as saved, but for the number its next thing gets (undo does not give numbers back).
std::string kept(const world::Scene& scene) {
    Json j = Json::parse(world::save_scene(scene));
    j.erase("next_id");
    return j.dump();
}
// The same text, or where they first differ.
bool alike(const std::string& a, const std::string& b) {
    if (a == b) return true;
    usize i = 0;
    while (i < a.size() && i < b.size() && a[i] == b[i]) ++i;
    const usize from = i > 160 ? i - 160 : 0;
    std::printf("differ at %zu of %zu and %zu:\n  %s\n  %s\n", i, a.size(), b.size(), a.substr(from, 260).c_str(), b.substr(from, 260).c_str());
    return false;
}

} // namespace

GIANT_TEST("living buildings: one is made as build_building makes it, kept in the scene, undone and redone whole") {
    Fixture f;
    const std::string empty = kept(f.state.scene);
    const Json shape{{"set", "grey box"}, {"points", rectangle(3, -7, 12, 8)}, {"storeys", 2}, {"roof", "gable"}};
    const ai::CommandResult r = f.run("add_building", shape);
    GIANT_CHECK(r.ok);
    GIANT_CHECK(r.value["name"] == "Building 1" && r.value["storeys"] == 2 && r.value["pieces"].get<usize>() == f.pieces("Building 1").size());
    GIANT_CHECK(f.pieces("Building 1").size() == f.state.scene.entities().size() && picked_building(f.state) != nullptr);
    std::set<u64> keys;
    for (const world::Entity* e : f.pieces("Building 1")) keys.insert(e->building.key);
    GIANT_CHECK(keys.size() == f.state.scene.entities().size());
    const std::string made = kept(f.state.scene);
    world::Scene again;
    const std::optional<world::LoadError> bad = world::load_scene(world::save_scene(f.state.scene), again);
    if (bad) std::printf("does not load: %s\n", bad->message.c_str());
    GIANT_CHECK(!bad && again.buildings == f.state.scene.buildings && alike(kept(again), made));
    GIANT_CHECK(f.run("undo").ok && alike(kept(f.state.scene), empty) && f.state.selected == 0);
    GIANT_CHECK(f.run("redo").ok && alike(kept(f.state.scene), made) && picked_building(f.state) != nullptr);

    // The grey box has one variant a role: the plain command builds the very same.
    Fixture plain;
    Json tiled = shape;
    tiled["roof_tiles"] = true;
    GIANT_CHECK(plain.run("build_building", tiled).ok);
    std::vector<const world::Entity*> all;
    for (const world::Entity& e : plain.state.scene.entities()) all.push_back(&e);
    GIANT_CHECK(standing(all) == standing(f.pieces("Building 1")));
    // Names are its own; nothing is made of a bad shape.
    GIANT_CHECK(!f.run("add_building", {{"set", "grey box"}, {"name", "Building 1"}, {"points", rectangle(40, 0, 8, 8)}}).ok);
    GIANT_CHECK(!f.run("add_building", {{"set", "grey box"}, {"points", {{0, 0, 0}, {8, 0, 8}, {8, 0, 0}, {0, 0, 8}}}}).ok);
    GIANT_CHECK(!f.run("add_building", {{"set", "no such set"}, {"points", rectangle(40, 0, 8, 8)}}).ok);
    GIANT_CHECK(alike(kept(f.state.scene), made));
}

GIANT_TEST("living buildings: pushed, raised, restyled and turned at random, one stands as a new one of its shape and look would") {
    std::mt19937 random(11);
    const auto pick = [&](int n) { return static_cast<int>(random() % static_cast<unsigned>(n)); };
    for (int round = 0; round < 6; ++round) {
        Fixture f;
        const std::string empty = kept(f.state.scene);
        const bool other_way = round % 2 == 1; // (the outline wound the other way round)
        Json points = rectangle(0, 0, 16, 12);
        if (other_way) std::reverse(points.begin(), points.end());
        GIANT_CHECK(f.run("add_building", {{"set", "grey box"}, {"points", points}, {"storeys", 2}}).ok);
        std::vector<std::string> states{kept(f.state.scene)};
        for (int step = 0; step < 14; ++step) {
            const world::Building before = f.building("Building 1");
            const std::string was = kept(f.state.scene);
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
                GIANT_CHECK(alike(kept(f.state.scene), was));
                continue;
            }
            const world::Building& b = f.building("Building 1");
            GIANT_CHECK(b.pieces == f.pieces("Building 1").size() && outline_problem(b.points).empty());
            if (kept(f.state.scene) != was) states.push_back(kept(f.state.scene));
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
            GIANT_CHECK(alike(kept(f.state.scene), states[i]));
            GIANT_CHECK(f.run("undo").ok);
        }
        GIANT_CHECK(alike(kept(f.state.scene), empty));
        for (const std::string& s : states) GIANT_CHECK(f.run("redo").ok && alike(kept(f.state.scene), s));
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
    const std::string was = kept(f.state.scene);
    GIANT_CHECK(!f.run("set_building", {{"building", "Building 1"}, {"push", {{"side", 2}, {"by", -60}}}}).ok && alike(kept(f.state.scene), was));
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

    // Left empty for years, what is added to it is as dusty; its copy too.
    const std::string clean = kept(f.state.scene);
    GIANT_CHECK(f.run("set_building_abandoned", {{"id", f.pieces("one").front()->id}, {"abandoned", 0.75}}).ok);
    GIANT_CHECK(f.run("set_building", {{"building", "one"}, {"storeys", 3}}).ok && f.run("duplicate_building", {{"building", "one"}, {"name", "four"}}).ok);
    for (const char* name : {"one", "four"}) {
        for (const world::Entity* e : f.pieces(name)) GIANT_CHECK(e->material.grime.abandoned == 0.75f);
    }
    for (int i = 0; i < 3; ++i) GIANT_CHECK(f.run("undo").ok);
    GIANT_CHECK(alike(kept(f.state.scene), clean));

    // The set's module changed: made again only when asked, and the height follows.
    const std::string was = kept(f.state.scene);
    GIANT_CHECK(f.run("rebuild_buildings").ok && alike(kept(f.state.scene), was));

    // A piece copied by itself is a plain piece; a whole one taken away comes back with undo.
    const usize pieces = f.pieces("one").size();
    GIANT_CHECK(f.run("duplicate_entities", {{"ids", {f.pieces("one").front()->id}}, {"offset", {0, 20, 0}}}).ok && f.pieces("one").size() == pieces);
    GIANT_CHECK(f.run("undo").ok);
    GIANT_CHECK(f.run("delete_building", {{"building", "one"}}).ok && f.state.scene.buildings.size() == 2);
    for (const world::Entity& e : f.state.scene.entities()) GIANT_CHECK(building_of(f.state.scene, e) != nullptr);
    GIANT_CHECK(f.run("undo").ok && alike(kept(f.state.scene), was));
    // All its pieces deleted one by one: it goes too.
    Json ids = Json::array();
    for (const world::Entity* e : f.pieces("two")) ids.push_back(e->id);
    GIANT_CHECK(f.run("delete_entities", {{"ids", ids}}).ok && f.state.scene.buildings.size() == 2);
    GIANT_CHECK(f.run("undo").ok && alike(kept(f.state.scene), was));
    const usize all = f.state.scene.entities().size();
    GIANT_CHECK(f.run("release_building", {{"building", "one"}}).ok && f.state.scene.entities().size() == all && f.state.scene.buildings.size() == 2);
    GIANT_CHECK(f.run("undo").ok && alike(kept(f.state.scene), was));

    // Picked: a piece stands for the whole until it is picked alone.
    f.state.selected = f.pieces("one").front()->id;
    GIANT_CHECK(picked_building(f.state) == &f.building("one"));
    GIANT_CHECK(f.run("pick_building_part", {{"alone", true}}).ok && picked_building(f.state) == nullptr);
    GIANT_CHECK(f.run("pick_building_part", {{"alone", false}}).ok && picked_building(f.state) != nullptr);
}

GIANT_TEST("living buildings: a drag's many steps are one undo step") {
    Fixture f;
    GIANT_CHECK(f.run("add_building", {{"set", "grey box"}, {"points", rectangle(0, 0, 16, 12)}, {"storeys", 2}}).ok);
    const std::string was = kept(f.state.scene);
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
    const std::string now = kept(f.state.scene);
    GIANT_CHECK(now != was && f.run("undo").ok && alike(kept(f.state.scene), was));
    GIANT_CHECK(f.run("redo").ok && alike(kept(f.state.scene), now));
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
    const std::string was = kept(f.state.scene);
    for (const int storeys : {13, 11}) GIANT_CHECK(f.run("set_building", {{"building", "Building 1"}, {"storeys", storeys}}).ok);
    GIANT_CHECK(f.run("set_building", {{"building", "Building 1"}, {"push", {{"side", 0}, {"by", 8}, {"wing", true}}}}).ok);
    GIANT_CHECK(f.building("Building 1").points.size() == 8 && f.building("Building 1").pieces == f.pieces("Building 1").size());
    for (int i = 0; i < 3; ++i) GIANT_CHECK(f.run("undo").ok);
    GIANT_CHECK(alike(kept(f.state.scene), was));
}

GIANT_TEST("living buildings: a street of 20,000 pieces dressed anew, dragged, saved and loaded, every setting at both ends") {
    Fixture f;
    const auto since = [](std::chrono::steady_clock::time_point began) { return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - began).count(); };
    using Clock = std::chrono::steady_clock;
    Json all = Json::array();
    auto began = Clock::now();
    while (f.state.scene.entities().size() < 20000) {
        const int i = static_cast<int>(f.state.scene.buildings.size());
        const double w = 12.0 + 4.0 * (i % 4);
        const ai::CommandResult r = f.run("add_building", {{"set", "grey box"}, {"points", rectangle((i % 20) * 30.0, (i / 20) * 30.0, w, 12)}, {"storeys", 2 + i % 3}});
        GIANT_CHECK(r.ok);
        if (i > 0) all.push_back(r.value["name"]);
    }
    std::printf("a street of %zu living buildings, %zu pieces: %.0f ms\n", f.state.scene.buildings.size(), f.state.scene.entities().size(), since(began));
    const std::string was = kept(f.state.scene);
    began = Clock::now();
    world::Scene again;
    const std::string text = world::save_scene(f.state.scene);
    const double saved = since(began);
    began = Clock::now();
    GIANT_CHECK(!world::load_scene(text, again) && again.buildings == f.state.scene.buildings);
    std::printf("saved in %.0f ms, loaded in %.0f ms (%zu kB)\n", saved, since(began), text.size() / 1000);
    GIANT_CHECK(alike(kept(again), was));

    // One dragged in the street: each step costs its own size, not the street's.
    double worst = 0.0;
    for (int i = 0; i < 24; ++i) {
        began = Clock::now();
        GIANT_CHECK(f.commands.execute("set_building", {{"building", "Building 1"}, {"storeys", 1 + i % 6}}, {5, true}).ok);
        worst = std::max(worst, since(began));
    }
    std::printf("a storey dragged up and down 24 steps: worst %.1f ms\n", worst);
    GIANT_CHECK(f.run("undo").ok && alike(kept(f.state.scene), was));

    // All dressed as one, and back.
    GIANT_CHECK(f.run("set_building", {{"building", "Building 1"}, {"roof", "hip"}, {"windows", 1}, {"overhang", 0.8}}).ok);
    began = Clock::now();
    GIANT_CHECK(f.run("copy_building_look", {{"from", "Building 1"}, {"to", all}}).ok);
    std::printf("all dressed as the first: %.0f ms\n", since(began));
    for (const world::Building& b : f.state.scene.buildings) GIANT_CHECK(b.look == f.building("Building 1").look);
    GIANT_CHECK(f.run("undo").ok && f.run("undo").ok && alike(kept(f.state.scene), was));

    // Every setting at both ends, alone: each makes it again whole or says why not.
    const Json ends{{"storeys", {1, 50}}, {"pitch", {5, 75}}, {"overhang", {0, 2}}, {"roof_edges", {false, true}}, {"floors", {false, true}}, {"windows", {0, 16}},
                    {"door", {false, true}}, {"stairs", {false, true}}, {"seed", {0, 1000000000}}, {"yaw", {-360, 360}}, {"roof", {"none", "hip"}}};
    for (const auto& [what, values] : ends.items()) {
        for (const Json& v : values) {
            const ai::CommandResult r = f.run("set_building", {{"building", "Building 2"}, {what, v}});
            GIANT_CHECK(r.ok && f.building("Building 2").pieces == f.pieces("Building 2").size());
            GIANT_CHECK(f.run("set_building", {{"building", "Building 2"}, {"again", true}}).value["changed"] == 0);
        }
    }
}

GIANT_TEST("living buildings: the set's module changed, each is made again at its size; what stands with the old cuts keeps them") {
    Fixture f;
    // (A side of no whole number of modules and a gable: both have cut pieces.)
    GIANT_CHECK(f.run("add_building", {{"set", "grey box"}, {"points", rectangle(0, 0, 13, 9)}, {"storeys", 2}, {"roof", "gable"}}).ok);
    GIANT_CHECK(f.run("build_building", {{"set", "grey box"}, {"points", rectangle(40, 0, 13, 9)}, {"storeys", 2}, {"roof", "gable"}}).ok);
    const double height = f.run("get_buildings").value["buildings"][0]["wall_height"].get<double>();
    GIANT_CHECK(f.run("make_grey_box_set", {{"replace", true}, {"height", 3.5}}).ok);
    const std::string was = kept(f.state.scene);
    const ai::CommandResult r = f.run("rebuild_buildings");
    if (!r.ok) std::printf("%s\n", r.error.c_str());
    GIANT_CHECK(r.ok);
    GIANT_CHECK(height < 6.9 && std::abs(f.run("get_buildings").value["buildings"][0]["wall_height"].get<double>() - 7.0) < 1e-6);
    usize numbered = 0, of_set = 0;
    for (const world::Entity* e : f.pieces("Building 1")) {
        const std::optional<PlacedPiece> of = building_piece_of(f.state.scene, *e);
        of_set += of || e->name == "roof_tile" ? usize{1} : usize{0}; // (a grey box's tiles are made: of no piece of it)
        numbered += e->kit.ends_with(" (2)") ? usize{1} : usize{0};
    }
    GIANT_CHECK(numbered > 0 && of_set == f.pieces("Building 1").size());
    // As a new one in a scene that never had the old set.
    Fixture fresh;
    GIANT_CHECK(fresh.run("make_grey_box_set", {{"replace", true}, {"height", 3.5}}).ok);
    GIANT_CHECK(fresh.run("add_building", {{"set", "grey box"}, {"points", rectangle(0, 0, 13, 9)}, {"storeys", 2}, {"roof", "gable"}}).ok);
    GIANT_CHECK(fresh.pieces("Building 1").size() == f.pieces("Building 1").size());
    GIANT_CHECK(f.run("rebuild_buildings").value.contains("buildings"));
    while (kept(f.state.scene) != was && f.commands.can_undo()) GIANT_CHECK(f.run("undo").ok);
    GIANT_CHECK(alike(kept(f.state.scene), was));
}

GIANT_TEST("living buildings: a piece nudged goes along with its wall; a swap for a kit of no set stays; cut kits nothing stands with go") {
    Fixture f;
    GIANT_CHECK(f.run("add_building", {{"set", "grey box"}, {"points", rectangle(0, 0, 16, 12)}, {"storeys", 1}, {"windows", 0}, {"door", false}, {"roof", "gable"}}).ok);
    const world::Building from = f.building("Building 1");
    usize side = 0;
    for (usize i = 0; i < 4; ++i) side = building_side_out(from, i).z > 0.9 ? i : side;
    world::EntityId nudged = 0, other = 0;
    for (const world::Entity* e : f.pieces("Building 1")) {
        if (e->name == "wall" && std::abs(e->transform.position.z - 12.0) < 0.3) (nudged == 0 ? nudged : other) = e->id;
    }
    GIANT_CHECK(nudged != 0 && other != 0);
    const DVec3 at = f.state.scene.find(nudged)->transform.position;
    GIANT_CHECK(f.run("set_entity", {{"id", nudged}, {"position", {at.x, at.y, at.z + 0.2}}}).ok);
    world::Kit mine = *f.state.scene.find_kit(f.state.scene.find(other)->kit);
    mine.name = "my own wall";
    f.state.scene.kits.push_back(mine);
    GIANT_CHECK(f.run("set_entity", {{"id", other}, {"kit", "my own wall"}}).ok);
    GIANT_CHECK(f.run("set_building", {{"building", "Building 1"}, {"push", {{"side", side}, {"by", 4}}}}).ok);
    GIANT_CHECK(std::abs(f.state.scene.find(nudged)->transform.position.z - at.z - 4.2) < 1e-3);
    GIANT_CHECK(f.state.scene.find(other) != nullptr && f.state.scene.find(other)->kit == "my own wall");
    GIANT_CHECK(f.run("set_building", {{"building", "Building 1"}, {"storeys", 2}}).ok && f.state.scene.find(other)->kit == "my own wall");
    // Many pitches: the cuts of those gone by are not kept.
    const usize kits = f.state.scene.kits.size();
    const std::string was = kept(f.state.scene);
    for (int pitch = 20; pitch < 60; pitch += 3) GIANT_CHECK(f.run("set_building", {{"building", "Building 1"}, {"pitch", pitch}}).ok);
    std::printf("kits after 14 pitches: %zu, before: %zu\n", f.state.scene.kits.size(), kits);
    GIANT_CHECK(f.state.scene.kits.size() <= kits + 12);
    for (int i = 0; i < 14; ++i) GIANT_CHECK(f.run("undo").ok);
    GIANT_CHECK(alike(kept(f.state.scene), was));
    for (int i = 0; i < 14; ++i) GIANT_CHECK(f.run("redo").ok);
    for (const world::Entity& e : f.state.scene.entities()) GIANT_CHECK(e.shape != world::Shape::kit || f.state.scene.find_kit(e.kit) != nullptr);
}

GIANT_TEST("living buildings: two that trade their cuts in one step both keep a kit; a kit of one's own and one scattered stay; a split side stays split") {
    Fixture f;
    const auto all_have_kits = [&] {
        for (const world::Entity& e : f.state.scene.entities()) {
            if (e.shape == world::Shape::kit && f.state.scene.find_kit(e.kit) == nullptr) return false;
        }
        return true;
    };
    const Json look{{"set", "grey box"}, {"roof", "none"}, {"floors", false}};
    Json one = look, other = look;
    one["name"] = "one", one["points"] = rectangle(0, 0, 13, 13);
    other["name"] = "other", other["points"] = rectangle(40, 0, 15, 15);
    GIANT_CHECK(f.run("add_building", one).ok && f.run("add_building", other).ok);
    const auto was_one = standing(f.pieces("one")), was_other = standing(f.pieces("other"), {40, 0, 0});
    std::swap(f.state.scene.buildings[0].points, f.state.scene.buildings[1].points);
    const std::string was = kept(f.state.scene);
    GIANT_CHECK(was_one != was_other && f.run("rebuild_buildings").ok && all_have_kits());
    GIANT_CHECK(standing(f.pieces("one")) == was_other && standing(f.pieces("other"), {40, 0, 0}) == was_one);
    const std::string traded = kept(f.state.scene);
    GIANT_CHECK(f.run("undo").ok && all_have_kits() && alike(kept(f.state.scene), was));
    GIANT_CHECK(f.run("redo").ok && all_have_kits() && alike(kept(f.state.scene), traded));

    // One's own kit with such a name, and a cut a scatter layer places: both stay when no piece stands with them.
    std::string cut;
    for (const world::Entity* e : f.pieces("one")) cut = e->kit.find(" cut ") != std::string::npos ? e->kit : cut;
    GIANT_CHECK(!cut.empty());
    world::Kit mine = *f.state.scene.find_kit(f.piece("one", "wall")->kit);
    mine.name = "Log cut end";
    f.state.scene.kits.push_back(mine);
    GIANT_CHECK(f.run("set_entity", {{"id", f.piece("one", "wall")->id}, {"kit", "Log cut end"}}).ok);
    world::ScatterLayer layer;
    layer.name = "strewn";
    layer.items.emplace_back();
    layer.items.back().shape = world::Shape::kit;
    layer.items.back().kit = cut;
    f.state.scene.scatter.push_back(layer);
    GIANT_CHECK(f.run("delete_building", {{"building", "one"}}).ok);
    GIANT_CHECK(f.state.scene.find_kit("Log cut end") != nullptr && f.state.scene.find_kit(cut) != nullptr);
    f.state.scene.scatter.clear();
    GIANT_CHECK(f.run("undo").ok && f.run("redo").ok && f.state.scene.find_kit(cut) != nullptr);

    // A side pushed out and back: only the corners its steps stood at go, not one the outline had before.
    GIANT_CHECK(f.run("add_building", {{"set", "grey box"}, {"name", "split"}, {"roof", "flat"},
                                       {"points", {{0, 0, 60}, {0, 0, 72}, {12, 0, 72}, {24, 0, 72}, {24, 0, 60}, {16, 0, 60}, {8, 0, 60}}}}).ok);
    const world::Building split = f.building("split");
    for (usize side = 0; side < split.points.size(); ++side) {
        const auto out = push_building_side(split, side, 4.0);
        GIANT_CHECK(out.has_value());
        world::Building pushed = split;
        pushed.points = *out;
        usize at = 0;
        while (at < out->size() && (*out)[at].side != split.points[side].side) ++at;
        GIANT_CHECK(at < out->size());
        const auto back = push_building_side(pushed, at, -4.0);
        // (Its own two corners may go, when they lay in a line.)
        GIANT_CHECK(back && back->size() + 2 >= split.points.size());
        if (side == 0) GIANT_CHECK(back && back->size() == split.points.size());
    }
}

GIANT_TEST("living buildings: a wing pushed back flush is gone; turned, its sides keep their pieces; taken into a kit, its places stay empty") {
    Fixture f;
    GIANT_CHECK(f.run("add_building", {{"set", "grey box"}, {"points", rectangle(103.7, 55.2, 24, 12)}, {"storeys", 2}}).ok);
    GIANT_CHECK(f.run("set_building", {{"building", "Building 1"}, {"push", {{"side", 1}, {"by", 4}, {"wing", true}}}}).ok);
    const world::Building winged = f.building("Building 1");
    GIANT_CHECK(winged.points.size() == 8);
    const auto flush = push_building_side(winged, 3, -4.0);
    GIANT_CHECK(flush && flush->size() == 4);
    GIANT_CHECK(f.run("set_building", {{"building", "Building 1"}, {"push", {{"side", 3}, {"by", -4}}}}).ok && f.building("Building 1").points.size() == 4);
    // (A gable house grows a wing under a flat roof, and has its gable again without it.)
    GIANT_CHECK(f.run("add_building", {{"set", "grey box"}, {"name", "gabled"}, {"points", rectangle(0, 0, 24, 12)}, {"roof", "gable"}}).ok);
    const auto gabled = standing(f.pieces("gabled"));
    const ai::CommandResult grown = f.run("set_building", {{"building", "gabled"}, {"push", {{"side", 1}, {"by", 4}, {"wing", true}}}});
    GIANT_CHECK(grown.ok && grown.value["roof"] == "gable" && grown.value["roof_made"] == "flat" && grown.value.contains("roof_note"));
    GIANT_CHECK(f.run("set_building", {{"building", "gabled"}, {"push", {{"side", 3}, {"by", -4}}}}).ok && standing(f.pieces("gabled")) == gabled);
    for (const int yaw : {30, 90, 180, 270, 37}) {
        GIANT_CHECK(f.run("set_building", {{"building", "Building 1"}, {"yaw", yaw}}).ok);
        // (The same outline by way of the world: nothing is another piece after.)
        Json points = Json::array(), sides = Json::array();
        const world::Building b = f.building("Building 1");
        for (const DVec3& p : building_outline(b)) points.push_back({p.x, p.y, p.z});
        for (const world::BuildingPoint& p : b.points) sides.push_back(p.side);
        const ai::CommandResult r = f.run("set_building", {{"building", "Building 1"}, {"points", points}, {"side_numbers", sides}, {"again", true}});
        GIANT_CHECK(r.ok && r.value["added"] == 0 && r.value["removed"] == 0 && r.value["changed"] == 0);
    }
    const world::Entity* wall = f.piece("Building 1", "wall");
    GIANT_CHECK(wall != nullptr);
    const u64 key = wall->building.key;
    const u32 pieces = f.building("Building 1").pieces;
    const ai::CommandResult kit = f.run("create_kit", {{"name", "taken"}, {"from_entities", {wall->id}}, {"replace_entities", true}});
    if (kit.ok) { // (a kit of a kit's placement may be refused)
        GIANT_CHECK(f.building("Building 1").pieces == pieces - 1 && f.building("Building 1").gone == std::vector<u64>{key});
        GIANT_CHECK(f.run("undo").ok && f.building("Building 1").pieces == pieces);
    }
}

GIANT_TEST("living buildings: a drag in and out again keeps what was changed by hand, each step made in place of the one before") {
    Fixture f;
    GIANT_CHECK(f.run("add_building", {{"set", "grey box"}, {"points", rectangle(0, 0, 16, 12)}, {"storeys", 3}, {"windows", 0}}).ok);
    world::EntityId top = 0;
    for (const world::Entity* e : f.pieces("Building 1")) {
        if (e->name == "wall" && e->transform.position.y > 5.0) top = e->id;
    }
    GIANT_CHECK(top != 0 && f.run("swap_building_pieces", {{"ids", {top}}, {"role", "window"}}).ok);
    const std::string was = kept(f.state.scene);
    const u64 before = f.commands.undo_step();
    bool made = false;
    for (const int storeys : {2, 1, 2, 4, 3, 1}) { // (as the viewport's squares do: ui/living_tool.cpp)
        if (made) GIANT_CHECK(f.commands.undo());
        made = false;
        GIANT_CHECK(alike(kept(f.state.scene), was) && f.commands.undo_step() == before);
        if (storeys == 3) continue;
        GIANT_CHECK(f.run("set_building", {{"building", "Building 1"}, {"storeys", storeys}}).ok);
        made = true;
    }
    GIANT_CHECK(f.commands.undo() && alike(kept(f.state.scene), was) && f.state.scene.find(top) != nullptr);
}

// With physics, breaking and the ways people walk, on the device that draws nothing.
namespace {
struct Solid {
    std::unique_ptr<rhi::Device> device;
    std::unique_ptr<render::Renderer> renderer;
    std::unique_ptr<MeshLibrary> meshes;
    PhysicsState physics;
    PlayState play{physics};
    EffectsState effects;
    AudioState audio;
    BreakEffects breaking;
    Explosives explosives;
    EditorState state;
    std::unique_ptr<NavState> nav;
    ai::CommandRegistry commands;
    Solid() {
        rhi::DeviceDesc desc;
        desc.backend = rhi::Backend::null;
        device = rhi::create_device(desc);
        renderer = render::Renderer::create(*device);
        meshes = std::make_unique<MeshLibrary>(renderer.get());
        nav = std::make_unique<NavState>(renderer.get(), meshes.get(), nullptr);
        state.meshes = meshes.get();
        state.physics = &physics;
        state.play = &play;
        state.effects = &effects;
        state.audio = &audio;
        state.break_effects = &breaking;
        state.explosives = &explosives;
        state.nav = nav.get();
        register_scene_commands(commands, state);
        register_physics_commands(commands, state);
        register_nav_commands(commands, state);
        register_building_commands(commands, state);
        register_living_building_commands(commands, state);
        GIANT_CHECK(run("create_entity", {{"shape", "plane"}, {"scale", {400, 1, 400}}}).ok);
        GIANT_CHECK(run("make_grey_box_set").ok);
    }
    ai::CommandResult run(const char* name, const Json& args = Json::object()) { return commands.execute(name, args, {}); }
    void frames(int n) {
        for (int i = 0; i < n; ++i) {
            (void)run("step_physics", {{"seconds", 1.0 / 60.0}});
            effects.update(state.scene, state.camera.position, 1.0 / 60.0, [](double, double) { return std::optional<double>(0.0); });
            breaking.update(state, 1.0 / 60.0);
            (void)effects.take();
        }
    }
    // Pieces broken, by role; and how many lie loose in all.
    std::map<std::string, usize> broken(usize& loose) {
        std::map<std::string, usize> out;
        loose = 0;
        for (const auto& [id, poses] : physics.piece_poses()) {
            const world::Entity* e = state.scene.find(id);
            if (e == nullptr || poses.empty()) continue;
            ++out[e->name];
            loose += poses.size();
        }
        return out;
    }
    double way(const DVec3& from, const DVec3& to) {
        physics.flush(state.scene);
        nav->follow(state.scene, state.scene.take_changes());
        const ai::CommandResult r = run("find_path", {{"from", {from.x, from.y, from.z}}, {"to", {to.x, to.y, to.z}}});
        return r.ok && r.value["state"] == "found" ? r.value["length"].get<double>() : -1.0;
    }
};
} // namespace

GIANT_TEST("living buildings break as plain ones do: a blast, Reset, a broken one reshaped, damage kept and saved") {
    const Json shape{{"set", "grey box"}, {"points", rectangle(0, 0, 16, 12)}, {"storeys", 2}, {"roof", "gable"}};
    const auto blast = [](Solid& f) {
        GIANT_CHECK(f.run("simulate", {{"on", true}}).ok);
        f.frames(10);
        GIANT_CHECK(f.run("explode", {{"position", {8.0, 1.5, 1.0}}, {"kilograms", 60}}).ok);
        f.frames(300);
    };
    Solid plain, f;
    Json tiled = shape;
    tiled["roof_tiles"] = true;
    GIANT_CHECK(plain.run("build_building", tiled).ok && f.run("add_building", shape).ok);
    const std::string was = kept(f.state.scene);
    blast(plain);
    blast(f);
    usize loose_plain = 0, loose = 0;
    const auto of_plain = plain.broken(loose_plain), of = f.broken(loose);
    std::printf("a 60 kg blast: %zu pieces loose of a plain house, %zu of a living one (slabs: %zu and %zu)\n", loose_plain, loose,
                of_plain.contains("floor") ? of_plain.at("floor") : 0, of.contains("floor") ? of.at("floor") : 0);
    GIANT_CHECK(loose > 50 && of.contains("wall") && of.contains("floor") && of.at("floor") > 30); // (the grey box roofs with its slabs: they come down)
    GIANT_CHECK(std::abs(static_cast<double>(loose) - static_cast<double>(loose_plain)) <= 0.1 * static_cast<double>(loose_plain));
    // Nothing puts it right by itself: a while later as much is down.
    f.frames(60);
    usize later = 0;
    (void)f.broken(later);
    GIANT_CHECK(later >= loose);
    // Reset puts it back whole, the scene untouched.
    GIANT_CHECK(f.run("simulate", {{"on", false}}).ok && kept(f.state.scene) == was);
    (void)f.broken(loose);
    GIANT_CHECK(loose == 0);

    // Reshaped while broken: what is made or changed stands, the rest stays as it broke, nothing is lost of the plan.
    blast(f);
    (void)f.broken(loose);
    const ai::CommandResult raised = f.run("set_building", {{"building", "Building 1"}, {"storeys", 4}});
    GIANT_CHECK(raised.ok);
    f.frames(30);
    usize after = 0;
    (void)f.broken(after);
    std::printf("raised while broken: %zu pieces loose, %zu before\n", after, loose);
    GIANT_CHECK(after > 0);
    GIANT_CHECK(f.run("set_building", {{"building", "Building 1"}, {"push", {{"side", 1}, {"by", 4}}}}).ok);
    f.frames(30);
    GIANT_CHECK(f.run("undo").ok && f.run("undo").ok);
    f.frames(30);
    GIANT_CHECK(f.run("simulate", {{"on", false}}).ok && kept(f.state.scene) == was);

    // Damage kept is saved with it, and loads; made again in place it stays down, moved it stands whole.
    blast(f);
    GIANT_CHECK(f.run("keep_damage").ok && f.run("simulate", {{"on", false}}).ok && !f.state.scene.damage().empty());
    world::Scene again;
    GIANT_CHECK(!world::load_scene(world::save_scene(f.state.scene), again) && again.damage().size() == f.state.scene.damage().size() && again.buildings == f.state.scene.buildings);
    const auto down = [&] {
        usize n = 0;
        for (const world::Entity& e : f.state.scene.entities()) n += f.state.scene.kept_kit(e.id, &e.transform) != nullptr ? usize{1} : usize{0};
        return n;
    };
    const usize lying = down();
    GIANT_CHECK(lying > 0);
    GIANT_CHECK(f.run("set_building", {{"building", "Building 1"}, {"again", true}}).ok && down() == lying);
    GIANT_CHECK(f.run("set_building", {{"building", "Building 1"}, {"position", {40.0, 0.0, 0.0}}}).ok && down() == 0);
    GIANT_CHECK(f.run("undo").ok && down() == lying);
}

GIANT_TEST("living buildings: a sagging, sculpted roof of tiles stands, breaks where it is struck, is sculpted while broken, and is put back") {
    for (const char* roof : {"gable", "hip"}) {
        Solid f;
        GIANT_CHECK(f.run("add_building", {{"set", "grey box"}, {"points", rectangle(0, 0, 16, 12)}, {"storeys", 2}, {"roof", roof}, {"sag", 0.4}}).ok);
        GIANT_CHECK(f.run("set_building", {{"building", "Building 1"}, {"sculpt", {{{"at", {0, 8, 0}}, {"radius", 4}, {"by", 0.6}}, {{"at", {8, 8, 3}}, {"radius", 3}, {"by", -0.4}}}}}).ok);
        const std::string was = kept(f.state.scene);
        usize tiles = 0;
        for (const world::Entity& e : f.state.scene.entities()) tiles += e.name == "roof_tile" ? usize{1} : usize{0};
        GIANT_CHECK(tiles > 10);
        // Left alone it stands, every piece of it.
        GIANT_CHECK(f.run("simulate", {{"on", true}}).ok);
        f.frames(200);
        usize loose = 0;
        GIANT_CHECK(f.broken(loose).empty() && loose == 0);
        // A small charge on the roof: tiles there go, not all.
        const world::Building& b = f.state.scene.buildings.front();
        const LivingRoof on(f.state, b);
        GIANT_CHECK(on.there());
        const DVec3 at = on.at(0.3, 0.25) + DVec3{0.0, 0.4, 0.0};
        GIANT_CHECK(f.run("explode", {{"position", {at.x, at.y, at.z}}, {"kilograms", 3}}).ok);
        f.frames(200);
        const auto of = f.broken(loose);
        const usize gone = of.contains("roof_tile") ? of.at("roof_tile") : 0;
        std::printf("%s: a 3 kg charge on the roof: %zu of %zu sections of tiles broken, %zu pieces loose\n", roof, gone, tiles, loose);
        GIANT_CHECK(gone > 0 && gone < tiles);
        // Sculpted while broken, undone, and put back.
        GIANT_CHECK(f.run("set_building", {{"building", "Building 1"}, {"sculpt", {{{"at", {14, 8, 10}}, {"radius", 3}, {"by", 0.5}}}}}).ok);
        f.frames(60);
        GIANT_CHECK(f.run("undo").ok);
        f.frames(20);
        GIANT_CHECK(f.run("simulate", {{"on", false}}).ok && alike(kept(f.state.scene), was));
        (void)f.broken(loose);
        GIANT_CHECK(loose == 0);
    }
}

GIANT_TEST("living buildings: ways go round one and follow its sides; it stands on what its walls are, hit by rays where they are") {
    Solid f;
    const DVec3 a{-10, 0, 6}, b{26, 0, 6};
    const double open = f.way(a, b);
    GIANT_CHECK(open > 0.0 && open < 37.0);
    GIANT_CHECK(f.run("add_building", {{"set", "grey box"}, {"points", rectangle(0, 0, 16, 12)}, {"storeys", 2}, {"door", false}, {"stairs", false}}).ok);
    const double round = f.way(a, b);
    GIANT_CHECK(round > open + 2.0);
    // The far side pulled out 12 m: a longer way; back: the same as before.
    usize side = 0;
    const world::Building first = f.state.scene.buildings.front();
    for (usize i = 0; i < 4; ++i) side = building_side_out(first, i).z > 0.9 ? i : side;
    GIANT_CHECK(f.run("set_building", {{"building", "Building 1"}, {"push", {{"side", side}, {"by", 12}}}}).ok);
    const double longer = f.way({8, 0, -4}, {8, 0, 30}), straight = 34.0;
    GIANT_CHECK(longer > straight + 2.0);
    // (Off the joint between two walls, where a ray may slip by.)
    const ai::CommandResult ray = f.run("raycast", {{"origin", {9, 0.3, 40}}, {"direction", {0, 0, -1}}, {"max_distance", 60}});
    GIANT_CHECK(ray.ok && ray.value.value("hit", false));
    if (ray.ok && ray.value.contains("point")) GIANT_CHECK(std::abs(ray.value["point"][2].get<double>() - 24.0) < 0.3);
    GIANT_CHECK(f.run("undo").ok && std::abs(f.way(a, b) - round) < 0.3);
    GIANT_CHECK(f.run("delete_building", {{"building", "Building 1"}}).ok && std::abs(f.way(a, b) - open) < 0.3);
}

GIANT_TEST("living buildings in a world streamed by cells: kept while far, whole again when near, refused while half there") {
    Solid f;
    WorldStreaming world;
    SceneFrame frame;
    f.state.world = &world;
    f.physics.take_frame_changes = [&frame] { return frame.take_for_followers(); };
    world.settings.load_radius = 200;
    world.settings.unload_margin = 64;
    world.settings.unload_every = 1;
    const fs::path folder = fs::temp_directory_path() / ("giant_living_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    GIANT_CHECK(f.run("add_building", {{"set", "grey box"}, {"name", "near"}, {"points", rectangle(0, 0, 12, 8)}}).ok);
    GIANT_CHECK(f.run("add_building", {{"set", "grey box"}, {"name", "far"}, {"points", rectangle(3000, 0, 12, 8)}}).ok);
    const auto there = [&](u64 id) {
        usize n = 0;
        for (const world::Entity& e : f.state.scene.entities()) n += e.building.building == id ? usize{1} : usize{0};
        return n;
    };
    const auto go = [&](double x) {
        for (int k = 0; k < 60; ++k) {
            world.finish_reads();
            scene_frame(f.state.scene, *f.renderer, *f.meshes, frame);
            world.update(f.state.scene, f.state.scene_generation, {x, 10.0, 0.0}, frame);
        }
    };
    GIANT_CHECK(f.run("save_world", {{"folder", path_to_utf8(folder)}}).ok);
    const world::Building far_one = f.state.scene.buildings[1];
    go(0.0);
    GIANT_CHECK(there(far_one.id) == 0 && f.state.scene.buildings.size() == 2);
    // Far: refused, unchanged. Near ones are changed as ever.
    GIANT_CHECK(!f.run("set_building", {{"building", "far"}, {"storeys", 3}}).ok && !f.run("delete_building", {{"building", "far"}}).ok);
    GIANT_CHECK(!f.run("release_building", {{"building", "far"}}).ok && f.state.scene.buildings[1] == far_one);
    GIANT_CHECK(f.run("set_building", {{"building", "near"}, {"storeys", 3}}).ok);
    GIANT_CHECK(f.run("save_world").ok);
    go(3000.0);
    GIANT_CHECK(there(far_one.id) == far_one.pieces && there(f.state.scene.buildings[0].id) == 0);
    GIANT_CHECK(f.run("set_building", {{"building", "far"}, {"storeys", 1}}).ok && there(far_one.id) == f.state.scene.buildings[1].pieces);
    GIANT_CHECK(f.run("save_world").ok);
    // Opened anew: both as they were left.
    const std::vector<world::Building> left = f.state.scene.buildings;
    GIANT_CHECK(f.run("new_scene").ok && f.state.scene.buildings.empty());
    GIANT_CHECK(f.run("open_world", {{"folder", path_to_utf8(folder)}, {"discard_unsaved", true}}).ok);
    GIANT_CHECK(f.state.scene.buildings == left);
    go(0.0);
    GIANT_CHECK(there(left[0].id) == left[0].pieces && there(left[1].id) == 0);
    f.physics.take_frame_changes = nullptr;
    f.state.world = nullptr;
    std::error_code e;
    fs::remove_all(folder, e);
}
