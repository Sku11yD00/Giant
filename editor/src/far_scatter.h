// Far scatter: past where the scatter layers' placements are drawn one by
// one (ScatterPlacer::radius), a cell's are one block of data, its canopy
// (world::Canopy), with nothing kept of each: made on a worker thread from
// the layers and the ground (AGENTS.md rule 9), given to the renderer as a
// far tile (render::FarTile) and shown by the voxel far field. So a forest
// reaches `radius` (8 km) for no instance: nothing to cull, stream in or
// plan shadows for, about 0.6 KB a cell that has anything on it.
//
// The ground a canopy is read from: the far ground's coarse chunks where
// the world is streamed (level 1's, 16 m between heights, else level 2's),
// else the scene's own tiles. Cells are worked in groups of 8 x 8 (a
// level-1 chunk): a group is made again when the layers, the items' shapes
// or its ground change. A few groups are looked at a frame (a sweep of the
// square about the camera), and of those waiting the nearest is made first.
//
// Which cells are shown: those whose centre is past the placer's radius,
// out to `radius`, and those within it that the placer left out over its
// budget (ScatterPlacer::left_out: the canopy stands in, so a forest too
// dense to draw whole is trees as far as the budget reaches and tiles
// from there). The far field shows them from far_field_limit() on, which
// the frame's far_field_distance is held to: the placer's radius, or
// nearer when a cell within it is shown. Cells in a ring just inside the
// placer's radius (k_ring), and those it draws within as much of where
// its budget ends, have theirs made ahead and kept here, and the groups
// about that radius and that edge are looked at every frame: the frame the placer
// lets a cell go, its tile is handed over (and the frame it places one,
// the tile goes), so the voxels under it are built once, from one to the
// other, with no frame of bare ground between.
#pragma once

#include "far_ground.h"
#include "mesh_library.h"
#include "scatter_placer.h"
#include "texture_library.h"

#include "giant/core/jobs.h"
#include "giant/render/renderer.h"
#include "giant/world/scatter.h"
#include "giant/world/scatter_graph.h"

#include <deque>
#include <limits>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace giant::editor {

struct FarScatterStats {
    u32 tiles = 0;     // cells whose canopy the renderer was given (it holds them all but those in left_out)
    u32 groups = 0;    // groups of cells looked after
    u32 building = 0;  // groups waiting to be made, being made, or made and not yet all handed over
    u64 made = 0;      // groups made, ever
    u64 left_out = 0;  // tiles the renderer had no room for, ever (render::k_max_far_tiles)
    u64 points = 0;    // placements the tiles held stand for
};

// What each item of each layer is from afar: by its mesh's box (a kit: its
// pieces' together), its material's colour (times its texture's average
// once that is read) and, for a tree, a crown that lets some light through.
// Without a renderer, shapes are the built-in ones' own sizes.
using ScatterShapes = std::vector<std::vector<world::ScatterShape>>;
class ScatterShapeMaker {
public:
    ScatterShapes shapes(const world::Scene& scene, const render::Renderer* renderer, const MeshLibrary* meshes,
                         TextureLibrary* textures);
    // Whether the last shapes() met a base colour map still being read (its colour is to come).
    bool waiting() const { return m_waiting; }

private:
    struct Extent {
        float radius = 0.0f;
        float height = 0.0f;
    };
    struct Measured {
        Extent extent;
        usize vertices = 0; // what it was measured from (an id may be another file later)
        float reach = 0.0f;
    };
    Extent extent(render::MeshId mesh, const render::Renderer& renderer);
    // Of meshes measured, once each: a small one by its vertices, a large one by its clusters' bounds.
    std::unordered_map<render::MeshId, Measured> m_extents;
    std::unordered_map<std::string, Vec3> m_averages; // base colour maps' average colours, once read
    std::unordered_set<std::string> m_asked;           // items whose cut-outs' images were asked for
    bool m_waiting = false;
};

class FarScatter {
public:
    // Without a renderer (tests), canopies are made and counted only.
    explicit FarScatter(render::Renderer* renderer);
    ~FarScatter();
    FarScatter(const FarScatter&) = delete;
    FarScatter& operator=(const FarScatter&) = delete;

    // Once a frame, after the placer's and the far ground's updates.
    // `far_ground` may be null (no streamed world: the scene's own ground).
    void update(const world::Scene& scene, const ScatterPlacer& placer, const FarGround* far_ground, const DVec3& camera,
                const MeshLibrary* meshes, TextureLibrary* textures);
    // Blocks until every group is made and handed over (tests and tools; never in a frame).
    void finish(const world::Scene& scene, const ScatterPlacer& placer, const FarGround* far_ground, const DVec3& camera,
                const MeshLibrary* meshes, TextureLibrary* textures);

    // The distance (through the air) the far field must begin by for every
    // tile held to show whole: level, the placer's radius or the nearest
    // cell its budget left out, less half a cell's diagonal; and from over
    // the tiles their tops' depth below the camera as well. Infinite while
    // no tile is held.
    double far_field_limit() const { return m_limit; }
    // How far off (level, to its centre) the nearest cell the placer's budget left out is; infinity: none.
    double budget_edge() const { return m_budget_edge; }
    FarScatterStats stats() const;
    // The canopy held for a cell (tests, get_scatter): null when none.
    const world::Canopy* find(world::CellCoord cell) const;
    // The canopy made ahead for a cell the placer still draws (tests): null when none.
    const world::Canopy* find_ready(world::CellCoord cell) const;

