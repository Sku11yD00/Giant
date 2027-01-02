// Breakable kits: pieces struck hard enough come loose, what they held up
// falls with them, and stopping puts everything back.
#include "giant/sim/scene_physics.h"

#include "giant_test.h"

#include <set>
#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <thread>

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
    // A small house's dust is thin (a whole block's hides what is behind it: density times radius 1.5).
    if (dust.puffs().size() == 1) {
        const float thick = dust.puffs()[0].density * dust.puffs()[0].radius;
        GIANT_CHECK(thick >= 0.29f && thick < 0.9f);
    }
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
    GIANT_CHECK(s.loose_pieces == 2 && s.rubble == 3 && s.flying == 3);
    run(physics, follow, scene, 300); // (the roof thrown up at 15 m/s first)
    GIANT_CHECK(follow.stats().flying == 0);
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
    GIANT_CHECK(falling == 5 && s.flying == 3); // (two as bodies, three through the air without)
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
    GIANT_CHECK(s.flying == 8);
    // Kept as it is now, the damage is what will lie there, not what hangs in the air.
    std::vector<PiecePose> kept(5);
    for (const world::KeptKit& k : follow.damage()) {
        if (k.entity != h2) continue;
        for (const world::KeptPiece& p : k.pieces) kept[p.piece].at.position = p.position;
    }
    run(physics, follow, scene, 400);
    for (u32 i = 0; i < 5; ++i) {
        const PiecePose* p = loose(follow, h2, i);
        GIANT_CHECK(!p->moving() && p->at.position == kept[i].at.position && p->at.position.y > 0.05 && p->at.position.y < 2.5);
    }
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
    // Made again from the record: the two pieces down where kept, with no bodies of their own.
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
    GIANT_CHECK(follow.as_kept(t)); // (streamed out and in again, it is the same)
    // Struck again, the bottom comes loose too, as with any break.
    GIANT_CHECK(follow.impact({0.6, 0.5, 0.0}, 0.3f, 6000.0f) == 1);
    s = follow.stats();
    // (What lay out of the blow's reach lies on.)
    GIANT_CHECK(s.loose_pieces == 1 && s.kept_pieces == 2 && !follow.as_kept(t));
    follow.reset_poses();
    GIANT_CHECK(follow.stats().loose_pieces == 0 && follow.stats().kept_pieces == 2 && loose(follow, t, 1)->at.position == middle);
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

// A cube's corners as a hull (half a metre out each way: a 1 m block at scale 1).
std::vector<Vec3> block_hull() {
    std::vector<Vec3> h;
    for (const float x : {-0.5f, 0.5f}) {
        for (const float y : {-0.5f, 0.5f}) {
            for (const float z : {-0.5f, 0.5f}) h.push_back({x, y, z});
        }
    }
    return h;
}

// A pre-cut file's kit: an uncut look (0), a bottom block (1), and a top block (2, a mesh
// piece by its hull) cut into two halves (3 and 4, level 2).
world::Kit precut() {
    world::Kit k;
    k.name = "precut";
    k.breakable = true;
    world::KitPiece whole;
    whole.shape = world::Shape::mesh;
    whole.mesh = "pillar.glb|Pillar_whole";
    whole.whole = true;
    whole.transform.position = {0.0, 1.0, 0.0};
    whole.transform.scale = {1.0f, 2.0f, 1.0f};
    k.pieces.push_back(whole);
    world::KitPiece bottom = cube({0.0, 0.5, 0.0}, {1.0f, 1.0f, 1.0f});
    bottom.level = 1;
    bottom.material.surface = world::Surface::concrete;
    k.pieces.push_back(bottom);
    world::KitPiece top;
    top.shape = world::Shape::mesh;
    top.mesh = "pillar.glb|L1_top";
    top.level = 1;
    top.hull = block_hull();
    top.transform.position = {0.0, 1.5, 0.0};
    top.material.surface = world::Surface::concrete;
    k.pieces.push_back(top);
    for (const double y : {1.25, 1.75}) {
        world::KitPiece half;
        half.shape = world::Shape::mesh;
        half.mesh = y < 1.5 ? "pillar.glb|L2_top_a" : "pillar.glb|L2_top_b";
        half.parent = 2;
        half.level = 2;
        half.hull = block_hull();
        half.transform.position = {0.0, y, 0.0};
        half.transform.scale = {1.0f, 0.5f, 1.0f};
        half.material.surface = world::Surface::concrete;
        k.pieces.push_back(half);
    }
    return k;
}

} // namespace

GIANT_TEST("breakage: a pre-cut kit stands as its first level, a broken piece comes apart into the pieces cut from it") {
    JobSystem jobs(2);
    PhysicsWorld physics(jobs);
    ScenePhysics follow(physics);
    Scene scene;
    ground(scene);
    scene.kits.push_back(precut());
    const EntityId t = place(scene, "precut", {0.0, 0.0, 0.0});
    run(physics, follow, scene, 1);
    // Standing: the two first-level blocks (the top by its hull), 2 m tall; the uncut look and
    // the halves are not in the way.
    const auto top_hit = physics.raycast({0.0, 10.0, 0.0}, {0.0f, -1.0f, 0.0f}, 20.0);
    GIANT_CHECK(top_hit && std::fabs(top_hit->point.y - 2.0) < 0.02 && follow.entity_of(top_hit->body) == t);
    const auto side = physics.raycast({5.0, 1.5, 0.0}, {-1.0f, 0.0f, 0.0f}, 10.0);
    GIANT_CHECK(side && std::fabs(side->point.x - 0.5) < 0.02);
    GIANT_CHECK(follow.owner_of(side->body, side->part).piece == 2u); // the hull's part names the top block
    // A blow on the top block: it splits, its two halves come loose (and only they).
    GIANT_CHECK(follow.impact({0.6, 1.5, 0.0}, 0.3f, 6000.0f) == 2);
    GIANT_CHECK(follow.stats().loose_pieces == 2);
    const PiecePose* split = loose(follow, t, 2);
    GIANT_CHECK(split != nullptr && split->split && !split->moving());
    GIANT_CHECK(loose(follow, t, 0) == nullptr && loose(follow, t, 1) == nullptr);
    const PiecePose* a = loose(follow, t, 3);
    const PiecePose* b = loose(follow, t, 4);
    GIANT_CHECK(a != nullptr && b != nullptr && !a->split && !b->split && a->moving() && b->moving());
    // Thrown from where they were cut (the top block's place), away from the blow.
    GIANT_CHECK(a != nullptr && std::fabs(a->at.position.y - 1.25) < 0.05);
    GIANT_CHECK(b != nullptr && std::fabs(b->at.position.y - 1.75) < 0.05);
    for (int i = 0; i < 600 && (loose(follow, t, 3)->moving() || loose(follow, t, 4)->moving()); ++i) {
        run(physics, follow, scene, 1);
    }
    a = loose(follow, t, 3);
    b = loose(follow, t, 4);
    GIANT_CHECK(!a->moving() && !b->moving());
    GIANT_CHECK(a->at.position.x < -0.3 && b->at.position.x < -0.3); // knocked off the bottom block (-x)
    GIANT_CHECK(a->at.position.y < 1.5 && b->at.position.y < 1.5);
    // The bottom block stands: 1 m tall now.
    const auto after = physics.raycast({0.0, 10.0, 0.0}, {0.0f, -1.0f, 0.0f}, 20.0);
    GIANT_CHECK(after && std::fabs(after->point.y - 1.0) < 0.02 && follow.entity_of(after->body) == t);
    // Reset: whole again.
    follow.reset_poses();
    GIANT_CHECK(follow.stats().broken_kits == 0 && follow.piece_poses().empty());
    const auto again = physics.raycast({0.0, 10.0, 0.0}, {0.0f, -1.0f, 0.0f}, 20.0);
    GIANT_CHECK(again && std::fabs(again->point.y - 2.0) < 0.02);
}

GIANT_TEST("breakage: hulls made behind: a new kit's body waits for them, never lost, never late for a flush") {
    JobSystem jobs(2);
    PhysicsWorld physics(jobs);
    ScenePhysicsSettings behind;
    behind.hulls_behind = true;
    ScenePhysics follow(physics, behind);
    Scene scene;
    ground(scene);
    // (A big one first: its hulls take the worker far longer than a sync, so the first look finds none ready.)
    world::Kit big = precut();
    big.name = "big";
    const world::KitPiece top = big.pieces[2];
    for (int i = 0; i < 3000; ++i) {
        big.pieces.push_back(top);
        big.pieces.back().transform.position = {2.0 * (i % 50), 1.5, 2.0 + 2.0 * (i / 50)};
    }
    scene.kits = {big, precut()};
    const EntityId large = place(scene, "big", {100.0, 0.0, 0.0});
    const EntityId small = place(scene, "precut", {0.0, 0.0, 0.0});
    Entity box;
    box.shape = world::Shape::cube;
    box.transform.position = {-10.0, 0.5, 0.0};
    const EntityId block = scene.add(box);
    const auto sync = [&] {
        const world::SceneChanges c = scene.take_changes();
        follow.sync(scene, c.ids, c.all);
    };
    const auto wait_for = [&](EntityId id) {
        const auto start = std::chrono::steady_clock::now(); // (a worker may be slow to get a core)
        while (follow.body_of(id) == k_no_body && std::chrono::steady_clock::now() - start < std::chrono::seconds(60)) {
            GIANT_CHECK(follow.grounds_waiting()); // (said to be on its way all along)
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
            sync();
        }
        return follow.body_of(id) != k_no_body;
    };
    sync();
    GIANT_CHECK(follow.body_of(large) == k_no_body);
    GIANT_CHECK(follow.body_of(block) != k_no_body); // (what needs no hulls is not held up)
    // What walks or falls where it will stand waits for it; the rest of the world does not.
    GIANT_CHECK(follow.entities_waiting());
    GIANT_CHECK(follow.ground_waiting(scene.terrain, {101.0, 2.0, 3.0}) && follow.ground_waiting(scene.terrain, {190.0, 2.0, 60.0}, true));
    GIANT_CHECK(!follow.ground_waiting(scene.terrain, {-90.0, 2.0, -90.0}));
    Entity crate;
    crate.shape = world::Shape::cube;
    crate.body = world::BodyKind::dynamic;
    crate.transform.position = {-90.0, 0.5, -90.0};
    const EntityId far = scene.add(crate);
    crate.transform.position = {101.0, 8.0, 3.0};
    const EntityId over = scene.add(crate);
    sync();
    GIANT_CHECK(follow.body_of(large) != k_no_body || (follow.body_of(far) != k_no_body && follow.body_of(over) == k_no_body));
    GIANT_CHECK(wait_for(large) && wait_for(small) && wait_for(over));
    GIANT_CHECK(!follow.ground_waiting(scene.terrain, {101.0, 2.0, 3.0}));
    sync();
    GIANT_CHECK(!follow.grounds_waiting());
    const auto hit = physics.raycast({0.0, 10.0, 0.0}, {0.0f, -1.0f, 0.0f}, 20.0);
    GIANT_CHECK(hit && std::fabs(hit->point.y - 2.0) < 0.02 && follow.entity_of(hit->body) == small);
    // Another kit comes: those there already keep their hulls, so one more of them has its body at once.
    world::Kit other = precut();
    other.name = "other";
    other.pieces[1].transform.scale.x = 1.5f;
    scene.kits.push_back(other);
    const EntityId second = place(scene, "big", {100.0, 0.0, 200.0});
    sync();
    GIANT_CHECK(follow.body_of(second) != k_no_body && follow.body_of(large) != k_no_body);
    // A kit made anew is stood on as it was until its new hulls are in, then as it is.
    for (world::KitPiece& p : scene.kits[0].pieces) p.transform.scale.y *= 1.5f;
    const BodyId was = follow.body_of(large);
    sync();
    GIANT_CHECK(follow.body_of(large) == was);
    scene.modify(large)->transform.position.x = 120.0; // (moved meanwhile: it goes along)
    sync();
    const auto along = physics.raycast({122.0, 10.0, 4.0}, {0.0f, -1.0f, 0.0f}, 20.0);
    GIANT_CHECK(along && follow.entity_of(along->body) == large);
    follow.flush(scene, {}, false); // (and a flush has them all at once)
    GIANT_CHECK(!follow.grounds_waiting() && follow.body_of(large) != k_no_body);
    const auto taller = physics.raycast({122.0, 10.0, 4.0}, {0.0f, -1.0f, 0.0f}, 20.0);
    GIANT_CHECK(taller && std::fabs(taller->point.y - 2.25) < 0.02);
    // Taken away while it waits: nothing left behind.
    scene.kits[0].pieces.pop_back();
    const EntityId gone = place(scene, "big", {-300.0, 0.0, 0.0});
    sync();
    GIANT_CHECK(follow.body_of(gone) == k_no_body);
    scene.remove(gone);
    sync();
    GIANT_CHECK(wait_for(second));
    follow.flush(scene, {}, false);
    GIANT_CHECK(follow.body_of(gone) == k_no_body && !follow.grounds_waiting());
}

GIANT_TEST("breakage: hulls made behind: every cut of a kit made anew gets its new hulls") {
    JobSystem jobs(2);
    PhysicsWorld physics(jobs);
    ScenePhysicsSettings behind;
    behind.hulls_behind = true;
    ScenePhysics follow(physics, behind);
    Scene scene;
    ground(scene);
    const auto cut = [](float tall) {
        world::Kit k = precut();
        k.pieces[2].transform.scale.y = tall;
        k.pieces[2].transform.position.y = 1.0 + 0.5 * static_cast<double>(tall);
        k.other_cuts.set({k, k, k});
        world::match_cuts(k);
        return k;
    };
    scene.kits = {cut(1.0f)};
    std::vector<EntityId> all;
    for (int i = 0; i < 12; ++i) all.push_back(place(scene, "precut", {4.0 * i, 0.0, 0.0}));
    const auto settle = [&] {
        const auto start = std::chrono::steady_clock::now();
        do {
            const world::SceneChanges c = scene.take_changes();
            follow.sync(scene, c.ids, c.all);
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        } while (follow.grounds_waiting() && std::chrono::steady_clock::now() - start < std::chrono::seconds(60));
    };
    for (const float tall : {1.0f, 3.0f, 0.5f}) {
        scene.kits = {cut(tall)};
        settle();
        for (int i = 0; i < 12; ++i) {
            const auto hit = physics.raycast({4.0 * i, 10.0, 0.0}, {0.0f, -1.0f, 0.0f}, 20.0);
            GIANT_CHECK(hit && std::fabs(hit->point.y - 1.0 - static_cast<double>(tall)) < 0.02);
        }
    }
    // Made in more sizes than are kept, then another kit comes: there is room for new sizes again, none wrong.
    for (int k = 0; k < 20; ++k) {
        scene.modify(all[0])->transform.scale = {1.0f, 1.0f + 0.1f * static_cast<float>(k), 1.0f};
        if (k == 15) {
            scene.kits.push_back(precut());
            scene.kits.back().name = "other";
        }
        settle();
        const auto hit = physics.raycast({0.0, 10.0, 0.0}, {0.0f, -1.0f, 0.0f}, 20.0);
        GIANT_CHECK(hit && std::fabs(hit->point.y - 1.5 * (1.0 + 0.1 * k)) < 0.02);
    }
}

GIANT_TEST("breakage stress: hulls made behind: a thousand waiting for theirs hold up nothing else") {
    JobSystem jobs(2);
    PhysicsWorld physics(jobs);
    ScenePhysicsSettings behind;
    behind.hulls_behind = true;
    ScenePhysics follow(physics, behind);
    Scene scene;
    world::Kit big = precut();
    big.name = "big";
    const world::KitPiece top = big.pieces[2];
    for (int i = 0; i < 3000; ++i) big.pieces.push_back(top);
    // (One kit takes the worker a while; a thousand placements of the next one wait behind it.)
    scene.kits = {big, precut()};
    const EntityId heavy = place(scene, "big", {0.0, 0.0, 500.0});
    std::vector<EntityId> all;
    for (int i = 0; i < 1500; ++i) all.push_back(place(scene, "precut", {3.0 * (i % 50), 0.0, 3.0 * (i / 50)}));
    Entity box;
    box.shape = world::Shape::cube;
    box.transform.position = {-50.0, 0.5, 0.0};
    const EntityId last = scene.add(box);
    for (int i = 0; i < 3; ++i) {
        const world::SceneChanges c = scene.take_changes();
        follow.sync(scene, c.ids, c.all);
    }
    GIANT_CHECK(follow.body_of(last) != k_no_body || follow.body_of(heavy) != k_no_body); // (that: a worker done before these syncs)
    // Some go and some change while they wait.
    for (usize i = 0; i < all.size(); i += 3) scene.remove(all[i]);
    for (usize i = 1; i < all.size(); i += 3) scene.modify(all[i])->transform.scale = {1.0f, 1.5f, 1.0f};
    const auto start = std::chrono::steady_clock::now();
    do {
        const world::SceneChanges c = scene.take_changes();
        follow.sync(scene, c.ids, c.all);
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    } while (follow.grounds_waiting() && std::chrono::steady_clock::now() - start < std::chrono::seconds(60));
    GIANT_CHECK(!follow.grounds_waiting());
    for (usize i = 0; i < all.size(); ++i) GIANT_CHECK((follow.body_of(all[i]) != k_no_body) == (i % 3 != 0));
    for (const usize i : {usize{1}, usize{2}, usize{1498}, usize{1499}}) {
        const auto hit = physics.raycast({3.0 * static_cast<double>(i % 50), 10.0, 3.0 * static_cast<double>(i / 50)}, {0.0f, -1.0f, 0.0f}, 20.0);
        GIANT_CHECK(hit && std::fabs(hit->point.y - (i % 3 == 1 ? 3.0 : 2.0)) < 0.02);
    }
}

GIANT_TEST("breakage: a piece of several hulls (a wall round its doorway) stands open in the middle and falls as one") {
    JobSystem jobs(2);
    PhysicsWorld physics(jobs);
    ScenePhysics follow(physics);
    Scene scene;
    ground(scene);
    world::Kit k;
    k.name = "arch";
    k.breakable = true;
    world::KitPiece arch;
    arch.shape = world::Shape::mesh;
    arch.mesh = "arch.glb#cut/few/2/0/1/0";
    arch.level = 1;
    arch.material.surface = world::Surface::brick;
    // Two jambs and a lintel, 3 m wide, 3 m tall, 0.3 deep: a doorway 1.4 by 2.2 in it.
    const auto part = [&](const Vec3& at, const Vec3& size) {
        for (const Vec3& v : block_hull()) arch.hull.push_back(at + Vec3{v.x * size.x, v.y * size.y, v.z * size.z});
        arch.hull_parts.push_back(8);
    };
    part({-1.1f, 1.5f, 0.0f}, {0.8f, 3.0f, 0.3f});
    part({1.1f, 1.5f, 0.0f}, {0.8f, 3.0f, 0.3f});
    part({0.0f, 2.6f, 0.0f}, {1.4f, 0.8f, 0.3f});
    k.pieces.push_back(arch);
    // A lamp post beside it: a part after the arch's three.
    k.pieces.push_back(cube({4.0, 0.5, 0.0}, {0.2f, 1.0f, 0.2f}));
    scene.kits.push_back(k);
    const EntityId t = place(scene, "arch", {0.0, 0.0, 0.0});
    run(physics, follow, scene, 1);
    const auto toward = [&](double x, double y) { return physics.raycast({x, y, 5.0}, {0.0f, 0.0f, -1.0f}, 10.0); };
    GIANT_CHECK(!toward(0.0, 1.0) && !toward(0.6, 2.1) && !toward(-0.6, 0.1)); // through the doorway
    for (const auto& [x, y, piece] : {std::tuple{-1.1, 1.0, 0u}, {1.1, 1.0, 0u}, {0.0, 2.6, 0u}, {4.0, 0.5, 1u}}) {
        const auto hit = toward(x, y);
        GIANT_CHECK(hit && follow.owner_of(hit->body, hit->part).piece == piece && follow.owner_of(hit->body, hit->part).entity == t);
    }
    // Struck at the lintel it comes loose whole, one body, as heavy as its parts (not their box).
    GIANT_CHECK(follow.impact({0.0, 2.6, 0.3}, 0.2f, 20000.0f) == 1);
    const PiecePose* a = loose(follow, t, 0);
    GIANT_CHECK(a != nullptr && a->moving());
    // The standing body is made again without its parts: the post is still named for what it is.
    const auto post = toward(4.0, 0.5);
    GIANT_CHECK(post && follow.owner_of(post->body, post->part).piece == 1u);
    for (int i = 0; i < 900 && loose(follow, t, 0)->moving(); ++i) run(physics, follow, scene, 1);
    a = loose(follow, t, 0);
    GIANT_CHECK(!a->moving() && a->at.position.y > -0.2 && a->at.position.y < 1.0); // lies on the ground
}

GIANT_TEST("breakage: a piece's own strength wins over its kit's; an anchored piece holds without the ground") {
    JobSystem jobs(2);
    PhysicsWorld physics(jobs);
    ScenePhysics follow(physics);
    Scene scene;
    ground(scene);
    world::Kit k = tower(true);
    k.pieces[1].strength = 50000.0f; // the middle block is far stronger than the rest
    scene.kits.push_back(k);
    // A sign: a post (0), a board hung off a wall far above (1, anchored), and a lamp by the
    // board, held only by it (2).
    world::Kit sign;
    sign.name = "sign";
    sign.breakable = true;
    sign.pieces.push_back(cube({0.0, 0.5, 0.0}, {0.2f, 1.0f, 0.2f}));
    sign.pieces.push_back(cube({3.0, 5.0, 0.0}, {1.0f, 1.0f, 0.2f}));
    sign.pieces[1].anchor = true;
    sign.pieces.push_back(cube({4.0, 5.0, 0.0}, {1.0f, 1.0f, 0.2f}));
    scene.kits.push_back(sign);
    const EntityId t = place(scene, "tower", {0.0, 0.0, 0.0});
    const EntityId s = place(scene, "sign", {20.0, 0.0, 0.0});
    run(physics, follow, scene, 1);
    // A blow the kit's strength gives way to but the middle block's does not.
    GIANT_CHECK(follow.impact({0.6, 1.5, 0.0}, 0.3f, 6000.0f) == 0 && follow.stats().broken_kits == 0);
    GIANT_CHECK(follow.impact({0.6, 1.5, 0.0}, 0.3f, 90000.0f) == 2);
    GIANT_CHECK(loose(follow, t, 1) != nullptr && loose(follow, t, 2) != nullptr);
    // The post knocked out: the anchored board and the lamp it holds stay up.
    GIANT_CHECK(follow.impact({20.2, 0.5, 0.0}, 0.3f, 6000.0f) == 1);
    GIANT_CHECK(loose(follow, s, 0) != nullptr && loose(follow, s, 1) == nullptr && loose(follow, s, 2) == nullptr);
    // The board knocked out: the lamp falls with it.
    GIANT_CHECK(follow.impact({23.0, 5.0, 0.2}, 0.3f, 6000.0f) == 2);
    GIANT_CHECK(loose(follow, s, 1) != nullptr && loose(follow, s, 2) != nullptr);
}

GIANT_TEST("breakage: a hull piece's bounds are its own however far its origin, and a blow splits one level at a time") {
    JobSystem jobs(2);
    PhysicsWorld physics(jobs);
    ScenePhysics follow(physics);
    Scene scene;
    ground(scene);
    world::Kit k;
    k.name = "offset";
    k.breakable = true;
    // A bottom block, and a top block whose hull sits 1 to 2 m up from an origin at the kit's (as
    // Blender leaves pieces split off one object).
    k.pieces.push_back(cube({0.0, 0.5, 0.0}, {1.0f, 1.0f, 1.0f}));
    world::KitPiece top;
    top.shape = world::Shape::mesh;
    top.level = 1;
    for (const Vec3& v : block_hull()) top.hull.push_back(v + Vec3{0.0f, 1.5f, 0.0f});
    k.pieces.push_back(top);
    // Cut from the top: two halves, the upper cut again into two quarters.
    for (const float y : {1.25f, 1.75f}) {
        world::KitPiece half;
        half.shape = world::Shape::mesh;
        half.parent = 1;
        half.level = 2;
        for (const Vec3& v : block_hull()) half.hull.push_back(Vec3{v.x, v.y * 0.5f, v.z} + Vec3{0.0f, y, 0.0f});
        k.pieces.push_back(half);
    }
    for (const float x : {-0.25f, 0.25f}) {
        world::KitPiece quarter;
        quarter.shape = world::Shape::mesh;
        quarter.parent = 3;
        quarter.level = 3;
        for (const Vec3& v : block_hull()) quarter.hull.push_back(Vec3{v.x * 0.5f, v.y * 0.5f, v.z} + Vec3{x, 1.75f, 0.0f});
        k.pieces.push_back(quarter);
    }
    scene.kits.push_back(k);
    const EntityId t = place(scene, "offset", {0.0, 0.0, 0.0});
    run(physics, follow, scene, 1);
    const auto top_hit = physics.raycast({0.0, 10.0, 0.0}, {0.0f, -1.0f, 0.0f}, 20.0);
    GIANT_CHECK(top_hit && std::fabs(top_hit->point.y - 2.0) < 0.02);
    // The top alone comes loose (its bounds 1 to 2 m, not -2 to 2: the bottom keeps its footing),
    // as its two halves; the upper half falls whole, its quarters for another blow.
    GIANT_CHECK(follow.impact({0.6, 1.5, 0.0}, 0.3f, 6000.0f) == 2);
    GIANT_CHECK(loose(follow, t, 0) == nullptr);
    GIANT_CHECK(loose(follow, t, 1) != nullptr && loose(follow, t, 1)->split);
    GIANT_CHECK(loose(follow, t, 2) != nullptr && loose(follow, t, 2)->moving());
    GIANT_CHECK(loose(follow, t, 3) != nullptr && !loose(follow, t, 3)->split && loose(follow, t, 3)->moving());
    GIANT_CHECK(loose(follow, t, 4) == nullptr && loose(follow, t, 5) == nullptr);
    // Each falls where its mesh is drawn: the halves start at their own heights, not about the origin.
    for (int i = 0; i < 600 && (loose(follow, t, 2)->moving() || loose(follow, t, 3)->moving()); ++i) run(physics, follow, scene, 1);
    const auto after = physics.raycast({0.0, 10.0, 0.0}, {0.0f, -1.0f, 0.0f}, 20.0);
    GIANT_CHECK(after && after->point.y < 1.6);
}

