// A face's mouth shapes for lip sync (audio/lipsync.h): which of a
// character's morph targets each viseme moves, and how far. Character
// Creator's visemes (V_Open, V_Wide, V_Tight_O ...) where the face has them;
// else ARKit's 52 (jawOpen, mouthFunnel, mouthPucker ...), as most other
// faces (and VRoid, Daz's ARKit set, MetaHuman exports) carry; else, for a
// face with no mouth shapes at all, its jaw joint turned open as the voice
// opens (find_jaw); else none.
#pragma once

#include "giant/anim/skeleton.h"
#include "giant/audio/lipsync.h"
#include "giant/core/math.h"
#include "giant/core/types.h"
#include "giant/geometry/mesh.h"

#include <array>
#include <span>
#include <string_view>
#include <vector>

namespace giant::editor {

struct LipShape {
    u32 morph = 0;   // the target's index in the face's morph targets
    u8 viseme = 0;   // audio::Viseme
    float weight = 0.0f;
};

enum class LipRig : u8 { none, character_creator, arkit, jaw };

// The shapes found (empty: the face has none of either set).
std::vector<LipShape> lip_shapes(std::span<const geometry::MorphTarget> targets, LipRig* rig = nullptr);

// `morphs` (one per target) with the visemes' shapes laid over: each target
// at least what the visemes ask of it (their sum, within 1), so a smile a clip
// plays stays where the mouth is not moved.
void apply_lips(std::span<const LipShape> shapes, const std::array<float, audio::k_viseme_count>& visemes,
                std::span<float> morphs);

// The jaw of a face with no mouth shapes: its joint, and the axis it turns open about, in its
// parent's space (so it turns with the head).
inline constexpr u32 k_no_jaw = 0xFFFFFFFFu;
struct LipJaw {
    u32 joint = k_no_jaw;
    Vec3 axis{1.0f, 0.0f, 0.0f};
};
// How far the jaw opens at the loudest open vowel. Speech opens a jaw some 5 to 15 degrees
// (a yawn or a shout 25 and more); 12 reads as speaking on a face seen from a few metres.
inline constexpr float k_jaw_open_degrees = 12.0f;
// Whether a joint is a jaw by its name (any case; a namespace before ':', '|' or '.' and a copy's
// ending such as .001, _01 or .x left out): CC_Base_JawRoot (Character Creator), jaw (Unreal's,
// VRoid's, most rigs'), mixamorig:Jaw, DEF-jaw (Blender's Rigify), FACIAL_C_Jaw (MetaHuman),
// ValveBiped.Bip01_Jaw, jawbone.x (Auto-Rig Pro), jaw_bone, jaw_root, lower_jaw and the like.
bool jaw_joint_name(std::string_view name);
// The skeleton's jaw (joint k_no_jaw: none), the first by the order jaw_joint_name lists them
// (CC_Base_JawRoot before a plain "jaw"). It turns open about the character's side to side
// axis, model +x: the engine's characters face +z with y up, so a turn about +x takes the chin
// (in front of the jaw's pivot) down, whatever way the rig's own bone axes point (bone roll
// differs from rig to rig: Character Creator's jaw turns about its local z, Rigify's about its
// local x). That axis is taken into the jaw's parent's space at rest, so it turns with the head.
LipJaw find_jaw(const anim::Skeleton& skeleton);
// How open the visemes have the mouth, 0 to 1: the open vowels (aa most, then oh, e, ih, ou),
// a little for the consonants with the teeth apart, closed for mbp and at rest.
float jaw_openness(const std::array<float, audio::k_viseme_count>& visemes);
// The jaw in `local` (a whole pose, before its model matrices) turned open by `openness` (0 to
// 1) of k_jaw_open_degrees, over what the clip gives it.
void open_jaw(const LipJaw& jaw, float openness, std::span<anim::JointTransform> local, float degrees = k_jaw_open_degrees);
// Character Creator's mouth-opening morphs, which open its lips and leave its jaw to its jaw joint
// (CC_Base_JawRoot: the teeth, tongue and chin go with that): each target's index among `targets`
// with the share of k_cc_jaw_open_degrees its whole weight turns the jaw. Empty when the targets
// are not Character Creator's or `jaw` is no CC_Base_JawRoot. Alone, its Jaw_Open stretched the
// chin down with the lips shut (the owner's PC, 2026-12-19).
inline constexpr float k_cc_jaw_open_degrees = 24.0f;
std::vector<std::pair<u32, float>> cc_jaw_morphs(std::span<const geometry::MorphTarget> targets,
                                                 const anim::Skeleton& skeleton, const LipJaw& jaw);

} // namespace giant::editor
