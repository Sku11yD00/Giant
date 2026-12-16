// What stands in running water parts it (water plan W4e: water reacting to
// what is in it): rocks, piers, posts, a boulder just covered, found by
// themselves, nothing placed by hand. Each frame the things near the camera
// whose box meets a lake's or a river's surface (or lies just under it, by
// up to k_obstacle_covered of its width) are given to the renderer and to
// physics as world::WaterObstacles: the current parts round each (bow
// wave, dips at its sides), a wake runs behind it with eddies shed from
// either side in turn, foam piles at its nose, rings it and trails off
// behind (water.slang), and what floats or swims is carried round it,
// caught in its eddies (physics).
//
// What counts: the scene's fixed entities that are meshes (their file's
// box), cubes or spheres, shown, and the scatter's items placed near the
// camera that never fall (rocks: a tree's box is its crown), at least
// k_least_radius wide where they meet the water. Its width is its own box's
// across (sized, turned about up: a cube turned 45 degrees is no wider),
// a mesh or sphere taken as an ellipsoid (its width where the surface cuts
// it), a cube as its box (a circle of the same area). The water's own
// current at its middle is what comes at it (as world::water_at has it); a
// thing whose middle is out of the water (on a bank) is not counted.
//
// Nearest first, the bigger the farther they count (radius over distance),
// at most k_most for the renderer and k_most_physics for physics, none
// past k_reach. Nothing is worked out again on the frame path but what
// changed: an entity when it moves, changes or its mesh is loaded again
// (kept by its id), a scatter cell when it is placed again, within
// k_looks_per_frame things worked out a frame in all (the old ones standing
// till then), what lies near a body of water that changed (by its shape: the
// moving water's window cut out of the drawn water is no change); ranked
// again when anything did or the camera has come k_rank_move metres.
#pragma once

#include "mesh_library.h"
#include "scatter_placer.h"

#include "giant/core/math.h"
#include "giant/core/types.h"
#include "giant/world/cell.h"
#include "giant/world/scene.h"
#include "giant/world/water.h"

#include <algorithm>
#include <array>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace giant::editor {

class WaterRocks {
public:
    static constexpr double k_reach = 400.0;        // metres from the camera: none past it
    static constexpr float k_least_radius = 0.2f;   // metres at the surface, at least
    static constexpr float k_most_radius = 60.0f;   // metres: bigger is land, not a rock (an island)
    static constexpr u32 k_most = 32;               // for the renderer (render::k_max_water_obstacles)
    static constexpr u32 k_most_physics = 128;
    static constexpr double k_rank_move = 4.0;      // metres the camera comes before they are ranked again (nothing changed)
    static constexpr u64 k_rank_frames = 8;         // frames at least between rankings for scatter cells come in
    static constexpr usize k_looks_per_frame = 1024; // things worked out a frame, at most (entities and scatter points)

    struct Settings {
        bool on = true;
        bool operator==(const Settings&) const = default;
    };
    const Settings& settings() const { return m_settings; }
    void set_settings(const Settings& settings) { m_settings = settings; }

    struct Stats {
        u32 found = 0;     // near the camera (within k_reach), as last ranked
        u32 given = 0;     // to the renderer
        u32 entities = 0;  // of those found: entities
        u32 scatter = 0;   //                 scatter items
        u32 covered = 0;   //                 under the surface
        u32 cells_waiting = 0; // scatter cells still being looked through
        u32 things_waiting = 0; // entities changed, still to be worked out
        float ms = 0.0f;   // the update's time (main thread)
    };

    // `water_version` changes whenever the scene's water may have
    // (WaterMeshes::version: then its bodies are compared). `placer`,
    // `meshes`: may be null (none of theirs).
    void update(const world::Scene& scene, u64 water_version, const MeshLibrary* meshes,
                const ScatterPlacer* placer, const DVec3& camera);

    // This frame's, nearest (by radius over distance) first: the renderer's
    // (at most k_most), physics' (at most k_most_physics, the same first).
    std::span<const world::WaterObstacle> for_render() const {
        return std::span<const world::WaterObstacle>(m_near).first(std::min<usize>(m_near.size(), k_most));
    }
    std::span<const world::WaterObstacle> near_physics() const { return m_near; }
    const Stats& stats() const { return m_stats; }
    u64 rankings() const { return m_rankings; } // times ranked, all told (tests)
    u64 looks() const { return m_looks; }       // things worked out, all told (tests)

