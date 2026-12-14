#include "ride_state.h"

#include "animation_state.h"
#include "mesh_library.h"
#include "physics_state.h"
#include "pose_math.h"
#include "play_state.h"
#include "walker_state.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <limits>
#include <utility>

namespace giant::editor {

namespace {

Vec3 place_of(const Mat4& m) { return {m.at(0, 3), m.at(1, 3), m.at(2, 3)}; }

float smooth(float t) {
    t = std::clamp(t, 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}

bool finite(const DVec3& p) { return std::isfinite(p.x) && std::isfinite(p.y) && std::isfinite(p.z); }

std::string metres(double v) {
    char text[32];
    std::snprintf(text, sizeof(text), "%.2f", v);
    return text;
}

DVec3 plus(const DVec3& p, const Vec3& v) {
    return p + DVec3{static_cast<double>(v.x), static_cast<double>(v.y), static_cast<double>(v.z)};
}

// The seat's middle in model space: a little in from the shoulder joint, toward her neck, and
// `rise` above it (over the round of her shoulder).
Vec3 seat_middle(const RideState::Ride& r, const std::vector<Mat4>& model, float rise) {
    const Vec3 shoulder = place_of(model[r.joints.upper_arm[r.side]]);
    const Vec3 other = place_of(model[r.joints.upper_arm[1 - r.side]]);
    return shoulder + (other - shoulder) * 0.08f + Vec3{0.0f, rise, 0.0f};
}

// The highest a capsule (`a` to `b`, `radius`) reaches over a level square (`half` to each side
// of `middle`, in x and z); lower than anything (-inf) where it lies beside the square.
float top_over(const Vec3& a, const Vec3& b, float radius, const Vec3& middle, float half) {
    constexpr int k_steps = 16;
    float top = -std::numeric_limits<float>::infinity();
    for (int i = 0; i <= k_steps; ++i) {
        const Vec3 p = a + (b - a) * (static_cast<float>(i) / k_steps);
        const float dx = p.x - std::clamp(p.x, middle.x - half, middle.x + half);
        const float dz = p.z - std::clamp(p.z, middle.z - half, middle.z + half);
        const float d2 = dx * dx + dz * dz;
        if (d2 < radius * radius) top = std::max(top, p.y + std::sqrt(radius * radius - d2));
    }
    return top;
}

// The highest a convex hull (`points`, model space) reaches over a level square (`half` to each side
// of `middle`, in x and z), from its planes facing k_ways ways (a little over it, never under it);
// lower than anything (-inf) where it lies beside the square. Sampled on a grid over the square.
float hull_top_over(const std::vector<Vec3>& points, const Vec3& middle, float half) {
    constexpr usize k_ways = 96;
    constexpr int k_grid = 6;
    std::array<Vec3, k_ways> ways;
    std::array<float, k_ways> reach;
    for (usize d = 0; d < k_ways; ++d) {
        const float y = 1.0f - 2.0f * (static_cast<float>(d) + 0.5f) / static_cast<float>(k_ways);
        const float r = std::sqrt(std::max(0.0f, 1.0f - y * y));
        const float a = 2.39996323f * static_cast<float>(d);
        ways[d] = {r * std::cos(a), y, r * std::sin(a)};
        reach[d] = -std::numeric_limits<float>::infinity();
        for (const Vec3& p : points) reach[d] = std::max(reach[d], dot(p, ways[d]));
    }
    float top = -std::numeric_limits<float>::infinity();
    for (int i = 0; i <= k_grid; ++i) {
        for (int k = 0; k <= k_grid; ++k) {
            const float x = middle.x + half * (2.0f * static_cast<float>(i) / k_grid - 1.0f);
            const float z = middle.z + half * (2.0f * static_cast<float>(k) / k_grid - 1.0f);
            float hi = std::numeric_limits<float>::infinity();
            float lo = -std::numeric_limits<float>::infinity();
            bool beside = false;
            for (usize d = 0; d < k_ways && !beside; ++d) {
                const float rest = reach[d] - ways[d].x * x - ways[d].z * z;
                if (ways[d].y > 1e-3f) hi = std::min(hi, rest / ways[d].y);
                else if (ways[d].y < -1e-3f) lo = std::max(lo, rest / ways[d].y);
                else beside = rest < 0.0f;
            }
            if (!beside && lo <= hi && std::isfinite(hi)) top = std::max(top, hi);
        }
    }
    return top;
}

// The seat over a shoulder as a pose has it: its middle (world), how it is turned (level: about
// +y only) and half its sizes. False: no place.
bool seat_of(const RideState::Ride& r, const std::vector<Mat4>& model, const world::Transform& root, DVec3& middle,
             Quat& turn, Vec3& half) {
    const Vec3 at = seat_middle(r, model, r.rise);
    const Vec3 offset = rotate(root.rotation, Vec3{at.x * root.scale.x, at.y * root.scale.y, at.z * root.scale.z});
    middle = plus(root.position, offset);
    const Vec3 ahead = rotate(root.rotation, Vec3{0.0f, 0.0f, 1.0f});
    const float yaw = std::atan2(ahead.x, ahead.z);
    turn = Quat{0.0f, std::sin(0.5f * yaw), 0.0f, std::cos(0.5f * yaw)};
    const float scale = std::fabs(root.scale.y);
    const float wide = 0.45f * r.upper_arm * scale;
    half = {wide, 0.15f * wide, wide};
    return finite(middle) && std::isfinite(yaw) && wide > 0.0f;
}

} // namespace

const char* RideState::to_string(Stage stage) {
    switch (stage) {
    case Stage::handing: return "handing";
    case Stage::mounting: return "mounting";
    case Stage::riding: return "riding";
    case Stage::leaving: return "leaving";
    }
    return "riding";
}

std::string RideState::prepare(const Around& around, Ride& to) const {
    const HandState::Around& a = around.hands_around;
    const std::string name = "entity " + std::to_string(to.entity);
    const auto file = AnimationState::skinned_of(a.scene, a.meshes, to.entity);
    if (file == nullptr) return name + " does not draw a skinned mesh (or is hidden, or its file is not read yet)";
    const anim::Skeleton& skeleton = file->skeleton;
    if (skeleton.size() == 0 || !anim::validate(skeleton).empty()) return name + "'s skeleton cannot be posed";
    to.file = file;
    to.joints = anim::find_reach_joints(skeleton);
    if (to.joints.upper_arm[0] == anim::k_no_reach_joint || to.joints.upper_arm[1] == anim::k_no_reach_joint ||
        to.joints.forearm[to.side] == anim::k_no_reach_joint) {
        return name + " has no shoulders to ride on (its file's joints are not named as Mixamo's, Unreal's or Character "
                      "Creator's are)";
    }
    to.rest.resize(skeleton.size());
    anim::model_matrices(skeleton, skeleton.rest, to.rest);
    to.upper_arm = length(place_of(to.rest[to.joints.forearm[to.side]]) - place_of(to.rest[to.joints.upper_arm[to.side]]));
    if (!(to.upper_arm > 1e-5f)) return name + " has no shoulders to ride on";
    // The seat clear of the flesh under it: over the top of every bone capsule (or hull) that rises from
    // below her shoulder joint to under the seat, as they stand at rest (her upper arm's, her
    // collar's, and her chest's: a Character Creator rig's shoulder is skinned to a twist bone
    // of the arm, and its chest is one ball that rises over the round of the shoulder). Her own
    // upper arm's and the joint it hangs from (her collar) count however they lie. One above the
    // joint, and her neck and head and what hangs from them (a neck based low, beside the seat,
    // would lift it), stand beside the seat, not under it.
    const u32 arm = to.joints.upper_arm[to.side];
    const i32 collar = skeleton.parents[arm];
    const float joint_y = place_of(to.rest[arm]).y;
    const Vec3 middle = seat_middle(to, to.rest, 0.0f);
    const float wide = 0.45f * to.upper_arm;
    const auto by_neck = [&skeleton](u32 joint) {
        for (i32 j = static_cast<i32>(joint); j >= 0; j = skeleton.parents[static_cast<usize>(j)]) {
            std::string lower = skeleton.names[static_cast<usize>(j)];
            for (char& ch : lower) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
            if (lower.find("neck") != std::string::npos || lower.find("head") != std::string::npos) return true;
        }
        return false;
    };
    // (With no hull under it, at least a little over the joint: a capsule is thinner than the flesh.)
    float top = -std::numeric_limits<float>::infinity();
    bool hull_under = false;
    // (Where a bone's body is its hull (LimbState), the hull's top over the square, not its capsule's.)
    const auto hulled = [&file, &skeleton](u32 joint) {
        return std::any_of(file->hulls.begin(), file->hulls.end(), [&](const anim::BoneHull& h) { return !h.subtree && anim::stands_for(skeleton, h, joint); });
    };
    std::vector<Vec3> posed;
    for (const anim::BoneHull& h : file->hulls) {
        if (h.subtree || h.joint >= to.rest.size()) continue;
        const bool own = h.joint == arm || static_cast<i32>(h.joint) == collar;
        float low = std::numeric_limits<float>::infinity();
        Vec3 lo{std::numeric_limits<float>::infinity(), 0.0f, std::numeric_limits<float>::infinity()};
        Vec3 hi = -lo;
        posed.clear();
        for (const Vec3& p : h.points) {
            posed.push_back(pose::apply(to.rest[h.joint], p));
            low = std::min(low, posed.back().y);
            lo = {std::min(lo.x, posed.back().x), 0.0f, std::min(lo.z, posed.back().z)};
            hi = {std::max(hi.x, posed.back().x), 0.0f, std::max(hi.z, posed.back().z)};
        }
        // (Beside the seat, or not under the square at all: nothing to measure.)
        if (!own && (low > joint_y || by_neck(h.joint))) continue;
        if (hi.x < middle.x - wide || lo.x > middle.x + wide || hi.z < middle.z - wide || lo.z > middle.z + wide) continue;
        const float over = hull_top_over(posed, middle, wide);
        top = std::max(top, over);
        hull_under = hull_under || over > joint_y;
    }
    if (!hull_under) top = std::max(top, joint_y + 0.3f * to.upper_arm);
    for (const anim::BoneCapsule& c : file->capsules) {
        if (c.joint >= to.rest.size() || hulled(c.joint)) continue;
        const Vec3 ea = pose::apply(to.rest[c.joint], c.a), eb = pose::apply(to.rest[c.joint], c.b);
        const bool own = c.joint == arm || static_cast<i32>(c.joint) == collar;
        if (!own && (std::min(ea.y, eb.y) > joint_y || by_neck(c.joint))) continue;
        top = std::max(top, top_over(ea, eb, c.radius * pose::stretch(to.rest[c.joint]), middle, wide));
    }
    to.rise = std::min(top - joint_y, 1.5f * to.upper_arm) + 0.15f * wide;
    return {};
}

void RideState::end(const Around& around, bool release) {
    if (!m_ride) return;
    const HandState::Around& a = around.hands_around;
    Ride& r = *m_ride;
    if (r.steered && around.walkers != nullptr) static_cast<void>(around.walkers->halt(r.entity));
    // (A hand lifted for the ride, left empty: taken back, not left out for good.)
    if (r.raised_hand && a.physics.simulating() && a.scene.identity() == m_scene && a.physics.runs() == m_run) {
        const HandState::Hand* hand = around.hands.find(r.entity);
        if (hand != nullptr && !hand->carrying && !hand->taking &&
            (hand->stage == HandState::Stage::lifting || hand->stage == HandState::Stage::holding)) {
            static_cast<void>(around.hands.withdraw(a, r.entity));
        }
    }
    if (r.seat != sim::k_no_body) {
        if (release && a.play != nullptr && a.play->carrier() == r.seat) a.play->release();
        if (a.physics.world().clears() == m_clears && a.physics.world().contains(r.seat)) {
            a.physics.clear_stand_in(r.seat);
            a.physics.world().remove(r.seat);
        }
    }
    m_ride.reset();
}

void RideState::current(const Around& around) {
    const HandState::Around& a = around.hands_around;
    const u64 clears = a.physics.world().clears();
    if (clears != m_clears) {
        if (m_ride) { // (the world made afresh: its body's id is stale)
            m_ride->seat = sim::k_no_body;
            m_ride->seat_made = false;
        }
        m_clears = clears;
    }
    if (a.physics.simulating() && a.scene.identity() == m_scene && a.physics.runs() == m_run) return;
    end(around, true);
    m_scene = a.scene.identity();
    m_run = a.physics.runs();
}

void RideState::clear(const Around& around) { end(around, true); }

void RideState::begin_lift(Ride& r, const DVec3& from) {
    r.stage = Stage::mounting;
    r.lifted = 0.0f;
    r.lift_from = from;
    r.lift_last = from;
    r.stuck = 0.0;
    // (Its length is known with the seat: worked out at the first step of it.)
    r.lift_seconds = 0.0f;
}

std::string RideState::ride(const Around& around, world::EntityId id, std::optional<usize> side, bool steer) {
    current(around);
    const HandState::Around& a = around.hands_around;
    const std::string name = "entity " + std::to_string(id);
    if (!a.physics.simulating()) return "not simulating (simulate on first): a seat is moved with the physics";
    if (side && *side > 1) return "`shoulder` is left or right";
    if (a.play == nullptr || !a.play->playing()) return "nobody plays (play first)";
    const auto p = a.play->player();
    if (!p || a.play->waiting_for_ground()) return "the player is not put down yet";
    if (a.scene.find(id) == nullptr) return "no " + name;
    if (a.animation.holds_pose(id)) return name + " is held in a pose (a ragdoll): nobody rides it";
    if (m_ride && m_ride->entity != id) return "the player rides entity " + std::to_string(m_ride->entity) + " (dismount first)";
    if (m_ride) {
        if (side && m_ride->side != *side) return "the player is on its other shoulder (dismount first)";
        if (m_ride->stage == Stage::leaving) return "the player is getting off (ride once they are)";
        m_ride->steer = steer;
        return {};
    }
    const HandState::Hand* hand = around.hands.find(id);
    const bool held = hand != nullptr && hand->carrying && p->carrier == hand->palm;
    const bool on_her = !held && p->carrier == sim::k_no_body && p->on_ground && p->ground != sim::k_no_body &&
                        (a.physics.entity_of(p->ground) == id || (hand != nullptr && p->ground == hand->palm));
    if (!held && !on_her) {
        if (p->carrier != sim::k_no_body) return "the player is carried by something else (let go there first)";
        return "the player is not on " + name + " (pick_up first, or climb onto it)";
    }
    Ride r;
    r.entity = id;
    r.side = side ? *side : (held ? hand->side : 1u);
    r.steer = steer;
    if (const std::string why = prepare(around, r); !why.empty()) return why;
    world::Transform root;
    if (!HandState::stands(a, id, root, r.size)) return name + " is of no size";
    if (!side && !held) {
        // Stood on her: the shoulder nearer them (never lifted across past her head).
        const AnimationState::Animated* animated = a.animation.find(id);
        const std::vector<Mat4>& model =
            animated != nullptr && animated->posed && animated->model.size() == r.rest.size() ? animated->model : r.rest;
        double nearest = 0.0;
        for (usize s = 0; s < 2; ++s) {
            const Vec3 at = place_of(model[r.joints.upper_arm[s]]);
            const DVec3 d = plus(root.position, rotate(root.rotation, Vec3{at.x * root.scale.x, at.y * root.scale.y, at.z * root.scale.z})) -
                            p->position;
            if (s == 0 || dot(d, d) < nearest) {
                nearest = dot(d, d);
                r.side = s;
            }
        }
        if (const std::string why = prepare(around, r); !why.empty()) return why;
    }
    const float wide = 0.45f * r.upper_arm * std::fabs(root.scale.y);
    const float needs = k_room * a.play->settings().body.radius;
    if (wide < needs) {
        return "its shoulder is too narrow to ride (" + metres(static_cast<double>(2.0f * wide)) + " m across; it takes " +
               metres(static_cast<double>(2.0f * needs)) + " m: about " +
               metres(static_cast<double>(needs / std::max(wide, 1e-5f) * r.size)) + " times the scene's size)";
    }
    if (held) {
        // Her hand brings them by her shoulder first.
        if (const std::string why = around.hands.hold(a, id, true, std::nullopt, 0.0f); !why.empty()) return why;
        r.stage = Stage::handing;
        r.raised_hand = true;
    } else {
        begin_lift(r, p->position);
    }
    m_ride = std::move(r);
    return {};
}

std::string RideState::dismount(const Around& around, bool to_hand) {
    current(around);
    if (!m_ride) return "nobody rides";
    Ride& r = *m_ride;
    const HandState::Around& a = around.hands_around;
    if (!to_hand) {
        // (In her hand, or being taken into it: the hand has them, not the shoulder.)
        const HandState::Hand* hand = around.hands.find(r.entity);
        if (r.stage == Stage::handing || (hand != nullptr && (hand->taking || hand->carrying))) {
            return "its hand has the player (put_down lets them down)";
        }
        end(around, true);
        return {};
    }
    if (r.stage == Stage::leaving) return {};
    if (r.stage != Stage::riding) return "the player is still getting on (dismount once they ride)";
    if (const std::string why = around.hands.hold(a, r.entity, true, std::nullopt, 0.0f); !why.empty()) return why;
    r.raised_hand = true;
    if (r.steered && around.walkers != nullptr) static_cast<void>(around.walkers->halt(r.entity));
    r.steered = false;
    r.stage = Stage::leaving;
    r.asked_hand = false;
    r.why.clear();
    return {};
}

bool RideState::set_steer(bool steer) {
    if (!m_ride) return false;
    m_ride->steer = steer;
    return true;
}

std::optional<RideState::Saved> RideState::saved() const {
    // (One whose hand still brings them is in that hand: the hands keep it. One being lifted across is on.)
    if (!m_ride || m_ride->stage == Stage::leaving || m_ride->stage == Stage::handing) return std::nullopt;
    return Saved{m_ride->entity, m_ride->side, m_ride->steer};
}

bool RideState::restore(const Around& around, const Saved& from) {
    current(around);
    const HandState::Around& a = around.hands_around;
    if (!a.physics.simulating() || from.entity == 0 || from.side > 1) return false;
    end(around, true);
    Ride r;
    r.entity = from.entity;
    r.side = from.side;
    r.steer = from.steer;
    r.stage = Stage::riding;
    r.restoring = true;
    m_ride = std::move(r);
    m_waited = 0.0;
    m_clock = std::chrono::steady_clock::now();
    return true;
}

void RideState::update(const Around& around, double seconds) {
    current(around);
    if (!m_ride) return;
    const HandState::Around& a = around.hands_around;
    Ride& r = *m_ride;
    sim::PhysicsWorld& world = a.physics.world();
    PlayState* play = a.play != nullptr && a.play->playing() ? a.play : nullptr;
    if (r.restoring) {
        // A save's: waited for until its character is in and posed, by the clock (a load may stand
        // the game's time still).
        const auto now = std::chrono::steady_clock::now();
        m_waited += std::min(std::chrono::duration<double>(now - m_clock).count(), 0.25);
        m_clock = now;
        if (r.file == nullptr && !prepare(around, r).empty()) {
            if (m_waited >= k_restore_seconds) end(around, false);
            return;
        }
    }
    // (One with no clip of its own is not posed by the animation: it stands as its file has it.)
    const AnimationState::Animated* animated = a.animation.find(r.entity);
    world::Transform root;
    const bool there = AnimationState::skinned_of(a.scene, a.meshes, r.entity).get() == r.file.get() &&
                       !(animated != nullptr && animated->held_pose) && HandState::stands(a, r.entity, root, r.size);
    if (!there) {
        if (r.restoring) {
            if (m_waited >= k_restore_seconds) end(around, false);
            return;
        }
        // Hidden, gone, drawing another file, or fallen: let go where they are.
        end(around, true);
        return;
    }
    const bool posed = animated != nullptr && animated->posed && animated->model.size() == r.rest.size();
    const std::vector<Mat4>& model = posed ? animated->model : r.rest;
    DVec3 middle{};
    Quat turn{};
    Vec3 half{};
    if (!seat_of(r, model, root, middle, turn, half)) return;
    r.seat_known = true;
    r.seat_at = {middle.x, middle.y + static_cast<double>(half.y), middle.z};
    r.seat_wide = 2.0f * half.x;
    const std::optional<sim::CharacterState> played = play != nullptr ? play->player() : std::nullopt;
    const bool here = played.has_value();
    const sim::CharacterState who = played.value_or(sim::CharacterState{});
    const sim::CharacterState* player = &who;
    const bool made = r.seat != sim::k_no_body && world.contains(r.seat);
    const bool resized = std::fabs(half.x - r.seat_half.x) > k_seat_change * half.x;
    if (!made || resized) {
        // (Made again as she grows: a body's shape does not change. Who rides it rides the new one,
        // where they stood on it by its new size.)
        const bool rode = made && here && player->carrier == r.seat;
        std::optional<DVec3> stood;
        if (rode && r.seat_half.x > 0.0f) {
            if (const auto was = world.state(r.seat)) {
                const DVec3 d = player->position - was->position;
                const Vec3 local = rotate(conjugate(was->rotation),
                                          Vec3{static_cast<float>(d.x), static_cast<float>(d.y), static_cast<float>(d.z)});
                const float by = half.x / r.seat_half.x;
                stood = plus(middle, rotate(turn, local * by));
            }
        }
        sim::BodyDesc desc;
        desc.parts.push_back({sim::BoxShape{half}, {}, {}});
        desc.motion = sim::Motion::kinematic;
        desc.position = middle;
        desc.rotation = turn;
        desc.friction = 0.9f;
        const sim::BodyId seat = world.add(desc);
        if (seat != sim::k_no_body) {
            a.physics.set_stand_in(seat, r.entity);
            if (rode && play != nullptr) {
                if (stood) play->put_at(*stood);
                static_cast<void>(play->carry_on(seat));
            }
            if (made) {
                a.physics.clear_stand_in(r.seat);
                world.remove(r.seat);
            }
            r.seat = seat;
            r.seat_half = half;
        } else if (!made) {
            r.seat = sim::k_no_body;
        } else {
            world.move_kinematic(r.seat, middle, turn); // (none could be made at its new size: the old one follows on)
        }
    } else {
        world.move_kinematic(r.seat, middle, turn);
    }
    r.seat_made = r.seat != sim::k_no_body;
    if (r.restoring) {
        if (play == nullptr) {
            end(around, false); // (nobody to put there)
            return;
        }
        if (!r.seat_made || play->waiting_for_ground()) {
            if (m_waited >= k_restore_seconds) end(around, false);
            return;
        }
        r.restoring = false;
        if (!play->put_at(r.seat_at) || !play->carry_on(r.seat)) {
            end(around, true);
            return;
        }
    }
    if (play == nullptr || !here) {
        end(around, true); // (play stopped)
        return;
    }
    const float radius = play->settings().body.radius;
    const HandState::Hand* hand = around.hands.find(r.entity);
    switch (r.stage) {
    case Stage::handing:
        if (hand == nullptr || !hand->carrying) {
            end(around, false); // (her hand let them go: nothing to set on her shoulder)
            return;
        }
        if (hand->stage == HandState::Stage::holding && hand->high) {
            play->release();
            begin_lift(r, player->position);
        }
        break;
    case Stage::mounting: {
        const DVec3 strayed = player->position - r.lift_last;
        // (Found away from where the lift last put them: they travelled, or were put elsewhere.)
        const double leeway = std::max(1.0, 0.25 * static_cast<double>(r.seat_wide));
        if (play->travelling() || dot(strayed, strayed) > leeway * leeway ||
            (player->carrier != sim::k_no_body && r.lifted > 0.0f)) {
            if (r.seat_made && player->on_ground && player->ground == r.seat && player->carrier == sim::k_no_body &&
                play->carry_on(r.seat)) {
                // On it already (the seat was made under where they stood on her shoulder, and stood them on it).
                r.stage = Stage::riding;
                if (hand != nullptr && !hand->carrying && !hand->taking) static_cast<void>(around.hands.withdraw(a, r.entity));
            r.raised_hand = false;
                break;
            }
            end(around, false); // (they went elsewhere, or something else took them)
            return;
        }
        if (r.seat_wide < 2.0f * k_room * radius || (r.lifted >= 1.0f && !r.seat_made && r.stuck >= 1.0)) {
            end(around, false); // (she shrank meanwhile, or no body could be made: let down where they are)
            return;
        }
        if (!(seconds > 0.0)) break;
        if (!(r.lift_seconds > 0.0f)) {
            const double over = std::hypot(r.seat_at.x - r.lift_from.x, r.seat_at.z - r.lift_from.z);
            const double rise = std::fabs(r.seat_at.y - r.lift_from.y);
            const double way = over + rise;
            // (The first leg's share of the time: the rise going up, the way across going down.)
            const double first_way = r.seat_at.y >= r.lift_from.y ? rise : over;
            r.lift_split = way > 1e-6 ? std::clamp(static_cast<float>(first_way / way), 0.1f, 0.9f) : 0.5f;
            // (Each leg eased at both ends is at its fastest one and a half times its mean speed:
            // the whole takes what keeps the faster leg at k_lift_speed there, however far it is.)
            const double first_leg = (r.seat_at.y >= r.lift_from.y ? rise : over) / static_cast<double>(r.lift_split);
            const double second_leg = (r.seat_at.y >= r.lift_from.y ? over : rise) / static_cast<double>(1.0f - r.lift_split);
            r.lift_seconds = std::max(static_cast<float>(1.5 * std::max(first_leg, second_leg)) / k_lift_speed, k_least_lift_seconds);
        }
        r.lifted = std::min(r.lifted + static_cast<float>(seconds) / r.lift_seconds, 1.0f);
        if (r.lifted >= 1.0f && !r.seat_made) r.stuck += seconds;
        // Up first, then over (over first, then down, onto one below them), each eased at both ends.
        const float first = smooth(std::min(r.lifted / r.lift_split, 1.0f));
        const float second = smooth(std::clamp((r.lifted - r.lift_split) / (1.0f - r.lift_split), 0.0f, 1.0f));
        const bool upward = r.seat_at.y >= r.lift_from.y;
        const double over = static_cast<double>(upward ? second : first);
        const double rise = static_cast<double>(upward ? first : second);
        r.lift_last = {r.lift_from.x + (r.seat_at.x - r.lift_from.x) * over, r.lift_from.y + (r.seat_at.y - r.lift_from.y) * rise,
                       r.lift_from.z + (r.seat_at.z - r.lift_from.z) * over};
        play->put_at(r.lift_last);
        if (r.lifted >= 1.0f && r.seat_made) {
            if (!play->carry_on(r.seat)) {
                end(around, false);
                return;
            }
            r.stage = Stage::riding;
            // (Her hand, if it brought them, goes back.)
            if (hand != nullptr && !hand->carrying && !hand->taking) static_cast<void>(around.hands.withdraw(a, r.entity));
            r.raised_hand = false;
        }
        break;
    }
    case Stage::riding:
        if (play->carrier() != r.seat) { // (as it is now: the seat may just have been made again)
            end(around, false); // (let go of by something else: they travelled, another took them)
            return;
        }
        if (r.seat_wide < 2.0f * k_room * radius) {
            end(around, true); // (shrunk under them: too narrow to ride now)
            return;
        }
        break;
    case Stage::leaving: {
        if (hand != nullptr && hand->carrying) {
            // Her hand has them: held before her chest, as pick_up leaves them.
            static_cast<void>(around.hands.hold(a, r.entity, false, std::nullopt, 0.0f));
            r.raised_hand = false;
            end(around, false);
            return;
        }
        const DVec3 off = player->position - r.seat_at;
        const double reach = static_cast<double>(r.seat_wide);
        const bool on_seat = play->carrier() == r.seat || (dot(off, off) < reach * reach && !play->travelling());
        if (!r.asked_hand && !on_seat) {
            end(around, false); // (they went elsewhere meanwhile: nobody to take)
            return;
        }
        const bool lifted = hand != nullptr && hand->high &&
                            (hand->stage == HandState::Stage::lifting || hand->stage == HandState::Stage::holding);
        if (!r.asked_hand && !lifted) {
            // Her hand went, or was sent elsewhere (it could not be lifted, it was offered again): they ride on.
            r.stage = Stage::riding;
            r.raised_hand = false;
            r.why = "its hand did not come for the player";
            if (play->carrier() != r.seat) static_cast<void>(play->carry_on(r.seat));
        } else if (!r.asked_hand) {
            if (hand->stage == HandState::Stage::holding) {
                play->release();
                r.why = around.hands.take_from_her(a, r.entity);
                r.asked_hand = r.why.empty();
                if (!r.asked_hand) {
                    r.stage = Stage::riding;
                    static_cast<void>(play->carry_on(r.seat));
                }
            }
        } else if (hand == nullptr || (!hand->taking && !hand->take_next)) {
            // It did not take them (too small a hand, or they went elsewhere as it did).
            const std::string why = hand != nullptr ? hand->why : std::string("its hand let go");
            if (!on_seat && dot(off, off) > 4.0 * reach * reach) {
                end(around, false); // (gone: the hand goes back)
                return;
            }
            r.stage = Stage::riding;
            r.asked_hand = false;
            r.why = why;
            static_cast<void>(play->put_at(r.seat_at));
            static_cast<void>(play->carry_on(r.seat));
            if (hand != nullptr) static_cast<void>(around.hands.withdraw(a, r.entity));
            r.raised_hand = false;
        }
        break;
    }
    }
    // Steered by who rides: walked on toward where they look, again and again; let go of, she stops.
    if (r.stage == Stage::riding && around.walkers != nullptr && seconds > 0.0) {
        const PlayerInput& in = play->input();
        const float push = std::hypot(in.forward, in.right);
        const bool taken = ordered && ordered(r.entity);
        const bool walks = r.steer && push > 0.2f && !taken;
        if (taken) {
            r.steered = false; // (an order walks her now: it is not stopped for the keys let go)
            r.steer_wait = 0.0;
        } else if (walks) {
            r.steer_wait -= seconds;
            if (r.steer_wait <= 0.0) {
                r.steer_wait = k_steer_seconds;
                const float yaw = play->yaw() * 3.14159265f / 180.0f;
                const Vec3 forward{-std::sin(yaw), 0.0f, -std::cos(yaw)};
                const Vec3 right{std::cos(yaw), 0.0f, -std::sin(yaw)};
                const Vec3 way = normalize_or_zero(forward * in.forward + right * in.right);
                const DVec3 feet = around.walkers->feet_of(a.scene, r.entity).value_or(root.position);
                const float ahead = std::max(6.0f, 8.0f * around.walkers->radius(a.scene, r.entity));
                DVec3 to = plus(feet, way * ahead);
                // (The ground there, if any stands under it: a way is looked for to a place on it.)
                const double up = std::max(2.0, static_cast<double>(ahead));
                sim::PhysicsWorld::RayFilter filter;
                filter.fixed_only = true;
                if (const auto hit = world.raycast({to.x, to.y + up, to.z}, {0.0f, -1.0f, 0.0f}, 2.0 * up, filter)) to = hit->point;
                r.why = around.walkers->head_for(a.scene, r.entity, to, in.sprint ? 4.0f : 1.4f);
                r.steered = r.why.empty();
            }
        } else if (r.steered) {
            static_cast<void>(around.walkers->halt(r.entity));
            r.steered = false;
            r.steer_wait = 0.0;
        }
    }
}

} // namespace giant::editor
