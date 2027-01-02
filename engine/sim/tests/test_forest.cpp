// Trees that fall: trunks stand near the camera, topple when struck hard
// enough, fall onto what is there, and stand again on reset.
#include "giant/sim/forest.h"
#include "giant/sim/scene_physics.h"

#include "giant_test.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <unordered_map>
#include <vector>

using namespace giant;
using namespace giant::sim;
using world::CellCoord;

namespace {

// A ground slab 400 m across, its top through the origin, falling `slope` degrees towards +x.
void ground(PhysicsWorld& physics, double slope = 0.0) {
    BodyDesc g;
    g.parts.push_back({BoxShape{{200.0f, 0.5f, 200.0f}}});
    const double turn = slope * 3.14159265358979 / 180.0;
    g.position = {-0.5 * std::sin(turn), -0.5 * std::cos(turn), 0.0};
    g.rotation = Quat{0.0f, 0.0f, static_cast<float>(-std::sin(0.5 * turn)), static_cast<float>(std::cos(0.5 * turn))};
    physics.add(g);
}

TreeSpot tree(u32 point, DVec3 foot, float strength = world::k_default_tree_strength) {
    TreeSpot s;
    s.point = point;
    s.at.position = foot;
    s.strength = strength;
    return s;
}

void run(PhysicsWorld& physics, Forest& forest, int steps) {
    for (int i = 0; i < steps; ++i) {
        physics.step(PhysicsWorld::k_step_seconds);
        forest.after_step();
    }
}

const FallenTree* fallen(const Forest& forest, CellCoord cell, u32 point) {
    const auto it = forest.fallen().find(cell);
    if (it == forest.fallen().end()) return nullptr;
    for (const FallenTree& t : it->second.trees) {
        if (t.point == point) return &t;
    }
    return nullptr;
}

// How far the tree's trunk leans from upright (degrees).
float lean(const world::Transform& at) {
    const Vec3 up = rotate(at.rotation, Vec3{0.0f, 1.0f, 0.0f});
    return std::acos(std::clamp(up.y, -1.0f, 1.0f)) * 57.29578f;
}

} // namespace

GIANT_TEST("forest: trunks stand near the camera within the budget, go far off, and a cell is forgotten") {
    JobSystem jobs(2);
    PhysicsWorld physics(jobs);
    ForestSettings settings;
    settings.radius = 100.0;
    settings.trunks_per_sync = 3;
    Forest forest(physics, settings);
    std::vector<TreeSpot> trees;
    for (u32 i = 0; i < 5; ++i) trees.push_back(tree(i, {10.0 + 8.0 * i, 0.0, 10.0}));
    GIANT_CHECK(forest.wants({0, 0}, {0.0, 0.0, 0.0}));
    GIANT_CHECK(!forest.wants({10, 0}, {0.0, 0.0, 0.0}));
    forest.set_cell({0, 0}, 7, trees);
    GIANT_CHECK(forest.serial({0, 0}) == 7);
    forest.sync({0.0, 0.0, 0.0});
    GIANT_CHECK(physics.size() == 3); // the budget
    GIANT_CHECK(forest.stats().waiting == 2);
    forest.sync({0.0, 0.0, 0.0});
    GIANT_CHECK(physics.size() == 5);
    GIANT_CHECK(forest.stats().trunks == 5);
    GIANT_CHECK(forest.body_of({0, 0}, 2) != k_no_body);
    // The trunk is a capsule up from the foot: a ray across it at 5 m hits.
    const auto hit = physics.raycast({18.0, 5.0, 0.0}, {0.0f, 0.0f, 1.0f}, 100.0);
    GIANT_CHECK(hit.has_value() && hit->body == forest.body_of({0, 0}, 1));
    GIANT_CHECK(hit.has_value() && std::fabs(hit->point.z - 9.75) < 0.01);
    GIANT_CHECK(forest.tree_of(hit->body).has_value() && forest.tree_of(hit->body)->point == 1);
    // Placed again: the old trunks go within the budget, the new follow.
    forest.set_cell({0, 0}, 8, trees);
    GIANT_CHECK(physics.size() == 5 && forest.stats().trunks == 0);
    forest.sync({0.0, 0.0, 0.0});
    GIANT_CHECK(physics.size() == 2); // three old ones gone, the budget spent
    forest.sync({0.0, 0.0, 0.0});
    GIANT_CHECK(physics.size() == 1 && forest.stats().trunks == 1);
    forest.flush({0.0, 0.0, 0.0});
    GIANT_CHECK(physics.size() == 5 && forest.stats().trunks == 5);
    // Far off: let go (the cell forgotten at once), the bodies leaving within the budget.
    forest.sync({1000.0, 0.0, 0.0});
    GIANT_CHECK(forest.stats().trunks == 0 && forest.cells().empty() && physics.size() == 5);
    GIANT_CHECK(forest.waiting()); // bodies still to leave
    forest.sync({1000.0, 0.0, 0.0});
    GIANT_CHECK(physics.size() == 2);
    forest.sync({1000.0, 0.0, 0.0});
    GIANT_CHECK(physics.size() == 0 && !forest.waiting());
}

GIANT_TEST("forest: at most max_trunks stand, the nearest cells' first") {
    JobSystem jobs(2);
    PhysicsWorld physics(jobs);
    ForestSettings settings;
    settings.radius = 300.0;
    settings.max_trunks = 4;
    Forest forest(physics, settings);
    forest.set_cell({0, 0}, 1, {tree(0, {10.0, 0.0, 10.0}), tree(1, {20.0, 0.0, 10.0}), tree(2, {30.0, 0.0, 10.0})});
    forest.set_cell({3, 0}, 2, {tree(0, {200.0, 0.0, 10.0}), tree(1, {210.0, 0.0, 10.0}), tree(2, {220.0, 0.0, 10.0})});
    forest.flush({32.0, 0.0, 32.0});
    GIANT_CHECK(forest.stats().trunks == 4 && !forest.waiting());
    GIANT_CHECK(forest.body_of({0, 0}, 2) != k_no_body && forest.body_of({3, 0}, 1) == k_no_body);
    // Now nearer the other: it takes them from the farther.
    forest.flush({224.0, 0.0, 32.0});
    GIANT_CHECK(forest.stats().trunks == 3 && forest.body_of({3, 0}, 2) != k_no_body);
    forest.flush({224.0, 0.0, 32.0}); // the room left: the farther cell's nearest-made first
    GIANT_CHECK(forest.stats().trunks == 4 && physics.size() == 4); // the ones let go have left the world
    GIANT_CHECK(forest.body_of({0, 0}, 0) != k_no_body && forest.body_of({0, 0}, 1) == k_no_body);
}

GIANT_TEST("forest: a blow on one trunk fells it along the blow if it is hard enough, and no other") {
    JobSystem jobs(2);
    PhysicsWorld physics(jobs);
    ground(physics);
    Forest forest(physics);
    forest.set_cell({0, 0}, 1, {tree(0, {10.0, 0.0, 10.0}, 8000.0f), tree(1, {11.0, 0.0, 10.0}, 8000.0f)});
    forest.flush({0.0, 0.0, 0.0});
    const BodyId trunk = forest.body_of({0, 0}, 0);
    GIANT_CHECK(!forest.strike(trunk, {10.0, 1.0, 9.8}, {0.0f, 0.0f, 1.0f}, 7000.0f));
    GIANT_CHECK(!forest.strike(trunk, {10.0, 1.0, 9.8}, {0.0f, 0.0f, 1.0f}, NAN) && !forest.strike(k_no_body, {}, {0.0f, 0.0f, 1.0f}, 1e6f));
    GIANT_CHECK(forest.strike(trunk, {10.0, 1.0, 9.8}, {0.0f, 0.0f, 1.0f}, 20000.0f));
    GIANT_CHECK(!forest.strike(trunk, {10.0, 1.0, 9.8}, {0.0f, 0.0f, 1.0f}, 20000.0f)); // down already
    const BodyId falling = forest.body_of({0, 0}, 0);
    for (int i = 0; i < 120; ++i) {
        physics.step(1.0 / 60.0);
        forest.after_step();
    }
    const auto at = physics.state(falling);
    GIANT_CHECK(at.has_value() && at->position.z > 10.5);
    GIANT_CHECK(forest.stats().trunks == 1 && forest.body_of({0, 0}, 1) != k_no_body);
}

GIANT_TEST("forest: a tree resting on another falls on when that one is felled") {
    JobSystem jobs(2);
    PhysicsWorld physics(jobs);
    ground(physics);
    Forest forest(physics);
    // A felled toward B, 4 m off and too strong to fell: it comes to rest leaning on B.
    forest.set_cell({0, 0}, 1, {tree(0, {10.0, 0.0, 10.0}), tree(1, {14.0, 0.0, 10.0}, 1e7f)});
    forest.flush({0.0, 0.0, 0.0});
    GIANT_CHECK(forest.impact({9.0, 1.0, 10.0}, 1.5f, 1e5f) == 1);
    run(physics, forest, 300);
    const FallenTree* a = fallen(forest, {0, 0}, 0);
    GIANT_CHECK(a != nullptr && lean(a->at) > 10.0f && lean(a->at) < 60.0f && forest.stats().falling == 0);
    // B felled the other way: A, woken, falls the rest of the way.
    GIANT_CHECK(forest.impact({15.0, 1.0, 10.0}, 1.5f, 1e9f) == 1);
    run(physics, forest, 360);
    a = fallen(forest, {0, 0}, 0);
    GIANT_CHECK(a != nullptr && lean(a->at) > 75.0f);
}

GIANT_TEST("forest: a tree of its own size falling on another does not fell it: no chain through the forest") {
    JobSystem jobs(2);
    PhysicsWorld physics(jobs);
    ground(physics);
    Forest forest(physics);
    std::vector<TreeSpot> trees;
    for (u32 i = 0; i < 6; ++i) trees.push_back(tree(i, {8.0 + 6.0 * i, 0.0, 10.0}));
    forest.set_cell({0, 0}, 1, trees);
    forest.flush({0.0, 0.0, 0.0});
    GIANT_CHECK(forest.impact({7.0, 1.0, 10.0}, 1.5f, 1e5f) == 1);
    run(physics, forest, 300);
    GIANT_CHECK(forest.stats().fallen == 1 && fallen(forest, {0, 0}, 0) != nullptr);
}

GIANT_TEST("forest: a tree struck hard enough topples away from the blow and lies on the ground; a nudge does not") {
    JobSystem jobs(2);
    PhysicsWorld physics(jobs);
    ground(physics);
    Forest forest(physics);
    forest.set_cell({0, 0}, 1, {tree(0, {20.0, 0.0, 20.0})});
    forest.flush({0.0, 0.0, 0.0});
    // A 100 kg ball at 5 m/s: 500 N s, under the 8000 it takes.
    BodyDesc ball;
    ball.motion = Motion::dynamic;
    ball.parts.push_back({SphereShape{0.4f}});
    ball.mass = 100.0f;
    ball.position = {17.0, 3.0, 20.0};
    ball.linear_velocity = {5.0f, 0.0f, 0.0f};
    const BodyId nudge = physics.add(ball);
    run(physics, forest, 60);
    GIANT_CHECK(forest.stats().fallen == 0);
    GIANT_CHECK(forest.fallen().empty());
    physics.remove(nudge);
    // A 1000 kg ball at 12 m/s from the west: it falls east.
    ball.mass = 1000.0f;
    ball.linear_velocity = {12.0f, 0.0f, 0.0f};
    physics.add(ball);
    run(physics, forest, 30);
    GIANT_CHECK(forest.stats().fallen == 1);
    GIANT_CHECK(forest.stats().trunks == 0);
    GIANT_CHECK(!forest.take_redraw().empty());
    run(physics, forest, 360);
    const FallenTree* lying = fallen(forest, {0, 0}, 0);
    GIANT_CHECK(lying != nullptr);
    if (lying != nullptr) {
        GIANT_CHECK(lean(lying->at) > 75.0f); // on the ground
        const Vec3 up = rotate(lying->at.rotation, Vec3{0.0f, 1.0f, 0.0f});
        GIANT_CHECK(up.x > 0.8f); // its top to the east
        GIANT_CHECK(lying->at.position.y > -0.5 && lying->at.position.y < 1.0);
    }
    GIANT_CHECK(forest.fallen().at({0, 0}).serial == 1);
    // At rest: fixed where it lies (nothing left falling), still in the world.
    GIANT_CHECK(forest.stats().falling == 0 && forest.stats().fallen == 1);
    const auto resting = physics.state(forest.body_of({0, 0}, 0));
    GIANT_CHECK(resting.has_value() && !resting->active && lying != nullptr && length(resting->position - lying->at.position) < 1e-4);
    const auto ref = forest.tree_of(forest.body_of({0, 0}, 0));
    GIANT_CHECK(ref.has_value() && ref->fallen);
    // Reset: standing again, its trunk made again by a sync.
    forest.take_redraw();
    forest.reset();
    GIANT_CHECK(forest.fallen().empty());
    GIANT_CHECK(forest.take_redraw().size() == 1);
    GIANT_CHECK(forest.body_of({0, 0}, 0) == k_no_body);
    forest.sync({0.0, 0.0, 0.0});
    GIANT_CHECK(forest.stats().trunks == 1);
    const auto standing = physics.state(forest.body_of({0, 0}, 0));
    GIANT_CHECK(standing.has_value() && standing->position == DVec3(20.0, 0.0, 20.0));
}

