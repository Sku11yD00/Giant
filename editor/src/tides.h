// The tide (world::Water::tide, world::tide_share): how far the sea stands off its level now, by the scene's
// clock. What is drawn, floats, breaks and wets the shore goes by it; the scene keeps the sea as it was made.
#pragma once

#include "giant/core/types.h"
#include "giant/world/clock.h"
#include "giant/world/scene.h"
#include "giant/world/water.h"

#include <optional>
#include <span>
#include <vector>

namespace giant::editor {

class Tides {
public:
    static constexpr double k_most_speed = 0.5; // metres a second it moves at most (the time set by hand: it runs in, it does not jump)
    static constexpr double k_dries = 0.15;     // metres an hour of the clock the wet a falling sea leaves goes down
    static constexpr double k_most_left = 0.6;  // metres over the sea it may still be wet

    // Once a frame. `seconds`: real ones. Another scene (`scene`, its generation) or sea: there at once.
    void update(std::span<const world::Water> water, const world::Clock& clock, double seconds, u64 scene = 0);
    // Metres off the seas' own level (0: none has a tide, or no clock runs).
    double metres() const { return m_metres; }
    // Where water that ran at `level` into the sea stands now (world::tidal_level).
    double level(double level) const { return world::tidal_level(level, m_level, m_metres); }
    // How high over the sea its shore is still wet from where it stood (metres).
    double left_wet() const { return m_wet > m_metres ? m_wet - m_metres : 0.0; }
    // `water` with the seas where they stand now (`steps`: to the nearest 0.1 m, for what is built by it). Held until
    // it is next asked for; `water` itself where there is no tide.
    std::span<const world::Water> now(std::span<const world::Water> water) { return moved(water, m_metres, m_now); }
    std::span<const world::Water> steps(std::span<const world::Water> water) { return moved(water, stepped(), m_steps); }
    double stepped() const { return 0.1 * static_cast<double>(step()); }
    i64 step() const;

private:
    static std::span<const world::Water> moved(std::span<const world::Water> water, double by, std::vector<world::Water>& out);

    double m_metres = 0.0;
    double m_wet = 0.0; // the height (off the level) the shore is wet up to
    float m_range = 0.0f;
    double m_level = 0.0;
    double m_hours = 0.0; // the clock's, when last looked at
    u64 m_scene = 0;
    bool m_started = false;
    std::vector<world::Water> m_now, m_steps;
};

} // namespace giant::editor
