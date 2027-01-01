// Roads (roads piece 2): a mesh along each ground recipe path whose surface is a road
// (world::RecipeStep::surface), laid on the ground the recipe flattened and crowned under it.
//
// Each road is cut into the terrain's tiles (one mesh a road a tile, in the tile's place, so a
// change rebuilds only the tiles it touches): the spline's samples (about a metre apart) whose
// piece lies over the tile make rows across the road, each row a few points on the ground
// (terrain.height_at, lifted a little so the ground never shows through) and a short wall down
// from each side, so where the ground falls away past the road its edge still meets it. The
// heights are read here, on the main thread (about 850 a tile of a 12 m road), and the meshes made on a
// worker (normals, tangents, clusters, and the renderer's packing), at most a few tiles a frame
// (AGENTS.md rule 9), nearest the camera first, only tiles with ground and only where the near
// ground draws. Until a tile's new mesh can draw its old one keeps drawing.
//
// A tile is made again when what lies on it changes (the road moved, widened, its tiling) or the
// ground its rows read does (sculpting, stomps: the road follows the dent). Its look (colour,
// roughness, maps) is taken at draw time: changing it rebuilds no mesh. A road changed is worked
// out again alone (its spline, the tiles it lies over); the others keep theirs.
#pragma once

#include "road_picture.h"

#include "giant/core/jobs.h"
#include "giant/geometry/mesh.h"
#include "giant/render/renderer.h"
#include "giant/world/cell.h"
#include "giant/world/ground_recipe.h"
#include "giant/world/terrain.h"

#include <array>
#include <functional>
#include <limits>
#include <memory>
#include <mutex>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace giant::editor {

// How a road looks (its step's road_* fields).
struct RoadLook {
    Vec3 color{};
    float roughness = 0.75f;
    world::MaterialMaps maps;
    // How the weather lies on it (render::Material's road_*): metres a repeat of its texture, its
    // puddles and its tracks in snow.
    float tiling = 4.0f;
    float puddles = 1.0f;
    float tracks = 1.0f;
    float dry_roughness = -1.0f; // (RecipeStep::road_dry_roughness)
    RoadImageLook image{};
    bool operator==(const RoadLook&) const = default;
};

// One stretch of a road over a tile, as the worker makes it into a mesh: `rows` rows of
// `across` points (metres from the tile's corner), each row's distance along the road, its
// half width and its direction across (unit, x and z).
struct RoadStrip {
    u32 across = 0;
    std::vector<Vec3> points; // rows * across, left to right
    std::vector<float> along;
    std::vector<float> half;
    std::vector<Vec3> side; // unit, horizontal: from the left edge to the right
    // Each row's left and right edge (rows * 2; empty: none): 0 hard, else how far it frays into
    // the ground, 1 to k_road_soft_levels (the step's road_soft_edge; 0 where the edge lies on
    // another road).
    std::vector<u8> soft;
    // Each point (as `points`): 1 where it lies on another road and dips under that road's surface
    // (an edge point, or any point of a road's very end); empty: none.
    std::vector<u8> under;
    // Each row's left and right edge (rows * 2; empty: none): how near it is to another road, 1 on it
    // to 0 RoadMeshes::k_near metres off.
    std::vector<float> near;
    // Each row's left and right foot (rows * 2; empty: straight down): where the wall under that
    // edge ends, out from the road and under the ground there (RoadMeshes::k_bank).
    std::vector<Vec3> feet;
};
// A soft edge's mark, read by the renderer's shaders (common.slang's laid_uv): the edge's
// vertices (and its wall's) have their u moved a whole k_road_soft_shift repeats out for each
// level, which a wrapped texture does not see; the surface between such a vertex and the next
// one in fades into the ground's own shading. (Levels of detail keep it: the simplifier only
// ever joins a vertex to another, it makes none between two; and a soft edge's vertices and the
// next ones in are locked, so the strip between them stays as wide.)
inline constexpr u32 k_road_soft_levels = 7;
inline constexpr float k_road_soft_shift = 4096.0f;
// The strips' surface (two triangles a square, facing up), a wall `skirt` metres down from each
// side (or down to its feet), uvs in metres / tiling (u across from the middle, v along), normals and tangents. Into
// `locked` (when given): geometry::k_vertex_locked for each strip's first and last rows (walls
// too), where it meets the next tile's mesh, so every level of detail keeps the seam.
geometry::TriangleMesh road_mesh(const std::vector<RoadStrip>& strips, float tiling, float skirt,
                                 std::vector<u8>* locked = nullptr);
