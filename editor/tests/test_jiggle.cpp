// Jiggle (src/jiggle.h): soft joints found by name, lagging the body and springing back, slower
// and as far for her size on a giant, at rest again when the body is.
#include "../src/jiggle.h"

#include "giant_test.h"

#include <chrono>
#include <cmath>
#include <cstdio>
#include <limits>

using namespace giant;
using namespace giant::editor;

namespace {
// Hips, a chest 0.5 m over them, a breast 0.1 m before the chest and a tip under the breast.
anim::Skeleton body() {
    anim::Skeleton s;
    s.names = {"CC_Base_Hip", "CC_Base_Spine02", "CC_Base_L_Breast", "L_Nipple", "CC_Base_L_Thigh"};
    s.parents = {-1, 0, 1, 2, 0};
    return s;
}
std::vector<Mat4> at_points(std::initializer_list<Vec3> points) {
    std::vector<Mat4> out;
    for (const Vec3& p : points) {
        Mat4 m;
        m.m[12] = p.x;
        m.m[13] = p.y;
        m.m[14] = p.z;
        out.push_back(m);
    }
    return out;
}
std::vector<Mat4> rest() { return at_points({{0, 1, 0}, {0, 1.5f, 0}, {0, 1.5f, 0.1f}, {0, 1.5f, 0.12f}, {0.1f, 0.9f, 0}}); }
Vec3 point(const Mat4& m) { return {m.m[12], m.m[13], m.m[14]}; }
} // namespace

GIANT_TEST("jiggle: soft joints by name, each with what hangs under it, reach a share of the body's height") {
    GIANT_CHECK(jiggle_joint_name("CC_Base_L_Breast") && jiggle_joint_name("R_Glute") && jiggle_joint_name("belly_jiggle"));
    GIANT_CHECK(jiggle_joint_name("LeftBreast") && jiggle_joint_name("Butt_L") && jiggle_joint_name("DEF-breast.R"));
    GIANT_CHECK(!jiggle_joint_name("CC_Base_Spine02") && !jiggle_joint_name("CC_Base_L_Thigh") && !jiggle_joint_name("Button"));
    GIANT_CHECK(!jiggle_joint_name("Breastplate") && !jiggle_joint_name("RobustArm") && !jiggle_joint_name("L_Button_01"));
    const anim::Skeleton s = body();
    const std::vector<Mat4> r = rest();
    const std::vector<JiggleJoint> j = jiggle_joints(s, r);
    GIANT_CHECK(j.size() == 1 && j[0].joint == 2);
    GIANT_CHECK((j[0].moved == std::vector<u32>{2, 3}));
    GIANT_CHECK(std::fabs(j[0].reach - 0.6f * k_jiggle_reach) < 1e-6f); // (joints from 0.9 m to 1.5 m)
}

GIANT_TEST("jiggle: the body moving leaves the soft part behind, it springs back and comes to rest") {
    const anim::Skeleton s = body();
    const std::vector<JiggleJoint> j = jiggle_joints(s, rest());
    std::vector<JiggleState> st;
    JiggleSettings set;
    world::Transform at;
    std::vector<Mat4> m = rest();
    jiggle_step(set, j, st, at, m, 0.0); // the first: where it starts, nothing moved
    GIANT_CHECK(point(m[2]) == Vec3(0, 1.5f, 0.1f));
    // The body rises 2 cm in a frame: the breast lags below where the clip puts it, its tip with it.
    at.position.y += 0.02;
    m = rest();
    jiggle_step(set, j, st, at, m, 1.0 / 60.0);
    GIANT_CHECK(point(m[2]).y < 1.5f && point(m[2]).y > 1.5f - j[0].reach - 1e-6f);
    GIANT_CHECK(std::fabs((point(m[3]).y - point(m[2]).y)) < 1e-6f && point(m[1]) == Vec3(0, 1.5f, 0));
    GIANT_CHECK(point(m[4]) == Vec3(0.1f, 0.9f, 0)); // not under it: not moved
    // It springs back past where it belongs (it bounces), then comes to rest there.
    bool over = false;
    for (int f = 0; f < 120; ++f) {
        m = rest();
        jiggle_step(set, j, st, at, m, 1.0 / 60.0);
        over = over || point(m[2]).y > 1.5f + 1e-5f;
    }
    GIANT_CHECK(over);
    for (int f = 0; f < 600; ++f) {
        m = rest();
        jiggle_step(set, j, st, at, m, 1.0 / 60.0);
    }
    GIANT_CHECK(point(m[2]) == Vec3(0, 1.5f, 0.1f));
    // Off: the clip's pose as it is.
    set.on = false;
    at.position.y += 0.02;
    m = rest();
    jiggle_step(set, j, st, at, m, 1.0 / 60.0);
    GIANT_CHECK(point(m[2]) == Vec3(0, 1.5f, 0.1f));
}

