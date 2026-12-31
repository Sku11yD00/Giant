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
    for (int i = 0; i < 1800; ++i) movers.after_step(physics, physics.step(1.0 / 60.0));
    GIANT_CHECK(movers.sources().size() == 1 && movers.take_steps() == 1000);
    if (movers.sources().size() != 1) return;
    const world::WakeSource s = movers.sources()[0];
    GIANT_CHECK(std::fabs(s.half_along - 1.5f) < 0.05f && std::fabs(s.half_across - 0.5f) < 0.05f && s.under == 0.0f);
    GIANT_CHECK(std::fabs(std::fabs(std::sin(s.yaw)) - 0.7071f) < 0.05f && std::sin(s.yaw) * std::cos(s.yaw) > 0.0f);
    GIANT_CHECK(s.depth > 0.2f && s.depth < 0.45f);
    // At rest long enough: asleep, still in it.
    for (int i = 0; i < 6000 && physics.state(id)->active; ++i) movers.after_step(physics, physics.step(1.0 / 60.0));
    for (int i = 0; i < 5; ++i) movers.after_step(physics, physics.step(1.0 / 60.0));
    GIANT_CHECK(!physics.state(id)->active && movers.sources().size() == 1);
    const auto waves = std::make_unique<world::WakeField>();
    waves->update(2.0, 1.0, 0.0f, 0.0f, movers.sources(), std::max(movers.take_steps(), 1u));
    GIANT_CHECK(!waves->awake());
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

GIANT_TEST("water movers: who wades makes a wake; one grown tall is left to the live water") {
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
        if (i >= 100) waves->update(0.0, 2.0, 0.0f, 0.0f, movers.sources(), movers.take_steps());
    }
    GIANT_CHECK(movers.sources().size() == 1);
    if (movers.sources().size() != 1) return;
    const world::WakeSource s = movers.sources()[0];
    GIANT_CHECK(s.half_along == d.radius && s.depth > 0.6f && s.depth < 0.9f && s.z > 2.0);
    float behind = 0.0f, ahead = 0.0f;
    for (double x = -0.6; x <= 0.6; x += 0.05) {
        behind = std::max(behind, std::fabs(waves->height(x, s.z - 0.6)));
        ahead = std::max(ahead, std::fabs(waves->height(x, s.z + 1.2)));
    }
    GIANT_CHECK(behind > 0.008f && behind > 4.0f * ahead);
}

GIANT_TEST("water movers: balls, leaning poles, sunk things, a crowd of them, and who swims") {
    JobSystem jobs(2);
    sim::PhysicsWorld physics(jobs);
    physics.add(box({0.0, -10.5, 0.0}, {200.0f, 0.5f, 200.0f})); // deep
    const std::vector<world::Water> water = lake();
    physics.set_water(water);
    WaterMovers movers;
    const auto only = [&](sim::BodyDesc d) {
        const sim::BodyId id = physics.add(d);
        movers.after_step(physics, physics.step(1.0 / 60.0));
        const world::WakeSource out = movers.sources().size() == 1 ? movers.sources()[0] : world::WakeSource{};
        physics.remove(id);
        movers.after_step(physics, physics.step(1.0 / 60.0));
        GIANT_CHECK(movers.sources().empty());
        return out;
    };
    // A ball is the same turned any way.
    sim::BodyDesc ball;
    ball.motion = sim::Motion::dynamic;
    ball.mass = 2000.0f;
    ball.parts.push_back({sim::SphereShape{1.0f}});
    const world::WakeSource flat = only(ball);
    ball.rotation = normalize(quat_from_axis_angle({0.6f, 0.0f, 0.8f}, 0.9f));
    const world::WakeSource turned = only(ball);
    GIANT_CHECK(std::fabs(flat.half_along - 1.0f) < 0.02f && std::fabs(flat.half_across - 1.0f) < 0.02f && std::fabs(flat.depth - 1.0f) < 0.05f);
    GIANT_CHECK(std::fabs(turned.half_along - flat.half_along) < 0.02f && std::fabs(turned.depth - flat.depth) < 0.02f);
    // A pole leaning over to x lies along x, a little under half way down and a little over alike.
    for (const float degrees : {44.0f, 46.0f}) {
        sim::BodyDesc pole = box({0.0, 0.0, 0.0}, {0.1f, 2.0f, 0.1f}, sim::Motion::dynamic, 60.0f);
        pole.rotation = quat_from_axis_angle({0.0f, 0.0f, 1.0f}, -degrees * 0.0174533f);
        const world::WakeSource s = only(pole);
        GIANT_CHECK(std::fabs(std::sin(s.yaw)) > 0.99f && s.half_along > 1.2f && s.half_along < 1.6f && s.half_across < 0.15f);
    }
    // One sunk: its top and its bottom, both from the surface.
    const world::WakeSource sunk = only(box({0.0, -2.0, 0.0}, {0.5f, 0.5f, 0.5f}, sim::Motion::dynamic, 1000.0f));
    GIANT_CHECK(std::fabs(sunk.under - 1.5f) < 0.05f && std::fabs(sunk.depth - 2.5f) < 0.05f);
    // Three hundred crates and someone swimming among them: everyone is there.
    for (int i = 0; i < 300; ++i) physics.add(box({-30.0 + 2.0 * (i % 30), 0.0, 5.0 + 2.0 * (i / 30)}, {0.4f, 0.4f, 0.4f}, sim::Motion::dynamic, 250.0f));
    sim::CharacterDesc d;
    d.position = {0.0, -1.3, 0.0};
    const sim::CharacterId swimmer = physics.add_character(d);
    sim::CharacterInput in;
    in.velocity = {-1.5f, 0.0f, 0.0f};
    physics.set_character_input(swimmer, in);
    for (int i = 0; i < 90; ++i) movers.after_step(physics, physics.step(1.0 / 60.0));
    GIANT_CHECK(movers.sources().size() == 301);
    const world::WakeSource s = movers.sources().back();
    GIANT_CHECK(physics.character_state(swimmer)->swimming && std::sin(s.yaw) < -0.99f && s.half_along > 0.7f && s.half_across == d.radius);
    GIANT_CHECK(s.depth > 0.3f && s.depth < 0.6f && s.x < -1.0);
}
