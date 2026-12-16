// What stands in running water parts it (world::obstacle_flow: the current
// round it, its bow wave, wake and eddies), and the editor finds what
// stands in the water by itself (WaterRocks).
#include "../src/water_rocks.h"

#include "giant_test.h"

#include "giant/world/water.h"

#include <cmath>
#include <vector>

using namespace giant;
using namespace giant::editor;

namespace {

world::WaterObstacle rock(float radius, float flow, float covered = 0.0f) {
    world::WaterObstacle o;
    o.x = 100.0;
    o.z = -50.0;
    o.radius = radius;
    o.flow_x = flow; // downstream +x
    o.covered = covered;
    return o;
}

world::Water river() {
    world::Water w;
    w.name = "beck";
    w.kind = world::WaterKind::river;
    w.flow = 2.0f;
    w.path = {{-200.0, 0.0, 30.0f, 1.0f}, {200.0, 0.0, 30.0f, 1.0f}};
    return w;
}

world::Entity cube(world::EntityId id, DVec3 at, float size) {
    world::Entity e;
    e.id = id;
    e.name = "rock" + std::to_string(id);
    e.shape = world::Shape::cube;
    e.transform.position = at;
    e.transform.scale = {size, size, size};
    return e;
}

} // namespace

GIANT_TEST("water rocks: slow water parts round a rock as ideal flow does, never through it, nothing far off") {
    const world::WaterObstacle o = rock(1.5f, 0.1f); // too slow for a wake or eddies: the parting alone
    const double u = 0.1;
    for (int i = 0; i < 64; ++i) {
        const double a = 6.2831853 * i / 64.0;
        const double c = std::cos(a), s = std::sin(a);
        const double r = 1.5 * 1.001;
        const world::ObstacleFlow f = world::obstacle_flow(o, o.x + r * c, o.z + r * s, 12.3);
        const double vx = u + f.flow_x, vz = f.flow_z;
        GIANT_CHECK(std::fabs(vx * c + vz * s) < 0.002); // none into it
        // Round its rim: 2 U sin, as ideal flow has it.
        GIANT_CHECK(std::fabs(std::hypot(vx, vz) - 2.0 * u * std::fabs(s)) < 0.003);
    }
    // In it: pushed out (what drifted in where nothing keeps it out). Out past its reach: nothing at all.
    const world::ObstacleFlow in = world::obstacle_flow(o, o.x + 0.5, o.z + 0.2, 0.0);
    GIANT_CHECK((u + in.flow_x) * 0.5 + in.flow_z * 0.2 > 0.0);
    const world::ObstacleFlow out = world::obstacle_flow(o, o.x, o.z + 1.5 * 6.01, 0.0);
    GIANT_CHECK(out.flow_x == 0.0 && out.flow_z == 0.0 && out.height == 0.0);
    double x0, z0, x1, z1;
    world::obstacle_bounds(o, x0, z0, x1, z1);
    GIANT_CHECK(std::fabs(x0 - (o.x - 9.0)) < 1e-9 && std::fabs(z1 - (o.z + 9.0)) < 1e-9);
}

GIANT_TEST("water rocks: a bow wave at its nose, dips at its sides, a slow wake behind; turned with the current") {
    const world::WaterObstacle o = rock(1.0f, 3.0f);
    const double g = 9.81;
    const world::ObstacleFlow nose = world::obstacle_flow(o, o.x - 1.02, o.z, 5.0);
    GIANT_CHECK(nose.height > 0.8 * 9.0 / (2.0 * g) && nose.height <= 9.0 / (2.0 * g) + 1e-9);
    const world::ObstacleFlow side = world::obstacle_flow_at_phase(o, o.x, o.z + 1.05, 0.0);
    GIANT_CHECK(side.height < -0.5);
    // Two metres behind it, on its line: slower than the river (averaged over a shedding).
    double behind = 0.0;
    for (int i = 0; i < 32; ++i) behind += world::obstacle_flow_at_phase(o, o.x + 3.0, o.z, i / 32.0).flow_x / 32.0;
    GIANT_CHECK(behind < -1.0);
    // The same rock with the current coming along +z: the same field, turned.
    world::WaterObstacle turned = o;
    turned.flow_x = 0.0f;
    turned.flow_z = 3.0f;
    const world::ObstacleFlow a = world::obstacle_flow_at_phase(o, o.x + 2.0, o.z - 1.3, 0.37);
    const world::ObstacleFlow b = world::obstacle_flow_at_phase(turned, o.x + 1.3, o.z + 2.0, 0.37);
    GIANT_CHECK(std::fabs(a.flow_x - b.flow_z) < 1e-9 && std::fabs(a.flow_z - -b.flow_x) < 1e-9);
    GIANT_CHECK(std::fabs(a.height - b.height) < 1e-9);
}