GIANT_TEST("jiggle: a giant's soft parts swing slower and as far for her size; growing and teleports shake nothing") {
    const anim::Skeleton s = body();
    const std::vector<JiggleJoint> j = jiggle_joints(s, rest());
    // The first time it comes back up through where it belongs, after a kick, at size 1 and 100.
    const auto swing = [&](float size, double kick, double& most) {
        std::vector<JiggleState> st;
        world::Transform at;
        at.scale = {size, size, size};
        std::vector<Mat4> m = rest();
        jiggle_step({}, j, st, at, m, 0.0);
        at.position.y += kick;
        most = 0.0;
        double t = 0.0;
        bool below = false;
        for (int f = 0; f < 6000; ++f) {
            m = rest();
            jiggle_step({}, j, st, at, m, 1.0 / 240.0);
            t += 1.0 / 240.0;
            const double off = (point(m[2]).y - 1.5) * size;
            most = std::max(most, std::fabs(off));
            if (off < 0.0) below = true;
            if (below && off > 0.0) return t;
        }
        return -1.0;
    };
    double most1 = 0.0, most100 = 0.0;
    const double t1 = swing(1.0f, 0.01, most1);
    const double t100 = swing(100.0f, 1.0, most100);
    GIANT_CHECK(t1 > 0.0 && t100 > 0.0 && std::fabs(t100 / t1 - 10.0) < 1.0);
    GIANT_CHECK(most1 <= j[0].reach + 1e-5 && most100 <= 100.0 * j[0].reach + 1e-3);
    // Growing from 1 to 50 times in a frame, or a jump of a kilometre: nothing springs.
    std::vector<JiggleState> st;
    world::Transform at;
    std::vector<Mat4> m = rest();
    jiggle_step({}, j, st, at, m, 0.0);
    at.scale = {50, 50, 50};
    m = rest();
    jiggle_step({}, j, st, at, m, 1.0 / 60.0);
    GIANT_CHECK(point(m[2]) == Vec3(0, 1.5f, 0.1f));
    at.position.x += 1000.0;
    m = rest();
    jiggle_step({}, j, st, at, m, 1.0 / 60.0);
    GIANT_CHECK(point(m[2]) == Vec3(0, 1.5f, 0.1f));
}

GIANT_TEST("jiggle: a soft part without bones springs by its morphs, carried by its turned anchor, and rests at none") {
    // Hips turned a quarter round y as posed: what the morphs move in bind space is turned with them.
    anim::Skeleton s;
    s.names = {"CC_Base_Hip"};
    s.parents = {-1};
    s.inverse_bind = {Mat4{}};
    geometry::SoftPart part;
    part.name = "glute_l";
    part.anchor = 0;
    part.middle = {0.1f, 0.9f, -0.1f};
    part.unit = 0.02f;
    part.reach = 0.012f; // (of a body 0.02 / 0.012 = 1.67 m tall)
    part.pace = 1.0f;
    part.morph[0] = 1;
    part.morph[1] = 2;
    part.morph[2] = 3;
    const std::vector<geometry::SoftPart> parts{part};
    const Quat quarter = quat_from_axis_angle({0.0f, 1.0f, 0.0f}, 1.5707963f);
    const Mat4 hips = mat4_from_transform({0.0f, 1.0f, 0.0f}, quarter, {1.0f, 1.0f, 1.0f});
    const std::vector<Mat4> model{hips};
    std::vector<float> morphs(4, 0.0f);
    std::vector<JiggleState> st;
    world::Transform at;
    jiggle_soft_parts({}, s, parts, st, at, model, morphs, {}, 0.0);
    GIANT_CHECK(morphs == std::vector<float>(4, 0.0f));
    // The body moves 1 cm along x in a frame: the part lags, against it, in the world.
    at.position.x += 0.01;
    jiggle_soft_parts({}, s, parts, st, at, model, morphs, {}, 1.0 / 60.0);
    GIANT_CHECK(morphs[0] == 0.0f); // (not one of its own)
    const Vec3 bind{morphs[1] * part.unit, morphs[2] * part.unit, morphs[3] * part.unit};
    const Vec3 moved = pose::apply(hips, bind) - pose::apply(hips, Vec3{});
    GIANT_CHECK(moved.x < -1e-4f && std::fabs(moved.y) < 1e-5f && std::fabs(moved.z) < 1e-5f);
    GIANT_CHECK(length(bind) <= part.unit + 1e-6f); // (no further than its reach: its unit)
    // A weight held by set_morphs is kept.
    std::vector<u8> held(4, 0);
    held[2] = 1;
    morphs[2] = 0.5f;
    at.position.y += 0.01;
    jiggle_soft_parts({}, s, parts, st, at, model, morphs, held, 1.0 / 60.0);
    GIANT_CHECK(morphs[2] == 0.5f && morphs[1] != 0.0f);
    morphs[2] = 0.0f;
    // It springs back and rests at no weight.
    for (int f = 0; f < 900; ++f) jiggle_soft_parts({}, s, parts, st, at, model, morphs, {}, 1.0 / 60.0);
    GIANT_CHECK(morphs == std::vector<float>(4, 0.0f));
    // Off: none.
    JiggleSettings off;
    off.on = false;
    at.position.x += 0.01;
    jiggle_soft_parts(off, s, parts, st, at, model, morphs, {}, 1.0 / 60.0);
    GIANT_CHECK(morphs == std::vector<float>(4, 0.0f));
}

