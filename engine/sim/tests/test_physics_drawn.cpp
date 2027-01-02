// Bodies drawn between fixed steps (PhysicsWorld::drawn): smooth at any frame
// rate, snapped where put, still once at rest; and what draws them (scene
// entities, loose pieces, fallen trees) posed every frame, not every step.
#include "giant/sim/forest.h"
#include "giant/sim/physics.h"
#include "giant/sim/scene_physics.h"

#include "giant_test.h"

#include <cmath>

using namespace giant;
using namespace giant::sim;

namespace {

constexpr double k_step = PhysicsWorld::k_step_seconds;

BodyDesc ground_box() {
    BodyDesc d;
    d.parts.push_back({BoxShape{{50.0f, 0.5f, 50.0f}}, {0.0f, -0.5f, 0.0f}});
    return d;
}

BodyDesc crate(DVec3 at) {
    BodyDesc d;
    d.motion = Motion::dynamic;
    d.position = at;
    d.parts.push_back({BoxShape{{0.5f, 0.5f, 0.5f}}});
    return d;
}

bool near(const DVec3& a, const DVec3& b, double within) {
    return std::fabs(a.x - b.x) <= within && std::fabs(a.y - b.y) <= within && std::fabs(a.z - b.z) <= within;
}

// The angle between two turns (radians), either sign of the quaternion.
float angle_between(const Quat& a, const Quat& b) {
    const float d = std::fabs(a.x * b.x + a.y * b.y + a.z * b.z + a.w * b.w);
    return 2.0f * std::acos(std::min(d, 1.0f));
}

} // namespace

GIANT_TEST("physics drawn: a falling crate is drawn the step fraction of the way from its last step's start") {
    JobSystem jobs(2);
    PhysicsWorld physics(jobs);
    physics.add(ground_box());
    const BodyId id = physics.add(crate({0.0, 20.0, 0.0}));
    // Never stepped: drawn where it is, still.
    const std::optional<DrawnPose> first = physics.drawn(id);
    GIANT_CHECK(first && first->still && near(first->position, {0.0, 20.0, 0.0}, 1e-9));
    for (int i = 0; i < 20; ++i) physics.step(k_step);
    const DVec3 from = physics.state(id)->position;
    physics.step(k_step);
    const DVec3 to = physics.state(id)->position;
    GIANT_CHECK(to.y < from.y - 0.05);
    // Just stepped: drawn where the step began.
    std::optional<DrawnPose> d = physics.drawn(id);
    GIANT_CHECK(d && !d->still && near(d->position, from, 1e-6));
    // Frames shorter than a step run none: drawn on along the way, at 144 Hz as at 60.
    double shown = d->position.y;
    for (int f = 1; f <= 2; ++f) {
        GIANT_CHECK(physics.step(k_step * 0.4) == 0);
        d = physics.drawn(id);
        const double t = 0.4 * f;
        GIANT_CHECK(d && !d->still && near(d->position, from + (to - from) * t, 1e-6));
        GIANT_CHECK(d->position.y < shown); // (always on downwards)
        shown = d->position.y;
    }
    // The next step: drawn from where the last one left it.
    GIANT_CHECK(physics.step(k_step * 0.4) == 1);
    const DVec3 after = physics.state(id)->position;
    d = physics.drawn(id);
    GIANT_CHECK(d && near(d->position, to + (after - to) * physics.step_fraction(), 1e-6));
    GIANT_CHECK(d->position.y < shown + 1e-9);
}

GIANT_TEST("physics drawn: a frame of several steps blends over the last step alone, not the whole frame") {
    JobSystem jobs(2);
    PhysicsWorld physics(jobs);
    const BodyId id = physics.add(crate({0.0, 50.0, 0.0}));
    for (int i = 0; i < 10; ++i) physics.step(k_step);
    const DVec3 start = physics.state(id)->position;
    GIANT_CHECK(physics.step(3.0 * k_step) == 3);
    const DVec3 end = physics.state(id)->position;
    const Vec3 v = physics.state(id)->linear_velocity;
    const std::optional<DrawnPose> d = physics.drawn(id);
    // (Its last step began one step's fall above where it ended, not three.)
    GIANT_CHECK(d && !d->still && std::fabs(d->position.y - (end.y - static_cast<double>(v.y) * k_step)) < 0.01);
    GIANT_CHECK(d->position.y < start.y - 0.05);
}

