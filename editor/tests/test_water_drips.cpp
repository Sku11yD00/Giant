// What came out of the water drips and leaves wet marks (water_drips.h).
#include "../src/water_drips.h"

#include "giant/world/water.h"
#include "giant_test.h"

#include <cmath>
#include <limits>
#include <vector>

using namespace giant;
using namespace giant::editor;

namespace {

sim::BodyDesc box(DVec3 at, Vec3 half, sim::Motion motion = sim::Motion::fixed, float mass = 0.0f) {
    sim::BodyDesc d;
    d.motion = motion;
    d.position = at;
    d.mass = mass;
    d.parts.push_back({sim::BoxShape{half}});
    return d;
}

// A lake a metre deep to 50 m each way, and its bed on past it: dry land at -1.
struct Shore {
    JobSystem jobs{2};
    sim::PhysicsWorld physics{jobs};
    WetThings wet;
    WaterDrips drips;
    std::vector<DVec3> drops;
    float biggest = 0.0f;
    DVec3 eye{120.0, 1.0, 3.0};

    Shore() {
        physics.add(box({0.0, -1.5, 0.0}, {200.0f, 0.5f, 200.0f}));
        world::Water w;
        w.kind = world::WaterKind::lake;
        w.level = 0.0f;
        w.outline = {{-50.0, -50.0}, {50.0, -50.0}, {50.0, 50.0}, {-50.0, 50.0}};
        const std::vector<world::Water> water{w};
        physics.set_water(water);
    }
    void run(double seconds) {
        for (int i = 0; i < static_cast<int>(std::lround(seconds * 60.0)); ++i) {
            wet.after_step(physics, physics.step(1.0 / 60.0) * sim::PhysicsWorld::k_step_seconds);
            drips.update(physics, wet, eye, 1.0 / 60.0, [this](const DVec3& at, float size) {
                drops.push_back(at);
                biggest = std::max(biggest, size);
            });
        }
    }
    sim::CharacterId person(DVec3 at, float tall = 1.8f) {
        sim::CharacterDesc d;
        d.height = tall;
        d.radius = tall / 6.0f;
        d.position = at;
        return physics.add_character(d);
    }
};

} // namespace

GIANT_TEST("water drips: a person out of the water drips, less by the second, and walks a trail of wet prints that dries") {
    Shore s;
    const sim::CharacterId p = s.person({0.0, -1.0, 0.0});
    s.eye = {0.0, 1.0, 3.0};
    s.run(1.0);
    GIANT_CHECK(s.drops.empty() && s.drips.marks() == 0); // (in the water: nothing)
    s.eye = {120.0, 1.0, 3.0};
    s.physics.set_character_position(p, {118.0, -1.0, 0.0});
    s.physics.set_character_input(p, {.velocity = {1.5f, 0.0f, 0.0f}});
    s.run(4.0);
    const usize first = s.drops.size();
    GIANT_CHECK(first > 8 && first < 80);
    const DVec3 feet = s.physics.character_state(p)->position;
    GIANT_CHECK(feet.x > 121.0);
    for (const DVec3& d : s.drops) {
        GIANT_CHECK(d.y > -1.0 && d.y < 0.2 && d.x > 117.0 && d.x < feet.x + 0.5 && std::fabs(d.z) < 0.4);
    }
    // A print each stride of 0.7 m, left and right of the way by turns, lying on the ground along it, each fainter
    // where it was laid later (it runs off).
    std::vector<render::Decal> marks;
    s.drips.decals(marks);
    GIANT_CHECK(marks.size() >= 6 && marks.size() <= 9);
    for (usize i = 0; i < marks.size(); ++i) {
        const render::Decal& m = marks[i];
        GIANT_CHECK(m.shape == render::DecalShape::wet && m.patch && std::fabs(m.position.y + 1.0) < 1e-3);
        GIANT_CHECK(std::fabs(std::fabs(m.position.z) - 0.09) < 0.02 && m.opacity > 0.1f && m.opacity <= 1.0f);
        const Vec3 along = rotate(m.rotation, {0.0f, 0.0f, 1.0f});
        GIANT_CHECK(m.size.z > m.size.x && along.x > 0.99f);
        GIANT_CHECK(m.foot == (m.position.z < 0.0 ? 1 : -1)); // (walking toward +x, its left is toward -z)
        if (i > 0) {
            GIANT_CHECK(m.position.z * marks[i - 1].position.z < 0.0);
            GIANT_CHECK(m.opacity <= marks[i - 1].opacity + 0.02f); // (the older have dried a little, by less)
            GIANT_CHECK(std::fabs(m.position.x - marks[i - 1].position.x - 0.7) < 0.1);
        }
    }
    // Stood still: a patch under it that spreads, one alone.
    s.physics.set_character_input(p, {});
    s.run(1.5);
    std::vector<render::Decal> stood;
    s.drips.decals(stood);
    const DVec3 here = s.physics.character_state(p)->position;
    const auto patch = [&here](const std::vector<render::Decal>& all) {
        float size = 0.0f;
        int found = 0;
        for (const render::Decal& m : all) {
            if (m.size.x == m.size.z && std::fabs(m.position.x - here.x) < 0.05) {
                ++found;
                size = m.size.x;
            }
        }
        return found == 1 ? size : 0.0f;
    };
    const float small = patch(stood);
    GIANT_CHECK(small > 0.5f);
    s.run(4.0);
    s.drips.decals(stood = {});
    GIANT_CHECK(patch(stood) > small + 0.05f && patch(stood) < 2.0f);
    // Fewer drops as time goes, none after a while; the marks dry and go.
    s.drops.clear();
    s.run(4.0);
    GIANT_CHECK(s.drops.size() < first);
    s.run(30.0);
    s.drops.clear();
    s.run(60.0);
    GIANT_CHECK(s.drops.empty() && s.drips.marks() == 0);
}