GIANT_TEST("jiggle: moving at a steady speed, walking or running, it sits where the pose puts it; a stop swings it") {
    const anim::Skeleton s = body();
    const std::vector<JiggleJoint> j = jiggle_joints(s, rest());
    std::vector<JiggleState> st;
    world::Transform at;
    std::vector<Mat4> m = rest();
    jiggle_step({}, j, st, at, m, 0.0);
    // Walking 1.4 m/s along z for 5 s: once under way, no lag at all.
    for (int f = 0; f < 300; ++f) {
        at.position.z += 1.4 / 60.0;
        m = rest();
        jiggle_step({}, j, st, at, m, 1.0 / 60.0);
    }
    GIANT_CHECK(length(point(m[2]) - Vec3(0, 1.5f, 0.1f)) < 1e-4f);
    // A stop: it runs on, ahead, then comes back.
    m = rest();
    jiggle_step({}, j, st, at, m, 1.0 / 60.0);
    float ahead = 0.0f;
    for (int f = 0; f < 30; ++f) {
        m = rest();
        jiggle_step({}, j, st, at, m, 1.0 / 60.0);
        ahead = std::max(ahead, point(m[2]).z - 0.1f);
    }
    GIANT_CHECK(ahead > 0.3f * j[0].reach);
}

GIANT_TEST("jiggle: a pose asked again with no time passed keeps the swing; tiny and quick it settles; held morphs are kept") {
    const anim::Skeleton s = body();
    const std::vector<JiggleJoint> j = jiggle_joints(s, rest());
    std::vector<JiggleState> st;
    world::Transform at;
    std::vector<Mat4> m = rest();
    jiggle_step({}, j, st, at, m, 0.0);
    at.position.y += 0.02;
    m = rest();
    jiggle_step({}, j, st, at, m, 1.0 / 60.0);
    const Vec3 swung = point(m[2]);
    GIANT_CHECK(swung.y < 1.5f);
    m = rest();
    jiggle_step({}, j, st, at, m, 0.0); // (a command's pose within the frame)
    GIANT_CHECK(point(m[2]) == swung);
    // A doll-sized body (a hundredth) at the quickest swing, damped all the way: it comes to rest.
    JiggleSettings quick;
    quick.hz = 8.0f;
    quick.damping = 1.0f;
    std::vector<JiggleState> small;
    world::Transform doll;
    doll.scale = {0.01f, 0.01f, 0.01f};
    m = rest();
    jiggle_step(quick, j, small, doll, m, 0.0);
    doll.position.y += 0.0002;
    for (int f = 0; f < 120; ++f) {
        m = rest();
        jiggle_step(quick, j, small, doll, m, 1.0 / 60.0);
    }
    GIANT_CHECK(!jiggle_out(small) && point(m[2]) == Vec3(0, 1.5f, 0.1f));
}

