// Ropes and chains: a line sags between its ends as long as it is, hangs
// free from one, swings in the wind, lies on the ground, is thrown by a
// blast, sleeps when still, and its work stays bounded.
#include "giant/sim/rope.h"

#include "giant/core/text_files.h"

#include "giant_test.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <vector>

using namespace giant;
using namespace giant::sim;

namespace {

WindState blowing(float speed) {
    WindState w;
    w.velocity = {0.0f, 0.0f, speed}; // along +z: across a rope that runs along x
    w.gustiness = 0.0f;
    return w;
}

void run(Ropes& ropes, const WindState& wind, float seconds, const Ropes::Ground* ground = nullptr) {
    for (float t = 0.0f; t < seconds; t += 1.0f / 60.0f) ropes.step(1.0 / 60.0, wind, {}, ground);
}

bool finite(const Vec3& v) { return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z); }

// The line's length as it lies: its pieces added up.
float measured(const Ropes::Line& line) {
    float sum = 0.0f;
    for (usize i = 0; i + 1 < line.points().size(); ++i) sum += length(line.points()[i + 1] - line.points()[i]);
    return sum;
}

float lowest(const Ropes::Line& line) {
    float y = 1e9f;
    for (const Vec3& p : line.points()) y = std::min(y, p.y);
    return y;
}

Vec3 apply(const Mat4& m, const Vec3& p) {
    const Vec4 r = m * Vec4{p.x, p.y, p.z, 1.0f};
    return {r.x, r.y, r.z};
}

} // namespace

GIANT_TEST("rope: its points follow its length within the limit; bad numbers are brought in; its ends are held as asked") {
    world::RopeSettings s; // 2 m apart, slack 1.1: 2.2 m
    GIANT_CHECK(std::fabs(rope_length(s) - 2.2f) < 1e-5f && rope_points(s) == 16);
    const Ropes::Line line(s, {0.0f, -1.0f, 0.0f});
    GIANT_CHECK(line.points().size() == 16 && line.held(0) && line.held(15) && !line.held(1) && !line.held(14));
    GIANT_CHECK(std::fabs(line.spacing() * 15.0f - 2.2f) < 1e-5f);
    // The straight rope its mesh is made as: along `end`, as long as the rope.
    GIANT_CHECK(length(line.rest()[0]) == 0.0f && std::fabs(line.rest().back().x - 2.2f) < 1e-5f && line.rest().back().y == 0.0f);
    s.end = {60.0f, 0.0f, 0.0f};
    GIANT_CHECK(rope_points(s) == k_max_rope_points);
    s.hold_end = false;
    const Ropes::Line loose(s, {0.0f, -1.0f, 0.0f});
    GIANT_CHECK(loose.held(0) && !loose.held(k_max_rope_points - 1));
    world::RopeSettings bad;
    bad.end = {NAN, 0.0f, 0.0f};
    bad.slack = 99.0f;
    bad.thickness = -1.0f;
    bad.weight = NAN;
    bad.look = static_cast<world::RopeLook>(7);
    const world::RopeSettings c = clean(bad);
    GIANT_CHECK(c.end == world::RopeSettings{}.end && c.slack == 3.0f && c.thickness == 0.005f && c.weight == world::RopeSettings{}.weight &&
                c.look == world::RopeLook::rope && world::rope_problem(c).empty());
    bad = {};
    bad.end = {0.0f, 0.0f, 0.0f};
    GIANT_CHECK(length(clean(bad).end) >= 0.05f);
    bad.end = {0.0f, 500.0f, 0.0f};
    GIANT_CHECK(std::fabs(length(clean(bad).end) - world::k_max_rope_span) < 1e-3f);
}

GIANT_TEST("rope: held at both ends it sags as deep as its slack allows, keeps its length, and sleeps in calm air") {
    Ropes ropes;
    world::RopeSettings s;
    s.end = {4.0f, 0.0f, 0.0f};
    s.slack = 1.2f;
    ropes.set(1, s, {});
    world::RopeSettings taut = s;
    taut.slack = 1.0f;
    world::Transform beside;
    beside.position = {0.0, 0.0, 5.0};
    ropes.set(2, taut, beside);
    run(ropes, {}, 8.0f);
    const Ropes::Line& line = *ropes.find(1);
    GIANT_CHECK(length(line.points().front()) == 0.0f && length(line.points().back() - s.end) == 0.0f);
    GIANT_CHECK(std::fabs(measured(line) - 4.8f) < 0.05f);
    // A catenary 4.8 m long over 4 m hangs about 1.2 m deep; lowest at its middle.
    const float deep = -lowest(line);
    std::printf("    4 m span, slack 1.2: hangs %.3f m deep; taut: %.3f m\n", static_cast<double>(deep), static_cast<double>(-lowest(*ropes.find(2))));
    GIANT_CHECK(deep > 1.05f && deep < 1.35f);
    GIANT_CHECK(std::fabs(line.points()[line.points().size() / 2].x - 2.0f) < 0.2f);
    GIANT_CHECK(-lowest(*ropes.find(2)) < 0.2f); // (taut: all but straight)
    GIANT_CHECK(line.asleep() && ropes.find(2)->asleep() && ropes.stats().asleep == 2 && ropes.stats().simulated == 0);
    // Asleep: nothing moves, the version stays.
    const u64 version = line.version();
    run(ropes, {}, 1.0f);
    GIANT_CHECK(line.version() == version && ropes.stats().steps == 0);
}

GIANT_TEST("rope: one end free it hangs straight down from the other, whichever way the entity is turned") {
    Ropes ropes;
    world::RopeSettings s;
    s.end = {3.0f, 0.0f, 0.0f};
    s.slack = 1.0f;
    s.hold_end = false;
    ropes.set(1, s, {});
    world::Transform turned;
    turned.position = {10.0, 0.0, 0.0};
    turned.rotation = quat_from_axis_angle({0.0f, 0.0f, 1.0f}, 1.2f);
    ropes.set(2, s, turned);
    run(ropes, {}, 10.0f);
    const Vec3 tip = ropes.find(1)->points().back();
    GIANT_CHECK(std::fabs(tip.x) < 0.05f && std::fabs(tip.z) < 0.05f && std::fabs(tip.y + 3.0f) < 0.08f);
    // The turned one: straight down in the world, so along the turned-back down in its own space.
    const Vec3 world_tip = rotate(turned.rotation, ropes.find(2)->points().back());
    GIANT_CHECK(std::fabs(world_tip.x) < 0.05f && std::fabs(world_tip.z) < 0.05f && std::fabs(world_tip.y + 3.0f) < 0.08f);
}

GIANT_TEST("rope: the wind swings it, a storm further than a breeze, a heavy chain less than a light line; never a wild number") {
    const auto blown = [](float speed, float weight, float thickness) {
        Ropes ropes;
        world::RopeSettings s;
        s.end = {4.0f, 0.0f, 0.0f};
        s.slack = 1.2f;
        s.weight = weight;
        s.thickness = thickness;
        ropes.set(1, s, {});
        run(ropes, blowing(speed), 10.0f);
        const Ropes::Line& line = *ropes.find(1);
        float z = 0.0f;
        for (const Vec3& p : line.points()) {
            GIANT_CHECK(finite(p));
            z = std::max(z, p.z);
        }
        GIANT_CHECK(std::fabs(measured(line) - 4.8f) < 0.1f && ropes.stats().resets == 0);
        return z;
    };
    const float breeze = blown(3.0f, 0.3f, 0.03f), storm = blown(25.0f, 0.3f, 0.03f), chain = blown(25.0f, 8.0f, 0.06f);
    std::printf("    blown sideways: breeze %.3f m, storm %.3f m, a heavy chain in the storm %.3f m\n", static_cast<double>(breeze),
                static_cast<double>(storm), static_cast<double>(chain));
    GIANT_CHECK(breeze > 0.01f && storm > breeze + 0.3f && chain < storm * 0.5f);
    // A hurricane, a feather of a line and a long frame: still sane.
    GIANT_CHECK(std::isfinite(blown(90.0f, 0.01f, 0.5f)));
}

GIANT_TEST("rope: it lies on the ground under it, never below; a slope too; and no ground is no floor") {
    Ropes ropes;
    world::RopeSettings s;
    s.end = {6.0f, 0.0f, 0.0f};
    s.slack = 1.5f; // would hang about 2.6 m deep
    s.thickness = 0.1f;
    world::Transform high;
    high.position = {0.0, 1.0, 0.0}; // its ends a metre up
    ropes.set(1, s, high);
    const Ropes::Ground flat = [](double, double) { return std::optional<double>(0.0); };
    run(ropes, {}, 14.0f, &flat);
    const Ropes::Line& line = *ropes.find(1);
    // In its own space the ground is at -1: nothing under it but by a hair, its middle lying on it.
    GIANT_CHECK(lowest(line) > -1.0f + 0.05f - 0.01f && lowest(line) < -1.0f + 0.05f + 0.02f);
    GIANT_CHECK(line.grounded() >= 8 && std::fabs(measured(line) - 9.0f) < 0.2f);
    GIANT_CHECK(line.asleep()); // lying there it comes to rest
    // A slope rising along x: each point stays over it.
    Ropes sloped;
    sloped.set(1, s, high);
    const Ropes::Ground slope = [](double x, double) { return std::optional<double>(0.25 * x - 0.5); };
    run(sloped, {}, 10.0f, &slope);
    for (const Vec3& p : sloped.find(1)->points()) {
        if (&p == &sloped.find(1)->points().front() || &p == &sloped.find(1)->points().back()) continue; // held where they are
        GIANT_CHECK(static_cast<double>(p.y) + 1.0 >= 0.25 * static_cast<double>(p.x) - 0.5 + 0.05 - 0.03);
    }
    // No ground there (past the land's edge), or none given: it hangs as deep as it will.
    Ropes over;
    over.set(1, s, high);
    const Ropes::Ground none = [](double, double) { return std::optional<double>(); };
    run(over, {}, 10.0f, &none);
    GIANT_CHECK(lowest(*over.find(1)) < -2.0f && over.find(1)->grounded() == 0);
}

GIANT_TEST("rope: a blast throws it and wakes it, a push moves what it reaches, a move of its entity wakes it") {
    Ropes ropes;
    world::RopeSettings s;
    s.end = {4.0f, 0.0f, 0.0f};
    s.slack = 1.2f;
    ropes.set(1, s, {});
    run(ropes, {}, 8.0f);
    GIANT_CHECK(ropes.find(1)->asleep());
    const u64 version = ropes.find(1)->version();
    ropes.blast({2.0, -1.2, -1.0}, 4.0f, 50.0f); // beside its middle: thrown towards +z
    GIANT_CHECK(!ropes.find(1)->asleep());
    run(ropes, {}, 0.3f);
    float z = 0.0f;
    for (const Vec3& p : ropes.find(1)->points()) z = std::max(z, p.z);
    GIANT_CHECK(z > 0.2f && ropes.find(1)->version() != version);
    GIANT_CHECK(length(ropes.find(1)->points().front()) == 0.0f); // (its held ends stay)
    run(ropes, {}, 20.0f);
    GIANT_CHECK(ropes.find(1)->asleep());
    // Out of reach, or nonsense: nothing.
    ropes.blast({50.0, 0.0, 0.0}, 4.0f, 50.0f);
    ropes.blast({2.0, 0.0, 0.0}, NAN, 50.0f);
    ropes.push({2.0, 0.0, 0.0}, 3.0f, {NAN, 0.0f, 0.0f});
    GIANT_CHECK(ropes.find(1)->asleep());
    ropes.push({2.0, -1.2, 0.0}, 1.0f, {0.0f, 3.0f, 0.0f});
    GIANT_CHECK(!ropes.find(1)->asleep());
    run(ropes, {}, 20.0f);
    world::Transform moved;
    moved.position = {0.0, 2.0, 0.0};
    ropes.set(1, s, moved);
    GIANT_CHECK(!ropes.find(1)->asleep());
    // New settings: made again, its version moving on.
    const u64 before = ropes.find(1)->version();
    s.slack = 2.0f;
    ropes.set(1, s, moved);
    GIANT_CHECK(ropes.find(1)->version() > before && ropes.find(1)->points().size() == rope_points(s));
    ropes.remove(1);
    GIANT_CHECK(ropes.find(1) == nullptr && ropes.stats().lines == 0);
}

GIANT_TEST("rope: its pose takes the straight rope to where it lies, turned as it runs, without a twist coming in") {
    Ropes ropes;
    world::RopeSettings s;
    s.end = {0.0f, 0.0f, 5.0f};
    s.slack = 1.4f;
    ropes.set(1, s, {});
    run(ropes, blowing(12.0f), 3.0f);
    const Ropes::Line& line = *ropes.find(1);
    std::vector<Mat4> skin;
    line.skin(skin);
    GIANT_CHECK(skin.size() == line.points().size());
    const Vec3 along{1.0f, 0.0f, 0.0f}; // the straight rope lies along x
    for (usize i = 0; i < skin.size(); ++i) {
        // Each point of the straight rope lands where the line is.
        GIANT_CHECK(length(apply(skin[i], line.rest()[i]) - line.points()[i]) < 1e-3f);
        // The straight rope's direction is turned into the way the rope runs there.
        const Vec3 ahead = apply(skin[i], line.rest()[i] + along) - line.points()[i];
        const Vec3 run_here = normalize_or_zero(line.points()[std::min(i + 1, skin.size() - 1)] - line.points()[i > 0 ? i - 1 : 0]);
        GIANT_CHECK(std::fabs(length(ahead) - 1.0f) < 1e-3f && dot(ahead, run_here) > 0.999f);
        // No twist: a side of the rope turns little from one point to the next (only as the rope bends).
        if (i > 0) {
            const Vec3 side{0.0f, 1.0f, 0.0f};
            const Vec3 a = apply(skin[i - 1], line.rest()[i - 1] + side) - line.points()[i - 1];
            const Vec3 b = apply(skin[i], line.rest()[i] + side) - line.points()[i];
            GIANT_CHECK(dot(a, b) > 0.9f);
        }
    }
    GIANT_CHECK(line.bounds_radius() > 2.0f && line.bounds_radius() < 6.0f);
}

GIANT_TEST("rope: work is bounded: the nearest lines move every frame, the rest in turns and none never; far ones are not looked at") {
    RopeSettingsSim limits;
    limits.max_simulated = 4;
    limits.max_points = 100;
    limits.distance = 51.5; // (between two lines: 18 in reach)
    Ropes ropes(limits);
    world::RopeSettings s; // 16 points each
    for (u32 i = 0; i < 40; ++i) {
        world::Transform t;
        t.position = {0.0, 0.0, 3.0 * static_cast<double>(i)};
        ropes.set(i + 1, s, t);
    }
    ropes.step(1.0 / 60.0, blowing(8.0f), {});
    const RopeStats stats = ropes.stats();
    GIANT_CHECK(stats.lines == 40 && stats.simulated == 4 && stats.steps == 4);
    const u64 fresh = ropes.find(40)->version();
    GIANT_CHECK(ropes.find(1)->version() != fresh && ropes.find(4)->version() != fresh && ropes.find(5)->version() == fresh);
    // More are awake in reach than the budget holds: the two nearest move every frame, the others two at a
    // time in turn, and how many had no turn is told.
    const u32 in_reach = stats.simulated + stats.waiting;
    GIANT_CHECK(in_reach == 18);
    std::vector<u64> before(40);
    std::vector<u32> turns(40, 0);
    const u32 frames = 4 * in_reach;
    for (u32 f = 0; f < frames; ++f) {
        for (u32 i = 0; i < 40; ++i) before[i] = ropes.find(i + 1)->version();
        ropes.step(1.0 / 60.0, blowing(8.0f), {});
        GIANT_CHECK(ropes.stats().simulated == 4 && ropes.stats().waiting == in_reach - 4);
        for (u32 i = 0; i < 40; ++i) turns[i] += ropes.find(i + 1)->version() != before[i] ? 1u : 0u;
    }
    GIANT_CHECK(turns[0] == frames && turns[1] == frames);
    // (Each of the others once in every (in_reach - 2) / 2 frames, to the frame.)
    for (u32 i = 2; i < in_reach; ++i) GIANT_CHECK(turns[i] == 2 * frames / (in_reach - 2));
    for (u32 i = in_reach; i < 40; ++i) GIANT_CHECK(turns[i] == 0);
    // Frames half a step long: a frame with no step is no turn, so each still has its share.
    std::fill(turns.begin(), turns.end(), 0u);
    for (u32 f = 0; f < 2 * frames; ++f) {
        for (u32 i = 0; i < 40; ++i) before[i] = ropes.find(i + 1)->version();
        ropes.step(1.0 / 120.0, blowing(8.0f), {});
        for (u32 i = 0; i < 40; ++i) turns[i] += ropes.find(i + 1)->version() != before[i] ? 1u : 0u;
    }
    GIANT_CHECK(turns[0] == frames);
    for (u32 i = 2; i < in_reach; ++i) GIANT_CHECK(turns[i] == 2 * frames / (in_reach - 2));
    // One moved since it was laid among its solids has the first turn, whoever's turn it is: twice running.
    for (u32 again = 0; again < 2; ++again) {
        world::Transform moved;
        moved.position = {0.01 * (again + 1), 0.0, 3.0 * 10.0};
        ropes.set(11, s, moved);
        const u64 was = ropes.find(11)->version();
        ropes.step(1.0 / 60.0, blowing(8.0f), {});
        GIANT_CHECK(ropes.find(11)->version() != was && ropes.stats().simulated == 4);
    }
    // Lines moved every frame (on a thing that moves) do not keep the turns from the others.
    std::fill(turns.begin(), turns.end(), 0u);
    for (u32 f = 0; f < frames; ++f) {
        for (u32 i = 2; i < 8; ++i) {
            world::Transform moved;
            moved.position = {0.001 * (f + 1), 0.0, 3.0 * static_cast<double>(i)};
            ropes.set(i + 1, s, moved);
        }
        for (u32 i = 0; i < 40; ++i) before[i] = ropes.find(i + 1)->version();
        ropes.step(1.0 / 60.0, blowing(8.0f), {});
        GIANT_CHECK(ropes.stats().simulated == 4);
        for (u32 i = 0; i < 40; ++i) turns[i] += ropes.find(i + 1)->version() != before[i] ? 1u : 0u;
    }
    for (u32 i = 8; i < in_reach; ++i) GIANT_CHECK(turns[i] >= 3);
    for (u32 i = 2; i < 8; ++i) {
        world::Transform back;
        back.position = {0.0, 0.0, 3.0 * static_cast<double>(i)};
        ropes.set(i + 1, s, back);
    }
    // The wind dropped, every one of them comes to rest in its turn: none is left as it was made.
    float took = 0.0f;
    for (; took < 600.0f && ropes.stats().asleep < in_reach; took += 5.0f) run(ropes, {}, 5.0f);
    std::printf("    %u lines awake in reach with a budget of 4: all at rest %.0f s after the wind dropped\n", in_reach, static_cast<double>(took));
    GIANT_CHECK(ropes.stats().asleep == in_reach && ropes.stats().waiting == 0);
    // The point budget: 100 points is 6 lines of 16.
    limits.max_simulated = 64;
    Ropes by_points(limits);
    for (u32 i = 0; i < 40; ++i) {
        world::Transform t;
        t.position = {0.0, 0.0, 3.0 * static_cast<double>(i)};
        by_points.set(i + 1, s, t);
    }
    by_points.step(1.0 / 60.0, blowing(8.0f), {});
    GIANT_CHECK(by_points.stats().simulated == 6);
    {
        // In turns by points too: the three nearest every frame, the fifteen others three at a time.
        std::vector<u64> was(40);
        std::vector<u32> moved(40, 0);
        for (u32 f = 0; f < 60; ++f) {
            for (u32 i = 0; i < 40; ++i) was[i] = by_points.find(i + 1)->version();
            by_points.step(1.0 / 60.0, blowing(8.0f), {});
            GIANT_CHECK(by_points.stats().simulated == 6 && by_points.stats().waiting == 12);
            for (u32 i = 0; i < 40; ++i) moved[i] += by_points.find(i + 1)->version() != was[i] ? 1u : 0u;
        }
        for (u32 i = 0; i < 3; ++i) GIANT_CHECK(moved[i] == 60);
        for (u32 i = 3; i < 18; ++i) GIANT_CHECK(moved[i] == 12);
    }
    {
        // A budget of one line: each has it in turn. A budget of none: nothing moves.
        limits.max_simulated = 1;
        Ropes one(limits);
        limits.max_simulated = 0;
        Ropes none(limits);
        for (u32 i = 0; i < 3; ++i) {
            world::Transform t;
            t.position = {0.0, 0.0, 3.0 * static_cast<double>(i)};
            one.set(i + 1, s, t);
            none.set(i + 1, s, t);
        }
        u32 moved[3] = {};
        for (u32 f = 0; f < 30; ++f) {
            const u64 was[3] = {one.find(1)->version(), one.find(2)->version(), one.find(3)->version()};
            one.step(1.0 / 60.0, blowing(8.0f), {});
            none.step(1.0 / 60.0, blowing(8.0f), {});
            GIANT_CHECK(one.stats().simulated == 1 && one.stats().waiting == 2 && none.stats().simulated == 0);
            for (u32 i = 0; i < 3; ++i) moved[i] += one.find(i + 1)->version() != was[i] ? 1u : 0u;
        }
        GIANT_CHECK(moved[0] == 10 && moved[1] == 10 && moved[2] == 10);
        // A long line among short ones, longer than what the nearest leave of the points: it has its turn all the same.
        limits.max_simulated = 64;
        limits.max_points = 60;
        Ropes mixed(limits);
        world::RopeSettings long_one;
        long_one.end = {0.0f, -9.0f, 0.0f};
        long_one.hold_end = false;
        for (u32 i = 0; i < 6; ++i) {
            world::Transform t;
            t.position = {0.0, 20.0, 3.0 * static_cast<double>(i)};
            mixed.set(i + 1, i == 4 ? long_one : s, t);
        }
        GIANT_CHECK(mixed.find(5)->points().size() > 60);
        u32 long_moved = 0, short_moved = 0;
        for (u32 f = 0; f < 60; ++f) {
            const u64 was_long = mixed.find(5)->version(), was_short = mixed.find(6)->version();
            mixed.step(1.0 / 60.0, blowing(8.0f), {});
            long_moved += mixed.find(5)->version() != was_long ? 1u : 0u;
            short_moved += mixed.find(6)->version() != was_short ? 1u : 0u;
        }
        GIANT_CHECK(long_moved >= 10 && short_moved >= 10);
    }
    // A long frame: at most max_steps, the rest of the time dropped.
    by_points.step(5.0, blowing(8.0f), {});
    GIANT_CHECK(by_points.stats().steps == 6 * 4);
    by_points.step(-1.0, blowing(8.0f), {});
    by_points.step(NAN, blowing(8.0f), {});
    GIANT_CHECK(by_points.stats().steps == 0);
}

GIANT_TEST("rope stress: 64 long chains in a storm over rough ground stay sane, and a frame of them stays small") {
    Ropes ropes;
    world::RopeSettings s;
    s.end = {20.0f, 0.0f, 0.0f};
    s.slack = 1.3f;
    s.look = world::RopeLook::chain;
    s.weight = 3.0f;
    s.thickness = 0.08f;
    for (u32 i = 0; i < 64; ++i) {
        world::Transform t;
        t.position = {0.0, 2.0, 1.0 * static_cast<double>(i)};
        t.rotation = quat_from_axis_angle({0.0f, 1.0f, 0.0f}, 0.1f * static_cast<float>(i));
        world::RopeSettings each = s;
        each.hold_end = (i & 1u) == 0;
        ropes.set(i + 1, each, t);
    }
    const Ropes::Ground rough = [](double x, double z) { return std::optional<double>(0.4 * std::sin(0.7 * x) * std::cos(0.9 * z)); };
    WindState storm = blowing(30.0f);
    storm.gustiness = 1.0f;
    run(ropes, storm, 2.0f, &rough);
    const auto t0 = std::chrono::steady_clock::now();
    const int frames = 120;
    for (int f = 0; f < frames; ++f) {
        if (f == 30) ropes.blast({5.0, 1.0, 20.0}, 30.0f, 4000.0f);
        ropes.step(1.0 / 60.0, storm, {}, &rough);
    }
    const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count() / frames;
    const RopeStats stats = ropes.stats();
    std::printf("    64 chains of 64 points (the point budget moves %u of them): %.3f ms a frame on one thread, %u points on the ground\n",
                stats.simulated, ms, stats.grounded);
    GIANT_CHECK(stats.resets == 0 && stats.simulated == 32 && stats.grounded > 0);
    for (const auto& [id, line] : ropes.lines()) {
        for (const Vec3& p : line.points()) GIANT_CHECK(finite(p) && length(p) < 40.0f);
        GIANT_CHECK(measured(line) < line.metres() * 1.1f);
    }
}

GIANT_TEST("rope: no piece is left stretched, at a held end or in a storm, and bad wind or settings never reset it") {
    for (const float slack : {1.0f, 1.02f, 1.2f}) {
        for (const float speed : {0.0f, 25.0f}) {
            Ropes ropes;
            world::RopeSettings s;
            s.end = {4.0f, 0.0f, 0.0f};
            s.slack = slack;
            ropes.set(1, s, {});
            run(ropes, blowing(speed), 6.0f);
            const Ropes::Line& line = *ropes.find(1);
            float worst = 0.0f;
            for (usize i = 0; i + 1 < line.points().size(); ++i) {
                worst = std::max(worst, length(line.points()[i + 1] - line.points()[i]) / line.spacing());
            }
            if (!(worst < 1.01f)) std::printf("    slack %.2f wind %.0f: worst piece %.4f\n", static_cast<double>(slack), static_cast<double>(speed), static_cast<double>(worst));
            GIANT_CHECK(worst < 1.01f);
        }
    }
    RopeSettingsSim odd;
    odd.gravity = NAN;
    odd.step_seconds = NAN;
    Ropes ropes(odd);
    ropes.set(1, {}, {});
    WindState bad;
    bad.velocity = {NAN, 0.0f, 0.0f};
    run(ropes, bad, 2.0f);
    ropes.push({1.0, 0.0, 0.0}, 2.0f, {0.0f, 0.0f, 3.0f});
    run(ropes, bad, 1.0f);
    GIANT_CHECK(ropes.stats().resets == 0);
    for (const Vec3& p : ropes.find(1)->points()) GIANT_CHECK(std::isfinite(p.x) && std::isfinite(p.y) && std::isfinite(p.z));
}

GIANT_TEST("rope: ground that rises under a sleeping rope wakes it and lifts it without throwing it") {
    Ropes ropes;
    world::RopeSettings s;
    s.end = {6.0f, 0.0f, 0.0f};
    s.slack = 1.5f;
    world::Transform high;
    high.position = {0.0, 1.0, 0.0};
    ropes.set(1, s, high);
    double level = 0.0;
    const Ropes::Ground ground = [&level](double, double) { return std::optional<double>(level); };
    run(ropes, {}, 14.0f, &ground);
    GIANT_CHECK(ropes.find(1)->asleep());
    level = 0.5;
    float highest = -10.0f;
    for (int frame = 0; frame < 180; ++frame) {
        ropes.step(1.0 / 60.0, {}, {0.0, 0.0, 0.0}, &ground);
        for (const Vec3& p : ropes.find(1)->points()) highest = std::max(highest, p.y);
    }
    const Ropes::Line& line = *ropes.find(1);
    GIANT_CHECK(lowest(line) > -0.5f - 0.01f); // on the raised ground (its own space: -0.5)
    GIANT_CHECK(highest < 0.3f);               // and never flung up past its ends
    GIANT_CHECK(ropes.stats().resets == 0);
}

GIANT_TEST("rope: a free rope whose end is set upwards hangs down without its sides spinning") {
    Ropes ropes;
    world::RopeSettings s;
    s.end = {0.0f, 2.0f, 0.0f};
    s.hold_end = false;
    ropes.set(1, s, {});
    std::vector<Mat4> skin;
    Vec3 before{};
    float least = 1.0f;
    for (int frame = 0; frame < 300; ++frame) {
        ropes.step(1.0 / 60.0, blowing(3.0f), {0.0, 0.0, 0.0});
        const Ropes::Line& line = *ropes.find(1);
        line.skin(skin);
        const Vec3 side = apply(skin[3], line.rest()[3] + Vec3{0.0f, 1.0f, 0.0f}) - line.points()[3];
        if (frame > 0) least = std::min(least, dot(side, before));
        before = side;
    }
    GIANT_CHECK(ropes.find(1)->points().back().y < -1.5f);
    GIANT_CHECK(least > 0.95f); // from one frame to the next a side of it barely turns
}

GIANT_TEST("rope: one end loose and longer than its drop, it comes to lie on the ground and says so") {
    Ropes ropes;
    world::RopeSettings s;
    s.end = {6.0f, 0.0f, 0.0f};
    s.hold_end = false;
    s.slack = 1.25f; // 7.5 m of rope
    s.thickness = 0.04f;
    world::Transform high;
    high.position = {0.0, 4.0, 0.0}; // from four metres up: the rest lies on the ground
    ropes.set(1, s, high);
    const Ropes::Ground flat = [](double, double) { return std::optional<double>(0.0); };
    run(ropes, {}, 24.0f, &flat);
    const Ropes::Line& line = *ropes.find(1);
    // Asleep by now, and still counted as lying there (the count is not only of the lines that moved).
    GIANT_CHECK(line.asleep() && ropes.stats().asleep == 1 && ropes.stats().simulated == 0);
    GIANT_CHECK(line.grounded() >= 8 && ropes.stats().grounded == line.grounded());
}

namespace {

// The world place of a line's point (the line unturned).
Vec3 at(const Ropes::Line& line, u32 i, const world::Transform& place) {
    const Vec3 p = rotate(place.rotation, line.points()[i]);
    return {p.x + static_cast<float>(place.position.x), p.y + static_cast<float>(place.position.y), p.z + static_cast<float>(place.position.z)};
}

// How deep a world point is in a solid (0: outside or on it).
float inside(const RopeSolid& solid, const Vec3& p) {
    const Vec3 d = {p.x - static_cast<float>(solid.center.x), p.y - static_cast<float>(solid.center.y), p.z - static_cast<float>(solid.center.z)};
    if (solid.round) return std::max(solid.half.x - length(d), 0.0f);
    const Vec3 q = rotate(conjugate(solid.rotation), d);
    return std::max(std::min({solid.half.x - std::fabs(q.x), solid.half.y - std::fabs(q.y), solid.half.z - std::fabs(q.z)}), 0.0f);
}

float deepest(const Ropes& ropes, world::EntityId id, const RopeSolid& solid) {
    float deep = 0.0f;
    const Ropes::Line& line = *ropes.find(id);
    for (u32 i = 0; i < line.points().size(); ++i) deep = std::max(deep, inside(solid, at(line, i, *ropes.place(id))));
    return deep;
}

// How far under the top face of a slab (a box; within its edges) the line's points and the middles of its pieces
// are at most, of those over the middle of what the slab covers (`within`: |x| and |z| less than that): a line
// gone through a roof into the room under it is in no solid, and under its top by the roof's thickness and more.
float under_top(const Ropes::Line& line, const world::Transform& place, const RopeSolid& slab, const Vec3& within) {
    float under = 0.0f;
    const auto judge = [&](const Vec3& p) {
        if (std::fabs(p.x) >= within.x || std::fabs(p.z) >= within.z) return;
        const Vec3 q = rotate(conjugate(slab.rotation), Vec3{p.x - static_cast<float>(slab.center.x), p.y - static_cast<float>(slab.center.y), p.z - static_cast<float>(slab.center.z)});
        if (std::fabs(q.x) < slab.half.x && std::fabs(q.z) < slab.half.z) under = std::max(under, slab.half.y - q.y);
    };
    for (u32 i = 0; i < line.points().size(); ++i) {
        judge(at(line, i, place));
        if (i + 1 < line.points().size()) judge((at(line, i, place) + at(line, i + 1, place)) * 0.5f);
    }
    return under;
}

float longest_piece(const Ropes::Line& line) {
    float longest = 0.0f;
    for (usize i = 0; i + 1 < line.points().size(); ++i) longest = std::max(longest, length(line.points()[i + 1] - line.points()[i]));
    return longest / line.spacing();
}

} // namespace

