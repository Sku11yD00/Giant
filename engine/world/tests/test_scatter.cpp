// Scatter: placements by rule over the ground, cell by cell, the same every time.
#include "giant/world/scatter.h"
#include "giant/world/road_props.h"
#include "giant/world/scatter_graph.h"

#include "giant_test.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cmath>
#include <string>

using namespace giant;
using namespace giant::world;

namespace {

// Flat ground at `height` over cells x0..x1, z0..z1.
Terrain flat(i32 x0, i32 z0, i32 x1, i32 z1, float height = 0.0f, u32 samples = 16) {
    Terrain t;
    t.set_samples(samples);
    for (i32 z = z0; z <= z1; ++z) {
        for (i32 x = x0; x <= x1; ++x) t.set({x, z}, Terrain::Heights(usize{samples} * samples, height));
    }
    return t;
}

ScatterLayer rocks(float spacing = 4.0f) {
    ScatterLayer l;
    l.name = "rocks";
    l.spacing = spacing;
    ScatterItem a;
    a.shape = Shape::sphere;
    ScatterItem b;
    b.shape = Shape::cube;
    b.weight = 3.0f;
    b.scale_min = 0.5f;
    b.scale_max = 2.0f;
    l.items = {a, b};
    return l;
}

std::vector<ScatterPoint> points(const ScatterLayer& l, const Terrain& t, CellCoord c) {
    std::vector<ScatterPoint> out;
    scatter_cell(std::span<const ScatterLayer>(&l, 1), 0, t, c, out);
    return out;
}

bool same(const std::vector<ScatterPoint>& a, const std::vector<ScatterPoint>& b) {
    if (a.size() != b.size()) return false;
    for (usize k = 0; k < a.size(); ++k) {
        if (a[k].item != b[k].item || !(a[k].transform == b[k].transform)) return false;
    }
    return true;
}

} // namespace

GIANT_TEST("scatter: a cell's points are the same every time, apart by spacing, on the ground, by weight") {
    const Terrain t = flat(-1, -1, 1, 1, 5.0f);
    const ScatterLayer l = rocks();
    const std::vector<ScatterPoint> p = points(l, t, {0, 0});
    GIANT_CHECK(same(p, points(l, t, {0, 0})));
    GIANT_CHECK(p.size() == 16 * 16); // density 1: a point a square
    GIANT_CHECK(scatter_candidates(l, {0, 0}) == 17 * 17);
    usize cubes = 0;
    for (const ScatterPoint& a : p) {
        GIANT_CHECK(cell_of(a.transform.position) == (CellCoord{0, 0}));
        GIANT_CHECK(a.transform.position.y == 5.0);
        cubes += a.item == 1 ? 1 : 0;
        if (a.item == 1) GIANT_CHECK(a.transform.scale.x >= 0.5f && a.transform.scale.x <= 2.0f);
        for (const ScatterPoint& b : p) {
            if (&a == &b) continue;
            const double d = std::hypot(a.transform.position.x - b.transform.position.x,
                                        a.transform.position.z - b.transform.position.z);
            GIANT_CHECK(d >= 4.0 * (1.0 - 0.9) - 1e-9);
        }
    }
    GIANT_CHECK(cubes > p.size() / 2 && cubes < p.size()); // weight 3 to 1: about 3/4
    // Another seed: other points.
    ScatterLayer other = l;
    other.seed = 2;
    GIANT_CHECK(!same(p, points(other, t, {0, 0})));
    // Nothing without a tile, items, or when hidden.
    GIANT_CHECK(points(l, t, {5, 5}).empty());
    other = l;
    other.visible = false;
    GIANT_CHECK(points(other, t, {0, 0}).empty());
}

GIANT_TEST("scatter: a cell does not depend on tiles further than its neighbours, and cells share no point") {
    const ScatterLayer l = rocks(3.0f); // squares cross cell edges
    const Terrain small = flat(-1, -1, 1, 1);
    const Terrain big = flat(-4, -4, 4, 4);
    GIANT_CHECK(same(points(l, small, {0, 0}), points(l, big, {0, 0})));
    // Neighbouring cells together hold every square's point once.
    usize total = 0;
    for (i32 z = -1; z <= 1; ++z) {
        for (i32 x = -1; x <= 1; ++x) total += points(l, big, {x, z}).size();
    }
    GIANT_CHECK(total == 64 * 64); // 192 m / 3 m = 64 squares a side
}

GIANT_TEST("scatter: density, clumps, area, height and slope choose where") {
    const Terrain t = flat(0, 0, 0, 0, 10.0f);
    ScatterLayer l = rocks(1.0f);
    const usize all = points(l, t, {0, 0}).size();
    GIANT_CHECK(all == 64 * 64);
    l.density = 0.25f;
    const usize quarter = points(l, t, {0, 0}).size();
    GIANT_CHECK(quarter > all / 5 && quarter < all / 3);
    l.density = 1.0f;
    l.clump_size = 16.0f;
    l.clumping = 1.0f;
    const usize clumped = points(l, t, {0, 0}).size();
    GIANT_CHECK(clumped > all / 10 && clumped < all * 9 / 10);
    l.clumping = 0.0f;
    l.area = ScatterArea{10.0, 10.0, 20.0, 30.0};
    for (const ScatterPoint& p : points(l, t, {0, 0})) {
        GIANT_CHECK(p.transform.position.x >= 10.0 && p.transform.position.x <= 20.0);
        GIANT_CHECK(p.transform.position.z >= 10.0 && p.transform.position.z <= 30.0);
    }
    GIANT_CHECK(points(l, t, {0, 0}).size() > 150 && points(l, t, {0, 0}).size() < 250);
    l.area.reset();
    l.height_min = 11.0f;
    GIANT_CHECK(points(l, t, {0, 0}).empty());
    l.height_min = 9.0f;
    l.height_max = 11.0f;
    GIANT_CHECK(points(l, t, {0, 0}).size() == all);
    // A 45 degree slope: kept by slope 40 to 50 only.
    Terrain hill;
    hill.set_samples(16);
    Terrain::Heights h(256);
    for (usize j = 0; j < 16; ++j) {
        for (usize i = 0; i < 16; ++i) h[j * 16 + i] = static_cast<float>(i) * 4.0f; // rises 4 m a 4 m sample
    }
    hill.set({0, 0}, h);
    l.height_min = -10000.0f;
    l.height_max = 10000.0f;
    l.area = ScatterArea{4.0, 4.0, 56.0, 60.0}; // off the tile's edges, where the slope stops
    l.slope_max = 30.0f;
    GIANT_CHECK(points(l, hill, {0, 0}).empty());
    l.slope_min = 40.0f;
    l.slope_max = 50.0f;
    const std::vector<ScatterPoint> on_slope = points(l, hill, {0, 0});
    GIANT_CHECK(!on_slope.empty());
    for (const ScatterPoint& p : on_slope) {
        GIANT_CHECK(std::fabs(p.transform.position.y - p.transform.position.x) < 1e-3); // on the surface
    }
}

GIANT_TEST("scatter: the ground's slope holds at its edge") {
    Terrain hill;
    hill.set_samples(16);
    Terrain::Heights h(256);
    for (usize j = 0; j < 16; ++j) {
        for (usize i = 0; i < 16; ++i) h[j * 16 + i] = static_cast<float>(i) * 4.0f;
    }
    hill.set({0, 0}, h);
    for (const double x : {0.5, 2.0, 30.0}) { // x - 4 off the ground for the first two
        const std::optional<Vec3> n = ground_normal(hill, x, 30.0, 4.0);
        GIANT_CHECK(n.has_value() && std::fabs(n->y - std::sqrt(0.5f)) < 1e-4f);
    }
}

GIANT_TEST("scatter: items stand upright or along the ground, sunk by their scale") {
    Terrain hill;
    hill.set_samples(16);
    Terrain::Heights h(256);
    for (usize j = 0; j < 16; ++j) {
        for (usize i = 0; i < 16; ++i) h[j * 16 + i] = static_cast<float>(i) * 4.0f;
    }
    hill.set({0, 0}, h);
    ScatterLayer l;
    l.name = "boulders";
    l.spacing = 8.0f;
    l.area = ScatterArea{8.0, 8.0, 56.0, 56.0};
    ScatterItem item;
    item.align = 1.0f;
    item.sink = 0.5f;
    item.scale_min = item.scale_max = 2.0f;
    l.items = {item};
    const std::vector<ScatterPoint> p = points(l, hill, {0, 0});
    GIANT_CHECK(!p.empty());
    for (const ScatterPoint& a : p) {
        const Vec3 up = rotate(a.transform.rotation, {0.0f, 1.0f, 0.0f});
        const float s = std::sqrt(0.5f);
        GIANT_CHECK(std::fabs(up.x + s) < 1e-3f && std::fabs(up.y - s) < 1e-3f); // the normal of a 45 degree rise
        GIANT_CHECK(std::fabs(a.transform.position.y - (a.transform.position.x - 1.0)) < 1e-3); // 0.5 m x 2
    }
    l.items[0].align = 0.0f;
    for (const ScatterPoint& a : points(l, hill, {0, 0})) {
        const Vec3 up = rotate(a.transform.rotation, {0.0f, 1.0f, 0.0f});
        GIANT_CHECK(up.y > 0.9999f);
    }
}

GIANT_TEST("scatter: layers are checked, and saved with scenes and worlds") {
    ScatterLayer l = rocks();
    GIANT_CHECK(!check_scatter_layer(l).has_value());
    ScatterLayer bad = l;
    bad.spacing = 0.1f;
    GIANT_CHECK(check_scatter_layer(bad).has_value());
    bad = l;
    bad.items[0].shape = Shape::mesh; // no file
    GIANT_CHECK(check_scatter_layer(bad).has_value());
    bad = l;
    bad.slope_min = 50.0f;
    bad.slope_max = 10.0f;
    GIANT_CHECK(check_scatter_layer(bad).has_value());
    bad = l;
    bad.items.clear();
    GIANT_CHECK(check_scatter_layer(bad).has_value());
    bad = l;
    bad.clump_size = 1e-30f; // a lattice too fine to count
    GIANT_CHECK(check_scatter_layer(bad).has_value());
    bad.clump_size = 1.0f;
    GIANT_CHECK(!check_scatter_layer(bad).has_value());
    bad = l;
    bad.items[0].mesh = "assets/rock.glb"; // a sphere with a mesh
    GIANT_CHECK(check_scatter_layer(bad).has_value());
    bad = l;
    bad.items[0].tree = ScatterTree{.trunk_radius = 1.0f, .height = 1.5f}; // shorter than it is wide
    GIANT_CHECK(check_scatter_layer(bad).has_value());
    bad.items[0].tree = ScatterTree{.snap = -1.0f};
    GIANT_CHECK(check_scatter_layer(bad).has_value());
    bad.items[0].tree = ScatterTree{.strength = -1.0f};
    GIANT_CHECK(check_scatter_layer(bad).has_value());
    bad.items[0].tree = ScatterTree{};
    GIANT_CHECK(!check_scatter_layer(bad).has_value());

    Scene scene;
    l.area = ScatterArea{-5.5, 2.0, 100.0, 200.25};
    l.clump_size = 30.0f;
    l.clumping = 0.5f;
    l.slope_max = 35.0f;
    l.seed = 77;
    l.items[1].shape = Shape::mesh;
    l.items[1].mesh = "assets/rock.glb";
    l.items[0].material.base_color = {0.25f, 0.5f, 0.75f};
    l.items[0].align = 0.5f;
    l.items[0].sink = 0.25f;
    l.items[0].tree = ScatterTree{.trunk_radius = 0.4f, .height = 18.5f, .strength = 5000.0f, .snap = 4.0f};
    scene.scatter.push_back(l);
    ScatterLayer grass;
    grass.name = "grass";
    grass.spacing = 0.5f;
    grass.items = {ScatterItem{}};
    grass.items[0].shape = Shape::kit;
    grass.items[0].kit = "tuft";
    grass.visible = false;
    Kit tuft;
    tuft.name = "tuft";
    tuft.pieces.push_back({});
    scene.kits.push_back(tuft);
    scene.scatter.push_back(grass);
    Scene loaded;
    GIANT_CHECK(!load_scene(save_scene(scene), loaded).has_value());
    GIANT_CHECK(loaded.scatter == scene.scatter);
    WorldIndex world;
    world.kits = scene.kits;
    world.scatter = scene.scatter;
    WorldIndex back;
    GIANT_CHECK(!load_world_index(save_world_index(world), back).has_value());
    GIANT_CHECK(back.scatter == world.scatter);
    // Strict: a bad value, a name used twice.
    std::string text = save_scene(scene);
    std::string twice = text;
    twice.replace(twice.find("\"grass\""), 7, "\"rocks\"");
    GIANT_CHECK(load_scene(twice, loaded).has_value());
    std::string slow = text;
    slow.replace(slow.find("\"spacing\": 0.5"), 14, "\"spacing\": 0.1");
    GIANT_CHECK(load_scene(slow, loaded).has_value());
    GIANT_CHECK(text.find("\"tree\"") != std::string::npos);
    std::string weak_tree = text;
    weak_tree.replace(weak_tree.find("\"height\": 18.5"), 14, "\"height\": 0.01");
    GIANT_CHECK(load_scene(weak_tree, loaded).has_value());
    std::string no_kit = text;
    no_kit.replace(no_kit.find("\"tuft\""), 6, "\"nokit\"");
    GIANT_CHECK(load_scene(no_kit, loaded).has_value()); // a kit item names one of the scene's kits
    GIANT_CHECK(loaded.scatter == scene.scatter); // unchanged by a failed load
}

GIANT_TEST("scatter: a cell's canopy stands for the points scatter_cell places, none kept") {
    const Terrain t = flat(-1, -1, 1, 1, 5.0f);
    // Spheres four metres across, one to a square of 8 m, on an even grid.
    ScatterLayer l;
    l.name = "bushes";
    l.spacing = 8.0f;
    l.jitter = 0.0f;
    ScatterItem i;
    i.shape = Shape::sphere;
    i.scale_min = i.scale_max = 4.0f;
    l.items = {i};
    const std::vector<ScatterLayer> layers{l};
    const std::vector<std::vector<ScatterShape>> shapes{{ScatterShape{0.5f, 0.5f, {0.2f, 0.6f, 0.1f}, 1.0f}}};
    const Canopy c = scatter_canopy(layers, shapes, t, {0, 0});
    GIANT_CHECK(!c.empty() && c.points == points(l, t, {0, 0}).size() && c.points == 64);
    for (const CanopyColumn& col : c.columns) {
        // Each square: the ground, the bush's height (0.5 x 4), its colour, and its round footprint's share (pi r^2 / 64).
        GIANT_CHECK(std::fabs(col.ground - 5.0f) < 1e-4f && std::fabs(col.height - 2.0f) < 1e-4f && std::fabs(col.color.y - 0.6f) < 1e-5f &&
                    std::fabs(col.cover - 12.566f / 64.0f) < 1e-3f);
    }
    // The same every time; a crown lets light through; no shape, or one under a metre high: no trace.
    const Canopy again = scatter_canopy(layers, shapes, t, {0, 0});
    GIANT_CHECK(again.points == c.points && again.columns[9].cover == c.columns[9].cover && again.columns[9].ground == c.columns[9].ground);
    std::vector<std::vector<ScatterShape>> thin = shapes;
    thin[0][0].coverage = 0.5f;
    GIANT_CHECK(std::fabs(scatter_canopy(layers, thin, t, {0, 0}).columns[0].cover - c.columns[0].cover * 0.5f) < 1e-5f);
    // (Its share of evergreens: none here, all of it where the thing is one.)
    std::vector<std::vector<ScatterShape>> pines = shapes;
    pines[0][0].stays = 0.75f;
    pines[0][0].grass = 0.25f;
    const CanopyColumn mixed = scatter_canopy(layers, pines, t, {0, 0}).columns[0];
    GIANT_CHECK(c.columns[0].stays == 0.0f && c.columns[0].grass == 0.0f && std::fabs(mixed.stays - 0.75f) < 1e-4f && std::fabs(mixed.grass - 0.25f) < 1e-4f);
    std::vector<std::vector<ScatterShape>> low = shapes;
    low[0][0].height = 0.2f;
    GIANT_CHECK(scatter_canopy(layers, low, t, {0, 0}).empty() && scatter_canopy(layers, low, t, {0, 0}).points == 0);
    GIANT_CHECK(scatter_canopy(layers, {}, t, {0, 0}).empty());
    const std::vector<std::vector<ScatterShape>> none{{}};
    GIANT_CHECK(scatter_canopy(layers, none, t, {0, 0}).empty()); // (an item past the shapes given)
    // A thing wider than a square is shared among those it lies over, clipped at the cell's edge: one tower
    // 40 m across at the cell's middle covers the squares about it and none at the corners.
    ScatterLayer towers = l;
    towers.spacing = 64.0f;
    towers.items[0].scale_min = towers.items[0].scale_max = 40.0f;
    const std::vector<ScatterLayer> wide{towers};
    const Canopy w = scatter_canopy(wide, shapes, t, {0, 0});
    double cover = 0.0;
    for (const CanopyColumn& col : w.columns) cover += static_cast<double>(col.cover);
    GIANT_CHECK(w.points == 1 && w.columns[3 * 8 + 3].cover == 1.0f && w.columns[4 * 8 + 4].cover == 1.0f && w.columns[0].cover == 0.0f &&
                w.columns[63].cover == 0.0f && std::fabs(cover * 64.0 - 3.14159265 * 20.0 * 20.0) < 1.0);
    // The rules still choose where: ground too high for the layer leaves the cell empty; sunk things stand lower.
    ScatterLayer lowland = l;
    lowland.height_max = 2.0f;
    GIANT_CHECK(scatter_canopy(std::vector<ScatterLayer>{lowland}, shapes, t, {0, 0}).empty());
    ScatterLayer sunk = l;
    sunk.items[0].sink = 0.25f;
    GIANT_CHECK(std::fabs(scatter_canopy(std::vector<ScatterLayer>{sunk}, shapes, t, {0, 0}).columns[5].height - 1.0f) < 1e-4f);
    // Coarse ground with no tile at the cell itself still gives a canopy (a far chunk is 512 m wide).
    Terrain coarse(512.0);
    coarse.set_samples(32);
    coarse.set({0, 0}, Terrain::Heights(32 * 32, 7.0f));
    const Canopy far_cell = scatter_canopy(layers, shapes, coarse, {5, 3});
    GIANT_CHECK(far_cell.points == 64 && std::fabs(far_cell.columns[20].ground - 7.0f) < 1e-4f);
}

