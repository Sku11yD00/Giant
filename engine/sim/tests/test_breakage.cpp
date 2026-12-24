// Breakable kits: pieces struck hard enough come loose, what they held up
// falls with them, and stopping puts everything back.
#include "giant/sim/scene_physics.h"

#include "giant_test.h"

#include <algorithm>
#include <cmath>

using namespace giant;
using namespace giant::sim;
using world::Entity;
using world::EntityId;
using world::Scene;

namespace {

void run(PhysicsWorld& physics, ScenePhysics& follow, Scene& scene, int steps) {
    for (int i = 0; i < steps; ++i) {
        const world::SceneChanges c = scene.take_changes();
        follow.sync(scene, c.ids, c.all);
        physics.step(1.0 / 60.0);
        follow.update_poses();
    }
}

world::KitPiece cube(DVec3 at, Vec3 scale) {
    world::KitPiece p;
    p.shape = world::Shape::cube;
    p.transform.position = at;
    p.transform.scale = scale;
    return p;
}

// A ground plane 200 m across, top at y = 0.
void ground(Scene& scene) {
    Entity e;
    e.shape = world::Shape::plane;
    e.transform.scale = {200.0f, 1.0f, 200.0f};
    scene.add(e);
}

EntityId place(Scene& scene, const std::string& kit, DVec3 at) {
    Entity e;
    e.shape = world::Shape::kit;
    e.kit = kit;
    e.transform.position = at;
    return scene.add(e);
}

// Three 1 m blocks stacked: 0 at the bottom (y 0 to 1), 1, then 2 on top.
world::Kit tower(bool breakable) {
    world::Kit k;
    k.name = "tower";
    k.breakable = breakable;
    for (int i = 0; i < 3; ++i) k.pieces.push_back(cube({0.0, 0.5 + i, 0.0}, {1.0f, 1.0f, 1.0f}));
    return k;
}

// A 4 m house: four walls 3 m tall, 0.2 thick, and a roof slab on them.
world::Kit house() {
    world::Kit k;
    k.name = "house";
    k.breakable = true;
    k.pieces.push_back(cube({0.0, 1.5, -1.9}, {4.0f, 3.0f, 0.2f})); // north
    k.pieces.push_back(cube({0.0, 1.5, 1.9}, {4.0f, 3.0f, 0.2f}));  // south
    k.pieces.push_back(cube({-1.9, 1.5, 0.0}, {0.2f, 3.0f, 3.6f})); // west
    k.pieces.push_back(cube({1.9, 1.5, 0.0}, {0.2f, 3.0f, 3.6f}));  // east
    k.pieces.push_back(cube({0.0, 3.1, 0.0}, {4.0f, 0.2f, 4.0f}));  // roof
    return k;
}

const PiecePose* loose(const ScenePhysics& follow, EntityId id, u32 piece) {
    const auto it = follow.piece_poses().find(id);
    if (it == follow.piece_poses().end()) return nullptr;
    for (const PiecePose& p : it->second) {
        if (p.piece == piece) return &p;
    }
    return nullptr;
}

} // namespace

GIANT_TEST("breakage: a blow knocks out the middle of a tower, the top falls with it, reset puts it back") {
    JobSystem jobs(2);
    PhysicsWorld physics(jobs);
    ScenePhysics follow(physics);
    Scene scene;
    ground(scene);
    scene.kits.push_back(tower(true));
    const EntityId t = place(scene, "tower", {0.0, 0.0, 0.0});
    run(physics, follow, scene, 1);
    // Too weak: nothing.
    GIANT_CHECK(follow.impact({0.6, 1.5, 0.0}, 0.3f, 1000.0f) == 0 && follow.stats().broken_kits == 0);
    // Hard, at the middle block's side: it and the block it held up come loose.
    GIANT_CHECK(follow.impact({0.6, 1.5, 0.0}, 0.3f, 6000.0f) == 2);
    ScenePhysicsStats s = follow.stats();
    GIANT_CHECK(s.broken_kits == 1 && s.loose_pieces == 2 && loose(follow, t, 0) == nullptr);
    GIANT_CHECK(loose(follow, t, 1) != nullptr && loose(follow, t, 2) != nullptr);
    GIANT_CHECK(loose(follow, t, 1)->moving() && loose(follow, t, 2)->moving()); // thrown loose
    run(physics, follow, scene, 240);
    // Down: still again (drawn into the voxel world).
    for (int i = 0; i < 400 && (loose(follow, t, 1)->moving() || loose(follow, t, 2)->moving()); ++i) {
        run(physics, follow, scene, 1);
    }
    GIANT_CHECK(!loose(follow, t, 1)->moving() && !loose(follow, t, 2)->moving());
    // Knocked away from the blow (-x), down on the ground; the bottom block stands.
    const PiecePose* middle = loose(follow, t, 1);
    const PiecePose* top = loose(follow, t, 2);
    GIANT_CHECK(middle != nullptr && middle->at.position.x < -0.3 && middle->at.position.y < 1.2);
    GIANT_CHECK(top != nullptr && top->at.position.y < 2.0);
    const auto hit = physics.raycast({0.0, 10.0, 0.0}, {0.0f, -1.0f, 0.0f}, 20.0);
    GIANT_CHECK(hit && follow.entity_of(hit->body) == t);
    // Reset: whole again, one body, nothing loose.
    follow.reset_poses();
    s = follow.stats();
    GIANT_CHECK(s.broken_kits == 0 && s.loose_pieces == 0 && follow.piece_poses().empty());
    const auto again = physics.raycast({0.0, 10.0, 0.0}, {0.0f, -1.0f, 0.0f}, 20.0);
    GIANT_CHECK(again && std::fabs(again->point.y - 3.0) < 0.01 && follow.entity_of(again->body) == t);
    // A kit that is not breakable does not break.
    scene.kits[0].breakable = false;
    run(physics, follow, scene, 2);
    GIANT_CHECK(follow.impact({0.6, 1.5, 0.0}, 0.3f, 1e6f) == 0);
}

