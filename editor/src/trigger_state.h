// Trigger zones while the world is played (world::TriggerZone, kept with the
// scene: set_trigger, remove_trigger, get_triggers, enable_trigger): each
// frame, what each zone watches is found inside it or not, and the commands
// of those that went in (`on_enter`) or came out (`on_exit`) are run as a
// game's own logic runs them (as a bound key's: nothing on the undo history,
// only what a key may run).
//
// Cheap with many zones and many bodies: the points watched (bodies, people)
// are sorted once a frame into 16 m columns, and a zone looks only in the
// columns under it. What fires is queued and run at most k_most_runs_a_frame
// a frame (a thousand crates tipped into a pit do not stall one frame).
#pragma once

#include "drawn_pose.h"

#include "giant/ai/commands.h"
#include "giant/core/types.h"
#include "giant/world/scene.h"

#include <deque>
#include <functional>
#include <optional>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace giant::editor {

// Why `action` would not run (empty: it would): a command a key may not run
// (key_may_run), args that are no object or have `wait`, `force` or `resolve`.
std::string trigger_action_refusal(const world::TriggerAction& action);

// What a frame's zones see.
struct TriggerWatch {
    std::optional<DVec3> player;  // the player's middle, while one plays
    // The bodies physics moves (PhysicsState::poses), by entity.
    const std::unordered_map<world::EntityId, world::Transform>* bodies = nullptr;
    // Where entities are drawn when something other than the scene poses them.
    DrawnPoseMaps drawn;
};

class TriggerState {
public:
    // The id the player goes by among what is inside a zone.
    static constexpr u64 k_player = ~u64{0};
    static constexpr usize k_most_runs_a_frame = 64; // commands run a frame
    static constexpr usize k_most_waiting = 1024;    // waiting to run (more are dropped, counted)
    static constexpr double k_column = 16.0;         // metres: the grid the watched points are sorted into

    // A zone's own while playing.
    struct Zone {
        // What is inside, by id (sorted), and whether its enter fired (its exit answers it).
        std::vector<std::pair<u64, bool>> inside;
        bool fired_once = false;         // its enter has fired this play (a `once` zone's)
        double quiet_until = 0.0;        // its cooldown runs out (play seconds)
        std::optional<bool> enabled;     // enable_trigger's, over the zone's own
        u64 enters = 0;                  // enters fired this play
        u64 exits = 0;
        bool seen = false;               // (still in the scene this frame)
    };
    // What the last command a zone ran did.
    struct Ran {
        std::string zone;
        std::string command;
        bool enter = true;
        bool ok = false;
        std::string error; // when not ok
    };

    // Each frame while playing (after the physics step): `seconds` of play
    // since the last. Finds what each zone watches inside it, queues the
    // commands of those that went in or came out, and runs what waits (at
    // most k_most_runs_a_frame; `may_run` asked before each: false leaves
    // the rest waiting). Returns how many it ran.
    usize update(const world::Scene& scene, const TriggerWatch& watch, ai::CommandRegistry& commands, double seconds,
                 const std::function<bool()>& may_run = {});
    // Play stopped: everything forgotten (no exits fire), waiting commands dropped.
    void stop();

    // Turns a zone on or off for this play (enable_trigger). False: no such zone.
    bool set_enabled(const world::Scene& scene, const std::string& name, bool enabled);
    bool enabled(const world::TriggerZone& zone) const;
    const Zone* zone(const std::string& name) const;

    const std::optional<Ran>& last() const { return m_last; }
    u64 runs() const { return m_runs; }
    u64 dropped() const { return m_dropped; }
    usize waiting() const { return m_waiting.size(); }
    double seconds() const { return m_seconds; }

private:
    struct Point {
        u64 key; // its column
        u64 id;
        DVec3 at;
    };
    struct Waiting {
        std::string zone;
        world::TriggerAction action;
        bool enter = true;
    };
    void gather(const world::Scene& scene, const TriggerWatch& watch, bool bodies, bool people);
    void find_inside(const world::Scene& scene, const world::TriggerZone& z, const TriggerWatch& watch,
                     std::vector<u64>& out) const;
    void run(const Waiting& w, ai::CommandRegistry& commands);

    std::unordered_map<std::string, Zone> m_zones;
    std::vector<Point> m_bodies; // sorted by column
    std::vector<Point> m_people;
    std::vector<u64> m_found;    // (reused)
    std::vector<std::pair<u64, bool>> m_next; // (reused)
    std::deque<Waiting> m_waiting;
    std::optional<Ran> m_last;
    u64 m_runs = 0;
    u64 m_dropped = 0;
    double m_seconds = 0.0;
    u64 m_scene = 0; // the scene's identity it follows
};

} // namespace giant::editor