GIANT_TEST("forest: impact fells trees in reach strong enough to, away from it") {
    JobSystem jobs(2);
    PhysicsWorld physics(jobs);
    ground(physics);
    Forest forest(physics);
    forest.set_cell({0, 0},
                    3,
                    {tree(0, {10.0, 0.0, 10.0}),           // 2 m from the blow: falls west
                     tree(1, {14.0, 0.0, 10.0}),           // 2 m: falls east
                     tree(2, {12.0, 0.0, 10.0 + 9.0}),     // 9 m: past the reach
                     tree(3, {12.0, 0.0, 6.0}, 1e7f)});    // too strong
    forest.flush({0.0, 0.0, 0.0});
    GIANT_CHECK(forest.impact({12.0, 1.0, 10.0}, 8.0f, 20000.0f) == 2);
    GIANT_CHECK(forest.stats().fallen == 2);
    GIANT_CHECK(forest.impact({12.0, 1.0, 10.0}, 8.0f, 20000.0f) == 0); // the fallen do not fall again
    GIANT_CHECK(forest.impact({12.0, 1.0, 10.0}, 0.0f, 20000.0f) == 0);  // bad numbers: nothing
    GIANT_CHECK(forest.impact({NAN, 1.0, 10.0}, 8.0f, 20000.0f) == 0);
    run(physics, forest, 300);
    const FallenTree* west = fallen(forest, {0, 0}, 0);
    const FallenTree* east = fallen(forest, {0, 0}, 1);
    GIANT_CHECK(west != nullptr && east != nullptr);
    if (west != nullptr && east != nullptr) {
        GIANT_CHECK(rotate(west->at.rotation, Vec3{0.0f, 1.0f, 0.0f}).x < -0.8f);
        GIANT_CHECK(rotate(east->at.rotation, Vec3{0.0f, 1.0f, 0.0f}).x > 0.8f);
    }
    GIANT_CHECK(fallen(forest, {0, 0}, 2) == nullptr);
    GIANT_CHECK(fallen(forest, {0, 0}, 3) == nullptr);
}

GIANT_TEST("forest: a falling tree fells the tree it lands on, unless that one is strong enough") {
    for (const bool strong : {false, true}) {
        JobSystem jobs(2);
        PhysicsWorld physics(jobs);
        ground(physics);
        Forest forest(physics);
        // A 20 m tree falling east onto a 10 m one 6 m away.
        TreeSpot big = tree(0, {10.0, 0.0, 10.0});
        big.height = 20.0f;
        big.trunk_radius = 0.5f;
        forest.set_cell({0, 0}, 1, {big, tree(1, {16.0, 0.0, 10.0}, strong ? 1e7f : world::k_default_tree_strength)});
        forest.flush({0.0, 0.0, 0.0});
        GIANT_CHECK(forest.impact({9.0, 1.0, 10.0}, 2.0f, 1e6f) == 1);
        run(physics, forest, 300);
        GIANT_CHECK((fallen(forest, {0, 0}, 1) != nullptr) == !strong);
        GIANT_CHECK(forest.stats().fallen == (strong ? 1u : 2u));
    }
}

GIANT_TEST("forest: a falling tree breaks the building it lands on") {
    JobSystem jobs(2);
    PhysicsWorld physics(jobs);
    ScenePhysics follow(physics);
    Forest forest(physics);
    world::Scene scene;
    world::Entity plane;
    plane.shape = world::Shape::plane;
    plane.transform.scale = {200.0f, 1.0f, 200.0f};
    scene.add(plane);
    world::Kit shed;
    shed.name = "shed";
    shed.breakable = true;
    world::KitPiece roof;
    roof.transform.position = {0.0, 3.1, 0.0};
    roof.transform.scale = {4.0f, 0.2f, 4.0f};
    for (const double x : {-1.9, 1.9}) {
        world::KitPiece wall;
        wall.transform.position = {x, 1.5, 0.0};
        wall.transform.scale = {0.2f, 3.0f, 4.0f};
        shed.pieces.push_back(wall);
    }
    shed.pieces.push_back(roof);
    scene.kits.push_back(shed);
    world::Entity e;
    e.shape = world::Shape::kit;
    e.kit = "shed";
    e.transform.position = {18.0, 0.0, 10.0};
    const world::EntityId id = scene.add(e);
    const world::SceneChanges c = scene.take_changes();
    follow.flush(scene, c.ids, c.all);
    // A 20 m tree 8 m west of the shed, felled toward it.
    TreeSpot big = tree(0, {10.0, 0.0, 10.0});
    big.height = 20.0f;
    big.trunk_radius = 0.5f;
    forest.set_cell({0, 0}, 1, {big});
    forest.flush({0.0, 0.0, 0.0});
    GIANT_CHECK(forest.impact({9.0, 1.0, 10.0}, 2.0f, 1e6f) == 1);
    for (int i = 0; i < 300; ++i) {
        physics.step(PhysicsWorld::k_step_seconds);
        follow.update_poses();
        forest.after_step();
    }
    GIANT_CHECK(follow.piece_poses().contains(id));
    GIANT_CHECK(follow.stats().loose_pieces >= 1);
}

GIANT_TEST("forest: a cell placed again stands its trees afresh; a cell gone takes its trees") {
    JobSystem jobs(2);
    PhysicsWorld physics(jobs);
    ground(physics);
    Forest forest(physics);
    forest.set_cell({0, 0}, 1, {tree(0, {10.0, 0.0, 10.0}), tree(4, {30.0, 0.0, 10.0})});
    forest.set_cell({1, 0}, 2, {}); // no trees: still known (not given again)
    forest.flush({0.0, 0.0, 0.0});
    GIANT_CHECK(forest.serial({1, 0}) == 2);
    GIANT_CHECK(forest.impact({10.0, 1.0, 9.0}, 3.0f, 1e5f) == 1);
    GIANT_CHECK(fallen(forest, {0, 0}, 0) != nullptr);
    forest.take_redraw();
    const usize bodies = physics.size();
    forest.set_cell({0, 0}, 5, {tree(0, {12.0, 0.0, 10.0})});
    GIANT_CHECK(forest.fallen().empty());
    GIANT_CHECK(forest.take_redraw().size() == 1);
    GIANT_CHECK(physics.size() == bodies - 1); // the falling one gone now, the standing one with the next sync
    forest.sync({0.0, 0.0, 0.0});
    GIANT_CHECK(physics.size() == bodies - 1); // and the new trunk made
    forest.remove_cell({0, 0});
    GIANT_CHECK(forest.serial({0, 0}) == 0);
    forest.sync({0.0, 0.0, 0.0});
    GIANT_CHECK(physics.size() == bodies - 2);
    forest.clear();
    GIANT_CHECK(physics.size() == 1); // the ground
    GIANT_CHECK(forest.cells().empty());
}

GIANT_TEST("forest: trees past what may start falling at once fall over the next steps, those past max_fallen are shrugged off") {
    JobSystem jobs(2);
    PhysicsWorld physics(jobs);
    ground(physics);
    ForestSettings settings;
    settings.topples_per_step = 3;
    settings.max_fallen = 5;
    Forest forest(physics, settings);
    std::vector<TreeSpot> trees;
    for (u32 i = 0; i < 10; ++i) trees.push_back(tree(i, {2.0 + 6.0 * i, 0.0, 30.0}));
    forest.set_cell({0, 0}, 1, trees);
    forest.flush({0.0, 0.0, 0.0});
    GIANT_CHECK(forest.impact({30.0, 1.0, 30.0}, 60.0f, 1e7f) == 3);
    GIANT_CHECK(forest.stats().shrugged == 5 && forest.stats().queued == 2); // (no more wait than may lie)
    // The hardest struck first: the three nearest the blow (x 32, 26 and 38).
    GIANT_CHECK(fallen(forest, {0, 0}, 5) && fallen(forest, {0, 0}, 4) && fallen(forest, {0, 0}, 6));
    run(physics, forest, 3); // up to max_fallen
    GIANT_CHECK(forest.stats().fallen == 5 && forest.stats().queued == 0 && forest.stats().shrugged == 5);
    GIANT_CHECK(forest.impact({30.0, 1.0, 30.0}, 60.0f, 1e7f) == 0);
    // A fallen tree far off keeps its cell (and body) while its standing trunks go.
    forest.sync({5000.0, 0.0, 0.0});
    forest.sync({5000.0, 0.0, 0.0});
    GIANT_CHECK(forest.serial({0, 0}) == 1);
    GIANT_CHECK(forest.stats().trunks == 0);
    GIANT_CHECK(physics.size() == 1 + 5);
}

GIANT_TEST("forest: far from the camera a blow lays its trees down at once, tops on what is there, with dust") {
    JobSystem jobs(2);
    PhysicsWorld physics(jobs);
    ground(physics);
    // A block 4 m tall east of the first tree, where its top comes down.
    BodyDesc block;
    block.parts.push_back({BoxShape{{5.0f, 2.0f, 5.0f}}});
    block.position = {90.0, 2.0, 20.0};
    physics.add(block);
    Dust dust;
    Forest forest(physics);
    forest.set_dust(&dust);
    forest.sync({5000.0, 0.0, 0.0});
    forest.set_cell({1, 0}, 1, {tree(0, {80.0, 0.0, 20.0}), tree(1, {80.0, 0.0, 60.0}), tree(2, {150.0, 0.0, 20.0})});
    const DVec3 camera{5000.0, 0.0, 0.0};
    // (A sync this far off would forget the cell: given it for the blow, as the editor does.)
    const usize bodies = physics.size();
    GIANT_CHECK(forest.stats().trunks == 0);
    // Too weak: nothing.
    GIANT_CHECK(forest.impact({70.0, 1.0, 20.0}, 15.0f, 100.0f) == 0);
    GIANT_CHECK(forest.impact({70.0, 1.0, 20.0}, 15.0f, 1e6f) == 1);
    GIANT_CHECK(forest.impact({70.0, 1.0, 60.0}, 15.0f, 1e6f) == 1);
    ForestStats s = forest.stats();
    GIANT_CHECK(s.laid == 2 && s.fallen == 2 && s.falling == 0 && s.trunks == 0);
    GIANT_CHECK(physics.size() == bodies); // no bodies for them
    const FallenTree* onto = fallen(forest, {1, 0}, 0);
    const FallenTree* flat = fallen(forest, {1, 0}, 1);
    GIANT_CHECK(onto != nullptr && flat != nullptr && fallen(forest, {1, 0}, 2) == nullptr);
    if (onto != nullptr && flat != nullptr) {
        // Its top on the block (about 66 degrees over), to the east; the other flat on the ground.
        GIANT_CHECK(lean(onto->at) > 58.0f && lean(onto->at) < 72.0f);
        GIANT_CHECK(rotate(onto->at.rotation, Vec3{0.0f, 1.0f, 0.0f}).x > 0.8f);
        GIANT_CHECK(lean(flat->at) > 85.0f && lean(flat->at) < 95.0f);
        GIANT_CHECK(onto->at.position == DVec3(80.0, 0.0, 20.0)); // about its foot
    }
    GIANT_CHECK(!dust.puffs().empty());
    GIANT_CHECK(!forest.take_redraw().empty());
    // Far off, the cell stays for its fallen trees; standing up again, it goes.
    forest.sync(camera);
    GIANT_CHECK(forest.cells().size() == 1);
    forest.reset();
    s = forest.stats();
    GIANT_CHECK(s.laid == 0 && s.fallen == 0 && forest.fallen().empty());
    forest.sync(camera);
    GIANT_CHECK(forest.cells().empty());
}

GIANT_TEST("forest: at most lays_per_impact trees are laid down at once by one blow, the hardest struck first; the rest tip over after") {
    JobSystem jobs(2);
    PhysicsWorld physics(jobs);
    ground(physics);
    ForestSettings settings;
    settings.lays_per_impact = 3;
    Forest forest(physics, settings);
    std::vector<TreeSpot> trees;
    for (u32 i = 0; i < 8; ++i) trees.push_back(tree(i, {2.0 + 4.0 * i, 0.0, 10.0}));
    forest.sync({5000.0, 0.0, 0.0}); // far off
    forest.set_cell({0, 0}, 1, trees);
    GIANT_CHECK(forest.impact({0.0, 1.0, 10.0}, 40.0f, 1e6f) == 3);
    GIANT_CHECK(forest.stats().laid == 3 && forest.stats().shrugged == 0 && forest.stats().queued == 5);
    // The nearest three (struck hardest).
    for (u32 i = 0; i < 8; ++i) GIANT_CHECK((fallen(forest, {0, 0}, i) != nullptr) == (i < 3));
    run(physics, forest, 1);
    GIANT_CHECK(forest.stats().queued == 0 && forest.stats().tipping == 5 && forest.stats().laid == 8);
    GIANT_CHECK(fallen(forest, {0, 0}, 7) != nullptr && fallen(forest, {0, 0}, 7)->moving && lean(fallen(forest, {0, 0}, 7)->at) < 10.0f);
    run(physics, forest, 300);
    GIANT_CHECK(forest.stats().tipping == 0);
    for (u32 i = 0; i < 8; ++i) GIANT_CHECK(!fallen(forest, {0, 0}, i)->moving && lean(fallen(forest, {0, 0}, i)->at) > 80.0f);
}

