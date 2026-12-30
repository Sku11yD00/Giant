#include "giant/world/weather.h"

#include "giant/world/clock.h"

#include <algorithm>
#include <array>
#include <cmath>

namespace giant::world {

namespace {

constexpr std::array<std::string_view, 12> k_presets = {"clear", "fair",     "cloudy", "overcast", "rain",
                                                         "storm", "thunderheads", "snow", "blizzard", "arctic", "fog", "sandstorm"};

bool in(float v, float lo, float hi) { return std::isfinite(v) && v >= lo && v <= hi; }

float lerp(float a, float b, float t) { return a + (b - a) * t; }
constexpr Vec3 k_aurora_colour{0.45f, 1.2f, 0.65f}; // of its light on the land (as bright as white of 1)

float luminance(const Vec3& c) { return 0.2126f * c.x + 0.7152f * c.y + 0.0722f * c.z; }

} // namespace

std::span<const std::string_view> weather_preset_names() { return k_presets; }

std::optional<Weather> weather_preset(std::string_view name) {
    Weather w;
    if (name == "clear") {
        w.cloud_cover = 0.0f;
        w.high_clouds = 0.15f; // (a few wisps: a sky with nothing in it reads as a backdrop)
        w.haze = 0.6f;
        w.wind_speed = 4.0f;
    } else if (name == "fair") {
        w.cloud_cover = 0.3f;
        w.cloud_density = 0.45f;
        w.cloud_thickness = 1200.0f;
    } else if (name == "cloudy") {
        w.cloud_cover = 0.6f;
        w.cloud_density = 0.6f;
        w.cloud_thickness = 2000.0f;
        w.wind_speed = 15.0f;
        w.haze = 1.5f;
    } else if (name == "overcast") {
        w.cloud_cover = 0.95f;
        w.cloud_density = 0.7f;
        w.cloud_base = 900.0f;
        w.cloud_thickness = 1500.0f;
        w.cloud_scale = 1.5f;
        w.haze = 2.5f;
        w.fog_density = 0.02f;
    } else if (name == "storm") {
        w.cloud_cover = 1.0f;
        w.cloud_density = 1.0f;
        w.cloud_base = 700.0f;
        w.cloud_thickness = 7000.0f;
        w.cloud_scale = 2.0f;
        w.wind_speed = 30.0f;
        w.haze = 3.0f;
        w.fog_density = 0.05f;
        w.fog_height = 400.0f;
        w.precipitation = 1.0f;
        w.temperature = 14.0f;
        w.wetness = 1.0f;
        w.storms = 0.8f;
    } else if (name == "rain") {
        w.cloud_cover = 0.9f;
        w.cloud_density = 0.65f;
        w.cloud_base = 800.0f;
        w.cloud_thickness = 2500.0f;
        w.cloud_scale = 1.5f;
        w.wind_speed = 8.0f;
        w.haze = 2.5f;
        w.fog_density = 0.04f;
        w.fog_height = 300.0f;
        w.precipitation = 0.45f;
        w.temperature = 11.0f;
        w.wetness = 1.0f;
        w.storms = 0.3f;
    } else if (name == "thunderheads") {
        // A fair day with thunderstorms on the horizon.
        w.cloud_cover = 0.25f;
        w.cloud_density = 0.45f;
        w.cloud_thickness = 1200.0f;
        w.wind_speed = 8.0f;
        w.haze = 0.8f; // (clear air: storms stand out far off)
        w.temperature = 26.0f;
        w.storms = 0.9f;
    } else if (name == "snow") {
        w.cloud_cover = 0.9f;
        w.cloud_density = 0.55f;
        w.cloud_base = 900.0f;
        w.cloud_thickness = 2000.0f;
        w.cloud_scale = 1.5f;
        w.wind_speed = 3.0f;
        w.haze = 2.0f;
        w.fog_density = 0.05f;
        w.fog_height = 300.0f;
        w.precipitation = 0.5f;
        w.temperature = -4.0f;
        w.snow_cover = 1.0f;
        w.ice = 0.7f; // ice out from the shores, open water in the middle
    } else if (name == "blizzard") {
        w.cloud_cover = 1.0f;
        w.cloud_density = 0.85f;
        w.cloud_base = 500.0f;
        w.cloud_thickness = 4000.0f;
        w.cloud_scale = 2.0f;
        w.wind_speed = 20.0f;
        w.haze = 4.0f;
        w.fog_density = 0.35f;
        w.fog_height = 200.0f;
        w.precipitation = 1.0f;
        w.temperature = -12.0f;
        w.snow_cover = 1.0f;
        w.ice = 1.0f;
    } else if (name == "arctic") {
        // A still, hard frost by the polar sea: floes, smoke over the leads between them.
        w.cloud_cover = 0.25f;
        w.cloud_density = 0.35f;
        w.cloud_base = 2000.0f;
        w.cloud_thickness = 800.0f;
        w.high_clouds = 0.5f;
        w.wind_speed = 8.0f;
        w.haze = 0.8f;
        w.temperature = -30.0f;
        w.aurora = 0.6f;
        w.snow_cover = 1.0f;
        w.ice = 1.0f;
        w.sea_ice = 0.8f;
    } else if (name == "fog") {
        w.cloud_cover = 0.5f;
        w.cloud_density = 0.4f;
        w.cloud_base = 600.0f;
        w.wind_speed = 2.0f;
        w.fog_density = 0.6f;
        w.fog_height = 60.0f;
        w.haze = 4.0f;
    } else if (name == "sandstorm") {
        w.cloud_cover = 0.2f;
        w.cloud_density = 0.4f;
        w.wind_speed = 22.0f;
        w.haze = 4.0f;
        w.dust = 0.8f;
        w.temperature = 34.0f;
    } else {
        return std::nullopt;
    }
    return w;
}

Weather blend(const Weather& a, const Weather& b, float t) {
    t = std::clamp(std::isfinite(t) ? t : 1.0f, 0.0f, 1.0f);
    if (t == 0.0f) return a; // exactly the start, and the end below
    Weather w;
    w.cloud_cover = lerp(a.cloud_cover, b.cloud_cover, t);
    w.cloud_density = lerp(a.cloud_density, b.cloud_density, t);
    w.high_clouds = lerp(a.high_clouds, b.high_clouds, t);
    w.rainbow = lerp(a.rainbow, b.rainbow, t);
    w.aurora = lerp(a.aurora, b.aurora, t);
    w.cloud_base = lerp(a.cloud_base, b.cloud_base, t);
    w.cloud_thickness = lerp(a.cloud_thickness, b.cloud_thickness, t);
    w.cloud_scale = lerp(a.cloud_scale, b.cloud_scale, t);
    float turn = std::fmod(b.wind_direction_degrees - a.wind_direction_degrees, 360.0f);
    if (turn > 180.0f) turn -= 360.0f;
    if (turn < -180.0f) turn += 360.0f;
    w.wind_direction_degrees = std::fmod(a.wind_direction_degrees + turn * t, 360.0f);
    w.wind_speed = lerp(a.wind_speed, b.wind_speed, t);
    w.fog_density = lerp(a.fog_density, b.fog_density, t);
    // Heights blend in log space: 50 m to 5000 m passes 500 m halfway.
    w.fog_height = std::exp(lerp(std::log(a.fog_height), std::log(b.fog_height), t));
    w.haze = lerp(a.haze, b.haze, t);
    w.dust = lerp(a.dust, b.dust, t);
    w.dust_color = a.dust_color + (b.dust_color - a.dust_color) * t;
    w.precipitation = lerp(a.precipitation, b.precipitation, t);
    w.temperature = lerp(a.temperature, b.temperature, t);
    w.storms = lerp(a.storms, b.storms, t);
    w.changes = lerp(a.changes, b.changes, t);
    w.extreme_cold = lerp(a.extreme_cold, b.extreme_cold, t);
    w.ground_level = lerp(a.ground_level, b.ground_level, t);
    // The ground's starting state is the target's: the editor carries the
    // ground on from what it is, not from a blend of starts.
    w.wetness = b.wetness;
    w.snow_cover = b.snow_cover;
    w.ice = b.ice;
    w.sea_ice = b.sea_ice;
    if (t == 1.0f) w = b; // exactly the target at the end
    return w;
}

std::optional<std::string> check_weather(const Weather& w) {
    if (!in(w.cloud_cover, 0, 1) || !in(w.cloud_density, 0, 1)) return "cloud_cover and cloud_density are 0 to 1";
    if (!in(w.high_clouds, 0, 1)) return "high_clouds is 0 to 1";
    if (!in(w.rainbow, 0, 1)) return "rainbow is 0 to 1";
    if (!in(w.aurora, 0, 1)) return "aurora is 0 to 1";
    if (!in(w.cloud_base, 100, 10000) || !in(w.cloud_thickness, 100, 10000)) {
        return "cloud_base and cloud_thickness are 100 to 10000 metres";
    }
    if (!in(w.cloud_scale, 0.25f, 4.0f)) return "cloud_scale is 0.25 to 4";
    if (!in(w.wind_direction_degrees, -360, 360)) return "wind_direction_degrees is -360 to 360";
    if (!in(w.wind_speed, 0, 200)) return "wind_speed is 0 to 200 metres a second";
    if (!in(w.fog_density, 0, 1)) return "fog_density is 0 to 1";
    if (!in(w.fog_height, 1, 10000)) return "fog_height is 1 to 10000 metres";
    if (!in(w.haze, 0, 10)) return "haze is 0 to 10";
    if (!in(w.dust, 0, 1)) return "dust is 0 to 1";
    if (!in(w.dust_color.x, 0, 1) || !in(w.dust_color.y, 0, 1) || !in(w.dust_color.z, 0, 1)) return "dust_color is 0 to 1 each";
    if (!in(w.precipitation, 0, 1)) return "precipitation is 0 to 1";
    if (!in(w.temperature, -50, 50)) return "temperature is -50 to 50 degrees";
    if (!in(w.wetness, 0, 1) || !in(w.snow_cover, 0, 1) || !in(w.ice, 0, 1) || !in(w.sea_ice, 0, 1)) {
        return "wetness, snow_cover, ice and sea_ice are 0 to 1";
    }
    if (!in(w.extreme_cold, 0, 1)) return "extreme_cold is 0 to 1";
    if (!in(w.storms, 0, 1)) return "storms is 0 to 1";
    if (!in(w.changes, 0, 1)) return "changes is 0 to 1";
    if (!in(w.ground_level, -10000, 10000)) return "ground_level is -10000 to 10000 metres";
    return std::nullopt;
}

Vec3 wind_velocity(const Weather& w) {
    const float a = degrees_to_radians(w.wind_direction_degrees);
    return {std::sin(a) * w.wind_speed, 0.0f, -std::cos(a) * w.wind_speed};
}

float air_temperature(const Weather& w) {
    const float t = std::isfinite(w.temperature) ? w.temperature : 10.0f;
    const float deep = std::isfinite(w.extreme_cold) ? std::clamp(w.extreme_cold, 0.0f, 1.0f) : 0.0f;
    return lerp(t, std::min(t, k_extreme_cold), deep);
}

float open_sea(float sea_ice) {
    return std::sqrt(1.0f - (std::isfinite(sea_ice) ? std::clamp(sea_ice, 0.0f, 1.0f) : 0.0f));
}

float sea_ice_most(const Weather& w) {
    const float wind = std::isfinite(w.wind_speed) ? std::clamp(w.wind_speed, 0.0f, 200.0f) : 0.0f;
    return std::clamp(1.0f - 0.02f * (wind - 2.0f), 0.6f, 1.0f);
}

Falling falling(const Weather& w) {
    const float p = std::isfinite(w.precipitation) ? std::clamp(w.precipitation, 0.0f, 1.0f) : 0.0f;
    const float t = air_temperature(w);
    const float snow_share = std::clamp((2.0f - t) / 3.0f, 0.0f, 1.0f);
    return {p * (1.0f - snow_share), p * snow_share};
}

namespace {

// One step of weather_ground, short enough that the coupling between
// melting and wetting stays close to the continuous one.
Ground ground_step(Ground ground, const Weather& w, double seconds) {
    for (float* v : {&ground.wetness, &ground.snow_cover, &ground.ice, &ground.sea_ice}) {
        if (!std::isfinite(*v)) *v = 0.0f;
    }
    const Falling f = falling(w);
    const double t = air_temperature(w);
    const double warm = std::clamp((t + 5.0) / 30.0, 0.0, 1.0);
    const double wind = std::isfinite(w.wind_speed) ? std::clamp(static_cast<double>(w.wind_speed), 0.0, 200.0) : 0.0;
    const double cloud = std::isfinite(w.cloud_cover) ? std::clamp(static_cast<double>(w.cloud_cover), 0.0, 1.0) : 0.0;
    // Rates a second, each applied as a steady approach to its end
    // (exponential within the step).
    // (Wetting took 5 minutes: a road stayed dry-looking well into a downpour. The surface's
    // film is whole at a quarter of this (the renderer's wet_film: under a minute of hard
    // rain); the rest is water gathering into puddles.)
    const double wet_rate = f.rain / 150.0; // wetting: 2.5 minutes at full rain
    const double dry_rate = (0.3 + 0.7 * warm) * (1.0 + wind / 10.0) * (1.0 - 0.5 * cloud) / 2400.0;
    const double snow_rate = f.snow / 480.0;                 // 8 minutes to cover
    const double melt_rate = t > 0.0 ? t / 6000.0 : 0.0;     // 10 minutes at 10 degrees
    // (A bad value starts at 0: a NaN must not spread into the rest.)
    const auto unit_of = [](float v) { return std::isfinite(v) ? std::clamp(static_cast<double>(v), 0.0, 1.0) : 0.0; };
    double wet = unit_of(ground.wetness);
    double snow = unit_of(ground.snow_cover);
    // Snow: towards 1 while it falls, melting away when warm.
    const double snow_before = snow;
    if (const double sum = snow_rate + melt_rate; sum > 0.0) {
        const double target = snow_rate / sum;
        snow = target + (snow - target) * std::exp(-sum * seconds);
    }
    // Melt water wets the ground (twice what melted: slush is wet).
    const double melted = std::max(snow_before - snow, 0.0);
    wet = std::min(wet + 2.0 * melted, 1.0);
    // Wetness: towards rain's share of rain and drying (a drizzle on a warm
    // day stays damp, not soaked); lying snow keeps what is under it.
    const double wet_out = dry_rate * (1.0 - snow) * (1.0 - f.rain);
    if (const double sum = wet_rate + wet_out; sum > 0.0) {
        const double target = wet_rate / sum;
        wet = target + (wet - target) * std::exp(-sum * seconds);
    }
    // Ice: still water freezes over at a steady rate below 0 (an hour at
    // -10 degrees, ten at -1) and thaws above it (two hours at 10).
    double ice = unit_of(ground.ice);
    // (Extreme cold is a switch to be watched at work: twenty times as fast, a pond over in under a minute
    // and the sea closed in about three.)
    const double deep = std::isfinite(w.extreme_cold) ? std::clamp(static_cast<double>(w.extreme_cold), 0.0, 1.0) : 0.0;
    const double haste = 1.0 + 19.0 * deep;
    ice += (t < 0.0 ? -t / 36000.0 * haste : -t / 72000.0) * seconds;
    // The sea's: salt keeps it open to -1.8 degrees; no more of it than the wind lets close, and what is
    // more breaks up in the wind (an hour or so from closed to a gale's).
    double sea_ice = unit_of(ground.sea_ice);
    const double most = sea_ice_most(w);
    if (t >= -1.8) {
        sea_ice -= (t + 1.8) / 216000.0 * seconds;
    } else if (sea_ice < most) {
        sea_ice = std::min(sea_ice + (-1.8 - t) / 108000.0 * haste * seconds, most);
    }
    if (sea_ice > most) sea_ice = std::max(sea_ice - 0.4 / 3600.0 * seconds, most);
    // Rinsed: towards rain's share of rain against the dust settling again (two days).
    double rinsed = (std::isfinite(ground.rinsed) ? std::clamp(static_cast<double>(ground.rinsed), 0.0, 1.0) : 0.0);
    const double rinse_in = f.rain / 600.0;
    const double settle = (1.0 - f.rain) / 172800.0;
    if (const double sum = rinse_in + settle; sum > 0.0) {
        const double target = rinse_in / sum;
        rinsed = target + (rinsed - target) * std::exp(-sum * seconds);
    }
    // Spots: each share of the wetness that dries in the open leaves its marks (a soaked
    // surface drying out spots it about 0.6), rain rinses them off, a week wears them away.
    double spotted = (std::isfinite(ground.spotted) ? std::clamp(static_cast<double>(ground.spotted), 0.0, 1.0) : 0.0);
    spotted *= std::exp(-(f.rain / 300.0 + 1.0 / 604800.0) * seconds);
    const double wet_before = unit_of(ground.wetness);
    if (f.rain <= 0.0) spotted += 0.6 * (1.0 - snow) * std::max(wet_before - wet, 0.0); // (none under snow)
    // Frost: grows below 0 (towards whole, faster the colder), melts above it.
    double frost = (std::isfinite(ground.frost) ? std::clamp(static_cast<double>(ground.frost), 0.0, 1.0) : 0.0);
    if (t < 0.0) {
        frost = 1.0 + (frost - 1.0) * std::exp(-(-t / 3000.0) * seconds);
    } else {
        frost *= std::exp(-((t + 0.5) / 600.0) * seconds);
    }
    return {static_cast<float>(std::clamp(wet, 0.0, 1.0)), static_cast<float>(std::clamp(snow, 0.0, 1.0)),
            static_cast<float>(std::clamp(ice, 0.0, 1.0)), static_cast<float>(std::clamp(sea_ice, 0.0, 1.0)),
            static_cast<float>(std::clamp(rinsed, 0.0, 1.0)),
            static_cast<float>(std::clamp(spotted, 0.0, 1.0)), static_cast<float>(std::clamp(frost, 0.0, 1.0))};
}

} // namespace

Ground weather_ground(Ground ground, const Weather& w, double seconds) {
    if (!std::isfinite(seconds) || seconds <= 0.0) return ground;
    // Steps of at most 10 s (a minute's worth of steps for long ones past
    // a day), so any step size the caller takes gives about the same.
    const double longest = std::max(10.0, seconds / 8640.0);
    const int steps = static_cast<int>(std::ceil(seconds / longest));
    const double step = seconds / steps;
    for (int i = 0; i < steps; ++i) ground = ground_step(ground, w, step);
    return ground;
}

Vec3 air_transmittance(float sun_elevation_degrees, float haze) {
    // Air mass (Kasten and Young): 1 overhead, about 38 at the horizon.
    const float zenith = std::clamp(90.0f - sun_elevation_degrees, 0.0f, 90.0f);
    const float mass =
        1.0f / (std::cos(degrees_to_radians(zenith)) + 0.50572f * std::pow(96.07995f - zenith, -1.6364f));
    // Optical depths straight up: air (Rayleigh, 8 km scale height) and
    // haze (Mie, 1.2 km), as the renderer's sky uses (sky.slang).
    const Vec3 rayleigh{5.802e-6f * 8000.0f, 13.558e-6f * 8000.0f, 33.1e-6f * 8000.0f};
    const float mie = 4.4e-6f * 1.11f * 1200.0f * std::max(haze, 0.0f);
    return {std::exp(-mass * (rayleigh.x + mie)), std::exp(-mass * (rayleigh.y + mie)),
            std::exp(-mass * (rayleigh.z + mie))};
}

float sun_share(float elevation_degrees) {
    return std::isfinite(elevation_degrees) ? std::clamp((elevation_degrees + 2.0f) * 0.5f, 0.0f, 1.0f) : 0.0f;
}

float twilight_share(float elevation_degrees) {
    if (!std::isfinite(elevation_degrees)) return 0.0f;
    const float under = std::clamp(-elevation_degrees, 0.0f, -k_twilight_ends);
    // (Out over its last four degrees, eased: the rise is steep by then, and a short straight
    // fade dropped it in steps a frame could show.)
    const float left = std::clamp((elevation_degrees - k_twilight_ends) * 0.25f, 0.0f, 1.0f);
    return left * left * (3.0f - 2.0f * left) * std::exp(0.345f * under);
}

Vec3 sun_above_air(const Lighting& l) {
    if (l.moon) {
        return l.sun_color; // (the moon's is given above the air: the night as it was tuned)
    }
    const Vec3 through = air_transmittance(60.0f, 1.0f);
    return {l.sun_color.x / through.x, l.sun_color.y / through.y, l.sun_color.z / through.z};
}

float dust_density(const Weather& w) {
    const float dust = std::isfinite(w.dust) ? std::clamp(w.dust, 0.0f, 1.0f) : 0.0f;
    return 0.026f * dust * dust * (1.0f - 0.8f * falling(w).rain);
}

float dust_sun_share(const Weather& w, float sun_elevation_degrees, float height) {
    // (What of it lies over the place asked for.)
    const float density = dust_density(w) * (std::isfinite(height) ? std::exp2(-std::clamp(height, 0.0f, 50000.0f) / k_dust_half) : 1.0f);
    if (!(density > 0.0f)) return 1.0f;
    const float up = std::isfinite(sun_elevation_degrees) ? std::sin(degrees_to_radians(std::clamp(sun_elevation_degrees, 0.0f, 90.0f))) : 1.0f;
    // (A quarter of its depth: grains far larger than light's waves throw most of it on ahead.)
    return std::exp(-0.25f * density * (k_dust_half / std::log(2.0f)) / std::max(up, 0.2f));
}

WeatherLight weather_light(const Lighting& l, const Weather& w, std::optional<float> daylight, float snow_cover, float height, float stars_out) {
    WeatherLight out;
    // Below the horizon the sun stops lighting (night); the sky dims with it.
    const float sun = l.sun_intensity * sun_share(l.sun_elevation_degrees);
    const Vec3 through = air_transmittance(std::max(l.sun_elevation_degrees, 0.0f), w.haze);
    const Vec3 top = sun_above_air(l);
    out.sun_light = Vec3{top.x * through.x, top.y * through.y, top.z * through.z} * sun;
    // Day: the sky's light follows the sun up from dusk.
    const float day = daylight && std::isfinite(*daylight) ? std::clamp(*daylight, 0.0f, 1.0f)
                                                           : std::clamp((l.sun_elevation_degrees + 6.0f) / 16.0f, 0.05f, 1.0f);
    const Vec3 clear_sky = l.sky_color * (l.ambient_intensity * day);
    // Clouds take the blue out and pass the sun's light on, scattered.
    const float covered = std::clamp(w.cloud_cover, 0.0f, 1.0f) * (0.4f + 0.6f * std::clamp(w.cloud_density, 0.0f, 1.0f));
    const float grey = luminance(clear_sky) * 0.8f + luminance(out.sun_light) * 0.12f * covered;
    out.sky_light = clear_sky * (1.0f - covered) + Vec3{grey, grey, grey} * covered;
    // Haze greys it a little too.
    const float hazed = std::clamp(w.haze / 10.0f, 0.0f, 1.0f) * 0.5f;
    const float sky_grey = luminance(out.sky_light);
    out.sky_light = out.sky_light * (1.0f - hazed) + Vec3{sky_grey, sky_grey, sky_grey} * hazed;
    out.ground_light = l.ground_color * (l.ambient_intensity * day) * (1.0f - 0.5f * covered);
    // The northern lights' own light on the land: green, twice the stars' in a full display, by the
    // strength's square as they are drawn, coming out with them.
    const float strength = std::isfinite(w.aurora) ? std::clamp(w.aurora, 0.0f, 1.0f) : 0.0f;
    const float out_by = std::isfinite(stars_out) ? std::clamp(stars_out, 0.0f, 1.0f) : 0.0f;
    const float lights = 2.0f * k_star_light * luminance(l.sky_color) * l.ambient_intensity * strength * strength * out_by * (1.0f - 0.9f * covered);
    if (lights > 0.0f) {
        out.sky_light = out.sky_light + k_aurora_colour * lights;
        out.ground_light = out.ground_light + k_aurora_colour * (0.3f * lights);
        out.aurora = std::min(lights / luminance(out.sky_light), 1.0f);
    }
    // Dust: the sun redder and dimmer straight through it (grains take the blue), a good part of what it
    // loses coming from all round instead, all of it the dust's colour.
    if (const float sun_through = dust_sun_share(w, l.sun_elevation_degrees, height); sun_through < 1.0f) {
        const float gone = 1.0f - sun_through;
        const float most = std::max({w.dust_color.x, w.dust_color.y, w.dust_color.z, 1e-3f});
        const Vec3 tint = w.dust_color * (1.0f / most);
        const auto tinted = [](const Vec3& v, const Vec3& by, float share) {
            return Vec3{v.x * lerp(1.0f, by.x, share), v.y * lerp(1.0f, by.y, share), v.z * lerp(1.0f, by.z, share)};
        };
        // (Of the sun as it falls on flat ground, and what of it the clouds do not already hold.)
        const float spread = luminance(out.sun_light) * gone * 0.12f * (1.0f - covered) *
                             std::sin(degrees_to_radians(std::clamp(l.sun_elevation_degrees, 0.0f, 90.0f)));
        const float all_round = luminance(out.sky_light) * (1.0f - 0.35f * gone) + spread;
        const Vec3 dusty = tint * all_round;
        out.sky_light = out.sky_light * (1.0f - gone) + dusty * gone;
        out.ground_light = tinted(out.ground_light, tint, gone);
        out.sun_light = tinted(out.sun_light, tint, gone) * sun_through;
    }
    // Gloom: by how deep the deck is (thin overcast a little, a storm's 7 km a stop), where it
    // is shut (a sky of gaps is a bright day); none at night (dark already).
    const float shut = std::clamp(w.cloud_cover, 0.0f, 1.0f);
    const float deep = std::clamp(w.cloud_density, 0.0f, 1.0f) * std::clamp(w.cloud_thickness, 0.0f, 10000.0f) / 7000.0f;
    out.gloom = std::isfinite(deep) && std::isfinite(shut) ? shut * shut * shut * (0.3f + 0.7f * std::min(deep, 1.0f)) * day : 0.0f;
    if (!std::isfinite(out.gloom)) out.gloom = 0.0f; // (a sun or a deck that is no number)
    // (A sandstorm's heart is as dark as a thunderstorm.)
    out.gloom = std::max(out.gloom, 0.9f * (1.0f - dust_sun_share(w, 60.0f, height)) * day);
    if (!std::isfinite(out.gloom)) out.gloom = 0.0f;
    out.gloom = std::clamp(out.gloom, 0.0f, 1.0f);
    // Snow on the ground: lighter by day, by how much of it lies (a meter reads a snowfield as
    // mid grey, and so the snow was drawn: flat grey at noon).
    const float snow = std::isfinite(snow_cover) ? std::clamp(snow_cover, 0.0f, 1.0f) : 0.0f;
    const float closed = std::isfinite(shut) ? shut * shut * shut : 0.0f;
    const float lift = (k_snow_lift_clear + (k_snow_lift - k_snow_lift_clear) * closed) * snow * day;
    // (White ground and a deck light each other: a dull day's gloom mostly goes. A storm's stays: darker
    // than a dull day over the same snow.)
    const float heavy = std::isfinite(deep) ? closed * std::clamp(deep * 1.5f - 0.5f, 0.0f, 1.0f) : 0.0f;
    if (std::isfinite(lift)) {
        out.gloom = out.gloom * (1.0f - 0.75f * snow * (1.0f - heavy)) - std::clamp(lift, 0.0f, k_snow_lift) * (1.0f - 0.25f * heavy);
    } // (a sun that is no number: none)
    return out;
}

namespace {

u64 storm_hash(i64 i, i64 j, i64 k, u64 salt) {
    // Each input mixed in turn (one xor of products let squares two apart repeat a storm).
    const auto mix = [](u64 x) {
        x ^= x >> 33;
        x *= 0xff51afd7ed558ccdull;
        x ^= x >> 33;
        x *= 0xc4ceb9fe1a85ec53ull;
        x ^= x >> 33;
        return x;
    };
    u64 h = mix(static_cast<u64>(i) + 0x9e3779b97f4a7c15ull);
    h = mix(h ^ (static_cast<u64>(j) + 0xc2b2ae3d27d4eb4full));
    h = mix(h ^ (static_cast<u64>(k) + 0x165667b19e3779f9ull));
    return mix(h ^ (salt * 0x27d4eb2f165667c5ull + 1u));
}

// 0 to 1 (below 1).
double storm_unit(i64 i, i64 j, i64 k, u64 salt) {
    return static_cast<double>(storm_hash(i, j, k, salt) >> 11) / 9007199254740992.0;
}

float smooth01(float a, float b, float v) {
    const float t = std::clamp((v - a) / (b - a), 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}

// A strike's brightness `since` seconds after it began (a few flickers
// over about a quarter of a second), its pulses from the hash.
float strike(double since, u64 h) {
    if (since < 0.0 || since > 0.6) return 0.0f;
    const int pulses = 1 + static_cast<int>(h % 3u);
    float most = 0.0f;
    for (int p = 0; p < pulses; ++p) {
        const double at = p * (0.06 + 0.03 * static_cast<double>((h >> (8 + 4 * p)) & 15u) / 15.0);
        const double d = since - at;
        if (d >= 0.0) most = std::max(most, static_cast<float>(std::exp(-d * 12.0)) * (p == 0 ? 1.0f : 0.7f));
    }
    return most;
}

constexpr double k_strike_slot = 0.25; // seconds: at most one strike begins in each

} // namespace

std::size_t storm_cells(const Weather& w, double x, double z, const DVec3& cloud_offset, double seconds,
                        std::span<StormCell> out) {
    const float storms = std::isfinite(w.storms) ? std::clamp(w.storms, 0.0f, 1.0f) : 0.0f;
    if (storms <= 0.0f || out.empty() || !std::isfinite(x) || !std::isfinite(z) || !std::isfinite(seconds)) return 0;
    const double ox = std::isfinite(cloud_offset.x) ? cloud_offset.x : 0.0;
    const double oz = std::isfinite(cloud_offset.z) ? cloud_offset.z : 0.0;
    // In the clouds' frame.
    const double cx = x - ox;
    const double cz = z - oz;
    // (A place past any world: its square's number would not fit; the fuzz, a camera at 1e30.)
    if (!(std::fabs(cx) < 1e12) || !(std::fabs(cz) < 1e12) || !(std::fabs(seconds) < 1e15)) return 0;
    const i64 reach = static_cast<i64>(std::ceil(k_storm_reach / k_storm_square)) + 1;
    const i64 ci = static_cast<i64>(std::floor(cx / k_storm_square));
    const i64 cj = static_cast<i64>(std::floor(cz / k_storm_square));
    const float base = std::clamp(std::isfinite(w.cloud_base) ? w.cloud_base : 1200.0f, 600.0f, 2000.0f);
    struct Found {
        double d2;
        StormCell cell;
    };
    std::array<Found, k_storm_cells * 4> found{};
    std::size_t count = 0;
    for (i64 j = cj - reach; j <= cj + reach; ++j) {
        for (i64 i = ci - reach; i <= ci + reach; ++i) {
            // Its own clock: lives start at a phase of their own.
            const double phase = storm_unit(i, j, 0, 1) * k_storm_life;
            const double age = (seconds + phase) / k_storm_life;
            const i64 life = static_cast<i64>(std::floor(age));
            const float u = static_cast<float>(age - static_cast<double>(life));
            const double chance = storms * 0.35 - storm_unit(i, j, life, 2);
            if (chance <= 0.0) continue;
            StormCell c;
            const double margin = 0.2;
            const double fx = margin + (1.0 - 2.0 * margin) * storm_unit(i, j, life, 3);
            const double fz = margin + (1.0 - 2.0 * margin) * storm_unit(i, j, life, 4);
            const double lx = (static_cast<double>(i) + fx) * k_storm_square;
            const double lz = (static_cast<double>(j) + fz) * k_storm_square;
            const double d2 = (lx - cx) * (lx - cx) + (lz - cz) * (lz - cz);
            if (d2 > k_storm_reach * k_storm_reach) continue;
            // Builds over the first third, stands, rains itself out over the last quarter.
            // (And fading in as the setting rises past it, out towards the reach.)
            c.strength = smooth01(0.0f, 0.3f, u) * (1.0f - smooth01(0.75f, 1.0f, u)) *
                         smooth01(0.0f, 0.03f, static_cast<float>(chance)) *
                         (1.0f - smooth01(0.85f, 1.0f, static_cast<float>(std::sqrt(d2) / k_storm_reach)));
            if (c.strength <= 0.01f) continue;
            const float size = static_cast<float>(storm_unit(i, j, life, 5));
            c.x = lx + ox;
            c.z = lz + oz;
            c.radius = 3500.0f + 2500.0f * size;
            c.base = base;
            const float tallest = 9000.0f + 4000.0f * static_cast<float>(storm_unit(i, j, life, 6));
            c.top = base + (tallest - base) * (0.35f + 0.65f * smooth01(0.0f, 0.35f, u));
            // (Stood on the weather's ground level.)
            const float level = std::isfinite(w.ground_level) ? std::clamp(w.ground_level, -10000.0f, 10000.0f) : 0.0f;
            c.base += level;
            c.top += level;
            c.ground = level;
            c.anvil = c.radius * (1.0f + (1.5f + 1.5f * size) * smooth01(0.2f, 0.55f, u));
            // Lightning: strikes begin in some quarter seconds, more often the stronger it is.
            const double rate = 0.5 * static_cast<double>(c.strength * c.strength); // a second
            const i64 slot = static_cast<i64>(std::floor(seconds / k_strike_slot));
            const u64 cell = storm_hash(i, j, life, 7);
            double newest = -1e300;
            double newest_ground = -1e300;
            for (i64 s = slot - 3; s <= slot; ++s) {
                const u64 h = storm_hash(static_cast<i64>(cell), s, 0, 8);
                if (static_cast<double>(h >> 11) / 9007199254740992.0 >= rate * k_strike_slot) continue;
                const double begun = (static_cast<double>(s) + 0.6 * static_cast<double>((h >> 40) & 1023u) / 1023.0) *
                                     k_strike_slot;
                const float lit = strike(seconds - begun, h);
                c.flash = std::max(c.flash, lit);
                // The newest strike lit is the one named and placed (an older one's last
                // flicker may still be the brighter: its light then shows where the new one
                // is, for a few hundredths of a second), so none comes and goes unnamed.
                if (lit <= 0.0f) continue;
                // Each strike somewhere of its own in the core's lower two thirds.
                const float angle = static_cast<float>((h >> 20) & 1023u) / 1023.0f * 6.2831853f;
                const float away = c.radius * 0.6f * static_cast<float>((h >> 30) & 1023u) / 1023.0f;
                const float up = 0.15f + 0.55f * static_cast<float>((h >> 50) & 1023u) / 1023.0f;
                const Vec3 at{std::cos(angle) * away, c.base + (c.top - c.base) * up, std::sin(angle) * away};
                const bool grounded = ((h >> 3) & 3u) == 0; // one in four comes down to the ground
                if (begun > newest) {
                    newest = begun;
                    c.strike = h | 1u;
                    c.to_ground = grounded;
                    c.flash_at = at;
                }
                // (The grounded one keeps its own light and place: the bolt drawn.)
                if (grounded && begun > newest_ground) {
                    newest_ground = begun;
                    c.ground_flash = lit;
                    c.ground_strike = h | 1u;
                    c.ground_at = at;
                }
            }
            // Keep the nearest (a full list drops its farthest).
            Found f{d2, c};
            if (count < found.size()) {
                found[count++] = f;
            } else {
                auto far = std::max_element(found.begin(), found.end(),
                                            [](const Found& a, const Found& b) { return a.d2 < b.d2; });
                if (f.d2 < far->d2) *far = f;
            }
        }
    }
    std::sort(found.begin(), found.begin() + static_cast<std::ptrdiff_t>(count),
              [](const Found& a, const Found& b) { return a.d2 < b.d2; });
    const std::size_t n = std::min(count, out.size());
    // Past the list's end there are more: those kept fade out over the last
    // 15 km before the first left out, so none pops in or out as the
    // nearest change.
    const double cut = n < count ? std::sqrt(found[n].d2) : 1e30;
    std::size_t kept = 0;
    for (std::size_t k = 0; k < n; ++k) {
        StormCell c = found[k].cell;
        c.strength *= smooth01(0.0f, 15000.0f, static_cast<float>(cut - std::sqrt(found[k].d2)));
        if (c.strength > 0.01f) out[kept++] = c;
    }
    return kept;
}

namespace {

// The ladder changing_weather walks: clear, fair, cloudy, overcast, rain,
// storm (the presets', smoothed so each step changes a little of each).
struct Rung {
    float cover, density, base, thickness, wind, haze, fog, precipitation, storms, cooler;
};
constexpr std::array<Rung, 6> k_ladder = {{
    {0.08f, 0.40f, 1500.0f, 1200.0f, 4.0f, 0.6f, 0.00f, 0.00f, 0.00f, 0.0f},  // clear (a few wisps: never an empty sky for hours)
    {0.30f, 0.45f, 1500.0f, 1200.0f, 8.0f, 1.0f, 0.00f, 0.00f, 0.05f, 0.0f},  // fair
    {0.60f, 0.60f, 1500.0f, 2000.0f, 12.0f, 1.5f, 0.00f, 0.00f, 0.15f, 1.0f}, // cloudy
    {0.95f, 0.70f, 900.0f, 1500.0f, 12.0f, 2.5f, 0.02f, 0.00f, 0.10f, 2.0f},  // overcast
    {0.97f, 0.75f, 800.0f, 2500.0f, 12.0f, 2.5f, 0.04f, 0.45f, 0.30f, 3.0f},  // rain
    {1.00f, 1.00f, 700.0f, 7000.0f, 22.0f, 3.0f, 0.05f, 1.00f, 0.80f, 4.0f},  // storm
}};

Rung rung_at(float level) {
    const float l = std::clamp(level, 0.0f, static_cast<float>(k_ladder.size() - 1));
    const std::size_t i = std::min(static_cast<std::size_t>(l), k_ladder.size() - 2);
    const float t = l - static_cast<float>(i);
    const Rung& a = k_ladder[i];
    const Rung& b = k_ladder[i + 1];
    return {lerp(a.cover, b.cover, t),         lerp(a.density, b.density, t), lerp(a.base, b.base, t),
            lerp(a.thickness, b.thickness, t), lerp(a.wind, b.wind, t),       lerp(a.haze, b.haze, t),
            lerp(a.fog, b.fog, t),             lerp(a.precipitation, b.precipitation, t),
            lerp(a.storms, b.storms, t),       lerp(a.cooler, b.cooler, t)};
}

// -1 to 1: spell `k`'s value (salted) at its start, turning into the
// next one's all through the spell (`u`: 0 to 1 through it), so a front
// takes a spell to come in.
float spell_value(i64 k, float u, u64 salt) {
    const float a = static_cast<float>(storm_unit(k, 0, 0, salt) * 2.0 - 1.0);
    const float b = static_cast<float>(storm_unit(k + 1, 0, 0, salt) * 2.0 - 1.0);
    return lerp(a, b, smooth01(0.0f, 1.0f, u));
}

// A slow wander, -1 to 1: each spell's own swing, and a slower one over
// four spells (whole wet or dry days).
float wander(double spells, u64 salt) {
    const double k = std::floor(spells);
    const double slow = spells / 4.0;
    const double ks = std::floor(slow);
    // (Widened and clipped: two summed spells rarely reach the ends.)
    const float v = 0.65f * spell_value(static_cast<i64>(k), static_cast<float>(spells - k), salt) +
                    0.35f * spell_value(static_cast<i64>(ks), static_cast<float>(slow - ks), salt + 1);
    return std::clamp(1.5f * v, -1.0f, 1.0f);
}

} // namespace

float weather_level(const Weather& w) {
    // From the cover (0 to 3) and, as something starts to fall, from the
    // precipitation (3 to 5), passing from one to the other smoothly.
    const float c = std::isfinite(w.cloud_cover) ? std::clamp(w.cloud_cover, 0.0f, 1.0f) : 0.0f;
    float by_cover = 3.0f;
    for (std::size_t i = 0; i + 1 < 4; ++i) {
        if (c <= k_ladder[i + 1].cover) {
            by_cover = std::max(static_cast<float>(i) + (c - k_ladder[i].cover) /
                                                            (k_ladder[i + 1].cover - k_ladder[i].cover),
                                0.0f);
            break;
        }
    }
    const float p = std::isfinite(w.precipitation) ? std::clamp(w.precipitation, 0.0f, 1.0f) : 0.0f;
    const float by_fall = p <= 0.45f ? 3.0f + p / 0.45f : 4.0f + (p - 0.45f) / 0.55f;
    return std::max(by_cover, lerp(by_cover, by_fall, smooth01(0.0f, 0.05f, p)));
}

StrikeChannel strike_channel(const StormCell& c) {
    const double x = c.x + static_cast<double>(c.ground_at.x);
    const double z = c.z + static_cast<double>(c.ground_at.z);
    const double level = std::isfinite(c.ground) ? static_cast<double>(c.ground) : 0.0;
    const double base = (std::isfinite(c.base) ? static_cast<double>(c.base) : level) + 100.0;
    const double height = std::clamp(base - level, 100.0, 30000.0);
    // (The strike's number mixed again: its own bits already place flash_at.)
    u64 h = c.ground_strike * 0x9E3779B97F4A7C15ull;
    h ^= h >> 29;
    h *= 0xBF58476D1CE4E5B9ull;
    h ^= h >> 32;
    const double ax = (static_cast<double>(h & 0xFFFFFu) / 1048575.0 - 0.5) * 0.4 * height;
    const double az = (static_cast<double>((h >> 20) & 0xFFFFFu) / 1048575.0 - 0.5) * 0.4 * height;
    return {{x, level + height, z}, {x + ax, level, z + az}};
}

DVec3 nearest_on(const StrikeChannel& ch, const DVec3& p) {
    const DVec3 u = ch.foot - ch.top;
    const double a = dot(u, u);
    const double t = a > 1e-9 ? std::clamp(dot(p - ch.top, u) / a, 0.0, 1.0) : 0.0;
    return std::isfinite(t) ? ch.top + u * t : ch.top;
}

DVec3 nearest_of_strike(const StormCell& c, const DVec3& p) {
    const StrikeChannel ch = strike_channel(c);
    const DVec3 low = nearest_on(ch, p);
    const DVec3 in_cloud{ch.top.x, std::isfinite(c.ground_at.y) ? std::max(static_cast<double>(c.ground_at.y), ch.top.y) : ch.top.y,
                         ch.top.z};
    const DVec3 high = nearest_on({ch.top, in_cloud}, p);
    return length_squared(high - p) < length_squared(low - p) ? high : low;
}

float lightning_on_land(std::span<const StormCell> cells, double x, double z) {
    float most = 0.0f;
    for (const StormCell& c : cells) {
        const auto unit = [](float v) { return std::isfinite(v) ? std::clamp(v, 0.0f, 1.0f) : 0.0f; };
        // (A strike kept in its cloud lights the land a quarter as much as one come down.)
        const auto reach = [&](const Vec3& at) {
            const double dx = c.x + static_cast<double>(at.x) - x;
            const double dz = c.z + static_cast<double>(at.z) - z;
            const double d2 = dx * dx + dz * dz;
            if (!std::isfinite(d2)) return 0.0f;
            const double q = d2 / (4000.0 * 4000.0);
            return static_cast<float>(1.0 / (1.0 + q * q));
        };
        // (Each from its own place: the bolt's is not moved by a later strike in the cloud.)
        most = std::max({most, unit(c.ground_flash) * reach(c.ground_at), 0.25f * unit(c.flash) * reach(c.flash_at)});
    }
    return most;
}

LightningLimit::Seen& LightningLimit::seen(std::uint64_t strike) {
    for (Seen& e : m_seen)
        if (e.strike == strike) return e;
    // New: in the place of the one longest unseen (never one seen this frame or the last:
    // there are more places than the cells listed can fill), and shown when the older of the
    // last two shown began a second and more ago.
    Seen* place = &m_seen[0];
    for (Seen& e : m_seen)
        if (std::max(e.in_cloud, e.on_ground) < std::max(place->in_cloud, place->on_ground)) place = &e;
    Seen& e = *place;
    e = {};
    e.strike = strike;
    double* oldest = &m_onsets[0];
    for (double& o : m_onsets)
        if (o < *oldest) oldest = &o;
    if (m_clock - *oldest >= 1.0) {
        *oldest = m_clock;
        e.shown = true;
    } else {
        ++m_held;
    }
    return e;
}

void LightningLimit::step(std::span<StormCell> cells, double seconds) {
    m_clock += std::isfinite(seconds) ? std::clamp(seconds, 0.0, 1.0) : 0.0;
    ++m_frame;
    const auto unit = [](float v) { return std::isfinite(v) ? std::clamp(v, 0.0f, 1.0f) : 0.0f; };
    // A light followed down: never up again, and out for good once it was not there for a
    // frame (another strike took its cell, the cell left the list, the clock went back).
    const auto follow = [&](float& lowest, std::uint64_t& stamp, float now) {
        if (stamp != 0 && stamp + 1 < m_frame) lowest = 0.0f;
        stamp = m_frame;
        lowest = std::min(lowest, now);
        return lowest;
    };
    for (StormCell& c : cells) {
        c.flash = unit(c.flash);
        c.ground_flash = unit(c.ground_flash);
        if (c.strike == 0 || c.flash <= 0.0f) {
            c.flash = 0.0f;
        } else {
            Seen& e = seen(c.strike);
            const float low = follow(e.flash, e.in_cloud, c.flash);
            c.flash = e.shown ? low : 0.0f;
        }
        if (c.ground_strike == 0 || c.ground_flash <= 0.0f) {
            c.ground_flash = 0.0f;
        } else {
            // (Its own light, kept apart from the cell's: the cell's may be a later strike's.)
            Seen& e = seen(c.ground_strike);
            const float low = follow(e.ground, e.on_ground, c.ground_flash);
            c.ground_flash = e.shown ? low : 0.0f;
        }
    }
}

std::uint64_t LightningLimit::bolt(std::span<const std::uint64_t> lit) {
    const auto among = [&](std::uint64_t strike) {
        return strike != 0 && std::find(lit.begin(), lit.end(), strike) != lit.end();
    };
    if (!among(m_bolt)) {
        m_bolt = 0;
        for (const std::uint64_t strike : lit) {
            if (strike == 0) continue;
            const auto e = std::find_if(m_seen.begin(), m_seen.end(), [&](const Seen& x) { return x.strike == strike; });
            if (e != m_seen.end() && e->shown && !e->passed) {
                m_bolt = strike;
                break;
            }
        }
    }
    // The rest lit now are never drawn: one drawn late would be a flash of its own.
    for (Seen& e : m_seen)
        if (e.strike != m_bolt && among(e.strike)) e.passed = true;
    return m_bolt;
}

Weather changing_weather(const Weather& w, double seconds) {
    const float changes = std::isfinite(w.changes) ? std::clamp(w.changes, 0.0f, 1.0f) : 0.0f;
    if (changes <= 0.0f || !std::isfinite(seconds)) return w;
    // (The spells' clock does not depend on `changes`: a change to it
    // swings further or less, never to another spell.)
    const double spells = std::max(seconds, 0.0) / k_spell;
    const float home = weather_level(w);
    // Further towards wet than dry (the ladder's wet half is longer: fair
    // to rain is three steps, fair to clear one).
    const float swing = wander(spells, 20);
    const float level = std::clamp(home + (swing > 0.0f ? 4.0f : 2.0f) * changes * swing, 0.0f, 5.0f);
    const Rung from = rung_at(home);
    const Rung to = rung_at(level);
    Weather o = w;
    // The weather's own values moved by the ladder's steps between, kept in range.
    o.cloud_cover = std::clamp(w.cloud_cover + to.cover - from.cover, 0.0f, 1.0f);
    o.cloud_density = std::clamp(w.cloud_density + to.density - from.density, 0.0f, 1.0f);
    o.cloud_base = std::clamp(w.cloud_base + to.base - from.base, 100.0f, 10000.0f);
    o.cloud_thickness = std::clamp(w.cloud_thickness + to.thickness - from.thickness, 100.0f, 10000.0f);
    o.wind_speed = std::clamp(w.wind_speed + to.wind - from.wind, 0.0f, 200.0f);
    o.haze = std::clamp(w.haze + to.haze - from.haze, 0.0f, 10.0f);
    o.fog_density = std::clamp(w.fog_density + to.fog - from.fog, 0.0f, 1.0f);
    o.precipitation = std::clamp(w.precipitation + to.precipitation - from.precipitation, 0.0f, 1.0f);
    o.storms = std::clamp(w.storms + to.storms - from.storms, 0.0f, 1.0f);
    o.temperature = std::clamp(w.temperature - (to.cooler - from.cooler), -50.0f, 50.0f);
    // The wind veers and backs a little as the spells change.
    o.wind_direction_degrees =
        std::fmod(w.wind_direction_degrees + 40.0f * changes * wander(spells, 30) + 360.0f, 360.0f);
    return o;
}

float storm_rain(const Weather& w, double x, double z, const DVec3& cloud_offset, double seconds) {
    std::array<StormCell, k_storm_cells> cells{}; // (as the sky's list: the same fades)
    const std::size_t n = storm_cells(w, x, z, cloud_offset, seconds, cells);
    float rain = 0.0f;
    for (std::size_t i = 0; i < n; ++i) {
        const StormCell& c = cells[i];
        const float d = static_cast<float>(std::hypot(c.x - x, c.z - z));
        rain = std::max(rain, c.strength * (1.0f - smooth01(0.5f * c.radius, c.radius, d)));
    }
    return rain;
}

SnowHaze snow_haze(const Weather& w, float snow_cover) {
    const float snow = falling(w).snow;
    const float wind = std::isfinite(w.wind_speed) ? std::clamp(w.wind_speed, 0.0f, 200.0f) : 0.0f;
    const float cover = std::isfinite(snow_cover) ? std::clamp(snow_cover, 0.0f, 1.0f) : 0.0f;
    const float base = std::isfinite(w.cloud_base) ? std::clamp(w.cloud_base, 100.0f, 10000.0f) : 1500.0f;
    // Falling: flakes in the air, more of them seen the harder the wind
    // drives them (sight about 3 / density).
    const float falling_snow = snow * (0.0015f + 0.0008f * std::min(wind, 25.0f));
    const float fall_falloff = std::log(2.0f) / (0.5f * base);
    // Rain's haze: sight about 1.7 km in a downpour, and thinning within a few hundred metres
    // of the ground (the rain higher up is the clouds' own, drawn with them: as deep as the
    // snow's, 2.7 optical depths straight up under a thunderhead's 1.5 km base, it hid the
    // storm from anyone standing in its rain; the sky there was the fog's colour).
    const float rain_haze = falling(w).rain * 0.0018f;
    const float rain_falloff = std::log(2.0f) / std::min(0.5f * base, 200.0f);
    // Blown off the ground: a drift tens of metres deep in a gale, of dry
    // snow only (a thawing cover sticks). (The fog thins with height above
    // the weather's ground level, not above the ground under it: a drift kept
    // this deep still shows on hills.)
    const float t = air_temperature(w);
    const float lifted = cover * smooth01(7.0f, 20.0f, wind) * std::clamp(-t / 3.0f, 0.0f, 1.0f);
    const float blown = lifted * 0.012f;
    const float blown_falloff = std::log(2.0f) / 60.0f;
    SnowHaze h;
    h.density = falling_snow + rain_haze + blown;
    h.blown = lifted;
    h.snow = falling_snow;
    h.rain = rain_haze;
    h.drift = blown;
    h.drift_falloff = blown_falloff;
    // (Keeping the depth straight up: harmonic, not a density-weighted rate.)
    h.falloff = h.density > 0.0f
                    ? h.density / (falling_snow / fall_falloff + rain_haze / rain_falloff + blown / blown_falloff)
                    : 0.0f;
    return h;
}

float sea_smoke(const Weather& w) {
    const float wind = std::isfinite(w.wind_speed) ? std::clamp(w.wind_speed, 0.0f, 200.0f) : 0.0f;
    return smooth01(8.0f, 25.0f, -air_temperature(w)) * (1.0f - 0.8f * smooth01(8.0f, 25.0f, wind));
}

} // namespace giant::world