GIANT_TEST("breakage: a heavy ball thrown at a house knocks a wall out; the roof stays on the other three") {
    JobSystem jobs(2);
    PhysicsWorld physics(jobs);
    ScenePhysics follow(physics);
    Scene scene;
    ground(scene);
    scene.kits.push_back(house());
    const EntityId h = place(scene, "house", {0.0, 0.0, 0.0});
    run(physics, follow, scene, 1);
    // 500 kg at 20 m/s into the east wall (about 10000 N s).
    BodyDesc ball;
    ball.motion = Motion::dynamic;
    ball.mass = 500.0f;
    ball.position = {6.0, 1.5, 0.0};
    ball.linear_velocity = {-20.0f, 0.0f, 0.0f};
    ball.parts.push_back({SphereShape{0.5f}});
    physics.add(ball);
    run(physics, follow, scene, 180);
    const ScenePhysicsStats s = follow.stats();
    GIANT_CHECK(s.broken_kits == 1 && loose(follow, h, 3) != nullptr);
    // The roof rests on the other walls; they stand.
    GIANT_CHECK(loose(follow, h, 4) == nullptr && loose(follow, h, 0) == nullptr && loose(follow, h, 1) == nullptr);
    const PiecePose* wall = loose(follow, h, 3);
    GIANT_CHECK(wall != nullptr && wall->at.position.y < 1.4); // fallen over
}

GIANT_TEST("breakage: a wall knocked out from under a roof on two walls brings the roof down; edits mend") {
    JobSystem jobs(2);
    PhysicsWorld physics(jobs);
    ScenePhysics follow(physics);
    Scene scene;
    ground(scene);
    // A shelter: two walls and a roof on them.
    world::Kit k = house();
    k.name = "shelter";
    k.pieces.erase(k.pieces.begin(), k.pieces.begin() + 2); // west, east, roof
    scene.kits.push_back(k);
    const EntityId h = place(scene, "shelter", {0.0, 0.0, 0.0});
    run(physics, follow, scene, 1);
    // Both walls out: the roof (held by nothing on the ground) falls too.
    GIANT_CHECK(follow.impact({-2.3, 1.5, 0.0}, 0.5f, 5000.0f) == 1);
    GIANT_CHECK(loose(follow, h, 2) == nullptr); // the east wall still holds it
    GIANT_CHECK(follow.impact({2.3, 1.5, 0.0}, 0.5f, 5000.0f) == 2);
    GIANT_CHECK(loose(follow, h, 2) != nullptr && follow.stats().loose_pieces == 3);
    run(physics, follow, scene, 180);
    GIANT_CHECK(loose(follow, h, 2)->at.position.y < 2.5); // down (on the fallen walls)
    // Moving the kit mends it, where it now is.
    scene.modify(h)->transform.position = {10.0, 0.0, 0.0};
    run(physics, follow, scene, 2);
    GIANT_CHECK(follow.stats().broken_kits == 0 && follow.piece_poses().empty());
    const auto hit = physics.raycast({10.0, 10.0, 0.0}, {0.0f, -1.0f, 0.0f}, 20.0);
    GIANT_CHECK(hit && follow.entity_of(hit->body) == h && std::fabs(hit->point.y - 3.2) < 0.01);
    // A colour change does not.
    GIANT_CHECK(follow.impact({7.7, 1.5, 0.0}, 0.5f, 5000.0f) == 1);
    scene.modify(h)->material.base_color = {1.0f, 0.0f, 0.0f};
    run(physics, follow, scene, 2);
    GIANT_CHECK(follow.stats().broken_kits == 1);
    // Gone from the scene: its bodies go.
    scene.remove(h);
    run(physics, follow, scene, 2);
    GIANT_CHECK(follow.stats().broken_kits == 0 && follow.stats().loose_pieces == 0 && physics.size() == 1);
}

GIANT_TEST("breakage: a kit made breakable after it was placed reports hits on every piece struck") {
    JobSystem jobs(2);
    PhysicsWorld physics(jobs);
    ScenePhysics follow(physics);
    Scene scene;
    ground(scene);
    // Two 1 m blocks side by side, not breakable yet.
    world::Kit k;
    k.name = "pair";
    k.pieces.push_back(cube({-0.5, 0.5, 0.0}, {1.0f, 1.0f, 1.0f}));
    k.pieces.push_back(cube({0.5, 0.5, 0.0}, {1.0f, 1.0f, 1.0f}));
    scene.kits.push_back(k);
    const EntityId p = place(scene, "pair", {0.0, 0.0, 0.0});
    run(physics, follow, scene, 2);
    scene.kits[0].breakable = true; // as set_kit_breakable does, with the body made
    run(physics, follow, scene, 2);
    // A tonne dropped from 6 m across both.
    BodyDesc box;
    box.motion = Motion::dynamic;
    box.mass = 1000.0f;
    box.position = {0.0, 7.0, 0.0};
    box.parts.push_back({BoxShape{{1.5f, 0.5f, 0.5f}}});
    physics.add(box);
    run(physics, follow, scene, 120);
    GIANT_CHECK(loose(follow, p, 0) != nullptr && loose(follow, p, 1) != nullptr);
}