    bool on = true;
    bool can_show = true; // whether anything shows the tiles (the voxel world and its far field are on): else as off
    double radius = 8192.0;      // metres from the camera to a cell's centre, at most (k_max_radius at most)
    u32 groups_per_frame = k_groups_per_frame; // looked at
    u32 groups_in_flight = k_groups_in_flight; // being made at once
    u32 tiles_per_frame = k_tiles_per_frame;   // handed to the renderer, about (whole groups; one at least): the bricks under them are built again
    // In play, and behind a game's loading screen (nothing is played there: a frame may take what it takes).
    static constexpr u32 k_groups_per_frame = 32, k_loading_groups_per_frame = 4096;
    static constexpr u32 k_groups_in_flight = 4, k_loading_groups_in_flight = 64;
    static constexpr u32 k_tiles_per_frame = 128, k_loading_tiles_per_frame = 2048;
    static constexpr double k_max_radius = 16384.0;
    static constexpr i32 k_group = 8; // cells a side (a level-1 far chunk)
    // How far inside the placer's radius a cell's canopy is made ahead (metres; a second of flight).
    static constexpr double k_ring = 96.0;

private:
    struct Group {
        u64 key = 0;       // what it was last made from (0: never)
        u64 wanted = 0;    // cells to have a canopy made for (bit j * 8 + i), as last looked at
        u64 show = 0;      // of those, cells whose canopy is the renderer's to show (the rest: made ahead)
        u64 current = 0;   // cells whose canopy (or none) was made from `key`
        u64 held = 0;      // of those, cells the renderer holds a tile for
        u64 ready = 0;     // and cells whose canopy is kept here (m_ready)
        u64 serial = 0;    // of the making under way (0: none)
        u64 scene_edits = 0; // the scene's terrain's edits (and one) that scene_hash is of (0: none)
        u64 scene_hash = 0;  // its tiles' versions under the group (0: none of them there)
        bool queued = false;
        // The highest any tile it held since it last held none reaches (metres, with room for the voxels
        // that show it): never under what its tiles reach now.
        float top = -std::numeric_limits<float>::infinity();
    };
    struct Result {
        world::CellCoord group;
        u64 serial = 0;
        u64 key = 0;
        u64 cells = 0;
        std::vector<std::pair<u32, world::Canopy>> canopies; // by cell bit; empty ones left out
        usize next = 0; // (handing over: the next canopy)
        u64 fed = 0;    // (cells whose canopy was handed over)
    };
    static world::CellCoord group_of(world::CellCoord cell);
    // The ground a group is read from and a hash of it (0: none yet).
    // (`g`: the group, to keep what the scene's tiles hashed to until one changes.)
    const world::Terrain* source(const world::Scene& scene, const FarGround* far_ground, world::CellCoord group, u64& hash,
                                 Group* g) const;
    // `edge`: a look at a group about the placer's radius, every frame: cells nearer than the ring stay as they were.
    void look(const world::Scene& scene, const ScatterPlacer& placer, const FarGround* far_ground, world::CellCoord group,
              bool edge);
    // True if it copied the scene's own tiles for the thread (the costly kind: one a frame in play).
    bool start(const world::Scene& scene, const FarGround* far_ground, world::CellCoord group);
    u64 group_key(u64 hash, world::CellCoord group) const;
    void let_go(world::CellCoord group, Group& g, u64 cells);
    void hand(world::CellCoord cell, const world::Canopy& canopy);
    void take_results();
    void hand_over();
    void drop_all();

    render::Renderer* m_renderer;
    ScatterShapeMaker m_maker;
    std::shared_ptr<const std::vector<world::ScatterLayer>> m_layers = std::make_shared<const std::vector<world::ScatterLayer>>();
    const ScatterWorld* m_world = nullptr; // the placer's, as last updated with
    std::shared_ptr<const ScatterShapes> m_shapes = std::make_shared<const ScatterShapes>();
    u64 m_inputs = 1;      // another whenever the layers or shapes change
    u64 m_terrain = 0;     // the scene's terrain's identity, as last seen
    u32 m_shape_wait = 0;  // frames until the shapes are worked out again
    u32 m_shape_tries = 0; // looks that found a colour still to come (k_shape_tries: go on without)
    bool m_shapes_known = false; // the shapes are of these layers (else nothing is made yet)
    bool m_placer_idle = false;  // the placer has nothing left to place, this frame
    i32 m_half = 0;        // the sweep's square, groups either side, as last seen
    double m_budget_edge = std::numeric_limits<double>::infinity(); // the nearest cell the placer left out, this frame
    u64 m_serial = 0;
    u64 m_made = 0;
    u64 m_left_out = 0;
    double m_limit = std::numeric_limits<double>::infinity();
    world::CellCoord m_camera_group{0, 0};
    bool m_placed = false; // m_camera_group is set
    i64 m_cursor = 0;      // the sweep's place in the square of groups about the camera
    std::unordered_map<world::CellCoord, Group, world::CellCoordHash> m_groups;
    std::unordered_map<world::CellCoord, world::Canopy, world::CellCoordHash> m_canopies; // those held, without a renderer (tests)
    struct Held {
        u32 points = 0; // its placements
        u64 hash = 0;   // of its canopy (made again the same, it is not sent again)
    };
    std::unordered_map<world::CellCoord, Held, world::CellCoordHash> m_held; // cells the renderer holds a tile for
    std::unordered_map<world::CellCoord, world::Canopy, world::CellCoordHash> m_ready; // made ahead (the ring)
    u64 m_points = 0;
    std::vector<world::CellCoord> m_queue; // groups to make (the nearest first)
    std::deque<Result> m_arrived;
    std::vector<render::FarTile> m_set;         // (scratch)
    std::vector<render::FarTileKey> m_removed;  // (scratch)
    u32 m_in_flight = 0;

    std::mutex m_mutex; // protects m_done
    std::vector<Result> m_done;
    WaitGroup m_jobs_done;
    JobSystem m_jobs{1}; // last: destroyed (finishing its jobs) first
};

} // namespace giant::editor
