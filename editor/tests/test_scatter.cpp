// Scatter in the editor: layers placed over the ground on a worker, drawn
// with their cells, changed by undoable commands.
#include "../src/editor_commands.h"
#include "../src/foliage_mask_sync.h"
#include "../src/mesh_library.h"
#include "../src/physics_state.h"
#include "../src/road_bake.h"
#include "../src/road_wear.h"
#include "../src/scatter_placer.h"
#include "../src/scene_render.h"
#include "../src/terrain_meshes.h"
#include "../src/world_streaming.h"

#include "giant_test.h"

#include "giant/geometry/chop.h"
#include "giant/rhi/rhi.h"

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <limits>
#include <map>
#include <thread>
#include <unordered_map>
#include <utility>

using namespace giant;
using namespace giant::editor;
using ai::Json;
using world::CellCoord;
using world::Terrain;

namespace {

void flat(Terrain& t, i32 x0, i32 z0, i32 x1, i32 z1, float height = 0.0f) {
    t.set_samples(16);
    for (i32 z = z0; z <= z1; ++z) {
        for (i32 x = x0; x <= x1; ++x) t.set({x, z}, Terrain::Heights(256, height));
    }
}

world::ScatterLayer stones(float spacing = 8.0f) {
    world::ScatterLayer l;
    l.name = "stones";
    l.spacing = spacing;
    world::ScatterItem i;
    i.shape = world::Shape::sphere;
    l.items = {i};
    return l;
}

// Places what the scene needs, as a frame would after the terrain's changes.
void place(ScatterPlacer& p, world::Scene& scene) { p.finish(scene, scene.terrain.take_changes()); }

u64 points_in(const ScatterPlacer& p, CellCoord c) {
    const ScatterPlacer::Cell* cell = p.find(c);
    return cell == nullptr ? 0 : cell->points.size();
}

struct Fixture {
    ai::CommandRegistry commands;
    MeshLibrary meshes{nullptr};
    TerrainMeshes terrain{nullptr};
    ScatterPlacer scatter;
    WorldStreaming world;
    EditorState state;
    Fixture() {
        state.meshes = &meshes;
        state.terrain_meshes = &terrain;
        state.scatter = &scatter;
        state.world = &world;
        register_scene_commands(commands, state);
        register_terrain_commands(commands, state);
        register_scatter_commands(commands, state);
        register_road_commands(commands, state);
    }
    ai::CommandResult run(const char* name, const Json& args = Json::object()) {
        return commands.execute(name, args, {});
    }
};

} // namespace

GIANT_TEST("scatter placer: cells with ground are placed as the rules say, again only where things changed") {
    world::Scene scene;
    flat(scene.terrain, 0, 0, 3, 3);
    scene.scatter.push_back(stones());
    ScatterPlacer p;
    place(p, scene);
    const ScatterStats s = p.stats();
    GIANT_CHECK(s.cells == 16 && s.points == 16 * 64 && s.building == 0 && s.placed == 16);
    std::vector<world::ScatterPoint> expected;
    world::scatter_cell(scene.scatter, 0, scene.terrain, {2, 1}, expected);
    const ScatterPlacer::Cell* cell = p.find({2, 1});
    GIANT_CHECK(cell != nullptr && cell->points.size() == expected.size());
    GIANT_CHECK(cell->points[5].transform == expected[5].transform);
    GIANT_CHECK(p.take_changed().size() == 16);
    // A tile changed: it and its neighbours are placed again (the others not).
    for (float& h : *scene.terrain.modify({0, 0})) h = 2.0f;
    place(p, scene);
    GIANT_CHECK(p.stats().placed == 16 + 4);
    std::vector<CellCoord> changed = p.take_changed();
    std::sort(changed.begin(), changed.end(), [](CellCoord a, CellCoord b) { return a.z != b.z ? a.z < b.z : a.x < b.x; });
    // (Of those, only the ones whose points moved draw again: the tile raised moves cell 0,0's.)
    GIANT_CHECK(!changed.empty() && changed.size() <= 4 && changed[0] == (CellCoord{0, 0}));
    for (const CellCoord c : changed) GIANT_CHECK(c.x <= 1 && c.z <= 1);
    GIANT_CHECK(p.stats().unchanged == 4 - changed.size());
    // A tile gone: its cell's points go.
    scene.terrain.remove({3, 3});
    place(p, scene);
    GIANT_CHECK(p.find({3, 3}) == nullptr && p.stats().cells == 15);
    // The layers changed: every cell again; none left: nothing placed.
    scene.scatter[0].density = 0.5f;
    place(p, scene);
    GIANT_CHECK(p.stats().points < 15 * 64 && p.stats().points > 15 * 16);
    scene.scatter[0].visible = false;
    place(p, scene);
    GIANT_CHECK(p.stats().cells == 0 && p.stats().points == 0);
}

GIANT_TEST("scatter placer: a loading screen's extra workers place the same things") {
    world::Scene scene;
    flat(scene.terrain, 0, 0, 3, 3);
    scene.scatter.push_back(stones());
    ScatterPlacer own;
    own.finish(scene, {});
    ScatterPlacer more;
    more.more_workers = 2;
    more.finish(scene, {});
    // Half the sixteen cells went to the two more (two are its own), and each cell holds the same.
    GIANT_CHECK(own.handed_to_more_workers() == 0 && more.handed_to_more_workers() == 8);
    GIANT_CHECK(more.stats().cells == 16 && more.stats().points == own.stats().points && more.stats().building == 0);
    for (i32 z = 0; z < 4; ++z) {
        for (i32 x = 0; x < 4; ++x) {
            const ScatterPlacer::Cell* a = own.find({x, z});
            const ScatterPlacer::Cell* b = more.find({x, z});
            GIANT_CHECK(a != nullptr && b != nullptr && a->points.size() == b->points.size());
            GIANT_CHECK(a->points[7].transform == b->points[7].transform);
        }
    }
    // In play again: its own two only.
    more.more_workers = 0;
    scene.scatter[0].density = 0.5f;
    more.finish(scene, {});
    GIANT_CHECK(more.handed_to_more_workers() == 8 && more.stats().building == 0);
}

GIANT_TEST("scatter placer: a frame swaps in a budget of instances, a whole cell at a time") {
    world::Scene scene;
    flat(scene.terrain, 0, 0, 3, 0);
    scene.scatter.push_back(stones(1.0f)); // 4096 points a cell
    ScatterPlacer p;
    p.instances_per_frame = 5000;
    p.cells_in_flight = 4;
    world::TerrainChanges changes = scene.terrain.take_changes();
    p.update(scene, changes);
    usize frames = 0;
    std::vector<u32> cells_seen;
    while (p.stats().cells < 4 && frames < 20000) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1)); // the worker's time
        p.update(scene, {});
        cells_seen.push_back(p.stats().cells);
        for (const CellCoord c : p.take_changed()) GIANT_CHECK(points_in(p, c) == 4096); // whole cells only
        ++frames;
    }
    GIANT_CHECK(p.stats().cells == 4 && p.stats().points == 4 * 4096);
    // At most one cell a frame came in (5000 instances a frame is one cell of 4096).
    for (usize k = 1; k < cells_seen.size(); ++k) GIANT_CHECK(cells_seen[k] - cells_seen[k - 1] <= 1);
}

GIANT_TEST("scatter placer: a cell over its cap is thinned alike over all its layers and all its ground") {
    world::Scene scene;
    flat(scene.terrain, -1, -1, 1, 1);
    // 0.25 m apart: 65536 points in a cell, four times its cap; then a sparse layer after it.
    world::ScatterLayer grass = stones(0.25f);
    grass.name = "grass";
    world::ScatterLayer rocks = stones(4.0f); // 256 points a cell
    rocks.name = "rocks";
    scene.scatter = {grass, rocks};
    ScatterPlacer p;
    p.camera = {32.0, 0.0, 32.0};
    p.radius = 1.0; // the cell (0, 0) alone
    place(p, scene);
    const ScatterPlacer::Cell* cell = p.find({0, 0});
    GIANT_CHECK(cell != nullptr);
    GIANT_CHECK(cell->instances == ScatterPlacer::k_max_instances_per_cell && p.stats().cut_short >= 1);
    usize rocks_kept = 0, grass_kept = 0;
    usize quarter[4] = {0, 0, 0, 0}; // the grass in each quarter of the cell
    for (const world::ScatterPoint& pt : cell->points) {
        if (pt.layer == 1) {
            ++rocks_kept;
            continue;
        }
        ++grass_kept;
        const bool east = pt.transform.position.x >= 32.0, south = pt.transform.position.z >= 32.0;
        ++quarter[(east ? 1 : 0) + (south ? 2 : 0)];
    }
    // The later layer is not left out: thinned about as much as the first (a quarter kept, of 256).
    GIANT_CHECK(rocks_kept >= 32 && rocks_kept <= 128);
    // The first is thinned over the whole cell, not kept whole in its first rows: each quarter holds
    // about a quarter of it.
    for (const usize q : quarter) GIANT_CHECK(q > grass_kept / 8 && q < grass_kept / 2);
    // The same every time.
    ScatterPlacer again;
    again.camera = p.camera;
    again.radius = p.radius;
    place(again, scene);
    GIANT_CHECK(again.find({0, 0}) != nullptr && again.find({0, 0})->points.size() == cell->points.size());
    if (again.find({0, 0}) != nullptr && again.find({0, 0})->points.size() == cell->points.size()) {
        const auto& twice = again.find({0, 0})->points;
        bool same = true;
        for (usize n = 0; n < twice.size(); ++n) {
            same = same && twice[n].layer == cell->points[n].layer && twice[n].transform.position.x == cell->points[n].transform.position.x &&
                   twice[n].transform.position.z == cell->points[n].transform.position.z;
        }
        GIANT_CHECK(same);
    }
}

GIANT_TEST("scatter placer: thin_to keeps the points hashing lowest, and those it left out stay out") {
    std::vector<world::ScatterPoint> points;
    for (u32 n = 0; n < 1000; ++n) {
        world::ScatterPoint p;
        p.layer = n % 2;
        p.transform.position = {static_cast<double>(n) * 0.37, 0.0, static_cast<double>(n % 31)};
        points.push_back(p);
    }
    const std::vector<u32> weights = {1, 1};
    const std::vector<u32> first = {0, 1, 2};
    u64 below = std::numeric_limits<u64>::max();
    std::vector<world::ScatterPoint> all = points;
    GIANT_CHECK(ScatterPlacer::thin_to(points, weights, first, 2000, below) == 1000 && points.size() == 1000);
    GIANT_CHECK(below == std::numeric_limits<u64>::max()); // (under the cap: nothing left out)
    GIANT_CHECK(ScatterPlacer::thin_to(points, weights, first, 300, below) == 300 && points.size() == 300);
    for (const world::ScatterPoint& p : points) GIANT_CHECK(ScatterPlacer::spot_hash(p) < below);
    usize under = 0;
    for (const world::ScatterPoint& p : all) under += ScatterPlacer::spot_hash(p) < below ? 1u : 0u;
    GIANT_CHECK(under == 300);
    // More come (another layer's): those over `below` are left out at once, and it falls to the cap again.
    const usize kept = points.size();
    points.insert(points.end(), all.begin(), all.end());
    GIANT_CHECK(ScatterPlacer::thin_to(points, weights, first, 400, below) <= 400);
    GIANT_CHECK(points.size() <= kept + 300); // (the old 300 and the copies of them under `below`)
}

GIANT_TEST("scatter placer: near the camera only, nearest first, within a budget; a new scene drops the old at once") {
    world::Scene scene;
    flat(scene.terrain, 0, 0, 9, 0); // ten cells in a row
    scene.scatter.push_back(stones(4.0f)); // 256 points a cell
    ScatterPlacer p;
    p.camera = {32.0, 0.0, 32.0};
    p.radius = 200.0; // cells 0 to 3 (centres 32 to 224 m)
    place(p, scene);
    GIANT_CHECK(p.stats().cells == 4 && p.find({3, 0}) != nullptr && p.find({4, 0}) == nullptr);
    // The camera moves: the cells now near come, the far go.
    p.camera = {600.0, 0.0, 32.0};
    place(p, scene);
    GIANT_CHECK(p.find({0, 0}) == nullptr && p.find({9, 0}) != nullptr && p.find({6, 0}) != nullptr);
    // Nearest first: with a budget of 3 cells and room for more, the nearest fill it.
    p.max_instances = 3 * 256 + 100;
    p.radius = 10000.0;
    p.camera = {32.0, 0.0, 32.0};
    ScatterPlacer q;
    q.camera = p.camera;
    q.radius = p.radius;
    q.max_instances = p.max_instances;
    q.cells_in_flight = 1; // one at a time, in the queue's order
    q.update(scene, scene.terrain.take_changes());
    for (int frames = 0; frames < 20000 && q.stats().building > 0; ++frames) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
        q.update(scene, {});
    }
    GIANT_CHECK(q.instances() <= q.max_instances);
    GIANT_CHECK(points_in(q, {0, 0}) == 256 && points_in(q, {1, 0}) == 256 && points_in(q, {2, 0}) == 256);
    GIANT_CHECK(points_in(q, {3, 0}) == 100 && q.find({4, 0}) == nullptr && q.stats().cut_short >= 1);
    // Full, the camera moves: the cells left behind make room for the new.
    q.camera = {600.0, 0.0, 32.0};
    q.radius = 200.0; // cells 6 to 9
    q.update(scene, {});
    for (int frames = 0; frames < 20000 && q.stats().building > 0; ++frames) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
        q.update(scene, {});
    }
    GIANT_CHECK(q.find({0, 0}) == nullptr && q.instances() == q.max_instances);
    GIANT_CHECK(points_in(q, {7, 0}) == 256 && points_in(q, {8, 0}) == 256 && q.stats().building == 0);
    // Settled with cells left out: nothing is placed again and again.
    const u64 settled = q.stats().placed;
    for (int frames = 0; frames < 50; ++frames) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
        q.update(scene, {});
    }
    GIANT_CHECK(q.stats().placed == settled);
    // All at once (more in flight than one, any order): nearer cells win room from farther ones.
    ScatterPlacer n;
    n.camera = {32.0, 0.0, 32.0};
    n.radius = 10000.0;
    n.max_instances = 3 * 256 + 100;
    place(n, scene);
    GIANT_CHECK(n.instances() <= n.max_instances);
    GIANT_CHECK(points_in(n, {0, 0}) == 256 && points_in(n, {1, 0}) == 256 && points_in(n, {2, 0}) == 256);
    // A kit item counts its pieces.
    world::Kit kit;
    kit.name = "pair";
    kit.pieces.resize(2);
    scene.kits.push_back(kit);
    world::ScatterItem item;
    item.shape = world::Shape::kit;
    item.kit = "pair";
    scene.scatter[0].items = {item};
    ScatterPlacer k;
    k.camera = {32.0, 0.0, 32.0};
    k.radius = 40.0; // cell 0 only
    place(k, scene);
    GIANT_CHECK(points_in(k, {0, 0}) == 256 && k.instances() == 512);
    // The kit grows: the cell is placed again and counts the new pieces.
    scene.kits[0].pieces.resize(3);
    place(k, scene);
    GIANT_CHECK(points_in(k, {0, 0}) == 256 && k.instances() == 768);
    // Another scene (another terrain): the old placements go in the same frame.
    world::Scene other;
    flat(other.terrain, 0, 0, 0, 0);
    other.scatter = scene.scatter;
    other.kits = scene.kits;
    k.update(other, other.terrain.take_changes());
    GIANT_CHECK(k.find({0, 0}) == nullptr && k.instances() == 0);
    place(k, other);
    GIANT_CHECK(points_in(k, {0, 0}) == 256);
}

GIANT_TEST("scatter: placements draw with their cell, as their items, and follow the placer") {
    rhi::DeviceDesc desc;
    desc.backend = rhi::Backend::null;
    auto device = rhi::create_device(desc);
    auto renderer = render::Renderer::create(*device);
    if (renderer == nullptr) return;
    MeshLibrary meshes(renderer.get());
    world::Scene scene;
    flat(scene.terrain, 0, 0, 1, 0, 3.0f);
    world::ScatterLayer l = stones();
    l.items[0].material.base_color = {0.1f, 0.2f, 0.3f};
    // A kit item too: each placement draws its two pieces.
    world::Kit tree;
    tree.name = "tree";
    tree.pieces.resize(2);
    tree.pieces[0].shape = world::Shape::cube;
    tree.pieces[1].shape = world::Shape::sphere;
    tree.pieces[1].transform.position = {0.0, 3.0, 0.0};
    scene.kits.push_back(tree);
    world::ScatterItem kit;
    kit.shape = world::Shape::kit;
    kit.kit = "tree";
    l.items.push_back(kit);
    scene.scatter.push_back(l);
    ScatterPlacer p;
    place(p, scene);
    SceneFrame frame;
    scene_frame(scene, *renderer, meshes, frame, nullptr, nullptr, &p);
    usize spheres = 0, kits = 0;
    for (const CellCoord c : p.cells()) {
        for (const world::ScatterPoint& pt : p.find(c)->points) (pt.item == 0 ? spheres : kits) += 1;
    }
    usize live = 0;
    for (const render::Instance& i : frame.instances) live += i.mesh != render::k_no_mesh ? 1 : 0;
    GIANT_CHECK(spheres > 0 && kits > 0 && live == spheres + 2 * kits);
    GIANT_CHECK(frame.cells.size() == 2);
    // One material for the stones, two for the kit's pieces (both default grey: one).
    GIANT_CHECK(frame.materials.size() == 2);
    // Nothing changed: nothing rebuilt; the layer changed: the cells again.
    scene_frame(scene, *renderer, meshes, frame, nullptr, nullptr, &p);
    GIANT_CHECK(frame.cells_rebuilt == 0);
    scene.scatter[0].items.pop_back();
    place(p, scene);
    scene_frame(scene, *renderer, meshes, frame, nullptr, nullptr, &p);
    live = 0;
    for (const render::Instance& i : frame.instances) live += i.mesh != render::k_no_mesh ? 1 : 0;
    GIANT_CHECK(frame.cells_rebuilt == 2 && live == p.stats().points);
    // A kit changed: scattered cells rebuild.
    scene.scatter[0].items.push_back(kit);
    place(p, scene);
    scene_frame(scene, *renderer, meshes, frame, nullptr, nullptr, &p);
    scene.kits[0].pieces.pop_back();
    scene_frame(scene, *renderer, meshes, frame, nullptr, nullptr, &p);
    GIANT_CHECK(frame.cells_rebuilt == 2);
    // The kit grows (the placer not yet run again): the cells draw no more
    // than the placer counted.
    const u64 counted = p.instances();
    scene.kits[0].pieces.resize(40);
    scene_frame(scene, *renderer, meshes, frame, nullptr, nullptr, &p);
    live = 0;
    for (const render::Instance& i : frame.instances) live += i.mesh != render::k_no_mesh ? 1 : 0;
    GIANT_CHECK(live <= counted + 2 * 40); // a point's pieces past it, a cell
    place(p, scene); // placed again, counting 40 pieces
    GIANT_CHECK(p.instances() > counted);
    scene.kits[0].pieces.resize(1);
    // Everything gone: the cells go.
    scene.scatter.clear();
    place(p, scene);
    scene_frame(scene, *renderer, meshes, frame, nullptr, nullptr, &p);
    live = 0;
    for (const render::Instance& i : frame.instances) live += i.mesh != render::k_no_mesh ? 1 : 0;
    GIANT_CHECK(live == 0);
}

