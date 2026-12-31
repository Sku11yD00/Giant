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
            drips.update(physics, wet, eye, 1.0 / 60.0, [this](const DVec3& at) { drops.push_back(at); });
        }
    }
    sim::CharacterId person(DVec3 at) {
        sim::CharacterDesc d;
        d.height = 1.8f;
        d.radius = 0.3f;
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
        GIANT_CHECK(m.size.z > m.size.x && std::fabs(along.x) > 0.99f);
        if (i > 0) {
            GIANT_CHECK(m.position.z * marks[i - 1].position.z < 0.0);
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
    const auto count = [&s](const DVec3& at) { s.drops.push_back(at); };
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
    GIANT_CHECK(s.drops.size() < 600 * WaterDrips::k_most_things);
    for (const sim::CharacterId p : people) s.physics.remove_character(p);
    s.run(0.1);
    GIANT_CHECK(s.drips.dripping() == 0);
}