namespace {
// A kinematic "shin" (a capsule 0.4 m in radius, 2.2 m long: under a roof at 3 m, standing) at `at`, striking as `mass` kg.
BodyId shin(PhysicsWorld& physics, DVec3 at, float mass) {
    BodyDesc d;
    d.motion = Motion::kinematic;
    d.position = at;
    d.parts.push_back({CapsuleShape{0.7f, 0.4f}});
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

GIANT_TEST("breakage: a slow shoulder pushed into a wall wears it through over time; glass gives at once") {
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
    std::printf("  touched at step %d, through at %d\n", touched, through);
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

GIANT_TEST("breakage: strikers meet no ground height fields, report at most k_most_strikes a step and each get their turn") {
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
    GIANT_CHECK(n == PhysicsWorld::k_most_strikes); // (600 would)
    // Pushing on: those left out had their first blow (whole) in the next step.
    std::set<BodyId> struck;
    for (int i = 0; i < 3; ++i) {
        for (const ContactHit& h : physics.hits()) {
            if (h.striker) GIANT_CHECK(struck.insert(h.a).second != h.pressed);
        }
        for (int k = 0; k < 600; ++k) {
            physics.move_kinematic(strikers[static_cast<usize>(k)], {-45.0 + (k % 30) * 3.0, 0.98 - 0.02 * i, -45.0 + (k / 30) * 3.0}, Quat{});
        }
        physics.step(1.0 / 60.0);
    }
    GIANT_CHECK(struck.size() == 600);
    // One made again in another's place pushes on where that one did; a new one's blow is whole.
    for (const bool goes_on : {true, false}) {
        const BodyId old = strikers[goes_on ? 0 : 1];
        const double x = goes_on ? -45.0 : -42.0;
        BodyDesc d;
        d.motion = Motion::kinematic;
        d.position = {x, 0.9, -45.0};
        d.parts.push_back({SphereShape{0.42f}});
        const BodyId again = physics.add(d);
        physics.remove(old);
        physics.set_striker(again, 100.0f, goes_on ? old : k_no_body);
        physics.move_kinematic(again, {x, 0.88, -45.0}, Quat{});
        bool told = false;
        for (int i = 0; i < 3 && !told; ++i) {
            physics.step(1.0 / 60.0);
            for (const ContactHit& h : physics.hits()) {
                if (!h.striker || h.a != again) continue;
                GIANT_CHECK(h.pressed == goes_on);
                told = true;
            }
            physics.move_kinematic(again, {x, 0.86 - 0.02 * i, -45.0}, Quat{});
        }
        GIANT_CHECK(told);
    }
    // A striker pushed down into the ground alone strikes nothing.
    BodyDesc lone;
    lone.motion = Motion::kinematic;
    lone.position = {-45.0, 0.2, 40.0};
    lone.parts.push_back({SphereShape{0.4f}});
    const BodyId l = physics.add(lone);
    physics.set_striker(l, 1000.0f);
    for (int i = 0; i < 10; ++i) {
        physics.move_kinematic(l, {-45.0 + i, 0.4 - 0.05 * i, 40.0}, Quat{});
        physics.step(1.0 / 60.0);
        for (const ContactHit& h : physics.hits()) GIANT_CHECK(!(h.striker && h.a == l));
    }
}

namespace {

// A tower of `storeys`: each of eight concrete wall panels round four floor slabs, breakable.
world::Kit tower_kit(int storeys, float hold = 1.0f) {
    world::Kit k;
    k.name = "tower";
    k.breakable = true;
    k.hold = hold;
    for (int s = 0; s < storeys; ++s) {
        const double y = 3.2 * s;
        for (const double u : {-2.0, 2.0}) {
            k.pieces.push_back(cube({u, y + 1.5, 3.9}, {4.0f, 3.0f, 0.2f}));
            k.pieces.push_back(cube({u, y + 1.5, -3.9}, {4.0f, 3.0f, 0.2f}));
            k.pieces.push_back(cube({3.9, y + 1.5, u}, {0.2f, 3.0f, 4.0f}));
            k.pieces.push_back(cube({-3.9, y + 1.5, u}, {0.2f, 3.0f, 4.0f}));
            for (const double v : {-2.0, 2.0}) k.pieces.push_back(cube({u, y + 3.1, v}, {4.0f, 0.2f, 4.0f}));
        }
    }
    for (world::KitPiece& p : k.pieces) p.material.surface = world::Surface::concrete;
    return k;
}

struct Site {
    JobSystem jobs{2};
    PhysicsWorld physics{jobs};
    ScenePhysics follow;
    Scene scene;
    EntityId id = 0;
    explicit Site(world::Kit kit, bool stress = true) : Site(std::move(kit), settings(stress)) {}
    Site(world::Kit kit, const ScenePhysicsSettings& how) : follow(physics, how) {
        ground(scene);
        Entity e;
        e.shape = world::Shape::kit;
        e.kit = kit.name;
        scene.kits.push_back(std::move(kit));
        id = scene.add(e);
        run(physics, follow, scene, 5);
    }
    static ScenePhysicsSettings settings(bool stress) {
        ScenePhysicsSettings s;
        s.stress = stress;
        return s;
    }
    // Pieces struck out, one blow.
    void out(const std::vector<u32>& pieces) {
        std::vector<ScenePhysics::Strike> strikes;
        for (const u32 p : pieces) strikes.push_back({id, p, 1.0e6f, {0.0f, 0.0f, 1.0f}, 2.0f});
        follow.strike(strikes);
    }
    usize down() const {
        const auto it = follow.piece_poses().find(id);
        return it == follow.piece_poses().end() ? 0 : it->second.size();
    }
    // Until nothing is being weighed (or `steps` have gone).
    void settle(int steps = 1200) {
        for (int i = 0; i < steps && (i < 10 || follow.stats().straining > 0); ++i) run(physics, follow, scene, 1);
    }
};

} // namespace

GIANT_TEST("collapse: a tower stands with a wall panel out, and comes down with most of its ground floor") {
    Site one(tower_kit(5));
    one.out({0});
    one.settle();
    std::printf("  one out: %zu down, %u gave\n", one.down(), one.follow.stats().bonds_gave);
    GIANT_CHECK(one.down() == 1 && one.follow.stats().straining == 0);
    // Six of the eight panels the tower stands on: two hold it by touching, and not for long.
    const std::vector<u32> most{0, 1, 2, 3, 6, 7};
    Site six(tower_kit(5));
    six.out(most);
    GIANT_CHECK(six.down() < 20);
    six.settle();
    std::printf("  six of eight out: %zu of 60 down, %u joints gave\n", six.down(), six.follow.stats().bonds_gave);
    GIANT_CHECK(six.down() >= 55 && six.follow.stats().bonds_gave > 0);
    // Never weighed, or not to be: it stands on what touches.
    Site off(tower_kit(5), false);
    off.out(most);
    off.settle();
    GIANT_CHECK(off.down() == 6 && off.follow.stats().straining == 0);
    Site fort(tower_kit(5, 0.0f));
    fort.out(most);
    fort.settle();
    GIANT_CHECK(fort.down() == 6 && fort.follow.stats().straining == 0);
    // Better built, it bears more.
    Site strong(tower_kit(5, 100.0f));
    strong.out(most);
    strong.settle();
    GIANT_CHECK(strong.down() == 6);
}

GIANT_TEST("collapse: it runs through a building over time; stopped or mended half way it is whole again") {
    Site s(tower_kit(8));
    s.out({0, 1, 2, 3, 6, 7});
    const usize at_once = s.down();
    int steps = 0;
    while (s.follow.stats().straining > 0 && steps < 1200) {
        run(s.physics, s.follow, s.scene, 1);
        ++steps;
    }
    std::printf("  %zu down at once, %zu after %d steps\n", at_once, s.down(), steps);
    GIANT_CHECK(steps >= 5 && steps < 1200 && s.down() > at_once);
    // Moved by an edit while it creaks: made again whole, nothing of the old weighing applied.
    Site m(tower_kit(8));
    m.out({0, 1, 2, 3, 6, 7});
    run(m.physics, m.follow, m.scene, 6);
    m.scene.modify(m.id)->transform.position.x += 20.0;
    m.settle();
    GIANT_CHECK(m.down() == 0 && m.follow.stats().straining == 0);
    // Gone, and all cleared, while it is weighed.
    Site g(tower_kit(8));
    g.out({0, 1, 2, 3, 6, 7});
    run(g.physics, g.follow, g.scene, 6);
    g.scene.remove(g.id);
    g.settle();
    GIANT_CHECK(g.follow.stats().straining == 0);
    Site c(tower_kit(8));
    c.out({0, 1, 2, 3, 6, 7});
    run(c.physics, c.follow, c.scene, 6);
    c.follow.clear();
    GIANT_CHECK(c.follow.stats().straining == 0 && c.follow.stats().bonds_gave == 0);
}

GIANT_TEST("collapse: a giant leaning on a building's top pushes it over, a light one leaning wears only what they touch") {
    // Slow and heavy: under a wall's strength a touch, but pushing with thousands of kilonewtons.
    for (const float mass : {600.0f, 400000.0f}) {
        world::Kit k = tower_kit(6);
        k.strength = 1.0e9f; // (no blow breaks a piece: only the joints can go)
        Site s(std::move(k));
        BodyDesc d;
        d.motion = Motion::kinematic;
        d.position = {6.0, 16.0, 0.0};
        d.parts.push_back({SphereShape{1.5f}, {}, {}, {}});
        const BodyId limb = s.physics.add(d);
        s.physics.set_striker(limb, mass);
        DVec3 at = d.position;
        for (int i = 0; i < 240; ++i) {
            at.x -= 0.5 / 60.0;
            s.physics.move_kinematic(limb, at, Quat{});
            run(s.physics, s.follow, s.scene, 1);
        }
        std::printf("  %.0f kg leaning: %zu of 72 down, %u joints gave\n", static_cast<double>(mass), s.down(), s.follow.stats().bonds_gave);
        if (mass < 1000.0f) {
            GIANT_CHECK(s.down() == 0 && s.follow.stats().bonds_gave == 0);
        } else {
            GIANT_CHECK(s.down() >= 20);
        }
        // Let go, it is weighed no more.
        s.physics.remove(limb);
        run(s.physics, s.follow, s.scene, 120);
        s.settle();
        GIANT_CHECK(s.follow.stats().straining == 0);
    }
}

GIANT_TEST("chunks: what still holds together falls as one body, and comes apart where it lands") {
    Site s(tower_kit(8));
    s.out({0, 1, 2, 3, 6, 7});
    u32 most = 0;
    usize seen_joined = 0;
    double drift = 0.0;
    for (int i = 0; i < 900; ++i) {
        run(s.physics, s.follow, s.scene, 1);
        const ScenePhysicsStats now = s.follow.stats();
        most = std::max(most, now.chunks);
        seen_joined = std::max(seen_joined, static_cast<usize>(now.chunks > 0 ? now.loose_pieces : 0));
        for (const PiecePose& p : s.follow.piece_poses().at(s.id)) {
            GIANT_CHECK(std::isfinite(p.at.position.y) && p.at.position.y > -3.0 && p.at.position.y < 40.0);
            drift = std::max(drift, std::fabs(p.at.position.x));
        }
        // Every piece poses once, and in order.
        const auto& poses = s.follow.piece_poses().at(s.id);
        for (usize k = 1; k < poses.size(); ++k) GIANT_CHECK(poses[k - 1].piece < poses[k].piece);
    }
    const ScenePhysicsStats end = s.follow.stats();
    double top = 0.0;
    for (const PiecePose& p : s.follow.piece_poses().at(s.id)) top = std::max(top, p.at.position.y);
    std::printf("  %u chunks at most, %zu pieces falling with them; at the end %zu down, %u chunks, %u loose, %u rubble, top %.1f m, out to %.1f m\n",
                most, seen_joined, s.down(), end.chunks, end.loose_pieces, end.rubble, top, drift);
    GIANT_CHECK(most >= 1 && s.down() >= 90 && top < 12.0 && drift < 40.0);
    // Mended whole: every body of it gone.
    s.scene.modify(s.id)->transform.position.z += 1.0;
    run(s.physics, s.follow, s.scene, 5);
    GIANT_CHECK(s.down() == 0 && s.follow.stats().loose_pieces == 0 && s.follow.stats().chunks == 0 && s.follow.stats().rubble == 0);
    GIANT_CHECK(s.physics.stats().bodies == 2); // (the ground and the tower)
}

GIANT_TEST("chunks: the same collapse comes down the same, to the last piece, whatever the threads are at") {
    const auto played = [] {
        Site s(tower_kit(8));
        s.out({0, 1, 2, 3, 6, 7});
        std::vector<std::vector<PiecePose>> seen;
        for (int i = 0; i < 600; ++i) {
            run(s.physics, s.follow, s.scene, 1);
            if (i % 20 == 0) seen.push_back(s.follow.piece_poses().at(s.id));
        }
        return seen;
    };
    const std::vector<std::vector<PiecePose>> first = played();
    for (int again = 0; again < 3; ++again) {
        const std::vector<std::vector<PiecePose>> second = played();
        GIANT_CHECK(second.size() == first.size());
        usize apart = 0;
        for (usize i = 0; i < first.size() && apart == 0; ++i) {
            bool same = first[i].size() == second[i].size();
            for (usize k = 0; same && k < first[i].size(); ++k) {
                const PiecePose& a = first[i][k];
                const PiecePose& b = second[i][k];
                same = a.piece == b.piece && a.at.position == b.at.position && a.at.rotation == b.at.rotation;
            }
            if (!same) apart = i * 20 + 1;
        }
        if (apart != 0) std::printf("  run %d: apart by step %zu\n", again, apart);
        GIANT_CHECK(apart == 0);
    }
}

GIANT_TEST("chunks: a tower with its whole ground floor blown out crumbles to a heap, it does not stand on a storey lower") {
    for (const int storeys : {3, 8, 16}) {
        Site s(tower_kit(storeys));
        std::vector<ScenePhysics::Strike> out;
        const world::Kit kit = tower_kit(storeys);
        for (u32 i = 0; i < 12; ++i) {
            const DVec3 at = kit.pieces[i].transform.position;
            if (at.y < 1.6) out.push_back({s.id, i, 1.0e6f, normalize_or_zero(Vec3{static_cast<float>(at.x), 0.0f, static_cast<float>(at.z)}), 15.0f});
        }
        GIANT_CHECK(out.size() == 8);
        s.follow.strike(out);
        for (int i = 0; i < 1200; ++i) run(s.physics, s.follow, s.scene, 1);
        double top = 0.0;
        for (const PiecePose& p : s.follow.piece_poses().at(s.id)) top = std::max(top, p.at.position.y);
        std::printf("  %d storeys (%.1f m): the highest piece lies at %.1f m, %u chunks left\n", storeys, 3.2 * storeys, top, s.follow.stats().chunks);
        GIANT_CHECK(s.down() == kit.pieces.size() && top < 6.5);
    }
}

GIANT_TEST("chunks: a tower does not stand on what was struck loose under it, pinned where it was") {
    // (Barely nudged: the panels stay under it, tonnes on them. Seven of the eight, or all; as
    // concrete, and as a kit whose joints hold far more, which falls in larger blocks.)
    for (const float strength : {0.0f, 1.0e4f}) {
        for (const bool all : {false, true}) {
            world::Kit k = tower_kit(8);
            k.strength = strength;
            Site s(std::move(k));
            s.out(all ? std::vector<u32>{0, 1, 2, 3, 6, 7, 8, 9} : std::vector<u32>{0, 1, 2, 3, 6, 7, 8});
            for (int i = 0; i < 1200; ++i) run(s.physics, s.follow, s.scene, 1);
            double top = 0.0;
            for (const PiecePose& p : s.follow.piece_poses().at(s.id)) top = std::max(top, p.at.position.y);
            std::printf("  strength %.0f, %s: the highest piece lies at %.1f of 25.6 m\n", static_cast<double>(strength), all ? "all out" : "one left", top);
            GIANT_CHECK(s.down() >= 95 && top < 12.8);
        }
    }
}

GIANT_TEST("chunks: a tower undercut panel by panel with a sledgehammer comes down off the broken panels") {
    // (Each storey a floor, and walls of two rows of panels: only the lower row is knocked out.)
    world::Kit k;
    k.name = "tower";
    k.breakable = true;
    for (int s = 0; s < 8; ++s) {
        const double y = 3.2 * s;
        k.pieces.push_back(cube({0.0, y + 0.1, 0.0}, {8.0f, 0.2f, 8.0f}));
        for (const double u : {-2.0, 2.0}) {
            for (const double up : {0.95, 2.45}) {
                k.pieces.push_back(cube({u, y + up, 3.9}, {4.0f, 1.5f, 0.2f}));
                k.pieces.push_back(cube({u, y + up, -3.9}, {4.0f, 1.5f, 0.2f}));
                k.pieces.push_back(cube({3.9, y + up, u}, {0.2f, 1.5f, 4.0f}));
                k.pieces.push_back(cube({-3.9, y + up, u}, {0.2f, 1.5f, 4.0f}));
            }
        }
    }
    k.pieces.push_back(cube({0.0, 25.8, 0.0}, {8.4f, 0.4f, 8.4f}));
    for (world::KitPiece& p : k.pieces) p.material.surface = world::Surface::concrete;
    Site s(std::move(k));
    for (const Vec3 at : {Vec3{-2.0f, 0.95f, 3.9f}, Vec3{2.0f, 0.95f, 3.9f}, Vec3{-2.0f, 0.95f, -3.9f}, Vec3{2.0f, 0.95f, -3.9f},
                          Vec3{3.9f, 0.95f, -2.0f}, Vec3{3.9f, 0.95f, 2.0f}}) {
        for (int blow = 0; blow < 4; ++blow) {
            s.follow.impact({at.x, at.y, at.z}, 0.5f, 1800.0f);
            for (int i = 0; i < 42; ++i) run(s.physics, s.follow, s.scene, 1);
        }
    }
    for (int i = 0; i < 600; ++i) run(s.physics, s.follow, s.scene, 1);
    double top = 0.0;
    for (const PiecePose& p : s.follow.piece_poses().at(s.id)) top = std::max(top, p.at.position.y);
    std::printf("  %zu down, the highest piece lies at %.1f of 25.8 m\n", s.down(), top);
    GIANT_CHECK(s.down() > 120 && top < 12.8);
}

GIANT_TEST("chunks: a block settling whole on a low foot knocked from under it stays whole") {
    world::Kit k;
    k.name = "deck";
    k.breakable = true;
    for (int y = 0; y < 3; ++y) {
        for (int x = 0; x < 4; ++x) {
            for (int z = 0; z < 3; ++z) k.pieces.push_back(cube({x - 1.5, 0.7 + y, z - 1.0}, {1.0f, 1.0f, 1.0f}));
        }
    }
    k.pieces.push_back(cube({0.0, 0.1, 0.0}, {3.0f, 0.2f, 2.0f}));
    for (world::KitPiece& p : k.pieces) p.material.surface = world::Surface::stone;
    Site s(std::move(k));
    s.out({36});
    for (int i = 0; i < 600; ++i) run(s.physics, s.follow, s.scene, 1);
    GIANT_CHECK(s.down() == 37 && s.follow.stats().chunks == 1);
}

GIANT_TEST("chunks: a heap of hundreds of pieces comes to rest and sleeps, and wakes for what is thrown at it") {
    world::Kit k = tower_kit(8);
    Site s(k);
    std::vector<ScenePhysics::Strike> out;
    for (u32 i = 0; i < 12; ++i) {
        const DVec3 at = k.pieces[i].transform.position;
        if (at.y < 1.6) out.push_back({s.id, i, 1.0e6f, normalize_or_zero(Vec3{static_cast<float>(at.x), 0.0f, static_cast<float>(at.z)}), 8.0f});
    }
    s.follow.strike(out);
    int steps = 0;
    for (; steps < 1200 && (steps < 60 || s.physics.stats().active > 0); ++steps) run(s.physics, s.follow, s.scene, 1);
    std::printf("  asleep after %.1f s\n", steps / 60.0);
    GIANT_CHECK(s.physics.stats().active == 0 && s.follow.stats().chunks == 0);
    // Nothing hangs in the air: woken, the heap stays as it lay, but for what a jostle shifts.
    double before = 0.0, after = 0.0;
    for (const PiecePose& p : s.follow.piece_poses().at(s.id)) before += p.at.position.y;
    BodyDesc ball;
    ball.motion = Motion::dynamic;
    ball.mass = 2000.0f;
    ball.position = {0.0, 12.0, 0.0};
    ball.parts.push_back({SphereShape{0.6f}, {}, {}, {}});
    s.physics.add(ball);
    u32 woken = 0;
    for (int i = 0; i < 300; ++i) {
        run(s.physics, s.follow, s.scene, 1);
        woken = std::max(woken, s.physics.stats().active);
    }
    for (const PiecePose& p : s.follow.piece_poses().at(s.id)) after += p.at.position.y;
    std::printf("  a ball on it wakes %u; the pieces' mean height %.3f, then %.3f m\n", woken, before / 96.0, after / 96.0);
    GIANT_CHECK(woken > 5 && std::abs(after - before) / 96.0 < 0.1);
}

GIANT_TEST("chunks: a chunk lying about is broken up by a blast, and by what falls on it when there is no room for more bodies") {
    // A wall of twelve blocks on two posts; the posts out, it drops half a metre and lies in one piece.
    world::Kit k;
    k.name = "slab";
    k.breakable = true;
    k.strength = 1.0e5f;
    for (int x = 0; x < 12; ++x) k.pieces.push_back(cube({x - 5.5, 1.0, 0.0}, {1.0f, 0.4f, 2.0f}));
    k.pieces.push_back(cube({0.0, 0.4, 0.0}, {1.0f, 0.8f, 1.0f}));
    for (const u32 room : {4096u, 4u}) {
        ScenePhysicsSettings settings;
        settings.max_loose = room;
        Site s(k, settings);
        s.out({12});
        for (int i = 0; i < 400; ++i) run(s.physics, s.follow, s.scene, 1);
        const ScenePhysicsStats lying = s.follow.stats();
        GIANT_CHECK(lying.chunks == 1 && s.down() == 13);
        s.follow.impact({0.0, 0.5, 0.0}, 4.0f, 4.0e6f);
        for (int i = 0; i < 200; ++i) run(s.physics, s.follow, s.scene, 1);
        const ScenePhysicsStats struck = s.follow.stats();
        std::printf("  room for %u: %u chunks, %u loose, %u rubble\n", room, struck.chunks, struck.loose_pieces, struck.rubble);
        GIANT_CHECK(struck.loose_pieces + struck.rubble == 13); // (each piece one or the other, never both)
        if (room > 100) GIANT_CHECK(s.physics.stats().bodies > 4);
        s.follow.reset_poses();
        GIANT_CHECK(s.follow.stats().loose_pieces == 0 && s.follow.stats().rubble == 0 && s.follow.stats().chunks == 0);
    }
}

GIANT_TEST("collapse: one brick out of a wall takes no more than itself") {
    world::Kit k;
    k.name = "wall";
    k.breakable = true;
    for (int y = 0; y < 12; ++y) {
        for (int x = 0; x < 16; ++x) k.pieces.push_back(cube({0.5 * x + 0.25 * (y % 2), 0.125 + 0.25 * y, 0.0}, {0.5f, 0.25f, 0.25f}));
    }
    for (world::KitPiece& p : k.pieces) p.material.surface = world::Surface::brick;
    for (u32 brick = 0; brick < k.pieces.size(); brick += 13) {
        Site s(k);
        s.out({brick});
        s.settle();
        GIANT_CHECK(s.down() <= 2); // (at an end of a course one may lean on nothing else)
    }
}

GIANT_TEST("collapse: joints that gave with nothing down are mended by a stop; an answer never outlives what was weighed") {
    const auto lean = [](Site& s, float mass) {
        BodyDesc d;
        d.motion = Motion::kinematic;
        d.position = {6.0, 16.0, 0.0};
        d.parts.push_back({SphereShape{1.5f}, {}, {}, {}});
        const BodyId limb = s.physics.add(d);
        s.physics.set_striker(limb, mass);
        return limb;
    };
    const auto press = [](Site& s, BodyId limb, DVec3& at) {
        at.x -= 0.5 / 60.0;
        s.physics.move_kinematic(limb, at, Quat{});
        run(s.physics, s.follow, s.scene, 1);
    };
    world::Kit k = tower_kit(6);
    k.strength = 1.0e9f;
    int cracked = 0;
    for (const float mass : {40000.0f, 80000.0f, 120000.0f, 200000.0f}) {
        Site s(k);
        const BodyId limb = lean(s, mass);
        DVec3 at{6.0, 16.0, 0.0};
        for (int i = 0; i < 400 && s.follow.stats().bonds_gave == 0; ++i) press(s, limb, at);
        if (s.follow.stats().bonds_gave > 0 && s.down() == 0) ++cracked;
        s.physics.remove(limb);
        s.follow.reset_poses();
        GIANT_CHECK(s.down() == 0 && s.follow.stats().bonds_gave == 0 && s.follow.stats().straining == 0);
        run(s.physics, s.follow, s.scene, 200);
        GIANT_CHECK(s.down() == 0 && s.follow.stats().broken_kits == 0);
    }
    GIANT_CHECK(cracked > 0); // (else nothing was tried)
    // While it is weighed: moved, made of other pieces, taken away.
    for (int how = 0; how < 3; ++how) {
        for (int wait = 0; wait < 4; ++wait) {
            Site s(k);
            const BodyId limb = lean(s, 400000.0f);
            DVec3 at{6.0, 16.0, 0.0};
            for (int i = 0; i < 400 && s.follow.stats().straining == 0; ++i) press(s, limb, at);
            GIANT_CHECK(s.follow.stats().straining == 1 && s.follow.stats().bonds_gave == 0);
            for (int i = 0; i < wait; ++i) press(s, limb, at);
            s.physics.remove(limb);
            if (how == 0) s.scene.modify(s.id)->transform.position.x += 60.0;
            if (how == 1) {
                world::Kit other = tower_kit(1);
                other.pieces.resize(4);
                s.scene.kits[0] = other;
                s.scene.modify(s.id);
            }
            if (how == 2) s.scene.remove(s.id);
            run(s.physics, s.follow, s.scene, 120);
            GIANT_CHECK(s.down() == 0 && s.follow.stats().straining == 0);
        }
    }
}

GIANT_TEST("collapse: two limbs on one piece bear on it together") {
    const auto gave = [](std::vector<float> masses) {
        world::Kit k = tower_kit(6);
        k.strength = 1.0e9f;
        Site s(std::move(k));
        std::vector<BodyId> limbs;
        std::vector<DVec3> at;
        for (usize i = 0; i < masses.size(); ++i) {
            BodyDesc d;
            d.motion = Motion::kinematic;
            d.position = {4.6, 17.5, 1.4 + 1.2 * static_cast<double>(i)};
            d.parts.push_back({SphereShape{0.5f}, {}, {}, {}});
            limbs.push_back(s.physics.add(d));
            s.physics.set_striker(limbs.back(), masses[i]);
            at.push_back(d.position);
        }
        for (int i = 0; i < 90; ++i) {
            for (usize l = 0; l < limbs.size(); ++l) {
                at[l].x -= 0.5 / 60.0;
                s.physics.move_kinematic(limbs[l], at[l], Quat{});
            }
            run(s.physics, s.follow, s.scene, 1);
        }
        return s.follow.stats().bonds_gave;
    };
    // The heaviest one that alone breaks nothing: two of them do.
    float holds = 0.0f;
    for (const float mass : {20000.0f, 30000.0f, 45000.0f, 65000.0f, 90000.0f, 130000.0f}) {
        if (gave({mass}) == 0) holds = mass;
        else break;
    }
    std::printf("  one of %.0f kg breaks nothing, two give %u joints\n", static_cast<double>(holds), gave({holds, holds}));
    GIANT_CHECK(holds > 0.0f && gave({holds, holds}) > 0);
}

GIANT_TEST("chunks: loose pieces on something that sinks slowly go down with it, asleep or not") {
    world::Kit k;
    k.name = "blocks";
    k.breakable = true;
    k.hold = 0.0f;
    for (const double x : {-1.5, 0.0, 1.5}) {
        for (const double z : {-1.5, 0.0, 1.5}) k.pieces.push_back(cube({x, 0.5, z}, {1.0f, 1.0f, 1.0f}));
    }
    Site s(std::move(k));
    BodyDesc d; // a lift, up under them once they are loose
    d.motion = Motion::kinematic;
    d.position = {0.0, 20.0, 0.0};
    d.parts.push_back({BoxShape{{4.0f, 0.25f, 4.0f}}, {}, {}, {}});
    const BodyId lift = s.physics.add(d);
    s.out({0, 1, 2, 3, 4, 5, 6, 7, 8});
    for (const PiecePose& p : s.follow.piece_poses().at(s.id)) {
        GIANT_CHECK(p.piece < 9);
    }
    // Lifted onto it: scooped from the ground up, then let sink.
    s.physics.set_transform(lift, {0.0, -0.3, 0.0}, Quat{});
    DVec3 at{0.0, -0.3, 0.0};
    const auto go = [&](double speed, int steps) {
        for (int i = 0; i < steps; ++i) {
            at.y += speed / 60.0;
            s.physics.move_kinematic(lift, at, Quat{});
            run(s.physics, s.follow, s.scene, 1);
        }
    };
    const auto mean = [&] {
        double sum = 0.0;
        for (const PiecePose& p : s.follow.piece_poses().at(s.id)) sum += p.at.position.y - at.y;
        return sum / 9.0;
    };
    go(1.0, 180);
    go(0.0, 120);
    const double lay = mean();
    for (const double speed : {-0.02, -0.01, 0.01}) go(speed, 600);
    std::printf("  they lay %.3f m over the lift's middle, then %.3f m\n", lay, mean());
    GIANT_CHECK(at.y > 2.0 && lay > 0.2 && std::abs(mean() - lay) < 0.05);
}

GIANT_TEST("chunks: a long piece slowly tipping over is not taken for one at rest") {
    world::Kit k;
    k.name = "plank";
    k.breakable = true;
    k.hold = 0.0f;
    k.pieces.push_back(cube({0.0, 2.0, 0.0}, {0.3f, 4.0f, 2.0f}));
    k.pieces.push_back(cube({0.16, 4.1, 0.0}, {12.0f, 0.2f, 1.0f}));
    Site s(std::move(k));
    std::vector<ScenePhysics::Strike> nudge{{s.id, 1, 1.0e6f, {0.0f, 1.0f, 0.0f}, 0.0f}};
    s.follow.strike(nudge);
    for (int i = 0; i < 1200; ++i) run(s.physics, s.follow, s.scene, 1);
    const PiecePose* p = loose(s.follow, s.id, 1);
    GIANT_CHECK(p != nullptr);
    if (p == nullptr) return;
    const Vec3 along = rotate(p->at.rotation, Vec3{1.0f, 0.0f, 0.0f});
    std::printf("  it leans %.1f degrees\n", std::asin(std::min(1.0, std::abs(static_cast<double>(along.y)))) * 57.2958);
    GIANT_CHECK(std::abs(along.y) > 0.3f);
}

GIANT_TEST("chunks: a piece struck loose just as the heap beside it goes to sleep falls, at any frame rate") {
    // (Frames with no physics step between: at 240 a second three of four.)
    world::Kit k = tower_kit(2);
    k.pieces.push_back(cube({30.0, 6.0, 0.0}, {1.0f, 12.0f, 1.0f}));
    k.pieces.push_back(cube({30.0, 12.5, 0.0}, {1.0f, 1.0f, 1.0f}));
    const u32 high = static_cast<u32>(k.pieces.size()) - 1;
    const auto start = [&](Site& s) {
        std::vector<ScenePhysics::Strike> out;
        for (const u32 i : {0u, 1u, 2u, 3u, 6u, 7u, 8u, 9u}) {
            const DVec3 at = k.pieces[i].transform.position;
            out.push_back({s.id, i, 1.0e6f, normalize_or_zero(Vec3{static_cast<float>(at.x), 0.0f, static_cast<float>(at.z)}), 8.0f});
        }
        s.follow.strike(out);
    };
    const auto frame = [](Site& s) {
        const world::SceneChanges c = s.scene.take_changes();
        s.follow.sync(s.scene, c.ids, c.all);
        s.physics.step(1.0 / 240.0);
        s.follow.update_poses();
    };
    int asleep = 0;
    {
        Site s(k);
        start(s);
        for (; asleep < 6000 && (asleep < 240 || s.physics.stats().active > 0); ++asleep) frame(s);
    }
    GIANT_CHECK(asleep < 6000);
    for (int early = -2; early <= 6; ++early) {
        Site s(k);
        start(s);
        for (int i = 0; i < asleep - early; ++i) frame(s);
        std::vector<ScenePhysics::Strike> blow{{s.id, high, 1.0e6f, {1.0f, 0.0f, 0.0f}, 6.0f}};
        s.follow.strike(blow);
        for (int i = 0; i < 960; ++i) frame(s);
        const PiecePose* p = loose(s.follow, s.id, high);
        GIANT_CHECK(p != nullptr && p->at.position.y < 2.0);
    }
}

GIANT_TEST("breakage: a blow strikes the pieces it reaches, not all whose bounds it is in") {
    // A wall of two halves parted from corner to corner: each one's bounds are the whole wall's.
    world::Kit k;
    k.name = "slanted";
    k.breakable = true;
    for (const bool upper : {false, true}) {
        world::KitPiece p;
        p.shape = world::Shape::mesh;
        p.mesh = upper ? "wall.glb|L1_upper" : "wall.glb|L1_lower";
        p.material.surface = world::Surface::brick;
        for (const float z : {-0.1f, 0.1f}) {
            p.hull.push_back({-1.0f, 0.0f, z});
            p.hull.push_back({1.0f, 2.0f, z});
            p.hull.push_back(upper ? Vec3{-1.0f, 2.0f, z} : Vec3{1.0f, 0.0f, z});
        }
        k.pieces.push_back(p);
    }
    for (const float size : {1.0f, 2.0f}) { // (and as large as its placement makes it)
        for (const int how : {0, 1, 2}) {
            world::Kit kit = k;
            if (how == 1) { // (the upper one solid as two hulls: a splinter at the other corner, then the rest of it)
                std::vector<Vec3> both;
                for (const Vec3& v : kit.pieces[1].hull) both.push_back(Vec3{0.9f, 1.9f, 0.0f} + v * 0.1f);
                both.insert(both.end(), kit.pieces[1].hull.begin(), kit.pieces[1].hull.end());
                kit.pieces[1].hull = std::move(both);
                kit.pieces[1].hull_parts = {6, 6};
            }
            if (how == 2) { // (made lying, half as wide, and mirrored: stood up and stretched by its own transform)
                for (world::KitPiece& p : kit.pieces) {
                    for (Vec3& v : p.hull) v = {v.y, 0.5f * v.x, v.z};
                    p.transform.rotation = quat_from_axis_angle({0.0f, 0.0f, 1.0f}, 1.57079633f);
                    p.transform.scale = {1.0f, -2.0f, 1.0f};
                }
            }
            JobSystem jobs;
            Scene scene;
            PhysicsWorld physics(jobs);
            ScenePhysics follow(physics);
            scene.kits.push_back(kit);
            const EntityId t = place(scene, "slanted", {5.0, 0.0, 0.0});
            scene.modify(t)->transform.scale = {size, size, size};
            run(physics, follow, scene, 1);
            // Near the upper half's far corner, in both halves' bounds.
            GIANT_CHECK(follow.impact({5.0 - 0.8 * size, 1.8 * size, 0.1 * size}, 0.6f * size, 3000.0f) == 1);
            GIANT_CHECK(loose(follow, t, 1) != nullptr && loose(follow, t, 0) == nullptr);
        }
    }
    { // A wall that is a turned cube: its bounds are 3 m square, it is not.
        world::Kit turned;
        turned.name = "turned";
        turned.breakable = true;
        turned.pieces.push_back(cube({0.0, 1.0, 0.0}, {4.0f, 2.0f, 0.2f}));
        turned.pieces[0].transform.rotation = quat_from_axis_angle({0.0f, 1.0f, 0.0f}, 0.78539816f);
        JobSystem jobs;
        Scene scene;
        PhysicsWorld physics(jobs);
        ScenePhysics follow(physics);
        scene.kits.push_back(turned);
        place(scene, "turned", {0.0, 0.0, 0.0});
        run(physics, follow, scene, 1);
        GIANT_CHECK(follow.impact({1.0, 1.0, 1.0}, 0.8f, 3000.0f) == 0);
        GIANT_CHECK(follow.impact({1.0, 1.0, -1.0}, 0.8f, 3000.0f) == 1);
    }
    // Where they meet it strikes both.
    Scene scene;
    JobSystem jobs;
    PhysicsWorld physics(jobs);
    ScenePhysics follow(physics);
    scene.kits.push_back(k);
    place(scene, "slanted", {5.0, 0.0, 0.0});
    run(physics, follow, scene, 1);
    GIANT_CHECK(follow.impact({5.0, 1.0, 0.1}, 0.3f, 3000.0f) == 2);
}

GIANT_TEST("breakage stress: a blast over sixteen thousand pieces of eight hulls each is measured in a moment") {
    world::Kit k;
    k.name = "block";
    k.breakable = true;
    k.hold = 0.0f;
    const std::vector<Vec3> corners = block_hull();
    for (int i = 0; i < 4000; ++i) {
        world::KitPiece p;
        p.shape = world::Shape::mesh;
        p.mesh = "block.glb|L1_" + std::to_string(i);
        p.material.surface = world::Surface::concrete;
        for (int h = 0; h < 8; ++h) {
            for (const Vec3& v : corners) p.hull.push_back(Vec3{v.x, v.y, (v.z + static_cast<float>(h) - 3.5f) / 8.0f});
            p.hull_parts.push_back(8);
        }
        p.transform.position = {static_cast<double>(i % 20), 0.5 + i / 400, static_cast<double>(i / 20 % 20)};
        k.pieces.push_back(p);
    }
    JobSystem jobs(2);
    Scene scene;
    PhysicsWorld physics(jobs);
    ScenePhysics follow(physics);
    scene.kits.push_back(k);
    std::vector<EntityId> all;
    for (const double x : {0.0, 24.0, 48.0, 72.0}) all.push_back(place(scene, "block", {x, 0.0, 0.0}));
    const world::SceneChanges c = scene.take_changes();
    follow.sync(scene, c.ids, c.all);
    follow.flush(scene);
    for (const EntityId id : all) GIANT_CHECK(follow.body_of(id) != k_no_body);
    // Weak at every piece it reaches, and strong enough for a few: what it costs is the measuring.
    for (const float impulse : {1490.0f, 1501.0f, 1700.0f}) {
        const auto began = std::chrono::steady_clock::now();
        const usize loosened = follow.impact({46.0, 5.0, 10.0}, 60.0f, impulse);
        const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - began).count();
        std::printf("    a blow of %.0f over 16,000 pieces: %zu loosened in %.2f ms\n", static_cast<double>(impulse), loosened, ms);
        GIANT_CHECK(impulse > 1600.0f ? loosened > 0 : loosened == 0);
    }
}

GIANT_TEST("breakage: glass shatters round where it is struck, farther for a harder blow; brick takes the one struck") {
    // A pane of 12 x 12 shards of 25 cm, held on all its edges.
    const auto broke = [](world::Surface surface, float speed) {
        world::Kit k;
        k.name = "pane";
        k.breakable = true;
        k.hold = 0.0f;
        k.strength = 100.0f;
        for (int y = 0; y < 12; ++y) {
            for (int x = 0; x < 12; ++x) {
                k.pieces.push_back(cube({0.25 * x - 1.375, 0.25 * y + 0.125, 0.0}, {0.25f, 0.25f, 0.05f}));
                k.pieces.back().material.surface = surface;
                k.pieces.back().anchor = true;
            }
        }
        Site s(std::move(k));
        std::vector<ScenePhysics::Strike> blow{{s.id, 6 * 12 + 6, 1.0e4f, {0.0f, 0.0f, 1.0f}, speed}};
        s.follow.strike(blow);
        return s.down();
    };
    const usize shot = broke(world::Surface::glass, 0.0f), kicked = broke(world::Surface::glass, 12.0f);
    std::printf("  of 144: a shot takes %zu, a kick %zu\n", shot, kicked);
    GIANT_CHECK(shot > 4 && shot < 40 && kicked > 2 * shot && kicked < 144);
    GIANT_CHECK(broke(world::Surface::brick, 12.0f) == 1);
}

GIANT_TEST("breakage: a broken pane keeps glass only where its edge or its face is held; standing free or in the air, none") {
    // A pane of 8 x 8 shards of 25 cm, 1 cm thick, its foot at `foot`; `frame`: fixed boxes about it.
    struct Held {
        usize down = 0, low = 0, high = 0; // loose in all, of the lowest row, of the top row
        u32 slabs = 0;                     // bodies of several shards still in one piece
    };
    const auto broke = [](double foot, const std::vector<std::pair<DVec3, Vec3>>& frame, u32 struck, world::Surface of = world::Surface::glass, float thick = 0.01f,
                         bool weighed = false, float yaw = 0.0f, int anchor = -1) {
        world::Kit k;
        k.name = "pane";
        k.breakable = true;
        k.hold = weighed ? 1.0f : 0.0f;
        k.strength = 100.0f;
        for (int y = 0; y < 8; ++y) {
            for (int x = 0; x < 8; ++x) {
                k.pieces.push_back(cube({0.25 * x - 0.875, 0.25 * y + 0.125, 0.0}, {0.25f, 0.25f, thick}));
                k.pieces.back().material.surface = of;
            }
        }
        if (anchor >= 0) k.pieces[static_cast<usize>(anchor)].anchor = true;
        const Quat turn = quat_from_axis_angle({0.0f, 1.0f, 0.0f}, yaw);
        JobSystem jobs{2};
        PhysicsWorld physics{jobs};
        ScenePhysicsSettings how;
        how.stress = weighed;
        ScenePhysics follow(physics, how);
        Scene scene;
        ground(scene);
        for (const auto& [at, size] : frame) {
            Entity e;
            e.shape = world::Shape::cube;
            const Vec3 turned = rotate(turn, Vec3{static_cast<float>(at.x), 0.0f, static_cast<float>(at.z)});
            e.transform.position = {static_cast<double>(turned.x), at.y, static_cast<double>(turned.z)};
            e.transform.rotation = turn;
            e.transform.scale = size;
            scene.add(e);
        }
        scene.kits.push_back(k);
        Entity pane;
        pane.shape = world::Shape::kit;
        pane.kit = "pane";
        pane.transform.position = {0.0, foot, 0.0};
        pane.transform.rotation = turn;
        const EntityId id = scene.add(pane);
        run(physics, follow, scene, 5);
        std::vector<ScenePhysics::Strike> blow{{id, struck, 1.0e4f, rotate(turn, Vec3{0.0f, 0.0f, 1.0f}), 0.0f}};
        follow.strike(blow);
        run(physics, follow, scene, weighed ? 180 : 2);
        Held h;
        h.slabs = follow.stats().chunks;
        const auto it = follow.piece_poses().find(id);
        if (it == follow.piece_poses().end()) return h;
        for (const PiecePose& p : it->second) {
            ++h.down;
            h.low += p.piece < 8 ? 1u : 0u;
            h.high += p.piece >= 56 ? 1u : 0u;
        }
        return h;
    };
    const u32 middle = 4 * 8 + 4, top = 7 * 8 + 4;
    // Standing on the floor with nothing else: struck at the top, all goes but the jagged row at the floor.
    const Held on_floor = broke(0.0, {}, top);
    GIANT_CHECK(on_floor.down == 56 && on_floor.low == 0 && on_floor.high == 8);
    // What it lets go falls shard by shard: no slab of glass comes down in one piece.
    GIANT_CHECK(on_floor.slabs == 0);
    // In the air, held by nothing (a pane left where its wall was taken away): all of it.
    GIANT_CHECK(broke(5.0, {}, middle).down == 64);
    // Hung from a beam above only: the row at the beam stays.
    const Held hung = broke(3.0, {{{0.0, 5.1, 0.0}, {2.4f, 0.2f, 0.2f}}}, middle);
    GIANT_CHECK(hung.down == 56 && hung.high == 0 && hung.low == 8 && hung.slabs == 0);
    // In an opening, held all round: the hole of the blow and no more; what is left bridges it.
    const std::vector<std::pair<DVec3, Vec3>> opening{{{0.0, 2.9, 0.0}, {2.4f, 0.2f, 0.2f}}, {{0.0, 5.1, 0.0}, {2.4f, 0.2f, 0.2f}},
                                                      {{-1.1, 4.0, 0.0}, {0.2f, 2.0f, 0.2f}}, {{1.1, 4.0, 0.0}, {0.2f, 2.0f, 0.2f}}};
    const Held framed = broke(3.0, opening, middle);
    GIANT_CHECK(framed.down >= 1 && framed.down < 30 && framed.low == 0 && framed.high == 0);
    // Between two posts (two sides): the same; what hangs between them stays.
    const Held between = broke(3.0, {opening[2], opening[3]}, middle);
    GIANT_CHECK(between.down == framed.down);
    // A mirror on a wall, its back against it: each shard sticks; only what the blow took falls.
    const Held backed = broke(3.0, {{{0.0, 4.0, -0.11}, {3.0f, 3.0f, 0.2f}}}, middle);
    GIANT_CHECK(backed.down == framed.down);
    // A kerb against the face of one shard holds no pane: in the air beside it, all of it comes down.
    GIANT_CHECK(broke(5.0, {{{-0.875, 5.125, -0.06}, {0.1f, 0.1f, 0.1f}}}, middle).down == 64);
    // A piece made to hold (anchor) holds what hangs on it, as ever.
    const Held anchored = broke(5.0, {}, middle, world::Surface::glass, 0.01f, false, 0.0f, 7 * 8 + 1);
    GIANT_CHECK(anchored.down == framed.down);
    // Turned a quarter round with its beam: the same as not turned.
    const Held hung_turned = broke(3.0, {{{0.0, 5.1, 0.0}, {2.4f, 0.2f, 0.2f}}}, middle, world::Surface::glass, 0.01f, false, 1.5707964f);
    GIANT_CHECK(hung_turned.down == hung.down && hung_turned.low == 8 && hung_turned.high == 0);
    // Weighed too (as games run): in its opening the pane with a hole stays up over three seconds; hung from a
    // beam, the strip at the beam stays and no more goes.
    const Held framed_weighed = broke(3.0, opening, middle, world::Surface::glass, 0.01f, true);
    GIANT_CHECK(framed_weighed.down == framed.down);
    const Held hung_weighed = broke(3.0, {{{0.0, 5.1, 0.0}, {2.4f, 0.2f, 0.2f}}}, middle, world::Surface::glass, 0.01f, true);
    GIANT_CHECK(hung_weighed.down == 56 && hung_weighed.high == 0);
    // Not a pane: a thin wall of brick stands on its lowest row as ever, and so does a block of glass.
    GIANT_CHECK(broke(0.0, {}, top, world::Surface::brick).down == 1);
    const Held block = broke(0.0, {}, top, world::Surface::glass, 0.5f);
    GIANT_CHECK(block.down >= 1 && block.down < 30);
    std::printf("  of 64: on the floor %zu, framed %zu, a block %zu\n", on_floor.down, framed.down, block.down);
}

GIANT_TEST("breakage: a window that is one piece of a wall's kit keeps the glass its frame holds, until that goes") {
    // A wall 3 m wide and 3 m high with a pane of 2 x 2 m in it, 1 m over the floor: 0 the sill, 1 and 2 the jambs,
    // 3 the lintel, 4 the pane, then its 8 x 8 shards.
    constexpr u32 k_pane = 4, k_first = 5;
    const auto wall = [](bool framed) {
        world::Kit k;
        k.name = "wall";
        k.breakable = true;
        k.hold = 0.0f;
        k.strength = 100.0f;
        k.pieces.push_back(cube({0.0, 0.5, 0.0}, {3.0f, 1.0f, 0.2f}));
        // (Without a frame the jambs and the lintel are elsewhere.)
        const double off = framed ? 0.0 : 6.0;
        k.pieces.push_back(cube({-1.25 - off, framed ? 2.0 : 1.0, 0.0}, {0.5f, 2.0f, 0.2f}));
        k.pieces.push_back(cube({1.25 + off, framed ? 2.0 : 1.0, 0.0}, {0.5f, 2.0f, 0.2f}));
        k.pieces.push_back(cube({framed ? 0.0 : 12.0, framed ? 3.25 : 0.25, 0.0}, {3.0f, 0.5f, 0.2f}));
        k.pieces.push_back(cube({0.0, 2.0, 0.0}, {2.0f, 2.0f, 0.01f}));
        for (int y = 0; y < 8; ++y) {
            for (int x = 0; x < 8; ++x) {
                k.pieces.push_back(cube({0.25 * x - 0.875, 1.125 + 0.25 * y, 0.0}, {0.25f, 0.25f, 0.01f}));
                k.pieces.back().parent = k_pane;
                k.pieces.back().level = 1;
            }
        }
        for (u32 i = k_pane; i < k.pieces.size(); ++i) k.pieces[i].material.surface = world::Surface::glass;
        return k;
    };
    for (const float yaw : {0.0f, 0.6f, 1.5707964f}) {
        const Quat turn = quat_from_axis_angle({0.0f, 1.0f, 0.0f}, yaw);
        const auto at = [&turn](double x, double y) {
            const Vec3 v = rotate(turn, Vec3{static_cast<float>(x), static_cast<float>(y), 0.0f});
            return DVec3{v.x, v.y, v.z};
        };
        struct Stand {
            JobSystem jobs{2};
            PhysicsWorld physics{jobs};
            ScenePhysics follow{physics};
            Scene scene;
            EntityId id = 0;
        };
        const auto set = [&](Stand& s, bool framed) {
            ground(s.scene);
            s.scene.kits.push_back(wall(framed));
            Entity e;
            e.shape = world::Shape::kit;
            e.kit = "wall";
            e.transform.rotation = turn;
            s.id = s.scene.add(e);
            run(s.physics, s.follow, s.scene, 5);
        };
        const auto hit = [&](Stand& s, u32 piece, std::optional<DVec3> where, float speed = 0.0f) {
            const ScenePhysics::Strike blow{s.id, piece, 1.0e4f, rotate(turn, Vec3{0.0f, 0.0f, 1.0f}), speed, 0.0f, where};
            return s.follow.strike(std::span<const ScenePhysics::Strike>(&blow, 1)).front();
        };
        // Which shards are where they were cut.
        const auto left = [&](Stand& s) {
            std::vector<u32> in;
            const auto poses = s.follow.piece_poses().find(s.id);
            if (poses == s.follow.piece_poses().end()) return in;
            for (const PiecePose& p : poses->second) {
                if (p.piece < k_first) continue;
                const u32 n = p.piece - k_first;
                if (length(p.at.position - at(0.25 * (n % 8) - 0.875, 1.125 + 0.25 * (n / 8))) < 0.001) in.push_back(n);
            }
            return in;
        };
        const auto row = [](const std::vector<u32>& in, u32 y) { return std::count_if(in.begin(), in.end(), [y](u32 n) { return n / 8 == y; }); };
        const auto column = [](const std::vector<u32>& in, u32 x) { return std::count_if(in.begin(), in.end(), [x](u32 n) { return n % 8 == x; }); };
        Stand s;
        set(s, true);
        // Struck in the middle: a hole there, the ring stays, through ten seconds.
        GIANT_CHECK(hit(s, k_pane, at(0.0, 2.0)) > 0);
        run(s.physics, s.follow, s.scene, 600);
        std::vector<u32> in = left(s);
        const usize ring = in.size();
        GIANT_CHECK(ring >= 40 && ring < 64);
        GIANT_CHECK(row(in, 0) == 8 && row(in, 7) == 8 && column(in, 0) == 8 && column(in, 7) == 8);
        GIANT_CHECK(std::find(in.begin(), in.end(), 3u * 8 + 3) == in.end());
        // Kept so in a save, and stood again from it.
        const std::vector<world::KeptKit> damage = s.follow.damage();
        GIANT_CHECK(damage.size() == 1 && damage[0].pieces.size() >= ring);
        if (damage.size() == 1) {
            world::CellDamage cell;
            cell.kits = damage;
            Stand again;
            set(again, true);
            again.scene.set_damage(world::cell_of(damage[0].position), cell);
            run(again.physics, again.follow, again.scene, 300);
            GIANT_CHECK(left(again) == in);
            // Its jambs gone, the lintel coming down: only the strip at the sill stays (till the lintel lands on it).
            GIANT_CHECK(hit(again, 1, std::nullopt) > 0 && hit(again, 2, std::nullopt) > 0);
            run(again.physics, again.follow, again.scene, 20);
            const std::vector<u32> strip = left(again);
            GIANT_CHECK(!strip.empty() && row(strip, 0) == static_cast<std::ptrdiff_t>(strip.size()));
        }
        // What is left is glass one can hit: a blow on it takes what is round it, not all.
        const auto on = s.physics.raycast(at(-0.875, 1.625) + DVec3{rotate(turn, Vec3{0.0f, 0.0f, -2.0f}).x, 0.0, rotate(turn, Vec3{0.0f, 0.0f, -2.0f}).z}, rotate(turn, Vec3{0.0f, 0.0f, 1.0f}), 4.0);
        GIANT_CHECK(on.has_value());
        if (on) {
            GIANT_CHECK(s.follow.owner_of(on->body, on->part).piece == k_first + 2 * 8);
            GIANT_CHECK(!s.follow.breaks(on->body) && s.follow.breaks(on->body, on->part));
            s.follow.knock(on->body, on->part, 1.0e4f, rotate(turn, Vec3{0.0f, 0.0f, 1.0f}));
        }
        run(s.physics, s.follow, s.scene, 120);
        in = left(s);
        GIANT_CHECK(in.size() < ring && in.size() + 20 > ring && row(in, 7) == 8);
        // Bullets wear it as they wear a whole pane, and each takes no more than is within its reach.
        const u32 aim = 7 * 8 + 3;
        const auto shot = [&](float blow) {
            const ScenePhysics::Strike one{s.id, k_first + aim, blow, rotate(turn, Vec3{0.0f, 0.0f, 1.0f}), 0.0f, 0.0f, at(-0.125, 2.875)};
            return s.follow.strike(std::span<const ScenePhysics::Strike>(&one, 1)).front();
        };
        const float takes = world::piece_strength(s.scene.kits[0], k_first + aim);
        GIANT_CHECK(shot(0.6f * takes) == 0 && left(s) == in);
        const usize out = shot(0.6f * takes);
        GIANT_CHECK(out >= 1 && out <= 6);
        run(s.physics, s.follow, s.scene, 120);
        GIANT_CHECK(left(s).size() + out == in.size());
        // Lintel and jambs and sill gone: none of it hangs in the air.
        GIANT_CHECK(hit(s, 0, std::nullopt) > 0);
        run(s.physics, s.follow, s.scene, 240);
        GIANT_CHECK(left(s).empty());
        // No point to the blow (a blast): all of it goes at once.
        Stand blast;
        set(blast, true);
        GIANT_CHECK(hit(blast, k_pane, std::nullopt) == 64);
        run(blast.physics, blast.follow, blast.scene, 2);
        GIANT_CHECK(left(blast).empty());
        // On a sill alone: the jagged strip there.
        Stand low;
        set(low, false);
        GIANT_CHECK(hit(low, k_pane, at(0.0, 2.6)) == 56);
        run(low.physics, low.follow, low.scene, 300);
        in = left(low);
        GIANT_CHECK(in.size() == 8 && row(in, 0) == 8);
        // A harder blow, a bigger hole.
        Stand hard;
        set(hard, true);
        GIANT_CHECK(hit(hard, k_pane, at(0.0, 2.0), 6.0f) > 64 - ring);
        // A heavy ball thrown at a hole more than a metre about it, the corners stay.
        Stand thrown;
        set(thrown, true);
        BodyDesc ball;
        ball.parts.push_back({SphereShape{0.15f}});
        ball.motion = Motion::dynamic;
        ball.mass = 6.0f;
        ball.position = at(0.0, 2.0) - DVec3{rotate(turn, Vec3{0.0f, 0.0f, 1.5f}).x, 0.0, rotate(turn, Vec3{0.0f, 0.0f, 1.5f}).z};
        const BodyId b = thrown.physics.add(ball);
        thrown.physics.set_velocity(b, rotate(turn, Vec3{0.0f, 1.0f, 12.0f}), {});
        run(thrown.physics, thrown.follow, thrown.scene, 300);
        in = left(thrown);
        GIANT_CHECK(in.size() >= 4 && in.size() < 64 && row(in, 0) >= 2 && row(in, 7) >= 2);
        // A second ball at what is left of it: it goes out, and the ball goes on through.
        const std::vector<u32> before = left(thrown);
        const u32 corner = before.front();
        BodyDesc second = ball;
        const DVec3 mark = at(0.25 * (corner % 8) - 0.875, 1.125 + 0.25 * (corner / 8));
        const Vec3 back = rotate(turn, Vec3{0.0f, 0.0f, 1.5f});
        second.position = mark - DVec3{back.x, -0.05, back.z};
        const BodyId b2 = thrown.physics.add(second);
        thrown.physics.set_velocity(b2, rotate(turn, Vec3{0.0f, 0.0f, 12.0f}), {});
        run(thrown.physics, thrown.follow, thrown.scene, 60);
        in = left(thrown);
        GIANT_CHECK(std::find(in.begin(), in.end(), corner) == in.end());
        const std::optional<BodyState> gone = thrown.physics.state(b2);
        GIANT_CHECK(gone && dot(Vec3{static_cast<float>(gone->position.x), 0.0f, static_cast<float>(gone->position.z)}, rotate(turn, Vec3{0.0f, 0.0f, 1.0f})) > 0.5f);
        // One of a building of such walls, side by side: the same hole, and the window beside it whole.
        Stand row_of;
        set(row_of, true);
        Entity beside;
        beside.shape = world::Shape::kit;
        beside.kit = "wall";
        beside.transform.rotation = turn;
        beside.transform.position = at(3.0, 0.0);
        row_of.scene.add(beside);
        run(row_of.physics, row_of.follow, row_of.scene, 5);
        GIANT_CHECK(hit(row_of, k_pane, at(0.0, 2.0)) == 64 - ring);
        run(row_of.physics, row_of.follow, row_of.scene, 300);
        GIANT_CHECK(left(row_of).size() == ring);
        std::printf("  yaw %.1f: of 64 a bullet leaves %zu, a ball %zu\n", static_cast<double>(yaw), ring, in.size());
    }
}

GIANT_TEST("breakage: two windows side by side, double glazing and a frame in one piece each keep the glass that is held") {
    // Panes 2 m high and `columns` shards of 25 cm wide, in what `frame` gives; blows on the first at `points` from
    // its middle, as hard as `speed`.
    struct Left {
        std::vector<usize> of; // shards in place, by pane
        usize then = 0;        // broken by a second blow, on glass still in the first one's frame
        usize middle = 0;      // of the first, of the four in its middle
        usize loose = 0;       // let go by the first blow
    };
    const auto broke = [](const std::vector<world::KitPiece>& frame, const std::vector<DVec3>& panes, const std::vector<std::pair<DVec3, Vec3>>& fixed,
                          int columns = 8, float speed = 0.0f, const std::vector<DVec3>& points = {{}}) {
        const u32 count = static_cast<u32>(8 * columns);
        world::Kit k;
        k.name = "wall";
        k.breakable = true;
        k.hold = 0.0f;
        k.strength = 100.0f;
        k.pieces = frame;
        std::vector<u32> whole;
        for (const DVec3& at : panes) {
            const u32 pane = static_cast<u32>(k.pieces.size());
            whole.push_back(pane);
            k.pieces.push_back(cube(at, {0.25f * static_cast<float>(columns), 2.0f, 0.01f}));
            k.pieces.back().material.surface = world::Surface::glass;
            for (int n = 0; n < 8 * columns; ++n) {
                k.pieces.push_back(cube(at + DVec3{0.25 * (n % columns) - 0.125 * (columns - 1), 0.25 * (n / columns) - 0.875, 0.0}, {0.25f, 0.25f, 0.01f}));
                k.pieces.back().parent = pane;
                k.pieces.back().level = 1;
                k.pieces.back().material.surface = world::Surface::glass;
            }
        }
        JobSystem jobs{2};
        PhysicsWorld physics{jobs};
        ScenePhysics follow{physics};
        Scene scene;
        ground(scene);
        for (const auto& [at, size] : fixed) {
            Entity e;
            e.shape = world::Shape::cube;
            e.transform.position = at;
            e.transform.scale = size;
            scene.add(e);
        }
        scene.kits.push_back(k);
        const EntityId id = place(scene, "wall", {});
        run(physics, follow, scene, 5);
        Left left;
        std::vector<ScenePhysics::Strike> blows;
        for (const DVec3& p : points) blows.push_back({id, whole[0], 1.0e4f, {0.0f, 0.0f, 1.0f}, speed, 0.0f, panes[0] + p});
        for (const usize n : follow.strike(blows)) left.loose += n;
        run(physics, follow, scene, 240);
        const auto poses = follow.piece_poses().find(id);
        for (const u32 pane : whole) {
            usize in = 0;
            if (poses != follow.piece_poses().end()) {
                for (const PiecePose& p : poses->second) {
                    const bool there = p.piece > pane && p.piece <= pane + count && length(p.at.position - k.pieces[p.piece].transform.position) < 0.001;
                    in += there ? 1u : 0u;
                    const DVec3 off = k.pieces[p.piece].transform.position - panes[0];
                    left.middle += there && pane == whole[0] && std::fabs(off.x) < 0.2 && std::fabs(off.y) < 0.2 ? 1u : 0u;
                }
            }
            left.of.push_back(in);
        }
        const ScenePhysics::Strike more{id, whole[0] + 1, 1.0e4f, {0.0f, 0.0f, 1.0f}, 0.0f, 0.0f, k.pieces[whole[0] + 1].transform.position};
        left.then = follow.strike(std::span<const ScenePhysics::Strike>(&more, 1)).front();
        return left;
    };
    const auto brick = [](DVec3 at, Vec3 size) { return cube(at, size); };
    // Two panes edge to edge in one opening: a blow in the middle of one leaves the other whole; one hard enough for its
    // cracks to run into the other takes a bite there, not all of its glass.
    const auto opening = [&](float wide) {
        const double jamb = 0.5 * static_cast<double>(wide) + 0.25;
        return std::vector<world::KitPiece>{brick({0.0, 0.5, 0.0}, {wide + 1.0f, 1.0f, 0.2f}), brick({-jamb, 2.0, 0.0}, {0.5f, 2.0f, 0.2f}),
                                            brick({jamb, 2.0, 0.0}, {0.5f, 2.0f, 0.2f}), brick({0.0, 3.25, 0.0}, {wide + 1.0f, 0.5f, 0.2f})};
    };
    const Left pair = broke(opening(4.0f), {{-1.0, 2.0, 0.0}, {1.0, 2.0, 0.0}}, {});
    GIANT_CHECK(pair.of[0] >= 40 && pair.of[0] < 64 && pair.middle == 0);
    GIANT_CHECK(pair.of[1] == 0 && pair.loose == 64 - pair.of[0]); // (none out of the other: it is one piece yet)
    const Left hard = broke(opening(2.0f), {{-0.5, 2.0, 0.0}, {0.5, 2.0, 0.0}}, {}, 4, 15.0f, {{-0.3, 0.0, 0.0}});
    GIANT_CHECK(hard.of[0] < 20 && hard.of[1] >= 12 && hard.of[1] < 32);
    // A second pane 3 cm behind, both on the sill alone: glass does not back glass, the strip at the sill is all that
    // stays of the one struck, and the other stands whole.
    const Left twice = broke({brick({0.0, 0.5, 0.0}, {3.0f, 1.0f, 0.2f})}, {{0.0, 2.0, 0.0}, {0.0, 2.0, 0.04}}, {});
    GIANT_CHECK(twice.of[0] == 8 && twice.of[1] == 0 && twice.loose == 56);
    // A frame in one piece round it (its box covers the pane, as a mesh's with the opening in it does): held on every
    // side, and what a ring of shot cuts free in the middle is backed by nothing.
    const std::vector<world::KitPiece> one{brick({0.0, 2.0, 0.0}, {3.0f, 4.0f, 0.2f})};
    const Left framed = broke(one, {{0.0, 2.0, 0.0}}, {});
    GIANT_CHECK(framed.of[0] == pair.of[0]);
    const Left ringed = broke(one, {{0.0, 2.0, 0.0}}, {}, 8, 0.0f,
                              {{0.6, 0.0, 0.0}, {0.42, 0.42, 0.0}, {0.0, 0.6, 0.0}, {-0.42, 0.42, 0.0}, {-0.6, 0.0, 0.0}, {-0.42, -0.42, 0.0}, {0.0, -0.6, 0.0}, {0.42, -0.42, 0.0}});
    GIANT_CHECK(ringed.of[0] >= 20 && ringed.of[0] < 50 && ringed.middle == 0);
    // On a breakable sill, between posts that are no part of the building: they hold it as well.
    const Left posts = broke({brick({0.0, 0.5, 0.0}, {2.0f, 1.0f, 0.2f})}, {{0.0, 2.0, 0.0}}, {{{-1.13, 1.5, 0.0}, {0.2f, 3.0f, 0.2f}}, {{1.13, 1.5, 0.0}, {0.2f, 3.0f, 0.2f}}});
    GIANT_CHECK(posts.of[0] == pair.of[0]);
    // A kit of nothing but the window, in an opening that is no part of it: no piece of it stands once it is struck,
    // and the glass left can be broken out all the same.
    const Left alone = broke({}, {{0.0, 2.0, 0.0}}, {{{-1.1, 1.5, 0.0}, {0.2f, 3.0f, 0.2f}}, {{1.1, 1.5, 0.0}, {0.2f, 3.0f, 0.2f}}, {{0.0, 0.5, 0.0}, {2.0f, 1.0f, 0.2f}}});
    GIANT_CHECK(alone.of[0] == pair.of[0]);
    GIANT_CHECK(alone.then >= 1 && alone.then <= 6 && pair.then == alone.then);
    std::printf("  of 64: a pair %zu and %zu, double %zu and %zu, in a frame %zu, ringed %zu, between posts %zu; hard, of 32, %zu and %zu\n", pair.of[0], pair.of[1],
                twice.of[0], twice.of[1], framed.of[0], ringed.of[0], posts.of[0], hard.of[0], hard.of[1]);
}

GIANT_TEST("breakage: a pole squeezed between two fingers is crushed there and falls; too weak a grip, or one finger, only holds it") {
    // A pole of 25 cm square and 8 m, in strands of a metre and more side by side.
    world::Kit k;
    k.name = "pole";
    k.breakable = true;
    for (int s = 0; s < 4; ++s) {
        const double x = s % 2 == 0 ? -0.0625 : 0.0625, z = s < 2 ? -0.0625 : 0.0625;
        for (int l = 0; l < 6; ++l) {
            const double low = std::max(0.0, 1.6 * l - 0.4 * s), high = std::min(8.0, 1.6 * (l + 1) - 0.4 * s);
            if (high - low < 0.05) continue;
            k.pieces.push_back(cube({x, 0.5 * (low + high), z}, {0.125f, static_cast<float>(high - low), 0.125f}));
            k.pieces.back().material.surface = world::Surface::wood;
        }
    }
    struct End {
        usize down = 0;
        double top = 0.0; // of what stands
    };
    const auto pinch = [&k](float mass, int fingers, bool aside) {
        Site s(k);
        std::vector<BodyId> limbs;
        std::vector<DVec3> at;
        for (int f = 0; f < fingers; ++f) {
            BodyDesc d;
            d.motion = Motion::kinematic;
            d.position = {f == 0 ? -0.35 : 0.35, aside && f == 1 ? 6.0 : 3.0, 0.0};
            d.parts.push_back({SphereShape{0.2f}, {}, {}, {}});
            limbs.push_back(s.physics.add(d));
            s.physics.set_striker(limbs.back(), mass);
            at.push_back(d.position);
        }
        for (int i = 0; i < 30; ++i) {
            for (usize f = 0; f < limbs.size(); ++f) {
                at[f].x += (f == 0 ? 1.0 : -1.0) * 0.15 / 60.0;
                s.physics.move_kinematic(limbs[f], at[f], Quat{});
            }
            run(s.physics, s.follow, s.scene, 1);
        }
        for (int i = 0; i < 300; ++i) run(s.physics, s.follow, s.scene, 1);
        End e;
        e.down = s.down();
        for (u32 i = 0; i < k.pieces.size(); ++i) {
            if (loose(s.follow, s.id, i) == nullptr) e.top = std::max(e.top, k.pieces[i].transform.position.y + 0.5 * static_cast<double>(k.pieces[i].transform.scale.y));
        }
        return e;
    };
    const End crushed = pinch(2400.0f, 2, false);
    std::printf("  squeezed: %zu of %zu down, %.2f of 8 m stand\n", crushed.down, k.pieces.size(), crushed.top);
    GIANT_CHECK(crushed.down > k.pieces.size() / 3 && crushed.down < k.pieces.size() && crushed.top > 1.0 && crushed.top < 4.0);
    const auto shoved_apart = [&k] {
        // Between two poles, pushing them apart: no squeeze.
        world::Kit pair = k;
        for (const world::KitPiece& p : k.pieces) {
            pair.pieces.push_back(p);
            pair.pieces.back().transform.position.x += 1.0;
        }
        Site s(std::move(pair));
        std::vector<BodyId> limbs;
        std::vector<DVec3> at;
        for (const double x : {0.35, 0.65}) {
            BodyDesc d;
            d.motion = Motion::kinematic;
            d.position = {x, 3.0, 0.0};
            d.parts.push_back({SphereShape{0.2f}, {}, {}, {}});
            limbs.push_back(s.physics.add(d));
            s.physics.set_striker(limbs.back(), 2400.0f);
            at.push_back(d.position);
        }
        usize squeezed = 0;
        for (int i = 0; i < 30; ++i) {
            for (usize f = 0; f < 2; ++f) {
                at[f].x += (f == 0 ? -1.0 : 1.0) * 0.15 / 60.0;
                s.physics.move_kinematic(limbs[f], at[f], Quat{});
            }
            run(s.physics, s.follow, s.scene, 1);
            squeezed += s.physics.squeezes().size();
        }
        return squeezed;
    };
    GIANT_CHECK(shoved_apart() == 0);
    GIANT_CHECK(pinch(700.0f, 2, false).down == 0 && pinch(700.0f, 1, false).down == 0 && pinch(700.0f, 2, true).down == 0);
}

GIANT_TEST("breakage: a length of pole already down is crushed between two fingers too, only where they press; carried in a loose grip it stays whole") {
    // 8 m of pole on a foot of 4: the foot knocked out as two fingers close on the middle, then carried off.
    world::Kit k;
    k.name = "pole";
    k.breakable = true;
    k.pieces.push_back(cube({0.0, 2.0, 0.0}, {0.25f, 4.0f, 0.25f}));
    k.pieces.back().material.surface = world::Surface::wood;
    for (int s = 0; s < 4; ++s) {
        const double x = s % 2 == 0 ? -0.0625 : 0.0625, z = s < 2 ? -0.0625 : 0.0625;
        for (int l = 0; l < 8; ++l) {
            k.pieces.push_back(cube({x, 4.5 + l, z}, {0.125f, 1.0f, 0.125f}));
            k.pieces.back().material.surface = world::Surface::wood;
        }
    }
    struct End {
        usize pieces = 0; // lengths of it still joined
        usize squeezed = 0;
        double low = 0.0; // of the pole's middle at the end of it
    };
    const auto hold = [&k](float mass, double close, int fingers) {
        Site s(k);
        std::vector<BodyId> limbs;
        std::vector<DVec3> at;
        for (int f = 0; f < fingers; ++f) {
            BodyDesc d;
            d.motion = Motion::kinematic;
            d.position = {f == 0 ? -0.33 : 0.33, 8.0, 0.0};
            d.friction = 1.0f;
            d.parts.push_back({BoxShape{{0.2f, 0.3f, 0.3f}}, {}, {}, {}});
            limbs.push_back(s.physics.add(d));
            s.physics.set_striker(limbs.back(), mass);
            at.push_back(d.position);
        }
        s.out({0}); // its foot
        End e;
        for (int i = 0; i < 90; ++i) {
            for (usize f = 0; f < limbs.size(); ++f) {
                // (Closed on it first, then carried off.)
                if (i < 30) at[f].x += (f == 0 ? 1.0 : -1.0) * close / 30.0;
                at[f].z += 1.0 / 60.0;
                s.physics.move_kinematic(limbs[f], at[f], Quat{});
            }
            run(s.physics, s.follow, s.scene, 1);
            e.squeezed += s.physics.squeezes().size();
        }
        for (const PiecePose& p : s.follow.piece_poses().at(s.id)) {
            if (p.piece == 0) continue;
            GIANT_CHECK(std::isfinite(p.at.position.y));
            e.low += p.at.position.y / 32.0;
        }
        e.pieces = s.follow.stats().chunks;
        return e;
    };
    const End crushed = hold(2400.0f, 0.06, 2), held = hold(700.0f, 0.02, 2), poked = hold(2400.0f, 0.06, 1);
    std::printf("  crushed: %zu squeezes, %zu lengths, middle at %.2f; held: %zu, %zu, %.2f; one finger: %zu, %zu, %.2f\n", crushed.squeezed,
                crushed.pieces, crushed.low, held.squeezed, held.pieces, held.low, poked.squeezed, poked.pieces, poked.low);
    GIANT_CHECK(crushed.squeezed > 0 && crushed.pieces == 2 && crushed.low < 7.4); // (cut in two where they press)
    GIANT_CHECK(held.pieces == 1 && held.low > 7.0);                              // (4 m up still, in one length)
    GIANT_CHECK(poked.squeezed == 0 && poked.pieces == 1 && poked.low < 5.0);
}

GIANT_TEST("breakage: a giant's hands closing over and over in a fallen building keep the steps cheap, and do the same twice") {
    const auto played = [](double& worst, usize& squeezes) {
        Site s(tower_kit(8));
        s.out({0, 1, 2, 3, 6, 7});
        std::vector<BodyId> limbs;
        std::vector<DVec3> home;
        for (int f = 0; f < 32; ++f) { // sixteen pairs, each pair a side of the same thing
            BodyDesc d;
            d.motion = Motion::kinematic;
            d.position = {(f / 2 % 4) * 2.5 - 3.75, 1.0 + (f / 2 % 2) * 1.5, (f / 8) * 2.5 - 3.75};
            d.parts.push_back({SphereShape{0.6f}, {}, {}, {}});
            home.push_back(d.position);
            d.position.y += 40.0;
            limbs.push_back(s.physics.add(d));
            s.physics.set_striker(limbs.back(), 20000.0f);
        }
        worst = 0.0;
        squeezes = 0;
        double total = 0.0;
        for (int i = 0; i < 600; ++i) {
            const double down = i < 240 ? 40.0 - i / 6.0 : 0.0;
            const double apart = 1.0 + 0.7 * std::cos(i * 0.1);
            for (usize f = 0; f < limbs.size(); ++f) {
                s.physics.move_kinematic(limbs[f], home[f] + DVec3{f % 2 == 0 ? -apart : apart, down, 0.0}, Quat{});
            }
            const auto from = std::chrono::steady_clock::now();
            run(s.physics, s.follow, s.scene, 1);
            const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - from).count();
            worst = std::max(worst, ms);
            total += ms;
            squeezes += s.physics.squeezes().size();
        }
        std::vector<PiecePose> end = s.follow.piece_poses().at(s.id);
        for (const PiecePose& p : end) GIANT_CHECK(std::isfinite(p.at.position.y) && std::fabs(p.at.position.x) < 200.0 && p.at.position.y > -3.0);
        std::printf("  %zu squeezes, a step %.2f ms, at worst %.1f; %zu down\n", squeezes, total / 600.0, worst, end.size());
        return end;
    };
    double worst = 0.0;
    usize squeezes = 0, again = 0;
    const std::vector<PiecePose> first = played(worst, squeezes);
    const std::vector<PiecePose> second = played(worst, again);
    GIANT_CHECK(squeezes > 100 && again == squeezes && first.size() == second.size());
    for (usize i = 0; i < first.size() && i < second.size(); ++i) {
        GIANT_CHECK(first[i].piece == second[i].piece && first[i].at.position == second[i].at.position);
    }
}

GIANT_TEST("breakage: a car goes on through a wall it breaks, slowed by what that took; what holds stops it") {
    struct Went {
        double x = 0.0;
        float speed = 0.0f; // just past the first wall
        usize down = 0;
    };
    const auto drive = [](float speed, float mass, float strength, float turned) {
        world::Kit k;
        k.name = "walls";
        k.breakable = true;
        k.strength = strength;
        for (int wall = 0; wall < 3; ++wall) {
            for (int y = 0; y < 3; ++y) {
                for (int z = 0; z < 5; ++z) {
                    k.pieces.push_back(cube({wall * 8.0, y + 0.5, z - 2.0}, {0.2f, 1.0f, 1.0f}));
                    k.pieces.back().material.surface = world::Surface::brick;
                }
            }
        }
        Site s(std::move(k));
        BodyDesc car;
        car.motion = Motion::dynamic;
        car.position = {-6.0, 0.8, 0.0};
        car.rotation = quat_from_axis_angle({0.0f, 1.0f, 0.0f}, turned);
        car.mass = mass;
        car.friction = 0.05f; // (on wheels)
        car.linear_velocity = {speed, 0.0f, 0.0f};
        car.parts.push_back({BoxShape{{2.1f, 0.7f, 0.9f}}, {}, {}, {}});
        const BodyId id = s.physics.add(car);
        Went w;
        for (int i = 0; i < 240; ++i) {
            run(s.physics, s.follow, s.scene, 1);
            const BodyState at = *s.physics.state(id);
            GIANT_CHECK(std::isfinite(at.position.x) && length(at.linear_velocity) < speed * 1.3f + 2.0f); // (nothing gained)
            if (w.speed == 0.0f && at.position.x > -1.5) w.speed = at.linear_velocity.x;
            w.x = at.position.x;
        }
        w.down = s.down();
        return w;
    };
    const Went fast = drive(20.0f, 1500.0f, 1500.0f, 0.0f), slow = drive(6.0f, 1500.0f, 1500.0f, 0.0f), fort = drive(20.0f, 1500.0f, 1.0e6f, 0.0f),
               askew = drive(20.0f, 1500.0f, 1500.0f, 0.4f), truck = drive(20.0f, 12000.0f, 1500.0f, 0.0f);
    std::printf("  20 m/s: %.1f m/s through the first, to %.1f m, %zu down; 6 m/s: %.1f, %.1f, %zu; a fort: %.1f, %zu; askew: %.1f, %zu; a 12 t truck: %.1f, %.1f\n",
                static_cast<double>(fast.speed), fast.x, fast.down, static_cast<double>(slow.speed), slow.x, slow.down, fort.x, fort.down, askew.x,
                askew.down, static_cast<double>(truck.speed), truck.x);
    GIANT_CHECK(fast.speed > 6.0f && fast.speed < 19.0f && fast.x > 2.5); // (all of it past the first)
    GIANT_CHECK(fort.x < 0.0 && fort.down == 0);
    GIANT_CHECK(slow.x < fast.x && askew.x > 2.0);
    GIANT_CHECK(truck.speed > fast.speed && truck.x > 13.0); // (its weight through the bricks it pushes breaks the next wall)
}

GIANT_TEST("breakage: a heavy thing that breaks one thing and shoves another makes no momentum or energy") {
    for (const float strength : {20.0f, 900.0f, 4000.0f}) {
        for (const float box : {200.0f, 1500.0f, 6000.0f}) {
            world::Kit k;
            k.name = "post";
            k.breakable = true;
            k.strength = strength;
            k.pieces.push_back(cube({0.0, 1.0, -4.0}, {0.2f, 2.0f, 0.2f}));
            Site s(std::move(k));
            const auto add = [&](const DVec3& at, const Vec3& half, float mass, const Vec3& v) {
                BodyDesc b;
                b.motion = Motion::dynamic;
                b.position = at;
                b.mass = mass;
                b.friction = 0.0f;
                b.linear_velocity = v;
                b.parts.push_back({BoxShape{half}, {}, {}, {}});
                return s.physics.add(b);
            };
            const BodyId bar = add({-1.5, 1.0, 0.0}, {0.5f, 0.5f, 5.0f}, 3000.0f, {19.0f, 0.0f, 0.0f});
            const BodyId loose = add({0.4, 0.51, 4.0}, {0.5f, 0.5f, 0.5f}, box, {});
            for (int i = 0; i < 30; ++i) {
                run(s.physics, s.follow, s.scene, 1);
                const BodyState a = *s.physics.state(bar), b = *s.physics.state(loose);
                const float along = 3000.0f * a.linear_velocity.x + box * b.linear_velocity.x;
                const float energy = 0.5f * (3000.0f * dot(a.linear_velocity, a.linear_velocity) + box * dot(b.linear_velocity, b.linear_velocity));
                GIANT_CHECK(along < 57000.0f * 1.02f && energy < 541500.0f * 1.02f);
            }
        }
    }
}

GIANT_TEST("breakage: what pushes rubble is looked ahead of by the step, whatever the frame rate and whatever falls elsewhere") {
    const auto once = [](int frames, int elsewhere, double aside) {
        world::Kit k;
        k.name = "walls";
        k.breakable = true;
        for (int wall = 0; wall < 3; ++wall) {
            for (int y = 0; y < 3; ++y) {
                for (int z = 0; z < 5; ++z) {
                    k.pieces.push_back(cube({wall * 8.0, y + 0.5, z - 2.0}, {0.2f, 1.0f, 1.0f}));
                    k.pieces.back().material.surface = world::Surface::brick;
                }
            }
        }
        Site s(std::move(k));
        // A town coming down down the road: a panel falling on each of so many slabs and posts.
        world::Kit far_off;
        far_off.name = "far";
        far_off.breakable = true;
        far_off.pieces.push_back(cube({0.0, 3.0, 0.0}, {1.0f, 0.3f, 1.0f}));
        s.scene.kits.push_back(far_off);
        std::vector<ScenePhysics::Strike> strikes;
        for (int i = 0; i < elsewhere; ++i) {
            Entity slab;
            slab.shape = world::Shape::cube;
            slab.transform.position = {-60.0 + 3.0 * (i % 10), 0.1, 40.0 + 3.0 * (i / 10)};
            slab.transform.scale = {2.0f, 0.2f, 2.0f};
            s.scene.add(slab);
            Entity e;
            e.shape = world::Shape::kit;
            e.kit = "far";
            e.transform.position = slab.transform.position;
            strikes.push_back({s.scene.add(e), 0, 1.0e6f, {0.0f, -1.0f, 0.0f}, 0.5f});
        }
        run(s.physics, s.follow, s.scene, 3);
        s.follow.strike(strikes);
        BodyDesc truck;
        truck.motion = Motion::dynamic;
        truck.position = {-14.0, 1.22, aside};
        truck.mass = 12000.0f;
        truck.friction = 0.05f;
        truck.linear_velocity = {22.0f, 0.0f, 0.0f};
        truck.parts.push_back({BoxShape{{3.0f, 1.2f, 1.2f}}, {}, {}, {}});
        const BodyId id = s.physics.add(truck);
        for (int i = 0; i < 180; ++i) {
            run(s.physics, s.follow, s.scene, 1);
            for (int f = 1; f < frames; ++f) {
                s.physics.step(0.0);
                s.follow.update_poses();
            }
        }
        return s.physics.state(id)->position.x;
    };
    // (Which brick goes under which wheel turns on what else there is, falling or not, and on a wall weighed an
    // update sooner at 180 fps: 29 trucks a hair apart end 11.6 to 15.9 m on, and 5 to 11 when the step does
    // not look ahead for the rubble. So the middle one of three is asked.)
    const auto drive = [&once](int frames, int elsewhere) {
        std::array<double, 3> to{once(frames, elsewhere, 0.0), once(frames, elsewhere, 0.01), once(frames, elsewhere, -0.01)};
        std::sort(to.begin(), to.end());
        return to[1];
    };
    const double x = drive(1, 0), fast = drive(3, 0);
    GIANT_CHECK(x > 11.5 && x < 20.0 && fast > 11.5 && fast < 20.0);
    std::printf("  a truck to %.3f m; at 180 fps %.3f; with so many panels falling elsewhere:", x, fast);
    for (const int elsewhere : {1, 20, 60, 100, 120}) {
        const double town = drive(1, elsewhere);
        std::printf(" %.1f", town);
        GIANT_CHECK(town > 11.5 && town < 20.0);
    }
    std::printf("\n");
}

GIANT_TEST("breakage: a blast throws loose things by what they show it, no faster than the most; bad numbers do nothing") {
    world::Kit k;
    k.name = "post";
    k.pieces.push_back(cube({50.0, 1.0, 0.0}, {0.2f, 2.0f, 0.2f}));
    Site s(std::move(k));
    std::vector<EntityId> ids;
    for (int i = 0; i < 4; ++i) {
        Entity e;
        e.shape = world::Shape::cube;
        e.body = world::BodyKind::dynamic;
        e.mass = i == 1 ? 2000.0f : 20.0f;
        e.transform.position = {i == 3 ? 9.0 : 1.5, 0.5, 4.0 * (i % 3) - 4.0};
        ids.push_back(s.scene.add(e));
    }
    run(s.physics, s.follow, s.scene, 5);
    const float nan = std::nanf("");
    GIANT_CHECK(s.follow.throw_loose({0.0, 0.5, 0.0}, nan, 100.0f) == 0 && s.follow.throw_loose({nan, 0.5, 0.0}, 3.0f, 100.0f) == 0 &&
                s.follow.throw_loose({0.0, 0.5, 0.0}, 3.0f, nan) == 0 && s.follow.throw_loose({0.0, 0.5, 0.0}, 3.0f, -1.0f) == 0);
    GIANT_CHECK(s.follow.throw_loose({0.0, 0.5, 0.0}, 6.0f, 1200.0f) == 3);
    const auto speed = [&](EntityId id) {
        const BodyId body = s.follow.body_of(id);
        return length(s.physics.state(body)->linear_velocity);
    };
    std::printf("  thrown: 20 kg %.1f m/s, 2 t %.2f, too far %.1f\n", static_cast<double>(speed(ids[0])), static_cast<double>(speed(ids[1])),
                static_cast<double>(speed(ids[3])));
    GIANT_CHECK(speed(ids[0]) > 10.0f && speed(ids[0]) <= ScenePhysics::k_thrown_fastest + 0.1f && speed(ids[1]) > 0.1f && speed(ids[1]) < 2.0f &&
                speed(ids[3]) < 0.1f);
}

GIANT_TEST("collapse: one panel out of a walled glass building takes no more than itself") {
    world::Kit k = tower_kit(5);
    for (world::KitPiece& p : k.pieces) p.material.surface = world::Surface::glass;
    for (u32 i = 0; i < 12; ++i) {
        if (k.pieces[i].transform.position.y > 1.6) continue;
        Site s(k);
        s.out({i});
        s.settle(300);
        GIANT_CHECK(s.down() == 1);
    }
}

GIANT_TEST("collapse: a limb bears on a piece as hard whatever the frame rate, and however many hulls the piece has") {
    const auto gave = [](float mass, int steps_a_frame, u32 hulls) {
        world::Kit k = tower_kit(6);
        k.strength = 1.0e9f;
        if (hulls > 1) {
            for (world::KitPiece& p : k.pieces) { // (the same box, in slices up its height)
                const Vec3 size = p.transform.scale;
                p.shape = world::Shape::mesh;
                p.transform.scale = {1.0f, 1.0f, 1.0f};
                for (u32 h = 0; h < hulls; ++h) {
                    const float lo = static_cast<float>(h) / static_cast<float>(hulls) - 0.5f;
                    const float hi = static_cast<float>(h + 1) / static_cast<float>(hulls) - 0.5f;
                    for (u32 c = 0; c < 8; ++c) {
                        p.hull.push_back({((c & 1u) != 0 ? 0.5f : -0.5f) * size.x, ((c & 2u) != 0 ? hi : lo) * size.y,
                                          ((c & 4u) != 0 ? 0.5f : -0.5f) * size.z});
                    }
                    p.hull_parts.push_back(8);
                }
            }
        }
        Site s(std::move(k));
        BodyDesc d;
        d.motion = Motion::kinematic;
        d.position = {4.6, 17.5, 2.0};
        d.parts.push_back({SphereShape{0.5f}, {}, {}, {}});
        const BodyId limb = s.physics.add(d);
        s.physics.set_striker(limb, mass);
        DVec3 at = d.position;
        for (int i = 0; i < 90; i += steps_a_frame) {
            at.x -= 0.5 * steps_a_frame / 60.0;
            s.physics.move_kinematic(limb, at, Quat{});
            const world::SceneChanges changes = s.scene.take_changes();
            s.follow.sync(s.scene, changes.ids, changes.all);
            s.physics.step(steps_a_frame / 60.0);
            s.follow.update_poses();
        }
        return s.follow.stats().bonds_gave;
    };
    // The heaviest that breaks nothing at a step a frame, and the lightest that does.
    float holds = 0.0f, breaks = 0.0f;
    for (const float mass : {20000.0f, 30000.0f, 45000.0f, 65000.0f, 90000.0f, 130000.0f, 190000.0f, 280000.0f}) {
        if (gave(mass, 1, 1) > 0) {
            breaks = mass;
            break;
        }
        holds = mass;
    }
    std::printf("  %.0f kg holds, %.0f kg breaks\n", static_cast<double>(holds), static_cast<double>(breaks));
    GIANT_CHECK(holds > 0.0f && breaks > 0.0f);
    GIANT_CHECK(gave(holds, 3, 1) == 0 && gave(holds, 1, 4) == 0 && gave(holds, 3, 4) == 0);
    GIANT_CHECK(gave(breaks, 3, 1) > 0 && gave(breaks, 1, 4) > 0);
}

// A piece of a wall 0.2 m thick, solid as what stands on its outline (x, y).
world::KitPiece slab_of(const std::vector<std::array<float, 2>>& outline, world::Surface surface) {
    world::KitPiece p;
    p.shape = world::Shape::mesh;
    p.mesh = "cut";
    p.material.surface = surface;
    for (const auto& c : outline) {
        for (const float z : {-0.1f, 0.1f}) p.hull.push_back({c[0], c[1], z});
    }
    return p;
}

GIANT_TEST("collapse: what only its bounds hold falls: a slanted piece past another is not on it") {
    world::Kit k;
    k.name = "past";
    k.breakable = true;
    k.pieces.push_back(slab_of({{0, 0}, {2, 0}, {0, 2}}, world::Surface::brick));       // stands
    k.pieces.push_back(slab_of({{2, 0}, {3, 0}, {3, 2}, {2, 2}}, world::Surface::brick)); // stands beside it
    k.pieces.push_back(slab_of({{2, 1}, {2, 2}, {1, 2}}, world::Surface::brick));       // held by the second alone
    Site whole(k);
    whole.settle(120);
    GIANT_CHECK(whole.down() == 0);
    Site s(k);
    s.out({1});
    s.settle(300);
    std::printf("  %zu down\n", s.down());
    GIANT_CHECK(s.down() == 2);
}

GIANT_TEST("collapse: what never met what it hangs by falls free of it, however hard the rest is weighed") {
    // A slab over a leaning piece's empty corner, held by a post alone; and a tower in the same kit that loses
    // most of its ground floor in the same blow (far more than it bears: the answers come quick, nothing is let go).
    world::Kit k = tower_kit(5);
    for (world::KitPiece& p : k.pieces) p.transform.position.x += 20.0;
    k.bend = 1.0f;
    const u32 first = static_cast<u32>(k.pieces.size());
    k.pieces.push_back(slab_of({{0, 0}, {2, 0}, {0, 2}}, world::Surface::concrete));
    k.pieces.push_back(slab_of({{1.4f, 1.2f}, {4, 1.2f}, {4, 1.6f}, {1.4f, 1.6f}}, world::Surface::concrete));
    k.pieces.push_back(slab_of({{4, 0}, {5, 0}, {5, 2}, {4, 2}}, world::Surface::concrete));
    Site s(std::move(k));
    s.out({first + 2, 0, 1, 2, 3, 6, 7, 8});
    run(s.physics, s.follow, s.scene, 90);
    const auto it = s.follow.piece_poses().find(s.id);
    const PiecePose* slab = it == s.follow.piece_poses().end() ? nullptr : loose(s.follow, s.id, first + 1);
    GIANT_CHECK(slab != nullptr && slab->at.position.y < -0.3);
}

GIANT_TEST("collapse: a brick house stands with a panel out, and falls with most of its ground floor") {
    for (const int storeys : {2, 5}) {
        world::Kit k = tower_kit(storeys);
        for (world::KitPiece& p : k.pieces) p.material.surface = world::Surface::brick;
        const usize all = k.pieces.size();
        std::array<usize, 3> down{};
        const std::array<std::vector<u32>, 3> out{{{0}, {0, 1, 2, 3, 6}, {0, 1, 2, 3, 6, 7}}};
        for (usize i = 0; i < 3; ++i) {
            Site s(k);
            s.out(out[i]);
            s.settle();
            down[i] = s.down();
        }
        std::printf("  %d storeys: %zu, %zu, %zu of %zu down\n", storeys, down[0], down[1], down[2], all);
        GIANT_CHECK(down[0] == 1 && down[2] * 10 > all * 8);
    }
}

GIANT_TEST("collapse: a tower of light wood falls with most of its ground floor, as one of concrete does") {
    world::Kit k = tower_kit(2);
    for (world::KitPiece& p : k.pieces) p.material.surface = world::Surface::wood;
    Site s(std::move(k));
    s.out({0, 1, 2, 3, 6, 7});
    s.settle();
    GIANT_CHECK(s.down() > 12);
}

GIANT_TEST("chunks: a loose piece with smaller ones cut from it breaks into them as it lands") {
    Site s([] {
        world::Kit k;
        k.name = "mast";
        k.breakable = true;
        k.strength = 200.0f;
        k.pieces.push_back(cube({0.0, 5.0, 0.0}, {0.4f, 10.0f, 0.4f}));
        k.pieces.push_back(cube({0.0, 10.5, 0.0}, {1.0f, 1.0f, 1.0f})); // on it
        for (const double y : {10.25, 10.75}) {
            world::KitPiece half = cube({0.0, y, 0.0}, {1.0f, 0.5f, 1.0f});
            half.parent = 2 - 1;
            half.level = 2;
            k.pieces.push_back(half);
        }
        return k;
    }());
    s.out({0}); // the mast shot out; the block on it falls whole
    GIANT_CHECK(loose(s.follow, s.id, 1) != nullptr);
    run(s.physics, s.follow, s.scene, 300);
    GIANT_CHECK(loose(s.follow, s.id, 1)->split && loose(s.follow, s.id, 2) != nullptr && loose(s.follow, s.id, 3) != nullptr);
    GIANT_CHECK(loose(s.follow, s.id, 2)->at.position.y < 3.0 && loose(s.follow, s.id, 2)->at.position.y > 0.0);
}

GIANT_TEST("rubble: chips fly from where they were to where they lie, without a jump, and heap up no steeper than rubble does") {
    // Two thousand small blocks in towers, no body to spare for one: thrown down by one blow.
    ScenePhysicsSettings how;
    how.max_awake = 0;
    how.stress = false;
    how.chunks = false;
    world::Kit k;
    k.name = "chips";
    k.breakable = true;
    for (int x = 0; x < 10; ++x) {
        for (int z = 0; z < 10; ++z) {
            for (int y = 0; y < 20; ++y) k.pieces.push_back(cube({0.3 * x, 0.15 + 0.3 * y, 0.3 * z}, {0.3f, 0.3f, 0.3f}));
        }
    }
    Site s(std::move(k), how);
    const usize bodies = s.physics.size();
    GIANT_CHECK(s.follow.impact({1.5, 3.0, 1.5}, 10.0f, 1.0e5f) == 2000);
    GIANT_CHECK(s.follow.stats().loose_pieces == 0 && s.follow.stats().flying == 2000 && s.physics.size() == bodies - 1);
    std::vector<DVec3> was(2000);
    for (const PiecePose& p : s.follow.piece_poses().at(s.id)) was[p.piece] = p.at.position;
    double jump = 0.0, under = 0.0;
    int frames = 0;
    for (; frames < 1200 && s.follow.stats().flying > 0; ++frames) {
        run(s.physics, s.follow, s.scene, 1);
        for (const PiecePose& p : s.follow.piece_poses().at(s.id)) {
            jump = std::max(jump, length(p.at.position - was[p.piece]));
            under = std::min(under, p.at.position.y);
            was[p.piece] = p.at.position;
        }
    }
    // (30 m/s is half a metre a frame.)
    std::printf("  landed in %d frames, the farthest in one %.2f m, the lowest %.2f\n", frames, jump, under);
    GIANT_CHECK(frames < 400 && jump < 0.7 && under >= 0.0);
    // Heaped: higher than one lying flat, as much of it as there is, and none hanging: under each
    // that lies high there is more a metre round.
    double top = 0.0, mean = 0.0;
    for (const DVec3& p : was) {
        top = std::max(top, p.y);
        mean += p.y / 2000.0;
        if (p.y < 1.0) continue;
        const bool held = std::any_of(was.begin(), was.end(), [&p](const DVec3& q) {
            return q.y < p.y - 0.05 && q.y > p.y - 0.9 && std::fabs(q.x - p.x) < 1.5 && std::fabs(q.z - p.z) < 1.5;
        });
        GIANT_CHECK(held);
    }
    std::printf("  heap %.2f m high, %.2f on average\n", top, mean);
    GIANT_CHECK(top > 0.4 && top < 5.0 && mean < 0.5 * top + 0.2);
    // Still and drawn once more; put back whole, and struck again: the same heap (nothing of the
    // first left under it).
    run(s.physics, s.follow, s.scene, 40);
    GIANT_CHECK(s.follow.stats().rubble == 2000);
    for (const PiecePose& p : s.follow.piece_poses().at(s.id)) GIANT_CHECK(!p.moving());
    s.follow.reset_poses();
    GIANT_CHECK(s.follow.stats().rubble == 0 && s.follow.stats().flying == 0);
    run(s.physics, s.follow, s.scene, 5);
    GIANT_CHECK(s.follow.impact({1.5, 3.0, 1.5}, 10.0f, 1.0e5f) == 2000);
    run(s.physics, s.follow, s.scene, 500);
    double again = 0.0;
    for (const PiecePose& p : s.follow.piece_poses().at(s.id)) again = std::max(again, length(p.at.position - was[p.piece]));
    GIANT_CHECK(again < 1.0e-6);
}

GIANT_TEST("rubble: with a crowd awake the big pieces fall as bodies and the chips fly") {
    ScenePhysicsSettings how;
    how.max_awake = 64;
    how.stress = false;
    how.chunks = false;
    world::Kit k;
    k.name = "mixed";
    k.breakable = true;
    for (int i = 0; i < 40; ++i) k.pieces.push_back(cube({2.0 * i, 0.5, 0.0}, {1.0f, 1.0f, 1.0f}));
    for (int i = 0; i < 400; ++i) k.pieces.push_back(cube({0.2 * i, 0.05, 3.0}, {0.1f, 0.1f, 0.1f}));
    Site s(std::move(k), how);
    GIANT_CHECK(s.follow.impact({40.0, 0.5, 0.0}, 100.0f, 1.0e6f) == 440);
    GIANT_CHECK(s.follow.stats().loose_pieces == 40 && s.follow.stats().flying == 400);
}

GIANT_TEST("rubble: what flies stops at the house next door") {
    ScenePhysicsSettings how;
    how.max_loose = 0;
    world::Kit k;
    k.name = "chip";
    k.breakable = true;
    k.pieces.push_back(cube({0.0, 2.0, 0.0}, {0.3f, 0.3f, 0.3f}));
    k.pieces.push_back(cube({0.0, 0.5, -5.0}, {1.0f, 1.0f, 1.0f})); // (its foot)
    Site s(std::move(k), how);
    Entity wall;
    wall.shape = world::Shape::cube;
    wall.transform.position = {0.0, 3.0, 3.0};
    wall.transform.scale = {10.0f, 6.0f, 1.0f};
    s.scene.add(wall);
    run(s.physics, s.follow, s.scene, 5);
    const std::vector<ScenePhysics::Strike> blow{{s.id, 0, 1.0e6f, {0.0f, 0.0f, 1.0f}, 12.0f}};
    s.follow.strike(blow);
    double farthest = 0.0;
    for (int i = 0; i < 200; ++i) {
        run(s.physics, s.follow, s.scene, 1);
        farthest = std::max(farthest, loose(s.follow, s.id, 0)->at.position.z);
    }
    GIANT_CHECK(farthest > 1.5 && farthest < 2.5 && loose(s.follow, s.id, 0)->at.position.y < 0.3);
}

GIANT_TEST("breakage: a blow over a whole town reaches the far houses over the next steps, every one of them") {
    ScenePhysicsSettings how;
    how.blow_pieces = 100;
    how.max_loose = 0;
    JobSystem jobs(2);
    PhysicsWorld physics(jobs);
    ScenePhysics follow(physics, how);
    Scene scene;
    ground(scene);
    scene.kits.push_back(house());
    std::vector<EntityId> town;
    for (int i = 0; i < 100; ++i) town.push_back(place(scene, "house", {10.0 * (i % 10), 0.0, 10.0 * (i / 10)}));
    run(physics, follow, scene, 1);
    GIANT_CHECK(follow.impact({0.0, 1.0, 0.0}, 1000.0f, 1.0e6f) == 100);
    GIANT_CHECK(follow.stats().struck == 80 && loose(follow, town[0], 0) != nullptr && loose(follow, town[99], 0) == nullptr);
    // One taken away before it is reached, and the scene drawn while paused: nothing goes on.
    scene.remove(town[99]);
    follow.update_poses();
    follow.update_poses();
    const u32 waiting = follow.stats().struck;
    follow.update_poses();
    GIANT_CHECK(follow.stats().struck == waiting);
    run(physics, follow, scene, 20);
    GIANT_CHECK(follow.stats().struck == 0 && follow.stats().rubble == 99 * 5);
}

GIANT_TEST("rubble: a wide building with its ground floor out comes down in seconds, comes to rest, and leaves nothing hanging") {
    // 6 by 6 bays, 5 storeys: its slabs wedged against one another, it took over 20 s, storey on storey of
    // walls nothing joined standing on, and its heap was pushed about for ever.
    world::Kit k;
    k.name = "block";
    k.breakable = true;
    std::vector<u32> ground_floor;
    for (int s = 0; s < 5; ++s) {
        const double y = 3.2 * s;
        for (int i = 0; i <= 6; ++i) {
            for (int j = 0; j <= 6; ++j) k.pieces.push_back(cube({4.0 * i, y + 1.5, 4.0 * j}, {0.4f, 3.0f, 0.4f}));
        }
        for (int i = 0; i < 6; ++i) {
            for (const double at : {0.0, 24.0}) {
                k.pieces.push_back(cube({4.0 * i + 2.0, y + 1.5, at}, {3.6f, 3.0f, 0.2f}));
                k.pieces.push_back(cube({at, y + 1.5, 4.0 * i + 2.0}, {0.2f, 3.0f, 3.6f}));
            }
        }
        if (s == 0) {
            for (u32 i = 0; i < k.pieces.size(); ++i) ground_floor.push_back(i);
        }
        for (int i = 0; i < 6; ++i) {
            for (int j = 0; j < 6; ++j) k.pieces.push_back(cube({4.0 * i + 2.0, y + 3.1, 4.0 * j + 2.0}, {4.0f, 0.2f, 4.0f}));
        }
    }
    for (world::KitPiece& p : k.pieces) p.material.surface = world::Surface::concrete;
    const usize all = k.pieces.size();
    Site s(std::move(k));
    s.out(ground_floor);
    const auto highest = [&s] {
        double top = 0.0;
        for (const PiecePose& p : s.follow.piece_poses().at(s.id)) top = std::max(top, p.at.position.y);
        return top;
    };
    u32 most_firm = 0;
    for (int i = 0; i < 420; ++i) {
        run(s.physics, s.follow, s.scene, 1);
        most_firm = std::max(most_firm, s.follow.stats().firm);
    }
    const double top = highest();
    int steps = 420;
    for (; steps < 1800 && (s.physics.stats().active > 0 || s.follow.stats().flying > 0); ++steps) {
        run(s.physics, s.follow, s.scene, 1);
        most_firm = std::max(most_firm, s.follow.stats().firm);
    }
    std::printf("  %zu of %zu down, %.1f m high after 7 s, at rest (%u awake) after %.1f s, %u held at most\n", s.down(), all, top,
                s.physics.stats().active, steps / 60.0, most_firm);
    GIANT_CHECK(s.down() == all && top < 8.0 && highest() < 8.0);
    GIANT_CHECK(s.physics.stats().active <= 4 && most_firm > 100);
    // None under the ground, and none hanging: something close under each, or the ground.
    const std::vector<PiecePose>& poses = s.follow.piece_poses().at(s.id);
    usize hanging = 0;
    for (const PiecePose& p : poses) {
        GIANT_CHECK(p.at.position.y > -0.5);
        if (p.at.position.y < 2.0) continue;
        hanging += std::none_of(poses.begin(), poses.end(), [&p](const PiecePose& q) {
            return q.at.position.y < p.at.position.y - 0.01 && std::fabs(q.at.position.x - p.at.position.x) < 4.0 &&
                   std::fabs(q.at.position.z - p.at.position.z) < 4.0 && q.at.position.y > p.at.position.y - 2.5;
        }) ? 1u : 0u;
    }
    GIANT_CHECK(hanging == 0);
    // At rest nothing stays held: it is loose stuff, asleep.
    run(s.physics, s.follow, s.scene, 60);
    GIANT_CHECK(s.follow.stats().firm == 0);
}

GIANT_TEST("hold: bodies held are as fixed, and go on when let go; those with nothing under them are told") {
    JobSystem jobs(2);
    PhysicsWorld physics(jobs);
    BodyDesc floor;
    floor.position = {0.0, -0.5, 0.0};
    floor.parts.push_back({BoxShape{{20.0f, 0.5f, 20.0f}}, {}, {}, {}});
    const BodyId ground_body = physics.add(floor);
    std::vector<BodyId> pile;
    for (int i = 0; i < 4; ++i) {
        BodyDesc d;
        d.motion = Motion::dynamic;
        d.position = {0.0, 0.5 + 1.0 * i, 0.0};
        d.parts.push_back({BoxShape{{0.5f, 0.5f, 0.5f}}, {}, {}, {}});
        pile.push_back(physics.add(d));
    }
    physics.hold(pile, true);
    physics.hold(std::vector<BodyId>{ground_body}, true); // (fixed: left as it is)
    const auto none = [](BodyId) { return false; };
    GIANT_CHECK(physics.look_at_held(pile, none, none).adrift.empty() && physics.look_at_held(pile, none, none).calm.size() == 4);
    physics.remove(pile[1]);
    const std::vector<BodyId> two{pile[0], pile[2], pile[3]};
    const std::vector<BodyId> hanging = physics.look_at_held(two, none, none).adrift;
    GIANT_CHECK((hanging == std::vector<BodyId>{pile[2], pile[3]}));
    for (int i = 0; i < 60; ++i) physics.step(1.0f / 60.0f);
    GIANT_CHECK(physics.state(pile[3])->position.y == 3.5 && physics.stats().active == 0);
    // Let go asleep they hang on; awake they fall.
    physics.hold(two, false);
    for (int i = 0; i < 30; ++i) physics.step(1.0f / 60.0f);
    GIANT_CHECK(physics.state(pile[3])->position.y == 3.5);
    physics.hold(hanging, true);
    physics.hold(hanging, false, true);
    for (int i = 0; i < 120; ++i) physics.step(1.0f / 60.0f);
    GIANT_CHECK(std::fabs(physics.state(pile[3])->position.y - 2.5) < 0.05);
    physics.hold(std::vector<BodyId>{ground_body}, false);
    for (int i = 0; i < 30; ++i) physics.step(1.0f / 60.0f);
    GIANT_CHECK(physics.state(ground_body)->position.y == -0.5);
}

namespace {

ScenePhysicsSettings all_loose() {
    ScenePhysicsSettings how;
    how.stress = false;
    return how;
}

// A tower of `storeys` rooms 4 m square: walls and a slab each.
world::Kit rooms(int storeys) {
    world::Kit k;
    k.name = "rooms";
    k.breakable = true;
    for (int s = 0; s < storeys; ++s) {
        const double y = 3.2 * s;
        k.pieces.push_back(cube({0.0, y + 1.5, -1.9}, {4.0f, 3.0f, 0.2f}));
        k.pieces.push_back(cube({0.0, y + 1.5, 1.9}, {4.0f, 3.0f, 0.2f}));
        k.pieces.push_back(cube({-1.9, y + 1.5, 0.0}, {0.2f, 3.0f, 3.6f}));
        k.pieces.push_back(cube({1.9, y + 1.5, 0.0}, {0.2f, 3.0f, 3.6f}));
        k.pieces.push_back(cube({0.0, y + 3.1, 0.0}, {4.0f, 0.2f, 4.0f}));
    }
    return k;
}

} // namespace

GIANT_TEST("rubble: a chunk cut loose high up falls all the way, joined, though its body's origin passes under the ground") {
    world::Kit k;
    k.name = "arm";
    k.breakable = true;
    k.pieces.push_back(cube({0.0, 15.0, 0.0}, {1.0f, 30.0f, 1.0f}));
    for (int i = 0; i < 5; ++i) k.pieces.push_back(cube({1.0 + i, 28.0, 0.0}, {1.0f, 1.0f, 1.0f}));
    Site s(std::move(k), all_loose());
    s.out({1});
    double was = loose(s.follow, s.id, 3)->at.position.y;
    int landed = 0;
    for (int i = 0; i < 400 && landed == 0; ++i) {
        run(s.physics, s.follow, s.scene, 1);
        const double y = loose(s.follow, s.id, 3)->at.position.y;
        GIANT_CHECK(was - y < 0.6); // (26 m/s at the most: never moved at once)
        was = y;
        if (y < 1.5) landed = i;
    }
    GIANT_CHECK(landed > 100 && s.follow.stats().rubble == 0); // (27 m take 2.3 s)
}

GIANT_TEST("rubble: stopping while a big blow goes on ends it") {
    ScenePhysicsSettings how;
    how.blow_pieces = 8;
    JobSystem jobs(2);
    PhysicsWorld physics(jobs);
    ScenePhysics follow(physics, how);
    Scene scene;
    ground(scene);
    scene.kits.push_back(house());
    for (int i = 0; i < 10; ++i) place(scene, "house", {10.0 * i, 0.0, 0.0});
    run(physics, follow, scene, 1);
    follow.impact({0.0, 1.0, 0.0}, 1000.0f, 1.0e6f);
    GIANT_CHECK(follow.stats().struck == 8);
    follow.reset_poses();
    GIANT_CHECK(follow.stats().struck == 0);
    run(physics, follow, scene, 10);
    GIANT_CHECK(follow.stats().broken_kits == 0 && follow.piece_poses().empty());
}

GIANT_TEST("rubble: a kit changed while its pieces fall is made again, its old pieces' numbers forgotten") {
    ScenePhysicsSettings how;
    how.entities_per_sync = 16; // (so most wait, broken by the old kit)
    JobSystem jobs(2);
    PhysicsWorld physics(jobs);
    ScenePhysics follow(physics, how);
    Scene scene;
    ground(scene);
    scene.kits.push_back(rooms(6));
    for (int i = 0; i < 12; ++i) place(scene, "rooms", {12.0 * i, 0.0, 0.0});
    follow.flush(scene);
    follow.impact({60.0, 1.0, 0.0}, 200.0f, 1.0e4f);
    for (int round = 0; round < 6; ++round) {
        run(physics, follow, scene, 20 + 7 * round);
        world::Kit less = rooms(round % 2 == 0 ? 1 : 6);
        scene.kits.back() = less;
        run(physics, follow, scene, 40);
        follow.impact({60.0, 1.0, 0.0}, 200.0f, 1.0e4f);
    }
    run(physics, follow, scene, 300);
    const ScenePhysicsStats s = follow.stats();
    usize down = 0, split = 0;
    for (const auto& [id, poses] : follow.piece_poses()) {
        for (const PiecePose& p : poses) (p.split ? split : down) += 1;
    }
    GIANT_CHECK(down == s.loose_pieces + s.rubble && split == 0 && s.struck == 0);
}

GIANT_TEST("rubble: what goes over the edge of the world is not brought back up onto nothing") {
    JobSystem jobs(2);
    PhysicsWorld physics(jobs);
    ScenePhysics follow(physics, all_loose());
    Scene scene;
    Entity slab;
    slab.shape = world::Shape::plane;
    slab.transform.scale = {20.0f, 1.0f, 20.0f};
    scene.add(slab);
    world::Kit k;
    k.name = "post";
    k.breakable = true;
    k.pieces.push_back(cube({0.0, 0.5, 0.0}, {1.0f, 1.0f, 1.0f}));
    k.pieces.push_back(cube({0.0, 1.5, 0.0}, {1.0f, 1.0f, 1.0f}));
    scene.kits.push_back(std::move(k));
    const EntityId id = place(scene, "post", {9.0, 0.0, 0.0});
    run(physics, follow, scene, 5);
    follow.strike(std::vector<ScenePhysics::Strike>{{id, 1, 1.0e6f, {1.0f, 0.0f, 0.0f}, 10.0f}});
    double lowest = 1.0;
    for (int i = 0; i < 900; ++i) {
        run(physics, follow, scene, 1);
        const double y = loose(follow, id, 1)->at.position.y;
        GIANT_CHECK(lowest > 0.0 || y <= lowest + 0.1); // (never back up)
        lowest = std::min(lowest, y);
    }
    GIANT_CHECK(lowest < -90.0 && physics.stats().active == 0 && follow.stats().loose_pieces == 0);
}

GIANT_TEST("rubble: what lies on a slow lift rides it, though more of its building still falls elsewhere") {
    JobSystem jobs(2);
    PhysicsWorld physics(jobs);
    ScenePhysics follow(physics, all_loose());
    Scene scene;
    ground(scene);
    world::Kit k;
    k.name = "load";
    k.breakable = true;
    for (int i = 0; i < 6; ++i) k.pieces.push_back(cube({1.2 * i, 1.0, 0.0}, {0.8f, 0.8f, 0.8f}));
    k.pieces.push_back(cube({50.0, 400.0, 0.0}, {0.8f, 0.8f, 0.8f})); // (falls for 9 s)
    scene.kits.push_back(std::move(k));
    BodyDesc lift;
    lift.motion = Motion::kinematic;
    lift.position = {3.0, 0.3, 0.0};
    lift.parts.push_back({BoxShape{{6.0f, 0.2f, 3.0f}}, {}, {}, {}});
    const BodyId body = physics.add(lift);
    const EntityId id = place(scene, "load", {0.0, 0.0, 0.0});
    run(physics, follow, scene, 5);
    follow.strike(std::vector<ScenePhysics::Strike>{{id, 0, 1.0e6f, {}, 0.0f}, {id, 6, 1.0e6f, {}, 0.0f}, {id, 1, 1.0e6f, {}, 0.0f}, {id, 2, 1.0e6f, {}, 0.0f}});
    run(physics, follow, scene, 90);
    double y = 0.3, worst = 0.0;
    for (int i = 0; i < 400; ++i) {
        y += 0.08 / 60.0;
        physics.move_kinematic(body, {3.0, y, 0.0}, Quat{});
        run(physics, follow, scene, 1);
        for (const u32 p : {0u, 1u, 2u}) worst = std::max(worst, std::fabs(loose(follow, id, p)->at.position.y - (y + 0.2 + 0.4)));
    }
    std::printf("  %.3f m off the lift at most\n", worst);
    GIANT_CHECK(worst < 0.04);
}

GIANT_TEST("rubble: chips stay on their building's floor while it stands, and go on down when it goes") {
    ScenePhysicsSettings how = all_loose();
    how.max_awake = 0;
    how.chunks = false;
    world::Kit k;
    k.name = "table";
    k.breakable = true;
    k.pieces.push_back(cube({0.0, 1.9, 0.0}, {0.4f, 3.8f, 0.4f}));
    k.pieces.push_back(cube({0.0, 3.9, 0.0}, {4.0f, 0.2f, 4.0f}));
    for (int i = 0; i < 25; ++i) k.pieces.push_back(cube({0.3 * (i % 5) - 0.6, 4.1, 0.3 * (i / 5) - 0.6}, {0.2f, 0.2f, 0.2f}));
    Site s(std::move(k), how);
    std::vector<u32> chips;
    for (u32 i = 2; i <= 26; ++i) chips.push_back(i);
    std::vector<ScenePhysics::Strike> blow;
    for (const u32 i : chips) blow.push_back({s.id, i, 1.0e6f, {0.0f, 0.0f, 1.0f}, 0.2f});
    s.follow.strike(blow);
    run(s.physics, s.follow, s.scene, 120);
    for (const u32 i : chips) GIANT_CHECK(loose(s.follow, s.id, i)->at.position.y > 4.0);
    s.out({0});
    run(s.physics, s.follow, s.scene, 200);
    for (const u32 i : chips) GIANT_CHECK(loose(s.follow, s.id, i)->at.position.y < 2.0);
    GIANT_CHECK(s.follow.stats().flying == 0 && s.follow.stats().rubble == 27);
}

GIANT_TEST("rubble: a loose pillar alone on the ground stands, whatever settles beside it") {
    world::Kit k;
    k.name = "ruin";
    k.breakable = true;
    k.pieces.push_back(cube({0.0, 1.0, 0.0}, {0.7f, 2.0f, 0.7f}));
    for (int i = 0; i < 6; ++i) k.pieces.push_back(cube({3.0 + 0.5 * (i % 2), 0.25 + 0.5 * (i / 2), 0.0}, {0.5f, 0.5f, 0.5f}));
    Site s(std::move(k), all_loose());
    std::vector<ScenePhysics::Strike> blow;
    for (u32 i = 0; i < 7; ++i) blow.push_back({s.id, i, 1.0e6f, {}, 0.01f});
    s.follow.strike(blow);
    run(s.physics, s.follow, s.scene, 400);
    GIANT_CHECK(loose(s.follow, s.id, 0)->at.position.y > 0.9 && s.physics.stats().active == 0);
}

// --- Bending -------------------------------------------------------------------

namespace {

// A slab of `surface` 3 m long let into a wall at its left end, propped at its right on a post.
world::Kit propped(world::Surface surface, float bend = 1.0f) {
    world::Kit k;
    k.name = "propped";
    k.breakable = true;
    k.bend = bend;
    k.pieces.push_back(cube({-0.25, 2.5, 0.0}, {0.5f, 5.0f, 2.0f}));  // the wall
    k.pieces.push_back(cube({1.5, 3.0, 0.0}, {3.0f, 0.2f, 2.0f}));    // the slab: its end on the wall's face
    k.pieces.push_back(cube({2.8, 1.45, 0.0}, {0.2f, 2.9f, 0.2f}));   // the post under its far end
    for (world::KitPiece& p : k.pieces) p.material.surface = surface;
    return k;
}

float pitch(const PiecePose& p) { // how far its long way (x) points down, radians
    const Vec3 x = rotate(p.at.rotation, Vec3{1.0f, 0.0f, 0.0f});
    return std::asin(std::clamp(-x.y, -1.0f, 1.0f));
}

} // namespace

GIANT_TEST("bending: hinges hold two bodies stiffly, tear past what they stand, and go with their bodies") {
    JobSystem jobs(1);
    PhysicsWorld physics(jobs);
    BodyDesc wall;
    wall.parts.push_back({BoxShape{{0.5f, 0.5f, 0.5f}}, {}, {}, {}});
    wall.position = {0.0, 10.0, 0.0};
    const BodyId fixed = physics.add(wall);
    BodyDesc arm;
    arm.motion = Motion::dynamic;
    arm.parts.push_back({BoxShape{{1.0f, 0.1f, 0.4f}}, {}, {}, {}});
    arm.mass = 100.0f;
    arm.position = {1.5, 10.0, 0.0};
    const auto hinge_of = [&](BodyId b, float stiff) {
        HingeDesc d;
        d.a = fixed;
        d.b = b;
        d.at_a = {0.5f, -0.1f, 0.0f};
        d.at_b = {-1.0f, -0.1f, 0.0f};
        d.stiff = stiff;
        d.most = 3.0f;
        return d;
    };
    // (100 kg a metre out: 981 N m.) Stiffer than that it stays; a little slacker it swings down till that has stopped it.
    const BodyId held = physics.add(arm);
    const HingeId stays = physics.add_hinge(hinge_of(held, 1500.0f));
    GIANT_CHECK(stays != 0 && physics.hinged(held) && physics.hinges() == 1);
    for (int i = 0; i < 240; ++i) physics.step(1.0 / 60.0);
    GIANT_CHECK(std::fabs(physics.hinge(stays)->bent) < 0.02f);
    physics.remove(held);
    GIANT_CHECK(physics.hinge(stays)->is == HingeState::Is::parted && physics.hinges() == 0 && !physics.hinged(fixed));
    physics.remove_hinge(stays);
    GIANT_CHECK(!physics.hinge(stays));
    const BodyId sags = physics.add(arm);
    const HingeId half = physics.add_hinge(hinge_of(sags, 825.0f));
    GIANT_CHECK(half > stays);
    for (int i = 0; i < 600; ++i) physics.step(1.0 / 60.0);
    const HingeState s = *physics.hinge(half);
    std::printf("  0.84 as stiff as its weight: bent %.2f rad, worn %.2f, %.0f N\n", static_cast<double>(s.bent), static_cast<double>(s.worn), static_cast<double>(s.force));
    GIANT_CHECK(s.is == HingeState::Is::holds && std::fabs(s.bent) > 0.8f && std::fabs(s.bent) < 1.5f);
    GIANT_CHECK(std::fabs(s.force - 981.0f) < 200.0f);
    GIANT_CHECK(physics.stats().active == 0); // (it comes to rest, hanging)
    physics.remove_hinge(half); // asleep in the air: it falls
    for (int i = 0; i < 60; ++i) physics.step(1.0 / 60.0);
    GIANT_CHECK(physics.state(sags)->position.y < 7.0);
    // Too heavy for it: it tears at once. Bent too far: as it gets there.
    const BodyId heavy = physics.add(arm);
    HingeDesc weak = hinge_of(heavy, 10.0f);
    weak.holds = 200.0f;
    const HingeId tears = physics.add_hinge(weak);
    for (int i = 0; i < 5; ++i) physics.step(1.0 / 60.0);
    GIANT_CHECK(physics.hinge(tears)->is == HingeState::Is::torn);
    const BodyId brittle = physics.add(arm);
    HingeDesc snaps = hinge_of(brittle, 10.0f);
    snaps.most = 0.3f;
    const HingeId snap = physics.add_hinge(snaps);
    for (int i = 0; i < 60; ++i) physics.step(1.0 / 60.0);
    GIANT_CHECK(physics.hinge(snap)->is == HingeState::Is::torn && std::fabs(physics.hinge(snap)->bent) < 0.5f);
    // Nonsense is refused.
    HingeDesc bad = hinge_of(brittle, 10.0f);
    bad.axis_a = {};
    GIANT_CHECK(physics.add_hinge(bad) == 0);
    bad = hinge_of(brittle, std::numeric_limits<float>::quiet_NaN());
    GIANT_CHECK(physics.add_hinge(bad) == 0);
    bad = hinge_of(fixed, 1.0f);
    GIANT_CHECK(physics.add_hinge(bad) == 0);
    bad = hinge_of(999999, 1.0f);
    GIANT_CHECK(physics.add_hinge(bad) == 0);
    const HingeId last = physics.add_hinge(hinge_of(brittle, 1.0f));
    GIANT_CHECK(last != 0);
    physics.clear();
    GIANT_CHECK(!physics.hinge(last) && physics.hinges() == 0);
}

GIANT_TEST("bending: a slab with its post gone sags from the wall by its steel; brick falls clean off; a kit says how much") {
    struct Case {
        const char* name;
        world::Surface surface;
        float bend;
        bool hangs;
    };
    for (const Case& c : {Case{"concrete", world::Surface::concrete, 1.0f, true}, Case{"not said", world::Surface::standard, 1.0f, true}, Case{"steel", world::Surface::metal, 1.0f, true},
                          Case{"wood", world::Surface::wood, 1.0f, true}, Case{"brick", world::Surface::brick, 1.0f, false},
                          Case{"glass", world::Surface::glass, 1.0f, false}, Case{"concrete, bend 0", world::Surface::concrete, 0.0f, false}}) {
        Scene scene;
        ground(scene);
        scene.kits.push_back(propped(c.surface, c.bend));
        const EntityId id = place(scene, "propped", {0.0, 0.0, 0.0});
        JobSystem jobs(1);
        PhysicsWorld physics(jobs);
        ScenePhysicsSettings settings;
        settings.stress = false;
        ScenePhysics follow(physics, settings);
        run(physics, follow, scene, 2);
        // The slab comes loose with a shove no harder than its own weight gives it.
        const std::vector<ScenePhysics::Strike> knocks{{id, 2, 1.0e6f, {1.0f, 0.0f, 0.0f}, 20.0f}, {id, 1, 1.0e6f, {0.0f, -1.0f, 0.0f}, 0.2f}};
        GIANT_CHECK(follow.strike(knocks)[0] + follow.stats().loose_pieces >= 1);
        run(physics, follow, scene, 5);
        const u32 at_first = follow.stats().bends;
        run(physics, follow, scene, 600);
        const PiecePose* slab = loose(follow, id, 1);
        GIANT_CHECK(slab != nullptr);
        if (slab == nullptr) continue;
        std::printf("  %-17s bends %u then %u (torn %u), slab at %.2f m, down %.2f rad\n", c.name, at_first, follow.stats().bends,
                    follow.stats().bends_torn, slab->at.position.y, static_cast<double>(pitch(*slab)));
        GIANT_CHECK((at_first > 0) == c.hangs);
        if (c.hangs) GIANT_CHECK(follow.stats().bends == 1 && slab->at.position.y > 1.0 && pitch(*slab) > 0.3f && !slab->moving());
        else GIANT_CHECK(slab->at.position.y < 0.6);
        // What holds it goes: it falls, though it slept.
        follow.strike(std::vector<ScenePhysics::Strike>{{id, 0, 1.0e6f, {-1.0f, 0.0f, 0.0f}, 20.0f}});
        run(physics, follow, scene, 400);
        slab = loose(follow, id, 1);
        GIANT_CHECK(slab != nullptr && slab->at.position.y < 1.7);
        follow.reset_poses();
        GIANT_CHECK(physics.hinges() == 0 && follow.stats().bends_torn == 0);
    }
}

GIANT_TEST("bending: a kicked lamp post bends over and stays bent; kicked harder it comes off") {
    double lean[2] = {};
    u32 left[2] = {};
    for (int hard = 0; hard < 2; ++hard) {
        Scene scene;
        ground(scene);
        world::Kit post;
        post.name = "post";
        post.breakable = true;
        for (int i = 0; i < 6; ++i) {
            post.pieces.push_back(cube({0.0, 0.5 + i, 0.0}, {0.15f, 1.0f, 0.15f}));
            post.pieces.back().material.surface = world::Surface::metal;
        }
        scene.kits.push_back(post);
        const EntityId id = place(scene, "post", {0.0, 0.0, 0.0});
        JobSystem jobs(1);
        PhysicsWorld physics(jobs);
        ScenePhysics follow(physics);
        run(physics, follow, scene, 2);
        follow.strike(std::vector<ScenePhysics::Strike>{{id, 1, 1.0e6f, {1.0f, 0.0f, 0.0f}, hard ? 25.0f : 8.0f}});
        run(physics, follow, scene, 600);
        const PiecePose* top = loose(follow, id, 5);
        GIANT_CHECK(top != nullptr);
        if (top == nullptr) continue;
        lean[hard] = top->at.position.x;
        left[hard] = follow.stats().bends;
        std::printf("  kicked at %d m/s: top %.2f m over, %.2f m up; bends %u, torn %u\n", hard ? 25 : 8, top->at.position.x, top->at.position.y,
                    left[hard], follow.stats().bends_torn);
    }
    GIANT_CHECK(left[0] >= 1 && lean[0] > 0.3);
    GIANT_CHECK(left[1] < left[0] || left[1] == 0);
}

GIANT_TEST("bending: a building's collapse hangs some of its slabs, the same every run, and what it costs") {
    const auto played = [](float bend, bool told, world::Surface surface = world::Surface::concrete) {
        world::Kit k = tower_kit(8);
        for (world::KitPiece& p : k.pieces) p.material.surface = surface;
        k.bend = bend;
        Site s(std::move(k));
        s.out({0, 1, 2, 3, 6, 7});
        u32 most = 0;
        double worst = 0.0, all = 0.0;
        std::vector<DVec3> at;
        for (int i = 0; i < 900; ++i) {
            const auto t0 = std::chrono::steady_clock::now();
            run(s.physics, s.follow, s.scene, 1);
            const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
            worst = std::max(worst, ms);
            all += ms;
            most = std::max(most, s.follow.stats().bends);
        }
        double top = 0.0;
        for (const PiecePose& p : s.follow.piece_poses().at(s.id)) {
            at.push_back(p.at.position);
            if (!p.split) top = std::max(top, p.at.position.y);
        }
        const ScenePhysicsStats now = s.follow.stats();
        if (told) {
            std::printf("  bend %.0f: %zu of 96 down, %u bends at most, %u torn, %u left; top %.1f m, %u awake; %.2f ms a step, worst %.1f\n",
                        static_cast<double>(bend), at.size(), most, now.bends_torn, now.bends, top, s.physics.stats().active, all / 900.0, worst);
        }
        return std::pair{at, now.bends};
    };
    played(0.0f, true);
    const auto first = played(1.0f, true), second = played(1.0f, false);
    GIANT_CHECK(first == second);
    GIANT_CHECK(first.first.size() > 80);
    // One of steel comes down as well (nothing at its foot ties it up).
    const auto steel = played(1.0f, true, world::Surface::metal);
    GIANT_CHECK(steel == played(1.0f, false, world::Surface::metal));
    double top = 0.0;
    for (const DVec3& p : steel.first) top = std::max(top, p.y);
    GIANT_CHECK(top < 8.0);
}

GIANT_TEST("bending: a length of steel frame that falls crumples where it lands, still in one; one of concrete breaks up") {
    usize spread[2] = {};
    for (const world::Surface surface : {world::Surface::metal, world::Surface::concrete}) {
        // A tall pillar with a frame of girders held out on one bracket, 20 m up.
        world::Kit k;
        k.name = "crane";
        k.breakable = true;
        k.pieces.push_back(cube({0.0, 11.0, 0.0}, {2.0f, 22.0f, 2.0f}));
        k.pieces.push_back(cube({1.25, 21.5, 0.0}, {0.5f, 0.5f, 0.5f}));
        for (int i = 0; i < 12; ++i) k.pieces.push_back(cube({2.5 + 2.0 * i, 21.5, 0.0}, {2.0f, 0.4f, 0.4f}));
        for (world::KitPiece& p : k.pieces) p.material.surface = surface;
        Site s(std::move(k), all_loose());
        s.follow.strike(std::vector<ScenePhysics::Strike>{{s.id, 1, 1.0e6f, {0.0f, -1.0f, 0.0f}, 30.0f}});
        run(s.physics, s.follow, s.scene, 700);
        const ScenePhysicsStats now = s.follow.stats();
        std::printf("  %s: %zu down, %u bends, %u chunks, %u awake\n", world::to_string(surface), s.down(), now.bends, now.chunks, s.physics.stats().active);
        spread[surface == world::Surface::metal ? 0 : 1] = now.bends;
        GIANT_CHECK(s.physics.stats().active == 0);
        for (const PiecePose& p : s.follow.piece_poses().at(s.id)) GIANT_CHECK(p.at.position.y < 3.0 && p.at.position.y > -0.5);
    }
    GIANT_CHECK(spread[0] >= 2 && spread[1] == 0);
}

GIANT_TEST("bending: what hangs goes on hanging as the wall it hangs from is broken about it, and as it breaks itself") {
    // A wall of eight panels, a slab hung from the top middle one's face, a post under its end.
    world::Kit k;
    k.name = "ledge";
    k.breakable = true;
    for (int y = 0; y < 2; ++y) {
        for (int x = 0; x < 4; ++x) k.pieces.push_back(cube({-3.0 + 2.0 * x, 1.5 + 3.0 * y, 0.0}, {2.0f, 3.0f, 0.4f}));
    }
    k.pieces.push_back(cube({-1.0, 5.0, 1.7}, {1.8f, 0.2f, 3.0f})); // 8: on panel 5's face
    k.pieces.push_back(cube({-1.0, 2.45, 3.0}, {0.2f, 4.9f, 0.2f})); // 9: its post
    for (world::KitPiece& p : k.pieces) p.material.surface = world::Surface::concrete;
    Site s(std::move(k), all_loose());
    const auto knock = [&](u32 piece, Vec3 way, float speed) { s.follow.strike(std::vector<ScenePhysics::Strike>{{s.id, piece, 1.0e6f, way, speed}}); };
    knock(9, {0.0f, 0.0f, 1.0f}, 20.0f);
    knock(8, {0.0f, -1.0f, 0.0f}, 0.1f);
    run(s.physics, s.follow, s.scene, 400);
    GIANT_CHECK(s.follow.stats().bends == 1);
    const PiecePose hung = *loose(s.follow, s.id, 8);
    GIANT_CHECK(hung.at.position.y > 3.0);
    // The other panels go one by one (the standing body is made again each time): it stays as it is.
    for (const u32 i : {4u, 7u, 0u, 3u, 6u, 2u}) {
        knock(i, {0.0f, 0.0f, -1.0f}, 6.0f);
        GIANT_CHECK(s.physics.hinges() == 1); // (at once, on the new standing body; a panel struck out leaves a hole: it does not hang there)
        run(s.physics, s.follow, s.scene, 60);
        const PiecePose now = *loose(s.follow, s.id, 8);
        GIANT_CHECK(length(now.at.position - hung.at.position) < 0.3);
    }
    GIANT_CHECK(s.follow.stats().bends >= 1);
    // The panel under its own: the two come down with it, still joined or torn, and all comes to rest.
    knock(1, {0.0f, 0.0f, -1.0f}, 6.0f);
    run(s.physics, s.follow, s.scene, 900);
    GIANT_CHECK(loose(s.follow, s.id, 8)->at.position.y < 2.5);
    GIANT_CHECK(s.physics.stats().active == 0);
    // Moved by an edit: mended, nothing of them left.
    s.scene.modify(s.id)->transform.position = {5.0, 0.0, 0.0};
    run(s.physics, s.follow, s.scene, 3);
    GIANT_CHECK(s.physics.hinges() == 0 && s.follow.stats().broken_kits == 0);
}

GIANT_TEST("bending: hundreds of them at once are held to the most, cost little, and stopping lets every one go") {
    // 30 rows of 20 lamp posts, all knocked over at once.
    for (const u32 most : {512u, 40u, 0u}) {
        ScenePhysicsSettings how;
        how.max_bends = most;
        world::Kit post;
        post.name = "post";
        post.breakable = true;
        for (int i = 0; i < 4; ++i) {
            post.pieces.push_back(cube({0.0, 0.5 + i, 0.0}, {0.15f, 1.0f, 0.15f}));
            post.pieces.back().material.surface = world::Surface::metal;
        }
        Site s(post, how);
        std::vector<EntityId> ids;
        for (int i = 0; i < 600; ++i) ids.push_back(place(s.scene, "post", {-90.0 + 6.0 * (i % 30), 0.0, -60.0 + 6.0 * (i / 30)}));
        run(s.physics, s.follow, s.scene, 5);
        std::vector<ScenePhysics::Strike> all;
        for (const EntityId id : ids) all.push_back({id, 1, 1.0e6f, {1.0f, 0.0f, 0.3f}, 2.5f});
        const auto t0 = std::chrono::steady_clock::now();
        s.follow.strike(all);
        const double struck = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
        GIANT_CHECK(s.follow.stats().bends == std::min(most, 600u));
        std::vector<double> took;
        for (int i = 0; i < 500; ++i) {
            const auto t1 = std::chrono::steady_clock::now();
            run(s.physics, s.follow, s.scene, 1);
            took.push_back(std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t1).count());
        }
        const double worst = *std::max_element(took.begin(), took.end());
        std::printf("  at most %u: struck in %.1f ms, %u bends, %u torn, %u awake, a step %.2f ms at worst\n", most, struck, s.follow.stats().bends,
                    s.follow.stats().bends_torn, s.physics.stats().active, worst);
        GIANT_CHECK(s.physics.stats().active < 30);
        s.follow.reset_poses();
        GIANT_CHECK(s.physics.hinges() == 0);
        run(s.physics, s.follow, s.scene, 30);
        GIANT_CHECK(s.follow.stats().loose_pieces == 0);
    }
}

