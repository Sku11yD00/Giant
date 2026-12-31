// Cutting a whole mesh into breakable pieces at import (destruction plan, step 1b): what an artist
// would cut in Blender (docs/breakable-files.md), made from any mesh by what it is made of, so an
// ordinary building or prop breaks with no work by hand.
//
// Pieces are Voronoi cells: seed points inside the mesh, each cell the mesh clipped by the planes
// half way to its neighbours, each cut capped with a face of the "inside" material. The seeds and
// the space the cells are made in follow how the material breaks:
//
//   chunks    even chunks (concrete, stone)
//   courses   cells wider than tall, as courses of brick
//   grain     long splinters along the mesh's longest side (wood)
//   shards    small near an impact point, larger farther out (glass)
//   crumbs    many small pieces (plaster, drywall)
//   few       a few large pieces (metal: it bends more than it breaks)
//
// A first level of pieces, each cut again into a second level (none for a style that breaks
// once). The same mesh, style, counts and seed always give the same pieces: k_cut_version changes
// whenever they would not (pieces kept or named by an earlier one are then cut again).
//
// Solids that overlap or touch (a table's legs sunk into its top) are cut each as it is. Things
// apart from each other in one cell come out as pieces of their own.
#pragma once

#include "giant/core/math.h"
#include "giant/core/types.h"
#include "giant/geometry/mesh.h"

#include <atomic>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace giant {
class JobSystem;
}

namespace giant::geometry {

inline constexpr u32 k_cut_version = 4;

enum class BreakStyle : u8 { chunks, courses, grain, shards, crumbs, few };
const char* to_string(BreakStyle style);
bool break_style_from_string(std::string_view name, BreakStyle& out);

inline constexpr u32 k_most_cut_pieces = 200;        // first-level pieces, at most
inline constexpr u32 k_most_cut_under = 32;          // second-level pieces under each, at most
inline constexpr usize k_most_cut_triangles = 300000; // a mesh more detailed is not cut (pre-cut it)
inline constexpr u32 k_cut_no_parent = ~0u;

struct CutPiece {
    u32 parent = k_cut_no_parent; // the first-level piece it was cut from (second level)
    u32 level = 1;
    u32 index = 0;                // its place among its level's pieces under its parent
    TriangleMesh mesh;            // in the source mesh's frame
    std::vector<u16> triangle_materials; // per triangle: the source's, or `inside` for a cut face
};

struct CutResult {
    std::vector<CutPiece> pieces; // each first-level piece, then its own pieces, in order
    u32 open_pieces = 0;          // of them, those left open (the mesh has holes there)
    std::string error;
    bool ok() const { return error.empty(); }
};

// How many pieces a style makes by default: first level, and under each. A wall's worth for a wall, and more
// for what is larger (`size`, metres each way): a block of flats does not come apart in a wall's two dozen.
void default_cut_counts(BreakStyle style, const Vec3& size, u32& pieces, u32& under);

// Cuts `mesh` (its triangles' materials `materials`, one each, may be empty) into pieces;
// cut faces get material `inside`. `pieces` 2 to k_most_cut_pieces, `under` 0 or 2 to
// k_most_cut_under. `jobs`: the second level is cut on its threads too (the same pieces).
CutResult cut_mesh(const TriangleMesh& mesh, std::span<const u16> materials, u16 inside, BreakStyle style, u32 pieces,
                   u32 under, u32 seed, JobSystem* jobs = nullptr);

// A closed piece's collision: at most `most` convex hulls (each its corners, hull_points) that
// together follow its shape, so a corner of a house does not fill the room it stands round, nor
// a wall its doorway. One for a piece that is about convex; it is parted along its own faces
// where its hull holds much empty space. `stop` set meanwhile: given up, and none.
std::vector<std::vector<Vec3>> convex_parts(const TriangleMesh& piece, usize most, const std::atomic<bool>* stop = nullptr);

} // namespace giant::geometry
