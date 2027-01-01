// The weather on the camera's lens (Scene::weather_on_lens; set_weather_lens):
// how wet it is with rain and how far frost has grown over it, a step a
// frame; the picture's last pass draws it (render/shaders/lens.slang).
//
// Rain wets it in a few seconds, the more the camera looks into it (up, into
// the wind); under a roof, or once the rain stops, it dries in about half a
// minute. Coming up out of water it is soaked. Below freezing, frost comes in
// from the edges over a minute or two, further in a blizzard; it melts when
// brought in or as it warms. After a cut to another place the lens is
// as it would be there within a second (what shelters it is known a few frames
// late). A photo has the lens as it was when photo mode began.
#pragma once

#include "giant/core/math.h"
#include "giant/world/weather.h"

#include <optional>

namespace giant::editor {

class WeatherLens {
public:
    static constexpr double k_cut = 6.0; // metres in one frame, over k_fastest: a cut, not a move
    static constexpr double k_fastest = 150.0; // metres a second
    static constexpr double k_round = 3600.0; // the drops' clocks start again (lens.slang's k_lens_round)

    struct Camera {
        DVec3 position;
        Vec3 forward{0.0f, 0.0f, -1.0f};
        float roof = 0.0f;        // how much of one it is under, 0 to 1
        bool under_water = false;
    };

    // `amount`: Scene::weather_on_lens (0: nothing is kept). `shown`: the
    // weather at the camera (none: a dry day). `seconds` of the game's clock.
    void update(float amount, const std::optional<world::Weather>& shown, const Vec3& wind, const Camera& camera, double seconds);

    // As FrameInput takes them: 0 to 1, times the amount.
    float wet() const { return m_wet_shown; }
    float frost() const { return m_frost_shown; }
    double clock() const { return m_clock; }     // seconds within k_round
    double run_clock() const { return m_run; }   // the drops' that run down: still when looking straight up or down

private:
    float m_wet = 0.0f, m_frost = 0.0f;
    float m_wet_shown = 0.0f, m_frost_shown = 0.0f;
    double m_clock = 0.0, m_run = 0.0;
    std::optional<DVec3> m_was; // where the camera was
    double m_settling = 0.0;    // seconds left of the quick way to how it is after a cut
};

} // namespace giant::editor