GIANT_TEST("forest: a cell placed again keeps the fallen trees that stand where they stood (the ground dented)") {
    JobSystem jobs(2);
    PhysicsWorld physics(jobs);
    ground(physics);
    Forest forest(physics);
    forest.set_cell({0, 0}, 1, {tree(0, {10.0, 0.0, 10.0}), tree(1, {30.0, 0.0, 10.0}), tree(2, {50.0, 0.0, 10.0})});
    forest.flush({0.0, 0.0, 0.0});
    GIANT_CHECK(forest.impact({10.0, 1.0, 9.0}, 3.0f, 1e5f) == 1);
    GIANT_CHECK(forest.impact({30.0, 1.0, 9.0}, 3.0f, 1e5f) == 1);
    run(physics, forest, 300);
    const BodyId body = forest.body_of({0, 0}, 0);
    GIANT_CHECK(body != k_no_body);
    const world::Transform lying = fallen(forest, {0, 0}, 0)->at;
    forest.take_redraw();
    // Placed again: point 0 where it stood (lower: a dent), point 1 moved, point 2 as it was.
    forest.set_cell({0, 0}, 2, {tree(0, {10.0, -1.0, 10.0}), tree(1, {31.0, 0.0, 10.0}), tree(2, {50.0, 0.0, 10.0})});
    GIANT_CHECK(forest.fallen().at({0, 0}).serial == 2);
    GIANT_CHECK(forest.fallen().at({0, 0}).trees.size() == 1);
    GIANT_CHECK(fallen(forest, {0, 0}, 0) != nullptr && fallen(forest, {0, 0}, 0)->at == lying);
    GIANT_CHECK(fallen(forest, {0, 0}, 1) == nullptr);
    GIANT_CHECK(forest.body_of({0, 0}, 0) == body && forest.tree_of(body)->fallen);
    GIANT_CHECK(forest.stats().fallen == 1);
    GIANT_CHECK(forest.take_redraw().size() == 1);
    // Its point renumbered (a dent took other points before it): kept by where it stands.
    forest.set_cell({0, 0}, 3, {tree(1, {10.0, -1.0, 10.0}), tree(2, {50.0, 0.0, 10.0})});
    GIANT_CHECK(fallen(forest, {0, 0}, 1) != nullptr && fallen(forest, {0, 0}, 0) == nullptr);
    GIANT_CHECK(forest.body_of({0, 0}, 1) == body && forest.tree_of(body)->point == 1);
    GIANT_CHECK(forest.stats().fallen == 1 && forest.fallen_in({0, 0}) == 1);
    // Another model there (bigger): stands up anew.
    TreeSpot big = tree(1, {10.0, -1.0, 10.0});
    big.height = 20.0f;
    forest.set_cell({0, 0}, 4, {big, tree(2, {50.0, 0.0, 10.0})});
    GIANT_CHECK(forest.stats().fallen == 0 && forest.fallen().empty());
    // Still a body of its own: what falls on goes on (reset stands it up and lets it go).
    forest.reset();
    forest.flush({0.0, 0.0, 0.0});
    GIANT_CHECK(forest.stats().fallen == 0 && forest.stats().trunks == 2);
    forest.clear();
    GIANT_CHECK(physics.size() == 1);
}

GIANT_TEST("forest: kept trees lie where their records say, stay down through reset, and stand when taken away") {
    JobSystem jobs(2);
    PhysicsWorld physics(jobs);
    ground(physics);
    Forest forest(physics);
    // 25 m apart across the way they fall (+x): none falls on another.
    const std::vector<TreeSpot> spots{tree(0, {10.0, 0.0, 10.0}), tree(1, {10.0, 0.0, 35.0}), tree(2, {10.0, 0.0, 60.0})};
    forest.set_cell({0, 0}, 1, spots);
    forest.flush({0.0, 0.0, 0.0});
    GIANT_CHECK(forest.stats().trunks == 3);
    // Tree 0 felled; the forest's damage names it as it lies.
    GIANT_CHECK(forest.impact({8.0, 1.0, 10.0}, 3.0f, 1e6f) == 1);
    run(physics, forest, 240);
    auto damage = forest.damage();
    GIANT_CHECK(damage.size() == 1 && damage[0].second.size() == 1);
    if (damage.size() != 1 || damage[0].second.size() != 1) return;
    const world::KeptTree record = damage[0].second[0];
    GIANT_CHECK(record.x == 10.0 && record.z == 10.0 && record.height == 10.0f);
    GIANT_CHECK(lean({record.position, record.rotation, record.scale}) > 80.0f);
    // Kept: given again with its record, it lies there with no body.
    const usize bodies = physics.size();
    forest.set_cell({0, 0}, 2, spots, {record});
    forest.flush({0.0, 0.0, 0.0});
    ForestStats s = forest.stats();
    GIANT_CHECK(s.kept == 1 && s.fallen == 1 && s.laid == 1 && s.trunks == 2);
    GIANT_CHECK(physics.size() < bodies); // its fallen body gone
    const FallenTree* lying = fallen(forest, {0, 0}, 0);
    GIANT_CHECK(lying != nullptr && lying->at.position == record.position);
    GIANT_CHECK(forest.records({0, 0}) != nullptr && forest.records({0, 0})->size() == 1);
    // Another felled, then reset: the kept one stays down, the other stands.
    GIANT_CHECK(forest.impact({8.0, 1.0, 60.0}, 3.0f, 1e6f) == 1);
    run(physics, forest, 60);
    GIANT_CHECK(forest.stats().fallen == 2);
    forest.reset();
    forest.flush({0.0, 0.0, 0.0});
    s = forest.stats();
    GIANT_CHECK(s.kept == 1 && s.fallen == 1 && s.trunks == 2 && fallen(forest, {0, 0}, 0) != nullptr);
    GIANT_CHECK(fallen(forest, {0, 0}, 2) == nullptr);
    // A record for a tree another size, or none there, lays nothing.
    world::KeptTree other = record;
    other.height = 12.0f;
    world::KeptTree nowhere = record;
    nowhere.x = 40.0;
    forest.set_cell({0, 0}, 3, spots, {other, nowhere});
    forest.flush({0.0, 0.0, 0.0});
    s = forest.stats();
    GIANT_CHECK(s.kept == 0 && s.fallen == 0 && s.trunks == 3);
    // Points renumbered (another layer's point first): the record finds its tree by place.
    forest.set_cell({0, 0}, 4, {tree(0, {40.0, 0.0, 40.0}), tree(1, {10.0, 0.0, 10.0}), tree(2, {10.0, 0.0, 35.0})}, {record});
    GIANT_CHECK(fallen(forest, {0, 0}, 1) != nullptr && forest.stats().kept == 1);
    // Taken away (given again with none), it stands.
    forest.set_cell({0, 0}, 5, spots);
    forest.flush({0.0, 0.0, 0.0});
    s = forest.stats();
    GIANT_CHECK(s.kept == 0 && s.fallen == 0 && s.trunks == 3);
}

namespace {
const ChoppedTree* chopped(const Forest& forest, CellCoord cell, u32 point) {
    const auto it = forest.chopped().find(cell);
    if (it == forest.chopped().end()) return nullptr;
    for (const ChoppedTree& t : it->second.trees) {
        if (t.point == point) return &t;
    }
    return nullptr;
}
} // namespace

GIANT_TEST("forest: an axe's blows deepen a notch until the tree falls toward it, the trunk above the cut") {
    JobSystem jobs(2);
    PhysicsWorld physics(jobs);
    ground(physics);
    Forest forest(physics);
    forest.set_cell({0, 0}, 1, {tree(0, {10.0, 0.0, 10.0}), tree(1, {20.0, 0.0, 10.0})});
    forest.flush({0.0, 0.0, 0.0});
    forest.take_redraw();
    // (Radius 0.25: 375 of health, 25 a blow: the fifteenth fells it.)
    // Struck from the west (the blade travelling +X) at 1.2 m: the notch opens toward -X.
    const DVec3 at{9.75, 1.2, 10.0};
    const Vec3 from{1.0f, 0.0f, 0.0f};
    Forest::ChopResult r = forest.chop({0, 0}, 0, at, from, 25.0f);
    GIANT_CHECK(r.hit && !r.felled && r.stage == 1 && std::fabs(r.health - 350.0f) < 0.01f);
    const ChoppedTree* c = chopped(forest, {0, 0}, 0);
    GIANT_CHECK(c != nullptr && std::fabs(c->cut - 1.2f) < 0.01f && !c->felled);
    GIANT_CHECK(c != nullptr && std::fabs(std::sin(c->yaw) + 1.0f) < 0.01f); // opens toward -X
    GIANT_CHECK(forest.take_redraw().size() == 1 && forest.stats().chopped == 1);
    u8 last = r.stage;
    for (int i = 0; i < 13; ++i) {
        // (Later blows from elsewhere, higher or lower: the notch stays where it was begun.)
        r = forest.chop({0, 0}, 0, {10.0, 0.9 + 0.05 * i, 10.25}, {0.0f, 0.0f, -1.0f}, 25.0f);
        GIANT_CHECK(r.hit && !r.felled && r.stage >= last);
        last = r.stage;
    }
    GIANT_CHECK(last == 12 && fallen(forest, {0, 0}, 0) == nullptr);
    c = chopped(forest, {0, 0}, 0);
    GIANT_CHECK(c != nullptr && std::fabs(c->cut - 1.2f) < 0.01f && std::fabs(std::sin(c->yaw) + 1.0f) < 0.01f);
    r = forest.chop({0, 0}, 0, at, from, 25.0f);
    GIANT_CHECK(r.hit && r.felled && r.stage == 12 && r.health == 0.0f);
    const FallenTree* f = fallen(forest, {0, 0}, 0);
    GIANT_CHECK(f != nullptr && std::fabs(f->cut - 1.2f) < 0.01f);
    c = chopped(forest, {0, 0}, 0);
    GIANT_CHECK(c != nullptr && c->felled && c->stage == 12);
    // A fallen tree takes no more blows; the other stands untouched.
    GIANT_CHECK(!forest.chop({0, 0}, 0, at, from, 25.0f).hit);
    GIANT_CHECK(chopped(forest, {0, 0}, 1) == nullptr && fallen(forest, {0, 0}, 1) == nullptr);
    // What is left standing collides: a ray under the cut meets the stump, one over it only once
    // the top has gone.
    physics.step(1.0f / 60.0f);
    const auto low = physics.raycast({10.0, 0.5, 8.0}, {0.0f, 0.0f, 1.0f}, 4.0);
    GIANT_CHECK(low.has_value() && std::fabs(low->distance - 1.75) < 0.05 && !forest.tree_of(low->body).has_value());
    run(physics, forest, 600);
    GIANT_CHECK(physics.raycast({10.0, 0.5, 8.0}, {0.0f, 0.0f, 1.0f}, 4.0).has_value());
    GIANT_CHECK(!physics.raycast({10.0, 1.6, 8.0}, {0.0f, 0.0f, 1.0f}, 1.9).has_value());
    // (Its body is the forest's: counted with the fallen top's and the other tree's trunk.)
    GIANT_CHECK(forest.bodies() == 3);
    f = fallen(forest, {0, 0}, 0);
    GIANT_CHECK(f != nullptr && lean(f->at) > 60.0f);
    if (f != nullptr) {
        // Toward its notch (-X): the top lies west of the foot. What fell hangs no lower than the ground.
        const Vec3 top = rotate(f->at.rotation, Vec3{0.0f, 10.0f, 0.0f});
        GIANT_CHECK(top.x < -5.0f);
        const Vec3 butt = rotate(f->at.rotation, Vec3{0.0f, f->cut, 0.0f});
        GIANT_CHECK(f->at.position.y + butt.y > -0.1);
    }
    // Misses and refusals: unknown trees, the crown, bad numbers, a sapling.
    GIANT_CHECK(!forest.chop({0, 0}, 7, at, from, 25.0f).hit);
    GIANT_CHECK(!forest.chop({3, 0}, 0, at, from, 25.0f).hit);
    GIANT_CHECK(!forest.chop({0, 0}, 1, {20.0, 6.0, 10.0}, from, 25.0f).hit);
    GIANT_CHECK(!forest.chop({0, 0}, 1, {20.0, 1.0, 10.0}, from, -1.0f).hit);
    GIANT_CHECK(!forest.chop({0, 0}, 1, {20.0, 1.0, 10.0}, from, std::nanf("")).hit);
    // A blow at the foot is cut at the zone's lowest; a thick trunk takes more.
    GIANT_CHECK(forest.chop({0, 0}, 1, {19.75, 0.1, 10.0}, from, 25.0f).hit);
    c = chopped(forest, {0, 0}, 1);
    GIANT_CHECK(c != nullptr && std::fabs(c->cut - 0.7f) < 0.01f);
    TreeSpot thin = tree(0, {10.0, 0.0, 10.0});
    thin.trunk_radius = 0.1f;
    TreeSpot thick = tree(1, {20.0, 0.0, 10.0});
    thick.trunk_radius = 0.5f;
    forest.set_cell({1, 0}, 1, {thin, thick});
    GIANT_CHECK(!forest.chop({1, 0}, 0, at, from, 25.0f).hit);
    r = forest.chop({1, 0}, 1, {19.5, 1.0, 10.0}, from, 25.0f);
    GIANT_CHECK(r.hit && std::fabs(r.health - 1475.0f) < 0.01f);
    // Reset: notches heal and the chopped tree stands.
    forest.reset();
    GIANT_CHECK(forest.chopped().empty() && forest.fallen().empty() && forest.stats().chopped == 0);
}

