// The GPU passes as the Engine panel lists them, in rows that hold still.
//
// A frame's timings (Device::gpu_timings) name only the passes that ran in it, and some run in
// some frames only (skinning when a pose changed, mirrors, water, skin relief...), so a list of
// each frame's own jumped a row up and down many times a second (the owner's PC, 2026-12-12,
// paused in the sandbox). Here every pass seen lately keeps its row, in the order the passes
// run; one not run this frame shows 0 ms, and one not run for `keep_frames` frames goes.
#pragma once

#include "giant/core/types.h"
#include "giant/rhi/rhi.h"

#include <algorithm>
#include <cstddef>
#include <string>
#include <vector>

namespace giant::editor {

struct ShownPass {
    std::string name;
    float ms = 0.0f;
    u64 seen = 0; // the frame it last ran in
};

// `now`: this frame's passes (gpu_passes: each name once, in the order they ran); `frame`: a
// count that goes up by one a frame.
inline void steady_passes(std::vector<ShownPass>& shown, const std::vector<rhi::GpuTiming>& now, u64 frame,
                          u64 keep_frames) {
    for (ShownPass& row : shown) row.ms = 0.0f;
    usize after = 0; // a new pass goes after the last of this frame's found or added (or first)
    for (const rhi::GpuTiming& pass : now) {
        const auto found = std::find_if(shown.begin(), shown.end(), [&pass](const ShownPass& r) { return r.name == pass.name; });
        if (found != shown.end()) {
            found->ms = pass.ms;
            found->seen = frame;
            after = static_cast<usize>(found - shown.begin()) + 1;
        } else {
            shown.insert(shown.begin() + static_cast<std::ptrdiff_t>(std::min(after, shown.size())),
                         ShownPass{pass.name, pass.ms, frame});
            ++after;
        }
    }
    std::erase_if(shown, [&](const ShownPass& r) { return frame - r.seen > keep_frames; });
}

} // namespace giant::editor
