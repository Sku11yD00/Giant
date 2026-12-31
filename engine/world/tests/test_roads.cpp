// Roads and trails (roads.h): the recipe's surfaced paths, their cover, and
// the grass they keep bare.
#include "giant/world/dense_mask.h"
#include "giant/world/roads.h"
#include "giant/world/scatter_graph.h"
#include "giant/world/scene.h"

#include "giant_test.h"

#include <algorithm>
#include <cmath>
#include <initializer_list>
#include <string>
#include <vector>

using namespace giant;
using namespace giant::world;

namespace {

RecipeStep trail_step(double z = 32.0, float width = 2.0f) {
    RecipeStep s;
    s.kind = RecipeStepKind::path;
    s.surface = PathSurface::trail;
    s.layer = 2;
    s.edge = 0.5f;
    s.path = {{-20.0, z, width}, {84.0, z, width}};
    return s;
}

Terrain flat(u32 samples = 16) {
    Terrain t;
    t.set_samples(samples);
    for (i32 z = -1; z <= 1; ++z) {
        for (i32 x = -1; x <= 1; ++x) t.set({x, z}, Terrain::Heights(usize{samples} * samples, 0.0f));
    }
    return t;
}

ScatterLayer grass() {
    ScatterLayer l;
    l.name = "grass";
    l.dense = true;
    l.spacing = 0.5f;
    ScatterItem i;
    i.shape = Shape::plane;
    l.items = {i};
    return l;
}

bool bare_at(const std::vector<u16>& texels, CellCoord tile, double x, double z) {
    const auto i = static_cast<u32>(std::floor((x / 64.0 - tile.x) * k_dense_mask_side));
    const auto j = static_cast<u32>(std::floor((z / 64.0 - tile.z) * k_dense_mask_side));
    return (texels[usize{j} * k_dense_mask_side + i] & 1u) == 0;
}

} // namespace

GIANT_TEST("roads: a path's surface, layer, edge and dip are checked, saved as text, and only a trail's dip is ground") {
    RecipeStep s = trail_step();
    GIANT_CHECK(!check_recipe_step(s).has_value());
    RecipeStep bad = s;
    bad.layer = 8;
    GIANT_CHECK(check_recipe_step(bad).has_value());
    bad = s;
    bad.edge = k_max_path_edge + 1.0f;
    GIANT_CHECK(check_recipe_step(bad).has_value());
    bad = s;
    bad.dip = -0.1f;
    GIANT_CHECK(check_recipe_step(bad).has_value());
    GIANT_CHECK(path_surface_of("road") == PathSurface::road && !path_surface_of("lane").has_value());
    // Text: back as they were; a plain path writes none of them.
    GroundRecipe recipe;
    recipe.steps = {s};
    GroundRecipe back;
    GIANT_CHECK(!load_ground_recipe(save_ground_recipe(recipe), back).has_value());
    GIANT_CHECK(back == recipe);
    RecipeStep plain = s;
    plain.surface = PathSurface::plain;
    plain.layer = 0;
    plain.edge = RecipeStep{}.edge;
    plain.dip = RecipeStep{}.dip;
    GIANT_CHECK(save_ground_recipe({{plain}}).find("surface") == std::string::npos);
    GIANT_CHECK(load_ground_recipe(R"([{"kind": "path", "surface": "lane", "path": [{"x": 0, "z": 0}, {"x": 9, "z": 0}]}])", back)
                    .has_value());
    GIANT_CHECK(load_ground_recipe(R"([{"kind": "river", "surface": "road", "path": [{"x": 0, "z": 0}, {"x": 9, "z": 0}]}])", back)
                    .has_value());
    // Alike (the same ground): paint is not ground; a trail's dip and the surface are.
    RecipeStep painted = s;
    painted.layer = 5;
    painted.edge = 2.0f;
    GIANT_CHECK(recipe_steps_alike(s, painted) && !(s == painted));
    RecipeStep deeper = s;
    deeper.dip = 0.4f;
    GIANT_CHECK(!recipe_steps_alike(s, deeper));
    RecipeStep road = s;
    road.surface = PathSurface::road;
    GIANT_CHECK(!recipe_steps_alike(s, road));
    RecipeStep road_dip = road;
    road_dip.dip = 0.5f;
    GIANT_CHECK(recipe_steps_alike(road, road_dip) && !(road == road_dip));
    RecipeStep plain_road = road;
    plain_road.surface = PathSurface::plain;
    GIANT_CHECK(recipe_steps_alike(road, plain_road) && !(road == plain_road)); // (the same ground)
    // A trail or road is at most k_max_surfaced_path_width wide (a plain path wider).
    RecipeStep wide = road;
    wide.path[0].width = k_max_surfaced_path_width + 1.0f;
    GIANT_CHECK(check_recipe_step(wide).has_value());
    wide.surface = PathSurface::plain;
    GIANT_CHECK(!check_recipe_step(wide).has_value());
}

