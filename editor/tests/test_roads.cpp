// Roads and trails in the editor: the path pen, and the trails' paint drawn
// over the terrain's own (TerrainPaintSync::tile_paint).
#include "../src/editor_commands.h"
#include "../src/mesh_library.h"
#include "../src/path_draw_tool.h"
#include "../src/road_meshes.h"
#include "../src/road_bake.h"
#include "../src/road_edit.h"
#include "../src/road_props.h"
#include "../src/road_scars.h"
#include "../src/road_wear.h"
#include "../src/scene_render.h"
#include "../src/terrain_meshes.h"
#include "../src/texture_library.h"
#include "../src/ui/cards.h"
#include "../src/ui/road_cards.h"
#include "../src/world_streaming.h"

#include "giant_test.h"

#include "giant/core/png.h"
#include "giant/world/roads.h"

#include <imgui.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <thread>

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
    // Banked out under the ground: a gentle bank is lit as the road's edge is, a steep one by its slope.
    for (const float fall : {0.15f, 2.0f}) {
        RoadStrip banked = s;
        for (u32 r = 0; r < 4; ++r) {
            const float z = static_cast<float>(r) * 2.0f;
            banked.feet.push_back({-3.8f, 1.0f - fall, z});
            banked.feet.push_back({3.8f, 1.0f - fall, z});
        }
        const geometry::TriangleMesh m = road_mesh({banked}, 2.0f, 0.5f);
        GIANT_CHECK(m.indices.size() == walled.indices.size());
        for (usize k = flat.indices.size(); k < m.indices.size(); k += 3) {
            const geometry::Vertex &a = m.vertices[m.indices[k]], &b = m.vertices[m.indices[k + 1]], &c = m.vertices[m.indices[k + 2]];
            const Vec3 n = cross(b.position - a.position, c.position - a.position);
            GIANT_CHECK(n.x * a.position.x > 0.0f && n.y > 0.0f); // out and up
            GIANT_CHECK(fall < 1.0f ? a.normal.y > 0.999f : dot(a.normal, n) > 0.999f * length(n));
        }
    }
}

GIANT_TEST("road mesh: its width and where it lies on another road at every vertex the clusters keep") {
    RoadStrip s;
    s.across = 3;
    for (u32 r = 0; r < 4; ++r) {
        const float z = static_cast<float>(r) * 2.0f, half = 2.0f + static_cast<float>(r); // widening
        for (const float t : {-1.0f, 0.0f, 1.0f}) s.points.push_back({t * half, 1.0f, z});
        for (const u32 c : {0u, 1u, 2u}) s.under.push_back(r == 3 && c == 2 ? 1 : 0); // its last row's right edge on another
        s.along.push_back(z);
        s.half.push_back(half);
        s.side.push_back({1.0f, 0.0f, 0.0f});
    }
    const geometry::ClusterMesh mesh = geometry::build_clusters(road_mesh({s}, 2.0f, 0.5f));
    const std::vector<u32> words = road_words({s}, mesh.vertices);
    GIANT_CHECK(words.size() == mesh.vertices.size() && !words.empty());
    for (usize k = 0; k < words.size(); ++k) {
        const u32 row = static_cast<u32>(std::lround(mesh.vertices[k].position.z / 2.0f));
        GIANT_CHECK(words[k] == geometry::pack_laid(2.0f + static_cast<float>(row), 0.0f, row == 3 ? 1.0f : 0.0f)); // (walls' lower points too)
        GIANT_CHECK(geometry::unpack_grow(words[k]) == Vec3{} && (words[k] & geometry::k_relief_vertex) == 0);
    }
    GIANT_CHECK(geometry::pack_laid(3.5f, false) == 350u << 11 && geometry::pack_laid(0.0f, true) == 0);
    GIANT_CHECK(geometry::pack_laid(3.5f, 0.99f, 0.5f) == (350u << 11 | 14u << 3 | 8u << 7)); // (only on a road is it whole)
    GIANT_CHECK(geometry::unpack_grow(geometry::pack_laid(1000.0f, true)) == Vec3{}); // (none of it in the length a thing grows by)
}

GIANT_TEST("road meshes: a road's puddles, snow tracks and tiling reach what is drawn, a change of them alone remaking no mesh") {
    rhi::DeviceDesc desc;
    desc.backend = rhi::Backend::null;
    auto device = rhi::create_device(desc);
    auto renderer = render::Renderer::create(*device);
    GIANT_CHECK(renderer != nullptr);
    if (renderer == nullptr) return;
    MeshLibrary meshes(renderer.get());
    Fixture f;
    GIANT_CHECK(f.run("create_terrain", {{"from", {0, 0}}, {"to", {63, 63}}, {"samples", 64}, {"height", 5}}).ok);
    world::Scene& scene = f.state.scene;
    world::RecipeStep road;
    road.kind = world::RecipeStepKind::path;
    road.surface = world::PathSurface::road;
    road.path = {{4.0, 20.0, 6.0f}, {60.0, 20.0, 6.0f}};
    road.road_tiling = 3.0f;
    road.road_puddles = 0.5f;
    road.road_snow_tracks = 0.25f;
    scene.recipe.steps.push_back(road);
    road.path = {{4.0, 40.0, 6.0f}, {60.0, 40.0, 6.0f}};
    road.road_puddles = 2.0f;
    road.road_dry_roughness = 0.6f;
    scene.recipe.steps.push_back(road);
    TerrainMeshes terrain(renderer.get());
    RoadMeshes roads(renderer.get());
    SceneFrame frame;
    frame.roads = &roads;
    rhi::TextureDesc target_desc;
    target_desc.width = 64;
    target_desc.height = 64;
    target_desc.format = rhi::Format::rgba8_srgb;
    target_desc.usage = rhi::TextureUsage::render_target;
    const rhi::TextureHandle target = device->create_texture(target_desc);
    // The puddles of the roads drawn, in order, and what their roughness images are shifted by.
    // (A few frames drawn: a mesh is swapped in once it is loaded.)
    std::vector<float> shifts;
    const auto drawn = [&] {
        for (int i = 0; i < 6; ++i) {
            terrain.finish(scene.terrain);
            roads.finish(scene.terrain, scene.recipe);
            scene_frame(scene, *renderer, meshes, frame, &terrain);
            render::FrameInput input;
            input.view.position = {32.0, 12.0, 60.0};
            input.instances = frame.instances;
            input.cells = frame.cells;
            input.materials = frame.materials;
            rhi::CommandList* cmd = device->begin_frame(nullptr);
            if (cmd != nullptr) {
                renderer->render(*cmd, target, input);
                device->end_frame();
            }
        }
        std::vector<float> puddles;
        shifts.clear();
        for (const render::Instance& i : frame.instances) {
            if (i.mesh == render::k_no_mesh || !i.laid) continue;
            const render::Material& m = frame.materials[i.material];
            GIANT_CHECK(m.road_repeat == 3.0f && m.road_tracks == 0.25f);
            shifts.push_back(m.road_dry_shift);
            puddles.push_back(m.road_puddles);
        }
        std::sort(puddles.begin(), puddles.end());
        std::sort(shifts.begin(), shifts.end());
        return puddles;
    };
    GIANT_CHECK(drawn() == (std::vector<float>{0.5f, 2.0f}));
    const u64 built = roads.stats().built;
    scene.recipe.steps[0].road_puddles = 0.0f;
    GIANT_CHECK(drawn() == (std::vector<float>{0.0f, 2.0f}) && roads.stats().built == built);
    // No roughness image: nothing to shift, whatever is asked.
    GIANT_CHECK(shifts == (std::vector<float>{0.0f, 0.0f}));
    // With one that reads as wet (0.3), once it is read (the tiles' own instances are not made again
    // for it: the materials follow the textures): the first road's (automatic) is brought to
    // a dry road's, the second's to the 0.6 it names; no mesh made again for any of it.
    std::error_code ec;
    const std::filesystem::path dir = std::filesystem::temp_directory_path() / "giant_road_dry_shine";
    std::filesystem::remove_all(dir, ec);
    std::filesystem::create_directories(dir);
    {
        std::vector<u8> rgba(16 * 16 * 4, 77);
        const std::string png = encode_png_rgba(16, 16, rgba);
        std::ofstream(dir / "rough.png", std::ios::binary).write(png.data(), static_cast<std::streamsize>(png.size()));
    }
    TextureLibrary textures(nullptr, {});
    frame.textures = &textures;
    for (world::RecipeStep& s : scene.recipe.steps) s.road_maps.roughness = (dir / "rough.png").generic_string();
    scene.recipe.steps[0].road_dry_roughness = -1.0f;
    drawn();
    textures.finish();
    drawn();
    const float mean = 77.0f / 255.0f;
    const auto near_shifts = [&](float a, float b) {
        return shifts.size() == 2 && std::abs(shifts[0] - std::min(a, b)) < 0.02f && std::abs(shifts[1] - std::max(a, b)) < 0.02f;
    };
    GIANT_CHECK(near_shifts(world::k_road_dry_roughness - mean, 0.6f - mean));
    scene.recipe.steps[1].road_dry_roughness = 0.0f; // as the image has it
    drawn();
    GIANT_CHECK(near_shifts(world::k_road_dry_roughness - mean, 0.0f));
    scene.recipe.steps[0].road_dry_roughness = 0.1f; // and down, for a road meant to shine
    drawn();
    GIANT_CHECK(near_shifts(0.1f - mean, 0.0f) && roads.stats().built == built);
    frame.textures = nullptr;
    std::filesystem::remove_all(dir, ec);
}

GIANT_TEST("road mesh: where its edge comes to lie on another road its rows stay whole at every level of detail") {
    // A long straight flat road, all of which a coarser level would flatten to a few triangles; rows 40 to 44 on another.
    RoadStrip s;
    s.across = 5;
    for (u32 r = 0; r < 80; ++r) {
        for (const float t : {-1.0f, -0.5f, 0.0f, 0.5f, 1.0f}) s.points.push_back({t * 4.0f, 0.0f, static_cast<float>(r)});
        for (u32 c = 0; c < 5; ++c) s.under.push_back(r >= 40 && r <= 44 && c == 4 ? 1 : 0);
        s.along.push_back(static_cast<float>(r));
        s.half.push_back(4.0f);
        s.side.push_back({1.0f, 0.0f, 0.0f});
    }
    std::vector<u8> locked;
    const geometry::TriangleMesh mesh = road_mesh({s}, 4.0f, 0.0f, &locked);
    GIANT_CHECK(locked.size() == mesh.vertices.size());
    std::array<u32, 80> held{};
    for (usize k = 0; k < locked.size(); ++k) held[static_cast<usize>(std::lround(mesh.vertices[k].position.z))] += locked[k] != 0 ? 1u : 0u;
    for (const usize row : {usize{39}, usize{40}, usize{44}, usize{45}}) GIANT_CHECK(held[row] == 5);
    GIANT_CHECK(held[30] == 0 && held[42] == 2 && held[60] == 0); // (a dipped edge keeps itself and the point next in)
}

GIANT_TEST("road meshes: a picture of a road reaches what is drawn as it lies in it, once it is read; a tile, or one told to be, does not") {
    rhi::DeviceDesc desc;
    desc.backend = rhi::Backend::null;
    auto device = rhi::create_device(desc);
    auto renderer = render::Renderer::create(*device);
    GIANT_CHECK(renderer != nullptr);
    if (renderer == nullptr) return;
    MeshLibrary meshes(renderer.get());
    Fixture f;
    GIANT_CHECK(f.run("create_terrain", {{"from", {0, 0}}, {"to", {63, 63}}, {"samples", 64}, {"height", 5}}).ok);
    world::Scene& scene = f.state.scene;
    world::RecipeStep road;
    road.kind = world::RecipeStepKind::path;
    road.surface = world::PathSurface::road;
    road.path = {{4.0, 20.0, 6.0f}, {60.0, 20.0, 10.0f}};
    std::error_code ec;
    const std::filesystem::path dir = std::filesystem::temp_directory_path() / "giant_road_picture";
    std::filesystem::remove_all(dir, ec);
    std::filesystem::create_directories(dir);
    // Half a road running left to right, twice as wide as high: grey tarmac from its top, a white line at 0.6, a
    // brown verge that fades out from 0.8 down.
    {
        std::vector<u8> rgba(256 * 128 * 4);
        for (usize y = 0; y < 128; ++y) {
            for (usize x = 0; x < 256; ++x) {
                u8* p = &rgba[(y * 256 + x) * 4];
                const bool line = y >= 76 && y < 80, verge = y >= 84;
                p[0] = line ? 240 : verge ? 120 : 90;
                p[1] = line ? 240 : 90;
                p[2] = line ? 240 : verge ? 50 : 90;
                p[3] = y < 102 ? 255 : 0;
            }
        }
        const std::string png = encode_png_rgba(256, 128, rgba);
        std::ofstream(dir / "half.png", std::ios::binary).write(png.data(), static_cast<std::streamsize>(png.size()));
    }
    road.road_maps.base_color = (dir / "half.png").generic_string();
    scene.recipe.steps.push_back(road);
    TerrainMeshes terrain(renderer.get());
    RoadMeshes roads(renderer.get());
    TextureLibrary textures(renderer.get(), {});
    SceneFrame frame;
    frame.roads = &roads;
    frame.textures = &textures;
    rhi::TextureDesc target_desc;
    target_desc.width = 64;
    target_desc.height = 64;
    target_desc.format = rhi::Format::rgba8_srgb;
    target_desc.usage = rhi::TextureUsage::render_target;
    const rhi::TextureHandle target = device->create_texture(target_desc);
    const auto drawn = [&] {
        for (int i = 0; i < 6; ++i) {
            terrain.finish(scene.terrain);
            roads.finish(scene.terrain, scene.recipe);
            textures.finish();
            scene_frame(scene, *renderer, meshes, frame, &terrain);
            render::FrameInput input;
            input.view.position = {32.0, 12.0, 60.0};
            input.instances = frame.instances;
            input.cells = frame.cells;
            input.materials = frame.materials;
            if (rhi::CommandList* cmd = device->begin_frame(nullptr); cmd != nullptr) {
                renderer->render(*cmd, target, input);
                device->end_frame();
            }
        }
        render::Material::RoadImage is;
        int laid = 0;
        for (const render::Instance& i : frame.instances) {
            if (i.mesh == render::k_no_mesh || !i.laid) continue;
            is = frame.materials[i.material].road_image;
            ++laid;
        }
        GIANT_CHECK(laid == 1);
        return is;
    };
    render::Material::RoadImage is = drawn();
    const u64 built = roads.stats().built;
    GIANT_CHECK(is.strip && is.half && is.turned && is.from == 0.0f && std::abs(is.to - 0.797f) < 0.02f);
    GIANT_CHECK(is.plain_from == 0.0f && is.plain_to > 0.5f && is.plain_to < 0.594f); // (the tarmac, short of the line)
    // Unstretched: 4 m (half its mean width) over 0.797 of the image's height, and its width is twice that.
    GIANT_CHECK(std::abs(is.length - 4.0f / is.to * 2.0f) < 0.01f);
    // A slab off it wears no picture: its bare tarmac's colour, 90 of 255 (sRGB), times the road's own.
    const RoadPicture picture = road_picture(textures.entry(textures.request(road.road_maps)[0])->summary, nullptr, road_image_look(road));
    GIANT_CHECK(picture.fit.half && std::abs(picture.color.x - 0.1022f) < 0.012f && std::abs(picture.color.z - 0.1022f) < 0.012f);
    // Its settings, each alone; no mesh made again for any.
    world::RecipeStep& s = scene.recipe.steps[0];
    s.road_image_length = 3.0f;
    GIANT_CHECK(drawn().length == 3.0f);
    s.road_clear_crossings = false;
    is = drawn();
    GIANT_CHECK(is.strip && is.plain_from == is.plain_to);
    s.road_image = world::RoadImageKind::whole;
    GIANT_CHECK(drawn().strip && !drawn().half);
    s.road_image = world::RoadImageKind::tile;
    GIANT_CHECK(drawn() == render::Material::RoadImage{} && roads.stats().built == built);
    frame.textures = nullptr;
    device->destroy(target);
    std::filesystem::remove_all(dir, ec);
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
    // What lies on it: within half its 7 m (its line bends a little between its points), all along and
    // over the tiles' edge; past its end and beside it not.
    for (double x = 60.0; x <= 68.0; x += 0.25) GIANT_CHECK(roads.covers(x, 20.5));
    GIANT_CHECK(roads.covers(30.0, 20.0) && roads.covers(30.0, 22.0) && roads.covers(110.0, 30.0));
    GIANT_CHECK(!roads.covers(30.0, 25.0) && !roads.covers(3.0, 20.0) && !roads.covers(30.0, -500.0));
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
    GIANT_CHECK(s.tiles == 0 && s.meshes == 0 && !roads.covers(30.0, 20.0));
    pieces.clear();
    roads.pieces({0, 0}, pieces);
    GIANT_CHECK(pieces.empty());
}

GIANT_TEST("road mesh: a repeated row turns no wall inward; a strip's first and last rows are locked") {
    RoadStrip s;
    s.across = 3;
    for (const float z : {0.0f, 0.0f, 2.0f, 4.0f}) {
        for (const float x : {-3.0f, 0.0f, 3.0f}) s.points.push_back({x, 1.0f, z});
        s.along.push_back(z);
        s.half.push_back(3.0f);
        s.side.push_back({1.0f, 0.0f, 0.0f});
    }
    std::vector<u8> locked;
    const geometry::TriangleMesh m = road_mesh({s}, 2.0f, 0.5f, &locked);
    GIANT_CHECK(locked.size() == m.vertices.size());
    for (usize k = 0; k < m.indices.size(); k += 3) {
        const Vec3 a = m.vertices[m.indices[k]].position, b = m.vertices[m.indices[k + 1]].position,
                   c = m.vertices[m.indices[k + 2]].position;
        const Vec3 n = cross(b - a, c - a);
        if (std::abs(n.y) > 1e-6f) continue;          // (the top)
        GIANT_CHECK(n.x * a.x >= 0.0f);               // a wall: facing out, or no area at all
    }
    for (usize k = 0; k < m.vertices.size(); ++k) {
        const float z = m.vertices[k].position.z;
        if (z == 4.0f) GIANT_CHECK(locked[k] == geometry::k_vertex_locked); // (the last row)
        if (z == 2.0f) GIANT_CHECK(locked[k] == 0);
    }
    GIANT_CHECK(std::count(locked.begin(), locked.end(), geometry::k_vertex_locked) == 2 * (3 + 2 * 2));
}

GIANT_TEST("road mesh: rows a centimetre apart (cuts), at an end or between two, are lit by the slope they lie on") {
    RoadStrip s;
    s.across = 3;
    for (const float z : {0.0f, 0.01f, 5.0f, 5.01f, 5.02f, 10.0f, 10.01f}) {
        for (const float x : {-3.0f, 0.0f, 3.0f}) s.points.push_back({x, z * 0.5f, z});
        s.along.push_back(z);
        s.half.push_back(3.0f);
        s.side.push_back({1.0f, 0.0f, 0.0f});
        s.under.insert(s.under.end(), {0, 0, z == 5.0f ? u8{1} : u8{0}});
    }
    const Vec3 slope = normalize_or_zero(Vec3{0.0f, 1.0f, -0.5f});
    const geometry::TriangleMesh m = road_mesh({s}, 2.0f, 0.0f);
    for (const geometry::Vertex& v : m.vertices) GIANT_CHECK(dot(v.normal, slope) > 0.9999f);
    // And the whole chain counts as on the other road, as the row in it that is.
    std::vector<geometry::Vertex> points(s.points.size());
    for (usize k = 0; k < points.size(); ++k) points[k].position = s.points[k];
    const std::vector<u32> words = road_words({s}, points);
    GIANT_CHECK(words[6] == geometry::pack_laid(3.0f, 0.0f, 1.0f) && words[9] == words[6] && words[12] == words[6]);
    GIANT_CHECK(words[3] != words[6] && words[15] != words[6]);
}

