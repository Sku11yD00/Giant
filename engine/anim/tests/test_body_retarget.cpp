// Another rig's clips on a character: whose joint is which told from the names
// of the usual programs, and a walk made on one rig right on another with its
// own joint names, bone axes, standing pose, size, spine and way it looks.
#include "giant/anim/body_retarget.h"

#include "giant_test.h"

#include <algorithm>
#include <cmath>
#include <functional>
#include <string>
#include <utility>
#include <vector>

using namespace giant;
using namespace giant::anim;

// As GIANT_CHECK, saying what was wrong.
#define GIANT_CHECK_SAYS(expr, text)                                                  \
    do {                                                                              \
        if (!(expr)) ::giant::test::report_failure(__FILE__, __LINE__, (text).c_str()); \
    } while (false)

namespace {

constexpr BodySide k_left = BodySide::left;
constexpr BodySide k_right = BodySide::right;
constexpr BodySide k_middle = BodySide::middle;

Vec3 place(const Mat4& m) { return {m.at(0, 3), m.at(1, 3), m.at(2, 3)}; }

// How a person's rig may be made.
struct Make {
    std::function<std::string(const BodyPart&)> name;
    float arms_down = 0.0f; // degrees under level: 0 a T pose, 45 an A pose
    usize spines = 3;
    float size = 1.0f;
    float shin = 0.45f;       // of a leg of 0.9
    float faces = 0.0f;       // degrees about up from +Z
    int axes = 0;             // how its bones' axes lie: 0 as the world's, else turned, each joint its own way
    bool fingers = true;
    bool thighs_on_spine = false;
};

std::string number(usize n) { return std::to_string(n); }

std::string mixamo(const BodyPart& p) {
    const std::string side = p.side == k_left ? "Left" : p.side == k_right ? "Right" : "";
    const auto finger = [&](const char* name) { return "mixamorig:" + side + "Hand" + name + number(p.step + 1u); };
    switch (p.role) {
    case BodyRole::hips: return "mixamorig:Hips";
    case BodyRole::spine: return p.step == 0 ? "mixamorig:Spine" : "mixamorig:Spine" + number(p.step);
    case BodyRole::neck: return "mixamorig:Neck";
    case BodyRole::head: return "mixamorig:Head";
    case BodyRole::clavicle: return "mixamorig:" + side + "Shoulder";
    case BodyRole::upper_arm: return "mixamorig:" + side + "Arm";
    case BodyRole::forearm: return "mixamorig:" + side + "ForeArm";
    case BodyRole::hand: return "mixamorig:" + side + "Hand";
    case BodyRole::thigh: return "mixamorig:" + side + "UpLeg";
    case BodyRole::calf: return "mixamorig:" + side + "Leg";
    case BodyRole::foot: return "mixamorig:" + side + "Foot";
    case BodyRole::toes: return "mixamorig:" + side + "ToeBase";
    case BodyRole::index: return finger("Index");
    case BodyRole::pinky: return finger("Pinky");
    case BodyRole::thumb: return finger("Thumb");
    default: return "?";
    }
}

// A scheme of words with the side in front of or behind them.
std::function<std::string(const BodyPart&)> scheme(std::string before, std::string after, const char* left, const char* right,
                                                   std::vector<const char*> words, std::function<std::string(usize)> spine,
                                                   const char* digits) {
    return [=](const BodyPart& p) {
        const std::string side = p.side == k_left ? left : p.side == k_right ? right : "";
        if (p.role == BodyRole::spine) return before + spine(p.step);
        std::string out = before + (after.empty() ? side : "") + words[static_cast<usize>(p.role)];
        if (p.role >= BodyRole::thumb) out += digits + number(p.step + 1u);
        return out + (after.empty() || side.empty() ? "" : after + side);
    };
}

const auto k_unreal = scheme("", "_", "l", "r",
                             {"", "pelvis", "", "neck_01", "head", "clavicle", "upperarm", "lowerarm", "hand", "thigh", "calf", "foot", "ball", "thumb",
                              "index", "middle", "ring", "pinky"},
                             [](usize k) { return "spine_0" + number(k + 1); }, "_0");
const auto k_blender = scheme("DEF-", ".", "L", "R",
                              {"", "hips", "", "neck", "head", "shoulder", "upper_arm", "forearm", "hand", "thigh", "shin", "foot", "toe", "thumb",
                               "f_index", "f_middle", "f_ring", "f_pinky"},
                              [](usize k) { return "spine.00" + number(k + 1); }, ".0");
const auto k_biped_words = scheme("Bip01 ", "", "L ", "R ",
                            {"", "Pelvis", "", "Neck", "Head", "Clavicle", "UpperArm", "Forearm", "Hand", "Thigh", "Calf", "Foot", "Toe0", "Finger thumb",
                             "Finger index", "Finger middle", "Finger ring", "Finger pinky"},
                            [](usize k) { return k == 0 ? std::string("Spine") : "Spine" + number(k); }, "");
// (Its fingers are numbered: "Finger0", "Finger01" and "Finger02" are the thumb's, "Finger1"... the next's.)
std::string k_biped(const BodyPart& p) {
    if (p.role < BodyRole::thumb) return k_biped_words(p);
    const usize finger = static_cast<usize>(p.role) - static_cast<usize>(BodyRole::thumb);
    return std::string(p.side == k_left ? "Bip01 L Finger" : "Bip01 R Finger") + number(finger) + (p.step > 0 ? number(p.step) : "");
}
const auto k_character_creator = scheme("CC_Base_", "", "L_", "R_",
                                        {"", "Hip", "", "NeckTwist01", "Head", "Clavicle", "Upperarm", "Forearm", "Hand", "Thigh", "Calf", "Foot", "ToeBase",
                                         "Thumb", "Index", "Mid", "Ring", "Pinky"},
                                        [](usize k) { return k == 0 ? std::string("Waist") : "Spine0" + number(k); }, "");
const auto k_lower = scheme("", "", "left", "right",
                            {"", "hips", "", "neck", "head", "shoulder", "arm", "forearm", "hand", "upleg", "leg", "foot", "toes", "handthumb", "handindex",
                             "handmiddle", "handring", "handpinky"},
                            [](usize k) { return "spine" + number(k); }, "");
const auto k_vroid = scheme("J_Bip_", "", "L_", "R_",
                            {"", "C_Hips", "", "C_Neck", "C_Head", "Shoulder", "UpperArm", "LowerArm", "Hand", "UpperLeg", "LowerLeg", "Foot", "ToeBase",
                             "Thumb", "Index", "Middle", "Ring", "Little"},
                            [](usize k) { return k == 0 ? std::string("C_Spine") : k == 1 ? std::string("C_Chest") : "C_UpperChest" + number(k); }, "");

struct Person {
    Skeleton skeleton;
    std::vector<BodyPart> parts; // as made
    u32 at(BodyRole role, BodySide side = k_middle, u8 step = 0) const { return find_part(parts, {role, side, step}); }
};

Person person(const Make& make) {
    Person out;
    std::vector<Vec3> places;
    std::vector<Quat> turns;
    const Quat facing = quat_from_axis_angle({0.0f, 1.0f, 0.0f}, degrees_to_radians(make.faces));
    const auto add = [&](BodyPart part, i32 parent, Vec3 at, const std::string& name = {}) {
        const u32 j = static_cast<u32>(out.parts.size());
        out.parts.push_back(part);
        out.skeleton.names.push_back(name.empty() ? make.name(part) : name);
        out.skeleton.parents.push_back(parent);
        places.push_back(rotate(facing, at * make.size));
        const float k = static_cast<float>(j + 1) * static_cast<float>(make.axes);
        turns.push_back(make.axes == 0 ? facing : quat_from_axis_angle({std::sin(k), std::cos(k * 1.7f), std::sin(k * 0.6f + 1.0f)}, k * 0.9f));
        return static_cast<i32>(j);
    };
    const i32 root = add({}, -1, {}, "root");
    const i32 hips = add({BodyRole::hips, k_middle, 0}, root, {0.0f, 1.0f, 0.0f});
    i32 top = hips;
    for (usize k = 0; k < make.spines; ++k) {
        top = add({BodyRole::spine, k_middle, static_cast<u8>(k)}, top, {0.0f, 1.0f + 0.4f * static_cast<float>(k + 1) / static_cast<float>(make.spines), 0.0f});
    }
    const i32 neck = add({BodyRole::neck, k_middle, 0}, top, {0.0f, 1.5f, 0.0f});
    add({BodyRole::head, k_middle, 0}, neck, {0.0f, 1.6f, 0.02f});
    for (const BodySide side : {k_left, k_right}) {
        const float s = side == k_left ? 1.0f : -1.0f;
        const float down = degrees_to_radians(make.arms_down);
        const Vec3 along{s * std::cos(down), -std::sin(down), 0.0f};
        const Vec3 under{-s * std::sin(down), -std::cos(down), 0.0f};
        const Vec3 shoulder{s * 0.18f, 1.45f, 0.0f};
        const i32 clavicle = add({BodyRole::clavicle, side, 0}, top, {s * 0.04f, 1.45f, 0.0f});
        const i32 upper = add({BodyRole::upper_arm, side, 0}, clavicle, shoulder);
        const i32 twist = add({}, upper, shoulder + along * 0.14f, make.name({BodyRole::upper_arm, side, 0}) + "_twist");
        static_cast<void>(twist);
        const i32 fore = add({BodyRole::forearm, side, 0}, upper, shoulder + along * 0.28f);
        const i32 hand = add({BodyRole::hand, side, 0}, fore, shoulder + along * 0.54f);
        if (make.fingers) {
            // Palms under: the first finger ahead, the last behind.
            for (const auto& [finger, ahead] : {std::pair{BodyRole::thumb, 0.05f}, {BodyRole::index, 0.03f}, {BodyRole::pinky, -0.04f}}) {
                i32 before = hand;
                for (u8 k = 0; k < 3; ++k) {
                    before = add({finger, side, k}, before,
                                 shoulder + along * (0.63f + 0.03f * static_cast<float>(k)) + under * (0.004f * static_cast<float>(k)) + Vec3{0.0f, 0.0f, ahead});
                }
            }
        }
        const i32 thigh = add({BodyRole::thigh, side, 0}, make.thighs_on_spine ? hips + 1 : hips, {s * 0.1f, 0.95f, 0.0f});
        const i32 calf = add({BodyRole::calf, side, 0}, thigh, {s * 0.1f, 0.05f + make.shin, 0.0f});
        const i32 foot = add({BodyRole::foot, side, 0}, calf, {s * 0.1f, 0.05f, 0.0f});
        add({BodyRole::toes, side, 0}, foot, {s * 0.1f, 0.01f, 0.12f});
    }
    const usize n = out.parts.size();
    out.skeleton.rest.resize(n);
    out.skeleton.inverse_bind.resize(n);
    for (usize j = 0; j < n; ++j) {
        const i32 p = out.skeleton.parents[j];
        const Quat above = p >= 0 ? turns[static_cast<usize>(p)] : Quat{};
        const Vec3 from = p >= 0 ? places[static_cast<usize>(p)] : Vec3{};
        out.skeleton.rest[j].rotation = normalize(conjugate(above) * turns[j]);
        out.skeleton.rest[j].translation = rotate(conjugate(above), places[j] - from);
    }
    std::vector<Mat4> model(n);
    model_matrices(out.skeleton, out.skeleton.rest, model);
    for (usize j = 0; j < n; ++j) out.skeleton.inverse_bind[j] = affine_inverse(model[j]);
    return out;
}

// Joint `j`'s own axes turned by `by`, everything staying where it is.
void turn_axes(Person& who, u32 j, const Quat& by) {
    Skeleton& s = who.skeleton;
    s.rest[j].rotation = normalize(s.rest[j].rotation * by);
    for (usize c = 0; c < s.size(); ++c) {
        if (s.parents[c] != static_cast<i32>(j)) continue;
        s.rest[c].rotation = normalize(conjugate(by) * s.rest[c].rotation);
        s.rest[c].translation = rotate(conjugate(by), s.rest[c].translation);
    }
    std::vector<Mat4> model(s.size());
    model_matrices(s, s.rest, model);
    for (usize c = 0; c < s.size(); ++c) s.inverse_bind[c] = affine_inverse(model[c]);
}

// A clip of turns in model space about a joint's place, from the pose it stands in: (joint, axis as the body
// looking along +Z has it, degrees at the end).
struct Move {
    u32 joint;
    Vec3 axis;
    float degrees;
};
Clip moves(const Person& who, const Make& make, std::vector<Move> list, Vec3 hips_by = {}) {
    const Skeleton& s = who.skeleton;
    const Quat facing = quat_from_axis_angle({0.0f, 1.0f, 0.0f}, degrees_to_radians(make.faces));
    Clip clip;
    clip.name = "move";
    clip.duration = 1.0f;
    constexpr usize k_frames = 31;
    std::vector<Mat4> model(s.size());
    model_matrices(s, s.rest, model);
    std::vector<Quat> stands(s.size());
    for (usize j = 0; j < s.size(); ++j) {
        const i32 p = s.parents[j];
        stands[j] = normalize((p >= 0 ? stands[static_cast<usize>(p)] : Quat{}) * s.rest[j].rotation);
    }
    std::vector<Channel> channels(s.size());
    Channel travel;
    const u32 hips = who.at(BodyRole::hips);
    for (usize f = 0; f < k_frames; ++f) {
        const float t = static_cast<float>(f) / static_cast<float>(k_frames - 1);
        std::vector<Quat> by(s.size());
        for (usize j = 0; j < s.size(); ++j) {
            const i32 p = s.parents[j];
            by[j] = p >= 0 ? by[static_cast<usize>(p)] : Quat{};
            for (const Move& m : list) {
                if (m.joint == j) by[j] = normalize(quat_from_axis_angle(rotate(facing, m.axis), degrees_to_radians(m.degrees * t)) * by[j]);
            }
            const Quat above = p >= 0 ? by[static_cast<usize>(p)] * stands[static_cast<usize>(p)] : Quat{};
            const Quat q = normalize(conjugate(above) * by[j] * stands[j]);
            channels[j].joint = static_cast<u32>(j);
            channels[j].path = Path::rotation;
            channels[j].times.push_back(t);
            channels[j].values.push_back({q.x, q.y, q.z, q.w});
        }
        travel.times.push_back(t);
        const Vec3 at = s.rest[hips].translation + rotate(conjugate(stands[0]), rotate(facing, hips_by * (t * make.size)));
        travel.values.push_back({at.x, at.y, at.z, 0.0f});
    }
    travel.joint = hips;
    travel.path = Path::translation;
    clip.channels = std::move(channels);
    clip.channels.push_back(std::move(travel));
    return clip;
}

std::vector<Mat4> pose_at(const Skeleton& s, const Clip& clip, float time) {
    std::vector<JointTransform> local(s.size());
    std::vector<Mat4> model(s.size());
    sample(s, clip, time, local);
    model_matrices(s, local, model);
    return model;
}

// Degrees between where a bone points on each, the first looking `faces` degrees round from the other.
float bone_off(const Person& a, std::span<const Mat4> pose_a, const Person& b, std::span<const Mat4> pose_b, BodyPart from, BodyPart to, float faces) {
    const auto way = [&](const Person& who, std::span<const Mat4> pose) {
        return normalize_or_zero(place(pose[find_part(who.parts, to)]) - place(pose[find_part(who.parts, from)]));
    };
    const Vec3 x = rotate(quat_from_axis_angle({0.0f, 1.0f, 0.0f}, degrees_to_radians(-faces)), way(a, pose_a));
    return radians_to_degrees(std::acos(std::clamp(dot(x, way(b, pose_b)), -1.0f, 1.0f)));
}

} // namespace

