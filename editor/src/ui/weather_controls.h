// Controls the Weather panel and a weather zone's cards share.
#pragma once

#include <optional>
#include <string_view>

namespace giant::editor {

// A button for each weather preset, as many beside each other as fit: the one pressed this frame.
std::optional<std::string_view> weather_preset_buttons(const char* note);
// A slider's width that leaves room for the longest label beside it.
float weather_slider_width();

} // namespace giant::editor
