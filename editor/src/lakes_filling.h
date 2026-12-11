// Lakes left that go on filling asleep (living ground, piece 4c). A crater
// filling over a sill rises slower than counts as moving, so the water
// that moves (WaterWake) sleeps and leaves it as a lake part full. What
// came in as it slept goes on coming in: each such lake (WaterWake::Rising)
// holds more by its inflow (what raised it as fast as it rose when left)
// each second of the hydro clock, stands as high
// as its hollow holds that (world::BasinCurve), and its shore is traced
// again on the window's ground as it climbs, until it stands where the
// hollow spills or level with the water that woke it.
//
// The lakes are the scene's, among those the physics keeps aside as left
// (PhysicsState::raise_left: out of saves, gone on stopping), so all that
// follows the scene's water follows them. The scene is changed four times
// a second at most for all of them together, twice for any one, one lake
// a frame, and only once a level rose two centimetres (or it is full);
// what sleeps in a lake is woken each quarter metre it rose; the hydro clock
// (Settings::time_scale, 10: the owner's choice) is this model's only.
//
// A lake its author changed or removed since is the author's: let be.
// While a window of moving water is awake again (a new dent in water) they
// wait, and fill on once it sleeps, on the ground as it was when they were
// left (known limit: a dent struck in one since is not in its shore until
// the window that dent woke leaves its own).
//
// View state: not undone, not saved.
#pragma once

#include "physics_state.h"
#include "water_wake.h"

#include "giant/world/scene.h"

#include <vector>

namespace giant::editor {

class LakesFilling {
  public:
    struct Settings {
        bool on = true;
        float time_scale = 10.0f; // the model's seconds a game second (1 to 100)
    };
    const Settings& settings() const { return m_settings; }
    void set_settings(const Settings& settings);

    // The lakes WaterWake::leave left rising (take_rising), once
    // PhysicsState::leave_water has them in the scene.
    void add(const world::Scene& scene, std::vector<WaterWake::Rising> rising);
    // Each frame after that: the game's `seconds` more of inflow, and at
    // most one lake raised in the scene. Not simulating: forgets (the
    // physics has taken the lakes out). `awake` (WaterWake::awake: a
    // window of moving water is up, which sleeps at once if the scene's
    // water changes under it): they wait.
    void update(world::Scene& scene, PhysicsState& physics, double seconds, bool simulating,
                bool awake = false);

    usize filling() const { return m_lakes.size(); }
    u64 writes() const { return m_writes; } // times a lake was raised in the scene, ever
    static constexpr float k_step = 0.02f;    // a lake is raised once it rose this (m)
    static constexpr double k_between = 0.25; // seconds between two raised, at least
    static constexpr double k_each = 0.5;     // and between two of the same lake
    static constexpr float k_wake = 0.25f;    // what sleeps in it is woken each time it rose this
    static constexpr usize k_shore_points = 1024; // its shore as it rises, at most

  private:
    struct Lake {
        WaterWake::Rising rising;
        double volume = 0.0; // held now (m^3)
        double inflow = 0.0; // coming in (m^3/s): what raised it as fast as it rose, over its area as left
        double full = 0.0;   // held at rising.to
        float written = 0.0f; // the level the scene has
        float woken = 0.0f;   // the level what sleeps in it was last woken at
        double since = 0.0;   // seconds since it was raised
    };
    Settings m_settings;
    std::vector<Lake> m_lakes;
    u64 m_scene = 0;
    u64 m_run = 0; // PhysicsState::runs() its lakes rise in
    bool m_run_known = false; // (not yet: the first lakes added take the run they are first updated in)
    usize m_next = 0; // whose turn it is
    double m_since_write = 0.0;
    u64 m_writes = 0;
};

} // namespace giant::editor
