// The terrain's tiles as cluster meshes (world::Terrain -> geometry ->
// renderer), one per tile, built on a worker thread so sculpting and
// loading never stall a frame (AGENTS.md rule 9). Until a tile's new mesh
// is ready its old one keeps drawing.
//
// A tile's mesh reaches one sample into each neighbour (its far edge, and
// the normals at its edges), so a changed tile rebuilds its eight
// neighbours too. Edge vertices are locked at every level of detail (with
// skirts, one in every samples / 8), so tiles drawn at different detail
// still meet without cracks (with skirts, without visible ones).
#pragma once

#include "more_workers.h"

#include "giant/core/jobs.h"
#include "giant/geometry/clusters.h"
#include "giant/render/renderer.h"
#include "giant/world/terrain.h"

#include <deque>
#include <functional>
#include <limits>
#include <mutex>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace giant::editor {

// The heights a tile's mesh is made from: samples() + 3 a side, from one
// before the tile's first sample to one past its neighbour's first (for
// normals), as world::Terrain::sample gives them (NaN where it gives none:
// no ground there, so normals look one way only).
struct TileHeights {
    u32 samples = 0;      // the terrain's samples per tile side
    double spacing = 1.0; // metres between samples
    std::vector<float> heights; // (samples + 3)^2, row by row along +z
    float skirt = 0.0f;         // metres the edge walls hang down (0: none)
    // The mesh takes a vertex at every stride-th sample only (the samples divide by it): a far
    // tile's, coarser (TerrainMeshes::coarse_far). Its normals are still each sample's own.
    u32 stride = 1;
};
TileHeights tile_heights(const world::Terrain& terrain, world::CellCoord cell);

// How far (metres, straight up or down) the tile's surface made from every 2nd, 4th and 8th
// sample lies from its samples at the most: what a coarser tile would show wrong. `heights` at
// every sample (stride 1). Infinite where a vertex of the tile has no ground (a hole's outline,
// and the ground's own on its far sides, are kept as they are) or the samples do not divide (by 8, with 8 squares a side left).
struct TileDeviation {
    float by[3] = {0.0f, 0.0f, 0.0f}; // strides 2, 4, 8
    float edge = 0.0f; // along its four edges alone, at the coarsest stride it can have
};
TileDeviation tile_deviation(const TileHeights& heights);

// The tile's surface, in metres from its cell's corner: (samples + 1)^2
// vertices with normals from the heights around them, two triangles a
// square (split as world::Terrain::height_at; none with a corner where
// there is no ground), a wall ("skirt") down from each edge if
// heights.skirt, and which edge vertices to lock: all of them without a
// skirt; with one, every (samples / 8)th (corners too) and the skirt's
// bottom corners, which sit only under those, so far levels thin the edges
// while the walls stay whole (they fill the slivers where neighbours at
// different levels meet).
struct TileSurface {
    geometry::TriangleMesh mesh;
    std::vector<u8> edge;
};
TileSurface tile_surface(const TileHeights& heights);

// A tile is built from every stride-th sample, however rough it is, once its vertices would
// still be nearer than this to each other as seen from the camera (radians: 2 m at 1 km, 8 m
// at 4 km; the renderer's own levels of detail are coarser than that there): TerrainMeshes::
// coarse_far. It bounds the memory of any ground (terrain_memory).
inline constexpr double k_coarse_spacing = 0.002;

