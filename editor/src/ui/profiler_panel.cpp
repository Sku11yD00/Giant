#include "profiler_panel.h"

#include "../profiler.h"
#include "setting_tips.h"

#include <imgui.h>

#include <algorithm>
#include <array>
#include <cstdio>
#include <utility>
#include <vector>

namespace giant::editor {

namespace {

constexpr std::array<ImU32, static_cast<usize>(ProfilerPanel::Part::count)> k_part_colours = {
    IM_COL32(86, 156, 214, 255),  // render
    IM_COL32(220, 160, 70, 255),  // simulation
    IM_COL32(110, 190, 120, 255), // world
    IM_COL32(170, 120, 210, 255), // editor
    IM_COL32(120, 120, 130, 255), // gpu wait
    IM_COL32(200, 200, 200, 255), // other
};

} // namespace

ProfilerPanel::ProfilerPanel(ai::CommandRegistry& commands, EditorState& state) : m_commands(commands), m_state(state) {}

ProfilerPanel::Part ProfilerPanel::part_of(usize phase) {
    switch (static_cast<FramePhase>(phase)) {
    case FramePhase::render: return Part::render;
    case FramePhase::physics:
    case FramePhase::animation:
    case FramePhase::cloth:
    case FramePhase::effects:
    case FramePhase::weather:
    case FramePhase::nav:
    case FramePhase::audio:
    case FramePhase::travel:
    case FramePhase::senses:
    case FramePhase::routines:
    case FramePhase::people: return Part::simulation;
    case FramePhase::terrain:
    case FramePhase::far_ground:
    case FramePhase::scatter:
    case FramePhase::scene:
    case FramePhase::streaming: return Part::world;
    case FramePhase::events:
    case FramePhase::mcp:
    case FramePhase::scripts:
    case FramePhase::ui:
    case FramePhase::ui_draw: return Part::editor;
    case FramePhase::begin_frame:
    case FramePhase::end_frame: return Part::gpu_wait;
    default: return Part::other;
    }
}

const char* ProfilerPanel::part_name(Part part) {
    constexpr std::array<const char*, static_cast<usize>(Part::count)> names = {
        "render", "simulation", "world", "editor", "GPU wait, present", "other"};
    return names[static_cast<usize>(part)];
}

void ProfilerPanel::draw() {
    if (m_state.profiler == nullptr) {
        ImGui::TextUnformatted("No profiler here.");
        return;
    }
    const Profiler& p = *m_state.profiler;
    // The buttons: their commands after the panel has drawn.
    if (ImGui::Button(p.paused() ? "Resume" : "Pause")) {
        m_queued_command = "set_profiler";
        m_queued_args = {{"paused", !p.paused()}};
    }
    ImGui::SameLine();
    if (ImGui::Button("Clear")) {
        m_queued_command = "set_profiler";
        m_queued_args = {{"clear", true}};
    }
    ImGui::SameLine();
    if (ImGui::Button("Save trace")) {
        m_queued_command = "save_profile";
        const std::optional<usize> at = m_capture ? p.capture_of(*m_capture) : std::nullopt;
        m_queued_args = at ? ai::Json{{"path", "giant_profile.json"}, {"hitch", *at}} : ai::Json{{"path", "giant_profile.json"}};
    }
    ImGui::SameLine();
    ImGui::TextDisabled("median %.2f ms, hitch line %.2f ms, %llu hitches", static_cast<double>(p.median_ms()),
                        static_cast<double>(p.line_ms()), static_cast<unsigned long long>(p.hitches()));
    if (!m_message.empty()) ImGui::TextWrapped("%s", m_message.c_str());
    // The legend.
    for (usize k = 0; k < static_cast<usize>(Part::count); ++k) {
        if (k > 0) ImGui::SameLine();
        ImGui::ColorButton(part_name(static_cast<Part>(k)), ImGui::ColorConvertU32ToFloat4(k_part_colours[k]),
                           ImGuiColorEditFlags_NoTooltip | ImGuiColorEditFlags_NoBorder, ImVec2(10, 10));
        ImGui::SameLine();
        ImGui::TextUnformatted(part_name(static_cast<Part>(k)));
    }

    // The bars: as many of the newest frames as fit, 2 px each (or wider when fewer are kept).
    const float width = std::max(ImGui::GetContentRegionAvail().x, 100.0f);
    const float height = std::clamp(ImGui::GetTextLineHeight() * 8.0f, 80.0f, 240.0f);
    const ImVec2 origin = ImGui::GetCursorScreenPos();
    ImGui::InvisibleButton("frames", ImVec2(width, height));
    const bool hovered = ImGui::IsItemHovered();
    ImDrawList* draw = ImGui::GetWindowDrawList();
    draw->AddRectFilled(origin, ImVec2(origin.x + width, origin.y + height), IM_COL32(20, 20, 24, 255));
    const usize kept = p.size();
    const float bar = kept > 0 ? std::max(2.0f, width / static_cast<float>(kept)) : 2.0f;
    // (when bars are wider than 2 px, every frame kept fits; else as many as fit)
    const usize shown = bar > 2.0f ? kept : std::min(kept, static_cast<usize>(width / bar));
    float top_ms = 1000.0f / 30.0f; // (30 frames a second at least on the scale)
    for (usize i = kept - shown; i < kept; ++i) top_ms = std::max(top_ms, p.frame(i).ms);
    top_ms = std::min(top_ms, 250.0f);
    const auto y_of = [&](float ms) { return origin.y + height - height * std::min(ms / top_ms, 1.0f); };
    for (const float line : {1000.0f / 60.0f, 1000.0f / 30.0f}) {
        draw->AddLine(ImVec2(origin.x, y_of(line)), ImVec2(origin.x + width, y_of(line)), IM_COL32(255, 255, 255, 50));
    }
    std::optional<usize> under;
    const float mouse_x = ImGui::GetIO().MousePos.x;
    for (usize s = 0; s < shown; ++s) {
        const usize i = kept - shown + s;
        const Profiler::Frame& f = p.frame(i);
        const float x0 = origin.x + width - static_cast<float>(shown - s) * bar;
        const float x1 = x0 + bar - (bar > 3.0f ? 1.0f : 0.0f);
        std::array<float, static_cast<usize>(Part::count)> parts{};
        float summed = 0.0f;
        for (usize ph = 0; ph < k_frame_render_parts; ++ph) {
            parts[static_cast<usize>(part_of(ph))] += f.phases[ph];
            summed += f.phases[ph];
        }
        parts[static_cast<usize>(Part::other)] += std::max(f.ms - summed, 0.0f); // (between the phases)
        float at = 0.0f;
        for (usize k = 0; k < parts.size(); ++k) {
            if (parts[k] <= 0.0f) continue;
            draw->AddRectFilled(ImVec2(x0, y_of(at + parts[k])), ImVec2(x1, y_of(at)), k_part_colours[k]);
            at += parts[k];
        }
        if (f.hitch) draw->AddRectFilled(ImVec2(x0, y_of(f.ms) - 3.0f), ImVec2(x1, y_of(f.ms)), IM_COL32(240, 60, 50, 255));
        if (m_picked && !m_capture && *m_picked == f.index) {
            draw->AddRect(ImVec2(x0 - 1.0f, origin.y), ImVec2(x1 + 1.0f, origin.y + height), IM_COL32(255, 255, 255, 200));
        }
        if (hovered && mouse_x >= x0 && mouse_x < x0 + bar) under = i;
    }
    if (under) {
        const Profiler::Frame& f = p.frame(*under);
        ImGui::SetTooltip("frame %llu: %.2f ms (CPU %.2f, GPU %.2f of a frame or two before)%s", static_cast<unsigned long long>(f.index),
                          static_cast<double>(f.ms), static_cast<double>(f.cpu_ms), static_cast<double>(f.gpu_ms),
                          f.hitch ? "\nhitch" : "");
        if (ImGui::IsItemClicked()) {
            m_picked = f.index;
            m_capture.reset();
        }
    }

    // The hitches caught.
    if (p.capture_count() > 0 && ImGui::CollapsingHeader("Hitches caught", ImGuiTreeNodeFlags_DefaultOpen)) {
        for (usize c = p.capture_count(); c-- > 0;) {
            const Profiler::Capture& cap = p.capture(c);
            const Profiler::Frame& f = cap.frames[cap.hitch_at];
            char label[160];
            std::snprintf(label, sizeof label, "frame %llu: %.1f ms (line %.1f)##hitch%zu",
                          static_cast<unsigned long long>(cap.index), static_cast<double>(f.ms),
                          static_cast<double>(cap.line_ms), static_cast<usize>(cap.index));
            if (ImGui::Selectable(label, m_capture && *m_capture == cap.index)) {
                m_capture = cap.index;
                m_picked = cap.index;
            }
        }
    }
    draw_frame_details();

    if (!m_queued_command.empty()) {
        const ai::CommandResult r = m_commands.execute(m_queued_command, m_queued_args, {});
        if (!r.ok) m_message = m_queued_command + ": " + r.error;
        else if (m_queued_command == "save_profile") m_message = "Saved " + r.value["path"].get<std::string>() + " (open it in ui.perfetto.dev)";
        else m_message.clear();
        if (m_queued_args.contains("clear")) {
            m_picked.reset();
            m_capture.reset();
        }
        m_queued_command.clear();
    }
}

void ProfilerPanel::draw_frame_details() {
    if (!m_picked) return;
    const Profiler& p = *m_state.profiler;
    // The frame: in the capture picked (it and the frames around it), else among those kept.
    std::vector<const Profiler::Frame*> frames;
    const std::optional<usize> at = m_capture ? p.capture_of(*m_capture) : std::nullopt;
    if (at) {
        for (const Profiler::Frame& f : p.capture(*at).frames) frames.push_back(&f);
    } else if (const Profiler::Frame* f = p.find(*m_picked)) {
        m_capture.reset();
        frames.push_back(f);
    }
    if (frames.empty()) {
        ImGui::TextDisabled("Frame %llu is no longer kept.", static_cast<unsigned long long>(*m_picked));
        return;
    }
    for (const Profiler::Frame* f : frames) {
        char title[96];
        std::snprintf(title, sizeof title, "Frame %llu: %.2f ms%s", static_cast<unsigned long long>(f->index),
                      static_cast<double>(f->ms), f->hitch ? " (hitch)" : "");
        ImGui::SeparatorText(title);
        ImGui::Text("CPU %.2f ms, GPU %.2f ms (of a frame or two before), waits for the GPU %.2f ms%s", static_cast<double>(f->cpu_ms),
                    static_cast<double>(f->gpu_ms), static_cast<double>(f->device.wait_ms),
                    f->window ? " (the window was moved or sized)" : "");
        std::vector<std::pair<float, usize>> phases;
        for (usize i = 0; i < f->phases.size(); ++i)
            if (f->phases[i] > 0.05f) phases.emplace_back(f->phases[i], i);
        std::sort(phases.begin(), phases.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
        char id[32];
        std::snprintf(id, sizeof id, "phases%llu", static_cast<unsigned long long>(f->index));
        if (ImGui::BeginTable(id, 4, ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingFixedFit)) {
            std::vector<std::pair<float, u16>> gpu;
            for (u8 k = 0; k < f->gpu_count; ++k) gpu.emplace_back(f->gpu[k].ms, f->gpu[k].name);
            std::sort(gpu.begin(), gpu.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
            const usize rows = std::max(phases.size(), gpu.size());
            for (usize r = 0; r < rows && r < 24; ++r) {
                ImGui::TableNextRow();
                ImGui::TableNextColumn();
                if (r < phases.size()) ImGui::TextUnformatted(frame_phase_name(phases[r].second).c_str());
                ImGui::TableNextColumn();
                if (r < phases.size()) ImGui::Text("%.3f ms", static_cast<double>(phases[r].first));
                ImGui::TableNextColumn();
                if (r < gpu.size()) ImGui::TextUnformatted(gpu[r].second < p.gpu_names().size() ? p.gpu_names()[gpu[r].second].c_str() : "other");
                ImGui::TableNextColumn();
                if (r < gpu.size()) ImGui::Text("%.3f ms", static_cast<double>(gpu[r].first));
            }
            ImGui::EndTable();
        }
    }
}

} // namespace giant::editor
