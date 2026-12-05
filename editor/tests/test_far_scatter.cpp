// Far scatter: past where placements are drawn one by one, a cell's are one
// canopy, made on a worker from the rules and the ground, with no point kept.
#include "../src/far_scatter.h"

#include "giant_test.h"

#include <chrono>
#include <cmath>
#include <thread>

using namespace giant;
using namespace giant::editor;
using world::CellCoord;
using world::Terrain;

namespace {

void flat(Terrain& t, i32 x0, i32 z0, i32 x1, i32 z1, float height = 0.0f) {
    t.set_samples(16);
    for (i32 z = z0; z <= z1; ++z) {
        for (i32 x = x0; x <= x1; ++x) t.set({x, z}, Terrain::Heights(256, height));
    }
}

// Spheres four metres across (they stand two metres over the ground).
world::ScatterLayer stones(float spacing = 8.0f) {
    world::ScatterLayer l;
    l.name = "stones";
    l.spacing = spacing;
    world::ScatterItem i;
    i.shape = world::Shape::sphere;
    i.scale_min = i.scale_max = 4.0f;
    i.material.base_color = {0.2f, 0.6f, 0.1f};
    l.items = {i};
    return l;
}

struct Bench {
    world::Scene scene;
    ScatterPlacer placer;
    FarScatter canopies{nullptr};
    DVec3 camera{32.0, 0.0, 32.0};
    Bench() {
        placer.radius = 100.0; // (cells (-1..1) are the placer's)
        canopies.radius = 400.0;
    }
    void settle() {
        placer.camera = camera;
        placer.finish(scene, scene.terrain.take_changes());
        canopies.finish(scene, placer, nullptr, camera, nullptr, nullptr);
    }
};

} // namespace

GIANT_TEST("far scatter: cells past the placer's radius hold a canopy, those it draws hold none") {
    Bench b;
    flat(b.scene.terrain, -10, -10, 10, 10, 3.0f);
    b.scene.scatter = {stones()};
    b.settle();
    const FarScatterStats s = b.canopies.stats();
    GIANT_CHECK(s.tiles > 100 && s.building == 0 && s.made > 0 && s.points == u64{s.tiles} * 64);
    // Near: the placer's own, no canopy. Past its radius, out to the far radius: a canopy; beyond: none.
    GIANT_CHECK(b.placer.find({0, 0}) != nullptr && b.canopies.find({0, 0}) == nullptr && b.canopies.find({1, 0}) == nullptr);
    const world::Canopy* c = b.canopies.find({3, 0});
    GIANT_CHECK(c != nullptr && c->points == 64 && b.placer.find({3, 0}) == nullptr);
    if (c != nullptr) {
        const world::CanopyColumn& col = c->columns[10];
        GIANT_CHECK(std::fabs(col.ground - 3.0f) < 1e-4f && std::fabs(col.height - 2.0f) < 1e-4f && std::fabs(col.color.y - 0.6f) < 1e-4f &&
                    col.cover > 0.1f && col.cover < 0.3f);
    }
    GIANT_CHECK(b.canopies.find({5, 0}) != nullptr && b.canopies.find({7, 0}) == nullptr && b.canopies.find({-6, -1}) != nullptr);
    // The far field must begin by the placer's radius less half a cell's diagonal.
    GIANT_CHECK(b.canopies.far_field_limit() < 100.0 - 45.0 && b.canopies.far_field_limit() > 100.0 - 48.0);
    // Settled: another update makes nothing.
    const u64 made = s.made;
    b.settle();
    GIANT_CHECK(b.canopies.stats().made == made);
}

