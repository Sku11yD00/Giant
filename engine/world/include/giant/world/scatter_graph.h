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
//   paint       points like sample, but only inside its brush `dabs` (brush_scatter paints them)
//
// Subgraphs: graphs of the scene's library (Scene::scatter_graphs), each written once and run by
// any layer's graph (or another library graph) by name:
//   subgraph    runs the library graph `subgraph` on its inputs (0 to 8): its points are that
//               graph's output's
//   input       (in a library graph) the points of the caller's input number `index` (from 0)
// A library graph's items nodes pick among the calling layer's items (by index: a library graph
// used by layers with other items picks other things), its avoid_layer nodes name the calling
// scene's layers, and it has no paint nodes (brushes paint a layer's own graph). Before a layer
// is placed its graph is expanded (expand_scatter_graph): each subgraph node is replaced by the
// library graph's nodes, their ids prefixed by its own and '/' (call "a" of a graph with node "k":
// "a/k"), followed by a merge of the graph's output with the subgraph node's own id; each input
// node becomes a merge of the caller's input under its prefixed id. Each run of a library graph
// thus makes its own random choices (ids are in every node's), while its noise is the same.
// Library graphs run inside library graphs at most k_max_scatter_call_depth deep, never
// themselves, and a layer's graph expanded holds at most k_max_expanded_scatter_nodes nodes;
// the caps on points and reach hold over the expanded graph. A one-input merge hands its points
// on without copying them, so the merges an expansion adds cost nothing.
//
// Nodes that look at the world (ScatterFeatures, gathered from the scene):
//   distance_to keeps points `min` to `max` metres from `to` (`match`: only the water or recipe step of
//               that name; places: that tag), measured from the edge (negative inside: in the water,
//               on the path); their density fades to 0 over `fade` metres inside either end. Things
//               further than 256 m count as far: kept by max 256 (deep inside, by min -256). A lake's
//               water is inside its shore; the sea's where the ground is under it (-1, or deeper by
//               the shore of nothing: kept by min -256 only when no lake or river is nearer).
//   along       points every `spacing` metres (`jitter` along) down `to`'s lines (rivers, paths, and
//               for water, lakes' shores too), `offset` metres out from the edge on `sides` (both,
//               left, right; middle: `offset` from the middle line), turned to face along it; `seed`.
//               `sides` steps: instead, a row of points `spacing` metres apart from bank to bank
//               across each place a river of the scene's water steps down (its surface falls 1 in 5
//               or steeper, by k_step_least to a waterfall's least), `offset` metres down from the
//               step's lip: the boulders its water drops over
//   around      `count` points `min` to `max` metres round each place tagged `match`; `seed`
// along and around stop at 2^16 points a node (a cell that dense with lines or places is cut
// short, and is then the same whichever cell asks no more).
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
const char* to_string(ScatterFeature feature);
std::optional<ScatterFeature> scatter_feature_from_string(std::string_view text);
const char* to_string(ScatterSides sides);
std::optional<ScatterSides> scatter_sides_from_string(std::string_view text);

// What of the world the layers' graphs look at, as the scene has it: only the
// kinds some graph names, hidden or not (empty when none does). The editor
// gathers it again only when scatter_world_changed says so, and turns it into
// ScatterFeatures on a worker.
struct ScatterFeatureInputs {
    std::vector<Water> water;
    std::vector<RecipeStep> lines; // the recipe's rivers and paths that are turned on
    std::vector<Place> places;
    bool steps = false; // a graph looks at where the rivers' water steps down (along's `sides` steps)
    bool clear = false; // a layer keeps off the trails and roads (scatter_keeps_off_paths)
    bool looks = false; // a graph looks at rivers or paths
    bool operator==(const ScatterFeatureInputs&) const = default;
    bool empty() const { return water.empty() && lines.empty() && places.empty(); }
};
ScatterFeatureInputs scatter_feature_inputs(const Scene& scene, std::span<const ScatterLayer> layers);
ScatterFeatureInputs scatter_feature_inputs(const std::vector<Water>& water, const GroundRecipe& recipe,
                                            const std::vector<Place>& places, std::span<const ScatterLayer> layers);

