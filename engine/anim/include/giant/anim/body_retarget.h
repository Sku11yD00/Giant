// A clip made for one person's rig as one for another's, whatever their
// joints are called, however many their spines have, whichever way their
// bones' axes point and however they stood when they were bound (a T pose
// or an A pose): a Mixamo or Unreal walk on a Character Creator character.
//
// Joints are paired by what they are (body_roles.h). For each, the turn the
// clip gives it from its own rig's standing pose is given to the other's,
// in model space, after that one's standing pose has had its arms, legs and
// fingers turned to point as the clip's rig's do. Her build stays hers: no
// length changes; the hips travel as far as her legs are long, and the knees
// give what it takes for each foot to go where the clip's does at that
// scale, so a foot planted there is planted here.
//
// For a clip of the very same rig (same_bone_axes of map_joints_by_name's)
// use retarget (skeleton.h), which copies its turns as they are and needs no
// standing pose.
#pragma once

#include "giant/anim/body_roles.h"
#include "giant/anim/skeleton.h"

#include <array>
#include <span>
#include <string>
#include <vector>

namespace giant::anim {

// Whether the joints `map` pairs have their bones along the same axes, so that one's turns mean
// the same on the other, however each was left standing. (True when there is too little to tell by.
// Bones turned only about their own length are told by the legs, where both stand straight.)
bool same_bone_axes(const Skeleton& from, const Skeleton& to, const JointMap& map);

class BodyRetarget {
public:
    // Made once for two rigs; `problem` says why the clips cannot be taken (empty: they can).
    BodyRetarget(const Skeleton& from, const Skeleton& to);
    const std::string& problem() const { return m_problem; }

    // The clip for `to`, keyed anew at the clip's own rate (24 to 60 a second), without the keys
    // that what lies between their neighbours gives. `morphs` is as retarget's; `dropped` counts
    // the channels that move no part of the body, nor what one hangs from.
    Retargeted retarget(const Clip& clip, std::span<const u32> morphs = {}) const;

private:
    // A joint of `to`: turned as between two joints of `from`.
    struct Pair {
        u32 to = k_no_joint;
        u32 a = k_no_joint;
        u32 b = k_no_joint;
        float t = 0.0f; // 0 is a's turn, 1 is b's
        Quat stands{};  // its model-space rotation when `from` stands
    };

    Skeleton m_from;
    Skeleton m_to;
    std::string m_problem;
    std::vector<Pair> m_pairs;      // by `to`'s joint order (parents first)
    std::vector<Quat> m_unstand;    // per joint of `from`: its standing rotation, undone
    std::vector<bool> m_carries;    // per joint of `from`: a part of the body, or what one hangs from
    Quat m_face{};                  // `from`'s model space to `to`'s (which way each looks)
    u32 m_to_hips = k_no_joint;
    std::array<u32, 2> m_from_thighs{};
    float m_scale = 1.0f;    // her legs over its
    // A joint's place in the axes of the one it hangs from.
    struct Step {
        u32 from = k_no_joint;
        Vec3 by{};
    };
    std::array<std::vector<Step>, 2> m_to_thighs; // from `to`'s hips to each thigh (some hang from the spine)
    // A leg of `to`'s: each joint's place in the one before it (thigh, calf) at rest.
    struct Leg {
        u32 thigh = k_no_joint, calf = k_no_joint, foot = k_no_joint;
        u32 from_foot = k_no_joint;
        Vec3 to_calf{}, to_foot{};
        Vec3 beside{}; // from where the clip's foot comes to, to where hers is, both standing (the body's axes)
    };
    std::array<Leg, 2> m_legs{};
    Quat m_hips_stand{};     // her hips' rotation standing (the body's axes)
    Vec3 m_shift{};          // what is left between the two once scaled: where each stands, its ankles' height
};

} // namespace giant::anim
