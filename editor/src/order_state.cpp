#include "order_state.h"

#include "physics_state.h"
#include "play_state.h"
#include "walker_state.h"

#include <algorithm>
#include <cmath>
#include <utility>

namespace giant::editor {

namespace {

void fail(OrderState::Order& o, std::string why) {
    o.state = OrderState::State::failed;
    o.why = std::move(why);
}

bool ended(const OrderState::Order& o) {
    return o.state == OrderState::State::done || o.state == OrderState::State::failed;
}

} // namespace

const char* OrderState::to_string(Kind kind) {
    switch (kind) {
    case Kind::stay: return "stay";
    case Kind::come: return "come";
    case Kind::go: return "go";
    case Kind::pick_up: return "pick_up";
    case Kind::ride: return "ride";
    case Kind::put_down: return "put_down";
    }
    return "stay";
}

const char* OrderState::to_string(State state) {
    switch (state) {
    case State::walking: return "walking";
    case State::reaching: return "reaching";
    case State::mounting: return "mounting";
    case State::lowering: return "lowering";
    case State::staying: return "staying";
    case State::done: return "done";
    case State::failed: return "failed";
    }
    return "staying";
}

std::optional<OrderState::Kind> OrderState::kind_of(const std::string& name) {
    for (const Kind k : {Kind::stay, Kind::come, Kind::go, Kind::pick_up, Kind::ride, Kind::put_down}) {
        if (name == to_string(k)) return k;
    }
    return std::nullopt;
}

const OrderState::Order* OrderState::find(world::EntityId id) const {
    for (const Order& o : m_orders) {
        if (o.entity == id) return &o;
    }
    return nullptr;
}

bool OrderState::busy(world::EntityId id) const {
    const Order* o = find(id);
    return o != nullptr && !ended(*o);
}

bool OrderState::walking(world::EntityId id) const {
    const Order* o = find(id);
    return o != nullptr && o->state == State::walking;
}

bool OrderState::cancel(world::EntityId id) {
    return std::erase_if(m_orders, [id](const Order& o) { return o.entity == id; }) > 0;
}

void OrderState::current(const Around& around) {
    const HandState::Around& a = around.rides_around.hands_around;
    if (a.physics.simulating() && a.scene.identity() == m_scene && a.physics.runs() == m_run) return;
    m_orders.clear();
    m_scene = a.scene.identity();
    m_run = a.physics.runs();
}

std::string OrderState::give(const Around& around, world::EntityId id, const Give& what) {
    current(around);
    const HandState::Around& a = around.rides_around.hands_around;
    WalkerState* walkers = around.rides_around.walkers;
    const std::string name = "entity " + std::to_string(id);
    if (!a.physics.simulating()) return "not simulating (simulate on first): an order is worked through with the physics";
    if (a.scene.find(id) == nullptr) return "no " + name;
    if (walkers == nullptr) return "walking is not available";
    const bool needs_player = what.kind == Kind::come || what.kind == Kind::pick_up || what.kind == Kind::ride ||
                              what.kind == Kind::put_down;
    if (needs_player && (a.play == nullptr || !a.play->playing())) return "nobody plays (play first)";
    if (what.kind == Kind::go && !what.to) return "`to` is where it goes: [x, y, z]";
    if (what.to && !(std::isfinite(what.to->x) && std::isfinite(what.to->y) && std::isfinite(what.to->z) &&
                     std::fabs(what.to->x) <= 1e8 && std::fabs(what.to->y) <= 1e8 && std::fabs(what.to->z) <= 1e8)) {
        return "`to` is no place";
    }
    if (what.side && *what.side > 1) return "`shoulder` is left or right";
    if ((what.kind == Kind::pick_up || what.kind == Kind::ride) && !around.rides_around.hands.reach_of(a, id)) {
        return name + " has no arm to reach with (its file's joints are not named as Mixamo's, Unreal's or Character "
                      "Creator's are, or it is not read yet)";
    }
    if (what.kind == Kind::pick_up && around.rides.rides(id)) return "the player rides " + name + " (put_down takes them off)";
    if (what.kind == Kind::pick_up || what.kind == Kind::ride) {
        // (Another has them: it would reach for who it cannot take.)
        if (const RideState::Ride* r = around.rides.riding(); r != nullptr && r->entity != id) {
            return "the player rides entity " + std::to_string(r->entity) + " (put_down there first)";
        }
        for (const auto& [other, hand] : around.rides_around.hands.hands()) {
            if (other != id && (hand.carrying || hand.taking)) {
                return "entity " + std::to_string(other) + " holds the player (put_down there first)";
            }
        }
    }
    if (what.kind == Kind::put_down) {
        const HandState::Hand* hand = around.rides_around.hands.find(id);
        if (!around.rides.rides(id) && (hand == nullptr || !(hand->carrying || hand->taking))) {
            return name + " holds nobody (pick_up or ride first)";
        }
    }
    // (What it had is dropped only once the new one has begun: one that cannot begin leaves it.)
    std::optional<Order> had;
    if (const Order* was = find(id)) had = *was;
    // (What it was doing for the old one is stopped, unless the new one goes on with it: a hand
    // on its way to take them serves an order to ride as well.)
    const bool takes = what.kind == Kind::pick_up || what.kind == Kind::ride;
    if (had && !ended(*had) && !(takes && (had->kind == Kind::pick_up || had->kind == Kind::ride))) unwind(around, *had);
    cancel(id);
    if (m_orders.size() >= k_max_orders) {
        // (Ended ones make room, the oldest first.)
        const auto old = std::find_if(m_orders.begin(), m_orders.end(), [](const Order& o) { return ended(o); });
        if (old == m_orders.end()) {
            if (had) m_orders.push_back(std::move(*had));
            return "too many orders (" + std::to_string(k_max_orders) + ")";
        }
        m_orders.erase(old);
    }
    Order o;
    o.entity = id;
    o.kind = what.kind;
    if (what.kind == Kind::go || what.kind == Kind::put_down) o.to = what.to; // (the others have no use for one)
    if (what.kind == Kind::ride) {
        o.side = what.side;
        o.steer = what.steer;
    }
    o.speed = std::clamp(std::isfinite(what.speed) ? what.speed : 1.4f, 0.1f, 20.0f);
    o.state = what.kind == Kind::stay ? State::staying : State::walking;
    if (what.kind == Kind::stay) {
        const WalkerState::Walker* w = walkers->current(a.scene) ? walkers->find(id) : nullptr;
        if (w != nullptr && (w->phase == WalkerState::Phase::walking || w->phase == WalkerState::Phase::searching)) {
            static_cast<void>(walkers->halt(id));
        }
    }
    m_orders.push_back(std::move(o));
    work(around, m_orders.back()); // (what can be told at once is: an order that cannot begin fails here)
    if (m_orders.back().state == State::failed) {
        unwind(around, m_orders.back());
        std::string why = std::move(m_orders.back().why);
        m_orders.pop_back();
        if (had) m_orders.push_back(std::move(*had));
        return why;
    }
    return {};
}

bool OrderState::approach(const Around& around, Order& o, const DVec3& player) {
    const HandState::Around& a = around.rides_around.hands_around;
    WalkerState& walkers = *around.rides_around.walkers;
    world::Transform root;
    float size = 1.0f;
    if (!HandState::stands(a, o.entity, root, size)) {
        fail(o, "entity " + std::to_string(o.entity) + " is not there");
        return false;
    }
    const double scale = static_cast<double>(std::fabs(root.scale.y));
    if (!o.reach_known) {
        // Its reach, once an order (its file's joints are looked through for it): metres for each
        // time the scale it is drawn at, so it holds as it grows.
        const std::optional<HandState::Reach> reach = around.rides_around.hands.reach_of(a, o.entity);
        const bool known = reach && scale > 1e-9;
        o.reach_unit = known ? static_cast<double>(reach->far) / scale : 0.0;
        o.near_unit = known ? static_cast<double>(reach->near) / scale : 0.0;
        o.hand_unit = known ? static_cast<double>(reach->hand) / scale : 0.0;
        o.reach_known = true;
    }
    const DVec3 feet = walkers.feet_of(a.scene, o.entity).value_or(root.position);
    const double radius = static_cast<double>(walkers.radius(a.scene, o.entity));
    const double room = radius + (a.play != nullptr ? static_cast<double>(a.play->settings().body.radius) : 0.3) + 0.5;
    // (With no arm: as near as its own width and a step.)
    const double most = o.reach_unit > 0.0 ? o.reach_unit * scale : 2.0 * radius + 1.0;
    // (It stops a quarter of a metre short of where it is sent for each time its size, and a little.)
    const double walks_at = walkers.size_of ? static_cast<double>(walkers.size_of(o.entity)) : 1.0;
    const double slack = 0.3 * std::max(walks_at, 1.0);
    // No nearer than its hand is laid by them: its wrist lies a hand's length and a little short of
    // them, and nearer than `near_unit` it would go under its own feet (0: at its feet). And no
    // further, on the same footing: its wrist at the far end of its reach.
    const double short_of = static_cast<double>(HandState::short_of_player(a));
    const double least = o.reach_unit > 0.0 ? (o.near_unit + o.hand_unit) * scale + short_of : 0.0;
    const double furthest = o.reach_unit > 0.0 ? (o.reach_unit + o.hand_unit) * scale + short_of : most;
    if (least > 0.0 && least + slack >= furthest) {
        const auto metres = [](double m) {
            const long tenths = std::lround(m * 10.0);
            return std::to_string(tenths / 10) + "." + std::to_string(tenths % 10);
        };
        fail(o, "it cannot lay a hand by the player: it would stand " + metres(least) + " to " + metres(furthest) +
                    " m from them, too narrow to stop in");
        return false;
    }
    // (Never so near that it stands on them; far enough past the least to stop there.)
    o.within = std::max(static_cast<double>(o.nearer) * most, std::min(room, most));
    if (least > 0.0) o.within = std::max(o.within, least + slack);
    // (Standing there already, it is there a little nearer than the least still, so that it does not
    // step back and forth; walking, it comes to the least.)
    const double near_enough = o.stood ? 0.9 * least : least;
    double dx = feet.x - player.x, dz = feet.z - player.z;
    o.apart = std::hypot(dx, dz);
    const WalkerState::Walker* w = walkers.find(o.entity);
    const auto there = [&] {
        if (w != nullptr && (w->phase == WalkerState::Phase::walking || w->phase == WalkerState::Phase::searching)) {
            static_cast<void>(walkers.halt(o.entity));
        }
        if (o.apart > 1e-3) static_cast<void>(walkers.face(o.entity, static_cast<float>(std::atan2(-dx, -dz))));
        o.sent = false;
        o.stalls = 0;
        o.stood = true;
        return true;
    };
    if (o.apart <= 1.15 * o.within && o.apart >= near_enough) return there();
    // (As near as it gets to a player on a floor no way leads to: near enough to reach up, perhaps.)
    const bool under = w != nullptr && w->short_of != 0.0;
    if (o.sent && w != nullptr && w->phase == WalkerState::Phase::failed && !under) {
        fail(o, w->reason.empty() ? "it found no way to the player" : w->reason);
        return false;
    }
    const double moved = std::hypot(player.x - o.sent_for.x, player.z - o.sent_for.z);
    const bool stopped = o.sent && (w == nullptr || w->phase == WalkerState::Phase::arrived || under);
    if (!o.sent || (o.age >= o.next && (moved > most / 6.0 || stopped))) {
        if (stopped && moved <= most / 6.0 && ++o.stalls >= 3) {
            // It stopped short of where it was sent, three times over, the player where they were: as
            // near as it gets. Near enough to reach is there; else it cannot be done.
            if (o.apart <= furthest && o.apart >= near_enough) return there();
            if (under && o.apart >= near_enough) {
                fail(o, w->reason);
                return false;
            }
            fail(o, "it gets no " + std::string(o.apart < near_enough ? "further from" : "nearer") + " the player than " +
                        std::to_string(static_cast<int>(o.apart + 0.5)) + " m");
            return false;
        }
        if (moved > most / 6.0) o.stalls = 0;
        // Where it is sent: from the player toward where it stands, so far off. Coming nearer, that
        // much nearer than `within` (it stops short); backing off (too near: grown by them, say),
        // that much past the least.
        const double off = o.apart < least ? least + slack : std::max({o.within - slack, 0.3 * o.within, least});
        if (o.apart < 1e-3) {
            dx = 0.0; // (on them: off whichever way)
            dz = 1.0;
        } else {
            dx /= o.apart;
            dz /= o.apart;
        }
        const DVec3 to{player.x + dx * off, player.y, player.z + dz * off};
        const std::string why = walkers.head_for(a.scene, o.entity, to, o.speed);
        if (!why.empty()) {
            fail(o, why);
            return false;
        }
        o.sent = true;
        o.stood = false;
        o.sent_for = player;
        o.next = o.age + k_again_seconds;
    }
    o.state = State::walking;
    return false;
}

void OrderState::unwind(const Around& around, const Order& o) {
    // What it was doing for the order is stopped: it walks no further, a hand down for nobody is taken back.
    const HandState::Around& a = around.rides_around.hands_around;
    WalkerState* walkers = around.rides_around.walkers;
    if (walkers != nullptr && walkers->current(a.scene) && (o.sent || (o.kind == Kind::go && o.step > 0))) {
        const WalkerState::Walker* w = walkers->find(o.entity);
        if (w != nullptr && (w->phase == WalkerState::Phase::walking || w->phase == WalkerState::Phase::searching)) {
            static_cast<void>(walkers->halt(o.entity));
        }
    }
    if ((o.kind == Kind::pick_up || o.kind == Kind::ride) && o.step < 3) {
        const HandState::Hand* hand = around.rides_around.hands.find(o.entity);
        if (hand != nullptr && !hand->carrying && !hand->taking) static_cast<void>(around.rides_around.hands.withdraw(a, o.entity));
    }
}

bool OrderState::drop(const Around& around, world::EntityId id) {
    current(around);
    for (const Order& o : m_orders) {
        if (o.entity == id && !ended(o)) unwind(around, o);
    }
    return cancel(id);
}

void OrderState::work(const Around& around, Order& o) {
    const HandState::Around& a = around.rides_around.hands_around;
    HandState& hands = around.rides_around.hands;
    RideState& rides = around.rides;
    WalkerState& walkers = *around.rides_around.walkers;
    const world::EntityId id = o.entity;
    const std::string name = "entity " + std::to_string(id);
    const bool with_hand = o.kind == Kind::pick_up || o.kind == Kind::ride || o.kind == Kind::put_down;
    // (Its hand's moves take longer the bigger it is: each 1.2 s by the root of its size.)
    const double grown = walkers.size_of ? static_cast<double>(std::max(walkers.size_of(id), 1.0f)) : 1.0;
    if (with_hand && o.busy_for > k_give_up_seconds + 12.0 * std::sqrt(grown)) {
        fail(o, o.why.empty() ? "it took too long" : "it took too long (" + o.why + ")");
        return;
    }
    PlayState* play = a.play != nullptr && a.play->playing() ? a.play : nullptr;
    const std::optional<sim::CharacterState> player = play != nullptr ? play->player() : std::nullopt;
    if (o.kind != Kind::stay && o.kind != Kind::go && (!player || play->waiting_for_ground())) {
        if (play == nullptr) fail(o, "nobody plays (play first)");
        return; // (not put down yet: waited for)
    }
    const HandState::Hand* hand = hands.find(id);
    switch (o.kind) {
    case Kind::stay:
        break;
    case Kind::come:
        if (o.state == State::staying) break;
        if (approach(around, o, player->position)) o.state = State::staying;
        break;
    case Kind::go: {
        if (o.step == 0) {
            const std::string why = walkers.head_for(a.scene, id, *o.to, o.speed);
            if (!why.empty()) {
                fail(o, why);
                break;
            }
            o.step = 1;
            o.state = State::walking;
            break;
        }
        const WalkerState::Walker* w = walkers.find(id);
        if (o.state != State::walking) break;
        if (w == nullptr) {
            fail(o, "it walks no more (its walker was let go)");
        } else if (w->phase == WalkerState::Phase::arrived) {
            o.state = State::staying;
        } else if (w->phase == WalkerState::Phase::failed) {
            fail(o, w->reason.empty() ? "it found no way there" : w->reason);
        }
        break;
    }
    case Kind::pick_up:
    case Kind::ride: {
        if (o.kind == Kind::ride && rides.rides(id)) {
            // On it, or getting on.
            const RideState::Ride* r = rides.riding();
            if (o.step < 3) static_cast<void>(rides.set_steer(o.steer));
            o.step = 3;
            o.state = r->stage == RideState::Stage::riding ? State::done : State::mounting;
            break;
        }
        if (o.step == 3) {
            fail(o, "the player did not get on its shoulder");
            break;
        }
        if (hand != nullptr && hand->carrying) {
            // In its hand.
            if (o.kind == Kind::pick_up) {
                o.state = hand->stage == HandState::Stage::holding ? State::done : State::reaching;
                break;
            }
            const std::string why = rides.ride(around.rides_around, id, o.side, o.steer);
            if (!why.empty()) {
                fail(o, why);
            } else {
                o.step = 3;
                o.state = State::mounting;
            }
            break;
        }
        // (Stood on it, now or since: lifted from there, no hand laid down at its own body.)
        if (o.kind == Kind::ride && o.step == 0 && player->on_ground && player->carrier == sim::k_no_body &&
            player->ground != sim::k_no_body && a.physics.entity_of(player->ground) == id &&
            rides.ride(around.rides_around, id, o.side, o.steer).empty()) {
            // (They stood on it already: lifted from there.)
            o.step = 3;
            o.state = State::mounting;
            break;
        }
        if (o.step == 1) {
            // Its hand is down for them, or on its way.
            if (hand != nullptr && (hand->taking || hand->take_next)) {
                o.state = State::reaching;
                break;
            }
            // It did not take them (they walked off, it fell short): come to again.
            if (hand != nullptr && !hand->why.empty()) o.why = hand->why;
            o.step = 0;
            o.sent = false;
            if (++o.tries >= k_tries) {
                fail(o, o.why.empty() ? "its hand did not take the player" : o.why);
                break;
            }
        }
        if (!approach(around, o, player->position) || o.age < o.next) break;
        o.next = o.age + k_again_seconds;
        std::string why;
        if (hand != nullptr && (hand->stage == HandState::Stage::lifting || hand->stage == HandState::Stage::holding)) {
            why = hands.withdraw(a, id); // (lifted, empty: taken back first)
            if (why.empty()) break;
        } else if (hand != nullptr && hand->stage != HandState::Stage::withdrawing) {
            why = hands.offer_to_player(a, id, std::nullopt, 0.0f);
            if (why.empty()) why = hands.pick_up(a, id);
        } else {
            why = hands.pick_up(a, id);
        }
        if (why.empty()) {
            o.step = 1;
            o.state = State::reaching;
            break;
        }
        // Short of them (or they stand where it cannot lay a hand): nearer next time.
        o.why = why;
        o.nearer = std::max(o.nearer - 0.08f, 0.2f);
        if (++o.tries >= k_tries) fail(o, why);
        break;
    }
    case Kind::put_down: {
        if (o.step == 0) {
            if (rides.rides(id)) {
                const RideState::Ride* r = rides.riding();
                if (r->stage == RideState::Stage::handing || r->stage == RideState::Stage::mounting) break; // (once they ride)
                if (r->stage == RideState::Stage::riding) {
                    const std::string why = rides.dismount(around.rides_around, true);
                    if (!why.empty()) {
                        fail(o, why);
                        break;
                    }
                }
                o.step = 1;
                o.state = State::reaching;
                break;
            }
            if (hand == nullptr || !(hand->carrying || hand->taking)) {
                fail(o, name + " holds nobody (pick_up or ride first)");
                break;
            }
            o.step = 2;
        }
        if (o.step == 1) {
            // Her hand comes for who rides.
            if (const RideState::Ride* r = rides.riding(); r != nullptr && r->entity == id) {
                if (r->stage == RideState::Stage::riding) fail(o, r->why.empty() ? "its hand did not take the player" : r->why);
                break;
            }
            if (hand == nullptr || !hand->carrying) {
                fail(o, "the player got off by themselves");
                break;
            }
            o.step = 2;
        }
        if (o.step == 2) {
            if (hand == nullptr) {
                fail(o, "its hand let the player go");
                break;
            }
            if (hand->taking) break;
            if (!hand->carrying) {
                fail(o, hand->why.empty() ? "its hand let the player go" : hand->why);
                break;
            }
            const std::string why = hands.put_down(a, id, o.to ? &*o.to : nullptr, true);
            if (!why.empty()) {
                fail(o, why);
                break;
            }
            o.step = 3;
            o.state = State::lowering;
            break;
        }
        if (hand == nullptr || !hand->carrying) o.state = State::done;
        break;
    }
    }
}

void OrderState::update(const Around& around, double seconds) {
    current(around);
    if (m_orders.empty() || !(seconds > 0.0) || around.rides_around.walkers == nullptr) return;
    const HandState::Around& a = around.rides_around.hands_around;
    std::erase_if(m_orders, [&](const Order& o) { return a.scene.find(o.entity) == nullptr; });
    for (Order& o : m_orders) {
        if (ended(o)) continue;
        o.age += seconds;
        if (o.state != State::walking) o.busy_for += seconds;
        work(around, o);
        if (o.state == State::failed) unwind(around, o);
    }
}

} // namespace giant::editor
