// The scene handed to the renderer by world cell: only what changed is rebuilt.
#include "../src/mesh_library.h"
#include "../src/road_meshes.h"
#include "../src/road_dress.h"
#include "../src/road_props.h"
#include "../src/scene_render.h"

#include "giant_test.h"

#include "giant/rhi/rhi.h"
#include "gltf_test_files.h"

#include <set>
#include <algorithm>
#include <array>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <limits>
#include <span>
#include <string>
#include <unordered_map>
#include <vector>

using namespace giant;
using namespace giant::editor;

namespace {
struct Cells {
    std::unique_ptr<rhi::Device> device;
    std::unique_ptr<render::Renderer> renderer;
    std::unique_ptr<MeshLibrary> meshes;
    world::Scene scene;
    SceneFrame frame;
    Cells() {
        rhi::DeviceDesc desc;
        desc.backend = rhi::Backend::null;
        device = rhi::create_device(desc);
        renderer = render::Renderer::create(*device);
        meshes = std::make_unique<MeshLibrary>(renderer.get());
    }
    world::EntityId add(double x, double z, Vec3 color = {0.8f, 0.8f, 0.8f}) {
        world::Entity e;
        e.transform.position = {x, 0.0, z};
        e.material.base_color = color;
        return scene.add(e);
    }
    void build() { scene_frame(scene, *renderer, *meshes, frame); }
    // The instances that draw, in list order (holes left out).
    std::vector<render::Instance> live() const {
        std::vector<render::Instance> out;
        for (const render::Instance& i : frame.instances) {
            if (i.mesh != render::k_no_mesh) out.push_back(i);
        }
        return out;
    }
};
} // namespace

GIANT_TEST("scene cells: a change rebuilds its cell only, in place") {
    Cells c;
    if (c.renderer == nullptr) return;
    const world::EntityId a = c.add(10.0, 10.0);
    c.add(20.0, 30.0);
    c.add(100.0, 10.0);  // the next cell along x
    c.add(-10.0, -70.0); // cell (-1, -2), first: cells go by z, then x
    c.build();
    GIANT_CHECK(c.frame.cells.size() == 3 && c.frame.instances.size() == 4 && c.frame.cells_rebuilt == 3);
    GIANT_CHECK(c.frame.cells[0].count == 1 && c.frame.cells[1].count == 2 && c.frame.cells[2].count == 1);
    GIANT_CHECK(c.frame.instances[0].position.z == -70.0);
    const std::vector<render::CellRange> before = c.frame.cells;

    c.build(); // nothing changed
    GIANT_CHECK(c.frame.cells_rebuilt == 0);
    GIANT_CHECK(c.frame.cells[1].version == before[1].version);

    c.scene.modify(a)->transform.position.x = 12.0; // within its cell
    c.build();
    GIANT_CHECK(c.frame.cells_rebuilt == 1);
    GIANT_CHECK(c.frame.cells[0].version == before[0].version && c.frame.cells[2].version == before[2].version);
    GIANT_CHECK(c.frame.cells[1].version != before[1].version);
    GIANT_CHECK(c.frame.instances[1].position.x == 12.0); // id order within the cell
    GIANT_CHECK(c.frame.instances.size() == 4);
}

GIANT_TEST("scene cells: moving between cells, removing and hiding") {
    Cells c;
    if (c.renderer == nullptr) return;
    const world::EntityId a = c.add(10.0, 10.0);
    const world::EntityId b = c.add(100.0, 10.0);
    c.build();
    GIANT_CHECK(c.frame.cells.size() == 2);
    c.scene.modify(a)->transform.position.x = 110.0; // into b's cell
    c.build();
    GIANT_CHECK(c.live().size() == 2 && c.live()[0].position.x == 110.0); // a's id is lower
    c.scene.remove(b);
    c.build();
    GIANT_CHECK(c.live().size() == 1 && c.live()[0].position.x == 110.0);
    c.scene.modify(a)->visible = false;
    c.build();
    GIANT_CHECK(c.live().empty());
    c.scene.remove(a);
    c.build();
    GIANT_CHECK(c.frame.cells.empty() && c.frame.instances.empty());
}

GIANT_TEST("scene cells: a kit change rebuilds the cells placing it, and unused materials go") {
    Cells c;
    if (c.renderer == nullptr) return;
    world::Kit kit;
    kit.name = "post";
    kit.pieces.push_back({});
    c.scene.kits.push_back(kit);
    world::Entity post;
    post.shape = world::Shape::kit;
    post.kit = "post";
    post.transform.position = {10.0, 0.0, 10.0};
    c.scene.add(post);
    c.add(100.0, 10.0, {1.0f, 0.0f, 0.0f});
    const world::EntityId green = c.add(200.0, 10.0, {0.0f, 1.0f, 0.0f});
    c.build();
    GIANT_CHECK(c.frame.materials.size() == 3 && c.frame.cells.size() == 3);
    const std::vector<render::CellRange> before = c.frame.cells;

    c.scene.find_kit("post")->pieces[0].transform.scale = {2.0f, 2.0f, 2.0f};
    c.build();
    GIANT_CHECK(c.frame.cells_rebuilt == 1 && c.frame.cells[0].version != before[0].version);
    GIANT_CHECK(c.frame.cells[1].version == before[1].version);
    GIANT_CHECK(c.frame.instances[0].scale.x == 2.0f);

    // The last green instance goes: its entry stays, unused (no rebuild of
    // every cell for it)...
    c.scene.modify(green)->material.base_color = {1.0f, 0.0f, 0.0f};
    c.build();
    GIANT_CHECK(c.frame.materials.size() == 3 && c.frame.cells_rebuilt == 1);
    // ...until unused entries pass the limit: the table is made again.
    c.frame.compact_unused_over = 0;
    c.scene.modify(green)->material.base_color = {0.0f, 0.0f, 1.0f};
    c.build();
    c.scene.modify(green)->material.base_color = {1.0f, 1.0f, 0.0f};
    c.build();
    GIANT_CHECK(c.frame.materials.size() == 5); // two unused, three used
    c.scene.modify(green)->material.base_color = {1.0f, 0.0f, 0.0f};
    c.build();
    GIANT_CHECK(c.frame.materials.size() == 2);
    for (const render::Instance& i : c.frame.instances) {
        GIANT_CHECK(i.material < c.frame.materials.size());
    }
    GIANT_CHECK(c.frame.materials[c.frame.instances[2].material].base_color.x == 1.0f);
}

