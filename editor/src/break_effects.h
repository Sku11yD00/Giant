// What breaking looks and sounds like (destruction plan, step 6), by itself and by what breaks:
// each frame the physics' break events (sim::BreakEvents) throw dust and chips out of the very
// seam that opened and are heard there. Masonry crumbles in grey dust, brick in red, plaster in
// white, wood snaps in splinters, glass shatters in shards, metal rings and sparks; a joint giving
// way sifts dust and groans before anything falls; what lands thumps, the bigger the lower, throws
// up a ring of dust and shakes a player standing near.
//
// The look and sound go by the material (world::Material::surface); a kit's `break_effects` turns
// one building up or down, the settings all of them, and `sounds` names other sounds (loaded ones)
// for a material. The looks are particle looks: a scene's own look of the same name wins.
#pragma once

#include "giant/core/math.h"
#include "giant/core/types.h"
#include "giant/sim/break_events.h"
#include "giant/world/scene.h"

#include <array>
#include <map>
#include <span>
#include <string>
#include <unordered_map>
#include <vector>

namespace giant::editor {

struct EditorState;

// How a material breaks: its looks (null: none), how many a square metre's seam throws, and how
// loud a square metre torn is at 1 m.
struct BreakLook {
    const char* chips = nullptr;
    const char* dust = nullptr;
    float chips_a_metre = 0.0f;
    float dust_a_metre = 0.0f;
    const char* tears = nullptr; // sounds
    const char* gives = nullptr;
    const char* lands = nullptr;
    float loud = 1.0f;
    float pitch = 1.0f;
};
const BreakLook& break_look(world::Surface surface);

class BreakEffects {
public:
    struct Settings {
        float dust = 1.0f; // times what is thrown (0: none; k_most at most)
        float chips = 1.0f;
        float sound = 1.0f;
        float shake = 1.0f;
        // Other sounds, by surface ("concrete") or by surface and what happens ("concrete/landed",
        // "wood/torn", "metal/gave"): a sound's name.
        std::map<std::string, std::string> sounds;
        bool operator==(const Settings&) const = default;
    };
    static constexpr float k_most = world::k_max_destruction_times;
    static constexpr usize k_most_sounds = 64;    // Settings::sounds
    static constexpr usize k_seen_a_frame = 48;   // events drawn (times DestructionAmounts::effects): the most seen first
    static constexpr usize k_heard_a_frame = 3;   // and heard
    static constexpr double k_chips_reach = 250.0; // metres: farther none is seen
    static constexpr double k_dust_reach = 1500.0;

    struct Counts {
        u64 told = 0;
        u64 drawn = 0;
        u64 heard = 0;
        u64 shakes = 0;
    };

    // The physics' events since the last frame drawn and heard, and taken. Call after the effects'
    // update, before their bursts are taken; `seconds` of the game since the last (0, paused: the
    // events wait).
    void update(EditorState& state, double seconds);

    // Of so many puffs of dust, how many are thrown there: the more hangs there already, the fewer, so a
    // building coming down is seen through its dust. Counted as hanging there from now.
    static constexpr double k_haze = 6.0;
    static constexpr float k_haze_much = 60.0f; // puffs: with so many there, half
    float thinned(const DVec3& at, float puffs);

    Settings settings;
    const Counts& counts() const { return m_counts; }

private:
    void draw(EditorState& state, const sim::BreakEvent& e, float scale, double distance);
    void hear(EditorState& state, double seconds);
    void shake(EditorState& state);

    struct Told {
        sim::BreakEvent event;
        float scale = 1.0f;    // its kit's
        double distance = 0.0; // metres from the camera
        float score = 0.0f;
    };
    std::vector<Told> m_told; // scratch
    // The dust thrown lately by place (cells of k_haze m).
    std::unordered_map<u64, float> m_haze;
    // Each kind of sound not begun again at once (a fall is hundreds): seconds left, how loud the last.
    struct Quiet {
        double left = 0.0;
        float heard = 0.0f;
    };
    std::map<std::string, Quiet, std::less<>> m_quiet;
    u32 m_seed = 0;
    Counts m_counts;
};

} // namespace giant::editor
