// Whether this PC holds the graphics level picked for it: a game on Auto is
// watched as it is played, in stretches of k_window_seconds. One is slow when
// its frames took longer than a frame has (60 a second, or the screen's rate if
// lower) and the graphics card was what filled them; k_slow_windows of those in
// a row are too slow. One that kept the rate counts as held; one slow for
// another reason (the CPU, a driver's cap at 30) is neither, as a lower level
// would not mend it. A hitch, a loading or one heavy place is not too slow.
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
    static constexpr float k_kept = 1.03f;          // of a frame's time, on average: the rate was kept
    static constexpr float k_card_share = 0.85f;    // of the frames' time: the card is what they waited for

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
        // (A hitch weighs as three frames at most, its card's share kept.)
        const float weighed = std::min(frame_ms, 3.0f * budget);
        ++m_frames;
        m_frame_ms += static_cast<double>(weighed);
        m_gpu_ms += static_cast<double>(gpu_ms) * static_cast<double>(weighed) / static_cast<double>(frame_ms);
        m_window += seconds;
        if (m_window < k_window_seconds) return Verdict::watching;
        // (Averages: a display's rate can make frames of one and two refreshes by turns. The card's
        // time by itself says little: one with little to do runs slower to save power.)
        const bool kept = m_frame_ms <= static_cast<double>(k_kept * budget) * m_frames;
        const bool slow = !kept && m_gpu_ms > static_cast<double>(k_card_share) * m_frame_ms;
        const double counted = m_window;
        begin_window();
        if (slow) {
            m_held = 0.0;
            if (++m_slow < k_slow_windows) return Verdict::watching;
            restart();
            return Verdict::too_slow;
        }
        m_slow = 0;
        if (kept) m_held += counted;
        return m_held >= k_held_seconds ? Verdict::holds : Verdict::watching;
    }

private:
    void begin_window() {
        m_window = m_frame_ms = m_gpu_ms = 0.0;
        m_frames = 0;
    }
    double m_settled = 0.0, m_window = 0.0, m_held = 0.0;
    double m_frame_ms = 0.0, m_gpu_ms = 0.0; // summed over the stretch
    u32 m_frames = 0, m_slow = 0;
};

} // namespace giant::editor
