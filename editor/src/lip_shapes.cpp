#include "lip_shapes.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <string>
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

// Jaw joints' names, lower case, the best first.
constexpr std::string_view k_jaw_names[] = {
    "cc_base_jawroot", "jaw", "jawroot", "jaw_root", "jaw_bone", "jawbone", "def-jaw", "def_jaw",
    "lowerjaw", "lower_jaw", "jaw_lower", "jaw_jnt", "head_jaw", "bip01_jaw", "bip01 jaw", "facial_c_jaw",
};

// What each viseme opens the jaw by (a share of k_jaw_open_degrees), in the enum's order: rest,
// mbp, fv, ss, ch, aa, e, ih, oh, ou.
constexpr std::array<float, audio::k_viseme_count> k_jaw_open{0.0f, 0.0f, 0.1f, 0.1f, 0.15f, 1.0f, 0.55f, 0.35f, 0.7f, 0.3f};

// The order of a jaw name in k_jaw_names (none: the list's length). Left out first: a namespace
// (up to the last ':', '|' or '.': mixamorig:Jaw, ValveBiped.Bip01_Jaw), then an ending a tool
// numbers or sides copies with (jaw.001, Jaw_01, jawbone.x: a '.' or '_' and digits, or ".x").
usize jaw_rank(std::string_view name) {
    const auto digits = [](std::string_view s) {
        return !s.empty() && std::all_of(s.begin(), s.end(), [](char c) { return c >= '0' && c <= '9'; });
    };
    // The ending first (a '.' in it would be taken for a namespace's).
    const usize end_cut = name.find_last_of("._");
    if (end_cut != std::string_view::npos && end_cut > 0) {
        const std::string_view ending = name.substr(end_cut + 1);
        if (digits(ending) || (name[end_cut] == '.' && (ending == "x" || ending == "X"))) name = name.substr(0, end_cut);
    }
    const usize cut = name.find_last_of(":|.");
    if (cut != std::string_view::npos) name = name.substr(cut + 1);
    if (name.size() > 32) return std::size(k_jaw_names);
    char lower[32];
    for (usize i = 0; i < name.size(); ++i) {
        lower[i] = static_cast<char>(std::tolower(static_cast<unsigned char>(name[i])));
    }
    const std::string_view low(lower, name.size());
    for (usize i = 0; i < std::size(k_jaw_names); ++i) {
        if (low == k_jaw_names[i]) return i;
    }
    return std::size(k_jaw_names);
}

// A matrix's rotation's transpose times model `v` (its columns, scale taken out, dotted with it):
// `v` in that joint's own axes.
Vec3 into_axes(const Mat4& m, const Vec3& v) {
    Vec3 out{};
    for (int c = 0; c < 3; ++c) {
        const Vec4 col = m.column(c);
        const Vec3 unit = normalize_or_zero(Vec3{col.x, col.y, col.z});
        (c == 0 ? out.x : c == 1 ? out.y : out.z) = dot(unit, v);
    }
    return out;
}

Vec3 point_of(const Mat4& m, const Vec3& p) {
    const Vec4 q = m * Vec4{p.x, p.y, p.z, 1.0f};
    return {q.x, q.y, q.z};
}

} // namespace

bool jaw_joint_name(std::string_view name) { return jaw_rank(name) < std::size(k_jaw_names); }