GIANT_TEST("jiggle: a pose that jumps (a clip cut without a blend) barely kicks, near or posed less often; a real stop is still felt") {
    const anim::Skeleton s = body();
    const std::vector<JiggleJoint> j = jiggle_joints(s, rest());
    // The chest and breast cut 2 cm down and 1 cm back in one step (a walk cut to an idle: 3% of this body's
    // height) and held there, at 60 and 30 poses a second, at her size and a giant's.
    for (const double step : {1.0 / 60.0, 1.0 / 30.0}) {
        for (const float size : {1.0f, 30.0f}) {
            std::vector<JiggleState> st;
            world::Transform at;
            at.scale = Vec3{size, size, size};
            std::vector<Mat4> m = rest();
            jiggle_step({}, j, st, at, m, 0.0);
            for (int f = 0; f < 30; ++f) {
                m = rest();
                jiggle_step({}, j, st, at, m, step);
            }
            const auto cut = [] {
                std::vector<Mat4> c = rest();
                for (usize k = 1; k <= 3; ++k) {
                    c[k].m[13] -= 0.02f;
                    c[k].m[14] -= 0.01f;
                }
                return c;
            };
            float most = 0.0f;
            for (int f = 0; f < 60; ++f) {
                m = cut();
                const Vec3 posed = point(m[2]);
                jiggle_step({}, j, st, at, m, step);
                most = std::max(most, length(point(m[2]) - posed));
            }
            GIANT_CHECK(most < 0.1f * j[0].reach); // (model units)
        }
    }
    // Walking at 30 times her size and shrunk to her own at a step: no long push out to its reach.
    {
        std::vector<JiggleState> st;
        world::Transform at;
        at.scale = Vec3{30.0f, 30.0f, 30.0f};
        std::vector<Mat4> m = rest();
        jiggle_step({}, j, st, at, m, 0.0);
        for (int f = 0; f < 600; ++f) {
            at.position.z += 0.8 * 0.6 * 30.0 / 60.0; // 0.8 heights a second
            m = rest();
            jiggle_step({}, j, st, at, m, 1.0 / 60.0);
        }
        at.scale = Vec3{1.0f, 1.0f, 1.0f};
        int held = 0;
        for (int f = 0; f < 120; ++f) {
            at.position.z += 0.8 * 0.6 / 60.0;
            m = rest();
            jiggle_step({}, j, st, at, m, 1.0 / 60.0);
            if (length(point(m[2]) - Vec3(0, 1.5f, 0.1f)) > 0.9f * j[0].reach) ++held;
        }
        GIANT_CHECK(held < 10);
    }
    // Walking 1.4 m/s and stopping dead: the stop still swings it well out (spread over a few steps).
    std::vector<JiggleState> st;
    world::Transform at;
    std::vector<Mat4> m = rest();
    jiggle_step({}, j, st, at, m, 0.0);
    for (int f = 0; f < 300; ++f) {
        at.position.z += 1.4 / 60.0;
        m = rest();
        jiggle_step({}, j, st, at, m, 1.0 / 60.0);
    }
    float ahead = 0.0f;
    for (int f = 0; f < 40; ++f) {
        m = rest();
        jiggle_step({}, j, st, at, m, 1.0 / 60.0);
        ahead = std::max(ahead, point(m[2]).z - 0.1f);
    }
    GIANT_CHECK(ahead > 0.5f * j[0].reach);
}

GIANT_TEST("jiggle: a growth pulse's kick throws a soft part up and out, as far for her size, and it settles") {
    const anim::Skeleton s = body();
    const std::vector<JiggleJoint> j = jiggle_joints(s, rest());
    // Up and out from the middle line: a breast forward, a point on the middle line only up.
    const Vec3 k = jiggle_kick_at({0, 1.5f, 0.1f}, {0.5f, 1.0f});
    GIANT_CHECK(std::fabs(k.z - 0.5f) < 1e-6f && k.x == 0.0f && k.y == 1.0f);
    GIANT_CHECK(jiggle_kick_at({0, 1.5f, 0}, {0.5f, 1.0f}) == Vec3(0, 1.0f, 0) && jiggle_kick_at({1, 1, 1}, {}) == Vec3{});
    float highest[2] = {0.0f, 0.0f};
    for (int big = 0; big < 2; ++big) {
        std::vector<JiggleState> st;
        world::Transform at;
        const float size = big == 0 ? 1.0f : 100.0f;
        at.scale = {size, size, size};
        std::vector<Mat4> m = rest();
        jiggle_step({}, j, st, at, m, 0.0, {0.0f, 1.0f}); // kicked as it starts
        GIANT_CHECK(!st.empty() && jiggle_out(st));
        bool rested = false;
        for (int f = 0; f < 60 * 120 && !rested; ++f) {
            m = rest();
            jiggle_step({}, j, st, at, m, 1.0 / 60.0);
            highest[big] = std::max(highest[big], m[2].m[13] - 1.5f); // (model units: her size undone)
            rested = !jiggle_out(st);
        }
        GIANT_CHECK(rested);
        GIANT_CHECK(m[2].m[13] == 1.5f); // back where the pose puts it
    }
    // Up about its reach (k_jiggle_reach of the 0.6 m body: 1 cm), at her size as at a person's.
    const float reach = 0.6f * k_jiggle_reach;
    GIANT_CHECK(highest[0] > 0.5f * reach && highest[0] <= reach * 1.0001f);
    GIANT_CHECK(std::fabs(highest[1] - highest[0]) < 0.05f * reach);
}

// Stress (owner, 2026-12-23: "never go off thin proof"): whatever the frame times, sizes,
// settings and kicks, a soft point stays finite and within its reach, settles, and swings the same
// at any frame rate.
namespace {
struct Rng {
    u64 s = 0x9E3779B97F4A7C15ull;
    u64 next() {
        s ^= s << 13;
        s ^= s >> 7;
        s ^= s << 17;
        return s;
    }
    double unit() { return static_cast<double>(next() >> 11) * (1.0 / 9007199254740992.0); }
    double in(double lo, double hi) { return lo + (hi - lo) * unit(); }
};
} // namespace

