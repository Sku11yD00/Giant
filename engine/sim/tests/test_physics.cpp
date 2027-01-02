// Physics on Jolt: bodies fall, rest, are pushed, hit by rays, and step in
// fixed steps whatever the frame time.
#include "giant/sim/physics.h"

#include "giant/core/text_files.h"

#include "giant_test.h"

#include <array>
#include <bit>
#include <cmath>
#include <limits>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <random>
#include <string>
#include <vector>

using namespace giant;
using namespace giant::sim;

namespace {

// Unoptimized or with every access checked a step takes 10 to 50 times as long: the longest stress tests run
// smaller there. Every release build runs them whole.
#ifdef NDEBUG
constexpr bool k_whole = true;
#else
constexpr bool k_whole = false;
#endif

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

struct Bone {
    int parent;
    DVec3 at;
    Shape shape;
    Vec3 offset;
    float mass, swing;
};
const std::vector<Bone> k_bones{
    {-1, {0.0, 1.0, 0.0}, BoxShape{{0.15f, 0.12f, 0.1f}}, {}, 15.0f, 0.0f},
    {0, {0.0, 1.15, 0.0}, CapsuleShape{0.15f, 0.13f}, {0.0f, 0.25f, 0.0f}, 30.0f, 30.0f},
    {1, {0.0, 1.62, 0.0}, SphereShape{0.11f}, {0.0f, 0.1f, 0.0f}, 5.0f, 40.0f},
    {1, {-0.22, 1.5, 0.0}, CapsuleShape{0.1f, 0.045f}, {0.0f, -0.14f, 0.0f}, 2.5f, 80.0f},
    {3, {-0.22, 1.2, 0.0}, CapsuleShape{0.1f, 0.035f}, {0.0f, -0.14f, 0.0f}, 1.5f, 70.0f},
    {1, {0.22, 1.5, 0.0}, CapsuleShape{0.1f, 0.045f}, {0.0f, -0.14f, 0.0f}, 2.5f, 80.0f},
    {5, {0.22, 1.2, 0.0}, CapsuleShape{0.1f, 0.035f}, {0.0f, -0.14f, 0.0f}, 1.5f, 70.0f},
    {0, {-0.09, 0.88, 0.0}, CapsuleShape{0.14f, 0.07f}, {0.0f, -0.21f, 0.0f}, 8.0f, 60.0f},
    {7, {-0.09, 0.45, 0.0}, CapsuleShape{0.14f, 0.05f}, {0.0f, -0.2f, 0.0f}, 4.0f, 60.0f},
    {0, {0.09, 0.88, 0.0}, CapsuleShape{0.14f, 0.07f}, {0.0f, -0.21f, 0.0f}, 8.0f, 60.0f},
    {9, {0.09, 0.45, 0.0}, CapsuleShape{0.14f, 0.05f}, {0.0f, -0.2f, 0.0f}, 4.0f, 60.0f}};

// A person standing at `at`, turned (upright at a yaw of 0, lying some way else).
RagdollDesc doll(const DVec3& at, float yaw) {
    RagdollDesc d;
    const Quat turn = quat_from_axis_angle(normalize_or_zero(Vec3{0.3f, 1.0f, 0.5f}), yaw);
    for (const Bone& b : k_bones) {
        RagdollBone made;
        made.parent = b.parent;
        made.part = {b.shape, b.offset, {}};
        const Vec3 from = rotate(turn, Vec3{static_cast<float>(b.at.x), static_cast<float>(b.at.y) - 1.0f, static_cast<float>(b.at.z)});
        made.position = at + DVec3{from.x, from.y, from.z};
        made.rotation = turn;
        made.mass = b.mass;
        made.swing_degrees = b.swing;
        d.bones.push_back(made);
    }
    d.no_collide = {{0, 2}, {3, 5}, {7, 9}, {1, 7}, {1, 9}};
    return d;
}

// How far its worst joint is apart.
float widest_joint(const PhysicsWorld& physics, RagdollId id) {
    const auto bodies = physics.ragdoll_bodies(id);
    float widest = 0.0f;
    for (usize i = 1; i < k_bones.size(); ++i) {
        const usize parent = static_cast<usize>(k_bones[i].parent);
        const BodyState a = *physics.state(bodies[parent]);
        const DVec3 arm = k_bones[i].at - k_bones[parent].at;
        const Vec3 r = rotate(a.rotation, Vec3{static_cast<float>(arm.x), static_cast<float>(arm.y), static_cast<float>(arm.z)});
        const DVec3 off = physics.state(bodies[i])->position - (a.position + DVec3{r.x, r.y, r.z});
        widest = std::max(widest, static_cast<float>(std::sqrt(dot(off, off))));
    }
    return widest;
}

} // namespace

GIANT_TEST("physics: a crate falls onto the ground and comes to rest on it") {
    JobSystem jobs(2);
    PhysicsWorld physics(jobs);
    GIANT_CHECK(physics.add(ground_box()) != k_no_body);
    const BodyId id = physics.add(crate({0.0, 5.0, 0.0}));
    GIANT_CHECK(id != k_no_body && physics.size() == 2);
    // Half a second in: falling.
    u32 steps = 0;
    for (int i = 0; i < 30; ++i) steps += physics.step(1.0 / 60.0);
    GIANT_CHECK(steps == 30);
    const BodyState mid = *physics.state(id);
    GIANT_CHECK(mid.position.y < 4.0 && mid.linear_velocity.y < -3.0f && mid.active);
    GIANT_CHECK(!physics.moved().empty() && physics.moved().front() == id);
    // Three more seconds, in frames of every length: resting, half a metre up.
    for (int i = 0; i < 180; ++i) physics.step(i % 2 == 0 ? 0.01 : 0.023);
    const BodyState rest = *physics.state(id);
    GIANT_CHECK(std::fabs(rest.position.y - 0.5) < 0.02 && std::fabs(rest.linear_velocity.y) < 0.05f);
    GIANT_CHECK(physics.stats().steps > 200 && physics.stats().bodies == 2);
}

GIANT_TEST("physics: a body made spinning or flying faster than any may is made at the most, at no number not at all") {
    JobSystem jobs(2);
    PhysicsWorld physics(jobs);
    BodyDesc fast = crate({0.0, 5.0, 0.0});
    fast.linear_velocity = {0.0f, 0.0f, 9000.0f};
    fast.angular_velocity = {300.0f, 0.0f, 400.0f};
    const BodyId id = physics.add(fast);
    GIANT_CHECK(id != k_no_body);
    const BodyState made = *physics.state(id);
    GIANT_CHECK(length(made.linear_velocity) <= 500.0f && length(made.linear_velocity) > 400.0f);
    GIANT_CHECK(length(made.angular_velocity) <= 47.2f && length(made.angular_velocity) > 40.0f && made.angular_velocity.z > made.angular_velocity.x);
    BodyDesc none = crate({3.0, 5.0, 0.0});
    none.linear_velocity = {std::nanf(""), 0.0f, 0.0f};
    none.angular_velocity = {0.0f, std::numeric_limits<float>::infinity(), 0.0f};
    const BodyId other = physics.add(none);
    GIANT_CHECK(other == k_no_body);
    // One too fast to square (its length would be no number): at the most too, the way it went.
    BodyDesc huge = crate({6.0, 5.0, 0.0});
    huge.linear_velocity = {1.0e25f, 0.0f, -1.0e25f};
    huge.angular_velocity = {0.0f, 3.0e30f, 0.0f};
    const BodyId third = physics.add(huge);
    GIANT_CHECK(third != k_no_body);
    const BodyState big = *physics.state(third);
    GIANT_CHECK(length(big.linear_velocity) <= 500.0f && big.linear_velocity.x > 300.0f && big.linear_velocity.z < -300.0f);
    GIANT_CHECK(length(big.angular_velocity) <= 47.2f && big.angular_velocity.y > 40.0f);
    for (int i = 0; i < 10; ++i) physics.step(1.0 / 60.0);
    GIANT_CHECK(std::isfinite(physics.state(id)->position.z) && std::isfinite(physics.state(third)->position.x));
    // At the most there is, every way: no sum of its squares is taken for more (Jolt's own asserts on it).
    for (int k = 0; k < 2000; ++k) {
        const float a = 0.37f * static_cast<float>(k), b = 0.0031f * static_cast<float>(k) - 3.1f;
        const Vec3 way{std::cos(a) * std::cos(b), std::sin(b), std::sin(a) * std::cos(b)};
        BodyDesc at_most = crate({2.0 * k, 50.0, 0.0});
        at_most.linear_velocity = way * 500.0f;
        at_most.angular_velocity = way * (0.25f * 3.14159265f * 60.0f);
        GIANT_CHECK(physics.add(at_most) != k_no_body);
    }
}

GIANT_TEST("physics: fixed steps: one long call or many short ones run the same world") {
    JobSystem jobs(2);
    PhysicsWorld a(jobs);
    PhysicsWorld b(jobs);
    for (PhysicsWorld* w : {&a, &b}) {
        w->add(ground_box());
        BodyDesc c = crate({0.0, 3.0, 0.0});
        c.angular_velocity = {1.0f, 2.0f, 0.5f};
        w->add(c);
    }
    // 60 steps each: four at a time in one, one at a time in the other.
    for (int i = 0; i < 15; ++i) GIANT_CHECK(a.step(4.0 / 60.0) == 4);
    for (int i = 0; i < 60; ++i) GIANT_CHECK(b.step(1.0 / 60.0) == 1);
    const BodyState sa = *a.state(a.moved().empty() ? 2 : a.moved().front());
    const BodyState sb = *b.state(b.moved().empty() ? 2 : b.moved().front());
    GIANT_CHECK(std::fabs(sa.position.y - sb.position.y) < 1e-3);
    // A very long frame runs at most four steps and drops the rest.
    GIANT_CHECK(a.step(10.0) == 4 && a.stats().dropped > 500);
}

GIANT_TEST("physics: a step with little awake runs on the calling thread alone, and comes out the same to the last bit") {
    JobSystem jobs(3);
    for (u32 seed = 1; seed <= 8; ++seed) {
        const auto world = [&](u32 alone_up_to, u64* alone, u64* steps) {
            u32 state = seed * 2654435761u + 1u;
            const auto unit = [&state] {
                state = state * 1664525u + 1013904223u;
                return static_cast<double>(state >> 8) / 16777216.0;
            };
            PhysicsSettings settings;
            settings.alone_up_to = alone_up_to;
            settings.alone_ms = 0.0; // (by what is awake alone, however slow the machine)
            PhysicsWorld w(jobs, settings);
            w.add(ground_box());
            std::vector<BodyId> ids;
            std::vector<double> places;
            // One by one through the limit and well past it, then all come to rest and are struck again.
            for (int frame = 0; frame < 300; ++frame) {
                if (frame < 100) {
                    BodyDesc b;
                    b.motion = Motion::dynamic;
                    b.mass = static_cast<float>(1.0 + 50.0 * unit());
                    b.position = {4.0 * unit() - 2.0, 1.0 + 3.0 * unit(), 4.0 * unit() - 2.0};
                    b.linear_velocity = {static_cast<float>(20.0 * unit() - 10.0), 0.0f, 0.0f};
                    const float size = static_cast<float>(0.1 + 0.4 * unit());
                    if (frame % 3 == 0) b.parts.push_back({SphereShape{size}, {}, {}, {}});
                    else b.parts.push_back({BoxShape{{size, 0.3f, 0.2f}}, {}, {}, {}});
                    ids.push_back(w.add(b));
                }
                if (frame >= 200 && frame % 20 == 0) {
                    const BodyId hit = ids[static_cast<usize>(unit() * static_cast<double>(ids.size()))];
                    w.add_impulse(hit, {100.0f, 100.0f, 0.0f}, w.state(hit)->position);
                }
                w.step(1.0 / 60.0);
                for (const ContactHit& hit : w.hits()) {
                    places.insert(places.end(), {static_cast<double>(hit.a), static_cast<double>(hit.b), static_cast<double>(hit.impulse), hit.point.x, hit.point.y});
                }
            }
            for (const BodyId id : ids) {
                const BodyState at = *w.state(id);
                places.insert(places.end(), {at.position.x, at.position.y, at.position.z, static_cast<double>(at.linear_velocity.x), static_cast<double>(at.rotation.w)});
            }
            *alone = w.stats().alone_steps;
            *steps = w.stats().steps;
            return places;
        };
        u64 never = 0, always = 0, some = 0, steps = 0;
        const std::vector<double> shared = world(0, &never, &steps);
        const std::vector<double> by_one = world(1000000, &always, &steps);
        const std::vector<double> usual = world(PhysicsSettings{}.alone_up_to, &some, &steps);
        GIANT_CHECK(shared == by_one && shared == usual);
        GIANT_CHECK(never == 0 && always == steps && some > 0 && some < steps);
    }
    // At rest it is alone; a heap woken by a blow is shared out within that step, and few things that cost
    // much (here: any step at all) are shared out after three.
    PhysicsWorld w(jobs, PhysicsSettings{.alone_ms = 0.0});
    w.add(ground_box());
    std::vector<std::vector<BodyId>> heap(1);
    for (int i = 0; i < 200; ++i) heap[0].push_back(w.add(crate({1.0 * (i % 20), 0.5, 1.0 * (i / 20)})));
    w.step(1.0 / 60.0);
    GIANT_CHECK(w.stats().alone_steps == 0);
    w.rest(heap);
    for (int i = 0; i < 5; ++i) w.step(1.0 / 60.0);
    GIANT_CHECK(w.stats().active == 0 && w.stats().alone_steps == 5);
    BodyDesc ball;
    ball.motion = Motion::dynamic;
    ball.mass = 500.0f;
    ball.position = {10.0, 1.6, 5.0};
    ball.linear_velocity = {0.0f, -10.0f, 0.0f};
    ball.parts.push_back({SphereShape{0.4f}, {}, {}, {}});
    w.add(ball);
    u64 before = w.stats().alone_steps;
    while (w.stats().active <= 64 && w.stats().steps < 100) {
        before = w.stats().alone_steps;
        w.step(1.0 / 60.0);
    }
    GIANT_CHECK(w.stats().active > 64 && w.stats().alone_steps == before);
    PhysicsWorld costly(jobs, PhysicsSettings{.alone_ms = 1e-9});
    costly.add(ground_box());
    costly.add(crate({0.0, 3.0, 0.0}));
    for (int i = 0; i < 100; ++i) costly.step(1.0 / 60.0);
    GIANT_CHECK(costly.stats().alone_steps == 3);
}

