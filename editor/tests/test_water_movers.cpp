// What makes waves in the water (water_movers.h), and the waves it makes.
#include "../src/water_movers.h"

#include "giant/world/water.h"
#include "giant_test.h"

#include <cmath>
#include <memory>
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

std::vector<world::Water> lake() {
    world::Water w;
    w.name = "lake";
    w.kind = world::WaterKind::lake;
    w.outline = {{-50.0, -50.0}, {50.0, -50.0}, {50.0, 50.0}, {-50.0, 50.0}};
    return {w};
}

} // namespace

GIANT_TEST("water movers: a crate floating is its waterline's oval, asleep still in the water, gone when lifted out") {
    JobSystem jobs(2);
    sim::PhysicsWorld physics(jobs);
    physics.add(box({0.0, -4.5, 0.0}, {200.0f, 0.5f, 200.0f}));
    const std::vector<world::Water> water = lake();
    physics.set_water(water);
    // A beam 3 x 0.6 x 1 m, half as heavy as water, turned a quarter of the way to x.
    sim::BodyDesc beam = box({2.0, 0.1, 1.0}, {0.5f, 0.3f, 1.5f}, sim::Motion::dynamic, 900.0f);
    beam.rotation = quat_from_axis_angle({0.0f, 1.0f, 0.0f}, 0.7853982f);
    const sim::BodyId id = physics.add(beam);
    WaterMovers movers;
    const auto waves = std::make_unique<world::WakeField>();
    bool stirred = false;
    for (int i = 0; i < 1800; ++i) {
        movers.after_step(physics, physics.step(1.0 / 60.0));
        waves->update(2.0, 1.0, 0.0f, 0.0f, movers.sources(), movers.take_steps());
        stirred = stirred || waves->awake();
    }
    GIANT_CHECK(stirred && movers.sources().size() == 1);
    if (movers.sources().size() != 1) return;
    const world::WakeSource s = movers.sources()[0];
    GIANT_CHECK(std::fabs(s.half_along - 1.5f) < 0.05f && std::fabs(s.half_across - 0.5f) < 0.05f && s.under == 0.0f);
    GIANT_CHECK(std::fabs(std::fabs(std::sin(s.yaw)) - 0.7071f) < 0.05f && std::sin(s.yaw) * std::cos(s.yaw) > 0.0f);
    GIANT_CHECK(s.depth > 0.2f && s.depth < 0.45f);
    // At rest long enough: asleep, still in it, and the water still again.
    for (int i = 0; i < 6000 && (physics.state(id)->active || waves->awake()); ++i) {
        movers.after_step(physics, physics.step(1.0 / 60.0));
        waves->update(2.0, 1.0, 0.0f, 0.0f, movers.sources(), movers.take_steps());
    }
    GIANT_CHECK(!physics.state(id)->active && movers.sources().size() == 1 && !waves->awake());
    // A call that ran no step changes nothing.
    movers.after_step(physics, 0);
    GIANT_CHECK(movers.sources().size() == 1 && movers.take_steps() == 0);
    physics.set_transform(id, {120.0, -3.0, 0.0}, Quat{});
    for (int i = 0; i < 5; ++i) movers.after_step(physics, physics.step(1.0 / 60.0));
    GIANT_CHECK(movers.sources().empty());
    waves->update(2.0, 1.0, 0.0f, 0.0f, movers.sources(), movers.take_steps());
    GIANT_CHECK(waves->awake()); // (the water runs in where it lay)
    // Gone altogether, and stopped.
    physics.set_transform(id, {0.0, 0.0, 0.0}, Quat{});
    movers.after_step(physics, physics.step(1.0 / 60.0));
    GIANT_CHECK(movers.sources().size() == 1);
    physics.remove(id);
    movers.after_step(physics, physics.step(1.0 / 60.0));
    GIANT_CHECK(movers.sources().empty());
    const u64 starts = movers.starts();
    movers.clear();
    GIANT_CHECK(movers.starts() == starts + 1 && movers.take_steps() == 0);
}

GIANT_TEST("water movers: who wades and who swims makes a wake; one grown tall is left to the live water") {
    JobSystem jobs(2);
    sim::PhysicsWorld physics(jobs);
    physics.add(box({0.0, -1.3, 0.0}, {200.0f, 0.5f, 200.0f})); // 0.8 m of water
    const std::vector<world::Water> water = lake();
    physics.set_water(water);
    sim::CharacterDesc d;
    d.position = {0.0, -0.8, 0.0};
    const sim::CharacterId wader = physics.add_character(d);
    sim::CharacterDesc tall = d;
    tall.position = {10.0, -0.8, 0.0};
    tall.height = 9.0f;
    tall.radius = 1.5f;
    physics.add_character(tall);
    sim::CharacterInput in;
    in.velocity = {0.0f, 0.0f, 1.2f};
    physics.set_character_input(wader, in);
    WaterMovers movers;
    const auto waves = std::make_unique<world::WakeField>();
    for (int i = 0; i < 180; ++i) {
        movers.after_step(physics, physics.step(1.0 / 60.0));
        waves->update(0.0, 2.0, 0.0f, 0.0f, movers.sources(), movers.take_steps());
    }
    GIANT_CHECK(movers.sources().size() == 1);
    if (movers.sources().size() != 1) return;
    const world::WakeSource s = movers.sources()[0];
    GIANT_CHECK(s.half_along == d.radius && s.depth > 0.6f && s.depth < 0.9f && s.z > 2.0);
    float behind = 0.0f, ahead = 0.0f;
    for (double x = -0.6; x <= 0.6; x += 0.05) {
        behind = std::max(behind, std::fabs(waves->height(x, s.z - 1.2)));
        ahead = std::max(ahead, std::fabs(waves->height(x, s.z + 1.2)));
    }
    GIANT_CHECK(behind > 0.01f && behind > 5.0f * ahead);
}
