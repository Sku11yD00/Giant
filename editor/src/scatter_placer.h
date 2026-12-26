// The scene's scatter layers (world/scatter.h) placed over its ground,
// cell by cell, on worker threads (AGENTS.md rule 9): a cell is placed
// again when its tile or a neighbour's changes (the placements read the
// ground a little past the cell) or the layers change, and its new
// placements swap in whole, so a frame never waits and a cell never shows
// half its points. Only cells within `radius` of the camera are placed,
// nearest first, and all of them together hold at most max_instances
// instances (a kit item counts its pieces, a file in parts its parts): a cell arriving over it takes
// room from farther cells, and cells cut short try again when room frees.
// scene_frame draws them with the cell's entities.
#pragma once

#include "more_workers.h"
#include "scatter_world.h"

#include "giant/core/jobs.h"
#include "giant/world/scatter.h"
#include "giant/world/scatter_graph.h"
#include "giant/world/scene.h"
#include "giant/world/terrain_brush.h"

#include <deque>
#include <memory>
#include <mutex>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace giant::editor {

class MeshLibrary;

struct ScatterStats {
    u32 cells = 0;      // with placements
    u64 points = 0;     // placements in all
    u64 instances = 0;  // what they draw (a kit item's pieces, a file's parts, each)
    u32 building = 0;   // cells waiting to be placed, or being placed
    u32 cut_short = 0;  // cells cut short or left out (k_max_instances_per_cell, max_instances)
    u64 placed = 0;     // cells placed, ever
    u64 repainted = 0;  // cells given new grime where they stand, ever
    u64 unchanged = 0;  // of them, placed again just as they were drawn (nothing drawn again), ever
    u64 discarded = 0;  // placements made and not wanted by the time they came (a newer one was on its way), ever
};

class ScatterPlacer {
public:
    using Layers = std::vector<world::ScatterLayer>;
    // A cell's placements and the layers they were made from (their items).
    struct Cell {
        std::shared_ptr<const Layers> layers;
        std::vector<world::ScatterPoint> points;
        std::vector<u32> weights; // instances a point of each item was counted as, the layers' items in a row
        u64 instances = 0; // what they draw
        u64 serial = 0;    // another for each placement swapped in (never 0)
    };
    // A cell's instances at most (one swaps in whole, in a frame: about
    // 1.5 ms; a layer at 0.5 m spacing fills one).
    static constexpr usize k_max_instances_per_cell = 1u << 14;

    // A cell's points (with `weights[first[layer] + item]` instances each) kept under `most` instances
    // alike over all its layers and all its ground: those whose places hash under `below` (spot_hash),
    // `below` lowered to the hash of the first left out when they come to more (so it is called again as
    // each layer's points are added, and those it left out stay out). A full cell is evenly thinner,
    // never its first layers whole and its later ones gone, nor its first rows whole and the rest bare.
    // Returns the instances kept.
    static u64 thin_to(std::vector<world::ScatterPoint>& points, const std::vector<u32>& weights,
                       const std::vector<u32>& first, u64 most, u64& below);
    static u64 spot_hash(const world::ScatterPoint& p); // (the same every time for the same place and layer)

    ScatterPlacer();
    ~ScatterPlacer();
    ScatterPlacer(const ScatterPlacer&) = delete;
    ScatterPlacer& operator=(const ScatterPlacer&) = delete;

    // Once a frame, after the terrain's changes were taken (`changes`, from
    // TerrainMeshes::last_changes) and `camera` was set: looks at the
    // layers (compared with the last frame's) and the cells to place again
    // (at most looks_per_frame), starts placements (cells_in_flight at
    // once), and swaps in finished ones (at most instances_per_frame
    // instances, and one cell at least).
    void update(const world::Scene& scene, const world::TerrainChanges& changes);
    // The cell's placements drawn now (none: no points).
    const Cell* find(world::CellCoord cell) const;
    // Cells whose placements changed since the last call.
    std::vector<world::CellCoord> take_changed();
    // Every cell with placements.
    std::vector<world::CellCoord> cells() const;
    // The world the graphs read, as the placer has it (far scatter reads it too).
    const ScatterWorld& world() const { return m_world; }
    // Blocks until every cell is placed (tests and tools; never in a frame).
    // `changes` as for update (what the terrain changed since the last update).
    void finish(const world::Scene& scene, const world::TerrainChanges& changes);

    ScatterStats stats() const;