GIANT_TEST("physics: with a step budget, slow steps run fewer a call (the world slows down, frames do not grow)") {
    JobSystem jobs(2);
    PhysicsSettings settings;
    settings.step_budget_ms = 1e-9; // (every step over it: one a call)
    settings.step_budget_share = 0.0f; // (and no share of the call's time: the budget alone)
    PhysicsWorld w(jobs, settings);
    w.add(ground_box());
    w.add(crate({0.0, 3.0, 0.0}));
    // The first call knows no step's cost yet: as many as max_steps_per_call.
    GIANT_CHECK(w.step(4.0 / 60.0) == 4);
    // Then one a call, the rest dropped (not owed to the next).
    GIANT_CHECK(w.step(4.0 / 60.0) == 1);
    GIANT_CHECK(w.stats().dropped == 3);
    GIANT_CHECK(w.step(1.0 / 60.0) == 1);
    GIANT_CHECK(w.stats().dropped == 3);
    // A budget far over the steps' cost: four a call as without one.
    PhysicsSettings roomy;
    roomy.step_budget_ms = 1e6;
    PhysicsWorld r(jobs, roomy);
    r.add(ground_box());
    r.add(crate({0.0, 3.0, 0.0}));
    GIANT_CHECK(r.step(4.0 / 60.0) == 4 && r.step(4.0 / 60.0) == 4 && r.stats().dropped == 0);
    // A long frame keeps its steps when they are a small share of it (a slow machine, a debug
    // build: the world must not go into slow motion because drawing is slow): with a quarter of
    // a one second call for the steps, four cheap ones run, whatever the budget.
    PhysicsSettings slow_frames;
    slow_frames.step_budget_ms = 1e-9;
    PhysicsWorld l(jobs, slow_frames);
    l.add(ground_box());
    l.add(crate({0.0, 3.0, 0.0}));
    GIANT_CHECK(l.step(1.0) == 4 && l.step(1.0) == 4 && l.step(1.0) == 4);
}

GIANT_TEST("physics: double precision: a crate 30 km out rests as at the origin") {
    JobSystem jobs(2);
    PhysicsWorld physics(jobs);
    BodyDesc far_ground = ground_box();
    far_ground.position = {30000.0, 0.0, -30000.0};
    physics.add(far_ground);
    const BodyId id = physics.add(crate({30000.25, 2.0, -30000.0}));
    physics.step(0.06); // 3 steps, below the frame cap
    for (int i = 0; i < 120; ++i) physics.step(1.0 / 60.0);
    const BodyState s = *physics.state(id);
    GIANT_CHECK(std::fabs(s.position.x - 30000.25) < 1e-3 && std::fabs(s.position.y - 0.5) < 0.02);
}

GIANT_TEST("physics: a kinematic body pushes a resting crate; rays hit what is there") {
    JobSystem jobs(2);
    PhysicsWorld physics(jobs);
    physics.add(ground_box());
    BodyDesc c = crate({0.0, 0.5, 0.0});
    c.user = 42;
    const BodyId box = physics.add(c);
    for (int i = 0; i < 60; ++i) physics.step(1.0 / 60.0); // settles, then sleeps
    BodyDesc foot;
    foot.motion = Motion::kinematic;
    foot.position = {-3.0, 1.0, 0.0};
    foot.parts.push_back({BoxShape{{1.0f, 1.0f, 1.0f}}});
    const BodyId kick = physics.add(foot);
    for (int i = 0; i < 60; ++i) {
        physics.move_kinematic(kick, {-3.0 + 4.0 * (i + 1) / 60.0, 1.0, 0.0}, {});
        physics.step(1.0 / 60.0);
    }
    GIANT_CHECK(physics.state(box)->position.x > 0.5); // pushed along +x
    // A ray down from above meets the crate's top, and hands back its tag.
    const DVec3 at = physics.state(box)->position;
    const auto hit = physics.raycast({at.x, 10.0, at.z}, {0.0f, -1.0f, 0.0f}, 20.0);
    GIANT_CHECK(hit && hit->body == box && hit->user == 42 && hit->normal.y > 0.9f);
    GIANT_CHECK(std::fabs(hit->distance - (10.0 - (at.y + 0.5))) < 0.05);
    GIANT_CHECK(!physics.raycast({100.0, 10.0, 0.0}, {0.0f, 1.0f, 0.0f}, 20.0)); // nothing above
    // Removed: gone, and its id finds nothing.
    physics.remove(box);
    GIANT_CHECK(!physics.contains(box) && !physics.state(box) && physics.size() == 2);
}

GIANT_TEST("physics: height fields hold the ground; bad descriptions are refused") {
    JobSystem jobs(2);
    PhysicsWorld physics(jobs);
    // A 9 x 9 slope (odd: padded inside) rising 1 m per metre along +x, 2 m apart.
    HeightShape slope{9, 2.0f, {}};
    for (u32 j = 0; j < 9; ++j)
        for (u32 i = 0; i < 9; ++i) slope.heights.push_back(static_cast<float>(i) * 2.0f);
    slope.heights[0] = std::nanf(""); // a hole at the first corner
    BodyDesc ground;
    ground.position = {100.0, 0.0, 100.0};
    ground.parts.push_back({slope});
    GIANT_CHECK(physics.add(ground) != k_no_body);
    const auto hit = physics.raycast({105.0, 50.0, 107.0}, {0.0f, -1.0f, 0.0f}, 100.0);
    GIANT_CHECK(hit && std::fabs(hit->point.y - 5.0) < 0.01);
    GIANT_CHECK(!physics.raycast({100.4, 50.0, 100.4}, {0.0f, -1.0f, 0.0f}, 100.0)); // the hole
    // Refused: no parts, a negative size, a moving height field, NaN. A
    // size of nothing is a millimetre (a sheet still collides).
    GIANT_CHECK(physics.add(BodyDesc{}) == k_no_body);
    BodyDesc sheet;
    sheet.position = {-50.0, 0.0, 0.0};
    sheet.parts.push_back({BoxShape{{1.0f, 0.0f, 1.0f}}});
    GIANT_CHECK(physics.add(sheet) != k_no_body);
    BodyDesc flat;
    flat.parts.push_back({BoxShape{{1.0f, -1.0f, 1.0f}}});
    GIANT_CHECK(physics.add(flat) == k_no_body);
    ground.motion = Motion::dynamic;
    GIANT_CHECK(physics.add(ground) == k_no_body);
    BodyDesc nan = crate({std::nan(""), 0.0, 0.0});
    GIANT_CHECK(physics.add(nan) == k_no_body);
    // Many at once: the bad one is left out, the rest go in, in order.
    std::vector<BodyDesc> many{crate({0, 5, 0}), flat, crate({3, 5, 0})};
    const std::vector<BodyId> ids = physics.add_many(many);
    GIANT_CHECK(ids.size() == 3 && ids[0] != k_no_body && ids[1] == k_no_body && ids[2] != k_no_body);
    GIANT_CHECK(physics.size() == 4);
}

// Bumpy ground, a square a metre, and where its surface is.
static double bumpy(double x, double z) {
    return 0.9 * std::sin(0.31 * x) * std::cos(0.27 * z) + 0.35 * std::sin(0.9 * x + 0.5 * z);
}
static BodyDesc bumpy_ground() {
    HeightShape bumps{257, 1.0f, {}};
    for (u32 j = 0; j < 257; ++j) {
        for (u32 i = 0; i < 257; ++i) bumps.heights.push_back(static_cast<float>(bumpy(i, j)));
    }
    BodyDesc ground;
    ground.parts.push_back({bumps});
    return ground;
}

GIANT_TEST("physics: trunks driven into bumpy ground come out on top of it, and no more than a few hop") {
    // Thinner than a square of the ground, as a hard fall leaves them: the middle line just over the
    // surface at the middle and under it wherever a bump rises, or thrown down at 15 m/s from under it.
    constexpr u32 k_trunks = k_whole ? 144 : 36;
    for (const bool thrown : {false, true}) {
        JobSystem jobs(4);
        PhysicsWorld physics(jobs);
        GIANT_CHECK(physics.add(bumpy_ground()) != k_no_body);
        std::vector<BodyId> trunks;
        for (u32 k = 0; k < k_trunks; ++k) {
            BodyDesc d;
            d.parts.push_back({CapsuleShape{7.0f, 0.25f}, {}, {}});
            d.motion = Motion::dynamic;
            d.mass = 1500.0f;
            d.friction = 0.9f;
            d.restitution = 0.05f;
            d.angular_damping = 0.8f;
            d.extra_inertia = {0.0f, 3000.0f, 0.0f};
            d.rotation = quat_from_axis_angle(Vec3{0.0f, 1.0f, 0.0f}, 2.399963f * static_cast<float>(k)) *
                         quat_from_axis_angle(Vec3{0.0f, 0.0f, 1.0f}, 0.5f * 3.14159265f);
            const double x = 20.0 + 19.0 * (k % 12) + 0.07 * k;
            const double z = 20.0 + 19.0 * (k / 12) + 0.11 * k;
            d.position = {x, bumpy(x, z) + (thrown ? -0.1 : 0.1), z};
            d.linear_velocity = {0.0f, thrown ? -15.0f : 0.0f, 0.0f};
            trunks.push_back(physics.add(d));
        }
        // After 10 seconds: how far each goes up and down in the next second, past where that brings it.
        for (u32 f = 0; f < 600; ++f) physics.step(1.0 / 60.0);
        const auto height = [&](usize i) { return physics.state(trunks[i])->position.y; };
        std::vector<double> first(trunks.size());
        for (usize i = 0; i < trunks.size(); ++i) first[i] = height(i);
        std::vector<double> last = first;
        std::vector<double> path(trunks.size(), 0.0);
        for (u32 f = 0; f < 60; ++f) {
            physics.step(1.0 / 60.0);
            for (usize i = 0; i < trunks.size(); ++i) {
                const double now = height(i);
                path[i] += std::fabs(now - last[i]);
                last[i] = now;
            }
        }
        usize hopping = 0;
        usize moving = 0;
        usize lost = 0;
        for (usize i = 0; i < trunks.size(); ++i) {
            const BodyState s = *physics.state(trunks[i]);
            hopping += path[i] - std::fabs(last[i] - first[i]) > 0.1 ? 1u : 0u;
            moving += s.active ? 1u : 0u;
            lost += s.position.y < bumpy(s.position.x, s.position.z) - 1.0 ? 1u : 0u;
        }
        std::printf("    of %u: %zu hopping, %zu moving, %zu gone through\n", k_trunks, hopping, moving, lost);
        // (Before the ground only pushed up: 85 and 20 of 144 hopping, 0 and 89 gone through. What still
        // hops starts with an end a metre deep in a slope, as no fall leaves it.)
        GIANT_CHECK(hopping <= k_trunks / 18);
        GIANT_CHECK(lost <= k_trunks / 36);
    }
}

GIANT_TEST("physics: the ground pulls nothing into it or up through it: logs in a cellar, and at the rim of a hole") {
    JobSystem jobs(2);
    PhysicsWorld physics(jobs);
    // Level ground with a hole 4 m wide from x = 20 to 24 and a cellar's floor 2.5 m under it all.
    HeightShape flat{33, 1.0f, std::vector<float>(33u * 33u, 0.0f)};
    for (u32 j = 0; j < 33; ++j) {
        for (u32 i = 21; i < 24; ++i) flat.heights[j * 33 + i] = std::nanf("");
    }
    BodyDesc ground;
    ground.parts.push_back({flat});
    GIANT_CHECK(physics.add(ground) != k_no_body);
    BodyDesc floor;
    floor.parts.push_back({BoxShape{{16.0f, 0.5f, 16.0f}}});
    floor.position = {16.0, -3.0, 16.0};
    GIANT_CHECK(physics.add(floor) != k_no_body);
    const auto log = [&](double x, double y, double z, float half, float lean) {
        BodyDesc d;
        d.parts.push_back({CapsuleShape{half, 0.25f}, {}, {}});
        d.motion = Motion::dynamic;
        d.angular_damping = 0.8f;
        d.position = {x, y, z};
        d.rotation = quat_from_axis_angle(Vec3{0.0f, 0.0f, 1.0f}, lean);
        return physics.add(d);
    };
    const BodyId level = log(8.0, -0.18, 8.0, 2.0f, 1.5708f);  // brushes it from below, all along
    const BodyId tip = log(8.0, -1.05, 16.0, 1.05f, 0.25f);    // its tip's middle line just under it
    const BodyId rim = log(20.27, 0.6, 24.0, 2.0f, -0.0873f);  // down the hole, leaning off its rim
    double rim_least = 1e9;
    double highest = -1e9; // of the two in the cellar
    for (u32 f = 0; f < 300; ++f) {
        physics.step(1.0 / 60.0);
        rim_least = std::min(rim_least, physics.state(rim)->position.x);
        highest = std::max({highest, physics.state(level)->position.y + 0.18, physics.state(tip)->position.y + 1.05});
    }
    std::printf("    the log at the rim went back %.3f m, those in the cellar up %.3f m\n", 20.27 - rim_least, highest);
    GIANT_CHECK(highest < 0.02);
    GIANT_CHECK(physics.state(level)->position.y < -2.0 && physics.state(tip)->position.y < -1.05);
    GIANT_CHECK(rim_least > 20.0);
}

GIANT_TEST("physics: a convex hull made once is scaled and mirrored without being made again; bad scales refused") {
    JobSystem jobs(2);
    PhysicsWorld physics(jobs);
    // A unit cube's corners as a hull, made once with a small round, then scaled 2, 3 and 4 along x, y, z.
    BodyDesc d;
    d.motion = Motion::kinematic;
    ConvexShape cube;
    for (int i = 0; i < 8; ++i) cube.points.push_back({(i & 1) ? 0.5f : -0.5f, (i & 2) ? 0.5f : -0.5f, (i & 4) ? 0.5f : -0.5f});
    cube.rounding = 0.001f;
    d.parts.push_back({cube, {}, {}});
    const PreparedShape unit = physics.prepare(d);
    GIANT_CHECK(unit.valid());
    const PreparedShape big = physics.scaled(unit, {2.0f, 3.0f, -4.0f}); // (mirrored along z)
    GIANT_CHECK(big.valid());
    GIANT_CHECK(!physics.scaled(unit, {0.0f, 1.0f, 1.0f}).valid() && !physics.scaled(PreparedShape{}, {1.0f, 1.0f, 1.0f}).valid());
    GIANT_CHECK(!physics.scaled(unit, {1.0f, std::nanf(""), 1.0f}).valid());
    d.position = {10.0, 0.0, 0.0};
    const std::vector<BodyId> ids = physics.add_many(std::span<const BodyDesc>(&d, 1), std::span<const PreparedShape>(&big, 1));
    GIANT_CHECK(ids.size() == 1 && ids[0] != k_no_body);
    // Its faces where the scale puts them: x 1, y 1.5, z 2 from its middle (a mirror is still the box).
    const auto hit_at = [&](DVec3 from, Vec3 way) {
        const std::optional<RayHit> h = physics.raycast(from, way, 20.0);
        return h ? h->distance : -1.0;
    };
    GIANT_CHECK(std::fabs(hit_at({0.0, 0.0, 0.0}, {1.0f, 0.0f, 0.0f}) - 9.0) < 0.01);
    GIANT_CHECK(std::fabs(hit_at({10.0, 10.0, 0.0}, {0.0f, -1.0f, 0.0f}) - 8.5) < 0.01);
    GIANT_CHECK(std::fabs(hit_at({10.0, 0.0, 10.0}, {0.0f, 0.0f, -1.0f}) - 8.0) < 0.01);
}

