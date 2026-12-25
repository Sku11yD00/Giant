#include "scatter_biomes.h"

#include "giant/ai/json.h"
#include "giant/world/scatter_graph.h"

#include <algorithm>
#include <array>

namespace giant::editor {

namespace {

using ai::Json;

// The library graphs the presets share: each takes the caller's points (input 0) and hands on
// those it keeps.
struct GraphSpec {
    std::string_view name;
    std::string_view nodes; // JSON: the graph's nodes after its input
};
constexpr std::array<GraphSpec, 5> k_graphs{{
    // Ground a tree or a bush roots on: up to 28 degrees.
    {"biome/gentle_ground", R"([{"id": "slope", "op": "slope", "inputs": ["in"], "min": 0, "max": 28}])"},
    // Scree and outcrops: 18 to 60 degrees.
    {"biome/steep_ground", R"([{"id": "slope", "op": "slope", "inputs": ["in"], "min": 18, "max": 60}])"},
    // Clumps and clearings: a 40 m noise thins three quarters of the way to its high parts.
    {"biome/thin_by_noise",
     R"([{"id": "clumps", "op": "noise", "inputs": ["in"], "size": 40, "amount": 0.75, "seed": 7},
         {"id": "keep", "op": "keep", "inputs": ["clumps"], "share": 1, "seed": 3}])"},
    // Out of the water and off its edge (no water near: everywhere).
    {"biome/dry_land",
     R"([{"id": "dry", "op": "distance_to", "inputs": ["in"], "feature": "water", "min": 1.5, "max": 256, "fade": 1.5}])"},
    // A band 1 to 18 m from water's edge, thinning towards both ends.
    {"biome/near_water",
     R"([{"id": "near", "op": "distance_to", "inputs": ["in"], "feature": "water", "min": 1, "max": 18, "fade": 5}])"},
}};

// A preset's layer: dense (its own rules, grown on the GPU) or placed by `graph` (JSON nodes; an
// avoid_layer's layer "@role" is that role's layer, the node left out when the role is). Every graph
// makes its first points in a node "points" (the biome's area and outline go right after it).
struct LayerSpec {
    std::string_view role;
    bool dense = false;
    float spacing = 4.0f, density = 1.0f, clump_size = 0.0f, clumping = 0.0f, slope_max = 90.0f, reach = 40.0f;
    std::string_view graph;
};
LayerSpec dense(std::string_view role, float spacing, float density, float clump_size, float clumping, float slope_max,
                float reach) {
    return {role, true, spacing, density, clump_size, clumping, slope_max, reach, {}};
}
LayerSpec graphed(std::string_view role, std::string_view graph) {
    LayerSpec l;
    l.role = role;
    l.graph = graph;
    return l;
}

struct BiomeSpec {
    std::string_view name;
    std::vector<LayerSpec> layers;
};

// Spacings are for an RTX 3060 class GPU with mesh trees: some 40 trees, 70 bushes and 20 rocks a
// 64 m cell at most in a forest, so the placer's 2 km stays within its half million instances
// (about 160 a cell over those 3000 cells, the biome's layers together, on average).
const std::vector<BiomeSpec>& biomes() {
    static const std::vector<BiomeSpec> all{
        {"forest",
         {graphed("trees", R"([
              {"id": "points", "op": "sample", "spacing": 8, "jitter": 0.9},
              {"id": "ground", "op": "subgraph", "subgraph": "biome/gentle_ground", "inputs": ["points"]},
              {"id": "clumps", "op": "subgraph", "subgraph": "biome/thin_by_noise", "inputs": ["ground"]},
              {"id": "dry", "op": "subgraph", "subgraph": "biome/dry_land", "inputs": ["clumps"]},
              {"id": "apart", "op": "prune", "inputs": ["dry"], "distance": 4},
              {"id": "size", "op": "transform", "inputs": ["apart"], "scale": [0.8, 1.25], "align": 0, "sink": 0.1}])"),
          graphed("bushes", R"([
              {"id": "points", "op": "sample", "spacing": 5, "jitter": 0.9},
              {"id": "ground", "op": "subgraph", "subgraph": "biome/gentle_ground", "inputs": ["points"]},
              {"id": "clumps", "op": "subgraph", "subgraph": "biome/thin_by_noise", "inputs": ["ground"]},
              {"id": "dry", "op": "subgraph", "subgraph": "biome/dry_land", "inputs": ["clumps"]},
              {"id": "clear", "op": "avoid_layer", "inputs": ["dry"], "layer": "@trees", "distance": 2.5},
              {"id": "size", "op": "transform", "inputs": ["clear"], "scale": [0.7, 1.3]}])"),
          graphed("rocks", R"([
              {"id": "points", "op": "sample", "spacing": 9, "jitter": 1},
              {"id": "few", "op": "keep", "inputs": ["points"], "share": 0.35},
              {"id": "dry", "op": "subgraph", "subgraph": "biome/dry_land", "inputs": ["few"]},
              {"id": "clear", "op": "avoid_layer", "inputs": ["dry"], "layer": "@trees", "distance": 1.5},
              {"id": "size", "op": "transform", "inputs": ["clear"], "scale": [0.6, 1.6], "align": 0.6, "sink": 0.1}])"),
          dense("grass", 0.35f, 0.8f, 24.0f, 0.35f, 35.0f, 40.0f), dense("flowers", 1.2f, 0.5f, 16.0f, 0.7f, 30.0f, 30.0f)}},
        {"meadow",
         {graphed("trees", R"([
              {"id": "points", "op": "sample", "spacing": 28, "jitter": 1},
              {"id": "ground", "op": "subgraph", "subgraph": "biome/gentle_ground", "inputs": ["points"]},
              {"id": "lone", "op": "keep", "inputs": ["ground"], "share": 0.5},
              {"id": "dry", "op": "subgraph", "subgraph": "biome/dry_land", "inputs": ["lone"]},
              {"id": "size", "op": "transform", "inputs": ["dry"], "scale": [0.9, 1.3], "align": 0, "sink": 0.1}])"),
          graphed("bushes", R"([
              {"id": "points", "op": "sample", "spacing": 10, "jitter": 1},
              {"id": "ground", "op": "subgraph", "subgraph": "biome/gentle_ground", "inputs": ["points"]},
              {"id": "clumps", "op": "subgraph", "subgraph": "biome/thin_by_noise", "inputs": ["ground"]},
              {"id": "dry", "op": "subgraph", "subgraph": "biome/dry_land", "inputs": ["clumps"]},
              {"id": "clear", "op": "avoid_layer", "inputs": ["dry"], "layer": "@trees", "distance": 4},
              {"id": "size", "op": "transform", "inputs": ["clear"], "scale": [0.7, 1.2]}])"),
          graphed("rocks", R"([
              {"id": "points", "op": "sample", "spacing": 14, "jitter": 1},
              {"id": "few", "op": "keep", "inputs": ["points"], "share": 0.3},
              {"id": "dry", "op": "subgraph", "subgraph": "biome/dry_land", "inputs": ["few"]},
              {"id": "size", "op": "transform", "inputs": ["dry"], "scale": [0.5, 1.4], "align": 0.7, "sink": 0.1}])"),
          dense("grass", 0.3f, 0.9f, 32.0f, 0.25f, 30.0f, 48.0f), dense("flowers", 0.9f, 0.6f, 20.0f, 0.6f, 30.0f, 35.0f)}},
        {"riverbank",
         {graphed("trees", R"([
              {"id": "points", "op": "sample", "spacing": 9, "jitter": 0.9},
              {"id": "bank", "op": "subgraph", "subgraph": "biome/near_water", "inputs": ["points"]},
              {"id": "ground", "op": "subgraph", "subgraph": "biome/gentle_ground", "inputs": ["bank"]},
              {"id": "apart", "op": "prune", "inputs": ["ground"], "distance": 5},
              {"id": "size", "op": "transform", "inputs": ["apart"], "scale": [0.8, 1.2], "align": 0, "sink": 0.15}])"),
          graphed("bushes", R"([
              {"id": "points", "op": "sample", "spacing": 4, "jitter": 0.9},
              {"id": "bank", "op": "subgraph", "subgraph": "biome/near_water", "inputs": ["points"]},
              {"id": "ground", "op": "subgraph", "subgraph": "biome/gentle_ground", "inputs": ["bank"]},
              {"id": "clumps", "op": "subgraph", "subgraph": "biome/thin_by_noise", "inputs": ["ground"]},
              {"id": "clear", "op": "avoid_layer", "inputs": ["clumps"], "layer": "@trees", "distance": 2.5},
              {"id": "size", "op": "transform", "inputs": ["clear"], "scale": [0.7, 1.3]}])"),
          // Reeds and stones along the shore (lakes' shores and rivers' banks: the sea's has no line):
          // rows 0.3 and 0.9 m either side of a lake's edge, out from a river's on both banks.
          graphed("reeds", R"([
              {"id": "edge", "op": "along", "feature": "water", "spacing": 1.4, "jitter": 1, "offset": 0.3},
              {"id": "back", "op": "along", "feature": "water", "spacing": 1.7, "jitter": 1, "offset": 0.9, "seed": 2},
              {"id": "points", "op": "merge", "inputs": ["edge", "back"]},
              {"id": "clumps", "op": "subgraph", "subgraph": "biome/thin_by_noise", "inputs": ["points"]},
              {"id": "size", "op": "transform", "inputs": ["clumps"], "scale": [0.8, 1.3], "align": 0.2}])"),
          // (And the boulders a steep brook drops over, a row across it at each of its steps.)
          graphed("rocks", R"([
              {"id": "edge", "op": "along", "feature": "water", "spacing": 7, "jitter": 1, "offset": 0.6},
              {"id": "few", "op": "keep", "inputs": ["edge"], "share": 0.25},
              {"id": "small", "op": "transform", "inputs": ["few"], "scale": [0.4, 1.2], "align": 0.8, "sink": 0.1},
              {"id": "steps", "op": "along", "feature": "rivers", "sides": "steps", "spacing": 1.3, "jitter": 0.8, "offset": 0.3, "seed": 5},
              {"id": "wedged", "op": "keep", "inputs": ["steps"], "share": 0.8, "seed": 6},
              {"id": "large", "op": "transform", "inputs": ["wedged"], "scale": [0.9, 1.8], "align": 0.2, "sink": 0.1},
              {"id": "points", "op": "merge", "inputs": ["small", "large"]}])"),
          dense("grass", 0.35f, 0.85f, 20.0f, 0.3f, 35.0f, 40.0f), dense("flowers", 1.4f, 0.4f, 16.0f, 0.7f, 25.0f, 30.0f)}},
        // Along trails and roads (the recipe's paths, any surface): stones and roots at their edges,
        // fallen sticks and pebbles on the verge. All just outside the surface (offsets out from its
        // edge), so none lies on a road's asphalt or crosses a narrow trail. Followed live as a path is drawn or
        // moved (the scatter world's paths are made again on a worker, its cells placed again).
        {"trailside",
         {graphed("rocks", R"([
              {"id": "points", "op": "along", "feature": "paths", "spacing": 5, "jitter": 1, "offset": 0.5},
              {"id": "few", "op": "keep", "inputs": ["points"], "share": 0.45},
              {"id": "size", "op": "transform", "inputs": ["few"], "scale": [0.35, 1.1], "align": 0.8, "sink": 0.08}])"),
          graphed("roots", R"([
              {"id": "points", "op": "along", "feature": "paths", "spacing": 4, "jitter": 1, "offset": 0.1, "seed": 2},
              {"id": "few", "op": "keep", "inputs": ["points"], "share": 0.35},
              {"id": "size", "op": "transform", "inputs": ["few"], "scale": [0.6, 1.3], "align": 1, "sink": 0.05}])"),
          graphed("sticks", R"([
              {"id": "points", "op": "along", "feature": "paths", "spacing": 3, "jitter": 1, "offset": 1.2, "seed": 3},
              {"id": "few", "op": "keep", "inputs": ["points"], "share": 0.3},
              {"id": "clear", "op": "avoid_layer", "inputs": ["few"], "layer": "@rocks", "distance": 0.6},
              {"id": "size", "op": "transform", "inputs": ["clear"], "scale": [0.6, 1.4], "align": 1}])"),
          graphed("pebbles", R"([
              {"id": "points", "op": "along", "feature": "paths", "spacing": 4, "jitter": 1, "offset": 0.25, "seed": 4},
              {"id": "few", "op": "keep", "inputs": ["points"], "share": 0.3},
              {"id": "size", "op": "transform", "inputs": ["few"], "scale": [0.12, 0.35], "align": 1, "sink": 0.02}])")}},
        {"rocky_slope",
         {graphed("rocks", R"([
              {"id": "points", "op": "sample", "spacing": 5, "jitter": 1},
              {"id": "steep", "op": "subgraph", "subgraph": "biome/steep_ground", "inputs": ["points"]},
              {"id": "clumps", "op": "subgraph", "subgraph": "biome/thin_by_noise", "inputs": ["steep"]},
              {"id": "apart", "op": "prune", "inputs": ["clumps"], "distance": 2, "by": "larger"},
              {"id": "size", "op": "transform", "inputs": ["apart"], "scale": [0.5, 2.2], "align": 0.8, "sink": 0.15}])"),
          graphed("trees", R"([
              {"id": "points", "op": "sample", "spacing": 12, "jitter": 1},
              {"id": "ground", "op": "subgraph", "subgraph": "biome/gentle_ground", "inputs": ["points"]},
              {"id": "few", "op": "keep", "inputs": ["ground"], "share": 0.4},
              {"id": "dry", "op": "subgraph", "subgraph": "biome/dry_land", "inputs": ["few"]},
              {"id": "clear", "op": "avoid_layer", "inputs": ["dry"], "layer": "@rocks", "distance": 2},
              {"id": "apart", "op": "prune", "inputs": ["clear"], "distance": 6},
              {"id": "size", "op": "transform", "inputs": ["apart"], "scale": [0.7, 1.1], "align": 0, "sink": 0.2}])"),
          graphed("bushes", R"([
              {"id": "points", "op": "sample", "spacing": 5, "jitter": 0.9},
              {"id": "ground", "op": "subgraph", "subgraph": "biome/gentle_ground", "inputs": ["points"]},
              {"id": "clumps", "op": "subgraph", "subgraph": "biome/thin_by_noise", "inputs": ["ground"]},
              {"id": "dry", "op": "subgraph", "subgraph": "biome/dry_land", "inputs": ["clumps"]},
              {"id": "clear", "op": "avoid_layer", "inputs": ["dry"], "layer": "@rocks", "distance": 1.2},
              {"id": "size", "op": "transform", "inputs": ["clear"], "scale": [0.6, 1.1], "align": 0.3}])"),
          dense("grass", 0.45f, 0.55f, 12.0f, 0.5f, 40.0f, 35.0f), dense("flowers", 1.5f, 0.35f, 12.0f, 0.7f, 35.0f, 25.0f)}},
    };
    return all;
}

