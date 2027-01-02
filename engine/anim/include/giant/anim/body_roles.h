// What each joint of a person's skeleton is (hips, left upper arm, right index
// finger...), worked out from its names and how its joints hang together, so
// that two rigs made by different programs can be compared: Mixamo's
// "mixamorig:LeftForeArm", Unreal's "lowerarm_l", Blender's
// "DEF-forearm.L", 3ds Max's "Bip01 L Forearm" and Character Creator's
// "CC_Base_L_Forearm" are all the left forearm.
#pragma once

#include "giant/anim/skeleton.h"
#include "giant/core/types.h"

#include <span>
#include <string>
#include <vector>

namespace giant::anim {

enum class BodyRole : u8 {
    none, // a helper, a twist joint, a prop, a face, or not known
    hips,
    spine, // `step`: from the hips up
    neck,  // `step`: from the chest up
    head,
    clavicle,
    upper_arm,
    forearm,
    hand,
    thigh,
    calf,
    foot,
    toes,
    thumb, // the fingers: `step` 0 to 2 from the hand out
    index,
    middle,
    ring,
    pinky,
};
enum class BodySide : u8 { middle, left, right };

struct BodyPart {
    BodyRole role = BodyRole::none;
    BodySide side = BodySide::middle;
    u8 step = 0;
    bool operator==(const BodyPart&) const = default;
};

// "left forearm", "spine 2", "right index finger 1".
std::string body_part_name(const BodyPart& part);

// Each joint's part; no part is given twice.
std::vector<BodyPart> body_parts(const Skeleton& skeleton);

// The joint that is `part`, or k_no_joint.
u32 find_part(std::span<const BodyPart> parts, const BodyPart& part);

} // namespace giant::anim
