// Reaching: a pose bent, after its clips have had their say, so that a
// hand lies where it is wanted (offered palm up on the ground, held before
// the chest with someone standing on it), the body bowing and crouching as
// far as that takes while its feet stay where they were.
//
// It is worked out from the skeleton alone, with no clips of reaching: the
// hips are let down and tipped forward (plan_reach chooses how far, from
// the lengths of the legs, the trunk and the arm), each leg bent so its
// foot stays put, and the arm bent so its hand is at the goal (two-bone
// solves: the upper joint and the middle one turn, the end is placed), the
// hand then turned palm up, its fingers the way asked. Everything is in
// the model's space, at the scene's size (a giant's is hers divided by her
// size), facing +z, y up.
//
// A solve touches ten joints' local rotations and one translation and
// runs model_matrices up to six times: tens of microseconds for a character,
// nothing allocated.
#pragma once

#include "giant/anim/skeleton.h"

namespace giant::anim {

inline constexpr u32 k_no_reach_joint = 0xffffffffu;

// The joints a reach turns, by side (0 left, 1 right). `index` and `pinky`
// (the first joints of those fingers) tell which way the palm faces; a rig
// without them reaches all the same, its hand turned as its arm leaves it.
struct ReachJoints {
    u32 hips = k_no_reach_joint;
    u32 upper_arm[2] = {k_no_reach_joint, k_no_reach_joint};
    u32 forearm[2] = {k_no_reach_joint, k_no_reach_joint};
    u32 hand[2] = {k_no_reach_joint, k_no_reach_joint};
    u32 index[2] = {k_no_reach_joint, k_no_reach_joint};
    u32 pinky[2] = {k_no_reach_joint, k_no_reach_joint};
    u32 thigh[2] = {k_no_reach_joint, k_no_reach_joint};
    u32 calf[2] = {k_no_reach_joint, k_no_reach_joint};
    u32 foot[2] = {k_no_reach_joint, k_no_reach_joint};
    // +1 or -1: which way round the hand's joints give the way its palm faces (from the rest pose,
    // where palms face down or toward the body).
    float palm_sign[2] = {1.0f, 1.0f};
    // An arm can reach (the hips and that side's arm are there, in order up the skeleton).
    bool arm(usize side) const;
    // The legs can crouch (both are there).
    bool legs() const;
    bool palm(usize side) const { return index[side] != k_no_reach_joint && pinky[side] != k_no_reach_joint; }
};

// The joints by their names as the usual rigs have them (Mixamo's
// "LeftArm", "LeftForeArm", "LeftHand", "LeftUpLeg", "LeftLeg"; Unreal's
// "upperarm_l", "lowerarm_l", "hand_l", "thigh_l", "calf_l"; Character
// Creator's "CC_Base_L_Upperarm", "CC_Base_L_Forearm", "CC_Base_L_Hand",
// "CC_Base_L_Thigh", "CC_Base_L_Calf"; case, punctuation and any prefix
// ignored; never a helper joint: one whose name begins "ik" or has "twist"
// in it). k_no_reach_joint for one not found.
ReachJoints find_reach_joints(const Skeleton& skeleton);

// What a reach asks of a pose.
struct ReachGoal {
    usize side = 1;       // 0 left, 1 right
    float weight = 0.0f;  // 0: the pose as its clips have it; 1: wholly reached
    Vec3 hand{};          // where the hand joint goes, model space
    float drop = 0.0f;    // metres the hips come down
    float lean = 0.0f;    // radians the trunk tips forward (about the hips)
    float back = 0.0f;    // metres the hips go back as it tips (its weight kept over its feet)
    float palm_up = 1.0f; // 0: the hand turned as the arm leaves it; 1: palm up
    Vec3 fingers{0.0f, 0.0f, 1.0f}; // the way its fingers point, model space (its level part is used)
    bool operator==(const ReachGoal&) const = default;
};

// How far the hips come down and the trunk tips so that `side`'s hand can
// lie at `hand` (model space), as little as will do: its lean first (to
// k_most_lean), then its crouch (to k_most_crouch of its legs' length).
// `model`: the pose it starts from (its clips', or rest). A hand it cannot
// reach even so is reached toward. The goal's weight is 0: its user
// brings it in.
// (Its back as far as level: a rig whose arms are short for its height, as
// Character Creator's can be, has its shoulder an arm's length over the
// ground still at 80 degrees and a deep crouch, and lays no hand before it.)
inline constexpr float k_most_lean = 1.5708f;  // radians
inline constexpr float k_most_crouch = 0.72f;  // of the legs' length
ReachGoal plan_reach(const Skeleton& skeleton, const ReachJoints& joints, std::span<const Mat4> model, usize side,
                     const Vec3& hand, const Vec3& fingers);

// How far short of the goal's hand (model units) the arm stays with that
// plan, from the pose `model` (0: it reaches).
float reach_left(const Skeleton& skeleton, const ReachJoints& joints, std::span<const Mat4> model, const ReachGoal& goal);

// Bends `local` (a whole pose, as sampled) toward the goal and leaves the
// pose's matrices in `model` (as model_matrices would). Nothing is done,
// but `model` filled, when the goal's weight is 0 or its arm is not there.
void apply_reach(const Skeleton& skeleton, const ReachJoints& joints, const ReachGoal& goal,
                 std::span<JointTransform> local, std::span<Mat4> model);

// Bends the chain a -> b -> c (joints in `local`, parents before children,
// `model` their matrices now) so that c is at `target` (model space), as
// near as the two lengths let it; `pole`: the side b goes to (a knee forward,
// an elbow out and back). `model` is not brought up to date.
void solve_two_bones(const Skeleton& skeleton, u32 a, u32 b, u32 c, const Vec3& target, const Vec3& pole,
                     std::span<JointTransform> local, std::span<const Mat4> model);

} // namespace giant::anim
