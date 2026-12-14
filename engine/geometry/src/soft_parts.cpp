#include "giant/geometry/soft_parts.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <unordered_map>

namespace giant::geometry {

namespace {

// 1 in its middle, 0 from its edge on, smooth at both.
float falloff(float x) {
    if (!(x < 1.0f)) return 0.0f;
    const float k = 1.0f - x * x;
    return k * k;
}

float saturate(float x) { return std::clamp(x, 0.0f, 1.0f); }

bool finite3(const Vec3& v) { return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z); }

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

// The lowest joint every one of `joints` is under (or is); none: k_no_reach_joint.
u32 common_root(const anim::Skeleton& s, std::span<const u32> joints) {
    if (joints.empty() || joints[0] >= s.size()) return anim::k_no_reach_joint;
    usize j = joints[0];
    for (usize guard = 0; j < s.size() && guard <= s.size(); ++guard) {
        bool all = true;
        for (const u32 other : joints) all = all && under(s, other, static_cast<u32>(j));
        if (all) return static_cast<u32>(j);
        const i32 p = s.parents[j];
        if (p < 0) break;
        j = static_cast<usize>(p);
    }
    return anim::k_no_reach_joint;
}

Vec3 bind_place(const anim::Skeleton& s, u32 joint) {
    const Mat4 m = anim::affine_inverse(s.inverse_bind[joint]);
    return {m.m[12], m.m[13], m.m[14]};
}

// The value under which `share` of them lie (0 for none).
float share_of(std::vector<float>& values, float share) {
    if (values.empty()) return 0.0f;
    const usize k = std::min(values.size() - 1, static_cast<usize>(share * static_cast<float>(values.size())));
    std::nth_element(values.begin(), values.begin() + static_cast<std::ptrdiff_t>(k), values.end());
    return values[k];
}

bool word_is(std::string_view word, std::string_view part) {
    if (word == part) return true;
    if (word.size() <= part.size() || word.substr(word.size() - part.size()) != part) return false;
    const std::string_view before = word.substr(0, word.size() - part.size());
    return before == "left" || before == "right" || before == "l" || before == "r";
}

} // namespace

SoftKind soft_joint_name(std::string_view name) {
    // Its words, lower case.
    std::vector<std::string> words;
    std::string word;
    for (usize i = 0; i < name.size(); ++i) {
        const unsigned char c = static_cast<unsigned char>(name[i]);
        const bool letter = std::isalpha(c) != 0;
        const bool starts = letter && std::isupper(c) != 0 && i > 0 && std::islower(static_cast<unsigned char>(name[i - 1])) != 0;
        if ((!letter || starts) && !word.empty()) {
            words.push_back(word);
            word.clear();
        }
        if (letter) word.push_back(static_cast<char>(std::tolower(c)));
    }
    if (!word.empty()) words.push_back(word);
    struct Kind {
        const char* word;
        SoftKind kind;
    };
    static constexpr Kind k_kinds[] = {{"breast", SoftKind::breast}, {"breasts", SoftKind::breast}, {"boob", SoftKind::breast},
                                       {"glute", SoftKind::glute},   {"gluteus", SoftKind::glute},    {"buttock", SoftKind::glute},
                                       {"butt", SoftKind::glute},    {"belly", SoftKind::belly},      {"jiggle", SoftKind::other}};
    for (const std::string& w : words) {
        for (const Kind& k : k_kinds) {
            if (word_is(w, k.word)) return k.kind;
        }
    }
    return SoftKind::none;
}

