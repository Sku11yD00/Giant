#include "giant/world/scatter_graph.h"

#include "scatter_internal.h"

#include <array>
#include <chrono>
#include <cmath>
#include <limits>

namespace giant::world {

using namespace scatter_detail;

namespace {

struct OpName {
    ScatterOp op;
    const char* name;
};
constexpr std::array<OpName, 14> k_ops{{{ScatterOp::sample, "sample"},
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
                                        {ScatterOp::merge, "merge"}}};

// Points a node may hold, at most (over the cell and its reach), and all the nodes together: a
// point on its way is 72 bytes, so a cell's graph holds 75 MB at worst.
constexpr double k_max_graph_points = 1u << 19, k_max_graph_all_points = 1u << 20;
// Pairs of points a prune or subtract may look at in a cell (60 to 90 ms on one core at worst).
constexpr double k_max_graph_pairs = 1u << 29;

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
    if (g.nodes.empty() || g.nodes.size() > k_max_scatter_nodes) {
        return "a graph has 1 to " + std::to_string(k_max_scatter_nodes) + " nodes";
    }
    const auto range = [](float v, float lo, float hi) { return std::isfinite(v) && v >= lo && v <= hi; };
    for (usize i = 0; i < g.nodes.size(); ++i) {
        const ScatterNode& n = g.nodes[i];
        const std::string at = "node \"" + n.id + "\" (" + to_string(n.op) + "): ";
        if (n.id.empty() || n.id.size() > k_max_name_bytes) return "a node's id is 1 to 128 bytes";
        if (find_node(g, n.id, i)) return "node id \"" + n.id + "\" is used twice";
        usize least = 1, most = 1;
        if (n.op == ScatterOp::sample) least = most = 0;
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
        if (n.op == ScatterOp::sample) {
            const double side = (k_cell_size + 2.0 * (need[i] + margin)) / static_cast<double>(n.spacing) + 3.0;
            most[i] = side * side;
        } else if (n.op == ScatterOp::merge) {
            for (usize k = 0; k < n.inputs.size(); ++k) most[i] += most[input(k)];
        } else {
            most[i] = most[input(0)];
            if (n.op == ScatterOp::prune) pairs = most[i] * most[i] * d2 / area(0);
            if (n.op == ScatterOp::subtract) pairs = most[i] * most[input(1)] * d2 / area(1);
        }
        all += most[i];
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
        if (n.op == ScatterOp::sample) finest = std::min(finest, n.spacing);
    }
    return finest;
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
                                      const Box& box, std::vector<Placement>& out, std::vector<ScatterNodeStats>* stats) {
    const ScatterLayer& layer = layers[index];
    if (!layer.graph || layer.items.empty()) return;
    const ScatterGraph& g = *layer.graph;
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
        case ScatterOp::sample: {
            const Box region = box.grown(need[n]);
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
                    const u64 h2 = mix(h1);
                    p.yaw = static_cast<float>(unit(h2) * 2.0 * k_pi);
                    p.hash = mix(h2);
                    pts.push_back(p);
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
                layer_points_in(layers, other, terrain, box.grown(far), seen.points);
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
        case ScatterOp::merge:
            for (usize k = 0; k < inputs[n].size(); ++k) {
                Pts more = take(n, k);
                pts.insert(pts.end(), more.begin(), more.end());
            }
            break;
        }
        if (stats != nullptr) {
            (*stats)[n].points = pts.size();
            (*stats)[n].ms =
                std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - started).count();
        }
        made[n] = std::move(pts);
    }
    for (Pt& p : made[*output]) {
        if (!box.holds(p.x, p.z) || !on_ground(p, terrain)) continue;
        const u32 item = p.item >= 0 ? static_cast<u32>(p.item) : pick_item(layer.items, {}, chance(p.hash, k_pick_salt));
        const ScatterItem& it = layer.items[item];
        const float scale =
            (it.scale_min + (it.scale_max - it.scale_min) * static_cast<float>(chance(p.hash, k_scale_salt))) * p.scale;
        out.push_back({p.x, p.z, p.ground, p.normal, item, scale, p.yaw, p.align < 0.0f ? it.align : p.align,
                       it.sink + p.sink});
    }
}

ScatterGraphInspection inspect_scatter_graph(std::span<const ScatterLayer> layers, usize index, const Terrain& terrain,
                                             CellCoord cell) {
    ScatterGraphInspection out;
    if (index >= layers.size() || !layers[index].graph || terrain.find(cell) == nullptr) return out;
    std::vector<Placement> placed;
    graph_placements(layers, index, terrain,
                     Box{cell.x * k_cell_size, cell.z * k_cell_size, (cell.x + 1) * k_cell_size, (cell.z + 1) * k_cell_size},
                     placed, &out.nodes);
    for (const Placement& p : placed) out.placed += cell_of({p.x, 0.0, p.z}) == cell ? 1u : 0u;
    return out;
}

} // namespace giant::world
