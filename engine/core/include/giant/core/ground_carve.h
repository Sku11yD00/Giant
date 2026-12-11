// Fast water carries ground (the living-ground plan, piece 5b; in core
// beside the water that moves, whose bed it works on, and the loose ground
// that slumps, ground_slump.h). Water moving over loose ground faster than
// it lets grains lie drags them along its bed: the faster, the more
// (`carry` times the square of its speed over `still_speed`, square metres
// of ground a second across a metre's width). Where it speeds up (over a
// crater's lip, through a breach) it carries more away than it brings and
// the bed is cut; where it slows (into the hole) it brings more than it
// carries on and the bed builds up: a hole in a river fills from its
// upstream lip, a breach widens, a bar grows where the current dies. In
// water flowing evenly as much comes as goes and nothing changes, so a
// river's own bed lies as authored however fast it runs.
//
// One pass is that balance for each cell over the pass's seconds (Exner's:
// the bed falls by what leaves across its four sides less what comes, each
// side crossed by the load of the cell the water comes from), as the pass
// found the bed and the water. What a side carries leaves one cell and
// comes to the other whole, so the ground's volume is kept: a cell gives
// up `most` metres a second at most and `deepest` in all (its water's load
// is cut down to that, on every side alike), nothing crosses into a cell
// whose water is too shallow to carry or that has been built on `deepest`
// already (it stays where it is; what a pass brings it last may take it a
// little over), and each side carries `least` less than its load (none
// under it). Only ground that is free or loose changes (as it
// slumps: k_ground_fixed cells never, and a cell cut or built on is loose
// from then on). Fixed ground, the border and the cells round the box are
// the river beyond: what crosses into its water is carried on and gone
// (its dry ground takes nothing), what comes out of it comes as that water
// carries; so a box should hold all
// the ground that is free, and the water of the ring of cells round it is
// read.
#pragma once

#include "giant/core/ground_slump.h"
#include "giant/core/types.h"

#include <span>
#include <vector>

namespace giant {

struct GroundCarveSettings {
    float still_speed = 1.0f; // m/s: slower water carries nothing (0.05 at least)
    float carry = 0.02f;      // m^2/s of ground across a metre at 1 m/s over still_speed (0 to 1)
    float wet_depth = 0.05f;  // water this deep over a cell carries, and takes what comes (shallower: neither)
    float most = 0.1f;        // metres a second a cell's bed is cut at most (0.001 to 1)
    float least = 0.001f;     // a side carries this much less than its load (metres of bed a second; under it none)
    float deepest = 1.5f;     // metres a cell is cut in all, and built on before it takes no more (0 to 100)
    float no_ground = 1.0e5f; // a bed at or over this is no ground
};

// Kept by the caller between passes (their room: nothing new each pass).
struct GroundCarveScratch {
    std::vector<float> load_x, load_z;
    std::vector<u8> takes;
};

// One pass of `seconds` (4 at most) over a grid as slump_ground's (same
// layout, `loose` and `box` as there; `border` cells never change).
// `depth`: the water over each cell; `speed_x`, `speed_z`: its velocity
// there (m/s; a cell each; read a cell round the box too). `sum`: what
// each cell has been cut (under 0) or built on in all, kept by the caller
// and added to here. `moved` is each cell's rise this pass (inside the
// box). Returns the ground moved: what was cut and what was built,
// together (cubic metres; 0: nothing changed, and `moved` may be as it
// was: with no border, no seconds or nothing to carry the pass does
// nothing). Settings that are no numbers count as the defaults.
double carve_ground(u32 width, u32 height, float spacing, float seconds, std::span<float> bed,
                    std::span<const float> depth, std::span<const float> speed_x,
                    std::span<const float> speed_z, std::span<u8> loose, u32 border,
                    const GroundCarveSettings& settings, std::span<float> sum, std::vector<float>& moved,
                    GroundCarveScratch& scratch, GroundSlumpBox box = {});

} // namespace giant
