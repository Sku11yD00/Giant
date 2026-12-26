// Animation: clips sampled (linear, step, cubic; clamped and between keys),
// poses blended, joints' matrices, skinning, bounds, and the player's
// looping, fades, held blends and speeds.
#include "giant/anim/player.h"
#include "giant/anim/skeleton.h"

#include "giant_test.h"

#include <cmath>
#include <numbers>
#include <string>
#include <vector>

using namespace giant;
using namespace giant::anim;

namespace {

constexpr float k_half_pi = 0.5f * std::numbers::pi_v<float>;

bool near(const Vec3& a, const Vec3& b, float tolerance = 1e-4f) {
    return std::fabs(a.x - b.x) <= tolerance && std::fabs(a.y - b.y) <= tolerance && std::fabs(a.z - b.z) <= tolerance;
}

// An arm: a shoulder at the origin and an elbow 1 m up it; bound as it rests.
Skeleton arm() {
    Skeleton s;
    s.names = {"shoulder", "elbow"};
    s.parents = {-1, 0};
    s.rest = {JointTransform{}, JointTransform{{0.0f, 1.0f, 0.0f}}};
    s.inverse_bind = {Mat4{}, affine_inverse(mat4_from_transform({0.0f, 1.0f, 0.0f}, {}, {1.0f, 1.0f, 1.0f}))};
    return s;
}

Vec4 q4(const Quat& q) { return {q.x, q.y, q.z, q.w}; }

// The elbow turning a quarter about z over a second.
Clip bend() {
    Clip c;
    c.name = "bend";
    c.duration = 1.0f;
    Channel ch;
    ch.joint = 1;
    ch.path = Path::rotation;
    ch.times = {0.0f, 1.0f};
    ch.values = {q4({}), q4(quat_from_axis_angle({0.0f, 0.0f, 1.0f}, k_half_pi))};
    c.channels.push_back(ch);
    return c;
}

// The shoulder jumping 1 m along x at half a second (a step).
Clip hop() {
    Clip c;
    c.name = "hop";
    c.duration = 2.0f;
    Channel ch;
    ch.joint = 0;
    ch.path = Path::translation;
    ch.interpolation = Interpolation::step;
    ch.times = {0.0f, 0.5f, 2.0f};
    ch.values = {{0, 0, 0, 0}, {1, 0, 0, 0}, {2, 0, 0, 0}};
    c.channels.push_back(ch);
    return c;
}

struct Posed {
    std::vector<JointTransform> local;
    std::vector<Mat4> model;
    std::vector<Mat4> skin;
};

Posed pose(const Skeleton& s, const Clip* clip, float time) {
    Posed p;
    p.local.resize(s.size());
    p.model.resize(s.size());
    p.skin.resize(s.size());
    if (clip != nullptr) {
        sample(s, *clip, time, p.local);
    } else {
        p.local = s.rest;
    }
    model_matrices(s, p.local, p.model);
    skin_matrices(s, p.model, p.skin);
    return p;
}

Vec3 hand(const Posed& p) { return skin_point(p.skin, {1, 0, 0, 0}, {255, 0, 0, 0}, {0.0f, 2.0f, 0.0f}); }

} // namespace

GIANT_TEST("anim: a linear rotation bends the arm; clamped before and after; the rest pose binds") {
    const Skeleton s = arm();
    GIANT_CHECK(validate(s).empty());
    const Clip c = bend();
    GIANT_CHECK(validate(c, s).empty());
    // Bound as it rests: skinning moves nothing.
    const Posed rest = pose(s, nullptr, 0.0f);
    GIANT_CHECK(near(hand(rest), {0.0f, 2.0f, 0.0f}));
    // A quarter turn at the elbow: the hand (1 m past it) points along -x.
    GIANT_CHECK(near(hand(pose(s, &c, 1.0f)), {-1.0f, 1.0f, 0.0f}));
    // Halfway: an eighth of a turn, at constant angular speed.
    const float r = std::sqrt(0.5f);
    GIANT_CHECK(near(hand(pose(s, &c, 0.5f)), {-r, 1.0f + r, 0.0f}));
    // Before and after the keys: held at them.
    GIANT_CHECK(near(hand(pose(s, &c, -3.0f)), {0.0f, 2.0f, 0.0f}));
    GIANT_CHECK(near(hand(pose(s, &c, 9.0f)), {-1.0f, 1.0f, 0.0f}));
    // A point half on each joint, at the elbow's height: between their moves.
    const Posed bent = pose(s, &c, 1.0f);
    const Vec3 mid = skin_point(bent.skin, {0, 1, 0, 0}, {128, 127, 0, 0}, {0.0f, 1.0f, 0.0f});
    GIANT_CHECK(near(mid, {0.0f, 1.0f, 0.0f}));
    // A normal along +y on the forearm turns with it.
    GIANT_CHECK(near(skin_direction(bent.skin, {1, 0, 0, 0}, {255, 0, 0, 0}, {0.0f, 1.0f, 0.0f}), {-1.0f, 0.0f, 0.0f}));
}

