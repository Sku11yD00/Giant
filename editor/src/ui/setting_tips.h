// What each of the editor's controls is for, in one table (setting_tips.cpp),
// shown as a tooltip card on every control by itself. A panel's file includes
// this header and draws as ever:
//
//   if (ImGui::SliderFloat("Bloom", &bloom, 0.0f, 1.0f)) ...
//
// Inside giant::editor, `ImGui::SliderFloat` is then the one below: ImGui's
// own, followed by a look in the table under the panel's name and the label
// ("Picture/Bloom"), then the label alone. A control followed by its own
// item_help shows that instead (one tooltip a frame: the card drawn last, at
// the frame's end, is for the hovered control only when nothing else showed).
// A new control needs one line in the table, or its own item_help.
#pragma once

#include <imgui.h>

#include <string_view>
#include <utility>

namespace giant::editor {

// The table's text for a control ("" when it has none). `label` as ImGui is given it ("Speed##clip" is
// "Speed"; one that starts with ## is looked for whole).
std::string_view setting_tip(std::string_view panel, std::string_view label);
// Every entry's key, for the test.
std::string_view setting_tip_key(int index);
int setting_tip_count();

// The control just drawn: remembered when the pointer rests on it and the table knows it.
void note_control(const char* label);
// While set, controls are looked for under this name alone ("form/Position"), never by the label alone.
// Gives the name set before.
std::string_view set_tip_panel(std::string_view panel);
// Round a checkbox or a round choice: its border, plain to see on any theme.
void begin_box_border();
void end_box_border();
// At the end of a frame's panels: its card, if nothing else showed one.
void draw_noted_tip();

namespace ImGui {

using namespace ::ImGui;

#define GIANT_TIPPED(name)                                              \
    template <typename... Args>                                         \
    bool name(const char* label, Args&&... args) {                      \
        const bool r = ::ImGui::name(label, std::forward<Args>(args)...); \
        note_control(label);                                            \
        return r;                                                       \
    }
GIANT_TIPPED(SliderFloat)
GIANT_TIPPED(SliderFloat2)
GIANT_TIPPED(SliderFloat3)
GIANT_TIPPED(SliderInt)
GIANT_TIPPED(DragFloat)
GIANT_TIPPED(DragFloat2)
GIANT_TIPPED(DragFloat3)
GIANT_TIPPED(DragInt)
GIANT_TIPPED(DragScalar)
GIANT_TIPPED(DragScalarN)
GIANT_TIPPED(ColorEdit3)
GIANT_TIPPED(InputText)
GIANT_TIPPED(InputTextWithHint)
GIANT_TIPPED(InputScalar)
GIANT_TIPPED(InputInt)
GIANT_TIPPED(InputFloat)
GIANT_TIPPED(InputTextMultiline)
GIANT_TIPPED(Combo)
GIANT_TIPPED(SmallButton)
#undef GIANT_TIPPED

// (The box of one that is off is seen by its border: it is nearly the panel's own grey.)
template <typename... Args>
bool Checkbox(const char* label, Args&&... args) {
    begin_box_border();
    const bool r = ::ImGui::Checkbox(label, std::forward<Args>(args)...);
    end_box_border();
    note_control(label);
    return r;
}
template <typename... Args>
bool RadioButton(const char* label, Args&&... args) {
    begin_box_border();
    const bool r = ::ImGui::RadioButton(label, std::forward<Args>(args)...);
    end_box_border();
    note_control(label);
    return r;
}
inline bool Button(const char* label, const ImVec2& size = ImVec2(0, 0)) {
    const bool r = ::ImGui::Button(label, size);
    note_control(label);
    return r;
}
// (Open, its list is the window drawn to: the box itself is no longer the last item.)
inline bool BeginCombo(const char* label, const char* preview, ImGuiComboFlags flags = 0) {
    const bool open = ::ImGui::BeginCombo(label, preview, flags);
    if (!open) note_control(label);
    return open;
}

} // namespace ImGui

} // namespace giant::editor
