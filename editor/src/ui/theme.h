// The editor's look as data: a few layered greys, one accent and a density,
// from which every panel's colours and spacing are made (imgui_layer.cpp).
// A panel never names a colour of its own for a part of the UI: it asks the
// theme (theme_colors, accent), so a new panel matches every theme by itself.
//
// Kept between runs with the layout (EditorLayout::theme) and set by the
// View menu or set_editor_theme. Nothing here touches ImGui, so it is tested
// on its own (tests/test_theme.cpp: every theme's text passes contrast).
#pragma once

#include "theme_settings.h"

#include "giant/core/types.h"

#include <optional>
#include <span>
#include <string>
#include <string_view>

namespace giant::editor {

// One theme's greys, darkest-to-lightest in a dark theme (the other way in a
// light one). Panels sit on `panel`; cards on `raised`; fields and buttons on
// `field`, `chip` when hovered or picked; `line` and `line2` are borders;
// `text` is for what is read, `text2` for labels, `text3` for hints (each
// at least 4.5:1 on `panel`, `raised` and `field`).
struct ThemeColors {
    std::string_view name;
    bool light = false;
    Rgb app, panel, raised, field, chip, sel, line, line2, text, text2, text3, tip;
};

// The meanings that stay the same in every theme.
inline constexpr Rgb k_ok{0x3e, 0xcf, 0x72};
inline constexpr Rgb k_warn{0xf5, 0xa5, 0x24};
inline constexpr Rgb k_error{0xff, 0x6b, 0x6b};
inline constexpr Rgb k_axis_x{0xff, 0x5a, 0x5a};
inline constexpr Rgb k_axis_y{0x5a, 0xd4, 0x6a};
inline constexpr Rgb k_axis_z{0x5a, 0x9b, 0xff};

struct AccentChoice {
    std::string_view name;
    Rgb rgb;
};

// Dark (the default), Midnight (near black, for dark rooms and OLED) and Light.
std::span<const ThemeColors> themes();
const ThemeColors* find_theme(std::string_view name);
// The named theme's colours (Dark's if there is none of that name).
const ThemeColors& theme_colors(std::string_view name);
// The accents offered in the View menu (any other colour may be set too).
std::span<const AccentChoice> accent_choices();

std::string_view density_name(Density density);
std::optional<Density> density_from(std::string_view name);

// "#4d8dff" or "4d8dff" (any case); nothing for anything else.
std::optional<Rgb> parse_hex(std::string_view text);
std::string to_hex(Rgb rgb); // "#4d8dff"

// WCAG contrast ratio, 1 to 21.
float contrast(Rgb a, Rgb b);
// White or near-black: whichever reads better on `fill` (text on an accent button).
Rgb text_on(Rgb fill);
// The accent as a button's fill: darkened (at most by 40%) until white text
// on it passes 4.5:1, so filled buttons keep white labels in every accent.
Rgb solid_fill(Rgb accent);
// The accent as drawn on controls (check marks, slider grabs, a picked
// row's edge): moved toward the theme's text until it stands 3:1 off the
// fields it sits on, so a pale accent still shows in Light.
Rgb control_accent(const ThemeColors& theme, Rgb accent);
// A button while it is held: the accent over the hovered field, light
// enough that the theme's text on it still passes 4.5:1.
Rgb pressed_fill(const ThemeColors& theme, Rgb accent);
// `a` moved toward `b` by t (0 to 1), in sRGB values (fine for UI tints).
Rgb mix(Rgb a, Rgb b, float t);

// Splits a tooltip's text into its body and a trailing shortcut, if it ends
// in one: "Undo (Ctrl+Z)" is {"Undo", "Ctrl+Z"}; "Things fall (and move)"
// has none. A shortcut is keys joined by + (Ctrl, Shift, Alt, Esc, F1 to
// F12, a letter ...), alternatives by ", " or " or ".
struct HelpText {
    std::string_view body, keys;
};
HelpText split_help(std::string_view text);

} // namespace giant::editor
