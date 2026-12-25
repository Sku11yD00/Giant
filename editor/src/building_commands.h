// Building sets' commands and what they place (building_commands.cpp).
#pragma once

#include "editor_commands.h"
#include "grid_snap.h"

#include "giant/world/building_set.h"

#include <optional>
#include <span>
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

// One piece to put down: its role at a place, turned `yaw` degrees about up, stretched along its
// run (x) by `stretch` (a wall cut to fill a gap), as one variant or picked.
struct PiecePlace {
    world::BuildingRole role = world::BuildingRole::wall;
    DVec3 at{};
    float yaw = 0.0f;
    float stretch = 1.0f;
    std::optional<usize> variant;
};

// Walls along `points` (a line through them; `closed`: back to the first), each stretch from one
// point to the next filled with the set's wall pieces end to end from its start, a leftover a
// half_wall when it is about half the module, else a wall cut to it (stretched along its run);
// `corners`: a corner piece (else a pillar, if the set has one) on every point the line turns at or
// ends on. Each stretch's walls
// stand at its first point's height. `cut` (if given) counts the walls cut to fit.
std::vector<PiecePlace> plan_walls(const world::BuildingSet& set, std::span<const DVec3> points, bool closed, bool corners,
                                   usize* cut = nullptr);

// Floor pieces (or `role`: ceiling) filling the outline `points` (closed, at the first point's
// height plus `rise`), laid on a grid of the module from the first point along the first side with a
// length: each tile whose middle is inside.
// Row by row, so the work is the rows times the sides plus the tiles; at most `most` tiles (`over` set
// when there would be more).
std::vector<PiecePlace> plan_floor(const world::BuildingSet& set, std::span<const DVec3> points,
                                   world::BuildingRole role = world::BuildingRole::floor, double rise = 0.0,
                                   usize most = 20000, bool* over = nullptr);

// The build tool's next point for the pointer over `ground`: on the module grid `step` (x and z;
// `free`: where it is), or with `angled` from the last point at a whole eighth of a turn and whole
// modules long; at the first point's height once there is one; with three points or more and
// `closable`, the first point itself when within half a module of it (`closing` set).
DVec3 build_point(const DVec3& ground, double step, bool free, std::span<const DVec3> points, bool closable, bool* closing,
                  bool angled = false);

} // namespace giant::editor