GIANT_TEST("forest: notches and stumps stay with trees a cell placed again keeps; a tree with no trunk body is laid down") {
    JobSystem jobs(2);
    PhysicsWorld physics(jobs);
    ground(physics);
    Forest forest(physics);
    const std::vector<TreeSpot> first{tree(0, {10.0, 0.0, 10.0}), tree(1, {20.0, 0.0, 10.0}), tree(2, {30.0, 0.0, 10.0})};
    forest.set_cell({0, 0}, 1, first);
    // No sync yet: no trunk bodies. Chopped through, it is laid down at once.
    const Vec3 from{0.0f, 0.0f, 1.0f};
    GIANT_CHECK(forest.chop({0, 0}, 0, {10.0, 1.0, 9.75}, from, 1000.0f).felled);
    GIANT_CHECK(fallen(forest, {0, 0}, 0) != nullptr && forest.stats().laid == 1);
    GIANT_CHECK(forest.chop({0, 0}, 1, {20.0, 1.5, 9.75}, from, 100.0f).hit);
    // Placed again with another tree's points ahead of them (numbers move), the third gone.
    std::vector<TreeSpot> again{tree(0, {5.0, 0.0, 5.0}), tree(1, {10.0, 0.0, 10.0}), tree(2, {20.0, 0.0, 10.0})};
    forest.set_cell({0, 0}, 2, again);
    const ChoppedTree* stump = chopped(forest, {0, 0}, 1);
    const ChoppedTree* notch = chopped(forest, {0, 0}, 2);
    GIANT_CHECK(stump != nullptr && stump->felled && notch != nullptr && !notch->felled && std::fabs(notch->cut - 1.5f) < 0.01f);
    GIANT_CHECK(chopped(forest, {0, 0}, 0) == nullptr && forest.chopped().at({0, 0}).serial == 2);
    const FallenTree* f = fallen(forest, {0, 0}, 1);
    GIANT_CHECK(f != nullptr && std::fabs(f->cut - 1.0f) < 0.01f);
    // The notch keeps its damage: 275 more fells it.
    GIANT_CHECK(!forest.chop({0, 0}, 2, {20.0, 1.5, 9.75}, from, 270.0f).felled);
    GIANT_CHECK(forest.chop({0, 0}, 2, {20.0, 1.5, 9.75}, from, 5.0f).felled);
    // A cell gone takes its notches.
    forest.remove_cell({0, 0});
    GIANT_CHECK(forest.chopped().empty());
}

GIANT_TEST("forest: a hard blow snaps a trunk in two, a lesser one tears it up, and it is kept, chopped and reset so") {
    JobSystem jobs(2);
    PhysicsWorld physics(jobs);
    ground(physics);
    ForestSettings settings;
    settings.chop_regrow = 1.0f;
    BreakEvents told;
    Forest forest(physics, settings);
    forest.set_breaks(&told);
    const auto spots = [] {
        std::vector<TreeSpot> out;
        for (u32 i = 0; i < 4; ++i) {
            out.push_back(tree(i, {10.0 + 14.0 * i, 0.0, 10.0}));
            out.back().chop_at = i == 3 ? -1.0f : 1.1f; // (the last cannot be drawn cut)
            out.back().snap = i == 2 ? 0.0f : 2.5f;     // (the third never snaps)
            out.back().log_length = 2.0f;
        }
        return out;
    };
    forest.set_cell({0, 0}, 1, spots());
    forest.flush({0.0, 0.0, 0.0});
    const float s = world::k_default_tree_strength;
    // Just enough: up by the roots. Far more: snapped, but where it cannot be.
    GIANT_CHECK(forest.impact({9.0, 2.0, 10.0}, 2.0f, 2.4f * s) == 1);
    GIANT_CHECK(told.events().size() == 1 && told.events()[0].kind == BreakKind::gave);
    for (const u32 i : {1u, 2u, 3u}) GIANT_CHECK(forest.impact({9.5 + 14.0 * i, 2.0, 10.0}, 2.0f, 20.0f * s) == 1);
    const FallenTree* whole = fallen(forest, {0, 0}, 0);
    const FallenTree* half = fallen(forest, {0, 0}, 1);
    GIANT_CHECK(whole != nullptr && half != nullptr);
    if (!(whole != nullptr && half != nullptr)) return;
    GIANT_CHECK(!whole->snapped && whole->cut == 0.0f && half->snapped && half->cut == 1.1f);
    GIANT_CHECK(!fallen(forest, {0, 0}, 2)->snapped && !fallen(forest, {0, 0}, 3)->snapped);
    GIANT_CHECK(forest.stats().snapped == 1 && forest.stats().chopped == 1);
    usize torn = 0;
    for (const BreakEvent& e : told.events()) torn += e.kind == BreakKind::torn && e.surface == world::Surface::wood ? 1 : 0;
    GIANT_CHECK(torn == 1);
    // Its stump collides and its top falls beyond it, telling where it lands; no felled tree but a chopped one regrows.
    told.clear();
    run(physics, forest, 400);
    GIANT_CHECK(lean(fallen(forest, {0, 0}, 1)->at) > 60.0f && forest.stats().regrown == 0);
    GIANT_CHECK(std::any_of(told.events().begin(), told.events().end(), [](const BreakEvent& e) { return e.kind == BreakKind::landed; }));
    const auto stump = physics.raycast({24.0, 0.8, 8.0}, {0.0f, 0.0f, 1.0f}, 4.0);
    GIANT_CHECK(stump && !forest.tree_of(stump->body) && std::fabs(stump->point.z - 9.75) < 0.05);
    // Placed again it stays so; so do its record and a forest given that.
    forest.set_cell({0, 0}, 2, spots());
    half = fallen(forest, {0, 0}, 1);
    GIANT_CHECK(half != nullptr);
    if (!(half != nullptr)) return;
    GIANT_CHECK(half->snapped && half->cut == 1.1f);
    const auto damage = forest.damage();
    GIANT_CHECK(damage.size() == 1 && damage[0].second.size() == 4);
    if (!(damage.size() == 1 && damage[0].second.size() == 4)) return;
    PhysicsWorld other(jobs);
    Forest again(other, settings);
    again.set_cell({0, 0}, 1, spots(), damage[0].second);
    half = fallen(again, {0, 0}, 1);
    GIANT_CHECK(half != nullptr && half->snapped && half->cut == 1.1f && again.stats().snapped == 1);
    // An axe cuts its top into logs as any other's.
    GIANT_CHECK(forest.chop({0, 0}, 1, {}, {0.0f, -1.0f, 0.0f}, 1000.0f).logged);
    GIANT_CHECK(fallen(forest, {0, 0}, 1)->snapped && forest.stats().logs > 0);
    forest.reset();
    GIANT_CHECK(forest.fallen().empty() && forest.chopped().empty() && forest.stats().snapped == 0 && forest.stats().logs == 0);
    // The ground sinks two metres under a snapped one: its stump goes with it. A record of it
    // snapped wins over a notch cut since.
    forest.flush({0.0, 0.0, 0.0});
    GIANT_CHECK(forest.impact({23.5, 2.0, 10.0}, 2.0f, 20.0f * s) == 1);
    std::vector<TreeSpot> sunk = spots();
    for (TreeSpot& t : sunk) t.at.position.y -= 2.0;
    forest.set_cell({0, 0}, 3, sunk);
    forest.flush({0.0, 0.0, 0.0});
    const auto post = [&](double y) {
        const auto hit = physics.raycast({24.0, y, 8.0}, {0.0f, 0.0f, 1.0f}, 4.0);
        return hit.has_value();
    };
    GIANT_CHECK(fallen(forest, {0, 0}, 1)->snapped && !post(0.5));
    forest.reset();
    forest.set_cell({0, 0}, 4, spots());
    GIANT_CHECK(forest.chop({0, 0}, 1, {23.75, 1.1, 10.0}, {1.0f, 0.0f, 0.0f}, 25.0f).hit);
    forest.set_cell({0, 0}, 5, spots(), {damage[0].second[1]});
    GIANT_CHECK(fallen(forest, {0, 0}, 1) != nullptr && fallen(forest, {0, 0}, 1)->snapped && fallen(forest, {0, 0}, 1)->cut == 1.1f);
    forest.set_cell({0, 0}, 6, spots());
    forest.reset();
    // A notched tree breaks at its notch under a blow that would only have torn it up.
    forest.flush({0.0, 0.0, 0.0});
    GIANT_CHECK(forest.chop({0, 0}, 0, {9.75, 1.1, 10.0}, {1.0f, 0.0f, 0.0f}, 25.0f).hit);
    GIANT_CHECK(forest.impact({9.0, 2.0, 10.0}, 2.0f, 2.4f * s) == 1);
    GIANT_CHECK(fallen(forest, {0, 0}, 0)->snapped && forest.stats().chopped == 1);
}

GIANT_TEST("forest: a wood snapped at one blow, near and far, stays within its budgets and leaves no body behind") {
    JobSystem jobs(2);
    PhysicsWorld physics(jobs);
    ground(physics);
    BreakEvents told;
    Forest forest(physics);
    forest.set_breaks(&told);
    const usize before = physics.size();
    const auto wood = [](CellCoord c) {
        std::vector<TreeSpot> out;
        for (u32 i = 0; i < 900; ++i) {
            out.push_back(tree(i, {c.x * world::k_cell_size + 1.0 + 2.0 * (i % 30), 0.0, c.z * world::k_cell_size + 1.0 + 2.0 * (i / 30)}));
            out.back().chop_at = 1.1f;
            out.back().snap = 2.5f;
        }
        return out;
    };
    forest.set_cell({0, 0}, 1, wood({0, 0}));
    forest.set_cell({1, 0}, 1, wood({1, 0}));
    // No bodies yet: laid down, all of them, each with its stump.
    GIANT_CHECK(forest.impact({64.0, 0.0, 32.0}, 200.0f, 1e7f) == 1800);
    GIANT_CHECK(forest.stats().snapped == 1800 && forest.stats().laid == 1800);
    GIANT_CHECK(told.events().size() <= BreakEvents::k_most);
    for (const auto& [coord, cell] : forest.chopped()) {
        GIANT_CHECK(std::is_sorted(cell.trees.begin(), cell.trees.end(), [](const ChoppedTree& a, const ChoppedTree& b) { return a.point < b.point; }));
    }
    forest.flush({64.0, 0.0, 32.0});
    GIANT_CHECK(physics.size() == before + 1800); // their stumps
    forest.reset();
    forest.flush({64.0, 0.0, 32.0});
    GIANT_CHECK(physics.size() == before + 1800); // their trunks
    // Standing as bodies: so many a step start to fall, struck again and again meanwhile.
    for (int k = 0; k < 5; ++k) {
        GIANT_CHECK(forest.impact({64.0, 0.0, 32.0}, 200.0f, 1e7f) == 64);
        GIANT_CHECK(forest.stats().queued + forest.stats().fallen == 1800);
        if (k < 3) run(physics, forest, 1);
    }
    GIANT_CHECK(forest.stats().snapped >= 5 * 64 && forest.stats().snapped == forest.stats().fallen);
    run(physics, forest, 12);
    GIANT_CHECK(forest.stats().queued == 0 && forest.stats().snapped == 1800 && forest.stats().fallen == 1800);
    GIANT_CHECK(forest.stats().shrugged == 0 && forest.stats().tipping > 900);
    forest.clear();
    forest.flush({64.0, 0.0, 32.0});
    GIANT_CHECK(physics.size() == before && forest.bodies() == 0);
}

namespace {

// A wood 60 m across about (32, 0, 32), a tree every 1.5 m, `down` metres lower.
std::vector<TreeSpot> dense_wood(double down = 0.0) {
    std::vector<TreeSpot> out;
    for (u32 i = 0; i < 1600; ++i) {
        out.push_back(tree(i, {2.0 + 1.5 * (i % 40), -down, 2.0 + 1.5 * (i / 40)}));
        out.back().chop_at = 1.1f;
        out.back().snap = i % 3 == 0 ? 2.5f : 0.0f;
    }
    return out;
}

} // namespace