GIANT_TEST("scatter: an outline keeps a layer inside it, with or without an area") {
    const Terrain t = flat(0, 0, 0, 0);
    ScatterLayer l = rocks(1.0f);
    // A triangle with its corners at (0, 0), (64, 0) and (0, 64): half the cell.
    l.outline = {{0.0, 0.0}, {64.0, 0.0}, {0.0, 64.0}};
    GIANT_CHECK(!check_scatter_layer(l).has_value());
    const std::vector<ScatterPoint> p = points(l, t, {0, 0});
    GIANT_CHECK(p.size() > 64 * 64 * 45 / 100 && p.size() < 64 * 64 * 55 / 100);
    for (const ScatterPoint& a : p) GIANT_CHECK(a.transform.position.x + a.transform.position.z <= 64.0 + 1e-9);
    // With an area too: inside both.
    l.area = ScatterArea{0.0, 0.0, 32.0, 64.0};
    for (const ScatterPoint& a : points(l, t, {0, 0})) {
        GIANT_CHECK(a.transform.position.x <= 32.0 && a.transform.position.x + a.transform.position.z <= 64.0 + 1e-9);
    }
    // Checked: 3 or more points, finite; none at all is everywhere.
    ScatterLayer bad = rocks();
    bad.outline = {{0.0, 0.0}, {1.0, 1.0}};
    GIANT_CHECK(check_scatter_layer(bad).has_value());
    bad.outline = {{0.0, 0.0}, {1.0, 1.0}, {std::nan(""), 0.0}};
    GIANT_CHECK(check_scatter_layer(bad).has_value());
    bad.outline.clear();
    GIANT_CHECK(!check_scatter_layer(bad).has_value() && points(bad, t, {0, 0}).size() == 16 * 16);
}

GIANT_TEST("scatter: a layer keeps its distance from the points of layers it avoids, across cell edges") {
    const Terrain t = flat(-1, -1, 1, 1);
    ScatterLayer trees = rocks(10.0f);
    trees.name = "trees";
    ScatterLayer bushes = rocks(1.5f);
    bushes.name = "bushes";
    bushes.seed = 9;
    std::vector<ScatterLayer> layers{trees, bushes};
    const auto cell_points = [&](usize layer, CellCoord c) {
        std::vector<ScatterPoint> out;
        scatter_cell(layers, static_cast<u32>(layer), t, c, out);
        return out;
    };
    const usize all = cell_points(1, {0, 0}).size();
    layers[1].avoid = {{"trees", 3.0f}};
    GIANT_CHECK(!check_scatter_layers(layers).has_value());
    // Every tree near the cell, its neighbours' too.
    std::vector<ScatterPoint> near_trees;
    for (i32 z = -1; z <= 1; ++z) {
        for (i32 x = -1; x <= 1; ++x) {
            const std::vector<ScatterPoint> p = cell_points(0, {x, z});
            near_trees.insert(near_trees.end(), p.begin(), p.end());
        }
    }
    GIANT_CHECK(!near_trees.empty());
    const std::vector<ScatterPoint> kept = cell_points(1, {0, 0});
    // About pi 3^2 = 28 m2 cleared round each of ~41 trees a cell: about 0.28 of the cell.
    GIANT_CHECK(kept.size() < all * 80 / 100 && kept.size() > all * 60 / 100);
    usize at_edge = 0;
    for (const ScatterPoint& b : kept) {
        GIANT_CHECK(b.layer == 1);
        for (const ScatterPoint& a : near_trees) {
            const double d = std::hypot(a.transform.position.x - b.transform.position.x,
                                        a.transform.position.z - b.transform.position.z);
            GIANT_CHECK(d >= 3.0);
        }
        const double x = b.transform.position.x, z = b.transform.position.z;
        at_edge += x < 3.0 || z < 3.0 || x > 61.0 || z > 61.0 ? 1 : 0;
    }
    GIANT_CHECK(at_edge > 0);
    // The same every time; the trees themselves are not moved; a hidden layer is still kept clear of
    // (hiding the trees to look under them leaves the bushes where they were).
    GIANT_CHECK(same(kept, cell_points(1, {0, 0})));
    GIANT_CHECK(same(cell_points(0, {0, 0}), points(trees, t, {0, 0})));
    layers[0].visible = false;
    GIANT_CHECK(same(cell_points(1, {0, 0}), kept));
    layers[0].visible = true;
    // Rules of different distances each keep their own: a fine layer close by, the trees far off.
    ScatterLayer pebbles = rocks(0.5f);
    pebbles.name = "pebbles";
    pebbles.seed = 4;
    ScatterLayer ferns = rocks(1.0f);
    ferns.name = "ferns";
    ferns.avoid = {{"pebbles", 0.3f}, {"trees", 6.0f}}; // pebbles' bins their 0.5 m spacing, wider than 0.3
    const std::vector<ScatterLayer> mixed{trees, pebbles, ferns};
    GIANT_CHECK(!check_scatter_layers(mixed).has_value());
    std::vector<ScatterPoint> fern_points, pebble_points;
    scatter_cell(mixed, 2, t, {0, 0}, fern_points);
    for (i32 z = -1; z <= 1; ++z) {
        for (i32 x = -1; x <= 1; ++x) scatter_cell(mixed, 1, t, {x, z}, pebble_points);
    }
    GIANT_CHECK(!fern_points.empty());
    for (const ScatterPoint& f : fern_points) {
        for (const ScatterPoint& a : near_trees) {
            GIANT_CHECK(std::hypot(a.transform.position.x - f.transform.position.x, a.transform.position.z - f.transform.position.z) >= 6.0);
        }
        for (const ScatterPoint& p : pebble_points) {
            GIANT_CHECK(std::hypot(p.transform.position.x - f.transform.position.x, p.transform.position.z - f.transform.position.z) >= 0.3 - 1e-6);
        }
    }
    // The canopy stands for the same points (shapes tall enough to count, whatever their scale).
    const ScatterShape tall{0.5f, 10.0f, {0.2f, 0.6f, 0.1f}, 1.0f};
    const std::vector<std::vector<ScatterShape>> shapes{{tall, tall}, {tall, tall}};
    const Canopy c = scatter_canopy(layers, shapes, t, {0, 0});
    GIANT_CHECK(c.points == cell_points(0, {0, 0}).size() + kept.size());
}

GIANT_TEST("scatter: avoid rules name earlier layers that avoid nothing, and are saved") {
    ScatterLayer a = rocks();
    a.name = "a";
    ScatterLayer b = rocks();
    b.name = "b";
    ScatterLayer c = rocks();
    c.name = "c";
    b.avoid = {{"a", 2.0f}};
    GIANT_CHECK(!check_scatter_layer(b).has_value());
    GIANT_CHECK(!check_scatter_layers(std::vector<ScatterLayer>{a, b}).has_value());
    GIANT_CHECK(check_scatter_layers(std::vector<ScatterLayer>{b, a}).has_value()); // after it
    GIANT_CHECK(check_scatter_layers(std::vector<ScatterLayer>{b}).has_value());    // not a layer
    c.avoid = {{"b", 1.0f}};
    GIANT_CHECK(check_scatter_layers(std::vector<ScatterLayer>{a, b, c}).has_value()); // b avoids others
    ScatterLayer far = b;
    far.avoid = {{"a", 17.0f}}; // over four of a's 4 m spacings
    GIANT_CHECK(!check_scatter_layer(far).has_value() && check_scatter_layers(std::vector<ScatterLayer>{a, far}).has_value());
    far.avoid = {{"a", 16.0f}};
    GIANT_CHECK(!check_scatter_layers(std::vector<ScatterLayer>{a, far}).has_value());
    ScatterLayer bad = b;
    bad.avoid = {{"b", 1.0f}};
    GIANT_CHECK(check_scatter_layer(bad).has_value()); // itself
    bad.avoid = {{"a", 0.0f}};
    GIANT_CHECK(check_scatter_layer(bad).has_value());
    bad.avoid = {{"a", 33.0f}};
    GIANT_CHECK(check_scatter_layer(bad).has_value());
    bad.avoid = std::vector<ScatterAvoid>(9, ScatterAvoid{"a", 1.0f});
    GIANT_CHECK(check_scatter_layer(bad).has_value());
    bad.avoid = {{"a", 1.0f}, {"a", 2.0f}}; // one rule a layer
    GIANT_CHECK(check_scatter_layer(bad).has_value());

    Scene scene;
    b.outline = {{0.0, 0.0}, {10.5, 0.0}, {0.0, -7.25}};
    scene.scatter = {a, b};
    Scene loaded;
    const std::string text = save_scene(scene);
    GIANT_CHECK(!load_scene(text, loaded).has_value());
    GIANT_CHECK(loaded.scatter == scene.scatter);
    WorldIndex world;
    world.scatter = scene.scatter;
    WorldIndex back;
    GIANT_CHECK(!load_world_index(save_world_index(world), back).has_value());
    GIANT_CHECK(back.scatter == world.scatter);
    // Strict: a rule naming no layer, or a layer after it, fails to load.
    std::string missing = text;
    missing.replace(missing.find("\"layer\": \"a\""), 12, "\"layer\": \"z\"");
    Scene failed;
    GIANT_CHECK(load_scene(missing, failed).has_value());
    Scene swapped = scene;
    std::swap(swapped.scatter[0], swapped.scatter[1]);
    GIANT_CHECK(load_scene(save_scene(swapped), failed).has_value());
}

// --- Scatter graphs (world/scatter_graph.h) ---

namespace {

ScatterNode node(const char* id, ScatterOp op, std::vector<std::string> inputs = {}) {
    ScatterNode n;
    n.id = id;
    n.op = op;
    n.inputs = std::move(inputs);
    if (op == ScatterOp::height) {
        n.min = -10000.0f;
        n.max = 10000.0f;
    }
    if (op == ScatterOp::slope) {
        n.min = 0.0f;
        n.max = 90.0f;
    }
    return n;
}

ScatterLayer graphed(std::vector<ScatterNode> nodes, const char* name = "g") {
    ScatterLayer l = rocks();
    l.name = name;
    l.graph = ScatterGraph{std::move(nodes), ""};
    return l;
}

// Every placement of layer `index` over cells x0..x1, z0..z1.
std::vector<ScatterPoint> cells_points(const std::vector<ScatterLayer>& layers, usize index, const Terrain& t, i32 x0,
                                       i32 z0, i32 x1, i32 z1) {
    std::vector<ScatterPoint> out;
    for (i32 z = z0; z <= z1; ++z) {
        for (i32 x = x0; x <= x1; ++x) scatter_cell(layers, static_cast<u32>(index), t, {x, z}, out);
    }
    return out;
}

double closest(const std::vector<ScatterPoint>& a, const std::vector<ScatterPoint>& b, bool same_set) {
    double best = 1e30;
    for (usize i = 0; i < a.size(); ++i) {
        for (usize j = same_set ? i + 1 : 0; j < b.size(); ++j) {
            best = std::min(best, std::hypot(a[i].transform.position.x - b[j].transform.position.x,
                                             a[i].transform.position.z - b[j].transform.position.z));
        }
    }
    return best;
}

} // namespace

GIANT_TEST("scatter graph: sample, keep and filters place the same points every time, on the ground") {
    const Terrain t = flat(-1, -1, 1, 1, 3.0f);
    ScatterNode s = node("s", ScatterOp::sample);
    s.spacing = 2.0f;
    ScatterNode k = node("k", ScatterOp::keep, {"s"});
    k.share = 0.5f;
    ScatterNode a = node("a", ScatterOp::area, {"k"});
    a.area = {0.0, 0.0, 32.0, 64.0};
    const ScatterLayer l = graphed({s, k, a});
    GIANT_CHECK(!check_scatter_layer(l).has_value());
    const std::vector<ScatterPoint> p = points(l, t, {0, 0});
    GIANT_CHECK(same(p, points(l, t, {0, 0})));
    // Half the cell's 1024 points by area, about half of those kept.
    GIANT_CHECK(p.size() > 200 && p.size() < 320);
    for (const ScatterPoint& q : p) {
        GIANT_CHECK(q.transform.position.x <= 32.0 && q.transform.position.y == 3.0);
        GIANT_CHECK(cell_of(q.transform.position) == (CellCoord{0, 0}));
    }
    GIANT_CHECK(scatter_candidates(l, {0, 0}) == 33 * 33);
    // `outside` keeps the other half.
    ScatterLayer other = l;
    other.graph->nodes[2].outside = true;
    for (const ScatterPoint& q : points(other, t, {0, 0})) GIANT_CHECK(q.transform.position.x > 32.0);
    // The layer's seed moves every point.
    ScatterLayer reseeded = l;
    reseeded.seed = 2;
    GIANT_CHECK(!same(p, points(reseeded, t, {0, 0})));
}

GIANT_TEST("scatter graph: prune keeps points apart across cell edges, the same whichever cell asks") {
    const Terrain t = flat(-2, -2, 2, 2);
    ScatterNode s = node("s", ScatterOp::sample);
    s.spacing = 1.0f;
    ScatterNode p = node("p", ScatterOp::prune, {"s"});
    p.distance = 3.0f;
    const std::vector<ScatterLayer> layers{graphed({s, p})};
    const std::vector<ScatterPoint> all = cells_points(layers, 0, t, -1, -1, 1, 1);
    GIANT_CHECK(all.size() > 300); // 9 cells of 64 m, one a few square metres
    GIANT_CHECK(closest(all, all, true) >= 3.0);
    // Pruned the same from inside out: one cell alone gives the same points as in the whole.
    std::vector<ScatterPoint> one;
    scatter_cell(layers, 0, t, {0, 0}, one);
    usize found = 0;
    for (const ScatterPoint& a : one) {
        for (const ScatterPoint& b : all) found += a.transform == b.transform ? usize{1} : usize{0};
    }
    GIANT_CHECK(found == one.size());
    // By larger: of two too close, the bigger stays.
    ScatterNode grow = node("t", ScatterOp::transform, {"s"});
    grow.scale_min = 1.0f;
    grow.scale_max = 4.0f;
    ScatterNode big = node("p", ScatterOp::prune, {"t"});
    big.distance = 3.0f;
    big.by = ScatterPruneBy::larger;
    const std::vector<ScatterLayer> sized{graphed({s, grow, big})};
    const std::vector<ScatterPoint> kept = cells_points(sized, 0, t, 0, 0, 0, 0);
    double mean = 0.0;
    for (const ScatterPoint& a : kept) mean += a.transform.scale.x;
    mean /= static_cast<double>(kept.size());
    GIANT_CHECK(mean > 2.5 * 1.25); // picked from 1x to 4x times the items' 0.5 to 2 (cubes) or 1
}