// About the memory (bytes) `tiles` loaded tiles of `samples` a side hold: mostly their meshes
// (each as the renderer keeps it, its clusters for the voxels and its geometry laid out to
// stream to the GPU: some 270 bytes a height sample of a tile built from every sample, 1.1 MB
// a tile of 64), their heights and their physics. Measured, not exact
// (tools/landscape_stress_probe.py): for telling a ground that cannot fit before the machine
// runs out. `coarse` (TerrainMeshes::coarse_far, as the editor runs): the most it can be, the
// camera in the middle of it and every tile as fine as its distance lets it be (k_coarse_spacing:
// about 1,000 tiles of 64 from every sample, the next 3,000 from every 2nd, the rest from
// every 4th); without, every tile from every sample.
inline constexpr u64 k_tile_bytes_a_sample = 270;
inline u64 terrain_memory(usize tiles, u32 samples, bool coarse = true) {
    const u64 fine = u64{samples} * samples * k_tile_bytes_a_sample;
    if (!coarse || samples % 8 != 0 || samples < 64) return static_cast<u64>(tiles) * fine;
    const double spacing = world::k_cell_size / samples;
    u64 bytes = 0;
    usize left = tiles;
    for (u32 stride = 1; stride <= 4 && left > 0; stride *= 2) {
        // (Tiles within reach of the next stride's distance: a tile's width to spare, and as far
        // as one the camera leaves stays as it is, 1 / 0.9 of it.)
        const double reach = 2.0 * stride * spacing / (k_coarse_spacing * 0.9) + world::k_cell_size;
        const double within = 3.14159265358979 * reach * reach / (world::k_cell_size * world::k_cell_size);
        const usize here = stride == 4 ? left : std::min(left, static_cast<usize>(within) - (tiles - left));
        // (Of the 270 bytes a sample, heights, paint and physics stay whatever the stride: some 16.)
        const u64 kept = u64{samples} * samples * 16;
        bytes += static_cast<u64>(here) * ((fine - kept) / (u64{stride} * stride) + kept);
        left -= here;
    }
    return bytes;
}

struct TerrainMeshStats {
    u32 tiles = 0;     // with a mesh drawn
    u32 building = 0;  // waiting for or being built (newer heights than drawn)
    u32 in_flight = 0; // started and not yet taken: being built on the workers, or built (`arrived`)
    u32 arrived = 0;   // of `in_flight`: built, waiting for a frame's uploads to take them
    u32 waiting = 0;   // of `building`: built and handed to the renderer, waiting for room in its geometry pool
    u32 gone = 0;      // tiles gone (no longer drawn, nor counted in `tiles`) whose meshes wait their turn to be freed
    u64 built = 0;     // ever
    u64 triangles = 0; // in the drawn meshes, at full detail
    u32 coarse = 0;    // of `tiles`: drawn from every 2nd sample or fewer (TerrainMeshes::coarse_far)
    u32 restriding = 0; // tiles waiting to be built finer or coarser for the camera's place
};

class TerrainMeshes {
public:
    // Without a renderer (tests), meshes are built and counted only.
    explicit TerrainMeshes(render::Renderer* renderer);
    ~TerrainMeshes();
    TerrainMeshes(const TerrainMeshes&) = delete;
    TerrainMeshes& operator=(const TerrainMeshes&) = delete;