GIANT_TEST("body roles: a person's joints are told from the names of the usual programs, twists and ends left out") {
    for (const auto& name : {std::function<std::string(const BodyPart&)>(mixamo), std::function<std::string(const BodyPart&)>(k_unreal),
                             std::function<std::string(const BodyPart&)>(k_blender), std::function<std::string(const BodyPart&)>(k_biped),
                             std::function<std::string(const BodyPart&)>(k_character_creator), std::function<std::string(const BodyPart&)>(k_lower),
                             std::function<std::string(const BodyPart&)>(k_vroid)}) {
        Make make;
        make.name = name;
        const Person who = person(make);
        const std::vector<BodyPart> told = body_parts(who.skeleton);
        for (usize j = 0; j < told.size(); ++j) {
            GIANT_CHECK_SAYS(told[j] == who.parts[j], who.skeleton.names[j] + " is told as " + body_part_name(told[j]));
        }
    }
    // Blender's Rigify names hips, neck and head "spine" too.
    Skeleton rigify;
    for (const char* name : {"DEF-spine", "DEF-spine.001", "DEF-spine.002", "DEF-spine.003", "DEF-spine.004", "DEF-spine.005", "DEF-spine.006",
                             "DEF-thigh.L", "DEF-thigh.R", "DEF-thigh.L.001"}) {
        const usize j = rigify.names.size();
        rigify.names.emplace_back(name);
        rigify.parents.push_back(j < 7 ? static_cast<i32>(j) - 1 : j == 9 ? 7 : 0);
    }
    rigify.rest.resize(rigify.names.size());
    rigify.inverse_bind.resize(rigify.names.size());
    const std::vector<BodyPart> parts = body_parts(rigify);
    GIANT_CHECK(parts[0].role == BodyRole::hips && parts[3] == (BodyPart{BodyRole::spine, k_middle, 2}));
    GIANT_CHECK(parts[4].role == BodyRole::neck && parts[5] == (BodyPart{BodyRole::neck, k_middle, 1}) && parts[6].role == BodyRole::head);
    GIANT_CHECK(parts[7].role == BodyRole::thigh && parts[9].role == BodyRole::none); // (the second half of a thigh cut in two)
    GIANT_CHECK(body_parts(Skeleton{}).empty());
    // "shoulder" under a "clavicle" is the upper arm, and "leg" over a "knee" the thigh.
    const auto chain = [](std::initializer_list<const char*> names) {
        Skeleton s;
        for (const char* name : names) {
            s.parents.push_back(static_cast<i32>(s.names.size()) - 1);
            s.names.emplace_back(name);
        }
        s.rest.resize(s.names.size());
        return body_parts(s);
    };
    const std::vector<BodyPart> arm = chain({"hips", "L_clavicle", "L_shoulder", "L_elbow", "L_wrist"});
    GIANT_CHECK(arm[1].role == BodyRole::clavicle && arm[2].role == BodyRole::upper_arm && arm[3].role == BodyRole::forearm && arm[4].role == BodyRole::hand);
    const std::vector<BodyPart> leg = chain({"Hips", "Left leg", "Left knee", "Left ankle", "Left toe"});
    GIANT_CHECK(leg[1].role == BodyRole::thigh && leg[2].role == BodyRole::calf && leg[3].role == BodyRole::foot && leg[4].role == BodyRole::toes);
}