GIANT_TEST("scatter trees: an axe notches an assembly tree stage by stage, then fells it: stump, top and cut wood drawn") {
    rhi::DeviceDesc desc;
    desc.backend = rhi::Backend::null;
    auto device = rhi::create_device(desc);
    auto renderer = render::Renderer::create(*device);
    if (renderer == nullptr) return;
    MeshLibrary meshes(renderer.get());
    const MeshLibrary::Loaded wood = meshes.load("@assembly/broadleaf/5/wood");
    const MeshLibrary::Loaded leaves = meshes.load("@assembly/broadleaf/5/leaves");
    GIANT_CHECK(wood.mesh != nullptr && leaves.mesh != nullptr && wood.mesh->chop != nullptr);
    if (wood.mesh == nullptr || leaves.mesh == nullptr || wood.mesh->chop == nullptr) return;
    const MeshLibrary::Mesh::Chop& chop = *wood.mesh->chop;
    world::Scene scene;
    flat(scene.terrain, 0, 0, 1, 0, 2.0f);
    world::Kit maple;
    maple.name = "maple";
    world::KitPiece piece;
    piece.shape = world::Shape::mesh;
    piece.mesh = wood.mesh->path;
    maple.pieces.push_back(piece);
    piece.mesh = leaves.mesh->path;
    maple.pieces.push_back(piece);
    scene.kits.push_back(maple);
    world::ScatterLayer l = stones(16.0f);
    l.name = "maples";
    l.jitter = 0.0f;
    l.items[0].shape = world::Shape::kit;
    l.items[0].kit = "maple";
    l.items[0].tree = world::ScatterTree{};
    l.items[0].tree->breaks = 0.2f; // (once down, a light blow breaks it again)
    scene.scatter.push_back(l);
    ScatterPlacer p;
    place(p, scene);
    PhysicsState physics;
    const DVec3 camera{64.0, 10.0, 32.0};
    physics.feed_forest(scene, p, camera);
    physics.flush(scene);
    // The first tree of the first cell that has one.
    CellCoord cell{};
    u32 point = 0;
    world::Transform foot;
    bool found = false;
    for (const CellCoord c : p.cells()) {
        const ScatterPlacer::Cell* placed = p.find(c);
        if (found || placed == nullptr || placed->points.empty()) continue;
        cell = c;
        point = 0;
        foot = placed->points[0].transform;
        found = true;
    }
    GIANT_CHECK(found);
    if (!found) return;
    SceneFrame frame;
    const auto count = [&](const MeshLibrary::Mesh* m) {
        usize n = 0;
        for (const render::Instance& i : frame.instances) n += i.mesh == m->id ? 1 : 0;
        return n;
    };
    const auto draw = [&](std::span<const CellCoord> redraw) {
        scene_frame(scene, *renderer, meshes, frame, nullptr, nullptr, &p, nullptr, {}, nullptr, &physics.fallen_trees(),
                    redraw, nullptr, nullptr, {}, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr,
                    &physics.chopped_trees());
    };
    draw({});
    const usize trees = count(wood.mesh);
    GIANT_CHECK(trees > 2 && count(leaves.mesh) == trees && count(chop.open) == 0 && count(chop.stump) == 0);
    // (Where each standing tree's wood is in the list: felling one leaves the others there.)
    const auto standing = [&] {
        std::vector<std::pair<usize, DVec3>> at;
        for (usize k = 0; k < frame.instances.size(); ++k) {
            if (frame.instances[k].mesh != wood.mesh->id) continue;
            // (From its cell's first: a cell that outgrew its room moves whole.)
            usize first = 0;
            for (const render::CellRange& c : frame.cells) {
                if (c.first <= k && k < usize{c.first} + c.count) first = c.first;
            }
            at.emplace_back(k - first, frame.instances[k].position);
        }
        return at;
    };
    const std::vector<std::pair<usize, DVec3>> stood = standing();
    const auto live = [&] {
        usize n = 0;
        for (const render::Instance& i : frame.instances) n += i.mesh != render::k_no_mesh ? 1 : 0;
        return n;
    };
    const usize whole = live();
    // Not simulating: no blow.
    const float scale = foot.scale.x;
    const DVec3 eye = foot.position + DVec3{0.0, 1.1 * scale, 3.0};
    const Vec3 aim{0.0f, 0.0f, -1.0f};
    GIANT_CHECK(!physics.chop(eye, aim, 5.0f, 25.0f).tree);
    physics.set_simulating(true);
    // Out of reach, and at nothing.
    GIANT_CHECK(!physics.chop(eye, aim, 1.0f, 25.0f).hit);
    GIANT_CHECK(!physics.chop(eye, Vec3{0.0f, 1.0f, 0.0f}, 5.0f, 25.0f).hit);
    // The first blow: a notch, the tree drawn after the rest as its open trunk and the band.
    PhysicsState::ChopHit hit = physics.chop(eye, aim, 5.0f, 25.0f);
    GIANT_CHECK(hit.hit && hit.tree && hit.cell == cell && hit.tree_point == point && hit.chop.stage == 1 && !hit.chop.felled);
    std::vector<CellCoord> redraw = physics.take_tree_redraw();
    GIANT_CHECK(redraw.size() == 1 && redraw[0] == cell);
    draw(redraw);
    GIANT_CHECK(frame.cells_rebuilt == 1);
    GIANT_CHECK(count(wood.mesh) == trees - 1 && count(leaves.mesh) == trees && count(chop.open) == 1);
    // (Whichever way it opens: a trunk not a made-up ring's has a set of notches for each.)
    const usize stages = chop.bark.size() / chop.turns;
    const auto notched = [&](const auto& set, usize stage) {
        usize n = 0;
        for (usize turn = 0; turn < chop.turns; ++turn) n += count(set[turn * stages + stage]);
        return n;
    };
    const auto is_band = [&](render::MeshId id, usize stage) {
        for (usize turn = 0; turn < chop.turns; ++turn) {
            if (chop.bark[turn * stages + stage]->id == id) return true;
        }
        return false;
    };
    GIANT_CHECK(notched(chop.bark, 0) == 1 && notched(chop.wood, 0) == 1 && live() == whole + 2);
    // The band is turned to face the blow (it came from +Z) about the trunk's middle at the cut,
    // which stays where the whole trunk has it.
    for (const render::Instance& i : frame.instances) {
        if (!is_band(i.mesh, 0)) continue;
        const Vec3 middle = chop.center * foot.scale.x;
        const Vec3 on_band = rotate(i.rotation, middle);
        const Vec3 on_tree = rotate(foot.rotation, middle);
        GIANT_CHECK(std::fabs(i.position.x + on_band.x - foot.position.x - on_tree.x) < 1e-3);
        GIANT_CHECK(std::fabs(i.position.z + on_band.z - foot.position.z - on_tree.z) < 1e-3);
        // The wedge's mouth toward +Z: turned there, or the nearest of the trunk's own sets drawn
        // as the tree stands (within half a step of yaw).
        usize turn = 0;
        while (chop.bark[turn * stages]->id != i.mesh) ++turn;
        const float yaw = 2.0f * k_pi * static_cast<float>(turn) / static_cast<float>(chop.turns);
        GIANT_CHECK(rotate(i.rotation, Vec3{std::sin(yaw), 0.0f, std::cos(yaw)}).z > (chop.turns > 1 ? 0.9f : 0.99f));
    }
    // Deeper: made again in place (the same instances, only the band's two meshes other: those alone are told of).
    u32 blows = 1;
    u8 stage = 1;
    while (stage < 4 && blows < 100) {
        hit = physics.chop(eye, aim, 5.0f, 25.0f);
        ++blows;
        GIANT_CHECK(hit.tree && !hit.chop.felled);
        stage = hit.chop.stage;
    }
    GIANT_CHECK(stage == 4);
    redraw = physics.take_tree_redraw();
    draw(redraw);
    GIANT_CHECK(frame.cells_rebuilt == 1 && live() == whole + 2);
    usize in_place = 0;
    for (const render::CellRange& c : frame.cells) {
        if (c.prev_version != 0 && c.changed_count == 2) ++in_place;
    }
    GIANT_CHECK(in_place == 1);
    GIANT_CHECK(notched(chop.bark, 0) == 0 && notched(chop.bark, 3) == 1 && notched(chop.wood, 3) == 1 && count(chop.open) == 1);
    // Through: it falls, its stump stays where it stood with its cut face, the top lies with its own.
    while (!hit.chop.felled && blows < 100) {
        hit = physics.chop(eye, aim, 5.0f, 25.0f);
        ++blows;
    }
    GIANT_CHECK(hit.chop.felled && blows >= 10 && blows <= 30);
    physics.run_steps(240);
    redraw = physics.take_tree_redraw();
    draw(redraw);
    GIANT_CHECK(count(chop.open) == 0 && count(chop.stump) == 1 && count(chop.stump_face) == 1);
    GIANT_CHECK(count(chop.top) == 1 && count(chop.top_face) == 1 && count(wood.mesh) == trees - 1 && count(leaves.mesh) == trees);
    {
        // The tree felled left holes where it stood: every other tree is the instance it was (the
        // shadows and the voxel world compare by place in the list: none of them is redone).
        const std::vector<std::pair<usize, DVec3>> now = standing();
        usize kept = 0;
        for (const auto& [k, position] : now) {
            kept += std::find(stood.begin(), stood.end(), std::pair<usize, DVec3>{k, position}) != stood.end() ? 1u : 0u;
        }
        GIANT_CHECK(now.size() == trees - 1 && kept == now.size());
    }
    for (const render::Instance& i : frame.instances) {
        if (i.mesh == chop.stump->id) GIANT_CHECK(i.position == foot.position);
        if (i.mesh == chop.top->id) {
            // Lying: its trunk's axis near level, fallen toward the notch (+Z).
            const Vec3 axis = rotate(i.rotation, Vec3{0.0f, 1.0f, 0.0f});
            GIANT_CHECK(std::fabs(axis.y) < 0.5f && axis.z > 0.5f);
        }
    }
    // The stump takes no more blows.
    GIANT_CHECK(!physics.chop(eye, aim, 5.0f, 25.0f).tree);
    // The top, struck where it lies, is cut into logs: three blows. Its crown goes; the logs are
    // the wood's log mesh scaled to each one's size, with their cut ends.
    DVec3 above{};
    for (const render::Instance& i : frame.instances) {
        if (i.mesh != chop.top->id) continue;
        const Vec3 along = rotate(i.rotation, Vec3{0.0f, 3.0f * scale, 0.0f});
        above = i.position + DVec3{along.x, along.y + 2.0, along.z};
    }
    const Vec3 down{0.0f, -1.0f, 0.0f};
    hit = physics.chop(above, down, 5.0f, 25.0f);
    GIANT_CHECK(hit.tree && hit.chop.felled && !hit.chop.logged);
    physics.chop(above, down, 5.0f, 25.0f);
    hit = physics.chop(above, down, 5.0f, 25.0f);
    GIANT_CHECK(hit.tree && hit.chop.logged);
    redraw = physics.take_tree_redraw();
    draw(redraw);
    const usize logs = count(chop.log);
    GIANT_CHECK(logs >= 1 && logs <= 6 && count(chop.log_face) == logs && count(chop.top) == 0 && count(chop.top_face) == 0);
    GIANT_CHECK(count(chop.stump) == 1 && count(leaves.mesh) == trees - 1);
    GIANT_CHECK(physics.forest().stats().logs == logs);
    for (const render::Instance& i : frame.instances) {
        if (i.mesh != chop.log->id) continue;
        GIANT_CHECK(i.scale.y == geometry::k_log_length && i.scale.x == i.scale.z && i.scale.x >= 0.06f && i.scale.x < 0.5f);
    }
    // Rolling to rest they are drawn again in place.
    physics.run_steps(30);
    redraw = physics.take_tree_redraw();
    if (!redraw.empty()) {
        draw(redraw);
        GIANT_CHECK(frame.cells_rebuilt == 1 && count(chop.log) == logs);
        usize moved_in_place = 0;
        for (const render::CellRange& c : frame.cells) moved_in_place += c.prev_version != 0 && c.changed_count > 0 ? 1 : 0;
        GIANT_CHECK(moved_in_place == 1);
    }
    // Stopping: every tree whole again.
    physics.set_simulating(false);
    redraw = physics.take_tree_redraw();
    draw(redraw);
    GIANT_CHECK(count(wood.mesh) == trees && count(chop.stump) == 0 && count(chop.top) == 0 && live() == whole);
    GIANT_CHECK(count(chop.log) == 0 && physics.forest().stats().logs == 0);
    // Struck far harder than it takes: snapped, both its ends splintered, no flat cut on either,
    // and told as wood torn.
    physics.set_simulating(true);
    physics.clear_breaks();
    const DVec3 blow = foot.position + DVec3{0.0, 2.0 * scale, 1.0};
    GIANT_CHECK(physics.impact(blow, 1.5f, 1e7f).felled == 1);
    draw(physics.take_tree_redraw());
    GIANT_CHECK(physics.forest().stats().snapped == 1);
    GIANT_CHECK(count(chop.stump) == 1 && count(chop.top) == 1 && count(wood.mesh) == trees - 1 && count(leaves.mesh) == trees);
    GIANT_CHECK(count(chop.stump_splinters) == 1 && count(chop.top_splinters) == 1 && count(chop.stump_face) == 0 && count(chop.top_face) == 0);
    const std::vector<sim::BreakEvent>& told = physics.breaks_told().events();
    GIANT_CHECK(std::any_of(told.begin(), told.end(), [](const sim::BreakEvent& e) {
        return e.kind == sim::BreakKind::torn && e.surface == world::Surface::wood && e.area > 0.0f;
    }));
    // Struck again where it lies, its trunk breaks where its mesh says: the crown with its leaves,
    // and the lower trunk, splintered at both ends; no part of it missing, none drawn twice.
    physics.run_steps(240);
    if (physics.forest().stats().broken == 0) { // (it did not as it landed)
        GIANT_CHECK(physics.impact(foot.position, 30.0f, 1.0f).felled == 0 && physics.forest().stats().broken == 0); // (where: not known)
        physics.break_height = [&](std::string_view path) { return path == wood.mesh->path ? std::optional<float>(chop.break_at) : std::optional<float>(0.0f); };
        physics.impact(foot.position, 30.0f, 7000.0f); // (under what fells another)
    }
    draw(physics.take_tree_redraw());
    GIANT_CHECK(physics.forest().stats().broken == 1 && physics.forest().stats().fallen == 1);
    GIANT_CHECK(count(chop.top) == 0 && count(chop.crown) == 1 && count(chop.crown_splinters) == 1 && count(leaves.mesh) == trees);
    GIANT_CHECK(count(chop.butt) == 1 && count(chop.butt_splinters) == 1 && count(chop.top_splinters) == 1 && count(chop.stump) == 1);
    // Wood that breaks no more (its file read again): all that fell of it, over its stump, once.
    {
        MeshLibrary::Mesh::Chop& now = const_cast<MeshLibrary::Mesh::Chop&>(chop);
        const MeshLibrary::Mesh* const crown = std::exchange(now.crown, nullptr);
        SceneFrame fresh;
        std::swap(frame, fresh);
        draw({});
        GIANT_CHECK(count(chop.top) == 1 && count(chop.top_splinters) == 1 && count(chop.butt) == 0 && count(chop.stump) == 1 && count(wood.mesh) == trees - 1);
        now.crown = crown;
        std::swap(frame, fresh);
    }
    // Rolling apart they are drawn again in place.
    physics.run_steps(5);
    draw(physics.take_tree_redraw());
    GIANT_CHECK(count(chop.crown) == 1 && count(chop.butt) == 1);
    physics.set_simulating(false);
    draw(physics.take_tree_redraw());
    GIANT_CHECK(count(wood.mesh) == trees && count(chop.stump_splinters) == 0 && live() == whole);
    // Torn up whole, then broken: its stump goes with the lower trunk.
    physics.set_simulating(true);
    GIANT_CHECK(physics.impact(blow, 1.5f, 30000.0f * scale * scale).felled == 1 && physics.forest().stats().snapped == 0);
    physics.run_steps(240);
    if (physics.forest().stats().broken == 0) physics.impact(foot.position, 30.0f, 7000.0f);
    draw(physics.take_tree_redraw());
    GIANT_CHECK(physics.forest().stats().broken == 1);
    GIANT_CHECK(count(chop.crown) == 1 && count(chop.butt) == 1 && count(chop.stump) == 1 && count(chop.stump_splinters) == 0 &&
                count(chop.top_splinters) == 0 && count(chop.top_face) == 0 && count(wood.mesh) == trees - 1 && count(leaves.mesh) == trees);
    physics.set_simulating(false);
    draw(physics.take_tree_redraw());
    GIANT_CHECK(live() == whole);
    // Wood whose file turns out to have no trunk to cut: down whole, no stump nobody sees.
    const world::ScatterItem& item = scene.scatter[0].items[0];
    GIANT_CHECK(physics.can_be_drawn_cut(item, &scene));
    physics.has_cut_meshes = [](std::string_view) { return std::optional<bool>(false); };
    GIANT_CHECK(!physics.can_be_drawn_cut(item, &scene));
    physics.has_cut_meshes = [](std::string_view) { return std::optional<bool>(); }; // (not read yet: by its name)
    GIANT_CHECK(physics.can_be_drawn_cut(item, &scene));
}

GIANT_TEST("scatter trees: trunks stand near the camera, an impact fells one, drawn where it lies; stopping stands it up") {
    rhi::DeviceDesc desc;
    desc.backend = rhi::Backend::null;
    auto device = rhi::create_device(desc);
    auto renderer = render::Renderer::create(*device);
    if (renderer == nullptr) return;
    MeshLibrary meshes(renderer.get());
    world::Scene scene;
    flat(scene.terrain, 0, 0, 1, 0, 2.0f);
    world::ScatterLayer l = stones(16.0f);
    l.name = "trees";
    l.jitter = 0.0f;
    l.items[0].tree = world::ScatterTree{};
    world::ScatterItem rock; // not a tree: never a trunk
    rock.weight = 1.0f;
    l.items.push_back(rock);
    scene.scatter.push_back(l);
    ScatterPlacer p;
    place(p, scene);
    PhysicsState physics;
    const DVec3 camera{64.0, 10.0, 32.0};
    physics.feed_forest(scene, p, camera);
    physics.flush(scene);
    usize trees = 0;
    CellCoord cell{};
    u32 point = 0;
    world::Transform foot;
    for (const CellCoord c : p.cells()) {
        const ScatterPlacer::Cell* placed = p.find(c);
        GIANT_CHECK(physics.forest().serial(c) == placed->serial);
        for (u32 k = 0; k < placed->points.size(); ++k) {
            if (placed->points[k].item != 0) continue;
            const DVec3 at = placed->points[k].transform.position;
            // The westmost (and then northmost): it falls east onto the ground.
            if (trees++ == 0 || at.x < foot.position.x || (at.x == foot.position.x && at.z < foot.position.z)) {
                cell = c;
                point = k;
                foot = placed->points[k].transform;
            }
        }
    }
    GIANT_CHECK(trees > 4);
    GIANT_CHECK(physics.forest().stats().trunks == trees && physics.forest().stats().waiting == 0);
    // A ray at a trunk names its tree.
    GIANT_CHECK(physics.forest().tree_of(physics.forest().body_of(cell, point)).has_value());
    // Fed again unchanged: nothing made again.
    const sim::BodyId body = physics.forest().body_of(cell, point);
    physics.feed_forest(scene, p, camera);
    GIANT_CHECK(physics.forest().body_of(cell, point) == body);
    SceneFrame frame;
    scene_frame(scene, *renderer, meshes, frame, nullptr, nullptr, &p);
    const auto drawn_at = [&](const DVec3& at) {
        for (const render::Instance& i : frame.instances) {
            if (i.mesh != render::k_no_mesh && i.position == at) return true;
        }
        return false;
    };
    GIANT_CHECK(drawn_at(foot.position));
    physics.set_simulating(true);
    const DVec3 blow = foot.position + DVec3{-1.0, 1.0, 0.0};
    const PhysicsState::Impact hit = physics.impact(blow, 1.5f, 1e5f);
    GIANT_CHECK(hit.felled == 1 && hit.loosened == 0);
    // Falling: the first frame draws it fallen (the cell rebuilt), the next
    // ones only move it (its instance made again in place, the renderer
    // told only it changed).
    physics.run_steps(10);
    std::vector<CellCoord> moving = physics.take_tree_redraw();
    scene_frame(scene, *renderer, meshes, frame, nullptr, nullptr, &p, nullptr, {}, nullptr, &physics.fallen_trees(),
                moving);
    GIANT_CHECK(frame.cells_rebuilt == 1);
    physics.run_steps(10);
    moving = physics.take_tree_redraw();
    GIANT_CHECK(moving.size() == 1 && moving[0] == cell);
    scene_frame(scene, *renderer, meshes, frame, nullptr, nullptr, &p, nullptr, {}, nullptr, &physics.fallen_trees(),
                moving);
    GIANT_CHECK(frame.cells_rebuilt == 1);
    usize in_place = 0;
    for (const render::CellRange& c : frame.cells) {
        if (c.prev_version != 0 && c.changed_count == 1) ++in_place;
    }
    GIANT_CHECK(in_place == 1);
    GIANT_CHECK(drawn_at(physics.fallen_trees().at(cell).trees[0].at.position));
    physics.run_steps(220);
    const auto f = physics.fallen_trees().find(cell);
    GIANT_CHECK(f != physics.fallen_trees().end() && f->second.trees.size() == 1);
    if (f == physics.fallen_trees().end() || f->second.trees.empty()) return;
    const world::Transform lying = f->second.trees[0].at;
    GIANT_CHECK(f->second.trees[0].point == point && rotate(lying.rotation, Vec3{0.0f, 1.0f, 0.0f}).x > 0.8f);
    std::vector<CellCoord> redraw = physics.take_tree_redraw();
    GIANT_CHECK(redraw.size() == 1 && redraw[0] == cell);
    scene_frame(scene, *renderer, meshes, frame, nullptr, nullptr, &p, nullptr, {}, nullptr, &physics.fallen_trees(),
                redraw);
    GIANT_CHECK(frame.cells_rebuilt == 1 && drawn_at(lying.position) && !drawn_at(foot.position));
    // Stopping: standing again, drawn where it stood, its trunk back. Past
    // the frame's share of whole-cell rebuilds, a cell waits for the next.
    physics.set_simulating(false);
    GIANT_CHECK(physics.fallen_trees().empty());
    redraw = physics.take_tree_redraw();
    frame.fallen_rebuilds_per_frame = 0;
    scene_frame(scene, *renderer, meshes, frame, nullptr, nullptr, &p, nullptr, {}, nullptr, &physics.fallen_trees(),
                redraw);
    GIANT_CHECK(frame.cells_rebuilt == 0 && drawn_at(lying.position));
    frame.fallen_rebuilds_per_frame = 8;
    scene_frame(scene, *renderer, meshes, frame, nullptr, nullptr, &p, nullptr, {}, nullptr, &physics.fallen_trees());
    GIANT_CHECK(frame.cells_rebuilt == 1 && drawn_at(foot.position));
    physics.flush(scene);
    GIANT_CHECK(physics.forest().stats().trunks == trees && physics.forest().stats().fallen == 0);
    // The layer's trees gone: placed again with none, no trunks.
    scene.scatter[0].items[0].tree.reset();
    place(p, scene);
    physics.feed_forest(scene, p, camera);
    physics.flush(scene);
    GIANT_CHECK(physics.forest().stats().trunks == 0);
    // A new scene: the forest starts afresh.
    scene.scatter[0].items[0].tree = world::ScatterTree{};
    place(p, scene);
    physics.feed_forest(scene, p, camera);
    physics.flush(scene);
    GIANT_CHECK(physics.forest().stats().trunks == trees);
    physics.set_simulating(true);
    GIANT_CHECK(physics.impact(blow, 1.5f, 1e5f).felled == 1);
    world::Scene other;
    ScatterPlacer none; // the new scene's: nothing placed yet
    physics.feed_forest(other, none, camera);
    GIANT_CHECK(physics.forest().cells().empty() && physics.forest().stats().trunks == 0);
    GIANT_CHECK(physics.fallen_trees().empty() && physics.forest().bodies() == 0);
    GIANT_CHECK(physics.world().size() == 0); // cleared whole: the old scene's ground and trunks gone
    physics.set_simulating(false);
}

GIANT_TEST("scatter trees: a wood going down over many frames is drawn going down in every cell, each in its turn") {
    rhi::DeviceDesc desc;
    desc.backend = rhi::Backend::null;
    auto device = rhi::create_device(desc);
    auto renderer = render::Renderer::create(*device);
    if (renderer == nullptr) return;
    MeshLibrary meshes(renderer.get());
    world::Scene scene;
    flat(scene.terrain, 0, 0, 3, 2, 2.0f); // twelve cells
    world::ScatterLayer l = stones(4.0f);
    l.items[0].tree = world::ScatterTree{};
    scene.scatter.push_back(l);
    ScatterPlacer p;
    place(p, scene);
    SceneFrame frame;
    frame.fallen_rebuilds_per_frame = 3;
    scene_frame(scene, *renderer, meshes, frame, nullptr, nullptr, &p);
    // One more tree of every cell down each frame, drawn at a height of its own.
    const std::vector<CellCoord> cells = p.cells();
    GIANT_CHECK(cells.size() == 12);
    sim::FallenTrees fallen;
    constexpr double k_lies = 500.0;
    int most_behind = 0;
    for (int k = 0; k < 30; ++k) {
        for (const CellCoord c : cells) {
            const ScatterPlacer::Cell* placed = p.find(c);
            GIANT_CHECK(placed->points.size() > 30);
            sim::FallenCell& f = fallen[c];
            f.serial = placed->serial;
            sim::FallenTree& t = f.trees.emplace_back();
            t.point = static_cast<u32>(k);
            t.at = placed->points[static_cast<usize>(k)].transform;
            t.at.position.y = k_lies;
        }
        scene_frame(scene, *renderer, meshes, frame, nullptr, nullptr, &p, nullptr, {}, nullptr, &fallen, cells);
        GIANT_CHECK(frame.cells_rebuilt <= 3);
        std::unordered_map<CellCoord, int, world::CellCoordHash> drawn;
        for (const render::Instance& i : frame.instances) {
            if (i.mesh != render::k_no_mesh && i.position.y == k_lies) ++drawn[world::cell_of(i.position)];
        }
        for (const CellCoord c : cells) most_behind = std::max(most_behind, k + 1 - drawn[c]);
    }
    GIANT_CHECK(most_behind <= 5); // twelve cells, three a frame: none more than about four frames late
}

GIANT_TEST("scatter trees: the commands report them, cells come a share a frame, a kit tree falls whole") {
    rhi::DeviceDesc desc;
    desc.backend = rhi::Backend::null;
    auto device = rhi::create_device(desc);
    auto renderer = render::Renderer::create(*device);
    if (renderer == nullptr) return;
    MeshLibrary meshes(renderer.get());
    PhysicsState physics;
    EditorState state;
    state.meshes = &meshes;
    state.physics = &physics;
    ai::CommandRegistry commands;
    register_scene_commands(commands, state);
    register_physics_commands(commands, state);
    const auto run = [&](const char* name, const Json& args = Json::object()) { return commands.execute(name, args, {}); };
    world::Scene& scene = state.scene;
    flat(scene.terrain, 0, 0, 3, 0, 0.0f);
    world::Kit pine;
    pine.name = "pine";
    pine.pieces.resize(2);
    pine.pieces[0].shape = world::Shape::cube;
    pine.pieces[0].transform.position = {0.0, 1.0, 0.0};
    pine.pieces[0].transform.scale = {0.4f, 2.0f, 0.4f};
    pine.pieces[1].shape = world::Shape::sphere;
    pine.pieces[1].transform.position = {0.0, 6.0, 0.0};
    scene.kits.push_back(pine);
    world::ScatterLayer l = stones(16.0f);
    l.name = "pines";
    l.jitter = 0.0f;
    l.items[0].shape = world::Shape::kit;
    l.items[0].kit = "pine";
    l.items[0].tree = world::ScatterTree{};
    scene.scatter.push_back(l);
    ScatterPlacer p;
    place(p, scene);
    GIANT_CHECK(p.cells().size() == 4);
    // One cell a feed (the budget, one cell at least), nearest first.
    physics.points_per_feed = 1;
    const DVec3 camera{100.0, 10.0, 32.0};
    physics.feed_forest(scene, p, camera);
    GIANT_CHECK(physics.forest().cells().size() == 1 && physics.forest().serial({1, 0}) == p.find({1, 0})->serial);
    physics.feed_forest(scene, p, camera);
    GIANT_CHECK(physics.forest().cells().size() == 2 && physics.forest().serial({2, 0}) != 0); // 60 m against 68
    for (int i = 0; i < 4; ++i) physics.feed_forest(scene, p, camera);
    GIANT_CHECK(physics.forest().cells().size() == 4);
    u64 trees = 0;
    world::Transform foot;
    CellCoord cell{};
    for (const CellCoord c : p.cells()) {
        const ScatterPlacer::Cell* placed = p.find(c);
        for (const world::ScatterPoint& pt : placed->points) {
            const DVec3 at = pt.transform.position;
            if (trees++ == 0 || at.x < foot.position.x || (at.x == foot.position.x && at.z < foot.position.z)) {
                foot = pt.transform;
                cell = c;
            }
        }
    }
    ai::CommandResult r = run("get_physics");
    GIANT_CHECK(r.ok && r.value["trees"]["trunks"] == 0 && r.value["trees"]["fallen"] == 0);
    // A raycast finishes the trunks first, and names the tree it hits.
    r = run("raycast", {{"origin", {foot.position.x - 5.0, 3.0, foot.position.z}}, {"direction", {1, 0, 0}}});
    GIANT_CHECK(r.ok && r.value["hit"] == true && r.value["entity"] == 0 && r.value.contains("tree"));
    GIANT_CHECK(r.value["tree"]["cell"][0] == cell.x && r.value["tree"]["fallen"] == false);
    GIANT_CHECK(std::fabs(r.value["point"][0].get<double>() - (foot.position.x - 0.25)) < 0.01);
    r = run("get_physics");
    GIANT_CHECK(r.value["trees"]["trunks"] == trees && r.value["trees"]["waiting"] == 0);
    // Felled by impact; at rest within a few seconds, fixed where it lies.
    GIANT_CHECK(run("simulate", {{"on", true}}).ok);
    r = run("impact", {{"point", {foot.position.x - 1.0, 1.0, foot.position.z}}, {"radius", 1.5}, {"impulse", 1e5}});
    GIANT_CHECK(r.ok && r.value["felled"] == 1 && r.value["loosened"] == 0 && r.value["trees"]["falling"] == 1);
    r = run("step_physics", {{"seconds", 6}});
    GIANT_CHECK(r.ok && r.value["trees"]["fallen"] == 1 && r.value["trees"]["falling"] == 0);
    const auto f = physics.fallen_trees().find(cell);
    GIANT_CHECK(f != physics.fallen_trees().end() && f->second.trees.size() == 1);
    if (f == physics.fallen_trees().end() || f->second.trees.empty()) return;
    const world::Transform lying = f->second.trees[0].at;
    // Drawn whole where it lies: the kit's pieces placed from its foot.
    SceneFrame frame;
    std::vector<CellCoord> redraw = physics.take_tree_redraw();
    scene_frame(scene, *renderer, meshes, frame, nullptr, nullptr, &p, nullptr, {}, nullptr, &physics.fallen_trees(),
                redraw);
    const auto drawn_at = [&](const DVec3& at) {
        for (const render::Instance& i : frame.instances) {
            if (i.mesh != render::k_no_mesh && length(i.position - at) < 1e-6) return true;
        }
        return false;
    };
    const DVec3 top = place(lying, pine.pieces[1].transform).position;
    GIANT_CHECK(std::fabs(top.y - lying.position.y) < 1.5 && drawn_at(top));
    GIANT_CHECK(!drawn_at(place(foot, pine.pieces[1].transform).position));
    // The cell placed again (another serial): its old fallen list is not
    // drawn on the new placement; fed, the tree stands where it stood, so it
    // stays fallen (the new placement's), drawn where it lies again.
    scene.scatter[0].items[0].material.roughness = 0.75f;
    place(p, scene);
    scene_frame(scene, *renderer, meshes, frame, nullptr, nullptr, &p, nullptr, {}, nullptr, &physics.fallen_trees());
    GIANT_CHECK(physics.fallen_trees().at(cell).serial != p.find(cell)->serial);
    GIANT_CHECK(drawn_at(place(foot, pine.pieces[1].transform).position) && !drawn_at(top));
    physics.points_per_feed = 1u << 15;
    physics.feed_forest(scene, p, camera);
    GIANT_CHECK(physics.fallen_trees().at(cell).serial == p.find(cell)->serial);
    scene_frame(scene, *renderer, meshes, frame, nullptr, nullptr, &p, nullptr, {}, nullptr, &physics.fallen_trees(),
                physics.take_tree_redraw());
    GIANT_CHECK(drawn_at(top) && !drawn_at(place(foot, pine.pieces[1].transform).position));
}

