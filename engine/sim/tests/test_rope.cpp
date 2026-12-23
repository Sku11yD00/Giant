// Ropes and chains: a line sags between its ends as long as it is, hangs
// free from one, swings in the wind, lies on the ground, is thrown by a
// blast, sleeps when still, and its work stays bounded.
#include "giant/sim/rope.h"

#include "giant_test.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <limits>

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

GIANT_TEST("rope: work is bounded: the nearest lines move, the rest hold still; far ones are not looked at") {
    RopeSettingsSim limits;
    limits.max_simulated = 4;
    limits.max_points = 100;
    limits.distance = 50.0;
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

} // namespace

GIANT_TEST("rope solids: a loose rope falls onto a table and lies on it, a ball sheds it, and neither is entered") {
    Ropes ropes;
    world::RopeSettings s;
    s.end = {4.0f, 0.0f, 0.0f};
    s.hold_end = false;
    s.slack = 1.5f; // 6 m of rope
    s.thickness = 0.04f;
    world::Transform high;
    high.position = {0.0, 4.0, 0.0};
    ropes.set(1, s, high);
    // A table right under where it hangs: its top a metre and a half below the held end.
    RopeSolid table;
    table.center = {0.0, 2.0, 0.0};
    table.half = {1.0f, 0.5f, 1.0f};
    GIANT_CHECK(ropes.set_solid(10, table));
    const Ropes::Ground flat = [](double, double) { return std::optional<double>(0.0); };
    float deep = 0.0f;
    for (int f = 0; f < 60 * 20; ++f) {
        ropes.step(1.0 / 60.0, {}, {}, &flat);
        deep = std::max(deep, deepest(ropes, 1, table));
    }
    const Ropes::Line& line = *ropes.find(1);
    std::printf("    on a table: %u points against it, %u on the ground, deepest ever %.4f m, asleep %d, %.3f m long\n", line.touching(), line.grounded(),
                static_cast<double>(deep), line.asleep() ? 1 : 0, static_cast<double>(measured(line)));
    GIANT_CHECK(deep < 0.001f && line.touching() >= 4 && line.solids() == 1);
    GIANT_CHECK(line.asleep() && ropes.stats().touching == line.touching() && ropes.stats().solids == 1);
    GIANT_CHECK(std::fabs(measured(line) - 6.0f) < 0.3f);
    // The table taken away: it wakes and hangs to the ground, nothing against it.
    ropes.remove_solid(10);
    GIANT_CHECK(!ropes.find(1)->asleep());
    run(ropes, {}, 12.0f, &flat);
    GIANT_CHECK(ropes.find(1)->touching() == 0 && ropes.find(1)->solids() == 0 && lowest(*ropes.find(1)) < -3.9f);

    // A sagging rope with a ball put up into it: it lies over the ball.
    Ropes over;
    world::RopeSettings sag;
    sag.end = {6.0f, 0.0f, 0.0f};
    sag.slack = 1.3f;
    sag.thickness = 0.05f;
    over.set(1, sag, high);
    RopeSolid ball;
    ball.round = true;
    ball.half = {1.0f, 1.0f, 1.0f};
    ball.center = {3.0, 2.6, 0.0}; // in the way of its sag
    GIANT_CHECK(over.set_solid(11, ball));
    deep = 0.0f;
    for (int f = 0; f < 60 * 12; ++f) {
        over.step(1.0 / 60.0, {}, {});
        if (f > 30) deep = std::max(deep, deepest(over, 1, ball)); // (put over it: it leaves in a step or two)
    }
    GIANT_CHECK(deep < 0.001f && std::isfinite(lowest(*over.find(1))));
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
    t.rotation = quat_from_axis_angle({0.0f, 1.0f, 0.0f}, 0.7f); // the rope's entity turned
    ropes.set(1, s, t);
    RopeSolid wall;
    wall.center = {1.0, 3.0, 0.0};
    wall.half = {0.02f, 9.0f, 7.0f}; // taller and wider than the rope can swing round
    wall.rotation = quat_from_axis_angle({0.0f, 1.0f, 0.0f}, 0.3f);
    GIANT_CHECK(ropes.set_solid(20, wall));
    const Vec3 normal = rotate(wall.rotation, Vec3{1.0f, 0.0f, 0.0f});
    float past = -1.0e9f, deep = 0.0f;
    for (int f = 0; f < 60 * 10; ++f) {
        if (f % 90 == 5) ropes.push({0.0, 3.0, 0.0}, 8.0f, normal * 25.0f);
        ropes.step(1.0 / 60.0, {}, {});
        const Ropes::Line& line = *ropes.find(1);
        for (u32 i = 0; i < line.points().size(); ++i) {
            const Vec3 p = at(line, i, t);
            past = std::max(past, dot(p - Vec3{1.0f, 3.0f, 0.0f}, normal));
        }
        deep = std::max(deep, deepest(ropes, 1, wall));
    }
    std::printf("    thrown at a 4 cm wall at 25 m/s: furthest %.4f m from its middle plane (its near face at -0.02)\n", static_cast<double>(past));
    GIANT_CHECK(past <= -0.02f + 0.001f && deep < 0.001f && ropes.stats().resets == 0);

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