    // Once a frame, before the scene's frame is built: takes the terrain's
    // changes, looks at queued tiles (a heights snapshot each, at most
    // 8 * builds_per_frame; one as drawn needs no build; one new here
    // settles first), starts builds (at most builds_per_frame,
    // builds_in_flight at once), frees the meshes of tiles gone (at most
    // drops_per_frame; a tile gone is no longer drawn from the update
    // that sees it go, whenever its mesh is freed), these and the looks
    // and starts for at most start_ms_per_frame after the first of each, uploads finished meshes (at most
    // uploads_per_frame, and for at most upload_ms_per_frame after the
    // first) and swaps each in once the renderer can draw it.
    void update(world::Terrain& terrain);
    // Far tiles coarser. With a camera told (set_camera) and this on, a tile further than
    // coarse_from metres from it (over the ground) takes a vertex at every 2nd, 4th or 8th
    // sample only, the coarsest whose surface stays within coarse_error * its distance of its
    // samples (tile_deviation): level ground far off is 128 triangles and some 20 KB in place of
    // 8,192 and 1.1 MB, a stomped or rough tile stays fine until that shows less than a pixel.
    // However rough, it takes every 2nd or 4th once its vertices would still be closer than
    // k_coarse_spacing as seen from the camera (every 2nd sample of 1 m ground from 1 km,
    // every 4th from 2 km), so the biggest ground there may be holds some 2.5 GB of meshes in
    // place of 18 (terrain_memory). Normals stay each sample's own, so tiles of different
    // strides are lit alike. A tile is built finer again as the camera nears and coarser as it
    // leaves (k_coarser_*); these builds wait in lists of their own (m_finer, m_coarser), a
    // few a frame into the queue while it is short, and are uploaded after those of changed
    // ground. The renderer is told the new mesh is the old surface (Renderer::replace_mesh), so
    // voxels and shadows are not made again for it. Tiles of different strides share every
    // vertex the coarser has along their edge and meet on their skirts (deepened where an
    // edge is steeper than they are deep): skirt_depth over 0 is needed (without, all stay fine).
    void set_camera(const DVec3& camera) {
        m_camera = camera;
        m_has_camera = true;
    }
    bool coarse_far = true;
    double coarse_from = 2.0 * world::k_cell_size;
    // (Radians: six tenths of a pixel at 4K and 60 degrees up and down, three tenths at 1080p.)
    double coarse_error = 0.0003;
    u32 coarse_checks = 256;
    // Getting coarser: only from 1.25 of coarse_from, under 0.6 of the error bound, 0.9 of the
    // spacing's distance (so a tile on a line is not built back and forth).
    static constexpr double k_coarser_from = 1.25, k_coarser_error = 0.6, k_coarser_spacing = 0.9;
    static constexpr i32 k_check_near = 4;        // tiles each way from the camera's looked over every frame
    static constexpr u32 k_restrides_a_frame = 2; // taken into the queue in play
    static constexpr u32 k_restrides_arrived = 4; // none more are taken in while this many wait for an upload
    // The stride of the tile's drawn mesh (0: none drawn).
    u32 stride(world::CellCoord cell) const;
    // The tile's mesh drawn now (k_no_mesh: none yet, or no renderer).
    render::MeshId mesh(world::CellCoord cell) const;
    // Draws `mesh` (the caller's own, kept while set) in the tile's place wherever the tile
    // has a mesh drawn; k_no_mesh: the tile's own again. The tile counts as changed.
    // (GroundRelief's dense meshes near the camera.)
    void draw_instead(world::CellCoord cell, render::MeshId mesh);
    // Whether the tile has a mesh drawn (without a renderer: one built).
    bool drawn(world::CellCoord cell) const;
    // Cells whose mesh changed (came, went or was replaced) since the last call.
    std::vector<world::CellCoord> take_changed();
    // The terrain's changes the last update took (all: a new terrain), for
    // others following the heights (the scatter, scatter_placer.h).
    const world::TerrainChanges& last_changes() const { return m_last_changes; }
    // Blocks until every build started is done and swapped in, starting
    // the rest (tests and tools; never in a frame).
    void finish(world::Terrain& terrain);