GIANT_TEST("rope solids: a rope that dips into a table or a ball is lifted onto it and lies there; a loose end too") {
    // Held at both ends, its sag (2 m deep) dips half a metre into a table under its middle.
    Ropes ropes;
    world::RopeSettings s;
    s.end = {4.0f, 0.0f, 0.0f};
    s.slack = 1.5f; // 6 m of rope
    s.thickness = 0.04f;
    world::Transform high;
    high.position = {0.0, 4.0, 0.0};
    ropes.set(1, s, high);
    RopeSolid table;
    table.center = {2.0, 1.25, 0.0};
    table.half = {0.7f, 1.25f, 1.0f}; // its top 1.5 m under the rope's ends
    GIANT_CHECK(ropes.set_solid(10, table));
    const Ropes::Ground flat = [](double, double) { return std::optional<double>(0.0); };
    float deep = 0.0f;
    int slept = -1;
    for (int f = 0; f < 60 * 30; ++f) {
        ropes.step(1.0 / 60.0, {}, {}, &flat);
        if (f > 30) deep = std::max(deep, deepest(ropes, 1, table)); // (made dipping into it: out in a step or two)
        if (slept < 0 && ropes.find(1)->asleep()) slept = f;
    }
    const Ropes::Line& line = *ropes.find(1);
    std::printf("    on a table: %u points against it, deepest %.4f m, asleep after %d steps, %.3f m long\n", line.touching(),
                static_cast<double>(deep), slept, static_cast<double>(measured(line)));
    GIANT_CHECK(deep < 0.001f && line.touching() >= 4 && line.solids() == 1);
    GIANT_CHECK(line.asleep() && ropes.stats().touching == line.touching() && ropes.stats().solids == 1);
    GIANT_CHECK(std::fabs(measured(line) - 6.0f) < 0.15f);
    // The points over the table lie on its top (their middles half a thickness above), none under it.
    u32 on_top = 0;
    for (const Vec3& p : line.points()) {
        if (p.x > 1.4f && p.x < 2.6f) {
            GIANT_CHECK(p.y > -1.5f + 0.02f - 0.002f);
            on_top += p.y < -1.5f + 0.02f + 0.002f ? 1u : 0u;
        }
    }
    GIANT_CHECK(on_top >= 4);
    // A solid far away changing does not wake it; the table moved half a metre does, and it settles on it again.
    RopeSolid far = table;
    far.center = {500.0, 0.0, 0.0};
    GIANT_CHECK(ropes.set_solid(12, far) && ropes.find(1)->asleep());
    table.center.y += 0.5;
    GIANT_CHECK(ropes.set_solid(10, table) && !ropes.find(1)->asleep());
    deep = 0.0f;
    for (int f = 0; f < 60 * 20; ++f) {
        ropes.step(1.0 / 60.0, {}, {}, &flat);
        if (f > 30) deep = std::max(deep, deepest(ropes, 1, table));
    }
    GIANT_CHECK(deep < 0.001f && ropes.find(1)->touching() >= 4 && ropes.find(1)->asleep());
    // The table taken away: it wakes and hangs free, nothing against it.
    ropes.remove_solid(10);
    GIANT_CHECK(!ropes.find(1)->asleep());
    run(ropes, {}, 12.0f, &flat);
    GIANT_CHECK(ropes.find(1)->touching() == 0 && ropes.find(1)->solids() == 0 && lowest(*ropes.find(1)) < -1.8f);

    // The same rope over a ball: it lies over the ball's top.
    Ropes over;
    over.set(1, s, high);
    RopeSolid ball;
    ball.round = true;
    ball.half = {1.0f, 1.0f, 1.0f};
    ball.center = {2.0, 1.4, 0.0}; // its top 0.4 m into the sag
    GIANT_CHECK(over.set_solid(11, ball));
    deep = 0.0f;
    for (int f = 0; f < 60 * 12; ++f) {
        over.step(1.0 / 60.0, {}, {});
        if (f > 30) deep = std::max(deep, deepest(over, 1, ball));
    }
    GIANT_CHECK(deep < 0.001f && over.find(1)->touching() >= 2 && over.find(1)->solids() == 1);
    GIANT_CHECK(lowest(*over.find(1)) < -1.5f); // (beside the ball it hangs lower than the ball's top)

    // A loose end made dangling into a box from above ends up lying on the box.
    Ropes loose;
    world::RopeSettings d;
    d.end = {2.0f, 0.0f, 0.0f};
    d.hold_end = false;
    d.thickness = 0.04f;
    loose.set(1, d, high); // hangs 2 m down from 4 m
    RopeSolid box;
    box.center = {0.0, 1.25, 0.0};
    box.half = {1.0f, 1.25f, 1.0f}; // its top at 2.5 m: the last half metre is inside
    GIANT_CHECK(loose.set_solid(13, box));
    deep = 0.0f;
    for (int f = 0; f < 60 * 15; ++f) {
        loose.step(1.0 / 60.0, {}, {}, &flat);
        if (f > 30) deep = std::max(deep, deepest(loose, 1, box));
    }
    std::printf("    a loose end in a box: deepest %.4f, %u against it, asleep %d\n", static_cast<double>(deep), loose.find(1)->touching(), loose.find(1)->asleep() ? 1 : 0);
    GIANT_CHECK(deep < 0.001f && loose.find(1)->touching() >= 2 && loose.find(1)->asleep());
}

GIANT_TEST("rope solids: a rope made running through a box stays threaded through it, and comes to rest") {
    Ropes ropes;
    world::RopeSettings s;
    s.end = {4.0f, 0.0f, 0.0f};
    s.hold_end = false;
    s.slack = 1.5f;
    world::Transform high;
    high.position = {0.0, 2.9, 0.0}; // (made close over it: from half a metre up it would land on it)
    ropes.set(1, s, high); // hangs 6 m down, straight through the table under it
    RopeSolid table;
    table.center = {0.0, 2.0, 0.0};
    table.half = {1.0f, 0.5f, 1.0f};
    RopeSolid beside = table;
    beside.center = {0.5, 0.5, 0.0}; // and a crate on the ground its tail lies against
    beside.half = {0.3f, 0.5f, 1.0f};
    GIANT_CHECK(ropes.set_solid(10, table) && ropes.set_solid(11, beside));
    const Ropes::Ground flat = [](double, double) { return std::optional<double>(0.0); };
    run(ropes, {}, 45.0f, &flat); // (its tail, made under the ground, takes nineteen seconds or a few more to lie still)
    const Ropes::Line& line = *ropes.find(1);
    // In by its top and out by its bottom: that one keeps it out no more (the other does), and it sleeps.
    GIANT_CHECK(line.solids() == 1 && line.asleep() && deepest(ropes, 1, table) > 0.4f && deepest(ropes, 1, beside) < 0.001f);
    // Another solid changing near it does not make the table solid to it again.
    beside.center.x = 0.6;
    GIANT_CHECK(ropes.set_solid(11, beside) && !ropes.find(1)->asleep());
    run(ropes, {}, 10.0f, &flat);
    GIANT_CHECK(ropes.find(1)->solids() == 1 && ropes.find(1)->asleep());
    // Moved clear of the table, it runs through nothing: both keep it out again.
    high.position = {0.0, 4.0, 5.0};
    ropes.set(1, s, high);
    run(ropes, {}, 1.0f, &flat);
    GIANT_CHECK(ropes.find(1)->solids() == 2);
}

GIANT_TEST("rope solids: a line strung over a pitched roof, its slack starting inside it, comes to lie on it") {
    Ropes ropes;
    // A shed, and two slabs leaning together over it.
    RopeSolid shed;
    shed.center = {0.0, 1.25, 0.0};
    shed.half = {2.0f, 1.25f, 1.5f};
    RopeSolid near_slab, far_slab;
    near_slab.center = {0.0, 3.0, 0.8};
    near_slab.half = {2.2f, 0.1f, 1.0f};
    near_slab.rotation = quat_from_axis_angle({1.0f, 0.0f, 0.0f}, 0.5236f);
    far_slab = near_slab;
    far_slab.center.z = -0.8;
    far_slab.rotation = quat_from_axis_angle({1.0f, 0.0f, 0.0f}, -0.5236f);
    GIANT_CHECK(ropes.set_solid(10, shed) && ropes.set_solid(11, near_slab) && ropes.set_solid(12, far_slab));
    // Held either side of the ridge, above the eaves: the straight way between its ends is clear of the roof,
    // its slack hangs far into it.
    world::RopeSettings s;
    s.end = {0.0f, 0.0f, -5.2f};
    s.slack = 1.5f;
    s.thickness = 0.05f;
    world::Transform held;
    held.position = {-1.0, 4.2, 2.6};
    ropes.set(1, s, held);
    const Ropes::Ground flat = [](double, double) { return std::optional<double>(0.0); };
    run(ropes, {}, 0.05f, &flat);
    // Threaded through nothing, and in nothing from the first step.
    GIANT_CHECK(ropes.find(1)->solids() == 3);
    GIANT_CHECK(deepest(ropes, 1, shed) < 0.001f && deepest(ropes, 1, near_slab) < 0.001f && deepest(ropes, 1, far_slab) < 0.001f);
    run(ropes, {}, 20.0f, &flat);
    const Ropes::Line& line = *ropes.find(1);
    GIANT_CHECK(line.solids() == 3 && line.touching() >= 10);
    GIANT_CHECK(deepest(ropes, 1, shed) < 0.001f && deepest(ropes, 1, near_slab) < 0.001f && deepest(ropes, 1, far_slab) < 0.001f);
    float top = 0.0f;
    for (u32 i = 0; i < line.points().size(); ++i) top = std::max(top, at(line, i, held).y);
    std::printf("    over the roof: %u points against it, highest %.2f m, asleep %d\n", line.touching(), static_cast<double>(top), int(line.asleep()));
    GIANT_CHECK(top < 4.21f); // nowhere above where it is held: it has come down
    // And onto the roof's slabs, not through them onto the shed's flat top (2.5 m) under them.
    u32 over_roof = 0;
    for (u32 i = 0; i < line.points().size(); ++i) {
        const Vec3 p = at(line, i, held);
        if (std::fabs(p.z) > 1.2f) continue;
        ++over_roof;
        GIANT_CHECK(p.y > 2.9f);
    }
    GIANT_CHECK(over_roof >= 10);
    // The same roof under a thin ceiling (thinner than a piece of rope is long): no slack is laid up through it.
    RopeSolid ceiling;
    ceiling.center = {40.0, 5.0, 0.0};
    ceiling.half = {2.0f, 0.02f, 2.4f};
    RopeSolid shed2 = shed, near2 = near_slab, far2 = far_slab;
    shed2.center.x = near2.center.x = far2.center.x = 40.0;
    GIANT_CHECK(ropes.set_solid(14, ceiling) && ropes.set_solid(15, shed2) && ropes.set_solid(16, near2) && ropes.set_solid(17, far2));
    world::Transform beamed = held;
    beamed.position.x = 39.0;
    ropes.set(3, s, beamed);
    run(ropes, {}, 0.05f, &flat);
    float highest = 0.0f;
    for (u32 i = 0; i < ropes.find(3)->points().size(); ++i) highest = std::max(highest, at(*ropes.find(3), i, beamed).y);
    GIANT_CHECK(highest < 4.9f);
    // The same line with a wall standing in the straight way between its ends runs through that wall still.
    RopeSolid wall;
    wall.center = {20.0, 4.0, 0.0};
    wall.half = {2.0f, 3.0f, 0.2f};
    GIANT_CHECK(ropes.set_solid(13, wall));
    world::Transform through = held;
    through.position.x = 20.0;
    ropes.set(2, s, through);
    run(ropes, {}, 10.0f, &flat);
    GIANT_CHECK(ropes.find(2)->solids() == 0 && deepest(ropes, 2, wall) > 0.1f);
}

// Lines strung every which way over pitched roofs. `in_turns`: with a budget for a quarter of them, so that
// they take turns to move.
static void roofs_stress(u32 roofs, bool in_turns) {
    RopeSettingsSim sim;
    sim.max_simulated = in_turns ? std::max(roofs / 4, 2u) : roofs;
    sim.max_points = sim.max_simulated * k_max_rope_points;
    sim.distance = 1.0e6;
    // (In turns: an eighth of them move every frame, the rest have a seventh of the steps.)
    const float patience = in_turns ? 7.0f : 1.0f;
    Ropes ropes(sim);
    u32 seed = 12345u;
    if (const std::string asked = environment_path("GIANT_ROPE_SEED").string(); !asked.empty()) seed = static_cast<u32>(std::atoll(asked.c_str()));
    const auto rnd = [&](float lo, float hi) {
        seed = seed * 1664525u + 1013904223u;
        return lo + (hi - lo) * (static_cast<float>(seed >> 8) / 16777216.0f);
    };
    struct Roof {
        RopeSolid shed, near_slab, far_slab, gables[2];
        world::Transform held;
        world::RopeSettings rope;
        bool clear = false; // the straight way between its ends misses the roof
        float top_end = 0.0f; // how high its far end is held
    };
    std::vector<Roof> all(roofs);
    // Does the world segment a-b pass within `pad` of the box?
    const auto crosses = [](const RopeSolid& box, const Vec3& a, const Vec3& b, float pad) {
        const Vec3 c{static_cast<float>(box.center.x), static_cast<float>(box.center.y), static_cast<float>(box.center.z)};
        const Vec3 from = rotate(conjugate(box.rotation), a - c), way = rotate(conjugate(box.rotation), b - c) - from;
        const float begin[3] = {from.x, from.y, from.z}, by[3] = {way.x, way.y, way.z};
        const float e[3] = {box.half.x + pad, box.half.y + pad, box.half.z + pad};
        float enter = 0.0f, leave = 1.0f;
        for (u32 axis = 0; axis < 3; ++axis) {
            if (std::fabs(by[axis]) < 1.0e-9f) {
                if (std::fabs(begin[axis]) >= e[axis]) return false;
                continue;
            }
            float t0 = (-e[axis] - begin[axis]) / by[axis], t1 = (e[axis] - begin[axis]) / by[axis];
            if (t0 > t1) std::swap(t0, t1);
            enter = std::max(enter, t0);
            leave = std::min(leave, t1);
        }
        return enter < leave;
    };
    u32 clear_ways = 0;
    for (u32 k = 0; k < roofs; ++k) {
        Roof& r = all[k];
        const double ox = 24.0 * static_cast<double>(k % 32), oz = 16.0 * static_cast<double>(k / 32);
        const float pitch = rnd(0.2f, 0.9f), slab_long = rnd(0.8f, 1.6f), wide = rnd(1.0f, 2.5f);
        r.shed.center = {ox, 1.25, oz};
        // (Its walls stand where the slabs come down to its top, and its open gable ends are well clear of the
        // line: the only way under the slabs is through them.)
        const float eaves = 1.95f * slab_long * std::cos(pitch) - 0.05f;
        r.shed.half = {wide + 6.0f, 1.25f, eaves};
        r.near_slab.center = {ox, 2.5 + static_cast<double>(slab_long * std::sin(pitch)), oz + static_cast<double>(slab_long * std::cos(pitch)) * 0.95};
        r.near_slab.half = {wide + 6.2f, rnd(0.03f, 0.15f), slab_long};
        r.near_slab.rotation = quat_from_axis_angle({1.0f, 0.0f, 0.0f}, pitch);
        r.far_slab = r.near_slab;
        r.far_slab.center.z = oz - (r.near_slab.center.z - oz);
        r.far_slab.rotation = quat_from_axis_angle({1.0f, 0.0f, 0.0f}, -pitch);
        const world::EntityId base = 1000 + 8 * k;
        GIANT_CHECK(ropes.set_solid(base, r.shed) && ropes.set_solid(base + 1, r.near_slab) && ropes.set_solid(base + 2, r.far_slab));
        // (And a wall in each gable end, up past the ridge: a loose rope whipping about gets in by no open end.)
        RopeSolid gable;
        gable.half = {0.1f, 1.5f, eaves};
        for (u32 side = 0; side < 2; ++side) {
            gable.center = {ox + static_cast<double>(wide + 5.9f) * (side == 0 ? 1.0 : -1.0), 4.0, oz};
            r.gables[side] = gable;
            GIANT_CHECK(ropes.set_solid(base + 3 + side, gable));
        }
        // A line from one side to the other: its ends at heights of their own, off to a side, crossing askew, slack from taut to loops.
        const Vec3 from{rnd(-wide, wide), rnd(1.5f, 7.0f), eaves + rnd(0.5f, 2.5f)};
        const Vec3 to{rnd(-wide, wide), rnd(1.5f, 7.0f), -eaves - rnd(0.5f, 2.5f)};
        r.held.position = {ox + static_cast<double>(from.x), static_cast<double>(from.y), oz + static_cast<double>(from.z)};
        r.held.rotation = quat_from_axis_angle({0.0f, 1.0f, 0.0f}, rnd(-3.14f, 3.14f)); // the entity turned any way: its `end` is in its own space
        r.rope.end = rotate(conjugate(r.held.rotation), to - from);
        r.rope.slack = rnd(1.02f, 2.6f);
        r.rope.thickness = rnd(0.01f, 0.2f);
        r.rope.hold_end = k % 5 != 4; // one in five with its far end free
        r.top_end = to.y;
        const Vec3 a{static_cast<float>(r.held.position.x), from.y, static_cast<float>(r.held.position.z)};
        const Vec3 b = a + (to - from);
        const float pad = 0.5f * r.rope.thickness + 0.02f;
        r.clear = r.rope.hold_end && !crosses(r.shed, a, b, pad) && !crosses(r.near_slab, a, b, pad) && !crosses(r.far_slab, a, b, pad);
        clear_ways += r.clear ? 1u : 0u;
        ropes.set(k + 1, r.rope, r.held);
    }
    const Ropes::Ground flat = [](double, double) { return std::optional<double>(0.0); };
    // (The first frames shorter than a step, as on a fast screen: the lines are laid among the solids on the first.)
    for (int f = 0; f < 8; ++f) ropes.step(1.0 / 144.0, {}, {}, &flat);
    u32 threaded_clear = 0, in_roof = 0, awake = 0, on_roof = 0, in_attic = 0, aloft = 0, looked = 0;
    float worst = 0.0f;
    const auto look = [&](bool last) {
        threaded_clear = in_roof = awake = on_roof = in_attic = aloft = looked = 0;
        worst = 0.0f;
        for (u32 k = 0; k < roofs; ++k) {
            const Roof& r = all[k];
            const Ropes::Line& line = *ropes.find(k + 1);
            // (A line with the roof in its straight way may run through it: that is the rule.)
            if (!r.clear && line.threaded() > 0) continue;
            if (line.threaded() > 0) {
                ++threaded_clear;
                std::printf("    roof %u%s: runs through %u solids (slack %.2f, thickness %.3f, pitch of ends %.2f %.2f)\n", k, last ? "" : " at first", line.threaded(), static_cast<double>(r.rope.slack), static_cast<double>(r.rope.thickness), r.held.position.y, static_cast<double>(r.rope.end.y));
            }
            const float deep = std::max({deepest(ropes, k + 1, r.shed), deepest(ropes, k + 1, r.near_slab), deepest(ropes, k + 1, r.far_slab), deepest(ropes, k + 1, r.gables[0]), deepest(ropes, k + 1, r.gables[1])});
            worst = std::max(worst, deep);
            if (deep > 0.002f) {
                ++in_roof;
                std::printf("    roof %u%s: %.4f m inside (slack %.2f, thickness %.3f)\n", k, last ? "" : " at first", static_cast<double>(deep), static_cast<double>(r.rope.slack), static_cast<double>(r.rope.thickness));
            }
            // Nor in the room under the slabs (over the shed's top, under both slabs' undersides).
            for (u32 i = 0; i < line.points().size(); ++i) {
                const Vec3 p = at(line, i, r.held);
                const Vec3 c{static_cast<float>(r.shed.center.x), 0.0f, static_cast<float>(r.shed.center.z)};
                if (std::fabs(p.x - c.x) >= r.shed.half.x || std::fabs(p.z - c.z) >= r.shed.half.z || p.y <= 2.5f) continue;
                const RopeSolid& slab = p.z >= c.z ? r.near_slab : r.far_slab;
                const Vec3 sc{static_cast<float>(slab.center.x), static_cast<float>(slab.center.y), static_cast<float>(slab.center.z)};
                const Vec3 q = rotate(conjugate(slab.rotation), p - sc);
                if (q.y < -slab.half.y && std::fabs(q.z) < slab.half.z) {
                    ++in_attic;
                    if (last) std::printf("    roof %u: point %u under the roof's slab\n", k, i);
                    break;
                }
            }
            // Nor held up in the air: none of it above its own ends and the roof's top.
            const float top = std::max({static_cast<float>(r.held.position.y), r.rope.hold_end ? r.top_end : 0.0f, 5.5f}) + r.rope.thickness + 0.3f;
            for (u32 i = 0; last && i < line.points().size(); ++i) {
                if (at(line, i, r.held).y <= top) continue;
                ++aloft;
                std::printf("    roof %u: point %u is %.2f m up, above its ends and the roof\n", k, i, static_cast<double>(at(line, i, r.held).y));
                break;
            }
            ++looked;
            awake += line.asleep() ? 0u : 1u;
            on_roof += line.touching() > 0 ? 1u : 0u;
        }
    };
    look(false);
    // (Within the budget, and every line told of: moving, waiting for its turn or asleep.)
    GIANT_CHECK(ropes.stats().simulated <= sim.max_simulated && ropes.stats().simulated + ropes.stats().waiting + ropes.stats().asleep == roofs);
    if (in_turns) GIANT_CHECK(ropes.stats().waiting + ropes.stats().asleep >= roofs - sim.max_simulated);
    // A minute of calm air and most rest; one still on its way down a roof is given its time.
    float took = 62.0f;
    run(ropes, {}, took, &flat);
    for (; took < 300.0f * patience && ropes.stats().asleep < roofs; took += 5.0f) run(ropes, {}, 5.0f, &flat);
    look(true);
    std::printf("    %u roofs, %u lines looked at (the rest run through their roof, as their straight way does), %u up in the air\n", roofs, looked, aloft);
    std::printf("    %u roofs, %u lines with a clear straight way: %u run through a roof, %u inside one (deepest %.4f m), %u under a roof's slabs, %u lie on one, %u still awake, %llu resets\n",
                roofs, clear_ways, threaded_clear, in_roof, static_cast<double>(worst), in_attic, on_roof, awake, static_cast<unsigned long long>(ropes.stats().resets));
    GIANT_CHECK(roofs < 100 || (clear_ways * 3 >= roofs && looked * 2 >= roofs)); // the test tests something
    GIANT_CHECK(threaded_clear == 0 && in_roof == 0 && in_attic == 0 && aloft == 0 && ropes.stats().resets == 0);
    GIANT_CHECK(awake == 0 && took < 300.0f * patience);
    // And where each rests it lies: stirred awake, none has further to fall (one that tired while its slack still
    // worked between two holds settles a hand's width more, no line is left in the air or part way down a roof).
    const auto height = [&](u32 k) {
        const Ropes::Line& line = *ropes.find(k + 1);
        float sum = 0.0f;
        for (u32 i = 0; i < line.points().size(); ++i) sum += at(line, i, all[k].held).y;
        return sum / static_cast<float>(line.points().size());
    };
    std::vector<float> lay(roofs);
    for (u32 k = 0; k < roofs; ++k) lay[k] = height(k);
    for (u32 k = 0; k < roofs; ++k) ropes.push(all[k].shed.center, 30.0f, {0.0f, 1.0e-4f, 0.0f});
    u32 woken = 0;
    for (u32 k = 0; k < roofs; ++k) woken += ropes.find(k + 1)->asleep() ? 0u : 1u;
    GIANT_CHECK(woken == roofs);
    run(ropes, {}, 5.0f * patience, &flat);
    u32 sank = 0, settled = 0;
    float furthest = 0.0f;
    for (u32 k = 0; k < roofs; ++k) {
        const float fell = lay[k] - height(k);
        furthest = std::max(furthest, fell);
        settled += fell > 0.05f ? 1u : 0u;
        if (fell > 0.25f) {
            ++sank;
            std::printf("    roof %u: stirred, it sank %.3f m more\n", k, static_cast<double>(fell));
        }
    }
    std::printf("    all at rest after %.0f s; stirred awake, %u settle more than 5 cm in five seconds (the most %.3f m)\n", static_cast<double>(took), settled, static_cast<double>(furthest));
    GIANT_CHECK(sank == 0 && settled * 100 <= std::max(roofs, 100u));
    // And stirred, each is still where it may be.
    look(true);
    GIANT_CHECK(threaded_clear == 0 && in_roof == 0 && in_attic == 0 && aloft == 0 && ropes.stats().resets == 0);
}

GIANT_TEST("rope stress: lines strung every which way over pitched roofs end in none of them") {
    // GIANT_ROPE_ROOFS: how many roofs (a release build takes 1,600, all the solids kept allow, in three minutes),
    // GIANT_ROPE_SEED: another set.
#ifdef NDEBUG
    u32 roofs = 400;
#else
    u32 roofs = 8; // (a checked build steps a hundred times slower)
#endif
    // (Read as the engine reads them: not by the getenv one compiler warns of.)
    if (const std::string asked = environment_path("GIANT_ROPE_ROOFS").string(); !asked.empty()) {
        roofs = static_cast<u32>(std::clamp(std::atoi(asked.c_str()), 1, static_cast<int>(k_max_rope_solids / 5)));
    }
    roofs_stress(roofs, false);
}

GIANT_TEST("rope stress: four times the lines the budget holds, over roofs, take turns and end in none of them") {
    // (Found on a PC: 90 lines over nine sheds with the budget of 2,048 points. The 56 it did not hold stood as
    // they were made, through the roofs, for as long as the camera stayed.)
#ifdef NDEBUG
    u32 roofs = 120;
#else
    u32 roofs = 8;
#endif
    if (const std::string asked = environment_path("GIANT_ROPE_ROOFS").string(); !asked.empty()) {
        roofs = static_cast<u32>(std::clamp(std::atoi(asked.c_str()), 1, static_cast<int>(k_max_rope_solids / 5)));
    }
    roofs_stress(roofs, true);
}

GIANT_TEST("rope solids: a house set down over a resting rope lifts it onto its roof") {
    Ropes ropes;
    world::RopeSettings s;
    s.end = {6.0f, 0.0f, 0.0f};
    s.slack = 1.1f;
    world::Transform held;
    held.position = {0.0, 3.0, 0.0};
    ropes.set(1, s, held);
    run(ropes, {}, 20.0f);
    GIANT_CHECK(ropes.find(1)->asleep());
    const float low = at(*ropes.find(1), static_cast<u32>(ropes.find(1)->points().size() / 2), held).y;
    // A wall whose top is over the rope's middle (under its ends), and a thin slab sunk into that top.
    RopeSolid wall, slab;
    wall.center = {3.0, static_cast<double>(low) - 0.9, 0.0};
    wall.half = {0.8f, 1.0f, 2.0f};
    slab.center = {3.0, static_cast<double>(low) + 0.11, 0.0};
    slab.half = {1.0f, 0.02f, 2.2f};
    GIANT_CHECK(ropes.set_solid(10, wall) && ropes.set_solid(11, slab) && !ropes.find(1)->asleep());
    run(ropes, {}, 30.0f);
    const Ropes::Line& line = *ropes.find(1);
    const float mid = at(line, static_cast<u32>(line.points().size() / 2), held).y;
    std::printf("    its middle hung at %.3f m; the slab's top is at %.3f m; it lies at %.3f m\n", static_cast<double>(low), static_cast<double>(low) + 0.13, static_cast<double>(mid));
    GIANT_CHECK(line.threaded() == 0 && deepest(ropes, 1, wall) < 0.002f && deepest(ropes, 1, slab) < 0.002f);
    GIANT_CHECK(mid > low + 0.13f && line.touching() > 0 && ropes.stats().resets == 0);
}

