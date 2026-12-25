// What the window shows while the renderer's pipelines are made. On a PC's first start (and the
// first after a new graphics driver or a new build) the driver compiles every shader, which can take
// a minute: this draws a bar and keeps the window answering, in the editor and in an exported game.
// A start that is over in a moment, as every later one is, shows none of it.
#pragma once

#include "giant/platform/input.h"
#include "giant/platform/window.h"
#include "giant/rhi/rhi.h"

#include <chrono>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace giant::editor {

class ImGuiLayer;

class StartScreen {
public:
    // Shown once the making has taken this long.
    static constexpr double k_shown_after_seconds = 0.4;

    // `title`: the game's name, or the editor's. `drawn` false (a hidden run): the window's events are
    // looked after, nothing is drawn. All of them must outlive it.
    StartScreen(platform::Window& window, rhi::Device& device, rhi::SwapChain& swap_chain, std::string title,
                bool game, bool drawn);
    ~StartScreen();
    StartScreen(const StartScreen&) = delete;
    StartScreen& operator=(const StartScreen&) = delete;

    // RendererDesc::progress: call it often. Takes the window's events and draws a frame if one is
    // due. False once the window was asked to close.
    bool show(const rhi::PipelineProgress& progress);
    bool closed() const { return m_closed; }
    // The window's focus come or gone and files dropped on it meanwhile, for the first frame after (keys
    // and the mouse are not kept: they were for a window with nothing to press).
    std::vector<platform::InputEvent> take_kept_input() { return std::exchange(m_kept, {}); }
    u32 frames_drawn() const { return m_frames; } // for tests

private:
    void draw(const rhi::PipelineProgress& progress, float delta_seconds);

    platform::Window& m_window;
    rhi::Device& m_device;
    rhi::SwapChain& m_swap_chain;
    std::string m_title;
    bool m_game;
    bool m_drawn;
    bool m_closed = false;
    bool m_failed = false;
    u32 m_frames = 0;
    double m_longest_record = 0.0, m_longest_present = 0.0; // the longest frame, in seconds
    std::vector<platform::InputEvent> m_kept;
    std::unique_ptr<ImGuiLayer> m_ui; // made when it is first shown
    std::chrono::steady_clock::time_point m_last{};
};

// The lines under the bar: how far and how long ("41%, 23 s"), and why.
std::string start_screen_count(const rhi::PipelineProgress& progress);
const char* start_screen_note(bool game);

} // namespace giant::editor