GIANT_TEST("bending: two pillars struck from under a frame house go out from under it, and it comes down, bending or not") {
    for (const float bend : {0.0f, 1.0f}) {
        world::Kit k;
        k.name = "frame";
        k.breakable = true;
        k.bend = bend;
        for (int s = 0; s < 3; ++s) { // (each storey: four pillars, then its floor in four parts)
            for (const double x : {-2.75, 2.75}) {
                for (const double z : {-2.75, 2.75}) k.pieces.push_back(cube({x, 3.0 * s + 1.35, z}, {0.5f, 2.7f, 0.5f}));
            }
            for (const double x : {-1.5, 1.5}) {
                for (const double z : {-1.5, 1.5}) k.pieces.push_back(cube({x, 3.0 * s + 2.85, z}, {3.0f, 0.3f, 3.0f}));
            }
        }
        for (world::KitPiece& p : k.pieces) p.material.surface = world::Surface::concrete;
        Site s(std::move(k));
        s.follow.strike(std::vector<ScenePhysics::Strike>{{s.id, 0, 1.0e6f, {-1.0f, 0.0f, 0.0f}, 8.0f}});
        run(s.physics, s.follow, s.scene, 120);
        // (Knocked out from under what still stands: it does not jam there.)
        GIANT_CHECK(loose(s.follow, s.id, 0)->at.position.x < -4.0);
        s.follow.strike(std::vector<ScenePhysics::Strike>{{s.id, 1, 1.0e6f, {-1.0f, 0.0f, 0.0f}, 8.0f}});
        run(s.physics, s.follow, s.scene, 900);
        const ScenePhysicsStats now = s.follow.stats();
        std::printf("  bend %.0f: %zu of 24 down, %u gave, %u bends, %u torn, %u awake\n", static_cast<double>(bend), s.down(), now.bonds_gave, now.bends,
                    now.bends_torn, s.physics.stats().active);
        GIANT_CHECK(s.down() > 18 && s.physics.stats().active == 0);
        for (const PiecePose& p : s.follow.piece_poses().at(s.id)) GIANT_CHECK(p.at.position.y < 3.5); // (too heavy for two pillars' steel)
    }
}
GIANT_TEST("bending: a hole blown in a big building's side is left ragged, slabs hanging round it") {
    u32 left[2] = {};
    for (const float bend : {0.0f, 1.0f}) {
        world::Kit k;
        k.name = "block";
        k.breakable = true;
        k.bend = bend;
        for (int s = 0; s < 5; ++s) {
            const double h = 3.2 * s;
            for (int i = 0; i <= 6; ++i) {
                for (int j = 0; j <= 6; ++j) k.pieces.push_back(cube({4.0 * i, h + 1.5, 4.0 * j}, {0.4f, 3.0f, 0.4f}));
            }
            for (int i = 0; i < 6; ++i) {
                for (const double at : {0.0, 24.0}) {
                    k.pieces.push_back(cube({4.0 * i + 2.0, h + 1.5, at}, {3.6f, 3.0f, 0.2f}));
                    k.pieces.push_back(cube({at, h + 1.5, 4.0 * i + 2.0}, {0.2f, 3.0f, 3.6f}));
                }
            }
            for (int i = 0; i < 6; ++i) {
                for (int j = 0; j < 6; ++j) k.pieces.push_back(cube({4.0 * i + 2.0, h + 3.1, 4.0 * j + 2.0}, {4.0f, 0.2f, 4.0f}));
            }
        }
        for (world::KitPiece& p : k.pieces) p.material.surface = world::Surface::concrete;
        Site s(std::move(k));
        s.follow.impact({0.0, 8.0, 12.0}, 5.0f, 30000.0f);
        run(s.physics, s.follow, s.scene, 1200);
        const ScenePhysicsStats now = s.follow.stats();
        left[bend > 0.0f ? 1 : 0] = now.bends;
        std::printf("  bend %.0f: %zu of 545 down, %u hanging, %u torn\n", static_cast<double>(bend), s.down(), now.bends, now.bends_torn);
        GIANT_CHECK(s.physics.stats().active == 0);
    }
    GIANT_CHECK(left[0] == 0 && left[1] >= 3);
}