GIANT_TEST("rope bodies: a limb pushes a hanging rope aside and carries it, a thin arm is not jumped, a sleeper wakes") {
    RopeSettingsSim sim;
    sim.distance = 1.0e6; // (the camera is at the origin in these tests)
    Ropes ropes(sim);
    world::RopeSettings s;
    s.end = {0.0f, -3.0f, 0.0f};
    s.hold_end = false;
    s.slack = 1.0f;
    s.thickness = 0.04f;
    world::Transform high;
    high.position = {100.0, 5.0, 50.0}; // far from the origin: bodies are given in the world
    ropes.set(1, s, high);
    run(ropes, {}, 20.0f, nullptr);
    GIANT_CHECK(ropes.find(1)->asleep()); // hanging straight down, at rest
    // An arm (5 cm thick, level, across the rope's way) comes at it from the side at walking pace and stops under where it hangs from.
    RopeCapsule arm;
    arm.radius = 0.05f;
    RopeBody body;
    body.radius = 1.0f;
    body.count = 1;
    body.id = 7; // (the same body each time: its way from one step to the next is known)
    const auto place_arm = [&](double x) {
        arm.a = {100.0 + x, 3.5, 49.5};
        arm.b = {100.0 + x, 3.5, 50.5};
        body.center = {100.0 + x, 3.5, 50.0};
        ropes.set_bodies({&body, 1}, {&arm, 1});
    };
    // Near, not touching: it sleeps on.
    place_arm(-0.5);
    run(ropes, {}, 0.1f, nullptr);
    GIANT_CHECK(ropes.find(1)->asleep() && ropes.stats().bodies == 1 && ropes.stats().pressed == 0);
    float deepest_in = 0.0f;
    u32 most_pressed = 0;
    float aside = 0.0f;
    for (int frame = 0; frame < 90; ++frame) {
        const double x = std::min(-0.5 + 1.5 * (frame / 60.0), 0.6); // 0.4 m/s, to 0.6 m past where it hung
        place_arm(x);
        run(ropes, {}, 1.0f / 60.0f, nullptr);
        const Ropes::Line& line = *ropes.find(1);
        most_pressed = std::max(most_pressed, line.pressed());
        for (u32 i = 0; i < line.points().size(); ++i) {
            const Vec3 p = at(line, i, high);
            // How far inside the arm's skin (its middle line runs along z).
            const float dz = std::clamp(p.z, 49.5f, 50.5f);
            const float from = length(Vec3{p.x - static_cast<float>(100.0 + x), p.y - 3.5f, p.z - dz});
            deepest_in = std::max(deepest_in, 0.05f + 0.02f - from);
            aside = std::max(aside, p.x - 100.0f);
        }
    }
    const Ropes::Line& line = *ropes.find(1);
    std::printf("    an arm through a hanging rope: %u points against it at most, deepest %.4f m in, carried %.2f m aside\n", most_pressed, static_cast<double>(deepest_in), static_cast<double>(aside));
    GIANT_CHECK(!line.asleep() && most_pressed >= 1 && deepest_in < 0.002f);
    // Carried aside as far as the arm went, and awake while it lies against it (the body may leave at any time).
    // (A loose rope does not stay hung across a limb held out: its pieces follow from its held end down, so
    // the tail's weight does not lean the rope above the limb, and it slips over and off.)
    GIANT_CHECK(aside > 0.5f);
    // The arm gone: it swings back and comes to rest hanging straight.
    ropes.set_bodies({}, {});
    run(ropes, {}, 30.0f, nullptr);
    GIANT_CHECK(line.asleep() && line.pressed() == 0 && std::fabs(at(line, static_cast<u32>(line.points().size()) - 1, high).x - 100.0f) < 0.05f);
    // A thin arm thrown through it in one step (1.4 m in a sixtieth, twenty times its own width, to land 0.4 m past
    // where the rope hangs) does not jump it: the rope is carried before the arm, on the side it began.
    const auto before_arm = [&](double x) {
        // (The rope where it first comes down to the arm's height from its nail: how far before the arm's skin,
        // the way the arm went. Below there it hooks back under the arm to its tail.)
        for (u32 i = 0; i + 1 < line.points().size(); ++i) {
            const Vec3 p = at(line, i, high), q = at(line, i + 1, high);
            if ((p.y - 3.5f) * (q.y - 3.5f) > 0.0f) continue;
            const float t = std::fabs(p.y - q.y) > 1e-6f ? (p.y - 3.5f) / (p.y - q.y) : 0.0f;
            return p.x + (q.x - p.x) * t - static_cast<float>(100.0 + x) - 0.07f;
        }
        return 1.0e9f;
    };
    place_arm(-1.0);
    run(ropes, {}, 1.0f / 60.0f, nullptr);
    place_arm(0.4);
    run(ropes, {}, 1.0f / 60.0f, nullptr);
    std::printf("    thrown through in one step: the rope is %.3f m before the arm's skin\n", static_cast<double>(before_arm(0.4)));
    GIANT_CHECK(before_arm(0.4) > -0.002f && before_arm(0.4) < 0.3f && !line.asleep());
    // The same of a rope asleep: it wakes for the arm that comes by, and is carried.
    ropes.set_bodies({}, {});
    run(ropes, {}, 30.0f, nullptr);
    GIANT_CHECK(line.asleep());
    place_arm(-1.0);
    run(ropes, {}, 1.0f / 60.0f, nullptr);
    GIANT_CHECK(line.asleep());
    place_arm(0.4);
    run(ropes, {}, 1.0f / 60.0f, nullptr);
    GIANT_CHECK(!line.asleep() && before_arm(0.4) > -0.002f && before_arm(0.4) < 0.3f);
    // Frames too short for a step (four to a step) keep the arm's way until the step comes: it is not jumped then either.
    ropes.set_bodies({}, {});
    run(ropes, {}, 30.0f, nullptr);
    place_arm(-1.0);
    run(ropes, {}, 1.0f / 60.0f, nullptr);
    for (int quarter = 1; quarter <= 4; ++quarter) {
        place_arm(-1.0 + 0.35 * quarter);
        ropes.step(1.0 / 240.0, {}, {}, nullptr);
    }
    for (int more = 0; more < 4; ++more) ropes.step(1.0 / 240.0, {}, {}, nullptr); // (a step has come by now, whenever the rope woke)
    GIANT_CHECK(!line.asleep() && before_arm(0.4) > -0.002f && before_arm(0.4) < 0.3f);
    // Not given again, it stays where it was last given: the rope is kept out of it as it swings back.
    float in_kept = 0.0f;
    for (int frame = 0; frame < 120; ++frame) {
        run(ropes, {}, 1.0f / 60.0f, nullptr);
        for (u32 i = 0; i < line.points().size(); ++i) {
            const Vec3 p = at(line, i, high);
            in_kept = std::max(in_kept, 0.07f - length(Vec3{p.x - 100.4f, p.y - 3.5f, 0.0f}));
        }
    }
    GIANT_CHECK(ropes.stats().bodies == 1 && in_kept < 0.002f);
    // A leap (3 m in a step: set down elsewhere, not moved there) carries nothing: the rope it leapt over hangs on.
    ropes.set_bodies({}, {});
    run(ropes, {}, 30.0f, nullptr);
    place_arm(-1.5);
    run(ropes, {}, 1.0f / 60.0f, nullptr);
    place_arm(1.5);
    run(ropes, {}, 1.0f / 60.0f, nullptr);
    GIANT_CHECK(line.asleep() && std::fabs(at(line, static_cast<u32>(line.points().size()) - 1, high).x - 100.0f) < 0.05f);
    // Nor does a body with no name (id 0), or one whose limbs are not the ones it had: each is as if new.
    body.id = 0;
    place_arm(-1.0);
    run(ropes, {}, 1.0f / 60.0f, nullptr);
    place_arm(0.4);
    run(ropes, {}, 1.0f / 60.0f, nullptr);
    GIANT_CHECK(line.asleep());
    body.id = 7;
    place_arm(-1.0);
    run(ropes, {}, 1.0f / 60.0f, nullptr);
    {
        RopeCapsule two[2] = {arm, arm};
        two[0].a.x = two[0].b.x = two[1].a.x = two[1].b.x = 100.4;
        two[1].a.y = two[1].b.y = 3.3;
        RopeBody both = body;
        both.center = {100.4, 3.5, 50.0};
        both.count = 2;
        ropes.set_bodies({&both, 1}, {two, 2});
        run(ropes, {}, 1.0f / 60.0f, nullptr);
        GIANT_CHECK(line.asleep() && ropes.stats().bodies == 1);
    }
    // More limbs about a line than it takes (96): the rest are left out, nothing breaks, and it is still kept out of the first.
    ropes.set_bodies({}, {});
    run(ropes, {}, 1.0f, nullptr);
    {
        std::vector<RopeCapsule> many(300, arm);
        std::vector<RopeBody> crowd(300, body);
        for (u32 k = 0; k < 300; ++k) {
            const double x = k == 0 ? 100.0 : 100.3 + 0.001 * k; // the first through the rope where it hangs, the rest beside it
            many[k].a = {x, 3.5, 49.5};
            many[k].b = {x, 3.5, 50.5};
            crowd[k].center = {x, 3.5, 50.0};
            crowd[k].first = k;
            crowd[k].id = 100 + k;
        }
        ropes.set_bodies(crowd, many);
        run(ropes, {}, 2.0f, nullptr);
        float in_first = 0.0f;
        for (u32 i = 0; i < line.points().size(); ++i) {
            const Vec3 p = at(line, i, high);
            in_first = std::max(in_first, 0.07f - length(Vec3{p.x - 100.0f, p.y - 3.5f, 0.0f}));
        }
        GIANT_CHECK(ropes.stats().bodies == 300 && ropes.stats().resets == 0 && in_first < 0.002f);
        for (u32 i = 0; i < line.points().size(); ++i) GIANT_CHECK(finite(line.points()[i]));
    }
    ropes.set_bodies({}, {});
    run(ropes, {}, 30.0f, nullptr);
    place_arm(-0.5);
    // Bad bodies are left out; no number goes wrong.
    RopeBody bad = body;
    bad.first = 5;
    RopeCapsule nan_capsule = arm;
    nan_capsule.radius = std::numeric_limits<float>::quiet_NaN();
    ropes.set_bodies({&bad, 1}, {&arm, 1});
    GIANT_CHECK(ropes.body_count() == 0);
    ropes.set_bodies({&body, 1}, {&nan_capsule, 1});
    GIANT_CHECK(ropes.body_count() == 0);
    run(ropes, {}, 1.0f, nullptr);
    GIANT_CHECK(ropes.stats().resets == 0);
}

GIANT_TEST("rope bodies: a limb that presses a rope on a wall does not push it through: the wall has the last word") {
    RopeSettingsSim sim;
    sim.distance = 1.0e6;
    Ropes ropes(sim);
    world::RopeSettings s;
    s.end = {0.0f, -3.0f, 0.0f};
    s.hold_end = false;
    s.slack = 1.0f;
    s.thickness = 0.04f;
    world::Transform high;
    high.position = {100.0, 5.0, 50.0};
    ropes.set(1, s, high);
    // A wall 15 cm beside where it hangs, 20 cm thick.
    RopeSolid wall;
    wall.center = {100.27, 3.5, 50.0};
    wall.half = {0.1f, 2.0f, 2.0f};
    GIANT_CHECK(ropes.set_solid(10, wall));
    run(ropes, {}, 20.0f, nullptr);
    GIANT_CHECK(ropes.find(1)->asleep());
    RopeCapsule arm;
    arm.radius = 0.05f;
    RopeBody body;
    body.radius = 1.0f;
    body.count = 1;
    body.id = 3;
    float in_wall = 0.0f, nearest_face = 9.0f;
    u32 pressed_most = 0;
    for (const float speed : {1.5f, 7.0f}) {
        // The arm comes from the open side and goes on into the wall itself (as a hand through a wall it does not collide with).
        for (int frame = 0; frame < 120; ++frame) {
            const double x = std::min(-0.6 + static_cast<double>(speed) * frame / 60.0, 0.3);
            arm.a = {100.0 + x, 3.5, 49.5};
            arm.b = {100.0 + x, 3.5, 50.5};
            body.center = {100.0 + x, 3.5, 50.0};
            ropes.set_bodies({&body, 1}, {&arm, 1});
            run(ropes, {}, 1.0f / 60.0f, nullptr);
            in_wall = std::max(in_wall, deepest(ropes, 1, wall));
            pressed_most = std::max(pressed_most, ropes.find(1)->pressed());
            for (u32 i = 0; i < ropes.find(1)->points().size(); ++i) {
                GIANT_CHECK(finite(ropes.find(1)->points()[i]));
                // (How near its skin comes to the wall's face at x 100.17, where the arm crosses: it was pressed on it.)
                const Vec3 p = at(*ropes.find(1), i, high);
                if (std::fabs(p.y - 3.5f) < 0.3f) nearest_face = std::min(nearest_face, (100.17f - 100.0f) - (p.x - 100.0f) - 0.02f);
            }
        }
        ropes.set_bodies({}, {});
        run(ropes, {}, 20.0f, nullptr);
    }
    std::printf("    pressed on a wall by an arm at a walk and at a sprint: %.4f m into the wall at most, %.4f m from its face at the nearest, %u points against the arm at most\n", static_cast<double>(in_wall),
                static_cast<double>(nearest_face), pressed_most);
    // (And it was pressed: against the arm, and on the wall's face.)
    GIANT_CHECK(pressed_most >= 1 && nearest_face < 0.02f);
    GIANT_CHECK(in_wall < 0.002f && ropes.stats().resets == 0 && ropes.find(1)->asleep());
}

GIANT_TEST("rope bodies: a line with slack beyond a limb slides round it, and goes through only when it has none") {
    // A line with slack between two posts at 1.2 m; a post-like limb walks through it, square to it. The
    // short side comes tight first; the long side has slack yet, which must come round the limb before the
    // line gives way. Thin limbs and thick, at a walk and a sprint; a giant's limb through short lines; a limb
    // hard by a post; two limbs through one line at once.
    struct Case {
        float slack, speed, radius, span, x, second; // (second: where a second limb walks, none below 0)
    };
    std::vector<Case> cases;
    for (const float slack : {1.15f, 1.4f}) {
        for (const float speed : {1.0f, 2.0f, 4.0f, 7.0f}) {
            for (const float radius : {0.05f, 0.16f}) cases.push_back({slack, speed, radius, 4.0f, 1.0f, -1.0f});
        }
    }
    cases.push_back({1.4f, 2.0f, 0.64f, 2.5f, 1.0f, -1.0f});
    cases.push_back({1.5f, 4.0f, 0.64f, 3.0f, 1.5f, -1.0f});
    cases.push_back({1.3f, 1.0f, 0.64f, 2.0f, 1.0f, -1.0f});
    cases.push_back({1.15f, 2.0f, 0.05f, 4.0f, 0.2f, -1.0f});
    cases.push_back({1.4f, 4.0f, 0.16f, 4.0f, 0.2f, -1.0f});
    cases.push_back({1.4f, 2.0f, 0.08f, 4.0f, 1.0f, 2.6f});
    cases.push_back({1.15f, 4.0f, 0.16f, 4.0f, 1.0f, 3.0f});
    for (const Case& c : cases) {
        const float slack = c.slack, speed = c.speed, radius = c.radius;
        RopeSettingsSim sim;
        sim.distance = 1.0e6;
        Ropes ropes(sim);
        world::RopeSettings s;
        s.end = {c.span, 0.0f, 0.0f};
        s.slack = slack;
        s.thickness = 0.04f;
        world::Transform place;
        place.position = {0.0, 1.2, 0.0};
        ropes.set(1, s, place);
        const Ropes::Ground flat = [](double, double) { return std::optional<double>(0.0); };
        run(ropes, {}, 20.0f, &flat);
        const Ropes::Line& line = *ropes.find(1);
        const u32 last = static_cast<u32>(line.points().size()) - 1;
        const float r = radius + 0.02f, piece = line.metres() / static_cast<float>(last);
        const u32 limbs = c.second >= 0.0f ? 2 : 1;
        RopeCapsule limb[2];
        limb[0].radius = limb[1].radius = radius;
        RopeBody body[2];
        body[0].radius = body[1].radius = 2.0f;
        body[0].count = body[1].count = 1;
        body[0].id = 5, body[1].id = 6;
        body[1].first = 1;
        const float xs[2] = {c.x, c.second};
        float deepest_with_slack = 0.0f, came_tight_at = -1.0f, long_when_tight = 0.0f;
        bool through = false, met = false, gone_in = false, taken_once = false;
        float soonest = 9.0f, deepest_by_measure = 0.0f;
        const int frames = static_cast<int>(8.0f / speed * 60.0f);
        for (int f = 0; f < frames; ++f) {
            const double z = -2.0 + static_cast<double>(speed) * f / 60.0;
            for (u32 b = 0; b < limbs; ++b) {
                // (From the ground up: a line with much slack lies on it, and is met there too.)
                limb[b].a = {static_cast<double>(xs[b]), 0.0, z};
                limb[b].b = {static_cast<double>(xs[b]), 2.4, z};
                body[b].center = {static_cast<double>(xs[b]), 1.2, z};
            }
            ropes.set_bodies({body, limbs}, {limb, limbs});
            ropes.step(1.0 / 60.0, {}, {}, &flat);
            // How far in, and is it tight: from each post straight to the limb and round it (the way round at most half its girth).
            float in = 0.0f;
            u32 first = last + 1, final_met = 0;
            for (u32 i = 0; i < last; ++i) {
                for (float t : {0.0f, 0.25f, 0.5f, 0.75f}) {
                    const Vec3 p = at(line, i, place) * (1.0f - t) + at(line, i + 1, place) * t;
                    const float beside = std::clamp(p.y, 0.0f, 2.4f); // (the place on its middle line nearest)
                    for (u32 b = 0; b < limbs; ++b) {
                        const float from = length(p - Vec3{xs[b], beside, static_cast<float>(z)});
                        if (from < r + 0.01f) first = std::min(first, i), final_met = std::max(final_met, i + 1);
                        // (A piece on the ground under the limb's end is stood on, not entered.)
                        if (p.y > 0.05f) in = std::max(in, r - from);
                    }
                }
            }
            if (first > last) continue;
            met = true;
            const float span_a = length(at(line, first, place) - at(line, 0, place)), span_b = length(at(line, final_met, place) - at(line, last, place));
            const float taken = span_a + span_b + static_cast<float>(final_met - first) * piece * 0.9f;
            const bool tight = line.tight();
            // (The engine's word for tight is held to the truth here: not before the straight way from post to
            // limb, round it and on to the other post, at the height it was caught, takes nine tenths of the line.)
            // (Until it has begun to go through: the way by the limb is shorter then.)
            gone_in = gone_in || (tight && in > 0.1f * r);
            if (tight && !gone_in) soonest = std::min(soonest, taken / line.metres());
            // And by this test's measure alone, whatever the engine says: with less than nine tenths taken, it is out.
            // (Until that was first reached: as the line goes through, the way by the limb grows shorter again.)
            taken_once = taken_once || taken >= 0.9f * line.metres();
            if (!taken_once) deepest_by_measure = std::max(deepest_by_measure, in);
            if (tight && came_tight_at < 0.0f) came_tight_at = static_cast<float>(z), long_when_tight = measured(line) / line.metres();
            if (!tight) deepest_with_slack = std::max(deepest_with_slack, in);
        }
        // (Behind the limb now, all of it?)
        through = true;
        for (u32 i = 0; i <= last; ++i) through = through && at(line, i, place).z < 5.0f;
        std::printf("    %.1f m line, slack %.2f, %.0f m/s, %u limb(s) of %.2f m at %.1f m: deepest with slack to give %.3f m (%.2f of its reach), tight when %.2f m past the posts (the line %.2f of its length), through at the end %d, "
                    "called tight no sooner than at %.2f of its length; %.3f m in at most with under nine tenths taken\n",
                    static_cast<double>(c.span), static_cast<double>(slack), static_cast<double>(speed), limbs, static_cast<double>(radius), static_cast<double>(c.x), static_cast<double>(deepest_with_slack),
                    static_cast<double>(deepest_with_slack / r), static_cast<double>(came_tight_at), static_cast<double>(long_when_tight), through ? 1 : 0, static_cast<double>(soonest), static_cast<double>(deepest_by_measure));
        // It was a test: the limb met the line and the line came tight in the end. (A line that sags deep is nearly
        // straight from each post to its lowest place: caught there by a thick limb it is tight at once, and still
        // kept out of the limb for as long as its length allows. One that sags little comes tight past the posts.)
        GIANT_CHECK(met && came_tight_at > -2.0f && (radius > 0.5f || c.second >= 0.0f || came_tight_at > 0.0f));
        GIANT_CHECK(deepest_with_slack < (speed > 4.0f ? 0.25f : 0.1f) * r); // (at a sprint a limb goes most of its own width a step)
        GIANT_CHECK(deepest_by_measure < (speed > 4.0f ? 0.25f : 0.1f) * r);
        GIANT_CHECK(soonest > 0.9f);
        // The limb 6 m past the posts: the line has gone through it and hangs between them again.
        GIANT_CHECK(through);
    }
}

GIANT_TEST("rope bodies: a line that no longer moves is no longer called tight or pressed") {
    RopeSettingsSim sim;
    sim.distance = 50.0;
    Ropes ropes(sim);
    world::RopeSettings s;
    s.end = {4.0f, 0.0f, 0.0f};
    s.slack = 1.05f;
    s.thickness = 0.04f;
    world::Transform place;
    place.position = {0.0, 1.2, 0.0};
    ropes.set(1, s, place);
    run(ropes, {}, 10.0f, nullptr);
    // A limb walks into it until it is pulled tight about it.
    RopeCapsule limb;
    limb.radius = 0.1f;
    RopeBody body;
    body.radius = 2.0f;
    body.count = 1;
    body.id = 9;
    const Ropes::Line& line = *ropes.find(1);
    double z = -1.0;
    const auto walk_on = [&](const DVec3& camera) {
        z += 0.02;
        limb.a = {2.0, 0.0, z}, limb.b = {2.0, 2.4, z};
        body.center = {2.0, 1.2, z};
        ropes.set_bodies({&body, 1}, {&limb, 1});
        ropes.step(1.0 / 60.0, {}, camera);
    };
    for (int f = 0; f < 240 && !line.tight(); ++f) walk_on({});
    for (int f = 0; f < 5; ++f) walk_on({}); // (and a little further: tight beyond doubt)
    GIANT_CHECK(line.tight() && line.pressed() >= 1 && ropes.stats().tight == 1 && ropes.stats().pressed == line.pressed());
    // The camera a kilometre off: the line holds its pose and nothing more is said of it.
    walk_on({1000.0, 0.0, 0.0});
    GIANT_CHECK(!line.tight() && line.pressed() == 0 && ropes.stats().tight == 0 && ropes.stats().pressed == 0 && ropes.stats().simulated == 0);
    // Back in reach it moves again and is tight again.
    walk_on({});
    GIANT_CHECK(line.tight() && line.pressed() >= 1);
}

GIANT_TEST("rope bodies stress: people walk, run and stop in a wood of ropes; who stands is not entered, who moves seldom and by part of a limb, tight is only called with cause, none breaks, all rest after") {
    // Three woods and their people, each from its own seed (GIANT_ROPE_SEED asks for one other), counted together.
    std::vector<u32> seeds{4242u, 7u, 19u};
    if (const std::string asked = environment_path("GIANT_ROPE_SEED").string(); !asked.empty()) seeds.assign(1, static_cast<u32>(std::atoll(asked.c_str())));
#ifndef NDEBUG
    seeds.resize(1); // (the slow builds: one wood, a shorter walk)
#endif
    struct Depth {
        float walk = 0.0f, sprint = 0.0f, lying = 0.0f; // the deepest, of a limb's reach
        u32 met = 0, tight = 0, stood = 0, pinched = 0;  // pieces met and counted; not counted as tight, as stood on, as pinched between two limbs
        u32 line = 0, who = 0, limb = 0, piece = 0;      // where the deepest was
        u32 seen[6] = {}, in10[6] = {}, in50[6] = {};    // by kind: loose walk, loose sprint, strung walk, strung sprint, by a held end at a walk, at a sprint
        float deep[6] = {};
        u32 called_tight = 0, without_cause = 0; // lines the engine calls tight; of them, those this test finds no cause for
        float stretched = 0.0f;                  // the longest any line is, of its own length
    };
    Depth all;            // while they move, all woods together
    Depth all_stood;      // each time they stand
    u32 pressed_stood = 0, stands = 0;
    for (const u32 seeded : seeds) {
    // 120 lines: loose ones hanging to the ground, sagging ones strung low between posts, chains thick and thin.
    RopeSettingsSim sim;
    sim.distance = 1.0e6;
    sim.max_simulated = 256;
    sim.max_points = 256 * k_max_rope_points;
    Ropes ropes(sim);
    u32 seed = seeded;
    const auto rnd = [&](float lo, float hi) {
        seed = seed * 1664525u + 1013904223u;
        return lo + (hi - lo) * (static_cast<float>(seed >> 8) / 16777216.0f);
    };
    const u32 lines = 120;
    std::vector<world::Transform> held(lines);
    for (u32 k = 0; k < lines; ++k) {
        world::RopeSettings s;
        s.thickness = rnd(0.01f, 0.12f);
        held[k].position = {static_cast<double>(rnd(-20.0f, 20.0f)), 0.0, static_cast<double>(rnd(-20.0f, 20.0f))};
        held[k].rotation = quat_from_axis_angle({0.0f, 1.0f, 0.0f}, rnd(-3.14f, 3.14f));
        if (k % 2 == 0) {
            held[k].position.y = static_cast<double>(rnd(2.0f, 4.0f));
            s.end = {0.0f, -rnd(1.5f, 4.5f), 0.0f}; // (some longer than their drop: their tails lie on the ground)
            s.hold_end = false;
            s.slack = 1.0f;
        } else {
            held[k].position.y = static_cast<double>(rnd(0.8f, 2.2f));
            s.end = {rnd(2.0f, 5.0f), rnd(-0.5f, 0.5f), 0.0f};
            s.slack = rnd(1.02f, 1.5f);
        }
        ropes.set(k + 1, s, held[k]);
    }
    const Ropes::Ground flat = [](double, double) { return std::optional<double>(0.0); };
    run(ropes, {}, 30.0f, &flat);
    // 24 people of 15 capsules (trunk, head, arms and legs swinging as they go) cross the wood again and again,
    // some at a walk, some at a sprint, one in five four times the size.
    const u32 people = 24, bones = 15;
    std::vector<RopeBody> bodies(people);
    std::vector<RopeCapsule> capsules(people * bones);
    struct Walker {
        float from_x, from_z, way, speed, size, phase;
    };
    std::vector<Walker> walkers(people);
    for (u32 w = 0; w < people; ++w) walkers[w] = {rnd(-24.0f, 24.0f), rnd(-24.0f, 24.0f), rnd(-3.14f, 3.14f), w % 3 == 0 ? rnd(5.0f, 8.0f) : rnd(1.0f, 2.0f), w % 5 == 4 ? 4.0f : 1.0f, rnd(0.0f, 6.0f)};
    const auto pose = [&](float t) {
        for (u32 w = 0; w < people; ++w) {
            const Walker& k = walkers[w];
            // Back and forth along its way, 30 m each leg.
            const float gone = std::fmod(k.speed * t, 60.0f), along = gone < 30.0f ? gone : 60.0f - gone;
            const float cx = k.from_x + std::cos(k.way) * (along - 15.0f), cz = k.from_z + std::sin(k.way) * (along - 15.0f);
            const float swing = std::sin(k.phase + t * 2.0f * k.speed) * 0.5f, g = k.size;
            const Vec3 fwd{std::cos(k.way), 0.0f, std::sin(k.way)}, side{-fwd.z, 0.0f, fwd.x};
            const auto at_body = [&](float f, float s2, float up) {
                const Vec3 p = fwd * (f * g) + side * (s2 * g);
                return DVec3{static_cast<double>(cx + p.x), static_cast<double>(up * g), static_cast<double>(cz + p.z)};
            };
            RopeCapsule* c = &capsules[w * bones];
            u32 n = 0;
            const auto bone = [&](const DVec3& a, const DVec3& b, float r) { c[n++] = {a, b, r * g}; };
            bone(at_body(0.0f, 0.0f, 0.95f), at_body(0.0f, 0.0f, 1.45f), 0.16f);  // trunk
            bone(at_body(0.0f, 0.0f, 1.6f), at_body(0.0f, 0.0f, 1.7f), 0.11f);    // head
            bone(at_body(0.0f, -0.1f, 0.95f), at_body(0.0f, 0.1f, 0.95f), 0.14f); // hips
            for (float lr : {-1.0f, 1.0f}) {
                const float sw = swing * lr;
                bone(at_body(0.0f, 0.2f * lr, 1.4f), at_body(0.25f * sw, 0.25f * lr, 1.15f), 0.05f);        // upper arm
                bone(at_body(0.25f * sw, 0.25f * lr, 1.15f), at_body(0.55f * sw, 0.25f * lr, 0.95f), 0.04f); // forearm
                bone(at_body(0.55f * sw, 0.25f * lr, 0.95f), at_body(0.65f * sw, 0.25f * lr, 0.88f), 0.04f); // hand
                bone(at_body(0.0f, 0.1f * lr, 0.9f), at_body(-0.3f * sw, 0.1f * lr, 0.5f), 0.08f);           // thigh
                bone(at_body(-0.3f * sw, 0.1f * lr, 0.5f), at_body(-0.5f * sw, 0.1f * lr, 0.1f), 0.06f);    // shin
                bone(at_body(-0.5f * sw, 0.1f * lr, 0.1f), at_body(-0.5f * sw + 0.2f, 0.1f * lr, 0.05f), 0.05f); // foot
            }
            bodies[w].center = at_body(0.0f, 0.0f, 0.9f);
            bodies[w].radius = 1.1f * g;
            bodies[w].first = w * bones;
            bodies[w].count = n;
            bodies[w].id = w + 1;
        }
        ropes.set_bodies(bodies, capsules);
    };
    // How far any piece of any line is inside any limb (its middle line nearer the limb's than their radii).
    // How far any piece of any line is inside any limb, as a part of the limb's own reach (its radius and
    // half the line's thickness: 1 is on its middle line). Not counted, and only these:
    //  - the pieces within two of a held end a limb stands on (a nail does not move aside);
    //  - a piece lying on the ground with the limb's middle over it more than beside it (stood on);
    //  - a piece pinched between two limbs of one body that leave it no room (out of one is into the other);
    //  - a line held at both ends that the engine says is tight (Line::tight(): straight between all it
    //    touches, its posts and anyone's limbs, with none of its length left to give): pulled tight by a
    //    body that walks on, it goes through (nothing stops the body). A loose line always has its tail to give.
    // The bars (at the test's end). Depths are parts of a limb's reach (its radius and half the line's thickness).
    // Who stands is not entered: 48 woods of 40 seconds, the people stopped five times in each, 2,399 points
    // resting on them in all, gave 0.09 of a limb's reach at the deepest (and 0.11 for a line lying by a foot).
    // Who moves is, at times, by part of a limb: a limb is brought through a step in three stages and the line
    // laid round it after, which a foot swung at twice the body's pace or two limbs closing on a piece can beat.
    // Of the looks that found a body in a line at all, the same woods gave: at a walk one in seven over a tenth in
    // and one in 80 over half; at a sprint two in seven and one in 36. Most of what bodies meet is not counted at
    // all: of 76,000 pieces met, 62,600 were of lines pulled tight (the people walk on through every strung line in
    // their way; the engine's word for it is held to this test's own measure, and to the test of a line that
    // slides round a limb), 9,200 were pinched between two limbs, 4,700 were counted.
    const float k_entered = 0.1f;
    u32 told = 0;
    const auto deepest_in = [&]() {
        Depth d;
        float worst = 0.0f;
        for (u32 k = 0; k < lines; ++k) {
            const Ropes::Line& line = *ropes.find(k + 1);
            const float half = 0.5f * line.settings().thickness;
            const u32 last = static_cast<u32>(line.points().size()) - 1;
            const float piece = line.metres() / static_cast<float>(last);
            d.stretched = std::max(d.stretched, measured(line) / line.metres());
            if (line.settings().hold_end && line.tight()) {
                // The engine's word, held to this test's own measure: the way from post to post by every point
                // any limb of anyone touches (each set on the limb's skin where the line, pulled through, is
                // inside it), straight between them, takes nine tenths of the line or more (or the line is
                // already stretched a fifth over). A line called tight with slack to spare is a fault.
                ++d.called_tight;
                bool near_line[people];
                for (u32 w = 0; w < people; ++w) {
                    const DVec3 to = bodies[w].center - held[k].position;
                    near_line[w] = std::sqrt(to.x * to.x + to.y * to.y + to.z * to.z) <= static_cast<double>(bodies[w].radius) + 8.0;
                }
                float straight = 0.0f;
                Vec3 from = at(line, 0, held[k]);
                for (u32 i = 1; i <= last; ++i) {
                    Vec3 p = at(line, i, held[k]);
                    bool touched = i == last;
                    float deepest_in_limb = 0.0f;
                    Vec3 on_skin = p;
                    for (u32 c = 0; c < people * bones && i < last; ++c) {
                        if (!near_line[c / bones]) continue;
                        const RopeCapsule& limb = capsules[c];
                        const Vec3 a{static_cast<float>(limb.a.x), static_cast<float>(limb.a.y), static_cast<float>(limb.a.z)}, e{static_cast<float>(limb.b.x), static_cast<float>(limb.b.y), static_cast<float>(limb.b.z)};
                        const Vec3 run_of = e - a;
                        const float whole = length_squared(run_of), reach = limb.radius + half + 0.02f;
                        const auto from_limb = [&](const Vec3& q) { return q - (a + run_of * (whole > 1e-12f ? std::clamp(dot(q - a, run_of) / whole, 0.0f, 1.0f) : 0.0f)); };
                        for (const Vec3& q : {p, (p + at(line, i - 1, held[k])) * 0.5f, (p + at(line, i + 1, held[k])) * 0.5f}) touched = touched || length_squared(from_limb(q)) < reach * reach;
                        const Vec3 off = from_limb(p);
                        const float in = reach - length(off);
                        if (in > deepest_in_limb && length(off) > 1e-5f) deepest_in_limb = in, on_skin = p + off * (in / length(off));
                    }
                    if (!touched) continue;
                    p = on_skin;
                    straight += length(p - from);
                    from = p;
                }
                if (straight < 0.9f * line.metres() && measured(line) < 1.2f * line.metres()) {
                    ++d.without_cause;
                    std::printf("      tight without cause: line %u (thick %.3f, %u pieces of %.3f): straight %.3f of its length, long %.3f, pressed %u\n", k, static_cast<double>(line.settings().thickness), last, static_cast<double>(piece),
                                static_cast<double>(straight / line.metres()), static_cast<double>(measured(line) / line.metres()), line.pressed());
                }
            }
            for (u32 w = 0; w < people; ++w) {
                const DVec3 off = bodies[w].center - held[k].position;
                if (std::sqrt(off.x * off.x + off.y * off.y + off.z * off.z) > static_cast<double>(bodies[w].radius) + 8.0) continue;
                // Over all of this body's limbs: the deepest piece, and the first and last piece that meets any of them.
                float in_body = 0.0f;
                u32 first_met = last + 1, last_met = 0, where = 0, limb = 0, met = 0;
                bool low = false;
                for (u32 b = 0; b < bodies[w].count; ++b) {
                    const RopeCapsule& c = capsules[bodies[w].first + b];
                    const Vec3 a{static_cast<float>(c.a.x), static_cast<float>(c.a.y), static_cast<float>(c.a.z)}, e{static_cast<float>(c.b.x), static_cast<float>(c.b.y), static_cast<float>(c.b.z)};
                    const float r = c.radius + half;
                    const auto from_limb = [&](const Vec3& p) {
                        const Vec3 run_of = e - a;
                        const float whole = length_squared(run_of);
                        return p - (a + run_of * (whole > 1e-12f ? std::clamp(dot(p - a, run_of) / whole, 0.0f, 1.0f) : 0.0f));
                    };
                    // (A nail does not move aside: the pieces a limb that stands on a held end could reach from it.)
                    const float by_first = length(from_limb(at(line, 0, held[k]))), by_last = length(from_limb(at(line, last, held[k])));
                    const u32 near_first = by_first < r + piece ? static_cast<u32>(r / piece) + 2 : 0;
                    const u32 near_last = line.settings().hold_end && by_last < r + piece ? static_cast<u32>(r / piece) + 2 : 0;
                    for (u32 i = 0; i < last; ++i) {
                        if (i < near_first || i + near_last >= last) continue;
                        // (Sampled along the piece: near enough for a limb no thinner than 4 cm.)
                        float in = -1.0f;
                        Vec3 deepest{};
                        for (float t : {0.0f, 0.125f, 0.25f, 0.375f, 0.5f, 0.625f, 0.75f, 0.875f, 1.0f}) {
                            const Vec3 p = at(line, i, held[k]) * (1.0f - t) + at(line, i + 1, held[k]) * t;
                            const float now = r - length(from_limb(p));
                            if (now > in) in = now, deepest = p;
                        }
                        if (in <= -0.01f) continue;
                        first_met = std::min(first_met, i), last_met = std::max(last_met, i + 1);
                        if (in <= 0.0f) continue;
                        const bool lies = deepest.y < half + 0.02f; // (the engine's own numbers: k_body_lying, k_body_stood)
                        const Vec3 g = from_limb(deepest);
                        if (lies && g.y < 0.0f && g.y * g.y > 0.5f * length_squared(g)) {
                            ++d.stood;
                            continue;
                        }
                        {
                            // Pinched: between this limb and another of the same body, which it also touches from the
                            // other side (an arm held to the trunk leaves no room for a thick rope between them: out of
                            // one is into the other).
                            bool pinched = false;
                            for (u32 o = 0; o < bodies[w].count && !pinched; ++o) {
                                if (o == b) continue;
                                const RopeCapsule& other = capsules[bodies[w].first + o];
                                const Vec3 oa{static_cast<float>(other.a.x), static_cast<float>(other.a.y), static_cast<float>(other.a.z)}, ob{static_cast<float>(other.b.x), static_cast<float>(other.b.y), static_cast<float>(other.b.z)};
                                const float whole = length_squared(ob - oa);
                                const Vec3 from_other = deepest - (oa + (ob - oa) * (whole > 1e-12f ? std::clamp(dot(deepest - oa, ob - oa) / whole, 0.0f, 1.0f) : 0.0f));
                                pinched = length(from_other) < other.radius + half + 0.01f && dot(from_other, g) < -0.3f * length(from_other) * length(g);
                            }
                            if (pinched) {
                                ++d.pinched;
                                continue;
                            }
                        }
                        ++met;
                        if (in / r > in_body) in_body = in / r, where = i, limb = b, low = lies;
                    }
                }
                if (in_body <= 0.0f) continue;
                // Tight, by the engine's own word (straight between all it touches, none of its length left to give:
                // the test of a line that slides round a limb holds it to that): a body that walks on goes through.
                if (line.settings().hold_end && line.tight()) {
                    d.tight += met;
                    continue;
                }
                d.met += met;
                float& into = low ? d.lying : walkers[w].speed > 4.0f ? d.sprint : d.walk;
                into = std::max(into, in_body);
                {
                    // (Within six pieces of a held end the line cannot move aside as it does along its length: counted apart.)
                    const bool by_end = where < 6 || (line.settings().hold_end && where + 6 >= last);
                    const u32 kind = (by_end ? 4u : line.settings().hold_end ? 2u : 0u) + (walkers[w].speed > 4.0f ? 1u : 0u);
                    ++d.seen[kind];
                    if (in_body > 0.1f) ++d.in10[kind];
                    if (in_body > 0.5f) ++d.in50[kind];
                    d.deep[kind] = std::max(d.deep[kind], low ? 0.0f : in_body);
                }
                if (in_body > worst) worst = in_body, d.line = k, d.who = w, d.limb = limb, d.piece = where;
            }
        }
        return d;
    };
    Depth most;
    u32 most_pressed = 0, looked = 0, entered = 0;
    bool all_finite = true;
    double spent = 0.0;
#ifdef NDEBUG
    const int frames = 60 * 40, leg = 60 * 8, stand_for = 150, look_each = 3;
#else
    const int frames = 60 * 5, leg = 150, stand_for = 60, look_each = 6; // (the slow builds: a shorter walk)
#endif
    const auto add = [](Depth& to, const Depth& d) {
        to.walk = std::max(to.walk, d.walk), to.sprint = std::max(to.sprint, d.sprint), to.lying = std::max(to.lying, d.lying);
        to.met += d.met, to.tight += d.tight, to.stood += d.stood, to.pinched += d.pinched;
        to.called_tight += d.called_tight, to.without_cause += d.without_cause, to.stretched = std::max(to.stretched, d.stretched);
        for (u32 q = 0; q < 6; ++q) to.seen[q] += d.seen[q], to.in10[q] += d.in10[q], to.in50[q] += d.in50[q], to.deep[q] = std::max(to.deep[q], d.deep[q]);
    };
    const auto take = [&](const Depth& d, int f) {
        const float before = std::max({most.walk, most.sprint, most.lying});
        add(most, d);
        ++looked;
        const float now = std::max({d.walk, d.sprint, d.lying});
        if (now > k_entered) ++entered;
        if (now > before && now > k_entered && told < 12) {
            ++told;
            const Ropes::Line& l = *ropes.find(d.line + 1);
            std::printf("      frame %d: %.2f of a limb's reach: line %u (%s, thick %.3f, %zu points) person %u (size %.0f, %.1f m/s) limb %u piece %u at height %.2f\n", f, static_cast<double>(now), d.line,
                        l.settings().hold_end ? "strung" : "loose", static_cast<double>(l.settings().thickness), l.points().size(), d.who, static_cast<double>(walkers[d.who].size),
                        static_cast<double>(walkers[d.who].speed), d.limb, d.piece, static_cast<double>(at(l, d.piece, held[d.line]).y));
        }
    };
    // They stop where they are, again and again, and stand: what rests against them stays out of them.
    Depth stood_here;
    const auto stand = [&](int for_frames) {
        for (int f = 0; f < for_frames; ++f) ropes.step(1.0 / 60.0, {}, {}, &flat);
        const Depth d = deepest_in();
        const float in = std::max({d.walk, d.sprint, d.lying});
        if (in > 0.02f) {
            const Ropes::Line& l = *ropes.find(d.line + 1);
            std::printf("      as they stand: %.2f %.2f %.2f line %u (%s, thick %.3f, %zu points, tight %d, pressed %u) person %u (size %.0f) limb %u piece %u at height %.2f %.2f\n", static_cast<double>(d.walk), static_cast<double>(d.sprint), static_cast<double>(d.lying), d.line,
                        l.settings().hold_end ? "strung" : "loose", static_cast<double>(l.settings().thickness), l.points().size(), l.tight() ? 1 : 0, l.pressed(), d.who, static_cast<double>(walkers[d.who].size), d.limb, d.piece,
                        static_cast<double>(at(l, d.piece, held[d.line]).y), static_cast<double>(at(l, d.piece + 1, held[d.line]).y));
        }
        add(stood_here, d);
        pressed_stood += ropes.stats().pressed;
        ++stands;
    };
    for (int f = 0; f < frames; ++f) {
        pose(static_cast<float>(f) / 60.0f);
        const auto started = std::chrono::steady_clock::now();
        ropes.step(1.0 / 60.0, {}, {}, &flat);
        spent += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - started).count();
        most_pressed = std::max(most_pressed, ropes.stats().pressed);
        // (From the second second on: they were set down among the lines, some in them.)
        if (f >= 60 && f % look_each == 0) take(deepest_in(), f);
        if (f % leg == leg - 1 && f + 1 < frames) stand(stand_for);
    }
    for (u32 k = 0; k < lines; ++k) {
        const Ropes::Line& line = *ropes.find(k + 1);
        for (u32 i = 0; i < line.points().size(); ++i) all_finite = all_finite && finite(line.points()[i]);
    }
    const double ms = spent / frames;
    stand(2 * stand_for);
    for (u32 k = 0; k < lines; ++k) {
        // No line left stretched, but one a body still holds tight: its pieces add up to its length, all but.
        const Ropes::Line& line = *ropes.find(k + 1);
        GIANT_CHECK(line.tight() || measured(line) < line.metres() * 1.05f);
    }
    std::printf("    seed %u: 24 people (360 limbs) through 120 lines for %d s: %.3f ms a frame, %u points pressed at most; deepest, of a limb's reach: %.2f at a walk, %.2f at a sprint, %.2f lying beside a foot; "
                "as they stand %.2f, lying %.2f, %u pieces of tight lines; %u looks, %u with a piece over %.2f in; %u pieces met, %u more of lines pulled tight, %u stood on; lines called tight %u, without cause %u; longest %.2f of its length; %llu resets\n",
                seeded, frames / 60, ms, most_pressed, static_cast<double>(most.walk), static_cast<double>(most.sprint), static_cast<double>(most.lying),
                static_cast<double>(std::max(stood_here.walk, stood_here.sprint)), static_cast<double>(stood_here.lying), stood_here.tight, looked, entered, static_cast<double>(k_entered), most.met, most.tight, most.stood,
                most.called_tight, most.without_cause, static_cast<double>(most.stretched), static_cast<unsigned long long>(ropes.stats().resets));
    GIANT_CHECK(all_finite && ropes.stats().resets == 0 && most_pressed >= 8);
    add(all, most);
    add(all_stood, stood_here);
    // The people gone: every line comes to rest again, none left in the air.
    ropes.set_bodies({}, {});
    float took = 0.0f;
    for (; took < 300.0f && ropes.stats().asleep < lines; took += 5.0f) run(ropes, {}, 5.0f, &flat);
    std::printf("    the people gone, all at rest after %.0f s\n", static_cast<double>(took));
    GIANT_CHECK(ropes.stats().asleep == lines && ropes.stats().pressed == 0 && ropes.stats().tight == 0);
    }
    {
        const char* kinds[6] = {"loose, walk", "loose, sprint", "strung, walk", "strung, sprint", "by a held end, walk", "by a held end, sprint"};
        for (u32 q = 0; q < 6; ++q) std::printf("      KIND %s: %u contacts seen, %u over 0.1 in, %u over 0.5 in, deepest %.2f\n", kinds[q], all.seen[q], all.in10[q], all.in50[q], static_cast<double>(all.deep[q]));
    }
    const u32 walked = all.seen[0] + all.seen[2] + all.seen[4], ran = all.seen[1] + all.seen[3] + all.seen[5];
    const u32 walked_in = all.in10[0] + all.in10[2] + all.in10[4], walked_deep = all.in50[0] + all.in50[2] + all.in50[4];
    const u32 ran_in = all.in10[1] + all.in10[3] + all.in10[5], ran_deep = all.in50[1] + all.in50[3] + all.in50[5];
    std::printf("      SUM at a walk %u looks with a body in a line, %u over a tenth in, %u over half; at a sprint %u, %u, %u; lying beside a foot %.2f at most; %u pieces met, %u more of tight lines; "
                "called tight %u times, %u without cause; longest %.2f; standing (%u times, %u points against them): %.2f, lying %.2f, %u pieces of tight lines, %u met; pinched between two limbs %u moving, %u standing\n",
                walked, walked_in, walked_deep, ran, ran_in, ran_deep, static_cast<double>(all.lying), all.met, all.tight, all.called_tight, all.without_cause, static_cast<double>(all.stretched), stands, pressed_stood,
                static_cast<double>(std::max(all_stood.walk, all_stood.sprint)), static_cast<double>(all_stood.lying), all_stood.tight, all_stood.met, all.pinched, all_stood.pinched);
    // It was a test: bodies met lines, counted and not, and people stood with lines resting on them.
