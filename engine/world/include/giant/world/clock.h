// The time of day: where the sun, the moon and the stars are over a
// scene, and the light they give. A scene's Clock, when on, places the sun
// by the date, the hour and the latitude (instead of Lighting's angles);
// at night the moon (lit by its phase) takes the sun's place as the light
// that casts shadows, and the stars turn overhead.
//
// The sky is worked out from a simple model, good to about a degree: the
// sun on a circular orbit (the equinox on day 80), the moon on the
// ecliptic at its phase's angle from the sun (new on day 1, twelve times
// a year: every 30.4 days), local solar time (no time zones or equation of time).
//
// Directions are the world's: +X east, -Z north, +Y up, then turned by the
// clock's north_degrees (the compass heading the world's -Z points to).
#pragma once

#include "giant/core/math.h"
#include "giant/core/types.h"
#include "giant/world/scene.h"

#include <array>
#include <optional>
#include <string>

namespace giant::world {

// How bright the moon's light is, full, against the sun's (the auto
// exposure brings a moonlit night up, as far as its limit lets it: render's
// RenderSettings::exposure_max; the ratio keeps its shadows and
// colours readable), and the stars' and night air's own glow against the
// day sky's light.
inline constexpr float k_moon_light = 0.025f;
inline constexpr float k_star_light = 0.004f;
// The sun's elevation (degrees) at which its share of the sky's light is
// down to as much as the stars' (it falls by an even ratio a degree from
// the horizon, and on below this): where the renderer's sky starts to go
// over to this light from its own (sky_common.slang's sky_night), which
// by then has fallen about as far. (A real dusk is light enough to see by
// until the sun is 6 degrees under and glows along the horizon until 12 or
// more. At 3 here, night fell a quarter of an hour after sunset: seen
// beside photographs and videos of dusk, 2026-12-29.)
inline constexpr float k_dusk_ends = -9.0f;
// The moon's month in this model: twelve to the 365-day year (the real
// 29.53 days would make its phase jump where the year wraps).
inline constexpr float k_lunar_month_days = 365.0f / 12.0f;
// The sun's elevation (degrees) under which the moon is the light.
inline constexpr float k_moon_leads_below = -10.0f;

// Where the sun and moon are now, and the sky's turn.
struct SkyBodies {
    Vec3 sun{0.0f, 1.0f, 0.0f};  // unit, towards it
    Vec3 moon{0.0f, -1.0f, 0.0f};
    float sun_elevation_degrees = 90.0f; // above the horizon (negative: under it)
    float sun_azimuth_degrees = 0.0f;    // compass, as Lighting's (0 north, 90 east; world turned by north_degrees)
    float moon_elevation_degrees = -90.0f;
    float moon_azimuth_degrees = 0.0f;
    float moon_age = 0.0f; // 0 new, 0.5 full, up to 1
    float moon_lit = 0.0f; // the share of its disc lit (0 new, 1 full)
    // World direction to the sky's own frame (equatorial: x towards the
    // spring equinox, z towards the celestial north pole): rows of the
    // rotation, so stars fixed in that frame turn as the earth does.
    std::array<Vec3, 3> to_celestial{Vec3{1, 0, 0}, Vec3{0, 1, 0}, Vec3{0, 0, 1}};
};

SkyBodies sky_bodies(const Clock& clock);

// How high the tide stands (-1 low to 1 high water, at a spring tide): the moon's (high as it stands highest and
// lowest, about every 12 hours 25 minutes, so each day's are some 50 minutes later) and the sun's, 0.4 of it. They
// add up at the new and the full moon (springs) and work against each other between (neaps: 0.43 of a spring's
// range). A clock that is off: 0.
double tide_share(const Clock& clock);

// The clock `game_seconds` later (hours wrap into days, day 365 into 1).
// Not finite or negative: unchanged.
Clock advance(const Clock& clock, double game_seconds);

// Hours 24 as 0 of the next day (the rest unchanged).
Clock midnight_wrapped(const Clock& clock);

// Why it cannot be used (a value out of range), or none.
std::optional<std::string> check_clock(const Clock& clock);

// How far the year has turned what is green (0 to 1 each).
struct Season {
    float turned = 0.0f;   // leaves gone yellow, orange and red (from day 255, all of them by 300)
    float withered = 0.0f; // and on to brown; grass to straw (from day 300, all by 340)
    float fallen = 0.0f;   // leaves come down (from day 300, all but a few by 335), and grown again in spring (days 42 to 75)
    bool operator==(const Season&) const = default;
};

// The season on the clock's date: all 0 from day 75 to 255 (spring's equinox and midsummer are as
// green as the materials are), green again over days 15 to 55 (the branches bare meanwhile, so leaves grow
// back green). South of the equator half a year
// on; none within 15 degrees of it, all of it from 35. None with the clock off, unless it is held
// at a day by hand (Clock::season_day), then anywhere.
Season season_of(const Clock& clock);

// Whether the moon is the light (the sun under k_moon_leads_below).
bool moon_leads(const SkyBodies& bodies);

// The scene's lighting with its light source placed by the clock: the
// sun while it is up or near (down to 10 degrees under the horizon), else
// the moon, lit by its phase and fading in as the dusk deepens (to 16
// degrees under), in the moon's colour. Clock off: unchanged.
Lighting clock_lighting(const Lighting& lighting, const Clock& clock);

// What an eclipse of the sun (Lighting::eclipse, -1 to 1) leaves of the day, as shares of it. By how much of
// the sun's disc the moon leaves in sight, the two discs in their true sizes: half of it hidden is hardly
// seen on the land, the dark comes with the last twentieth. Total from k_eclipse_total on. All of it with the
// sun up, less as it goes down, none from 6 degrees under (the dusk goes on as ever; the moon takes over at 10).
struct EclipseLight {
    float seen = 1.0f; // of the sun's disc, 0 to 1
    float sun = 1.0f;  // its own light: the corona's faint light at the full
    float sky = 1.0f;  // the sky's: at the full a deep dusk's, lit from beyond the moon's shadow
    float dark = 0.0f; // 0 to 1: how far the day is gone for eyes, lamps and stars
};
inline constexpr float k_corona_light = 0.002f;
inline constexpr float k_eclipse_sky = 0.04f; // (over the full moon's night, k_moon_light, as it is)
// The two discs, radians in radius (render's sky_common.slang draws the same).
inline constexpr float k_sun_radius = 0.00465f;
inline constexpr float k_eclipse_moon_radius = 0.005f;
// (The moon covers the sun whole once their middles are nearer than the two differ.)
inline constexpr float k_eclipse_total = 1.0f - (k_eclipse_moon_radius - k_sun_radius) / (k_eclipse_moon_radius + k_sun_radius);
EclipseLight eclipse_light(float eclipse, float sun_elevation_degrees = 90.0f);

// How bright the stars are drawn (0 by day, 1 on a moonless night): coming
// out from the sun 6 degrees under the horizon to 13 under, up to 5 times
// brighter under a full moon up (its sky would hide them).
float star_brightness(const SkyBodies& bodies);
// The northern lights' brightness against star_brightness: 1 on a moonless night, half under a full
// moon up (they pale in the sky it lights, where the stars are raised to stand out as before).
float aurora_share(const SkyBodies& bodies);
// How far the stars and the northern lights are out, whatever the moon: 0 with the sun 6 degrees under, 1 from 13.
float stars_out(const SkyBodies& bodies);

// The sky's ambient light at this time, against the day's (0 to 1): the
// sun's sky up to 10 degrees above the horizon and, under it, falling by
// an even ratio a degree (to as much as the stars' at k_dusk_ends, and on); the
// moon's (k_moon_light by its phase) from a degree under the horizon to
// 10 above, coming in as the dusk deepens (the sun from k_moon_leads_below to 6
// degrees further under); and the stars' (k_star_light).
float ambient_scale(const SkyBodies& bodies);

} // namespace giant::world
