// The ground recipe's commands: the ground follows the steps by the
// difference, so what was shaped by hand on top is kept.
#include "../src/editor_commands.h"
#include "../src/mesh_library.h"
#include "../src/terrain_meshes.h"
#include "../src/world_streaming.h"

#include "giant_test.h"

#include "giant/world/roads.h"
#include "giant/core/png.h"
#include "giant/world/ground_recipe.h"
#include "giant/world/water.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

using namespace giant;
using namespace giant::editor;
using ai::Json;
using world::CellCoord;
using world::Terrain;

namespace {

struct Fixture {
    ai::CommandRegistry commands;
    MeshLibrary meshes{nullptr};
    TerrainMeshes terrain{nullptr};
    WorldStreaming world;
    EditorState state;
    std::vector<std::filesystem::path> files;
    Fixture() {
        state.meshes = &meshes;
        state.terrain_meshes = &terrain;
        state.world = &world;
        register_scene_commands(commands, state);
        register_terrain_commands(commands, state);
    }
    ~Fixture() {
        std::error_code ignored;
        for (const auto& f : files) std::filesystem::remove(f, ignored);
    }
    ai::CommandResult run(const char* name, const Json& args = Json::object()) {
        return commands.execute(name, args, {});
    }
    // A 2 x 2 map, 16 bits: the grey of each corner, 0 to 65535.
    std::string map(const char* name, u16 a, u16 b, u16 c, u16 d) {
        const std::filesystem::path file =
            std::filesystem::temp_directory_path() /
            (std::string("giant_recipe_") + name + "_" +
             std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + ".r16");
        write(file, a, b, c, d);
        files.push_back(file);
        return file.generic_string();
    }
    static void write(const std::filesystem::path& file, u16 a, u16 b, u16 c, u16 d) {
        std::ofstream out(file, std::ios::binary | std::ios::trunc);
        for (const u16 v : {a, b, c, d}) {
            const char bytes[] = {static_cast<char>(v & 0xFF), static_cast<char>(v >> 8)};
            out.write(bytes, 2);
        }
    }
    double at(double x, double z) const { return state.scene.terrain.height_at(x, z).value(); }
};

Json import_step(const std::string& file, double to, double low, double high) {
    return {{"kind", "import"}, {"file", file}, {"from", {0, 0}}, {"to", {to, to}}, {"low", low}, {"high", high}};
}

bool near(double a, double b) { return std::fabs(a - b) < 1e-3; }

} // namespace

GIANT_TEST("ground recipe commands: an import step makes the ground; later steps shape it; all undone in one step") {
    Fixture f;
    GIANT_CHECK(f.run("create_terrain", {{"from", {0, 0}}, {"to", {1, 1}}, {"samples", 16}, {"height", 0}}).ok);
    GIANT_CHECK(f.run("remove_terrain", {{"from", {0, 0}}, {"to", {1, 1}}}).ok); // (16 samples a tile, no tiles)
    const std::string white = f.map("white", 65535, 65535, 65535, 65535);
    Json steps = Json::array({import_step(white, 128, 0, 20)});
    ai::CommandResult r = f.run("set_ground_recipe", {{"steps", steps}});
    GIANT_CHECK(r.ok && r.value["tiles_made"] == 4 && r.value["tiles_changed"] == 0);
    const Terrain& t = f.state.scene.terrain;
    GIANT_CHECK(t.size() == 4 && near(f.at(10, 10), 20.0) && near(f.at(100, 100), 20.0));
    // A raise inside an outline, fading in over 8 m: only the tile it lies in is made again.
    const u64 far_version = t.version({1, 1});
    steps.push_back({{"kind", "raise"}, {"name", "mound"}, {"amount", 5}, {"falloff", 8},
                     {"outline", {{8, 8}, {56, 8}, {56, 56}, {8, 56}}}});
    r = f.run("set_ground_recipe", {{"steps", steps}});
    GIANT_CHECK(r.ok && r.value["tiles_changed"] == 1 && r.value["tiles_made"] == 0);
    GIANT_CHECK(near(f.at(32, 32), 25.0) && near(f.at(4, 4), 20.0) && f.at(12, 32) > 20.5 && f.at(12, 32) < 24.5);
    GIANT_CHECK(t.version({1, 1}) == far_version);
    const ai::CommandResult got = f.run("get_ground_recipe");
    GIANT_CHECK(got.ok && got.value["steps"].size() == 2 && got.value["steps"][1]["name"] == "mound");
    GIANT_CHECK(got.value["areas"][0]["to"][0] == 128.0 && got.value["areas"][1]["from"][0] == 8.0);
    // Undone, the mound and its step are gone; redone, back.
    GIANT_CHECK(f.run("undo").ok && near(f.at(32, 32), 20.0) && f.state.scene.recipe.steps.size() == 1);
    GIANT_CHECK(f.run("redo").ok && near(f.at(32, 32), 25.0) && f.state.scene.recipe.steps.size() == 2);
    // The same list again changes nothing and is no undo step.
    r = f.run("set_ground_recipe", {{"steps", steps}});
    GIANT_CHECK(r.ok && r.value["tiles_changed"] == 0);
    GIANT_CHECK(f.run("undo").ok && f.state.scene.recipe.steps.size() == 1);
    GIANT_CHECK(f.run("undo").ok && t.size() == 0 && f.state.scene.recipe.steps.empty());
}

GIANT_TEST("ground recipe commands: ground sculpted by hand keeps its shape when a step under it changes") {
    Fixture f;
    GIANT_CHECK(f.run("create_terrain", {{"from", {0, 0}}, {"to", {63, 63}}, {"samples", 16}, {"height", 3}}).ok);
    Json steps = Json::array({{{"kind", "raise"}, {"amount", 10}}});
    GIANT_CHECK(f.run("set_ground_recipe", {{"steps", steps}}).ok && near(f.at(32, 32), 13.0)); // on what was there
    // A dip by hand at one sample.
    {
        Terrain& t = f.state.scene.terrain;
        (*t.modify({0, 0}))[8 * 16 + 8] -= 4.0f;
    }
    GIANT_CHECK(near(f.at(32, 32), 9.0));
    steps[0]["amount"] = 25;
    GIANT_CHECK(f.run("set_ground_recipe", {{"steps", steps}}).ok);
    GIANT_CHECK(near(f.at(32, 32), 24.0) && near(f.at(8, 8), 28.0)); // the dip is still 4 m deep
    // Turned off, the step's ground goes and the dip stays; the list emptied leaves the same.
    steps[0]["enabled"] = false;
    GIANT_CHECK(f.run("set_ground_recipe", {{"steps", steps}}).ok && near(f.at(32, 32), -1.0) && near(f.at(8, 8), 3.0));
    GIANT_CHECK(f.run("set_ground_recipe", {{"steps", Json::array()}}).ok && near(f.at(32, 32), -1.0));
    // A terrace under a stamp: the steps the lists share are worked out once, the rest from there.
    const std::string ramp = f.map("ramp", 0, 65535, 0, 65535);
    steps = Json::array({{{"kind", "stamp"}, {"file", ramp}, {"from", {0, 0}}, {"to", {60, 60}}, {"low", 0}, {"high", 30}},
                         {{"kind", "terrace"}, {"amount", 10}, {"sharpness", 1}}});
    GIANT_CHECK(f.run("set_ground_recipe", {{"steps", steps}}).ok);
    const double stepped = f.at(20, 40); // the recipe's 10 m tread there (from y = 0), on the hand's ground
    steps[1]["amount"] = 5;
    GIANT_CHECK(f.run("set_ground_recipe", {{"steps", steps}}).ok);
    world::RecipeStep terrace;
    terrace.kind = world::RecipeStepKind::terrace;
    terrace.sharpness = 1.0f;
    terrace.amount = 10.0f;
    const float ten = world::recipe_step_height(terrace, nullptr, 20, 40, 10.0f); // the stamp gives 10 m at x = 20
    terrace.amount = 5.0f;
    const float five = world::recipe_step_height(terrace, nullptr, 20, 40, 10.0f);
    GIANT_CHECK(near(f.at(20, 40) - stepped, static_cast<double>(five - ten)));
}

