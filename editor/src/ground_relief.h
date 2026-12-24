// Relief: the ground near the camera as dense meshes pushed up and down by
// its layers' relief images (world::TerrainLayer::relief_map), so stones
// in the images stand up with a true outline and cast real shadows. Not a
// trick in the pixel shader: real triangles, drawn through the same
// clusters and levels of detail as any dense mesh, so they are right for
// each eye of a headset and in every pass (shadows, voxels) without any
// of them knowing.
//
// The camera's tile and those around it (`reach`) are each built on a
// worker thread (AGENTS.md rule 9: nothing here stalls a frame), `detail`
// vertices to a height sample, and drawn in place of the tile's own mesh
// (TerrainMeshes::draw_instead) once the renderer can draw them; a tile
// out of reach and `keep` metres off goes back to its own, and so does one
// whose ground or paint changed, until it is built again. A tile comes into
// reach a whole tile away (64 m), where its relief is a pixel or two, so
// the change is not seen; one built late (after flying in fast) changes
// where it stands.
//
// What walks, falls or is scattered stands on the ground's heights, not on
// the relief (which is level on average: mid grey is the ground).
#pragma once

#include "terrain_meshes.h"

#include "giant/core/jobs.h"
#include "giant/core/math.h"
#include "giant/render/renderer.h"
#include "giant/world/terrain.h"

#include <algorithm>
#include <chrono>
#include <memory>
#include <mutex>
#include <span>
#include <string>
#include <unordered_map>
#include <vector>

namespace giant::texture {
struct Image;
}

