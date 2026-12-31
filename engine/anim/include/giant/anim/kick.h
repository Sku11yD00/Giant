// Kicking: a pose bent, after its clips (and a reach) have had their say, so
// that one leg swings while the other holds the body up: drawn back with the
// knee bent, whipped through to where it is aimed, and set down again, the
// hips brought over the standing foot and the trunk leaning back against the
// swing.
//
// Worked out from the skeleton alone, with no clips of kicking, as a reach is
// (reach.h: the joints it finds, the model's space, at the scene's size,
// facing +z, y up). The caller moves `swing` from drawn back to struck over
// the time its size gives it and brings `weight` in and out.
#pragma once

#include "giant/anim/reach.h"

namespace giant::anim {

inline constexpr float k_kick_back = -0.9f;     // radians its leg is drawn back behind straight down
inline constexpr float k_kick_highest = 1.75f;  // radians forward of straight down at most (a little over level)
inline constexpr float k_kick_most_aside = 0.7f; // radians to either side it aims by its leg alone

struct KickGoal {
    usize side = 1;      // the leg that kicks: 0 left, 1 right
    float weight = 0.0f; // 0: the pose as its clips have it; 1: wholly the kick's
    float swing = 0.0f;  // radians its leg is forward of straight down (less than 0: drawn back)
    float bend = 0.0f;   // 0 the leg straight to 1 the knee folded, its foot half its leg's length from the hip
    float aside = 0.0f;  // radians it goes to its left (+x) of straight before it
    float over = 0.0f;   // 0 to 1: the hips over the standing foot
    float lean = 0.0f;   // radians the trunk leans back
    float toe = 0.0f;    // radians the toes point (less than 0: drawn up)
    bool operator==(const KickGoal&) const = default;
};

// What a kick needs of a file at rest (model units).
struct KickBuild {
    float leg = 0.0f;   // hip to ankle, straight
    float hip = 0.0f;   // the hip joint over the ground (y 0)
    float ankle = 0.0f; // the ankle over the ground
    float foot = 0.0f;  // the ankle to the tip of its toes, over the ground
    Vec3 hip_at[2]{};   // each hip joint
    Vec3 hips_at{};     // the hips' own joint, about which the trunk leans
    Vec3 ankle_at[2]{}; // each ankle, standing
    float shin = 0.0f;  // radians its shins lean forward of straight down
    bool valid() const { return leg > 0.0f && hip > 0.0f; }
};
// Not valid(): no legs to kick with (`joints.legs()`), or legs of no length.
KickBuild kick_build(const Skeleton& skeleton, const ReachJoints& joints, std::span<const Mat4> rest);

// Where the ankle goes with that goal, wholly in (model space): on an arc about its hip, where that
// is once the hips are over the other foot and the trunk leans (from a stand as at rest), never
// lower than it stands. The tip of its toes then. And the swing that brings the ankle to `height`
// over the ground.
Vec3 kick_hip(const KickBuild& build, const KickGoal& goal); // (that hip)
Vec3 kick_ankle(const KickBuild& build, const KickGoal& goal);
Vec3 kick_toe(const KickBuild& build, const KickGoal& goal);
float kick_swing_to(const KickBuild& build, float height);

// Bends `local` (a whole pose, `model` its matrices already) by the goal and brings `model` up to
// date. Nothing is done when its weight is 0 or its legs are not there.
void apply_kick(const Skeleton& skeleton, const ReachJoints& joints, const KickBuild& build, const KickGoal& goal,
                std::span<JointTransform> local, std::span<Mat4> model);

} // namespace giant::anim
