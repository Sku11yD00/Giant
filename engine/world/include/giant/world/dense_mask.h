// Grass masks: where each dense scatter layer (ScatterLayer::dense, grown
// by the GPU about the camera) may grow. A layer is held by its area, its
// outline, its erased dabs (brush_scatter) and, with keep_out_of_water,
// kept off ground under a lake, a river or the sea (water_at's water with
// its surface over the ground), and with keep_off_paths kept off the ground
// recipe's trails and roads (world/roads.h: where their cover is over a half). The GPU cannot afford those tests a point,
// so they are baked into a mask on each ground tile: k_dense_mask_side
// texels a side (0.5 m on 64 m tiles), a u16 each, bit b set where the
// layer holding bit b may grow (a texel's centre stands for it). Layers
// with none of those rules have no bit and grow everywhere (keep_out_of_water
// counts only in a scene with water: with none it costs nothing); the renderer
// reads the mask's tiles like the ground's heights (Renderer::
// set_foliage_mask), and a masked kind grows nothing on a tile with none.
#pragma once

#include "giant/core/types.h"
#include "giant/world/cell.h"
#include "giant/world/roads.h"
#include "giant/world/scene.h"
#include "giant/world/terrain.h"

#include <algorithm>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace giant::world {

inline constexpr u32 k_dense_mask_side = 128; // texels a tile's side
inline constexpr u32 k_max_dense_masks = 16;  // bits a texel: masked dense layers drawn

// Whether there is water a layer may be kept out of: a visible body.
bool has_water(std::span<const Water> water);
// Whether a layer is held by a mask: dense, with an area, an outline or erased dabs, or kept out of
// water while there is some (`water`: has_water). Kept out of water with none, it grows unmasked.
// Likewise kept off paths while there are some (`paths`: surfaced paths in the scene).
bool dense_layer_masked(const ScatterLayer& layer, bool water, bool paths = false);
// And drawn: visible, with items (the layers a mask bit is for).
bool dense_layer_mask_drawn(const ScatterLayer& layer, bool water, bool paths = false);

// Each drawn masked layer's bit, by its name, kept while it stays one: a layer keeps its bit when an
// earlier one is hidden or emptied, so the tiles' texels made before stay right for it. A bit let
// go is held (not given again: tiles may still show the old layer's) until release_held, called
// once no tile shows it (FoliageMaskSync). A layer finding no bit free is not drawn.
class DenseMaskBits {
public:
    // The layers now (allocates nothing when no layer comes or goes). True when a bit was given or
    // let go.
    bool update(std::span<const ScatterLayer> layers, bool water, bool paths = false);
    i32 bit_of(std::string_view layer) const; // -1: none
    usize size() const { return m_bits.size(); }
    u32 held() const { return m_held; } // the bits let go and held, one bit each
    void release_held() { m_held = 0; }

private:
    std::vector<std::pair<std::string, u32>> m_bits;
    u32 m_held = 0;
};

// One masked layer's rules as the mask reads them.
struct DenseMaskRule {
    u32 bit = 0;
    std::optional<ScatterArea> area;
    std::vector<GroundPoint> outline; // none, or 3 or more points
    std::vector<ScatterDab> erase;
    bool keep_out_of_water = false;
    bool keep_off_paths = false;
    bool operator==(const DenseMaskRule&) const = default;
};
// Every masked layer with a bit, its rules, and the water they keep out of (the visible bodies,
// shared between masks: none when no rule keeps out of water).
// The trails and roads they keep off are held the same way (none when no rule keeps off them).
struct DenseMask {
    std::vector<DenseMaskRule> rules;
    std::shared_ptr<const std::vector<Water>> water_held;
    std::shared_ptr<const std::vector<SurfacedPath>> paths_held;
    std::span<const Water> water() const { return water_held ? std::span<const Water>(*water_held) : std::span<const Water>(); }
    std::span<const SurfacedPath> paths() const {
        return paths_held ? std::span<const SurfacedPath>(*paths_held) : std::span<const SurfacedPath>();
    }
    bool operator==(const DenseMask& o) const {
        return rules == o.rules && std::ranges::equal(water(), o.water()) && std::ranges::equal(paths(), o.paths());
    }
    bool empty() const { return rules.empty(); }
};
// `paths`: the scene's trails and roads (surfaced_paths of its recipe).
DenseMask dense_mask(std::span<const ScatterLayer> layers, std::span<const Water> water, const DenseMaskBits& bits,
                     std::span<const SurfacedPath> paths = {});
