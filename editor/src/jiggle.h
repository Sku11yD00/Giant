// Jiggle: the soft parts of an animated character (breasts, buttocks, belly, thighs) lag behind
// the body and spring back, bouncing as it starts, stops, turns, jumps and lands. Two kinds:
// - soft joints, by name (geometry::soft_joint_name: CC's CC_Base_L_Breast and CC_Base_R_Breast,
//   and any joint named for a soft part): the offset moves that joint and every joint under it,
//   so its skin follows (AnimationState's pose, between the clip's joints and the skin matrices);
// - soft parts without joints (geometry::add_soft_parts: buttocks, belly and thighs, made as
//   morphs at import): a point at the part's middle, carried by its anchor joint, springs, and its
//   offset taken back into bind space sets the part's three morph weights.
// Each is a point on a damped spring towards where the pose puts it, driven by how the body's
// motion through the world (its place and turn, and the clip's own motion) speeds up and slows
// down: moving at a steady speed it sits where the pose puts it; a start, a stop, a turn or a
// landing swings it, and the spring brings it back.
//
// Size: a giant's soft parts swing slower, as a pendulum's do, by the square root of her height
// (a hundred times a person's: a tenth as often), and as far for her size: the most a part strays
// is a share of the body's height (k_jiggle_reach for a soft joint: its own bone may be a couple
// of centimetres, as a CC breast's is), times her scale. Growing itself shakes nothing (the body's
// motion is taken at the size it is now). Moving faster than k_jiggle_teleport_speed heights a
// second (a teleport, a reset) starts it at rest again. A character posed less often than every
// k_jiggle_most_interval seconds (small on screen) does not jiggle.
#pragma once

#include "pose_math.h"

#include "giant/anim/skeleton.h"
#include "giant/core/math.h"
#include "giant/core/types.h"
#include "giant/geometry/soft_parts.h"
#include "giant/world/scene.h"

#include <algorithm>
#include <cmath>
#include <span>
#include <vector>

