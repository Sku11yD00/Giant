// The voxel copy of the scene around the camera (the shared voxel world,
// docs/architecture.md), kept on the GPU for far geometry and lighting.
//
// It keeps its own copy of the instances it was built from (with their
// bounds and resolved colours) in a coarse spatial grid, and each frame
// compares the renderer's instances against it. What changed becomes work:
// - the slabs the clipmap windows move into: their slots read "unbuilt"
//   (the shaders fall back to the next coarser level there) until the
//   instances over them are found and their bricks built;
// - an instance that moved, changed, was added or removed: the bricks under
//   where it was and where it is are built again;
// - many changes at once (or a removal from the middle that is not one
//   contiguous run) rebuild every window, never more than one at a time.
// Everything is a queue worked through under a time budget per frame
// (RenderSettings::voxel_ms_per_frame): finding bricks is split into
// resumable steps, and bricks never built are built coarse levels first, so
// the view is covered roughly before it sharpens, then those whose contents
// changed, oldest first. Bricks are built on worker threads from a copy of
// what is over them (copied a few hundred instances between looks at the
// clock). Until a brick is rebuilt, its old version stays.
//
// A brick is built on the CPU from the meshes' clusters at a detail matching
// its voxel size (a cut through the cluster LOD, so a million-triangle mesh
// voxelizes from a few hundred triangles at 16 m voxels), then copied into a
// fixed GPU pool. When the pool is full, bricks that did not fit wait on a
// retry list (VoxelStats::missing) and are built as room frees up.
//
// Known costs left: comparing the instances is a pass over all of them each
// frame, and a full rebuild copies them all in one frame (fine for tens of
// thousands; world streaming will hand over changes instead).
#pragma once

#include "index_set.h"

#include "giant/core/jobs.h"
#include "giant/core/math.h"
#include "giant/core/types.h"
#include "giant/geometry/clusters.h"
#include "giant/render/renderer.h"
#include "giant/rhi/rhi.h"
#include "giant/voxel/brick.h"
#include "giant/voxel/clipmap.h"

#include <array>
#include <atomic>
#include <deque>
#include <functional>
#include <limits>
#include <memory>
#include <mutex>
#include <optional>
#include <shared_mutex>
#include <span>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace giant::render {

namespace gpu {
struct VoxelLevel;
}

struct VoxelStats {
    u32 bricks = 0;    // in the GPU pool
    u32 capacity = 0;  // the pool's size, bricks
    u32 pending = 0;   // waiting: bricks to build, plus regions and changes not yet looked at
    u32 built = 0;     // built this frame (including ones that came out empty)
    u32 uploaded = 0;  // copied to the GPU this frame
    u32 missing = 0;   // bricks that did not fit in the pool (waiting for room)
    bool overflow = false; // missing > 0: the pool is full
    float cpu_ms = 0.0f;   // voxel work this frame
    u32 rebuilds = 0;      // whole windows rebuilt (too many changes at once, a new stand-in radius), ever
    // What `pending` is made of: bricks waiting to be built, being built, and changes (jobs,
    // regions, changed instances) not yet turned into bricks; and bricks marked this frame.
    u32 waiting = 0;
    u32 building = 0;
    u32 changes = 0;
    u32 marked = 0;
    // Instances that may have changed and wait to be compared with what the voxel world holds
    // (a share of them is looked at each frame; counted in `changes`), and those looked at
    // this frame.
    u32 owed = 0;
    u32 looks = 0;
    // Instances of big cells of others still to take in whole (VoxelScene::Bulk; counted in
    // `changes`, as changed, until their bricks' jobs are made).
    u32 bulk = 0;
    // Where cpu_ms went this frame, for finding what takes a frame over its budget: the windows
    // following the camera (slabs entered, the bricks they push out forgotten), taking in the scene's
    // changes (a frame's share of them; the workers stand back if any is one), finding bricks (marking), and bricks (those
    // built placed and uploaded, more started, some built here).
    float shift_ms = 0.0f;
    float changes_ms = 0.0f;
    float find_ms = 0.0f;
    float bricks_ms = 0.0f;
    // Bricks the main thread began itself this frame. With the workers preparing them: only one
    // over many that the main thread met while helping (a loading screen) or with the workers
    // starved. (One sent back to them for its meshes as often as it may be is still theirs:
    // built without those, then again.)
    u32 begun_here = 0;
    // Of begun_here, those taken because the workers had finished none for 30 frames (no core to
    // run on, or a loading screen's work in the way). And bricks placed this frame that a worker
    // built without the instances of meshes never looked up (streaming dropped them meanwhile):
    // built again whole, ahead of their level's queue.
    u32 begun_rescued = 0;
    u32 partial = 0;
    // Of cpu_ms (which is time passed, not time run), what the main thread spent not running:
    // waiting on something or kept off its core. And what passed while it handed bricks to the
    // worker threads (which takes no lock: next to nothing, unless a woken worker took its core).
    float stalled_ms = 0.0f;
    float handoff_ms = 0.0f;
};

// What the voxel world holds at a point, on one level.
enum class VoxelProbe : u8 {
    outside,  // not in the level's window
    building, // in it, not built yet (the shaders use the next coarser level)
    empty,    // the voxel there is empty
    solid,    // the voxel there is filled
};
const char* to_string(VoxelProbe probe);

// How much darker a far tile's column at (x, z) (world metres) is taken than its colour
// (voxel_scene.cpp: its crowns' sides and shade, lost in one flat top).
float far_canopy_shade(double x, double z);
// An instance's bounding radius as the far field judges it: the mesh's
// sphere times the largest |scale|, in float (as the GPU computes it).
float stand_in_radius_of(const geometry::ClusterMesh& mesh, const Vec3& scale);

class VoxelScene {
public:
    // A mesh by id, or null when it does not exist (yet). A mesh never changes
    // once added. Removing one (and so before its id is used again) must be
    // told with forget_mesh: a mesh cached is kept until then. When meshes
    // are added the version passed to update changes, and only ids found
    // missing are looked up again. Shared: a brick being built holds it.
    using MeshLookup = std::function<std::shared_ptr<const geometry::ClusterMesh>(MeshId)>;