GIANT_TEST("scatter graph: subtract, items and merge make a forest with a clearing round each tree") {
    const Terrain t = flat(-1, -1, 1, 1);
    ScatterNode trees = node("trees", ScatterOp::sample);
    trees.spacing = 12.0f;
    trees.seed = 4;
    ScatterNode tree_items = node("tree_items", ScatterOp::items, {"trees"});
    tree_items.items = {0};
    ScatterNode bushes = node("bushes", ScatterOp::sample);
    bushes.spacing = 1.5f;
    ScatterNode clear = node("clear", ScatterOp::subtract, {"bushes", "trees"});
    clear.distance = 2.5f;
    ScatterNode bush_items = node("bush_items", ScatterOp::items, {"clear"});
    bush_items.items = {1};
    ScatterNode all = node("all", ScatterOp::merge, {"tree_items", "bush_items"});
    const std::vector<ScatterLayer> layers{graphed({trees, tree_items, bushes, clear, bush_items, all})};
    GIANT_CHECK(!check_scatter_layers(layers).has_value() && !check_scatter_layer(layers[0]).has_value());
    const std::vector<ScatterPoint> p = cells_points(layers, 0, t, -1, -1, 1, 1);
    std::vector<ScatterPoint> tree_points, bush_points;
    for (const ScatterPoint& q : p) (q.item == 0 ? tree_points : bush_points).push_back(q);
    GIANT_CHECK(tree_points.size() > 200 && bush_points.size() > 10000);
    GIANT_CHECK(closest(tree_points, bush_points, false) >= 2.5);
    // A cell's own: trees first (merge keeps its inputs' order).
    std::vector<ScatterPoint> one;
    scatter_cell(layers, 0, t, {0, 0}, one);
    bool trees_done = false;
    for (const ScatterPoint& q : one) {
        if (q.item == 1) trees_done = true;
        GIANT_CHECK(!(trees_done && q.item == 0));
    }
}

GIANT_TEST("scatter graph: avoid_layer and a layer's avoid rule see each other's points") {
    const Terrain t = flat(-1, -1, 1, 1);
    ScatterLayer trees = rocks(10.0f);
    trees.name = "trees";
    ScatterNode s = node("s", ScatterOp::sample);
    s.spacing = 1.0f;
    ScatterNode a = node("a", ScatterOp::avoid_layer, {"s"});
    a.layer = "trees";
    a.distance = 4.0f;
    ScatterLayer grass = graphed({s, a}, "grass");
    std::vector<ScatterLayer> layers{trees, grass};
    GIANT_CHECK(!check_scatter_layers(layers).has_value());
    GIANT_CHECK(closest(cells_points(layers, 0, t, -1, -1, 1, 1), cells_points(layers, 1, t, 0, 0, 0, 0), false) >= 4.0);
    // A layer of rules avoids a graph's points the same way.
    ScatterNode rs = node("s", ScatterOp::sample);
    rs.spacing = 8.0f;
    ScatterLayer stones = graphed({rs}, "stones");
    ScatterLayer moss = rocks(1.0f);
    moss.name = "moss";
    moss.avoid = {{"stones", 2.0f}};
    std::vector<ScatterLayer> both{stones, moss};
    GIANT_CHECK(!check_scatter_layers(both).has_value());
    GIANT_CHECK(closest(cells_points(both, 0, t, -1, -1, 1, 1), cells_points(both, 1, t, 0, 0, 0, 0), false) >= 2.0);
    // Refused: a layer not there, after it, one avoiding others itself, or too far for its spacing.
    std::vector<ScatterLayer> bad{grass, trees};
    GIANT_CHECK(check_scatter_layers(bad).has_value());
    layers[1].graph->nodes[1].layer = "none";
    GIANT_CHECK(check_scatter_layers(layers).has_value());
    std::vector<ScatterLayer> chain{trees, grass, moss};
    chain[2].avoid = {{"grass", 2.0f}};
    GIANT_CHECK(check_scatter_layers(chain).has_value());
    std::vector<ScatterLayer> far{stones, moss};
    far[1].avoid = {{"stones", 32.0f}}; // 4 x 8 m: allowed
    GIANT_CHECK(!check_scatter_layers(far).has_value());
    far[0].graph->nodes[0].spacing = 4.0f;
    GIANT_CHECK(check_scatter_layers(far).has_value());
}

GIANT_TEST("scatter graph: transform turns, scales, leans and sinks; filters read height and slope") {
    Terrain t = flat(0, 0, 0, 0, 10.0f);
    ScatterNode s = node("s", ScatterOp::sample);
    s.spacing = 8.0f;
    ScatterNode tr = node("t", ScatterOp::transform, {"s"});
    tr.scale_min = tr.scale_max = 2.0f;
    tr.yaw_min = tr.yaw_max = 90.0f;
    tr.sink = 0.5f;
    ScatterLayer l = graphed({s, tr});
    l.items = {rocks().items[0]}; // scale 1, no sink
    const std::vector<ScatterPoint> p = points(l, t, {0, 0});
    GIANT_CHECK(p.size() == 64);
    for (const ScatterPoint& q : p) {
        GIANT_CHECK(q.transform.scale.x == 2.0f);
        GIANT_CHECK(std::fabs(q.transform.position.y - (10.0 - 1.0)) < 1e-6); // 0.5 m at scale 2
        const Vec3 forward = rotate(q.transform.rotation, Vec3{0.0f, 0.0f, 1.0f});
        GIANT_CHECK(std::fabs(forward.x - 1.0f) < 1e-4f); // a quarter turn about up
    }
    ScatterNode high = node("h", ScatterOp::height, {"s"});
    high.min = 20.0f;
    GIANT_CHECK(points(graphed({s, high}), t, {0, 0}).empty());
    ScatterNode steep = node("sl", ScatterOp::slope, {"s"});
    steep.min = 10.0f;
    GIANT_CHECK(points(graphed({s, steep}), t, {0, 0}).empty());
    steep.min = 0.0f;
    GIANT_CHECK(points(graphed({s, steep}), t, {0, 0}).size() == 64);
}

GIANT_TEST("scatter graph: noise and density thin into clumps; inspect says what each node did") {
    const Terrain t = flat(0, 0, 0, 0);
    ScatterNode s = node("s", ScatterOp::sample);
    s.spacing = 1.0f;
    ScatterNode n = node("n", ScatterOp::noise, {"s"});
    n.size = 16.0f;
    ScatterNode d = node("d", ScatterOp::density, {"n"});
    d.min = 0.5f;
    d.max = 1.0f;
    ScatterNode unused = node("unused", ScatterOp::sample);
    const std::vector<ScatterLayer> layers{graphed({s, n, d, unused}, "clumps")};
    // The output is the last node unless named: here the unused sample, not wired to the rest.
    GIANT_CHECK(points(layers[0], t, {0, 0}).size() == 256);
    std::vector<ScatterLayer> named = layers;
    named[0].graph->output = "d";
    const usize kept = points(named[0], t, {0, 0}).size();
    GIANT_CHECK(kept > 4096 / 5 && kept < 4096 * 4 / 5);
    const ScatterGraphInspection seen = inspect_scatter_graph(named, 0, t, {0, 0});
    const std::vector<ScatterNodeStats>& stats = seen.nodes;
    GIANT_CHECK(seen.placed == kept);
    GIANT_CHECK(stats.size() == 4 && stats[0].points == 4096 && stats[2].points == kept);
    GIANT_CHECK(stats[0].used && !stats[3].used && stats[3].points == 0);
}

GIANT_TEST("scatter graph: checks ids, wires, ranges, items and reach") {
    ScatterNode s = node("s", ScatterOp::sample);
    const auto bad = [&](std::vector<ScatterNode> nodes, std::string output = "") {
        ScatterLayer l = graphed(std::move(nodes));
        l.graph->output = std::move(output);
        return check_scatter_layer(l).has_value();
    };
    GIANT_CHECK(!bad({s}));
    GIANT_CHECK(bad({}));                                            // no nodes
    GIANT_CHECK(bad({s, s}));                                        // an id twice
    GIANT_CHECK(bad({node("k", ScatterOp::keep, {"s"}), s}));        // an input after it
    GIANT_CHECK(bad({s, node("k", ScatterOp::keep, {"k"})}));        // itself
    GIANT_CHECK(bad({s, node("k", ScatterOp::keep)}));               // no input
    GIANT_CHECK(bad({s, node("x", ScatterOp::subtract, {"s"})}));    // subtract takes two
    GIANT_CHECK(bad({s}, "nowhere"));                                // output not a node
    ScatterNode items = node("i", ScatterOp::items, {"s"});
    items.items = {2}; // rocks() has two items
    GIANT_CHECK(bad({s, items}));
    items.items = {1, 1};
    GIANT_CHECK(bad({s, items}));
    items.items = {1, 0};
    GIANT_CHECK(!bad({s, items}));
    ScatterNode tr = node("t", ScatterOp::transform, {"s"});
    tr.align = 0.5f;
    GIANT_CHECK(!bad({s, tr}));
    tr.align = -0.5f;
    GIANT_CHECK(bad({s, tr}));
    // Reach: prunes of 30 m and 20 m one after another look 50 m past the cell.
    ScatterNode p1 = node("p1", ScatterOp::prune, {"s"});
    p1.distance = 30.0f;
    ScatterNode p2 = node("p2", ScatterOp::prune, {"p1"});
    p2.distance = 20.0f;
    GIANT_CHECK(bad({s, p1, p2}));
    p2.distance = 18.0f;
    GIANT_CHECK(!bad({s, p1, p2}));
    const std::vector<double> reach = scatter_graph_reach(ScatterGraph{{s, p1, p2}, ""});
    GIANT_CHECK(reach[0] == 48.0 && reach[1] == 18.0 && reach[2] == 0.0);
    // Too many points: a quarter-metre grid 16 m past the cell, twice over.
    ScatterNode fine = node("f", ScatterOp::sample);
    fine.spacing = 0.25f;
    ScatterNode fine2 = fine;
    fine2.id = "f2";
    ScatterNode join = node("m", ScatterOp::merge, {"f", "f2"});
    ScatterNode wide = node("w", ScatterOp::subtract, {"m", "f"});
    wide.distance = 0.1f;
    GIANT_CHECK(!bad({fine, fine2, node("m", ScatterOp::merge, {"f"}), node("w", ScatterOp::prune, {"m"})}));
    wide.inputs = {"m", "m"};
    GIANT_CHECK(bad({fine, fine2, join, wide})); // an input twice
    ScatterNode far = node("p", ScatterOp::prune, {"w"});
    far.distance = 16.0f;
    wide.inputs = {"m", "f"};
    GIANT_CHECK(bad({fine, fine2, join, wide, far})); // 2 x 384^2 points in the merge
    // Merges feeding merges multiply: refused long before memory runs out.
    ScatterNode coarse = node("c", ScatterOp::sample);
    coarse.spacing = 1.0f;
    std::vector<ScatterNode> fan{coarse};
    for (int k = 0; k < 6; ++k) {
        const std::string prev = fan.back().id;
        std::vector<std::string> ins;
        for (int j = 0; j < 8; ++j) {
            ScatterNode copy = node("t", ScatterOp::transform, {prev});
            copy.id = "t" + std::to_string(k) + "_" + std::to_string(j);
            fan.push_back(copy);
            ins.push_back(copy.id);
        }
        ScatterNode m = node("m", ScatterOp::merge, ins);
        m.id = "m" + std::to_string(k);
        fan.push_back(m);
    }
    GIANT_CHECK(bad(fan));
    // A prune looking at too many pairs: a half-metre grid pruned 30 m apart (8 m is fine).
    coarse.spacing = 0.5f;
    ScatterNode thin = node("p", ScatterOp::prune, {"c"});
    thin.distance = 30.0f;
    GIANT_CHECK(bad({coarse, thin}));
    thin.distance = 8.0f;
    GIANT_CHECK(!bad({coarse, thin}));
    // A graph layer gives area, outline and avoid as nodes.
    ScatterLayer l = graphed({s});
    l.area = ScatterArea{0, 0, 1, 1};
    GIANT_CHECK(check_scatter_layer(l).has_value());
}

GIANT_TEST("scatter graph: saved and loaded as text, strictly; its canopy stands for it from afar") {
    ScatterNode s = node("s", ScatterOp::sample);
    s.spacing = 3.0f;
    s.seed = 77;
    ScatterNode o = node("o", ScatterOp::outline, {"s"});
    o.outline = {{0.0, 0.0}, {64.0, 0.0}, {0.0, 64.0}};
    o.outside = true;
    ScatterNode tr = node("t", ScatterOp::transform, {"o"});
    tr.scale_min = 0.5f;
    tr.yaw_min = -45.0f;
    tr.yaw_max = 45.0f;
    tr.align = 1.0f;
    ScatterNode p = node("p", ScatterOp::prune, {"t"});
    p.by = ScatterPruneBy::denser;
    ScatterNode h = node("h", ScatterOp::height, {"p"});
    h.min = -5.0f;
    ScatterNode i = node("i", ScatterOp::items, {"h"});
    i.items = {1};
    ScatterLayer l = graphed({s, o, tr, p, h, i});
    l.graph->output = "i";
    Scene scene;
    scene.scatter = {l};
    Scene loaded;
    const std::string text = save_scene(scene);
    GIANT_CHECK(!load_scene(text, loaded).has_value());
    GIANT_CHECK(loaded.scatter == scene.scatter);
    ScatterGraph back;
    GIANT_CHECK(!read_scatter_graph_text(scatter_graph_text(*l.graph), back).has_value() && back == *l.graph);
    // Strict: a key its op does not use, or an unknown op.
    GIANT_CHECK(read_scatter_graph_text(R"({"nodes": [{"id": "s", "op": "sample", "share": 1}]})", back).has_value());
    GIANT_CHECK(read_scatter_graph_text(R"({"nodes": [{"id": "s", "op": "scatter"}]})", back).has_value());
    GIANT_CHECK(!read_scatter_graph_text(R"({"nodes": [{"id": "s", "op": "slope", "max": 30}]})", back).has_value() &&
                back.nodes[0].min == 0.0f && back.nodes[0].max == 30.0f);
    // The far canopy walks the same placements.
    const Terrain t = flat(0, 0, 0, 0);
    std::vector<ScatterLayer> layers{l};
    std::vector<std::vector<ScatterShape>> shapes{{ScatterShape{}, ScatterShape{2.0f, 6.0f, {}, 1.0f}}};
    GIANT_CHECK(scatter_canopy(layers, shapes, t, {0, 0}).points == points(l, t, {0, 0}).size());
}

GIANT_TEST("scatter graph: two samples differ by id; the same point twice is pruned to one") {
    const Terrain t = flat(0, 0, 0, 0);
    ScatterNode a = node("grass", ScatterOp::sample);
    ScatterNode b = node("flowers", ScatterOp::sample);
    ScatterNode m = node("m", ScatterOp::merge, {"grass", "flowers"});
    ScatterNode p = node("p", ScatterOp::prune, {"m"});
    p.distance = 0.5f;
    const std::vector<ScatterPoint> both = points(graphed({a, b, m}), t, {0, 0});
    GIANT_CHECK(both.size() == 512 && closest(both, both, true) > 1e-6);
    // The same sample through two transforms that change nothing: every point twice, pruned to once.
    ScatterNode t1 = node("t1", ScatterOp::transform, {"grass"});
    ScatterNode t2 = node("t2", ScatterOp::transform, {"grass"});
    t2.seed = t1.seed;
    ScatterNode twice = node("m", ScatterOp::merge, {"t1", "t2"});
    std::vector<ScatterNode> nodes{a, t1, t2, twice, p};
    const std::vector<ScatterPoint> pruned = points(graphed(nodes), t, {0, 0});
    GIANT_CHECK(pruned.size() == 256);
}