GIANT_TEST("body retarget: a clip from another rig is right on hers: names, axes, T against A pose, size, spine and facing") {
    Make file_make;
    file_make.name = mixamo;
    file_make.axes = 1;
    file_make.size = 1.3f;
    file_make.faces = 180.0f;
    Make her_make;
    her_make.name = k_character_creator;
    her_make.axes = 2;
    her_make.arms_down = 40.0f;
    her_make.spines = 2;
    const Person file = person(file_make);
    const Person her = person(her_make);
    const Clip clip = moves(file, file_make,
                            {{file.at(BodyRole::upper_arm, k_left), {0.0f, 1.0f, 0.0f}, -70.0f},
                             {file.at(BodyRole::forearm, k_left), {0.3f, 1.0f, 0.0f}, -60.0f},
                             {file.at(BodyRole::hand, k_left), {1.0f, 0.0f, 0.0f}, 50.0f},
                             {file.at(BodyRole::index, k_left, 1), {0.0f, 0.0f, 1.0f}, -40.0f},
                             {file.at(BodyRole::upper_arm, k_right), {0.0f, 0.0f, 1.0f}, 70.0f},
                             {file.at(BodyRole::spine, k_middle, 1), {1.0f, 0.0f, 0.0f}, 20.0f},
                             {file.at(BodyRole::spine, k_middle, 2), {1.0f, 0.0f, 0.0f}, 10.0f},
                             {file.at(BodyRole::thigh, k_left), {1.0f, 0.0f, 0.0f}, -60.0f},
                             {file.at(BodyRole::calf, k_left), {1.0f, 0.0f, 0.0f}, 80.0f}},
                            {0.0f, 0.1f, 0.5f});
    GIANT_CHECK(validate(clip, file.skeleton).empty());
    const BodyRetarget retarget(file.skeleton, her.skeleton);
    GIANT_CHECK_SAYS(retarget.problem().empty(), retarget.problem());
    const Retargeted made = retarget.retarget(clip);
    GIANT_CHECK(validate(made.clip, her.skeleton).empty() && made.clip.name == "move" && made.clip.duration == 1.0f);
    GIANT_CHECK(made.dropped == 2); // the twist joints (the root carries the hips)
    using R = BodyRole;
    for (const float t : {0.0f, 0.37f, 1.0f}) {
        const std::vector<Mat4> a = pose_at(file.skeleton, clip, t);
        const std::vector<Mat4> b = pose_at(her.skeleton, made.clip, t);
        for (const BodySide side : {k_left, k_right}) {
            for (const auto& [from, to] : {std::pair{BodyPart{R::upper_arm, side, 0}, BodyPart{R::forearm, side, 0}},
                                           {BodyPart{R::forearm, side, 0}, BodyPart{R::hand, side, 0}},
                                           {BodyPart{R::hand, side, 0}, BodyPart{R::index, side, 0}},
                                           {BodyPart{R::index, side, 0}, BodyPart{R::pinky, side, 0}},
                                           {BodyPart{R::index, side, 1}, BodyPart{R::index, side, 2}},
                                           {BodyPart{R::thigh, side, 0}, BodyPart{R::calf, side, 0}},
                                           {BodyPart{R::calf, side, 0}, BodyPart{R::foot, side, 0}},
                                           {BodyPart{R::foot, side, 0}, BodyPart{R::toes, side, 0}}}) {
                const float off = bone_off(file, a, her, b, from, to, 180.0f);
                GIANT_CHECK_SAYS(off < 1.5f, body_part_name(from) + " off by " + std::to_string(off) + " degrees at " + std::to_string(t));
            }
        }
        // Her chest and head lean as its do, by two joints where it has three.
        GIANT_CHECK(bone_off(file, a, her, b, {R::neck, k_middle, 0}, {R::head, k_middle, 0}, 180.0f) < 1.5f);
        // Her hips go as far as her legs are long (1 / 1.3 of its), the way she looks.
        const Vec3 hips = place(b[her.at(R::hips)]);
        GIANT_CHECK(std::fabs(hips.y - (1.0f + 0.1f * t)) < 0.01f && std::fabs(hips.z - 0.5f * t) < 0.01f && std::fabs(hips.x) < 0.01f);
        // Her build is hers.
        const float upper = length(place(b[her.at(R::forearm, k_left)]) - place(b[her.at(R::upper_arm, k_left)]));
        GIANT_CHECK(std::fabs(upper - 0.28f) < 1e-3f);
    }
}

