// The weather the viewport shows: the scene's (world::Weather), reached
// over a transition when a command asks for one, and the clouds carried
// along on its wind. View state: the scene holds only where the weather is
// going, so saving mid-transition saves the end of it.
#pragma once

#include "giant/core/math.h"
#include "giant/render/renderer.h"
#include "giant/world/scene.h"
#include "giant/world/weather.h"
#include "giant/world/weather_zone.h"
#include "giant/world/wind.h"

#include <functional>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace giant::editor {

class WeatherState {
public:
    // Once a frame, `seconds` after the last: follows the scene's weather
    // (blending when a transition was asked for) and moves the clouds.
    // `camera`: a change of cloud size scales the pattern about it (the
    // clouds overhead stay put).
    // `scene`: the scene's generation (a new one starts the ground again).
    // `zones`: the scene's weather zones: the camera's weather and ground have
    // those it stands in laid over them (none without a weather). `zones_on` false: the
    // scene's weather everywhere; the zones are followed (their ground goes on) but none is there.
    void update(const std::optional<world::Weather>& target, double seconds, const DVec3& camera = {},
                u64 scene = 0, std::span<const world::WeatherZone> zones = {}, bool zones_on = true);
    // The scene's weather (changed or not) is reached over `seconds` from
    // the next update (0: at once), from what shows then.
    void transition(double seconds);

    // The zone of that name (made, changed or not) is reached over `seconds`
    // from the next update, from what shows then: its weather and strength, and
    // its place and size (it travels there). A new one comes up from nothing.
    void transition_zone(std::string name, double seconds);
    // The zones all come up or go (update's `zones_on`, changed or not) over `seconds` from the next update.
    void transition_zones_on(double seconds);
    // How much of its strength each zone has now: 1 with the zones on, 0 with the scene's weather
    // everywhere; between them it rises as a cube, or thick weather is all there in the first moments
    // of a change and gone in the last (a 400 m curtain of rain hides as much at 0.1 as at 1).
    float zones_share() const { return m_zones_share * m_zones_share * m_zones_share; }
    // Seconds left of that change (0: none).
    double zones_on_remaining() const { return m_zones_on_left; }
    // The zone of that name is made anew: whatever one of that name was (removed since the
    // last update, or before) is forgotten. (One brought back by an undo has its ground again.)
    void new_zone(const world::WeatherZone& zone);
    // The zone of that name goes on under another (`renamed`: the scene's, with it), as it is: its ground, a change under way.
    void rename_zone(const std::string& from, const world::WeatherZone& renamed);
    // Some of a zone's ground set from now on, the rest as it is (also of one made since the last update).
    void change_zone_ground(const std::string& name, std::optional<float> wetness, std::optional<float> snow_cover, std::optional<float> ice);
    // A loaded game's: the ground of its zones that the scene has not (an undo may bring them back).
    void keep_gone_zones(std::span<const std::pair<std::string, world::Ground>> grounds, std::span<const world::WeatherZone> zones);
    // Seconds left of a zone's change under way (0: none).
    double zone_remaining(const std::string& name) const;

    // A weather zone as it stands now: `zone` on its way over a transition (its strength 0 when
    // off, and before zones_share), the ground under it, how much of it the camera has.
    struct Zone {
        world::WeatherZone zone;
        world::Ground ground;
        float here = 0.0f;
        // How much of its fog and what falls is drawn from afar, besides its strength: less than 1
        // only while it comes up from nothing or goes (its curtains thicker than all else in it).
        float seen = 1.0f;
    };
    // The scene's, in its order.
    std::span<const Zone> zones() const { return m_zones; }

