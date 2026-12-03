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
// The shade on the ambient light within 4 radii of a capsule is the
// character occlusion pass's (src/occluders.h), exact every frame on the
// pixels; the voxel light takes the rest of it, out to the reach (the
// shader hands over between 3 and 4 radii, as that pass fades).
//
// The voxel light follows what moves only as its bricks are lit again, so
// where bodies changed is tracked (track(), before VoxelLight::plan):
// each body is held against where it was last noted, and one that moved
// more than a quarter metre from there (or a quarter of its radius, for one
// thicker than a metre: a giant), grew or shrank by a quarter, came or went gives a box (what it
// reaches and the nearer part of its shadow, where it was and is; one box
// a cell: 32 m for a person, twice that until twice the body's length
// fits, so a giant's limbs of a size share a few boxes; with every place
// taken a smaller body's box makes way before a larger one's, and larger
// ones keep half the places against smaller bodies) whose bricks are lit
// again ahead of the round for 90 frames, those with voxels from half her radius with a part of that
// share to themselves (VoxelBodyChange::first: few, and what she is
// shaded with from afar). Bodies standing still, breathing, give none.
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
inline constexpr double k_voxel_body_track_cell = 32.0; // metres: changes are kept as one box a cell this size...
inline constexpr u32 k_voxel_body_track_sizes = 10;     // ...doubled this often at most, until twice the body's length (with its ends) fits
inline constexpr double k_voxel_body_first = 0.125;     // of a box's `voxel`: bricks with voxels from here have a share of their own (VoxelLight)
inline constexpr double k_voxel_body_shadow_box = 8.0;  // metres down-sun of a body its box reaches (and 6 times its size)
inline constexpr u32 k_voxel_body_changes = 32;         // boxes of change kept at most
inline constexpr u32 k_voxel_body_change_frames = 90;   // frames a box stays after its last change

// Where bodies changed: bricks in `lo`..`hi` (world) with voxels of
// `voxel` metres at most are to be lit again soon.
struct VoxelBodyChange {
    DVec3 lo, hi;
    double voxel = 0.0;
    double first = 0.0; // bricks with voxels of this or more are coarse for it (a share of their own)
    u64 cell = 0;
    u32 size = 0;  // its cell is k_voxel_body_track_cell doubled this often
    u32 until = 0; // the track() count it lasts to
};

class VoxelBodies {
public:
    // This frame's lists: the jobs copied into jobs() with their bodies set
    // (LightJob::brick[3]: first entry << 4 | count, into entries()), the
    // bodies' GPU records in bodies() (camera-relative). `sun`: the unit
    // direction to the sun, or zero with none to cast shadows by.
    void list(std::span<const Occluder> occluders, std::span<const gpu::LightJob> jobs, const voxel::Clipmap& clipmap,
              const DVec3& camera, const Vec3& sun);
    // Every frame the voxel world is lit, before its bricks are picked
    // (none: an empty span, so what was shaded is lit again): where the
    // bodies changed since the last call.
    void track(std::span<const Occluder> occluders, const Vec3& sun);
    // Nothing is lit this frame: forgotten (the next track() takes every body as new).
    void forget();
    std::span<const VoxelBodyChange> changes() const { return m_changes; }

    std::vector<gpu::LightJob>& jobs() { return m_jobs; }
    const std::vector<gpu::VoxelBody>& bodies() const { return m_gpu; }
    const std::vector<u32>& entries() const { return m_entries; }
    u32 listed() const { return m_listed; } // bodies some brick took this frame

private:
    struct Body {
        u32 source;  // index in the frame's occluders
        DVec3 a, b;  // world
        double radius;
        DVec3 mid;
        double half; // of its length
        u32 gpu = ~0u; // index in m_gpu this frame
        u64 stamp = 0;
    };
    struct Pick {
        u32 body;
        double score;
    };
    std::vector<Body> m_bodies;
    struct Anchor {
        DVec3 a, b;
        float radius;
    };
    void changed(const Anchor& at, const DVec3& from_sun);
    std::vector<Anchor> m_anchors, m_anchors_next; // where each body was last noted, in the order they came
    std::vector<VoxelBodyChange> m_changes;
    u32 m_track = 0;
    i64 m_cell_lo[3] = {0, 0, 0}, m_cell_hi[3] = {-1, -1, -1}; // the grid's cells in use
    std::vector<u64> m_looked;                  // cells a brick has looked in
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