GIANT_TEST("physics drawn: a spinning crate turns the short way between steps at an even speed") {
    JobSystem jobs(2);
    PhysicsWorld physics(jobs);
    BodyDesc c = crate({0.0, 0.0, 0.0});
    c.angular_velocity = {0.0f, 6.0f, 0.0f}; // 0.1 rad a step
    const BodyId id = physics.add(c);
    for (int i = 0; i < 5; ++i) physics.step(k_step);
    const Quat to = physics.state(id)->rotation;
    physics.step(k_step * 0.5);
    const std::optional<DrawnPose> d = physics.drawn(id);
    GIANT_CHECK(d && !d->still);
    const float step_turn = 6.0f * static_cast<float>(k_step);
    GIANT_CHECK(std::fabs(angle_between(d->rotation, to) - 0.5f * step_turn) < 2e-3f);
    const float len = std::sqrt(d->rotation.x * d->rotation.x + d->rotation.y * d->rotation.y +
                                d->rotation.z * d->rotation.z + d->rotation.w * d->rotation.w);
    GIANT_CHECK(std::fabs(len - 1.0f) < 1e-4f);
}

GIANT_TEST("physics drawn: put somewhere it is drawn there at once; added mid-step it is drawn where added") {
    JobSystem jobs(2);
    PhysicsWorld physics(jobs);
    physics.add(ground_box());
    const BodyId id = physics.add(crate({0.0, 20.0, 0.0}));
    for (int i = 0; i < 10; ++i) physics.step(k_step);
    physics.step(k_step * 0.5);
    // A teleport is not slid to.
    physics.set_transform(id, {30.0, 10.0, -5.0}, Quat{});
    std::optional<DrawnPose> d = physics.drawn(id);
    GIANT_CHECK(d && d->still && near(d->position, {30.0, 10.0, -5.0}, 1e-9));
    // A crate thrown in now is where it was thrown from until a step moves it.
    BodyDesc thrown = crate({-10.0, 5.0, 0.0});
    thrown.linear_velocity = {20.0f, 5.0f, 0.0f};
    const BodyId t = physics.add(thrown);
    d = physics.drawn(t);
    GIANT_CHECK(d && d->still && near(d->position, {-10.0, 5.0, 0.0}, 1e-9));
    // Once stepped, it is drawn on its way from there (the step it began in).
    physics.step(k_step * 0.6);
    d = physics.drawn(t);
    GIANT_CHECK(d && !d->still && d->position.x > -10.0 && d->position.x < physics.state(t)->position.x);
    GIANT_CHECK(near(d->position, {-10.0, 5.0, 0.0}, 0.4));
    // Gone: nothing to draw; another body in its slot is not it.
    physics.remove(t);
    GIANT_CHECK(!physics.drawn(t));
    GIANT_CHECK(!physics.drawn(k_no_body));
}

GIANT_TEST("physics drawn: one woken by a blow in a step is drawn from about where it rested; at rest it is still") {
    JobSystem jobs(2);
    PhysicsWorld physics(jobs);
    physics.add(ground_box());
    const BodyId resting = physics.add(crate({0.0, 0.5, 0.0}));
    for (int i = 0; i < 120; ++i) physics.step(k_step);
    GIANT_CHECK(!physics.state(resting)->active);
    std::optional<DrawnPose> d = physics.drawn(resting);
    GIANT_CHECK(d && d->still && near(d->position, physics.state(resting)->position, 1e-9));
    // A fast ball into its side: it wakes in the step, moving off.
    BodyDesc ball;
    ball.motion = Motion::dynamic;
    ball.position = {-1.2, 0.5, 0.0};
    ball.linear_velocity = {40.0f, 0.0f, 0.0f};
    ball.mass = 50.0f;
    ball.parts.push_back({SphereShape{0.3f}});
    physics.add(ball);
    const DVec3 rest = physics.state(resting)->position;
    bool woke = false;
    for (int i = 0; i < 6 && !woke; ++i) {
        physics.step(k_step);
        woke = physics.state(resting)->active && physics.state(resting)->position.x > rest.x + 1e-3;
    }
    GIANT_CHECK(woke);
    physics.step(k_step * 0.5);
    d = physics.drawn(resting);
    const DVec3 now = physics.state(resting)->position;
    // Not drawn a whole step ahead: between where it was a step ago (about) and where it is.
    GIANT_CHECK(d && !d->still && d->position.x < now.x && d->position.x >= rest.x - 0.05);
    // Left to settle: still again, drawn where it lies.
    for (int i = 0; i < 400; ++i) physics.step(k_step);
    physics.step(k_step * 0.5);
    d = physics.drawn(resting);
    GIANT_CHECK(d && d->still && near(d->position, physics.state(resting)->position, 1e-9));
}