    // What the view shows: the scene's weather (blended while a transition
    // runs), wandered by world::changing_weather when it changes on its
    // own, with the weather zones the camera is in laid over it and the rain
    // of a thunderstorm overhead (storm_rain) added.
    const std::optional<world::Weather>& shown() const { return m_shown; }
    // The same before the wander, the zones and a storm's rain (what a
    // transition starts from).
    const std::optional<world::Weather>& unchanged() const { return m_base; }
    // What shows outside every zone (shown() with none).
    const std::optional<world::Weather>& outside() const { return m_outside; }
    // How hard a thunderstorm over the camera rains (0 to 1; shown's
    // precipitation is at least this).
    float storm_rain() const { return m_storm_rain; }
    // What falls at another place than the camera's, by the weather, zones and storms there, and the
    // air's temperature (none shown: nothing, 10 degrees).
    struct FallingAt {
        world::Falling falling;
        float temperature = 10.0f;
    };
    FallingAt falling_at(double x, double z) const;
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
    // (another weather goes on from the ground as it is). Where the camera
    // is: each weather zone's ground is its own, under its own weather
    // wherever the camera is, so a valley is found snowed in.
    world::Ground ground() const { return m_ground_here; }
    // The same at another place.
    world::Ground ground_at(double x, double z) const;
    // The ground outside every zone (what the scene's weather makes of it).
    world::Ground scene_ground() const { return m_ground; }
    // Whether the ground follows a weather yet (else the next update starts
    // it from the target's start values).
    bool ground_on() const { return m_ground_on; }
    // Puts the ground outside the zones there now (set_weather given wetness or snow_cover).
    void set_ground(const world::Ground& ground);
    // The same for a zone's (kept for one not seen yet until the next update shows it).
    void set_zone_ground(const std::string& name, const world::Ground& ground);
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
    std::optional<world::Weather> m_outside;
    std::optional<world::Weather> m_dry; // m_outside before a storm over the camera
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
    world::Ground m_ground;      // outside the zones
    world::Ground m_ground_here; // where the camera is
    world::Ground m_ground_from; // where it stood m_ground_since seconds ago: worked out from there each frame
    double m_ground_since = 0.0;
    bool m_ground_on = false; // m_ground follows a weather (else it starts at the next update)
    u64 m_scene = 0;          // the scene generation last seen
    double m_time = 0.0;
    WindClock m_wind;

    // How each of m_zones gets to the scene's zone (the same order).
    struct Track {
        world::WeatherZone target; // the scene's, as last seen
        world::WeatherZone from;
        float from_seen = 1.0f; // the square root of Zone::seen there
        double duration = 0.0; // 0: there
        double elapsed = 0.0;
        bool made = false; // this update
    };
    float m_zones_share = 1.0f;           // evenly in time (zones_share its cube)
    double m_zones_on_left = 0.0;         // seconds until the share is there
    std::optional<double> m_zones_on_asked; // transition_zones_on's, since the last update
    bool m_zones_on = true;               // as last seen
    std::vector<Zone> m_zones;
    std::vector<Track> m_tracks;
    std::vector<std::pair<std::string, double>> m_zone_seconds;       // transition_zone's, since the last update
    std::vector<std::pair<std::string, world::Ground>> m_zone_ground; // set_zone_ground's for zones not seen yet
    void follow_zones(std::span<const world::WeatherZone> zones, double seconds, bool restart);
    void lay_ground();
    struct Gone {
        std::string name;
        std::optional<DVec3> at; // where it was (two of one name stand apart; a saved one's place is not known)
        world::Ground ground;
        bool is(const world::WeatherZone& z) const { return name == z.name && (!at || (at->x == z.x && at->z == z.z)); }
    };
    std::vector<Gone> m_zones_gone; // the ground of zones taken away (the last k_max_weather_zones)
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
// (`snow_cover`: the ground's, which holds the picture lighter by day; `stars_out`: ClockLight's.)
render::Lighting weather_lighting(const world::Lighting& lighting, const std::optional<world::Weather>& weather,
                                  std::optional<float> daylight = std::nullopt, float snow_cover = 0.0f, float height = 0.0f,
                                  float stars_out = 0.0f);
// The renderer's sky for a weather (off without one), with what falls
// and the ground (`ground`, `time`: WeatherState's).
render::Sky weather_sky(const world::Lighting& lighting, const std::optional<world::Weather>& weather,
                        const DVec3& cloud_offset, const world::Ground& ground = {}, double time = 0.0);
// The weather zones into the sky's list, so they are seen from outside and out of: the
// nearest render::k_max_sky_zones to `camera` with any strength, in their order.
void weather_sky_zones(render::Sky& sky, const WeatherState& weather, const DVec3& camera);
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