GIANT_TEST("far scatter: canopies follow the camera, the rules and the ground") {
    Bench b;
    flat(b.scene.terrain, -20, -10, 20, 10, 3.0f);
    b.scene.scatter = {stones()};
    b.settle();
    GIANT_CHECK(b.canopies.find({3, 0}) != nullptr && b.canopies.find({12, 0}) == nullptr);
    // The camera moves 640 m along x: the cells it left are let go, those ahead come, the one under it is the placer's.
    b.camera.x += 640.0;
    b.settle();
    GIANT_CHECK(b.canopies.find({3, 0}) == nullptr && b.canopies.find({10, 0}) == nullptr && b.canopies.find({13, 0}) != nullptr &&
                b.canopies.find({15, 0}) != nullptr && b.placer.find({10, 0}) != nullptr);
    const u32 tiles = b.canopies.stats().tiles;
    // The ground changes under a far cell: its canopy is made again from it.
    b.scene.terrain.set({13, 0}, Terrain::Heights(256, 9.0f));
    b.settle();
    const world::Canopy* c = b.canopies.find({13, 0});
    GIANT_CHECK(c != nullptr && std::fabs(c->columns[27].ground - 9.0f) < 1e-4f && b.canopies.stats().tiles == tiles);
    // The rules change (sparser): every canopy again, fewer placements each.
    b.scene.scatter[0].spacing = 16.0f;
    b.settle();
    c = b.canopies.find({13, 0});
    GIANT_CHECK(c != nullptr && c->points == 16 && b.canopies.stats().points == u64{b.canopies.stats().tiles} * 16);
    // A layer that leaves the ground there bare: no canopy held for it.
    b.scene.scatter[0].height_max = 5.0f;
    b.settle();
    GIANT_CHECK(b.canopies.find({13, 0}) == nullptr && b.canopies.find({14, 0}) != nullptr);
    // Off, or no layers: none at all, and no limit on the far field.
    b.canopies.on = false;
    b.settle();
    GIANT_CHECK(b.canopies.stats().tiles == 0 && b.canopies.stats().groups == 0 && std::isinf(b.canopies.far_field_limit()));
    b.canopies.on = true;
    b.settle();
    GIANT_CHECK(b.canopies.stats().tiles > 0);
    b.scene.scatter.clear();
    b.settle();
    GIANT_CHECK(b.canopies.stats().tiles == 0);
}

GIANT_TEST("far scatter: a camera that jumps leaves nothing behind, and another scene starts over") {
    Bench b;
    flat(b.scene.terrain, -10, -10, 10, 10, 3.0f);
    flat(b.scene.terrain, 290, -10, 310, 10, 3.0f);
    b.scene.scatter = {stones()};
    b.settle();
    const u32 tiles = b.canopies.stats().tiles;
    GIANT_CHECK(tiles > 0 && b.canopies.find({3, 0}) != nullptr);
    b.camera.x += 300.0 * 64.0;
    b.settle();
    GIANT_CHECK(b.canopies.find({3, 0}) == nullptr && b.canopies.find({303, 0}) != nullptr && b.canopies.stats().tiles == tiles);
    // Another scene (another ground): what was held goes with it.
    world::Scene other;
    flat(other.terrain, 290, -10, 310, 10, 1.0f);
    b.scene = std::move(other);
    b.settle();
    GIANT_CHECK(b.canopies.stats().tiles == 0 && b.canopies.find({303, 0}) == nullptr);
}

GIANT_TEST("far scatter: a few groups a frame, and a frame hands over one group at least and no more than its budget") {
    Bench b;
    flat(b.scene.terrain, -10, -10, 10, 10, 3.0f);
    b.scene.scatter = {stones()};
    b.placer.camera = b.camera;
    b.placer.finish(b.scene, b.scene.terrain.take_changes());
    b.canopies.tiles_per_frame = 4;
    u32 before = 0;
    int frames = 0;
    for (; frames < 5000; ++frames) {
        b.canopies.update(b.scene, b.placer, nullptr, b.camera, nullptr, nullptr);
        const FarScatterStats s = b.canopies.stats();
        GIANT_CHECK(s.tiles <= before + 64);
        before = s.tiles;
        if (frames > 60 && s.building == 0) break;
        std::this_thread::sleep_for(std::chrono::microseconds(100));
    }
    Bench whole;
    flat(whole.scene.terrain, -10, -10, 10, 10, 3.0f);
    whole.scene.scatter = {stones()};
    whole.settle();
    GIANT_CHECK(frames < 5000 && before == whole.canopies.stats().tiles);
}

GIANT_TEST("far scatter: a smaller radius lets go of everything past it, as a fresh one would hold") {
    Bench b;
    flat(b.scene.terrain, -40, -40, 40, 40, 3.0f);
    b.scene.scatter = {stones()};
    b.canopies.radius = 2000.0;
    b.settle();
    GIANT_CHECK(b.canopies.find({25, 0}) != nullptr && b.canopies.find({-20, 20}) != nullptr);
    // (2,000 m to 400 m: the square of groups swept shrinks from six either side to three.)
    b.canopies.radius = 400.0;
    b.settle();
    Bench fresh;
    flat(fresh.scene.terrain, -40, -40, 40, 40, 3.0f);
    fresh.scene.scatter = {stones()};
    fresh.settle();
    GIANT_CHECK(b.canopies.find({25, 0}) == nullptr && b.canopies.find({-20, 20}) == nullptr && b.canopies.find({5, 0}) != nullptr &&
                b.canopies.stats().tiles == fresh.canopies.stats().tiles && b.canopies.stats().points == fresh.canopies.stats().points &&
                b.canopies.stats().groups == fresh.canopies.stats().groups);
    // The same from a radius just a little larger (no group left outside: each cell let go as the sweep meets it).
    b.canopies.radius = 300.0;
    fresh.canopies.radius = 300.0;
    b.settle();
    fresh.settle();
    GIANT_CHECK(b.canopies.stats().tiles == fresh.canopies.stats().tiles && b.canopies.stats().tiles > 0);
}

