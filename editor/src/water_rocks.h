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
// box, turned and sized), cubes or spheres, shown, and the scatter's items
// placed near the camera that never fall (rocks: a tree's box is its crown),
// at least k_least_radius wide where they meet the water. A mesh or sphere
// is taken as round (its width at the surface as an ellipsoid's there, its
// box's level width at its middle); a cube as its box. The water's own
// current at its middle is what comes at it (world::water_at); a thing
// whose middle is out of the water (on a bank) is not counted.
//
// Nearest first, the bigger the farther they count (radius over distance),
// at most k_most for the renderer and k_most_physics for physics, none
// past k_reach. Nothing is looked at again on the frame path but what
// moved: entities' places are compared, each scatter cell's obstacles kept
// until it is placed again or the water changes.
#pragma once

#include "mesh_library.h"
#include "scatter_placer.h"

#include "giant/core/math.h"
#include "giant/core/types.h"
#include "giant/world/cell.h"
#include "giant/world/scene.h"
#include "giant/world/water.h"

#include <algorithm>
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
    static constexpr double k_rank_move = 4.0; // metres the camera comes before they are ranked again (nothing changed)

    struct Settings {
        bool on = true;
        bool operator==(const Settings&) const = default;
    };
    const Settings& settings() const { return m_settings; }
    void set_settings(const Settings& settings) { m_settings = settings; }

    struct Stats {
        u32 found = 0;     // near the camera this frame (within k_reach)
        u32 given = 0;     // to the renderer
        u32 entities = 0;  // of those found: entities
        u32 scatter = 0;   //                 scatter items
        u32 covered = 0;   //                 under the surface
        float ms = 0.0f;   // the update's time (main thread)
    };

    // `water_version` changes whenever the scene's water does
    // (WaterMeshes::version). `placer`, `meshes`: may be null (none of theirs).
    void update(const world::Scene& scene, u64 water_version, const MeshLibrary* meshes,
                const ScatterPlacer* placer, const DVec3& camera);

    // This frame's, nearest (by radius over distance) first: the renderer's
    // (at most k_most), physics' (at most k_most_physics, the same first).
    std::span<const world::WaterObstacle> near() const {
        return std::span<const world::WaterObstacle>(m_near).first(std::min<usize>(m_near.size(), k_most));
    }
    std::span<const world::WaterObstacle> near_physics() const { return m_near; }
    const Stats& stats() const { return m_stats; }

    // The obstacle a thing with this box (its own, before `t`) makes in
    // `water`, if any. `round`: an ellipsoid in its box (else the box).
    static std::optional<world::WaterObstacle> obstacle_of(std::span<const world::Water> water, const Vec3& box_min,
                                                           const Vec3& box_max, const world::Transform& t, bool round);

private:
    struct Body {
        double x0 = 0.0, z0 = 0.0, x1 = 0.0, z1 = 0.0;
        bool everywhere = false; // the sea
    };
    void rank(const DVec3& camera);
    bool near_water(double x0, double z0, double x1, double z1) const;
    std::optional<world::WaterObstacle> of(const world::Scene& scene, const Vec3& lo, const Vec3& hi,
                                           const world::Transform& t, bool round) const;

    // An entity's, by its place in the scene's list (all forgotten when the list changes).
    struct Kept {
        world::EntityId id = 0;
        world::Transform transform;
        world::Shape shape = world::Shape::cube;
        std::string mesh_name;
        const MeshLibrary::Mesh* mesh = nullptr;
        u64 looked = 0; // the frame it was last worked out (0: never)
        bool has = false;
        world::WaterObstacle obstacle;
    };
    struct CellKept {
        u64 serial = 0;
        u64 seen = 0;
        std::vector<world::WaterObstacle> obstacles;
    };

    Settings m_settings;
    Stats m_stats;
    u64 m_water_version = ~u64{0};
    u64 m_frame = 0;
    std::vector<Body> m_bodies;
    std::vector<Kept> m_entities;
    u64 m_list_identity = 0;
    u64 m_list_edits = ~u64{0};
    std::unordered_map<world::CellCoord, CellKept, world::CellCoordHash> m_cells;
    std::vector<std::pair<double, world::WaterObstacle>> m_ranked; // (distance over radius, it)
    std::vector<world::WaterObstacle> m_near;
    DVec3 m_ranked_at{};
    bool m_ranked_once = false;
};

} // namespace giant::editor
