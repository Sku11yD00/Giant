// The ground over the voxel world's bricks (FrameInput::ground), for the
// light under it. The voxel world holds the land as a sheet of surface with
// nothing below, so under it a cone that leaves the voxel world would find
// the open sky: a tunnel 15 m down, seen from afar in coarse voxels, was
// lit like an overcast day along its walls' feet and tops (12-25). Each
// brick lit takes the ground's height over its four corners along
// (LightJob::ground), drawn down where the land between them lies lower, so
// that nothing over the ground is ever taken for under it; the shader gives
// what starts under it the sky from above only (voxel_gi.slang
// k_under_slope), or where its way comes out over the land (LandMap: a
// tunnel's mouth in a hillside). Heights are kept by brick column; when the
// ground changes (a crater, a brush held down) a share of them is asked for
// again each frame and the old ones do until then.
#pragma once

#include "gpu_layout.h"

#include "giant/render/renderer.h"
#include "giant/voxel/clipmap.h"

#include <limits>
#include <span>
#include <vector>

namespace giant::render {

class VoxelGround {
public:
    // No ground there (LightJob::ground: nothing is under it).
    static constexpr float k_none = -1.0e30f;

    // Old columns asked for again a frame, at most.
    static constexpr u32 k_again = 128;

    // Fills the jobs' `ground`: metres over their brick's lowest y. No
    // `ground`: none. From k_holes_from on, holes in the land over a brick are
    // told too (LightJob::level): a pit's floor is under no land.
    static constexpr u32 k_holes_from = 5;
    void fill(std::span<gpu::LightJob> jobs, const voxel::Clipmap& clipmap, const GroundHeights* ground);

    // Heights asked of the ground so far (tests, cost).
    u64 asked() const { return m_asked; }

private:
    // The corners' heights (y up, metres in the world), by brick column.
    struct Column {
        i32 x = 0;
        i32 z = 0;
        u32 level = ~0u;
        u64 version = 0;
        double at[4] = {};
        bool holes = false; // some of it over a hole in the land
    };
    void make(Column& c, double min_x, double min_z, double size, const GroundHeights& ground);

    std::vector<Column> m_columns; // by hash, the newest kept (made at the first fill)
    const GroundHeights* m_of = nullptr;
    u64 m_asked = 0;
};

// The land's heights round the camera on a grid (land_map.slang), for ways
// under the ground that come out over it. Filled a few cells a frame, the
// nearest rows as the camera moves first; cells not known yet read as 1e30,
// those in a hole as the land round it k_hole higher.
class LandMap {
public:
    static constexpr u32 k_side = 128;    // land_map.slang k_land_side
    static constexpr double k_cell = 4.0; // metres (k_land_cell)
    static constexpr u32 k_a_frame = 2048; // cells asked for a frame, at most
    static constexpr float k_unknown = 1.0e30f;
    static constexpr float k_hole = 1.0e6f; // added in a hole (k_land_hole)

    void update(const GroundHeights* ground, const DVec3& eye);
    bool on() const { return m_given && m_known; } // a ground is given and some of it known
    // The heights over `eye`, k_side rows of k_side (along +x, rows along +z).
    void write(const DVec3& eye, std::span<float> out) const;
    // The first cell's place, relative to `eye` (x, z).
    void corner(const DVec3& eye, float& x, float& z) const;
    u64 asked() const { return m_asked; }

private:
    struct Cell {
        i64 x = std::numeric_limits<i64>::min();
        i64 z = 0;
        u64 version = 0;
        double height = 0.0; // infinite: none there
        bool hole = false;
    };
    static usize slot(i64 x, i64 z);

    std::vector<Cell> m_cells; // each at its place on the grid, wrapped
    const GroundHeights* m_of = nullptr;
    i64 m_x = 0; // the corner, in cells
    i64 m_z = 0;
    u64 m_version = 0;
    usize m_cursor = 0;
    bool m_done = false; // every cell is this corner's and this version's
    bool m_given = false;
    bool m_known = false;
    u64 m_asked = 0;
};

// The ground's lowest height within `radius` of (x, z), or none (false): a
// hole in it takes the land round it (up to 64 m off).
bool ground_low(const GroundHeights& ground, double x, double z, double radius, double& height);

// How far under the ground `eye` is, 0 (on it, over it, or none there) to 1
// (4 m down and more).
float under_ground(const GroundHeights* ground, const DVec3& eye);

} // namespace giant::render