#ifdef NDEBUG
    GIANT_CHECK(all.met + all.tight >= 100);
    if (seeds.size() >= 3) GIANT_CHECK(all.met >= 50 && walked >= 40 && ran >= 40 && pressed_stood >= 20 && stands >= 15);
#else
    GIANT_CHECK(all.met + all.tight >= 30); // (the slow builds' short walk: for what they check, memory and numbers)
#endif
    // Who stands is not entered (but where two limbs pinch a line), and a line lying by a foot is beside it by a little.
    GIANT_CHECK(std::max(all_stood.walk, all_stood.sprint) < 0.15f && all_stood.lying < 0.25f);
    // Who moves is, seldom and seldom deep: about twice what the 48 woods gave, and room for a small count.
    GIANT_CHECK(walked_in * 10 <= walked * 3 + 60 && walked_deep * 40 <= walked + 120);
    GIANT_CHECK(ran_in * 20 <= ran * 11 + 40 && ran_deep * 18 <= ran + 54);
    // Never to a limb's middle line, and no line stretched by more than the engine lets a body stretch it.
    GIANT_CHECK(std::max({all.walk, all.sprint, all.lying}) < 1.0f && all.stretched < 1.3f);
    // Tight is called with cause: by this test's measure all but one call in 50 (48 woods: one in 280).
    GIANT_CHECK(all.without_cause * 50 <= all.called_tight + 50);
}

GIANT_TEST("rope solids: a thin wall is not jumped at speed, a turned box and a turned rope agree, bad ones are refused") {
    // Hung beside a wall 4 cm thick and thrown at it hard, again and again.
    Ropes ropes;
    world::RopeSettings s;
    s.end = {0.0f, -5.0f, 0.0f};
    s.hold_end = false;
    s.slack = 1.0f;
    s.thickness = 0.03f;
    world::Transform t;
    t.position = {0.0, 6.0, 0.0};
    t.rotation = quat_from_axis_angle({1.0f, 0.0f, 0.0f}, 0.9f); // the rope's entity turned about one axis,
    ropes.set(1, s, t);
    RopeSolid wall;
    wall.center = {1.0, 3.0, 0.0};
    wall.half = {0.02f, 9.0f, 7.0f}; // taller and wider than the rope can swing round
    wall.rotation = quat_from_axis_angle({0.0f, 0.0f, 1.0f}, 0.25f) * quat_from_axis_angle({0.0f, 1.0f, 0.0f}, 0.3f); // the wall about two others
    GIANT_CHECK(ropes.set_solid(20, wall));
    const Vec3 normal = rotate(wall.rotation, Vec3{1.0f, 0.0f, 0.0f});
    float past = -1.0e9f, deep = 0.0f;
    u32 touched = 0;
    for (int f = 0; f < 60 * 10; ++f) {
        if (f % 90 == 5) ropes.push({0.0, 3.0, 0.0}, 8.0f, normal * 25.0f);
        ropes.step(1.0 / 60.0, {}, {});
        const Ropes::Line& line = *ropes.find(1);
        for (u32 i = 0; i < line.points().size(); ++i) {
            const Vec3 p = at(line, i, t);
            past = std::max(past, dot(p - Vec3{1.0f, 3.0f, 0.0f}, normal));
        }
        deep = std::max(deep, deepest(ropes, 1, wall));
        touched = std::max(touched, line.touching());
    }
    std::printf("    thrown at a 4 cm wall at 25 m/s: furthest %.4f m from its middle plane (its near face at -0.02)\n", static_cast<double>(past));
    // (Its middle no nearer than the wall's face and half its own thickness.)
    GIANT_CHECK(past <= -0.035f + 0.0005f && deep < 0.001f && touched >= 8 && ropes.stats().resets == 0);

    // Bad numbers are not kept, and a kept one given bad numbers is dropped.
    RopeSolid bad = wall;
    bad.center.x = std::numeric_limits<double>::quiet_NaN();
    GIANT_CHECK(!ropes.set_solid(21, bad) && ropes.solid_count() == 1);
    GIANT_CHECK(!ropes.set_solid(20, bad) && ropes.solid_count() == 0);
    // No more than the most are kept.
    for (u32 i = 0; i < k_max_rope_solids + 8; ++i) {
        RopeSolid far = wall;
        far.center = {1000.0 + 3.0 * static_cast<double>(i), 0.0, 0.0};
        GIANT_CHECK(ropes.set_solid(100 + i, far) == (i < k_max_rope_solids));
    }
    GIANT_CHECK(ropes.solid_count() == k_max_rope_solids);
    ropes.clear_solids();
    GIANT_CHECK(ropes.solid_count() == 0);
}

GIANT_TEST("rope solids: one id may have many (a kit's pieces): given whole, the same wake nothing, those left out go") {
    // A line held at both ends whose sag lies on a table: the table is piece 3 of a house (id 7), which has a
    // far wall (piece 9) and a ball (piece 0) too.
    Ropes ropes;
    world::RopeSettings s;
    s.end = {4.0f, 0.0f, 0.0f};
    s.slack = 1.5f;
    s.thickness = 0.04f;
    world::Transform high;
    high.position = {0.0, 4.0, 0.0};
    ropes.set(1, s, high);
    RopeSolid table;
    table.center = {2.0, 1.25, 0.0};
    table.half = {0.7f, 1.25f, 1.0f};
    RopeSolid wall = table;
    wall.center = {300.0, 1.25, 0.0};
    RopeSolid ball;
    ball.center = {2.0, 0.6, 40.0};
    ball.half = {0.6f, 0.6f, 0.6f};
    ball.round = true;
    std::vector<Ropes::SolidPart> house = {{3, table}, {9, wall}, {0, ball}};
    GIANT_CHECK(ropes.set_solids(7, house) == 0 && ropes.solid_count() == 3);
    const Ropes::Ground flat = [](double, double) { return std::optional<double>(0.0); };
    const auto rest = [&] {
        int f = 0;
        for (; f < 60 * 40 && !(f > 10 && ropes.find(1)->asleep()); ++f) ropes.step(1.0 / 60.0, {}, {}, &flat);
        return f < 60 * 40;
    };
    GIANT_CHECK(rest() && ropes.find(1)->touching() >= 4 && ropes.find(1)->solids() == 1 && deepest(ropes, 1, table) < 0.001f);
    // Given again the same, in another order: nothing wakes. Its far piece moved: nothing here wakes either.
    std::swap(house[0], house[2]);
    GIANT_CHECK(ropes.set_solids(7, house) == 0 && ropes.solid_count() == 3 && ropes.find(1)->asleep());
    house[1].solid.center.x = 310.0;
    GIANT_CHECK(ropes.set_solids(7, house) == 0 && ropes.find(1)->asleep());
    // Another id's piece 3 is another solid; taking that id away leaves this one's.
    GIANT_CHECK(ropes.set_solid(8, wall, 3) && ropes.solid_count() == 4);
    ropes.remove_solid(8);
    GIANT_CHECK(ropes.solid_count() == 3 && ropes.find(1)->asleep());
    // The table left out (come loose): gone, and the line wakes and hangs where it stood.
    house.pop_back(); // (the table: swapped to the back)
    GIANT_CHECK(ropes.set_solids(7, house) == 0 && ropes.solid_count() == 2 && !ropes.find(1)->asleep());
    GIANT_CHECK(rest() && ropes.find(1)->solids() == 0 && ropes.find(1)->touching() == 0);
    float lowest = 0.0f;
    for (const Vec3& p : ropes.find(1)->points()) lowest = std::min(lowest, p.y);
    GIANT_CHECK(lowest < -1.9f); // (its top was 1.5 m under the ends; the sag is 2.2 m)
    // Back (put whole again): the line is lifted onto it.
    house.push_back({3, table});
    GIANT_CHECK(ropes.set_solids(7, house) == 0 && !ropes.find(1)->asleep());
    GIANT_CHECK(rest() && ropes.find(1)->touching() >= 4 && deepest(ropes, 1, table) < 0.001f);
    // A piece with bad numbers is refused and counted, and dropped if it was kept; the rest are kept.
    house[0].solid.center.y = std::numeric_limits<double>::quiet_NaN(); // (the ball)
    GIANT_CHECK(ropes.set_solids(7, house) == 1 && ropes.solid_count() == 2 && ropes.find(1)->asleep());
    // None given: all of the id's go. An id that has none: nothing happens.
    GIANT_CHECK(ropes.set_solids(7, {}) == 0 && ropes.solid_count() == 0 && !ropes.find(1)->asleep());
    GIANT_CHECK(ropes.set_solids(99, {}) == 0);
    ropes.remove_solid(99);
    // Past the most kept, a placement's pieces are refused and counted; room made, they are taken.
    for (u32 i = 0; i + 2 < k_max_rope_solids; ++i) {
        RopeSolid far = wall;
        far.center = {1000.0 + 3.0 * static_cast<double>(i % 4096), 0.0, 3.0 * static_cast<double>(i / 4096)};
        GIANT_CHECK(ropes.set_solid(100, far, i));
    }
    house[0].solid = ball;
    GIANT_CHECK(ropes.set_solids(7, house) == 1 && ropes.solid_count() == k_max_rope_solids);
    ropes.remove_solid(100);
    GIANT_CHECK(ropes.solid_count() == 2 && ropes.set_solids(7, house) == 0 && ropes.solid_count() == 3);
}

GIANT_TEST("rope solids: a line made through one piece of a house is kept out of its others; pieces renumbered, it is judged anew") {
    // A rope hanging 6 m straight down through a table (piece 4 of house 7), its tail lying against a crate
    // on the ground (piece 5 of the same house). Another line beside it lies on the table.
    Ropes ropes;
    world::RopeSettings s;
    s.end = {4.0f, 0.0f, 0.0f};
    s.hold_end = false;
    s.slack = 1.5f;
    world::Transform high;
    high.position = {0.0, 2.9, 0.0}; // (made close over it: from half a metre up it would land on it)
    ropes.set(1, s, high);
    world::RopeSettings across;
    across.end = {0.0f, 0.0f, 3.0f};
    across.slack = 1.6f;
    world::Transform beside_it;
    beside_it.position = {0.6, 3.0, -1.5};
    ropes.set(2, across, beside_it); // (its ends over the table's edges, its sag onto its top)
    RopeSolid table;
    table.center = {0.0, 2.0, 0.0};
    table.half = {1.0f, 0.5f, 1.0f};
    RopeSolid crate = table;
    crate.center = {0.5, 0.5, 0.0};
    crate.half = {0.3f, 0.5f, 1.0f};
    std::vector<Ropes::SolidPart> house = {{4, table}, {5, crate}};
    GIANT_CHECK(ropes.set_solids(7, house) == 0);
    const Ropes::Ground flat = [](double, double) { return std::optional<double>(0.0); };
    run(ropes, {}, 45.0f, &flat);
    // Through the table (that piece keeps it out no more), kept out of the crate; the other line is kept out of both.
    GIANT_CHECK(ropes.find(1)->threaded() == 1 && ropes.find(1)->solids() == 1 && ropes.find(1)->asleep());
    GIANT_CHECK(deepest(ropes, 1, table) > 0.4f && deepest(ropes, 1, crate) < 0.001f);
    GIANT_CHECK(ropes.find(2)->threaded() == 0 && deepest(ropes, 2, table) < 0.001f && ropes.find(2)->touching() >= 2);
    // Another house's piece 4, set down where the tail lies: it is not the one run through, and keeps it out.
    RopeSolid block = crate;
    block.center = {-0.6, 0.3, 0.0};
    block.half = {0.3f, 0.3f, 1.0f};
    GIANT_CHECK(ropes.set_solid(8, block, 4));
    run(ropes, {}, 20.0f, &flat);
    GIANT_CHECK(ropes.find(1)->threaded() == 1 && ropes.find(1)->solids() == 2 && deepest(ropes, 1, block) < 0.001f && deepest(ropes, 1, crate) < 0.001f);
    ropes.remove_solid(8);
    // The house's pieces renumbered (one taken out before them): piece 4 is the crate now, 3 the table. Told
    // so, the line is judged anew where it lies: still through the table, still kept out of the crate.
    house = {{3, table}, {4, crate}};
    GIANT_CHECK(ropes.set_solids(7, house) == 0);
    ropes.forget_threaded(7);
    GIANT_CHECK(!ropes.find(1)->asleep() && ropes.find(2)->threaded() == 0);
    run(ropes, {}, 30.0f, &flat);
    std::printf("    renumbered: through %u, minds %u, %.3f m in the table, %.4f m in the crate; the other %.4f m in the table\n", ropes.find(1)->threaded(), ropes.find(1)->solids(),
                static_cast<double>(deepest(ropes, 1, table)), static_cast<double>(deepest(ropes, 1, crate)), static_cast<double>(deepest(ropes, 2, table)));
    GIANT_CHECK(ropes.find(1)->threaded() == 1 && ropes.find(1)->solids() == 1 && ropes.find(1)->asleep());
    GIANT_CHECK(deepest(ropes, 1, table) > 0.4f && deepest(ropes, 1, crate) < 0.001f && deepest(ropes, 2, table) < 0.001f);
    // Forgetting for an id no line runs through wakes nothing.
    ropes.forget_threaded(99);
    GIANT_CHECK(ropes.find(1)->asleep());
}

GIANT_TEST("rope solids: with more in reach than a line minds, it minds those where it lies, the same way every time") {
    const auto lie = [](std::vector<Vec3>& out) {
        Ropes ropes;
        world::RopeSettings s;
        s.end = {8.0f, 0.0f, 0.0f};
        s.slack = 1.3f;
        world::Transform high;
        high.position = {0.0, 4.0, 0.0};
        ropes.set(1, s, high);
        // Sixty small boxes heaped round its first end, well under it; a row of twenty under its far half, in its sag.
        std::vector<RopeSolid> row;
        for (u32 i = 0; i < 60; ++i) {
            RopeSolid heap;
            heap.center = {-1.0 + 0.2 * static_cast<double>(i % 10), 0.1 + 0.2 * static_cast<double>(i / 10), 0.3 * static_cast<double>(i % 3) - 0.3};
            heap.half = {0.1f, 0.1f, 0.1f};
            GIANT_CHECK(ropes.set_solid(100 + i, heap));
        }
        for (u32 i = 0; i < 20; ++i) {
            RopeSolid step;
            step.center = {4.1 + 0.2 * static_cast<double>(i), 0.0, 0.0};
            step.half = {0.1f, 1.0f + 0.02f * static_cast<float>(i % 5), 0.5f}; // tops near 1 m: under its sag
            GIANT_CHECK(ropes.set_solid(200 + i, step));
            row.push_back(step);
        }
        float deep = 0.0f;
        for (int f = 0; f < 60 * 14; ++f) {
            // The row rises under it, a centimetre a step for a metre: it is lifted with it.
            if (f >= 120 && f < 220) {
                for (u32 i = 0; i < 20; ++i) {
                    row[i].center.y += 0.01;
                    GIANT_CHECK(ropes.set_solid(200 + i, row[i]));
                }
            }
            ropes.step(1.0 / 60.0, {}, {});
            for (const RopeSolid& step : row) deep = std::max(deep, deepest(ropes, 1, step));
        }
        GIANT_CHECK(ropes.find(1)->solids() == k_max_line_solids && ropes.find(1)->touching() >= 4);
        GIANT_CHECK(deep < 0.011f); // (never deeper than the row rose in a step)
        out = ropes.find(1)->points();
    };
    std::vector<Vec3> first, second;
    lie(first);
    lie(second);
    GIANT_CHECK(first.size() == second.size());
    for (usize i = 0; i < first.size() && i < second.size(); ++i) GIANT_CHECK(first[i] == second[i]);
}

GIANT_TEST("rope solids: 32 chains among 2,000 boxes in a storm cost little, and one line minds only the nearest") {
    Ropes ropes;
    world::RopeSettings s;
    s.end = {8.0f, 0.0f, 0.0f};
    s.slack = 1.2f;
    s.thickness = 0.06f;
    for (u32 i = 0; i < 32; ++i) {
        world::Transform t;
        t.position = {0.0, 3.0, 2.0 * static_cast<double>(i)};
        world::RopeSettings each = s;
        each.hold_end = (i & 1u) == 0;
        ropes.set(i + 1, each, t);
    }
    // A town's worth of boxes: a grid of crates under and beside the ropes, some turned.
    u32 made = 0;
    for (u32 x = 0; x < 50; ++x) {
        for (u32 z = 0; z < 40; ++z) {
            RopeSolid box;
            box.center = {-4.0 + 0.4 * static_cast<double>(x), 0.2 + 0.05 * static_cast<double>((x * 7 + z * 3) % 9), -4.0 + 1.8 * static_cast<double>(z)};
            box.half = {0.18f, 0.2f, 0.5f};
            box.rotation = quat_from_axis_angle({0.0f, 1.0f, 0.0f}, 0.1f * static_cast<float>((x + z) % 7));
            made += ropes.set_solid(1000 + x * 40 + z, box) ? 1u : 0u;
        }
    }
    GIANT_CHECK(made == 2000);
    const Ropes::Ground flat = [](double, double) { return std::optional<double>(0.0); };
    WindState storm = blowing(25.0f);
    storm.gustiness = 1.0f;
    run(ropes, storm, 2.0f, &flat);
    const auto t0 = std::chrono::steady_clock::now();
    const int frames = 120;
    u32 touched = 0;
    for (int f = 0; f < frames; ++f) {
        if (f == 40) ropes.blast({4.0, 1.0, 30.0}, 30.0f, 3000.0f);
        ropes.step(1.0 / 60.0, storm, {}, &flat);
        touched = std::max(touched, ropes.stats().touching);
    }
    const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count() / frames;
    u32 most = 0;
    for (const auto& [id, line] : ropes.lines()) most = std::max(most, line.solids());
    std::printf("    32 chains among 2,000 boxes: %.3f ms a frame on one thread, %u points against boxes at most, a line minds %u at most\n", ms,
                touched, most);
    GIANT_CHECK(ropes.stats().resets == 0 && touched > 0 && most <= k_max_line_solids);
    for (const auto& [id, line] : ropes.lines()) {
        for (const Vec3& p : line.points()) GIANT_CHECK(finite(p));
    }
}

namespace {

// A hanging rope (3 m, from 5 m up, far from the origin) in a world where the camera sees everything.
struct Hung {
    Ropes ropes;
    world::Transform high;
    explicit Hung(float metres = 3.0f, RopeSettingsSim sim = {}) : ropes([&] {
        sim.distance = 1.0e6;
        return sim;
    }()) {
        world::RopeSettings s;
        s.end = {0.0f, -metres, 0.0f};
        s.hold_end = false;
        s.slack = 1.0f;
        s.thickness = 0.04f;
        high.position = {100.0, 5.0, 50.0};
        ropes.set(1, s, high);
    }
    const Ropes::Line& line() const { return *ropes.find(1); }
    float tip_x() const { return at(line(), static_cast<u32>(line().points().size() - 1), high).x - 100.0f; }
    float fastest(const std::vector<Vec3>& before) const {
        float most = 0.0f;
        for (usize i = 0; i < before.size(); ++i) most = std::max(most, length(line().points()[i] - before[i]));
        return most;
    }
};

} // namespace

GIANT_TEST("rope movers: a crate or a ball driven at a hanging rope carries it before it and passes under; it is not in them, nor stretched, however fast") {
    for (const bool round : {false, true}) {
        for (const float speed : {0.5f, 3.0f, 12.0f, 40.0f, 85.0f}) {
            for (const float tick : {1.0f / 60.0f, 1.0f / 240.0f, 1.0f / 20.0f}) {
                if (speed * tick > 0.95f * k_rope_body_leap) continue; // (further than that in a frame it is taken as set down anew)
                Hung h;
                run(h.ropes, {}, 20.0f);
                GIANT_CHECK(h.line().asleep());
                // It goes by under where the rope hangs from, its top above the rope's end (2 m up): the end is swept up and over it.
                RopeMover m;
                m.id = 9;
                m.solid.round = round;
                m.solid.half = round ? Vec3{0.4f, 0.4f, 0.4f} : Vec3{0.3f, 0.35f, 0.5f};
                m.solid.rotation = round ? Quat{} : quat_from_axis_angle({0.0f, 1.0f, 0.0f}, 0.4f);
                float deep = 0.0f, pushed = 0.0f, longest = 0.0f;
                bool woke_early = false, woke = false;
                const double from = -3.0, to = 4.0;
                for (double x = from; x < to; x += static_cast<double>(speed * tick)) {
                    m.solid.center = {100.0 + x, 2.2, 50.0};
                    GIANT_CHECK(h.ropes.set_movers({&m, 1}) == 0);
                    h.ropes.step(static_cast<double>(tick), {}, {});
                    // (Judged where the rope has had its step: on a frame too short for one it is where the last left it.)
                    if (h.ropes.stats().steps > 0) deep = std::max(deep, deepest(h.ropes, 1, m.solid));
                    pushed = std::max(pushed, h.tip_x());
                    longest = std::max(longest, measured(h.line()));
                    if (x < -1.0 && !h.line().asleep()) woke_early = true;
                    woke = woke || !h.line().asleep();
                }
                // It stops beyond: the rope swings back and comes to rest, the mover still given.
                for (int i = 0; i < 60 * 40; ++i) {
                    h.ropes.set_movers({&m, 1});
                    h.ropes.step(1.0 / 60.0, {}, {});
                    deep = std::max(deep, deepest(h.ropes, 1, m.solid));
                }
                std::printf("    %s at %5.1f m/s, frames of %.4f s: deepest %.4f m, the end carried %.2f m, at its longest %.3f m\n", round ? "ball" : "crate", static_cast<double>(speed),
                            static_cast<double>(tick), static_cast<double>(deep), static_cast<double>(pushed), static_cast<double>(longest));
                // (Faster than the rope can get out of its way, the rope's length has the last word: it is in it by centimetres for a step, never stretched.)
                GIANT_CHECK(deep < (speed <= 12.0f ? 0.005f : 0.08f) && longest < 3.0f * 1.05f && pushed > 0.5f && woke && !woke_early && h.line().asleep());
                GIANT_CHECK(h.ropes.stats().resets == 0 && h.ropes.stats().movers == 1 && std::fabs(h.tip_x()) < 0.05f);
            }
        }
    }
}