GIANT_TEST("body retarget: a foot planted in the clip is planted on other legs, and knees do not snap") {
    Make file_make;
    file_make.name = k_unreal;
    Make her_make;
    her_make.name = mixamo;
    her_make.axes = 3;
    her_make.shin = 0.36f; // the same leg, its knee elsewhere
    const Person file = person(file_make);
    const Person her = person(her_make);
    // A crouch: hips down by what the bent legs are shorter, feet where they stood.
    const float bend = 35.0f;
    Clip clip = moves(file, file_make,
                      {{file.at(BodyRole::thigh, k_left), {1.0f, 0.0f, 0.0f}, -bend},
                       {file.at(BodyRole::calf, k_left), {1.0f, 0.0f, 0.0f}, 2.0f * bend},
                       {file.at(BodyRole::foot, k_left), {1.0f, 0.0f, 0.0f}, -bend},
                       {file.at(BodyRole::thigh, k_right), {1.0f, 0.0f, 0.0f}, -bend},
                       {file.at(BodyRole::calf, k_right), {1.0f, 0.0f, 0.0f}, 2.0f * bend},
                       {file.at(BodyRole::foot, k_right), {1.0f, 0.0f, 0.0f}, -bend}});
    for (Channel& c : clip.channels) {
        if (c.path != Path::translation) continue;
        for (usize k = 0; k < c.times.size(); ++k) c.values[k].y = 1.0f - 0.9f * (1.0f - std::cos(degrees_to_radians(bend * c.times[k])));
    }
    const BodyRetarget retarget(file.skeleton, her.skeleton);
    const Retargeted made = retarget.retarget(clip);
    const Vec3 stood = place(pose_at(her.skeleton, made.clip, 0.0f)[her.at(BodyRole::foot, k_left)]);
    Vec3 knee_before = place(pose_at(her.skeleton, made.clip, 0.0f)[her.at(BodyRole::calf, k_left)]);
    for (int f = 1; f <= 60; ++f) {
        const std::vector<Mat4> pose = pose_at(her.skeleton, made.clip, static_cast<float>(f) / 60.0f);
        const float slid = length(place(pose[her.at(BodyRole::foot, k_left)]) - stood);
        GIANT_CHECK_SAYS(slid < 0.004f, "slid " + std::to_string(slid) + " m at frame " + std::to_string(f));
        const Vec3 knee = place(pose[her.at(BodyRole::calf, k_left)]);
        GIANT_CHECK(length(knee - knee_before) < 0.03f && knee.z > -0.01f);
        knee_before = knee;
    }
}