namespace {

// The knock-out of `piece` at `speed` along `way`, and `steps` after it.
void knocked(Site& s, u32 piece, Vec3 way, float speed, int steps) {
    s.follow.strike(std::vector<ScenePhysics::Strike>{{s.id, piece, 1.0e6f, way, speed}});
    run(s.physics, s.follow, s.scene, steps);
}
world::Kit made_of(world::Kit k, world::Surface surface) {
    for (world::KitPiece& p : k.pieces) p.material.surface = surface;
    return k;
}

} // namespace

GIANT_TEST("bending: a tank on a steel post does not fly off with the post's knock; the post goes, it falls") {
    for (const float bend : {0.0f, 1.0f}) {
        world::Kit k;
        k.name = "tank";
        k.breakable = true;
        k.bend = bend;
        for (int i = 0; i < 4; ++i) k.pieces.push_back(cube({0.0, 0.75 + 1.5 * i, 0.0}, {0.4f, 1.5f, 0.4f}));
        for (world::KitPiece& p : k.pieces) p.material.surface = world::Surface::metal;
        k.pieces.push_back(cube({0.0, 8.0, 0.0}, {4.0f, 4.0f, 4.0f}));
        k.pieces.back().material.surface = world::Surface::concrete;
        Site s(std::move(k), all_loose());
        const double from = 8.0;
        knocked(s, 1, {1.0f, 0.0f, 0.0f}, 11.0f, 1);
        double fastest = 0.0, was = 0.0;
        for (int i = 0; i < 40; ++i) {
            run(s.physics, s.follow, s.scene, 1);
            const double x = loose(s.follow, s.id, 4)->at.position.x;
            fastest = std::max(fastest, (x - was) * 60.0);
            was = x;
        }
        run(s.physics, s.follow, s.scene, 600);
        const DVec3 at = loose(s.follow, s.id, 4)->at.position;
        std::printf("  bend %.0f: the tank at %.2f m/s along at most, ends %.2f m off, %.2f m up\n", static_cast<double>(bend), fastest, at.x, at.y);
        GIANT_CHECK(fastest < 0.6);
        GIANT_CHECK(at.y < from - 1.5);
    }
}