GIANT_TEST("breakage: a flattened piece never collides, the rest still break true; a kit all loose still counts") {
    JobSystem jobs(2);
    PhysicsWorld physics(jobs);
    ScenePhysics follow(physics);
    Scene scene;
    ground(scene);
    // Piece 0 a disc flattened to nothing (no shape), then two cubes.
    world::Kit k;
    k.name = "odd";
    k.breakable = true;
    world::KitPiece disc = cube({0.0, 5.0, 0.0}, {1.0f, 0.0f, 1.0f});
    disc.shape = world::Shape::sphere;
    k.pieces.push_back(disc);
    k.pieces.push_back(cube({-3.0, 0.5, 0.0}, {1.0f, 1.0f, 1.0f}));
    k.pieces.push_back(cube({3.0, 0.5, 0.0}, {1.0f, 1.0f, 1.0f}));
    scene.kits.push_back(k);
    const EntityId o = place(scene, "odd", {0.0, 0.0, 0.0});
    run(physics, follow, scene, 2);
    // A ball into piece 2: that one comes loose, not piece 1.
    BodyDesc ball;
    ball.motion = Motion::dynamic;
    ball.mass = 500.0f;
    ball.position = {7.0, 0.5, 0.0};
    ball.linear_velocity = {-20.0f, 0.0f, 0.0f};
    ball.parts.push_back({SphereShape{0.5f}});
    physics.add(ball);
    run(physics, follow, scene, 60);
    GIANT_CHECK(loose(follow, o, 2) != nullptr && loose(follow, o, 1) == nullptr && loose(follow, o, 0) == nullptr);
    // The other cube too: every colliding piece loose, the placement still counted, not refused.
    GIANT_CHECK(follow.impact({-3.6, 0.5, 0.0}, 0.3f, 1e5f) == 1);
    const ScenePhysicsStats s = follow.stats();
    GIANT_CHECK(s.refused == 0 && s.entity_bodies == 2 && s.loose_pieces == 2);
    run(physics, follow, scene, 30); // and they fall without trouble
}

GIANT_TEST("breakage: placements waiting to be made again after their kit changed do not break by the old pieces") {
    JobSystem jobs(2);
    PhysicsWorld physics(jobs);
    ScenePhysicsSettings settings;
    settings.entities_per_sync = 1; // one tower made a sync
    ScenePhysics follow(physics, settings);
    Scene scene;
    ground(scene);
    scene.kits.push_back(tower(true));
    place(scene, "tower", {0.0, 0.0, 0.0});
    place(scene, "tower", {10.0, 0.0, 0.0});
    run(physics, follow, scene, 4);
    GIANT_CHECK(follow.impact({0.6, 2.5, 0.0}, 0.3f, 6000.0f) == 1);
    GIANT_CHECK(follow.impact({10.6, 2.5, 0.0}, 0.3f, 6000.0f) == 1);
    // The kit is cut to its bottom block; one placement is made again a sync.
    scene.kits[0].pieces.resize(1);
    run(physics, follow, scene, 1);
    GIANT_CHECK(follow.stats().broken_kits == 1); // the other still waits, broken
    // The one made again has no middle block now; the one waiting holds the
    // old pieces, so a blow waits for it (it must not break by them).
    GIANT_CHECK(follow.impact({0.6, 1.5, 0.0}, 0.3f, 6000.0f) == 0);
    GIANT_CHECK(follow.impact({10.6, 1.5, 0.0}, 0.3f, 6000.0f) == 0);
    run(physics, follow, scene, 4);
    // Both made again from the new kit: they break as it is now.
    follow.reset_poses();
    run(physics, follow, scene, 1);
    GIANT_CHECK(follow.impact({0.6, 1.5, 0.0}, 0.3f, 6000.0f) == 0); // nothing there now
    GIANT_CHECK(follow.impact({0.6, 0.5, 0.0}, 0.3f, 6000.0f) == 1); // the one block
}

GIANT_TEST("breakage: far from the camera loose pieces come down at once as rubble, flat on the ground, with dust") {
    JobSystem jobs(2);
    PhysicsWorld physics(jobs);
    ScenePhysics follow(physics);
    Dust dust;
    follow.set_dust(&dust);
    follow.set_camera({2000.0, 10.0, 0.0}); // past simulate_radius (600 m)
    Scene scene;
    ground(scene);
    scene.kits.push_back(house());
    const EntityId h = place(scene, "house", {0.0, 0.0, 0.0});
    run(physics, follow, scene, 1);
    const usize bodies = physics.size();
    // A blow on the whole house: every piece comes loose, none a body.
    GIANT_CHECK(follow.impact({0.0, 1.5, 0.0}, 10.0f, 1e6f) == 5);
    ScenePhysicsStats s = follow.stats();
    GIANT_CHECK(s.broken_kits == 1 && s.loose_pieces == 0 && s.rubble == 5);
    GIANT_CHECK(physics.size() == bodies - 1); // the house's body gone, no new ones
    for (u32 i = 0; i < 5; ++i) {
        const PiecePose* p = loose(follow, h, i);
        GIANT_CHECK(p != nullptr);
        if (p == nullptr) continue;
        // Its thinnest side (0.2 m) down, on the ground.
        GIANT_CHECK(std::fabs(p->at.position.y - 0.1) < 0.02);
        const Vec3 s3 = p->at.scale;
        const float thin = std::min({s3.x, s3.y, s3.z});
        const Vec3 up = rotate(p->at.rotation, Vec3{s3.x == thin ? 1.0f : 0.0f, s3.y == thin ? 1.0f : 0.0f,
                                                    s3.z == thin ? 1.0f : 0.0f});
        GIANT_CHECK(std::fabs(std::fabs(up.y) - 1.0f) < 1e-3f);
    }
    GIANT_CHECK(dust.puffs().size() == 1);
    // Rubble lies still: steps move nothing of it.
    const PiecePose before = *loose(follow, h, 4);
    run(physics, follow, scene, 30);
    GIANT_CHECK(loose(follow, h, 4)->at == before.at);
    follow.reset_poses();
    s = follow.stats();
    GIANT_CHECK(s.broken_kits == 0 && s.rubble == 0 && follow.piece_poses().empty());
}

