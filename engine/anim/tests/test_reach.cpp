// Reaching: the joints found by the usual rigs' names, a two-bone chain
// bent to a target on its pole's side, and a whole body bowing and
// crouching so a hand lies palm up on the ground while its feet stay put.
#include "giant/anim/reach.h"

#include "giant_test.h"

#include <cmath>
#include <initializer_list>
#include <limits>
#include <string>
#include <vector>

using namespace giant;
using namespace giant::anim;

namespace {

bool close_to(const Vec3& a, const Vec3& b, float tolerance = 2e-3f) {
    return std::fabs(a.x - b.x) <= tolerance && std::fabs(a.y - b.y) <= tolerance && std::fabs(a.z - b.z) <= tolerance;
}

Vec3 place(const Mat4& m) { return {m.at(0, 3), m.at(1, 3), m.at(2, 3)}; }

enum class Names { mixamo, unreal, creator };

// A person in a T pose, facing +z, its left toward +x, palms down: hips a
// metre up, a chest, arms of 0.28 and 0.26, legs of 0.45 and 0.45.
// `hung`: its arms hang at its sides instead, palms toward its body.
Skeleton person(Names names = Names::mixamo, bool fingers = true, bool hung = false) {
    Skeleton s;
    const auto add = [&](const std::string& name, i32 parent, const Vec3& at) {
        s.names.push_back(name);
        s.parents.push_back(parent);
        s.rest.push_back(JointTransform{at});
        s.inverse_bind.push_back(Mat4{});
        return static_cast<i32>(s.parents.size() - 1);
    };
    const auto named = [&](const char* mixamo, const char* unreal, const char* creator) {
        return std::string(names == Names::mixamo ? mixamo : names == Names::unreal ? unreal : creator);
    };
    const i32 hips = add(named("mixamorig_Hips", "pelvis", "CC_Base_Hip"), -1, {0.0f, 1.0f, 0.0f});
    if (names == Names::unreal) {
        // Unreal's helpers, before the joints they are named after.
        for (const char* helper : {"ik_hand_root", "ik_hand_l", "ik_hand_r", "ik_foot_l", "ik_foot_r", "upperarm_twist_01_l"}) {
            add(helper, hips, {0.0f, 0.0f, 0.0f});
        }
    }
    // A T pose's offsets turned down about z for arms that hang (x toward -y on its left, +y... down on both).
    const auto arm = [hung](float x, float y, float z, float side) {
        return hung ? Vec3{-y * side, -std::fabs(x), z} : Vec3{x, y, z};
    };
    const i32 chest = add(named("mixamorig:Spine2", "spine_03", "CC_Base_Spine02"), hips, {0.0f, 0.45f, 0.0f});
    for (int side = 0; side < 2; ++side) {
        const float x = side == 0 ? 1.0f : -1.0f;
        const bool l = side == 0;
        const i32 upper = add(named(l ? "mixamorig:LeftArm" : "mixamorig:RightArm", l ? "upperarm_l" : "upperarm_r",
                                    l ? "CC_Base_L_Upperarm" : "CC_Base_R_Upperarm"),
                              chest, {0.2f * x, 0.05f, 0.0f});
        const i32 fore = add(named(l ? "mixamorig:LeftForeArm" : "mixamorig:RightForeArm", l ? "lowerarm_l" : "lowerarm_r",
                                   l ? "CC_Base_L_Forearm" : "CC_Base_R_Forearm"),
                             upper, arm(0.28f * x, 0.0f, 0.0f, x));
        const i32 hand = add(named(l ? "mixamorig:LeftHand" : "mixamorig:RightHand", l ? "hand_l" : "hand_r",
                                   l ? "CC_Base_L_Hand" : "CC_Base_R_Hand"),
                             fore, arm(0.26f * x, 0.0f, 0.0f, x));
        if (fingers) {
            add(named(l ? "mixamorig:LeftHandIndex1" : "mixamorig:RightHandIndex1", l ? "index_01_l" : "index_01_r",
                      l ? "CC_Base_L_Index1" : "CC_Base_R_Index1"),
                hand, arm(0.09f * x, 0.0f, 0.02f, x));
            add(named(l ? "mixamorig:LeftHandPinky1" : "mixamorig:RightHandPinky1", l ? "pinky_01_l" : "pinky_01_r",
                      l ? "CC_Base_L_Pinky1" : "CC_Base_R_Pinky1"),
                hand, arm(0.08f * x, 0.0f, -0.03f, x));
        }
        const i32 thigh = add(named(l ? "mixamorig:LeftUpLeg" : "mixamorig:RightUpLeg", l ? "thigh_l" : "thigh_r",
                                    l ? "CC_Base_L_Thigh" : "CC_Base_R_Thigh"),
                              hips, {0.1f * x, -0.05f, 0.0f});
        const i32 calf = add(named(l ? "mixamorig:LeftLeg" : "mixamorig:RightLeg", l ? "calf_l" : "calf_r",
                                   l ? "CC_Base_L_Calf" : "CC_Base_R_Calf"),
                             thigh, {0.0f, -0.45f, 0.0f});
        add(named(l ? "mixamorig:LeftFoot" : "mixamorig:RightFoot", l ? "foot_l" : "foot_r",
                  l ? "CC_Base_L_Foot" : "CC_Base_R_Foot"),
            calf, {0.0f, -0.45f, 0.0f});
    }
    return s;
}

// A Character Creator woman (1.69 m) as its rig stands at rest, in an A pose: its joints'
// model-space places (CC_Base_Hip over CC_Base_Pelvis, twist and share bones by the arm and leg
// joints, its shoulders a little behind its hips), and arms short for its height (0.22 and 0.21).
Skeleton creator() {
    struct At {
        std::string name;
        i32 parent;
        Vec3 at;
    };
    std::vector<At> joints = {
        {"CC_Base_BoneRoot", -1, {0.0f, 0.0f, 0.0f}},
        {"CC_Base_Hip", 0, {0.0f, 0.948f, 0.0f}},
        {"CC_Base_Pelvis", 1, {0.0f, 0.948f, 0.0f}},
        {"CC_Base_Waist", 1, {0.0f, 1.04f, -0.01f}},
        {"CC_Base_Spine02", 3, {0.0f, 1.25f, -0.02f}},
        {"CC_Base_Head", 4, {0.0f, 1.483f, -0.018f}},
    };
    for (int side = 0; side < 2; ++side) {
        const float x = side == 0 ? 1.0f : -1.0f;
        const auto name = [&](const char* part) { return std::string("CC_Base_") + (side == 0 ? "L_" : "R_") + part; };
        const auto add = [&](const char* part, i32 parent, const Vec3& at) {
            joints.push_back({name(part), parent, at});
            return static_cast<i32>(joints.size() - 1);
        };
        const i32 clavicle = add("Clavicle", 4, {0.048f * x, 1.346f, -0.024f});
        const i32 upper = add("Upperarm", clavicle, {0.146f * x, 1.344f, -0.047f});
        add("UpperarmTwist01", upper, {0.146f * x, 1.344f, -0.047f});
        const i32 fore = add("Forearm", upper, {0.339f * x, 1.24f, -0.042f});
        add("ElbowShareBone", upper, {0.339f * x, 1.24f, -0.042f});
        add("ForearmTwist01", fore, {0.339f * x, 1.24f, -0.042f});
        const i32 hand = add("Hand", fore, {0.521f * x, 1.136f, -0.037f});
        add("Index1", hand, {0.589f * x, 1.098f, -0.009f});
        add("Pinky1", hand, {0.582f * x, 1.097f, -0.062f});
        const i32 thigh = add("Thigh", 2, {0.091f * x, 0.92f, -0.011f});
        add("ThighTwist01", thigh, {0.091f * x, 0.92f, -0.011f});
        const i32 calf = add("Calf", thigh, {0.08f * x, 0.486f, -0.013f});
        add("CalfTwist01", calf, {0.08f * x, 0.486f, -0.013f});
        const i32 foot = add("Foot", calf, {0.072f * x, 0.052f, -0.027f});
        add("ToeBase", foot, {0.085f * x, 0.017f, 0.099f});
    }
    Skeleton s;
    for (const At& j : joints) {
        s.names.push_back(j.name);
        s.parents.push_back(j.parent);
        s.rest.push_back(JointTransform{j.parent >= 0 ? j.at - joints[static_cast<usize>(j.parent)].at : j.at});
        s.inverse_bind.push_back(Mat4{});
    }
    return s;
}

// The way a hand's palm faces and its fingers point, from its joints.
struct Palm {
    Vec3 faces{};
    Vec3 fingers{};
};
Palm palm_of(const ReachJoints& joints, usize side, const std::vector<Mat4>& model) {
    const Vec3 hand = place(model[joints.hand[side]]);
    const Vec3 index = place(model[joints.index[side]]);
    const Vec3 pinky = place(model[joints.pinky[side]]);
    const Vec3 along = (index + pinky) * 0.5f - hand;
    return {normalize_or_zero(cross(along, pinky - index) * joints.palm_sign[side]), normalize_or_zero(along)};
}

} // namespace