GIANT_TEST("scene cells: roadside props draw their kits and wires on the ground, and thousands cost a still frame nothing") {
    Cells c;
    if (c.renderer == nullptr) return;
    world::Terrain& terrain = c.scene.terrain;
    GIANT_CHECK(terrain.set_samples(16));
    for (i32 x = 0; x < 80; ++x) {
        for (i32 z = 0; z < 2; ++z) terrain.set({x, z}, std::vector<float>(16 * 16, 3.0f));
    }
    world::Kit pole;
    pole.name = "pole";
    for (int k = 0; k < 2; ++k) {
        world::KitPiece post;
        post.transform.position = {0.0, 1.0 + k, 0.0};
        pole.pieces.push_back(post);
    }
    pole.pieces[1].lamp.on = true;
    pole.pieces[1].lamp.shadows = true;
    world::Kit post = pole;
    post.name = "post";
    post.pieces.resize(1);
    c.scene.kits = {pole, post};
    world::RecipeStep road;
    road.kind = world::RecipeStepKind::path;
    road.surface = world::PathSurface::road;
    road.path = {{10.0, 60.0, 8.0f}, {5000.0, 60.0, 8.0f}};
    world::RoadPropRule poles;
    poles.kit = "pole";
    poles.wires = true;
    world::RoadPropRule rail;
    rail.kit = "post";
    rail.spacing = 2.0f;
    rail.side = world::RoadPropSide::both;
    road.props = {poles, rail};
    c.scene.recipe.steps = {road};
    RoadProps props;
    c.frame.road_props = &props;
    RoadWireMeshes wire_meshes(c.renderer.get());
    c.frame.wire_meshes = &wire_meshes;
    const auto is_wire = [](const render::Instance& i) { return i.moves && i.scale.x > 30.0f; }; // (its span)
    const world::TerrainChanges none;
    const auto ms = [](auto from) { return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - from).count(); };
    const auto t0 = std::chrono::steady_clock::now();
    props.update(c.scene.recipe, terrain, none, false);
    const double made = ms(t0);
    const auto t1 = std::chrono::steady_clock::now();
    c.build();
    const double built = ms(t1);
    const RoadPropsStats s = props.stats();
    GIANT_CHECK(s.props > 4900 && s.wires > 115);
    // Every pole's two pieces, every post's one, every wire's one; all on or over the ground.
    const usize posts = props.of_step(0).size() - (s.wires + 1);
    GIANT_CHECK(c.live().size() <= 2 * (s.wires + 1) + posts + s.wires);
    GIANT_CHECK(c.live().size() >= 2 * (s.wires + 1) + posts); // (far wires: none)
    usize wire_pieces = 0;
    bool low = false, sunk = false;
    for (const render::Instance& i : c.live()) {
        if (is_wire(i)) {
            ++wire_pieces;
            // (Hung 8 m over the ground at 3 m; its mesh sags under it.)
            low = low || std::abs(i.position.y - 11.0) > 0.01;
        } else {
            sunk = sunk || i.position.y < 3.99;
        }
    }
    // Wires are too slight for the voxel world (snow and rain fall past them); a metre's block is not.
    usize kept_out = 0;
    for (const render::Instance& i : c.live()) kept_out += i.moves;
    GIANT_CHECK(kept_out == wire_pieces);
    GIANT_CHECK(wire_pieces > 0 && wire_pieces < s.wires && !low && !sunk);
    GIANT_CHECK(wire_meshes.count() == 1); // (one mesh for them all)
    // Still: nothing made, nothing built; its cost a compare of the rules.
    const auto t2 = std::chrono::steady_clock::now();
    for (int k = 0; k < 100; ++k) {
        props.update(c.scene.recipe, terrain, none, false);
        c.build();
        if (c.frame.cells_rebuilt != 0) break;
    }
    const double still = ms(t2) / 100.0;
    GIANT_CHECK(c.frame.cells_rebuilt == 0 && props.stats().makes == 20);
    // One changed by hand: the path made again, the frame as it was but for the one.
    const usize before = c.live().size();
    c.scene.recipe.steps[0].prop_changes.push_back({1, 200, true, 0.0f, 0.0f, 0.0f, {}});
    const auto t3 = std::chrono::steady_clock::now();
    props.update(c.scene.recipe, terrain, none, false);
    c.build();
    const double edited = ms(t3);
    GIANT_CHECK(c.live().size() == before - 1);
    GIANT_CHECK(c.frame.cells_rebuilt == 1); // (the cell it stood in alone)
    std::fprintf(stderr, "    roadside props: %zu and %zu wires made in %.1f ms, first frame %.1f ms, a still frame %.3f ms, one changed %.1f ms\n",
                 static_cast<usize>(s.props), static_cast<usize>(s.wires), made, built, still, edited);
    // Wires stand within 800 m of the camera alone: it goes 2.5 km down the road, they go with it.
    const auto wires_by = [&](double x) {
        usize n = 0;
        for (const render::Instance& i : c.live()) {
            n += is_wire(i) && std::abs(i.position.x - x) < 200.0;
        }
        return n;
    };
    GIANT_CHECK(wires_by(200.0) > 0 && wires_by(2500.0) == 0);
    props.update(c.scene.recipe, terrain, none, false, {2500.0, 0.0, 60.0});
    c.build();
    GIANT_CHECK(wires_by(200.0) == 0 && wires_by(2500.0) > 0);
    props.update(c.scene.recipe, terrain, none, false, {0.0, 0.0, 60.0});
    c.build();
    GIANT_CHECK(wires_by(200.0) > 0 && wires_by(2500.0) == 0);
    // The ground under one cell gone: its props go; the kit edited: every cell standing it again.
    terrain.remove({10, 0});
    world::TerrainChanges gone;
    gone.tiles = {{10, 0}};
    props.update(c.scene.recipe, terrain, gone, false);
    c.build();
    GIANT_CHECK(c.frame.cells_rebuilt >= 1 && c.frame.cells_rebuilt <= 3);
    c.scene.find_kit("post")->pieces[0].transform.scale = {2.0f, 2.0f, 2.0f};
    c.build();
    GIANT_CHECK(c.frame.cells_rebuilt >= 100);
    // The rules taken off: nothing left, no empty cells kept.
    c.scene.recipe.steps[0].props.clear();
    c.scene.recipe.steps[0].prop_changes.clear();
    props.update(c.scene.recipe, terrain, none, false);
    c.build();
    GIANT_CHECK(c.live().empty() && c.frame.cells.empty());
}

GIANT_TEST("scene cells: copies share one material and keep tones of their own, automatic by surface") {
    Cells c;
    if (c.renderer == nullptr) return;
    // Three brick walls and a kit of two pieces: one material for the walls (automatic grime), each copy
    // its own seed, kept as it moves and as the cell is laid out again.
    std::vector<world::EntityId> walls;
    for (int k = 0; k < 3; ++k) {
        world::Entity e;
        e.transform.position = {10.0 + k * 3.0, 0.0, 10.0};
        e.material.surface = world::Surface::brick;
        walls.push_back(c.scene.add(e));
    }
    world::Kit kit;
    kit.name = "pair";
    kit.pieces.push_back({});
    kit.pieces.push_back({});
    kit.pieces[1].transform.position = {1.0, 0.0, 0.0};
    c.scene.kits.push_back(kit);
    world::Entity pair;
    pair.shape = world::Shape::kit;
    pair.kit = "pair";
    pair.transform.position = {20.0, 0.0, 10.0};
    c.scene.add(pair);
    c.build();
    std::vector<render::Instance> now = c.live();
    GIANT_CHECK(now.size() == 5);
    if (now.size() != 5) return;
    GIANT_CHECK(now[0].material == now[1].material && now[1].material == now[2].material);
    GIANT_CHECK(c.frame.materials[now[0].material].copy_tone == 0.03f);  // brick's
    GIANT_CHECK(c.frame.materials[now[3].material].copy_tone == 0.1f);  // a plain piece's
    std::vector<u32> seeds;
    for (const render::Instance& i : now) seeds.push_back(i.seed);
    for (usize a = 0; a < seeds.size(); ++a) {
        for (usize b = a + 1; b < seeds.size(); ++b) GIANT_CHECK(seeds[a] != seeds[b]);
    }
    // Moved and built again: the same seed (from what it is, not where).
    c.scene.modify(walls[1])->transform.position.x += 50.0;
    c.build();
    bool found = false;
    for (const render::Instance& i : c.live()) found = found || (i.position.x > 50.0 && i.seed == seeds[1]);
    GIANT_CHECK(found);
    // Given 0: off, and a material of its own.
    c.scene.modify(walls[2])->material.grime.copy_tone = 0.0f;
    c.build();
    bool off = false;
    for (const render::Instance& i : c.live()) {
        off = off || (i.seed == seeds[2] && c.frame.materials[i.material].copy_tone == 0.0f);
    }
    GIANT_CHECK(off);
}

GIANT_TEST("scene cells: grime's blotches are automatic by surface; what can move carries its own") {
    Cells c;
    if (c.renderer == nullptr) return;
    // A concrete wall that stands, a crate that is a physics body, a swinging sign.
    world::Entity wall;
    wall.transform.position = {10.0, 0.0, 10.0};
    wall.material.surface = world::Surface::concrete;
    const world::EntityId wall_id = c.scene.add(wall);
    world::Entity crate;
    crate.transform.position = {14.0, 0.0, 10.0};
    crate.material.surface = world::Surface::wood;
    crate.body = world::BodyKind::dynamic;
    const world::EntityId crate_id = c.scene.add(crate);
    world::Entity sign;
    sign.transform.position = {18.0, 0.0, 10.0};
    sign.swing.on = true;
    c.scene.add(sign);
    c.build();
    std::vector<render::Instance> now = c.live();
    GIANT_CHECK(now.size() == 3);
    if (now.size() != 3) return;
    const render::Material& w = c.frame.materials[now[0].material];
    const render::Material& k = c.frame.materials[now[1].material];
    GIANT_CHECK(w.grime_noise == 0.25f && w.grime_noise_size == 4.0f);
    GIANT_CHECK(k.grime_noise == 0.15f && k.grime_noise_size == 1.5f);
    GIANT_CHECK(now[0].blotches == render::Blotches::world && now[1].blotches == render::Blotches::own &&
                now[2].blotches == render::Blotches::own);
    // Given on one: a material of its own; the crate keeps its own as it stays a body.
    c.scene.modify(wall_id)->material.grime.noise = 0.0f;
    c.scene.modify(crate_id)->transform.position.x += 3.0;
    c.build();
    now = c.live();
    GIANT_CHECK(now.size() == 3);
    if (now.size() != 3) return;
    GIANT_CHECK(c.frame.materials[now[0].material].grime_noise == 0.0f && now[1].blotches == render::Blotches::own);
    // Rain streaks and algae reach it too: its surface's, then its own; two walls apart in one alone are two materials.
    GIANT_CHECK(c.frame.materials[now[0].material].grime_streaks == 0.5f && c.frame.materials[now[0].material].grime_algae == 0.35f);
    world::Entity greener = *c.scene.find(wall_id);
    greener.id = {}; // (a new one of its own)
    greener.transform.position.x += 8.0;
    greener.material.grime.algae = 1.0f;
    c.scene.add(greener);
    c.build();
    int own = 0, automatic = 0;
    for (const render::Instance& in : c.live()) {
        const render::Material& m = c.frame.materials[in.material];
        own += m.grime_algae == 1.0f && m.grime_streaks == 0.5f ? 1 : 0;
        automatic += m.grime_algae == 0.35f && m.grime_streaks == 0.5f ? 1 : 0;
    }
    GIANT_CHECK(own == 1 && automatic == 1);
}