std::vector<SoftPart> add_soft_parts(const anim::Skeleton& skeleton, std::span<const u16> dominant, SkinnedTriangleMesh& mesh) {
    std::vector<SoftPart> out;
    const usize n = skeleton.size();
    const std::vector<Vertex>& vertices = mesh.mesh.vertices;
    if (n == 0 || skeleton.inverse_bind.size() != n || skeleton.parents.size() != n || skeleton.names.size() != n ||
        dominant.size() != vertices.size() || mesh.weights.size() != vertices.size()) {
        return out;
    }
    for (const MorphTarget& m : mesh.morphs) {
        if (m.name.rfind(k_soft_morph_prefix, 0) == 0) return out;
    }
    const anim::ReachJoints rj = anim::find_reach_joints(skeleton);
    if (rj.hips >= n || !rj.legs()) return out;
    for (usize side = 0; side < 2; ++side) {
        // (Arms found too: a hand hanging at her side must be told from her hips.)
        if (rj.thigh[side] >= n || rj.calf[side] >= n || rj.upper_arm[side] >= n) return out;
    }
    // Her body's root: the joint both legs and both arms hang from (whichever of hip and pelvis a
    // rig lists first).
    const u32 ends[4] = {rj.thigh[0], rj.thigh[1], rj.upper_arm[0], rj.upper_arm[1]};
    const u32 root = common_root(skeleton, ends);
    if (root >= n) return out;
    // Her height, by her joints at rest (not what she wears or holds).
    float low = 0.0f, high = 0.0f;
    bool any = false;
    std::vector<Vec3> place(n);
    for (usize j = 0; j < n; ++j) {
        place[j] = bind_place(skeleton, static_cast<u32>(j));
        if (!finite3(place[j])) continue;
        low = any ? std::min(low, place[j].y) : place[j].y;
        high = any ? std::max(high, place[j].y) : place[j].y;
        any = true;
    }
    const float tall = high - low;
    if (!any || !(tall > 0.0f) || !std::isfinite(tall)) return out;
    const Vec3 hips = place[rj.hips];
    // The rig's own soft joints: their parts are left to them, their skin never moved here.
    bool has_glute = false, has_belly = false;
    std::vector<u8> soft_joint(n, 0);
    for (usize j = 0; j < n; ++j) {
        const SoftKind kind = soft_joint_name(skeleton.names[j]);
        has_glute = has_glute || kind == SoftKind::glute;
        has_belly = has_belly || kind == SoftKind::belly;
        const i32 p = skeleton.parents[j];
        const bool below = p >= 0 && static_cast<usize>(p) < j && soft_joint[static_cast<usize>(p)] != 0;
        soft_joint[j] = kind != SoftKind::none || below ? 1 : 0;
    }
    // Which joints' skin may move: her body under the root, not her arms, not under her knees, not
    // a soft joint's, not her neck and head (nor what hangs from them: hair).
    std::vector<u8> joint_may(n, 0);
    std::vector<u8> joint_thigh(n, 0); // 1, 2: under that side's thigh
    for (usize j = 0; j < n; ++j) {
        bool ok = under(skeleton, j, root) && soft_joint[j] == 0 && place[j].y <= hips.y + 0.35f * tall;
        for (usize side = 0; side < 2; ++side) {
            ok = ok && !under(skeleton, j, rj.calf[side]) && !under(skeleton, j, rj.upper_arm[side]);
            if (under(skeleton, j, rj.thigh[side])) joint_thigh[j] = static_cast<u8>(side + 1);
        }
        joint_may[j] = ok ? 1 : 0;
    }
    std::vector<u8> may(vertices.size(), 0);
    for (usize v = 0; v < vertices.size(); ++v) {
        if (dominant[v] < n && joint_may[dominant[v]] != 0 && finite3(vertices[v].position)) may[v] = 1;
    }
    const Vec3 thigh[2] = {place[rj.thigh[0]], place[rj.thigh[1]]};
    const Vec3 knee[2] = {place[rj.calf[0]], place[rj.calf[1]]};
    const Vec3 up{0.0f, 1.0f, 0.0f};
    Vec3 left = thigh[0] - thigh[1];
    left.y = 0.0f;
    if (!(length(left) > 1e-3f * tall)) return out;
    left = left / length(left);
    const Vec3 ahead = cross(left, up); // (its left +x: ahead +z)

    struct Made {
        SoftPart part;
        std::vector<float> weight;
    };
    // A part's anchor: the joint carrying most of its skin, by its weights there.
    const auto anchor_of = [&](const std::vector<float>& weight, u32 otherwise) {
        std::vector<float> by(n, 0.0f);
        for (usize v = 0; v < weight.size(); ++v) {
            if (!(weight[v] > 0.0f)) continue;
            const SkinWeights& w = mesh.weights[v];
            for (usize k = 0; k < 4; ++k) {
                if (w.joints[k] < n) by[w.joints[k]] += weight[v] * static_cast<float>(w.weights[k]);
            }
        }
        const auto most = std::max_element(by.begin(), by.end());
        return most != by.end() && *most > 0.0f ? static_cast<u32>(most - by.begin()) : otherwise;
    };
    // Parts added together (both sides of a pair), or none of them.
    const auto add = [&](std::vector<Made> made) {
        std::erase_if(made, [](const Made& m) { return std::none_of(m.weight.begin(), m.weight.end(), [](float w) { return w > 0.0f; }); });
        if (made.empty() || mesh.morphs.size() + 3 * made.size() > k_max_morph_targets) return;
        for (Made& m : made) {
            SoftPart part = std::move(m.part);
            part.unit = part.reach * tall;
            part.anchor = anchor_of(m.weight, part.anchor);
            static constexpr const char* k_ways[3] = {"x", "y", "z"};
            for (usize k = 0; k < 3; ++k) {
                part.morph[k] = static_cast<u32>(mesh.morphs.size());
                MorphTarget& t = mesh.morphs.emplace_back();
                t.name = std::string(k_soft_morph_prefix) + part.name + ":" + k_ways[k];
                for (usize v = 0; v < m.weight.size(); ++v) {
                    if (!(m.weight[v] > 1e-3f)) continue;
                    Vec3 d{};
                    (k == 0 ? d.x : k == 1 ? d.y : d.z) = m.weight[v] * part.unit;
                    t.deltas.push_back({static_cast<u32>(v), d, {}});
                }
            }
            out.push_back(std::move(part));
        }
    };

    std::vector<float> reach;
    // Buttocks: the skin behind each hip joint, its middle a little under the joint and halfway back
    // (how far back: nearly the furthest of it, so a stray vertex does not move it).
    if (!has_glute) {
        std::vector<Made> pair;
        for (usize side = 0; side < 2; ++side) {
            const float sign = side == 0 ? 1.0f : -1.0f;
            const Vec3 t = thigh[side];
            reach.clear();
            for (usize v = 0; v < vertices.size(); ++v) {
                const Vec3& p = vertices[v].position;
                if (may[v] == 0 || std::fabs(p.y - t.y) > 0.08f * tall || sign * dot(p - hips, left) < 0.0f) continue;
                if (const float b = -dot(p - t, ahead); b > 0.0f) reach.push_back(b);
            }
            const float back = share_of(reach, 0.98f);
            if (!(back > 0.01f * tall)) continue;
            Made m;
            m.part.name = side == 0 ? "glute_l" : "glute_r";
            m.part.anchor = rj.hips;
            m.part.middle = t - ahead * (0.55f * back) - up * (0.04f * tall);
            m.part.reach = 0.012f;
            m.part.pace = 1.0f;
            const float radius = 0.1f * tall;
            m.weight.assign(vertices.size(), 0.0f);
            for (usize v = 0; v < vertices.size(); ++v) {
                const Vec3& p = vertices[v].position;
                if (may[v] == 0) continue;
                m.weight[v] = falloff(length(p - m.part.middle) / radius) * saturate(-dot(p - t, ahead) / (0.5f * back)) *
                              saturate(sign * dot(p - hips, left) / (0.03f * tall));
            }
            pair.push_back(std::move(m));
        }
        if (pair.size() == 2) add(std::move(pair));
    }
    // The belly: the skin in front of and over the hips.
    if (!has_belly) {
        reach.clear();
        for (usize v = 0; v < vertices.size(); ++v) {
            const Vec3& p = vertices[v].position;
            const float over = p.y - hips.y;
            if (may[v] == 0 || over < 0.0f || over > 0.16f * tall || std::fabs(dot(p - hips, left)) > 0.07f * tall) continue;
            if (const float f = dot(p - hips, ahead); f > 0.0f) reach.push_back(f);
        }
        const float front = share_of(reach, 0.98f);
        if (front > 0.01f * tall) {
            Made m;
            m.part.name = "belly";
            m.part.anchor = rj.hips;
            m.part.middle = hips + up * (0.07f * tall) + ahead * (0.5f * front);
            m.part.reach = 0.008f;
            m.part.pace = 0.9f;
            const float radius = 0.09f * tall;
            m.weight.assign(vertices.size(), 0.0f);
            for (usize v = 0; v < vertices.size(); ++v) {
                const Vec3& p = vertices[v].position;
                if (may[v] != 0) m.weight[v] = falloff(length(p - m.part.middle) / radius) * saturate(dot(p - hips, ahead) / (0.6f * front));
            }
            std::vector<Made> one;
            one.push_back(std::move(m));
            add(std::move(one));
        }
    }
    // Thighs: the flesh between hip and knee, the most at its middle.
    {
        std::vector<Made> pair;
        for (usize side = 0; side < 2; ++side) {
            const Vec3 bone = knee[side] - thigh[side];
            const float span = length(bone);
            if (!(span > 0.05f * tall)) continue;
            const Vec3 along = bone / span;
            Made m;
            m.part.name = side == 0 ? "thigh_l" : "thigh_r";
            m.part.anchor = rj.thigh[side];
            m.part.middle = thigh[side] + bone * 0.45f;
            m.part.reach = 0.006f;
            m.part.pace = 1.4f;
            m.weight.assign(vertices.size(), 0.0f);
            for (usize v = 0; v < vertices.size(); ++v) {
                if (may[v] == 0 || joint_thigh[dominant[v]] != side + 1) continue;
                const Vec3 d = vertices[v].position - thigh[side];
                const float at = dot(d, along) / span;
                const float off = length(d - along * dot(d, along));
                m.weight[v] = falloff(std::fabs(at - 0.45f) / 0.4f) * falloff(off / (0.12f * tall));
            }
            pair.push_back(std::move(m));
        }
        if (pair.size() == 2) add(std::move(pair));
    }
    return out;
}