GIANT_TEST("roads: a road's look is checked, saved as text, partly given, and is not ground") {
    RecipeStep road = trail_step();
    road.surface = PathSurface::road;
    road.road_color = {0.2f, 0.18f, 0.15f};
    road.road_roughness = 0.6f;
    road.road_tiling = 6.0f;
    road.road_maps.base_color = "textures/asphalt.png";
    road.road_soft_edge = 0.25f;
    road.road_puddles = 1.5f;
    road.road_snow_tracks = 0.5f;
    road.wear = 0.5f;
    GIANT_CHECK(!check_recipe_step(road).has_value());
    GroundRecipe recipe;
    recipe.steps = {road};
    GroundRecipe back;
    GIANT_CHECK(!load_ground_recipe(save_ground_recipe(recipe), back).has_value());
    GIANT_CHECK(back == recipe);
    // A look alone is no new ground.
    RecipeStep other = road;
    other.road_color = {0.5f, 0.5f, 0.5f};
    GIANT_CHECK(recipe_steps_alike(road, other) && !(road == other));
    other = road;
    other.wear = 1.0f; // (wear too: a look)
    GIANT_CHECK(recipe_steps_alike(road, other) && !(road == other));
    other = road;
    other.road_soft_edge = 1.0f; // (and how its edge frays)
    GIANT_CHECK(recipe_steps_alike(road, other) && !(road == other));
    other = road;
    other.road_puddles = 0.0f; // (and how the weather lies on it)
    GIANT_CHECK(recipe_steps_alike(road, other) && !(road == other));
    other = road;
    other.road_snow_tracks = 0.0f;
    GIANT_CHECK(recipe_steps_alike(road, other) && !(road == other));
    // What its roughness image comes to when dry: automatic unless given, 0 the image as it is, kept as text.
    GIANT_CHECK(road.road_dry_roughness == -1.0f && save_ground_recipe(recipe).find("dry_roughness") == std::string::npos);
    for (const float dry : {0.0f, 0.65f, 1.0f}) {
        other = road;
        other.road_dry_roughness = dry;
        GIANT_CHECK(!check_recipe_step(other).has_value() && recipe_steps_alike(road, other) && !(road == other));
        GroundRecipe given;
        given.steps = {other};
        GroundRecipe read;
        GIANT_CHECK(save_ground_recipe(given).find("\"dry_roughness\"") != std::string::npos);
        GIANT_CHECK(!load_ground_recipe(save_ground_recipe(given), read).has_value() && read == given);
    }
    // What its images are of: automatic unless said, kept as text, a look; what is no such thing refused.
    {
        const std::string plain = save_ground_recipe(recipe);
        for (const char* key : {"\"image\"", "\"image_way\"", "\"image_length\"", "\"clear_crossings\""}) GIANT_CHECK(plain.find(key) == std::string::npos);
        for (const RoadImageKind kind : {RoadImageKind::tile, RoadImageKind::whole, RoadImageKind::half}) {
            for (const RoadImageWay way : {RoadImageWay::automatic, RoadImageWay::up, RoadImageWay::right}) {
                other = road;
                other.road_image = kind;
                other.road_image_way = way;
                other.road_image_length = way == RoadImageWay::up ? 7.5f : 0.0f;
                other.road_clear_crossings = kind != RoadImageKind::half;
                other.road_image_flipped = kind == RoadImageKind::half;
                GIANT_CHECK(!check_recipe_step(other).has_value() && recipe_steps_alike(road, other) && !(road == other));
                GroundRecipe given, read;
                given.steps = {other};
                GIANT_CHECK(!load_ground_recipe(save_ground_recipe(given), read).has_value() && read == given);
            }
        }
        other = road;
        other.road_image = RoadImageKind::half;
        GroundRecipe given, read;
        given.steps = {other};
        std::string text = save_ground_recipe(given);
        text.replace(text.find("\"half\""), 6, "\"most\"");
        GIANT_CHECK(load_ground_recipe(text, read).has_value());
        for (const float bad : {-1.0f, 1001.0f, std::nanf("")}) {
            other.road_image_length = bad;
            GIANT_CHECK(check_recipe_step(other).has_value());
        }
    }
    // The shift it gives the image's values: automatic only for an image that reads as wet, to a dry
    // road's; 0 never; a mean named is reached from either side; nothing while the mean is not known.
    GIANT_CHECK(std::abs(road_dry_shift(-1.0f, 0.3f) - 0.5f) < 1e-6f && road_dry_shift(-1.0f, 0.49f) > 0.3f);
    GIANT_CHECK(road_dry_shift(-1.0f, 0.5f) == 0.0f && road_dry_shift(-1.0f, 0.7f) == 0.0f && road_dry_shift(-1.0f, 1.0f) == 0.0f);
    GIANT_CHECK(road_dry_shift(0.0f, 0.3f) == 0.0f && road_dry_shift(0.0f, 0.9f) == 0.0f);
    GIANT_CHECK(std::abs(road_dry_shift(0.65f, 0.3f) - 0.35f) < 1e-6f && std::abs(road_dry_shift(0.65f, 0.9f) + 0.25f) < 1e-6f);
    GIANT_CHECK(road_dry_shift(-1.0f, -1.0f) == 0.0f && road_dry_shift(0.65f, -1.0f) == 0.0f && road_dry_shift(0.65f, std::nanf("")) == 0.0f);
    GIANT_CHECK(road_dry_shift(std::nanf(""), 0.3f) == 0.0f && road_dry_shift(1.5f, 0.3f) == 0.0f);
    GIANT_CHECK(save_ground_recipe(recipe).find("\"wear\": 0.5") != std::string::npos);
    GIANT_CHECK(save_ground_recipe(recipe).find("\"soft_edge\": 0.25") != std::string::npos);
    for (const auto& bad_of : std::initializer_list<void (*)(RecipeStep&)>{
             [](RecipeStep& r) { r.road_color.x = 1.5f; }, [](RecipeStep& r) { r.road_roughness = -0.1f; },
             [](RecipeStep& r) { r.road_tiling = 0.0f; }, [](RecipeStep& r) { r.road_soft_edge = 1.5f; },
             [](RecipeStep& r) { r.road_soft_edge = -0.5f; },
             [](RecipeStep& r) { r.road_puddles = 2.5f; }, [](RecipeStep& r) { r.road_puddles = -1.0f; },
             [](RecipeStep& r) { r.road_snow_tracks = 1.5f; }, [](RecipeStep& r) { r.road_snow_tracks = -0.5f; },
             [](RecipeStep& r) { r.road_dry_roughness = 1.5f; }, [](RecipeStep& r) { r.road_dry_roughness = -0.5f; },
             [](RecipeStep& r) { r.road_dry_roughness = std::nanf(""); },
             [](RecipeStep& r) { r.wear = 1.5f; }, [](RecipeStep& r) { r.wear = -0.1f; }}) {
        RecipeStep bad = road;
        bad_of(bad);
        GIANT_CHECK(check_recipe_step(bad).has_value());
    }
    // Given in part: the rest default.
    GIANT_CHECK(!load_ground_recipe(R"([{"kind": "path", "surface": "road", "road": {"tiling": 2},
        "path": [{"x": 0, "z": 0}, {"x": 9, "z": 0}]}])", back).has_value());
    GIANT_CHECK(back.steps.size() == 1 && back.steps[0].road_tiling == 2.0f &&
                back.steps[0].road_color == RecipeStep{}.road_color);
    GIANT_CHECK(load_ground_recipe(R"([{"kind": "path", "road": {"shine": 2}, "path": [{"x": 0, "z": 0}, {"x": 9, "z": 0}]}])", back)
                    .has_value());
}