GIANT_TEST("scatter graph: avoiding a graph layer counts its own reach; avoid_layer reads it once") {
    const Terrain t = flat(-1, -1, 1, 1);
    ScatterNode s = node("s", ScatterOp::sample);
    s.spacing = 8.0f;
    ScatterNode p = node("p", ScatterOp::prune, {"s"});
    p.distance = 20.0f;
    ScatterLayer trees = graphed({s, p}, "trees");
    ScatterNode g = node("g", ScatterOp::sample);
    g.spacing = 1.0f;
    ScatterNode a1 = node("a1", ScatterOp::avoid_layer, {"g"});
    a1.layer = "trees";
    a1.distance = 30.0f;
    std::vector<ScatterLayer> layers{trees, graphed({g, a1}, "grass")};
    GIANT_CHECK(check_scatter_layers(layers).has_value()); // 30 + 20 > 48
    layers[1].graph->nodes[1].distance = 4.0f;
    ScatterNode a2 = a1;
    a2.id = "a2";
    a2.inputs = {"a1"};
    a2.distance = 2.0f;
    layers[1].graph->nodes.push_back(a2);
    GIANT_CHECK(!check_scatter_layers(layers).has_value());
    GIANT_CHECK(closest(cells_points(layers, 0, t, -1, -1, 1, 1), cells_points(layers, 1, t, 0, 0, 0, 0), false) >= 4.0);
    // A rule layer avoiding it the same.
    ScatterLayer moss = rocks(1.0f);
    moss.name = "moss";
    moss.avoid = {{"trees", 30.0f}};
    GIANT_CHECK(check_scatter_layers(std::vector<ScatterLayer>{trees, moss}).has_value());
}

GIANT_TEST("scatter graph: a layer avoiding a heavy graph layer is refused when that graph would be too big round it") {
    // Seven quarter-metre samples merged: fine in its own cell, too heavy 48 m round one.
    std::vector<ScatterNode> heavy;
    std::vector<std::string> ids;
    for (int k = 0; k < 7; ++k) {
        ScatterNode s = node("s", ScatterOp::sample);
        s.id = "s" + std::to_string(k);
        s.spacing = 0.25f;
        s.seed = static_cast<u32>(k);
        heavy.push_back(s);
        ids.push_back(s.id);
    }
    heavy.push_back(node("m", ScatterOp::merge, ids));
    ScatterLayer dense = graphed(heavy, "heavy");
    GIANT_CHECK(!check_scatter_layer(dense).has_value());
    ScatterNode s = node("s", ScatterOp::sample);
    s.spacing = 16.0f;
    ScatterNode a = node("a", ScatterOp::avoid_layer, {"s"});
    a.layer = "heavy";
    a.distance = 1.0f;
    ScatterNode p = node("p", ScatterOp::prune, {"a"});
    p.distance = 32.0f;
    ScatterNode q = node("q", ScatterOp::prune, {"p"});
    q.distance = 15.0f;
    std::vector<ScatterLayer> layers{dense, graphed({s, a, p, q}, "light")};
    GIANT_CHECK(check_scatter_layers(layers).has_value());
    layers[1].graph->nodes.resize(2); // only 1 m past the cell: fine
    GIANT_CHECK(!check_scatter_layers(layers).has_value());
}

// --- Graph nodes that look at the world (piece 2) ---
//
// (And below them, layers that keep off trails and roads.)

namespace {

RecipeStep straight_path(double z, float width, const char* name = "road") {
    RecipeStep s;
    s.name = name;
    s.kind = RecipeStepKind::path;
    s.path = {{-64.0, z, width}, {128.0, z, width}};
    return s;
}

ScatterFeatures features_for(const std::vector<ScatterLayer>& layers, std::vector<Water> water, GroundRecipe recipe,
                             std::vector<Place> places = {}) {
    return make_scatter_features(scatter_feature_inputs(water, recipe, places, layers));
}

std::vector<ScatterPoint> cells_with(const std::vector<ScatterLayer>& layers, const Terrain& t, i32 x0, i32 z0, i32 x1,
                                     i32 z1, const ScatterFeatures& f) {
    std::vector<ScatterPoint> out;
    for (i32 z = z0; z <= z1; ++z) {
        for (i32 x = x0; x <= x1; ++x) scatter_cell(layers, 0, t, {x, z}, out, &f);
    }
    return out;
}

} // namespace

GIANT_TEST("scatter graph: distance_to keeps points off a path and fades them near it") {
    const Terrain t = flat(0, 0, 0, 0);
    ScatterNode s = node("s", ScatterOp::sample);
    s.spacing = 1.0f;
    ScatterNode d = node("d", ScatterOp::distance_to, {"s"});
    d.to = ScatterFeature::paths;
    d.min = 3.0f;
    d.max = 256.0f;
    const std::vector<ScatterLayer> layers{graphed({s, d})};
    GroundRecipe recipe;
    recipe.steps = {straight_path(32.0, 4.0f)};
    const ScatterFeatures f = features_for(layers, {}, recipe);
    GIANT_CHECK(f.lines.size() == 1 && f.lines[0].samples.size() > 150);
    const std::vector<ScatterPoint> p = cells_with(layers, t, 0, 0, 0, 0, f);
    GIANT_CHECK(p.size() > 3000 && p.size() < 4096);
    for (const ScatterPoint& q : p) GIANT_CHECK(std::fabs(q.transform.position.z - 32.0) >= 2.0 + 3.0 - 1e-6);
    // Without the world, nothing is near: max 256 keeps all of them.
    GIANT_CHECK(cells_with(layers, t, 0, 0, 0, 0, ScatterFeatures{}).size() == 4096);
    // Fading over 10 m then keeping by density: fewer near the road than far from it.
    std::vector<ScatterLayer> faded = layers;
    faded[0].graph->nodes[1].fade = 10.0f;
    faded[0].graph->nodes.push_back(node("k", ScatterOp::keep, {"d"}));
    usize near = 0, far = 0;
    for (const ScatterPoint& q : cells_with(faded, t, 0, 0, 0, 0, f)) {
        const double from = std::fabs(q.transform.position.z - 32.0) - 2.0;
        near += from < 8.0 ? 1u : 0u;
        far += from >= 20.0 && from < 25.0 ? 1u : 0u;
    }
    GIANT_CHECK(near < far); // 5 m of each side near (3-8 m, faded) against 5 m far (20-25 m, whole)
    // Only on the path: negative distances.
    std::vector<ScatterLayer> on = layers;
    on[0].graph->nodes[1].min = -256.0f;
    on[0].graph->nodes[1].max = 0.0f;
    for (const ScatterPoint& q : cells_with(on, t, 0, 0, 0, 0, f)) GIANT_CHECK(std::fabs(q.transform.position.z - 32.0) <= 2.0 + 1e-6);
    // A path of another name is not seen.
    on[0].graph->nodes[1].match = "trail";
    GIANT_CHECK(cells_with(on, t, 0, 0, 0, 0, f).empty());
}

GIANT_TEST("scatter graph: along plants rows beside a path, facing along it, the same whichever cell asks") {
    const Terrain t = flat(-1, -1, 1, 1);
    ScatterNode a = node("a", ScatterOp::along);
    a.to = ScatterFeature::paths;
    a.spacing = 5.0f;
    a.jitter = 0.0f;
    a.offset = 2.0f;
    const std::vector<ScatterLayer> layers{graphed({a})};
    GroundRecipe recipe;
    recipe.steps = {straight_path(32.0, 4.0f)};
    const ScatterFeatures f = features_for(layers, {}, recipe);
    // Every cell the road crosses (x -1..1 at z 32): rows 4 m either side of its middle.
    const std::vector<ScatterPoint> p = cells_with(layers, t, -1, -1, 1, 1, f);
    GIANT_CHECK(p.size() >= 2 * (192 / 5) - 4 && p.size() <= 2 * (192 / 5) + 2);
    for (const ScatterPoint& q : p) {
        GIANT_CHECK(std::fabs(std::fabs(q.transform.position.z - 32.0) - 4.0) < 1e-6);
        const Vec3 forward = rotate(q.transform.rotation, Vec3{0.0f, 0.0f, 1.0f});
        GIANT_CHECK(std::fabs(forward.x - 1.0f) < 1e-3f); // the road runs toward +x
    }
    // Spaced as asked along a row, across cell edges.
    std::vector<double> left;
    for (const ScatterPoint& q : p) {
        if (q.transform.position.z < 32.0) left.push_back(q.transform.position.x);
    }
    std::sort(left.begin(), left.end());
    for (usize k = 1; k < left.size(); ++k) GIANT_CHECK(std::fabs(left[k] - left[k - 1] - 5.0) < 1e-6);
    // One side only.
    std::vector<ScatterLayer> one = layers;
    one[0].graph->nodes[0].sides = ScatterSides::right;
    for (const ScatterPoint& q : cells_with(one, t, -1, -1, 1, 1, f)) GIANT_CHECK(q.transform.position.z > 32.0);
}

GIANT_TEST("scatter graph: along's steps lay a row across a river at each drop, not at a waterfall, the same whichever cell asks") {
    const Terrain t = flat(-1, -1, 1, 1);
    // A brook 6 m wide along z = 32: pools 6 m long, steps 0.6 m in 1 m; one 0.1 m drop, one 3 m fall.
    Water brook;
    brook.name = "brook";
    brook.kind = WaterKind::river;
    float level = 20.0f;
    std::vector<double> lips;
    double x = -60.0;
    for (int k = 0; k < 24; ++k) {
        brook.path.push_back({x, 32.0, 6.0f, level});
        x += 6.0;
        level -= 0.02f;
        brook.path.push_back({x, 32.0, 6.0f, level});
        const float drop = k == 5 ? 0.1f : k == 9 ? 3.0f : 0.6f;
        if (drop == 0.6f) lips.push_back(x);
        x += k == 5 ? 0.3 : 1.0;
        level -= drop;
    }
    brook.path.push_back({x, 32.0, 6.0f, level});
    ScatterNode a = node("a", ScatterOp::along);
    a.to = ScatterFeature::rivers;
    a.sides = ScatterSides::steps;
    a.spacing = 1.5f;
    a.jitter = 0.0f;
    a.offset = 0.25f;
    std::vector<ScatterLayer> layers{graphed({a})};
    const ScatterFeatures f = features_for(layers, {brook}, {});
    // (Off a cell's edge: cells are 64 m, the last lip at x 107.)
    const std::vector<ScatterPoint> p = cells_with(layers, t, -1, -1, 1, 1, f);
    GIANT_CHECK(p.size() == lips.size() * 4); // 6 m across: four, 1.5 m apart
    std::vector<int> found(lips.size(), 0);
    for (const ScatterPoint& q : p) {
        const double off = std::fabs(q.transform.position.z - 32.0);
        GIANT_CHECK(std::fabs(off - 0.75) < 1e-6 || std::fabs(off - 2.25) < 1e-6);
        for (usize k = 0; k < lips.size(); ++k) found[k] += std::fabs(q.transform.position.x - lips[k] - 0.25) < 1e-6 ? 1 : 0;
    }
    for (const int n : found) GIANT_CHECK(n == 4);
    // Jittered: within the banks still, near their lip, and none twice.
    layers[0].graph->nodes[0].jitter = 1.0f;
    const std::vector<ScatterPoint> loose = cells_with(layers, t, -1, -1, 1, 1, f);
    GIANT_CHECK(loose.size() == lips.size() * 4);
    for (usize i = 0; i < loose.size(); ++i) {
        const DVec3 at = loose[i].transform.position;
        GIANT_CHECK(std::fabs(at.z - 32.0) <= 3.0);
        double nearest = 1e9;
        for (const double lip : lips) nearest = std::min(nearest, std::fabs(at.x - lip - 0.25));
        GIANT_CHECK(nearest <= 0.3 * 1.5 + 1e-6);
        for (usize j = 0; j < i; ++j) GIANT_CHECK(std::hypot(at.x - loose[j].transform.position.x, at.z - loose[j].transform.position.z) > 1e-6);
    }
    // Its level alone changed: another shape (the steps are its levels'); a lake's level is not.
    Scene scene;
    scene.water = {brook};
    const ScatterFeatureInputs seen = scatter_feature_inputs(scene, layers);
    GIANT_CHECK(!scatter_world_changed(seen, scene, layers));
    scene.water[0].path[3].level -= 0.1f; // (a step a little less: still there)
    GIANT_CHECK(!scatter_world_changed(seen, scene, layers));
    for (RiverPoint& q : scene.water[0].path) q.level -= 0.7f; // (as sinking while a hole holds its flow back)
    GIANT_CHECK(!scatter_world_changed(seen, scene, layers));
    GIANT_CHECK(scatter_world_changes(seen, scatter_feature_inputs(scene, layers)).empty());
    // Its first step gone: placed again, the others' boulders where they were.
    scene.water[0].path[1].level = scene.water[0].path[2].level + 0.1f;
    GIANT_CHECK(scatter_world_changed(seen, scene, layers));
    GIANT_CHECK(scatter_world_changes(seen, scatter_feature_inputs(scene, layers)).size() == 2); // (the old box and the new)
    const std::vector<ScatterPoint> fewer = cells_with(layers, t, -1, -1, 1, 1, features_for(layers, scene.water, {}));
    GIANT_CHECK(fewer.size() == loose.size() - 4);
    for (const ScatterPoint& q : fewer) {
        GIANT_CHECK(std::any_of(loose.begin(), loose.end(), [&](const ScatterPoint& o) {
            return std::hypot(o.transform.position.x - q.transform.position.x, o.transform.position.z - q.transform.position.z) < 1e-6;
        }));
    }
    // A layer that looks at no steps: a river's levels are nothing to it.
    layers[0].graph->nodes[0].sides = ScatterSides::both;
    const ScatterFeatureInputs banks = scatter_feature_inputs(scene, layers);
    scene.water[0].path[5].level -= 0.5f;
    GIANT_CHECK(!scatter_world_changed(banks, scene, layers));
}

GIANT_TEST("scatter graph: along's steps on random winding rivers: every row whole and once, however cells cut it") {
    const Terrain t = flat(-3, -3, 3, 3);
    ScatterNode a = node("a", ScatterOp::along);
    a.to = ScatterFeature::rivers;
    a.sides = ScatterSides::steps;
    a.jitter = 1.0f;
    u64 state = 7;
    const auto unit = [&state](double lo, double hi) {
        state = state * 6364136223846793005ull + 1442695040888963407ull;
        return lo + (hi - lo) * static_cast<double>(state >> 33) / 2147483648.0;
    };
    usize steps = 0;
    for (int k = 0; k < 40; ++k) {
        Water river;
        river.name = "river";
        river.kind = WaterKind::river;
        double x = unit(-120.0, 120.0), z = unit(-120.0, 120.0), way = unit(0.0, 6.28), level = 50.0;
        const double turns = unit(0.0, 0.08), width = unit(1.0, 14.0);
        for (int i = 0; i < 160 && std::fabs(x) < 170.0 && std::fabs(z) < 170.0; ++i) {
            river.path.push_back({x, z, static_cast<float>(width * unit(0.95, 1.05)), static_cast<float>(level)});
            const double run = unit(0.6, 1.4);
            way += unit(-turns, turns);
            x += run * std::cos(way);
            z += run * std::sin(way);
            level -= run * (unit(0.0, 1.0) < 0.3 ? unit(0.2, 1.2) : unit(0.0, 0.19));
        }
        if (river.path.size() < 2) continue;
        a.spacing = static_cast<float>(unit(0.5, 4.0));
        a.offset = static_cast<float>(unit(-1.0, 2.0));
        std::vector<ScatterLayer> layers{graphed({a})};
        const ScatterFeatures f = features_for(layers, {river}, {});
        const std::vector<ScatterPoint> p = cells_with(layers, t, -3, -3, 3, 3, f);
        // Each step counted from the path itself, and its row's place.
        usize rows = 0, wanted = 0;
        bool whole = true; // (wider than 8 m its rows are thinned)
        std::vector<double> along(river.path.size(), 0.0);
        for (usize i = 1; i < along.size(); ++i) {
            along[i] = along[i - 1] + std::hypot(river.path[i].x - river.path[i - 1].x, river.path[i].z - river.path[i - 1].z);
        }
        for (usize i = 0; i + 1 < river.path.size();) {
            usize to = i;
            while (to + 1 < river.path.size() && along[to + 1] > along[to] && static_cast<double>(river.path[to].level) - static_cast<double>(river.path[to + 1].level) >=
                                                     0.2 * (along[to + 1] - along[to])) ++to;
            const double drop = static_cast<double>(river.path[i].level) - static_cast<double>(river.path[to].level);
            if (drop >= 0.2 && drop < 1.5) {
                ++rows;
                const double at = along[i] + static_cast<double>(a.offset);
                i = std::max(to, i + 1);
                if (at < 0.0 || at > along.back()) continue; // (past its ends: none)
                usize m = 0;
                while (m + 2 < along.size() && along[m + 1] <= at) ++m;
                const double share = (at - along[m]) / (along[m + 1] - along[m]);
                const double wide = static_cast<double>(river.path[m].width) * (1.0 - share) + static_cast<double>(river.path[m + 1].width) * share;
                whole = whole && wide <= 8.0;
                wanted += static_cast<usize>(std::max(1l, std::lround(wide / static_cast<double>(a.spacing))));
                continue;
            }
            i = std::max(to, i + 1);
        }
        steps += rows;
        GIANT_CHECK(whole ? p.size() == wanted : p.size() <= wanted);
        if (whole && p.size() != wanted) std::printf("river %d: %zu points, %zu wanted (%zu rows)\n", k, p.size(), wanted, rows);
    }
    GIANT_CHECK(steps > 300);
}