GIANT_TEST("anim: step keys hold until the next; cubic keys follow their tangents") {
    const Skeleton s = arm();
    const Clip h = hop();
    GIANT_CHECK(validate(h, s).empty());
    std::vector<JointTransform> local(2);
    sample(s, h, 0.49f, local);
    GIANT_CHECK(local[0].translation.x == 0.0f);
    sample(s, h, 0.5f, local);
    GIANT_CHECK(local[0].translation.x == 1.0f);
    sample(s, h, 1.9f, local);
    GIANT_CHECK(local[0].translation.x == 1.0f);
    sample(s, h, 2.0f, local);
    GIANT_CHECK(local[0].translation.x == 2.0f);
    // The elbow untouched: its rest place.
    GIANT_CHECK(near(local[1].translation, {0.0f, 1.0f, 0.0f}));
    // Cubic: 0 to 2 over two seconds. Flat tangents: halfway is 1. Tangents
    // of 1 m/s in and out (a straight line): every point on the line.
    Clip c;
    c.name = "wave";
    c.duration = 2.0f;
    Channel ch;
    ch.joint = 0;
    ch.path = Path::translation;
    ch.interpolation = Interpolation::cubic;
    ch.times = {0.0f, 2.0f};
    ch.values = {{}, {0, 0, 0, 0}, {}, {}, {2, 0, 0, 0}, {}};
    c.channels.push_back(ch);
    GIANT_CHECK(validate(c, s).empty());
    sample(s, c, 1.0f, local);
    GIANT_CHECK(std::fabs(local[0].translation.x - 1.0f) < 1e-5f);
    sample(s, c, 0.5f, local);
    GIANT_CHECK(local[0].translation.x < 0.5f); // eases in
    c.channels[0].values = {{1, 0, 0, 0}, {0, 0, 0, 0}, {1, 0, 0, 0}, {1, 0, 0, 0}, {2, 0, 0, 0}, {1, 0, 0, 0}};
    for (const float t : {0.25f, 0.5f, 1.3f}) {
        sample(s, c, t, local);
        GIANT_CHECK(std::fabs(local[0].translation.x - t) < 1e-5f);
    }
    // Bad clips are refused.
    Clip bad = c;
    bad.channels[0].values.pop_back();
    GIANT_CHECK(!validate(bad, s).empty());
    bad = c;
    bad.channels[0].times = {1.0f, 1.0f};
    GIANT_CHECK(!validate(bad, s).empty());
    bad = c;
    bad.channels[0].joint = 2;
    GIANT_CHECK(!validate(bad, s).empty());
    bad = c;
    bad.duration = 4000.0f;
    GIANT_CHECK(!validate(bad, s).empty());
    Skeleton wrong = s;
    wrong.parents = {1, -1}; // a child before its parent
    GIANT_CHECK(!validate(wrong).empty());
    wrong = s;
    wrong.names.pop_back();
    GIANT_CHECK(!validate(wrong).empty());
}

GIANT_TEST("anim: blends take the shorter way; matrices invert and come apart again") {
    const Quat a = quat_from_axis_angle({0.0f, 1.0f, 0.0f}, 0.2f);
    const Quat b = quat_from_axis_angle({0.0f, 1.0f, 0.0f}, 0.6f);
    const Quat b_flipped{-b.x, -b.y, -b.z, -b.w}; // the same rotation
    std::vector<JointTransform> pa{{{0, 0, 0}, a, {1, 1, 1}}}, pb{{{2, 0, 0}, b_flipped, {3, 3, 3}}}, out(1);
    blend(pa, pb, 0.5f, out);
    GIANT_CHECK(near(out[0].translation, {1.0f, 0.0f, 0.0f}) && near(out[0].scale, {2.0f, 2.0f, 2.0f}));
    const Vec3 turned = rotate(out[0].rotation, {1.0f, 0.0f, 0.0f});
    GIANT_CHECK(near(turned, rotate(quat_from_axis_angle({0.0f, 1.0f, 0.0f}, 0.4f), {1.0f, 0.0f, 0.0f}), 1e-3f));
    blend(pa, pb, 0.0f, out);
    GIANT_CHECK(out[0].translation.x == 0.0f);
    blend(pa, pb, 1.0f, out);
    GIANT_CHECK(out[0].translation.x == 2.0f);
    // Inverse and decomposition round trips (a mirror into -x scale).
    const JointTransform t{{1.0f, -2.0f, 3.5f}, quat_from_axis_angle({1.0f, 2.0f, 0.5f}, 1.1f), {-0.5f, 2.0f, 1.5f}};
    const Mat4 m = to_matrix(t);
    const Mat4 back = m * affine_inverse(m);
    for (int r = 0; r < 4; ++r) {
        for (int c = 0; c < 4; ++c) GIANT_CHECK(std::fabs(back.at(r, c) - (r == c ? 1.0f : 0.0f)) < 1e-5f);
    }
    const JointTransform d = decompose(m);
    const Mat4 again = to_matrix(d);
    for (int i = 0; i < 16; ++i) GIANT_CHECK(std::fabs(again.m[i] - m.m[i]) < 1e-4f);
    GIANT_CHECK(near(d.translation, t.translation) && d.scale.x < 0.0f);
    const Mat4 none = affine_inverse(mat4_from_transform({}, {}, {0.0f, 1.0f, 1.0f}));
    GIANT_CHECK(none.m[0] == 1.0f && none.m[5] == 1.0f); // no inverse: the identity
}

