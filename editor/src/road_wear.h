// Wear on roads and trails (roads piece 5): a surfaced path step's `wear` (0 to 1) scatters
// decals along it, the same each time for the same path: on a road, cracks, patches of newer
// asphalt and potholes (hole decals: Decal::depth); on a trail, wheel ruts and mud holes (shallow
// hole decals, wet and dark). Each lies within the surface, turned along it, its box fitted to
// the ground under it (a little under and over, so it stamps the road's mesh and the ground and
// little else).
//
// Made a tile (64 m, as the cells) at a time, only near the camera (k_reach), nearest first
// within a small budget a frame (a tile crossed by many paths is made over several frames, a
// piece of a path at a time, and shown when whole), and at most k_cells_a_frame cells drawn
// anew a frame for it (each one's ground is made again); a tile is made again when the paths
// over it or their wear and look change, or its ground or a neighbour's does (TerrainChanges:
// an edit, a dent), so its boxes follow the ground, and its cell drawn anew only when its decals
// came out otherwise. While simulating, a dent (PhysicsState::take_dents) clears the wear wholly
// inside its bowl (its own scar, road_scars.h, takes the place) and the rest is fitted to the
// ground as it now is; the cleared marks are kept while the run lasts (a stop, a new run or
// scene, and the wear is whole again, as the ground is).
#pragma once

#include "physics_state.h"

#include "giant/render/renderer.h"
#include "giant/world/cell.h"
#include "giant/world/ground_recipe.h"
#include "giant/world/roads.h"
#include "giant/world/terrain.h"

#include <chrono>
#include <span>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace giant::editor {

struct RoadWearStats {
    usize tiles = 0;   // made, near the camera
    usize decals = 0;  // on them
    usize cleared = 0; // by dents this run
    usize built = 0;   // tiles made since the start
};

class RoadWear {
public:
    // Once a frame: the recipe (its surfaced paths and their wear), the ground and what changed in
    // it (TerrainMeshes::last_changes), the dents pressed since the last frame and whether
    // simulating (as RoadScars::update), and the camera.
    void update(const world::GroundRecipe& recipe, const world::Terrain& terrain,
                const world::TerrainChanges& changed, std::span<const PhysicsState::DentMark> dents,
                bool simulating, u64 runs, u64 scene, const DVec3& camera);
    // The wear on a cell (null: none).
    const std::vector<render::Decal>* on(world::CellCoord cell) const;
    // Cells whose wear changed since the last call.
    std::vector<world::CellCoord> take_changed();
    // Each surfaced step's colour image's average colour, in the recipe's order (white: none, or
    // not read yet): a textured road's own colour only multiplies its image, so its wear's shades
    // come from both. Kept until set again.
    // `known`: beside each, whether its image has been read (none given: all).
    void set_tints(std::span<const Vec3> tints, std::span<const u8> known = {}) {
        m_tints.assign(tints.begin(), tints.end());
        m_tints_known.assign(known.begin(), known.end());
    }
    RoadWearStats stats() const;
    // This run's dents the wear was cleared by (the newest k_kept_dents; none when not simulating).
    std::span<const PhysicsState::DentMark> dents() const { return m_dents; }
    // Behind a loading screen: every tile near the camera at once.
    void set_budgets(bool loading) { m_loading = loading; }

    static constexpr double k_reach = 320.0;   // metres from the camera (a 1 m pothole is a few pixels there at 4K)
    // Each decal is drawn to a tile short of that, fading out over the last quarter (render::Decal::reach),
    // so a tile made or dropped at the reach's rim never shows: no decal pops in or out.
    static constexpr float k_decal_reach = static_cast<float>(k_reach - world::k_cell_size);
    // A picture decal's picture (its color_map holds this id until the scene's frame makes it
    // textures; null: not one of the table's).
    const world::WearPicture* picture(u32 id) const { return id < m_pictures.size() ? &m_pictures[id] : nullptr; }
    static constexpr double k_budget_ms = 0.25; // a frame's making
    static constexpr usize k_cells_a_frame = 4;  // cells whose wear changed, drawn anew a frame
    // Per metre of path, at wear 1: a road's cracks, patches and potholes; a trail's ruts (a
    // pair) and mud holes.
    static constexpr double k_road_cracks = 1.0 / 12.0, k_road_patches = 1.0 / 25.0, k_road_potholes = 1.0 / 30.0;
    static constexpr double k_trail_ruts = 1.0 / 15.0, k_trail_mud = 1.0 / 30.0;