const BiomeSpec* find_biome(std::string_view name) {
    for (const BiomeSpec& b : biomes()) {
        if (b.name == name) return &b;
    }
    return nullptr;
}

std::string layer_name(std::string_view prefix, std::string_view role) {
    return std::string(prefix) + "_" + std::string(role);
}

// The graph of a layer spec: avoid_layer nodes naming a role given take its layer's name, and those
// naming one left out are left out (what read them reads their input).
std::optional<std::string> layer_graph(std::string_view nodes_text, std::string_view prefix,
                                       const std::map<std::string, std::vector<world::ScatterItem>>& items,
                                       const ScatterBiomeBounds& bounds, world::ScatterGraph& out) {
    Json nodes = Json::parse(nodes_text);
    Json kept = Json::array();
    for (Json& n : nodes) {
        if (n.contains("inputs")) {
            for (Json& in : n["inputs"]) {
                for (const Json& k : kept) {
                    if (k.contains("bypassed") && k["id"] == in) in = k["bypassed"];
                }
            }
        }
        if (n["op"] == "avoid_layer") {
            const std::string role = n["layer"].get<std::string>().substr(1);
            if (!items.contains(role)) {
                kept.push_back({{"id", n["id"]}, {"bypassed", n["inputs"][0]}});
                continue;
            }
            n["layer"] = layer_name(prefix, role);
        }
        kept.push_back(n);
    }
    Json graph_nodes = Json::array();
    for (const Json& n : kept) {
        if (!n.contains("bypassed")) graph_nodes.push_back(n);
    }
    if (auto bad = world::read_scatter_graph_text(Json{{"nodes", graph_nodes}}.dump(), out)) return bad;
    // Within the biome's area and outline: those nodes right after "points", read in its place.
    std::vector<world::ScatterNode> within;
    std::string last = "points";
    if (bounds.area) {
        world::ScatterNode n;
        n.id = "within_area";
        n.op = world::ScatterOp::area;
        n.inputs = {last};
        n.area = *bounds.area;
        within.push_back(std::move(n));
        last = "within_area";
    }
    if (!bounds.outline.empty()) {
        world::ScatterNode n;
        n.id = "within_outline";
        n.op = world::ScatterOp::outline;
        n.inputs = {last};
        n.outline = bounds.outline;
        within.push_back(std::move(n));
        last = "within_outline";
    }
    if (within.empty()) return std::nullopt;
    const auto points = std::find_if(out.nodes.begin(), out.nodes.end(), [](const world::ScatterNode& n) { return n.id == "points"; });
    if (points == out.nodes.end()) return "a graph without a \"points\" node"; // (a bug)
    for (auto it = points + 1; it != out.nodes.end(); ++it) {
        for (std::string& in : it->inputs) {
            if (in == "points") in = last;
        }
    }
    out.nodes.insert(points + 1, within.begin(), within.end());
    return std::nullopt;
}

} // namespace