GIANT_TEST("body retarget: a file saved in the middle of a move is stood up by the pose its mesh was bound in") {
    Make make;
    make.name = k_blender;
    make.axes = 1;
    Person file = person(make);
    Make her_make;
    her_make.name = k_character_creator;
    const Person her = person(her_make);
    const Clip clip = moves(file, make, {{file.at(BodyRole::forearm, k_left), {0.0f, 1.0f, 0.0f}, -60.0f}});
    const Retargeted straight = BodyRetarget(file.skeleton, her.skeleton).retarget(clip);
    // Its joints left as they are with an arm and a leg bent, and its mesh bound in a hundred times the units.
    const Clip bent = moves(file, make, {{file.at(BodyRole::forearm, k_left), {0.0f, 1.0f, 0.0f}, -100.0f},
                                         {file.at(BodyRole::thigh, k_left), {1.0f, 0.0f, 0.0f}, -70.0f},
                                         {file.at(BodyRole::calf, k_left), {1.0f, 0.0f, 0.0f}, 80.0f}});
    Skeleton posed = file.skeleton;
    sample(file.skeleton, bent, 1.0f, posed.rest);
    for (Mat4& m : posed.inverse_bind) {
        Mat4 bind = affine_inverse(m);
        for (int c = 0; c < 4; ++c) {
            for (int r = 0; r < 3; ++r) bind.at(r, c) *= 100.0f;
        }
        m = affine_inverse(bind);
    }
    const BodyRetarget retarget(posed, her.skeleton);
    GIANT_CHECK_SAYS(retarget.problem().empty(), retarget.problem());
    const Retargeted made = retarget.retarget(clip);
    const std::vector<Mat4> a = pose_at(her.skeleton, straight.clip, 1.0f);
    const std::vector<Mat4> b = pose_at(her.skeleton, made.clip, 1.0f);
    for (usize j = 0; j < a.size(); ++j) GIANT_CHECK_SAYS(length(place(a[j]) - place(b[j])) < 0.01f, her.skeleton.names[j]);
    // Saved in the middle of a jump, bound standing on the ground: she stands on it too.
    posed.inverse_bind = file.skeleton.inverse_bind;
    posed.rest[file.at(BodyRole::hips)].translation = posed.rest[file.at(BodyRole::hips)].translation * 1.5f;
    const Retargeted landed = BodyRetarget(posed, her.skeleton).retarget(clip);
    const std::vector<Mat4> c = pose_at(her.skeleton, landed.clip, 1.0f);
    for (usize j = 0; j < a.size(); ++j) GIANT_CHECK_SAYS(length(place(a[j]) - place(c[j])) < 0.01f, her.skeleton.names[j] + " after a jump");
}