GIANT_TEST("scatter graph: around rings places of a tag; water reads lakes and the sea") {
    const Terrain t = flat(0, 0, 0, 0);
    ScatterNode r = node("r", ScatterOp::around);
    r.to = ScatterFeature::places;
    r.match = "home";
    r.count = 12;
    r.min = 3.0f;
    r.max = 6.0f;
    const std::vector<ScatterLayer> layers{graphed({r})};
    Place home{"house_1", {20.0, 0.0, 20.0}, 2.0f, 0.0f, {"home"}};
    Place work{"mill", {40.0, 0.0, 40.0}, 2.0f, 0.0f, {"work"}};
    const ScatterFeatures f = features_for(layers, {}, {}, {home, work});
    const std::vector<ScatterPoint> p = cells_with(layers, t, 0, 0, 0, 0, f);
    GIANT_CHECK(p.size() == 12);
    for (const ScatterPoint& q : p) {
        const double d = std::hypot(q.transform.position.x - 20.0, q.transform.position.z - 20.0);
        GIANT_CHECK(d >= 3.0 - 1e-9 && d <= 6.0 + 1e-9);
    }
    // A lake whose water stands over the ground: points inside its shore are in the water.
    ScatterNode s = node("s", ScatterOp::sample);
    s.spacing = 2.0f;
    ScatterNode wet = node("w", ScatterOp::distance_to, {"s"});
    wet.to = ScatterFeature::water;
    wet.min = -256.0f;
    wet.max = -0.001f;
    const std::vector<ScatterLayer> lake_layers{graphed({s, wet})};
    Water lake;
    lake.name = "pond";
    lake.kind = WaterKind::lake;
    lake.level = 1.0f;
    lake.outline = {{10.0, 10.0}, {30.0, 10.0}, {30.0, 30.0}, {10.0, 30.0}};
    const ScatterFeatures lf = features_for(lake_layers, {lake}, {});
    const std::vector<ScatterPoint> in = cells_with(lake_layers, t, 0, 0, 0, 0, lf);
    GIANT_CHECK(in.size() > 80 && in.size() <= 121);
    for (const ScatterPoint& q : in) {
        GIANT_CHECK(q.transform.position.x >= 10.0 && q.transform.position.x <= 30.0 && q.transform.position.z >= 10.0 &&
                    q.transform.position.z <= 30.0);
    }
    // The sea over all the ground: everything is in it.
    Water sea;
    sea.name = "sea";
    sea.kind = WaterKind::sea;
    sea.level = 0.5f;
    GIANT_CHECK(cells_with(lake_layers, t, 0, 0, 0, 0, features_for(lake_layers, {sea}, {})).size() == 1024);
}

GIANT_TEST("scatter graph: the world is gathered only for what graphs look at; world nodes load, save and check") {
    GroundRecipe recipe;
    recipe.steps = {straight_path(0.0, 4.0f)};
    Water lake;
    lake.name = "pond";
    lake.kind = WaterKind::lake;
    lake.outline = {{0, 0}, {1, 0}, {0, 1}};
    const std::vector<ScatterLayer> none{rocks()};
    GIANT_CHECK(scatter_feature_inputs({lake}, recipe, {}, none).empty());
    ScatterNode d = node("d", ScatterOp::distance_to, {"s"});
    d.to = ScatterFeature::paths;
    d.max = 10.0f;
    const std::vector<ScatterLayer> paths{graphed({node("s", ScatterOp::sample), d})};
    const ScatterFeatureInputs in = scatter_feature_inputs({lake}, recipe, {}, paths);
    GIANT_CHECK(in.lines.size() == 1 && in.water.empty() && in.places.empty());
    // Saved and loaded.
    ScatterNode a = node("a", ScatterOp::along);
    a.to = ScatterFeature::rivers;
    a.match = "brook";
    a.offset = -1.5f;
    a.sides = ScatterSides::middle;
    ScatterNode r = node("r", ScatterOp::around);
    r.to = ScatterFeature::places;
    r.match = "home";
    r.count = 5;
    r.min = 1.0f;
    r.max = 9.0f;
    ScatterNode m = node("m", ScatterOp::merge, {"a", "r", "d"});
    ScatterLayer l = graphed({node("s", ScatterOp::sample), d, a, r, m});
    l.graph->nodes[1].fade = 2.0f;
    GIANT_CHECK(!check_scatter_layer(l).has_value());
    Scene scene;
    scene.scatter = {l};
    Scene loaded;
    GIANT_CHECK(!load_scene(save_scene(scene), loaded).has_value() && loaded.scatter == scene.scatter);
    // Checked: along places, around anything but places, a tag-less around, a far distance.
    ScatterLayer bad = l;
    bad.graph->nodes[2].to = ScatterFeature::places;
    GIANT_CHECK(check_scatter_layer(bad).has_value());
    bad = l;
    bad.graph->nodes[3].to = ScatterFeature::water;
    GIANT_CHECK(check_scatter_layer(bad).has_value());
    bad = l;
    bad.graph->nodes[3].match.clear();
    GIANT_CHECK(check_scatter_layer(bad).has_value());
    bad = l;
    bad.graph->nodes[1].max = 300.0f;
    GIANT_CHECK(check_scatter_layer(bad).has_value());
}

GIANT_TEST("scatter graph: a lake's inside follows its shore (an L), deep water reads as far in, and canopies see the world") {
    const Terrain t = flat(0, 0, 0, 0);
    // An L: the square 0..40 less its top-right quarter.
    Water lake;
    lake.name = "ell";
    lake.kind = WaterKind::lake;
    lake.outline = {{0.0, 0.0}, {40.0, 0.0}, {40.0, 20.0}, {20.0, 20.0}, {20.0, 40.0}, {0.0, 40.0}};
    ScatterNode s = node("s", ScatterOp::sample);
    s.spacing = 2.0f;
    ScatterNode wet = node("w", ScatterOp::distance_to, {"s"});
    wet.to = ScatterFeature::water;
    wet.min = -256.0f;
    wet.max = -0.001f;
    const std::vector<ScatterLayer> layers{graphed({s, wet})};
    const ScatterFeatures f = features_for(layers, {lake}, {});
    GIANT_CHECK(f.lines.size() == 1 && in_lake(f.lines[0], 10.0, 10.0) && in_lake(f.lines[0], 30.0, 10.0) &&
                in_lake(f.lines[0], 10.0, 30.0) && !in_lake(f.lines[0], 30.0, 30.0) && !in_lake(f.lines[0], 50.0, 10.0));
    const std::vector<ScatterPoint> in = cells_with(layers, t, 0, 0, 0, 0, f);
    GIANT_CHECK(!in.empty());
    for (const ScatterPoint& q : in) GIANT_CHECK(!(q.transform.position.x > 20.5 && q.transform.position.z > 20.5));
    // A lake far wider than the reach: its middle is past every edge looked for, and still in the water.
    Water wide;
    wide.name = "wide";
    wide.kind = WaterKind::lake;
    wide.outline = {{-400.0, -400.0}, {400.0, -400.0}, {400.0, 400.0}, {-400.0, 400.0}};
    GIANT_CHECK(cells_with(layers, t, 0, 0, 0, 0, features_for(layers, {wide}, {})).size() == 1024);
    std::vector<ScatterLayer> dry = layers;
    dry[0].graph->nodes[1].min = 0.0f;
    dry[0].graph->nodes[1].max = 256.0f;
    GIANT_CHECK(cells_with(dry, t, 0, 0, 0, 0, features_for(dry, {wide}, {})).empty());
    // Inspecting a graph that reads the world: the node's counts and the points placed, as placed.
    const ScatterGraphInspection seen = inspect_scatter_graph(layers, 0, t, {0, 0}, &f);
    GIANT_CHECK(seen.nodes.size() == 2 && seen.nodes[1].points < seen.nodes[0].points && seen.placed == in.size());
    // Far canopies stand for the same points: fewer where the world keeps them out.
    std::vector<ScatterLayer> trees = dry;
    for (ScatterItem& item : trees[0].items) item.scale_min = item.scale_max = 4.0f;
    const std::vector<std::vector<ScatterShape>> shapes{
        std::vector<ScatterShape>(trees[0].items.size(), ScatterShape{0.5f, 0.5f, {0.2f, 0.6f, 0.1f}, 1.0f})};
    const Canopy bare = scatter_canopy(trees, shapes, t, {0, 0});
    const Canopy shored = scatter_canopy(trees, shapes, t, {0, 0}, &f);
    GIANT_CHECK(bare.points == 1024 && shored.points == 1024 - in.size());
}

GIANT_TEST("scatter graph: along and around are held to the caps by what they may make") {
    ScatterNode a = node("a", ScatterOp::along);
    a.to = ScatterFeature::paths;
    GIANT_CHECK(!check_scatter_layer(graphed({a})).has_value());
    // Eight rows merged, three times over: past the points a node may hold.
    std::vector<ScatterNode> nodes;
    std::vector<std::string> merges;
    for (int m = 0; m < 3; ++m) {
        std::vector<std::string> rows;
        for (int k = 0; k < 8; ++k) {
            ScatterNode r = a;
            r.id = "a" + std::to_string(m) + std::to_string(k);
            rows.push_back(r.id);
            nodes.push_back(r);
        }
        ScatterNode mg = node("", ScatterOp::merge, rows);
        mg.id = "m" + std::to_string(m);
        merges.push_back(mg.id);
        nodes.push_back(mg);
    }
    nodes.push_back(node("all", ScatterOp::merge, merges));
    GIANT_CHECK(check_scatter_layer(graphed(nodes)).has_value());
    // Rings round places pruned: the pairs are counted.
    ScatterNode r = node("r", ScatterOp::around);
    r.to = ScatterFeature::places;
    r.match = "home";
    r.count = 64;
    r.max = 8.0f;
    ScatterNode p = node("p", ScatterOp::prune, {"r"});
    p.distance = 1.0f;
    const std::optional<std::string> pruned = check_scatter_layer(graphed({r, p}));
    GIANT_CHECK(!pruned.has_value() || pruned->find("pairs") != std::string::npos);
}

GIANT_TEST("scatter brush: erase clears a stroke of rules and graph layers; layers avoiding it see the gap") {
    const Terrain t = flat(-1, -1, 1, 1);
    const auto near = [](const std::vector<ScatterPoint>& p, double x, double z, double r) {
        usize n = 0;
        for (const ScatterPoint& q : p) n += std::hypot(q.transform.position.x - x, q.transform.position.z - z) <= r;
        return n;
    };
    ScatterLayer l = rocks(2.0f);
    const std::vector<ScatterPoint> before = points(l, t, {0, 0});
    GIANT_CHECK(near(before, 20.0, 20.0, 6.0) > 10);
    // A stroke from (10, 20) to (30, 20), 6 m wide each side.
    const std::vector<GroundPoint> path{{10.0, 20.0}, {30.0, 20.0}};
    const std::vector<ScatterDab> stroke = stroke_dabs(path, 6.0f);
    GIANT_CHECK(stroke.size() == 8); // the first, then every 3 m over 20 m
    GIANT_CHECK(add_dabs(l.erase, stroke) == stroke.size());
    GIANT_CHECK(add_dabs(l.erase, stroke) == 0); // gone over again: nothing new
    const std::vector<GroundPoint> back{{30.0, 20.0}, {10.0, 20.0}};
    GIANT_CHECK(add_dabs(l.erase, stroke_dabs(back, 6.0f)) == 0); // nor backwards
    std::vector<ScatterDab> aside = l.erase;
    GIANT_CHECK(add_dabs(aside, stroke_dabs(std::vector<GroundPoint>{{10.0, 21.0}, {30.0, 21.0}}, 6.0f)) == 8); // a metre aside: all
    GIANT_CHECK(!check_scatter_layer(l).has_value());
    const std::vector<ScatterPoint> after = points(l, t, {0, 0});
    GIANT_CHECK(near(after, 20.0, 20.0, 5.9) == 0 && near(after, 10.0, 20.0, 5.9) == 0);
    // Only inside the stroke: every point outside it is still there, as it was.
    usize kept = 0;
    for (const ScatterPoint& q : before) {
        bool in = false;
        for (const ScatterDab& d : l.erase) {
            in = in || std::hypot(q.transform.position.x - d.x, q.transform.position.z - d.z) <= d.radius;
        }
        if (in) continue;
        ++kept;
        GIANT_CHECK(std::any_of(after.begin(), after.end(), [&](const ScatterPoint& a) { return a.transform == q.transform; }));
    }
    GIANT_CHECK(kept == after.size());
    // Many dabs of mixed sizes (looked up binned): every point left is outside all of them, and every
    // point taken was inside one.
    ScatterLayer many = rocks(1.0f);
    add_dabs(many.erase, stroke_dabs(std::vector<GroundPoint>{{2.0, 2.0}, {60.0, 50.0}, {5.0, 60.0}}, 1.5f));
    add_dabs(many.erase, stroke_dabs(std::vector<GroundPoint>{{40.0, 10.0}}, 9.0f));
    add_dabs(many.erase, stroke_dabs(std::vector<GroundPoint>{{-10.0, 30.0}}, 40.0f));
    GIANT_CHECK(many.erase.size() > 100);
    const auto inside_any = [&](double x, double z) {
        return std::any_of(many.erase.begin(), many.erase.end(), [&](const ScatterDab& d) {
            return std::hypot(x - d.x, z - d.z) <= d.radius;
        });
    };
    ScatterLayer whole = many;
    whole.erase.clear();
    const std::vector<ScatterPoint> left = points(many, t, {0, 0});
    usize taken = 0;
    for (const ScatterPoint& q : points(whole, t, {0, 0})) {
        const bool in = inside_any(q.transform.position.x, q.transform.position.z);
        taken += in ? 1u : 0u;
        const bool stayed = std::any_of(left.begin(), left.end(), [&](const ScatterPoint& a) { return a.transform == q.transform; });
        GIANT_CHECK(stayed != in);
    }
    GIANT_CHECK(taken > 500);
    // A graph layer is erased alike.
    ScatterNode s = node("s", ScatterOp::sample);
    s.spacing = 2.0f;
    ScatterLayer g = graphed({s});
    g.erase = l.erase;
    GIANT_CHECK(near(points(g, t, {0, 0}), 20.0, 20.0, 5.9) == 0);
    // A layer avoiding the erased one is no longer kept from the points erased.
    ScatterLayer under = rocks(1.0f);
    under.name = "under";
    under.avoid = {{"rocks", 1.5f}};
    ScatterLayer plain = rocks(2.0f);
    const std::vector<ScatterLayer> with{l, under}, without{plain, under};
    GIANT_CHECK(!check_scatter_layers(with).has_value());
    std::vector<ScatterPoint> a, b;
    scatter_cell(with, 1, t, {0, 0}, a);
    scatter_cell(without, 1, t, {0, 0}, b);
    GIANT_CHECK(near(a, 20.0, 20.0, 4.0) > near(b, 20.0, 20.0, 4.0));
    // Bad dabs are refused; dense layers take them (a mask holds them: dense_mask.h).
    ScatterLayer bad = l;
    bad.erase.push_back({0.0, 0.0, 0.0f});
    GIANT_CHECK(check_scatter_layer(bad).has_value());
    bad.erase = std::vector<ScatterDab>(k_max_scatter_dabs + 1, ScatterDab{});
    GIANT_CHECK(check_scatter_layer(bad).has_value());
    ScatterLayer dense = rocks();
    dense.dense = true;
    dense.erase = {{0.0, 0.0, 1.0f}};
    GIANT_CHECK(!check_scatter_layer(dense).has_value());
}