LipJaw find_jaw(const anim::Skeleton& skeleton) {
    LipJaw jaw;
    usize best = std::size(k_jaw_names);
    for (usize j = 0; j < skeleton.size() && j < skeleton.names.size(); ++j) {
        const usize rank = jaw_rank(skeleton.names[j]);
        if (rank < best) {
            best = rank;
            jaw.joint = static_cast<u32>(j);
        }
    }
    if (jaw.joint == k_no_jaw || skeleton.rest.size() != skeleton.size()) return LipJaw{};
    // Turned about model x, in the parent's own axes at rest.
    std::vector<Mat4> rest(skeleton.size());
    anim::model_matrices(skeleton, skeleton.rest, rest);
    const i32 p = skeleton.parents[jaw.joint];
    const Mat4& parent = p < 0 ? skeleton.root : rest[static_cast<usize>(p)];
    Vec3 axis = normalize_or_zero(into_axes(parent, Vec3{1.0f, 0.0f, 0.0f}));
    if (axis == Vec3{}) axis = {1.0f, 0.0f, 0.0f};
    // Which way opens it: a point the jaw carries must drop, not rise. Read from the rest pose
    // turned both ways, so a face looking down -z (VRoid's, some Z-up exports') or a mirrored
    // parent opens its mouth too. The point: the jaw's farthest child joint (the chin or teeth);
    // when that hangs straight down or up from the jaw (both ways drop it alike) or there is none,
    // a step the way the jaw lies ahead of its parent; else towards model +z, where most face.
    const Vec3 forward = into_axes(rest[jaw.joint], Vec3{0.0f, 0.0f, 1.0f});
    Vec3 child{};
    float farthest = 0.0f;
    for (usize c = jaw.joint + 1; c < skeleton.size(); ++c) {
        if (skeleton.parents[c] != static_cast<i32>(jaw.joint)) continue;
        const float d = length(skeleton.rest[c].translation);
        if (d > farthest) {
            farthest = d;
            child = skeleton.rest[c].translation;
        }
    }
    const auto turned_jaw = [&](float sign) {
        std::vector<anim::JointTransform> local(skeleton.rest.begin(), skeleton.rest.end());
        local[jaw.joint].rotation =
            normalize(quat_from_axis_angle(axis, sign * degrees_to_radians(k_jaw_open_degrees)) * local[jaw.joint].rotation);
        std::vector<Mat4> model(skeleton.size());
        anim::model_matrices(skeleton, local, model);
        return model[jaw.joint];
    };
    const Mat4 opened = turned_jaw(1.0f), other = turned_jaw(-1.0f);
    const Vec4 side = rest[jaw.joint].column(0);
    const float scale = length(Vec3{side.x, side.y, side.z}); // (the jaw's own: a rig in centimetres)
    // The jaw's step forward from its parent (a jaw sits ahead of the head), level: the face's way.
    Vec3 ahead{};
    if (p >= 0) {
        const Vec4 at = rest[jaw.joint].column(3), from = rest[static_cast<usize>(p)].column(3);
        const Vec3 step{at.x - from.x, 0.0f, at.z - from.z};
        if (length(step) > 0.25f * length(Vec3{at.x - from.x, at.y - from.y, at.z - from.z})) ahead = into_axes(rest[jaw.joint], normalize_or_zero(step));
    }
    for (const Vec3& probe : {child, ahead, forward}) {
        const float reach = length(probe);
        if (!(reach > 0.0f)) continue;
        // How much higher the point ends turned this way than the other (a share of its reach).
        const float higher = (point_of(opened, probe).y - point_of(other, probe).y) / (reach * scale + 1e-20f);
        if (std::fabs(higher) < 0.05f) continue; // (straight down or up: no telling)
        if (higher > 0.0f) axis = -axis;
        break;
    }
    jaw.axis = axis;
    return jaw;
}

float jaw_openness(const std::array<float, audio::k_viseme_count>& visemes) {
    float open = 0.0f;
    for (usize v = 0; v < audio::k_viseme_count; ++v) open += visemes[v] * k_jaw_open[v];
    return std::isfinite(open) ? std::clamp(open, 0.0f, 1.0f) : 0.0f;
}

void open_jaw(const LipJaw& jaw, float openness, std::span<anim::JointTransform> local, float degrees) {
    if (jaw.joint >= local.size() || !(openness > 0.0f)) return;
    const float radians = degrees_to_radians(std::min(openness, 1.0f) * degrees);
    anim::JointTransform& t = local[jaw.joint];
    t.rotation = normalize(quat_from_axis_angle(jaw.axis, radians) * t.rotation);
}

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


namespace {
// Character Creator's targets that open the mouth, and how far each opens the jaw at full weight
// (a share of k_cc_jaw_open_degrees): its expression Jaw_Open whole, its visemes as k_jaw_open
// opens them (V_Open the "aa").
struct CcJawShape {
    std::string_view name;
    float share;
};
constexpr CcJawShape k_cc_jaw_shapes[] = {
    {"Jaw_Open", 1.0f}, {"Mouth_Open", 1.0f}, {"V_Open", 0.5f}, {"V_Explosive", 0.05f}, {"V_Dental_Lip", 0.05f},
    {"V_Tight_O", 0.35f}, {"V_Tight", 0.05f}, {"V_Wide", 0.25f}, {"V_Affricate", 0.1f}, {"V_Lip_Open", 0.15f},
};
} // namespace

std::vector<std::pair<u32, float>> cc_jaw_morphs(std::span<const geometry::MorphTarget> targets,
                                                 const anim::Skeleton& skeleton, const LipJaw& jaw) {
    std::vector<std::pair<u32, float>> out;
    if (jaw.joint >= skeleton.names.size() || jaw_rank(skeleton.names[jaw.joint]) != 0) return out; // CC_Base_JawRoot only
    for (u32 t = 0; t < targets.size(); ++t) {
        for (const CcJawShape& shape : k_cc_jaw_shapes) {
            if (targets[t].name == shape.name) {
                out.emplace_back(t, shape.share);
                break;
            }
        }
    }
    return out;
}


} // namespace giant::editor