GIANT_TEST("forest: a wood stomped on goes down whole within seconds, its ground dented and it struck again meanwhile") {
    JobSystem jobs(2);
    PhysicsWorld physics(jobs);
    ground(physics);
    ForestSettings settings;
    settings.max_falling = 128;
    Forest forest(physics, settings);
    const usize before = physics.size();
    forest.set_cell({0, 0}, 1, dense_wood());
    forest.flush({32.0, 0.0, 32.0});
    GIANT_CHECK(forest.impact({32.0, 0.0, 32.0}, 80.0f, 1e7f) == 64);
    GIANT_CHECK(forest.fallen_in({0, 0}) == 1600); // (its cell is kept for those to fall)
    run(physics, forest, 2);
    // The stomp's dent: the cell placed again, some waiting, some falling, some tipping.
    const ForestStats mid = forest.stats();
    GIANT_CHECK(mid.queued > 0 && mid.falling > 0 && mid.tipping > 0 && mid.queued + mid.fallen == 1600);
    forest.set_cell({0, 0}, 2, dense_wood(0.3));
    GIANT_CHECK(forest.stats().queued == mid.queued && forest.stats().tipping == mid.tipping && forest.stats().fallen == mid.fallen);
    // Struck again and again: nobody twice, nobody forgotten.
    for (int k = 0; k < 20; ++k) {
        forest.sync({32.0, 0.0, 32.0});
        forest.impact({32.0, 0.0, 32.0}, 80.0f, 1e7f + 1e5f * static_cast<float>(k));
        const ForestStats s = forest.stats();
        GIANT_CHECK(s.queued + s.fallen == 1600 && s.shrugged == 0);
        run(physics, forest, 1);
    }
    GIANT_CHECK(forest.stats().queued == 0 && forest.stats().fallen == 1600);
    run(physics, forest, 240);
    GIANT_CHECK(forest.stats().tipping == 0);
    const FallenCell& down = forest.fallen().at({0, 0});
    GIANT_CHECK(down.trees.size() == 1600 && down.serial == 2);
    u32 laid = 0;
    for (const FallenTree& t : down.trees) {
        if (forest.body_of({0, 0}, t.point) != k_no_body) continue;
        ++laid;
        GIANT_CHECK(!t.moving && lean(t.at) > 44.0f && std::fabs(t.at.position.y + 0.3) < 1e-6); // (its foot went down with the ground)
        GIANT_CHECK(t.snapped == (t.cut > 0.0f));
    }
    GIANT_CHECK(laid > 1000);
    // All stand again, with nothing left over.
    forest.reset();
    GIANT_CHECK(forest.stats().fallen == 0 && forest.stats().queued == 0 && forest.stats().tipping == 0 && forest.fallen().empty());
    forest.flush({32.0, 0.0, 32.0});
    GIANT_CHECK(physics.size() == before + 1600 && forest.stats().trunks == 1600);
    // Gone while some wait and some tip.
    forest.impact({32.0, 0.0, 32.0}, 80.0f, 1e7f);
    run(physics, forest, 2);
    GIANT_CHECK(forest.stats().queued > 0 && forest.stats().tipping > 0);
    forest.remove_cell({0, 0});
    GIANT_CHECK(forest.stats().queued == 0);
    run(physics, forest, 3);
    GIANT_CHECK(forest.stats().tipping == 0 && forest.stats().fallen == 0);
    forest.flush({32.0, 0.0, 32.0});
    GIANT_CHECK(physics.size() == before && forest.bodies() == 0);
}

GIANT_TEST("forest: kept while it falls, a wood is kept as it will lie, not standing or hung in the air") {
    JobSystem jobs(2);
    PhysicsWorld physics(jobs);
    ground(physics);
    ForestSettings settings;
    settings.max_falling = 128;
    Forest forest(physics, settings);
    forest.set_cell({0, 0}, 1, dense_wood());
    forest.flush({32.0, 0.0, 32.0});
    forest.impact({32.0, 0.0, 32.0}, 80.0f, 1e7f);
    run(physics, forest, 3);
    GIANT_CHECK(forest.stats().queued > 0 && forest.stats().tipping > 0 && forest.stats().falling > 0);
    const auto kept = forest.damage();
    GIANT_CHECK(kept.size() == 1 && kept[0].second.size() == 1600);
    for (const world::KeptTree& k : kept[0].second) {
        world::Transform at;
        at.rotation = k.rotation;
        GIANT_CHECK(lean(at) > 44.0f && k.snapped == (k.cut > 0.0f));
    }
    // Loaded: they lie there.
    PhysicsWorld later(jobs);
    ground(later);
    Forest again(later);
    again.set_cell({0, 0}, 1, dense_wood(), kept[0].second);
    GIANT_CHECK(again.stats().kept == 1600 && again.stats().fallen == 1600);
    // Kept in this world too (the records given back to it): nothing still waits, tips or falls.
    forest.set_cell({0, 0}, 1, dense_wood(), kept[0].second);
    run(physics, forest, 3);
    const ForestStats s = forest.stats();
    GIANT_CHECK(s.kept == 1600 && s.fallen == 1600 && s.queued == 0 && s.tipping == 0 && s.falling == 0);
}

GIANT_TEST("forest: struck trees waiting their turn start falling as fast at any frame rate, the hardest struck first") {
    // The points down after `frames` frames of `steps` fixed steps each.
    const auto down_after = [](int frames, double steps) {
        JobSystem jobs(2);
        PhysicsWorld physics(jobs);
        ground(physics);
        ForestSettings settings;
        settings.max_falling = 128;
        Forest forest(physics, settings);
        forest.set_cell({0, 0}, 1, dense_wood());
        forest.flush({32.0, 0.0, 32.0});
        forest.impact({32.0, 0.0, 32.0}, 80.0f, 1e7f);
        for (int k = 0; k < frames; ++k) {
            physics.step(steps * PhysicsWorld::k_step_seconds);
            forest.after_step();
        }
        return forest.fallen().at({0, 0}).trees;
    };
    GIANT_CHECK(down_after(1, 0.25).size() == 64); // (no step yet)
    const std::vector<FallenTree> at_60 = down_after(3, 1.0);
    GIANT_CHECK(at_60.size() > 64 && at_60.size() < 1600);
    GIANT_CHECK(down_after(12, 0.25).size() == at_60.size());
    GIANT_CHECK(down_after(1, 3.0).size() == at_60.size());
    // From the blow outward: about a disc is down, none much farther than its edge.
    const double edge = std::sqrt(static_cast<double>(at_60.size()) * 1.5 * 1.5 / 3.14159);
    for (const FallenTree& t : at_60) {
        const double x = 2.0 + 1.5 * (t.point % 40) - 32.0, z = 2.0 + 1.5 * (t.point / 40) - 32.0;
        GIANT_CHECK(std::sqrt(x * x + z * z) < edge + 2.0);
    }
}

GIANT_TEST("forest: struck trees left in the queue outlive neither their cell nor its trees") {
    // (A tree struck twice, or felled otherwise while it waits, leaves an entry behind it.)
    for (const int how : {0, 1, 2}) {
        JobSystem jobs(2);
        PhysicsWorld physics(jobs);
        ground(physics);
        Forest forest(physics);
        std::vector<TreeSpot> few = dense_wood();
        few.resize(300);
        std::vector<TreeSpot> many = dense_wood();
        for (TreeSpot& t : many) t.at.position.x += world::k_cell_size;
        forest.set_cell({0, 0}, 1, few);
        forest.set_cell({1, 0}, 1, many);
        forest.flush({64.0, 0.0, 32.0});
        forest.impact({96.0, 0.0, 32.0}, 200.0f, 1e6f);
        forest.impact({32.0, 0.0, 10.0}, 45.0f, 1e8f);
        run(physics, forest, 6);
        GIANT_CHECK(forest.stats().queued > 0 && forest.fallen_in({0, 0}) == 300);
        if (how == 0) {
            forest.remove_cell({0, 0});
        } else {
            few.resize(3);
            if (how == 2) few.clear();
            forest.set_cell({0, 0}, 2, few);
        }
        GIANT_CHECK(forest.damage().size() == (how == 0 ? 1u : 2u));
        run(physics, forest, 20);
        GIANT_CHECK(forest.stats().queued == 0 && forest.fallen_in({0, 0}) == (how == 1 ? 3u : 0u));
        GIANT_CHECK(forest.fallen_in({1, 0}) == 1600);
    }
    // A cell gone and back within a frame: none of its old tips on the new trees.
    JobSystem jobs(2);
    PhysicsWorld physics(jobs);
    ground(physics);
    ForestSettings settings;
    settings.max_falling = 0;
    Forest forest(physics, settings);
    forest.set_cell({0, 0}, 1, dense_wood());
    forest.flush({32.0, 0.0, 32.0});
    forest.impact({32.0, 0.0, 32.0}, 80.0f, 1e7f);
    run(physics, forest, 10);
    GIANT_CHECK(forest.stats().tipping == 1600);
    forest.remove_cell({0, 0});
    GIANT_CHECK(forest.stats().tipping == 0);
}

GIANT_TEST("forest: a notched tree kept while it waits to fall lies down, with no notched trunk left standing") {
    JobSystem jobs(2);
    PhysicsWorld physics(jobs);
    ground(physics);
    ForestSettings settings;
    settings.topples_per_step = 0;
    Forest forest(physics, settings);
    forest.set_cell({0, 0}, 1, {tree(0, {10.0, 0.0, 10.0}), tree(1, {30.0, 0.0, 10.0})});
    forest.flush({0.0, 0.0, 0.0});
    GIANT_CHECK(forest.chop({0, 0}, 0, {9.75, 1.1, 10.0}, {1.0f, 0.0f, 0.0f}, 50.0f).hit);
    forest.impact({10.0, 0.0, 9.0}, 60.0f, 1e6f);
    GIANT_CHECK(forest.stats().queued == 2 && forest.stats().chopped == 1);
    const auto kept = forest.damage();
    forest.set_cell({0, 0}, 1, {tree(0, {10.0, 0.0, 10.0}), tree(1, {30.0, 0.0, 10.0})}, kept[0].second);
    const ForestStats s = forest.stats();
    GIANT_CHECK(s.fallen == 2 && s.kept == 2 && s.queued == 0);
    for (const auto& [coord, cell] : forest.chopped()) {
        for (const ChoppedTree& t : cell.trees) GIANT_CHECK(t.felled);
    }
}

GIANT_TEST("forest: thousands of trees struck by one blow stay within what a step may do, and no more wait than may lie") {
    JobSystem jobs(2);
    PhysicsWorld physics(jobs);
    ground(physics);
    ForestSettings settings;
    settings.max_fallen = 5000;
    Forest forest(physics, settings);
    for (i32 x = 0; x < 2; ++x) {
        for (i32 z = 0; z < 2; ++z) {
            std::vector<TreeSpot> wood = dense_wood();
            for (TreeSpot& t : wood) t.at.position = t.at.position + DVec3{x * world::k_cell_size, 0.0, z * world::k_cell_size};
            forest.set_cell({x, z}, 1, wood);
        }
    }
    forest.flush({64.0, 0.0, 64.0});
    for (int k = 0; k < 3; ++k) forest.impact({64.0, 0.0, 64.0}, 150.0f, 1e7f * static_cast<float>(k + 1));
    GIANT_CHECK(forest.stats().fallen + forest.stats().queued == 5000 && forest.stats().shrugged >= 1400);
    u32 was = forest.stats().fallen;
    int steps = 0;
    for (; steps < 60 && forest.stats().queued > 0; ++steps) {
        run(physics, forest, 1);
        const ForestStats s = forest.stats();
        GIANT_CHECK(s.fallen - was <= settings.topples_per_step + settings.tips_per_step && s.falling <= settings.max_falling);
        was = s.fallen;
    }
    GIANT_CHECK(steps <= 26 && forest.stats().fallen == 5000); // under half a second
    run(physics, forest, 240);
    GIANT_CHECK(forest.stats().tipping == 0 && forest.stats().fallen == 5000);
}