GIANT_TEST("rope movers: a rope lying on a crate rides on it as it is pushed and lifted; the crate gone, it wakes, falls and rests") {
    Hung h(4.0f);
    RopeMover crate;
    crate.id = 5;
    crate.solid.half = {1.0f, 0.25f, 1.0f};
    crate.solid.center = {100.0, 0.5, 50.0}; // under the rope's end (a metre up)
    float deep = 0.0f, longest = 0.0f;
    const auto frames = [&](int count, const Vec3& speed, bool given = true) {
        for (int i = 0; i < count; ++i) {
            crate.solid.center = crate.solid.center + DVec3{static_cast<double>(speed.x) / 60.0, static_cast<double>(speed.y) / 60.0, static_cast<double>(speed.z) / 60.0};
            if (given) h.ropes.set_movers({&crate, 1});
            h.ropes.step(1.0 / 60.0, {}, {});
            if (given) deep = std::max(deep, deepest(h.ropes, 1, crate.solid));
            longest = std::max(longest, measured(h.line()));
        }
    };
    frames(60 * 20, {});
    GIANT_CHECK(h.line().asleep() && h.line().touching() == 0);
    // Raised under it until its top is 2.5 m up: a metre and a half of the rope is gathered up and lies on it.
    frames(210, {0.0f, 0.5f, 0.0f});
    frames(60 * 30, {});
    const u32 last = static_cast<u32>(h.line().points().size() - 1);
    GIANT_CHECK(h.line().asleep() && h.line().touching() >= 6 && deep < 0.005f);
    GIANT_CHECK(std::fabs(at(h.line(), last, h.high).y - 2.52f) < 0.01f); // its end lies on the top
    // Pushed along at walking pace: what lies on it goes with it (its grip holds it), the sleeper woken.
    const float before = h.tip_x();
    frames(1, {0.5f, 0.0f, 0.0f});
    GIANT_CHECK(!h.line().asleep());
    frames(59, {0.5f, 0.0f, 0.0f});
    const float rode = h.tip_x() - before;
    // Lifted, and turned as it goes.
    for (int i = 0; i < 30; ++i) {
        crate.solid.rotation = quat_from_axis_angle({0.0f, 1.0f, 0.0f}, 0.02f * static_cast<float>(i + 1));
        frames(1, {0.0f, 1.0f, 0.0f});
    }
    const float lifted = at(h.line(), last, h.high).y;
    std::printf("    its end rode %.2f m of the crate's 0.50 m, and is %.2f m up on the crate lifted to 3.00 m; deepest %.4f m, at its longest %.3f m\n", static_cast<double>(rode),
                static_cast<double>(lifted), static_cast<double>(deep), static_cast<double>(longest));
    GIANT_CHECK(rode > 0.35f && lifted > 2.95f && deep < 0.005f && longest < 4.0f * 1.03f);
    // At rest on it again; then the crate is gone (no longer given): it wakes and hangs straight.
    frames(60 * 30, {});
    GIANT_CHECK(h.line().asleep() && deep < 0.005f);
    GIANT_CHECK(h.ropes.set_movers({}) == 0 && h.ropes.mover_count() == 0);
    frames(1, {}, false);
    GIANT_CHECK(!h.line().asleep());
    frames(60 * 40, {}, false);
    GIANT_CHECK(h.line().asleep() && std::fabs(h.tip_x()) < 0.05f && std::fabs(at(h.line(), last, h.high).y - 1.0f) < 0.02f && h.ropes.stats().resets == 0);
}

GIANT_TEST("rope movers: one set down over a rope (new, with no id, come by a leap) puts it out and does not throw it; bad ones and those past the most are left out; not given again, they stand") {
    // Three ways to be set down in a rope at once: each time it leaves by the nearest way, with no speed from it.
    for (int way = 0; way < 3; ++way) {
        Hung h;
        run(h.ropes, {}, 20.0f);
        RopeMover m;
        m.id = way == 1 ? 0u : 7u;
        m.solid.round = way != 2;
        m.solid.half = {0.4f, 0.4f, 0.4f};
        m.solid.center = {90.0, 3.5, 50.0};
        if (way == 2) { // (known, far off, for a while)
            for (int i = 0; i < 10; ++i) {
                h.ropes.set_movers({&m, 1});
                h.ropes.step(1.0 / 60.0, {}, {});
            }
            GIANT_CHECK(h.line().asleep());
        }
        m.solid.center = {100.1, 3.5, 50.0}; // the rope runs through it, a little off its middle
        float fastest = 0.0f, deep_late = 0.0f;
        for (int i = 0; i < 60 * 30; ++i) {
            const std::vector<Vec3> before = h.line().points();
            h.ropes.set_movers({&m, 1});
            h.ropes.step(1.0 / 60.0, {}, {});
            fastest = std::max(fastest, h.fastest(before));
            if (i >= 3) deep_late = std::max(deep_late, deepest(h.ropes, 1, m.solid));
        }
        std::printf("    set down over it (%s): its fastest point went %.3f m in a step; in it after three steps by %.4f m; asleep %d\n", way == 0 ? "new" : way == 1 ? "no id" : "by a leap",
                    static_cast<double>(fastest), static_cast<double>(deep_late), h.line().asleep() ? 1 : 0);
        // (Out by the nearest way: no further than across it, and no faster after.)
        GIANT_CHECK(fastest < 0.6f && deep_late < 0.005f && h.ropes.stats().resets == 0);
        // (With no id it is new each frame, and what touches it does not sleep: a mover is to have one.)
        GIANT_CHECK(h.line().asleep() == (way != 1));
    }
    // Bad numbers and those past the most are left out, the rest kept.
    {
        Hung h;
        std::vector<RopeMover> many(k_max_rope_movers + 8);
        for (usize k = 0; k < many.size(); ++k) {
            many[k].id = 1000 + k;
            many[k].solid.center = {200.0 + static_cast<double>(k), 0.0, 0.0};
        }
        many[3].solid.center.x = std::numeric_limits<double>::quiet_NaN();
        many[4].solid.half.y = std::numeric_limits<float>::infinity();
        many[5].solid.rotation = Quat{0.0f, 0.0f, 0.0f, 0.0f};
        many[6].solid.half = {2.0e6f, 1.0f, 1.0f};
        many[7].solid.half = {-0.5f, 0.5f, -0.5f}; // (taken as its size)
        GIANT_CHECK(h.ropes.set_movers(many) == 4 + 4 && h.ropes.mover_count() == k_max_rope_movers && h.ropes.stats().movers == k_max_rope_movers);
        run(h.ropes, {}, 1.0f);
        GIANT_CHECK(h.ropes.stats().resets == 0);
    }
    // Given once and not again, it stands where it was: a rope blown against it stays out of it. A line minds
    // no more than k_max_line_movers of them, the nearest: the wall is given last, with the highest id.
    {
        Hung h;
        std::vector<RopeMover> wall(k_max_line_movers + 20);
        for (usize k = 0; k < wall.size(); ++k) {
            wall[k].id = 1 + k;
            wall[k].solid.half = {0.05f, 0.05f, 0.05f};
            wall[k].solid.center = {100.0 + 0.5 * static_cast<double>(k % 4) - 0.75, 6.5, 50.0}; // (near it, out of its way)
        }
        wall.back().solid.half = {2.0f, 2.5f, 0.1f};
        wall.back().solid.center = {100.0, 3.5, 50.6}; // a wall downwind of it, higher than it hangs from
        GIANT_CHECK(h.ropes.set_movers(wall) == 0);
        float deep = 0.0f;
        for (int i = 0; i < 60 * 20; ++i) {
            h.ropes.step(1.0 / 60.0, blowing(25.0f), {});
            deep = std::max(deep, deepest(h.ropes, 1, wall[0].solid));
        }
        const float blown = at(h.line(), static_cast<u32>(h.line().points().size() - 1), h.high).z - 50.0f;
        std::printf("    blown at a wall given once: its end is %.2f m downwind (the wall's face at 0.50 m), deepest %.4f m, %u against it\n", static_cast<double>(blown), static_cast<double>(deep),
                    h.line().touching());
        GIANT_CHECK(deep < 0.005f && blown > 0.3f && blown < 0.5f && h.line().touching() > 0 && h.ropes.mover_count() == wall.size());
    }
}

GIANT_TEST("rope movers: a crate or a ball driven through the middle of a line strung between posts, slack or all but taut: it is carried, lets the mover by and is never in it; not stretched, not thrown, at rest after") {
    for (const float slack : {1.3f, 1.02f}) {
        for (const bool round : {false, true}) {
            for (const float speed : {1.0f, 6.0f, 15.0f, 40.0f}) {
                RopeSettingsSim sim;
                sim.distance = 1.0e6;
                Ropes ropes(sim);
                world::RopeSettings s;
                s.end = {4.0f, 0.0f, 0.0f};
                s.slack = slack;
                s.thickness = 0.04f;
                world::Transform post;
                post.position = {100.0, 3.0, 50.0};
                ropes.set(1, s, post);
                run(ropes, {}, 40.0f);
                const Ropes::Line& line = *ropes.find(1);
                GIANT_CHECK(line.asleep());
                const u32 mid = static_cast<u32>(line.points().size() / 2);
                const float low = at(line, mid, post).y;
                // Across the line (along z), at the height its middle hangs at.
                RopeMover m;
                m.id = 3;
                m.solid.round = round;
                m.solid.half = round ? Vec3{0.35f, 0.35f, 0.35f} : Vec3{0.4f, 0.3f, 0.3f};
                float deep = 0.0f, piece = 0.0f, whole = 0.0f, fastest = 0.0f, carried = 0.0f;
                u32 touched = 0, in_it_for = 0, in_it_most = 0;
                const auto look = [&](const std::vector<Vec3>& before) {
                    const float d = deepest(ropes, 1, m.solid);
                    deep = std::max(deep, d);
                    in_it_for = d > 0.01f ? in_it_for + 1 : 0;
                    in_it_most = std::max(in_it_most, in_it_for);
                    touched += line.touching() > 0 ? 1u : 0u;
                    whole = std::max(whole, measured(line) / line.metres());
                    for (u32 i = 0; i + 1 < line.points().size(); ++i) piece = std::max(piece, length(line.points()[i + 1] - line.points()[i]) / line.spacing());
                    for (usize i = 0; i < before.size(); ++i) fastest = std::max(fastest, length(line.points()[i] - before[i]));
                    carried = std::max(carried, at(line, mid, post).z - 50.0f);
                };
                for (double z = -3.0; z < 6.0; z += static_cast<double>(speed) / 60.0) {
                    m.solid.center = {102.0, static_cast<double>(low), 50.0 + z};
                    const std::vector<Vec3> before = line.points();
                    GIANT_CHECK(ropes.set_movers({&m, 1}) == 0);
                    ropes.step(1.0 / 60.0, {}, {});
                    look(before);
                }
                for (int i = 0; i < 60 * 60; ++i) {
                    const std::vector<Vec3> before = line.points();
                    ropes.set_movers({&m, 1});
                    ropes.step(1.0 / 60.0, {}, {});
                    look(before);
                }
                std::printf("    slack %.2f, %s at %4.1f m/s: touched in %u steps, carried %.2f m; deepest %.4f m (over 1 cm for %u steps running); longest %.3f, a piece %.3f; fastest point %.3f m a step (the mover %.3f)\n",
                            static_cast<double>(slack), round ? "ball" : "crate", static_cast<double>(speed), touched, static_cast<double>(carried), static_cast<double>(deep), in_it_most,
                            static_cast<double>(whole), static_cast<double>(piece), static_cast<double>(fastest), static_cast<double>(speed) / 60.0);
                GIANT_CHECK(touched > 0 && carried > 0.1f && line.asleep() && ropes.stats().resets == 0);
                // Not stretched: no piece over the quarter the length's last word leaves, the whole within 3%.
                GIANT_CHECK(piece < 1.26f && whole < 1.03f);
                // Not thrown: no point faster than the mover and the pieces' pull (three pieces a step at most).
                GIANT_CHECK(fastest < 1.5f * speed / 60.0f + 0.1f);
                // It gives way over or under the mover and is never in it, at any of these speeds.
                GIANT_CHECK(deep < 0.005f && in_it_most == 0);
                // At rest it is out of it and back where it hung.
                GIANT_CHECK(deepest(ropes, 1, m.solid) < 0.005f && std::fabs(at(line, mid, post).y - low) < 0.05f && std::fabs(at(line, mid, post).z - 50.0f) < 0.05f);
            }
        }
    }
}

GIANT_TEST("rope movers: a bar spinning in place through a hanging rope bats it aside and is not in it; one driven by at the rope's middle bends it round") {
    // A bar 4 m long turning about its middle, the rope hanging 1.5 m out along it: its tip goes up to 2 m a frame
    // while its middle stands (a leap is told by the middle alone).
    for (const float spin : {1.0f, 5.0f, 20.0f, 60.0f}) {
        Hung h;
        run(h.ropes, {}, 20.0f);
        RopeMover bar;
        bar.id = 11;
        bar.solid.half = {2.0f, 0.1f, 0.1f};
        bar.solid.center = {101.5, 3.5, 50.0};
        float deep = 0.0f, piece = 0.0f, fastest = 0.0f, turned = 1.2f;
        u32 touched = 0;
        for (int i = 0; i < 60 * 8; ++i) {
            turned += spin / 60.0f;
            bar.solid.rotation = quat_from_axis_angle({0.0f, 1.0f, 0.0f}, turned);
            const std::vector<Vec3> before = h.line().points();
            h.ropes.set_movers({&bar, 1});
            h.ropes.step(1.0 / 60.0, {}, {});
            deep = std::max(deep, deepest(h.ropes, 1, bar.solid));
            touched += h.line().touching() > 0 ? 1u : 0u;
            fastest = std::max(fastest, h.fastest(before));
            for (u32 p = 0; p + 1 < h.line().points().size(); ++p) piece = std::max(piece, length(h.line().points()[p + 1] - h.line().points()[p]) / h.line().spacing());
        }
        // It stops across the rope's place or clear of it: the rope rests, out of it.
        bar.solid.rotation = quat_from_axis_angle({0.0f, 1.0f, 0.0f}, 1.2f);
        for (int i = 0; i < 60 * 40; ++i) {
            h.ropes.set_movers({&bar, 1});
            h.ropes.step(1.0 / 60.0, {}, {});
        }
        std::printf("    bar at %4.1f rad/s (its skin at the rope %.2f m a step): touched in %u steps; deepest %.4f m; a piece at its longest %.3f; fastest point %.3f m a step\n", static_cast<double>(spin),
                    static_cast<double>(spin) * 1.5 / 60.0, touched, static_cast<double>(deep), static_cast<double>(piece), static_cast<double>(fastest));
        GIANT_CHECK(touched > 0 && piece < 1.26f && h.ropes.stats().resets == 0 && h.line().asleep() && deepest(h.ropes, 1, bar.solid) < 0.005f);
        // (Slow, it is never in it. Faster, the rope wound on it is drawn tight and its length has the last
        // word: in it by less than the bar is thick. It is batted little faster than the bar's skin goes
        // there (the rope wound round it comes off with a flick: a third of a metre a step at most beyond that).)
        GIANT_CHECK(deep < (spin <= 1.0f ? 0.005f : 0.1f) && fastest < 1.2f * spin * 1.5f / 60.0f + 0.3f);
    }
    // Driven by at the height of the rope's middle (2 m of it hang below): the rope bends round it and slides off.
    for (const float speed : {1.0f, 6.0f, 15.0f}) {
        Hung h;
        run(h.ropes, {}, 20.0f);
        RopeMover m;
        m.id = 12;
        m.solid.half = {0.3f, 0.3f, 0.6f};
        float deep = 0.0f, piece = 0.0f;
        u32 touched = 0;
        for (double x = -3.0; x < 5.0; x += static_cast<double>(speed) / 60.0) {
            m.solid.center = {100.0 + x, 4.0, 50.0};
            h.ropes.set_movers({&m, 1});
            h.ropes.step(1.0 / 60.0, {}, {});
            deep = std::max(deep, deepest(h.ropes, 1, m.solid));
            touched += h.line().touching() > 0 ? 1u : 0u;
            for (u32 p = 0; p + 1 < h.line().points().size(); ++p) piece = std::max(piece, length(h.line().points()[p + 1] - h.line().points()[p]) / h.line().spacing());
        }
        for (int i = 0; i < 60 * 40; ++i) {
            h.ropes.set_movers({&m, 1});
            h.ropes.step(1.0 / 60.0, {}, {});
        }
        std::printf("    crate by at the rope's middle at %4.1f m/s: touched in %u steps; deepest %.4f m; a piece at its longest %.3f; its end %.3f m off at rest\n", static_cast<double>(speed), touched,
                    static_cast<double>(deep), static_cast<double>(piece), static_cast<double>(h.tip_x()));
        GIANT_CHECK(touched > 0 && piece < 1.26f && h.ropes.stats().resets == 0 && h.line().asleep() && deepest(h.ropes, 1, m.solid) < 0.005f);
        GIANT_CHECK(deep < 0.3f);
    }
}

GIANT_TEST("rope movers stress: crates and balls thrown about a yard of hanging and strung ropes, at 60 and 144 frames a second; none stays in one, none is stretched, none breaks, all rest after") {
    std::vector<u32> seeds = {90210u, 7u, 19u, 12345u, 3u, 4u};
#ifndef NDEBUG
    seeds.resize(1);
#endif
    if (const std::string asked = environment_path("GIANT_ROPE_SEED").string(); !asked.empty()) seeds.assign(1, static_cast<u32>(std::atoll(asked.c_str())));
    // Looks (a line at a frame its step was taken in) by how deep its deepest point was in a mover, by kind of line.
    struct Tally {
        u64 looks = 0, touched = 0, at_hold = 0, taut = 0, over_1cm = 0, over_5cm = 0, over_20cm = 0;
        u64 hold_over_1cm = 0, taut_over_20cm = 0, least_touched = ~u64{0}, seed_touched = 0;
        u32 longest_run = 0;                  // most looks running one line had a point over 1 cm in a mover
        float deepest = 0.0f, longest = 0.0f; // (longest: of its rest length)
        float taut_deepest = 0.0f, longest_piece = 0.0f; // (longest piece: of the pieces' rest length)
    };
    Tally hung, strung;
    double worst_ms = 0.0, all_ms = 0.0;
    u64 frames_timed = 0;
    for (const u32 first_seed : seeds) {
        u32 seed = first_seed;
        const auto rnd = [&](float lo, float hi) {
            seed = seed * 1664525u + 1013904223u;
            return lo + (hi - lo) * (static_cast<float>(seed >> 8) / 16777216.0f);
        };
        RopeSettingsSim sim;
        sim.distance = 1.0e6;
        Ropes ropes(sim);
        const Ropes::Ground ground = [](double, double) { return std::optional<double>(0.0); };
        // Four rows of six: hanging ropes (3 m, from 4 m up) and lines strung between posts (4 m apart, 2.5 m up, a third longer).
        constexpr u32 k_lines = 24;
        std::vector<world::Transform> places(k_lines);
        for (u32 i = 0; i < k_lines; ++i) {
            world::RopeSettings s;
            const bool hangs = (i & 1u) == 0;
            s.thickness = rnd(0.02f, 0.06f);
            if (hangs) {
                s.end = {0.0f, -3.0f, 0.0f};
                s.hold_end = false;
                s.slack = 1.0f;
            } else {
                s.end = {4.0f, 0.0f, 0.0f};
                s.slack = 1.3f;
            }
            places[i].position = {200.0 + 5.0 * static_cast<double>(i % 6) + (hangs ? 2.0 : 0.0), hangs ? 4.0 : 2.5, 100.0 + 5.0 * static_cast<double>(i / 6)};
            places[i].rotation = quat_from_axis_angle({0.0f, 1.0f, 0.0f}, hangs ? 0.0f : rnd(-0.6f, 0.6f));
            ropes.set(1 + i, s, places[i]);
        }
        // Sixty crates and balls that fly about the yard, bounce off its bounds and the ground, and spin.
        struct Thrown {
            RopeMover mover;
            Vec3 speed{}, axis{0.0f, 1.0f, 0.0f};
            float spin = 0.0f, turned = 0.0f;
        };
        std::vector<Thrown> thrown(60);
        std::vector<RopeMover> given(thrown.size());
        for (usize k = 0; k < thrown.size(); ++k) {
            Thrown& t = thrown[k];
            t.mover.id = 100 + k;
            t.mover.solid.round = (k % 3) == 0;
            const float size = rnd(0.1f, 0.6f);
            t.mover.solid.half = t.mover.solid.round ? Vec3{size, size, size} : Vec3{size, rnd(0.1f, 0.6f), rnd(0.1f, 0.6f)};
            t.mover.solid.center = {200.0 + static_cast<double>(rnd(-3.0f, 30.0f)), static_cast<double>(rnd(1.0f, 5.0f)), 100.0 + static_cast<double>(rnd(-3.0f, 18.0f))};
            const float pace = k % 5 == 0 ? rnd(8.0f, 15.0f) : rnd(0.5f, 6.0f);
            Vec3 way{rnd(-1.0f, 1.0f), rnd(-0.5f, 0.5f), rnd(-1.0f, 1.0f)};
            t.speed = way * (pace / std::max(length(way), 0.01f));
            Vec3 axis{rnd(-1.0f, 1.0f), rnd(-1.0f, 1.0f), rnd(-1.0f, 1.0f)};
            t.axis = axis * (1.0f / std::max(length(axis), 0.01f));
            t.spin = rnd(-3.0f, 3.0f);
        }
        const auto fly = [&](float dt) {
            for (usize k = 0; k < thrown.size(); ++k) {
                Thrown& t = thrown[k];
                RopeSolid& s = t.mover.solid;
                s.center = s.center + DVec3{static_cast<double>(t.speed.x * dt), static_cast<double>(t.speed.y * dt), static_cast<double>(t.speed.z * dt)};
                const float reach = s.round ? s.half.x : length(s.half);
                if ((s.center.x < 197.0 && t.speed.x < 0.0f) || (s.center.x > 230.0 && t.speed.x > 0.0f)) t.speed.x = -t.speed.x;
                if ((s.center.z < 97.0 && t.speed.z < 0.0f) || (s.center.z > 118.0 && t.speed.z > 0.0f)) t.speed.z = -t.speed.z;
                if ((s.center.y < static_cast<double>(reach) && t.speed.y < 0.0f) || (s.center.y > 5.5 && t.speed.y > 0.0f)) t.speed.y = -t.speed.y;
                t.turned += t.spin * dt;
                if (!s.round) s.rotation = quat_from_axis_angle(t.axis, t.turned);
                given[k] = t.mover;
            }
        };
        std::vector<std::vector<u32>> caught(k_lines, std::vector<u32>(thrown.size(), 0u)); // looks left in which a line is caught on a mover
        std::vector<u32> run(k_lines, 0u);
        const auto look = [&](bool judged) {
            for (u32 i = 0; i < k_lines; ++i) {
                if (judged) {
                    for (u32& left : caught[i]) left -= left > 0 ? 1u : 0u;
                }
                const Ropes::Line& line = *ropes.find(1 + i);
                Tally& tally = (i & 1u) == 0 ? hung : strung;
                tally.longest = std::max(tally.longest, measured(line) / line.metres());
                for (u32 p = 0; p + 1 < line.points().size(); ++p) tally.longest_piece = std::max(tally.longest_piece, length(line.points()[p + 1] - line.points()[p]) / line.spacing());
                if (!judged) continue;
                float deep = 0.0f, hold_deep = 0.0f, taut_deep = 0.0f;
                bool at_hold = false, taut = false, touched = false;
                const float half = 0.5f * line.settings().thickness;
                const u32 last_point = static_cast<u32>(line.points().size() - 1);
                for (u32 p = 0; p < line.points().size(); ++p) {
                    const Vec3 w = at(line, p, places[i]);
                    for (const RopeMover& m : given) {
                        const Vec3 c{static_cast<float>(m.solid.center.x), static_cast<float>(m.solid.center.y), static_cast<float>(m.solid.center.z)};
                        const float reach = m.solid.round ? m.solid.half.x : length(m.solid.half);
                        if (length_squared(w - c) > (reach + 0.1f) * (reach + 0.1f)) continue;
                        // (The rope's own thickness counted: in the solid grown by half of it.)
                        RopeSolid grown = m.solid;
                        grown.half = grown.half + Vec3{half, half, half};
                        // (One that a held end of the line is in, a nail in the air it flies through: the rope by the
                        // nail cannot be out of it. And for half a second after: it flew through the nail, the rope
                        // is hung over it or run through it, and must come through it to be free. Only the rope
                        // that near the nail, by the mover's width and a piece; counted apart.)
                        const bool holds_first = inside(grown, at(line, 0, places[i])) > 0.0f;
                        const bool holds_last = line.held(last_point) && inside(grown, at(line, last_point, places[i])) > 0.0f;
                        u32& caught_left = caught[i][static_cast<usize>(&m - given.data())];
                        if (holds_first) caught_left = 30u | (caught_left & 0x200u) | 0x100u; // (bit 8: at the first end; bit 9: at the last)
                        if (holds_last) caught_left = 30u | (caught_left & 0x100u) | 0x200u;
                        float in_it = inside(grown, w);
                        RopeSolid by_it = grown;
                        by_it.half = by_it.half + Vec3{0.01f, 0.01f, 0.01f};
                        if ((caught_left & 0xffu) > 0) {
                            const float by_nail = 2.0f * reach + line.spacing();
                            const bool near_first = (caught_left & 0x100u) != 0 && line.spacing() * static_cast<float>(p) <= by_nail;
                            const bool near_last = (caught_left & 0x200u) != 0 && line.spacing() * static_cast<float>(last_point - p) <= by_nail;
                            if (near_first || near_last) {
                                at_hold = true;
                                hold_deep = std::max(hold_deep, in_it);
                                continue;
                            }
                        }
                        touched = touched || inside(by_it, w) > 0.0f;
                        // (Or drawn straight from a held end to there: with no rope left to go round it by, its
                        // length has the last word and it is taken through. Counted apart.)
                        if (in_it > 0.01f) {
                            // (Where it would be out of it by the nearest way.)
                            const Vec3 c2{static_cast<float>(grown.center.x), static_cast<float>(grown.center.y), static_cast<float>(grown.center.z)};
                            Vec3 out_at = w;
                            if (grown.round) {
                                const Vec3 d = w - c2;
                                out_at = c2 + d * (grown.half.x / std::max(length(d), 1e-6f));
                            } else {
                                Vec3 q = rotate(conjugate(grown.rotation), w - c2);
                                const float gap[3] = {grown.half.x - std::fabs(q.x), grown.half.y - std::fabs(q.y), grown.half.z - std::fabs(q.z)};
                                if (gap[0] <= gap[1] && gap[0] <= gap[2]) q.x = q.x < 0.0f ? -grown.half.x : grown.half.x;
                                else if (gap[1] <= gap[2]) q.y = q.y < 0.0f ? -grown.half.y : grown.half.y;
                                else q.z = q.z < 0.0f ? -grown.half.z : grown.half.z;
                                out_at = c2 + rotate(grown.rotation, q);
                            }
                            // (Held at both ends: by way of there the line would be all but its whole length. With
                            // a free end: drawn out straight from its nail and well off the plumb, as a rope only
                            // carried along is; one that hangs as it hung and has a mover in it is not excused.)
                            const Vec3 first_at = at(line, 0, places[i]);
                            const float from_first = length(out_at - first_at), rope_first = line.spacing() * static_cast<float>(p);
                            const float from_last = length(out_at - at(line, last_point, places[i]));
                            const float aside = std::sqrt((out_at.x - first_at.x) * (out_at.x - first_at.x) + (out_at.z - first_at.z) * (out_at.z - first_at.z));
                            if (line.held(last_point) ? from_first + from_last > 0.95f * line.metres() : (from_first > 0.95f * rope_first && aside > 0.35f * rope_first)) {
                                taut = true;
                                taut_deep = std::max(taut_deep, in_it);
                                in_it = 0.0f;
                            }
                        }
                        deep = std::max(deep, in_it);
                    }
                }
                ++tally.looks;
                tally.at_hold += at_hold ? 1u : 0u;
                tally.taut += taut ? 1u : 0u;
                tally.touched += touched ? 1u : 0u;
                tally.seed_touched += touched ? 1u : 0u;
                tally.hold_over_1cm += hold_deep > 0.01f ? 1u : 0u;
                tally.taut_over_20cm += taut_deep > 0.2f ? 1u : 0u;
                tally.taut_deepest = std::max(tally.taut_deepest, taut_deep);
                run[i] = deep > 0.01f ? run[i] + 1 : 0;
                tally.longest_run = std::max(tally.longest_run, run[i]);
                tally.over_1cm += deep > 0.01f ? 1u : 0u;
                tally.over_5cm += deep > 0.05f ? 1u : 0u;
                tally.over_20cm += deep > 0.2f ? 1u : 0u;
                tally.deepest = std::max(tally.deepest, deep);
            }
        };
        // Ten seconds at 60 frames a second, ten at 144 (frames with no step between), then three of long frames (20 a second).
        for (const float tick : {1.0f / 60.0f, 1.0f / 144.0f, 1.0f / 20.0f}) {
            for (float t = 0.0f; t < (tick > 0.04f ? 3.0f : 10.0f); t += tick) {
                fly(tick);
                GIANT_CHECK(ropes.set_movers(given) == 0);
                const auto began = std::chrono::steady_clock::now();
                ropes.step(static_cast<double>(tick), {}, {}, &ground);
                const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - began).count();
                worst_ms = std::max(worst_ms, ms);
                all_ms += ms;
                ++frames_timed;
                look(ropes.stats().steps > 0);
            }
        }
        GIANT_CHECK(ropes.stats().resets == 0 && ropes.stats().movers == thrown.size());
        for (Tally* t : {&hung, &strung}) t->least_touched = std::min(t->least_touched, t->seed_touched), t->seed_touched = 0;
        // They stop where they are (still given each frame): every line comes to rest, out of all of them.
        Tally hung_rest, strung_rest;
        for (int i = 0; i < 60 * 60; ++i) {
            ropes.set_movers(given);
            ropes.step(1.0 / 60.0, {}, {}, &ground);
        }
        std::swap(hung, hung_rest);
        std::swap(strung, strung_rest);
        look(true);
        u32 asleep = 0;
        for (u32 i = 0; i < k_lines; ++i) asleep += ropes.find(1 + i)->asleep() ? 1u : 0u;
        std::printf("    seed %u: stopped, %u of %u lines rest; deepest in a stopped mover %.4f m (hung) %.4f m (strung); at their longest %.3f, %.3f of their length\n", first_seed, asleep, k_lines,
                    static_cast<double>(hung.deepest), static_cast<double>(strung.deepest), static_cast<double>(hung.longest), static_cast<double>(strung.longest));
        GIANT_CHECK(asleep == k_lines && hung.deepest < 0.005f && strung.deepest < 0.005f && hung.longest < 1.03f && strung.longest < 1.03f && ropes.stats().resets == 0);
        std::swap(hung, hung_rest);
        std::swap(strung, strung_rest);
        // And taken away: all wake that lay on one, and rest again.
        ropes.set_movers({});
        for (int i = 0; i < 60 * 60; ++i) ropes.step(1.0 / 60.0, {}, {}, &ground);
        asleep = 0;
        for (u32 i = 0; i < k_lines; ++i) asleep += ropes.find(1 + i)->asleep() ? 1u : 0u;
        GIANT_CHECK(asleep == k_lines && ropes.stats().resets == 0);
        for (u32 i = 0; i < k_lines; i += 2) { // (the hanging ones: straight down again)
            const Ropes::Line& line = *ropes.find(1 + i);
            const Vec3 end = at(line, static_cast<u32>(line.points().size() - 1), places[i]);
            GIANT_CHECK(std::fabs(end.x - static_cast<float>(places[i].position.x)) < 0.1f && std::fabs(end.z - static_cast<float>(places[i].position.z)) < 0.1f && end.y < 1.1f);
        }
    }
    const auto say = [](const char* name, const Tally& t) {
        std::printf("    %s: %llu looks, %llu touching (%llu at least a yard), %llu at a hold (%llu over 1 cm by it), %llu taut (deepest %.3f m, %llu over 20 cm); deepest point over 1 cm in %llu, over 5 cm in %llu, over 20 cm in %llu (deepest %.3f m), %u looks running at most; at its longest %.3f of its length, a piece %.3f\n", name,
                    static_cast<unsigned long long>(t.looks), static_cast<unsigned long long>(t.touched), static_cast<unsigned long long>(t.least_touched), static_cast<unsigned long long>(t.at_hold), static_cast<unsigned long long>(t.hold_over_1cm), static_cast<unsigned long long>(t.taut),
                    static_cast<double>(t.taut_deepest), static_cast<unsigned long long>(t.taut_over_20cm), static_cast<unsigned long long>(t.over_1cm), static_cast<unsigned long long>(t.over_5cm),
                    static_cast<unsigned long long>(t.over_20cm), static_cast<double>(t.deepest), t.longest_run, static_cast<double>(t.longest), static_cast<double>(t.longest_piece));
    };
    say("hanging ropes", hung);
    say("strung lines", strung);
    // What is left: a rope drawn fast over a mover's edge cuts the corner for a few frames (its length has the
    // last word). Seldom, by centimetres, and never by much.
    for (const Tally* t : {&hung, &strung}) {
        GIANT_CHECK(t->least_touched >= 300 && t->over_1cm * 20 <= t->touched && t->over_5cm * 60 <= t->touched && t->longest_run <= 20);
        GIANT_CHECK(t->over_20cm == 0 && t->deepest < 0.2f && t->taut_over_20cm == 0 && t->longest < 1.03f && t->longest_piece < 1.26f);
    }
    std::printf("    a frame of 24 lines among 60 movers: %.3f ms on average, %.3f ms at worst\n", all_ms / static_cast<double>(std::max<u64>(frames_timed, 1)), worst_ms);
}
GIANT_TEST("rope: one with no solid near leans in a storm and is thrown by a blast and a push as it ever was; beside a wall it is thrown too, and rests") {
    // (The rule that a line's length pass adds no speed is for long lines, from 24 points: this one has 21.
    // The bars: a tenth either side of what was measured before there was such a rule, which is what is
    // measured now.)
    for (const bool walled : {false, true}) {
        RopeSolid wall; // (behind it, out of its way: not touched)
        wall.half = {0.1f, 2.0f, 2.0f};
        wall.center = {99.5, 3.5, 50.0};
        // A storm across it: it leans, and hangs again after.
        {
            Hung h;
            if (walled) GIANT_CHECK(h.ropes.set_solid(9, wall));
            run(h.ropes, blowing(25.0f), 10.0f);
            const u32 last = static_cast<u32>(h.line().points().size() - 1);
            float lean = 0.0f;
            for (int i = 0; i < 60; ++i) {
                h.ropes.step(1.0 / 60.0, blowing(25.0f), {});
                lean += (at(h.line(), last, h.high).z - 50.0f) / 60.0f;
            }
            std::printf("    %s: in a storm of 25 m/s its end leans %.3f m\n", walled ? "by a wall" : "free", static_cast<double>(lean));
            GIANT_CHECK(walled ? lean > 1.0f && lean < 2.6f : lean > 1.16f && lean < 1.42f);
            run(h.ropes, {}, 60.0f);
            GIANT_CHECK(h.line().asleep() && std::fabs(at(h.line(), last, h.high).z - 50.0f) < 0.05f && h.ropes.stats().resets == 0);
        }
        // A blast beside it, and a push: thrown as far.
        for (const bool blast : {true, false}) {
            Hung h;
            if (walled) GIANT_CHECK(h.ropes.set_solid(9, wall));
            run(h.ropes, {}, 20.0f);
            if (blast) h.ropes.blast({99.0, 3.0, 50.0}, 4.0f, 50.0f);
            else h.ropes.push({100.0, 3.0, 50.0}, 2.0f, {3.0f, 0.0f, 0.0f});
            float thrown = 0.0f;
            for (int i = 0; i < 120; ++i) {
                h.ropes.step(1.0 / 60.0, {}, {});
                thrown = std::max(thrown, h.tip_x());
            }
            std::printf("    %s, %s: its end thrown %.3f m\n", walled ? "by a wall" : "free", blast ? "a blast" : "a push", static_cast<double>(thrown));
            if (!walled) GIANT_CHECK(blast ? thrown > 2.24f && thrown < 2.74f : thrown > 1.5f && thrown < 1.84f);
            else GIANT_CHECK(thrown > (blast ? 1.9f : 1.5f));
            run(h.ropes, {}, 120.0f);
            // (The blast by the wall throws it up over the wall's top, half a metre off: it comes to lie over it.)
            GIANT_CHECK(h.line().asleep() && h.ropes.stats().resets == 0 && (walled ? deepest(h.ropes, 1, wall) < 0.002f : std::fabs(h.tip_x()) < 0.05f));
            if (walled && !blast) GIANT_CHECK(std::fabs(h.tip_x()) < 0.05f);
        }
    }
}

