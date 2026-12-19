// The Profiler panel (Debug > Profiler; Unity's and Godot's profilers): the
// frames the profiler keeps (profiler.h) as bars, newest on the right, each
// split by what the main thread spent it on (the render recording, the
// simulation, the world's streaming and meshes, the editor and its panels,
// the GPU waits and present, the rest), lines at 60 and 30 frames a
// second, hitches capped red. Hover a bar for its frame; click one to see
// its phases and GPU passes, longest first. The hitches caught are listed
// below it: pick one to see it and the frames around it. Pause, Clear and
// Save (a Chrome trace: save_profile) run their commands after the panel
// has drawn. It draws only what is shown: no copy of the frames a frame.
#pragma once

#include "../editor_commands.h"

#include "giant/ai/commands.h"

#include <optional>
#include <string>

namespace giant::editor {

class ProfilerPanel {
public:
    ProfilerPanel(ai::CommandRegistry& commands, EditorState& state);

    static constexpr const char* k_name = "Profiler";
    void draw();

    // Which of the frame's main-thread phases a bar's part is (the top-level ones only).
    enum class Part : u8 { render, simulation, world, editor, gpu_wait, other, count };
    static Part part_of(usize phase);
    static const char* part_name(Part part);

private:
    void draw_frame_details();
    ai::CommandRegistry& m_commands;
    EditorState& m_state;
    std::optional<u64> m_picked;       // the frame looked at (by index)
    std::optional<u64> m_capture;      // ...in the capture of the hitch at this frame (else among the frames kept)
    std::string m_queued_command;      // run after the panel has drawn
    ai::Json m_queued_args;
    std::string m_message;             // what the last button did
};

} // namespace giant::editor
