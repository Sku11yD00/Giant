// The system's own font files a game's text falls back on, for what the
// engine's font (Latin, Greek, Cyrillic) has not: Chinese, Japanese,
// Korean, Georgian, symbols... Every Windows since 10 has one of each, so a
// game ships none; a language's own comes first (one character is drawn
// differently in Japan, China, Taiwan and Korea).
#pragma once

#include "giant/ui/glyph_maker.h"

#include <filesystem>
#include <string_view>
#include <vector>

namespace giant::editor {

// Those of the files there are, best first, for text in `language` (world::Language's code: "ja", "zh_tw"; empty: any).
std::vector<ui::FontFile> system_fonts(std::string_view language);
// The same, of a folder of Windows' fonts (tests).
std::vector<ui::FontFile> windows_fonts(std::string_view language, const std::filesystem::path& folder);

} // namespace giant::editor
