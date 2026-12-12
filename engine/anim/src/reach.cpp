#include "giant/anim/reach.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <initializer_list>
#include <string>
#include <vector>

namespace giant::anim {

namespace {

// A helper joint for other tools' reaching (Unreal's "ik_hand_l", "ik_foot_root"): "ik" and
// punctuation, at the name's start or after other punctuation.
bool ik_helper(const std::string& name) {
    for (usize i = 0; i + 2 < name.size(); ++i) {
        const auto letter = [&](usize k) { return std::isalnum(static_cast<unsigned char>(name[k])) != 0; };
        if ((i == 0 || !letter(i - 1)) && std::tolower(static_cast<unsigned char>(name[i])) == 'i' &&
            std::tolower(static_cast<unsigned char>(name[i + 1])) == 'k' && !letter(i + 2)) {
            return true;
        }
    }
    return false;
}

std::string plain(const std::string& name) {
    const usize cut = name.find_last_of(":|");
    std::string out;
    for (usize i = cut == std::string::npos ? 0 : cut + 1; i < name.size(); ++i) {
        const unsigned char c = static_cast<unsigned char>(name[i]);
        if (std::isalnum(c) != 0) out.push_back(static_cast<char>(std::tolower(c)));
    }
    return out;
}

bool ends_with_any(const std::string& name, std::initializer_list<const char*> of) {
    return std::any_of(of.begin(), of.end(), [&](const char* n) {
        const std::string s = n;
        return name.size() >= s.size() && name.compare(name.size() - s.size(), s.size(), s) == 0;
    });
}

Vec3 place_of(const Mat4& m) { return {m.at(0, 3), m.at(1, 3), m.at(2, 3)}; }

// A matrix's rotation (its columns' lengths taken out; a mirrored one is not expected).
Quat rotation_of(const Mat4& m) {
    Vec3 x{m.at(0, 0), m.at(1, 0), m.at(2, 0)};
    Vec3 y{m.at(0, 1), m.at(1, 1), m.at(2, 1)};
    Vec3 z{m.at(0, 2), m.at(1, 2), m.at(2, 2)};
    x = normalize_or_zero(x);
    y = normalize_or_zero(y);
    z = normalize_or_zero(z);
    const float trace = x.x + y.y + z.z;
    Quat q;
    if (trace > 0.0f) {
        const float s = std::sqrt(trace + 1.0f) * 2.0f;
        q = {(y.z - z.y) / s, (z.x - x.z) / s, (x.y - y.x) / s, 0.25f * s};
    } else if (x.x > y.y && x.x > z.z) {
        const float s = std::sqrt(std::max(1.0f + x.x - y.y - z.z, 1e-12f)) * 2.0f;
        q = {0.25f * s, (y.x + x.y) / s, (z.x + x.z) / s, (y.z - z.y) / s};
    } else if (y.y > z.z) {
        const float s = std::sqrt(std::max(1.0f + y.y - x.x - z.z, 1e-12f)) * 2.0f;
        q = {(y.x + x.y) / s, 0.25f * s, (z.y + y.z) / s, (z.x - x.z) / s};
    } else {
        const float s = std::sqrt(std::max(1.0f + z.z - x.x - y.y, 1e-12f)) * 2.0f;
        q = {(z.x + x.z) / s, (z.y + y.z) / s, 0.25f * s, (x.y - y.x) / s};
    }
    return normalize(q);
}

float scale_of(const Mat4& m) {
    const float s = length(Vec3{m.at(0, 0), m.at(1, 0), m.at(2, 0)});
    return s > 1e-6f ? s : 1.0f;
}

// The shortest turn that takes `from` to `to` (neither need be a unit).
Quat turn_between(const Vec3& from, const Vec3& to) {
    const Vec3 a = normalize_or_zero(from);
    const Vec3 b = normalize_or_zero(to);
    const float d = dot(a, b);
    if (!(length_squared(a) > 0.0f) || !(length_squared(b) > 0.0f) || d > 0.999999f) return {};
    if (d < -0.999999f) {
        // Opposite: half a turn about anything across them.
        Vec3 across = cross(a, Vec3{1.0f, 0.0f, 0.0f});
        if (length_squared(across) < 1e-6f) across = cross(a, Vec3{0.0f, 1.0f, 0.0f});
        return quat_from_axis_angle(normalize_or_zero(across), k_pi);
    }
    const Vec3 axis = cross(a, b);
    return normalize(Quat{axis.x, axis.y, axis.z, 1.0f + d});
}

// A turn part of the way (from none).
Quat part_of(const Quat& q, float t) {
    const Quat full = q.w < 0.0f ? Quat{-q.x, -q.y, -q.z, -q.w} : q;
    return normalize(Quat{full.x * t, full.y * t, full.z * t, 1.0f + (full.w - 1.0f) * t});
}

// The model-space rotation of joint `j`'s parent (the skeleton's root for a root joint).
Quat parent_rotation(const Skeleton& skeleton, u32 j, std::span<const Mat4> model) {
    const i32 p = skeleton.parents[j];
    return rotation_of(p >= 0 ? model[static_cast<usize>(p)] : skeleton.root);
}

// Joint `j` turned by `turn` (model space) about itself.
void turn_joint(const Skeleton& skeleton, u32 j, const Quat& turn, std::span<JointTransform> local,
                std::span<const Mat4> model) {
    const Quat p = parent_rotation(skeleton, j, model);
    local[j].rotation = normalize(conjugate(p) * turn * p * local[j].rotation);
}

bool in(u32 j, usize n) { return j != k_no_reach_joint && j < n; }

// b under a under ... : `ancestor` is somewhere above `j`.
bool below(const Skeleton& skeleton, u32 j, u32 ancestor) {
    for (i32 p = skeleton.parents[j]; p >= 0; p = skeleton.parents[static_cast<usize>(p)]) {
        if (static_cast<u32>(p) == ancestor) return true;
    }
    return false;
}

} // namespace

bool ReachJoints::arm(usize side) const {
    return side < 2 && hips != k_no_reach_joint && upper_arm[side] != k_no_reach_joint &&
           forearm[side] != k_no_reach_joint && hand[side] != k_no_reach_joint;
}

bool ReachJoints::legs() const {
    for (usize s = 0; s < 2; ++s) {
        if (thigh[s] == k_no_reach_joint || calf[s] == k_no_reach_joint || foot[s] == k_no_reach_joint) return false;
    }
    return hips != k_no_reach_joint;
}

ReachJoints find_reach_joints(const Skeleton& skeleton) {
    ReachJoints joints;
    const usize n = std::min(skeleton.names.size(), skeleton.size());
    const auto take = [](u32& slot, u32 j) {
        if (slot == k_no_reach_joint) slot = j;
    };
    for (usize i = 0; i < n; ++i) {
        const std::string name = plain(skeleton.names[i]);
        const u32 j = static_cast<u32>(i);
        // (Not the helpers that end in the same names: Unreal's "ik_hand_l", "upperarm_twist_01_l".)
        if (ik_helper(skeleton.names[i]) || name.find("twist") != std::string::npos) continue;
        if (name == "hip" || ends_with_any(name, {"hips", "pelvis", "basehip"})) take(joints.hips, j);
        if (ends_with_any(name, {"leftarm", "upperarml", "lupperarm", "leftupperarm"})) take(joints.upper_arm[0], j);
        if (ends_with_any(name, {"rightarm", "upperarmr", "rupperarm", "rightupperarm"})) take(joints.upper_arm[1], j);
        if (ends_with_any(name, {"leftforearm", "lowerarml", "lforearm", "leftlowerarm"})) take(joints.forearm[0], j);
        if (ends_with_any(name, {"rightforearm", "lowerarmr", "rforearm", "rightlowerarm"})) take(joints.forearm[1], j);
        if (ends_with_any(name, {"lefthand", "handl", "lhand"})) take(joints.hand[0], j);
        if (ends_with_any(name, {"righthand", "handr", "rhand"})) take(joints.hand[1], j);
        if (ends_with_any(name, {"lefthandindex1", "index01l", "lindex1", "leftindex1"})) take(joints.index[0], j);
        if (ends_with_any(name, {"righthandindex1", "index01r", "rindex1", "rightindex1"})) take(joints.index[1], j);
        if (ends_with_any(name, {"lefthandpinky1", "pinky01l", "lpinky1", "leftpinky1"})) take(joints.pinky[0], j);
        if (ends_with_any(name, {"righthandpinky1", "pinky01r", "rpinky1", "rightpinky1"})) take(joints.pinky[1], j);
        if (ends_with_any(name, {"leftupleg", "thighl", "lthigh", "leftthigh"})) take(joints.thigh[0], j);
        if (ends_with_any(name, {"rightupleg", "thighr", "rthigh", "rightthigh"})) take(joints.thigh[1], j);
        if (ends_with_any(name, {"leftleg", "calfl", "lcalf", "leftcalf", "leftlowerleg"})) take(joints.calf[0], j);
        if (ends_with_any(name, {"rightleg", "calfr", "rcalf", "rightcalf", "rightlowerleg"})) take(joints.calf[1], j);
        if (ends_with_any(name, {"leftfoot", "footl", "lfoot"})) take(joints.foot[0], j);
        if (ends_with_any(name, {"rightfoot", "footr", "rfoot"})) take(joints.foot[1], j);
    }
    // Only chains that hang together, in order.
    for (usize s = 0; s < 2; ++s) {
        const bool arm = in(joints.upper_arm[s], n) && in(joints.forearm[s], n) && in(joints.hand[s], n) &&
                         below(skeleton, joints.forearm[s], joints.upper_arm[s]) &&
                         below(skeleton, joints.hand[s], joints.forearm[s]);
        if (!arm) joints.upper_arm[s] = joints.forearm[s] = joints.hand[s] = k_no_reach_joint;
        const bool fingers = arm && in(joints.index[s], n) && in(joints.pinky[s], n) &&
                             below(skeleton, joints.index[s], joints.hand[s]) && below(skeleton, joints.pinky[s], joints.hand[s]);
        if (!fingers) joints.index[s] = joints.pinky[s] = k_no_reach_joint;
        const bool leg = in(joints.thigh[s], n) && in(joints.calf[s], n) && in(joints.foot[s], n) &&
                         below(skeleton, joints.calf[s], joints.thigh[s]) && below(skeleton, joints.foot[s], joints.calf[s]);
        if (!leg) joints.thigh[s] = joints.calf[s] = joints.foot[s] = k_no_reach_joint;
    }
    // And only those hanging from the hips.
    for (usize s = 0; s < 2; ++s) {
        if (in(joints.hips, n) && in(joints.upper_arm[s], n) && !below(skeleton, joints.upper_arm[s], joints.hips)) {
            joints.upper_arm[s] = joints.forearm[s] = joints.hand[s] = joints.index[s] = joints.pinky[s] = k_no_reach_joint;
        }
        if (in(joints.hips, n) && in(joints.thigh[s], n) && !below(skeleton, joints.thigh[s], joints.hips)) {
            joints.thigh[s] = joints.calf[s] = joints.foot[s] = k_no_reach_joint;
        }
    }
    // Which way round a hand's joints give its palm: at rest it faces down, or toward the body.
    if (validate(skeleton).empty() && n == skeleton.size() && n > 0) {
        std::vector<Mat4> rest(n);
        model_matrices(skeleton, skeleton.rest, rest);
        for (usize s = 0; s < 2; ++s) {
            if (!joints.palm(s)) continue;
            const Vec3 hand = place_of(rest[joints.hand[s]]);
            const Vec3 index = place_of(rest[joints.index[s]]);
            const Vec3 pinky = place_of(rest[joints.pinky[s]]);
            const Vec3 normal = cross((index + pinky) * 0.5f - hand, pinky - index);
            // (Down in a T or A pose; toward the body, across it, with the arms hung.)
            const float inward = s == 0 ? -1.0f : 1.0f; // (its left side is toward +x: its left palm faces -x)
            // (Hung with the palms turned back, as some rigs rest: neither says, and those face back.)
            const float most = std::max(std::fabs(normal.x), std::fabs(normal.y));
            const float faces = std::fabs(normal.z) > most ? -normal.z
                                : std::fabs(normal.y) >= std::fabs(normal.x) ? -normal.y : normal.x * inward;
            joints.palm_sign[s] = faces >= 0.0f ? 1.0f : -1.0f;
        }
    }
    return joints;
}

void solve_two_bones(const Skeleton& skeleton, u32 a, u32 b, u32 c, const Vec3& target, const Vec3& pole,
                     std::span<JointTransform> local, std::span<const Mat4> model) {
    const Vec3 pa = place_of(model[a]);
    const Vec3 pb = place_of(model[b]);
    const Vec3 pc = place_of(model[c]);
    const float la = length(pb - pa);
    const float lb = length(pc - pb);
    if (!(la > 1e-5f) || !(lb > 1e-5f) || !std::isfinite(target.x) || !std::isfinite(target.y) || !std::isfinite(target.z)) {
        return;
    }
    Vec3 along = target - pa;
    if (!(length_squared(along) > 1e-12f)) along = pc - pa;
    if (!(length_squared(along) > 1e-12f)) along = {0.0f, -1.0f, 0.0f};
    along = normalize_or_zero(along);
    const float least = std::fabs(la - lb) + 1e-3f * (la + lb);
    const float most = (la + lb) * 0.999f;
    const float d = std::clamp(length(target - pa), least, most);
    const Vec3 end = pa + along * d;
    // Where the middle joint goes: on the circle both lengths allow, on the pole's side.
    Vec3 side = pole - along * dot(pole, along);
    if (!(length_squared(side) > 1e-8f) || !std::isfinite(side.x) || !std::isfinite(side.y) || !std::isfinite(side.z)) {
        side = cross(along, Vec3{1.0f, 0.0f, 0.0f});
        if (length_squared(side) < 1e-6f) side = cross(along, Vec3{0.0f, 0.0f, 1.0f});
    }
    side = normalize_or_zero(side);
    const float x = (la * la - lb * lb + d * d) / (2.0f * d);
    const float h = std::sqrt(std::max(la * la - x * x, 0.0f));
    const Vec3 middle = pa + along * x + side * h;
    // The top joint turned so the middle is there, then the middle one so the end is.
    const Quat top = turn_between(pb - pa, middle - pa);
    const Quat under = normalize(top * parent_rotation(skeleton, b, model)); // b's parent, once a has turned
    turn_joint(skeleton, a, top, local, model);
    const Quat bend = turn_between(rotate(top, pc - pb), end - middle);
    local[b].rotation = normalize(conjugate(under) * bend * under * local[b].rotation);
}

ReachGoal plan_reach(const Skeleton& skeleton, const ReachJoints& joints, std::span<const Mat4> model, usize side,
                     const Vec3& hand, const Vec3& fingers) {
    ReachGoal goal;
    goal.side = side < 2 ? side : 1;
    goal.hand = hand;
    goal.fingers = fingers;
    const usize n = skeleton.size();
    if (!joints.arm(goal.side) || model.size() != n || !in(joints.hips, n)) return goal;
    const Vec3 hips = place_of(model[joints.hips]);
    const Vec3 shoulder = place_of(model[joints.upper_arm[goal.side]]);
    const float arm = length(place_of(model[joints.forearm[goal.side]]) - shoulder) +
                      length(place_of(model[joints.hand[goal.side]]) - place_of(model[joints.forearm[goal.side]]));
    float legs = 0.0f;
    if (joints.legs()) {
        for (usize s = 0; s < 2; ++s) {
            legs += 0.5f * (length(place_of(model[joints.calf[s]]) - place_of(model[joints.thigh[s]])) +
                            length(place_of(model[joints.foot[s]]) - place_of(model[joints.calf[s]])));
        }
    }
    const Vec3 up = shoulder - hips; // the trunk, from the hips to this shoulder
    const float reach = 0.92f * arm;
    // As little as will do: each lean tried with the least crouch that brings the shoulder within reach.
    float best = 1e30f;
    const float most_drop = k_most_crouch * legs;
    // (Leans a twelfth of 1.4 rad apart and costed by 1.4, as before the bow went on to level, so the
    // leans tried for a rig that reached then are tried and weighed alike; past 1.4 the steps run on to
    // k_most_lean.)
    constexpr float k_lean_scale = 1.4f;
    for (int step = 0;; ++step) {
        const float lean = std::min(k_lean_scale * static_cast<float>(step) / 12.0f, k_most_lean);
        const float c = std::cos(lean), s = std::sin(lean);
        // (Tipped about x through the hips: y toward z. Its hips go back a third of how far its shoulders go forward.)
        const Vec3 tipped{up.x, up.y * c - up.z * s, up.y * s + up.z * c};
        const float back = joints.legs() ? (tipped.z - up.z) / 3.0f : 0.0f; // (with no legs to follow, its hips stay)
        const Vec3 at{hips.x + tipped.x, hips.y + tipped.y, hips.z + tipped.z - back};
        const float flat = std::hypot(hand.x - at.x, hand.z - at.z);
        float drop = 0.0f;
        if (flat < reach) {
            // The shoulder may be this far above the hand.
            const float above = std::sqrt(reach * reach - flat * flat);
            drop = std::clamp(at.y - hand.y - above, 0.0f, most_drop);
        } else {
            drop = std::clamp(at.y - hand.y, 0.0f, most_drop);
        }
        const float left = std::max(length(Vec3{hand.x - at.x, hand.y - (at.y - drop), hand.z - at.z}) - reach, 0.0f);
        const float cost = lean / k_lean_scale + (most_drop > 0.0f ? 1.5f * drop / most_drop : 0.0f) + 100.0f * left / std::max(arm, 1e-3f);
        if (cost < best) {
            best = cost;
            goal.lean = lean;
            goal.drop = drop;
            goal.back = back;
        }
        if (lean >= k_most_lean) break;
    }
    return goal;
}

float reach_left(const Skeleton& skeleton, const ReachJoints& joints, std::span<const Mat4> model, const ReachGoal& goal) {
    const usize n = skeleton.size();
    const usize side = goal.side;
    if (!joints.arm(side) || model.size() != n || !in(joints.hips, n) || !in(joints.upper_arm[side], n) ||
        !in(joints.forearm[side], n) || !in(joints.hand[side], n)) {
        return 0.0f;
    }
    const Vec3 hips = place_of(model[joints.hips]);
    const Vec3 shoulder = place_of(model[joints.upper_arm[side]]);
    const float arm = length(place_of(model[joints.forearm[side]]) - shoulder) +
                      length(place_of(model[joints.hand[side]]) - place_of(model[joints.forearm[side]]));
    const Vec3 up = shoulder - hips;
    const float c = std::cos(goal.lean), s = std::sin(goal.lean);
    const Vec3 at{hips.x + up.x, hips.y + up.y * c - up.z * s - goal.drop, hips.z + up.y * s + up.z * c - goal.back};
    const float left = length(goal.hand - at) - 0.999f * arm;
    return std::isfinite(left) ? std::max(left, 0.0f) : 1.0e30f; // (a goal that is no place is not reached)
}

void apply_reach(const Skeleton& skeleton, const ReachJoints& joints, const ReachGoal& goal,
                 std::span<JointTransform> local, std::span<Mat4> model) {
    model_matrices(skeleton, local, model);
    const usize n = skeleton.size();
    const usize side = goal.side;
    const float w = std::isfinite(goal.weight) ? std::clamp(goal.weight, 0.0f, 1.0f) : 0.0f;
    if (!(w > 0.0f) || local.size() != n || model.size() != n || !joints.arm(side) || !in(joints.hips, n) ||
        !in(joints.upper_arm[side], n) || !in(joints.forearm[side], n) || !in(joints.hand[side], n)) {
        return;
    }
    bool legs = joints.legs();
    for (usize s = 0; s < 2 && legs; ++s) legs = in(joints.thigh[s], n) && in(joints.calf[s], n) && in(joints.foot[s], n);
    Vec3 feet[2]{};
    Quat feet_turned[2]{};
    if (legs) {
        for (usize s = 0; s < 2; ++s) {
            feet[s] = place_of(model[joints.foot[s]]);
            feet_turned[s] = rotation_of(model[joints.foot[s]]);
        }
    }
    // The hips let down, back, and tipped forward (only as far as the legs can follow: none, no crouch).
    const float lean = std::isfinite(goal.lean) ? std::clamp(goal.lean, 0.0f, k_most_lean) * w : 0.0f;
    const float drop = legs && std::isfinite(goal.drop) ? std::max(goal.drop, 0.0f) * w : 0.0f;
    const float back = legs && std::isfinite(goal.back) ? goal.back * w : 0.0f;
    if (lean > 0.0f || drop > 0.0f || back != 0.0f) {
        const u32 h = joints.hips;
        const i32 p = skeleton.parents[h];
        const Mat4& above = p >= 0 ? model[static_cast<usize>(p)] : skeleton.root;
        const Quat pr = rotation_of(above);
        const Vec3 moved = rotate(conjugate(pr), Vec3{0.0f, -drop, -back}) * (1.0f / scale_of(above));
        local[h].translation = local[h].translation + moved;
        turn_joint(skeleton, h, quat_from_axis_angle({1.0f, 0.0f, 0.0f}, lean), local, model);
        model_matrices(skeleton, local, model);
        if (legs) {
            // Let down as much more as its legs need to keep both feet where they were.
            float more = 0.0f;
            for (usize s = 0; s < 2; ++s) {
                const Vec3 top = place_of(model[joints.thigh[s]]);
                const float leg = 0.995f * (length(place_of(model[joints.calf[s]]) - top) +
                                            length(place_of(model[joints.foot[s]]) - place_of(model[joints.calf[s]])));
                const float flat = std::hypot(feet[s].x - top.x, feet[s].z - top.z);
                const float clear = flat < leg ? std::sqrt(leg * leg - flat * flat) : 0.0f;
                more = std::max(more, (top.y - feet[s].y) - clear);
            }
            if (more > 0.0f) {
                local[h].translation = local[h].translation + rotate(conjugate(pr), Vec3{0.0f, -more, 0.0f}) * (1.0f / scale_of(above));
                model_matrices(skeleton, local, model);
            }
            for (usize s = 0; s < 2; ++s) {
                solve_two_bones(skeleton, joints.thigh[s], joints.calf[s], joints.foot[s], feet[s], {0.0f, 0.0f, 1.0f},
                                local, model);
            }
            model_matrices(skeleton, local, model);
            // Its feet as they stood (flat on what they stand on).
            for (usize s = 0; s < 2; ++s) {
                const Quat pf = parent_rotation(skeleton, joints.foot[s], model);
                local[joints.foot[s]].rotation = normalize(conjugate(pf) * feet_turned[s]);
            }
        }
    }
    // The arm: its hand toward the goal by the weight.
    const u32 hand = joints.hand[side];
    const Vec3 from = place_of(model[hand]);
    const Vec3 to = from + (goal.hand - from) * w;
    const float outward = side == 0 ? 1.0f : -1.0f; // (its left is toward +x)
    solve_two_bones(skeleton, joints.upper_arm[side], joints.forearm[side], hand, to, {0.6f * outward, -0.6f, -0.5f}, local,
                    model);
    model_matrices(skeleton, local, model);
    // The hand palm up, its fingers the way asked.
    const float palm = std::isfinite(goal.palm_up) ? std::clamp(goal.palm_up, 0.0f, 1.0f) * w : 0.0f;
    if (palm > 0.0f && joints.palm(side) && in(joints.index[side], n) && in(joints.pinky[side], n)) {
        const Vec3 at = place_of(model[hand]);
        const Vec3 index = place_of(model[joints.index[side]]);
        const Vec3 pinky = place_of(model[joints.pinky[side]]);
        const Vec3 along = (index + pinky) * 0.5f - at;
        const Vec3 faces = cross(along, pinky - index) * joints.palm_sign[side];
        if (length_squared(along) > 1e-12f && length_squared(faces) > 1e-12f) {
            const Quat upturn = turn_between(faces, {0.0f, 1.0f, 0.0f});
            const Vec3 pointed = rotate(upturn, along);
            Vec3 wanted{goal.fingers.x, 0.0f, goal.fingers.z};
            if (!(length_squared(wanted) > 1e-12f) || !std::isfinite(wanted.x) || !std::isfinite(wanted.z)) wanted = {0.0f, 0.0f, 1.0f};
            const float turn = std::atan2(wanted.x, wanted.z) - std::atan2(pointed.x, pointed.z);
            const Quat whole = quat_from_axis_angle({0.0f, 1.0f, 0.0f}, turn) * upturn;
            turn_joint(skeleton, hand, part_of(whole, palm), local, model);
            model_matrices(skeleton, local, model);
        }
    }
}

} // namespace giant::anim
