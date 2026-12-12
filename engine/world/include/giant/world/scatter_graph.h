// Scatter graphs: a layer's points worked out by a graph of nodes, like
// Unreal's PCG, instead of its fixed rules (world/scatter.h). The graph's
// types are in scene.h (ScatterGraph, ScatterNode), which saves them.
//
// Points flow along the wires. A point is where it stands (x, z, and the
// ground there, read when a node needs it), a density (0 to 1; `sample`
// makes it 1, `noise` lowers it, `keep` and `density` drop by it), a
// scale and a turn (`transform`), how it leans (`align`), how far it sinks,
// and an item (`items`; none: one of all the layer's, by weight, at the
// end). Every random choice comes from the point's own hash and the node's
// id and seed, so a cell's points are the same whichever cell asks, in
// whatever order: a node that looks at neighbours (`prune`, `subtract`,
// `avoid_layer`) is handed the points that far past the cell too, so no
// seam shows at a cell's edge.
//
// The nodes:
//   sample      points about `spacing` metres apart, `jitter` (0 to 1) off an even grid; `seed`
//   noise       density x (1 - amount + amount x clumps): a noise `size` metres across; `seed`
//   keep        keeps a point by chance: density x `share`; `seed`
//   density     keeps points whose density is `min` to `max`
//   height      keeps points on ground `min` to `max` metres high
//   slope       keeps points on ground `min` to `max` degrees from flat
//   area        keeps points inside `area` (`outside`: those outside it)
//   outline     keeps points inside `outline` (3 to 256 points; `outside`: those outside)
//   transform   scale x `scale_min`..`scale_max`; turn `yaw_min`..`yaw_max` degrees (replaces the
//               random turn); `align` 0 upright to 1 along the slope (-1: the item's); `sink`
//               metres more into the ground; `seed`
//   prune       drops a point with a stronger one within `distance` (`by`: random, larger, denser),
//               dropped or not, so it thins more than "points `distance` apart" (no chain runs
//               across the world: each point is decided by its neighbours alone)
//   subtract    drops its first input's points within `distance` of its second input's
//   avoid_layer drops points within `distance` of layer `layer`'s (listed before, avoiding nothing)
//   items       gives each point one of `items` (the layer's items, by index), by their weights; `seed`
//   merge       its inputs' points, one after another (1 to 8 inputs)
#pragma once

#include "giant/core/types.h"
#include "giant/world/cell.h"
#include "giant/world/scene.h"
#include "giant/world/terrain.h"

#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace giant::world {

const char* to_string(ScatterOp op);
std::optional<ScatterOp> scatter_op_from_string(std::string_view text);
const char* to_string(ScatterPruneBy by);
std::optional<ScatterPruneBy> scatter_prune_by_from_string(std::string_view text);

// The node a graph hands on as the layer's points (none: the graph has no nodes).
std::optional<usize> scatter_graph_output(const ScatterGraph& graph);

// Metres past the cell each node's points are needed (-1: the node does not
// lead to the output, and is not worked out).
std::vector<double> scatter_graph_reach(const ScatterGraph& graph);

// Why a graph cannot be used by a layer of `items` items (ids, wires,
// ranges, reach, and caps on the points each node may hold and the pairs
// prune and subtract may look at, so no allowed graph takes long), or none. Not whether avoid_layer's layer is there
// (check_scatter_layers looks at the layers together).
// `margin`: metres more round the cell it is worked out over (a layer
// avoiding this one reads its points that far past its own cell).
std::optional<std::string> check_scatter_graph(const ScatterGraph& graph, usize items, double margin = 0.0);

// Whether a layer keeps clear of other layers (avoid rules, avoid_layer nodes).
bool scatter_layer_avoids_others(const ScatterLayer& layer);
// Metres past a cell the layer's placements read other points from (its
// avoid rules, its graph's reach and avoid_layer distances).
double scatter_layer_reach(const ScatterLayer& layer);
// The closest spacing of its points: the layer's, or its graph's finest sample.
float scatter_layer_spacing(const ScatterLayer& layer);

// What each node of layer `index`'s graph did in `cell`: its points (over
// the cell and as far past it as they are needed) and the time it took.
struct ScatterNodeStats {
    std::string id;
    bool used = false; // leads to the output
    u64 points = 0;
    double ms = 0.0;
};
// `placed`: the cell's placements. Nothing for a cell with no tile.
struct ScatterGraphInspection {
    std::vector<ScatterNodeStats> nodes;
    u64 placed = 0;
};
ScatterGraphInspection inspect_scatter_graph(std::span<const ScatterLayer> layers, usize index, const Terrain& terrain,
                                             CellCoord cell);

// A graph as the text of its JSON (as a scene saves it), and back: what is
// wrong with the text, or none.
std::string scatter_graph_text(const ScatterGraph& graph);
std::optional<std::string> read_scatter_graph_text(std::string_view text, ScatterGraph& out);

} // namespace giant::world
