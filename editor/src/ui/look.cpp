#include "look.h"

#include <algorithm>
#include <cstdarg>

namespace giant::editor {

namespace {

// Main thread only: set as the style is made, read by panels as they draw.
Look g_look = [] {
    Look l;
    l.colors = &theme_colors(l.settings.theme);
    return l;
}();

// A key chip: the keys on a raised pill.
void key_chip(std::string_view keys) {
    const Look& lk = look();
    const ImVec2 size = ImGui::CalcTextSize(keys.data(), keys.data() + keys.size());
    const ImVec2 pad(ImGui::GetFontSize() * 0.35f, ImGui::GetFontSize() * 0.1f);
    const ImVec2 at = ImGui::GetCursorScreenPos();
    ImDrawList* draw = ImGui::GetWindowDrawList();
    draw->AddRectFilled(at, ImVec2(at.x + size.x + pad.x * 2.0f, at.y + size.y + pad.y * 2.0f),
                        ImGui::ColorConvertFloat4ToU32(lk.field), ImGui::GetFontSize() * 0.25f);
    draw->AddText(ImVec2(at.x + pad.x, at.y + pad.y), ImGui::ColorConvertFloat4ToU32(lk.text2), keys.data(), keys.data() + keys.size());
    ImGui::Dummy(ImVec2(size.x + pad.x * 2.0f, size.y + pad.y * 2.0f));
}

} // namespace

const Look& look() { return g_look; }
void set_look(const Look& l) { g_look = l; }

bool begin_inner_tabs(const char* id, ImGuiTabBarFlags flags) {
    const ImVec4 fill = ImGui::GetStyleColorVec4(ImGuiCol_Header);
    ImGui::PushStyleColor(ImGuiCol_TabSelected, fill);
    ImGui::PushStyleColor(ImGuiCol_TabHovered, ImVec4(fill.x, fill.y, fill.z, fill.w * 0.6f)); // (the picked one's too: it keeps a fill under the pointer)
    const bool shown = ImGui::BeginTabBar(id, flags | ImGuiTabBarFlags_DrawSelectedOverline);
    if (!shown) ImGui::PopStyleColor(2);
    return shown;
}

void end_inner_tabs() {
    ImGui::EndTabBar();
    ImGui::PopStyleColor(2);
}

ImVec4 to_imvec(Rgb rgb, float alpha) {
    return ImVec4(static_cast<float>(rgb.r) / 255.0f, static_cast<float>(rgb.g) / 255.0f, static_cast<float>(rgb.b) / 255.0f, alpha);
}

void help_card(std::string_view title, std::string_view about, std::string_view keys) {
    const Look& lk = look();
    const float wrap = ImGui::GetFontSize() * 22.0f;
    if (!title.empty() || !keys.empty()) {
        if (!title.empty()) {
            if (lk.bold_font != nullptr) ImGui::PushFont(lk.bold_font, 0.0f);
            ImGui::PushStyleColor(ImGuiCol_Text, lk.text);
            ImGui::TextUnformatted(title.data(), title.data() + title.size());
            ImGui::PopStyleColor();
            if (lk.bold_font != nullptr) ImGui::PopFont();
        }
        if (!keys.empty()) {
            if (!title.empty()) ImGui::SameLine(0.0f, ImGui::GetFontSize() * 0.8f);
            key_chip(keys);
        }
    }
    if (!about.empty()) {
        // Wrapped at a reading width, never wider than it needs.
        const float width = std::min(wrap, ImGui::CalcTextSize(about.data(), about.data() + about.size()).x);
        ImGui::PushStyleColor(ImGuiCol_Text, title.empty() ? lk.text : lk.text2);
        ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + width + 1.0f);
        ImGui::TextUnformatted(about.data(), about.data() + about.size());
        ImGui::PopTextWrapPos();
        ImGui::PopStyleColor();
    }
}

void beside(float width) {
    const float right = ImGui::GetCursorScreenPos().x + ImGui::GetContentRegionAvail().x;
    if (ImGui::GetItemRectMax().x + ImGui::GetStyle().ItemSpacing.x + width <= right) ImGui::SameLine();
}

float button_width(const char* label) { return ImGui::CalcTextSize(label).x + ImGui::GetStyle().FramePadding.x * 2.0f; }

float checkbox_width(const char* label) {
    return ImGui::GetFrameHeight() + ImGui::GetStyle().ItemInnerSpacing.x + ImGui::CalcTextSize(label).x;
}

float labelled_width(float room, float em) { return std::max(std::min(room * 0.65f, room - em * 10.0f), em * 5.0f); }

void room_for_numbers(const char* label) {
    const float left = ImGui::GetContentRegionAvail().x - ImGui::GetStyle().ItemInnerSpacing.x - ImGui::CalcTextSize(label, nullptr, true).x;
    ImGui::SetNextItemWidth(std::max(ImGui::CalcItemWidth(), std::min(left, ImGui::GetFontSize() * 14.0f)));
}

void item_help(std::string_view title, std::string_view about, std::string_view keys) {
    if (about.empty() && keys.empty()) return; // (a title alone says nothing the item does not)
    if (!ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip | ImGuiHoveredFlags_AllowWhenDisabled)) return;
    help_tooltip(title, about, keys);
}
void hint(const char* format, ...) {
    va_list args;
    va_start(args, format);
    ImGui::PushTextWrapPos(0.0f);
    ImGui::TextDisabledV(format, args);
    ImGui::PopTextWrapPos();
    va_end(args);
}

void menu_heading(const char* text) {
    ImGui::PushStyleColor(ImGuiCol_Text, look().text3);
    ImGui::SeparatorText(text);
    ImGui::PopStyleColor();
}

void help_tooltip(std::string_view title, std::string_view about, std::string_view keys) {
    const float pad = ImGui::GetFontSize() * 0.7f;
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(pad, pad * 0.85f));
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(ImGui::GetStyle().ItemSpacing.x, ImGui::GetFontSize() * 0.3f));
    if (ImGui::BeginTooltip()) {
        help_card(title, about, keys);
        ImGui::EndTooltip();
    }
    ImGui::PopStyleVar(2);
}

void item_note(std::string_view text) { item_help({}, text, {}); }

void item_help(std::string_view text) {
    if (!ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip | ImGuiHoveredFlags_AllowWhenDisabled)) return; // (no parsing every frame)
    const HelpText split = split_help(text);
    item_help({}, split.body, split.keys);
}

} // namespace giant::editor