usize add_swell_morphs(const anim::Skeleton& skeleton, SkinnedTriangleMesh& mesh) {
    const usize n = skeleton.size();
    const std::vector<Vertex>& vertices = mesh.mesh.vertices;
    if (n == 0 || skeleton.parents.size() != n || skeleton.names.size() != n || mesh.weights.size() != vertices.size()) return 0;
    for (const MorphTarget& m : mesh.morphs) {
        if (m.name.rfind(k_swell_morph_prefix, 0) == 0) return 0;
    }
    // Each joint's breast (the breast joint it is, or hangs under), none: n.
    std::vector<usize> breast_of(n, n);
    std::vector<u32> breasts;
    for (usize j = 0; j < n; ++j) {
        const i32 p = skeleton.parents[j];
        if (p >= 0 && static_cast<usize>(p) < j && breast_of[static_cast<usize>(p)] < n) {
            breast_of[j] = breast_of[static_cast<usize>(p)];
            continue;
        }
        if (soft_joint_name(skeleton.names[j]) != SoftKind::breast) continue;
        breast_of[j] = breasts.size();
        breasts.push_back(static_cast<u32>(j));
    }
    usize added = 0;
    std::vector<float> weight(vertices.size());
    for (usize b = 0; b < breasts.size(); ++b) {
        if (mesh.morphs.size() >= k_max_morph_targets) break;
        // Its weight on each vertex (the joint's and what hangs under it), and the most of it.
        float most = 0.0f;
        for (usize v = 0; v < vertices.size(); ++v) {
            const SkinWeights& w = mesh.weights[v];
            float sum = 0.0f;
            for (usize k = 0; k < 4; ++k) {
                if (w.joints[k] < n && breast_of[w.joints[k]] == b) sum += static_cast<float>(w.weights[k]) / 255.0f;
            }
            weight[v] = finite3(vertices[v].position) && finite3(vertices[v].normal) ? std::min(sum, 1.0f) : 0.0f;
            most = std::max(most, weight[v]);
        }
        if (!(most > 0.05f)) continue;
        // Its middle and radius, by the skin it carries most (weights squared).
        double total = 0.0;
        DVec3 sum{};
        for (usize v = 0; v < vertices.size(); ++v) {
            const double w = static_cast<double>(weight[v] / most) * static_cast<double>(weight[v] / most);
            if (!(w > 0.0)) continue;
            const Vec3& p = vertices[v].position;
            sum += DVec3{p.x * w, p.y * w, p.z * w};
            total += w;
        }
        if (!(total > 0.0)) continue;
        const Vec3 middle{static_cast<float>(sum.x / total), static_cast<float>(sum.y / total), static_cast<float>(sum.z / total)};
        double far = 0.0;
        for (usize v = 0; v < vertices.size(); ++v) {
            const double w = static_cast<double>(weight[v] / most) * static_cast<double>(weight[v] / most);
            if (w > 0.0) far += w * static_cast<double>(length(vertices[v].position - middle));
        }
        const float radius = static_cast<float>(far / total);
        if (!(radius > 0.0f) || !std::isfinite(radius)) continue;
        // Vertices at one place (split normals, a seam between materials) move as one: their normals
        // summed and their most weight, by the place (welded within a thousandth of the radius).
        struct Place {
            Vec3 normal{};
            float weight = 0.0f;
        };
        std::unordered_map<u64, Place> places;
        const float cell = 1e-3f * radius;
        const auto key = [cell](const Vec3& p) {
            const auto q = [cell](float x) { return static_cast<u64>(static_cast<i64>(std::llround(x / cell)) & 0x1FFFFF); };
            return q(p.x) | (q(p.y) << 21) | (q(p.z) << 42);
        };
        for (usize v = 0; v < vertices.size(); ++v) {
            if (!(weight[v] > 0.0f)) continue;
            Place& at = places[key(vertices[v].position)];
            at.normal += vertices[v].normal;
            at.weight = std::max(at.weight, weight[v]);
        }
        MorphTarget& t = mesh.morphs.emplace_back();
        t.name = std::string(k_swell_morph_prefix) + skeleton.names[breasts[b]];
        for (usize v = 0; v < vertices.size(); ++v) {
            if (!(weight[v] > 0.0f)) continue;
            const Place& at = places[key(vertices[v].position)];
            const float x = saturate(at.weight / most);
            const float s = x * x * (3.0f - 2.0f * x); // (smooth to nothing at its edge)
            if (!(s > 1e-3f)) continue;
            const Vec3 from = vertices[v].position - middle;
            const float away = length(from);
            const float nl = length(at.normal);
            const Vec3 normal = nl > 1e-6f ? at.normal / nl : vertices[v].normal;
            Vec3 way = normal + (away > 1e-6f * radius ? from / away : Vec3{}) * 0.35f;
            const float wl = length(way);
            if (!(wl > 1e-6f)) continue;
            t.deltas.push_back({static_cast<u32>(v), way * (s * radius / wl), {}});
        }
        ++added;
    }
    return added;
}

} // namespace giant::geometry
