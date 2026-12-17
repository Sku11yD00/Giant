// Writes PNG images, for screenshots the AI and people can look at. Simple
// and dependency-free: rows filtered (none, sub or up) and packed with a
// small deflate (fixed codes, short searches), fast rather than as small
// as a full encoder's. What repeats (panels, flat sky) packs to little, a
// noisy render to less; keep screenshots small all the same (the editor
// scales them down).
#pragma once

#include "giant/core/types.h"

#include <span>
#include <string>

namespace giant {

// `rgba` holds width * height * 4 bytes, rows top to bottom. Returns the PNG
// file bytes, or an empty string if the sizes do not match.
std::string encode_png_rgba(u32 width, u32 height, std::span<const u8> rgba);
// The same of `rgb`: width * height * 3 bytes (colour type 2, no alpha: a
// quarter less to filter and pack for an opaque image).
std::string encode_png_rgb(u32 width, u32 height, std::span<const u8> rgb);

} // namespace giant