GIANT_TEST("scene cells: a whole kit's pieces carry their grime where the kit can move, and lie in the world where it stands") {
    Cells c;
    if (c.renderer == nullptr) return;
    world::Kit post;
    post.name = "post";
    world::KitPiece piece;
    piece.shape = world::Shape::cube;
    post.pieces = {piece, piece};
    post.pieces[1].transform.position.y = 2.0;
    c.scene.kits.push_back(post);
    world::Entity standing;
    standing.shape = world::Shape::kit;
    standing.kit = "post";
    standing.transform.position = {10.0, 0.0, 10.0};
    c.scene.add(standing);
    world::Entity body = standing;
    body.transform.position.x = 20.0;
    body.body = world::BodyKind::dynamic;
    c.scene.add(body);
    c.build(); // (both in one cell, placed from one kit)
    const std::vector<render::Instance> now = c.live();
    GIANT_CHECK(now.size() == 4);
    for (const render::Instance& i : now) {
        GIANT_CHECK(i.blotches == (i.position.x < 15.0 ? render::Blotches::world : render::Blotches::own));
    }
}

GIANT_TEST("scene cells: what stands on a road is marked paved, as it moves on and off it") {
    Cells c;
    if (c.renderer == nullptr) return;
    const world::EntityId on = c.add(30.0, 20.0), off = c.add(30.0, 40.0);
    world::Entity crate;
    crate.transform.position = {40.0, 0.0, 20.0};
    crate.body = world::BodyKind::dynamic;
    c.scene.add(crate);
    world::Terrain terrain;
    world::GroundRecipe recipe;
    world::RecipeStep road;
    road.kind = world::RecipeStepKind::path;
    road.surface = world::PathSurface::road;
    road.path = {{10.0, 20.0, 7.0f}, {60.0, 20.0, 7.0f}};
    recipe.steps.push_back(road);
    RoadMeshes roads(nullptr);
    roads.finish(terrain, recipe);
    c.frame.roads = &roads;
    c.build();
    const auto drawn = [&](double x, double z) {
        for (const render::Instance& i : c.live()) {
            if (i.position.x == x && i.position.z == z) return i.blotches;
        }
        return render::Blotches::none;
    };
    GIANT_CHECK(drawn(30.0, 20.0) == render::Blotches::paved && drawn(30.0, 40.0) == render::Blotches::world);
    GIANT_CHECK(drawn(40.0, 20.0) == render::Blotches::own); // (what can move: as ever)
    // Dragged off it, and the other on.
    c.scene.modify(on)->transform.position.z = 45.0;
    c.scene.modify(off)->transform.position.z = 21.0;
    c.build();
    GIANT_CHECK(drawn(30.0, 45.0) == render::Blotches::world && drawn(30.0, 21.0) == render::Blotches::paved);
    c.frame.roads = nullptr;
}

GIANT_TEST("scene cells: a kit's piece given other grime or another surface is drawn anew") {
    Cells c;
    if (c.renderer == nullptr) return;
    world::Kit kit;
    kit.name = "wall";
    kit.pieces.push_back({});
    kit.pieces[0].material.surface = world::Surface::brick;
    c.scene.kits.push_back(kit);
    world::Entity e;
    e.shape = world::Shape::kit;
    e.kit = "wall";
    e.transform.position = {10.0, 0.0, 10.0};
    c.scene.add(e);
    const auto noise = [&] {
        c.build();
        const std::vector<render::Instance> now = c.live();
        return now.size() == 1 ? c.frame.materials[now[0].material].grime_noise : -1.0f;
    };
    GIANT_CHECK(noise() == 0.25f);
    c.scene.kits[0].pieces[0].material.surface = world::Surface::wood;
    GIANT_CHECK(noise() == 0.15f);
    c.scene.kits[0].pieces[0].material.grime.noise = 0.0f;
    GIANT_CHECK(noise() == 0.0f);
}

GIANT_TEST("scene cells: a scattered item keeps its tone when the ground moves under it") {
    const u32 seed = scattered_copy_seed({120.25, 4.0, -33.5});
    GIANT_CHECK(scattered_copy_seed({120.25, -2.5, -33.5}) == seed);   // dented down
    GIANT_CHECK(scattered_copy_seed({120.25, 900.0, -33.5}) == seed);  // raised by the brush
    GIANT_CHECK(scattered_copy_seed({120.26, 4.0, -33.5}) != seed);    // the next one along
    GIANT_CHECK(scattered_copy_seed({120.25, 4.0, -33.49}) != seed);
    GIANT_CHECK(scattered_copy_seed({-33.5, 4.0, 120.25}) != seed);    // x and z are not one
    GIANT_CHECK(scattered_copy_seed({1.0e9, 0.0, -1.0e9}) != scattered_copy_seed({1.0e9, 0.0, -1.0e9 + 0.01}));
}

GIANT_TEST("scene cells: a new scene starts over") {
    Cells c;
    if (c.renderer == nullptr) return;
    c.add(10.0, 10.0);
    c.build();
    world::Scene other;
    world::Entity e;
    e.transform.position = {500.0, 0.0, 500.0};
    other.add(e);
    other.take_changes(); // even with nothing left to take
    c.scene = other;
    c.build();
    GIANT_CHECK(c.frame.instances.size() == 1 && c.frame.instances[0].position.x == 500.0);
}

GIANT_TEST("scene cells: a new cell with only decals is laid out") {
    Cells c;
    if (c.renderer == nullptr) return;
    c.add(10.0, 10.0);
    c.build();
    world::Entity stamp;
    stamp.shape = world::Shape::decal;
    stamp.transform.position = {200.0, 0.0, 200.0};
    c.scene.add(stamp);
    c.build();
    GIANT_CHECK(c.frame.decals.size() == 1 && c.frame.cells.size() == 2);
    GIANT_CHECK(c.frame.cells[0].count == 0 || c.frame.cells[1].count == 0); // the decal cell, empty
}

GIANT_TEST("scene cells: cells coming and going leave the others where they are") {
    Cells c;
    if (c.renderer == nullptr) return;
    std::vector<world::EntityId> ids;
    for (int x = 0; x < 6; ++x) {
        for (int k = 0; k < 3; ++k) ids.push_back(c.add(10.0 + 64.0 * x + k, 10.0));
    }
    c.build();
    GIANT_CHECK(c.frame.cells.size() == 6 && c.frame.instances.size() == 18);
    const std::vector<render::CellRange> before = c.frame.cells;
    const auto unchanged = [&](usize cell) {
        for (const render::CellRange& r : c.frame.cells) {
            if (r.first == before[cell].first && r.count == before[cell].count && r.version == before[cell].version) {
                return true;
            }
        }
        return false;
    };
    // A cell goes: a hole of its size, the others as they were.
    c.scene.remove_many(std::vector<world::EntityId>{ids[3], ids[4], ids[5]});
    c.build();
    GIANT_CHECK(c.frame.instances.size() == 18 && c.live().size() == 15);
    for (const usize k : {0u, 2u, 3u, 4u, 5u}) GIANT_CHECK(unchanged(k));
    // A new cell of the same size takes the hole.
    for (int k = 0; k < 3; ++k) c.add(10.0 + k, 500.0);
    c.build();
    GIANT_CHECK(c.frame.instances.size() == 18 && c.live().size() == 18);
    for (const usize k : {0u, 2u, 3u, 4u, 5u}) GIANT_CHECK(unchanged(k));
    // A cell that grows moves to the end, with room to grow there.
    c.add(10.0 + 64.0 * 2 + 5, 10.0);
    c.build();
    GIANT_CHECK(c.live().size() == 19 && c.frame.instances.size() > 19);
    for (const usize k : {0u, 3u, 4u, 5u}) GIANT_CHECK(unchanged(k));
    const usize size = c.frame.instances.size();
    c.add(10.0 + 64.0 * 2 + 6, 10.0); // within the room it has now
    c.build();
    GIANT_CHECK(c.live().size() == 20 && c.frame.instances.size() == size);
    // The cells cover the list end to end.
    u32 next = 0;
    for (const render::CellRange& r : c.frame.cells) {
        GIANT_CHECK(r.first == next);
        next += r.count;
    }
    GIANT_CHECK(next == c.frame.instances.size());
}

