// A giant's growth pulse: one press, one surge of growth with everything that
// comes with it, over about three seconds. The size surges up `by` times in
// the first `surge_seconds` (GrowthState, eased out: most of the way at once),
// her soft parts swell out and settle (AnimationState::set_swell: breasts
// most, thighs, calves and upper arms less), a glow washes over her skin
// (render::SkinGlow: an even wash, a rim round her outline, winding energy
// lines, a bright band climbing from her feet to her head, a hot core at her
// middle), a light of the same colour at her middle lights what is round her,
// sparkles rise off her, stones and dust jump at her feet, the view shakes and
// the pulse is heard (audio::synth_growth_pulse, slower and lower the larger
// she is).
//
// Pulses stack: another press while one runs starts its own (from the size
// the last one is heading to, so each press is `by` more); the glows add up
// (to k_most_glow), the swells too (to k_most_swell), and the youngest's band
// climbs. At most k_most_pulses run on one entity (the oldest makes way) and
// k_max_pulsing entities pulse at once.
//
// This class keeps the timelines (pure, no world): what each entity's pulses
// add up to now (now()), and the moments that set something off this update
// (take(): a pulse's start, then its sparkles). pulse_world and pulse_glows
// (editor_commands.h) turn those into sounds, particles, the light, the swell and the glow.
//
// View state, as growth: stopping the simulation, or another scene, ends them.
#pragma once

#include "giant/core/math.h"
#include "giant/world/scene.h"

#include <map>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace giant::editor {

class GrowthState;

class GrowthPulses {
public:
    // How a pulse looks, sounds and grows (set_growth_pulse). Numbers out of range are put within it.
    struct Look {
        float by = 1.12f;           // times the size, each pulse (0.5 to 4; under 1 shrinks)
        float surge_seconds = 0.6f; // the size's surge (0.05 to 10)
        float seconds = 3.0f;       // the whole pulse: glow, swell, sparkles (0.5 to 20)
        Vec3 color{1.0f, 0.16f, 0.5f}; // linear, 0 to 1
        float glow = 3.0f;          // the skin's glow at its height (0 to 100)
        float swell = 0.22f;        // the breasts' swell at its height, a share (0 to 1); the rest less
        float sparkles = 1.0f;      // times as many (0 to 4)
        float debris = 1.0f;        // stones and dust at her feet, times as many (0 to 4)
        float light = 1.0f;         // times as bright (0 to 4)
        float sound = 1.0f;         // times as loud (0 to 4)
        float shake = 1.0f;         // times the view's shake (0 to 4)
        float jiggle = 1.0f;        // the throb through her soft parts as it starts, times (0 to 3)
        // Her voice as each pulse starts: one of these sounds (AudioState's names; k_most_voices),
        // picked at random, never the same twice running; `voice` times a person's loudness (0 to 4).
        std::vector<std::string> voices;
        float voice = 1.0f;
    };
    static constexpr usize k_most_voices = 32;
    const Look& look() const { return m_look; }
    void set_look(const Look& look);

    static constexpr usize k_most_pulses = 8;  // on one entity at once
    static constexpr usize k_max_pulsing = 16; // entities at once
    static constexpr float k_most_glow = 2.0f;  // times one pulse's height
    static constexpr float k_most_swell = 0.6f; // a share

    // A pulse on `id` now: its size surges (growth.grow) and its timeline starts, in the
    // simulation's run `run` (PhysicsState::runs). Empty: done; else why not (as grow's, or too
    // many pulsing). The caller sees that the physics simulates.
    std::string pulse(const world::Scene& scene, GrowthState& growth, world::EntityId id, u64 run);
    // Each frame: time moves on (`seconds` of the game's); as growth, stopped, another run or
    // another scene ends them all.
    void update(const world::Scene& scene, bool simulating, u64 run, double seconds);
    void clear();

    // An entity's pulses added up now, as shares of one pulse's height (glow: times look().glow).
    struct Now {
        float glow = 0.0f;   // the wash and the rim
        float lines = 0.0f;  // the energy lines
        float core = 0.0f;   // the hot core at her middle
        float band = 0.0f;   // the climbing band's brightness
        float band_at = 0.0f; // where it is: 0 her feet, 1 her head
        float swell = 0.0f;  // her soft parts' swell (a share: breasts' factor 1 + swell)
        float light = 0.0f;  // the light at her middle
        double flow = 0.0;   // seconds the lines have drifted
        usize pulses = 0;    // running
    };
    const std::map<world::EntityId, Now>& pulsing() const { return m_now; }

    // What set something off since last taken, in order (k_most_beats at most: the oldest go).
    enum class BeatKind : u8 { start, sparkle };
    struct Beat {
        world::EntityId id = 0;
        BeatKind kind = BeatKind::start;
        float share = 1.0f; // a sparkle's: how many of a start's (the glow then)
        u32 seed = 0;
        i32 voice = -1;     // a start's: into look().voices (-1: none)
    };
    static constexpr usize k_most_beats = 256;
    // The beats since last taken (then forgotten).
    void take(std::vector<Beat>& beats);
    std::span<const Beat> beats() const { return m_beats; }
    u64 count() const { return m_count; } // pulses started, ever

    // One pulse's shares `age` seconds in (pure), with its whole `seconds` (Look::seconds):
    // the curves every pulse follows, stretched to its length.
    static Now shape(double age, double seconds);

    // The joints a swell moves, and each one's share of it: Character Creator's, and the
    // like on other rigs (a file with none of them swells nowhere).
    static std::span<const std::pair<std::string_view, float>> swell_joints();
    // `swell` (a share) as each joint's factor, for AnimationState::set_swell.
    static void swell_factors(float swell, std::vector<std::pair<std::string_view, float>>& out);

    // Those that have pulsed in this scene and run (k_max_pulsing at most; pulse refuses more):
    // their skin is drawn able to glow (their skin looks their own: SceneFrame::glow_wanted),
    // the rest share theirs. take_redraw: those whose cells must be built again since (they
    // began to glow, or stopped being able to: another scene or run).
    const std::set<world::EntityId>& glowing() const { return m_glowing; }
    std::vector<world::EntityId> take_redraw();

    // Those pulse_world has put a swell on (to let go of once their pulses end).
    std::set<world::EntityId> swelled;

    // Seconds between two sparkles' bursts, and until when (of the 3-second shape) they come.
    static constexpr double k_sparkle_every = 0.15;
    static constexpr double k_sparkle_until = 1.8;

private:
    struct Pulse {
        double age = 0.0;
        double seconds = 3.0;
        double next_sparkle = 0.0; // of the 3-second shape
        u32 seed = 0;
    };
    Look m_look;
    std::map<world::EntityId, std::vector<Pulse>> m_pulses;
    std::map<world::EntityId, Now> m_now;
    std::map<world::EntityId, double> m_flow;
    std::set<world::EntityId> m_glowing;
    std::vector<world::EntityId> m_redraw;
    std::vector<Beat> m_beats;
    u64 m_scene = 0;
    u64 m_run = 0;
    u64 m_count = 0;
    i32 m_last_voice = -1;
    void add_up();
    void beat(const Beat& b);
};

} // namespace giant::editor
