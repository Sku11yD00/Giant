// Roads (roads piece 2): a mesh along each ground recipe path whose surface is a road
// (world::RecipeStep::surface), laid on the ground the recipe flattened and crowned under it.
//
// Each road is cut into the terrain's tiles (one mesh a road a tile, in the tile's place, so a
// change rebuilds only the tiles it touches): the spline's samples (about a metre apart) whose
// piece lies over the tile make rows across the road, each row a few points on the ground
// (terrain.height_at, lifted a little so the ground never shows through) and a short wall down
// from each side, so where the ground falls away past the road its edge still meets it. The
// heights are read here, on the main thread (a few hundred a tile), and the meshes made on a
// worker (normals, tangents, clusters, and the renderer's packing), at most a few tiles a frame
// (AGENTS.md rule 9). Until a tile's new mesh can draw its old one keeps drawing.
//
// A tile is made again when what lies on it changes (the road moved, widened, its tiling) or the
// ground under or beside it does (sculpting, stomps: the road follows the dent). Its look (colour,
// roughness, maps) is taken at draw time: changing it rebuilds no mesh.
#pragma once

#include "giant/core/jobs.h"
#include "giant/geometry/mesh.h"
#include "giant/render/renderer.h"
#include "giant/world/cell.h"
#include "giant/world/ground_recipe.h"
#include "giant/world/terrain.h"

#include <memory>
#include <mutex>
#include <unordered_map>
#include <vector>

namespace giant::editor {

// How a road looks (its step's road_* fields).
struct RoadLook {
    Vec3 color{};
    float roughness = 0.75f;
    world::MaterialMaps maps;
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
};
// The strips' surface (two triangles a square, facing up), a wall `skirt` metres down from each
// side, uvs in metres / tiling (u across from the middle, v along), normals and tangents.
geometry::TriangleMesh road_mesh(const std::vector<RoadStrip>& strips, float tiling, float skirt);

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
    // TerrainMeshes::last_changes()): follows the recipe's roads, marks the tiles to make again,
    // takes finished meshes (swapping each in once it can draw) and starts the next few.
    void update(const world::Terrain& terrain, const world::GroundRecipe& recipe, const world::TerrainChanges& changed);
    // Blocks until every tile marked is made and drawn (tests and tools; never in a frame).
    void finish(const world::Terrain& terrain, const world::GroundRecipe& recipe);

    struct Piece {
        render::MeshId mesh = render::k_no_mesh;
        const RoadLook* look = nullptr;
    };
    // The road meshes drawn on a tile (in the tile's place: its corner at height 0).
    void pieces(world::CellCoord cell, std::vector<Piece>& out) const;
    // Tiles whose pieces (or their looks) changed since the last call.
    std::vector<world::CellCoord> take_changed();
    RoadMeshStats stats() const;

    // Metres the road floats over the ground (no flicker where the two meet), and its walls'
    // depth.
    static constexpr float k_lift = 0.04f;
    static constexpr float k_skirt = 0.35f;
    // Tiles whose heights are read a frame (the rest wait), and the most made by one job; and
    // the most time (ms) a frame's reading may take (the first tile always read; a tile of a
    // 12 m road is about 0.1 ms).
    u32 starts_per_frame = 4;
    float start_ms_per_frame = 0.3f;
    static constexpr usize k_batch = 8;

private:
    struct Road {
        std::vector<world::RecipePathPoint> points;
        float tiling = 4.0f;
        RoadLook look;
        std::vector<world::RecipePathSample> spline;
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
        u64 key = 0;        // of the runs' samples and tiling
        u64 marked = 0;     // the last mark (0: none waiting)
        u64 started = 0;    // the mark whose build is in flight or waits to draw (0: none)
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

    bool same_roads(const world::GroundRecipe& recipe) const;
    void follow(const world::GroundRecipe& recipe);
    void mark(world::CellCoord cell);
    void take_made();
    void swap_ready();
    void start(const world::Terrain& terrain);
    void drop(Tile& tile);
    std::vector<RoadStrip> strips_of(const world::Terrain& terrain, world::CellCoord cell, const Run& run) const;

    render::Renderer* m_renderer = nullptr;
    std::vector<Road> m_roads;
    std::unordered_map<world::CellCoord, Tile, world::CellCoordHash> m_tiles;
    std::vector<world::CellCoord> m_changed;
    u64 m_marks = 0;
    u64 m_built = 0;
    std::shared_ptr<Job> m_job;
    WaitGroup m_done;
    JobSystem m_jobs{1};
};

} // namespace giant::editor
