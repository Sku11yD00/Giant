// What stomps did to the small foliage the GPU grows on the ground (grass,
// twigs, small plants: PCG piece 3): a grid a quarter metre apart over each
// 64 m cell a dent reached, of when the foliage there stands up again (it
// rises over k_stand_seconds from flat) and whether it is gone (torn out
// where the ground was pushed down deep enough; it stays gone).
//
//   CrushMap crush;
//   crush.press(dent, x, z, changed);  // each dent or footprint
//   crush.stand(seconds, changed);     // once a frame: the clock moves on
//
// A texel holds the tick it is up again at, so how bent it is follows from
// the clock alone (the GPU works it out from now()): a tile changes when
// pressed, and once more when all of it is up (then its ticks go back to
// 0, so a clock that wraps never reads one as fresh, and a tile with
// nothing gone is let go). The work of a press is the texels in its reach.
#pragma once

#include "giant/core/jobs.h"
#include "giant/world/cell.h"
#include "giant/world/terrain_brush.h"

#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace giant::world {

inline constexpr u32 k_crush_side = 256; // texels a cell's side (k_cell_size / 256 = 0.25 m apart)
inline constexpr double k_crush_texel = 64.0 / k_crush_side;
// Bent all the way down, foliage stands up again over this long.
inline constexpr float k_stand_seconds = 90.0f;
// The clock's ticks (seconds): ticks run 1 to k_crush_ticks and wrap (0: standing).
inline constexpr float k_crush_tick = 0.25f;
inline constexpr u32 k_crush_ticks = 65535;
inline constexpr u32 k_stand_ticks = static_cast<u32>(k_stand_seconds / k_crush_tick); // 360
// How bent (0 to 1) a texel that is up at `up` is at tick `now` (what the GPU works out too).
float crush_bent(u32 up, u32 now);
// Ground pushed down this far or more (metres): the foliage on it is torn out.
inline constexpr float k_crush_gone_depth = 0.12f;
// Cells one dent may reach at most (a dent wider, about 900 m across, crushes nothing).
inline constexpr usize k_max_crush_cells = 256;
// Tiles kept at most: past it the oldest pressed is let go (its foliage whole again).
// (A tile is 256 KiB: 64 MiB at most, a square kilometre of crushed ground.)
inline constexpr usize k_max_crush_tiles = 256;
// A tile pressed again and again never stands all up: every this many ticks (well under the
// clock's wrap) its texels long up are set back to 0, so none reads as fresh once it wraps.
inline constexpr u64 k_crush_sweep_ticks = 8192;

struct CrushTile {
    // Row-major from the cell's low corner (texel (i, j) centred at
    // corner + (i + 0.5, j + 0.5) * k_crush_texel): the tick it is up
    // again at in the low 16 bits (0: standing), bit 16 set where the
    // foliage is gone.
    std::vector<u32> texels;
    u64 version = 0;
    u64 pressed = 0; // when it was last pressed (CrushMap's count of presses)
    u64 up_until = 0; // the clock's tick (unwrapped) by which every texel is up
    u64 swept = 0; // the clock's tick (unwrapped) its long-up texels were last set back to 0
    bool any_gone = false;
};

class CrushMap {
public:
    // Presses `dent` at (x, z): foliage within its reach is bent (flat to
    // 1.25 of its radius, then less to its edge), and gone where the dent
    // lowers the ground k_crush_gone_depth or more. Tiles changed go into
    // `changed` (each once). Nothing for a dent with no reach. The work is
    // the texels within its reach (a giant's 200 m crater: some four and a half million),
    // spread over `jobs` a tile each when given.
    void press(const Dent& dent, double x, double z, std::vector<CellCoord>& changed, JobSystem* jobs = nullptr);
    // Seconds pass: bent foliage rises. Tiles all up again go into `changed`.
    void stand(float seconds, std::vector<CellCoord>& changed);
    // The clock's tick now (1 to k_crush_ticks), as the texels count it.
    u32 now() const;
    // A cell's tile (null: never pressed, all standing).
    const CrushTile* find(CellCoord cell) const;
    // How bent (0 to 1) and whether gone at (x, z) (the texel holding it).
    float bent_at(double x, double z) const;
    bool gone_at(double x, double z) const;
    usize tiles() const { return m_tiles.size(); }
    // Every tile let go (stopping, another scene); the cells they were in `changed`.
    void clear(std::vector<CellCoord>& changed);

private:
    CrushTile& tile(CellCoord cell, std::vector<CellCoord>& changed, std::unordered_set<CellCoord, CellCoordHash>& seen,
                    bool* made = nullptr);

    std::unordered_map<CellCoord, CrushTile, CellCoordHash> m_tiles;
    std::unordered_set<CellCoord, CellCoordHash> m_bent; // tiles with some foliage bent
    u64 m_presses = 0;
    u64 m_versions = 0;
    u64 m_tick = 0;         // unwrapped
    float m_waiting = 0.0f; // seconds not yet a tick
};

} // namespace giant::world