GIANT_TEST("far scatter: a cell the placer lets go has its canopy held that frame, and one it places gives it up") {
    Bench b;
    b.placer.radius = 300.0;
    b.canopies.radius = 1000.0;
    flat(b.scene.terrain, -30, -10, 30, 10, 3.0f);
    b.scene.scatter = {stones()};
    b.settle();
    // (The camera at x = 32: cell (4, 0), its centre 256 m off, is the placer's, in the ring; (5, 0) is past it.)
    GIANT_CHECK(b.placer.find({4, 0}) != nullptr && b.canopies.find({4, 0}) == nullptr && b.canopies.find_ready({4, 0}) != nullptr &&
                b.canopies.find({5, 0}) != nullptr && b.canopies.find_ready({5, 0}) == nullptr &&
                b.canopies.find_ready({2, 0}) == nullptr && b.canopies.find({2, 0}) == nullptr);
    const u64 made = b.canopies.stats().made;
    const u32 tiles = b.canopies.stats().tiles;
    // The camera steps back 64 m: the placer lets (4, 0) go, and one frame's update holds its canopy with none made.
    b.camera.x -= 64.0;
    b.placer.camera = b.camera;
    b.placer.finish(b.scene, b.scene.terrain.take_changes());
    GIANT_CHECK(b.placer.find({4, 0}) == nullptr);
    b.canopies.update(b.scene, b.placer, nullptr, b.camera, nullptr, nullptr);
    GIANT_CHECK(b.canopies.find({4, 0}) != nullptr && b.canopies.find_ready({4, 0}) == nullptr && b.canopies.stats().made == made);
    b.settle();
    GIANT_CHECK(b.canopies.find_ready({3, 0}) != nullptr);
    // And forward again: the placer places it, its tile goes at once, and a canopy is made ahead again.
    b.camera.x += 64.0;
    b.placer.camera = b.camera;
    b.placer.finish(b.scene, b.scene.terrain.take_changes());
    b.canopies.update(b.scene, b.placer, nullptr, b.camera, nullptr, nullptr);
    GIANT_CHECK(b.placer.find({4, 0}) != nullptr && b.canopies.find({4, 0}) == nullptr);
    b.settle();
    GIANT_CHECK(b.canopies.find_ready({4, 0}) != nullptr && b.canopies.stats().tiles == tiles);
}

GIANT_TEST("far scatter: a jump away and back with work waiting, ground that goes, and no budget at all") {
    Bench b;
    flat(b.scene.terrain, -10, -10, 10, 10, 3.0f);
    flat(b.scene.terrain, 290, -10, 310, 10, 3.0f);
    b.scene.scatter = {stones()};
    b.placer.camera = b.camera;
    b.placer.finish(b.scene, b.scene.terrain.take_changes());
    b.canopies.groups_in_flight = 1;
    b.canopies.tiles_per_frame = 0; // (still a group a frame)
    const auto frame = [&] {
        b.placer.camera = b.camera;
        b.placer.update(b.scene, b.scene.terrain.take_changes());
        b.canopies.update(b.scene, b.placer, nullptr, b.camera, nullptr, nullptr);
    };
    frame();
    frame();
    GIANT_CHECK(b.canopies.stats().building > 0);
    const u32 after_two = b.canopies.stats().tiles;
    b.camera.x += 300.0 * 64.0;
    frame();
    b.camera.x -= 300.0 * 64.0;
    frame();
    frame();
    GIANT_CHECK(after_two <= 64 && b.canopies.stats().tiles <= 64 * 3);
    b.canopies.groups_in_flight = FarScatter::k_groups_in_flight;
    b.canopies.tiles_per_frame = FarScatter::k_tiles_per_frame;
    b.settle();
    Bench fresh;
    flat(fresh.scene.terrain, -10, -10, 10, 10, 3.0f);
    flat(fresh.scene.terrain, 290, -10, 310, 10, 3.0f);
    fresh.scene.scatter = {stones()};
    fresh.settle();
    GIANT_CHECK(b.canopies.stats().tiles == fresh.canopies.stats().tiles && b.canopies.stats().points == fresh.canopies.stats().points &&
                b.canopies.stats().building == 0);
    // The ground under a far group goes (tiles 3 to 10 on x, its cells and those about them): so do its canopies.
    GIANT_CHECK(b.canopies.find({5, 2}) != nullptr);
    for (i32 z = -10; z <= 10; ++z) {
        for (i32 x = 3; x <= 10; ++x) b.scene.terrain.remove({x, z});
    }
    b.settle();
    GIANT_CHECK(b.canopies.find({5, 2}) == nullptr && b.canopies.find({-5, 2}) != nullptr);
    // Nothing can show them (the voxel world or its far field is off): none are made or held.
    b.canopies.can_show = false;
    b.settle();
    GIANT_CHECK(b.canopies.stats().tiles == 0 && b.canopies.stats().groups == 0 && std::isinf(b.canopies.far_field_limit()));
}

