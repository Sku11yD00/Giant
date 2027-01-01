// The shore map: how high the water stands near each place round the camera, for the ground's shading (the
// banks and beaches wet and dark up to a band over the water's edge, by what the ground is made of: resolve.slang).
//
// A square of cells round the camera (k_cells a side, k_cell metres each, its corner on a k_snap metre grid so
// it moves seldom), each holding the level of the water standing over it, or of the water nearest it within
// k_reach cells with how many cells off that is (its ring: 1 to k_reach, in the level's two lowest bits;
// the band over the water thins out ring by ring, so nothing ends at the reach's edge), or none. Built on the
// CPU from a copy of the scene's water near the camera (world::water_part_at: lakes, rivers' stretches by the
// nearest, the sea with its swell's crest; of two waters the higher), a budget of work a frame, when the water
// changes or the camera crosses to another square. A map begun is built to its end (water that changes four
// times a second, a lake filling, or a camera crossing a square in a few frames, would begin again for ever),
// then the next begun; the map in use stays as it is until the next is whole.
#pragma once

#include "giant/core/math.h"
#include "giant/core/types.h"
#include "giant/world/scene.h"

#include <span>
#include <vector>

namespace giant::editor {

class WaterShore {
public:
    static constexpr u32 k_cells = 256;
    static constexpr double k_cell = 1.0;
    static constexpr double k_snap = 32.0;
    static constexpr i32 k_reach = 3;         // cells the water's level is carried out over its banks
    // The work a frame at most (cells looked at, and the points of a lake's shore once a row of it; one
    // part's row at the least): a few tenths of a millisecond. The rings out over the banks after it,
    // k_ring_rows of one a frame.
    static constexpr u64 k_work_a_frame = 60'000;
    static constexpr i32 k_ring_rows = 64;
    static constexpr double k_sea_step = 0.1; // metres the swell's crest is rounded to (a change builds anew)
    static constexpr float k_none = -1.0e30f; // a cell with no water near

    // Moves the building on (once a frame). `version`: changes whenever `water` does (WaterMeshes::version).
    // `sea_swell`: metres the sea reaches over its level at most (its swell's crest, world::swell_most, or its
    // breakers' swash where the swell dies away at the shore): its shore is wet as high as the waves reach.
    // `tide`: which of its steps the sea in `water` stands at (Tides::step; another: built anew).
    void update(std::span<const world::Water> water, u64 version, const DVec3& camera, double sea_swell = 0.0, bool swash = false,
                i64 tide = 0);
    // Builds the whole map for here at once (tests).
    void build_now(std::span<const world::Water> water, u64 version, const DVec3& camera, double sea_swell = 0.0, bool swash = false);
    // Forgets the map (another scene: its ground is not the old scene's water's).
    void clear();
    // A level as the map holds it, without its ring; and the ring (0: water over the cell).
    static float level_of(float cell);
    static u32 ring_of(float cell);

    // The map in use: a level a cell (row after row along x, rows along z; metres over base(), or k_none),
    // empty until the first is built. Cell (0, 0)'s outer corner is at origin_x(), origin_z().
    std::span<const float> levels() const { return m_levels; }
    double origin_x() const { return m_origin_x; }
    double origin_z() const { return m_origin_z; }
    double base() const { return m_base; }
    // How far over its still level the sea stands in the map in use (the `sea_swell` it was built with, rounded).
    double sea_rise() const { return m_have ? static_cast<double>(m_built.sea) * k_sea_step : 0.0; }
    // Whether that rise was given as the breakers' swash (`swash`), not the swell's crest.
    bool sea_swash() const { return m_have && m_built.swash; }
    // The tide's step it was built with.
    i64 tide() const { return m_built.tide; }
    // Changes with each new map (0: none yet).
    u64 version() const { return m_version; }
    // Whether any cell of the map in use has water near (none: nothing for the ground to read).
    bool any() const { return m_any; }
    // The level near a place by the map in use (k_none: none, or outside it); world metres. And how many
    // cells from the water the place's cell is (0: under it; k_reach + 1: none).
    double level_near(double x, double z) const;
    u32 ring_near(double x, double z) const;
    // Whether a map is being built (tests).
    bool building() const { return m_building; }

private:
    struct Part {
        u32 body = 0;                       // of m_bodies
        usize segment = 0;
        i32 x0 = 0, x1 = 0, z0 = 0, z1 = 0; // cells, inclusive
        bool narrow = false;                // a river narrower than two cells: looked for round each cell's middle too
    };
    struct Key {
        u64 water = 0;
        double x = 0.0, z = 0.0;
        i64 sea = 0; // the swell's crest in k_sea_step
        bool swash = false; // that rise is the breakers' swash (`swash` as given)
        i64 tide = 0;
        bool operator==(const Key&) const = default;
    };
    void start(std::span<const world::Water> water, const Key& key, double base);
    bool work(u64 budget); // true: every body done
    void fold();           // the body done into m_next
    bool rings(i32 rows);  // the rings out over the banks, `rows` of one a call (0: a whole ring); true: the map in use
    void step(u64 budget);

    std::vector<float> m_levels;
    double m_origin_x = 0.0, m_origin_z = 0.0, m_base = 0.0;
    u64 m_version = 0;
    bool m_any = false;
    // What the map in use was built for, and the one being built.
    Key m_built{};
    bool m_have = false;
    Key m_next_key{};
    std::vector<float> m_next;           // the highest level of the bodies done, a cell
    std::vector<world::Water> m_bodies;  // the water the parts are of, as it was when the build began
    std::vector<Part> m_parts;           // body after body
    // The body being looked at: its level a cell and how near its middle there (of one river's stretches
    // the nearest counts, as world::water_at's; of two waters the higher, when the body is folded in), and
    // the cells it has touched.
    std::vector<float> m_body_near, m_body_level;
    i32 m_body_x0 = 0, m_body_x1 = -1, m_body_z0 = 0, m_body_z1 = -1;
    std::vector<double> m_crossings;     // a lake's shore over the row (world::lake_row)
    std::vector<float> m_ring_levels;    // the cells known, the rings so far
    double m_next_base = 0.0;
    usize m_part = 0;
    i32 m_row = 0;                       // of the part: the next to look at
    struct Found {
        u32 cell = 0;
        float level = 0.0f;
    };
    std::vector<Found> m_ring_found;     // the ring's cells so far
    i32 m_ring_row = 0;
    u32 m_ring = 0;                      // 0: the bodies still; else the next ring out
    bool m_ring_any = false;
    float m_sea = k_none; // the sea's level in the map being built (none: no sea)
    bool m_building = false;
};

} // namespace giant::editor