    TerrainMeshStats stats() const;
    // How long the parts of the last update took, in ms by `clock`: taking the changes, the
    // uploads, the swaps, and the queue (looks, builds started, meshes of tiles gone freed).
    struct PartsMs {
        float changes = 0.0f, uploads = 0.0f, swaps = 0.0f, starts = 0.0f;
    };
    const PartsMs& last_parts_ms() const { return m_parts_ms; }
    // Its workers, for other terrain work (making heights) between frames.
    JobSystem& jobs() { return m_jobs; }
    // In play, and behind a game's loading screen (a frame there may take what it takes).
    static constexpr u32 k_per_frame = 8, k_loading_per_frame = 256;
    u32 builds_per_frame = k_per_frame;
    u32 uploads_per_frame = k_per_frame;
    u32 builds_in_flight = k_per_frame;
    u32 drops_per_frame = 64; // meshes of tiles gone, freed a frame
    // Built meshes waiting for a frame's uploads hold no build's place (the workers build on)
    // until this many wait.
    static constexpr u32 k_most_arrived = 32;
    // The most time (ms) a frame's uploads may take, whatever uploads_per_frame allows: handing
    // a mesh to the renderer makes its tables and buffers on this thread (0.3 to 0.5 ms a tile), and
    // eight tiles arriving together were a frame's slowest phase at speed. One is always taken.
    // Behind a loading screen: no limit (k_loading_upload_ms).
    static constexpr float k_upload_ms = 0.5f;
    static constexpr float k_loading_upload_ms = std::numeric_limits<float>::infinity();
    float upload_ms_per_frame = k_upload_ms;
    // The most time (ms) a frame's meshes of tiles gone freed, looks at queued tiles and builds
    // started may take together, whatever their counts allow: a look copies and hashes the
    // tile's heights, and a mesh freed is taken out of the renderer's tables, so 64 looks or
    // 64 meshes freed in one frame were 4 to 5 ms of it at speed. Meshes are freed first, for
    // half of it, then tiles looked at until all of it has passed. The clock is read after each
    // one, so the last may run over; and the first mesh freed, and the first look, are always
    // taken, so they always come. The rest wait for the next frame. Behind a loading screen:
    // no limit.
    static constexpr float k_start_ms = 0.5f;
    static constexpr float k_loading_start_ms = std::numeric_limits<float>::infinity();
    float start_ms_per_frame = k_start_ms;
    // Play's, for a frame that took `frame_ms`: 0.5 ms at 120 frames a second, and 4% of a
    // longer frame (0.67 ms at 60, 1.33 at 30, never over 2 ms): a machine making fewer frames
    // has fewer to look and free in, and would fall behind a fast flight.
    static float start_ms_for(float frame_ms) {
        const float share = 0.04f * frame_ms;
        return share > k_start_ms ? (share < 4.0f * k_start_ms ? share : 4.0f * k_start_ms) : k_start_ms; // (not a number: play's)
    }
    // Play's budgets, or a loading screen's (a frame there may take what it takes): how many
    // builds and uploads a frame and builds at once (`most`), the uploads' time, and the
    // looks', starts' and freed meshes' time.
    void set_budgets(bool loading, u32 most) {
        builds_per_frame = uploads_per_frame = builds_in_flight = most;
        upload_ms_per_frame = loading ? k_loading_upload_ms : k_upload_ms;
        start_ms_per_frame = loading ? k_loading_start_ms : k_start_ms;
    }
    // The clock the uploads, and the looks, starts and freed meshes, are timed by, in ms (tests give their own; empty: the steady clock).
    std::function<double()> clock;
    // Threads that build beside the two that always do, while above zero (a
    // game's loading screen: MoreWorkers::for_loading).
    u32 more_workers = 0;
    u64 handed_to_more_workers() const { return m_more.handed(); } // builds given to them, ever (tests)
    // Frames a newly added tile (and its neighbours) wait before they are
    // looked at, so tiles arriving one after another (a world streaming
    // in) build once, not again as each neighbour arrives. Changes to tiles
    // already there (sculpting) do not wait.
    u32 settle_frames = 6;
    // Edge walls on every tile (TileHeights::skirt): hide the gaps where
    // tiles of different spacing meet (the far ground, editor/src/far_ground.h).
    float skirt_depth = 0.0f;

private:
    struct Tile {
        render::MeshId mesh = render::k_no_mesh; // drawn
        bool drawn = false;    // has a mesh (with no renderer: counted as one)
        // Its ground is gone (let_go): not drawn any more, and in m_gone until its mesh is
        // freed (once no build of it is in flight), unless its ground comes back first.
        bool gone = false;
        u32 triangles = 0;     // of the drawn mesh
        u64 hash = 0;          // of the heights it was made from (0: none)
        u64 wanted = 0;        // the build in flight (0: none wanted)
        bool in_flight = false;
        // Uploaded, waiting to be loaded before it replaces `mesh`.
        bool waiting = false;
        render::MeshId pending = render::k_no_mesh;
        u32 pending_triangles = 0;
        u64 pending_hash = 0;
        u32 stride = 0;         // of the drawn mesh (0: none)
        u32 pending_stride = 0;
        u64 ground = 0;         // of the heights alone the drawn mesh was made from, whatever its stride
        u64 pending_ground = 0;
        u32 refused = 0;        // a stride the renderer did not take a mesh of (0: none): not built again for the camera's place
        u64 seen = 0;           // the heights `deviation` was measured from (their hash; 0: none)
        TileDeviation deviation;
        u8 restride = 0;        // waiting in m_finer (1) or m_coarser (2)
    };
    struct Result {
        world::CellCoord cell;
        u64 serial = 0;
        u64 hash = 0;
        u64 ground = 0; // the heights' alone
        std::shared_ptr<render::PreparedMesh> mesh; // (none without a renderer)
        u32 triangles = 0;
        u32 stride = 1;
    };

