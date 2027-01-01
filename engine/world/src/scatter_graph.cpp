#include "giant/world/scatter_graph.h"
#include "giant/world/water.h"

#include "giant/world/road_props.h"
#include "giant/world/roads.h"
#include "scatter_internal.h"

#include <algorithm>
#include <array>
#include <bit>
#include <chrono>
#include <cmath>
#include <limits>
#include <optional>
#include <unordered_map>

namespace giant::world {

using namespace scatter_detail;

namespace {

struct OpName {
    ScatterOp op;
    const char* name;
};
constexpr std::array<OpName, 20> k_ops{{{ScatterOp::sample, "sample"},
                                        {ScatterOp::noise, "noise"},
                                        {ScatterOp::keep, "keep"},
                                        {ScatterOp::density, "density"},
                                        {ScatterOp::height, "height"},
                                        {ScatterOp::slope, "slope"},
                                        {ScatterOp::area, "area"},
                                        {ScatterOp::outline, "outline"},
                                        {ScatterOp::transform, "transform"},
                                        {ScatterOp::prune, "prune"},
                                        {ScatterOp::subtract, "subtract"},
                                        {ScatterOp::avoid_layer, "avoid_layer"},
                                        {ScatterOp::items, "items"},
                                        {ScatterOp::merge, "merge"},
                                        {ScatterOp::distance_to, "distance_to"},
                                        {ScatterOp::along, "along"},
                                        {ScatterOp::around, "around"},
                                        {ScatterOp::paint, "paint"},
                                        {ScatterOp::input, "input"},
                                        {ScatterOp::subgraph, "subgraph"}}};

// Metres within which distance_to looks for the world's things (further: far).
constexpr double k_far = 256.0;
// Points an along or around node makes at most (more: the cell is cut short).
constexpr usize k_max_world_points = 1u << 16;

// Points a node may hold, at most (over the cell and its reach), and all the nodes together: a
// point on its way is 72 bytes, so a cell's graph holds 75 MB at worst.
constexpr double k_max_graph_points = 1u << 19, k_max_graph_all_points = 1u << 20;
// Pairs of points a prune or subtract may look at in a cell (60 to 90 ms on one core at worst).
constexpr double k_max_graph_pairs = 1u << 29;

// A node's id in a graph with its subgraphs expanded: the ids of the subgraph nodes it lies in,
// outermost first, then its own, joined by '/'.
constexpr usize k_max_expanded_id_bytes = (k_max_scatter_call_depth + 1) * (k_max_name_bytes + 1);

std::optional<usize> find_node(const ScatterGraph& g, const std::string& id, usize before) {
    for (usize i = 0; i < before && i < g.nodes.size(); ++i) {
        if (g.nodes[i].id == id) return i;
    }
    return std::nullopt;
}

// How far past a node's own need its input `k` must reach.
double input_reach(const ScatterNode& n, usize k) {
    switch (n.op) {
    case ScatterOp::prune: return static_cast<double>(n.distance);
    case ScatterOp::subtract: return k == 1 ? static_cast<double>(n.distance) : 0.0;
    default: return 0.0;
    }
}

} // namespace

const char* to_string(ScatterOp op) {
    for (const OpName& o : k_ops) {
        if (o.op == op) return o.name;
    }
    return "sample";
}

std::optional<ScatterOp> scatter_op_from_string(std::string_view text) {
    for (const OpName& o : k_ops) {
        if (text == o.name) return o.op;
    }
    return std::nullopt;
}

const char* to_string(ScatterPruneBy by) {
    switch (by) {
    case ScatterPruneBy::larger: return "larger";
    case ScatterPruneBy::denser: return "denser";
    default: return "random";
    }
}

std::optional<ScatterPruneBy> scatter_prune_by_from_string(std::string_view text) {
    if (text == "random") return ScatterPruneBy::random;
    if (text == "larger") return ScatterPruneBy::larger;
    if (text == "denser") return ScatterPruneBy::denser;
    return std::nullopt;
}

const char* to_string(ScatterFeature feature) {
    switch (feature) {
    case ScatterFeature::rivers: return "rivers";
    case ScatterFeature::paths: return "paths";
    case ScatterFeature::places: return "places";
    default: return "water";
    }
}

std::optional<ScatterFeature> scatter_feature_from_string(std::string_view text) {
    for (const ScatterFeature f : {ScatterFeature::water, ScatterFeature::rivers, ScatterFeature::paths, ScatterFeature::places}) {
        if (text == to_string(f)) return f;
    }
    return std::nullopt;
}

const char* to_string(ScatterSides sides) {
    switch (sides) {
    case ScatterSides::left: return "left";
    case ScatterSides::right: return "right";
    case ScatterSides::middle: return "middle";
    case ScatterSides::steps: return "steps";
    default: return "both";
    }
}

std::optional<ScatterSides> scatter_sides_from_string(std::string_view text) {
    for (const ScatterSides v : {ScatterSides::both, ScatterSides::left, ScatterSides::right, ScatterSides::middle,
                                 ScatterSides::steps}) {
        if (text == to_string(v)) return v;
    }
    return std::nullopt;
}

std::optional<usize> scatter_graph_output(const ScatterGraph& g) {
    if (g.nodes.empty()) return std::nullopt;
    if (g.output.empty()) return g.nodes.size() - 1;
    return find_node(g, g.output, g.nodes.size());
}

std::vector<double> scatter_graph_reach(const ScatterGraph& g) {
    std::vector<double> need(g.nodes.size(), -1.0);
    const std::optional<usize> out = scatter_graph_output(g);
    if (!out) return need;
    need[*out] = 0.0;
    for (usize n = *out + 1; n-- > 0;) {
        if (need[n] < 0.0) continue;
        const ScatterNode& node = g.nodes[n];
        for (usize k = 0; k < node.inputs.size(); ++k) {
            const std::optional<usize> in = find_node(g, node.inputs[k], n);
            if (!in) continue;
            need[*in] = std::max(need[*in], need[n] + input_reach(node, k));
        }
    }
    return need;
}

std::optional<std::string> check_scatter_graph(const ScatterGraph& g, usize items, double margin) {
    // (A graph as written holds at most k_max_scatter_nodes, with ids of k_max_name_bytes:
    // check_scatter_layer and check_scatter_subgraph hold it so. Here it may be one expanded.)
    if (g.nodes.empty() || g.nodes.size() > k_max_expanded_scatter_nodes) {
        return "a graph has 1 to " + std::to_string(k_max_scatter_nodes) + " nodes (" +
               std::to_string(k_max_expanded_scatter_nodes) + " with its subgraphs expanded)";
    }
    const auto range = [](float v, float lo, float hi) { return std::isfinite(v) && v >= lo && v <= hi; };
    for (usize i = 0; i < g.nodes.size(); ++i) {
        const ScatterNode& n = g.nodes[i];
        const std::string at = "node \"" + n.id + "\" (" + to_string(n.op) + "): ";
        if (n.id.empty()) return "a node's id is 1 to 128 bytes";
        if (n.id.size() > k_max_expanded_id_bytes) {
            // (Only an expanded id can be this long: "<subgraph node>/.../<id>", each part 1 to 128 bytes.)
            return "node \"" + n.id.substr(0, 256) + "...\": its id with the ids of the subgraph nodes it lies in is at most " +
                   std::to_string(k_max_expanded_id_bytes) + " bytes (each id 1 to 128 bytes)";
        }
        if (find_node(g, n.id, i)) return "node id \"" + n.id + "\" is used twice";
        usize least = 1, most = 1;
        if (n.op == ScatterOp::sample || n.op == ScatterOp::along || n.op == ScatterOp::around || n.op == ScatterOp::paint) {
            least = most = 0;
        }
        if (n.op == ScatterOp::subtract) least = most = 2;
        if (n.op == ScatterOp::merge) most = k_max_scatter_node_inputs;
        if (n.inputs.size() < least || n.inputs.size() > most) {
            return at + (least == most ? "takes " + std::to_string(least) : "takes " + std::to_string(least) + " to " +
                                                                              std::to_string(most)) +
                   " input" + (most == 1 ? "" : "s");
        }
        for (usize k = 0; k < n.inputs.size(); ++k) {
            const std::string& in = n.inputs[k];
            if (!find_node(g, in, i)) return at + "input \"" + in + "\" is not a node listed before it";
            for (usize j = 0; j < k; ++j) {
                if (n.inputs[j] == in) return at + "takes \"" + in + "\" twice (its points would be there twice)";
            }
        }
        switch (n.op) {
        case ScatterOp::sample:
            if (!range(n.spacing, k_min_scatter_spacing, k_max_scatter_spacing)) return at + "spacing is 0.25 to 1000 metres";
            if (!range(n.jitter, 0.0f, 1.0f)) return at + "jitter is 0 to 1";
            break;
        case ScatterOp::paint:
            if (!range(n.spacing, k_min_scatter_spacing, k_max_scatter_spacing)) return at + "spacing is 0.25 to 1000 metres";
            if (!range(n.jitter, 0.0f, 1.0f)) return at + "jitter is 0 to 1";
            if (auto bad = check_scatter_dabs(n.dabs)) return at + *bad;
            break;
        case ScatterOp::noise:
            if (!range(n.size, 1.0f, 100000.0f)) return at + "size is 1 to 100000 metres";
            if (!range(n.amount, 0.0f, 1.0f)) return at + "amount is 0 to 1";
            break;
        case ScatterOp::keep:
            if (!range(n.share, 0.0f, 1.0f)) return at + "share is 0 to 1";
            break;
        case ScatterOp::density:
            if (!range(n.min, 0.0f, 1.0f) || !range(n.max, 0.0f, 1.0f) || n.min > n.max) {
                return at + "min and max are 0 to 1, min first";
            }
            break;
        case ScatterOp::height:
            if (!range(n.min, -k_max_terrain_height, k_max_terrain_height) ||
                !range(n.max, -k_max_terrain_height, k_max_terrain_height) || n.min > n.max) {
                return at + "min and max are -10000 to 10000 metres, min first";
            }
            break;
        case ScatterOp::slope:
            if (!range(n.min, 0.0f, 90.0f) || !range(n.max, 0.0f, 90.0f) || n.min > n.max) {
                return at + "min and max are 0 to 90 degrees, min first";
            }
            break;
        case ScatterOp::area: {
            const ScatterArea& a = n.area;
            for (const double v : {a.from_x, a.from_z, a.to_x, a.to_z}) {
                if (!std::isfinite(v) || std::fabs(v) > 1e8) return at + "the area's corners are within 1e8 metres";
            }
            if (a.from_x > a.to_x || a.from_z > a.to_z) return at + "the area's `from` is its lowest x and z";
            break;
        }
        case ScatterOp::outline:
            if (n.outline.size() < 3 || n.outline.size() > k_max_scatter_outline) {
                return at + "an outline is 3 to " + std::to_string(k_max_scatter_outline) + " points";
            }
            for (const GroundPoint& p : n.outline) {
                if (!std::isfinite(p.x) || !std::isfinite(p.z) || std::fabs(p.x) > 1e8 || std::fabs(p.z) > 1e8) {
                    return at + "the outline's points are within 1e8 metres";
                }
            }
            break;
        case ScatterOp::transform:
            if (!range(n.scale_min, 0.0001f, 10000.0f) || !range(n.scale_max, 0.0001f, 10000.0f) ||
                n.scale_min > n.scale_max) {
                return at + "scale_min and scale_max are 0.0001 to 10000, min first";
            }
            if (!range(n.yaw_min, -360.0f, 360.0f) || !range(n.yaw_max, -360.0f, 360.0f) || n.yaw_min > n.yaw_max) {
                return at + "yaw_min and yaw_max are -360 to 360 degrees, min first";
            }
            if (!(n.align == -1.0f || range(n.align, 0.0f, 1.0f))) return at + "align is 0 to 1, or -1 (the item's)";
            if (!range(n.sink, -1000.0f, 1000.0f)) return at + "sink is -1000 to 1000 metres";
            break;
        case ScatterOp::prune:
        case ScatterOp::subtract:
        case ScatterOp::avoid_layer:
            if (!range(n.distance, 0.01f, k_max_scatter_avoid_distance)) return at + "distance is 0.01 to 32 metres";
            if (n.op == ScatterOp::avoid_layer && (n.layer.empty() || n.layer.size() > k_max_name_bytes)) {
                return at + "names a layer (1 to 128 bytes)";
            }
            break;
        case ScatterOp::items:
            if (n.items.empty() || n.items.size() > k_max_scatter_items) {
                return at + "lists 1 to " + std::to_string(k_max_scatter_items) + " of the layer's items";
            }
            for (usize k = 0; k < n.items.size(); ++k) {
                if (n.items[k] >= items) {
                    return at + "item " + std::to_string(n.items[k]) + " is not one of the layer's " +
                           std::to_string(items) + " (counted from 0)";
                }
                for (usize j = 0; j < k; ++j) {
                    if (n.items[j] == n.items[k]) return at + "lists item " + std::to_string(n.items[k]) + " twice";
                }
            }
            break;
        case ScatterOp::merge: break;
        case ScatterOp::distance_to:
            if (!range(n.min, -static_cast<float>(k_far), static_cast<float>(k_far)) ||
                !range(n.max, -static_cast<float>(k_far), static_cast<float>(k_far)) || n.min > n.max) {
                return at + "min and max are -256 to 256 metres, min first (max 256: and anything further)";
            }
            if (!range(n.fade, 0.0f, static_cast<float>(k_far))) return at + "fade is 0 to 256 metres";
            if (n.match.size() > k_max_name_bytes) return at + "match is at most 128 bytes";
            break;
        case ScatterOp::along:
            if (n.to == ScatterFeature::places) return at + "follows water, rivers or paths (places are points: around)";
            if (!range(n.spacing, k_min_scatter_spacing, k_max_scatter_spacing)) return at + "spacing is 0.25 to 1000 metres";
            if (!range(n.jitter, 0.0f, 1.0f)) return at + "jitter is 0 to 1";
            if (!range(n.offset, -static_cast<float>(k_far), static_cast<float>(k_far))) return at + "offset is -256 to 256 metres";
            if (n.match.size() > k_max_name_bytes) return at + "match is at most 128 bytes";
            break;
        case ScatterOp::around:
            if (n.to != ScatterFeature::places) return at + "goes round places";
            if (n.match.empty() || n.match.size() > k_max_tag_bytes) return at + "match is a place tag (1 to 32 bytes)";
            if (n.count < 1 || n.count > 256) return at + "count is 1 to 256 points a place";
            if (!range(n.min, 0.0f, static_cast<float>(k_far)) || !range(n.max, 0.0f, static_cast<float>(k_far)) || n.min > n.max) {
                return at + "min and max are 0 to 256 metres from the place, min first";
            }
            break;
        case ScatterOp::input:
        case ScatterOp::subgraph:
            return at + "runs a graph of the scene's library: the layer's graph is checked with its subgraphs "
                        "expanded (check_scatter_layer with the scene's scatter_graphs)";
        }
    }
    if (!scatter_graph_output(g)) return "its output \"" + g.output + "\" is not a node";
    const std::vector<double> need = scatter_graph_reach(g);
    // The most points each node can hold (over the cell and its reach): a sample's candidates, a
    // merge's inputs added up, anything else its input's. Each node, and all of them together, are
    // held to a cap, and so is the work of prune and subtract (pairs of points looked at).
    std::vector<double> most(g.nodes.size(), 0.0);
    double all = 0.0;
    for (usize i = 0; i < g.nodes.size(); ++i) {
        const ScatterNode& n = g.nodes[i];
        if (need[i] < 0.0) continue;
        const double reach = need[i] + (n.op == ScatterOp::avoid_layer ? static_cast<double>(n.distance) : 0.0);
        if (reach > static_cast<double>(k_max_scatter_graph_reach)) {
            return "node \"" + n.id + "\" needs points " + std::to_string(reach) +
                   " m past a cell (prune, subtract and avoid_layer distances added up along the wires): at most " +
                   std::to_string(static_cast<int>(k_max_scatter_graph_reach));
        }
        const auto input = [&](usize k) { return *find_node(g, n.inputs[k], i); };
        const auto area = [&](usize k) {
            const double side = k_cell_size + 2.0 * (need[input(k)] + margin);
            return side * side;
        };
        const double d2 = static_cast<double>(n.distance) * static_cast<double>(n.distance) * k_pi;
        double pairs = 0.0;
        bool pass = false;
        if (n.op == ScatterOp::sample || n.op == ScatterOp::paint) { // (paint: at most a sample's)
            const double side = (k_cell_size + 2.0 * (need[i] + margin)) / static_cast<double>(n.spacing) + 3.0;
            most[i] = side * side;
        } else if (n.op == ScatterOp::along || n.op == ScatterOp::around) {
            most[i] = static_cast<double>(k_max_world_points); // as many as they may make
        } else if (n.op == ScatterOp::merge) {
            for (usize k = 0; k < n.inputs.size(); ++k) most[i] += most[input(k)];
            // A merge of one input that nothing else reads hands its points on as they are (moved,
            // not copied: the ends of a subgraph call), so it holds no more of them.
            if (n.inputs.size() == 1) {
                const usize from = input(0);
                usize readers = 0;
                for (usize j = from + 1; j < g.nodes.size(); ++j) {
                    if (need[j] < 0.0) continue;
                    for (const std::string& in : g.nodes[j].inputs) readers += in == g.nodes[from].id ? usize{1} : usize{0};
                }
                pass = readers == 1;
            }
        } else {
            most[i] = most[input(0)];
            if (n.op == ScatterOp::prune) pairs = most[i] * most[i] * d2 / area(0);
            if (n.op == ScatterOp::subtract) pairs = most[i] * most[input(1)] * d2 / area(1);
        }
        if (!pass) all += most[i];
        if (most[i] > k_max_graph_points) {
            return "node \"" + n.id + "\" may hold about " + std::to_string(static_cast<u64>(most[i])) +
                   " points a cell with its reach: at most " + std::to_string(static_cast<u64>(k_max_graph_points)) +
                   " (wider spacing, fewer merged, or shorter prune and subtract distances)";
        }
        if (pairs > k_max_graph_pairs) {
            return "node \"" + n.id + "\" would look at about " + std::to_string(static_cast<u64>(pairs)) +
                   " pairs of points a cell: at most " + std::to_string(static_cast<u64>(k_max_graph_pairs)) +
                   " (a shorter distance, or fewer points before it)";
        }
    }
    if (all > k_max_graph_all_points) {
        return "its nodes may hold about " + std::to_string(static_cast<u64>(all)) + " points a cell together: at most " +
               std::to_string(static_cast<u64>(k_max_graph_all_points));
    }
    return std::nullopt;
}

namespace {

// The subgraph nodes a node of an expanded graph lies in, innermost last (null: none, the layer's own graph).
struct CallPrefix {
    const CallPrefix* outer = nullptr;
    std::string_view call;
};
// A graph being expanded: the layer's own, or a library graph run by the subgraph node `call` of `caller`.
struct CallFrame {
    const ScatterGraph* graph = nullptr;
    const CallPrefix* prefix = nullptr;
    const ScatterNode* call = nullptr;
    const CallFrame* caller = nullptr;
    std::string_view name; // the library graph's (empty: the layer's own)
    usize depth = 0;
};

void append_prefix(const CallPrefix* p, std::string& out) {
    if (p == nullptr) return;
    append_prefix(p->outer, out);
    out.append(p->call);
    out.push_back('/');
}
std::string flat_id(const CallPrefix* p, std::string_view id) {
    std::string out;
    append_prefix(p, out);
    out.append(id);
    return out;
}
// Whether `s` begins with the prefix's calls, each followed by '/' (taking them off `s`).
bool strip_prefix(const CallPrefix* p, std::string_view& s) {
    if (p == nullptr) return true;
    if (!strip_prefix(p->outer, s)) return false;
    const usize n = p->call.size();
    if (s.size() <= n || s.substr(0, n) != p->call || s[n] != '/') return false;
    s.remove_prefix(n + 1);
    return true;
}
bool is_flat_id(const CallPrefix* p, std::string_view id, std::string_view s) { return strip_prefix(p, s) && s == id; }

const ScatterSubgraph* find_subgraph(std::span<const ScatterSubgraph> library, std::string_view name) {
    for (const ScatterSubgraph& g : library) {
        if (g.name == name) return &g;
    }
    return nullptr;
}

// What an input or subgraph node becomes once expanded: a merge of its one input (handed on as it is).
const ScatterNode& pass_node() {
    static const ScatterNode pass = [] {
        ScatterNode n;
        n.op = ScatterOp::merge;
        return n;
    }();
    return pass;
}

// Whether two nodes are alike but for their ids and inputs (and where the editor draws them: x, y,
// has_xy, never compared). Every field is bound, so a field added
// to ScatterNode stops this compiling until it is compared here too.
bool same_but_wires(const ScatterNode& a, const ScatterNode& b) {
    [[maybe_unused]] const auto& [a_id, a_op, a_inputs, a_seed, a_spacing, a_jitter, a_size, a_amount, a_share, a_min,
                                  a_max, a_area, a_outline, a_outside, a_scale_min, a_scale_max, a_yaw_min, a_yaw_max,
                                  a_align, a_sink, a_distance, a_by, a_layer, a_items, a_to, a_match, a_fade, a_offset,
                                  a_sides, a_count, a_dabs, a_index, a_subgraph, a_x, a_y, a_has_xy] = a;
    [[maybe_unused]] const auto& [b_id, b_op, b_inputs, b_seed, b_spacing, b_jitter, b_size, b_amount, b_share, b_min,
                                  b_max, b_area, b_outline, b_outside, b_scale_min, b_scale_max, b_yaw_min, b_yaw_max,
                                  b_align, b_sink, b_distance, b_by, b_layer, b_items, b_to, b_match, b_fade, b_offset,
                                  b_sides, b_count, b_dabs, b_index, b_subgraph, b_x, b_y, b_has_xy] = b;
    return std::tie(a_op, a_seed, a_spacing, a_jitter, a_size, a_amount, a_share, a_min, a_max, a_area, a_outline,
                    a_outside, a_scale_min, a_scale_max, a_yaw_min, a_yaw_max, a_align, a_sink, a_distance, a_by,
                    a_layer, a_items, a_to, a_match, a_fade, a_offset, a_sides, a_count, a_dabs, a_index, a_subgraph) ==
           std::tie(b_op, b_seed, b_spacing, b_jitter, b_size, b_amount, b_share, b_min, b_max, b_area, b_outline,
                    b_outside, b_scale_min, b_scale_max, b_yaw_min, b_yaw_max, b_align, b_sink, b_distance, b_by,
                    b_layer, b_items, b_to, b_match, b_fade, b_offset, b_sides, b_count, b_dabs, b_index, b_subgraph);
}

// Walks the graph of `f` as expanded, calling `emit(node, prefix, id, in_prefix, in_ids)` for each
// node of the expanded graph in order: `node` the node copied (null: an input or subgraph node,
// which becomes pass_node()), its id `id` under `prefix`, its inputs `in_ids` under `in_prefix`.
// What is wrong, or none; an empty error when `emit` returned false (it stopped the walk).
template <typename Emit>
std::optional<std::string> walk_expanded(const CallFrame& f, std::span<const ScatterSubgraph> library, usize& count,
                                         const Emit& emit) {
    const ScatterGraph& g = *f.graph;
    const auto counted = [&]() -> std::optional<std::string> {
        if (++count <= k_max_expanded_scatter_nodes) return std::nullopt;
        return "with its subgraphs expanded the graph has more than " + std::to_string(k_max_expanded_scatter_nodes) +
               " nodes";
    };
    for (usize i = 0; i < g.nodes.size(); ++i) {
        const ScatterNode& n = g.nodes[i];
        const auto at = [&] { return "node \"" + flat_id(f.prefix, n.id) + "\" (" + to_string(n.op) + "): "; };
        if (n.op == ScatterOp::input) {
            if (f.call == nullptr) return at() + "stands for a caller's input: only graphs of the scene's library have them";
            if (!n.inputs.empty()) return at() + "takes no inputs (its points are the caller's)";
            if (n.index >= f.call->inputs.size()) {
                return at() + "reads input " + std::to_string(n.index) + ", but the subgraph node \"" +
                       flat_id(f.caller->prefix, f.call->id) + "\" passes " + std::to_string(f.call->inputs.size()) +
                       " (counted from 0)";
            }
            if (auto bad = counted()) return bad;
            if (!emit(nullptr, f.prefix, n.id, f.caller->prefix, std::span<const std::string>(&f.call->inputs[n.index], 1))) {
                return std::string{};
            }
            continue;
        }
        if (n.op != ScatterOp::subgraph) {
            if (auto bad = counted()) return bad;
            if (!emit(&n, f.prefix, n.id, f.prefix, std::span<const std::string>(n.inputs))) return std::string{};
            continue;
        }
        if (n.inputs.size() > k_max_scatter_node_inputs) {
            return at() + "takes at most " + std::to_string(k_max_scatter_node_inputs) + " inputs";
        }
        for (const std::string& in : n.inputs) {
            if (!find_node(g, in, i)) return at() + "input \"" + in + "\" is not a node listed before it";
        }
        const ScatterSubgraph* sub = find_subgraph(library, n.subgraph);
        if (sub == nullptr) return at() + "runs \"" + n.subgraph + "\", which is not a graph of the scene's scatter_graphs";
        for (const CallFrame* c = &f; c != nullptr; c = c->caller) {
            if (c->name == n.subgraph) {
                return at() + "runs \"" + n.subgraph + "\" inside itself: a graph may not run itself, directly or through others";
            }
        }
        if (f.depth >= k_max_scatter_call_depth) {
            return at() + "subgraphs run inside subgraphs at most " + std::to_string(k_max_scatter_call_depth) + " deep";
        }
        if (sub->graph.nodes.empty()) return at() + "\"" + sub->name + "\" has no nodes";
        const std::string& out = sub->graph.output.empty() ? sub->graph.nodes.back().id : sub->graph.output;
        if (!find_node(sub->graph, out, sub->graph.nodes.size())) {
            return at() + "the output \"" + out + "\" of \"" + sub->name + "\" is not one of its nodes";
        }
        const CallPrefix inner{f.prefix, n.id};
        const CallFrame next{&sub->graph, &inner, &n, &f, sub->name, f.depth + 1};
        if (auto bad = walk_expanded(next, library, count, emit)) return bad;
        if (auto bad = counted()) return bad;
        if (!emit(nullptr, f.prefix, n.id, &inner, std::span<const std::string>(&out, 1))) return std::string{};
    }
    return std::nullopt;
}

} // namespace

bool has_subgraph_nodes(const ScatterGraph& graph) {
    return std::any_of(graph.nodes.begin(), graph.nodes.end(),
                       [](const ScatterNode& n) { return n.op == ScatterOp::subgraph || n.op == ScatterOp::input; });
}

std::optional<std::string> expand_scatter_graph(const ScatterGraph& graph, std::span<const ScatterSubgraph> library,
                                                ScatterGraph& out) {
    ScatterGraph flat;
    flat.output = graph.output;
    usize count = 0;
    const CallFrame root{&graph, nullptr, nullptr, nullptr, {}, 0};
    auto bad = walk_expanded(root, library, count,
                             [&](const ScatterNode* node, const CallPrefix* prefix, std::string_view id,
                                 const CallPrefix* in_prefix, std::span<const std::string> ins) {
                                 ScatterNode n = node != nullptr ? *node : pass_node();
                                 n.id = flat_id(prefix, id);
                                 n.inputs.clear();
                                 for (const std::string& in : ins) n.inputs.push_back(flat_id(in_prefix, in));
                                 flat.nodes.push_back(std::move(n));
                                 return true;
                             });
    if (bad) return bad;
    out = std::move(flat);
    return std::nullopt;
}

bool expands_to(const ScatterGraph& graph, std::span<const ScatterSubgraph> library, const ScatterGraph& flat) {
    usize count = 0;
    const CallFrame root{&graph, nullptr, nullptr, nullptr, {}, 0};
    if (flat.nodes.empty()) {
        // A graph that cannot be expanded places nothing: placed_layers gives it no nodes.
        const auto bad = walk_expanded(root, library, count, [](const ScatterNode*, const CallPrefix*, std::string_view, const CallPrefix*, std::span<const std::string>) { return true; });
        return bad ? flat.output.empty() : graph.nodes.empty() && flat.output == graph.output;
    }
    if (flat.output != graph.output) return false;
    usize next = 0;
    const auto bad = walk_expanded(root, library, count,
                                   [&](const ScatterNode* node, const CallPrefix* prefix, std::string_view id,
                                       const CallPrefix* in_prefix, std::span<const std::string> ins) {
                                       if (next >= flat.nodes.size()) return false;
                                       const ScatterNode& n = flat.nodes[next++];
                                       if (!is_flat_id(prefix, id, n.id) || n.inputs.size() != ins.size()) return false;
                                       for (usize k = 0; k < ins.size(); ++k) {
                                           if (!is_flat_id(in_prefix, ins[k], n.inputs[k])) return false;
                                       }
                                       return same_but_wires(node != nullptr ? *node : pass_node(), n);
                                   });
    return !bad && next == flat.nodes.size();
}

bool same_placed_graph(const ScatterGraph& a, const ScatterGraph& b) {
    if (a.output != b.output || a.nodes.size() != b.nodes.size()) return false;
    for (usize k = 0; k < a.nodes.size(); ++k) {
        const ScatterNode& m = a.nodes[k];
        const ScatterNode& n = b.nodes[k];
        if (m.id != n.id || m.inputs != n.inputs || !same_but_wires(m, n)) return false;
    }
    return true;
}

std::optional<std::string> check_written_scatter_graph(const ScatterGraph& graph) {
    if (graph.nodes.empty() || graph.nodes.size() > k_max_scatter_nodes) {
        return "a graph has 1 to " + std::to_string(k_max_scatter_nodes) + " nodes";
    }
    for (const ScatterNode& n : graph.nodes) {
        if (n.id.empty() || n.id.size() > k_max_name_bytes) return "a node's id is 1 to 128 bytes";
        if (n.op == ScatterOp::input && n.index >= k_max_scatter_node_inputs) {
            return "node \"" + n.id + "\" (input): index is 0 to " + std::to_string(k_max_scatter_node_inputs - 1);
        }
        if (n.op == ScatterOp::subgraph && (n.subgraph.empty() || n.subgraph.size() > k_max_name_bytes)) {
            return "node \"" + n.id + "\" (subgraph): names a graph of the scene's scatter_graphs (1 to 128 bytes)";
        }
    }
    return std::nullopt;
}

bool scatter_graph_runs(const ScatterGraph& graph, std::string_view name) {
    return std::any_of(graph.nodes.begin(), graph.nodes.end(),
                       [&](const ScatterNode& n) { return n.op == ScatterOp::subgraph && n.subgraph == name; });
}

std::optional<std::string> check_scatter_subgraph(std::span<const ScatterSubgraph> library, usize index) {
    const ScatterSubgraph& sub = library[index];
    if (sub.name.empty() || sub.name.size() > k_max_name_bytes) return "a library graph's name is 1 to 128 bytes";
    const std::string at = "graph \"" + sub.name + "\": ";
    if (auto bad = check_written_scatter_graph(sub.graph)) return at + *bad;
    u32 inputs = 0;
    for (const ScatterNode& n : sub.graph.nodes) {
        if (n.op == ScatterOp::paint) {
            return at + "node \"" + n.id + "\" (paint): brushes paint a layer's own graph, so a library graph has no paint nodes";
        }
        if (n.op == ScatterOp::input) inputs = std::max(inputs, n.index + 1);
    }
    // Run as a layer would, on stand-ins for its inputs (sample nodes) with as many items as a layer
    // may have: wires, ranges, reach and caps are checked as for a layer's graph (each layer running
    // it is checked again with its own inputs and items).
    ScatterGraph runs;
    ScatterNode call;
    call.id = sub.name;
    call.op = ScatterOp::subgraph;
    call.subgraph = sub.name;
    for (u32 k = 0; k < inputs; ++k) {
        ScatterNode stand_in;
        stand_in.id = "input " + std::to_string(k);
        call.inputs.push_back(stand_in.id);
        runs.nodes.push_back(std::move(stand_in));
    }
    runs.nodes.push_back(std::move(call));
    ScatterGraph flat;
    if (auto bad = expand_scatter_graph(runs, library, flat)) return *bad;
    if (auto bad = check_scatter_graph(flat, k_max_scatter_items)) return *bad;
    return std::nullopt;
}

std::optional<std::string> check_scatter_subgraphs(std::span<const ScatterSubgraph> library) {
    if (library.size() > k_max_scatter_subgraphs) {
        return "a scene has at most " + std::to_string(k_max_scatter_subgraphs) + " library graphs";
    }
    for (usize i = 0; i < library.size(); ++i) {
        for (usize j = 0; j < i; ++j) {
            if (library[j].name == library[i].name) return "graph name \"" + library[i].name + "\" is used twice";
        }
        if (auto bad = check_scatter_subgraph(library, i)) return bad;
    }
    return std::nullopt;
}

bool scatter_layer_avoids_others(const ScatterLayer& layer) {
    if (!layer.avoid.empty()) return true;
    if (!layer.graph) return false;
    for (const ScatterNode& n : layer.graph->nodes) {
        if (n.op == ScatterOp::avoid_layer) return true;
    }
    return false;
}

double scatter_layer_reach(const ScatterLayer& layer) {
    double reach = 0.0;
    for (const ScatterAvoid& a : layer.avoid) reach = std::max(reach, static_cast<double>(a.distance));
    if (!layer.graph) return reach;
    const std::vector<double> need = scatter_graph_reach(*layer.graph);
    for (usize i = 0; i < need.size(); ++i) {
        const ScatterNode& n = layer.graph->nodes[i];
        if (need[i] >= 0.0) reach = std::max(reach, need[i] + (n.op == ScatterOp::avoid_layer ? static_cast<double>(n.distance) : 0.0));
    }
    return reach;
}

float scatter_layer_spacing(const ScatterLayer& layer) {
    if (!layer.graph) return layer.spacing;
    float finest = k_max_scatter_spacing;
    for (const ScatterNode& n : layer.graph->nodes) {
        if (n.op == ScatterOp::sample || n.op == ScatterOp::paint) finest = std::min(finest, n.spacing);
    }
    return finest;
}


namespace {

u64 name_hash(std::string_view name) {
    u64 h = 0xCBF29CE484222325ull; // FNV-1a
    for (const char c : name) h = (h ^ static_cast<u8>(c)) * 0x100000001B3ull;
    return h;
}

// The kinds of the world the layers' graphs look at.
struct Wanted {
    bool water = false, rivers = false, paths = false, places = false;
    bool steps = false; // where rivers' water steps down (along's `sides` steps)
    bool clear = false; // the ground trails and roads keep clear
};
bool world_node(const ScatterNode& n) {
    return n.op == ScatterOp::distance_to || n.op == ScatterOp::along || n.op == ScatterOp::around;
}
Wanted wanted_by(std::span<const ScatterLayer> layers) {
    Wanted w;
    for (const ScatterLayer& l : layers) {
        w.clear = w.clear || scatter_keeps_off_paths(l);
        if (!l.graph) continue;
        for (const ScatterNode& n : l.graph->nodes) {
            if (!world_node(n)) continue;
            w.water = w.water || n.to == ScatterFeature::water;
            w.rivers = w.rivers || n.to == ScatterFeature::rivers;
            w.paths = w.paths || n.to == ScatterFeature::paths;
            w.places = w.places || n.to == ScatterFeature::places;
            w.steps = w.steps || (n.op == ScatterOp::along && n.sides == ScatterSides::steps);
        }
    }
    return w;
}
bool takes(const Wanted& w, const Water& body) {
    return body.visible && (w.water || (w.rivers && body.kind == WaterKind::river));
}
bool takes(const Wanted& w, const RecipeStep& step) {
    // (A path with baked things is taken whatever reads paths now: its frozen things stand.)
    const auto frozen = [&step] {
        return std::any_of(step.baked.begin(), step.baked.end(), [](const BakedStretch& b) { return !b.items.empty(); });
    };
    return step.enabled && ((w.rivers && step.kind == RecipeStepKind::river) ||
                            (step.kind == RecipeStepKind::path &&
                             (w.paths || (w.clear && step.surface != PathSurface::plain) || frozen())));
}

// A river's steps down its path in order (ScatterLine::steps): runs of it falling steeply. Next()
// gives the next one's lip, false after the last. Allocates nothing.
struct StepWalk {
    const std::vector<RiverPoint>& path;
    usize lip = 0; // the step found: its lip's point, how far down the river that is, and its drop
    double lip_along = 0.0;
    double drop = 0.0;
    usize at = 0;
    double at_along = 0.0;