GIANT_TEST("jiggle: stressed with any frame times, sizes, settings, jumps and kicks, it stays finite and within its reach") {
    Rng rng;
    const float nan = std::numeric_limits<float>::quiet_NaN();
    const float inf = std::numeric_limits<float>::infinity();
    const double odd_seconds[] = {0.0, 1e-7, -1.0, 0.5, 3.0, 1e9, std::numeric_limits<double>::quiet_NaN(),
                                  std::numeric_limits<double>::infinity()};
    const float odd_sizes[] = {1e-4f, 1e-2f, 1.0f, 100.0f, 1e4f, 1e5f, 0.0f, -2.0f, nan, inf};
    usize steps = 0, out_of_reach = 0, not_finite = 0;
    for (int run = 0; run < 400; ++run) {
        JiggleSettings set;
        set.hz = static_cast<float>(rng.in(-2.0, 20.0));
        set.damping = static_cast<float>(rng.in(-1.0, 2.0));
        set.amount = static_cast<float>(rng.in(-1.0, 5.0));
        if (run % 17 == 0) set.hz = nan;
        if (run % 19 == 0) set.amount = inf;
        world::Transform at;
        const float size = run % 5 == 0 ? odd_sizes[static_cast<usize>(run / 5) % std::size(odd_sizes)]
                                        : static_cast<float>(std::pow(10.0, rng.in(-3.0, 4.0)));
        at.scale = {size, size, size};
        if (run % 7 == 0) at.scale.x = -size; // (mirrored)
        JiggleState st;
        const float reach = 0.03f, height = 1.7f;
        Vec3 here{0.0f, 1.4f, 0.1f};
        for (int f = 0; f < 600; ++f) {
            double seconds = rng.in(1.0 / 300.0, 1.0 / 10.0);
            if (rng.next() % 50 == 0) seconds = odd_seconds[rng.next() % std::size(odd_seconds)];
            // The body runs, stops, turns, jumps; now and then a teleport, a pose cut, a growth step.
            const double speed = static_cast<double>(size) * rng.in(0.0, 8.0);
            if (std::isfinite(speed) && std::isfinite(seconds)) at.position.x += speed * std::clamp(seconds, 0.0, 1.0);
            if (rng.next() % 40 == 0) at.position.y += rng.in(-1.0, 1.0) * static_cast<double>(size);
            if (rng.next() % 200 == 0) at.position.z += 1e6;
            if (rng.next() % 30 == 0) at.rotation = quat_from_axis_angle({0.0f, 1.0f, 0.0f}, static_cast<float>(rng.in(-3.2, 3.2)));
            if (rng.next() % 25 == 0) here = {static_cast<float>(rng.in(-0.3, 0.3)), static_cast<float>(rng.in(0.8, 1.6)), static_cast<float>(rng.in(-0.2, 0.3))};
            if (rng.next() % 150 == 0 && std::isfinite(size) && size > 0.0f) {
                const float grown = std::fabs(at.scale.y) * static_cast<float>(rng.in(0.5, 2.0));
                at.scale = {at.scale.x < 0.0f ? -grown : grown, grown, grown};
            }
            Vec3 throb{};
            if (rng.next() % 20 == 0) throb = {static_cast<float>(rng.in(-50.0, 50.0)), static_cast<float>(rng.in(-50.0, 50.0)), 0.0f};
            if (rng.next() % 300 == 0) throb = {nan, 1.0f, 0.0f};
            Vec3 off{};
            const bool moving = jiggle_point(set, reach, height, 1.0f, st, at, here, seconds, off, throb);
            ++steps;
            const bool finite = std::isfinite(st.offset.x) && std::isfinite(st.offset.y) && std::isfinite(st.offset.z) &&
                                std::isfinite(st.velocity.x) && std::isfinite(st.velocity.y) && std::isfinite(st.velocity.z);
            if (!finite || (moving && !(std::isfinite(off.x) && std::isfinite(off.y) && std::isfinite(off.z)))) ++not_finite;
            const float now_most = reach * std::max({std::fabs(at.scale.x), std::fabs(at.scale.y), std::fabs(at.scale.z)}) *
                                   std::clamp(std::isfinite(set.amount) ? set.amount : 1.0f, 0.0f, 3.0f);
            if (finite && length(st.offset) > now_most * 1.001f + 1e-6f) ++out_of_reach;
        }
    }
    std::printf("    %zu steps: %zu not finite, %zu out of reach\n", steps, not_finite, out_of_reach);
    GIANT_CHECK(not_finite == 0 && out_of_reach == 0);
}