GIANT_TEST("breakage: near the camera at most max_loose pieces fall as bodies, the rest as rubble") {
    JobSystem jobs(2);
    PhysicsWorld physics(jobs);
    ScenePhysicsSettings settings;
    settings.max_loose = 2;
    ScenePhysics follow(physics, settings);
    follow.set_camera({10.0, 2.0, 10.0});
    Scene scene;
    ground(scene);
    scene.kits.push_back(house());
    const EntityId h = place(scene, "house", {0.0, 0.0, 0.0});
    run(physics, follow, scene, 1);
    GIANT_CHECK(follow.impact({0.0, 1.5, 0.0}, 10.0f, 1e6f) == 5);
    ScenePhysicsStats s = follow.stats();
    GIANT_CHECK(s.loose_pieces == 2 && s.rubble == 3);
    run(physics, follow, scene, 120);
    for (u32 i = 0; i < 5; ++i) {
        const PiecePose* p = loose(follow, h, i);
        GIANT_CHECK(p != nullptr && p->at.position.y > -0.5 && p->at.position.y < 3.0);
    }
    // A second house: the first's pieces, long at rest, give up their bodies (lying where they
    // are) so two of the new house's fall as bodies; the rest come down as rubble.
    // (Until the two fallen as bodies are at rest: asleep, PiecePose::k_still updates.)
    for (int k = 0; k < 40; ++k) {
        bool all_still = true;
        for (u32 i = 0; i < 5; ++i) all_still = all_still && !loose(follow, h, i)->moving();
        if (all_still) break;
        run(physics, follow, scene, 30);
    }
    for (u32 i = 0; i < 5; ++i) GIANT_CHECK(!loose(follow, h, i)->moving());
    const PiecePose rested = *loose(follow, h, 0);
    const EntityId h2 = place(scene, "house", {30.0, 0.0, 0.0});
    run(physics, follow, scene, 2);
    GIANT_CHECK(follow.impact({30.0, 1.5, 0.0}, 10.0f, 1e6f) == 5);
    s = follow.stats();
    GIANT_CHECK(s.loose_pieces == 2 && s.rubble == 8 && s.broken_kits == 2);
    GIANT_CHECK(loose(follow, h2, 4) != nullptr);
    usize falling = 0;
    for (u32 i = 0; i < 5; ++i) falling += loose(follow, h2, i)->moving() ? 1u : 0u;
    GIANT_CHECK(falling == 2);
    for (u32 i = 0; i < 5; ++i) GIANT_CHECK(!loose(follow, h, i)->moving());
    GIANT_CHECK(loose(follow, h, 0)->at == rested.at); // (lies where it came to rest)
    run(physics, follow, scene, 120);
    GIANT_CHECK(loose(follow, h, 0)->at == rested.at);
    // Stopping puts both back whole.
    follow.reset_poses();
    s = follow.stats();
    GIANT_CHECK(s.broken_kits == 0 && s.rubble == 0 && s.loose_pieces == 0 && follow.piece_poses().empty());
}

GIANT_TEST("breakage: pieces still falling keep their bodies when room is wanted") {
    JobSystem jobs(2);
    PhysicsWorld physics(jobs);
    ScenePhysicsSettings settings;
    settings.max_loose = 2;
    ScenePhysics follow(physics, settings);
    follow.set_camera({10.0, 2.0, 10.0});
    Scene scene;
    ground(scene);
    scene.kits.push_back(house());
    place(scene, "house", {0.0, 0.0, 0.0});
    const EntityId h2 = place(scene, "house", {30.0, 0.0, 0.0});
    run(physics, follow, scene, 1);
    GIANT_CHECK(follow.impact({0.0, 1.5, 0.0}, 10.0f, 1e6f) == 5);
    // At once (the first house's two still in the air): no room, the second's all rubble.
    GIANT_CHECK(follow.impact({30.0, 1.5, 0.0}, 10.0f, 1e6f) == 5);
    const ScenePhysicsStats s = follow.stats();
    GIANT_CHECK(s.loose_pieces == 2 && s.rubble == 8);
    for (u32 i = 0; i < 5; ++i) GIANT_CHECK(!loose(follow, h2, i)->moving());
}

