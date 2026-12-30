// Weather (the type is in scene.h): named presets, blending one weather
// into another, checks, and the light it gives the scene: the sun through
// the air (redder and dimmer low in the sky and in haze) and the sky's
// light, greyer and softer as clouds cover it. The renderer draws the sky,
// the clouds, their shadows and the fog from the same values.
#pragma once

#include "giant/core/math.h"
#include "giant/world/scene.h"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <array>
#include <span>
#include <string>
#include <string_view>

namespace giant::world {

// clear, fair, cloudy, overcast, rain, storm, thunderheads, snow, blizzard, arctic, fog, sandstorm; none
// for another name.
std::optional<Weather> weather_preset(std::string_view name);
std::span<const std::string_view> weather_preset_names();

// `a` at t = 0, `b` at 1, each value in between (the wind's direction
// turns the short way round).
Weather blend(const Weather& a, const Weather& b, float t);

// Why it cannot be used (a value out of range), or none.
std::optional<std::string> check_weather(const Weather& w);

// Where the wind blows the clouds, metres a second (x east, z south).
Vec3 wind_velocity(const Weather& w);

// The light the sun and sky give under a weather.
struct WeatherLight {
    Vec3 sun_light;    // the sun's colour times intensity, through the air
    Vec3 sky_light;    // ambient from above
    Vec3 ground_light; // ambient from below
    // Stops the picture is held darker by day under thick cloud (0 under a
    // clear sky, about 0.4 under an overcast, 1 under a storm): the eye
    // settles to a dull day's light but still reads it as dull, where auto
    // exposure alone would lift a storm at noon to a sunny day's brightness.
    // Under 0 (to -k_snow_lift) over snow by day: held lighter, as a camera is
    // set a stop or two over its meter in snow, or the meter brings the snow
    // down to mid grey.
    float gloom = 0.0f;
    float aurora = 0.0f; // 0 to 1: the northern lights' share of sky_light
};
// The sun's colour above the air for a scene whose `sun_color` is the
// sun's on the ground on a clear day (60 degrees up, clean air): what the
// air takes out on the way down put back, so a high sun through clear air
// lights the ground with the scene's own colour and a low one reddens from
// there. The moon's (Lighting::moon) is returned as it is. (The scene's colour sent through the air as it was came out cream
// at noon: reddened twice. Clouds were cream, the sky by the sun dull.)
Vec3 sun_above_air(const Lighting& l);
// `daylight`: the sky's light against the day's (clock.h's ambient_scale,
// with a clock); none: from the sun's elevation (dusk down to a night floor).
// How much of the sun's light reaches the ground by its elevation: all of
// it from the horizon up, fading to none 2 degrees under (no jump as it
// sets).
float sun_share(float elevation_degrees);
// How much of the sun still lights the air overhead (the sky's sun above
// the air, render's Sky::sun_top): the ground is long in the earth's
// shadow when the air above is not (the dusk's glow: the sky's own model
// darkens it as the shadow climbs). Under the horizon more than all of it,
// 1.41 times for each degree: the night here is far lighter against the
// day than a real one (the stars' light a 250th of the day's, clock.h),
// so the dusk's glow, drawn at its true brightness, was under the night's
// own by 4 degrees down, an hour early. Raised so, it falls from the
// horizon's to the night's over the 9 degrees the sky's light takes
// (clock.h's k_dusk_ends) and less steeply than the real one, never
// growing. Fading to none over the last 4 degrees to 10 under, where the
// night's light takes over (clock.h's k_moon_leads_below).
float twilight_share(float elevation_degrees);
inline constexpr float k_twilight_ends = -10.0f; // degrees: none of it from here (clock.cpp holds the moon's hand-over to it)

// Stops the picture is held lighter over ground all under snow by day: under a clear sky, and at most
// (a shut deck: snow and sky are one brightness there, and a meter has it all mid grey).
inline constexpr float k_snow_lift_clear = 1.4f;
inline constexpr float k_snow_lift = 1.8f;
// (`snow_cover`: the ground's, 0 to 1, as weather_ground keeps it. `height`: metres over the weather's
// ground level: up there the dust is below. `stars_out`: clock.h's, 0 without a clock: how far the
// northern lights are, whose light on the land comes with them.)
WeatherLight weather_light(const Lighting& lighting, const Weather& weather,
                           std::optional<float> daylight = std::nullopt, float snow_cover = 0.0f, float height = 0.0f,
                           float stars_out = 0.0f);

// What falls: rain and snow, each 0 to 1 (together the precipitation),
// split by temperature (all snow at -1 degrees and below, all rain at 2
// and above, sleet between).
// (By the air as it is felt: air_temperature.)
struct Falling {
    float rain = 0.0f;
    float snow = 0.0f;
};
Falling falling(const Weather& w);

// How what falls hides what is far, as fog: rain (a downpour about 1.2 km
// of sight, grey with distance) and falling snow (heavy snow
// about 1.5 km of sight, a blizzard's gale under 200 m), filling the air
// up to the clouds, and dry snow blown off the ground (`snow_cover` 0 to 1,
// below 0 degrees) when the wind passes 7 m/s, low over it (halving every
// 60 m). Falloff: the one that keeps the parts' total depth straight up.
struct SnowHaze {
    float density = 0.0f; // optical depth a metre at height 0
    float falloff = 0.0f; // per metre up (its height to halve: ln 2 / falloff)
    float blown = 0.0f;   // 0 to 1: how much lying snow the wind lifts (the renderer's drifting streaks)
    // Its parts at height 0 (they add up to `density`): what falls from the clouds, and the drift off
    // the ground with its own falloff.
    float snow = 0.0f;
    float rain = 0.0f;
    float drift = 0.0f;
    float drift_falloff = 0.0f;
};
SnowHaze snow_haze(const Weather& w, float snow_cover);

// Dust and sand in the air (Weather::dust) as fog, densest at the ground, halving every k_dust_half
// metres: a density a metre (0.026 at 1: sight about 115 m), less in rain.
inline constexpr float k_dust_half = 350.0f;
float dust_density(const Weather& w);
// How much of the sun's light comes straight through it, by its height, `height` metres over the
// ground level (the rest is the dusty air's glow).
float dust_sun_share(const Weather& w, float sun_elevation_degrees, float height = 0.0f);

// The ground under the weather: how wet it is and how much snow lies, 0 to 1.
struct Ground {
    float wetness = 0.0f;
    float snow_cover = 0.0f;
    float ice = 0.0f; // still water frozen over: 0 open, 1 all of it
    float sea_ice = 0.0f; // the sea's: 0 open, floes between, 1 closed
    // What the weather has done to what stands out in it, for grime to follow (glass first): how
    // much rain has rinsed off its dust and grease (whole after about 10 minutes of hard rain; the
    // dust settles again over about two dry days), the water spots its drops leave as they dry
    // (laid as a wet surface dries in the open, rinsed off by the next rain, gone in about a week),
    // and frost (below 0 degrees: about 10 minutes at -5, melting in about a minute at 10).
    float rinsed = 0.0f;
    float spotted = 0.0f;
    float frost = 0.0f;
    bool operator==(const Ground&) const = default;
};
// `seconds` later (any step size gives about the same result): rain wets
// it in about 2.5 minutes of hard rain (a quarter of that lays the surface's
// film: under a minute; steady rain about twice as long) and it dries in
// about 40 (faster when warm and windy, slower under cloud); snow covers it
// in about 8 minutes of heavy snow and melts
// above 0 degrees (in about 10 minutes at 10), wetting it as it goes;
// still water freezes over below 0 (in about an hour at -10, ten at -1)
// and thaws above it (in about two hours at 10).
// The sea freezes from -1.8 degrees, a third as fast (in about four hours at -10), and thaws three times
// slower; wind keeps leads open in it (sea_ice_most).
Ground weather_ground(Ground ground, const Weather& w, double seconds);
// The most of the sea this wind lets close (0.6 to 1): it breaks up what is more.
float sea_ice_most(const Weather& w);

// The air's temperature with Weather::extreme_cold in it (degrees; a bad number: 10): the weather's own, or
// k_extreme_cold where that is warmer and the deep freeze is wholly on.
inline constexpr float k_extreme_cold = -35.0f;
float air_temperature(const Weather& w);
// Sea smoke, 0 to 1: the fog that stands off open water under air far colder than it (none above -8
// degrees, all of it from -25; a gale tears it thin).
float sea_smoke(const Weather& w);
// The share of the wind (its speed) that gets to raise waves on a sea this much frozen: 1 open, 0 closed.
float open_sea(float sea_ice);

// The fraction of sunlight that crosses the clear air at this elevation
// (degrees), per colour (red passes most), with `haze` 0 to 10.
Vec3 air_transmittance(float sun_elevation_degrees, float haze);

// A thunderstorm (Weather::storms): a tower of cloud from `base` to `top`
// with an anvil spread out at its top, rain falling under it, and
// lightning in it. They stand on a grid of k_storm_square squares in the
// clouds' frame (so the wind carries them as it does the clouds), at most
// one to a square, each living about k_storm_life seconds: building up,
// raining out, gone; another may build where it was.
struct StormCell {
    double x = 0.0; // world metres: the middle of its foot
    double z = 0.0;
    float radius = 3000.0f; // metres: the tower's core
    float base = 1200.0f;   // metres above 0 (Weather::ground_level's ground, and so on)
    float top = 11000.0f;   // metres above 0: the anvil's top
    float anvil = 9000.0f;  // metres: the anvil's reach from the middle
    float strength = 1.0f;  // 0 to 1 over its life: how dense it is, how hard it rains and flashes
    float flash = 0.0f;     // 0 to 1: lightning in it at this moment
    Vec3 flash_at{};        // metres from its foot's middle: where that strike is (x, height above 0, z)
    // That strike's own number (0: none now), the same all through it and no other's: what hears
    // it (the thunder, late by its distance) or answers it knows a new one by this.
    std::uint64_t strike = 0;
    // Whether that strike comes down to the ground under `flash_at` (one in four: the rest stay
    // in the cloud). Its thunder is then heard from the whole channel, the foot nearest.
    bool to_ground = false;
    float ground = 0.0f; // metres above 0: the level it stands on (Weather::ground_level's)
    // The newest strike lit that came down to the ground, whatever came after it in the cloud:
    // its light now (0: none), its number and its place as `flash_at`'s. What draws the bolt
    // goes by these (a later flash in the cloud neither hides nor relights it).
    float ground_flash = 0.0f;
    std::uint64_t ground_strike = 0;
    Vec3 ground_at{};
};
// The channel of the strike come down to the ground (StormCell::ground_strike): from
// just inside the cloud's base over `ground_at` to the ground, its foot up to a
// fifth of its height aside each way (by the strike's own number: the same all through
// it). What draws the bolt and what hears its thunder both take it from here.
// `foot.y` is the cell's level; the caller may set it on the land found there.
struct StrikeChannel {
    DVec3 top{};
    DVec3 foot{};
};
StrikeChannel strike_channel(const StormCell& c);
// The nearest point of the channel to `p`.
DVec3 nearest_on(const StrikeChannel& ch, const DVec3& p);
// The nearest point to `p` of a grounded strike's whole path: its channel and, in the cloud,
// from the channel's top up to where the strike is (what its thunder is heard from).
DVec3 nearest_of_strike(const StormCell& c, const DVec3& p);

// The light lightning gives the land round (x, z), 0 and up (1: a bolt down
// within a couple of kilometres at its brightest): the brightest of `cells`
// there, a strike kept in its cloud a quarter of one come down, less by the
// fourth power of its distance past 4 km (none to speak of by 12).
float lightning_on_land(std::span<const StormCell> cells, double x, double z);

// Keeps lightning safe to look at, whatever the storms do: of the strikes that
// begin, at most k_lightning_onsets in any second are shown; one past that is
// not shown at all (its cell's flash 0 while it is the newest there). A strike
// shown only fades: its later pulses, which would be flashes of their own, are
// levelled to what it has fallen to, and one gone for a frame (another strike
// took its cell, the clock was put back) stays out. So the clouds' glow, the bolt and the land's
// flash (all from the cells' `flash` and `ground_flash`) brighten at most that
// often, however many storms there are.
inline constexpr int k_lightning_onsets = 2;
class LightningLimit {
public:
    // The cells' `flash` and `ground_flash` changed to what may be shown. `seconds`: since
    // the last call. Call once a frame with the cells listed (storm_cells).
    void step(std::span<StormCell> cells, double seconds);
    void reset() { *this = {}; }
    std::uint32_t held_back() const { return m_held; } // strikes not shown, so far
    // The one bolt to draw of the grounded strikes lit now (`lit`: their numbers after `step`,
    // the one to take first first; 0: none): the one drawn stays the one until it is out, and
    // one not taken the frame it came is never drawn (drawn late, it would be a flash of its
    // own with no leave).
    std::uint64_t bolt(std::span<const std::uint64_t> lit);

private:
    struct Seen {
        std::uint64_t strike = 0;
        bool shown = false;
        float flash = 1.0f;  // the lowest its light has been (it never rises again)
        float ground = 1.0f; // the same of its bolt's
        std::uint64_t in_cloud = 0;  // the frame it was last its cell's light (0: never)
        std::uint64_t on_ground = 0; // the frame it was last its cell's bolt
        bool passed = false;         // lit on the ground while another bolt was drawn
    };
    Seen& seen(std::uint64_t strike);
    std::array<Seen, 32> m_seen{};
    std::uint64_t m_frame = 0;
    std::uint64_t m_bolt = 0;
    std::uint32_t m_held = 0;
    double m_clock = 0.0;
    double m_onsets[k_lightning_onsets] = {-1e9, -1e9};
};
inline constexpr double k_storm_square = 24000.0; // metres
inline constexpr double k_storm_reach = 120000.0; // metres: none farther than this is listed
inline constexpr double k_storm_life = 5400.0;    // seconds
inline constexpr std::size_t k_storm_cells = 12;  // the renderer draws this many at most
// The storms under `w` (none at storms 0) nearest the point (x, z), nearest
// first, at most out.size() of them (and of the 32 nearest found): their
// number. When more stand within reach than are listed, the farthest listed
// fade out (strength) before the next one in, so none pops in or out. `cloud_offset`: metres
// the wind has carried the clouds (the editor's WeatherState); `seconds`:
// the weather's clock (their lives and their lightning).
std::size_t storm_cells(const Weather& w, double x, double z, const DVec3& cloud_offset, double seconds,
                        std::span<StormCell> out);

// Weather that changes on its own (Weather::changes above 0): `seconds`
// into the weather's clock, the weather `w` has wandered to. Spells of
// k_spell seconds follow one another on a ladder from clear through fair,
// cloudy, overcast and rain to a storm, each turning into the next all
// through it (clear to overcast takes the best part of an hour or more),
// with a slower swing over four spells; `w` is where the ladder is centred
// (its own character is kept: a cold weather's rain is snow), and the swings
// reach 4 x changes levels wetter and 2 x changes drier (at 1: fair to a
// storm, or to clear). The same clock gives the
// same weather. `w` itself where changes is 0.
Weather changing_weather(const Weather& w, double seconds);
inline constexpr double k_spell = 7200.0; // seconds
// Where a weather stands on that ladder: 0 clear, 1 fair, 2 cloudy, 3
// overcast, 4 rain, 5 storm (fractions between).
float weather_level(const Weather& w);

// How hard it rains (0 to 1, as precipitation) at (x, z) under the
// thunderstorms of `w` (storm_cells' arguments): a storm's full strength
// under the middle of its core, none outside it.
float storm_rain(const Weather& w, double x, double z, const DVec3& cloud_offset, double seconds);

} // namespace giant::world