GIANT_TEST("scene cells: too many holes and the list is laid out again") {
    Cells c;
    if (c.renderer == nullptr) return;
    c.frame.holes_allowed = 4;
    std::vector<world::EntityId> ids;
    for (int x = 0; x < 4; ++x) {
        for (int k = 0; k < 3; ++k) ids.push_back(c.add(10.0 + 64.0 * x + k, 10.0));
    }
    c.build();
    c.scene.remove_many(std::vector<world::EntityId>{ids[0], ids[1], ids[2]});
    c.build();
    GIANT_CHECK(c.frame.instances.size() == 12); // 3 holes: kept
    c.scene.remove_many(std::vector<world::EntityId>{ids[3], ids[4], ids[5]});
    c.build();
    GIANT_CHECK(c.frame.instances.size() == 12); // 6: half the list, kept
    c.scene.remove_many(std::vector<world::EntityId>{ids[6], ids[7], ids[8]});
    c.build();
    GIANT_CHECK(c.frame.instances.size() == 3 && c.live().size() == 3); // 9: laid out again
}

GIANT_TEST("scene cells: an empty cell never sits inside a hole") {
    Cells c;
    if (c.renderer == nullptr) return;
    std::vector<world::EntityId> left, right;
    for (int k = 0; k < 10; ++k) left.push_back(c.add(10.0 + k, 10.0));
    world::Entity stamp;
    stamp.shape = world::Shape::decal;
    stamp.transform.position = {80.0, 0.0, 10.0}; // cell (1, 0): decals only
    c.scene.add(stamp);
    for (int k = 0; k < 10; ++k) right.push_back(c.add(140.0 + k, 10.0));
    c.build();
    const auto tiles = [&] {
        u32 next = 0;
        for (const render::CellRange& r : c.frame.cells) {
            if (r.first != next) return false;
            next += r.count;
        }
        return next == c.frame.instances.size();
    };
    GIANT_CHECK(tiles());
    c.scene.remove_many(left);
    c.build();
    GIANT_CHECK(tiles());
    c.scene.remove_many(right); // the holes either side of where the empty cell was join
    c.build();
    GIANT_CHECK(tiles() && c.frame.decals.size() == 1);
    c.add(20.0, 500.0);
    c.build();
    GIANT_CHECK(tiles());
}

GIANT_TEST("scene cells: a hole is sent once, and stays as it is while holes beside it come and go") {
    Cells c;
    if (c.renderer == nullptr) return;
    std::vector<std::vector<world::EntityId>> cells(4);
    for (int x = 0; x < 4; ++x) {
        for (int k = 0; k < 5; ++k) cells[static_cast<usize>(x)].push_back(c.add(10.0 + 64.0 * x + k, 10.0));
    }
    c.build();
    const auto range_at = [&](u32 first) {
        for (const render::CellRange& r : c.frame.cells) {
            if (r.first == first && r.count > 0) return r;
        }
        return render::CellRange{};
    };
    c.scene.remove_many(cells[1]); // [5, 10) becomes a hole
    c.build();
    const render::CellRange hole = range_at(5);
    GIANT_CHECK(hole.count == 5);
    c.scene.remove_many(cells[2]); // [10, 15) too, beside it
    c.build();
    const render::CellRange kept = range_at(5);
    GIANT_CHECK(kept.count == 5 && kept.version == hole.version);
    // A cell of 7 takes the first 7 of the 10: the piece it cut is new,
    // and no bigger than what was left of it.
    for (int k = 0; k < 7; ++k) c.add(10.0 + k, 600.0);
    c.build();
    const render::CellRange rest = range_at(12);
    GIANT_CHECK(rest.count == 3 && rest.version != kept.version);
    GIANT_CHECK(c.frame.instances.size() == 20 && c.live().size() == 17);
}

GIANT_TEST("scene cells: a small cell taking part of a big hole re-sends at most a piece of it") {
    Cells c;
    if (c.renderer == nullptr) return;
    std::vector<world::EntityId> big;
    for (int k = 0; k < 3000; ++k) big.push_back(c.add(10.0 + 0.01 * k, 10.0));
    c.add(100.0, 10.0);
    c.build();
    c.scene.remove_many(big);
    c.build();
    const std::vector<render::CellRange> before = c.frame.cells;
    for (int k = 0; k < 40; ++k) c.add(10.0 + k, 600.0);
    c.build();
    // Instances in ranges not exactly as before: what the renderer looks at.
    u32 looked = 0;
    for (const render::CellRange& r : c.frame.cells) {
        bool same = false;
        for (const render::CellRange& b : before) {
            same = same || (b.first == r.first && b.count == r.count && b.version == r.version);
        }
        if (!same) looked += r.count;
    }
    GIANT_CHECK(looked > 0 && looked <= 1024);
    GIANT_CHECK(c.live().size() == 41);
}

GIANT_TEST("scene cells: entities drawn at their poses, the posed one's cell rebuilt alone") {
    Cells c;
    if (c.renderer == nullptr) return;
    const world::EntityId a = c.add(10.0, 10.0);
    c.add(100.0, 10.0);
    c.build();
    const std::vector<render::CellRange> before = c.frame.cells;
    std::unordered_map<world::EntityId, world::Transform> poses;
    poses[a].position = {12.0, 3.0, 11.0}; // where the physics has it
    const std::vector<world::EntityId> redraw{a};
    scene_frame(c.scene, *c.renderer, *c.meshes, c.frame, nullptr, nullptr, nullptr, &poses, redraw);
    GIANT_CHECK(c.frame.cells_rebuilt == 1 && c.frame.cells[1].version == before[1].version);
    GIANT_CHECK(c.live()[0].position.y == 3.0 && c.live()[0].position.x == 12.0);
    GIANT_CHECK(c.scene.find(a)->transform.position.y == 0.0); // the scene keeps where it was put
    // The pose gone: drawn where the scene has it again.
    poses.clear();
    scene_frame(c.scene, *c.renderer, *c.meshes, c.frame, nullptr, nullptr, nullptr, &poses, redraw);
    GIANT_CHECK(c.frame.cells_rebuilt == 1 && c.live()[0].position.y == 0.0);
    GIANT_CHECK(c.frame.poses == nullptr);
}

GIANT_TEST("scene cells: a ragdoll is drawn where it lies, before its walker's pose, marked moving; let go, where the scene has it") {
    Cells c;
    if (c.renderer == nullptr) return;
    const world::EntityId a = c.add(10.0, 10.0);
    c.build();
    GIANT_CHECK(!c.live()[0].moves);
    std::unordered_map<world::EntityId, world::Transform> walking, lying;
    walking[a].position = {11.0, 0.0, 10.0};
    lying[a].position = {12.0, -0.5, 11.0};
    const std::vector<world::EntityId> redraw{a};
    scene_frame(c.scene, *c.renderer, *c.meshes, c.frame, nullptr, nullptr, nullptr, nullptr, redraw, nullptr, nullptr, {}, nullptr,
                nullptr, {}, nullptr, &walking, nullptr, &lying);
    GIANT_CHECK(c.frame.cells_rebuilt == 1 && c.live()[0].position.x == 12.0 && c.live()[0].position.y == -0.5);
    GIANT_CHECK(c.live()[0].moves); // kept out of the voxel world while it is one
    // Moved on (in place).
    lying[a].position = {12.5, -0.5, 11.0};
    scene_frame(c.scene, *c.renderer, *c.meshes, c.frame, nullptr, nullptr, nullptr, nullptr, {}, nullptr, nullptr, {}, nullptr,
                nullptr, redraw, nullptr, &walking, nullptr, &lying);
    GIANT_CHECK(c.live()[0].position.x == 12.5 && c.live()[0].moves);
    // Let go.
    lying.clear();
    walking.clear();
    scene_frame(c.scene, *c.renderer, *c.meshes, c.frame, nullptr, nullptr, nullptr, nullptr, redraw, nullptr, nullptr, {}, nullptr,
                nullptr, {}, nullptr, &walking, nullptr, &lying);
    GIANT_CHECK(c.live()[0].position.x == 10.0 && !c.live()[0].moves && c.frame.ragdolls == nullptr);
}

GIANT_TEST("scene cells: a material is two-sided for the renderer only while something uses it") {
    Cells c;
    if (c.renderer == nullptr) return;
    world::Entity leaf;
    leaf.transform.position = {10.0, 0.0, 10.0};
    leaf.material.two_sided = true;
    leaf.material.translucency = 0.4f;
    const world::EntityId id = c.scene.add(leaf);
    c.add(20.0, 20.0);
    c.build();
    const auto two_sided = [&] {
        usize n = 0;
        for (const render::Material& m : c.frame.materials) n += m.two_sided ? 1 : 0;
        return n;
    };
    GIANT_CHECK(c.frame.materials.size() == 2 && two_sided() == 1);
    for (const render::Material& m : c.frame.materials) {
        GIANT_CHECK(m.two_sided == (m.translucency == 0.4f));
    }
    c.scene.remove(id); // its material lingers, unused
    c.build();
    GIANT_CHECK(c.frame.materials.size() == 2 && two_sided() == 0);
    c.scene.add(leaf); // used again: the same entry, two-sided again
    c.build();
    GIANT_CHECK(c.frame.materials.size() == 2 && two_sided() == 1);
}

