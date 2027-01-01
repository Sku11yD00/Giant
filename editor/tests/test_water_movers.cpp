// What makes waves in the water (water_movers.h), and the waves it makes.
#include "../src/water_movers.h"

#include "giant/world/water.h"
#include "giant_test.h"

#include <cmath>
#include <cstdio>
#include <limits>
#include <memory>
#include <utility>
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
    GIANT_CHECK(movers.sources().size() == 1 && movers.giants().size() == 1 && movers.giants()[0].half_along == 1.5f);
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

GIANT_TEST("water movers: what floats rides the waves of what goes by, by its own size, and settles after") {
    JobSystem jobs(2);
    sim::PhysicsWorld physics(jobs);
    physics.add(box({0.0, -10.5, 0.0}, {200.0f, 0.5f, 200.0f}));
    const std::vector<world::Water> water = lake();
    physics.set_water(water);
    // A small crate and a wide raft, floating, asleep.
    const sim::BodyId crate = physics.add(box({0.0, 0.0, 0.0}, {0.25f, 0.12f, 0.25f}, sim::Motion::dynamic, 24.0f));
    const sim::BodyId raft = physics.add(box({0.0, 0.0, 6.0}, {2.0f, 0.2f, 2.0f}, sim::Motion::dynamic, 1600.0f));
    WaterMovers movers;
    const auto run = [&](double seconds, const WaterMovers::Height& height, const auto& each) {
        for (int i = 0; i < static_cast<int>(seconds * 60.0); ++i) {
            movers.rock(physics, {0.0, 2.0, 0.0}, height);
            movers.after_step(physics, physics.step(1.0 / 60.0));
            each();
        }
    };
    run(12.0, {}, [] {});
    GIANT_CHECK(!physics.state(crate)->active && !physics.state(raft)->active);
    const double still = physics.state(crate)->position.y;
    // A boat goes by: waves of three centimetres, 1.5 m long, for five seconds. Woken, the crate rises and falls
    // and leans; the raft, wider than the waves, hardly.
    double t = 0.0, rise = 0.0, fall = 0.0;
    float lean = 0.0f, raft_lean = 0.0f;
    const auto leaning = [&physics](sim::BodyId b) { return 1.0f - rotate(physics.state(b)->rotation, {0.0f, 1.0f, 0.0f}).y; };
    run(5.0, [&t](double x, double, bool) { return static_cast<float>(0.03 * std::sin(4.19 * x - 6.4 * t)); }, [&] {
        t += 1.0 / 60.0;
        rise = std::max(rise, physics.state(crate)->position.y - still);
        fall = std::max(fall, still - physics.state(crate)->position.y);
        lean = std::max(lean, leaning(crate));
        raft_lean = std::max(raft_lean, leaning(raft));
    });
    const auto degrees = [](float l) { return std::acos(1.0 - static_cast<double>(l)) * 57.3; };
    std::printf("    rocked: up %.3f, down %.3f, crate leans %.1f degrees, raft %.1f\n", rise, fall, degrees(lean), degrees(raft_lean));
    GIANT_CHECK(rise > 0.01 && fall > 0.01 && rise < 0.08 && fall < 0.08);
    GIANT_CHECK(degrees(lean) > 2.0 && degrees(lean) < 25.0 && degrees(raft_lean) < 0.3 * degrees(lean));
    // And at rest again.
    run(15.0, {}, [] {});
    GIANT_CHECK(!physics.state(crate)->active && !physics.state(raft)->active && std::fabs(physics.state(crate)->position.y - still) < 0.01);
    // Its own waves, felt, do not drive it: dropped in from a little over the water it settles.
    physics.set_transform(crate, {0.0, still + 0.25, 0.0}, Quat{});
    const auto waves = std::make_unique<world::WakeField>();
    double last_second = 0.0;
    for (int i = 0; i < 150; ++i) {
        movers.rock(physics, {}, waves->awake() ? WaterMovers::Height([&waves](double x, double z, bool) { return waves->height(x, z); }) : WaterMovers::Height{});
        movers.after_step(physics, physics.step(1.0 / 60.0));
        waves->update(0.0, 0.0, 0.0f, 0.0f, movers.sources(), movers.take_steps());
        if (i >= 105) last_second = std::max(last_second, std::fabs(physics.state(crate)->position.y - still));
    }
    std::printf("    dropped in: %.4f m off in the last three quarters of a second\n", last_second);
    GIANT_CHECK(last_second < 0.03);
    // Later it rides what goes by as before.
    run(8.0, {}, [] {});
    rise = 0.0;
    run(5.0, [&t](double x, double, bool) { return static_cast<float>(0.03 * std::sin(4.19 * x - 6.4 * t)); }, [&] {
        t += 1.0 / 60.0;
        rise = std::max(rise, physics.state(crate)->position.y - still);
    });
    GIANT_CHECK(rise > 0.01);
}

