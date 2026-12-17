// What stomps leave on roads and trails (roads piece 3), while simulating: a dent pressed on a
// road (PhysicsState::take_dents: a crater, a footprint) cracks it (a cracks decal over the
// bowl, broken asphalt darker at its middle) and throws chunks of it out over the rim (slabs of
// the road's look, laid on the ground, no bodies: like rubble); one on a trail churns it to mud (a
// wet dark splat). The road's mesh itself bends into the dent (RoadMeshes follows the ground).
//
// Nothing is left floating or buried: a later dent clears the scars wholly inside its bowl (its
// own take their place) and crushes the chunks there, and lays the chunks within its reach on
// the ground as it now is; a decal's box is deep enough for its bowl. Stopping the simulation
// clears them all (the ground goes back too). At most k_max_scars are kept, the oldest dropped.
// They are drawn with their cell's ground (SceneFrame::road_scars): a cell is rebuilt when its
// scars change.
#pragma once

#include "physics_state.h"

#include "giant/render/renderer.h"
#include "giant/world/cell.h"
#include "giant/world/ground_recipe.h"
#include "giant/world/roads.h"
#include "giant/world/terrain.h"

#include <span>
#include <unordered_map>
#include <vector>

namespace giant::editor {

struct RoadChunk {
    DVec3 position{};
    Quat rotation{};
    Vec3 size{1.0f, 1.0f, 1.0f};
};

// One dent's mark on a road or a trail.
struct RoadScar {
    world::CellCoord cell; // where its middle is (drawn with that cell)
    double x = 0.0, z = 0.0;
    double radius = 0.0;   // the dent's (its bowl's half width)
    bool road = true;      // a road's cracks and chunks; else a trail's mud
    Vec3 look{};           // the road's colour (chunks, the broken middle)
    float roughness = 0.75f;
    std::vector<render::Decal> decals;
    std::vector<RoadChunk> chunks;
};

class RoadScars {
public:
    // Once a frame, with the dents pressed since the last (and whether simulating: not, and
    // all are cleared).
    void update(std::span<const PhysicsState::DentMark> dents, const world::GroundRecipe& recipe,
                const world::Terrain& terrain, bool simulating);
    // The scars on a cell (their chunks drawn with `chunk_mesh`, a 1 m cube).
    void on(world::CellCoord cell, std::vector<const RoadScar*>& out) const;
    // Cells whose scars changed since the last call.
    std::vector<world::CellCoord> take_changed();
    const std::vector<RoadScar>& scars() const { return m_scars; }

    // A road or trail is scarred where its cover under the dent is at least this.
    static constexpr float k_min_cover = 0.3f;
    static constexpr usize k_max_scars = 256;
    // Chunks thrown by a crater, by its width (a footprint throws fewer), and their size.
    static constexpr u32 k_most_chunks = 12;
    render::MeshId chunk_mesh = render::k_no_mesh;

private:
    // How much of a road (or, `road` false, a trail) lies under the dent: the most cover at its
    // middle and round its bowl.
    float cover_under(const PhysicsState::DentMark& d, bool road) const;
    void scar(const PhysicsState::DentMark& d, bool road, const world::Terrain& terrain);
    void settle(const PhysicsState::DentMark& d, const world::Terrain& terrain);

    std::vector<world::SurfacedPath> m_paths;
    std::vector<world::RecipeStep> m_steps; // the surfaced steps (their road looks), in m_paths' order
    world::PathTiles m_tiles;
    std::vector<RoadScar> m_scars;
    std::vector<world::CellCoord> m_changed;
    u32 m_seed = 0x5ca2u;
};

} // namespace giant::editor