GIANT_TEST("anim: pose bounds hold every vertex, in any pose and at any scale") {
    Skeleton s = arm();
    s.root = mat4_from_transform({100.0f, 0.0f, 0.0f}, {}, {50.0f, 50.0f, 50.0f}); // a giant, moved
    // Vertices up the arm: the upper arm on the shoulder, the forearm on the
    // elbow, the middle shared.
    struct V {
        Vec3 p;
        std::array<u16, 4> j;
        std::array<u8, 4> w;
    };
    const std::vector<V> verts{{{0.2f, 0.0f, 0.0f}, {0, 0, 0, 0}, {255, 0, 0, 0}},
                               {{-0.2f, 0.5f, 0.1f}, {0, 0, 0, 0}, {255, 0, 0, 0}},
                               {{0.2f, 1.0f, 0.0f}, {0, 1, 0, 0}, {100, 155, 0, 0}},
                               {{0.0f, 2.0f, 0.0f}, {1, 0, 0, 0}, {255, 0, 0, 0}},
                               {{0.3f, 1.6f, -0.2f}, {1, 0, 0, 0}, {255, 0, 0, 0}}};
    // Joint radii as the import works them out: from the joint's bound place.
    std::vector<float> radius(2, 0.0f);
    const Vec3 bound[2] = {{0.0f, 0.0f, 0.0f}, {0.0f, 1.0f, 0.0f}};
    for (const V& v : verts) {
        for (usize k = 0; k < 4; ++k) {
            if (v.w[k] > 0) radius[v.j[k]] = std::max(radius[v.j[k]], length(v.p - bound[v.j[k]]));
        }
    }
    const Clip c = bend();
    for (const float t : {0.0f, 0.3f, 1.0f}) {
        const Posed p = pose(s, &c, t);
        const Bounds b = pose_bounds(p.model, p.skin, radius);
        GIANT_CHECK(b.radius > 0.0f);
        for (const V& v : verts) {
            const Vec3 at = skin_point(p.skin, v.j, v.w, v.p);
            GIANT_CHECK(length(at - b.center) <= b.radius * 1.0001f);
        }
        GIANT_CHECK(b.radius < 200.0f); // about 2 m of arm at 50 times
    }
    const Posed p = pose(s, nullptr, 0.0f);
    GIANT_CHECK(pose_bounds(p.model, p.skin, std::vector<float>(2, 0.0f)).radius == 0.0f);
    // Shear: a stretched parent and a turned child. The vertex a metre from
    // the child lands two metres out; the bounds still hold it.
    Skeleton sheared;
    sheared.names = {"a", "b"};
    sheared.parents = {-1, 0};
    sheared.rest = {JointTransform{{}, {}, {2.0f, 1.0f, 1.0f}},
                    JointTransform{{}, quat_from_axis_angle({0.0f, 0.0f, 1.0f}, 0.25f * std::numbers::pi_v<float>)}};
    sheared.inverse_bind = {Mat4{}, Mat4{}};
    const Posed q = pose(sheared, nullptr, 0.0f);
    const std::vector<float> reach{0.0f, 1.0f};
    const Bounds b = pose_bounds(q.model, q.skin, reach);
    const float r = std::sqrt(0.5f);
    const Vec3 v = skin_point(q.skin, {1, 0, 0, 0}, {255, 0, 0, 0}, {r, -r, 0.0f});
    GIANT_CHECK(std::fabs(length(v) - 2.0f) < 1e-4f && length(v - b.center) <= b.radius);
}

GIANT_TEST("anim: the player loops, holds, fades, blends in step, and runs at its speed") {
    const Skeleton s = arm();
    std::vector<Clip> clips{bend(), hop()};
    PoseScratch scratch;
    std::vector<JointTransform> local(2);
    AnimationPlayer player;
    // Nothing playing: the rest pose.
    player.evaluate(s, clips, scratch, local);
    GIANT_CHECK(local == s.rest);
    // Looping: 1.25 s into a 1 s clip is a quarter in.
    player.play(s, clips, 0);
    player.advance(1.25f, clips);
    GIANT_CHECK(std::fabs(player.main().time - 0.25f) < 1e-5f);
    // Once: held at the end.
    player.play(s, clips, 0, 0.0f, false);
    player.advance(5.0f, clips);
    GIANT_CHECK(player.main().time == 1.0f);
    // Twice as fast; paused; backwards wraps.
    player.play(s, clips, 1);
    player.set_speed(2.0f);
    player.advance(0.5f, clips);
    GIANT_CHECK(std::fabs(player.main().time - 1.0f) < 1e-5f);
    player.set_paused(true);
    player.advance(0.5f, clips);
    GIANT_CHECK(std::fabs(player.main().time - 1.0f) < 1e-5f);
    player.set_paused(false);
    player.set_speed(-1.0f);
    player.advance(1.5f, clips);
    GIANT_CHECK(std::fabs(player.main().time - 1.5f) < 1e-5f); // 1 - 1.5 wrapped into 2 s
    player.set_speed(1.0f);
    // A fade from hop (at x = 1) to bend over a second: halfway, half each.
    player.set_time(1.0f, clips);
    player.play(s, clips, 0, 1.0f);
    GIANT_CHECK(player.other().clip == 1 && player.other_weight() == 1.0f);
    player.advance(0.5f, clips);
    GIANT_CHECK(std::fabs(player.other_weight() - 0.5f) < 1e-5f);
    player.evaluate(s, clips, scratch, local);
    GIANT_CHECK(std::fabs(local[0].translation.x - 0.5f) < 1e-5f); // hop's x = 1, bend's 0
    player.advance(0.6f, clips);
    GIANT_CHECK(player.other().clip == k_no_clip && player.other_weight() == 0.0f);
    // Held blend, in step: b's time keeps a's fraction.
    player.set_time(0.5f, clips);
    player.set_blend(clips, 0, 1, 0.25f, true);
    GIANT_CHECK(std::fabs(player.other().time - 1.0f) < 1e-5f); // in step at once
    player.set_time(0.0f, clips);
    player.advance(0.4f, clips);
    GIANT_CHECK(player.blending() && std::fabs(player.other().time - 0.8f) < 1e-5f);
    player.advance(5.0f, clips); // and on: still blended
    GIANT_CHECK(player.blending() && player.other_weight() == 0.25f);
    // A clip that is gone is dropped; stop is the rest pose.
    player.advance(0.1f, std::span<const Clip>(clips).first(1));
    GIANT_CHECK(player.other().clip == k_no_clip && player.main().clip == 0);
    player.stop();
    player.evaluate(s, clips, scratch, local);
    GIANT_CHECK(local == s.rest);
    // Bad numbers do nothing harmful.
    player.play(s, clips, 0, std::nanf(""), true, std::nanf(""));
    player.set_speed(std::nanf(""));
    player.advance(std::nanf(""), clips);
    GIANT_CHECK(player.main().time == 0.0f && player.speed() == 1.0f);
}

