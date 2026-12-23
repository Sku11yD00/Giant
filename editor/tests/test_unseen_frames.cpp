// Whether a minimised window's frames go on unseen (unseen_frames.h).
#include "../src/unseen_frames.h"

#include "giant_test.h"

using namespace giant::editor;

GIANT_TEST("unseen frames: a minimised window idles with nobody driving it, and goes on for what waits on frames") {
    MinimisedWindow w;
    w.has_size = true;
    GIANT_CHECK(!unseen_frames_wanted(w)); // (a person minimised it; a game minimised by its player)
    // An MCP client that speaks: a gate, a probe, an assistant.
    w.mcp_client = true;
    w.mcp_quiet_seconds = 0.5;
    GIANT_CHECK(unseen_frames_wanted(w));
    // One that has said nothing for a long while waits on no frame: at rest until it speaks again.
    w.mcp_quiet_seconds = k_unseen_mcp_quiet_seconds + 1.0;
    GIANT_CHECK(!unseen_frames_wanted(w));
    w.mcp_quiet_seconds = 0.0;
    GIANT_CHECK(unseen_frames_wanted(w));
    // The in-editor assistant at work, an export taking frames, a run counted in frames: each alone.
    for (int which = 0; which < 3; ++which) {
        MinimisedWindow alone;
        alone.has_size = true;
        (which == 0 ? alone.chat_busy : which == 1 ? alone.exporting : alone.frames_asked) = true;
        GIANT_CHECK(unseen_frames_wanted(alone));
        alone.has_size = false; // (no size: nothing to draw an image for)
        GIANT_CHECK(!unseen_frames_wanted(alone));
    }
}
