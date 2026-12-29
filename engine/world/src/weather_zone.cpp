#include "giant/world/weather_zone.h"

#include "giant/world/scene.h"
#include "giant/world/weather.h"

#include <algorithm>
#include <cmath>

namespace giant::world {

LocalWeather local_weather(const Weather& w) {
    return {.cloud_cover = w.cloud_cover,
            .cloud_density = w.cloud_density,
            .wind_direction_degrees = w.wind_direction_degrees,
            .wind_speed = w.wind_speed,
            .fog_density = w.fog_density,
            .fog_height = w.fog_height,
            .haze = w.haze,
            .dust = w.dust,
            .precipitation = w.precipitation,
            .temperature = w.temperature,
            .wetness = w.wetness,
            .snow_cover = w.snow_cover,
            .ice = w.ice};
}

Weather with_local(Weather w, const LocalWeather& l) {
    w.cloud_cover = l.cloud_cover;
    w.cloud_density = l.cloud_density;
    w.wind_direction_degrees = l.wind_direction_degrees;
    w.wind_speed = l.wind_speed;
    w.fog_density = l.fog_density;
    w.fog_height = l.fog_height;
    w.haze = l.haze;
    w.dust = l.dust;
    w.precipitation = l.precipitation;
    w.temperature = l.temperature;
    w.wetness = l.wetness;
    w.snow_cover = l.snow_cover;
    w.ice = l.ice;
    return w;
}

std::string weather_zone_problem(const WeatherZone& zone) {
    if (zone.name.empty() || zone.name.size() > k_max_name_bytes) {
        return "its name must be 1 to " + std::to_string(k_max_name_bytes) + " bytes";
    }
    if (std::any_of(zone.name.begin(), zone.name.end(), [](char c) { return static_cast<unsigned char>(c) < 0x20 || c == 0x7f; })) {
        return "its name must be one line, without control characters";
    }
    if (!(std::fabs(zone.x) <= 1e8) || !(std::fabs(zone.z) <= 1e8)) return "its x and z must be finite, within 1e8 m";
    if (!(zone.radius >= k_least_zone_radius && zone.radius <= k_most_zone_radius)) return "its radius must be 10 to 100000 m";
    if (!(zone.edge >= 1.0f && zone.edge <= zone.radius)) return "its edge must be 1 m to its radius";
    if (!(zone.strength >= 0.0f && zone.strength <= 1.0f)) return "its strength must be 0 to 1";
    if (const auto bad = check_weather(with_local(Weather{}, zone.weather))) return *bad;
    return {};
}

float weather_zone_reach(const WeatherZone& zone, double x, double z) {
    const double dx = x - zone.x, dz = z - zone.z;
    const double far = dx * dx + dz * dz;
    const double radius = static_cast<double>(zone.radius);
    if (!(far < radius * radius)) return 0.0f; // (and not a number: out)
    const double t = std::clamp((radius - std::sqrt(far)) / std::max(static_cast<double>(zone.edge), 1.0), 0.0, 1.0);
    return static_cast<float>(t * t * (3.0 - 2.0 * t));
}

float weather_zone_weight(const WeatherZone& zone, double x, double z) {
    if (!zone.enabled || !(zone.strength > 0.0f)) return 0.0f;
    return weather_zone_reach(zone, x, z) * std::min(zone.strength, 1.0f);
}

Weather weather_into(const Weather& w, const LocalWeather& zone, float share) {
    const Weather there = with_local(w, zone);
    Weather out = blend(w, there, share);
    if (share <= 0.0f || share >= 1.0f) return out;
    // Halfway between a warm fair day and a blizzard is no sleet: what falls over the edge is the
    // zone's, so the temperature is that of the air it falls from (easing in and out at the
    // edge's two ends, where next to nothing of the one falls).
    const float falls = w.precipitation * (1.0f - share) + there.precipitation * share;
    if (falls > 0.0f) {
        const float whose = there.precipitation * share / falls;
        const float t = std::clamp(std::min(share, 1.0f - share) / 0.15f, 0.0f, 1.0f);
        const float toward = share + (whose - share) * (t * t * (3.0f - 2.0f * t));
        out.temperature = w.temperature + (there.temperature - w.temperature) * toward;
    }
    return out;
}

Weather weather_at(const Weather& scene, std::span<const WeatherZone> zones, double x, double z) {
    Weather w = scene;
    for (const WeatherZone& zone : zones) {
        if (const float share = weather_zone_weight(zone, x, z); share > 0.0f) w = weather_into(w, zone.weather, share);
    }
    return w;
}

} // namespace giant::world