    // `more_workers`: threads that build bricks only when update's budget is a loading screen's
    // (4 ms or more), beside the two to four that always do. k_auto: up to half the cores in all,
    // eight at most.
    static constexpr u32 k_auto = ~0u;
    VoxelScene(rhi::Device& device, const voxel::ClipmapDesc& clipmap, u32 brick_capacity, u32 more_workers = k_auto);
    ~VoxelScene();
    VoxelScene(const VoxelScene&) = delete;
    VoxelScene& operator=(const VoxelScene&) = delete;

    // Creates the pool and slot tables (outside a frame). False if out of memory.
    bool init();

    // Inside a frame, before anything reads the voxels. `meshes_version`
    // changes whenever a mesh is added or removed. Works for about
    // `budget_ms` (at least one step and one brick, if any wait).
    // With `cells` (FrameInput::cells), only the cells that changed since
    // the last update are compared, a share of their instances a frame
    // (VoxelStats::owed: those still to be); with none, every instance each
    // update.
    void update(rhi::CommandList& cmd, const DVec3& camera, std::span<const Instance> instances,
                std::span<const CellRange> cells, std::span<const Material> materials, u64 meshes_version,
                const MeshLookup& meshes, float budget_ms);
    // Instances whose bounding radius (the mesh's sphere times the largest
    // |scale|) is at most this are stand-ins: their voxels carry the
    // stand-in bit the far field shows (it stands in for them; bigger
    // ones stay meshes, whose own voxels it must not draw over them).
    // A change rebuilds the voxel world. Default 0: none.
    void set_stand_in_radius(float radius);
    // A mesh was removed (its id may come back as another mesh): its cached
    // cuts go, and instances that used it are looked at again.
    void forget_mesh(MeshId mesh);
    // `with` is the same surface as `old`, which is being removed, to within what a voxel
    // shows (Renderer::replace_mesh): at the next update the copies of instances that held
    // `old` hold `with`, their bricks as they are (whatever is built there next is from
    // `with`), and `old`'s cached cuts go then, not before (a brick being built may still read them).
    void stands_for(MeshId with, MeshId old);
    // The renderer gives a removed mesh's id to a new mesh.
    void id_reused(MeshId id);
    // Water's surfaces (water plan W5b): lakes' and rivers' triangles as
    // FrameInput gives them (a triangle riding the swell, or naming a vertex
    // not there, left out), a body to each look, voxelized as water
    // (voxel::pack_water_voxel, the look's colour) over the bed. Compared
    // each call (by `version` when not 0, else a hash of the whole; then a
    // hash of each body): only the bodies
    // that changed are built again, the bricks under their old pieces and
    // their new ones (pieces: the triangles in each k_water_piece square,
    // so a brick is marked only where water is). Nothing passed: no water.
    // The seas are not voxels (the shaders meet their level where a ray
    // crosses it).
    void set_water(std::span<const WaterVertex> vertices, std::span<const u32> indices,
                   std::span<const WaterLook> looks, u64 version = 0);
    u32 water_bodies() const { return static_cast<u32>(m_water.size()); }
    // Far tiles (render::FarTile): kept until set again or removed; the bricks under one that
    // comes, goes or changes are built again (its columns as stand-in blocks,
    // voxel::BrickBuilder::add_block). Returns how many of `set` found no room (k_max_far_tiles).
    u32 set_far_tiles(std::span<const FarTile> set, std::span<const FarTileKey> removed);
    void clear_far_tiles();
    u32 far_tiles() const { return m_far_count; }
    // A frame without update() (the voxel world switched off): this
    // frame's stats are zero, the bricks stay.
    void idle();

    // Per level, for the shaders: `out` holds levels() entries.
    void write_levels(gpu::VoxelLevel* out, const DVec3& camera) const;
    const voxel::Clipmap& clipmap() const { return m_clipmap; }
    u32 levels() const { return m_clipmap.levels(); }
    rhi::BufferHandle pool() const { return m_pool; }
    rhi::BufferHandle table() const { return m_table; }
    const VoxelStats& stats() const { return m_stats; }
    // Times the scene was written (the main thread's own count: tests).
    u64 writes() const { return m_writes; }
    // Bricks emptied without a build because no instance over them has a triangle near, ever
    // (tests), and that check switched off (tests: every such brick is built, and comes out empty).
    u64 ruled_out() const { return m_ruled_out; }
    // The most keys any queue of bricks waiting to be built holds, stale ones and all (tests).
    usize longest_queue() const;
    void set_ruling_out(bool on) { m_ruling_out.store(on, std::memory_order_relaxed); }
    // Bricks prepared on the main thread as before (tests: the world built is the same).
    void set_preparing_on_workers(bool on) { m_prepare_on_workers = on; }
    // (Tests) off: the main thread never takes a brick the workers have, with time to spare or
    // with them starved, so which thread did what does not depend on their timing.
    void set_main_thread_helping(bool on) { m_main_thread_helps = on; }
    u64 prepared_on_workers() const { return m_prepared_on_workers; } // ever (tests)
    u64 begun_on_main_thread() const { return m_begun_here; } // those no worker prepared, ever (tests)
    // (Tests) bricks sent back to the workers once the main thread had looked up their meshes,
    // and the most instances and water triangles any brick placed was built from.
    u64 sent_back_to_workers() const { return m_sent_back; }
    u64 built_without_unknown_meshes() const { return m_partial; } // ever (tests)
    // (Tests) how many times a brick goes back to the workers for meshes never looked up before
    // a worker builds it without them (0).
    void set_most_sent_back(u32 times) { m_most_sent_back.store(times, std::memory_order_relaxed); }
    u32 most_instances_in_a_brick() const { return m_most_in_a_brick; }
    u32 most_water_triangles_in_a_brick() const { return m_most_water_in_a_brick; }
    u32 most_blocks_in_a_brick() const { return m_most_blocks_in_a_brick; } // far tiles' columns
    u64 handed_to_more_workers() const { return m_more_handed; } // builds given to the loading screen's workers, ever (tests)

    // The instances it holds whose boxes meet one, by index (as of the last update), into `out`.
    void over(const DVec3& lo, const DVec3& hi, std::vector<u32>& out);

