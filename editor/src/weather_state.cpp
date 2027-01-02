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

namespace {

world::Ground held(const world::Ground& g) {
    const auto unit = [](float v) { return std::isfinite(v) ? std::clamp(v, 0.0f, 1.0f) : 0.0f; };
    return {unit(g.wetness), unit(g.snow_cover), unit(g.ice), unit(g.sea_ice),
            unit(g.rinsed),  unit(g.spotted),    unit(g.frost)};
}

// (The sea's ice is the scene's everywhere: a zone's is its land and ponds'.)
world::Ground over(const world::Ground& a, const world::Ground& b, float share) {
    const auto mix = [share](float from, float to) { return from + (to - from) * share; };
    return {mix(a.wetness, b.wetness), mix(a.snow_cover, b.snow_cover), mix(a.ice, b.ice), a.sea_ice,
            mix(a.rinsed, b.rinsed),   mix(a.spotted, b.spotted),       mix(a.frost, b.frost)};
}

// A scene's zone as shown once there: one that is off has no strength.
world::WeatherZone arrived(world::WeatherZone z) {
    if (!z.enabled) z.strength = 0.0f;
    z.enabled = true;
    return z;
}

world::WeatherZone between(const world::WeatherZone& a, const world::WeatherZone& b, double t) {
    world::WeatherZone z = b;
    const auto f = static_cast<float>(t);
    z.x = a.x + (b.x - a.x) * t;
    z.z = a.z + (b.z - a.z) * t;
    z.radius = a.radius + (b.radius - a.radius) * f;
    z.edge = std::min(a.edge + (b.edge - a.edge) * f, z.radius);
    // (Evenly in what is seen of it, about: see WeatherState::zones_share.)
    const float from = std::cbrt(a.strength), root = from + (std::cbrt(b.strength) - from) * f;
    z.strength = root * root * root;
    const world::Weather base;
    z.weather = world::local_weather(world::blend(world::with_local(base, a.weather), world::with_local(base, b.weather), f));
    return z;
}

} // namespace

void WeatherState::transition_zone(std::string name, double seconds) {
    seconds = std::isfinite(seconds) ? std::clamp(seconds, 0.0, 3600.0) : 0.0;
    for (auto& [n, s] : m_zone_seconds) {
        if (n == name) {
            s = seconds;
            return;
        }
    }
    m_zone_seconds.emplace_back(std::move(name), seconds);
}

void WeatherState::new_zone(const world::WeatherZone& zone) {
    std::erase_if(m_zones_gone, [&](const Gone& g) { return g.is(zone); });
    for (usize i = 0; i < m_zones.size(); ++i) {
        if (m_zones[i].zone.name != zone.name) continue;
        const world::WeatherZone& was = m_tracks[i].target;
        if (was.x != zone.x || was.z != zone.z) m_zones_gone.push_back({zone.name, DVec3{was.x, 0.0, was.z}, m_zones[i].ground});
        m_zones[i].zone.name.clear(); // (no zone's name: the next update makes it)
    }
    std::erase_if(m_zone_ground, [&](const auto& one) { return one.first == zone.name; });
}

void WeatherState::rename_zone(const std::string& from, const world::WeatherZone& renamed) {
    const std::string& to = renamed.name;
    if (from == to) return;
    // Another shown under the new name was taken away since the last update: it is gone, as that would have it.
    for (usize i = 0; i < m_zones.size(); ++i) {
        if (m_zones[i].zone.name != to) continue;
        const world::WeatherZone& was = m_tracks[i].target;
        m_zones_gone.push_back({to, DVec3{was.x, 0.0, was.z}, m_zones[i].ground});
        m_zones[i].zone.name.clear();
    }
    std::erase_if(m_zone_seconds, [&](const auto& one) { return one.first == to; });
    std::erase_if(m_zone_ground, [&](const auto& one) { return one.first == to; });
    // One gone that had this name and place is not this one. (A loaded game's, whose place is not known,
    // is: the game was saved before the rename that is undone now.)
    std::optional<world::Ground> saved;
    std::erase_if(m_zones_gone, [&](const Gone& g) {
        if (!g.is(renamed)) return false;
        if (!g.at) saved = g.ground;
        return true;
    });
    bool shown = false;
    for (usize i = 0; i < m_zones.size(); ++i) {
        if (m_zones[i].zone.name != from) continue;
        m_zones[i].zone.name = to;
        m_tracks[i].target.name = to;
        shown = true;
    }
    if (!shown) { // brought back by an undo since the last update: its ground waits under the name it had
        for (Gone& g : m_zones_gone) {
            if (g.name == from && g.at && g.at->x == renamed.x && g.at->z == renamed.z) g.name = to;
        }
    }
    for (auto& [name, seconds] : m_zone_seconds) {
        if (name == from) name = to;
    }
    for (auto& [name, ground] : m_zone_ground) {
        if (name == from) name = to;
    }
    if (saved) set_zone_ground(to, *saved);
}

