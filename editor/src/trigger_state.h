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
#include <string_view>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace giant::editor {

// Whether a zone may run `command`: what a key may (key_may_run) but
// load_game (a zone fires with nobody pressing anything: one at the player's
// start would load for ever).
bool trigger_may_run(std::string_view command);
// Why `action` would not run (empty: it would): a command a zone may not
// run, args that are no object or have `wait`, `force` or `resolve`.
// `args`: the action's, parsed already.
std::string trigger_action_refusal(const world::TriggerAction& action, const ai::Json& args);
std::string trigger_action_refusal(const world::TriggerAction& action);
// `args` with each top-level value that is the text "$other" put to `other`
// (the id of what went in or came out; the player's: 0).
ai::Json trigger_args_with_other(ai::Json args, u64 other);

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
    // Told of each thing that happens, by name and whose (game_logic.h). Null: nobody.
    std::function<void(std::string_view name, std::string_view of)> told;
    // The id the player goes by among what is inside a zone.
    static constexpr u64 k_player = ~u64{0};
    static constexpr usize k_most_runs_a_frame = 64;   // commands run a frame
    static constexpr usize k_most_waiting = 1024;      // waiting to run (more are dropped, counted)
    static constexpr usize k_most_queued_a_zone = 32;  // one zone's commands queued a frame (more dropped, counted)
    // Points looked at a frame, all zones together: past it the zones not
    // reached keep what they held and go first the next frame (a world of
    // a thousand huge zones over thousands of bodies spreads over frames
    // rather than stalling one).
    static constexpr usize k_looks_a_frame = 1u << 16; // (about 3 ms in a release build at worst)
    static constexpr double k_column = 16.0; // metres: the grid the watched points are sorted into

    // A zone's own while playing.
    struct Zone {
        // What is inside, by id (sorted), and whether its enter fired (its exit answers it).
        std::vector<std::pair<u64, bool>> inside;
        bool fired_once = false;     // its enter has fired this play (a `once` zone's)
        bool group_fired = false;    // (each false) its enter fired for those inside now
        bool on = true;              // enabled at its last look (its waiting commands run only while it is)
        bool warned = false;         // a failed command of its logged (once a play)
        double quiet_until = 0.0;    // its cooldown runs out (play seconds)
        std::optional<bool> enabled; // enable_trigger's, over the zone's own
        u64 enters = 0;              // enters fired this play
        u64 exits = 0;
        u64 dropped = 0;             // its commands dropped this play (too many at once)
        bool seen = false;           // (still in the scene this frame)
        bool held = false;           // restored occupied: who is inside at its next look has entered already
        bool each = true;            // (the zone's, at its last look)
        world::TriggerWho who = world::TriggerWho::player;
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
    // since the last. Finds what each zone watches inside it (within
    // k_looks_a_frame), queues the commands of those that went in or came
    // out, and runs what waits (at most k_most_runs_a_frame; `may_run` asked
    // before each: false leaves the rest waiting). Returns how many it ran.
    usize update(const world::Scene& scene, const TriggerWatch& watch, ai::CommandRegistry& commands, double seconds,
                 const std::function<bool()>& may_run = {});
    // Play stopped (or a game loaded): everything forgotten (no exits fire), waiting commands dropped.
    void stop();

    // Turns a zone on or off for this play (enable_trigger). False: no such zone.
    bool set_enabled(const world::Scene& scene, const std::string& name, bool enabled);
    bool enabled(const world::TriggerZone& zone) const;
    // What a game save keeps of a zone: that it fired (a `once` zone stays fired), how often, what
    // enable_trigger said of it, how long its cooldown still runs, and whether its enter had fired for who
    // was inside: then whoever it finds inside at its first look after a load is taken as the same (no new
    // enter; its exit fires as they leave). A zone with commands of its enter still waiting is kept as not
    // fired: what waits is not kept, so after a load it fires again and runs them all.
    struct Kept {
        std::string name;
        bool fired_once = false;
        std::optional<bool> enabled;
        u64 enters = 0;
        u64 exits = 0;
        double quiet_for = 0.0; // seconds
        bool occupied = false;  // its enter had fired for who was inside
    };
    // The zones with anything to keep, by name.
    std::vector<Kept> kept() const;
    // After stop(), before the play's first update: a zone as it was saved.
    void restore(const Kept& kept);
    const Zone* zone(const std::string& name) const;

    const std::optional<Ran>& last() const { return m_last; }
    u64 runs() const { return m_runs; }
    u64 dropped() const { return m_dropped; }
    usize waiting() const { return m_waiting.size(); }
    double seconds() const { return m_seconds; }
    // Zones looked at in the last update (all of them, unless k_looks_a_frame ran out).
    usize looked() const { return m_looked; }

private:
    struct Point {
        u64 key; // its column
        u64 id;
        DVec3 at;
    };
    struct Waiting {
        std::string zone;
        world::TriggerAction action;
        u64 other = 0; // what went in or came out
        bool enter = true;
    };
    void follow(const world::Scene& scene);
    void gather(const world::Scene& scene, const TriggerWatch& watch, bool bodies, bool people);
    usize find_inside(const world::Scene& scene, const world::TriggerZone& z, const TriggerWatch& watch,
                      std::vector<u64>& out) const; // returns the points looked at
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
    usize m_cursor = 0;  // the zone looked at first next frame
    usize m_looked = 0;
    u64 m_scene = 0;     // the scene's identity it follows (0: none yet)
};

} // namespace giant::editor
