// The river below a hole that takes its water (living ground, piece 4b).
// While the water that moves (WaterWake) is awake in a river, what leaves
// its window is what the river beyond has: none while the hole fills, so
// the river below runs dry from the window's side on down, the change
// travelling down it as a flood wave does (world::RiverNetwork: a reach a
// stretch of its path), and all of it again once the hole is full, the
// front running back down the dry bed. The window's own water follows at
// its side (WaterWake::lower_outflow), so the stretch between the hole and
// the side drains and fills with the river beyond it.
//
// The river is the scene's own, run at other levels: its path is cut into
// stretches of about its width, each point's surface as deep over its
// ground as its flow there makes it (Manning: depth as flow to the 3/5),
// and given to the scene through PhysicsState::run_river, which keeps the
// path as saved aside as it keeps the dents (stopping puts it back; saves
// and commands see it as saved). So all that follows the scene's water
// follows it: drawn, floated on, heard. The scene is changed ten times a
// second at most, and only when a level moved a centimetre; the hydro
// clock (Settings::time_scale, 10: the owner's choice) runs the river's
// model only, the window's water stays real time.
//
// One river at a time: a window that takes water from another river, or
// at another place on this one, starts it again from full, and a window
// woken on a river while it runs low stays as low at its sides until it
// sleeps (known limits).
//
// View state: not undone, not saved.
#pragma once

#include "physics_state.h"
#include "water_wake.h"

#include "giant/world/hydrology.h"
#include "giant/world/scene.h"

#include <string>
#include <vector>

namespace giant::editor {

class RiverBelow {
  public:
    struct Settings {
        bool on = true;
        float time_scale = 10.0f; // the river model's seconds a game second (1 to 100)
    };
    const Settings& settings() const { return m_settings; }
    void set_settings(const Settings& settings);

    // Each frame after WaterWake::update (and its leave): follows the
    // window's outflow, moves the river's model on by the game's `seconds`
    // and gives the scene's river its levels. Not simulating: forgets (the
    // physics has put the river back).
    void update(world::Scene& scene, PhysicsState& physics, WaterWake& wake, double seconds,
                bool simulating);

    bool running() const { return !m_name.empty(); }
    const std::string& river() const { return m_name; }
    // How much of its flow the river has just below the window's side, and
    // at its end (0 dry to 1; 1 when not running).
    double flow_below() const;
    double flow_at_end() const;
    // How much of its flow comes down to path point `point` of the river as
    // last given to the scene (0 dry to 1): above the window's side all of
    // it, at the side what is let in, below what runs in the stretch above;
    // 1 when not running.
    double flow_at(usize point) const;
    u64 writes() const { return m_writes; } // times the scene's river was changed, ever

  private:
    void begin(world::Scene& scene, const world::Water& river, const WaterWake::Outflow& out,
               u64 wake);
    void end(world::Scene& scene, PhysicsState& physics, WaterWake& wake);
    bool write(world::Scene& scene, PhysicsState& physics, WaterWake& wake, bool ours);

    Settings m_settings;
    std::string m_name; // the river run (empty: none)
    u64 m_scene = 0;
    u64 m_wake = 0;                        // the window (WaterWake::wakes) holding it
    u64 m_refused = 0;                     // the window whose river could not be run
    bool m_held = false;                   // its inflow held at what the window lets on
    double m_let_in = 1.0;                 // how much of its flow comes in at the window's side now
    std::vector<world::RiverPoint> m_saved; // its path as saved (as the scene had it)
    std::vector<world::RiverPoint> m_path; // that, cut into stretches
    usize m_first = 0;                     // the point on the window's side: reach r runs from point m_first + r
    std::vector<float> m_depth;            // each point's depth as saved (over its ground)
    world::RiverNetwork m_network;
    double m_flow = 0.0; // the river's flow as saved (m^3/s)
    std::vector<world::RiverPoint> m_running, m_written;
    double m_since_write = 0.0;
    u64 m_writes = 0;
};

} // namespace giant::editor