GIANT_TEST("roads: a road's roadside prop rules and changed props are checked, saved as text, and are not ground") {
    RecipeStep road = trail_step();
    road.surface = PathSurface::road;
    RoadPropRule poles;
    poles.kit = "power pole";
    poles.spacing = 45.0f;
    poles.offset = 3.0f;
    poles.side = RoadPropSide::left;
    poles.wires = true;
    poles.wire_height = 9.0f;
    RoadPropRule rail;
    rail.kit = "guard post";
    rail.placing = RoadPropPlacing::bends;
    rail.spacing = 2.0f;
    rail.speed = 60.0f;
    road.props = {poles, rail};
    RoadPropChange gone;
    gone.rule = 0;
    gone.slot = 5;
    gone.removed = true;
    RoadPropChange moved;
    moved.rule = 1;
    moved.slot = 2;
    moved.dx = 0.5f;
    moved.turn = 0.25f;
    moved.kit = "bent post";
    road.prop_changes = {gone, moved};
    GIANT_CHECK(!check_recipe_step(road).has_value());
    GroundRecipe recipe;
    recipe.steps = {road};
    GroundRecipe back;
    const std::string text = save_ground_recipe(recipe);
    GIANT_CHECK(!load_ground_recipe(text, back).has_value());
    GIANT_CHECK(back == recipe);
    GIANT_CHECK(text.find("\"placing\": \"bends\"") != std::string::npos && text.find("\"drop\"") == std::string::npos);
    // A look alone is no new ground.
    RecipeStep other = road;
    other.props[0].spacing = 30.0f;
    GIANT_CHECK(recipe_steps_alike(road, other) && !(road == other));
    other = road;
    other.prop_changes.pop_back();
    GIANT_CHECK(recipe_steps_alike(road, other) && !(road == other));
    for (const auto& bad_of : std::initializer_list<void (*)(RecipeStep&)>{
             [](RecipeStep& r) { r.props[0].kit.clear(); }, [](RecipeStep& r) { r.props[0].spacing = 0.1f; },
             [](RecipeStep& r) { r.props[1].speed = 5.0f; }, [](RecipeStep& r) { r.props[0].wire_sag = 0.5f; },
             [](RecipeStep& r) { r.prop_changes[0].rule = 2; }, [](RecipeStep& r) { r.prop_changes[1].dx = 100.0f; },
             [](RecipeStep& r) { r.prop_changes[1] = r.prop_changes[0]; }, // (one prop changed twice)
             [](RecipeStep& r) { r.surface = PathSurface::plain; },
             [](RecipeStep& r) { r.props.resize(k_max_road_prop_rules + 1, r.props[0]); }}) {
        RecipeStep bad = road;
        bad_of(bad);
        GIANT_CHECK(check_recipe_step(bad).has_value());
    }
    // Given in part: the rest default. Unknown words and changes without rules are refused.
    GIANT_CHECK(!load_ground_recipe(R"([{"kind": "path", "surface": "road", "props": [{"kit": "sign", "side": "both"}],
        "path": [{"x": 0, "z": 0}, {"x": 9, "z": 0}]}])", back).has_value());
    GIANT_CHECK(back.steps.size() == 1 && back.steps[0].props.size() == 1 && back.steps[0].props[0].spacing == 40.0f &&
                back.steps[0].props[0].side == RoadPropSide::both);
    for (const char* bad : {R"("props": [{"kit": "sign", "side": "middle"}])", R"("props": [{"kit": "sign", "tilt": 1}])",
                            R"("props": [{"spacing": 10}])", R"("prop_changes": [{"rule": 0, "slot": 1}])",
                            R"("props": [{"kit": "sign"}], "prop_changes": [{"rule": 0}])"}) {
        const std::string json = std::string(R"([{"kind": "path", "surface": "road", )") + bad +
                                 R"(, "path": [{"x": 0, "z": 0}, {"x": 9, "z": 0}]}])";
        GIANT_CHECK(load_ground_recipe(json, back).has_value());
    }
}

GIANT_TEST("roads: a trail is worn down in its middle; a road keeps its crown") {
    GroundRecipe recipe;
    RecipeStep flat_ground;
    flat_ground.kind = RecipeStepKind::flatten;
    flat_ground.height = 10.0f;
    recipe.steps = {flat_ground, trail_step(32.0, 4.0f)};
    recipe.steps[1].dip = 0.3f;
    const float middle = recipe_height(recipe, {}, 30.0, 32.0);
    const float side = recipe_height(recipe, {}, 30.0, 33.9);
    GIANT_CHECK(std::fabs(middle - 9.7f) < 0.02f);
    GIANT_CHECK(side > middle + 0.2f && side < 10.01f);
    recipe.steps[1].surface = PathSurface::road;
    GIANT_CHECK(recipe_height(recipe, {}, 30.0, 32.0) > recipe_height(recipe, {}, 30.0, 33.9)); // (crowned)
}

