#include "follower_state.h"

#include "physics_state.h"
#include "walker_state.h"

#include <algorithm>
#include <cmath>
#include <optional>

namespace giant::editor {

namespace {

constexpr double k_slack = 0.35;      // further than where it stands off by this share: it walks again
constexpr double k_goal = 0.85;       // it is sent this share of where it stands off from its leader
constexpr double k_moved_share = 0.2; // its leader moved this share of what is left to walk: the way looked for again
constexpr double k_moved_least = 0.5; // metres, at least
constexpr double k_retry = 2.0;       // seconds before one that lost its way looks again
constexpr double k_close = 0.6;       // its leader nearer than this share of where it stands off: it backs off
constexpr double k_backed = 0.8;      // and has backed off at this share
constexpr double k_make = 1.0;        // seconds between tries at making a walker for one that has none
constexpr float k_turn = 2.5f;        // radians a second a person turns to face its leader (a giant by its tempo slower)
constexpr float k_pi = 3.14159265f;

float number(float v, float low, float high, float otherwise) {
    return std::isfinite(v) ? std::clamp(v, low, high) : otherwise;
}

} // namespace

FollowerState::Settings FollowerState::within(const Settings& settings) {
    const Settings d;
    Settings s;
    s.distance = number(settings.distance, 0.25f, 100.0f, d.distance);
    s.speed = number(settings.speed, 0.1f, 20.0f, d.speed);
    s.run_speed = std::max(number(settings.run_speed, 0.1f, 20.0f, d.run_speed), s.speed);
    s.run_from = number(settings.run_from, 1.0f, 100.0f, d.run_from);
    s.back_off = settings.back_off;
    return s;
}

const char* FollowerState::to_string(State state) {
    switch (state) {
    case State::waiting: return "waiting";
    case State::beside: return "beside";
    case State::walking: return "walking";
    case State::lost: return "lost";
    }
    return "waiting";
}

void FollowerState::current(const world::Scene& scene, const PhysicsState& physics) {
    if (physics.simulating() && scene.identity() == m_scene && physics.runs() == m_run) return;
    clear();
    m_scene = scene.identity();
    m_run = physics.runs();
}

std::string FollowerState::follow(const world::Scene& scene, const PhysicsState& physics, world::EntityId id,
                                  world::EntityId leader, const Settings& settings) {
    if (!physics.simulating()) return "not simulating (simulate on first): followers walk with the physics";
    const world::Entity* e = scene.find(id);
    if (e == nullptr) return "no entity " + std::to_string(id);
    if (e->shape == world::Shape::decal || world::hangs(e->shape)) return "a decal, cloth or rope cannot follow";
    if (e->body != world::BodyKind::none) {
        return "entity " + std::to_string(id) + " has a body (set body \"none\" first: it walks as a character)";
    }
    if (leader == id) return "it cannot follow itself";
    if (leader != 0 && scene.find(leader) == nullptr) return "no entity " + std::to_string(leader) + " to follow";
    // (Two that follow each other would each stand off from the other: allowed, they stand.)
    if (!restore(scene, physics, id, leader, settings)) return "too many followers (" + std::to_string(k_max_followers) + ")";
    return {};
}

bool FollowerState::restore(const world::Scene& scene, const PhysicsState& physics, world::EntityId id,
                            world::EntityId leader, const Settings& settings) {
    if (id == 0 || id == leader || !physics.simulating()) return false;
    current(scene, physics);
    for (Follower& f : m_followers) {
        if (f.entity != id) continue;
        f.leader = leader;
        f.settings = within(settings);
        f.since_plan = 1.0e9;
        f.sent = false;
        return true;
    }
    if (m_followers.size() >= k_max_followers) {
        // (One whose entity is gone makes room.)
        const auto gone = std::find_if(m_followers.begin(), m_followers.end(),
                                       [&scene](const Follower& o) { return scene.find(o.entity) == nullptr; });
        if (gone == m_followers.end() || scene.find(id) == nullptr) return false;
        m_followers.erase(gone);
    }
    Follower f;
    f.entity = id;
    f.leader = leader;
    f.settings = within(settings);
    m_followers.push_back(std::move(f));
    return true;
}

bool FollowerState::stop(world::EntityId id) {
    const auto it = std::find_if(m_followers.begin(), m_followers.end(), [id](const Follower& f) { return f.entity == id; });
    if (it == m_followers.end()) return false;
    m_followers.erase(it);
    return true;
}

void FollowerState::clear() {
    m_followers.clear();
    m_first = 0;
    m_tokens = k_plans_at_once;
}

const FollowerState::Follower* FollowerState::find(world::EntityId id) const {
    for (const Follower& f : m_followers) {
        if (f.entity == id) return &f;
    }
    return nullptr;
}

void FollowerState::update(const world::Scene& scene, const PhysicsState& physics, WalkerState& walkers,
                           const Leader* player, double seconds) {
    current(scene, physics);
    if (m_followers.empty() || !physics.simulating() || !(seconds > 0.0)) return;
    // Ways that may be asked for: so many a second of the game's time, whatever the frame rate.
    m_tokens = std::min(m_tokens + seconds * k_plans_per_second, k_plans_at_once);
    const bool ours = walkers.current(scene);
    const usize count = m_followers.size();
    bool refused = false;
    usize next_first = (m_first + 1) % count;
    for (usize k = 0; k < count; ++k) {
        const usize index = (m_first + k) % count;
        Follower& f = m_followers[index];
        f.since_plan = std::min(f.since_plan + seconds, 1.0e9);
        f.since_made = std::min(f.since_made + seconds, 1.0e9);
        const auto wait = [&f](const char* why) {
            f.state = State::waiting;
            f.sent = false;
            f.running = false;
            f.backing = false;
            if (f.why != why) f.why = why;
        };
        // A way may be asked for (else its turn comes first in the next frame).
        const auto may_plan = [&] {
            if (m_tokens >= 1.0) {
                m_tokens -= 1.0;
                ++m_plans;
                ++f.plans;
                return true;
            }
            if (!refused) next_first = index;
            refused = true;
            return false;
        };
        const world::Entity* e = scene.find(f.entity);
        if (e == nullptr) {
            wait("its entity is not in");
            continue;
        }
        // (What a walker is let go for: none is made for it meanwhile.)
        if (!e->visible || e->body != world::BodyKind::none) {
            wait(!e->visible ? "it is hidden" : "it has a body");
            continue;
        }
        // Where its leader stands.
        DVec3 lead{};
        float lead_radius = 0.0f;
        if (f.leader == 0) {
            if (player == nullptr) {
                wait("nobody plays");
                continue;
            }
            lead = player->feet;
            lead_radius = player->radius;
        } else {
            const WalkerState::Walker* lw = ours ? walkers.find(f.leader) : nullptr;
            const world::Entity* le = scene.find(f.leader);
            if (le == nullptr) {
                wait("its leader is not in");
                continue;
            }
            const std::optional<DVec3> at = lw != nullptr ? std::optional<DVec3>(lw->feet) : walkers.feet_of(scene, f.leader);
            if (!at) {
                wait("its leader is not in");
                continue;
            }
            lead = *at;
            lead_radius = lw != nullptr ? lw->radius() : walkers.radius(scene, f.leader);
        }
        if (busy && busy(f.entity)) {
            wait("it cannot walk now");
            continue;
        }
        const WalkerState::Walker* w = ours ? walkers.find(f.entity) : nullptr;
        if (w == nullptr) {
            // No walker yet (or it was let go): made standing where it is, so that it is a
            // character there and can turn (the way to where it stands is let go at once), once the
            // ground under it is in; tried again only now and then when it cannot be.
            const std::optional<DVec3> at = walkers.feet_of(scene, f.entity);
            if (at && physics.bodies().ground_waiting(scene.terrain, *at)) {
                wait("the ground under it is not in");
                continue;
            }
            if (f.since_made < k_make) {
                wait("it cannot walk");
                continue;
            }
            f.since_made = 0.0;
            if (!at || !walkers.walk_to(scene, f.entity, *at, f.settings.speed).empty() || !walkers.halt(f.entity)) {
                wait("it cannot walk");
                continue;
            }
            f.since_made = 1.0e9; // (made: one let go later is made again at once)
            w = walkers.find(f.entity);
            f.sent = false;
            f.missed = w->missed;
        }
        const DVec3 feet = w->feet;
        const double stand = static_cast<double>(w->radius() + lead_radius + f.settings.distance * w->size);
        double dx = feet.x - lead.x, dz = feet.z - lead.z;
        double apart = std::hypot(dx, dz);
        f.apart = apart;
        f.stand = stand;
        if (!(apart > 1e-3)) { // (on the very spot: away along the way it faces, backwards)
            dx = -static_cast<double>(std::sin(w->yaw));
            dz = -static_cast<double>(std::cos(w->yaw));
            apart = 1.0;
        }
        const bool walking = w->phase == WalkerState::Phase::walking || w->phase == WalkerState::Phase::searching;
        // Its way was lost (its walker failed, or the way it was last sent was not found): the
        // other way of being sent, after a while.
        // (Not one as near as it gets, its leader on a floor no way leads to: it waits there.)
        if (f.state == State::walking && ((w->phase == WalkerState::Phase::failed && w->short_of == 0.0) || w->missed != f.missed)) {
            f.state = State::lost;
            if (f.why != w->reason) f.why = w->reason;
            if (f.why.empty()) f.why = "no way found";
            f.direct = !f.direct;
            f.since_plan = 0.0;
        }
        f.missed = w->missed;
        const bool too_close = f.settings.back_off && f.apart < stand * k_close;
        // (Backing off: on until it has, or stands.)
        if (!walking || !f.settings.back_off || f.apart >= stand * k_backed) f.backing = false;
        if (!too_close && !f.backing && f.apart <= stand * (walking ? 1.0 : 1.0 + k_slack)) {
            // Near enough. Still walking (its leader came to meet it): it stops where it is.
            if (walking) static_cast<void>(walkers.halt(f.entity));
            f.state = State::beside;
            f.why.clear();
            f.running = false;
            f.sent = false;
            // Standing, it turns to face its leader.
            const float want = static_cast<float>(std::atan2(-dx, -dz));
            float turn = want - w->yaw;
            while (turn > k_pi) turn -= 2.0f * k_pi;
            while (turn < -k_pi) turn += 2.0f * k_pi;
            const float step = k_turn * WalkerState::tempo(w->size) * static_cast<float>(seconds);
            if (std::fabs(turn) > 1e-3f && f.apart > 0.05) {
                static_cast<void>(walkers.face(f.entity, w->yaw + std::clamp(turn, -step, step)));
            }
            continue;
        }
        // Too far (or too close): sent beside its leader, on its own side of it (or, that way not found, to where
        // its leader stands: it stops when near enough).
        const bool away = too_close || f.backing;
        const double share = f.direct && !away ? 0.0 : stand * k_goal / apart;
        const DVec3 goal{lead.x + dx * share, lead.y, lead.z + dz * share};
        const double run_at = static_cast<double>(f.settings.run_from) * stand;
        f.running = f.running ? f.apart > 0.8 * run_at : f.apart > run_at;
        const float speed = f.running ? f.settings.run_speed : f.settings.speed;
        const double lead_moved = std::hypot(lead.x - f.lead_at.x, lead.z - f.lead_at.z);
        bool again = false;
        if (w->seeking() && f.sent && f.since_plan < k_seek_seconds) {
            // (A way of its is being looked for: left to be found.)
        } else if (!walking) {
            // Not walking and not there: sent when its leader has moved since it last was (it got as near as it
            // could: others stand in its way), or, its way lost, every so often.
            if (f.state == State::lost) {
                again = f.since_plan >= k_retry;
            } else {
                again = !f.sent || (away && f.since_plan >= k_replan_seconds) || lead_moved > std::max(k_moved_least, k_slack * stand);
                if (!again) {
                    f.state = State::beside;
                    if (f.why.empty()) f.why = "as near as it gets";
                    f.running = false;
                }
            }
        } else if (f.since_plan >= k_replan_seconds) {
            const double left = std::hypot(goal.x - feet.x, goal.z - feet.z);
            const double moved = std::hypot(goal.x - f.goal.x, goal.z - f.goal.z);
            // (Lost as it walks the way it had: the other way asked for no sooner than one standing lost asks.)
            again = f.state == State::lost ? f.since_plan >= k_retry
                                           : f.state != State::walking || moved > std::max(k_moved_least, k_moved_share * left) ||
                                                 speed != f.sent_speed || (too_close && !f.backing);
        }
        if (!again || !may_plan()) continue;
        const std::string why = walkers.head_for(scene, f.entity, goal, speed);
        f.backing = away;
        f.goal = goal;
        f.lead_at = lead;
        f.sent = true;
        f.sent_speed = speed;
        f.since_plan = 0.0;
        if (why.empty()) {
            f.state = State::walking;
            f.why.clear();
        } else {
            f.state = State::lost;
            f.why = why;
        }
    }
    m_first = next_first;
}

} // namespace giant::editor
