// Loose ground that slumps (the living-ground plan, piece 5; in core beside
// the water that moves, whose bed it works on): a slope steeper than soil
// holds slides until it holds, a crater's wall under water sooner and
// flatter than a dry one. One pass looks at each pair of cells side by
// side (of four) and, where the higher stands steeper over the lower than
// the slope it may (the wet one where either is under water), moves a
// share of what is too much from the higher to the lower: the ground's
// volume is kept to the last crumb, only its shape changes. Passes repeat
// (a few a second is plenty: a wall slides over seconds) until nothing
// is too steep.
//
// Only loose ground moves: a pair slides only where one of the two is
// loose (struck by a foot, or ground that slid already) and the other is
// free to be (near enough to what was struck: the caller's choice), and
// both are loose from then on. So a crater's wall eats back into the bank
// it stands in, as far as the ground round it was left free, while an
// authored cliff a field away stays a cliff however steep.
#pragma once

#include "giant/core/types.h"

#include <span>
#include <vector>

namespace giant {

struct GroundSlumpSettings {
    float dry_slope = 0.8f;  // rise over run loose dry ground holds (about 39 degrees)
    float wet_slope = 0.45f; // and under water (about 24 degrees)
    float wet_depth = 0.02f; // water this deep over a cell: wet
    float share = 0.5f;      // of what is too much, moved a pass (0.01 to 1)
    float least = 0.002f;    // a pair under this much too steep (metres) is let be (0 at least)
    float no_ground = 1.0e5f; // a bed at or over this is no ground
};

inline constexpr u8 k_ground_fixed = 0, k_ground_free = 1, k_ground_loose = 2;

// One pass over a grid of `width` x `height` cells `spacing` a side
// (cell (i, j) at [j * width + i]). `bed`: each cell's ground (not finite,
// or at settings.no_ground and over: no ground there, never touched). `depth`: the water over
// each (empty: all dry). `loose`: k_ground_fixed (never moves),
// k_ground_free (moves once a loose cell beside it slides) or
// k_ground_loose, written where ground moved. The outermost `border` cells all round are never
// touched (a window's held edge), and only the cells of `box` are looked
// at (the loose ground's, a cell wider each way: a pass costs what that
// holds, not the grid). `moved` is each cell's rise this pass (inside the
// box; kept between passes: no allocation once sized). Returns the ground
// moved (cubic metres; 0: at rest, or a grid a border leaves nothing of).
// Settings that are no numbers count as
// the defaults; slopes under 0 as 0. `rest` (a cell each, or none): the
// ground as it lay at rest before it was struck: a pair that stood steeper
// there than the slope it may holds that steep (a bank authored steep is
// stable as authored: only what a dent made steeper than it was slides;
// on a slope lying at the very steepness it holds a cut does spread up
// and down it, ever thinner, as far as the ground is free).
struct GroundSlumpBox {
    u32 i0 = 0, j0 = 0;
    u32 i1 = ~0u, j1 = ~0u; // (the last cells looked at; past the grid: to its end)
};
double slump_ground(u32 width, u32 height, float spacing, std::span<float> bed,
                    std::span<const float> depth, std::span<u8> loose, u32 border,
                    const GroundSlumpSettings& settings, std::vector<float>& moved,
                    GroundSlumpBox box = {}, std::span<const float> rest = {});

} // namespace giant
