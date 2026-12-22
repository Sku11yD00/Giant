// Height maps from other tools (World Machine, Gaea, image editors), as
// grey levels 0 to 1: RAW 16-bit (.r16 or .raw: little-endian, square)
// and PGM (.pgm: binary P5 or text P2, 8 or 16 bits).
#pragma once

#include "giant/core/types.h"

#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace giant {
class JobSystem;
}

namespace giant::world {

struct HeightMap {
    u32 width = 0;
    u32 height = 0;
    std::vector<float> values; // 0 to 1, row by row from the top-left (width * height)

    // Bilinear, (u, v) from 0 to 1 across the image (clamped), v = 0 the first row.
    float at(double u, double v) const;
};

// Tells one map's contents from another's (its size and every level; never 0): what a ground
// recipe keeps to know whether the ground was made with this map (RecipeStep::made_with).
u64 height_map_mark(const HeightMap& map);

constexpr u32 k_max_height_map_side = 16384;

// A 16-bit RAW map (.r16, .raw: little-endian, square) read where its file's
// bytes lie, with no copy made: at() gives what the HeightMap read from the
// same bytes gives, to the bit. For a map used once (import_height_map: an
// 8k map is 134 MB of file, and would be 268 MB more as a HeightMap).
struct RawHeightMap {
    u32 side = 0;
    std::span<const u8> bytes; // side * side * 2; the caller's, which must outlive this

    float at(double u, double v) const;
};
// An error (and `out` left alone) when `bytes` are no square 16-bit map of 2 to
// k_max_height_map_side samples a side.
std::optional<std::string> raw_height_map(std::span<const u8> bytes, RawHeightMap& out);

// Reads `bytes` as the format `extension` names (".r16", ".raw", ".pgm";
// any case). Returns an error and leaves `out` alone on failure.
// With `jobs`, a big RAW map's samples are read on its workers too.
std::optional<std::string> read_height_map(std::span<const u8> bytes, std::string_view extension, HeightMap& out,
                                           JobSystem* jobs = nullptr);

} // namespace giant::world
