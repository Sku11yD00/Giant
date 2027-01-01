// The editor's look as it is drawn now (the theme in use, as ImGui colours,
// and its fonts), and the tooltip card every button, tab and tool shows.
//
// Panels take colours from here, never their own: a hint is look().text3, a
// picked row look().accent, a warning k_warn. So a new panel matches every
// theme, and a theme change reaches it the next frame.
#pragma once

#include "theme.h"

#include <imgui.h>

#include <string_view>

namespace giant::editor {

struct Look {
    ThemeSettings settings;
    const ThemeColors* colors = nullptr; // never null once the layer has begun
    ImVec4 text, text2, text3, accent, accent_fill, on_accent, field, raised, line;
    ImVec4 control; // the accent as a mark (a dot, a bar, a check): 3:1 or more on field, panel and raised
    ImFont* text_font = nullptr; // Roboto Regular with the icons merged in
    ImFont* bold_font = nullptr; // Roboto Medium with the icons
};

// The look in use (set by ImGuiLayer as its style is made).
const Look& look();
void set_look(const Look& look);

ImVec4 to_imvec(Rgb rgb, float alpha = 1.0f);

// The next control goes beside the last one while the line has `width` left for it, else under it:
// a row of controls wraps in a narrow panel instead of being cut off.
void beside(float width);
float button_width(const char* label);   // a small button's, for beside
float checkbox_width(const char* label); // a checkbox's with its label
// How wide a control with its label at the right is in `room`: ImGui's own share (65%), less where the
// label would not have 10 font heights left.
float labelled_width(float room, float em);
// The next control holds three numbers under this label: where labelled_width leaves them too little to
// be read, it takes all the label does not need, up to 14 font heights.
void room_for_numbers(const char* label);

// A tooltip card on the item just drawn, once it has been hovered a moment
// (disabled items too, so a greyed button says why). `title` in bold, `keys`
// as a key chip beside it, then `about`, wrapped. Any may be empty.
void item_help(std::string_view title, std::string_view about, std::string_view keys = {});
// One text: a trailing "(Ctrl+Z)" or "(F)" becomes the key chip, the rest the card's body.
void item_help(std::string_view text);
// A plant's "In autumn" (world::SeasonTurn, in its order), on its card and in the scatter panel.
inline constexpr const char* k_season_names[] = {"Automatic", "Evergreen", "Turns as leaves", "Turns as grass"};
inline constexpr const char* k_season_help =
    "Whether its green turns with the day of the year (Time of day, Seasons). Automatic: leaves go yellow to red and then "
    "brown and fall till spring, grass to straw, but pines, firs, palms and the like stay green, told by their file's name.";
// A text from data (a path, a name, what a kind of asset is): shown as it is, never parsed for a shortcut.
void item_note(std::string_view text);
// The card's contents alone, inside a tooltip begun some other way.
void help_card(std::string_view title, std::string_view about, std::string_view keys);
// That card in a tooltip of its own, whatever the pointer is on.
void help_tooltip(std::string_view title, std::string_view about, std::string_view keys);

// A dim line that wraps at the panel's edge: ImGui::TextDisabled is cut off
// there, which hides the end of a sentence on a narrow panel.
void hint(const char* format, ...) IM_FMTARGS(1);

// A tab bar inside a panel: the picked tab is a filled one with the accent over it (a panel's own tab is
// the panel's colour, which inside it would not be seen). Ends with end_inner_tabs when it is true.
bool begin_inner_tabs(const char* id, ImGuiTabBarFlags flags = 0);
void end_inner_tabs();

// A heading in a menu, dimmer than the entries under it.
void menu_heading(const char* text);


} // namespace giant::editor