GIANT_TEST("reach: the joints are found by Mixamo's, Unreal's and Character Creator's names") {
    for (const Names names : {Names::mixamo, Names::unreal, Names::creator}) {
        const Skeleton s = person(names);
        GIANT_CHECK(validate(s).empty());
        const ReachJoints j = find_reach_joints(s);
        GIANT_CHECK(j.hips == 0);
        GIANT_CHECK(j.arm(0) && j.arm(1) && j.legs() && j.palm(0) && j.palm(1));
        for (usize side = 0; side < 2; ++side) {
            GIANT_CHECK(s.parents[j.forearm[side]] == static_cast<i32>(j.upper_arm[side]));
            GIANT_CHECK(s.parents[j.hand[side]] == static_cast<i32>(j.forearm[side]));
            GIANT_CHECK(s.parents[j.calf[side]] == static_cast<i32>(j.thigh[side]));
            GIANT_CHECK(s.parents[j.foot[side]] == static_cast<i32>(j.calf[side]));
            GIANT_CHECK(s.parents[j.index[side]] == static_cast<i32>(j.hand[side]));
        }
        // Left is the side toward +x.
        GIANT_CHECK(s.rest[j.upper_arm[0]].translation.x > 0.0f && s.rest[j.upper_arm[1]].translation.x < 0.0f);
        // At rest its palms face down, whichever way round its fingers' joints are.
        std::vector<Mat4> model(s.size());
        model_matrices(s, s.rest, model);
        for (usize side = 0; side < 2; ++side) GIANT_CHECK(palm_of(j, side, model).faces.y < -0.9f);
    }
    // Arms that hang at rest: their palms face its body, and the same way round is told.
    {
        const Skeleton hung = person(Names::mixamo, true, true);
        const Skeleton tee = person();
        const ReachJoints j = find_reach_joints(hung);
        const ReachJoints t = find_reach_joints(tee);
        GIANT_CHECK(j.arm(0) && j.arm(1) && j.palm(0) && j.palm(1));
        GIANT_CHECK(j.palm_sign[0] == t.palm_sign[0] && j.palm_sign[1] == t.palm_sign[1]);
        std::vector<Mat4> model(hung.size());
        model_matrices(hung, hung.rest, model);
        GIANT_CHECK(palm_of(j, 0, model).faces.x < -0.9f && palm_of(j, 1, model).faces.x > 0.9f);
        // And it offers its palm, not the back of its hand.
        ReachGoal goal = plan_reach(hung, j, model, 1, {-0.25f, 0.02f, 0.45f}, {0.0f, 0.0f, 1.0f});
        goal.weight = 1.0f;
        std::vector<JointTransform> local = hung.rest;
        apply_reach(hung, j, goal, local, model);
        GIANT_CHECK(palm_of(j, 1, model).faces.y > 0.98f && close_to(place(model[j.hand[1]]), {-0.25f, 0.02f, 0.45f}, 4e-3f));
    }
    // A rig with no such joints, or no fingers, says so.
    Skeleton plain;
    plain.names = {"root", "bone"};
    plain.parents = {-1, 0};
    plain.rest = {JointTransform{}, JointTransform{}};
    plain.inverse_bind = {Mat4{}, Mat4{}};
    const ReachJoints none = find_reach_joints(plain);
    GIANT_CHECK(!none.arm(0) && !none.arm(1) && !none.legs());
    const ReachJoints bare = find_reach_joints(person(Names::mixamo, false));
    GIANT_CHECK(bare.arm(1) && !bare.palm(1) && bare.legs());
}

