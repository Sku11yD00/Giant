// Roads and trails in the editor: the path pen, and the trails' paint drawn
// over the terrain's own (TerrainPaintSync::tile_paint).
#include "../src/editor_commands.h"
#include "../src/mesh_library.h"
#include "../src/path_draw_tool.h"
#include "../src/scene_render.h"
#include "../src/terrain_meshes.h"
#include "../src/world_streaming.h"

#include "giant_test.h"

#include "giant/world/roads.h"

#include <algorithm>

using namespace giant;
using namespace giant::editor;
using ai::Json;
using world::CellCoord;

namespace {

struct Fixture {
    ai::CommandRegistry commands;
    MeshLibrary meshes{nullptr};
    TerrainMeshes terrain{nullptr};
    WorldStreaming world;
    EditorState state;
    Fixture() {
        state.meshes = &meshes;
        state.terrain_meshes = &terrain;
        state.world = &world;
        register_scene_commands(commands, state);
        register_terrain_commands(commands, state);
    }
    ai::CommandResult run(const char* name, const Json& args = Json::object()) { return commands.execute(name, args, {}); }
};

} // namespace

GIANT_TEST("path pen: points laid, finished into the ground recipe as one undo step, trail dug and refused when short") {
    Fixture f;
    GIANT_CHECK(f.run("create_terrain", {{"from", {0, 0}}, {"to", {127, 127}}, {"samples", 64}, {"height", 5}}).ok);
    PathDrawSettings& pen = f.state.path_draw;
    pen.enabled = true;
    pen.surface = world::PathSurface::trail;
    pen.width = 3.0f;
    pen.layer = 1;
    pen.points = {{8.0, 32.0}};
    GIANT_CHECK(!finish_path_draw(f.state, f.commands) && !pen.error.empty() && pen.points.size() == 1);
    pen.points.push_back({56.0, 32.0});
    pen.points.push_back({120.0, 40.0});
    GIANT_CHECK(finish_path_draw(f.state, f.commands) && pen.points.empty() && pen.error.empty());
    const world::GroundRecipe& recipe = f.state.scene.recipe;
    GIANT_CHECK(recipe.steps.size() == 1 && recipe.steps[0].kind == world::RecipeStepKind::path);
    GIANT_CHECK(recipe.steps[0].surface == world::PathSurface::trail && recipe.steps[0].layer == 1);
    GIANT_CHECK(recipe.steps[0].path.size() == 3 && recipe.steps[0].path[0].width == 3.0f);
    // Worn into the ground: its middle under the plain ground beside it.
    const double middle = f.state.scene.terrain.height_at(40.0, 32.0).value();
    const double beside = f.state.scene.terrain.height_at(40.0, 60.0).value();
    GIANT_CHECK(middle < beside - 0.05);
    GIANT_CHECK(f.run("undo").ok && f.state.scene.recipe.steps.empty());
    // A full recipe refuses it.
    world::GroundRecipe full;
    full.steps.resize(world::k_max_recipe_steps);
    pen.points = {{0.0, 0.0}, {10.0, 0.0}};
    GIANT_CHECK(!drawn_path_steps(full, pen).error.empty());
}

GIANT_TEST("trail paint: drawn over the terrain's own paint, raising the path's layer only, the stored paint untouched") {
    world::Terrain t;
    t.set_samples(16);
    t.set({0, 0}, world::Terrain::Heights(16 * 16, 0.0f));
    t.set({1, 0}, world::Terrain::Heights(16 * 16, 0.0f));
    world::GroundRecipe recipe;
    world::RecipeStep s;
    s.kind = world::RecipeStepKind::path;
    s.surface = world::PathSurface::trail;
    s.layer = 3;
    s.edge = 1.0f;
    s.path = {{0.0, 32.0, 6.0f}, {128.0, 32.0, 6.0f}};
    recipe.steps = {s};
    const std::vector<world::SurfacedPath> paths = world::surfaced_paths(recipe);
    const world::PathTiles tiles = world::path_tiles(paths, t.tile_size());
    GIANT_CHECK(tiles.contains({0, 0}));
    const std::vector<world::PathRun>& in_tile = tiles.at({0, 0}).runs;
    // No paint of its own: the path's alone, layer 3 on the path, nothing off it.
    world::Terrain::Paint p = TerrainPaintSync::tile_paint(t.paint({0, 0}), 16, 0.0, 0.0, t.spacing(), paths, in_tile);
    const auto weight = [&](const world::Terrain::Paint& paint, u32 i, u32 j, u32 layer) {
        return paint[(usize{j} * 16 + i) * world::k_paint_channels + layer - 1];
    };
    GIANT_CHECK(p.size() == 16 * 16 * world::k_paint_channels);
    GIANT_CHECK(weight(p, 4, 8, 3) == 255 && weight(p, 4, 0, 3) == 0 && weight(p, 4, 8, 1) == 0);
    // Hand paint kept: another layer stays, the same layer takes the larger.
    world::Terrain::Paint own(16 * 16 * world::k_paint_channels, 0);
    own[(8 * 16 + 4) * world::k_paint_channels + 0] = 200; // layer 1 on the path
    own[(0 * 16 + 4) * world::k_paint_channels + 2] = 90;  // layer 3 off it
    own[(8 * 16 + 4) * world::k_paint_channels + 5] = 250; // layer 6 on it: lowered under the trail
    t.set_paint({0, 0}, own);
    p = TerrainPaintSync::tile_paint(t.paint({0, 0}), 16, 0.0, 0.0, t.spacing(), paths, in_tile);
    GIANT_CHECK(weight(p, 4, 8, 1) == 200 && weight(p, 4, 8, 3) == 255 && weight(p, 4, 0, 3) == 90);
    GIANT_CHECK(weight(p, 4, 8, 6) == 0);
    GIANT_CHECK(*t.paint({0, 0}) == own);
    // No segments: the terrain's alone; neither: none.
    GIANT_CHECK(TerrainPaintSync::tile_paint(t.paint({0, 0}), 16, 0.0, 0.0, t.spacing(), paths, {}) == own);
    GIANT_CHECK(TerrainPaintSync::tile_paint(t.paint({1, 0}), 16, 64.0, 0.0, t.spacing(), paths, {}).empty());
}