    // Whether the voxel world shows instance `index` (of the last update's
    // instances) as it is now: a stand-in, inside the coarsest window, with every brick
    // under it on every level built from it, none waiting to be found,
    // built again or for room in the pool. Until then (just added or
    // moved, a slab just come into view, a rebuild, a full pool) it must
    // stay a mesh, or it would vanish.
    bool holds(u32 index) const;
    // The same for many instances asked one after another with nothing changed between (one frame's):
    // `seen` (begun empty) keeps, per level, the bricks last found all there and those last found not, so
    // instances over the same bricks (neighbours far off, most of them) are not looked up again.
    struct Seen {
        static constexpr u32 k_levels = 16; // (levels past these are looked up each time)
        std::array<voxel::BrickBox, k_levels> there{}, missing{}; // per level; a count of 0: none yet
    };
    bool holds(u32 index, Seen& seen) const;
    // Whether it holds every one of instances `first` to `first + count` but those at `holes` and `kept`
    // (offsets from `first`, each rising): looking up the bricks under them all once. False: some, none
    // or all may be held (ask each).
    bool holds_all(u32 first, u32 count, std::span<const u32> holes, std::span<const u32> kept, Seen& seen) const;
    // The same of the instances listed: each held as it is, and the bricks under them all asked once.
    bool holds_these(std::span<const u32> indices, Seen& seen) const;
    // The same in two steps, for a list asked again frame after frame (a far cell's square): the box
    // round their copies, false where one is no stand-in or has no box (then none is held); and, while
    // copies_stamp() is what it was then, holds_these with that box: each one's waits (cheap, and
    // none looked at where nothing waits) and the bricks under the box, with no copy read.
    // copies_stamp(): moves whenever a copy, a copy's stand-in or the copies' count changes.
    u64 copies_stamp() const { return m_copies_stamp; }
    bool stand_ins_box(std::span<const u32> indices, DVec3& lo, DVec3& hi) const;
    bool holds_these_in(std::span<const u32> indices, const DVec3& lo, const DVec3& hi, Seen& seen) const;

    // Pool brick `index`'s level and brick; false when it holds none.
    bool pool_brick(u32 index, u32& level, voxel::BrickCoord& brick) const;
    u32 capacity() const { return m_capacity; }
    // This frame's copies into the pool (by the last update): bricks put in
    // a pool index of their own (new there: whatever it held before was
    // another brick), and bricks built again in place.
    std::span<const u32> placed() const { return m_placed; }
    std::span<const u32> rebuilt() const { return m_rebuilt; }
    // Bricks put in a pool index of their own so far, and when pool index
    // `index` last had one put in (that count then; 0: never), so a reader
    // that skipped frames finds what was placed meanwhile.
    u64 placements() const { return m_placements; }
    // How many faces to light each 32 voxels of pool brick `index` have (a filled voxel one, a thin one two).
    using BrickFaces = std::array<u8, voxel::k_brick_voxels / 32>;
    static BrickFaces faces_of(const voxel::Brick& brick);
    const BrickFaces& faces(u32 index) const { return m_faces[index]; }
    u64 placed_at(u32 index) const { return index < m_placed_at.size() ? m_placed_at[index] : 0; }

    // The pool index of a brick, or gpu::k_no_brick (none, or not built yet).
    u32 brick_index(u32 level, const voxel::BrickCoord& brick) const;
    // What level `level` holds at a world position (from a CPU copy of the
    // occupancy; tests, the editor's probe_voxels).
    VoxelProbe probe(u32 level, const DVec3& position) const;

    // The clusters of `mesh` whose error is at most `error` while their
    // group's is above it: one cut through its LOD covering the whole
    // surface. Exposed for tests.
    // A cut of a mesh: its clusters at an error, and what an object far smaller than a voxel adds
    // as one point (BrickBuilder::add_point): its triangles, their area and unit normals summed.
    struct Cut {
        std::vector<u32> clusters;
        u32 triangles = 0;
        float area = 0.0f;
        Vec3 normals{};
    };
    // `sums`: also the totals a point needs (a walk over every triangle of the cut).
    static Cut cut(const geometry::ClusterMesh& mesh, float error, bool sums = true);

private:
    bool held_as_it_is(u32 index) const;   // holds, but for the bricks under it
    struct Box; // (below)
    bool bricks_there(const Box& box, Seen& seen) const; // every brick under `box`, on every level, built and settled
    struct Box { // empty by default
        DVec3 min{std::numeric_limits<double>::infinity(), std::numeric_limits<double>::infinity(),
                  std::numeric_limits<double>::infinity()};
        DVec3 max{-std::numeric_limits<double>::infinity(), -std::numeric_limits<double>::infinity(),
                  -std::numeric_limits<double>::infinity()};
        bool empty() const { return !(min.x <= max.x && min.y <= max.y && min.z <= max.z); }
    };
    struct Key {
        u32 level = 0;
        voxel::BrickCoord brick;
        bool operator==(const Key&) const = default;
    };
    struct KeyHash {
        usize operator()(const Key& k) const;
    };
    struct Cell {
        i32 x = 0;
        i32 y = 0;
        i32 z = 0;
        bool operator==(const Cell&) const = default;
    };
    struct CellHash {
        usize operator()(const Cell& c) const;
    };
    // An instance as the bricks were (or are being) built from it.
    struct Copy {
        Instance instance;
        Vec3 color{}; // its material's, resolved (with its texture's average)
        float coverage = 1.0f; // its material's (cut-outs: under 1)
        float canopy = 0.0f;   // its material's: facing bent out from its middle
        bool leafy = false;    // its material's: a tree's leaves (leafy_of)
        bool leaves = false;   // and leaves made as triangles (leaves_of)
        bool sways = false;    // it bends in the wind (a tree's wood too): air passes through it
        voxel::Turn turn = voxel::Turn::stays; // how its green turns with the year (turns_as)
        Box box;      // world bounds (empty: no mesh)
        bool large = false; // in m_large, not the grid
        bool stand_in = false; // small enough for the far field to stand in for
    };
    struct MeshCache {
        std::shared_ptr<const geometry::ClusterMesh> mesh; // null: missing (shared: builds under way keep it)
        Vec3 min{}; // mesh-space bounds of its original clusters
        Vec3 max{};
        std::unordered_map<i32, std::shared_ptr<const Cut>> cuts; // by log2 of the error, twice, +1 with sums
        // Where its original triangles are (may_touch): k_grid cells a side over [grid_min,
        // grid_max], a row of bits along x for each (y, z). Made the first time it is asked for;
        // left empty for a mesh of too many triangles to walk in a frame (nothing is ruled out).
        static constexpr u32 k_grid = 16;
        static constexpr u32 k_grid_triangles = 1u << 15;
        std::atomic<bool> grid_ready{false}; // (made under m_mesh_mutex, read by the workers once set)
        std::vector<u16> grid;
        Vec3 grid_min{};
        Vec3 grid_max{};
    };
    // A brick being built away from the main thread (start_build): what it is built from, copied
    // out of the scene by the thread that prepares it, and the result.
    struct Build {
        struct Item { // an instance over it, as it was
            DVec3 position{};
            Quat rotation{};
            Vec3 scale{};
            Vec3 color{};
            float coverage = 1.0f;
            float canopy = 0.0f;
            bool leafy = false;
            bool leaves = false;
            bool sways = false;
            voxel::Turn turn = voxel::Turn::stays;
            bool stand_in = false;
            bool ground = false; // Instance::ground
            u32 mesh = 0; // into meshes
            u32 cut = 0;  // into cuts: at the brick's detail
        };
        struct WaterTriangle {
            Vec3 a{}, b{}, c{}; // in the brick's frame
            Vec3 color{};
        };
        // Gathering: its instances being copied (main thread); queued: waiting for a thread;
        // running; built: `result` is ready.
        // Cancelled: dropped before a thread took it (it left the window, or the scene is going).
        static constexpr u32 k_gathering = 0, k_queued = 1, k_running = 2, k_built = 3, k_cancelled = 4;
        // Waiting: handed to the workers with nothing found yet; one of them finds what is over
        // it, copies it and builds it (VoxelScene::work). For main: a worker met a mesh never
        // looked up, which only the main thread does (it goes back to the workers after; only with
        // set_most_sent_back), or one share of the scene did not hold it on the main thread, or
        // the workers are not preparing (set_preparing_on_workers): begun there.
        static constexpr u32 k_waiting = 5, k_for_main = 6;
        Box box;               // its bounds, world
        bool ruled = false;    // emptied because no instance over it has a triangle near
        bool prepared = false; // by work(), not the main thread's gather

