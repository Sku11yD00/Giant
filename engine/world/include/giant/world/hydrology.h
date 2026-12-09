// Where water goes on the ground, worked out from the heights alone (the
// living-ground plan, piece 1): the basins water would pool in and where
// each spills, how full a basin is at each level, which samples a still
// pool covers, how much flows down each sample, the river's reaches, and a
// cheap one-dimensional model that carries a change in a river's flow down
// it with the delay and flattening a real flood wave has.
//
//   // 8 x 8 cells; then the filled surface and where each sample flows:
//   HydroGrid grid = hydro_grid(terrain, {0, 0}, {7, 7});
//   Drainage d = drain(grid);
//   // m^3/s down each sample; the reaches carrying 2 m^3/s or more:
//   std::vector<double> q = route_flow(grid, d, sources);
//   RiverNetwork river = river_network(grid, d, q, 2.0);
//   // each frame: flow changes travel down
//   river.step(1.0 / 60.0);
//
// Everything here is plain CPU work on a copy of the heights, meant for a
// worker (a 512 x 512 grid drains in 50 to 70 ms on one core) and the
// same every time for the same heights (ties are broken by sample order).
#pragma once

#include "giant/core/types.h"
#include "giant/world/cell.h"
#include "giant/world/scene.h"
#include "giant/world/terrain.h"

#include <optional>
#include <span>
#include <vector>

namespace giant::world {

// A rectangle of heights to work on: width x height samples `spacing`
// metres apart, sample (i, j) at (origin_x + i * spacing, origin_z + j *
// spacing), its height at heights[j * width + i]. NaN: no ground there
// (any other height must be finite). Water reaching the grid's edge or a
// sample with no ground, with no lower ground beside it, leaves the grid.
// At most 2^31 - 1 samples.
struct HydroGrid {
    u32 width = 0;
    u32 height = 0;
    double spacing = 1.0;
    double origin_x = 0.0;
    double origin_z = 0.0;
    std::vector<float> heights;

    usize size() const { return static_cast<usize>(width) * height; }
    usize index(u32 i, u32 j) const { return static_cast<usize>(j) * width + i; }
    // The sample nearest (x, z), or none off the grid.
    std::optional<usize> sample_at(double x, double z) const;
};

// The terrain's samples over the tiles from `from` to `to` (both corners
// included; from <= to on both), at the terrain's spacing. Where a tile is
// missing its samples are NaN.
HydroGrid hydro_grid(const Terrain& terrain, CellCoord from, CellCoord to);

// Where water goes on a grid.
inline constexpr i32 k_drains_off = -1; // leaves the grid (its edge or no ground)
struct Drainage {
    // The surface with every pit filled to the height it spills at
    // (Priority-Flood, Barnes et al. 2014): what water would stand on if
    // every basin were full, exactly at each spill's height (a full basin
    // is flat). NaN where there is no ground.
    std::vector<float> filled;
    // The neighbour (of eight) each sample's water flows to, or
    // k_drains_off: the steepest strictly lower one on `filled`; where
    // there is none (across a full basin or a flat) the one the flood
    // reached it from, which leads back out over the spill; at
    // the grid's edge or beside no ground with no lower neighbour, off the
    // grid. Following it always ends off the grid.
    std::vector<i32> flows_to;
    // Samples ordered so each comes before the one it flows to (from the
    // highest on `filled` to the lowest): what route_flow walks.
    std::vector<u32> order;
};
Drainage drain(const HydroGrid& grid);

// How full a basin is at each level, flooding out from `seed` (through
// any of a sample's eight neighbours, lowest first):
// at levels[k], area[k] square metres are under water holding volume[k]
// cubic metres, k counting up from the seed's own height (area and volume
// 0). The last level is where it spills: water poured in past
// volume.back() flows out over `spill` (a sample just outside, on the
// grid, or k_drains_off where it would leave the grid first).
struct BasinCurve {
    std::vector<float> levels;
    std::vector<double> area;
    std::vector<double> volume;
    i32 spill = k_drains_off;
    float spill_level() const { return levels.empty() ? 0.0f : levels.back(); }
    double capacity() const { return volume.empty() ? 0.0 : volume.back(); }
};
// The basin water poured at `seed` fills (none where the seed has no
// ground). A seed that is no pit (water runs off it) gives a basin of one
// level: capacity 0.
std::optional<BasinCurve> basin_curve(const HydroGrid& grid, usize seed);
// The level `volume` cubic metres stands at (straight between the curve's
// levels; past capacity: the spill level).
float level_for_volume(const BasinCurve& curve, double volume);
// The volume held up to `level` (0 under the first, capacity over the last).
double volume_at_level(const BasinCurve& curve, float level);

// A still pool: the water in a basin up to `level`, reaching every sample
// lower than it that is joined to `seed` through samples lower than it
// (any of their eight neighbours, as water drains in drain()). Pools are
// always flat. A level over the basin's spill reaches past it (the caller
// keeps it at or under BasinCurve::spill_level()).
struct Pool {
    usize seed = 0;
    float level = 0.0f;
};
// Sets `depth` to the pools' depth at each sample (level minus ground,
// where it is under; 0 for dry; grid.size() of them); where pools overlap
// the deeper counts.
void pool_depths(const HydroGrid& grid, std::span<const Pool> pools, std::vector<float>& depth);

// The samples a pool covers (pool_depths' flood), in no set order; none
// where its seed is dry or has no ground.
std::vector<u32> pool_extent(const HydroGrid& grid, const Pool& pool);

// Water put in at a sample (a spring, a river coming in at the grid's
// edge, rain gathered), cubic metres a second.
struct WaterSource {
    usize sample = 0;
    double flow = 0.0;
};
// The flow down each sample (cubic metres a second): its sources' and all
// that flows into it, as basins full (every pit spills on). A source with
// no ground or no flow (or a bad sample) adds nothing.
std::vector<double> route_flow(const HydroGrid& grid, const Drainage& drainage,
                               std::span<const WaterSource> sources);

// A river's depth carrying `flow` in a wide channel `width` metres across
// on `slope` (rise over run) with Manning's roughness `n` (0.035: a
// natural stream): Q = w d^(5/3) sqrt(S) / n. The slope is kept to 1e-4
// at least (a level reach still moves).
double manning_depth(double flow, double width, double slope, double n = 0.035);
// The width a river carrying `flow` cuts for itself (Leopold's hydraulic
// geometry, w = 3 Q^0.5 metres), at least 1 m.
double river_width(double flow);

// A stretch of river between where streams join: the samples it runs
// through in order, its length and drop, the reach it runs into
// (k_drains_off: off the grid) and the flow it carries when settled.
struct Reach {
    std::vector<u32> samples;
    double length = 0.0;
    double drop = 0.0;
    i32 next = k_drains_off;
    double base_flow = 0.0;
    double width = 1.0;
    double slope() const { return length > 0.0 ? drop / length : 0.0; }
};

// The river as reaches, with the flow down each now. A change in what
// comes in (a reach's inflow held at a new value: a crater upstream taking
// all of it, then spilling again) moves down the river reach by reach,
// each passing it on after about its length over the flood wave's speed
// (5/3 of the water's), flattened as it goes (each reach a linear
// reservoir: stable at any step).
class RiverNetwork {
  public:
    RiverNetwork() = default;
    explicit RiverNetwork(std::vector<Reach> reaches);