    // The wear a surfaced path step has on [from, to) metres along it, as bake_path freezes it:
    // what is drawn there with no dent pressed (its slots' decals, not its baked stretches'), each
    // to be stood on the ground when drawn. None for a plain path, a disabled one or no wear.
    static std::vector<world::BakedDecal> bake(const world::RecipeStep& step, double from, double to,
                                               const Vec3& tint = {1.0f, 1.0f, 1.0f});
    // The tint (set_tints) of step `step` of `recipe` (white: not a surfaced one, or none set).
    Vec3 tint_of(const world::GroundRecipe& recipe, usize step) const;
    // Whether that tint is the image's (false: not read yet, so a bake now would keep white shades).
    bool tint_known(const world::GroundRecipe& recipe, usize step) const;
    // A baked decal as drawn (its box not yet fitted to the ground), and back.
    static render::Decal decal_of(const world::BakedDecal& d);
    static world::BakedDecal baked_of(const render::Decal& d);
    // Whether a decal lies wholly in a dent's bowl (what a stomp clears).
    static bool in_bowl(const PhysicsState::DentMark& dent, const render::Decal& d);

    struct Style {
        float wear = 0.0f;
        Vec3 color{};
        float roughness = 0.75f;
        u64 seed = 0; // from where the path starts (and ends): the same path, the same wear
        // Its wear pictures, and each one's place in the wear's table (RoadWear::picture; none
        // for a bake's own style: a picture decal's seed is its index here either way).
        std::vector<world::WearPicture> pictures;
        std::vector<u32> picture_ids;
        std::vector<std::pair<double, double>> baked; // its baked stretches: no slots there
        u64 pictures_key = 0; // (its pictures', worked out when they change)
        u64 key = 0;  // all of the above
    };
    // (`tint`: the average colour of the road's colour image, which its colour multiplies.)
    static void style_of(const world::RecipeStep& s, Style& st, u64 bake_key, const Vec3& tint = {1.0f, 1.0f, 1.0f});

private:
    struct Tile {
        u64 key = 0; // what it was made from (0: to be made again)
        std::vector<render::Decal> decals;
        std::vector<u64> ids; // each decal's: its path, metre and kind (cleared by dents)
    };
    // A tile in the making: its runs' pieces gone through so far.
    struct Making {
        bool active = false;
        world::CellCoord cell;
        u64 key = 0;
        usize run = 0, piece = 0, baked = 0; // (baked: its baked decals laid so far)
        std::vector<render::Decal> decals;
        std::vector<u64> ids;
    };
    void follow(const world::GroundRecipe& recipe);
    // What a tile is made from now (its pieces, their paths' styles and where along them they lie).
    u64 key_of(const world::PathTile& tile) const;
    // Goes on making m_making until it is whole (true) or the deadline passes.
    bool make(const world::Terrain& terrain, std::chrono::steady_clock::time_point deadline);
    // Lays the decals of one piece of a path that fall on the tile in the making.
    void lay_piece(const world::Terrain& terrain, u32 path_index, usize s);
    // Lays a decal on the tile in the making: its box fitted to the ground, unless cleared by a dent.
    void lay(const world::Terrain& terrain, u64 id, render::Decal d);
    // What a tile is made from (its paths' pieces, the baked decals on it), and whether it has any.
    u64 tile_key(world::CellCoord cell) const;
    bool has_wear(world::CellCoord cell) const;
    void finish_making();
    void invalidate(world::CellCoord cell);
    void clear_dent(const PhysicsState::DentMark& d);

    std::vector<world::SurfacedPath> m_paths;
    std::vector<Style> m_styles; // in m_paths' order
    std::vector<Vec3> m_tints;   // (set_tints)
    std::vector<u8> m_tints_known;
    std::vector<world::WearPicture> m_pictures; // every path's, each kind once
    world::PathTiles m_path_tiles;
    std::unordered_map<world::CellCoord, Tile, world::CellCoordHash> m_tiles;
    // The paths' baked stretches (in m_paths' order, as last seen), and their decals by the cell
    // their middles lie in (drawn there wherever the path has gone since).
    struct BakedCell {
        u64 key = 0;
        std::vector<render::Decal> decals;
        std::vector<u64> ids;
    };
    std::vector<world::BakedStretches> m_bakes;
    std::vector<u64> m_bake_keys;
    std::unordered_map<world::CellCoord, BakedCell, world::CellCoordHash> m_baked_cells;
    std::unordered_set<u64> m_cleared;
    // This run's dents (the newest k_kept_dents): a tile made later leaves out what lies in their
    // bowls too; and those over the tile in the making.
    std::vector<PhysicsState::DentMark> m_dents;
    std::vector<PhysicsState::DentMark> m_tile_dents;
    static constexpr usize k_kept_dents = 4096;
    std::vector<world::CellCoord> m_changed;
    std::vector<std::pair<double, world::CellCoord>> m_wanted; // scratch
    u64 m_runs_seen = 0, m_scene_seen = 0;
    Making m_making;
    usize m_built = 0;
    usize m_cells_now = 0; // cells drawn anew this frame
    bool m_loading = false;
};

} // namespace giant::editor
