// Use points while the world is played (world::UsePoint, kept with the
// scene: set_use, remove_use, get_uses, enable_use, use): each frame the
// point the player could use now is found (within its reach of the eyes,
// looked at, nothing solid between), the game shows its label beside the
// use key, and the key pressed runs its actions as a game's own logic runs
// them (as a trigger zone's: nothing on the undo history, only what a zone
// may run).
//
// Cheap with the most points a scene may have: one pass over them a frame
// (a distance each; an entity's pose looked up only for those on entities),
// and at most k_most_sight_checks rays, nearest the middle of the view first.
#pragma once

#include "drawn_pose.h"

#include "giant/ai/commands.h"
#include "giant/core/types.h"
#include "giant/world/scene.h"

#include <functional>
#include <optional>
#include <string_view>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace giant::editor {

// What a frame's use points are found from.
struct UseWatch {
    DVec3 eyes{};
    Vec3 forward{0.0f, 0.0f, -1.0f}; // where the player looks (unit)
    DrawnPoseMaps drawn;
    // Whether something solid stands between `from` and `to`, apart from
    // `entity` itself (0: none). Empty: nothing ever does.
    std::function<bool(const DVec3& from, const DVec3& to, u64 entity)> blocked;
};

class UseState {
public:
    // Told of each thing that happens, by name and whose (game_logic.h). Null: nobody.
    std::function<void(std::string_view name, std::string_view of)> told;
    static constexpr usize k_most_sight_checks = 4; // rays a frame
    // A point found hidden is not looked for again for this long (play seconds): the rays go to the
    // candidates after it, so a point in plain sight is found though many nearer the middle are hidden.
    static constexpr double k_hidden_for = 0.25;

    UseState();
    // How far off the middle of the view a point may be and still be looked
    // at: this many degrees, more when it is within arm's reach (its
    // k_near_metres across counts as looked at from any distance).
    static constexpr float k_look_degrees = 25.0f;
    static constexpr float k_near_metres = 0.6f;

    struct Point {
        bool fired_once = false;
        double quiet_until = 0.0;    // its cooldown runs out (play seconds)
        std::optional<bool> enabled; // enable_use's, over the point's own
        u64 used = 0;                // times used this play
        bool warned = false;         // a failed action of its logged (once a play)
        bool seen = false;
    };
    struct Ran {
        std::string point;
        std::string command;
        bool ok = false;
        std::string error;
    };

    // Each frame while playing, after the physics step: finds the point the
    // player could use now (shown()).
    void update(const world::Scene& scene, const UseWatch& watch, double seconds);
    // The player pressed use: runs the shown point's actions now (`may_run`
    // asked before each: false drops the rest). Returns whether a point
    // took the press.
    bool press(const world::Scene& scene, ai::CommandRegistry& commands, const std::function<bool()>& may_run = {});
    // A press as the player's, answered where the key's is (the `use` command: a command may not run
    // others). take_asked: whether one waits, forgetting it.
    void ask() { m_asked = true; }
    bool take_asked() { return std::exchange(m_asked, false); }
    // Play stopped (or a game loaded): everything forgotten.
    void stop();
    // Nothing can be used for now (a cutscene has the player): no point is shown until the next update.
    // `seconds` of play pass all the same (cooldowns run on).
    void hide(double seconds = 0.0);

    bool set_enabled(const world::Scene& scene, const std::string& name, bool enabled);
    bool enabled(const world::UsePoint& point) const;
    // What a game save keeps of a point: that it was used (a `once` point stays used), how often, what
    // enable_use said of it and how long its cooldown still runs. A point saved by one of its own actions
    // with more of them still to run is kept as not used: after a load it can be used again, and runs them all.
    struct Kept {
        std::string name;
        bool fired_once = false;
        std::optional<bool> enabled;
        u64 used = 0;
        double quiet_for = 0.0; // seconds
    };
    // The points with anything to keep, by name.
    std::vector<Kept> kept() const;
    // After stop(), before the play's first update: a point as it was saved.
    void restore(const Kept& kept);
    const Point* point(const std::string& name) const;

    // The point that can be used now (empty: none), its label and where it is.
    const std::string& shown() const { return m_shown; }
    const std::string& shown_label() const { return m_shown_label; }
    const DVec3& shown_at() const { return m_shown_at; }
    const std::optional<Ran>& last() const { return m_last; }
    u64 runs() const { return m_runs; }
    usize sight_checks() const { return m_sight_checks; } // rays cast in the last update
    double seconds() const { return m_seconds; }

    // Where `point` is now (on its entity where that is drawn); none: its entity is not in the scene.
    static std::optional<DVec3> place(const world::Scene& scene, const DrawnPoseMaps& drawn, const world::UsePoint& point);

private:
    void follow(const world::Scene& scene);

    struct Candidate {
        usize index;
        float score; // smaller: nearer the middle of the view
        DVec3 at;
    };
    std::unordered_map<std::string, Point> m_points;
    std::string m_pressing;     // the point whose actions run now (press)
    usize m_pressing_left = 0;  // and how many of them are still to run after the one running
    std::vector<Candidate> m_candidates; // (reused)
    std::vector<double> m_hidden_until;  // by the point's place in scene.uses: found hidden until then
    std::string m_shown;
    std::string m_shown_label;
    DVec3 m_shown_at{};
    std::optional<Ran> m_last;
    u64 m_runs = 0;
    usize m_sight_checks = 0;
    double m_seconds = 0.0;
    u64 m_scene = 0;
    bool m_asked = false;
};

} // namespace giant::editor