GIANT_TEST("physics: a hull too thin to be one collides as its box, and the parts after it keep their numbers") {
    JobSystem jobs(2);
    PhysicsWorld physics(jobs);
    BodyDesc d;
    ConvexShape cube, sliver, dot, line;
    for (int i = 0; i < 8; ++i) {
        const Vec3 c{(i & 1) ? 0.5f : -0.5f, (i & 2) ? 0.5f : -0.5f, (i & 4) ? 0.5f : -0.5f};
        cube.points.push_back(c);
        sliver.points.push_back(c * 0.0004f + Vec3{0.1f, 0.0f, 0.0f});
        dot.points.push_back({});
        line.points.push_back({c.x, 0.0f, 0.0f});
    }
    const std::array<ConvexShape, 6> shapes{cube, sliver, dot, line, cube, cube};
    for (usize i = 0; i < shapes.size(); ++i) d.parts.push_back({shapes[i], {3.0f * static_cast<float>(i), 0.0f, 0.0f}, {}});
    GIANT_CHECK(physics.add(d) != k_no_body);
    for (const u32 i : {0u, 4u, 5u}) {
        const std::optional<RayHit> h = physics.raycast({3.0 * i, 10.0, 0.0}, {0.0f, -1.0f, 0.0f}, 20.0);
        GIANT_CHECK(h && h->part == i && std::fabs(h->distance - 9.5) < 0.01);
    }
}

GIANT_TEST("physics: a ray past what falls or is pushed; its filter may ask whose a body is (Jolt's locks looked after in a debug build)") {
    JobSystem jobs(1);
    PhysicsWorld physics(jobs);
    const auto box = [&](double y, Motion motion, u64 user) {
        BodyDesc b;
        b.position = {0.0, y, 0.0};
        b.motion = motion;
        b.user = user;
        b.parts.push_back({BoxShape{{0.5f, 0.5f, 0.5f}}});
        const BodyId id = physics.add(b);
        GIANT_CHECK(id != k_no_body);
        return id;
    };
    const BodyId fixed = box(0.0, Motion::fixed, 1), lift = box(2.0, Motion::kinematic, 2), crate = box(4.0, Motion::dynamic, 3);
    PhysicsWorld::RayFilter f;
    f.accept = [&](BodyId id, u64 user) { return physics.user(id) == user; };
    const auto met = [&] {
        const std::optional<RayHit> h = physics.raycast({0.0, 10.0, 0.0}, {0.0f, -1.0f, 0.0f}, 20.0, f);
        return h ? h->body : k_no_body;
    };
    GIANT_CHECK(met() == crate);
    f.no_dynamic = true;
    GIANT_CHECK(met() == lift);
    f.fixed_only = true;
    GIANT_CHECK(met() == fixed);
}

GIANT_TEST("physics stress: short surface-only casts over rolling ground among boxes, as particles' chords") {
    // What a particle's chord costs: 2,048 short segments over a 256 x 256 height grid at 0.5 m
    // with 400 boxes standing on it (printed; the particles' cast budget is set from it).
    JobSystem jobs(2);
    PhysicsWorld physics(jobs);
    BodyDesc ground;
    HeightShape h;
    h.samples = 256;
    h.spacing = 0.5f;
    h.heights.resize(256u * 256u);
    for (u32 j = 0; j < 256; ++j) {
        for (u32 i = 0; i < 256; ++i) {
            h.heights[j * 256 + i] = 2.0f * std::sin(0.07f * static_cast<float>(i)) * std::cos(0.05f * static_cast<float>(j));
        }
    }
    ground.position = {-64.0, 0.0, -64.0};
    ground.parts.push_back({h});
    GIANT_CHECK(physics.add(ground) != k_no_body);
    for (u32 k = 0; k < 400; ++k) {
        BodyDesc box;
        box.position = {-50.0 + 5.0 * static_cast<double>(k % 20), 2.5, -50.0 + 5.0 * static_cast<double>(k / 20)};
        box.parts.push_back({BoxShape{{0.5f, 1.0f, 0.5f}}});
        GIANT_CHECK(physics.add(box) != k_no_body);
    }
    physics.step(1.0 / 60.0);
    PhysicsWorld::RayFilter surfaces;
    surfaces.surfaces_only = true;
    u32 met = 0;
    u32 state = 12345;
    const auto next = [&] {
        state = state * 1664525u + 1013904223u;
        return static_cast<float>(state >> 8) / 16777216.0f;
    };
    constexpr u32 k_casts = 2048;
    const auto start = std::chrono::steady_clock::now();
    for (u32 c = 0; c < k_casts; ++c) {
        const DVec3 from{-40.0 + 80.0 * next(), 1.0 + 3.0 * next(), -40.0 + 80.0 * next()};
        const Vec3 way = normalize_or_zero(Vec3{next() - 0.5f, next() - 0.8f, next() - 0.5f});
        if (physics.raycast(from, way, 0.3 + 1.7 * static_cast<double>(next()), surfaces)) ++met;
    }
    const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
    std::printf("[stress] %u surface-only casts, %u met: %.2f ms (%.2f us a cast)\n", k_casts, met, ms, 1000.0 * ms / k_casts);
    GIANT_CHECK(met > 0 && met < k_casts);
}

GIANT_TEST("physics stress: thousands of bodies over the edge of the world lie asleep under it, and none that has ground to come to is let lie") {
    JobSystem jobs(2);
    PhysicsWorld physics(jobs);
    GIANT_CHECK(!physics.fall_floor()); // (nothing fixed: nothing to have fallen from)
    GIANT_CHECK(physics.add(ground_box()) != k_no_body);
    GIANT_CHECK(std::fabs(*physics.fall_floor() + 201.0) < 0.1); // 200 m under the box's foot
    std::vector<BodyDesc> descs;
    std::vector<bool> falls;
    for (int i = 0; i < 2000; ++i) {
        const bool over = i % 2 == 0;
        const double row = static_cast<double>(i % 50), line = static_cast<double>(i / 50);
        BodyDesc d = crate({over ? 60.0 + 1.5 * row : -45.0 + 1.8 * row, 2.0 + 2.0 * static_cast<double>(i % 7), -36.0 + 1.8 * line});
        d.linear_velocity = {over ? 3.0f : 0.0f, over ? static_cast<float>(i % 40) : 0.0f, 0.0f};
        descs.push_back(d);
        falls.push_back(over);
    }
    // From a long way up, onto the ground.
    descs.push_back(crate({0.0, 100.0, 46.0}));
    falls.push_back(false);
    // A shelf 100 m down the abyss, over the floor: what comes to it rests on it.
    BodyDesc shelf = ground_box();
    shelf.position = {0.0, -100.0, 300.0};
    GIANT_CHECK(physics.add(shelf) != k_no_body);
    GIANT_CHECK(std::fabs(*physics.fall_floor() + 301.0) < 0.1);
    descs.push_back(crate({0.0, 5.0, 300.0}));
    falls.push_back(false);
    const std::vector<BodyId> ids = physics.add_many(descs);
    double falling_ms = 0.0;
    for (int i = 0; i < 60 * 50; ++i) {
        physics.step(1.0 / 60.0);
        if (i < 120) falling_ms = std::max(falling_ms, physics.stats().last_step_ms);
    }
    u32 wrong = 0, awake = 0, expected = 0;
    for (usize i = 0; i < ids.size(); ++i) {
        const BodyState s = *physics.state(ids[i]);
        awake += s.active ? 1u : 0u;
        expected += falls[i] ? 1u : 0u;
        wrong += (s.position.y < -301.0) != falls[i] ? 1u : 0u;
    }
    std::printf("    %u of %zu went over the edge, %llu let lie; %u where they should not be, %u awake; the last step %.3f ms\n", expected, ids.size(),
                static_cast<unsigned long long>(physics.stats().fallen), wrong, awake, physics.stats().last_step_ms);
    GIANT_CHECK(wrong == 0 && awake == 0 && physics.stats().active == 0);
    GIANT_CHECK(physics.stats().fallen == expected);
    // Moved back over the ground it falls and rests as any; pushed where it lies it is let lie again.
    physics.set_transform(ids[0], {0.0, 3.0, 0.0}, {});
    physics.set_velocity(ids[2], {0.0f, 20.0f, 0.0f}, {});
    physics.set_transform(ids[2], {500.0, -400.0, 0.0}, {});
    for (int i = 0; i < 600; ++i) physics.step(1.0 / 60.0);
    GIANT_CHECK(physics.state(ids[0])->position.y > 0.0 && !physics.state(ids[2])->active);
    // Moved where it lay it is counted once.
    GIANT_CHECK(physics.stats().fallen == expected);
    physics.clear();
    GIANT_CHECK(!physics.fall_floor()); // (nothing fixed)
}

GIANT_TEST("physics stress: ground, a lift or the sea found lower down than all before takes those let lie back, and crates poured over one edge for a minute cost no more the longer it goes on") {
    JobSystem jobs(2);
    // High ground alone: what goes over its edge lies 200 m under it, until there is ground lower down.
    for (int kind = 0; kind < 4; ++kind) {
        PhysicsWorld physics(jobs);
        BodyDesc high = ground_box();
        high.position = {0.0, 300.0, 0.0};
        GIANT_CHECK(physics.add(high) != k_no_body);
        BodyDesc other = ground_box();
        other.position = {500.0, 250.0, 0.0};
        if (kind == 2) other.motion = Motion::kinematic;
        const BodyId slab = physics.add(other);
        std::vector<BodyDesc> descs;
        for (int i = 0; i < 200; ++i) descs.push_back(crate({492.0 + 0.8 * (i % 20), 240.0 - 5.0 * (i / 20), 0.0}));
        for (BodyDesc& d : descs) d.mass = 400.0f; // (they float)
        const std::vector<BodyId> ids = physics.add_many(descs);
        for (int i = 0; i < 900; ++i) physics.step(1.0 / 60.0);
        GIANT_CHECK(physics.stats().fallen == ids.size() && physics.stats().active == 0);
        for (const BodyId id : ids) GIANT_CHECK(physics.state(id)->position.y < 49.1);
        const double lands = -150.0;
        world::Water sea;
        sea.kind = world::WaterKind::sea;
        sea.level = static_cast<float>(lands);
        if (kind == 0) { // new ground
            other.position.y = lands;
            GIANT_CHECK(physics.add(other) != k_no_body);
        } else if (kind == 1) { // ground moved
            physics.set_transform(slab, {500.0, lands, 0.0}, {});
        } else if (kind == 2) { // a lift, 2 m a step
            for (double y = 250.0; y >= lands; y -= 2.0) {
                physics.move_kinematic(slab, {500.0, y, 200.0}, {});
                physics.step(1.0 / 60.0);
            }
            for (double z = 200.0; z >= 0.0; z -= 2.0) { // (and in under them as they fall)
                physics.move_kinematic(slab, {500.0, lands, z}, {});
                physics.step(1.0 / 60.0);
            }
        } else {
            physics.set_water(std::span<const world::Water>(&sea, 1));
        }
        for (int i = 0; i < 1800; ++i) physics.step(1.0 / 60.0);
        u32 there = 0;
        for (const BodyId id : ids) there += physics.state(id)->position.y > lands - 3.0 ? 1u : 0u;
        const u32 on_ground = static_cast<u32>(physics.stats().fallen);
        std::printf("    lower down now: %s: %u of %zu came to it, %u let lie\n",
                    kind == 0 ? "ground" : kind == 1 ? "ground moved" : kind == 2 ? "a lift" : "the sea", there, ids.size(), on_ground);
        // (A few roll off the slab's edge, on again.)
        GIANT_CHECK(there + on_ground == ids.size() && there >= 190);
    }
    // Crates over one edge, one a step: those that lie there are in no one's way.
    PhysicsWorld physics(jobs);
    GIANT_CHECK(physics.add(ground_box()) != k_no_body);
    std::vector<BodyId> poured;
    double first = 0.0, last = 0.0;
    u32 most = 0;
    constexpr int k_poured = k_whole ? 3600 : 1500;
    for (int i = 0; i < k_poured; ++i) {
        poured.push_back(physics.add(crate({100.0 + 0.3 * (i % 7), -100.0, 0.3 * (i % 5)})));
        physics.step(1.0 / 60.0);
        if (i >= 600 && i < 1200) first += physics.stats().last_step_ms / 600.0;
        if (i >= k_poured - 600) last += physics.stats().last_step_ms / 600.0;
        if (i >= 600) most = std::max(most, physics.stats().active);
    }
    std::printf("    a crate a step over one edge: %.2f ms a step in the second ten seconds, %.2f in the last, %u awake at most\n", first, last, most);
    GIANT_CHECK(most < 700); // (as many as fall at a time)
    for (int i = 0; i < 600; ++i) physics.step(1.0 / 60.0);
    GIANT_CHECK(physics.stats().active == 0 && physics.stats().fallen == poured.size());
}

GIANT_TEST("physics stress: bricks, planks, balls and odd things flung about a thin-walled room at up to 150 m/s stay in it") {
    JobSystem jobs(2);
    constexpr double k_room = 10.0;
    const char* names[] = {"bricks", "planks", "crates", "balls", "two plates"};
    u32 out = 0, flung = 0;
    const std::string seed_text = environment_path("GIANT_ROOM_SEED").string();
    const u32 first = seed_text.empty() ? 11u : static_cast<u32>(std::strtoul(seed_text.c_str(), nullptr, 10));
    for (int kind = 0; kind < 5; ++kind) {
        for (const float speed : {10.0f, 40.0f, 150.0f}) {
#ifndef NDEBUG
            if (speed < 30.0f || (speed > 50.0f && kind > 1)) continue;
#endif
            std::mt19937 rng(static_cast<u32>(kind) + first);
            const auto unit = [&] { return static_cast<float>(rng() % 20001) * 0.0001f - 1.0f; };
            PhysicsWorld physics(jobs);
            // Walls, floor and ceiling 20 cm thick.
            for (int axis = 0; axis < 3; ++axis) {
                for (const double side : {-1.0, 1.0}) {
                    BodyDesc wall;
                    const float wide = static_cast<float>(k_room) + 0.4f;
                    wall.parts.push_back({BoxShape{{axis == 0 ? 0.1f : wide, axis == 1 ? 0.1f : wide, axis == 2 ? 0.1f : wide}}, {}, {}});
                    const double at = side * (k_room + 0.1);
                    wall.position = {axis == 0 ? at : 0.0, axis == 1 ? at : 0.0, axis == 2 ? at : 0.0};
                    GIANT_CHECK(physics.add(wall) != k_no_body);
                }
            }
            std::vector<BodyDesc> descs;
            for (int i = 0; i < 343; ++i) {
                BodyDesc d;
                d.motion = Motion::dynamic;
                if (kind == 0) d.parts.push_back({BoxShape{{0.1f, 0.05f, 0.05f}}, {}, {}});
                if (kind == 1) d.parts.push_back({BoxShape{{1.0f, 0.02f, 0.1f}}, {}, {}});
                if (kind == 2) d.parts.push_back({BoxShape{{0.5f, 0.5f, 0.5f}}, {}, {}});
                if (kind == 3) d.parts.push_back({SphereShape{0.06f}, {}, {}});
                if (kind == 4) {
                    d.parts.push_back({BoxShape{{0.1f, 0.05f, 0.05f}}, {}, {}});
                    d.parts.push_back({BoxShape{{0.02f, 0.3f, 0.3f}}, {0.3f, 0.0f, 0.0f}, {}});
                }
                d.position = {2.4 * (i % 7 - 3), 2.4 * (i / 7 % 7 - 3), 2.4 * (i / 49 - 3)};
                d.rotation = quat_from_axis_angle(normalize_or_zero(Vec3{unit(), unit(), unit() + 0.01f}), 3.0f * unit());
                d.linear_velocity = normalize_or_zero(Vec3{unit(), unit(), unit() + 0.01f}) * speed;
                d.angular_velocity = Vec3{unit(), unit(), unit()} * 10.0f;
                descs.push_back(std::move(d));
            }
            const std::vector<BodyId> ids = physics.add_many(descs);
            for (int i = 0; i < 300; ++i) physics.step(1.0 / 60.0);
            u32 gone = 0;
            for (const BodyId id : ids) {
                // (The two plates' middle is off their origin, by their volumes.)
                const BodyState b = *physics.state(id);
                const Vec3 middle = rotate(b.rotation, Vec3{kind == 4 ? 0.2634f : 0.0f, 0.0f, 0.0f});
                const DVec3 p = b.position + DVec3{middle.x, middle.y, middle.z};
                gone += std::fabs(p.x) > k_room + 0.1 || std::fabs(p.y) > k_room + 0.1 || std::fabs(p.z) > k_room + 0.1 ? 1u : 0u;
            }
            if (gone > 0) std::printf("    %s at %.0f m/s: %u of %zu out\n", names[kind], static_cast<double>(speed), gone, ids.size());
            out += gone;
            flung += static_cast<u32>(ids.size());
        }
    }
    std::printf("    %u of %u flung about a room went through its walls\n", out, flung);
    // (A few at 150 m/s, two plates by their middles at that: a build may differ. Half got out before.)
    GIANT_CHECK(out <= 8);
}