namespace giant::editor {

// A relief image's heights (0 to 1, from its red), with smaller levels
// (each half the one before, averaged) so a coarse mesh reads no noise.
struct ReliefImage {
    struct Level {
        u32 width = 0;
        u32 height = 0;
        std::vector<float> heights; // rows top to bottom (v from 0)
    };
    // The first: the image itself, or its first level of at most k_max_side a side (1024 texels
    // a repeat are finer than the mesh by far at any tiling worth its relief).
    std::vector<Level> levels;
    static constexpr u32 k_max_side = 1024;
    // The heights worth the name: under `low` lie the darkest fiftieth of the image's texels,
    // over `high` its brightest (a scan's heights often fill a part of the range only). Where
    // patches meet, heights count between the two (stands()), on the mesh and in the colour alike.
    float low = 0.0f;
    float high = 1.0f;
    // A height between low (0) and high (1).
    float stands(float height) const {
        return high > low ? std::clamp((height - low) / (high - low), 0.0f, 1.0f) : 0.0f;
    }
    // At (u, v), which wrap, between the texels of the finest level whose
    // texels are at least `span` of a repeat wide (0: the image itself).
    // 0.5 (level) when there is no image.
    float at(double u, double v, double span) const;
};
ReliefImage relief_image(const texture::Image& image);
// What of the layers a relief mesh is made from (not their looks): tiles are made again when it changes.
u64 relief_layers_key(const std::vector<world::TerrainLayer>& layers);
bool load_relief_image(const std::string& path, ReliefImage& out, std::string& error);

// What a tile's relief mesh is made from.
struct ReliefInput {
    world::CellCoord cell;
    TileHeights heights; // (its skirt hangs from the relief's edges)
    u32 detail = 6;      // vertices a height sample, each way (1 to 16)
    struct Layer {
        world::TerrainLayer layer; // its bands, tiling and relief (the images' paths are not read)
        std::shared_ptr<const ReliefImage> image; // none: no relief from it
    };
    std::vector<Layer> layers;
    // Painted weights at samples 0 to samples() each way (the last the
    // next tiles' first): (samples + 1)^2 * k_paint_channels, or empty
    // (none painted here).
    std::vector<u8> paint;
};
// How far up (metres) the relief lifts the ground at a point of the tile,
// (x, z) metres from its corner, where the ground there is `height` high
// and `slope` degrees from level: each layer's image about mid grey times
// its relief, by how much of the layer shows (the stack the renderer
// draws: bands or paint, the larger, each covering those under it; without
// the sharpening by brightness at their edges).
float relief_at(const ReliefInput& in, double x, double z, float height, float slope);
// The tile's surface as tile_surface gives it, `detail` times finer each
// way, lifted by relief_at. Normals are the smooth ground's (the layers'
// normal maps shade the stones, as before; the mesh gives their outline
// and shadows).
TileSurface relief_surface(const ReliefInput& in);
// The surface's cluster hierarchy. A big one (k_relief_cut_triangles and over) is cut into four
// quarters built at the same time on `jobs`' threads and the calling one (the vertices on the
// cuts locked, so the quarters meet at every detail), then joined as one mesh: the build is
// single-threaded and takes about two seconds a million triangles.
// (A tile at the default detail, 295,000 triangles, is built whole: half a second of one worker
// keeps up with a walk, and a cut holds a thousand triangles more at the tile's coarsest level.)
inline constexpr usize k_relief_cut_triangles = 400'000;
geometry::ClusterMesh relief_clusters(const TileSurface& surface, JobSystem& jobs,
                                      usize cut_triangles = k_relief_cut_triangles);

// Detail by distance: a tile takes the whole `detail` only where the camera is within
// k_relief_full_metres of it (a vertex 6 cm apart is a pixel at some 60 m: farther tiles at the
// most detailed settings were paid for in seconds and memory and never drawn), half of it within
// k_relief_half_metres, a quarter beyond; never under the default 6 (or `detail`, if less).
inline constexpr double k_relief_full_metres = 24.0;
inline constexpr double k_relief_half_metres = 88.0;
u32 relief_detail_at(u32 detail, double metres);
// About how much memory relief takes at these settings at most (bytes): the tiles in reach and
// those kept a tile beyond, at their details by distance, some 150 bytes a triangle.
u64 relief_memory(u32 detail, i32 reach, u32 samples);

struct GroundReliefStats {
    u32 tiles = 0;     // drawn with relief
    u32 building = 0;  // being built, or built and waiting for the renderer
    u32 images = 0;    // relief images read
    u32 failed = 0;    // that could not be read
    bool held = false; // none is built now: the camera flies fast or high (max_speed, max_height)
    u64 built = 0;     // ever
    u64 triangles = 0; // in the drawn relief meshes, at full detail
    u32 finest = 0;    // the most detail a drawn tile has (by distance: `detail` only by the camera)
    float last_build_ms = 0.0f; // the last build's time on its worker
};

class GroundRelief {
public:
    // Without a renderer (tests), meshes are built and counted only.
    GroundRelief(render::Renderer* renderer, TerrainMeshes& ground);
    ~GroundRelief();
    GroundRelief(const GroundRelief&) = delete;
    GroundRelief& operator=(const GroundRelief&) = delete;

    // Once a frame, after the ground's own update: reads images the
    // layers newly name (on a worker), starts builds for tiles in reach
    // whose ground, paint or layers changed (nearest first, `builds` at
    // once), hands one built mesh a frame to the renderer and swaps it in
    // once it can draw, and lets go of tiles out of `keep`.
    void update(const world::Terrain& terrain, const DVec3& camera);
    // Blocks until every tile in reach is built and drawn (tests, tools
    // and a loading screen's end; never in a frame of play).
    void finish(const world::Terrain& terrain, const DVec3& camera);
    // Whether nothing in reach waits to be read, built or drawn.
    bool settled() const { return m_settled; }
    // The heights each layer's height image is read between where its patches meet, for the
    // renderer's layers (`out`, as the scene's `layers` in order): the relief's own, so the colour
    // changes hands where the mesh does. An image not read yet (or none): the texture is not read
    // (it stays named, so wanted), and the colour goes by its brightness until then.
    void height_ranges(const std::vector<world::TerrainLayer>& layers, std::span<render::TerrainLayer> out) const;
    GroundReliefStats stats() const;

