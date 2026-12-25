#include "footfall_state.h"

#include "animation_state.h"
#include "growth_state.h"
#include "physics_state.h"
#include "walker_state.h"

#include "giant/anim/motion.h"

#include <algorithm>
#include <cmath>
#include <initializer_list>
#include <memory>
#include <optional>

namespace giant::editor {

namespace {

// A person's foot (metres) and step.
constexpr float k_foot_half_width = 0.05f;
constexpr float k_foot_stretch = 2.6f;
constexpr float k_person_mass = 70.0f;   // kilograms
constexpr float k_step_speed = 1.0f;     // metres a second a person's foot lands at
constexpr float k_stride_half = 0.7f;    // metres a person walks between feet put down
constexpr float k_lifted = 0.06f;        // metres over where it stood a foot is lifted, and under its top it is down
constexpr float k_still = 0.12f;         // metres a second of its clips' time: coming down slower, it has stopped
constexpr double k_cadence_jump = 4.0;   // stride's halves in one frame: moved, not walked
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
    m_settings.per_frame = std::clamp<u32>(settings.per_frame, 1, 4);
    m_settings.print_seconds = number(settings.print_seconds, 0.0f, 60.0f, d.print_seconds);
    m_settings.most_tiles = std::min<u32>(settings.most_tiles, 4096);
    m_settings.sound = number(settings.sound, 0.0f, 10.0f, 1.0f);
    m_settings.shake = number(settings.shake, 0.0f, 4.0f, 1.0f);
}

float FootfallState::shake(const Settings& settings, float size, double distance) {
    const float s = number(size, 0.01f, 1000.0f, 1.0f);
    if (!std::isfinite(distance) || !(settings.shake > 0.0f)) return 0.0f;
    if (distance > 2000.0) return 0.0f;
    const double off = std::max(distance, 0.0) / (4.0 * static_cast<double>(s));
    const double metres = static_cast<double>(settings.shake) * 0.003 * std::pow(static_cast<double>(s), 0.75) / (1.0 + 3.0 * off * off);
    return metres < 0.001 ? 0.0f : static_cast<float>(std::min(metres, 0.06));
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
    b.reach = std::min(0.3f * s, k_most_reach);
    // Half its weight, landing at the speed something that size steps (the root of it faster).
    b.impulse = std::min(settings.force * 0.5f * k_person_mass * s * s * s * k_step_speed * std::sqrt(s), 1.0e9f);
    b.dust = s >= k_dust_from ? 0.3f * s : 0.0f;
    return b;
}

bool FootfallState::put_down(Foot& foot, float height, float seconds, float tempo) {
    if (!std::isfinite(height) || !(seconds > 0.0f)) return false;
    if (!(tempo > 0.0f)) tempo = 1.0f;
    if (!foot.seen) {
        foot.seen = true;
        foot.low = foot.peak = foot.last = height;
        foot.held = 0.0f;
        foot.up = false;
        return false;
    }
    const float last = foot.last;
    foot.held = std::min(foot.held + seconds, 10.0f);
    const float since = foot.held;
    const bool same = height == last;
    if (!same) {
        foot.last = height;
        foot.held = 0.0f;
    }
    if (!foot.up) {
        // Standing: where it stands is the lowest it has been since it was put down.
        foot.low = std::min(foot.low, height);
        if (height > foot.low + k_lifted) {
            foot.up = true;
            foot.peak = height;
        }
        return false;
    }
    foot.peak = std::max(foot.peak, height);
    // Down from the top of its lift, and no longer coming down (slower than k_still in its
    // clips' time, or unchanged longer than any pose is kept): wherever that is (a step up onto
    // something, a clip that ends higher than it began).
    const bool stopped = same ? since >= k_held : (last - height) < k_still * since * tempo;
    if (height < foot.peak - k_lifted && stopped) {
        foot.up = false;
        foot.low = height;
        return true;
    }
    return false;
}

void FootfallState::clear() {
    m_feet_now.clear();
    m_tracked.clear();
    m_waiting.clear();
    m_prints.clear();
    m_since_print = 1.0e9;
}

void FootfallState::put(world::EntityId id, const DVec3& at, float yaw, float size, bool left,
                        std::shared_ptr<const PosedSole> sole) {
    Footfall f;
    f.sole = std::move(sole);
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
    // How deep a foot that size sinks into dirt, and how the ground here gives.
    const float s = number(fall.size, 0.01f, 1000.0f, 1.0f);
    const float sink = std::min(m_settings.depth * s, 100.0f);
    fall.ground = world::ground_give_at(scene.terrain, scene.terrain.material, fall.at.x, fall.at.z, weather.wetness, weather.snow_cover);
    // A print only when it is deep enough to show, not too soon after the last, and not once enough
    // of the ground is dented (asked first: they cost nothing).
    bool print = std::min(sink * fall.ground.give, 100.0f) >= k_least_depth &&
                 m_since_print >= static_cast<double>(m_settings.print_seconds) &&
                 physics.ground().tiles() < static_cast<usize>(m_settings.most_tiles);
    // Its shape: pressed by its sole as it was posed; else a person's foot's oval times its size.
    std::optional<world::Dent> dent;
    if (print && fall.sole != nullptr) dent = press_sole(*fall.sole, sink, fall.ground, scene.terrain.spacing());
    fall.shaped = dent.has_value();
    if (print && !dent) {
        world::Dent oval;
        oval.radius = b.half_width;
        oval.depth = std::min(sink * fall.ground.give, 100.0f);
        oval.rim = fall.ground.rim;
        oval.stretch = b.stretch;
        oval.yaw = 1.5707963f - fall.yaw; // (a dent's is from +x toward +z)
        dent = oval;
    }
    // And one that shows (two of the terrain's spacings wide at least), not where one already is.
    print = print && dent->radius >= scene.terrain.spacing();
    for (usize i = 0; print && i < m_prints.size(); ++i) {
        const Print& p = m_prints[i];
        print = std::hypot(p.at.x - fall.at.x, p.at.z - fall.at.z) >= std::max(p.half_width, dent->radius);
    }
    if (print) {
        fall.tiles = physics.dent(scene, *dent, fall.at);
        fall.printed = true;
        ++m_printed;
        m_since_print = 0.0;
        if (m_prints.size() >= k_prints) m_prints.pop_front();
        Print made;
        made.at = fall.at;
        made.half_width = dent->radius;
        m_prints.push_back(made);
    }
    if (b.impulse > 0.0f && b.reach > 0.0f) {
        // (Its own blow: whoever stepped is not dropped by it.)
        const PhysicsState::Impact hit = physics.impact(fall.at, b.reach, b.impulse, fall.entity, k_blow_points);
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
                           const WalkerState* walkers, const AnimationState* animation, double seconds) {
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
    if (!(seconds > 0.0)) return; // (the game's time stands still: nothing lands, the feet stand as they were)
    m_feet_now.clear();
    m_since_print += seconds;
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
        // One with foot joints puts its feet down as they are posed, and only so (never by how
        // far it has walked as well, whatever holds its pose meanwhile).
        bool by_joints = t.joints; // (as last known, while it is not animated: loading, too many)
        if (a != nullptr && a->skinned == nullptr) {
            t.file = nullptr;
            t.joints = by_joints = false;
        }
        if (a != nullptr && a->skinned != nullptr) {
            if (t.file != a->skinned) {
                const anim::MotionJoints joints = anim::find_motion_joints(a->skinned->skeleton);
                t.file = a->skinned;
                t.joints = joints.left_foot != anim::k_no_joint && joints.right_foot != anim::k_no_joint;
                t.left_joint = joints.left_foot;
                t.right_joint = joints.right_foot;
                t.left_sole = t.right_sole = nullptr;
                for (const anim::FootSole& sole : a->skinned->soles) {
                    if (sole.joint == joints.left_foot) t.left_sole = &sole;
                    if (sole.joint == joints.right_foot) t.right_sole = &sole;
                }
                t.left = {};
                t.right = {};
            }
            by_joints = t.joints;
            if (by_joints && a->posed && !a->held_pose && t.left_joint < a->model.size() &&
                t.right_joint < a->model.size()) {
                // Each foot's height at the scene's size (the size it has taken out), and where it is in the world.
                const float tall = std::fabs(at.scale.y) / g.size;
                const float tempo = animation->tempo_of ? animation->tempo_of(id) : 1.0f;
                for (const bool left : {true, false}) {
                    const Mat4& m = a->model[left ? t.left_joint : t.right_joint];
                    const Vec3 p{m.at(0, 3), m.at(1, 3), m.at(2, 3)};
                    {
                        const Vec3 where = rotate(at.rotation, Vec3{p.x * at.scale.x, p.y * at.scale.y, p.z * at.scale.z});
                        const Blow b = blow(m_settings, g.size);
                        m_feet_now.push_back({id, at.position + DVec3{where.x, where.y, where.z}, b.half_width, b.stretch, yaw});
                    }
                    if (!put_down(left ? t.left : t.right, p.y * tall, static_cast<float>(seconds), tempo)) continue;
                    // Its sole as posed now: the print's shape, and where it lies (under the sole, the
                    // way its toes point); else at the joint, the way it faces.
                    const anim::FootSole* sole = left ? t.left_sole : t.right_sole;
                    std::optional<PosedSole> posed;
                    if (sole != nullptr) posed = pose_sole(*sole, a->model, at);
                    if (posed) {
                        const DVec3 middle = sole_middle(*posed);
                        // (Pointing nearly straight down, on its toes: the way it faces.)
                        const float level = std::hypot(posed->forward.x, posed->forward.z);
                        const float toes = level > 0.1f * length(posed->forward) ? std::atan2(posed->forward.x, posed->forward.z) : yaw;
                        put(id, {middle.x, at.position.y, middle.z}, toes, g.size, left,
                            std::make_shared<const PosedSole>(std::move(*posed)));
                        continue;
                    }
                    const Vec3 out = rotate(at.rotation, Vec3{p.x * at.scale.x, 0.0f, p.z * at.scale.z});
                    put(id, at.position + DVec3{static_cast<double>(out.x), 0.0, static_cast<double>(out.z)}, yaw, g.size,
                        left);
                }
            } else {
                t.left = {};
                t.right = {};
            }
        }
        if (by_joints || walker == nullptr) {
            t.placed = false;
            continue;
        }
        // No foot joints: one put down every stride's half it walks, left and right in turn, to
        // either side of its middle.
        const DVec3 feet = walker->feet;
        if (!t.placed) {
            t.placed = true;
            t.last = feet;
            t.walked = 0.0;
            continue;
        }
        const double moved = std::hypot(feet.x - t.last.x, feet.z - t.last.z);
        t.last = feet;
        const double half = static_cast<double>(k_stride_half * g.size);
        if (moved > k_cadence_jump * half) { // (put somewhere else: no step)
            t.walked = 0.0;
            continue;
        }
        t.walked += moved;
        if (t.walked < half) continue;
        t.walked = std::fmod(t.walked, half);
        // (Yaw is from +z toward +x: its left is toward +x when it faces +z.)
        const float aside = (t.next_left ? 1.0f : -1.0f) * 0.5f * walker->radius();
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