    void want(world::CellCoord cell, u64 not_before = 0);
    void start(world::CellCoord cell, Tile& tile, TileHeights heights, u64 hash, u64 ground);
    // The stride the tile should be drawn at from the camera's place (1 with none, or coarse_far off).
    u32 stride_for(world::CellCoord cell, const Tile& tile) const;
    void check_strides(); // a frame's share of the tiles looked over (update)
    void check_stride(world::CellCoord cell, Tile& tile);
    bool take_restride(std::deque<world::CellCoord>& from, u8 way);
    void commit(world::CellCoord cell, Tile& tile);
    void drop(world::CellCoord cell, Tile& tile);
    void let_go(world::CellCoord cell, Tile& tile);
    void came_back(world::CellCoord cell, Tile& tile);

    render::Renderer* m_renderer;
    u64 m_identity = 0;
    u64 m_serial = 0;
    u64 m_built = 0;
    std::unordered_map<world::CellCoord, Tile, world::CellCoordHash> m_tiles;
    std::unordered_map<world::CellCoord, render::MeshId, world::CellCoordHash> m_instead; // draw_instead
    std::deque<world::CellCoord> m_queue; // waiting to start, oldest first
    // Tiles gone, their meshes to be freed, oldest first (one may be listed twice, or be back
    // or freed already: Tile::gone says which still are).
    std::deque<world::CellCoord> m_gone;
    // Queued cells, each with the frame it may be looked at from.
    std::unordered_map<world::CellCoord, u64, world::CellCoordHash> m_queued;
    u64 m_frame = 0;
    bool m_finishing = false; // finish(): nothing waits to settle
    std::vector<world::CellCoord> m_changed;
    world::TerrainChanges m_last_changes;
    PartsMs m_parts_ms;
    std::deque<Result> m_arrived;            // finished builds waiting for the upload budget
    std::vector<world::CellCoord> m_waiting; // tiles with an uploaded mesh not loaded yet
    u32 m_in_flight = 0;                     // builds started and not taken back
    DVec3 m_camera{};
    bool m_has_camera = false;
    double m_spacing = 1.0; // metres between the terrain's samples
    // Tiles to build at another stride for the camera's place: taken into the queue a few a
    // frame while it is short, so they never hold up a change to the ground.
    std::deque<world::CellCoord> m_finer, m_coarser;
    u32 m_restride_turn = 0;
    std::vector<world::CellCoord> m_cells; // the tiles held, for check_strides to go round
    usize m_check_at = 0;
    u32 m_cells_gone = 0; // dropped since m_cells was last made afresh
    usize m_arrived_changes = 0; // of m_arrived, its first: builds of changed ground (uploaded first)

    std::mutex m_mutex; // protects m_done
    std::vector<Result> m_done;
    WaitGroup m_builds;
    JobSystem m_jobs{2};
    MoreWorkers m_more; // last two: destroyed (finishing their jobs) first
};

} // namespace giant::editor