GIANT_TEST("roads: surfaced paths and their cover, on grids as at a point") {
    GroundRecipe recipe;
    RecipeStep plain = trail_step(10.0);
    plain.surface = PathSurface::plain;
    RecipeStep off = trail_step(20.0);
    off.enabled = false;
    recipe.steps = {plain, off, trail_step(32.0, 4.0f)};
    GIANT_CHECK(has_surfaced_paths(recipe));
    const std::vector<SurfacedPath> paths = surfaced_paths(recipe);
    GIANT_CHECK(paths.size() == 1 && paths[0].layer == 2 && paths[0].line.size() > 50);
    GIANT_CHECK(same_surfaced_paths(paths, recipe));
    GroundRecipe moved = recipe;
    moved.steps[2].path[1].z += 1.0;
    GIANT_CHECK(!same_surfaced_paths(paths, moved));
    GroundRecipe repainted = recipe;
    repainted.steps[2].layer = 3;
    GIANT_CHECK(!same_surfaced_paths(paths, repainted));
    GIANT_CHECK(!has_surfaced_paths({{plain, off}}) && surfaced_paths({{plain, off}}).empty());
    // Full inside, none well past its edge, part way across the edge.
    const SurfacedPath& p = paths[0];
    GIANT_CHECK(path_cover(p, 30.0, 32.0) == 1.0f && path_cover(p, 30.0, 33.4) == 1.0f);
    GIANT_CHECK(path_cover(p, 30.0, 36.0) == 0.0f && path_cover(p, 30.0, 32.0 - 4.0) == 0.0f);
    // A grid gives the same cover as a point, everywhere (segments over only what they reach).
    const u32 n = 64;
    std::vector<float> grid(usize{n} * n, 0.0f);
    path_cover_grid(paths, 0.0, 16.0, 0.5, n, grid);
    float most_off = 0.0f;
    for (u32 j = 0; j < n; ++j) {
        for (u32 i = 0; i < n; ++i) most_off = std::max(most_off, std::fabs(grid[usize{j} * n + i] - path_cover(p, i * 0.5, 16.0 + j * 0.5)));
    }
    GIANT_CHECK(most_off < 1e-5f);
    // By tiles: the runs listed for a tile hold all that covers it, merged into one run here.
    const PathTiles tiles = path_tiles(paths, 64.0);
    GIANT_CHECK(tiles.contains({0, 0}) && tiles.at({0, 0}).runs.size() == 1 && !tiles.contains({0, 1}));
    std::vector<float> by_runs(usize{n} * n, 0.0f);
    path_cover_runs(paths, tiles.at({0, 0}).runs, 0.0, 16.0, 0.5, n, by_runs);
    GIANT_CHECK(by_runs == grid);
    // A path lengthened at its far end changes only the tiles there (its last spans' pieces).
    GroundRecipe winding = recipe;
    winding.steps[2].path = {{-20.0, 32.0, 4.0f}, {30.0, 36.0, 4.0f}, {90.0, 30.0, 4.0f}, {150.0, 34.0, 4.0f}};
    GroundRecipe longer = winding;
    longer.steps[2].path.push_back({300.0, 32.0, 4.0f});
    const std::vector<CellCoord> changed =
        changed_path_tiles(path_tiles(surfaced_paths(winding), 64.0), path_tiles(surfaced_paths(longer), 64.0));
    GIANT_CHECK(!changed.empty() && std::none_of(changed.begin(), changed.end(), [](CellCoord c) { return c.x < 0; }));
    // A wide road's line is pieces a few metres long, still near the spline on a bend.
    GroundRecipe bend;
    RecipeStep road = trail_step();
    road.surface = PathSurface::road;
    road.edge = 2.0f;
    road.path = {{0.0, 0.0, 40.0f}, {60.0, 0.0, 40.0f}, {100.0, 40.0, 40.0f}, {100.0, 100.0, 40.0f}};
    bend.steps = {road};
    const SurfacedPath wide = surfaced_paths(bend)[0];
    GIANT_CHECK(wide.line.size() * 2 < recipe_path_spline(road.path).size());
    for (const RecipePathSample& q : recipe_path_spline(road.path)) GIANT_CHECK(path_cover(wide, q.x, q.z) == 1.0f);
    // Painted only: a path with no layer gives none.
    GroundRecipe unpainted = recipe;
    unpainted.steps[2].layer = 0;
    std::vector<float> none(usize{n} * n, 0.0f);
    path_cover_grid(surfaced_paths(unpainted), 0.0, 16.0, 0.5, n, none, true);
    GIANT_CHECK(*std::max_element(none.begin(), none.end()) == 0.0f);
}

GIANT_TEST("roads: dense grass is kept off trails and roads through its mask; only with some, as the reference") {
    const Terrain t = flat();
    GroundRecipe recipe;
    recipe.steps = {trail_step(32.0, 3.0f)};
    const std::vector<SurfacedPath> paths = surfaced_paths(recipe);
    std::vector<ScatterLayer> layers{grass()};
    // No paths: an unmasked layer (it grows everywhere, no tiles).
    GIANT_CHECK(!dense_layer_masked(layers[0], false, false) && dense_layer_masked(layers[0], false, true));
    GIANT_CHECK(dense_mask(layers, {}).empty());
    const DenseMask m = dense_mask(layers, {}, paths);
    GIANT_CHECK(m.rules.size() == 1 && m.rules[0].keep_off_paths && m.paths().size() == 1);
    const std::vector<u16> tile = dense_mask_tile(m, t, {0, 0});
    GIANT_CHECK(bare_at(tile, {0, 0}, 30.0, 32.0) && !bare_at(tile, {0, 0}, 30.0, 40.0) && !bare_at(tile, {0, 0}, 30.0, 20.0));
    // The tile as the reference has it, texel by texel.
    usize differ = 0;
    for (u32 j = 0; j < k_dense_mask_side; ++j) {
        for (u32 i = 0; i < k_dense_mask_side; ++i) {
            const double x = dense_mask_texel(0, i, 64.0), z = dense_mask_texel(0, j, 64.0);
            const bool allows = dense_mask_allows(m.rules[0], {}, x, z, 0.0, m.paths());
            differ += allows != ((tile[usize{j} * k_dense_mask_side + i] & 1u) != 0) ? usize{1} : usize{0};
        }
    }
    GIANT_CHECK(differ == 0);
    // A layer let onto paths: none held off.
    layers[0].keep_off_paths = false;
    GIANT_CHECK(!dense_layer_masked(layers[0], false, true) && dense_mask(layers, {}, paths).empty());
    layers[0].keep_off_paths = true;
    // Asked again each frame: the same; a moved path is not, and changes its old and new boxes only.
    DenseMaskBits bits;
    bits.update(layers, false, true);
    GIANT_CHECK(same_dense_mask(m, layers, {}, bits, paths));
    GroundRecipe moved = recipe;
    moved.steps[0].path = {{-20.0, 40.0, 3.0f}, {84.0, 40.0, 3.0f}};
    const std::vector<SurfacedPath> moved_paths = surfaced_paths(moved);
    GIANT_CHECK(!same_dense_mask(m, layers, {}, bits, moved_paths));
    std::vector<ScatterArea> added;
    DenseMask copy = m;
    GIANT_CHECK(!extend_dense_mask(copy, layers, {}, bits, added, moved_paths));
    const DenseMask next = dense_mask(layers, {}, bits, moved_paths);
    const auto changes = dense_mask_changes(m, next);
    GIANT_CHECK(changes.has_value() && !changes->empty());
    for (const DenseMaskChange& c : *changes) GIANT_CHECK(c.area.from_z == 0.0 && c.area.to_z == 64.0);
    // Paths gone: the rule stands, unheld (the layer is no longer masked, so it has no bit).
    GIANT_CHECK(!same_dense_mask(m, layers, {}, bits, {}));
    // keep_off_paths is saved as text only when off.
    Scene scene;
    scene.scatter = layers;
    GIANT_CHECK(save_scene(scene).find("keep_off_paths") == std::string::npos);
    scene.scatter[0].keep_off_paths = false;
    Scene back;
    GIANT_CHECK(!load_scene(save_scene(scene), back).has_value() && !back.scatter[0].keep_off_paths);
}

