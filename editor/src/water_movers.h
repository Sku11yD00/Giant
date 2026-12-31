// What makes waves in the water: each body and character the physics finds
// with some of it under water, as the oval it is at the surface and how deep
// it reaches (world::WakeSource; how fast it falls, for the hole it opens
// going in), for world::WakeField to make the rings and
// wakes of. Followed in the physics' own fixed steps, so what moves evenly
// makes an even wake at any frame rate.
//
// Not here: a grown character's feet (WaterWake's live water parts round
// those), what stands fixed in a river (WaterRocks'), and bodies moved by
// hand (kinematic: the physics looks for water round dynamic ones alone).
#pragma once

#include "giant/core/types.h"
#include "giant/sim/physics.h"
#include "giant/world/wake_field.h"

#include <span>
#include <vector>

namespace giant::editor {

class WaterMovers {
public:
    static constexpr float k_tallest = 4.0f; // metres: a taller character's feet stir the live water instead

    // After a step() call that ran `steps` fixed steps.
    void after_step(const sim::PhysicsWorld& physics, u32 steps);
    // Nothing in the water any more, and the waves gone with it (starts() counts it).
    void clear();

    std::span<const world::WakeSource> sources() const { return m_sources; } // by key
    // The fixed steps run since the last call.
    u32 take_steps();
    u64 starts() const { return m_starts; }
    // The water's flow (m/s along x and z) where what makes waves nearest (x, z) is; none: at (x, z).
    void current(const sim::PhysicsWorld& physics, double x, double z, float& flow_x, float& flow_z) const;

private:
    std::vector<world::WakeSource> m_sources;
    std::vector<world::WakeSource> m_next;
    std::vector<sim::InWater> m_list; // (kept: no allocation each call)
    u32 m_steps = 0;
    u64 m_starts = 0;
};

} // namespace giant::editor
