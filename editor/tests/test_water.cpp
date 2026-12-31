// Water in the editor: lakes, rivers and the sea made, changed and
// removed by command (undoable, saved with the scene and the world), and
// asked where water is.
#include "../src/editor_commands.h"
#include "../src/mesh_library.h"

#include "giant_test.h"

#include "giant/world/water.h"

#include <cmath>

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
        register_terrain_commands(commands, state);
        register_water_commands(commands, state);
    }
    ai::CommandResult run(const char* name, const Json& args = Json::object()) {
        return commands.execute(name, args, {});
    }
};

Json square(double size) { return Json::array({{0, 0}, {size, 0}, {size, size}, {0, size}}); }

} // namespace

GIANT_TEST("water commands: made, changed, renamed, removed, undone, refused when wrong") {
    Fixture f;
    ai::CommandResult r = f.run("create_water", {{"name", "pond"}, {"kind", "lake"}, {"level", 2.0}, {"outline", square(20)}});
    GIANT_CHECK(r.ok && r.value["kind"] == "lake" && r.value["bounds"]["to"][0] == 20.0);
    GIANT_CHECK(f.state.scene.water.size() == 1 && f.state.scene.water[0].level == 2.0f);
    // Refused: the same name, a lake without an outline, a river with one point, a bad kind.
    GIANT_CHECK(!f.run("create_water", {{"name", "pond"}, {"kind", "sea"}}).ok);
    GIANT_CHECK(!f.run("create_water", {{"name", "b"}, {"kind", "lake"}, {"level", 1.0}}).ok);
    GIANT_CHECK(!f.run("create_water", {{"name", "b"}, {"kind", "river"},
                                        {"path", {{{"x", 0}, {"z", 0}, {"width", 4}, {"level", 1}}}}}).ok);
    GIANT_CHECK(!f.run("create_water", {{"name", "b"}, {"kind", "pool"}}).ok);
    GIANT_CHECK(f.state.scene.water.size() == 1);
    r = f.run("create_water", {{"name", "brook"},
                               {"kind", "river"},
                               {"flow", 3.0},
                               {"path", {{{"x", 0}, {"z", 50}, {"width", 4}, {"level", 3}},
                                         {{"x", 40}, {"z", 50}, {"width", 8}, {"level", 1}}}}});
    GIANT_CHECK(r.ok && f.state.scene.water.size() == 2);
    // Changed: only what is given; renamed; a new kind drops the old points.
    GIANT_CHECK(f.run("set_water", {{"name", "pond"}, {"level", 2.5}, {"color", {0.1, 0.2, 0.3}}}).ok);
    GIANT_CHECK(f.state.scene.water[0].level == 2.5f && f.state.scene.water[0].outline.size() == 4 &&
                f.state.scene.water[0].color.z == 0.3f);
    GIANT_CHECK(f.run("set_water", {{"name", "pond"}, {"litter", 0.75}}).ok && f.state.scene.water[0].litter == 0.75f);
    GIANT_CHECK(f.run("set_water", {{"name", "pond"}, {"lilies", 0.5}, {"plankton", 0.25}}).ok && f.state.scene.water[0].lilies == 0.5f && f.state.scene.water[0].plankton == 0.25f);
    GIANT_CHECK(f.run("set_water", {{"name", "pond"}, {"fish", 0.25}}).ok && f.state.scene.water[0].fish == 0.25f && !f.run("set_water", {{"name", "pond"}, {"fish", -1.0}}).ok);
    GIANT_CHECK(f.run("set_water", {{"name", "pond"}, {"tide", 2.0}}).ok && f.state.scene.water[0].tide == 2.0f && !f.run("set_water", {{"name", "pond"}, {"tide", 21.0}}).ok);
    GIANT_CHECK(!f.run("set_water", {{"name", "pond"}, {"litter", 1.5}}).ok && f.state.scene.water[0].litter == 0.75f);
    GIANT_CHECK(!f.run("set_water", {{"name", "pond"}, {"new_name", "brook"}}).ok);
    GIANT_CHECK(f.run("set_water", {{"name", "pond"}, {"new_name", "mere"}}).ok && f.state.scene.water[0].name == "mere");
    GIANT_CHECK(!f.run("set_water", {{"name", "mere"}, {"kind", "river"}}).ok); // a river needs a path
    GIANT_CHECK(f.run("set_water", {{"name", "mere"}, {"kind", "sea"}}).ok && f.state.scene.water[0].outline.empty());
    GIANT_CHECK(!f.run("set_water", {{"name", "nothing"}, {"level", 1.0}}).ok);
    // Undone step by step, and done again.
    GIANT_CHECK(f.run("undo").ok && f.state.scene.water[0].kind == world::WaterKind::lake);
    GIANT_CHECK(f.run("undo").ok && f.state.scene.water[0].name == "pond");
    GIANT_CHECK(f.run("remove_water", {{"name", "brook"}}).ok && f.state.scene.water.size() == 1);
    GIANT_CHECK(!f.run("remove_water", {{"name", "brook"}}).ok);
    GIANT_CHECK(f.run("undo").ok && f.state.scene.water.size() == 2 && f.state.scene.water[1].name == "brook");
    // Saved and loaded with the scene.
    world::Scene loaded;
    GIANT_CHECK(!world::load_scene(world::save_scene(f.state.scene), loaded).has_value());
    GIANT_CHECK(loaded.water == f.state.scene.water);
}

