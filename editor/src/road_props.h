// Roadside props stood along the ground recipe's trails and roads: each
// path step's rules (world/road_props.h: poles with wires, signs, guard
// rails on bends and drops) worked out into places, kept by the cell they
// stand in, and drawn with that cell as the pieces of the kit each names.
//
// Worked out in chunks of 256 m of path, a few a frame within a budget
// (nearest the camera first), so neither a long road nor ground streaming
// in under one costs a frame its time (rule 9). A chunk is made again when
// its path, rules or changed props differ, another road comes near it, or,
// for rules reading the ground (drops), ground under it comes in; ground
// dented while simulating is looked at again when the run is over: a stomp
// does not make a guard rail appear.
//
// Placement and drawing only: those something may strike are made solid by road_bodies.h.
#pragma once

#include "giant/core/math.h"
#include "giant/core/types.h"
#include "giant/geometry/mesh.h"
#include "giant/render/renderer.h"
#include "giant/world/cell.h"
#include "giant/world/ground_recipe.h"
#include "giant/world/road_props.h"
#include "giant/world/roads.h"
#include "giant/world/scene.h"
#include "giant/world/terrain.h"

#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace giant::editor {

struct RoadProp {
    double x = 0.0, z = 0.0;
    float yaw = 0.0f;  // radians about up, as world::RoadPropPlace's
    u32 kit = 0;       // RoadProps::kit_name
    u32 path = 0;      // its path, a number kept while the path is (not the step's index)
    u32 rule = 0, slot = 0;
    world::EntityId id = 0; // road_prop_id
    float along = 0.0f;
    bool left = false;
    bool changed = false; // by hand
    // Guards (bends, drops): the length along the road each spans; it tips with the ground under
    // its two ends, so a rail follows a slope instead of climbing it in steps. 0: stands upright.
    float span = 0.0f;
    float stretch = 1.0f; // its kit along x, so rails meet round a bend
};

// Where a prop's kit stands on the ground as it is (a guard tipped with it); none: no ground there.
std::optional<world::Transform> road_prop_transform(const RoadProp& prop, const world::Terrain& terrain);

// A wire from one prop to the next: the props' places, and how far from each it hangs (across
// the road, along the prop's arm), `height` metres over the ground at the prop, sagging `sag` of
// the span.
struct RoadPropWire {
    double ax = 0.0, az = 0.0, bx = 0.0, bz = 0.0;
    float aox = 0.0f, aoz = 0.0f, box = 0.0f, boz = 0.0f;
    float height = 8.0f, sag = 0.03f;
    world::EntityId a = 0, b = 0; // the props it hangs from
    u32 strand = 0;               // which of the wires between them
};
// Its id as a guest of the scene, once a prop it hangs from is down (road_bodies.h): the same as long as its props are.
world::EntityId road_wire_id(const RoadPropWire& wire);
// Where its two ends are held on the ground as it is; none: no ground there.
std::optional<std::pair<DVec3, DVec3>> road_wire_ends(const RoadPropWire& wire, const world::Terrain& terrain);

// What draws a wire hanging between two whole props: one mesh a metre from end to end along x (its middle at the
// origin), sagging under it, stretched evenly to its span by its instance, and hanging in the wind (prepare_mesh's
// `top` under 0). Wires of nearly one sag and thickness share it: a road's all do.
geometry::TriangleMesh road_wire_mesh(float sag, float thin); // both shares of the span
class RoadWireMeshes {
public:
    // Without a renderer (tests of the scene alone) there are none.
    explicit RoadWireMeshes(render::Renderer* renderer) : m_renderer(renderer) {}
    render::MeshId of(float sag, double span);
    usize count() const { return m_made.size(); }
    static constexpr usize k_most = 256; // (past it the nearest made is taken)

private:
    render::Renderer* m_renderer;
    std::map<std::pair<i32, i32>, render::MeshId> m_made; // by sag and thickness, in steps
};

// A prop's id as a guest of the scene (world::Scene::put_guest): from its road's name (road_edit.h path_names), its
// rule and its slot, so it is the same one after a save and a load.
world::EntityId road_prop_id(u64 road, u32 rule, u32 slot);
u64 road_name_key(std::string_view name);

struct RoadPropsStats {
    u64 props = 0, wires = 0, cells = 0;
    u64 changed = 0;      // props changed by hand
    u64 makes = 0;        // chunks worked out since the start
    u64 waiting = 0;      // chunks waiting to be
    double make_ms = 0.0; // the last update that made any: what it took
};

