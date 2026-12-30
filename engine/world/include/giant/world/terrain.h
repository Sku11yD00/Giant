// The ground: a height field cut into tiles, one per world cell
// (k_cell_size), so it is drawn, edited and (later) streamed by cell like
// everything else. What a height field cannot hold (overhangs, caves, the
// craters a giantess leaves) comes later as voxel edits on top.
//
// Heights are metres above y = 0 at evenly spaced samples. A tile holds
// samples() x samples() of them, the first at its cell's corner (lowest x
// and z); the last row and column of the surface come from the
// neighbouring tiles, so tiles meet without a seam. Where a neighbour is
// missing, the tile's own edge samples stand in for it (Terrain::sample).
#pragma once

#include "giant/core/math.h"
#include "giant/core/types.h"
#include "giant/world/cell.h"
#include "giant/world/material_maps.h"

#include <array>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace giant::world {

// Samples per tile side: a power of two from 8 (8 m apart) to 128 (0.5 m).
constexpr u32 k_min_terrain_samples = 8;
constexpr u32 k_max_terrain_samples = 128;
constexpr u32 k_default_terrain_samples = 64; // 1 m apart
bool valid_terrain_samples(u32 samples);

// Heights stay within this, either side of 0 (metres).
constexpr float k_max_terrain_height = 10000.0f;

// One of the ground's materials (render::TerrainLayer): its colour and
// roughness, image files mapped by world position every `tiling` metres
// (from above, and from the sides where steep), and where it lies: the
// first layer everywhere, each later one over those before it where the
// slope (degrees from level) and height (metres above y = 0) are within
// its bands, fading over the blends at their edges.
// What a layer's ground is to a foot pressed into it (footprints): how far it
// gives, how much it is pushed up round the print and how soft the print's
// edge is. `automatic`: worked out from the layer (ground_kind_of).
enum class GroundKind : u8 { automatic, rock, gravel, dirt, grass, sand, mud, snow };
const char* to_string(GroundKind kind);
std::optional<GroundKind> ground_kind_from_string(std::string_view name);

struct TerrainLayer {
    Vec3 base_color{0.23f, 0.2f, 0.15f}; // linear; multiplies maps.base_color
    float roughness = 0.92f;             // multiplies the roughness map (its green, as glTF)
    MaterialMaps maps;                   // base_color, normal, roughness_metal (occlusion unused)
    float tiling = 4.0f;                 // metres a repeat of the images covers
    // Far off, where a repeat is a few dozen pixels and the images' grid shows over a whole
    // hillside, the images are mapped this many times larger (and that many again farther
    // still), turned, fading from one size to the next. 2 at least; 1 (or under 1.5): never.
    float far_tiling = 5.0f;
    // Near by, the images lie in patches (terrain_patch below): turned and moved, one of sixteen
    // ways, from one to the next, so the same stone does not stand in rows. Off for a pattern with a
    // direction (wind ripples, paving), which a quarter turn would break. Only with far tiling on.
    bool patches = true;
    // How muddy it gets as rain soaks it, 0 (rock, paving) to 1 (bare soil: dark and slick).
    // Negative: automatic, 1 for a layer a trail of the ground's recipe is painted with, else 0.
    float mud = -1.0f;
    float min_slope = 0.0f;
    float max_slope = 90.0f;
    float slope_blend = 5.0f;
    float min_height = -10000.0f;
    float max_height = 10000.0f;
    float height_blend = 10.0f;
    // Relief: near the camera the ground's mesh is pushed up and down by
    // this image (its red, mid grey level; mapped from above every
    // `tiling` metres like the others) over `relief` metres from its
    // darkest to its brightest, where the layer lies, so stones in the
    // images stand up: a true outline and real shadows (the editor's
    // GroundRelief). 0 or no image: none.
    std::string relief_map;
    float relief = 0.0f;
    GroundKind ground = GroundKind::automatic; // to a foot: see GroundKind
    bool operator==(const TerrainLayer&) const = default;
};

