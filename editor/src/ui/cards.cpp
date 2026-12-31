#include "cards.h"

#include "icons.h"
#include "look.h"
#include "setting_filter.h"
#include "setting_tips.h"

#include <imgui.h>
#include <imgui_internal.h> // DataTypeFormatString

#include <algorithm>
#include <cfloat>
#include <cstdio>
#include <string>

namespace giant::editor {

namespace {

// The card being drawn (cards do not nest): where its background goes, and its margin for reset dots.
struct Open {
    ImVec2 top_left{};
    float width = 0.0f;
    float margin_x = 0.0f; // the middle of the margin, in screen x
    float gutter = 0.0f;   // the margin's width (content indented by it)
};
Open g_card;

float pad() { return ImGui::GetStyle().FramePadding.x; }

// The background behind what was drawn since begin (drawn under it: the draw list's channel 0).
void close_background(float bottom) {
    ImDrawList* draw = ImGui::GetWindowDrawList();
    draw->ChannelsSetCurrent(0);
    const Look& l = look();
    const ImVec2 a(g_card.top_left.x - pad() * 0.5f, g_card.top_left.y);
    const ImVec2 b(g_card.top_left.x + g_card.width + pad() * 0.5f, bottom);
    const float rounding = ImGui::GetStyle().FrameRounding + 2.0f;
    draw->AddRectFilled(a, b, ImGui::ColorConvertFloat4ToU32(l.raised), rounding);
    draw->AddRect(a, b, ImGui::ColorConvertFloat4ToU32(l.line), rounding);
    draw->ChannelsMerge();
    g_card = {}; // (closed: a reset dot now has no card)
}

} // namespace

void Cards::find_box() {
    m_shown = 0;
    ImGui::SetNextItemWidth(-FLT_MIN);
    const std::string hint = std::string(icons::search) + "  Find a setting";
    if (std::exchange(m_filter_set, false) && ImGui::GetActiveID() == ImGui::GetID("##find_setting")) ImGui::ClearActiveID();
    ImGui::InputTextWithHint("##find_setting", hint.c_str(), m_filter.data(), m_filter.size(), ImGuiInputTextFlags_EscapeClearsAll);
    item_help("Find a setting", "Type part of a setting's name: only the cards holding it stay. Esc empties the box.");
    ImGui::Spacing();
}

bool Cards::begin(std::string_view title, const char* icon, std::initializer_list<std::string_view> settings) {
    if (filtering() && !setting_matches(m_filter.data(), title, settings)) return false;
    return begin_found(title, icon, {});
}

bool Cards::begin(std::string_view title, const char* icon, std::span<const std::string> settings, std::string_view about) {
    if (filtering() && !setting_matches(m_filter.data(), title, settings)) return false;
    return begin_found(title, icon, about);
}

bool Cards::begin_found(std::string_view title, const char* icon, std::string_view about) {
    ++m_shown;
    if (m_shown > 1) ImGui::Spacing();
    const ImGuiStyle& style = ImGui::GetStyle();
    g_card.top_left = ImGui::GetCursorScreenPos();
    g_card.width = ImGui::GetContentRegionAvail().x;
    g_card.gutter = ImGui::GetFontSize() * 0.9f;
    g_card.margin_x = g_card.top_left.x + g_card.gutter * 0.4f;
    ImGui::GetWindowDrawList()->ChannelsSplit(2);
    ImGui::GetWindowDrawList()->ChannelsSetCurrent(1);

    // The header: the card's icon and title in bold, folding it; flat (the card is its background).
    const Look& l = look();
    ImGui::PushStyleColor(ImGuiCol_Header, ImVec4(0, 0, 0, 0));
    ImGui::PushStyleColor(ImGuiCol_HeaderHovered, ImVec4(l.line.x, l.line.y, l.line.z, 0.35f));
    ImGui::PushStyleColor(ImGuiCol_HeaderActive, ImVec4(l.line.x, l.line.y, l.line.z, 0.55f));
    if (l.bold_font != nullptr) ImGui::PushFont(l.bold_font, 0.0f);
    const std::string label = (icon != nullptr && icon[0] != '\0' ? std::string(icon) + "  " : std::string()) + std::string(title);
    // Found while searching: shown open, but the fold the user chose is kept for after (put back as it was).
    ImGuiStorage* folds = ImGui::GetStateStorage();
    const ImGuiID fold_id = ImGui::GetID(label.c_str());
    const int fold_before = folds->GetInt(fold_id, -1);
    if (filtering()) ImGui::SetNextItemOpen(true);
    const bool open = ImGui::TreeNodeEx(label.c_str(), ImGuiTreeNodeFlags_DefaultOpen | ImGuiTreeNodeFlags_NoTreePushOnOpen |
                                                           ImGuiTreeNodeFlags_SpanAvailWidth | ImGuiTreeNodeFlags_FramePadding);
    if (filtering()) {
        if (fold_before < 0) folds->SetInt(fold_id, 1); // (never folded: open, as by default)
        else folds->SetInt(fold_id, fold_before);
    }
    if (l.bold_font != nullptr) ImGui::PopFont();
    ImGui::PopStyleColor(3);
    if (!about.empty()) item_help(title, about); // (the header is still the last item)
    if (!open) {
        close_background(ImGui::GetItemRectMax().y);
        return false;
    }
    m_in_card = true;
    ImGui::Indent(g_card.gutter);
    ImGui::Dummy(ImVec2(0.0f, style.ItemSpacing.y * 0.25f));
    return true;
}

void Cards::end() {
    if (!m_in_card) return;
    m_in_card = false;
    ImGui::Unindent(g_card.gutter);
    ImGui::Dummy(ImVec2(0.0f, ImGui::GetStyle().ItemSpacing.y * 0.25f));
    close_background(ImGui::GetItemRectMax().y + ImGui::GetStyle().FramePadding.y);
    ImGui::Dummy(ImVec2(0.0f, ImGui::GetStyle().FramePadding.y)); // (room for the card's bottom edge)
}

void Cards::finish() {
    if (filtering() && m_shown == 0) ImGui::TextDisabled("No setting matches \"%s\".", m_filter.data());
}

bool Cards::reset_dot(bool differs, std::string_view what, std::string_view tip) {
    if (!differs || g_card.gutter <= 0.0f) return false; // (outside a card: no margin to put it in)
    const ImVec2 at = ImGui::GetCursorScreenPos();
    const float h = ImGui::GetFrameHeight();
    const float r = std::max(2.5f, ImGui::GetFontSize() * 0.17f);
    const float hit = g_card.gutter * 0.8f;
    ImGui::SetCursorScreenPos(ImVec2(g_card.margin_x - hit * 0.5f, at.y));
    ImGui::PushID(what.data(), what.data() + what.size());
    const bool pressed = ImGui::InvisibleButton("##reset", ImVec2(hit, h));
    ImGui::PopID();
    const bool hovered = ImGui::IsItemHovered();
    ImGui::GetWindowDrawList()->AddCircleFilled(ImVec2(g_card.margin_x, at.y + h * 0.5f), hovered ? r * 1.3f : r,
                                                ImGui::ColorConvertFloat4ToU32(look().control));
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip)) {
        const std::string_view shown = what.substr(0, what.find("##"));
        if (tip.empty()) item_help("Reset to default", std::string(shown) + " differs from its default. Click the dot to put the default back (one undo step).");
        else item_help(std::string(shown), tip);
    }
    // Back where the setting goes, on the same row.
    ImGui::SetCursorScreenPos(at);
    return pressed;
}