GIANT_TEST("anim: starting a clip mid-fade or from a blend never jumps; starts wrap into the clip") {
    const Skeleton s = arm();
    // Three clips holding the shoulder at x = 0, 1 and 2.
    std::vector<Clip> clips;
    for (int i = 0; i < 3; ++i) {
        Clip c;
        c.name = "at " + std::to_string(i);
        c.duration = 1.0f;
        Channel ch;
        ch.joint = 0;
        ch.times = {0.0f, 1.0f};
        ch.values = {{float(i), 0, 0, 0}, {float(i), 0, 0, 0}};
        c.channels.push_back(ch);
        clips.push_back(c);
    }
    PoseScratch scratch;
    std::vector<JointTransform> local(2);
    const auto x = [&](const AnimationPlayer& p) {
        p.evaluate(s, clips, scratch, local);
        return local[0].translation.x;
    };
    AnimationPlayer player;
    player.play(s, clips, 0);
    player.play(s, clips, 1, 1.0f);
    player.advance(0.5f, clips);
    GIANT_CHECK(std::fabs(x(player) - 0.5f) < 1e-5f);
    // Again, mid-fade: it carries on from where it stood.
    player.play(s, clips, 2, 1.0f);
    GIANT_CHECK(std::fabs(x(player) - 0.5f) < 1e-5f && player.fading());
    player.advance(0.5f, clips);
    GIANT_CHECK(std::fabs(x(player) - 1.25f) < 1e-5f); // halfway from 0.5 to 2
    player.advance(0.6f, clips);
    GIANT_CHECK(std::fabs(x(player) - 2.0f) < 1e-5f && !player.fading());
    // From a held blend: the same.
    player.set_blend(clips, 0, 2, 0.8f, false);
    GIANT_CHECK(std::fabs(x(player) - 1.6f) < 1e-5f);
    player.play(s, clips, 1, 1.0f);
    GIANT_CHECK(std::fabs(x(player) - 1.6f) < 1e-5f && !player.blending());
    player.advance(1.0f, clips);
    GIANT_CHECK(std::fabs(x(player) - 1.0f) < 1e-5f);
    // A start past a looping clip's end wraps into it; past a single play's, holds at its end.
    player.play(s, clips, 0, 0.0f, true, 1.25f);
    GIANT_CHECK(std::fabs(player.main().time - 0.25f) < 1e-5f);
    player.play(s, clips, 0, 0.0f, false, 7.0f);
    GIANT_CHECK(player.main().time == 1.0f);
    // A held blend loops even if its clip played once before; paused, b stays in step.
    player.set_blend(clips, 0, 1, 0.5f, true);
    GIANT_CHECK(player.main().loop);
    player.set_paused(true);
    player.set_time(0.5f, clips);
    player.advance(0.1f, clips);
    GIANT_CHECK(std::fabs(player.other().time - 0.5f) < 1e-5f);
    // A clip that is not there plays nothing.
    player.play(s, clips, 9);
    GIANT_CHECK(player.main().clip == k_no_clip && x(player) == 0.0f);
}

GIANT_TEST("anim: bone capsules fit round the vertices each joint moves most, along the way to its child") {
    const Skeleton s = arm(); // shoulder at 0, elbow at 1 m up
    std::vector<Vec3> points;
    std::vector<u16> dominant;
    // A tube 0.2 m round: the shoulder's from 0 to 1 m, the elbow's from 1 to 1.6 m.
    for (int k = 0; k <= 20; ++k) {
        const float y = static_cast<float>(k) * 0.08f;
        for (int a = 0; a < 8; ++a) {
            const float t = static_cast<float>(a) * k_pi / 4.0f;
            points.push_back({0.2f * std::cos(t), y, 0.2f * std::sin(t)});
            dominant.push_back(y < 1.0f ? 0 : 1);
        }
    }
    points.push_back({5.0f, 5.0f, 5.0f});
    dominant.push_back(9); // past the skeleton: no joint
    const std::vector<BoneCapsule> c = fit_capsules(s, points, dominant);
    GIANT_CHECK(c.size() == 2);
    if (c.size() != 2) return;
    // The shoulder's along +y to the elbow, its ends a radius in from the tube's.
    GIANT_CHECK(c[0].joint == 0 && std::fabs(c[0].radius - 0.2f) < 1e-3f);
    GIANT_CHECK(std::fabs(c[0].a.y - 0.2f) < 0.01f && std::fabs(c[0].b.y - (0.96f - 0.2f)) < 0.01f);
    GIANT_CHECK(std::fabs(c[0].a.x) < 1e-4f && std::fabs(c[0].b.z) < 1e-4f);
    // The elbow, an end joint, in its own space (from its joint): along its vertices, 0 to 0.6 m.
    GIANT_CHECK(c[1].joint == 1 && std::fabs(c[1].radius - 0.2f) < 1e-3f);
    GIANT_CHECK(c[1].a.y > 0.15f && c[1].b.y < 0.45f && c[1].b.y > c[1].a.y);
    // Too few vertices: none; mismatched sizes: none.
    GIANT_CHECK(fit_capsules(s, points, dominant, 1000).empty());
    GIANT_CHECK(fit_capsules(s, points, std::span<const u16>(dominant.data(), 3)).empty());
}