GIANT_TEST("far scatter: what each item is from afar") {
    world::Scene scene;
    world::ScatterLayer l = stones();
    world::ScatterItem tree;
    tree.shape = world::Shape::cube;
    tree.tree = world::ScatterTree{};
    world::ScatterItem flat_thing;
    flat_thing.shape = world::Shape::plane;
    l.items.push_back(tree);
    l.items.push_back(flat_thing);
    scene.scatter = {l};
    ScatterShapeMaker maker;
    const ScatterShapes shapes = maker.shapes(scene, nullptr, nullptr, nullptr);
    GIANT_CHECK(shapes.size() == 1 && shapes[0].size() == 3);
    GIANT_CHECK(shapes[0][0].radius == 0.5f && shapes[0][0].height == 0.5f && shapes[0][0].coverage == 1.0f &&
                std::fabs(shapes[0][0].color.y - 0.6f) < 1e-6f);
    GIANT_CHECK(shapes[0][1].coverage < 1.0f && shapes[0][2].height == 0.0f); // a crown lets light through; a plane has no height
}

#include "../src/editor_commands.h"

GIANT_TEST("far scatter: set_far_scatter and get_scatter's report") {
    ai::CommandRegistry commands;
    Bench b;
    EditorState state;
    state.scatter = &b.placer;
    state.far_scatter = &b.canopies;
    register_scatter_commands(commands, state);
    const auto run = [&](const char* name, const ai::Json& args = ai::Json::object()) { return commands.execute(name, args, {}); };
    flat(state.scene.terrain, -10, -10, 10, 10, 3.0f);
    state.scene.scatter = {stones()};
    const auto settle = [&] {
        b.placer.camera = b.camera;
        b.placer.finish(state.scene, state.scene.terrain.take_changes());
        b.canopies.finish(state.scene, b.placer, nullptr, b.camera, nullptr, nullptr);
    };
    settle();
    ai::CommandResult r = run("get_scatter");
    GIANT_CHECK(r.ok && r.value["far"]["on"] == true && r.value["far"]["radius"] == 400.0 && r.value["far"]["tiles"].get<u32>() > 100 &&
                r.value["far"]["building"] == 0 && r.value["far"]["points"].get<u64>() == u64{r.value["far"]["tiles"].get<u32>()} * 64 &&
                r.value["far"]["far_field_from"].get<double>() < 56.0);
    const u32 tiles = r.value["far"]["tiles"].get<u32>();
    // Nearer: fewer; off: none, and no limit on the far field; bad values refused, nothing changed.
    r = run("set_far_scatter", {{"radius", 250}});
    GIANT_CHECK(r.ok && r.value["radius"] == 250.0);
    settle();
    GIANT_CHECK(run("get_scatter").value["far"]["tiles"].get<u32>() < tiles && b.canopies.stats().tiles > 0);
    GIANT_CHECK(run("set_far_scatter", {{"on", false}}).ok);
    settle();
    r = run("get_scatter");
    GIANT_CHECK(r.value["far"]["tiles"] == 0 && r.value["far"]["far_field_from"].is_null() && r.value["far"]["on"] == false);
    GIANT_CHECK(!run("set_far_scatter", {{"radius", -1}}).ok && !run("set_far_scatter", {{"radius", 20000}}).ok &&
                !run("set_far_scatter", {{"on", 3}}).ok && !run("set_far_scatter", {{"more", 1}}).ok && b.canopies.radius == 250.0 && !b.canopies.on);
}