GIANT_TEST("bending: a panel struck out of a wall leaves a hole, of steel and wood too, however gently") {
    for (const world::Surface surface : {world::Surface::metal, world::Surface::wood, world::Surface::concrete, world::Surface::drywall}) {
        for (const float speed : {0.3f, 1.5f, 4.0f}) {
            for (const u32 storey : {0u, 1u}) {
                Site s(made_of(tower_kit(3), surface), all_loose());
                const u32 piece = storey * 12;
                knocked(s, piece, {0.0f, 0.0f, 1.0f}, speed, 1);
                GIANT_CHECK(s.follow.stats().bends == 0);
                run(s.physics, s.follow, s.scene, 400);
                // Out of the way: over a third of its height gone, or lying.
                const PiecePose* p = loose(s.follow, s.id, piece);
                const double hole = 1.5 + 3.2 * storey;
                const Vec3 up = rotate(p->at.rotation, Vec3{0.0f, 1.0f, 0.0f});
                const bool open = p->at.position.y < hole - 1.0 || std::fabs(up.y) < 0.5f || std::fabs(p->at.position.z - 3.9) > 0.5;
                if (!open) std::printf("  %s at %.1f m/s, storey %u: at %.2f %.2f\n", world::to_string(surface), static_cast<double>(speed), storey, p->at.position.y, p->at.position.z);
                GIANT_CHECK(open);
            }
        }
    }
}

