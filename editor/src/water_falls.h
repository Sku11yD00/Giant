// Waterfalls throw up mist and spray (water reacting to water, W4d): at the
// foot of every fall on the scene's rivers, made by itself from the water as
// drawn, nothing placed by hand. A fall is a run of a river's stretches whose
// surface drops at least k_fall_slope a metre, k_fall_least metres or more in
// all (a sheer fall too: two points a hair apart). Its foot is where the run
// ends (in the river below, or the lake or sea it falls into).
//
// How much comes off it follows the power of the water falling there: its
// drop times its flow times its width (metres, metres a second, metres). Mist
// is fine water hanging in the air, rising and drifting on the wind, its
// puffs bigger the bigger the fall (a great one stands in a cloud of its
// own); spray is drops thrown up and out downstream that fall back onto the
// water. Both are born across the foot's width, a little downstream of it.
//
// Near the camera all of it; farther, fewer and bigger mist puffs (the cloud
// still seen from afar, for less), no spray past k_spray_reach, nothing past
// k_reach. Given each frame to EffectsState within the weather's budgets
// (add_burst, after the weather's own), on the game clock (paused: none),
// deterministic (each from a hash of a count), nothing made on the frame path
// but when the water changes.
#pragma once

#include "effects_state.h"

#include "giant/core/math.h"
#include "giant/core/types.h"
#include "giant/world/scene.h"

#include <span>
#include <vector>

namespace giant::editor {

class WaterFalls {
public:
    static constexpr double k_fall_slope = 0.35;   // metres of drop a metre along, at least, to be a fall
    static constexpr double k_fall_least = 1.5;    // metres it drops in all, at least
    static constexpr double k_reach = 2500.0;      // metres from the camera: none past it
    static constexpr double k_full_near = 250.0;   // metres: all of it within, fewer and bigger past
    static constexpr double k_least_share = 0.1;   // of its puffs, far off
    static constexpr double k_spray_reach = 500.0; // metres: no spray past it
    // A second, for each cubic metre a second of power (drop x flow x width), and at most.
    static constexpr double k_mist_per_power = 0.12;
    static constexpr double k_mist_most = 160.0;
    static constexpr double k_spray_per_power = 0.6;
    static constexpr double k_spray_most = 600.0;
    // Mist puffs' size (times the mist look's): from, plus this times the
    // root of drop x width, at most.
    static constexpr float k_mist_size_from = 0.6f;
    static constexpr float k_mist_size_per = 0.12f;
    static constexpr float k_mist_size_most = 6.0f;
    static constexpr u32 k_most_bursts = 24; // a fall's a frame, of each

    struct Fall {
        u32 water = 0;    // its river in the scene's water
        u32 top = 0;      // the path points it falls between
        u32 foot = 0;
        DVec3 at{};       // its foot's middle, on the water (level there)
        float dir_x = 1.0f; // downstream there (unit, level)
        float dir_z = 0.0f;
        float drop = 0.0f;  // metres
        float width = 0.0f; // metres, at its foot
        float flow = 0.0f;  // metres a second
        float power() const { return drop * flow * width; }
        bool operator==(const Fall&) const = default;
    };

    struct Stats {
        u32 falls = 0;   // in the scene's water
        u32 near = 0;    // giving this frame (within k_reach)
        u32 mist = 0;    // particles given this frame
        u32 spray = 0;
        u32 cut = 0;     // left out by the budgets
    };

    // The falls in `water` (visible rivers flowing, each fall in order down
    // each river, the rivers in order).
    static std::vector<Fall> find(std::span<const world::Water> water);

    // `version`: changes whenever `water` does (WaterMeshes::version; the
    // falls are found again only then). `seconds` of the game clock (0:
    // paused, none).
    void update(EffectsState& effects, std::span<const world::Water> water, u64 version, const DVec3& camera,
                double seconds);
    std::span<const Fall> falls() const { return m_falls; }
    const Stats& stats() const { return m_stats; }

private:
    std::vector<Fall> m_falls;
    std::vector<double> m_mist_carry;  // by fall
    std::vector<double> m_spray_carry;
    u64 m_version = 0;
    bool m_found = false;
    u64 m_count = 0; // bursts given, all told (each one's seed)
    Stats m_stats;
};

} // namespace giant::editor