GIANT_TEST("water commands: where water is, its level, depth over the ground and a river's flow") {
    Fixture f;
    // Flat ground at 0 over one 64 m cell.
    GIANT_CHECK(f.run("create_terrain", {{"from", {0, 0}}, {"to", {63, 63}}, {"samples", 16}}).ok);
    GIANT_CHECK(f.run("create_water", {{"name", "pond"}, {"kind", "lake"}, {"level", 2.0}, {"outline", square(20)}}).ok);
    GIANT_CHECK(f.run("create_water", {{"name", "brook"},
                                       {"kind", "river"},
                                       {"flow", 3.0},
                                       {"path", {{{"x", 0}, {"z", 50}, {"width", 4}, {"level", 3}},
                                                 {{"x", 40}, {"z", 50}, {"width", 8}, {"level", 1}}}}})
                    .ok);
    GIANT_CHECK(f.run("create_water", {{"name", "low"}, {"kind", "sea"}, {"level", -1.0}}).ok); // under the ground
    const ai::CommandResult r = f.run("get_water", {{"points", {{5, 5}, {20, 50}, {30, 30}, {500, 500}}}});
    GIANT_CHECK(r.ok && r.value["water"].size() == 3);
    const Json& at = r.value["at"];
    GIANT_CHECK(at[0]["name"] == "pond" && at[0]["level"] == 2.0 && std::fabs(at[0]["depth"].get<double>() - 2.0) < 1e-6);
    GIANT_CHECK(at[1]["name"] == "brook" && std::fabs(at[1]["level"].get<double>() - 2.0) < 1e-5 &&
                std::fabs(at[1]["flow"][0].get<double>() - 3.0) < 1e-5 && std::fabs(at[1]["width"].get<double>() - 6.0) < 1e-5);
    GIANT_CHECK(at[2].is_null()); // only the sea, under the ground
    GIANT_CHECK(at[3]["name"] == "low" && at[3]["depth"].is_null()); // no ground there
}

namespace {

// Ground 8 m a sample over tiles (0..3, 0..3): a valley falling to x = 0
// with a bowl 6 m deep in its floor round (128, 128).
void valley_with_bowl(world::Terrain& t) {
    t.set_samples(8);
    for (i32 tz = 0; tz < 4; ++tz) {
        for (i32 tx = 0; tx < 4; ++tx) {
            world::Terrain::Heights h(64);
            for (u32 j = 0; j < 8; ++j) {
                for (u32 i = 0; i < 8; ++i) {
                    const double x = tx * 64.0 + i * 8.0, z = tz * 64.0 + j * 8.0;
                    const double bowl =
                        std::max(0.0, 6.0 - std::hypot(x - 128.0, z - 128.0) * 0.25);
                    h[j * 8 + i] =
                        static_cast<float>(0.05 * x + 0.2 * std::abs(z - 128.0) - bowl + 20.0);
                }
            }
            t.set({tx, tz}, h);
        }
    }
}

} // namespace

