// Roadside props stood along the ground recipe's trails and roads: each
// path step's rules (world/road_props.h: poles with wires, signs, guard
// rails on bends and drops) worked out into places, kept by the cell they
// stand in, and drawn with that cell as the pieces of the kit each names.
// Made again only for a path whose line, rules or changed props differ
// (and, for rules reading the ground, when the ground under it changed
// while not simulating: a stomp does not make a guard rail appear).
//
// Placement and drawing only: a prop has no body of its own.
#pragma once

#include "giant/core/math.h"
#include "giant/core/types.h"
#include "giant/world/cell.h"
#include "giant/world/ground_recipe.h"
#include "giant/world/road_props.h"
#include "giant/world/roads.h"
#include "giant/world/terrain.h"

#include <span>
#include <string>
#include <unordered_map>
#include <vector>

namespace giant::editor {

struct RoadProp {
    double x = 0.0, z = 0.0;
    float yaw = 0.0f;  // radians about up, as world::RoadPropPlace's
    u32 kit = 0;       // RoadProps::kit_name
    u32 step = 0;      // the recipe step it belongs to
    u32 rule = 0, slot = 0;
    float along = 0.0f;
    bool left = false;
    bool changed = false; // by hand
    // Guards (bends, drops): the length along the road each spans; it tips with the ground under
    // its two ends, so a rail follows a slope instead of climbing it in steps. 0: stands upright.
    float span = 0.0f;
    float stretch = 1.0f; // its kit along x, so rails meet round a bend
};

// A wire from one prop to the next: its ends' places on the ground, hung `height` metres over
// each, sagging `sag` of the span.
struct RoadPropWire {
    double ax = 0.0, az = 0.0, bx = 0.0, bz = 0.0;
    float height = 8.0f, sag = 0.03f;
};

struct RoadPropsStats {
    u64 props = 0, wires = 0, cells = 0;
    u64 changed = 0;      // props changed by hand
    u64 makes = 0;        // paths worked out again since the start
    double make_ms = 0.0; // the last making's
};

class RoadProps {
public:
    // Once a frame.
    void update(const world::GroundRecipe& recipe, const world::Terrain& terrain, const world::TerrainChanges& changed,
                bool simulating);
    // A cell's props and the wires starting in it (appended).
    void on(world::CellCoord cell, std::vector<const RoadProp*>& props, std::vector<const RoadPropWire*>& wires) const;
    bool any(world::CellCoord cell) const { return m_cells.count(cell) != 0; }
    template <typename F> void each_cell(F&& f) const {
        for (const auto& [c, cell] : m_cells) f(c);
    }
    const std::string& kit_name(u32 kit) const { return m_kits[kit]; }
    // Whether any prop stands a kit named in `kits`.
    bool uses(std::span<const std::string> kits) const;
    // Cells whose props changed since the last call.
    std::vector<world::CellCoord> take_changed();
    RoadPropsStats stats() const { return m_stats; }
    // The props of a recipe step, along it (a command's list).
    std::vector<RoadProp> of_step(u32 step) const;

    static constexpr u32 k_wire_points = 9;      // a wire's line: 8 straight pieces
    static constexpr float k_wire_width = 0.03f; // metres

private:
    std::vector<world::SurfacedPath> m_roads; // every trail and road (props keep off the others)
    struct Path {
        u32 step = 0;
        std::vector<world::RecipePathPoint> points;
        std::vector<world::RoadPropRule> rules;
        std::vector<world::RoadPropChange> changes;
        bool reads_ground = false;
        double x0 = 0.0, z0 = 0.0, x1 = 0.0, z1 = 0.0;
        std::vector<RoadProp> props;
        std::vector<RoadPropWire> wires;
    };
    struct Cell {
        std::vector<std::pair<u32, u32>> props, wires; // (path, index)
        // The other cells whose wires end here (their far poles stand on this ground).
        std::vector<world::CellCoord> wires_from;
        u64 look = 0; // a hash of what stands here (order aside): cells alike are not drawn again
    };
    void make(Path& path, const world::RecipeStep& step, const world::Terrain& terrain, const world::RoadPropRoads& roads);
    void bin();
    u32 kit_index(std::string_view name);

    std::vector<Path> m_paths;
    std::vector<std::string> m_kits;
    std::unordered_map<world::CellCoord, Cell, world::CellCoordHash> m_cells;
    std::vector<world::CellCoord> m_changed;
    bool m_ground_stale = false; // the ground changed while simulating under a path reading it
    RoadPropsStats m_stats;
};

} // namespace giant::editor