// With bits given in order (DenseMaskBits fresh: the first k_max_dense_masks drawn masked layers).
DenseMask dense_mask(std::span<const ScatterLayer> layers, std::span<const Water> water,
                     std::span<const SurfacedPath> paths = {});
// Whether dense_mask(layers, water, bits) would be `mask` (water by shape and level alone):
// allocates nothing, cheap to ask each frame.
bool same_dense_mask(const DenseMask& mask, std::span<const ScatterLayer> layers, std::span<const Water> water,
                     const DenseMaskBits& bits, std::span<const SurfacedPath> paths = {});
// When the layers differ from `mask` only by dabs added at the end of their erase lists (a brush
// stroke going on): adds them to `mask` and their areas to `added` (true). False, `mask` untouched,
// otherwise.
bool extend_dense_mask(DenseMask& mask, std::span<const ScatterLayer> layers, std::span<const Water> water,
                       const DenseMaskBits& bits, std::vector<ScatterArea>& added,
                       std::span<const SurfacedPath> paths = {});
// A place where the mask changed: its tiles are made again, unless only a lake's level changed
// (`lake`, its index in the new mask's water, and its level before) and dense_mask_keeps_tile says
// the tile stays as it was.
struct DenseMaskChange {
    ScatterArea area;
    std::optional<usize> lake;
    float level_before = 0.0f;
    bool operator==(const DenseMaskChange&) const = default;
};
// Where the mask differs from `before` (an erased dab's circle, a body of water's old and new
// bounds, a trail's or road's old and new boxes), or none when everywhere (bits, areas, outlines, keep_out_of_water or the sea changed).
std::optional<std::vector<DenseMaskChange>> dense_mask_changes(const DenseMask& before, const DenseMask& after);
// Whether `change` leaves tile `tile`'s mask as it was: a lake's level moved, and the tile's ground
// is over both levels everywhere, or under both everywhere and the tile wholly inside its shore.
bool dense_mask_keeps_tile(const DenseMask& after, const DenseMaskChange& change, const Terrain& terrain, CellCoord tile);
// The ground a body may cover (water_bounds), or everywhere for the sea.
ScatterArea water_area(const Water& water);

// Whether ground `ground` metres high at (x, z) is under water: in a visible body whose surface
// there (water_at's) is above it.
bool under_water(std::span<const Water> water, double x, double z, double ground);
// Whether `rule` lets its layer grow at (x, z), the ground `ground` high there (none: not known,
// not under water). The reference dense_mask_tile is tested against.
bool dense_mask_allows(const DenseMaskRule& rule, std::span<const Water> water, double x, double z,
                       std::optional<double> ground, std::span<const SurfacedPath> paths = {});
// The centre of texel `i` (or j) of a tile `tile` along x (or z), tiles `tile_size` metres.
double dense_mask_texel(i32 tile, u32 i, double tile_size);
// Tile `tile`'s mask: k_dense_mask_side^2 texels, texel (i, j) at [j * side + i], bit b set where the
// rule holding bit b allows its centre (the ground from `terrain`, whose tiles are the mask's: read
// from its samples as height_at would). Water is tested a tile at a time where it can be: a tile
// whose ground is over a body's surface everywhere skips it, one wholly inside a lake's shore
// compares heights alone, and a lake's rows cross only the shore's edges reaching the tile.
std::vector<u16> dense_mask_tile(const DenseMask& mask, const Terrain& terrain, CellCoord tile);

} // namespace giant::world
