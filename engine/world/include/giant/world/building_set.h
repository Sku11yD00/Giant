// Building sets: a modular kit's pieces by what each is for in a building
// (a plain wall, a wall with a window, a corner, a floor, a roof...) and the
// size of its module (a wall piece's width, a storey's height, a wall's
// thickness). The building tool places a set's pieces on the grid by role:
// drawing a wall puts down `wall` pieces, a turn puts a `corner`. A set is
// made from a folder of pieces with their roles guessed from their file
// names (role_from_file_name), and any role can be changed by hand. Plain
// data kept with the scene or world (saved as text).
#pragma once

#include "giant/core/types.h"

#include <array>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace giant::world {

inline constexpr usize k_max_building_sets = 256;
inline constexpr usize k_max_building_pieces = 512; // in one set

// What a piece is for. `half_wall`: a wall piece shorter than the module
// (to close a gap); `trim`: a strip laid along edges (a cornice, a beam).
enum class BuildingRole : u8 {
    wall,
    window,
    door,
    corner,
    inner_corner,
    half_wall,
    floor,
    ceiling,
    roof,
    roof_edge,
    roof_ridge,
    gable,
    stairs,
    pillar,
    trim,
    roof_hip, // a triangle of roof for a hip's slanting ends: its right angle at its low corner, a module along x and z
    roof_tile, // one tile, shingle or slate of a roof, x across and z down the slope: laid in rows over a living building's slopes
};
inline constexpr usize k_building_role_count = 17;
const char* to_string(BuildingRole role);
std::optional<BuildingRole> building_role_from_string(std::string_view name);

// The role a file's name says (its words, any case, split at _ - . spaces
// and capitals: "SM_Wall_Window_01", "InnerCorner", "roof-edge"), the most
// telling word winning (a window wall is a window, not a wall); none known:
// nullopt (the piece is listed as unsorted).
std::optional<BuildingRole> role_from_file_name(std::string_view file_name);

// One piece: a mesh file (placed as a kit of that one file, breakable), or a
// kit of the scene (the grey-box set's pieces). Several of one role are
// variants, picked by `weight` (0 to 100).
struct BuildingPiece {
    BuildingRole role = BuildingRole::wall;
    std::string mesh; // a mesh file's path, or
    std::string kit;  // a kit's name (exactly one of the two)
    float weight = 1.0f;
    bool operator==(const BuildingPiece&) const = default;
};

struct BuildingSet {
    std::string name;
    // The module, metres: a wall piece's width, a storey's height, a wall's thickness.
    float width = 4.0f;
    float height = 3.0f;
    float thickness = 0.2f;
    // Pieces placed from it are breakable kits (destruction), by default.
    bool breakable = true;
    std::vector<BuildingPiece> pieces;
    bool operator==(const BuildingSet&) const = default;
};

// What is wrong with one (empty: nothing).
std::string building_set_problem(const BuildingSet& set);
// Its pieces of a role, in order.
std::vector<const BuildingPiece*> pieces_of(const BuildingSet& set, BuildingRole role);

} // namespace giant::world