void WeatherState::keep_gone_zones(std::span<const std::pair<std::string, world::Ground>> grounds, std::span<const world::WeatherZone> zones) {
    m_zones_gone.clear();
    for (const auto& [name, ground] : grounds) {
        const bool there = std::any_of(zones.begin(), zones.end(), [&](const world::WeatherZone& z) { return z.name == name; });
        if (!there) m_zones_gone.push_back({name, std::nullopt, held(ground)});
    }
}

void WeatherState::change_zone_ground(const std::string& name, std::optional<float> wetness, std::optional<float> snow_cover, std::optional<float> ice) {
    const auto changed = [&](world::Ground g) {
        g.wetness = wetness.value_or(g.wetness);
        g.snow_cover = snow_cover.value_or(g.snow_cover);
        g.ice = ice.value_or(g.ice);
        return held(g);
    };
    for (Zone& z : m_zones) {
        if (z.zone.name != name) continue;
        z.ground = changed(z.ground);
        lay_ground();
    }
    for (auto& [n, ground] : m_zone_ground) {
        if (n == name) ground = changed(ground);
    }
}

double WeatherState::zone_remaining(const std::string& name) const {
    for (usize i = 0; i < m_zones.size(); ++i) {
        if (m_zones[i].zone.name == name) return m_tracks[i].duration > 0.0 ? std::max(m_tracks[i].duration - m_tracks[i].elapsed, 0.0) : 0.0;
    }
    return 0.0;
}

void WeatherState::set_zone_ground(const std::string& name, const world::Ground& ground) {
    for (Zone& z : m_zones) {
        if (z.zone.name == name) {
            z.ground = held(ground);
            lay_ground();
            return;
        }
    }
    std::erase_if(m_zone_ground, [&](const auto& g) { return g.first == name; });
    m_zone_ground.emplace_back(name, held(ground));
}

WeatherState::FallingAt WeatherState::falling_at(double x, double z) const {
    if (!m_dry) return {};
    world::Weather w = *m_dry;
    for (const Zone& zone : m_zones) {
        const float here = world::weather_zone_weight(zone.zone, x, z) * zones_share();
        if (here > 0.0f) w = world::weather_into(w, zone.zone.weather, here);
    }
    w.precipitation = std::max(w.precipitation, world::storm_rain(*m_dry, x, z, m_storm_offset, m_time));
    return {world::falling(w), w.temperature};
}

world::Ground WeatherState::ground_at(double x, double z) const {
    world::Ground g = m_ground;
    for (const Zone& one : m_zones) {
        if (const float share = world::weather_zone_weight(one.zone, x, z) * zones_share(); share > 0.0f) g = over(g, one.ground, share);
    }
    return g;
}

void WeatherState::lay_ground() {
    m_ground_here = m_ground;
    for (const Zone& z : m_zones) {
        if (z.here > 0.0f) m_ground_here = over(m_ground_here, z.ground, z.here);
    }
}

