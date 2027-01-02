#include "giant/anim/body_retarget.h"

#include "pose_solve.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <utility>

namespace giant::anim {

namespace {

using pose_solve::place_of;
using pose_solve::rotation_of;
using pose_solve::turn_between;

constexpr BodySide k_sides[] = {BodySide::left, BodySide::right};

// A skeleton's standing pose, seen from the body itself: x to its left, y up, z the way it looks.
struct Standing {
    std::vector<Quat> turns;
    std::vector<Vec3> places; // in the skeleton's model units
};

Quat from_axes(const Vec3& x, const Vec3& y, const Vec3& z) {
    Mat4 m;
    for (int r = 0; r < 3; ++r) {
        m.at(r, 0) = r == 0 ? x.x : r == 1 ? x.y : x.z;
        m.at(r, 1) = r == 0 ? y.x : r == 1 ? y.y : y.z;
        m.at(r, 2) = r == 0 ? z.x : r == 1 ? z.y : z.z;
    }
    return rotation_of(m);
}

// The axis of the space `v` lies along, when it does nearly: a body leans a little one way or
// another by where its rig puts its joints, and stands straight all the same.
Vec3 to_axis(const Vec3& v) {
    const Vec3 n = normalize_or_zero(v);
    const Vec3 a{std::fabs(n.x), std::fabs(n.y), std::fabs(n.z)};
    if (a.x > 0.8f) return {n.x > 0.0f ? 1.0f : -1.0f, 0.0f, 0.0f};
    if (a.y > 0.8f) return {0.0f, n.y > 0.0f ? 1.0f : -1.0f, 0.0f};
    if (a.z > 0.8f) return {0.0f, 0.0f, n.z > 0.0f ? 1.0f : -1.0f};
    return n;
}

struct Joints {
    u32 hips, top; // (`top`: the head, or the last of the spine)
    std::array<u32, 2> upper_arm, forearm, hand, thigh, calf, foot;
};

Joints main_joints(std::span<const BodyPart> parts) {
    Joints j{};
    j.hips = find_part(parts, {BodyRole::hips, BodySide::middle, 0});
    j.top = find_part(parts, {BodyRole::head, BodySide::middle, 0});
    for (usize s = 0; s < 2; ++s) {
        j.upper_arm[s] = find_part(parts, {BodyRole::upper_arm, k_sides[s], 0});
        j.forearm[s] = find_part(parts, {BodyRole::forearm, k_sides[s], 0});
        j.hand[s] = find_part(parts, {BodyRole::hand, k_sides[s], 0});
        j.thigh[s] = find_part(parts, {BodyRole::thigh, k_sides[s], 0});
        j.calf[s] = find_part(parts, {BodyRole::calf, k_sides[s], 0});
        j.foot[s] = find_part(parts, {BodyRole::foot, k_sides[s], 0});
    }
    return j;
}

// Which way the body looks in this pose: its own axes to the pose's space.
Quat facing(const Joints& j, std::span<const Mat4> model) {
    const Vec3 left = place_of(model[j.thigh[0]]);
    const Vec3 right = place_of(model[j.thigh[1]]);
    const Vec3 up = to_axis(place_of(model[j.top]) - (left + right) * 0.5f);
    const Vec3 side = to_axis(left - right);
    const Vec3 ahead = normalize_or_zero(cross(side, up));
    if (!(length_squared(ahead) > 0.0f)) return {};
    return from_axes(normalize_or_zero(cross(up, ahead)), up, ahead);
}

float leg_length(const Joints& j, std::span<const Mat4> model) {
    float sum = 0.0f;
    for (usize s = 0; s < 2; ++s) {
        sum += length(place_of(model[j.calf[s]]) - place_of(model[j.thigh[s]])) + length(place_of(model[j.foot[s]]) - place_of(model[j.calf[s]]));
    }
    return sum * 0.5f;
}

// How much a pose is one of standing straight, 1 at best: legs down, arms straight.
float straightness(const Joints& j, const Quat& face, std::span<const Mat4> model) {
    const auto way = [&](u32 a, u32 b) { return rotate(conjugate(face), normalize_or_zero(place_of(model[b]) - place_of(model[a]))); };
    float least = 1.0f;
    for (usize s = 0; s < 2; ++s) {
        least = std::min({least, -way(j.thigh[s], j.calf[s]).y, -way(j.calf[s], j.foot[s]).y});
        if (j.hand[s] != k_no_joint) least = std::min(least, dot(way(j.upper_arm[s], j.forearm[s]), way(j.forearm[s], j.hand[s])));
    }
    return least;
}

// The standing pose: the one it has with no clip, or the one its mesh was bound in where that
// stands straighter (a file whose joints were saved in the middle of a move).
Standing standing_of(const Skeleton& skeleton, const Joints& j, std::span<const Mat4> rest) {
    std::vector<Mat4> bound;
    if (skeleton.inverse_bind.size() == skeleton.size()) {
        bound.reserve(skeleton.size());
        for (const Mat4& m : skeleton.inverse_bind) bound.push_back(affine_inverse(m));
    }
    Quat face = facing(j, rest);
    const Quat rest_undo = conjugate(face);
    std::span<const Mat4> pose = rest;
    float scale = 1.0f;
    if (!bound.empty()) {
        const float legs = leg_length(j, bound);
        const Quat bound_face = facing(j, bound);
        if (std::isfinite(legs) && legs > 1e-5f && straightness(j, bound_face, bound) > straightness(j, face, rest) + 0.05f) {
            face = bound_face;
            pose = bound;
            scale = leg_length(j, rest) / legs; // (a mesh may be bound in other units than its model's)
        }
    }
    Standing out;
    const Quat undo = conjugate(face);
    for (const Mat4& m : pose) {
        out.turns.push_back(normalize(undo * rotation_of(m)));
        out.places.push_back(rotate(undo, place_of(m)) * scale);
    }
    if (pose.data() != rest.data()) {
        // (The space it was bound in may have its ground elsewhere: its lower foot is as high as the
        // one it stands on with no clip, and it is where that stands.)
        const auto place = [&](u32 k) { return rotate(rest_undo, place_of(rest[k])); };
        const Vec3 thighs = (place(j.thigh[0]) + place(j.thigh[1]) - out.places[j.thigh[0]] - out.places[j.thigh[1]]) * 0.5f;
        const Vec3 by{thighs.x, std::min(place(j.foot[0]).y, place(j.foot[1]).y) - std::min(out.places[j.foot[0]].y, out.places[j.foot[1]].y), thighs.z};
        for (Vec3& p : out.places) p = p + by;
    }
    return out;
}

float dot4(const Quat& a, const Quat& b) { return a.x * b.x + a.y * b.y + a.z * b.z + a.w * b.w; }

Quat slerp(const Quat& a, Quat b, float t) {
    float d = dot4(a, b);
    if (d < 0.0f) {
        b = {-b.x, -b.y, -b.z, -b.w};
        d = -d;
    }
    float u = 1.0f - t;
    float v = t;
    if (d < 0.9995f) {
        const float angle = std::acos(d);
        const float s = std::sin(angle);
        u = std::sin(u * angle) / s;
        v = std::sin(v * angle) / s;
    }
    return normalize(Quat{a.x * u + b.x * v, a.y * u + b.y * v, a.z * u + b.z * v, a.w * u + b.w * v});
}

// What a person's rig needs for its clips to be taken or given; the first it lacks, or empty.
std::string lacks(const Joints& j) {
    const auto side = [](usize s, const char* what) { return std::string(s == 0 ? "left " : "right ") + what; };
    if (j.hips == k_no_joint) return "hips";
    for (usize s = 0; s < 2; ++s) {
        if (j.thigh[s] == k_no_joint) return side(s, "thigh");
        if (j.calf[s] == k_no_joint) return side(s, "calf");
        if (j.foot[s] == k_no_joint) return side(s, "foot");
        if (j.upper_arm[s] == k_no_joint) return side(s, "upper arm");
        if (j.forearm[s] == k_no_joint) return side(s, "forearm");
    }
    if (j.top == k_no_joint) return "head";
    return {};
}

// A leg's thigh and calf (their model-space turns) bent at the knee and swung at the hip so that it
// ends `to_end` from its top, or as near as it is long. `left`: the body's, for which way a
// straight knee bends.
void bend_leg(Quat& thigh, Quat& calf, const Vec3& to_calf, const Vec3& to_foot, const Vec3& to_end, const Vec3& left) {
    const float upper = length(to_calf);
    const float lower = length(to_foot);
    const float whole = upper + lower;
    float far = length(to_end);
    if (!(upper > 1e-5f) || !(lower > 1e-5f) || !(far > 1e-4f * whole)) return;
    // Slows before it is straight (a knee snaps through the last degrees otherwise), but no
    // sooner than it was: a leg that stood straight does.
    const float from = std::clamp(length(rotate(thigh, to_calf) + rotate(calf, to_foot)), 0.99f * whole, whole);
    const float left_over = whole - from;
    if (far > from) far = from + (left_over > 1e-6f * whole ? left_over * (1.0f - std::exp(-(far - from) / left_over)) : 0.0f);
    far = std::max(far, std::fabs(upper - lower) + 1e-4f * whole);
    const Vec3 a = normalize_or_zero(rotate(thigh, to_calf));
    const Vec3 b = normalize_or_zero(rotate(calf, to_foot));
    // The knee's own axis as it is bent, `left` taking over as it straightens.
    Vec3 hinge = cross(a, b) + left * 0.03f;
    hinge = normalize_or_zero(hinge - a * dot(hinge, a));
    if (!(length_squared(hinge) > 0.0f)) return;
    const float bent = std::atan2(dot(cross(a, b), hinge), dot(a, b));
    const float want = std::acos(std::clamp((far * far - upper * upper - lower * lower) / (2.0f * upper * lower), -1.0f, 1.0f));
    calf = normalize(quat_from_axis_angle(hinge, want - bent) * calf);
    const Quat swing = turn_between(rotate(thigh, to_calf) + rotate(calf, to_foot), to_end);
    thigh = normalize(swing * thigh);
    calf = normalize(swing * calf);
}

// The hand's own axes, from its knuckles: toward them, and across them from the first finger to the last.
bool hand_axes(std::span<const BodyPart> parts, const Standing& pose, BodySide side, u32 hand, Quat& out) {
    const u32 index = find_part(parts, {BodyRole::index, side, 0});
    u32 last = find_part(parts, {BodyRole::pinky, side, 0});
    if (last == k_no_joint) last = find_part(parts, {BodyRole::ring, side, 0});
    if (index == k_no_joint || last == k_no_joint) return false;
    const Vec3 y = normalize_or_zero((pose.places[index] + pose.places[last]) * 0.5f - pose.places[hand]);
    const Vec3 across = normalize_or_zero(pose.places[last] - pose.places[index]);
    const Vec3 z = normalize_or_zero(cross(across, y));
    if (!(length_squared(z) > 0.5f)) return false;
    out = from_axes(cross(y, z), y, z);
    return true;
}

} // namespace

bool same_bone_axes(const Skeleton& from, const Skeleton& to, const JointMap& map) {
    const std::vector<BodyPart> parts = body_parts(from);
    std::vector<Mat4> a(from.size());
    std::vector<Mat4> b(to.size());
    model_matrices(from, from.rest, a);
    model_matrices(to, to.rest, b);
    const auto there = [&](u32 j) { return j < map.joint_in_to.size() ? map.joint_in_to[j] : k_no_joint; };
    // Where `c` and `d` lie from one another as joint `j` sees it, in each.
    const auto agree = [&](u32 j, u32 c, u32 d) {
        if (j == k_no_joint || c == k_no_joint || d == k_no_joint) return true;
        if (there(j) == k_no_joint || there(c) == k_no_joint || there(d) == k_no_joint) return true;
        const Vec3 x = rotate(conjugate(rotation_of(a[j])), normalize_or_zero(place_of(a[d]) - place_of(a[c])));
        const Vec3 y = rotate(conjugate(rotation_of(b[there(j)])), normalize_or_zero(place_of(b[there(d)]) - place_of(b[there(c)])));
        if (!(length_squared(x) > 0.0f) || !(length_squared(y) > 0.0f)) return true;
        return dot(x, y) > 0.94f; // 20 degrees
    };
    for (const BodySide side : k_sides) {
        const auto part = [&](BodyRole role) { return find_part(parts, {role, side, 0}); };
        constexpr std::pair<BodyRole, BodyRole> k_bones[] = {{BodyRole::upper_arm, BodyRole::forearm},
                                                             {BodyRole::forearm, BodyRole::hand},
                                                             {BodyRole::thigh, BodyRole::calf},
                                                             {BodyRole::calf, BodyRole::foot}};
        for (const auto& [joint, next] : k_bones) {
            if (!agree(part(joint), part(joint), part(next))) return false;
        }
        if (!agree(part(BodyRole::hand), part(BodyRole::index), part(BodyRole::pinky))) return false;
    }
    return true;
}

std::optional<JointMap> map_joints_by_body(const Skeleton& from, const Skeleton& to) {
    const std::vector<BodyPart> ours = body_parts(from);
    const std::vector<BodyPart> hers = body_parts(to);
    if (!lacks(main_joints(ours)).empty() || !lacks(main_joints(hers)).empty()) return std::nullopt;
    // `from` under `to`'s names, then joined by name.
    Skeleton named = from;
    for (usize j = 0; j < from.size(); ++j) {
        if (ours[j].role == BodyRole::none) continue;
        const u32 t = find_part(hers, ours[j]);
        if (t != k_no_joint) {
            named.names[j] = to.names[t];
        } else if (ours[j].role < BodyRole::thumb) {
            return std::nullopt; // (a finger she lacks is no matter)
        }
    }
    for (usize t = 0; t < to.size(); ++t) {
        if (hers[t].role != BodyRole::none && hers[t].role < BodyRole::thumb && find_part(ours, hers[t]) == k_no_joint) return std::nullopt;
    }
    JointMap map = map_joints_by_name(named, to);
    if (map.duplicates > 0 || !same_bone_axes(from, to, map)) return std::nullopt;
    return map;
}

BodyRetarget::BodyRetarget(const Skeleton& from, const Skeleton& to) : m_from(from), m_to(to) {
    for (const Skeleton* s : {&from, &to}) {
        if (const std::string bad = validate(*s); !bad.empty()) {
            m_problem = bad;
            return;
        }
    }
    const std::vector<BodyPart> ours = body_parts(from);
    const std::vector<BodyPart> hers = body_parts(to);
    const Joints a = main_joints(ours);
    const Joints b = main_joints(hers);
    if (const std::string missing = lacks(a); !missing.empty()) {
        m_problem = "no joint of the file's is named as a " + missing;
        return;
    }
    if (const std::string missing = lacks(b); !missing.empty()) {
        m_problem = "no joint of the character's is named as a " + missing;
        return;
    }
    std::vector<Mat4> rest_a(from.size());
    std::vector<Mat4> rest_b(to.size());
    model_matrices(from, from.rest, rest_a);
    model_matrices(to, to.rest, rest_b);
    const float legs_a = leg_length(a, rest_a);
    const float legs_b = leg_length(b, rest_b);
    if (!std::isfinite(legs_a) || !std::isfinite(legs_b) || !(legs_a > 1e-5f) || !(legs_b > 1e-5f)) {
        m_problem = "its legs have no length";
        return;
    }
    const Standing stand_a = standing_of(from, a, rest_a);
    const Standing stand_b = standing_of(to, b, rest_b);
    m_face = normalize(facing(b, rest_b) * conjugate(facing(a, rest_a)));
    m_scale = legs_b / legs_a;
    m_to_hips = b.hips;
    m_from_thighs = a.thigh;
    const Quat to_face = facing(b, rest_b);
    const auto middle = [](const Standing& s, const std::array<u32, 2>& j) { return (s.places[j[0]] + s.places[j[1]]) * 0.5f; };
    Vec3 shift = middle(stand_b, b.thigh) - middle(stand_a, a.thigh) * m_scale;
    shift.y = middle(stand_b, b.foot).y - middle(stand_a, a.foot).y * m_scale;
    m_shift = rotate(to_face, shift);
    m_hips_to_thighs = rotate(conjugate(rotation_of(rest_b[b.hips])),
                              (place_of(rest_b[b.thigh[0]]) + place_of(rest_b[b.thigh[1]])) * 0.5f - place_of(rest_b[b.hips]));

    const auto offset = [&](u32 above, u32 below) {
        return rotate(conjugate(rotation_of(rest_b[above])), place_of(rest_b[below]) - place_of(rest_b[above]));
    };
    const auto under = [&](u32 j, u32 above) {
        for (i32 p = to.parents[j]; p >= 0; p = to.parents[static_cast<usize>(p)]) {
            if (static_cast<u32>(p) == above) return true;
        }
        return false;
    };
    for (usize s = 0; s < 2; ++s) {
        // (A foot that does not hang from its leg goes where its own joints put it.)
        if (!under(b.thigh[s], b.hips) || !under(b.calf[s], b.thigh[s]) || !under(b.foot[s], b.calf[s])) continue;
        Leg& leg = m_legs[s];
        leg.thigh = b.thigh[s];
        leg.calf = b.calf[s];
        leg.foot = b.foot[s];
        leg.from_foot = a.foot[s];
        leg.to_thigh = offset(b.hips, leg.thigh);
        leg.to_calf = offset(leg.thigh, leg.calf);
        leg.to_foot = offset(leg.calf, leg.foot);
    }

    m_unstand.reserve(from.size());
    for (const Quat& q : stand_a.turns) m_unstand.push_back(conjugate(q));

    // Her joints, parents first; what turns each one's standing pose to point as the file's does.
    std::vector<Quat> aligned(to.size());
    const auto partner = [&](BodyPart part) { return find_part(ours, part); };
    const auto align = [&](u32 ours_from, u32 ours_to, u32 hers_from, u32 hers_to, const Quat& above) {
        if (ours_to == k_no_joint || hers_to == k_no_joint) return above;
        const Vec3 want = stand_a.places[ours_to] - stand_a.places[ours_from];
        const Vec3 has = rotate(above, stand_b.places[hers_to] - stand_b.places[hers_from]);
        return normalize(turn_between(has, want) * above);
    };
    usize spines_a = 0, spines_b = 0, necks_a = 0, necks_b = 0;
    for (const BodyPart& p : ours) {
        spines_a += p.role == BodyRole::spine ? 1u : 0u;
        necks_a += p.role == BodyRole::neck ? 1u : 0u;
    }
    for (const BodyPart& p : hers) {
        spines_b += p.role == BodyRole::spine ? 1u : 0u;
        necks_b += p.role == BodyRole::neck ? 1u : 0u;
    }
    for (u32 t = 0; t < to.size(); ++t) {
        const BodyPart part = hers[t];
        if (part.role == BodyRole::none) continue;
        const auto next = [&](BodyRole role, u8 step = 0) { return BodyPart{role, part.side, step}; };
        const auto above = [&](BodyRole role) {
            const u32 j = find_part(hers, {role, part.side, 0});
            return j != k_no_joint ? aligned[j] : Quat{};
        };
        Pair pair;
        pair.to = t;
        if (part.role == BodyRole::spine || part.role == BodyRole::neck) {
            // However many each has, the last turns as the last, and those below share the way there.
            const bool neck = part.role == BodyRole::neck;
            const usize count_a = neck ? necks_a : spines_a;
            const usize count_b = neck ? necks_b : spines_b;
            const auto at = [&](usize k) { // 0: what the chain stands on
                if (k > 0) return partner({part.role, BodySide::middle, static_cast<u8>(k - 1)});
                return neck && spines_a > 0 ? partner({BodyRole::spine, BodySide::middle, static_cast<u8>(spines_a - 1)}) : a.hips;
            };
            const float along = static_cast<float>(part.step + 1) / static_cast<float>(count_b) * static_cast<float>(count_a);
            const usize low = std::min(static_cast<usize>(along + 1e-4f), count_a);
            pair.a = at(low);
            pair.b = low < count_a ? at(low + 1) : pair.a;
            pair.t = low < count_a ? std::clamp(along - static_cast<float>(low), 0.0f, 1.0f) : 0.0f;
            if (pair.t < 1e-3f) pair.b = pair.a;
        } else {
            pair.a = pair.b = partner(part);
            if (pair.a == k_no_joint) {
                // (A finger or toes the file lacks keep their rest, and so does a collar bone.)
                continue;
            }
        }
        const u32 j = pair.a;
        switch (part.role) {
        case BodyRole::upper_arm: aligned[t] = align(j, partner(next(BodyRole::forearm)), t, find_part(hers, next(BodyRole::forearm)), {}); break;
        case BodyRole::forearm:
            aligned[t] = align(j, partner(next(BodyRole::hand)), t, find_part(hers, next(BodyRole::hand)), above(BodyRole::upper_arm));
            break;
        case BodyRole::thigh: aligned[t] = align(j, partner(next(BodyRole::calf)), t, find_part(hers, next(BodyRole::calf)), {}); break;
        case BodyRole::calf: aligned[t] = align(j, partner(next(BodyRole::foot)), t, find_part(hers, next(BodyRole::foot)), above(BodyRole::thigh)); break;
        case BodyRole::hand: {
            Quat file, own;
            aligned[t] = hand_axes(ours, stand_a, part.side, j, file) && hand_axes(hers, stand_b, part.side, t, own) ? normalize(file * conjugate(own))
                                                                                                             : above(BodyRole::forearm);
            break;
        }
        case BodyRole::thumb:
        case BodyRole::index:
        case BodyRole::middle:
        case BodyRole::ring:
        case BodyRole::pinky: {
            const u32 before = part.step > 0 ? find_part(hers, next(part.role, static_cast<u8>(part.step - 1))) : k_no_joint;
            const u8 after = static_cast<u8>(part.step + 1);
            aligned[t] = align(j, partner(next(part.role, after)), t, find_part(hers, next(part.role, after)),
                               before != k_no_joint ? aligned[before] : above(BodyRole::hand));
            break;
        }
        default: break; // upright, or flat on the ground, in both
        }
        pair.stands = normalize(aligned[t] * stand_b.turns[t]);
        if (t == b.hips) m_hips_stand = pair.stands;
        m_pairs.push_back(pair);
    }
    for (usize s = 0; s < 2; ++s) {
        Leg& leg = m_legs[s];
        if (leg.thigh == k_no_joint) continue;
        // (Where her foot is once her leg points as the file's.)
        const Vec3 foot = stand_b.places[leg.thigh] + rotate(aligned[leg.thigh], stand_b.places[leg.calf] - stand_b.places[leg.thigh]) +
                          rotate(aligned[leg.calf], stand_b.places[leg.foot] - stand_b.places[leg.calf]);
        leg.beside = foot - stand_a.places[leg.from_foot] * m_scale - shift;
    }
    m_paired.assign(from.size(), false);
    for (usize j = 0; j < from.size(); ++j) m_paired[j] = ours[j].role != BodyRole::none;
}

Retargeted BodyRetarget::retarget(const Clip& clip, std::span<const u32> morphs) const {
    Retargeted out;
    out.clip.name = clip.name;
    out.clip.duration = clip.duration;
    if (!m_problem.empty()) return out;
    // The closest keys of any joint that counts set how closely this is keyed.
    float step = 1.0f / 24.0f;
    for (const Channel& c : clip.channels) {
        if (c.path == Path::morph) {
            if (c.joint >= morphs.size() || morphs[c.joint] == k_no_joint) {
                ++out.dropped;
                continue;
            }
            out.clip.channels.push_back(c);
            out.clip.channels.back().joint = morphs[c.joint];
            continue;
        }
        if (c.joint >= m_paired.size() || !m_paired[c.joint]) {
            ++out.dropped;
            continue;
        }
        if (c.times.size() > 1) step = std::min(step, (c.times.back() - c.times.front()) / static_cast<float>(c.times.size() - 1));
    }
    step = std::max(step, 1.0f / 60.0f);
    const float seconds = std::isfinite(clip.duration) ? std::clamp(clip.duration, 0.0f, k_max_clip_seconds) : 0.0f;
    constexpr usize k_most_frames = 60'000; // (an hour at 16 a second)
    const usize frames = seconds > 0.0f ? std::min(static_cast<usize>(std::lround(seconds / step)), k_most_frames - 1) + 1 : 1;

    const auto new_channel = [&](u32 joint, Path path) {
        Channel c;
        c.joint = joint;
        c.path = path;
        c.values.reserve(frames);
        return c;
    };
    std::vector<Channel> turns;
    for (const Pair& p : m_pairs) turns.push_back(new_channel(p.to, Path::rotation));
    Channel travel = new_channel(m_to_hips, Path::translation);
    std::vector<float> times(std::max<usize>(frames, 1));
    std::vector<JointTransform> local(m_from.size());
    std::vector<Mat4> model(m_from.size());
    std::vector<Mat4> hers(m_to.size());
    std::vector<Quat> her_turn(m_to.size());
    model_matrices(m_to, m_to.rest, hers);
    const Quat root_turn = rotation_of(m_to.root);
    const i32 above_hips = m_to.parents[m_to_hips];
    const Mat4 into_hips_parent = affine_inverse(above_hips >= 0 ? hers[static_cast<usize>(above_hips)] : m_to.root);

    for (usize f = 0; f < frames; ++f) {
        times[f] = frames > 1 ? seconds * static_cast<float>(f) / static_cast<float>(frames - 1) : 0.0f;
        sample(m_from, clip, times[f], local);
        model_matrices(m_from, local, model);
        // Every joint's turn in model space.
        const auto follow = [&](u32 t) {
            const i32 parent = m_to.parents[t];
            return normalize((parent >= 0 ? her_turn[static_cast<usize>(parent)] : root_turn) * m_to.rest[t].rotation);
        };
        // (From the body's own axes: with it standing, which way it looks.)
        const auto moved = [&](u32 j) { return normalize(m_face * rotation_of(model[j]) * m_unstand[j]); };
        usize next = 0;
        for (u32 t = 0; t < m_to.size(); ++t) {
            if (next >= m_pairs.size() || m_pairs[next].to != t) {
                her_turn[t] = follow(t);
                continue;
            }
            const Pair& p = m_pairs[next++];
            her_turn[t] = normalize((p.a == p.b ? moved(p.a) : slerp(moved(p.a), moved(p.b), p.t)) * p.stands);
        }
        const auto carried = [&](const Vec3& place) { return rotate(m_face, place) * m_scale + m_shift; };
        const Vec3 thighs = (place_of(model[m_from_thighs[0]]) + place_of(model[m_from_thighs[1]])) * 0.5f;
        const Vec3 hips = carried(thighs) - rotate(her_turn[m_to_hips], m_hips_to_thighs);
        const Vec3 left = rotate(her_turn[m_to_hips] * conjugate(m_hips_stand), Vec3{1.0f, 0.0f, 0.0f});
        for (const Leg& leg : m_legs) {
            if (leg.thigh == k_no_joint) continue;
            const Vec3 thigh = hips + rotate(her_turn[m_to_hips], leg.to_thigh);
            const Vec3 foot = carried(place_of(model[leg.from_foot])) + rotate(moved(leg.from_foot), leg.beside);
            bend_leg(her_turn[leg.thigh], her_turn[leg.calf], leg.to_calf, leg.to_foot, foot - thigh, left);
        }
        // And in its parent's.
        next = 0;
        for (u32 t = 0; t < m_to.size(); ++t) {
            if (next >= m_pairs.size() || m_pairs[next].to != t) {
                her_turn[t] = follow(t); // (again: a leg above it may have bent)
                continue;
            }
            const i32 parent = m_to.parents[t];
            Quat q = normalize(conjugate(parent >= 0 ? her_turn[static_cast<usize>(parent)] : root_turn) * her_turn[t]);
            std::vector<Vec4>& values = turns[next].values;
            if (!values.empty() && dot4({values.back().x, values.back().y, values.back().z, values.back().w}, q) < 0.0f) q = {-q.x, -q.y, -q.z, -q.w};
            values.push_back({q.x, q.y, q.z, q.w});
            ++next;
        }
        const Vec4 at = into_hips_parent * Vec4{hips.x, hips.y, hips.z, 1.0f};
        travel.values.push_back({at.x, at.y, at.z, 0.0f});
    }

    const auto keep = [&](Channel&& c, float least) {
        // One key for what never moves.
        const Vec4 first = c.values.front();
        const bool still = std::all_of(c.values.begin(), c.values.end(), [&](const Vec4& v) {
            return std::fabs(v.x - first.x) <= least && std::fabs(v.y - first.y) <= least && std::fabs(v.z - first.z) <= least &&
                   std::fabs(v.w - first.w) <= least;
        });
        if (still) {
            c.values.resize(1);
            c.times = {0.0f};
        } else {
            c.times = times;
        }
        c.values.shrink_to_fit();
        out.clip.channels.push_back(std::move(c));
    };
    keep(std::move(travel), 0.0f);
    for (Channel& c : turns) keep(std::move(c), 1e-5f);
    return out;
}

} // namespace giant::anim
