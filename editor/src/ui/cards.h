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
//
// Automatic, with an override: most settings work themselves out (a material's
// surface detail, a road's wetness, a piece's strength) and can be chosen by
// hand on one thing. auto_float and auto_check show the automatic value dimmed
// with "Auto" beside it, auto_choice reads "Auto (High)", until one is chosen;
// then the reset dot puts it back to automatic. Use them inside a card (the
// dot lives in its margin). Each label must be unique in its card ("##x"
// suffixes are not shown). auto_float's format is a float format ("%.2f").
// The command's field takes the value, or null for automatic (so the field's
// schema allows null, ["number", "null"], and the command treats null as
// automatic):
//
//   const AutoEdit<float> w = Cards::auto_float("Wetness", road.auto_wetness, road.wetness, 0, 1, "%.2f",
//                                               "How wet the road looks.");
//   if (w.changed) edit.run("set_road", {{"road", road.name}, {"wetness", w.value ? Json(*w.value) : Json(nullptr)}});
#pragma once

#include <algorithm>
#include <array>
#include <initializer_list>
#include <optional>
#include <span>
#include <string>
#include <string_view>

namespace giant::editor {

// What an automatic-with-override setting's control did this frame: nothing, a value chosen, or (changed
// with no value) put back to automatic.
template <typename T>
struct AutoEdit {
    bool changed = false;
    std::optional<T> value;
};

class Cards {
public:
    // The "Find a setting" box, filling the panel's width.
    void find_box();
    // A card: false (draw nothing, no end()) when the find box's words do not find it or it is folded.
    // `settings` are the names of what it holds, for the find box. Open the first time it is seen.
    bool begin(std::string_view title, const char* icon, std::initializer_list<std::string_view> settings);
    // The same for a card registered at run time (its settings' names kept as strings); `about` is its
    // header's hover tip.
    bool begin(std::string_view title, const char* icon, std::span<const std::string> settings, std::string_view about = {});
    void end();
    // After the last card.
    void finish();
    bool filtering() const { return m_filter[0] != '\0'; }
    // The find box set from outside (find_setting): what does not fit the box is cut off.
    void set_filter(std::string_view text) {
        m_filter.fill('\0');
        std::copy_n(text.begin(), std::min(text.size(), m_filter.size() - 1), m_filter.begin());
        m_filter_set = true;
    }

    // Before a setting's widget, inside a card: when `differs`, a dot in the card's margin on this row; true
    // when it is clicked (put `what`'s default back). Its card says so. Draws nothing otherwise.
    // `tip`: its hover tip in place of "differs from its default".
    static bool reset_dot(bool differs, std::string_view what, std::string_view tip = {});

    // A number worked out by itself (`automatic`) unless `chosen`; dragging it chooses one, the reset dot
    // puts it back to automatic. `about` explains the setting in its hover tip (the tip adds the automatic
    // value and how to undo a choice).
    // `speed`: how much a point of dragging changes it (0: the whole range in 400 points).
    static AutoEdit<float> auto_float(std::string_view label, float automatic, std::optional<float> chosen, float min,
                                      float max, const char* format, std::string_view about, float speed = 0.0f);
    // One of `names` (an index into it) worked out by itself unless chosen; the list's first entry is
    // "Auto (<automatic's name>)". `undone`: false for a setting Undo does not bring back.
    static AutoEdit<int> auto_choice(std::string_view label, int automatic, std::optional<int> chosen,
                                     std::span<const char* const> names, std::string_view about, bool undone = true);
    // A switch worked out by itself unless chosen.
    static AutoEdit<bool> auto_check(std::string_view label, bool automatic, std::optional<bool> chosen, std::string_view about);

private:
    bool begin_found(std::string_view title, const char* icon, std::string_view about);
    std::array<char, 64> m_filter{};
    bool m_filter_set = false; // set_filter since the box was last drawn: a box being typed in lets go of its own text
    int m_shown = 0; // cards shown this frame
    bool m_in_card = false;
};

} // namespace giant::editor