    const std::vector<Reach>& reaches() const { return m_reaches; }
    usize size() const { return m_reaches.size(); }
    // The flow leaving reach `r` now (m^3/s).
    double flow(usize r) const;
    // Its depth now (manning_depth of its flow, width and slope).
    double depth(usize r) const;
    // Holds all that comes into reach `r` (its own source and what the
    // reaches above it bring) at `flow` until let go: a crater at its head
    // taking all of it (0), then spilling some. Released, it takes its own
    // inflow (base_flow less what the reaches above bring when settled)
    // and theirs again.
    void hold_inflow(usize r, double flow);
    void release_inflow(usize r);
    // Moves the flows on by `seconds` (upstream reaches first).
    void step(double seconds);

  private:
    std::vector<Reach> m_reaches;
    std::vector<u32> m_order;         // upstream reaches before the ones they run into
    std::vector<double> m_own_inflow; // each reach's own inflow when settled
    std::vector<double> m_held;       // all its inflow held (NaN: not held)
    std::vector<double> m_flow;
    std::vector<double> m_inflow; // step's scratch: what comes into each (no allocation a frame)
};

// The reaches of the samples carrying at least `min_flow` (> 0; route_flow's
// `flow`): a reach starts where a river begins or two meet and ends where
// it meets another or leaves the grid. Widths from river_width.
RiverNetwork river_network(const HydroGrid& grid, const Drainage& drainage,
                           std::span<const double> flow, double min_flow);

// --- Water bodies from the ground ---------------------------------------
//
// What the drainage says, as the scene's own water (world::Water): a basin
// filled to a level becomes a lake, a reach a river, so everything that
// follows the scene's water (drawing, floating, swimming, the voxel world,
// wet ground, sounds) follows them as it does any lake or river.

// The shore of the water standing at `level` from `seed` (pool_depths'
// flood): the outer edge of the squares round its samples (a sample's
// square is `spacing` a side, centred on it), in order with the water on
// the left (anticlockwise seen from above, x right and z up), simplified
// to within `tolerance` metres (more if it would hold more than
// `max_points`, less where that would make it cross itself), x and z in
// metres. Where squares meet only at a corner the shore passes it twice,
// each time a thousandth of a sample apart, so it never
// touches itself: it never crosses itself (shore_crosses_itself, which the
// editor refuses to draw). Islands are left in: water is drawn and found
// only where the ground lies under the level. Empty where the seed is dry
// or has no ground, or where no shore within max_points keeps from
// crossing itself.
std::vector<WaterPoint> basin_outline(const HydroGrid& grid, const Pool& pool, double tolerance,
                                      usize max_points = k_max_water_points);

// Reach `r`'s middle as a river's path, upstream first: a point about
// every `step` metres (and its last sample, and the first of the reach it
// runs into, so rivers join), each smoothed with its neighbours (a sample
// path zigzags), with the reach's width and its surface's height (the
// filled surface there plus the reach's depth now: the ground's, or
// across a full basin its level, the river running over it as over its
// lip, so the surface never rises downstream). At most
// k_max_water_points; empty for a reach of one sample with none below it
// (it has no length to draw).
std::vector<RiverPoint> river_path(const HydroGrid& grid, const Drainage& drainage,
                                   const RiverNetwork& river, usize r, double step);

} // namespace giant::world