// How near a strip's left (or right) edge is to another road at row r, as its mesh's words have it:
// 1 on it (or over a cut from it), else under 1 (RoadStrip::near).
float edge_near(const RoadStrip& strip, usize r, bool right);
// The strips' width at each of their mesh's vertices (geometry::pack_laid), found by place.
std::vector<u32> road_words(const std::vector<RoadStrip>& strips, const std::vector<geometry::Vertex>& vertices);

struct RoadMeshStats {
    u32 tiles = 0;     // with a road on them
    u32 meshes = 0;    // drawn
    u32 waiting = 0;   // tiles to be made (again)
    u64 built = 0;     // ever
    u64 triangles = 0; // drawn
};

class RoadMeshes {
public:
    // Without a renderer (tests), meshes are made and counted only.
    explicit RoadMeshes(render::Renderer* renderer);
    ~RoadMeshes();
    RoadMeshes(const RoadMeshes&) = delete;
    RoadMeshes& operator=(const RoadMeshes&) = delete;

    // Once a frame, after the terrain's meshes took the terrain's changes (`changed`: theirs,
    // TerrainMeshes::last_changes()): follows the recipe's roads (only those changed are worked
    // out again; a look alone remakes no mesh), marks the tiles to make again, takes finished
    // meshes (swapping each in once it can draw) and starts the next few, nearest `camera` first.
    void update(const world::Terrain& terrain, const world::GroundRecipe& recipe, const world::TerrainChanges& changed,
                const DVec3& camera = {});
    // Blocks until every tile marked (that can be) is made and drawn (tests and tools; never in a frame).
    void finish(const world::Terrain& terrain, const world::GroundRecipe& recipe);

    struct Piece {
        render::MeshId mesh = render::k_no_mesh;
        const RoadLook* look = nullptr;
    };
    // The road meshes drawn on a tile (in the tile's place: its corner at height 0).
    void pieces(world::CellCoord cell, std::vector<Piece>& out) const;
    // Whether (x, z) lies on a road (within half its width of its line).
    bool covers(double x, double z) const;
    // Tiles whose pieces (or their looks) changed since the last call.
    std::vector<world::CellCoord> take_changed();
    RoadMeshStats stats() const;
    // The strips a tile's meshes would be made from now, of every road over it (tests and tools).
    std::vector<RoadStrip> strips(const world::Terrain& terrain, world::CellCoord cell) const;

    // Whether a tile's road is wanted now (set by the owner: where the near ground's tile draws,
    // FarGround::draws_tile; empty: every tile with ground). A tile not wanted waits, marked,
    // until it is; one with no ground is not made (its ground arriving marks it).
    std::function<bool(world::CellCoord)> wanted;