GIANT_TEST("water commands: fill_basin makes a lake to the ground's spill; refused where water runs off") {
    Fixture f;
    valley_with_bowl(f.state.scene.terrain);
    ai::CommandResult r = f.run("fill_basin", {{"name", "bowl"}, {"x", 128.0}, {"z", 128.0}});
    GIANT_CHECK(r.ok);
    GIANT_CHECK(f.state.scene.water.size() == 1 && f.state.scene.water[0].kind == world::WaterKind::lake);
    const float spill = r.value["spill"]["level"].get<float>();
    GIANT_CHECK(f.state.scene.water[0].level == spill);
    GIANT_CHECK(r.value["capacity"].get<double>() > 0.0);
    GIANT_CHECK(r.value["spill"]["x"].get<double>() < 128.0); // it spills down the valley
    GIANT_CHECK(world::shore_crosses_itself(f.state.scene.water[0].outline) == false);
    // The water is at the bowl's middle, at its level.
    const auto here = world::water_at(f.state.scene.water, 128.0, 128.0);
    GIANT_CHECK(here && here->level == spill);
    // Lower: a smaller lake.
    r = f.run("fill_basin", {{"name", "half"}, {"x", 128.0}, {"z", 128.0}, {"level", spill - 2.0}});
    GIANT_CHECK(r.ok && r.value["volume"].get<double>() < r.value["capacity"].get<double>());
    // Over the spill: lowered to it; under the ground: refused.
    r = f.run("fill_basin", {{"name", "high"}, {"x", 128.0}, {"z", 128.0}, {"level", spill + 50.0}});
    GIANT_CHECK(r.ok && f.state.scene.water.back().level == spill);
    GIANT_CHECK(!f.run("fill_basin", {{"name", "low"}, {"x", 128.0}, {"z", 128.0}, {"level", -100.0}}).ok);
    GIANT_CHECK(f.run("undo").ok);
    GIANT_CHECK(!f.run("fill_basin", {{"name", "bowl"}, {"x", 128.0}, {"z", 128.0}}).ok); // the name is taken
    GIANT_CHECK(!f.run("fill_basin", {{"name", "slope"}, {"x", 200.0}, {"z", 60.0}}).ok); // runs off
    GIANT_CHECK(!f.run("fill_basin", {{"name", "none"}, {"x", 900.0}, {"z", 60.0}}).ok);  // no ground
    GIANT_CHECK(f.run("undo").ok && f.state.scene.water.size() == 1);
}

GIANT_TEST("water commands: trace_river follows the ground down and fills the basin it crosses") {
    Fixture f;
    valley_with_bowl(f.state.scene.terrain);
    ai::CommandResult r = f.run("trace_river", {{"name", "brook"}, {"x", 240.0}, {"z", 128.0}, {"flow", 4.0}});
    GIANT_CHECK(r.ok && r.value["lakes_skipped"] == 0);
    const auto& waters = f.state.scene.water;
    GIANT_CHECK(waters.size() == 2);
    GIANT_CHECK(waters[0].name == "brook" && waters[0].kind == world::WaterKind::river);
    GIANT_CHECK(waters[0].path.front().x > 200.0 && waters[0].path.back().x < 8.5); // to the valley's foot
    GIANT_CHECK(waters[0].flow > 0.0f);
    GIANT_CHECK(waters[1].name == "brook lake 1" && waters[1].kind == world::WaterKind::lake);
    GIANT_CHECK(f.run("undo").ok && f.state.scene.water.empty()); // one change
    r = f.run("trace_river", {{"name", "brook"}, {"x", 240.0}, {"z", 128.0}, {"flow", 4.0}, {"lakes", false}});
    GIANT_CHECK(r.ok && f.state.scene.water.size() == 1);
    for (usize k = 1; k < f.state.scene.water[0].path.size(); ++k) {
        GIANT_CHECK(f.state.scene.water[0].path[k].level <= f.state.scene.water[0].path[k - 1].level + 1e-4f);
    }
}

GIANT_TEST("water commands: trace_river leaves the puddles of rough ground to the river") {
    // Review: every pit in a rough bed became a lake, past the scene's limit.
    Fixture f;
    world::Terrain& t = f.state.scene.terrain;
    t.set_samples(8);
    u32 hash = 7;
    for (i32 tz = 0; tz < 4; ++tz) {
        for (i32 tx = 0; tx < 4; ++tx) {
            world::Terrain::Heights h(64);
            for (u32 j = 0; j < 8; ++j) {
                for (u32 i = 0; i < 8; ++i) {
                    hash = hash * 1664525u + 1013904223u;
                    const double x = tx * 64.0 + i * 8.0, z = tz * 64.0 + j * 8.0;
                    const double bump = 0.3 * (static_cast<double>(hash >> 8) / 16777216.0 - 0.5);
                    h[j * 8 + i] = static_cast<float>(0.05 * x + 0.2 * std::abs(z - 128.0) + 20.0 + bump);
                }
            }
            t.set({tx, tz}, h);
        }
    }
    const ai::CommandResult r = f.run("trace_river", {{"name", "brook"}, {"x", 240.0}, {"z", 128.0}, {"flow", 4.0}});
    GIANT_CHECK(r.ok && r.value["lakes_skipped"] == 0);
    GIANT_CHECK(f.state.scene.water.size() == 1); // no lake: each pit is a puddle under 100 square metres
}