GIANT_TEST("roads: a wide trail's wandering edge stays one side, with no patches come loose from it") {
    // A 64 m trail with a 16 m edge: its sides wander by metres, but the bare ground stays one
    // piece and the grass one piece a side (bumps a few metres across left grass islands in it).
    GroundRecipe recipe;
    RecipeStep s = trail_step(0.0, 64.0f);
    s.edge = 16.0f;
    s.path = {{-200.0, 0.0, 64.0f}, {400.0, 0.0, 64.0f}};
    recipe.steps = {s};
    const std::vector<SurfacedPath> paths = surfaced_paths(recipe);
    const u32 n = 400;
    std::vector<float> cover(usize{n} * n, 0.0f);
    path_cover_grid(paths, 0.0, -100.0, 0.5, n, cover);
    std::vector<u8> seen(cover.size(), 0);
    u32 bare_pieces = 0, grown_pieces = 0;
    std::vector<u32> open;
    for (u32 start = 0; start < n * n; ++start) {
        if (seen[start] != 0) continue;
        const bool bare = cover[start] > k_path_bare_cover;
        (bare ? bare_pieces : grown_pieces) += 1;
        seen[start] = 1;
        open.assign(1, start);
        while (!open.empty()) {
            const u32 at = open.back();
            open.pop_back();
            const u32 i = at % n, j = at / n;
            const auto visit = [&](u32 to) {
                if (seen[to] == 0 && (cover[to] > k_path_bare_cover) == bare) {
                    seen[to] = 1;
                    open.push_back(to);
                }
            };
            if (i > 0) visit(at - 1);
            if (i + 1 < n) visit(at + 1);
            if (j > 0) visit(at - n);
            if (j + 1 < n) visit(at + n);
        }
    }
    GIANT_CHECK(bare_pieces == 1);
    GIANT_CHECK(grown_pieces == 2);
    // A narrow edge wanders as it did.
    const SurfacedPath narrow = surfaced_paths({{trail_step(32.0, 4.0f)}})[0];
    GIANT_CHECK(path_cover(narrow, 30.0, 32.0) == 1.0f && path_cover(narrow, 30.0, 36.0) == 0.0f);
}

GIANT_TEST("roads: baked stretches are checked, saved as compact text and loaded back, a look and not ground") {
    RecipeStep road = trail_step();
    road.surface = PathSurface::road;
    road.wear = 1.0f;
    BakedStretch a;
    a.from = 0.0;
    a.to = 40.5;
    BakedDecal d;
    d.x = 12.25;
    d.z = -3.5;
    d.yaw = 0.3f;
    d.along = 2.0f;
    d.across = 1.25f;
    d.shape = 4;
    d.color = {0.02f, 0.03f, 1.6f}; // (a pale patch may be over 1)
    d.depth = 0.12f;
    d.seed = 4000000000u;
    a.decals = {d};
    a.layers = {"trailside_rocks", "trailside_roots"};
    BakedItem it;
    it.layer = 1;
    it.item = 2;
    it.x = 100.125;
    it.z = 7.75;
    it.scale = 0.8f;
    it.yaw = -1.0f;
    it.align = 0.5f;
    it.sink = 0.05f;
    a.items = {it};
    BakedStretch b;
    b.from = 64.0;
    b.to = 128.0;
    road.baked = std::vector<BakedStretch>{a, b};
    GIANT_CHECK(!check_recipe_step(road).has_value());
    // Copies share the list until one is changed.
    RecipeStep copy = road;
    GIANT_CHECK(copy.baked.shares(road.baked));
    copy.baked.edit()[0].from = 1.0;
    GIANT_CHECK(!copy.baked.shares(road.baked) && road.baked[0].from == 0.0 && !(copy == road));
    GIANT_CHECK(in_baked(road.baked, 0.0) && in_baked(road.baked, 40.0) && !in_baked(road.baked, 40.5) &&
                !in_baked(road.baked, 50.0) && in_baked(road.baked, 64.0) && !in_baked(road.baked, 128.0));
    GroundRecipe recipe;
    recipe.steps = {road};
    GroundRecipe back;
    const std::string text = save_ground_recipe(recipe);
    GIANT_CHECK(!load_ground_recipe(text, back).has_value());
    GIANT_CHECK(back == recipe);
    // Not ground, but a look: a bake changed alone is another step all the same.
    RecipeStep other = road;
    other.baked.edit().pop_back();
    GIANT_CHECK(recipe_steps_alike(road, other) && !(road == other));
    for (const auto& bad_of : std::initializer_list<void (*)(RecipeStep&)>{
             [](RecipeStep& r) { r.baked.edit()[1].from = 30.0; },                  // (overlapping)
             [](RecipeStep& r) { std::swap(r.baked.edit()[0], r.baked.edit()[1]); }, // (out of order)
             [](RecipeStep& r) { r.baked.edit()[0].to = r.baked[0].from; },          // (empty)
             [](RecipeStep& r) { r.baked.edit()[0].items[0].layer = 2; },            // (no such layer)
             [](RecipeStep& r) { r.baked.edit()[0].decals[0].shape = 5; },
             [](RecipeStep& r) { r.baked.edit()[0].decals[0].along = 0.0f; },
             [](RecipeStep& r) { r.baked.edit()[0].items[0].scale = 0.0f; },
             [](RecipeStep& r) { r.baked.edit()[0].layers[0].clear(); },
             [](RecipeStep& r) { r.kind = RecipeStepKind::river; }}) {
        RecipeStep bad = road;
        bad_of(bad);
        GIANT_CHECK(check_recipe_step(bad).has_value());
    }
    // Broken text refused: a short decal, an item naming a negative layer.
    std::string short_decal = text;
    const usize at = short_decal.find("4000000000");
    GIANT_CHECK(at != std::string::npos);
    short_decal.replace(at, 10, "-1");
    GIANT_CHECK(load_ground_recipe(short_decal, back).has_value());
}

