// What stands along roads made solid: while simulating, the roadside props (road_props.h) near the camera and near
// those big enough to reach further are put in the scene as its guests (world::Scene::put_guest): found by the
// physics as a placed kit is (Scene::find_here), so they are walked into, kicked, blown up and drawn in pieces as any
// breakable kit, but no command finds, lists or saves them. One that broke stays while the run lasts, however far away;
// stopping stands them all up again. What a game's save or `keep_damage` keeps of one is kept by its id, which its
// road's name, its rule and its slot make (road_prop_id): it lies broken again when it is loaded.
#pragma once

#include "road_props.h"

#include "giant/sim/scene_physics.h"
#include "giant/world/scene.h"

#include <span>
#include <unordered_map>
#include <utility>
#include <vector>

namespace giant::editor {

class RoadBodies {
public:
    // Somewhere props may be struck: those within `radius` metres (across the ground) are solid.
    struct Near {
        DVec3 at{};
        double radius = 0.0;
    };
    static constexpr double k_near_camera = 96.0; // metres
    static constexpr double k_slack = 32.0;       // a guest goes this much further out than it came
    static constexpr usize k_most = 1500;         // the nearest for each circle's size; what broke is over it
    static constexpr u32 k_every = 8;             // frames, at least, between looks for made props or changed ground

    // Once a frame, after RoadProps::update and before the scene is drawn. `pieces`: ScenePhysics::piece_poses.
    void update(world::Scene& scene, const RoadProps& props, std::span<const Near> near, bool simulating,
                const std::unordered_map<world::EntityId, std::vector<sim::PiecePose>>& pieces);

    // How far one `height` metres tall may strike them from where it stands.
    static double reach(double height) { return 32.0 + 1.5 * height; }

    struct Stats {
        usize guests = 0;
        u64 looks = 0; // times it looked round since the start
        usize cells = 0; // road cells looked in, the last time
    };
    const Stats& stats() const { return m_stats; }

private:
    struct Wanted {
        const RoadProp* prop = nullptr;
        double out = 0.0; // how far out in the circle it is most inside of: 0 its middle, 1 its edge
    };
    std::vector<Near> m_near; // as last looked round
    std::vector<Wanted> m_wanted;
    std::vector<const RoadProp*> m_props;
    std::vector<const RoadPropWire*> m_wires;
    std::vector<world::CellCoord> m_cells;
    std::vector<world::EntityId> m_gone;
    u32 m_since = 0; // frames since the last look
    std::vector<std::pair<world::CellCoord, world::EntityId>> m_kept; // Scene::each_kept_guest's
    u64 m_scene = 0, m_makes = ~u64{0}, m_count = 0, m_ground = ~u64{0}, m_damage = ~u64{0};
    bool m_on = false;
    Stats m_stats;
};

} // namespace giant::editor
