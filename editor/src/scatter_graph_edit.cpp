#include "scatter_graph_edit.h"

#include "giant/world/scatter_graph.h"
#include "giant/world/terrain.h"

#include <algorithm>

namespace giant::editor {

namespace {

using world::ScatterGraph;
using world::ScatterNode;
using world::ScatterOp;

constexpr ScatterOp k_ops[] = {ScatterOp::sample,   ScatterOp::paint,       ScatterOp::along,     ScatterOp::around,
                               ScatterOp::noise,    ScatterOp::keep,        ScatterOp::density,   ScatterOp::height,
                               ScatterOp::slope,    ScatterOp::area,        ScatterOp::outline,   ScatterOp::distance_to,
                               ScatterOp::transform, ScatterOp::prune,      ScatterOp::subtract,  ScatterOp::avoid_layer,
                               ScatterOp::items,    ScatterOp::merge,       ScatterOp::subgraph,  ScatterOp::input};

ScatterNode* find(ScatterGraph& g, std::string_view id) {
    const auto it = std::find_if(g.nodes.begin(), g.nodes.end(), [&](const ScatterNode& n) { return n.id == id; });
    return it == g.nodes.end() ? nullptr : &*it;
}

std::string no_node(std::string_view id) { return "no node \"" + std::string(id) + "\" in the graph"; }

// An output left to the default (the last node) named, so adding or reordering nodes keeps it.
void pin_output(ScatterGraph& g) {
    if (!g.output.empty()) return;
    if (const std::optional<usize> out = world::scatter_graph_output(g)) g.output = g.nodes[*out].id;
}

// The nodes in an order where each comes after the nodes it reads, as near the order they had as can
// be (of those ready, the earliest first). None: there is a loop.
std::optional<std::vector<ScatterNode>> in_order(const std::vector<ScatterNode>& nodes) {
    const usize n = nodes.size();
    std::vector<u8> done(n, 0);
    std::vector<ScatterNode> out;
    out.reserve(n);
    const auto index_of = [&](const std::string& id) -> std::optional<usize> {
        for (usize k = 0; k < n; ++k) {
            if (nodes[k].id == id) return k;
        }
        return std::nullopt;
    };
    while (out.size() < n) {
        bool any = false;
        for (usize k = 0; k < n; ++k) {
            if (done[k] != 0) continue;
            const bool ready = std::all_of(nodes[k].inputs.begin(), nodes[k].inputs.end(), [&](const std::string& in) {
                const std::optional<usize> i = index_of(in);
                return !i || done[*i] != 0; // (a wire to no node: the command refuses it, not the order)
            });
            if (!ready) continue;
            done[k] = 1;
            out.push_back(nodes[k]);
            any = true;
            break;
        }
        if (!any) return std::nullopt;
    }
    return out;
}

} // namespace

std::span<const ScatterOp> scatter_ops() { return k_ops; }

ScatterPins scatter_pins(ScatterOp op) {
    switch (op) {
    case ScatterOp::sample:
    case ScatterOp::paint:
    case ScatterOp::along:
    case ScatterOp::around:
    case ScatterOp::input: return {0, 0};
    case ScatterOp::subtract: return {2, 2};
    case ScatterOp::merge: return {1, world::k_max_scatter_node_inputs};
    case ScatterOp::subgraph: return {0, world::k_max_scatter_node_inputs};
    default: return {1, 1};
    }
}

ScatterNode new_scatter_node(const ScatterGraph& graph, ScatterOp op, const ScatterNodeContext& context) {
    ScatterNode n;
    n.op = op;
    const std::string base = world::to_string(op);
    n.id = base;
    for (u32 k = 2; std::any_of(graph.nodes.begin(), graph.nodes.end(), [&](const ScatterNode& m) { return m.id == n.id; }); ++k) {
        n.id = base + "_" + std::to_string(k);
    }
    // The fields the scene reads for this op when they are left out (scene.cpp's reader).
    switch (op) {
    case ScatterOp::density: n.min = 0.0f, n.max = 1.0f; break;
    case ScatterOp::height: n.min = -world::k_max_terrain_height, n.max = world::k_max_terrain_height; break;
    case ScatterOp::slope: n.min = 0.0f, n.max = 90.0f; break;
    case ScatterOp::distance_to: n.min = 0.0f, n.max = 256.0f; break;
    case ScatterOp::around: n.min = 0.0f, n.max = 8.0f; break;
    case ScatterOp::area: n.area = {context.x - 32.0, context.z - 32.0, context.x + 32.0, context.z + 32.0}; break;
    case ScatterOp::outline:
        n.outline = {{context.x - 32.0, context.z - 32.0}, {context.x + 32.0, context.z - 32.0}, {context.x, context.z + 32.0}};
        break;
    case ScatterOp::items: n.items = {0}; break;
    case ScatterOp::avoid_layer:
        if (!context.earlier_layers.empty()) n.layer = context.earlier_layers.front();
        break;
    case ScatterOp::subgraph:
        if (!context.library.empty()) n.subgraph = context.library.front();
        break;
    default: break;
    }
    return n;
}

std::optional<std::string> add_scatter_node(ScatterGraph& graph, ScatterNode node, std::string_view from, float x, float y) {
    if (graph.nodes.size() >= world::k_max_scatter_nodes) {
        return "a graph has at most " + std::to_string(world::k_max_scatter_nodes) + " nodes";
    }
    if (find(graph, node.id) != nullptr) return "there is a node \"" + node.id + "\" already";
    const ScatterPins pins = scatter_pins(node.op);
    node.inputs.clear();
    if (pins.least > 0 || (pins.most > 0 && !from.empty())) {
        if (from.empty()) return std::string("a ") + world::to_string(node.op) + " node reads another's points: pick one first";
        if (find(graph, from) == nullptr) return no_node(from);
        node.inputs.emplace_back(from);
        // An op taking more than one (subtract: points, then those cutting them) reads others too,
        // each once (a graph refuses a node read twice): the latest nodes besides `from`.
        for (auto n = graph.nodes.rbegin(); n != graph.nodes.rend() && node.inputs.size() < pins.least; ++n) {
            if (std::find(node.inputs.begin(), node.inputs.end(), n->id) == node.inputs.end()) node.inputs.push_back(n->id);
        }
        if (node.inputs.size() < pins.least) {
            return std::string("a ") + world::to_string(node.op) + " node reads " + std::to_string(pins.least) +
                   " different nodes' points: add another node first";
        }
    }
    node.x = std::clamp(x, -world::k_max_scatter_node_xy, world::k_max_scatter_node_xy);
    node.y = std::clamp(y, -world::k_max_scatter_node_xy, world::k_max_scatter_node_xy);
    node.has_xy = true;
    pin_output(graph); // (the new node, last, would be the output otherwise)
    graph.nodes.push_back(std::move(node)); // (after all it reads: last)
    return std::nullopt;
}

std::optional<std::string> wire_scatter_nodes(ScatterGraph& graph, std::string_view from, std::string_view to, usize slot) {
    if (from == to) return std::string("a node cannot read its own points");
    if (find(graph, from) == nullptr) return no_node(from);
    ScatterGraph changed = graph;
    pin_output(changed); // (the order may change: the last node with it)
    ScatterNode* n = find(changed, to);
    if (n == nullptr) return no_node(to);
    const ScatterPins pins = scatter_pins(n->op);
    if (slot > n->inputs.size() || slot >= pins.most) {
        return "node \"" + n->id + "\" (" + world::to_string(n->op) + ") takes at most " + std::to_string(pins.most) + " inputs";
    }
    if (slot == n->inputs.size()) {
        n->inputs.emplace_back(from);
    } else {
        n->inputs[slot] = std::string(from);
    }
    std::optional<std::vector<ScatterNode>> ordered = in_order(changed.nodes);
    if (!ordered) return "\"" + std::string(to) + "\" leads to \"" + std::string(from) + "\" already: that wire would make a loop";
    changed.nodes = std::move(*ordered);
    graph = std::move(changed);
    return std::nullopt;
}

std::optional<std::string> unwire_scatter_input(ScatterGraph& graph, std::string_view id, usize slot) {
    ScatterNode* n = find(graph, id);
    if (n == nullptr) return no_node(id);
    if (slot >= n->inputs.size()) return "node \"" + n->id + "\" has no input " + std::to_string(slot);
    n->inputs.erase(n->inputs.begin() + static_cast<std::ptrdiff_t>(slot));
    return std::nullopt;
}

std::optional<std::string> remove_scatter_node(ScatterGraph& graph, std::string_view id) {
    const ScatterNode* gone = find(graph, id);
    if (gone == nullptr) return no_node(id);
    if (graph.nodes.size() == 1) return std::string("a graph keeps one node at least (or give the layer its own rules again)");
    const std::optional<std::string> instead = gone->inputs.empty() ? std::nullopt : std::optional(gone->inputs.front());
    const std::optional<usize> output = world::scatter_graph_output(graph);
    const bool was_output = output && graph.nodes[*output].id == id;
    if (was_output && !instead) {
        return "\"" + std::string(id) + "\" is the output and reads no node: set another node as the output first";
    }
    ScatterGraph changed = graph;
    std::erase_if(changed.nodes, [&](const ScatterNode& n) { return n.id == id; });
    for (ScatterNode& n : changed.nodes) {
        if (std::find(n.inputs.begin(), n.inputs.end(), id) == n.inputs.end()) continue;
        std::vector<std::string> inputs;
        for (const std::string& in : n.inputs) {
            const std::string now = in == id ? instead.value_or(std::string{}) : in;
            if (now.empty()) continue;
            // A merge reads each node once (the others' inputs are by place: subtract's two, a
            // subgraph's each its input node's).
            if (n.op == ScatterOp::merge && std::find(inputs.begin(), inputs.end(), now) != inputs.end()) continue;
            inputs.push_back(now);
        }
        const ScatterPins pins = scatter_pins(n.op);
        if (inputs.size() < pins.least) {
            return "node \"" + n.id + "\" would be left reading " + (inputs.empty() ? std::string("nothing") : "too few nodes") +
                   ": wire it to another node first";
        }
        if (n.op == ScatterOp::subtract && inputs.size() == 2 && inputs[0] == inputs[1]) {
            return "subtract node \"" + n.id + "\" would take \"" + inputs[0] +
                   "\"'s points away from themselves: wire it to another node first";
        }
        n.inputs = std::move(inputs);
    }
    if (was_output) changed.output = *instead;
    graph = std::move(changed);
    return std::nullopt;
}

std::optional<std::string> rename_scatter_node(ScatterGraph& graph, std::string_view from, std::string_view to) {
    if (to.empty() || to.size() > world::k_max_name_bytes) return std::string("a node's id is 1 to 128 bytes");
    if (from == to) return std::nullopt;
    if (find(graph, to) != nullptr) return "there is a node \"" + std::string(to) + "\" already";
    ScatterNode* n = find(graph, from);
    if (n == nullptr) return no_node(from);
    n->id = std::string(to);
    for (ScatterNode& m : graph.nodes) {
        for (std::string& in : m.inputs) {
            if (in == from) in = std::string(to);
        }
    }
    if (graph.output == from) graph.output = std::string(to);
    return std::nullopt;
}

std::optional<std::string> set_scatter_output(ScatterGraph& graph, std::string_view id) {
    if (find(graph, id) == nullptr) return no_node(id);
    graph.output = std::string(id);
    return std::nullopt;
}

std::optional<std::string> move_scatter_node(ScatterGraph& graph, std::string_view id, float x, float y) {
    ScatterNode* n = find(graph, id);
    if (n == nullptr) return no_node(id);
    n->x = std::clamp(x, -world::k_max_scatter_node_xy, world::k_max_scatter_node_xy);
    n->y = std::clamp(y, -world::k_max_scatter_node_xy, world::k_max_scatter_node_xy);
    n->has_xy = true;
    return std::nullopt;
}

std::vector<std::array<float, 2>> scatter_node_places(const ScatterGraph& graph) {
    const usize n = graph.nodes.size();
    std::vector<usize> depth(n, 0);
    for (usize k = 0; k < n; ++k) {
        for (const std::string& in : graph.nodes[k].inputs) {
            for (usize i = 0; i < k; ++i) {
                if (graph.nodes[i].id == in) depth[k] = std::max(depth[k], depth[i] + 1);
            }
        }
    }
    std::vector<usize> rows(n + 1, 0);
    std::vector<std::array<float, 2>> out(n);
    for (usize k = 0; k < n; ++k) {
        const ScatterNode& node = graph.nodes[k];
        if (node.has_xy) {
            out[k] = {node.x, node.y};
        } else {
            out[k] = {static_cast<float>(depth[k]) * k_scatter_column, static_cast<float>(rows[depth[k]]++) * k_scatter_row};
        }
    }
    return out;
}

ai::Json scatter_graph_json(const ScatterGraph& graph) { return ai::Json::parse(world::scatter_graph_text(graph)); }

} // namespace giant::editor
