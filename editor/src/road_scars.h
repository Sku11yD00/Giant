// What stomps leave on roads and trails (roads piece 3), while simulating: a dent pressed on a
// road (PhysicsState::take_dents: a crater, a footprint) cracks it (a cracks decal over the
// bowl, broken asphalt darker at its middle) and throws chunks of it out over the rim (slabs of
// the road's look, laid on the ground, no bodies: like rubble); one on a trail churns it to mud (a
// wet dark splat). The road's mesh itself bends into the dent (RoadMeshes follows the ground).
//
// Nothing is left floating or buried: a later dent clears the scars wholly inside its bowl (its
// ellipse, for a footprint; its own take their place) and crushes the chunks there, and lays the
// chunks within its reach on the ground as it now is (no corner under it); a decal's box spans
// the ground under its stamp (rim and slope too), made again where a dent reaches it. Stopping the simulation
// clears them all (the ground goes back too). At most k_max_scars are kept, the oldest dropped.
// They are drawn with their cell's ground (SceneFrame::road_scars): a cell whose scars changed
// in place (laid again) is made again in place with its ground; one that gained or lost a scar
// or a chunk is rebuilt whole. Ground changed by other than a dent (water wearing it) does not lay
// chunks again.
#pragma once

#include "physics_state.h"
#include "road_picture.h"

#include "giant/render/renderer.h"
#include "giant/world/cell.h"
#include "giant/world/ground_recipe.h"
#include "giant/world/roads.h"
#include "giant/world/terrain.h"

#include <span>
#include <unordered_map>
#include <vector>

namespace giant::editor {

// Fits a decal's box to the ground under its stamp (its middle and three rings out to its edge):
// from `under` metres below the lowest (or `floor`, if lower) to `over` above the highest. Whether
// it changed; false where there is no ground at its middle.
bool fit_decal_box(const world::Terrain& terrain, render::Decal& decal, double floor, double under = 1.0,
                   double over = 1.0);

struct RoadChunk {
    DVec3 position{};
    Quat rotation{}; // as it lies: `own` on the slope of the ground under it
    Quat own{};      // how it landed, as on level ground (its turn about up and a small tilt)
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
    // Its chunks' own look: the road's colour and images, as its mesh wears them (`look` above
    // is the two together: that colour times its colour image's average).
    Vec3 chunk_color{};
    world::MaterialMaps maps;
    float dry_roughness = -1.0f; // (RecipeStep::road_dry_roughness: its chunks are as dull as the road)
    RoadImageLook image{}; // (and how it wears its images: a picture of a road is no slab's)
    std::vector<render::Decal> decals;
    std::vector<RoadChunk> chunks;
};

class RoadScars {
public:
    // Once a frame, with the dents pressed since the last (and whether simulating: not, and
    // all are cleared; as they are when `runs` (PhysicsState::runs: a stop and start within a
    // frame, a game loaded) or `scene` (world::Scene::identity) changes). The roads and trails
    // are followed every frame (cheap when they are the same; worked out again when the recipe
    // changes, never first on a stomp's frame).
    void update(std::span<const PhysicsState::DentMark> dents, const world::GroundRecipe& recipe,
                const world::Terrain& terrain, bool simulating, u64 runs = 0, u64 scene = 0);
    // After it, the blows on the ground since the last (PhysicsState::take_knocks): one hard enough on a road cracks it
    // where it is, with no dent and nothing thrown out; not where it is broken already.
    void knock(std::span<const PhysicsState::GroundKnock> knocks, const world::Terrain& terrain);
    // The scars on a cell (their chunks drawn with `chunk_mesh`, a 1 m cube).
    // Each surfaced step's colour image's average colour (as RoadWear::set_tints).
    void set_tints(std::span<const Vec3> tints) { m_tints.assign(tints.begin(), tints.end()); }
    void on(world::CellCoord cell, std::vector<const RoadScar*>& out) const;
    // Cells whose scars changed since the last call.
    std::vector<world::CellCoord> take_changed();
    const std::vector<RoadScar>& scars() const { return m_scars; }

    // A road or trail is scarred where its cover under the dent is at least this.
    static constexpr float k_min_cover = 0.3f;
    static constexpr usize k_max_scars = 1024; // (about 1.2 MB; 8 minutes of footprints at two a second)
    // Chunks thrown by a crater, by its width (a footprint throws fewer), and their size.
    static constexpr u32 k_most_chunks = 12;
    render::MeshId chunk_mesh = render::k_no_mesh;

private:
    // How much of a road (or, `road` false, a trail) lies under the dent: the most cover at its
    // middle and round its bowl.
    float cover_under(const PhysicsState::DentMark& d, bool road);
    void scar(const PhysicsState::DentMark& d, bool road, const world::Terrain& terrain, bool cracks_only = false);
    void settle(const PhysicsState::DentMark& d, const world::Terrain& terrain);
    void clear();

    std::vector<world::SurfacedPath> m_paths;
    std::vector<std::pair<Vec3, float>> m_looks; // each surfaced step's road colour and roughness, in m_paths' order
    std::vector<Vec3> m_tints;                   // (set_tints)
    std::vector<u32> m_steps;                    // beside m_looks: each one's step in the recipe
    const world::GroundRecipe* m_recipe = nullptr; // (within update)
    std::vector<world::PathRun> m_runs;          // scratch
    u64 m_runs_seen = 0, m_scene_seen = 0;
    world::PathTiles m_tiles;
    std::vector<RoadScar> m_scars;
    std::vector<world::CellCoord> m_changed;
    u32 m_seed = 0x5ca2u;
};

} // namespace giant::editor