GIANT_TEST("scatter brush: a paint node places points inside its dabs only, merged with the rest; saved as text") {
    const Terrain t = flat(-1, -1, 1, 1);
    ScatterNode s = node("s", ScatterOp::sample);
    s.spacing = 8.0f;
    ScatterNode p = node("p", ScatterOp::paint);
    p.spacing = 1.0f;
    ScatterNode m = node("m", ScatterOp::merge, {"s", "p"});
    ScatterLayer l = graphed({s, p, m});
    GIANT_CHECK(!check_scatter_layer(l).has_value());
    const usize plain = points(l, t, {0, 0}).size(); // the sample's alone: no dabs, nothing painted
    l.graph->nodes[1].dabs = {{20.0, 20.0, 3.0f}};
    GIANT_CHECK(!check_scatter_layer(l).has_value());
    const std::vector<ScatterPoint> painted = points(l, t, {0, 0});
    usize inside = 0;
    for (const ScatterPoint& q : painted) {
        inside += std::hypot(q.transform.position.x - 20.0, q.transform.position.z - 20.0) <= 3.0 ? 1u : 0u;
    }
    GIANT_CHECK(inside >= 20 && painted.size() - plain >= 20 && painted.size() - plain <= inside);
    GIANT_CHECK(scatter_candidates(l, {0, 0}) > 64 * 64);
    // Text both ways, the dabs and an erase list with them.
    Scene scene;
    l.erase = {{40.0, 40.0, 2.5f}};
    scene.scatter = {l};
    Scene loaded;
    GIANT_CHECK(!load_scene(save_scene(scene), loaded).has_value());
    GIANT_CHECK(loaded.scatter.size() == 1 && loaded.scatter[0] == l);
    // A paint node takes no inputs and checks its dabs.
    ScatterLayer wired = l;
    wired.graph->nodes[1].inputs = {"s"};
    GIANT_CHECK(check_scatter_layer(wired).has_value());
    ScatterLayer far = l;
    far.graph->nodes[1].dabs = {{2e8, 0.0, 1.0f}};
    GIANT_CHECK(check_scatter_layer(far).has_value());
}

GIANT_TEST("scatter brush: brushed_areas tells strokes alone apart from any other change") {
    ScatterLayer l = rocks();
    ScatterNode s = node("s", ScatterOp::sample);
    ScatterNode p = node("p", ScatterOp::paint);
    ScatterNode m = node("m", ScatterOp::merge, {"s", "p"});
    ScatterLayer g = graphed({s, p, m});
    const std::vector<ScatterLayer> before{l, g};
    std::vector<ScatterLayer> after = before;
    auto same = brushed_areas(after, {}, placed_layers(before, {}));
    GIANT_CHECK(same.has_value() && same->empty());
    after[0].erase = {{10.0, 20.0, 2.0f}};
    after[1].graph->nodes[1].dabs = {{-5.0, 5.0, 1.0f}};
    const auto areas = brushed_areas(after, {}, placed_layers(before, {}));
    GIANT_CHECK(areas.has_value() && areas->size() == 2); // the cells they touch
    GIANT_CHECK((*areas)[0] == (ScatterArea{-64.0, 0.0, 0.0, 64.0}));
    GIANT_CHECK((*areas)[1] == (ScatterArea{0.0, 0.0, 64.0, 64.0}));
    // A dab moved from the erase list to the paint node is a change (both of its lists).
    std::vector<ScatterLayer> erased = before, painted = before;
    erased[1].erase = {{10.0, 10.0, 2.0f}};
    painted[1].graph->nodes[1].dabs = {{10.0, 10.0, 2.0f}};
    const auto moved = brushed_areas(painted, {}, placed_layers(erased, {}));
    GIANT_CHECK(moved.has_value() && moved->size() == 1);
    // A long stroke over many cells: one box round it.
    std::vector<ScatterLayer> long_stroke = before;
    long_stroke[0].erase = stroke_dabs(std::vector<GroundPoint>{{0.0, 0.0}, {6000.0, 0.0}}, 100.0f);
    const auto wide = brushed_areas(long_stroke, {}, placed_layers(before, {}));
    GIANT_CHECK(wide.has_value() && wide->size() == 1 && (*wide)[0].from_x == -100.0 && (*wide)[0].to_x == 6100.0);
    // Taken back: the same box again.
    const auto back = brushed_areas(before, {}, placed_layers(after, {}));
    GIANT_CHECK(back.has_value() && back->size() == 2);
    // Anything else: none (everything again).
    std::vector<ScatterLayer> other = after;
    other[0].spacing = 3.0f;
    GIANT_CHECK(!brushed_areas(other, {}, placed_layers(before, {})).has_value());
    GIANT_CHECK(!brushed_areas(std::vector<ScatterLayer>{l}, {}, placed_layers(before, {})).has_value());
}

// --- Subgraphs (PCG piece 4b) ---

namespace {

ScatterNode call(const char* id, const char* graph, std::vector<std::string> inputs = {}) {
    ScatterNode n = node(id, ScatterOp::subgraph, std::move(inputs));
    n.subgraph = graph;
    return n;
}
ScatterNode input(const char* id, u32 index) {
    ScatterNode n = node(id, ScatterOp::input);
    n.index = index;
    return n;
}

// "thin": keeps half of input 0's points, then gives them item `item`.
ScatterSubgraph thin(u32 item = 1) {
    ScatterNode k = node("k", ScatterOp::keep, {"in"});
    k.share = 0.5f;
    ScatterNode i = node("i", ScatterOp::items, {"k"});
    i.items = {item};
    return {"thin", ScatterGraph{{input("in", 0), k, i}, ""}};
}

} // namespace

GIANT_TEST("scatter subgraphs: expanded with prefixed ids, inputs wired to the caller's, nested") {
    ScatterNode s = node("s", ScatterOp::sample);
    s.spacing = 2.0f;
    const ScatterGraph g{{s, call("a", "thin", {"s"})}, ""};
    const std::vector<ScatterSubgraph> library{thin()};
    ScatterGraph flat;
    GIANT_CHECK(!expand_scatter_graph(g, library, flat).has_value());
    // s, a/in (the caller's s), a/k, a/i, then a: a merge of the output.
    GIANT_CHECK(flat.nodes.size() == 5 && flat.output.empty());
    GIANT_CHECK(flat.nodes[0] == s);
    GIANT_CHECK(flat.nodes[1].id == "a/in" && flat.nodes[1].op == ScatterOp::merge && flat.nodes[1].inputs == std::vector<std::string>{"s"});
    GIANT_CHECK(flat.nodes[2].id == "a/k" && flat.nodes[2].op == ScatterOp::keep && flat.nodes[2].inputs == std::vector<std::string>{"a/in"});
    GIANT_CHECK(flat.nodes[3].id == "a/i" && flat.nodes[3].items == std::vector<u32>{1});
    GIANT_CHECK(flat.nodes[4].id == "a" && flat.nodes[4].op == ScatterOp::merge && flat.nodes[4].inputs == std::vector<std::string>{"a/i"});
    GIANT_CHECK(!check_scatter_graph(flat, 2).has_value());
    GIANT_CHECK(expands_to(g, library, flat));
    // Nested: "twice" runs thin on its input, then thin again.
    const ScatterSubgraph twice{"twice", ScatterGraph{{input("x", 0), call("one", "thin", {"x"}), call("two", "thin", {"one"})}, ""}};
    const std::vector<ScatterSubgraph> both{thin(), twice};
    GIANT_CHECK(!check_scatter_subgraphs(both).has_value());
    const ScatterGraph outer{{s, call("t", "twice", {"s"})}, ""};
    GIANT_CHECK(!expand_scatter_graph(outer, both, flat).has_value());
    GIANT_CHECK(flat.nodes.size() == 1 + 1 + 4 + 4 + 1); // s, t/x, each run of thin (and its merge), t
    GIANT_CHECK(flat.nodes[2].id == "t/one/in" && flat.nodes[2].inputs == std::vector<std::string>{"t/x"});
    GIANT_CHECK(flat.nodes[6].id == "t/two/in" && flat.nodes[6].inputs == std::vector<std::string>{"t/one"});
    GIANT_CHECK(flat.nodes.back().id == "t" && flat.nodes.back().inputs == std::vector<std::string>{"t/two"});
    GIANT_CHECK(!check_scatter_graph(flat, 2).has_value() && expands_to(outer, both, flat));
    // A graph without calls is its own expansion.
    GIANT_CHECK(!expand_scatter_graph(ScatterGraph{{s}, ""}, {}, flat).has_value() && flat == (ScatterGraph{{s}, ""}));
}

GIANT_TEST("scatter subgraphs: unknown names, running itself, nesting too deep, missing inputs and too many nodes are refused") {
    ScatterNode s = node("s", ScatterOp::sample);
    ScatterGraph flat;
    // Not in the library.
    auto bad = expand_scatter_graph(ScatterGraph{{s, call("a", "nope", {"s"})}, ""}, {}, flat);
    GIANT_CHECK(bad.has_value() && bad->find("nope") != std::string::npos);
    // Running itself, directly and through another.
    const ScatterSubgraph self{"self", ScatterGraph{{input("in", 0), call("again", "self", {"in"})}, ""}};
    bad = check_scatter_subgraphs(std::vector<ScatterSubgraph>{self});
    GIANT_CHECK(bad.has_value() && bad->find("itself") != std::string::npos);
    const ScatterSubgraph ping{"ping", ScatterGraph{{input("in", 0), call("c", "pong", {"in"})}, ""}};
    const ScatterSubgraph pong{"pong", ScatterGraph{{input("in", 0), call("c", "ping", {"in"})}, ""}};
    bad = expand_scatter_graph(ScatterGraph{{s, call("a", "ping", {"s"})}, ""}, std::vector<ScatterSubgraph>{ping, pong}, flat);
    GIANT_CHECK(bad.has_value() && bad->find("itself") != std::string::npos);
    // Nested five deep: refused; four: allowed.
    std::vector<ScatterSubgraph> chain{thin()};
    for (const char* name : {"d1", "d2", "d3", "d4"}) {
        const std::string inner = chain.back().name;
        ScatterSubgraph next{name, ScatterGraph{{input("in", 0), call("c", inner.c_str(), {"in"})}, ""}};
        chain.push_back(std::move(next));
    }
    GIANT_CHECK(!expand_scatter_graph(ScatterGraph{{s, call("a", "d3", {"s"})}, ""}, chain, flat).has_value());
    bad = expand_scatter_graph(ScatterGraph{{s, call("a", "d4", {"s"})}, ""}, chain, flat);
    GIANT_CHECK(bad.has_value() && bad->find("deep") != std::string::npos);
    // An input the call does not pass; an input node in a layer's own graph.
    bad = expand_scatter_graph(ScatterGraph{{call("a", "thin")}, ""}, std::vector<ScatterSubgraph>{thin()}, flat);
    GIANT_CHECK(bad.has_value() && bad->find("input 0") != std::string::npos);
    GIANT_CHECK(expand_scatter_graph(ScatterGraph{{input("in", 0)}, ""}, {}, flat).has_value());
    // Expanded past 256 nodes: a library graph of 60 nodes run five times.
    ScatterSubgraph big{"big", {}};
    big.graph.nodes.push_back(input("in", 0));
    for (int k = 1; k < 60; ++k) {
        const std::string prev = big.graph.nodes.back().id;
        ScatterNode keep = node("k", ScatterOp::keep, {prev});
        keep.id = "k" + std::to_string(k);
        big.graph.nodes.push_back(keep);
    }
    const std::vector<ScatterSubgraph> bigs{big};
    GIANT_CHECK(!check_scatter_subgraphs(bigs).has_value());
    ScatterGraph many{{s}, ""};
    for (int k = 0; k < 5; ++k) many.nodes.push_back(call(("c" + std::to_string(k)).c_str(), "big", {"s"}));
    bad = expand_scatter_graph(many, bigs, flat);
    GIANT_CHECK(bad.has_value() && bad->find("256") != std::string::npos);
    many.nodes.pop_back();
    GIANT_CHECK(!expand_scatter_graph(many, bigs, flat).has_value() && flat.nodes.size() == 1 + 4 * 61);
    // A paint node in a library graph, and two graphs of one name.
    ScatterSubgraph painted = thin();
    painted.graph.nodes.push_back(node("p", ScatterOp::paint));
    GIANT_CHECK(check_scatter_subgraphs(std::vector<ScatterSubgraph>{painted}).has_value());
    GIANT_CHECK(check_scatter_subgraphs(std::vector<ScatterSubgraph>{thin(), thin()}).has_value());
    // A library graph is checked as it runs: an item a layer could not have, a prune distance too long.
    GIANT_CHECK(check_scatter_subgraphs(std::vector<ScatterSubgraph>{thin(64)}).has_value());
}

GIANT_TEST("scatter subgraphs: a layer running one places what the graph flattened by hand does, items the caller's") {
    const Terrain t = flat(-1, -1, 1, 1, 2.0f);
    const std::vector<ScatterSubgraph> library{thin(1)};
    ScatterNode s = node("s", ScatterOp::sample);
    s.spacing = 2.0f;
    const ScatterLayer l = graphed({s, call("a", "thin", {"s"})});
    // Checked against the library: without it, the name is not there.
    GIANT_CHECK(!check_scatter_layer(l, library).has_value() && check_scatter_layer(l).has_value());
    GIANT_CHECK(!check_scatter_layers(std::vector<ScatterLayer>{l}, library).has_value());
    // Flattened by hand.
    ScatterNode in = node("a/in", ScatterOp::merge, {"s"});
    ScatterNode k = node("a/k", ScatterOp::keep, {"a/in"});
    k.share = 0.5f;
    ScatterNode i = node("a/i", ScatterOp::items, {"a/k"});
    i.items = {1};
    const ScatterLayer by_hand = graphed({s, in, k, i, node("a", ScatterOp::merge, {"a/i"})});
    const std::vector<ScatterLayer> placed = placed_layers(std::vector<ScatterLayer>{l}, library);
    GIANT_CHECK(placed.size() == 1 && placed[0] == by_hand);
    const std::vector<ScatterPoint> p = points(placed[0], t, {0, 0});
    GIANT_CHECK(same(p, points(by_hand, t, {0, 0})) && p.size() > 400 && p.size() < 640);
    for (const ScatterPoint& q : p) GIANT_CHECK(q.item == 1); // the calling layer's item 1 (its cube)
    // Run twice, each run makes its own choices.
    const ScatterLayer two = graphed({s, call("a", "thin", {"s"}), call("b", "thin", {"s"})});
    const std::vector<ScatterLayer> both = placed_layers(std::vector<ScatterLayer>{two}, library);
    ScatterLayer only_b = both[0];
    only_b.graph->output = "b";
    GIANT_CHECK(!same(points(only_b, t, {0, 0}), p));
    // A layer whose graph cannot be expanded places nothing.
    const std::vector<ScatterLayer> none = placed_layers(std::vector<ScatterLayer>{l}, {});
    GIANT_CHECK(none[0].graph.has_value() && none[0].graph->nodes.empty() && points(none[0], t, {0, 0}).empty());
}

