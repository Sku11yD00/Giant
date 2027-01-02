// How wet each animated character is, for the renderer (Renderer::soak, set_wetness): every point
// of its skin, hair and clothes keeps when water last reached it, so the waterline stays where it
// ran however the body moves after; and one amount each for what falls on all of it: rain that
// soaks in while it stands in the open and stays as it goes indoors, snow that settles and melts,
// frost on what is wet in the cold. People, the giantess (any size), ones moved by an animation
// alone and the player's own body alike: whatever AnimationState draws. WetThings keeps the loose
// bodies, and who drips.
#pragma once

#include "animation_state.h"

#include "giant/render/renderer.h"
#include "giant/world/weather.h"

#include <functional>
#include <optional>
#include <unordered_map>
#include <vector>

namespace giant::editor {

class WetCharacters {
public:
    // The water's surface at (x, z) that reaches a body standing with its middle at height `y` there; none: dry.
    using Surface = std::function<std::optional<double>(double x, double y, double z)>;
    // What falls at a place (rain and snow, 0 to 1), the air's temperature (degrees), and how wet the ground is.
    struct Sky {
        float rain = 0.0f;
        float snow = 0.0f;
        float temperature = 10.0f;
        float wetness = 0.0f;
    };
    using SkyAt = std::function<Sky(const DVec3& at)>;
    // Whether something is over a point (a roof).
    using Sheltered = std::function<bool(const DVec3& over)>;

    static constexpr double k_soak_seconds = 40.0;  // a downpour's, to soak it through
    static constexpr double k_snow_seconds = 150.0; // thick snowfall's, to lie on it
    static constexpr double k_melt_seconds = 90.0;  // just over freezing (or indoors)
    static constexpr double k_freeze_seconds = 120.0;
    static constexpr double k_look_seconds = 0.5;   // between looks for a roof over each
    static constexpr u32 k_soaks_a_frame = 48;      // marked at most (the longest waiting first)
    static constexpr u64 k_soak_vertices = 2'000'000; // and no more once as many vertices are (one is always marked)

    struct Wet {
        // Up to where the water came, over where it stands at its own size (metres of it), and the
        // seconds since (kept to lay it again on a new copy, and by a save).
        float line = 0.0f;
        float since = 0.0f;
        bool in_water = false;
        float rain = 0.0f;
        float rain_since = 0.0f;
        float snow = 0.0f;
        float frost = 0.0f;
        bool operator==(const Wet&) const = default;
        bool dry(float dry_seconds) const;
    };

    // Each frame, after the characters are posed: `seconds` of play (0: paused, nothing dries).
    // `renderer` may be null (no marks made).
    void update(const AnimationState& animation, render::Renderer* renderer, double seconds, float dry_seconds, const Surface& surface,
                const SkyAt& sky, const Sheltered& sheltered);
    void clear(); // all dry (their marks go at the next update)

    // Whether the character has a wetness of its own (so no wet decal is laid round it).
    bool has(world::EntityId id) const;
    const Wet* find(world::EntityId id) const;
    // By entity, sorted: those not dry.
    std::vector<std::pair<world::EntityId, Wet>> all(float dry_seconds) const;
    // Puts one there (a command's, a save's): laid on it when it is next drawn.
    void set(world::EntityId id, const Wet& wet);
    usize size() const { return m_characters.size(); }
    u32 soaks() const { return m_soaks; } // marked by the last update

private:
    struct Kept {
        Wet wet;
        render::MeshId copy = render::k_no_mesh; // the copy its marks are on
        u64 drawn = 0;                           // the update it was last drawn in
        double wait = 0.0;                       // until it is next marked
        double look = 0.0;                       // until the next look for a roof
        bool under_roof = false;
        bool wiped = false; // its marks are to go first
        bool met = false; // has been drawn (the first time: as the weather already made it)
    };
    void fall_on(Kept& k, const Sky& sky, double seconds, float dry_seconds) const;

    std::unordered_map<world::EntityId, Kept> m_characters;
    double m_clock = 0.0;
    u64 m_updates = 0;
    bool m_wipe = false; // those met next may have marks of before clear()
    u32 m_soaks = 0;
    struct Due {
        world::EntityId id;
        double wait;
    };
    std::vector<Due> m_due; // (kept)
};

} // namespace giant::editor
