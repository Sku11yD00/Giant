// Smoke and dust that fill rooms (sim::Smoke), by themselves: an explosion leaves smoke that fills
// the room it went off in and pours out of the hole it made; what comes down in pieces raises dust
// that rolls along the street and into open doors; what breaks opens the way for both. Moved by
// the weather's wind where the sky is over it, drawn as soft puffs, fewer and bigger the farther.
// Only while simulating: stopping clears it.
#pragma once

#include "giant/core/math.h"
#include "giant/core/types.h"
#include "giant/sim/smoke.h"
#include "giant/world/scene.h"

#include <span>
#include <string_view>
#include <vector>

namespace giant::editor {

struct EditorState;

class SmokeState {
public:
    enum class Kind : u32 { smoke, dust };
    static constexpr float k_most = world::k_max_destruction_times;            // Settings::amount
    static constexpr float k_most_volume = 1.0e8f;   // cubic metres of one
    static constexpr float k_most_seconds = 3600.0f;
    static constexpr usize k_places = 24;            // a frame's breaking told as so many places at most
    static constexpr double k_reach = 1500.0;        // metres: farther none is drawn
    struct Settings {
        float amount = 1.0f; // times what blasts and breaking give (0: none)
        bool operator==(const Settings&) const = default;
    };
    Settings settings;

    // Cubic metres' worth at a point, at once or over `seconds`; put beside what is solid there. Joins
    // one of its kind that is already there (at once only). Zero: bad numbers, or not simulating.
    sim::SmokeId puff(const EditorState& state, Kind kind, const DVec3& at, float volume, float seconds = 0.0f);
    // Smoke given off on and on (a fire's): `volume_a_second` for so many seconds more, moved to `at`; its
    // cloud, another begun if that one is gone (0: none could be).
    sim::SmokeId feed(const EditorState& state, sim::SmokeId id, const DVec3& at, float volume_a_second, float seconds);
    // What an explosion leaves (Explosives::explode).
    void blast(const EditorState& state, const DVec3& at, float kilograms, float radius);
    // Each frame, before the break effects take what broke, after the effects' update.
    void update(EditorState& state, double seconds, const Vec3& wind);
    // The same with nothing drawn, in the last frame's wind (time moved on at once: step_physics).
    void step(const EditorState& state, double seconds);
    // None left (another run or scene does it by itself).
    void clear() { m_smoke.clear(); }

    const sim::Smoke& smoke() const { return m_smoke; }
    u32 drawn() const { return m_drawn; } // puffs, the last frame

private:
    void notice(const EditorState& state);
    void broke(EditorState& state);
    void draw(EditorState& state, double seconds, const Vec3& wind);

    sim::Smoke m_smoke;
    struct Place {
        DVec3 at{};
        double reach = 0.0;
        float dust = 0.0f;
    };
    std::vector<Place> m_places; // scratch
    u64 m_run = 0; // PhysicsState::runs, Scene::identity as they were
    u64 m_scene = 0;
    Vec3 m_wind{};
    u32 m_frame = 0;
    u32 m_drawn = 0;
};

} // namespace giant::editor
