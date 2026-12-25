// The ground over the voxel world's bricks (FrameInput::ground), for the
// light under it. The voxel world holds the land as a sheet of surface with
// nothing below, so under it a cone that leaves the voxel world would find
// the open sky: a tunnel 15 m down, seen from afar in coarse voxels, was
// lit like an overcast day along its walls' feet and tops (12-25). Each
// brick lit takes the ground's height over its four corners along
// (LightJob::ground), drawn down where the land between them lies lower, so
// that nothing over the ground is ever taken for under it; the shader gives
// what starts under it the sky from above only (voxel_gi.slang
// k_under_slope). Heights are kept by brick column until the ground changes.
#pragma once

#include "gpu_layout.h"

#include "giant/render/renderer.h"
#include "giant/voxel/clipmap.h"

#include <span>
#include <vector>

namespace giant::render {

class VoxelGround {
public:
    // No ground there (LightJob::ground: nothing is under it).
    static constexpr float k_none = -1.0e30f;

    // Fills the jobs' `ground`: metres over their brick's lowest y. No
    // `ground`: none.
    void fill(std::span<gpu::LightJob> jobs, const voxel::Clipmap& clipmap, const GroundHeights* ground);

    // Heights asked of the ground so far (tests, cost).
    u64 asked() const { return m_asked; }

private:
    // The corners' heights (y up, metres in the world), by brick column.
    struct Column {
        i32 x = 0;
        i32 z = 0;
        u32 level = ~0u;
        double at[4] = {};
    };
    void make(Column& c, double min_x, double min_z, double size, const GroundHeights& ground);

    std::vector<Column> m_columns; // by hash, the newest kept (made at the first fill)
    const GroundHeights* m_of = nullptr;
    u64 m_version = 0;
    u64 m_asked = 0;
};

// The ground's lowest height within `radius` of (x, z), or none (false): a
// hole in it takes the land round it (up to 64 m off).
bool ground_low(const GroundHeights& ground, double x, double z, double radius, double& height);

// How far under the ground `eye` is, 0 (on it, over it, or none there) to 1
// (4 m down and more).
float under_ground(const GroundHeights* ground, const DVec3& eye);

} // namespace giant::render