GIANT_TEST("reach: two bones bend so the end is at the target, the middle on the pole's side") {
    const Skeleton s = person();
    const ReachJoints j = find_reach_joints(s);
    std::vector<JointTransform> local = s.rest;
    std::vector<Mat4> model(s.size());
    model_matrices(s, local, model);
    const Vec3 shoulder = place(model[j.upper_arm[1]]);
    // Within reach, ahead and below the right shoulder; the elbow out (-x for the right) and down.
    const Vec3 target = shoulder + Vec3{0.05f, -0.25f, 0.3f};
    solve_two_bones(s, j.upper_arm[1], j.forearm[1], j.hand[1], target, {-1.0f, -0.5f, 0.0f}, local, model);
    model_matrices(s, local, model);
    GIANT_CHECK(close_to(place(model[j.hand[1]]), target));
    GIANT_CHECK(close_to(place(model[j.upper_arm[1]]), shoulder, 1e-5f));
    const Vec3 elbow = place(model[j.forearm[1]]);
    const Vec3 middle = (shoulder + target) * 0.5f;
    GIANT_CHECK(dot(elbow - middle, Vec3{-1.0f, -0.5f, 0.0f}) > 0.05f);
    GIANT_CHECK(std::fabs(length(elbow - shoulder) - 0.28f) < 1e-4f);
    GIANT_CHECK(std::fabs(length(place(model[j.hand[1]]) - elbow) - 0.26f) < 1e-4f);
    // Again from the bent pose, with the pole the other way: the elbow goes over.
    solve_two_bones(s, j.upper_arm[1], j.forearm[1], j.hand[1], target, {1.0f, 0.5f, 0.0f}, local, model);
    model_matrices(s, local, model);
    GIANT_CHECK(close_to(place(model[j.hand[1]]), target));
    GIANT_CHECK(dot(place(model[j.forearm[1]]) - middle, Vec3{1.0f, 0.5f, 0.0f}) > 0.05f);
    // Out of reach: the arm straight toward it, no number gone wrong.
    const Vec3 beyond = shoulder + Vec3{0.0f, 0.0f, 5.0f};
    solve_two_bones(s, j.upper_arm[1], j.forearm[1], j.hand[1], beyond, {-1.0f, -0.5f, 0.0f}, local, model);
    model_matrices(s, local, model);
    const Vec3 hand = place(model[j.hand[1]]);
    GIANT_CHECK(std::isfinite(hand.x) && std::isfinite(hand.y) && std::isfinite(hand.z));
    GIANT_CHECK(hand.z - shoulder.z > 0.53f);
    GIANT_CHECK(std::fabs(hand.x - shoulder.x) < 0.02f && std::fabs(hand.y - shoulder.y) < 0.02f);
    // A target at the top joint itself, or one that is no number, harms nothing.
    solve_two_bones(s, j.upper_arm[1], j.forearm[1], j.hand[1], shoulder, {0.0f, 0.0f, 0.0f}, local, model);
    const std::vector<JointTransform> before = local;
    solve_two_bones(s, j.upper_arm[1], j.forearm[1], j.hand[1], {std::nanf(""), 0.0f, 0.0f}, {0.0f, 1.0f, 0.0f}, local,
                    model);
    GIANT_CHECK(local == before);
    for (const JointTransform& t : local) {
        GIANT_CHECK(std::isfinite(t.rotation.x) && std::isfinite(t.rotation.w));
    }
}

