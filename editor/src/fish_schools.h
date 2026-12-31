// Fish near the camera: small schools that keep to deep enough water, hold
// their place in a current with their heads upstream, wander about where they
// live, and dart away from who wades in or falls in. Nothing is placed: where
// a school lives follows from the water itself (a square of the world has one
// or not, the same one each time it is come back to), as many as
// world::Water::fish says.
//
// Drawn as instances of eight meshes made at start-up, a tail beat's eight
// poses; no skeleton, no texture, no shadow, nothing made while playing.
//
// Bounded: k_most_schools schools and k_most_fish fish within k_reach; a few
// squares are looked at a frame, and each fish looks at the water ahead of it
// every eighth frame.
//
// View state: not undone, not saved.
#pragma once

#include "giant/core/types.h"
#include "giant/geometry/mesh.h"
#include "giant/render/renderer.h"
#include "giant/world/wake_field.h"
#include "giant/world/water.h"

#include <array>
#include <functional>
#include <optional>
#include <span>
#include <unordered_map>
#include <vector>

namespace giant::editor {

struct SceneFrame;

class FishSchools {
public:
    static constexpr usize k_poses = 8;
    static constexpr usize k_most_schools = 12;
    static constexpr usize k_most_fish = 128;
    static constexpr double k_reach = 55.0;       // metres from the eye a school comes in at (a hand-long fish: under a pixel or two)
    static constexpr double k_square = 20.0;      // a school at most to each square of the world this wide
    static constexpr float k_least_depth = 0.45f; // metres of water they keep to
    static constexpr float k_fear = 1.8f;         // metres from the edge of what moves at which they dart off

    // The ground's height at a place; nothing: not known (taken as deep).
    using Ground = std::function<std::optional<double>(double x, double z)>;
    // `seconds` of the game (0: they hold still). `movers`: what is in the water (WaterMovers::sources, by key).
    void update(std::span<const world::Water> water, const Ground& ground, const DVec3& eye,
                std::span<const world::WakeSource> movers, double seconds);
    void clear();

    // A fish a metre long, its nose along +z, in pose `pose` of k_poses of a tail beat.
    static geometry::TriangleMesh fish_mesh(usize pose);
    // Makes the meshes (at start-up).
    void make_meshes(render::Renderer& renderer);
    // Puts the fish at the end of the frame's instances, a cell and two materials of their own, and takes them off
    // again (before the frame is next made: scene_frame keeps its own lists as it left them).
    void add_to(SceneFrame& frame);
    void take_from(SceneFrame& frame);

    struct Fish {
        DVec3 at{};
        float vx = 0.0f, vz = 0.0f; // m/s over the ground
        float yaw = 0.0f;           // its nose along (sin yaw, cos yaw)
        float pitch = 0.0f;
        float size = 0.2f;   // metres long
        float beat = 0.0f;   // of its tail, 0 to 1
        float grown = 0.0f;  // 0 to 1: comes and goes by growing
        float afraid = 0.0f; // seconds it still darts
        float flow_x = 0.0f, flow_z = 0.0f;
        float slot_x = 0.0f, slot_z = 0.0f, slot_y = 0.0f; // its place in the school
        double level = 0.0, bed = 0.0;
        bool turned_back = false; // no water for it ahead
        bool silver = false;
        u32 school = 0;
    };
    std::span<const Fish> fish() const { return m_fish; }
    usize schools() const { return m_schools.size(); }

private:
    struct School {
        u64 key = 0;
        i64 square_x = 0, square_z = 0;
        double home_x = 0.0, home_z = 0.0;
        double seconds = 0.0; // of its wandering
        bool leaving = false;
    };
    struct Place {
        double level = 0.0, bed = 0.0;
        float flow_x = 0.0f, flow_z = 0.0f;
        float fish = 0.0f;
    };
    // The water at a place, if it is deep enough by `least`.
    static std::optional<Place> water_for(std::span<const world::Water> water, const Ground& ground, double x, double z, float least);
    void look_for_schools(std::span<const world::Water> water, const Ground& ground, const DVec3& eye);

    std::vector<School> m_schools;
    std::vector<Fish> m_fish; // a school's together
    std::unordered_map<u64, std::array<double, 2>> m_was; // where each mover was
    std::vector<std::array<float, 4>> m_scares;           // x, z (from the eye), radius, speed
    u32 m_square = 0; // the next square to look at
    u32 m_frame = 0;
    std::array<render::MeshId, k_poses> m_meshes{};
    bool m_made = false;
    u64 m_version = 0;
    usize m_added_instances = 0, m_added_materials = 0, m_added_cells = 0; // the lists' sizes with them on
    usize m_own_instances = 0;
};

} // namespace giant::editor