GIANT_TEST("rope: longer ropes, where the length pass adds less speed to the line and then none (26, 31 and 41 points), are still thrown by a blast and a push, lean in a storm, and rest") {
    for (const float metres : {3.75f, 4.5f, 6.0f}) {
        float lean = 0.0f, thrown[2] = {0.0f, 0.0f};
        {
            Hung h(metres);
            run(h.ropes, blowing(25.0f), 10.0f);
            const u32 last = static_cast<u32>(h.line().points().size() - 1);
            for (int i = 0; i < 60; ++i) {
                h.ropes.step(1.0 / 60.0, blowing(25.0f), {});
                lean += (at(h.line(), last, h.high).z - 50.0f) / 60.0f;
            }
            run(h.ropes, {}, 120.0f);
            GIANT_CHECK(h.line().asleep() && std::fabs(at(h.line(), last, h.high).z - 50.0f) < 0.05f && h.ropes.stats().resets == 0);
        }
        for (const int blast : {1, 0}) {
            Hung h(metres);
            run(h.ropes, {}, 30.0f);
            if (blast != 0) h.ropes.blast({99.0, 3.0, 50.0}, 4.0f, 50.0f);
            else h.ropes.push({100.0, 3.0, 50.0}, 2.0f, {3.0f, 0.0f, 0.0f});
            for (int i = 0; i < 180; ++i) {
                h.ropes.step(1.0 / 60.0, {}, {});
                thrown[blast] = std::max(thrown[blast], h.tip_x());
            }
            run(h.ropes, {}, 120.0f);
            GIANT_CHECK(h.line().asleep() && std::fabs(h.tip_x()) < 0.05f && h.ropes.stats().resets == 0 && measured(h.line()) < metres * 1.02f);
        }
        std::printf("    %.2f m (%zu points): its end leans %.2f m in a storm of 25 m/s, is thrown %.2f m by a blast and %.2f m by a push\n", static_cast<double>(metres), Hung(metres).line().points().size(),
                    static_cast<double>(lean), static_cast<double>(thrown[1]), static_cast<double>(thrown[0]));
        // (Bars: five sixths of what is measured. With no point allowed more speed than it had, as the rule first
        // was, a push at its middle moved the end of the 6 m one 2 cm: the line as a whole it is.)
        const int which = metres < 4.0f ? 0 : metres < 5.0f ? 1 : 2;
        const float least_lean[3] = {1.2f, 2.5f, 3.3f}, least_blast[3] = {2.1f, 2.7f, 3.8f}, least_push[3] = {1.5f, 0.95f, 0.75f};
        GIANT_CHECK(lean > least_lean[which] && thrown[1] > least_blast[which] && thrown[0] > least_push[which]);
    }
}

GIANT_TEST("rope solids: a long rope hanging against a ball is not thrown about by its own length: it calms and comes to rest") {
    // (The pass that puts a line's length right from its held end moved the whole tail below a ball each step,
    // and that was speed to it: a rope over 5 m long thrashed at up to 30 m/s for good.)
    for (const float metres : {5.0f, 6.0f, 7.9f}) {
        for (const float off : {0.1f, 0.25f, 0.38f}) {
            for (const bool late : {false, true}) {
                Hung h(metres);
                RopeSolid solid;
                solid.round = true;
                solid.half = {0.4f, 0.4f, 0.4f};
                solid.center = {100.0 + static_cast<double>(off), 3.0, 50.0};
                if (late) run(h.ropes, {}, 60.0f);
                GIANT_CHECK(h.ropes.set_solid(9, solid));
                float early = 0.0f, later = 0.0f;
                for (int i = 0; i < 9000; ++i) {
                    const std::vector<Vec3> before = h.line().points();
                    h.ropes.step(1.0 / 60.0, {}, {});
                    if (i >= 1200 && i < 3600) early = std::max(early, h.fastest(before));
                    if (i >= 8400) later = std::max(later, h.fastest(before));
                }
                std::printf("    %.1f m, the ball %.2f m aside, %s: fastest point from 20 s to 60 s %.3f m a step, in the last 10 s of 150 %.4f; asleep %d\n", static_cast<double>(metres),
                            static_cast<double>(off), late ? "set once it hung at rest" : "there from the start", static_cast<double>(early), static_cast<double>(later), h.line().asleep() ? 1 : 0);
                GIANT_CHECK(early < 0.1f && later < 0.001f && h.line().asleep() && deepest(h.ropes, 1, solid) < 0.002f && h.ropes.stats().resets == 0);
            }
        }
    }
}

namespace {

// (A test each, so a slow checked build runs them side by side: the same at sixty frames a second, at a hundred
// and forty-four, and over a round roof, a ball on the shed.)
void lies_on_a_roof_nudged(int kind) {
    // A shed with two slabs leaning together over it, a line held either side of the ridge lying over them.
    // (A long shed: nudged along the ridge a hundred times, the line does not slide off its gable end and
    // swing into the open attic under the slabs.)
    RopeSolid shed;
    shed.center = {0.0, 1.25, 0.0};
    shed.half = {5.0f, 1.25f, 1.5f};
    RopeSolid near_slab, far_slab;
    near_slab.center = {0.0, 3.0, 0.8};
    near_slab.half = {5.2f, 0.1f, 1.0f};
    near_slab.rotation = quat_from_axis_angle({1.0f, 0.0f, 0.0f}, 0.5236f);
    far_slab = near_slab;
    far_slab.center.z = -0.8;
    far_slab.rotation = quat_from_axis_angle({1.0f, 0.0f, 0.0f}, -0.5236f);
    const Ropes::Ground flat = [](double, double) { return std::optional<double>(0.0); };
    world::RopeSettings s;
    s.end = {0.0f, 0.0f, -5.2f};
    s.slack = 1.5f;
    s.thickness = 0.05f;
    u32 seed = 4242u;
    if (const std::string asked = environment_path("GIANT_ROPE_SEED").string(); !asked.empty()) seed = static_cast<u32>(std::atoll(asked.c_str()));
    const auto rnd = [&](float lo, float hi) {
        seed = seed * 1664525u + 1013904223u;
        return lo + (hi - lo) * (static_cast<float>(seed >> 8) / 16777216.0f);
    };
    const double frame = kind == 1 ? 1.0 / 144.0 : 1.0 / 60.0;
    if (kind == 2) {
        near_slab = {};
        near_slab.round = true;
        near_slab.center = {0.0, 2.3, 0.0};
        near_slab.half = {1.9f, 1.9f, 1.9f};
        far_slab = shed;
    }
    Ropes ropes;
    GIANT_CHECK(ropes.set_solid(10, shed) && ropes.set_solid(11, near_slab) && ropes.set_solid(12, far_slab));
    world::Transform held;
    held.position = {-1.0, 4.2, 2.6};
    ropes.set(1, s, held);
    run(ropes, {}, 30.0f, &flat);
    const Ropes::Line& line = *ropes.find(1);
    GIANT_CHECK(line.asleep() && line.touching() >= 10);
    const auto in_roof = [&] { return std::max({deepest(ropes, 1, shed), deepest(ropes, 1, near_slab), deepest(ropes, 1, far_slab)}); };
    // (Through the roof into the room under it: over the shed, under a slab's top face. A piece across the
    // ridge has its middle three centimetres under both; the slabs are twenty thick.)
    const auto under_roof = [&](const world::Transform& where) {
        return kind == 2 ? 0.0f : std::max(under_top(line, where, near_slab, {4.95f, 0.0f, 1.45f}), under_top(line, where, far_slab, {4.95f, 0.0f, 1.45f}));
    };
    // Nudges of up to 30 cm any way, some with a turn of a few degrees, from where it lies each time (it is let
    // come to rest between some and not others): in the two seconds after no point is more than a piece and a
    // hand above the higher of its ends, or where that was before the nudge took it down (laid anew it stood three metres over them; drawn after a nudged end with the speed of the
    // nudge, its first pieces were thrown half a metre over it), and none in the roof. (A point may well end
    // higher than it lay by more than the nudge: an end drawn away lifts the span to the ridge off the slab.)
    float worst_rise = 0.0f, worst_deep = 0.0f, worst_over = -10.0f, worst_under = 0.0f;
    u32 nudges = 0, touched_after = 0;
    world::Transform now = held;
    Vec3 by{};
    for (int k = 0; k < 150; ++k) {
        std::vector<Vec3> before;
        for (u32 i = 0; i < line.points().size(); ++i) before.push_back(at(line, i, now));
        // (From where it is, by up to 30 cm, half that with a turn (which swings its far end 30 cm): about
        // where it was strung, so it does not wander off the roof. A hold moved more than 60 cm at once
        // makes it a line made there, which is the next test's.)
        const float most = k % 3 <= 1 ? 0.15f : 0.3f;
        const auto walked = [&](float was, float lo, float hi) { return std::clamp(was + rnd(-most, most) * 0.577f, lo, hi); };
        by = {walked(by.x, -0.3f, 0.3f), walked(by.y, -0.3f, 0.15f), walked(by.z, -0.3f, 0.3f)};
        world::Transform to = held;
        to.position = held.position + DVec3{static_cast<double>(by.x), static_cast<double>(by.y), static_cast<double>(by.z)};
        if (k % 3 == 0) to.rotation = quat_from_axis_angle({0.0f, 1.0f, 0.0f}, rnd(-0.06f, 0.06f));
        const DVec3 came = to.position - now.position;
        const float nudge = static_cast<float>(std::sqrt(came.x * came.x + came.y * came.y + came.z * came.z)) + (k % 3 <= 1 ? 0.35f : 0.0f); // (a turn, or the turn back from one, swings its far end)
        now = to;
        ropes.set(1, s, now);
        float rise = 0.0f;
        for (int f = 0; f < static_cast<int>(2.0 / frame); ++f) {
            ropes.step(frame, {}, {}, &flat);
            const float ends = std::max(at(line, 0, now).y, at(line, static_cast<u32>(line.points().size()) - 1, now).y);
            for (u32 i = 0; i < line.points().size(); ++i) {
                rise = std::max(rise, at(line, i, now).y - before[i].y - nudge);
                worst_over = std::max(worst_over, at(line, i, now).y - ends - std::max(0.0f, -static_cast<float>(came.y)) - (k % 3 <= 1 ? 0.35f : 0.0f));
            }
            worst_deep = std::max(worst_deep, in_roof());
            worst_under = std::max(worst_under, under_roof(now));
        }
        worst_rise = std::max(worst_rise, rise);
        touched_after += line.touching() > 0 ? 1u : 0u;
        ++nudges;
        if (k % 4 == 0) run(ropes, {}, 20.0f, &flat);
    }
    run(ropes, {}, 40.0f, &flat);
    std::printf("    %s, %.0f frames a second: %u nudges: a point at most %.3f m over the higher of its ends, %.3f m higher than the nudge took it; deepest in the roof %.4f m, under its top %.3f m; threaded %u, asleep %d, resets %u, touching %u (after %u of the nudges)\n", kind == 2 ? "a round roof" : "a pitched roof", 1.0 / frame, nudges,
                static_cast<double>(worst_over), static_cast<double>(worst_rise), static_cast<double>(worst_deep), static_cast<double>(worst_under), line.threaded(), line.asleep() ? 1 : 0, static_cast<u32>(ropes.stats().resets), line.touching(), touched_after);
    std::printf("    and at rest after them its longest piece is %.3f of its rest length\n", static_cast<double>(longest_piece(line)));
    // (Drawn across the ridge, or into the nook between the ball and the shed, it does not catch there and
    // rest with a piece long: it used to, up to 3.6 times its length. 1.36 at most is measured.)
    GIANT_CHECK(longest_piece(line) < 1.5f && worst_over < 0.1f && worst_rise < 1.0f && worst_deep < 0.002f && worst_under < 0.1f && line.threaded() == 0 && line.asleep() && ropes.stats().resets == 0 && line.touching() >= 6 && touched_after == nudges);
    // Dragged: a centimetre a frame down into the roof and along it for a second, the rope stepping as it goes.
    {
        float highest = 0.0f, deep = 0.0f, over = -10.0f;
        double spent = 0.0; // microseconds, moving it and stepping it
        std::vector<float> lay;
        for (u32 i = 0; i < line.points().size(); ++i) lay.push_back(at(line, i, now).y);
        for (int f = 0; f < static_cast<int>(1.0 / frame); ++f) {
            now.position = now.position + DVec3{0.24, -0.36, 0.3} * frame;
            const auto began = std::chrono::steady_clock::now();
            ropes.set(1, s, now);
            ropes.step(frame, {}, {}, &flat);
            spent += std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - began).count();
            for (u32 i = 0; i < line.points().size(); ++i) {
                highest = std::max(highest, at(line, i, now).y - lay[i]);
                over = std::max(over, at(line, i, now).y - std::max(at(line, 0, now).y, at(line, static_cast<u32>(line.points().size()) - 1, now).y));
            }
            deep = std::max(deep, in_roof());
            worst_under = std::max(worst_under, under_roof(now));
        }
        run(ropes, {}, 40.0f, &flat);
        std::printf("    dragged 0.36 m down into the roof and 0.38 m along it in a second: a point at most %.3f m over the higher of its ends, %.3f m higher than it lay, deepest in the roof %.4f m; %.0f microseconds a frame\n", static_cast<double>(over), static_cast<double>(highest), static_cast<double>(deep), spent * frame);
        GIANT_CHECK(worst_under < 0.1f && over < 0.15f + 0.05f && highest < 1.0f && deep < 0.002f && line.threaded() == 0 && line.asleep() && ropes.stats().resets == 0);
    }
    // Moved far (further than it is long): judged as one made there, as it lies (a second on flat ground thirty
    // metres off, then back among the shed and its roof). It may be laid anew, or run through what its slack is
    // made in as any line made so does: it is in nothing it does not run through.
    now.position.x += 30.0;
    ropes.set(1, s, now);
    run(ropes, {}, 1.0f, &flat);
    now.position.x -= 30.0;
    ropes.set(1, s, now);
    run(ropes, {}, 40.0f, &flat);
    std::printf("    moved 30 m off and back: in the roof %.4f m, asleep %d, resets %u, threaded %u\n", static_cast<double>(in_roof()), line.asleep() ? 1 : 0, static_cast<u32>(ropes.stats().resets), line.threaded());
    float top = -10.0f;
    for (u32 i = 0; i < line.points().size(); ++i) top = std::max(top, at(line, i, now).y - std::max(at(line, 0, now).y, at(line, static_cast<u32>(line.points().size()) - 1, now).y));
    std::printf("    and then: under the roof's top %.3f m, over the higher end %.3f m, longest piece %.3f\n", static_cast<double>(under_roof(now)), static_cast<double>(top), static_cast<double>(longest_piece(line)));
    GIANT_CHECK((line.threaded() > 0 || (in_roof() < 0.002f && under_roof(now) < 0.1f)) && top < 0.1f && longest_piece(line) < 1.4f && line.asleep() && ropes.stats().resets == 0);
}

} // namespace

GIANT_TEST("rope solids: a line lying over a pitched roof, nudged or dragged, stays lying on it: it is not laid anew and does not fly up") { lies_on_a_roof_nudged(0); }
GIANT_TEST("rope solids: a line lying over a pitched roof, nudged or dragged, stays lying on it at 144 frames a second too") { lies_on_a_roof_nudged(1); }
GIANT_TEST("rope solids: a line lying over a round roof, nudged or dragged, stays lying on it") { lies_on_a_roof_nudged(2); }

GIANT_TEST("rope solids: a rope run through a box stays through it as it is nudged") {
    const Ropes::Ground flat = [](double, double) { return std::optional<double>(0.0); };
    u32 seed = 4242u;
    if (const std::string asked = environment_path("GIANT_ROPE_SEED").string(); !asked.empty()) seed = static_cast<u32>(std::atoll(asked.c_str()));
    const auto rnd = [&](float lo, float hi) {
        seed = seed * 1664525u + 1013904223u;
        return lo + (hi - lo) * (static_cast<float>(seed >> 8) / 16777216.0f);
    };
    Ropes through;
    RopeSolid box;
    box.center = {0.0, 2.0, 0.0};
    box.half = {0.5f, 0.5f, 0.5f};
    GIANT_CHECK(through.set_solid(20, box));
    world::RopeSettings r;
    r.end = {0.0f, -3.0f, 0.0f};
    r.hold_end = false;
    r.slack = 1.0f;
    world::Transform top;
    top.position = {0.0, 2.9, 0.0}; // (made close over it: from half a metre up it would land on it)
    through.set(2, r, top);
    run(through, {}, 10.0f, &flat);
    GIANT_CHECK(through.find(2)->threaded() == 1 && deepest(through, 2, box) > 0.3f);
    for (int k = 0; k < 20; ++k) {
        top.position = DVec3{static_cast<double>(rnd(-0.1f, 0.1f)), 2.8 + static_cast<double>(rnd(-0.1f, 0.1f)), static_cast<double>(rnd(-0.1f, 0.1f))};
        through.set(2, r, top);
        run(through, {}, 1.0f, &flat);
        GIANT_CHECK(through.find(2)->threaded() == 1 && deepest(through, 2, box) > 0.3f);
    }
    run(through, {}, 20.0f, &flat);
    GIANT_CHECK(through.find(2)->asleep() && through.stats().resets == 0);
}

GIANT_TEST("rope solids: moved lines, the rest: moves of metres, a deck that moves with its rope, a hold pushed into a wall, a line through a wall and over a roof, a loose rope dragged up a roof, a line drawn off a table falls") {
    RopeSolid shed;
    shed.center = {0.0, 1.25, 0.0};
    shed.half = {5.0f, 1.25f, 1.5f};
    RopeSolid near_slab, far_slab;
    near_slab.center = {0.0, 3.0, 0.8};
    near_slab.half = {5.2f, 0.1f, 1.0f};
    near_slab.rotation = quat_from_axis_angle({1.0f, 0.0f, 0.0f}, 0.5236f);
    far_slab = near_slab;
    far_slab.center.z = -0.8;
    far_slab.rotation = quat_from_axis_angle({1.0f, 0.0f, 0.0f}, -0.5236f);
    const Ropes::Ground flat = [](double, double) { return std::optional<double>(0.0); };
    world::RopeSettings s;
    s.end = {0.0f, 0.0f, -5.2f};
    s.slack = 1.5f;
    s.thickness = 0.05f;
    world::Transform held;
    held.position = {-1.0, 4.2, 2.6};
    u32 seed = 4242u;
    if (const std::string asked = environment_path("GIANT_ROPE_SEED").string(); !asked.empty()) seed = static_cast<u32>(std::atoll(asked.c_str()));
    const auto rnd = [&](float lo, float hi) {
        seed = seed * 1664525u + 1013904223u;
        return lo + (hi - lo) * (static_cast<float>(seed >> 8) / 16777216.0f);
    };
    const auto in_roof = [&](const Ropes& ropes) { return std::max({deepest(ropes, 1, shed), deepest(ropes, 1, near_slab), deepest(ropes, 1, far_slab)}); };
    const auto under_roof = [&](const Ropes::Line& line, const world::Transform& where) {
        return std::max(under_top(line, where, near_slab, {4.95f, 0.0f, 1.45f}), under_top(line, where, far_slab, {4.95f, 0.0f, 1.45f}));
    };
    const auto over_ends = [&](const Ropes::Line& line, const world::Transform& where) {
        float top = -10.0f;
        const u32 last = static_cast<u32>(line.points().size()) - 1;
        for (u32 i = 0; i <= last; ++i) top = std::max(top, at(line, i, where).y - std::max(at(line, 0, where).y, line.settings().hold_end ? at(line, last, where).y : -1.0e9f));
        return top;
    };
    // Moved a metre, three, and just under and over its own length (7.8 m), each way, and back (further than a
    // little: it is judged as one made there, as it lies): wherever that takes its holds (off the roof, to the
    // ground beside the shed), it is in nothing it does not run through, not under the roof, not stood up over
    // its holds, and at rest after.
    // (Drawn across the ridge where the two slabs' ends stand over each other it does not catch there and rest
    // with a piece long, as it used to: two to three and a half times its length.)
    {
        float worst_deep = 0.0f, worst_under = 0.0f, worst_top = -10.0f, worst_piece = 0.0f;
        u32 through = 0, moves = 0, awake = 0;
        for (const float metres : {1.0f, 3.0f, 7.7f, 7.9f}) {
            for (const Vec3 way : {Vec3{1.0f, 0.0f, 0.0f}, Vec3{-1.0f, 0.0f, 0.0f}, Vec3{0.0f, 0.0f, 1.0f}, Vec3{0.0f, 0.0f, -1.0f}, Vec3{0.0f, 1.0f, 0.0f}, Vec3{0.6f, -0.2f, 0.7f}}) {
                Ropes ropes;
                GIANT_CHECK(ropes.set_solid(10, shed) && ropes.set_solid(11, near_slab) && ropes.set_solid(12, far_slab));
                ropes.set(1, s, held);
                run(ropes, {}, 25.0f, &flat);
                const Ropes::Line& line = *ropes.find(1);
                for (int leg = 0; leg < 2; ++leg) {
                    world::Transform to = held;
                    if (leg == 0) to.position = held.position + DVec3{static_cast<double>(way.x * metres), static_cast<double>(std::max(way.y * metres, -3.9f)), static_cast<double>(way.z * metres)};
                    ropes.set(1, s, to);
                    for (int f = 0; f < 300; ++f) {
                        ropes.step(1.0 / 60.0, {}, {}, &flat);
                        for (u32 i = 0; i < line.points().size(); ++i) GIANT_CHECK(finite(line.points()[i]));
                    }
                    run(ropes, {}, 35.0f, &flat);
                    ++moves;
                    awake += line.asleep() ? 0u : 1u;
                    worst_piece = std::max(worst_piece, longest_piece(line));
                    worst_top = std::max(worst_top, over_ends(line, to));
                    if (line.threaded() > 0) {
                        ++through;
                        continue;
                    }
                    worst_deep = std::max(worst_deep, in_roof(ropes));
                    worst_under = std::max(worst_under, under_roof(line, to));
                }
                GIANT_CHECK(ropes.stats().resets == 0);
            }
        }
        std::printf("    %u moves of 1 to 7.9 m and back: in the roof %.4f m, under its top %.3f m, over its holds %.3f m, longest piece %.3f of its rest, still awake after 40 s %u, run through something after %u\n", moves,
                    static_cast<double>(worst_deep), static_cast<double>(worst_under), static_cast<double>(worst_top), static_cast<double>(worst_piece), awake, through);
        GIANT_CHECK(worst_deep < 0.002f && worst_under < 0.1f && worst_top < 0.1f && worst_piece < 1.5f && awake == 0 && through <= moves / 4);
    }
    // A deck and the rope lying on it, moved together every frame for ten seconds (a lift, a cart): the rope
    // rides on it as it lay, in it at no time, and is at rest on it after.
    {
        Ropes ropes;
        RopeSolid deck;
        deck.center = {0.0, 1.0, 0.0};
        deck.half = {2.0f, 0.25f, 1.5f};
        GIANT_CHECK(ropes.set_solid(30, deck));
        world::RopeSettings r;
        r.end = {2.0f, 0.0f, 0.0f};
        r.slack = 1.5f;
        r.thickness = 0.05f;
        world::Transform on;
        on.position = {-1.0, 1.5, 0.0};
        ropes.set(1, r, on);
        run(ropes, {}, 20.0f, &flat);
        const Ropes::Line& line = *ropes.find(1);
        GIANT_CHECK(line.asleep() && line.touching() >= 6 && deepest(ropes, 1, deck) < 0.002f);
        const std::vector<Vec3> lay(line.points().begin(), line.points().end());
        float deep = 0.0f, strayed = 0.0f;
        for (int f = 0; f < 600; ++f) {
            const DVec3 by{2.0 / 60.0, 1.0 / 60.0, 0.5 / 60.0};
            deck.center = deck.center + by;
            on.position = on.position + by;
            GIANT_CHECK(ropes.set_solid(30, deck));
            ropes.set(1, r, on);
            ropes.step(1.0 / 60.0, {}, {}, &flat);
            deep = std::max(deep, deepest(ropes, 1, deck));
            for (u32 i = 0; i < line.points().size(); ++i) strayed = std::max(strayed, length(line.points()[i] - lay[i]));
        }
        run(ropes, {}, 20.0f, &flat);
        std::printf("    on a deck moved with it at 2.3 m/s for 10 s: in the deck %.4f m at most, a point at most %.3f m from where it lay on it; touching %u, asleep %d\n", static_cast<double>(deep), static_cast<double>(strayed),
                    line.touching(), line.asleep() ? 1 : 0);
        GIANT_CHECK(deep < 0.002f && strayed < 0.05f && line.touching() >= 6 && line.asleep() && ropes.stats().resets == 0);
    }
    // Its hold nudged into a wall behind it (a hook set a little deep), the rest lying on the roof: it is not
    // laid anew for that.
    {
        Ropes ropes;
        RopeSolid wall;
        wall.center = {-1.0, 4.2, 2.6 + 0.02 + 0.25};
        wall.half = {0.6f, 0.6f, 0.25f};
        GIANT_CHECK(ropes.set_solid(10, shed) && ropes.set_solid(11, near_slab) && ropes.set_solid(12, far_slab) && ropes.set_solid(13, wall));
        ropes.set(1, s, held);
        run(ropes, {}, 30.0f, &flat);
        const Ropes::Line& line = *ropes.find(1);
        GIANT_CHECK(line.asleep() && line.touching() >= 10 && line.threaded() == 0);
        float worst_over = -10.0f, worst_deep = 0.0f, worst_under = 0.0f;
        world::Transform now = held;
        u32 in_wall = 0;
        for (int k = 0; k < 40; ++k) {
            world::Transform to = held;
            to.position = held.position + DVec3{static_cast<double>(rnd(-0.05f, 0.05f)), static_cast<double>(rnd(-0.05f, 0.05f)), static_cast<double>(rnd(0.0f, 0.06f))};
            const float down = std::max(0.0f, static_cast<float>(now.position.y - to.position.y));
            now = to;
            ropes.set(1, s, now);
            in_wall += inside(wall, at(line, 0, now)) > 0.0f ? 1u : 0u;
            for (int f = 0; f < 90; ++f) {
                ropes.step(1.0 / 60.0, {}, {}, &flat);
                worst_over = std::max(worst_over, over_ends(line, now) - down);
                worst_deep = std::max(worst_deep, in_roof(ropes));
                worst_under = std::max(worst_under, under_roof(line, now));
            }
        }
        run(ropes, {}, 40.0f, &flat);
        GIANT_CHECK(longest_piece(line) < 1.5f);
        std::printf("    its hold nudged into a wall %u times of 40: a point at most %.3f m over its holds, in the roof %.4f m, under its top %.3f m; threaded %u, asleep %d\n", in_wall, static_cast<double>(worst_over),
                    static_cast<double>(worst_deep), static_cast<double>(worst_under), line.threaded(), line.asleep() ? 1 : 0);
        GIANT_CHECK(in_wall >= 10 && worst_over < 0.1f && worst_deep < 0.002f && worst_under < 0.1f && line.asleep() && ropes.stats().resets == 0);
    }
    // Hung through a box (it runs through it), a table then set under its tail, which is put out onto it:
    // nudged, it runs through the box still and its tail is in the table at no time.
    {
        Ropes ropes;
        RopeSolid box, table;
        box.center = {0.0, 3.0, 0.0};
        box.half = {0.3f, 0.3f, 0.3f};
        table.center = {0.0, 0.7, 0.0};
        table.half = {1.0f, 0.2f, 1.0f};
        GIANT_CHECK(ropes.set_solid(20, box));
        world::RopeSettings r;
        r.end = {0.0f, -3.0f, 0.0f};
        r.hold_end = false;
        r.slack = 1.0f;
        r.thickness = 0.05f;
        world::Transform top;
        top.position = {0.0, 3.6, 0.0}; // (made close over it: from half a metre up it would land on it)
        ropes.set(1, r, top);
        run(ropes, {}, 10.0f, &flat);
        const Ropes::Line& line = *ropes.find(1);
        GIANT_CHECK(line.threaded() == 1 && deepest(ropes, 1, box) > 0.25f);
        GIANT_CHECK(ropes.set_solid(21, table));
        run(ropes, {}, 20.0f, &flat);
        std::printf("    hung through a box, a table set under its tail: threaded %u, touching %u, in the table %.4f m\n", line.threaded(), line.touching(), static_cast<double>(deepest(ropes, 1, table)));
        GIANT_CHECK(line.threaded() == 1 && deepest(ropes, 1, table) < 0.002f);
        float deep = 0.0f;
        u32 kept_through = 0;
        for (int k = 0; k < 60; ++k) {
            top.position = DVec3{static_cast<double>(rnd(-0.1f, 0.1f)), 3.6 + static_cast<double>(rnd(-0.15f, 0.1f)), static_cast<double>(rnd(-0.1f, 0.1f))};
            ropes.set(1, r, top);
            for (int f = 0; f < 60; ++f) {
                ropes.step(1.0 / 60.0, {}, {}, &flat);
                deep = std::max(deep, deepest(ropes, 1, table));
            }
            kept_through += line.threaded() == 1 && deepest(ropes, 1, box) > 0.0f ? 1u : 0u;
        }
        run(ropes, {}, 30.0f, &flat);
        std::printf("    and nudged 60 times: through the box still after %u, in the table %.4f m at most; touching %u, asleep %d, longest piece %.3f\n", kept_through, static_cast<double>(deep), line.touching(), line.asleep() ? 1 : 0,
                    static_cast<double>(longest_piece(line)));
        GIANT_CHECK(kept_through == 60 && deep < 0.002f && line.asleep() && longest_piece(line) < 1.5f && ropes.stats().resets == 0);
    }
    // A loose rope (one hold) hung beside the shed and dragged by its hold up over the eave to above the ridge,
    // a metre a second, moved every frame: drawn up the slab, it is in the roof at no time; then nudged a
    // hundred times where it lies down the slab.
    {
        Ropes ropes;
        GIANT_CHECK(ropes.set_solid(10, shed) && ropes.set_solid(11, near_slab) && ropes.set_solid(12, far_slab));
        world::RopeSettings r;
        r.end = {0.0f, -3.0f, 0.0f};
        r.hold_end = false;
        r.slack = 1.0f;
        r.thickness = 0.05f;
        world::Transform now;
        now.position = {-1.0, 4.2, 3.2};
        ropes.set(1, r, now);
        run(ropes, {}, 5.0f, &flat);
        const Ropes::Line& line = *ropes.find(1);
        GIANT_CHECK(line.threaded() == 0);
        float worst_deep = 0.0f, worst_under = 0.0f, worst_over = -10.0f;
        for (int f = 0; f < 180; ++f) {
            now.position.z -= 1.0 / 60.0;
            ropes.set(1, r, now);
            ropes.step(1.0 / 60.0, {}, {}, &flat);
            worst_deep = std::max(worst_deep, in_roof(ropes));
            worst_under = std::max(worst_under, under_roof(line, now));
        }
        run(ropes, {}, 30.0f, &flat);
        std::printf("    a loose rope dragged up over the eave: in the roof %.4f m, under its top %.3f m; touching %u, asleep %d\n", static_cast<double>(worst_deep), static_cast<double>(worst_under), line.touching(),
                    line.asleep() ? 1 : 0);
        GIANT_CHECK(worst_deep < 0.002f && worst_under < 0.1f && line.touching() >= 4 && line.asleep() && line.threaded() == 0);
        const world::Transform lies = now;
        for (int k = 0; k < 100; ++k) {
            world::Transform to = lies;
            to.position = lies.position + DVec3{static_cast<double>(rnd(-0.2f, 0.2f)), static_cast<double>(rnd(-0.2f, 0.1f)), static_cast<double>(rnd(-0.2f, 0.2f))};
            const float down = std::max(0.0f, static_cast<float>(now.position.y - to.position.y));
            now = to;
            ropes.set(1, r, now);
            for (int f = 0; f < 90; ++f) {
                ropes.step(1.0 / 60.0, {}, {}, &flat);
                worst_over = std::max(worst_over, over_ends(line, now) - down);
                worst_deep = std::max(worst_deep, in_roof(ropes));
                worst_under = std::max(worst_under, under_roof(line, now));
            }
        }
        run(ropes, {}, 70.0f, &flat); // (a tail hung off the eave swings long: calm air has it at rest inside a minute)
        GIANT_CHECK(longest_piece(line) < 1.5f);
        std::printf("    and nudged 100 times: a point at most %.3f m over its hold, in the roof %.4f m, under its top %.3f m; threaded %u, asleep %d\n", static_cast<double>(worst_over), static_cast<double>(worst_deep),
                    static_cast<double>(worst_under), line.threaded(), line.asleep() ? 1 : 0);
        GIANT_CHECK(worst_over < 0.1f && worst_deep < 0.002f && worst_under < 0.1f && line.threaded() == 0 && line.asleep() && ropes.stats().resets == 0);
    }
    // Kept where it lay on a frame too short for a step (a hundred and forty-four frames a second), its points
    // in its space are others at once: what draws it is told so by its version, that frame.
    {
        Ropes ropes;
        GIANT_CHECK(ropes.set_solid(10, shed) && ropes.set_solid(11, near_slab) && ropes.set_solid(12, far_slab));
        ropes.set(1, s, held);
        run(ropes, {}, 30.0f, &flat);
        const Ropes::Line& line = *ropes.find(1);
        const u64 version = line.version();
        const Vec3 was = line.points()[20];
        world::Transform to = held;
        to.position.y -= 0.1;
        ropes.set(1, s, to);
        ropes.step(1.0 / 1000.0, {}, {}, &flat);
        GIANT_CHECK(ropes.stats().steps == 0 && length(line.points()[20] - was) > 0.05f && line.version() != version);
    }
    // Drawn after its holds, a line falls as fast as any: lying on a table, its holds dragged off two metres
    // beside the table in half a second (and a little down each frame: it stays where it lay, and is drawn off
    // the edge), its slack hangs under them two seconds on, at sixty steps a second and at fifteen.
    for (const float step : {1.0f / 60.0f, 1.0f / 15.0f}) {
        RopeSettingsSim sim;
        sim.step_seconds = step;
        Ropes ropes(sim);
        RopeSolid table;
        table.center = {0.0, 3.0, 0.0};
        table.half = {2.0f, 0.25f, 1.0f};
        GIANT_CHECK(ropes.set_solid(30, table));
        world::RopeSettings r;
        r.end = {2.0f, 0.0f, 0.0f};
        r.slack = 1.5f;
        r.thickness = 0.05f;
        world::Transform on;
        on.position = {-1.0, 3.5, 0.5};
        ropes.set(1, r, on);
        run(ropes, {}, 20.0f);
        const Ropes::Line& line = *ropes.find(1);
        GIANT_CHECK(line.touching() >= 4);
        for (int f = 0; f < 30; ++f) {
            on.position = on.position + DVec3{0.0, -0.003, 2.5 / 30.0};
            ropes.set(1, r, on);
            ropes.step(1.0 / 60.0, {}, {}, nullptr);
        }
        run(ropes, {}, 2.0f);
        float lowest = 0.0f;
        for (u32 i = 0; i < line.points().size(); ++i) lowest = std::min(lowest, line.points()[i].y);
        std::printf("    drawn off a table at %.0f steps a second: after 2 s its lowest point hangs %.2f m under its holds; in the table %.4f m\n", 1.0 / static_cast<double>(step), static_cast<double>(-lowest),
                    static_cast<double>(deepest(ropes, 1, table)));
        GIANT_CHECK(lowest < -0.7f && deepest(ropes, 1, table) < 0.002f);
    }
}