GIANT_TEST("scene cells: a material is cut out for the renderer only while something uses it") {
    Cells c;
    if (c.renderer == nullptr) return;
    world::Entity card;
    card.transform.position = {10.0, 0.0, 10.0};
    card.material.alpha_cutoff = 0.5f;
    const world::EntityId id = c.scene.add(card);
    c.add(20.0, 20.0);
    c.build();
    const auto cut = [&] {
        usize n = 0;
        for (const render::Material& m : c.frame.materials) n += m.alpha_cutoff > 0.0f ? 1 : 0;
        return n;
    };
    GIANT_CHECK(c.frame.materials.size() == 2 && cut() == 1);
    c.scene.remove(id); // its material lingers, unused
    c.build();
    GIANT_CHECK(c.frame.materials.size() == 2 && cut() == 0);
    c.scene.add(card); // used again: the same entry, cut out again
    c.build();
    GIANT_CHECK(c.frame.materials.size() == 2 && cut() == 1);
}

GIANT_TEST("scene cells: a mesh in parts draws one instance a part, and all of them move in place") {
    Cells c;
    if (c.renderer == nullptr) return;
    const std::filesystem::path dir = std::filesystem::temp_directory_path() / "giant_scene_cells_tests";
    std::filesystem::create_directories(dir);
    const std::vector<u8> glb = geometry::testing::two_material_quad("n.png", "PNGDATA1", R"({"name":"paint","pbrMetallicRoughness":{"metallicFactor":0}})"); // ("paint" plain: white, no metal)
    std::ofstream(dir / "quad.glb", std::ios::binary)
        .write(reinterpret_cast<const char*>(glb.data()), static_cast<std::streamsize>(glb.size()));
    const MeshLibrary::Loaded loaded = c.meshes->load((dir / "quad.glb").generic_string());
    GIANT_CHECK(loaded.mesh != nullptr && loaded.mesh->parts.size() == 2);
    if (loaded.mesh == nullptr || loaded.mesh->parts.size() != 2) return;
    world::Entity e;
    e.shape = world::Shape::mesh;
    e.mesh = loaded.mesh->path;
    e.transform.position = {10.0, 0.0, 10.0};
    e.material.base_color = {0.0f, 1.0f, 0.0f};
    e.material.sway = 0.5f; // how it moves in the wind and its sides: the entity's, on every part
    e.material.flutter = 0.25f;
    e.material.two_sided = true;
    e.material.translucency = 0.3f;
    e.material.canopy = 0.6f;
    const world::EntityId id = c.scene.add(e);
    c.add(20.0, 30.0); // a cube beside it, after it in the cell
    c.build();
    std::vector<render::Instance> now = c.live();
    GIANT_CHECK(now.size() == 3);
    if (now.size() != 3) return;
    // The first part with the entity's look, the second with the file's ("paint": plain white, non-metal).
    GIANT_CHECK(now[0].mesh == loaded.mesh->parts[0].id && now[1].mesh == loaded.mesh->parts[1].id);
    GIANT_CHECK(c.frame.materials[now[0].material].base_color == Vec3(0.0f, 1.0f, 0.0f) &&
                c.frame.materials[now[1].material].base_color == Vec3(1.0f, 1.0f, 1.0f) &&
                c.frame.materials[now[1].material].metallic == 0.0f);
    GIANT_CHECK(c.frame.materials[now[0].material].sway == 0.5f && c.frame.materials[now[1].material].sway == 0.5f &&
                c.frame.materials[now[1].material].two_sided && c.frame.materials[now[2].material].sway == 0.0f);
    GIANT_CHECK(c.frame.materials[now[1].material].flutter == 0.25f && c.frame.materials[now[1].material].translucency == 0.3f &&
                c.frame.materials[now[1].material].canopy == 0.6f);
    // Grime: every part takes the entity's (automatic by its surface, or given), the cube its own.
    GIANT_CHECK(c.frame.materials[now[0].material].copy_tone == 0.1f && c.frame.materials[now[1].material].copy_tone == 0.1f);
    GIANT_CHECK(now[0].seed == now[1].seed && now[0].seed != now[2].seed);
    c.scene.modify(id)->material.surface = world::Surface::brick;
    c.build();
    std::vector<render::Instance> brick = c.live();
    GIANT_CHECK(brick.size() == 3 && c.frame.materials[brick[0].material].copy_tone == 0.03f &&
                c.frame.materials[brick[1].material].copy_tone == 0.03f && c.frame.materials[brick[2].material].copy_tone == 0.1f);
    c.scene.modify(id)->material.grime.copy_tone = 0.0f;
    c.build();
    brick = c.live();
    GIANT_CHECK(brick.size() == 3 && c.frame.materials[brick[0].material].copy_tone == 0.0f &&
                c.frame.materials[brick[1].material].copy_tone == 0.0f);
    c.scene.modify(id)->material.surface = world::Surface::standard;
    c.scene.modify(id)->material.grime.copy_tone.reset();
    c.build();
    now = c.live();
    GIANT_CHECK(now[0].position.x == 10.0 && now[1].position.x == 10.0);
    // Moved (as a walker is): both parts go with it, the cell not laid out again, the cube untouched.
    std::unordered_map<world::EntityId, world::Transform> walkers;
    world::Transform at = e.transform;
    at.position.x = 12.0;
    walkers[id] = at;
    const std::vector<world::EntityId> moved = {id};
    scene_frame(c.scene, *c.renderer, *c.meshes, c.frame, nullptr, nullptr, nullptr, nullptr, {}, nullptr, nullptr, {},
                nullptr, nullptr, moved, nullptr, &walkers);
    now = c.live();
    // (In place: the renderer is told of the two instances that changed, not of a new cell.)
    GIANT_CHECK(now.size() == 3 && c.frame.cells.size() == 1 && c.frame.cells[0].prev_version != 0 &&
                c.frame.cells[0].changed_first == 0 && c.frame.cells[0].changed_count == 2);
    if (now.size() != 3) return;
    GIANT_CHECK(now[0].position.x == 12.0 && now[1].position.x == 12.0 && now[2].position.x == 20.0);
    GIANT_CHECK(now[0].mesh == loaded.mesh->parts[0].id && now[1].mesh == loaded.mesh->parts[1].id);
}

GIANT_TEST("scene cells: a placed kit with a piece in parts moves in place, each piece's instances where it belongs") {
    Cells c;
    if (c.renderer == nullptr) return;
    const std::filesystem::path dir = std::filesystem::temp_directory_path() / "giant_scene_cells_tests";
    std::filesystem::create_directories(dir);
    const std::vector<u8> glb = geometry::testing::two_material_quad("n.png");
    std::ofstream(dir / "kit_quad.glb", std::ios::binary)
        .write(reinterpret_cast<const char*>(glb.data()), static_cast<std::streamsize>(glb.size()));
    const MeshLibrary::Loaded loaded = c.meshes->load((dir / "kit_quad.glb").generic_string());
    GIANT_CHECK(loaded.mesh != nullptr && loaded.mesh->parts.size() == 2);
    if (loaded.mesh == nullptr || loaded.mesh->parts.size() != 2) return;
    // A file not there (draws nothing), the quad in two parts, then a cube 3 m along x.
    world::Kit kit;
    kit.name = "stall";
    kit.pieces.resize(3);
    kit.pieces[0].shape = world::Shape::mesh;
    kit.pieces[0].mesh = (dir / "missing.glb").generic_string();
    kit.pieces[0].transform.position = {-3.0, 0.0, 0.0};
    kit.pieces[1].shape = world::Shape::mesh;
    kit.pieces[1].mesh = loaded.mesh->path;
    kit.pieces[2].shape = world::Shape::cube;
    kit.pieces[2].transform.position = {3.0, 0.0, 0.0};
    c.scene.kits.push_back(kit);
    world::Entity e;
    e.shape = world::Shape::kit;
    e.kit = "stall";
    e.transform.position = {10.0, 0.0, 10.0};
    const world::EntityId id = c.scene.add(e);
    c.add(20.0, 30.0);
    c.build();
    std::vector<render::Instance> now = c.live();
    GIANT_CHECK(now.size() == 4);
    if (now.size() != 4) return;
    GIANT_CHECK(now[0].mesh == loaded.mesh->parts[0].id && now[1].mesh == loaded.mesh->parts[1].id);
    GIANT_CHECK(now[0].position.x == 10.0 && now[1].position.x == 10.0 && now[2].position.x == 13.0);
    std::unordered_map<world::EntityId, world::Transform> walkers;
    world::Transform at = e.transform;
    at.position.x = 12.0;
    walkers[id] = at;
    const std::vector<world::EntityId> moved = {id};
    scene_frame(c.scene, *c.renderer, *c.meshes, c.frame, nullptr, nullptr, nullptr, nullptr, {}, nullptr, nullptr, {},
                nullptr, nullptr, moved, nullptr, &walkers);
    now = c.live();
    // In place: the three instances the kit draws, not a new cell; both parts with the quad, the cube beside.
    GIANT_CHECK(now.size() == 4 && c.frame.cells.size() == 1 && c.frame.cells[0].prev_version != 0 &&
                c.frame.cells[0].changed_first == 0 && c.frame.cells[0].changed_count == 3);
    if (now.size() != 4) return;
    GIANT_CHECK(now[0].position.x == 12.0 && now[1].position.x == 12.0 && now[2].position.x == 15.0 &&
                now[3].position.x == 20.0);
    GIANT_CHECK(now[0].mesh == loaded.mesh->parts[0].id && now[1].mesh == loaded.mesh->parts[1].id);
}