GIANT_TEST("anim: a part's hull holds the vertices it and the joints under it move most, flat faces kept flat, in its space") {
    const Skeleton s = arm(); // shoulder at 0, elbow (its child) at 1 m up
    std::vector<Vec3> points;
    std::vector<u16> dominant;
    // A box 0.4 by 0.2 by 0.6 m over the elbow (the elbow's vertices), a grid on each face; and the shoulder's,
    // below, left out of the elbow's hull but in the shoulder's (the elbow is under it).
    for (int i = 0; i <= 4; ++i) {
        for (int j = 0; j <= 4; ++j) {
            const float u = static_cast<float>(i) / 4.0f, v = static_cast<float>(j) / 4.0f;
            for (const Vec3 p : {Vec3{-0.2f + 0.4f * u, 1.0f, -0.3f + 0.6f * v}, Vec3{-0.2f + 0.4f * u, 1.2f, -0.3f + 0.6f * v},
                                 Vec3{-0.2f, 1.0f + 0.2f * u, -0.3f + 0.6f * v}, Vec3{0.2f, 1.0f + 0.2f * u, -0.3f + 0.6f * v}}) {
                points.push_back(p);
                dominant.push_back(1);
            }
        }
    }
    points.push_back({0.0f, 0.5f, 0.0f});
    dominant.push_back(0);
    // The shoulder's too: past the elbow (away from the shoulder, as a heel past the ankle, moved most by the
    // shin) and beside its box; past it but far out (a skirt's hem); and on the shoulder's side, by the box.
    points.push_back({0.28f, 1.1f, 0.0f});
    dominant.push_back(0);
    points.push_back({1.5f, 1.1f, 0.0f});
    dominant.push_back(0);
    points.push_back({0.28f, 0.97f, 0.0f});
    dominant.push_back(0);
    const BoneHull elbow = fit_hull(s, points, dominant, 1);
    GIANT_CHECK(elbow.joint == 1 && elbow.points.size() >= 8 && elbow.points.size() <= k_hull_directions);
    // In the elbow's space (its origin at 1 m up): the box from 0 to 0.2 m up, every corner in, nothing outside.
    Vec3 lo{1e9f, 1e9f, 1e9f}, hi{-1e9f, -1e9f, -1e9f};
    for (const Vec3& p : elbow.points) {
        lo = {std::min(lo.x, p.x), std::min(lo.y, p.y), std::min(lo.z, p.z)};
        hi = {std::max(hi.x, p.x), std::max(hi.y, p.y), std::max(hi.z, p.z)};
    }
    GIANT_CHECK(std::fabs(lo.x + 0.2f) < 1e-4f && std::fabs(hi.x - 0.2f) < 1e-4f && std::fabs(lo.y) < 1e-4f && std::fabs(hi.y - 0.2f) < 1e-4f &&
                std::fabs(lo.z + 0.3f) < 1e-4f && std::fabs(hi.z - 0.3f) < 1e-4f);
    // With the shoulder as its leg: only the one past the elbow beside its box.
    const BoneHull heeled = fit_hull(s, points, dominant, 1, 0);
    Vec3 hlo{1e9f, 1e9f, 1e9f}, hhi{-1e9f, -1e9f, -1e9f};
    for (const Vec3& p : heeled.points) {
        hlo = {std::min(hlo.x, p.x), std::min(hlo.y, p.y), std::min(hlo.z, p.z)};
        hhi = {std::max(hhi.x, p.x), std::max(hhi.y, p.y), std::max(hhi.z, p.z)};
    }
    GIANT_CHECK(!heeled.points.empty() && std::fabs(hhi.x - 0.28f) < 1e-4f && std::fabs(hlo.y) < 1e-4f && std::fabs(hhi.y - 0.2f) < 1e-4f);
    // The shoulder's holds the elbow's too (under it), and its own point below.
    const BoneHull shoulder = fit_hull(s, points, dominant, 0);
    float lowest = 1e9f;
    for (const Vec3& p : shoulder.points) lowest = std::min(lowest, p.y);
    GIANT_CHECK(!shoulder.points.empty() && std::fabs(lowest - 0.5f) < 1e-4f);
    // Flat (all in one plane), too few, a joint past the skeleton or mismatched sizes: none.
    std::vector<Vec3> flat;
    std::vector<u16> flat_dominant;
    for (int i = 0; i < 25; ++i) {
        flat.push_back({static_cast<float>(i % 5), 1.0f, static_cast<float>(i / 5)});
        flat_dominant.push_back(1);
    }
    GIANT_CHECK(fit_hull(s, flat, flat_dominant, 1).points.empty());
    GIANT_CHECK(fit_hull(s, points, dominant, 1, ~u32{0}, 1000).points.empty() && fit_hull(s, points, dominant, 7).points.empty());
    GIANT_CHECK(fit_hull(s, points, std::span<const u16>(dominant.data(), 3), 1).points.empty());
}