// A layer's ground as a foot finds it: `ground` when set; else from the words of
// its images' file names (a word beginning snow, ice, frost: snow; concrete, paving,
// brick, cobble: rock; mud, swamp, clay: mud; gravel, pebble, scree: gravel; sand,
// beach, dune: sand; rock, stone, cliff: rock; grass, moss, forest, leaves: grass;
// dirt, soil, earth, ground: dirt; the first found in that order, and a word with
// stone or rock in it, "sandstone", is rock); else, a layer with no images whose
// colour is pale and grey: snow; else dirt.
GroundKind ground_kind_of(const TerrainLayer& layer);
// How a ground takes a footprint (each a share of what dirt does, which is how the ground took
// every print before grounds were told apart).
struct GroundGive {
    float give = 1.0f;   // how deep a print sinks, times dirt's (rock: a twentieth; snow: two and a half)
    float rim = 0.15f;   // how high the ground is pushed up round it, as a share of its depth
    float soften = 0.25f; // 0: an edge as sharp as the foot's; 1: slumped by a third of its width
    bool operator==(const GroundGive&) const = default;
};
GroundGive ground_give(GroundKind kind);
// The ground's give with the weather's (world::Ground, 0 to 1 each): `wetness` turns earth, grass
// and sand to mud (deeper, a wetter rim, a crisp edge), `snow_cover` lays snow over everything.
GroundGive ground_give(GroundGive dry, float wetness, float snow_cover);
constexpr float k_max_terrain_relief = 2.0f; // metres

// 1 inside [lo, hi], fading to 0 over `soft` centred on each edge (as the
// renderer's terrain.slang: where a layer's slope and height bands hold).
inline float terrain_band(float x, float lo, float hi, float soft) {
    const float s = soft > 1e-3f ? soft : 1e-3f;
    const auto unit = [](float v) { return v < 0.0f ? 0.0f : (v > 1.0f ? 1.0f : v); };
    return unit((x - lo) / s + 0.5f) * unit((hi - x) / s + 0.5f);
}
// Patches: against the rows the same stones stand in a repeat apart, the ground from above is
// cut into irregular patches about a repeat across, and a layer's images lie differently from
// one to the next: turned a quarter (`turn`), moved about half a repeat (`shift`), both or
// neither. 0 or 1 each inside a patch, between over a thin edge. The renderer's terrain.slang
// colours the ground by the same rule as the relief (GroundRelief) lifts it, so a stone's colour
// stays on its bump. For layers with far tiling on (a pattern that may not be turned, as paving,
// has it off).
// Two more rules of the same kind lie over those two: moved again by another part of a repeat
// (`shift2`) and turned a half (`half`), each in patches of its own size, so a stone stands in
// sixteen places and four directions rather than four and two: one big stone or bare spot an
// image no longer shows as a grid a repeat apart from a low eye.
struct TerrainPatch {
    float turn = 0.0f;
    float shift = 0.0f;
    float shift2 = 0.0f;
    float half = 0.0f;
    // How much of the ground lies a way there (terrain_patch_uv's variant, 0 to 15): the sixteen add up to 1.
    float weight(u32 way) const {
        return ((way & 1u) != 0 ? turn : 1.0f - turn) * ((way & 2u) != 0 ? shift : 1.0f - shift) *
               ((way & 4u) != 0 ? shift2 : 1.0f - shift2) * ((way & 8u) != 0 ? half : 1.0f - half);
    }
};
constexpr u32 k_terrain_patch_ways = 16;
// Across a patch's edge whole stones win (the renderer's colours; the relief's mesh too where its
// vertices are fine enough to show it, terrain_patch_sharp): up to four ways' shares of a point (`w`: adding up to 1, 0 for a way not there) by how
// high each way's image stands there (`h`: 0 to 1), so the higher one covers the other over most
// of the edge. `sharp` 0: the plain shares, 1: all of it. As terrain.slang's.
constexpr float k_terrain_patch_height = 1.0f;   // how far a way a whole image higher reaches into the other's side mid-edge, in shares
constexpr float k_terrain_patch_soft = 0.25f;    // the shares over which one way gives over to the next, mid-edge
constexpr float k_terrain_patch_soft_rim = 0.6f; // and towards where a way ends: a stone there fades out, not cut off on a line
std::array<float, 4> terrain_patch_shares(const std::array<float, 4>& w, const std::array<float, 4>& h, float sharp);
// How much of that shows (`sharp`) where an edge is `steps` pixels, or vertices of a mesh, wide:
// all of it from 12, none under 4 (the step from one way to the next is a sixth of the edge:
// under a step or two it would crawl in a picture and stand as teeth in a mesh). An edge is
// k_terrain_patch_edge_repeats of a repeat wide. As terrain.slang's.
constexpr float k_terrain_patch_edge_repeats = 0.03f;
constexpr float terrain_patch_sharp(float steps) {
    const float t = (steps - 4.0f) / 8.0f;
    return t < 0.0f ? 0.0f : (t > 1.0f ? 1.0f : t);
}
TerrainPatch terrain_patch(double x, double z, float tiling);
u32 terrain_patch_cells(float tiling); // the first noise's cells a period (the others: 7/9, 11/9 and 10/9 of them)
// A layer's images' place at world (x, z) in a patch's variant (bits: 1 turned a quarter, 2 moved,
// 4 moved again, 8 turned a half), in repeats.
inline void terrain_patch_uv(u32 variant, double x, double z, double tiling, double& u, double& v) {
    u = (variant & 1u) != 0 ? z / tiling + 0.37 : x / tiling;
    v = (variant & 1u) != 0 ? -x / tiling + 0.61 : z / tiling;
    if ((variant & 8u) != 0) {
        u = 0.19 - u;
        v = 0.71 - v;
    }
    u += ((variant & 2u) != 0 ? 0.47 : 0.0) + ((variant & 4u) != 0 ? 0.25 : 0.0);
    v += ((variant & 2u) != 0 ? 0.53 : 0.0) + ((variant & 4u) != 0 ? 0.75 : 0.0);
}
// Whether a layer's images lie in patches: its `patches`, with far tiling on (as the renderer reads it: 1.5 times and more).
bool terrain_layer_patches(const TerrainLayer& layer);
constexpr double k_terrain_patch_period = 4096.0; // metres: the patches repeat (the renderer's macro period)
constexpr float k_terrain_patch_repeats = 0.9f;   // a patch cell, in repeats (no whole number: its edges cross the rows)
constexpr float k_terrain_patch_edge = 0.01f;     // a patch's edge: this much of the noise either side of its middle
constexpr usize k_max_terrain_layers = 8; // render::k_max_terrain_layers
constexpr float k_min_terrain_tiling = 0.05f;
constexpr float k_max_terrain_tiling = 1000.0f;
constexpr float k_max_terrain_far_tiling = 16.0f; // (1 to this)
constexpr float k_max_terrain_layer_height = 20000.0f; // a band's edges, either side of 0 (metres)