GIANT_TEST("roads: a path's baked things stand when no layer reads paths any more, by their layer's name") {
    Scene scene;
    RecipeStep road = trail_step();
    BakedStretch b;
    b.from = 0.0;
    b.to = 10.0;
    b.layers = {"rocks"};
    BakedItem it;
    it.x = 5.0;
    it.z = 3.0;
    b.items = {it};
    road.baked = std::vector<BakedStretch>{b};
    scene.recipe.steps = {road};
    ScatterLayer rocks;
    rocks.name = "rocks";
    rocks.items.resize(1);
    rocks.graph = ScatterGraph{}; // (reads no paths)
    const std::vector<ScatterLayer> layers = {rocks};
    const ScatterFeatureInputs in = scatter_feature_inputs(scene, layers);
    GIANT_CHECK(in.lines.size() == 1);
    const ScatterFeatures f = make_scatter_features(in);
    GIANT_CHECK(f.baked.size() == 1 && f.baked_layers.size() == 1 && f.baked_layers[0] == "rocks");
    GIANT_CHECK(!scatter_world_changed(in, scene, layers));
    // A crush taking the item out is a change the scatter sees.
    scene.recipe.steps[0].baked.edit()[0].items.clear();
    GIANT_CHECK(scatter_world_changed(in, scene, layers));
}

GIANT_TEST("roads: baked floats are saved short and read back exactly, over many values") {
    RecipeStep road = trail_step();
    BakedStretch b;
    b.from = 0.0;
    b.to = 1.0;
    b.layers = {"rocks"};
    u32 state = 12345u;
    const auto next = [&state] {
        state = state * 1664525u + 1013904223u;
        return static_cast<float>(state >> 8) / 16777216.0f; // [0, 1)
    };
    for (int k = 0; k < 2000; ++k) {
        BakedItem it;
        it.x = 1000.0 * static_cast<double>(next());
        it.z = -1000.0 * static_cast<double>(next());
        it.scale = 0.01f + 10.0f * next();
        it.yaw = 6.2831853f * next() - 3.14159265f;
        it.align = next();
        it.sink = 0.3f * next() - 0.1f;
        b.items.push_back(it);
    }
    road.baked = std::vector<BakedStretch>{b};
    GroundRecipe recipe;
    recipe.steps = {road};
    GroundRecipe back;
    const std::string text = save_ground_recipe(recipe);
    GIANT_CHECK(!load_ground_recipe(text, back).has_value());
    GIANT_CHECK(back == recipe);
    // (Short: no float written with a double's 17 digits.)
    GIANT_CHECK(text.size() < 2000u * 130u);
}