namespace giant::editor {

struct JiggleSettings {
    bool on = true;
    float hz = 2.2f;      // how often a person-sized one swings, a second (0.5 to 8)
    float damping = 0.2f; // of what stops it at once (0.05 to 1: 1 no bounce)
    float amount = 1.0f;  // how far it strays, times its reach (k_jiggle_reach of the body's height, a soft joint's) (0 to 3)
};

// A throb that sets the soft parts swinging (a growth pulse): `out` from the body's upright middle
// line, `up`, in reaches (1: about its reach).
struct JiggleKick {
    float out = 0.0f;
    float up = 0.0f;
};

inline constexpr float k_jiggle_reach = 0.018f;          // of the body's height (its joints at rest, top to bottom): 3 cm of 1.7 m
inline constexpr float k_jiggle_person = 1.7f;           // metres: the height `hz` is for
inline constexpr float k_jiggle_teleport_speed = 60.0f;  // body heights a second: faster is a jump, not motion
// Body heights a second squared: the most the body under a soft part is taken to speed up or slow
// down (about 2 g for a person: a run's bounce, a landing). A pose that jumps (one clip cut to
// another without a blend) would otherwise kick every part out to its reach at once.
inline constexpr float k_jiggle_most_accel = 12.0f;
// Body heights a second: a soft part's point moving through the body faster than this in a step is
// a pose that cut (a torso's soft parts move through it at about 0.15 in a walk, 0.6 in a run's
// bounce): that step its pose's own move is left out, only the body's counted. A cut of 2.5% of
// the body's height is caught posed 30 times a second (60: 1.25%); one too small or too slow to
// be told from motion is held to a share of its reach by k_jiggle_most_accel.
inline constexpr float k_jiggle_cut_speed = 0.75f;
inline constexpr double k_jiggle_step = 1.0 / 240.0;     // the longest sub-step
inline constexpr double k_jiggle_most_interval = 1.0 / 15.0; // posed less often (small on screen): no jiggle

inline bool jiggle_joint_name(std::string_view name) { return geometry::soft_joint_name(name) != geometry::SoftKind::none; }

struct JiggleJoint {
    u32 joint = 0;
    float reach = 0.0f;      // model units: k_jiggle_reach of the body's height
    std::vector<u32> moved;  // it and every joint under it
};

// The skeleton's soft joints (none under another: a soft joint's own children move with it).
inline std::vector<JiggleJoint> jiggle_joints(const anim::Skeleton& s, std::span<const Mat4> rest_model) {
    std::vector<JiggleJoint> out;
    const usize n = s.size();
    if (rest_model.size() != n) return out;
    std::vector<i32> soft_above(n, -1); // the soft joint each is under (or is), -1 none
    float low = 0.0f, high = 0.0f;
    bool any = false;
    for (usize j = 0; j < n; ++j) {
        const float y = rest_model[j].m[13];
        if (!std::isfinite(y)) continue;
        low = any ? std::min(low, y) : y;
        high = any ? std::max(high, y) : y;
        any = true;
    }
    const float reach = (high - low) * k_jiggle_reach;
    if (!(reach > 0.0f) || !std::isfinite(reach)) return out;
    for (usize j = 0; j < n; ++j) {
        const i32 p = s.parents[j];
        if (p >= 0 && soft_above[static_cast<usize>(p)] >= 0) {
            soft_above[j] = soft_above[static_cast<usize>(p)];
            out[static_cast<usize>(soft_above[j])].moved.push_back(static_cast<u32>(j));
            continue;
        }
        if (!jiggle_joint_name(s.names[j])) continue;
        soft_above[j] = static_cast<i32>(out.size());
        out.push_back({static_cast<u32>(j), reach, {static_cast<u32>(j)}});
    }
    return out;
}

struct JiggleState {
    bool known = false;
    Vec3 offset{};   // world metres: where it is from where the pose puts it
    Vec3 velocity{}; // how fast that offset changes, metres a second
    Vec3 carried{};  // how fast the pose's point moved through the world over the last step
    DVec3 was_at{};  // the body's place, turn and the point in model space, last step
    Quat was_turn{};
    Vec3 was_model{};
    float was_size = 0.0f; // the body's size then (carried is at it)
    float was_omega = 0.0f; // its spring's pace then (a change keeps the swing as far: velocity rescaled)
};

// One soft point's spring: `here` where the pose puts it (model space) this step, `seconds` after
// the last, for a body drawn at `at`; `reach` the most it strays at amount 1 and `height` the
// body's height, model units. Returns its offset from there in model space (the body's turn and
// size undone), or false while it is at rest there (or was just started or jumped: a teleport).
// No time passed (a pose asked for again within a frame): it stays as it is.
// `throb` (a growth pulse's kick: model axes, in reaches) sets it swinging at once: a kick of 1
// throws it about its reach (velocity reach x its spring's own pace), at any size.
// `tempo` (0: by her size alone): how fast her motion plays against the game's time (a grown one's
// clips play 1 / sqrt(size) as fast: WalkerState::tempo). Her springs swing slower for her size
// only as far as her motion does: a giant played at a person's pace (scaled, not grown) swings at
// it too, or every step would throw her soft parts to their reach and hold them there (the
// owner's PC at 100x, 2026-12-23).
inline bool jiggle_point(const JiggleSettings& settings, float reach, float height, float pace, JiggleState& st,
                         const world::Transform& at, const Vec3& here, double seconds, Vec3& offset, const Vec3& throb = {},
                         float tempo = 0.0f) {
    const float size = std::max({std::fabs(at.scale.x), std::fabs(at.scale.y), std::fabs(at.scale.z)});
    const float tall = height * size; // metres
    if (!settings.on || !(size > 0.0f) || !std::isfinite(size) || !(tall > 0.0f) || !std::isfinite(tall)) {
        st = {}; // (none out: as the pose has it)
        return false;
    }
    const float hz = std::clamp(std::isfinite(settings.hz) ? settings.hz : 2.2f, 0.5f, 8.0f) * (std::isfinite(pace) ? pace : 1.0f);
    const float zeta = std::clamp(std::isfinite(settings.damping) ? settings.damping : 0.2f, 0.05f, 1.0f);
    const float amount = std::clamp(std::isfinite(settings.amount) ? settings.amount : 1.0f, 0.0f, 3.0f);
    const float slow = 1.0f / std::sqrt(tall / k_jiggle_person);
    const float played = std::isfinite(tempo) && tempo > 0.0f ? std::min(tempo, 1.0f) : 0.0f;
    const float omega = 6.2831853f * hz * std::max(slow, played);
    const auto scaled = [&at](const Vec3& v) { return Vec3{v.x * at.scale.x, v.y * at.scale.y, v.z * at.scale.z}; };
    const float most = reach * size * amount;
    const auto out = [&]() {
        if (st.offset == Vec3{}) return false;
        const Vec3 back = rotate(conjugate(at.rotation), st.offset);
        offset = {back.x / at.scale.x, back.y / at.scale.y, back.z / at.scale.z};
        return std::isfinite(offset.x) && std::isfinite(offset.y) && std::isfinite(offset.z);
    };
    const bool kicked = throb != Vec3{} && std::isfinite(throb.x) && std::isfinite(throb.y) && std::isfinite(throb.z) && most > 0.0f;
    if (!st.known || !(most > 0.0f)) {
        st = {true, {}, {}, {}, at.position, at.rotation, here, size};
        if (!kicked) return false;
        seconds = 0.0; // (started here: kicked, it swings from the next step)
    }
    // A size step (growing, shrinking): its swing as it was for her size (model space unchanged, no
    // pop), and never past the reach at that size, the setting's amount changed too. (Kept in
    // metres, she shrinking left it past her reach until the next timed step; stress, 2026-12-23.)
    if (st.was_size > 0.0f && st.was_size != size) {
        const float r = size / st.was_size;
        st.offset = st.offset * r;
        st.velocity = st.velocity * r;
        st.carried = st.carried * r;
        st.was_size = size;
    }
    // Its spring's pace changed (her clip slowed, paused or sped up; her size): the swing kept as far,
    // not flung out to its reach (a swing's reach is its velocity over its pace).
    if (st.was_omega > 0.0f && st.was_omega != omega) st.velocity = st.velocity * (omega / st.was_omega);
    st.was_omega = omega;
    if (const float far = length(st.offset); far > most) st.offset = st.offset * (most / far);
    // A kick lands now, at the end of the time since it was last posed: swinging from here on. (Taken
    // at the start, a character posed again after standing still a while swung its whole first
    // quarter second in one frame: a stiff thigh popped out 40% of its reach, the owner's PC,
    // 2026-12-23.)
    const Vec3 kick_velocity = kicked ? rotate(at.rotation, throb) * (most * omega) : Vec3{};
    if (!(seconds > 0.0)) {
        st.velocity += kick_velocity;
        return out();
    }
    // How fast the pose's point moved through the world since the last step, at today's size.
    const Vec3 now = rotate(at.rotation, scaled(here));
    const Vec3 then = rotate(st.was_turn, scaled(st.was_model));
    const DVec3 d = at.position - st.was_at;
    // A pose that cut (a clip begun without a blend, a snap): the point moved through the body faster
    // than a torso's soft part ever is (k_jiggle_cut_speed): the body's own move alone this step.
    const Vec3 kept = rotate(at.rotation, scaled(st.was_model));
    const bool cut = length(now - kept) > k_jiggle_cut_speed * tall * static_cast<float>(seconds);
    const Vec3 moved = Vec3{static_cast<float>(d.x), static_cast<float>(d.y), static_cast<float>(d.z)} + (cut ? kept : now) - then;
    st.was_at = at.position;
    st.was_turn = at.rotation;
    st.was_model = here;
    const Vec3 carried = moved / static_cast<float>(seconds);
    if (!(length(carried) <= k_jiggle_teleport_speed * tall)) {
        st.offset = {};
        st.velocity = kick_velocity; // (a kick the same frame still lands)
        st.carried = {};
        return false;
    }
    // The soft part keeps going as it was while the body under it speeds up or slows down (it is
    // left behind, or runs on), then springs back: the change of the body's speed, spread over the
    // sub-steps, against the offset's. Sub-steps short enough for the spring to stay stable.
    // At most k_jiggle_most_accel: the rest of a change is taken over the next steps (a real stop
    // is all felt, spread out), and a jump of the pose and its end the step after cancel out.
    st.was_size = size; // (a size step: taken above)
    const double wanted = std::min(seconds, 0.25);
    Vec3 change = carried - st.carried;
    if (const float most_change = k_jiggle_most_accel * tall * static_cast<float>(wanted), big = length(change); big > most_change) {
        change = change * (most_change / big);
    }
    st.carried += change;
    const int steps = std::clamp(static_cast<int>(std::ceil(std::max(wanted / k_jiggle_step, wanted * omega / 0.5))), 1, 256);
    const float dt = static_cast<float>(wanted / steps);
    const Vec3 kick = change * (1.0f / static_cast<float>(steps));
    for (int k = 0; k < steps; ++k) {
        st.velocity -= kick;
        const Vec3 accel = st.offset * (-omega * omega) - st.velocity * (2.0f * zeta * omega);
        st.velocity += accel * dt;
        st.offset += st.velocity * dt;
        if (const float far = length(st.offset); far > most) {
            const Vec3 o = st.offset / far;
            st.offset = o * most;
            const float going = dot(st.velocity, o);
            if (going > 0.0f) st.velocity -= o * going; // held at the most, not bounced off it
        }
    }
    if (length(st.offset) < most * 1e-4f && length(st.velocity) < most * omega * 1e-4f) {
        st.offset = {};
        st.velocity = {}; // at rest: the pose itself (an unchanged pose is not sent again)
        st.velocity += kick_velocity;
        return false;
    }
    st.velocity += kick_velocity;
    return out();
}

// A throb's kick for a soft point at `here` (model space, the body standing on its origin):
// `kick.up` up, `kick.out` out from the body's upright middle line (breasts and belly forward, the
// buttocks back, the thighs to the sides), in reaches.
inline Vec3 jiggle_kick_at(const Vec3& here, JiggleKick kick) {
    if (kick.out == 0.0f && kick.up == 0.0f) return {};
    Vec3 out{here.x, 0.0f, here.z};
    const float far = length(out);
    out = far > 1e-6f && std::isfinite(far) ? out / far : Vec3{};
    return out * kick.out + Vec3{0.0f, kick.up, 0.0f};
}

// Whether any of these springs is out (still to come to rest: the character is posed again).
inline bool jiggle_out(std::span<const JiggleState> state) {
    for (const JiggleState& st : state) {
        if (st.offset != Vec3{} || st.velocity != Vec3{}) return true;
    }
    return false;
}

// Moves the soft joints of `model` (model-space joint matrices) by `seconds` of springing,
// for a body drawn at `at`. `state` is kept from call to call (sized here).
// `kick` (jiggle_kick_at): a growth pulse's throb, in reaches.
inline void jiggle_step(const JiggleSettings& settings, std::span<const JiggleJoint> joints, std::vector<JiggleState>& state,
                        const world::Transform& at, std::span<Mat4> model, double seconds, JiggleKick kick = {},
                        float tempo = 0.0f, std::span<const Mat4> carried = {}) {
    state.resize(joints.size());
    for (usize i = 0; i < joints.size(); ++i) {
        const JiggleJoint& jj = joints[i];
        if (jj.joint >= model.size()) continue;
        // (Where the pose before a growth pulse's swell puts it, when given: the swell is no motion.)
        const Mat4& from = carried.size() == model.size() ? carried[jj.joint] : model[jj.joint];
        const Vec3 here{from.m[12], from.m[13], from.m[14]};
        Vec3 off{};
        if (!jiggle_point(settings, jj.reach, jj.reach / k_jiggle_reach, 1.0f, state[i], at, here, seconds, off,
                          jiggle_kick_at(here, kick), tempo)) {
            continue;
        }
        for (const u32 m : jj.moved) {
            if (m >= model.size()) continue;
            model[m].m[12] += off.x;
            model[m].m[13] += off.y;
            model[m].m[14] += off.z;
        }
    }
}

// Springs the soft parts without joints (geometry::add_soft_parts: buttocks, belly, thighs): each
// part's middle rides its anchor joint in `model`; its offset, taken into bind space by the
// anchor's skin matrix, sets its three morphs' weights in `morphs` (but not those `held`, non-zero:
// set_morphs' own). `state` is kept from call to call (sized here).
inline void jiggle_soft_parts(const JiggleSettings& settings, const anim::Skeleton& skeleton,
                              std::span<const geometry::SoftPart> parts, std::vector<JiggleState>& state,
                              const world::Transform& at, std::span<const Mat4> model, std::span<float> morphs,
                              std::span<const u8> held, double seconds, JiggleKick kick = {}, float tempo = 0.0f,
                              std::span<const Mat4> carried = {}) {
    state.resize(parts.size());
    for (usize i = 0; i < parts.size(); ++i) {
        const geometry::SoftPart& part = parts[i];
        if (part.anchor >= model.size() || part.anchor >= skeleton.inverse_bind.size()) continue;
        bool room = true;
        for (const u32 m : part.morph) room = room && m < morphs.size();
        if (!room || !(part.unit > 0.0f) || !(part.reach > 0.0f)) continue;
        // Its middle as the anchor carries it, and the anchor's skin matrix (bind to model), from the
        // pose before a growth pulse's swell (`carried`, when given): the swell scaling a thigh's twist
        // joints, taken as motion, shoved the thigh's spring to its reach in a frame on top of the
        // pulse's own kick (the owner's PC, 2026-12-23).
        const Mat4 skin = (carried.size() == model.size() ? carried : model)[part.anchor] * skeleton.inverse_bind[part.anchor];
        const Vec3 here = pose::apply(skin, part.middle);
        // (Taken back through the skin as drawn, swell and all: the part moves its offset, within its reach.)
        const Mat4 drawn = model[part.anchor] * skeleton.inverse_bind[part.anchor];
        Vec3 off{};
        // (Its unit is its reach at amount 1, model units, of the body's height at bind.)
        const bool moving = jiggle_point(settings, part.unit, part.unit / part.reach, part.pace, state[i], at, here, seconds, off,
                                         jiggle_kick_at(here, kick), tempo);
        Vec3 bind{};
        if (moving) {
            const Mat4 back = anim::affine_inverse(drawn);
            bind = pose::apply(back, off) - pose::apply(back, Vec3{});
        }
        const float w[3] = {bind.x / part.unit, bind.y / part.unit, bind.z / part.unit};
        for (usize k = 0; k < 3; ++k) {
            const u32 m = part.morph[k];
            if (m < held.size() && held[m] != 0) continue;
            morphs[m] = std::isfinite(w[k]) ? std::clamp(w[k], -3.0f, 3.0f) : 0.0f; // (amount at most 3)
        }
    }
}

} // namespace giant::editor
