// Roads and trails: what lies on the ground recipe's paths (RecipeStep::
// surface). The recipe shapes their ground (a road's level and crown, a
// trail's worn dip); this is the rest, worked out from the same spline:
//
// - the ground layer painted over a trail or a road (`layer`, fading over
//   `edge` metres past its sides; a trail's edge wanders a little, so it
//   does not look ruled), drawn over the terrain's own paint, never stored
//   in it (the editor's TerrainPaintSync adds it to the tiles it hands
//   the renderer, so moving a path moves its paint and keeps the hand-
//   painted layers as they were);
// - where dense foliage (grass) is kept off: where the cover is over a half
//   (world/dense_mask.h, ScatterLayer::keep_off_paths).
//
// Cover is worked out on grids of points (a tile's paint samples, a grass
// mask's texels) segment by segment of the spline, each over only the
// points its reach covers, so the work is the paths' area, not the grid's
// times the spline's length.
#pragma once

#include "giant/core/types.h"
#include "giant/world/cell.h"
#include "giant/world/ground_recipe.h"

#include <span>
#include <utility>
#include <vector>

namespace giant::world {

// A recipe path with a surface, as the paint and the masks read it.
struct SurfacedPath {
    PathSurface surface = PathSurface::trail;
    u32 layer = 0; // 1 to 7; 0: no paint
    float edge = 0.0f;
    std::vector<RecipePathPoint> points; // the step's
    std::vector<RecipePathSample> spline; // recipe_path_spline(points)
    // The box its cover reaches (metres).
    double x0 = 0.0, z0 = 0.0, x1 = 0.0, z1 = 0.0;
    // (The spline follows from the points.)
    bool operator==(const SurfacedPath& o) const {
        return surface == o.surface && layer == o.layer && edge == o.edge && points == o.points;
    }
};

// The recipe's enabled path steps with a trail or road surface, in order.
std::vector<SurfacedPath> surfaced_paths(const GroundRecipe& recipe);
// Whether the recipe has any (allocates nothing).
bool has_surfaced_paths(const GroundRecipe& recipe);
// Whether `paths` is what surfaced_paths(recipe) gives: allocates nothing, cheap each frame.
bool same_surfaced_paths(std::span<const SurfacedPath> paths, const GroundRecipe& recipe);

// How much of a path's surface lies at (x, z), 0 to 1: 1 within half its width of the spline,
// fading to 0 over `edge` past it (a trail's side wandering by up to a third of the edge).
float path_cover(const SurfacedPath& path, double x, double z);
// The most cover of `paths` on a grid of n x n points (x0 + i * spacing, z0 + j * spacing) into
// `out` (n * n, row by row; each value raised to the cover where that is more, so grids add up).
// `painted_only`: only paths with a layer.
void path_cover_grid(std::span<const SurfacedPath> paths, double x0, double z0, double spacing, u32 n,
                     std::span<float> out, bool painted_only = false);
// A segment of a path's spline: from spline[segment] to spline[segment + 1] of paths[path].
struct PathSegment {
    u32 path = 0;
    u32 segment = 0;
    bool operator==(const PathSegment&) const = default;
};
// As path_cover_grid, only those segments (of any path, painted or not).
void path_cover_segments(std::span<const SurfacedPath> paths, std::span<const PathSegment> segments, double x0, double z0,
                         double spacing, u32 n, std::span<float> out);
// Each segment with each tile (`tile_size` metres, as cells) its cover may reach, in path and
// segment order (a tile's square grown by nothing: tile edges count as reached).
std::vector<std::pair<CellCoord, PathSegment>> path_segment_tiles(std::span<const SurfacedPath> paths, double tile_size);

// Dense foliage is kept off where the cover is over this.
inline constexpr float k_path_bare_cover = 0.5f;

} // namespace giant::world