GIANT_TEST("water rocks: eddies leave either side in turn, at St U / D, and dip the surface where they turn") {
    const world::WaterObstacle o = rock(1.0f, 2.0f);
    // The phase: St U / D sheddings a second (0.2 here), each side.
    GIANT_CHECK(std::fabs(world::obstacle_phase(o, 2.5) - 0.5) < 1e-9);
    GIANT_CHECK(std::fabs(world::obstacle_phase(o, 1.0e7 + 2.5) - 0.5) < 1e-6); // (late on: still smooth)
    // Across the wake on its line two of its widths down: swinging one way then the other, once a shedding.
    int turns = 0;
    double last = 0.0, most = 0.0;
    for (int i = 0; i <= 200; ++i) {
        const double v = world::obstacle_flow_at_phase(o, o.x + 5.0, o.z, i / 100.0).flow_z;
        if (i > 0 && (v > 0.0) != (last > 0.0)) ++turns;
        last = v;
        most = std::max(most, std::fabs(v));
    }
    GIANT_CHECK(turns >= 3 && turns <= 5); // two sheddings: twice each way
    GIANT_CHECK(most > 0.3);
    // An eddy's core dips the surface: at phase 0.5 the near side's newest is half a spacing down.
    const double spacing = 0.8 * 2.0 / 0.2;
    const world::ObstacleFlow core = world::obstacle_flow_at_phase(o, o.x + 1.0 + 0.5 * spacing, o.z + 1.0 * (1.0 + 0.06), 0.5);
    GIANT_CHECK(core.height < -0.05);
    // Deterministic, and nothing from bad numbers.
    const world::ObstacleFlow again = world::obstacle_flow_at_phase(o, o.x + 5.0, o.z + 0.4, 0.3);
    const world::ObstacleFlow twice = world::obstacle_flow_at_phase(o, o.x + 5.0, o.z + 0.4, 0.3);
    GIANT_CHECK(again.flow_x == twice.flow_x && again.flow_z == twice.flow_z && again.height == twice.height);
    world::WaterObstacle bad = o;
    bad.radius = std::nanf("");
    const world::ObstacleFlow none = world::obstacle_flow(bad, o.x + 2.0, o.z, 1.0);
    GIANT_CHECK(none.flow_x == 0.0 && none.flow_z == 0.0 && none.height == 0.0);
    GIANT_CHECK(world::obstacle_phase(bad, 1.0) == 0.0);
    const world::ObstacleFlow nan_here = world::obstacle_flow(o, std::nan(""), o.z, 1.0);
    GIANT_CHECK(nan_here.flow_x == 0.0 && nan_here.height == 0.0);
}

GIANT_TEST("water rocks: one just covered parts the water less and sheds no eddies; too deep, nothing") {
    const world::WaterObstacle standing = rock(1.0f, 2.0f);
    const world::WaterObstacle covered = rock(1.0f, 2.0f, 0.3f);
    const double beside_standing = world::obstacle_flow_at_phase(standing, standing.x, standing.z + 1.2, 0.0).flow_x;
    const double beside_covered = world::obstacle_flow_at_phase(covered, covered.x, covered.z + 1.2, 0.0).flow_x;
    GIANT_CHECK(beside_covered > 0.0 && beside_covered < 0.5 * beside_standing);
    // Over it the water still runs (no "in it").
    GIANT_CHECK(world::obstacle_flow_at_phase(covered, covered.x, covered.z, 0.0).flow_x > -1.0);
    // No eddies: the same at every phase.
    const double a = world::obstacle_flow_at_phase(covered, covered.x + 4.0, covered.z + 0.5, 0.1).flow_z;
    const double b = world::obstacle_flow_at_phase(covered, covered.x + 4.0, covered.z + 0.5, 0.6).flow_z;
    GIANT_CHECK(a == b);
    const world::WaterObstacle deep = rock(1.0f, 2.0f, 1.0f);
    GIANT_CHECK(world::obstacle_flow_at_phase(deep, deep.x, deep.z + 1.2, 0.0).flow_x == 0.0);
}