// How the ground looks: one material for all of it, or its layers. The
// far voxel world (past the meshes) always takes base_color: set it near
// the layers' look from afar.
struct TerrainMaterial {
    Vec3 base_color{0.23f, 0.2f, 0.15f}; // linear: dry earth
    float roughness = 0.92f;
    std::vector<TerrainLayer> layers; // up to k_max_terrain_layers (none: base_color and roughness)
    bool operator==(const TerrainMaterial&) const = default;
};

// Painted layers: at every height sample of a tile, a weight (0 to 255)
// for each of TerrainLayer 1 to 7 (the first lies under all of them), so
// k_paint_channels bytes a sample: sample (i, j)'s weight for layer L at
// (j * samples() + i) * k_paint_channels + L - 1 (the last byte spare).
// A painted weight covers the layers before it as a layer's own bands do
// (the larger of the two counts).
constexpr u32 k_paint_channels = 8;
constexpr u32 k_paintable_layers = 7; // layers 1 to 7

// What changed in a terrain since its last take_changes().
struct TerrainChanges {
    std::vector<CellCoord> tiles; // added, removed or changed (maybe twice, maybe gone)
    bool all = false;              // everything may have changed
};

// Holes (a cave's or a dungeon's mouth, walked into from the open world with
// no loading): a NaN height is a sample with no ground. Every triangle with
// a corner there is left out alike by the meshes, the physics (Jolt's height
// fields drop the same triangles: no collision value) and height_at (none),
// so what is seen is what is solid; sample() gives none there. Holes are
// heights, so they travel with a tile everywhere heights go (copies, files,
// undo, streaming, game saves), and a hole cut or filled is a height change
// that the meshes, physics and scatter follow. Cut and filled with the
// brush (BrushOp::hole, BrushOp::fill).
class Terrain {
public:
    // One tile: samples() * samples() heights, row by row along +z, each
    // row along +x: sample (i, j) is at the cell's corner plus
    // (i, j) * spacing(), at heights[j * samples() + i].
    using Heights = std::vector<float>;