// Whether the scene's world differs from `seen` (gathered by scatter_feature_inputs for these
// layers) where the nodes read it: the shapes, names and tags of what they look at, not a lake's
// level, a river's but for where it steps down (`steps`), or the water's colour. Allocates nothing: cheap to ask each frame.
bool scatter_world_changed(const ScatterFeatureInputs& seen, const Scene& scene, std::span<const ScatterLayer> layers);
// With `seen` alike to the scene's world (scatter_world_changed false): its paths' baked lists
// made the scene's own where they are alike copies, so the next frames compare a pointer.
void scatter_world_share(ScatterFeatureInputs& seen, const Scene& scene, std::span<const ScatterLayer> layers);
// Where two gatherings differ: a box round each body of water, line or place added, gone or changed
// (its old and its new place).
std::vector<ScatterArea> scatter_world_changes(const ScatterFeatureInputs& before, const ScatterFeatureInputs& after);
// How far from a change in the world the layers' placements can change (metres): the world nodes'
// reach (distance_to's, along's offset and spacing, around's radius) plus how far past a cell the
// layers read points.
double scatter_world_reach(std::span<const ScatterLayer> layers);

// The world's lines (rivers, paths, lakes' shores) as samples (recipe splines about a metre apart,
// water as drawn), and its places, with the indexes the nodes look things up by; never changed
// once made, so many cells read it at once.
struct ScatterLine {
    ScatterFeature kind = ScatterFeature::water; // water (a lake's shore), rivers (the water's or the recipe's) or paths
    bool recipe = false;                         // a recipe step's (else a body of water's)
    bool lake = false;                           // a lake's shore (closed: its last sample is its first)
    bool clear = false;                          // ground a trail or road keeps clear (no node sees it)
    bool pairs = false;                          // its samples are pieces of their own, two by two
    std::string name;
    u64 seed = 0; // its name and where it starts, hashed (two lines alike in name differ)
    struct Sample {
        double x = 0.0, z = 0.0, along = 0.0;
        float half = 0.0f; // half the width: its edge is this far from the middle
    };
    std::vector<Sample> samples;
    double x0 = 0.0, z0 = 0.0, x1 = 0.0, z1 = 0.0; // its box, widths included
    float widest = 0.0f;                         // its largest half width
    // Where a river's water steps down, in order (along's `sides` steps): each step's lip.
    struct Step {
        double along = 0.0;
        double x = 0.0, z = 0.0;
        float drop = 0.0f; // metres
    };
    std::vector<Step> steps;
    // A lake's shore's edges by rows of k_lake_row metres (z), for "is this place in it".
    std::vector<std::vector<u32>> rows;
    // A path's baked stretches ([from, to) metres along it, in order): its along nodes place
    // nothing there (the stretches' frozen placements stand instead: ScatterFeatures::baked).
    std::vector<std::pair<double, double>> baked;
};
// A placement frozen by baking a path's stretch (BakedItem), for the layer named
// ScatterFeatures::baked_layers[layer].
struct ScatterBaked {
    u32 layer = 0;
    u32 item = 0;
    double x = 0.0, z = 0.0;
    float scale = 1.0f, yaw = 0.0f, align = 0.0f, sink = 0.0f;
};
// Metres from a road's and a trail's edge, and from the middle of what stands beside it (poles,
// signs, rails; and past the outer wires), kept clear by layers that keep off paths: a trunk's own width and a little.
inline constexpr float k_road_clear = 1.0f, k_trail_clear = 0.3f, k_prop_clear = 1.0f, k_wire_clear = 2.0f;
// Whether a layer keeps off trails and roads (ScatterLayer::keep_off_paths): a placed one whose
// graph, if any, does not look at paths itself. (Dense ones do by their mask: dense_mask.h.)
bool scatter_keeps_off_paths(const ScatterLayer& layer);
inline constexpr double k_feature_bin = 32.0; // metres a side of the squares lines and places are found by
inline constexpr double k_lake_row = 8.0;
inline constexpr double k_step_steep = 0.2;  // metres a metre: a river's water falling so is stepping down
inline constexpr double k_step_least = 0.2;  // metres it falls in all to be a step
inline constexpr double k_step_run = 0.1;    // over at least this much of the river (less: a cut in its path)
inline constexpr double k_step_whole = 8.0;  // metres wide: its row whole; wider, thinned to as many as this holds
inline constexpr double k_step_most = 1.5;   // and from here on it is a waterfall (its lip kept clear)
struct ScatterFeatures {
    std::vector<ScatterLine> lines;
    std::vector<Place> places;
    std::vector<float> seas; // the seas' levels
    // The paths' baked placements, and the squares they stand in: (square key, index), sorted. A
    // graph layer of that name places them (on the ground as it is there), after its graph's own.
    std::vector<std::string> baked_layers;
    std::vector<ScatterBaked> baked;
    std::vector<std::pair<u64, u32>> baked_squares;
    // Each line's stretch (line, first sample) and each place, by the squares their boxes cover:
    // (square key, index), sorted.
    std::vector<std::pair<u32, u32>> stretches;
    std::vector<std::pair<u64, u32>> stretch_squares, place_squares;
};
ScatterFeatures make_scatter_features(const ScatterFeatureInputs& inputs);
// Whether (x, z) is in a lake's water: inside its shore.
bool in_lake(const ScatterLine& lake, double x, double z);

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