GIANT_TEST("physics drawn: a world cleared forgets where its bodies were") {
    JobSystem jobs(2);
    PhysicsWorld physics(jobs);
    const BodyId id = physics.add(crate({0.0, 20.0, 0.0}));
    for (int i = 0; i < 5; ++i) physics.step(k_step);
    physics.step(k_step * 0.5);
    physics.clear();
    const BodyId again = physics.add(crate({5.0, 7.0, 0.0}));
    const std::optional<DrawnPose> d = physics.drawn(again);
    GIANT_CHECK(d && d->still && near(d->position, {5.0, 7.0, 0.0}, 1e-9));
    (void)id;
}

GIANT_TEST("physics drawn: a falling cube entity is posed every frame at 144 Hz, then where it rests") {
    JobSystem jobs(2);
    PhysicsWorld physics(jobs);
    ScenePhysics follow(physics);
    world::Scene scene;
    world::Entity floor;
    floor.shape = world::Shape::plane;
    floor.transform.scale = {100.0f, 1.0f, 100.0f};
    floor.body = world::BodyKind::fixed;
    scene.add(floor);
    world::Entity box;
    box.shape = world::Shape::cube;
    box.transform.position = {0.0, 30.0, 0.0};
    box.body = world::BodyKind::dynamic;
    const world::EntityId cube = scene.add(box);
    const world::SceneChanges c = scene.take_changes();
    follow.flush(scene, c.ids, c.all);
    // 144 frames a second: most frames run no step, yet each draws it lower.
    double last = 31.0;
    int frames_without_step = 0, lower = 0, posed = 0;
    for (int f = 0; f < 144; ++f) {
        const u32 ran = physics.step(1.0 / 144.0);
        follow.update_poses();
        const auto pose = follow.poses().find(cube);
        if (pose == follow.poses().end()) continue;
        ++posed;
        const DVec3 shown = pose->second.position;
        if (ran == 0) ++frames_without_step;
        if (shown.y < last - 1e-6) ++lower;
        GIANT_CHECK(shown.y <= last + 1e-9); // (never back up while it falls)
        last = shown.y;
    }
    GIANT_CHECK(posed > 100 && frames_without_step > 50 && lower >= posed - 2);
    // Rested: posed exactly where its body lies, and left alone after.
    for (int f = 0; f < 600; ++f) {
        physics.step(1.0 / 144.0);
        follow.update_poses();
    }
    follow.take_redraw();
    const auto pose = follow.poses().find(cube);
    GIANT_CHECK(pose != follow.poses().end() && std::fabs(pose->second.position.y - 0.5) < 0.05);
    physics.step(1.0 / 144.0);
    follow.update_poses();
    GIANT_CHECK(follow.take_redraw().empty()); // (asleep: nothing to draw again)
}

GIANT_TEST("physics drawn: a felled tree is drawn falling every frame, not every step") {
    JobSystem jobs(2);
    PhysicsWorld physics(jobs);
    BodyDesc g;
    g.parts.push_back({BoxShape{{200.0f, 0.5f, 200.0f}}});
    g.position = {0.0, -0.5, 0.0};
    physics.add(g);
    Forest forest(physics);
    TreeSpot s;
    s.point = 0;
    s.at.position = {10.0, 0.0, 10.0};
    forest.set_cell({0, 0}, 1, {s});
    forest.flush({0.0, 0.0, 0.0});
    GIANT_CHECK(forest.impact({9.0, 1.0, 10.0}, 1.5f, 1e5f) == 1);
    const auto lying = [&]() -> world::Transform {
        const auto it = forest.fallen().find({0, 0});
        return it != forest.fallen().end() && !it->second.trees.empty() ? it->second.trees.front().at : world::Transform{};
    };
    int changed_without_step = 0;
    world::Transform was = lying();
    for (int f = 0; f < 240; ++f) {
        const u32 ran = physics.step(1.0 / 144.0);
        forest.after_step();
        const world::Transform now = lying();
        if (ran == 0 && !(now == was)) ++changed_without_step;
        was = now;
    }
    GIANT_CHECK(changed_without_step > 30);
    // Down: drawn where its trunk lies (to the 5 mm a trembling trunk may be off before it is drawn anew).
    for (int f = 0; f < 900; ++f) {
        physics.step(1.0 / 144.0);
        forest.after_step();
    }
    const BodyId body = forest.body_of({0, 0}, 0);
    GIANT_CHECK(body != k_no_body && near(lying().position, physics.state(body)->position, 0.006));
}