GIANT_TEST("anim: a foot's sole is the lowest of its skin over a level grid: a heel's tip and ball, not its arch; toes forward") {
    const Skeleton s = arm(); // the "foot" is the elbow, 1 m up
    std::vector<Vec3> points;
    std::vector<u16> dominant;
    // A high-heeled shoe, toes along +x, 8 cm wide: the ball and toes (x 0.05 to 0.2) and the heel's tip
    // (x -0.06 to -0.04) stand on y 0.9; the arch between (x -0.03 to 0.04) is 5 cm up; its top is flat at 1.0.
    // A grid of vertices 5 mm apart on each.
    for (int i = 0; i <= 52; ++i) {
        const float x = -0.06f + 0.005f * static_cast<float>(i);
        for (int k = 0; k <= 16; ++k) {
            const float z = -0.04f + 0.005f * static_cast<float>(k);
            const bool arch = x > -0.035f && x < 0.045f;
            points.push_back({x, arch ? 0.95f : 0.9f, z});
            dominant.push_back(1);
            points.push_back({x, 1.0f, z});
            dominant.push_back(1);
        }
    }
    const FootSole sole = fit_sole(s, points, dominant, 1, ~u32{0}, 26);
    GIANT_CHECK(sole.joint == 1 && sole.points.size() >= 26 * 8 && sole.points.size() <= 26 * 9);
    GIANT_CHECK(std::fabs(sole.cell - 0.26f / 26.0f) < 1e-4f);
    GIANT_CHECK(std::fabs(sole.forward.x - 1.0f) < 1e-4f && std::fabs(sole.forward.y) < 1e-4f && std::fabs(sole.forward.z) < 1e-4f);
    // In the foot's space: the heel's tip and ball 10 cm under it, the arch 5, nothing from the top.
    bool heel = false, ball = false, arch = false, top = false;
    for (const FootSole::Point& p : sole.points) {
        GIANT_CHECK(p.joint == 1);
        top = top || p.at.y > -0.01f;
        if (p.at.x < -0.045f) heel = heel || std::fabs(p.at.y + 0.1f) < 1e-4f;
        if (p.at.x > 0.1f) ball = ball || std::fabs(p.at.y + 0.1f) < 1e-4f;
        if (p.at.x > -0.02f && p.at.x < 0.03f) arch = arch || std::fabs(p.at.y + 0.05f) < 1e-4f;
        if (p.at.x > -0.02f && p.at.x < 0.03f) GIANT_CHECK(p.at.y > -0.06f);
    }
    GIANT_CHECK(heel && ball && arch && !top);
    // The toes the other way: the way flips with them (toes reach farther before the ankle than the heel behind).
    std::vector<Vec3> back = points;
    for (Vec3& p : back) p.x = -p.x;
    GIANT_CHECK(std::fabs(fit_sole(s, back, dominant, 1, ~u32{0}, 26).forward.x + 1.0f) < 1e-4f);
    // Too few, a joint past the skeleton, mismatched sizes: none.
    GIANT_CHECK(fit_sole(s, points, dominant, 1, ~u32{0}, k_sole_cells, 100000).points.empty());
    GIANT_CHECK(fit_sole(s, points, dominant, 7).points.empty());
    GIANT_CHECK(fit_sole(s, points, std::span<const u16>(dominant.data(), 3), 1).points.empty());
}

namespace {

// Morph target `target` going from `from` to `to` over a second.
Clip morph_clip(const char* name, u32 target, float from, float to) {
    Clip c;
    c.name = name;
    c.duration = 1.0f;
    Channel ch;
    ch.joint = target;
    ch.path = Path::morph;
    ch.times = {0.0f, 1.0f};
    ch.values = {{from, 0, 0, 0}, {to, 0, 0, 0}};
    c.channels.push_back(ch);
    return c;
}

} // namespace

GIANT_TEST("anim: morph weight channels sample, are checked against the mesh, and leave the pose alone") {
    const Skeleton s = arm();
    Clip c = morph_clip("smile", 1, 0.0f, 1.0f);
    c.channels.push_back(bend().channels[0]);
    GIANT_CHECK(validate(c, s, 2).empty());
    GIANT_CHECK(validate(c, s, 1).find("morph target") != std::string::npos);
    GIANT_CHECK(validate(c, s).find("morph target") != std::string::npos); // a mesh with none
    // Only its target moves; others keep what they had.
    std::vector<float> w{0.3f, 0.0f};
    sample_morphs(c, 0.25f, w);
    GIANT_CHECK(w[0] == 0.3f && std::fabs(w[1] - 0.25f) < 1e-6f);
    sample_morphs(c, 9.0f, w); // clamped
    GIANT_CHECK(w[1] == 1.0f);
    sample_morphs(c, std::nanf(""), w);
    GIANT_CHECK(w[1] == 0.0f);
    std::vector<float> one(1, 0.5f); // a target past the weights: skipped
    sample_morphs(c, 0.5f, one);
    GIANT_CHECK(one[0] == 0.5f);
    // The pose sampling ignores the morph channel (its joint 1 is not the elbow's).
    std::vector<JointTransform> local(2);
    sample(s, morph_clip("only", 1, 0.0f, 1.0f), 0.5f, local);
    GIANT_CHECK(local == s.rest);
}