GIANT_TEST("water rocks: things standing in the water are found by themselves; not on land, too small, moving or hidden") {
    world::Scene scene;
    scene.water.push_back(river());
    // A 2 m block standing in the river (the surface at 1 m: its middle at 0.5), one on the bank,
    // a pebble, one moving, one hidden, one under the surface by 0.4 m, one under by 5 m.
    scene.add(cube(1, {10.0, 0.5, 0.0}, 2.0f));
    scene.add(cube(2, {10.0, 0.5, 40.0}, 2.0f));
    scene.add(cube(3, {12.0, 0.9, 3.0}, 0.2f));
    world::Entity moving = cube(4, {20.0, 0.5, 0.0}, 2.0f);
    moving.body = world::BodyKind::dynamic;
    scene.add(moving);
    world::Entity hidden = cube(5, {30.0, 0.5, 0.0}, 2.0f);
    hidden.visible = false;
    scene.add(hidden);
    scene.add(cube(6, {40.0, -0.4, 0.0}, 2.0f));
    scene.add(cube(7, {50.0, -5.0, 0.0}, 2.0f));
    WaterRocks rocks;
    rocks.update(scene, 1, nullptr, nullptr, {0.0, 0.0, 0.0});
    GIANT_CHECK(rocks.stats().found == 2 && rocks.stats().entities == 2 && rocks.stats().covered == 1);
    GIANT_CHECK(rocks.near().size() == 2);
    const world::WaterObstacle& first = rocks.near()[0];
    GIANT_CHECK(std::fabs(first.x - 10.0) < 1e-9 && std::fabs(first.z) < 1e-9);
    GIANT_CHECK(std::fabs(first.level - 1.0f) < 1e-5f && std::fabs(first.flow_x - 2.0f) < 1e-4f);
    GIANT_CHECK(std::fabs(first.radius - 2.0f * 0.5642f) < 0.01f && first.covered == 0.0f); // (a box: as wide as its area)
    GIANT_CHECK(std::fabs(rocks.near()[1].covered - 0.4f) < 1e-4f);
    // Moved onto the bank: gone the next frame. Back, and the water's version changes: found again.
    scene.modify(1)->transform.position.z = 40.0;
    rocks.update(scene, 1, nullptr, nullptr, {0.0, 0.0, 0.0});
    GIANT_CHECK(rocks.stats().found == 1);
    scene.modify(1)->transform.position.z = 0.0;
    scene.water[0].flow = 4.0f;
    rocks.update(scene, 2, nullptr, nullptr, {0.0, 0.0, 0.0});
    GIANT_CHECK(rocks.stats().found == 2 && std::fabs(rocks.near()[0].flow_x - 4.0f) < 1e-4f);
    // Hidden, then made to move: gone; shown again: back.
    scene.modify(1)->visible = false;
    rocks.update(scene, 2, nullptr, nullptr, {0.0, 0.0, 0.0});
    GIANT_CHECK(rocks.stats().found == 1);
    scene.modify(1)->visible = true;
    scene.modify(1)->body = world::BodyKind::dynamic;
    rocks.update(scene, 2, nullptr, nullptr, {0.0, 0.0, 0.0});
    GIANT_CHECK(rocks.stats().found == 1);
    scene.modify(1)->body = world::BodyKind::fixed;
    rocks.update(scene, 2, nullptr, nullptr, {0.0, 0.0, 0.0});
    GIANT_CHECK(rocks.stats().found == 2);
    // Removed (the list changes): gone.
    scene.remove(6);
    rocks.update(scene, 2, nullptr, nullptr, {0.0, 0.0, 0.0});
    GIANT_CHECK(rocks.stats().found == 1 && rocks.stats().covered == 0);
    // Far from the camera: none. Turned off: none.
    rocks.update(scene, 2, nullptr, nullptr, {5000.0, 0.0, 0.0});
    GIANT_CHECK(rocks.stats().found == 0 && rocks.near().empty());
    rocks.set_settings({false});
    rocks.update(scene, 2, nullptr, nullptr, {0.0, 0.0, 0.0});
    GIANT_CHECK(rocks.near().empty() && rocks.near_physics().empty());
}

GIANT_TEST("water rocks: the nearest for their size first, at most 32 for the renderer, 128 for physics") {
    world::Scene scene;
    scene.water.push_back(river());
    for (u32 i = 0; i < 200; ++i) scene.add(cube(i + 1, {-190.0 + 1.9 * i, 0.5, 5.0}, 1.0f));
    // A big one far off counts as near as a small one close by.
    scene.add(cube(500, {150.0, 0.5, -8.0}, 12.0f));
    WaterRocks rocks;
    rocks.update(scene, 1, nullptr, nullptr, {0.0, 0.0, 0.0});
    GIANT_CHECK(rocks.stats().found == 201);
    GIANT_CHECK(rocks.near().size() == WaterRocks::k_most && rocks.near_physics().size() == WaterRocks::k_most_physics);
    bool big = false;
    for (const world::WaterObstacle& o : rocks.near()) big = big || o.radius > 5.0f;
    GIANT_CHECK(big);
    for (const world::WaterObstacle& o : rocks.near()) GIANT_CHECK(o.radius > 5.0f || std::fabs(o.x) < 40.0);
}

GIANT_TEST("water rocks: obstacle_of takes a round thing's width where the surface cuts it") {
    world::Water w = river();
    const std::vector<world::Water> water{w};
    world::Transform t;
    t.position = {0.0, 1.0, 0.0}; // its middle at the surface: its widest
    const std::optional<world::WaterObstacle> mid = WaterRocks::obstacle_of(water, {-1.0f, -1.0f, -1.0f}, {1.0f, 1.0f, 1.0f}, t, true);
    GIANT_CHECK(mid && std::fabs(mid->radius - 1.0f) < 1e-5f);
    t.position.y = 1.0 - 0.8; // the surface 0.8 up its 1 m half height: 0.6 wide there
    const std::optional<world::WaterObstacle> high = WaterRocks::obstacle_of(water, {-1.0f, -1.0f, -1.0f}, {1.0f, 1.0f, 1.0f}, t, true);
    GIANT_CHECK(high && std::fabs(high->radius - 0.6f) < 1e-4f);
    t.position.y = 3.0; // over the water
    GIANT_CHECK(!WaterRocks::obstacle_of(water, {-1.0f, -1.0f, -1.0f}, {1.0f, 1.0f, 1.0f}, t, true));
}
