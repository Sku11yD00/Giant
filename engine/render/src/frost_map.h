// Frost's feathers on glass (resolve.slang's glass_wear): a tile of fern frost grown once on the
// processor, so that a frosted pane costs a texture read and its feathers branch as grown ones do.
#pragma once

#include "giant/core/types.h"

#include <vector>

namespace giant::render {

inline constexpr u32 k_frost_map_size = 512; // texels a side: 0.35 m (resolve.slang's k_fern_tile), 0.7 mm each

// The tile, one byte a texel (0: clear glass, 255: a stem's middle), `size` a side (a power of two, 64 up),
// with all its smaller levels after it, each the mean of the four texels over it: `levels` of them in all.
// It wraps: a feather that leaves one side comes in at the other. The same every time.
std::vector<u8> frost_feathers(u32 size, u32& levels);

} // namespace giant::render
