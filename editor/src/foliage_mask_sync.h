// Grass masks to the GPU (world/dense_mask.h): keeps the renderer's
// foliage mask tiles (Renderer::set_foliage_mask) the dense layers' areas,
// outlines, erased dabs and water as the scene has them, on the same tiles
// FoliageGroundSync hands over (within the reach and a tile of the camera,
// let go two tiles behind). Only drawn masked layers count: a layer only
// kept out of water, in a scene with none, is not masked and costs nothing.
// Once a frame it asks whether the mask's rules changed (nothing allocated
// when not); when they did, only the tiles near what changed (an erased
// dab, a body of water's bounds, less the tiles a lake's level moving
// leaves as they were) are made again, or all for an area, outline or bit
// change; a stroke going on adds its new dabs alone. A tile under water
// rules is made again when its ground (or the ground its last texels read)
// changes, if some water reaches it. Each layer keeps its bit (world::
// DenseMaskBits, which the scene's foliage kinds read too: SceneFrame::
// mask_bits); a bit let go is given again once no tile shows it. Tiles are
// made on a worker, a batch at a time, tiles with no mask yet first, then
// nearest the camera, and handed over as they come in: a frame never waits
// (rule 9), and a tile shows its old mask until its new one is in.
#pragma once

#include "giant/core/jobs.h"
#include "giant/core/math.h"
#include "giant/world/cell.h"
#include "giant/world/dense_mask.h"
#include "giant/world/roads.h"
#include "giant/world/scene.h"

#include <array>
#include <memory>
#include <mutex>
#include <unordered_map>
#include <vector>

namespace giant::render {
class Renderer;
}

namespace giant::editor {

class FoliageMaskSync {
public:
    FoliageMaskSync() = default;
    ~FoliageMaskSync();
    FoliageMaskSync(const FoliageMaskSync&) = delete;
    FoliageMaskSync& operator=(const FoliageMaskSync&) = delete;

    // Once a frame, after FoliageGroundSync::update with the same `around` and `reach` (a change of
    // the terrain's grid there drops the renderer's mask tiles: they are made again here).
    void update(const world::Scene& scene, const DVec3& around, double reach, render::Renderer& renderer);
    // Updates until every tile wanted is made and handed over (tests and tools; never in a frame).
    void finish(const world::Scene& scene, const DVec3& around, double reach, render::Renderer& renderer);

    usize tiles() const { return m_tiles.size(); }                         // tiles kept
    const std::vector<world::CellCoord>& sent() const { return m_sent; }   // handed over by the last update
    usize made() const { return m_made; }                                  // tiles made since this was created
    bool building() const { return m_job != nullptr; }
    const world::DenseMask& mask() const { return *m_mask; }
    const world::DenseMaskBits& bits() const { return m_bits; }

private:
    struct Tile {
        u64 wanted = 0; // the change count it was last marked at
        u64 shown = 0;  // the count its mask handed over was made at (0: none yet)
        u64 asked = 0;  // the count of the making in flight (0: none)
        std::array<u64, 4> ground{}; // the versions of its ground and the tiles past it (+x, +z, both)
    };
    struct Job {
        std::vector<world::CellCoord> tiles;
        std::vector<u64> counts;
        std::vector<std::vector<u16>> texels; // made on the worker
    };
    void drop(render::Renderer& renderer);
    void take_made(render::Renderer& renderer);
    void start(const world::Terrain& terrain, const DVec3& around);
    void set_mask(std::shared_ptr<world::DenseMask> mask);
    bool touches_water(world::CellCoord c) const;
    bool showing_held() const;

    u64 m_identity = 0;
    double m_tile_size = 0.0;
    u32 m_samples = 0;
    world::DenseMaskBits m_bits;
    std::vector<world::SurfacedPath> m_paths; // the recipe's trails and roads
    u64 m_held_from = 0; // the first change count made without the bits held (m_bits.held())
    std::shared_ptr<world::DenseMask> m_mask = std::make_shared<world::DenseMask>(); // (changed in place when no making reads it)
    std::vector<world::ScatterArea> m_wet; // the mask's water's bounds
    bool m_sea = false;                    // (and the sea: everywhere)
    std::vector<world::ScatterArea> m_added; // (a stroke's new dabs, kept to allocate nothing)
    std::unordered_map<world::CellCoord, Tile, world::CellCoordHash> m_tiles;
    std::vector<world::CellCoord> m_sent;
    usize m_made = 0;
    u64 m_count = 0; // changes marked (a tile's wanted takes the next)

    std::shared_ptr<Job> m_job; // in flight
    WaitGroup m_done;
    JobSystem m_jobs{1}; // last: destroyed (finishing its job) first
};

} // namespace giant::editor