GIANT_TEST("water drips: a crate drips off its wet sides and wets the ground once it rests; none far off, none when off") {
    Shore s;
    const sim::BodyId crate = s.physics.add(box({0.0, 0.1, 0.0}, {0.5f, 0.5f, 0.5f}, sim::Motion::dynamic, 400.0f));
    s.run(3.0);
    s.physics.set_transform(crate, {120.0, -0.4, 0.0}, Quat{});
    s.run(4.0);
    GIANT_CHECK(!s.drops.empty() && s.drips.marks() == 1);
    for (const DVec3& d : s.drops) {
        const double side = std::max(std::fabs(d.x - 120.0), std::fabs(d.z));
        GIANT_CHECK(side > 0.45 && side < 0.56 && d.y > -1.05 && d.y < 0.15);
    }
    // The eye goes far off: no more of it. Time stood still, or a bad one: nothing.
    s.eye = {120.0, 1.0, 300.0};
    s.drops.clear();
    s.run(1.0);
    GIANT_CHECK(s.drops.empty() && s.drips.dripping() == 0);
    s.eye = {120.0, 1.0, 3.0};
    const auto count = [&s](const DVec3& at, float) { s.drops.push_back(at); };
    for (const double t : {0.0, -1.0, std::numeric_limits<double>::quiet_NaN(), std::numeric_limits<double>::infinity()}) {
        for (int i = 0; i < 50; ++i) s.drips.update(s.physics, s.wet, s.eye, t, count);
    }
    GIANT_CHECK(s.drops.empty());
    s.drips.on = false;
    s.run(1.0);
    GIANT_CHECK(s.drops.empty() && s.drips.marks() == 0);
}

GIANT_TEST("water drips: a crowd out of the water stays within its bounds; one that goes away while it drips is let go") {
    Shore s;
    std::vector<sim::CharacterId> people;
    for (int i = 0; i < 60; ++i) people.push_back(s.person({-30.0 + static_cast<double>(i), -1.0, 0.0}));
    s.run(0.5);
    for (usize i = 0; i < people.size(); ++i) {
        s.physics.set_character_position(people[i], {100.0 + 1.0 * static_cast<double>(i % 20), -1.0, 2.0 * static_cast<double>(i / 20)});
        s.physics.set_character_input(people[i], {.velocity = {0.0f, 0.0f, i % 2 == 0 ? 2.0f : -2.0f}});
    }
    usize most = 0;
    for (int k = 0; k < 20; ++k) {
        s.run(0.5);
        most = std::max(most, s.drips.dripping());
        GIANT_CHECK(s.drips.marks() <= WaterDrips::k_most_marks);
    }
    GIANT_CHECK(most == WaterDrips::k_most_things);
    GIANT_CHECK(s.drops.size() > 100 && s.drops.size() < 10 * 12 * WaterDrips::k_most_things); // (ten seconds, a dozen a second each at most)
    for (const sim::CharacterId p : people) s.physics.remove_character(p);
    s.run(0.1);
    GIANT_CHECK(s.drips.dripping() == 0);
}

