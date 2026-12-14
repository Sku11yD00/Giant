// A body's soft parts with no bones of their own: buttocks, thighs, belly.
// A rig like Character Creator's gives breasts a joint each (the jiggle
// springs them, editor/src/jiggle.h) but nothing for the rest, so each such
// part is made a little set of morph targets at import: three, one a way
// (its x, y and z in bind space), each moving the part's skin by `unit`
// that way at full weight, the most in its middle and fading smoothly to
// nothing at its edge. A spring on a point of the part, carried by its
// anchor joint, then sets the three weights each frame: the skin lags and
// springs back as the body moves, as a soft joint's would, and the bones,
// clips and skin weights are left as they were (the joints still bend the
// skin as before; the morphs move it in bind space first).
//
// Found from the rig (anim::find_reach_joints: the hips, both thighs and
// calves; none of it found, no soft parts) and the skin round it at rest:
// which way the body faces is from its hips' left and right; a buttock is
// the skin behind its hip joint, from the hip joint's height to a little
// under it; a thigh the flesh between hip and knee, most at its middle; the
// belly the skin in front of and over the hips. Only skin carried mainly
// by the hips, the spine under the arms, or a thigh above its knee moves
// (not a hand that hangs beside a thigh at rest, not the arms).
//
// A rig's own soft joints for a part (soft_joint_name: glutes, a belly)
// stand for it: it gets no morphs (the jiggle springs those joints). The
// skin of soft joints (breasts) and what hangs under them is never moved.
//
// Morph names begin "soft:" ("soft:glute_l:x"); a mesh with too few morph
// slots left (k_max_morph_targets) gets the parts that fit, in the order
// buttocks, belly, thighs, both sides of a pair or neither.
#pragma once

#include "giant/anim/reach.h"
#include "giant/anim/skeleton.h"
#include "giant/core/math.h"
#include "giant/core/types.h"
#include "giant/geometry/mesh.h"

#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace giant::geometry {

// Which soft part a joint is named for (a rig's own soft joints, sprung as joints: the jiggle):
// its name's words (split at anything not a letter, and at a lower letter before a capital),
// any one a part's word, or ending in one after "left"/"right"/"l"/"r" ("LeftBreast").
// "CC_Base_L_Breast", "R_Glute", "belly_jiggle" are; "Breastplate", "Button", "Robust" not.
enum class SoftKind : u8 { none, breast, glute, belly, other };
SoftKind soft_joint_name(std::string_view name);

struct SoftPart {
    std::string name;        // "glute_l", "glute_r", "belly", "thigh_l", "thigh_r"
    u32 anchor = 0;          // the joint carrying its middle (the hips, a thigh)
    Vec3 middle{};           // its middle at rest, model (bind) space
    float unit = 0.0f;       // model units its morphs move it at weight 1
    float reach = 0.0f;      // of the body's height: how far it may stray (as jiggle.h's k_jiggle_reach)
    float pace = 1.0f;       // times the jiggle's swings a second
    u32 morph[3] = {0, 0, 0}; // its x, y, z targets in the mesh's morphs
    bool operator==(const SoftPart&) const = default;
};

inline constexpr const char* k_soft_morph_prefix = "soft:";

// Adds the soft parts' morph targets to `mesh` (bind space, one weight per
// vertex, its vertices at rest) and returns the parts; `dominant` each
// vertex's heaviest joint (0xFFFF none). None when the rig's hips and legs are not found, or the mesh
// already has soft morphs.
std::vector<SoftPart> add_soft_parts(const anim::Skeleton& skeleton, std::span<const u16> dominant, SkinnedTriangleMesh& mesh);

// Swell morphs: for each breast joint of the rig (soft_joint_name breast, not under another), one
// morph target named k_swell_morph_prefix + the joint's name ("swell:CC_Base_L_Breast") that
// fills the breast out all round at weight 1, by about its own radius: each vertex the joint (and
// what hangs under it) carries moves out along its normal, leaning a little away from the
// breast's middle, by its share of that joint's weight (smoothed, the most at the fullest), so
// the breast grows round, not pointed (scaling the joint itself stretches the skin toward its
// tip: it carries the tip fully and the base hardly). A growth pulse sets it
// (AnimationState::set_swell). None when it has one already or no room (k_max_morph_targets).
inline constexpr const char* k_swell_morph_prefix = "swell:";
usize add_swell_morphs(const anim::Skeleton& skeleton, SkinnedTriangleMesh& mesh);

} // namespace giant::geometry