GIANT_TEST("jiggle: stressed, a stop swings it as far and as long at 20 to 240 frames a second, and through a hitch") {
    // Walking at 1.4 m/s for 2 s, stopping dead, then standing: its biggest swing and when it is at rest.
    const auto stop = [](double fps, double hitch_at, float size, double& most, double& settled) {
        JiggleSettings set;
        world::Transform at;
        at.scale = {size, size, size};
        JiggleState st;
        const Vec3 here{0.0f, 1.4f, 0.1f};
        Vec3 off{};
        jiggle_point(set, 0.03f, 1.7f, 1.0f, st, at, here, 0.0, off);
        most = 0.0;
        settled = -1.0;
        double t = 0.0;
        while (t < 80.0) {
            double dt = 1.0 / fps;
            if (hitch_at > 0.0 && t < hitch_at && t + dt >= hitch_at) dt = 0.5; // (one frame takes half a second)
            const double walking = std::clamp(2.0 - t, 0.0, dt);
            at.position.x += 1.4 * static_cast<double>(size) * walking;
            t += dt;
            const bool moving = jiggle_point(set, 0.03f, 1.7f, 1.0f, st, at, here, dt, off);
            if (t > 2.0) {
                const double o = moving ? static_cast<double>(length(off)) : 0.0;
                most = std::max(most, o);
                if (moving) settled = -1.0;
                else if (settled < 0.0) settled = t - 2.0;
            }
        }
    };
    double most60 = 0.0, settled60 = 0.0;
    stop(60.0, 0.0, 1.0f, most60, settled60);
    std::printf("    60 fps: swing %.4f m, at rest after %.2f s\n", most60, settled60);
    GIANT_CHECK(most60 > 0.005 && settled60 > 0.0);
    for (const double fps : {20.0, 30.0, 144.0, 240.0}) {
        double most = 0.0, settled = 0.0;
        stop(fps, 0.0, 1.0f, most, settled);
        std::printf("    %.0f fps: swing %.4f m, at rest after %.2f s\n", fps, most, settled);
        GIANT_CHECK(std::fabs(most - most60) < 0.15 * most60 && settled > 0.0 && std::fabs(settled - settled60) < 0.5 + 0.2 * settled60);
    }
    // A half-second hitch just after the stop: no bigger a swing, and it still comes to rest.
    double most_hitch = 0.0, settled_hitch = 0.0;
    stop(60.0, 2.1, 1.0f, most_hitch, settled_hitch);
    std::printf("    hitch: swing %.4f m, at rest after %.2f s\n", most_hitch, settled_hitch);
    GIANT_CHECK(most_hitch <= most60 * 1.05 && settled_hitch > 0.0);
    // A giant 100 times as tall: as far for her size, and at rest again; a 1 cm doll the same.
    for (const float size : {100.0f, 0.006f}) {
        double most = 0.0, settled = 0.0;
        stop(60.0, 0.0, size, most, settled);
        // (Its offset is in model space: her size undone.)
        std::printf("    size %g: swing %.5f of 0.03 (model), at rest after %.2f s\n", static_cast<double>(size), most, settled);
        GIANT_CHECK(most <= 0.03 * 1.001 && settled > 0.0);
    }
}

GIANT_TEST("jiggle: stressed, a kick every frame for 10 s stays within reach and settles after; ten thousand points cost little") {
    JiggleSettings set;
    world::Transform at;
    JiggleState st;
    const Vec3 here{0.0f, 1.4f, 0.1f};
    Vec3 off{};
    jiggle_point(set, 0.03f, 1.7f, 1.0f, st, at, here, 0.0, off);
    float most = 0.0f;
    for (int f = 0; f < 600; ++f) {
        jiggle_point(set, 0.03f, 1.7f, 1.0f, st, at, here, 1.0 / 60.0, off, {3.0f, 3.0f, 0.0f});
        most = std::max(most, length(st.offset));
    }
    bool rest = false;
    double t = 0.0;
    for (int f = 0; f < 60 * 20 && !rest; ++f, t += 1.0 / 60.0) rest = !jiggle_point(set, 0.03f, 1.7f, 1.0f, st, at, here, 1.0 / 60.0, off);
    std::printf("    kicked every frame: most %.4f m (reach 0.03), at rest %.2f s after\n", static_cast<double>(most), t);
    GIANT_CHECK(most <= 0.03f * 1.001f && rest && t < 15.0);
    // Cost: ten thousand points (a crowd of soft characters) each posed for 600 frames at 60 a second.
    std::vector<JiggleState> many(10000);
    std::vector<world::Transform> where(many.size());
    for (usize i = 0; i < many.size(); ++i) where[i].position.x = static_cast<double>(i);
    const auto began = std::chrono::steady_clock::now();
    float sum = 0.0f;
    for (int f = 0; f < 600; ++f) {
        for (usize i = 0; i < many.size(); ++i) {
            where[i].position.z += (f % 120 < 60 ? 0.02 : 0.0); // walk, stop, walk
            Vec3 o{};
            if (jiggle_point(set, 0.03f, 1.7f, 1.0f, many[i], where[i], here, 1.0 / 60.0, o)) sum += length(o);
        }
    }
    const double ns = std::chrono::duration<double, std::nano>(std::chrono::steady_clock::now() - began).count() / (600.0 * 10000.0);
    std::printf("    %.0f ns a point a frame at 60 fps (sum %g)\n", ns, static_cast<double>(sum));
    GIANT_CHECK(std::isfinite(sum) && sum > 0.0f); // (they did swing)
}

