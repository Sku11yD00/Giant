// Frost's feathers on glass (resolve.slang's glass_wear): a tile of fern frost, a picture of real
// window frost's ferns (white on black, made to wrap), built in, so that a frosted pane costs a
// texture read and its feathers branch as grown ones do.
#pragma once

#include "giant/core/types.h"

#include <vector>

namespace giant::render {

inline constexpr u32 k_frost_map_size = 1024; // texels a side: 0.3 m (resolve.slang's k_fern_tile), 0.3 mm each

// The tile, one byte a texel (0: clear glass, 255: a stem's middle), k_frost_map_size a side, with
// all its smaller levels after it, each the mean of the four texels over it: `levels` of them in
// all. It wraps. Empty (and `levels` 0) if the picture built in is not that size.
std::vector<u8> frost_feathers(u32& levels);

} // namespace giant::render