GIANT_TEST("breakage: a blow reaches a kit's far pieces, however far they are from its origin") {
    JobSystem jobs(2);
    PhysicsWorld physics(jobs);
    ScenePhysics follow(physics);
    Scene scene;
    Entity e;
    e.shape = world::Shape::plane;
    e.transform.scale = {3000.0f, 1.0f, 3000.0f};
    scene.add(e);
    // A wall 1.6 km long of 1 m blocks, its origin at one end (a city wall, a dam).
    world::Kit wall;
    wall.name = "wall";
    wall.breakable = true;
    for (int i = 0; i < 400; ++i) wall.pieces.push_back(cube({4.0 * i, 0.5, 0.0}, {1.0f, 1.0f, 1.0f}));
    scene.kits.push_back(wall);
    const EntityId w = place(scene, "wall", {-800.0, 0.0, 0.0});
    run(physics, follow, scene, 1);
    // Its far end, 1.6 km from its origin.
    GIANT_CHECK(follow.impact({-800.0 + 4.0 * 399, 0.5, 0.0}, 2.0f, 1e6f) == 1);
    GIANT_CHECK(loose(follow, w, 399) != nullptr);
    GIANT_CHECK(follow.impact({-800.0 + 4.0 * 200, 0.5, 0.0}, 2.0f, 1e6f) == 1);
    // Out of every piece's reach: nothing.
    GIANT_CHECK(follow.impact({-800.0 + 4.0 * 200, 0.5, 50.0}, 2.0f, 1e6f) == 0);
    // Placed at twice its size, turned a quarter: its far end is 3.2 km off, along z.
    Entity big;
    big.shape = world::Shape::kit;
    big.kit = "wall";
    big.transform.position = {0.0, 0.0, -1300.0};
    big.transform.scale = {2.0f, 2.0f, 2.0f};
    big.transform.rotation = quat_from_axis_angle({0.0f, 1.0f, 0.0f}, -0.5f * k_pi); // +x to +z
    const EntityId b = scene.add(big);
    run(physics, follow, scene, 1);
    const Vec3 far_end = rotate(big.transform.rotation, Vec3{8.0f * 399, 1.0f, 0.0f});
    GIANT_CHECK(follow.impact({far_end.x, 1.0, -1300.0 + far_end.z}, 2.0f, 1e6f) == 1);
    GIANT_CHECK(loose(follow, b, 399) != nullptr);
}

GIANT_TEST("breakage: a kit of thousands of pieces: what touches is found as pair by pair") {
    JobSystem jobs(2);
    PhysicsWorld physics(jobs);
    ScenePhysics follow(physics);
    follow.set_camera({3000.0, 10.0, 0.0}); // (rubble: no bodies to wait on)
    Scene scene;
    ground(scene);
    // A wall 64 blocks wide and 60 high, every other row offset half a block (a brick bond), and
    // loose blocks over it here and there not touching it.
    world::Kit k;
    k.name = "castle";
    k.breakable = true;
    for (int row = 0; row < 60; ++row) {
        for (int i = 0; i < 64; ++i) {
            k.pieces.push_back(cube({i + (row % 2 ? 0.5 : 0.0), 0.25 + 0.5 * row, 0.0}, {1.0f, 0.5f, 0.5f}));
        }
    }
    scene.kits.push_back(k);
    const EntityId c = place(scene, "castle", {0.0, 0.0, 0.0});
    run(physics, follow, scene, 1);
    // Knock out every block of row 30 but one at its west end: what is above stands on that one
    // through the bond; then that one too, and everything above it falls.
    std::vector<u32> row30;
    for (u32 i = 1; i < 64; ++i) row30.push_back(30 * 64 + i);
    for (const u32 i : row30) {
        const DVec3 at = k.pieces[i].transform.position;
        GIANT_CHECK(follow.impact(at, 0.01f, 1e6f) >= 1);
    }
    ScenePhysicsStats s = follow.stats();
    GIANT_CHECK(s.rubble == 63);
    GIANT_CHECK(follow.impact(k.pieces[30 * 64].transform.position, 0.01f, 1e6f) == 1 + 29 * 64);
    s = follow.stats();
    GIANT_CHECK(s.rubble == 64 + 29 * 64);
    GIANT_CHECK(loose(follow, c, 59 * 64 + 63) != nullptr && loose(follow, c, 29 * 64) == nullptr);
}

GIANT_TEST("breakage: rubble lies on fixed things under it, never on its own building's pieces nor on falling ones") {
    JobSystem jobs(2);
    PhysicsWorld physics(jobs);
    ScenePhysics follow(physics);
    follow.set_camera({3000.0, 10.0, 0.0});
    Scene scene;
    ground(scene);
    // A shed 3 m tall (fixed, not breakable) and a dynamic crate resting by it.
    Entity shed;
    shed.shape = world::Shape::cube;
    shed.transform.position = {0.0, 1.5, 0.0};
    shed.transform.scale = {6.0f, 3.0f, 6.0f};
    scene.add(shed);
    Entity crate;
    crate.shape = world::Shape::cube;
    crate.body = world::BodyKind::dynamic;
    crate.transform.position = {20.0, 0.5, 0.0};
    scene.add(crate);
    // The tower stood over the shed (its foot on the shed's roof), and one over the crate.
    scene.kits.push_back(tower(true));
    const EntityId on_shed = place(scene, "tower", {0.0, 3.0, 0.0});
    const EntityId on_crate = place(scene, "tower", {20.0, 1.0, 0.0});
    for (int i = 0; i < 4; ++i) {
        const world::SceneChanges c = scene.take_changes();
        follow.flush(scene, c.ids, c.all);
    }
    // Straight down (a blow from above pushes nothing sideways much): all three blocks as rubble.
    GIANT_CHECK(follow.impact({0.0, 6.2, 0.0}, 0.6f, 1e6f) >= 1);
    GIANT_CHECK(follow.impact({20.0, 4.2, 0.0}, 0.6f, 1e6f) >= 1);
    for (u32 i = 0; i < 3; ++i) {
        const PiecePose* a = loose(follow, on_shed, i);
        const PiecePose* b = loose(follow, on_crate, i);
        if (a != nullptr) {
            // On the shed's roof (y 3) or, thrown off it, on the ground; never inside it.
            const bool over = std::fabs(a->at.position.x) < 3.0 && std::fabs(a->at.position.z) < 3.0;
            GIANT_CHECK(std::fabs(a->at.position.y - (over ? 3.5 : 0.5)) < 0.05);
        }
        if (b != nullptr) {
            // The crate is dynamic: the rubble goes through to the ground.
            GIANT_CHECK(std::fabs(b->at.position.y - 0.5) < 0.05);
        }
    }
    GIANT_CHECK(follow.stats().rubble >= 2);
}

