// Roads and trails in the editor: the path pen, and the trails' paint drawn
// over the terrain's own (TerrainPaintSync::tile_paint).
#include "../src/editor_commands.h"
#include "../src/mesh_library.h"
#include "../src/path_draw_tool.h"
#include "../src/road_meshes.h"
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

GIANT_TEST("road mesh: a strip lies face up with walls facing out, uvs in metres over the tiling") {
    RoadStrip s;
    s.across = 3;
    for (u32 r = 0; r < 4; ++r) {
        const float z = static_cast<float>(r) * 2.0f; // running along +z
        for (const float x : {-3.0f, 0.0f, 3.0f}) s.points.push_back({x, 1.0f, z});
        s.along.push_back(z);
        s.half.push_back(3.0f);
        s.side.push_back({1.0f, 0.0f, 0.0f}); // (from the first point across to the last)
    }
    const geometry::TriangleMesh flat = road_mesh({s}, 2.0f, 0.0f);
    GIANT_CHECK(flat.indices.size() == 3 * 2 * 3 * 2);
    for (usize k = 0; k < flat.indices.size(); k += 3) {
        const Vec3 a = flat.vertices[flat.indices[k]].position, b = flat.vertices[flat.indices[k + 1]].position,
                   c = flat.vertices[flat.indices[k + 2]].position;
        GIANT_CHECK(cross(b - a, c - a).y > 0.0f); // wound face up
    }
    for (const geometry::Vertex& v : flat.vertices) GIANT_CHECK(v.normal.y > 0.999f);
    GIANT_CHECK(std::abs(flat.vertices[11].uv.v - 3.0f) < 1e-6f); // 6 m along over 2 m tiling
    GIANT_CHECK(std::abs(std::abs(flat.vertices[0].uv.u) - 1.5f) < 1e-6f);
    // The same strip running the other way still faces up.
    RoadStrip back = s;
    std::reverse(back.along.begin(), back.along.end());
    for (u32 r = 0; r < 4; ++r) {
        for (u32 c = 0; c < 3; ++c) back.points[r * 3 + c] = s.points[(3 - r) * 3 + c];
    }
    const geometry::TriangleMesh rev = road_mesh({back}, 2.0f, 0.0f);
    for (const geometry::Vertex& v : rev.vertices) GIANT_CHECK(v.normal.y > 0.999f);
    // Walls: down from each side, facing away from the middle.
    const geometry::TriangleMesh walled = road_mesh({s}, 2.0f, 0.5f);
    GIANT_CHECK(walled.indices.size() == flat.indices.size() + 2 * 3 * 2 * 3);
    float lowest = 1.0f;
    for (usize k = flat.indices.size(); k < walled.indices.size(); k += 3) {
        const Vec3 a = walled.vertices[walled.indices[k]].position, b = walled.vertices[walled.indices[k + 1]].position,
                   c = walled.vertices[walled.indices[k + 2]].position;
        const Vec3 n = cross(b - a, c - a);
        GIANT_CHECK(std::abs(n.y) < 1e-4f && n.x * a.x > 0.0f); // facing out
        lowest = std::min({lowest, a.y, b.y, c.y});
    }
    GIANT_CHECK(std::abs(lowest - 0.5f) < 1e-6f);
}

GIANT_TEST("road meshes: a road's tiles made, moved, recoloured without a rebuild, following the ground, gone") {
    Fixture f;
    GIANT_CHECK(f.run("create_terrain", {{"from", {0, 0}}, {"to", {127, 127}}, {"samples", 64}, {"height", 5}}).ok);
    world::GroundRecipe recipe;
    world::RecipeStep road;
    road.kind = world::RecipeStepKind::path;
    road.surface = world::PathSurface::road;
    road.path = {{10.0, 20.0, 7.0f}, {60.0, 20.0, 7.0f}, {110.0, 30.0, 7.0f}};
    recipe.steps.push_back(road);
    RoadMeshes roads(nullptr);
    const world::Terrain& terrain = f.state.scene.terrain;
    roads.finish(terrain, recipe);
    RoadMeshStats s = roads.stats();
    GIANT_CHECK(s.tiles == 2 && s.meshes == 2 && s.waiting == 0 && s.triangles > 100);
    std::vector<CellCoord> changed = roads.take_changed();
    GIANT_CHECK(changed.size() == 2);
    std::vector<RoadMeshes::Piece> pieces;
    roads.pieces({0, 0}, pieces);
    GIANT_CHECK(pieces.size() == 1 && pieces[0].look->roughness == road.road_roughness);
    // Recoloured: no mesh made again, the tiles told.
    const u64 built = s.built;
    recipe.steps[0].road_color = {0.3f, 0.3f, 0.3f};
    roads.finish(terrain, recipe);
    GIANT_CHECK(roads.stats().built == built && roads.take_changed().size() == 2);
    pieces.clear();
    roads.pieces({1, 0}, pieces);
    GIANT_CHECK(pieces.size() == 1 && pieces[0].look->color.x == 0.3f);
    // The far end moved: the tiles it lies over made again.
    recipe.steps[0].path[2].z = 40.0;
    roads.finish(terrain, recipe);
    const u64 moved = roads.stats().built;
    GIANT_CHECK(moved > built && moved <= built + 2);
    // The ground under it changed (a stomp, sculpting): made again, as is its neighbour.
    world::TerrainChanges dented;
    dented.tiles = {{0, 0}};
    roads.update(terrain, recipe, dented);
    roads.finish(terrain, recipe);
    GIANT_CHECK(roads.stats().built == moved + 2);
    // Turned into a trail: no road left.
    recipe.steps[0].surface = world::PathSurface::trail;
    roads.finish(terrain, recipe);
    s = roads.stats();
    GIANT_CHECK(s.tiles == 0 && s.meshes == 0);
    pieces.clear();
    roads.pieces({0, 0}, pieces);
    GIANT_CHECK(pieces.empty());
}