GIANT_TEST("ground recipe commands: a map changed on disk moves the ground by the difference, and is undone") {
    Fixture f;
    GIANT_CHECK(f.run("create_terrain", {{"from", {0, 0}}, {"to", {127, 63}}, {"samples", 16}, {"height", 0}}).ok);
    const std::string file = f.map("swap", 0, 0, 0, 0);
    const Json steps = Json::array({import_step(file, 56, 0, 40), {{"kind", "raise"}, {"amount", 2}}});
    GIANT_CHECK(f.run("set_ground_recipe", {{"steps", steps}}).ok && near(f.at(20, 20), 2.0));
    (*f.state.scene.terrain.modify({0, 0}))[5 * 16 + 5] += 1.0f; // by hand, at (20, 20)
    const u64 beside = f.state.scene.terrain.version({1, 0});
    Fixture::write(f.files.back(), 32768, 32768, 32768, 32768); // the artist saves the map again: mid grey
    const ai::CommandResult r = f.run("set_ground_recipe", {{"steps", steps}});
    GIANT_CHECK(r.ok && r.value["tiles_changed"] == 1 && f.state.scene.terrain.version({1, 0}) == beside);
    GIANT_CHECK(std::fabs(f.at(20, 20) - 23.0) < 0.01 && std::fabs(f.at(40, 40) - 22.0) < 0.01);
    GIANT_CHECK(near(f.at(62, 62), 2.0)); // outside the map's rectangle
    // Undone: the ground of the old map, and the old map is what the next change starts from.
    GIANT_CHECK(f.run("undo").ok && near(f.at(20, 20), 3.0));
    GIANT_CHECK(f.run("set_ground_recipe", {{"steps", steps}}).ok && std::fabs(f.at(20, 20) - 23.0) < 0.01);
}

GIANT_TEST("ground recipe commands: bad steps, missing maps and work past the caps are refused, changing nothing") {
    Fixture f;
    GIANT_CHECK(f.run("create_terrain", {{"from", {0, 0}}, {"to", {63, 63}}, {"samples", 16}, {"height", 1}}).ok);
    const u64 version = f.state.scene.terrain.version({0, 0});
    const auto refused = [&](Json steps) {
        const ai::CommandResult r = f.run("set_ground_recipe", {{"steps", std::move(steps)}});
        return !r.ok && f.state.scene.recipe.steps.empty() && f.state.scene.terrain.version({0, 0}) == version &&
               f.state.scene.terrain.size() == 1;
    };
    GIANT_CHECK(refused(Json::array({{{"kind", "melt"}}})));
    GIANT_CHECK(refused(Json::array({{{"kind", "raise"}, {"amount", 1}, {"file", "x.r16"}}}))); // not a raise's
    GIANT_CHECK(refused(Json::array({{{"kind", "raise"}, {"amount", 1}, {"outline", {{0, 0}, {1, 1}}}}})));
    GIANT_CHECK(refused(Json::array({import_step("no/such/map.r16", 64, 0, 10)})));
    const std::string white = f.map("big", 65535, 65535, 65535, 65535);
    GIANT_CHECK(refused(Json::array({import_step(white, 64.0 * 5000, 0, 10)}))); // over 4096 tiles a command
    // A step turned off needs no file.
    Json off = import_step("no/such/map.r16", 64, 0, 10);
    off["enabled"] = false;
    GIANT_CHECK(f.run("set_ground_recipe", {{"steps", Json::array({off})}}).ok && near(f.at(5, 5), 1.0));
    GIANT_CHECK(f.state.scene.terrain.version({0, 0}) == version && f.state.scene.recipe.steps.size() == 1);
}

GIANT_TEST("ground recipe commands: a name, or a step put in the middle, makes again only the ground that differs") {
    Fixture f;
    GIANT_CHECK(f.run("create_terrain", {{"from", {0, 0}}, {"to", {127, 63}}, {"samples", 16}, {"height", 0}}).ok);
    Json steps = Json::array({{{"kind", "raise"}, {"amount", 4}},
                              {{"kind", "terrace"}, {"amount", 3}, {"sharpness", 1}}});
    GIANT_CHECK(f.run("set_ground_recipe", {{"steps", steps}}).ok);
    const Terrain& t = f.state.scene.terrain;
    const u64 left = t.version({0, 0}), right = t.version({1, 0});
    const double level = f.at(100, 30);
    // A name alone: the list is kept (one undo step), no tile is made again.
    steps[0]["name"] = "plateau";
    ai::CommandResult r = f.run("set_ground_recipe", {{"steps", steps}});
    GIANT_CHECK(r.ok && r.value["tiles_changed"] == 0 && r.value["area"].is_null());
    GIANT_CHECK(f.state.scene.recipe.steps[0].name == "plateau" && t.version({0, 0}) == left);
    // A mound put between the two, in the left tile: the terrace after it follows there, and only there.
    steps.insert(steps.begin() + 1, Json{{"kind", "raise"}, {"amount", 6},
                                         {"outline", {{8, 8}, {40, 8}, {40, 40}, {8, 40}}}});
    r = f.run("set_ground_recipe", {{"steps", steps}});
    GIANT_CHECK(r.ok && r.value["tiles_changed"] == 1 && t.version({1, 0}) == right && t.version({0, 0}) != left);
    GIANT_CHECK(near(f.at(100, 30), level) && near(f.at(60, 60), level));
    world::RecipeStep terrace;
    terrace.kind = world::RecipeStepKind::terrace;
    terrace.amount = 3.0f;
    terrace.sharpness = 1.0f;
    GIANT_CHECK(near(f.at(24, 24), world::recipe_step_height(terrace, nullptr, 24, 24, 10.0f)));
    // Taken out again (and the first step's name with it, in one undo step): as before.
    GIANT_CHECK(f.run("undo").ok && near(f.at(24, 24), level) && f.state.scene.recipe.steps.size() == 2);
    GIANT_CHECK(f.run("undo").ok && f.state.scene.recipe.steps[0].name.empty());
}