GIANT_TEST("physics stress: rubble thrown over uneven ground and kerbs neither goes under nor hangs still in it at speed, and comes to rest") {
    JobSystem jobs(2);
    const auto hill = [](double x, double z) {
        return static_cast<float>(0.5 * std::sin(x * 0.35) * std::cos(z * 0.3) + 0.08 * std::sin(x * 1.7 + z));
    };
    const std::string seed_text = environment_path("GIANT_ROOM_SEED").string();
    const u32 first = seed_text.empty() ? 11u : static_cast<u32>(std::strtoul(seed_text.c_str(), nullptr, 10));
    for (const bool kerbs : {false, true}) {
        for (const float speed : {0.0f, 12.0f, 40.0f}) {
            std::mt19937 rng(first);
            const auto unit = [&] { return static_cast<float>(rng() % 20001) * 0.0001f - 1.0f; };
            PhysicsWorld physics(jobs);
            BodyDesc ground;
            if (kerbs) { // slabs, every other one 3 cm higher
                for (int i = 0; i < 128; ++i) {
                    BodyDesc slab;
                    slab.parts.push_back({BoxShape{{1.0f, 0.5f, 128.0f}}, {}, {}});
                    slab.position = {2.0 * i - 127.0, i % 2 == 0 ? -0.5 : -0.47, 0.0};
                    GIANT_CHECK(physics.add(slab) != k_no_body);
                }
            } else {
                HeightShape field{257, 1.0f, {}};
                field.heights.resize(257u * 257u);
                for (u32 z = 0; z < 257; ++z) {
                    for (u32 x = 0; x < 257; ++x) field.heights[z * 257 + x] = hill(x - 128.0, z - 128.0);
                }
                ground.parts.push_back({field, {}, {}});
                ground.position = {-128.0, 0.0, -128.0};
                GIANT_CHECK(physics.add(ground) != k_no_body);
            }
            const Vec3 halves[] = {{0.1f, 0.05f, 0.05f}, {0.15f, 0.01f, 0.15f}, {0.6f, 0.02f, 0.1f}, {0.25f, 0.25f, 0.25f}};
            std::vector<BodyDesc> descs;
            for (int i = 0; i < (k_whole ? 1000 : 300); ++i) {
                BodyDesc d;
                d.motion = Motion::dynamic;
                d.parts.push_back({BoxShape{halves[i % 4]}, {}, {}});
                d.position = {1.6 * (i % 40) - 32.0, 2.0 + 0.3 * static_cast<double>(unit()), 1.6 * (i / 40) - 20.0};
                d.linear_velocity = normalize_or_zero(Vec3{unit(), 0.0f, unit() + 0.001f}) * speed;
                d.angular_velocity = Vec3{unit(), unit(), 0.0f} * 3.0f;
                descs.push_back(std::move(d));
            }
            const std::vector<BodyId> ids = physics.add_many(descs);
            std::vector<DVec3> was(ids.size());
            std::vector<int> still(ids.size(), 0);
            std::vector<char> gone(ids.size(), 0);
            int longest = 0;
            for (int step = 0; step < 900; ++step) {
                physics.step(1.0 / 60.0);
                for (usize i = 0; i < ids.size(); ++i) {
                    const BodyState b = *physics.state(ids[i]);
                    const DVec3 by = b.position - was[i];
                    const bool hangs = length(b.linear_velocity) > 0.7f && by.x * by.x + by.y * by.y + by.z * by.z < 1e-8;
                    still[i] = hangs ? still[i] + 1 : 0;
                    longest = std::max(longest, still[i]);
                    was[i] = b.position;
                    // (Gone under it, not off its edge.)
                    const DVec3& p = b.position;
                    if (std::fabs(p.x) < 126.0 && std::fabs(p.z) < 126.0 &&
                        p.y < (kerbs ? -0.2 : static_cast<double>(hill(p.x, p.z)) - 0.5)) {
                        gone[i] = 1;
                    }
                }
            }
            const u32 under = static_cast<u32>(std::count(gone.begin(), gone.end(), char{1}));
            std::printf("    %s, %2.0f m/s: %u of %zu under it, at most %d steps still at speed, %u awake after 15 s\n", kerbs ? "kerbs" : "hills",
                        static_cast<double>(speed), under, ids.size(), longest, physics.stats().active);
            GIANT_CHECK(under <= (k_whole ? 20 : 6) && longest < 15 && physics.stats().active <= 5);
        }
    }
}

GIANT_TEST("physics: bricks asleep by a thin wall, struck by heavy balls, do not go through it in the step that wakes them") {
    JobSystem jobs(1);
    for (const float speed : {10.0f, 20.0f, 40.0f}) {
        PhysicsWorld physics(jobs);
        GIANT_CHECK(physics.add(ground_box()) != k_no_body);
        const double top = 0.0;
        BodyDesc wall;
        wall.parts.push_back({BoxShape{{0.1f, 2.0f, 50.0f}}, {}, {}});
        wall.position = {0.22, top + 2.0, 0.0};
        GIANT_CHECK(physics.add(wall) != k_no_body);
        std::vector<BodyId> bricks;
        for (int i = 0; i < 100; ++i) {
            BodyDesc d;
            d.motion = Motion::dynamic;
            d.parts.push_back({BoxShape{{0.1f, 0.05f, 0.05f}}, {}, {}});
            d.position = {0.0, top + 0.05, 0.9 * i - 45.0};
            bricks.push_back(physics.add(d));
        }
        for (int i = 0; i < 120; ++i) physics.step(1.0 / 60.0);
        GIANT_CHECK(physics.stats().active == 0);
        for (int i = 0; i < 100; ++i) {
            BodyDesc d;
            d.motion = Motion::dynamic;
            d.parts.push_back({SphereShape{0.25f}, {}, {}});
            d.mass = 80.0f;
            d.position = {-0.4 - static_cast<double>(speed) / 60.0 * (1.0 + 0.1 * (i % 10)), top + 0.3, 0.9 * i - 45.0};
            d.linear_velocity = {speed, -1.0f, 0.0f};
            GIANT_CHECK(physics.add(d) != k_no_body);
        }
        for (int i = 0; i < 120; ++i) physics.step(1.0 / 60.0);
        int through = 0;
        for (const BodyId id : bricks) through += physics.state(id)->position.x > 0.32 ? 1 : 0;
        std::printf("    struck at %.0f m/s: %d of %zu bricks through the wall\n", static_cast<double>(speed), through, bricks.size());
        GIANT_CHECK(through <= 2);
    }
}

GIANT_TEST("physics stress: a foot, a hand and a swung leg at up to 80 m/s take what they meet along, not through walls or the ground") {
    JobSystem jobs(1);
    // Swept over bricks and cubes lying asleep, in the open and up to a thin wall.
    for (const bool wall : {false, true}) {
        for (const float speed : {5.0f, 10.0f, 20.0f, 40.0f, 80.0f}) {
            PhysicsWorld physics(jobs);
            BodyDesc ground;
            ground.parts.push_back({BoxShape{{200.0f, 0.5f, 50.0f}}, {0.0f, -0.5f, 0.0f}, {}});
            GIANT_CHECK(physics.add(ground) != k_no_body);
            if (wall) {
                BodyDesc d;
                d.parts.push_back({BoxShape{{0.1f, 2.0f, 20.0f}}, {}, {}});
                d.position = {5.5, 2.0, 0.0};
                GIANT_CHECK(physics.add(d) != k_no_body);
            }
            BodyDesc foot;
            foot.motion = Motion::kinematic;
            foot.parts.push_back({BoxShape{{0.2f, 1.5f, 4.0f}}, {}, {}});
            foot.position = {-3.0, 1.51, 0.0};
            const BodyId sole = physics.add(foot);
            std::vector<BodyId> ids;
            for (int i = 0; i < 100; ++i) {
                BodyDesc d;
                d.motion = Motion::dynamic;
                const Vec3 half = i % 2 == 0 ? Vec3{0.1f, 0.05f, 0.05f} : Vec3{0.08f, 0.08f, 0.08f};
                d.parts.push_back({BoxShape{half}, {}, {}});
                d.position = {0.6 * (i % 5), static_cast<double>(half.y) + 0.001, 0.35 * (i / 5) - 3.3};
                ids.push_back(physics.add(d));
            }
            for (int i = 0; i < 60; ++i) physics.step(1.0 / 60.0);
            double x = -3.0;
            while (x < 5.0) {
                x = std::min(5.0, x + static_cast<double>(speed) / 60.0);
                physics.move_kinematic(sole, {x, 1.51, 0.0}, {});
                physics.step(1.0 / 60.0);
            }
            int behind = 0, under = 0, past = 0;
            float fastest = 0.0f;
            for (const BodyId id : ids) {
                const BodyState b = *physics.state(id);
                behind += b.position.x < x - 0.2 ? 1 : 0;
                under += b.position.y < -0.05 ? 1 : 0;
                past += wall && b.position.x > 5.6 ? 1 : 0;
                fastest = std::max(fastest, length(b.linear_velocity));
            }
            for (int i = 0; i < 900; ++i) physics.step(1.0 / 60.0);
            std::printf("    foot at %2.0f m/s%s: %d of %zu left behind, %d under the ground, %d through the wall, fastest %.0f, %u awake after\n",
                        static_cast<double>(speed), wall ? " to a wall" : "", behind, ids.size(), under, past, static_cast<double>(fastest),
                        physics.stats().active);
            // (Pressed to the wall by a foot that comes on, they give way to it.)
            GIANT_CHECK(under == 0 && past == 0 && fastest < 1.6f * speed && physics.stats().active == 0);
            GIANT_CHECK(behind <= 5);
        }
    }
    // A leg swung from the hip into a pile: it flies, and the leg's strikes are heard of.
    for (const float turn : {15.0f, 30.0f}) {
        PhysicsWorld physics(jobs);
        GIANT_CHECK(physics.add(ground_box()) != k_no_body);
        BodyDesc d;
        d.motion = Motion::kinematic;
        d.parts.push_back({CapsuleShape{1.3f, 0.2f}, {0.0f, -1.5f, 0.0f}, {}});
        d.position = {0.0, 3.1, 0.0};
        float angle = -1.2f;
        d.rotation = quat_from_axis_angle({0.0f, 0.0f, 1.0f}, angle);
        const BodyId leg = physics.add(d);
        std::vector<BodyId> pile;
        for (int i = 0; i < 120; ++i) {
            BodyDesc brick;
            brick.motion = Motion::dynamic;
            brick.parts.push_back({BoxShape{{0.1f, 0.05f, 0.05f}}, {}, {}});
            brick.position = {0.6 + 0.22 * (i % 4), 0.05 + 0.101 * (i / 24), 0.12 * (i / 4 % 6) - 0.3};
            brick.mass = 4.0f;
            pile.push_back(physics.add(brick));
        }
        for (int i = 0; i < 60; ++i) physics.step(1.0 / 60.0);
        usize heard = 0;
        while (angle < 1.2f) {
            angle += turn / 60.0f;
            physics.move_kinematic(leg, {0.0, 3.1, 0.0}, quat_from_axis_angle({0.0f, 0.0f, 1.0f}, angle));
            physics.step(1.0 / 60.0);
            for (const ContactHit& h : physics.hits()) heard += h.a == leg || h.b == leg ? 1u : 0u;
        }
        double mean = 0.0;
        for (const BodyId id : pile) mean += static_cast<double>(length(physics.state(id)->linear_velocity)) / 120.0;
        std::printf("    leg swung at %.0f rad/s: the pile flies at %.1f m/s in the mean, %zu strikes heard\n", static_cast<double>(turn), mean, heard);
        GIANT_CHECK(mean > 0.5 * static_cast<double>(turn) && heard > 15); // (0.24 of it before)
    }
}