GIANT_TEST("forest: a chopped-down tree's top is cut into logs sized to its trunk, and the tree stands again after a while") {
    JobSystem jobs(2);
    PhysicsWorld physics(jobs);
    ground(physics);
    ForestSettings settings;
    settings.chop_regrow = 20.0f;
    Forest forest(physics, settings);
    TreeSpot a = tree(0, {10.0, 0.0, 10.0});
    a.log_length = 2.0f;
    a.chop_at = 1.1f;
    TreeSpot b = tree(1, {40.0, 0.0, 10.0}); // (no logs asked of it)
    b.chop_at = 1.1f;
    forest.set_cell({0, 0}, 1, {a, b});
    forest.flush({0.0, 0.0, 0.0});
    const Vec3 from{1.0f, 0.0f, 0.0f};
    GIANT_CHECK(forest.chop({0, 0}, 0, {9.75, 1.1, 10.0}, from, 1000.0f).felled);
    GIANT_CHECK(forest.chop({0, 0}, 1, {39.75, 1.1, 10.0}, from, 1000.0f).felled);
    run(physics, forest, 300);
    // Struck where it lies: the third blow of 25 cuts it up.
    Forest::ChopResult r = forest.chop({0, 0}, 0, {0.0, 0.0, 0.0}, from, 25.0f);
    GIANT_CHECK(r.hit && r.felled && !r.logged);
    r = forest.chop({0, 0}, 0, {0.0, 0.0, 0.0}, from, 50.0f);
    GIANT_CHECK(r.hit && r.logged);
    GIANT_CHECK(!forest.chop({0, 0}, 0, {0.0, 0.0, 0.0}, from, 50.0f).hit);
    GIANT_CHECK(!forest.chop({0, 0}, 1, {0.0, 0.0, 0.0}, from, 500.0f).hit);
    const FallenCell& cell = forest.fallen().at({0, 0});
    const FallenTree* top = fallen(forest, {0, 0}, 0);
    GIANT_CHECK(top != nullptr && top->logged && fallen(forest, {0, 0}, 1) != nullptr && !fallen(forest, {0, 0}, 1)->logged);
    // A 10 m trunk 0.25 m in radius, cut at 1.1 m: logs of 2 m while it is 6 cm or more.
    GIANT_CHECK(cell.logs.size() == 3 && forest.stats().logs == 3);
    for (usize k = 0; k < cell.logs.size(); ++k) {
        const FallenLog& l = cell.logs[k];
        const float want = 0.25f * (1.0f - (1.1f + 2.0f * static_cast<float>(k) + 1.0f) / 10.0f);
        GIANT_CHECK(l.point == 0 && l.index == k && std::fabs(l.at.scale.x - want) < 1e-4f && l.at.scale.y == 2.0f);
        // Along the trunk where it lay, from the cut up.
        const Vec3 along = rotate(top->at.rotation, Vec3{0.0f, 1.1f + 2.0f * static_cast<float>(k) + 1.0f, 0.0f});
        const DVec3 d = l.at.position - (top->at.position + DVec3{along.x, along.y, along.z});
        GIANT_CHECK(std::sqrt(d.x * d.x + d.y * d.y + d.z * d.z) < 0.01);
    }
    // Stump, the other tree's stump and top, three logs.
    GIANT_CHECK(forest.bodies() == 6);
    // They are bodies: they settle on the ground and stay where they come to rest.
    run(physics, forest, 600);
    for (const FallenLog& l : forest.fallen().at({0, 0}).logs) {
        GIANT_CHECK(l.at.position.y > 0.0 && l.at.position.y < 0.6);
    }
    // Placed again as it was: stump, logs and all stay.
    forest.set_cell({0, 0}, 2, {a, b});
    GIANT_CHECK(forest.fallen().at({0, 0}).logs.size() == 3 && fallen(forest, {0, 0}, 0)->logged);
    GIANT_CHECK(forest.bodies() >= 6);
    // Kept as the scene's damage: the cut and the logged top are in the record.
    bool recorded = false;
    for (const auto& [coord, trees] : forest.damage()) {
        for (const world::KeptTree& k : trees) {
            if (std::fabs(k.x - 10.0) < 0.01) recorded = std::fabs(k.cut - 1.1f) < 0.01f && k.logged;
        }
    }
    GIANT_CHECK(recorded);
    // Twenty seconds after falling they stand again whole: no stump, no logs, trunks back.
    run(physics, forest, 1300);
    forest.flush({0.0, 0.0, 0.0});
    GIANT_CHECK(forest.chopped().empty() && forest.fallen().empty() && forest.stats().logs == 0);
    GIANT_CHECK(forest.stats().regrown == 2 && forest.bodies() == 2 && forest.stats().trunks == 2);
    GIANT_CHECK(forest.chop({0, 0}, 0, {9.75, 1.1, 10.0}, from, 25.0f).hit);
}

GIANT_TEST("forest: a falling top and rolling logs are shown as moving, and at rest once they lie still") {
    JobSystem jobs(2);
    PhysicsWorld physics(jobs);
    ground(physics);
    Forest forest(physics);
    TreeSpot a = tree(0, {10.0, 0.0, 10.0});
    a.log_length = 2.0f;
    a.chop_at = 1.1f;
    forest.set_cell({0, 0}, 1, {a});
    forest.flush({0.0, 0.0, 0.0});
    const Vec3 from{1.0f, 0.0f, 0.0f};
    GIANT_CHECK(forest.chop({0, 0}, 0, {9.75, 1.1, 10.0}, from, 1000.0f).felled);
    GIANT_CHECK(!fallen(forest, {0, 0}, 0)->moving); // (not yet seen to move)
    run(physics, forest, 20);
    GIANT_CHECK(fallen(forest, {0, 0}, 0)->moving);
    // It comes to rest: shown so with one last redraw, and none after.
    int steps = 0;
    for (; steps < 3000 && fallen(forest, {0, 0}, 0)->moving; steps += 10) run(physics, forest, 10);
    GIANT_CHECK(!fallen(forest, {0, 0}, 0)->moving);
    forest.take_redraw();
    run(physics, forest, 60);
    GIANT_CHECK(forest.take_redraw().empty());
    // Its logs: moving as they drop from where the top lay, and still within a few seconds
    // (their spin damped: capsules on level ground would roll on for half a minute).
    GIANT_CHECK(forest.chop({0, 0}, 0, {0.0, 0.0, 0.0}, from, 1000.0f).logged);
    run(physics, forest, 10);
    const auto rolling = [&] {
        usize n = 0;
        for (const FallenLog& l : forest.fallen().at({0, 0}).logs) n += l.moving ? 1 : 0;
        return n;
    };
    GIANT_CHECK(forest.fallen().at({0, 0}).logs.size() == 3 && rolling() > 0);
    for (steps = 0; steps < 600 && rolling() > 0; steps += 10) run(physics, forest, 10);
    GIANT_CHECK(rolling() == 0 && steps < 600);
    forest.take_redraw();
    run(physics, forest, 60);
    GIANT_CHECK(forest.take_redraw().empty());
}

GIANT_TEST("forest: a falling tree set spinning about its own length is stopped by its crown's drag") {
    JobSystem jobs(2);
    PhysicsWorld physics(jobs);
    ground(physics);
    Forest forest(physics);
    TreeSpot a = tree(0, {10.0, 0.0, 10.0});
    a.chop_at = 1.1f;
    forest.set_cell({0, 0}, 1, {a});
    forest.flush({0.0, 0.0, 0.0});
    GIANT_CHECK(forest.chop({0, 0}, 0, {9.75, 1.1, 10.0}, {1.0f, 0.0f, 0.0f}, 1000.0f).felled);
    run(physics, forest, 5);
    const BodyId body = forest.body_of({0, 0}, 0);
    GIANT_CHECK(body != k_no_body);
    const auto spin = [&] {
        const BodyState s = *physics.state(body);
        return dot(s.angular_velocity, rotate(s.rotation, Vec3{0.0f, 1.0f, 0.0f}));
    };
    const BodyState s = *physics.state(body);
    const Vec3 along = rotate(s.rotation, Vec3{0.0f, 1.0f, 0.0f});
    physics.set_velocity(body, s.linear_velocity, s.angular_velocity + along * 30.0f); // (a top)
    run(physics, forest, 1);
    GIANT_CHECK(std::abs(spin()) > 5.0f);
    GIANT_CHECK(forest.stats().spin > 5.0f && forest.stats().spin_peak >= forest.stats().spin); // (and it is told)
    run(physics, forest, 10);
    GIANT_CHECK(std::abs(spin()) < 0.5f);
    GIANT_CHECK(forest.stats().spin < 0.5f && forest.stats().spin_peak > 5.0f);
    // And it still falls over.
    run(physics, forest, 600);
    GIANT_CHECK(physics.state(body)->position.y < 2.0);
}

GIANT_TEST("forest: a glancing blow on a falling tree's bark barely spins it: its crown resists") {
    JobSystem jobs(2);
    PhysicsWorld physics(jobs);
    ground(physics);
    Forest forest(physics);
    TreeSpot a = tree(0, {10.0, 0.0, 10.0});
    a.chop_at = 1.1f;
    forest.set_cell({0, 0}, 1, {a});
    forest.flush({0.0, 0.0, 0.0});
    GIANT_CHECK(forest.chop({0, 0}, 0, {9.75, 1.1, 10.0}, {1.0f, 0.0f, 0.0f}, 1000.0f).felled);
    run(physics, forest, 3);
    const BodyId body = forest.body_of({0, 0}, 0);
    GIANT_CHECK(body != k_no_body);
    // Along the bark, across the trunk, at its middle: all of it goes to spin about its length.
    // (The trunk alone, a capsule 0.25 m thick, takes some 3 radians a second from this.)
    const BodyState s = *physics.state(body);
    const Vec3 along = rotate(s.rotation, Vec3{0.0f, 1.0f, 0.0f});
    const Vec3 out = normalize_or_zero(cross(along, Vec3{0.3f, 0.2f, 0.9f}));
    const Vec3 side = cross(along, out);
    const float mass = 1000.0f; // (about a trunk's: the blow is a tenth of its mass at 5 m/s)
    physics.add_impulse(body, side * (0.5f * mass), s.position + DVec3{out.x * a.trunk_radius, out.y * a.trunk_radius, out.z * a.trunk_radius});
    run(physics, forest, 1);
    GIANT_CHECK(forest.stats().spin_peak < 0.5f);
}

GIANT_TEST("forest: a tree kept chopped down keeps its stump, and its logged top stays away") {
    JobSystem jobs(2);
    PhysicsWorld physics(jobs);
    ground(physics);
    Forest forest(physics);
    world::KeptTree k;
    k.x = 10.0;
    k.z = 10.0;
    k.position = {10.0, 0.3, 10.0};
    k.cut = 1.1f;
    k.logged = true;
    forest.set_cell({0, 0}, 1, {tree(0, {10.0, 0.0, 10.0})}, {k});
    const ChoppedTree* c = chopped(forest, {0, 0}, 0);
    const FallenTree* f = fallen(forest, {0, 0}, 0);
    GIANT_CHECK(c != nullptr && c->felled && std::fabs(c->cut - 1.1f) < 0.01f);
    GIANT_CHECK(f != nullptr && f->logged && std::fabs(f->cut - 1.1f) < 0.01f);
    forest.reset();
    GIANT_CHECK(chopped(forest, {0, 0}, 0) != nullptr && fallen(forest, {0, 0}, 0) != nullptr);
    const auto d = forest.damage();
    GIANT_CHECK(d.size() == 1 && d[0].second.size() == 1 && d[0].second[0].logged && d[0].second[0].cut == 1.1f);
}

GIANT_TEST("forest: a tree that cannot be drawn cut falls whole to the axe; a notched tree knocked over loses its notch; far stumps get bodies near") {
    JobSystem jobs(2);
    PhysicsWorld physics(jobs);
    ground(physics);
    Forest forest(physics);
    TreeSpot whole = tree(0, {10.0, 0.0, 10.0});
    whole.chop_at = -1.0f;
    whole.log_length = 2.0f;
    forest.set_cell({0, 0}, 1, {whole, tree(1, {30.0, 0.0, 10.0}), tree(2, {50.0, 0.0, 10.0})});
    const Vec3 from{1.0f, 0.0f, 0.0f};
    // The third: chopped down before any trunk has a body (laid): no stump body yet.
    GIANT_CHECK(forest.chop({0, 0}, 2, {49.75, 1.0, 10.0}, from, 1000.0f).felled);
    GIANT_CHECK(forest.bodies() == 0);
    forest.flush({0.0, 0.0, 0.0});
    GIANT_CHECK(forest.bodies() == 3); // two trunks and the stump
    const auto low = physics.raycast({50.0, 0.5, 8.0}, {0.0f, 0.0f, 1.0f}, 4.0);
    GIANT_CHECK(low.has_value() && !forest.tree_of(low->body).has_value());
    // The first: notched, then through: it falls whole, no stump, no notch left, no logs of it.
    Forest::ChopResult r = forest.chop({0, 0}, 0, {9.75, 1.0, 10.0}, from, 25.0f);
    GIANT_CHECK(r.hit && !r.felled && chopped(forest, {0, 0}, 0) != nullptr);
    r = forest.chop({0, 0}, 0, {9.75, 1.0, 10.0}, from, 1000.0f);
    GIANT_CHECK(r.hit && r.felled && chopped(forest, {0, 0}, 0) == nullptr);
    const FallenTree* f = fallen(forest, {0, 0}, 0);
    GIANT_CHECK(f != nullptr && f->cut == 0.0f && forest.bodies() == 3);
    GIANT_CHECK(!forest.chop({0, 0}, 0, {9.75, 1.0, 10.0}, from, 1000.0f).hit);
    // The second: notched, then struck down by a blow: its notch goes with it.
    GIANT_CHECK(forest.chop({0, 0}, 1, {29.75, 1.0, 10.0}, from, 25.0f).hit && chopped(forest, {0, 0}, 1) != nullptr);
    GIANT_CHECK(forest.impact({30.0, 1.0, 10.0}, 3.0f, 1.0e7f) >= 1);
    GIANT_CHECK(fallen(forest, {0, 0}, 1) != nullptr && chopped(forest, {0, 0}, 1) == nullptr);
    GIANT_CHECK(forest.stats().chopped == 1);
    // Gone with the forest: nothing of it left in the world.
    forest.clear();
    GIANT_CHECK(forest.bodies() == 0 && !physics.raycast({50.0, 0.5, 8.0}, {0.0f, 0.0f, 1.0f}, 4.0).has_value());
}

