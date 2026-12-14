// Biome presets (add_scatter_biome): ready-made sets of scatter layers, a forest, a meadow, a
// riverbank, a rocky slope, built from graphs whose shared rules are graphs of the scene's
// library (world::ScatterSubgraph, named "biome/..."), so changing one changes every layer
// running it. The user gives the items, by role (trees, bushes, rocks, grass, reeds, flowers);
// a role left out has no layer. Grass and flowers are dense layers (grown on the GPU about the
// camera), the rest placed per cell at spacings a forest of meshes can afford.
#pragma once

#include "giant/core/types.h"
#include "giant/world/scene.h"

#include <map>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace giant::editor {

// Where a biome goes. Its graph layers keep inside `area` and `outline` (3 or more points; none:
// everywhere); its dense layers cannot be held so (they grow about the camera by their own rules),
// but keep to ground above `dry_above` metres when given (the lowest lake or sea's level, a little
// over).
struct ScatterBiomeBounds {
    std::optional<world::ScatterArea> area;
    std::vector<world::GroundPoint> outline;
    std::optional<float> dry_above;
};

struct ScatterBiome {
    std::vector<world::ScatterLayer> layers;    // in the order they go in the scene, each "<prefix>_<role>"
    std::vector<world::ScatterSubgraph> graphs; // the library graphs they run, as the preset makes them
};

// The presets, by name.
std::span<const std::string_view> scatter_biome_names();
// A preset's roles, in the order its layers come (empty: no such preset).
std::vector<std::string_view> scatter_biome_roles(std::string_view biome);
// The layers of preset `biome` for the roles in `items` (each 1 to 64 items), named "<prefix>_<role>", their
// seeds from `seed`, within `bounds`. A graph node keeping clear of a role left out is left out with it. What is
// wrong (no such preset, a role it has not, no items), or none. Not checked here: the caller checks
// the layers against the scene's library with the presets' graphs added (world::check_scatter_layer).
std::optional<std::string> make_scatter_biome(std::string_view biome, std::string_view prefix,
                                              const std::map<std::string, std::vector<world::ScatterItem>>& items, u32 seed,
                                              const ScatterBiomeBounds& bounds, ScatterBiome& out);

} // namespace giant::editor