GIANT_TEST("water drips: feet wet from the shallows leave prints as dark as from the deep; a giant's are as big as it is") {
    Shore s;
    world::Water w;
    w.kind = world::WaterKind::lake;
    w.level = -0.95f; // five centimetres deep
    w.outline = {{-50.0, -50.0}, {50.0, -50.0}, {50.0, 50.0}, {-50.0, 50.0}};
    s.physics.set_water(std::vector<world::Water>{w});
    const sim::CharacterId p = s.person({0.0, -1.0, 0.0});
    s.run(0.5);
    s.physics.set_character_position(p, {118.0, -1.0, 0.0});
    s.physics.set_character_input(p, {.velocity = {1.5f, 0.0f, 0.0f}});
    s.run(2.0);
    std::vector<render::Decal> marks;
    s.drips.decals(marks);
    GIANT_CHECK(marks.size() >= 3 && marks[0].opacity > 0.8f);
    s.physics.remove_character(p);
    s.run(70.0);
    GIANT_CHECK(s.drips.marks() == 0);
    // Thirty metres tall, seen from its head's height and behind; the ground slopes (12 degrees).
    s.physics.set_water(std::vector<world::Water>{w});
    const Quat slope = quat_from_axis_angle({0.0f, 0.0f, 1.0f}, 0.2f);
    sim::BodyDesc hill = box({0.0, 0.0, 400.0}, {150.0f, 0.5f, 150.0f});
    hill.rotation = slope;
    s.physics.add(hill);
    s.eye = {-40.0, 30.0, 400.0};
    const sim::CharacterId giant = s.person({0.0, -1.0, 0.0}, 30.0f);
    s.run(0.5);
    s.drops.clear();
    s.biggest = 0.0f;
    s.physics.set_character_position(giant, {0.0, 0.7, 390.0});
    s.physics.set_character_input(giant, {.velocity = {0.0f, 0.0f, 20.0f}});
    s.run(3.0);
    marks.clear();
    s.drips.decals(marks);
    GIANT_CHECK(marks.size() >= 3);
    for (const render::Decal& m : marks) {
        GIANT_CHECK(m.size.z > 5.0f && m.size.y > 2.0f && m.reach > 600.0f);
        // On the slope, leaning as it does.
        const Vec3 up = rotate(m.rotation, {0.0f, 1.0f, 0.0f});
        GIANT_CHECK(std::fabs(up.x + std::sin(0.2f)) < 0.02f);
        const double ground = 0.5 / std::cos(0.2) + m.position.x * std::tan(0.2);
        GIANT_CHECK(std::fabs(m.position.y - ground) < 0.05);
    }
    GIANT_CHECK(s.drops.empty() || s.biggest > 10.0f);
}

GIANT_TEST("water drips: who is told of step by step leaves its wet prints there, left and right, and nowhere else") {
    Shore s;
    const sim::CharacterId p = s.person({0.0, -1.0, 0.0});
    s.eye = {0.0, 1.0, 3.0};
    s.run(1.0);
    s.eye = {120.0, 1.0, 3.0};
    s.physics.set_character_position(p, {118.0, -1.0, 0.0});
    s.drips.steps_of(p);
    s.physics.set_character_input(p, {.velocity = {1.5f, 0.0f, 0.0f}});
    s.run(2.0);
    GIANT_CHECK(s.drips.marks() == 0 && s.drips.dripping() == 1); // (not told of a step)
    const DVec3 feet = s.physics.character_state(p)->position;
    s.drips.step({feet.x, -1.0, -0.1}, {1.0f, 0.0f, 0.0f}, 0.26, true);
    s.drips.step({feet.x + 0.4, -1.0, 0.1}, {1.0f, 0.0f, 0.0f}, 0.26, false);
    s.drips.step({feet.x + 9.0, -1.0, 0.1}, {1.0f, 0.0f, 0.0f}, 0.26, true);  // (none of its: too far)
    s.drips.step({feet.x, -1.0, 0.0}, {0.0f, 1.0f, 0.0f}, 0.26, true);        // (no way to point)
    s.run(0.05);
    std::vector<render::Decal> marks;
    s.drips.decals(marks);
    GIANT_CHECK(marks.size() == 2);
    if (marks.size() == 2) {
        GIANT_CHECK(marks[0].foot == 1 && marks[1].foot == -1 && marks[0].patch);
        GIANT_CHECK(marks[0].height_map == render::k_no_texture); // (none made: an outline)
        GIANT_CHECK(std::fabs(marks[0].position.x - feet.x) < 1e-3 && std::fabs(marks[0].position.z + 0.1) < 1e-3);
        GIANT_CHECK(std::fabs(rotate(marks[0].rotation, {0.0f, 0.0f, 1.0f}).x - 1.0f) < 1e-3f);
    }
    s.run(0.5);
    GIANT_CHECK(s.drips.marks() == 2); // (each once)
    // Through the picture of whose prints they are, as they are now.
    s.drips.pictures = {11, 12, 13};
    s.drips.decals(marks = {});
    GIANT_CHECK(marks.size() == 2 && marks[0].height_map == 11 && marks[1].height_map == 11);
    s.drips.sole = render::WetSole::bare;
    s.drips.decals(marks = {});
    GIANT_CHECK(marks.size() == 2 && marks[0].height_map == 13);
    // A figure grown ten times the one who walks: its own feet's size, and as far off as it strides.
    const DVec3 now = s.physics.character_state(p)->position;
    s.drips.step({now.x + 3.0, -1.0, 0.0}, {1.0f, 0.0f, 0.0f}, 2.6, true);
    s.run(0.05);
    s.drips.decals(marks = {});
    GIANT_CHECK(marks.size() == 3 && marks.back().size.z > 2.6f && std::fabs(marks.back().position.x - now.x - 3.0) < 1e-3);
    // Nobody told of: a print each stride again.
    s.drips.steps_of(sim::k_no_character);
    s.run(2.0);
    GIANT_CHECK(s.drips.marks() > 3);
}

