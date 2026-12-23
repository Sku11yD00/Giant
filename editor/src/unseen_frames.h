// Frames nobody sees: whether the main loop goes on drawing them behind a
// minimised window, or idles there.
#pragma once

namespace giant::editor {

// How long after an MCP client's last message its frames still go on behind a minimised window: a
// gate or a probe asks many times a second, an assistant at work every few seconds; a client that
// has said nothing for this long is not waiting on frames, and the editor rests until it speaks.
inline constexpr double k_unseen_mcp_quiet_seconds = 60.0;

struct MinimisedWindow {
    bool has_size = false;     // its pixel size is not zero (an image can be drawn for it)
    bool mcp_client = false;   // one is connected
    double mcp_quiet_seconds = 0.0; // since its last message
    bool chat_busy = false;    // the in-editor assistant is at work (its commands wait on frames too)
    bool exporting = false;    // a cutscene export is taking its frames
    bool frames_asked = false; // --frames: the run ends by its count of frames
};

// A minimised window's frames go on unseen while something that waits on frames drives the editor;
// with nobody driving it, it idles (no GPU or CPU spent where nothing is shown, and a game minimised
// by its player stands still).
inline bool unseen_frames_wanted(const MinimisedWindow& w) {
    if (!w.has_size) return false;
    return (w.mcp_client && w.mcp_quiet_seconds < k_unseen_mcp_quiet_seconds) || w.chat_busy || w.exporting || w.frames_asked;
}

} // namespace giant::editor