// A rope with a free end made in the air over something (dropped onto a roof) lands on it: it used to hang
// straight down through whatever was under it, for good. Hundreds of them over pitched roofs, tables and
// balls, from half a metre to three metres up, short and long, thin and thick, and under a ceiling that
// leaves no room to fold it back up (it is gathered at one point there). One made close over a box (a lamp's
// chain out of a ceiling) still runs through it. GIANT_ROPE_SEED: another set.
GIANT_TEST("rope solids stress: loose ropes made hanging in the air over roofs, tables and balls land on them; one made close over a box hangs through it") {
    std::vector<u32> seeds = {4242u, 7u, 19u};
    if (const std::string asked = environment_path("GIANT_ROPE_SEED").string(); !asked.empty()) seeds.assign(1, static_cast<u32>(std::atoll(asked.c_str())));
#ifdef NDEBUG
    const u32 each = 80;
#else
    const u32 each = 6;
#endif
    const Ropes::Ground flat = [](double, double) { return std::optional<double>(0.0); };
    u32 made = 0, through = 0, in_something = 0, under = 0, awake = 0, on_it = 0, on_ground = 0, nowhere = 0, stretched = 0, coiled = 0, ceilings = 0, folded = 0, over_ceiling = 0, close_through = 0, close_made = 0;
    float worst_deep = 0.0f, worst_under = 0.0f, worst_piece = 0.0f;
    u64 resets = 0;
    for (const u32 from : seeds) {
        u32 seed = from;
        const auto rnd = [&](float lo, float hi) {
            seed = seed * 1664525u + 1013904223u;
            return lo + (hi - lo) * (static_cast<float>(seed >> 8) / 16777216.0f);
        };
        for (u32 k = 0; k < each; ++k) {
            const u32 kind = k % 5; // 0, 1: a pitched roof; 2: a table; 3: a ball; 4: a roof with a ceiling close over the rope's hold
            Ropes ropes;
            std::vector<RopeSolid> solids;
            float top = 0.0f; // what is under the hold, there
            world::Transform hold;
            if (kind == 0 || kind == 1 || kind == 4) {
                RopeSolid shed;
                shed.center = {0.0, 1.25, 0.0};
                shed.half = {5.0f, 1.25f, 1.5f};
                RopeSolid near_slab;
                near_slab.center = {0.0, 3.0, 0.8};
                near_slab.half = {5.2f, rnd(0.04f, 0.12f), 1.0f};
                near_slab.rotation = quat_from_axis_angle({1.0f, 0.0f, 0.0f}, 0.5236f);
                RopeSolid far_slab = near_slab;
                far_slab.center.z = -0.8;
                far_slab.rotation = quat_from_axis_angle({1.0f, 0.0f, 0.0f}, -0.5236f);
                solids = {shed, near_slab, far_slab};
                const float z = rnd(-1.3f, 1.3f);
                top = 3.0f + (0.8f - std::fabs(z)) * 0.57735f + near_slab.half.y / 0.866f;
                hold.position = {static_cast<double>(rnd(-3.0f, 3.0f)), 0.0, static_cast<double>(z)};
            } else if (kind == 2) {
                RopeSolid table;
                table.center = {0.0, 1.0, 0.0};
                table.half = {rnd(0.5f, 1.5f), rnd(0.03f, 0.5f), rnd(0.5f, 1.5f)};
                solids = {table};
                top = 1.0f + table.half.y;
                hold.position = {static_cast<double>(rnd(-0.3f, 0.3f)), 0.0, static_cast<double>(rnd(-0.3f, 0.3f))};
            } else {
                RopeSolid ball;
                ball.round = true;
                const float r = rnd(0.5f, 1.5f);
                ball.half = {r, r, r};
                ball.center = {0.0, static_cast<double>(r), 0.0};
                solids = {ball};
                top = 2.0f * r;
                hold.position = {static_cast<double>(rnd(-0.5f, 0.5f) * r), 0.0, static_cast<double>(rnd(-0.5f, 0.5f) * r)};
            }
            const float up = rnd(0.7f, 3.0f);
            hold.position.y = static_cast<double>(top + up);
            if (kind == 4) {
                RopeSolid ceiling;
                ceiling.center = {hold.position.x, hold.position.y + 0.3, hold.position.z};
                ceiling.half = {0.6f, 0.05f, 0.6f};
                solids.push_back(ceiling);
            }
            for (u32 q = 0; q < solids.size(); ++q) GIANT_CHECK(ropes.set_solid(10 + q, solids[q]));
            world::RopeSettings r;
            // (Under the ceiling: more of it past the roof than there is room for over it, so that it cannot be folded up.)
            r.end = {0.0f, -(up + (kind == 4 ? up + 0.5f : 0.5f) + rnd(0.0f, kind == 4 ? 3.0f : 4.5f)), 0.0f};
            r.hold_end = false;
            r.slack = 1.0f;
            r.thickness = k % 7 == 6 ? rnd(0.1f, 0.3f) : rnd(0.02f, 0.1f);
            ropes.set(1, r, hold);
            ++made;
            const Ropes::Line& line = *ropes.find(1);
            float deep = 0.0f, below = 0.0f;
            for (int f = 0; f < 60 * 240; ++f) {
                if (f > 60 * 60 && line.asleep()) break; // (most rest within the minute; long thick ones take up to four)
                ropes.step(1.0 / 60.0, {}, {}, &flat);
                if (f == 0) {
                    // As it was laid: folded back up over what is under it (its end well over that), or, under
                    // the ceiling, coiled a piece wide (no point of it over its hold, some of it a way aside).
                    float aside = 0.0f, high = -1.0e9f, low = 1.0e9f;
                    for (const Vec3& p : line.points()) {
                        aside = std::max(aside, std::sqrt(p.x * p.x + p.z * p.z));
                        high = std::max(high, p.y);
                        low = std::min(low, p.y);
                    }
                    if (kind == 4) {
                        ++ceilings;
                        coiled += aside > 0.5f * line.spacing() && high < 0.02f ? 1u : 0u;
                        over_ceiling += high > 0.3f ? 1u : 0u; // (folded up after all, its tail lifted onto the ground short enough: under it still)
                    } else {
                        folded += line.points().back().y > low + 0.2f && aside < 0.5f ? 1u : 0u; // (aside: its doubled pieces part a little at the fold)
                    }
                }
                if (kind == 4) {
                    for (const Vec3& p : line.points()) over_ceiling += p.y > 0.3f ? 1u : 0u;
                }
                // (And no piece's middle in anything by more than a piece across a ridge or an edge cuts its corner:
                // points are what is kept out, and the middle of one 15 cm long over a 60 degree ridge is 4 to 5 cm in.)
                for (u32 q = 0; q + 1 < line.points().size(); ++q) {
                    const Vec3 mid = (at(line, q, hold) + at(line, q + 1, hold)) * 0.5f;
                    for (const RopeSolid& solid : solids) deep = std::max(deep, inside(solid, mid) - 0.06f);
                }
                if (kind == 2) below = std::max(below, under_top(line, hold, solids[0], {solids[0].half.x - 0.05f, 0.0f, solids[0].half.z - 0.05f}));
                for (const RopeSolid& solid : solids) deep = std::max(deep, deepest(ropes, 1, solid));
                if (kind != 2 && kind != 3) below = std::max({below, under_top(line, hold, solids[1], {4.95f, 0.0f, 1.45f}), under_top(line, hold, solids[2], {4.95f, 0.0f, 1.45f})});
            }
            through += line.threaded();
            in_something += deep > 0.002f ? 1u : 0u;
            under += below > 0.1f ? 1u : 0u;
            const float piece = longest_piece(line);
            if (deep > 0.0015f || below > 0.1f || line.threaded() > 0 || !line.asleep() || piece > 1.5f)
                std::printf("    seed %u case %u (kind %u, %.2f m up, %.2f m long, %.3f thick): in a solid %.4f m, under the roof %.3f m, through %u, asleep %d, longest piece %.2f, touching %u\n", from, k, kind, static_cast<double>(up),
                            static_cast<double>(-r.end.y), static_cast<double>(r.thickness), static_cast<double>(deep), static_cast<double>(below), line.threaded(), line.asleep() ? 1 : 0, static_cast<double>(piece), line.touching());
            worst_deep = std::max(worst_deep, deep);
            worst_under = std::max(worst_under, below);
            awake += line.asleep() ? 0u : 1u;
            worst_piece = std::max(worst_piece, piece);
            stretched += piece > 1.5f ? 1u : 0u;
            (line.touching() > 0 ? on_it : line.grounded() > 0 ? on_ground : nowhere) += 1;
            resets += ropes.stats().resets;
        }
        // Made close over a box, less than half a metre up: through it, as before.
        for (u32 k = 0; k < 8; ++k) {
            Ropes ropes;
            RopeSolid box;
            box.center = {0.0, 2.0, 0.0};
            box.half = {0.5f, rnd(0.1f, 0.5f), 0.5f};
            GIANT_CHECK(ropes.set_solid(10, box));
            world::RopeSettings r;
            r.end = {0.0f, -3.0f, 0.0f};
            r.hold_end = false;
            r.slack = 1.0f;
            world::Transform hold;
            hold.position = {0.0, 2.0 + static_cast<double>(box.half.y) + static_cast<double>(rnd(0.02f, 0.4f)), 0.0};
            ropes.set(1, r, hold);
            for (int f = 0; f < 60 * 120 && !ropes.find(1)->asleep(); ++f) ropes.step(1.0 / 60.0, {}, {}, &flat); // (its tail lies on the ground: twenty seconds and more to lie still)
            ++close_made;
            close_through += ropes.find(1)->threaded() == 1 && deepest(ropes, 1, box) > 0.02f && ropes.find(1)->asleep() && longest_piece(*ropes.find(1)) < 1.5f ? 1u : 0u;
        }
    }
    // Where the one becomes the other, 0.40 to 0.75 m over a table, thin and thick: it runs through it or it
    // lands on it, and is in order either way (through and hanging, or on it and in nothing); under 0.42 m all
    // run through, from 0.60 m all land.
    u32 sweep_through = 0, sweep_landed = 0, sweep_wrong = 0;
    for (u32 k = 0; k < 30; ++k) {
        Ropes ropes;
        RopeSolid table;
        table.center = {0.0, 1.0, 0.0};
        table.half = {1.0f, 0.2f, 1.0f};
        GIANT_CHECK(ropes.set_solid(10, table));
        world::RopeSettings r;
        r.end = {0.0f, -2.5f, 0.0f};
        r.hold_end = false;
        r.slack = 1.0f;
        r.thickness = k % 2 == 0 ? 0.03f : 0.1f;
        const float up = 0.40f + 0.025f * static_cast<float>(k / 2);
        world::Transform hold;
        hold.position = {0.0, 1.2 + static_cast<double>(up), 0.0};
        ropes.set(1, r, hold);
        float deep = 0.0f;
        for (int f = 0; f < 60 * 40; ++f) {
            ropes.step(1.0 / 60.0, {}, {}, &flat);
            deep = std::max(deep, deepest(ropes, 1, table));
        }
        const Ropes::Line& line = *ropes.find(1);
        const bool runs = line.threaded() == 1 && deep > 0.05f, lands = line.threaded() == 0 && deep < 0.002f && line.touching() > 0;
        sweep_through += runs ? 1u : 0u;
        sweep_landed += lands ? 1u : 0u;
        sweep_wrong += (runs == lands) || !line.asleep() || longest_piece(line) > 1.5f || (up < 0.42f && !runs) || (up >= 0.60f && !lands) ? 1u : 0u;
    }
    std::printf("    0.40 to 0.75 m over a table: %u run through it, %u land on it, %u neither or not at rest\n", sweep_through, sweep_landed, sweep_wrong);
    GIANT_CHECK(sweep_wrong == 0 && sweep_through >= 4 && sweep_landed >= 4);
    // What one runs through taken away and put back, and one that lies on a table renumbered: judged anew
    // where it lies, it is not folded up (that is for one being made): through it again, or on it still.
    {
        Ropes ropes;
        RopeSolid box;
        box.center = {0.0, 2.0, 0.0};
        box.half = {0.5f, 0.3f, 0.5f};
        GIANT_CHECK(ropes.set_solid(10, box));
        world::RopeSettings r;
        r.end = {0.0f, -2.0f, 0.0f};
        r.hold_end = false;
        r.slack = 1.0f;
        world::Transform hold;
        hold.position = {0.0, 2.6, 0.0};
        ropes.set(1, r, hold);
        run(ropes, {}, 20.0f, &flat);
        GIANT_CHECK(ropes.find(1)->threaded() == 1 && ropes.find(1)->asleep());
        hold.position.x = 3.0; // (moved far and back: judged as made there and here)
        ropes.set(1, r, hold);
        run(ropes, {}, 2.0f, &flat);
        hold.position.x = 0.0;
        ropes.set(1, r, hold);
        float high = -1.0e9f;
        for (int f = 0; f < 60 * 30; ++f) {
            ropes.step(1.0 / 60.0, {}, {}, &flat);
            for (const Vec3& p : ropes.find(1)->points()) high = std::max(high, p.y);
        }
        std::printf("    one through a box moved 3 m off and back: through %u, asleep %d, longest piece %.2f, a point %.3f m over its hold at most\n", ropes.find(1)->threaded(), ropes.find(1)->asleep() ? 1 : 0,
                    static_cast<double>(longest_piece(*ropes.find(1))), static_cast<double>(high));
        GIANT_CHECK(ropes.find(1)->asleep() && longest_piece(*ropes.find(1)) < 1.5f && high < 0.05f && ropes.stats().resets == 0);
        Ropes on;
        RopeSolid table;
        table.center = {0.0, 1.0, 0.0};
        table.half = {1.0f, 0.2f, 1.0f};
        std::vector<Ropes::SolidPart> house = {{4, table}};
        GIANT_CHECK(on.set_solids(7, house) == 0);
        hold.position = {0.0, 2.7, 0.0};
        r.end = {0.0f, -3.0f, 0.0f};
        on.set(1, r, hold);
        run(on, {}, 30.0f, &flat);
        GIANT_CHECK(on.find(1)->threaded() == 0 && on.find(1)->asleep() && on.find(1)->touching() > 0);
        on.forget_threaded(7);
        high = -1.0e9f;
        float deep = 0.0f;
        for (int f = 0; f < 60 * 20; ++f) {
            on.step(1.0 / 60.0, {}, {}, &flat);
            for (const Vec3& p : on.find(1)->points()) high = std::max(high, p.y);
            deep = std::max(deep, deepest(on, 1, table));
        }
        std::printf("    one lying on a table whose pieces are renumbered: through %u, in it %.4f m, a point %.3f m over its hold at most, asleep %d\n", on.find(1)->threaded(), static_cast<double>(deep),
                    static_cast<double>(high), on.find(1)->asleep() ? 1 : 0);
        GIANT_CHECK(on.find(1)->threaded() == 0 && deep < 0.002f && high < 0.05f && on.find(1)->asleep());
    }
    std::printf("    %u loose ropes made in the air over something: %u run through it, %u in a solid at some step (deepest %.4f m), %u under a roof (%.3f m at most); at rest %u lie on it, %u on the ground, %u on neither; %u still awake after 240 s, %u with a piece over 1.5 of its length (longest %.2f), %llu resets; folded up %u of %u, coiled under a ceiling %u of %u (%u looks with a point over the ceiling)\n",
                made, through, in_something, static_cast<double>(worst_deep), under, static_cast<double>(worst_under), on_it, on_ground, nowhere, awake, stretched, static_cast<double>(worst_piece),
                static_cast<unsigned long long>(resets), folded, made - ceilings, coiled, ceilings, over_ceiling);
    std::printf("    made close over a box: %u of %u run through it\n", close_through, close_made);
    GIANT_CHECK(through == 0 && in_something == 0 && under == 0 && resets == 0);
    // (None rests with a piece long: a long rope drawn down over the ridge where the two slabs' ends stand over
    // each other used to catch there, about one in forty of those on a pitched roof, a piece up to five times
    // its length. 1.23 at most is measured.)
    GIANT_CHECK(awake == 0 && stretched == 0 && worst_piece < 1.5f && nowhere <= made / 40 + 1);
    GIANT_CHECK(folded == made - ceilings && coiled * 2 >= ceilings && over_ceiling == 0);
    GIANT_CHECK(close_through == close_made);
}

GIANT_TEST("rope solids stress: ropes drawn back and forth across ridges of every pitch, where the slabs' ends stand over each other, rest with no piece long") {
    // The ridge of a roof built of two slabs: each slab's upper end stands over the other, a horn either side
    // of a notch. A rope drawn across used to catch on a horn's end and rest with a piece several times its
    // length, held there by one rule or another a millimetre from the edge. Roofs of 15 to 50 degrees, slabs 10
    // to 40 cm thick standing 0 to 15 cm over each other, ropes 2 to 30 cm thick: lines held at both ends across
    // the roof and loose ropes hung beside it are dragged over the ridge and back, a centimetre a frame.
    const Ropes::Ground flat = [](double, double) { return std::optional<double>(0.0); };
    u32 made = 0, awake = 0, stretched = 0, through = 0, in_roof = 0, under = 0, lying = 0;
    float worst_piece = 0.0f, worst_deep = 0.0f, worst_under = 0.0f, worst_dragged = 0.0f;
    u64 resets = 0;
    std::vector<u32> seeds = {4242u, 7u, 19u};
    if (const std::string asked = environment_path("GIANT_ROPE_SEED").string(); !asked.empty()) seeds = {static_cast<u32>(std::atoll(asked.c_str()))};
#ifdef NDEBUG
    const u32 cases = 60;
#else
    const u32 cases = 4;
#endif
    for (u32 seed : seeds) {
        const auto rnd = [&](float lo, float hi) {
            seed = seed * 1664525u + 1013904223u;
            return lo + (hi - lo) * (static_cast<float>(seed >> 8) / 16777216.0f);
        };
        for (u32 k = 0; k < cases; ++k) {
            const float pitch = rnd(0.26f, 0.87f), thick = rnd(0.05f, 0.2f), over = rnd(0.0f, 0.15f);
            const float wide = (0.8f + over) / std::cos(pitch);
            // (Sunk into the walls' tops at the eaves: no slit under a slab there for a rope hanging off it to swing into.)
            const float sunk = (0.12f + over) * std::tan(pitch);
            RopeSolid shed;
            shed.center = {0.0, 1.25, 0.0};
            shed.half = {5.0f, 1.25f, 1.5f};
            RopeSolid near_slab, far_slab;
            near_slab.center = {0.0, static_cast<double>(2.5f + wide * std::sin(pitch) - sunk), 0.8};
            near_slab.half = {5.2f, thick, wide};
            near_slab.rotation = quat_from_axis_angle({1.0f, 0.0f, 0.0f}, pitch);
            far_slab = near_slab;
            far_slab.center.z = -0.8;
            far_slab.rotation = quat_from_axis_angle({1.0f, 0.0f, 0.0f}, -pitch);
            const float ridge = 2.5f + 2.0f * wide * std::sin(pitch) + thick - sunk;
            Ropes ropes;
            GIANT_CHECK(ropes.set_solid(10, shed) && ropes.set_solid(11, near_slab) && ropes.set_solid(12, far_slab));
            const bool loose = k % 2 == 1;
            world::RopeSettings s;
            s.thickness = k % 5 < 2 ? rnd(0.1f, 0.3f) : rnd(0.02f, 0.1f); // (held and loose, thick and thin)
            world::Transform place;
            if (loose) {
                // Hung beside the eave from over the ridge's height, long enough to lie over the roof.
                s.hold_end = false;
                s.end = {0.0f, -rnd(3.5f, 7.0f), 0.0f};
                place.position = {static_cast<double>(rnd(-2.0f, 2.0f)), static_cast<double>(ridge + rnd(0.2f, 0.8f)), 2.6};
            } else {
                // (Its holds over the ridge's height: its straight way is clear of the roof.)
                s.end = {rnd(-1.0f, 1.0f), rnd(-0.3f, 0.3f), -5.2f};
                s.slack = rnd(1.3f, 1.8f);
                place.position = {static_cast<double>(rnd(-2.0f, 2.0f)), static_cast<double>(ridge + rnd(0.5f, 1.0f)), 2.6};
            }
            ropes.set(1, s, place);
            // (In a solid: its middle line within the solid grown by half the rope's thickness, as the engine
            // keeps it out. In the bare solid it would have to be half its thickness deep before it showed.)
            RopeSolid grown[3] = {shed, near_slab, far_slab};
            for (RopeSolid& g : grown) g.half = g.half + Vec3{0.5f * s.thickness, 0.5f * s.thickness, 0.5f * s.thickness};
            const auto in_solids = [&]() { return std::max({deepest(ropes, 1, grown[0]), deepest(ropes, 1, grown[1]), deepest(ropes, 1, grown[2])}); };
            run(ropes, {}, 15.0f, &flat);
            const Ropes::Line& line = *ropes.find(1);
            // Dragged: three legs, each a centimetre a frame, across the ridge and along it, and back.
            world::Transform to = place;
            for (int leg = 0; leg < 3; ++leg) {
                const float across = loose ? (leg == 0 ? -rnd(3.0f, 5.2f) : rnd(-2.0f, 2.0f)) : rnd(-1.5f, 1.5f);
                float along = rnd(-1.5f, 1.5f);
                if (std::fabs(static_cast<float>(to.position.x) + along) > 3.0f) along = -along; // (not out past the gables, where the attic is open)
                const int frames = static_cast<int>(std::max(std::fabs(across), std::fabs(along)) * 100.0f) + 1;
                for (int f = 0; f < frames; ++f) {
                    to.position.z += static_cast<double>(across / static_cast<float>(frames));
                    to.position.x += static_cast<double>(along / static_cast<float>(frames));
                    ropes.set(1, s, to);
                    ropes.step(1.0 / 60.0, {}, {}, &flat);
                    for (u32 i = 0; i < line.points().size(); ++i) GIANT_CHECK(finite(line.points()[i]));
                    if (line.threaded() == 0) worst_dragged = std::max(worst_dragged, in_solids());
                }
                run(ropes, {}, 2.0f, &flat);
            }
            // (One creeping down a slab and off its eave, drawn by what hangs there, is at it for minutes: 390 s seen.)
            for (int second = 0; second < 600 && !line.asleep(); ++second) run(ropes, {}, 1.0f, &flat);
            ++made;
            resets += ropes.stats().resets;
            awake += line.asleep() ? 0u : 1u;
            lying += line.touching() > 0 ? 1u : 0u;
            if (line.threaded() > 0) ++through;
            const float piece = longest_piece(line);
            const float deep = line.threaded() > 0 ? 0.0f : in_solids();
            // (Under a slab: on its own side of the ridge. On a steep roof the far slope lies under this one's
            // plane carried on.)
            float below = 0.0f;
            const auto judge = [&](const Vec3& p) {
                if (std::fabs(p.x) >= 4.95f || std::fabs(p.z) >= 1.45f || std::fabs(p.z) < 0.1f) return;
                const RopeSolid& slab = p.z > 0.0f ? near_slab : far_slab;
                const Vec3 q = rotate(conjugate(slab.rotation), Vec3{p.x - static_cast<float>(slab.center.x), p.y - static_cast<float>(slab.center.y), p.z - static_cast<float>(slab.center.z)});
                if (std::fabs(q.z) < slab.half.z) below = std::max(below, slab.half.y - q.y);
            };
            for (u32 i = 0; i < line.points().size(); ++i) {
                judge(at(line, i, to));
                if (i + 1 < line.points().size()) judge((at(line, i, to) + at(line, i + 1, to)) * 0.5f);
            }
            worst_piece = std::max(worst_piece, piece);
            worst_deep = std::max(worst_deep, deep);
            worst_under = std::max(worst_under, below);
            stretched += piece > 1.5f ? 1u : 0u;
            in_roof += deep > 0.002f ? 1u : 0u;
            under += below > 0.1f ? 1u : 0u;
            if (piece > 1.5f || deep > 0.002f || below > 0.1f || !line.asleep() || line.threaded() > 0)
                std::printf("    case %u (%s): pitch %.2f, slabs %.2f thick, %.2f over each other, rope %.3f thick: longest piece %.2f, in the roof %.4f m, under it %.3f m, asleep %d\n", k, loose ? "loose" : "held",
                            static_cast<double>(pitch), static_cast<double>(thick * 2.0f), static_cast<double>(over), static_cast<double>(s.thickness), static_cast<double>(piece), static_cast<double>(deep),
                            static_cast<double>(below), line.asleep() ? 1 : 0);
        }
    }
    std::printf("    %u ropes dragged across a ridge and back: %u lie on the roof after, %u with a piece over 1.5 of its length (longest %.2f), %u in the roof (deepest %.4f m; %.4f m while dragged), %u under it (%.3f m at most), %u run through it, %u still awake, %llu resets\n",
                made, lying, stretched, static_cast<double>(worst_piece), in_roof, static_cast<double>(worst_deep), static_cast<double>(worst_dragged), under, static_cast<double>(worst_under), through, awake,
                static_cast<unsigned long long>(resets));
    // (1.24 at most over 40 seeds, 2,400 ropes. At first 30 to 39 of every 180 were over 1.5, up to 42 times.)
    GIANT_CHECK(stretched == 0 && worst_piece < 1.5f && in_roof == 0 && worst_dragged < 0.002f && under == 0 && through == 0 && awake == 0 && resets == 0 && lying * 2 >= made);
}

