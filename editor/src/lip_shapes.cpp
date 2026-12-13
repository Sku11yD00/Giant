#include "lip_shapes.h"

#include <algorithm>
#include <string_view>

namespace giant::editor {

namespace {

using audio::Viseme;

struct Entry {
    Viseme viseme;
    std::string_view target;
    float weight;
};

// Character Creator's own viseme shapes (CC3+, CC4, CC5 heads).
constexpr Entry k_character_creator[] = {
    {Viseme::mbp, "V_Explosive", 1.0f}, {Viseme::fv, "V_Dental_Lip", 1.0f},
    {Viseme::ss, "V_Wide", 0.4f},       {Viseme::ss, "V_Tight", 0.4f},
    {Viseme::ss, "V_Lip_Open", 0.4f},   {Viseme::ch, "V_Lip_Open", 0.3f},
    {Viseme::ch, "V_Affricate", 1.0f},  {Viseme::aa, "V_Open", 1.0f},
    {Viseme::e, "V_Wide", 0.8f},        {Viseme::e, "V_Open", 0.35f},
    {Viseme::ih, "V_Wide", 1.0f},       {Viseme::ih, "V_Open", 0.15f},
    {Viseme::oh, "V_Tight_O", 1.0f},    {Viseme::oh, "V_Open", 0.3f},
    {Viseme::ou, "V_Tight_O", 1.0f},    {Viseme::ou, "V_Tight", 0.3f},
};

// ARKit's blend shapes (both sides where it has two).
constexpr Entry k_arkit[] = {
    {Viseme::mbp, "mouthPressLeft", 0.6f},
    {Viseme::mbp, "mouthPressRight", 0.6f},  {Viseme::mbp, "mouthRollLower", 0.25f},
    {Viseme::fv, "mouthRollLower", 0.6f},    {Viseme::fv, "mouthUpperUpLeft", 0.25f},
    {Viseme::fv, "mouthUpperUpRight", 0.25f}, {Viseme::fv, "jawOpen", 0.08f},
    {Viseme::ss, "jawOpen", 0.08f},          {Viseme::ss, "mouthStretchLeft", 0.3f},
    {Viseme::ss, "mouthStretchRight", 0.3f}, {Viseme::ch, "mouthFunnel", 0.5f},
    {Viseme::ch, "jawOpen", 0.12f},          {Viseme::ch, "mouthShrugUpper", 0.2f},
    {Viseme::aa, "jawOpen", 0.65f},          {Viseme::aa, "mouthLowerDownLeft", 0.3f},
    {Viseme::aa, "mouthLowerDownRight", 0.3f}, {Viseme::e, "jawOpen", 0.35f},
    {Viseme::e, "mouthStretchLeft", 0.45f},  {Viseme::e, "mouthStretchRight", 0.45f},
    {Viseme::ih, "jawOpen", 0.18f},          {Viseme::ih, "mouthStretchLeft", 0.35f},
    {Viseme::ih, "mouthStretchRight", 0.35f}, {Viseme::ih, "mouthSmileLeft", 0.25f},
    {Viseme::ih, "mouthSmileRight", 0.25f},  {Viseme::oh, "jawOpen", 0.4f},
    {Viseme::oh, "mouthFunnel", 0.7f},       {Viseme::ou, "jawOpen", 0.12f},
    {Viseme::ou, "mouthPucker", 0.9f},       {Viseme::ou, "mouthFunnel", 0.3f},
};

std::vector<LipShape> find(std::span<const geometry::MorphTarget> targets, std::span<const Entry> table) {
    std::vector<LipShape> out;
    for (const Entry& e : table) {
        for (usize i = 0; i < targets.size(); ++i) {
            if (targets[i].name == e.target) {
                out.push_back({static_cast<u32>(i), static_cast<u8>(e.viseme), e.weight});
                break;
            }
        }
    }
    return out;
}

} // namespace

std::vector<LipShape> lip_shapes(std::span<const geometry::MorphTarget> targets, LipRig* rig) {
    std::vector<LipShape> out = find(targets, k_character_creator);
    LipRig found = LipRig::character_creator;
    if (out.empty()) {
        out = find(targets, k_arkit);
        found = LipRig::arkit;
    }
    if (out.empty()) found = LipRig::none;
    if (rig != nullptr) *rig = found;
    return out;
}

void apply_lips(std::span<const LipShape> shapes, const std::array<float, audio::k_viseme_count>& visemes,
                std::span<float> morphs) {
    // Each target's sum first (several visemes may move one), then laid over.
    thread_local std::vector<std::pair<u32, float>> sums;
    sums.clear();
    for (const LipShape& s : shapes) {
        if (s.morph >= morphs.size() || s.viseme >= audio::k_viseme_count) continue;
        const float w = visemes[s.viseme] * s.weight;
        const auto it = std::find_if(sums.begin(), sums.end(), [&](const auto& p) { return p.first == s.morph; });
        if (it == sums.end()) {
            sums.emplace_back(s.morph, w);
        } else {
            it->second += w;
        }
    }
    for (const auto& [morph, sum] : sums) morphs[morph] = std::max(morphs[morph], std::min(sum, 1.0f));
}

} // namespace giant::editor