GIANT_TEST("physics stress: ragdolls kicked, swatted and lifted at up to 80 m/s go whole, in front, and keep their joints") {
    JobSystem jobs(1);
    for (int kind = 0; kind < 3; ++kind) { // lying, kicked; in the air, swatted; lying on a hand that goes up
        for (const float speed : {10.0f, 20.0f, 40.0f, 80.0f}) {
            PhysicsWorld physics(jobs);
            BodyDesc ground;
            ground.parts.push_back({BoxShape{{200.0f, 0.5f, 50.0f}}, {0.0f, -0.5f, 0.0f}, {}});
            GIANT_CHECK(physics.add(ground) != k_no_body);
            const bool up = kind == 2;
            const double high = kind == 1 ? 10.0 : 0.0;
            BodyDesc d;
            d.motion = Motion::kinematic;
            d.parts.push_back({BoxShape{up ? Vec3{3.0f, 0.2f, 25.0f} : Vec3{0.4f, 1.5f, 25.0f}}, {}, {}});
            d.position = up ? DVec3{0.0, 20.0, 0.0} : DVec3{-4.0, high + 1.505, 0.0};
            const BodyId hand = physics.add(d);
            std::vector<RagdollId> dolls;
            for (int i = 0; i < (k_whole ? 20 : 8); ++i) {
                dolls.push_back(physics.add_ragdoll(doll({0.0, up ? 20.6 : high + (kind == 0 ? 0.4 : 1.2), 2.0 * i - 20.0}, 0.7f * static_cast<float>(i))));
            }
            if (kind == 0) {
                for (int i = 0; i < 400; ++i) physics.step(1.0 / 60.0);
            }
            double way = 0.0;
            float widest = 0.0f;
            while (way < 10.0) {
                way += static_cast<double>(speed) / 60.0;
                physics.move_kinematic(hand, d.position + (up ? DVec3{0.0, way, 0.0} : DVec3{way, 0.0, 0.0}), {});
                physics.step(1.0 / 60.0);
                for (const RagdollId id : dolls) widest = std::max(widest, widest_joint(physics, id));
            }
            int whole = 0;
            for (const RagdollId id : dolls) {
                bool in_front = true;
                for (const BodyId b : physics.ragdoll_bodies(id)) {
                    const DVec3 p = physics.state(b)->position;
                    in_front = in_front && (up ? p.y > d.position.y + way - 0.2 : p.x > d.position.x + way - 0.4);
                }
                whole += in_front ? 1 : 0;
            }
            for (int i = 0; i < 900; ++i) physics.step(1.0 / 60.0);
            float later = 0.0f;
            for (const RagdollId id : dolls) later = std::max(later, widest_joint(physics, id));
            std::printf("    %s at %2.0f m/s: %d of %zu whole in front of it, joints %.2f m apart at most, %.3f later\n",
                        kind == 0 ? "kicked" : kind == 1 ? "swatted" : "lifted ", static_cast<double>(speed), whole, dolls.size(),
                        static_cast<double>(widest), static_cast<double>(later));
            // (Before: at 40 m/s and more it went through every one, joints up to 1.5 m apart.)
            // (KNOWN, as before: a limb tangled in the fall stays 0.2 m off its joint.)
            GIANT_CHECK(4 * whole >= 3 * static_cast<int>(dolls.size()) && widest < (up && speed > 40.0f ? 1.6f : 0.8f) && later < 0.35f);
        }
    }
}

GIANT_TEST("physics stress: 120 fast movers through each other, 1,500 things and 25 ragdolls: the same outcome on any number of threads") {
    u64 first = 0;
    usize first_heard = 0;
    for (const u32 threads : {1u, 2u, 4u, 4u}) {
        JobSystem jobs(threads);
        PhysicsWorld physics(jobs);
        GIANT_CHECK(physics.add(ground_box()) != k_no_body);
        std::vector<BodyDesc> loose;
        for (int i = 0; i < 1500; ++i) {
            BodyDesc d;
            d.motion = Motion::dynamic;
            d.parts.push_back({BoxShape{i % 3 == 0 ? Vec3{0.08f, 0.05f, 0.05f} : Vec3{0.1f, 0.05f, 0.1f}}, {}, {}});
            d.position = {(i % 30) * 0.7 - 10.0, 0.06 + (i / 900) * 0.11, (i / 30 % 30) * 0.7 - 10.0};
            loose.push_back(d);
        }
        std::vector<BodyId> ids = physics.add_many(loose);
        for (int i = 0; i < 25; ++i) {
            const RagdollId id = physics.add_ragdoll(doll({(i % 5) * 4.0 - 8.0, 0.6, (i / 5) * 4.0 - 8.0}, 0.7f * static_cast<float>(i)));
            for (const BodyId b : physics.ragdoll_bodies(id)) ids.push_back(b);
        }
        const auto post = [](int i) { return DVec3{(i % 10) * 2.0 - 9.0, 0.0, (i / 10) * 3.0 - 9.0}; };
        std::vector<BodyId> limbs;
        for (int k = 0; k < 120; ++k) {
            BodyDesc d;
            d.motion = Motion::kinematic;
            d.parts.push_back({BoxShape{k < 60 ? Vec3{0.15f, 1.0f, 0.4f} : Vec3{0.4f, 1.0f, 0.1f}}, {}, {}});
            d.position = post(k % 60) + DVec3{0.0, 3.0, 0.0};
            limbs.push_back(physics.add(d));
        }
        for (int i = 0; i < 100; ++i) physics.step(1.0 / 60.0);
        usize heard = 0;
        for (int step = 0; step < (k_whole ? 150 : 50); ++step) {
            for (int k = 0; k < 120; ++k) {
                const int i = k % 60;
                if ((step / 20 + k) % 3 == 0) continue; // (stood still, let go of and moved again: sent in another order)
                const DVec3 at = post(i) + DVec3{3.0 * std::sin(step * 0.25 + i), 1.1, 3.0 * std::cos(step * 0.23 + i)};
                physics.move_kinematic(limbs[static_cast<usize>(k)], at,
                                       quat_from_axis_angle({0.0f, 1.0f, 0.0f}, 0.1f * static_cast<float>(step) + static_cast<float>(i) + 0.5f * static_cast<float>(k / 60)));
            }
            physics.step(1.0 / 60.0);
            heard += physics.hits().size();
            // (Taken out and made again: the engine's order of what is awake is then another than that of the ids.)
            for (usize k = 0; k < 6; ++k) {
                const usize i = (static_cast<usize>(step) * 37 + k * 211) % loose.size();
                physics.remove(ids[i]);
                ids[i] = physics.add(loose[i]);
            }
            const usize limb = static_cast<usize>(step) * 7 % limbs.size();
            BodyDesc again;
            again.motion = Motion::kinematic;
            again.parts.push_back({BoxShape{limb < 60 ? Vec3{0.15f, 1.0f, 0.4f} : Vec3{0.4f, 1.0f, 0.1f}}, {}, {}});
            again.position = physics.state(limbs[limb])->position;
            physics.remove(limbs[limb]);
            limbs[limb] = physics.add(again);
        }
        u64 hash = 1469598103934665603ull;
        const auto mix = [&](double v) { hash = (hash ^ std::bit_cast<u64>(v)) * 1099511628211ull; };
        bool finite = true;
        for (const BodyId id : ids) {
            const BodyState b = *physics.state(id);
            finite = finite && std::isfinite(b.position.x) && std::isfinite(b.position.y) && std::isfinite(b.position.z);
            mix(b.position.x);
            mix(b.position.y);
            mix(b.position.z);
        }
        std::printf("    %u threads: %016llx, %zu strikes heard\n", threads, static_cast<unsigned long long>(hash), heard);
        if (first == 0) {
            first = hash;
            first_heard = heard;
        }
        GIANT_CHECK(finite && hash == first && heard == first_heard && heard > (k_whole ? 1000u : 200u));
    }
}

GIANT_TEST("physics stress: ragdolls kicked at a thin wall and clipped by a finger: none through the wall, no joint torn") {
    JobSystem jobs(1);
    for (const float speed : {5.0f, 20.0f, 40.0f, 80.0f}) {
        PhysicsWorld physics(jobs);
        BodyDesc ground;
        ground.parts.push_back({BoxShape{{200.0f, 0.5f, 50.0f}}, {0.0f, -0.5f, 0.0f}, {}});
        GIANT_CHECK(physics.add(ground) != k_no_body);
        BodyDesc wall;
        wall.parts.push_back({BoxShape{{0.1f, 5.0f, 50.0f}}, {}, {}});
        wall.position = {3.0, 5.0, 0.0};
        GIANT_CHECK(physics.add(wall) != k_no_body);
        BodyDesc foot;
        foot.motion = Motion::kinematic;
        foot.parts.push_back({BoxShape{{0.4f, 1.5f, 25.0f}}, {}, {}});
        foot.position = {-3.0, 1.505, 0.0};
        const BodyId sole = physics.add(foot);
        std::vector<RagdollId> dolls;
        for (int i = 0; i < 20; ++i) dolls.push_back(physics.add_ragdoll(doll({0.0, 0.8, 2.0 * i - 20.0}, 0.7f * static_cast<float>(i))));
        for (int i = 0; i < 200; ++i) physics.step(1.0 / 60.0);
        double x = -3.0;
        while (x < 1.6) { // (0.9 m short of the wall)
            x = std::min(1.6, x + static_cast<double>(speed) / 60.0);
            physics.move_kinematic(sole, {x, 1.505, 0.0}, {});
            physics.step(1.0 / 60.0);
        }
        for (int i = 0; i < 300; ++i) physics.step(1.0 / 60.0);
        int past = 0;
        float widest = 0.0f;
        for (const RagdollId id : dolls) {
            bool out = false;
            for (const BodyId b : physics.ragdoll_bodies(id)) out = out || physics.state(b)->position.x > 3.0 || physics.state(b)->position.y < -0.1;
            past += out ? 1 : 0;
            widest = std::max(widest, widest_joint(physics, id));
        }
        std::printf("    at the wall at %2.0f m/s: %d of %zu with a bone through it or the ground, joints %.3f m apart after\n", static_cast<double>(speed), past,
                    dolls.size(), static_cast<double>(widest));
        GIANT_CHECK(past == 0 && widest < 0.35f);
    }
    // A thin finger past one in the air: it catches a limb, or half of it.
    std::mt19937 random(environment_path("GIANT_PHYSICS_SEED").empty() ? 7u : static_cast<u32>(std::stoul(environment_path("GIANT_PHYSICS_SEED").string())));
    std::uniform_real_distribution<float> any(-1.0f, 1.0f);
    for (const float speed : {10.0f, 20.0f, 40.0f}) {
        float widest = 0.0f;
        int wide = 0;
        for (int k = 0; k < (k_whole ? 100 : 25); ++k) {
            PhysicsWorld physics(jobs);
            BodyDesc d;
            d.motion = Motion::kinematic;
            d.parts.push_back({CapsuleShape{1.5f, 0.1f}, {}, {}});
            d.position = {-3.0, 21.1 + 0.7 * static_cast<double>(any(random)), 0.3 * static_cast<double>(any(random))};
            d.rotation = quat_from_axis_angle(normalize_or_zero(Vec3{any(random) + 1.1f, any(random), any(random)}), 1.5f + 1.5f * any(random));
            const BodyId finger = physics.add(d);
            const RagdollId id = physics.add_ragdoll(doll({0.0, 21.02, 0.0}, 3.0f * any(random)));
            float most = 0.0f;
            for (double way = 0.0; way < 7.0; way += static_cast<double>(speed) / 60.0) {
                physics.move_kinematic(finger, d.position + DVec3{way, 0.0, 0.0}, d.rotation);
                physics.step(1.0 / 60.0);
                most = std::max(most, widest_joint(physics, id));
            }
            widest = std::max(widest, most);
            wide += most > 0.5f ? 1 : 0;
        }
        std::printf("    clipped by a finger at %2.0f m/s: joints %.2f m apart at most, %d over half a metre\n", static_cast<double>(speed),
                    static_cast<double>(widest), wide);
        GIANT_CHECK(widest < 1.1f && 10 * wide <= (k_whole ? 100 : 25));
    }
}

GIANT_TEST("physics stress: a person moving about in a hand that goes at 10 to 40 m/s stays in it, moves as in one at rest, and is not thrown") {
    JobSystem jobs(1);
    for (const bool up : {false, true}) {
        float at_rest = 0.0f;
        for (const float speed : {0.0f, 10.0f, 15.0f, 20.0f, 40.0f}) {
            PhysicsWorld physics(jobs);
            BodyDesc d;
            d.motion = Motion::kinematic;
            d.position = {0.0, 200.0, 0.0};
            d.parts.push_back({BoxShape{{1.5f, 0.2f, 1.5f}}, {0.0f, -0.2f, 0.0f}, {}});
            for (const float side : {-1.5f, 1.5f}) {
                d.parts.push_back({BoxShape{{0.2f, 0.6f, 1.5f}}, {side, 0.4f, 0.0f}, {}});
                d.parts.push_back({BoxShape{{1.5f, 0.6f, 0.2f}}, {0.0f, 0.4f, side}, {}});
            }
            const BodyId hand = physics.add(d);
            const RagdollId person = physics.add_ragdoll(doll({0.0, 200.4, 0.0}, 1.5f));
            const std::vector<BodyId> bodies(physics.ragdoll_bodies(person).begin(), physics.ragdoll_bodies(person).end());
            std::vector<Quat> was(bodies.size());
            double way = 0.0;
            float turned = 0.0f, widest = 0.0f;
            for (int i = 1; i <= 300; ++i) {
                way += static_cast<double>(speed) * std::min(1.0, i / 60.0) / 60.0;
                std::vector<Quat> pose(bodies.size());
                for (const usize limb : {3u, 5u, 7u, 9u}) {
                    pose[limb] = quat_from_axis_angle({1.0f, 0.0f, 0.0f}, 0.8f * std::sin(6.28f * static_cast<float>(i) / 60.0f + static_cast<float>(limb)));
                }
                physics.drive_ragdoll(person, pose);
                physics.move_kinematic(hand, d.position + (up ? DVec3{0.0, way, 0.0} : DVec3{way, 0.0, 0.0}), {});
                physics.step(1.0 / 60.0);
                for (usize k = 0; k < bodies.size(); ++k) {
                    const Quat now = physics.state(bodies[k])->rotation;
                    const Quat& b = was[k];
                    if (i > 180) turned += 2.0f * std::acos(std::min(1.0f, std::fabs(now.x * b.x + now.y * b.y + now.z * b.z + now.w * b.w)));
                    was[k] = now;
                }
                widest = std::max(widest, widest_joint(physics, person));
            }
            if (speed <= 0.0f) at_rest = turned;
            const DVec3 off = physics.state(bodies[0])->position - physics.state(hand)->position;
            const bool in_hand = std::fabs(off.x) < 1.5 && std::fabs(off.z) < 1.5 && off.y > 0.0 && off.y < 1.5;
            std::printf("    %s at %2.0f m/s: %s, turned %.0f rad in 2 s, joints %.2f m apart at most\n", up ? "up   " : "level", static_cast<double>(speed),
                        in_hand ? "in the hand" : "LOST", static_cast<double>(turned), static_cast<double>(widest));
            // (Before: thrown out from 20 m/s, or, brought along each step, stiff as a board.)
            GIANT_CHECK(in_hand && turned > 0.35f * at_rest && turned < 1.8f * at_rest && widest < 0.4f);
        }
    }
}

GIANT_TEST("physics: a hand coming down on things in a thin still palm does not press them through it") {
    JobSystem jobs(1);
    for (const float speed : {5.0f, 20.0f, 60.0f}) {
        PhysicsWorld physics(jobs);
        BodyDesc d;
        d.motion = Motion::kinematic;
        d.parts.push_back({BoxShape{{3.0f, 0.05f, 3.0f}}, {}, {}});
        d.position = {0.0, 20.0, 0.0};
        GIANT_CHECK(physics.add(d) != k_no_body);
        d.position = {0.0, 23.0, 0.0};
        const BodyId hand = physics.add(d);
        std::vector<BodyId> bricks;
        for (int i = 0; i < 100; ++i) {
            BodyDesc b;
            b.motion = Motion::dynamic;
            b.parts.push_back({BoxShape{{0.1f, 0.05f, 0.05f}}, {}, {}});
            b.position = {0.5 * (i % 10) - 2.25, 20.101, 0.5 * (i / 10) - 2.25};
            bricks.push_back(physics.add(b));
        }
        for (int i = 0; i < 60; ++i) physics.step(1.0 / 60.0);
        double y = 23.0;
        while (y > 20.21) { // (to a centimetre over them)
            y = std::max(20.21, y - static_cast<double>(speed) / 60.0);
            physics.move_kinematic(hand, {0.0, y, 0.0}, {});
            physics.step(1.0 / 60.0);
        }
        for (int i = 0; i < 30; ++i) physics.step(1.0 / 60.0);
        int through = 0;
        for (const BodyId id : bricks) through += physics.state(id)->position.y < 20.0 ? 1 : 0;
        std::printf("    at %2.0f m/s: %d of %zu pressed through\n", static_cast<double>(speed), through, bricks.size());
        GIANT_CHECK(through == 0);
    }
}