    Terrain() = default;
    // Tiles `tile_size` metres a side instead of one world cell (the far
    // ground's coarse levels, giant/world/far_ground.h). Positive. With
    // `holes` (the default), a height may be NaN: no ground there.
    explicit Terrain(double tile_size, bool holes = true);
    // A copy or a moved-to terrain is a new one: all changed, new identity.
    Terrain(const Terrain& other);
    Terrain(Terrain&& other) noexcept;
    Terrain& operator=(const Terrain& other);
    Terrain& operator=(Terrain&& other) noexcept;
    ~Terrain() = default;

    u32 samples() const { return m_samples; }
    double tile_size() const { return m_tile_size; }
    bool holes() const { return m_holes; }
    double spacing() const { return m_tile_size / static_cast<double>(m_samples); }
    // The tile a point on the ground (x, z) is in.
    CellCoord tile_of(double x, double z) const;
    // Only while there are no tiles; false (changing nothing) otherwise or
    // when `samples` is not valid_terrain_samples.
    bool set_samples(u32 samples);

    bool empty() const { return m_tiles.empty(); }
    usize size() const { return m_tiles.size(); }
    const Heights* find(CellCoord cell) const;
    // The tile, to change in place: marks it changed, so call it only to change it.
    Heights* modify(CellCoord cell);
    // Adds or replaces a tile. `heights` must hold samples()^2 finite
    // values within k_max_terrain_height (asserted: callers check).
    void set(CellCoord cell, Heights heights);
    // The same for heights already known to be so (made clamped, a tile's
    // worth at a time on workers: checking 16 million again on the calling
    // thread is a fifth of making 4 km of ground). Only the count is asserted.
    void set_valid(CellCoord cell, Heights heights);
    // Puts back a tile exactly as it was: `heights` with the `version` they
    // had then (an undo; anything else would break "equal versions are
    // equal heights"). A version of 0 takes a new one.
    void restore(CellCoord cell, Heights heights, u64 version);
    // The removed tile's heights (none if it had no tile).
    std::optional<Heights> remove(CellCoord cell);
    void clear();
    const std::unordered_map<CellCoord, Heights, CellCoordHash>& tiles() const { return m_tiles; }
    // The tile's version: new (unique across every terrain) each time it is
    // set or modified, kept by copies; 0 for no tile. Equal versions are
    // equal heights, so "unchanged since" is one compare.
    u64 version(CellCoord cell) const;
    // The newest version handed out so far, by any terrain (versions only
    // grow, so a tile whose version is over it changed since; restore() can
    // put an older one back).
    static u64 latest_version();

    // The surface at a point on the ground (x, z), exactly as the finest
    // mesh draws it (each square of samples is two triangles, split from
    // its lowest to its highest corner), or none where there is no tile
    // (a tile's far edge, where no neighbour is, counts as the tile's).
    std::optional<double> height_at(double x, double z) const;
    // The surface's height at whole-number sample coordinates from the world
    // origin (sample (i, j) of cell (x, z) is (x * samples() + i,
    // z * samples() + j)): from the tile it is in, or, when there is none,
    // from the sample before it on x, on z, or on both, if that one's tile
    // exists (so a tile with no neighbour repeats its last row and column).
    // None where neither is. As seen from `home`'s mesh, a tile that touches
    // home only at a corner, with neither tile between them there, does not
    // count (each keeps its own corner: they share no edge to crack along).
    // Otherwise it depends on (i, j) only, so every tile meeting at a point
    // sees the same height there.
    std::optional<float> sample(i64 i, i64 j, const CellCoord* home = nullptr) const;

