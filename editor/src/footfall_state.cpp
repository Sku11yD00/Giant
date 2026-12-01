#include "footfall_state.h"

#include "animation_state.h"
#include "growth_state.h"
#include "physics_state.h"
#include "walker_state.h"

#include "giant/anim/motion.h"

#include <algorithm>
#include <cmath>

namespace giant::editor {

namespace {

// A person's foot (metres) and step.
constexpr float k_foot_half_width = 0.05f;
constexpr float k_foot_stretch = 2.6f;
constexpr float k_person_mass = 70.0f;   // kilograms
constexpr float k_step_speed = 1.0f;     // metres a second a person's foot lands at
constexpr float k_stride_half = 0.7f;    // metres a person walks between feet put down
constexpr float k_lifted = 0.06f;        // metres over its lowest a foot is lifted
constexpr float k_down = 0.025f;         // and down again
constexpr float k_least_depth = 0.02f;   // metres: a shallower print is none
constexpr float k_dust_from = 5.0f;      // times the scene's scale: smaller throws none up

float number(float v, float low, float high, float otherwise) {
    return std::isfinite(v) ? std::clamp(v, low, high) : otherwise;
}

} // namespace

void FootfallState::set_settings(const Settings& settings) {
    const Settings d;
    m_settings.on = settings.on;
    m_settings.least_size = number(settings.least_size, 1.0f, 1000.0f, d.least_size);
    m_settings.depth = number(settings.depth, 0.0f, 1.0f, d.depth);
    m_settings.force = number(settings.force, 0.0f, 100.0f, d.force);
    m_settings.per_frame = std::clamp<u32>(settings.per_frame, 1, 16);
}

FootfallState::Blow FootfallState::blow(const Settings& settings, float size) {
    Blow b;
    const float s = number(size, 0.01f, 1000.0f, 1.0f);
    b.half_width = static_cast<double>(k_foot_half_width * s);
    b.stretch = k_foot_stretch;
    // (A dent reaches 200 m at most: PhysicsState's.)
    b.half_width = std::min(b.half_width, 200.0 / static_cast<double>(b.stretch));
    // Its weight over its sole grows with its size: so does how far it sinks.
    b.depth = std::min(settings.depth * s, 100.0f);
    if (b.depth < k_least_depth) b.depth = 0.0f;
    b.reach = std::min(0.3f * s, 1000.0f);
    // Half its weight, landing at the speed something that size steps (the root of it faster).
    b.impulse = std::min(settings.force * 0.5f * k_person_mass * s * s * s * k_step_speed * std::sqrt(s), 1.0e9f);
    b.dust = s >= k_dust_from ? 0.3f * s : 0.0f;
    return b;
}

bool FootfallState::put_down(Foot& foot, float height) {
    if (!std::isfinite(height)) return false;
    if (!foot.seen) {
        foot.seen = true;
        foot.lowest = height;
        foot.up = false;
        return false;
    }
    foot.lowest = std::min(foot.lowest, height);
    if (!foot.up) {
        if (height > foot.lowest + k_lifted) foot.up = true;
        return false;
    }
    if (height < foot.lowest + k_down) {
        foot.up = false;
        return true;
    }
    return false;
}

void FootfallState::clear() {
    m_tracked.clear();
    m_waiting.clear();
}

void FootfallState::put(world::EntityId id, const DVec3& at, float yaw, float size, bool left) {
    Footfall f;
    f.entity = id;
    f.at = at;
    f.yaw = yaw;
    f.size = size;
    f.left = left;
    f.serial = ++m_serial;
    if (m_waiting.size() >= k_max_waiting) {
        m_waiting.pop_front();
        ++m_dropped;
    }
    m_waiting.push_back(f);
}

void FootfallState::work(world::Scene& scene, PhysicsState& physics, Footfall fall) {
    const Blow b = blow(m_settings, fall.size);
    if (b.depth > 0.0f) {
        world::Dent dent;
        dent.radius = b.half_width;
        dent.depth = b.depth;
        dent.rim = 0.15f;
        dent.stretch = b.stretch;
        dent.yaw = 1.5707963f - fall.yaw; // (a dent's is from +x toward +z)
        fall.tiles = physics.dent(scene, dent, fall.at);
    }
    if (b.impulse > 0.0f && b.reach > 0.0f) {
        const PhysicsState::Impact hit = physics.impact(fall.at, b.reach, b.impulse);
        fall.loosened = hit.loosened;
        fall.felled = hit.felled;
    }
    if (b.dust > 0.0f) physics.puff(fall.at, b.dust);
    ++m_worked;
    if (on_footfall) on_footfall(fall);
    if (m_recent.size() >= k_recent) m_recent.pop_front();
    m_recent.push_back(fall);
}

void FootfallState::update(world::Scene& scene, PhysicsState& physics, const GrowthState& growth,
                           const WalkerState* walkers, const AnimationState* animation) {
    const bool simulating = physics.simulating();
    if (!simulating || scene.identity() != m_scene || physics.runs() != m_run) {
        clear();
        m_scene = scene.identity();
        m_run = physics.runs();
        if (!simulating) return;
    }
    if (!m_settings.on) {
        clear();
        return;
    }
    for (auto& [id, t] : m_tracked) t.seen = false;
    for (const auto& [id, g] : growth.growing()) {
        if (!(g.size >= m_settings.least_size)) continue;
        const auto drawn = growth.poses().find(id);
        if (drawn == growth.poses().end()) continue; // (its entity is not in)
        const world::Transform& at = drawn->second;
        const WalkerState::Walker* walker = walkers != nullptr ? walkers->find(id) : nullptr;
        const AnimationState::Animated* a = animation != nullptr ? animation->find(id) : nullptr;
        Tracked& t = m_tracked[id];
        t.seen = true;
        // The way it faces: its +z turned about y.
        const Vec3 facing = rotate(at.rotation, Vec3{0.0f, 0.0f, 1.0f});
        const float yaw = std::atan2(facing.x, facing.z);
        if (a != nullptr && a->skinned != nullptr && a->posed && !a->held_pose) {
            if (t.file != a->skinned.get()) {
                const anim::MotionJoints joints = anim::find_motion_joints(a->skinned->skeleton);
                t.file = a->skinned.get();
                t.joints = joints.left_foot != anim::k_no_joint && joints.right_foot != anim::k_no_joint;
                t.left_joint = joints.left_foot;
                t.right_joint = joints.right_foot;
                t.left = {};
                t.right = {};
            }
            if (t.joints && t.left_joint < a->model.size() && t.right_joint < a->model.size()) {
                // Each foot's height at the scene's size (the size it has taken out), and where it is in the world.
                const float tall = std::fabs(at.scale.y) / g.size;
                for (const bool left : {true, false}) {
                    const Mat4& m = a->model[left ? t.left_joint : t.right_joint];
                    const Vec3 p{m.at(0, 3), m.at(1, 3), m.at(2, 3)};
                    if (!put_down(left ? t.left : t.right, p.y * tall)) continue;
                    const Vec3 out = rotate(at.rotation, Vec3{p.x * at.scale.x, 0.0f, p.z * at.scale.z});
                    put(id, at.position + DVec3{static_cast<double>(out.x), 0.0, static_cast<double>(out.z)}, yaw, g.size,
                        left);
                }
                continue;
            }
        }
        if (walker == nullptr) continue;
        // No foot joints: one put down every stride's half it walks, left and right in turn, to
        // either side of its middle.
        const DVec3 feet = walker->feet;
        if (!t.placed) {
            t.placed = true;
            t.last = feet;
            t.walked = 0.0;
            continue;
        }
        t.walked += std::hypot(feet.x - t.last.x, feet.z - t.last.z);
        t.last = feet;
        const double half = static_cast<double>(k_stride_half * g.size);
        if (t.walked < half) continue;
        t.walked = std::min(t.walked - half, half); // (a jump of many strides is one footfall)
        const float aside = (t.next_left ? -1.0f : 1.0f) * 0.5f * walker->radius();
        const float walk_yaw = walker->yaw;
        const DVec3 foot = feet + DVec3{static_cast<double>(std::cos(walk_yaw) * aside), 0.0,
                                        static_cast<double>(-std::sin(walk_yaw) * aside)};
        put(id, foot, walk_yaw, g.size, t.next_left);
        t.next_left = !t.next_left;
    }
    std::erase_if(m_tracked, [](const auto& entry) { return !entry.second.seen; });
    for (u32 i = 0; i < m_settings.per_frame && !m_waiting.empty(); ++i) {
        const Footfall next = m_waiting.front();
        m_waiting.pop_front();
        work(scene, physics, next);
    }
}

} // namespace giant::editor