GIANT_TEST("jiggle: a growth pulse's swell scaling a soft part's anchor joint does not jolt its spring") {
    // A thigh part anchored on a twist joint, the rig in centimetres (a unit scale at bind).
    anim::Skeleton s;
    s.names = {"CC_Base_L_ThighTwist01"};
    s.parents = {-1};
    const Mat4 bind = mat4_from_transform({0.1f, 0.9f, 0.0f}, Quat{}, {0.01f, 0.01f, 0.01f});
    s.inverse_bind = {anim::affine_inverse(bind)};
    geometry::SoftPart part;
    part.name = "thigh_l";
    part.anchor = 0;
    part.middle = {0.1f, 0.7f, 0.05f}; // (0.2 m under the joint)
    part.unit = 0.02f;
    part.reach = 0.012f;
    part.pace = 1.0f;
    part.morph[0] = 0;
    part.morph[1] = 1;
    part.morph[2] = 2;
    const std::vector<geometry::SoftPart> parts{part};
    std::vector<float> morphs(3, 0.0f);
    std::vector<JiggleState> st;
    world::Transform at;
    std::vector<Mat4> model{bind};
    jiggle_soft_parts({}, s, parts, st, at, model, morphs, {}, 0.0);
    // The pulse swells the joint 1.45 times over 60 ms (as GrowthPulses' swell does), the pose
    // without it given: no swing. (Taken as motion, it swings out.)
    const auto swelled = [&](bool given) {
        std::vector<JiggleState> fresh;
        std::vector<Mat4> m{bind};
        const std::vector<Mat4> plain{bind};
        jiggle_soft_parts({}, s, parts, fresh, at, m, morphs, {}, 0.0);
        float most = 0.0f;
        for (int f = 1; f <= 120; ++f) {
            const float swell = 1.0f + 0.45f * (1.0f - std::exp(-static_cast<float>(f) / 120.0f / 0.06f));
            m[0] = mat4_from_transform({0.1f, 0.9f, 0.0f}, Quat{}, {0.01f * swell, 0.01f * swell, 0.01f * swell});
            jiggle_soft_parts({}, s, parts, fresh, at, m, morphs, {}, 1.0 / 120.0, {}, 0.0f, given ? std::span<const Mat4>(plain) : std::span<const Mat4>{});
            most = std::max({most, std::fabs(morphs[0]), std::fabs(morphs[1]), std::fabs(morphs[2])});
        }
        return most;
    };
    const float with = swelled(true), without = swelled(false);
    std::printf("    swelled anchor: most weight %.4f (taken as motion: %.4f)\n", static_cast<double>(with), static_cast<double>(without));
    GIANT_CHECK(with < 0.01f && without > 0.1f);
    // Moved as a body moves, it still swings.
    jiggle_soft_parts({}, s, parts, st, at, model, morphs, {}, 1.0 / 120.0);
    at.position.y += 0.02;
    jiggle_soft_parts({}, s, parts, st, at, model, morphs, {}, 1.0 / 120.0);
    GIANT_CHECK(std::fabs(morphs[1]) > 0.05f);
}

GIANT_TEST("jiggle: a giant played at a person's pace (scaled, not grown) swings as a person does, not held at its reach") {
    // A walk's bounce: 5 mm up and down twice a second at her size, for 4 s, 100 times as tall.
    const auto bounce = [](float size, float tempo) {
        JiggleSettings set;
        world::Transform at;
        at.scale = {size, size, size};
        JiggleState st;
        const Vec3 here{0.0f, 1.4f, 0.1f};
        Vec3 off{};
        jiggle_point(set, 0.03f, 1.7f, 1.0f, st, at, here, 0.0, off, {}, tempo);
        float most = 0.0f;
        for (int f = 1; f <= 480; ++f) {
            const double t = f / 120.0;
            at.position.y = 0.005 * static_cast<double>(size) * std::sin(6.2831853 * 2.0 * tempo * t);
            if (jiggle_point(set, 0.03f, 1.7f, 1.0f, st, at, here, 1.0 / 120.0, off, {}, tempo)) most = std::max(most, length(off));
        }
        return most / 0.03f; // (of its reach: off is in model space)
    };
    const float person = bounce(1.0f, 1.0f), scaled = bounce(100.0f, 1.0f), grown = bounce(100.0f, 0.1f);
    std::printf("    of its reach: person %.2f, scaled giant %.2f, grown giant (a tenth the pace) %.2f\n", static_cast<double>(person),
                static_cast<double>(scaled), static_cast<double>(grown));
    GIANT_CHECK(std::fabs(scaled - person) < 0.05f && std::fabs(grown - person) < 0.15f && person < 0.9f);
}

