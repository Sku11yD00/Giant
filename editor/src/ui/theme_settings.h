// The look a person picked (theme, accent, density): what the layout keeps
// and set_editor_theme sets. Apart from theme.h, so the many files that see
// the layout are not rebuilt when a theme's colours change.
#pragma once

#include "giant/core/types.h"

#include <string>

namespace giant::editor {

struct Rgb {
    u8 r = 0, g = 0, b = 0;
    bool operator==(const Rgb&) const = default;
};

enum class Density { comfortable, compact };

struct ThemeSettings {
    std::string theme = "Dark";
    Rgb accent{0x4d, 0x8d, 0xff};
    Density density = Density::comfortable;
    bool operator==(const ThemeSettings&) const = default;
};

} // namespace giant::editor
