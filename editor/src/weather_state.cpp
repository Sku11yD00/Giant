#include "weather_state.h"

#include "scene_render.h"

#include "giant/world/weather.h"

#include <algorithm>
#include <functional>
#include <array>
#include <cmath>

namespace giant::editor {

void WeatherState::transition(double seconds) {
    m_pending = std::isfinite(seconds) ? std::clamp(seconds, 0.0, 3600.0) : 0.0;
    m_requested = true;
}

double WeatherState::progress() const {
    return m_duration > 0.0 ? std::clamp(m_elapsed / m_duration, 0.0, 1.0) : 1.0;
}

double WeatherState::remaining() const {
    return m_from && m_duration > 0.0 ? std::max(m_duration - m_elapsed, 0.0) : 0.0;
}

double cloud_tile_metres(const world::Weather& weather) {
    return 32000.0 * std::max(static_cast<double>(weather.cloud_scale), 0.03125);
}

void WeatherState::update(const std::optional<world::Weather>& target, double seconds, const DVec3& camera,
                          u64 scene) {
    seconds = std::isfinite(seconds) ? std::clamp(seconds, 0.0, 1.0) : 0.0; // a stall does not jump the weather
    // A change, or a command asking again (the same weather at once ends a blend).
    if (!(target == m_target) || m_requested) {
        m_target = target;
        if (m_pending > 0.0 && m_base && target) {
            m_from = m_base;
            m_duration = m_pending;
            m_elapsed = 0.0;
        } else {
            m_from.reset();
            m_duration = 0.0;
            m_elapsed = 0.0;
        }
        m_pending = 0.0;
        m_requested = false;
    }
    if (!m_target) {
        m_wind.advance(world::ground_wind(world::Weather{}), seconds);
        m_shown.reset();
        m_base.reset();
        m_storm_rain = 0.0f;
        m_from.reset();
        m_duration = 0.0;
        m_tile = 0.0;
        m_ground = {};
        m_ground_on = false;
        m_scene = scene;
        return;
    }
    if (m_from && m_duration > 0.0) {
        m_elapsed += seconds;
        const double t = m_elapsed / m_duration;
        if (t >= 1.0) {
            m_shown = m_target;
            m_from.reset();
            m_duration = 0.0;
        } else {
            m_shown = world::blend(*m_from, *m_target, static_cast<float>(t));
        }
    } else {
        m_shown = m_target;
    }
    m_base = m_shown;
    // Changing on its own, by the weather's clock.
    m_shown = world::changing_weather(*m_base, m_time + seconds); // (the clock as it is after this update)
    // The pattern under the camera is at (camera - offset) / tile: a new
    // tile rescales the offset about the camera so that stays where it is.
    const double tile = cloud_tile_metres(*m_shown);
    if (m_tile > 0.0 && tile != m_tile) {
        const double r = tile / m_tile;
        m_offset = {camera.x - (camera.x - m_offset.x) * r, 0.0, camera.z - (camera.z - m_offset.z) * r};
    }
    m_tile = tile;
    const Vec3 wind = world::wind_velocity(*m_shown);
    m_offset = m_offset + DVec3{wind.x, 0.0, wind.z} * seconds; // doubles: exact for centuries of wind
    m_storm_offset = m_storm_offset + DVec3{wind.x, 0.0, wind.z} * seconds;
    m_time += seconds;
    // A thunderstorm overhead rains on the camera (its own rain over the weather's).
    m_storm_rain = world::storm_rain(*m_shown, camera.x, camera.z, m_storm_offset, m_time);
    if (m_storm_rain > m_shown->precipitation) m_shown->precipitation = m_storm_rain;
    m_wind.advance(world::ground_wind(*m_shown), seconds);
    // The ground starts from the scene's start values when weather first
    // shows or the scene is replaced; after that it goes on under what is
    // shown (a new weather blends in over a dry or wet ground as it is).
    if (!m_ground_on || scene != m_scene) {
        m_ground = {m_target->wetness, m_target->snow_cover, m_target->ice, m_target->sea_ice};
        m_ground_from = m_ground;
        m_ground_since = 0.0;
        m_ground_on = true;
    } else {
        // (Not a frame's worth added to the last: the sea freezes and thaws by less in a frame than a float
        // near 1 can hold, and at a high frame rate never did. From where it stood, up to two seconds ago.)
        m_ground_since += seconds;
        m_ground = world::weather_ground(m_ground_from, *m_shown, m_ground_since);
        if (m_ground_since >= 2.0) {
            m_ground_from = m_ground;
            m_ground_since = 0.0;
        }
    }
    m_scene = scene;
}

void WeatherState::set_time(double seconds) {
    if (std::isfinite(seconds)) m_time = std::clamp(seconds, 0.0, 1e9);
}

void WeatherState::set_ground(const world::Ground& ground) {
    m_ground = {std::clamp(std::isfinite(ground.wetness) ? ground.wetness : 0.0f, 0.0f, 1.0f),
                std::clamp(std::isfinite(ground.snow_cover) ? ground.snow_cover : 0.0f, 0.0f, 1.0f),
                std::clamp(std::isfinite(ground.ice) ? ground.ice : 0.0f, 0.0f, 1.0f),
                std::clamp(std::isfinite(ground.sea_ice) ? ground.sea_ice : 0.0f, 0.0f, 1.0f)};
    m_ground_from = m_ground;
    m_ground_since = 0.0;
    m_ground_on = true;
}

float snow_in_view(float snow_cover, float shelter, bool drawn) {
    if (!drawn || !std::isfinite(snow_cover) || !std::isfinite(shelter)) return 0.0f;
    return std::clamp(snow_cover, 0.0f, 1.0f) * (1.0f - std::clamp(shelter, 0.0f, 1.0f));
}

render::Lighting weather_lighting(const world::Lighting& lighting, const std::optional<world::Weather>& weather,
                                  std::optional<float> daylight, float snow_cover) {
    render::Lighting out = scene_lighting(lighting, daylight);
    if (weather) {
        const world::WeatherLight w = world::weather_light(lighting, *weather, daylight, snow_cover);
        out.sun_light = w.sun_light;
        out.sky_light = w.sky_light;
        out.ground_light = w.ground_light;
        out.gloom = w.gloom;
    }
    return out;
}

render::Sky weather_sky(const world::Lighting& lighting, const std::optional<world::Weather>& weather,
                        const DVec3& cloud_offset, const world::Ground& ground, double time) {
    render::Sky sky;
    if (!weather) {
        return sky;
    }
    const world::Weather& w = *weather;
    sky.on = true;
    // (Above the air the sun shines on after it has set for the ground: the dusk's sky.)
    const float sun = lighting.sun_intensity * world::twilight_share(lighting.sun_elevation_degrees);
    sky.sun_top = world::sun_above_air(lighting) * sun;
    sky.haze = w.haze;
    sky.cloud_cover = w.cloud_cover;
    sky.cloud_density = w.cloud_density;
    sky.high_clouds = w.high_clouds;
    sky.rainbow = w.rainbow;
    sky.aurora = w.aurora;
    // (Heights from the weather's ground level: a mountain map's clouds over its passes.)
    const float level = std::isfinite(w.ground_level) ? std::clamp(w.ground_level, -10000.0f, 10000.0f) : 0.0f;
    sky.cloud_base = level + w.cloud_base;
    sky.cloud_top = level + w.cloud_base + w.cloud_thickness;
    sky.fog_floor = level;
    sky.cloud_tile = static_cast<float>(cloud_tile_metres(w));
    sky.cloud_offset = cloud_offset;
    // fog_density 1: a dense fog, things 15 m away mostly hidden (three optical depths, 0.2/m); the
    // fog preset's 0.6 about 85 m; the haze of the other presets (0.02 to 0.05) about as before.
    // (It went no further than 150 m: no setting gave a thick fog. At 30 m (0.1/m) the PC still
    // showed houses 40 m off: doubled at the top.)
    const float fog_unit = std::clamp(w.fog_density, 0.0f, 1.0f);
    const float fog = fog_unit * 0.02f * (1.0f + 9.0f * fog_unit * fog_unit * fog_unit);
    const float fog_falloff = std::log(2.0f) / std::max(w.fog_height, 1.0f);
    const world::Falling f = world::falling(w);
    // Snow in the air hides what is far (world::snow_haze: falling snow,
    // thicker in wind, and snow blown off the ground in a gale), laid into
    // the one fog: densities add, and the falloff keeps the sum of their
    // depths straight up (a density-weighted rate let a low layer's steep
    // one squash all the rest down to its height).
    const world::SnowHaze snow = world::snow_haze(w, ground.snow_cover);
    sky.fog_density = fog + snow.density;
    sky.blown = snow.blown;
    sky.fog_falloff = sky.fog_density > 0.0f
                          ? sky.fog_density / (fog / fog_falloff + (snow.density > 0.0f ? snow.density / snow.falloff : 0.0f))
                          : fog_falloff;
    sky.rain = f.rain;
    sky.snow = f.snow;
    sky.wind = world::wind_velocity(w);
    sky.wetness = ground.wetness;
    sky.snow_cover = ground.snow_cover;
    sky.ice = ground.ice;
    sky.sea_ice = ground.sea_ice;
    sky.sea_smoke = world::sea_smoke(w);
    sky.time = time;
    return sky;
}

float weather_storms(render::Sky& sky, const std::optional<world::Weather>& weather, const DVec3& storm_offset,
                     const DVec3& camera, double time, const std::function<double(double, double)>& ground,
                     world::LightningLimit* limit, double seconds) {
    sky.storm_count = 0;
    sky.bolt_light = 0.0f;
    sky.billow_offset = storm_offset; // (the wind's carry, never rescaled: billows keep their size and place)
    if (!weather || !sky.on) return 0.0f;
    std::array<world::StormCell, render::k_max_storms> cells{};
    const std::size_t n = world::storm_cells(*weather, camera.x, camera.z, storm_offset, time, cells);
    if (limit != nullptr) limit->step(std::span<world::StormCell>(cells.data(), n), seconds);
    // The bolt drawn: the one that lights the land here most (the brightest, the nearest).
    std::size_t drawn = n;
    float best = 0.0f;
    std::array<std::uint64_t, render::k_max_storms> lit{};
    std::size_t lit_count = 0;
    for (std::size_t i = 0; i < n; ++i) {
        const world::StormCell& c = cells[i];
        render::StormCloud& o = sky.storms[i];
        o.center = {c.x, 0.0, c.z};
        o.radius = c.radius;
        o.base = c.base;
        o.top = c.top;
        o.anvil = c.anvil;
        o.strength = c.strength;
        o.flash = c.flash;
        o.flash_at = c.flash_at;
        if (!(c.ground_flash > 0.0f) || c.ground_strike == 0) continue;
        world::StormCell grounded = c;
        grounded.flash = 0.0f;
        const float here = world::lightning_on_land(std::span<const world::StormCell>(&grounded, 1), camera.x, camera.z);
        lit[lit_count++] = c.ground_strike;
        if (here > best) {
            best = here;
            drawn = i;
            std::swap(lit[0], lit[lit_count - 1]);
        }
    }
    if (limit != nullptr && lit_count > 0) {
        // (The limit's choice: the one drawn before while it lasts, never one come late.)
        const std::uint64_t strike = limit->bolt(std::span<const std::uint64_t>(lit.data(), lit_count));
        drawn = n;
        for (std::size_t i = 0; i < n; ++i)
            if (strike != 0 && cells[i].ground_strike == strike && cells[i].ground_flash > 0.0f) drawn = i;
    }
    if (drawn < n) {
        const world::StormCell& c = cells[drawn];
        const float bolt = std::clamp(c.ground_flash, 0.0f, 1.0f);
        world::StrikeChannel ch = world::strike_channel(c);
        if (ground) {
            // Down to the land found under its foot, where there is any.
            const double h = ground(ch.foot.x, ch.foot.z);
            if (std::isfinite(h)) ch.foot.y = std::clamp(h, ch.foot.y - 5000.0, ch.top.y - 50.0);
        }
        sky.bolt_top = ch.top;
        sky.bolt_foot = ch.foot;
        sky.bolt_light = bolt * bolt; // (a stroke's light falls off faster than the cloud's glow)
        sky.bolt_seed = static_cast<u32>(c.ground_strike ^ (c.ground_strike >> 32));
    }
    sky.storm_count = static_cast<u32>(n);
    return world::lightning_on_land(std::span<const world::StormCell>(cells.data(), n), camera.x, camera.z);
}

} // namespace giant::editor