        u32 level = 0;
        voxel::BrickCoord brick{};
        DVec3 origin{};          // its lowest corner
        double brick_size = 0.0; // metres
        float voxel_size = 0.0f;
        u32 seed = 0;
        std::vector<Item> items;
        // What the items use (held: a mesh removed meanwhile stays until the build is done).
        std::vector<std::shared_ptr<const geometry::ClusterMesh>> meshes;
        std::vector<std::shared_ptr<const Cut>> cuts;
        std::vector<WaterTriangle> water;
        struct Block { // a far tile's column over it
            Vec3 lo{}, hi{}; // in the brick's frame
            Vec3 color{};
            float cover = 0.0f;
            voxel::Turns turns;
        };
        std::vector<Block> blocks;
        std::unique_ptr<const voxel::Brick> result; // (built) null: nothing in it
        // (For main) the meshes a worker met that were never looked up, and how many times it
        // went back to the workers once they were.
        std::vector<MeshId> unknown;
        u32 sent_back = 0;
        // Built by a worker without the instances whose meshes were never looked up (`unknown`),
        // once it had gone back to the workers m_most_sent_back times: the main thread looks
        // them up as it places it, and it is built again.
        bool partial = false;
        bool rescued = false; // (main thread only) taken here, the workers standing still
        std::vector<u32> found; // (gathering) the instances over it, and the next to copy
        u32 next = 0;
        u32 count = 0;          // items, once gathered (items itself is the builder's then)
        u32 water_count = 0;    // water triangles, once gathered
        u32 block_count = 0;    // far tiles' columns, once gathered
        u64 queued_at = 0;      // the update it was handed to the workers in
        std::atomic<u32> state{k_gathering};
        bool again = false; // (main thread only) something over it changed meanwhile

        // Builds it, if no other thread has begun (true if this one did).
        bool run();
        void build_voxels(); // items and water into `result`, on the thread that has it
        // Nothing of the scene read for it yet (whatever changes, it is built from what is there
        // after). Only for the main thread to ask while it holds the scene (Writing), or of a
        // change already made.
        bool untouched() const {
            const u32 s = state.load(std::memory_order_acquire);
            return s == k_waiting || s == k_for_main;
        }
    };
    enum class JobKind : u8 {
        find,    // mark the bricks under the instances over the box, then
                 // empty the box's unbuilt slots nothing is over
        present, // mark the box's bricks that are in the pool
        all,     // mark every brick of the box
        region,  // within the box: the bricks in the pool under the region's
                 // old boxes, and every brick under its changed instances
                 // (at a coarse level with a small box: every brick of it, once)
    };
    // Changes not turned into jobs yet, gathered by region (k_region
    // metres square, so a scatter cell's thousands of placements are a few
    // jobs, not thousands): where instances were (their bricks are built
    // again) and which instances changed (the bricks where they are now
    // are).
    struct Region {
        std::vector<Box> old;
        std::vector<u32> changed;
        std::vector<Box> fresh; // every brick under them (water come or changed)
        // Instances taken in whole with a cell (m_bulk): their bricks are under `fresh`, so
        // they are not looked at one by one; they are only held as changed until the region
        // is a job (as `changed` are).
        std::vector<u32> taken;
    };
    struct Job {
        voxel::BrickBox box;
        JobKind kind = JobKind::find;
        std::shared_ptr<const Region> region; // region: what it marks
        bool rebuild = false;   // part of a full rebuild
        bool started = false;
        std::vector<u32> found; // find: instances over the box
        u32 next = 0;           // find: the next of found (found.size(): sweeping)
        u64 cursor = 0;         // bricks done of the current instance, sweep or box
        usize far_next = 0;     // find: the groups of m_far_list still to mark under (from its end down)
        bool water_done = false; // find: the bricks under the water over the box are marked
        bool far_done = false;   // find: and those under the far tiles
        // find: the instances over the box still being found, a few of the grid's cells between
        // looks at the clock (a whole window over a coarse level holds every instance near:
        // milliseconds at once). The occupied cells over the box are listed as the job starts
        // (a few thousand at most) and each is looked in as it is when its turn comes: one moved
        // or added meanwhile is marked by its own change too, one moved out was found or is
        // marked where it went. Then the instances spanning too many cells (m_large).
        bool finding = false;
        std::vector<Cell> cells;
        usize cell_next = 0;
    };