namespace {

// The hover tip of an automatic setting's control (made only while hovered: no text built each frame).
void auto_help(const std::string& name, std::string_view about, bool automatic, std::string_view now) {
    if (!ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip)) return;
    std::string text(about);
    if (!text.empty()) text += "\n\n";
    if (automatic) {
        text += "Automatic: now " + std::string(now) + ". Change it to choose your own for this one.";
    } else {
        text += "Chosen by hand (automatic would be " + std::string(now) + "). The dot on the left puts it back to automatic.";
    }
    item_help(name.substr(0, name.find("##")), text);
}

// The dot of a chosen setting: puts it back to automatic.
bool auto_dot(bool chosen, const std::string& name, bool undone = true) {
    return Cards::reset_dot(chosen, name, undone ? "Chosen by hand. Click the dot to put it back to automatic (one undo step)." : "Chosen by hand. Click the dot to put it back to automatic.");
}

// "Auto" after an automatic setting's control, dimmed, on the same row (inside the control's group).
void auto_tag(bool automatic) {
    if (!automatic) return;
    ImGui::SameLine();
    ImGui::TextDisabled("Auto");
}

} // namespace

// Each control and its "Auto" are one group: the group is the last item after, with the control's id while
// it is used, so a drag that starts from automatic is one undo step (EditorPanels::edit_group) although
// "Auto" goes away once a value is chosen. A click on the dot still draws the control (no row jumps).