void WeatherState::follow_zones(std::span<const world::WeatherZone> zones, double seconds, bool restart) {
    if (restart) {
        m_zones.clear();
        m_tracks.clear();
        m_zones_gone.clear();
    }
    bool same = zones.size() == m_zones.size();
    for (usize i = 0; same && i < zones.size(); ++i) {
        same = zones[i].name == m_zones[i].zone.name;
        // (Moved to where one of its name stood that is gone: that one, brought back.)
        if (same && !(m_tracks[i].target == zones[i])) {
            same = std::none_of(m_zones_gone.begin(), m_zones_gone.end(), [&](const Gone& g) { return g.is(zones[i]); });
        }
    }
    const auto asked = [this](const std::string& name) -> const double* {
        for (const auto& [n, s] : m_zone_seconds)
            if (n == name) return &s;
        return nullptr;
    };
    if (!same) {
        // Zones made, removed or put in another order: those known go on as they are.
        std::vector<Zone> had = std::move(m_zones);
        std::vector<Track> tracks = std::move(m_tracks);
        m_zones.clear();
        m_tracks.clear();
        for (const world::WeatherZone& z : zones) {
            const auto at = std::find_if(had.begin(), had.end(), [&](const Zone& h) { return h.zone.name == z.name; });
            const auto gone = std::find_if(m_zones_gone.begin(), m_zones_gone.end(), [&](const Gone& g) { return g.is(z); });
            // (Of the same name, but another that stood here before: undone back to that one.)
            const bool back = gone != m_zones_gone.end() && at != had.end() &&
                              (tracks[static_cast<usize>(at - had.begin())].target.x != z.x || tracks[static_cast<usize>(at - had.begin())].target.z != z.z);
            if (at != had.end() && !back) {
                m_tracks.push_back(std::move(tracks[static_cast<usize>(at - had.begin())]));
                m_zones.push_back(std::move(*at));
                m_tracks.back().target.name = z.name; // (its place in the list is found by it)
                m_zones.back().zone.name = z.name;
                had[static_cast<usize>(at - had.begin())].zone.name.clear();
                continue;
            }
            Zone made{arrived(z), {z.weather.wetness, z.weather.snow_cover, z.weather.ice}, 0.0f};
            if (gone != m_zones_gone.end()) {
                made.ground = gone->ground; // (its removal undone)
                m_zones_gone.erase(gone);
            }
            Track track;
            track.target = z;
            track.made = true;
            if (const double* s = asked(z.name); s != nullptr && *s > 0.0) {
                track.from = made.zone;
                track.from.strength = 0.0f;
                track.from_seen = 0.0f;
                track.duration = *s;
                made.zone = track.from;
            }
            m_zones.push_back(std::move(made));
            m_tracks.push_back(std::move(track));
        }
        for (usize i = 0; i < had.size(); ++i) {
            const world::WeatherZone& was = tracks[i].target;
            if (!had[i].zone.name.empty()) m_zones_gone.push_back({had[i].zone.name, DVec3{was.x, 0.0, was.z}, had[i].ground});
        }
        if (m_zones_gone.size() > world::k_max_weather_zones) {
            m_zones_gone.erase(m_zones_gone.begin(), m_zones_gone.end() - static_cast<std::ptrdiff_t>(world::k_max_weather_zones));
        }
    }
    for (auto& [name, ground] : m_zone_ground) {
        for (Zone& z : m_zones)
            if (z.zone.name == name) z.ground = ground;
    }
    m_zone_ground.clear();
    for (usize i = 0; i < zones.size(); ++i) {
        Track& t = m_tracks[i];
        Zone& z = m_zones[i];
        const double* s = asked(zones[i].name);
        // (Asked again with the same end: from here, over the new seconds. One just made is on its way already.)
        if (!(t.target == zones[i]) || (s != nullptr && !t.made)) {
            t.target = zones[i];
            t.elapsed = 0.0;
            t.duration = s != nullptr ? *s : 0.0;
            t.from = z.zone;
            t.from_seen = z.zone.strength > 0.0f ? std::sqrt(z.seen) : 0.0f;
            if (!(t.duration > 0.0)) z.zone = arrived(t.target);
        }
        t.made = false;
        z.seen = 1.0f;
        if (t.duration > 0.0) {
            t.elapsed += seconds;
            if (t.elapsed >= t.duration) {
                t.duration = 0.0;
                z.zone = arrived(t.target);
            } else {
                const world::WeatherZone to = arrived(t.target);
                z.zone = between(t.from, to, t.elapsed / t.duration);
                // (From how much of it was seen, so one turned round half way has no jump in it.)
                const float root = t.from_seen + ((to.strength > 0.0f ? 1.0f : 0.0f) - t.from_seen) * static_cast<float>(t.elapsed / t.duration);
                z.seen = root * root;
            }
        }
    }
    m_zone_seconds.clear();
}