    // The water at a point, as world::water_at has it, from the bodies'
    // parts kept (each river's stretches apart), found through a grid.
    std::optional<world::WaterHere> water_here(double x, double z) const;

    // The obstacle a thing with this box (its own, before `t`) makes in
    // `water`, if any. `round`: an ellipsoid in its box (else the box).
    static std::optional<world::WaterObstacle> obstacle_of(std::span<const world::Water> water, const Vec3& box_min,
                                                           const Vec3& box_max, const world::Transform& t, bool round);

private:
    // A body's part: a lake, the sea (everywhere), or one of a river's stretches; and its box.
    struct Part {
        u32 water = 0;
        u32 segment = 0;
        double x0 = 0.0, z0 = 0.0, x1 = 0.0, z1 = 0.0;
    };
    std::optional<world::WaterObstacle> obstacle(const Vec3& lo, const Vec3& hi, const world::Transform& t,
                                                 bool round) const;
    // Takes the scene's water when its bodies changed; the boxes they covered, before and after, in `changed`.
    bool take_water(const world::Scene& scene, std::vector<std::array<double, 4>>& changed);
    bool near_water(double x0, double z0, double x1, double z1) const;
    void rank(const DVec3& camera);

    // An entity's (by its place in the scene's list; kept across a change of the list by id).
    struct Thing {
        world::EntityId id = 0;
        world::Transform transform;
        world::Shape shape = world::Shape::cube;
        std::string mesh_name;
        std::string mesh_key; // (its name as the library keeps it)
        const MeshLibrary::Mesh* mesh = nullptr;
        Vec3 box_lo{}, box_hi{}; // the mesh's box when worked out
        u64 looked = 0; // the frame it was last worked out (0: to be)
        bool stale = false; // changed, waiting for a frame's room to be worked out (its old one kept)
        bool has = false;
        world::WaterObstacle obstacle;
    };
    // An item's box (none: not a rock), for a layer list the placer shares between cells.
    struct ItemBox {
        bool rock = false;
        bool round = false;
        Vec3 lo{}, hi{};
    };
    struct Items {
        std::shared_ptr<const std::vector<world::ScatterLayer>> layers; // (held: its address is the key)
        std::vector<std::vector<ItemBox>> boxes;
        u64 seen = 0;
    };
    struct CellRocks {
        u64 serial = 0;     // the placement they are from (0: none yet)
        u64 building = 0;   // the placement being looked through (0: none)
        usize next = 0;     // its next point
        std::vector<world::WaterObstacle> obstacles;
        std::vector<world::WaterObstacle> made; // (being made)
        u64 seen = 0;
    };
    const Items& items_of(const std::shared_ptr<const std::vector<world::ScatterLayer>>& layers,
                          const MeshLibrary* meshes);
    static void fill(Items& items, const MeshLibrary* meshes);

    Settings m_settings;
    Stats m_stats;
    u64 m_frame = 0;
    u64 m_rankings = 0;
    u64 m_looks = 0;
    u64 m_water_version = ~u64{0};
    u64 m_mesh_version = ~u64{0};
    std::vector<world::Water> m_water; // the bodies as last taken
    std::vector<Part> m_parts;         // the visible ones'
    std::vector<u32> m_everywhere;     // parts anywhere (the sea)
    std::unordered_map<u64, std::vector<u32>> m_grid; // the rest, by k_grid square
    std::vector<Thing> m_things;
    u64 m_list_identity = 0;
    u64 m_list_edits = ~u64{0};
    std::unordered_map<const void*, Items> m_items;
    std::vector<const void*> m_items_changed; // (this frame: layer lists whose rocks' boxes changed)
    std::unordered_map<world::CellCoord, CellRocks, world::CellCoordHash> m_cells;
    std::vector<std::pair<double, world::WaterObstacle>> m_ranked; // (distance over radius, it)
    std::vector<world::WaterObstacle> m_near;
    DVec3 m_ranked_at{};
    bool m_ranked_once = false;
    bool m_cells_in = false; // scatter cells came in since the last ranking
    u64 m_ranked_frame = 0;
};

} // namespace giant::editor