GIANT_TEST("ground recipe commands: a scene come back to by undo still knows the maps its ground was made with") {
    Fixture f;
    GIANT_CHECK(f.run("create_terrain", {{"from", {0, 0}}, {"to", {63, 63}}, {"samples", 16}, {"height", 0}}).ok);
    const std::string file = f.map("kept", 0, 0, 0, 0);
    const Json steps = Json::array({import_step(file, 56, 0, 40)});
    GIANT_CHECK(f.run("set_ground_recipe", {{"steps", steps}}).ok && near(f.at(20, 20), 0.0));
    Fixture::write(f.files.back(), 32768, 32768, 32768, 32768);
    GIANT_CHECK(f.run("set_ground_recipe", {{"steps", steps}}).ok && std::fabs(f.at(20, 20) - 20.0) < 0.01);
    // Another scene uses the recipe too; back by undo, and the map's change undone.
    GIANT_CHECK(f.run("new_scene").ok);
    GIANT_CHECK(f.run("create_terrain", {{"from", {0, 0}}, {"to", {63, 63}}, {"samples", 16}, {"height", 0}}).ok);
    GIANT_CHECK(f.run("set_ground_recipe", {{"steps", steps}}).ok);
    GIANT_CHECK(f.run("undo").ok && f.run("undo").ok && f.run("undo").ok); // the recipe, the terrain, the new scene
    GIANT_CHECK(std::fabs(f.at(20, 20) - 20.0) < 0.01);
    GIANT_CHECK(f.run("undo").ok && near(f.at(20, 20), 0.0)); // the ground of the black map
    GIANT_CHECK(f.run("set_ground_recipe", {{"steps", steps}}).ok && std::fabs(f.at(20, 20) - 20.0) < 0.01);
}