AutoEdit<float> Cards::auto_float(std::string_view label, float automatic, std::optional<float> chosen, float min, float max,
                                  const char* format, std::string_view about, float speed) {
    AutoEdit<float> out;
    const std::string name(label);
    if (format == nullptr) format = "%.3f";
    if (auto_dot(chosen.has_value(), name)) out.changed = true; // (back to automatic: no value)
    float v = chosen.value_or(automatic);
    ImGui::BeginGroup();
    if (!chosen) ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
    if (speed <= 0.0f) speed = (max - min) / 400.0f;
    const bool dragged = ImGui::DragFloat(name.c_str(), &v, speed > 0.0f ? speed : 0.01f, min, max, format, ImGuiSliderFlags_AlwaysClamp);
    if (!chosen) ImGui::PopStyleColor();
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip)) {
        // (ImGui's own formatting: the same text the control shows, whatever its format.)
        char now[64];
        ImGui::DataTypeFormatString(now, sizeof now, ImGuiDataType_Float, &automatic, format);
        auto_help(name, about, !chosen, now);
    }
    auto_tag(!chosen);
    ImGui::EndGroup();
    if (dragged && !out.changed) {
        out.changed = true;
        out.value = v;
    }
    return out;
}

AutoEdit<int> Cards::auto_choice(std::string_view label, int automatic, std::optional<int> chosen, std::span<const char* const> names,
                                 std::string_view about, bool undone) {
    AutoEdit<int> out;
    const std::string name(label);
    const int count = static_cast<int>(names.size());
    const auto name_of = [&](int i) { return i >= 0 && i < count ? names[static_cast<std::size_t>(i)] : "?"; };
    if (auto_dot(chosen.has_value(), name, undone)) out.changed = true;
    char auto_label[96];
    std::snprintf(auto_label, sizeof auto_label, "Auto (%s)", name_of(automatic));
    const char* preview = chosen ? name_of(*chosen) : auto_label;
    ImGui::BeginGroup();
    if (!chosen) ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
    const bool open = ImGui::BeginCombo(name.c_str(), preview);
    if (!chosen) ImGui::PopStyleColor();
    if (open) {
        if (ImGui::Selectable(auto_label, !chosen) && chosen) out.changed = true;
        ImGui::Separator();
        for (int i = 0; i < count; ++i) {
            if (ImGui::Selectable(name_of(i), chosen && *chosen == i) && (!chosen || *chosen != i) && !out.changed) {
                out.changed = true;
                out.value = i;
            }
        }
        ImGui::EndCombo();
    }
    auto_help(name, about, !chosen, name_of(automatic));
    ImGui::EndGroup();
    return out;
}

AutoEdit<bool> Cards::auto_check(std::string_view label, bool automatic, std::optional<bool> chosen, std::string_view about) {
    AutoEdit<bool> out;
    const std::string name(label);
    if (auto_dot(chosen.has_value(), name)) out.changed = true;
    bool v = chosen.value_or(automatic);
    ImGui::BeginGroup();
    if (!chosen) ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
    const bool clicked = ImGui::Checkbox(name.c_str(), &v);
    if (!chosen) ImGui::PopStyleColor();
    auto_help(name, about, !chosen, automatic ? "on" : "off");
    auto_tag(!chosen);
    ImGui::EndGroup();
    if (clicked && !out.changed) {
        out.changed = true;
        out.value = v;
    }
    return out;
}

} // namespace giant::editor