GIANT_TEST("reach: a hand is laid palm up on the ground ahead, the body bowed and crouched, its feet where they stood") {
    const Skeleton s = person();
    const ReachJoints j = find_reach_joints(s);
    std::vector<Mat4> rest(s.size());
    model_matrices(s, s.rest, rest);
    for (usize side = 0; side < 2; ++side) {
        const float x = side == 0 ? 0.25f : -0.25f;
        const Vec3 on_ground{x, 0.02f, 0.45f};
        ReachGoal goal = plan_reach(s, j, rest, side, on_ground, {0.0f, 0.0f, 1.0f});
        GIANT_CHECK(goal.weight == 0.0f && goal.side == side);
        GIANT_CHECK(goal.lean > 0.3f && goal.lean <= k_most_lean);
        GIANT_CHECK(goal.drop > 0.0f && goal.drop <= k_most_crouch * 0.9f + 1e-4f);
        goal.weight = 1.0f;
        std::vector<JointTransform> local = s.rest;
        std::vector<Mat4> model(s.size());
        apply_reach(s, j, goal, local, model);
        // `model` is the pose's own matrices.
        std::vector<Mat4> again(s.size());
        model_matrices(s, local, again);
        for (usize i = 0; i < s.size(); ++i) GIANT_CHECK(close_to(place(model[i]), place(again[i]), 1e-5f));
        GIANT_CHECK(close_to(place(model[j.hand[side]]), on_ground, 4e-3f));
        for (usize f = 0; f < 2; ++f) {
            GIANT_CHECK(close_to(place(model[j.foot[f]]), place(rest[j.foot[f]]), 3e-3f));
            // Knees forward, never back.
            GIANT_CHECK(place(model[j.calf[f]]).z > place(model[j.thigh[f]]).z - 1e-3f);
            // Each bone as long as it was.
            GIANT_CHECK(std::fabs(length(place(model[j.calf[f]]) - place(model[j.thigh[f]])) - 0.45f) < 1e-4f);
        }
        GIANT_CHECK(place(model[j.hips]).y < 0.99f);
        const Palm palm = palm_of(j, side, model);
        GIANT_CHECK(palm.faces.y > 0.98f);
        GIANT_CHECK(palm.fingers.z > 0.95f);
        // Fingers asked to point across: they do, the palm still up.
        goal.fingers = {side == 0 ? -1.0f : 1.0f, 0.0f, 0.0f};
        local = s.rest;
        apply_reach(s, j, goal, local, model);
        const Palm across = palm_of(j, side, model);
        GIANT_CHECK(across.faces.y > 0.98f);
        GIANT_CHECK(across.fingers.x * goal.fingers.x > 0.95f);
        GIANT_CHECK(close_to(place(model[j.hand[side]]), on_ground, 4e-3f));
    }
}

