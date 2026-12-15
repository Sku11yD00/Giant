// What the Scatter graph panel does to a graph, as plain functions on a copy
// (no ImGui, so tests drive them): add a node, wire one node's points into
// another's input, take a wire or a node out, set the output, rename, move,
// and where to draw nodes not placed by hand. The panel sends the graph that
// results through set_scatter_layer or set_scatter_subgraph (which check it),
// so undo and MCP see every edit.
#pragma once

#include "giant/ai/commands.h"
#include "giant/core/types.h"
#include "giant/world/scene.h"

#include <array>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace giant::editor {

// Every op the add-node menu offers, in its order.
std::span<const world::ScatterOp> scatter_ops();

// How many inputs a node of an op takes: the least and the most.
struct ScatterPins {
    usize least = 0;
    usize most = 0;
};
ScatterPins scatter_pins(world::ScatterOp op);

// What a new node is made from: the layer's items (items nodes pick the first), the layers before
// it (avoid_layer avoids the first), the library's graphs (subgraph runs the first) and where the
// camera is (area and outline go round it).
struct ScatterNodeContext {
    std::vector<std::string> earlier_layers;
    std::vector<std::string> library;
    double x = 0.0, z = 0.0;
};
// A node of `op` with an id not in `graph` (the op's name, then "<op>_2" ...), its fields as the
// scene reads them when left out.
world::ScatterNode new_scatter_node(const world::ScatterGraph& graph, world::ScatterOp op, const ScatterNodeContext& context);

// Adds `node` to `graph`, reading `from`'s points when the node takes inputs (all of them, for
// subtract's two), placed at (x, y) (each within k_max_scatter_node_xy). An output left to the
// default (the last node) is named first, so the new node, last, does not take it. What is
// wrong, or none.
std::optional<std::string> add_scatter_node(world::ScatterGraph& graph, world::ScatterNode node, std::string_view from,
                                            float x, float y);

// Wires `from`'s points into input `slot` of node `to` (slot == its inputs' count: one more
// input), putting the nodes back in an order where each comes after those it reads (the output
// named first, as add_scatter_node does, so the reorder keeps it). What is wrong (no such nodes, a slot past the op's most, a loop), or none; `graph` left alone then.
std::optional<std::string> wire_scatter_nodes(world::ScatterGraph& graph, std::string_view from, std::string_view to,
                                              usize slot);
// Takes input `slot` of node `id` out.
std::optional<std::string> unwire_scatter_input(world::ScatterGraph& graph, std::string_view id, usize slot);
// Takes node `id` out. The nodes reading it read its first input instead (none: that input goes),
// a merge then reading each node once; the output, if it was, becomes its first input.
// Refused (graph left alone) when that would leave a node reading fewer than its op needs, a
// subtract taking a node's points from themselves, or the output with no input to hand on to.
std::optional<std::string> remove_scatter_node(world::ScatterGraph& graph, std::string_view id);
// Renames node `from` to `to` (inputs and the output follow).
std::optional<std::string> rename_scatter_node(world::ScatterGraph& graph, std::string_view from, std::string_view to);
// Sets node `id` as the output (its points are the layer's).
std::optional<std::string> set_scatter_output(world::ScatterGraph& graph, std::string_view id);
// Puts node `id` at (x, y) on the panel's canvas.
std::optional<std::string> move_scatter_node(world::ScatterGraph& graph, std::string_view id, float x, float y);

// Where the panel draws each node: its own x, y when placed by hand, else by its depth in the graph
// (column: the longest chain of inputs before it) and its row in that column.
std::vector<std::array<float, 2>> scatter_node_places(const world::ScatterGraph& graph);
inline constexpr float k_scatter_column = 220.0f; // canvas units between columns
inline constexpr float k_scatter_row = 120.0f;

// The graph as the commands take it (set_scatter_layer graph, set_scatter_subgraph graph).
ai::Json scatter_graph_json(const world::ScatterGraph& graph);

} // namespace giant::editor