GIANT_TEST("water drips: a step told of ahead up a stair, or behind down one, still finds its ground") {
    Shore s;
    s.physics.add(box({120.8, -1.0, 0.0}, {0.3f, 0.35f, 1.0f})); // (its top 0.35 m up)
    const sim::CharacterId p = s.person({0.0, -1.0, 0.0});
    s.run(1.0);
    s.physics.set_character_position(p, {120.1, -1.0, 0.0});
    s.drips.steps_of(p);
    s.run(0.2);
    s.drips.step({120.55, -1.0, 0.1}, {1.0f, 0.0f, 0.0f}, 0.26, false);
    s.run(0.05);
    s.physics.set_character_position(p, {120.8, -0.65, 0.0});
    s.run(0.2);
    s.drips.step({120.3, -0.65, -0.1}, {1.0f, 0.0f, 0.0f}, 0.26, true);
    s.run(0.05);
    std::vector<render::Decal> marks;
    s.drips.decals(marks);
    std::erase_if(marks, [](const render::Decal& m) { return m.foot == 0; });
    GIANT_CHECK(marks.size() == 2);
    if (marks.size() == 2) GIANT_CHECK(std::fabs(marks[0].position.y + 0.65) < 1e-3 && std::fabs(marks[1].position.y + 1.0) < 1e-3);
}

GIANT_TEST("water drips: a log's patch is long and thin as it lies, a leaning crate has one, on a lift nobody has any") {
    Shore s;
    const sim::BodyId log = s.physics.add(box({0.0, 0.0, 0.0}, {3.0f, 0.15f, 0.15f}, sim::Motion::dynamic, 250.0f));
    const sim::BodyId crate = s.physics.add(box({0.0, 0.0, 10.0}, {1.0f, 1.0f, 1.0f}, sim::Motion::dynamic, 3000.0f));
    const sim::CharacterId rider = s.person({5.0, -1.0, 5.0});
    s.run(2.0);
    const Quat turned = quat_from_axis_angle({0.0f, 1.0f, 0.0f}, 0.5f);
    s.physics.set_transform(log, {120.0, -0.85, 0.0}, turned);
    // The crate on a ramp of 15 degrees.
    const Quat lean = quat_from_axis_angle({1.0f, 0.0f, 0.0f}, 0.26f);
    sim::BodyDesc ramp = box({120.0, -1.0, 20.0}, {4.0f, 0.5f, 4.0f});
    ramp.rotation = lean;
    s.physics.add(ramp);
    s.physics.set_transform(crate, DVec3{120.0, -1.0, 20.0} + to_world(rotate(lean, {0.0f, 1.505f, 0.0f}), DVec3{}), lean);
    // A person carried by a platform that moves.
    sim::BodyDesc lift = box({110.0, 0.0, 0.0}, {2.0f, 0.1f, 2.0f}, sim::Motion::kinematic);
    s.physics.add(lift);
    s.physics.set_character_position(rider, {110.0, 0.1, 0.0});
    s.run(3.0);
    std::vector<render::Decal> marks;
    s.drips.decals(marks);
    bool long_one = false, leaning = false;
    for (const render::Decal& m : marks) {
        GIANT_CHECK(std::fabs(m.position.x - 110.0) > 3.0); // (none under the rider)
        if (std::fabs(m.position.z) < 2.0) {
            const Vec3 way = rotate(m.rotation, {0.0f, 0.0f, 1.0f});
            const Vec3 along = rotate(turned, {1.0f, 0.0f, 0.0f});
            long_one = m.size.z > 6.0f && m.size.x < 1.2f && std::fabs(dot(way, along)) > 0.99f;
        }
        if (std::fabs(m.position.z - 20.0) < 3.0) leaning = rotate(m.rotation, {0.0f, 1.0f, 0.0f}).y < 0.99f && m.size.x > 1.8f;
    }
    GIANT_CHECK(long_one);
    GIANT_CHECK(leaning);
}