GIANT_TEST("ground recipe commands: a PNG is a height map too, for a step and for import_height_map") {
    Fixture f;
    GIANT_CHECK(f.run("create_terrain", {{"from", {0, 0}}, {"to", {63, 63}}, {"samples", 16}, {"height", 0}}).ok);
    const std::filesystem::path file =
        std::filesystem::temp_directory_path() /
        ("giant_recipe_png_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + ".PNG");
    f.files.push_back(file);
    {
        // 2 x 2: black on the first row, white on the second.
        const std::vector<u8> rgba = {0, 0, 0, 255, 0, 0, 0, 255, 255, 255, 255, 255, 255, 255, 255, 255};
        const std::string png = encode_png_rgba(2, 2, rgba);
        std::ofstream out(file, std::ios::binary);
        out.write(png.data(), static_cast<std::streamsize>(png.size()));
    }
    const Json steps = Json::array({import_step(file.generic_string(), 60, -10, 30)});
    GIANT_CHECK(f.run("set_ground_recipe", {{"steps", steps}}).ok);
    GIANT_CHECK(near(f.at(20, 0), -10.0) && near(f.at(20, 60), 30.0) && near(f.at(20, 30), 10.0));
    GIANT_CHECK(f.run("undo").ok && near(f.at(20, 30), 0.0));
    const ai::CommandResult r = f.run("import_height_map", {{"file", file.generic_string()}, {"from", {0, 0}},
                                                            {"to", {60, 60}}, {"low", 0}, {"high", 8}});
    GIANT_CHECK(r.ok && r.value["width"] == 2 && near(f.at(20, 30), 4.0));
    // Not a PNG under the name: refused with the file's name.
    {
        std::ofstream out(file, std::ios::binary | std::ios::trunc);
        out << "not an image";
    }
    const ai::CommandResult bad = f.run("set_ground_recipe", {{"steps", steps}});
    GIANT_CHECK(!bad.ok && bad.error.find("giant_recipe_png_") != std::string::npos);
}

GIANT_TEST("ground recipe commands: a map changed while the scene was closed is noticed by its mark") {
    Fixture f;
    GIANT_CHECK(f.run("create_terrain", {{"from", {0, 0}}, {"to", {63, 63}}, {"samples", 16}, {"height", 0}}).ok);
    const std::string file = f.map("mark", 0, 0, 0, 0);
    GIANT_CHECK(f.run("set_ground_recipe", {{"steps", Json::array({import_step(file, 56, 0, 40)})}}).ok);
    const Json kept = f.run("get_ground_recipe").value["steps"];
    GIANT_CHECK(kept[0]["made_with"].is_string() && kept[0]["made_with"].get<std::string>().size() == 16);
    // Saved, closed and opened again (another editor: nothing remembered); the map saved again meanwhile.
    const std::string text = world::save_scene(f.state.scene);
    Fixture g;
    GIANT_CHECK(!world::load_scene(text, g.state.scene).has_value());
    GIANT_CHECK(g.state.scene.recipe.steps[0].made_with == f.state.scene.recipe.steps[0].made_with);
    {
        Fixture h; // (a third editor: the map as it was is nothing to say, and no undo step)
        GIANT_CHECK(!world::load_scene(text, h.state.scene).has_value());
        const ai::CommandResult same = h.run("set_ground_recipe", {{"steps", kept}});
        GIANT_CHECK(same.ok && !same.value.contains("warning") && !h.run("undo").ok);
    }
    Fixture::write(f.files.back(), 32768, 32768, 32768, 32768);
    const ai::CommandResult r = g.run("set_ground_recipe", {{"steps", kept}});
    GIANT_CHECK(r.ok && r.value.contains("maps_changed_unseen") && r.value.contains("warning"));
    GIANT_CHECK(r.value.contains("maps_changed_unseen") && r.value.at("maps_changed_unseen").size() == 1);
    GIANT_CHECK(near(g.state.scene.terrain.height_at(20, 20).value(), 0.0)); // left as the old map made it
    GIANT_CHECK(g.state.scene.recipe.steps[0].made_with != f.state.scene.recipe.steps[0].made_with);
    // Told once: from here on the map as it is now is the one the ground goes by.
    const ai::CommandResult again = g.run("set_ground_recipe", {{"steps", kept}});
    GIANT_CHECK(again.ok && !again.value.contains("warning"));
    // A step turned off has made no ground: no mark, whatever was sent.
    Json off = kept;
    off[0]["enabled"] = false;
    GIANT_CHECK(g.run("set_ground_recipe", {{"steps", off}}).ok && g.state.scene.recipe.steps[0].made_with == 0);
    // A file that is there but of no kind read: refused by its ending.
    const std::filesystem::path tif = std::filesystem::path(file).replace_extension(".tif");
    g.files.push_back(tif);
    Fixture::write(tif, 1, 2, 3, 4);
    const ai::CommandResult ending = g.run("import_height_map", {{"file", tif.generic_string()}, {"from", {0, 0}}, {"to", {8, 8}}});
    GIANT_CHECK(!ending.ok && ending.error.find("height maps are .png") != std::string::npos);
}

GIANT_TEST("ground recipe commands: a river carves its bed, keeps hand sculpting, and follows a change under it") {
    Fixture f;
    // Ground falling 2% along x over 128 m: 20 m at x = 0, about 17.4 m at x = 128.
    const std::string slope = f.map("river", 0, 65535, 0, 65535);
    const Json ground = {{"kind", "import"}, {"file", slope}, {"from", {0, 0}}, {"to", {128, 64}}, {"low", 20}, {"high", 17.44}};
    GIANT_CHECK(f.run("set_ground_recipe", {{"steps", {ground}}}).ok);
    const double before = f.at(64, 32);
    Json river = {{"kind", "river"},
                  {"path", {{{"x", 4}, {"z", 32}, {"width", 6}}, {{"x", 124}, {"z", 32}, {"width", 6}}}},
                  {"amount", 1},
                  {"falloff", 4}};
    ai::CommandResult r = f.run("set_ground_recipe", {{"steps", {ground, river}}});
    GIANT_CHECK(r.ok);
    GIANT_CHECK(f.at(64, 32) < before - 1.0);    // its bed
    GIANT_CHECK(near(f.at(64, 50), 20.0 - 2.56 * 0.5)); // beside it, past the falloff: as it was
    // Read back with its spline.
    r = f.run("get_ground_recipe");
    GIANT_CHECK(r.ok && r.value["steps"][1]["kind"] == "river" && r.value["steps"][1]["path"].size() == 2);
    // Hand sculpting on the bank is kept when the river moves.
    GIANT_CHECK(f.run("sculpt_terrain", {{"op", "raise"}, {"points", {{100, 10}}}, {"radius", 2}, {"strength", 1}}).ok);
    const double sculpted = f.at(100, 10);
    river["path"][1]["z"] = 40;
    GIANT_CHECK(f.run("set_ground_recipe", {{"steps", {ground, river}}}).ok);
    GIANT_CHECK(near(f.at(100, 10), sculpted));
    // A change of the ground under one end reaches the whole river (its water reads all of it): undone, all back.
    const double mid = f.at(64, 34);
    Json raised = ground;
    raised["low"] = 25;
    GIANT_CHECK(f.run("set_ground_recipe", {{"steps", {raised, river}}}).ok);
    GIANT_CHECK(f.at(64, 34) > mid + 1.0);
    GIANT_CHECK(f.run("undo").ok && near(f.at(64, 34), mid));
    // Given downstream first: a warning.
    Json reversed = river;
    reversed["path"] = {river["path"][1], river["path"][0]};
    r = f.run("set_ground_recipe", {{"steps", {ground, reversed}}});
    GIANT_CHECK(r.ok && r.value.contains("rivers_running_uphill") && r.value["rivers_running_uphill"][0] == "steps[1]");
    GIANT_CHECK(f.run("undo").ok);
    // Refused: a river with an outline, or one point.
    Json bad = river;
    bad["outline"] = {{0, 0}, {10, 0}, {10, 10}};
    GIANT_CHECK(!f.run("set_ground_recipe", {{"steps", {ground, bad}}}).ok);
    bad = river;
    bad["path"] = {{{"x", 4}, {"z", 32}, {"width", 6}}};
    GIANT_CHECK(!f.run("set_ground_recipe", {{"steps", {ground, bad}}}).ok);
}

GIANT_TEST("ground recipe commands: a river carries water at its levels, a pool becomes a lake; undone, the water goes") {
    Fixture f;
    // Ground falling 2% along x over 256 m, with a dip 4 m deep at x = 128.
    const std::string slope = f.map("water", 0, 65535, 0, 65535);
    const Json ground = {{"kind", "import"}, {"file", slope}, {"from", {0, 0}}, {"to", {256, 128}}, {"low", 20}, {"high", 14.88}};
    const Json dip = {{"kind", "raise"}, {"amount", -4}, {"outline", {{116, 0}, {140, 0}, {140, 128}, {116, 128}}}, {"falloff", 8}};
    world::Water mere; // the scene's own water, not the recipe's
    mere.name = "mere";
    mere.level = 5.0f;
    mere.outline = {{300, 300}, {310, 300}, {310, 310}};
    f.state.scene.water.push_back(mere);
    Json river = {{"kind", "river"},
                  {"name", "beck"},
                  {"path", {{{"x", 4}, {"z", 64}, {"width", 6}}, {{"x", 252}, {"z", 64}, {"width", 6}}}},
                  {"falloff", 6}};
    ai::CommandResult r = f.run("set_ground_recipe", {{"steps", {ground, dip, river}}});
    GIANT_CHECK(r.ok);
    const std::vector<world::Water>& w = f.state.scene.water;
    usize rivers = 0, lakes = 0;
    for (const world::Water& b : w) {
        if (!b.from_recipe) continue;
        if (b.kind == world::WaterKind::river) {
            ++rivers;
            GIANT_CHECK(b.name.rfind("beck", 0) == 0 && b.flow > 0.2f);
            for (usize i = 1; i < b.path.size(); ++i) GIANT_CHECK(b.path[i].level <= b.path[i - 1].level);
            // Its water lies under the ground beside its channel.
            const world::RiverPoint& p = b.path[b.path.size() / 2];
            GIANT_CHECK(p.level < f.at(p.x, p.z + 8.0));
        } else {
            ++lakes;
            GIANT_CHECK(b.name == "beck pool 1" && b.outline.size() >= 6);
        }
    }
    GIANT_CHECK(rivers >= 1 && lakes == 1);
    GIANT_CHECK(r.value["water"].size() == rivers + lakes);
    GIANT_CHECK(w.front().name == "mere" && !w.front().from_recipe); // other water kept
    // Saved with the scene, marked as the recipe's.
    world::Scene loaded;
    GIANT_CHECK(!world::load_scene(world::save_scene(f.state.scene), loaded).has_value());
    GIANT_CHECK(loaded.water == f.state.scene.water);
    // Water off: the recipe's water goes, the ground stays; undone, it comes back.
    Json dry = river;
    dry["water"] = false;
    const double bed = f.at(60, 64);
    GIANT_CHECK(f.run("set_ground_recipe", {{"steps", {ground, dip, dry}}}).ok);
    GIANT_CHECK(f.state.scene.water.size() == 1 && near(f.at(60, 64), bed));
    GIANT_CHECK(f.run("undo").ok && f.state.scene.water.size() == 1 + rivers + lakes);
    // No river: none of the recipe's water left.
    GIANT_CHECK(f.run("set_ground_recipe", {{"steps", {ground, dip}}}).ok);
    GIANT_CHECK(f.state.scene.water.size() == 1);
    GIANT_CHECK(f.run("undo").ok && f.state.scene.water.size() == 1 + rivers + lakes);
}

GIANT_TEST("ground recipe commands: rivers' water has names of its own, lakes round bends, falls from lip to foot") {
    Fixture f;
    // A 5% slope (20 m at x = 0 to 7.2 m at x = 256), a 6 m cliff at x = 128, a dip on the flat below.
    const std::string slope = f.map("falls", 0, 65535, 0, 65535);
    const Json ground = {{"kind", "import"}, {"file", slope}, {"from", {0, 0}}, {"to", {256, 256}}, {"low", 20}, {"high", 7.2}};
    const Json cliff = {{"kind", "raise"}, {"amount", -6}, {"outline", {{128, 0}, {256, 0}, {256, 256}, {128, 256}}}};
    const Json dip = {{"kind", "raise"}, {"amount", -5}, {"outline", {{150, 100}, {230, 100}, {230, 230}, {150, 230}}}, {"falloff", 10}};
    world::Water beck; // the scene's own water, named as a river step is
    beck.name = "beck";
    beck.level = 1.0f;
    beck.outline = {{500, 500}, {510, 500}, {510, 510}};
    f.state.scene.water.push_back(beck);
    // Two river steps named alike; the second bends through the dip.
    const Json straight = {{"kind", "river"}, {"name", "beck"}, {"falloff", 4},
                           {"path", {{{"x", 4}, {"z", 40}, {"width", 4}}, {{"x", 252}, {"z", 40}, {"width", 4}}}}};
    const Json bend = {{"kind", "river"}, {"name", "beck"}, {"falloff", 4},
                       {"path", {{{"x", 140}, {"z", 120}, {"width", 4}}, {{"x", 200}, {"z", 130}, {"width", 4}},
                                 {{"x", 210}, {"z", 180}, {"width", 4}}, {{"x", 160}, {"z", 200}, {"width", 4}}}}};
    ai::CommandResult r = f.run("set_ground_recipe", {{"steps", {ground, cliff, dip, straight, bend}}});
    GIANT_CHECK(r.ok);
    std::vector<std::string> names;
    for (const world::Water& w : f.state.scene.water) {
        GIANT_CHECK(std::find(names.begin(), names.end(), w.name) == names.end());
        names.push_back(w.name);
        if (w.kind == world::WaterKind::lake && w.from_recipe) GIANT_CHECK(!world::shore_crosses_itself(w.outline));
    }
    GIANT_CHECK(std::count_if(f.state.scene.water.begin(), f.state.scene.water.end(), [](const world::Water& w) {
                    return w.from_recipe && w.kind == world::WaterKind::lake;
                }) >= 1);
    GIANT_CHECK(std::find(names.begin(), names.end(), "beck (2)") != names.end());
    world::Scene loaded;
    GIANT_CHECK(!world::load_scene(world::save_scene(f.state.scene), loaded).has_value());
    // The straight river's fall: two of its points a metre or so apart, one at the lip, one at the foot.
    bool fall = false;
    for (const world::Water& w : f.state.scene.water) {
        if (!w.from_recipe || w.kind != world::WaterKind::river) continue;
        for (usize i = 1; i < w.path.size(); ++i) {
            const double run = std::hypot(w.path[i].x - w.path[i - 1].x, w.path[i].z - w.path[i - 1].z);
            if (w.path[i - 1].level - w.path[i].level > 3.0f) fall = fall || run < 6.0;
        }
    }
    GIANT_CHECK(fall);
    // The same list again after other water came: no change, no undo step.
    world::Water mere = beck;
    mere.name = "mere";
    f.state.scene.water.push_back(mere);
    const std::vector<world::Water> now = f.state.scene.water;
    GIANT_CHECK(f.run("set_ground_recipe", {{"steps", {ground, cliff, dip, straight, bend}}}).ok);
    GIANT_CHECK(f.state.scene.water == now);
}

GIANT_TEST("ground recipe commands: rain wears the ground inside its outline, leaves the rest alone, and is undone") {
    Fixture f;
    // A 5% slope (20 m at x = 0 to 7.2 m at x = 256) with hills on it.
    const std::string slope = f.map("rain", 0, 65535, 0, 65535);
    const Json ground = {{"kind", "import"}, {"file", slope}, {"from", {0, 0}}, {"to", {256, 256}}, {"low", 20}, {"high", 7.2}};
    const Json hills = {{"kind", "noise"}, {"amount", 6}, {"wavelength", 48}};
    GIANT_CHECK(f.run("set_ground_recipe", {{"steps", {ground, hills}}}).ok);
    // Sculpted by hand far from the rain.
    GIANT_CHECK(f.run("sculpt_terrain", {{"op", "raise"}, {"points", {{200, 200}}}, {"radius", 4}, {"strength", 2}}).ok);
    const double mound = f.at(200, 200), outside = f.at(150, 64);
    std::vector<double> before;
    for (double x = 40.0; x <= 120.0; x += 2.0) before.push_back(f.at(x, 64.0));
    const Json rain = {{"kind", "erode"}, {"amount", 2}, {"seed", 3}, {"falloff", 4},
                       {"outline", {{32, 32}, {128, 32}, {128, 96}, {32, 96}}}};
    ai::CommandResult r = f.run("set_ground_recipe", {{"steps", {ground, hills, rain}}});
    GIANT_CHECK(r.ok && r.value["tiles_changed"].get<int>() >= 1);
    double moved = 0.0;
    usize k = 0;
    for (double x = 40.0; x <= 120.0; x += 2.0) moved = std::max(moved, std::abs(f.at(x, 64.0) - before[k++]));
    GIANT_CHECK(moved > 0.05);
    GIANT_CHECK(near(f.at(150, 64), outside) && near(f.at(200, 200), mound));
    // Read back as given.
    const ai::CommandResult got = f.run("get_ground_recipe");
    GIANT_CHECK(got.ok && got.value["steps"][2]["kind"] == "erode" && got.value["steps"][2]["seed"] == 3);
    // Refused: rain with no outline.
    Json bad = rain;
    bad.erase("outline");
    GIANT_CHECK(!f.run("set_ground_recipe", {{"steps", {ground, hills, bad}}}).ok);
    // Undone, the ground is as before.
    GIANT_CHECK(f.run("undo").ok);
    k = 0;
    for (double x = 40.0; x <= 120.0; x += 2.0) GIANT_CHECK(near(f.at(x, 64.0), before[k++]));
}

GIANT_TEST("ground recipe commands: hand sculpting under rain is kept when the rain changes; too much rain is refused") {
    Fixture f;
    GIANT_CHECK(f.run("create_terrain", {{"from", {0, 0}}, {"to", {7, 7}}, {"samples", 16}, {"height", 0}}).ok);
    const Json hills = {{"kind", "noise"}, {"amount", 8}, {"wavelength", 64}};
    Json rain = {{"kind", "erode"}, {"amount", 2}, {"seed", 3}, {"outline", {{0, 0}, {128, 0}, {128, 128}, {0, 128}}}};
    GIANT_CHECK(f.run("set_ground_recipe", {{"steps", {hills, rain}}}).ok);
    GIANT_CHECK(f.run("sculpt_terrain", {{"op", "raise"}, {"points", {{60, 60}}}, {"radius", 8}, {"strength", 2}}).ok);
    const double sculpted = f.at(60, 60);
    const world::GroundRecipe was = f.state.scene.recipe;
    rain["seed"] = 4;
    GIANT_CHECK(f.run("set_ground_recipe", {{"steps", {hills, rain}}}).ok);
    const world::GroundRecipe now = f.state.scene.recipe;
    const double expected = sculpted + static_cast<double>(world::recipe_height(now, {}, 60, 60)) -
                            static_cast<double>(world::recipe_height(was, {}, 60, 60));
    GIANT_CHECK(std::abs(f.at(60, 60) - expected) < 1.0e-3);
    GIANT_CHECK(std::abs(expected - sculpted) > 1.0e-4); // (the rain did move it)
    // The most rain over the largest outline, as it was and as it is (a change to its seed), is
    // work a command may do (k_max_recipe_work, 9 x 16,777,216: not run here, it is seconds).
    world::RecipeStep most;
    most.kind = world::RecipeStepKind::erode;
    most.amount = 4.0f;
    most.outline = {{0, 0}, {512, 0}, {512, 512}, {0, 512}};
    GIANT_CHECK(2 * world::recipe_step_rain(most) + 2 * world::recipe_step_samples(most) < usize{9} * 16777216);
    // Four steps of the most rain over 500 m each are more work than a command may do.
    Json heavy = Json::array({hills});
    for (int k = 0; k < 4; ++k) {
        heavy.push_back({{"kind", "erode"}, {"amount", 4}, {"seed", k}, {"outline", {{0, 0}, {500, 0}, {500, 500}, {0, 500}}}});
    }
    const ai::CommandResult r = f.run("set_ground_recipe", {{"steps", heavy}});
    GIANT_CHECK(!r.ok && r.error.find("heights through steps") != std::string::npos);
    GIANT_CHECK(f.state.scene.recipe == now);
}

GIANT_TEST("ground recipe commands: a trail's point moved reworks the corridors that change, and leaves the ground a fresh recipe would") {
    // Hills over 6 x 6 tiles, three trails that cross (one on the diagonal: its box is the map),
    // a river and a mound. Each edit's ground must be the ground the same list makes from nothing
    // (only the corridors that change are gone through: the rest of each box must come out as it
    // was, exactly), below zero too.
    const auto trail = [](double z, double bend, double dip) {
        Json path = Json::array();
        for (int i = 0; i < 30; ++i) {
            path.push_back({{"x", -180.0 + 12.0 * i}, {"z", z + 18.0 * std::sin(i * 0.5) + (i == 15 ? bend : 0.0)}, {"width", 3.0}});
        }
        return Json{{"kind", "path"}, {"surface", "trail"}, {"falloff", 4}, {"dip", dip}, {"path", path}};
    };
    const auto diagonal = [](double x) {
        return Json{{"kind", "path"}, {"surface", "trail"}, {"falloff", 3},
                    {"path", {{{"x", x}, {"z", -185.0}, {"width", 4.0}}, {{"x", x + 150.0}, {"z", 10.0}, {"width", 4.0}},
                              {{"x", x + 330.0}, {"z", 180.0}, {"width", 2.0}}}}};
    };
    const Json river = {{"kind", "river"}, {"falloff", 8}, {"amount", 1.0}, {"water", false},
                        {"path", {{{"x", 150.0}, {"z", -150.0}, {"width", 6.0}}, {{"x", 120.0}, {"z", 0.0}, {"width", 6.0}},
                                  {{"x", 160.0}, {"z", 150.0}, {"width", 6.0}}}}};
    const Json mound = {{"kind", "raise"}, {"amount", 1.5}, {"falloff", 6}, {"outline", {{70, 70}, {110, 70}, {110, 110}, {70, 110}}}};
    const Json hills = {{"base", 5}, {"amplitude", 6}, {"size", 60}, {"octaves", 3}, {"seed", 3}};
    const Json ground = {{"from", {-192, -192}}, {"to", {191, 191}}, {"samples", 16}, {"hills", hills}};
    Fixture f;
    GIANT_CHECK(f.run("create_terrain", ground).ok);
    Fixture plain;
    GIANT_CHECK(plain.run("create_terrain", ground).ok);
    const auto apart = [](const Fixture& a, const Fixture& b) {
        double worst = 0.0;
        for (double z = -192.0; z < 192.0; z += 4.0) {
            for (double x = -192.0; x < 192.0; x += 4.0) worst = std::max(worst, std::fabs(a.at(x, z) - b.at(x, z)));
        }
        return worst;
    };
    const std::vector<Json> lists = {
        Json::array({trail(-100, 0, 0.12), trail(80, 0, 0.12), diagonal(-170), river, mound}),
        Json::array({trail(-100, 9, 0.12), trail(80, 0, 0.12), diagonal(-170), river, mound}),   // the first one's point moved
        Json::array({trail(-100, 9, 0.12), trail(80, -7, 0.12), diagonal(-170), river, mound}),  // the second's
        Json::array({trail(-100, 9, 0.12), trail(80, -7, 0.6), diagonal(-170), river, mound}),   // its dip
        Json::array({trail(-100, 9, 0.12), trail(80, -7, 0.6), diagonal(-150), river, mound}),   // the diagonal moved
        Json::array({trail(80, -7, 0.6), diagonal(-150), river, mound}),                         // the first taken out
        Json::array({trail(80, -7, 0.6), diagonal(-150), river, mound, trail(-100, 0, 0.3)}),    // one after the mound
        Json::array({trail(80, -7, 0.6), river, diagonal(-150), mound, trail(-100, 0, 0.3)}),    // two swapped
    };
    for (usize k = 0; k < lists.size(); ++k) {
        const ai::CommandResult r = f.run("set_ground_recipe", {{"steps", lists[k]}});
        GIANT_CHECK(r.ok);
        Fixture fresh;
        GIANT_CHECK(fresh.run("create_terrain", ground).ok && fresh.run("set_ground_recipe", {{"steps", lists[k]}}).ok);
        GIANT_CHECK(apart(f, fresh) < 1e-4);
        // The first trail's point at (0, -100): far fewer tiles than its box's 6 rows of 6 move.
        if (k == 1) GIANT_CHECK(r.value["tiles_changed"].get<int>() >= 1 && r.value["tiles_changed"].get<int>() < 12);
    }
    // Undone all the way: the hills.
    for (usize k = 0; k < lists.size(); ++k) GIANT_CHECK(f.run("undo").ok);
    GIANT_CHECK(apart(f, plain) < 1e-4);
}

GIANT_TEST("ground recipe commands: any run of edits to crossing roads leaves the ground the whole recipe makes, asked of every tile") {
    // Eight roads, rivers and mounds thrown over 8 x 8 tiles, edited 40 times at random (a point moved, one added,
    // taken out, swapped, turned off, widened). Checked against the same list made with a step lying everywhere
    // before it, which goes through every tile whatever the steps' footprints say.
    u32 seed = 7;
    const auto pick = [&seed](double low, double high) {
        seed = seed * 1664525u + 1013904223u;
        return low + (high - low) * static_cast<double>(seed >> 8) / 16777216.0;
    };
    const auto point = [&] { return Json{{"x", pick(-250, 250)}, {"z", pick(-250, 250)}, {"width", pick(2, 12)}}; };
    const auto step = [&]() -> Json {
        const double kind = pick(0, 10);
        if (kind < 0.7) {
            const double x = pick(-200, 150), z = pick(-200, 150);
            return {{"kind", "erode"}, {"amount", 0.3}, {"falloff", 5}, {"outline", {{x, z}, {x + 50, z}, {x + 50, z + 40}, {x, z + 40}}}};
        }
        if (kind < 1.5) {
            const double x = pick(-200, 150), z = pick(-200, 150);
            return {{"kind", "raise"}, {"amount", pick(-3, 3)}, {"falloff", 6}, {"outline", {{x, z}, {x + 60, z}, {x + 60, z + 40}, {x, z + 40}}}};
        }
        Json path = Json::array();
        for (int i = 0; i < 2 + static_cast<int>(pick(0, 3)); ++i) path.push_back(point());
        if (kind < 3.0) return {{"kind", "river"}, {"falloff", pick(2, 12)}, {"amount", 1.0}, {"water", false}, {"path", path}};
        return {{"kind", "path"}, {"surface", kind < 7.0 ? "road" : "trail"}, {"falloff", pick(1, 30)}, {"amount", pick(0.02, 0.4)}, {"path", path}};
    };
    const Json hills = {{"base", 5}, {"amplitude", 8}, {"size", 70}, {"octaves", 3}, {"seed", 5}};
    const Json ground = {{"from", {-256, -256}}, {"to", {255, 255}}, {"samples", 16}, {"hills", hills}};
    Fixture f;
    GIANT_CHECK(f.run("create_terrain", ground).ok);
    // (High up, where a float's last digit is a tenth of a millimetre and rain makes a gully of it.)
    Json list = Json::array({Json{{"kind", "raise"}, {"amount", 1500.0}}});
    for (int i = 0; i < 8; ++i) list.push_back(step());
    GIANT_CHECK(f.run("set_ground_recipe", {{"steps", list}}).ok);
    for (int edit = 0; edit < 40; ++edit) {
        const usize k = static_cast<usize>(pick(0, static_cast<double>(list.size()) - 0.001));
        const double what = pick(0, 6);
        if (what < 3.0 && list[k].contains("path")) {
            const usize p = static_cast<usize>(pick(0, static_cast<double>(list[k]["path"].size()) - 0.001));
            list[k]["path"][p] = point();
        } else if (what < 3.7) {
            list.insert(list.begin() + static_cast<std::ptrdiff_t>(k), step());
        } else if (what < 4.4 && list.size() > 4) {
            list.erase(k);
        } else if (what < 4.6) {
            // (Undone and done again: the ground and what is kept of the roads go back too.)
            GIANT_CHECK(f.run("undo").ok && f.run("undo").ok && f.run("redo").ok && f.run("redo").ok);
        } else if (what < 5.0) {
            std::swap(list[k], list[(k + 1) % list.size()]);
        } else if (what < 5.5) {
            list[k]["enabled"] = !list[k].value("enabled", true);
        } else {
            list[k]["falloff"] = pick(1, 40);
        }
        const ai::CommandResult r = f.run("set_ground_recipe", {{"steps", list}});
        if (!r.ok) log_warning("test", r.error);
        GIANT_CHECK(r.ok);
        if (edit % 4 != 3) continue;
        Fixture whole;
        Json wide = list;
        wide.insert(wide.begin(), Json{{"kind", "raise"}, {"amount", 0.0}});
        GIANT_CHECK(whole.run("create_terrain", ground).ok && whole.run("set_ground_recipe", {{"steps", wide}}).ok);
        double worst = 0.0;
        for (double z = -256.0; z < 256.0; z += 4.0) {
            for (double x = -256.0; x < 256.0; x += 4.0) worst = std::max(worst, std::fabs(f.at(x, z) - whole.at(x, z)));
        }
        GIANT_CHECK(worst < 1e-3);
    }
}

GIANT_TEST("ground recipe commands: a road corner to corner over a wide map is taken: its strip is worked, not the square round it") {
    Fixture f;
    // 72 x 72 tiles at 64 samples: more than a command may go through (4096), of which the road crosses a few hundred.
    GIANT_CHECK(f.run("create_terrain", {{"from", {0, 0}}, {"to", {4607, 2303}}, {"samples", 64}, {"height", 5}}).ok);
    GIANT_CHECK(f.run("create_terrain", {{"from", {0, 2304}}, {"to", {4607, 4607}}, {"samples", 64}, {"height", 5}}).ok);
    const auto road = [](double bend) {
        return Json{{"kind", "path"}, {"surface", "trail"}, {"dip", 0.4}, {"falloff", 6},
                    {"path", {{{"x", 40}, {"z", 40}, {"width", 7}}, {{"x", 2300}, {"z", 2300 + bend}, {"width", 7}}, {{"x", 4560}, {"z", 4560}, {"width", 7}}}}};
    };
    const auto start = std::chrono::steady_clock::now();
    ai::CommandResult r = f.run("set_ground_recipe", {{"steps", {road(0.0)}}});
    if (!r.ok) log_warning("test", r.error);
    GIANT_CHECK(r.ok && r.value["tiles_changed"].get<int>() > 72 && r.value["tiles_changed"].get<int>() < 300);
    GIANT_CHECK(f.at(2300.0, 2300.0) < 4.7);
    r = f.run("set_ground_recipe", {{"steps", {road(60.0)}}});
    log_info("test", "a 6.4 km road laid and bent: " +
                         std::to_string(std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count()) + " s");
    GIANT_CHECK(r.ok && f.at(2300.0, 2360.0) < 4.7 && f.at(2300.0, 2300.0) > 4.99);
}

GIANT_TEST("ground recipe commands: a county of 500 roads and trails; one point moved works on its own road's strip, and is right") {
    // 4 x 4 km, 500 winding roads of ~400 m, a few of them crossing.
    Fixture f;
    const Json ground = {{"from", {0, 0}}, {"to", {4095, 4095}}, {"samples", 16}, {"hills", {{"base", 20}, {"amplitude", 15}, {"size", 300}, {"octaves", 3}, {"seed", 9}}}};
    GIANT_CHECK(f.run("create_terrain", ground).ok);
    Json list = Json::array();
    for (int k = 0; k < 500; ++k) {
        Json path = Json::array();
        const double x = 60.0 + 165.0 * (k % 23), z = 60.0 + 180.0 * (k / 23);
        for (int i = 0; i < 9; ++i) {
            const double along = 50.0 * i, side = 14.0 * std::sin(i * 0.9 + k);
            path.push_back({{"x", std::min(4090.0, k % 2 == 0 ? x + along : x + side)}, {"z", std::min(4090.0, k % 2 == 0 ? z + side : z + along)}, {"width", 5}});
        }
        list.push_back({{"kind", "path"}, {"name", "R" + std::to_string(k)}, {"surface", k % 3 == 0 ? "trail" : "road"}, {"dip", 0.1}, {"falloff", 5}, {"path", path}});
    }
    const auto timed = [&](const char* what, const Json& steps) {
        const auto start = std::chrono::steady_clock::now();
        const ai::CommandResult r = f.run("set_ground_recipe", {{"steps", steps}});
        log_info("test", std::string(what) + ": " +
                             std::to_string(std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count()) + " ms");
        if (!r.ok) log_warning("test", r.error);
        GIANT_CHECK(r.ok);
        return r;
    };
    GIANT_CHECK(timed("500 roads laid at once", list).ok);
    list[210]["path"][4]["x"] = list[210]["path"][4]["x"].get<double>() + 9.0;
    const ai::CommandResult one = timed("one point of one road of 500 moved", list);
    GIANT_CHECK(one.ok && one.value["tiles_changed"].get<int>() >= 1 && one.value["tiles_changed"].get<int>() < 40);
    Fixture fresh;
    GIANT_CHECK(fresh.run("create_terrain", ground).ok && fresh.run("set_ground_recipe", {{"steps", list}}).ok);
    double worst = 0.0;
    for (double z = 0.0; z < 4096.0; z += 16.0) {
        for (double x = 0.0; x < 4096.0; x += 16.0) worst = std::max(worst, std::fabs(f.at(x, z) - fresh.at(x, z)));
    }
    GIANT_CHECK(worst < 1e-3);
    // The same by set_path's way: the other 499 named, not sent; and wrong names refused.
    Json kept = Json::array();
    for (usize k = 0; k < list.size(); ++k) kept.push_back({{"same_as", k}});
    const world::GroundRecipe before = f.state.scene.recipe;
    GIANT_CHECK(timed("nothing changed, all steps named", kept).value["tiles_changed"].get<int>() == 0 && f.state.scene.recipe == before);
    list[77]["path"][3]["z"] = list[77]["path"][3]["z"].get<double>() + 6.0;
    kept[77] = list[77];
    GIANT_CHECK(timed("one point moved, the other steps named", kept).ok);
    Fixture other;
    GIANT_CHECK(other.run("create_terrain", ground).ok && other.run("set_ground_recipe", {{"steps", list}}).ok);
    GIANT_CHECK(other.state.scene.recipe == f.state.scene.recipe);
    GIANT_CHECK(std::fabs(other.at(list[77]["path"][3]["x"], list[77]["path"][3]["z"]) - f.at(list[77]["path"][3]["x"], list[77]["path"][3]["z"])) < 1e-3);
    kept[5] = {{"same_as", 500}};
    GIANT_CHECK(!f.run("set_ground_recipe", {{"steps", kept}}).ok);
    kept[5] = {{"same_as", 5}, {"enabled", false}};
    GIANT_CHECK(!f.run("set_ground_recipe", {{"steps", kept}}).ok);
    // What six systems ask each frame: whether the roads are still those they hold.
    const std::vector<world::SurfacedPath> paths = world::surfaced_paths(f.state.scene.recipe);
    const auto start = std::chrono::steady_clock::now();
    int same = 0;
    for (int i = 0; i < 600; ++i) same += world::same_surfaced_paths(paths, f.state.scene.recipe) ? 1 : 0;
    GIANT_CHECK(same == 600);
    log_info("test", "same_surfaced_paths, six times over 500 roads: " +
                         std::to_string(std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count() / 100.0) + " ms");
    while (list.size() <= world::k_max_recipe_steps) list.push_back(list[0]);
    GIANT_CHECK(!f.run("set_ground_recipe", {{"steps", list}}).ok);
}

GIANT_TEST("ground recipe commands: a thousandth of a metre at a time, the ground comes out as made in one go") {
    // A mound raised under one end of a road, high up: the road's level moves past the mound too, by less a
    // command than was once taken for rounding, and a step stood across the road.
    const auto list = [](double mound) {
        return Json::array({Json{{"kind", "raise"}, {"amount", 1500.0}},
                            Json{{"kind", "raise"}, {"amount", mound}, {"outline", {{10, 20}, {60, 20}, {60, 100}, {10, 100}}}},
                            Json{{"kind", "path"}, {"surface", "road"}, {"falloff", 6}, {"amount", 0.02},
                                 {"path", {{{"x", 20}, {"z", 60}, {"width", 6}}, {{"x", 480}, {"z", 60}, {"width", 6}}}}}});
    };
    const Json ground = {{"from", {0, 0}}, {"to", {511, 127}}, {"samples", 16}, {"height", 0}};
    Fixture f, whole;
    GIANT_CHECK(f.run("create_terrain", ground).ok && whole.run("create_terrain", ground).ok);
    double mound = 5.0;
    for (int i = 0; i < 150; ++i, mound += 0.0012) GIANT_CHECK(f.run("set_ground_recipe", {{"steps", list(mound)}}).ok);
    GIANT_CHECK(f.run("set_ground_recipe", {{"steps", list(mound)}}).ok && whole.run("set_ground_recipe", {{"steps", list(mound)}}).ok);
    double worst = 0.0;
    for (double x = 0.0; x < 512.0; x += 4.0) worst = std::max(worst, std::fabs(f.at(x, 60.0) - whole.at(x, 60.0)));
    GIANT_CHECK(worst < 0.02); // (a float's rounding, 150 times; it was 0.18)
}

GIANT_TEST("ground recipe commands: roads kept worked out are not taken for a map that is gone") {
    Fixture f;
    GIANT_CHECK(f.run("create_terrain", {{"from", {0, 0}}, {"to", {255, 127}}, {"samples", 16}, {"height", 0}}).ok);
    const std::string map = f.map("gone_map", 65535, 65535, 65535, 65535);
    Json list = Json::array({Json{{"kind", "import"}, {"file", map}, {"from", {0, 0}}, {"to", {255, 127}}, {"low", 0}, {"high", 20}},
                             Json{{"kind", "path"}, {"surface", "road"}, {"falloff", 4},
                                  {"path", {{{"x", 20}, {"z", 60}, {"width", 6}}, {{"x", 230}, {"z", 60}, {"width", 6}}}}}});
    GIANT_CHECK(f.run("set_ground_recipe", {{"steps", list}}).ok);
    const std::string scene = (std::filesystem::temp_directory_path() / "giant_gone_map.scene.json").string();
    GIANT_CHECK(f.run("save_scene", {{"path", scene}}).ok);
    std::filesystem::remove(map);
    GIANT_CHECK(f.run("load_scene", {{"path", scene}}).ok);
    list[0]["enabled"] = false;
    GIANT_CHECK(f.run("set_ground_recipe", {{"steps", list}}).ok);
    // (What the map's ground was cannot be known: nothing moves, the road least of all by itself.)
    GIANT_CHECK(std::fabs(f.at(120.0, 60.0) - f.at(120.0, 100.0)) < 0.2);
    std::filesystem::remove(scene);
}
