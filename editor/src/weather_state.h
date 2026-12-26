// The weather the viewport shows: the scene's (world::Weather), reached
// over a transition when a command asks for one, and the clouds carried
// along on its wind. View state: the scene holds only where the weather is
// going, so saving mid-transition saves the end of it.
#pragma once

#include "giant/core/math.h"
#include "giant/render/renderer.h"
#include "giant/world/scene.h"
#include "giant/world/weather.h"
#include "giant/world/wind.h"

#include <functional>
#include <optional>

namespace giant::editor {

class WeatherState {
public:
    // Once a frame, `seconds` after the last: follows the scene's weather
    // (blending when a transition was asked for) and moves the clouds.
    // `camera`: a change of cloud size scales the pattern about it (the
    // clouds overhead stay put).
    // `scene`: the scene's generation (a new one starts the ground again).
    void update(const std::optional<world::Weather>& target, double seconds, const DVec3& camera = {},
                u64 scene = 0);
    // The scene's weather (changed or not) is reached over `seconds` from
    // the next update (0: at once), from what shows then.
    void transition(double seconds);

    // What the view shows: the scene's weather (blended while a transition
    // runs), wandered by world::changing_weather when it changes on its
    // own, with the rain of a thunderstorm overhead (storm_rain) added.
    const std::optional<world::Weather>& shown() const { return m_shown; }
    // The same before the wander and a storm's rain (what a transition
    // starts from).
    const std::optional<world::Weather>& unchanged() const { return m_base; }
    // How hard a thunderstorm over the camera rains (0 to 1; shown's
    // precipitation is at least this).
    float storm_rain() const { return m_storm_rain; }
    // 1: not blending.
    double progress() const;
    // Seconds left of a blend under way (0: none).
    double remaining() const;
    DVec3 cloud_offset() const { return m_offset; }
    // Metres the wind has carried the thunderstorms (world::storm_cells): as
    // the clouds, but never rescaled with the clouds' size (the storms'
    // grid has a size of its own).
    DVec3 storm_offset() const { return m_storm_offset; }
    // The ground under the shown weather (wet, snow-covered): from the
    // scene's start values when weather first shows or the scene is
    // replaced, then wetted, dried, covered and thawed as time passes
    // (another weather goes on from the ground as it is).
    world::Ground ground() const { return m_ground; }
    // Whether the ground follows a weather yet (else the next update starts
    // it from the target's start values).
    bool ground_on() const { return m_ground_on; }
    // Puts the ground there now (set_weather given wetness or snow_cover).
    void set_ground(const world::Ground& ground);
    // Seconds the weather has been shown (what falls moves with it).
    double time() const { return m_time; }
    // Puts the weather's clock there (a changing weather's spells and the
    // storms' lives and lightning follow it), from the next update.
    void set_time(double seconds);
    // The wind near the ground under the shown weather (without one, the
    // default weather's light breeze), its gusts and clocks moved on:
    // what sways moves in it (FrameInput::wind).
    WindState wind() const { return m_wind.state(); }

private:
    std::optional<world::Weather> m_target; // the scene's, as last seen
    std::optional<world::Weather> m_shown;
    std::optional<world::Weather> m_base; // m_shown before the wander and a storm's rain
    float m_storm_rain = 0.0f;
    std::optional<world::Weather> m_from;
    double m_pending = 0.0; // seconds the next change takes
    bool m_requested = false; // transition() called since the last update
    double m_duration = 0.0;
    double m_elapsed = 0.0;
    DVec3 m_offset{};
    DVec3 m_storm_offset{};
    double m_tile = 0.0; // the cloud tile m_offset was last used with (0: none)
    world::Ground m_ground;
    world::Ground m_ground_from; // where it stood m_ground_since seconds ago: worked out from there each frame
    double m_ground_since = 0.0;
    bool m_ground_on = false; // m_ground follows a weather (else it starts at the next update)
    u64 m_scene = 0;          // the scene generation last seen
    double m_time = 0.0;
    WindClock m_wind;
};

// Metres the cloud pattern repeats over.
double cloud_tile_metres(const world::Weather& weather);

// The snow the camera's picture is of, for `weather_lighting`'s lift: the ground's cover, less
// under a roof (`shelter` 0 open to 1 covered: a room is no snowfield), none where snow is not
// drawn (`drawn`: RenderSettings::wet_surfaces). Bad numbers: none.
float snow_in_view(float snow_cover, float shelter, bool drawn);

// The renderer's lighting for a scene: its own, or under its weather (the
// sun through the air, the sky's light greyed by clouds). `daylight`: the
// sky's light against the day's (a clock's, ClockLight); none: by the sun.
// (`snow_cover`: the ground's, which holds the picture lighter by day.)
render::Lighting weather_lighting(const world::Lighting& lighting, const std::optional<world::Weather>& weather,
                                  std::optional<float> daylight = std::nullopt, float snow_cover = 0.0f);
// The renderer's sky for a weather (off without one), with what falls
// and the ground (`ground`, `time`: WeatherState's).
render::Sky weather_sky(const world::Lighting& lighting, const std::optional<world::Weather>& weather,
                        const DVec3& cloud_offset, const world::Ground& ground = {}, double time = 0.0);
// The thunderstorms nearest `camera` under the weather (world::storm_cells,
// at the weather's clock `time`) into the sky's list.
// The light a lightning flash at its brightest and nearest gives the land
// (render::Lighting::flash), as Lighting::sky_light is measured: a tenth and a
// bit of an overcast noon's sky (0.5), which by day is a flicker and by night,
// with the eye wide open, lights the whole land (the renderer caps what shows).
inline constexpr float k_lightning_land = 0.06f;
// The grounded strike that lights the land at `camera` most is the sky's bolt
// (world::strike_channel; its foot set on `ground`(x, z) where that is given and
// finite: the land's height there). Returns
// world::lightning_on_land round the camera (0 to 1; times
// k_lightning_land into Lighting::flash). With `limit`, the strikes go through it first
// (`seconds` since the last call): the clouds' flashes, the bolt and the land's flash
// are then safe to look at (world::LightningLimit).
float weather_storms(render::Sky& sky, const std::optional<world::Weather>& weather, const DVec3& storm_offset,
                     const DVec3& camera, double time, const std::function<double(double, double)>& ground = {},
                     world::LightningLimit* limit = nullptr, double seconds = 0.0);

} // namespace giant::editor