GIANT_TEST("scatter subgraphs: a library edit is a change to every layer running it; never taken for brush strokes") {
    std::vector<ScatterSubgraph> library{thin(1)};
    ScatterNode s = node("s", ScatterOp::sample);
    ScatterNode p = node("p", ScatterOp::paint);
    const ScatterLayer l = graphed({s, p, node("m", ScatterOp::merge, {"s", "p"}), call("a", "thin", {"m"})});
    const std::vector<ScatterLayer> layers{rocks(), l};
    const std::vector<ScatterLayer> placed = placed_layers(layers, library);
    GIANT_CHECK(same_placed_layers(layers, library, placed));
    GIANT_CHECK(!same_placed_layers(layers, {}, placed)); // the graph gone from the library
    // A field of a node in the library graph.
    std::vector<ScatterSubgraph> edited = library;
    edited[0].graph.nodes[1].share = 0.25f;
    GIANT_CHECK(!same_placed_layers(layers, edited, placed));
    GIANT_CHECK(!brushed_areas(layers, edited, placed).has_value());
    GIANT_CHECK(same_placed_layers(layers, edited, placed_layers(layers, edited)));
    // Its output, and a node's id.
    edited = library;
    edited[0].graph.output = "k";
    GIANT_CHECK(!same_placed_layers(layers, edited, placed) && !brushed_areas(layers, edited, placed).has_value());
    edited = library;
    edited[0].graph.nodes[2].id = "j";
    GIANT_CHECK(!same_placed_layers(layers, edited, placed));
    // A graph no layer runs: nothing changes.
    edited = library;
    edited.push_back({"unused", ScatterGraph{{s}, ""}});
    GIANT_CHECK(same_placed_layers(layers, edited, placed));
    // The layer's own fields and its root nodes still count; a paint stroke alone is brushed.
    std::vector<ScatterLayer> changed = layers;
    changed[1].seed = 5;
    GIANT_CHECK(!same_placed_layers(changed, library, placed));
    changed = layers;
    changed[1].graph->nodes[1].dabs = {{10.0, 10.0, 2.0f}};
    GIANT_CHECK(!same_placed_layers(changed, library, placed));
    const auto brushed = brushed_areas(changed, library, placed);
    GIANT_CHECK(brushed.has_value() && brushed->size() == 1);
    // Saved with the scene and read back; a layer running a graph not in the library is refused.
    Scene scene;
    scene.scatter = layers;
    scene.scatter_graphs = library;
    Scene loaded;
    const std::string text = save_scene(scene);
    GIANT_CHECK(!load_scene(text, loaded).has_value() && loaded.scatter == scene.scatter && loaded.scatter_graphs == library);
    scene.scatter_graphs.clear();
    GIANT_CHECK(load_scene(save_scene(scene), loaded).has_value());
}

GIANT_TEST("scatter subgraphs: an avoid_layer node in a library graph is the running layer's: its points keep clear") {
    const Terrain t = flat(-1, -1, 1, 1);
    ScatterLayer trees = rocks(10.0f);
    trees.name = "trees";
    ScatterNode a = node("a", ScatterOp::avoid_layer, {"in"});
    a.layer = "trees";
    a.distance = 4.0f;
    const std::vector<ScatterSubgraph> library{{"clear", ScatterGraph{{input("in", 0), a}, ""}}};
    ScatterNode s = node("s", ScatterOp::sample);
    s.spacing = 1.0f;
    const ScatterLayer grass = graphed({s, call("c", "clear", {"s"})}, "grass");
    const std::vector<ScatterLayer> layers{trees, grass};
    GIANT_CHECK(!check_scatter_layers(layers, library).has_value());
    const std::vector<ScatterLayer> placed = placed_layers(layers, library);
    const std::vector<ScatterPoint> kept = cells_points(placed, 1, t, 0, 0, 0, 0);
    GIANT_CHECK(kept.size() > 1000 && kept.size() < 64 * 64);
    GIANT_CHECK(closest(cells_points(placed, 0, t, -1, -1, 1, 1), kept, false) >= 4.0);
    // Naming a layer not there, or one after it: refused, the node named by its expanded id.
    const std::vector<ScatterLayer> after{grass, trees};
    const auto bad = check_scatter_layers(after, library);
    GIANT_CHECK(bad.has_value() && bad->find("c/a") != std::string::npos);
    GIANT_CHECK(check_scatter_layers(std::vector<ScatterLayer>{grass}, library).has_value());
}

GIANT_TEST("scatter graph: the points cap counts a one-input merge nothing else reads once, as it hands its points on") {
    ScatterNode s = node("s", ScatterOp::sample);
    s.spacing = 0.25f; // some 67000 points a cell
    // Fifteen pass-through merges after it, as nested subgraph calls' ends make: the points once.
    std::vector<ScatterNode> passes{s};
    std::vector<ScatterNode> keeps{s};
    for (int k = 0; k < 15; ++k) {
        const std::string prev = passes.back().id;
        ScatterNode m = node("m", ScatterOp::merge, {prev});
        m.id = "m" + std::to_string(k);
        passes.push_back(m);
        ScatterNode kp = node("k", ScatterOp::keep, {keeps.back().id});
        kp.id = "k" + std::to_string(k);
        keeps.push_back(kp);
    }
    GIANT_CHECK(!check_scatter_graph(ScatterGraph{passes, ""}, 2).has_value());
    // Fifteen keeps each hold their own: past the cap.
    const auto too_many = check_scatter_graph(ScatterGraph{keeps, ""}, 2);
    GIANT_CHECK(too_many.has_value() && too_many->find("together") != std::string::npos);
}

GIANT_TEST("scatter subgraphs: an expanded id too long is told as one, not as a written id") {
    ScatterNode s = node("s", ScatterOp::sample);
    s.id = std::string(400, 'a') + "/" + std::string(400, 'b');
    const auto bad = check_scatter_graph(ScatterGraph{{s}, ""}, 1);
    GIANT_CHECK(bad.has_value() && bad->find("subgraph nodes it lies in") != std::string::npos &&
                bad->find("each id 1 to 128 bytes") != std::string::npos);
    s.id.clear();
    GIANT_CHECK(check_scatter_graph(ScatterGraph{{s}, ""}, 1) == std::optional<std::string>("a node's id is 1 to 128 bytes"));
}

GIANT_TEST("scatter graph panel: a node's x and y are saved only when set, and moving one places nothing again") {
    ScatterNode s = node("s", ScatterOp::sample);
    ScatterNode k = node("k", ScatterOp::keep, {"s"});
    k.share = 0.5f;
    k.x = 120.0f;
    k.y = -40.5f;
    k.has_xy = true;
    ScatterNode p = node("p", ScatterOp::paint);
    ScatterNode m = node("m", ScatterOp::merge, {"k", "p"});
    const ScatterLayer l = graphed({s, k, p, m});
    // Saved (only the node given a place has x and y) and read back.
    const std::string text = scatter_graph_text(*l.graph);
    GIANT_CHECK(text.find("\"x\"") != std::string::npos && text.find("120") != std::string::npos);
    ScatterGraph back;
    GIANT_CHECK(!read_scatter_graph_text(text, back).has_value() && back == *l.graph);
    GIANT_CHECK(back.nodes[1].has_xy && back.nodes[1].x == 120.0f && back.nodes[1].y == -40.5f && !back.nodes[0].has_xy);
    Scene scene;
    scene.scatter = {l};
    Scene loaded;
    GIANT_CHECK(!load_scene(save_scene(scene), loaded).has_value() && loaded.scatter == scene.scatter);
    // Both or neither, and finite.
    GIANT_CHECK(read_scatter_graph_text(R"({"nodes": [{"id": "s", "op": "sample", "x": 1}]})", back).has_value());
    GIANT_CHECK(read_scatter_graph_text(R"({"nodes": [{"id": "s", "op": "sample", "x": 1, "y": 1e9}]})", back).has_value());
    // Moved (or given a place for the first time): the same placing, but no longer equal (so it is saved).
    const std::vector<ScatterLayer> layers{rocks(), l};
    const std::vector<ScatterLayer> placed = placed_layers(layers, {});
    std::vector<ScatterLayer> moved = layers;
    moved[1].graph->nodes[1].x = 300.0f;
    moved[1].graph->nodes[0].has_xy = true;
    GIANT_CHECK(!(moved == layers));
    GIANT_CHECK(same_placed_layers(moved, {}, placed));
    GIANT_CHECK(same_placed_graph(*moved[1].graph, *layers[1].graph));
    // A move with a stroke is still brushed alone; a field change is not.
    moved[1].graph->nodes[2].dabs = {{10.0, 10.0, 2.0f}};
    GIANT_CHECK(!same_placed_layers(moved, {}, placed));
    const auto brushed = brushed_areas(moved, {}, placed);
    GIANT_CHECK(brushed.has_value() && brushed->size() == 1);
    moved[1].graph->nodes[1].share = 0.25f;
    GIANT_CHECK(!brushed_areas(moved, {}, placed).has_value() && !same_placed_graph(*moved[1].graph, *layers[1].graph));
    // In a library graph a layer runs, too.
    std::vector<ScatterSubgraph> library{thin(1)};
    const std::vector<ScatterLayer> running{rocks(), graphed({s, call("a", "thin", {"s"})})};
    const std::vector<ScatterLayer> placed_running = placed_layers(running, library);
    library[0].graph.nodes[1].x = 5.0f;
    library[0].graph.nodes[1].has_xy = true;
    GIANT_CHECK(same_placed_layers(running, library, placed_running));
}

GIANT_TEST("scatter graph panel: a node's points in a cell are what the graph hands on there with it as the output") {
    const Terrain t = flat(-2, -2, 2, 2, 2.0f);
    ScatterNode s = node("s", ScatterOp::sample);
    s.spacing = 3.0f;
    ScatterNode k = node("k", ScatterOp::keep, {"s"});
    k.share = 0.5f;
    ScatterNode pr = node("p", ScatterOp::prune, {"k"});
    pr.distance = 4.0f;
    ScatterNode i = node("i", ScatterOp::items, {"p"});
    i.items = {0};
    std::vector<ScatterLayer> layers{graphed({s, k, pr, i})};
    for (const CellCoord c : {CellCoord{0, 0}, CellCoord{-1, 1}}) {
        // The output: its placements.
        const std::vector<ScatterPoint> placed = cells_points(layers, 0, t, c.x, c.z, c.x, c.z);
        const std::vector<ScatterNodePoint> out = scatter_node_points(layers, 0, "i", t, c);
        GIANT_CHECK(out.size() == placed.size() && !out.empty());
        for (usize n = 0; n < out.size() && n < placed.size(); ++n) {
            GIANT_CHECK(out[n].x == placed[n].transform.position.x && out[n].z == placed[n].transform.position.z &&
                        out[n].y == 2.0);
        }
        // A node before it: what the graph places with that node as its output.
        for (const char* id : {"s", "k"}) {
            std::vector<ScatterLayer> upto = layers;
            upto[0].graph->output = id;
            const std::vector<ScatterPoint> want = cells_points(upto, 0, t, c.x, c.z, c.x, c.z);
            const std::vector<ScatterNodePoint> got = scatter_node_points(layers, 0, id, t, c);
            GIANT_CHECK(got.size() == want.size() && !got.empty());
            for (usize n = 0; n < got.size() && n < want.size(); ++n) {
                GIANT_CHECK(got[n].x == want[n].transform.position.x && got[n].z == want[n].transform.position.z);
            }
        }
        GIANT_CHECK(scatter_node_points(layers, 0, "s", t, c).size() > scatter_node_points(layers, 0, "k", t, c).size());
    }
    // A node not there, a cell with no ground, a layer with no graph: nothing.
    GIANT_CHECK(scatter_node_points(layers, 0, "nope", t, {0, 0}).empty());
    GIANT_CHECK(scatter_node_points(layers, 0, "s", t, {9, 9}).empty());
    layers.push_back(rocks());
    GIANT_CHECK(scatter_node_points(layers, 1, "s", t, {0, 0}).empty());
}

GIANT_TEST("scatter graph panel: a node's point on a cell's edge is one cell's, as its placement is") {
    const Terrain t = flat(-2, -2, 2, 2, 2.0f);
    // 128 m apart, no jitter: points at 64 + 128 i, on the corners where four cells meet.
    ScatterNode s = node("s", ScatterOp::sample);
    s.spacing = 128.0f;
    s.jitter = 0.0f;
    const std::vector<ScatterLayer> layers{graphed({s})};
    usize shown = 0, placed = 0;
    for (const CellCoord c : {CellCoord{0, 0}, CellCoord{1, 0}, CellCoord{0, 1}, CellCoord{1, 1}}) {
        const usize here = scatter_node_points(layers, 0, "s", t, c).size();
        GIANT_CHECK(here == cells_points(layers, 0, t, c.x, c.z, c.x, c.z).size());
        shown += here;
        placed += cells_points(layers, 0, t, c.x, c.z, c.x, c.z).size();
    }
    GIANT_CHECK(placed == 1 && shown == 1); // (64, 64): the cell (1, 1)'s alone
    GIANT_CHECK(scatter_node_points(layers, 0, "s", t, {1, 1}).size() == 1);
}

GIANT_TEST("scatter: brush dabs added and restored binned agree with one by one; tens of thousands stay quick") {
    // The one-by-one rules (add_dabs's covered test, restore's middles under the stroke).
    const auto add_slow = [](std::vector<ScatterDab>& dabs, const std::vector<ScatterDab>& stroke) {
        usize added = 0;
        for (const ScatterDab& d : stroke) {
            const bool covered = std::any_of(dabs.begin(), dabs.end(), [&](const ScatterDab& e) {
                const double reach = static_cast<double>(e.radius) - 0.999 * static_cast<double>(d.radius);
                const double dx = d.x - e.x, dz = d.z - e.z;
                return reach >= 0.0 && dx * dx + dz * dz <= reach * reach;
            });
            if (covered) continue;
            dabs.push_back(d);
            ++added;
        }
        return added;
    };
    u32 seed = 12345u;
    const auto unit = [&seed] {
        seed = seed * 1664525u + 1013904223u;
        return static_cast<double>(seed >> 8) / 16777216.0;
    };
    std::vector<ScatterDab> fast, slow;
    for (int s = 0; s < 60; ++s) {
        std::vector<GroundPoint> path;
        const int n = 1 + static_cast<int>(unit() * 6.0);
        for (int k = 0; k < n; ++k) path.push_back({unit() * 80.0 - 40.0, unit() * 80.0 - 40.0});
        // (Some strokes again over an earlier one's path, some backwards.)
        const float radius = static_cast<float>(0.5 + unit() * (s % 7 == 0 ? 12.0 : 3.0));
        std::vector<ScatterDab> stroke = stroke_dabs(path, radius);
        if (s % 5 == 4) std::reverse(stroke.begin(), stroke.end());
        GIANT_CHECK(add_dabs(fast, stroke) == add_slow(slow, stroke));
        if (s % 9 == 8) GIANT_CHECK(add_dabs(fast, stroke) == 0 && add_slow(slow, stroke) == 0);
    }
    GIANT_CHECK(fast.size() == slow.size() && fast.size() > 500);
    bool same = fast.size() == slow.size();
    for (usize i = 0; same && i < fast.size(); ++i) same = fast[i] == slow[i];
    GIANT_CHECK(same);
    const std::vector<ScatterDab> wipe = stroke_dabs(std::vector<GroundPoint>{{-30.0, -5.0}, {30.0, 5.0}}, 4.0f);
    std::vector<usize> under;
    for (usize i = 0; i < fast.size(); ++i) {
        const bool in = std::any_of(wipe.begin(), wipe.end(), [&](const ScatterDab& w) {
            const double dx = fast[i].x - w.x, dz = fast[i].z - w.z;
            return dx * dx + dz * dz <= double{w.radius} * w.radius;
        });
        if (in) under.push_back(i);
    }
    GIANT_CHECK(!under.empty() && dabs_under(fast, wipe) == under);
    // Tens of thousands of dabs (long strokes over a big map): each added stroke looks only near it.
    std::vector<ScatterDab> big;
    const auto start = std::chrono::steady_clock::now();
    for (int row = 0; row < 64; ++row) {
        const double z = row * 3.0;
        add_dabs(big, stroke_dabs(std::vector<GroundPoint>{{0.0, z}, {1000.0, z + 1.0}}, 2.0f));
    }
    const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
    std::printf("    %zu dabs added in %.3f s\n", big.size(), seconds);
    GIANT_CHECK(big.size() > 60000 && big.size() <= k_max_scatter_dabs);
    GIANT_CHECK(seconds < 5.0); // (one by one: about 2 billion tests)
    GIANT_CHECK(!check_scatter_dabs(big).has_value());
}