class RoadProps {
public:
    // Once a frame. Chunks are made for `budget_ms` (at least one; an edited recipe gets
    // k_edit_budget_ms the same frame), all of them when it is 0 (a loading screen, tests).
    void update(const world::GroundRecipe& recipe, const world::Terrain& terrain, const world::TerrainChanges& changed,
                bool simulating, const DVec3& camera = {}, double budget_ms = 0.0);
    // A cell's props and the wires starting in it (appended).
    void on(world::CellCoord cell, std::vector<const RoadProp*>& props, std::vector<const RoadPropWire*>& wires) const;
    bool any(world::CellCoord cell) const { return m_cells.count(cell) != 0; }
    usize cells() const { return m_cells.size(); }
    // How a cell's props are drawn: 0 whole; 1 (past k_near) without the pieces too thin to see
    // there; 2 (past k_middle) only the big ones, and no wires.
    u32 level(world::CellCoord cell) const;
    static constexpr double k_near = 320.0, k_middle = 800.0; // metres from the camera
    template <typename F> void each_cell(F&& f) const {
        for (const auto& [c, cell] : m_cells) f(c);
    }
    const std::string& kit_name(u32 kit) const { return m_kits[kit]; }
    // Whether any prop (in `cell`) stands a kit named in `kits`.
    bool uses(std::span<const std::string> kits) const;
    bool uses(world::CellCoord cell, std::span<const std::string> kits) const;
    // Cells whose props changed since the last call.
    std::vector<world::CellCoord> take_changed();
    const RoadPropsStats& stats() const { return m_stats; }
    // The cells wires come to the prop `id`, standing in `cell`, from (appended): a wire is drawn with the cell it starts in.
    void wired_from(world::CellCoord cell, world::EntityId id, std::vector<world::CellCoord>& out) const;
    // Whether any rule hangs wires from props of this kit (or did).
    bool carries_wires(const std::string& kit) const;
    // The props of a recipe step, along it, as made so far.
    std::vector<RoadProp> of_step(u32 step) const;
    // The recipe step a prop's path is (RoadProp::path).
    std::optional<u32> step_of(u32 path) const;

    static constexpr float k_wire_width = 0.03f; // metres
    static constexpr double k_chunk = 256.0;     // metres of path
    static constexpr double k_budget_ms = 0.3;
    static constexpr double k_edit_budget_ms = 4.0;
    static constexpr usize k_levels_a_frame = 4; // cells drawn anew for their distance

private:
    struct Box {
        double x0 = 1e300, z0 = 1e300, x1 = -1e300, z1 = -1e300;
        void add(double x, double z, double reach = 0.0);
        void add(const Box& o);
        bool touches(const Box& o) const { return x0 <= o.x1 && x1 >= o.x0 && z0 <= o.z1 && z1 >= o.z0; }
        double distance2(double x, double z) const;
    };
    struct Path;
    struct Chunk {
        Path* path = nullptr;
        double from = 0.0, to = 0.0; // metres along the path
        Box ground;                  // what its rules and its props' feet and wires may read
        bool queued = false;
        bool stale = false; // its ground dented while simulating
        std::vector<RoadProp> props;
        std::vector<RoadPropWire> wires;
        std::vector<std::pair<world::CellCoord, u64>> looks; // per cell: a hash of what stands there
    };
    struct Path {
        u32 id = 0;
        u32 step = 0;
        u64 name = 0;       // road_name_key
        std::string called; // the step's own name
        std::vector<world::RecipePathPoint> points;
        std::vector<world::RoadPropRule> rules;
        std::vector<world::RoadPropChange> changes;
        bool reads_ground = false;
        std::vector<world::RecipePathSample> line;
        std::vector<std::unique_ptr<Chunk>> chunks;
    };
    struct Cell {
        std::vector<const Chunk*> chunks;
        u32 level = 0;
    };

    bool follow(const world::GroundRecipe& recipe, const world::Terrain& terrain); // whether anything differed
    void lay_out(Path& path); // its line's chunks, all to be made
    void ground_box(Chunk& chunk);
    void read_changes(const world::Terrain& terrain, const world::TerrainChanges& changed, bool simulating);
    void queue(Chunk& chunk);
    void make(Chunk& chunk, const world::Terrain& terrain);
    void drop(Path& path); // its chunks' props gone
    void unlist(const Chunk& chunk, world::CellCoord cell);
    void levels(const DVec3& camera, bool all);
    u32 level_at(world::CellCoord cell, const DVec3& camera, u32 now) const;
    u32 kit_index(std::string_view name);

    std::vector<world::SurfacedPath> m_roads; // every trail and road (props keep off the others)
    std::optional<world::RoadPropRoads> m_taken;
    std::vector<std::unique_ptr<Path>> m_paths;
    u32 m_next_id = 1;
    std::vector<Chunk*> m_queue;
    std::vector<std::string> m_kits;
    std::vector<u8> m_wired_kits; // by kit: carries_wires
    std::unordered_map<world::CellCoord, Cell, world::CellCoordHash> m_cells;
    std::unordered_set<world::CellCoord, world::CellCoordHash> m_present; // ground there when last looked, near chunks
    std::vector<world::CellCoord> m_changed;
    DVec3 m_camera{1e30, 0.0, 1e30}; // where the levels were last all worked out from
    DVec3 m_camera_now{};
    bool m_any_stale = false;
    RoadPropsStats m_stats;
};

} // namespace giant::editor
