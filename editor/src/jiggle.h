// Jiggle: the soft parts of an animated character (breasts, and buttocks, belly or any joint a
// rig adds for it) lag behind the body and spring back, bouncing as it walks, turns, jumps and
// lands. A joint is soft by its name (jiggle_joint_name: CC's CC_Base_L_Breast and CC_Base_R_Breast,
// and any joint named for it); each is a point on a damped spring towards where the clip puts it,
// which the body's motion through the world (its place and turn, and the clip's own motion) pulls
// away and the spring brings back. The offset moves that joint and every joint under it, so its
// skin follows (AnimationState's pose, between the clip's joints and the skin matrices).
//
// Size: a giant's soft parts swing slower, as a pendulum's do, by the square root of her size
// (a hundred times a person's: a tenth as often), and as far for her size: the most a joint
// strays is a share of the body's height (k_jiggle_reach: a soft part's own bone may be a couple of
// centimetres, as a CC breast's is), times her scale. Growing itself shakes
// nothing (the body's motion is taken at the size it is now). A jump of more than
// k_jiggle_teleport times that in a frame (a teleport, a reset) starts it at rest again.
#pragma once

#include "giant/anim/skeleton.h"
#include "giant/core/math.h"
#include "giant/core/types.h"
#include "giant/world/scene.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace giant::editor {

struct JiggleSettings {
    bool on = true;
    float hz = 2.2f;      // how often a person-sized one swings, a second (0.5 to 8)
    float damping = 0.2f; // of what stops it at once (0.05 to 1: 1 no bounce)
    float amount = 1.0f;  // how far it strays, times k_jiggle_reach of its bone (0 to 3)
};

inline constexpr float k_jiggle_reach = 0.018f;   // of the body's height (its joints at rest, top to bottom): 3 cm of 1.7 m
inline constexpr float k_jiggle_teleport = 20.0f; // times the most it strays, in a frame
inline constexpr double k_jiggle_step = 1.0 / 240.0;

// Whether a joint's name is a soft part's.
inline bool jiggle_joint_name(std::string_view name) {
    std::string low(name);
    std::transform(low.begin(), low.end(), low.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    for (const char* part : {"breast", "boob", "bust", "glute", "buttock", "butt_", "_butt", "belly", "jiggle"}) {
        if (low.find(part) != std::string::npos) return true;
    }
    return false;
}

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
    for (usize j = 0; j < n; ++j) {
        const float y = rest_model[j].m[13];
        if (!std::isfinite(y)) continue;
        low = j == 0 ? y : std::min(low, y);
        high = j == 0 ? y : std::max(high, y);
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
    Vec3 offset{};  // world metres: where it is from where the clip puts it
    Vec3 velocity{};
    DVec3 was_at{}; // the body's place, turn and the joint in model space, last step
    Quat was_turn{};
    Vec3 was_model{};
};

// Moves the soft joints of `model` (model-space joint matrices) by `seconds` of springing,
// for a body drawn at `at`. `state` is kept from call to call (sized here).
inline void jiggle_step(const JiggleSettings& settings, std::span<const JiggleJoint> joints, std::vector<JiggleState>& state,
                        const world::Transform& at, std::span<Mat4> model, double seconds) {
    state.resize(joints.size());
    const float size = std::max({std::fabs(at.scale.x), std::fabs(at.scale.y), std::fabs(at.scale.z)});
    if (!settings.on || !(size > 0.0f) || !std::isfinite(size)) {
        for (JiggleState& st : state) st = {}; // (none out: as the clip has it)
        return;
    }
    const float hz = std::clamp(std::isfinite(settings.hz) ? settings.hz : 2.2f, 0.5f, 8.0f);
    const float zeta = std::clamp(std::isfinite(settings.damping) ? settings.damping : 0.2f, 0.05f, 1.0f);
    const float amount = std::clamp(std::isfinite(settings.amount) ? settings.amount : 1.0f, 0.0f, 3.0f);
    const float omega = 6.2831853f * hz / std::sqrt(size);
    const auto scaled = [&at](const Vec3& v) { return Vec3{v.x * at.scale.x, v.y * at.scale.y, v.z * at.scale.z}; };
    for (usize i = 0; i < joints.size(); ++i) {
        const JiggleJoint& jj = joints[i];
        JiggleState& st = state[i];
        if (jj.joint >= model.size()) continue;
        const Vec3 here{model[jj.joint].m[12], model[jj.joint].m[13], model[jj.joint].m[14]};
        const float most = jj.reach * size * amount;
        if (!st.known || !(seconds > 0.0) || !(most > 0.0f)) {
            st = {true, {}, {}, at.position, at.rotation, here};
            continue;
        }
        // How far the clip's point moved through the world since the last step, at today's size.
        const Vec3 now = rotate(at.rotation, scaled(here));
        const Vec3 then = rotate(st.was_turn, scaled(st.was_model));
        const DVec3 d = at.position - st.was_at;
        const Vec3 moved = Vec3{static_cast<float>(d.x), static_cast<float>(d.y), static_cast<float>(d.z)} + now - then;
        st.was_at = at.position;
        st.was_turn = at.rotation;
        st.was_model = here;
        if (!(length(moved) <= most * k_jiggle_teleport)) {
            st.offset = {};
            st.velocity = {};
            continue;
        }
        // The soft part stays where it was as the body moves under it, then springs back.
        const double wanted = std::min(seconds, 0.25);
        const int steps = std::clamp(static_cast<int>(std::ceil(wanted / k_jiggle_step)), 1, 64);
        const float dt = static_cast<float>(wanted / steps);
        const Vec3 pull = moved * (1.0f / static_cast<float>(steps));
        for (int k = 0; k < steps; ++k) {
            st.offset -= pull;
            const Vec3 accel = st.offset * (-omega * omega) - st.velocity * (2.0f * zeta * omega);
            st.velocity += accel * dt;
            st.offset += st.velocity * dt;
            if (const float far = length(st.offset); far > most) {
                const Vec3 out = st.offset / far;
                st.offset = out * most;
                const float going = dot(st.velocity, out);
                if (going > 0.0f) st.velocity -= out * going; // held at the most, not bounced off it
            }
        }
        if (length(st.offset) < most * 1e-4f && length(st.velocity) < most * omega * 1e-4f) {
            st.offset = {};
            st.velocity = {}; // at rest: the clip's pose itself (an unchanged pose is not sent again)
            continue;
        }
        // Into model space: the body's turn and size undone.
        const Vec3 back = rotate(conjugate(at.rotation), st.offset);
        const Vec3 off{back.x / at.scale.x, back.y / at.scale.y, back.z / at.scale.z};
        if (!std::isfinite(off.x) || !std::isfinite(off.y) || !std::isfinite(off.z)) continue;
        for (const u32 m : jj.moved) {
            if (m >= model.size()) continue;
            model[m].m[12] += off.x;
            model[m].m[13] += off.y;
            model[m].m[14] += off.z;
        }
    }
}

} // namespace giant::editor
