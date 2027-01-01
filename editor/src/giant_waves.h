// Giant waves on the sea (world::GiantWave): placed, changed and removed by command, where each is now for what draws
// them, and the spray they throw. How they rise, break and run is world::giant_wave_now and giant_wave_at's.
#pragma once

#include "effects_state.h"

#include "giant/core/math.h"
#include "giant/core/types.h"
#include "giant/render/renderer.h"
#include "giant/world/water.h"

#include <span>
#include <vector>

namespace giant::ai {
class CommandRegistry;
}

namespace giant::editor {

struct EditorState;

// place_giant_wave, set_giant_wave, remove_giant_wave.
void register_giant_wave_commands(ai::CommandRegistry& registry, EditorState& state);

class GiantWaves {
public:
    static constexpr double k_reach = 350.0; // metres from the camera it throws spray (it is houses high)
    static constexpr double k_tries = 240.0; // places tried a second

    // Those there at `seconds` on the water's clock, the sea `tide` metres off its level.
    void update(std::span<const world::Water> water, double seconds, double tide, const DVec3& camera);
    std::span<const world::GiantWaveNow> now() const { return m_now; }
    void for_render(std::vector<render::GiantWave>& out) const;
    // How high they stand over the camera's place (metres over the sea).
    double here() const { return m_here; }
    // Their spray for `seconds` of the game (0: none).
    void spray(EffectsState& effects, const DVec3& camera, double seconds);
    // The loudest of them from `listener`: the nearest place on its crest, and how loud (hear_rush's: by 1 over the
    // distance; 0: none). White water roars; one still rising only hisses along its top.
    struct Roar {
        DVec3 at{};
        float loud = 0.0f;
    };
    Roar roar(const DVec3& listener) const;
    u64 given() const { return m_given; } // bursts since the start

private:
    std::vector<world::GiantWaveNow> m_now;
    double m_here = 0.0;
    double m_level = 0.0;
    double m_carry = 0.0;
    u64 m_count = 0;
    u64 m_given = 0;
};

} // namespace giant::editor