GIANT_TEST("body retarget: names alone do not make one rig: bones along other axes, hips or feet turned, legs rolled") {
    Make make;
    make.name = mixamo;
    make.axes = 1;
    const Person file = person(make);
    const auto same = [&](const Person& other) {
        return same_bone_axes(file.skeleton, other.skeleton, map_joints_by_name(file.skeleton, other.skeleton));
    };
    GIANT_CHECK(same(file));
    // Her own rig of another size, an A pose, or left in the middle of a move, is still hers.
    Make other = make;
    other.size = 1.6f;
    GIANT_CHECK(same(person(other)));
    Person posed = person(make);
    const Clip move = moves(file, make, {{file.at(BodyRole::upper_arm, k_left), {0.0f, 0.0f, 1.0f}, -60.0f},
                                         {file.at(BodyRole::forearm, k_right), {1.0f, 0.0f, 0.0f}, 110.0f},
                                         {file.at(BodyRole::thigh, k_left), {1.0f, 0.0f, 0.0f}, -80.0f},
                                         {file.at(BodyRole::calf, k_left), {1.0f, 0.0f, 0.0f}, 90.0f},
                                         {file.at(BodyRole::spine, k_middle, 0), {1.0f, 0.0f, 0.0f}, 40.0f}});
    sample(file.skeleton, move, 1.0f, posed.skeleton.rest);
    GIANT_CHECK(same(posed));
    // Every joint another way; then one kind alone.
    other = make;
    other.axes = 2;
    GIANT_CHECK(!same(person(other)));
    for (const auto& [role, side] : {std::pair{BodyRole::hips, k_middle}, {BodyRole::foot, k_right}}) {
        Person turned = person(make);
        turn_axes(turned, turned.at(role, side), quat_from_axis_angle({0.3f, 1.0f, 0.5f}, 1.6f));
        GIANT_CHECK(!same(turned));
    }
    Person rolled = person(make);
    for (const auto& [role, next] : {std::pair{BodyRole::thigh, BodyRole::calf}, {BodyRole::calf, BodyRole::foot}}) {
        const u32 j = rolled.at(role, k_left);
        turn_axes(rolled, j, quat_from_axis_angle(normalize_or_zero(rolled.skeleton.rest[rolled.at(next, k_left)].translation), 1.57f));
    }
    GIANT_CHECK(!same(rolled));
}