void WeatherState::update(const std::optional<world::Weather>& target, double seconds, const DVec3& camera,
                          u64 scene, std::span<const world::WeatherZone> zones, bool zones_on) {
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
        m_outside.reset();
        m_dry.reset();
        m_base.reset();
        m_storm_rain = 0.0f;
        m_from.reset();
        m_duration = 0.0;
        m_tile = 0.0;
        m_ground = {};
        m_ground_here = {};
        m_zones.clear();
        m_tracks.clear();
        m_zone_seconds.clear();
        m_zone_ground.clear();
        m_zones_gone.clear();
        m_zones_on_asked.reset();
        m_zones_on_left = 0.0;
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
    // The zones the camera is in, over the scene's weather (its clouds' drift and storms stay).
    const bool restart = !m_ground_on || scene != m_scene;
    follow_zones(zones, seconds, restart);
    // Zones on or off: there at once, or over the seconds asked for (asked again: over those, from here).
    if (restart || zones_on != m_zones_on || m_zones_on_asked) {
        m_zones_on_left = restart ? 0.0 : m_zones_on_asked.value_or(0.0);
        m_zones_on = zones_on;
        m_zones_on_asked.reset();
    }
    const float share_to = m_zones_on ? 1.0f : 0.0f;
    if (m_zones_on_left > seconds) {
        m_zones_share += (share_to - m_zones_share) * static_cast<float>(seconds / m_zones_on_left);
        m_zones_on_left -= seconds;
    } else {
        m_zones_share = share_to;
        m_zones_on_left = 0.0;
    }
    world::Weather outside = *m_shown;
    m_dry = outside;
    for (Zone& z : m_zones) {
        z.here = world::weather_zone_weight(z.zone, camera.x, camera.z) * zones_share();
        if (z.here > 0.0f) m_shown = world::weather_into(*m_shown, z.zone.weather, z.here);
    }
    m_shown->precipitation = std::max(m_shown->precipitation, m_storm_rain);
    outside.precipitation = std::max(outside.precipitation, m_storm_rain);
    m_outside = outside;
    m_wind.advance(world::ground_wind(*m_shown), seconds);
    // The ground starts from the scene's start values when weather first
    // shows or the scene is replaced; after that it goes on under what is
    // shown (a new weather blends in over a dry or wet ground as it is).
    if (restart) {
        m_ground = {m_target->wetness, m_target->snow_cover, m_target->ice, m_target->sea_ice};
        m_ground_from = m_ground;
        m_ground_since = 0.0;
        m_ground_on = true;
    } else {
        // (Not a frame's worth added to the last: the sea freezes and thaws by less in a frame than a float
        // near 1 can hold, and at a high frame rate never did. From where it stood, up to two seconds ago.)
        m_ground_since += seconds;
        m_ground = world::weather_ground(m_ground_from, outside, m_ground_since);
        if (m_ground_since >= 2.0) {
            m_ground_from = m_ground;
            m_ground_since = 0.0;
        }
        for (Zone& z : m_zones) {
            world::Weather there = world::with_local(outside, z.zone.weather);
            if (z.here > 0.0f) there.precipitation = std::max(there.precipitation, m_storm_rain);
            z.ground = world::weather_ground(z.ground, there, seconds);
        }
    }
    lay_ground();
    m_scene = scene;
}

void WeatherState::transition_zones_on(double seconds) {
    m_zones_on_asked = std::isfinite(seconds) ? std::clamp(seconds, 0.0, 1e9) : 0.0;
}

void WeatherState::set_time(double seconds) {
    if (std::isfinite(seconds)) m_time = std::clamp(seconds, 0.0, 1e9);
}

void WeatherState::set_ground(const world::Ground& ground) {
    m_ground = held(ground);
    m_ground_from = m_ground;
    m_ground_since = 0.0;
    m_ground_on = true;
    lay_ground();
}