GIANT_TEST("scene cells: glows blink together, flicker apart, and one for the night waits for it") {
    Cells c;
    if (c.renderer == nullptr) return;
    const auto sign = [&](double x, world::GlowMotion motion, bool at_night) {
        world::Entity e;
        e.transform.position = {x, 3.0, 5.0};
        e.material.emissive = {4.0f, 2.0f, 1.0f};
        e.material.glow_motion = motion;
        e.material.glow_at_night = at_night;
        c.scene.add(e);
    };
    for (int i = 0; i < 16; ++i) sign(1.0 + i, world::GlowMotion::blink, false);
    for (int i = 0; i < 16; ++i) sign(1.0 + i, world::GlowMotion::flicker, false);
    sign(30.0, world::GlowMotion::steady, true);
    sign(31.0, world::GlowMotion::steady, false);
    c.build();
    // (One material for all that blinks, eight for what flickers, one each for the last two.)
    GIANT_CHECK(c.frame.moving_glows.size() == 10);
    const auto glows = [&](double seconds, float darkness) {
        lit_at_night(c.frame, darkness, seconds);
        std::set<float> found;
        for (const render::Instance& i : c.live()) found.insert(c.frame.materials[i.material].emissive.x);
        return found;
    };
    const std::set<float> on = glows(0.2, 20.0f), off = glows(0.7, -30.0f);
    GIANT_CHECK(on.count(4.0f) == 1 && on.count(0.0f) == 0 && on.size() >= 5);
    GIANT_CHECK(off.count(4.0f) == 1 && off.count(0.0f) == 1 && off.count(4.0f / 1024.0f) == 1);
}

GIANT_TEST("scene cells: a decal's glow blinks too, and two of one kit flicker each its own way") {
    Cells c;
    if (c.renderer == nullptr) return;
    world::Entity sign;
    sign.shape = world::Shape::decal;
    sign.transform.position = {5.0, 0.0, 5.0};
    sign.material.emissive = {4.0f, 2.0f, 1.0f};
    sign.material.glow_motion = world::GlowMotion::blink;
    c.scene.add(sign);
    world::Kit kit;
    kit.name = "sign";
    world::KitPiece tube;
    tube.material.emissive = {3.0f, 2.0f, 1.0f};
    tube.material.glow_motion = world::GlowMotion::flicker;
    kit.pieces.push_back(tube);
    c.scene.kits.push_back(kit);
    for (int i = 0; i < 2; ++i) {
        world::Entity e;
        e.shape = world::Shape::kit;
        e.kit = kit.name;
        e.transform.position = {10.0 + 5.0 * i, 0.0, 5.0};
        c.scene.add(e);
    }
    c.build();
    GIANT_CHECK(c.frame.decals.size() == 1 && c.live().size() == 2);
    lit_at_night(c.frame, 0.0f, 0.2);
    GIANT_CHECK(c.frame.decals[0].emissive.x == 4.0f);
    GIANT_CHECK(c.live()[0].material != c.live()[1].material);
    GIANT_CHECK(c.frame.materials[c.live()[0].material].emissive.x != c.frame.materials[c.live()[1].material].emissive.x);
    lit_at_night(c.frame, 0.0f, 0.7);
    GIANT_CHECK(c.frame.decals[0].emissive.x < 0.01f);
    c.build(); // (and with nothing made again)
    lit_at_night(c.frame, 0.0f, 1.2);
    GIANT_CHECK(c.frame.decals[0].emissive.x == 4.0f);
}

GIANT_TEST("scene cells: a lamp lit only at night comes on at dusk with the glow of what carries it, others burn on") {
    Cells c;
    if (c.renderer == nullptr) return;
    constexpr int k_lamps = 40;
    const auto lamp = [&](double x, bool at_night) {
        world::Entity e;
        e.transform.position = {x, 3.0, 5.0};
        e.material.emissive = {2.0f, 1.0f, 0.5f};
        e.lamp.on = true;
        e.lamp.intensity = 8.0f;
        e.lamp.at_night = at_night;
        return c.scene.add(e);
    };
    for (int i = 0; i < k_lamps; ++i) lamp(1.0 + i, true);
    lamp(50.0, false);
    // How many lamps the frame has at a darkness, their light in all, and the glows of the two materials.
    const auto at = [&](float darkness) {
        c.build();
        const std::span<const render::LocalLight> lights = lit_at_night(c.frame, darkness);
        float light = 0.0f, least = 1e9f, most = 0.0f;
        for (const render::LocalLight& l : lights) light += l.intensity;
        for (const render::Instance& i : c.live()) {
            const float glow = c.frame.materials[i.material].emissive.x;
            least = std::min(least, glow);
            most = std::max(most, glow);
        }
        return std::array<float, 4>{static_cast<float>(lights.size()), light, least, most};
    };
    const std::array<float, 4> day = at(-30.0f), before = at(-0.1f), dusk = at(0.3f), night = at(20.0f), again = at(-30.0f);
    GIANT_CHECK(day[0] == 1.0f && day[1] == 8.0f && day[2] == 0.0f && day[3] == 2.0f);
    GIANT_CHECK(night[0] == k_lamps + 1.0f && night[1] == 8.0f * (k_lamps + 1) && night[2] == 2.0f);
    // At dusk each is part way up, its light and the glow of what carries it alike.
    GIANT_CHECK(before == day);
    GIANT_CHECK(dusk[0] == k_lamps + 1.0f && std::abs(dusk[1] - (8.0f + k_lamps * 4.0f)) < 0.01f);
    GIANT_CHECK(std::abs(dusk[2] - 1.0f) < 0.001f && dusk[3] == 2.0f);
    GIANT_CHECK(again == day);
    // A placed kit's lamp too (a street lamp): by day its glass is dark and gives no light.
    const std::optional<world::Kit> street = roadside_kit("roadside street lamp");
    GIANT_CHECK(street.has_value());
    if (!street) return;
    c.scene.kits.push_back(*street);
    world::Entity stands;
    stands.shape = world::Shape::kit;
    stands.kit = street->name;
    stands.transform.position = {20.0, 0.0, 20.0};
    c.scene.add(stands);
    GIANT_CHECK(at(-30.0f)[0] == 1.0f && at(20.0f)[0] == k_lamps + 2.0f);
    const auto glows = [&](float darkness) {
        c.build();
        lit_at_night(c.frame, darkness);
        int n = 0;
        for (const render::Instance& i : c.live()) n += i.position.x > 15.0 && i.position.z > 15.0 && !(c.frame.materials[i.material].emissive == Vec3{}) ? 1 : 0;
        return n;
    };
    GIANT_CHECK(glows(-30.0f) == 0 && glows(20.0f) >= 1);
    // By the sun and the cloud: day at noon, dark after sunset, sooner under an overcast sky.
    GIANT_CHECK(darkness_out(60.0f, 0.0f) < -10.0f && darkness_out(-5.0f, 0.0f) > 5.0f);
    GIANT_CHECK(darkness_out(8.0f, 0.2f) < -2.0f && darkness_out(8.0f, 1.0f) > 2.0f);
    GIANT_CHECK(darkness_out(std::numeric_limits<float>::quiet_NaN(), 2.0f) < 0.0f);
    // Kept in the scene's file.
    world::Scene back;
    GIANT_CHECK(!world::load_scene(world::save_scene(c.scene), back).has_value());
    int kept = 0;
    for (const world::Entity& e : back.entities()) kept += e.lamp.at_night ? 1 : 0;
    GIANT_CHECK(kept == k_lamps);
}

GIANT_TEST("scene cells: a ground layer a trail is painted with turns to mud in rain by itself, or as it is told") {
    Cells c;
    if (c.renderer == nullptr) return;
    c.scene.terrain.material.layers.resize(3);
    const auto mud = [&](usize layer) {
        c.build();
        return layer < c.frame.terrain_layers.size() ? c.frame.terrain_layers[layer].mud : -1.0f;
    };
    GIANT_CHECK(mud(0) == 0.0f && mud(1) == 0.0f && mud(2) == 0.0f);
    world::RecipeStep trail;
    trail.kind = world::RecipeStepKind::path;
    trail.surface = world::PathSurface::trail;
    trail.layer = 2;
    c.scene.recipe.steps = {trail};
    GIANT_CHECK(mud(0) == 0.0f && mud(1) == 0.0f && mud(2) == 1.0f);
    c.scene.terrain.material.layers[2].mud = 0.0f; // (a gravel path)
    c.scene.terrain.material.layers[1].mud = 0.6f;
    GIANT_CHECK(mud(1) == 0.6f && mud(2) == 0.0f);
    c.scene.recipe.steps[0].enabled = false;
    c.scene.terrain.material.layers[2].mud = -1.0f;
    GIANT_CHECK(mud(2) == 0.0f);
}

