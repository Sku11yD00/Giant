// Kicking: one leg drawn back and swung through to a height while the other
// foot stays where it stood, whatever the numbers.
#include "giant/anim/kick.h"

#include "giant_test.h"

#include <cmath>
#include <cstdio>
#include <limits>
#include <string>
#include <vector>

using namespace giant;
using namespace giant::anim;

namespace {

Vec3 place(const Mat4& m) { return {m.at(0, 3), m.at(1, 3), m.at(2, 3)}; }

float apart(const Vec3& a, const Vec3& b) { return length(a - b); }

// A person's hips, legs, feet and toes, facing +z, its left toward +x.
Skeleton legs(float size = 1.0f) {
    Skeleton s;
    const auto add = [&](const std::string& name, i32 parent, const Vec3& at) {
        s.names.push_back(name);
        s.parents.push_back(parent);
        s.rest.push_back(JointTransform{at * size});
        s.inverse_bind.push_back(Mat4{});
        return static_cast<i32>(s.parents.size() - 1);
    };
    const i32 hips = add("mixamorig:Hips", -1, {0.0f, 1.0f, 0.0f});
    add("mixamorig:Spine", hips, {0.0f, 0.3f, 0.0f});
    for (const bool left : {true, false}) {
        const std::string side = left ? "mixamorig:Left" : "mixamorig:Right";
        const i32 thigh = add(side + "UpLeg", hips, {left ? 0.1f : -0.1f, -0.05f, 0.0f});
        const i32 calf = add(side + "Leg", thigh, {0.0f, -0.44f, 0.0f});
        const i32 foot = add(side + "Foot", calf, {0.0f, -0.43f, 0.0f});
        add(side + "ToeBase", foot, {0.0f, -0.05f, 0.14f});
    }
    return s;
}

struct Posed {
    Skeleton skeleton;
    ReachJoints joints;
    std::vector<Mat4> rest;
    KickBuild build;
    std::vector<JointTransform> local;
    std::vector<Mat4> model;
    explicit Posed(float size = 1.0f) : skeleton(legs(size)), joints(find_reach_joints(skeleton)), rest(skeleton.size()) {
        model_matrices(skeleton, skeleton.rest, rest);
        build = kick_build(skeleton, joints, rest);
        model.resize(skeleton.size());
    }
    void kick(const KickGoal& goal) {
        local = skeleton.rest;
        model_matrices(skeleton, local, model);
        apply_kick(skeleton, joints, build, goal, local, model);
    }
    Vec3 foot(usize side) const { return place(model[joints.foot[side]]); }
};

} // namespace

GIANT_TEST("kick: a build has its legs' lengths, at any size; none without legs") {
    for (const float size : {1.0f, 0.01f, 100.0f}) {
        const Posed p(size);
        GIANT_CHECK(p.build.valid());
        GIANT_CHECK(std::fabs(p.build.leg - 0.87f * size) < 1e-3f * size && std::fabs(p.build.hip - 0.95f * size) < 1e-3f * size);
        GIANT_CHECK(std::fabs(p.build.ankle - 0.08f * size) < 1e-3f * size && std::fabs(p.build.foot - 0.189f * size) < 2e-3f * size);
    }
    Skeleton arm;
    arm.names = {"root"};
    arm.parents = {-1};
    arm.rest = {JointTransform{}};
    arm.inverse_bind = {Mat4{}};
    std::vector<Mat4> rest(1);
    GIANT_CHECK(!kick_build(arm, find_reach_joints(arm), rest).valid());
}

GIANT_TEST("kick: the foot goes where its swing says, the other stays planted and flat, no foot under the ground") {
    Posed p;
    for (const usize side : {usize{0}, usize{1}}) {
        for (float swing = k_kick_back; swing <= k_kick_highest; swing += 0.05f) {
            KickGoal g;
            g.side = side;
            g.weight = 1.0f;
            g.swing = swing;
            g.bend = swing < 0.3f ? 0.6f : 0.0f;
            g.over = 1.0f;
            g.lean = 0.3f;
            p.kick(g);
            const Vec3 stood = place(p.rest[p.joints.foot[1 - side]]);
            GIANT_CHECK(apart(p.foot(1 - side), stood) < 5e-3f);
            const Vec3 toes = place(p.model[p.joints.foot[1 - side] + 1]) - p.foot(1 - side);
            GIANT_CHECK(apart(toes, {0.0f, -0.05f, 0.14f}) < 5e-3f);
            GIANT_CHECK(p.foot(side).y > p.build.ankle - 1e-3f);
            // (Its hip has moved over the standing foot: the arc goes with it.)
            const Vec3 hip = place(p.model[p.joints.thigh[side]]);
            const Vec3 out = p.foot(side) - hip;
            GIANT_CHECK(length(out) <= p.build.leg + 1e-3f);
            if (swing > 0.6f) GIANT_CHECK(std::fabs(std::atan2(out.z, -out.y) - swing) < 0.05f);
            if (swing < -0.6f) GIANT_CHECK(out.z < -0.2f);
        }
    }
}