    // Vertices a height sample each way: 6 is a vertex every 11 cm on 1 m samples, about
    // 300,000 triangles and 45 MB of memory a tile (0.6 s of one worker to build); 8 is 8 cm
    // finer for nearly twice both.
    u32 detail = 6;
    i32 reach = 1; // tiles each way from the camera's that get relief
    // A tile out of reach (so a whole tile or more away) keeps its relief while the camera is
    // within this many metres of it, so stepping back and forth over a tile's edge builds nothing.
    double keep = world::k_cell_size + 16.0;
    u32 builds = 1; // at once (a loading screen: more)
    bool on = true; // off: every tile draws its own mesh
    // No relief is built while the camera moves faster than this over the ground (metres a
    // second, smoothed over a quarter second) or is higher than this above it: what is flown
    // over is not looked at closely, and each tile built costs its voxels and shadows too.
    double max_speed = 25.0;
    double max_height = 120.0;
    // A move in one frame of more than this many metres, at more than this speed, is a cut (the
    // camera was put elsewhere), not flight: it does not count towards the speed.
    static constexpr double k_cut_metres = 64.0;
    static constexpr double k_cut_speed = 1500.0;
    float skirt_depth = 0.0f; // as TerrainMeshes::skirt_depth

private:
    struct Tile {
        render::MeshId mesh = render::k_no_mesh;    // drawn in the tile's place
        render::MeshId pending = render::k_no_mesh; // handed to the renderer, not yet drawable
        u64 key = 0;         // what `mesh` was made from (0: nothing drawn)
        u64 pending_key = 0;
        u64 wanted = 0;      // the build in flight's key (0: none)
        u64 failed = 0;      // a key whose mesh the renderer did not take: not built again
        u32 detail = 0;         // `mesh`'s (by distance when it was built: never built again for less)
        u32 pending_detail = 0;
        u32 wanted_detail = 0;  // the build in flight's
        u32 triangles = 0;
        u32 pending_triangles = 0;
        bool counted = false; // (without a renderer: counted as drawn)
    };
    struct Result {
        world::CellCoord cell;
        u64 key = 0;
        u32 detail = 0;
        std::shared_ptr<render::PreparedMesh> mesh; // (none without a renderer)
        u32 triangles = 0;
        float ms = 0.0f;
    };
    struct Image {
        std::shared_ptr<const ReliefImage> image; // none while being read, or failed
        bool done = false;
    };

    u64 key_of(const world::Terrain& terrain, world::CellCoord cell, u32 tile_detail) const;
    void start(const world::Terrain& terrain, world::CellCoord cell, Tile& tile, u64 key, u32 tile_detail);
    void drop(world::CellCoord cell, Tile& tile);
    void commit(world::CellCoord cell, Tile& tile); // its pending mesh takes the tile's place
    void take_results(const world::Terrain& terrain);

    render::Renderer* m_renderer;
    TerrainMeshes& m_ground;
    std::unordered_map<world::CellCoord, Tile, world::CellCoordHash> m_tiles;
    std::unordered_map<std::string, Image> m_images;
    std::vector<world::TerrainLayer> m_layers; // as last seen
    u64 m_layers_key = 0;
    u32 m_in_flight = 0;
    u64 m_built = 0;
    float m_last_build_ms = 0.0f;
    bool m_settled = true;
    bool m_finishing = false; // finish(): whatever the camera's speed
    bool m_seen = false;
    bool m_held = false;
    DVec3 m_last_camera{};
    std::chrono::steady_clock::time_point m_last_time{};
    double m_speed = 0.0;

    std::mutex m_mutex; // protects m_done and m_read
    std::vector<Result> m_done;
    std::vector<std::pair<std::string, std::shared_ptr<const ReliefImage>>> m_read;
    WaitGroup m_work;
    // A big tile's quarters (relief_clusters): three workers a step behind the frame's own threads,
    // and the tile's job itself. Their own pool: a tile's job waiting for its quarters can only help
    // with quarters, never start another whole tile inside itself.
    JobSystem m_quarters{3, JobSystem::Pace::deferred};
    JobSystem m_jobs{4}; // (one busy in play: `builds`); last: destroyed (finishing its jobs) first
};

} // namespace giant::editor