GIANT_TEST("bending: glass in a concrete wall comes clean out; a slab let into two walls hangs from one; a pre-cut one hangs whole") {
    {
        world::Kit k = propped(world::Surface::concrete);
        k.pieces[1].material.surface = world::Surface::glass;
        Site s(std::move(k), all_loose());
        s.follow.strike(std::vector<ScenePhysics::Strike>{{s.id, 2, 1.0e6f, {1.0f, 0.0f, 0.0f}, 15.0f}, {s.id, 1, 1.0e6f, {0.0f, -1.0f, 0.0f}, 0.1f}});
        GIANT_CHECK(s.follow.stats().bends == 0);
    }
    {
        world::Kit k = propped(world::Surface::concrete);
        k.pieces[2] = cube({3.35, 2.5, 0.0}, {0.7f, 5.0f, 1.8f}); // (a second wall where the post was, its seam smaller)
        k.pieces[2].material.surface = world::Surface::concrete;
        Site s(std::move(k), all_loose());
        knocked(s, 1, {0.0f, -1.0f, 0.0f}, 0.1f, 1);
        GIANT_CHECK(s.follow.stats().bends == 1);
    }
    {
        world::Kit k = propped(world::Surface::concrete);
        for (const double x : {0.75, 2.25}) { // the slab in two halves, a level down
            k.pieces.push_back(cube({x, 3.0, 0.0}, {1.5f, 0.2f, 2.0f}));
            k.pieces.back().material.surface = world::Surface::concrete;
            k.pieces.back().parent = 1;
        }
        k.pieces.push_back(cube({3.5, 3.0, 0.0}, {1.0f, 0.2f, 1.0f})); // (what the post holds as well)
        k.pieces.back().material.surface = world::Surface::concrete;
        Site s(std::move(k));
        s.follow.strike(std::vector<ScenePhysics::Strike>{{s.id, 1, 1.0e6f, {0.0f, -1.0f, 0.0f}, 0.1f}});
        run(s.physics, s.follow, s.scene, 30);
        GIANT_CHECK(loose(s.follow, s.id, 3) != nullptr && loose(s.follow, s.id, 4) != nullptr); // (struck, it breaks up as it always did)
    }
    { // A steel post's length cut into four comes apart as they, with something on it or not.
        for (const bool topped : {false, true}) {
            world::Kit k;
            k.name = "cut";
            k.breakable = true;
            k.pieces.push_back(cube({0.0, 0.5, 0.0}, {0.3f, 1.0f, 0.3f}));
            k.pieces.push_back(cube({0.0, 1.5, 0.0}, {0.3f, 1.0f, 0.3f}));
            for (int i = 0; i < 4; ++i) {
                k.pieces.push_back(cube({0.0, 1.125 + 0.25 * i, 0.0}, {0.3f, 0.25f, 0.3f}));
                k.pieces.back().parent = 1;
            }
            if (topped) k.pieces.push_back(cube({0.0, 2.5, 0.0}, {0.3f, 1.0f, 0.3f}));
            Site s(made_of(std::move(k), world::Surface::metal), all_loose());
            knocked(s, 1, {1.0f, 0.0f, 0.0f}, 3.0f, 1);
            GIANT_CHECK(loose(s.follow, s.id, 1)->split && loose(s.follow, s.id, 2) != nullptr);
        }
    }
}