GIANT_TEST("mesh parts: triangles with no material are a part of their own; more than thirty-two materials draw whole") {
    Cells c;
    if (c.renderer == nullptr) return;
    const std::filesystem::path dir = std::filesystem::temp_directory_path() / "giant_scene_cells_tests";
    std::filesystem::create_directories(dir);
    // The quad with its two "rust" triangles given no material (the same length of text).
    {
        const std::vector<u8> glb = geometry::testing::two_material_quad("n.png");
        std::string text(glb.begin(), glb.end());
        const std::string from = R"("indices":3,"material":1})";
        const usize at = text.find(from);
        GIANT_CHECK(at != std::string::npos);
        if (at == std::string::npos) return;
        text.replace(at, from.size(), R"("indices":3,"extras":{} })");
        std::ofstream(dir / "bare_quad.glb", std::ios::binary).write(text.data(), static_cast<std::streamsize>(text.size()));
    }
    const MeshLibrary::Loaded bare = c.meshes->load((dir / "bare_quad.glb").generic_string());
    GIANT_CHECK(bare.mesh != nullptr && bare.mesh->parts.size() == 2);
    if (bare.mesh == nullptr || bare.mesh->parts.size() != 2) return;
    // Most triangles first: the two with no material (no name, no look, so the file has none
    // for entities to take), then "paint".
    GIANT_CHECK(bare.mesh->parts[0].name.empty() && bare.mesh->parts[0].triangles == 2 && !bare.mesh->parts[0].material &&
                bare.mesh->parts[1].name == "paint" && bare.mesh->parts[1].material && !bare.mesh->material &&
                !bare.mesh->whole_material);
    world::Entity e;
    e.shape = world::Shape::mesh;
    e.mesh = bare.mesh->path;
    e.material.base_color = {0.0f, 0.0f, 1.0f};
    c.scene.add(e);
    c.build();
    std::vector<render::Instance> now = c.live();
    GIANT_CHECK(now.size() == 2);
    if (now.size() != 2) return;
    GIANT_CHECK(c.frame.materials[now[0].material].base_color == Vec3(0.0f, 0.0f, 1.0f) &&
                c.frame.materials[now[1].material].base_color == Vec3(1.0f, 1.0f, 1.0f));

    // One triangle a material: thirty-two are still in parts, thirty-three are drawn whole (and says so).
    // (`names`: the materials', one each; a null one has no name.)
    const auto many_named = [&](const std::string& file, const std::vector<const char*>& names) {
        const u32 materials = static_cast<u32>(names.size());
        std::vector<u8> bin;
        geometry::testing::append(bin, std::vector<float>{0, 0, 0, 1, 0, 0, 1, 1, 0});
        geometry::testing::append(bin, std::vector<u32>{0, 1, 2});
        std::string primitives, list;
        for (u32 m = 0; m < materials; ++m) {
            primitives += std::string(m == 0 ? "" : ",") + R"({"attributes":{"POSITION":0},"indices":1,"material":)" +
                          std::to_string(m) + "}";
            list += std::string(m == 0 ? "" : ",") +
                    (names[m] != nullptr ? R"({"name":")" + std::string(names[m]) + R"("})" : std::string("{}"));
        }
        const std::string json =
            R"({"asset":{"version":"2.0"},"scene":0,"scenes":[{"nodes":[0]}],"nodes":[{"mesh":0}],)"
            R"("meshes":[{"primitives":[)" + primitives + R"(]}],"materials":[)" + list + R"(],)"
            R"("buffers":[{"byteLength":48}],)"
            R"("bufferViews":[{"buffer":0,"byteOffset":0,"byteLength":36},{"buffer":0,"byteOffset":36,"byteLength":12}],)"
            R"("accessors":[{"bufferView":0,"componentType":5126,"count":3,"type":"VEC3","min":[0,0,0],"max":[1,1,0]},)"
            R"({"bufferView":1,"componentType":5125,"count":3,"type":"SCALAR"}]})";
        const std::vector<u8> glb = geometry::testing::make_glb(json, bin);
        const std::filesystem::path path = dir / (file + ".glb");
        std::ofstream(path, std::ios::binary)
            .write(reinterpret_cast<const char*>(glb.data()), static_cast<std::streamsize>(glb.size()));
        return c.meshes->load(path.generic_string());
    };
    const auto many = [&](u32 materials) {
        std::vector<std::string> made;
        for (u32 m = 0; m < materials; ++m) made.push_back("m" + std::to_string(m));
        std::vector<const char*> names;
        for (const std::string& name : made) names.push_back(name.c_str());
        return many_named("many" + std::to_string(materials), names);
    };
    const MeshLibrary::Loaded most = many(32);
    GIANT_CHECK(most.mesh != nullptr && most.mesh->parts.size() == 32 && most.mesh->file_materials == 32);
    // Scattered in parts up to eight; more is the whole mesh with one look, one instance a copy.
    GIANT_CHECK(most.mesh != nullptr && most.mesh->scattered_parts == 0 && most.mesh->whole_material);
    const MeshLibrary::Loaded eight = many(8), nine = many(9);
    GIANT_CHECK(eight.mesh != nullptr && eight.mesh->scattered_parts == 8);
    GIANT_CHECK(nine.mesh != nullptr && nine.mesh->parts.size() == 9 && nine.mesh->scattered_parts == 0);
    // A flower on a stem, the stem the shorter: both bend in the wind by the whole plant's height
    // (each by its own, they came apart).
    {
        std::vector<u8> bin;
        geometry::testing::append(bin, std::vector<float>{0, 0, 0, 0.1f, 0, 0, 0, 0.9f, 0, 0, 0.8f, 0, 0.1f, 0.8f, 0, 0, 1.3f, 0});
        geometry::testing::append(bin, std::vector<u32>{0, 1, 2, 3, 4, 5});
        const std::string json =
            R"({"asset":{"version":"2.0"},"scene":0,"scenes":[{"nodes":[0]}],"nodes":[{"mesh":0}],)"
            R"("meshes":[{"primitives":[{"attributes":{"POSITION":0},"indices":1,"material":0},)"
            R"({"attributes":{"POSITION":0},"indices":2,"material":1}]}],"materials":[{"name":"stem"},{"name":"flower"}],)"
            R"("buffers":[{"byteLength":96}],)"
            R"("bufferViews":[{"buffer":0,"byteOffset":0,"byteLength":72},{"buffer":0,"byteOffset":72,"byteLength":24}],)"
            R"("accessors":[{"bufferView":0,"componentType":5126,"count":6,"type":"VEC3","min":[0,0,0],"max":[0.1,1.3,0]},)"
            R"({"bufferView":1,"componentType":5125,"count":3,"type":"SCALAR"},)"
            R"({"bufferView":1,"byteOffset":12,"componentType":5125,"count":3,"type":"SCALAR"}]})";
        const std::vector<u8> glb = geometry::testing::make_glb(json, bin);
        std::ofstream(dir / "flower.glb", std::ios::binary)
            .write(reinterpret_cast<const char*>(glb.data()), static_cast<std::streamsize>(glb.size()));
        const MeshLibrary::Loaded plant = c.meshes->load((dir / "flower.glb").generic_string());
        GIANT_CHECK(plant.mesh != nullptr && plant.mesh->parts.size() == 2);
        if (plant.mesh != nullptr && plant.mesh->parts.size() == 2) {
            for (const MeshLibrary::Part& part : plant.mesh->parts) GIANT_CHECK(std::fabs(c.renderer->mesh_top(part.id) - 1.3f) < 1e-5f);
        }
    }
    // Materials with no names: every part still has a name of its own.
    const MeshLibrary::Loaded unnamed = many_named("unnamed", {nullptr, nullptr, nullptr});
    GIANT_CHECK(unnamed.mesh != nullptr && unnamed.mesh->parts.size() == 3);
    if (unnamed.mesh != nullptr && unnamed.mesh->parts.size() == 3) {
        GIANT_CHECK(unnamed.mesh->parts[0].name.empty() && unnamed.mesh->parts[1].name == " (2)" &&
                    unnamed.mesh->parts[2].name == " (3)");
    }
    // Names alike get a number no material of the file has: the one the file calls "a (2)" keeps it.
    const MeshLibrary::Loaded alike = many_named("alike", {"a", "a", "a (2)", "a"});
    GIANT_CHECK(alike.mesh != nullptr && alike.mesh->parts.size() == 4);
    if (alike.mesh != nullptr && alike.mesh->parts.size() == 4) {
        GIANT_CHECK(alike.mesh->parts[0].name == "a" && alike.mesh->parts[1].name == "a (3)" &&
                    alike.mesh->parts[2].name == "a (2)" && alike.mesh->parts[3].name == "a (4)");
    }
    const MeshLibrary::Loaded over = many(33);
    GIANT_CHECK(over.mesh != nullptr && over.mesh->parts.empty() && over.mesh->file_materials == 33 &&
                over.mesh->material && over.mesh->whole_material == over.mesh->material);
    if (over.mesh == nullptr) return;
    bool told = false;
    for (const std::string& w : over.mesh->warnings) told = told || w.find("too many to draw each as a part") != std::string::npos;
    GIANT_CHECK(told);
    world::Entity whole;
    whole.shape = world::Shape::mesh;
    whole.mesh = over.mesh->path;
    whole.transform.position = {5.0, 0.0, 0.0};
    c.scene.add(whole);
    c.build();
    now = c.live();
    GIANT_CHECK(now.size() == 3 && now[2].mesh == over.mesh->id);
}

