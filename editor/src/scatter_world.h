// What of the world the scatter graphs read (rivers, paths, lakes, the
// sea, places: world::ScatterFeatures), kept for the placer and far
// scatter. Once a frame it asks whether the scene's world changed where
// the graphs look (nothing allocated when it did not), and when it did,
// gathers it and makes the features on a worker, swapping them in when
// made (rule 9: a lake filling after a stomp never costs the frame its
// rebuild). Each swap marks the 64 m cells near what changed (grown by
// the reach) with its serial, so only cells near a change are placed
// again: a cell's key takes stamp() of its box.
#pragma once

#include "giant/core/jobs.h"
#include "giant/world/cell.h"
#include "giant/world/scatter_graph.h"
#include "giant/world/scene.h"

#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <unordered_map>
#include <vector>

namespace giant::editor {

class ScatterWorld {
public:
    using Features = std::shared_ptr<const world::ScatterFeatures>;

    ScatterWorld();
    ~ScatterWorld();
    ScatterWorld(const ScatterWorld&) = delete;
    ScatterWorld& operator=(const ScatterWorld&) = delete;

    // Once a frame (the placer calls it): swaps in features made, and starts making them again
    // when the world the graphs of `layers` look at changed. `layers`: as placed
    // (world::placed_layers: the subgraphs they run expanded).
    void update(const world::Scene& scene, std::span<const world::ScatterLayer> layers);
    // What the last making started from (what each frame's update compares the scene with).
    const world::ScatterFeatureInputs& seen() const { return m_seen; }
    // Blocks until the world as the scene has it now is in (tests and tools; never in a frame).
    void finish(const world::Scene& scene, std::span<const world::ScatterLayer> layers);

    const Features& features() const { return m_features; }
    // The features when they are the scene's world as it is now (made and in), else null.
    Features current(const world::Scene& scene, std::span<const world::ScatterLayer> layers) const;
    u64 serial() const { return m_serial; } // another each time features swap in or mark() marks
    // The areas changed after `serial` (grown by the reach), or none when they are not all kept
    // (then look at every cell: only those whose stamp changed are placed again).
    std::optional<std::vector<world::ScatterArea>> changed_since(u64 serial) const;
    // What changed in the 64 m cells the box overlaps (the newest change marking any of them, and
    // whether everything changed since): a cell's key takes it.
    u64 stamp(double x0, double z0, double x1, double z1) const;
    bool building() const { return m_in_flight; }
    // Marks the cells near `areas` (grown by `reach`) changed now, as a swap does: brush strokes,
    // which change the layers' points there alone (world::brushed_areas).
    void mark(std::span<const world::ScatterArea> areas, double reach);

private:
    struct Change {
        world::ScatterArea area; // grown by the reach
        u64 serial = 0;
    };
    void take_made();
    void note(std::span<const world::ScatterArea> areas, bool all, double reach); // a new serial marking them

    world::ScatterFeatureInputs m_seen; // what the last making started from
    Features m_features = std::make_shared<const world::ScatterFeatures>();
    u64 m_serial = 1;
    u64 m_everything = 1; // the serial at which everything last changed
    double m_reach = 0.0; // as the layers had it at the last making
    std::vector<Change> m_changes;  // the newest few, for changed_since
    u64 m_changes_from = 1;         // the serial after which m_changes holds every change
    std::unordered_map<world::CellCoord, u64, world::CellCoordHash> m_marked; // cell: the newest change near it
    bool m_in_flight = false;
    std::vector<world::ScatterArea> m_pending; // the making in flight's areas (ungrown)
    bool m_pending_all = false;

    std::mutex m_mutex; // protects m_made
    Features m_made;
    WaitGroup m_done;
    JobSystem m_jobs{1}; // last: destroyed (finishing its job) first
};

} // namespace giant::editor
