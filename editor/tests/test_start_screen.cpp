// The start screen (ui/start_screen.h): the bar while the renderer's pipelines are made on a PC's
// first start. Hidden window and null device: what it draws is looked at on the PC.
#include "../src/ui/soft_ui.h"
#include "../src/ui/start_screen.h"

#include "giant/render/renderer.h"
#include "giant_test.h"

#include <SDL3/SDL.h> // (synthetic window events)

#include <algorithm>
#include <chrono>
#include <span>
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

GIANT_TEST("editor: a quick start shows no start screen, a slow one draws its bar") {
    Screen s;
    GIANT_CHECK(s.ok());
    if (!s.ok()) return;
    {
        StartScreen quick(*s.window, "Test Game", true, true);
        GIANT_CHECK(quick.show(at(0, 10, 0.0)));
        GIANT_CHECK(quick.show(at(10, 10, 0.3)));
        GIANT_CHECK(quick.frames_drawn() == 0);

        StartScreen slow(*s.window, "Test Game", true, true);
        GIANT_CHECK(slow.show(at(1, 10, 1.0)));
        GIANT_CHECK(slow.frames_drawn() == 1);
        GIANT_CHECK(slow.show(at(1, 10, 1.001))); // (called far oftener than it draws)
        GIANT_CHECK(slow.frames_drawn() == 1);
        std::this_thread::sleep_for(std::chrono::milliseconds(60));
        GIANT_CHECK(slow.show(at(4, 10, 2.0)));
        GIANT_CHECK(slow.frames_drawn() == 2);
        GIANT_CHECK(slow.show(at(10, 10, 2.01))); // the last is always drawn: the bar ends full
        GIANT_CHECK(slow.frames_drawn() == 3);
        GIANT_CHECK(!slow.closed());
        // Drawn: mostly the background, with letters and a bar on it, full to its end.
        const std::span<const u32> p = slow.pixels();
        GIANT_CHECK(p.size() == usize{800} * 450);
        if (p.size() == usize{800} * 450) {
            const u32 back = p[0];
            usize other = 0, widest = 0;
            for (usize y = 0; y < 450; ++y) {
                usize run = 0;
                for (usize x = 0; x < 800; ++x) {
                    const u32 c = p[y * 800 + x];
                    other += c != back ? 1u : 0u;
                    run = c != back && x > 0 && c == p[y * 800 + x - 1] ? run + 1 : 0;
                    widest = std::max(widest, run);
                }
            }
            GIANT_CHECK(other > 3000 && other < 40000); // (its text and bar)
            GIANT_CHECK(widest > 480 && widest < 540);  // (the bar)
        }

        StartScreen unseen(*s.window, "Test Game", false, false);
        GIANT_CHECK(unseen.show(at(1, 10, 5.0)));
        GIANT_CHECK(unseen.frames_drawn() == 0);
    }
}

GIANT_TEST("editor: the start screen's words") {
    GIANT_CHECK(start_screen_count(at(41, 100, 23.9)) == "41%, 23 s");
    GIANT_CHECK(start_screen_count(at(999, 1000, 23.4)) == "99%, 23 s"); // (never 100 before it is)
    GIANT_CHECK(std::string(start_screen_note(true)).find("update of the game") != std::string::npos);
    GIANT_CHECK(std::string(start_screen_note(false)).find("game") == std::string::npos);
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
    StartScreen screen(*s.window, "Test", false, true);
    SDL_PushEvent(&focus);
    GIANT_CHECK(screen.show(at(1, 10, 1.0)));
    const auto kept = screen.take_kept_input();
    GIANT_CHECK(!kept.empty() && kept.back().type == platform::InputEvent::Type::focus && !kept.back().down);
    GIANT_CHECK(screen.take_kept_input().empty());
    // Closing it is seen, before it is shown too, and stays seen.
    StartScreen early(*s.window, "Test", false, true);
    SDL_Event close{};
    close.type = SDL_EVENT_WINDOW_CLOSE_REQUESTED;
    close.window.windowID = s.window->sdl_window_id_for_tests();
    SDL_PushEvent(&close);
    GIANT_CHECK(!early.show(at(0, 10, 0.1)) && early.closed());
    GIANT_CHECK(!early.show(at(1, 10, 1.0)) && early.frames_drawn() == 1);
}

GIANT_TEST("editor: a UI drawn by the processor: each pixel once, blended, clipped, textures read between their texels") {
    // Two triangles, one square of 8 x 8 half-clear red over blue: no line where they meet.
    const auto red = [](float x, float y, float u, float v) { return rhi::UiVertex{x, y, u, v, 0x800000FFu}; };
    const std::vector<rhi::UiVertex> v{red(2, 2, 0, 0), red(10, 2, 1, 0), red(10, 10, 1, 1), red(2, 10, 0, 1)};
    const std::vector<u32> square{0, 1, 2, 0, 2, 3}, beyond{0, 1, 9};
    rhi::UiDrawCommand cmd;
    cmd.index_count = 6;
    cmd.clip_max_x = 16.0f;
    cmd.clip_max_y = 6.0f; // (its lower half cut off)
    cmd.texture = 1;
    std::vector<rhi::UiDrawList> lists{{v, square, {&cmd, 1}}};
    const std::vector<u8> white{255, 255, 255, 255}, ramp{0, 0, 0, 255, 255, 255, 255, 255};
    std::vector<u32> p(256, 0x000000FFu);
    draw_ui_soft({lists}, [&](rhi::TextureId) { return SoftTexture{1, 1, white}; }, p, 16, 16);
    usize wrong = 0;
    for (usize y = 0; y < 16; ++y) {
        for (usize x = 0; x < 16; ++x) {
            const bool in = x >= 2 && x < 10 && y >= 2 && y < 6;
            wrong += p[y * 16 + x] != (in ? 0x0080007Fu : 0x000000FFu) ? 1u : 0u;
        }
    }
    GIANT_CHECK(wrong == 0);
    // A texture of a black and a white texel: a ramp between their middles.
    std::fill(p.begin(), p.end(), 0u);
    draw_ui_soft({lists}, [&](rhi::TextureId) { return SoftTexture{2, 1, ramp}; }, p, 16, 16);
    const auto r = [&](usize x) { return p[3 * 16 + x] >> 16; };
    GIANT_CHECK(r(2) == 0 && r(9) == 0x80 && r(5) < r(6) && r(4) > 0 && r(4) < r(5));
    // Things that are not there draw nothing.
    const std::vector<u32> before = p;
    draw_ui_soft({lists}, [](rhi::TextureId) { return SoftTexture{}; }, p, 16, 16);
    lists[0].indices = beyond;
    draw_ui_soft({lists}, [&](rhi::TextureId) { return SoftTexture{1, 1, white}; }, p, 16, 16);
    GIANT_CHECK(p == before);
}