GIANT_TEST("reach: a hand within easy reach asks no bow, a weight brings it in by parts, none leaves the pose") {
    const Skeleton s = person();
    const ReachJoints j = find_reach_joints(s);
    std::vector<Mat4> rest(s.size());
    model_matrices(s, s.rest, rest);
    const Vec3 shoulder = place(rest[j.upper_arm[1]]);
    const Vec3 before_chest = shoulder + Vec3{0.1f, -0.2f, 0.3f};
    ReachGoal goal = plan_reach(s, j, rest, 1, before_chest, {0.0f, 0.0f, 1.0f});
    GIANT_CHECK(goal.lean == 0.0f && goal.drop == 0.0f);
    // No weight: the pose as it was.
    std::vector<JointTransform> local = s.rest;
    std::vector<Mat4> model(s.size());
    apply_reach(s, j, goal, local, model);
    GIANT_CHECK(local == s.rest);
    GIANT_CHECK(close_to(place(model[j.hand[1]]), place(rest[j.hand[1]]), 1e-6f));
    // Half: halfway there; whole: there.
    goal.weight = 0.5f;
    apply_reach(s, j, goal, local, model);
    GIANT_CHECK(close_to(place(model[j.hand[1]]), (place(rest[j.hand[1]]) + before_chest) * 0.5f, 3e-3f));
    local = s.rest;
    goal.weight = 1.0f;
    apply_reach(s, j, goal, local, model);
    GIANT_CHECK(close_to(place(model[j.hand[1]]), before_chest));
    // The other arm and the legs are let be.
    GIANT_CHECK(local[j.upper_arm[0]] == s.rest[j.upper_arm[0]]);
    GIANT_CHECK(local[j.thigh[0]] == s.rest[j.thigh[0]]);
    GIANT_CHECK(local[j.hips] == s.rest[j.hips]);
}