GIANT_TEST("water commands: a lake whose outline crosses itself or has no area, or a second sea, is refused") {
    Fixture f;
    const auto lake = [](const char* name, Json outline) {
        return Json{{"name", name}, {"kind", "lake"}, {"level", 1.0}, {"outline", std::move(outline)}};
    };
    // A bow tie, a line, three points that are two, a shore touching itself at a corner.
    ai::CommandResult r = f.run("create_water", lake("bow", Json::array({{0, 0}, {10, 10}, {10, 0}, {0, 6}})));
    GIANT_CHECK(!r.ok && r.error.find("crosses") != std::string::npos);
    r = f.run("create_water", lake("line", Json::array({{0, 0}, {5, 5}, {10, 10}})));
    GIANT_CHECK(!r.ok && r.error.find("no area") != std::string::npos);
    GIANT_CHECK(!f.run("create_water", lake("two", Json::array({{0, 0}, {5, 5}, {5, 5}}))).ok);
    GIANT_CHECK(!f.run("create_water", lake("pinch", Json::array({{0, 0}, {10, 0}, {5, 5}, {10, 10}, {0, 10}, {5, 5}}))).ok);
    GIANT_CHECK(f.state.scene.water.empty());
    // Points repeated one after another, or the first again at the end: fine (left out).
    GIANT_CHECK(f.run("create_water", lake("pond", Json::array({{0, 0}, {10, 0}, {10, 0}, {10, 10}, {0, 10}, {0, 0}}))).ok);
    // Changed to cross: refused, the pond as it was.
    GIANT_CHECK(!f.run("set_water", {{"name", "pond"}, {"outline", Json::array({{0, 0}, {10, 10}, {10, 0}, {0, 6}})}}).ok);
    GIANT_CHECK(f.state.scene.water[0].outline.size() == 6);
    // A lake saved with a bad shore (not drawn) still opens, and its level can be changed.
    world::Water bad;
    bad.name = "bad";
    bad.kind = world::WaterKind::lake;
    bad.level = 1.0f;
    bad.outline = {{0, 0}, {10, 10}, {10, 0}, {0, 6}};
    GIANT_CHECK(!world::check_water(bad).has_value() && world::check_lake_shore(bad).has_value());
    world::Scene with_bad;
    with_bad.water.push_back(bad);
    world::Scene loaded;
    GIANT_CHECK(!world::load_scene(world::save_scene(with_bad), loaded).has_value() && loaded.water.size() == 1);
    f.state.scene.water.push_back(bad);
    GIANT_CHECK(f.run("set_water", {{"name", "bad"}, {"level", 2.0}}).ok);
    // One sea: a second refused, made or changed to one; the sea renamed or changed is fine.
    GIANT_CHECK(f.run("create_water", {{"name", "sea"}, {"kind", "sea"}, {"level", 0.0}}).ok);
    r = f.run("create_water", {{"name", "ocean"}, {"kind", "sea"}, {"level", 0.0}});
    GIANT_CHECK(!r.ok && r.error.find("sea already") != std::string::npos);
    GIANT_CHECK(!f.run("set_water", {{"name", "pond"}, {"kind", "sea"}}).ok);
    GIANT_CHECK(f.run("set_water", {{"name", "sea"}, {"level", 0.5}, {"new_name", "the sea"}}).ok);
    GIANT_CHECK(f.run("set_water", {{"name", "the sea"}, {"kind", "sea"}}).ok);
    // A bad lake's kind given unchanged: still only its level changed.
    GIANT_CHECK(f.run("set_water", {{"name", "bad"}, {"kind", "lake"}, {"level", 1.5}}).ok);
    // A scene file with two seas: each still changed.
    world::Water sea2;
    sea2.name = "sea2";
    sea2.kind = world::WaterKind::sea;
    f.state.scene.water.push_back(sea2);
    GIANT_CHECK(f.run("set_water", {{"name", "sea2"}, {"level", 1.0}}).ok);
    GIANT_CHECK(f.run("set_water", {{"name", "the sea"}, {"level", 0.25}}).ok);
}
