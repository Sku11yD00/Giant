// Scatter commands: layers of things strewn over the ground by rules
// (world/scatter.h). The layers are scene data (saved, undoable); their
// placements follow on a worker thread (ScatterPlacer), cell by cell, so
// get_scatter says when they are all placed.
#include "editor_commands.h"
#include "far_scatter.h"
#include "material_maps.h"
#include "mesh_library.h"
#include "scatter_biomes.h"
#include "scatter_by_kind.h"
#include "scatter_placer.h"

#include "giant/core/assert.h"
#include "giant/world/scatter.h"
#include "giant/world/scatter_graph.h"

#include <algorithm>
#include <cmath>
#include <map>
#include <memory>
#include <string>
#include <unordered_map>

namespace giant::editor {

namespace {

using ai::CommandContext;
using ai::CommandResult;
using ai::Json;
using world::ScatterItem;
using world::ScatterLayer;

Json number(double minimum, double maximum, const char* description) {
    return {{"type", "number"}, {"minimum", minimum}, {"maximum", maximum}, {"description", description}};
}
Json pair(double minimum, double maximum, const char* description) {
    return {{"type", "array"},
            {"items", {{"type", "number"}, {"minimum", minimum}, {"maximum", maximum}}},
            {"minItems", 2},
            {"maxItems", 2},
            {"description", description}};
}
Json triple(double minimum, double maximum, const char* description) {
    return {{"type", "array"},
            {"items", {{"type", "number"}, {"minimum", minimum}, {"maximum", maximum}}},
            {"minItems", 3},
            {"maxItems", 3},
            {"description", description}};
}

Json item_schema_listed() {
    return {{"type", "object"},
            {"additionalProperties", false},
            {"properties",
             {{"shape", {{"enum", {"cube", "sphere", "plane", "mesh", "kit"}},
                         {"description", "Default cube; giving mesh or kit sets it."}}},
              {"mesh", {{"type", "string"},
                        {"minLength", 1},
                        {"maxLength", world::k_max_mesh_path_bytes},
                        {"description", "A glTF or GLB file (imported on first use). The item takes the file's look (import_mesh: material) under the look fields given."}}},
              {"kit", {{"type", "string"},
                       {"minLength", 1},
                       {"maxLength", world::k_max_name_bytes},
                       {"description", "A kit of the scene (a tree with its rocks)."}}},
              {"base_color", triple(0, 1, "Linear RGB. Default light grey.")},
              {"roughness", number(0, 1, "Default 0.5.")},
              {"metallic", number(0, 1, "Default 0.")},
              {"emissive", triple(0, 1000, "Default none.")},
              {"surface",
               {{"enum", {"standard", "flesh", "wood", "glass", "dirt", "foliage", "brick", "concrete", "metal", "stone", "plaster", "drywall"}},
                {"description", "What bullets meet (set_entity's surface). Default standard; trees are wood."}}},
              {"sway", number(0, 4, "How it bends in the wind (set_entity's sway): 1 a tree, 2 to 3 grass. "
                                    "Default 0.")},
              {"flutter", number(0, 4, "How its tips shake in the wind (set_entity's flutter). Default 0.")},
              {"two_sided", {{"type", "boolean"}, {"description", "Drawn from both sides (set_entity's two_sided)."}}},
              {"glow_light", {{"type", "boolean"}, {"description", "What it gives off lights what is round it (set_entity's glow_light). Default true."}}},
              {"glow_motion", {{"enum", {"steady", "flicker", "pulse", "blink"}},
                               {"description", "How its glow changes by itself: steady (default), flicker (a failing tube, embers; a layer's "
                               "copies of it together), pulse (a slow breath, 2 s) or blink (on and off, 1 s)."}}},
              {"glow_dip", number(0, 1, "How far down that takes its glow: 1 out (default), 0.3 a slight waver.")},
              {"glow_speed", number(world::k_least_glow_speed, world::k_most_glow_speed, "How fast (default 1).")},
              {"glow_at_night", {{"type", "boolean"}, {"description", "Glows only once it is dark, as lamps lit at night do (signs, windows). Default false."}}},
              {"casts_shadow", {{"type", "boolean"}, {"description", "In the sun's and lamps' shadows (set_entity's casts_shadow). Default true."}}},
              {"translucency", number(0, 1, "Sun shining through it (set_entity's translucency). Default 0.")},
              {"glass", {{"type", "boolean"}, {"description", "Glass: seen through (set_entity's glass). Default false."}}},
              {"refraction", number(0, 1, "Glass: how far it bends what is behind it. Default 0.05.")},
              {"alpha_cutoff", number(0, 1, "Cut away where the base colour map's alpha is under it "
                                            "(set_entity's alpha_cutoff). Default 0.")},
              {"canopy", number(0, 1, "Crown light bent outward (set_entity's canopy). Default 0.")},
              {"season", {{"enum", {"automatic", "evergreen", "leaves", "grass"}}, {"description", "How its green turns with the date (set_entity's season). Default automatic."}}},
              {"grime", grime_schema()},
              {"maps", maps_schema()},
              {"skin", skin_schema()},
              {"eye", eye_schema()},
              {"hair_cards", hair_cards_schema()},
              {"weight", number(1e-6, 1e6, "How often it is picked, against the layer's other items. Default 1.")},
              {"scale", pair(0.0001, 10000, "[min, max] uniform scale, picked evenly. Default [1, 1].")},
              {"align", number(0, 1, "0 upright (trees), 1 along the ground's slope (rocks). Default 0.")},
              {"sink", number(-1000, 1000, "Metres into the ground at scale 1. Default 0.")},
              {"tree", {{"type", {"object", "null"}},
                        {"additionalProperties", false},
                        {"properties",
                         {{"trunk_radius", number(0.01, 100, "Metres at scale 1. Default 0.25.")},
                          {"height", number(0.1, 1000, "Metres at scale 1, foot to top: what falls. Default 10.")},
                          {"strength", number(0, 1e9, "The blow (N s, at scale 1; grows with scale squared) that "
                                                      "fells it. 0 (default): 8000, more than a tree its own size falling on it.")},
                          {"snap", number(0, world::k_max_tree_snap, "A blow this many times its strength snaps the trunk in two and leaves a "
                                                                     "splintered stump; a lesser one tears it up whole. Default 2.5; 0: it "
                                                                     "never snaps. Trees made of an assembly only.")},
                          {"breaks", number(0, world::k_max_tree_snap, "Once down, a blow this many times a flat landing's breaks its trunk "
                                                                       "again, into lower trunk and crown. Default 1: a third to a half break as "
                                                                       "they land; 0: never. Trees made of an assembly only.")}}},
                        {"description", "A tree: while simulating its trunk stands as a body, and struck hard "
                                        "enough (or by impact) it topples, or snaps, onto what is there. "
                                        "Null or left out: it never falls."}}}}}};
}

Json item_schema() {
    // (Added after: a longer nested list costs MSVC much more to read.)
    Json j = item_schema_listed();
    j["properties"]["through_color"] = {
        {"type", {"array", "null"}},
        {"items", {{"type", "number"}, {"minimum", 0}, {"maximum", 4}}},
        {"minItems", 3},
        {"maxItems", 3},
        {"description", "Linear RGB colour of the sun through it (set_entity's through_color), times maps.through. "
                        "Default: the file's, else none (its base colour's)."}};
    return j;
}

// A scatter graph: nodes wired by id (world/scatter_graph.h).
Json graph_schema() {
    Json node = {
        {"type", "object"},
        {"additionalProperties", false},
        {"required", {"id", "op"}},
        {"properties",
         {{"id", {{"type", "string"}, {"minLength", 1}, {"maxLength", world::k_max_name_bytes},
                  {"description", "Unique in the graph; other nodes name it in their inputs."}}},
          {"op", {{"enum", {"sample", "noise", "keep", "density", "height", "slope", "area", "outline", "transform",
                            "prune", "subtract", "avoid_layer", "items", "merge", "distance_to", "along",
                            "around", "paint", "input", "subgraph"}}}},
          {"inputs", {{"type", "array"},
                      {"items", {{"type", "string"}}},
                      {"maxItems", world::k_max_scatter_node_inputs},
                      {"description", "Ids of nodes listed before it whose points it takes: none for sample, two for "
                                      "subtract (from, by), 1 to 8 for merge, one for the rest."}}},
          {"seed", {{"type", "integer"}, {"minimum", 0}, {"maximum", 4294967295.0}}},
          {"spacing", number(world::k_min_scatter_spacing, world::k_max_scatter_spacing, "sample: metres between points, about.")},
          {"jitter", number(0, 1, "sample: 0 an even grid, 1 anywhere in its square. Default 0.9.")},
          {"size", number(1, 100000, "noise: metres across its clumps. Default 32.")},
          {"amount", number(0, 1, "noise: how far it thins outside the clumps. Default 1.")},
          {"share", number(0, 1, "keep: the chance a point of density 1 is kept. Default 1.")},
          {"min", number(-10000, 10000, "density (0 to 1), height (metres), slope (degrees) or distance_to (metres from "
                                        "the edge, -256 to 256, negative inside): the least kept; around: the nearest "
                                        "a point is to the place.")},
          {"max", number(-10000, 10000, "density, height, slope or distance_to: the most kept (distance_to 256: and "
                                        "anything further); around: the furthest.")},
          {"feature", {{"enum", {"water", "rivers", "paths", "places"}},
                  {"description", "distance_to, along: what of the world it looks at: water (lakes, the water's rivers, "
                                  "the sea where the ground is under it), rivers (the recipe's and the water's), paths "
                                  "(the recipe's), places (distance_to only)."}}},
          {"match", {{"type", "string"},
                     {"maxLength", world::k_max_name_bytes},
                     {"description", "distance_to, along: only the water body or recipe step of this name (distance_to "
                                     "places: this tag); around: the places' tag."}}},
          {"fade", number(0, 256, "distance_to: metres inside min and max over which the density fades to 0. Default 0.")},
          {"offset", number(-256, 256, "along: metres out from the line's edge (middle: from its middle). Default 0.")},
          {"sides", {{"enum", {"both", "left", "right", "middle", "steps"}},
                     {"description", "along: default both. steps: a row from bank to bank at each step a river's water drops "
                                     "over (rivers with water only), offset metres down from its lip: boulders for it to drop over."}}},
          {"count", {{"type", "integer"}, {"minimum", 1}, {"maximum", 256}, {"description", "around: points a place."}}},
          {"from", pair(-1e8, 1e8, "area: [x, z] a corner.")},
          {"to", pair(-1e8, 1e8, "area: [x, z] the opposite corner.")},
          {"outline", {{"type", "array"},
                       {"items", pair(-1e8, 1e8, "[x, z] metres.")},
                       {"minItems", 3},
                       {"maxItems", world::k_max_scatter_outline},
                       {"description", "outline: the polygon's points."}}},
          {"outside", {{"type", "boolean"}, {"description", "area, outline: keep the points outside instead."}}},
          {"scale", pair(0.0001, 10000, "transform: [min, max] the scale is multiplied by. Default [1, 1].")},
          {"yaw", pair(-360, 360, "transform: [min, max] degrees about up (replaces the random turn). Default [0, 360].")},
          {"align", number(-1, 1, "transform: 0 upright to 1 along the slope; -1 (default) the item's.")},
          {"sink", number(-1000, 1000, "transform: metres more into the ground, at scale 1. Default 0.")},
          {"distance", number(0.01, world::k_max_scatter_avoid_distance, "prune, subtract, avoid_layer: metres. Default 2.")},
          {"by", {{"enum", {"random", "larger", "denser"}},
                  {"description", "prune: which of two too close is kept. Default random."}}},
          {"layer", {{"type", "string"}, {"description", "avoid_layer: a layer listed before this one that avoids nothing."}}},
          {"items", {{"type", "array"},
                     {"items", {{"type", "integer"}, {"minimum", 0}, {"maximum", world::k_max_scatter_items - 1}}},
                     {"minItems", 1},
                     {"maxItems", world::k_max_scatter_items},
                     {"description", "items: the layer's items (indices from 0) to pick from, by their weights."}}},
          {"index", {{"type", "integer"}, {"minimum", 0}, {"maximum", world::k_max_scatter_node_inputs - 1},
                     {"description", "input (in a library graph): which of the caller's inputs, from 0."}}},
          {"subgraph", {{"type", "string"}, {"minLength", 1}, {"maxLength", world::k_max_name_bytes},
                        {"description", "subgraph: a graph of the scene's library (set_scatter_subgraph) to run on "
                                        "its inputs; its points are that graph's output's."}}},
          {"dabs", {{"type", "array"},
                    {"items", {{"type", "array"}, {"items", {{"type", "number"}}}, {"minItems", 3}, {"maxItems", 3}}},
                    {"maxItems", world::k_max_scatter_dabs},
                    {"description", "paint: [x, z, radius] circles painted (brush_scatter adds them)."}}},
          {"x", number(-world::k_max_scatter_node_xy, world::k_max_scatter_node_xy,
                       "Where the editor's Scatter graph panel draws the node (with y; both or neither). Never read "
                       "in placing: moving a node places nothing again.")},
          {"y", number(-world::k_max_scatter_node_xy, world::k_max_scatter_node_xy, "See x.")}}}};
    return {{"type", {"object", "null"}},
            {"additionalProperties", false},
            {"required", {"nodes"}},
            {"properties",
             {{"nodes", {{"type", "array"}, {"items", std::move(node)}, {"minItems", 1},
                         {"maxItems", world::k_max_scatter_nodes}}},
              {"output", {{"type", "string"}, {"description", "The node whose points are placed. Default: the last."}}}}},
            {"description",
             "Places the layer's points by a graph of nodes, like Unreal's PCG, instead of its own rules "
             "(spacing to slope are then unused; give area, outline and avoid as nodes). Each node takes its inputs' "
             "points: sample makes them (spacing, jitter, seed); noise lowers their density in clumps (size, amount); "
             "keep keeps a point by chance, its density x share; density, height and slope keep those min to max; "
             "area and outline keep those inside (or outside); transform scales, turns, leans and sinks them; prune "
             "drops any with a stronger one within distance (by random, larger or denser); subtract drops its first "
             "input's within distance of its second's; avoid_layer drops those within distance of an earlier layer's; "
             "items picks among some of the layer's items (else all, by weight); merge joins its inputs; distance_to "
             "keeps those min to max metres from water, rivers, paths or places (fade thins near the ends); along makes "
             "points down rivers, paths and shores (offset out from the edge, sides); around makes count points round "
             "each place of a tag; paint makes points like sample but only inside its brush dabs (brush_scatter paints "
             "them); subgraph runs a graph of the scene's library (set_scatter_subgraph) on its inputs, whose input nodes "
             "(index) stand for them and whose items nodes pick among this layer's items. The same "
             "every time, cell by cell, with no seam at cells' edges; distances added along the wires reach 48 m at "
             "most. Null: the layer's own rules again. inspect_scatter_graph shows what each node did."}};
}

// Every field a layer has (all optional on set; name and items needed on add).
Json layer_properties() {
    return {
        {"name", {{"type", "string"}, {"minLength", 1}, {"maxLength", world::k_max_name_bytes}}},
        {"items", {{"type", "array"}, {"items", item_schema()}, {"minItems", 1},
                   {"maxItems", world::k_max_scatter_items},
                   {"description", "What it places, picked by weight (replaces them all on set)."}}},
        {"spacing", number(world::k_min_scatter_spacing, world::k_max_scatter_spacing,
                           "Metres between points, about (a jittered grid). Default 4.")},
        {"density", number(0, 1, "The share of points kept. Default 1.")},
        {"jitter", number(0, 1, "0 an even grid, 1 anywhere in its square; no two points closer than "
                                "spacing x (1 - jitter). Default 0.9.")},
        {"clump_size", number(0, 100000, "Metres across the clumps of a noise that thins the points: 0 (none, the default) or 1 to 100000.")},
        {"clumping", number(0, 1, "How far the clumps thin: 1 keeps only their high parts. Default 0.")},
        {"height_min", number(-10000, 10000, "The lowest ground (metres) it goes on.")},
        {"height_max", number(-10000, 10000, "The highest ground it goes on.")},
        {"slope_min", number(0, 90, "The flattest ground (degrees) it goes on. Default 0.")},
        {"slope_max", number(0, 90, "The steepest ground it goes on. Default 90.")},
        {"area", {{"type", {"object", "null"}},
                  {"additionalProperties", false},
                  {"required", {"from", "to"}},
                  {"properties",
                   {{"from", pair(-1e8, 1e8, "[x, z] metres: a corner.")},
                    {"to", pair(-1e8, 1e8, "[x, z] metres: the opposite corner.")}}},
                  {"description", "Only within this rectangle (null: wherever there is ground)."}}},
        {"outline", {{"type", "array"},
                     {"items", pair(-1e8, 1e8, "[x, z] metres.")},
                     {"maxItems", world::k_max_scatter_outline},
                     {"description", "Only inside this outline: 3 or more [x, z] points (a polygon; [] for none). "
                                     "Works with `area` (inside both)."}}},
        {"avoid", {{"type", "array"},
                   {"maxItems", world::k_max_scatter_avoid},
                   {"items", {{"type", "object"},
                              {"additionalProperties", false},
                              {"required", {"layer", "distance"}},
                              {"properties",
                               {{"layer", {{"type", "string"}, {"minLength", 1}, {"maxLength", world::k_max_name_bytes}}},
                                {"distance", number(0.01, world::k_max_scatter_avoid_distance,
                                                    "Metres from that layer's points none of this layer's stand within.")}}}}},
                   {"description", "Keeps clear of other layers' points, like Terrain3D Scatter's overlap rules: e.g. "
                                   "bushes [{\"layer\": \"trees\", \"distance\": 3}] grow no nearer than 3 m to a tree. "
                                   "A layer avoids only layers listed before it that avoid nothing themselves "
                                   "(replaces the list; [] for none)."}}},
        {"seed", {{"type", "integer"}, {"minimum", 0}, {"maximum", 4294967295.0},
                  {"description", "Another seed, other points. Default 1."}}},
        {"visible", {{"type", "boolean"}}},
        {"graph", graph_schema()},
        {"dense", {{"type", "boolean"},
                   {"description", "Grass, twigs, pebbles: not placed per cell but grown by the GPU each frame "
                                   "about the camera out to `reach`, bent flat by stomps (standing again over 90 s) "
                                   "and torn out by deep ones. Items: meshes or built-in shapes (no kits or trees); "
                                   "no avoid or graph; no layer may avoid it. area, outline, erased dabs "
                                   "(brush_scatter), keep_out_of_water and keep_off_paths hold it through a mask of 0.5 m texels. "
                                   "At most 16 items over all dense layers are drawn. Default false."}}},
        {"reach", number(world::k_min_dense_reach, world::k_max_dense_reach,
                         "Dense only: metres from the camera it grows to (thinned out over the last third). "
                         "Default 40.")},
        {"draw_distance", number(0.0, world::k_max_scatter_draw_distance,
                                 "Placed layers only: cells whose centre is farther than this many metres from "
                                 "the camera draw none of it (32 to 20000; 0, the default: as far as placed), so "
                                 "small things stop near and the instance budget goes to what is seen.")},
        {"keep_out_of_water", {{"type", "boolean"},
                               {"description", "Dense only: none grows on ground under water (lakes, rivers, "
                                               "the sea: where the water's surface is over the ground); only in a "
                                               "scene with visible water (none: it costs nothing). Default true."}}},
        {"keep_off_paths", {{"type", "boolean"},
                            {"description", "None grows on the ground recipe's trails and roads (path steps with a "
                                            "surface); placed layers also keep a little off their edges, and off the "
                                            "poles, signs, rails and wires along them (dress_road). A layer whose graph "
                                            "looks at paths itself is not held. Costs nothing with no such path. "
                                            "Default true."}}},
    };
}

Vec3 vec3_from(const Json& j) { return {j[0].get<float>(), j[1].get<float>(), j[2].get<float>()}; }

// Sets the fields `j` gives (an item_schema) on `i`, a new item or one there is; returns what is wrong, or "".
// A mesh given brings its file's look under the look fields given.
std::string apply_item(const Json& j, ScatterItem& i, EditorState& state) {
    if (j.contains("mesh")) {
        std::string mesh = MeshLibrary::normalize(j["mesh"].get<std::string>());
        if (!i.mesh.empty() && mesh != i.mesh) i.material = {}; // (another file: its own look, not the last one's)
        i.mesh = std::move(mesh);
        i.shape = world::Shape::mesh;
    }
    if (j.contains("kit")) {
        i.kit = j["kit"].get<std::string>();
        i.shape = world::Shape::kit;
    }
    // (One it was before gives way; both given at once is refused.)
    if (j.contains("mesh") && !j.contains("kit")) i.kit.clear();
    if (j.contains("kit") && !j.contains("mesh")) i.mesh.clear();
    if (j.contains("shape")) i.shape = world::shape_from_string(j["shape"].get<std::string>()).value_or(i.shape);
    if (j.contains("base_color")) i.material.base_color = vec3_from(j["base_color"]);
    i.material.roughness = j.value("roughness", i.material.roughness);
    i.material.metallic = j.value("metallic", i.material.metallic);
    if (j.contains("emissive")) i.material.emissive = vec3_from(j["emissive"]);
    if (j.contains("surface")) {
        i.material.surface =
            world::surface_from_string(j["surface"].get<std::string>()).value_or(i.material.surface);
    }
    i.material.sway = j.value("sway", i.material.sway);
    i.material.flutter = j.value("flutter", i.material.flutter);
    i.material.two_sided = j.value("two_sided", i.material.two_sided);
    i.material.glow_light = j.value("glow_light", i.material.glow_light);
    if (j.contains("glow_motion")) i.material.glow_motion = world::glow_motion_from_string(j["glow_motion"].get<std::string>()).value_or(i.material.glow_motion);
    i.material.glow_dip = j.value("glow_dip", i.material.glow_dip);
    i.material.glow_speed = j.value("glow_speed", i.material.glow_speed);
    i.material.glow_at_night = j.value("glow_at_night", i.material.glow_at_night);
    i.material.casts_shadow = j.value("casts_shadow", i.material.casts_shadow);
    i.material.translucency = j.value("translucency", i.material.translucency);
    if (j.contains("through_color")) {
        if (j["through_color"].is_null()) {
            i.material.through_color.reset();
        } else {
            i.material.through_color = vec3_from(j["through_color"]);
        }
    }
    i.material.glass = j.value("glass", i.material.glass);
    i.material.refraction = j.value("refraction", i.material.refraction);
    i.material.alpha_cutoff = j.value("alpha_cutoff", i.material.alpha_cutoff);
    i.material.canopy = j.value("canopy", i.material.canopy);
    if (j.contains("season")) i.material.season = world::season_turn_from_string(j["season"].get<std::string>()).value_or(i.material.season);
    if (j.contains("grime")) apply_grime(j["grime"], i.material.grime);
    if (j.contains("maps")) {
        if (std::string bad = apply_maps(j["maps"], i.material.maps); !bad.empty()) return bad;
    }
    if (std::string bad = apply_skin_and_eye(j, i.material); !bad.empty()) return bad;
    i.weight = j.value("weight", i.weight);
    if (j.contains("scale")) {
        i.scale_min = j["scale"][0].get<float>();
        i.scale_max = j["scale"][1].get<float>();
    }
    i.align = j.value("align", i.align);
    i.sink = j.value("sink", i.sink);
    if (j.contains("tree") && j["tree"].is_null()) i.tree.reset();
    if (j.contains("tree") && !j["tree"].is_null()) {
        const Json& t = j["tree"];
        world::ScatterTree tree = i.tree.value_or(world::ScatterTree{});
        tree.trunk_radius = t.value("trunk_radius", tree.trunk_radius);
        tree.height = t.value("height", tree.height);
        tree.strength = t.value("strength", tree.strength);
        tree.snap = t.value("snap", tree.snap);
        tree.breaks = t.value("breaks", tree.breaks);
        i.tree = tree;
    }
    if (i.shape == world::Shape::kit && state.scene.find_kit(i.kit) == nullptr) {
        return "no kit named \"" + i.kit + "\"; list_kits shows them, create_kit makes one";
    }
    if (i.shape == world::Shape::mesh && (j.contains("mesh") || j.contains("shape"))) {
        if (i.mesh.empty()) return "a mesh item needs its file: give mesh, e.g. \"assets/tree.glb\"";
        if (state.meshes == nullptr) return "meshes cannot be imported in this editor";
        const MeshLibrary::Loaded loaded = state.meshes->load(i.mesh);
        if (loaded.mesh == nullptr) return loaded.error;
        take_file_look(*loaded.mesh, i.material, j, true);
    }
    return {};
}

// Sets the fields `args` gives; returns what is wrong, or "".
std::string apply_layer(const Json& args, ScatterLayer& l, EditorState& state) {
    if (args.contains("name")) l.name = args["name"].get<std::string>();
    if (args.contains("items")) {
        l.items.clear();
        for (const Json& j : args["items"]) {
            ScatterItem i;
            if (std::string bad = apply_item(j, i, state); !bad.empty()) return bad;
            l.items.push_back(std::move(i));
        }
    }
    l.spacing = args.value("spacing", l.spacing);
    l.density = args.value("density", l.density);
    l.jitter = args.value("jitter", l.jitter);
    l.clump_size = args.value("clump_size", l.clump_size);
    l.clumping = args.value("clumping", l.clumping);
    l.height_min = args.value("height_min", l.height_min);
    l.height_max = args.value("height_max", l.height_max);
    l.slope_min = args.value("slope_min", l.slope_min);
    l.slope_max = args.value("slope_max", l.slope_max);
    if (args.contains("area")) {
        const Json& a = args["area"];
        if (a.is_null()) {
            l.area.reset();
        } else {
            const double x0 = a["from"][0].get<double>(), z0 = a["from"][1].get<double>();
            const double x1 = a["to"][0].get<double>(), z1 = a["to"][1].get<double>();
            l.area = world::ScatterArea{std::min(x0, x1), std::min(z0, z1), std::max(x0, x1), std::max(z0, z1)};
        }
    }
    if (args.contains("outline")) {
        l.outline.clear();
        for (const Json& p : args["outline"]) l.outline.push_back({p[0].get<double>(), p[1].get<double>()});
    }
    if (args.contains("avoid")) {
        l.avoid.clear();
        for (const Json& a : args["avoid"]) {
            l.avoid.push_back({a["layer"].get<std::string>(), a["distance"].get<float>()});
        }
    }
    if (args.contains("graph")) {
        if (args["graph"].is_null()) {
            l.graph.reset();
        } else {
            world::ScatterGraph graph;
            if (const auto bad = world::read_scatter_graph_text(args["graph"].dump(), graph)) return *bad;
            l.graph = std::move(graph);
        }
    }
    l.seed = args.value("seed", l.seed);
    l.visible = args.value("visible", l.visible);
    l.dense = args.value("dense", l.dense);
    l.reach = args.value("reach", l.reach);
    l.keep_out_of_water = args.value("keep_out_of_water", l.keep_out_of_water);
    l.keep_off_paths = args.value("keep_off_paths", l.keep_off_paths);
    l.draw_distance = args.value("draw_distance", l.draw_distance);
    if (const auto bad = world::check_scatter_layer(l, state.scene.scatter_graphs)) return *bad;
    return {};
}

Json layer_json(const ScatterLayer& l) {
    Json items = Json::array();
    for (const ScatterItem& i : l.items) {
        Json j = {{"shape", world::to_string(i.shape)}};
        if (i.shape == world::Shape::mesh) j["mesh"] = i.mesh;
        if (i.shape == world::Shape::kit) j["kit"] = i.kit;
        if (i.shape != world::Shape::kit) {
            j["base_color"] = {i.material.base_color.x, i.material.base_color.y, i.material.base_color.z};
            j["roughness"] = i.material.roughness;
            j["metallic"] = i.material.metallic;
            j["emissive"] = {i.material.emissive.x, i.material.emissive.y, i.material.emissive.z};
        }
        if (i.material.surface != world::Surface::standard) j["surface"] = world::to_string(i.material.surface);
        if (i.material.sway != 0.0f) j["sway"] = i.material.sway;
        if (i.material.flutter != 0.0f) j["flutter"] = i.material.flutter;
        if (i.material.two_sided) j["two_sided"] = true;
        if (!i.material.glow_light) j["glow_light"] = false;
        if (i.material.glow_motion != world::GlowMotion::steady) j["glow_motion"] = world::to_string(i.material.glow_motion);
        if (i.material.glow_dip != 1.0f) j["glow_dip"] = i.material.glow_dip;
        if (i.material.glow_speed != 1.0f) j["glow_speed"] = i.material.glow_speed;
        if (i.material.glow_at_night) j["glow_at_night"] = true;
        if (!i.material.casts_shadow) j["casts_shadow"] = false;
        if (i.material.translucency != 0.0f) j["translucency"] = i.material.translucency;
        if (i.material.through_color) {
            j["through_color"] = {i.material.through_color->x, i.material.through_color->y, i.material.through_color->z};
        }
        if (i.material.glass) j["glass"] = true;
        if (i.material.refraction != 0.05f) j["refraction"] = i.material.refraction;
        if (i.material.alpha_cutoff != 0.0f) j["alpha_cutoff"] = i.material.alpha_cutoff;
        if (i.material.canopy != 0.0f) j["canopy"] = i.material.canopy;
        if (i.material.season != world::SeasonTurn::automatic) j["season"] = world::to_string(i.material.season);
        if (i.material.grime != world::Grime{}) j["grime"] = grime_json(i.material.grime);
        if (!i.material.maps.empty() || i.material.maps.normal_green_down) j["maps"] = maps_json(i.material.maps);
        if (i.material.skin) j["skin"] = skin_json(*i.material.skin);
        if (i.material.eye) j["eye"] = eye_json(*i.material.eye);
        if (i.material.hair_cards) j["hair_cards"] = hair_cards_json(*i.material.hair_cards);
        j["weight"] = i.weight;
        j["scale"] = {i.scale_min, i.scale_max};
        j["align"] = i.align;
        j["sink"] = i.sink;
        j["tree"] = i.tree ? Json{{"trunk_radius", i.tree->trunk_radius},
                                  {"height", i.tree->height},
                                  {"strength", i.tree->strength},
                                  {"snap", i.tree->snap},
                                  {"breaks", i.tree->breaks}}
                           : Json(nullptr);
        items.push_back(std::move(j));
    }
    Json out = {{"name", l.name},
                {"items", std::move(items)},
                {"spacing", l.spacing},
                {"density", l.density},
                {"jitter", l.jitter},
                {"clump_size", l.clump_size},
                {"clumping", l.clumping},
                {"height_min", l.height_min},
                {"height_max", l.height_max},
                {"slope_min", l.slope_min},
                {"slope_max", l.slope_max},
                {"seed", l.seed},
                {"visible", l.visible},
                {"dense", l.dense},
                {"reach", l.reach},
                {"keep_out_of_water", l.keep_out_of_water},
                {"keep_off_paths", l.keep_off_paths},
                {"draw_distance", l.draw_distance}};
    out["area"] = l.area ? Json{{"from", {l.area->from_x, l.area->from_z}}, {"to", {l.area->to_x, l.area->to_z}}}
                         : Json(nullptr);
    Json outline = Json::array();
    for (const world::GroundPoint& p : l.outline) outline.push_back({p.x, p.z});
    out["outline"] = std::move(outline);
    Json avoid = Json::array();
    for (const world::ScatterAvoid& a : l.avoid) avoid.push_back({{"layer", a.layer}, {"distance", a.distance}});
    out["avoid"] = std::move(avoid);
    out["graph"] = l.graph ? Json::parse(world::scatter_graph_text(*l.graph)) : Json(nullptr);
    out["erased_dabs"] = l.erase.size(); // (brush_scatter's; the scene file lists them)
    return out;
}

using Layers = std::vector<ScatterLayer>;

// Records `before` -> `after` (the whole list: layers are few).
// The layers `to` in place of `from`, by an undo or a redo. Files land in layers when they have been read, outside the
// order of the steps (scatter_asset): what the scene has over `from` landed since, and is kept.
void put_layers(world::Scene& scene, const Layers& from, const Layers& to) {
    Layers next = to;
    if (!(scene.scatter == from)) {
        for (const ScatterLayer& now : scene.scatter) {
            const auto was = std::find_if(from.begin(), from.end(), [&](const ScatterLayer& l) { return l.name == now.name; });
            const auto in_next = [&next](const std::string& name) {
                return std::find_if(next.begin(), next.end(), [&](const ScatterLayer& l) { return l.name == name; });
            };
            if (was == from.end()) {
                if (in_next(now.name) == next.end() && next.size() < world::k_max_scatter_layers) next.push_back(now);
                continue;
            }
            if (now.items.size() <= was->items.size()) continue;
            auto into = in_next(now.name);
            // (Renamed by the step: the layer in its place.)
            if (into == next.end() && from.size() == to.size()) into = next.begin() + (was - from.begin());
            if (into == next.end()) continue;
            for (usize i = was->items.size(); i < now.items.size() && into->items.size() < world::k_max_scatter_items; ++i) {
                into->items.push_back(now.items[i]);
            }
        }
    }
    scene.scatter = std::move(next);
}

void record(EditorState& state, CommandContext& context, Layers before, Layers after) {
    const auto step = std::make_shared<const std::pair<Layers, Layers>>(std::move(before), std::move(after));
    context.record(scene_change(
        state, [&state, step] { put_layers(state.scene, step->second, step->first); },
        [&state, step] { put_layers(state.scene, step->first, step->second); }));
}

// set_scatter_item_grime's newest undo step: its merge group, whose grime, and what it redoes to.
struct GrimeStep {
    u64 group = 0;
    std::string layer;
    usize item = 0;
    world::Grime after;
};

using Graphs = std::vector<world::ScatterSubgraph>;

// Records the layers and the library of graphs, `before` -> `after`.
void record_all(EditorState& state, CommandContext& context, Layers layers_before, Graphs graphs_before, Layers layers_after,
                Graphs graphs_after) {
    const auto step = std::make_shared<const std::pair<Layers, Layers>>(std::move(layers_before), std::move(layers_after));
    context.record(scene_change(
        state,
        [&state, step, graphs = std::move(graphs_before)] {
            put_layers(state.scene, step->second, step->first);
            state.scene.scatter_graphs = graphs;
        },
        [&state, step, graphs = std::move(graphs_after)] {
            put_layers(state.scene, step->first, step->second);
            state.scene.scatter_graphs = graphs;
        }));
}

// Why `layers` cannot be used with the library `graphs` (each layer, the library, the layers together), or none.
std::optional<std::string> check_with_library(const Layers& layers, const Graphs& graphs) {
    if (auto bad = world::check_scatter_subgraphs(graphs)) return bad;
    for (const ScatterLayer& l : layers) {
        if (auto bad = world::check_scatter_layer(l, graphs)) return "layer \"" + l.name + "\": " + *bad;
    }
    return world::check_scatter_layers(layers, graphs);
}

// Who runs library graph `name` itself: "layer \"x\"" or "graph \"y\"" (empty: nobody).
std::vector<std::string> runners(const EditorState& state, const std::string& name) {
    std::vector<std::string> out;
    for (const ScatterLayer& l : state.scene.scatter) {
        if (l.graph && world::scatter_graph_runs(*l.graph, name)) out.push_back("layer \"" + l.name + "\"");
    }
    for (const world::ScatterSubgraph& g : state.scene.scatter_graphs) {
        if (world::scatter_graph_runs(g.graph, name)) out.push_back("graph \"" + g.name + "\"");
    }
    return out;
}

Json subgraph_json(const EditorState& state, const world::ScatterSubgraph& g) {
    Json used = Json::array();
    for (const std::string& who : runners(state, g.name)) used.push_back(who);
    return {{"name", g.name}, {"graph", Json::parse(world::scatter_graph_text(g.graph))}, {"used_by", std::move(used)}};
}

ScatterLayer* find(Layers& layers, const std::string& name) {
    const auto it = std::find_if(layers.begin(), layers.end(), [&](const ScatterLayer& l) { return l.name == name; });
    return it == layers.end() ? nullptr : &*it;
}

void add(ai::CommandRegistry& registry, ai::CommandDesc desc) {
    const bool added = registry.add(std::move(desc));
    GIANT_ASSERT(added, "scatter command could not be registered");
}

Json far_json(const FarScatter& canopies) {
    const FarScatterStats s = canopies.stats();
    Json out = {{"on", canopies.on},   {"radius", canopies.radius}, {"tiles", s.tiles},       {"points", s.points},
                {"groups", s.groups},  {"building", s.building},    {"left_out", s.left_out}, {"made", s.made}};
    out["far_field_from"] = std::isfinite(canopies.far_field_limit()) ? Json(canopies.far_field_limit()) : Json(nullptr);
    out["budget_edge"] = std::isfinite(canopies.budget_edge()) ? Json(canopies.budget_edge()) : Json(nullptr);
    return out;
}

// Takes item `index` out of a layer's items: its graph's items nodes follow the ones after it. What is wrong, or "".
std::string take_out_item(ScatterLayer& l, usize index, const Graphs& graphs) {
    if (l.items.size() == 1) return "it is the layer's only item: remove_scatter_layer removes the layer";
    if (l.graph) {
        // The library graphs it runs, through others too: their items nodes name any calling layer's items by number,
        // not this layer's to change.
        std::vector<const world::ScatterGraph*> runs{&*l.graph};
        for (usize k = 0; k < runs.size(); ++k) {
            for (const world::ScatterSubgraph& g : graphs) {
                if (!world::scatter_graph_runs(*runs[k], g.name) || std::find(runs.begin(), runs.end(), &g.graph) != runs.end()) continue;
                for (const world::ScatterNode& n : g.graph.nodes) {
                    if (n.op == world::ScatterOp::items && std::any_of(n.items.begin(), n.items.end(), [&](u32 i) { return i >= index; })) {
                        return "the layer's graph runs library graph \"" + g.name + "\", whose node \"" + n.id +
                               "\" picks items by their number: change that first (set_scatter_subgraph)";
                    }
                }
                runs.push_back(&g.graph);
            }
        }
        for (world::ScatterNode& n : l.graph->nodes) {
            if (n.op != world::ScatterOp::items) continue;
            std::erase(n.items, static_cast<u32>(index));
            if (n.items.empty()) return "the graph's node \"" + n.id + "\" places only this item: take that node out first";
            for (u32& k : n.items) k -= k > index ? 1 : 0;
        }
    }
    l.items.erase(l.items.begin() + static_cast<std::ptrdiff_t>(index));
    return {};
}

// The tree a file is: a trunk an axe can cut as it is, else a trunk as thick as one its height has (none: no box).
std::optional<world::ScatterTree> tree_of(std::span<const MeshLibrary::Mesh* const> meshes) {
    float top = 0.0f, radius = 0.0f;
    for (const MeshLibrary::Mesh* m : meshes) {
        if (m == nullptr) continue;
        if (m->chop != nullptr) radius = m->chop->radius;
        if (m->box_min.x <= m->box_max.x) top = std::max(top, m->box_max.y);
    }
    if (top <= 0.0f) return std::nullopt;
    world::ScatterTree tree;
    tree.trunk_radius = std::clamp(radius > 0.0f ? radius : top / 40.0f, 0.01f, 100.0f);
    tree.height = std::clamp(top, std::max(0.1f, 2.0f * tree.trunk_radius), 1000.0f);
    return tree;
}

// The meshes an item draws that are there (a kit's pieces').
std::vector<const MeshLibrary::Mesh*> meshes_of(const ScatterItem& item, const EditorState& state) {
    std::vector<const MeshLibrary::Mesh*> out;
    if (state.meshes == nullptr) return out;
    if (item.shape == world::Shape::mesh) out.push_back(state.meshes->find(item.mesh));
    const world::Kit* const kit = item.shape == world::Shape::kit ? state.scene.find_kit(item.kit) : nullptr;
    for (const world::KitPiece& p : kit != nullptr ? kit->pieces : std::vector<world::KitPiece>{}) {
        // (Where a file is a kit whole its pieces stand at its foot: a kit put together of things has no one trunk.)
        if (p.shape != world::Shape::mesh || !(p.transform == world::Transform{})) return {};
        out.push_back(state.meshes->find(p.mesh));
    }
    return out;
}

} // namespace

std::string ScatterAdded::apply(world::Scene& scene, bool forward) const {
    Layers after = scene.scatter;
    ScatterLayer* const l = find(after, layer);
    if (forward) {
        if (l != nullptr) {
            l->items.push_back(item);
        } else if (made) {
            if (after.size() >= world::k_max_scatter_layers) {
                return "a scene has at most " + std::to_string(world::k_max_scatter_layers) + " scatter layers";
            }
            after.push_back(*made);
            after.back().items = {item};
        } else {
            return "no scatter layer named \"" + layer + "\"";
        }
        if (auto bad = check_with_library(after, scene.scatter_graphs)) return *bad;
    } else {
        if (l == nullptr) return {};
        // The last one like it: what was added after it stays.
        usize at = l->items.size();
        while (at > 0 && !(l->items[at - 1] == item)) --at;
        if (at == 0) return {};
        if (l->items.size() == 1) {
            if (!made) return {};
            after.erase(after.begin() + (l - after.data()));
        } else {
            // (No graph picks what was not there when it was added: only the items after it are renumbered.)
            if (std::string bad = take_out_item(*l, at - 1, scene.scatter_graphs); !bad.empty()) l->items.erase(l->items.begin() + static_cast<std::ptrdiff_t>(at - 1));
            if (check_with_library(after, scene.scatter_graphs)) return "a graph picks the item";
        }
    }
    scene.scatter = std::move(after);
    return {};
}

void scatter_by_kind(std::span<const MeshLibrary::Mesh* const> meshes, ScatterItem& item, ScatterLayer* layer) {
    Vec3 lo{}, hi{};
    bool boxed = false, stone = false, chop = false;
    // A plant: leaves by its files' word, or cut out over most of it (not a hut with ivy, nor a person's hair).
    u64 leaves = 0, all = 0, copies = 0; // triangles; what one scattered copy draws
    bool foliage = false;
    const auto count = [&](u64 triangles, bool cut_out, const world::Material* look) {
        all += triangles;
        if (cut_out || (look != nullptr && look->alpha_cutoff > 0.0f)) leaves += triangles;
    };
    for (const MeshLibrary::Mesh* m : meshes) {
        if (m == nullptr) continue;
        chop |= m->chop != nullptr;
        copies += std::max(1u, m->scattered_parts);
        if (m->skinned == nullptr) {
            if (m->material) {
                stone |= m->material->surface == world::Surface::stone;
                foliage |= m->material->surface == world::Surface::foliage;
            }
            if (m->parts.empty()) count(std::max(1u, m->triangles), false, m->material ? &*m->material : nullptr);
            for (const MeshLibrary::Part& part : m->parts) {
                count(part.triangles, part.cut_out, part.material ? &*part.material : nullptr);
            }
        }
        if (m->box_min.x > m->box_max.x) continue;
        const Vec3 a = m->box_min, b = m->box_max;
        lo = boxed ? Vec3{std::min(lo.x, a.x), std::min(lo.y, a.y), std::min(lo.z, a.z)} : a;
        hi = boxed ? Vec3{std::max(hi.x, b.x), std::max(hi.y, b.y), std::max(hi.z, b.z)} : b;
        boxed = true;
    }
    const float wide = boxed ? std::max({hi.x - lo.x, hi.z - lo.z, 0.05f}) : 1.0f;
    const float tall = boxed ? std::max(hi.y - lo.y, 0.01f) : 1.0f;
    const bool plant = foliage || 2 * leaves > all;
    if (chop) {
        item.tree = tree_of(meshes);
    } else if (plant && item.shape != world::Shape::kit) {
        // (A kit's pieces carry their own.)
        if (item.material.sway == 0.0f) item.material.sway = 1.0f;
        if (item.material.flutter == 0.0f) item.material.flutter = 0.3f;
    } else if (stone) {
        item.align = 0.7f;
        item.sink = std::min(0.1f * tall, 1000.0f);
    }
    if (chop || plant || stone) {
        item.scale_min = 0.85f;
        item.scale_max = 1.15f;
    }
    if (layer == nullptr) return;
    // Trees' crowns just meet (the far woods stand in for those past the budget); other things stand clear of each
    // other, at least 2 m apart until told closer.
    layer->spacing = std::clamp(chop ? 0.9f * wide : 1.5f * wide, chop ? 3.0f : 2.0f, world::k_max_scatter_spacing);
    // No rows: half the squares of a finer grid are filled, each anywhere in its square, so as many stand on the same
    // ground as one in every square of the spacing above would, without the grid showing on open ground.
    layer->spacing = std::max(layer->spacing * 0.70710678f, world::k_min_scatter_spacing);
    layer->density = 0.5f;
    layer->jitter = 1.0f;
    layer->slope_max = chop ? 40.0f : 50.0f;
    if (chop) return;
    // Not drawn where it is a few pixels tall (1 m of height, 100 m of distance), nor so far that this layer alone
    // would take more than a quarter of what all layers may draw (ScatterPlacer::max_instances).
    constexpr float k_share = 131072.0f;
    const float each = layer->spacing * layer->spacing / layer->density / static_cast<float>(std::max<u64>(copies, 1));
    const float far = std::max(std::min(100.0f * tall, std::sqrt(k_share * each / 3.14159f)), 2.0f * world::k_min_scatter_draw_distance);
    if (far < 2000.0f) layer->draw_distance = far; // (else as far as things are placed)
}

void register_scatter_commands(ai::CommandRegistry& registry, EditorState& state) {
    Json add_props = layer_properties();
    add(registry,
        {"add_scatter_layer",
         "Adds a scatter layer: things strewn over the ground by rules (forests, rocks, bushes, grass), "
         "like Unreal's PCG. Points about `spacing` apart (a jittered grid) are kept by density, clumps, "
         "`area`, `outline`, the ground's height and slope there, and `avoid` (distances kept from earlier "
         "layers' points); each gets an item (a built-in shape, a mesh or "
         "a kit, picked by weight), a random turn about up, a scale in its range, and stands upright or "
         "along the slope. Placements are worked out from the rules and the terrain (not saved: the same "
         "every time), cell by cell on a worker thread, again wherever the ground or the layer changes; "
         "get_scatter says when all are placed. Only ground with terrain tiles is scattered. Undoable.",
         Json{{"type", "object"}, {"additionalProperties", false}, {"required", {"name", "items"}},
              {"properties", add_props}},
         false,
         [&state](const Json& args, CommandContext& context) {
             Layers& layers = state.scene.scatter;
             if (layers.size() >= world::k_max_scatter_layers) {
                 return CommandResult::failure("a scene has at most " + std::to_string(world::k_max_scatter_layers) +
                                               " scatter layers");
             }
             const std::string name = args["name"].get<std::string>();
             if (find(layers, name) != nullptr) {
                 return CommandResult::failure("there is a scatter layer named \"" + name +
                                               "\" already: set_scatter_layer changes it");
             }
             ScatterLayer layer;
             if (std::string bad = apply_layer(args, layer, state); !bad.empty()) return CommandResult::failure(bad);
             Layers after = layers;
             after.push_back(layer);
             if (const auto bad = world::check_scatter_layers(after, state.scene.scatter_graphs)) return CommandResult::failure(*bad);
             Layers before = layers;
             layers.push_back(layer);
             record(state, context, std::move(before), layers);
             return CommandResult::success(layer_json(layer));
         }});

    Json set_props = layer_properties();
    set_props["new_name"] = {{"type", "string"}, {"minLength", 1}, {"maxLength", world::k_max_name_bytes}};
    add(registry,
        {"set_scatter_layer",
         "Changes a scatter layer (by name): only the fields given (items, outline and avoid replace their "
         "lists; area null scatters wherever there is ground; new_name renames it, and other layers' avoid "
         "rules and the avoid_layer nodes of layers' and library graphs follow the new name). Its placements "
         "follow, and those of layers that avoid it. Undoable.",
         Json{{"type", "object"}, {"additionalProperties", false}, {"required", {"name"}}, {"properties", set_props}},
         false,
         [&state](const Json& args, CommandContext& context) {
             Layers& layers = state.scene.scatter;
             const std::string name = args["name"].get<std::string>();
             ScatterLayer* layer = find(layers, name);
             if (layer == nullptr) return CommandResult::failure("no scatter layer named \"" + name + "\"");
             ScatterLayer changed = *layer;
             Json fields = args;
             fields.erase("name");
             if (args.contains("new_name")) {
                 const std::string renamed = args["new_name"].get<std::string>();
                 if (renamed != name && find(layers, renamed) != nullptr) {
                     return CommandResult::failure("there is a scatter layer named \"" + renamed + "\" already");
                 }
                 fields["name"] = renamed;
                 fields.erase("new_name");
             }
             if (std::string bad = apply_layer(fields, changed, state); !bad.empty()) {
                 return CommandResult::failure(bad);
             }
             Layers after = layers;
             for (ScatterLayer& l : after) {
                 if (l.name == name) {
                     l = changed;
                 } else if (changed.name != name) {
                     // Rules that avoid it follow its new name.
                     for (world::ScatterAvoid& a : l.avoid) {
                         if (a.layer == name) a.layer = changed.name;
                     }
                     if (l.graph) {
                         for (world::ScatterNode& n : l.graph->nodes) {
                             if (n.op == world::ScatterOp::avoid_layer && n.layer == name) n.layer = changed.name;
                         }
                     }
                 }
             }
             // So do the avoid_layer nodes of the library's graphs.
             Graphs graphs = state.scene.scatter_graphs;
             bool graphs_changed = false;
             if (changed.name != name) {
                 for (world::ScatterSubgraph& g : graphs) {
                     for (world::ScatterNode& n : g.graph.nodes) {
                         if (n.op == world::ScatterOp::avoid_layer && n.layer == name) {
                             n.layer = changed.name;
                             graphs_changed = true;
                         }
                     }
                 }
             }
             if (const auto bad = world::check_scatter_layers(after, graphs)) return CommandResult::failure(*bad);
             if (graphs_changed) {
                 record_all(state, context, layers, state.scene.scatter_graphs, after, graphs);
                 layers = std::move(after);
                 state.scene.scatter_graphs = std::move(graphs);
             } else {
                 Layers before = layers;
                 layers = after;
                 record(state, context, std::move(before), layers);
             }
             return CommandResult::success(layer_json(changed));
         }});

    Json item_props = item_schema()["properties"];
    item_props["layer"] = {{"type", "string"}, {"minLength", 1}, {"maxLength", world::k_max_name_bytes}};
    item_props["index"] = {{"type", "integer"}, {"minimum", 0}, {"maximum", world::k_max_scatter_items - 1},
                           {"description", "Which of the layer's items, from 0. Left out: a new item is added."}};
    item_props["remove"] = {{"type", "boolean"}, {"description", "Take the item out (the graph's items nodes follow)."}};
    add(registry,
        {"set_scatter_item",
         "Changes one item of a scatter layer (`layer`, `index`), only the fields given, the others staying as they are: "
         "its mesh or kit (another file brings its own look), weight, scale, align, sink, look, wind and `tree` (its fields "
         "one by one; null: it never falls). Without `index` it adds an item; remove true takes one out. scatter_asset "
         "adds a file with its settings worked out. Undoable.",
         Json{{"type", "object"}, {"additionalProperties", false}, {"required", {"layer"}}, {"properties", item_props}},
         false,
         [&state](const Json& args, CommandContext& context) {
             const std::string name = args["layer"].get<std::string>();
             Layers after = state.scene.scatter;
             ScatterLayer* const layer = find(after, name);
             if (layer == nullptr) return CommandResult::failure("no scatter layer named \"" + name + "\"");
             const bool remove = args.value("remove", false);
             if (remove && !args.contains("index")) return CommandResult::failure("remove needs the item's index");
             usize index = layer->items.size();
             if (args.contains("index")) {
                 index = args["index"].get<usize>();
                 if (index >= layer->items.size()) {
                     return CommandResult::failure("the layer has " + std::to_string(layer->items.size()) + " items, from 0");
                 }
             } else {
                 layer->items.emplace_back();
             }
             // A tree from now on: its file's trunk and height under what is given.
             ScatterItem& item = layer->items[index];
             if (!remove && args.contains("tree") && !args["tree"].is_null() && !item.tree && args.contains("index")) {
                 item.tree = tree_of(meshes_of(item, state));
             }
             const std::string bad = remove ? take_out_item(*layer, index, state.scene.scatter_graphs)
                                            : apply_item(args, item, state);
             if (!bad.empty()) return CommandResult::failure(bad);
             if (const auto wrong = check_with_library(after, state.scene.scatter_graphs)) return CommandResult::failure(*wrong);
             const Json out = layer_json(*layer);
             Layers before = std::move(state.scene.scatter);
             state.scene.scatter = after;
             record(state, context, std::move(before), std::move(after));
             return CommandResult::success(out);
         }});

    add(registry,
        {"set_scatter_item_grime",
         "Changes the grime of one thing a scatter layer spreads (`item`: its index in the layer's items, from 0): "
         "only the values given, null puts one back to automatic; its other settings and the layer's other items "
         "stay. A kit item is refused: its pieces have their own. Returns its `grime` and `grime_drawn` (automatic values and all). Undoable.",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"required", {"layer", "item", "grime"}},
              {"properties",
               {{"layer", {{"type", "string"}}},
                {"item", {{"type", "integer"}, {"minimum", 0}, {"maximum", world::k_max_scatter_items - 1}}},
                {"grime", grime_schema()}}}},
         false,
         [&state, step = std::make_shared<std::shared_ptr<GrimeStep>>()](const Json& args, CommandContext& context) {
             Layers& layers = state.scene.scatter;
             const std::string name = args["layer"].get<std::string>();
             ScatterLayer* layer = find(layers, name);
             if (layer == nullptr) return CommandResult::failure("no scatter layer named \"" + name + "\"");
             const usize index = args["item"].get<usize>();
             if (index >= layer->items.size()) {
                 return CommandResult::failure("the layer \"" + name + "\" has " + std::to_string(layer->items.size()) +
                                               " items (item counts from 0)");
             }
             if (layer->items[index].shape == world::Shape::kit) {
                 return CommandResult::failure("a kit's pieces have their own grime: create_kit with replace changes them");
             }
             world::Material changed = layer->items[index].material;
             const world::Grime before = changed.grime;
             apply_grime(args["grime"], changed.grime);
             if (changed.grime != before) {
                 layer->items[index].material.grime = changed.grime;
                 std::shared_ptr<GrimeStep>& last = *step;
                 if (context.merging() && last != nullptr && last->group == context.merge_group() && last->layer == name &&
                     last->item == index) {
                     last->after = changed.grime; // (a drag: the step's undo still puts back where it began)
                 } else {
                     const auto set = [&state, name, index](const world::Grime& grime) {
                         ScatterLayer* l = find(state.scene.scatter, name);
                         if (l != nullptr && index < l->items.size()) l->items[index].material.grime = grime;
                     };
                     last = std::make_shared<GrimeStep>(GrimeStep{context.merge_group(), name, index, changed.grime});
                     context.record(scene_change(state, [set, before] { set(before); }, [set, made = last] { set(made->after); }));
                 }
             }
             return CommandResult::success({{"grime", grime_json(changed.grime)}, {"grime_drawn", grime_drawn_json(changed)}});
         }});

    add(registry,
        {"brush_scatter",
         "Paints or erases a scatter layer by hand, like a brush: a stroke through `points` ([x, z] metres, one "
         "or more) `radius` metres wide. erase: no point of the layer (its rules' or its graph's) is placed "
         "within the stroke, and layers avoiding it see them gone (on a dense layer: none grows there, its mask "
         "made again on the tiles the stroke touches). paint (not on dense layers): the layer's "
         "graph's paint node (`node`, or its only one) makes points inside the stroke too, about its spacing "
         "apart; add one to the graph first (op paint, wired into what places, e.g. a merge with the rest). "
         "restore: takes erased dabs back where the stroke passes (their middles within it). clear: forgets all "
         "erased dabs (and, with `node`, that node's painted ones). Only cells near the stroke are placed again. "
         "Strokes are saved with the scene (at most 65536 dabs each list). Undoable.",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"required", {"layer", "mode"}},
              {"properties",
               {{"layer", {{"type", "string"}}},
                {"mode", {{"enum", {"erase", "paint", "restore", "clear"}}}},
                {"node", {{"type", "string"}, {"description", "paint (and clear): the paint node's id."}}},
                {"points", {{"type", "array"}, {"items", pair(-1e8, 1e8, "[x, z] metres.")}, {"maxItems", 256},
                            {"description", "The stroke's path (needed but for clear)."}}},
                {"radius", number(0.1, 256, "Metres: half the stroke's width (0.1 to 256). Default 2.")}}}},
         false,
         [&state](const Json& args, CommandContext& context) {
             Layers& layers = state.scene.scatter;
             const std::string name = args["layer"].get<std::string>();
             ScatterLayer* layer = find(layers, name);
             if (layer == nullptr) return CommandResult::failure("no scatter layer named \"" + name + "\"");
             const std::string mode = args["mode"].get<std::string>();
             const float radius = args.value("radius", 2.0f);
             std::vector<world::GroundPoint> path;
             for (const Json& p : args.value("points", Json::array())) path.push_back({p[0].get<double>(), p[1].get<double>()});
             if (mode != "clear" && path.empty()) return CommandResult::failure("a stroke needs one or more points");
             ScatterLayer changed = *layer;
             world::ScatterNode* paint = nullptr;
             if (mode == "paint" && changed.dense) {
                 return CommandResult::failure("a dense layer is not painted (it grows wherever its rules let it): "
                                               "erase, restore or clear");
             }
             if (mode == "paint" || (mode == "clear" && args.contains("node"))) {
                 if (!changed.graph) {
                     return CommandResult::failure("the layer has no graph, so no paint node (set_scatter_layer graph: "
                                                   "add one, op paint)");
                 }
                 const std::string id = args.value("node", std::string{});
                 for (world::ScatterNode& n : changed.graph->nodes) {
                     if (n.op != world::ScatterOp::paint || (!id.empty() && n.id != id)) continue;
                     if (paint != nullptr) {
                         return CommandResult::failure("the graph has more than one paint node: name one in `node`");
                     }
                     paint = &n;
                 }
                 if (paint == nullptr) {
                     return CommandResult::failure(id.empty() ? "the graph has no paint node (add one: op paint)"
                                                              : "no paint node \"" + id + "\" in the graph");
                 }
             }
             std::vector<std::pair<usize, world::ScatterDab>> restored; // (where it was, the dab)
             const std::vector<world::ScatterDab> stroke = world::stroke_dabs(path, radius);
             if (stroke.size() > world::k_max_scatter_dabs) {
                 return CommandResult::failure("the stroke is too long for its radius (at most " +
                                               std::to_string(world::k_max_scatter_dabs) + " dabs, one every half radius)");
             }
             usize changed_dabs = 0;
             if (mode == "clear") {
                 changed_dabs = changed.erase.size() + (paint != nullptr ? paint->dabs.size() : 0);
                 changed.erase.clear();
                 if (paint != nullptr) paint->dabs.clear();
             } else if (mode == "restore") {
                 std::vector<world::ScatterDab> kept;
                 const std::vector<usize> under = world::dabs_under(changed.erase, stroke);
                 usize next = 0;
                 for (usize i = 0; i < changed.erase.size(); ++i) {
                     const world::ScatterDab& d = changed.erase[i];
                     if (next < under.size() && under[next] == i) {
                         ++next;
                         restored.push_back({i, d});
                     } else {
                         kept.push_back(d);
                     }
                 }
                 changed.erase = std::move(kept);
                 changed_dabs = restored.size();
             } else {
                 std::vector<world::ScatterDab>& to = mode == "erase" ? changed.erase : paint->dabs;
                 changed_dabs = world::add_dabs(to, stroke);
             }
             if (const auto bad = world::check_scatter_layer(changed, state.scene.scatter_graphs)) return CommandResult::failure(*bad);
             Json out = {{"layer", name}, {"mode", mode}, {"dabs_changed", changed_dabs},
                         {"erased_dabs", changed.erase.size()}};
             if (paint != nullptr) out["painted_dabs"] = paint->dabs.size();
             if (changed_dabs == 0) return CommandResult::success(out); // (nothing to undo)
             // Undo keeps the dabs alone, not the layers (a dragged brush runs every frame): the ones a
             // stroke added, or a list as it was for restore and clear.
             const std::string node_id = paint != nullptr ? paint->id : std::string{};
             const auto list = [&state, name](const std::string& node) -> std::vector<world::ScatterDab>* {
                 ScatterLayer* l = find(state.scene.scatter, name);
                 if (l == nullptr) return nullptr;
                 if (node.empty()) return &l->erase;
                 if (!l->graph) return nullptr;
                 for (world::ScatterNode& n : l->graph->nodes) {
                     if (n.id == node) return &n.dabs;
                 }
                 return nullptr;
             };
             if (mode == "erase" || mode == "paint") {
                 const std::string at = mode == "erase" ? std::string{} : node_id;
                 std::vector<world::ScatterDab>* to = list(at);
                 const usize was = to->size();
                 const std::vector<world::ScatterDab>& now = mode == "erase" ? changed.erase : paint->dabs;
                 std::vector<world::ScatterDab> added(now.begin() + static_cast<std::ptrdiff_t>(was), now.end());
                 *to = now;
                 context.record(scene_change(
                     state, [list, at, was] { if (auto* d = list(at); d != nullptr && d->size() >= was) d->resize(was); },
                     [list, at, added] { if (auto* d = list(at)) d->insert(d->end(), added.begin(), added.end()); }));
                 return CommandResult::success(out);
             }
             if (mode == "restore") {
                 // The dabs taken back and where they were (a dragged restore keeps no whole lists).
                 *list({}) = changed.erase;
                 context.record(scene_change(
                     state,
                     // (One pass each way: tens of thousands of dabs taken back are not moved one by one.)
                     [list, restored] {
                         if (auto* d = list({})) {
                             std::vector<world::ScatterDab> whole;
                             whole.reserve(d->size() + restored.size());
                             usize from = 0;
                             for (const auto& [at, dab] : restored) {
                                 while (whole.size() < at && from < d->size()) whole.push_back((*d)[from++]);
                                 whole.push_back(dab);
                             }
                             whole.insert(whole.end(), d->begin() + static_cast<std::ptrdiff_t>(from), d->end());
                             *d = std::move(whole);
                         }
                     },
                     [list, restored] {
                         if (auto* d = list({})) {
                             std::vector<world::ScatterDab> kept;
                             kept.reserve(d->size());
                             usize next = 0;
                             for (usize i = 0; i < d->size(); ++i) {
                                 if (next < restored.size() && restored[next].first == i) {
                                     ++next;
                                     continue;
                                 }
                                 kept.push_back((*d)[i]);
                             }
                             *d = std::move(kept);
                         }
                     }));
                 return CommandResult::success(out);
             }
             std::vector<world::ScatterDab> erase_before = layer->erase, erase_after = changed.erase;
             std::vector<world::ScatterDab> paint_before, paint_after;
             if (paint != nullptr) {
                 paint_before = *list(node_id);
                 paint_after = paint->dabs;
             }
             *list({}) = erase_after;
             if (paint != nullptr) *list(node_id) = paint_after;
             const auto put = [list, node_id](const std::vector<world::ScatterDab>& erase, const std::vector<world::ScatterDab>& painted) {
                 if (auto* d = list({})) *d = erase;
                 if (!node_id.empty()) {
                     if (auto* d = list(node_id)) *d = painted;
                 }
             };
             context.record(scene_change(state, [put, erase_before, paint_before] { put(erase_before, paint_before); },
                                         [put, erase_after, paint_after] { put(erase_after, paint_after); }));
             return CommandResult::success(out);
         }});

    add(registry,
        {"remove_scatter_layer",
         "Removes a scatter layer (by name) and everything it placed; refused while another layer avoids it (an "
         "avoid rule, or an avoid_layer node of its graph or a library graph it runs). Undoable.",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"required", {"name"}},
              {"properties", {{"name", {{"type", "string"}, {"minLength", 1}, {"maxLength", world::k_max_name_bytes}}}}}},
         false,
         [&state](const Json& args, CommandContext& context) {
             Layers& layers = state.scene.scatter;
             const std::string name = args["name"].get<std::string>();
             if (find(layers, name) == nullptr) return CommandResult::failure("no scatter layer named \"" + name + "\"");
             for (const ScatterLayer& l : layers) {
                 for (const world::ScatterAvoid& a : l.avoid) {
                     if (a.layer == name) {
                         return CommandResult::failure("layer \"" + l.name + "\" avoids \"" + name +
                                                       "\": take that rule out first (set_scatter_layer avoid)");
                     }
                 }
                 for (const world::ScatterNode& n : l.graph ? l.graph->nodes : std::vector<world::ScatterNode>{}) {
                     if (n.op == world::ScatterOp::avoid_layer && n.layer == name) {
                         return CommandResult::failure("layer \"" + l.name + "\"'s graph node \"" + n.id +
                                                       "\" avoids \"" + name + "\": take that node out first");
                     }
                 }
             }
             Layers after = layers;
             std::erase_if(after, [&](const ScatterLayer& l) { return l.name == name; });
             // The avoid_layer nodes of the library graphs layers run.
             if (const auto bad = world::check_scatter_layers(after, state.scene.scatter_graphs)) {
                 for (const world::ScatterSubgraph& g : state.scene.scatter_graphs) {
                     for (const world::ScatterNode& n : g.graph.nodes) {
                         if (n.op != world::ScatterOp::avoid_layer || n.layer != name) continue;
                         std::string users;
                         for (const std::string& u : runners(state, g.name)) users += (users.empty() ? "" : ", ") + u;
                         if (users.empty()) continue;
                         return CommandResult::failure("library graph \"" + g.name + "\"'s node \"" + n.id + "\" avoids \"" +
                                                       name + "\" (run by " + users +
                                                       "): take that node out first (set_scatter_subgraph)");
                     }
                 }
                 return CommandResult::failure(*bad + ": change that first");
             }
             Layers before = layers;
             layers = std::move(after);
             record(state, context, std::move(before), layers);
             return CommandResult::success({{"removed", name}});
         }});

    add(registry,
        {"get_scatter",
         "Lists the scatter layers (every field) and what they placed: cells, points by layer, and "
         "`building` (cells still being placed: 0 when all are drawn as the rules say). `far`: the scatter past "
         "where placements are drawn, as set_far_scatter returns.",
         Json{{"type", "object"}, {"additionalProperties", false}},
         true,
         [&state](const Json&, CommandContext&) {
             Json layers = Json::array();
             std::unordered_map<std::string, u64> counts;
             if (state.scatter != nullptr) {
                 for (const world::CellCoord c : state.scatter->cells()) {
                     const ScatterPlacer::Cell* cell = state.scatter->find(c);
                     for (const world::ScatterPoint& p : cell->points) ++counts[(*cell->layers)[p.layer].name];
                 }
             }
             for (const ScatterLayer& l : state.scene.scatter) {
                 Json j = layer_json(l);
                 j["points"] = counts[l.name];
                 layers.push_back(std::move(j));
             }
             Json out = {{"layers", std::move(layers)}};
             if (state.scatter != nullptr) {
                 const ScatterStats s = state.scatter->stats();
                 out["cells"] = s.cells;
                 out["points"] = s.points;
                 out["instances"] = s.instances;
                 out["building"] = s.building;
                 out["cells_cut_short"] = s.cut_short;
                 out["cells_placed"] = s.placed;
                 out["cells_unchanged"] = s.unchanged; // (placed again just as drawn: nothing drawn again)
                 out["results_discarded"] = s.discarded;
             }
             if (state.far_scatter != nullptr) out["far"] = far_json(*state.far_scatter);
             return CommandResult::success(std::move(out));
         }});

    add(registry,
        {"inspect_scatter_graph",
         "What each node of a scatter layer's graph does in the cell holding `point` ([x, z]): its points (over the "
         "cell and as far past it as later nodes look) and the milliseconds it took, worked out now on this thread. "
         "Nodes that do not lead to the output are listed with `used` false and nothing done. `placed`: the "
         "placements the graph gives the cell.",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"required", {"layer", "point"}},
              {"properties",
               {{"layer", {{"type", "string"}, {"minLength", 1}, {"maxLength", world::k_max_name_bytes}}},
                {"point", pair(-1e8, 1e8, "[x, z] metres: a place in the cell to look at.")}}}},
         true,
         [&state](const Json& args, CommandContext&) {
             // As placed: the subgraphs it runs expanded (their nodes listed as "<subgraph node>/<id>").
             const Layers layers = world::placed_layers(state.scene.scatter, state.scene.scatter_graphs);
             const std::string name = args["layer"].get<std::string>();
             const auto it = std::find_if(layers.begin(), layers.end(), [&](const ScatterLayer& l) { return l.name == name; });
             if (it == layers.end()) return CommandResult::failure("no scatter layer named \"" + name + "\"");
             if (!it->graph) return CommandResult::failure("layer \"" + name + "\" has no graph (set_scatter_layer graph)");
             const usize index = static_cast<usize>(it - layers.begin());
             const world::CellCoord cell = world::cell_of({args["point"][0].get<double>(), 0.0, args["point"][1].get<double>()});
             // The placer's features when they are the world as it is now, else made here.
             ScatterWorld::Features features = state.scatter != nullptr ? state.scatter->world().current(state.scene, layers) : nullptr;
             if (features == nullptr) {
                 features = std::make_shared<const world::ScatterFeatures>(
                     world::make_scatter_features(world::scatter_feature_inputs(state.scene, layers)));
             }
             const world::ScatterGraphInspection seen =
                 world::inspect_scatter_graph(layers, index, state.scene.terrain, cell, features.get());
             Json nodes = Json::array();
             for (const world::ScatterNodeStats& s : seen.nodes) {
                 nodes.push_back({{"id", s.id}, {"used", s.used}, {"points", s.points}, {"ms", s.ms}});
             }
             return CommandResult::success({{"cell", {cell.x, cell.z}}, {"nodes", std::move(nodes)}, {"placed", seen.placed}});
         }});

    Json subgraph_schema = graph_schema();
    subgraph_schema["description"] =
        "The graph, as a layer's (set_scatter_layer graph): its input nodes (op input, index) stand for the inputs "
        "of the subgraph node running it, its items nodes pick among the running layer's items, and it has no "
        "paint nodes. Null removes it (refused while a layer or another graph runs it).";
    add(registry,
        {"set_scatter_subgraph",
         "Adds or changes a graph of the scene's scatter library by `name`: a graph written once and run by any "
         "layer's graph (or another library graph) through a subgraph node (op subgraph, subgraph: the name), so "
         "shared rules live in one place. Every layer running it is checked and placed again. `graph` null removes "
         "it; `new_name` renames it; both refused while something runs it (get_scatter_subgraphs: used_by), and "
         "the two together refused. "
         "Saved with the scene. Undoable.",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"required", {"name"}},
              {"properties",
               {{"name", {{"type", "string"}, {"minLength", 1}, {"maxLength", world::k_max_name_bytes}}},
                {"new_name", {{"type", "string"}, {"minLength", 1}, {"maxLength", world::k_max_name_bytes}}},
                {"graph", subgraph_schema}}}},
         false,
         [&state](const Json& args, CommandContext& context) {
             const std::string name = args["name"].get<std::string>();
             Graphs after = state.scene.scatter_graphs;
             const auto it = std::find_if(after.begin(), after.end(), [&](const world::ScatterSubgraph& g) { return g.name == name; });
             const std::vector<std::string> users = runners(state, name);
             const auto used = [&](const char* doing) {
                 std::string list;
                 for (const std::string& u : users) list += (list.empty() ? "" : ", ") + u;
                 return CommandResult::failure("cannot " + std::string(doing) + " \"" + name + "\": " + list +
                                               " runs it; change those first");
             };
             if (args.contains("graph") && args["graph"].is_null()) {
                 if (args.contains("new_name") && args["new_name"] != name) {
                     return CommandResult::failure("graph null removes \"" + name +
                                                   "\", new_name renames it: give one or the other");
                 }
                 if (it == after.end()) return CommandResult::failure("no scatter graph named \"" + name + "\"");
                 if (!users.empty()) return used("remove");
                 after.erase(it);
                 record_all(state, context, state.scene.scatter, state.scene.scatter_graphs, state.scene.scatter, after);
                 state.scene.scatter_graphs = std::move(after);
                 return CommandResult::success({{"removed", name}});
             }
             world::ScatterSubgraph changed;
             changed.name = name;
             if (it != after.end()) changed = *it;
             if (args.contains("graph")) {
                 if (const auto bad = world::read_scatter_graph_text(args["graph"].dump(), changed.graph)) {
                     return CommandResult::failure(*bad);
                 }
             } else if (it == after.end()) {
                 return CommandResult::failure("no scatter graph named \"" + name + "\": give `graph` to add it");
             }
             if (args.contains("new_name") && args["new_name"] != name) {
                 if (it == after.end()) return CommandResult::failure("no scatter graph named \"" + name + "\" to rename");
                 if (!users.empty()) return used("rename");
                 changed.name = args["new_name"].get<std::string>();
                 if (std::any_of(after.begin(), after.end(), [&](const world::ScatterSubgraph& g) { return g.name == changed.name; })) {
                     return CommandResult::failure("there is a scatter graph named \"" + changed.name + "\" already");
                 }
             }
             if (it != after.end()) {
                 *it = changed;
             } else {
                 if (after.size() >= world::k_max_scatter_subgraphs) {
                     return CommandResult::failure("a scene has at most " + std::to_string(world::k_max_scatter_subgraphs) +
                                                   " scatter graphs");
                 }
                 after.push_back(changed);
             }
             if (const auto bad = check_with_library(state.scene.scatter, after)) return CommandResult::failure(*bad);
             record_all(state, context, state.scene.scatter, state.scene.scatter_graphs, state.scene.scatter, after);
             state.scene.scatter_graphs = std::move(after);
             const auto now = std::find_if(state.scene.scatter_graphs.begin(), state.scene.scatter_graphs.end(),
                                           [&](const world::ScatterSubgraph& g) { return g.name == changed.name; });
             return CommandResult::success(subgraph_json(state, *now));
         }});

    add(registry,
        {"get_scatter_subgraphs",
         "Lists the graphs of the scene's scatter library (set_scatter_subgraph): each one's `name`, `graph` and "
         "`used_by` (the layers and graphs running it themselves).",
         Json{{"type", "object"}, {"additionalProperties", false}},
         true,
         [&state](const Json&, CommandContext&) {
             Json graphs = Json::array();
             for (const world::ScatterSubgraph& g : state.scene.scatter_graphs) graphs.push_back(subgraph_json(state, g));
             return CommandResult::success({{"graphs", std::move(graphs)}});
         }});

    Json roles = Json::object();
    for (const char* role : {"trees", "bushes", "rocks", "grass", "reeds", "flowers", "roots", "sticks", "pebbles"}) {
        roles[role] = {{"type", "array"}, {"items", item_schema()}, {"minItems", 1}, {"maxItems", world::k_max_scatter_items}};
    }
    Json biome_area = layer_properties()["area"];
    biome_area["description"] = "Only within this rectangle (an area node in each graph; the dense layers' own "
                                "area). Null or left out: everywhere.";
    Json biome_outline = layer_properties()["outline"];
    biome_outline["description"] = "The graph layers only inside this outline, 3 or more [x, z] points (an outline "
                                   "node in each graph, the dense layers' own outline; inside `area` too when both "
                                   "are given).";
    Json biome_names = Json::array();
    for (const std::string_view b : scatter_biome_names()) biome_names.push_back(std::string(b));
    add(registry,
        {"add_scatter_biome",
         "Adds a ready-made set of scatter layers for a biome, from the items you give by role (each a list of "
         "items as add_scatter_layer's): forest (trees, bushes, rocks, grass, flowers: trees in clumps on gentle "
         "dry ground kept apart, bushes and rocks clear of them), meadow (trees, bushes, rocks, grass, flowers: "
         "lone trees, sparse bushes, thick grass), riverbank (trees, bushes, reeds, rocks, grass, flowers: trees "
         "and bushes in a band by the water, reeds and stones along lakes' shores and rivers' banks (not the "
         "sea's); needs water: create_water) or "
         "rocky_slope (rocks, trees, bushes, grass, flowers: rocks on steep ground, sparse trees between) or "
         "trailside (rocks, roots, sticks, pebbles: along the ground recipe's paths, stones and roots at their "
         "edges, sticks and pebbles on the verge, none on the surface; followed live as a path moves; needs a path step). A role "
         "left out has no layer. Grass and flowers are dense layers (grown on the GPU about the camera; meshes or "
         "shapes only; at most 16 items over all the scene's dense layers, more refused), kept out of water "
         "(keep_out_of_water: lakes, rivers, the sea). `area` and `outline` hold every layer. The layers are "
         "named \"<prefix>_<role>\" (prefix default: the preset's name) and placed "
         "by graphs whose shared rules are graphs of the scene's library (biome/gentle_ground, biome/steep_ground, "
         "biome/thin_by_noise, biome/dry_land, biome/near_water), added when missing (ones there are "
         "kept: edit them with set_scatter_subgraph and every biome layer follows). Undoable as one.",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"required", {"preset", "items"}},
              {"properties",
               {{"preset", {{"enum", biome_names}}},
                {"prefix", {{"type", "string"}, {"minLength", 1}, {"maxLength", 64}}},
                {"items", {{"type", "object"}, {"additionalProperties", false}, {"properties", roles},
                           {"description", "Items by role (trees, bushes, rocks, grass, reeds, flowers, roots, sticks, pebbles): those of the preset."}}},
                {"seed", {{"type", "integer"}, {"minimum", 0}, {"maximum", 1000000},
                          {"description", "Another seed, other points. Default 1."}}},
                {"area", biome_area},
                {"outline", biome_outline}}}},
         false,
         [&state](const Json& args, CommandContext& context) {
             const std::string preset = args["preset"].get<std::string>();
             const std::string prefix = args.value("prefix", preset);
             std::map<std::string, std::vector<ScatterItem>> items;
             for (const auto& [role, list] : args["items"].items()) {
                 ScatterLayer holder; // (items read as a layer's)
                 holder.name = role;
                 if (std::string bad = apply_layer(Json{{"items", list}}, holder, state); !bad.empty()) {
                     return CommandResult::failure(role + ": " + bad);
                 }
                 items[role] = std::move(holder.items);
             }
             ScatterBiomeBounds bounds;
             {
                 ScatterLayer holder; // (area and outline read as a layer's)
                 holder.name = "area";
                 holder.items = {ScatterItem{}};
                 Json where = Json::object();
                 for (const char* key : {"area", "outline"}) {
                     if (args.contains(key)) where[key] = args[key];
                 }
                 if (std::string bad = apply_layer(where, holder, state); !bad.empty()) return CommandResult::failure(bad);
                 bounds.area = holder.area;
                 bounds.outline = holder.outline;
             }
             ScatterBiome biome;
             if (auto bad = make_scatter_biome(preset, prefix, items, args.value("seed", 1u), bounds, biome)) {
                 return CommandResult::failure(*bad);
             }
             // Dense layers' items are drawn up to k_max_dense_scatter_kinds over them all: no more.
             usize dense_items = 0;
             for (const ScatterLayer& l : state.scene.scatter) dense_items += l.dense ? l.items.size() : 0;
             usize adding = 0;
             for (const ScatterLayer& l : biome.layers) adding += l.dense ? l.items.size() : 0;
             if (dense_items + adding > world::k_max_dense_scatter_kinds) {
                 return CommandResult::failure(
                     "the biome's dense layers (grass, flowers) have " + std::to_string(adding) + " items and the scene's " +
                     std::to_string(dense_items) + ": at most " + std::to_string(world::k_max_dense_scatter_kinds) +
                     " over all dense layers are drawn (give fewer, or leave grass or flowers out)");
             }
             Layers layers = state.scene.scatter;
             if (layers.size() + biome.layers.size() > world::k_max_scatter_layers) {
                 return CommandResult::failure("a scene has at most " + std::to_string(world::k_max_scatter_layers) +
                                               " scatter layers");
             }
             Json added = Json::array();
             for (const ScatterLayer& l : biome.layers) {
                 if (find(layers, l.name) != nullptr) {
                     return CommandResult::failure("there is a scatter layer named \"" + l.name + "\" already: give another prefix");
                 }
                 added.push_back(l.name);
             }
             layers.insert(layers.end(), biome.layers.begin(), biome.layers.end());
             Graphs graphs = state.scene.scatter_graphs;
             Json graphs_added = Json::array();
             for (const world::ScatterSubgraph& g : biome.graphs) {
                 if (std::any_of(graphs.begin(), graphs.end(), [&](const world::ScatterSubgraph& h) { return h.name == g.name; })) continue;
                 graphs.push_back(g);
                 graphs_added.push_back(g.name);
             }
             if (const auto bad = check_with_library(layers, graphs)) return CommandResult::failure(*bad);
             record_all(state, context, state.scene.scatter, state.scene.scatter_graphs, layers, graphs);
             state.scene.scatter = std::move(layers);
             state.scene.scatter_graphs = std::move(graphs);
             return CommandResult::success({{"layers", std::move(added)}, {"graphs_added", std::move(graphs_added)}});
         }});

    add(registry,
        {"set_far_scatter",
         "Far scatter: past where the layers' placements are drawn one by one (2 km), each cell's are one block of "
         "data (how high they stand, how much ground they cover and their colour, by 8 m squares; nothing kept of "
         "each), made on a worker thread and shown by the voxel far field, so forests reach the horizon for no "
         "instance. Nearer cells the scatter's instance budget leaves out (in get_scatter's `cells_cut_short`) are "
         "tiles too, and the far field then begins just before the nearest of them: every small still thing past "
         "that is voxels, not its mesh. `on` (default true), `radius` (metres from the camera, 0 to 16384; default 8192). View only, not "
         "saved. Returns get_scatter's `far`: `on`, `radius`, `tiles` (cells held), `points` (placements they stand "
         "for), `groups`, `building` (0 when all are made), `made`, `left_out`, `far_field_from` (the distance the far "
         "field is held to begin by while tiles are held, through the air; null: none) and `budget_edge` (metres to the nearest cell the "
         "budget left to the tiles; null: none).",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"properties", {{"on", {{"type", "boolean"}}}, {"radius", number(0, FarScatter::k_max_radius, "Metres. Default 8192.")}}}},
         false,
         [&state](const Json& args, CommandContext&) {
             if (state.far_scatter == nullptr) return CommandResult::failure("far scatter is not available");
             FarScatter& canopies = *state.far_scatter;
             if (args.contains("radius")) {
                 const double radius = args["radius"].get<double>();
                 if (!std::isfinite(radius) || radius < 0.0 || radius > FarScatter::k_max_radius)
                     return CommandResult::failure("radius is 0 to 16384 metres");
                 canopies.radius = radius;
             }
             canopies.on = args.value("on", canopies.on);
             return CommandResult::success(far_json(canopies));
         }});
}

} // namespace giant::editor