    bool next() {
        while (at + 1 < path.size()) {
            lip = at;
            lip_along = at_along;
            while (at + 1 < path.size()) {
                const double run = std::hypot(path[at + 1].x - path[at].x, path[at + 1].z - path[at].z);
                const bool falls = run > 0.0 && level(at) - level(at + 1) >= k_step_steep * run;
                if (!falls && at > lip) break; // (this stretch may begin no step: looked at next)
                ++at;
                at_along += run;
                if (!falls) break;
            }
            drop = level(lip) - level(at);
            const bool fell = level(lip) - level(lip + 1) >= k_step_steep * std::hypot(path[lip + 1].x - path[lip].x, path[lip + 1].z - path[lip].z);
            // (A cut in the path, as where flow is held back by a hole, is a jump in the level, no step.)
            if (fell && at_along - lip_along >= k_step_run && drop >= k_step_least && drop < k_step_most) return true;
        }
        return false;
    }
    double level(usize k) const { return static_cast<double>(path[k].level); }
};

// Whether two rivers of the same path step down at the same places. (Not by how much: water rising or
// sinking while the world runs moves no boulder.)
bool same_steps(const std::vector<RiverPoint>& a, const std::vector<RiverPoint>& b) {
    StepWalk p{a}, q{b};
    for (;;) {
        const bool more = p.next();
        if (more != q.next()) return false;
        if (!more) return true;
        if (p.lip != q.lip) return false;
    }
}

// What the nodes read of each: alike when these are (`steps`: a river's steps are looked at too).
bool same_shape(const Water& a, const Water& b, bool steps) {
    if (a.name != b.name || a.kind != b.kind || a.outline != b.outline || a.path.size() != b.path.size()) return false;
    bool levels = true;
    for (usize k = 0; k < a.path.size(); ++k) {
        const RiverPoint &p = a.path[k], &q = b.path[k];
        if (p.x != q.x || p.z != q.z || p.width != q.width) return false;
        levels = levels && p.level == q.level;
    }
    if (steps && !levels && a.kind == WaterKind::river && !same_steps(a.path, b.path)) return false;
    return a.kind != WaterKind::sea || high_water(a) == high_water(b); // (the sea is all level)
}
// (Baked stretches count: where along nodes place, and what stands there instead; their decals do not.)
bool same_bake(const RecipeStep& a, const RecipeStep& b) {
    if (a.baked.shares(b.baked)) return true; // (the same list: alike without looking, each frame)
    if (a.baked.size() != b.baked.size()) return false;
    for (usize k = 0; k < a.baked.size(); ++k) {
        const BakedStretch &p = a.baked[k], &q = b.baked[k];
        if (p.from != q.from || p.to != q.to || p.layers != q.layers || p.items != q.items) return false;
    }
    return true;
}
// (Where what stands beside them stands, and its wires; not what it is or how it is turned.)
bool same_beside(const RecipeStep& a, const RecipeStep& b) {
    if (a.props.size() != b.props.size() || a.prop_changes.size() != b.prop_changes.size()) return false;
    for (usize k = 0; k < a.props.size(); ++k) {
        const RoadPropRule &p = a.props[k], &q = b.props[k];
        if (p.kit.empty() != q.kit.empty() || p.placing != q.placing || p.side != q.side || p.spacing != q.spacing ||
            p.offset != q.offset || p.start != q.start || p.jitter != q.jitter || p.seed != q.seed || p.speed != q.speed ||
            p.lead != q.lead || p.wires != q.wires || p.wire_count != q.wire_count || p.wire_spread != q.wire_spread) {
            return false;
        }
    }
    for (usize k = 0; k < a.prop_changes.size(); ++k) {
        const RoadPropChange &p = a.prop_changes[k], &q = b.prop_changes[k];
        if (p.rule != q.rule || p.slot != q.slot || p.removed != q.removed || p.dx != q.dx || p.dz != q.dz) return false;
    }
    return true;
}
bool same_shape(const RecipeStep& a, const RecipeStep& b) {
    return a.name == b.name && a.kind == b.kind && a.path == b.path && a.surface == b.surface && same_beside(a, b) && same_bake(a, b);
}
bool same_shape(const Place& a, const Place& b) {
    return a.name == b.name && a.position.x == b.position.x && a.position.z == b.position.z && a.radius == b.radius &&
           a.tags == b.tags;
}

// A box round each, its widths included (a spline bends a little past its points).
ScatterArea box_of(const Water& w) {
    ScatterArea a{1e300, 1e300, -1e300, -1e300};
    const auto add = [&](double x, double z, double h) {
        a.from_x = std::min(a.from_x, x - h), a.to_x = std::max(a.to_x, x + h);
        a.from_z = std::min(a.from_z, z - h), a.to_z = std::max(a.to_z, z + h);
    };
    if (w.kind == WaterKind::sea) return {-1e9, -1e9, 1e9, 1e9};
    for (const WaterPoint& p : w.outline) add(p.x, p.z, 0.0);
    for (const RiverPoint& p : w.path) add(p.x, p.z, p.width * 0.5);
    return a;
}
ScatterArea box_of(const RecipeStep& s) {
    ScatterArea a{1e300, 1e300, -1e300, -1e300};
    double beside = 0.0, moved = 0.0; // how far past the edge what stands along it reaches, and by hand
    for (const RoadPropRule& r : s.props) beside = std::max(beside, static_cast<double>(std::fabs(r.offset) + 0.5f * r.wire_spread));
    for (const RoadPropChange& c : s.prop_changes) moved = std::max(moved, static_cast<double>(std::max(std::fabs(c.dx), std::fabs(c.dz))));
    for (const RecipePathPoint& p : s.path) {
        const double h = p.width * 0.5 + 16.0 + beside + moved;
        a.from_x = std::min(a.from_x, p.x - h), a.to_x = std::max(a.to_x, p.x + h);
        a.from_z = std::min(a.from_z, p.z - h), a.to_z = std::max(a.to_z, p.z + h);
    }
    // (Baked placements stay where they were frozen, wherever the path has gone since.)
    for (const BakedStretch& b : s.baked) {
        for (const BakedItem& it : b.items) {
            a.from_x = std::min(a.from_x, it.x - 4.0), a.to_x = std::max(a.to_x, it.x + 4.0);
            a.from_z = std::min(a.from_z, it.z - 4.0), a.to_z = std::max(a.to_z, it.z + 4.0);
        }
    }
    return a;
}
ScatterArea box_of(const Place& p) {
    return {p.position.x - p.radius, p.position.z - p.radius, p.position.x + p.radius, p.position.z + p.radius};
}

// Boxes of what differs between two lists, matched by name (and, among those alike in name, order).
template <typename T, typename Same>
void changes_of(const std::vector<T>& before, const std::vector<T>& after, std::vector<ScatterArea>& out, const Same& same) {
    const auto key = [](const std::vector<T>& list, usize i) {
        usize nth = 0;
        for (usize k = 0; k < i; ++k) nth += list[k].name == list[i].name ? 1u : 0u;
        return std::pair<const std::string&, usize>{list[i].name, nth};
    };
    const auto find = [&](const std::vector<T>& list, const std::pair<const std::string&, usize>& want) -> const T* {
        usize nth = 0;
        for (const T& t : list) {
            if (t.name == want.first && nth++ == want.second) return &t;
        }
        return nullptr;
    };
    // (Quadratic in a list's length only when names repeat; the lists are what graphs look at.)
    for (usize i = 0; i < before.size(); ++i) {
        const T* now = find(after, key(before, i));
        if (now == nullptr || !same(before[i], *now)) {
            out.push_back(box_of(before[i]));
            if (now != nullptr) out.push_back(box_of(*now));
        }
    }
    for (usize i = 0; i < after.size(); ++i) {
        if (find(before, key(after, i)) == nullptr) out.push_back(box_of(after[i]));
    }
}

u64 square_key(i64 x, i64 z) { return (static_cast<u64>(static_cast<u32>(x)) << 32) | static_cast<u32>(z); }
i64 square_of(double v) { return static_cast<i64>(std::floor(v / k_feature_bin)); }

// Calls `each(index)` for each entry of `squares` in the squares over [x0, x1] x [z0, z1] (an entry
// in several squares more than once).
template <typename Each>
void each_in(const std::vector<std::pair<u64, u32>>& squares, double x0, double z0, double x1, double z1, const Each& each) {
    if (squares.empty()) return;
    for (i64 j = square_of(z0); j <= square_of(z1); ++j) {
        for (i64 i = square_of(x0); i <= square_of(x1); ++i) {
            const u64 k = square_key(i, j);
            auto it = std::lower_bound(squares.begin(), squares.end(), std::pair<u64, u32>{k, 0});
            for (; it != squares.end() && it->first == k; ++it) each(it->second);
        }
    }
}

} // namespace

ScatterFeatureInputs scatter_feature_inputs(const std::vector<Water>& water, const GroundRecipe& recipe,
                                            const std::vector<Place>& places, std::span<const ScatterLayer> layers) {
    ScatterFeatureInputs out;
    const Wanted w = wanted_by(layers);
    for (const Water& body : water) {
        if (takes(w, body)) out.water.push_back(body);
    }
    for (const RecipeStep& step : recipe.steps) {
        if (takes(w, step)) out.lines.push_back(step);
    }
    if (w.places) out.places = places;
    out.steps = w.steps;
    out.clear = w.clear;
    out.looks = w.rivers || w.paths;
    return out;
}

ScatterFeatureInputs scatter_feature_inputs(const Scene& scene, std::span<const ScatterLayer> layers) {
    return scatter_feature_inputs(scene.water, scene.recipe, scene.places, layers);
}

bool scatter_world_changed(const ScatterFeatureInputs& seen, const Scene& scene, std::span<const ScatterLayer> layers) {
    const Wanted w = wanted_by(layers);
    if (w.steps != seen.steps || w.clear != seen.clear || (w.rivers || w.paths) != seen.looks) return true;
    usize k = 0;
    for (const Water& body : scene.water) {
        if (!takes(w, body)) continue;
        if (k >= seen.water.size() || !same_shape(body, seen.water[k++], w.steps)) return true;
    }
    if (k != seen.water.size()) return true;
    k = 0;
    for (const RecipeStep& step : scene.recipe.steps) {
        if (!takes(w, step)) continue;
        if (k >= seen.lines.size() || !same_shape(step, seen.lines[k++])) return true;
    }
    if (k != seen.lines.size()) return true;
    if (!w.places) return !seen.places.empty();
    if (scene.places.size() != seen.places.size()) return true;
    for (usize i = 0; i < scene.places.size(); ++i) {
        if (!same_shape(scene.places[i], seen.places[i])) return true;
    }
    return false;
}

void scatter_world_share(ScatterFeatureInputs& seen, const Scene& scene, std::span<const ScatterLayer> layers) {
    const Wanted w = wanted_by(layers);
    usize k = 0;
    for (const RecipeStep& step : scene.recipe.steps) {
        if (!takes(w, step)) continue;
        if (k >= seen.lines.size()) return;
        RecipeStep& mine = seen.lines[k++];
        if (!mine.baked.shares(step.baked) && same_bake(mine, step)) mine.baked = step.baked;
    }
}

std::vector<ScatterArea> scatter_world_changes(const ScatterFeatureInputs& before, const ScatterFeatureInputs& after) {
    std::vector<ScatterArea> out;
    const bool steps = before.steps || after.steps;
    const auto same = [](const auto& a, const auto& b) { return same_shape(a, b); };
    changes_of(before.water, after.water, out, [steps](const Water& a, const Water& b) { return same_shape(a, b, steps); });
    const usize first_line = out.size();
    changes_of(before.lines, after.lines, out, same);
    // (A road laid over another's pole, or gone from under it, takes or gives back the wires to the
    // poles next to it too.)
    if (after.clear && out.size() != first_line) {
        double span = 0.0;
        for (const std::vector<RecipeStep>* lines : {&before.lines, &after.lines}) {
            for (const RecipeStep& step : *lines) {
                for (const RoadPropRule& r : step.props) {
                    if (r.wires) span = std::max(span, static_cast<double>(r.spacing * (1.95f + 2.0f * r.jitter) + r.wire_spread)); // (as road_prop_wires)
                }
            }
        }
        for (usize k = first_line; k < out.size(); ++k) {
            out[k].from_x -= span, out[k].to_x += span;
            out[k].from_z -= span, out[k].to_z += span;
        }
    }
    changes_of(before.places, after.places, out, same);
    // A layer that keeps off paths came or went: by every one of them, alike or not.
    if (before.clear != after.clear) {
        for (const RecipeStep& step : after.lines) {
            if (step.kind == RecipeStepKind::path && step.surface != PathSurface::plain) out.push_back(box_of(step));
        }
    }
    return out;
}

double scatter_world_reach(std::span<const ScatterLayer> layers) {
    double reach = 0.0, past = 0.0;
    for (const ScatterLayer& l : layers) {
        past = std::max(past, scatter_layer_reach(l));
        if (!l.graph) continue;
        for (const ScatterNode& n : l.graph->nodes) {
            if (n.op == ScatterOp::distance_to) reach = std::max(reach, std::min(k_far, static_cast<double>(std::max(std::fabs(n.min), std::fabs(n.max)) + n.fade)));
            if (n.op == ScatterOp::along) reach = std::max(reach, std::fabs(static_cast<double>(n.offset)) + n.spacing);
            if (n.op == ScatterOp::around) reach = std::max(reach, static_cast<double>(n.max));
        }
    }
    return reach + past + k_max_scatter_graph_reach;
}

bool scatter_keeps_off_paths(const ScatterLayer& layer) {
    if (!layer.keep_off_paths || layer.dense || layer.items.empty()) return false;
    return !layer.graph || std::none_of(layer.graph->nodes.begin(), layer.graph->nodes.end(), [](const ScatterNode& n) {
        return world_node(n) && n.to == ScatterFeature::paths;
    });
}

namespace {

// The ground a trail or road (`path`: its line) keeps clear: itself with a margin, and what its
// rules stand along it (where they stand it, changed by hand or moved off another road too), with
// the wires between, straight from one to the next as they hang. (Rails along a drop are the
// ground's to say, unknown here: the margin holds those at the usual half metre or so.)
void clear_beside(const RecipeStep& step, const ScatterLine& path, const RoadPropRoads& roads, std::vector<ScatterLine>& out) {
    const auto clear_line = [&out]() -> ScatterLine& {
        ScatterLine& line = out.emplace_back();
        line.kind = ScatterFeature::paths;
        line.recipe = line.clear = true;
        return line;
    };
    ScatterLine& own = clear_line();
    own.samples = path.samples;
    for (ScatterLine::Sample& p : own.samples) p.half += step.surface == PathSurface::road ? k_road_clear : k_trail_clear;
    if (step.props.empty()) return;
    const std::vector<RecipePathSample> spline = recipe_path_spline(step.path);
    const std::vector<RoadPropPlace> places = road_prop_places(
        spline, step.props, step.prop_changes, {},
        [&](double x, double z, double along) { return roads.taken(step.path, x, z, along); });
    if (places.empty()) return;
    ScatterLine& beside = clear_line();
    beside.pairs = true;
    const auto piece = [&](double ax, double az, double bx, double bz, float half) {
        beside.samples.push_back({ax, az, 0.0, half});
        beside.samples.push_back({bx, bz, 0.0, half});
    };
    for (const RoadPropPlace& p : places) piece(p.x, p.z, p.x, p.z, k_prop_clear);
    for (const RoadPropWire& w : road_prop_wires(places, step.props)) {
        const RoadPropPlace &a = places[w.from], &b = places[w.to];
        const RoadPropRule& r = step.props[w.rule];
        const float half = k_wire_clear + (r.wire_count > 1 ? 0.5f * r.wire_spread : 0.0f);
        // (In pieces no longer than a square: a long span's own box would fill many.)
        const int n = std::max(1, static_cast<int>(std::ceil(std::hypot(b.x - a.x, b.z - a.z) / k_feature_bin)));
        for (int k = 0; k < n; ++k) {
            const double t0 = static_cast<double>(k) / n, t1 = static_cast<double>(k + 1) / n;
            piece(a.x + (b.x - a.x) * t0, a.z + (b.z - a.z) * t0, a.x + (b.x - a.x) * t1, a.z + (b.z - a.z) * t1, half);
        }
    }
}

} // namespace

ScatterFeatures make_scatter_features(const ScatterFeatureInputs& in) {
    ScatterFeatures out;
    std::unordered_map<u64, u64> named; // lines made so far of each name and kind
    std::vector<ScatterLine> clear;     // (after the lines themselves, whose order the nodes' points follow)
    std::vector<SurfacedPath> surfaced;  // (what stands beside a road keeps off the others)
    std::optional<RoadPropRoads> roads;
    if (in.clear) {
        GroundRecipe recipe;
        for (const RecipeStep& step : in.lines) {
            if (step.kind != RecipeStepKind::path) continue;
            RecipeStep bare; // (no baked things or pictures copied)
            bare.name = step.name;
            bare.kind = step.kind;
            bare.surface = step.surface;
            bare.layer = step.layer;
            bare.path = step.path;
            recipe.steps.push_back(std::move(bare));
        }
        surfaced = surfaced_paths(recipe);
        roads.emplace(surfaced);
    }
    const auto finish = [&](ScatterLine& line) {
        if (line.samples.size() < 2) return;
        line.x0 = line.x1 = line.samples[0].x;
        line.z0 = line.z1 = line.samples[0].z;
        for (const ScatterLine::Sample& p : line.samples) {
            const double h = p.half;
            line.widest = std::max(line.widest, p.half);
            line.x0 = std::min(line.x0, p.x - h), line.x1 = std::max(line.x1, p.x + h);
            line.z0 = std::min(line.z0, p.z - h), line.z1 = std::max(line.z1, p.z + h);
        }
        // By name, kind and which of that name it is (not where it lies: a filling lake's shore moves,
        // its rows should not reshuffle).
        if (line.clear) {
            out.lines.push_back(std::move(line)); // (no node's: it sows nothing)
            return;
        }
        const u64 base = mix(name_hash(line.name) ^ mix(static_cast<u64>(line.kind) + (line.recipe ? 8u : 0u)));
        line.seed = mix(base ^ mix(named[base]++ + 0x9E37u));
        if (line.lake) {
            const usize n = static_cast<usize>((line.z1 - line.z0) / k_lake_row) + 1;
            line.rows.resize(n);
            for (usize k = 0; k + 1 < line.samples.size(); ++k) {
                const double za = line.samples[k].z, zb = line.samples[k + 1].z;
                const usize r0 = static_cast<usize>((std::min(za, zb) - line.z0) / k_lake_row);
                const usize r1 = std::min(n - 1, static_cast<usize>((std::max(za, zb) - line.z0) / k_lake_row));
                for (usize r = r0; r <= r1; ++r) line.rows[r].push_back(static_cast<u32>(k));
            }
        }
        out.lines.push_back(std::move(line));
    };
    for (const Water& body : in.water) {
        if (body.kind == WaterKind::sea) {
            out.seas.push_back(high_water(body)); // (the shore: where it reaches at high tide)
            continue;
        }
        ScatterLine line;
        line.kind = body.kind == WaterKind::river ? ScatterFeature::rivers : ScatterFeature::water;
        line.lake = body.kind == WaterKind::lake;
        line.name = body.name;
        double along = 0.0;
        const auto add = [&](double x, double z, float half) {
            if (!line.samples.empty()) along += std::hypot(x - line.samples.back().x, z - line.samples.back().z);
            line.samples.push_back({x, z, along, half});
        };
        if (line.lake) {
            for (const WaterPoint& p : body.outline) add(p.x, p.z, 0.0f);
            if (!body.outline.empty()) add(body.outline[0].x, body.outline[0].z, 0.0f); // closed
        } else {
            for (const RiverPoint& p : body.path) add(p.x, p.z, p.width * 0.5f);
            for (StepWalk w{body.path}; w.next();) {
                line.steps.push_back({w.lip_along, body.path[w.lip].x, body.path[w.lip].z, static_cast<float>(w.drop)});
            }
        }
        finish(line);
    }
    for (const RecipeStep& step : in.lines) {
        ScatterLine line;
        line.kind = step.kind == RecipeStepKind::river ? ScatterFeature::rivers : ScatterFeature::paths;
        line.recipe = true;
        line.name = step.name;
        for (const RecipePathSample& p : recipe_path_spline(step.path)) line.samples.push_back({p.x, p.z, p.along, p.width * 0.5f});
        for (const BakedStretch& b : step.baked) {
            line.baked.emplace_back(b.from, b.to);
            // (Layer names kept once, the things by index: a whole road baked is tens of thousands.)
            std::vector<u32> names(b.layers.size());
            for (usize k = 0; k < b.layers.size(); ++k) {
                const auto at = std::find(out.baked_layers.begin(), out.baked_layers.end(), b.layers[k]);
                names[k] = static_cast<u32>(at - out.baked_layers.begin());
                if (at == out.baked_layers.end()) out.baked_layers.push_back(b.layers[k]);
            }
            for (const BakedItem& it : b.items) {
                if (it.layer >= b.layers.size()) continue;
                out.baked.push_back({names[it.layer], it.item, it.x, it.z, it.scale, it.yaw, it.align, it.sink});
            }
        }
        if (in.clear && step.kind == RecipeStepKind::path && step.surface != PathSurface::plain) clear_beside(step, line, *roads, clear);
        finish(line);
    }
    for (ScatterLine& line : clear) finish(line);
    for (u32 l = 0; l < out.lines.size(); ++l) {
        const ScatterLine& line = out.lines[l];
        for (u32 k = 0; k + 1 < line.samples.size(); k += line.pairs ? 2 : 1) {
            const ScatterLine::Sample &a = line.samples[k], &b = line.samples[k + 1];
            const double h = std::max(a.half, b.half);
            const u32 id = static_cast<u32>(out.stretches.size());
            out.stretches.push_back({l, k});
            for (i64 j = square_of(std::min(a.z, b.z) - h); j <= square_of(std::max(a.z, b.z) + h); ++j) {
                for (i64 i = square_of(std::min(a.x, b.x) - h); i <= square_of(std::max(a.x, b.x) + h); ++i) {
                    out.stretch_squares.push_back({square_key(i, j), id});
                }
            }
        }
    }
    out.places = in.places;
    for (u32 k = 0; k < out.places.size(); ++k) {
        const Place& p = out.places[k];
        for (i64 j = square_of(p.position.z - p.radius); j <= square_of(p.position.z + p.radius); ++j) {
            for (i64 i = square_of(p.position.x - p.radius); i <= square_of(p.position.x + p.radius); ++i) {
                out.place_squares.push_back({square_key(i, j), k});
            }
        }
    }
    for (u32 k = 0; k < out.baked.size(); ++k) {
        out.baked_squares.push_back({square_key(square_of(out.baked[k].x), square_of(out.baked[k].z)), k});
    }
    std::sort(out.baked_squares.begin(), out.baked_squares.end());
    std::sort(out.stretch_squares.begin(), out.stretch_squares.end());
    std::sort(out.place_squares.begin(), out.place_squares.end());
    return out;
}

bool in_lake(const ScatterLine& lake, double x, double z) {
    if (!lake.lake || x < lake.x0 || x > lake.x1 || z < lake.z0 || z > lake.z1 || lake.rows.empty()) return false;
    const usize r = std::min(lake.rows.size() - 1, static_cast<usize>((z - lake.z0) / k_lake_row));
    bool in = false;
    for (const u32 k : lake.rows[r]) { // even-odd, as inside_outline
        const ScatterLine::Sample &p = lake.samples[k + 1], &q = lake.samples[k];
        if ((p.z > z) != (q.z > z) && x < (q.x - p.x) * (z - p.z) / (q.z - p.z) + p.x) in = !in;
    }
    return in;
}

namespace {

// Whether line `l` is one a node looking at `to` (named `match`, if any) sees.
// (none: the ground kept clear, which no node sees)
bool sees(const ScatterLine& l, std::optional<ScatterFeature> feature, const std::string& match) {
    if (!feature || l.clear) return !feature && l.clear;
    const ScatterFeature to = *feature;
    if (!match.empty() && l.name != match) return false;
    switch (to) {
    case ScatterFeature::water: return !l.recipe; // lakes and the water's rivers
    case ScatterFeature::rivers: return l.kind == ScatterFeature::rivers;
    case ScatterFeature::paths: return l.kind == ScatterFeature::paths;
    default: return false;
    }
}

// The stretches a node sees near a box, found by the features' squares, each once (by line, then
// along it).
std::vector<u32> stretches_near(const ScatterFeatures& f, std::optional<ScatterFeature> to, const std::string& match, const Box& b) {
    std::vector<u32> ids;
    each_in(f.stretch_squares, b.x0, b.z0, b.x1, b.z1, [&](u32 id) {
        const auto [l, k] = f.stretches[id];
        if (!sees(f.lines[l], to, match)) return;
        const ScatterLine::Sample &a = f.lines[l].samples[k], &c = f.lines[l].samples[k + 1];
        const double h = std::max(a.half, c.half);
        if (std::max(a.x, c.x) + h < b.x0 || std::min(a.x, c.x) - h > b.x1 || std::max(a.z, c.z) + h < b.z0 ||
            std::min(a.z, c.z) - h > b.z1) {
            return;
        }
        ids.push_back(id);
    });
    std::sort(ids.begin(), ids.end());
    ids.erase(std::unique(ids.begin(), ids.end()), ids.end());
    return ids;
}

// The stretches near a box binned finely, for "how far is the nearest edge": rings of bins are
// looked at outward from the place until none nearer can be found.
class NearLines {
public:
    NearLines(const ScatterFeatures& f, std::optional<ScatterFeature> to, const std::string& match, const Box& box, double reach)
        : m_f(f), m_box(box.grown(reach)), m_reach(reach) {
        const std::vector<u32> near = stretches_near(f, to, match, m_box);
        for (const u32 id : near) {
            const auto [l, k] = f.stretches[id];
            m_widest = std::max(m_widest, static_cast<double>(std::max(f.lines[l].samples[k].half, f.lines[l].samples[k + 1].half)));
        }
        // A few rings of bins reach as far as an edge can be found.
        m_bin = std::clamp((reach + m_widest) / 4.0, 2.0, 64.0);
        m_sx = static_cast<i64>((m_box.x1 - m_box.x0) / m_bin) + 1;
        m_sz = static_cast<i64>((m_box.z1 - m_box.z0) / m_bin) + 1;
        m_head.assign(static_cast<usize>(m_sx * m_sz), 0);
        for (const u32 id : near) {
            const auto [l, k] = f.stretches[id];
            const ScatterLine::Sample &a = f.lines[l].samples[k], &b = f.lines[l].samples[k + 1];
            const double h = std::max(a.half, b.half);
            for (i64 j = bin(std::min(a.z, b.z) - h, m_box.z0, m_sz); j <= bin(std::max(a.z, b.z) + h, m_box.z0, m_sz); ++j) {
                for (i64 i = bin(std::min(a.x, b.x) - h, m_box.x0, m_sx); i <= bin(std::max(a.x, b.x) + h, m_box.x0, m_sx); ++i) {
                    u32& head = m_head[static_cast<usize>(j * m_sx + i)];
                    m_links.push_back({id, head});
                    head = static_cast<u32>(m_links.size());
                }
            }
        }
        for (const ScatterLine& l : f.lines) {
            if (l.lake && sees(l, to, match) && l.x1 >= m_box.x0 && l.x0 <= m_box.x1 && l.z1 >= m_box.z0 && l.z0 <= m_box.z1) {
                m_lakes.push_back(&l);
            }
        }
    }
    // Metres from (x, z) to the nearest edge (negative inside a strip), or infinity past the reach.
    double distance(double x, double z) const {
        double best = std::numeric_limits<double>::infinity();
        if (m_links.empty()) return best;
        const i64 bx = bin(x, m_box.x0, m_sx), bz = bin(z, m_box.z0, m_sz);
        const i64 rings = static_cast<i64>(std::ceil((m_reach + m_widest) / m_bin)) + 1;
        for (i64 r = 0; r <= rings; ++r) {
            for (i64 j = bz - r; j <= bz + r; ++j) {
                if (j < 0 || j >= m_sz) continue;
                const bool edge_row = j == bz - r || j == bz + r;
                for (i64 i = bx - r; i <= bx + r; i += edge_row ? 1 : 2 * r) {
                    if (i >= 0 && i < m_sx) best = std::min(best, in_bin(i, j, x, z));
                    if (r == 0) break;
                }
            }
            // Anything in a ring further out is at least r bins away, less its half width.
            if (best <= static_cast<double>(r) * m_bin - m_widest) break;
        }
        return best <= m_reach ? best : std::numeric_limits<double>::infinity();
    }
    bool none() const { return m_links.empty(); }
    // Whether (x, z) is in a strip: one that holds it is in its own bin (strips are binned by
    // their boxes, widths included), so no ring round it is looked at.
    bool inside(double x, double z) const {
        if (m_links.empty()) return false;
        for (u32 k = m_head[static_cast<usize>(bin(z, m_box.z0, m_sz) * m_sx + bin(x, m_box.x0, m_sx))]; k != 0; k = m_links[k - 1].next) {
            const auto [l, s] = m_f.stretches[m_links[k - 1].stretch];
            const ScatterLine::Sample &a = m_f.lines[l].samples[s], &b = m_f.lines[l].samples[s + 1];
            const double dx = b.x - a.x, dz = b.z - a.z, len2 = dx * dx + dz * dz;
            const double t = len2 > 0.0 ? std::clamp(((x - a.x) * dx + (z - a.z) * dz) / len2, 0.0, 1.0) : 0.0;
            const double ex = x - (a.x + dx * t), ez = z - (a.z + dz * t), half = a.half + (b.half - a.half) * t;
            if (ex * ex + ez * ez <= half * half) return true;
        }
        return false;
    }
    bool in_a_lake(double x, double z) const {
        for (const ScatterLine* l : m_lakes) {
            if (in_lake(*l, x, z)) return true;
        }
        return false;
    }

private:
    double in_bin(i64 i, i64 j, double x, double z) const {
        double best = std::numeric_limits<double>::infinity();
        for (u32 k = m_head[static_cast<usize>(j * m_sx + i)]; k != 0; k = m_links[k - 1].next) {
            const auto [l, s] = m_f.stretches[m_links[k - 1].stretch];
            const ScatterLine::Sample &a = m_f.lines[l].samples[s], &b = m_f.lines[l].samples[s + 1];
            const double dx = b.x - a.x, dz = b.z - a.z, len2 = dx * dx + dz * dz;
            const double t = len2 > 0.0 ? std::clamp(((x - a.x) * dx + (z - a.z) * dz) / len2, 0.0, 1.0) : 0.0;
            best = std::min(best, std::hypot(x - (a.x + dx * t), z - (a.z + dz * t)) - (a.half + (b.half - a.half) * t));
        }
        return best;
    }
    struct Link {
        u32 stretch; // the features' stretch
        u32 next;    // + 1
    };
    i64 bin(double v, double v0, i64 side) const {
        return std::clamp<i64>(static_cast<i64>(std::floor((v - v0) / m_bin)), 0, side - 1);
    }
    const ScatterFeatures& m_f;
    Box m_box;
    double m_reach = 0.0, m_bin = 1.0, m_widest = 0.0;
    i64 m_sx = 0, m_sz = 0;
    std::vector<u32> m_head;
    std::vector<Link> m_links;
    std::vector<const ScatterLine*> m_lakes;
};

} // namespace

struct scatter_detail::PathClearing::Lines {
    NearLines near;
};
scatter_detail::PathClearing::PathClearing(const ScatterLayer& layer, const ScatterFeatures* features, const Box& box) {
    if (features == nullptr || features->stretches.empty() || !scatter_keeps_off_paths(layer)) return;
    NearLines near(*features, std::nullopt, {}, box, 0.0);
    if (!near.none()) m_lines = std::make_unique<Lines>(Lines{std::move(near)});
}
scatter_detail::PathClearing::~PathClearing() = default;
bool scatter_detail::PathClearing::holds(double x, double z) const {
    return m_lines != nullptr && m_lines->near.inside(x, z);
}

namespace {

// A point on its way through the graph.
struct Pt {
    double x = 0.0, z = 0.0, ground = 0.0;
    Vec3 normal{0.0f, 1.0f, 0.0f};
    float density = 1.0f, scale = 1.0f, yaw = 0.0f, align = -1.0f, sink = 0.0f;
    u64 hash = 0;
    i32 item = -1;    // -1: none given yet
    u8 grounded = 0;  // 0: not read yet; 1: on the ground; 2: no ground there
};
using Pts = std::vector<Pt>;

// A node's own random stream: its id and seed (so inserting another node
// changes nothing of this one's).
u64 salt_of(const ScatterNode& n) {
    u64 h = 0xCBF29CE484222325ull; // FNV-1a
    for (const char c : n.id) h = (h ^ static_cast<u8>(c)) * 0x100000001B3ull;
    return mix(h ^ mix(u64{n.seed}));
}
double chance(u64 hash, u64 salt) { return unit(mix(hash ^ salt)); }

constexpr u64 k_pick_salt = 0x5EEDF00DCAFEull, k_scale_salt = 0x5CA1AB1Eull;

// Points binned by where they stand, for "is any within d" questions.
class Near {
public:
    Near(std::span<const GroundXZ> points, double d) : m_points(points), m_d2(d * d) {
        if (points.empty()) return;
        double x0 = points[0].x, z0 = points[0].z, x1 = x0, z1 = z0;
        for (const GroundXZ& p : points) {
            x0 = std::min(x0, p.x), z0 = std::min(z0, p.z), x1 = std::max(x1, p.x), z1 = std::max(z1, p.z);
        }
        // Bins at least d wide (the 3x3 look-up holds), at most 256 a side.
        m_bin = std::max({d, (x1 - x0) / 256.0, (z1 - z0) / 256.0, 1e-3});
        m_x0 = x0, m_z0 = z0;
        m_sx = static_cast<i64>((x1 - x0) / m_bin) + 1;
        m_sz = static_cast<i64>((z1 - z0) / m_bin) + 1;
        m_head.assign(static_cast<usize>(m_sx * m_sz), 0);
        m_next.assign(points.size(), 0);
        for (usize k = 0; k < points.size(); ++k) {
            u32& head = m_head[bin_of(points[k].x, points[k].z)];
            m_next[k] = head;
            head = static_cast<u32>(k + 1);
        }
    }
    // Calls `each(index)` for every point within d of (x, z) until it returns true; whether one did.
    template <typename Each>
    bool any(double x, double z, const Each& each) const {
        if (m_head.empty()) return false;
        const i64 bx = static_cast<i64>(std::floor((x - m_x0) / m_bin)), bz = static_cast<i64>(std::floor((z - m_z0) / m_bin));
        for (i64 j = std::max<i64>(bz - 1, 0); j <= std::min<i64>(bz + 1, m_sz - 1); ++j) {
            for (i64 i = std::max<i64>(bx - 1, 0); i <= std::min<i64>(bx + 1, m_sx - 1); ++i) {
                for (u32 k = m_head[static_cast<usize>(j * m_sx + i)]; k != 0; k = m_next[k - 1]) {
                    const GroundXZ& p = m_points[k - 1];
                    const double dx = p.x - x, dz = p.z - z;
                    if (dx * dx + dz * dz < m_d2 && each(k - 1)) return true;
                }
            }
        }
        return false;
    }

private:
    usize bin_of(double x, double z) const {
        const i64 i = std::clamp<i64>(static_cast<i64>((x - m_x0) / m_bin), 0, m_sx - 1);
        const i64 j = std::clamp<i64>(static_cast<i64>((z - m_z0) / m_bin), 0, m_sz - 1);
        return static_cast<usize>(j * m_sx + i);
    }
    std::span<const GroundXZ> m_points;
    double m_d2 = 0.0, m_bin = 1.0, m_x0 = 0.0, m_z0 = 0.0;
    i64 m_sx = 0, m_sz = 0;
    std::vector<u32> m_head; // per bin: the first point's index + 1 (0: none)
    std::vector<u32> m_next;
};

std::vector<GroundXZ> where(const Pts& pts) {
    std::vector<GroundXZ> out;
    out.reserve(pts.size());
    for (const Pt& p : pts) out.push_back({p.x, p.z});
    return out;
}

// Reads the ground under a point once: whether it stands on some.
// Whether `along` lies in one of a line's baked stretches (in order, none overlapping).
bool in_baked_range(const std::vector<std::pair<double, double>>& baked, double along) {
    const auto it = std::upper_bound(baked.begin(), baked.end(), along,
                                     [](double a, const std::pair<double, double>& b) { return a < b.second; });
    return it != baked.end() && along >= it->first;
}

bool on_ground(Pt& p, const Terrain& terrain) {
    if (p.grounded == 0) {
        p.grounded = 2;
        if (const std::optional<double> h = terrain.height_at(p.x, p.z)) {
            if (const std::optional<Vec3> normal = ground_normal(terrain, p.x, p.z, terrain.spacing())) {
                p.ground = *h;
                p.normal = *normal;
                p.grounded = 1;
            }
        }
    }
    return p.grounded == 1;
}

template <typename Keep>
void keep_if(Pts& pts, const Keep& keep) {
    std::erase_if(pts, [&](Pt& p) { return !keep(p); });
}

// An index into the items by weight (`only`: those of them; empty: all).
u32 pick_item(const std::vector<ScatterItem>& items, std::span<const u32> only, double r) {
    double total = 0.0;
    const usize count = only.empty() ? items.size() : only.size();
    const auto at = [&](usize k) { return only.empty() ? static_cast<u32>(k) : only[k]; };
    for (usize k = 0; k < count; ++k) total += std::max(0.0f, items[at(k)].weight);
    double pick = r * total;
    usize k = 0;
    for (; k + 1 < count; ++k) {
        pick -= std::max(0.0f, items[at(k)].weight);
        if (pick < 0.0) break;
    }
    return at(k);
}

} // namespace

void scatter_detail::graph_placements(std::span<const ScatterLayer> layers, usize index, const Terrain& terrain,
                                      const Box& box, std::vector<Placement>& out, const ScatterFeatures* features,
                                      std::vector<ScatterNodeStats>* stats, const ScatterGraph* graph,
                                      std::vector<ScatterNodePoint>* points) {
    const ScatterLayer& layer = layers[index];
    if (!layer.graph || layer.items.empty()) return;
    const ScatterGraph& g = graph != nullptr ? *graph : *layer.graph;
    const std::optional<usize> output = scatter_graph_output(g);
    if (!output) return;
    const std::vector<double> need = scatter_graph_reach(g);
    // Each node's inputs (indices), and how many nodes still read each one's points.
    std::vector<std::vector<usize>> inputs(g.nodes.size());
    std::vector<u32> readers(g.nodes.size(), 0);
    for (usize n = 0; n <= *output; ++n) {
        if (need[n] < 0.0) continue;
        for (const std::string& id : g.nodes[n].inputs) {
            const std::optional<usize> in = find_node(g, id, n);
            if (!in) return; // check_scatter_graph refuses this
            inputs[n].push_back(*in);
            ++readers[*in];
        }
    }
    if (stats != nullptr) {
        stats->clear();
        for (usize n = 0; n < g.nodes.size(); ++n) stats->push_back({g.nodes[n].id, need[n] >= 0.0, 0, 0.0});
    }
    std::vector<Pts> made(g.nodes.size());
    struct Avoided {
        bool made = false;
        std::vector<GroundXZ> points;
    };
    std::vector<Avoided> avoided(index); // by the earlier layer avoided
    // The points of input `k` of node `n`: moved out when `n` is its last reader.
    const auto take = [&](usize n, usize k) -> Pts {
        const usize in = inputs[n][k];
        return --readers[in] == 0 ? std::move(made[in]) : made[in];
    };
    const u32 layer_seed = static_cast<u32>(mix(u64{layer.seed}));
    for (usize n = 0; n <= *output; ++n) {
        if (need[n] < 0.0) continue;
        const ScatterNode& node = g.nodes[n];
        const auto started = std::chrono::steady_clock::now();
        const u64 salt = salt_of(node);
        Pts pts;
        switch (node.op) {
        case ScatterOp::sample:
        case ScatterOp::paint: {
            const Box region = box.grown(need[n]);
            const DabsNear painted(node.op == ScatterOp::paint ? node.dabs : std::vector<ScatterDab>{}, region);
            if (node.op == ScatterOp::paint && painted.empty()) break;
            const double s = node.spacing;
            const double jitter = std::clamp(static_cast<double>(node.jitter), 0.0, 1.0);
            const u32 seed = static_cast<u32>(mix(u64{layer_seed} << 32 | node.seed) ^ salt);
            const i64 gx0 = static_cast<i64>(std::floor(region.x0 / s)) - 1, gx1 = static_cast<i64>(std::floor(region.x1 / s)) + 1;
            const i64 gz0 = static_cast<i64>(std::floor(region.z0 / s)) - 1, gz1 = static_cast<i64>(std::floor(region.z1 / s)) + 1;
            for (i64 gz = gz0; gz <= gz1; ++gz) {
                for (i64 gx = gx0; gx <= gx1; ++gx) {
                    const u64 h0 = point_hash(seed, gx, gz, 0);
                    const u64 h1 = mix(h0);
                    Pt p;
                    p.x = (static_cast<double>(gx) + 0.5 + (unit(h0) - 0.5) * jitter) * s;
                    p.z = (static_cast<double>(gz) + 0.5 + (unit(h1) - 0.5) * jitter) * s;
                    if (!region.holds(p.x, p.z)) continue;
                    if (node.op == ScatterOp::paint && !painted.holds(p.x, p.z)) continue;
                    const u64 h2 = mix(h1);
                    p.yaw = static_cast<float>(unit(h2) * 2.0 * k_pi);
                    p.hash = mix(h2);
                    pts.push_back(p); // (check_scatter_graph holds a sample under the cap)
                }
            }
            break;
        }
        case ScatterOp::noise: {
            pts = take(n, 0);
            const u32 seed = static_cast<u32>(mix(u64{layer_seed} << 32 | node.seed));
            for (Pt& p : pts) {
                const double v = smoothstep(0.35, 0.65, clump_noise(seed, p.x, p.z, node.size));
                p.density *= static_cast<float>(1.0 - node.amount + node.amount * v);
            }
            break;
        }
        case ScatterOp::keep:
            pts = take(n, 0);
            keep_if(pts, [&](const Pt& p) { return chance(p.hash, salt) < static_cast<double>(p.density) * node.share; });
            break;
        case ScatterOp::density:
            pts = take(n, 0);
            keep_if(pts, [&](const Pt& p) { return p.density >= node.min && p.density <= node.max; });
            break;
        case ScatterOp::height:
            pts = take(n, 0);
            keep_if(pts, [&](Pt& p) { return on_ground(p, terrain) && p.ground >= node.min && p.ground <= node.max; });
            break;
        case ScatterOp::slope: {
            pts = take(n, 0);
            const double min_cos = std::cos(static_cast<double>(node.max) * k_pi / 180.0) - 1e-9;
            const double max_cos = std::cos(static_cast<double>(node.min) * k_pi / 180.0) + 1e-9;
            keep_if(pts, [&](Pt& p) { return on_ground(p, terrain) && p.normal.y >= min_cos && p.normal.y <= max_cos; });
            break;
        }
        case ScatterOp::area: {
            pts = take(n, 0);
            const ScatterArea& a = node.area;
            keep_if(pts, [&](const Pt& p) {
                const bool in = p.x >= a.from_x && p.x <= a.to_x && p.z >= a.from_z && p.z <= a.to_z;
                return in != node.outside;
            });
            break;
        }
        case ScatterOp::outline: {
            pts = take(n, 0);
            Box bounds{node.outline[0].x, node.outline[0].z, node.outline[0].x, node.outline[0].z};
            for (const GroundPoint& q : node.outline) {
                bounds.x0 = std::min(bounds.x0, q.x), bounds.x1 = std::max(bounds.x1, q.x);
                bounds.z0 = std::min(bounds.z0, q.z), bounds.z1 = std::max(bounds.z1, q.z);
            }
            keep_if(pts, [&](const Pt& p) {
                const bool in = bounds.holds(p.x, p.z) && inside_outline(node.outline, p.x, p.z);
                return in != node.outside;
            });
            break;
        }
        case ScatterOp::transform:
            pts = take(n, 0);
            for (Pt& p : pts) {
                const u64 h = mix(p.hash ^ salt);
                p.scale *= node.scale_min + (node.scale_max - node.scale_min) * static_cast<float>(unit(h));
                const double turn = node.yaw_min + (node.yaw_max - node.yaw_min) * unit(mix(h));
                p.yaw = static_cast<float>(turn * k_pi / 180.0);
                if (node.align >= 0.0f) p.align = node.align;
                p.sink += node.sink;
            }
            break;
        case ScatterOp::prune: {
            pts = take(n, 0);
            const std::vector<GroundXZ> at = where(pts);
            const Near near(at, node.distance);
            const auto key = [&](const Pt& p) {
                return node.by == ScatterPruneBy::larger   ? static_cast<double>(p.scale)
                       : node.by == ScatterPruneBy::denser ? static_cast<double>(p.density)
                                                           : 0.0;
            };
            // Point j is stronger than k: a bigger key, then a bigger hash, then where it stands, then the
            // earlier (the same point twice: the first is kept).
            const auto stronger = [&](usize j, usize k) {
                const Pt& a = pts[j];
                const Pt& b = pts[k];
                const double ka = key(a), kb = key(b);
                if (ka != kb) return ka > kb;
                if (a.hash != b.hash) return a.hash > b.hash;
                if (a.x != b.x) return a.x > b.x;
                if (a.z != b.z) return a.z > b.z;
                return j < k;
            };
            std::vector<u8> drop(pts.size(), 0);
            for (usize k = 0; k < pts.size(); ++k) {
                drop[k] = near.any(pts[k].x, pts[k].z, [&](u32 j) { return j != k && stronger(j, k); }) ? 1 : 0;
            }
            usize kept = 0;
            for (usize k = 0; k < pts.size(); ++k) {
                if (drop[k] == 0) pts[kept++] = pts[k];
            }
            pts.resize(kept);
            break;
        }
        case ScatterOp::subtract: {
            const Pts by = take(n, 1);
            pts = take(n, 0);
            const std::vector<GroundXZ> at = where(by);
            const Near near(at, node.distance);
            keep_if(pts, [&](const Pt& p) { return !near.any(p.x, p.z, [](u32) { return true; }); });
            break;
        }
        case ScatterOp::avoid_layer: {
            pts = take(n, 0);
            usize other = 0;
            while (other < index && layers[other].name != node.layer) ++other;
            if (other >= index || scatter_layer_avoids_others(layers[other])) break; // check_scatter_layers refuses
            // That layer's points, worked out once for all the nodes avoiding it (as far as the farthest looks).
            Avoided& seen = avoided[other];
            if (!seen.made) {
                double far = 0.0;
                for (usize m = 0; m <= *output; ++m) {
                    const ScatterNode& o = g.nodes[m];
                    if (need[m] >= 0.0 && o.op == ScatterOp::avoid_layer && o.layer == node.layer) {
                        far = std::max(far, need[m] + static_cast<double>(o.distance));
                    }
                }
                layer_points_in(layers, other, terrain, box.grown(far), seen.points, features);
                seen.made = true;
            }
            const Near near(seen.points, node.distance);
            keep_if(pts, [&](const Pt& p) { return !near.any(p.x, p.z, [](u32) { return true; }); });
            break;
        }
        case ScatterOp::items:
            pts = take(n, 0);
            for (Pt& p : pts) p.item = static_cast<i32>(pick_item(layer.items, node.items, chance(p.hash, salt)));
            break;
        case ScatterOp::distance_to: {
            pts = take(n, 0);
            const double lo = node.min, hi = node.max, fade = node.fade;
            const bool open_hi = hi >= k_far, open_lo = lo <= -k_far; // and anything further (deeper)
            const double reach =
                std::min(k_far, std::max(1.0, std::max(open_lo ? 0.0 : std::fabs(lo), open_hi ? 0.0 : std::fabs(hi)) + fade));
            const Box region = box.grown(need[n]);
            std::optional<NearLines> lines;
            std::vector<const Place*> places;
            if (features != nullptr && node.to != ScatterFeature::places) {
                lines.emplace(*features, node.to, node.match, region, reach);
            } else if (features != nullptr) {
                const Box near = region.grown(reach);
                each_in(features->place_squares, near.x0, near.z0, near.x1, near.z1, [&](u32 k) {
                    const Place& pl = features->places[k];
                    if (node.match.empty() || std::find(pl.tags.begin(), pl.tags.end(), node.match) != pl.tags.end()) {
                        places.push_back(&pl);
                    }
                });
                std::sort(places.begin(), places.end());
                places.erase(std::unique(places.begin(), places.end()), places.end());
            }
            const bool water = node.to == ScatterFeature::water && features != nullptr;
            const double inf = std::numeric_limits<double>::infinity();
            keep_if(pts, [&](Pt& p) {
                double d = inf;
                if (lines) d = lines->distance(p.x, p.z);
                for (const Place* pl : places) d = std::min(d, std::hypot(p.x - pl->position.x, p.z - pl->position.z) - pl->radius);
                if (!(d <= reach)) d = inf;
                if (water) {
                    // In a lake: as far in as from its shore (deeper than the reach: as deep as can be).
                    if (lines && lines->in_a_lake(p.x, p.z)) d = std::isfinite(d) ? -std::fabs(d) : -inf;
                    // Under the sea: in it, at least a metre.
                    if (!features->seas.empty() && on_ground(p, terrain)) {
                        for (const float level : features->seas) {
                            if (p.ground < level) d = std::min(d, -1.0);
                        }
                    }
                }
                if (d == inf ? !open_hi : d == -inf ? !open_lo : (d < lo || d > hi)) return false;
                if (fade > 0.0) {
                    const double from = std::min(open_lo ? inf : d - lo, open_hi ? inf : hi - d);
                    if (std::isfinite(from)) p.density *= static_cast<float>(smoothstep(0.0, 1.0, from / fade));
                }
                return true;
            });
            break;
        }
        case ScatterOp::along: {
            if (features == nullptr) break;
            const Box region = box.grown(need[n]);
            const double step = node.spacing, jitter = node.jitter, offset = node.offset;
            std::vector<int> sides;
            if (node.sides == ScatterSides::both || node.sides == ScatterSides::left) sides.push_back(1);
            if (node.sides == ScatterSides::both || node.sides == ScatterSides::right) sides.push_back(-1);
            if (node.sides == ScatterSides::middle) sides.push_back(0);
            // Stretches near the region (an edge is at most their half width off them; a point at most
            // `offset` past that, and a stretch's points as much as a spacing along), by line.
            const std::vector<u32> near = stretches_near(*features, node.to, node.match, region.grown(std::fabs(offset) + step));
            bool full = false;
            for (usize first = 0; first < near.size() && !full;) {
                const u32 l = features->stretches[near[first]].first;
                usize end = first;
                while (end < near.size() && features->stretches[near[end]].first == l) ++end;
                const ScatterLine& line = features->lines[l];
                const usize last = line.samples.size() - 1;
                // Its stretches as metres along it (those next to each other joined).
                std::vector<std::pair<double, double>> runs;
                for (usize k = first; k < end; ++k) {
                    const u32 s = features->stretches[near[k]].second;
                    const double a0 = line.samples[s].along, a1 = line.samples[s + 1].along;
                    if (!runs.empty() && a0 <= runs.back().second) {
                        runs.back().second = std::max(runs.back().second, a1);
                    } else {
                        runs.push_back({a0, a1});
                    }
                }
                first = end;
                if (node.sides == ScatterSides::steps) {
                    auto next = line.steps.begin(); // (a step near two runs is placed once)
                    for (const auto& [a0, a1] : runs) {
                        auto at = std::lower_bound(next, line.steps.end(), a0 - std::max(offset, 0.0) - step,
                                                   [](const ScatterLine::Step& s, double along) { return s.along < along; });
                        for (; at != line.steps.end() && at->along < a1 + std::fabs(offset) + step && !full; ++at) {
                            const double lay = at->along + offset; // (a row past the river's ends is not laid)
                            if (lay < 0.0 || lay > line.samples.back().along) continue;
                            // (Its own by where it is, not by its number: a step gone upstream moves no other's.)
                            const u64 own = mix(line.seed ^ mix(static_cast<u64>(std::llround(at->x * 16.0))) ^
                                                mix(mix(static_cast<u64>(std::llround(at->z * 16.0)))) ^ salt);
                            // (From its lip's place: the row lies square across the river there.)
                            const auto after = std::upper_bound(line.samples.begin(), line.samples.end(), lay,
                                                                [](double along, const ScatterLine::Sample& s) { return along < s.along; });
                            const usize i = std::min(static_cast<usize>(std::max<std::ptrdiff_t>(after - line.samples.begin() - 1, 0)), last - 1);
                            const ScatterLine::Sample &a = line.samples[i], &b = line.samples[i + 1];
                            const double dx = b.x - a.x, dz = b.z - a.z, dl = std::hypot(dx, dz);
                            if (!(dl > 0.0)) continue;
                            const double tx = dx / dl, tz = dz / dl, t = std::clamp(lay - a.along, 0.0, dl);
                            const double half = a.half + (b.half - a.half) * (t / dl);
                            const i64 row = std::max<i64>(1, static_cast<i64>(std::lround(2.0 * half / step)));
                            const double apart = 2.0 * half / static_cast<double>(row);
                            const double share = std::min(1.0, k_step_whole / (2.0 * half)); // (they wedge across no wide river)
                            for (i64 k = 0; k < row; ++k) {
                                const u64 h = mix(own ^ mix(static_cast<u64>(k) + 1));
                                if (share < 1.0 && unit(mix(h ^ 0xA5u)) >= share) continue;
                                const double across = half - (static_cast<double>(k) + 0.5 + (unit(h) - 0.5) * jitter) * apart;
                                const double down = t + (unit(mix(h ^ 0xD0u)) - 0.5) * jitter * 0.6 * step;
                                Pt p;
                                p.x = a.x + tx * down + tz * across;
                                p.z = a.z + tz * down - tx * across;
                                if (!region.holds(p.x, p.z)) continue;
                                p.yaw = static_cast<float>(std::atan2(tx, tz));
                                p.hash = mix(h);
                                pts.push_back(p);
                                full = pts.size() >= k_max_world_points;
                                if (full) break;
                            }
                        }
                        next = at;
                    }
                    continue;
                }
                usize j = 0; // the stretch [j, j + 1] the point lies on
                for (const auto& [a0, a1] : runs) {
                    for (i64 k = static_cast<i64>(std::floor(a0 / step)); k <= static_cast<i64>(std::floor(a1 / step)) && !full; ++k) {
                        for (usize side = 0; side < sides.size(); ++side) {
                            const u64 h = mix(line.seed ^ mix(static_cast<u64>(k) * 4 + static_cast<u64>(side)) ^ salt);
                            const double at = (static_cast<double>(k) + 0.5 + (unit(h) - 0.5) * jitter) * step;
                            if (at < a0 || at >= a1) continue;
                            if (!line.baked.empty() && in_baked_range(line.baked, at)) continue; // (frozen there)
                            while (j > 0 && line.samples[j].along > at) --j;
                            while (j + 1 < last && line.samples[j + 1].along <= at) ++j;
                            const ScatterLine::Sample& a = line.samples[j];
                            const ScatterLine::Sample& b = line.samples[j + 1];
                            const double len = b.along - a.along;
                            const double t = len > 0.0 ? std::clamp((at - a.along) / len, 0.0, 1.0) : 0.0;
                            const double dx = b.x - a.x, dz = b.z - a.z, dl = std::hypot(dx, dz);
                            const double tx = dl > 0.0 ? dx / dl : 0.0, tz = dl > 0.0 ? dz / dl : 1.0;
                            const double half = a.half + (b.half - a.half) * t;
                            const double out_by = sides[side] == 0 ? offset : sides[side] * (half + offset);
                            Pt p;
                            p.x = a.x + dx * t + tz * out_by; // left of the way it runs: (tz, -tx)
                            p.z = a.z + dz * t - tx * out_by;
                            if (!region.holds(p.x, p.z)) continue;
                            p.yaw = static_cast<float>(std::atan2(tx, tz));
                            p.hash = mix(h);
                            pts.push_back(p);
                            full = pts.size() >= k_max_world_points;
                            if (full) break;
                        }
                    }
                }
            }
            break;
        }
        case ScatterOp::around: {
            if (features == nullptr) break;
            const Box region = box.grown(need[n]);
            const double r0 = node.min, r1 = node.max;
            const Box near = region.grown(r1);
            std::vector<u32> found;
            each_in(features->place_squares, near.x0, near.z0, near.x1, near.z1, [&](u32 k) { found.push_back(k); });
            std::sort(found.begin(), found.end());
            found.erase(std::unique(found.begin(), found.end()), found.end());
            for (const u32 at : found) {
                const Place& pl = features->places[at];
                if (!near.holds(pl.position.x, pl.position.z)) continue;
                if (std::find(pl.tags.begin(), pl.tags.end(), node.match) == pl.tags.end()) continue;
                const u64 ph = name_hash(pl.name);
                for (u32 k = 0; k < node.count && pts.size() < k_max_world_points; ++k) {
                    const u64 h = mix(ph ^ mix(u64{k} + 1) ^ salt);
                    const double turn = unit(h) * 2.0 * k_pi;
                    const double r = std::sqrt(r0 * r0 + (r1 * r1 - r0 * r0) * unit(mix(h))); // even over the ring
                    Pt p;
                    p.x = pl.position.x + std::cos(turn) * r;
                    p.z = pl.position.z + std::sin(turn) * r;
                    if (!region.holds(p.x, p.z)) continue;
                    p.yaw = static_cast<float>(unit(mix(mix(h))) * 2.0 * k_pi);
                    p.hash = mix(mix(mix(h)));
                    pts.push_back(p);
                }
            }
            break;
        }
        case ScatterOp::merge:
            // (One input, as an expanded subgraph's ends are: handed on, not copied.)
            pts = take(n, 0);
            for (usize k = 1; k < inputs[n].size(); ++k) {
                Pts more = take(n, k);
                pts.insert(pts.end(), more.begin(), more.end());
            }
            break;
        case ScatterOp::input:
        case ScatterOp::subgraph: break; // (expanded away before placing: placed_layers)
        }
        if (stats != nullptr) {
            (*stats)[n].points = pts.size();
            (*stats)[n].ms =
                std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - started).count();
        }
        made[n] = std::move(pts);
    }
    if (points != nullptr) {
        // In the cell as placements are (cell_of: its far edges the next cell's), so a point on an edge
        // is the one cell's, not counted and drawn again by each cell that touches it.
        for (Pt& p : made[*output]) {
            const bool in_cell = p.x >= box.x0 && p.x < box.x1 && p.z >= box.z0 && p.z < box.z1;
            if (in_cell && on_ground(p, terrain)) points->push_back({p.x, p.ground, p.z, p.density});
        }
        return;
    }
    const DabsNear erased(layer.erase, box);
    for (Pt& p : made[*output]) {
        if (!box.holds(p.x, p.z) || erased.holds(p.x, p.z) || !on_ground(p, terrain)) continue;
        const u32 item = p.item >= 0 ? static_cast<u32>(p.item) : pick_item(layer.items, {}, chance(p.hash, k_pick_salt));
        const ScatterItem& it = layer.items[item];
        const float scale =
            (it.scale_min + (it.scale_max - it.scale_min) * static_cast<float>(chance(p.hash, k_scale_salt))) * p.scale;
        out.push_back({p.x, p.z, p.ground, p.normal, item, scale, p.yaw, p.align < 0.0f ? it.align : p.align,
                       it.sink + p.sink});
    }
    // The paths' baked placements of this layer, as they were frozen (on the ground as it is now).
    const auto named = features != nullptr ? std::find(features->baked_layers.begin(), features->baked_layers.end(), layer.name)
                                           : std::vector<std::string>::const_iterator{};
    if (features != nullptr && named != features->baked_layers.end()) {
        const auto mine = static_cast<u32>(named - features->baked_layers.begin());
        each_in(features->baked_squares, box.x0, box.z0, box.x1, box.z1, [&](u32 k) {
            const ScatterBaked& b = features->baked[k];
            if (b.layer != mine || b.item >= layer.items.size() || !box.holds(b.x, b.z) || erased.holds(b.x, b.z)) return;
            Pt p;
            p.x = b.x;
            p.z = b.z;
            if (!on_ground(p, terrain)) return;
            out.push_back({p.x, p.z, p.ground, p.normal, b.item, b.scale, b.yaw, b.align, b.sink, true});
        });
    }
}