    // Metres the road floats over the ground (no flicker where the two meet; over the ground
    // anywhere under a square of it, not only at its points), and its walls' depth.
    static constexpr float k_lift = 0.04f;
    // A road lies this much higher for each road given before it (of every k_over_roads), so
    // crossing roads' surfaces do not share a height.
    static constexpr float k_over = 0.012f;
    static constexpr u32 k_over_roads = 5;
    // An edge lying on another road dips this far under the lowest a road's surface lies there.
    static constexpr float k_under = 0.008f;
    // Metres from another road within which a road's picture turns to an even tone (RoadStrip::near).
    static constexpr double k_near = 5.0;
    // The most a point is raised over its own ground to clear the ground between points.
    static constexpr float k_most_raise = 0.25f;
    static constexpr float k_skirt = 0.35f;
    // How far out (metres) the foot of a soft edge's wall stands: a low bank of the ground's own
    // look. Straight down, the crease at its foot lay in ambient shade, a dark dotted line beside
    // the road under a dull sky (the owner's PC, 2026-12-25).
    static constexpr double k_bank = 0.8;
    static constexpr double k_bank_under = 0.1; // the foot this far under the ground there, at least
    // Tiles whose heights are read a frame (the rest wait), the most made by one job, and the
    // most time (ms) a frame's reading may take (the first tile always read; a tile of a 12 m
    // road is about 850 points and ten times as many reads between them, some 0.5 ms: one
    // such tile a frame). Behind a loading screen (set_budgets): no limit.
    static constexpr u32 k_starts_per_frame = 4;
    static constexpr float k_start_ms = 0.3f;
    u32 starts_per_frame = k_starts_per_frame;
    float start_ms_per_frame = k_start_ms;
    static constexpr usize k_batch = 16;
    void set_budgets(bool loading) {
        starts_per_frame = loading ? u32{k_batch} : k_starts_per_frame;
        start_ms_per_frame = loading ? std::numeric_limits<float>::infinity() : k_start_ms;
    }
    // Jobs (each on its own worker) at once.
    static constexpr usize k_jobs = 2;

private:
    // A road's stretch over one tile: its runs of spline pieces (rows first to last + 1), a key of
    // the samples they read (one either side, for the rows' directions) and the box they read.
    struct Stretch {
        world::CellCoord cell;
        std::vector<std::pair<u32, u32>> runs;
        u64 key = 0;
        double x0 = 0.0, z0 = 0.0, x1 = 0.0, z1 = 0.0;
    };
    struct Road {
        std::vector<world::RecipePathPoint> points;
        float tiling = 4.0f;
        float soft = 1.0f; // road_soft_edge
        RoadLook look;
        std::vector<world::RecipePathSample> spline;
        std::vector<Stretch> stretches;
    };
    // A run of a road's spline pieces over a tile: rows first to last + 1.
    struct Run {
        u32 road = 0, first = 0, last = 0;
    };
    struct Drawn {
        render::MeshId mesh = render::k_no_mesh;
        u32 road = 0;
        RoadLook look;
        u32 triangles = 0;
    };
    struct Tile {
        std::vector<Run> runs;
        u64 key = 0;        // of the roads' stretches over it
        double x0 = 0.0, z0 = 0.0, x1 = 0.0, z1 = 0.0; // the box its rows read (metres)
        u64 marked = 0;     // when it was first marked and not yet started (0: not waiting)
        u64 started = 0;    // the mark whose build is in flight (0: none)
        std::vector<Drawn> drawn;
        std::vector<Drawn> pending; // uploaded, waiting until they can draw
        bool has_pending = false;
    };
    struct Job {
        struct Item {
            world::CellCoord cell;
            u64 mark = 0;
            std::vector<u32> roads;
            std::vector<std::vector<RoadStrip>> strips; // one list a road
            std::vector<float> tiling;
            // Made: one a road.
            std::vector<std::shared_ptr<render::PreparedMesh>> prepared;
            std::vector<u32> triangles;
        };
        std::vector<Item> items;
    };
    struct Slot {
        std::shared_ptr<Job> job;
        WaitGroup done;
    };

    void follow(const world::GroundRecipe& recipe);
    void mark(world::CellCoord cell);
    void take_made();
    void swap_ready();
    void start(const world::Terrain& terrain, const DVec3& camera);
    void drop(Tile& tile);
    std::vector<RoadStrip> strips_of(const world::Terrain& terrain, world::CellCoord cell, const Run& run) const;
    bool busy() const;

    render::Renderer* m_renderer = nullptr;
    std::vector<Road> m_roads;
    std::unordered_map<world::CellCoord, Tile, world::CellCoordHash> m_tiles;
    std::unordered_set<world::CellCoord, world::CellCoordHash> m_marked;  // tiles with `marked`
    std::unordered_set<world::CellCoord, world::CellCoordHash> m_pending; // tiles with `has_pending`
    std::vector<world::CellCoord> m_changed;
    u64 m_marks = 0;
    u64 m_built = 0;
    std::array<Slot, k_jobs> m_slots;
    JobSystem m_jobs{static_cast<u32>(k_jobs)};
};

} // namespace giant::editor
