// Building sets' commands and what they place (building_commands.cpp).
#pragma once

#include "editor_commands.h"
#include "grid_snap.h"

#include "giant/world/building_set.h"

#include <string>
#include <utility>
#include <vector>

namespace giant::editor {

// How a mesh piece of `role` whose own box is `lo`..`hi` sits in its kit: a wall's kind (wall,
// window, door, half_wall, gable, trim, roof_edge, roof_ridge) turned to run along x if it was made
// along z, then from the origin along x, its bottom on it, its thickness centred; a floor or
// ceiling from the origin along x and z, its top at it; a corner, inner_corner or pillar centred
// on it, standing on it; anything else standing on it from its low corner.
world::Transform fit_building_piece(world::BuildingRole role, const Vec3& lo, const Vec3& hi);

// The grey-box set's kits ("<set>: <role>"), breakable, of blocks about a metre each.
std::vector<std::pair<world::BuildingRole, world::Kit>> grey_box_kits(const std::string& set, double width, double height,
                                                                      double thickness);

} // namespace giant::editor
