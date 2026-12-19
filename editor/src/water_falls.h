// Waterfalls throw up mist and spray (water reacting to water, W4d): at the
// foot of every fall on the scene's rivers, made by itself from the water as
// drawn, nothing placed by hand. A fall is a run of a river's stretches whose
// surface drops at least k_fall_slope a metre, k_fall_least metres or more in
// all (a sheer fall too: two points a hair apart), drawn as a sheet thrown
// off its lips (WaterMeshes::fall_sheets). Its foot is where that sheet lands:
// at its end (on the river below, or the lake or sea it falls into), and
// part way down wherever it comes out of the air on to water running gently
// (k_fall_foot_slope a metre or less) after k_fall_least or more of drop
// (a fall on to a long chute: a foot where it lands, another at the chute's end).
//
// How much comes off it follows the power of the water falling there: its
// drop times its flow times its width (metres, metres a second, metres). Mist
// is fine water hanging in the air, rising and drifting on the wind, its
// puffs bigger the bigger the fall (a great one stands in a cloud of its
// own); spray is drops thrown up and out downstream that fall back onto the
// water. Both are born across the foot's width, a little downstream of it,
// the mist up to k_mist_climb of the drop high (a great fall's mist climbs).
// Mist is as thick as its foot is big: k_mist_layers puffs over each spot of
// the cloud's ground (so a fall's puffs, and the GPU's overdraw standing in
// them, stay the same however much power falls there), fewer if its power
// gives fewer.
//
// A river RiverBelow runs (a hole above it filling) falls with the share of
// its flow still coming down to its foot (RiverFlow; above the window all
// of it), and the step it puts in at the window's side (a centimetre long)
// is no fall.
//
// Near the camera all of it; farther, fewer and bigger mist puffs (the cloud
// still seen from afar, for less), no spray past k_spray_reach, nothing past
// k_reach; the nearest first. Given each frame to EffectsState within the
// waterfalls' own budgets (add_burst, Share::water), on the game clock (paused: none),
// deterministic (each from a hash of a count), nothing made on the frame path
// but when the water changes.
#pragma once

#include "effects_state.h"

#include "giant/core/math.h"
#include "giant/core/types.h"
#include "giant/world/scene.h"

#include <functional>
#include <span>
#include <string_view>
#include <utility>
#include <vector>

namespace giant::editor {

class WaterFalls {
public:
    static constexpr double k_fall_slope = 0.35;   // metres of drop a metre along, at least, to be a fall
    static constexpr double k_fall_least = 1.5;    // metres it drops in all, at least
    static constexpr double k_fall_foot_slope = 0.75; // metres a metre: part way down a fall, water it lands on running steeper than this is no foot
    static constexpr double k_step_least = 0.015;  // metres: a river RiverBelow runs has no fall over less
    static constexpr double k_reach = 2500.0;      // metres from the camera: none past it
    static constexpr double k_full_near = 250.0;   // metres: all of it within, fewer and bigger past
    static constexpr double k_least_share = 0.1;   // of its puffs, far off
    static constexpr double k_spray_reach = 500.0; // metres: no spray past it
    // A second, for each cubic metre a second of power (drop x flow x width), and at most.
    static constexpr double k_mist_per_power = 0.12;
    static constexpr double k_mist_most = 160.0;
    static constexpr double k_mist_layers = 10.0;  // puffs over each spot of its cloud's ground, at most
    static constexpr double k_mist_life = 6.0;    // seconds, the mist look's (4 to 8)
    static constexpr double k_mist_climb = 0.45;   // of the drop: as high as mist is born
    static constexpr double k_mist_wide = 0.75;    // of a puff's size: its cloud born out past the fall's sides (and as far back over its foot as its sheet was thrown)
    static constexpr double k_spray_per_power = 0.6;
    static constexpr double k_spray_most = 600.0;
    static constexpr double k_splash_per_width = 3.0; // white billows a second at its foot, a metre of its width, by the root of its drop
    static constexpr double k_splash_layers = 10.0;    // billows over each spot of its foot's water, at most
    static constexpr double k_splash_life = 2.25;     // seconds, the splash look's (1.5 to 3)
    // Mist puffs' size (times the mist look's): from, plus this times the
    // root of drop x width, at most.
    static constexpr float k_mist_size_from = 0.6f;
    static constexpr float k_mist_size_per = 0.2f;
    static constexpr float k_mist_size_most = 10.0f;
    static constexpr u32 k_most_bursts = 24; // a fall's a frame, of each

    struct Fall {
        u32 water = 0;    // its river in the scene's water
        u32 top = 0;      // the path points it falls between
        u32 foot = 0;
        DVec3 at{};       // where it lands: its foot's middle, thrown out past the rock's as its sheet is (WaterMeshes::fall_along), on the water (level there)
        float dir_x = 1.0f; // downstream there (unit, level)
        float dir_z = 0.0f;
        float drop = 0.0f;  // metres
        float width = 0.0f; // metres, at its foot
        float flow = 0.0f;  // metres a second
        float thrown = 0.0f; // metres: how far out from the rock its sheet lands
        double land = 0.0;  // where its spray ends: the water's level a little downstream (the lowest)
        double shortest = 0.0; // metres: its shortest stretch along
        float power() const { return drop * flow * width; }
        bool operator==(const Fall&) const = default;
    };

    struct Settings {
        bool on = true;
        float amount = 1.0f; // times the rates, 0 to 4
        bool operator==(const Settings&) const = default;
    };
    const Settings& settings() const { return m_settings; }
    // Numbers that are none, or out of range, are put within it.
    void set_settings(const Settings& settings);

    // A river RiverBelow runs: its name and the share of its flow coming down
    // to each of its path points (0 to 1; RiverBelow::flow_at; none: all of it).
    struct RiverFlow {
        std::string_view river;
        std::function<double(usize point)> share;
    };

    struct Stats {
        u32 falls = 0;   // in the scene's water
        u32 near = 0;    // giving this frame (within k_reach)
        u32 mist = 0;    // particles given this frame
        u32 spray = 0;
        u32 splash = 0;  // white billows churned up at its foot
        u32 cut = 0;     // left out by the budgets
    };

    // The falls in `water` (visible rivers flowing, each fall in order down
    // each river, the rivers in order).
    static std::vector<Fall> find(std::span<const world::Water> water);

    // `version`: changes whenever `water` does (WaterMeshes::version; the
    // falls are found again only then). `seconds` of the game clock (0:
    // paused, none).
    void update(EffectsState& effects, std::span<const world::Water> water, u64 version, const DVec3& camera,
                double seconds, const RiverFlow& running);
    void update(EffectsState& effects, std::span<const world::Water> water, u64 version, const DVec3& camera,
                double seconds) {
        update(effects, water, version, camera, seconds, RiverFlow{});
    }
    std::span<const Fall> falls() const { return m_falls; }
    const Stats& stats() const { return m_stats; }

private:
    Settings m_settings;
    std::vector<Fall> m_falls;
    std::vector<std::pair<double, u32>> m_order; // this frame's near ones: (distance, fall), nearest first
    std::vector<double> m_mist_carry;  // by fall
    std::vector<double> m_spray_carry;
    std::vector<double> m_splash_carry;
    u64 m_version = 0;
    bool m_found = false;
    u64 m_count = 0; // bursts given, all told (each one's seed)
    Stats m_stats;
};

} // namespace giant::editor