GIANT_TEST("body retarget: thighs that hang from the spine stay under her as it bends") {
    Make make;
    make.name = mixamo;
    const Person file = person(make);
    make.name = k_biped;
    make.thighs_on_spine = true;
    make.axes = 1;
    const Person her = person(make);
    const Clip bow = moves(file, make, {{file.at(BodyRole::spine, k_middle, 0), {1.0f, 0.0f, 0.0f}, 40.0f}});
    const BodyRetarget retarget(file.skeleton, her.skeleton);
    GIANT_CHECK_SAYS(retarget.problem().empty(), retarget.problem());
    const Retargeted made = retarget.retarget(bow);
    const Vec3 foot = place(pose_at(her.skeleton, made.clip, 1.0f)[her.at(BodyRole::foot, k_left)]);
    const float off = length(foot - Vec3{0.1f, 0.05f, 0.0f});
    GIANT_CHECK_SAYS(off < 0.005f, "off by " + std::to_string(off));
}

GIANT_TEST("body retarget: an hour of two keys is a few keys here, and keys left out are where those kept say") {
    Make make;
    make.name = mixamo;
    const Person file = person(make);
    make.name = k_unreal;
    make.axes = 1;
    const Person her = person(make);
    Clip clip = moves(file, make, {});
    for (Channel& c : clip.channels) {
        c.times = {0.0f, 3600.0f};
        c.values = {c.values.front(), c.values.back()};
    }
    clip.duration = 3600.0f;
    const Retargeted still = BodyRetarget(file.skeleton, her.skeleton).retarget(clip);
    usize keys = 0;
    for (const Channel& c : still.clip.channels) keys += c.times.size();
    GIANT_CHECK_SAYS(keys < 2 * her.skeleton.size(), std::to_string(keys) + " keys");
    // An even turn needs far fewer than its frames.
    const Clip turn = moves(file, make, {{file.at(BodyRole::forearm, k_left), {0.0f, 1.0f, 0.0f}, -90.0f}});
    const Retargeted even = BodyRetarget(file.skeleton, her.skeleton).retarget(turn);
    for (const Channel& c : even.clip.channels) GIANT_CHECK_SAYS(c.times.size() <= 4, her.skeleton.names[c.joint] + " has " + std::to_string(c.times.size()));
    const float off = bone_off(file, pose_at(file.skeleton, turn, 0.41f), her, pose_at(her.skeleton, even.clip, 0.41f), {BodyRole::forearm, k_left, 0},
                               {BodyRole::hand, k_left, 0}, 0.0f);
    GIANT_CHECK_SAYS(off < 0.1f, std::to_string(off) + " degrees");
}