GIANT_TEST("scatter: placed layers keep off trails and roads and what stands beside them, their wires too; a plain path, a layer told not to and a graph that looks at paths are left alone") {
    const Terrain t = flat(-1, -1, 1, 1);
    ScatterLayer trees;
    trees.name = "trees";
    trees.items.push_back({});
    trees.spacing = 1.5f;
    std::vector<ScatterLayer> layers{trees};
    GroundRecipe recipe;
    recipe.steps = {straight_path(32.0, 8.0f)}; // (its edges at 28 and 36; its right is +z: it runs along +x)
    recipe.steps[0].surface = PathSurface::road;
    RoadPropRule poles;
    poles.kit = "pole";
    poles.side = RoadPropSide::right;
    poles.offset = 5.0f; // (at z = 41)
    poles.wires = true;
    poles.wire_count = 2;
    poles.wire_spread = 2.0f;
    const auto cell = [&](const std::vector<ScatterLayer>& of, const GroundRecipe& r) {
        const ScatterFeatures f = features_for(of, {}, r);
        std::vector<ScatterPoint> out;
        scatter_cell(of, 0, t, {0, 0}, out, &f);
        return out;
    };
    // How many stand from z = a to b.
    const auto in = [](const std::vector<ScatterPoint>& points, double a, double b) {
        return std::count_if(points.begin(), points.end(), [&](const ScatterPoint& p) { return p.transform.position.z >= a && p.transform.position.z <= b; });
    };
    const std::vector<ScatterPoint> kept = cell(layers, recipe);
    GroundRecipe none;
    const std::vector<ScatterPoint> all = cell(layers, none);
    GIANT_CHECK(in(all, 27.0, 37.0) > 100 && in(kept, 27.01, 36.99) == 0);
    // Only those are gone, the rest where they stood.
    GIANT_CHECK(kept.size() == all.size() - static_cast<usize>(in(all, 27.0, 37.0)));
    for (const ScatterPoint& p : kept) GIANT_CHECK(std::find(all.begin(), all.end(), p) != all.end());
    // Poles with wires on the right: 1 m half their spread and 2 m more each way; none lost on the left.
    recipe.steps[0].props = {poles};
    const std::vector<ScatterPoint> wired = cell(layers, recipe);
    GIANT_CHECK(in(kept, 38.0, 44.0) > 40 && in(wired, 38.01, 43.99) == 0);
    GIANT_CHECK(in(wired, 0.0, 26.0) == in(kept, 0.0, 26.0) && in(wired, 44.01, 64.0) == in(kept, 44.01, 64.0));
    // The far canopy has the same points.
    const ScatterFeatures f = features_for(layers, {}, recipe);
    const std::vector<std::vector<ScatterShape>> shapes{{ScatterShape{1.0f, 8.0f}}};
    GIANT_CHECK(scatter_canopy(layers, shapes, t, {0, 0}, &f).points == wired.size());
    // A layer avoiding the trees sees none on the road.
    std::vector<ScatterLayer> two{trees, trees};
    two[1].name = "bushes";
    two[1].seed = 9;
    two[1].keep_off_paths = false;
    two[1].avoid = {{"trees", 1.5f}};
    const ScatterFeatures g = features_for(two, {}, recipe);
    std::vector<ScatterPoint> bushes;
    scatter_cell(two, 1, t, {0, 0}, bushes, &g);
    GIANT_CHECK(in(bushes, 29.0, 35.0) > in(bushes, 12.0, 18.0) && in(bushes, 29.0, 35.0) > 40);
    // Told not to, or with no surface, or by a graph that looks at paths: as without the road.
    layers[0].keep_off_paths = false;
    GIANT_CHECK(cell(layers, recipe) == all);
    GIANT_CHECK(scatter_feature_inputs({}, recipe, {}, layers).empty());
    layers[0].keep_off_paths = true;
    GroundRecipe plain = recipe;
    plain.steps[0].surface = PathSurface::plain;
    GIANT_CHECK(cell(layers, plain) == all);
    ScatterNode s = node("s", ScatterOp::sample);
    s.spacing = 1.5f;
    ScatterNode d = node("d", ScatterOp::distance_to, {"s"});
    d.to = ScatterFeature::paths;
    d.min = -100.0f;
    d.max = 0.0f;
    const std::vector<ScatterLayer> looks{graphed({s, d}, "on the road")}, blind{graphed({s}, "blind")};
    GIANT_CHECK(in(cell(looks, recipe), 28.0, 36.0) > 100);
    GIANT_CHECK(in(cell(blind, recipe), 27.01, 36.99) == 0 && in(cell(blind, recipe), 0.0, 26.0) > 100);
    // The editor sees a rule changed, and only near the road.
    Scene scene;
    scene.recipe = recipe;
    layers = {trees};
    ScatterFeatureInputs seen = scatter_feature_inputs(scene, layers);
    GIANT_CHECK(!scatter_world_changed(seen, scene, layers));
    scene.recipe.steps[0].props[0].offset = 20.0f;
    GIANT_CHECK(scatter_world_changed(seen, scene, layers));
    const std::vector<ScatterArea> where = scatter_world_changes(seen, scatter_feature_inputs(scene, layers));
    const RoadPropRule& moved = scene.recipe.steps[0].props[0];
    const double span = moved.spacing * (1.95 + 2.0 * moved.jitter) + moved.wire_spread; // (the longest wire)
    GIANT_CHECK(where.size() == 2 && where[1].to_z >= 57.0 && where[1].to_z < 100.0 + span);
    // (A look of it alone is no change; one moved by hand is.)
    seen = scatter_feature_inputs(scene, layers);
    scene.recipe.steps[0].props[0].turn = 1.0f;
    scene.recipe.steps[0].props[0].kit = "other";
    GIANT_CHECK(!scatter_world_changed(seen, scene, layers));
    scene.recipe.steps[0].prop_changes.push_back({0, 2, false, 3.0f, 0.0f, 0.0f, ""});
    GIANT_CHECK(scatter_world_changed(seen, scene, layers));
    // Another road laid over a pole: the wires to the poles either side of it go too, and trees may stand there.
    {
        const auto crossed = [&](bool wires) {
            Scene other = scene;
            other.recipe.steps[0].props[0].wires = wires;
            const ScatterFeatureInputs was = scatter_feature_inputs(other, layers);
            RecipeStep across;
            across.name = "across";
            across.kind = RecipeStepKind::path;
            across.surface = PathSurface::road;
            across.path = {{500, -20, 6}, {500, 90, 6}};
            other.recipe.steps.push_back(across);
            const std::vector<ScatterArea> areas = scatter_world_changes(was, scatter_feature_inputs(other, layers));
            GIANT_CHECK(areas.size() == 1);
            return areas[0].to_x - areas[0].from_x;
        };
        GIANT_CHECK(crossed(true) >= crossed(false) + 2.0 * 1.95 * scene.recipe.steps[0].props[0].spacing);
    }
    // A first layer keeping off beside one that looks at paths: the lines are the same, yet where they run is made again.
    std::vector<ScatterLayer> with{looks[0]};
    seen = scatter_feature_inputs(scene, with);
    with.push_back(trees);
    GIANT_CHECK(scatter_world_changed(seen, scene, with));
    GIANT_CHECK(scatter_world_changes(seen, scatter_feature_inputs(scene, with)).size() == 1);
}

GIANT_TEST("scatter: a forest over long winding roads: none nearer an edge than the margin, by the paths themselves") {
    const i32 n = 8; // cells a side
    const Terrain t = flat(0, 0, n - 1, n - 1);
    GroundRecipe recipe;
    for (int k = 0; k < 6; ++k) { // (bends sharper than the roads are wide, crossings, a width that changes)
        RecipeStep s;
        s.name = "road " + std::to_string(k);
        s.kind = RecipeStepKind::path;
        s.surface = k % 3 == 2 ? PathSurface::trail : PathSurface::road;
        for (int i = 0; i <= 40; ++i) {
            const double a = 6.0 + i * 12.5, b = 40.0 + 80.0 * k + 22.0 * std::sin(i * (0.5 + 0.2 * k));
            const float w = 4.0f + 3.0f * static_cast<float>(std::sin(i * 0.4) + 1.0);
            s.path.push_back(k % 2 == 0 ? RecipePathPoint{a, b, w} : RecipePathPoint{b, a, w});
        }
        RoadPropRule poles;
        poles.kit = "pole";
        poles.side = RoadPropSide::both;
        poles.offset = 3.0f;
        s.props = {poles};
        recipe.steps.push_back(s);
    }
    ScatterLayer trees;
    trees.name = "trees";
    trees.items.push_back({});
    trees.spacing = 2.0f;
    const std::vector<ScatterLayer> layers{trees};
    const ScatterFeatures f = features_for(layers, {}, recipe);
    const auto grow = [&](const ScatterFeatures* features, std::vector<ScatterPoint>& out) {
        const auto began = std::chrono::steady_clock::now();
        for (i32 z = 0; z < n; ++z) {
            for (i32 x = 0; x < n; ++x) scatter_cell(layers, 0, t, {x, z}, out, features);
        }
        return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - began).count();
    };
    std::vector<ScatterPoint> all, kept;
    const double bare_ms = grow(nullptr, all), clear_ms = grow(&f, kept);
    std::printf("    %zu trees, %zu off the roads; %.1f ms without them, %.1f ms with\n", all.size(), kept.size(), bare_ms, clear_ms);
    // The nearest any tree is to a road's edge, looked at sample by sample; and how many of those gone were due to.
    std::vector<std::vector<RecipePathSample>> lines;
    for (const RecipeStep& s : recipe.steps) lines.push_back(recipe_path_spline(s.path));
    const auto past_edge = [&](const ScatterPoint& p) {
        double least = 1e9; // metres past what is kept clear
        for (usize r = 0; r < lines.size(); ++r) {
            const double margin = static_cast<double>(recipe.steps[r].surface == PathSurface::road ? k_road_clear : k_trail_clear);
            for (const RecipePathSample& q : lines[r]) {
                least = std::min(least, std::hypot(p.transform.position.x - q.x, p.transform.position.z - q.z) - 0.5 * static_cast<double>(q.width) - margin);
            }
        }
        return least;
    };
    double least = 1e9, farthest_gone = 0.0;
    usize k = 0;
    for (const ScatterPoint& p : all) {
        if (k < kept.size() && kept[k] == p) {
            if (k++ % 11 == 0) least = std::min(least, past_edge(p));
        } else if ((&p - all.data()) % 7 == 0) {
            farthest_gone = std::max(farthest_gone, past_edge(p));
        }
    }
    std::printf("    nearest kept %.2f m past the margin, farthest gone %.2f m\n", least, farthest_gone);
    GIANT_CHECK(k == kept.size() && kept.size() < all.size() && kept.size() * 2 > all.size());
    GIANT_CHECK(least > -0.1);         // (the samples are about a metre apart: a circle at each)
    GIANT_CHECK(farthest_gone < 4.0); // (the poles' strip ends 4 m past the edge, the margin 0.3 or 1 m; tight bends a little less)
}

GIANT_TEST("scatter: clear of every prop and wire where they stand: round bends, sides alternating, across the road, moved or taken away by hand; what a bake froze stands") {
    const i32 n = 4; // cells a side
    const Terrain t = flat(0, 0, n - 1, n - 1);
    ScatterLayer trees;
    trees.name = "trees";
    trees.items.push_back({});
    trees.spacing = 1.5f;
    std::vector<ScatterLayer> layers{trees};
    RecipeStep road;
    road.name = "bend";
    road.kind = RecipeStepKind::path;
    road.surface = PathSurface::road;
    for (int k = 0; k <= 12; ++k) { // (round a circle of 50 m)
        const double a = k * 0.45;
        road.path.push_back({128.0 + 50.0 * std::cos(a), 128.0 + 50.0 * std::sin(a), 8.0f});
    }
    RoadPropRule poles;
    poles.kit = "pole";
    poles.spacing = 45.0f;
    poles.offset = 4.0f;
    poles.wires = true;
    poles.wire_count = 3;
    poles.wire_spread = 1.9f;
    const auto all_of = [&](const GroundRecipe& r) {
        const ScatterFeatures f = features_for(layers, {}, r);
        std::vector<ScatterPoint> out;
        for (i32 z = 0; z < n; ++z) {
            for (i32 x = 0; x < n; ++x) scatter_cell(layers, 0, t, {x, z}, out, &f);
        }
        return out;
    };
    const std::vector<ScatterPoint> bare = all_of({});
    struct Case {
        RoadPropSide side;
        float offset;
        bool by_hand;
    };
    for (const Case& c : {Case{RoadPropSide::right, 4.0f, false}, Case{RoadPropSide::left, 4.0f, false}, Case{RoadPropSide::alternate, 9.0f, false},
                          Case{RoadPropSide::right, -14.0f, false}, Case{RoadPropSide::outside, 4.0f, true}}) {
        RecipeStep step = road;
        step.props = {poles};
        step.props[0].side = c.side;
        step.props[0].offset = c.offset;
        const std::vector<RecipePathSample> line = recipe_path_spline(step.path);
        if (c.by_hand) {
            const std::vector<RoadPropPlace> was = road_prop_places(line, step.props);
            GIANT_CHECK(was.size() >= 5);
            step.prop_changes = {{0, was[1].slot, false, 12.0f, -7.0f, 0.0f, ""}, {0, was[3].slot, true, 0.0f, 0.0f, 0.0f, ""}};
        }
        GroundRecipe r;
        r.steps = {step};
        const std::vector<ScatterPoint> kept = all_of(r);
        const std::vector<RoadPropPlace> places = road_prop_places(line, step.props, step.prop_changes);
        const std::vector<RoadPropWire> wires = road_prop_wires(places, step.props);
        GIANT_CHECK(places.size() >= 4 && !wires.empty());
        // How far a spot is from the nearest prop, and from the nearest wire's own straight line.
        const auto near = [&](const ScatterPoint& p) {
            const double x = p.transform.position.x, z = p.transform.position.z;
            double prop = 1e9, wire = 1e9;
            for (const RoadPropPlace& q : places) prop = std::min(prop, std::hypot(q.x - x, q.z - z));
            for (const RoadPropWire& w : wires) {
                const RoadPropPlace &a = places[w.from], &b = places[w.to];
                const double dx = b.x - a.x, dz = b.z - a.z;
                const double at = std::clamp(((x - a.x) * dx + (z - a.z) * dz) / (dx * dx + dz * dz), 0.0, 1.0);
                wire = std::min(wire, std::hypot(x - a.x - dx * at, z - a.z - dz * at));
            }
            return std::pair{prop, wire};
        };
        for (const ScatterPoint& p : kept) {
            const auto [prop, wire] = near(p);
            GIANT_CHECK(prop > 0.999 && wire > 2.949); // (half their spread and 2 m)
        }
        // Nothing else gone but by the road itself.
        usize k = 0;
        for (const ScatterPoint& p : bare) {
            if (k < kept.size() && kept[k] == p) {
                ++k;
                continue;
            }
            const auto [prop, wire] = near(p);
            double edge = 1e9;
            for (const RecipePathSample& q : line) edge = std::min(edge, std::hypot(q.x - p.transform.position.x, q.z - p.transform.position.z) - 4.0);
            GIANT_CHECK(prop <= 1.001 || wire <= 2.951 || edge < 1.2);
        }
        GIANT_CHECK(k == kept.size());
    }
    // Baked by the road when its graph looked at paths; now it does not: the frozen stand, the rest keeps off.
    ScatterNode s = node("s", ScatterOp::sample);
    s.spacing = 3.0f;
    layers = {graphed({s}, "verge")};
    BakedStretch baked;
    baked.from = 0.0;
    baked.to = 40.0;
    baked.layers = {layers[0].name};
    BakedItem item;
    item.x = 178.0; // (on the road)
    item.z = 130.0;
    baked.items = {item};
    road.baked = std::vector<BakedStretch>{baked};
    GroundRecipe r;
    r.steps = {road};
    const std::vector<ScatterPoint> with = all_of(r);
    const auto frozen = std::count_if(with.begin(), with.end(), [](const ScatterPoint& p) { return p.transform.position.x == 178.0 && p.transform.position.z == 130.0; });
    GIANT_CHECK(frozen == 1);
    // (Asked what the graph's last node made: as placed.)
    const ScatterFeatures f = features_for(layers, {}, r);
    std::vector<ScatterPoint> placed;
    scatter_cell(layers, 0, t, {2, 2}, placed, &f);
    const usize there = static_cast<usize>(std::count_if(placed.begin(), placed.end(), [](const ScatterPoint& p) { return p.transform.position.x != 178.0; }));
    GIANT_CHECK(there > 0 && scatter_node_points(layers, 0, "s", t, {2, 2}, &f).size() == there);
}
