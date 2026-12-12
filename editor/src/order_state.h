// Orders (giant-scale characters, part 11): a character told what to do
// with the player, at whatever size it is, each order worked through over
// the frames it takes by what is there already: the walkers (it walks),
// the hands (it reaches, takes, holds, puts down) and the ride (it sets
// the player on its shoulder).
//
//   stay      stands where it is (one that follows waits) until told else
//             (who rides it may still walk it by their keys)
//   come      walks to within its hand's reach of the player, faces them, stays
//   go        walks to a place, stays there (with the player aboard or not)
//   pick_up   comes, lays its hand by the player, takes them, holds them
//   ride      picks them up if they are not on it, sets them on its shoulder
//   put_down  takes them off its shoulder into its hand if they ride, lays
//             the hand down (at a place, or before it), lets them step off
//
// How near it comes is its own reach at the size it has now
// (HandState::reach_of), nearer each time its hand falls short; a player
// who walks off while it reaches is come to again; one that cannot be done
// (k_tries times short, k_give_up_seconds and its hand's own time not
// walking without an end, stopped short three times over) fails, with why,
// and what it was doing for it is stopped.
//
// Bounded: k_max_orders at once (ended ones make room); each costs a
// distance a frame, a way asked for when the player has moved a sixth of
// its reach (half a second apart at least), and what the hands cost.
//
// One with an order not ended is not sent walking by `follow`
// (FollowerState's `busy`), and who rides it does not steer it while it
// walks by one. View state: not undone, not saved (a loaded game's giants
// have none: who follows follows again); stopping the simulation, or
// another scene, forgets all.
#pragma once

#include "ride_state.h"

#include <optional>
#include <string>
#include <vector>

namespace giant::editor {

class OrderState {
public:
    static constexpr usize k_max_orders = 16;
    static constexpr u32 k_tries = 8;
    static constexpr double k_give_up_seconds = 60.0; // an order with a hand in it fails after so long not walking (and 12 s by the root of its size)
    static constexpr double k_again_seconds = 0.5;    // the least between two ways asked for, or two tries

    struct Around {
        RideState::Around rides_around;
        RideState& rides;
    };

    enum class Kind : u8 { stay, come, go, pick_up, ride, put_down };
    enum class State : u8 { walking, reaching, mounting, lowering, staying, done, failed };
    static const char* to_string(Kind kind);
    static const char* to_string(State state);
    static std::optional<Kind> kind_of(const std::string& name);

    struct Order {
        world::EntityId entity = 0;
        Kind kind = Kind::stay;
        State state = State::staying;
        std::string why;         // failed: why (or what last held it up)
        std::optional<DVec3> to; // go: where; put_down: where its hand is laid
        std::optional<usize> side; // ride: which shoulder
        bool steer = true;       // ride: the player's keys walk it
        float speed = 1.4f;      // m/s at the scene's size
        double apart = 0.0;      // metres from the player, over the ground (come, pick_up, ride)
        double within = 0.0;     // metres it comes to

        // Its own workings.
        u32 step = 0;
        u32 tries = 0;
        double age = 0.0;
        double next = 0.0;       // nothing is tried again before
        bool sent = false;
        DVec3 sent_for{};        // where the player stood as it was last sent
        float nearer = 0.6f;     // of its reach: how near it comes
        bool reach_known = false;
        double reach_unit = 0.0; // metres its hand reaches for each time the scale it is drawn at (0: no arm)
        double near_unit = 0.0;  // and how near it lays one (nearer: under itself)
        double hand_unit = 0.0;  // its hand's length
        bool stood = false;      // it was where it was brought at its last look (it keeps there a little nearer)
        u32 stalls = 0;          // times it stopped short of where it was sent, the player where they were
        double busy_for = 0.0;   // seconds not walking (what the give-up counts)
    };

    struct Give {
        Kind kind = Kind::stay;
        std::optional<DVec3> to;
        std::optional<usize> side;
        bool steer = true;
        float speed = 1.4f;
    };
    // Empty: given (what it had before is dropped); else why not.
    std::string give(const Around& around, world::EntityId id, const Give& what);
    // Its order dropped, and what it was doing for it stopped (it walks no further, a hand down
    // for nobody is taken back). False: it had none.
    bool drop(const Around& around, world::EntityId id);
    // Its order forgotten, nothing stopped. False: it had none.
    bool cancel(world::EntityId id);
    void clear() { m_orders.clear(); }
    // Each frame before the followers and the walkers are stepped. `seconds`: the game's.
    void update(const Around& around, double seconds);
    void current(const Around& around);

    const Order* find(world::EntityId id) const;
    const std::vector<Order>& orders() const { return m_orders; }
    // It has an order not ended (it is not sent walking by `follow`).
    bool busy(world::EntityId id) const;
    // It walks by an order now (who rides it does not steer it).
    bool walking(world::EntityId id) const;

private:
    // Walks it to within its reach of the player. True: there (stopped, facing them).
    bool approach(const Around& around, Order& order, const DVec3& player);
    void work(const Around& around, Order& order);
    void unwind(const Around& around, const Order& order);

    std::vector<Order> m_orders;
    u64 m_scene = 0;
    u64 m_run = 0;
};

} // namespace giant::editor
