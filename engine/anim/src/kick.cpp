#include "giant/anim/kick.h"

#include "pose_solve.h"

namespace giant::anim {

using namespace pose_solve;

namespace {

float sound(float v, float lo, float hi) { return std::isfinite(v) ? std::clamp(v, lo, hi) : std::clamp(0.0f, lo, hi); }

// The ankle on its arc about its hip, that where it is at rest.
Vec3 arc_of(const KickBuild& build, const KickGoal& goal) {
    const usize side = goal.side < 2 ? goal.side : 1;
    const float swing = sound(goal.swing, -1.5f, k_kick_highest);
    const float aside = sound(goal.aside, -k_kick_most_aside, k_kick_most_aside);
    const float bend = sound(goal.bend, 0.0f, 1.0f);
    const Vec3 hip = build.hip_at[side];
    // Over the ground as it goes by: its leg gives that much.
    const float clear = build.ankle + 0.04f * build.leg;
    float reach = build.leg * (0.995f - 0.5f * bend);
    const float down = std::cos(swing);
    if (down > 1e-3f) reach = std::min(reach, std::max((hip.y - clear) / down, 0.3f * build.leg));
    const float out = std::sin(swing) * reach;
    return {hip.x + std::sin(aside) * out, hip.y - down * reach, hip.z + std::cos(aside) * out};
}

// How far its hip has gone from where it is at rest: apply_kick's moves of the hips, from a stand as at rest.
Vec3 hip_moved(const KickBuild& build, const KickGoal& goal) {
    const usize side = goal.side < 2 ? goal.side : 1;
    const Vec3 planted = build.ankle_at[1 - side];
    const float over = sound(goal.over, 0.0f, 1.0f);
    const Quat leant = quat_from_axis_angle({1.0f, 0.0f, 0.0f}, -sound(goal.lean, -0.8f, 0.8f));
    const Vec3 hips = build.hips_at + Vec3{0.8f * (planted.x - build.hips_at.x) * over, 0.0f, 0.5f * (planted.z - build.hips_at.z) * over};
    const auto now = [&](usize s) { return hips + rotate(leant, build.hip_at[s] - build.hips_at); };
    const Vec3 top = now(1 - side);
    const float flat = std::hypot(planted.x - top.x, planted.z - top.z);
    const float leg = 0.995f * build.leg;
    const float more = (top.y - planted.y) - (flat < leg ? std::sqrt(leg * leg - flat * flat) : 0.0f);
    return now(side) - Vec3{0.0f, std::max(more, 0.0f), 0.0f} - build.hip_at[side];
}

} // namespace

KickBuild kick_build(const Skeleton& skeleton, const ReachJoints& joints, std::span<const Mat4> rest) {
    KickBuild out;
    const usize n = skeleton.size();
    if (!joints.legs() || rest.size() != n || !in(joints.hips, n)) return out;
    float leg = 0.0f, hip = 0.0f, ankle = 0.0f, shin = 0.0f;
    out.hips_at = place_of(rest[joints.hips]);
    for (usize s = 0; s < 2; ++s) {
        if (!in(joints.thigh[s], n) || !in(joints.calf[s], n) || !in(joints.foot[s], n)) return out;
        const Vec3 top = place_of(rest[joints.thigh[s]]);
        const Vec3 knee = place_of(rest[joints.calf[s]]);
        const Vec3 end = place_of(rest[joints.foot[s]]);
        out.hip_at[s] = top;
        out.ankle_at[s] = end;
        shin += 0.5f * std::atan2(end.z - knee.z, knee.y - end.y);
        leg += 0.5f * (length(knee - top) + length(end - knee));
        hip += 0.5f * top.y;
        ankle += 0.5f * end.y;
    }
    if (!(leg > 1e-5f) || !(hip > 1e-5f) || !std::isfinite(leg) || !std::isfinite(hip) || !std::isfinite(ankle)) return out;
    out.leg = leg;
    out.hip = hip;
    out.ankle = std::max(ankle, 0.0f);
    out.shin = std::isfinite(shin) ? std::clamp(shin, -0.5f, 0.5f) : 0.0f;
    // Its toes, from the joints under its foot (a rig without them: as long as a foot is for such a leg).
    float toes = 0.0f;
    for (usize j = 0; j < n; ++j) {
        for (usize s = 0; s < 2; ++s) {
            if (skeleton.parents[j] != static_cast<i32>(joints.foot[s])) continue;
            const Vec3 d = place_of(rest[j]) - place_of(rest[joints.foot[s]]);
            toes = std::max(toes, 1.35f * std::hypot(d.x, d.z)); // (the joint is at the toes' root)
        }
    }
    out.foot = std::isfinite(toes) ? std::clamp(toes, 0.15f * leg, 0.35f * leg) : 0.22f * leg;
    return out;
}

Vec3 kick_hip(const KickBuild& build, const KickGoal& goal) { return build.hip_at[goal.side < 2 ? goal.side : 1] + hip_moved(build, goal); }

Vec3 kick_ankle(const KickBuild& build, const KickGoal& goal) {
    Vec3 at = arc_of(build, goal) + hip_moved(build, goal);
    at.y = std::max(at.y, build.ankle);
    return at;
}

Vec3 kick_toe(const KickBuild& build, const KickGoal& goal) {
    const float aside = sound(goal.aside, -k_kick_most_aside, k_kick_most_aside);
    const Vec3 ahead{std::sin(aside), 0.0f, std::cos(aside)};
    const Vec3 ankle = kick_ankle(build, goal);
    const Vec3 leg = ankle - kick_hip(build, goal);
    // Its shin lies behind the line from hip to ankle by half its knee's bend; its foot is as its shin has it, pointed.
    const float bent = std::acos(std::clamp(length(leg) / std::max(build.leg, 1e-6f), 0.0f, 1.0f));
    const float up = std::atan2(dot(leg, ahead), -leg.y) - bent - build.shin - sound(goal.toe, -0.6f, 1.0f);
    // (A leg going aside swings; it does not turn: its foot goes on pointing before her.)
    const Vec3 across{std::cos(aside), 0.0f, -std::sin(aside)};
    const float on = build.foot * std::cos(aside);
    return ankle + ahead * (on * std::cos(up) + build.ankle * std::sin(up)) - across * (build.foot * std::sin(aside)) +
           Vec3{0.0f, on * std::sin(up) - build.ankle * std::cos(up), 0.0f};
}

float kick_swing_to(const KickBuild& build, float height) {
    if (!build.valid() || !std::isfinite(height)) return 0.8f;
    // (Lower than this its foot would not be out before it.)
    return std::clamp(std::acos(std::clamp((build.hip - height) / (0.995f * build.leg), -1.0f, 1.0f)), 0.4f, k_kick_highest);
}

void apply_kick(const Skeleton& skeleton, const ReachJoints& joints, const KickBuild& build, const KickGoal& goal,
                std::span<JointTransform> local, std::span<Mat4> model) {
    const usize n = skeleton.size();
    const float w = sound(goal.weight, 0.0f, 1.0f);
    if (!(w > 0.0f) || !build.valid() || goal.side > 1 || local.size() != n || model.size() != n || !joints.legs() ||
        !in(joints.hips, n)) {
        return;
    }
    for (usize s = 0; s < 2; ++s) {
        if (!in(joints.thigh[s], n) || !in(joints.calf[s], n) || !in(joints.foot[s], n)) return;
    }
    const usize side = goal.side;
    const usize stands = 1 - side;
    const u32 h = joints.hips;
    const Vec3 planted = place_of(model[joints.foot[stands]]);
    const Quat planted_turned = rotation_of(model[joints.foot[stands]]);
    const Vec3 lifted = place_of(model[joints.foot[side]]);
    // The hips over the standing foot, the trunk leaning back.
    const i32 p = skeleton.parents[h];
    const Mat4& above = p >= 0 ? model[static_cast<usize>(p)] : skeleton.root;
    const Quat pr = rotation_of(above);
    const float over = sound(goal.over, 0.0f, 1.0f) * w;
    const Vec3 hips = place_of(model[h]);
    const Vec3 shift{0.8f * (planted.x - hips.x) * over, 0.0f, 0.5f * (planted.z - hips.z) * over};
    local[h].translation = local[h].translation + rotate(conjugate(pr), shift) * (1.0f / scale_of(above));
    turn_joint(skeleton, h, quat_from_axis_angle({1.0f, 0.0f, 0.0f}, -sound(goal.lean, -0.8f, 0.8f) * w), local, model);
    model_matrices(skeleton, local, model);
    // Let down by what the standing leg needs to keep its foot where it is.
    {
        const Vec3 top = place_of(model[joints.thigh[stands]]);
        const float flat = std::hypot(planted.x - top.x, planted.z - top.z);
        const float leg = 0.995f * build.leg;
        const float clear = flat < leg ? std::sqrt(leg * leg - flat * flat) : 0.0f;
        const float more = (top.y - planted.y) - clear;
        if (more > 0.0f) {
            local[h].translation = local[h].translation + rotate(conjugate(pr), Vec3{0.0f, -more, 0.0f}) * (1.0f / scale_of(above));
            model_matrices(skeleton, local, model);
        }
    }
    // The arc is about its hip where that is now.
    const Vec3 moved = place_of(model[joints.thigh[side]]) - build.hip_at[side];
    Vec3 to = arc_of(build, goal) + moved * w;
    to.y = std::max(to.y, build.ankle);
    const Vec3 ankle = lifted + (to - lifted) * w;
    const float aside = sound(goal.aside, -k_kick_most_aside, k_kick_most_aside);
    solve_two_bones(skeleton, joints.thigh[stands], joints.calf[stands], joints.foot[stands], planted, {0.0f, 0.0f, 1.0f}, local, model);
    solve_two_bones(skeleton, joints.thigh[side], joints.calf[side], joints.foot[side], ankle, {std::sin(aside), 0.35f, std::cos(aside)},
                    local, model);
    model_matrices(skeleton, local, model);
    // The standing foot flat as it stood; the other as its shin has it, its toes pointed.
    const Quat ps = parent_rotation(skeleton, joints.foot[stands], model);
    local[joints.foot[stands]].rotation = normalize(conjugate(ps) * planted_turned);
    const float toe = sound(goal.toe, -0.6f, 1.0f) * w;
    if (toe != 0.0f) {
        const Vec3 across{std::cos(aside), 0.0f, -std::sin(aside)};
        turn_joint(skeleton, joints.foot[side], quat_from_axis_angle(across, toe), local, model);
    }
    model_matrices(skeleton, local, model);
}

} // namespace giant::anim
