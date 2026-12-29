// Weather zones: places with a weather of their own in the scene's (a snowed-in
// pass over a fair valley, a wood that is always in fog, a storm over an island).
// A zone is a circle on the ground, whatever the height; its weather fades in
// over `edge` metres in from its rim. It gives only what belongs to a place
// (LocalWeather): the clouds' heights, size and drift, the thunderstorms, the
// high clouds, the rainbow and the aurora stay the scene's, one sky for all.
#pragma once

#include "giant/core/math.h"
#include "giant/core/types.h"

#include <optional>
#include <span>
#include <string>

namespace giant::world {

struct Weather;

// What a zone's weather sets, each as in Weather.
struct LocalWeather {
    float cloud_cover = 0.35f;
    float cloud_density = 0.5f;
    float wind_direction_degrees = 90.0f;
    float wind_speed = 10.0f;
    float fog_density = 0.0f;
    float fog_height = 200.0f;
    float haze = 1.0f;
    float dust = 0.0f;
    float precipitation = 0.0f;
    float temperature = 10.0f;
    // The ground there as the scene starts (then it wets, dries, snows over
    // and thaws under the zone's own weather, whether anyone is there or not).
    float wetness = 0.0f;
    float snow_cover = 0.0f;
    float ice = 0.0f;
    bool operator==(const LocalWeather&) const = default;
};
// A weather's local part; a weather with its local part put in its place.
LocalWeather local_weather(const Weather& w);
Weather with_local(Weather w, const LocalWeather& local);

inline constexpr usize k_max_weather_zones = 64;
inline constexpr float k_least_zone_radius = 10.0f;     // metres
inline constexpr float k_most_zone_radius = 100000.0f;  // metres

struct WeatherZone {
    std::string name; // unique in the scene
    double x = 0.0;   // world metres: its middle
    double z = 0.0;
    float radius = 600.0f;  // metres: none of it from here out
    float edge = 200.0f;    // metres in from the rim over which it comes in (1 to its radius)
    float strength = 1.0f;  // 0 to 1: how much of it at most
    bool enabled = true;
    LocalWeather weather;
    bool operator==(const WeatherZone&) const = default;
};

// What is wrong with one (empty: nothing).
std::string weather_zone_problem(const WeatherZone& zone);
// How much of a zone is at a place by its shape alone: 0 from its rim out to 1 `edge` in,
// smooth at both ends (strength and enabled not counted).
float weather_zone_reach(const WeatherZone& zone, double x, double z);
// The same with its strength; 0 when it is off.
float weather_zone_weight(const WeatherZone& zone, double x, double z);
// `w` with a share (0 to 1) of a zone's weather laid over it: the two blended, and what falls keeps its
// kind over a zone's edge (snow's stays snow, though half way in the air is a mean of the two's).
Weather weather_into(const Weather& w, const LocalWeather& zone, float share);
// The weather at a place: `scene`'s with the zones there laid over it in their order (the
// later over the earlier where they meet).
Weather weather_at(const Weather& scene, std::span<const WeatherZone> zones, double x, double z);

} // namespace giant::world