// Whether a graph runs library graphs (or stands for a caller's input): has subgraph or input nodes.
bool has_subgraph_nodes(const ScatterGraph& graph);
// Whether a graph runs the library graph `name` itself (not through others).
bool scatter_graph_runs(const ScatterGraph& graph, std::string_view name);
// `graph` with every subgraph node expanded from `library` (see above), into `out` (left alone on
// failure): what is wrong (a graph not in the library, one running itself, nested too deep, an
// input it is not given, too many nodes), or none. A graph without subgraph nodes is its own
// expansion. Wires, ranges and caps are not checked: check_scatter_graph checks the result.
std::optional<std::string> expand_scatter_graph(const ScatterGraph& graph, std::span<const ScatterSubgraph> library,
                                                ScatterGraph& out);
// Whether `flat` is `graph` as placed_layers expands it against `library` (a graph that cannot be
// expanded: one with no nodes, placing nothing). Allocates nothing: cheap to ask each frame.
bool expands_to(const ScatterGraph& graph, std::span<const ScatterSubgraph> library, const ScatterGraph& flat);
// Whether two graphs place the same: equal but for where the editor draws their nodes (ScatterNode
// x, y, has_xy). Allocates nothing.
bool same_placed_graph(const ScatterGraph& a, const ScatterGraph& b);
// Why a graph as written (a layer's or a library graph) cannot be used, before it is expanded: 1 to
// k_max_scatter_nodes nodes, ids of 1 to 128 bytes, input indices, subgraph names. Or none.
std::optional<std::string> check_written_scatter_graph(const ScatterGraph& graph);
// Why library graph `index` cannot be used (its name, a paint node, and anything check_scatter_graph
// finds in it run on stand-ins for its inputs, expanded against `library`), or none.
std::optional<std::string> check_scatter_subgraph(std::span<const ScatterSubgraph> library, usize index);
// The same for every graph of the library, and their names unique (at most k_max_scatter_subgraphs).
std::optional<std::string> check_scatter_subgraphs(std::span<const ScatterSubgraph> library);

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
                                             CellCoord cell, const ScatterFeatures* features = nullptr);

// The points node `node` of layer `index`'s graph hands on standing in `cell`, as if it were the
// graph's output (the editor's preview of a node): where they stand (on the ground; points with no
// ground under them left out) and their density, in a fixed order. `layers` as placed
// (placed_layers: a subgraph's nodes are "<call>/<id>"). Nothing for no such node or a cell with no
// tile. The layer's erase dabs are not applied (they act after the output).
struct ScatterNodePoint {
    double x = 0.0, y = 0.0, z = 0.0;
    float density = 1.0f;
};
std::vector<ScatterNodePoint> scatter_node_points(std::span<const ScatterLayer> layers, usize index, std::string_view node,
                                                  const Terrain& terrain, CellCoord cell,
                                                  const ScatterFeatures* features = nullptr);

// A graph as the text of its JSON (as a scene saves it), and back: what is
// wrong with the text, or none.
std::string scatter_graph_text(const ScatterGraph& graph);
std::optional<std::string> read_scatter_graph_text(std::string_view text, ScatterGraph& out);

} // namespace giant::world
