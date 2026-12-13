#include "giant/geometry/soft_parts.h"

#include <algorithm>
#include <cmath>

namespace giant::geometry {

namespace {

constexpr u16 k_none = 0xFFFF;

// 1 in its middle, 0 from its edge on, smooth at both.
float falloff(float x) {
    if (!(x < 1.0f)) return 0.0f;
    const float k = 1.0f - x * x;
    return k * k;
}

float saturate(float x) { return std::clamp(x, 0.0f, 1.0f); }

bool under(const anim::Skeleton& s, usize joint, u32 top) {
    if (top >= s.size()) return false;
    for (usize guard = 0; joint < s.size() && guard <= s.size(); ++guard) {
        if (joint == top) return true;
        const i32 p = s.parents[joint];
        if (p < 0) return false;
        joint = static_cast<usize>(p);
    }
    return false;
}

Vec3 bind_place(const anim::Skeleton& s, u32 joint) {
    const Mat4 m = anim::affine_inverse(s.inverse_bind[joint]);
    return {m.m[12], m.m[13], m.m[14]};
}

} // namespace

std::vector<SoftPart> add_soft_parts(const anim::Skeleton& skeleton, std::span<const u16> dominant, SkinnedTriangleMesh& mesh) {
    std::vector<SoftPart> out;
    const usize n = skeleton.size();
    const std::vector<Vertex>& vertices = mesh.mesh.vertices;
    if (n == 0 || skeleton.inverse_bind.size() != n || skeleton.parents.size() != n || dominant.size() != vertices.size()) return out;
    for (const MorphTarget& m : mesh.morphs) {
        if (m.name.rfind(k_soft_morph_prefix, 0) == 0) return out;
    }
    const anim::ReachJoints rj = anim::find_reach_joints(skeleton);
    if (rj.hips >= n || !rj.legs()) return out;
    for (usize side = 0; side < 2; ++side) {
        if (rj.thigh[side] >= n || rj.calf[side] >= n) return out;
    }
    // Which vertices may move: carried by the hips, the spine or a thigh above its knee, not an arm.
    std::vector<u8> may(vertices.size(), 0);
    float low = 0.0f, high = 0.0f;
    bool any = false;
    std::vector<u8> joint_may(n, 0);
    for (usize j = 0; j < n; ++j) {
        bool ok = under(skeleton, j, rj.hips) && !under(skeleton, j, rj.calf[0]) && !under(skeleton, j, rj.calf[1]);
        for (usize side = 0; side < 2; ++side) ok = ok && !(rj.upper_arm[side] < n && under(skeleton, j, rj.upper_arm[side]));
        joint_may[j] = ok ? 1 : 0;
    }
    for (usize v = 0; v < vertices.size(); ++v) {
        const Vec3& p = vertices[v].position;
        if (!std::isfinite(p.x) || !std::isfinite(p.y) || !std::isfinite(p.z)) continue;
        low = any ? std::min(low, p.y) : p.y;
        high = any ? std::max(high, p.y) : p.y;
        any = true;
        if (dominant[v] < n && joint_may[dominant[v]] != 0) may[v] = 1;
    }
    const float tall = high - low;
    if (!any || !(tall > 0.0f) || !std::isfinite(tall)) return out;
    const Vec3 hips = bind_place(skeleton, rj.hips);
    const Vec3 thigh[2] = {bind_place(skeleton, rj.thigh[0]), bind_place(skeleton, rj.thigh[1])};
    const Vec3 knee[2] = {bind_place(skeleton, rj.calf[0]), bind_place(skeleton, rj.calf[1])};
    const Vec3 up{0.0f, 1.0f, 0.0f};
    Vec3 left = thigh[0] - thigh[1];
    left.y = 0.0f;
    if (!(length(left) > 1e-3f * tall)) return out;
    left = left / length(left);
    const Vec3 ahead = cross(left, up); // (its left +x: ahead +z)

    // A part's three targets from its weight per vertex (0 for most).
    const auto add = [&](SoftPart part, const std::vector<float>& weight) {
        if (mesh.morphs.size() + 3 > k_max_morph_targets) return;
        part.unit = part.reach * tall;
        bool moves = false;
        for (const float w : weight) moves = moves || w > 0.0f;
        if (!moves || !(part.unit > 0.0f)) return;
        static constexpr const char* k_ways[3] = {"x", "y", "z"};
        for (usize k = 0; k < 3; ++k) {
            part.morph[k] = static_cast<u32>(mesh.morphs.size());
            MorphTarget& t = mesh.morphs.emplace_back();
            t.name = std::string(k_soft_morph_prefix) + part.name + ":" + k_ways[k];
            for (usize v = 0; v < weight.size(); ++v) {
                if (!(weight[v] > 1e-3f)) continue;
                Vec3 d{};
                (k == 0 ? d.x : k == 1 ? d.y : d.z) = weight[v] * part.unit;
                t.deltas.push_back({static_cast<u32>(v), d, {}});
            }
        }
        out.push_back(std::move(part));
    };

    std::vector<float> weight(vertices.size());
    // Buttocks: the skin behind each hip joint, its middle a little under the joint and halfway back.
    for (usize side = 0; side < 2; ++side) {
        const float sign = side == 0 ? 1.0f : -1.0f;
        const Vec3 t = thigh[side];
        float back = 0.0f;
        for (usize v = 0; v < vertices.size(); ++v) {
            const Vec3& p = vertices[v].position;
            if (may[v] == 0 || std::fabs(p.y - t.y) > 0.08f * tall || sign * dot(p - hips, left) < 0.0f) continue;
            back = std::max(back, -dot(p - t, ahead));
        }
        if (!(back > 0.01f * tall)) continue;
        SoftPart part;
        part.name = side == 0 ? "glute_l" : "glute_r";
        part.anchor = rj.hips;
        part.middle = t - ahead * (0.55f * back) - up * (0.04f * tall);
        part.reach = 0.012f;
        part.pace = 1.0f;
        const float radius = 0.1f * tall;
        for (usize v = 0; v < vertices.size(); ++v) {
            const Vec3& p = vertices[v].position;
            weight[v] = may[v] == 0 ? 0.0f
                                    : falloff(length(p - part.middle) / radius) * saturate(-dot(p - t, ahead) / (0.5f * back)) *
                                          saturate(sign * dot(p - hips, left) / (0.03f * tall));
        }
        add(std::move(part), weight);
    }
    // The belly: the skin in front of and over the hips.
    {
        float front = 0.0f;
        for (usize v = 0; v < vertices.size(); ++v) {
            const Vec3& p = vertices[v].position;
            const float over = p.y - hips.y;
            if (may[v] == 0 || over < 0.0f || over > 0.16f * tall || std::fabs(dot(p - hips, left)) > 0.07f * tall) continue;
            front = std::max(front, dot(p - hips, ahead));
        }
        if (front > 0.01f * tall) {
            SoftPart part;
            part.name = "belly";
            part.anchor = rj.hips;
            part.middle = hips + up * (0.07f * tall) + ahead * (0.5f * front);
            part.reach = 0.008f;
            part.pace = 0.9f;
            const float radius = 0.09f * tall;
            for (usize v = 0; v < vertices.size(); ++v) {
                const Vec3& p = vertices[v].position;
                weight[v] = may[v] == 0 ? 0.0f : falloff(length(p - part.middle) / radius) * saturate(dot(p - hips, ahead) / (0.6f * front));
            }
            add(std::move(part), weight);
        }
    }
    // Thighs: the flesh between hip and knee, the most at its middle.
    for (usize side = 0; side < 2; ++side) {
        const Vec3 bone = knee[side] - thigh[side];
        const float span = length(bone);
        if (!(span > 0.05f * tall)) continue;
        const Vec3 along = bone / span;
        SoftPart part;
        part.name = side == 0 ? "thigh_l" : "thigh_r";
        part.anchor = rj.thigh[side];
        part.middle = thigh[side] + bone * 0.45f;
        part.reach = 0.006f;
        part.pace = 1.4f;
        for (usize v = 0; v < vertices.size(); ++v) {
            const Vec3& p = vertices[v].position;
            if (may[v] == 0 || !under(skeleton, dominant[v], rj.thigh[side])) {
                weight[v] = 0.0f;
                continue;
            }
            const Vec3 d = p - thigh[side];
            const float at = dot(d, along) / span;
            const float off = length(d - along * dot(d, along));
            weight[v] = falloff(std::fabs(at - 0.45f) / 0.4f) * falloff(off / (0.12f * tall));
        }
        add(std::move(part), weight);
    }
    return out;
}

} // namespace giant::geometry