namespace {
// The lower trunk of a broken tree, where it lies.
const FallenLog* butt(const Forest& forest, CellCoord cell, u32 point) {
    const auto it = forest.fallen().find(cell);
    if (it == forest.fallen().end()) return nullptr;
    for (const FallenLog& l : it->second.logs) {
        if (l.butt && l.point == point) return &l;
    }
    return nullptr;
}
TreeSpot breaker(u32 point, DVec3 foot, float breaks) {
    TreeSpot s = tree(point, foot);
    s.chop_at = 1.1f;
    s.log_length = 2.0f;
    s.breaks = breaks;
    s.break_at = 4.0f;
    return s;
}
} // namespace

GIANT_TEST("forest: a trunk breaks as it lands or where it lies, into two parts that fall, are kept, placed again, logged and reset") {
    JobSystem jobs(2);
    PhysicsWorld physics(jobs);
    ground(physics);
    BreakEvents told;
    Forest forest(physics);
    forest.set_breaks(&told);
    // 0: so weak its landing breaks it; 1: never; 2: stands a landing, not a stomp; 3: as 0, but where is not known.
    const auto spots = [] {
        std::vector<TreeSpot> out{breaker(0, {10.0, 0.0, 10.0}, 0.3f), breaker(1, {30.0, 0.0, 10.0}, 0.0f), breaker(2, {50.0, 0.0, 10.0}, 5.0f),
                                  breaker(3, {10.0, 0.0, 40.0}, 0.3f)};
        out[2].snap = 2.5f;
        out[3].break_at = -1.0f;
        return out;
    };
    forest.set_cell({0, 0}, 1, spots());
    forest.flush({0.0, 0.0, 0.0});
    const usize standing = physics.size();
    const float s = world::k_default_tree_strength;
    for (const u32 i : {0u, 1u}) GIANT_CHECK(forest.impact({9.0 + 20.0 * i, 2.0, 10.0}, 2.0f, 2.4f * s) == 1);
    GIANT_CHECK(forest.impact({49.0, 2.0, 10.0}, 2.0f, 20.0f * s) == 1); // (snapped: a stump)
    GIANT_CHECK(forest.impact({9.0, 2.0, 40.0}, 2.0f, 2.4f * s) == 1);
    GIANT_CHECK(forest.stats().broken == 0);
    run(physics, forest, 900);
    const FallenTree* crown = fallen(forest, {0, 0}, 0);
    const FallenLog* lower = butt(forest, {0, 0}, 0);
    GIANT_CHECK(crown != nullptr && lower != nullptr && forest.stats().broken == 1);
    if (!(crown != nullptr && lower != nullptr)) return;
    GIANT_CHECK(crown->broken == 4.0f && lower->cut == 0.0f && lean(crown->at) > 80.0f && lean(lower->at) > 80.0f);
    // Both at rest, not far from where they met.
    GIANT_CHECK(!crown->moving && !lower->moving && forest.stats().falling == 0);
    const auto end = [](const world::Transform& at) {
        const Vec3 up = rotate(at.rotation, Vec3{0.0f, 4.0f, 0.0f});
        return at.position + DVec3{up.x, up.y, up.z};
    };
    const DVec3 gap = end(crown->at) - end(lower->at);
    GIANT_CHECK(std::sqrt(gap.x * gap.x + gap.y * gap.y + gap.z * gap.z) < 3.0);
    GIANT_CHECK(std::fabs(end(crown->at).y - 0.25) < 0.1 && std::fabs(end(lower->at).y - 0.25) < 0.1);
    GIANT_CHECK(std::any_of(told.events().begin(), told.events().end(), [](const BreakEvent& e) { return e.kind == BreakKind::torn; }));
    // (A body more for the break, one for the stump.)
    GIANT_CHECK(physics.size() == standing + 2);
    for (const u32 i : {1u, 2u, 3u}) GIANT_CHECK(fallen(forest, {0, 0}, i)->broken == 0.0f);
    // Its lower trunk is the tree's to a ray.
    const Vec3 mid = rotate(lower->at.rotation, Vec3{0.0f, 2.0f, 0.0f});
    const auto down = physics.raycast(lower->at.position + DVec3{mid.x, mid.y + 3.0, mid.z}, {0.0f, -1.0f, 0.0f}, 10.0);
    GIANT_CHECK(down && forest.tree_of(down->body) && forest.tree_of(down->body)->point == 0 && forest.tree_of(down->body)->fallen);
    // Struck where it lies: too soft, then hard. One that never breaks does not.
    const auto over = [&](u32 i) {
        const world::Transform at = fallen(forest, {0, 0}, i)->at;
        const Vec3 up = rotate(at.rotation, Vec3{0.0f, 5.0f, 0.0f});
        return at.position + DVec3{up.x, up.y, up.z};
    };
    GIANT_CHECK(forest.impact(over(2), 1.0f, 2.0f * s) == 0 && forest.stats().broken == 1);
    GIANT_CHECK(forest.impact(over(2), 1.0f, 100.0f * s) == 0 && forest.stats().broken == 2);
    GIANT_CHECK(forest.impact(over(1), 1.0f, 1000.0f * s) == 0 && forest.stats().broken == 2);
    GIANT_CHECK(butt(forest, {0, 0}, 2)->snapped && butt(forest, {0, 0}, 2)->cut == 1.1f);
    // Told where, the last breaks too; told it cannot, not.
    forest.break_height = [](CellCoord, u32) { return std::optional<float>(0.0f); };
    forest.impact(over(3), 1.0f, 100.0f * s);
    GIANT_CHECK(forest.stats().broken == 2);
    forest.break_height = [](CellCoord, u32) { return std::optional<float>(5.0f); };
    forest.impact(over(3), 1.0f, 100.0f * s);
    GIANT_CHECK(forest.stats().broken == 3 && fallen(forest, {0, 0}, 3)->broken == 5.0f);
    run(physics, forest, 600);
    GIANT_CHECK(physics.size() == standing + 4);
    // Placed again, a tree more before them: as they lie, on the same bodies.
    const world::Transform was = butt(forest, {0, 0}, 0)->at;
    std::vector<TreeSpot> more{tree(0, {1.0, 0.0, 60.0})};
    for (TreeSpot t : spots()) {
        ++t.point;
        more.push_back(t);
    }
    forest.set_cell({0, 0}, 2, more);
    GIANT_CHECK(forest.stats().broken == 3 && butt(forest, {0, 0}, 1) != nullptr && butt(forest, {0, 0}, 1)->at == was);
    GIANT_CHECK(fallen(forest, {0, 0}, 1)->broken == 4.0f && fallen(forest, {0, 0}, 2)->broken == 0.0f);
    GIANT_CHECK(butt(forest, {0, 0}, 3)->snapped);
    // Kept: in another forest it lies so, with no bodies, through a reset.
    const auto damage = forest.damage();
    GIANT_CHECK(damage.size() == 1 && damage[0].second.size() == 4);
    PhysicsWorld other(jobs);
    Forest again(other);
    again.set_cell({0, 0}, 1, spots(), damage[0].second);
    for (int k = 0; k < 2; ++k) {
        GIANT_CHECK(again.stats().broken == 3 && again.stats().kept == 4);
        GIANT_CHECK(butt(again, {0, 0}, 0) != nullptr && butt(again, {0, 0}, 0)->at == was && fallen(again, {0, 0}, 0)->broken == 4.0f);
        GIANT_CHECK(again.damage()[0].second == damage[0].second);
        again.reset();
    }
    // An axe cuts both parts into logs, none across the break.
    GIANT_CHECK(forest.chop({0, 0}, 3, {}, {0.0f, -1.0f, 0.0f}, 1000.0f).logged);
    GIANT_CHECK(butt(forest, {0, 0}, 3) == nullptr && forest.stats().broken == 2 && forest.stats().logs == 3);
    run(physics, forest, 300);
    forest.reset();
    forest.flush({0.0, 0.0, 0.0});
    GIANT_CHECK(forest.fallen().empty() && forest.stats().broken == 0 && forest.stats().logs == 0 && physics.size() == standing + 1);
    forest.clear();
    GIANT_CHECK(physics.size() == standing - 4 && forest.bodies() == 0);
}

GIANT_TEST("forest: as many trunks break as they land at any frame rate, a third to a half of them") {
    JobSystem jobs(2);
    for (const bool snapped : {false, true}) {
        std::vector<u32> broke;
        for (const double frame : {1.0 / 120.0, 1.0 / 60.0, 1.0 / 30.0, 1.0 / 15.0}) {
            PhysicsWorld physics(jobs);
            ground(physics);
            Forest forest(physics);
            for (int c = 0; c < 4; ++c) {
                const CellCoord at{c % 2 - 1, c / 2 - 1};
                std::vector<TreeSpot> spots;
                for (u32 i = 0; i < 25; ++i) { // (too far apart to touch, felled the same way)
                    spots.push_back(breaker(i, {at.x * world::k_cell_size + 1.0 + 12.6 * (i % 5), 0.0, at.z * world::k_cell_size + 1.0 + 12.6 * (i / 5)}, 1.0f));
                    spots.back().snap = snapped ? 1.0f : 0.0f;
                }
                forest.set_cell(at, 1, spots);
            }
            forest.flush({0.0, 0.0, 0.0});
            for (int c = 0; c < 4; ++c) {
                for (u32 i = 0; i < 25; ++i) {
                    const CellCoord at{c % 2 - 1, c / 2 - 1};
                    const DVec3 foot{at.x * world::k_cell_size + 1.0 + 12.6 * (i % 5), 2.0, at.z * world::k_cell_size + 1.0 + 12.6 * (i / 5)};
                    GIANT_CHECK(forest.impact(foot + DVec3{-1.0, 0.0, 0.0}, 2.0f, 4.0f * world::k_default_tree_strength) == 1);
                    physics.step(frame);
                    forest.after_step();
                }
            }
            for (double t = 0.0; t < 6.0; t += frame) {
                physics.step(frame);
                forest.after_step();
            }
            GIANT_CHECK(forest.stats().fallen == 100);
            broke.push_back(forest.stats().broken);
            GIANT_CHECK(broke.back() >= 20 && broke.back() <= 60);
        }
        GIANT_CHECK(*std::max_element(broke.begin(), broke.end()) - *std::min_element(broke.begin(), broke.end()) <= 8);
    }
    // One with no body, chopped down, and broken as it is laid: its lower trunk is from the cut.
    PhysicsWorld physics(jobs);
    Forest forest(physics);
    forest.set_cell({0, 0}, 1, {breaker(0, {10.0, 0.0, 10.0}, 0.3f)});
    GIANT_CHECK(forest.chop({0, 0}, 0, {9.75, 1.1, 10.0}, {1.0f, 0.0f, 0.0f}, 1000.0f).felled);
    GIANT_CHECK(butt(forest, {0, 0}, 0) != nullptr && butt(forest, {0, 0}, 0)->cut == 1.1f && fallen(forest, {0, 0}, 0)->broken == 4.0f);
}

GIANT_TEST("forest: a wood stomped down and stomped again breaks within its budgets, comes to rest, and leaves no body behind") {
    JobSystem jobs(2);
    PhysicsWorld physics(jobs);
    ground(physics);
    BreakEvents told;
    Forest forest(physics);
    forest.set_breaks(&told);
    const usize before = physics.size();
    const auto wood = [](CellCoord c) {
        std::vector<TreeSpot> out;
        for (u32 i = 0; i < 400; ++i) {
            out.push_back(breaker(i, {c.x * world::k_cell_size + 1.6 + 3.2 * (i % 20), 0.0, c.z * world::k_cell_size + 1.6 + 3.2 * (i / 20)}, 1.0f));
            out.back().snap = 2.5f;
        }
        return out;
    };
    // Far off, no bodies: laid down at once, some broken as they land, and the rest by the next stomp.
    forest.sync({5000.0, 0.0, 0.0});
    forest.set_cell({-1, 0}, 1, wood({-1, 0}));
    GIANT_CHECK(forest.impact({-32.0, 0.0, 32.0}, 200.0f, 1e6f) == 400);
    const u32 landed = forest.stats().broken;
    GIANT_CHECK(landed > 80 && landed < 220);
    forest.impact({-32.0, 0.0, 32.0}, 200.0f, 1e6f);
    GIANT_CHECK(forest.stats().broken == 400 && forest.bodies() == 0);
    forest.remove_cell({-1, 0});
    // Near: felled as bodies, stomped every step for a while.
    forest.set_cell({0, 0}, 1, wood({0, 0}));
    forest.flush({32.0, 0.0, 32.0});
    u32 last = 0;
    for (int k = 0; k < 60; ++k) {
        forest.impact({32.0, 0.0, 32.0}, 100.0f, 1e6f);
        const u32 now = forest.stats().broken;
        GIANT_CHECK(now - last <= forest.settings().breaks_per_step);
        run(physics, forest, 1);
        last = forest.stats().broken;
    }
    GIANT_CHECK(forest.stats().fallen == 400 && forest.stats().broken == 400);
    run(physics, forest, 1500);
    GIANT_CHECK(forest.stats().falling < 20);
    for (const FallenTree& t : forest.fallen().at({0, 0}).trees) {
        GIANT_CHECK(std::isfinite(t.at.position.x) && t.at.position.y > -3.0 && t.at.position.y < 12.0);
    }
    GIANT_CHECK(forest.bodies() == 3 * 400 && physics.size() == before + 3 * 400);
    forest.clear();
    GIANT_CHECK(physics.size() == before && forest.bodies() == 0);
}

