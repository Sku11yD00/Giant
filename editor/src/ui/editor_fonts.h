// The editor's fonts and icon font, built in (editor/CMakeLists.txt, from
// third_party/CMakeLists.txt): their TTF bytes.
#pragma once

#include <cstdint>
#include <span>

namespace giant::editor::fonts {

std::span<const std::uint8_t> text();  // Roboto Regular: everything read
std::span<const std::uint8_t> bold();  // Roboto Medium: titles, headers, names
std::span<const std::uint8_t> icons(); // Lucide (icons.h)

} // namespace giant::editor::fonts