GIANT_TEST("breakage: kept damage stands a placement with its pieces down where kept, through reset; edits mend it") {
    JobSystem jobs(2);
    PhysicsWorld physics(jobs);
    ScenePhysics follow(physics);
    Scene scene;
    ground(scene);
    scene.kits.push_back(tower(true));
    const EntityId t = place(scene, "tower", {0.0, 0.0, 0.0});
    run(physics, follow, scene, 1);
    // Knocked down, and kept as it is (what keep_damage does).
    GIANT_CHECK(follow.impact({0.6, 1.5, 0.0}, 0.3f, 6000.0f) == 2);
    run(physics, follow, scene, 240);
    const std::vector<world::KeptKit> damage = follow.damage();
    GIANT_CHECK(damage.size() == 1);
    if (damage.size() != 1) return;
    GIANT_CHECK(damage[0].entity == t && damage[0].kit == "tower" && damage[0].pieces.size() == 2);
    GIANT_CHECK(damage[0].pieces[0].piece == 1 && damage[0].pieces[1].piece == 2);
    const DVec3 middle = damage[0].pieces[0].position;
    world::CellDamage cell;
    cell.kits = damage;
    scene.set_damage(world::cell_of(damage[0].position), cell);
    GIANT_CHECK(scene.kept_kit(t) != nullptr);
    run(physics, follow, scene, 1);
    // Made again from the record: the two pieces down where kept, with no bodies.
    ScenePhysicsStats s = follow.stats();
    GIANT_CHECK(s.broken_kits == 1 && s.loose_pieces == 0 && s.kept_pieces == 2 && s.rubble == 0);
    const PiecePose* m = loose(follow, t, 1);
    GIANT_CHECK(m != nullptr && m->at.position == middle);
    // Reset (a simulation stopping) leaves it so; the bottom block still stands as a body.
    follow.reset_poses();
    s = follow.stats();
    GIANT_CHECK(s.broken_kits == 1 && s.kept_pieces == 2 && loose(follow, t, 2) != nullptr);
    const auto hit = physics.raycast({0.0, 10.0, 0.0}, {0.0f, -1.0f, 0.0f}, 20.0);
    GIANT_CHECK(hit && follow.entity_of(hit->body) == t && std::fabs(hit->point.y - 1.0) < 0.01);
    // Struck again, the bottom comes loose too, as with any break.
    GIANT_CHECK(follow.impact({0.6, 0.5, 0.0}, 0.3f, 6000.0f) == 1);
    s = follow.stats();
    GIANT_CHECK(s.loose_pieces == 1 && s.kept_pieces == 2);
    // A fresh ScenePhysics (the scene opened again) applies it at once.
    {
        PhysicsWorld other(jobs);
        ScenePhysics fresh(other);
        Scene copy = scene;
        fresh.flush(copy);
        GIANT_CHECK(fresh.stats().kept_pieces == 2 && fresh.stats().broken_kits == 1);
    }
    // Moved: the record no longer matches it, and it stands whole.
    scene.modify(t)->transform.position.x = 1.0;
    run(physics, follow, scene, 1);
    s = follow.stats();
    GIANT_CHECK(s.broken_kits == 0 && s.kept_pieces == 0 && follow.piece_poses().empty());
    // Back, it is broken again; the record taken away, whole.
    scene.modify(t)->transform.position.x = 0.0;
    run(physics, follow, scene, 1);
    GIANT_CHECK(follow.stats().kept_pieces == 2);
    scene.set_damage(world::cell_of(damage[0].position), {});
    run(physics, follow, scene, 1);
    s = follow.stats();
    GIANT_CHECK(s.broken_kits == 0 && s.kept_pieces == 0);
    const auto whole = physics.raycast({0.0, 10.0, 0.0}, {0.0f, -1.0f, 0.0f}, 20.0);
    GIANT_CHECK(whole && std::fabs(whole->point.y - 3.0) < 0.01);
    // A record for a kit no longer breakable does nothing.
    scene.set_damage(world::cell_of(damage[0].position), cell);
    scene.kits[0].breakable = false;
    run(physics, follow, scene, 1);
    GIANT_CHECK(follow.stats().kept_pieces == 0 && follow.stats().broken_kits == 0);
}

namespace {

usize shoot(ScenePhysics& follow, EntityId t, u32 piece, float blow) {
    const ScenePhysics::Strike s{t, piece, blow, {-1.0f, 0.0f, 0.0f}};
    return follow.strike(std::span<const ScenePhysics::Strike>(&s, 1)).at(0);
}

} // namespace