GIANT_TEST("road meshes: nearest tiles first, a few a frame; none where there is no ground or it is not wanted; one road changed leaves the others") {
    Fixture f;
    GIANT_CHECK(f.run("create_terrain", {{"from", {0, 0}}, {"to", {255, 63}}, {"samples", 64}, {"height", 5}}).ok);
    const world::Terrain& terrain = f.state.scene.terrain;
    world::GroundRecipe recipe;
    world::RecipeStep road;
    road.kind = world::RecipeStepKind::path;
    road.surface = world::PathSurface::road;
    road.path = {{4.0, 20.0, 6.0f}, {300.0, 20.0, 6.0f}}; // over 4 tiles with ground and one without
    recipe.steps.push_back(road);
    world::RecipeStep other = road;
    other.path = {{4.0, 50.0, 6.0f}, {60.0, 50.0, 6.0f}};
    recipe.steps.push_back(other);
    RoadMeshes roads(nullptr);
    roads.starts_per_frame = 1;
    roads.wanted = [](CellCoord c) { return c.x != 2; };
    // One a frame, nearest the camera first: the first frame starts the one under it and no other. (No more
    // are wanted after that frame, so the first mesh made is the one it started: which of two workers
    // finishes first is the machine's choice, and is not asked.)
    std::vector<RoadMeshes::Piece> pieces;
    roads.update(terrain, recipe, {}, DVec3{250.0, 0.0, 20.0});
    roads.wanted = [](CellCoord) { return false; };
    for (int frame = 0; frame < 20000 && roads.stats().meshes == 0; ++frame) {
        roads.update(terrain, recipe, {}, DVec3{250.0, 0.0, 20.0});
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    for (int frame = 0; frame < 20; ++frame) roads.update(terrain, recipe, {}, DVec3{250.0, 0.0, 20.0}); // (nothing else was begun)
    roads.pieces({3, 0}, pieces);
    GIANT_CHECK(pieces.size() == 1 && roads.stats().meshes == 1);
    roads.wanted = [](CellCoord c) { return c.x != 2; };
    pieces.clear();
    roads.finish(terrain, recipe);
    roads.pieces({3, 0}, pieces);
    GIANT_CHECK(pieces.size() == 1);
    pieces.clear();
    roads.pieces({2, 0}, pieces);
    GIANT_CHECK(pieces.empty()); // (not wanted: waits)
    pieces.clear();
    roads.pieces({4, 0}, pieces);
    GIANT_CHECK(pieces.empty()); // (no ground)
    pieces.clear();
    roads.pieces({0, 0}, pieces);
    GIANT_CHECK(pieces.size() == 2);
    RoadMeshStats s = roads.stats();
    GIANT_CHECK(s.tiles == 5 && s.meshes == 4 && s.waiting == 1); // (two roads on the first tile)
    // Wanted now: made.
    roads.wanted = nullptr;
    roads.finish(terrain, recipe);
    GIANT_CHECK(roads.stats().meshes == 5);
    // The second road moved: only its tile made again; the first road's other tiles kept.
    const u64 built = roads.stats().built;
    recipe.steps[1].path[1].z = 55.0;
    roads.finish(terrain, recipe);
    GIANT_CHECK(roads.stats().built == built + 1);
    // A tile whose rows read no changed ground is not made again (the change is past its box).
    world::TerrainChanges far_off;
    far_off.tiles = {{2, 1}}; // (no road reads z over 64 at x 128 to 192? its box ends at z 23)
    roads.update(terrain, recipe, far_off);
    roads.finish(terrain, recipe);
    GIANT_CHECK(roads.stats().built == built + 1);
}

GIANT_TEST("road meshes: a sample just past a tile moved remakes the tile whose last row reads it") {
    Fixture f;
    GIANT_CHECK(f.run("create_terrain", {{"from", {0, 0}}, {"to", {127, 63}}, {"samples", 64}, {"height", 5}}).ok);
    world::GroundRecipe recipe;
    world::RecipeStep road;
    road.kind = world::RecipeStepKind::path;
    road.surface = world::PathSurface::road;
    road.path = {{10.0, 20.0, 6.0f}, {40.0, 20.0, 6.0f}, {64.3, 20.0, 6.0f}, {90.0, 20.0, 6.0f}, {120.0, 20.0, 6.0f}};
    recipe.steps.push_back(road);
    RoadMeshes roads(nullptr);
    roads.finish(f.state.scene.terrain, recipe);
    const u64 built = roads.stats().built;
    recipe.steps[0].path[4].z = 45.0;
    roads.finish(f.state.scene.terrain, recipe);
    GIANT_CHECK(roads.stats().built == built + 2);
}

GIANT_TEST("road meshes: a road clears the ground anywhere under it, in a footprint and on a crater's wall and rim; tiles agree on the row they share") {
    Fixture f;
    GIANT_CHECK(f.run("create_terrain", {{"from", {0, 0}}, {"to", {127, 63}}, {"samples", 64},
                                         {"hills", {{"base", 10}, {"amplitude", 6}, {"size", 60}, {"octaves", 3}, {"seed", 3}}}}).ok);
    // (Sharp dents under the road, as stomps leave: a footprint, and a crater over the tiles' seam.)
    GIANT_CHECK(f.run("sculpt_terrain", {{"op", "lower"}, {"points", {{30, 31}}}, {"radius", 1.5}, {"strength", 0.6}}).ok);
    GIANT_CHECK(f.run("sculpt_terrain", {{"op", "lower"}, {"points", {{64, 30}}}, {"radius", 7}, {"strength", 3.0}}).ok);
    world::GroundRecipe recipe;
    world::RecipeStep road;
    road.kind = world::RecipeStepKind::path;
    road.surface = world::PathSurface::road;
    road.path = {{6.0, 28.0, 7.0f}, {60.0, 32.0, 7.0f}, {120.0, 27.0, 7.0f}};
    recipe.steps.push_back(road);
    RoadMeshes roads(nullptr);
    const world::Terrain& terrain = f.state.scene.terrain;
    roads.finish(terrain, recipe);
    double least = 1e9, most_lift = 0.0;
    usize read = 0;
    std::vector<Vec3> seam[2]; // the rows nearest x = 64, of each tile
    for (const i32 tile : {0, 1}) {
        const std::vector<RoadStrip> strips = roads.strips(terrain, {tile, 0});
        GIANT_CHECK(!strips.empty());
        for (const RoadStrip& s : strips) {
            const usize rows = s.along.size(), n = s.across;
            for (usize r = 0; r + 1 < rows; ++r) {
                for (usize c = 0; c + 1 < n; ++c) {
                    const Vec3 a = s.points[r * n + c], b = s.points[r * n + c + 1], d = s.points[(r + 1) * n + c], e = s.points[(r + 1) * n + c + 1];
                    // (Read all over the square, its edges too.)
                    for (int i = 0; i <= 16; ++i) {
                        for (int j = 0; j <= 16; ++j) {
                            const float u = static_cast<float>(i) / 16.0f, v = static_cast<float>(j) / 16.0f;
                            const Vec3 p = u + v <= 1.0f ? a + (b - a) * u + (d - a) * v : e + (d - e) * (1.0f - u) + (b - e) * (1.0f - v);
                            const std::optional<double> h = terrain.height_at(tile * 64.0 + static_cast<double>(p.x), static_cast<double>(p.z));
                            if (!h) continue;
                            least = std::min(least, static_cast<double>(p.y) - *h);
                            ++read;
                        }
                    }
                }
            }
            for (usize k = 0; k < s.points.size(); ++k) {
                const std::optional<double> h = terrain.height_at(tile * 64.0 + static_cast<double>(s.points[k].x), static_cast<double>(s.points[k].z));
                if (h) most_lift = std::max(most_lift, static_cast<double>(s.points[k].y) - *h);
            }
            // A soft edge's foot: out from the road and under the ground there, and under its edge.
            GIANT_CHECK(s.feet.size() == rows * 2);
            for (usize k = 0; k < s.feet.size(); ++k) {
                const Vec3 foot = s.feet[k], edge = s.points[k / 2 * n + (k % 2 == 0 ? 0 : n - 1)];
                const float out = dot(foot - edge, s.side[k / 2]) * (k % 2 == 0 ? -1.0f : 1.0f);
                const std::optional<double> h = terrain.height_at(tile * 64.0 + static_cast<double>(foot.x), static_cast<double>(foot.z));
                GIANT_CHECK(std::fabs(out - static_cast<float>(RoadMeshes::k_bank)) < 1e-3f);
                GIANT_CHECK(h && static_cast<double>(foot.y) <= *h - RoadMeshes::k_bank_under + 1e-3);
                GIANT_CHECK(foot.y <= edge.y - RoadMeshes::k_skirt + 1e-3f);
            }
            const usize row = tile == 0 ? rows - 1 : 0;
            for (usize c = 0; c < n; ++c) {
                const Vec3 p = s.points[row * n + c];
                seam[tile].push_back({p.x + static_cast<float>(tile) * 64.0f, p.y, p.z});
            }
        }
    }
    GIANT_CHECK(read > 50000);
    std::printf("road over dents: least %.4f m over the ground, most %.4f m at a point\n", least, most_lift);
    // Nowhere under the ground: the whole lift over it but for the points' rounding. Raised only
    // as the dents' bends need, never past the limit.
    GIANT_CHECK(least > static_cast<double>(RoadMeshes::k_lift) - 0.002);
    GIANT_CHECK(most_lift > static_cast<double>(RoadMeshes::k_lift) + 0.01);
    GIANT_CHECK(most_lift <= static_cast<double>(RoadMeshes::k_lift + RoadMeshes::k_most_raise) + 1e-4);
    GIANT_CHECK(seam[0].size() == seam[1].size() && !seam[0].empty());
    for (usize k = 0; k < seam[0].size() && k < seam[1].size(); ++k) {
        GIANT_CHECK(std::fabs(seam[0][k].x - seam[1][k].x) < 1e-3f && seam[0][k].y == seam[1][k].y);
    }
}

GIANT_TEST("road mesh: no wall between rows whose edge lies under another road; the rest of that side and the other side keep theirs") {
    RoadStrip s;
    s.across = 3;
    for (u32 r = 0; r < 6; ++r) {
        const float z = static_cast<float>(r) * 2.0f;
        for (const float x : {-3.0f, 0.0f, 3.0f}) s.points.push_back({x, 1.0f, z});
        s.along.push_back(z);
        s.half.push_back(3.0f);
        s.side.push_back({1.0f, 0.0f, 0.0f});
        // (The left edge under another road on rows 2 to 4.)
        s.under.insert(s.under.end(), {static_cast<u8>(r >= 2 && r <= 4 ? 1 : 0), 0, 0});
    }
    const geometry::TriangleMesh mesh = road_mesh({s}, 2.0f, 0.35f);
    // Wall triangles (one corner at the skirt's foot) by side and by where along they lie.
    usize left_buried = 0, left_open = 0, right = 0;
    for (usize k = 0; k + 2 < mesh.indices.size(); k += 3) {
        const Vec3 a = mesh.vertices[mesh.indices[k]].position, b = mesh.vertices[mesh.indices[k + 1]].position,
                   c = mesh.vertices[mesh.indices[k + 2]].position;
        if (std::min({a.y, b.y, c.y}) > 0.9f) continue; // (the top)
        const float z = (a.z + b.z + c.z) / 3.0f;
        if (a.x > 0.0f) {
            ++right;
        } else if (z > 4.0f && z < 8.0f) {
            ++left_buried;
        } else {
            ++left_open;
        }
    }
    GIANT_CHECK(left_buried == 0);
    GIANT_CHECK(left_open == 3 * 2 && right == 5 * 2);
}

GIANT_TEST("road mesh: a soft edge's vertices and its wall's carry its mark, a whole 4096 repeats of u a level; the rest and a hard edge none") {
    RoadStrip s;
    s.across = 3;
    for (u32 r = 0; r < 4; ++r) {
        const float z = static_cast<float>(r) * 2.0f;
        for (const float x : {-3.0f, 0.0f, 3.0f}) s.points.push_back({x, 1.0f, z});
        s.along.push_back(z);
        s.half.push_back(3.0f);
        s.side.push_back({1.0f, 0.0f, 0.0f});
        // (The left edge soft, less so on its last row; the right hard.)
        s.soft.push_back(r == 3 ? 2 : static_cast<u8>(k_road_soft_levels));
        s.soft.push_back(0);
    }
    const geometry::TriangleMesh mesh = road_mesh({s}, 2.0f, 0.35f);
    usize marked = 0, plain = 0;
    for (const geometry::Vertex& v : mesh.vertices) {
        const float level = std::round(v.uv.u / k_road_soft_shift);
        const float u = v.uv.u - level * k_road_soft_shift; // (as the shaders take it)
        if (v.position.x < -2.9f) {
            // The left edge (its top, and its wall down to the skirt): out to -x, the level its row's.
            GIANT_CHECK(level == (v.position.z > 5.9f ? -2.0f : -static_cast<float>(k_road_soft_levels)));
            GIANT_CHECK(u <= -1.5f + 1e-2f && u >= -1.5f - 0.35f * 0.5f - 1e-2f);
            ++marked;
        } else {
            GIANT_CHECK(level == 0.0f);
            GIANT_CHECK(std::abs(u - v.position.x * 0.5f) < 0.35f * 0.5f + 1e-3f);
            ++plain;
        }
    }
    GIANT_CHECK(marked >= 4 * 3 && plain >= 4 * 4); // (top, wall top and wall bottom a row; the right has all three too)
    // No soft flags: as before, no vertex moved.
    s.soft.clear();
    for (const geometry::Vertex& v : road_mesh({s}, 2.0f, 0.35f).vertices) GIANT_CHECK(std::abs(v.uv.u) < 3.0f);
}

GIANT_TEST("road meshes: roads crossing on dented ground have no step across them where a side meets the other") {
    Fixture f;
    GIANT_CHECK(f.run("create_terrain", {{"from", {0, 0}}, {"to", {63, 63}}, {"samples", 64}, {"height", 5}}).ok);
    for (const double k : {0.0, 1.0, 2.0, 3.0, 4.0, 5.0}) {
        GIANT_CHECK(f.run("sculpt_terrain", {{"op", "lower"}, {"points", {{25.0 + k * 2.1, 25.0 + k * 1.7}}}, {"radius", 1.6}, {"strength", 0.3}}).ok);
    }
    world::GroundRecipe recipe;
    for (const auto& path : {std::vector<world::RecipePathPoint>{{4.0, 30.0, 6.0f}, {60.0, 30.0, 6.0f}},
                             std::vector<world::RecipePathPoint>{{12.0, 4.0, 6.0f}, {52.0, 60.0, 6.0f}}}) {
        world::RecipeStep s;
        s.kind = world::RecipeStepKind::path;
        s.surface = world::PathSurface::road;
        s.path = path;
        recipe.steps.push_back(s);
    }
    RoadMeshes roads(nullptr);
    roads.finish(f.state.scene.terrain, recipe);
    usize cuts = 0;
    float most = 0.0f;
    for (const RoadStrip& s : roads.strips(f.state.scene.terrain, {0, 0})) {
        const usize n = s.across;
        for (usize r = 0; r + 1 < s.along.size(); ++r) {
            if (!(s.along[r + 1] - s.along[r] < 0.02f)) continue;
            ++cuts;
            for (usize c = 1; c + 1 < n; ++c) most = std::max(most, std::abs(s.points[(r + 1) * n + c].y - s.points[r * n + c].y));
        }
    }
    std::printf("road cuts: %zu, the highest step across one %.4f m\n", cuts, static_cast<double>(most));
    GIANT_CHECK(cuts >= 8 && most < 0.012f); // (a centimetre along a dent's own slope)
}

GIANT_TEST("road meshes: a road's edges are soft by its setting, hard where they lie on another road; a road moved on the next tile makes this one again") {
    Fixture f;
    GIANT_CHECK(f.run("create_terrain", {{"from", {0, 0}}, {"to", {191, 127}}, {"samples", 32}, {"height", 5}}).ok);
    const world::Terrain& terrain = f.state.scene.terrain;
    const auto road = [](std::vector<world::RecipePathPoint> path, float soft) {
        world::RecipeStep s;
        s.kind = world::RecipeStepKind::path;
        s.surface = world::PathSurface::road;
        s.path = std::move(path);
        s.road_soft_edge = soft;
        return s;
    };
    // One along x through tile (0, 0), one across it along z; a third far off on tile (2, 1).
    world::GroundRecipe recipe;
    recipe.steps = {road({{4.0, 30.0, 6.0f}, {60.0, 30.0, 6.0f}}, 1.0f), road({{32.0, 4.0, 6.0f}, {32.0, 60.0, 6.0f}}, 0.5f),
                    road({{140.0, 80.0, 6.0f}, {180.0, 120.0, 6.0f}}, 0.0f)};
    RoadMeshes roads(nullptr);
    roads.finish(terrain, recipe);
    // Each edge point: soft unless it lies on what shows of the other road (the crossing's square about
    // (32, 30)). The first road's own soft edge has given way to the ground half a step between its
    // points in, 1.5 m apart here: hard sooner, the second's edge stood out in the corner as a spike.
    usize soft_points = 0, hard_points = 0;
    for (const RoadStrip& s : roads.strips(terrain, {0, 0})) {
        const usize rows = s.along.size(), n = s.across;
        GIANT_CHECK(s.soft.size() == rows * 2);
        if (s.soft.size() != rows * 2) continue;
        const bool along_x = std::abs(s.side[0].z) > 0.5f; // (its side runs along z: the first road)
        for (usize r = 0; r < rows; ++r) {
            for (const usize side : {usize{0}, usize{1}}) {
                const Vec3 p = s.points[r * n + (side == 0 ? 0 : n - 1)];
                const float off = along_x ? std::abs(p.x - 32.0f) : std::abs(p.z - 30.0f), shows = along_x ? 3.0f : 2.25f;
                const bool on_other = off < shows - 0.01f, clear = off > shows + 0.01f;
                const u8 level = s.soft[r * 2 + side];
                // (On the other road the edge dips under the lowest a road lies: the level ground's
                // 5 m and the lift, whichever of the two roads lies on top.)
                const float lowest = 5.0f + RoadMeshes::k_lift;
                if (on_other) {
                    GIANT_CHECK(level == 0);
                    GIANT_CHECK(p.y < lowest - 0.004f && p.y > lowest - 0.02f);
                    ++hard_points;
                } else if (clear) {
                    GIANT_CHECK(p.y > lowest - 1e-4f);
                    GIANT_CHECK(level == (along_x ? k_road_soft_levels : 4u)); // (0.5 of 7 levels, rounded)
                    ++soft_points;
                }
            }
        }
    }
    GIANT_CHECK(soft_points > 20 && hard_points >= 8);
    // Hard-edged roads crossing dip the same; and a road ending on another dips its whole end row.
    {
        world::GroundRecipe hard;
        hard.steps = {road({{4.0, 30.0, 6.0f}, {60.0, 30.0, 6.0f}}, 0.0f), road({{32.0, 4.0, 6.0f}, {32.0, 60.0, 6.0f}}, 0.0f),
                      road({{20.0, 30.5, 4.0f}, {20.0, 60.0, 4.0f}}, 0.0f)};
        RoadMeshes crossing(nullptr);
        crossing.finish(terrain, hard);
        usize dipped = 0, end_dipped = 0, raised = 0;
        for (const RoadStrip& s : crossing.strips(terrain, {0, 0})) {
            const usize rows = s.along.size(), n = s.across;
            GIANT_CHECK(s.under.size() == s.points.size());
            if (s.under.size() != s.points.size()) continue;
            for (usize r = 0; r < rows; ++r) {
                for (usize c = 0; c < n; ++c) {
                    const float y = s.points[r * n + c].y - 5.0f - RoadMeshes::k_lift;
                    if (s.under[r * n + c] != 0) {
                        GIANT_CHECK(std::abs(y + RoadMeshes::k_under) < 1e-4f);
                        ++(c == 0 || c + 1 == n ? dipped : end_dipped);
                    } else {
                        GIANT_CHECK(y > -1e-4f && y < 3.0f * RoadMeshes::k_over + 1e-4f);
                        raised += y > 1e-4f ? usize{1} : usize{0};
                    }
                }
            }
        }
        GIANT_CHECK(dipped >= 8 && end_dipped >= 1 && raised > 20);
    }
    // Two soft roads side by side, 0.3 m apart: no bank's foot comes to lie on the other road, and
    // where two tiles meet both put a row's feet in the same places.
    {
        world::GroundRecipe beside;
        beside.steps = {road({{4.0, 30.0, 6.0f}, {120.0, 30.0, 6.0f}}, 1.0f), road({{4.0, 36.3, 6.0f}, {120.0, 36.3, 6.0f}}, 1.0f)};
        RoadMeshes pair(nullptr);
        pair.finish(terrain, beside);
        usize out = 0, straight = 0, shared = 0;
        std::vector<std::array<Vec3, 2>> first; // tile (0, 0)'s edge points and feet, from its own corner
        for (const i32 tile : {0, 1}) {
            for (const RoadStrip& s : pair.strips(terrain, {tile, 0})) {
                const usize rows = s.along.size(), n = s.across;
                GIANT_CHECK(s.feet.size() == rows * 2);
                if (s.feet.size() != rows * 2) continue;
                for (usize k = 0; k < rows * 2; ++k) {
                    const Vec3 shift{static_cast<float>(tile * world::k_cell_size), 0.0f, 0.0f};
                    const Vec3 edge = s.points[k / 2 * n + (k % 2 == 0 ? 0 : n - 1)] + shift, foot = s.feet[k] + shift;
                    GIANT_CHECK(foot.z < 33.01f || foot.z > 33.29f); // (neither road's edge strip crossed)
                    const bool inner = edge.z > 32.9f && edge.z < 33.4f;
                    GIANT_CHECK((std::abs(foot.z - edge.z) < 0.01f) == inner);
                    ++(inner ? straight : out);
                    if (tile == 0) {
                        first.push_back({edge, foot});
                        continue;
                    }
                    for (const std::array<Vec3, 2>& was : first) {
                        if (length(was[0] - edge) > 1e-3f) continue;
                        GIANT_CHECK(length(was[1] - foot) < 1e-3f);
                        ++shared;
                    }
                }
            }
        }
        GIANT_CHECK(out > 20 && straight > 20 && shared >= 4);
    }
    // An edge's upright walls the whole strip long, on level ground: soft, lit as the road; hard, from
    // the side; and facing out either way.
    for (const u8 level : {u8{7}, u8{0}}) {
        RoadStrip s;
        s.across = 2;
        for (const float z : {0.0f, 5.0f, 10.0f}) {
            for (const float x : {-3.0f, 3.0f}) {
                s.points.push_back({x, 1.0f, z});
                s.feet.push_back({x, 0.65f, z});
                s.soft.push_back(level);
                s.under.push_back(0);
            }
            s.along.push_back(z);
            s.half.push_back(3.0f);
            s.side.push_back({1.0f, 0.0f, 0.0f});
        }
        const geometry::TriangleMesh mesh = road_mesh({s}, 4.0f, 0.35f);
        usize walls = 0;
        for (usize k = 0; k + 2 < mesh.indices.size(); k += 3) {
            const geometry::Vertex &v0 = mesh.vertices[mesh.indices[k]], &v1 = mesh.vertices[mesh.indices[k + 1]],
                                   &v2 = mesh.vertices[mesh.indices[k + 2]];
            const Vec3 face = cross(v1.position - v0.position, v2.position - v0.position);
            if (std::abs(face.x) < 0.5f * length(face)) continue; // (the road itself)
            ++walls;
            const float side = v0.position.x > 0.0f ? 1.0f : -1.0f;
            GIANT_CHECK(face.x * side > 0.0f);
            for (const geometry::Vertex* v : {&v0, &v1, &v2}) GIANT_CHECK(level != 0 ? v->normal.y > 0.99f : v->normal.x * side > 0.99f);
        }
        GIANT_CHECK(walls == 8);
    }
    // Roads crossing at a slant: a side stops being its road's own edge where the other road's
    // begins, not at the next sample along (its verge lay in a strip over the other's surface).
    {
        world::GroundRecipe slant;
        slant.steps = {road({{4.0, 30.0, 6.0f}, {60.0, 30.0, 6.0f}}, 1.0f), road({{12.0, 4.0, 6.0f}, {52.0, 60.0, 6.0f}}, 1.0f)};
        RoadMeshes crossing(nullptr);
        crossing.finish(terrain, slant);
        const double len = std::hypot(40.0, 56.0);
        usize changes = 0;
        for (const RoadStrip& s : crossing.strips(terrain, {0, 0})) {
            const usize rows = s.along.size(), n = s.across;
            const bool level = std::abs(s.side[0].z) > 0.99f; // the first road's
            for (const usize edge : {usize{0}, usize{n - 1}}) {
                for (usize r = 0; r + 1 < rows; ++r) {
                    const bool a = s.under[r * n + edge] != 0, b = s.under[(r + 1) * n + edge] != 0;
                    if (a == b) continue;
                    ++changes;
                    // Both within 2 cm of where the other road shows, 0.75 m in from its side (its soft edge).
                    for (const usize k : {r, r + 1}) {
                        const Vec3 p = s.points[k * n + edge];
                        const double off = level ? std::abs((static_cast<double>(p.x) - 12.0) * 56.0 - (static_cast<double>(p.z) - 4.0) * 40.0) / len
                                                 : std::abs(static_cast<double>(p.z) - 30.0);
                        GIANT_CHECK(std::abs(off - 2.25) < 0.02);
                    }
                }
            }
        }
        GIANT_CHECK(changes == 8); // (each road's two sides, onto the other and off it)
        // Level ground: the cuts tip no normal, and the tracks' fade starts before them.
        for (const RoadStrip& s : crossing.strips(terrain, {0, 0})) {
            const geometry::TriangleMesh mesh = road_mesh({s}, 4.0f, 0.0f);
            for (const geometry::Vertex& v : mesh.vertices) GIANT_CHECK(v.normal.y > 0.998f); // (3.6 degrees)
            // Nor is a bank that narrows to nothing in the sharp corner lit as an upright wall.
            const geometry::TriangleMesh banked = road_mesh({s}, 4.0f, 0.35f);
            usize sloped = 0;
            for (usize k = 0; k + 2 < banked.indices.size(); k += 3) {
                const geometry::Vertex &v0 = banked.vertices[banked.indices[k]], &v1 = banked.vertices[banked.indices[k + 1]],
                                       &v2 = banked.vertices[banked.indices[k + 2]];
                const Vec3 face = cross(v1.position - v0.position, v2.position - v0.position);
                if (length(face) < 1e-6f) continue;
                // (Straight down too: several rows of them follow one another in the corner, and a
                // coarser level drew their light out along the whole bank.)
                if (std::abs(face.y) >= 0.02f * length(face)) ++sloped;
                GIANT_CHECK(std::min({v0.normal.y, v1.normal.y, v2.normal.y}) > 0.9f);
            }
            GIANT_CHECK(sloped > 100);
            std::vector<geometry::Vertex> points(s.points.size());
            for (usize k = 0; k < points.size(); ++k) points[k].position = s.points[k];
            const std::vector<u32> words = road_words({s}, points);
            const usize n = s.across;
            for (usize r = 0; r + 1 < s.along.size(); ++r) {
                if (s.along[r + 1] - s.along[r] < 0.02f) GIANT_CHECK(words[r * n] == words[(r + 1) * n]);
            }
        }
    }
    // A hard-edged road: no flag set.
    for (const RoadStrip& s : roads.strips(terrain, {2, 1})) {
        for (const u8 level : s.soft) GIANT_CHECK(level == 0);
    }
    // A road arriving on the next tile over, its side lying over the first road's end, makes
    // this tile again (its edge there turns hard); the far tile is left as it is.
    const RoadMeshStats before = roads.stats();
    recipe.steps.push_back(road({{66.0, 4.0, 14.0f}, {66.0, 60.0, 14.0f}}, 1.0f));
    roads.finish(terrain, recipe);
    const RoadMeshStats after = roads.stats();
    GIANT_CHECK(after.built == before.built + 2); // (tile (0, 0) again and the new road's (1, 0); not (2, 1))
    usize end_hard = 0;
    for (const RoadStrip& s : roads.strips(terrain, {0, 0})) {
        const usize rows = s.along.size(), n = s.across;
        if (std::abs(s.side[0].z) < 0.5f || s.soft.size() != rows * 2) continue;
        for (usize r = 0; r < rows; ++r) {
            if (s.points[r * n].x > 59.5f) end_hard += (s.soft[r * 2] == 0 ? usize{1} : usize{0}) + (s.soft[r * 2 + 1] == 0 ? usize{1} : usize{0});
        }
    }
    GIANT_CHECK(end_hard >= 2);
    // That road gone again: the tile is made once more and the end's edge is soft as before.
    recipe.steps.pop_back();
    roads.finish(terrain, recipe);
    GIANT_CHECK(roads.stats().built == after.built + 1);
    usize end_left_hard = 0;
    for (const RoadStrip& s : roads.strips(terrain, {0, 0})) {
        const usize rows = s.along.size(), n = s.across;
        if (std::abs(s.side[0].z) < 0.5f || s.soft.size() != rows * 2) continue;
        for (usize r = 0; r < rows; ++r) {
            if (s.points[r * n].x > 59.5f) end_left_hard += (s.soft[r * 2] == 0 ? usize{1} : usize{0}) + (s.soft[r * 2 + 1] == 0 ? usize{1} : usize{0});
        }
    }
    GIANT_CHECK(end_left_hard == 0);
}

GIANT_TEST("road meshes: what shows of two roads that meet, square or at a slant, crossing or ending there, is the two roads and no more, corners too") {
    Fixture f;
    GIANT_CHECK(f.run("create_terrain", {{"from", {0, 0}}, {"to", {63, 63}}, {"samples", 64}, {"height", 5}}).ok);
    const world::Terrain& terrain = f.state.scene.terrain;
    // One along x, 7 m wide; another 6 m wide through (32, 30) turned from it, whole or from its middle on.
    // Points 1 m apart across: their edges show 0.5 m in.
    for (const double turn : {90.0, 65.0, 50.0, 125.0}) {
        for (const bool tee : {false, true}) {
            const double dx = std::cos(turn * 0.017453292519943295), dz = std::sin(turn * 0.017453292519943295);
            world::GroundRecipe recipe;
            for (int k = 0; k < 2; ++k) {
                world::RecipeStep s;
                s.kind = world::RecipeStepKind::path;
                s.surface = world::PathSurface::road;
                s.road_soft_edge = 1.0f;
                const double back = tee ? 0.0 : 26.0;
                s.path = k == 0 ? std::vector<world::RecipePathPoint>{{4.0, 30.0, 7.0f}, {60.0, 30.0, 7.0f}}
                                : std::vector<world::RecipePathPoint>{{32.0 - back * dx, 30.0 - back * dz, 6.0f}, {32.0 + 26.0 * dx, 30.0 + 26.0 * dz, 6.0f}};
                recipe.steps.push_back(std::move(s));
            }
            RoadMeshes roads(nullptr);
            roads.finish(terrain, recipe);
            const std::vector<RoadStrip> strips = roads.strips(terrain, {0, 0});
            // The topmost of the roads at a point, and how soft it is there (over a half: the ground shows).
            // And how far its picture's tone is evened there (resolve.slang's road_even).
            struct Top {
                float half = 0.0f, even = 0.0f;
                bool shows = false;
            };
            const auto top_at = [&](float x, float z) {
                float top = -1e9f, soft = 1.0f;
                Top is;
                for (const RoadStrip& s : strips) {
                    const usize n = s.across;
                    for (usize r = 0; r + 1 < s.along.size(); ++r) {
                        for (usize c = 0; c + 1 < n; ++c) {
                            const usize a = r * n + c;
                            for (const std::array<usize, 3>& t : {std::array<usize, 3>{a, a + n, a + 1}, std::array<usize, 3>{a + 1, a + n, a + n + 1}}) {
                                const Vec3 &p = s.points[t[0]], &q = s.points[t[1]], &w = s.points[t[2]];
                                const float area = (q.x - p.x) * (w.z - p.z) - (w.x - p.x) * (q.z - p.z);
                                if (std::abs(area) < 1e-9f) continue;
                                const float v = ((x - p.x) * (w.z - p.z) - (w.x - p.x) * (z - p.z)) / area;
                                const float u = ((q.x - p.x) * (z - p.z) - (x - p.x) * (q.z - p.z)) / area;
                                if (v < 0.0f || u < 0.0f || u + v > 1.0f) continue;
                                const auto level = [&](usize k) {
                                    const usize col = k % n;
                                    return col == 0 || col + 1 == n ? static_cast<float>(s.soft[k / n * 2 + (col == 0 ? 0 : 1)]) / static_cast<float>(k_road_soft_levels) : 0.0f;
                                };
                                const float y = p.y * (1.0f - u - v) + q.y * v + w.y * u;
                                if (y <= top) continue;
                                top = y;
                                soft = level(t[0]) * (1.0f - u - v) + level(t[1]) * v + level(t[2]) * u;
                                const auto mixed = [&](const auto& of) { return of(t[0]) * (1.0f - u - v) + of(t[1]) * v + of(t[2]) * u; };
                                const float across = mixed([&](usize k) { return static_cast<float>(k % n) / static_cast<float>(n - 1); });
                                const auto near = [&](usize k, usize side) { return edge_near(s, k / n, side == 1); };
                                const float left = mixed([&](usize k) { return near(k, 0); }), right = mixed([&](usize k) { return near(k, 1); });
                                is.half = s.half[r];
                                is.even = std::min(2.0f * (left + (right - left) * across), 1.0f);
                            }
                        }
                    }
                }
                is.shows = soft < 0.5f;
                return is;
            };
            usize wrong = 0, seen = 0, meets = 0;
            float least_even = 1.0f, steepest = 0.0f, far_even = 0.0f;
            for (float z = 22.0f; z <= 38.0f; z += 0.1f) {
                Top last;
                for (float x = 22.0f; x <= 42.0f; x += 0.1f) {
                    const double from_x = static_cast<double>(x) - 32.0, from_z = static_cast<double>(z) - 30.0;
                    const double in_first = 3.0 - std::abs(from_z); // metres inside what shows of each
                    double in_second = 2.5 - std::abs(from_x * dz - from_z * dx);
                    if (tee) in_second = std::min(in_second, from_x * dx + from_z * dz);
                    const double in = std::max(in_first, in_second);
                    const Top top = top_at(x, z);
                    if (top.shows && last.shows && x > 22.05f) {
                        if (top.half != last.half) { // (one road gives way to the other)
                            ++meets;
                            least_even = std::min({least_even, top.even, last.even});
                        } else {
                            steepest = std::max(steepest, std::abs(top.even - last.even));
                        }
                        if (std::min(in_first, in_second) < -9.5) far_even = std::max(far_even, top.even);
                    }
                    last = top;
                    if (std::abs(in) < 0.12) continue; // (at the very edge: it narrows in seven steps)
                    ++seen;
                    wrong += top.shows != (in > 0.0) ? usize{1} : usize{0};
                }
            }
            if (wrong > 0) std::printf("  turn %.0f %s: %zu of %zu points\n", turn, tee ? "ending" : "crossing", wrong, seen);
            GIANT_CHECK(seen > 20000 && wrong == 0);
            // Where one gives way to the other both are even, and nowhere does that come in at a step.
            if (!(least_even > 0.9f && steepest < 0.15f && far_even < 0.01f) || turn == 65.0) {
                std::printf("  turn %.0f %s: at %zu meetings evened %.2f at least; %.2f at most in 0.1 m; %.2f far off\n", turn, tee ? "ending" : "crossing", meets,
                            static_cast<double>(least_even), static_cast<double>(steepest), static_cast<double>(far_even));
            }
            GIANT_CHECK(meets > 50 && least_even > 0.9f);
            GIANT_CHECK(steepest < 0.15f && far_even < 0.01f);
        }
    }
}

GIANT_TEST("ground recipe: a road's colour or wear changed alone is one undo step") {
    Fixture f;
    GIANT_CHECK(f.run("create_terrain", {{"from", {0, 0}}, {"to", {127, 63}}, {"samples", 64}, {"height", 5}}).ok);
    const Json step = {{"kind", "path"}, {"surface", "road"},
                       {"path", Json::array({Json{{"x", 10}, {"z", 20}, {"width", 6}}, Json{{"x", 100}, {"z", 20}, {"width", 6}}})}};
    GIANT_CHECK(f.run("set_ground_recipe", {{"steps", Json::array({step})}}).ok);
    Json grey = step;
    grey["road"] = {{"color", {0.5, 0.5, 0.5}}};
    GIANT_CHECK(f.run("set_ground_recipe", {{"steps", Json::array({grey})}}).ok);
    GIANT_CHECK(f.state.scene.recipe.steps.size() == 1 && f.state.scene.recipe.steps[0].road_color.x == 0.5f);
    GIANT_CHECK(f.commands.undo());
    GIANT_CHECK(f.state.scene.recipe.steps.size() == 1 && f.state.scene.recipe.steps[0].road_color.x != 0.5f);
    GIANT_CHECK(f.commands.redo());
    GIANT_CHECK(f.state.scene.recipe.steps[0].road_color.x == 0.5f);
    // Its wear alone too.
    Json worn = grey;
    worn["wear"] = 0.75;
    GIANT_CHECK(f.run("set_ground_recipe", {{"steps", Json::array({worn})}}).ok);
    GIANT_CHECK(f.state.scene.recipe.steps[0].wear == 0.75f);
    GIANT_CHECK(f.commands.undo());
    GIANT_CHECK(f.state.scene.recipe.steps[0].wear == 0.0f && f.state.scene.recipe.steps[0].road_color.x == 0.5f);
    Json too_worn = worn;
    too_worn["wear"] = 2;
    GIANT_CHECK(!f.run("set_ground_recipe", {{"steps", Json::array({too_worn})}}).ok);
}

namespace {

PhysicsState::DentMark press(world::Terrain& terrain, double x, double z, double radius, float depth, float stretch = 1.0f) {
    PhysicsState::DentMark d;
    d.dent.radius = radius;
    d.dent.depth = depth;
    d.dent.stretch = stretch;
    d.x = x;
    d.z = z;
    std::vector<CellCoord> changed;
    world::apply_dent(terrain, d.dent, x, z, changed);
    return d;
}

// No corner of the slab under the ground beneath it, and one on it (none floating).
bool on_ground(const world::Terrain& terrain, const RoadChunk& c) {
    double least = 1e30;
    for (int k = 0; k < 8; ++k) {
        const Vec3 corner{(k & 1) != 0 ? 0.5f * c.size.x : -0.5f * c.size.x, (k & 2) != 0 ? 0.5f * c.size.y : -0.5f * c.size.y,
                          (k & 4) != 0 ? 0.5f * c.size.z : -0.5f * c.size.z};
        const Vec3 at = rotate(c.rotation, corner);
        const double x = c.position.x + at.x, z = c.position.z + at.z;
        const double above = c.position.y + at.y - terrain.height_at(x, z).value();
        if (above < -1e-6) return false;
        least = std::min(least, above);
    }
    return least < 1e-6;
}

// Whether a decal's box holds the ground everywhere under its stamp (its middle and a grid over it).
bool box_holds_ground(const world::Terrain& terrain, const render::Decal& d) {
    for (int i = -4; i <= 4; ++i) {
        for (int j = -4; j <= 4; ++j) {
            if (i * i + j * j > 16) continue; // (the stamp's ellipse: its shapes are round)
            const Vec3 at = rotate(d.rotation, Vec3{0.125f * static_cast<float>(i) * d.size.x, 0.0f,
                                                    0.125f * static_cast<float>(j) * d.size.z});
            const std::optional<double> h = terrain.height_at(d.position.x + at.x, d.position.z + at.z);
            if (!h) continue;
            if (*h < d.position.y - 0.5 * d.size.y || *h > d.position.y + 0.5 * d.size.y) return false;
        }
    }
    return true;
}

} // namespace

GIANT_TEST("road scars: a crater's slabs lie along its rim's slope, small enough that none hangs an end in the air") {
    Fixture f;
    GIANT_CHECK(f.run("create_terrain", {{"from", {0, 0}}, {"to", {255, 127}}, {"samples", 64}, {"height", 5}}).ok);
    world::Terrain& terrain = f.state.scene.terrain;
    world::GroundRecipe recipe;
    world::RecipeStep road;
    road.kind = world::RecipeStepKind::path;
    road.surface = world::PathSurface::road;
    road.path = {{0.0, 60.0, 10.0f}, {250.0, 60.0, 10.0f}};
    recipe.steps = {road};
    RoadScars scars;
    scars.update(std::vector{press(terrain, 120.0, 60.0, 7.0, 2.5f)}, recipe, terrain, true);
    GIANT_CHECK(scars.scars().size() == 1);
    if (scars.scars().size() != 1) return;
    GIANT_CHECK(scars.scars()[0].chunks.size() >= 6);
    for (const RoadChunk& c : scars.scars()[0].chunks) {
        GIANT_CHECK(on_ground(terrain, c));
        GIANT_CHECK(c.size.x <= 1.6f && c.size.z <= 1.6f && c.size.y <= 0.3f);
        // Its underside's corners: the one furthest off the ground under it is within a hand of it
        // for each metre of slab (its own small tilt), not a rim's height up.
        double most = 0.0;
        for (int k = 0; k < 4; ++k) {
            const Vec3 corner{(k & 1) != 0 ? 0.5f * c.size.x : -0.5f * c.size.x, -0.5f * c.size.y,
                              (k & 2) != 0 ? 0.5f * c.size.z : -0.5f * c.size.z};
            const Vec3 at = rotate(c.rotation, corner);
            most = std::max(most, c.position.y + at.y - terrain.height_at(c.position.x + at.x, c.position.z + at.z).value());
        }
        GIANT_CHECK(most <= 0.12 + 0.3 * static_cast<double>(std::max(c.size.x, c.size.z)));
    }
}

GIANT_TEST("road scars: a stomp cracks a road and throws chunks on the ground, churns a trail to mud; later stomps clear and lay them; stopping clears all") {
    Fixture f;
    GIANT_CHECK(f.run("create_terrain", {{"from", {0, 0}}, {"to", {255, 127}}, {"samples", 64}, {"height", 5}}).ok);
    world::Terrain& terrain = f.state.scene.terrain;
    world::GroundRecipe recipe;
    world::RecipeStep road;
    road.kind = world::RecipeStepKind::path;
    road.surface = world::PathSurface::road;
    road.road_color = {0.2f, 0.2f, 0.2f};
    road.path = {{0.0, 40.0, 10.0f}, {250.0, 40.0, 10.0f}};
    world::RecipeStep trail = road;
    trail.surface = world::PathSurface::trail;
    trail.path = {{0.0, 100.0, 3.0f}, {250.0, 100.0, 3.0f}};
    recipe.steps = {road, trail};
    RoadScars scars;
    // Not simulating: nothing.
    std::vector<PhysicsState::DentMark> dents = {press(terrain, 60.0, 40.0, 4.0, 1.0f)};
    scars.update(dents, recipe, terrain, false);
    GIANT_CHECK(scars.scars().empty());
    scars.update(dents, recipe, terrain, true);
    GIANT_CHECK(scars.scars().size() == 1);
    const RoadScar& cracked = scars.scars()[0];
    GIANT_CHECK(cracked.road && cracked.decals.size() == 2 && cracked.chunks.size() >= 2);
    GIANT_CHECK(cracked.decals[0].shape == render::DecalShape::cracks && cracked.look.x == 0.2f);
    for (const RoadChunk& c : cracked.chunks) GIANT_CHECK(on_ground(terrain, c));
    // The decal's box reaches the bowl's floor and the rim.
    const render::Decal& d = cracked.decals[0];
    GIANT_CHECK(d.position.y - 0.5 * d.size.y < 5.0 - 1.0 && d.position.y + 0.5 * d.size.y > 5.0 + 0.25);
    std::vector<CellCoord> changed = scars.take_changed();
    GIANT_CHECK(changed.size() == 1 && changed[0] == (CellCoord{0, 0}));
    std::vector<const RoadScar*> on;
    scars.on({0, 0}, on);
    GIANT_CHECK(on.size() == 1);
    // A trail: mud; off any path: nothing.
    scars.update(std::vector{press(terrain, 150.0, 100.0, 2.0, 0.3f, 2.0f)}, recipe, terrain, true);
    GIANT_CHECK(scars.scars().size() == 2 && !scars.scars()[1].road && scars.scars()[1].decals.size() == 1 &&
                scars.scars()[1].decals[0].shape == render::DecalShape::splat && scars.scars()[1].chunks.empty());
    scars.update(std::vector{press(terrain, 150.0, 70.0, 2.0, 0.3f)}, recipe, terrain, true);
    GIANT_CHECK(scars.scars().size() == 2);
    // A bigger stomp beside the first: its chunks in the new bowl crushed, the rest laid on the
    // ground as it now is (none floating, none buried).
    const usize before = scars.scars()[0].chunks.size();
    scars.update(std::vector{press(terrain, 66.0, 40.0, 4.0, 2.0f)}, recipe, terrain, true);
    GIANT_CHECK(scars.scars().size() == 3);
    GIANT_CHECK(scars.scars()[0].chunks.size() <= before);
    for (const RoadScar& s : scars.scars()) {
        for (const RoadChunk& c : s.chunks) GIANT_CHECK(on_ground(terrain, c));
    }
    // One over all of it: the first two gone, its own in their place.
    scars.take_changed();
    scars.update(std::vector{press(terrain, 63.0, 40.0, 20.0, 3.0f)}, recipe, terrain, true);
    GIANT_CHECK(scars.scars().size() == 2 && scars.scars()[1].radius == 20.0);
    GIANT_CHECK(!scars.take_changed().empty());
    // Many: the oldest dropped.
    for (u32 k = 0; k < RoadScars::k_max_scars + 10; ++k) {
        scars.update(std::vector{PhysicsState::DentMark{{1.0, 0.01f}, 10.0 + 0.2 * k, 40.0}}, recipe, terrain, true);
    }
    GIANT_CHECK(scars.scars().size() == RoadScars::k_max_scars);
    // Stopping: all gone, their cells told.
    scars.take_changed();
    scars.update({}, recipe, terrain, false);
    GIANT_CHECK(scars.scars().empty() && !scars.take_changed().empty());
}

GIANT_TEST("road scars: a deep crater's cracks reach its rim, a footprint clears only what is in it, far stomps change nothing, a new run starts clean") {
    Fixture f;
    GIANT_CHECK(f.run("create_terrain", {{"from", {0, 0}}, {"to", {255, 127}}, {"samples", 64}, {"height", 5}}).ok);
    world::Terrain& terrain = f.state.scene.terrain;
    world::GroundRecipe recipe;
    world::RecipeStep road;
    road.kind = world::RecipeStepKind::path;
    road.surface = world::PathSurface::road;
    road.path = {{0.0, 40.0, 30.0f}, {250.0, 40.0, 30.0f}};
    recipe.steps = {road};
    RoadScars scars;
    // A deep crater (6 m): the box holds the ground from its floor to past its rim.
    scars.update(std::vector{press(terrain, 60.0, 40.0, 8.0, 6.0f)}, recipe, terrain, true);
    GIANT_CHECK(scars.scars().size() == 1);
    for (const render::Decal& d : scars.scars()[0].decals) GIANT_CHECK(box_holds_ground(terrain, d));
    for (const RoadChunk& c : scars.scars()[0].chunks) GIANT_CHECK(on_ground(terrain, c));
    // A footprint (long along x) beside a small scar: the scar is outside its ellipse, kept.
    scars.update(std::vector{press(terrain, 150.0, 40.0, 1.5, 0.2f)}, recipe, terrain, true);
    GIANT_CHECK(scars.scars().size() == 2);
    scars.update(std::vector{press(terrain, 150.0, 43.5, 2.0, 0.3f, 3.0f)}, recipe, terrain, true);
    GIANT_CHECK(scars.scars().size() == 3);
    // A stomp far from them all: no cell told.
    scars.take_changed();
    scars.update(std::vector{press(terrain, 230.0, 120.0, 1.0, 0.2f)}, recipe, terrain, true);
    GIANT_CHECK(scars.take_changed().empty());
    // Stopped and started within a frame (another run), or another scene: cleared.
    scars.update({}, recipe, terrain, true, 2);
    GIANT_CHECK(scars.scars().empty() && !scars.take_changed().empty());
    scars.update(std::vector{press(terrain, 100.0, 40.0, 2.0, 0.3f)}, recipe, terrain, true, 2);
    GIANT_CHECK(scars.scars().size() == 1);
    scars.update({}, recipe, terrain, true, 2, 7);
    GIANT_CHECK(scars.scars().empty());
}

GIANT_TEST("road wear: none new; worn roads crack, patch and hole, trails rut and muddy, the same each time; only near the camera, nearest first") {
    Fixture f;
    GIANT_CHECK(f.run("create_terrain", {{"from", {0, 0}}, {"to", {1023, 127}}, {"samples", 64}, {"height", 5}}).ok);
    const world::Terrain& terrain = f.state.scene.terrain;
    world::GroundRecipe recipe;
    world::RecipeStep road;
    road.kind = world::RecipeStepKind::path;
    road.surface = world::PathSurface::road;
    road.path = {{0.0, 40.0, 10.0f}, {1020.0, 40.0, 10.0f}};
    world::RecipeStep trail = road;
    trail.surface = world::PathSurface::trail;
    trail.path = {{0.0, 100.0, 4.0f}, {1020.0, 100.0, 4.0f}};
    recipe.steps = {road, trail};
    const DVec3 camera{30.0, 0.0, 60.0};
    RoadWear wear;
    wear.set_budgets(true);
    wear.update(recipe, terrain, {}, {}, false, 0, 0, camera);
    GIANT_CHECK(wear.stats().decals == 0); // (wear 0: new)
    GIANT_CHECK(wear.take_changed().empty()); // (made, empty: nothing to draw anew)
    recipe.steps[0].wear = recipe.steps[1].wear = 1.0f;
    wear.update(recipe, terrain, {}, {}, false, 0, 0, camera);
    RoadWearStats s = wear.stats();
    // Only within reach of the camera (320 m of the 1 km roads).
    GIANT_CHECK(s.tiles >= 6 && s.tiles <= 12);
    GIANT_CHECK(wear.on({10, 0}) == nullptr && wear.on({0, 0}) != nullptr);
    usize cracks = 0, patches = 0, potholes = 0, ruts = 0, mud = 0;
    for (const i32 z : {0, 1}) for (i32 x = 0; x < 6; ++x) {
        if (const auto* decals = wear.on({x, z})) {
            for (const render::Decal& d : *decals) {
                const bool on_road = std::abs(d.position.z - 40.0) < 6.0;
                if (on_road) {
                    GIANT_CHECK(world::path_cover(world::surfaced_paths(world::GroundRecipe{{recipe.steps[0]}})[0],
                                                  d.position.x, d.position.z) >= 0.99f);
                } else {
                    GIANT_CHECK(world::path_cover(world::surfaced_paths(world::GroundRecipe{{recipe.steps[1]}})[0],
                                                  d.position.x, d.position.z) >= 0.99f);
                }
                if (d.shape == render::DecalShape::cracks) ++cracks;
                if (d.shape == render::DecalShape::rectangle) ++patches;
                if (on_road && d.shape == render::DecalShape::splat && d.depth > 0.0f) ++potholes;
                if (!on_road && d.shape == render::DecalShape::disc && d.depth > 0.0f) ++ruts;
                if (!on_road && d.shape == render::DecalShape::splat && d.depth > 0.0f) ++mud;
                const double ground = terrain.height_at(d.position.x, d.position.z).value_or(-1e9);
                GIANT_CHECK(d.position.y - 0.5 * d.size.y < ground && d.position.y + 0.5 * d.size.y > ground &&
                            d.size.y < 2.0f);
            }
        }
    }
    // About 384 m of each: cracks every 12 m, patches 25, potholes 30; rut pairs 15, mud 30.
    GIANT_CHECK(cracks > 15 && cracks < 50 && patches > 6 && patches < 30 && potholes > 5 && potholes < 25);
    GIANT_CHECK(ruts > 25 && ruts < 80 && ruts % 2 == 0 && mud > 5 && mud < 25);
    // The same each time: another RoadWear makes the same decals.
    RoadWear again;
    again.set_budgets(true);
    again.update(recipe, terrain, {}, {}, false, 0, 0, camera);
    GIANT_CHECK(again.on({2, 0}) != nullptr && wear.on({2, 0}) != nullptr && again.on({2, 0})->size() == wear.on({2, 0})->size());
    GIANT_CHECK(again.on({2, 0})->front().position.x == wear.on({2, 0})->front().position.x);
    // Half the wear, fewer.
    recipe.steps[0].wear = recipe.steps[1].wear = 0.5f;
    again.update(recipe, terrain, {}, {}, false, 0, 0, camera);
    GIANT_CHECK(again.stats().decals < wear.stats().decals);
    // Within a frame's budget, the nearest tile first; moving away drops the far ones.
    RoadWear slow;
    for (int frame = 0; frame < 50 && slow.on(world::cell_of(DVec3{700.0, 0.0, 40.0})) == nullptr; ++frame) {
        slow.update(recipe, terrain, {}, {}, false, 0, 0, DVec3{700.0, 0.0, 60.0});
        GIANT_CHECK(slow.stats().decals == 0 || slow.on(world::cell_of(DVec3{700.0, 0.0, 40.0})) != nullptr);
    }
    GIANT_CHECK(slow.on(world::cell_of(DVec3{700.0, 0.0, 40.0})) != nullptr); // (the one under it first)
    slow.set_budgets(true);
    slow.update(recipe, terrain, {}, {}, false, 0, 0, DVec3{700.0, 0.0, 60.0});
    slow.update(recipe, terrain, {}, {}, false, 0, 0, DVec3{0.0, 0.0, 60.0});
    GIANT_CHECK(slow.on({15, 0}) == nullptr && slow.on({0, 0}) != nullptr);
    // A recipe with no paths: all gone.
    slow.update(world::GroundRecipe{}, terrain, {}, {}, false, 0, 0, DVec3{0.0, 0.0, 60.0});
    GIANT_CHECK(slow.stats().decals == 0 && slow.stats().tiles == 0);
}

GIANT_TEST("road wear: a road's wear pictures are laid along it by their own rates, on the surface, each naming its picture; every decal fades out before the reach") {
    Fixture f;
    GIANT_CHECK(f.run("create_terrain", {{"from", {0, 0}}, {"to", {1023, 127}}, {"samples", 64}, {"height", 5}}).ok);
    const world::Terrain& terrain = f.state.scene.terrain;
    world::GroundRecipe recipe;
    world::RecipeStep road;
    road.kind = world::RecipeStepKind::path;
    road.surface = world::PathSurface::road;
    road.path = {{0.0, 40.0, 10.0f}, {1020.0, 40.0, 10.0f}};
    road.wear = 1.0f;
    world::WearPicture crack; // many, any way round
    crack.maps.base_color = "crack_color.png";
    crack.height_map = "crack_height.png";
    crack.depth = 0.05f;
    crack.size = 2.0f;
    crack.every = 4.0f;
    world::WearPicture tyre; // few, long and thin, along the road
    tyre.maps.base_color = "tyre.png";
    tyre.size = 6.0f;
    tyre.aspect = 0.2f;
    tyre.spread = 0.0f;
    tyre.every = 40.0f;
    tyre.turn = 0.0f;
    road.wear_pictures = {crack, tyre};
    recipe.steps = {road};
    const DVec3 camera{30.0, 0.0, 60.0};
    RoadWear wear;
    wear.set_budgets(true);
    wear.update(recipe, terrain, {}, {}, false, 0, 0, camera);
    const world::SurfacedPath path = world::surfaced_paths(recipe)[0];
    usize cracks = 0, tyres = 0, drawn = 0;
    for (i32 x = 0; x < 6; ++x) {
        const auto* decals = wear.on({x, 0});
        if (decals == nullptr) continue;
        for (const render::Decal& d : *decals) {
            GIANT_CHECK(d.reach == RoadWear::k_decal_reach); // (the drawn kinds too)
            if (d.shape != render::DecalShape::image) {
                ++drawn;
                continue;
            }
            const world::WearPicture* picture = wear.picture(d.color_map);
            GIANT_CHECK(picture != nullptr);
            if (picture == nullptr) continue;
            GIANT_CHECK(world::path_cover(path, d.position.x, d.position.z) >= 0.99f);
            if (*picture == crack) {
                ++cracks;
                GIANT_CHECK(d.depth == 0.05f && d.size.x <= 2.0f && d.size.x >= 1.39f && d.seed == 0);
            } else {
                ++tyres;
                GIANT_CHECK(*picture == tyre && d.depth == 0.0f && d.size.x == 6.0f && std::abs(d.size.z - 1.2f) < 1e-4f && d.seed == 1);
                // Along the road (which runs along x): its long side too.
                const Vec3 along = rotate(d.rotation, Vec3{1.0f, 0.0f, 0.0f});
                GIANT_CHECK(std::abs(along.x) > 0.999f);
            }
        }
    }
    // About 384 m of road in reach: one crack every 4 m (those that fit), a tyre mark every 40.
    GIANT_CHECK(cracks > 50 && cracks < 130 && tyres > 3 && tyres < 20 && drawn > 20);
    GIANT_CHECK(wear.picture(2) == nullptr);
    // The same each time; fewer with less wear; none with the pictures taken away.
    const usize all = wear.stats().decals;
    RoadWear again;
    again.set_budgets(true);
    again.update(recipe, terrain, {}, {}, false, 0, 0, camera);
    GIANT_CHECK(again.stats().decals == all);
    recipe.steps[0].wear = 0.5f;
    again.update(recipe, terrain, {}, {}, false, 0, 0, camera);
    GIANT_CHECK(again.stats().decals < all * 3 / 4);
    recipe.steps[0].wear = 1.0f;
    recipe.steps[0].wear_pictures.clear();
    wear.take_changed();
    wear.update(recipe, terrain, {}, {}, false, 0, 0, camera);
    GIANT_CHECK(wear.stats().decals == drawn && !wear.take_changed().empty());
    // A picture's look changed: made again (its tiles drawn anew), the picture found by its id.
    recipe.steps[0].wear_pictures = {tyre};
    wear.update(recipe, terrain, {}, {}, false, 0, 0, camera);
    wear.take_changed();
    recipe.steps[0].wear_pictures[0].every = 10.0f;
    wear.update(recipe, terrain, {}, {}, false, 0, 0, camera);
    GIANT_CHECK(!wear.take_changed().empty());
    usize more = 0;
    for (i32 x = 0; x < 6; ++x) {
        if (const auto* decals = wear.on({x, 0})) {
            for (const render::Decal& d : *decals) {
                if (d.shape != render::DecalShape::image) continue;
                ++more;
                GIANT_CHECK(wear.picture(d.color_map) != nullptr && wear.picture(d.color_map)->every == 10.0f);
            }
        }
    }
    GIANT_CHECK(more > 2 * tyres);
    // Baked: a picture decal keeps its place, size and which of the path's pictures it is.
    const std::vector<world::BakedDecal> baked = RoadWear::bake(recipe.steps[0], 0.0, 200.0);
    {
        // A step carrying them is a valid one (a bake's own check, a saved scene's): pictures
        // yes, a wet decal no; nor pictures enough to cover the road more than twice over.
        world::RecipeStep kept = recipe.steps[0];
        world::BakedStretch stretch;
        stretch.from = 0.0;
        stretch.to = 200.0;
        stretch.decals = baked;
        kept.baked = world::BakedStretches{std::vector<world::BakedStretch>{stretch}};
        GIANT_CHECK(!world::check_recipe_step(kept).has_value());
        world::RecipeStep wet = kept;
        std::vector<world::BakedStretch> wet_list{stretch};
        if (!wet_list[0].decals.empty()) wet_list[0].decals[0].shape = 5;
        wet.baked = world::BakedStretches{wet_list};
        GIANT_CHECK(baked.empty() || world::check_recipe_step(wet).has_value());
        world::RecipeStep thick = recipe.steps[0];
        thick.wear_pictures.assign(16, world::WearPicture{});
        for (world::WearPicture& w : thick.wear_pictures) {
            w.size = 8.0f;
            w.every = 1.0f;
        }
        const auto refused = world::check_recipe_step(thick);
        GIANT_CHECK(refused.has_value() && refused->find("twice over") != std::string::npos);
        thick.wear_pictures[0].size = 9.0f;
        GIANT_CHECK(world::check_recipe_step(thick).has_value());
    }
    usize baked_pictures = 0;
    for (const world::BakedDecal& b : baked) {
        if (b.shape != static_cast<u32>(render::DecalShape::image)) continue;
        ++baked_pictures;
        GIANT_CHECK(b.seed == 0 && b.along == 6.0f);
        const render::Decal back = RoadWear::decal_of(b);
        GIANT_CHECK(back.shape == render::DecalShape::image && back.seed == 0);
    }
    GIANT_CHECK(baked_pictures > 5);
}

GIANT_TEST("road wear and scars: a textured road's wear, scars and thrown slabs take their shades from its image, not its colour alone") {
    Fixture f;
    GIANT_CHECK(f.run("create_terrain", {{"from", {0, 0}}, {"to", {255, 127}}, {"samples", 64}, {"height", 5}}).ok);
    world::Terrain& terrain = f.state.scene.terrain;
    world::GroundRecipe recipe;
    world::RecipeStep plain; // (a path that is no road: the tints are the surfaced ones')
    plain.kind = world::RecipeStepKind::path;
    plain.path = {{0.0, 100.0, 3.0f}, {250.0, 100.0, 3.0f}};
    world::RecipeStep road;
    road.kind = world::RecipeStepKind::path;
    road.surface = world::PathSurface::road;
    road.road_color = {1.0f, 1.0f, 1.0f}; // (as a textured road's is: its image shown as it is)
    road.road_maps.base_color = "asphalt_color.png";
    road.path = {{0.0, 40.0, 10.0f}, {250.0, 40.0, 10.0f}};
    road.wear = 1.0f;
    recipe.steps = {plain, road};
    const Vec3 tint{0.2f, 0.1f, 0.05f};
    const DVec3 camera{30.0, 0.0, 60.0};
    const auto brightest = [&](RoadWear& wear) {
        float most = 0.0f;
        usize count = 0;
        for (i32 x = 0; x < 4; ++x) {
            const auto* decals = wear.on({x, 0});
            if (decals == nullptr) continue;
            for (const render::Decal& d : *decals) {
                most = std::max({most, d.base_color.x, d.base_color.y, d.base_color.z});
                ++count;
            }
        }
        GIANT_CHECK(count > 20);
        return most;
    };
    RoadWear wear;
    wear.set_budgets(true);
    wear.update(recipe, terrain, {}, {}, false, 0, 0, camera);
    const float untinted = brightest(wear);
    GIANT_CHECK(untinted > 0.9f); // (white patches: what the picture showed)
    // Its image read: the wear made again in its shades (a patch at most 1.5 of the road's look).
    wear.set_tints(std::vector<Vec3>{tint});
    wear.update(recipe, terrain, {}, {}, false, 0, 0, camera);
    for (int k = 0; k < 8; ++k) wear.update(recipe, terrain, {}, {}, false, 0, 0, camera);
    GIANT_CHECK(brightest(wear) <= 0.2f * 1.5f + 1e-4f);
    // (Its image not read yet: said so, for a bake to wait on.)
    GIANT_CHECK(wear.tint_known(recipe, 1));
    wear.set_tints(std::vector<Vec3>{tint}, std::vector<u8>{0});
    GIANT_CHECK(!wear.tint_known(recipe, 1) && wear.tint_known(recipe, 0));
    wear.set_tints(std::vector<Vec3>{tint}, std::vector<u8>{1});
    GIANT_CHECK(wear.tint_known(recipe, 1));
    GIANT_CHECK(wear.tint_of(recipe, 1) == tint && wear.tint_of(recipe, 0) == (Vec3{1.0f, 1.0f, 1.0f}) &&
                wear.tint_of(recipe, 7) == (Vec3{1.0f, 1.0f, 1.0f}));
    // A bake keeps the shades too.
    float baked_most = 0.0f;
    for (const world::BakedDecal& d : RoadWear::bake(road, 0.0, 64.0, tint)) {
        baked_most = std::max({baked_most, d.color.x, d.color.y, d.color.z});
    }
    GIANT_CHECK(baked_most > 0.0f && baked_most <= 0.2f * 1.5f + 1e-4f);
    // A stomp's scar: its decals in the two together, its slabs in the road's own colour and images.
    RoadScars scars;
    scars.set_tints(std::vector<Vec3>{tint});
    scars.update(std::vector{press(terrain, 60.0, 40.0, 4.0, 1.0f)}, recipe, terrain, true);
    GIANT_CHECK(scars.scars().size() == 1);
    if (scars.scars().size() != 1) return;
    const RoadScar& scar = scars.scars()[0];
    GIANT_CHECK(scar.look == tint && scar.chunk_color == road.road_color && scar.maps == road.road_maps);
    for (const render::Decal& d : scar.decals) {
        GIANT_CHECK(std::max({d.base_color.x, d.base_color.y, d.base_color.z}) < 0.25f);
    }
}

GIANT_TEST("road wear: a stomp clears the wear in its bowl and fits the rest to the ground; a stop brings it back") {
    Fixture f;
    GIANT_CHECK(f.run("create_terrain", {{"from", {0, 0}}, {"to", {255, 127}}, {"samples", 64}, {"height", 5}}).ok);
    world::Terrain& terrain = f.state.scene.terrain;
    world::GroundRecipe recipe;
    world::RecipeStep road;
    road.kind = world::RecipeStepKind::path;
    road.surface = world::PathSurface::road;
    road.wear = 1.0f;
    road.path = {{0.0, 40.0, 10.0f}, {250.0, 40.0, 10.0f}};
    recipe.steps = {road};
    const DVec3 camera{100.0, 0.0, 40.0};
    RoadWear wear;
    wear.set_budgets(true);
    wear.update(recipe, terrain, {}, {}, true, 1, 0, camera);
    const usize whole = wear.stats().decals;
    GIANT_CHECK(whole > 20);
    (void)wear.take_changed();
    // A crater over the road at x 100: what lies wholly in its bowl is cleared; the rest within
    // its reach fitted to the dented ground (the terrain changes made the tiles again).
    std::vector<CellCoord> dented;
    PhysicsState::DentMark d;
    d.dent.radius = 12.0;
    d.dent.depth = 3.0f;
    d.x = 100.0;
    d.z = 40.0;
    world::apply_dent(terrain, d.dent, d.x, d.z, dented);
    world::TerrainChanges changes;
    changes.tiles = dented;
    wear.update(recipe, terrain, changes, std::vector{d}, true, 1, 0, camera);
    const RoadWearStats after = wear.stats();
    GIANT_CHECK(after.cleared > 0 && after.decals == whole - after.cleared);
    GIANT_CHECK(!wear.take_changed().empty());
    for (i32 x = 0; x < 4; ++x) {
        if (const auto* decals = wear.on({x, 0})) {
            for (const render::Decal& w : *decals) {
                const double dx = w.position.x - d.x, dz = w.position.z - d.z;
                const double size = 0.5 * std::max(w.size.x, w.size.z);
                GIANT_CHECK(std::sqrt(dx * dx + dz * dz) > 12.0 - size - 1e-6); // (none wholly in the bowl)
                const double ground = terrain.height_at(w.position.x, w.position.z).value_or(-1e9);
                GIANT_CHECK(w.position.y - 0.5 * w.size.y < ground && w.position.y + 0.5 * w.size.y > ground);
            }
        }
    }
    // The ground made again later (another dent elsewhere, a frame on): the cleared stay cleared.
    changes.all = true;
    wear.update(recipe, terrain, changes, {}, true, 1, 0, camera);
    GIANT_CHECK(wear.stats().decals == after.decals);
    // A stop: whole again.
    wear.update(recipe, terrain, {}, {}, false, 1, 0, camera);
    GIANT_CHECK(wear.stats().cleared == 0 && wear.stats().decals == whole);
    // A new run clears the marks too.
    wear.update(recipe, terrain, {}, std::vector{d}, true, 2, 0, camera);
    GIANT_CHECK(wear.stats().cleared > 0);
    wear.update(recipe, terrain, {}, {}, true, 3, 0, camera);
    GIANT_CHECK(wear.stats().cleared == 0);
}

namespace {
// Every decal of every tile near the camera, in order.
std::vector<render::Decal> all_wear(const RoadWear& wear, i32 x0, i32 x1, i32 z0, i32 z1) {
    std::vector<render::Decal> out;
    for (i32 z = z0; z <= z1; ++z) {
        for (i32 x = x0; x <= x1; ++x) {
            if (const auto* d = wear.on({x, z})) out.insert(out.end(), d->begin(), d->end());
        }
    }
    return out;
}
bool same(const std::vector<render::Decal>& a, const std::vector<render::Decal>& b) {
    if (a.size() != b.size()) return false;
    for (usize i = 0; i < a.size(); ++i) {
        if (!(a[i].position == b[i].position && a[i].size == b[i].size && a[i].seed == b[i].seed &&
              a[i].shape == b[i].shape && a[i].depth == b[i].depth)) {
            return false;
        }
    }
    return true;
}
// Points round a decal's stamp outline (its corners, for a rectangle).
std::vector<DVec3> outline(const render::Decal& d, bool box = false) {
    std::vector<DVec3> out;
    const Vec3 along = rotate(d.rotation, Vec3{0.5f * d.size.x, 0.0f, 0.0f});
    const Vec3 across = rotate(d.rotation, Vec3{0.0f, 0.0f, 0.5f * d.size.z});
    for (int k = 0; k < 16; ++k) {
        double cu = std::cos(k * 0.3926990817), cv = std::sin(k * 0.3926990817);
        if (d.shape == render::DecalShape::rectangle) {
            const double most = std::max(std::abs(cu), std::abs(cv));
            cu /= most;
            cv /= most;
        }
        // (Cracks and splats lie within 0.91 of the box's half size.)
        const double in = d.shape == render::DecalShape::splat && !box ? 0.91 : 1.0;
        out.push_back({d.position.x + in * (cu * along.x + cv * across.x), 0.0, d.position.z + in * (cu * along.z + cv * across.z)});
    }
    return out;
}
} // namespace

GIANT_TEST("road wear: a path changed upstream wears as a fresh one does; every decal the same each time; on a bend, all on the surface") {
    Fixture f;
    GIANT_CHECK(f.run("create_terrain", {{"from", {0, 0}}, {"to", {511, 255}}, {"samples", 64}, {"height", 5}}).ok);
    const world::Terrain& terrain = f.state.scene.terrain;
    world::GroundRecipe recipe;
    world::RecipeStep road;
    road.kind = world::RecipeStepKind::path;
    road.surface = world::PathSurface::road;
    road.wear = 1.0f;
    road.edge = 0.0f;
    // A narrow road bending round (radius about 25 m), and a trail.
    road.path = {{10.0, 20.0, 6.0f}, {150.0, 20.0, 6.0f}, {175.0, 45.0, 6.0f}, {150.0, 70.0, 6.0f}, {10.0, 70.0, 6.0f}};
    world::RecipeStep trail = road;
    trail.surface = world::PathSurface::trail;
    trail.path = {{10.0, 150.0, 3.5f}, {200.0, 150.0, 3.5f}, {225.0, 175.0, 3.5f}, {200.0, 200.0, 3.5f}};
    recipe.steps = {road, trail};
    const DVec3 camera{120.0, 0.0, 100.0};
    RoadWear wear;
    wear.set_budgets(true);
    wear.update(recipe, terrain, {}, {}, false, 0, 0, camera);
    const std::vector<render::Decal> first = all_wear(wear, 0, 7, 0, 3);
    GIANT_CHECK(first.size() > 30);
    for (const render::Decal& d : first) {
        const bool on_road = d.position.z < 110.0;
        const world::SurfacedPath path = world::surfaced_paths(world::GroundRecipe{{on_road ? recipe.steps[0] : recipe.steps[1]}})[0];
        for (const DVec3& p : outline(d)) GIANT_CHECK(world::path_cover(path, p.x, p.z) > 0.97f);
    }
    // Built another way (from afar, a tile a frame): the same decals.
    RoadWear other;
    for (int frame = 0; frame < 400; ++frame) {
        other.update(recipe, terrain, {}, {}, false, 0, 0, frame < 200 ? DVec3{400.0, 0.0, 100.0} : camera);
    }
    GIANT_CHECK(same(all_wear(other, 0, 7, 0, 3), first));
    // The first point moved: every tile made as a fresh RoadWear makes it.
    recipe.steps[0].path[0].x = 0.0;
    wear.update(recipe, terrain, {}, {}, false, 0, 0, camera);
    RoadWear fresh;
    fresh.set_budgets(true);
    fresh.update(recipe, terrain, {}, {}, false, 0, 0, camera);
    GIANT_CHECK(same(all_wear(wear, 0, 7, 0, 3), all_wear(fresh, 0, 7, 0, 3)));
    GIANT_CHECK(!same(all_wear(wear, 0, 7, 0, 3), first));
    // A point in the middle moved: the tiles past it (their slots further along) as a fresh one.
    recipe.steps[0].path[1].x = 140.0;
    wear.update(recipe, terrain, {}, {}, false, 0, 0, camera);
    RoadWear fresh2;
    fresh2.set_budgets(true);
    fresh2.update(recipe, terrain, {}, {}, false, 0, 0, camera);
    GIANT_CHECK(same(all_wear(wear, 0, 7, 0, 3), all_wear(fresh2, 0, 7, 0, 3)));
    // Two roads from one point wear apart.
    world::RecipeStep branch = recipe.steps[0];
    branch.path = {{0.0, 20.0, 6.0f}, {150.0, 25.0, 6.0f}};
    world::RecipeStep straight = branch;
    straight.path[1].z = 15.0;
    RoadWear apart;
    apart.set_budgets(true);
    apart.update(world::GroundRecipe{{branch, straight}}, terrain, {}, {}, false, 0, 0, DVec3{30.0, 0.0, 20.0});
    const auto* near = apart.on({0, 0});
    GIANT_CHECK(near != nullptr);
    if (near != nullptr) {
        usize twins = 0;
        for (usize i = 0; i < near->size(); ++i) {
            for (usize j = i + 1; j < near->size(); ++j) twins += (*near)[i].seed == (*near)[j].seed ? 1u : 0u;
        }
        GIANT_CHECK(twins == 0);
    }
}

GIANT_TEST("road wear: a crowded tile is made over frames and shown whole; few cells drawn anew a frame; stale far tiles dropped") {
    Fixture f;
    GIANT_CHECK(f.run("create_terrain", {{"from", {0, 0}}, {"to", {1023, 127}}, {"samples", 64}, {"height", 5}}).ok);
    const world::Terrain& terrain = f.state.scene.terrain;
    world::GroundRecipe crowd;
    for (int i = 0; i < 64; ++i) {
        world::RecipeStep road;
        road.kind = world::RecipeStepKind::path;
        road.surface = world::PathSurface::road;
        road.wear = 1.0f;
        road.path = {{0.0, 2.0 + i * 0.9, 1.0f}, {60.0, 2.0 + i * 0.9 + 0.5, 1.0f}};
        crowd.steps.push_back(road);
    }
    RoadWear whole;
    whole.set_budgets(true);
    whole.update(crowd, terrain, {}, {}, false, 0, 0, DVec3{30.0, 0.0, 30.0});
    GIANT_CHECK(whole.on({0, 0}) != nullptr);
    const usize all = whole.on({0, 0})->size();
    RoadWear paced;
    int frames = 0;
    for (; frames < 1000 && paced.on({0, 0}) == nullptr; ++frames) {
        paced.update(crowd, terrain, {}, {}, false, 0, 0, DVec3{30.0, 0.0, 30.0});
    }
    GIANT_CHECK(frames > 1); // (over the budget at once: made over frames)
    GIANT_CHECK(paced.on({0, 0}) != nullptr && paced.on({0, 0})->size() == all); // (and shown whole)

    // One long worn road: a wear change draws at most a few cells anew a frame.
    world::GroundRecipe recipe;
    world::RecipeStep road = crowd.steps[0];
    road.path = {{0.0, 40.0, 8.0f}, {1020.0, 40.0, 8.0f}};
    recipe.steps = {road};
    const DVec3 camera{512.0, 0.0, 40.0};
    RoadWear wear;
    wear.set_budgets(true);
    wear.update(recipe, terrain, {}, {}, false, 0, 0, camera);
    (void)wear.take_changed();
    wear.set_budgets(false);
    recipe.steps[0].wear = 0.6f;
    usize most = 0, total = 0;
    for (int frame = 0; frame < 50; ++frame) {
        wear.update(recipe, terrain, {}, {}, false, 0, 0, camera);
        const usize n = wear.take_changed().size();
        most = std::max(most, n);
        total += n;
    }
    GIANT_CHECK(most <= RoadWear::k_cells_a_frame && total >= 8);
    // The road gone, the camera standing so tiles lie between the reach and the drop: none left.
    wear.update(recipe, terrain, {}, {}, false, 0, 0, DVec3{512.0 + 340.0, 0.0, 40.0});
    (void)wear.take_changed();
    recipe.steps.clear();
    for (int frame = 0; frame < 20; ++frame) {
        wear.update(recipe, terrain, {}, {}, false, 0, 0, DVec3{512.0 + 340.0, 0.0, 40.0});
        GIANT_CHECK(wear.take_changed().size() <= RoadWear::k_cells_a_frame); // (gone a few cells a frame)
    }
    GIANT_CHECK(wear.stats().decals == 0);
}

GIANT_TEST("road wear: a long footprint clears only the wear wholly inside its bowl") {
    Fixture f;
    GIANT_CHECK(f.run("create_terrain", {{"from", {0, 0}}, {"to", {255, 127}}, {"samples", 64}, {"height", 5}}).ok);
    world::Terrain& terrain = f.state.scene.terrain;
    world::RecipeStep road;
    road.kind = world::RecipeStepKind::path;
    road.surface = world::PathSurface::road;
    road.wear = 1.0f;
    road.path = {{0.0, 40.0, 12.0f}, {250.0, 40.0, 12.0f}};
    const world::GroundRecipe recipe{{road}};
    const DVec3 camera{100.0, 0.0, 40.0};
    RoadWear wear;
    wear.set_budgets(true);
    wear.update(recipe, terrain, {}, {}, true, 1, 0, camera);
    const std::vector<render::Decal> before = all_wear(wear, 0, 3, 0, 1);
    PhysicsState::DentMark d;
    d.dent.radius = 2.5;
    d.dent.depth = 0.3f;
    d.dent.stretch = 8.0f; // (40 m long, 5 m wide, along the road: holds some wear whatever the seed)
    d.x = 100.0;
    d.z = 40.0;
    std::vector<CellCoord> dented;
    world::apply_dent(terrain, d.dent, d.x, d.z, dented);
    world::TerrainChanges changes;
    changes.tiles = dented;
    wear.update(recipe, terrain, changes, std::vector{d}, true, 1, 0, camera);
    const std::vector<render::Decal> after = all_wear(wear, 0, 3, 0, 1);
    // (As the bowl test has it: the stamp's box's outline.)
    const auto in_bowl = [&](const render::Decal& w) {
        for (const DVec3& p : outline(w, true)) {
            const double a = (p.x - d.x) / 20.0, b = (p.z - d.z) / 2.5;
            if (a * a + b * b > 1.0 + 1e-6) return false;
        }
        return true;
    };
    usize inside = 0;
    for (const render::Decal& w : before) inside += in_bowl(w) ? 1u : 0u;
    GIANT_CHECK(inside > 0 && wear.stats().cleared == inside && after.size() + inside == before.size());
    for (const render::Decal& w : after) GIANT_CHECK(!in_bowl(w));
    // A tile not made yet when the dent landed (the camera away, back later): its wear in the
    // bowl left out too.
    RoadWear later;
    later.set_budgets(true);
    later.update(recipe, terrain, {}, {}, true, 1, 0, DVec3{1000.0, 0.0, 1000.0});
    later.update(recipe, terrain, changes, std::vector{d}, true, 1, 0, DVec3{1000.0, 0.0, 1000.0});
    later.update(recipe, terrain, {}, {}, true, 1, 0, camera);
    GIANT_CHECK(same(all_wear(later, 0, 3, 0, 1), after));
}

GIANT_TEST("road props: a road's rules stand kits along it by cell, one changed by hand stays changed, and only a path that differs is made again") {
    Fixture f;
    register_road_commands(f.commands, f.state);
    GIANT_CHECK(f.run("create_terrain", {{"from", {0, 0}}, {"to", {511, 127}}, {"samples", 64}, {"height", 5}}).ok);
    world::Kit pole;
    pole.name = "pole";
    pole.breakable = true;
    pole.pieces.emplace_back().name = "post";
    f.state.scene.kits.push_back(pole);
    const Json road = {{"kind", "path"}, {"surface", "road"},
                       {"path", Json::array({{{"x", 10}, {"z", 60}, {"width", 8}}, {{"x", 500}, {"z", 60}, {"width", 8}}})},
                       {"props", Json::array({{{"kit", "pole"}, {"spacing", 40}, {"offset", 2}, {"wires", true}},
                                              {{"kit", "sign"}, {"spacing", 120}, {"side", "left"}}})}};
    GIANT_CHECK(f.run("set_ground_recipe", {{"steps", Json::array({road})}}).ok);
    RoadProps props;
    const world::TerrainChanges none;
    props.update(f.state.scene.recipe, f.state.scene.terrain, none, false);
    RoadPropsStats s = props.stats();
    GIANT_CHECK(s.props >= 14 && s.wires >= 10 && s.cells >= 4 && s.makes == 2 && s.changed == 0); // (490 m: two chunks)
    GIANT_CHECK(!props.take_changed().empty());
    // Each stands in the cell that holds it, on the side its rule says, 2 m past the road's edge.
    usize seen = 0;
    for (i32 cx = 0; cx < 8; ++cx) {
        for (i32 cz = 0; cz < 2; ++cz) {
            std::vector<const RoadProp*> here;
            std::vector<const RoadPropWire*> wires;
            props.on({cx, cz}, here, wires);
            for (const RoadProp* p : here) {
                GIANT_CHECK(world::cell_of(DVec3{p->x, 0.0, p->z}) == (world::CellCoord{cx, cz}));
                if (props.kit_name(p->kit) == "pole") GIANT_CHECK(std::abs(std::abs(p->z - 60.0) - 6.0) < 0.05);
            }
            seen += here.size();
        }
    }
    GIANT_CHECK(seen == s.props);
    // Nothing differing: nothing made, nothing to draw again.
    props.update(f.state.scene.recipe, f.state.scene.terrain, none, false);
    GIANT_CHECK(props.stats().makes == 2 && props.take_changed().empty());
    // The list names a kit the scene lacks, and each prop by rule and slot.
    const ai::CommandResult list = f.run("get_road_props", {{"step", 0}, {"rule", 0}, {"limit", 3}});
    GIANT_CHECK(list.ok && list.value["count"] == s.props && list.value["wires"] == s.wires && list.value["props"].size() == 3 &&
                list.value["missing_kits"] == Json::array({"sign"}));
    if (!list.ok) return;
    const u32 slot = list.value["props"][1]["slot"].get<u32>();
    // One pole taken out by hand: gone, its two wires with it, and the change survives the path
    // growing (the rest made again around it).
    GIANT_CHECK(!f.run("change_road_prop", {{"step", 0}, {"rule", 0}, {"slot", 999999}, {"removed", true}}).ok);
    GIANT_CHECK(!f.run("change_road_prop", {{"step", 0}, {"rule", 0}, {"slot", slot}}).ok);
    GIANT_CHECK(!f.run("change_road_prop", {{"step", 0}, {"rule", 0}, {"slot", slot}, {"kit", "no such"}}).ok);
    GIANT_CHECK(f.run("change_road_prop", {{"step", 0}, {"rule", 0}, {"slot", slot}, {"removed", true}}).ok);
    props.update(f.state.scene.recipe, f.state.scene.terrain, none, false);
    GIANT_CHECK(props.stats().props == s.props - 1 && props.stats().wires == s.wires - 2 && props.stats().makes == 3); // (its chunk alone)
    GIANT_CHECK(f.run("undo").ok);
    props.update(f.state.scene.recipe, f.state.scene.terrain, none, false);
    GIANT_CHECK(props.stats().props == s.props);
    GIANT_CHECK(f.run("change_road_prop", {{"step", 0}, {"rule", 0}, {"slot", slot}, {"dz", 3.0}, {"turn", 0.5}}).ok);
    props.update(f.state.scene.recipe, f.state.scene.terrain, none, false);
    GIANT_CHECK(props.stats().props == s.props && props.stats().changed == 1);
    bool moved = false;
    for (const RoadProp& p : props.of_step(0)) {
        if (p.rule == 0 && p.slot == slot) moved = p.changed && std::abs(std::abs(p.z - 60.0) - 6.0) > 2.9;
    }
    GIANT_CHECK(moved);
    GIANT_CHECK(f.run("change_road_prop", {{"step", 0}, {"rule", 0}, {"slot", slot}, {"reset", true}}).ok);
    props.update(f.state.scene.recipe, f.state.scene.terrain, none, false);
    GIANT_CHECK(props.stats().changed == 0);
    // The ground changed under some: only their cells are drawn again, nothing made (no rule reads the ground).
    props.take_changed();
    const u64 makes = props.stats().makes;
    world::TerrainChanges dug;
    dug.tiles = {{3, 1}, {40, 40}}; // (the poles stand at z 66: row 1)
    props.update(f.state.scene.recipe, f.state.scene.terrain, dug, true);
    const std::vector<world::CellCoord> again = props.take_changed();
    // (And the cell before it: the wire from there ends on the ground dug.)
    const auto redrawn = [&](world::CellCoord c) { return std::find(again.begin(), again.end(), c) != again.end(); };
    GIANT_CHECK(again.size() == 2 && redrawn({3, 1}) && redrawn({2, 1}) && props.stats().makes == makes);
    // Kits: asked whether any prop stands one of those changed.
    const std::vector<std::string> poles{"pole"}, others{"house"};
    GIANT_CHECK(props.uses(poles) && !props.uses(others));
    // The rules gone: nothing stands.
    GIANT_CHECK(f.run("set_ground_recipe", {{"steps", Json::array()}}).ok);
    props.update(f.state.scene.recipe, f.state.scene.terrain, none, false);
    GIANT_CHECK(props.stats().props == 0 && props.stats().cells == 0 && !props.take_changed().empty());
}

GIANT_TEST("road props: dress_road stands a ready-made roadside, keeps a kit the scene has, and the pen's roads come dressed") {
    Fixture f;
    register_road_commands(f.commands, f.state);
    GIANT_CHECK(f.run("create_terrain", {{"from", {0, 0}}, {"to", {511, 255}}, {"samples", 64}, {"height", 5}}).ok);
    world::Kit own; // the scene's own power pole: used as it is
    own.name = "roadside power pole";
    own.pieces.emplace_back().name = "my pole";
    f.state.scene.kits.push_back(own);
    PathDrawSettings& pen = f.state.path_draw;
    pen.surface = world::PathSurface::road;
    pen.width = 7.0f;
    pen.points = {{20.0, 60.0}, {250.0, 60.0}, {300.0, 90.0}, {310.0, 230.0}};
    GIANT_CHECK(finish_path_draw(f.state, f.commands) && pen.error.empty());
    GIANT_CHECK(f.state.scene.recipe.steps.size() == 1 && f.state.scene.recipe.steps[0].props.size() == 4);
    GIANT_CHECK(f.state.scene.find_kit("roadside power pole")->pieces.size() == 1); // (not replaced)
    for (const world::RoadPropRule& r : f.state.scene.recipe.steps[0].props) GIANT_CHECK(f.state.scene.find_kit(r.kit) != nullptr);
    const ai::CommandResult list = f.run("get_road_props", {{"step", 0}});
    GIANT_CHECK(list.ok && list.value["missing_kits"].empty() && list.value["wires"].get<int>() >= 12);
    // Its bend is guarded, its straight is not.
    if (list.ok) GIANT_CHECK(list.value["rules"][1]["kit"] == "roadside guard rail" && list.value["rules"][1]["count"].get<int>() > 5 &&
                             list.value["rules"][1]["count"].get<int>() < 120);
    // One undo takes the roadside off (its new kits too), the road stays.
    GIANT_CHECK(f.run("undo").ok);
    GIANT_CHECK(f.state.scene.recipe.steps.size() == 1 && f.state.scene.recipe.steps[0].props.empty() && f.state.scene.kits.size() == 1);
    // Every style: its rules pass, its kits are made, valid and break; "none" clears.
    for (const char* style : {"country", "town", "highway", "trail"}) {
        const ai::CommandResult r = f.run("dress_road", {{"step", 0}, {"style", style}});
        GIANT_CHECK(r.ok && r.value["count"].get<int>() > 0);
        for (const world::RoadPropRule& rule : f.state.scene.recipe.steps[0].props) {
            const world::Kit* kit = f.state.scene.find_kit(rule.kit);
            GIANT_CHECK(kit != nullptr && !kit->pieces.empty() && (kit->breakable || kit->pieces[0].name == "my pole"));
        }
    }
    world::Scene back;
    GIANT_CHECK(!world::load_scene(world::save_scene(f.state.scene), back).has_value());
    GIANT_CHECK(back.kits == f.state.scene.kits && back.recipe.steps[0].props == f.state.scene.recipe.steps[0].props);
    GIANT_CHECK(f.run("dress_road", {{"step", 0}, {"style", "none"}}).ok && f.state.scene.recipe.steps[0].props.empty());
    GIANT_CHECK(!f.run("dress_road", {{"step", 3}}).ok);
    // Its speed is on its signs; a kit standing along a road is not deleted from under it.
    GIANT_CHECK(f.run("dress_road", {{"step", 0}, {"style", "country"}, {"speed", 98}}).ok);
    GIANT_CHECK(f.state.scene.find_kit("roadside speed sign 100") != nullptr);
    GIANT_CHECK(!f.run("delete_kit", {{"name", "roadside speed sign 100"}}).ok);
    // A change outlives its place, and is dropped still; one taken away is listed.
    GIANT_CHECK(f.run("change_road_prop", {{"step", 0}, {"rule", 0}, {"slot", 5}, {"removed", true}}).ok);
    const ai::CommandResult gone = f.run("get_road_props", {{"step", 0}});
    GIANT_CHECK(gone.ok && gone.value["removed"].size() == 1 && gone.value["removed"][0]["slot"] == 5);
    f.state.scene.recipe.steps[0].path = {{20.0, 60.0, 7.0f}, {60.0, 60.0, 7.0f}};
    GIANT_CHECK(f.run("change_road_prop", {{"step", 0}, {"rule", 0}, {"slot", 5}, {"reset", true}}).ok);
    GIANT_CHECK(f.state.scene.recipe.steps[0].prop_changes.empty());
}

GIANT_TEST("road props: rails at a drop stand when its ground comes in, playing too; a dent makes none until the run is over; ground coming in makes only the chunks on it") {
    world::GroundRecipe recipe;
    world::RecipeStep road;
    road.kind = world::RecipeStepKind::path;
    road.surface = world::PathSurface::road;
    road.path = {{10.0, 32.0, 8.0f}, {20000.0, 32.0, 8.0f}};
    world::RoadPropRule rail;
    rail.kit = "rail";
    rail.placing = world::RoadPropPlacing::drops;
    rail.side = world::RoadPropSide::both;
    rail.spacing = 2.0f;
    rail.lead = 0.0f;
    road.props = {rail};
    recipe.steps = {road};
    world::Terrain terrain;
    GIANT_CHECK(terrain.set_samples(16));
    // Flat but for a cliff south of the road (z 40 on; a sample every 4 m) in cell (30, 0).
    const auto tile = [&](i32 x, bool cliff) {
        std::vector<float> h(16 * 16, 5.0f);
        for (usize j = 0; j < 16 && cliff; ++j) {
            for (usize i = 0; i < 16; ++i) h[j * 16 + i] = j >= 10 ? -5.0f : 5.0f;
        }
        terrain.set({x, 0}, h);
    };
    for (i32 x = 0; x < 10; ++x) tile(x, false);
    RoadProps props;
    const world::TerrainChanges none;
    props.update(recipe, terrain, none, false);
    GIANT_CHECK(props.stats().props == 0 && props.stats().waiting == 0);
    const u64 made = props.stats().makes;
    // The cliff's tile streams in while playing: its rails stand, and few chunks were made.
    tile(30, true);
    world::TerrainChanges in;
    in.tiles = {{30, 0}};
    props.update(recipe, terrain, in, true);
    const u64 rails = props.stats().props;
    GIANT_CHECK(rails >= 25 && rails <= 34 && props.stats().makes - made <= 2);
    // A stomp digs beside the road elsewhere: nothing until the run is over.
    tile(5, true);
    world::TerrainChanges dent;
    dent.tiles = {{5, 0}};
    props.update(recipe, terrain, dent, true);
    GIANT_CHECK(props.stats().props == rails);
    props.update(recipe, terrain, none, false);
    GIANT_CHECK(props.stats().props > rails + 20);
    // Within a budget a frame makes at least one chunk and leaves the rest waiting; all come.
    recipe.steps[0].props[0].drop = 1.0f;
    props.update(recipe, terrain, none, false, {}, 1e-6);
    recipe.steps[0].props[0].drop = 3.0f;
    usize updates = 0;
    do {
        props.update(recipe, terrain, none, false, {}, 1e-6);
    } while (props.stats().waiting > 0 && ++updates < 1000);
    GIANT_CHECK(props.stats().waiting == 0 && props.stats().props > rails + 20);
    // Another road laid across makes only the chunks it passes again.
    const u64 before = props.stats().makes;
    world::RecipeStep across = road;
    across.props.clear();
    across.path = {{1950.0, -100.0, 8.0f}, {1950.0, 200.0, 8.0f}};
    recipe.steps.push_back(across);
    props.update(recipe, terrain, none, false);
    GIANT_CHECK(props.stats().makes - before <= 2 && props.stats().props < rails * 2);
    // Its paint alone makes nothing.
    recipe.steps[1].layer = 2;
    const u64 again = props.stats().makes;
    props.update(recipe, terrain, none, false);
    GIANT_CHECK(props.stats().makes == again);
}

namespace {

// A flat ground with one road over it, dressed: poles every 40 m, rails on its bend.
struct RoadFixture : Fixture {
    RoadProps props;
    RoadFixture() {
        register_road_commands(commands, state);
        register_road_edit_commands(commands, state);
        GIANT_CHECK(run("create_terrain", {{"from", {0, 0}}, {"to", {511, 255}}, {"samples", 64}, {"height", 5}}).ok);
        const Json path = {{{"x", 10}, {"z", 60}, {"width", 7}}, {{"x", 200}, {"z", 60}, {"width", 7}}, {{"x", 480}, {"z", 60}, {"width", 7}}};
        const ai::CommandResult r = run("set_ground_recipe", {{"steps", {{{"kind", "path"}, {"name", "main"}, {"surface", "road"}, {"falloff", 6}, {"path", path}}}}});
        GIANT_CHECK(r.ok);
        GIANT_CHECK(run("dress_road", {{"step", 0}, {"style", "country"}}).ok);
        stand();
    }
    void stand() { props.update(state.scene.recipe, state.scene.terrain, {}, false); }
    const world::RecipeStep& road() const { return state.scene.recipe.steps[0]; }
    std::vector<RoadProp> poles() const {
        std::vector<RoadProp> out = props.of_step(0);
        std::erase_if(out, [](const RoadProp& p) { return p.rule != 0; });
        return out;
    }
};

bool near(float a, float b, float tolerance = 1e-4f) { return std::fabs(a - b) <= tolerance; }

Ray down_at(double x, double z) { return {{x, 60.0, z}, {0.0f, -1.0f, 0.0f}}; }

} // namespace

GIANT_TEST("set_path: only the settings named change, null puts one back, refused as a recipe is, one undo step") {
    RoadFixture f;
    const world::RecipeStep before = f.road();
    GIANT_CHECK(f.run("set_path", {{"name", "main"}, {"wear", 0.6}, {"road", {{"puddles", 1.5}, {"roughness", 0.4}}}}).ok);
    GIANT_CHECK(near(f.road().wear, 0.6f) && near(f.road().road_puddles, 1.5f) && near(f.road().road_roughness, 0.4f));
    GIANT_CHECK(f.road().path == before.path && f.road().props == before.props && f.road().road_color == before.road_color);
    GIANT_CHECK(f.run("set_path", {{"step", 0}, {"road", {{"puddles", nullptr}}}}).ok);
    GIANT_CHECK(f.road().road_puddles == 1.0f && near(f.road().road_roughness, 0.4f)); // (its default; the rest kept)
    GIANT_CHECK(f.run("undo").ok && near(f.road().road_puddles, 1.5f));
    GIANT_CHECK(f.run("undo").ok && f.road() == before);
    // What a road's roughness image comes to when dry: a number, 0 for the image as it is, null automatic again.
    GIANT_CHECK(before.road_dry_roughness == -1.0f);
    GIANT_CHECK(f.run("set_path", {{"step", 0}, {"road", {{"dry_roughness", 0.6}}}}).ok && near(f.road().road_dry_roughness, 0.6f));
    GIANT_CHECK(f.run("set_path", {{"step", 0}, {"road", {{"dry_roughness", 0}}}}).ok && f.road().road_dry_roughness == 0.0f);
    GIANT_CHECK(!f.run("set_path", {{"step", 0}, {"road", {{"dry_roughness", 1.5}}}}).ok && f.road().road_dry_roughness == 0.0f);
    GIANT_CHECK(f.run("set_path", {{"step", 0}, {"road", {{"dry_roughness", nullptr}}}}).ok && f.road().road_dry_roughness == -1.0f);
    GIANT_CHECK(!f.run("set_path", {{"step", 0}, {"wear", 7}}).ok);
    GIANT_CHECK(!f.run("set_path", {{"step", 0}, {"kind", "river"}}).ok);
    GIANT_CHECK(!f.run("set_path", {{"step", 0}}).ok);
    GIANT_CHECK(!f.run("set_path", {{"step", 3}, {"wear", 0.1}}).ok);
    GIANT_CHECK(!f.run("set_path", {{"name", "none such"}, {"wear", 0.1}}).ok && !f.run("set_path", {{"name", ""}, {"wear", 0.1}}).ok);
    GIANT_CHECK(f.road() == before);
    // A plain path stands no props.
    GIANT_CHECK(f.run("set_path", {{"step", 0}, {"surface", "plain"}}).ok && f.road().props.empty());
    // Baked stretches stay with it, and with the others when a path before it goes.
    GIANT_CHECK(f.run("undo").ok && f.run("set_path", {{"step", 0}, {"wear", 0.8}}).ok);
    GIANT_CHECK(f.run("bake_path", {{"step", 0}, {"mode", "next"}, {"length", 64}}).ok);
    const world::BakedStretches baked = f.road().baked;
    GIANT_CHECK(!baked.empty() && f.run("set_path", {{"step", 0}, {"new_name", "old road"}}).ok);
    GIANT_CHECK(f.road().baked == baked && f.road().name == "old road");
}

GIANT_TEST("change_path_point: a point moved, added, taken out; the ground follows; remove_path puts it back") {
    RoadFixture f;
    const auto ground = [&f](double x, double z) { return f.state.scene.terrain.height_at(x, z).value(); };
    GIANT_CHECK(f.run("change_path_point", {{"step", 0}, {"point", 1}, {"x", 200}, {"z", 120}}).ok);
    GIANT_CHECK(f.road().path.size() == 3 && f.road().path[1].z == 120.0 && f.road().path[1].width == 7.0f);
    // (A trail's worn dip: there now, and where the road lay no more.)
    GIANT_CHECK(f.run("set_path", {{"step", 0}, {"surface", "trail"}, {"dip", 0.3}}).ok);
    GIANT_CHECK(ground(200.0, 120.0) < 4.8 && ground(200.0, 60.0) > 4.99);
    const ai::CommandResult added = f.run("change_path_point", {{"step", 0}, {"do", "add"}, {"point", 3}, {"x", 490}, {"z", 200}});
    GIANT_CHECK(added.ok && added.value["points"] == 4 && f.road().path[3].z == 200.0 && f.road().path[3].width == 7.0f);
    GIANT_CHECK(f.run("change_path_point", {{"step", 0}, {"do", "add"}, {"point", 0}, {"x", 5}, {"z", 40}, {"width", 5}}).ok);
    GIANT_CHECK(f.road().path[0].width == 5.0f && f.road().path[1].x == 10.0);
    GIANT_CHECK(f.run("change_path_point", {{"step", 0}, {"point", 2}, {"width", 9}}).ok && f.road().path[2].width == 9.0f);
    for (int i = 0; i < 3; ++i) GIANT_CHECK(f.run("change_path_point", {{"step", 0}, {"do", "remove"}, {"point", 0}}).ok);
    GIANT_CHECK(!f.run("change_path_point", {{"step", 0}, {"do", "remove"}, {"point", 0}}).ok);
    GIANT_CHECK(!f.run("change_path_point", {{"step", 0}, {"point", 2}, {"x", 1}, {"z", 1}}).ok);
    GIANT_CHECK(!f.run("change_path_point", {{"step", 0}, {"point", 1}, {"x", 1}}).ok);
    GIANT_CHECK(!f.run("change_path_point", {{"step", 0}, {"point", 1}}).ok);
    GIANT_CHECK(f.run("remove_path", {{"step", 0}}).ok && f.state.scene.recipe.steps.empty());
    for (const double x : {60.0, 200.0, 400.0}) GIANT_CHECK(near(static_cast<float>(ground(x, 120.0)), 5.0f, 1e-3f));
    GIANT_CHECK(f.run("undo").ok && f.road().path.size() == 2 && !f.road().props.empty());
}

GIANT_TEST("props changed by hand stay with the props nearest where they were when a road's line changes") {
    RoadFixture f;
    std::vector<RoadProp> poles = f.poles();
    GIANT_CHECK(poles.size() >= 8);
    const RoadProp out = poles[poles.size() - 2], moved = poles[2];
    GIANT_CHECK(f.run("change_road_prop", {{"step", 0}, {"rule", 0}, {"slot", out.slot}, {"removed", true}}).ok);
    GIANT_CHECK(f.run("change_road_prop", {{"step", 0}, {"rule", 0}, {"slot", moved.slot}, {"turn", 0.5}}).ok);
    // The road is made to begin 80 m further back... its slots count from there now.
    GIANT_CHECK(f.run("change_path_point", {{"step", 0}, {"do", "add"}, {"point", 0}, {"x", 10}, {"z", 150}}).ok);
    GIANT_CHECK(f.road().prop_changes.size() == 2);
    f.stand();
    // The gap is still where it was: nothing stands within 12 m, and the poles beside it do.
    double nearest = 1e9;
    for (const RoadProp& p : f.poles()) nearest = std::min(nearest, std::hypot(p.x - out.x, p.z - out.z));
    GIANT_CHECK(nearest > 12.0);
    usize turned = 0;
    for (const RoadProp& p : f.poles()) {
        if (!p.changed) continue;
        ++turned;
        GIANT_CHECK(std::hypot(p.x - moved.x, p.z - moved.z) <= 20.5);
    }
    GIANT_CHECK(turned == 1);
    // One undo brings the road and the changes back as they were.
    GIANT_CHECK(f.run("undo").ok && f.road().prop_changes.size() == 2 && f.road().prop_changes[0].slot == out.slot);
    // A road moved far away has none of its old props: their changes go.
    GIANT_CHECK(f.run("set_path", {{"step", 0}, {"path", {{{"x", 10}, {"z", 240}, {"width", 7}}, {{"x", 480}, {"z", 240}, {"width", 7}}}}}).ok);
    GIANT_CHECK(f.road().prop_changes.empty() && !f.road().props.empty());
}

GIANT_TEST("props changed by hand follow their rule when the rules change, and stay where the ground that made them is not loaded") {
    const auto gap = [](u32 rule, u32 slot) {
        world::RoadPropChange c;
        c.rule = rule;
        c.slot = slot;
        c.removed = true;
        return c;
    };
    RoadFixture f;
    const u32 out = f.poles()[4].slot;
    GIANT_CHECK(f.run("change_road_prop", {{"step", 0}, {"rule", 0}, {"slot", out}, {"removed", true}}).ok);
    // Another rule put before the poles', then the poles' own offset changed: the gap is the poles' still.
    const auto rules = [&f] { return Json::parse(world::save_ground_recipe(f.state.scene.recipe))[0]["props"]; };
    Json list = rules();
    const std::string kit = list[0]["kit"];
    list.insert(list.begin(), Json{{"kit", kit}, {"placing", "spaced"}, {"spacing", 100}, {"side", "left"}});
    GIANT_CHECK(f.run("set_path", {{"step", 0}, {"props", list}}).ok);
    GIANT_CHECK(f.road().prop_changes == std::vector<world::RoadPropChange>{gap(1, out)});
    list = rules();
    list[1]["offset"] = 3.0;
    GIANT_CHECK(f.run("set_path", {{"step", 0}, {"props", list}}).ok);
    GIANT_CHECK(f.road().prop_changes == std::vector<world::RoadPropChange>{gap(1, out)});
    // Its rule taken out: its changes go too, and are not another rule's.
    list.erase(1);
    GIANT_CHECK(f.run("set_path", {{"step", 0}, {"props", list}}).ok && f.road().prop_changes.empty());

    // Rails at a drop on ground that is not there: their change is kept through a change of the line.
    world::RecipeStep was;
    was.kind = world::RecipeStepKind::path;
    was.surface = world::PathSurface::road;
    was.path = {{0.0, 0.0, 6.0f}, {300.0, 0.0, 6.0f}};
    world::RoadPropRule rail;
    rail.kit = "Rail";
    rail.placing = world::RoadPropPlacing::drops;
    rail.spacing = 4.0f;
    was.props = {rail};
    was.prop_changes = {gap(0, 21)};
    world::RecipeStep now = was;
    now.path[1].z = 5.0;
    GIANT_CHECK(carry_prop_changes(was, now, world::Terrain{}) == was.prop_changes);
}

GIANT_TEST("a prop put back where its rule has it is automatic again, beside a road that crosses too; a drag of a look keeps one undo step") {
    RoadFixture f;
    // A road across the poles' line, over the place of one of them: that one stands aside.
    const RoadProp near_cross = f.poles()[3];
    Json steps = kept_steps_json(f.state.scene.recipe);
    steps.push_back({{"kind", "path"}, {"name", "cross"}, {"surface", "road"},
                     {"path", {{{"x", near_cross.x}, {"z", 5}, {"width", 8}}, {{"x", near_cross.x}, {"z", 200}, {"width", 8}}}}});
    GIANT_CHECK(f.run("set_ground_recipe", {{"steps", steps}}).ok);
    f.stand();
    const auto pole = [&](u32 slot) -> std::optional<RoadProp> {
        for (const RoadProp& p : f.poles()) {
            if (p.slot == slot) return p;
        }
        return std::nullopt;
    };
    const std::optional<RoadProp> aside = pole(near_cross.slot);
    GIANT_CHECK(aside && std::fabs(aside->x - near_cross.x) > 4.0);
    // What stands there by the recipe alone is what is drawn, for every one of them.
    for (const RoadProp& p : f.props.of_step(0)) {
        const std::optional<world::RoadPropPlace> stands = road_prop_stands(f.state.scene, 0, p.rule, p.slot);
        GIANT_CHECK(stands && std::hypot(stands->x - p.x, stands->z - p.z) < 1e-3 && near(stands->yaw, p.yaw, 1e-3f));
    }
    const std::string name = road_prop_name("main", 0, near_cross.slot);
    GIANT_CHECK(f.run("place_road_prop", {{"prop", name}, {"position", {aside->x + 2.0, 0, aside->z + 1.0}}}).ok);
    f.stand();
    GIANT_CHECK(near(static_cast<float>(pole(near_cross.slot)->x - aside->x), 2.0f, 1e-3f));
    GIANT_CHECK(f.road().prop_changes.size() == 1);
    GIANT_CHECK(f.run("place_road_prop", {{"prop", name}, {"position", {aside->x, 0, aside->z}}}).ok && f.road().prop_changes.empty());
    // One taken out has no place until it is put somewhere.
    GIANT_CHECK(f.run("remove_road_prop", {{"prop", name}}).ok && !road_prop_stands(f.state.scene, 0, 0, near_cross.slot));
    // A look dragged: one undo step, the road as it was after it, redone as it ended.
    const world::RecipeStep before = f.road();
    for (int i = 1; i <= 200; ++i) GIANT_CHECK(f.commands.execute("set_path", {{"name", "main"}, {"wear", 0.004 * i}}, {91, true}).ok);
    GIANT_CHECK(near(f.road().wear, 0.8f) && f.road().prop_changes == before.prop_changes);
    GIANT_CHECK(f.run("undo").ok && f.road() == before);
    GIANT_CHECK(f.run("redo").ok && near(f.road().wear, 0.8f));
    GIANT_CHECK(f.run("undo").ok && f.road() == before);
}

GIANT_TEST("roads given no name keep the one they go by when others are taken out; the longest names still get their number") {
    Fixture f;
    register_road_commands(f.commands, f.state);
    register_road_edit_commands(f.commands, f.state);
    Json steps = Json::array();
    for (int i = 0; i < 4; ++i) {
        steps.push_back({{"kind", "path"}, {"surface", "road"}, {"path", {{{"x", 0}, {"z", 50 * i}, {"width", 6}}, {{"x", 200}, {"z", 50 * i}, {"width", 6}}}}});
    }
    std::string longest; // 128 bytes, a letter of two bytes across the place it is cut at
    while (longest.size() < world::k_max_recipe_name) longest += "\xc3\xa9";
    steps[2]["name"] = steps[3]["name"] = longest;
    GIANT_CHECK(f.run("set_ground_recipe", {{"steps", steps}}).ok);
    const std::vector<std::string> names = path_names(f.state.scene.recipe);
    GIANT_CHECK(names[0] == "Road 1" && names[1] == "Road 2" && names[2] == longest);
    GIANT_CHECK(names[3].size() <= world::k_max_recipe_name && names[3] != longest && names[3].ends_with("\xc3\xa9 2"));
    // What they are called is what they are told by, and stays theirs.
    const ai::CommandResult told = f.run("get_ground_recipe");
    for (usize i = 0; i < 4; ++i) GIANT_CHECK(told.value["steps"][i]["name"] == names[i]);
    GIANT_CHECK(f.run("set_path", {{"name", names[3]}, {"wear", 0.25}}).ok && f.state.scene.recipe.steps[3].name == names[3]);
    GIANT_CHECK(f.run("remove_path", {{"name", "Road 1"}}).ok);
    GIANT_CHECK((path_names(f.state.scene.recipe) == std::vector<std::string>{names[1], names[2], names[3]}));
    GIANT_CHECK(f.run("change_path_point", {{"name", "Road 2"}, {"point", 1}, {"x", 210}, {"z", 60}}).ok);
    // The props of one: each by its name, as place_road_prop takes it.
    world::Kit post;
    post.name = "Post";
    post.pieces.emplace_back().name = "post";
    f.state.scene.kits.push_back(post);
    GIANT_CHECK(f.run("set_path", {{"name", "Road 2"}, {"props", {{{"kit", "Post"}, {"placing", "spaced"}, {"spacing", 40}}}}}).ok);
    const ai::CommandResult props = f.run("get_road_props", {{"name", "Road 2"}});
    GIANT_CHECK(props.ok && props.value["props"].size() > 2);
    if (props.ok && props.value["props"].size() > 2) {
        const Json& one = props.value["props"][2];
        GIANT_CHECK(one["yaw"].is_number());
        GIANT_CHECK(f.run("place_road_prop", {{"prop", one["name"]}, {"yaw", one["yaw"].get<double>() + 10.0}}).ok);
        const Json again = f.run("get_road_props", {{"name", "Road 2"}}).value["props"][2];
        GIANT_CHECK(near(std::remainder(again["yaw"].get<float>() - one["yaw"].get<float>() - 10.0f, 360.0f), 0.0f, 0.01f));
    }
}

GIANT_TEST("roads under the pointer: the road, the nearer of two, a prop beside it") {
    RoadFixture f;
    PathPicker picker;
    const std::optional<PathHit> on = picker.pick(f.state.scene, down_at(120.0, 62.0));
    GIANT_CHECK(on && on->step == 0 && near(static_cast<float>(on->aside), 2.0f, 0.05f) && near(static_cast<float>(on->along), 110.0f, 1.0f));
    GIANT_CHECK(!picker.pick(f.state.scene, down_at(120.0, 70.0)));
    GIANT_CHECK(!picker.pick(f.state.scene, {{120.0, 60.0, 62.0}, {0.0f, 1.0f, 0.0f}}));
    // A trail beside it, wide enough to lie under its edge: the one whose middle is nearer.
    Json steps = Json::parse(world::save_ground_recipe(f.state.scene.recipe));
    steps.push_back({{"kind", "path"}, {"surface", "trail"}, {"path", {{{"x", 10}, {"z", 65}, {"width", 5}}, {{"x", 480}, {"z", 65}, {"width", 5}}}}});
    GIANT_CHECK(f.run("set_ground_recipe", {{"steps", steps}}).ok);
    GIANT_CHECK(picker.pick(f.state.scene, down_at(120.0, 63.2))->step == 1 && picker.pick(f.state.scene, down_at(120.0, 61.0))->step == 0);
    GIANT_CHECK(f.run("set_path", {{"step", 1}, {"enabled", false}}).ok);
    GIANT_CHECK(picker.pick(f.state.scene, down_at(120.0, 63.2))->step == 0);
    // A pole, from the side; past it, and behind a hill of ground, nothing.
    f.stand();
    const RoadProp pole = f.poles()[3];
    const double y = f.state.scene.terrain.height_at(pole.x, pole.z).value() + 3.0;
    const std::optional<RoadPropHit> hit = pick_road_prop(f.state.scene, nullptr, f.props, {{pole.x, y, pole.z + 30.0}, {0.0f, 0.0f, -1.0f}});
    GIANT_CHECK(hit && hit->step == 0 && hit->rule == pole.rule && hit->slot == pole.slot && std::fabs(hit->distance - 30.0) < 1.0);
    GIANT_CHECK(!pick_road_prop(f.state.scene, nullptr, f.props, {{pole.x + 8.0, y, pole.z + 30.0}, {0.0f, 0.0f, -1.0f}}));
    GIANT_CHECK(!pick_road_prop(f.state.scene, nullptr, f.props, {{pole.x, y, pole.z + 30.0}, {0.0f, 0.0f, 1.0f}}));
}

GIANT_TEST("a road's look changed among many long roads takes that road's work, not the recipe's") {
    Fixture f;
    register_road_edit_commands(f.commands, f.state);
    world::GroundRecipe& recipe = f.state.scene.recipe;
    for (int r = 0; r < 60; ++r) {
        world::RecipeStep s;
        s.kind = world::RecipeStepKind::path;
        s.surface = world::PathSurface::road;
        for (int i = 0; i < 200; ++i) s.path.push_back({i * 40.0, r * 50.0 + 10.0 * std::sin(i * 0.3), 7.0f});
        recipe.steps.push_back(std::move(s));
    }
    const auto start = std::chrono::steady_clock::now();
    for (int i = 0; i < 20; ++i) {
        const ai::CommandResult r = f.commands.execute("set_path", {{"step", 57}, {"road", {{"roughness", 0.3 + 0.01 * i}}}}, {5, true});
        if (!r.ok) log_warning("test", r.error);
        GIANT_CHECK(r.ok);
    }
    const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count() / 20.0;
    // (Its own text only: the whole recipe's, written and read, is over a hundred times that. Far over the 1 ms it takes.)
    const auto whole = std::chrono::steady_clock::now();
    world::GroundRecipe again;
    GIANT_CHECK(!world::load_ground_recipe(world::save_ground_recipe(recipe), again).has_value());
    const double whole_ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - whole).count();
    GIANT_CHECK(ms < 0.5 * whole_ms);
    log_info("test", "a road's look among 60 roads of 200 points: " + std::to_string(ms) + " ms a change");
    GIANT_CHECK(near(recipe.steps[57].road_roughness, 0.49f) && recipe.steps[56].road_roughness == 0.75f);
    GIANT_CHECK(f.run("undo").ok && recipe.steps[57].road_roughness == 0.75f); // (one drag, one step)
    // Asking what is under the pointer each frame: the lines are kept.
    GIANT_CHECK(f.run("create_terrain", {{"from", {0, 0}}, {"to", {255, 255}}, {"samples", 64}, {"height", 5}}).ok);
    PathPicker picker;
    const auto first = std::chrono::steady_clock::now();
    GIANT_CHECK(picker.pick(f.state.scene, down_at(100.0, 105.0)).has_value());
    const double first_ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - first).count();
    const auto then = std::chrono::steady_clock::now();
    for (int i = 0; i < 100; ++i) (void)picker.pick(f.state.scene, down_at(100.0 + i, 105.0));
    const double pick_ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - then).count() / 100.0;
    GIANT_CHECK(pick_ms < 0.5 * first_ms); // (the first one laid the lines)
    log_info("test", "the road under the pointer among them: " + std::to_string(pick_ms) + " ms");
}

