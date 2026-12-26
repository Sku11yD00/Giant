// The ground dented while simulating (craters, footprints): pressed into
// the scene's terrain so everything that follows the ground follows it
// (meshes, physics, voxels, scatter), with each tile's heights as they
// were kept aside, so stopping puts the ground back exactly (the same
// heights and versions: nothing reads as edited or unsaved afterwards).
//
//   GroundDamage damage;
//   damage.dent(scene.terrain, crater, x, z, changed);
//   damage.lift(scene.terrain); save(); damage.put_back(scene.terrain); // a save keeps the ground as it was
//   damage.restore(scene.terrain); // stopping
//
// A tile edited otherwise after its last dent (a sculpt stroke, an undo) is
// left as that edit made it: restore and lift skip it and forget it.
//
// A dented tile can go away with its cell (streamed out, far from the camera)
// and come back with it: send_away puts the tile back as it was (so the cell
// matches its file and may unload) and keeps the dented heights aside;
// bring_back, once the cell's tile is in again, presses them in over it.
#pragma once

#include "giant/world/terrain.h"
#include "giant/world/terrain_brush.h"

#include <optional>
#include <unordered_map>
#include <vector>

namespace giant::world {

class GroundDamage {
public:
    // Presses `dent` in at (x, z); the tiles it changes go into `changed`.
    void dent(Terrain& terrain, const Dent& dent, double x, double z, std::vector<CellCoord>& changed);
    // A whole tile pressed in as `heights` (a game save's ground, shown over
    // the ground as authored): kept aside as it is first, as a dent's are.
    // False (nothing changed) when there is no tile there or its size differs.
    bool press(Terrain& terrain, CellCoord cell, Terrain::Heights heights);
    // The tiles still as we left them (not lifted), in cell order.
    std::vector<CellCoord> ours_tiles(const Terrain& terrain) const;
    // Every dented tile as it was. Returns how many were put back.
    usize restore(Terrain& terrain);
    // The dented tiles as they were for now (a save), their dents kept
    // aside; put_back presses them in again.
    void lift(Terrain& terrain);
    void put_back(Terrain& terrain);
    // The dents kept for good (keep_damage): the dented tiles stay as they
    // are, now the ground as authored, and are forgotten here. Returns each
    // one's heights before its first dent and now, with their versions (an
    // undo puts `before` back with Terrain::restore).
    struct Kept {
        CellCoord cell;
        Terrain::Heights before;
        u64 before_version = 0;
        Terrain::Heights after;
        u64 after_version = 0;
    };
    // (Tiles sent away are not kept: they stay dents, kept aside; kept_out says how many.)
    std::vector<Kept> keep(const Terrain& terrain);

    // The version the tile had before our dents, if it is ours as the
    // terrain has it now (not lifted or sent away); none otherwise.
    std::optional<u64> under(const Terrain& terrain, CellCoord cell) const;
    // Likewise were the tile at `version` (another layer's dents over ours).
    std::optional<u64> under_version(const Terrain& terrain, CellCoord cell, u64 version) const;
    // The tile put back as it was before our dents (its heights and version),
    // the dented heights kept aside for bring_back. False (nothing changed)
    // unless it is ours as the terrain has it now.
    bool send_away(Terrain& terrain, CellCoord cell);
    // The heights sent away pressed in over the tile there now (its cell in
    // again), as a dent: the tile now is what restore puts back. False
    // (nothing changed) with none sent away, or no tile of their size there.
    bool bring_back(Terrain& terrain, CellCoord cell);
    // Whether `cell`'s dented heights are kept aside, and them.
    const Terrain::Heights* away(CellCoord cell) const;
    usize away_tiles() const;
    usize kept_out() const { return m_kept_out; }
    std::vector<CellCoord> away_cells() const;
    // The heights kept aside for `cell` dropped (they went with what lay under them).
    void drop_away(CellCoord cell);
    // A new scene: nothing to put back.
    void forget() {
        m_tiles.clear();
        m_dents = 0;
    }
    usize tiles() const { return m_tiles.size(); }
    u32 dents() const { return m_dents; }

private:
    struct Tile {
        Terrain::Heights before;
        u64 before_version = 0;
        u64 ours = 0; // the tile's version after our last change (0: none yet)
        std::optional<Terrain::Heights> lifted;
        std::optional<Terrain::Heights> away; // send_away's: the tile is not in (its cell is out)
    };
    // Whether the tile is still as we left it.
    bool ours(const Terrain& terrain, CellCoord cell, const Tile& t) const;

    std::unordered_map<CellCoord, Tile, CellCoordHash> m_tiles;
    u64 m_terrain = 0; // the terrain's identity they are of
    u32 m_dents = 0;
    usize m_kept_out = 0; // the last keep's tiles left out (away)
};

} // namespace giant::world