GIANT_TEST("scatter trees: a blow far from the camera lays its trees down, with dust; stopping clears it") {
    PhysicsState physics;
    EditorState state;
    state.physics = &physics;
    ai::CommandRegistry commands;
    register_scene_commands(commands, state);
    register_physics_commands(commands, state);
    const auto run = [&](const char* name, const Json& args = Json::object()) { return commands.execute(name, args, {}); };
    world::Scene& scene = state.scene;
    flat(scene.terrain, 0, 0, 3, 0, 0.0f);
    world::ScatterLayer l = stones(16.0f);
    l.name = "pines";
    l.jitter = 0.0f;
    l.items[0].shape = world::Shape::cube;
    l.items[0].tree = world::ScatterTree{};
    scene.scatter.push_back(l);
    ScatterPlacer p;
    place(p, scene);
    // The camera 3 km off: no cell's trees are in reach, none given.
    physics.feed_forest(scene, p, {3000.0, 10.0, 32.0});
    GIANT_CHECK(physics.forest().cells().empty());
    GIANT_CHECK(run("simulate", {{"on", true}}).ok);
    ai::CommandResult r = run("impact", {{"point", {96.0, 1.0, 32.0}}, {"radius", 30.0}, {"impulse", 1e6}});
    GIANT_CHECK(r.ok && r.value["felled"].get<u64>() > 4);
    GIANT_CHECK(r.value["trees"]["laid"] == r.value["felled"] && r.value["trees"]["trunks"] == 0);
    GIANT_CHECK(r.value["dust"]["puffs"].get<u64>() > 0);
    // Laid with their tops on the ground (flat here), about their feet.
    usize lying = 0;
    for (const auto& [c, f] : physics.fallen_trees()) {
        for (const sim::FallenTree& t : f.trees) {
            const Vec3 up = rotate(t.at.rotation, Vec3{0.0f, 1.0f, 0.0f});
            GIANT_CHECK(std::fabs(up.y) < 0.2f);
            ++lying;
        }
    }
    GIANT_CHECK(lying == r.value["felled"].get<usize>());
    // Dust drifts and rises while simulating; the cells stay while their trees lie.
    const double y = physics.dust().puffs().front().position.y;
    r = run("step_physics", {{"seconds", 1}});
    GIANT_CHECK(r.ok && physics.dust().puffs().front().position.y > y);
    physics.feed_forest(scene, p, {3000.0, 10.0, 32.0});
    physics.update(scene, {}, 0.0);
    GIANT_CHECK(!physics.forest().cells().empty());
    GIANT_CHECK(run("simulate", {{"on", false}}).ok);
    r = run("get_physics");
    GIANT_CHECK(r.value["dust"]["puffs"] == 0 && r.value["trees"]["fallen"] == 0 && r.value["trees"]["laid"] == 0);
}