float snow_in_view(float snow_cover, float shelter, bool drawn) {
    if (!drawn || !std::isfinite(snow_cover) || !std::isfinite(shelter)) return 0.0f;
    return std::clamp(snow_cover, 0.0f, 1.0f) * (1.0f - std::clamp(shelter, 0.0f, 1.0f));
}

render::Lighting weather_lighting(const world::Lighting& lighting, const std::optional<world::Weather>& weather,
                                  std::optional<float> daylight, float snow_cover, float height, float stars_out) {
    render::Lighting out = scene_lighting(lighting, daylight);
    if (weather) {
        const world::WeatherLight w = world::weather_light(lighting, *weather, daylight, snow_cover, height, stars_out);
        out.sun_light = w.sun_light;
        out.sky_light = w.sky_light;
        out.ground_light = w.ground_light;
        out.gloom = w.gloom;
        out.aurora = w.aurora;
    }
    return out;
}

namespace {

// A weather's fog with what falls in it, and what of its snow the wind lifts.
struct Fog {
    float density = 0.0f;
    float falloff = 0.0f;
    float blown = 0.0f;
    float dust = 0.0f; // 0 to 1: how much of `density` is dust
    // What falls (optical depth a metre), and the rest as a fog of its own.
    float falling_snow = 0.0f;
    float falling_rain = 0.0f;
    float rest_density = 0.0f;
    float rest_falloff = 0.0f;
};
Fog fog_of(const world::Weather& w, float snow_cover) {
    // fog_density 1: a dense fog, things 15 m away mostly hidden (three optical depths, 0.2/m); the
    // fog preset's 0.6 about 85 m; the haze of the other presets (0.02 to 0.05) about as before.
    // (It went no further than 150 m: no setting gave a thick fog. At 30 m (0.1/m) the PC still
    // showed houses 40 m off: doubled at the top.)
    const float fog_unit = std::clamp(w.fog_density, 0.0f, 1.0f);
    const float fog = fog_unit * 0.02f * (1.0f + 9.0f * fog_unit * fog_unit * fog_unit);
    const float fog_falloff = std::log(2.0f) / std::max(w.fog_height, 1.0f);
    // Snow in the air hides what is far (world::snow_haze: falling snow,
    // thicker in wind, and snow blown off the ground in a gale), laid into
    // the one fog: densities add, and the falloff keeps the sum of their
    // depths straight up (a density-weighted rate let a low layer's steep
    // one squash all the rest down to its height).
    const world::SnowHaze snow = world::snow_haze(w, snow_cover);
    const float dust = world::dust_density(w);
    const float dust_falloff = std::log(2.0f) / world::k_dust_half;
    Fog out;
    out.density = fog + snow.density + dust;
    out.dust = dust > 0.0f ? dust / out.density : 0.0f;
    out.blown = snow.blown;
    out.falling_snow = snow.snow;
    out.falling_rain = snow.rain;
    out.rest_density = fog + snow.drift + dust;
    out.rest_falloff = out.rest_density > 0.0f
                           ? out.rest_density / (fog / fog_falloff + dust / dust_falloff + (snow.drift > 0.0f ? snow.drift / snow.drift_falloff : 0.0f))
                           : fog_falloff;
    out.falloff = out.density > 0.0f
                      ? out.density / (fog / fog_falloff + dust / dust_falloff + (snow.density > 0.0f ? snow.density / snow.falloff : 0.0f))
                      : fog_falloff;
    return out;
}

render::SkyPlace sky_place(const world::Weather& w, const world::Ground& ground) {
    const Fog fog = fog_of(w, ground.snow_cover);
    return {.cloud_cover = w.cloud_cover,
            .cloud_density = w.cloud_density,
            .fog_density = fog.density,
            .fog_falloff = fog.falloff,
            .wetness = ground.wetness,
            .snow_cover = ground.snow_cover,
            .ice = ground.ice,
            .dust = fog.dust,
            .falling_snow = fog.falling_snow,
            .falling_rain = fog.falling_rain,
            .rest_density = fog.rest_density,
            .rest_falloff = fog.rest_falloff};
}

} // namespace

