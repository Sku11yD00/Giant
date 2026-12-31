// Scatter: things strewn over the ground by rules (trees, rocks, bushes,
// grass), like Unreal's PCG. A layer says what to place (items, each a
// shape, mesh or kit, picked by weight) and where: points about `spacing`
// apart (a jittered grid, so no two are closer than spacing * (1 - jitter)),
// kept by density, a clumping noise, an area, an outline, the ground's
// height and slope there, and room from earlier layers' points (avoid:
// grass not under rocks, bushes a few metres from trees). Placements are not saved: they are worked out from the
// rules and the terrain, cell by cell (k_cell_size), the same every time,
// so a cell is made again when its ground or the rules change, and a
// streamed world scatters only the ground it has loaded.
#pragma once

#include "giant/core/math.h"
#include "giant/core/types.h"
#include "giant/world/cell.h"
#include "giant/world/scene.h"
#include "giant/world/terrain.h"

#include <array>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace giant::world {

// The layer types (ScatterItem, ScatterArea, ScatterLayer) are in scene.h,
// which holds a scene's layers.

// What of the world graphs' distance_to, along and around nodes read
// (scatter_graph.h); none: they see nothing (no water, paths or places).
struct ScatterFeatures;

// One placement: the layer's item (an index) and where it stands.
struct ScatterPoint {
    u32 layer = 0;
    u32 item = 0;
    Transform transform;
    bool operator==(const ScatterPoint&) const = default;
};

// The points the grid has in a cell: at most this many a layer.
usize scatter_candidates(const ScatterLayer& layer, CellCoord cell);

// Appends the placements of `layers[layer_index]` in `cell`, in a fixed
// order. The same rules, seed and ground there give the same placements,
// whatever else the terrain holds: it reads the ground within a few samples
// of the cell, or within the farthest avoid rule's distance when it avoids
// other layers (whose points it works out there too): its tile and the
// neighbours'. Nothing for a layer with no items, not visible, or a cell
// with no tile.
void scatter_cell(std::span<const ScatterLayer> layers, u32 layer_index, const Terrain& terrain, CellCoord cell,
                  std::vector<ScatterPoint>& out, const ScatterFeatures* features = nullptr);

// What baking a stretch of a path freezes of the scatter in `cell` (bake_path): the placements
// of the graph layers that `before` (the features as they are) has there and `after` (the same,
// the stretch marked baked, so the along nodes place nothing on it) does not, appended to `out`
// with their layers' indices. (A layer thinned or kept apart from the along points may then also
// place a few points `before` had not: those stay procedural.)
struct ScatterFrozen {
    u32 layer = 0;
    u32 item = 0;
    double x = 0.0, z = 0.0;
    float scale = 1.0f, yaw = 0.0f, align = 0.0f, sink = 0.0f;
};
// `only`: the layers to look at (by index; none: every graph layer, hidden ones too).
void scatter_frozen(std::span<const ScatterLayer> layers, const Terrain& terrain, CellCoord cell,
                    const ScatterFeatures& before, const ScatterFeatures& after, std::vector<ScatterFrozen>& out,
                    const std::vector<bool>* only = nullptr);

// --- Far scatter: a cell's placements as one block, with no point kept ---
//
// Past where placements are drawn one by one, a cell is a canopy: a grid
// of k_canopy_columns squares a side (k_canopy_square metres each), each
// holding how high what stands there reaches over the ground, how much of
// the square it covers seen from above, and its colour. The renderer's
// voxel world fills its far voxels from them (render::FarTile), so a
// forest reaches the horizon for a few bytes a square and no instance.

// What an item is from afar, at scale 1: how far it reaches from its
// own axis and how high over the ground (metres), its colour (linear),
// and the share of its footprint that blocks light (a crown: under 1).
struct ScatterShape {
    float radius = 0.0f;
    float height = 0.0f;
    Vec3 color{1.0f, 1.0f, 1.0f};
    float coverage = 1.0f;
    float stays = 0.0f; // the share of it that keeps its green all year, and the share that turns as
    float grass = 0.0f; // grass (turns_as); the rest turns as leaves
    bool operator==(const ScatterShape&) const = default;
};
inline constexpr u32 k_canopy_columns = 8; // a side
inline constexpr double k_canopy_square = k_cell_size / k_canopy_columns;
inline constexpr double k_canopy_min_height = 1.0; // metres: lower things leave no trace (grass, pebbles)
struct CanopyColumn {
    float ground = 0.0f; // the ground under what stands there (its mean)
    float height = 0.0f; // how high it reaches over that (its mean, by cover)
    Vec3 color{};
    float cover = 0.0f;  // the share of the square covered, 0 to 1; 0: nothing there
    float stays = 0.0f; // of that, the share which keeps its green all year
    float grass = 0.0f; // and which turns as grass
};
struct Canopy {
    // Square (i, j) is at the cell's corner plus (i, j) * k_canopy_square, at [j * k_canopy_columns + i].
    std::array<CanopyColumn, k_canopy_columns * k_canopy_columns> columns{};
    u32 points = 0; // the placements it stands for
    bool empty() const;
};
// The canopy of every layer's placements in `cell`: the same points as
// scatter_cell places (the same rules, seed and ground), none kept.
// `shapes[layer][item]` says what each item is; an item with none, or
// lower than k_canopy_min_height at its scale, leaves no trace. A thing
// wider than a square is shared among the squares it lies over (clipped
// at the cell's edge). Reads the ground like scatter_cell, but needs no
// tile at the cell itself (coarse ground has other tiles).
Canopy scatter_canopy(std::span<const ScatterLayer> layers, std::span<const std::vector<ScatterShape>> shapes,
                      const Terrain& terrain, CellCoord cell, const ScatterFeatures* features = nullptr);