GIANT_TEST("mesh parts: a file whose materials are woven through each other is warned of") {
    Cells c;
    if (c.renderer == nullptr) return;
    const std::filesystem::path dir = std::filesystem::temp_directory_path() / "giant_scene_cells_tests";
    std::filesystem::create_directories(dir);
    // A 64 x 64 grid, 8192 triangles; `checkered`: the squares' materials turn about, so every
    // corner is on a seam. Else two halves: one seam of 65 corners.
    const auto grid = [&](bool checkered) {
        const u32 n = 64;
        std::vector<float> positions;
        for (u32 j = 0; j <= n; ++j) {
            for (u32 i = 0; i <= n; ++i) {
                positions.insert(positions.end(), {static_cast<float>(i), 0.0f, static_cast<float>(j)});
            }
        }
        std::vector<u32> indices[2];
        for (u32 j = 0; j < n; ++j) {
            for (u32 i = 0; i < n; ++i) {
                const u32 a = j * (n + 1) + i;
                std::vector<u32>& to = indices[checkered ? (i + j) % 2 : (i < n / 2 ? 0 : 1)];
                to.insert(to.end(), {a, a + n + 1, a + n + 2, a, a + n + 2, a + 1});
            }
        }
        std::vector<u8> bin;
        geometry::testing::append(bin, positions);
        geometry::testing::append(bin, indices[0]);
        geometry::testing::append(bin, indices[1]);
        const usize p = positions.size() * 4, a = indices[0].size() * 4, b = indices[1].size() * 4;
        const std::string json =
            R"({"asset":{"version":"2.0"},"scene":0,"scenes":[{"nodes":[0]}],"nodes":[{"mesh":0}],)"
            R"("meshes":[{"primitives":[{"attributes":{"POSITION":0},"indices":1,"material":0},)"
            R"({"attributes":{"POSITION":0},"indices":2,"material":1}]}],)"
            R"("materials":[{"name":"dark"},{"name":"light"}],)"
            R"("buffers":[{"byteLength":)" + std::to_string(bin.size()) + R"(}],)"
            R"("bufferViews":[{"buffer":0,"byteOffset":0,"byteLength":)" + std::to_string(p) +
            R"(},{"buffer":0,"byteOffset":)" + std::to_string(p) + R"(,"byteLength":)" + std::to_string(a) +
            R"(},{"buffer":0,"byteOffset":)" + std::to_string(p + a) + R"(,"byteLength":)" + std::to_string(b) + R"(}],)"
            R"("accessors":[{"bufferView":0,"componentType":5126,"count":)" + std::to_string(positions.size() / 3) +
            R"(,"type":"VEC3","min":[0,0,0],"max":[64,0,64]},)"
            R"({"bufferView":1,"componentType":5125,"count":)" + std::to_string(indices[0].size()) + R"(,"type":"SCALAR"},)"
            R"({"bufferView":2,"componentType":5125,"count":)" + std::to_string(indices[1].size()) + R"(,"type":"SCALAR"}]})";
        const std::vector<u8> glb = geometry::testing::make_glb(json, bin);
        const std::filesystem::path path = dir / (checkered ? "checkered.glb" : "halves.glb");
        std::ofstream(path, std::ios::binary)
            .write(reinterpret_cast<const char*>(glb.data()), static_cast<std::streamsize>(glb.size()));
        return c.meshes->load(path.generic_string());
    };
    const auto seam_warnings = [](const MeshLibrary::Mesh& m) {
        usize told = 0;
        for (const std::string& w : m.warnings) told += w.find("where it meets other materials") != std::string::npos ? usize{1} : usize{0};
        return told;
    };
    const MeshLibrary::Loaded halves = grid(false);
    GIANT_CHECK(halves.mesh != nullptr && halves.mesh->parts.size() == 2 && seam_warnings(*halves.mesh) == 0);
    const MeshLibrary::Loaded checkered = grid(true);
    GIANT_CHECK(checkered.mesh != nullptr && checkered.mesh->parts.size() == 2 && seam_warnings(*checkered.mesh) == 2);
}

GIANT_TEST("scene cells: how things turn with the year goes from the scene to what is drawn, near as from afar") {
    // Every kind of material: drawn near it turns as the far scatter's shapes say (world::turns_as).
    Cells c;
    if (c.renderer == nullptr) return;
    std::vector<world::Material> all;
    for (u32 k = 0; k < 256; ++k) {
        world::Material m;
        m.base_color = {static_cast<float>(k) / 256.0f, 0.5f, 0.1f};
        m.two_sided = (k & 1u) != 0u;
        m.canopy = (k & 2u) != 0u ? 0.5f : 0.0f;
        m.alpha_cutoff = (k & 4u) != 0u ? 0.5f : 0.0f;
        m.translucency = (k & 8u) != 0u ? 0.5f : 0.0f;
        m.sway = (k & 16u) != 0u ? 1.0f : 0.0f;
        m.flutter = (k & 32u) != 0u ? 1.0f : 0.0f;
        m.season = static_cast<world::SeasonTurn>(k >> 6);
        world::Entity e;
        e.transform.position = {1.0 + static_cast<double>(k % 16) * 3.0, 0.0, 1.0 + static_cast<double>(k / 16) * 3.0};
        e.material = m;
        c.scene.add(e);
        all.push_back(m);
    }
    c.build();
    const std::vector<render::Instance> drawn = c.live();
    GIANT_CHECK(drawn.size() == all.size());
    usize same = 0;
    for (const render::Instance& i : drawn) {
        const render::Material& r = c.frame.materials[i.material];
        const usize k = static_cast<usize>(std::lround(r.base_color.x * 256.0f));
        if (k < all.size() && static_cast<int>(render::turns_as(r)) == static_cast<int>(world::turns_as(all[k], ""))) ++same;
    }
    GIANT_CHECK(same == all.size());
    // By its file's name; another file of the same looks turns (a material each); a part's own word over the
    // entity's, and the entity's over the name.
    const std::filesystem::path dir = std::filesystem::temp_directory_path() / "giant_scene_cells_season_tests";
    std::filesystem::create_directories(dir);
    const std::vector<u8> glb = geometry::testing::two_material_quad("n.png", "PNGDATA1", R"({"name":"paint","pbrMetallicRoughness":{"metallicFactor":0}})");
    Cells t;
    std::vector<world::EntityId> ids;
    for (const char* name : {"pine.glb", "oak.glb"}) {
        std::ofstream(dir / name, std::ios::binary).write(reinterpret_cast<const char*>(glb.data()), static_cast<std::streamsize>(glb.size()));
        const MeshLibrary::Loaded loaded = t.meshes->load((dir / name).generic_string());
        GIANT_CHECK(loaded.mesh != nullptr && loaded.mesh->parts.size() == 2);
        if (loaded.mesh == nullptr) return;
        world::Entity e;
        e.shape = world::Shape::mesh;
        e.mesh = loaded.mesh->path;
        e.transform.position = {ids.empty() ? 10.0 : 20.0, 0.0, 10.0};
        e.material.two_sided = true;
        e.material.canopy = 0.5f;
        ids.push_back(t.scene.add(e));
    }
    const auto turns = [&] {
        t.build();
        std::vector<render::SeasonTurn> out;
        for (const render::Instance& i : t.live()) out.push_back(render::turns_as(t.frame.materials[i.material]));
        return out;
    };
    using S = render::SeasonTurn;
    GIANT_CHECK((turns() == std::vector<S>{S::evergreen, S::evergreen, S::leaves, S::leaves}));
    t.scene.modify(ids[0])->material.season = world::SeasonTurn::grass;
    GIANT_CHECK((turns() == std::vector<S>{S::grass, S::grass, S::leaves, S::leaves}));
    world::PartLook look;
    look.name = t.meshes->find_normalized(t.scene.find(ids[1])->mesh)->parts[1].name;
    look.material.two_sided = true;
    look.material.canopy = 0.5f;
    look.material.season = world::SeasonTurn::evergreen;
    t.scene.modify(ids[1])->parts = {look};
    GIANT_CHECK((turns() == std::vector<S>{S::grass, S::grass, S::leaves, S::evergreen}));
}
