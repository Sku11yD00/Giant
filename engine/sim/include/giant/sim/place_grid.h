// Places on the ground, each with how far round it counts: whether a point is within any of them,
// without looking through them all. Main thread.
#pragma once

#include "giant/core/math.h"
#include "giant/core/types.h"

#include <array>
#include <unordered_map>
#include <vector>

namespace giant::sim {

class PlaceGrid {
public:
    // The place of `id` (in the stead of the one it had).
    void put(u64 id, const DVec3& at, double reach);
    void drop(u64 id);
    void clear();
    bool any(const DVec3& at) const;
    usize size() const { return m_of.size(); }

private:
    // By size: a place is in one cell of the first level whose cells are as wide as its reach, so those
    // that hold a point are in the nine cells round it.
    static constexpr u32 k_levels = 8; // 8 m to 131 km; wider ones, all in a list
    struct Cell {
        i64 x = 0, z = 0;
        bool operator==(const Cell&) const = default;
    };
    struct CellHash {
        usize operator()(const Cell& c) const {
            const u64 h = static_cast<u64>(c.x) * 0x9e3779b97f4a7c15u ^ static_cast<u64>(c.z) * 0xc2b2ae3d27d4eb4fu;
            return static_cast<usize>(h ^ h >> 32);
        }
    };
    struct Place {
        u64 id = 0;
        double x = 0.0, z = 0.0, reach = 0.0;
        bool holds(const DVec3& at) const { return (at.x - x) * (at.x - x) + (at.z - z) * (at.z - z) <= reach * reach; }
    };
    struct Where {
        u32 level = 0;
        Cell cell;
    };
    static double side(u32 level) { return static_cast<double>(u64{8} << (2 * level)); }
    static Cell cell_at(u32 level, double x, double z);
    static bool in(const std::vector<Place>& places, const DVec3& at);

    std::array<std::unordered_map<Cell, std::vector<Place>, CellHash>, k_levels> m_levels;
    std::vector<Place> m_wide;
    std::unordered_map<u64, Where> m_of;
};

} // namespace giant::sim
