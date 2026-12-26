#pragma once

// How much destruction there is at once, for the PC it runs on: Low to Ultra. High is as built (an
// RTX 3060 PC); Low and Medium cost less, Ultra shows more on a strong one. Only amounts change: what
// breaks, from what blow, and which building falls is the same at every level (how many of its pieces
// tumble as bodies, and how many fly as small rubble, is not).

#include <optional>
#include <string_view>

#include "giant/core/types.h"
#include "giant/render/graphics_quality.h"
#include "giant/sim/scene_physics.h"

namespace giant::editor {

enum class DestructionLevel : u8 { low, medium, high, ultra };
inline constexpr usize k_destruction_levels = 4;

const char* to_string(DestructionLevel level);
std::optional<DestructionLevel> destruction_level_from_string(std::string_view name);

struct DestructionAmounts {
    u32 max_loose = 0;            // pieces falling or lying as bodies at once
    u32 max_awake = 0;            // moving at once, before small ones fly as rubble instead
    u32 max_flying = 0;           // small rubble flying at once
    u32 max_bends = 0;            // pieces hanging bent at once
    double simulate_radius = 0.0; // metres from the camera within which pieces fall as bodies
    float effects = 1.0f;         // times the seams that throw dust and chips a frame
    float marks = 1.0f;           // times the cracks and dents kept (set_damage_marks's `most`)
    bool operator==(const DestructionAmounts&) const = default;
};
DestructionAmounts destruction_amounts(DestructionLevel level);
// The level that goes with a graphics level (none: as built).
DestructionLevel destruction_level_for(std::optional<render::GraphicsQuality> graphics);

// What a level gives, with what was set by hand in its place.
struct DestructionQuality {
    std::optional<DestructionLevel> chosen;                // none: automatic
    DestructionLevel automatic = DestructionLevel::high;   // the graphics level's (the editor sets it each frame)
    std::optional<u32> max_loose, max_awake, max_flying, max_bends;
    std::optional<double> simulate_radius;

    // The most each can be set to.
    static constexpr u32 k_most_loose = 16384;
    static constexpr u32 k_most_awake = 8192;
    static constexpr u32 k_most_flying = 131072;
    static constexpr u32 k_most_bends = 4096;
    static constexpr double k_least_radius = 50.0;
    static constexpr double k_most_radius = 2000.0;

    DestructionLevel level() const { return chosen.value_or(automatic); }
    DestructionAmounts amounts() const;
    // `base` with the amounts in it, and what goes with them (rays, breaks a step, pieces a blow).
    sim::ScenePhysicsSettings physics(sim::ScenePhysicsSettings base) const;
    bool operator==(const DestructionQuality&) const = default;
};

} // namespace giant::editor
