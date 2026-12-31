// What build_tile needs of the solids (nav.h's Solid) over one tile: their
// surfaces over each sample, and what of them stands in the way there.
// Heights are the world's; along the ground, metres from the tile's corner.
#pragma once

#include "giant/nav/nav.h"

#include <limits>
#include <span>
#include <vector>

namespace giant::nav {

// The way through a sample whose middle is too near something: points of its own square that are
// not. A bit each, row by row along +z.
inline constexpr int k_spots = 5; // a side
inline constexpr double k_spot_spacing = k_nav_spacing / k_spots;
inline constexpr double spot_x(int spot) { return (spot % k_spots - k_spots / 2) * k_spot_spacing; } // from the middle
inline constexpr double spot_z(int spot) { return (spot / k_spots - k_spots / 2) * k_spot_spacing; }
inline constexpr u32 k_all_spots = (1u << (k_spots * k_spots)) - 1;
// Of the free spots of a sample, the sides (bits: +x, -x, +z, -z) that none is at: nothing is walked to over
// those. (Where one is, whatever stands free beside it on the other side is on the same side of any wall:
// they are nearer each other than one is wide.)
constexpr u32 shut_ways(u32 free) {
    constexpr u32 k_column = 0x108421u, k_row = 0x1fu;
    static_assert(k_spots == 5);
    return ((free & k_column << 4) == 0 ? 1u : 0u) | ((free & k_column) == 0 ? 2u : 0u) | ((free & k_row << 20) == 0 ? 4u : 0u) |
           ((free & k_row) == 0 ? 8u : 0u);
}

class TileSolids {
public:
    TileSolids(world::CellCoord cell, const NavSettings& settings) : m_cell(cell), m_settings(settings) {}

    // Those of `o`'s triangles that reach the tile.
    void add(const Obstacle& o, float bottom, float top);
    // Once all are added.
    void sort();

    // A surface over a sample.
    struct Hit {
        u32 k = 0; // the sample
        float y = 0.0f;
        u32 solid = 0;
        bool up = false;   // stood on: its face looks up, or it is solid from both sides
        bool faces_up = false;
        bool both = false; // solid from both sides
        bool flat = false; // no steeper than one walks
    };
    // Those over sample k, lowest first.
    std::span<const Hit> over(u32 k) const {
        if (m_first.empty()) return {};
        return std::span<const Hit>(m_hits).subspan(m_first[k], m_first[k + 1] - m_first[k]);
    }
    bool empty() const { return m_triangles.empty(); }

    // Whether one stood at `y` over sample k would be within a solid: `sure`, or perhaps (one with no
    // underside, that may be a rock's as well as an awning's).
    enum class Within : u8 { no, perhaps, sure };
    Within within(u32 k, float y) const;

    // Marks the samples of `ask` (not 0) at whose heights a triangle stands in the way within the
    // agent's radius of the middle, in `out`.
    void block(const std::vector<u8>& ask, const std::vector<float>& height, std::vector<u8>& out) const;
    // The same of every spot: the bits of those blocked, for the samples `ask` marks.
    void block_spots(const std::vector<u8>& ask, const std::vector<float>& height, std::vector<u32>& out) const;

    // A place on the tile (metres from its corner) and, asked of `tops`, the heights of what is stood on there.
    struct Spot {
        float x = 0.0f, z = 0.0f;
        std::vector<float> tops;
    };
    void tops(std::vector<Spot>& spots) const;

private:
    struct Triangle {
        Vec3 a, b, c;
        float lo = 0.0f, hi = 0.0f;
        bool stood = false; // faces up, or solid from both sides, and no steeper than one walks
    };
    // Whether the ground goes up from sample k, as a flight of stairs does.
    static bool climbs(u32 k, const std::vector<float>& height, float step);
    template <typename Fn>
    void each_near(const std::vector<u8>& ask, const std::vector<float>& height, float reach, Fn&& fn) const;

    world::CellCoord m_cell;
    NavSettings m_settings;
    std::vector<Triangle> m_triangles;
    std::vector<Hit> m_hits;
    std::vector<u32> m_first; // per sample, into m_hits
    u32 m_solids = 0;
};

// Of the samples one may pass aside (`spots`: which of theirs are free; 0: not one), those that join ground
// which nothing else joins, in `joins`: a doorway narrower than the samples can tell. `open`: the samples walked.
void find_joins(const std::vector<u8>& open, const std::vector<float>& height, const std::vector<u32>& spots, float step, std::vector<u8>& joins);

} // namespace giant::nav