void weather_sky_zones(render::Sky& sky, const WeatherState& weather, const DVec3& camera) {
    sky.zone_count = 0;
    if (!sky.on || !weather.outside() || !(weather.zones_share() > 0.0f)) return;
    const std::span<const WeatherState::Zone> zones = weather.zones();
    std::array<std::pair<double, usize>, world::k_max_weather_zones> near{};
    usize count = 0;
    for (usize i = 0; i < zones.size() && count < near.size(); ++i) {
        const world::WeatherZone& z = zones[i].zone;
        if (!(z.strength > 0.0f)) continue;
        // (Those the camera is in before all, the smallest first.)
        const double off = std::hypot(z.x - camera.x, z.z - camera.z) - static_cast<double>(z.radius);
        near[count++] = {off < 0.0 ? -1.0 / static_cast<double>(z.radius) : off, i};
    }
    if (count == 0) return;
    const auto begin = near.begin(), end = begin + static_cast<std::ptrdiff_t>(count);
    if (count > render::k_max_sky_zones) {
        std::nth_element(begin, begin + render::k_max_sky_zones, end);
        count = render::k_max_sky_zones;
    }
    std::sort(begin, begin + static_cast<std::ptrdiff_t>(count), [](const auto& a, const auto& b) { return a.second < b.second; });
    sky.outside = sky_place(*weather.outside(), weather.scene_ground());
    const float share = weather.zones_share(), share_root = std::cbrt(share);
    for (usize i = 0; i < count; ++i) {
        const WeatherState::Zone& from = zones[near[i].second];
        render::SkyZone& to = sky.zones[i];
        to.x = from.zone.x;
        to.z = from.zone.z;
        to.radius = from.zone.radius;
        to.edge = from.zone.edge;
        to.strength = from.zone.strength * share;
        to.here = sky_place(world::with_local(*weather.outside(), from.zone.weather), from.ground);
        to.cloud_strength = -1.0f; // (as its strength)
        to.bank = 1.0f;
        if (const float seen = from.seen * share_root * share_root; seen < 1.0f) {
            // (Its clouds evenly over a change, not as its cube.)
            to.cloud_strength = seen > 0.0f ? std::min(to.strength / seen, 1.0f) : 0.0f;
            const auto less = [seen](float& here, float outside) { here = outside + (here - outside) * seen; };
            // (Its dust as a share of the fog there is by then.)
            const float all = to.here.fog_density * to.here.dust, before = sky.outside.fog_density * sky.outside.dust;
            less(to.here.fog_density, sky.outside.fog_density);
            to.here.dust = to.here.fog_density > 0.0f ? std::clamp((before + (all - before) * seen) / to.here.fog_density, 0.0f, 1.0f) : 0.0f;
            less(to.here.rest_density, sky.outside.rest_density);
            less(to.here.falling_snow, sky.outside.falling_snow);
            less(to.here.falling_rain, sky.outside.falling_rain);
        }
    }
    sky.zone_count = static_cast<u32>(count);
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
    const world::Falling f = world::falling(w);
    const Fog fog = fog_of(w, ground.snow_cover);
    sky.fog_density = fog.density;
    sky.blown = fog.blown;
    sky.dust = fog.dust;
    sky.dust_color = w.dust_color;
    // Streaming over the ground, as dry snow does (wet sand stays down).
    sky.dust_blown = std::clamp(w.dust, 0.0f, 1.0f) * std::clamp((w.wind_speed - 7.0f) / 13.0f, 0.0f, 1.0f) * (1.0f - std::min(ground.wetness * 4.0f, 1.0f));
    sky.fog_falloff = fog.falloff;
    sky.rain = f.rain;
    sky.snow = f.snow;
    sky.wind = world::wind_velocity(w);
    sky.wetness = ground.wetness;
    sky.snow_cover = ground.snow_cover;
    sky.ice = ground.ice;
    sky.sea_ice = ground.sea_ice;
    sky.sea_smoke = world::sea_smoke(w);
    sky.rinsed = ground.rinsed;
    sky.spotted = ground.spotted;
    sky.frost = ground.frost;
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
