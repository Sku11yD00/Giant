#include "start_screen.h"

#include "../editor_layout.h"
#include "imgui_layer.h"
#include "look.h"

#include "giant/core/log.h"

#include <imgui.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <utility>

namespace giant::editor {

StartScreen::StartScreen(platform::Window& window, rhi::Device& device, rhi::SwapChain& swap_chain, std::string title,
                         bool game, bool drawn)
    : m_window(window), m_device(device), m_swap_chain(swap_chain), m_title(std::move(title)), m_game(game),
      m_drawn(drawn) {}

StartScreen::~StartScreen() {
    if (m_frames == 0) return;
    char text[160];
    std::snprintf(text, sizeof(text), "the start screen drew %u frames; the longest took %.2f s (%.2f s of it to record, %.2f s to show)",
                  m_frames, m_longest_record + m_longest_present, m_longest_record, m_longest_present);
    log_info("editor", text); // (a driver busy compiling can hold the window's own frames up)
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
    if (!m_window.poll_events()) m_closed = true;
    if (!m_drawn || m_failed || progress.seconds < k_shown_after_seconds) return !m_closed;
    // Thirty times a second is plenty for a bar, and leaves the processor to the compiling.
    const auto now = std::chrono::steady_clock::now();
    const bool first = m_ui == nullptr;
    const std::chrono::duration<float> since = now - m_last;
    if (!first && since.count() < 1.0f / 30.0f && progress.done < progress.total) return !m_closed;
    if (m_window.minimized() || m_device.device_lost()) return !m_closed;
    if (first) {
        m_ui = ImGuiLayer::create(m_window, m_device, nullptr);
        if (m_ui == nullptr) {
            m_failed = true; // (the start goes on without)
            return !m_closed;
        }
    }
    draw(progress, first ? 1.0f / 30.0f : since.count());
    m_last = std::chrono::steady_clock::now(); // (after it: the first makes the fonts)
    return !m_closed;
}

void StartScreen::draw(const rhi::PipelineProgress& progress, float delta_seconds) {
    if (m_window.take_resized()) m_swap_chain.resize(m_window.pixel_width(), m_window.pixel_height());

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
    ImGui::PushStyleColor(ImGuiCol_WindowBg, ImGui::GetStyleColorVec4(ImGuiCol_TitleBg));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 0.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
    ImGui::Begin("##start", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoDocking |
                     ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoInputs);
    ImGui::PopStyleVar(2);
    ImGui::PopStyleColor();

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

    const auto began = std::chrono::steady_clock::now();
    rhi::CommandList* cmd = m_device.begin_frame(&m_swap_chain);
    if (cmd == nullptr) {
        // (Back buffers a resize could not make: asked for again, as the main loop does.)
        if (!m_device.device_lost()) m_swap_chain.resize(m_window.pixel_width(), m_window.pixel_height());
        return;
    }
    const rhi::TextureHandle target = m_swap_chain.current_texture();
    rhi::RenderPassDesc clear;
    clear.colors[0] = {target, rhi::LoadOp::clear, rhi::Color{0.02f, 0.02f, 0.025f, 1.0f}};
    cmd->begin_render_pass(clear);
    cmd->end_render_pass();
    m_ui->upload_textures();
    cmd->draw_ui(target, m_ui->frame());
    m_ui->after_draw(*cmd);
    const auto recorded = std::chrono::steady_clock::now();
    m_device.end_frame();
    const double record = std::chrono::duration<double>(recorded - began).count();
    const double present = std::chrono::duration<double>(std::chrono::steady_clock::now() - recorded).count();
    if (record + present > m_longest_record + m_longest_present) {
        m_longest_record = record;
        m_longest_present = present;
    }
    if (m_frames++ == 0) {
        log_info("editor", "the start screen is up while the graphics driver compiles the shaders");
    }
}

} // namespace giant::editor