GIANT_TEST("breakage: a ray names the kit piece it met; shots wear a piece until it comes loose; reset forgets wear") {
    JobSystem jobs(2);
    PhysicsWorld physics(jobs);
    ScenePhysics follow(physics);
    Scene scene;
    ground(scene);
    world::Kit k = tower(true);
    k.pieces.insert(k.pieces.begin(), world::KitPiece{}); // a piece that does not collide: indices skip it
    k.pieces.front().shape = world::Shape::decal;
    k.strength = 1000.0f;
    scene.kits.push_back(k);
    const EntityId t = place(scene, "tower", {0.0, 0.0, 0.0});
    run(physics, follow, scene, 1);
    const auto side = [&](double y) { return physics.raycast({5.0, y, 0.0}, {-1.0f, 0.0f, 0.0f}, 10.0); };
    const auto middle = side(1.5);
    GIANT_CHECK(middle && follow.owner_of(middle->body, middle->part).entity == t);
    GIANT_CHECK(middle && follow.owner_of(middle->body, middle->part).piece == 2u); // the second block: piece 2 of the kit
    const auto floor = physics.raycast({20.0, 5.0, 0.0}, {0.0f, -1.0f, 0.0f}, 10.0);
    GIANT_CHECK(floor && !follow.owner_of(floor->body, floor->part).piece.has_value());
    GIANT_CHECK(follow.owner_of(k_no_body, 0).entity == 0);
    // Blows under the strength add up; the third brings it (and the top) down.
    GIANT_CHECK(shoot(follow, t, 2, 400.0f) == 0);
    GIANT_CHECK(shoot(follow, t, 2, 400.0f) == 0 && follow.stats().broken_kits == 0);
    GIANT_CHECK(shoot(follow, t, 0, 5000.0f) == 0); // the decal: nothing to break
    GIANT_CHECK(shoot(follow, t, 2, 400.0f) == 2 && loose(follow, t, 2) && loose(follow, t, 3));
    // A loose piece's own body names it; struck again it is already down.
    const PiecePose* down = loose(follow, t, 2);
    GIANT_CHECK(down != nullptr);
    GIANT_CHECK(shoot(follow, t, 2, 5000.0f) == 0);
    // Wear is forgotten by a reset: two blows again do not break it.
    shoot(follow, t, 1, 600.0f);
    follow.reset_poses();
    GIANT_CHECK(shoot(follow, t, 1, 600.0f) == 0 && follow.stats().broken_kits == 0);
    // And by a move.
    scene.modify(t)->transform.position.x = 0.5;
    run(physics, follow, scene, 1);
    GIANT_CHECK(shoot(follow, t, 1, 600.0f) == 0 && follow.stats().broken_kits == 0);
    // A batch: blows on two pieces in one frame bring both (and the top) down once, counted on the first.
    follow.reset_poses();
    const std::vector<ScenePhysics::Strike> burst{{t, 1, 600.0f, {-1.0f, 0.0f, 0.0f}},
                                                  {t, 1, 600.0f, {-1.0f, 0.0f, 0.0f}},
                                                  {t, 3, 2000.0f, {-1.0f, 0.0f, 0.0f}},
                                                  {t, 3, 2000.0f, {-1.0f, 0.0f, 0.0f}}};
    const std::vector<usize> came = follow.strike(burst);
    GIANT_CHECK(came.size() == 4 && came[0] == 0 && came[1] == 3 && came[2] == 0 && came[3] == 0);
    GIANT_CHECK(follow.stats().loose_pieces == 3);
    // A kit not breakable is never worn down.
    scene.kits[0].breakable = false;
    run(physics, follow, scene, 1);
    GIANT_CHECK(shoot(follow, t, 1, 1e6f) == 0);
}

namespace {
// A kinematic "shin" (a capsule 0.4 m thick, 3 m long, standing) at `at`, striking as `mass` kg.
BodyId shin(PhysicsWorld& physics, DVec3 at, float mass) {
    BodyDesc d;
    d.motion = Motion::kinematic;
    d.position = at;
    d.parts.push_back({CapsuleShape{1.5f, 0.4f}});
    const BodyId id = physics.add(d);
    physics.set_striker(id, mass);
    return id;
}

// Sends the shin along x at `speed` m/s for `steps` fixed steps (as a giant's limb is sent each frame).
void swing(PhysicsWorld& physics, ScenePhysics& follow, Scene& scene, BodyId id, DVec3& at, double speed, int steps) {
    for (int i = 0; i < steps; ++i) {
        at.x += speed / 60.0;
        physics.move_kinematic(id, at, Quat{});
        const world::SceneChanges c = scene.take_changes();
        follow.sync(scene, c.ids, c.all);
        physics.step(1.0 / 60.0);
        follow.update_poses();
    }
}
} // namespace

GIANT_TEST("breakage: a giant's shin kicked through a house's wall knocks it out; one standing in it strikes nothing") {
    JobSystem jobs(2);
    PhysicsWorld physics(jobs);
    ScenePhysics follow(physics);
    Scene scene;
    ground(scene);
    scene.kits.push_back(house());
    const EntityId h = place(scene, "house", {0.0, 0.0, 0.0});
    run(physics, follow, scene, 1);
    // Standing still against the east wall: no blow, however heavy.
    DVec3 at{2.3, 1.6, 0.0};
    const BodyId s = shin(physics, at, 50000.0f);
    GIANT_CHECK(physics.strikers() == 1);
    run(physics, follow, scene, 30);
    GIANT_CHECK(follow.stats().broken_kits == 0);
    // Kicked in at 8 m/s, 2,000 kg (16,000 N s): the wall comes loose at once, thrown in; the roof stays.
    at = {3.5, 1.6, 0.0};
    physics.set_transform(s, at, Quat{});
    physics.set_striker(s, 2000.0f);
    bool struck = false;
    for (int i = 0; i < 20 && !struck; ++i) {
        swing(physics, follow, scene, s, at, -8.0, 1);
        for (const ContactHit& hit : physics.hits()) struck = struck || (hit.striker && !hit.pressed && hit.a == s);
    }
    GIANT_CHECK(struck);
    run(physics, follow, scene, 2);
    GIANT_CHECK(loose(follow, h, 3) != nullptr);
    GIANT_CHECK(loose(follow, h, 4) == nullptr && loose(follow, h, 0) == nullptr);
    // No longer a striker (mass 0), and one removed is forgotten.
    physics.set_striker(s, 0.0f);
    GIANT_CHECK(physics.strikers() == 0);
    physics.set_striker(s, 10.0f);
    physics.remove(s);
    run(physics, follow, scene, 1);
    GIANT_CHECK(physics.strikers() == 0);
}