GIANT_TEST("roads: a picture of a road is told from a tile, whole or half, either way round, its bare surface found between its lines") {
    // An image `solid` from a slice to another, tarmac but for lines and verges; the other way it is even.
    struct Line {
        usize at = 0;
        float share = 1.0f; // of the slice
    };
    const Vec3 tarmac{0.34f, 0.34f, 0.35f}, dirt{0.40f, 0.31f, 0.22f};
    const auto image = [&](usize solid, usize solid_end, usize verge, usize verge_end, std::initializer_list<Line> lines, float uneven = 0.0f) {
        ImageProfile p;
        for (usize k = 0; k < p.size(); ++k) {
            const float wave = uneven * static_cast<float>((k * 7) % 5) * 0.25f;
            p[k].color = (k < verge || k >= verge_end ? dirt : tarmac) + Vec3{wave, wave, wave};
            p[k].alpha = k >= solid && k < solid_end ? 1.0f : 0.0f;
        }
        for (const Line& l : lines) p[l.at].color = p[l.at].color * (1.0f - l.share) + Vec3{0.8f, 0.8f, 0.8f} * l.share;
        return p;
    };
    ImageProfile even; // (what an image shows along the road: one colour, one alpha)
    for (ImageSlice& s : even) s = {tarmac, 0.8f};
    const auto near = [](float a, usize slice) { return std::abs(a - static_cast<float>(slice) / 64.0f) < 1e-6f; };
    using Kind = RoadImageKind;
    using Way = RoadImageWay;
    // A whole road running up the image, lines beside its verges and a dashed one in its middle: the
    // bare part is one lane, clear of the slices beside the lines.
    const ImageProfile whole = image(6, 58, 10, 54, {{12}, {51}, {32, 0.4f}});
    RoadImageFit fit = fit_road_image(Kind::automatic, Way::automatic, false, whole, even);
    GIANT_CHECK(fit.strip && !fit.half && !fit.turned && near(fit.from, 6) && near(fit.to, 58));
    GIANT_CHECK(near(fit.plain_from, 14) && near(fit.plain_to, 31));
    // The same picture lying on its side.
    RoadImageFit lying = fit_road_image(Kind::automatic, Way::automatic, false, even, whole);
    GIANT_CHECK(lying.turned);
    lying.turned = false;
    GIANT_CHECK(lying == fit);
    // Half a road, its middle at the image's start with a thin line of its own there (as packs keep a centre
    // line), or at its end.
    ImageProfile half = image(3, 53, 0, 46, {{42, 0.5f}});
    half[0].alpha = 0.4f;
    half[0].color = {0.8f, 0.8f, 0.8f};
    half[1].alpha = 0.3f;
    fit = fit_road_image(Kind::automatic, Way::automatic, false, even, half);
    GIANT_CHECK(fit.strip && fit.half && fit.turned && near(fit.from, 0) && near(fit.to, 53));
    GIANT_CHECK(near(fit.plain_from, 3) && near(fit.plain_to, 41));
    std::reverse(half.begin(), half.end());
    fit = fit_road_image(Kind::automatic, Way::automatic, false, even, half);
    GIANT_CHECK(fit.half && near(fit.from, 64) && near(fit.to, 11) && near(fit.plain_from, 23) && near(fit.plain_to, 61));
    // Its middle the other way when told.
    const RoadImageFit swapped = fit_road_image(Kind::automatic, Way::automatic, true, even, half);
    GIANT_CHECK(swapped.half && near(swapped.from, 11) && near(swapped.to, 61) && swapped.plain_from == fit.plain_from);
    GIANT_CHECK(near(fit_road_image(Kind::automatic, Way::automatic, true, whole, even).from, 58));
    // A whole road a slice or two off the image's middle is no half, however few slices one side has past it.
    for (usize first = 1; first <= 6; ++first) {
        fit = fit_road_image(Kind::automatic, Way::automatic, false, image(first, 58, 10, 54, {{12}, {51}}), even);
        GIANT_CHECK(fit.strip && !fit.half && near(fit.from, first));
        fit = fit_road_image(Kind::automatic, Way::automatic, false, image(6, 64 - first, 10, 54, {{12}, {51}}), even);
        GIANT_CHECK(fit.strip && !fit.half && near(fit.to, 64 - first));
    }
    // A verge that thins out slowly and is never quite gone at the image's sides (concrete and gravel roads
    // as packs ship them: 0.13 to 0.92 and back to 0.11): the road where it is half there or more.
    ImageProfile slow = image(0, 64, 14, 49, {});
    for (usize k = 0; k < 64; ++k) {
        const float in = static_cast<float>(std::min(k, 63 - k));
        slow[k].alpha = std::min(0.92f, in < 7.0f ? 0.12f + 0.03f * in : 0.38f + 0.06f * (in - 7.0f));
    }
    ImageProfile along = even;
    for (usize k = 0; k < 64; ++k) along[k].alpha = 0.65f + 0.01f * static_cast<float>(k % 5);
    fit = fit_road_image(Kind::automatic, Way::automatic, false, along, slow);
    GIANT_CHECK(fit.strip && !fit.half && fit.turned && near(fit.from, 9) && near(fit.to, 55));
    GIANT_CHECK(fit.plain_from >= 15.0f / 64.0f && fit.plain_to <= 48.0f / 64.0f && fit.plain_to - fit.plain_from > 0.4f);
    // (On one side alone that is no half: nor is one never under a quarter.)
    ImageProfile lone = slow;
    for (usize k = 32; k < 64; ++k) lone[k].alpha = 0.92f;
    GIANT_CHECK(!fit_road_image(Kind::automatic, Way::automatic, false, along, lone).strip);
    for (ImageSlice& s : slow) s.alpha = std::max(s.alpha, 0.25f);
    GIANT_CHECK(!fit_road_image(Kind::automatic, Way::automatic, false, along, slow).strip);
    // Half a road whose centre line, with the gaps in it, comes to the road's own grey: see-through
    // there, it is no bare road (its fringe was drawn as a faint line across crossings).
    ImageProfile worn_line = image(0, 53, 0, 53, {});
    worn_line[0].alpha = 0.42f, worn_line[1].alpha = 0.45f, worn_line[2].alpha = 0.83f;
    fit = fit_road_image(Kind::automatic, Way::automatic, false, even, worn_line);
    GIANT_CHECK(fit.half && fit.from == 0.0f && near(fit.plain_from, 4) && near(fit.plain_to, 53));
    // Half a road said to be one, with no alpha to tell: its verge's side by its colour, either end.
    GIANT_CHECK(fit_road_image(Kind::half, Way::up, false, image(0, 64, 0, 48, {{44}}), even).from == 0.0f);
    fit = fit_road_image(Kind::half, Way::up, false, image(0, 64, 16, 64, {{19}}), even);
    GIANT_CHECK(fit.from == 1.0f && fit.to == 0.0f && near(fit.plain_from, 21) && fit.plain_to == 1.0f);
    // Tiles stay tiles: no alpha, whatever is painted on them; holes all over; a decal, faded all round.
    GIANT_CHECK(!fit_road_image(Kind::automatic, Way::automatic, false, image(0, 64, 10, 54, {{12}, {51}}), even).strip);
    GIANT_CHECK(!fit_road_image(Kind::automatic, Way::automatic, false, whole, whole).strip);
    GIANT_CHECK(!fit_road_image(Kind::automatic, Way::automatic, false, image(28, 36, 0, 64, {}), even).strip); // (a line's own decal)
    ImageProfile leaves = even;
    for (usize k = 0; k < 64; ++k) leaves[k].alpha = k % 3 == 0 ? 0.6f : 0.3f;
    GIANT_CHECK(!fit_road_image(Kind::automatic, Way::automatic, false, leaves, leaves).strip);
    GIANT_CHECK(fit_road_image(Kind::tile, Way::up, false, whole, even) == RoadImageFit{});
    // Said to be one: without alpha the way it changes most is across it; the way may be said too.
    const ImageProfile painted = image(0, 64, 10, 54, {{12}, {51}});
    fit = fit_road_image(Kind::whole, Way::automatic, false, even, painted);
    GIANT_CHECK(fit.strip && fit.turned && fit.from == 0.0f && fit.to == 1.0f && near(fit.plain_from, 14) && near(fit.plain_to, 50));
    GIANT_CHECK(!fit_road_image(Kind::whole, Way::up, false, even, painted).turned);
    GIANT_CHECK(fit_road_image(Kind::half, Way::automatic, false, even, painted).half);
    // An uneven surface with nothing painted is bare from side to side; a line on it still ends it.
    fit = fit_road_image(Kind::whole, Way::up, false, image(0, 64, 0, 64, {}, 0.04f), even);
    GIANT_CHECK(fit.plain_from == 0.0f && fit.plain_to == 1.0f);
    fit = fit_road_image(Kind::whole, Way::up, false, image(0, 64, 0, 64, {{20, 0.5f}}, 0.04f), even);
    GIANT_CHECK(near(fit.plain_from, 22) && fit.plain_to == 1.0f);
    // Its surface darkens towards the lines beside it: the ends that do are left out, never more than
    // a third of it each.
    ImageProfile shaded = image(0, 64, 0, 64, {{4}, {60}});
    for (usize k = 5; k < 60; ++k) {
        const usize off = std::min(k - 4, 60 - k);
        if (off < 9) shaded[k].color = shaded[k].color * (0.94f + 0.0066f * static_cast<float>(off));
    }
    fit = fit_road_image(Kind::whole, Way::up, false, shaded, even);
    std::printf("    a road darker towards its lines: bare from %.1f to %.1f of 64\n", static_cast<double>(fit.plain_from) * 64.0, static_cast<double>(fit.plain_to) * 64.0);
    GIANT_CHECK(fit.plain_from >= 9.0f / 64.0f && fit.plain_from <= 14.0f / 64.0f);
    GIANT_CHECK(fit.plain_to <= 56.0f / 64.0f && fit.plain_to >= 51.0f / 64.0f);
    for (usize k = 5; k < 60; ++k) shaded[k].color = tarmac * (0.95f + 0.1f * static_cast<float>(k) / 64.0f); // (one side to the other)
    fit = fit_road_image(Kind::whole, Way::up, false, shaded, even);
    GIANT_CHECK(fit.plain_to - fit.plain_from > 0.4f);
    // Its normal map leans beside the lines, level in between: the level part alone; leaning all
    // over, a third of it is kept.
    ImageProfile leaning = image(0, 64, 0, 64, {{4}, {60}});
    for (usize k = 5; k < 60; ++k) leaning[k].lean = k < 20 ? -0.07f : k >= 48 ? 0.09f : 0.01f;
    fit = fit_road_image(Kind::whole, Way::up, false, leaning, even);
    std::printf("    leaning beside its lines: bare from %.1f to %.1f of 64\n", static_cast<double>(fit.plain_from) * 64.0, static_cast<double>(fit.plain_to) * 64.0);
    GIANT_CHECK(fit.plain_from >= 18.0f / 64.0f && fit.plain_from <= 21.0f / 64.0f);
    GIANT_CHECK(fit.plain_to <= 50.0f / 64.0f && fit.plain_to >= 47.0f / 64.0f);
    for (usize k = 5; k < 60; ++k) leaning[k].lean = 0.09f;
    fit = fit_road_image(Kind::whole, Way::up, false, leaning, even);
    GIANT_CHECK(fit.plain_to - fit.plain_from >= 16.0f / 64.0f && fit.plain_to - fit.plain_from <= 21.0f / 64.0f);
    // All stripes: no bare part (the picture is drawn as it is at crossings).
    ImageProfile stripes = even;
    for (usize k = 0; k < 64; k += 3) stripes[k].color = {0.9f, 0.9f, 0.9f};
    fit = fit_road_image(Kind::whole, Way::up, false, stripes, even);
    GIANT_CHECK(fit.plain_from == 0.0f && fit.plain_to == 0.0f);
    // How long it is: unstretched, whatever part of the image the road takes.
    GIANT_CHECK(std::abs(road_image_length({true, false, false, 0.0f, 1.0f}, 8.0f, 1.0f) - 8.0f) < 1e-5f);
    GIANT_CHECK(std::abs(road_image_length({true, false, false, 0.25f, 0.75f}, 8.0f, 0.5f) - 32.0f) < 1e-4f);
    GIANT_CHECK(std::abs(road_image_length({true, true, true, 1.0f, 0.2f}, 8.0f, 2.0f) - 10.0f) < 1e-4f);
    GIANT_CHECK(road_image_length({}, 8.0f, 1.0f) == 0.0f && road_image_length({true}, 0.0f, 1.0f) == 0.0f);
}

