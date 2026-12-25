#include "destruction_quality.h"

#include <algorithm>
#include <array>

namespace giant::editor {

namespace {

constexpr std::array<const char*, k_destruction_levels> k_names{"low", "medium", "high", "ultra"};

} // namespace

const char* to_string(DestructionLevel level) { return k_names[static_cast<usize>(level)]; }

std::optional<DestructionLevel> destruction_level_from_string(std::string_view name) {
    for (usize i = 0; i < k_names.size(); ++i) {
        if (name == k_names[i]) return static_cast<DestructionLevel>(i);
    }
    return std::nullopt;
}

DestructionLevel destruction_level_for(std::optional<render::GraphicsQuality> graphics) {
    switch (graphics.value_or(render::GraphicsQuality::high)) {
    case render::GraphicsQuality::low: return DestructionLevel::low;
    case render::GraphicsQuality::medium: return DestructionLevel::medium;
    case render::GraphicsQuality::high: return DestructionLevel::high;
    case render::GraphicsQuality::ultra: return DestructionLevel::ultra;
    }
    return DestructionLevel::high;
}

DestructionAmounts destruction_amounts(DestructionLevel level) {
    const sim::ScenePhysicsSettings built; // (High: as built)
    const DestructionAmounts high{built.max_loose, built.max_awake, built.max_flying, built.max_bends, built.simulate_radius, 1.0f, 1.0f};
    const auto times = [&high](float amount, double reach, float effects) {
        const auto of = [amount](u32 n) { return static_cast<u32>(static_cast<float>(n) * amount); };
        return DestructionAmounts{of(high.max_loose), of(high.max_awake), of(high.max_flying), of(high.max_bends),
                                  high.simulate_radius * reach, effects, effects};
    };
    switch (level) {
    case DestructionLevel::low: return times(0.25f, 0.4, 0.33f);
    case DestructionLevel::medium: return times(0.5f, 0.65, 0.66f);
    case DestructionLevel::high: return high;
    case DestructionLevel::ultra: return times(2.0f, 1.5, 2.0f);
    }
    return high;
}

DestructionAmounts DestructionQuality::amounts() const {
    DestructionAmounts a = destruction_amounts(level());
    if (max_loose) a.max_loose = std::min(*max_loose, k_most_loose);
    if (max_awake) a.max_awake = std::min(*max_awake, k_most_awake);
    if (max_flying) a.max_flying = std::min(*max_flying, k_most_flying);
    if (max_bends) a.max_bends = std::min(*max_bends, k_most_bends);
    if (simulate_radius) a.simulate_radius = std::clamp(*simulate_radius, k_least_radius, k_most_radius);
    return a;
}

sim::ScenePhysicsSettings DestructionQuality::physics(sim::ScenePhysicsSettings base) const {
    const DestructionAmounts a = amounts();
    // (What a step does at once goes with how many there are to do it to.)
    const float share = static_cast<float>(a.max_loose) / static_cast<float>(std::max(base.max_loose, 1u));
    const auto of = [share](u32 n, u32 least) { return std::max(static_cast<u32>(static_cast<float>(n) * std::clamp(share, 0.25f, 4.0f)), least); };
    base.rubble_rays = of(base.rubble_rays, 512);
    base.breaks_per_step = of(base.breaks_per_step, 64);
    base.blow_pieces = of(base.blow_pieces, 1024);
    base.max_loose = a.max_loose;
    base.max_awake = a.max_awake;
    base.max_flying = a.max_flying;
    base.max_bends = a.max_bends;
    base.simulate_radius = a.simulate_radius;
    return base;
}

} // namespace giant::editor
