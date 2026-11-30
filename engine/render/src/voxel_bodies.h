// Characters in the voxel world's light: which of the frame's occluders
// (FrameInput::occluders, the capsules of characters' bodies) each voxel
// brick lit this frame takes (src/voxel_light.h), so voxel_light.slang can
// let them shade its voxels from the sun, hide their share of the sky and
// bounce light, and send on the sunlight that falls on them (docs/
// architecture.md "Global illumination"). The voxel world itself does not
// hold characters (their pose changes every frame).
//
// A brick takes the capsules that matter at its voxels' size (a radius of
// at least k_voxel_body_least of a voxel): those whose reach
// (k_voxel_body_reach radii round the capsule) touches it, and, with the
// sun up, those standing between it and the sun (small ones within
// k_voxel_body_shadow metres; big ones however far). At most
// k_max_voxel_bodies, those between it and the sun first, then the ones
// covering most of its sky. Small capsules are found through a grid of
// k_voxel_body_cell cells; those of k_voxel_body_big_radius or more are
// looked at by every brick (giants: few).
//
// Small bodies' shade on the pixels near them is the character occlusion
// pass's (src/occluders.h), exact every frame; the voxel light takes over
// as a capsule grows (voxel_body_weight), so a giant's shade is not
// limited to that pass's reach, distance or count.
#pragma once

#include "giant/core/math.h"
#include "giant/core/types.h"
#include "giant/render/renderer.h"
#include "giant/voxel/clipmap.h"
#include "gpu_layout.h"

#include <span>
#include <utility>
#include <vector>

namespace giant::render {

inline constexpr u32 k_max_voxel_bodies = 12;           // per brick (LightJob holds the count in 4 bits)
inline constexpr float k_voxel_body_reach = 8.0f;       // radii round a capsule (from its axis) its shade and light count
inline constexpr float k_voxel_body_least = 0.25f;      // of a voxel: a thinner capsule does not count on that level
inline constexpr double k_voxel_body_cell = 16.0;       // metres
inline constexpr float k_voxel_body_big_radius = 1.0f;  // metres: from here every brick looks at it
inline constexpr double k_voxel_body_shadow = 64.0;     // metres a small capsule's shadow is looked for
inline constexpr float k_voxel_body_max_radius = 1000.0f;
inline constexpr float k_voxel_body_max_half = 10000.0f; // metres: half a capsule's length at most

// How much of a capsule's shade on the ambient light is the voxel light's
// (the rest is the character occlusion pass's): 0 up to half a metre of
// radius, 1 from a metre and a half.
float voxel_body_weight(float radius);

class VoxelBodies {
public:
    // This frame's lists: the jobs copied into jobs() with their bodies set
    // (LightJob::brick[3]: first entry << 4 | count, into entries()), the
    // bodies' GPU records in bodies() (camera-relative). `sun`: the unit
    // direction to the sun, or zero with none to cast shadows by.
    void list(std::span<const Occluder> occluders, std::span<const gpu::LightJob> jobs, const voxel::Clipmap& clipmap,
              const DVec3& camera, const Vec3& sun);

    std::vector<gpu::LightJob>& jobs() { return m_jobs; }
    const std::vector<gpu::VoxelBody>& bodies() const { return m_gpu; }
    const std::vector<u32>& entries() const { return m_entries; }
    u32 listed() const { return m_listed; } // bodies some brick took this frame

private:
    struct Body {
        u32 source;  // index in the frame's occluders
        DVec3 a, b;  // world
        double radius;
        u32 gpu = ~0u; // index in m_gpu this frame
        u64 stamp = 0;
    };
    struct Pick {
        u32 body;
        double score;
    };
    std::vector<Body> m_bodies;
    std::vector<u32> m_big;                     // bodies every brick looks at
    std::vector<std::pair<u64, u32>> m_cells;   // (cell, body) sorted: the small ones by the cells their reach touches
    std::vector<Pick> m_picks;
    std::vector<gpu::LightJob> m_jobs;
    std::vector<gpu::VoxelBody> m_gpu;
    std::vector<u32> m_entries;
    u32 m_listed = 0;
    u64 m_stamp = 0;
};

} // namespace giant::render