GIANT_TEST("paths are called by names no two share, whatever the recipe says") {
    Fixture f;
    register_road_commands(f.commands, f.state);
    register_road_edit_commands(f.commands, f.state);
    world::GroundRecipe& recipe = f.state.scene.recipe;
    const auto lay = [&recipe](const char* name, world::PathSurface surface, world::RecipeStepKind kind = world::RecipeStepKind::path) {
        world::RecipeStep s;
        s.kind = kind;
        s.name = name;
        s.surface = surface;
        const double z = 50.0 * static_cast<double>(recipe.steps.size());
        s.path = {{0.0, z, 6.0f}, {100.0, z, 6.0f}};
        recipe.steps.push_back(std::move(s));
    };
    using world::PathSurface;
    lay("", PathSurface::road);
    lay("High Street", PathSurface::road);
    lay("High Street", PathSurface::road);
    lay("High Street", PathSurface::plain, world::RecipeStepKind::river);
    lay("Road 1", PathSurface::road);
    lay("", PathSurface::trail);
    lay("High Street 2", PathSurface::road);
    const std::vector<std::string> names = path_names(recipe);
    GIANT_CHECK((names == std::vector<std::string>{"Road 2", "High Street", "High Street 3", "", "Road 1", "Trail 1", "High Street 2"}));
    GIANT_CHECK(new_path_name(recipe, PathSurface::road) == "Road 3" && new_path_name(recipe, PathSurface::plain) == "Path 1");
    // Each is found by it; one renamed keeps the others' names theirs.
    GIANT_CHECK(f.run("set_path", {{"name", "High Street 3"}, {"wear", 0.5}}).ok && recipe.steps[2].wear == 0.5f);
    GIANT_CHECK(!f.run("set_path", {{"name", "Road 2"}, {"new_name", "High Street 3"}}).ok);
    GIANT_CHECK(f.run("set_path", {{"name", "Road 2"}, {"new_name", "Mill Lane"}}).ok && recipe.steps[0].name == "Mill Lane");
}