// The ground's unit normal at (x, z), from heights `step` metres either
// side (none where there is no ground).
std::optional<Vec3> ground_normal(const Terrain& terrain, double x, double z, double step);

// Why brush dabs (a layer's erase, a paint node's) cannot be used (how many, where, radius), or none.
std::optional<std::string> check_scatter_dabs(std::span<const ScatterDab> dabs);
// A brush stroke along `path` as dabs `radius` wide: one at each point and between them every half
// radius (a single point: one dab).
std::vector<ScatterDab> stroke_dabs(std::span<const GroundPoint> path, float radius);
// Adds `stroke` to `dabs`, leaving out each dab already covered by one there (its circle inside
// another's, to a thousandth of its radius): how many were added. (A stroke gone over again, either
// way, adds nothing.)
usize add_dabs(std::vector<ScatterDab>& dabs, std::span<const ScatterDab> stroke);
// The indices (in order) of `dabs` whose middles a stroke's dabs hold (brush_scatter's restore).
std::vector<usize> dabs_under(std::span<const ScatterDab> dabs, std::span<const ScatterDab> stroke);
// Why a layer cannot be used (names, spacing, items, ranges), or none. Its graph's subgraph nodes
// run graphs of `graphs` (the scene's scatter_graphs): the graph is checked expanded.
std::optional<std::string> check_scatter_layer(const ScatterLayer& layer, std::span<const ScatterSubgraph> graphs = {});
// Why a scene's layers cannot be used together (an avoid rule naming no layer, a later one, or one
// that avoids others itself; avoid_layer nodes inside the subgraphs they run too), or none.
std::optional<std::string> check_scatter_layers(std::span<const ScatterLayer> layers,
                                                std::span<const ScatterSubgraph> graphs = {});

// The layers as placing them sees them: each graph with its subgraphs expanded from `graphs` (the
// scene's scatter_graphs; one that cannot be expanded has no nodes and places nothing), and each
// dense layer (grown on the GPU, never placed) blanked to its name alone, at its place in the list
// (points name layers by index), so changing one places nothing again. Everything placing
// reads (scatter_cell, scatter_graph_reach, the world nodes' reach) takes these.
std::vector<ScatterLayer> placed_layers(std::span<const ScatterLayer> layers, std::span<const ScatterSubgraph> graphs);
// Whether `layers` with `graphs` place what `placed` (made by placed_layers) does: without copying
// them (a changed library graph changes every layer running it). Their items' grime may differ: it
// moves nothing and changes no shape (same_scatter_grime).
bool same_placed_layers(std::span<const ScatterLayer> layers, std::span<const ScatterSubgraph> graphs,
                        std::span<const ScatterLayer> placed);
// Whether each item of layers that place alike has the same grime (dense layers aside, placed by nothing).
bool same_scatter_grime(std::span<const ScatterLayer> layers, std::span<const ScatterLayer> placed);
// Whether two layers' items are the same but for their grime.
bool same_but_grime(const std::vector<ScatterItem>& a, const std::vector<ScatterItem>& b);
// Where `layers` place otherwise than `placed` (made by placed_layers) when only brush dabs differ
// (a layer's erase, a paint node's): the 64 m cells the dabs added or taken away touch (more than
// 64: one box round them all). What reads points near them lies within k_max_scatter_brush_reach
// of them. None when anything else differs, a library graph a layer runs among it (then everything
// is placed again).
std::optional<std::vector<ScatterArea>> brushed_areas(std::span<const ScatterLayer> layers,
                                                      std::span<const ScatterSubgraph> graphs,
                                                      std::span<const ScatterLayer> placed);
// How far past a changed point a placement can change: a graph's reach, which check_scatter_layers
// also holds an avoiding layer's distance plus the avoided graph's reach to (avoided layers avoid
// nothing, and prune looks once).
inline constexpr double k_max_scatter_brush_reach = double{k_max_scatter_graph_reach};

} // namespace giant::world