    MeshCache* mesh_cache(MeshId id, const MeshLookup& meshes);
    Box bounds_of(const Instance& in, const MeshLookup& meshes);
    // bounds_of with the mesh looked up already (null: none, missing, or the instance moves).
    static Box box_of(const Instance& in, const MeshCache* m);
    Vec3 color_of(const Instance& in, std::span<const Material> materials) const;
    float coverage_of(const Instance& in, std::span<const Material> materials) const;
    float canopy_of(const Instance& in, std::span<const Material> materials) const;
    // A tree's leaves (a crown that bends its light out, or leaves that flutter): where it stands
    // in, a far wood (voxel::BrickBuilder::set_canopy).
    bool leafy_of(const Instance& in, std::span<const Material> materials) const;
    static voxel::Turn turn_of(const Instance& in, std::span<const Material> materials);
    bool sways_of(const Instance& in, std::span<const Material> materials) const;
    // Leaves made as triangles (two-sided, with canopy): a crown's voxel is their colour alone.
    bool leaves_of(const Instance& in, std::span<const Material> materials) const;
    // Marks the material rows whose voxel look (colour, coverage, canopy) changed
    // since the last update in m_material_changed; true if any did.
    bool material_changes(std::span<const Material> materials);
    bool differs(const Instance& in, std::span<const Material> materials, const Copy& copy) const;

    // The grid of instance copies.
    void grid_insert(u32 index);
    void grid_erase(u32 index);
    void grid_rebuild();
    void find(const Box& box); // into m_found, each instance once
    // The same into the caller's own (a worker's): `seen` and `stamp` are its, kept between calls.
    // `most`: given up (false) once more than that are found, or far more looked at; what was
    // found by then is still right. `resume`: where the walk got to, for the next call to take
    // it up from (k_from_start before the first; 0: from the start again, those seen passed
    // over): the calls of one walk find each instance over the box once between them.
    static constexpr usize k_from_start = ~usize{0};
    bool find_into(const Box& box, std::vector<u32>& found, std::vector<u32>& seen, u32& stamp, usize most,
                   usize* resume) const;

    // `only`: the cells that may differ (the rest are as last time); null:
    // every instance may. What may differ is owed a look (m_owed), and a
    // frame's share of the looks is taken here: `out_of_time` ends them
    // (after the least a frame takes), and the rest wait for later frames.
    void see_changes(std::span<const Instance> instances, std::span<const Material> materials,
                     const std::vector<CellRange>* only, u64 meshes_version, const MeshLookup& meshes,
                     const std::function<bool()>& out_of_time);
    // A listed cell of many instances (k_bulk_cell or more: scatter streaming a cell of a
    // forest in, thousands of trees) is taken in whole, not looked at one by one: its
    // instances copied (none compared: all count as changed), out of the grid and into it
    // by the run, and the bricks under where they were and where they are now built again,
    // as two boxes. A frame's share of it is done here too (the next index, `next`); its
    // instances count as changed (m_changed) from when it is listed until its region is a
    // job, so none is held meanwhile.
    struct Bulk {
        u32 first = 0;
        u32 count = 0;
        u32 next = 0;     // instances copied so far
        bool out = false; // out of the grid already (all of them at once, by the run)
        Box was;          // where they were
        Box now;          // where the ones copied are
    };
    std::deque<Bulk> m_bulk;
    std::vector<const MeshCache*> m_bulk_meshes; // take_bulk's chunk's (scratch)
    IndexSet m_in_bulk; // instances m_bulk has yet to copy (an owed look passes them over)
    // Does what m_bulk holds now, until out of time (or all of it with no limit); true when done.
    bool take_bulk(std::span<const Instance> instances, std::span<const Material> materials, const MeshLookup& meshes,
                   const std::function<bool()>* out_of_time);
    void grid_erase_range(u32 first, u32 count, const Box& around);
    IndexSet m_owed;          // instances to compare with their copies yet
    IndexSet m_owed_whatever; // of those, the ones to take in whether they differ or not (their mesh is another)
    u32 m_owed_from = 0;      // where the last frame's looks stopped
    void set_copy(u32 index, const Instance& in, std::span<const Material> materials, const MeshLookup& meshes);
    // set_copy's work on `c` alone, the mesh looked up already (`m`, as mesh_cache gives it; null
    // for an instance that moves): touches nothing else of the scene's, so any thread may.
    void fill_copy(Copy& c, const Instance& in, std::span<const Material> materials, const MeshCache* m) const;
    void change(u32 index, const Instance& in, std::span<const Material> materials, const MeshLookup& meshes);
    void copy_all(std::span<const Instance> instances, std::span<const Material> materials,
                  const MeshLookup& meshes);
    void remove_range(u32 first, u32 count);
    void request_rebuild();
    void push_rebuild();
    void add_jobs(const Box& box, JobKind kind);
    void enter(const voxel::BrickBox& box, bool forget_left);

    void mark(u32 level, const voxel::BrickCoord& brick);
    bool pending(u32 level, const voxel::BrickCoord& brick) const;
    // Works on the job until done (true) or out of time.
    template <typename OutOfTime>
    bool run_job(Job& job, const OutOfTime& out_of_time);
    void job_done(const Job& job);