ScatterGraphInspection inspect_scatter_graph(std::span<const ScatterLayer> layers, usize index, const Terrain& terrain,
                                             CellCoord cell, const ScatterFeatures* features) {
    ScatterGraphInspection out;
    if (index >= layers.size() || !layers[index].graph || terrain.find(cell) == nullptr) return out;
    std::vector<Placement> placed;
    graph_placements(layers, index, terrain,
                     Box{cell.x * k_cell_size, cell.z * k_cell_size, (cell.x + 1) * k_cell_size, (cell.z + 1) * k_cell_size},
                     placed, features, &out.nodes);
    const PathClearing clear(layers[index], features,
                             Box{cell.x * k_cell_size, cell.z * k_cell_size, (cell.x + 1) * k_cell_size, (cell.z + 1) * k_cell_size});
    for (const Placement& p : placed) out.placed += cell_of({p.x, 0.0, p.z}) == cell && (p.baked || !clear.holds(p.x, p.z)) ? 1u : 0u;
    return out;
}

std::vector<ScatterNodePoint> scatter_node_points(std::span<const ScatterLayer> layers, usize index, std::string_view node,
                                                  const Terrain& terrain, CellCoord cell, const ScatterFeatures* features) {
    std::vector<ScatterNodePoint> out;
    if (index >= layers.size() || !layers[index].graph || terrain.find(cell) == nullptr) return out;
    const ScatterGraph& g = *layers[index].graph;
    if (std::none_of(g.nodes.begin(), g.nodes.end(), [&](const ScatterNode& n) { return n.id == node; })) return out;
    // The graph up to the node, with it as the output (what comes after it is never worked out).
    ScatterGraph upto;
    upto.output = std::string(node);
    for (const ScatterNode& n : g.nodes) {
        upto.nodes.push_back(n);
        if (n.id == node) break;
    }
    std::vector<Placement> unused;
    graph_placements(layers, index, terrain,
                     Box{cell.x * k_cell_size, cell.z * k_cell_size, (cell.x + 1) * k_cell_size, (cell.z + 1) * k_cell_size},
                     unused, features, nullptr, &upto, &out);
    // (The output's: what the layer places.)
    if (const std::optional<usize> last = scatter_graph_output(g); last && g.nodes[*last].id == node) {
        const PathClearing clear(layers[index], features,
                                 Box{cell.x * k_cell_size, cell.z * k_cell_size, (cell.x + 1) * k_cell_size, (cell.z + 1) * k_cell_size});
        std::erase_if(out, [&](const ScatterNodePoint& p) { return clear.holds(p.x, p.z); });
    }
    return out;
}

} // namespace giant::world