GIANT_TEST("physics stress: ragdolls thrown about a thin-walled room with kerbs stay in it, stay whole and come to rest") {
    JobSystem jobs(1);
    for (const float speed : {10.0f, 40.0f, 100.0f}) {
        PhysicsWorld physics(jobs);
        BodyDesc room;
        room.parts.push_back({BoxShape{{8.0f, 0.1f, 8.0f}}, {0.0f, -0.1f, 0.0f}, {}});
        room.parts.push_back({BoxShape{{8.0f, 0.1f, 8.0f}}, {0.0f, 5.1f, 0.0f}, {}});
        for (const float side : {-8.0f, 8.0f}) {
            room.parts.push_back({BoxShape{{0.1f, 2.6f, 8.0f}}, {side, 2.5f, 0.0f}, {}});
            room.parts.push_back({BoxShape{{8.0f, 2.6f, 0.1f}}, {0.0f, 2.5f, side}, {}});
        }
        for (int i = 0; i < 6; ++i) room.parts.push_back({BoxShape{{0.1f, 0.1f, 7.0f}}, {2.4f * static_cast<float>(i) - 6.0f, 0.1f, 0.0f}, {}});
        GIANT_CHECK(physics.add(room) != k_no_body);
        std::mt19937 random(11u);
        std::uniform_real_distribution<float> any(-1.0f, 1.0f);
        std::vector<RagdollId> dolls;
        for (int i = 0; i < 48; ++i) {
            RagdollDesc d = doll({(i % 4) * 3.4 - 5.1, 1.2 + (i / 16) * 1.3, (i / 4 % 4) * 3.4 - 5.1}, 3.0f * any(random));
            const Vec3 thrown = speed * normalize_or_zero(Vec3{any(random), any(random), any(random)});
            for (RagdollBone& b : d.bones) b.linear_velocity = thrown;
            dolls.push_back(physics.add_ragdoll(d));
        }
        for (int i = 0; i < 1200; ++i) physics.step(1.0 / 60.0);
        int out = 0;
        float widest = 0.0f;
        for (const RagdollId id : dolls) {
            bool gone = false;
            for (const BodyId b : physics.ragdoll_bodies(id)) {
                const DVec3 p = physics.state(b)->position;
                gone = gone || std::fabs(p.x) > 8.0 || std::fabs(p.z) > 8.0 || p.y < -0.1 || p.y > 5.1;
            }
            out += gone ? 1 : 0;
            widest = std::max(widest, widest_joint(physics, id));
        }
        std::printf("    thrown at %3.0f m/s: %d of %zu with a bone out of the room, joints %.3f m apart at most, %u awake after 20 s\n", static_cast<double>(speed), out,
                    dolls.size(), static_cast<double>(widest), physics.stats().active);
        GIANT_CHECK(out == 0 && widest < 0.35f && physics.stats().active <= 22);
    }
}

GIANT_TEST("physics stress: bricks clapped out of the air onto a still or slow palm, or thrown at it, do not go through it") {
    JobSystem jobs(1);
    for (const bool clapped : {true, false}) {
        for (const double lift : {0.0, 1.0}) {
            for (const float speed : {10.0f, 20.0f, 40.0f, 80.0f}) {
                PhysicsWorld physics(jobs);
                BodyDesc d;
                d.motion = Motion::kinematic;
                d.parts.push_back({BoxShape{{3.0f, 0.05f, 3.0f}}, {}, {}});
                d.position = {0.0, 20.0, 0.0};
                const BodyId palm = physics.add(d);
                d.position = {0.0, 24.0, 0.0};
                const BodyId hand = physics.add(d);
                std::vector<BodyId> bricks;
                for (int i = 0; i < 100; ++i) {
                    BodyDesc b;
                    b.motion = Motion::dynamic;
                    b.parts.push_back({BoxShape{{0.05f, 0.05f, 0.05f}}, {}, {}});
                    b.position = {0.4 * (i % 10) - 1.8, 22.0 + 0.003 * i, 0.4 * (i / 10) - 1.8};
                    if (!clapped) b.linear_velocity = {0.0f, -speed, 0.0f};
                    bricks.push_back(physics.add(b));
                }
                double y = 24.0, low = 20.0;
                int through = 0;
                for (int i = 0; i < 40; ++i) {
                    low += lift / 60.0;
                    y = clapped ? std::max(low + 0.2, y - static_cast<double>(speed) / 60.0) : y;
                    if (lift > 0.0) physics.move_kinematic(palm, {0.0, low, 0.0}, {});
                    physics.move_kinematic(hand, {0.0, y, 0.0}, {});
                    physics.step(1.0 / 60.0);
                }
                for (const BodyId id : bricks) through += physics.state(id)->position.y < low ? 1 : 0;
                std::printf("    %s at %2.0f m/s, the palm %s: %d of %zu through it\n", clapped ? "clapped" : "thrown ", static_cast<double>(speed),
                            lift > 0.0 ? "going up" : "still", through, bricks.size());
                GIANT_CHECK(through <= 3);
            }
        }
    }
}

GIANT_TEST("physics stress: ragdolls squeezed between a sliding hand and a wall, and dropped in steep gullies, neither hang still at speed nor are flung") {
    JobSystem jobs(1);
    // How long one has been where it was though it is said to go at some speed, and its fastest bone.
    struct Hung {
        std::vector<DVec3> was;
        std::vector<int> still;
        int longest = 0;
        float fastest = 0.0f;
        void look(const PhysicsWorld& physics, const std::vector<RagdollId>& dolls) {
            was.resize(dolls.size());
            still.resize(dolls.size());
            for (usize i = 0; i < dolls.size(); ++i) {
                float most = 0.0f;
                for (const BodyId b : physics.ragdoll_bodies(dolls[i])) most = std::max(most, length(physics.state(b)->linear_velocity));
                const DVec3 at = physics.state(physics.ragdoll_bodies(dolls[i])[0])->position;
                const DVec3 off = at - was[i];
                still[i] = most > 0.5f && dot(off, off) < 1e-10 ? still[i] + 1 : 0;
                was[i] = at;
                longest = std::max(longest, still[i]);
                fastest = std::max(fastest, most);
            }
        }
    };
    for (const double gap : {0.2, 0.4}) {
        for (const float speed : {5.0f, 15.0f, 40.0f}) {
            Hung hung;
            for (int seed = 0; seed < (k_whole ? 4 : 1); ++seed) {
                PhysicsWorld physics(jobs);
                GIANT_CHECK(physics.add(ground_box()) != k_no_body);
                BodyDesc wall;
                wall.parts.push_back({BoxShape{{0.1f, 5.0f, 50.0f}}, {}, {}});
                wall.position = {3.1, 5.0, 0.0};
                GIANT_CHECK(physics.add(wall) != k_no_body);
                BodyDesc d;
                d.motion = Motion::kinematic;
                d.parts.push_back({BoxShape{{0.3f, 1.5f, 14.0f}}, {}, {}});
                d.position = {-3.0, 1.6, 0.0};
                const BodyId hand = physics.add(d);
                std::vector<RagdollId> dolls;
                for (int i = 0; i < 12; ++i) dolls.push_back(physics.add_ragdoll(doll({0.17 * (i % 7) - 0.5, 0.8, 2.0 * i - 11.0}, 0.7f * static_cast<float>(i) + 0.31f * static_cast<float>(seed))));
                for (int i = 0; i < 120; ++i) physics.step(1.0 / 60.0);
                double x = -3.0, z = 0.0;
                for (int i = 0; i < 300; ++i) {
                    if (x < 2.7 - gap) {
                        x = std::min(2.7 - gap, x + static_cast<double>(speed) / 60.0);
                    } else {
                        z += (i / 30 % 2 == 0 ? 1.0 : -1.0) * static_cast<double>(speed) / 60.0;
                    }
                    physics.move_kinematic(hand, {x, 1.6, z}, {});
                    physics.step(1.0 / 60.0);
                    hung.look(physics, dolls);
                }
            }
            std::printf("    a hand %.1f m off a wall at %2.0f m/s: hung still at most %d steps, fastest bone %.0f m/s\n", gap, static_cast<double>(speed), hung.longest,
                        static_cast<double>(hung.fastest));
            GIANT_CHECK(hung.longest <= 4 && hung.fastest < 4.0f * speed + 15.0f);
        }
    }
    for (const double slope : {2.5, 6.0}) { // 68 and 80 degrees
        for (const float speed : {10.0f, 30.0f, 60.0f}) {
#ifndef NDEBUG
            if (speed > 50.0f) continue;
#endif
            PhysicsWorld physics(jobs);
            BodyDesc land;
            HeightShape gullies;
            gullies.samples = 128;
            gullies.spacing = 0.5f;
            const double wide = slope > 3.0 ? 4.0 : 2.0;
            for (int z = 0; z < 128; ++z) {
                for (int x = 0; x < 128; ++x) {
                    const double at = x * 0.5 - 32.0;
                    gullies.heights.push_back(static_cast<float>(slope * std::fabs(at - wide * std::floor(at / wide + 0.5))));
                }
            }
            land.parts.push_back({gullies, {}, {}});
            land.position = {-32.0, 0.0, -32.0};
            GIANT_CHECK(physics.add(land) != k_no_body);
            std::vector<RagdollId> dolls;
            for (int i = 0; i < 48; ++i) {
                RagdollDesc d = doll({(i % 8) * 2.7 - 9.0, slope * wide / 2.0 + 2.5, (i / 8) * 3.0 - 8.0}, 0.7f * static_cast<float>(i));
                for (RagdollBone& b : d.bones) b.linear_velocity = {0.0f, -speed, 0.0f};
                dolls.push_back(physics.add_ragdoll(d));
            }
            Hung hung;
            for (int i = 0; i < 900; ++i) {
                physics.step(1.0 / 60.0);
                hung.look(physics, dolls);
            }
            std::printf("    a gully of %.0f degrees at %2.0f m/s: hung still at most %d steps, %u awake after 15 s\n", std::atan(slope) * 57.3, static_cast<double>(speed),
                        hung.longest, physics.stats().active);
            GIANT_CHECK(hung.longest <= 4 && physics.stats().active <= 44);
        }
    }
}

GIANT_TEST("physics: what is stopped at a wall strikes and bounces there; one with its middle in the air passes over a post, and what comes up from under the ground comes up") {
    JobSystem jobs(1);
    // A ball at a thin wall, each speed: it strikes it once, about as hard as it flew, and comes back.
    for (const float speed : {8.0f, 30.0f, 90.0f}) {
        PhysicsWorld physics(jobs);
        BodyDesc wall;
        wall.parts.push_back({BoxShape{{0.05f, 20.0f, 20.0f}}, {}, {}});
        wall.restitution = 0.8f;
        const BodyId standing = physics.add(wall);
        BodyDesc ball;
        ball.motion = Motion::dynamic;
        ball.parts.push_back({SphereShape{0.1f}, {}, {}});
        ball.mass = 10.0f;
        ball.restitution = 0.8f;
        ball.position = {-3.7, 0.0, 0.0};
        ball.linear_velocity = {speed, 0.0f, 0.0f};
        const BodyId flown = physics.add(ball);
        u32 struck = 0;
        float hardest = 0.0f;
        for (int i = 0; i < 40; ++i) {
            physics.step(1.0 / 60.0);
            for (const ContactHit& h : physics.hits()) {
                if (h.a != standing && h.b != standing) continue;
                ++struck;
                hardest = std::max(hardest, h.impulse);
            }
        }
        const BodyState s = *physics.state(flown);
        std::printf("    %.0f m/s: struck %u times, %.0f N s, back at %.1f m/s\n", static_cast<double>(speed), struck, static_cast<double>(hardest), static_cast<double>(s.linear_velocity.x));
        GIANT_CHECK(s.position.x < 0.0 && s.linear_velocity.x < -0.6f * speed);
        GIANT_CHECK(struck == 1 && std::fabs(hardest - 10.0f * speed) < 0.1f * 10.0f * speed);
    }
    // A gate (two posts and a bar) flies on over a post that goes between its legs.
    {
        PhysicsWorld physics(jobs);
        BodyDesc post;
        post.parts.push_back({BoxShape{{0.1f, 1.5f, 0.1f}}, {}, {}});
        post.position = {0.0, 1.5, 0.0};
        GIANT_CHECK(physics.add(post) != k_no_body);
        BodyDesc gate;
        gate.motion = Motion::dynamic;
        gate.parts.push_back({BoxShape{{1.0f, 0.06f, 0.06f}}, {0.0f, 0.75f, 0.0f}, {}});
        gate.parts.push_back({BoxShape{{0.06f, 0.75f, 0.06f}}, {-0.94f, 0.0f, 0.0f}, {}});
        gate.parts.push_back({BoxShape{{0.06f, 0.75f, 0.06f}}, {0.94f, 0.0f, 0.0f}, {}});
        gate.position = {0.0, 2.6, -2.0};
        gate.linear_velocity = {0.0f, 1.5f, 12.0f};
        const BodyId id = physics.add(gate);
        for (int i = 0; i < 20; ++i) physics.step(1.0 / 60.0);
        GIANT_CHECK(physics.state(id)->position.z > 1.8 && physics.state(id)->linear_velocity.z > 11.0f);
    }
    // Bricks stamped a little way into the ground come up out of it.
    {
        PhysicsWorld physics(jobs);
        BodyDesc ground;
        HeightShape field;
        field.samples = 33;
        field.heights.assign(33 * 33, 0.0f);
        ground.parts.push_back({field, {}, {}});
        GIANT_CHECK(physics.add(ground) != k_no_body);
        for (int i = 0; i < 20; ++i) {
            BodyDesc brick;
            brick.motion = Motion::dynamic;
            brick.parts.push_back({BoxShape{{0.1f, 0.05f, 0.05f}}, {}, {}});
            brick.position = {4.3 + i, -0.04, 10.3};
            brick.linear_velocity = {0.0f, i % 2 == 0 ? 4.0f : 15.0f, 0.0f};
            const BodyId id = physics.add(brick);
            for (int k = 0; k < 20; ++k) physics.step(1.0 / 60.0);
            GIANT_CHECK(physics.state(id)->position.y > 0.0);
        }
    }
}