    // Starts the bricks waiting, coarsest level first, until `most` are under way or out of time:
    // each handed to the workers to prepare and build (or, with that switched off, left for the
    // main thread to begin, one a call). False if none was started.
    bool start_build(const std::function<bool()>& out_of_time, usize most);
    // The workers the next job goes to (the loading screen's get their share), a job of that many builds.
    JobSystem& next_workers(u32 builds);
    // Bricks are prepared on the workers (start_build only hands them their keys, a batch a job):
    // each finds what is over its brick and copies it out, reading the copies, their grid and the
    // water's boxes under m_scene_lock; then rules out what has no triangle near and builds.
    struct WaterBody;
    struct FarBody;
    struct FindScratch {
        std::vector<u32> found;
        std::vector<Copy> copies; // those found, as they were while the scene was held
        std::vector<u32> taken;   // which instance each is
        std::vector<Copy> sorted; // (take's, to put them in the instances' order)
        std::vector<u32> seen;
        u32 stamp = 0;
        u64 scene = 0; // whose `seen` it holds (a thread may work for one scene after another)
        std::vector<std::shared_ptr<const WaterBody>> water; // the bodies over the brick
        std::vector<std::shared_ptr<const FarBody>> far_tiles; // and the far tiles
        std::vector<u32> triangles;                           // (gather_water's)
    };
    struct GatherRun { // runs of one mesh at one detail (a scatter cell's) look it up once
        MeshId last_mesh = ~MeshId{0};
        i32 last_exponent = 0;
        bool last_point = false;
        bool have = false;
    };
    void submit_batch();
    void hand_over(JobSystem& jobs, std::function<void()> job);
    // A worker, or the main thread helping (`here`): false if another has it.
    bool work(Build& build, bool here);
    // With a share of the scene held (one after another, for a brick over many): what is over the
    // brick, copied into the scratch. Then, with none: ruled out, the rest made the build's
    // items; false when a mesh was never looked up (`unknown`): the main thread's to look up
    // (once the brick has gone back m_most_sent_back times: true, built without them, `partial`).
    // `one_share`: false from take if one share does not find them all (the main thread's own
    // way of beginning it then: begin_here).
    bool take(const Build& build, FindScratch& scratch, bool one_share);
    bool prepare(Build& build, FindScratch& scratch);
    void begin_here(const std::shared_ptr<Build>& build, const MeshLookup& meshes);
    static void gather_water(Build& build, std::span<const std::shared_ptr<const WaterBody>> bodies,
                             std::vector<u32>& triangles);
    // Copies an instance into the build. `meshes` null (a worker): false when its mesh was never
    // looked up, which only the main thread may do.
    bool gather_item(Build& build, const Copy& copy, GatherRun& run, const MeshLookup* meshes);
    // The cache entry of a mesh already looked up (`known`; null: the mesh is missing). `hold`:
    // keeps it for a caller that is not the main thread.
    MeshCache* known_mesh(MeshId id, bool& known, std::shared_ptr<MeshCache>* hold);
    std::shared_ptr<const Cut> cut_for(MeshCache& cache, i32 exponent, bool point);
    void ensure_grid(MeshCache& cache);
    // Whether the instance's triangles may reach into `box` (world; a brick of voxels `voxel`
    // wide, taken two voxels wider each way for the simplified cuts a build draws): false only when
    // its mesh has none there, by the mesh's grid. An instance small enough to be built as a
    // point always may.
    bool may_touch(const Copy& copy, MeshCache& cache, const Box& box, double voxel);
    // Copies what is over m_gathering, until done (then a worker builds it: true) or out of time.
    bool gather(const MeshLookup& meshes, const std::function<bool()>& out_of_time);
    // Copies a built brick to the pool (and marks it again if something over it changed
    // meanwhile); false if out of memory.
    bool finish_build(rhi::CommandList& cmd, bool& pool_writable, const Build& build);
    bool place_build(rhi::CommandList& cmd, bool& pool_writable, const Build& build);
    // Drops builds no thread has taken whose bricks left the window (all of them: `all`).
    void cancel_builds(bool all);
    void touch_building(const Box& box); // a change there: the bricks under way are built again after
    void set_slot(u32 level, u32 slot, u32 value, const voxel::BrickCoord& brick);
    void remove(u32 level, u32 slot, const voxel::BrickCoord& brick); // to k_no_brick, freeing its brick
    void forget_stand_in(u32 level, u32 index); // a pool brick freed or rebuilt
    void grow_filled(u32 level, const voxel::BrickCoord& brick);
    void tighten_filled(u32 level);
    void upload_tables(rhi::CommandList& cmd);

    rhi::Device& m_device;
    voxel::Clipmap m_clipmap;
    u32 m_capacity = 0;
    rhi::BufferHandle m_pool;
    rhi::BufferHandle m_table;

    // Per level and slot: the pool index there (k_no_brick, k_unbuilt) and
    // the brick it is for.
    std::vector<u32> m_slots;
    std::vector<voxel::BrickCoord> m_slot_bricks;
    std::vector<u32> m_dirty_lo; // per level: slots [lo, hi) to upload
    std::vector<u32> m_dirty_hi;
    std::vector<u32> m_unbuilt;  // per level: k_unbuilt slots
    std::vector<voxel::BrickBox> m_filled; // per level: around its bricks
    std::vector<bool> m_loose;   // per level: m_filled may be loose
    std::vector<u32> m_free;     // pool indices
    std::vector<u32> m_owner;    // per pool index: the slot (level * slots + slot) it was put in last
    std::vector<u32> m_placed;   // this frame's (placed())
    std::vector<u32> m_rebuilt;
    std::vector<u64> m_placed_at; // per pool index (placed_at())
    u64 m_placements = 0;
    u32 m_used = 0;
    std::vector<std::array<u32, voxel::k_brick_voxels / 32>> m_occupancy; // per pool index (probe)
    std::vector<BrickFaces> m_faces;     // per pool index (faces())
    std::vector<u8> m_has_stand_in;      // per pool index: any stand-in voxel
    std::vector<u32> m_stand_in_bricks;  // per level: pool bricks with stand-in voxels