GIANT_TEST("breakage: a slow shoulder pushed into a wall wears it through over time, at any step rate; glass gives at once") {
    JobSystem jobs(2);
    PhysicsWorld physics(jobs);
    ScenePhysics follow(physics);
    Scene scene;
    ground(scene);
    world::Kit k = house();
    // The north wall is a window.
    k.pieces[0].material.glass = true;
    scene.kits.push_back(k);
    const EntityId h = place(scene, "house", {0.0, 0.0, 0.0});
    run(physics, follow, scene, 1);
    GIANT_CHECK(world::piece_strength(k, 0) == world::k_default_kit_strength * world::k_glass_strength_share);
    GIANT_CHECK(world::piece_strength(k, 3) == world::k_default_kit_strength);
    GIANT_CHECK(world::piece_strength(k, 99) == world::k_default_kit_strength);
    // 600 kg at 0.5 m/s: 300 N s first touch (a fifth of the wall's strength), then pushing on at
    // 300 N s each quarter second: through within about a second, not at the first touch.
    DVec3 at{2.45, 1.6, 0.0};
    const BodyId s = shin(physics, at, 600.0f);
    int touched = -1, through = -1;
    for (int i = 0; i < 180 && through < 0; ++i) {
        swing(physics, follow, scene, s, at, -0.5, 1);
        for (const ContactHit& hit : physics.hits()) {
            if (hit.striker && touched < 0) touched = i;
        }
        if (loose(follow, h, 3) != nullptr) through = i;
    }
    GIANT_CHECK(touched >= 0 && through > touched + 20 && through < touched + 90);
    // A bump of 40 kg at 1 m/s (40 N s) shatters the window, not a wall.
    DVec3 w{0.0, 1.6, -3.0};
    const BodyId b = shin(physics, w, 40.0f);
    for (int i = 0; i < 60 && loose(follow, h, 0) == nullptr; ++i) {
        w.z += 1.0 / 60.0;
        physics.move_kinematic(b, w, Quat{});
        run(physics, follow, scene, 1);
    }
    GIANT_CHECK(loose(follow, h, 0) != nullptr);
    GIANT_CHECK(loose(follow, h, 1) == nullptr && loose(follow, h, 2) == nullptr);
}

GIANT_TEST("breakage: strikers meet no ground height fields and report at most k_most_strikes a step") {
    JobSystem jobs(2);
    PhysicsWorld physics(jobs);
    // A height field under everything.
    BodyDesc g;
    g.position = {-50.0, 0.0, -50.0};
    HeightShape hs;
    hs.samples = 11;
    hs.spacing = 10.0f;
    hs.heights.assign(121, 0.0f);
    g.parts.push_back({hs});
    physics.add(g);
    // 600 small fixed boxes, each met by its own striker sweeping down into it.
    std::vector<BodyId> strikers;
    for (int i = 0; i < 600; ++i) {
        const double x = -45.0 + (i % 30) * 3.0, z = -45.0 + (i / 30) * 3.0;
        BodyDesc box;
        box.position = {x, 0.5, z};
        box.parts.push_back({BoxShape{{0.5f, 0.5f, 0.5f}}});
        physics.add(box);
        BodyDesc d;
        d.motion = Motion::kinematic;
        d.position = {x, 1.3, z};
        d.parts.push_back({SphereShape{0.4f}});
        const BodyId id = physics.add(d);
        physics.set_striker(id, 100.0f);
        strikers.push_back(id);
    }
    for (int i = 0; i < 600; ++i) physics.move_kinematic(strikers[static_cast<usize>(i)], {-45.0 + (i % 30) * 3.0, 1.0, -45.0 + (i / 30) * 3.0}, Quat{});
    physics.step(1.0 / 60.0);
    usize n = 0;
    for (const ContactHit& h : physics.hits()) n += h.striker ? 1 : 0;
    GIANT_CHECK(n > 0 && n <= PhysicsWorld::k_most_strikes);
    // A striker dragged along the ground alone strikes nothing.
    BodyDesc lone;
    lone.motion = Motion::kinematic;
    lone.position = {-45.0, 0.2, 40.0};
    lone.parts.push_back({SphereShape{0.4f}});
    const BodyId l = physics.add(lone);
    physics.set_striker(l, 1000.0f);
    for (int i = 0; i < 10; ++i) {
        physics.move_kinematic(l, {-45.0 + i, 0.2, 40.0}, Quat{});
        physics.step(1.0 / 60.0);
        for (const ContactHit& h : physics.hits()) GIANT_CHECK(!(h.striker && h.a == l));
    }
}
