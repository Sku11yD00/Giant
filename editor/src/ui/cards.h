// A panel of settings as cards (the Details panel; any panel may use it):
// a "Find a setting" box over them, each card a titled, folding group on a
// raised surface, and a reset dot in a card's margin beside a setting that
// differs from its default (a click puts the default back).
//
//   Cards& c = m_cards;
//   c.find_box();
//   if (c.begin("Transform", icons::move, {"Position", "Rotation", "Scale"})) {
//       if (Cards::reset_dot(scale != 1, "Scale")) ...;
//       ImGui::DragFloat3("Scale", ...);
//       c.end();   // only when begin returned true
//   }
//   c.finish();    // "No setting matches" when the box found none
#pragma once

#include <array>
#include <initializer_list>
#include <string_view>

namespace giant::editor {

class Cards {
public:
    // The "Find a setting" box, filling the panel's width.
    void find_box();
    // A card: false (draw nothing, no end()) when the find box's words do not find it or it is folded.
    // `settings` are the names of what it holds, for the find box. Open the first time it is seen.
    bool begin(std::string_view title, const char* icon, std::initializer_list<std::string_view> settings);
    void end();
    // After the last card.
    void finish();
    bool filtering() const { return m_filter[0] != '\0'; }

    // Before a setting's widget, inside a card: when `differs`, a dot in the card's margin on this row; true
    // when it is clicked (put `what`'s default back). Its card says so. Draws nothing otherwise.
    static bool reset_dot(bool differs, std::string_view what);

private:
    std::array<char, 64> m_filter{};
    int m_shown = 0; // cards shown this frame
    bool m_in_card = false;
};

} // namespace giant::editor
