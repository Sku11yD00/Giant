// Meshes made of others by their names alone, as MeshLibrary's stretches are ("<mesh>#by=..."), for roofs that are not flat:
//
//   "<tile>#laid=..."  a roof's tiles: copies of a tile (a file's mesh or "@box/...") laid in rows that overlap from the
//                      eave up, every other row half a tile along, cut at slanting sides: one mesh for a section of roof.
//   "<mesh>#bend=..."  the mesh moved along one way (up, as the piece stands) by heights over a grid on two of its axes:
//                      a slab, a ridge or a wall's top that follows a sagging or sculpted roof.
//
// Nothing of them is on disk but the tile's or the piece's own file: the name is the whole recipe, so equal sections are one
// mesh, and a saved scene makes them again.
#pragma once

#include "giant/core/math.h"
#include "giant/core/types.h"
#include "giant/geometry/mesh.h"

#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace giant::editor {

inline constexpr std::string_view k_laid_marker = "#laid=";
inline constexpr std::string_view k_bend_marker = "#bend=";

// Lengths in tenths of a millimetre, so that a name says them exactly.
struct LaidTiles {
    i32 cover = 3000;    // how wide a tile's place is, along x
    i32 exposure = 3200; // how far apart the rows are, along z (down the slope)
    i32 lap = 1000;      // how far a tile reaches up under the row above
    i32 first = 0, across = 1; // its tiles: this many a row, from number `first` (its odd rows half a tile back)
    i32 top = 0, rows = 1;     // its rows, from number `top` (0 the highest)
    i32 from_x = 0, from_z = 0; // the point of the slope at the mesh's origin
    i32 least_z = -1000;        // no tile reaches higher up than this (the ridge)
    // Its sides' lines: x at z 0, and how much further a metre down (hundred-thousandths); none: no tile is cut.
    bool cut = false;
    i32 left = 0, left_slope = 0, right = 0, right_slope = 0;
    bool operator==(const LaidTiles&) const = default;
};
inline constexpr i32 k_most_tiles_across = 64; // and rows: of one section
bool laid_tiles_ok(const LaidTiles& tiles);
std::string laid_suffix(const LaidTiles& tiles);
std::optional<LaidTiles> laid_from(std::string_view text); // (what stands after the marker; only as laid_suffix writes it)
// How many tiles the section holds any of.
usize laid_count(const LaidTiles& tiles);
// Its box for a tile `thick` metres thick: x and z its own, y from the slope up.
void laid_box(const LaidTiles& tiles, float thick, Vec3& lo, Vec3& hi);
// What lies over the slope of a tile `thick` metres thick: how high the tiles' tops are at most.
float laid_height(const LaidTiles& tiles, float thick);
// Lays copies of `tile` (any size: scaled to its place; its y is its thickness, kept when `own_thickness`).
// `materials`: a number a triangle, copied along. False: too much for one mesh, or nothing to lay.
bool lay_tiles(geometry::TriangleMesh& tile, std::vector<u16>& materials, const LaidTiles& tiles, bool own_thickness);

inline constexpr i32 k_most_bend_cells = 48; // each way,
inline constexpr i32 k_most_bend_heights = 169; // and in all: the grid's points
struct Bend {
    u8 first = 0, second = 2;  // the mesh's axes the heights lie over (0 x, 1 y, 2 z)
    i32 from[2] = {}, to[2] = {}; // where they begin and end along those, hundredths of a millimetre
    i32 way[3] = {0, 100000, 0};  // a metre up, in the mesh's own space, hundred-thousandths
    i32 cells[2] = {1, 1};
    std::vector<i32> heights;     // millimetres, (cells[0] + 1) * (cells[1] + 1), the first axis running fastest
    bool operator==(const Bend&) const = default;
};
bool bend_ok(const Bend& bend);
std::string bend_suffix(const Bend& bend);
std::optional<Bend> bend_from(std::string_view text);
// How far up a point of the mesh goes, metres.
float bend_at(const Bend& bend, const Vec3& point);
// Moves `mesh`, its triangles parted first so that none spans more than a cell. False: too many triangles.
bool bend_mesh(geometry::TriangleMesh& mesh, std::vector<u16>& materials, const Bend& bend);

// A name parted: what stands before the last layers, and those. None when it has neither.
struct BentName {
    std::string mesh;
    std::optional<LaidTiles> laid;
    std::optional<Bend> bend;
};
std::optional<BentName> bent_name(std::string_view path);

} // namespace giant::editor
