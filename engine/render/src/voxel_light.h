// Which voxel bricks get their light worked out each frame (global
// illumination, docs/architecture.md "Global illumination").
//
// The light pool sits beside the voxel world's brick pool: two u32 slots per
// voxel (voxel::pack_light; the second a thin voxel's back face's), brick after
// brick, in the same pool indices, and after them all a byte a slot (voxel_light.slang's own_light). In the
// second slot of a voxel that is not thin: what it sends back (voxel_gi.slang's pack_seen).
// The GPU lights a budgeted number of bricks a frame (voxel_light.slang);
// this picks them:
// - a brick just put in a pool index is first cleared to "not lit" (what
//   the index held before was another brick's), then lit as soon as the
//   budget allows, before anything else;
// - a brick built again in place keeps its old light until lit again,
//   which it is next, the same way;
// - the rest are lit again in turn, round the pool, so moving sun and
//   changing surroundings reach every brick within (bricks / budget)
//   frames, and light bounces once more each time round. A quarter of the
//   budget is kept for the round, so it goes on while new bricks keep
//   coming (the camera flying fast).
// - where characters' bodies changed (src/voxel_bodies.h hands in boxes),
//   the bricks in reach are lit again ahead of the round, so their shade
//   and light follow them: a slice of the pool is looked through each
//   frame for bricks in the boxes not lit for a few frames; they take up
//   to a quarter of the budget, after the new bricks, and leave the round
//   at least half of what is kept for it. Bricks coarse for a box they
//   are in (VoxelBodyChange::first) have a quarter of that to themselves
//   and the finer ones the rest (either takes what the other leaves): a
//   giant's box holds more fine bricks than the share lights, and the
//   coarse ones are few and all she is shaded with from afar.
// - where the world itself changed (a hole blown in a wall, a door
//   opened: bricks built again in place), those round it are lit again
//   the same way after them, with a quarter of their own, for a second and a half: the daylight through the hole
//   and what it lights on the far side, which the round came to last. Not
//   where whole windows are built again (k_voxel_light_touched_most).
// - where the light outside jumped (the clock set from dusk to noon, a
//   cut to other weather: light_jumped), every brick is out of date at
//   once: those round the eye are lit again the same way, for a second or
//   two, with three quarters of the budget, so what is seen close by
//   settles over a few of their own rounds, not of the whole pool's.
// Nothing is lit when global illumination is off; turned on again, the
// bricks put in the pool meanwhile are cleared and lit first (the voxel
// world numbers its placements), the rest keep their light until the round
// comes to them.
#pragma once

#include "giant/core/types.h"
#include "gpu_layout.h"
#include "voxel_bodies.h"

#include <deque>
#include <span>
#include <vector>

namespace giant::render {

class VoxelScene;

struct VoxelLightStats {
    u32 lit = 0;     // bricks lit this frame
    u32 cleared = 0; // bricks cleared this frame
    u32 waiting = 0; // new or rebuilt bricks not lit yet
    u32 again = 0;   // of those lit: ahead of the round, for bodies that changed
};

inline constexpr u32 k_voxel_light_scan = 4096; // pool indices looked at a frame for bricks where bodies changed
inline constexpr u32 k_voxel_light_rest = 8;    // frames a brick lit for them is left before it is lit for them again

inline constexpr double k_voxel_light_touched_voxel = 1.0; // metres: a change is followed on bricks of voxels up to this
inline constexpr double k_voxel_light_touched_reach = 8.0; // metres round a changed brick lit again soon (a room across)
inline constexpr double k_voxel_light_touched_box = 64.0;  // metres a box of changes is across at most
inline constexpr u32 k_voxel_light_glowed_boxes = 4;       // boxes of glows' changes kept at most
inline constexpr u32 k_voxel_light_touched_boxes = 8;      // boxes of changes kept at most (the oldest gives way)
inline constexpr u32 k_voxel_light_touched_frames = 90;    // frames a box lasts after its last change
inline constexpr u32 k_voxel_light_touched_most = 256;     // bricks built again over some 20 frames past which it is no change of a place, but the round's
inline constexpr double k_voxel_light_jump_reach = 24.0; // metres round the eye lit first when the light outside jumped
inline constexpr u32 k_voxel_light_jump_frames = 120;    // frames they are
inline constexpr u32 k_voxel_light_least = 32; // bricks a frame the GPU time cap never goes under (nor over the settings' most)

// How many bricks to light a frame so the "gi" pass stays near a GPU time
// (RenderSettings::gi_ms_per_frame), from the pass's GPU timing over the
// last frames. A forest's bricks hold far more filled voxels than a town's
// surface shells, so the same number of bricks costs several times as much
// there. The time is fitted as a fixed part and a part a brick (least
// squares over the frames, newer ones weighing more): the GPU lights its
// bricks side by side, so on a big GPU the pass takes about its slowest
// brick's time however few are lit, and a time split evenly over the bricks
// would cut them to the least and keep them there. Now and then a few
// frames light half the bricks so the fit sees more than one count, and a
// time well over the fit's raises it within a few frames.
class VoxelLightBudget {
public:
    // `most`: the settings' bricks a frame; `target_ms` <= 0, or nothing
    // measured yet: `most`. Else what fits the time, between
    // k_voxel_light_least (or `most`, if fewer) and `most`; a quarter of the
    // time is the bricks' however long the fixed part takes.
    u32 bricks(u32 most, float target_ms) const;
    // This frame's bricks from bricks()' `allowed`: in a few frames now and
    // then, half, for the fit. Called once a frame.
    u32 vary(u32 allowed);
    // A frame's "gi" GPU time and the bricks it lit. Few bricks (under 8)
    // tell little past the pass's fixed cost: left out.
    void measured(float ms, u32 lit);
    // Global illumination off: measured afresh when back on.
    void forget() { *this = VoxelLightBudget{}; }
    // The time a brick adds (the fit's; before it, the time over the
    // bricks), and the fixed part (0 before the fit). 0: not measured yet.
    float ms_per_brick() const { return m_fitted ? m_slope : m_per_brick; }
    float fixed_ms() const { return m_fitted ? m_fixed : 0.0f; }

private:
    float m_per_brick = 0.0f; // the time over the bricks, smoothed (before the fit)
    // Weighted means of the bricks lit (n) and the time (t): n, t, n*n, n*t.
    double m_n = 0.0, m_t = 0.0, m_nn = 0.0, m_nt = 0.0;
    u32 m_samples = 0; // measured since forget()
    u32 m_fresh = 0;   // ...since the fit started again
    u32 m_dearer = 0;  // frames in a row far over the fit
    bool m_fitted = false;
    float m_fixed = 0.0f;
    float m_slope = 0.0f;
    u32 m_frame = 0; // for vary()
};

// Whether the light outside is another from one frame to the next (the sun's or moon's way or
// strength, the sky's), more than any clock or weather running changes it. Both dark: no.
bool light_jumped(const Lighting& before, const Lighting& now);

class VoxelLight {
public:
    explicit VoxelLight(u32 capacity);
    ~VoxelLight();
    VoxelLight(const VoxelLight&) = delete;
    VoxelLight& operator=(const VoxelLight&) = delete;