GIANT_TEST("rope solids stress: taut lines pulled down onto the ridges of hollow houses, and ropes dragged over them, never come inside") {
    // A house that is hollow: four walls and the two roof slabs, an attic and a room to get into. (The sheds of
    // the tests above are solid blocks: nothing can be inside one.) A rule that let a point's way go round a
    // box's edge, in by one face and out by the one beside it, took a taut line down through the ridge here, in
    // by each slab's end and out by its underside: 5 of 160 lines. Lines held at both ends across the roof have
    // their holds lowered a centimetre a frame from over the ridge to half a metre to two metres up, dragged
    // along the house, and raised again; others, and loose ropes, are dragged back and forth as above. At every
    // step no point is inside: within the walls, over the floor and under both slabs.
    const Ropes::Ground flat = [](double, double) { return std::optional<double>(0.0); };
    std::vector<u32> seeds = {4242u, 7u, 19u, 99u}; // (99: the one the rule that leaked showed on)
    if (const std::string asked = environment_path("GIANT_ROPE_SEED").string(); !asked.empty()) seeds = {static_cast<u32>(std::atoll(asked.c_str()))};
#ifdef NDEBUG
    const u32 cases = 40;
#else
    const u32 cases = 3;
#endif
    u32 made = 0, inside = 0, awake = 0, taut = 0, resets = 0;
    float worst_inside = 0.0f;
    for (u32 seed : seeds) {
        const auto rnd = [&](float lo, float hi) {
            seed = seed * 1664525u + 1013904223u;
            return lo + (hi - lo) * (static_cast<float>(seed >> 8) / 16777216.0f);
        };
        for (u32 k = 0; k < cases; ++k) {
            const float pitch = rnd(0.26f, 0.87f), thick = rnd(0.05f, 0.2f), over = rnd(0.0f, 0.15f);
            const float wide = (0.8f + over) / std::cos(pitch);
            const float sunk = (0.12f + over) * std::tan(pitch);
            // (The walls' half thickness: no slit over a wall's top under the slab.)
            const float wall = rnd(0.5f, 1.0f) * std::min(0.15f, 0.5f * (0.01f + thick / std::sin(pitch)));
            RopeSolid walls[4];
            walls[0].center = {0.0, 1.25, static_cast<double>(1.5f - wall)};
            walls[0].half = {5.0f, 1.25f, wall};
            walls[1] = walls[0];
            walls[1].center.z = -walls[0].center.z;
            walls[2].center = {static_cast<double>(5.0f - wall), 2.5, 0.0};
            walls[2].half = {wall, 2.5f, 1.5f - 2.0f * wall};
            walls[3] = walls[2];
            walls[3].center.x = -walls[2].center.x;
            RopeSolid near_slab, far_slab;
            near_slab.center = {0.0, static_cast<double>(2.5f + wide * std::sin(pitch) - sunk), 0.8};
            near_slab.half = {5.2f, thick, wide};
            near_slab.rotation = quat_from_axis_angle({1.0f, 0.0f, 0.0f}, pitch);
            far_slab = near_slab;
            far_slab.center.z = -0.8;
            far_slab.rotation = quat_from_axis_angle({1.0f, 0.0f, 0.0f}, -pitch);
            const float ridge = 2.5f + 2.0f * wide * std::sin(pitch) + thick - sunk;
            Ropes ropes;
            for (u32 j = 0; j < 4; ++j) GIANT_CHECK(ropes.set_solid(10 + j, walls[j]));
            GIANT_CHECK(ropes.set_solid(20, near_slab) && ropes.set_solid(21, far_slab));
            const bool lowered = k % 2 == 0, loose = !lowered && k % 4 == 1;
            world::RopeSettings s;
            s.thickness = k % 5 < 2 ? rnd(0.1f, 0.3f) : rnd(0.02f, 0.1f);
            world::Transform place;
            if (loose) {
                s.hold_end = false;
                s.end = {0.0f, -rnd(3.5f, 7.0f), 0.0f};
                place.position = {static_cast<double>(rnd(-2.0f, 2.0f)), static_cast<double>(ridge + rnd(0.2f, 0.8f)), 2.6};
            } else {
                s.end = {rnd(-1.0f, 1.0f), rnd(-0.3f, 0.3f), -5.2f};
                s.slack = rnd(1.3f, 1.8f);
                place.position = {static_cast<double>(rnd(-2.0f, 2.0f)), static_cast<double>(ridge + rnd(0.5f, 1.0f)), 2.6};
            }
            ropes.set(1, s, place);
            run(ropes, {}, 15.0f, &flat);
            const Ropes::Line& line = *ropes.find(1);
            world::Transform to = place;
            float deep = 0.0f;
            const auto judge = [&]() {
                for (u32 i = 0; i < line.points().size(); ++i) {
                    const Vec3 p = at(line, i, to);
                    const Vec3 qn = rotate(conjugate(near_slab.rotation), Vec3{p.x - static_cast<float>(near_slab.center.x), p.y - static_cast<float>(near_slab.center.y), p.z - static_cast<float>(near_slab.center.z)});
                    const Vec3 qf = rotate(conjugate(far_slab.rotation), Vec3{p.x - static_cast<float>(far_slab.center.x), p.y - static_cast<float>(far_slab.center.y), p.z - static_cast<float>(far_slab.center.z)});
                    deep = std::max(deep, std::min({5.0f - 2.0f * wall - std::fabs(p.x), 1.5f - 2.0f * wall - std::fabs(p.z), p.y, -thick - qn.y, -thick - qf.y}));
                    GIANT_CHECK(finite(line.points()[i]));
                }
            };
            for (int leg = 0; leg < 4; ++leg) {
                float across = loose ? (leg == 0 ? -rnd(3.0f, 5.2f) : rnd(-2.0f, 2.0f)) : rnd(-1.5f, 1.5f);
                float along = rnd(-1.5f, 1.5f), down = 0.0f;
                if (lowered) {
                    across = leg == 0 ? rnd(-0.5f, 0.5f) : 0.0f;
                    along = leg == 2 ? rnd(-3.0f, 3.0f) - static_cast<float>(to.position.x) : 0.0f;
                    if (leg == 1) down = rnd(0.5f, 2.0f) - static_cast<float>(to.position.y);
                    if (leg == 3) down = 2.0f;
                } else if (std::fabs(static_cast<float>(to.position.x) + along) > 3.0f) {
                    along = -along; // (not out past the gables)
                }
                const int frames = static_cast<int>(std::max({std::fabs(across), std::fabs(along), std::fabs(down)}) * 100.0f) + 1;
                for (int f = 0; f < frames; ++f) {
                    to.position.z += static_cast<double>(across / static_cast<float>(frames));
                    to.position.x += static_cast<double>(along / static_cast<float>(frames));
                    to.position.y += static_cast<double>(down / static_cast<float>(frames));
                    ropes.set(1, s, to);
                    ropes.step(1.0 / 60.0, {}, {}, &flat);
                    judge();
                }
                for (int f = 0; f < 120; ++f) {
                    ropes.step(1.0 / 60.0, {}, {}, &flat);
                    judge();
                }
            }
            for (int f = 0; f < 36000 && !line.asleep(); ++f) {
                ropes.step(1.0 / 60.0, {}, {}, &flat);
                judge();
            }
            ++made;
            resets += static_cast<u32>(ropes.stats().resets);
            awake += line.asleep() ? 0u : 1u;
            taut += longest_piece(line) > 1.5f ? 1u : 0u;
            worst_inside = std::max(worst_inside, deep);
            if (deep > 0.03f) {
                ++inside;
                std::printf("    case %u (%s): pitch %.2f, slabs %.2f thick, walls %.2f, rope %.3f thick: a point %.3f m inside the house\n", k, lowered ? "lowered" : loose ? "loose" : "held", static_cast<double>(pitch),
                            static_cast<double>(thick * 2.0f), static_cast<double>(wall * 2.0f), static_cast<double>(s.thickness), static_cast<double>(deep));
            }
        }
    }
    std::printf("    %u ropes over hollow houses: %u with a point inside at some step (deepest %.4f m), %u still awake, %u resets; %u at rest with a piece over 1.5 of its length (a line whose holds are lowered each side of a roof is stretched over it)\n",
                made, inside, static_cast<double>(worst_inside), awake, resets, taut);
    GIANT_CHECK(inside == 0 && awake == 0 && resets == 0);
}

GIANT_TEST("rope solids stress: loose ropes blasted over walls of every thickness, tilted, and of panels, come back over them, not through: none rests with a piece through a wall, stretched, or awake") {
    // A wall about as thick as a piece is long cut a rope thrown over it like a knife: its points slid off the
    // top to either side, and the piece between them, the only one through the wall, went down with them. Of 3,000
    // ropes 903 rested with a piece over 1.25 of its length, up to 12.6 times, and one thrashed for 80 seconds.
    // (Of panels: the edge nearest is against the next panel and is no way round; from amid many there is none,
    // and the far side is laid back along the near one after a second. Tilted: a point can be pinned on an edge.)
    std::vector<u32> seeds = {4242u, 7u, 19u, 99u};
    if (const std::string asked = environment_path("GIANT_ROPE_SEED").string(); !asked.empty()) seeds = {static_cast<u32>(std::atoll(asked.c_str()))};
#ifdef NDEBUG
    const u32 cases = 100;
#else
    const u32 cases = 8;
#endif
    u32 made = 0, thrown_over = 0, touching = 0, awake = 0, stretched = 0, through = 0, resets = 0;
    float worst_piece = 0.0f, worst_deep = 0.0f;
    int longest_wait = 0, longest_torn = 0;
    for (u32 seed : seeds) {
        const auto rnd = [&](float lo, float hi) {
            seed = seed * 1664525u + 1013904223u;
            return lo + (hi - lo) * (static_cast<float>(seed >> 8) / 16777216.0f);
        };
        for (u32 k = 0; k < cases; ++k) {
            RopeSettingsSim sim;
            sim.distance = 1.0e6;
            Ropes ropes(sim);
            world::RopeSettings s;
            const float metres = rnd(2.0f, 5.0f);
            s.end = {0.0f, -metres, 0.0f};
            s.hold_end = false;
            s.slack = 1.0f;
            s.thickness = rnd(0.03f, 0.08f);
            world::Transform high;
            high.position = {100.0, 5.0, 50.0};
            ropes.set(1, s, high);
            RopeSolid wall;
            wall.half = {rnd(0.05f, 0.3f), 2.0f, 2.0f};
            const float gap = rnd(0.35f, 0.75f);
            wall.center = {100.0 - static_cast<double>(gap + wall.half.x), 3.5 - static_cast<double>(rnd(0.0f, 1.0f)), 50.0};
            // (A quarter each: one slab; panels a metre wide side by side; panels a metre square; one slab tilted.)
            const u32 kind = k % 4;
            std::vector<RopeSolid> walls;
            if (kind == 0 || kind == 3) walls.push_back(wall);
            if (kind == 3) walls[0].rotation = quat_from_axis_angle(normalize_or_zero(Vec3{rnd(-1.0f, 1.0f), rnd(-1.0f, 1.0f), rnd(-1.0f, 1.0f)}), rnd(-0.6f, 0.6f)), walls[0].center.x -= 1.0;
            if (kind == 1 || kind == 2) {
                for (int up = 0; up < (kind == 1 ? 1 : 4); ++up) {
                    for (int across = -2; across <= 2; ++across) {
                        RopeSolid panel = wall;
                        panel.half.z = 0.5f;
                        panel.center.z += static_cast<double>(across);
                        if (kind == 2) panel.half.y = 0.5f, panel.center.y += 1.5 - static_cast<double>(up);
                        walls.push_back(panel);
                    }
                }
                wall.half.z = 2.5f;
            }
            for (usize w = 0; w < walls.size(); ++w) GIANT_CHECK(ropes.set_solid(9 + w, walls[w]));
            run(ropes, {}, 10.0f);
            const DVec3 from = {100.0 + static_cast<double>(rnd(-1.2f, 1.2f)), 5.0 - static_cast<double>(metres * rnd(0.4f, 0.9f)), 50.0 + static_cast<double>(rnd(-0.3f, 0.3f))};
            ropes.blast(from, 4.0f, rnd(40.0f, 90.0f));
            const Ropes::Line& line = *ropes.find(1);
            const float back = -gap - 2.0f * wall.half.x;
            bool went_over = false;
            int wait = 0, torn = 0;
            for (; wait < 120 * 60 && !line.asleep(); ++wait) {
                ropes.step(1.0 / 60.0, {}, {});
                if (line.threaded() == 0) {
                    for (const RopeSolid& w : walls) worst_deep = std::max(worst_deep, deepest(ropes, 1, w));
                }
                torn = longest_piece(line) > 1.5f ? torn + 1 : 0;
                longest_torn = std::max(longest_torn, torn);
                for (const Vec3& p : line.points()) went_over = went_over || p.x < back;
            }
            ++made;
            thrown_over += went_over ? 1u : 0u;
            touching += line.touching() > 0 ? 1u : 0u;
            awake += line.asleep() ? 0u : 1u;
            resets += static_cast<u32>(ropes.stats().resets);
            longest_wait = std::max(longest_wait, wait);
            const float piece = longest_piece(line);
            worst_piece = std::max(worst_piece, piece);
            stretched += piece > 1.25f ? 1u : 0u;
            // Through it: a point at one side of the wall, the next at the other, both under its top and within its ends.
            const float top = static_cast<float>(wall.center.y - high.position.y) + wall.half.y;
            for (usize i = 1; i < line.points().size() && kind != 3; ++i) {
                const Vec3 a = line.points()[i - 1], b = line.points()[i];
                if ((a.x > -gap - 0.001f) != (b.x > -gap - 0.001f) && (a.x < back + 0.001f || b.x < back + 0.001f) && std::max(a.y, b.y) < top - 0.05f && std::max(std::fabs(a.z), std::fabs(b.z)) < wall.half.z) {
                    ++through;
                    break;
                }
            }
        }
    }
    std::printf("    %u loose ropes blasted at a wall, %u thrown over it: at rest %u touch it, %u run through it, %u with a piece over 1.25 of its length (longest %.2f), %u awake after 120 s (the last rested after %.1f s); a piece over 1.5 of its length for %d steps in a row at most; deepest in it at any step %.4f m; %u resets\n", made, thrown_over, touching, through, stretched,
                static_cast<double>(worst_piece), awake, static_cast<double>(longest_wait) / 60.0, longest_torn, static_cast<double>(worst_deep), resets);
    // (KNOWN: a rope can still rest with a piece up to 1.5 of its length, over a corner: 3 of 9,800 seen.)
    GIANT_CHECK(thrown_over * 5 >= made && through == 0 && stretched <= made / 200 + 1 && worst_piece < 1.5f && awake == 0 && longest_torn <= 75 && worst_deep < 0.002f && resets == 0);
}

GIANT_TEST("rope solids: a line held at both ends over a thin wall lies on its top, whatever its thickness beside a piece's length: the wall does not cut down through it") {
    // (Both its points beside a wall no thicker than a piece is long slid down either side of it, the piece
    // between them no longer than it should be: only a piece already long was pushed out.)
    u32 made = 0, cut = 0, awake = 0;
    float worst_deep = -1.0f, worst_piece = 0.0f;
    for (const float half : {0.01f, 0.03f, 0.05f, 0.06f, 0.08f, 0.1f, 0.15f, 0.25f}) {
        for (const float slack : {1.1f, 1.3f, 1.6f}) {
            for (const float beside : {0.0f, 0.03f, 0.07f, 0.11f}) {
                RopeSettingsSim sim;
                sim.distance = 1.0e6;
                Ropes ropes(sim);
                RopeSolid wall;
                wall.half = {half, 2.0f, 2.0f};
                wall.center = {static_cast<double>(beside), 2.0, 0.0};
                GIANT_CHECK(ropes.set_solid(9, wall));
                world::RopeSettings s;
                s.end = {4.0f, 0.0f, 0.0f};
                s.slack = slack;
                s.thickness = 0.04f;
                world::Transform place;
                place.position = {-2.0, 4.1, 0.0};
                ropes.set(1, s, place);
                const Ropes::Line& line = *ropes.find(1);
                GIANT_CHECK(line.threaded() == 0);
                run(ropes, {}, 60.0f);
                ++made;
                awake += line.asleep() ? 0u : 1u;
                worst_piece = std::max(worst_piece, longest_piece(line));
                // How far under the wall's top the line crosses its middle.
                for (usize i = 1; i < line.points().size(); ++i) {
                    const Vec3 a = line.points()[i - 1], b = line.points()[i];
                    const float mid = 2.0f + beside;
                    if ((a.x < mid) == (b.x < mid)) continue;
                    const float under = -0.1f - (a.y + (b.y - a.y) * (mid - a.x) / (b.x - a.x));
                    worst_deep = std::max(worst_deep, under);
                    cut += under > 0.05f ? 1u : 0u;
                }
            }
        }
    }
    std::printf("    %u lines held over a wall 2 to 50 cm thick: %u cut into by it (its middle at most %.3f m under the top), longest piece %.3f, %u awake\n", made, cut, static_cast<double>(worst_deep), static_cast<double>(worst_piece), awake);
    GIANT_CHECK(cut == 0 && awake == 0 && worst_piece < 1.3f);
}

GIANT_TEST("rope solids stress: walls set down on lines held at both ends, and lines dragged and nudged over them, throw no line about") {
    // (A piece a long way round a wall was brought to its own length in one step, and the pieces after it with it:
    // 118 m/s from a panel set down on a line at rest, over and over. And a line moved while its pieces went round
    // a wall was drawn to where the edges had been in its space before.)
    u32 made = 0, fast = 0, awake = 0, stretched = 0, jumped = 0;
    float top = 0.0f, worst_piece = 0.0f, worst_jump = 0.0f;
    for (const float half : {0.01f, 0.03f, 0.05f, 0.1f}) {
        for (const float slack : {1.1f, 1.3f, 1.6f}) {
            for (const float taller : {-1.0f, 0.0f, 0.03f}) { // the second wall's, beside the first (none, below nought)
                RopeSettingsSim sim;
                sim.distance = 1.0e6;
                Ropes ropes(sim);
                world::RopeSettings s;
                s.end = {4.0f, 0.0f, 0.0f};
                s.slack = slack;
                s.thickness = 0.04f;
                world::Transform place;
                place.position = {-2.0, 4.1, 0.0};
                ropes.set(1, s, place);
                world::Transform line_at = place;
                const Ropes::Line& line = *ropes.find(1);
                run(ropes, {}, 5.0f);
                RopeSolid wall;
                wall.half = {half, 2.0f, 2.0f};
                wall.center = {0.0, 2.0, 0.0};
                GIANT_CHECK(ropes.set_solid(9, wall));
                if (taller >= 0.0f) {
                    wall.center = {2.0 * static_cast<double>(half), 2.0 + static_cast<double>(taller), 0.0};
                    GIANT_CHECK(ropes.set_solid(10, wall));
                }
                const auto at = [&](usize i) {
                    const Vec3 p = line.points()[i];
                    return Vec3{p.x + static_cast<float>(line_at.position.x), p.y, p.z};
                };
                // The most any point goes in a step, in the world.
                std::vector<Vec3> was(line.points().size());
                const auto stepped = [&] {
                    for (usize i = 0; i < was.size(); ++i) was[i] = at(i);
                    ropes.set(1, s, place);
                    line_at = place;
                    ropes.step(1.0f / 60.0f, {}, {});
                    float most = 0.0f;
                    for (usize i = 1; i + 1 < was.size(); ++i) most = std::max(most, length(at(i) - was[i]));
                    return most;
                };
                float most = 0.0f;
                for (int step = 0; step < 600; ++step) most = std::max(most, stepped());
                // Nudged a third of a metre across the wall: it stays where it lies, and is drawn after its holds.
                place.position.x += 0.3;
                const float jump = stepped();
                for (int step = 0; step < 300; ++step) most = std::max(most, stepped());
                // Dragged a metre across it and back, a metre a second.
                for (int step = 0; step < 240; ++step) {
                    place.position.x += (step / 60) % 2 != 0 ? 1.0 / 60.0 : -1.0 / 60.0;
                    most = std::max(most, stepped());
                }
                run(ropes, {}, 60.0f);
                ++made;
                awake += line.asleep() ? 0u : 1u;
                top = std::max(top, most * 60.0f);
                fast += most * 60.0f > 35.0f ? 1u : 0u;
                worst_jump = std::max(worst_jump, jump);
                jumped += jump > 0.2f ? 1u : 0u;
                worst_piece = std::max(worst_piece, longest_piece(line));
                stretched += longest_piece(line) > 1.3f ? 1u : 0u;
            }
        }
    }
    std::printf("    %u lines with walls set down on them, nudged and dragged: %u over 35 m/s (at most %.1f), %u jumped at the nudge (at most %.3f m), %u stretched (longest piece %.3f), %u awake\n", made, fast, static_cast<double>(top), jumped, static_cast<double>(worst_jump), stretched, static_cast<double>(worst_piece), awake);
    GIANT_CHECK(fast == 0 && jumped == 0 && stretched == 0 && awake == 0);
}

namespace {

DVec3 world_point(const Ropes& ropes, world::EntityId id, const Vec3& p) {
    const world::Transform& t = *ropes.place(id);
    const Vec3 r = rotate(t.rotation, p);
    return t.position + DVec3{static_cast<double>(r.x), static_cast<double>(r.y), static_cast<double>(r.z)};
}

double apart(const DVec3& a, const DVec3& b) {
    const DVec3 d = a - b;
    return std::sqrt(d.x * d.x + d.y * d.y + d.z * d.z);
}

} // namespace

GIANT_TEST("rope ties: an end tied to a thing is where it is each step, the line hangs between as long as it is, sleeps when the thing rests, and hangs as before once untied") {
    Ropes ropes;
    world::RopeSettings s; // 2 m apart, 2.2 m long
    world::Transform at;
    at.position = {10.0, 5.0, -3.0};
    at.rotation = quat_from_axis_angle({0.0f, 1.0f, 0.0f}, 0.7f);
    ropes.set(1, s, at);
    Ropes::Tie none, end;
    end.at = DVec3{11.5, 5.0, -3.0};
    end.to = 7;
    ropes.tie(1, none, end);
    const Ropes::Line& line = *ropes.find(1);
    const auto last = [&] { return world_point(ropes, 1, line.points().back()); };
    GIANT_CHECK(apart(last(), *end.at) < 1e-4); // (tied as it is made: hung there at once)
    double worst = 0.0;
    float longest = 0.0f;
    for (int k = 0; k < 600; ++k) { // it circles, never farther off than the line is long
        const double a = 0.05 * k;
        end.at = DVec3{10.0 + 1.4 * std::cos(a), 5.0 - 0.8 * std::sin(0.4 * a), -3.0 + 1.4 * std::sin(a)};
        ropes.tie(1, none, end);
        ropes.step(1.0 / 60.0, {}, at.position);
        worst = std::max(worst, apart(last(), *end.at));
        longest = std::max(longest, longest_piece(line));
        GIANT_CHECK(length(line.points()[0]) < 1e-6f);
    }
    GIANT_CHECK(worst < 1e-3 && longest < 1.02f);
    int steps = 0;
    for (; steps < 1800 && !line.asleep(); ++steps) {
        ropes.tie(1, none, end); // (given each frame, the same: it does not keep it awake)
        ropes.step(1.0 / 60.0, {}, at.position);
    }
    GIANT_CHECK(line.asleep());
    // Farther off than it is long: straight, its pieces longer alike.
    end.at = DVec3{14.0, 5.0, -3.0};
    ropes.tie(1, none, end);
    for (int k = 0; k < 120; ++k) ropes.step(1.0 / 60.0, {}, at.position);
    GIANT_CHECK(std::fabs(measured(line) - 4.0f) < 0.03f && longest_piece(line) < 1.03f && apart(last(), *end.at) < 1e-3);
    // Untied: as its settings have it.
    ropes.tie(1, none, none);
    for (int k = 0; k < 600; ++k) ropes.step(1.0 / 60.0, {}, at.position);
    GIANT_CHECK(length(line.points().back() - s.end) < 1e-3f && std::fabs(measured(line) - 2.2f) < 0.02f);
    // A loose end tied is held, and hangs loose again untied.
    s.hold_end = false;
    ropes.set(2, s, at);
    end.at = DVec3{10.5, 4.5, -3.0};
    ropes.tie(2, none, end);
    GIANT_CHECK(ropes.find(2)->held(static_cast<u32>(ropes.find(2)->points().size()) - 1));
    ropes.tie(2, none, none);
    for (int k = 0; k < 1200; ++k) ropes.step(1.0 / 60.0, {}, at.position);
    GIANT_CHECK(std::fabs(lowest(*ropes.find(2)) + 2.2f) < 0.05f);
    // No numbers: as if not tied.
    end.at = DVec3{std::numeric_limits<double>::quiet_NaN(), 0.0, 0.0};
    ropes.tie(1, end, end);
    ropes.step(1.0 / 60.0, {}, at.position);
    GIANT_CHECK(finite(line.points()[1]) && ropes.stats().resets == 0);
}

// GIANT_TIE_SEED: other ways.
GIANT_TEST("rope ties stress: lines tied to things that wander, race, turn about, leap and stop among walls: ends always there, no piece long, none thrown about, all asleep after") {
    const std::string seed_text = environment_path("GIANT_TIE_SEED").string();
    const u32 first = seed_text.empty() ? 5u : static_cast<u32>(std::strtoul(seed_text.c_str(), nullptr, 10));
#ifdef NDEBUG
    constexpr u32 k_seeds = 4;
#else
    constexpr u32 k_seeds = 1;
#endif
    double worst_end = 0.0, fastest = 0.0;
    u64 long_steps = 0, all_steps = 0, awake = 0, lines_in_all = 0, long_rest = 0;
    double ms = 0.0;
    u64 frames = 0;
    for (u32 seed = first; seed < first + k_seeds; ++seed) {
        u32 state = seed * 2654435761u + 1u;
        const auto unit = [&state] {
            state = state * 1664525u + 1013904223u;
            return static_cast<double>(state >> 8) / 16777216.0;
        };
        RopeSettingsSim sim;
        sim.max_simulated = 256;
        sim.max_points = 16384;
        Ropes ropes(sim);
        for (u32 k = 0; k < 40; ++k) { // walls, posts and crates on a floor
            RopeSolid solid;
            solid.center = {40.0 * unit() - 20.0, 1.0, 40.0 * unit() - 20.0};
            solid.rotation = quat_from_axis_angle({0.0f, 1.0f, 0.0f}, static_cast<float>(3.0 * unit()));
            solid.half = k % 3 == 0 ? Vec3{2.0f, 1.0f, 0.1f} : k % 3 == 1 ? Vec3{0.15f, 1.5f, 0.15f} : Vec3{0.5f, 0.5f, 0.5f};
            GIANT_CHECK(ropes.set_solid(1000 + k, solid));
        }
        const Ropes::Ground ground = [](double, double) { return std::optional<double>(0.0); };
        struct Thing {
            DVec3 at{}, to{};
            double pace = 0.0;
        };
        constexpr u32 k_lines = 48;
        std::vector<Thing> a(k_lines), b(k_lines);
        std::vector<std::vector<Vec3>> was(k_lines);
        std::vector<u8> leapt(k_lines, 0);
        for (u32 k = 0; k < k_lines; ++k) {
            world::RopeSettings s;
            s.end = {static_cast<float>(0.5 + 5.0 * unit()), 0.0f, 0.0f};
            s.slack = static_cast<float>(1.0 + unit());
            s.hold_end = k % 4 != 0;
            world::Transform t;
            t.position = {30.0 * unit() - 15.0, 0.5 + 2.0 * unit(), 30.0 * unit() - 15.0};
            t.rotation = quat_from_axis_angle({0.0f, 1.0f, 0.0f}, static_cast<float>(6.0 * unit()));
            ropes.set(k + 1, s, t);
            a[k].at = b[k].at = t.position;
            b[k].at.x += 0.5;
        }
        const auto wander = [&](Thing& thing, const DVec3& round, double reach) {
            if (unit() < 0.02) {
                thing.to = round + DVec3{(2.0 * unit() - 1.0) * reach, 0.0, (2.0 * unit() - 1.0) * reach};
                thing.to.y = 0.3 + 2.5 * unit();
                thing.pace = unit() < 0.2 ? 0.0 : unit() < 0.2 ? 15.0 : 3.0 * unit();
            }
            const DVec3 d = thing.to - thing.at;
            const double far_off = std::sqrt(d.x * d.x + d.y * d.y + d.z * d.z), way = thing.pace / 60.0;
            if (thing.pace > 0.0) thing.at = far_off > way ? thing.at + d * (way / far_off) : thing.to;
        };
        for (int frame = 0; frame < 1500; ++frame) {
            const bool still = frame >= 1200;
            for (u32 k = 0; k < k_lines; ++k) {
                const Ropes::Line& line = *ropes.find(k + 1);
                if (!still) {
                    const DVec3 home = ropes.place(k + 1)->position;
                    wander(a[k], home, 6.0);
                    // (The other within the line's length of it, as something holds back what is tied.)
                    wander(b[k], a[k].at, 0.5 * static_cast<double>(line.metres()));
                    const DVec3 d = b[k].at - a[k].at;
                    const double far_off = std::sqrt(d.x * d.x + d.y * d.y + d.z * d.z), most = 0.98 * static_cast<double>(line.metres());
                    if (far_off > most) b[k].at = a[k].at + d * (most / far_off);
                    b[k].at.y = std::max(b[k].at.y, 0.1);
                    leapt[k] = unit() < 0.0005;
                    if (leapt[k]) a[k].at.x += 9.0, b[k].at.x += 9.0; // (both set down somewhere else)
                }
                Ropes::Tie start, end;
                if (k % 3 != 0) start = {a[k].at, 5000 + k};
                if (k % 3 == 0) { // (its first end where its entity is)
                    DVec3 other = ropes.place(k + 1)->position + (b[k].at - a[k].at);
                    other.y = std::max(other.y, 0.1);
                    end = {other, 6000 + k};
                } else if (k % 2 == 0) {
                    end = {b[k].at, 6000 + k};
                }
                ropes.tie(k + 1, start, end);
                was[k] = line.points();
            }
            const auto t0 = std::chrono::steady_clock::now();
            ropes.step(1.0 / 60.0, {}, {}, &ground);
            ms += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
            ++frames;
            for (u32 k = 0; k < k_lines; ++k) {
                const Ropes::Line& line = *ropes.find(k + 1);
                if (k % 3 != 0) worst_end = std::max(worst_end, apart(world_point(ropes, k + 1, line.points()[0]), a[k].at));
                float moved = 0.0f;
                for (usize i = 0; i < line.points().size(); ++i) {
                    GIANT_CHECK(finite(line.points()[i]));
                    moved = std::max(moved, length(line.points()[i] - was[k][i]));
                }
                if (frame > 0 && leapt[k] == 0) fastest = std::max(fastest, 60.0 * static_cast<double>(moved));
                ++all_steps;
                long_steps += longest_piece(line) > 1.25f ? 1u : 0u;
            }
        }
        for (int k = 0; k < 1800; ++k) ropes.step(1.0 / 60.0, {}, {}, &ground);
        for (const auto& [id, line] : ropes.lines()) {
            ++lines_in_all;
            awake += line.asleep() ? 0u : 1u;
            long_rest += longest_piece(line) > 1.1f ? 1u : 0u;
        }
        GIANT_CHECK(ropes.stats().resets == 0);
    }
    std::printf("    %llu lines: an end at most %.4f m from its thing; a piece over a quarter long in %.2f%% of steps; fastest %.0f m/s; at rest %llu awake, %llu with a long piece; %.2f ms a step of 48\n",
                static_cast<unsigned long long>(lines_in_all), worst_end, 100.0 * static_cast<double>(long_steps) / static_cast<double>(all_steps), fastest,
                static_cast<unsigned long long>(awake), static_cast<unsigned long long>(long_rest), ms / static_cast<double>(frames));
    GIANT_CHECK(worst_end < 1e-3 && awake == 0 && 20 * long_rest <= lines_in_all && 25 * long_steps < all_steps && fastest < 400.0);
}