GIANT_TEST("a road's cards: nothing asked for untouched; every control dragged, clicked and typed in is a command taken") {
    ImGuiContext* ctx = ImGui::CreateContext();
    ImGui::GetIO().BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
    ImGui::GetIO().IniFilename = nullptr;
    for (const char* surface : {"road", "trail", "plain"}) {
        RoadFixture f;
        GIANT_CHECK(f.run("set_path", {{"step", 0}, {"surface", surface}, {"wear", 0.5}, {"wear_pictures", {{{"size", 1.0}}}}}).ok);
        if (std::string_view(surface) == "road") {
            const RoadProp pole = f.poles()[2];
            GIANT_CHECK(f.run("change_road_prop", {{"step", 0}, {"rule", 0}, {"slot", pole.slot}, {"turn", 0.2}}).ok);
        }
        const world::GroundRecipe start = f.state.scene.recipe;
        RoadCards cards;
        Cards frames;
        usize given = 0;
        std::vector<std::string> refused;
        // A frame of all the cards, each fold open, the commands run as the Details panel runs them.
        const auto frame = [&](ImVec2 mouse, bool down) {
            ImGuiIO& io = ImGui::GetIO();
            io.DisplaySize = ImVec2(400, 3000);
            io.DeltaTime = 1.0f / 60.0f;
            io.AddMousePosEvent(mouse.x, mouse.y);
            io.AddMouseButtonEvent(0, down);
            ImGui::NewFrame();
            ImGui::SetNextWindowPos(ImVec2(0, 0));
            ImGui::SetNextWindowSize(ImVec2(400, 3000));
            ImGui::Begin("Details", nullptr, ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoMove);
            ImGui::GetStateStorage()->SetAllInt(1);
            const std::string name = "main";
            DetailsEdit edit;
            const auto run = [&](std::string_view command, Json args) {
                ++given;
                const ai::CommandResult r = f.commands.execute(command, args, {});
                if (!r.ok) refused.push_back(std::string(command) + " " + args.dump() + ": " + r.error);
            };
            edit.run = run;
            edit.set = [&](std::string_view field, Json value) { run("set_path", {{"name", name}, {std::string(field), std::move(value)}}); };
            // (A copy: a command changes the recipe while the card is drawn, as the panel's fields are.)
            const auto card = [&](auto&& draw) {
                const world::RecipeStep step = f.road();
                draw(RoadCards::Item{step, name, usize{1}});
            };
            // (In cards, as the Details panel draws them: the reset dots stand in a card's margin.)
            const auto in_card = [&](const char* title, auto&& draw) {
                if (!frames.begin(title, "", {title})) return;
                card(draw);
                frames.end();
            };
            in_card("Road", [&](const RoadCards::Item& it) { cards.road(it, edit); });
            in_card("Look", [&](const RoadCards::Item& it) { cards.look(it, edit); });
            in_card("Wear and weather", [&](const RoadCards::Item& it) { cards.wear(it, edit); });
            in_card("Roadside", [&](const RoadCards::Item& it) { cards.roadside(it, f.state.scene, edit); });
            in_card("Bake", [&](const RoadCards::Item& it) { cards.bake(it, edit); });
            if (!f.road().prop_changes.empty()) {
                const world::RoadPropChange change = f.road().prop_changes[0];
                world::RoadPropPlace place;
                place.rule = change.rule;
                place.slot = change.slot;
                const std::string kit = f.road().props[place.rule].kit;
                place.kit = kit;
                in_card("Roadside prop", [&](const RoadCards::Item& it) {
                    ImGui::PushID("prop");
                    cards.prop(it, place, &change, f.state.scene, edit);
                    ImGui::PopID();
                });
            }
            ImGui::End();
            ImGui::Render();
        };
        for (int i = 0; i < 4; ++i) frame({-100, -100}, false);
        GIANT_CHECK(given == 0);
        GIANT_CHECK(f.state.scene.recipe.steps[0] == start.steps[0]);
        // Each row: a press, a drag to the right and back a little, let go; Escape closes what it opened. The road is
        // put back each time, so every control is met as it was.
        const float row = ImGui::GetFrameHeight() * 0.8f;
        usize rows = 0;
        for (float y = row; y < 2990.0f; y += row) {
            for (const float x : {13.0f, 32.0f, 170.0f}) {
                const usize before = given;
                frame({x, y}, false);
                frame({x, y}, true);
                frame({x + 9.0f, y}, true);
                frame({x + 30.0f, y}, true);
                frame({x + 21.0f, y}, false);
                ImGui::GetIO().AddKeyEvent(ImGuiKey_Escape, true);
                frame({-100, -100}, false);
                ImGui::GetIO().AddKeyEvent(ImGuiKey_Escape, false);
                frame({-100, -100}, false);
                rows += given != before ? 1 : 0;
                f.state.scene.recipe = start;
            }
        }
        if (std::string_view(surface) == "road") {
            // Every dot pressed: all of it is as it comes.
            const world::RecipeStep usual;
            GIANT_CHECK(f.run("set_path", {{"step", 0}, {"amount", 0.3}, {"layer", 2}, {"edge", 3.0}, {"wear", 0.7},
                                           {"road", {{"color", {0.9, 0.1, 0.1}}, {"roughness", 0.1}, {"soft_edge", 0.77}, {"tiling", 9.0}, {"puddles", 0.2},
                                                     {"snow_tracks", 0.123}, {"dry_roughness", 0.33}, {"image", "half"}, {"image_way", "up"}, {"image_flipped", true}, {"image_length", 7.0},
                                                     {"clear_crossings", false},
                                                     {"maps", {{"base_color", "a.png"}, {"normal", "b.png"}, {"roughness", "r.png"}}}}}}).ok);
            // (Twice down: a setting that goes with what it is of, as Dry roughness with its image, moves the rest up a row.)
            for (int pass = 0; pass < 2; ++pass) {
                for (float y = row; y < 2990.0f; y += row) {
                    frame({13.0f, y}, false);
                    frame({13.0f, y}, true);
                    frame({13.0f, y}, false);
                    frame({-100, -100}, false);
                }
            }
            const world::RecipeStep& s = f.road();
            GIANT_CHECK(near(s.amount, 0.1f) && s.layer == 0 && s.edge == usual.edge && s.wear == usual.wear && s.road_color == usual.road_color);
            GIANT_CHECK(s.road_roughness == usual.road_roughness && s.road_soft_edge == usual.road_soft_edge && s.road_tiling == usual.road_tiling);
            GIANT_CHECK(s.road_puddles == usual.road_puddles && s.road_snow_tracks == usual.road_snow_tracks && s.road_maps.base_color.empty() &&
                        s.road_maps.normal.empty() && s.prop_changes.empty());
            GIANT_CHECK(s.road_dry_roughness == usual.road_dry_roughness && s.road_maps.roughness.empty());
            GIANT_CHECK(s.road_image == usual.road_image && s.road_image_way == usual.road_image_way && s.road_image_length == 0.0f && !s.road_image_flipped &&
                        s.road_clear_crossings);
            GIANT_CHECK(s.path == start.steps[0].path);
        }
        for (const std::string& r : refused) log_warning("test", r.substr(0, 400));
        log_info("test", std::string(surface) + ": " + std::to_string(rows) + " places changed something, " + std::to_string(given) + " commands");
        GIANT_CHECK(refused.empty());
        GIANT_CHECK(rows >= (std::string_view(surface) == "plain" ? 6u : 20u));
    }
    ImGui::DestroyContext(ctx);
}