GIANT_TEST("bending: how much, by the kit: stiffer sags less, weaker tears; harder struck comes off") {
    double down[3] = {};
    const float bends[3] = {0.7f, 1.0f, 3.0f};
    for (int i = 0; i < 3; ++i) {
        Site s(propped(world::Surface::metal, bends[i]), all_loose());
        s.follow.strike(std::vector<ScenePhysics::Strike>{{s.id, 2, 1.0e6f, {1.0f, 0.0f, 0.0f}, 15.0f}, {s.id, 1, 1.0e6f, {0.0f, -1.0f, 0.0f}, 0.1f}});
        run(s.physics, s.follow, s.scene, 400);
        GIANT_CHECK(s.follow.stats().bends == 1);
        down[i] = static_cast<double>(pitch(*loose(s.follow, s.id, 1)));
    }
    std::printf("  bend 0.7, 1, 3: down %.2f, %.2f, %.2f rad\n", down[0], down[1], down[2]);
    GIANT_CHECK(down[0] > down[1] + 0.1 && down[1] > down[2] + 0.1);
    for (const float speed : {0.5f, 6.0f}) {
        Site s(propped(world::Surface::concrete), all_loose());
        s.follow.strike(std::vector<ScenePhysics::Strike>{{s.id, 2, 1.0e6f, {1.0f, 0.0f, 0.0f}, 15.0f}, {s.id, 1, 1.0e6f, {0.0f, -1.0f, 0.0f}, speed}});
        GIANT_CHECK(s.follow.stats().bends == (speed < 1.0f ? 1u : 0u));
    }
    // Too heavy for its seam: a slab three times as thick on a hand's breadth of concrete.
    world::Kit k = propped(world::Surface::concrete, 0.05f);
    Site s(std::move(k), all_loose());
    s.follow.strike(std::vector<ScenePhysics::Strike>{{s.id, 2, 1.0e6f, {1.0f, 0.0f, 0.0f}, 15.0f}, {s.id, 1, 1.0e6f, {0.0f, -1.0f, 0.0f}, 0.1f}});
    GIANT_CHECK(s.follow.stats().bends == 0);
}

GIANT_TEST("bending: what a save has hanging comes down once what it hung from goes") {
    Site s(propped(world::Surface::concrete), all_loose());
    s.follow.strike(std::vector<ScenePhysics::Strike>{{s.id, 2, 1.0e6f, {1.0f, 0.0f, 0.0f}, 15.0f}, {s.id, 1, 1.0e6f, {0.0f, -1.0f, 0.0f}, 0.1f}});
    run(s.physics, s.follow, s.scene, 400);
    GIANT_CHECK(s.follow.stats().bends == 1);
    JobSystem jobs(2);
    PhysicsWorld physics(jobs);
    ScenePhysics follow(physics, all_loose());
    Scene scene = s.scene;
    world::CellDamage cell;
    cell.kits = s.follow.damage();
    scene.set_damage(world::cell_of(cell.kits[0].position), cell);
    run(physics, follow, scene, 5);
    const PiecePose* slab = loose(follow, s.id, 1);
    GIANT_CHECK(slab != nullptr && slab->at.position.y > 1.0 && follow.stats().kept_pieces == 2);
    follow.strike(std::vector<ScenePhysics::Strike>{{s.id, 0, 1.0e6f, {-1.0f, 0.0f, 0.0f}, 5.0f}});
    run(physics, follow, scene, 300);
    slab = loose(follow, s.id, 1);
    GIANT_CHECK(slab != nullptr && slab->at.position.y < 0.6);
    // Stopped, it is as the save has it again.
    follow.reset_poses();
    run(physics, follow, scene, 3);
    GIANT_CHECK(loose(follow, s.id, 1)->at.position.y > 1.0 && follow.stats().kept_pieces == 2);
}

GIANT_TEST("breakage: what a save has lying is stood on, holds what falls on it, and is struck, shot and blown about as it was") {
    // A row of slabs: all down but the one at the end, lying flat where the save has them.
    world::Kit k;
    k.name = "row";
    k.breakable = true;
    for (int i = 0; i < 4; ++i) k.pieces.push_back(cube({3.0 * i, 1.0, 0.0}, {1.6f, 2.0f, 0.4f}));
    const auto flat = [](int i) {
        world::KeptPiece p;
        p.piece = static_cast<u32>(i);
        p.position = {3.0 * i, 0.201, 4.0};
        p.rotation = normalize(Quat{0.70710678f, 0.0f, 0.0f, 0.70710678f});
        p.scale = {1.6f, 2.0f, 0.4f};
        return p;
    };
    const auto wrecked = [&](Site& s) {
        world::KeptKit damage;
        damage.entity = s.id;
        damage.kit = "row";
        for (int i = 0; i < 3; ++i) damage.pieces.push_back(flat(i));
        world::CellDamage cell;
        cell.kits.push_back(damage);
        s.scene.set_damage(world::cell_of(DVec3{0.0, 0.0, 0.0}), cell);
        run(s.physics, s.follow, s.scene, 5);
        GIANT_CHECK(s.follow.stats().kept_pieces == 3 && s.follow.stats().loose_pieces == 0);
    };
    const auto top = [](Site& s, double x) {
        const auto hit = s.physics.raycast({x, 5.0, 4.0}, {0.0f, -1.0f, 0.0f}, 10.0);
        return hit ? hit->point.y : -1.0;
    };
    const world::Kit made = made_of(std::move(k), world::Surface::concrete);
    {
        Site s(made, all_loose());
        wrecked(s);
        // One body for all of them, and which is which is told.
        for (int i = 0; i < 3; ++i) GIANT_CHECK(std::fabs(top(s, 3.0 * i) - 0.4) < 0.02);
        const auto hit = s.physics.raycast({3.0, 5.0, 4.0}, {0.0f, -1.0f, 0.0f}, 10.0);
        const ScenePhysics::Owner on = s.follow.owner_of(hit->body, hit->part);
        GIANT_CHECK(on.entity == s.id && on.piece == std::optional<u32>(1));
        // Something light laid on it leaves it; something heavy dropped on it finds it loose.
        BodyDesc box;
        box.motion = Motion::dynamic;
        box.position = {0.0, 0.56, 4.0};
        box.mass = 5.0f;
        box.parts.push_back({BoxShape{{0.15f, 0.15f, 0.15f}}, {}, {}, {}});
        const BodyId light = s.physics.add(box);
        run(s.physics, s.follow, s.scene, 60);
        GIANT_CHECK(s.follow.stats().kept_pieces == 3 && std::fabs(s.physics.state(light)->position.y - 0.55) < 0.03);
        box.position = {3.0, 4.0, 4.0};
        box.mass = 3000.0f;
        const BodyId heavy = s.physics.add(box);
        run(s.physics, s.follow, s.scene, 240);
        GIANT_CHECK(s.follow.stats().kept_pieces == 2 && s.follow.stats().loose_pieces == 1); // (that one alone)
        GIANT_CHECK(s.physics.state(heavy)->position.y > 0.4 && std::fabs(top(s, 6.0) - 0.4) < 0.05);
    }
    {
        // Blown away; put back as the save has it once stopped, and solid there again.
        Site s(made, all_loose());
        wrecked(s);
        GIANT_CHECK(s.follow.throw_loose({3.0, 0.0, 2.5}, 4.0f, 20000.0f) > 0);
        run(s.physics, s.follow, s.scene, 120);
        GIANT_CHECK(length(loose(s.follow, s.id, 1)->at.position - DVec3{3.0, 0.2, 4.0}) > 0.5);
        s.follow.reset_poses();
        run(s.physics, s.follow, s.scene, 3);
        GIANT_CHECK(s.follow.stats().kept_pieces == 3 && std::fabs(top(s, 3.0) - 0.4) < 0.02);
        // Burnt through, one goes and the others lie on; its placement gone, nothing of it is left.
        GIANT_CHECK(!s.follow.crumbled(s.id, 1));
        const std::pair<EntityId, u32> burnt{s.id, 1};
        GIANT_CHECK(s.follow.give_way(std::span(&burnt, 1)) == 1 && s.follow.crumbled(s.id, 1));
        GIANT_CHECK(top(s, 3.0) < 0.05 && top(s, 0.0) > 0.35);
        s.follow.reset_poses();
        const usize before = s.physics.size();
        GIANT_CHECK(s.scene.remove(s.id));
        run(s.physics, s.follow, s.scene, 3);
        GIANT_CHECK(s.physics.size() == before - 2 && s.follow.stats().kept_pieces == 0);
    }
    {
        // Pushed at speed, something heavy goes on through what lies in its way.
        Site s(made, all_loose());
        wrecked(s);
        BodyDesc car;
        car.motion = Motion::dynamic;
        car.position = {-6.0, 0.75, 4.0};
        car.mass = 1500.0f;
        car.linear_velocity = {25.0f, 0.0f, 0.0f};
        car.parts.push_back({BoxShape{{2.0f, 0.7f, 0.9f}}, {}, {}, {}});
        const BodyId body = s.physics.add(car);
        run(s.physics, s.follow, s.scene, 90);
        std::printf("  a car at 25 m/s came to %.1f m, through slabs at 0 m on\n", s.physics.state(body)->position.x);
        GIANT_CHECK(s.physics.state(body)->position.x > 1.0 && s.follow.stats().kept_pieces < 3);
    }
}

GIANT_TEST("breakage: what lies under a blow leaves room for what it breaks, and what lay on it does not hang in the air") {
    const auto keep = [](Site& s, world::EntityId id, const char* kit, const std::vector<DVec3>& at, const std::vector<Vec3>& size) {
        world::KeptKit damage;
        damage.entity = id;
        damage.kit = kit;
        for (usize i = 0; i < at.size(); ++i) {
            world::KeptPiece p;
            p.piece = static_cast<u32>(i);
            p.position = at[i];
            p.scale = size[i];
            damage.pieces.push_back(p);
        }
        world::CellDamage cell;
        cell.kits.push_back(damage);
        s.scene.set_damage(world::cell_of(DVec3{0.0, 0.0, 0.0}), cell);
        run(s.physics, s.follow, s.scene, 5);
        GIANT_CHECK(s.follow.stats().kept_pieces == at.size());
    };
    {
        // A heap of sixty blocks lying by a wall of twenty; room for forty.
        world::Kit heap;
        heap.name = "heap";
        heap.breakable = true;
        std::vector<DVec3> at;
        std::vector<Vec3> size;
        for (int i = 0; i < 60; ++i) {
            heap.pieces.push_back(cube({0.6 * (i % 10), 0.25 + 0.5 * (i / 30), 0.6 * (i / 10 % 3)}, {0.5f, 0.5f, 0.5f}));
            at.push_back(heap.pieces.back().transform.position);
            size.push_back({0.5f, 0.5f, 0.5f});
        }
        ScenePhysicsSettings how = all_loose();
        how.max_loose = 40;
        Site s(made_of(std::move(heap), world::Surface::concrete), how);
        world::Kit wall;
        wall.name = "wall";
        wall.breakable = true;
        for (int i = 0; i < 20; ++i) wall.pieces.push_back(cube({0.6 * (i % 10), 0.25 + 0.5 * (i / 10), 0.0}, {0.6f, 0.5f, 0.3f}));
        s.scene.kits.push_back(made_of(std::move(wall), world::Surface::brick));
        Entity e;
        e.shape = world::Shape::kit;
        e.kit = "wall";
        e.transform.position = {0.0, 0.0, 3.0};
        const EntityId other = s.scene.add(e);
        keep(s, s.id, "heap", at, size);
        (void)s.follow.throw_loose({2.7, 0.3, 2.2}, 6.0f, 6000.0f);
        GIANT_CHECK(s.follow.impact({2.7, 0.3, 2.2}, 6.0f, 6.0e5f) == 20);
        u32 falling = 0;
        for (u32 i = 0; i < 20; ++i) falling += s.follow.crumbled(other, i) ? 0u : 1u;
        const ScenePhysicsStats after = s.follow.stats();
        std::printf("  of the wall's 20, %u fall as bodies; of the heap's 60, %u loose, %u lie on\n", falling, after.loose_pieces - falling, after.kept_pieces);
        GIANT_CHECK(falling >= 10 && after.loose_pieces <= 40 && after.loose_pieces - falling > 10);
        run(s.physics, s.follow, s.scene, 400);
        GIANT_CHECK(s.follow.stats().loose_pieces + s.follow.stats().rubble + s.follow.stats().kept_pieces == 80);
    }
    {
        // A slab with a big block and four bricks on it: the slab blown from under them, none stays up there.
        world::Kit pile;
        pile.name = "pile";
        pile.breakable = true;
        std::vector<DVec3> at{{0.0, 0.5, 0.0}, {0.0, 1.3, 0.0}};
        std::vector<Vec3> size{{2.0f, 1.0f, 2.0f}, {0.6f, 0.6f, 0.6f}};
        for (int i = 0; i < 4; ++i) {
            at.push_back({i % 2 == 0 ? -0.7 : 0.7, 1.05, i < 2 ? -0.7 : 0.7});
            size.push_back({0.2f, 0.1f, 0.1f});
        }
        for (usize i = 0; i < at.size(); ++i) pile.pieces.push_back(cube(at[i], size[i]));
        Site s(made_of(std::move(pile), world::Surface::concrete), all_loose());
        keep(s, s.id, "pile", at, size);
        GIANT_CHECK(s.follow.throw_loose({-1.6, 0.1, 0.0}, 2.5f, 60000.0f) > 0);
        run(s.physics, s.follow, s.scene, 400);
        for (u32 i = 1; i < 6; ++i) {
            const DVec3 now = loose(s.follow, s.id, i)->at.position;
            GIANT_CHECK(now.y < 0.65 || (i == 1 && now.y < 1.4));
        }
        GIANT_CHECK(s.follow.stats().kept_pieces == 0);
    }
}

