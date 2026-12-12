#include "hand_state.h"

#include "animation_state.h"
#include "growth_state.h"
#include "mesh_library.h"
#include "physics_state.h"
#include "play_state.h"
#include "walker_state.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <utility>

namespace giant::editor {

namespace {

constexpr float k_short = 0.05f;        // of its arm: a hand further from its goal than this does not reach it
constexpr float k_palm_change = 0.05f;  // of its size: a palm grown or shrunk by more is made again
constexpr float k_room = 2.2f;          // times the player's radius a palm is long and wide at least, to carry them

Vec3 place_of(const Mat4& m) { return {m.at(0, 3), m.at(1, 3), m.at(2, 3)}; }

float smooth(float t) {
    t = std::clamp(t, 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}

anim::ReachGoal mix(const anim::ReachGoal& a, const anim::ReachGoal& b, float t) {
    anim::ReachGoal g = b;
    g.weight = a.weight + (b.weight - a.weight) * t;
    g.hand = a.hand + (b.hand - a.hand) * t;
    g.drop = a.drop + (b.drop - a.drop) * t;
    g.lean = a.lean + (b.lean - a.lean) * t;
    g.back = a.back + (b.back - a.back) * t;
    g.palm_up = a.palm_up + (b.palm_up - a.palm_up) * t;
    g.fingers = a.fingers + (b.fingers - a.fingers) * t;
    return g;
}

bool finite(const DVec3& p) { return std::isfinite(p.x) && std::isfinite(p.y) && std::isfinite(p.z); }

std::string metres(double v) {
    char text[32];
    std::snprintf(text, sizeof(text), "%.2f", v);
    return text;
}

// Where the entity stands and is drawn now (a body's or a walker's pose, its size on top). False: not in,
// or of no size.
bool root_of(const HandState::Around& around, world::EntityId id, world::Transform& out, float& size) {
    const world::Entity* e = around.scene.find(id);
    if (e == nullptr) return false;
    out = e->transform;
    if (const auto p = around.physics.poses().find(id); p != around.physics.poses().end()) {
        out = p->second;
    } else if (around.walkers != nullptr) {
        if (const auto w = around.walkers->poses().find(id); w != around.walkers->poses().end()) out = w->second;
    }
    size = around.growth != nullptr ? around.growth->size(id) : 1.0f;
    if (!(size > 0.0f)) size = 1.0f;
    out.scale = out.scale * size;
    return std::fabs(out.scale.x) > 1e-6f && std::fabs(out.scale.y) > 1e-6f && std::fabs(out.scale.z) > 1e-6f &&
           finite(out.position);
}

Vec3 to_model(const world::Transform& root, const DVec3& p) {
    const DVec3 d = p - root.position;
    const Vec3 v = rotate(conjugate(root.rotation), Vec3{static_cast<float>(d.x), static_cast<float>(d.y), static_cast<float>(d.z)});
    return {v.x / root.scale.x, v.y / root.scale.y, v.z / root.scale.z};
}

// A model-space offset as it lies in the world.
Vec3 turned(const world::Transform& root, const Vec3& v) {
    return rotate(root.rotation, Vec3{v.x * root.scale.x, v.y * root.scale.y, v.z * root.scale.z});
}

DVec3 to_world(const world::Transform& root, const Vec3& p) {
    const Vec3 v = turned(root, p);
    return root.position + DVec3{static_cast<double>(v.x), static_cast<double>(v.y), static_cast<double>(v.z)};
}

// The turn whose axes are x, y and z (unit, square to each other, right-handed).
Quat turn_of(const Vec3& x, const Vec3& y, const Vec3& z) {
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

// The hand's sizes for its side, from the file's rest pose (model units).
void measure(HandState::Hand& h) {
    const usize s = h.side;
    const Vec3 upper = place_of(h.rest[h.joints.upper_arm[s]]);
    const Vec3 fore = place_of(h.rest[h.joints.forearm[s]]);
    const Vec3 wrist = place_of(h.rest[h.joints.hand[s]]);
    h.arm = length(fore - upper) + length(wrist - fore);
    if (h.joints.palm(s)) {
        const Vec3 index = place_of(h.rest[h.joints.index[s]]);
        const Vec3 pinky = place_of(h.rest[h.joints.pinky[s]]);
        // (Its knuckles are half its length out, and its first and last fingers' are not its whole width.)
        h.hand_long = 2.0f * length((index + pinky) * 0.5f - wrist);
        h.hand_wide = 1.6f * length(pinky - index);
    } else {
        h.hand_long = 0.7f * length(wrist - fore);
        h.hand_wide = 0.45f * h.hand_long;
    }
    h.hand_long = std::max(h.hand_long, 1e-4f);
    h.hand_wide = std::max(h.hand_wide, 1e-4f);
    h.hand_thick = 0.3f * h.hand_wide;
}

// Its hand laid on the ground at `to`, its fingers pointing away from itself.
anim::ReachGoal ground_goal(const HandState::Hand& h, const world::Transform& root) {
    Vec3 m = to_model(root, h.to);
    m.y += 0.5f * h.hand_thick;
    Vec3 fingers{m.x, 0.0f, m.z};
    if (!(length_squared(fingers) > 1e-8f)) fingers = {0.0f, 0.0f, 1.0f};
    anim::ReachGoal g = anim::plan_reach(*h.skeleton, h.joints, h.rest, h.side, m, fingers);
    g.weight = 1.0f;
    return g;
}

// Its hand held level before its chest.
anim::ReachGoal hold_goal(const HandState::Hand& h) {
    const Vec3 shoulder = place_of(h.rest[h.joints.upper_arm[h.side]]);
    anim::ReachGoal g;
    g.side = h.side;
    g.weight = 1.0f;
    g.hand = h.high ? Vec3{0.8f * shoulder.x, shoulder.y + 0.05f * h.arm, shoulder.z + 0.5f * h.arm}
                    : Vec3{0.5f * shoulder.x, shoulder.y - 0.35f * h.arm, shoulder.z + 0.55f * h.arm};
    return g;
}

// How near and how far over level ground straight before it (model units, from its feet, along
// its middle: where a player it faces stands) its hand can be laid: the first and the last of 48
// steps out that it reaches. Nearer than `near` its hand would go under itself; none reached: 0, 0.
struct Band {
    float near = 0.0f;
    float far = 0.0f;
};
Band reach_over_ground(const HandState::Hand& h) {
    const Vec3 shoulder = place_of(h.rest[h.joints.upper_arm[h.side]]);
    const float most = 2.0f * h.arm + shoulder.y;
    Band band;
    bool any = false;
    for (int i = 0; i <= 48; ++i) {
        const float z = most * static_cast<float>(i) / 48.0f;
        const Vec3 at{0.0f, 0.5f * h.hand_thick, z};
        const anim::ReachGoal g = anim::plan_reach(*h.skeleton, h.joints, h.rest, h.side, at, {0.0f, 0.0f, 1.0f});
        if (anim::reach_left(*h.skeleton, h.joints, h.rest, g) > k_short * h.arm) continue;
        if (!any) band.near = z;
        band.far = z;
        any = true;
    }
    return band;
}

// Its band as the hand keeps it.
void measure_reach(HandState::Hand& h) {
    const Band band = reach_over_ground(h);
    h.near_model = band.near;
    h.reach_model = band.far;
}

bool on_palm(const HandState::Around& around, const HandState::Hand& h) {
    if (around.play == nullptr || h.palm == sim::k_no_body) return false;
    const auto p = around.play->player();
    return p && (p->ground == h.palm || p->carrier == h.palm);
}

} // namespace

const char* HandState::to_string(Stage stage) {
    switch (stage) {
    case Stage::reaching: return "reaching";
    case Stage::offered: return "offered";
    case Stage::lifting: return "lifting";
    case Stage::holding: return "holding";
    case Stage::lowering: return "lowering";
    case Stage::withdrawing: return "withdrawing";
    }
    return "reaching";
}

const HandState::Hand* HandState::find(world::EntityId id) const {
    const auto it = m_hands.find(id);
    return it != m_hands.end() ? &it->second : nullptr;
}

void HandState::begin(Hand& hand, Stage stage) {
    hand.from = hand.shown;
    hand.moved = 0.0f;
    hand.stage = stage;
    hand.offered_for = 0.0;
}

std::string HandState::prepare(const Around& around, Hand& hand) const {
    const std::string name = "entity " + std::to_string(hand.entity);
    const auto file = AnimationState::skinned_of(around.scene, around.meshes, hand.entity);
    if (file == nullptr) return name + " does not draw a skinned mesh (or is hidden, or its file is not read yet)";
    const anim::Skeleton& skeleton = file->skeleton;
    if (skeleton.size() == 0 || !anim::validate(skeleton).empty()) return name + "'s skeleton cannot be posed";
    hand.file = file;
    hand.skeleton = &skeleton;
    hand.joints = anim::find_reach_joints(skeleton);
    hand.rest.resize(skeleton.size());
    anim::model_matrices(skeleton, skeleton.rest, hand.rest);
    if (!hand.joints.arm(0) && !hand.joints.arm(1)) {
        return name + " has no arm to reach with (its file's joints are not named as Mixamo's, Unreal's or Character "
                      "Creator's are)";
    }
    return {};
}

void HandState::let_go(const Around& around, Hand& hand, bool clear_reach) {
    if (hand.palm != sim::k_no_body) {
        if (hand.carrying && around.play != nullptr && around.play->carrier() == hand.palm) around.play->release();
        if (around.physics.world().clears() == m_clears && around.physics.world().contains(hand.palm)) {
            around.physics.world().remove(hand.palm);
        }
    }
    hand.palm = sim::k_no_body;
    hand.palm_made = false;
    hand.carrying = false;
    hand.taking = false;
    if (clear_reach) around.animation.clear_reach(around.scene, around.meshes, hand.entity);
}

void HandState::current(const Around& around) {
    const u64 clears = around.physics.world().clears();
    if (clears != m_clears) {
        // The world made afresh: every body's id is stale.
        for (auto& [id, h] : m_hands) {
            h.palm = sim::k_no_body;
            h.palm_made = false;
        }
        m_clears = clears;
    }
    if (around.physics.simulating() && around.scene.identity() == m_scene && around.physics.runs() == m_run) return;
    const bool same_scene = around.scene.identity() == m_scene;
    for (auto& [id, h] : m_hands) let_go(around, h, same_scene);
    m_hands.clear();
    m_waiting.clear();
    m_scene = around.scene.identity();
    m_run = around.physics.runs();
}

std::string HandState::offer(const Around& around, world::EntityId id, DVec3 to, bool tips, float margin,
                             std::optional<usize> side, float seconds) {
    current(around);
    const std::string name = "entity " + std::to_string(id);
    if (!around.physics.simulating()) return "not simulating (simulate on first): a hand is moved with the physics";
    if (!finite(to) || std::fabs(to.x) > 1e8 || std::fabs(to.y) > 1e8 || std::fabs(to.z) > 1e8) return "`to` is no place";
    if (side && *side > 1) return "`hand` is left or right";
    if (around.scene.find(id) == nullptr) return "no " + name;
    if (around.animation.holds_pose(id)) return name + " is held in a pose (a ragdoll): it cannot reach";
    const auto existing = m_hands.find(id);
    if (existing != m_hands.end() && (existing->second.carrying || existing->second.taking)) {
        return name + " holds the player (put_down first)";
    }
    // (A loaded game's hands still waited for count: a save holds no more than k_max_hands. One
    // waited for by this entity gives way to what is asked now.)
    std::erase_if(m_waiting, [&](const Waiting& w) { return w.saved.entity == id; });
    if (existing == m_hands.end() && m_hands.size() + m_waiting.size() >= k_max_hands) {
        return "too many hands reach (" + std::to_string(k_max_hands) + ")";
    }
    Hand h;
    if (existing != m_hands.end()) {
        h = existing->second;
    } else {
        h.entity = id;
        const std::string why = prepare(around, h);
        if (!why.empty()) return why;
    }
    world::Transform root;
    if (!root_of(around, id, root, h.size)) return name + " is of no size";
    // The hand on the side it is asked on (or the nearer one it has).
    usize s = side ? *side : (to_model(root, to).x >= 0.0f ? 0u : 1u);
    if (!side && existing != m_hands.end()) s = existing->second.side; // (the hand it reaches with)
    if (!side && !h.joints.arm(s)) s = 1 - s;
    if (!h.joints.arm(s)) return name + " has no such arm to reach with";
    if (existing != m_hands.end() && existing->second.side != s) {
        return name + " already reaches with its other hand (withdraw_hand first)";
    }
    h.side = s;
    if (existing == m_hands.end()) {
        measure(h);
        measure_reach(h);
    }
    const float scale = std::fabs(root.scale.y);
    if (tips) {
        // Its wrist short of there by its hand's length, and a little.
        const double dx = to.x - root.position.x, dz = to.z - root.position.z;
        const double far_off = std::hypot(dx, dz);
        if (far_off > 1e-6) {
            const double back = std::min(static_cast<double>(h.hand_long * scale + std::max(margin, 0.0f)), far_off);
            to.x -= dx / far_off * back;
            to.z -= dz / far_off * back;
        }
    }
    h.to = to;
    if (seconds > 0.0f) {
        h.seconds = std::clamp(seconds, k_least_seconds, k_most_seconds);
    } else if (existing == m_hands.end()) {
        h.seconds = std::clamp(1.2f * std::sqrt(std::max(h.size, 1.0f)), k_least_seconds, k_most_seconds);
    }
    h.reach = h.reach_model * scale;
    const anim::ReachGoal goal = ground_goal(h, root);
    const float left = anim::reach_left(*h.skeleton, h.joints, h.rest, goal);
    if (left > k_short * h.arm) {
        return "out of reach: its hand would stay " + metres(static_cast<double>(left * scale)) +
               " m short (at this size it lays a hand about " + metres(static_cast<double>(h.reach)) +
               " m from its feet at most: walk it nearer first; one that follows comes that near with `distance` 0.3)";
    }
    if (existing == m_hands.end()) {
        h.shown = goal;
        h.shown.weight = 0.0f;
    }
    h.take_next = false;
    h.take_any = false;
    h.high = false;
    h.withdraw_next = false;
    h.recarry = false;
    h.restand = false;
    h.why.clear();
    begin(h, Stage::reaching);
    const std::string error = around.animation.set_reach(around.scene, around.meshes, id, h.joints, h.shown);
    if (!error.empty()) return error;
    m_hands[id] = std::move(h);
    return {};
}

void HandState::clear(const Around& around) {
    const bool same_scene = around.scene.identity() == m_scene;
    for (auto& [id, h] : m_hands) let_go(around, h, same_scene);
    m_hands.clear();
    m_waiting.clear();
}

std::string HandState::offer_to_player(const Around& around, world::EntityId id, std::optional<usize> side, float seconds) {
    if (around.play == nullptr || !around.play->playing()) return "nobody plays (play first, or give `to` a point)";
    const auto p = around.play->player();
    if (!p || around.play->waiting_for_ground()) return "the player is not put down yet";
    DVec3 to = p->position;
    if (!p->on_ground || p->carrier != sim::k_no_body) {
        // In the air, or on something that carries them: the ground under them (what stands for good).
        sim::PhysicsWorld::RayFilter filter;
        filter.fixed_only = true;
        const DVec3 from{to.x, to.y + 0.5, to.z};
        const auto hit = around.physics.world().raycast(from, {0.0f, -1.0f, 0.0f}, 2000.0, filter);
        if (!hit) return "there is no ground under the player";
        to = hit->point;
    }
    return offer(around, id, to, true, short_of_player(around), side, seconds);
}

std::vector<HandState::Saved> HandState::saved() const {
    std::vector<Saved> out;
    for (const auto& [id, h] : m_hands) {
        if (h.stage == Stage::withdrawing) continue;
        Saved s;
        s.entity = id;
        s.side = h.side;
        s.held = h.stage == Stage::lifting || h.stage == Stage::holding;
        s.carrying = h.carrying || h.recarry || h.restand;
        s.take = h.taking || h.take_next;
        s.withdraw = h.withdraw_next;
        s.to = h.to;
        s.seconds = h.seconds;
        out.push_back(s);
    }
    for (const Waiting& w : m_waiting) {
        if (!m_hands.contains(w.saved.entity) && out.size() < k_max_hands) out.push_back(w.saved);
    }
    return out;
}

bool HandState::restore(const Around& around, const Saved& from) {
    current(around);
    if (!around.physics.simulating() || from.entity == 0 || from.side > 1 || !finite(from.to) ||
        m_hands.size() + m_waiting.size() >= k_max_hands || m_hands.contains(from.entity)) {
        return false;
    }
    for (const Waiting& w : m_waiting) {
        if (w.saved.entity == from.entity) return false;
    }
    // (Its character not in yet, or its file not read: once it is.)
    const Restored now = restore_now(around, from);
    if (now == Restored::never) return false;
    if (now == Restored::later) m_waiting.push_back({from, 0.0, 0.0});
    return true;
}

HandState::Restored HandState::restore_now(const Around& around, const Saved& from) {
    if (m_hands.contains(from.entity)) return Restored::never;
    if (around.scene.find(from.entity) == nullptr || m_hands.size() >= k_max_hands) return Restored::later;
    if (AnimationState::skinned_of(around.scene, around.meshes, from.entity) == nullptr) return Restored::later;
    Hand h;
    h.entity = from.entity;
    if (!prepare(around, h).empty() || !h.joints.arm(from.side)) return Restored::never; // (it has no such arm)
    world::Transform root;
    if (!root_of(around, from.entity, root, h.size)) return Restored::never;
    h.side = from.side;
    measure(h);
    h.to = from.to;
    h.seconds = std::isfinite(from.seconds) ? std::clamp(from.seconds, k_least_seconds, k_most_seconds) : 1.5f;
    measure_reach(h);
    h.reach = h.reach_model * std::fabs(root.scale.y);
    h.stage = from.held ? Stage::holding : Stage::offered;
    h.shown = from.held ? hold_goal(h) : ground_goal(h, root);
    h.from = h.shown;
    h.moved = 1.0f;
    h.recarry = from.carrying && from.held;
    h.restand = from.carrying && !from.held;
    h.take_next = from.take && !from.carrying && !from.held;
    h.withdraw_next = from.withdraw && !from.held;
    // (Refused for now: every place to animate taken.)
    if (!around.animation.set_reach(around.scene, around.meshes, from.entity, h.joints, h.shown).empty()) return Restored::later;
    m_hands[from.entity] = std::move(h);
    return Restored::done;
}

void HandState::take(const Around& around, Hand& h) {
    const bool any = h.take_any;
    h.take_next = false;
    h.take_any = false;
    h.why.clear();
    if (around.play == nullptr || !around.play->playing()) {
        h.why = "nobody plays (play first)";
        return;
    }
    const auto p = around.play->player();
    if (!p || around.play->waiting_for_ground()) {
        h.why = "the player is not put down yet";
        return;
    }
    if (!h.palm_known) {
        h.take_next = true; // (its palm is known with the next pose)
        return;
    }
    if (const sim::BodyId by = p->carrier; by != sim::k_no_body && by != h.palm) {
        h.why = "the player is carried by something else (let go there first)";
        return;
    }
    const float r = around.play->settings().body.radius;
    if (h.palm_wide < k_room * r || h.palm_long < k_room * r) {
        const float grow = k_room * r / std::max(std::min(h.palm_wide, h.palm_long), 1e-4f);
        h.why = "its hand is too small to carry the player (its palm is " + metres(static_cast<double>(h.palm_wide)) + " m wide and " +
                metres(static_cast<double>(h.palm_long)) + " m long; it takes " + metres(static_cast<double>(k_room * r)) +
                " m: about " + metres(static_cast<double>(grow * h.size)) + " times the scene's size)";
        return;
    }
    if (h.palm != sim::k_no_body && p->ground == h.palm) {
        // Stood on it already.
        if (around.play->carry_on(h.palm, h.entity)) {
            h.carrying = true;
            begin(h, Stage::lifting);
        } else {
            h.why = "the player could not be carried";
        }
        return;
    }
    const double apart = std::hypot(p->position.x - h.palm_at.x, p->position.z - h.palm_at.z);
    const double within = 0.5 * std::hypot(static_cast<double>(h.palm_long), static_cast<double>(h.palm_wide)) +
                          static_cast<double>(r) + std::max(1.0, 0.25 * static_cast<double>(h.palm_long));
    const double above = std::fabs(p->position.y - h.palm_at.y);
    if (!any && (apart > within || above > within)) {
        h.why = "the player is " + metres(std::max(apart, above)) + " m from its palm (it takes them from within " +
                metres(within) + " m: offer_hand to \"player\" lays it by them)";
        return;
    }
    h.taking = true;
    h.taken = 0.0f;
    h.take_from = p->position;
    h.take_last = p->position;
    h.take_stuck = 0.0;
    // (No faster than k_take_speed: a giant's palm may be a dozen metres off. Up, then across:
    // each its share of the time by its length.)
    const double way = apart + above;
    h.take_split = way > 1e-6 ? std::clamp(static_cast<float>(above / way), 0.25f, 0.75f) : 0.5f;
    h.take_seconds = std::clamp(static_cast<float>(way) / k_take_speed, k_take_seconds, k_most_take_seconds);
}

std::string HandState::pick_up(const Around& around, world::EntityId id) {
    current(around);
    const std::string name = "entity " + std::to_string(id);
    auto it = m_hands.find(id);
    if (it == m_hands.end() || it->second.stage == Stage::withdrawing) {
        // No hand down yet: laid by the player first, then they are taken.
        if (around.play == nullptr || !around.play->playing()) return "nobody plays (play first)";
        const std::string why = offer_to_player(around, id, std::nullopt, 0.0f);
        if (!why.empty()) return why;
        m_hands.find(id)->second.take_next = true;
        return {};
    }
    Hand& h = it->second;
    if (h.carrying || h.taking) return {};
    switch (h.stage) {
    case Stage::lifting:
    case Stage::holding:
        return name + "'s hand is lifted already, empty (put_down, then pick_up)";
    case Stage::reaching:
    case Stage::lowering:
        h.take_next = true;
        return {};
    case Stage::offered:
    case Stage::withdrawing:
        break;
    }
    take(around, h);
    return h.why;
}

std::string HandState::put_down(const Around& around, world::EntityId id, const DVec3* at, bool withdraw_after) {
    current(around);
    const std::string name = "entity " + std::to_string(id);
    const auto it = m_hands.find(id);
    if (it == m_hands.end()) return name + " holds nothing (pick_up first)";
    Hand& h = it->second;
    if (h.taking) return name + " is taking the player up (put_down once it holds them)";
    if (h.stage != Stage::lifting && h.stage != Stage::holding) return name + "'s hand is not lifted (pick_up first)";
    if (at != nullptr && !finite(*at)) return "`at` is no place";
    world::Transform root;
    if (!root_of(around, id, root, h.size)) return name + " is of no size";
    const float scale = std::fabs(root.scale.y);
    Hand probe = h;
    probe.to = at != nullptr ? *at : h.to;
    float left = anim::reach_left(*h.skeleton, h.joints, h.rest, ground_goal(probe, root));
    if (left > k_short * h.arm) {
        if (at != nullptr) {
            return "out of reach: its hand would stay " + metres(static_cast<double>(left * scale)) +
                   " m short (at this size it lays a hand about " + metres(static_cast<double>(h.reach)) +
                   " m from its feet at most)";
        }
        // Where it was offered is out of reach now (it walked on): the ground before it.
        const Vec3 shoulder = place_of(h.rest[h.joints.upper_arm[h.side]]);
        const float ahead = 0.6f * h.reach / std::max(scale, 1e-6f);
        probe.to = to_world(root, {shoulder.x, 0.0f, ahead});
        const double up = static_cast<double>(shoulder.y * scale);
        sim::PhysicsWorld::RayFilter filter;
        const sim::PhysicsWorld& world = around.physics.world();
        const sim::BodyId palm = h.palm;
        const PhysicsState* physics = &around.physics;
        // (Not its palm, a character, or a giant's limb: its own knee is not ground to put them on.)
        filter.accept = [palm, &world, physics](sim::BodyId body, u64) {
            return body != palm && !world.is_character_body(body) && physics->stand_in(body) == 0;
        };
        const DVec3 from{probe.to.x, probe.to.y + up, probe.to.z};
        if (const auto hit = world.raycast(from, {0.0f, -1.0f, 0.0f}, 2.0 * up, filter)) probe.to.y = hit->point.y;
        left = anim::reach_left(*h.skeleton, h.joints, h.rest, ground_goal(probe, root));
        if (left > k_short * h.arm) probe.to.y = root.position.y; // (a pit or a wall there: level with its feet)
    }
    h.to = probe.to;
    h.withdraw_next = withdraw_after;
    h.take_next = false;
    h.take_any = false;
    h.high = false;
    h.why.clear();
    begin(h, Stage::lowering);
    return {};
}

std::string HandState::hold(const Around& around, world::EntityId id, bool high, std::optional<usize> side, float seconds) {
    current(around);
    const std::string name = "entity " + std::to_string(id);
    if (!around.physics.simulating()) return "not simulating (simulate on first): a hand is moved with the physics";
    if (side && *side > 1) return "`hand` is left or right";
    if (const auto it = m_hands.find(id); it != m_hands.end()) {
        Hand& h = it->second;
        if (h.taking) return name + " is taking the player up";
        if (side && h.side != *side) return name + " already reaches with its other hand (withdraw_hand first)";
        if (seconds > 0.0f) h.seconds = std::clamp(seconds, k_least_seconds, k_most_seconds);
        if (h.high == high && (h.stage == Stage::lifting || h.stage == Stage::holding)) return {};
        h.high = high;
        h.take_next = false;
        h.take_any = false;
        h.withdraw_next = false;
        h.why.clear();
        begin(h, Stage::lifting);
        return {};
    }
    if (around.scene.find(id) == nullptr) return "no " + name;
    if (around.animation.holds_pose(id)) return name + " is held in a pose (a ragdoll): it cannot reach";
    std::erase_if(m_waiting, [&](const Waiting& w) { return w.saved.entity == id; });
    if (m_hands.size() + m_waiting.size() >= k_max_hands) return "too many hands reach (" + std::to_string(k_max_hands) + ")";
    Hand h;
    h.entity = id;
    if (const std::string why = prepare(around, h); !why.empty()) return why;
    world::Transform root;
    if (!root_of(around, id, root, h.size)) return name + " is of no size";
    usize s = side ? *side : 1u;
    if (!side && !h.joints.arm(s)) s = 1 - s;
    if (!h.joints.arm(s)) return name + " has no such arm to reach with";
    h.side = s;
    measure(h);
    measure_reach(h);
    h.reach = h.reach_model * std::fabs(root.scale.y);
    h.seconds = seconds > 0.0f ? std::clamp(seconds, k_least_seconds, k_most_seconds)
                               : std::clamp(1.2f * std::sqrt(std::max(h.size, 1.0f)), k_least_seconds, k_most_seconds);
    h.high = high;
    // (Where put_down lays it when not told: the ground before it.)
    h.to = to_world(root, {place_of(h.rest[h.joints.upper_arm[s]]).x, 0.0f, 0.6f * h.reach_model});
    h.shown = hold_goal(h);
    h.shown.weight = 0.0f;
    begin(h, Stage::lifting);
    const std::string error = around.animation.set_reach(around.scene, around.meshes, id, h.joints, h.shown);
    if (!error.empty()) return error;
    m_hands[id] = std::move(h);
    return {};
}

std::string HandState::take_from_her(const Around& around, world::EntityId id) {
    current(around);
    const std::string name = "entity " + std::to_string(id);
    const auto it = m_hands.find(id);
    if (it == m_hands.end()) return name + " has no hand lifted";
    Hand& h = it->second;
    if (h.carrying || h.taking) return {};
    if (h.stage != Stage::lifting && h.stage != Stage::holding) return name + "'s hand is not lifted";
    h.take_next = true;
    h.take_any = true;
    h.why.clear();
    return {};
}

bool HandState::stands(const Around& around, world::EntityId id, world::Transform& root, float& size) {
    return root_of(around, id, root, size);
}

std::optional<HandState::Reach> HandState::reach_of(const Around& around, world::EntityId id) const {
    world::Transform root;
    float size = 1.0f;
    if (!root_of(around, id, root, size)) return std::nullopt;
    const float scale = std::fabs(root.scale.y);
    const auto sized = [scale](const Hand& h) { return Reach{h.near_model * scale, h.reach_model * scale, h.hand_long * scale}; };
    if (const auto it = m_hands.find(id); it != m_hands.end()) return sized(it->second);
    Hand h;
    h.entity = id;
    if (!prepare(around, h).empty()) return std::nullopt;
    h.side = h.joints.arm(1) ? 1u : 0u;
    if (!h.joints.arm(h.side)) return std::nullopt;
    measure(h);
    measure_reach(h);
    return sized(h);
}

float HandState::short_of_player(const Around& around) {
    return (around.play != nullptr ? around.play->settings().body.radius : 0.3f) + 0.15f;
}

std::string HandState::withdraw(const Around& around, world::EntityId id) {
    current(around);
    const std::string name = "entity " + std::to_string(id);
    const auto it = m_hands.find(id);
    if (it == m_hands.end()) return name + " offers no hand";
    Hand& h = it->second;
    if (h.carrying || h.taking) return name + " holds the player (put_down first)";
    if (h.stage == Stage::withdrawing) return {};
    h.take_next = false;
    h.take_any = false;
    h.withdraw_next = false;
    begin(h, Stage::withdrawing);
    return {};
}

void HandState::update(const Around& around, double seconds) {
    current(around);
    // A load's hands whose characters were not in: tried again, by the clock.
    const auto now = std::chrono::steady_clock::now();
    const double passed = m_waiting.empty() || m_clock == std::chrono::steady_clock::time_point{}
                              ? 0.0
                              : std::min(std::chrono::duration<double>(now - m_clock).count(), 0.25);
    m_clock = now;
    std::erase_if(m_waiting, [&](Waiting& w) {
        w.waited += passed;
        if (w.waited < w.next) return false;
        w.next = w.waited + 0.25;
        return restore_now(around, w.saved) != Restored::later || w.waited >= k_restore_seconds;
    });
    for (auto it = m_hands.begin(); it != m_hands.end();) {
        Hand& h = it->second;
        world::Transform root;
        if (!around.animation.reaches(h.entity) || around.animation.holds_pose(h.entity) ||
            !root_of(around, h.entity, root, h.size)) {
            // Hidden, gone, drawing another file, or fallen: let go where it is.
            let_go(around, h, true);
            it = m_hands.erase(it);
            continue;
        }
        if (!(seconds > 0.0)) { // (the game's time stands still: nothing moves)
            ++it;
            continue;
        }
        const float step = static_cast<float>(seconds) / h.seconds;
        bool gone = false;
        switch (h.stage) {
        case Stage::reaching:
            h.moved = std::min(h.moved + step, 1.0f);
            h.shown = mix(h.from, ground_goal(h, root), smooth(h.moved));
            if (h.moved >= 1.0f) {
                h.stage = Stage::offered;
                h.offered_for = 0.0;
            }
            break;
        case Stage::offered:
            h.shown = ground_goal(h, root);
            // (Not counted while a loaded game's player is yet to be put on it again.)
            if (!h.taking && !h.recarry && !h.restand) h.offered_for += seconds;
            if (h.withdraw_next && !h.carrying && !h.taking &&
                (h.offered_for >= k_let_go_seconds || (h.offered_for >= 0.5 && !on_palm(around, h)))) {
                h.withdraw_next = false;
                begin(h, Stage::withdrawing);
            }
            break;
        case Stage::lifting:
            h.moved = std::min(h.moved + step, 1.0f);
            h.shown = mix(h.from, hold_goal(h), smooth(h.moved));
            if (h.moved >= 1.0f) h.stage = Stage::holding;
            break;
        case Stage::holding:
            h.shown = hold_goal(h);
            break;
        case Stage::lowering:
            h.moved = std::min(h.moved + step, 1.0f);
            h.shown = mix(h.from, ground_goal(h, root), smooth(h.moved));
            if (h.moved >= 1.0f) {
                // Down: whoever rides it stands there, free to step off.
                if (h.carrying && around.play != nullptr && around.play->carrier() == h.palm) around.play->release();
                h.carrying = false;
                h.stage = Stage::offered;
                h.offered_for = 0.0;
            }
            break;
        case Stage::withdrawing: {
            h.moved = std::min(h.moved + step, 1.0f);
            anim::ReachGoal none = h.from;
            none.weight = 0.0f;
            h.shown = mix(h.from, none, smooth(h.moved));
            gone = h.moved >= 1.0f;
            break;
        }
        }
        h.reach = h.reach_model * std::fabs(root.scale.y);
        if (gone || !around.animation.set_reach(around.scene, around.meshes, h.entity, h.joints, h.shown).empty()) {
            let_go(around, h, true);
            it = m_hands.erase(it);
            continue;
        }
        ++it;
    }
}

void HandState::follow(const Around& around, double seconds) {
    sim::PhysicsWorld& world = around.physics.world();
    for (auto& [id, h] : m_hands) {
        const bool wants = h.stage == Stage::offered || h.stage == Stage::lifting || h.stage == Stage::holding ||
                           h.stage == Stage::lowering;
        if (!wants) {
            if (h.palm != sim::k_no_body && world.contains(h.palm)) world.remove(h.palm);
            h.palm = sim::k_no_body;
            h.palm_made = false;
            h.palm_known = false;
            h.in_the_way = false;
            h.carrying = false;
            h.taking = false;
            continue;
        }
        const AnimationState::Animated* a = around.animation.find(id);
        world::Transform root;
        float size = 1.0f;
        if (a == nullptr || !a->posed || a->held_pose || !a->reaching || a->model.size() != h.rest.size() ||
            !root_of(around, id, root, size)) {
            continue;
        }
        // The palm as the pose has it: its fingers' way, its face's, and across it.
        const Vec3 wrist = place_of(a->model[h.joints.hand[h.side]]);
        Vec3 along = h.shown.fingers;
        Vec3 up{0.0f, 1.0f, 0.0f};
        if (h.joints.palm(h.side)) {
            const Vec3 index = place_of(a->model[h.joints.index[h.side]]);
            const Vec3 pinky = place_of(a->model[h.joints.pinky[h.side]]);
            along = (index + pinky) * 0.5f - wrist;
            up = cross(along, pinky - index) * h.joints.palm_sign[h.side];
        }
        const Vec3 z = normalize_or_zero(turned(root, along));
        Vec3 y = normalize_or_zero(turned(root, up));
        const Vec3 x = normalize_or_zero(cross(y, z));
        y = cross(z, x);
        if (!(length_squared(z) > 0.5f) || !(length_squared(x) > 0.5f) || !std::isfinite(x.x + y.y + z.z)) continue;
        const float scale = std::fabs(root.scale.y);
        const Vec3 half{0.5f * h.hand_wide * scale, 0.5f * h.hand_thick * scale, 0.5f * h.hand_long * scale};
        const DVec3 at_wrist = to_world(root, wrist);
        const DVec3 middle = at_wrist + DVec3{static_cast<double>(z.x * half.z), static_cast<double>(z.y * half.z),
                                              static_cast<double>(z.z * half.z)};
        if (!finite(middle)) continue;
        const Quat turn = turn_of(x, y, z);
        h.palm_known = true;
        h.palm_at = middle + DVec3{static_cast<double>(y.x * half.y), static_cast<double>(y.y * half.y),
                                   static_cast<double>(y.z * half.y)};
        h.palm_long = 2.0f * half.z;
        h.palm_wide = 2.0f * half.x;
        PlayState* play = around.play != nullptr && around.play->playing() ? around.play : nullptr;
        std::optional<sim::CharacterState> player;
        if (play != nullptr) player = play->player();
        const bool here = player.has_value();
        const DVec3 feet = here ? player->position : DVec3{};
        const sim::BodyId rides_on = here ? player->carrier : sim::k_no_body;
        const bool made = h.palm != sim::k_no_body && world.contains(h.palm);
        const bool resized = std::fabs(half.z - h.palm_half.z) > k_palm_change * half.z;
        // Not made solid over the player (laid where they stand): once they are clear of it, or
        // lifted onto it. Nor made again, bigger, over one standing beside it: it stays as it was
        // until they are clear.
        h.in_the_way = false;
        if ((!made || resized) && !h.carrying && !h.recarry && !h.restand && here) {
            const DVec3 d = feet - middle;
            const Vec3 local = rotate(conjugate(turn), Vec3{static_cast<float>(d.x), static_cast<float>(d.y), static_cast<float>(d.z)});
            const float r = play->settings().body.radius;
            h.in_the_way = std::fabs(local.x) < half.x + r && std::fabs(local.z) < half.z + r &&
                           local.y > -half.y - play->settings().body.height && local.y < half.y - 0.05f;
        }
        if (!h.in_the_way && (!made || resized)) {
            // (Made again as it grows: a body's shape does not change. Whoever rides it rides the new one,
            // where they stood on it by its new size: its top rises under them.)
            std::optional<DVec3> rides;
            if (made && h.carrying && here && rides_on == h.palm) {
                const auto was = world.state(h.palm);
                if (was && h.palm_half.x > 0.0f && h.palm_half.y > 0.0f && h.palm_half.z > 0.0f) {
                    const DVec3 d = feet - was->position;
                    const Vec3 local = rotate(conjugate(was->rotation),
                                              Vec3{static_cast<float>(d.x), static_cast<float>(d.y), static_cast<float>(d.z)});
                    const Vec3 now = rotate(turn, Vec3{local.x * half.x / h.palm_half.x, local.y * half.y / h.palm_half.y,
                                                       local.z * half.z / h.palm_half.z});
                    rides = middle + DVec3{static_cast<double>(now.x), static_cast<double>(now.y), static_cast<double>(now.z)};
                }
            }
            if (made) world.remove(h.palm);
            sim::BodyDesc desc;
            desc.parts.push_back({sim::BoxShape{half}, {}, {}});
            desc.motion = sim::Motion::kinematic;
            desc.position = middle;
            desc.rotation = turn;
            desc.friction = 0.9f;
            h.palm = world.add(desc);
            h.palm_half = half;
            if (h.carrying) {
                if (rides && play != nullptr) play->put_at(*rides);
                if (play == nullptr || h.palm == sim::k_no_body || !play->carry_on(h.palm, h.entity)) h.carrying = false;
            }
        } else if (made) {
            world.move_kinematic(h.palm, middle, turn);
        } else {
            h.palm = sim::k_no_body;
        }
        h.palm_made = h.palm != sim::k_no_body;
        if (h.stage == Stage::offered) {
            const DVec3 wanted{h.to.x, h.to.y + static_cast<double>(half.y), h.to.z};
            const DVec3 off = at_wrist - wanted;
            h.short_by = static_cast<float>(std::sqrt(off.x * off.x + off.y * off.y + off.z * off.z));
        }
        // Let go of by something else (play stopped, the player travelled, another took them): it holds nobody.
        if (h.carrying && (play == nullptr || play->carrier() != h.palm)) h.carrying = false;
        if (h.carrying && (h.palm_wide < k_room * play->settings().body.radius || h.palm_long < k_room * play->settings().body.radius)) {
            // Shrunk under them: too small to hold them now.
            play->release();
            h.carrying = false;
            h.why = "its hand grew too small to hold the player";
        }
        if (h.recarry || h.restand) {
            // A save's: on its palm again, as they were (riding it, or stood on it free).
            if (play == nullptr) {
                h.recarry = h.restand = false; // (nobody to put there)
            } else if (h.palm_made && !play->waiting_for_ground()) {
                if (play->put_at(h.palm_at) && h.recarry && play->carry_on(h.palm, h.entity)) h.carrying = true;
                h.recarry = h.restand = false;
            }
        }
        if ((h.stage == Stage::offered || (h.take_any && h.stage == Stage::holding)) && h.take_next && !h.taking &&
            !h.carrying) {
            take(around, h);
        }
        if (h.taking) {
            // (Found away from where the lift last put them: they travelled, or were put elsewhere.)
            const DVec3 strayed = feet - h.take_last;
            const bool elsewhere = here && dot(strayed, strayed) > 1.0;
            if (play == nullptr || !here || play->travelling() || elsewhere) {
                h.taking = false;
                h.why = play == nullptr || !here ? "nobody plays (play first)" : "the player went elsewhere";
            } else if (h.taken >= 1.0f && !h.palm_made && h.take_stuck >= 1.0) {
                h.taking = false; // (no body could be made for its palm: they are let down where they are)
                h.why = "its palm could not be made solid (too many bodies)";
            } else if (seconds > 0.0) {
                // Lifted onto the palm: up first, then over (never through its side; over first, then
                // down, onto one below them), each eased at both ends.
                h.taken = std::min(h.taken + static_cast<float>(seconds) / h.take_seconds, 1.0f);
                if (h.taken >= 1.0f && !h.palm_made) h.take_stuck += seconds;
                const float first = smooth(std::min(h.taken / h.take_split, 1.0f));
                const float second = smooth(std::clamp((h.taken - h.take_split) / (1.0f - h.take_split), 0.0f, 1.0f));
                const bool upward = h.palm_at.y >= h.take_from.y;
                const double over = static_cast<double>(upward ? second : first);
                const double rise = static_cast<double>(upward ? first : second);
                h.take_last = {h.take_from.x + (h.palm_at.x - h.take_from.x) * over,
                               h.take_from.y + (h.palm_at.y - h.take_from.y) * rise,
                               h.take_from.z + (h.palm_at.z - h.take_from.z) * over};
                play->put_at(h.take_last);
                // (Its palm, not solid while they stood in its way, is made under them with the next pose.)
                if (h.taken >= 1.0f && h.palm_made) {
                    h.taking = false;
                    if (play->carry_on(h.palm, h.entity)) {
                        h.carrying = true;
                        begin(h, Stage::lifting);
                    } else {
                        h.why = "the player could not be carried";
                    }
                }
            }
        }
    }
}

} // namespace giant::editor
