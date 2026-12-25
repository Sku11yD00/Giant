// The arithmetic of the editor's three bars (panels.cpp), kept apart from
// ImGui so it can be tested: where the toolbar's groups go as the window
// narrows, and the status bar's numbers as text.
#pragma once

#include "giant/core/types.h"

#include <string>

namespace giant::editor {

// The toolbar's three groups on one row (all in points, from the window's
// left): the left group ends at `left_end`, the middle one (`middle` wide) is
// centred on `centre` (the window's middle), the right one (`right` wide) is
// against `end` (where the row's content ends). A group
// never overlaps the one before it (at least `gap` between): in a narrow
// window the middle one moves right of the left one, and the right one right
// of the middle one (past the row's end when even that does not fit).
struct BarPlaces {
    float middle = 0.0f; // where the middle group starts
    float right = 0.0f;  // where the right group starts
};
BarPlaces place_bar_groups(float centre, float end, float left_end, float middle, float right, float gap);

// What the status bar's right end says about the frame: "UI 0.31 ms   GPU 6.2 ms   VRAM 3.1 / 12.0 GB
// 8.33 ms  120 fps". A GPU time or memory of 0 (not known: the null device) is left out.
struct FrameNumbers {
    float frame_ms = 0.0f;  // the frame, averaged
    float gpu_ms = 0.0f;    // the GPU's frame
    float ui_ms = 0.0f;     // the panels' part of the main thread
    u64 vram_used = 0;      // bytes
    u64 vram_budget = 0;    // bytes
};
std::string frame_numbers_text(const FrameNumbers& n);

} // namespace giant::editor