GIANT_TEST("surfaced paths followed through any edits are those worked out anew, tiles and all, and only what differs is told") {
    u32 seed = 3;
    const auto pick = [&seed](double low, double high) {
        seed = seed * 1664525u + 1013904223u;
        return low + (high - low) * static_cast<double>(seed >> 8) / 16777216.0;
    };
    const auto step = [&] {
        RecipeStep s;
        s.kind = RecipeStepKind::path;
        s.surface = pick(0, 10) < 1.0 ? PathSurface::plain : pick(0, 1) < 0.5 ? PathSurface::road : PathSurface::trail;
        s.layer = static_cast<u32>(pick(0, 2.99));
        s.edge = static_cast<float>(pick(0, 3));
        const int n = 2 + static_cast<int>(pick(0, 4));
        for (int i = 0; i < n; ++i) s.path.push_back({pick(-600, 600), pick(-600, 600), static_cast<float>(pick(2, 9))});
        return s;
    };
    GroundRecipe recipe;
    for (int i = 0; i < 12; ++i) recipe.steps.push_back(step());
    for (const bool painted_only : {false, true}) {
        const auto anew = [&] {
            std::vector<SurfacedPath> all = surfaced_paths(recipe);
            if (painted_only) std::erase_if(all, [](const SurfacedPath& p) { return p.layer == 0; });
            return all;
        };
        std::vector<SurfacedPath> paths = anew();
        PathTiles tiles = path_tiles(paths, 64.0);
        for (int edit = 0; edit < 50; ++edit) {
            for (int more = pick(0, 1) < 0.2 ? 3 : 1; more > 0; --more) {
                const usize k = static_cast<usize>(pick(0, static_cast<double>(recipe.steps.size()) - 0.001));
                const auto at = recipe.steps.begin() + static_cast<std::ptrdiff_t>(k);
                const double what = pick(0, 6);
                if (what < 3.0) {
                    recipe.steps[k].path[0].x += pick(-30, 30);
                } else if (what < 3.5) {
                    recipe.steps[k].enabled = !recipe.steps[k].enabled;
                } else if (what < 4.0) {
                    recipe.steps[k].layer = static_cast<u32>(pick(0, 2.99));
                } else if (what < 4.7) {
                    recipe.steps.insert(at, step());
                } else if (what < 5.4 && recipe.steps.size() > 5) {
                    recipe.steps.erase(at);
                } else {
                    std::swap(recipe.steps[k], recipe.steps[0]);
                }
            }
            const std::vector<SurfacedPath> before = paths;
            const PathTiles tiles_before = tiles;
            const PathsChange change = follow_surfaced_paths(paths, recipe, painted_only);
            const std::vector<SurfacedPath> want = anew();
            GIANT_CHECK(paths == want && change.any == !(before == want));
            GIANT_CHECK(change.changed.size() == change.was.size());
            for (usize i = 0; i < change.changed.size(); ++i) GIANT_CHECK(change.was[i] == before[change.changed[i]]);
            for (usize k = 0; k < paths.size(); ++k) GIANT_CHECK(paths[k].line.size() == want[k].line.size() && paths[k].x0 == want[k].x0);
            std::vector<CellCoord> told = follow_path_tiles(tiles, paths, change, 64.0);
            const PathTiles tiles_want = path_tiles(want, 64.0);
            GIANT_CHECK(tiles.size() == tiles_want.size());
            for (const auto& [c, t] : tiles_want) GIANT_CHECK(tiles.contains(c) && tiles.at(c).key == t.key && tiles.at(c).runs == t.runs);
            std::vector<CellCoord> differ = changed_path_tiles(tiles_before, tiles_want);
            const auto by = [](CellCoord a, CellCoord b) { return a.z != b.z ? a.z < b.z : a.x < b.x; };
            std::sort(told.begin(), told.end(), by);
            std::sort(differ.begin(), differ.end(), by);
            GIANT_CHECK(told == differ);
        }
    }
}
