// Whether this PC holds the graphics level picked for it: a game on Auto is
// watched as it is played, and is too slow once the graphics card has taken
// longer than a frame has (at 60 a second, or the screen's rate if lower) in
// most frames of each of k_slow_windows stretches of k_window_seconds in a
// row. A hitch, a loading or one heavy place is not that. Only the graphics
// card's own time counts, as that is what the levels lower: a game slow by its
// CPU, or held to the display's rate, is not made plainer for nothing.
// (GameMenus::check_frame feeds it and lowers the level.)
#pragma once

#include "giant/core/types.h"

#include <algorithm>

namespace giant::editor {

class FrameCheck {
public:
    enum class Verdict : u8 { watching, too_slow, holds };

    static constexpr double k_settle_seconds = 10.0; // not counted after a start, a menu, a loading or a new level
    static constexpr double k_window_seconds = 5.0;
    static constexpr u32 k_slow_windows = 4;
    static constexpr double k_held_seconds = 600.0; // of play at one level: it holds
    static constexpr float k_most_rate = 60.0f;     // what the levels are picked for

    // Play was left (a menu, a loading screen, another window): what is counted begins again, the time held stays.
    void interrupted() {
        m_settled = 0.0;
        m_slow = 0;
        begin_window();
    }
    // Another level, or another PC.
    void restart() {
        interrupted();
        m_held = 0.0;
    }

    // A frame of play: how long it took, the graphics card's own time of it (0: not known yet, not
    // counted) and the screen's rate (0: not known).
    Verdict frame(float frame_ms, float gpu_ms, u32 refresh_hz) {
        if (!(frame_ms > 0.0f) || !(gpu_ms > 0.0f)) return Verdict::watching;
        // (A frame of a second is no frame rate: something else held the program.)
        const double seconds = std::min(static_cast<double>(frame_ms) / 1000.0, 1.0);
        if (m_settled < k_settle_seconds) {
            m_settled += seconds;
            return Verdict::watching;
        }
        const float rate = refresh_hz != 0 ? std::min(k_most_rate, static_cast<float>(refresh_hz)) : k_most_rate;
        const float budget = 1000.0f / rate;
        // (Both: a frame waiting for the display ends a little early or late, and a card with little
        // to do runs slower to save power, so its time alone can near the budget at a steady 60.)
        ++m_frames;
        if (gpu_ms > budget && frame_ms > 1.1f * budget) ++m_over;
        m_window += seconds;
        if (m_window < k_window_seconds) return Verdict::watching;
        const bool slow = 2 * m_over > m_frames;
        const double counted = m_window;
        begin_window();
        if (slow) {
            m_held = 0.0;
            if (++m_slow < k_slow_windows) return Verdict::watching;
            restart();
            return Verdict::too_slow;
        }
        m_slow = 0;
        m_held += counted;
        return m_held >= k_held_seconds ? Verdict::holds : Verdict::watching;
    }

private:
    void begin_window() {
        m_window = 0.0;
        m_frames = m_over = 0;
    }
    double m_settled = 0.0, m_window = 0.0, m_held = 0.0;
    u32 m_frames = 0, m_over = 0, m_slow = 0;
};

} // namespace giant::editor