GIANT_TEST("forest: however tall and however hard they are struck, trees come down by their stumps") {
    for (const float height : {8.0f, 12.0f, 28.0f, 60.0f}) {
        for (const float snap : {0.0f, world::k_default_tree_snap}) {
            for (const float breaks : {0.0f, 1.0f}) {
                JobSystem jobs(2);
                PhysicsWorld physics(jobs);
                ground(physics);
                Forest forest(physics);
                std::vector<TreeSpot> spots;
                for (u32 i = 0; i < 9; ++i) {
                    TreeSpot s = breaker(i, {5.0 + 26.0 * (i % 3), 0.0, 5.0 + 26.0 * (i / 3)}, breaks);
                    s.height = height;
                    s.trunk_radius = height / 60.0f;
                    s.break_at = 0.42f * height;
                    s.snap = snap;
                    spots.push_back(s);
                }
                forest.set_cell({0, 0}, 1, spots);
                forest.flush({30.0, 0.0, 30.0});
                GIANT_CHECK(forest.impact({32.0, 1.5, 33.0}, 90.0f, 200.0f * world::k_default_tree_strength) == 9);
                run(physics, forest, 900);
                for (const TreeSpot& s : spots) {
                    const FallenTree* const f = fallen(forest, {0, 0}, s.point);
                    GIANT_CHECK(f != nullptr);
                    if (f == nullptr) continue;
                    GIANT_CHECK(lean(f->at) > 60.0f);
                    GIANT_CHECK(std::hypot(f->at.position.x - s.at.position.x, f->at.position.z - s.at.position.z) < 0.6 * height);
                }
            }
        }
    }
}

GIANT_TEST("forest: a felled tree throws up dust where it lands, and one hung up in another no ball of it") {
    for (const float height : {12.0f, 28.0f}) {
        for (const double gap : {1.3, 0.5, 0.25}) { // (the others past its reach: it lands; or it is caught)
            JobSystem jobs(2);
            PhysicsWorld physics(jobs);
            ground(physics);
            Forest forest(physics);
            Dust dust;
            forest.set_dust(&dust);
            std::vector<TreeSpot> spots;
            for (u32 i = 0; i < 12; ++i) { // the first falls among the others
                TreeSpot s = breaker(i, i == 0 ? DVec3{5.0, 0.0, 30.0} : DVec3{5.0 + gap * height, 0.0, 24.0 + 1.1 * i}, 0.0f);
                s.height = height;
                s.trunk_radius = height / 60.0f;
                s.strength = i == 0 ? world::k_default_tree_strength : 1.0e9f;
                spots.push_back(s);
            }
            forest.set_cell({0, 0}, 1, spots);
            forest.flush({30.0, 0.0, 30.0});
            GIANT_CHECK(forest.chop({0, 0}, 0, {5.0 + height / 60.0, 1.1, 30.0}, {-1.0f, 0.0f, 0.0f}, 1.0e6f).felled);
            u32 thrown = 0;
            float thickest = 0.0f;
            for (int i = 0; i < 1800; ++i) {
                physics.step(PhysicsWorld::k_step_seconds);
                forest.after_step();
                for (const DustEvent& e : dust.events()) thrown += e.source == DustSource::tree ? 1u : 0u;
                dust.clear_events();
                dust.step(static_cast<float>(PhysicsWorld::k_step_seconds), {});
                for (const DustPuff& p : dust.puffs()) thickest = std::max(thickest, p.density * p.radius);
            }
            GIANT_CHECK(gap < 1.0 || (thrown >= 1 && thickest > 0.15f));
            GIANT_CHECK(thrown <= 4);
            GIANT_CHECK(thickest < 0.55f);
        }
    }
}

GIANT_TEST("forest: on a hillside the heap a felled wood makes comes to rest, whole trunks or broken ones, at any frame rate") {
    for (const float breaks : {0.0f, 1.0f}) {
        for (const int frames : {60, 20}) {
            JobSystem jobs(2);
            PhysicsWorld physics(jobs);
            ground(physics, 15.0);
            Forest forest(physics);
            std::vector<TreeSpot> wood;
            for (u32 i = 0; i < 500; ++i) {
                const double x = 2.0 + 2.5 * (i % 24);
                wood.push_back(tree(i, {x, -x * std::tan(15.0 * 3.14159265358979 / 180.0), 2.0 + 2.5 * (i / 24)}));
                wood.back().breaks = breaks;
                wood.back().break_at = breaks > 0.0f ? 4.0f : 0.0f;
            }
            forest.set_cell({0, 0}, 1, wood);
            forest.flush({32.0, -8.0, 28.0});
            forest.impact({32.0, -8.0, 28.0}, 80.0f, 1e7f);
            u32 stirred = 0;
            std::unordered_map<u32, bool> was;
            for (int s = 0; s < 15 * frames; ++s) {
                physics.step(1.0 / frames);
                forest.after_step();
                forest.sync({32.0, -8.0, 28.0});
                // None is shown moving again once its body sleeps.
                for (const FallenTree& t : forest.fallen().at({0, 0}).trees) {
                    const auto b = physics.state(forest.body_of({0, 0}, t.point));
                    bool& moved = was.try_emplace(t.point, true).first->second;
                    if (t.moving && !moved && b && !b->active) ++stirred;
                    moved = t.moving;
                }
            }
            GIANT_CHECK(forest.stats().fallen == 500 && forest.stats().laid == 0);
            GIANT_CHECK(stirred <= 5);
            // (At most about 50; some 300 whole ones and 450 broken while they rolled on like poles.)
            GIANT_CHECK(physics.stats().active < 150);
            if (physics.stats().active >= 150 || stirred > 5) std::printf("breaks %.0f, %d frames: %u awake, %u stirred\n", static_cast<double>(breaks), frames, physics.stats().active, stirred);
        }
    }
}

GIANT_TEST("forest: on bumpy ground nearly every felled tree lies still soon, not rocking on over a bump like a pole") {
    JobSystem jobs(4);
    PhysicsWorld physics(jobs);
    const auto high = [](double x, double z) { return 0.9 * std::sin(0.31 * x) * std::cos(0.27 * z) + 0.35 * std::sin(0.9 * x + 0.5 * z); };
    HeightShape bumps{129, 1.0f, {}};
    for (u32 j = 0; j < 129; ++j) {
        for (u32 i = 0; i < 129; ++i) bumps.heights.push_back(static_cast<float>(high(i, j)));
    }
    BodyDesc g;
    g.parts.push_back({bumps});
    physics.add(g);
    Forest forest(physics);
    std::vector<TreeSpot> wood;
    for (u32 i = 0; i < 300; ++i) {
        const double x = 30.0 + 3.5 * (i % 20);
        const double z = 35.0 + 3.5 * (i / 20);
        wood.push_back(tree(i, {x, high(x, z), z}));
    }
    forest.set_cell({0, 0}, 1, wood);
    forest.flush({64.0, 0.0, 64.0});
    forest.impact({64.0, 0.0, 62.0}, 80.0f, 1e7f);
    for (int s = 0; s < 60 * 12; ++s) {
        physics.step(1.0 / 60.0);
        forest.after_step();
        forest.sync({64.0, 0.0, 64.0});
    }
    GIANT_CHECK(forest.stats().fallen == 300 && forest.stats().laid == 0);
    // (4, each going down slowly; 27 while nothing took their rocking off.)
    GIANT_CHECK(physics.stats().active <= 13);
    if (physics.stats().active > 13) std::printf("    of %u felled, %u still move after 12 s\n", forest.stats().fallen, physics.stats().active);
}

GIANT_TEST("forest: a felled tree afloat turns on as the water turns it, where one on the ground is held") {
    for (const bool afloat : {false, true}) {
        JobSystem jobs(2);
        PhysicsWorld physics(jobs);
        BodyDesc bed;
        bed.parts.push_back({BoxShape{{100.0f, 0.5f, 100.0f}}});
        bed.position = {0.0, afloat ? -6.5 : -0.5, 0.0};
        physics.add(bed);
        world::Water lake;
        lake.name = "lake";
        lake.level = 0.0f;
        lake.kind = world::WaterKind::lake;
        lake.outline = {{-90.0, -90.0}, {90.0, -90.0}, {90.0, 90.0}, {-90.0, 90.0}};
        if (afloat) physics.set_water(std::span<const world::Water>(&lake, 1));
        Forest forest(physics);
        forest.set_cell({0, 0}, 1, {tree(0, {0.0, 0.0, 0.0})});
        forest.flush({0.0, 0.0, 0.0});
        GIANT_CHECK(forest.impact({-1.0, 1.0, 0.0}, 1.5f, 1e5f) == 1);
        run(physics, forest, 60 * 15);
        const BodyId body = forest.body_of({0, 0}, 0);
        physics.set_velocity(body, {}, {0.0f, 0.05f, 0.0f});
        run(physics, forest, 15);
        const float turns = physics.state(body)->angular_velocity.y;
        GIANT_CHECK(afloat ? turns > 0.01f : turns < 0.005f);
        if (afloat ? turns <= 0.01f : turns >= 0.005f) std::printf("    afloat %d: turns at %.4f\n", afloat ? 1 : 0, static_cast<double>(turns));
    }
}

GIANT_TEST("forest: a felled tree and its log that only tremble are shown lying still, and moving once they move") {
    JobSystem jobs(2);
    PhysicsWorld physics(jobs);
    ground(physics);
    Forest forest(physics);
    forest.set_cell({0, 0}, 1, {breaker(0, {10.0, 0.0, 10.0}, 0.3f)});
    forest.flush({0.0, 0.0, 0.0});
    forest.impact({9.0, 2.0, 10.0}, 2.0f, 2.4f * world::k_default_tree_strength);
    std::vector<BodyId> bodies; // all that ever moved and are there still: its crown and its lower trunk
    for (int k = 0; k < 900; ++k) {
        run(physics, forest, 1);
        bodies.insert(bodies.end(), physics.moved().begin(), physics.moved().end());
    }
    std::sort(bodies.begin(), bodies.end());
    bodies.erase(std::unique(bodies.begin(), bodies.end()), bodies.end());
    std::erase_if(bodies, [&](BodyId b) { return !physics.state(b); });
    const auto crown = [&] { return fallen(forest, {0, 0}, 0); };
    const auto lower = [&] { return butt(forest, {0, 0}, 0); };
    GIANT_CHECK(crown() != nullptr && lower() != nullptr);
    if (crown() == nullptr || lower() == nullptr) return;
    GIANT_CHECK(bodies.size() == 2);
    // Rocked to and fro by 2 mm (awake nearly all the time).
    usize redrawn = 0;
    u32 awake = 0;
    for (int k = 0; k < 120; ++k) {
        for (const BodyId b : bodies) physics.set_velocity(b, {0.0f, 0.0f, k % 2 == 0 ? 0.12f : -0.12f}, {});
        run(physics, forest, 1);
        if (k == 60) forest.take_redraw();
        if (k > 60) redrawn += forest.take_redraw().size();
        for (const BodyId b : bodies) awake += physics.state(b)->active ? 1u : 0u;
    }
    GIANT_CHECK(awake > 200);
    if (redrawn != 0 || awake <= 200) std::printf("redrawn %zu, awake %u\n", redrawn, awake);
    GIANT_CHECK(redrawn == 0 && !crown()->moving && !lower()->moving);
    // Pushed along: seen at once, where they are.
    for (const BodyId b : bodies) physics.set_velocity(b, {0.0f, 1.5f, 0.0f}, {});
    run(physics, forest, 6);
    GIANT_CHECK(crown()->moving && lower()->moving && !forest.take_redraw().empty());
    const auto there = physics.state(forest.body_of({0, 0}, 0));
    GIANT_CHECK(there && std::abs(there->position.y - crown()->at.position.y) < 0.03);
}

GIANT_TEST("forest: a log lies still on a gentle slope at any frame rate, and rolls down a steep one") {
    for (const double slope : {2.0, 15.0}) {
        for (const int frames : {20, 60, 144}) {
            JobSystem jobs(2);
            PhysicsWorld physics(jobs);
            ground(physics, slope);
            Forest forest(physics);
            forest.set_cell({0, 0}, 1, {breaker(0, {10.0, -10.0 * std::tan(slope * 3.14159265358979 / 180.0), 20.0}, 0.3f)});
            forest.flush({0.0, 0.0, 0.0});
            forest.impact({10.0, 2.0 - 10.0 * std::tan(slope * 3.14159265358979 / 180.0), 19.0}, 2.5f, 2.4f * world::k_default_tree_strength); // (falls along the slope's contour)
            const auto later = [&](int seconds) {
                for (int s = 0; s < seconds * frames; ++s) {
                    physics.step(1.0 / frames);
                    forest.after_step();
                }
            };
            later(6);
            const FallenLog* const first = butt(forest, {0, 0}, 0);
            GIANT_CHECK(first != nullptr);
            if (first == nullptr) return;
            const double x = first->at.position.x;
            later(6);
            const double went = butt(forest, {0, 0}, 0)->at.position.x - x;
            if (slope < 10.0) GIANT_CHECK(std::abs(went) < 0.05);
            if (slope > 10.0) GIANT_CHECK(went > 1.0);
        }
    }
}
