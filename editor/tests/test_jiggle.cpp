// Jiggle (src/jiggle.h): soft joints found by name, lagging the body and springing back, slower
// and as far for her size on a giant, at rest again when the body is.
#include "../src/jiggle.h"

#include "giant_test.h"

#include <cmath>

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