GIANT_TEST("a roadside prop by its name: stood elsewhere, turned, taken away; names read back, bad ones refused") {
    RoadFixture f;
    GIANT_CHECK(f.run("set_path", {{"step", 0}, {"new_name", "A / 3 / 4"}}).ok); // (a road's name may look like a prop's)
    const std::string name = road_prop_name("A / 3 / 4", 0, f.poles()[2].slot);
    const std::optional<RoadPropName> read = read_road_prop_name(name);
    GIANT_CHECK(read && read->road == "A / 3 / 4" && read->rule == 0 && read->slot == f.poles()[2].slot);
    for (const char* bad : {"", "Road", "Road / 1", " / 1 / 2", "Road / 1 / x", "Road / -1 / 2", "Road / 1 / 2 ", "Road / 99999999999 / 1"}) {
        GIANT_CHECK(!read_road_prop_name(bad));
    }
    const RoadProp was = f.poles()[2];
    GIANT_CHECK(f.run("place_road_prop", {{"prop", name}, {"position", {was.x + 3.0, 0, was.z - 2.0}}, {"yaw", 30}}).ok);
    f.stand();
    RoadProp now = f.poles()[2];
    GIANT_CHECK(near(static_cast<float>(now.x - was.x), 3.0f, 1e-3f) && near(static_cast<float>(now.z - was.z), -2.0f, 1e-3f) && now.changed);
    // As the view's handles read it: 30 degrees about up.
    GIANT_CHECK(near(std::remainder(-now.yaw * 57.29578f - 30.0f, 360.0f), 0.0f, 0.01f));
    // Moved again it keeps its turn; put where it was it is its rule's place again, still turned.
    GIANT_CHECK(f.run("place_road_prop", {{"prop", name}, {"position", {was.x, 0, was.z}}}).ok);
    f.stand();
    now = f.poles()[2];
    GIANT_CHECK(near(static_cast<float>(now.x - was.x), 0.0f, 1e-3f) && near(std::remainder(-now.yaw * 57.29578f - 30.0f, 360.0f), 0.0f, 0.01f));
    GIANT_CHECK(!f.run("place_road_prop", {{"prop", name}, {"position", {was.x + 100.0, 0, was.z}}}).ok);
    GIANT_CHECK(!f.run("place_road_prop", {{"prop", name}}).ok && !f.run("place_road_prop", {{"prop", "A / 3 / 4 / 0 / 99999"}, {"yaw", 1}}).ok);
    const usize poles = f.poles().size();
    GIANT_CHECK(f.run("remove_road_prop", {{"prop", name}}).ok);
    f.stand();
    GIANT_CHECK(f.poles().size() == poles - 1);
    GIANT_CHECK(f.run("set_path", {{"step", 0}, {"prop_changes", nullptr}}).ok && f.road().prop_changes.empty());
    f.stand();
    GIANT_CHECK(f.poles().size() == poles);
}