GIANT_TEST("tethers: a crate on one hangs at its length and sleeps, falls when let go, is towed by a moving end and never pushed") {
    JobSystem jobs(2);
    PhysicsWorld physics(jobs);
    BodyDesc floor;
    floor.parts.push_back({BoxShape{{50.0f, 0.5f, 50.0f}}});
    floor.position = {0.0, -0.5, 0.0};
    (void)physics.add(floor);
    BodyDesc crate;
    crate.parts.push_back({BoxShape{{0.5f, 0.5f, 0.5f}}});
    crate.motion = Motion::dynamic;
    crate.position = {1.5, 8.0, 0.0};
    const BodyId hung = physics.add(crate);
    Tether t;
    t.ends[0].at = {0.0, 10.0, 0.0};
    t.ends[1].body = hung;
    t.ends[1].local = {0.0f, 0.5f, 0.0f};
    t.length = 3.0f;
    const auto off = [&](BodyId id, const Tether& by) {
        const BodyState s = *physics.state(id);
        const Vec3 r = rotate(s.rotation, by.ends[1].local);
        const DVec3 d = s.position + DVec3{static_cast<double>(r.x), static_cast<double>(r.y), static_cast<double>(r.z)} - by.ends[0].at;
        return std::sqrt(d.x * d.x + d.y * d.y + d.z * d.z);
    };
    double farthest = 0.0;
    for (int k = 0; k < 600; ++k) {
        physics.set_tethers({&t, 1});
        (void)physics.step(1.0 / 60.0);
        farthest = std::max(farthest, off(hung, t));
    }
    GIANT_CHECK(farthest < 3.02 && physics.state(hung)->position.y > 6.0);
    for (int k = 0; k < 7200 && physics.state(hung)->active; ++k) {
        physics.set_tethers({&t, 1});
        (void)physics.step(1.0 / 60.0);
    }
    const BodyState rest = *physics.state(hung);
    std::printf("    hung: farthest %.3f m of 3; asleep %d at %.3f %.3f %.3f\n", farthest, rest.active ? 0 : 1, rest.position.x, rest.position.y, rest.position.z);
    GIANT_CHECK(!rest.active && std::fabs(off(hung, t) - 3.0) < 0.01 && std::fabs(rest.position.x) < 0.1);
    physics.set_tethers({});
    for (int k = 0; k < 240; ++k) (void)physics.step(1.0 / 60.0);
    GIANT_CHECK(physics.state(hung)->position.y < 0.6);
    // Towed along the ground by an end that walks off, and left where it is as that comes back.
    t.ends[0].at = {physics.state(hung)->position.x, 1.0, 0.0};
    for (int k = 0; k < 600; ++k) {
        t.ends[0].at.x += 2.0 / 60.0;
        physics.set_tethers({&t, 1});
        (void)physics.step(1.0 / 60.0);
        GIANT_CHECK(off(hung, t) < 3.2);
    }
    for (int k = 0; k < 60; ++k) (void)physics.step(1.0 / 60.0);
    const double towed = physics.state(hung)->position.x;
    for (int k = 0; k < 120; ++k) {
        t.ends[0].at.x -= 1.0 / 60.0;
        physics.set_tethers({&t, 1});
        (void)physics.step(1.0 / 60.0);
    }
    GIANT_CHECK(towed > 15.0 && std::fabs(physics.state(hung)->position.x - towed) < 0.01);
    // A kilogram with half a ton hung from it is steadied while it holds, and a kilogram again when let go.
    BodyDesc light = crate, heavy = crate;
    light.position = {30.0, 9.0, 30.0};
    heavy.position = {30.0, 6.0, 30.0};
    light.mass = 1.0f;
    heavy.mass = 500.0f;
    const BodyId little = physics.add(light), big = physics.add(heavy);
    Tether pair[2];
    pair[0].ends[0].at = {30.0, 11.0, 30.0};
    pair[0].ends[1] = {little, {0.0f, 0.5f, 0.0f}, {}};
    pair[0].length = 1.5f;
    pair[1].ends[0] = {little, {0.0f, -0.5f, 0.0f}, {}};
    pair[1].ends[1] = {big, {0.0f, 0.5f, 0.0f}, {}};
    pair[1].length = 2.0f;
    for (int k = 0; k < 300; ++k) {
        physics.set_tethers(pair);
        (void)physics.step(1.0 / 60.0);
    }
    GIANT_CHECK(physics.state(big)->position.y > 5.9 && length(physics.state(big)->linear_velocity) < 0.5f);
    physics.set_tethers({});
    physics.set_velocity(little, {}, {});
    physics.add_impulse(little, {2.0f, 0.0f, 0.0f}, physics.state(little)->position);
    GIANT_CHECK(std::fabs(physics.state(little)->linear_velocity.x - 2.0f) < 0.01f);
    // Its body gone: it holds nothing. No numbers: not kept.
    physics.remove(hung);
    (void)physics.step(1.0 / 60.0);
    t.length = std::numeric_limits<float>::quiet_NaN();
    physics.set_tethers({&t, 1});
    GIANT_CHECK(physics.tether_count() == 0);
}

GIANT_TEST("tethers stress: chains of crates hung from each other, of any mass, swung about, among walls, at any frame length: none far past its tether, none flung, all come to rest") {
    double over = 0.0, fastest = 0.0;
    usize awake = 0, hung_in_all = 0;
#ifdef NDEBUG
    constexpr u32 k_seeds = 8;
#else
    constexpr u32 k_seeds = 2;
#endif
    double ms = 0.0;
    u64 steps = 0;
    for (u32 seed = 1; seed <= k_seeds; ++seed) {
        std::mt19937 rng(seed);
        const auto unit = [&] { return static_cast<double>(rng() % 100001) / 100000.0; };
        JobSystem jobs(2);
        PhysicsWorld physics(jobs);
        BodyDesc floor;
        floor.parts.push_back({BoxShape{{60.0f, 0.5f, 60.0f}}});
        floor.position = {0.0, -0.5, 0.0};
        (void)physics.add(floor);
        BodyDesc wall;
        wall.parts.push_back({BoxShape{{0.1f, 5.0f, 5.0f}}});
        for (int k = 0; k < 6; ++k) {
            wall.position = {-25.0 + 10.0 * k, 5.0, 0.0};
            (void)physics.add(wall);
        }
        std::vector<Tether> tethers;
        std::vector<BodyId> crates;
        std::vector<DVec3> anchors;
        for (int c = 0; c < 24; ++c) {
            const DVec3 anchor{-22.0 + 2.0 * c, 14.0, 8.0 * unit() - 4.0};
            BodyId above = k_no_body;
            double y = anchor.y;
            const u32 links = 1u + static_cast<u32>(rng() % 3);
            for (u32 l = 0; l < links; ++l) {
                BodyDesc crate;
                const float half = static_cast<float>(0.15 + 0.35 * unit());
                crate.parts.push_back({BoxShape{{half, half, half}}});
                crate.motion = Motion::dynamic;
                crate.mass = static_cast<float>(std::pow(10.0, 3.0 * unit()));
                Tether t;
                t.length = static_cast<float>(0.8 + 1.5 * unit());
                y -= 0.7 * static_cast<double>(t.length) + 0.5;
                crate.position = {anchor.x + unit() - 0.5, y, anchor.z + unit() - 0.5};
                const BodyId id = physics.add(crate);
                t.ends[0].body = above;
                t.ends[0].at = anchor;
                t.ends[0].local = above == k_no_body ? Vec3{} : Vec3{0.0f, -0.1f, 0.0f};
                t.ends[1].body = id;
                t.ends[1].local = {0.0f, half, 0.0f};
                tethers.push_back(t);
                anchors.push_back(anchor);
                crates.push_back(id);
                above = id;
            }
        }
        const auto end_at = [&](const Tether::End& e) {
            if (e.body == k_no_body) return e.at;
            const BodyState s = *physics.state(e.body);
            const Vec3 r = rotate(s.rotation, e.local);
            return s.position + DVec3{static_cast<double>(r.x), static_cast<double>(r.y), static_cast<double>(r.z)};
        };
        const double frame = seed % 3 == 0 ? 1.0 / 30.0 : seed % 3 == 1 ? 1.0 / 60.0 : 1.0 / 144.0;
        for (double time = 0.0; time < 20.0; time += frame) {
            if (time < 12.0) { // the places they hang from swing to and fro
                for (usize i = 0; i < tethers.size(); ++i) {
                    if (tethers[i].ends[0].body == k_no_body) tethers[i].ends[0].at.x = anchors[i].x + 1.5 * std::sin(2.0 * time);
                }
            }
            physics.set_tethers(tethers);
            const auto t0 = std::chrono::steady_clock::now();
            (void)physics.step(frame);
            ms += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
            ++steps;
            if (time < 1.0) continue;
            for (const Tether& t : tethers) {
                const DVec3 d = end_at(t.ends[1]) - end_at(t.ends[0]);
                over = std::max(over, std::sqrt(d.x * d.x + d.y * d.y + d.z * d.z) - static_cast<double>(t.length));
            }
            for (const BodyId id : crates) {
                const Vec3 v = physics.state(id)->linear_velocity;
                fastest = std::max(fastest, static_cast<double>(length(v)));
            }
        }
        for (double time = 0.0; time < 90.0; time += 1.0 / 60.0) (void)physics.step(1.0 / 60.0);
        for (const BodyId id : crates) {
            ++hung_in_all;
            awake += physics.state(id)->active ? 1u : 0u;
        }
    }
    std::printf("    %zu crates: at most %.2f m past a tether, %.1f m/s, %zu awake after a minute and a half; %.3f ms a step\n", hung_in_all, over, fastest, awake, ms / static_cast<double>(steps));
    GIANT_CHECK(over < 0.3 && fastest < 40.0 && awake * 25 < hung_in_all);
}

GIANT_TEST("tethers: a hundred tons under a light hook holds, a place in the world tows as fast as it goes, a rope is let out without a drop, what can't be had comes to rest") {
    constexpr double k_step = 1.0 / 60.0;
    const auto crate = [](DVec3 at, float half, float mass, Motion motion = Motion::dynamic) {
        BodyDesc d;
        d.parts.push_back({BoxShape{{half, half, half}}});
        d.motion = motion;
        d.position = at;
        d.mass = mass;
        return d;
    };
    const auto end_at = [](const PhysicsWorld& physics, const Tether::End& e) {
        if (e.body == k_no_body) return e.at;
        const BodyState s = *physics.state(e.body);
        const Vec3 r = rotate(s.rotation, e.local);
        return s.position + DVec3{static_cast<double>(r.x), static_cast<double>(r.y), static_cast<double>(r.z)};
    };
    const auto past = [&](const PhysicsWorld& physics, const Tether& t) {
        const DVec3 d = end_at(physics, t.ends[1]) - end_at(physics, t.ends[0]);
        return std::sqrt(d.x * d.x + d.y * d.y + d.z * d.z) - static_cast<double>(t.length);
    };
    JobSystem jobs(1);
    { // hung from a light hook, on long ropes and short; and wound out, a new list each frame, the other way round
        struct Load {
            float hook, load, rope;
        };
        for (const Load l : {Load{100.0f, 100000.0f, 50.0f}, Load{1.0f, 1000.0f, 40.0f}, Load{1.0f, 5000.0f, 10.0f}, Load{20.0f, 10000.0f, 2.0f}}) {
            PhysicsWorld physics(jobs);
            const double rope = static_cast<double>(l.rope);
            const BodyId hook = physics.add(crate({0.0, -rope - 0.25, 0.0}, 0.25f, l.hook));
            const BodyId load = physics.add(crate({0.0, -2.0 * rope - 1.5, 0.0}, 1.0f, l.load));
            std::array<Tether, 2> tethers;
            tethers[0].ends[1] = {hook, {0.0f, 0.25f, 0.0f}, {}};
            tethers[1].ends[0] = {hook, {0.0f, -0.25f, 0.0f}, {}};
            tethers[1].ends[1] = {load, {0.0f, 1.0f, 0.0f}, {}};
            tethers[0].length = tethers[1].length = l.rope;
            double over = 0.0, fastest = 0.0;
            for (int f = 0; f < 900; ++f) {
                if (f > 300) {
                    for (Tether& t : tethers) t.length += 0.001f;
                    std::swap(tethers[0], tethers[1]);
                }
                physics.set_tethers(tethers);
                (void)physics.step(k_step);
                for (const Tether& t : tethers) over = std::max(over, past(physics, t));
                if (f > 300) fastest = std::max(fastest, static_cast<double>(length(physics.state(load)->linear_velocity)));
            }
            std::printf("    %.0f kg under %.0f kg on %.0f m: at most %.3f m past, %.2f m/s let out at 0.12\n", static_cast<double>(l.load), static_cast<double>(l.hook), rope, over, fastest);
            GIANT_CHECK(over < 0.06 && fastest < 0.3);
        }
    }
    for (const double fast : {5.0, 15.0, 30.0}) { // towed along by a place in the world, a few steps a call or none
        PhysicsWorld physics(jobs);
        const BodyId towed = physics.add(crate({-5.0, 0.0, 0.0}, 0.5f, 50.0f));
        Tether t;
        t.ends[1].body = towed;
        t.length = 5.0f;
        double over = 0.0;
        for (int f = 0; f < 400; ++f) {
            t.ends[0].at.x = fast * f / 40.0;
            physics.set_tethers({&t, 1});
            (void)physics.step(1.0 / 40.0);
            if (f > 100) over = std::max(over, past(physics, t));
        }
        std::printf("    towed at %.0f m/s: at most %.2f m past\n", fast, over);
        // (Drawn half a step behind at most: 40 frames a second, 60 steps.)
        GIANT_CHECK(over < 0.1 + fast / 60.0);
    }
    { // two short ropes that can't both be had, any way
        std::mt19937 rng(5);
        const auto unit = [&] { return static_cast<double>(rng() % 10001) / 10000.0; };
        double fastest = 0.0;
        double left = 0.0;
        usize awake = 0;
        constexpr u32 k_tries = 40;
        for (u32 n = 0; n < k_tries; ++n) {
            PhysicsWorld physics(jobs);
            const BodyId held = physics.add(crate({10.0 * unit(), 10.0 * unit(), 10.0 * unit()}, 0.3f, 50.0f));
            std::array<Tether, 3> tethers;
            for (Tether& t : tethers) {
                t.ends[0].at = {10.0 * unit(), 10.0 * unit(), 10.0 * unit()};
                t.ends[1].body = held;
                t.ends[1].local = {static_cast<float>(0.6 * unit() - 0.3), static_cast<float>(0.6 * unit() - 0.3), static_cast<float>(0.6 * unit() - 0.3)};
                t.length = static_cast<float>(0.05 + 4.0 * unit());
            }
            for (int f = 0; f < 3600; ++f) {
                physics.set_tethers(tethers);
                (void)physics.step(k_step);
                if (f > 3000) fastest = std::max(fastest, static_cast<double>(length(physics.state(held)->linear_velocity)));
            }
            awake += physics.state(held)->active ? 1u : 0u;
            // All but one let go: that one is had now, though it had long been given up.
            for (int f = 0; f < 900; ++f) {
                physics.set_tethers({&tethers[n % 3], 1});
                (void)physics.step(k_step);
            }
            left = std::max(left, past(physics, tethers[n % 3]));
        }
        std::printf("    all but one of them let go: %.3f m past that one\n", left);
        GIANT_CHECK(left < 0.05);
        std::printf("    ropes that can't all be had: %.2f m/s after 50 s, %zu of %u awake after a minute\n", fastest, awake, k_tries);
        GIANT_CHECK(fastest < 0.5);
    }
    { // what it hangs from put elsewhere wakes it; places and lengths beyond any world are no tethers
        PhysicsWorld physics(jobs);
        const BodyId post = physics.add(crate({0.0, 20.0, 0.0}, 0.5f, 0.0f, Motion::fixed));
        const BodyId hung = physics.add(crate({0.0, 14.5, 0.0}, 0.5f, 10.0f));
        std::array<Tether, 3> tethers;
        tethers[0].ends[0].body = post;
        tethers[0].ends[1].body = hung;
        tethers[0].length = 5.0f;
        tethers[1].ends[0].at = {1.0e19, 0.0, 0.0};
        tethers[1].ends[1].body = hung;
        tethers[1].length = 5.0f;
        tethers[2].ends[0].body = post;
        tethers[2].ends[1] = {hung, {1.0e19f, 0.0f, 0.0f}, {}};
        tethers[2].length = 5.0f;
        const auto run = [&](int frames) {
            for (int f = 0; f < frames; ++f) {
                physics.set_tethers(tethers);
                (void)physics.step(k_step);
            }
        };
        run(1200);
        GIANT_CHECK(physics.tether_count() == 1 && !physics.state(hung)->active);
        physics.set_transform(post, {0.0, 24.0, 0.0}, Quat{});
        run(600);
        std::printf("    its post put 4 m higher: %.3f m past\n", past(physics, tethers[0]));
        GIANT_CHECK(past(physics, tethers[0]) < 0.05);
    }
}

