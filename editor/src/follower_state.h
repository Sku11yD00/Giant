// The editor's followers: entities told to follow the player, or another
// entity, while the physics simulates (follow), at whatever size they are.
//
// A follower is a walker (walker_state.h) sent again and again to where its
// leader now is, without stopping (WalkerState::head_for): it stands off
// from its leader by its own width, its leader's, and `distance` metres for
// each time its size (a hundred-metre giant keeps a hundred times a
// person's distance: she does not put her feet down on who she follows),
// walks when its leader is further than that and a third (and, having got
// as near as it could, a crowd in its way, only once its leader has moved
// again), runs (`run_speed`) when further than `run_from` times it, backs
// off when its leader is well inside it (`back_off`: one that has grown
// where it stood, a leader that walked up to it), and standing turns to
// face its leader. Its speed is a walker's: by the root of its size, so a
// giant keeps up with a running player in a few strides, and one that
// strides goes straight there.
//
// Bounded: k_max_followers of them; each asks for its way again only when
// its leader has moved a fifth of what is left to walk (half a metre at
// least), no sooner than k_replan_seconds after the last time, never while
// a way of its is still being looked for (for k_seek_seconds), and
// k_plans_per_second ways are asked for over them all, in turn, by the
// game's time (not by the frame). Stopping costs no way. What a frame costs
// besides is a distance worked out for each.
//
// One whose entity, or whose leader, is not in (not streamed in yet), that
// is a ragdoll, or that a loading game has still to put back, waits, and
// follows again once it can. View state: not undone; game saves keep who
// follows whom (GameSaves); stopping the simulation, or another scene, lets
// all go.
#pragma once

#include "giant/world/scene.h"

#include <functional>
#include <string>
#include <vector>

namespace giant::editor {

class PhysicsState;
class WalkerState;

class FollowerState {
public:
    static constexpr usize k_max_followers = 64;

    struct Settings {
        float distance = 1.0f;  // metres kept clear of its leader, for each time its size (0.25 to 100)
        float speed = 1.4f;     // m/s at the scene's size, walking (0.1 to 20)
        float run_speed = 4.0f; // and running (speed to 20)
        float run_from = 3.0f;  // runs when further than this many times where it stands off (1 to 100)
        bool back_off = true;   // steps away from a leader well inside where it stands off
    };
    // Numbers that are none, or out of range, are put within it.
    static Settings within(const Settings& settings);

    enum class State : u8 { waiting, beside, walking, lost };
    static const char* to_string(State state);

    struct Follower {
        world::EntityId entity = 0;
        world::EntityId leader = 0; // 0: the player
        Settings settings;
        State state = State::waiting;
        std::string why;       // waiting or lost: why
        DVec3 goal{};          // where it was last sent
        DVec3 lead_at{};       // where its leader stood then
        bool sent = false;     // sent since it last could not walk
        u32 missed = 0;        // its walker's ways not found, as last seen
        bool backing = false;  // walking away from a leader too close
        double since_made = 1.0e9; // seconds since a walker was last made for it (or could not be)
        float sent_speed = 0.0f;
        bool running = false;
        bool direct = false;   // the way beside its leader was not found: sent to where its leader stands
        double since_plan = 1.0e9; // seconds
        double apart = 0.0;    // metres from its leader, over the ground (last update)
        double stand = 0.0;    // metres it stands off at
        u64 plans = 0;
    };

    static constexpr double k_plans_per_second = 16.0; // ways asked for a second of the game's time, over all
    static constexpr double k_plans_at_once = 2.0;     // and in one frame at most
    static constexpr double k_replan_seconds = 0.5;    // the least between two of one's
    static constexpr double k_seek_seconds = 3.0;      // a way being looked for is left to be found this long

    // Who the player is this frame (none: not playing).
    struct Leader {
        DVec3 feet{};
        float radius = 0.3f;
    };
    // True for one that cannot walk now (a ragdoll): it waits.
    std::function<bool(world::EntityId)> busy;

    // `leader` 0: the player. Empty: done (following, or its settings changed); else why not.
    // (Full: one whose entity is gone makes room.)
    std::string follow(const world::Scene& scene, const PhysicsState& physics, world::EntityId id, world::EntityId leader,
                       const Settings& settings);
    // As a game save had it (its entity in or not).
    bool restore(const world::Scene& scene, const PhysicsState& physics, world::EntityId id, world::EntityId leader,
                 const Settings& settings);
    // False: it was not following. It stands where it is (its walker, if it is walking, is sent
    // no further by us).
    bool stop(world::EntityId id);
    void clear();
    // The followers kept only for this scene and this run of the simulation.
    void current(const world::Scene& scene, const PhysicsState& physics);

    // Each frame before the walkers are steered. `player`: null when nobody plays.
    void update(const world::Scene& scene, const PhysicsState& physics, WalkerState& walkers, const Leader* player,
                double seconds);

    const Follower* find(world::EntityId id) const;
    const std::vector<Follower>& followers() const { return m_followers; }
    u64 plans() const { return m_plans; }

private:
    std::vector<Follower> m_followers;
    usize m_first = 0; // whose turn it is first
    double m_tokens = k_plans_at_once; // ways that may be asked for now
    u64 m_scene = 0;
    u64 m_run = 0;
    u64 m_plans = 0;
};

} // namespace giant::editor
