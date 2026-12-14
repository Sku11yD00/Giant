// The rect lights' LTC tables (Heitz et al. 2016, linearly transformed
// cosines): for a GGX surface, by perceptual roughness (columns) and
// sqrt(1 - n.v) (rows), 64 x 64 points, each 8 floats: the inverse
// transform's four free entries (its first column's x and z, its third's;
// the rest of it 1 and 0),
// then the specular's Fresnel split (f0 * x + (1 - f0) * y), z unused, and
// w the clipped sphere's form factor scale (unused). Read by lights.slang.
#pragma once

#include "giant/core/types.h"

#include <vector>

namespace giant::render {

inline constexpr u32 k_ltc_size = 64;

// k_ltc_size^2 * 8 floats, as above.
std::vector<float> make_ltc_table();

} // namespace giant::render