    // Work. Bricks to build, coarsest level first:
    std::unordered_set<Key, KeyHash> m_pending;
    std::vector<std::deque<Key>> m_order; // per level (may hold stale keys): never built
    // Bricks built already and to be built again (what is in them changed), after every one never
    // built, oldest first whatever their level: else a coarse brick (2 km across) that something
    // in changes while it is built (scatter streaming in round it) goes back before everything
    // nearer, again and again, and nothing nearer is ever rebuilt. They show what they had meanwhile.
    std::deque<Key> m_again;
    std::unordered_set<Key, KeyHash> m_retry; // did not fit in the pool
    // Boxes whose bricks are still to be found or marked, oldest first:
    std::deque<Job> m_jobs;
    u32 m_rebuild_jobs = 0;    // of a full rebuild, still queued
    bool m_rebuild_again = false;
    std::vector<voxel::BrickBox> m_job_bounds; // per level: around its queued jobs (count 0: none), for holds()
    std::vector<std::vector<voxel::BrickBox>> m_job_boxes; // per level: the queued jobs' boxes
    float m_stand_in_radius = 0.0f;
    struct MaterialLook {
        Vec3 color{};
        float coverage = 1.0f;
        float canopy = 0.0f;
        bool leafy = false;
        bool leaves = false;
        bool sways = false;
        voxel::Turn turn = voxel::Turn::stays;
        bool operator==(const MaterialLook&) const = default;
    };
    std::vector<MaterialLook> m_material_looks; // per material row, as last seen
    std::vector<u8> m_material_changed;         // per material row: changed this update (scratch)
    // The regions waiting (m_changed: how many hold each changed instance).
    void queue_old(const Box& box);
    void queue_fresh(const Box& box);
    struct WaterPiece {
        Box box;                  // where its triangles are within its square
        std::vector<u32> triangles; // into the body's (a triangle in each square it crosses)
    };
    struct WaterBody {
        Box box;
        Vec3 color{};
        std::vector<DVec3> corners; // three a triangle, world
        std::vector<WaterPiece> pieces;
        u64 hash = 0; // its corners and colour
    };
    // Shared with a build in flight (it keeps the bodies it gathered from).
    std::vector<std::shared_ptr<const WaterBody>> m_water;
    u64 m_water_hash = 0;
    u64 m_water_version = 0;
    std::vector<u32> m_water_triangles; // (gather_water's, on the main thread)
    bool water_over(const Box& box) const; // any water piece, or far tile, over it
    // A far tile as held: its box (its columns' reach) and its columns packed (8 bytes each: half a
    // kilobyte a tile, where FarTile's own are three times that), and all of them as one column
    // (what a level whose voxel is as wide as a tile adds: one block, not 64).
    struct FarColumn {
        u16 ground = 0; // over the tile's `base`, in k_far_ground_step
        u16 height = 0; // in k_far_height_step; 0: nothing there
        u8 r = 0, g = 0, b = 0; // the square root of each, of 255
        u8 cover = 0;           // of 255
    };
    static constexpr float k_far_ground_step = 0.05f, k_far_height_step = 0.01f;
    struct FarBody {
        Box box;
        FarTileKey key;
        float base = 0.0f; // the lowest column's ground
        std::array<FarColumn, k_far_tile_columns * k_far_tile_columns> columns{};
        std::array<u16, k_far_tile_columns> turns{}; // two bits a column (row by row): voxel::Turn, most of it
        FarTileColumn whole; // (cover: of the whole tile)
        FarTileColumn column(u32 k) const; // as it was given, to the steps above
    };
    // Tiles are kept by the group of k_far_group a side they are in (512 m): what looks for the
    // tiles over a wide box (a find job, a coarse brick) looks at the groups' boxes, not at tens
    // of thousands of tiles.
    static constexpr i32 k_far_group = 8;
    struct FarGroup {
        std::array<std::shared_ptr<const FarBody>, k_far_group * k_far_group> tiles; // (shared with builds in flight, as the water's bodies)
        u32 count = 0;
        u32 at = 0; // where it is in m_far_list
        Box box;    // of its tiles
    };
    struct FarKeyHash {
        usize operator()(const FarTileKey& k) const {
            return std::hash<u64>()(static_cast<u64>(static_cast<u32>(k.x)) << 32 | static_cast<u32>(k.z));
        }
    };
    std::unordered_map<FarTileKey, FarGroup, FarKeyHash> m_far; // by group
    // The groups held, in no order. A find job walks it a slice a frame from its end down: a group
    // that joins meanwhile goes on the end (its tiles file their own region), and one that leaves
    // is replaced by the last, which the job has passed: none still to come is skipped.
    std::vector<FarTileKey> m_far_list;
    u32 m_far_count = 0; // tiles held
    static FarTileKey far_group_of(const FarTileKey& tile);
    static u32 far_slot_of(const FarTileKey& tile); // in its group's tiles
    // Calls `each(body)` for every far tile whose box overlaps `box`, until one returns false (by
    // the groups' squares when the box is small, else a walk over all groups).
    template <typename Each>
    void far_over(const Box& box, const Each& each) const;
    // Marks the bricks of `level` in `within` under the group's tiles (a level whose bricks are half
    // a group wide or more: under the group's box).
    void mark_far(u32 level, const voxel::BrickBox& within, const Box& around, const FarGroup& group);
    static void gather_far(Build& b, std::span<const std::shared_ptr<const FarBody>> bodies);
    void queue_changed(u32 index);
    Region& region_for(const Box& box);
    std::unordered_map<u64, Region> m_regions;
    std::deque<u64> m_region_order;
    u64 m_next_own_region = 0; // keys for boxes too big to share one
    std::vector<u32> m_changed; // by copy: how many regions wait on it
    u32 m_changed_count = 0;    // copies some region waits on
    u64 m_copies_stamp = 1;     // copies_stamp()