GIANT_TEST("breakage: what lay on something that goes comes down: burnt far off, with no room for bodies, off a neighbour's roof") {
    const auto kept = [](Site& s, world::EntityId id, const char* kit, const DVec3& place, const std::vector<world::KeptPiece>& pieces) {
        world::KeptKit damage;
        damage.entity = id;
        damage.kit = kit;
        damage.position = place;
        damage.pieces = pieces;
        world::CellDamage cell;
        cell.kits.push_back(damage);
        s.scene.set_damage(world::cell_of(place), cell);
        run(s.physics, s.follow, s.scene, 5);
        GIANT_CHECK(s.follow.stats().kept_pieces == pieces.size());
    };
    const auto lies = [](u32 i, const DVec3& at, const Vec3& size) {
        world::KeptPiece p;
        p.piece = i;
        p.position = at;
        p.scale = size;
        return p;
    };
    {
        // Two slabs lying about, a crate asleep on one: burnt from under it, out of sight too.
        world::Kit k;
        k.name = "slabs";
        k.breakable = true;
        for (int i = 0; i < 4; ++i) k.pieces.push_back(cube({4.0 * i, 0.5, 0.0}, {2.0f, 1.0f, 2.0f}));
        for (const double off : {0.0, 900.0}) {
            Site s(made_of(k, world::Surface::concrete), all_loose());
            kept(s, s.id, "slabs", {}, {lies(0, {0.0, 0.5, 10.0}, {2.0f, 1.0f, 2.0f}), lies(1, {20.0, 0.5, 10.0}, {2.0f, 1.0f, 2.0f})});
            Entity e;
            e.shape = world::Shape::cube;
            e.body = world::BodyKind::dynamic;
            e.mass = 50.0f;
            e.transform.position = {0.0, 1.6, 10.0};
            const EntityId crate = s.scene.add(e);
            run(s.physics, s.follow, s.scene, 200);
            GIANT_CHECK(std::fabs(s.follow.body_at(crate)->position.y - 1.5) < 0.05 && s.physics.stats().active == 0);
            s.follow.set_camera(DVec3{off, 2.0, 0.0});
            const std::pair<EntityId, u32> burnt[] = {{s.id, 0}};
            GIANT_CHECK(s.follow.give_way(burnt) == 1 && s.follow.crumbled(s.id, 0));
            run(s.physics, s.follow, s.scene, 120);
            GIANT_CHECK(s.follow.body_at(crate)->position.y < 0.6);
        }
    }
    for (const u32 cap : {4096u, 40u}) {
        // Sixty blocks a save has on a floor whose posts are struck out.
        world::Kit k;
        k.name = "hall";
        k.breakable = true;
        for (int i = 0; i < 4; ++i) k.pieces.push_back(cube({i % 2 * 8.0, 2.0, i / 2 * 8.0}, {1.0f, 4.0f, 1.0f}));
        for (int i = 0; i < 100; ++i) k.pieces.push_back(cube({-0.5 + i % 10, 4.1, -0.5 + i / 10}, {1.0f, 0.2f, 1.0f}));
        for (int i = 0; i < 60; ++i) k.pieces.push_back(cube({30.0 + 2 * (i % 10), 0.5, 2.0 * (i / 10)}, {0.8f, 0.8f, 0.8f}));
        ScenePhysicsSettings how = all_loose();
        how.max_loose = cap;
        Site s(made_of(std::move(k), world::Surface::concrete), how);
        std::vector<world::KeptPiece> on;
        for (int i = 0; i < 60; ++i) on.push_back(lies(104 + static_cast<u32>(i), {1.0 * (i % 8), 4.6, 1.0 * (i / 8)}, {0.8f, 0.8f, 0.8f}));
        kept(s, s.id, "hall", {}, on);
        std::vector<ScenePhysics::Strike> posts;
        for (u32 i = 0; i < 4; ++i) posts.push_back({s.id, i, 1.0e7f, {0.0f, 0.0f, 1.0f}, 3.0f});
        (void)s.follow.strike(posts);
        run(s.physics, s.follow, s.scene, 400);
        for (u32 i = 104; i < 164; ++i) GIANT_CHECK(loose(s.follow, s.id, i)->at.position.y < 4.0);
    }
    {
        // A slab of one house on the roof of another: that one's posts gone, both come down.
        world::Kit k;
        k.name = "shed";
        k.breakable = true;
        for (int i = 0; i < 4; ++i) k.pieces.push_back(cube({i % 2 * 4.0, 2.0, i / 2 * 4.0}, {1.0f, 4.0f, 1.0f}));
        k.pieces.push_back(cube({2.0, 4.1, 2.0}, {5.0f, 0.2f, 5.0f}));
        Site s(made_of(std::move(k), world::Surface::concrete), all_loose());
        Entity e;
        e.shape = world::Shape::kit;
        e.kit = "shed";
        e.transform.position = {12.0, 0.0, 0.0};
        const EntityId other = s.scene.add(e);
        kept(s, other, "shed", {12.0, 0.0, 0.0}, {lies(4, {2.0, 4.3, 2.0}, {5.0f, 0.2f, 5.0f})});
        std::vector<ScenePhysics::Strike> posts;
        for (u32 i = 0; i < 4; ++i) posts.push_back({s.id, i, 1.0e7f, {0.0f, 0.0f, 1.0f}, 3.0f});
        (void)s.follow.strike(posts);
        run(s.physics, s.follow, s.scene, 400);
        GIANT_CHECK(loose(s.follow, other, 4)->at.position.y < 3.0);
    }
}

GIANT_TEST("breakage: loose pieces that make way for others lie as solid as before, and come loose again when they are touched") {
    world::Kit k;
    k.name = "row";
    k.breakable = true;
    for (int i = 0; i < 4; ++i) k.pieces.push_back(cube({3.0 * i, 1.0, 0.0}, {1.6f, 2.0f, 0.4f}));
    ScenePhysicsSettings how = all_loose();
    how.max_loose = 3;
    Site s(made_of(std::move(k), world::Surface::concrete), how);
    Entity again = *s.scene.find(s.id);
    again.id = 0;
    again.transform.position = {0.0, 0.0, 40.0};
    const EntityId other = s.scene.add(again);
    run(s.physics, s.follow, s.scene, 5);
    std::vector<ScenePhysics::Strike> blows;
    for (u32 i = 0; i < 3; ++i) blows.push_back({s.id, i, 1.0e6f, {0.0f, 0.0f, 1.0f}, 3.0f});
    s.follow.strike(blows);
    run(s.physics, s.follow, s.scene, 400);
    GIANT_CHECK(s.follow.stats().loose_pieces == 3 && s.follow.stats().rubble == 0);
    const auto over = [&](u32 i) { // how high it is solid where a piece lies
        const DVec3 at = loose(s.follow, s.id, i)->at.position;
        const auto hit = s.physics.raycast({at.x, 5.0, at.z}, {0.0f, -1.0f, 0.0f}, 10.0);
        return hit && s.follow.owner_of(hit->body, hit->part).piece == std::optional<u32>(i) ? hit->point.y : -1.0;
    };
    double had[3];
    for (u32 i = 0; i < 3; ++i) had[i] = over(i);
    // Three of another fall: these give up their bodies for them.
    for (ScenePhysics::Strike& b : blows) b.entity = other;
    s.follow.strike(blows);
    run(s.physics, s.follow, s.scene, 3);
    GIANT_CHECK(s.follow.stats().loose_pieces == 3 && s.follow.stats().rubble == 3);
    for (u32 i = 0; i < 3; ++i) GIANT_CHECK(had[i] > 0.3 && std::fabs(over(i) - had[i]) < 0.03);
    // Blown about once those lie still: they are loose again, and those lie solid in turn.
    run(s.physics, s.follow, s.scene, 400);
    const DVec3 was = loose(s.follow, s.id, 1)->at.position;
    GIANT_CHECK(s.follow.throw_loose(was + DVec3{0.0, -0.2, -1.5}, 4.0f, 20000.0f) > 0);
    run(s.physics, s.follow, s.scene, 120);
    GIANT_CHECK(length(loose(s.follow, s.id, 1)->at.position - was) > 0.5);
    GIANT_CHECK(s.follow.stats().loose_pieces == 3 && s.follow.stats().rubble == 3);
    // Whole again: nothing of them is left behind.
    s.follow.reset_poses();
    run(s.physics, s.follow, s.scene, 3);
    GIANT_CHECK(s.follow.stats().loose_pieces == 0 && s.follow.stats().rubble == 0 && s.follow.stats().broken_kits == 0);
    const auto clear = s.physics.raycast({was.x, 5.0, was.z}, {0.0f, -1.0f, 0.0f}, 10.0);
    GIANT_CHECK(clear && clear->point.y < 0.05);
}

GIANT_TEST("bending: slabs torn off together hang each by one hinge, some of them; the rest go with the beam") {
    world::Kit k;
    k.name = "balcony";
    k.breakable = true;
    k.pieces.push_back(cube({-0.25, 3.0, 9.0}, {0.5f, 6.0f, 20.0f})); // the wall
    k.pieces.push_back(cube({3.0, 2.7, 9.0}, {0.4f, 0.4f, 20.0f}));   // the beam under their far ends
    k.pieces.push_back(cube({3.0, 1.25, 9.0}, {0.4f, 2.5f, 0.4f}));   // its post
    for (int i = 0; i < 10; ++i) k.pieces.push_back(cube({1.6, 3.0, 2.0 * i}, {3.2f, 0.2f, 2.0f}));
    Site s(made_of(std::move(k), world::Surface::concrete));
    knocked(s, 2, {1.0f, 0.0f, 0.0f}, 15.0f, 1);
    run(s.physics, s.follow, s.scene, 600);
    const u32 bends = s.follow.stats().bends;
    u32 hanging = 0, down = 0;
    for (u32 i = 3; i < 13; ++i) {
        const PiecePose* p = loose(s.follow, s.id, i);
        if (p != nullptr) ++(p->at.position.y > 1.0 ? hanging : down);
    }
    std::printf("  %u hinges, %u of 10 slabs hang, %u down\n", bends, hanging, down);
    GIANT_CHECK(bends > 2 && bends < 10 && hanging >= bends);
}

GIANT_TEST("bending: what is struck hangs from what stands, not what it carried from it; what hung straight down falls") {
    {
        world::Kit k;
        k.name = "line";
        k.breakable = true;
        k.pieces.push_back(cube({-0.25, 2.5, 0.0}, {0.5f, 5.0f, 2.0f}));
        k.pieces.push_back(cube({0.75, 3.0, 0.0}, {1.5f, 0.2f, 2.0f}));
        k.pieces.push_back(cube({2.25, 3.0, 0.0}, {1.5f, 0.2f, 2.0f}));
        Site s(made_of(std::move(k), world::Surface::metal), all_loose());
        knocked(s, 1, {0.0f, -1.0f, 0.0f}, 0.2f, 1);
        GIANT_CHECK(s.follow.stats().bends == 1);
    }
    {
        world::Kit k;
        k.name = "sign";
        k.breakable = true;
        k.pieces.push_back(cube({-2.0, 2.0, 0.0}, {0.4f, 4.0f, 0.4f}));
        k.pieces.push_back(cube({2.0, 2.0, 0.0}, {0.4f, 4.0f, 0.4f}));
        k.pieces.push_back(cube({0.0, 4.2, 0.0}, {4.4f, 0.4f, 0.4f}));
        k.pieces.push_back(cube({0.0, 3.25, 0.0}, {2.0f, 1.5f, 0.2f})); // under the beam
        Site s(made_of(std::move(k), world::Surface::metal), all_loose());
        knocked(s, 3, {0.0f, 0.0f, 1.0f}, 0.3f, 1);
        GIANT_CHECK(s.follow.stats().bends == 0);
        run(s.physics, s.follow, s.scene, 300);
        GIANT_CHECK(loose(s.follow, s.id, 3)->at.position.y < 1.0);
    }
}

GIANT_TEST("bending: a struck steel post and the little it carries go no faster than its blow would have them") {
    world::Kit k;
    k.name = "sign post";
    k.breakable = true;
    for (int i = 0; i < 4; ++i) k.pieces.push_back(cube({0.0, 0.75 + 1.5 * i, 0.0}, {0.4f, 1.5f, 0.4f}));
    k.pieces.push_back(cube({0.0, 6.6, 0.0}, {1.2f, 1.2f, 1.3f}));
    Site s(made_of(std::move(k), world::Surface::metal), all_loose());
    knocked(s, 1, {1.0f, 0.0f, 0.0f}, 10.0f, 1);
    double was[5] = {}, fastest = 0.0;
    for (int step = 0; step < 4; ++step) {
        for (u32 i = 1; i < 5; ++i) {
            const double x = loose(s.follow, s.id, i)->at.position.x;
            if (step > 0) fastest = std::max(fastest, (x - was[i]) * 60.0);
            was[i] = x;
        }
        run(s.physics, s.follow, s.scene, 1);
    }
    std::printf("  struck at 10 m/s: %.2f m/s at most\n", fastest);
    GIANT_CHECK(fastest > 0.5 && fastest < 4.5); // (11 times its weight: a third of the speed, and its fall)
}

GIANT_TEST("bending: what hangs is not laid to rest to make room for more") {
    world::Kit k = propped(world::Surface::concrete);
    for (int i = 0; i < 6; ++i) {
        k.pieces.push_back(cube({20.0 + 3.0 * i, 0.5, 0.0}, {1.0f, 1.0f, 1.0f}));
        k.pieces.back().material.surface = world::Surface::concrete;
    }
    ScenePhysicsSettings few = all_loose();
    few.max_loose = 3;
    Site s(std::move(k), few);
    s.follow.strike(std::vector<ScenePhysics::Strike>{{s.id, 2, 1.0e6f, {1.0f, 0.0f, 0.0f}, 15.0f}, {s.id, 1, 1.0e6f, {0.0f, -1.0f, 0.0f}, 0.1f}});
    run(s.physics, s.follow, s.scene, 400);
    for (u32 i = 3; i < 9; ++i) {
        knocked(s, i, {1.0f, 0.0f, 0.0f}, 0.5f, 200);
        GIANT_CHECK(s.follow.stats().bends == 1);
    }
}

GIANT_TEST("a blow on the wall of a sealed room opens a way out through it") {
    for (const float impulse : {2.0e4f, 4.0e4f, 8.0e4f}) {
        world::Kit k; // 8 m square inside, of panels about 2 by 1.5 m and 0.3 m thick
        k.name = "sealed";
        k.breakable = true;
        k.pieces.push_back(cube({0.0, 0.1, 0.0}, {8.6f, 0.2f, 8.6f}));
        k.pieces.push_back(cube({0.0, 3.35, 0.0}, {9.0f, 0.3f, 9.0f}));
        for (int along = 0; along < 4; ++along) {
            for (int row = 0; row < 2; ++row) {
                const double y = 0.95 + 1.5 * row;
                for (const double side : {-4.15, 4.15}) {
                    k.pieces.push_back(cube({side, y, -3.225 + 2.15 * along}, {0.3f, 1.5f, 2.15f}));
                    k.pieces.push_back(cube({-3.0 + 2.0 * along, y, side}, {2.0f, 1.5f, 0.3f}));
                }
            }
        }
        Site s(made_of(std::move(k), world::Surface::concrete));
        s.follow.impact({3.4, 1.7, 0.0}, 1.3f, impulse);
        run(s.physics, s.follow, s.scene, 400);
        int open = 0;
        for (int i = -10; i <= 10; ++i) {
            for (int j = 0; j <= 10; ++j) {
                const DVec3 from{0.0, 0.3 + 0.28 * j, 0.2 * i};
                if (!s.physics.raycast(from, {1.0f, 0.0f, 0.0f}, 8.0f)) ++open;
            }
        }
        std::printf("  %.0f N s: %zu loose, %d of 231 lines out\n", static_cast<double>(impulse), s.down(), open);
        GIANT_CHECK(open > 220);
        for (const PiecePose& p : s.follow.piece_poses().at(s.id)) GIANT_CHECK(p.at.position.x > 4.5); // (thrown out, the way of the blow)
    }
}

GIANT_TEST("a wall panel struck anywhere, softly or hard, hardly ever stays on end in its hole") {
    int stuck = 0, all = 0;
    const auto shut = [](const PiecePose& p, const DVec3& stood) {
        const Vec3 up = rotate(p.at.rotation, Vec3{0.0f, 1.0f, 0.0f});
        return length(p.at.position - stood) < 0.6 && std::fabs(up.y) > 0.8f;
    };
    for (const double y : {0.7, 1.5, 1.9, 2.3, 2.7}) {
        for (const double z : {-3.0, -2.0, -1.0}) {
            for (const float impulse : {8.0e3f, 1.5e4f, 4.0e4f}) {
                Site s(tower_kit(1), all_loose());
                s.follow.impact({4.5, y, z}, 1.0f, impulse);
                if (loose(s.follow, s.id, 2) == nullptr) continue;
                run(s.physics, s.follow, s.scene, 400);
                ++all;
                stuck += shut(*loose(s.follow, s.id, 2), {3.9, 1.5, -2.0}) ? 1 : 0;
            }
        }
    }
    std::printf("  %d of %d on end in the hole\n", stuck, all);
    GIANT_CHECK(all > 30 && stuck <= 4);
    // One with an inner wall butted against its back, struck from a little above: not driven into the ground.
    for (const float down : {0.0f, 0.3f, 0.6f}) {
        world::Kit k;
        k.name = "butted";
        k.breakable = true;
        for (const double x : {-2.0, 0.0, 2.0}) k.pieces.push_back(cube({x, 1.5, 0.0}, {2.0f, 3.0f, 0.2f}));
        k.pieces.push_back(cube({0.0, 1.5, -2.1}, {0.2f, 3.0f, 4.0f}));
        k.pieces.push_back(cube({0.0, 3.1, -2.0}, {6.0f, 0.2f, 4.2f}));
        Site s(made_of(std::move(k), world::Surface::concrete), all_loose());
        knocked(s, 1, normalize_or_zero(Vec3{0.0f, -down, -1.0f}), 14.0f, 400);
        GIANT_CHECK(!shut(*loose(s.follow, s.id, 1), {0.0, 1.5, 0.0}));
    }
}

GIANT_TEST("bending: struck in several places a post goes no faster than each blow would have it, in whatever order") {
    double at[2] = {};
    for (const bool back : {false, true}) {
        world::Kit k;
        k.name = "post";
        k.breakable = true;
        for (int i = 0; i < 5; ++i) k.pieces.push_back(cube({0.0, 0.75 + 1.5 * i, 0.0}, {0.4f, 1.5f, 0.4f}));
        Site s(made_of(std::move(k), world::Surface::metal), all_loose());
        std::vector<ScenePhysics::Strike> strikes;
        for (u32 i = 1; i < 4; ++i) strikes.push_back({s.id, back ? 4 - i : i, 1.0e6f, {1.0f, 0.0f, 0.0f}, 11.0f});
        s.follow.strike(strikes);
        run(s.physics, s.follow, s.scene, 1);
        const double was = loose(s.follow, s.id, 2)->at.position.x;
        run(s.physics, s.follow, s.scene, 1);
        const double x = loose(s.follow, s.id, 2)->at.position.x;
        GIANT_CHECK((x - was) * 60.0 < 11.5);
        run(s.physics, s.follow, s.scene, 200);
        at[back ? 1 : 0] = loose(s.follow, s.id, 2)->at.position.x;
    }
    GIANT_CHECK(at[0] == at[1]);
}

GIANT_TEST("bending: a chain a save has hanging comes down whole; what lies already stays as it lies") {
    // A wall, a beam of three lengths out from it (kept hanging, each by the last), and one lying.
    world::Kit k;
    k.name = "chain";
    k.breakable = true;
    k.pieces.push_back(cube({-0.25, 2.5, 0.0}, {0.5f, 5.0f, 2.0f}));
    for (int i = 0; i < 3; ++i) k.pieces.push_back(cube({0.6 + 1.2 * i, 4.5, 0.0}, {1.2f, 0.2f, 0.4f}));
    k.pieces.push_back(cube({0.5, 0.75, 0.0}, {1.0f, 1.5f, 0.2f}));
    Site s(made_of(std::move(k), world::Surface::metal), all_loose());
    world::CellDamage cell;
    world::KeptKit damage;
    damage.entity = s.id;
    damage.kit = "chain";
    const Quat down = normalize(Quat{0.0f, 0.0f, -0.70710678f, 0.70710678f});
    const Quat flat = normalize(Quat{0.70710678f, 0.0f, 0.0f, 0.70710678f});
    const auto keep = [&damage](u32 piece, const DVec3& at, const Quat& turned) {
        world::KeptPiece p;
        p.piece = piece;
        p.position = at;
        p.rotation = turned;
        damage.pieces.push_back(p);
    };
    for (int i = 0; i < 3; ++i) keep(1u + static_cast<u32>(i), {0.1, 3.9 - 1.2 * i, 0.0}, down);
    keep(4, {0.6, 0.1, 0.0}, flat);
    cell.kits.push_back(damage);
    s.scene.set_damage(world::cell_of(DVec3{0.0, 0.0, 0.0}), cell);
    run(s.physics, s.follow, s.scene, 5);
    GIANT_CHECK(s.follow.stats().kept_pieces == 4);
    const world::Transform lay = loose(s.follow, s.id, 4)->at;
    knocked(s, 0, {-1.0f, 0.0f, 0.0f}, 5.0f, 300);
    for (u32 i = 1; i < 4; ++i) GIANT_CHECK(loose(s.follow, s.id, i)->at.position.y < 0.7);
    GIANT_CHECK(length(loose(s.follow, s.id, 4)->at.position - lay.position) < 0.3 && s.follow.stats().kept_pieces == 0);
}

GIANT_TEST("breakage: a person running shatters a pane and goes on, walking does not; brick run into for ever stands") {
    JobSystem jobs(2);
    PhysicsWorld physics(jobs);
    ScenePhysics follow(physics);
    Scene scene;
    ground(scene);
    for (const bool glass : {true, false}) {
        world::Kit k;
        k.name = glass ? "pane" : "wall";
        k.breakable = true;
        k.pieces.push_back(cube({0.0, 1.5, 0.0}, {0.1f, 3.0f, 3.0f}));
        k.pieces[0].material.surface = glass ? world::Surface::glass : world::Surface::brick;
        k.pieces[0].material.glass = glass;
        scene.kits.push_back(k);
    }
    const EntityId walked = place(scene, "pane", {4.0, 0.0, 0.0});
    const EntityId ran = place(scene, "pane", {4.0, 0.0, 20.0});
    const EntityId wall = place(scene, "wall", {4.0, 0.0, 40.0});
    run(physics, follow, scene, 2);
    CharacterDesc d;
    const auto person = [&](double z) {
        d.position = {0.0, 0.0, z};
        return physics.add_character(d);
    };
    const CharacterId a = person(0.0), b = person(20.0), c = person(40.0);
    physics.set_character_input(a, {{1.4f, 0.0f, 0.0f}});
    physics.set_character_input(b, {{8.0f, 0.0f, 0.0f}});
    run(physics, follow, scene, 240);
    GIANT_CHECK(loose(follow, walked, 0) == nullptr && physics.character_state(a)->position.x < 4.0);
    GIANT_CHECK(follow.stats().broken_kits == 1 && loose(follow, ran, 0) != nullptr);
    GIANT_CHECK(physics.character_state(b)->position.x > 6.0);
    for (int i = 0; i < 40; ++i) { // back, and at it again
        physics.set_character_input(c, {{-8.0f, 0.0f, 0.0f}});
        run(physics, follow, scene, 20);
        physics.set_character_input(c, {{8.0f, 0.0f, 0.0f}});
        run(physics, follow, scene, 40);
    }
    GIANT_CHECK(loose(follow, wall, 0) == nullptr && follow.stats().broken_kits == 1);
}

GIANT_TEST("collapse: storeys far overloaded start down within a quarter of a second, weighed again sooner") {
    // Six of the eight panels a tower of eight storeys stands on, gone at a blow: what is left carries
    // several times what it takes. The first answer says so, and the next is taken a few steps on, not
    // a whole weighing's wait later (16 steps without).
    Site s(tower_kit(8));
    s.out({0, 1, 2, 3, 6, 7});
    const usize at_once = s.down();
    int steps = 0;
    while (s.down() == at_once && steps < 600) {
        run(s.physics, s.follow, s.scene, 1);
        ++steps;
    }
    std::printf("  %zu down at once, more after %d steps\n", at_once, steps);
    GIANT_CHECK(steps <= 14);
    // And much of it by half a second: the storeys above do not hang there.
    run(s.physics, s.follow, s.scene, 30 - std::min(steps, 30));
    std::printf("  %zu down after half a second\n", s.down());
    GIANT_CHECK(s.down() >= at_once + 40);
}
