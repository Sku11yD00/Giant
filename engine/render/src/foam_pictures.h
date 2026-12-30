// The pictures of real foam the water's foam is drawn through (RenderSettings::water_foam_pictures), built
// into the renderer from engine/render/data.
#pragma once

#include "giant/core/types.h"

#include <vector>

namespace giant::render {

inline constexpr u32 k_foam_pictures_size = 512; // samples a side (water.slang's k_foam_pictures_samples)

// A square that tiles, four floats a sample (0 to 1), row by row. x: a sea's lace, as the worked-out pattern's;
// y: the froth's body, that pattern's own (between its samples); z: a river's white water, the picture turned so
// its streaks run along x (down the river, as water.slang's froth_cells reads it); w: 1.
// Empty if the build's pictures are not whole.
std::vector<float> foam_pictures();

} // namespace giant::render