    // Stomps while simulating (roads piece 6): what lies where a dent pressed the ground down at
    // least crush_depth times its scale (the dents' lowering there added up) is crushed, gone from
    // its cell; the rest is placed again on the dented ground (its tile changed), sinking with it.
    // Trees are not crushed (they fall: sim::Forest), nor kits (buildings, fences). The dents are
    // kept until clear_crush (a stop, a new run or scene), and the cells they reach are placed
    // again, as are those when they go. At most k_max_crushers are kept; past that a run's dents
    // crush nothing more (dropping old ones would bring back what they crushed).
    struct Crusher {
        world::Dent dent;
        double x = 0.0, z = 0.0;
    };
    void crush(std::span<const Crusher> dents);
    void clear_crush();
    usize crushers() const { return m_crushers.size(); }
    std::span<const Crusher> crusher_list() const { return m_crushers; }
    // The layers as placed (placed_layers of the scene's), or none before the first update.
    std::span<const world::ScatterLayer> layers() const {
        return m_layers ? std::span<const world::ScatterLayer>(*m_layers) : std::span<const world::ScatterLayer>();
    }
    bool crush_full() const { return m_crush_full; } // dents past k_max_crushers this run crushed nothing
    float crush_depth = 0.25f; // metres of ground pressed down, per unit of a point's scale
    static constexpr usize k_max_crushers = 16384; // (over two hours of footprints at two a second)
    // Whether a cell is near enough to be placed (its centre within `radius` of the camera), and that distance squared.
    bool in_range(world::CellCoord cell) const;
    double distance2(world::CellCoord cell) const;
    // Whether the cell is in range with nothing drawn because the budget (max_instances) had no room for it.
    bool left_out(world::CellCoord cell) const { return m_cut_short.contains(cell) && !m_cells.contains(cell); }
    // The same of a cell known to have nothing drawn (find() gave none).
    bool left_out_bare(world::CellCoord cell) const { return m_cut_short.contains(cell); }
    // How far the nearest cell left out is (its centre, metres); infinity when none is. As of now: asked
    // once a frame (a pass over the cells cut short, a few thousand at most).
    double left_out_from() const;
    u64 instances() const { return m_instances; } // what the cells draw now
    // The files loaded: one in parts draws several instances a point (set before update; null: all one).
    const MeshLibrary* meshes = nullptr;
    DVec3 camera{};        // where the camera is (set before update)
    double radius = 2048.0; // metres from the camera to a cell's centre, at most, for it to be placed
    u64 max_instances = 1u << 19;
    u32 looks_per_frame = 256;
    u32 cells_in_flight = k_cells_in_flight;
    // Threads that place beside the two that always do, while above zero (a
    // game's loading screen: MoreWorkers::for_loading).
    u32 more_workers = 0;
    u64 handed_to_more_workers() const { return m_more.handed(); } // placements given to them, ever (tests)
    usize instances_per_frame = k_instances_per_frame; // every part of the renderer looks at each one the frame it arrives
    // In play, and behind a game's loading screen (nothing is played there: a frame may take
    // what it takes).
    static constexpr u32 k_cells_in_flight = 4, k_loading_cells_in_flight = 128;
    static constexpr usize k_instances_per_frame = 4096, k_loading_instances_per_frame = 1u << 16;

private:
    // How many instances a point of the item is: a kit's pieces, a file's parts, or one.
    u32 draws_of(const world::Scene& scene, const world::ScatterItem& item) const;
    struct Placed {
        Cell cell;
        u64 key = 0; // layers and ground it was made from
    };
    struct Result {
        world::CellCoord cell;
        u64 serial = 0;
        u64 key = 0;
        Cell placed;
        std::vector<u32> first; // (Cell::weights')
        bool cut_short = false; // by the budget (max_instances)
        bool capped = false;    // by k_max_instances_per_cell
    };

    void want(world::CellCoord cell, bool first = false);
    void want_around(world::CellCoord cell);
    void bring_forward(); // the cells wanted first (m_front) to the queue's front, nearest first
    u64 key_of(const world::Terrain& terrain, world::CellCoord cell) const;
    void drop_all();
    // Gives the cells placed the layers' newest grime, nearest first, `room` instances a frame (one cell
    // at least): drawn anew where they stand, nothing placed.
    void repaint(usize room);
    // Whether a cell made from `from` is one m_layers makes, but for grime (it may take m_layers).
    bool only_grime_differs(const Layers& from) const;
    static bool same_drawn(const Placed& now, const Result& r);
    static bool out_of_reach(const world::ScatterLayer& l, double distance2); // past its draw_distance
    double reach_distance2(world::CellCoord cell) const; // to the camera's cell, centre to centre (squared)
    void remove(world::CellCoord cell);
    double farthest2() const; // of the cells placed (squared; -1: none)

    std::shared_ptr<const Layers> m_layers = std::make_shared<const Layers>();
    // What of the world the layers' graphs look at (rivers, paths, lakes, places), made on a worker.
    ScatterWorld m_world;
    u64 m_world_serial = 0; // its serial as last looked at
    u64 m_layers_serial = 1;
    u64 m_terrain = 0; // the terrain's identity, as last seen
    u64 m_serial = 0;
    u64 m_placed_count = 0;
    u64 m_unchanged = 0;
    u64 m_repainted = 0;
    u64 m_discarded = 0;
    u64 m_instances = 0; // in m_cells
    world::CellCoord m_camera_cell{0, 0};
    double m_radius = -1.0; // as last seen
    u64 m_max_instances = 0; // as last seen
    u64 m_kits = 0;         // what a point of each item draws (draws_of), as last seen
    bool m_freed = false;   // room freed this frame
    std::unordered_map<world::CellCoord, Placed, world::CellCoordHash> m_cells;
    std::vector<Crusher> m_crushers;
    bool m_crush_full = false;
    std::unordered_map<world::CellCoord, u64, world::CellCoordHash> m_crushed; // cell: the newest dent reaching it
    u64 m_crush_serial = 0;
    std::unordered_set<world::CellCoord, world::CellCoordHash> m_cut_short; // by the budget, or left out: retried
    std::unordered_set<world::CellCoord, world::CellCoordHash> m_capped;    // by the cell cap: not retried
    std::deque<world::CellCoord> m_queue;
    std::unordered_set<world::CellCoord, world::CellCoordHash> m_queued;
    std::vector<world::CellCoord> m_front; // wanted first this frame (bring_forward)
    struct Flight {
        u64 serial = 0;
        u64 key = 0;
    };
    std::unordered_map<world::CellCoord, Flight, world::CellCoordHash> m_wanted; // the newest placement in flight
    std::deque<Result> m_arrived;
    std::deque<world::CellCoord> m_repaint; // cells still to take the newest grime (repaint)
    std::vector<world::CellCoord> m_changed;
    u32 m_in_flight = 0;

    std::mutex m_mutex; // protects m_done
    std::vector<Result> m_done;
    WaitGroup m_jobs_done;
    JobSystem m_jobs{2};
    MoreWorkers m_more; // last two: destroyed (finishing their jobs) first
};

} // namespace giant::editor