    // This frame's work, after the voxel world's update: up to `budget`
    // bricks lit (at least one when any are in the pool). `changes`:
    // where bodies changed (VoxelBodies::changes()).
    void plan(const VoxelScene& scene, u32 budget, std::span<const VoxelBodyChange> changes = {});
    // Light came, went or changed in a box (glow_lights.h), before this frame's plan: lit again soon.
    void changed(const DVec3& lo, const DVec3& hi);
    // The light outside jumped (light_jumped), before this frame's plan: round `eye` first.
    void jumped(const DVec3& eye);
    // A frame without global illumination: what the voxel world places
    // meanwhile is caught up with next time.
    void off();
    // This frame's work never reached the GPU (out of memory): next time,
    // what was placed since the frame before is cleared again, and this
    // frame's bricks are lit first.
    void lost();

    std::span<const u32> clears() const { return m_clears; }       // pool indices
    // Bricks built again in place: what their voxels were seen as is to be forgotten before they are
    // lit (cs_clear's k_clear_seen; `placed` ones are among clears()).
    std::span<const u32> unseen() const { return m_unseen; } // pool indices, each with the top bit
    // Every brick in the pool was lit since the light outside last jumped (or GI came on): what
    // voxels send back as stored is no other hour's.
    bool seen_as_now() const { return m_behind == 0; }
    std::span<const gpu::LightJob> jobs() const { return m_jobs; }
    std::span<gpu::LightJob> jobs() { return m_jobs; } // (their `ground` is filled after plan(): VoxelGround)
    const VoxelLightStats& stats() const { return m_stats; }

private:
    void queue(u32 index);
    void drop(std::deque<u32>& soon, u8 as); // a queue emptied, those in it (m_queued `as`) the round's
    void touch(const VoxelBodyChange& here); // into m_touched
    static bool joined(std::vector<VoxelBodyChange>& boxes, const VoxelBodyChange& here); // into one of them it meets
    std::vector<VoxelBodyChange> m_glowed; // where what glows changed (changed())
    void touched(const VoxelScene& scene); // the boxes round this frame's bricks built again

    u32 m_capacity = 0;
    bool m_catch_up = true; // first frame, or after off() / lost(): look for what was placed meanwhile
    u64 m_seen = 0;         // the voxel world's placements() as of the last plan
    u64 m_seen_before = 0;  // ...and as of the one before it (lost())
    std::vector<u32> m_clears;
    std::vector<u32> m_unseen;
    std::vector<gpu::LightJob> m_jobs;
    std::deque<u32> m_urgent;  // pool indices to light before the round
    std::deque<u32> m_soon_first; // pool indices to light after those, before the round (bodies changed there): the bricks coarse for a box they are in
    std::deque<u32> m_soon;       // ...and the finer ones of a box
    std::deque<u32> m_world;      // ...then those round where the world or the light outside changed
    std::vector<u8> m_queued;  // per pool index: 1 in m_urgent, 2 in m_soon or m_soon_first, 3 in m_world
    std::vector<VoxelBodyChange> m_touched; // where the world changed (`until`: the plan() it lasts to)
    VoxelBodyChange m_jump;                 // where the light jumped round the eye (`until` before this plan(): not now)
    bool m_jumping = false;                 // the light had jumped as of the last plan
    float m_rebuilt_lately = 0.0f;          // bricks built again over the last frames (about 20)
    std::vector<VoxelBodyChange> m_changes; // ...with where bodies did, and m_jump
    u32 m_scan = 0;            // the next pool index looked at for m_soon
    std::vector<u32> m_stamp;  // per pool index: the plan() that last lit it
    std::vector<u32> m_cleared; // per pool index: the plan() that last cleared it
    u32 m_frame = 0;
    u32 m_cursor = 0;          // the round's next pool index
    u32 m_behind = 0;          // pool indices the round has still to come by since the light jumped
    VoxelLightStats m_stats;
};

} // namespace giant::render
