#include "kick_state.h"

#include "animation_state.h"
#include "mesh_library.h"
#include "physics_state.h"
#include "pose_math.h"
#include "walker_state.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <utility>

namespace giant::editor {

namespace {

constexpr float k_wound = 0.75f;       // how folded its knee is, drawn back
constexpr float k_lean = 0.32f;        // radians its trunk leans back as its foot arrives
constexpr float k_through = 0.35f;     // radians it goes on past what it aims at
constexpr float k_turn_first = 0.6f;   // radians off straight before it from which it turns to it
constexpr float k_turned = 0.04f;      // radians: near enough
constexpr float k_turn_speed = 4.0f;   // radians a second, of a person
constexpr double k_look_seconds = 0.5;  // between looks where a target that walks has got to
constexpr float k_wide_from = 3.0f;    // metres tall: from here on its foot's width counts
constexpr float k_foot_half = 0.028f;  // half its foot's width, of its height
constexpr float k_stirs = 0.6f;        // metres about its foot, of a person: people there are knocked over
constexpr u32 k_most_steps_in = 2;     // straight on to it, from where the map's way ends
constexpr float k_walk_speed = 1.6f;   // m/s, of a person
constexpr float k_step = 0.07f;        // radians of swing between looks for what it meets

float smooth(float t) {
    t = std::clamp(t, 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}

float mix(float a, float b, float t) { return a + (b - a) * t; }

bool sound(const DVec3& p) {
    return std::isfinite(p.x) && std::isfinite(p.y) && std::isfinite(p.z) && std::fabs(p.x) <= 1e8 && std::fabs(p.y) <= 1e8 &&
           std::fabs(p.z) <= 1e8;
}

Vec3 narrow(const DVec3& v) { return {static_cast<float>(v.x), static_cast<float>(v.y), static_cast<float>(v.z)}; }

Vec3 to_model(const world::Transform& root, const DVec3& p) {
    const Vec3 v = rotate(conjugate(root.rotation), narrow(p - root.position));
    return {v.x / root.scale.x, v.y / root.scale.y, v.z / root.scale.z};
}

float turn_of(float radians) { return std::remainder(radians, 6.28318531f); }

// The way it faces over the ground, radians about +y.
float yaw_of(const world::Transform& root) {
    const Vec3 f = rotate(root.rotation, Vec3{0.0f, 0.0f, root.scale.z < 0.0f ? -1.0f : 1.0f});
    return std::atan2(f.x, f.z);
}

std::string metres(double v) {
    char text[32];
    std::snprintf(text, sizeof(text), "%.1f", v);
    return text;
}

// Where it stands to kick `at`, sent there from `feet` (it stops a little before where it is sent).
DVec3 stand_at(const PhysicsState& physics, const DVec3& feet, const DVec3& at, const KickState::Reach& reach, float size) {
    const double dx = at.x - feet.x, dz = at.z - feet.z;
    const double off = std::hypot(dx, dz);
    if (!(off > 1e-6)) return feet;
    const double left = std::max(off - static_cast<double>(reach.stand) + static_cast<double>(nav::FollowSettings{}.arrive * size), 0.0);
    DVec3 spot = feet + DVec3{dx / off * left, 0.0, dz / off * left};
    // (On the ground there, up a hill or down it: a way is looked for to the floor nearest the place.)
    sim::PhysicsWorld::RayFilter fixed;
    fixed.fixed_only = true;
    const double from = std::max(at.y, feet.y) + 0.5 * static_cast<double>(reach.far);
    const double down = from - std::min(at.y, feet.y) + 4.0 * static_cast<double>(reach.far) + 2.0;
    if (const auto ground = physics.world().raycast({spot.x, from, spot.z}, {0.0f, -1.0f, 0.0f}, down, fixed)) spot.y = ground->point.y;
    return spot;
}

// Where the way from `from` to `to` first meets the entity (0: anything), or `past` it: no ground, not her own
// nor anybody's body.
std::optional<DVec3> first_met(const KickState::Around& around, world::EntityId id, world::EntityId on, const DVec3& from, const DVec3& to) {
    const DVec3 d = to - from;
    const double far = std::sqrt(dot(d, d));
    if (!(far > 1e-6) || !std::isfinite(far)) return std::nullopt;
    const PhysicsState& physics = around.base.physics;
    sim::PhysicsWorld::RayFilter filter;
    filter.accept = [&physics, id, on](sim::BodyId body, u64) {
        const world::EntityId whose = physics.stand_in(body);
        if (whose == id || physics.world().is_character_body(body)) return false;
        const world::EntityId is = whose != 0 ? whose : physics.entity_of(body);
        // (A building of many parts is one body, no one of them: what stands before the part aimed at is the building.)
        return on != 0 ? is == on || (is == 0 && body == physics.bodies().body_of(on)) : is != 0 || physics.world().mass(body) > 0.0f || physics.forest().tree_of(body).has_value();
    };
    const auto hit = physics.world().raycast(from, narrow(d * (1.0 / far)), far, filter);
    if (!hit) return std::nullopt;
    return hit->point;
}

} // namespace

const char* KickState::to_string(Stage stage) {
    switch (stage) {
    case Stage::approaching: return "approaching";
    case Stage::turning: return "turning";
    case Stage::winding: return "winding";
    case Stage::striking: return "striking";
    case Stage::recovering: return "recovering";
    }
    return "winding";
}

const KickState::Kick* KickState::find(world::EntityId id) const {
    const auto it = m_kicks.find(id);
    return it != m_kicks.end() ? &it->second : nullptr;
}

KickState::Reach KickState::reach_of(const Kick& kick, float scale, float height) {
    anim::KickGoal g;
    g.side = kick.side;
    g.swing = anim::kick_swing_to(kick.build, height);
    const Vec3 ankle = anim::kick_ankle(kick.build, g);
    // (Its toes go before it: less so the higher its foot is.)
    const float far = ankle.z + kick.build.foot * std::max(std::cos(g.swing), 0.0f);
    return {0.85f * far * scale, far * scale};
}

void KickState::current(const Around& around) {
    if (around.base.physics.simulating() && around.base.scene.identity() == m_scene && around.base.physics.runs() == m_run) return;
    if (around.base.scene.identity() == m_scene) {
        clear(around);
    } else {
        m_kicks.clear();
    }
    m_done.clear();
    m_scene = around.base.scene.identity();
    m_run = around.base.physics.runs();
}

void KickState::clear(const Around& around) {
    for (const auto& [id, k] : m_kicks) around.base.animation.clear_kick(around.base.scene, around.base.meshes, id);
    m_kicks.clear();
}

// Where its leg goes for what it aims at, from where it stands. False: too far off to one side for its leg alone.
bool KickState::aim(const Around&, Kick& k, const world::Transform& root) const {
    const Vec3 m = to_model(root, k.at);
    // (From where its hip is by then: over its other foot.)
    k.shown.side = k.side;
    anim::KickGoal there = k.shown;
    there.over = 1.0f;
    there.lean = k_lean;
    const Vec3 hip = anim::kick_hip(k.build, there);
    k.to = anim::kick_swing_to(k.build, m.y);
    k.end = std::min(k.to + k_through, anim::k_kick_highest);
    const float aside = std::atan2(m.x - hip.x, m.z - hip.z);
    k.shown.aside = std::clamp(aside, -anim::k_kick_most_aside, anim::k_kick_most_aside);
    return std::fabs(aside) <= anim::k_kick_most_aside;
}

bool KickState::find_place(const Around& around, Kick& k, const world::Transform& root, bool near_it) const {
    const DVec3 feet = root.position;
    const double scale = static_cast<double>(std::fabs(root.scale.y));
    const double hip = static_cast<double>(k.build.hip) * scale;
    const auto level = [&](double y) { // (no lower than her foot is, nor higher than it comes, once she is there)
        return near_it ? std::clamp(y, feet.y + static_cast<double>(k.build.ankle) * scale, feet.y + 1.4 * hip) : y;
    };
    DVec3 at{};
    // How far over its place its near side is looked for: a building's place is on the ground, so at about
    // her knee, where her foot has its weight; what is lower than that lower.
    std::array<double, 3> over{0.0, 0.0, 0.0};
    if (k.asked) {
        at = *k.asked;
    } else {
        world::Transform there;
        float size = 1.0f;
        if (!HandState::stands(around.base, k.target, there, size)) return false;
        at = there.position;
        const world::Entity* e = around.base.scene.find_here(k.target);
        const bool by_middle = e != nullptr && (e->shape == world::Shape::cube || e->shape == world::Shape::sphere);
        if (!by_middle) over = {0.45 * hip, 0.2 * hip, 0.05 * hip};
        // (Somebody: their near side, not the middle of them.)
        if (around.walkers != nullptr && around.walkers->find(k.target) != nullptr) {
            const double away = std::hypot(at.x - feet.x, at.z - feet.z);
            const double wide = std::min(static_cast<double>(around.walkers->radius(around.base.scene, k.target)), 0.9 * away);
            if (away > 1e-6) at = at - DVec3{(at.x - feet.x) / away * wide, 0.0, (at.z - feet.z) / away * wide};
        }
    }
    const double off = std::hypot(at.x - feet.x, at.z - feet.z);
    // Its near side, as she comes to it: looked for level, from no farther than she and a house are long.
    const double back = off > 1e-6 ? std::min(off, 12.0 + 4.0 * hip) / off : 0.0;
    k.at = {at.x, level(at.y + over[0]), at.z};
    for (usize n = 0; n < (k.asked ? 1 : over.size()); ++n) {
        const DVec3 to{at.x, level(at.y + over[n]), at.z};
        const DVec3 from{at.x - (at.x - feet.x) * back, to.y, at.z - (at.z - feet.z) * back};
        if (const auto met = first_met(around, k.entity, k.target, from, to)) {
            k.at = *met;
            break;
        }
    }
    return true;
}

std::string KickState::kick(const Around& around, world::EntityId id, const Order& order) {
    current(around);
    const std::string name = "entity " + std::to_string(id);
    if (!around.base.physics.simulating()) return "not simulating (simulate on first): a kick is the physics' to give";
    if (around.base.scene.find(id) == nullptr) return "no " + name;
    if (around.base.animation.holds_pose(id)) return name + " is held in a pose (a ragdoll): it cannot kick";
    if (order.at && !sound(*order.at)) return "`at` is no place";
    if (order.side && *order.side > 1) return "`foot` is left or right";
    if (!std::isfinite(order.power)) return "`power` is no number";
    if (m_kicks.contains(id)) return name + " is kicking already";
    if (busy && busy(id)) return name + " is carrying out an order";
    if (m_kicks.size() >= k_max_kicks) return "too many kick at once (" + std::to_string(k_max_kicks) + ")";
    const auto file = AnimationState::skinned_of(around.base.scene, around.base.meshes, id);
    if (file == nullptr) return name + " does not draw a skinned mesh (or is hidden, or its file is not read yet)";
    const anim::Skeleton& skeleton = file->skeleton;
    if (skeleton.size() == 0 || !anim::validate(skeleton).empty()) return name + "'s skeleton cannot be posed";
    Kick k;
    k.entity = id;
    k.file = file;
    k.skeleton = &skeleton;
    k.joints = anim::find_reach_joints(skeleton);
    {
        std::vector<Mat4> rest(skeleton.size());
        anim::model_matrices(skeleton, skeleton.rest, rest);
        k.build = anim::kick_build(skeleton, k.joints, rest);
    }
    if (!k.build.valid()) {
        return name + " has no legs to kick with (its file's joints are not named as Mixamo's, Unreal's or Character Creator's are)";
    }
    world::Transform root;
    float size = 1.0f;
    if (!HandState::stands(around.base, id, root, size)) return name + " is of no size";
    const float scale = std::fabs(root.scale.y);
    k.tall = std::max(1.9f * k.build.hip * scale / 1.8f, 1e-3f); // (its hips are a little over half its height up)
    k.power = std::clamp(order.power, k_least_power, k_most_power);
    k.walk = order.walk && around.walkers != nullptr;
    // What it kicks: the place, the entity, or what is before it.
    const DVec3 feet = root.position;
    const Vec3 up = rotate(root.rotation, Vec3{0.0f, 1.0f, 0.0f});
    const auto over = [&](double height) { return feet + DVec3{0.0, height, 0.0}; };
    const double hip = static_cast<double>(k.build.hip * scale);
    if (!(up.y > 0.7f)) return name + " does not stand upright";
    k.side = order.side.value_or(1);
    if (order.at || order.target != 0) {
        k.asked = order.at;
        k.target = order.at ? 0 : order.target;
        if (k.target == id) return name + " cannot kick itself";
        // (Near enough to be in reach from here, or looked for from there.)
        if (!find_place(around, k, root, false)) return "no entity " + std::to_string(k.target);
        if (std::hypot(k.at.x - feet.x, k.at.z - feet.z) < 2.0 * hip) static_cast<void>(find_place(around, k, root, true));
    } else {
        const float yaw = yaw_of(root);
        const DVec3 ahead{std::sin(static_cast<double>(yaw)), 0.0, std::cos(static_cast<double>(yaw))};
        const DVec3 from = over(0.45 * hip);
        const DVec3 far = from + ahead * (3.0 * hip);
        const auto met = first_met(around, id, 0, from, far);
        k.at = met ? *met : from + ahead * static_cast<double>(reach_of(k, scale, 0.45f * k.build.hip).far); // (the air)
        k.asked = k.at;
    }
    if (!order.side) k.side = to_model(root, k.at).x > 0.02f * k.build.hip ? 0u : 1u;
    k.shown.side = k.side;
    // Near enough, and before it?
    const DVec3 d = k.at - feet;
    const double off = std::hypot(d.x, d.z);
    const Reach reach = reach_of(k, scale, to_model(root, k.at).y);
    const float turn = std::fabs(turn_of(std::atan2(static_cast<float>(d.x), static_cast<float>(d.z)) - yaw_of(root)));
    const bool far = off > static_cast<double>(reach.far);
    if (far || turn > k_turn_first) {
        if (!k.walk) {
            return far ? "too far: its foot comes " + metres(static_cast<double>(reach.far)) + " m from its feet, and that is " + metres(off) + " m off"
                       : std::string("it does not face there (turn it first, or let it `walk`)");
        }
        const DVec3 spot = far ? stand_at(around.base.physics, feet, k.at, reach, size) : feet;
        const std::string why = around.walkers->walk_to(around.base.scene, id, spot, k_walk_speed);
        if (!why.empty()) return "it cannot walk to it: " + why;
        k.stage = far ? Stage::approaching : Stage::turning;
        k.sent = k.at;
    } else if (around.walkers != nullptr) {
        around.walkers->halt(id); // (it stands on one leg)
    }
    k.number = ++m_number;
    m_kicks.emplace(id, std::move(k));
    return {};
}

// Its foot on along its swing for `seconds`, giving what it meets its blow.
void KickState::strike(const Around& around, Kick& k, const world::Transform& root, float seconds) {
    const float scale = std::fabs(root.scale.y);
    // (What gave way took some of the swing with it: the foot follows the wall it broke, not through it at full speed.)
    const float takes = k_strike_seconds * std::sqrt(k.tall) / k.power * (k.hit ? 1.5f : 1.0f);
    const auto swing_at = [&k](float t) { return mix(anim::k_kick_back, k.end, std::pow(std::clamp(t, 0.0f, 1.0f), 1.35f)); };
    const auto goal_at = [&](float t) {
        anim::KickGoal g = k.shown;
        g.swing = swing_at(t);
        const float there = std::clamp((g.swing - anim::k_kick_back) / std::max(k.to - anim::k_kick_back, 0.1f), 0.0f, 1.0f);
        g.bend = k_wound * (1.0f - there * there);
        g.over = 1.0f;
        g.lean = mix(-0.08f, k_lean, there);
        g.toe = mix(0.5f, 0.1f, there);
        g.weight = 1.0f;
        return g;
    };
    const float first = k.t;
    const float last = std::min(first + seconds / takes, 1.0f);
    const u32 looks = std::clamp(static_cast<u32>((swing_at(last) - swing_at(first)) / k_step) + 1u, 1u, 64u);
    const float mass = 80.0f * k.tall * k.tall * k.tall * k_leg_share;
    // Where its foot was drawn last, from where it was worked out to be: as far off as its clips have it stand
    // from how it rests (one foot before the other, knees bent). Not to the side: it goes for what it aims at.
    const Vec3 on{std::sin(k.shown.aside), 0.0f, std::cos(k.shown.aside)};
    if (const AnimationState::Animated* a = around.base.animation.find(k.entity);
        a != nullptr && k.shown.weight >= 1.0f && k.joints.foot[k.side] < a->model.size()) {
        const Mat4& m = a->model[k.joints.foot[k.side]];
        const Vec3 off = Vec3{m.at(0, 3), m.at(1, 3), m.at(2, 3)} - anim::kick_ankle(k.build, k.shown);
        const float most = 0.3f * k.build.leg;
        if (length(off) < 2.0f * most) k.beside = on * std::clamp(dot(off, on), -most, most) + Vec3{0.0f, std::clamp(off.y, -most, most), 0.0f};
    }
    DVec3 before = pose::place(root, anim::kick_ankle(k.build, goal_at(first)) + k.beside);
    DVec3 toe_before = pose::place(root, anim::kick_toe(k.build, goal_at(first)) + k.beside);
    float was = first;
    for (u32 n = 1; n <= looks; ++n) {
        const float t = mix(first, last, static_cast<float>(n) / static_cast<float>(looks));
        const anim::KickGoal g = goal_at(t);
        const DVec3 now = pose::place(root, anim::kick_ankle(k.build, g) + k.beside);
        const DVec3 toe = pose::place(root, anim::kick_toe(k.build, g) + k.beside);
        const Vec3 way = narrow(now - before);
        const float went = length(way);
        const float took = (last - first) * takes / static_cast<float>(looks);
        k.t = t;
        k.shown = g;
        const float speed = took > 1e-6f ? went / took : 0.0f;
        if (std::isfinite(speed) && speed > 0.05f) {
            k.speed = std::max(k.speed, speed);
            // From the ankle, and a giant's foot's sides and down to its sole too: hers is as wide as a
            // window and as high as a house, and goes through none and over none untouched.
            const float half = 1.8f * k.tall >= k_wide_from ? k_foot_half * 1.8f * k.tall : 0.0f;
            const float ankle = k.build.ankle * scale;
            const Vec3 along = normalize_or_zero(way);
            const Vec3 across = normalize_or_zero(cross(Vec3{0.0f, 1.0f, 0.0f}, along));
            const std::array<Vec3, 5> parts{Vec3{}, Vec3{0.0f, -0.45f * ankle, 0.0f} + across * half, Vec3{0.0f, -0.45f * ankle, 0.0f} - across * half,
                                            Vec3{0.0f, -0.85f * ankle, 0.0f} + across * (0.5f * half), Vec3{0.0f, -0.85f * ankle, 0.0f} - across * (0.5f * half)};
            float share = 1.0f; // of this look, until what held it
            // Back out by as deep as the toes went into what held (its face goes on past where it was met).
            const auto back_out = [&](const PhysicsState::Kick& met, const Vec3& side) {
                const float deep = -dot(narrow(toe - met.held_at) + side, met.held_out);
                const float came = -dot(narrow(toe - toe_before), met.held_out);
                if (deep <= 0.0f) return;
                share = std::min(share, came > 1e-6f ? std::clamp(1.0f - deep / came, 0.0f, 1.0f) : 0.0f);
            };
            const auto took_blow = [&](const PhysicsState::Kick& met) {
                k.blows += met.blows;
                k.loosened += met.loosened;
                if (k.hit) return;
                k.hit = true;
                k.point = met.point;
                k.entity_hit = met.entity;
                k.piece = met.piece;
                k.surface = met.surface;
                k.impulse = mass * speed;
            };
            for (usize part = 0; part < (half > 0.0f ? parts.size() : 1); ++part) {
                const DVec3 from = before + DVec3{static_cast<double>(parts[part].x), static_cast<double>(parts[part].y), static_cast<double>(parts[part].z)};
                const PhysicsState::Kick met = around.base.physics.kick(k.entity, from, way, went + k.build.foot * scale, mass * speed, speed, k.kicked);
                if (!met.hit) continue;
                took_blow(met);
                if (met.held && part < 3) { // (what only its sole meets it goes over)
                    k.held = true;
                    const DVec3 to = met.held_at - from;
                    const float stopped = static_cast<float>(std::sqrt(dot(to, to)));
                    share = std::min(share, went > 1e-6f ? std::clamp((stopped - k.build.foot * scale) / went, 0.0f, 1.0f) : 0.0f);
                    back_out(met, {});
                }
            }
            // And its toes, which point on ahead as its ankle rises: what lies between the ankle and as far as
            // they come is met too, and struck the way the foot goes. (Looked for no lower than the ankle: a
            // kerb is gone over. And not while the leg is behind her, where they point back.)
            Vec3 ahead = narrow(toe - now);
            ahead.y = std::max(ahead.y, 0.0f);
            const bool leads = g.swing > 0.0f && ahead.x * way.x + ahead.z * way.z > 0.0f;
            for (usize part = 0; leads && !k.held && part < (half > 0.0f ? 3 : 1); ++part) {
                const Vec3 side = across * (part == 0 ? 0.0f : part == 1 ? half : -half);
                const DVec3 from = now + DVec3{static_cast<double>(side.x), static_cast<double>(side.y), static_cast<double>(side.z)};
                const PhysicsState::Kick met = around.base.physics.kick(k.entity, from, ahead, length(ahead), mass * speed, speed, k.kicked, way);
                if (!met.hit) continue;
                took_blow(met);
                if (!met.held) continue;
                k.held = true;
                back_out(met, side);
            }
            // Where it lands: people there are knocked over, what hangs swings.
            if (!k.stirred && (k.held || g.swing >= k.to)) {
                k.stirred = true;
                around.base.physics.stir(k.entity, now, k_stirs * k.tall, mass * speed);
            }
            if (k.held) {
                // Her foot stops there, its toe on what held (not as far in as this look went), and is
                // drawn back.
                k.shown = goal_at(mix(was, t, share));
                k.t = 1.0f;
                return;
            }
        }
        before = now;
        toe_before = toe;
        was = t;
    }
}

float KickState::swing_rate(float tall) { return std::clamp(std::pow(std::max(tall, 0.01f), -0.2f), 0.4f, 2.5f); }

void KickState::sounded(const Sound& sound) {
    if (m_sounds.size() >= k_most_sounds) m_sounds.erase(m_sounds.begin());
    m_sounds.push_back(sound);
}

void KickState::update(const Around& around, double seconds) {
    current(around);
    for (auto it = m_kicks.begin(); it != m_kicks.end();) {
        Kick& k = it->second;
        world::Transform root;
        float size = 1.0f;
        const bool shows = k.stage != Stage::approaching && k.stage != Stage::turning && k.shown.weight > 0.0f;
        bool gone = false;
        if (busy && busy(k.entity)) {
            k.why = "it was ordered elsewhere";
            gone = true;
        } else if (AnimationState::skinned_of(around.base.scene, around.base.meshes, k.entity) != k.file ||
            around.base.animation.holds_pose(k.entity) || (shows && !around.base.animation.kicks(k.entity)) ||
            !HandState::stands(around.base, k.entity, root, size)) {
            // Hidden, gone, drawing another file, or fallen.
            if (!k.hit && k.why.empty()) k.why = "it went, was hidden or fell";
            gone = true;
        } else if (seconds > 0.0) {
            const float scale = std::fabs(root.scale.y);
            k.tall = std::max(1.9f * k.build.hip * scale / 1.8f, 1e-3f); // (it may be growing)
            const float slower = std::sqrt(k.tall);
            // Its rush through the air, told so early that it is loudest as the foot arrives: `left`
            // seconds of this stage and the next to go from `t` of it.
            const auto swing_due = [&](float t, float whole) {
                // (For the first stage `whole` is both; its own share is what t runs over.)
                const float own = k.stage == Stage::winding ? k_wind_seconds * slower : whole;
                const float left = whole - t * own;
                if (k.swung || left > k_swing_peak / swing_rate(k.tall)) return;
                k.swung = true;
                sounded({pose::place(root, anim::kick_ankle(k.build, k.shown)), k.tall, 12.0f * slower * k.power});
            };
            const float dt = static_cast<float>(seconds);
            switch (k.stage) {
            case Stage::approaching: {
                k.waited += seconds;
                const WalkerState::Walker* w = around.walkers != nullptr ? around.walkers->find(k.entity) : nullptr;
                const bool stands = w == nullptr || w->phase == WalkerState::Phase::arrived || w->phase == WalkerState::Phase::failed;
                // (What it goes to may walk too.)
                k.look_in -= seconds;
                if (stands || (k.target != 0 && k.look_in <= 0.0)) {
                    k.look_in = k_look_seconds;
                    if (!find_place(around, k, root, std::hypot(k.at.x - root.position.x, k.at.z - root.position.z) < 6.0 * static_cast<double>(k.build.hip * scale))) {
                        k.why = "what it was to kick went";
                        gone = true;
                        if (w != nullptr && !stands) around.walkers->halt(k.entity);
                        break;
                    }
                    const Reach reach = reach_of(k, scale, to_model(root, k.at).y);
                    const double off = std::hypot(k.at.x - root.position.x, k.at.z - root.position.z);
                    if (k.target != 0 && w != nullptr && !stands && off <= static_cast<double>(reach.far)) {
                        // (It came to meet her: no farther.)
                        around.walkers->halt(k.entity);
                        k.stage = Stage::turning;
                        break;
                    }
                    if (k.target != 0 && w != nullptr && k.waited < k_approach_seconds &&
                        std::hypot(k.at.x - k.sent.x, k.at.z - k.sent.z) > static_cast<double>(0.5f * reach.stand) &&
                        off > static_cast<double>(reach.far)) {
                        k.sent = k.at;
                        k.steps_in = 0;
                        // (Keeping to the way it has until the new one is found.)
                        if (around.walkers->head_for(around.base.scene, k.entity, stand_at(around.base.physics, root.position, k.at, reach, size), k_walk_speed).empty()) break;
                    }
                }
                if (stands || k.waited > k_approach_seconds) {
                    const DVec3 d = k.at - root.position;
                    const Reach reach = reach_of(k, scale, to_model(root, k.at).y);
                    const double off = std::hypot(d.x, d.z);
                    // (The map keeps walkers half a metre and more from walls: the last steps are straight there.)
                    if (w != nullptr && stands && k.steps_in < k_most_steps_in && off > 0.97 * static_cast<double>(reach.far) &&
                        off < static_cast<double>(reach.far) + 2.0 * static_cast<double>(std::max(k.tall, 1.0f))) {
                        ++k.steps_in;
                        const std::vector<DVec3> straight{stand_at(around.base.physics, root.position, k.at, reach, size)};
                        if (around.walkers->walk_to(around.base.scene, k.entity, straight.back(), k_walk_speed, &straight).empty()) break;
                    }
                    // (Stopped a little short by what is round it: near enough to try.)
                    if (off > 1.1 * static_cast<double>(reach.far)) {
                        k.why = w != nullptr && !w->reason.empty() ? "it could not come near enough: " + w->reason
                                                                   : "it could not come near enough";
                        gone = true;
                        if (w != nullptr && !stands) around.walkers->halt(k.entity);
                    } else {
                        if (w != nullptr && !stands) around.walkers->halt(k.entity);
                        k.stage = Stage::turning;
                    }
                }
                break;
            }
            case Stage::turning: {
                if (!find_place(around, k, root, true)) {
                    k.why = "what it was to kick went";
                    gone = true;
                    break;
                }
                const DVec3 d = k.at - root.position;
                if (k.target != 0 && k.waited < k_approach_seconds &&
                    std::hypot(d.x, d.z) > 1.1 * static_cast<double>(reach_of(k, scale, to_model(root, k.at).y).far)) {
                    k.stage = Stage::approaching; // (it walked off meanwhile)
                    k.look_in = 0.0;
                    k.waited += seconds;
                    break;
                }
                const float wanted = std::atan2(static_cast<float>(d.x), static_cast<float>(d.z));
                const float left = turn_of(wanted - yaw_of(root));
                const float step = k_turn_speed / slower * dt;
                k.waited += seconds;
                if (std::fabs(left) <= k_turned || k.waited > k_approach_seconds) {
                    k.stage = Stage::winding;
                    if (around.walkers != nullptr) around.walkers->halt(k.entity);
                } else {
                    const WalkerState::Walker* w = around.walkers != nullptr ? around.walkers->find(k.entity) : nullptr;
                    if (w == nullptr) {
                        k.why = "it was stopped as it turned";
                        gone = true;
                    } else {
                        // (Where the walker has it: what is drawn is a frame behind.)
                        const float from = turn_of(wanted - w->yaw);
                        around.walkers->face(k.entity, w->yaw + std::clamp(from, -step, step));
                    }
                }
                break;
            }
            case Stage::winding: {
                if (k.t <= 0.0f) aim(around, k, root); // (as it stands now)
                swing_due(k.t, k_wind_seconds * slower + k_strike_seconds * slower / k.power);
                k.t = std::min(k.t + dt / (k_wind_seconds * slower), 1.0f);
                k.shown.weight = smooth(1.5f * k.t);
                k.shown.swing = mix(0.0f, anim::k_kick_back, smooth(k.t));
                k.shown.bend = k_wound * smooth(1.3f * k.t);
                k.shown.over = smooth(1.5f * k.t);
                k.shown.lean = -0.08f * smooth(k.t);
                k.shown.toe = 0.5f * smooth(k.t);
                if (k.t >= 1.0f) {
                    k.stage = Stage::striking;
                    k.t = 0.0f;
                }
                break;
            }
            case Stage::striking:
                swing_due(k.t, k_strike_seconds * slower / k.power);
                strike(around, k, root, dt);
                if (k.t >= 1.0f) {
                    k.stage = Stage::recovering;
                    k.t = 0.0f;
                    k.from_swing = k.shown.swing;
                    k.from_bend = k.shown.bend;
                    k.from_lean = k.shown.lean;
                    k.from_toe = k.shown.toe;
                }
                break;
            case Stage::recovering: {
                k.t = std::min(k.t + dt / (k_recover_seconds * slower), 1.0f);
                const float back = smooth(1.4f * k.t);
                k.shown.swing = mix(k.from_swing, 0.12f, back);
                k.shown.bend = mix(k.from_bend, 0.12f, back) + 0.45f * std::sin(3.14159265f * back);
                k.shown.weight = 1.0f - smooth((k.t - 0.35f) / 0.65f);
                k.shown.over = 1.0f - smooth((k.t - 0.4f) / 0.6f);
                k.shown.lean = k.from_lean * (1.0f - back);
                k.shown.toe = k.from_toe * (1.0f - back);
                gone = k.t >= 1.0f;
                break;
            }
            }
            if (!gone && k.shown.weight > 0.0f) {
                const std::string why = around.base.animation.set_kick(around.base.scene, around.base.meshes, k.entity, k.joints, k.build, k.shown);
                if (!why.empty()) {
                    k.why = why;
                    gone = true;
                }
            }
        }
        if (!gone) {
            ++it;
            continue;
        }
        around.base.animation.clear_kick(around.base.scene, around.base.meshes, k.entity);
        if (m_done.size() >= k_most_done) m_done.pop_front();
        k.file.reset(); // (its file may go)
        k.skeleton = nullptr;
        m_done.push_back(std::move(k));
        it = m_kicks.erase(it);
    }
}

} // namespace giant::editor