    // Painted layers (k_paint_channels a sample), kept per tile apart from
    // its heights: painting changes no heights, versions or height changes
    // (meshes, physics and scatter do not follow it), only its own.
    using Paint = std::vector<u8>;
    const Paint* paint(CellCoord cell) const;
    // The tile's paint to change in place (all 0 if it had none); none
    // where there is no tile. Marks it changed.
    Paint* modify_paint(CellCoord cell);
    // Sets a tile's paint (samples()^2 * k_paint_channels bytes, asserted;
    // empty or all 0: none). Only where there is a tile (false otherwise).
    bool set_paint(CellCoord cell, Paint paint);
    // Puts paint back as it was with the paint version it had (an undo; 0
    // takes a new one).
    bool restore_paint(CellCoord cell, Paint paint, u64 version);
    // Takes a tile's paint away and gives it back (empty: it had none), with
    // no copy made: for a history that keeps what a removed tile held.
    Paint take_paint(CellCoord cell);
    // New each time a tile's paint changes (0: none), kept by copies.
    u64 paint_version(CellCoord cell) const;
    const std::unordered_map<CellCoord, Paint, CellCoordHash>& paints() const { return m_paint; }
    // Tiles whose paint changed since the last call (a terrain made, copied
    // or assigned: "all").
    TerrainChanges take_paint_changes();

    // Hands over what changed since the last call. A terrain made, copied
    // or assigned starts as "all changed".
    TerrainChanges take_changes();
    // The same, kept apart for a second follower (the physics, which must
    // not take the meshes' changes).
    TerrainChanges take_physics_changes();
    // About how many tiles changed since then (all of them after "all").
    usize untaken_changes() const { return m_changes.all ? m_tiles.size() : m_changes.tiles.size(); }
    // Tells terrains apart (a copy or an assignment is a new one).
    u64 identity() const { return m_identity.value; }
    // Counts every change (a tile set, modified, restored or removed, or all
    // cleared): a follower that does not take_changes (they go to one
    // follower) looks over the tiles only when it moved, with identity().
    u64 edits() const { return m_edits; }

    TerrainMaterial material;

private:
    void changed(CellCoord cell);

    struct Identity {
        Identity();
        Identity(const Identity&) : Identity() {}
        Identity& operator=(const Identity&);
        u64 value = 0;
    };

    double m_tile_size = k_cell_size;
    bool m_holes = true;
    u32 m_samples = k_default_terrain_samples;
    std::unordered_map<CellCoord, Heights, CellCoordHash> m_tiles;
    std::unordered_map<CellCoord, u64, CellCoordHash> m_versions; // the same cells
    std::unordered_map<CellCoord, Paint, CellCoordHash> m_paint;         // painted tiles only
    std::unordered_map<CellCoord, u64, CellCoordHash> m_paint_versions; // the same cells
    TerrainChanges m_changes{{}, true};
    TerrainChanges m_physics_changes{{}, true};
    TerrainChanges m_paint_changes{{}, true};
    void paint_changed(CellCoord cell);
    u64 m_edits = 0;
    Identity m_identity;
};

// The ground's give at (x, z) (ground_give of each layer, shared out as the
// layers show there: the stack the renderer draws, bands or paint, each
// covering those under it), with the weather's on it. Dirt's where there is
// no ground or no layers.
GroundGive ground_give_at(const Terrain& terrain, const TerrainMaterial& material, double x, double z, float wetness = 0.0f,
                          float snow_cover = 0.0f);

// Rolling hills from fractal noise, for making ground quickly (the AI and
// tests; sculpting and imported height maps come with the terrain editor).
// The same settings give the same heights on every machine.
struct HillsSettings {
    float base = 0.0f;       // metres: the average height
    float amplitude = 20.0f; // metres: the largest rise above or dip below base
    float size = 400.0f;     // metres: the width of the biggest hills
    u32 octaves = 4;         // 1 to 8: each adds hills half as big and half as high
    u32 seed = 0;
};
float hills_height(const HillsSettings& hills, double x, double z);
// A row of them along +x: out[i] is hills_height(hills, x0 + i * step, z), exactly, for a
// fraction of the work (the lattice is looked up once a lattice square, not once a sample).
void hills_row(const HillsSettings& hills, double x0, double step, double z, std::span<float> out);

} // namespace giant::world