GIANT_TEST("dent_ground: a crater while simulating, the bodies follow, saving sees the ground as it was, stopping puts it back") {
    PhysicsState physics;
    EditorState state;
    state.physics = &physics;
    ai::CommandRegistry commands;
    register_scene_commands(commands, state);
    register_physics_commands(commands, state);
    const auto run = [&](const char* name, const Json& args = Json::object()) { return commands.execute(name, args, {}); };
    world::Scene& scene = state.scene;
    flat(scene.terrain, 0, 0, 1, 0, 2.0f);
    const u64 version = scene.terrain.version({0, 0});
    GIANT_CHECK(!run("dent_ground", {{"point", {32.0, 0.0, 32.0}}, {"radius", 6.0}, {"depth", 3.0}}).ok); // not simulating
    GIANT_CHECK(run("simulate", {{"on", true}}).ok);
    ai::CommandResult r = run("dent_ground", {{"point", {32.0, 0.0, 32.0}}, {"radius", 6.0}, {"depth", 3.0}});
    GIANT_CHECK(r.ok && r.value["tiles"] == 1 && r.value["ground"]["dents"] == 1 && r.value["dust"]["puffs"] == 1);
    GIANT_CHECK(r.value["dust"]["events_dropped"] == 0);
    GIANT_CHECK(std::fabs(scene.terrain.height_at(32.0, 32.0).value() + 1.0) < 1e-4);
    // The ground's body follows: a ray down finds the crater's floor.
    r = run("raycast", {{"origin", {32.0, 20.0, 32.0}}, {"direction", {0, -1, 0}}});
    GIANT_CHECK(r.ok && r.value["hit"] == true && std::fabs(r.value["point"][1].get<double>() + 1.0) < 0.05);
    // A footprint, stretched.
    r = run("dent_ground", {{"point", {80.0, 0.0, 20.0}}, {"radius", 2.0}, {"depth", 0.5}, {"stretch", 3.0}, {"yaw", 90}});
    GIANT_CHECK(r.ok && r.value["tiles"] == 1 && r.value["ground"]["dents"] == 2);
    GIANT_CHECK(scene.terrain.height_at(80.0, 24.0).value() < 2.0 && scene.terrain.height_at(84.0, 20.0).value() == 2.0);
    // Saving: the ground as it was; then dented again.
    const std::filesystem::path path = std::filesystem::temp_directory_path() / "giant_dent_test.scene.json";
    GIANT_CHECK(run("save_scene", {{"path", path.string()}}).ok);
    std::ifstream file(path, std::ios::binary);
    const std::string text((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
    file.close();
    world::Scene saved;
    GIANT_CHECK(!world::load_scene(text, saved).has_value());
    GIANT_CHECK(saved.terrain.height_at(32.0, 32.0).value() == 2.0);
    GIANT_CHECK(scene.terrain.height_at(32.0, 32.0).value() < 0.0);
    std::filesystem::remove(path);
    // Stopping: back exactly, the same version (nothing reads as edited).
    GIANT_CHECK(run("simulate", {{"on", false}}).ok);
    physics.update(scene, {}, 0.0);
    GIANT_CHECK(scene.terrain.height_at(32.0, 32.0).value() == 2.0 && scene.terrain.version({0, 0}) == version);
    r = run("get_physics");
    GIANT_CHECK(r.value["ground"]["dents"] == 0 && r.value["ground"]["tiles"] == 0);
}

GIANT_TEST("dent_ground: terrain edits, their undo and a new scene's undo never keep a dent for good") {
    PhysicsState physics;
    EditorState state;
    state.physics = &physics;
    ai::CommandRegistry commands;
    register_scene_commands(commands, state);
    register_terrain_commands(commands, state);
    register_physics_commands(commands, state);
    const auto run = [&](const char* name, const Json& args = Json::object()) { return commands.execute(name, args, {}); };
    world::Scene& scene = state.scene;
    flat(scene.terrain, 0, 0, 1, 0, 2.0f);
    const auto at = [&](double x, double z) { return state.scene.terrain.height_at(x, z).value(); };
    // A sculpt on a dented tile is made to the ground as authored; it takes the dent off that tile.
    GIANT_CHECK(run("simulate", {{"on", true}}).ok);
    GIANT_CHECK(run("dent_ground", {{"point", {32.0, 0.0, 32.0}}, {"radius", 6.0}, {"depth", 3.0}}).ok);
    GIANT_CHECK(at(32.0, 32.0) < 0.0);
    GIANT_CHECK(run("sculpt_terrain", {{"op", "raise"}, {"points", {{4.0, 4.0}}}, {"radius", 3.0}, {"strength", 1.0}}).ok);
    GIANT_CHECK(at(32.0, 32.0) == 2.0 && at(4.0, 4.0) > 2.0);
    // Stopped, then undone: the sculpt goes, and no crater comes back.
    GIANT_CHECK(run("simulate", {{"on", false}}).ok);
    GIANT_CHECK(run("undo").ok);
    GIANT_CHECK(at(32.0, 32.0) == 2.0 && at(4.0, 4.0) == 2.0);
    // A dent, and a sculpt elsewhere (another tile): the dent stays, and stopping takes it away.
    GIANT_CHECK(run("simulate", {{"on", true}}).ok);
    GIANT_CHECK(run("dent_ground", {{"point", {32.0, 0.0, 32.0}}, {"radius", 6.0}, {"depth", 3.0}}).ok);
    GIANT_CHECK(run("sculpt_terrain", {{"op", "raise"}, {"points", {{100.0, 32.0}}}, {"radius", 3.0}, {"strength", 1.0}}).ok);
    GIANT_CHECK(at(32.0, 32.0) < 0.0 && at(100.0, 32.0) > 2.0);
    GIANT_CHECK(run("simulate", {{"on", false}}).ok);
    GIANT_CHECK(at(32.0, 32.0) == 2.0 && at(100.0, 32.0) > 2.0); // at once, in the same batch
    GIANT_CHECK(run("undo").ok && at(100.0, 32.0) == 2.0 && at(32.0, 32.0) == 2.0);
    // A new scene while dented, then undone: the scene comes back as authored.
    GIANT_CHECK(run("simulate", {{"on", true}}).ok);
    GIANT_CHECK(run("dent_ground", {{"point", {32.0, 0.0, 32.0}}, {"radius", 6.0}, {"depth", 3.0}}).ok);
    GIANT_CHECK(run("new_scene").ok);
    physics.update(state.scene, {}, 0.0);
    GIANT_CHECK(run("undo").ok);
    physics.update(state.scene, {}, 0.0);
    GIANT_CHECK(at(32.0, 32.0) == 2.0);
    // Too long a footprint is refused.
    GIANT_CHECK(run("simulate", {{"on", true}}).ok);
    GIANT_CHECK(!run("dent_ground", {{"point", {32.0, 0.0, 32.0}}, {"radius", 100.0}, {"depth", 1.0}, {"stretch", 3.0}}).ok);
}

GIANT_TEST("scatter commands: what is strewn takes a glow's fields and gives them back") {
    Fixture f;
    const Json item = {{"shape", "sphere"}, {"emissive", {4.0, 2.0, 1.0}}, {"glow_light", false}, {"glow_motion", "pulse"},
                       {"glow_dip", 0.5}, {"glow_speed", 2.0}, {"glow_at_night", true}};
    GIANT_CHECK(f.run("add_scatter_layer", {{"name", "lights"}, {"items", Json::array({item})}}).ok);
    const world::Material& m = f.state.scene.scatter.back().items[0].material;
    GIANT_CHECK(!m.glow_light && m.glow_motion == world::GlowMotion::pulse && m.glow_dip == 0.5f && m.glow_speed == 2.0f && m.glow_at_night);
}

GIANT_TEST("scatter commands: one item's grime changes alone, places nothing anew elsewhere, undoes as one step") {
    Fixture f;
    GIANT_CHECK(f.run("create_terrain", {{"from", {0, 0}}, {"to", {127, 63}}, {"samples", 16}, {"height", 1}}).ok);
    Json items = Json::array();
    for (usize k = 0; k < world::k_max_scatter_items; ++k) {
        items.push_back({{"shape", k % 2 == 0 ? "cube" : "sphere"}, {"surface", "stone"}, {"roughness", 0.7}, {"weight", 1 + k}});
    }
    GIANT_CHECK(f.run("add_scatter_layer", {{"name", "rocks"}, {"items", items}, {"spacing", 4}}).ok);
    f.scatter.finish(f.state.scene, f.state.scene.terrain.take_changes());
    const u64 points = f.run("get_scatter").value["points"].get<u64>();
    GIANT_CHECK(points > 100);
    const std::vector<world::ScatterItem> before = f.state.scene.scatter[0].items;
    // Refused, changing nothing.
    GIANT_CHECK(!f.run("set_scatter_item_grime", {{"layer", "nope"}, {"item", 0}, {"grime", {{"noise", 0.5}}}}).ok);
    GIANT_CHECK(!f.run("set_scatter_item_grime", {{"layer", "rocks"}, {"item", world::k_max_scatter_items}, {"grime", {{"noise", 0.5}}}}).ok);
    GIANT_CHECK(!f.run("set_scatter_item_grime", {{"layer", "rocks"}, {"item", 0}, {"grime", {{"noise", 5}}}}).ok);
    GIANT_CHECK(!f.run("set_scatter_item_grime", {{"layer", "rocks"}, {"item", 0}, {"grime", {{"nose", 0.5}}}}).ok);
    GIANT_CHECK(f.state.scene.scatter[0].items == before);
    std::map<std::pair<i32, i32>, u64> serials;
    for (const CellCoord c : f.scatter.cells()) serials[{c.x, c.z}] = f.scatter.find(c)->serial;
    const u64 placed = f.scatter.stats().placed;
    // A long drag, the placer running along: the item's other settings and every other item stay.
    ai::CommandResult r;
    for (int i = 1; i <= 300; ++i) {
        r = f.commands.execute("set_scatter_item_grime",
                               {{"layer", "rocks"}, {"item", 3}, {"grime", {{"noise", static_cast<float>(i) / 400.0f}}}}, {77, true});
        GIANT_CHECK(r.ok);
        if (i % 10 == 0) f.scatter.update(f.state.scene, f.state.scene.terrain.take_changes());
    }
    GIANT_CHECK(r.value["grime"]["noise"].get<float>() == 0.75f && r.value["grime"]["ground"].is_null() &&
                r.value["grime_drawn"]["ground"].get<float>() > 0.0f);
    std::vector<world::ScatterItem> expected = before;
    expected[3].material.grime.noise = 0.75f;
    GIANT_CHECK(f.state.scene.scatter[0].items == expected);
    f.scatter.finish(f.state.scene, f.state.scene.terrain.take_changes());
    GIANT_CHECK(f.run("get_scatter").value["points"] == points); // (the same things in the same places)
    // Nothing placed again: the cells took the grime where they stand, and are drawn anew.
    const auto all_have = [&](std::optional<float> noise) {
        for (const CellCoord c : f.scatter.cells()) {
            const ScatterPlacer::Cell* cell = f.scatter.find(c);
            if ((*cell->layers)[0].items[3].material.grime.noise != noise || cell->serial != serials[{c.x, c.z}]) return false;
        }
        return f.scatter.cells().size() == serials.size() && f.scatter.stats().placed == placed;
    };
    GIANT_CHECK(all_have(0.75f) && f.scatter.stats().repainted >= serials.size());
    f.scatter.take_changed();
    f.scatter.update(f.state.scene, {});
    GIANT_CHECK(f.scatter.take_changed().empty()); // (once)
    GIANT_CHECK(f.run("undo").ok && f.state.scene.scatter.size() == 1 && f.state.scene.scatter[0].items == before); // (one step)
    f.scatter.update(f.state.scene, {});
    GIANT_CHECK(all_have(std::nullopt) && f.scatter.take_changed().size() == serials.size());
    GIANT_CHECK(f.run("redo").ok && f.state.scene.scatter[0].items == expected);
    GIANT_CHECK(f.run("set_scatter_item_grime", {{"layer", "rocks"}, {"item", 3}, {"grime", {{"noise", nullptr}}}}).ok);
    GIANT_CHECK(f.state.scene.scatter[0].items == before);
    // Nothing changed: nothing to undo (the undo takes back the null above).
    GIANT_CHECK(f.run("set_scatter_item_grime", {{"layer", "rocks"}, {"item", 5}, {"grime", {{"noise", nullptr}}}}).ok);
    GIANT_CHECK(f.run("undo").ok && f.state.scene.scatter[0].items == expected);
}

GIANT_TEST("scatter placer: grime changed while cells are being placed, brushed and thinned ends the same everywhere") {
    Fixture f;
    GIANT_CHECK(f.run("create_terrain", {{"from", {0, 0}}, {"to", {639, 639}}, {"samples", 16}, {"height", 1}}).ok);
    GIANT_CHECK(f.run("add_scatter_layer", {{"name", "rocks"}, {"items", {{{"shape", "cube"}, {"surface", "stone"}}}}, {"spacing", 4}}).ok);
    GIANT_CHECK(f.run("add_scatter_layer", {{"name", "posts"}, {"items", {{{"shape", "sphere"}, {"surface", "wood"}}}}, {"spacing", 16}}).ok);
    f.scatter.camera = {320, 0, 320};
    usize most = 0;
    double slowest = 0.0;
    for (int i = 0; i < 400; ++i) {
        const float v = static_cast<float>(i % 100) / 100.0f;
        GIANT_CHECK(f.run("set_scatter_item_grime", {{"layer", i % 3 == 0 ? "posts" : "rocks"}, {"item", 0}, {"grime", {{"noise", v}}}}).ok);
        if (i % 7 == 0) {
            GIANT_CHECK(f.run("brush_scatter", {{"layer", "rocks"}, {"mode", i % 14 == 0 ? "erase" : "restore"},
                                                {"points", {{i, 300}}}, {"radius", 20}}).ok);
        }
        if (i % 50 == 25) GIANT_CHECK(f.run("set_scatter_layer", {{"name", "posts"}, {"density", i % 100 == 25 ? 0.5 : 1.0}}).ok);
        const auto from = std::chrono::steady_clock::now();
        f.scatter.update(f.state.scene, i == 0 ? f.state.scene.terrain.take_changes() : world::TerrainChanges{});
        slowest = std::max(slowest, std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - from).count());
        most = std::max(most, f.scatter.take_changed().size());
    }
    f.scatter.finish(f.state.scene, {});
    std::printf("grime stress: slowest frame %.2f ms, at most %zu cells drawn anew in one\n", slowest, most);
    ScatterPlacer clean;
    clean.camera = f.scatter.camera;
    f.state.scene.terrain.take_changes();
    world::TerrainChanges whole;
    whole.all = true;
    clean.finish(f.state.scene, whole);
    GIANT_CHECK(clean.cells().size() == 100 && f.scatter.cells().size() == 100);
    for (const CellCoord c : clean.cells()) {
        const ScatterPlacer::Cell *a = clean.find(c), *b = f.scatter.find(c);
        GIANT_CHECK(b != nullptr && a->points == b->points);
        if (b == nullptr) continue;
        for (usize k = 0; k < 2; ++k) GIANT_CHECK((*a->layers)[k].items == (*b->layers)[k].items);
    }
}

GIANT_TEST("scatter items: one is changed, added and taken out by itself, the graph's picks following (set_scatter_item)") {
    Fixture f;
    GIANT_CHECK(f.run("create_kit", {{"name", "oak"}, {"pieces", {{{"shape", "cube"}}}}}).ok);
    GIANT_CHECK(f.run("add_scatter_layer", {{"name", "mix"},
                                            {"items", {{{"shape", "cube"}, {"sway", 1}}, {{"shape", "sphere"}, {"weight", 3}}, {{"kit", "oak"}}}}})
                    .ok);
    const auto items = [&]() -> const std::vector<world::ScatterItem>& { return f.state.scene.scatter[0].items; };
    const auto set = [&](Json fields) {
        fields["layer"] = "mix";
        return f.run("set_scatter_item", fields).ok;
    };
    // Only what is given; the others and its own other fields stay.
    const std::vector<world::ScatterItem> was = items();
    GIANT_CHECK(set({{"index", 0}, {"flutter", 2}, {"tree", {{"height", 12}}}}));
    GIANT_CHECK(items()[0].material.sway == 1.0f && items()[0].material.flutter == 2.0f && items()[0].tree->height == 12.0f);
    GIANT_CHECK(set({{"index", 0}, {"tree", {{"trunk_radius", 0.5}}}}) && items()[0].tree->height == 12.0f && items()[0].tree->trunk_radius == 0.5f);
    GIANT_CHECK(items()[0].tree->snap == world::k_default_tree_snap);
    GIANT_CHECK(set({{"index", 0}, {"tree", {{"snap", 4}}}}) && items()[0].tree->snap == 4.0f && items()[0].tree->height == 12.0f);
    GIANT_CHECK(!set({{"index", 0}, {"tree", {{"snap", -1}}}}));
    GIANT_CHECK(items()[1] == was[1] && items()[2] == was[2]);
    GIANT_CHECK(set({{"index", 0}, {"tree", nullptr}}) && !items()[0].tree);
    GIANT_CHECK(f.run("undo").ok && items()[0].tree);
    // A kit in a shape's place and back; both at once refused.
    GIANT_CHECK(set({{"index", 1}, {"kit", "oak"}}) && items()[1].shape == world::Shape::kit && items()[1].weight == 3.0f);
    GIANT_CHECK(!set({{"index", 1}, {"kit", "oak"}, {"mesh", "a.glb"}}));
    GIANT_CHECK(f.run("undo").ok && items()[1] == was[1]);
    // Refused, changing nothing.
    const std::vector<world::ScatterItem> before = items();
    GIANT_CHECK(!set({{"index", 3}, {"weight", 1}}) && !set({{"remove", true}}) && !set({{"index", 0}, {"kit", "none"}}));
    GIANT_CHECK(!set({{"index", 0}, {"tree", {{"height", 0.2}, {"trunk_radius", 1}}}}) && !set({{"index", 0}, {"mesh", "none.glb"}}));
    GIANT_CHECK(!f.run("set_scatter_item", {{"layer", "none"}, {"index", 0}}).ok && items() == before);
    // Its graph picks items by number: they follow one taken out, and the only one a node places stays.
    GIANT_CHECK(f.run("set_scatter_layer",
                      {{"name", "mix"},
                       {"graph", {{"nodes", {{{"id", "s"}, {"op", "sample"}},
                                             {{"id", "a"}, {"op", "items"}, {"inputs", {"s"}}, {"items", {0, 2}}},
                                             {{"id", "b"}, {"op", "items"}, {"inputs", {"a"}}, {"items", {2}}}}}}}})
                    .ok);
    GIANT_CHECK(!set({{"index", 2}, {"remove", true}}) && items().size() == 3);
    GIANT_CHECK(set({{"index", 0}, {"remove", true}}) && items().size() == 2);
    const std::vector<world::ScatterNode>& nodes = f.state.scene.scatter[0].graph->nodes;
    GIANT_CHECK(nodes[1].items == std::vector<u32>{1} && nodes[2].items == std::vector<u32>{1});
    GIANT_CHECK(f.run("undo").ok && items().size() == 3 && f.state.scene.scatter[0].graph->nodes[1].items == (std::vector<u32>{0, 2}));
    // Added with no index, up to the most a layer holds; the last one left cannot go.
    GIANT_CHECK(set({{"shape", "sphere"}}) && items().size() == 4);
    while (items().size() < world::k_max_scatter_items && set({{"shape", "cube"}})) {}
    GIANT_CHECK(items().size() == world::k_max_scatter_items && !set({{"shape", "cube"}}));
    GIANT_CHECK(f.run("set_scatter_layer", {{"name", "mix"}, {"graph", nullptr}}).ok);
    while (items().size() > 1 && set({{"index", 0}, {"remove", true}})) {}
    GIANT_CHECK(items().size() == 1 && !set({{"index", 0}, {"remove", true}}));
}

GIANT_TEST("scatter commands: add, change, list and remove layers, all undoable") {
    Fixture f;
    GIANT_CHECK(f.run("create_terrain", {{"from", {0, 0}}, {"to", {127, 63}}, {"samples", 16}, {"height", 1}}).ok);
    ai::CommandResult r = f.run("add_scatter_layer", {{"name", "rocks"},
                                                     {"items", {{{"shape", "sphere"}, {"scale", {0.5, 2}}},
                                                                {{"shape", "cube"}, {"weight", 2}, {"align", 1}}}},
                                                     {"spacing", 4},
                                                     {"slope_max", 30},
                                                     {"area", {{"from", {100, 50}}, {"to", {0, 0}}}}});
    GIANT_CHECK(r.ok && r.value["area"]["from"][0] == 0.0 && r.value["area"]["to"][0] == 100.0);
    GIANT_CHECK(f.state.scene.scatter.size() == 1 && f.state.scene.scatter[0].items[1].weight == 2.0f);
    f.scatter.finish(f.state.scene, f.state.scene.terrain.take_changes());
    r = f.run("get_scatter");
    GIANT_CHECK(r.ok && r.value["layers"].size() == 1 && r.value["building"] == 0 && r.value["cells"] == 2);
    const u64 points = r.value["points"].get<u64>();
    GIANT_CHECK(points > 200 && r.value["layers"][0]["points"] == points);
    // Change: only what is given.
    r = f.run("set_scatter_layer", {{"name", "rocks"}, {"density", 0.5}, {"area", nullptr}, {"new_name", "stones"}});
    GIANT_CHECK(r.ok && r.value["name"] == "stones" && r.value["area"].is_null() && r.value["spacing"] == 4.0);
    GIANT_CHECK(f.state.scene.scatter[0].items.size() == 2 && !f.state.scene.scatter[0].area);
    GIANT_CHECK(f.run("undo").ok && f.state.scene.scatter[0].name == "rocks" && f.state.scene.scatter[0].area);
    GIANT_CHECK(f.run("redo").ok && f.state.scene.scatter[0].name == "stones");
    // An item's skin: kept, listed, and checked like an entity's.
    r = f.run("add_scatter_layer",
              {{"name", "hands"}, {"items", {{{"shape", "sphere"}, {"skin", {{"scatter", 0.02}, {"transmission", 0.5}}}}}}});
    GIANT_CHECK(r.ok && r.value["items"][0]["skin"]["scatter"].get<float>() == 0.02f &&
                r.value["items"][0]["skin"]["transmission"].get<float>() == 0.5f);
    GIANT_CHECK(f.state.scene.scatter.size() == 2 && f.state.scene.scatter[1].items[0].material.skin &&
                f.state.scene.scatter[1].items[0].material.skin->scatter == 0.02f);
    GIANT_CHECK(!r.value["items"][0].contains("tree") || r.value["items"][0]["tree"].is_null());
    GIANT_CHECK(!f.run("add_scatter_layer",
                       {{"name", "bad"}, {"items", {{{"shape", "sphere"}, {"skin", {{"scatter", 0.5}}}}}}})
                     .ok);
    GIANT_CHECK(f.run("remove_scatter_layer", {{"name", "hands"}}).ok && f.state.scene.scatter.size() == 1);
    r = f.run("add_scatter_layer",
              {{"name", "eyes"}, {"items", {{{"shape", "sphere"}, {"eye", {{"iris_radius", 0.2}}}, {"skin", {{"scatter", 0.02}}}}}}});
    GIANT_CHECK(r.ok && r.value["items"][0]["eye"]["iris_radius"].get<float>() == 0.2f &&
                !r.value["items"][0].contains("skin")); // (given both: the eye)
    GIANT_CHECK(f.state.scene.scatter.size() == 2 && f.state.scene.scatter[1].items[0].material.eye &&
                !f.state.scene.scatter[1].items[0].material.skin);
    GIANT_CHECK(f.run("remove_scatter_layer", {{"name", "eyes"}}).ok && f.state.scene.scatter.size() == 1);
    // Errors change nothing.
    GIANT_CHECK(!f.run("add_scatter_layer", {{"name", "stones"}, {"items", {{{"shape", "cube"}}}}}).ok);
    GIANT_CHECK(!f.run("add_scatter_layer", {{"name", "trees"}, {"items", {{{"kit", "oak"}}}}}).ok);
    GIANT_CHECK(!f.run("add_scatter_layer", {{"name", "x"}, {"items", {{{"shape", "decal"}}}}}).ok);
    GIANT_CHECK(!f.run("add_scatter_layer", {{"name", "x"}, {"items", Json::array()}}).ok);
    GIANT_CHECK(!f.run("set_scatter_layer", {{"name", "stones"}, {"slope_min", 60}, {"slope_max", 10}}).ok);
    GIANT_CHECK(!f.run("set_scatter_layer", {{"name", "stones"}, {"area", "everywhere"}}).ok);
    GIANT_CHECK(!f.run("set_scatter_layer", {{"name", "nope"}, {"density", 1}}).ok);
    GIANT_CHECK(!f.run("add_scatter_layer", {{"name", "x"}, {"items", {{{"mesh", "no/such/file.glb"}}}}}).ok);
    GIANT_CHECK(f.state.scene.scatter.size() == 1 && f.state.scene.scatter[0].density == 0.5f);
    // A tree item: its trunk given, shown, checked.
    r = f.run("add_scatter_layer", {{"name", "pines"}, {"items", {{{"shape", "cube"}, {"tree", {{"height", 12}}}}}}, {"spacing", 16}});
    GIANT_CHECK(r.ok && r.value["items"][0]["tree"]["height"] == 12.0 && r.value["items"][0]["tree"]["trunk_radius"] == 0.25);
    GIANT_CHECK(f.state.scene.scatter.back().items[0].tree.has_value());
    GIANT_CHECK(!f.run("set_scatter_layer", {{"name", "pines"}, {"items", {{{"tree", {{"height", 0.2}, {"trunk_radius", 1}}}}}}}).ok);
    r = f.run("set_scatter_layer", {{"name", "pines"}, {"items", {{{"shape", "cube"}, {"tree", nullptr}}}}});
    GIANT_CHECK(r.ok && r.value["items"][0]["tree"].is_null() && !f.state.scene.scatter.back().items[0].tree);
    GIANT_CHECK(f.run("undo").ok && f.state.scene.scatter.back().items[0].tree.has_value());
    GIANT_CHECK(f.run("undo").ok && f.state.scene.scatter.size() == 1);
    // A kit item.
    GIANT_CHECK(f.run("create_kit", {{"name", "oak"}, {"pieces", {{{"shape", "cube"}}}}}).ok);
    GIANT_CHECK(f.run("add_scatter_layer", {{"name", "trees"}, {"items", {{{"kit", "oak"}}}}, {"spacing", 16}}).ok);
    GIANT_CHECK(f.state.scene.scatter[1].items[0].shape == world::Shape::kit);
    GIANT_CHECK(!f.run("delete_kit", {{"name", "oak"}}).ok); // the layer places it
    GIANT_CHECK(f.state.scene.find_kit("oak") != nullptr);
    // A shape that disagrees with its kit or mesh, and clumps too small.
    GIANT_CHECK(!f.run("add_scatter_layer", {{"name", "x"}, {"items", {{{"kit", "oak"}, {"shape", "cube"}}}}}).ok);
    GIANT_CHECK(!f.run("set_scatter_layer", {{"name", "trees"}, {"clump_size", 1e-30}, {"clumping", 1}}).ok);
    GIANT_CHECK(!f.run("set_scatter_layer", {{"name", "trees"}, {"clump_size", 0.5}}).ok);
    GIANT_CHECK(f.run("set_scatter_layer", {{"name", "trees"}, {"clump_size", 1}}).ok);
    GIANT_CHECK(f.run("undo").ok);
    // Saved with the scene.
    world::Scene loaded;
    GIANT_CHECK(!world::load_scene(world::save_scene(f.state.scene), loaded).has_value());
    GIANT_CHECK(loaded.scatter == f.state.scene.scatter);
    // Removed, and back.
    GIANT_CHECK(f.run("remove_scatter_layer", {{"name", "stones"}}).ok && f.state.scene.scatter.size() == 1);
    GIANT_CHECK(!f.run("remove_scatter_layer", {{"name", "stones"}}).ok);
    GIANT_CHECK(f.run("undo").ok && f.state.scene.scatter.size() == 2 && f.state.scene.scatter[0].name == "stones");
}

GIANT_TEST("keep_damage: the damage of a kit a mod brought is not kept") {
    PhysicsState physics;
    EditorState state;
    state.physics = &physics;
    ai::CommandRegistry commands;
    register_scene_commands(commands, state);
    register_physics_commands(commands, state);
    const auto run = [&](const char* name, const Json& args = Json::object()) { return commands.execute(name, args, {}); };
    world::Scene& scene = state.scene;
    flat(scene.terrain, 0, 0, 1, 0, 0.0f);
    world::Kit tower;
    tower.name = "tower";
    tower.breakable = true;
    for (int i = 0; i < 3; ++i) {
        world::KitPiece p;
        p.transform.position = {0.0, 0.5 + i, 0.0};
        tower.pieces.push_back(p);
    }
    scene.kits.push_back(tower);
    world::Entity e;
    e.shape = world::Shape::kit;
    e.kit = "tower";
    e.transform.position = {32.0, 0.0, 32.0};
    const world::EntityId t = scene.add(e);
    physics.update(scene, scene.take_changes(), 1.0 / 60.0);
    GIANT_CHECK(run("simulate", {{"on", true}}).ok);
    const ai::CommandResult r = run("impact", {{"point", {32.6, 1.5, 32.0}}, {"radius", 0.3}, {"impulse", 6000.0}});
    GIANT_CHECK(r.ok && r.value["loosened"] == 2);
    // The tower is a mod's: a record of its pieces is not the world's to hold.
    const std::vector<world::Kit> mods = {tower};
    PhysicsState::KeptDamage kept = physics.keep_damage(scene, mods);
    GIANT_CHECK(kept.kits_not_kept == 1 && kept.kits == 0 && kept.after.empty() && scene.kept_kit(t) == nullptr);
    // The world's own: kept, as ever (the command says how many were not).
    const ai::CommandResult own = run("keep_damage");
    GIANT_CHECK(own.ok && own.value["kits"] == 1 && own.value["mods_kits_not_kept"] == 0 && scene.kept_kit(t) != nullptr);
}

GIANT_TEST("keep_damage: what simulating broke stays through stopping, undo takes it back, clear_damage stands it up") {
    PhysicsState physics;
    EditorState state;
    state.physics = &physics;
    ai::CommandRegistry commands;
    register_scene_commands(commands, state);
    register_physics_commands(commands, state);
    const auto run = [&](const char* name, const Json& args = Json::object()) { return commands.execute(name, args, {}); };
    world::Scene& scene = state.scene;
    flat(scene.terrain, 0, 0, 3, 0, 0.0f);
    world::ScatterLayer l = stones(16.0f);
    l.name = "pines";
    l.jitter = 0.0f;
    l.items[0].shape = world::Shape::cube;
    l.items[0].tree = world::ScatterTree{};
    l.area = world::ScatterArea{128.0, 0.0, 256.0, 64.0}; // cells 2 and 3
    scene.scatter.push_back(l);
    world::Kit tower;
    tower.name = "tower";
    tower.breakable = true;
    for (int i = 0; i < 3; ++i) {
        world::KitPiece p;
        p.transform.position = {0.0, 0.5 + i, 0.0};
        tower.pieces.push_back(p);
    }
    scene.kits.push_back(tower);
    world::Entity e;
    e.shape = world::Shape::kit;
    e.kit = "tower";
    e.transform.position = {32.0, 0.0, 32.0};
    const world::EntityId t = scene.add(e);
    ScatterPlacer p;
    place(p, scene);
    const DVec3 camera{3000.0, 10.0, 32.0}; // far off: rubble and laid trees, no bodies
    const auto frame = [&] {
        physics.feed_forest(scene, p, camera);
        physics.update(scene, scene.take_changes(), 1.0 / 60.0);
    };
    frame();
    GIANT_CHECK(run("simulate", {{"on", true}}).ok);
    ai::CommandResult r = run("impact", {{"point", {32.6, 1.5, 32.0}}, {"radius", 0.3}, {"impulse", 6000.0}});
    GIANT_CHECK(r.ok && r.value["loosened"] == 2 && r.value["rubble"] == 2);
    r = run("impact", {{"point", {160.0, 1.0, 32.0}}, {"radius", 20.0}, {"impulse", 1e6}});
    const u64 felled = r.value["felled"].get<u64>();
    GIANT_CHECK(r.ok && felled > 2);
    GIANT_CHECK(run("dent_ground", {{"point", {100.0, 0.0, 32.0}}, {"radius", 6.0}, {"depth", 3.0}}).ok);
    const u64 dented = scene.terrain.version({1, 0});
    // Kept.
    r = run("keep_damage");
    GIANT_CHECK(r.ok && r.value["kits"] == 1 && r.value["pieces"] == 2 && r.value["trees"] == felled && r.value["tiles"] == 1);
    GIANT_CHECK(r.value["kept"]["kits"] == 1 && r.value["ground"]["dents"] == 0);
    GIANT_CHECK(scene.damage_in({0, 0}) != nullptr && scene.kept_kit(t) != nullptr);
    frame();
    r = run("get_physics");
    GIANT_CHECK(r.value["kept"]["pieces_down"] == 2 && r.value["kept"]["trees_down"] == felled && r.value["rubble"] == 0);
    // Stopped: it all stays (the pieces down, the trees down, the crater).
    GIANT_CHECK(run("simulate", {{"on", false}}).ok);
    frame();
    r = run("get_physics");
    GIANT_CHECK(r.value["broken_kits"] == 1 && r.value["kept"]["pieces_down"] == 2);
    GIANT_CHECK(r.value["trees"]["fallen"] == felled && r.value["kept"]["trees_down"] == felled);
    GIANT_CHECK(scene.terrain.height_at(100.0, 32.0).value() < -2.0 && scene.terrain.version({1, 0}) == dented);
    GIANT_CHECK(physics.piece_poses().count(t) == 1);
    // A scene file keeps it.
    world::Scene loaded;
    GIANT_CHECK(!world::load_scene(world::save_scene(scene), loaded).has_value() && loaded.damage() == scene.damage());
    // Opened again (a fresh editor), far from the camera: the kept trees
    // are given to the forest once placed, and lie; the building is broken.
    {
        PhysicsState fresh;
        ScatterPlacer p2;
        place(p2, loaded);
        for (int i = 0; i < 3; ++i) {
            fresh.feed_forest(loaded, p2, camera);
            fresh.update(loaded, loaded.take_changes(), 1.0 / 60.0);
        }
        fresh.flush(loaded);
        GIANT_CHECK(fresh.forest().stats().kept == felled && fresh.bodies().stats().kept_pieces == 2);
    }
    // The same as the game's damage (a game save's) over an unbroken world: shown alike; cleared, whole.
    {
        world::Scene game = loaded;
        for (const auto& [c, d] : loaded.damage()) {
            game.set_game_damage(c, d);
            game.set_damage(c, {});
        }
        GIANT_CHECK(game.damage().empty() && !game.game_damage().empty());
        PhysicsState fresh;
        ScatterPlacer p2;
        place(p2, game);
        const auto frames = [&] {
            for (int i = 0; i < 3; ++i) {
                fresh.feed_forest(game, p2, camera);
                fresh.update(game, game.take_changes(), 1.0 / 60.0);
            }
            fresh.flush(game);
        };
        frames();
        GIANT_CHECK(fresh.forest().stats().kept == felled && fresh.bodies().stats().kept_pieces == 2);
        game.clear_game_damage();
        frames();
        GIANT_CHECK(fresh.forest().stats().kept == 0 && fresh.bodies().stats().kept_pieces == 0);
        GIANT_CHECK(fresh.forest().fallen_in({2, 0}) + fresh.forest().fallen_in({3, 0}) == 0);
    }
    // Keeping again with nothing new changes nothing.
    r = run("keep_damage");
    GIANT_CHECK(r.ok && r.value["cells"] == 0 && r.value["tiles"] == 0);
    // Undone: whole, standing, the ground as it was; redone: kept again.
    GIANT_CHECK(run("undo").ok); // (the second keep recorded nothing)
    frame();
    r = run("get_physics");
    GIANT_CHECK(r.value["kept"]["cells"] == 0 && r.value["broken_kits"] == 0 && r.value["trees"]["fallen"] == 0);
    GIANT_CHECK(scene.terrain.height_at(100.0, 32.0).value() == 0.0);
    GIANT_CHECK(run("redo").ok);
    frame();
    r = run("get_physics");
    GIANT_CHECK(r.value["kept"]["pieces_down"] == 2 && r.value["trees"]["fallen"] == felled);
    GIANT_CHECK(scene.terrain.version({1, 0}) == dented);
    // Moved, the building stands whole; keeping drops its record.
    scene.modify(t)->transform.position.x = 34.0;
    frame();
    GIANT_CHECK(run("get_physics").value["broken_kits"] == 0);
    r = run("keep_damage");
    GIANT_CHECK(r.ok && r.value["kits"] == 0 && scene.kept_kit(t) == nullptr);
    scene.modify(t)->transform.position.x = 32.0;
    // Cleared: the trees stand; undone, down again.
    r = run("clear_damage");
    GIANT_CHECK(r.ok && r.value["cells"].get<u64>() >= 1 && r.value["kept"]["cells"] == 0);
    frame();
    GIANT_CHECK(run("get_physics").value["trees"]["fallen"] == 0);
    GIANT_CHECK(run("undo").ok);
    frame();
    GIANT_CHECK(run("get_physics").value["trees"]["fallen"] == felled);
    // A game's damage shown: counted apart; keeping or clearing refused.
    GIANT_CHECK(!scene.damage().empty());
    const world::CellCoord held = scene.damage().begin()->first;
    const world::CellDamage game = scene.damage().begin()->second;
    scene.set_game_damage(held, game);
    frame();
    r = run("get_physics");
    GIANT_CHECK(r.value["kept"]["game"]["cells"] == 1 && r.value["kept"]["game"]["trees"] == game.trees.size());
    GIANT_CHECK(!run("keep_damage").ok && !run("clear_damage").ok && scene.damage_in(held) != nullptr);
    scene.clear_game_damage();
    GIANT_CHECK(run("get_physics").value["kept"]["game"]["cells"] == 0);
}

GIANT_TEST("scatter commands: outlines and avoid rules, placed in the placer, renamed with their layer") {
    Fixture f;
    GIANT_CHECK(f.run("create_terrain", {{"from", {0, 0}}, {"to", {127, 63}}, {"samples", 16}, {"height", 1}}).ok);
    ai::CommandResult r = f.run("add_scatter_layer", {{"name", "trees"}, {"items", {{{"shape", "cube"}}}}, {"spacing", 8}});
    GIANT_CHECK(r.ok && r.value["outline"].empty() && r.value["avoid"].empty());
    r = f.run("add_scatter_layer", {{"name", "bushes"},
                                    {"items", {{{"shape", "sphere"}}}},
                                    {"spacing", 1.5},
                                    {"outline", {{0, 0}, {128, 0}, {0, 64}}},
                                    {"avoid", {{{"layer", "trees"}, {"distance", 2.5}}}}});
    GIANT_CHECK(r.ok && r.value["outline"].size() == 3 && r.value["avoid"][0]["layer"] == "trees" &&
                r.value["avoid"][0]["distance"] == 2.5);
    f.scatter.finish(f.state.scene, f.state.scene.terrain.take_changes());
    // What the placer drew keeps the rules: bushes inside the outline and 2.5 m from every tree.
    std::vector<DVec3> trees, bushes;
    for (const CellCoord c : f.scatter.cells()) {
        const ScatterPlacer::Cell* cell = f.scatter.find(c);
        for (const world::ScatterPoint& p : cell->points) (p.layer == 0 ? trees : bushes).push_back(p.transform.position);
    }
    GIANT_CHECK(!trees.empty() && !bushes.empty());
    for (const DVec3& b : bushes) {
        GIANT_CHECK(b.x / 128.0 + b.z / 64.0 <= 1.0 + 1e-9);
        for (const DVec3& t : trees) GIANT_CHECK(std::hypot(b.x - t.x, b.z - t.z) >= 2.5);
    }
    // A rule naming no layer, a later layer, or itself; a layer avoided by another is not removed.
    GIANT_CHECK(!f.run("set_scatter_layer", {{"name", "bushes"}, {"avoid", {{{"layer", "rocks"}, {"distance", 1}}}}}).ok);
    GIANT_CHECK(!f.run("set_scatter_layer", {{"name", "bushes"}, {"avoid", {{{"layer", "bushes"}, {"distance", 1}}}}}).ok);
    GIANT_CHECK(!f.run("set_scatter_layer", {{"name", "trees"}, {"avoid", {{{"layer", "bushes"}, {"distance", 1}}}}}).ok);
    GIANT_CHECK(!f.run("set_scatter_layer", {{"name", "bushes"}, {"outline", {{0, 0}, {1, 1}}}}).ok);
    GIANT_CHECK(!f.run("remove_scatter_layer", {{"name", "trees"}}).ok);
    GIANT_CHECK(f.state.scene.scatter.size() == 2 && f.state.scene.scatter[1].avoid.size() == 1);
    // A layer that avoids others cannot be avoided.
    GIANT_CHECK(!f.run("add_scatter_layer", {{"name", "grass"},
                                             {"items", {{{"shape", "plane"}}}},
                                             {"avoid", {{{"layer", "bushes"}, {"distance", 1}}}}})
                     .ok);
    // Renamed: the rule follows, and undo takes both back.
    GIANT_CHECK(f.run("set_scatter_layer", {{"name", "trees"}, {"new_name", "oaks"}}).ok);
    GIANT_CHECK(f.state.scene.scatter[1].avoid[0].layer == "oaks");
    GIANT_CHECK(f.run("undo").ok && f.state.scene.scatter[0].name == "trees" && f.state.scene.scatter[1].avoid[0].layer == "trees");
    // The rules cleared: the layer can go.
    GIANT_CHECK(f.run("set_scatter_layer", {{"name", "bushes"}, {"avoid", Json::array()}, {"outline", Json::array()}}).ok);
    GIANT_CHECK(f.state.scene.scatter[1].avoid.empty() && f.state.scene.scatter[1].outline.empty());
    GIANT_CHECK(f.run("remove_scatter_layer", {{"name", "trees"}}).ok);
}

GIANT_TEST("scatter graph commands: a graph layer placed on workers, inspected, renamed with, undone") {
    Fixture f;
    GIANT_CHECK(f.run("create_terrain", {{"from", {0, 0}}, {"to", {127, 63}}, {"samples", 16}, {"height", 1}}).ok);
    GIANT_CHECK(f.run("add_scatter_layer", {{"name", "trees"}, {"items", {{{"shape", "cube"}}}}, {"spacing", 10}}).ok);
    const Json graph = {{"nodes",
                         {{{"id", "s"}, {"op", "sample"}, {"spacing", 2}},
                          {{"id", "clear"}, {"op", "avoid_layer"}, {"inputs", {"s"}}, {"layer", "trees"}, {"distance", 3}},
                          {{"id", "lean"}, {"op", "transform"}, {"inputs", {"clear"}}, {"scale", {0.5, 1.5}}, {"align", 1}},
                          {{"id", "pick"}, {"op", "items"}, {"inputs", {"lean"}}, {"items", {1}}}}}};
    ai::CommandResult r = f.run("add_scatter_layer",
                                {{"name", "rocks"}, {"items", {{{"shape", "sphere"}}, {{"shape", "cube"}}}}, {"graph", graph}});
    GIANT_CHECK(r.ok && r.value["graph"]["nodes"].size() == 4 && r.value["graph"]["nodes"][1]["layer"] == "trees");
    f.scatter.finish(f.state.scene, f.state.scene.terrain.take_changes());
    r = f.run("get_scatter");
    GIANT_CHECK(r.ok && r.value["building"] == 0 && r.value["layers"][1]["points"].get<u64>() > 500);
    // Every rock is item 1, clear of the trees.
    for (const CellCoord c : f.scatter.cells()) {
        for (const world::ScatterPoint& p : f.scatter.find(c)->points) GIANT_CHECK(p.layer == 0 || p.item == 1);
    }
    r = f.run("inspect_scatter_graph", {{"layer", "rocks"}, {"point", {10, 10}}});
    GIANT_CHECK(r.ok && r.value["nodes"].size() == 4 && r.value["nodes"][0]["points"].get<u64>() > 900);
    GIANT_CHECK(r.value["placed"].get<u64>() > 0 && r.value["placed"].get<u64>() < 1024);
    GIANT_CHECK(!f.run("inspect_scatter_graph", {{"layer", "trees"}, {"point", {10, 10}}}).ok); // no graph
    // Renaming the layer it avoids carries its node along; removing that layer is refused.
    GIANT_CHECK(f.run("set_scatter_layer", {{"name", "trees"}, {"new_name", "oaks"}}).ok);
    GIANT_CHECK(f.state.scene.scatter[1].graph->nodes[1].layer == "oaks");
    GIANT_CHECK(!f.run("remove_scatter_layer", {{"name", "oaks"}}).ok);
    // Bad graphs change nothing: an input after it, an item not there, area beside a graph.
    Json later = graph;
    later["nodes"][0]["inputs"] = {"pick"};
    GIANT_CHECK(!f.run("set_scatter_layer", {{"name", "rocks"}, {"graph", later}}).ok);
    Json missing = graph;
    missing["nodes"][3]["items"] = {5};
    GIANT_CHECK(!f.run("set_scatter_layer", {{"name", "rocks"}, {"graph", missing}}).ok);
    GIANT_CHECK(!f.run("set_scatter_layer", {{"name", "rocks"}, {"area", {{"from", {0, 0}}, {"to", {1, 1}}}}}).ok);
    // Null: the layer's own rules again; undone, the graph is back.
    GIANT_CHECK(f.run("set_scatter_layer", {{"name", "rocks"}, {"graph", nullptr}}).ok && !f.state.scene.scatter[1].graph);
    GIANT_CHECK(f.run("undo").ok && f.state.scene.scatter[1].graph.has_value());
}

GIANT_TEST("scatter placer: a graph reading the world is placed again when a path it looks at moves") {
    world::Scene scene;
    flat(scene.terrain, 0, 0, 1, 0);
    world::ScatterLayer l = stones();
    world::ScatterNode a;
    a.id = "a";
    a.op = world::ScatterOp::along;
    a.to = world::ScatterFeature::paths;
    a.spacing = 4.0f;
    a.jitter = 0.0f;
    a.sides = world::ScatterSides::middle;
    l.graph = world::ScatterGraph{{a}, ""};
    scene.scatter = {l};
    world::RecipeStep road;
    road.kind = world::RecipeStepKind::path;
    road.path = {{0.0, 20.0, 4.0f}, {128.0, 20.0, 4.0f}};
    scene.recipe.steps = {road};
    ScatterPlacer p;
    p.camera = {64.0, 0.0, 32.0};
    place(p, scene);
    GIANT_CHECK(points_in(p, {0, 0}) == 16 && points_in(p, {1, 0}) == 16);
    for (const world::ScatterPoint& q : p.find({0, 0})->points) GIANT_CHECK(std::fabs(q.transform.position.z - 20.0) < 1e-9);
    // The road moves: its rows follow.
    scene.recipe.steps[0].path = {{0.0, 40.0, 4.0f}, {128.0, 40.0, 4.0f}};
    place(p, scene);
    for (const world::ScatterPoint& q : p.find({0, 0})->points) GIANT_CHECK(std::fabs(q.transform.position.z - 40.0) < 1e-9);
    // Turned off: none.
    scene.recipe.steps[0].enabled = false;
    place(p, scene);
    GIANT_CHECK(points_in(p, {0, 0}) == 0);
}

GIANT_TEST("scatter placer: where the world changes only the cells near it are placed again; a lake's level alone places none") {
    world::Scene scene;
    flat(scene.terrain, 0, 0, 7, 0);
    world::ScatterLayer l = stones();
    world::ScatterNode a;
    a.id = "a";
    a.op = world::ScatterOp::along;
    a.to = world::ScatterFeature::paths;
    a.spacing = 4.0f;
    a.jitter = 0.0f;
    a.sides = world::ScatterSides::middle;
    world::ScatterNode s;
    s.id = "s";
    s.op = world::ScatterOp::sample;
    world::ScatterNode wet;
    wet.id = "w";
    wet.op = world::ScatterOp::distance_to;
    wet.inputs = {"s"};
    wet.to = world::ScatterFeature::water;
    wet.min = 1.0f;
    wet.max = 10.0f; // (a reach of 10 m: 256 would reach every cell here)
    world::ScatterNode m;
    m.id = "m";
    m.op = world::ScatterOp::merge;
    m.inputs = {"a", "w"};
    l.graph = world::ScatterGraph{{a, s, wet, m}, ""};
    scene.scatter = {l};
    world::RecipeStep west, east;
    west.kind = east.kind = world::RecipeStepKind::path;
    west.name = "west";
    east.name = "east";
    west.path = {{0.0, 20.0, 4.0f}, {60.0, 20.0, 4.0f}};
    east.path = {{450.0, 20.0, 4.0f}, {510.0, 20.0, 4.0f}};
    scene.recipe.steps = {west, east};
    world::Water pond;
    pond.name = "pond";
    pond.kind = world::WaterKind::lake;
    pond.level = 1.0f;
    pond.outline = {{200.0, 10.0}, {240.0, 10.0}, {240.0, 50.0}, {200.0, 50.0}};
    scene.water = {pond};
    ScatterPlacer p;
    p.camera = {256.0, 0.0, 32.0};
    place(p, scene);
    GIANT_CHECK(p.find({0, 0}) != nullptr && p.find({3, 0}) != nullptr && p.find({7, 0}) != nullptr);
    const u64 placed = p.stats().placed;
    const world::ScatterPoint* const east_before = p.find({7, 0})->points.data(); // (a cell placed again has new points)
    // The west road moves: its cells are placed again, the east's are not.
    scene.recipe.steps[0].path = {{0.0, 40.0, 4.0f}, {60.0, 40.0, 4.0f}};
    place(p, scene);
    const u64 again = p.stats().placed - placed;
    GIANT_CHECK(again >= 1 && again <= 3); // (cells 0 and 1, and the one the reach past them touches)
    GIANT_CHECK(p.find({7, 0})->points.data() == east_before);
    bool moved = false;
    for (const world::ScatterPoint& q : p.find({0, 0})->points) moved = moved || std::fabs(q.transform.position.z - 40.0) < 1e-9;
    GIANT_CHECK(moved);
    // The pond fills (its level rises, as after a stomp): nothing is placed again.
    const u64 before_fill = p.stats().placed;
    scene.water[0].level = 2.5f;
    place(p, scene);
    GIANT_CHECK(p.stats().placed == before_fill);
    // Its shore moves: only the cells near it.
    scene.water[0].outline[1].x = 250.0;
    place(p, scene);
    GIANT_CHECK(p.stats().placed > before_fill && p.stats().placed - before_fill <= 4);
    GIANT_CHECK(p.find({7, 0})->points.data() == east_before);
}

GIANT_TEST("scatter graph commands: area and world nodes are set by command") {
    Fixture f;
    GIANT_CHECK(f.run("create_terrain", {{"from", {0, 0}}, {"to", {63, 63}}, {"samples", 16}, {"height", 1}}).ok);
    const Json graph = {{"nodes",
                         {{{"id", "s"}, {"op", "sample"}, {"spacing", 2}},
                          {{"id", "in"}, {"op", "area"}, {"inputs", {"s"}}, {"from", {0, 0}}, {"to", {20, 20}}},
                          {{"id", "dry"}, {"op", "distance_to"}, {"inputs", {"in"}}, {"feature", "water"}, {"min", 1}},
                          {{"id", "row"}, {"op", "along"}, {"feature", "paths"}, {"spacing", 3}, {"sides", "left"}},
                          {{"id", "m"}, {"op", "merge"}, {"inputs", {"dry", "row"}}}}}};
    ai::CommandResult r =
        f.run("add_scatter_layer", {{"name", "rocks"}, {"items", {{{"shape", "sphere"}}}}, {"graph", graph}});
    GIANT_CHECK(r.ok && r.value["graph"]["nodes"][1]["to"][0] == 20.0 && r.value["graph"]["nodes"][2]["feature"] == "water");
    GIANT_CHECK(f.state.scene.scatter[0].graph->nodes[3].to == world::ScatterFeature::paths);
    r = f.run("inspect_scatter_graph", {{"layer", "rocks"}, {"point", {5, 5}}});
    GIANT_CHECK(r.ok && r.value["nodes"][1]["points"].get<u64>() == 100 && r.value["placed"].get<u64>() == 100);
    Json bad = graph;
    bad["nodes"][2]["feature"] = "clouds";
    GIANT_CHECK(!f.run("set_scatter_layer", {{"name", "rocks"}, {"graph", bad}}).ok);
}

GIANT_TEST("scatter placer: a layer reaching further while the world is being made again leaves no cell stale") {
    world::Scene scene;
    flat(scene.terrain, 0, 0, 9, 0);
    world::ScatterNode s;
    s.id = "s";
    s.op = world::ScatterOp::sample;
    s.spacing = 8.0f;
    world::ScatterNode wet;
    wet.id = "w";
    wet.op = world::ScatterOp::distance_to;
    wet.inputs = {"s"};
    wet.to = world::ScatterFeature::water;
    wet.min = 0.0f;
    wet.max = 10.0f;
    world::ScatterLayer l = stones();
    l.graph = world::ScatterGraph{{s, wet}, ""};
    scene.scatter = {l};
    world::Water pond;
    pond.name = "pond";
    pond.kind = world::WaterKind::lake;
    pond.outline = {{300.0, 10.0}, {340.0, 10.0}, {340.0, 50.0}, {300.0, 50.0}};
    scene.water = {pond};
    ScatterPlacer p;
    p.camera = {320.0, 0.0, 32.0};
    place(p, scene);
    // The pond moves (made again on the worker) and, before that is in, the layer reaches 200 m.
    scene.water[0].outline = {{100.0, 10.0}, {140.0, 10.0}, {140.0, 50.0}, {100.0, 50.0}};
    p.update(scene, scene.terrain.take_changes());
    scene.scatter[0].graph->nodes[1].max = 200.0f;
    place(p, scene);
    ScatterPlacer fresh;
    fresh.camera = p.camera;
    place(fresh, scene);
    for (i32 x = 0; x <= 9; ++x) GIANT_CHECK(points_in(p, {x, 0}) == points_in(fresh, {x, 0}));
}

GIANT_TEST("dense scatter layers: grown on the GPU, not placed; their own rules; saved") {
    Fixture f;
    GIANT_CHECK(f.run("create_terrain", {{"from", {0, 0}}, {"to", {127, 63}}, {"samples", 16}, {"height", 1}}).ok);
    ai::CommandResult r = f.run("add_scatter_layer", {{"name", "grass"},
                                                     {"items", {{{"shape", "plane"}, {"scale", {0.5, 1}}}}},
                                                     {"spacing", 0.5},
                                                     {"dense", true},
                                                     {"reach", 30}});
    GIANT_CHECK(r.ok && r.value["dense"] == true && r.value["reach"] == 30.0);
    f.scatter.finish(f.state.scene, f.state.scene.terrain.take_changes());
    r = f.run("get_scatter");
    GIANT_CHECK(r.ok && r.value["points"] == 0); // none placed per cell
    // Its own rules: no graph or avoid; no kits or trees; reach in range. An area holds it (a mask).
    GIANT_CHECK(!f.run("set_scatter_layer", {{"name", "grass"}, {"graph", {{"nodes", {{{"id", "s"}, {"op", "sample"}}}}}}}).ok);
    r = f.run("set_scatter_layer", {{"name", "grass"}, {"area", {{"from", {0, 0}}, {"to", {100, 60}}}}, {"keep_out_of_water", false}});
    GIANT_CHECK(r.ok && r.value["area"]["to"][0] == 100.0 && r.value["keep_out_of_water"] == false);
    GIANT_CHECK(!f.run("set_scatter_layer", {{"name", "grass"}, {"reach", 300}}).ok);
    GIANT_CHECK(!f.run("set_scatter_layer", {{"name", "grass"}, {"items", {{{"tree", {{"height", 2}, {"trunk_radius", 0.1}}}}}}}).ok);
    // No layer avoids it.
    GIANT_CHECK(!f.run("add_scatter_layer", {{"name", "rocks"},
                                             {"items", {{{"shape", "sphere"}}}},
                                             {"avoid", {{{"layer", "grass"}, {"distance", 1}}}}})
                     .ok);
    GIANT_CHECK(f.state.scene.scatter.size() == 1);
    // Saved and read back.
    world::Scene back;
    GIANT_CHECK(!world::load_scene(world::save_scene(f.state.scene), back).has_value());
    GIANT_CHECK(back.scatter.size() == 1 && back.scatter[0].dense && back.scatter[0].reach == 30.0f);
    GIANT_CHECK(back.scatter[0].area && !back.scatter[0].keep_out_of_water);
    GIANT_CHECK(f.run("set_scatter_layer", {{"name", "grass"}, {"dense", false}}).ok);
    f.scatter.finish(f.state.scene, f.state.scene.terrain.take_changes());
    r = f.run("get_scatter");
    GIANT_CHECK(r.ok && r.value["points"].get<u64>() > 1000); // placed per cell now
}

GIANT_TEST("dense scatter layers: drawn as the renderer's foliage kinds, each item its share, materials kept") {
    rhi::DeviceDesc desc;
    desc.backend = rhi::Backend::null;
    auto device = rhi::create_device(desc);
    auto renderer = render::Renderer::create(*device);
    if (renderer == nullptr) return;
    MeshLibrary meshes(renderer.get());
    world::Scene scene;
    flat(scene.terrain, 0, 0, 1, 0, 3.0f);
    world::ScatterLayer l = stones(0.5f);
    l.name = "grass";
    l.dense = true;
    l.reach = 25.0f;
    l.density = 0.6f;
    l.items[0].material.base_color = {0.1f, 0.5f, 0.1f};
    world::ScatterItem twig = l.items[0];
    twig.shape = world::Shape::cube;
    twig.weight = 2.0f;
    twig.material.base_color = {0.4f, 0.3f, 0.2f};
    l.items.push_back(twig);
    scene.scatter.push_back(l);
    ScatterPlacer p;
    place(p, scene);
    SceneFrame frame;
    scene_frame(scene, *renderer, meshes, frame, nullptr, nullptr, &p);
    GIANT_CHECK(frame.foliage.size() == 2);
    GIANT_CHECK(std::fabs(frame.foliage[0].density - 0.2f) < 1e-6f && std::fabs(frame.foliage[1].density - 0.4f) < 1e-6f);
    GIANT_CHECK(frame.foliage[0].reach == 25.0f && frame.foliage[0].seed != frame.foliage[1].seed);
    GIANT_CHECK(frame.foliage[0].material != frame.foliage[1].material);
    const render::Material grass = frame.materials[frame.foliage[0].material];
    GIANT_CHECK(grass.base_color.y == 0.5f);
    GIANT_CHECK(frame.users[frame.foliage[0].material] == 1); // held once, frame after frame
    scene_frame(scene, *renderer, meshes, frame, nullptr, nullptr, &p);
    GIANT_CHECK(frame.users[frame.foliage[0].material] == 1);
    for (const render::Instance& i : frame.instances) GIANT_CHECK(i.mesh == render::k_no_mesh); // none placed
    GIANT_CHECK(frame.foliage_coming);
    // An item whose mesh has not loaded: no kind yet, but foliage is coming (its room is made now).
    world::Scene loading = scene;
    loading.scatter[0].items.resize(1);
    loading.scatter[0].items[0].shape = world::Shape::mesh;
    loading.scatter[0].items[0].mesh = "not_loaded_yet";
    scene_frame(loading, *renderer, meshes, frame, nullptr, nullptr, &p);
    GIANT_CHECK(frame.foliage.empty() && frame.foliage_coming);
    scene.scatter[0].visible = false;
    scene_frame(scene, *renderer, meshes, frame, nullptr, nullptr, &p);
    GIANT_CHECK(frame.foliage.empty() && !frame.foliage_coming);
}

GIANT_TEST("stomps crush foliage: bent where pressed, gone where deep, standing again; stopping lets go") {
    PhysicsState physics;
    EditorState state;
    state.physics = &physics;
    ai::CommandRegistry commands;
    register_scene_commands(commands, state);
    register_physics_commands(commands, state);
    const auto run = [&](const char* name, const Json& args = Json::object()) { return commands.execute(name, args, {}); };
    world::Scene& scene = state.scene;
    flat(scene.terrain, 0, 0, 1, 0, 2.0f);
    GIANT_CHECK(run("simulate", {{"on", true}}).ok);
    GIANT_CHECK(run("dent_ground", {{"point", {32.0, 0.0, 32.0}}, {"radius", 6.0}, {"depth", 3.0}}).ok);
    GIANT_CHECK(physics.crush().gone_at(32.0, 32.0));        // deep: torn out
    GIANT_CHECK(physics.crush().bent_at(32.0 + 7.0, 32.0) > 0.9f); // on the rim: flat
    GIANT_CHECK(!physics.crush().gone_at(32.0 + 7.0, 32.0));
    GIANT_CHECK(physics.crush().bent_at(32.0 + 20.0, 32.0) == 0.0f);
    std::vector<CellCoord> crushed = physics.take_crushed();
    GIANT_CHECK(crushed.size() == 1 && crushed[0] == (CellCoord{0, 0}));
    GIANT_CHECK(physics.take_crushed().empty());
    // Time passes: it stands up again (the gone stays gone).
    for (int i = 0; i < 100; ++i) physics.update(scene, {}, 1.0);
    GIANT_CHECK(physics.crush().bent_at(32.0 + 7.0, 32.0) == 0.0f && physics.crush().gone_at(32.0, 32.0));
    GIANT_CHECK(!physics.take_crushed().empty());
    // Stopping: all whole again.
    GIANT_CHECK(run("simulate", {{"on", false}}).ok);
    physics.update(scene, {}, 0.0);
    GIANT_CHECK(!physics.crush().gone_at(32.0, 32.0) && physics.crush().tiles() == 0);
}

GIANT_TEST("foliage ground sync: hands the renderer the tiles within reach, changed ones again, crush as it comes") {
    rhi::DeviceDesc desc;
    desc.backend = rhi::Backend::null;
    auto device = rhi::create_device(desc);
    auto renderer = render::Renderer::create(*device);
    if (renderer == nullptr) return;
    world::Terrain t;
    flat(t, -4, -4, 4, 4, 1.0f);
    world::CrushMap crush;
    FoliageGroundSync sync;
    const DVec3 eye{32.0, 0.0, 32.0};
    sync.update(t, crush, {}, eye, 10.0, *renderer);
    GIANT_CHECK(sync.sent() == 9 && sync.tiles() == 9); // the tile and a tile each way
    GIANT_CHECK(renderer->foliage_ground_waiting() == 9);
    sync.update(t, crush, {}, eye, 10.0, *renderer);
    GIANT_CHECK(sync.sent() == 0);
    (*t.modify({0, 0}))[3] = 2.0f;
    sync.update(t, crush, {}, eye, 10.0, *renderer);
    GIANT_CHECK(sync.sent() == 1);
    // A stomp: its tile's crush goes up.
    std::vector<CellCoord> changed;
    world::Dent dent;
    dent.radius = 3.0;
    crush.press(dent, 40.0, 40.0, changed);
    sync.update(t, crush, changed, eye, 10.0, *renderer);
    GIANT_CHECK(sync.sent() == 1 && renderer->foliage_ground_waiting() == 10);
    // Walking away: new tiles come; those two tiles behind go (the crushed one with its crush).
    sync.update(t, crush, {}, {32.0 + 4 * 64.0, 0.0, 32.0}, 10.0, *renderer);
    GIANT_CHECK(sync.tiles() == 6 && sync.sent() == 6); // x 3 and 4 (5 has no ground), 3 rows; the rest gone
    // Coming back: the crushed tile's crush comes with its heights.
    sync.update(t, crush, {}, eye, 10.0, *renderer);
    GIANT_CHECK(sync.tiles() == 9 && sync.sent() == 10);
    // The crush let go (stopping simulating): its tile leaves the renderer.
    changed.clear();
    crush.clear(changed);
    sync.update(t, crush, changed, eye, 10.0, *renderer);
    GIANT_CHECK(sync.sent() == 1);
    // A tile's ground removed under the camera: heights go (and crush with them).
    GIANT_CHECK(t.remove({0, 0}).has_value());
    sync.update(t, crush, {}, eye, 10.0, *renderer);
    GIANT_CHECK(sync.sent() == 1 && sync.tiles() == 8);
    // No reach: all gone.
    sync.update(t, crush, {}, eye, 0.0, *renderer);
    GIANT_CHECK(sync.tiles() == 0 && renderer->foliage_ground_waiting() == 0);
    // Heights wanted with no foliage (grime near the ground, the sea's bed): no stomp's crush goes up;
    // once foliage comes, what was crushed meanwhile does.
    changed.clear();
    crush.press(dent, 100.0, 40.0, changed);
    sync.update(t, crush, changed, eye, 10.0, *renderer, false);
    GIANT_CHECK(sync.tiles() == 8 && sync.sent() == 8);
    sync.update(t, crush, {}, eye, 10.0, *renderer, true);
    GIANT_CHECK(sync.sent() == 1);
}

GIANT_TEST("foliage mask sync: masks made for the tiles within reach; an erase stroke remakes only the tiles it touches") {
    rhi::DeviceDesc desc;
    desc.backend = rhi::Backend::null;
    auto device = rhi::create_device(desc);
    auto renderer = render::Renderer::create(*device);
    if (renderer == nullptr) return;
    Fixture f;
    GIANT_CHECK(f.run("create_terrain", {{"from", {-256, -256}}, {"to", {255, 255}}, {"samples", 16}, {"height", 1}}).ok);
    world::Scene& scene = f.state.scene;
    FoliageGroundSync ground;
    FoliageMaskSync masks;
    const DVec3 eye{32.0, 0.0, 32.0};
    const auto frame = [&](const DVec3& at, double reach) {
        ground.update(scene.terrain, world::CrushMap{}, {}, at, reach, *renderer);
        masks.finish(scene, at, reach, *renderer);
    };
    // No dense layer masked (one kept out of water by default, but none yet): no masks.
    frame(eye, 10.0);
    GIANT_CHECK(masks.tiles() == 0 && masks.sent().empty());
    GIANT_CHECK(f.run("add_scatter_layer", {{"name", "grass"}, {"dense", true}, {"items", {{{"shape", "plane"}}}},
                                            {"spacing", 0.5}, {"area", {{"from", {0, 0}}, {"to", {40, 40}}}}}).ok);
    frame(eye, 10.0);
    GIANT_CHECK(masks.tiles() == 9 && masks.sent().size() == 9); // the tile and one each way, as the ground's
    // Nothing changed: nothing made.
    const usize made = masks.made();
    frame(eye, 10.0);
    GIANT_CHECK(masks.sent().empty() && masks.made() == made);
    // An erase stroke inside tile (0, 0): that tile alone.
    GIANT_CHECK(f.run("brush_scatter", {{"layer", "grass"}, {"mode", "erase"}, {"points", {{10, 10}, {20, 12}}}, {"radius", 2}}).ok);
    frame(eye, 10.0);
    GIANT_CHECK(masks.sent().size() == 1 && masks.sent()[0] == (CellCoord{0, 0}));
    // One across a tile's edge: both.
    GIANT_CHECK(f.run("brush_scatter", {{"layer", "grass"}, {"mode", "erase"}, {"points", {{63, 30}}}, {"radius", 3}}).ok);
    frame(eye, 10.0);
    GIANT_CHECK(masks.sent().size() == 2);
    // What it made is the world's mask: the stroke's texels without the bit, the area's with it.
    const std::vector<u16> texels = world::dense_mask_tile(masks.mask(), scene.terrain, {0, 0});
    const auto at = [&](double x, double z) {
        return texels[static_cast<usize>(z * 2.0) * world::k_dense_mask_side + static_cast<usize>(x * 2.0)] & 1u;
    };
    GIANT_CHECK(at(10.2, 10.2) == 0 && at(30.2, 30.2) == 1 && at(50.2, 10.2) == 0 && at(15.2, 30.2) == 1);
    // A lake: the tiles under its bounds again (the grass keeps out of water).
    world::Water lake;
    lake.name = "pond";
    lake.level = 2.0f;
    lake.outline = {{100.0, 100.0}, {110.0, 100.0}, {110.0, 110.0}, {100.0, 110.0}};
    scene.water.push_back(lake);
    frame(eye, 10.0);
    GIANT_CHECK(masks.sent().size() == 1 && masks.sent()[0] == (CellCoord{1, 1}));
    // Its colour: nothing.
    scene.water.back().color = {0.5f, 0.5f, 0.5f};
    frame(eye, 10.0);
    GIANT_CHECK(masks.sent().empty());
    // The area changed: every tile again.
    GIANT_CHECK(f.run("set_scatter_layer", {{"name", "grass"}, {"area", {{"from", {0, 0}}, {"to", {60, 60}}}}}).ok);
    frame(eye, 10.0);
    GIANT_CHECK(masks.sent().size() == 9);
    // Ground raised under a tile no water reaches: nothing (a crater's dent there costs nothing).
    (*scene.terrain.modify({-1, -1}))[0] = 3.0f;
    frame(eye, 10.0);
    GIANT_CHECK(masks.sent().empty());
    // Under the lake's tile: it again (and not those reading its edge: no water reaches them).
    (*scene.terrain.modify({1, 1}))[0] = 3.0f;
    frame(eye, 10.0);
    GIANT_CHECK(masks.sent().size() == 1 && masks.sent()[0] == (CellCoord{1, 1}));
    // Walking away: tiles two behind let go, new ones made.
    frame({32.0 + 4 * 64.0, 0.0, 32.0}, 10.0);
    GIANT_CHECK(masks.tiles() == 3 && masks.sent().size() == 3); // (x 3, three rows: no ground past it)
    // No layer masked any more: all let go.
    GIANT_CHECK(f.run("set_scatter_layer", {{"name", "grass"}, {"area", nullptr}, {"keep_out_of_water", false}}).ok);
    GIANT_CHECK(f.run("brush_scatter", {{"layer", "grass"}, {"mode", "clear"}}).ok);
    frame(eye, 10.0);
    GIANT_CHECK(masks.tiles() == 0);
}

namespace {

// The null renderer, a terrain 512 m across at 1 m high, and the ground and mask syncs.
struct MaskFixture {
    std::unique_ptr<rhi::Device> device;
    std::unique_ptr<render::Renderer> renderer;
    Fixture f;
    FoliageGroundSync ground;
    FoliageMaskSync masks;
    MaskFixture() {
        rhi::DeviceDesc desc;
        desc.backend = rhi::Backend::null;
        device = rhi::create_device(desc);
        renderer = render::Renderer::create(*device);
        GIANT_CHECK(f.run("create_terrain", {{"from", {-256, -256}}, {"to", {255, 255}}, {"samples", 16}, {"height", 1}}).ok);
    }
    world::Scene& scene() { return f.state.scene; }
    void frame(const DVec3& at, double reach = 10.0) {
        ground.update(scene().terrain, world::CrushMap{}, {}, at, reach, *renderer);
        masks.finish(scene(), at, reach, *renderer);
    }
    bool layer(const char* name, Json more = Json::object()) {
        Json args = {{"name", name}, {"dense", true}, {"items", {{{"shape", "plane"}}}}, {"spacing", 0.5}};
        args.update(more);
        return f.run("add_scatter_layer", args).ok;
    }
};

world::Water pond() {
    world::Water lake;
    lake.name = "pond";
    lake.level = 2.0f;
    lake.outline = {{100.0, 100.0}, {110.0, 100.0}, {110.0, 110.0}, {100.0, 110.0}};
    return lake;
}

} // namespace

GIANT_TEST("foliage mask sync: kept out of water with no water is no mask: nothing made, grown unmasked") {
    MaskFixture m;
    if (m.renderer == nullptr) return;
    const DVec3 eye{32.0, 0.0, 32.0};
    GIANT_CHECK(m.layer("grass")); // (kept out of water by default)
    m.frame(eye);
    GIANT_CHECK(m.masks.tiles() == 0 && m.masks.made() == 0 && m.masks.bits().size() == 0);
    MeshLibrary meshes(m.renderer.get());
    SceneFrame frame;
    frame.mask_bits = &m.masks.bits();
    scene_frame(m.scene(), *m.renderer, meshes, frame);
    GIANT_CHECK(frame.foliage.size() == 1 && frame.foliage[0].mask == render::k_no_foliage_mask);
    // A crater's dent: nothing made.
    (*m.scene().terrain.modify({0, 0}))[5] = -3.0f;
    m.frame(eye);
    GIANT_CHECK(m.masks.made() == 0);
    // Water comes: masked, its tiles made; a hidden body is no water.
    m.scene().water.push_back(pond());
    m.scene().water.back().visible = false;
    m.frame(eye);
    GIANT_CHECK(m.masks.made() == 0);
    m.scene().water.back().visible = true;
    m.frame(eye);
    GIANT_CHECK(m.masks.tiles() == 9 && m.masks.bits().bit_of("grass") == 0);
    scene_frame(m.scene(), *m.renderer, meshes, frame);
    GIANT_CHECK(frame.foliage.size() == 1 && frame.foliage[0].mask == 0);
    // All masked layers hidden: nothing kept, nothing made (no all-empty tiles).
    GIANT_CHECK(m.f.run("set_scatter_layer", {{"name", "grass"}, {"visible", false}}).ok);
    const usize made = m.masks.made();
    m.frame(eye);
    GIANT_CHECK(m.masks.tiles() == 0 && m.masks.made() == made);
}

GIANT_TEST("foliage mask sync: tiles with no mask yet are made before tiles made again") {
    MaskFixture m;
    if (m.renderer == nullptr) return;
    GIANT_CHECK(m.layer("grass", {{"area", {{"from", {0, 0}}, {"to", {40, 40}}}}}));
    m.frame({32.0, 0.0, 32.0});
    GIANT_CHECK(m.masks.tiles() == 9);
    // The area changes (all nine again) as the camera moves a tile on (three new, further off
    // than most of the nine): the first batch takes the new ones.
    GIANT_CHECK(m.f.run("set_scatter_layer", {{"name", "grass"}, {"area", {{"from", {0, 0}}, {"to", {50, 50}}}}}).ok);
    const DVec3 on{90.0, 0.0, 32.0}; // (by distance alone (2, -1) or (2, 1) would wait)
    m.ground.update(m.scene().terrain, world::CrushMap{}, {}, on, 10.0, *m.renderer);
    std::vector<CellCoord> first;
    for (int i = 0; i < 2000 && first.empty(); ++i) {
        m.masks.update(m.scene(), on, 10.0, *m.renderer);
        first = m.masks.sent();
        if (first.empty()) std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    GIANT_CHECK(first.size() == 8 && m.masks.tiles() == 12);
    for (const i32 z : {-1, 0, 1}) GIANT_CHECK(std::find(first.begin(), first.end(), CellCoord{2, z}) != first.end());
    m.masks.finish(m.scene(), on, 10.0, *m.renderer);
}

GIANT_TEST("foliage mask sync: a layer keeps its bit when an earlier masked one is hidden; the bit let go waits for its tiles") {
    MaskFixture m;
    if (m.renderer == nullptr) return;
    const DVec3 eye{32.0, 0.0, 32.0};
    GIANT_CHECK(m.layer("a", {{"area", {{"from", {0, 0}}, {"to", {20, 20}}}}}));
    GIANT_CHECK(m.layer("b", {{"area", {{"from", {0, 0}}, {"to", {40, 40}}}}}));
    m.frame(eye);
    GIANT_CHECK(m.masks.bits().bit_of("a") == 0 && m.masks.bits().bit_of("b") == 1);
    MeshLibrary meshes(m.renderer.get());
    SceneFrame frame;
    frame.mask_bits = &m.masks.bits();
    // a hidden: b keeps bit 1 (its tiles' texels stay right for it while they are made again).
    GIANT_CHECK(m.f.run("set_scatter_layer", {{"name", "a"}, {"visible", false}}).ok);
    m.masks.update(m.scene(), eye, 10.0, *m.renderer);
    GIANT_CHECK(m.masks.bits().bit_of("b") == 1 && m.masks.bits().held() == 1u);
    scene_frame(m.scene(), *m.renderer, meshes, frame);
    GIANT_CHECK(frame.foliage.size() == 1 && frame.foliage[0].mask == 1);
    GIANT_CHECK(m.masks.mask().rules.size() == 1 && m.masks.mask().rules[0].bit == 1);
    // A layer added while the tiles still show a's bit: not given it.
    GIANT_CHECK(m.layer("c", {{"area", {{"from", {0, 0}}, {"to", {10, 10}}}}}));
    m.masks.update(m.scene(), eye, 10.0, *m.renderer);
    GIANT_CHECK(m.masks.bits().bit_of("c") == 2);
    // Every tile made again: bit 0 free, and the next layer takes it.
    m.frame(eye);
    GIANT_CHECK(m.masks.bits().held() == 0u);
    GIANT_CHECK(m.layer("d", {{"area", {{"from", {0, 0}}, {"to", {30, 30}}}}}));
    m.frame(eye);
    GIANT_CHECK(m.masks.bits().bit_of("d") == 0 && m.masks.bits().bit_of("b") == 1 && m.masks.bits().bit_of("c") == 2);
    scene_frame(m.scene(), *m.renderer, meshes, frame);
    GIANT_CHECK(frame.foliage.size() == 3 && frame.foliage[0].mask == 1 && frame.foliage[1].mask == 2 &&
                frame.foliage[2].mask == 0);
    GIANT_CHECK(m.masks.mask() == world::dense_mask(m.scene().scatter, m.scene().water, m.masks.bits()));
}

GIANT_TEST("foliage mask sync: a stroke going on while a making is in flight ends as the world's mask") {
    MaskFixture m;
    if (m.renderer == nullptr) return;
    const DVec3 eye{32.0, 0.0, 32.0};
    GIANT_CHECK(m.layer("grass", {{"area", {{"from", {-60, -60}}, {"to", {120, 120}}}}}));
    m.scene().water.push_back(pond());
    m.frame(eye);
    // Dab after dab, a frame each, the worker busy with the tiles before.
    usize in_flight = 0;
    std::vector<CellCoord> sent;
    for (int k = 0; k < 12; ++k) {
        const double x = -40.0 + 12.0 * k;
        GIANT_CHECK(m.f.run("brush_scatter", {{"layer", "grass"}, {"mode", "erase"}, {"points", {{x, 30.0 + k}}}, {"radius", 2}}).ok);
        m.masks.update(m.scene(), eye, 10.0, *m.renderer);
        in_flight += m.masks.building() ? 1u : 0u;
        sent.insert(sent.end(), m.masks.sent().begin(), m.masks.sent().end());
    }
    GIANT_CHECK(in_flight > 0);
    m.masks.finish(m.scene(), eye, 10.0, *m.renderer);
    const world::DenseMask want = world::dense_mask(m.scene().scatter, m.scene().water, m.masks.bits());
    GIANT_CHECK(m.masks.mask() == want && want.rules[0].erase.size() == 12);
    GIANT_CHECK(m.masks.mask().water().size() == 1);
    for (const CellCoord c : {CellCoord{-1, 0}, CellCoord{0, 0}, CellCoord{1, 0}}) {
        GIANT_CHECK(world::dense_mask_tile(m.masks.mask(), m.scene().terrain, c) == world::dense_mask_tile(want, m.scene().terrain, c));
    }
    // Nothing waits: the last of each tile handed over is the mask now.
    m.masks.update(m.scene(), eye, 10.0, *m.renderer);
    GIANT_CHECK(m.masks.sent().empty() && !m.masks.building());
}

GIANT_TEST("dense scatter layers: a masked one's kinds take its bit; its mask is set only inside its area") {
    rhi::DeviceDesc desc;
    desc.backend = rhi::Backend::null;
    auto device = rhi::create_device(desc);
    auto renderer = render::Renderer::create(*device);
    if (renderer == nullptr) return;
    MeshLibrary meshes(renderer.get());
    world::Scene scene;
    flat(scene.terrain, 0, 0, 1, 0, 3.0f);
    world::ScatterLayer plain = stones(0.5f);
    plain.name = "pebbles";
    plain.dense = true;
    plain.keep_out_of_water = false; // (unmasked: grows everywhere)
    world::ScatterLayer held = plain;
    held.name = "grass";
    held.area = world::ScatterArea{10.0, 10.0, 20.0, 20.0};
    scene.scatter = {plain, held};
    ScatterPlacer p;
    place(p, scene);
    SceneFrame frame;
    scene_frame(scene, *renderer, meshes, frame, nullptr, nullptr, &p);
    GIANT_CHECK(frame.foliage.size() == 2);
    GIANT_CHECK(frame.foliage[0].mask == render::k_no_foliage_mask && frame.foliage[1].mask == 0);
    const std::vector<u16> texels = world::dense_mask_tile(world::dense_mask(scene.scatter, scene.water), scene.terrain, {0, 0});
    usize inside = 0, outside = 0;
    for (u32 j = 0; j < world::k_dense_mask_side; ++j) {
        for (u32 i = 0; i < world::k_dense_mask_side; ++i) {
            if ((texels[j * world::k_dense_mask_side + i] & 1u) == 0) continue;
            const double x = world::dense_mask_texel(0, i, 64.0), z = world::dense_mask_texel(0, j, 64.0);
            (x >= 10.0 && x <= 20.0 && z >= 10.0 && z <= 20.0 ? inside : outside) += 1;
        }
    }
    GIANT_CHECK(inside == 400 && outside == 0);
}

GIANT_TEST("dense scatter layers: a graph may not avoid one; changing one places nothing again") {
    Fixture f;
    GIANT_CHECK(f.run("create_terrain", {{"from", {0, 0}}, {"to", {127, 63}}, {"samples", 16}, {"height", 1}}).ok);
    GIANT_CHECK(f.run("add_scatter_layer", {{"name", "grass"}, {"items", {{{"shape", "plane"}}}}, {"spacing", 0.5}, {"dense", true}}).ok);
    GIANT_CHECK(f.run("add_scatter_layer", {{"name", "rocks"}, {"items", {{{"shape", "sphere"}}}}, {"spacing", 4}}).ok);
    GIANT_CHECK(!f.run("set_scatter_layer",
                       {{"name", "rocks"},
                        {"graph", {{"nodes", {{{"id", "s"}, {"op", "sample"}, {"spacing", 4}},
                                              {{"id", "clear"}, {"op", "avoid_layer"}, {"inputs", {"s"}}, {"layer", "grass"}, {"distance", 1}}}},
                                   {"output", "clear"}}}})
                     .ok);
    f.scatter.finish(f.state.scene, f.state.scene.terrain.take_changes());
    ai::CommandResult r = f.run("get_scatter");
    const u64 points = r.value["points"].get<u64>();
    GIANT_CHECK(points > 100 && r.value["layers"][1]["points"] == points); // the rocks alone
    // The grass's density and reach change: the rocks' cells are not placed again.
    GIANT_CHECK(f.run("set_scatter_layer", {{"name", "grass"}, {"density", 0.3}, {"reach", 20}}).ok);
    const u64 placed = f.scatter.stats().placed;
    f.scatter.finish(f.state.scene, f.state.scene.terrain.take_changes());
    GIANT_CHECK(f.scatter.stats().placed == placed);
}

GIANT_TEST("brush_scatter: erase and paint by stroke, only the cells near it placed again; restore, clear, undo") {
    Fixture f;
    GIANT_CHECK(f.run("create_terrain", {{"from", {0, 0}}, {"to", {511, 63}}, {"samples", 16}, {"height", 1}}).ok);
    GIANT_CHECK(f.run("add_scatter_layer", {{"name", "rocks"}, {"items", {{{"shape", "sphere"}}}}, {"spacing", 2}}).ok);
    f.scatter.camera = {256.0, 0.0, 32.0};
    f.scatter.finish(f.state.scene, f.state.scene.terrain.take_changes());
    const auto count = [&] {
        f.scatter.finish(f.state.scene, f.state.scene.terrain.take_changes());
        return f.run("get_scatter").value["points"].get<u64>();
    };
    const u64 all = count();
    GIANT_CHECK(all > 5000);
    const u64 placed = f.scatter.stats().placed;
    const world::ScatterPoint* const far_cell = f.scatter.find({7, 0})->points.data();
    // An erasing stroke in cell 1: the points under it go; cells 0 to 2 at most are placed again.
    ai::CommandResult r = f.run("brush_scatter", {{"layer", "rocks"}, {"mode", "erase"}, {"points", {{80, 30}, {100, 30}}}, {"radius", 5}});
    GIANT_CHECK(r.ok && r.value["dabs_changed"].get<u64>() > 1 && r.value["erased_dabs"] == r.value["dabs_changed"]);
    const u64 erased = count();
    GIANT_CHECK(erased < all && erased > all - 200);
    const u64 again = f.scatter.stats().placed - placed;
    GIANT_CHECK(again >= 1 && again <= 4);
    GIANT_CHECK(f.scatter.find({7, 0})->points.data() == far_cell);
    for (const world::ScatterPoint& q : f.scatter.find({1, 0})->points) {
        GIANT_CHECK(std::hypot(q.transform.position.x - 90.0, q.transform.position.z - 30.0) > 4.9 ||
                    std::fabs(q.transform.position.z - 30.0) > 4.9);
    }
    // The same stroke again changes nothing; restore takes it back; undo and redo follow.
    r = f.run("brush_scatter", {{"layer", "rocks"}, {"mode", "erase"}, {"points", {{80, 30}, {100, 30}}}, {"radius", 5}});
    GIANT_CHECK(r.ok && r.value["dabs_changed"] == 0);
    r = f.run("brush_scatter", {{"layer", "rocks"}, {"mode", "restore"}, {"points", {{90, 30}}}, {"radius", 20}});
    GIANT_CHECK(r.ok && r.value["erased_dabs"] == 0);
    GIANT_CHECK(count() == all);
    GIANT_CHECK(f.run("undo").ok);
    GIANT_CHECK(count() == erased);
    GIANT_CHECK(f.run("undo").ok); // the erasing stroke itself
    GIANT_CHECK(count() == all && f.state.scene.scatter[0].erase.empty());
    GIANT_CHECK(f.run("redo").ok);
    GIANT_CHECK(count() == erased);
    // Restoring the middle of the stroke, then undo: the list as it was, in its order; redo again.
    const std::vector<world::ScatterDab> stroke_dabs = f.state.scene.scatter[0].erase;
    r = f.run("brush_scatter", {{"layer", "rocks"}, {"mode", "restore"}, {"points", {{90, 30}}}, {"radius", 1}});
    GIANT_CHECK(r.ok && r.value["dabs_changed"] == 1 && r.value["erased_dabs"] == stroke_dabs.size() - 1);
    GIANT_CHECK(f.state.scene.scatter[0].erase.front() == stroke_dabs.front() &&
                f.state.scene.scatter[0].erase.back() == stroke_dabs.back());
    GIANT_CHECK(f.run("undo").ok && f.state.scene.scatter[0].erase == stroke_dabs);
    GIANT_CHECK(f.run("redo").ok && f.state.scene.scatter[0].erase.size() == stroke_dabs.size() - 1);
    GIANT_CHECK(f.run("undo").ok && f.state.scene.scatter[0].erase == stroke_dabs);
    GIANT_CHECK(f.run("brush_scatter", {{"layer", "rocks"}, {"mode", "erase"}, {"points", {{0, 0}}}, {"radius", 0.1}}).ok);
    GIANT_CHECK(f.run("brush_scatter", {{"layer", "rocks"}, {"mode", "clear"}}).ok);
    GIANT_CHECK(count() == all);
    // Painting needs a graph with a paint node.
    GIANT_CHECK(!f.run("brush_scatter", {{"layer", "rocks"}, {"mode", "paint"}, {"points", {{90, 30}}}}).ok);
    GIANT_CHECK(f.run("set_scatter_layer",
                      {{"name", "rocks"},
                       {"graph", {{"nodes", {{{"id", "s"}, {"op", "sample"}, {"spacing", 8}},
                                             {{"id", "p"}, {"op", "paint"}, {"spacing", 1}},
                                             {{"id", "m"}, {"op", "merge"}, {"inputs", {"s", "p"}}}}}}}})
                    .ok);
    const u64 sparse = count();
    r = f.run("brush_scatter", {{"layer", "rocks"}, {"mode", "paint"}, {"points", {{300, 30}}}, {"radius", 4}});
    GIANT_CHECK(r.ok && r.value["painted_dabs"] == 1);
    const u64 painted = count();
    GIANT_CHECK(painted > sparse + 20 && painted < sparse + 80); // about pi x 16 m2 at 1 m spacing
    GIANT_CHECK(!f.run("brush_scatter", {{"layer", "rocks"}, {"mode", "paint"}, {"node", "s"}, {"points", {{300, 30}}}}).ok);
    GIANT_CHECK(!f.run("brush_scatter", {{"layer", "rocks"}, {"mode", "erase"}}).ok); // no points
    GIANT_CHECK(!f.run("brush_scatter", {{"layer", "nope"}, {"mode", "erase"}, {"points", {{0, 0}}}}).ok);
    // Saved with the scene.
    const std::string text = world::save_scene(f.state.scene);
    world::Scene loaded;
    GIANT_CHECK(!world::load_scene(text, loaded).has_value() && loaded.scatter == f.state.scene.scatter);
}

GIANT_TEST("scatter subgraphs: set by command, undone and redone, saved; a layer running one places as the flat graph, again when it changes") {
    Fixture f;
    GIANT_CHECK(f.run("create_terrain", {{"from", {0, 0}}, {"to", {127, 63}}, {"samples", 16}, {"height", 1}}).ok);
    const Json thin = {{"nodes",
                        {{{"id", "in"}, {"op", "input"}, {"index", 0}},
                         {{"id", "k"}, {"op", "keep"}, {"inputs", {"in"}}, {"share", 0.5}},
                         {{"id", "i"}, {"op", "items"}, {"inputs", {"k"}}, {"items", {1}}}}}};
    ai::CommandResult r = f.run("set_scatter_subgraph", {{"name", "thin"}, {"graph", thin}});
    GIANT_CHECK(r.ok && r.value["graph"]["nodes"].size() == 3 && r.value["used_by"].empty());
    // Refused: a paint node, an unknown graph run, changing a graph not there without one.
    Json painted = thin;
    painted["nodes"].push_back({{"id", "p"}, {"op", "paint"}});
    GIANT_CHECK(!f.run("set_scatter_subgraph", {{"name", "thin"}, {"graph", painted}}).ok);
    GIANT_CHECK(!f.run("set_scatter_subgraph", {{"name", "x"}, {"graph", {{"nodes", {{{"id", "c"}, {"op", "subgraph"}, {"subgraph", "nope"}}}}}}}).ok);
    GIANT_CHECK(!f.run("set_scatter_subgraph", {{"name", "y"}, {"new_name", "z"}}).ok);
    // A layer running it, and the same graph flattened by hand.
    const Json items = {{{"shape", "sphere"}}, {{"shape", "cube"}}};
    const Json calling = {{"nodes", {{{"id", "s"}, {"op", "sample"}, {"spacing", 2}},
                                     {{"id", "a"}, {"op", "subgraph"}, {"subgraph", "thin"}, {"inputs", {"s"}}}}}};
    const Json by_hand = {{"nodes", {{{"id", "s"}, {"op", "sample"}, {"spacing", 2}},
                                     {{"id", "a/in"}, {"op", "merge"}, {"inputs", {"s"}}},
                                     {{"id", "a/k"}, {"op", "keep"}, {"inputs", {"a/in"}}, {"share", 0.5}},
                                     {{"id", "a/i"}, {"op", "items"}, {"inputs", {"a/k"}}, {"items", {1}}},
                                     {{"id", "a"}, {"op", "merge"}, {"inputs", {"a/i"}}}}}};
    GIANT_CHECK(f.run("add_scatter_layer", {{"name", "runs"}, {"items", items}, {"graph", calling}}).ok);
    GIANT_CHECK(f.run("add_scatter_layer", {{"name", "flat"}, {"items", items}, {"graph", by_hand}, {"visible", false}}).ok);
    // (A layer with one item runs it with an item it has not: refused.)
    GIANT_CHECK(!f.run("add_scatter_layer", {{"name", "one"}, {"items", {{{"shape", "sphere"}}}}, {"graph", calling}}).ok);
    const auto all_points = [&](usize layer) {
        f.scatter.finish(f.state.scene, f.state.scene.terrain.take_changes());
        std::vector<world::ScatterPoint> out;
        for (const CellCoord c : f.scatter.cells()) {
            for (const world::ScatterPoint& p : f.scatter.find(c)->points) {
                if (p.layer == layer) out.push_back(p);
            }
        }
        return out;
    };
    const std::vector<world::ScatterPoint> placed = all_points(0);
    GIANT_CHECK(placed.size() > 800);
    for (const world::ScatterPoint& p : placed) GIANT_CHECK(p.item == 1);
    GIANT_CHECK(f.run("set_scatter_layer", {{"name", "flat"}, {"visible", true}}).ok);
    GIANT_CHECK(f.run("set_scatter_layer", {{"name", "runs"}, {"visible", false}}).ok);
    const std::vector<world::ScatterPoint> flat_points = all_points(1);
    GIANT_CHECK(flat_points.size() == placed.size());
    for (usize k = 0; k < std::min(placed.size(), flat_points.size()); k += 97) {
        GIANT_CHECK(placed[k].transform == flat_points[k].transform && placed[k].item == flat_points[k].item);
    }
    GIANT_CHECK(f.run("set_scatter_layer", {{"name", "runs"}, {"visible", true}}).ok);
    GIANT_CHECK(f.run("set_scatter_layer", {{"name", "flat"}, {"visible", false}}).ok);
    GIANT_CHECK(all_points(0).size() == placed.size());
    // Used: removing and renaming are refused, and get_scatter_subgraphs says by whom.
    GIANT_CHECK(!f.run("set_scatter_subgraph", {{"name", "thin"}, {"graph", nullptr}}).ok);
    GIANT_CHECK(!f.run("set_scatter_subgraph", {{"name", "thin"}, {"new_name", "thinner"}}).ok);
    r = f.run("get_scatter_subgraphs");
    GIANT_CHECK(r.ok && r.value["graphs"].size() == 1 && r.value["graphs"][0]["used_by"][0] == "layer \"runs\"");
    // Changed in the library: the layer running it is placed again; a change breaking it is refused.
    Json fewer = thin;
    fewer["nodes"][1]["share"] = 0.25;
    const u64 placed_before = f.scatter.stats().placed;
    GIANT_CHECK(f.run("set_scatter_subgraph", {{"name", "thin"}, {"graph", fewer}}).ok);
    const usize thinned = all_points(0).size();
    GIANT_CHECK(thinned < placed.size() * 2 / 3 && thinned > placed.size() / 3);
    GIANT_CHECK(f.scatter.stats().placed > placed_before);
    Json item_five = thin;
    item_five["nodes"][2]["items"] = {5};
    GIANT_CHECK(!f.run("set_scatter_subgraph", {{"name", "thin"}, {"graph", item_five}}).ok);
    // Undone: the first graph and its points again; redone: the change.
    GIANT_CHECK(f.run("undo").ok && f.state.scene.scatter_graphs[0].graph.nodes[1].share == 0.5f);
    GIANT_CHECK(all_points(0).size() == placed.size());
    GIANT_CHECK(f.run("redo").ok && all_points(0).size() == thinned);
    // Saved with the scene and read back.
    world::Scene loaded;
    GIANT_CHECK(!world::load_scene(world::save_scene(f.state.scene), loaded).has_value());
    GIANT_CHECK(loaded.scatter_graphs == f.state.scene.scatter_graphs && loaded.scatter == f.state.scene.scatter);
    // Unused: removed (and undone).
    GIANT_CHECK(f.run("remove_scatter_layer", {{"name", "runs"}}).ok);
    GIANT_CHECK(f.run("set_scatter_subgraph", {{"name", "thin"}, {"new_name", "thinner"}}).ok);
    GIANT_CHECK(f.run("set_scatter_subgraph", {{"name", "thinner"}, {"graph", nullptr}}).ok && f.state.scene.scatter_graphs.empty());
    GIANT_CHECK(f.run("undo").ok && f.state.scene.scatter_graphs.size() == 1 && f.state.scene.scatter_graphs[0].name == "thinner");
}

GIANT_TEST("add_scatter_biome: each preset adds valid layers running shared library graphs, placed on the ground; undone whole") {
    const Json tree = {{{"shape", "cube"}, {"scale", {1, 3}}, {"tree", {{"trunk_radius", 0.3}, {"height", 8}}}}};
    const Json shape = {{{"shape", "sphere"}, {"scale", {0.3, 0.6}}}};
    const Json blade = {{{"shape", "plane"}, {"scale", {0.2, 0.4}}}};
    for (const char* preset : {"forest", "meadow", "riverbank", "rocky_slope"}) {
        Fixture f;
        GIANT_CHECK(f.run("create_terrain", {{"from", {0, 0}}, {"to", {255, 255}}, {"samples", 16}, {"height", 1}}).ok);
        if (std::string(preset) == "riverbank") { // (its layers keep to the water)
            world::Water lake;
            lake.name = "pond";
            lake.level = 1.5f;
            lake.outline = {{60.0, 60.0}, {200.0, 60.0}, {200.0, 200.0}, {60.0, 200.0}};
            f.state.scene.water.push_back(lake);
        }
        Json items = {{"trees", tree}, {"bushes", shape}, {"rocks", shape}, {"grass", blade}, {"flowers", blade}};
        if (std::string(preset) == "riverbank") items["reeds"] = blade;
        if (std::string(preset) == "rocky_slope") items.erase("rocks"); // (on flat ground its rocks find none)
        ai::CommandResult r = f.run("add_scatter_biome", {{"preset", preset}, {"items", items}});
        GIANT_CHECK(r.ok && r.value["layers"].size() == items.size() && !r.value["graphs_added"].empty());
        if (!r.ok) continue;
        const world::Scene& scene = f.state.scene;
        GIANT_CHECK(!world::check_scatter_layers(scene.scatter, scene.scatter_graphs).has_value());
        GIANT_CHECK(!world::check_scatter_subgraphs(scene.scatter_graphs).has_value());
        bool shared = false;
        for (const world::ScatterLayer& l : scene.scatter) {
            GIANT_CHECK(l.name.starts_with(std::string(preset) + "_"));
            GIANT_CHECK(!world::check_scatter_layer(l, scene.scatter_graphs).has_value());
            if (l.name.ends_with("_grass") || l.name.ends_with("_flowers")) GIANT_CHECK(l.dense);
            shared = shared || (l.graph && world::has_subgraph_nodes(*l.graph));
        }
        GIANT_CHECK(shared);
        f.scatter.camera = {128.0, 0.0, 128.0};
        f.scatter.finish(f.state.scene, f.state.scene.terrain.take_changes());
        const u64 points = f.run("get_scatter").value["points"].get<u64>();
        GIANT_CHECK(points > 100);
        // Undone: every layer and graph it added goes.
        GIANT_CHECK(f.run("undo").ok && scene.scatter.empty() && scene.scatter_graphs.empty());
        GIANT_CHECK(f.run("redo").ok && scene.scatter.size() == items.size());
        // Again with the same prefix: refused; another prefix shares the library graphs already there.
        GIANT_CHECK(!f.run("add_scatter_biome", {{"preset", preset}, {"items", items}}).ok);
        const usize graphs = scene.scatter_graphs.size();
        r = f.run("add_scatter_biome", {{"preset", preset}, {"prefix", "more"}, {"items", {{"bushes", shape}}}});
        GIANT_CHECK(r.ok && r.value["layers"].size() == 1 && r.value["graphs_added"].empty() && scene.scatter_graphs.size() == graphs);
    }
    Fixture f;
    // Roles left out drop their layers (and the nodes keeping clear of them); a role a preset has not is refused.
    ai::CommandResult r = f.run("add_scatter_biome", {{"preset", "forest"}, {"items", {{"bushes", shape}}}});
    GIANT_CHECK(r.ok && r.value["layers"].size() == 1 && f.state.scene.scatter.size() == 1);
    for (const world::ScatterNode& n : f.state.scene.scatter[0].graph->nodes) GIANT_CHECK(n.op != world::ScatterOp::avoid_layer);
    GIANT_CHECK(!f.run("add_scatter_biome", {{"preset", "forest"}, {"prefix", "b"}, {"items", {{"reeds", blade}}}}).ok);
    GIANT_CHECK(!f.run("add_scatter_biome", {{"preset", "forest"}, {"prefix", "b"}, {"items", {{"cacti", blade}}}}).ok);
    GIANT_CHECK(!f.run("add_scatter_biome", {{"preset", "desert"}, {"items", {{"trees", tree}}}}).ok);
    GIANT_CHECK(!f.run("add_scatter_biome", {{"preset", "meadow"}, {"items", Json::object()}}).ok);
    // A tree in a dense role is refused (dense layers draw meshes and shapes only).
    GIANT_CHECK(!f.run("add_scatter_biome", {{"preset", "meadow"}, {"items", {{"grass", tree}}}}).ok);
    GIANT_CHECK(f.state.scene.scatter.size() == 1);
}

namespace {

// Ground over cells 0..3 x 0..3 (256 m square) rising along x as 0.003 x^2: flat at x = 0, 45 degrees
// at x = 167, 57 degrees at x = 255; low and flat ground under a pond at x < 26.
void ramp(world::Scene& scene) {
    Terrain& t = scene.terrain;
    t.set_samples(16);
    const double step = t.spacing();
    for (i32 cz = 0; cz < 4; ++cz) {
        for (i32 cx = 0; cx < 4; ++cx) {
            Terrain::Heights h(256);
            for (u32 j = 0; j < 16; ++j) {
                for (u32 i = 0; i < 16; ++i) {
                    const double x = cx * 64.0 + i * step;
                    h[j * 16 + i] = static_cast<float>(0.003 * x * x);
                }
            }
            t.set({cx, cz}, std::move(h));
        }
    }
}

world::Water pond(float level, std::vector<world::WaterPoint> outline) {
    world::Water w;
    w.name = "pond";
    w.kind = world::WaterKind::lake;
    w.level = level;
    w.outline = std::move(outline);
    return w;
}

// Every placement of the scene's layer named `name` (none: of every layer), by cell.
std::map<CellCoord, std::vector<world::ScatterPoint>, bool (*)(const CellCoord&, const CellCoord&)>
placed_by_cell(const ScatterPlacer& p, const world::Scene& scene, const std::string& name = {}) {
    std::map<CellCoord, std::vector<world::ScatterPoint>, bool (*)(const CellCoord&, const CellCoord&)> out(
        [](const CellCoord& a, const CellCoord& b) { return a.x != b.x ? a.x < b.x : a.z < b.z; });
    for (const CellCoord c : p.cells()) {
        const ScatterPlacer::Cell* cell = p.find(c);
        for (const world::ScatterPoint& q : cell->points) {
            if (name.empty() || (*cell->layers)[q.layer].name == name) out[c].push_back(q);
        }
    }
    (void)scene;
    return out;
}
std::vector<world::ScatterPoint> placed_of(const ScatterPlacer& p, const world::Scene& scene, const std::string& name) {
    std::vector<world::ScatterPoint> out;
    for (const auto& [c, points] : placed_by_cell(p, scene, name)) out.insert(out.end(), points.begin(), points.end());
    return out;
}
double nearest(const std::vector<world::ScatterPoint>& a, const std::vector<world::ScatterPoint>& b, bool same_set) {
    double best = 1e30;
    for (usize i = 0; i < a.size(); ++i) {
        for (usize j = same_set ? i + 1 : 0; j < b.size(); ++j) {
            best = std::min(best, std::hypot(a[i].transform.position.x - b[j].transform.position.x,
                                             a[i].transform.position.z - b[j].transform.position.z));
        }
    }
    return best;
}

const Json k_tree = {{{"shape", "cube"}, {"scale", {1, 3}}, {"tree", {{"trunk_radius", 0.3}, {"height", 8}}}}};
const Json k_shape = {{{"shape", "sphere"}, {"scale", {0.3, 0.6}}}};
const Json k_blade = {{{"shape", "plane"}, {"scale", {0.2, 0.4}}}};

Json all_roles(const std::string& preset) {
    Json items = {{"trees", k_tree}, {"bushes", k_shape}, {"rocks", k_shape}, {"grass", k_blade}, {"flowers", k_blade}};
    if (preset == "riverbank") items["reeds"] = k_blade;
    return items;
}

} // namespace

GIANT_TEST("scatter subgraphs: avoid_layer in a library graph keeps clear, follows a rename (undo, redo); removing its layer is refused naming the graph") {
    Fixture f;
    GIANT_CHECK(f.run("create_terrain", {{"from", {0, 0}}, {"to", {127, 63}}, {"samples", 16}, {"height", 1}}).ok);
    GIANT_CHECK(f.run("add_scatter_layer", {{"name", "trees"}, {"items", k_shape}, {"spacing", 10}}).ok);
    const Json clear = {{"nodes", {{{"id", "in"}, {"op", "input"}, {"index", 0}},
                                   {{"id", "a"}, {"op", "avoid_layer"}, {"inputs", {"in"}}, {"layer", "trees"}, {"distance", 3}}}}};
    GIANT_CHECK(f.run("set_scatter_subgraph", {{"name", "clear"}, {"graph", clear}}).ok);
    const Json calling = {{"nodes", {{{"id", "s"}, {"op", "sample"}, {"spacing", 1}},
                                     {{"id", "c"}, {"op", "subgraph"}, {"subgraph", "clear"}, {"inputs", {"s"}}}}}};
    GIANT_CHECK(f.run("add_scatter_layer", {{"name", "grass"}, {"items", k_shape}, {"graph", calling}}).ok);
    f.scatter.finish(f.state.scene, f.state.scene.terrain.take_changes());
    const std::vector<world::ScatterPoint> trees = placed_of(f.scatter, f.state.scene, "trees");
    const std::vector<world::ScatterPoint> grass = placed_of(f.scatter, f.state.scene, "grass");
    GIANT_CHECK(trees.size() > 50 && grass.size() > 4000 && grass.size() < 128 * 64);
    GIANT_CHECK(nearest(trees, grass, false) >= 3.0);
    // Renamed: the library graph's node follows, in one undo step.
    const auto node_layer = [&] { return f.state.scene.scatter_graphs[0].graph.nodes[1].layer; };
    GIANT_CHECK(f.run("set_scatter_layer", {{"name", "trees"}, {"new_name", "oaks"}}).ok);
    GIANT_CHECK(node_layer() == "oaks" && f.state.scene.scatter[0].name == "oaks");
    GIANT_CHECK(!world::check_scatter_layers(f.state.scene.scatter, f.state.scene.scatter_graphs).has_value());
    GIANT_CHECK(f.run("undo").ok && node_layer() == "trees" && f.state.scene.scatter[0].name == "trees");
    GIANT_CHECK(f.run("redo").ok && node_layer() == "oaks" && f.state.scene.scatter[0].name == "oaks");
    f.scatter.finish(f.state.scene, f.state.scene.terrain.take_changes());
    GIANT_CHECK(placed_of(f.scatter, f.state.scene, "grass").size() == grass.size());
    // Removing the layer the graph keeps clear of: refused, naming the graph and its node.
    const ai::CommandResult r = f.run("remove_scatter_layer", {{"name", "oaks"}});
    GIANT_CHECK(!r.ok && r.error.find("library graph \"clear\"") != std::string::npos &&
                r.error.find("layer \"grass\"") != std::string::npos);
    // set_scatter_subgraph: removing and renaming at once is refused.
    GIANT_CHECK(f.run("remove_scatter_layer", {{"name", "grass"}}).ok);
    const ai::CommandResult both = f.run("set_scatter_subgraph", {{"name", "clear"}, {"graph", nullptr}, {"new_name", "x"}});
    GIANT_CHECK(!both.ok && both.error.find("one or the other") != std::string::npos);
    GIANT_CHECK(f.run("remove_scatter_layer", {{"name", "oaks"}}).ok);
}

GIANT_TEST("add_scatter_biome: rocky_slope places rocks on a slope; every preset stays within its instance budget a cell") {
    // The presets' budget: half a million instances within the placer's 2 km (about 3070 cells), so
    // about 160 a cell on average, the biome's layers together; at most 300 in the densest cell (a pond's shore of reeds).
    constexpr double k_mean_budget = 160.0;
    constexpr usize k_cell_budget = 300;
    for (const char* preset : {"forest", "meadow", "riverbank", "rocky_slope"}) {
        Fixture f;
        ramp(f.state.scene);
        f.state.scene.water.push_back(pond(2.0f, {{0.0, 40.0}, {26.0, 40.0}, {26.0, 216.0}, {0.0, 216.0}}));
        const ai::CommandResult r = f.run("add_scatter_biome", {{"preset", preset}, {"items", all_roles(preset)}});
        GIANT_CHECK(r.ok);
        f.scatter.camera = {128.0, 0.0, 128.0};
        f.scatter.finish(f.state.scene, f.state.scene.terrain.take_changes());
        usize most = 0, all = 0;
        for (const auto& [c, points] : placed_by_cell(f.scatter, f.state.scene)) {
            most = std::max(most, points.size());
            all += points.size();
        }
        const double mean = static_cast<double>(all) / 16.0; // (the ramp's cells)
        GIANT_CHECK(all > 100);
        GIANT_CHECK(mean <= k_mean_budget && most <= k_cell_budget);
        if (std::string(preset) == "rocky_slope") {
            const std::vector<world::ScatterPoint> rocks = placed_of(f.scatter, f.state.scene, "rocky_slope_rocks");
            GIANT_CHECK(rocks.size() > 100);
            for (const world::ScatterPoint& q : rocks) GIANT_CHECK(q.transform.position.x > 45.0); // (18 degrees: x past 54 m)
        }
    }
}

GIANT_TEST("add_scatter_biome: trees kept apart, bushes clear of trees, reeds on the shore, grass and flowers out of the lake") {
    for (const char* preset : {"forest", "meadow", "riverbank", "rocky_slope"}) {
        Fixture f;
        ramp(f.state.scene);
        f.state.scene.water.push_back(pond(2.0f, {{0.0, 40.0}, {26.0, 40.0}, {26.0, 216.0}, {0.0, 216.0}}));
        GIANT_CHECK(f.run("add_scatter_biome", {{"preset", preset}, {"items", all_roles(preset)}}).ok);
        f.scatter.camera = {128.0, 0.0, 128.0};
        f.scatter.finish(f.state.scene, f.state.scene.terrain.take_changes());
        const std::string p = preset;
        const std::vector<world::ScatterPoint> trees = placed_of(f.scatter, f.state.scene, p + "_trees");
        const std::vector<world::ScatterPoint> bushes = placed_of(f.scatter, f.state.scene, p + "_bushes");
        GIANT_CHECK(!trees.empty() && !bushes.empty());
        // Trees: at least their prune distance apart where they have one (forest 4 m, riverbank 5, rocky_slope 6).
        const double apart = p == "forest" ? 4.0 : p == "riverbank" ? 5.0 : p == "rocky_slope" ? 6.0 : 0.0;
        GIANT_CHECK(nearest(trees, trees, true) >= apart - 1e-6);
        // Bushes: their distance from trees (forest 2.5 m, meadow 4, riverbank 2.5).
        const double clear = p == "meadow" ? 4.0 : p == "rocky_slope" ? 0.0 : 2.5;
        GIANT_CHECK(nearest(trees, bushes, false) >= clear - 1e-6);
        // Grass and flowers kept out of the pond by their mask, not by a height (rivers and higher lakes too).
        for (const world::ScatterLayer& l : f.state.scene.scatter) {
            if (l.dense) GIANT_CHECK(l.keep_out_of_water && l.height_min == -world::k_max_terrain_height);
        }
        {
            const world::DenseMask mask = world::dense_mask(f.state.scene.scatter, f.state.scene.water);
            GIANT_CHECK(!mask.rules.empty() && mask.water().size() == 1);
            const std::vector<u16> texels = world::dense_mask_tile(mask, f.state.scene.terrain, {0, 1});
            const auto at = [&](double x, double z) {
                const auto i = static_cast<usize>(x / 64.0 * world::k_dense_mask_side);
                const auto j = static_cast<usize>((z - 64.0) / 64.0 * world::k_dense_mask_side);
                return texels[j * world::k_dense_mask_side + i];
            };
            GIANT_CHECK(at(10.0, 100.0) == 0);     // in the pond (ground under its level): none
            GIANT_CHECK(at(50.0, 100.0) != 0);     // beside it, on the ramp over the water
        }
        // Nothing placed per cell in the pond (but reeds and shore stones, at its edge).
        for (const world::ScatterLayer& l : f.state.scene.scatter) {
            if (l.dense || l.name.ends_with("_reeds") || l.name == "riverbank_rocks") continue;
            for (const world::ScatterPoint& q : placed_of(f.scatter, f.state.scene, l.name)) {
                const double x = q.transform.position.x, z = q.transform.position.z;
                GIANT_CHECK(!(x < 25.0 && z > 41.0 && z < 215.0));
            }
        }
        if (p != "riverbank") continue;
        // Reeds: all within the shore band, a metre or so either side of the pond's edge.
        const std::vector<world::ScatterPoint> reeds = placed_of(f.scatter, f.state.scene, "riverbank_reeds");
        GIANT_CHECK(reeds.size() > 100);
        for (const world::ScatterPoint& q : reeds) {
            const double x = q.transform.position.x, z = q.transform.position.z;
            const double dx = std::max({0.0 - x, x - 26.0, 0.0}), dz = std::max({40.0 - z, z - 216.0, 0.0});
            const double outside = std::hypot(dx, dz);
            const double inside = std::min({x - 0.0, 26.0 - x, z - 40.0, 216.0 - z});
            const double from_edge = outside > 0.0 ? outside : inside;
            GIANT_CHECK(from_edge <= 1.2);
        }
    }
    // With no lake or sea, dense layers grow anywhere.
    Fixture f;
    ramp(f.state.scene);
    GIANT_CHECK(f.run("add_scatter_biome", {{"preset", "meadow"}, {"items", all_roles("meadow")}}).ok);
    for (const world::ScatterLayer& l : f.state.scene.scatter) {
        if (l.dense) GIANT_CHECK(l.height_min == -world::k_max_terrain_height && l.keep_out_of_water);
    }
    // (Only kept out of water, with none: not masked at all, so no mask is made for them.)
    GIANT_CHECK(world::dense_mask(f.state.scene.scatter, f.state.scene.water).empty());
    for (const world::ScatterLayer& l : f.state.scene.scatter) GIANT_CHECK(!world::dense_layer_masked(l, false));
}

GIANT_TEST("add_scatter_biome: area and outline hold its graph layers' points; too many dense items refused") {
    Fixture f;
    GIANT_CHECK(f.run("create_terrain", {{"from", {0, 0}}, {"to", {255, 255}}, {"samples", 16}, {"height", 1}}).ok);
    ai::CommandResult r = f.run("add_scatter_biome", {{"preset", "forest"}, {"items", all_roles("forest")},
                                                       {"area", {{"from", {100, 20}}, {"to", {10, 120}}}},
                                                       {"outline", {{0, 0}, {200, 0}, {0, 200}}}});
    GIANT_CHECK(r.ok);
    f.scatter.camera = {128.0, 0.0, 128.0};
    f.scatter.finish(f.state.scene, f.state.scene.terrain.take_changes());
    usize placed = 0;
    for (const world::ScatterLayer& l : f.state.scene.scatter) {
        if (l.dense) {
            GIANT_CHECK(l.area && l.area->from_x == 10.0 && l.outline.size() == 3 && !l.graph); // (held by their mask)
            continue;
        }
        for (const world::ScatterPoint& q : placed_of(f.scatter, f.state.scene, l.name)) {
            const double x = q.transform.position.x, z = q.transform.position.z;
            GIANT_CHECK(x >= 10.0 && x <= 100.0 && z >= 20.0 && z <= 120.0 && x + z <= 200.0);
            ++placed;
        }
    }
    GIANT_CHECK(placed > 100);
    // A bad outline is refused.
    GIANT_CHECK(!f.run("add_scatter_biome", {{"preset", "meadow"}, {"items", {{"trees", k_tree}}}, {"outline", {{0, 0}, {1, 1}}}}).ok);
    // Dense items: 16 over all dense layers. The forest's two dense layers hold 2; 15 more refused.
    Json many = Json::array();
    for (int k = 0; k < 15; ++k) many.push_back({{"shape", "plane"}});
    r = f.run("add_scatter_biome", {{"preset", "meadow"}, {"items", {{"grass", many}}}});
    GIANT_CHECK(!r.ok && r.error.find("16") != std::string::npos);
    many.erase(many.size() - 1);
    GIANT_CHECK(f.run("add_scatter_biome", {{"preset", "meadow"}, {"items", {{"grass", many}}}}).ok);
}

GIANT_TEST("scatter subgraphs: placements are the same from fresh placers and after saving and loading the scene") {
    Fixture f;
    ramp(f.state.scene);
    f.state.scene.water.push_back(pond(2.0f, {{0.0, 40.0}, {26.0, 40.0}, {26.0, 216.0}, {0.0, 216.0}}));
    GIANT_CHECK(f.run("add_scatter_biome", {{"preset", "forest"}, {"items", all_roles("forest")}}).ok);
    GIANT_CHECK(f.run("add_scatter_biome", {{"preset", "riverbank"}, {"prefix", "rb"},
                                            {"items", {{"reeds", k_blade}, {"rocks", k_shape}}}}).ok);
    f.scatter.camera = {128.0, 0.0, 128.0};
    f.scatter.finish(f.state.scene, f.state.scene.terrain.take_changes());
    const auto first = placed_by_cell(f.scatter, f.state.scene);
    const auto same_as_first = [&](const world::Scene& scene) {
        ScatterPlacer fresh;
        fresh.camera = {128.0, 0.0, 128.0};
        world::Scene copy = scene; // (a copy's terrain is all changed)
        fresh.finish(copy, copy.terrain.take_changes());
        const auto again = placed_by_cell(fresh, copy);
        if (again.size() != first.size()) return false;
        for (const auto& [c, points] : first) {
            const auto it = again.find(c);
            if (it == again.end() || it->second.size() != points.size()) return false;
            for (usize k = 0; k < points.size(); ++k) {
                const world::ScatterPoint &a = points[k], &b = it->second[k];
                if (a.layer != b.layer || a.item != b.item || !(a.transform == b.transform)) return false;
            }
        }
        return true;
    };
    GIANT_CHECK(first.size() == 16);
    GIANT_CHECK(same_as_first(f.state.scene));
    GIANT_CHECK(same_as_first(f.state.scene));
    world::Scene loaded;
    GIANT_CHECK(!world::load_scene(world::save_scene(f.state.scene), loaded).has_value());
    world::Scene reloaded = f.state.scene;
    reloaded.scatter = loaded.scatter;
    reloaded.scatter_graphs = loaded.scatter_graphs;
    reloaded.water = loaded.water;
    GIANT_CHECK(reloaded.scatter == f.state.scene.scatter && reloaded.scatter_graphs == f.state.scene.scatter_graphs);
    GIANT_CHECK(same_as_first(reloaded));
}

GIANT_TEST("brush_scatter: erasing a layer that runs a subgraph takes its points out there, placing only nearby cells again") {
    Fixture f;
    GIANT_CHECK(f.run("create_terrain", {{"from", {0, 0}}, {"to", {511, 63}}, {"samples", 16}, {"height", 1}}).ok);
    const Json thin = {{"nodes", {{{"id", "in"}, {"op", "input"}, {"index", 0}},
                                  {{"id", "k"}, {"op", "keep"}, {"inputs", {"in"}}, {"share", 0.5}}}}};
    GIANT_CHECK(f.run("set_scatter_subgraph", {{"name", "thin"}, {"graph", thin}}).ok);
    const Json calling = {{"nodes", {{{"id", "s"}, {"op", "sample"}, {"spacing", 1.5}},
                                     {{"id", "a"}, {"op", "subgraph"}, {"subgraph", "thin"}, {"inputs", {"s"}}}}}};
    GIANT_CHECK(f.run("add_scatter_layer", {{"name", "rocks"}, {"items", k_shape}, {"graph", calling}}).ok);
    f.scatter.camera = {256.0, 0.0, 32.0};
    const auto count = [&] {
        f.scatter.finish(f.state.scene, f.state.scene.terrain.take_changes());
        return f.run("get_scatter").value["points"].get<u64>();
    };
    const u64 all = count();
    GIANT_CHECK(all > 5000);
    const u64 placed = f.scatter.stats().placed;
    const world::ScatterPoint* const far_cell = f.scatter.find({7, 0})->points.data();
    const ai::CommandResult r =
        f.run("brush_scatter", {{"layer", "rocks"}, {"mode", "erase"}, {"points", {{80, 30}, {100, 30}}}, {"radius", 5}});
    GIANT_CHECK(r.ok && r.value["dabs_changed"].get<u64>() > 1);
    const u64 erased = count();
    GIANT_CHECK(erased < all && erased > all - 200);
    const u64 again = f.scatter.stats().placed - placed;
    GIANT_CHECK(again >= 1 && again <= 4);
    GIANT_CHECK(f.scatter.find({7, 0})->points.data() == far_cell);
    for (const world::ScatterPoint& q : f.scatter.find({1, 0})->points) {
        const double x = q.transform.position.x, z = q.transform.position.z;
        GIANT_CHECK(!(x >= 80.0 && x <= 100.0 && std::fabs(z - 30.0) < 4.9));
    }
    GIANT_CHECK(f.run("undo").ok && count() == all);
}

GIANT_TEST("scatter placer: a layer edited draws again only the cells its points are in; a slider dragged ends drawing the last") {
    world::Scene scene;
    flat(scene.terrain, 0, 0, 3, 3);
    scene.scatter.push_back(stones());
    world::ScatterLayer rocks = stones(16.0f);
    rocks.name = "rocks";
    rocks.area = world::ScatterArea{128.0, 0.0, 256.0, 256.0}; // cells x 2 and 3 only
    scene.scatter.push_back(rocks);
    ScatterPlacer p;
    place(p, scene);
    GIANT_CHECK(p.stats().cells == 16 && p.take_changed().size() == 16 && p.stats().unchanged == 0);
    const ScatterPlacer::Cell* before = p.find({0, 0});
    const u64 serial = before == nullptr ? 0 : before->serial;
    // Rocks thinned: every cell is placed again (on the workers), but only the 8 holding rocks change.
    scene.scatter[1].density = 0.5f;
    place(p, scene);
    std::vector<CellCoord> changed = p.take_changed();
    GIANT_CHECK(p.stats().placed == 32 && p.stats().unchanged == 8);
    GIANT_CHECK(changed.size() == 8);
    for (const CellCoord c : changed) GIANT_CHECK(c.x >= 2);
    // The cells left alone keep their placement (same serial), with the new layer list.
    const ScatterPlacer::Cell* after = p.find({0, 0});
    GIANT_CHECK(after != nullptr && after->serial == serial && after->layers != nullptr && (*after->layers)[1].density == 0.5f);
    // A slider dragged: placements started frame after frame; those overtaken are thrown away unswapped
    // and the last one drawn.
    ScatterPlacer q;
    q.cells_in_flight = 64;
    place(q, scene);
    q.take_changed();
    for (int f = 0; f < 6; ++f) {
        scene.scatter[0].density = 0.4f + 0.1f * static_cast<float>(f);
        q.update(scene, {});
    }
    place(q, scene);
    GIANT_CHECK(q.stats().building == 0);
    std::vector<world::ScatterPoint> expected;
    world::scatter_cell(scene.scatter, 0, scene.terrain, {1, 1}, expected);
    usize stones_now = 0;
    if (const ScatterPlacer::Cell* c = q.find({1, 1})) {
        for (const world::ScatterPoint& pt : c->points) stones_now += pt.layer == 0 ? 1u : 0u;
    }
    GIANT_CHECK(stones_now == expected.size());
}

GIANT_TEST("scatter placer: a layer's draw distance keeps it to the cells near the camera; moving brings it along") {
    world::Scene scene;
    flat(scene.terrain, 0, 0, 3, 3);
    scene.scatter.push_back(stones());
    world::ScatterLayer pebbles = stones(4.0f);
    pebbles.name = "pebbles";
    pebbles.draw_distance = 100.0f;
    scene.scatter.push_back(pebbles);
    // Saved and checked.
    world::Scene back;
    GIANT_CHECK(!world::load_scene(world::save_scene(scene), back).has_value() && back.scatter[1].draw_distance == 100.0f);
    world::ScatterLayer bad = pebbles;
    bad.draw_distance = 10.0f;
    GIANT_CHECK(world::check_scatter_layer(bad, {}).has_value());
    bad.draw_distance = 100.0f;
    bad.dense = true;
    GIANT_CHECK(world::check_scatter_layer(bad, {}).has_value());
    const auto pebbles_in = [](const ScatterPlacer& p, CellCoord c) {
        usize n = 0;
        if (const ScatterPlacer::Cell* cell = p.find(c)) {
            for (const world::ScatterPoint& pt : cell->points) n += pt.layer == 1 ? 1u : 0u;
        }
        return n;
    };
    ScatterPlacer p;
    p.camera = {32.0, 0.0, 32.0};
    place(p, scene);
    GIANT_CHECK(pebbles_in(p, {0, 0}) > 0 && pebbles_in(p, {1, 0}) > 0 && pebbles_in(p, {1, 1}) > 0);
    GIANT_CHECK(pebbles_in(p, {2, 0}) == 0 && pebbles_in(p, {3, 3}) == 0 && points_in(p, {3, 3}) > 0); // (stones still)
    p.take_changed();
    // The camera crosses to the far side: pebbles there now, gone here; only cells crossing a distance change.
    p.camera = {224.0, 0.0, 32.0};
    place(p, scene);
    GIANT_CHECK(pebbles_in(p, {3, 0}) > 0 && pebbles_in(p, {2, 0}) > 0 && pebbles_in(p, {0, 0}) == 0);
    GIANT_CHECK(p.take_changed().size() < 16);
}

GIANT_TEST("add_scatter_biome: trailside lays stones, roots, sticks and pebbles just off a path's edges, none on it (a road, a narrow trail); they follow the path") {
    Fixture f;
    GIANT_CHECK(f.run("create_terrain", {{"from", {0, 0}}, {"to", {255, 127}}, {"samples", 16}, {"height", 1}}).ok);
    const Json trail = {{"kind", "path"}, {"surface", "trail"},
                        {"path", Json::array({Json{{"x", 10}, {"z", 60}, {"width", 4}}, Json{{"x", 240}, {"z", 60}, {"width", 4}}})}};
    GIANT_CHECK(f.run("set_ground_recipe", {{"steps", Json::array({trail})}}).ok);
    const Json items = {{"rocks", k_shape}, {"roots", k_shape}, {"sticks", k_shape}, {"pebbles", k_shape}};
    const ai::CommandResult r = f.run("add_scatter_biome", {{"preset", "trailside"}, {"items", items}});
    GIANT_CHECK(r.ok && r.value["layers"].size() == 4);
    GIANT_CHECK(!f.run("add_scatter_biome", {{"preset", "trailside"}, {"items", {{"trees", k_tree}}}}).ok); // (no such role)
    f.scatter.camera = {128.0, 0.0, 60.0};
    place(f.scatter, f.state.scene);
    const auto off_line = [](const world::ScatterPoint& q) { return std::abs(q.transform.position.z - 60.0); };
    const std::vector<world::ScatterPoint> rocks = placed_of(f.scatter, f.state.scene, "trailside_rocks");
    const std::vector<world::ScatterPoint> roots = placed_of(f.scatter, f.state.scene, "trailside_roots");
    const std::vector<world::ScatterPoint> sticks = placed_of(f.scatter, f.state.scene, "trailside_sticks");
    const std::vector<world::ScatterPoint> pebbles = placed_of(f.scatter, f.state.scene, "trailside_pebbles");
    GIANT_CHECK(rocks.size() > 20 && roots.size() > 20 && sticks.size() > 20 && pebbles.size() > 20);
    // The trail's edge is 2 m out: all past it, stones 0.5 m, roots 0.1, pebbles 0.25, sticks 1.2.
    for (const auto& q : rocks) GIANT_CHECK(off_line(q) > 2.4 && off_line(q) < 2.6);
    for (const auto& q : roots) GIANT_CHECK(off_line(q) > 2.0 && off_line(q) < 2.2);
    for (const auto& q : sticks) GIANT_CHECK(off_line(q) > 3.1 && off_line(q) < 3.3);
    for (const auto& q : pebbles) GIANT_CHECK(off_line(q) > 2.2 && off_line(q) < 2.3);
    // The trail moved: they move with it.
    Json moved = trail;
    moved["path"][0]["z"] = 90;
    moved["path"][1]["z"] = 90;
    GIANT_CHECK(f.run("set_ground_recipe", {{"steps", Json::array({moved})}}).ok);
    place(f.scatter, f.state.scene);
    const std::vector<world::ScatterPoint> after = placed_of(f.scatter, f.state.scene, "trailside_pebbles");
    GIANT_CHECK(after.size() > 20);
    for (const auto& q : after) GIANT_CHECK(std::abs(std::abs(q.transform.position.z - 90.0) - 2.25) < 0.05);
    // A road 10 m wide and a trail 0.6 m wide: nothing on either.
    Json road = trail;
    road["surface"] = "road";
    road["path"][1]["width"] = road["path"][0]["width"] = 10;
    Json narrow = trail;
    narrow["path"][0]["z"] = narrow["path"][1]["z"] = 100;
    narrow["path"][1]["width"] = narrow["path"][0]["width"] = 0.6;
    GIANT_CHECK(f.run("set_ground_recipe", {{"steps", Json::array({road, narrow})}}).ok);
    place(f.scatter, f.state.scene);
    usize any = 0;
    for (const char* layer : {"trailside_rocks", "trailside_roots", "trailside_sticks", "trailside_pebbles"}) {
        for (const auto& q : placed_of(f.scatter, f.state.scene, layer)) {
            ++any;
            const double z = q.transform.position.z;
            GIANT_CHECK(std::abs(z - 60.0) > 5.0 && std::abs(z - 100.0) > 0.3);
        }
    }
    GIANT_CHECK(any > 80);
}

GIANT_TEST("scatter crush: a deep dent crushes what lies in it (trees stand), a shallow one sinks it; clearing brings it back") {
    world::Scene scene;
    flat(scene.terrain, 0, 0, 3, 3, 0.0f);
    world::ScatterLayer rocks = stones(2.0f);
    rocks.items[0].scale_min = rocks.items[0].scale_max = 1.0f;
    world::ScatterLayer trees = stones(6.0f);
    trees.name = "trees";
    trees.items[0].tree = world::ScatterTree{};
    world::Kit hut;
    hut.name = "hut";
    hut.pieces = {world::KitPiece{}};
    scene.kits.push_back(hut);
    world::ScatterLayer huts = stones(6.0f);
    huts.name = "huts";
    huts.items[0].shape = world::Shape::kit;
    huts.items[0].kit = "hut";
    scene.scatter = {rocks, trees, huts};
    ScatterPlacer p;
    p.camera = {128.0, 0.0, 128.0};
    place(p, scene);
    const auto within = [&](const std::string& name, double r) {
        usize n = 0;
        for (const auto& q : placed_of(p, scene, name)) {
            n += std::hypot(q.transform.position.x - 128.0, q.transform.position.z - 128.0) < r ? 1u : 0u;
        }
        return n;
    };
    const usize rocks_near = within("stones", 5.0), trees_near = within("trees", 5.0), huts_near = within("huts", 5.0);
    GIANT_CHECK(rocks_near > 5 && trees_near > 0 && huts_near > 0);
    // A deep crater (2 m): what is in its bowl, crushed, but the trees.
    ScatterPlacer::Crusher crater;
    crater.dent.radius = 8.0;
    crater.dent.depth = 2.0f;
    crater.x = crater.z = 128.0;
    std::vector<CellCoord> changed;
    world::apply_dent(scene.terrain, crater.dent, crater.x, crater.z, changed);
    p.crush(std::span(&crater, 1));
    GIANT_CHECK(p.crushers() == 1);
    place(p, scene);
    GIANT_CHECK(within("stones", 5.0) == 0 && within("trees", 5.0) == trees_near && within("huts", 5.0) == huts_near);
    // Cleared (the ground put back): all there again.
    p.clear_crush();
    std::vector<CellCoord> back;
    crater.dent.depth = -2.0f; // (pressed out again)
    world::apply_dent(scene.terrain, crater.dent, crater.x, crater.z, back);
    place(p, scene);
    GIANT_CHECK(within("stones", 5.0) == rocks_near);
    // A shallow dent (10 cm): nothing crushed, each sits on the dented ground.
    ScatterPlacer::Crusher scuff;
    scuff.dent.radius = 8.0;
    scuff.dent.depth = 0.1f;
    scuff.x = scuff.z = 128.0;
    world::apply_dent(scene.terrain, scuff.dent, scuff.x, scuff.z, changed);
    p.crush(std::span(&scuff, 1));
    place(p, scene);
    GIANT_CHECK(within("stones", 5.0) == rocks_near);
    for (const auto& q : placed_of(p, scene, "stones")) {
        const double ground = scene.terrain.height_at(q.transform.position.x, q.transform.position.z).value_or(-9.0);
        GIANT_CHECK(std::abs(q.transform.position.y - ground) < 0.05);
    }
}

namespace {
// Every placement of the trailside layers, in a fixed order (by layer, then where).
std::vector<world::ScatterPoint> trailside(const ScatterPlacer& p, const world::Scene& scene) {
    std::vector<world::ScatterPoint> out;
    for (const char* layer : {"trailside_rocks", "trailside_roots", "trailside_sticks", "trailside_pebbles"}) {
        std::vector<world::ScatterPoint> of = placed_of(p, scene, layer);
        std::sort(of.begin(), of.end(), [](const world::ScatterPoint& a, const world::ScatterPoint& b) {
            return a.transform.position.x != b.transform.position.x ? a.transform.position.x < b.transform.position.x
                                                                    : a.transform.position.z < b.transform.position.z;
        });
        out.insert(out.end(), of.begin(), of.end());
    }
    return out;
}
// The wear drawn near the middle of the test ground, in a fixed order.
std::vector<render::Decal> wear_of(const world::Scene& scene) {
    RoadWear wear;
    wear.set_budgets(true);
    wear.update(scene.recipe, scene.terrain, {}, {}, false, 0, 0, DVec3{128.0, 0.0, 64.0});
    std::vector<render::Decal> out;
    for (i32 z = -1; z <= 3; ++z) {
        for (i32 x = -1; x <= 4; ++x) {
            if (const auto* d = wear.on({x, z})) out.insert(out.end(), d->begin(), d->end());
        }
    }
    std::sort(out.begin(), out.end(), [](const render::Decal& a, const render::Decal& b) {
        return a.position.x != b.position.x ? a.position.x < b.position.x : a.seed < b.seed;
    });
    return out;
}
// (Alike to a hair: a baked decal's turn is kept as an angle, so its box, fitted to the ground by
// its corners, may sit a few nanometres otherwise; `flat`: where it stands, not how high.)
bool same_wear(const std::vector<render::Decal>& a, const std::vector<render::Decal>& b, bool flat = false) {
    if (a.size() != b.size()) return false;
    for (usize i = 0; i < a.size(); ++i) {
        const Vec3 xa = rotate(a[i].rotation, Vec3{1.0f, 0.0f, 0.0f}), xb = rotate(b[i].rotation, Vec3{1.0f, 0.0f, 0.0f});
        const bool high = flat || (std::abs(a[i].position.y - b[i].position.y) < 1e-4 && std::abs(a[i].size.y - b[i].size.y) < 1e-4f);
        if (!(a[i].position.x == b[i].position.x && a[i].position.z == b[i].position.z && high && a[i].size.x == b[i].size.x &&
              a[i].size.z == b[i].size.z && a[i].seed == b[i].seed && a[i].shape == b[i].shape && a[i].depth == b[i].depth &&
              a[i].base_color == b[i].base_color && std::abs(xa.x - xb.x) < 1e-5f && std::abs(xa.z - xb.z) < 1e-5f)) {
            return false;
        }
    }
    return true;
}
// `flat`: where each stands, not how high (the ground under it may have changed).
bool same_points(const std::vector<world::ScatterPoint>& a, const std::vector<world::ScatterPoint>& b, bool flat = false) {
    if (a.size() != b.size()) return false;
    for (usize i = 0; i < a.size(); ++i) {
        const DVec3 &p = a[i].transform.position, &q = b[i].transform.position;
        if (!(a[i].item == b[i].item && p.x == q.x && p.z == q.z && (flat || p.y == q.y) && a[i].transform.scale == b[i].transform.scale)) {
            return false;
        }
    }
    return true;
}
} // namespace

GIANT_TEST("bake_path: a trail baked whole looks the same, stays as it was when the rules change or the trail moves, and unbakes") {
    Fixture f;
    GIANT_CHECK(f.run("create_terrain", {{"from", {0, 0}}, {"to", {255, 127}}, {"samples", 16}, {"height", 1}}).ok);
    const Json trail = {{"kind", "path"}, {"name", "lane"}, {"surface", "trail"}, {"wear", 1.0},
                        {"path", Json::array({Json{{"x", 10}, {"z", 60}, {"width", 4}}, Json{{"x", 240}, {"z", 60}, {"width", 4}}})}};
    GIANT_CHECK(f.run("set_ground_recipe", {{"steps", Json::array({trail})}}).ok);
    const Json items = {{"rocks", k_shape}, {"roots", k_shape}, {"sticks", k_shape}, {"pebbles", k_shape}};
    GIANT_CHECK(f.run("add_scatter_biome", {{"preset", "trailside"}, {"items", items}}).ok);
    f.scatter.camera = {128.0, 0.0, 60.0};
    place(f.scatter, f.state.scene);
    const std::vector<world::ScatterPoint> things = trailside(f.scatter, f.state.scene);
    const std::vector<render::Decal> wear = wear_of(f.state.scene);
    GIANT_CHECK(things.size() > 80 && wear.size() > 10);
    // Baked whole: the same things and wear, now frozen in the step.
    const ai::CommandResult baked = f.run("bake_path", {{"name", "lane"}, {"mode", "whole"}});
    GIANT_CHECK(baked.ok);
    GIANT_CHECK(baked.value["items"].get<usize>() == things.size() && baked.value["decals"].get<usize>() == wear.size());
    GIANT_CHECK(f.state.scene.recipe.steps[0].baked.size() == 1);
    place(f.scatter, f.state.scene);
    GIANT_CHECK(same_points(trailside(f.scatter, f.state.scene), things));
    GIANT_CHECK(same_wear(wear_of(f.state.scene), wear));
    GIANT_CHECK(!f.run("bake_path", {{"step", 0}, {"mode", "whole"}}).ok); // (baked already)
    GIANT_CHECK(!f.run("bake_path", {{"step", 0}, {"mode", "next"}}).ok);  // (to its end)
    // Saved and opened again: the same.
    world::GroundRecipe back;
    GIANT_CHECK(!world::load_ground_recipe(world::save_ground_recipe(f.state.scene.recipe), back).has_value());
    GIANT_CHECK(back == f.state.scene.recipe);
    // The rules changed (less wear) and the trail moved 30 m: what was baked stays where it was.
    Json moved = f.run("get_ground_recipe").value["steps"][0];
    moved["wear"] = 0.2;
    moved["path"][0]["z"] = moved["path"][1]["z"] = 90;
    GIANT_CHECK(f.run("set_ground_recipe", {{"steps", Json::array({moved})}}).ok);
    GIANT_CHECK(f.state.scene.recipe.steps[0].baked.size() == 1); // (kept through the JSON)
    place(f.scatter, f.state.scene);
    // (Where they were: the old trail's dip filled in under them, they stand on the ground as it is now.)
    const std::vector<world::ScatterPoint> stayed = trailside(f.scatter, f.state.scene);
    GIANT_CHECK(same_points(stayed, things, true));
    for (const auto& q : stayed) {
        const double ground = f.state.scene.terrain.height_at(q.transform.position.x, q.transform.position.z).value_or(-9.0);
        GIANT_CHECK(std::abs(q.transform.position.y - ground) < 0.5);
    }
    GIANT_CHECK(same_wear(wear_of(f.state.scene), wear, true));
    // Unbaked: procedural again, along the trail where it is now, with its wear now.
    GIANT_CHECK(f.run("unbake_path", {{"name", "lane"}}).ok);
    GIANT_CHECK(!f.run("unbake_path", {{"name", "lane"}}).ok); // (nothing left)
    place(f.scatter, f.state.scene);
    const std::vector<world::ScatterPoint> now = trailside(f.scatter, f.state.scene);
    GIANT_CHECK(now.size() > 80);
    for (const auto& q : now) GIANT_CHECK(std::abs(q.transform.position.z - 90.0) < 5.0);
    const std::vector<render::Decal> worn = wear_of(f.state.scene);
    GIANT_CHECK(!worn.empty() && worn.size() < wear.size());
    for (const auto& d : worn) GIANT_CHECK(std::abs(d.position.z - 90.0) < 2.0);
    // Undone: baked again (where they were).
    GIANT_CHECK(f.commands.undo());
    place(f.scatter, f.state.scene);
    GIANT_CHECK(same_points(trailside(f.scatter, f.state.scene), things, true));
}

GIANT_TEST("bake_path: stretches, the next stretch and the gaps between; a baked stretch's things stand where only it was baked") {
    Fixture f;
    GIANT_CHECK(f.run("create_terrain", {{"from", {0, 0}}, {"to", {255, 127}}, {"samples", 16}, {"height", 1}}).ok);
    const Json road = {{"kind", "path"}, {"surface", "road"}, {"wear", 1.0},
                       {"path", Json::array({Json{{"x", 10}, {"z", 60}, {"width", 6}}, Json{{"x", 240}, {"z", 60}, {"width", 6}}})}};
    GIANT_CHECK(f.run("set_ground_recipe", {{"steps", Json::array({road})}}).ok);
    const Json items = {{"rocks", k_shape}, {"roots", k_shape}, {"sticks", k_shape}, {"pebbles", k_shape}};
    GIANT_CHECK(f.run("add_scatter_biome", {{"preset", "trailside"}, {"items", items}}).ok);
    f.scatter.camera = {128.0, 0.0, 60.0};
    place(f.scatter, f.state.scene);
    const std::vector<world::ScatterPoint> things = trailside(f.scatter, f.state.scene);
    const std::vector<render::Decal> wear = wear_of(f.state.scene);
    // The pebbles hidden while it is baked: theirs are frozen all the same, shown when they are.
    world::ScatterLayer* pebbles = nullptr;
    for (world::ScatterLayer& l : f.state.scene.scatter) {
        if (l.name == "trailside_pebbles") pebbles = &l;
    }
    GIANT_CHECK(pebbles != nullptr);
    pebbles->visible = false;
    GIANT_CHECK(f.run("bake_path", {{"step", 0}, {"from", 50}, {"to", 100}}).ok);
    pebbles->visible = true;
    ai::CommandResult next = f.run("bake_path", {{"step", 0}, {"mode", "next"}, {"length", 64}});
    GIANT_CHECK(next.ok && next.value["added"].size() == 1 && next.value["added"][0]["from"] == 100.0 &&
                next.value["added"][0]["to"] == 164.0);
    // Over both and past: only the gaps are added.
    const ai::CommandResult over = f.run("bake_path", {{"step", 0}, {"from", 0}, {"to", 200}});
    GIANT_CHECK(over.ok && over.value["added"].size() == 2 && over.value["added"][0]["to"] == 50.0 &&
                over.value["added"][1]["from"] == 164.0);
    GIANT_CHECK(f.state.scene.recipe.steps[0].baked.size() == 4);
    // Four stretches side by side: the same things and wear as never baked (none twice, none lost).
    place(f.scatter, f.state.scene);
    GIANT_CHECK(same_points(trailside(f.scatter, f.state.scene), things));
    GIANT_CHECK(same_wear(wear_of(f.state.scene), wear));
    // A stretch unbaked from the middle, the wear turned off: only it goes procedural (no wear there now).
    GIANT_CHECK(f.run("unbake_path", {{"step", 0}, {"from", 120}, {"to", 130}}).ok);
    GIANT_CHECK(f.state.scene.recipe.steps[0].baked.size() == 3);
    // Unbaking exactly a stretch leaves its neighbours (touching it end to end); a point takes its own.
    GIANT_CHECK(f.run("unbake_path", {{"step", 0}, {"from", 50}, {"to", 100}}).ok);
    GIANT_CHECK(f.state.scene.recipe.steps[0].baked.size() == 2 && f.state.scene.recipe.steps[0].baked[0].to == 50.0);
    GIANT_CHECK(f.commands.undo() && f.state.scene.recipe.steps[0].baked.size() == 3);
    GIANT_CHECK(f.run("unbake_path", {{"step", 0}, {"from", 60}, {"to", 60}}).ok);
    GIANT_CHECK(f.state.scene.recipe.steps[0].baked.size() == 2);
    GIANT_CHECK(f.commands.undo());
    Json off = f.run("get_ground_recipe").value["steps"][0];
    off["wear"] = 0;
    GIANT_CHECK(f.run("set_ground_recipe", {{"steps", Json::array({off})}}).ok);
    usize kept = 0;
    for (const render::Decal& d : wear_of(f.state.scene)) {
        const double along = d.position.x - 10.0;
        GIANT_CHECK(along < 100.0 + 1e-6 || along >= 164.0 - 3.0);
        ++kept;
    }
    GIANT_CHECK(kept > 0 && kept < wear.size());
    // Refused: no such step, a step that is not a path, both or neither named, an empty stretch.
    GIANT_CHECK(!f.run("bake_path", {{"step", 3}, {"mode", "whole"}}).ok);
    GIANT_CHECK(!f.run("bake_path", {{"mode", "whole"}}).ok);
    GIANT_CHECK(!f.run("bake_path", {{"step", 0}, {"name", "x"}, {"mode", "whole"}}).ok);
    GIANT_CHECK(!f.run("bake_path", {{"step", 0}, {"from", 500}, {"to", 600}}).ok);
    GIANT_CHECK(!f.run("bake_path", {{"step", 0}}).ok); // (a stretch takes from and to)
}

GIANT_TEST("crush_baked: a run's deep dents take away the baked things and wear in them (trees, kits spared); shallow ones nothing") {
    world::GroundRecipe recipe;
    world::RecipeStep road;
    road.kind = world::RecipeStepKind::path;
    road.surface = world::PathSurface::road;
    road.path = {{0.0, 0.0, 6.0f}, {100.0, 0.0, 6.0f}};
    world::BakedStretch b;
    b.from = 0.0;
    b.to = 100.0;
    b.layers = {"stones", "trees"};
    for (const double x : {20.0, 50.0, 51.0, 80.0}) {
        world::BakedItem it;
        it.x = x;
        it.z = 4.0;
        it.layer = 0;
        b.items.push_back(it);
    }
    world::BakedItem tree;
    tree.x = 50.0;
    tree.z = 4.5;
    tree.layer = 1;
    b.items.push_back(tree);
    for (const double x : {50.0, 80.0}) {
        world::BakedDecal d;
        d.x = x;
        d.z = 1.0;
        d.along = d.across = 1.0f;
        b.decals.push_back(d);
    }
    road.baked = std::vector<world::BakedStretch>{b};
    recipe.steps = {road};
    world::ScatterLayer stones;
    stones.name = "stones";
    stones.items.resize(1);
    world::ScatterLayer trees = stones;
    trees.name = "trees";
    trees.items[0].tree = world::ScatterTree{};
    const std::vector<world::ScatterLayer> layers = {stones, trees};
    ScatterPlacer::Crusher shallow;
    shallow.dent.radius = 8.0;
    shallow.dent.depth = 0.1f;
    shallow.x = 80.0;
    shallow.z = 2.0;
    const auto mark = [](const ScatterPlacer::Crusher& c) {
        PhysicsState::DentMark m;
        m.dent = c.dent;
        m.x = c.x;
        m.z = c.z;
        return m;
    };
    const world::GroundRecipe untouched = recipe;
    // Nothing near: nothing gone, nothing copied (the list still shared).
    ScatterPlacer::Crusher away = shallow;
    away.x = 500.0;
    const PhysicsState::DentMark away_mark = mark(away);
    Crushed c = crush_baked(recipe, std::span(&away, 1), std::span(&away_mark, 1), layers, 0.25f);
    GIANT_CHECK(c.items == 0 && c.decals == 0 && recipe.steps[0].baked.shares(untouched.steps[0].baked));
    const PhysicsState::DentMark shallow_mark = mark(shallow);
    c = crush_baked(recipe, std::span(&shallow, 1), std::span(&shallow_mark, 1), layers, 0.25f);
    GIANT_CHECK(c.items == 0 && c.decals == 1); // (its wear in the bowl: cleared, as live; the stone sits in the dent)
    GIANT_CHECK(untouched.steps[0].baked[0].decals.size() == 2); // (the copy it shared with: as it was)
    ScatterPlacer::Crusher deep;
    deep.dent.radius = 8.0;
    deep.dent.depth = 2.0f;
    deep.x = 50.0;
    deep.z = 2.0;
    const PhysicsState::DentMark deep_mark = mark(deep);
    c = crush_baked(recipe, std::span(&deep, 1), std::span(&deep_mark, 1), layers, 0.25f);
    GIANT_CHECK(c.items == 2 && c.decals == 1);
    const world::BakedStretch& left = recipe.steps[0].baked[0];
    GIANT_CHECK(left.items.size() == 3 && left.decals.empty());
    GIANT_CHECK(std::count_if(left.items.begin(), left.items.end(), [](const world::BakedItem& i) { return i.layer == 1; }) == 1);
    GIANT_CHECK(!world::check_recipe_step(recipe.steps[0]).has_value());
}

GIANT_TEST("roads stress: 2 km of roads crossing, baked whole and stomped hundreds of times; steady frames cost nothing") {
    Fixture f;
    GIANT_CHECK(f.run("create_terrain", {{"from", {0, 0}}, {"to", {2047, 511}}, {"samples", 16}, {"height", 1}}).ok);
    // Eight roads and trails, long and crossing (two kilometres along x, four diagonals).
    Json steps = Json::array();
    for (int k = 0; k < 8; ++k) {
        Json p = {{"kind", "path"}, {"name", "road " + std::to_string(k)}, {"surface", k % 2 == 0 ? "road" : "trail"}, {"wear", 1.0}};
        if (k < 4) {
            p["path"] = Json::array({Json{{"x", 20}, {"z", 60 + 110 * k}, {"width", 6}}, Json{{"x", 1000}, {"z", 80 + 100 * k}, {"width", 6}},
                                     Json{{"x", 2020}, {"z", 60 + 110 * k}, {"width", 6}}});
        } else {
            p["path"] = Json::array({Json{{"x", 100 + 400 * (k - 4)}, {"z", 20}, {"width", 4}},
                                     Json{{"x", 400 + 400 * (k - 4)}, {"z", 490}, {"width", 4}}});
        }
        steps.push_back(p);
    }
    GIANT_CHECK(f.run("set_ground_recipe", {{"steps", steps}}).ok);
    const Json items = {{"rocks", k_shape}, {"roots", k_shape}, {"sticks", k_shape}, {"pebbles", k_shape}};
    GIANT_CHECK(f.run("add_scatter_biome", {{"preset", "trailside"}, {"items", items}}).ok);
    // Baked whole, every one.
    usize decals = 0, things = 0;
    giant::test::Work t;
    for (int k = 0; k < 8; ++k) {
        const ai::CommandResult r = f.run("bake_path", {{"step", k}, {"mode", "whole"}});
        GIANT_CHECK(r.ok);
        if (!r.ok) std::fprintf(stderr, "bake %d: %s\n", k, r.error.c_str());
        decals += r.value.value("decals", usize{0});
        things += r.value.value("items", usize{0});
    }
    const double bake_ms = t.ms();
    GIANT_CHECK(decals > 300 && things > 2000);
    const std::string text = world::save_ground_recipe(f.state.scene.recipe);
    // A slider tick on the panel: the whole list sent back as JSON, bakes and all.
    t = {};
    {
        Json list = Json::parse(world::save_ground_recipe(f.state.scene.recipe));
        list[0]["wear"] = 0.9;
        GIANT_CHECK(f.run("set_ground_recipe", {{"steps", list}}).ok);
    }
    const double tick_ms = t.ms();
    // The same tick as the panel sends it: the stretches named by their step (baked_from).
    t = {};
    {
        Json list = Json::parse(world::save_ground_recipe(f.state.scene.recipe, false));
        for (usize k = 0; k < list.size(); ++k) list[k]["baked_from"] = k;
        list[0]["wear"] = 0.8;
        const world::BakedStretches before = f.state.scene.recipe.steps[3].baked;
        GIANT_CHECK(f.run("set_ground_recipe", {{"steps", list}}).ok);
        GIANT_CHECK(f.state.scene.recipe.steps[3].baked.shares(before) && f.state.scene.recipe.steps[0].wear == 0.8f);
        // Refused: a step that is not there, or both ways at once.
        list[0]["baked_from"] = 99;
        GIANT_CHECK(!f.run("set_ground_recipe", {{"steps", list}}).ok);
    }
    const double panel_ms = t.ms();
    std::fprintf(stderr, "roads stress: a panel edit with the bakes as text %.1f ms, named %.1f ms\n", tick_ms, panel_ms);
    GIANT_CHECK(panel_ms < tick_ms);
    // The wear and scatter in steady frames: nothing compared but pointers, nothing made.
    RoadWear wear;
    wear.set_budgets(true);
    const DVec3 camera{1000.0, 0.0, 250.0};
    wear.update(f.state.scene.recipe, f.state.scene.terrain, {}, {}, false, 0, 0, camera);
    f.scatter.camera = camera;
    place(f.scatter, f.state.scene);
    wear.set_budgets(false);
    // A copy of the recipe as the panel would send back (alike, not shared): taken over once.
    f.state.scene.recipe = world::GroundRecipe(f.state.scene.recipe);
    for (world::RecipeStep& s : f.state.scene.recipe.steps) s.baked = std::vector<world::BakedStretch>(s.baked.list());
    wear.update(f.state.scene.recipe, f.state.scene.terrain, {}, {}, false, 0, 0, camera);
    f.scatter.update(f.state.scene, {});
    t = {};
    for (int k = 0; k < 200; ++k) wear.update(f.state.scene.recipe, f.state.scene.terrain, {}, {}, false, 0, 0, camera);
    const double wear_frame = t.ms() / 200.0;
    t = {};
    for (int k = 0; k < 200; ++k) GIANT_CHECK(!world::scatter_world_changed(f.scatter.world().seen(), f.state.scene, f.scatter.layers()));
    const double scatter_frame = t.ms() / 200.0;
    // Hundreds of stomps along the roads while simulating: the wear in their bowls cleared, the
    // scatter crushed; kept, the baked things crushed go from the stretches.
    std::vector<PhysicsState::DentMark> dents;
    std::vector<ScatterPlacer::Crusher> crushers;
    for (int k = 0; k < 600; ++k) {
        PhysicsState::DentMark d;
        d.dent.radius = 3.0 + (k % 5);
        d.dent.depth = k % 3 == 0 ? 0.1f : 1.5f;
        d.dent.stretch = 1.0f + static_cast<float>(k % 3);
        d.dent.yaw = 0.1f * static_cast<float>(k);
        d.x = 30.0 + 3.3 * k;
        d.z = 60.0 + 110.0 * (k % 4) + (d.x < 1000.0 ? d.x / 1000.0 * 20.0 : (2020.0 - d.x) / 1020.0 * 20.0);
        std::vector<CellCoord> changed;
        world::apply_dent(f.state.scene.terrain, d.dent, d.x, d.z, changed);
        dents.push_back(d);
        crushers.push_back({d.dent, d.x, d.z});
    }
    t = {};
    world::TerrainChanges all;
    all.all = true;
    wear.update(f.state.scene.recipe, f.state.scene.terrain, all, dents, true, 1, 0, camera);
    const double stomp_ms = t.ms();
    GIANT_CHECK(wear.stats().cleared > 0);
    t = {};
    world::GroundRecipe kept = f.state.scene.recipe;
    const Crushed crushed = crush_baked(kept, crushers, dents, f.scatter.layers(), f.scatter.crush_depth);
    const double keep_ms = t.ms();
    GIANT_CHECK(crushed.items > 0 && crushed.decals > 0);
    for (const world::RecipeStep& s : kept.steps) GIANT_CHECK(!world::check_recipe_step(s).has_value());
    std::fprintf(stderr,
                 "roads stress: baked %zu decals %zu things in %.0f ms; text %zu KB; steady frame wear %.3f ms, scatter check %.3f ms; "
                 "600 stomps wear %.1f ms; keep %.1f ms (%zu things, %zu decals crushed)\n",
                 decals, things, bake_ms, text.size() / 1024, wear_frame, scatter_frame, stomp_ms, keep_ms, crushed.items, crushed.decals);
    // Steady frames: well under a tenth of a millisecond even in this sanitized debug build.
    GIANT_CHECK(wear_frame < 0.5 && scatter_frame < 0.5);
}

GIANT_TEST("scatter world: the first road laid in a world whose layers keep off roads marks the cells near it alone, as does the first such layer beside one that looks at paths") {
    ScatterWorld w;
    world::Scene scene;
    world::ScatterLayer trees;
    trees.name = "trees";
    trees.items.push_back({});
    std::vector<world::ScatterLayer> layers{trees};
    w.finish(scene, layers);
    // The scene as it is now taken in: the road's cells marked, and no others.
    const auto takes_near_alone = [&] {
        const u64 before = w.serial(), near = w.stamp(64, 64, 128, 128), far = w.stamp(1024, 1024, 1088, 1088);
        w.finish(scene, layers);
        const std::optional<std::vector<world::ScatterArea>> areas = w.changed_since(before);
        return areas && !areas->empty() && w.stamp(64, 64, 128, 128) != near && w.stamp(1024, 1024, 1088, 1088) == far;
    };
    world::RecipeStep road;
    road.name = "road";
    road.kind = world::RecipeStepKind::path;
    road.surface = world::PathSurface::road;
    road.path = {{70, 70, 6}, {120, 120, 6}};
    scene.recipe.steps = {road};
    GIANT_CHECK(takes_near_alone());
    // Gone again: the same.
    scene.recipe.steps.clear();
    GIANT_CHECK(takes_near_alone());
    // With a graph looking at paths in place already, and trees that then start to keep off.
    scene.recipe.steps = {road};
    world::ScatterLayer verge;
    verge.name = "verge";
    verge.items.push_back({});
    world::ScatterNode n;
    n.id = "s";
    n.op = world::ScatterOp::along;
    n.to = world::ScatterFeature::paths;
    verge.graph = world::ScatterGraph{{n}, ""};
    layers = {verge, trees};
    layers[1].keep_off_paths = false;
    w.finish(scene, layers);
    layers[1].keep_off_paths = true;
    GIANT_CHECK(takes_near_alone());
}
