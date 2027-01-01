// Ground and water fitted to each other, for water put down by hand: the levels a river takes from the ground it
// crosses, and the bed and banks dug into the ground for a lake or a river so that it holds its water. (The ground
// recipe's rivers carve their own beds: ground_recipe.h.)
#pragma once

#include "giant/world/scene.h"
#include "giant/world/terrain.h"

#include <optional>
#include <span>
#include <vector>

namespace giant::world {

// How far under the ground beside it water laid by the ground stands (metres).
inline constexpr float k_water_bed_under = 0.3f;

// The lowest ground across a river `width` metres wide at (x, z), running along (way_x, way_z); none where there is
// no ground.
std::optional<double> ground_across(const Terrain& terrain, double x, double z, double way_x, double way_z, double width);

// Gives each point of a river the level the ground has for it: k_water_bed_under under the lowest ground across it,
// and never higher than the point before (where the ground rises it is cut through: dig_water_bed). A point with no
// ground keeps its level, as far as the ones before allow.
void lay_river(const Terrain& terrain, std::vector<RiverPoint>& path);
// The level for one point alone, the others kept: between those of its neighbours.
float lay_river_point(const Terrain& terrain, std::span<const RiverPoint> path, usize at);
// The level for a lake's shore: k_water_bed_under under its lowest ground; none with no ground under any of it.
std::optional<float> lay_lake(const Terrain& terrain, std::span<const WaterPoint> outline);

struct WaterBed {
    float depth = 1.5f;      // metres of water at its deepest (a narrow river's bed less: its sides are never steeper than `side`)
    float side = 0.6f;       // the bed's slope under the water, metres a metre (gentler for a step or two from a wide water's shore, and all down a lake's that has the room)
    float bank = 0.7f;       // the slope the ground is cut back to where it stands over the water (gentler at the foot, here and there)
    float rim = 0.25f;       // metres the bank stands over the water at least (a wide water's: from a step or two past the shore)
};
// The most ground one call shapes (heights looked at).
inline constexpr usize k_most_bed_samples = 16'777'216;
inline constexpr usize k_most_bed_cells = 262'144;

// The tiles dig_water_bed may change, sorted (row by row), those with ground alone. None at all when it would look at
// over k_most_bed_samples heights, or k_most_bed_cells places for a tile. `missing`: the cells it lies over that have no
// ground, each once.
std::optional<std::vector<CellCoord>> water_bed_cells(const Terrain& terrain, const Water& water, const WaterBed& bed,
                                                      std::vector<CellCoord>* missing = nullptr);

// Shapes the ground for a lake or a river: under it a bed, `depth` deep, dug where the ground is higher (deeper ground
// stays), and round it a bank that rises to `rim` over the water, raised where the ground is lower and cut back where it is
// higher: the cut changes along the water between a bare slope and a grassy foot. No bank is raised in other water
// (`others`: the lake a river runs into) nor past a river's last point (its mouth). A river's bed is rounded at its
// first point: the corners of its water there lie under the ground. Nothing for a sea. Holes stay holes. Adds the cells changed to `changed`, each once.
void dig_water_bed(Terrain& terrain, const Water& water, const WaterBed& bed, std::span<const Water> others,
                   std::vector<CellCoord>& changed);

} // namespace giant::world