    // What the bricks are built from.
    std::vector<Copy> m_copies;
    std::vector<MeshId> m_copy_mesh; // each copy's mesh, packed (looked through whenever meshes come and go)
    std::vector<u32> m_copy_material; // and its material (whenever a material row looks different)
    std::vector<CellRange> m_seen_cells;    // FrameInput::cells as last seen
    std::vector<CellRange> m_changed_cells; // this update's (scratch)
    std::unordered_map<Cell, std::vector<u32>, CellHash> m_grid;
    // The grid's cells by coarse cell (k_coarse cells a side): big boxes
    // (coarse bricks, whole windows) look at the coarse cells they cover,
    // not every cell of the grid. Points into m_grid's nodes, which stay put.
    static constexpr i32 k_coarse_shift = 4;
    struct Fine {
        Cell cell;
        const std::vector<u32>* list = nullptr;
    };
    std::unordered_map<Cell, std::vector<Fine>, CellHash> m_coarse;
    static Cell coarse_of(const Cell& c) {
        return {c.x >> k_coarse_shift, c.y >> k_coarse_shift, c.z >> k_coarse_shift};
    }
    std::vector<u32> m_large; // instances spanning too many cells
    std::vector<u32> m_seen;  // per copy: the find() that last saw it
    u32 m_find_stamp = 0;
    // The same for the find job finding (only the front job runs: one at a time), kept with the
    // copies as they shift (remove_range).
    std::vector<u32> m_job_seen;
    u32 m_job_stamp = 0;
    // A find job's cells over `box` (Job::cells), and one share of its walk: false while cells
    // are left once the clock says so.
    void list_cells(const Box& box, std::vector<Cell>& out) const;
    template <typename OutOfTime>
    bool find_share(Job& job, const Box& box, const OutOfTime& out_of_time);
    std::vector<u32> m_found;
    u64 m_meshes_version = ~u64{0};
    // (Shared: a worker looking at an entry keeps it though the mesh is forgotten meanwhile.)
    std::unordered_map<MeshId, std::shared_ptr<MeshCache>> m_meshes;
    // Takes `mesh` out of m_meshes (m_mesh_mutex held). What is cached of a detailed mesh
    // takes milliseconds to free: left to free_later (giant/core/free_later.h).
    void let_go_of_cache(MeshId mesh);
    std::vector<MeshId> m_forgotten; // by forget_mesh, for the next see_changes
    // Cached as missing: looked up again when the meshes change (the rest stay as they are until
    // forget_mesh: a mesh never changes once added, so the cache is not walked every time one is
    // added, which streaming does every frame).
    std::unordered_set<MeshId> m_missing;
    std::unordered_map<MeshId, MeshId> m_stands_for; // stands_for: a mesh, and the removed one it replaced
    std::unordered_set<MeshId> m_stood_seen; // of m_stands_for's meshes: told before the last update (not taken up by it)
    void stand_in_copy(u32 index, const Instance& in, std::span<const Material> materials, const MeshLookup& meshes);

    // Bricks being built, on m_build_jobs' workers (or, with time to spare, the main thread),
    // each from what was over it when the thread preparing it copied that out (so changes after
    // cannot touch it: they set `again`, and it is built once more after). Copied to the pool as
    // each is done.
    std::deque<std::shared_ptr<Build>> m_builds;
    std::shared_ptr<Build> m_gathering; // the one of them whose instances are being copied
    std::vector<std::shared_ptr<Build>> m_batch; // waiting ones not handed to a worker yet
    std::unordered_map<Key, Build*, KeyHash> m_building; // m_builds by brick
    // The builds a change must look at (touch_building): those that have read the scene, listed
    // the first time one is asked for while the scene is held (Writing), and again the next time.
    std::vector<Build*> m_touchable;
    bool m_touchable_ready = false;
    u64 m_serial = 0; // this scene among all ever made (FindScratch::scene)
    bool m_prepare_on_workers = true;
    bool m_main_thread_helps = true;
    u64 m_prepared_on_workers = 0;
    u64 m_begun_here = 0;
    double m_handoff_ms = 0.0; // this update's (VoxelStats::handoff_ms)
    u64 m_sent_back = 0;
    // A brick a worker meets a mesh never looked up over goes back to the workers this many times
    // (the main thread looking the meshes up each time), then a worker builds it without those
    // instances, and it is built again once the main thread has looked their meshes up
    // (Build::partial). None by default: in a stress test of meshes streaming in and out under a
    // 90 m/s flight, going back cost the main thread a fifth more time in all than building
    // partial at once (6,500 trips for 800 partial builds, against none for 2,800), with no
    // worse frame and as quick to settle. Such a mesh was dropped by the streaming: its
    // instances are mostly going too.
    std::atomic<u32> m_most_sent_back{0}; // (read by the workers)
    u64 m_partial = 0;
    u64 m_begun_rescued = 0;
    u32 m_most_in_a_brick = 0;
    u32 m_most_water_in_a_brick = 0;
    u32 m_most_blocks_in_a_brick = 0;
    u64 m_writes = 0; // times the scene was written (Writing): read with a share of m_scene_lock
    u64 m_progress_at = 0; // the update a brick a worker prepared was last finished in
    std::atomic<usize> m_copy_count{0}; // m_copies.size(), for a worker to size its scratch by
    // What the workers read while they prepare bricks (the copies, the grid they are filed in,
    // the water's bodies) changes only while the main thread holds this whole (Writing); a worker
    // holds a share of it to find and copy out what is over one brick, or a part of one over
    // many (microseconds: the main thread waits for it), and stands back while m_writing.
    std::shared_mutex m_scene_lock;
    std::atomic<bool> m_writing{false};
    struct Writing {
        explicit Writing(VoxelScene& voxels);
        ~Writing();
        Writing(const Writing&) = delete;
        Writing& operator=(const Writing&) = delete;
        VoxelScene& scene;
    };
    // The mesh cache's map, and each mesh's cuts and grid as they are made.
    std::mutex m_mesh_mutex;
    u64 m_updates = 0; // update() calls, for how long a build has waited for a worker
    double m_inline_ms = 0.0;  // what a small build on the main thread has been taking (a running average)
    u32 m_inline_skipped = 0;  // small builds handed to the workers since the last built here
    bool building(const Key& key) const { return m_building.count(key) != 0; } // in m_builds
    WaitGroup m_build_group; // (counted only, never waited on: its jobs run on two JobSystems)
    // Batches handed to m_more_jobs not finished yet: while there are none, take_bulk shares its
    // copying with those workers (waiting on them can then never run a build, which would wait
    // for the scene the main thread is writing).
    std::atomic<u32> m_more_queued{0};
    VoxelStats m_stats;
    bool m_overflow_logged = false;
    // The two job systems last but for plain values: destroyed (finishing their jobs) before
    // everything above, which their jobs use (work() reads the scene through `this`). Nothing
    // with a destructor may be declared after them.
    JobSystem m_build_jobs;
    // More of them behind a loading screen (none: no cores for them), given every (base + more)th
    // build past the base's share while update's budget says so.
    std::unique_ptr<JobSystem> m_more_jobs;
    bool m_helping = false; // the last update's budget was a loading screen's
    u32 m_submitted = 0;
    u64 m_more_handed = 0; // builds given to m_more_jobs, ever
    u64 m_ruled_out = 0;
    std::atomic<bool> m_ruling_out{true}; // (read by the workers)
};

} // namespace giant::render
