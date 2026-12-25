// The start screen (ui/start_screen.h): the bar while the renderer's pipelines are made on a PC's
// first start. Hidden window and null device: what it draws is looked at on the PC.
#include "../src/ui/start_screen.h"

#include "giant/render/renderer.h"
#include "giant_test.h"

#include <SDL3/SDL.h> // (synthetic window events)

#include <chrono>
#include <string>
#include <thread>

using namespace giant;
using namespace giant::editor;

namespace {

struct Screen {
    std::unique_ptr<platform::Window> window;
    std::unique_ptr<rhi::Device> device;
    std::unique_ptr<rhi::SwapChain> swap_chain;

    Screen() {
        platform::WindowDesc desc;
        desc.hidden = true;
        desc.width = 800;
        desc.height = 450;
        window = platform::Window::create(desc);
        rhi::DeviceDesc device_desc;
        device_desc.backend = rhi::Backend::null;
        device = rhi::create_device(device_desc);
        rhi::SwapChainDesc sc;
        sc.width = 800;
        sc.height = 450;
        sc.native_window = window != nullptr ? window->native().hwnd : nullptr;
        if (device != nullptr) swap_chain = device->create_swap_chain(sc);
    }
    bool ok() const { return window != nullptr && device != nullptr && swap_chain != nullptr; }
};

rhi::PipelineProgress at(u32 done, u32 total, double seconds) {
    rhi::PipelineProgress p;
    p.done = done;
    p.total = total;
    p.fraction = static_cast<float>(done) / static_cast<float>(total);
    p.seconds = seconds;
    return p;
}

} // namespace

GIANT_TEST("editor: a quick start shows no start screen, a slow one draws its bar and leaves nothing behind") {
    Screen s;
    GIANT_CHECK(s.ok());
    if (!s.ok()) return;
    const usize textures = s.device->live_resources().size();
    {
        StartScreen quick(*s.window, *s.device, *s.swap_chain, "Test Game", true, true);
        GIANT_CHECK(quick.show(at(0, 10, 0.0)));
        GIANT_CHECK(quick.show(at(10, 10, 0.3)));
        GIANT_CHECK(quick.frames_drawn() == 0);

        StartScreen slow(*s.window, *s.device, *s.swap_chain, "Test Game", true, true);
        GIANT_CHECK(slow.show(at(1, 10, 1.0)));
        GIANT_CHECK(slow.frames_drawn() == 1);
        GIANT_CHECK(slow.show(at(1, 10, 1.001))); // (called far oftener than it draws)
        GIANT_CHECK(slow.frames_drawn() == 1);
        std::this_thread::sleep_for(std::chrono::milliseconds(40));
        GIANT_CHECK(slow.show(at(4, 10, 2.0)));
        GIANT_CHECK(slow.frames_drawn() == 2);
        GIANT_CHECK(slow.show(at(10, 10, 2.01))); // the last is always drawn: the bar ends full
        GIANT_CHECK(slow.frames_drawn() == 3);
        GIANT_CHECK(!slow.closed());

        StartScreen unseen(*s.window, *s.device, *s.swap_chain, "Test Game", false, false);
        GIANT_CHECK(unseen.show(at(1, 10, 5.0)));
        GIANT_CHECK(unseen.frames_drawn() == 0);
    }
    // Its font's texture is given back.
    for (u32 i = 0; i < 4; ++i) {
        if (s.device->begin_frame(nullptr) != nullptr) s.device->end_frame();
    }
    GIANT_CHECK(s.device->live_resources().size() == textures);
}

GIANT_TEST("editor: the start screen's words") {
    GIANT_CHECK(start_screen_count(at(41, 118, 23.4)) == "41 of 118, 23 s");
    GIANT_CHECK(std::string(start_screen_note(true, false)).find("update of the game") != std::string::npos);
    GIANT_CHECK(std::string(start_screen_note(false, false)).find("game") == std::string::npos);
    GIANT_CHECK(std::string(start_screen_note(true, true)).find("Closing") == 0);
}

GIANT_TEST("editor: a renderer started behind the start screen works, one stopped halfway gives none") {
    Screen s;
    GIANT_CHECK(s.ok());
    if (!s.ok()) return;
    render::RendererDesc desc;
    u32 calls = 0, total = 0, last = 0;
    float fraction = -1.0f;
    bool rose = true;
    desc.progress = [&](const rhi::PipelineProgress& p) {
        ++calls;
        rose = rose && p.fraction >= fraction && p.done >= last;
        fraction = p.fraction;
        last = p.done;
        total = p.total;
        return true;
    };
    const auto renderer = render::Renderer::create(*s.device, desc);
    GIANT_CHECK(renderer != nullptr);
    GIANT_CHECK(calls > 1 && rose && fraction == 1.0f && last == total && total > 100);

    const usize before = s.device->live_pipelines();
    desc.progress = [](const rhi::PipelineProgress& p) { return p.done < 20; };
    GIANT_CHECK(render::Renderer::create(*s.device, desc) == nullptr);
    for (u32 i = 0; i < 4; ++i) {
        if (s.device->begin_frame(nullptr) != nullptr) s.device->end_frame();
    }
    GIANT_CHECK(s.device->live_pipelines() == before); // (what was made is given back)
}

GIANT_TEST("editor: files dropped and the focus lost behind the start screen still reach the editor") {
    Screen s;
    GIANT_CHECK(s.ok());
    if (!s.ok()) return;
    SDL_Event focus{};
    focus.type = SDL_EVENT_WINDOW_FOCUS_LOST;
    focus.window.windowID = s.window->sdl_window_id_for_tests();
    StartScreen screen(*s.window, *s.device, *s.swap_chain, "Test", false, true);
    SDL_PushEvent(&focus);
    GIANT_CHECK(screen.show(at(1, 10, 1.0)));
    const auto kept = screen.take_kept_input();
    GIANT_CHECK(!kept.empty() && kept.back().type == platform::InputEvent::Type::focus && !kept.back().down);
    GIANT_CHECK(screen.take_kept_input().empty());
    // Closing it is seen, before it is shown too, and stays seen.
    StartScreen early(*s.window, *s.device, *s.swap_chain, "Test", false, true);
    SDL_Event close{};
    close.type = SDL_EVENT_WINDOW_CLOSE_REQUESTED;
    close.window.windowID = s.window->sdl_window_id_for_tests();
    SDL_PushEvent(&close);
    GIANT_CHECK(!early.show(at(0, 10, 0.1)) && early.closed());
    GIANT_CHECK(!early.show(at(1, 10, 1.0)) && early.frames_drawn() == 1);
}