GIANT_TEST("kick: the ankle and the toes are where they are said to be, hips shifted, trunk leaning, knee bent, aside") {
    for (const float size : {1.0f, 0.01f, 50.0f}) {
        Posed p(size);
        float ankle = 0.0f, toes = 0.0f, aslant = 0.0f;
        for (const usize side : {usize{0}, usize{1}}) {
            for (float swing = k_kick_back; swing <= k_kick_highest; swing += 0.1f) {
                for (const float bend : {0.0f, 0.3f, 0.7f}) {
                    for (const float aside : {-0.5f, 0.0f, 0.5f}) {
                        const KickGoal g{side, 1.0f, swing, bend, aside, 1.0f, 0.3f, 0.2f};
                        p.kick(g);
                        ankle = std::max(ankle, apart(kick_ankle(p.build, g), p.foot(side)));
                        const Mat4& m = p.model[p.joints.foot[side]];
                        const Vec4 tip4 = m * Vec4{0.0f, -p.build.ankle, p.build.foot, 1.0f};
                        const Vec3 tip{tip4.x, tip4.y, tip4.z};
                        float& off = aside == 0.0f ? toes : aslant;
                        off = std::max(off, apart(kick_toe(p.build, g), tip));
                    }
                }
            }
        }
        std::printf("    %.2fx: ankle %.4f, toes %.4f, a leg aside %.4f of its size off at most\n", static_cast<double>(size), static_cast<double>(ankle / size), static_cast<double>(toes / size),
                    static_cast<double>(aslant / size));
        // (Aside, with its knee bent, its foot turns a little about its shin: to its side, not on.)
        GIANT_CHECK(ankle < 0.002f * size && toes < 0.01f * size && aslant < 0.07f * size);
    }
}

GIANT_TEST("kick: a swing found for a height brings the foot to it; aside it goes to that side") {
    const Posed p;
    for (const float height : {0.25f, 0.5f, 0.9f, 1.05f}) {
        KickGoal g;
        g.swing = kick_swing_to(p.build, height);
        GIANT_CHECK(std::fabs(kick_ankle(p.build, g).y - height) < 0.02f);
    }
    GIANT_CHECK(kick_swing_to(p.build, 100.0f) == k_kick_highest && kick_swing_to(p.build, -5.0f) > 0.35f);
    KickGoal g;
    g.side = 0;
    g.swing = 1.0f;
    g.aside = 0.5f;
    const Vec3 left = kick_ankle(p.build, g);
    g.aside = -0.5f;
    GIANT_CHECK(left.x > 0.3f && kick_ankle(p.build, g).x < -0.1f);
}

GIANT_TEST("kick: no weight leaves the pose alone; half of one lies between; bad numbers give a sound pose") {
    Posed p;
    KickGoal g;
    g.swing = 1.2f;
    p.kick(g);
    GIANT_CHECK(apart(p.foot(1), place(p.rest[p.joints.foot[1]])) == 0.0f);
    g.weight = 0.5f;
    p.kick(g);
    const float half = p.foot(1).z;
    g.weight = 1.0f;
    p.kick(g);
    GIANT_CHECK(half > 0.1f && half < p.foot(1).z - 0.1f);
    const float nan = std::numeric_limits<float>::quiet_NaN(), inf = std::numeric_limits<float>::infinity();
    for (const float bad : {nan, inf, -inf, 1e30f}) {
        KickGoal b;
        b.weight = 1.0f;
        b.swing = b.bend = b.aside = b.over = b.lean = b.toe = bad;
        p.kick(b);
        for (const Mat4& m : p.model) {
            const Vec3 at = place(m);
            GIANT_CHECK(std::isfinite(at.x) && std::isfinite(at.y) && std::isfinite(at.z) && length(at) < 5.0f);
        }
        b.weight = bad;
        b.side = 7;
        p.kick(b);
    }
    // A pose of the wrong size is left alone.
    std::vector<JointTransform> few(2);
    std::vector<Mat4> none(2);
    apply_kick(p.skeleton, p.joints, p.build, g, few, none);
}