std::span<const std::string_view> scatter_biome_names() {
    static constexpr std::array<std::string_view, 5> names{"forest", "meadow", "riverbank", "rocky_slope", "trailside"};
    return names;
}

std::vector<std::string_view> scatter_biome_roles(std::string_view biome) {
    std::vector<std::string_view> out;
    if (const BiomeSpec* b = find_biome(biome)) {
        for (const LayerSpec& l : b->layers) out.push_back(l.role);
    }
    return out;
}

std::optional<std::string> make_scatter_biome(std::string_view biome, std::string_view prefix,
                                              const std::map<std::string, std::vector<world::ScatterItem>>& items, u32 seed,
                                              const ScatterBiomeBounds& bounds, ScatterBiome& out) {
    const BiomeSpec* spec = find_biome(biome);
    if (spec == nullptr) return "no biome preset \"" + std::string(biome) + "\": forest, meadow, riverbank, rocky_slope or trailside";
    std::string roles;
    for (const LayerSpec& l : spec->layers) roles += (roles.empty() ? "" : ", ") + std::string(l.role);
    for (const auto& [role, list] : items) {
        if (std::none_of(spec->layers.begin(), spec->layers.end(), [&](const LayerSpec& l) { return l.role == role; })) {
            return std::string(biome) + " has no role \"" + role + "\": its roles are " + roles;
        }
        if (list.empty()) return "role \"" + role + "\" needs one or more items";
    }
    if (items.empty()) return "give the items of one or more roles (" + std::string(biome) + ": " + roles + ")";
    ScatterBiome made;
    for (usize k = 0; k < spec->layers.size(); ++k) {
        const LayerSpec& s = spec->layers[k];
        const auto it = items.find(std::string(s.role));
        if (it == items.end()) continue;
        world::ScatterLayer l;
        l.name = layer_name(prefix, s.role);
        l.items = it->second;
        l.seed = seed + static_cast<u32>(k) * 7919u; // (another seed each layer: their points do not line up)
        if (s.dense) {
            l.dense = true;
            l.spacing = s.spacing;
            l.density = s.density;
            l.clump_size = s.clump_size;
            l.clumping = s.clumping;
            l.slope_max = s.slope_max;
            l.reach = s.reach;
            l.area = bounds.area;
            l.outline = bounds.outline;
            l.keep_out_of_water = true;
        } else {
            world::ScatterGraph g;
            if (auto bad = layer_graph(s.graph, prefix, items, bounds, g)) return "preset " + l.name + ": " + *bad; // (a bug)
            l.graph = std::move(g);
            for (const world::ScatterNode& n : l.graph->nodes) {
                if (n.op != world::ScatterOp::subgraph) continue;
                if (std::any_of(made.graphs.begin(), made.graphs.end(), [&](const world::ScatterSubgraph& m) { return m.name == n.subgraph; })) {
                    continue;
                }
                const auto g_spec = std::find_if(k_graphs.begin(), k_graphs.end(), [&](const GraphSpec& x) { return x.name == n.subgraph; });
                if (g_spec == k_graphs.end()) return "preset graph \"" + n.subgraph + "\" is missing"; // (a bug)
                Json nodes = Json::parse(g_spec->nodes);
                nodes.insert(nodes.begin(), Json{{"id", "in"}, {"op", "input"}, {"index", 0}});
                world::ScatterSubgraph sub;
                sub.name = std::string(g_spec->name);
                if (auto bad = world::read_scatter_graph_text(Json{{"nodes", nodes}}.dump(), sub.graph)) return *bad;
                made.graphs.push_back(std::move(sub));
            }
        }
        made.layers.push_back(std::move(l));
    }
    out = std::move(made);
    return std::nullopt;
}

} // namespace giant::editor
