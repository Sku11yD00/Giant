// Riding a giant (giant-scale characters, part 11): the player set on a
// character's shoulder and carried there as it walks, turns and grows, at
// whatever size it is (a shoulder too narrow to stand on seats nobody: one
// grown to three times a person or so does).
//
// The seat is a body of its own: a level kinematic slab over the shoulder,
// moved each frame to where the pose has the joint (turned only as she
// turns on her feet, never tipped by her arm: who rides stands level), the
// player carried on it as a palm carries them (PlayState::carry_on). It is
// named as hers to the physics state, as her limbs are (LimbState).
//
// Getting on: from her hand (HandState: the hand that holds them is brought
// by her shoulder first, then they are lifted across: up, then over, no
// faster than k_lift_speed), or from anywhere they stand on her (a limb
// climbed: lifted from there). Getting off: her hand comes for them
// (dismount to her hand: it holds them as pick_up leaves them, for put_down),
// or they are let go where they stand (on her shoulder: her limbs are there
// to stand on and climb down).
//
// Steering: while riding, the player's own keys walk her (`steer`): forward
// is where the player looks, sprint runs; let go of, she stops. Something
// else walking her (an order: OrderState) has her first (`ordered`).
//
// One rides at once (there is one player). View state: not undone; game
// saves keep who is ridden (GameSaves); stopping the simulation, another
// scene, her hidden, gone or fallen lets go.
#pragma once

#include "hand_state.h"

#include <chrono>
#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace giant::editor {

class RideState {
public:
    static constexpr float k_lift_speed = 8.0f;       // metres a second the player is lifted across at its fastest
    static constexpr float k_least_lift_seconds = 0.5f; // (a short lift takes so long at least)
    static constexpr float k_seat_change = 0.05f;     // of its size: a seat grown or shrunk by more is made again
    static constexpr float k_room = 1.1f;             // times the player's radius a seat's half width is at least
    static constexpr double k_restore_seconds = 20.0; // a save's ride whose character is not in is waited for so long
    static constexpr double k_steer_seconds = 0.3;    // she is sent on again so often while steered

    struct Around {
        HandState::Around hands_around;
        HandState& hands;
        WalkerState* walkers = nullptr; // (to steer her)
    };

    enum class Stage : u8 { handing, mounting, riding, leaving };
    static const char* to_string(Stage stage);

    struct Ride {
        world::EntityId entity = 0;
        usize side = 1;       // 0: her left shoulder, 1: her right
        Stage stage = Stage::mounting;
        bool steer = true;    // the player's keys walk her
        bool steered = false; // she walks by them now
        float size = 1.0f;    // times the scene's scale, as last seen
        bool seat_known = false;
        bool seat_made = false;
        DVec3 seat_at{};      // the middle of its top, where the player stands (world)
        float seat_wide = 0.0f; // metres across
        std::string why;      // why the last thing asked did not happen

        // Its own workings.
        std::shared_ptr<const void> file;
        anim::ReachJoints joints;
        std::vector<Mat4> rest; // the file's rest pose
        float upper_arm = 0.0f; // model units
        float rise = 0.0f;      // the seat's middle above the shoulder joint, model units
        sim::BodyId seat = sim::k_no_body;
        Vec3 seat_half{};     // as the body was made
        float lifted = 0.0f;  // 0 to 1 of the lift across
        float lift_seconds = k_least_lift_seconds;
        float lift_split = 0.5f;
        DVec3 lift_from{};
        DVec3 lift_last{};
        double stuck = 0.0;   // seconds the lift has waited at its end for a seat to stand on
        bool asked_hand = false; // leaving: her hand was told to take them
        bool raised_hand = false; // her hand is lifted for the ride (taken back if the ride ends with it empty)
        bool restoring = false;  // a save's: put on the seat once it is made
        double steer_wait = 0.0;
    };

    // True while something else walks `id` (an order): the player's keys do not.
    std::function<bool(world::EntityId)> ordered;

    // The player set on `id`'s shoulder (`side`: 0 left, 1 right; none: the side of the hand that
    // holds them, else the one nearer where they stand on it): from its hand, or from where they stand on it. Empty: done or
    // under way; else why not (not simulating, nobody plays, no such entity, no shoulders found,
    // too small, the player is not on it, they ride another).
    std::string ride(const Around& around, world::EntityId id, std::optional<usize> side, bool steer);
    // Who rides gets off: `to_hand`, her hand comes by her shoulder and takes them (then it holds
    // them: put_down); else they are let go where they stand (not while her hand has them or
    // is taking them). Empty: done or under way.
    std::string dismount(const Around& around, bool to_hand);
    // Whether the player's keys walk her. False: nobody rides.
    bool set_steer(bool steer);

    // Each frame after the animation's update and the hands' follow: the seat moved to where the
    // pose has her shoulder, the player lifted across, she steered. `seconds`: the game's.
    void update(const Around& around, double seconds);
    // The simulation and scene as they are now: stopped, run again or another scene, let go.
    void current(const Around& around);
    void clear(const Around& around);

    struct Saved {
        world::EntityId entity = 0;
        usize side = 1;
        bool steer = true;
    };
    // The ride as a save keeps it (one being lifted across is saved as on; one whose hand still
    // brings them is that hand's to keep; one getting off is not kept).
    std::optional<Saved> saved() const;
    // False: it cannot be (not simulating, a bad one). One whose character is not in or not
    // posed yet is waited for (k_restore_seconds, by the clock).
    bool restore(const Around& around, const Saved& from);

    // The ride (none: nobody rides, gets on or off).
    const Ride* riding() const { return m_ride ? &*m_ride : nullptr; }
    // The player rides, gets on or off `id`.
    bool rides(world::EntityId id) const { return m_ride && m_ride->entity == id; }

private:
    std::string prepare(const Around& around, Ride& to) const;
    void end(const Around& around, bool release);
    void begin_lift(Ride& r, const DVec3& from);

    std::optional<Ride> m_ride;
    u64 m_scene = 0;
    u64 m_run = 0;
    u64 m_clears = 0;
    double m_waited = 0.0; // restoring: seconds, by the clock
    std::chrono::steady_clock::time_point m_clock{};
};

// What a ride works with, from the editor's state (none: riding is not available).
std::optional<RideState::Around> rides_around(EditorState& state);

} // namespace giant::editor