GIANT_TEST("physics drawn: a long frame's dropped steps still blend over the last step run") {
    JobSystem jobs(2);
    PhysicsSettings settings;
    settings.max_steps_per_call = 2;
    PhysicsWorld physics(jobs, settings);
    const BodyId id = physics.add(crate({0.0, 80.0, 0.0}));
    for (int i = 0; i < 10; ++i) physics.step(k_step);
    // A 100 ms hitch: two steps run, the rest dropped, a part of a step kept.
    GIANT_CHECK(physics.step(6.3 * k_step) == 2);
    const BodyState s = *physics.state(id);
    const std::optional<DrawnPose> d = physics.drawn(id);
    const double f = physics.step_fraction();
    GIANT_CHECK(f > 0.25 && f < 0.35);
    // (Drawn the fraction of its last step's fall above where it is: no jump of the dropped time.)
    const double fall = -static_cast<double>(s.linear_velocity.y) * k_step;
    GIANT_CHECK(d && !d->still && std::fabs((d->position.y - s.position.y) - (1.0 - f) * fall) < 0.01);
}

GIANT_TEST("physics drawn: a ragdoll moved or placed between steps is drawn there at once") {
    JobSystem jobs(2);
    PhysicsWorld physics(jobs);
    RagdollDesc r;
    RagdollBone root;
    root.part = {BoxShape{{0.3f, 0.3f, 0.3f}}, {}, {}};
    root.position = {0.0, 10.0, 0.0};
    RagdollBone arm;
    arm.parent = 0;
    arm.part = {CapsuleShape{0.25f, 0.05f}, {0.0f, 0.35f, 0.0f}, {}};
    arm.position = {0.35, 10.2, 0.0};
    r.bones = {root, arm};
    const RagdollId id = physics.add_ragdoll(r);
    GIANT_CHECK(id != k_no_ragdoll);
    for (int i = 0; i < 10; ++i) physics.step(k_step);
    physics.step(k_step * 0.5);
    GIANT_CHECK(physics.move_ragdoll(id, {40.0, 20.0, 0.0}, Quat{}));
    for (const BodyId b : physics.ragdoll_bodies(id)) {
        const std::optional<DrawnPose> d = physics.drawn(b);
        GIANT_CHECK(d && d->still && near(d->position, physics.state(b)->position, 1e-9));
    }
    physics.step(k_step);
    physics.step(k_step * 0.5);
    std::vector<BodyState> lying;
    for (const BodyId b : physics.ragdoll_bodies(id)) {
        BodyState s = *physics.state(b);
        s.position.x -= 80.0;
        lying.push_back(s);
    }
    GIANT_CHECK(physics.place_ragdoll(id, lying, false));
    for (const BodyId b : physics.ragdoll_bodies(id)) {
        const std::optional<DrawnPose> d = physics.drawn(b);
        GIANT_CHECK(d && d->still && d->position.x < -30.0);
    }
}

