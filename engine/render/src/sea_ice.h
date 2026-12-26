// The sea ice's pattern: two square pictures that tile, made once on the CPU, which water.slang reads the
// floes of a frozen sea out of. Which floes there are goes by how much of the sea is frozen (Sky::sea_ice):
// every cell holds the share from which its floe is there, and how far each place is from its cell's edge,
// so one pattern serves from the first scattered floes to a closed sea, its leads narrowing as it freezes.
#pragma once

#include "giant/core/types.h"

#include <vector>

namespace giant::render {

inline constexpr u32 k_sea_ice_size = 512;             // samples a side, both pictures
inline constexpr float k_sea_ice_floe_tile = 256.0f;   // metres the floes repeat over (a whole number of times into k_weather_wrap)
inline constexpr float k_sea_ice_cake_tile = 32.0f;    // and the pancakes and the roughness
inline constexpr float k_sea_ice_floe_edge = 16.0f;    // metres from a wide floe's edge the picture tells apart
inline constexpr float k_sea_ice_block_edge = 6.0f;    // from a middling one's
inline constexpr float k_sea_ice_cake_edge = 1.0f;     // from a pancake's

// Four bytes a sample, row by row.
// Floes: wide ones' share (0 to 1: a number of the cell's own) and distance to the cell's edge (of
// k_sea_ice_floe_edge), then the middling ones' (of k_sea_ice_block_edge).
std::vector<u8> sea_ice_floes();
// Pancakes: share and distance (of k_sea_ice_cake_edge); drifts (soft noise, long one way); rubble (fine noise).
std::vector<u8> sea_ice_cakes();
// Either with its smaller levels after it, each half the last a side down to one sample (its samples' means).
std::vector<u8> sea_ice_levels(std::vector<u8> picture);

} // namespace giant::render
