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

#include <functional>
#include <span>
#include <utility>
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
    // Characters taller than k_tallest standing in water, by key: they make no waves here (the live water's), but
    // what lives in it flees them.
    std::span<const world::WakeSource> giants() const { return m_giants; }
    // The fixed steps run since the last call.
    u32 take_steps();
    u64 starts() const { return m_starts; }
    // What floats rides the small waves: for each body among them near the eye, how high the water stands round
    // it and how it leans, from `height` (metres over the still water and the swell at a place; `sea`: whether
    // it is the sea there) at eight places round its waterline, given to the physics (set_water_ripples). (Round
    // it, not under it: there the field holds the dent the body itself makes.) k_most_rocked at most, the nearest.
    // What fell in feels none of it for its first few bobs, then more and more: the waves round it are its own
    // splash, which would keep it bobbing (a crate dropped from 25 cm for 5.5 s, not 2).
    using Height = std::function<float(double x, double z, bool sea)>;
    void rock(sim::PhysicsWorld& physics, const DVec3& eye, const Height& height);
    usize rocked() const { return m_ripples.size(); } // given the last time
    static constexpr usize k_most_rocked = 256;
    static constexpr double k_rock_reach = 120.0; // metres
    // The water's flow (m/s along x and z) where what makes waves nearest (x, z) is; none: at (x, z).
    void current(const sim::PhysicsWorld& physics, double x, double z, float& flow_x, float& flow_z) const;

private:
    std::vector<world::WakeSource> m_sources;
    std::vector<world::WakeSource> m_next;
    std::vector<world::WakeSource> m_giants;
    std::vector<sim::PhysicsWorld::BodyRipple> m_ripples;
    std::vector<std::pair<double, u32>> m_near;
    std::vector<sim::InWater> m_list; // (kept: no allocation each call)
    struct FellIn {
        u64 key = 0;
        u64 at = 0; // m_clock then
    };
    // (Seconds it is left alone, and as long again until it rides the waves in full.)
    static double left_alone(const world::WakeSource& s);
    std::vector<FellIn> m_fell_in; // by key, until they ride the waves in full
    u64 m_clock = 0; // fixed steps in all
    u32 m_steps = 0;
    u64 m_starts = 0;
};

} // namespace giant::editor