GIANT_TEST("anim: the player's morph weights rest, play, fade and blend as the pose does") {
    const Skeleton s = arm();
    // Target 0 by clip 0 (0 to 1), target 1 by clip 1 (1 to 0); target 2 by none.
    std::vector<Clip> clips{morph_clip("a", 0, 0.0f, 1.0f), morph_clip("b", 1, 1.0f, 0.0f)};
    PoseScratch scratch;
    std::vector<float> w(3);
    AnimationPlayer player;
    const std::vector<float> rest{0.1f, 0.2f, 0.7f};
    // No rest weights set: nothing morphs (zeros).
    w = {9, 9, 9};
    player.evaluate_morphs(clips, scratch, w);
    GIANT_CHECK(w == std::vector<float>(3, 0.0f));
    player.set_morph_rest(rest);
    player.evaluate_morphs(clips, scratch, w);
    GIANT_CHECK(w == rest);
    // Playing a: its target follows it, the others rest.
    player.play(s, clips, 0);
    player.advance(0.5f, clips);
    player.evaluate_morphs(clips, scratch, w);
    GIANT_CHECK(std::fabs(w[0] - 0.5f) < 1e-6f && w[1] == 0.2f && w[2] == 0.7f);
    // Fading to b over a second, halfway: a's targets half back to rest, b's half in.
    player.play(s, clips, 1, 1.0f);
    player.advance(0.5f, clips);
    player.evaluate_morphs(clips, scratch, w);
    // a at 1.0 (looped 1.0 wraps to 0.0): sampled at its time.
    const float a0 = player.other().time;
    GIANT_CHECK(std::fabs(w[0] - (0.1f + (a0 - 0.1f) * 0.5f)) < 1e-5f);
    GIANT_CHECK(std::fabs(w[1] - (0.5f + (0.2f - 0.5f) * 0.5f)) < 1e-5f); // b at 0.5 is 0.5
    GIANT_CHECK(std::fabs(w[2] - 0.7f) < 1e-6f);
    // Starting again mid-fade: the weights shown are caught and carry on unchanged.
    const std::vector<float> before = w;
    player.play(s, clips, 0, 1.0f);
    player.evaluate_morphs(clips, scratch, w);
    for (usize i = 0; i < 3; ++i) GIANT_CHECK(std::fabs(w[i] - before[i]) < 1e-5f);
    player.advance(1.5f, clips);
    player.evaluate_morphs(clips, scratch, w);
    GIANT_CHECK(!player.fading() && std::fabs(w[0] - 0.5f) < 1e-5f && w[1] == 0.2f);
    // A held blend: a quarter b.
    player.set_time(0.0f, clips);
    player.set_blend(clips, 0, 1, 0.25f, false);
    player.set_time(0.0f, clips);
    player.evaluate_morphs(clips, scratch, w);
    const float b1 = 1.0f - player.other().time;
    GIANT_CHECK(std::fabs(w[0] - 0.75f * 0.0f - 0.25f * 0.1f) < 1e-5f);
    GIANT_CHECK(std::fabs(w[1] - (0.75f * 0.2f + 0.25f * b1)) < 1e-5f);
    // From the blend, a fade: no jump.
    const std::vector<float> held = w;
    player.play(s, clips, 1, 1.0f);
    player.evaluate_morphs(clips, scratch, w);
    for (usize i = 0; i < 3; ++i) GIANT_CHECK(std::fabs(w[i] - held[i]) < 1e-5f);
    // Fewer weights asked than targets: the first ones; more: zeros past them.
    std::vector<float> few(1), many(5, 9.0f);
    player.stop();
    player.evaluate_morphs(clips, scratch, few);
    player.evaluate_morphs(clips, scratch, many);
    GIANT_CHECK(few[0] == 0.1f && many[2] == 0.7f && many[3] == 0.0f && many[4] == 0.0f);
}

GIANT_TEST("anim: a clip of another file's skeleton is joined to a character's by joint name") {
    // The character: a root, a hip and two feet. The clip's file: the same rig with its joints in
    // another order, a joint the character lacks ("prop"), and a foot posed lower at rest.
    Skeleton character;
    character.names = {"root", "hip", "foot_l", "foot_r"};
    character.parents = {-1, 0, 1, 1};
    character.rest = {JointTransform{}, JointTransform{{0.0f, 1.0f, 0.0f}}, JointTransform{{0.1f, -1.0f, 0.0f}},
                      JointTransform{{-0.1f, -1.0f, 0.0f}}};
    character.inverse_bind.resize(4);
    Skeleton file;
    file.names = {"root", "prop", "hip", "foot_r", "foot_l"};
    file.parents = {-1, 0, 0, 2, 2};
    file.rest = {JointTransform{}, JointTransform{}, JointTransform{{0.0f, 1.0f, 0.0f}},
                 JointTransform{{-0.1f, -0.9f, 0.0f}}, JointTransform{{0.1f, -1.0f, 0.0f}}};
    file.inverse_bind.resize(5);

    Clip clip;
    clip.name = "walk";
    clip.duration = 1.0f;
    Channel hip;
    hip.joint = 2;
    hip.path = Path::translation;
    hip.times = {0.0f, 1.0f};
    hip.values = {{0.0f, 1.0f, 0.0f, 0.0f}, {0.0f, 1.0f, 1.5f, 0.0f}};
    Channel prop = hip;
    prop.joint = 1;
    Channel left = hip;
    left.joint = 4;
    left.values = {{0.1f, -1.0f, 0.0f, 0.0f}, {0.1f, -0.8f, 0.0f, 0.0f}};
    Channel smile;
    smile.joint = 0;
    smile.path = Path::morph;
    smile.times = {0.0f};
    smile.values = {{1.0f, 0.0f, 0.0f, 0.0f}};
    clip.channels = {hip, prop, left, smile};

    const Retargeted made = retarget_by_name(clip, file, character);
    GIANT_CHECK(map_joints_by_name(file, character).shared == 4); // all but the prop
    GIANT_CHECK(made.dropped == 2); // the prop's channel, and the morph weight with no target to go to
    GIANT_CHECK(made.clip.name == "walk" && made.clip.duration == 1.0f);
    GIANT_CHECK(validate(made.clip, character).empty());
    std::vector<JointTransform> pose(character.size());
    sample(character, made.clip, 1.0f, pose);
    GIANT_CHECK(near(pose[1].translation, {0.0f, 1.0f, 1.5f})); // the hip, moved by its name (the same height)
    // The feet keep the character's own build: the left foot's keyed translation and the right
    // foot's lower rest in the file are not hers.
    GIANT_CHECK(near(pose[2].translation, {0.1f, -1.0f, 0.0f}));
    GIANT_CHECK(near(pose[3].translation, {-0.1f, -1.0f, 0.0f}));

    // The morph weight goes to a target that is there.
    const std::vector<u32> morphs = {3};
    const Retargeted with_morphs = retarget_by_name(clip, file, character, morphs);
    GIANT_CHECK(with_morphs.dropped == 1);
    GIANT_CHECK(validate(with_morphs.clip, character, 4).empty());

    // A rig with no name in common has nothing to give.
    Skeleton other = file;
    other.names = {"a", "b", "c", "d", "e"};
    const Retargeted none = retarget_by_name(clip, other, character);
    GIANT_CHECK(map_joints_by_name(other, character).shared == 0);
    GIANT_CHECK(none.dropped == 4);
}