GIANT_TEST("tethers: a rope let go or added, or an end put elsewhere, does not fling what hangs; what held a load falls as itself") {
    JobSystem jobs(1);
    constexpr double k_step = 1.0 / 60.0;
    const auto to = [](DVec3 at, BodyId body, Vec3 local, float length, u64 key) {
        Tether t;
        t.ends[0].at = at;
        t.ends[1].body = body;
        t.ends[1].local = local;
        t.length = length;
        t.key = key;
        return t;
    };
    const auto box = [](DVec3 at, Vec3 half, float mass) {
        BodyDesc d;
        d.motion = Motion::dynamic;
        d.position = at;
        d.mass = mass;
        d.parts.push_back({BoxShape{half}});
        return d;
    };
    for (const bool keyed : {false, true}) { // two that hold it, and a slack one before them in the list
        PhysicsWorld physics(jobs);
        const BodyId held = physics.add(box({0.0, -3.0, 0.0}, {0.3f, 0.3f, 0.3f}, 50.0f));
        const std::vector<Tether> all = {to({0.0, 2.0, 2.0}, held, {}, 20.0f, keyed ? 1 : 0), to({-3.0, 0.0, 0.0}, held, {-0.3f, 0.0f, 0.0f}, 4.1f, keyed ? 2 : 0),
                                         to({3.0, 0.0, 0.0}, held, {0.3f, 0.0f, 0.0f}, 4.1f, keyed ? 3 : 0)};
        const std::span<const Tether> list(all);
        for (int f = 0; f < 600; ++f) {
            physics.set_tethers(list);
            (void)physics.step(k_step);
        }
        double fastest = 0.0;
        for (int f = 0; f < 360; ++f) { // (let go, tied again, let go)
            physics.set_tethers(f / 120 == 1 ? list : list.subspan(1));
            (void)physics.step(k_step);
            fastest = std::max(fastest, static_cast<double>(length(physics.state(held)->linear_velocity)));
        }
        std::printf("    a slack one let go and tied again (%s): %.2f m/s\n", keyed ? "by key" : "by place", fastest);
        GIANT_CHECK(fastest < 0.2);
    }
    double fastest = 0.0;
    for (const double up : {0.25, 0.5, 1.0, 2.4}) { // a nudge of an end, or its undo
        PhysicsWorld physics(jobs);
        const BodyId hung = physics.add(box({0.0, -2.3, 0.0}, {0.3f, 0.3f, 0.3f}, 50.0f));
        Tether t = to({0.0, 0.0, 0.0}, hung, {0.0f, 0.3f, 0.0f}, 2.0f, 1);
        for (int f = 0; f < 540; ++f) {
            if (f == 300 || f == 306) t.ends[0].at.y += 0.5 * up;
            if (f == 315 || f == 345) t.ends[0].at.x += f == 315 ? up : -up; // (and one undone)
            physics.set_tethers({&t, 1});
            (void)physics.step(k_step);
            fastest = std::max(fastest, static_cast<double>(length(physics.state(hung)->linear_velocity)));
        }
        GIANT_CHECK(std::abs(physics.state(hung)->position.y - (up - 2.3)) < 0.1);
    }
    std::printf("    an end put up to 2.4 m higher: %.2f m/s\n", fastest);
    GIANT_CHECK(fastest < 5.0);
    for (const double speed : {3.0, 6.0, 20.0}) { // an end moved every few frames, or on through hitches, tows as well
        for (const int every : {1, 2, 3, 4, 0}) {
            PhysicsWorld physics(jobs);
            BodyDesc ground;
            ground.position = {0.0, -0.5, 0.0};
            ground.parts.push_back({BoxShape{{500.0f, 0.5f, 5.0f}}});
            physics.add(ground);
            const BodyId towed = physics.add(box({-2.0, 0.3, 0.0}, {0.3f, 0.3f, 0.3f}, 50.0f));
            Tether t = to({0.0, 0.3, 0.0}, towed, {0.3f, 0.0f, 0.0f}, 1.7f, 1);
            double time = 0.0, over = 0.0;
            for (int f = 0; f < 600; ++f) {
                const double frame = every == 0 && f % 60 == 0 ? 0.3 : k_step;
                time += frame;
                if (every == 0 || f % every == 0) t.ends[0].at.x = speed * time;
                physics.set_tethers({&t, 1});
                (void)physics.step(frame);
                if (f > 300) over = std::max(over, t.ends[0].at.x - physics.state(towed)->position.x - 0.3 - 1.7);
            }
            if (over > 0.05 * speed) std::printf("    towed at %.0f m/s, moved every %d frames: %.2f m past\n", speed, every, over);
            GIANT_CHECK(over < (every == 0 ? 0.3 : 0.1) * speed);
        }
    }
    { // a slack rope whose other end stirs keeps nothing awake
        PhysicsWorld physics(jobs);
        BodyDesc ground;
        ground.parts.push_back({BoxShape{{10.0f, 0.5f, 10.0f}}});
        physics.add(ground);
        const BodyId lies = physics.add(box({0.0, 0.8, 0.0}, {0.3f, 0.3f, 0.3f}, 50.0f));
        Tether t = to({0.0, 2.0, 0.0}, lies, {}, 4.0f, 1);
        for (int f = 0; f < 600; ++f) {
            t.ends[0].at.y = 2.0 + 0.002 * std::sin(0.02 * f);
            physics.set_tethers({&t, 1});
            (void)physics.step(k_step);
        }
        GIANT_CHECK(!physics.state(lies)->active);
    }
    { // a load under a lid on two ropes from an end that creeps: had once the lid is gone, long after it was given up
        PhysicsWorld physics(jobs);
        BodyDesc top;
        top.position = {0.0, 0.0, 0.0};
        top.parts.push_back({BoxShape{{2.0f, 0.1f, 2.0f}}});
        const BodyId lid = physics.add(top);
        const BodyId load = physics.add(box({0.0, -0.5, 0.0}, {0.3f, 0.3f, 0.3f}, 50.0f));
        std::array<Tether, 2> tethers = {to({0.0, 4.0, 0.0}, load, {0.2f, 0.3f, 0.0f}, 2.0f, 1), to({0.0, 4.0, 0.0}, load, {-0.2f, 0.3f, 0.0f}, 2.0f, 2)};
        for (int f = 0; f < 2700; ++f) {
            if (f == 1800) physics.remove(lid);
            for (Tether& t : tethers) t.ends[0].at.y += 0.02 / 60.0;
            physics.set_tethers(tethers);
            (void)physics.step(k_step);
        }
        const double past = tethers[0].ends[0].at.y - physics.state(load)->position.y - 0.3 - 2.0;
        std::printf("    a load let out from under a lid: %.2f m past fifteen seconds later\n", past);
        GIANT_CHECK(past < 0.05);
    }
    { // what hangs from something carried along slowly for long goes along
        PhysicsWorld physics(jobs);
        const BodyId upper = physics.add(box({0.0, -2.0, 0.0}, {0.2f, 0.2f, 0.2f}, 50.0f));
        const BodyId lower = physics.add(box({0.0, -4.0, 0.0}, {0.2f, 0.2f, 0.2f}, 50.0f));
        std::array<Tether, 2> tethers = {to({}, upper, {}, 2.0f, 1), to({}, lower, {}, 2.0f, 2)};
        tethers[1].ends[0].body = upper;
        for (int f = 0; f < 3000; ++f) {
            tethers[0].ends[0].at.x += 0.4 / 60.0;
            physics.set_tethers(tethers);
            (void)physics.step(k_step);
        }
        const double behind = tethers[0].ends[0].at.x - physics.state(lower)->position.x;
        std::printf("    the lower of two carried at 0.4 m/s: %.2f m behind\n", behind);
        GIANT_CHECK(behind < 0.2);
    }
    { // a lamp hung on what slides along does not brake it
        double left[2] = {0.0, 0.0};
        for (const bool lamp : {false, true}) {
            PhysicsWorld physics(jobs);
            BodyDesc floating = box({0.0, 0.0, 0.0}, {1.0f, 0.2f, 1.0f}, 400.0f);
            floating.friction = 0.0f;
            BodyDesc ice;
            ice.position = {0.0, -5.7, 0.0};
            ice.friction = 0.0f;
            ice.parts.push_back({BoxShape{{50.0f, 0.5f, 50.0f}}});
            floating.position.y = -5.0;
            physics.add(ice);
            const BodyId cart = physics.add(floating);
            const BodyId held = physics.add(box({1.5, -5.0, 0.0}, {0.05f, 0.05f, 0.05f}, 2.0f));
            Tether t = to({}, held, {}, 0.4f, 1);
            t.ends[0].body = cart;
            t.ends[0].local = {1.5f, 0.6f, 0.0f};
            for (int f = 0; f < 900; ++f) {
                if (f == 60) physics.set_velocity(cart, {0.0f, 0.0f, 1.0f}, {});
                physics.set_tethers(lamp ? std::span<const Tether>(&t, 1) : std::span<const Tether>());
                (void)physics.step(k_step);
            }
            left[lamp ? 1 : 0] = static_cast<double>(physics.state(cart)->linear_velocity.z);
        }
        std::printf("    a cart let slide: %.2f m/s after 14 s, %.2f with a lamp hung on it\n", left[0], left[1]);
        GIANT_CHECK(left[0] > 0.3 && left[1] > 0.85 * left[0]);
    }
    { // a light hook that held a ton, both ropes gone slack: it falls as a kilogram does
        PhysicsWorld physics(jobs);
        const BodyId hook = physics.add(box({0.0, -2.0, 0.0}, {0.05f, 0.05f, 0.05f}, 1.0f));
        const BodyId load = physics.add(box({0.0, -4.5, 0.0}, {0.4f, 0.4f, 0.4f}, 1000.0f));
        std::array<Tether, 2> tethers = {to({0.0, 0.0, 0.0}, hook, {}, 2.0f, 1), to({}, load, {0.0f, 0.4f, 0.0f}, 2.1f, 2)};
        tethers[1].ends[0].body = hook;
        for (int f = 0; f < 300; ++f) {
            physics.set_tethers(tethers);
            (void)physics.step(k_step);
        }
        tethers[0].length = 100.0f;
        for (int f = 0; f < 60; ++f) {
            physics.set_tethers({tethers.data(), 1});
            (void)physics.step(k_step);
        }
        const double fell = static_cast<double>(-physics.state(hook)->linear_velocity.y);
        std::printf("    a kilogram that held a ton falls at %.2f m/s after a second\n", fell);
        GIANT_CHECK(fell > 8.0);
    }
}

GIANT_TEST("tethers stress: tied, cut, taken away with their things and set anew at random: nothing flung, what is let go is as it was, the same each time") {
    std::vector<DVec3> first;
    for (int again = 0; again < 2; ++again) {
        std::mt19937 rng(77);
        const auto unit = [&] { return static_cast<double>(rng() % 100001) / 100000.0; };
        JobSystem jobs(2);
        PhysicsWorld physics(jobs);
        (void)physics.add(ground_box());
        std::vector<BodyId> bodies;
        std::vector<Tether> tethers;
        const auto more = [&] {
            BodyDesc d = crate({30.0 * unit() - 15.0, 2.0 + 10.0 * unit(), 30.0 * unit() - 15.0});
            d.mass = static_cast<float>(std::pow(10.0, 3.0 * unit()));
            bodies.push_back(physics.add(d));
        };
        for (int i = 0; i < 60; ++i) more();
        double fastest = 0.0;
        const int frames = k_whole ? 3000 : 600;
        for (int f = 0; f < frames; ++f) {
            const auto pick = [&] { return bodies[rng() % bodies.size()]; };
            if (rng() % 4 == 0) {
                Tether t;
                t.length = static_cast<float>(0.5 + 6.0 * unit());
                t.ends[1].body = pick(); // (one it may be tied to itself, or tied twice)
                t.ends[1].local = {0.5f, 0.5f, 0.5f};
                if (rng() % 2 == 0) t.ends[0].body = pick();
                t.ends[0].at = {20.0 * unit() - 10.0, 12.0 * unit(), 20.0 * unit() - 10.0};
                tethers.push_back(t);
            }
            if (tethers.size() > 40 || (rng() % 8 == 0 && !tethers.empty())) {
                tethers.erase(tethers.begin() + static_cast<std::ptrdiff_t>(rng() % tethers.size()));
            }
            if (rng() % 20 == 0) { // (its tethers still given)
                const usize k = rng() % bodies.size();
                physics.remove(bodies[k]);
                bodies[k] = bodies.back();
                bodies.pop_back();
                more();
            }
            if (f == frames / 2) {
                physics.clear();
                (void)physics.add(ground_box());
                bodies.clear();
                tethers.clear();
                for (int i = 0; i < 60; ++i) more();
            }
            physics.set_tethers(tethers);
            (void)physics.step(1.0 / 60.0);
            for (const BodyId id : bodies) {
                const Vec3 v = physics.state(id)->linear_velocity;
                fastest = std::max(fastest, std::isfinite(length(v)) ? static_cast<double>(length(v)) : 1.0e9);
            }
        }
        // All let go: each as heavy as it was made (the same push, the same speed), and all come to rest.
        physics.set_tethers({});
        GIANT_CHECK(physics.tether_count() == 0);
        for (int f = 0; f < 1800; ++f) (void)physics.step(1.0 / 60.0);
        usize awake = 0;
        std::vector<DVec3> now;
        for (const BodyId id : bodies) {
            awake += physics.state(id)->active ? 1u : 0u;
            now.push_back(physics.state(id)->position);
        }
        std::printf("    tied and cut at random: at most %.1f m/s, %zu awake in the end\n", fastest, awake);
        GIANT_CHECK(fastest < 60.0 && awake == 0);
        if (again == 0) first = now;
        GIANT_CHECK(first == now);
    }
}