GIANT_TEST("physics drawn: not smooth, entities are posed where the last step left them; a save's body_at is the body") {
    JobSystem jobs(2);
    PhysicsWorld physics(jobs);
    for (const bool smooth : {false, true}) {
        ScenePhysicsSettings settings;
        settings.smooth = smooth;
        ScenePhysics follow(physics, settings);
        world::Scene scene;
        world::Entity box;
        box.shape = world::Shape::cube;
        box.transform.position = {smooth ? 10.0 : 0.0, 30.0, 0.0};
        box.body = world::BodyKind::dynamic;
        const world::EntityId cube = scene.add(box);
        const world::SceneChanges c = scene.take_changes();
        follow.flush(scene, c.ids, c.all);
        for (int i = 0; i < 20; ++i) {
            physics.step(k_step);
            follow.update_poses();
        }
        physics.step(k_step * 0.5);
        follow.update_poses();
        const std::optional<world::Transform> body = follow.body_at(cube);
        const auto pose = follow.poses().find(cube);
        GIANT_CHECK(body && pose != follow.poses().end());
        if (smooth) {
            GIANT_CHECK(pose->second.position.y > body->position.y + 0.01); // (drawn on its way down to it)
        } else {
            GIANT_CHECK(near(pose->second.position, body->position, 1e-9));
        }
        GIANT_CHECK(!follow.body_at(world::EntityId{999999}));
    }
}

namespace {

BodyDesc lift_at(DVec3 at) {
    BodyDesc d;
    d.motion = Motion::kinematic;
    d.position = at;
    d.parts.push_back({BoxShape{{2.0f, 0.25f, 2.0f}}});
    return d;
}

} // namespace

GIANT_TEST("physics drawn: a character on a lift sent up every frame at 144 Hz is drawn on the lift as it is drawn") {
    JobSystem jobs(2);
    PhysicsWorld physics(jobs);
    physics.add(ground_box());
    DVec3 lift{0.0, 1.0, 0.0};
    const BodyId body = physics.add(lift_at(lift));
    CharacterDesc c;
    c.position = {0.0, 1.3, 0.0};
    const CharacterId rider = physics.add_character(c);
    for (int i = 0; i < 60; ++i) physics.step(k_step); // (stood on it)
    GIANT_CHECK(physics.character_state(rider)->ground == body);
    // Up at 6 m/s, as an animation would send it: where it is drawn each frame.
    double worst = 0.0, worst_plain = 0.0;
    for (int f = 0; f < 288; ++f) {
        const double dt = 1.0 / 144.0;
        lift.y += 6.0 * dt;
        physics.move_kinematic(body, lift, Quat{});
        physics.step(dt);
        const CharacterState s = *physics.character_state(rider);
        if (f < 30 || s.ground != body) continue;
        const DVec3 feet = *physics.character_drawn(rider);
        const double plain = (s.previous + (s.position - s.previous) * physics.step_fraction()).y;
        worst = std::max(worst, std::fabs(feet.y - (lift.y + 0.25)));
        worst_plain = std::max(worst_plain, std::fabs(plain - (lift.y + 0.25)));
    }
    GIANT_CHECK(worst < 0.01);       // (on the top as it is drawn)
    GIANT_CHECK(worst_plain > 0.05); // (blended alone, it trails the lift: what this mends)
}

GIANT_TEST("physics drawn: carried in a turning hand, a character is drawn where the hand is sent; on still ground, between steps") {
    JobSystem jobs(2);
    PhysicsWorld physics(jobs);
    physics.add(ground_box());
    const BodyId hand = physics.add(lift_at({0.0, 3.0, 0.0}));
    CharacterDesc c;
    c.position = {1.5, 3.25, 0.0};
    const CharacterId rider = physics.add_character(c);
    GIANT_CHECK(physics.carry_character(rider, hand));
    physics.step(k_step);
    const DVec3 held = physics.character_state(rider)->position; // (in the hand's frame: 1.5 m out along x)
    float yaw = 0.0f;
    double worst = 0.0;
    for (int f = 0; f < 200; ++f) {
        yaw += 0.02f; // (about 165 degrees a second)
        const Quat turn = quat_from_axis_angle({0.0f, 1.0f, 0.0f}, yaw);
        const DVec3 at{std::sin(0.03 * f) * 4.0, 3.0 + 0.01 * f, 0.0};
        physics.move_kinematic(hand, at, turn);
        physics.step(1.0 / 144.0);
        const Vec3 out = rotate(turn, Vec3{static_cast<float>(held.x), static_cast<float>(held.y - 3.0), static_cast<float>(held.z)});
        const DVec3 want = at + DVec3{out.x, out.y, out.z};
        worst = std::max(worst, length(*physics.character_drawn(rider) - want));
    }
    GIANT_CHECK(worst < 0.02);
    // Let go, on the ground: drawn between steps as before.
    physics.release_character(rider);
    for (int i = 0; i < 120; ++i) physics.step(k_step);
    physics.step(k_step * 0.5);
    const CharacterState s = *physics.character_state(rider);
    GIANT_CHECK(near(*physics.character_drawn(rider), s.previous + (s.position - s.previous) * physics.step_fraction(), 1e-9));
    GIANT_CHECK(!physics.character_drawn(rider + 100));
}

