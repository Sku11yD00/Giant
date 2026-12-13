// A face's mouth shapes for lip sync (audio/lipsync.h): which of a
// character's morph targets each viseme moves, and how far. Character
// Creator's visemes (V_Open, V_Wide, V_Tight_O ...) where the face has them;
// else ARKit's 52 (jawOpen, mouthFunnel, mouthPucker ...), as most other
// faces (and VRoid, Daz's ARKit set, MetaHuman exports) carry; else none.
#pragma once

#include "giant/audio/lipsync.h"
#include "giant/core/types.h"
#include "giant/geometry/mesh.h"

#include <array>
#include <span>
#include <vector>

namespace giant::editor {

struct LipShape {
    u32 morph = 0;   // the target's index in the face's morph targets
    u8 viseme = 0;   // audio::Viseme
    float weight = 0.0f;
};

enum class LipRig : u8 { none, character_creator, arkit };

// The shapes found (empty: the face has none of either set).
std::vector<LipShape> lip_shapes(std::span<const geometry::MorphTarget> targets, LipRig* rig = nullptr);

// `morphs` (one per target) with the visemes' shapes laid over: each target
// at least what the visemes ask of it (their sum, within 1), so a smile a clip
// plays stays where the mouth is not moved.
void apply_lips(std::span<const LipShape> shapes, const std::array<float, audio::k_viseme_count>& visemes,
                std::span<float> morphs);

} // namespace giant::editor
