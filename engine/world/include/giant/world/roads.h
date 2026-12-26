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
#include <unordered_map>
#include <utility>
#include <vector>

namespace giant::world {

// A recipe path with a surface, as the paint and the masks read it.
struct SurfacedPath {
    PathSurface surface = PathSurface::trail;
    u32 layer = 0; // 1 to 7; 0: no paint
    float edge = 0.0f;
    std::vector<RecipePathPoint> points; // the step's
    // The line its cover follows: recipe_path_spline(points), every `stride`-th sample (and the
    // last), so a wide road's line is a few metres a piece and a trail's a metre: at most a sixth
    // of its reach a piece (a bend's chord then strays under 0.1 m from the spline at 50 m radius).
    std::vector<RecipePathSample> line;
    double reach = 0.0; // the widest half width and the edge (wandering) past it
    // The box its cover reaches (metres).
    double x0 = 0.0, z0 = 0.0, x1 = 0.0, z1 = 0.0;
    // (The line follows from the points.)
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
// Brings `paths` to what surfaced_paths(recipe) gives, working out only those that are new (one road of
// hundreds edited is one road's work), and says what it did: `changed` are the places in the list
// that hold another path now, and `was` what each held; `renumbered`: paths came or went, so any place may.
// With `painted_only`, just the paths with a layer.
struct PathsChange {
    bool any = false;
    bool renumbered = false;
    std::vector<u32> changed;
    std::vector<SurfacedPath> was;
};
PathsChange follow_surfaced_paths(std::vector<SurfacedPath>& paths, const GroundRecipe& recipe, bool painted_only = false);

// How much of a path's surface lies at (x, z), 0 to 1: 1 within half its width of its line,
// fading to 0 over `edge` past it (a trail's side wandering by up to a third of the edge). The
// reference the grids are tested against: it reads all the line (tests and checks, not frames).
float path_cover(const SurfacedPath& path, double x, double z);
// The most cover of `paths` on a grid of n x n points (x0 + i * spacing, z0 + j * spacing) into
// `out` (n * n, row by row; each value raised to the cover where that is more, so grids add up).
// `painted_only`: only paths with a layer. Each piece of a line works out only the points within
// its reach, row by row (a capsule's span of each row), and a trail's wandering side is looked up
// once a point: the work is about the paths' area times their reach over a piece's length.
void path_cover_grid(std::span<const SurfacedPath> paths, double x0, double z0, double spacing, u32 n,
                     std::span<float> out, bool painted_only = false);

// A run of pieces of one path's line: from line[first] to line[last + 1] of paths[path].
struct PathRun {
    u32 path = 0;
    u32 first = 0;
    u32 last = 0;
    bool operator==(const PathRun&) const = default;
};
// As path_cover_grid, only those runs (of any path, painted or not).
void path_cover_runs(std::span<const SurfacedPath> paths, std::span<const PathRun> runs, double x0, double z0,
                     double spacing, u32 n, std::span<float> out);
// The tiles (`tile_size` metres, as cells) the paths' cover may reach: for each, the runs of
// pieces over it (consecutive pieces over a tile merged into one run) and a key of what covers
// it (its pieces' ends, widths and their paths' surface, layer and edge, wherever in the line
// they are), so a path moved in one place changes the keys of only the tiles near there.
struct PathTile {
    std::vector<PathRun> runs;
    u64 key = 0;
};
using PathTiles = std::unordered_map<CellCoord, PathTile, CellCoordHash>;
PathTiles path_tiles(std::span<const SurfacedPath> paths, double tile_size);
// Brings `tiles` (path_tiles of the list before `change`) to path_tiles(paths, tile_size); the tiles whose key differs.
std::vector<CellCoord> follow_path_tiles(PathTiles& tiles, std::span<const SurfacedPath> paths, const PathsChange& change, double tile_size);
// The tiles whose key differs between two lists (in either, or in one alone), as squares.
std::vector<CellCoord> changed_path_tiles(const PathTiles& before, const PathTiles& after);

// Dense foliage is kept off where the cover is over this.
inline constexpr float k_path_bare_cover = 0.5f;

} // namespace giant::world
