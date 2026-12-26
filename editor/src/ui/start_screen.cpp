#include "start_screen.h"

#include "../editor_layout.h"
#include "imgui_layer.h"
#include "look.h"
#include "soft_ui.h"

#include "giant/core/log.h"

#include <imgui.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <utility>

namespace giant::editor {

StartScreen::StartScreen(platform::Window& window, std::string title, bool game, bool drawn)
    : m_window(window), m_title(std::move(title)), m_game(game), m_drawn(drawn) {}

StartScreen::~StartScreen() {
    if (m_ui == nullptr) return;
    m_window.end_pixels();
    char text[96];
    std::snprintf(text, sizeof(text), "the start screen drew %u frames; the longest wait for one was %.2f s", m_frames, m_longest_wait);
    log_info("editor", text);
}

std::string start_screen_count(const rhi::PipelineProgress& progress) {
    // (Percent, not "119 of 128": the few that are left can be most of the work.)
    char text[64];
    std::snprintf(text, sizeof(text), "%.0f%%, %.0f s", std::floor(std::clamp(progress.fraction, 0.0f, 1.0f) * 100.0f),
                  std::floor(progress.seconds));
    return text;
}

const char* start_screen_note(bool game) {
    return game ? "This takes up to a minute the first time, and after an update of the game or the graphics driver.\n"
                  "Later starts skip it."
                : "This takes up to a minute the first time, and after a new build or graphics driver.\n"
                  "Later starts skip it.";
}

bool StartScreen::show(const rhi::PipelineProgress& progress) {
    const auto now = std::chrono::steady_clock::now();
    if (m_called.time_since_epoch().count() != 0) {
        m_longest_wait = std::max(m_longest_wait, std::chrono::duration<double>(now - m_called).count());
    }
    if (!m_window.poll_events()) m_closed = true;
    // (Its title bar or border held: Windows keeps the call until it is let go, which is no wait of ours.)
    m_called = m_window.take_handled() ? std::chrono::steady_clock::now() : now;
    if (!m_drawn || m_failed || progress.seconds < k_shown_after_seconds) return !m_closed;
    // Twenty times a second is plenty for a bar, and leaves the processor to the compiling.
    const bool first = m_ui == nullptr;
    const std::chrono::duration<float> since = now - m_last;
    if (!first && since.count() < 1.0f / 20.0f && progress.done < progress.total) return !m_closed;
    if (m_window.minimized()) return !m_closed;
    if (first) {
        log_info("editor", "the start screen is up while the graphics driver compiles the shaders (its null device only holds its fonts)");
        rhi::DeviceDesc desc;
        desc.backend = rhi::Backend::null;
        m_device = rhi::create_device(desc);
        if (m_device != nullptr) m_ui = ImGuiLayer::create(m_window, *m_device, nullptr);
        if (m_ui == nullptr) {
            m_failed = true; // (the start goes on without)
            return !m_closed;
        }
    }
    draw(progress, first ? 1.0f / 20.0f : since.count());
    m_last = std::chrono::steady_clock::now(); // (after it: the first makes the fonts)
    return !m_closed;
}

void StartScreen::draw(const rhi::PipelineProgress& progress, float delta_seconds) {
    const std::vector<platform::InputEvent> input = m_window.take_input_events();
    for (const platform::InputEvent& e : input) {
        using Type = platform::InputEvent::Type;
        if (e.type == Type::focus || e.type == Type::file_dropped) m_kept.push_back(e);
    }
    // As large as the editor's panels are in a window this high.
    const float scale = EditorLayout::auto_ui_scale(static_cast<float>(m_window.point_height()));
    m_ui->set_ui_scale(scale);
    m_ui->begin_frame(delta_seconds, input);
    const ImGuiViewport* view = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(view->Pos);
    ImGui::SetNextWindowSize(view->Size);
    ImGui::Begin("##start", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoDocking |
                     ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoBackground);
    const float width = std::min(520.0f * scale, view->Size.x * 0.8f);
    const float left = (view->Size.x - width) * 0.5f;
    const auto line = [&](const char* text, const ImVec4& color) {
        ImGui::SetCursorPosX(left);
        ImGui::PushTextWrapPos(left + width);
        ImGui::PushStyleColor(ImGuiCol_Text, color);
        ImGui::TextUnformatted(text);
        ImGui::PopStyleColor();
        ImGui::PopTextWrapPos();
    };
    ImGui::SetCursorPosY(std::max(view->Size.y * 0.5f - 90.0f * scale, 8.0f * scale));
    ImGui::PushFont(look().bold_font, 26.0f);
    line(m_title.c_str(), look().text);
    ImGui::PopFont();
    ImGui::Spacing();
    line("Getting the graphics ready for this PC", look().text2);
    ImGui::Spacing();
    ImGui::SetCursorPosX(left);
    ImGui::ProgressBar(std::clamp(progress.fraction, 0.0f, 1.0f), ImVec2(width, 8.0f * scale), "");
    ImGui::Spacing();
    line(start_screen_count(progress).c_str(), look().text3);
    line(start_screen_note(m_game), look().text3);
    ImGui::End();
    m_ui->end_frame();

    // The new glyphs into the fonts' texture, then all of it by the processor.
    if (rhi::CommandList* cmd = m_device->begin_frame(nullptr); cmd != nullptr) {
        m_ui->upload_textures();
        m_device->end_frame();
    }
    const u32 width_px = m_window.pixel_width(), height_px = m_window.pixel_height();
    const Rgb back = theme_colors(m_ui->theme().theme).app;
    m_pixels.assign(usize{width_px} * height_px, (u32{back.r} << 16) | (u32{back.g} << 8) | u32{back.b});
    rhi::TextureId held = 0;
    SoftTexture read;
    std::vector<u8> texels;
    draw_ui_soft(m_ui->frame(), [&](rhi::TextureId id) {
        if (id != held) {
            held = id;
            read = {};
            const rhi::TextureHandle handle = rhi::texture_from_ui_id(id);
            const rhi::TextureDesc* desc = m_device->describe(handle);
            if (desc != nullptr && m_device->read_texture_into(handle, texels)) read = {desc->width, desc->height, texels};
        }
        return read;
    }, m_pixels, width_px, height_px);
    if (!m_window.show_pixels(m_pixels, width_px, height_px)) return; // (resized just now: the next is tried)
    ++m_frames;
}

} // namespace giant::editor