GIANT_TEST("reach: far out of reach is reached toward, a rig without the joints or a goal of no numbers is left alone") {
    const Skeleton s = person();
    const ReachJoints j = find_reach_joints(s);
    std::vector<Mat4> rest(s.size());
    model_matrices(s, s.rest, rest);
    ReachGoal goal = plan_reach(s, j, rest, 1, {-0.3f, 0.0f, 9.0f}, {0.0f, 0.0f, 1.0f});
    GIANT_CHECK(goal.lean <= k_most_lean && goal.drop <= k_most_crouch * 0.9f + 1e-4f);
    goal.weight = 1.0f;
    std::vector<JointTransform> local = s.rest;
    std::vector<Mat4> model(s.size());
    apply_reach(s, j, goal, local, model);
    for (const Mat4& m : model) {
        const Vec3 p = place(m);
        GIANT_CHECK(std::isfinite(p.x) && std::isfinite(p.y) && std::isfinite(p.z));
    }
    GIANT_CHECK(place(model[j.hand[1]]).z > place(rest[j.hand[1]]).z + 0.4f);
    for (usize f = 0; f < 2; ++f) GIANT_CHECK(close_to(place(model[j.foot[f]]), place(rest[j.foot[f]]), 3e-3f));
    // Numbers that are none.
    ReachGoal broken = goal;
    broken.weight = std::nanf("");
    local = s.rest;
    apply_reach(s, j, broken, local, model);
    GIANT_CHECK(local == s.rest);
    broken = goal;
    broken.lean = std::nanf("");
    broken.drop = std::nanf("");
    broken.back = std::nanf("");
    broken.palm_up = std::nanf("");
    broken.fingers = {std::nanf(""), 0.0f, std::nanf("")};
    apply_reach(s, j, broken, local, model);
    for (const JointTransform& t : local) {
        GIANT_CHECK(std::isfinite(t.rotation.x) && std::isfinite(t.rotation.w) && std::isfinite(t.translation.y));
    }
    // No arm on that side: nothing done.
    ReachJoints armless = j;
    armless.hand[1] = k_no_reach_joint;
    local = s.rest;
    apply_reach(s, armless, goal, local, model);
    GIANT_CHECK(local == s.rest);
    GIANT_CHECK(plan_reach(s, armless, rest, 1, {0.0f, 0.0f, 0.5f}, {0.0f, 0.0f, 1.0f}).lean == 0.0f);
    // A goal that is no place is not "reached"; joints out of the skeleton are left alone.
    ReachGoal nowhere = goal;
    nowhere.hand = {std::numeric_limits<float>::infinity(), 0.0f, 0.0f};
    GIANT_CHECK(reach_left(s, j, rest, nowhere) > 1.0e20f);
    GIANT_CHECK(reach_left(s, j, rest, goal) > 1.0f); // (nine metres off)
    ReachJoints wild = j;
    wild.forearm[1] = 4000;
    local = s.rest;
    apply_reach(s, wild, goal, local, model);
    GIANT_CHECK(local == s.rest);
    // No legs: it leans and reaches without a crouch.
    ReachJoints legless = j;
    legless.foot[0] = k_no_reach_joint;
    ReachGoal standing = plan_reach(s, legless, rest, 1, {-0.25f, 0.6f, 0.4f}, {0.0f, 0.0f, 1.0f});
    GIANT_CHECK(standing.drop == 0.0f && standing.back == 0.0f);
    standing.weight = 1.0f;
    local = s.rest;
    apply_reach(s, legless, standing, local, model);
    GIANT_CHECK(local[j.hips].translation == s.rest[j.hips].translation);
}

GIANT_TEST("reach: a Character Creator rig, arms short for its height, lays its hand on the ground straight before it") {
    const Skeleton s = creator();
    GIANT_CHECK(validate(s).empty());
    const ReachJoints j = find_reach_joints(s);
    const auto named = [&](u32 joint) { return joint < s.size() ? s.names[joint] : std::string(); };
    // Its own joints, not the twist and share bones beside them, nor the pelvis under its hips.
    GIANT_CHECK(named(j.hips) == "CC_Base_Hip");
    GIANT_CHECK(named(j.upper_arm[0]) == "CC_Base_L_Upperarm" && named(j.forearm[0]) == "CC_Base_L_Forearm" &&
                named(j.hand[0]) == "CC_Base_L_Hand");
    GIANT_CHECK(named(j.thigh[1]) == "CC_Base_R_Thigh" && named(j.calf[1]) == "CC_Base_R_Calf" &&
                named(j.foot[1]) == "CC_Base_R_Foot");
    GIANT_CHECK(j.arm(0) && j.arm(1) && j.legs() && j.palm(0) && j.palm(1));
    std::vector<Mat4> rest(s.size());
    model_matrices(s, s.rest, rest);
    const float arm = length(place(rest[j.forearm[0]]) - place(rest[j.upper_arm[0]])) +
                      length(place(rest[j.hand[0]]) - place(rest[j.forearm[0]]));
    // Its wrist on the ground before its middle (where one it faces stands), a step out: it reaches
    // (bowed as far as level, crouched), its feet where they stood.
    for (const float z : {0.15f, 0.25f, 0.35f}) {
        for (usize side = 0; side < 2; ++side) {
            const Vec3 on_ground{0.0f, 0.02f, z};
            ReachGoal goal = plan_reach(s, j, rest, side, on_ground, {0.0f, 0.0f, 1.0f});
            GIANT_CHECK(goal.lean <= k_most_lean && goal.drop <= k_most_crouch * 0.87f + 1e-3f);
            GIANT_CHECK(reach_left(s, j, rest, goal) <= 0.05f * arm);
            goal.weight = 1.0f;
            std::vector<JointTransform> local = s.rest;
            std::vector<Mat4> model(s.size());
            apply_reach(s, j, goal, local, model);
            GIANT_CHECK(length(place(model[j.hand[side]]) - on_ground) <= 0.05f * arm);
            for (usize f = 0; f < 2; ++f) GIANT_CHECK(close_to(place(model[j.foot[f]]), place(rest[j.foot[f]]), 3e-3f));
        }
    }
}
