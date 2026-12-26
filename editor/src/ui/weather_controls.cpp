#include "weather_controls.h"

#include "icons.h"
#include "look.h"

#include "giant/world/weather.h"

#include <imgui.h>

#include <algorithm>
#include <cctype>
#include <string>
#include <vector>

namespace giant::editor {

namespace {

// (A preset without a line here shows its name alone.)
const char* preset_icon(std::string_view name) {
    struct Named {
        std::string_view name;
        const char* icon;
    };
    static constexpr Named k_icons[] = {
        {"clear", icons::sun},         {"fair", icons::sun},   {"cloudy", icons::cloud},    {"overcast", icons::cloud},
        {"rain", icons::droplet},      {"storm", icons::zap},  {"thunderheads", icons::zap}, {"snow", icons::snowflake},
        {"blizzard", icons::snowflake}, {"fog", icons::cloud}, {"arctic", icons::snowflake}, {"sandstorm", icons::wind},
    };
    for (const Named& n : k_icons) {
        if (n.name == name) return n.icon;
    }
    return "";
}

} // namespace

std::optional<std::string_view> weather_preset_buttons(const char* note) {
    const float gap = ImGui::GetStyle().ItemSpacing.x;
    const float room = ImGui::GetContentRegionAvail().x;
    const auto names = world::weather_preset_names();
    float widest = 0.0f;
    std::vector<std::string> labels;
    for (const std::string_view name : names) {
        std::string shown(name);
        shown[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(shown[0])));
        std::string label = std::string(preset_icon(name)) + "  " + shown + "###" + std::string(name);
        widest = std::max(widest, ImGui::CalcTextSize(label.c_str(), nullptr, true).x);
        labels.push_back(std::move(label));
    }
    widest += 2.0f * ImGui::GetStyle().FramePadding.x;
    const int across = std::max(static_cast<int>((room + gap) / (widest + gap)), 1);
    const float width = std::max((room - gap * static_cast<float>(across - 1)) / static_cast<float>(across), 1.0f);
    std::optional<std::string_view> picked;
    for (usize i = 0; i < labels.size(); ++i) {
        if (static_cast<int>(i) % across != 0) ImGui::SameLine();
        if (ImGui::Button(labels[i].c_str(), ImVec2(width, 0.0f))) picked = names[i];
        item_note(note);
    }
    return picked;
}

float weather_slider_width() {
    const float room = ImGui::GetContentRegionAvail().x;
    return std::max(room - ImGui::CalcTextSize("Cloud thickness").x - ImGui::GetStyle().ItemInnerSpacing.x, room * 0.3f);
}

void beside(const char* label) {
    const ImGuiStyle& style = ImGui::GetStyle();
    const float wide = ImGui::GetFrameHeight() + style.ItemInnerSpacing.x + ImGui::CalcTextSize(label).x; // (the widest of the three)
    const float end = ImGui::GetItemRectMax().x + style.ItemSpacing.x + std::max(wide, ImGui::CalcTextSize(label).x + 2.0f * style.FramePadding.x);
    if (end <= ImGui::GetCursorScreenPos().x + ImGui::GetContentRegionAvail().x) ImGui::SameLine();
}

} // namespace giant::editor