GIANT_TEST("body retarget: what a rig lacks is said; fingers, collar bones and odd clips are no trouble") {
    Make make;
    make.name = mixamo;
    const Person her = person(make);
    Person file = person(make);
    file.skeleton.names[file.at(BodyRole::forearm, k_right)] = "gizmo";
    GIANT_CHECK(BodyRetarget(file.skeleton, her.skeleton).problem().find("right forearm") != std::string::npos);
    GIANT_CHECK(BodyRetarget(her.skeleton, file.skeleton).problem().find("character") != std::string::npos);
    GIANT_CHECK(!BodyRetarget(Skeleton{}, her.skeleton).problem().empty());
    GIANT_CHECK(BodyRetarget(file.skeleton, her.skeleton).retarget(Clip{}).clip.channels.empty());

    make.fingers = false;
    make.axes = 1;
    const Person mittens = person(make);
    const BodyRetarget retarget(mittens.skeleton, her.skeleton);
    GIANT_CHECK(retarget.problem().empty());
    // A clip of no length and no channels: her standing in the file's pose, every joint keyed once.
    Clip still;
    still.name = "still";
    const Retargeted made = retarget.retarget(still);
    GIANT_CHECK(validate(made.clip, her.skeleton).empty() && !made.clip.channels.empty());
    for (const Channel& c : made.clip.channels) GIANT_CHECK(c.times.size() == 1);
    // Morph weights pass as they are, to the targets they map to.
    Clip face = moves(mittens, make, {});
    Channel smile;
    smile.joint = 1;
    smile.path = Path::morph;
    smile.times = {0.0f, 1.0f};
    smile.values = {{0.0f, 0.0f, 0.0f, 0.0f}, {1.0f, 0.0f, 0.0f, 0.0f}};
    face.channels.push_back(smile);
    smile.joint = 0;
    face.channels.push_back(smile);
    const std::vector<u32> morphs = {k_no_joint, 4};
    const Retargeted faced = retarget.retarget(face, morphs);
    GIANT_CHECK(faced.dropped == 3); // two twists and the target she lacks
    GIANT_CHECK(std::count_if(faced.clip.channels.begin(), faced.clip.channels.end(),
                              [](const Channel& c) { return c.path == Path::morph && c.joint == 4; }) == 1);
}