GIANT_TEST("water movers: a thin plank stays in the water over every crest of waves higher than it lies deep") {
    JobSystem jobs(2);
    sim::PhysicsWorld physics(jobs);
    const std::vector<world::Water> water = lake();
    physics.set_water(water);
    const sim::BodyId plank = physics.add(box({0.0, 0.0, 0.0}, {0.5f, 0.02f, 0.15f}, sim::Motion::dynamic, 6.0f));
    WaterMovers movers;
    double t = 0.0;
    int dry = 0;
    double off = 0.0;
    for (int i = 0; i < 900; ++i, t += 1.0 / 60.0) {
        const auto wave = [&t](double x, double, bool) { return static_cast<float>(0.03 * std::sin(1.57 * x - 3.9 * t)); };
        movers.rock(physics, {}, i < 120 ? WaterMovers::Height{} : WaterMovers::Height(wave));
        movers.after_step(physics, physics.step(1.0 / 60.0));
        movers.take_steps();
        if (i < 240) continue; // (in, settled and riding them)
        const sim::BodyState at = *physics.state(plank);
        dry += std::none_of(physics.in_water().begin(), physics.in_water().end(), [plank](const auto& b) { return b.body == plank; }) ? 1 : 0;
        off = std::max(off, std::fabs(at.position.y - static_cast<double>(wave(at.position.x, at.position.z, false))));
    }
    std::printf("    a plank 4 cm thick on waves of 3 cm: dry in %d of 660 steps, %.3f m off the surface at most\n", dry, off);
    GIANT_CHECK(dry == 0 && off < 0.04);
}

GIANT_TEST("water movers: a sea's chop rocks small things more than big ones; wild waves throw nothing; bad ones are left out") {
    JobSystem jobs(2);
    sim::PhysicsWorld physics(jobs);
    physics.add(box({0.0, -10.5, 0.0}, {200.0f, 0.5f, 200.0f}));
    const std::vector<world::Water> water = lake();
    physics.set_water(water);
    const sim::BodyId small = physics.add(box({0.0, 0.0, 0.0}, {0.2f, 0.1f, 0.2f}, sim::Motion::dynamic, 13.0f));
    const sim::BodyId big = physics.add(box({10.0, 0.0, 0.0}, {3.0f, 0.5f, 3.0f}, sim::Motion::dynamic, 9000.0f));
    WaterMovers movers;
    const auto run = [&](double seconds, float high, float long_) {
        double t = 0.0;
        float lean_small = 0.0f, lean_big = 0.0f;
        for (int i = 0; i < static_cast<int>(seconds * 60.0); ++i, t += 1.0 / 60.0) {
            movers.rock(physics, {}, [&](double x, double, bool) {
                return high * static_cast<float>(std::sin(6.2831853 * x / long_ - std::sqrt(9.81 * 6.2831853 / long_) * t));
            });
            movers.after_step(physics, physics.step(1.0 / 60.0));
            movers.take_steps();
            const sim::BodyState a = *physics.state(small), b = *physics.state(big);
            lean_small = std::max(lean_small, 1.0f - rotate(a.rotation, {0.0f, 1.0f, 0.0f}).y);
            lean_big = std::max(lean_big, 1.0f - rotate(b.rotation, {0.0f, 1.0f, 0.0f}).y);
            GIANT_CHECK(std::isfinite(a.position.y) && std::fabs(a.position.y) < 1.5 && std::fabs(b.position.y) < 1.5);
        }
        return std::pair{lean_small, lean_big};
    };
    const auto [s, b] = run(8.0, 0.08f, 3.0f);
    std::printf("    chop: small leans %.1f degrees, big %.1f\n", std::acos(1.0 - s) * 57.3, std::acos(1.0 - b) * 57.3);
    GIANT_CHECK(s > 4.0f * b && s < 0.3f);
    run(6.0, 5.0f, 2.0f); // (absurd)
    movers.rock(physics, {}, [](double, double, bool) { return std::numeric_limits<float>::quiet_NaN(); });
    GIANT_CHECK(movers.rocked() == 0);
    movers.rock(physics, {500.0, 0.0, 0.0}, [](double x, double, bool) { return static_cast<float>(0.1 * std::sin(x)); });
    GIANT_CHECK(movers.rocked() == 0); // (far off)
    const std::vector<sim::PhysicsWorld::BodyRipple> bad{{small, std::numeric_limits<float>::infinity(), 0.0f, 0.0f}, {9999999u, 1.0f, 0.0f, 0.0f}, {}};
    physics.set_water_ripples(bad);
    physics.step(1.0 / 60.0);
    GIANT_CHECK(std::isfinite(physics.state(small)->position.y));
}
