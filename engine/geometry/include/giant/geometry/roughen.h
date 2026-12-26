// Broken edges for cut pieces (fracture.h): a cut's planes leave every hole with long straight
// sides, as if sawn. Here the lines where a piece's cut faces meet its outside are given teeth, as
// concrete, brick and plaster break.
//
// Two pieces of one level that meet get the same teeth, each by itself: a line between two corners is moved by
// a noise read where it is, so nothing opens between them while they stand. Along the outside it
// moves within the outside, never past its sharp edges, so what stands looks as it did before.
// (The pieces under one get teeth of their own where they were cut, not their parent's.)
// Other teeth than before are another k_cut_version: cuts are kept on disk by it.
#pragma once

#include "giant/core/math.h"
#include "giant/core/types.h"
#include "giant/geometry/fracture.h"
#include "giant/geometry/mesh.h"

#include <array>
#include <span>
#include <unordered_map>
#include <vector>

namespace giant::geometry {

// Does it break ragged? (Wood is cut in splinters already; glass and metal part along clean lines.)
bool breaks_ragged(BreakStyle style);

class Roughen {
public:
    // For the pieces cut from `source`.
    Roughen(const TriangleMesh& source, BreakStyle style);

    // Gives a piece its teeth: `materials` one a triangle, `inside` a cut face's; `offset` is what
    // was taken off its corners since it was cut. A closed piece stays closed.
    void apply(TriangleMesh& piece, std::vector<u16>& materials, u16 inside, const Vec3& offset = {}) const;

    // How far a corner at `at` (in the source's frame) may be moved, `most` at the most.
    float room(const Vec3& at, float most) const;

private:
    bool m_on = false;
    std::vector<std::array<Vec3, 2>> m_edges; // the source's sharp and open edges
    std::unordered_map<u64, std::vector<u32>> m_near; // those near each cell of space
};

} // namespace giant::geometry