namespace {

// Hips `leg` metres up, over two legs of that length (each a thigh at the hips, its foot `leg` below).
Skeleton legs(float leg) {
    Skeleton s;
    s.names = {"root", "Hips", "LeftUpLeg", "LeftFoot", "RightUpLeg", "RightFoot"};
    s.parents = {-1, 0, 1, 2, 1, 4};
    s.rest = {JointTransform{}, JointTransform{{0.0f, leg, 0.0f}}, JointTransform{{0.1f, 0.0f, 0.0f}},
              JointTransform{{0.0f, -leg, 0.0f}}, JointTransform{{-0.1f, 0.0f, 0.0f}}, JointTransform{{0.0f, -leg, 0.0f}}};
    s.inverse_bind.resize(s.names.size());
    return s;
}

} // namespace

GIANT_TEST("anim: a clip from a rig of other proportions turns her joints and keeps her bone lengths, her hips' travel to her height") {
    // The file's rig has legs of 1 m; hers of 1.5 m. Its walk keys every joint's translation (as
    // exports do), the shin longer still, and the hips 2 m forward.
    const Skeleton file = legs(1.0f);
    const Skeleton her = legs(1.5f);
    Clip walk;
    walk.name = "walk";
    walk.duration = 1.0f;
    Channel hips;
    hips.joint = 1;
    hips.path = Path::translation;
    hips.times = {0.0f, 1.0f};
    hips.values = {{0.0f, 1.0f, 0.0f, 0.0f}, {0.0f, 1.0f, 2.0f, 0.0f}};
    Channel shin = hips;
    shin.joint = 3;
    shin.values = {{0.0f, -1.2f, 0.0f, 0.0f}, {0.0f, -1.2f, 0.0f, 0.0f}};
    Channel grow = hips;
    grow.joint = 2;
    grow.path = Path::scale;
    grow.values = {{2.0f, 2.0f, 2.0f, 0.0f}, {2.0f, 2.0f, 2.0f, 0.0f}};
    Channel bend;
    bend.joint = 2;
    bend.path = Path::rotation;
    bend.times = {0.0f, 1.0f};
    const float s = std::sqrt(0.5f);
    bend.values = {{0.0f, 0.0f, 0.0f, 1.0f}, {s, 0.0f, 0.0f, s}};
    walk.channels = {hips, shin, grow, bend};

    const JointMap map = map_joints_by_name(file, her);
    GIANT_CHECK(map.hips == 1 && std::fabs(map.hips_scale - 1.5f) < 1e-5f);
    const Retargeted made = retarget(walk, file, her, map);
    GIANT_CHECK(made.dropped == 0 && validate(made.clip, her).empty());
    std::vector<JointTransform> pose(her.size());
    sample(her, made.clip, 1.0f, pose);
    // Her shin keeps its 1.5 m and her thigh its scale; the thigh is turned as the file turns it.
    GIANT_CHECK(near(pose[3].translation, {0.0f, -1.5f, 0.0f}));
    GIANT_CHECK(near(pose[2].scale, {1.0f, 1.0f, 1.0f}));
    GIANT_CHECK(std::fabs(pose[2].rotation.x - s) < 1e-5f && std::fabs(pose[2].rotation.w - s) < 1e-5f);
    // Her hips travel 3 m, at her height (1.5 m), where the file's went 2 m at 1 m.
    GIANT_CHECK(near(pose[1].translation, {0.0f, 1.5f, 3.0f}));
    sample(her, made.clip, 0.0f, pose);
    GIANT_CHECK(near(pose[1].translation, {0.0f, 1.5f, 0.0f}));

    // A file of the same rig (her own walk exported apart) gives the same as her own clip.
    Clip own = walk;
    own.channels = {hips, bend};
    const Retargeted same = retarget_by_name(own, her, her);
    std::vector<JointTransform> mine(her.size());
    sample(her, own, 1.0f, mine);
    sample(her, same.clip, 1.0f, pose);
    for (usize j = 0; j < her.size(); ++j) {
        GIANT_CHECK(near(pose[j].translation, mine[j].translation) && near(Vec3{pose[j].rotation.x, pose[j].rotation.y, pose[j].rotation.z}, Vec3{mine[j].rotation.x, mine[j].rotation.y, mine[j].rotation.z}));
    }

    // Hips with no height to go by (at the root's level): the travel as the file has it.
    Skeleton flat = file;
    flat.rest[1].translation = {0.0f, 0.0f, 0.0f};
    GIANT_CHECK(map_joints_by_name(flat, her).hips_scale == 1.0f && map_joints_by_name(file, flat).hips_scale == 1.0f);
}

GIANT_TEST("anim: a joint name twice in an animation file: the first is used, the rest left out and counted") {
    Skeleton her = legs(1.0f);
    Skeleton file = her;
    file.names.push_back("LeftUpLeg"); // a second "LeftUpLeg", under the right foot
    file.parents.push_back(5);
    file.rest.push_back(JointTransform{});
    file.inverse_bind.emplace_back();
    Clip clip;
    clip.name = "kick";
    clip.duration = 1.0f;
    Channel first;
    first.joint = 2;
    first.path = Path::rotation;
    first.times = {0.0f};
    const float s = std::sqrt(0.5f);
    first.values = {{s, 0.0f, 0.0f, s}};
    Channel second = first;
    second.joint = 6;
    second.values = {{0.0f, s, 0.0f, s}};
    clip.channels = {first, second};
    const JointMap map = map_joints_by_name(file, her);
    GIANT_CHECK(map.duplicates == 1 && map.shared == 6 && map.joint_in_to[2] == 2 && map.joint_in_to[6] == k_no_joint);
    const Retargeted made = retarget(clip, file, her, map);
    GIANT_CHECK(made.dropped == 1 && validate(made.clip, her).empty());
    std::vector<JointTransform> pose(her.size());
    sample(her, made.clip, 0.0f, pose);
    GIANT_CHECK(std::fabs(pose[2].rotation.x - s) < 1e-5f && std::fabs(pose[2].rotation.y) < 1e-5f);
}