GIANT_TEST("jiggle: a kick after standing still a while (posed again only now) lands now, not a quarter second of swing at once") {
    JiggleSettings set;
    world::Transform at;
    JiggleState st;
    const Vec3 here{0.1f, 0.75f, 0.0f};
    Vec3 off{};
    jiggle_point(set, 0.02f, 1.7f, 1.4f, st, at, here, 0.0, off);
    // Not posed for 1.85 s (at rest), then a pulse's kick: this frame it has barely moved.
    jiggle_point(set, 0.02f, 1.7f, 1.4f, st, at, here, 1.85, off, {0.6f, 0.9f, 0.0f});
    const float first = length(st.offset) / 0.02f;
    float most = 0.0f;
    for (int f = 0; f < 120; ++f) {
        jiggle_point(set, 0.02f, 1.7f, 1.4f, st, at, here, 1.0 / 120.0, off);
        most = std::max(most, length(st.offset) / 0.02f);
    }
    std::printf("    kicked after 1.85 s still: first frame %.2f of its reach, then up to %.2f\n", static_cast<double>(first),
                static_cast<double>(most));
    GIANT_CHECK(first < 0.05f && most > 0.3f);
}

GIANT_TEST("jiggle: her clip slowed or paused mid-swing keeps the swing as far, not flung to its reach") {
    // A giant 100 times as tall, played at a person's pace, kicked; then her clip slows to 0.3 or stops.
    const auto peak = [](float later) {
        JiggleSettings set;
        world::Transform at;
        at.scale = {100.0f, 100.0f, 100.0f};
        JiggleState st;
        const Vec3 here{0.0f, 1.4f, 0.1f};
        Vec3 off{};
        jiggle_point(set, 0.03f, 1.7f, 1.0f, st, at, here, 0.0, off, {}, 1.0f);
        jiggle_point(set, 0.03f, 1.7f, 1.0f, st, at, here, 1.0 / 60.0, off, {0.3f, 0.0f, 0.0f}, 1.0f);
        float most = 0.0f;
        for (int f = 0; f < 60 * 60; ++f) {
            const float tempo = f < 3 ? 1.0f : later;
            jiggle_point(set, 0.03f, 1.7f, 1.0f, st, at, here, 1.0 / 60.0, off, {}, tempo);
            most = std::max(most, length(st.offset) / (0.03f * 100.0f));
        }
        return most;
    };
    const float same = peak(1.0f), slowed = peak(0.3f), paused = peak(0.0f);
    std::printf("    peak of its reach: same pace %.3f, slowed %.3f, paused %.3f\n", static_cast<double>(same), static_cast<double>(slowed),
                static_cast<double>(paused));
    GIANT_CHECK(slowed < same * 1.2f && paused < same * 1.2f && paused < 0.9f);
}

GIANT_TEST("jiggle: a grown giant's sudden stop swings as far as a person's (her slower pace, the same pull)") {
    // Walking 1.4 m/s at a person's size (sqrt(size) faster grown, her clips a 1 / sqrt(size) pace),
    // then stopped dead in one frame: a probe's stop. Grown or not, as far of its reach.
    const auto stop = [](float size) {
        JiggleSettings set;
        world::Transform at;
        at.scale = {size, size, size};
        JiggleState st;
        const Vec3 here{0.0f, 1.0f, 0.12f};
        Vec3 off{};
        const float tempo = 1.0f / std::sqrt(size);
        const double v = 1.4 * std::sqrt(static_cast<double>(size));
        jiggle_point(set, 0.1f, 1.7f, 1.0f, st, at, here, 0.0, off, {}, tempo);
        float most = 0.0f;
        // (Walking long enough for its start's swing to settle: 4 s at a person's pace.)
        const int walk = static_cast<int>(240.0f * std::sqrt(size)), all = walk + static_cast<int>(600.0f * std::sqrt(size));
        for (int f = 1; f <= all; ++f) {
            if (f <= walk) at.position.z += v / 60.0;
            jiggle_point(set, 0.1f, 1.7f, 1.0f, st, at, here, 1.0 / 60.0, off, {}, tempo);
            if (f > walk) most = std::max(most, length(st.offset) / (0.1f * size));
        }
        return most;
    };
    const float person = stop(1.0f), ten = stop(10.0f), hundred = stop(100.0f);
    std::printf("    stop's swing of its reach: person %.2f, grown 10x %.2f, grown 100x %.2f\n", static_cast<double>(person),
                static_cast<double>(ten), static_cast<double>(hundred));
    GIANT_CHECK(person < 0.95f && std::fabs(ten - person) < 0.1f && std::fabs(hundred - person) < 0.1f);
}