GIANT_TEST("roads stress: 500 dressed and worn roads in a county: what a still frame, a moved point and a look cost the frame") {
    Fixture f;
    register_road_commands(f.commands, f.state);
    register_road_edit_commands(f.commands, f.state);
    world::Kit post;
    post.name = "Post";
    post.pieces.emplace_back().name = "post";
    f.state.scene.kits.push_back(post);
    GIANT_CHECK(f.run("create_terrain", {{"from", {0, 0}}, {"to", {4095, 4095}}, {"samples", 16}, {"height", 5}}).ok);
    Json steps = Json::array();
    const Json rules = Json::array({{{"kit", "Post"}, {"placing", "spaced"}, {"spacing", 45}, {"side", "right"}, {"offset", 1.5}}});
    for (int k = 0; k < 500; ++k) {
        const double x = 60.0 + 165.0 * (k % 23), z = 60.0 + 180.0 * (k / 23);
        Json path = Json::array();
        for (int i = 0; i < 9; ++i) {
            const double along = 50.0 * i, side = 14.0 * std::sin(i * 0.9 + k);
            path.push_back({{"x", std::min(4090.0, k % 2 == 0 ? x + along : x + side)}, {"z", std::min(4090.0, k % 2 == 0 ? z + side : z + along)}, {"width", 6}});
        }
        steps.push_back({{"kind", "path"}, {"name", "R" + std::to_string(k)}, {"surface", k % 3 == 0 ? "trail" : "road"}, {"layer", 1},
                         {"wear", 0.6}, {"falloff", 5}, {"path", path}, {"props", rules}});
    }
    GIANT_CHECK(f.run("set_ground_recipe", {{"steps", steps}}).ok);
    RoadMeshes meshes(nullptr);
    RoadWear wear;
    RoadScars scars;
    RoadProps props;
    PathPicker picker;
    const DVec3 camera{2000.0, 8.0, 2000.0};
    const Ray down{{2000.0, 60.0, 2000.0}, Vec3{0.0995f, -0.9950f, 0.0f}};
    const auto frame = [&](bool loading) { // each system's milliseconds
        const world::Terrain& t = f.state.scene.terrain;
        const world::GroundRecipe& r = f.state.scene.recipe;
        std::array<double, 5> out{};
        const auto timed = [&out](usize k, auto&& work) {
            const auto start = std::chrono::steady_clock::now();
            work();
            out[k] = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
        };
        meshes.set_budgets(loading);
        wear.set_budgets(loading);
        timed(0, [&] { meshes.update(t, r, {}, camera); });
        timed(1, [&] { scars.update({}, r, t, false); });
        timed(2, [&] { wear.update(r, t, {}, {}, false, 0, 0, camera); });
        timed(3, [&] { props.update(r, t, {}, false, camera, loading ? 0.0 : 0.3); });
        timed(4, [&] { (void)picker.pick(f.state.scene, down); });
        return out;
    };
    const auto say = [](const char* what, const std::array<double, 5>& ms) {
        double sum = 0.0;
        for (const double v : ms) sum += v;
        log_info("test", std::string(what) + ": " + std::to_string(sum) + " ms (meshes " + std::to_string(ms[0]) + ", scars " + std::to_string(ms[1]) +
                             ", wear " + std::to_string(ms[2]) + ", props " + std::to_string(ms[3]) + ", pointer " + std::to_string(ms[4]) + ")");
    };
    const auto worst_of = [&](int frames) {
        std::array<double, 5> worst{};
        for (int i = 0; i < frames; ++i) {
            const std::array<double, 5> ms = frame(false);
            for (usize k = 0; k < 5; ++k) worst[k] = std::max(worst[k], ms[k]);
        }
        return worst;
    };
    say("500 roads, loading", frame(true));
    (void)frame(true);
    GIANT_CHECK(props.stats().props > 1000 && wear.stats().decals > 100);
    const usize standing = props.stats().props;
    say("a still frame, worst of 30", worst_of(30));
    Json moved = {{"name", "R210"}, {"point", 4}, {"x", steps[210]["path"][4]["x"].get<double>() + 9.0}, {"z", steps[210]["path"][4]["z"]}};
    auto start = std::chrono::steady_clock::now();
    const auto since = [&start] { return std::to_string(std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count()) + " ms"; };
    GIANT_CHECK(f.run("change_path_point", moved).ok);
    log_info("test", "change_path_point among 500: " + since());
    say("the frame after a point moved", frame(false));
    say("the 200 after it, worst", worst_of(200));
    start = std::chrono::steady_clock::now();
    GIANT_CHECK(f.run("set_path", {{"name", "R211"}, {"wear", 0.9}}).ok);
    log_info("test", "a look among 500: " + since());
    say("the frame after a look", frame(false));
    say("the 200 after it, worst", worst_of(200));
    GIANT_CHECK(props.stats().props + 5 > standing && props.stats().props < standing + 5);
}