GIANT_TEST("physics drawn: a character on a sliding sled is drawn on the sled as the sled is drawn") {
    JobSystem jobs(2);
    PhysicsWorld physics(jobs);
    BodyDesc ice = ground_box();
    ice.friction = 0.0f;
    physics.add(ice);
    BodyDesc sled;
    sled.motion = Motion::dynamic;
    sled.position = {-20.0, 0.25, 0.0};
    sled.mass = 2000.0f;
    sled.friction = 0.0f;
    sled.parts.push_back({BoxShape{{2.0f, 0.25f, 2.0f}}});
    const BodyId body = physics.add(sled);
    CharacterDesc c;
    c.position = {-20.0, 0.55, 0.0};
    const CharacterId rider = physics.add_character(c);
    for (int i = 0; i < 30; ++i) physics.step(k_step); // (stood on it)
    physics.set_velocity(body, {8.0f, 0.0f, 0.0f}, {});
    for (int i = 0; i < 10; ++i) physics.step(k_step);
    // Sliding on at 8 m/s: the rider's place on it as drawn stays the same frame to frame.
    double lo = 1e9, hi = -1e9;
    int on = 0;
    for (int f = 0; f < 144; ++f) {
        physics.step(1.0 / 144.0);
        if (physics.character_state(rider)->ground != body) continue;
        ++on;
        const double gap = physics.character_drawn(rider)->x - physics.drawn(body)->position.x;
        lo = std::min(lo, gap);
        hi = std::max(hi, gap);
    }
    GIANT_CHECK(on > 100 && hi - lo < 0.02);
}

GIANT_TEST("physics drawn: jumping off a fast lift and landing on it again draws no jump, and held a rider is drawn where it is") {
    JobSystem jobs(2);
    PhysicsWorld physics(jobs);
    physics.add(ground_box());
    DVec3 lift{0.0, 1.0, 0.0};
    const BodyId body = physics.add(lift_at(lift));
    CharacterDesc c;
    c.position = {0.0, 1.3, 0.0};
    const CharacterId rider = physics.add_character(c);
    for (int i = 0; i < 60; ++i) physics.step(k_step);
    DVec3 last = *physics.character_drawn(rider);
    double worst = 0.0;
    int flips = 0;
    bool was_on = true;
    for (int f = 0; f < 432; ++f) {
        const double dt = 1.0 / 144.0;
        lift.y += 8.0 * dt; // (up at 8 m/s: a jump off it is left a step's rise, 13 cm, behind)
        physics.move_kinematic(body, lift, Quat{});
        if (f % 144 == 40) physics.jump(rider, 6.0f);
        physics.step(dt);
        const DVec3 feet = *physics.character_drawn(rider);
        const CharacterState s = *physics.character_state(rider);
        const bool on = s.ground == body;
        if (on != was_on) ++flips;
        was_on = on;
        // How far it was drawn to move this frame beyond what its own and the lift's speed take it.
        const double most = (std::fabs(static_cast<double>(s.velocity.y)) + 8.0 + 2.0) * dt;
        worst = std::max(worst, length(feet - last) - most);
        last = feet;
    }
    GIANT_CHECK(flips >= 2);
    GIANT_CHECK(worst < 0.01);
    // Held (waiting for the ground under it): drawn where it is, not on the lift.
    physics.hold_character(rider, true);
    physics.step(k_step);
    physics.step(k_step * 0.5);
    const CharacterState s = *physics.character_state(rider);
    double drift = 0.0;
    const DVec3 first = *physics.character_drawn(rider);
    for (int f = 0; f < 60; ++f) {
        lift.y += 8.0 / 144.0;
        physics.move_kinematic(body, lift, Quat{});
        physics.step(1.0 / 144.0);
        drift = std::max(drift, length(*physics.character_drawn(rider) - first));
    }
    GIANT_CHECK(drift < 0.15); // (only the ease of the last ride's gap, a step's rise at most)
    (void)s;
}
