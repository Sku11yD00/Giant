// Scatter: placements by rule over the ground, cell by cell, the same every time.
#include "giant/world/scatter.h"

#include "giant_test.h"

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
    l.items[0].tree = ScatterTree{.trunk_radius = 0.4f, .height = 18.5f, .strength = 5000.0f};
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
