// Icicles under what overhangs near the camera, by themselves: while snow lies and it freezes they hang
// from the edges of roofs, balconies and decks (Scene::icicles says how much of them, 0 none).
//
// The edges are found from what the physics has there, whatever it was built of: the ground round the
// camera is gone over in tiles of 4 m, the first surface under the sky asked for at every half metre; where
// it drops by k_drop or more from one to the next the edge is closed in on, and the edge's two crossings
// of a half-metre square joined. Along each such stretch, at places from a hash of where it is, the
// underside is asked for from below: only what overhangs open air has one (a wall, a crate on the ground
// has none). A few dozen rays a frame (k_rays), so no frame waits for it, nearest tiles first; tiles
// found are asked again in turn, and each icicle whether what it hangs from is still there (k_checks a
// frame), so they go with a roof that went.
//
// Drawn as figures' slots are (scene_render.h FigureDraws: a chunk a tile, sent again only when what
// hangs in it changed), kept out of the voxel world. Not saved: the same edges always bear the same ones.
#pragma once

#include "scene_render.h"

#include "giant/core/math.h"
#include "giant/core/types.h"
#include "giant/geometry/clusters.h"
#include "giant/render/renderer.h"
#include "giant/world/scene.h"
#include "giant/world/weather.h"

#include <array>
#include <functional>
#include <optional>
#include <unordered_map>
#include <vector>

namespace giant::editor {

class Icicles {
public:
    static constexpr double k_reach = 32.0;    // metres round the camera
    static constexpr double k_tile = 4.0;      // metres a side
    static constexpr u32 k_squares = 8;        // half-metre squares a tile's side
    static constexpr double k_drop = 0.5;      // metres an edge is over what lies past it, at least
    static constexpr double k_thick = 1.5;     // metres from an edge's top to its underside, at most
    static constexpr double k_air = 0.4;       // metres of open air under it, at least
    static constexpr double k_level = 0.2;     // its rise along itself, at most (a gable's slope sheds its water)
    static constexpr u32 k_rays = 64;          // a frame, for tiles not looked at yet
    static constexpr u32 k_rays_again = 16;    // a frame, once all have been
    static constexpr u32 k_checks = 8;         // icicles a frame asked whether they still hang from something
    static constexpr u32 k_shapes = 3;
    static constexpr u32 k_most_tiles = 128;   // with any (each a chunk of slots)

    // The first surface under (x, from_y, z), within `distance`: its height, or none.
    using Down = std::function<std::optional<double>(double x, double z, double from_y, double distance)>;
    // The first surface over the point, within `distance`: its height, or none.
    using Up = std::function<std::optional<double>(const DVec3& from, double distance)>;

    struct Stats {
        u32 tiles = 0;   // looked at, near the camera
        u32 icicles = 0; // hanging
        u32 rays = 0;    // this frame
        bool waiting = false; // tiles near the camera not looked at yet
    };

    // How long they have grown, 0 none to 1: by the snow lying and the frost.
    static float grown(const std::optional<world::Weather>& shown, const world::Ground& ground);

    // `amount`: Scene::icicles. `seconds`: the game clock's (0, paused: nothing grows, edges are still found).
    void update(float amount, const std::optional<world::Weather>& shown, const world::Ground& ground, const DVec3& camera,
                double seconds, const Down& down, const Up& up);
    // What is known of the edges is forgotten (another scene).
    void clear();

    // `renderer` null: none are drawn. The shapes are made at the first call.
    void make_shapes(render::Renderer* renderer);
    // `with`: other draws (the far people's) before them, or null; good until the next call.
    const FigureDraws& draws(const FigureDraws* with);
    const Stats& stats() const { return m_stats; }

    struct Icicle {
        DVec3 at{};           // where it hangs from
        float length = 0.0f;  // metres, full grown
        float width = 0.0f;   // its radius at the top
        float yaw = 0.0f;
        u32 shape = 0;
        bool operator==(const Icicle&) const = default;
    };
    // Every one found, near the camera (tests).
    std::vector<Icicle> all() const;

    // An icicle's shape: a metre long, hanging from y = 0, a metre in radius at the top, rippled.
    static geometry::TriangleMesh shape(u32 which);

private:
    struct Key {
        i64 x = 0, z = 0;
        bool operator==(const Key&) const = default;
    };
    struct KeyHash {
        usize operator()(const Key& k) const {
            return static_cast<usize>(static_cast<u64>(k.x) * 0x9E3779B97F4A7C15ull ^ static_cast<u64>(k.z) * 0xC2B2AE3D27D4EB4Full);
        }
    };
    struct Tile {
        std::vector<Icicle> icicles;
        float shown = 0.0f; // how grown they are drawn
        u32 slot = ~0u;     // its chunk of slots (~0: none)
        u64 looked = 0;     // the look that found them, counted up
    };
    // The tile being looked at.
    struct Look {
        Key tile;
        u32 at = 0; // corners, then squares
        std::array<double, (k_squares + 1) * (k_squares + 1)> heights{};
        std::vector<Icicle> found;
        bool on = false;
    };
    struct Edge {
        DVec3 at{};
        Vec3 in{}; // towards the high side
    };

    bool step(const Down& down, const Up& up);
    void square(u32 index, const Down& down, const Up& up);
    std::optional<Key> next(bool& fresh);
    void finish();
    void draw(const Key& key, Tile& tile);
    void drop(Tile& tile);
    void check(const Up& up);

    std::unordered_map<Key, Tile, KeyHash> m_tiles;
    Look m_look;
    DVec3 m_camera{};
    double m_top = 0.0;
    u64 m_looks = 0;
    u64 m_version = 0;
    render::Renderer* m_renderer = nullptr;
    std::array<std::vector<render::MeshId>, k_shapes> m_meshes; // each a list of one (FigureDraw::meshes)
    world::Material m_material;
    std::vector<FigureDraw> m_slots;
    std::vector<u64> m_versions;
    std::vector<u32> m_free;
    std::vector<Key> m_slot_tiles; // whose each chunk of slots is, or was
    u32 m_check_slot = 0, m_check_at = 0;
    std::vector<FigureDraw> m_joined;
    std::vector<u64> m_joined_versions;
    FigureDraws m_draws;
    Stats m_stats;
};

} // namespace giant::editor
