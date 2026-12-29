// Weather: presets, blending, checks, saving, and the light it gives.
#include "giant/world/clock.h"
#include "giant/world/weather.h"
#include "giant/world/wind.h"

#include "giant_test.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <utility>
#include <cstdio>
#include <string>

using namespace giant;
using namespace giant::world;

GIANT_TEST("weather: presets are valid and differ, unknown names are none") {
    for (const std::string_view name : weather_preset_names()) {
        const std::optional<Weather> w = weather_preset(name);
        GIANT_CHECK(w.has_value() && !check_weather(*w).has_value());
    }
    GIANT_CHECK(!weather_preset("hail of frogs").has_value());
    GIANT_CHECK(weather_preset("clear")->cloud_cover == 0.0f);
    GIANT_CHECK(weather_preset("overcast")->cloud_cover > 0.9f);
    GIANT_CHECK(weather_preset("storm")->precipitation > 0.0f);
    GIANT_CHECK(weather_preset("fog")->fog_density > weather_preset("clear")->fog_density);
}

GIANT_TEST("weather: blends value by value, the wind turning the short way") {
    Weather a = *weather_preset("clear");
    Weather b = *weather_preset("storm");
    GIANT_CHECK(blend(a, b, 0.0f) == a);
    GIANT_CHECK(blend(a, b, 1.0f) == b);
    GIANT_CHECK(blend(a, b, 7.0f) == b); // clamped
    const Weather half = blend(a, b, 0.5f);
    GIANT_CHECK(std::fabs(half.cloud_cover - 0.5f) < 1e-6f);
    GIANT_CHECK(!check_weather(half).has_value());
    a.wind_direction_degrees = 350.0f;
    b.wind_direction_degrees = 10.0f;
    const float d = blend(a, b, 0.5f).wind_direction_degrees;
    GIANT_CHECK(std::fabs(d) < 1e-3f || std::fabs(d - 360.0f) < 1e-3f); // through north, not south
    a.fog_height = 50.0f;
    b.fog_height = 5000.0f;
    GIANT_CHECK(std::fabs(blend(a, b, 0.5f).fog_height - 500.0f) < 0.5f);
}

GIANT_TEST("weather: checks ranges; wind blows where it says") {
    Weather w;
    GIANT_CHECK(!check_weather(w).has_value());
    w.cloud_cover = 1.5f;
    GIANT_CHECK(check_weather(w).has_value());
    w = Weather{};
    w.fog_height = 0.0f;
    GIANT_CHECK(check_weather(w).has_value());
    w = Weather{};
    w.haze = NAN;
    GIANT_CHECK(check_weather(w).has_value());
    w = Weather{};
    w.wind_direction_degrees = 90.0f; // east
    w.wind_speed = 5.0f;
    const Vec3 v = wind_velocity(w);
    GIANT_CHECK(std::fabs(v.x - 5.0f) < 1e-4f && std::fabs(v.z) < 1e-4f);
    w.wind_direction_degrees = 0.0f; // north: -Z
    GIANT_CHECK(wind_velocity(w).z < -4.99f);
}

GIANT_TEST("weather: the sun reddens low and in haze; clouds grey the sky") {
    const Vec3 high = air_transmittance(80.0f, 1.0f);
    const Vec3 low = air_transmittance(3.0f, 1.0f);
    GIANT_CHECK(high.x > 0.8f && high.x > high.z);           // blue scatters most
    GIANT_CHECK(low.x < high.x && low.z / low.x < high.z / high.x); // redder low down
    GIANT_CHECK(air_transmittance(30.0f, 8.0f).y < air_transmittance(30.0f, 0.5f).y);
    Lighting l;
    Weather clear = *weather_preset("clear");
    Weather overcast = *weather_preset("overcast");
    const WeatherLight a = weather_light(l, clear);
    const WeatherLight b = weather_light(l, overcast);
    // Clear: the sky is blue; overcast: nearly grey.
    GIANT_CHECK(a.sky_light.z > a.sky_light.x * 2.0f);
    GIANT_CHECK(b.sky_light.z < b.sky_light.x * 1.4f);
    GIANT_CHECK(b.ground_light.y < a.ground_light.y);
    // The scene's sun colour is the sun's on the ground on a clear day, not reddened a
    // second time on the way down (noon came out cream): through clean air at 60 degrees
    // it is the scene's own, above the air bluer, lower down redder.
    Weather clean = clear;
    clean.haze = 1.0f;
    l.sun_elevation_degrees = 60.0f;
    const Vec3 noon = weather_light(l, clean).sun_light;
    GIANT_CHECK(std::fabs(noon.x - l.sun_color.x * l.sun_intensity) < 1e-3f);
    GIANT_CHECK(std::fabs(noon.z - l.sun_color.z * l.sun_intensity) < 1e-3f);
    const Vec3 top = sun_above_air(l);
    GIANT_CHECK(top.z / top.x > l.sun_color.z / l.sun_color.x && top.x > l.sun_color.x);
    l.sun_elevation_degrees = 10.0f;
    const Vec3 evening = weather_light(l, clean).sun_light;
    GIANT_CHECK(evening.z / evening.x < noon.z / noon.x * 0.6f);
    // Gloom: none under a clear or a fair sky, some under an overcast, a storm most
    // (about a stop), and none at night.
    l.sun_elevation_degrees = 50.0f;
    GIANT_CHECK(weather_light(l, clear).gloom == 0.0f);
    GIANT_CHECK(weather_light(l, *weather_preset("fair")).gloom < 0.03f);
    // Snow on the ground holds the day lighter, by how much lies; not the night; no number is none.
    GIANT_CHECK(std::abs(weather_light(l, clear, std::nullopt, 1.0f).gloom + k_snow_lift_clear) < 1e-5f);
    GIANT_CHECK(std::abs(weather_light(l, clear, std::nullopt, 0.5f).gloom + 0.5f * k_snow_lift_clear) < 1e-5f);
    GIANT_CHECK(weather_light(l, clear, 0.0f, 1.0f).gloom == 0.0f);
    GIANT_CHECK(weather_light(l, clear, std::nullopt, std::nanf("")).gloom == 0.0f);
    GIANT_CHECK(weather_light(l, clear, std::nullopt, 7.0f).gloom >= -k_snow_lift - 1e-5f);
    const float dull = weather_light(l, overcast).gloom;
    const float stormy = weather_light(l, *weather_preset("storm")).gloom;
    GIANT_CHECK(dull > 0.25f && dull < 0.6f);
    // More under a shut deck, where the meter has snow and sky alike mid grey; a storm's snow is held darker than a dull day's.
    const float dull_snow = weather_light(l, overcast, std::nullopt, 1.0f).gloom;
    GIANT_CHECK(dull_snow < -k_snow_lift_clear && dull_snow >= -k_snow_lift && weather_light(l, *weather_preset("storm"), std::nullopt, 1.0f).gloom > dull_snow + 0.5f);
    GIANT_CHECK(stormy > 0.9f && stormy <= 1.0f);
    // Night: no sun.
    l.sun_elevation_degrees = -20.0f;
    GIANT_CHECK(weather_light(l, clear).sun_light.y == 0.0f);
    GIANT_CHECK(weather_light(l, *weather_preset("storm")).gloom < 0.06f);
}

GIANT_TEST("weather: saved with scenes and worlds, strictly") {
    Scene scene;
    GIANT_CHECK(save_scene(scene).find("\"weather\"") == std::string::npos); // none: not written
    scene.weather = *weather_preset("storm");
    scene.weather->wind_direction_degrees = -45.5f;
    Scene loaded;
    GIANT_CHECK(!load_scene(save_scene(scene), loaded).has_value());
    GIANT_CHECK(loaded.weather == scene.weather);
    Scene copy = scene;
    GIANT_CHECK(copy.weather == scene.weather);
    WorldIndex world;
    world.weather = scene.weather;
    WorldIndex back;
    GIANT_CHECK(!load_world_index(save_world_index(world), back).has_value());
    GIANT_CHECK(back.weather == world.weather);
    std::string text = save_scene(scene);
    std::string bad = text;
    bad.replace(bad.find("\"cloud_cover\": 1"), 16, "\"cloud_cover\": 2");
    GIANT_CHECK(load_scene(bad, loaded).has_value());
    std::string unknown = text;
    unknown.replace(unknown.find("\"haze\""), 6, "\"hazy\"");
    GIANT_CHECK(load_scene(unknown, loaded).has_value());
}

GIANT_TEST("weather: the rainbow is a value of its own: whole by default, checked, blended and saved") {
    const Weather plain;
    GIANT_CHECK(plain.rainbow == 1.0f);
    for (const std::string_view name : weather_preset_names()) {
        GIANT_CHECK(weather_preset(name)->rainbow == 1.0f); // (where rain meets sun is the sky's business, not a preset's)
    }
    Weather a = plain, b = plain;
    a.rainbow = 0.0f;
    GIANT_CHECK(blend(a, b, 0.0f).rainbow == 0.0f && blend(a, b, 1.0f).rainbow == 1.0f);
    GIANT_CHECK(std::abs(blend(a, b, 0.25f).rainbow - 0.25f) < 1e-6f);
    Weather bad = plain;
    for (const float v : {-0.1f, 1.1f, std::numeric_limits<float>::quiet_NaN(), std::numeric_limits<float>::infinity()}) {
        bad.rainbow = v;
        GIANT_CHECK(check_weather(bad).has_value());
    }
    GIANT_CHECK(!check_weather(a).has_value());
    Scene scene;
    scene.weather = plain;
    scene.weather->rainbow = 0.25f;
    Scene loaded;
    GIANT_CHECK(!load_scene(save_scene(scene), loaded).has_value());
    GIANT_CHECK(loaded.weather.has_value() && loaded.weather->rainbow == 0.25f);
    // A scene saved before there was one has the default's.
    std::string old = save_scene(scene);
    const usize at = old.find("\"rainbow\"");
    GIANT_CHECK(at != std::string::npos);
    if (at != std::string::npos) {
        old.erase(at, old.find(',', at) - at + 1);
        Scene before;
        GIANT_CHECK(!load_scene(old, before).has_value());
        GIANT_CHECK(before.weather.has_value() && before.weather->rainbow == 1.0f);
    }
}

GIANT_TEST("weather: the aurora is a value of its own: none by default, checked, blended and saved") {
    const Weather plain;
    GIANT_CHECK(plain.aurora == 0.0f);
    for (const std::string_view name : weather_preset_names()) {
        GIANT_CHECK((weather_preset(name)->aurora == 0.0f) == (name != "arctic")); // (the night sky's business; the arctic's alone)
    }
    Weather a = plain, b = plain;
    b.aurora = 1.0f;
    GIANT_CHECK(blend(a, b, 0.0f).aurora == 0.0f && blend(a, b, 1.0f).aurora == 1.0f);
    GIANT_CHECK(std::abs(blend(a, b, 0.25f).aurora - 0.25f) < 1e-6f);
    Weather bad = plain;
    for (const float v : {-0.1f, 1.1f, std::numeric_limits<float>::quiet_NaN(), std::numeric_limits<float>::infinity()}) {
        bad.aurora = v;
        GIANT_CHECK(check_weather(bad).has_value());
    }
    GIANT_CHECK(!check_weather(b).has_value());
    Scene scene;
    scene.weather = plain;
    scene.weather->aurora = 0.75f;
    Scene loaded;
    GIANT_CHECK(!load_scene(save_scene(scene), loaded).has_value());
    GIANT_CHECK(loaded.weather.has_value() && loaded.weather->aurora == 0.75f);
    // A scene saved before there was one has none.
    std::string old = save_scene(scene);
    const usize at = old.find("\"aurora\"");
    GIANT_CHECK(at != std::string::npos);
    if (at != std::string::npos) {
        old.erase(at, old.find(',', at) - at + 1);
        Scene before;
        GIANT_CHECK(!load_scene(old, before).has_value());
        GIANT_CHECK(before.weather.has_value() && before.weather->aurora == 0.0f);
    }
}

GIANT_TEST("weather: high clouds are a value of their own: on by default, few on a clear day, checked, blended and saved") {
    const Weather plain;
    GIANT_CHECK(plain.high_clouds > 0.0f && plain.high_clouds <= 1.0f); // (there by default)
    const Weather clear = *weather_preset("clear");
    GIANT_CHECK(clear.high_clouds > 0.0f && clear.high_clouds < plain.high_clouds); // (a few wisps, not a bare backdrop)
    for (const std::string_view name : weather_preset_names()) {
        const Weather w = *weather_preset(name);
        GIANT_CHECK(w.high_clouds >= 0.0f && w.high_clouds <= 1.0f);
    }
    Weather a = plain, b = plain;
    a.high_clouds = 0.0f;
    b.high_clouds = 1.0f;
    GIANT_CHECK(blend(a, b, 0.0f).high_clouds == 0.0f);
    GIANT_CHECK(std::abs(blend(a, b, 0.25f).high_clouds - 0.25f) < 1e-6f);
    GIANT_CHECK(blend(a, b, 1.0f).high_clouds == 1.0f);
    Weather bad = plain;
    for (const float v : {-0.1f, 1.1f, std::numeric_limits<float>::quiet_NaN(), std::numeric_limits<float>::infinity()}) {
        bad.high_clouds = v;
        GIANT_CHECK(check_weather(bad).has_value());
    }
    GIANT_CHECK(!check_weather(a).has_value() && !check_weather(b).has_value());
    Scene scene;
    scene.weather = plain;
    scene.weather->high_clouds = 0.75f;
    Scene loaded;
    GIANT_CHECK(!load_scene(save_scene(scene), loaded).has_value());
    GIANT_CHECK(loaded.weather.has_value() && loaded.weather->high_clouds == 0.75f);
    // A scene saved before there were any has the default's.
    std::string old = save_scene(scene);
    const usize at = old.find("\"high_clouds\"");
    GIANT_CHECK(at != std::string::npos);
    if (at != std::string::npos) {
        const usize end = old.find(',', at);
        old.erase(at, end - at + 1);
        Scene before;
        GIANT_CHECK(!load_scene(old, before).has_value());
        GIANT_CHECK(before.weather.has_value() && before.weather->high_clouds == plain.high_clouds);
        std::string over = save_scene(scene);
        over.replace(over.find("\"high_clouds\": 0.75"), 19, "\"high_clouds\": 1.75");
        GIANT_CHECK(load_scene(over, before).has_value());
    }
}

GIANT_TEST("weather: rain or snow by temperature; the ground wets, dries, is covered and thaws") {
    Weather w;
    w.precipitation = 0.8f;
    w.temperature = 10.0f;
    GIANT_CHECK(falling(w).rain == 0.8f && falling(w).snow == 0.0f);
    w.temperature = -5.0f;
    GIANT_CHECK(falling(w).rain == 0.0f && falling(w).snow == 0.8f);
    w.temperature = 0.5f; // sleet: some of each, adding up
    const Falling sleet = falling(w);
    GIANT_CHECK(sleet.rain > 0.0f && sleet.snow > 0.0f && std::fabs(sleet.rain + sleet.snow - 0.8f) < 1e-6f);
    GIANT_CHECK(weather_preset("snow")->snow_cover == 1.0f && falling(*weather_preset("snow")).snow > 0.0f);
    GIANT_CHECK(falling(*weather_preset("rain")).rain > 0.0f && falling(*weather_preset("clear")).rain == 0.0f);

    // Rain: wet within minutes; then dry: drier within the hour.
    Weather rain = *weather_preset("rain");
    rain.precipitation = 1.0f;
    Ground g;
    g = weather_ground(g, rain, 600.0);
    GIANT_CHECK(g.wetness > 0.8f && g.snow_cover == 0.0f);
    // (Under a minute of hard rain lays most of the surface's film: wetness a quarter.)
    GIANT_CHECK(weather_ground({}, rain, 45.0).wetness > 0.25f);
    const Weather sun = *weather_preset("clear");
    const Ground dried = weather_ground(g, sun, 3600.0);
    GIANT_CHECK(dried.wetness < 0.4f * g.wetness);
    // Any step size gives about the same.
    Ground steps = g;
    for (int i = 0; i < 3600; ++i) steps = weather_ground(steps, sun, 1.0);
    GIANT_CHECK(std::fabs(steps.wetness - dried.wetness) < 1e-3f);
    // Snow covers in a quarter of an hour (the preset's half-strength snow: 16 minutes) and stays while cold.
    Weather snow = *weather_preset("snow");
    Ground s = weather_ground({}, snow, 3600.0);
    GIANT_CHECK(s.snow_cover > 0.7f && s.wetness == 0.0f);
    snow.precipitation = 0.0f;
    GIANT_CHECK(weather_ground(s, snow, 7200.0).snow_cover == s.snow_cover);
    // Warm: it melts, wetting the ground.
    Weather thaw = sun;
    thaw.temperature = 10.0f;
    const Ground melted = weather_ground(s, thaw, 1200.0);
    GIANT_CHECK(melted.snow_cover < 0.2f * s.snow_cover && melted.wetness > 0.5f);
    // Thawing too: one big step and many small ones agree.
    Ground thaw_steps = s;
    for (int i = 0; i < 3600; ++i) thaw_steps = weather_ground(thaw_steps, thaw, 1.0);
    const Ground thaw_once = weather_ground(s, thaw, 3600.0);
    GIANT_CHECK(std::fabs(thaw_steps.wetness - thaw_once.wetness) < 0.01f &&
                std::fabs(thaw_steps.snow_cover - thaw_once.snow_cover) < 0.01f);
    // A drizzle on a warm day keeps the ground damp, not soaked.
    Weather drizzle = sun;
    drizzle.temperature = 20.0f;
    drizzle.precipitation = 0.01f;
    const Ground damp = weather_ground({0.3f, 0.0f}, drizzle, 6.0 * 3600.0);
    GIANT_CHECK(damp.wetness < 0.3f);
    // Ice: still water freezes over in about an hour at -10 degrees, more
    // slowly just under 0, not at all above; it thaws in a couple of hours at 10.
    Weather frost = sun;
    frost.temperature = -10.0f;
    GIANT_CHECK(std::fabs(weather_ground({}, frost, 1800.0).ice - 0.5f) < 0.01f);
    GIANT_CHECK(weather_ground({}, frost, 3700.0).ice == 1.0f);
    frost.temperature = -1.0f;
    GIANT_CHECK(weather_ground({}, frost, 3600.0).ice < 0.15f);
    GIANT_CHECK(weather_ground({}, sun, 86400.0).ice == 0.0f);
    const Ground thawed = weather_ground({0.0f, 0.0f, 1.0f}, thaw, 3600.0);
    GIANT_CHECK(thawed.ice > 0.4f && thawed.ice < 0.6f);
    GIANT_CHECK(weather_ground({0.0f, 0.0f, 1.0f}, thaw, 7300.0).ice == 0.0f);
    GIANT_CHECK(weather_preset("blizzard")->ice == 1.0f && weather_preset("clear")->ice == 0.0f);
    // Nothing for no time or a bad step.
    GIANT_CHECK(weather_ground(s, thaw, 0.0) == s && weather_ground(s, thaw, std::nan("")) == s);
    // The new fields are checked and saved.
    Weather bad;
    bad.temperature = 80.0f;
    GIANT_CHECK(check_weather(bad).has_value());
    bad = Weather{};
    bad.snow_cover = 1.5f;
    GIANT_CHECK(check_weather(bad).has_value());
    Scene scene;
    scene.weather = *weather_preset("blizzard");
    scene.weather->wetness = 0.25f;
    scene.weather->ice = 0.4f;
    Scene loaded;
    GIANT_CHECK(!load_scene(save_scene(scene), loaded).has_value() && loaded.weather == scene.weather);
}

GIANT_TEST("weather: rain rinses what stands out, its drops dry to spots, frost comes and goes with the cold") {
    Weather rain = *weather_preset("rain");
    rain.precipitation = 1.0f;
    rain.temperature = 12.0f;
    const Weather sun = *weather_preset("clear");
    // Ten minutes of hard rain rinses most of it; two dry days dirty it again.
    const Ground wet = weather_ground({}, rain, 600.0);
    GIANT_CHECK(wet.rinsed > 0.6f && wet.spotted == 0.0f && wet.frost == 0.0f);
    GIANT_CHECK(weather_ground({}, rain, 3600.0).rinsed > 0.99f);
    const Ground dry = weather_ground(wet, sun, 3600.0);
    GIANT_CHECK(dry.rinsed > 0.9f * wet.rinsed);
    GIANT_CHECK(weather_ground(wet, sun, 2.0 * 86400.0).rinsed < 0.45f * wet.rinsed);
    // Drying in the open leaves spots (a soaked surface about half), not while it rains; the next
    // rain rinses them; a week wears them down.
    GIANT_CHECK(dry.spotted > 0.25f && dry.spotted <= 0.5f);
    Ground spotted = dry;
    spotted.wetness = 0.0f;
    GIANT_CHECK(weather_ground(spotted, rain, 600.0).spotted < 0.2f * spotted.spotted);
    GIANT_CHECK(weather_ground(spotted, sun, 7.0 * 86400.0).spotted < 0.5f * spotted.spotted);
    // Any step size gives about the same.
    Ground steps = wet;
    for (int i = 0; i < 3600; ++i) steps = weather_ground(steps, sun, 1.0);
    GIANT_CHECK(std::fabs(steps.spotted - dry.spotted) < 0.01f && std::fabs(steps.rinsed - dry.rinsed) < 1e-3f);
    // Frost: about ten minutes at -5, faster colder, none above 0; it melts in about a minute at 10.
    Weather cold = sun;
    cold.temperature = -5.0f;
    const Ground frosted = weather_ground({}, cold, 600.0);
    GIANT_CHECK(frosted.frost > 0.6f && frosted.frost < 0.7f);
    cold.temperature = -20.0f;
    GIANT_CHECK(weather_ground({}, cold, 600.0).frost > 0.95f);
    Weather warm = sun;
    warm.temperature = 2.0f;
    GIANT_CHECK(weather_ground({}, warm, 3600.0).frost == 0.0f); // (none grows above 0)
    warm.temperature = 10.0f;
    GIANT_CHECK(weather_ground(frosted, warm, 120.0).frost < 0.2f * frosted.frost);
    // Kept in range from bad starts.
    const Ground bad = weather_ground({0.0f, 0.0f, 0.0f, 0.0f, 7.0f, -2.0f, std::nanf("")}, rain, 10.0);
    GIANT_CHECK(bad.rinsed <= 1.0f && bad.spotted >= 0.0f && bad.frost == 0.0f);
    const Ground nan_wet = weather_ground({std::nanf(""), std::nanf(""), std::nanf("")}, sun, 600.0);
    GIANT_CHECK(std::isfinite(nan_wet.wetness) && std::isfinite(nan_wet.spotted) && std::isfinite(nan_wet.ice));
    // Snow melting away does not hold the spots back (it never reaches exactly 0 as it melts).
    Weather thaw = sun;
    thaw.temperature = 8.0f;
    const Ground slush = weather_ground({0.8f, 0.05f}, thaw, 4.0 * 3600.0);
    GIANT_CHECK(slush.spotted > 0.2f);
}

GIANT_TEST("weather: the wind near the ground it blows half the clouds' wind, gustier in a storm") {
    const Wind calm = ground_wind(*weather_preset("clear"));
    const Wind storm = ground_wind(*weather_preset("storm"));
    GIANT_CHECK(std::abs(length(calm.velocity) - 0.5f * weather_preset("clear")->wind_speed) < 1e-4f);
    GIANT_CHECK(length(storm.velocity) > 3.0f * length(calm.velocity));
    GIANT_CHECK(storm.gustiness > calm.gustiness && storm.gustiness <= 1.0f);
    // Along the clouds' wind (east here).
    Weather east;
    east.wind_direction_degrees = 90.0f;
    GIANT_CHECK(ground_wind(east).velocity.x > 0.0f && std::abs(ground_wind(east).velocity.z) < 1e-4f);
    Weather broken;
    broken.wind_speed = NAN;
    GIANT_CHECK(ground_wind(broken).velocity == Vec3{});
}

GIANT_TEST("weather: thunderstorms stand round the horizon, carried by the wind, nearest first") {
    std::array<StormCell, 12> cells{};
    Weather w = *weather_preset("thunderheads");
    GIANT_CHECK(storm_cells(*weather_preset("fair"), 0.0, 0.0, {}, 100.0, cells) == 0); // storms 0: none
    const std::size_t n = storm_cells(w, 0.0, 0.0, {}, 1000.0, cells);
    GIANT_CHECK(n > 0 && n <= cells.size());
    double last = 0.0;
    for (std::size_t i = 0; i < n; ++i) {
        const StormCell& c = cells[i];
        const double d = std::hypot(c.x, c.z);
        GIANT_CHECK(d >= last && d <= k_storm_reach);
        last = d;
        GIANT_CHECK(c.strength > 0.0f && c.strength <= 1.0f);
        GIANT_CHECK(c.top > c.base && c.anvil >= c.radius && c.radius >= 3500.0f);
        GIANT_CHECK(c.flash >= 0.0f && c.flash <= 1.0f);
    }
    // The same again (no state); the wind carries them all alike.
    std::array<StormCell, 12> again{};
    GIANT_CHECK(storm_cells(w, 0.0, 0.0, {}, 1000.0, again) == n && again[0].x == cells[0].x);
    std::array<StormCell, 12> carried{};
    const DVec3 offset{5000.0, 0.0, -3000.0};
    GIANT_CHECK(storm_cells(w, 5000.0, -3000.0, offset, 1000.0, carried) == n);
    GIANT_CHECK(std::abs(carried[0].x - (cells[0].x + 5000.0)) < 1e-6 && std::abs(carried[0].z - (cells[0].z - 3000.0)) < 1e-6);
    // More storms with a higher setting; lightning flashes now and then.
    w.storms = 0.2f;
    std::array<StormCell, 32> few{};
    Weather many_w = w;
    many_w.storms = 1.0f;
    std::array<StormCell, 32> many{};
    GIANT_CHECK(storm_cells(w, 0.0, 0.0, {}, 1000.0, few) < storm_cells(many_w, 0.0, 0.0, {}, 1000.0, many));
    int flashes = 0;
    for (int k = 0; k < 2000; ++k) {
        std::array<StormCell, 12> now{};
        const std::size_t m = storm_cells(many_w, 0.0, 0.0, {}, 2000.0 + k * 0.05, now);
        for (std::size_t i = 0; i < m; ++i) {
            flashes += now[i].flash > 0.3f ? 1 : 0;
            // A strike has a number of its own while it is lit, none when dark.
            GIANT_CHECK((now[i].strike != 0) == (now[i].flash > 0.0f));
        }
    }
    GIANT_CHECK(flashes > 0);
    {
        // Each strike is named from the step it is first lit (the newest lit is the one
        // named), keeps its place while it is the newest, and some come down to the ground.
        std::uint64_t last_strike = 0;
        Vec3 at{};
        int strikes = 0, grounded = 0, moved = 0;
        for (int k = 0; k < 60000; ++k) {
            std::array<StormCell, 1> now{};
            if (storm_cells(many_w, 0.0, 0.0, {}, 2000.0 + k * 0.01, now) == 0) break;
            if (now[0].strike != 0 && now[0].strike != last_strike) {
                ++strikes;
                grounded += now[0].to_ground ? 1 : 0;
                at = now[0].flash_at;
            } else if (now[0].strike != 0 && (now[0].flash_at.x != at.x || now[0].flash_at.y != at.y)) {
                ++moved;
            }
            last_strike = now[0].strike;
        }
        std::printf("    %d strikes in 10 minutes, %d to the ground\n", strikes, grounded);
        GIANT_CHECK(strikes > 20 && grounded > 0 && grounded < strikes / 2);
        GIANT_CHECK(moved == 0);
    }
    // No storm repeats another (a weak hash once gave squares two apart the same storm).
    std::array<StormCell, 12> spread{};
    const std::size_t k = storm_cells(many_w, 0.0, 0.0, {}, 3000.0, spread);
    for (std::size_t a = 0; a < k; ++a) {
        for (std::size_t b = a + 1; b < k; ++b) {
            GIANT_CHECK(!(spread[a].radius == spread[b].radius && spread[a].top == spread[b].top));
        }
    }
}

GIANT_TEST("weather: a changing weather wanders in spells from clear to storm and back, the same by its clock") {
    Weather w = *weather_preset("fair");
    GIANT_CHECK(changing_weather(w, 5000.0) == w); // changes 0: it stays
    GIANT_CHECK(std::abs(weather_level(*weather_preset("clear")) - 0.0f) < 1e-4f);
    GIANT_CHECK(std::abs(weather_level(*weather_preset("overcast")) - 3.0f) < 1e-4f);
    GIANT_CHECK(std::abs(weather_level(*weather_preset("storm")) - 5.0f) < 1e-4f);
    w.changes = 1.0f;
    float lowest = 5.0f;
    float highest = 0.0f;
    float biggest_step = 0.0f;
    bool rained = false;
    float last = weather_level(changing_weather(w, 0.0));
    for (int k = 1; k <= 10 * 24 * 60; ++k) { // ten days, a minute apart
        const Weather o = changing_weather(w, k * 60.0);
        GIANT_CHECK(!check_weather(o));
        const float l = weather_level(o);
        lowest = std::min(lowest, l);
        highest = std::max(highest, l);
        biggest_step = std::max(biggest_step, std::abs(l - last));
        if (k % 15 == 0) {
            const float before = weather_level(changing_weather(w, (k - 15) * 60.0));
            GIANT_CHECK(std::abs(l - before) < 1.4f); // a quarter hour: no sun to rain, no overcast to blue
        }
        last = l;
        rained = rained || falling(o).rain > 0.3f;
    }
    GIANT_CHECK(lowest < 0.5f);   // clear spells
    GIANT_CHECK(highest > 3.6f);  // rain
    GIANT_CHECK(rained);
    GIANT_CHECK(biggest_step < 0.12f); // a tenth of a level a minute at most (at changes 1): it turns over minutes, never jumps
    // A change to `changes` or a little rain starting moves it a little, never to another spell.
    for (int k = 0; k < 50; ++k) {
        const double at = 40000.0 + k * 3000.0;
        Weather more = w;
        more.changes = 0.99f;
        GIANT_CHECK(std::abs(weather_level(changing_weather(w, at)) - weather_level(changing_weather(more, at))) < 0.1f);
        Weather dry = *weather_preset("cloudy");
        dry.changes = 1.0f;
        dry.precipitation = 0.0009f;
        Weather damp = dry;
        damp.precipitation = 0.0011f;
        const Weather a = changing_weather(dry, at);
        const Weather b = changing_weather(damp, at);
        GIANT_CHECK(std::abs(a.cloud_cover - b.cloud_cover) < 0.02f && std::abs(a.precipitation - b.precipitation) < 0.02f);
    }
    GIANT_CHECK(changing_weather(w, 12345.0) == changing_weather(w, 12345.0));
    // Little change: small swings round where it was set.
    Weather calm = *weather_preset("fair");
    calm.changes = 0.1f;
    for (int k = 0; k < 200; ++k) {
        GIANT_CHECK(std::abs(weather_level(changing_weather(calm, k * 600.0)) - weather_level(calm)) <= 0.41f);
    }
    // Cold: its wet spells snow.
    Weather cold = w;
    cold.temperature = -8.0f;
    bool snowed = false;
    for (int k = 0; k < 10 * 24 * 60; ++k) {
        const Falling f = falling(changing_weather(cold, k * 60.0));
        GIANT_CHECK(f.rain == 0.0f);
        snowed = snowed || f.snow > 0.3f;
    }
    GIANT_CHECK(snowed);
}

GIANT_TEST("weather: a thunderstorm rains under its core and nowhere far from it") {
    const Weather w = *weather_preset("thunderheads");
    std::array<StormCell, 12> cells{};
    const std::size_t n = storm_cells(w, 0.0, 0.0, {}, 1000.0, cells);
    GIANT_CHECK(n > 0);
    const StormCell& c = cells[0];
    GIANT_CHECK(std::abs(storm_rain(w, c.x, c.z, {}, 1000.0) - c.strength) < 0.02f);
    GIANT_CHECK(storm_rain(w, c.x + c.radius * 1.01, c.z, {}, 1000.0) < c.strength * 0.5f);
    GIANT_CHECK(storm_rain(*weather_preset("fair"), c.x, c.z, {}, 1000.0) == 0.0f);
}

GIANT_TEST("weather: snow in the air hides the distance, a blizzard most, and a gale lifts lying snow") {
    const SnowHaze none = snow_haze(*weather_preset("fair"), 0.0f);
    GIANT_CHECK(none.density == 0.0f);
    const SnowHaze snowing = snow_haze(*weather_preset("snow"), 1.0f);
    const SnowHaze blizzard = snow_haze(*weather_preset("blizzard"), 1.0f);
    GIANT_CHECK(snowing.density > 0.001f && snowing.density < 0.004f); // about a kilometre or two of sight
    GIANT_CHECK(blizzard.density > 0.015f);                             // under 200 m
    GIANT_CHECK(blizzard.falloff > 0.0f && snowing.falloff > 0.0f);
    // Its parts are all of it.
    GIANT_CHECK(std::abs(blizzard.snow + blizzard.rain + blizzard.drift - blizzard.density) < 1e-6f);
    GIANT_CHECK(blizzard.snow > 0.01f && blizzard.rain == 0.0f && blizzard.drift > 0.005f && blizzard.drift_falloff > blizzard.falloff);
    GIANT_CHECK(std::log(2.0f) / blizzard.falloff > 100.0f); // the low drift does not squash the falling snow down
    // Rain greys the distance too, thinner than snow: a storm's downpour a kilometre or so
    // of sight, steady rain several, and none of it counted as blown snow.
    const SnowHaze pouring = snow_haze(*weather_preset("storm"), 0.0f);
    const SnowHaze raining = snow_haze(*weather_preset("rain"), 0.0f);
    GIANT_CHECK(pouring.density > 0.0015f && pouring.density < 0.0025f);
    // ...and thins within a few hundred metres of the ground however high the clouds' base: under
    // a thunderhead's (1.5 km) the haze straight up stays well under one optical depth (as deep
    // as half the base it was 2.7: the storm could not be seen from in its own rain).
    Weather tall = *weather_preset("storm");
    tall.cloud_base = 1500.0f;
    const SnowHaze under = snow_haze(tall, 0.0f);
    GIANT_CHECK(under.density == pouring.density);
    GIANT_CHECK(under.falloff > 0.0f && under.density / under.falloff < 0.8f);
    GIANT_CHECK(raining.density > 0.0005f && raining.density < pouring.density);
    GIANT_CHECK(raining.blown == 0.0f && raining.falloff > 0.0f);
    // A gale over lying snow, nothing falling: a low drift.
    Weather gale = *weather_preset("clear");
    gale.wind_speed = 22.0f;
    gale.temperature = -10.0f;
    const SnowHaze drift = snow_haze(gale, 1.0f);
    GIANT_CHECK(drift.density > 0.01f && std::log(2.0f) / drift.falloff < 80.0f);
    GIANT_CHECK(drift.blown > 0.9f && snow_haze(*weather_preset("snow"), 1.0f).blown == 0.0f); // the snow preset's 3 m/s lifts none
    GIANT_CHECK(snow_haze(gale, 0.0f).density == 0.0f);
    gale.temperature = 3.0f; // thawing snow sticks
    GIANT_CHECK(snow_haze(gale, 1.0f).density == 0.0f);
}

GIANT_TEST("weather: a ground level lifts its storms, is checked, blends and is saved") {
    Weather w = *weather_preset("thunderheads");
    std::array<StormCell, 12> low{};
    std::array<StormCell, 12> high{};
    const std::size_t n = storm_cells(w, 0.0, 0.0, {}, 1000.0, low);
    w.ground_level = 2000.0f;
    GIANT_CHECK(!check_weather(w).has_value());
    GIANT_CHECK(storm_cells(w, 0.0, 0.0, {}, 1000.0, high) == n && n > 0);
    for (std::size_t i = 0; i < n; ++i) {
        // The same storms, stood 2 km higher; their lightning with them.
        GIANT_CHECK(high[i].x == low[i].x && high[i].z == low[i].z && high[i].radius == low[i].radius);
        GIANT_CHECK(std::fabs(high[i].base - low[i].base - 2000.0f) < 0.01f);
        GIANT_CHECK(std::fabs(high[i].top - low[i].top - 2000.0f) < 0.01f);
        GIANT_CHECK(high[i].flash == low[i].flash);
        if (low[i].flash > 0.0f) GIANT_CHECK(std::fabs(high[i].flash_at.y - low[i].flash_at.y - 2000.0f) < 0.05f);
    }
    Weather bad = w;
    bad.ground_level = 20000.0f;
    GIANT_CHECK(check_weather(bad).has_value());
    bad.ground_level = std::nanf("");
    GIANT_CHECK(check_weather(bad).has_value());
    Weather from = w;
    from.ground_level = 0.0f;
    GIANT_CHECK(std::fabs(blend(from, w, 0.5f).ground_level - 1000.0f) < 0.01f);
    // Kept by a changing weather (the ladder moves the weather, not the ground it stands on).
    w.changes = 1.0f;
    GIANT_CHECK(changing_weather(w, 12345.0).ground_level == 2000.0f);
    Scene scene;
    scene.weather = w;
    Scene loaded;
    GIANT_CHECK(!load_scene(save_scene(scene), loaded).has_value());
    GIANT_CHECK(loaded.weather && loaded.weather->ground_level == 2000.0f);
    // An older scene without it: 0.
    std::string text = save_scene(scene);
    const std::size_t at = text.find("\"ground_level\"");
    GIANT_CHECK(at != std::string::npos);
    Scene older;
    if (at != std::string::npos) {
        const std::size_t comma = text.rfind(',', at);
        const std::size_t end = text.find_first_of(",}", at);
        text.erase(comma, end - comma);
        GIANT_CHECK(!load_scene(text, older).has_value());
        GIANT_CHECK(older.weather && older.weather->ground_level == 0.0f);
    }
}

namespace {
// Counts flashes as an eye does: a rise of more than a tenth over the lowest since the last
// one turned down a tenth (so a rise spread over frames is one, a second pulse another).
struct FlashCounter {
    bool up = false;
    float low = 0.0f, high = 0.0f;
    bool step(float v) {
        if (!up) {
            low = std::min(low, v);
            if (v > low + 0.1001f) {
                up = true;
                high = v;
                return true;
            }
        } else {
            high = std::max(high, v);
            if (v < high - 0.1001f) {
                up = false;
                low = v;
            }
        }
        return false;
    }
};

} // namespace

GIANT_TEST("weather: a strike's channel is one line for the bolt and the thunder, the land's flash falls off fast, and flashes are limited") {
    StormCell c;
    c.x = 1000.0;
    c.z = -2000.0;
    c.base = 1500.0f;
    c.ground = 300.0f;
    c.flash = 1.0f;
    c.flash_at = {500.0f, 4000.0f, 250.0f};
    c.strike = 0x1234567890abcdefull;
    c.to_ground = true;
    c.ground_flash = 1.0f;
    c.ground_strike = c.strike;
    c.ground_at = c.flash_at;
    const StrikeChannel ch = strike_channel(c);
    GIANT_CHECK(ch.top.x == 1500.0 && ch.top.z == -1750.0 && ch.top.y == 1600.0 && ch.foot.y == 300.0);
    GIANT_CHECK(std::hypot(ch.foot.x - ch.top.x, ch.foot.z - ch.top.z) <= 0.3 * 1300.0);
    // The same strike, the same channel; another, another foot.
    const StrikeChannel again = strike_channel(c);
    GIANT_CHECK(again.foot.x == ch.foot.x && again.foot.z == ch.foot.z);
    StormCell other = c;
    other.ground_strike += 2;
    GIANT_CHECK(strike_channel(other).foot.x != ch.foot.x);
    // The nearest point: the foot from the ground far off, the top from above, between from beside.
    GIANT_CHECK(length(nearest_on(ch, {9000.0, 300.0, 0.0}) - ch.foot) < 1.0);
    GIANT_CHECK(length(nearest_on(ch, {1500.0, 9000.0, -1750.0}) - ch.top) < 1e-6);
    const DVec3 mid = nearest_on(ch, {ch.top.x + 3000.0, 900.0, ch.top.z});
    GIANT_CHECK(mid.y > 400.0 && mid.y < 1500.0);
    // The thunder's path goes on up into the cloud to where the strike began: from high beside it,
    // the nearest is up there, not the channel's top.
    const DVec3 in_cloud_point = nearest_of_strike(c, {ch.top.x + 500.0, 3900.0, ch.top.z});
    GIANT_CHECK(std::abs(in_cloud_point.y - 3900.0) < 1.0 && std::abs(in_cloud_point.x - ch.top.x) < 1e-6);
    GIANT_CHECK(length(nearest_of_strike(c, {9000.0, 300.0, 0.0}) - ch.foot) < 1.0);
    // A cell with nothing sensible in it: still a line of numbers.
    StormCell bad;
    bad.base = std::numeric_limits<float>::quiet_NaN();
    bad.ground = std::numeric_limits<float>::infinity();
    const StrikeChannel b = strike_channel(bad);
    GIANT_CHECK(std::isfinite(b.top.y) && std::isfinite(b.foot.y) && b.top.y - b.foot.y >= 100.0);

    // The land's flash: full under it, half at 4 km, next to nothing at 12; a quarter kept in the cloud.
    const std::array<StormCell, 1> cells{c};
    GIANT_CHECK(lightning_on_land(cells, 1500.0, -1750.0) == 1.0f);
    GIANT_CHECK(std::abs(lightning_on_land(cells, 5500.0, -1750.0) - 0.5f) < 1e-4f);
    GIANT_CHECK(lightning_on_land(cells, 13500.0, -1750.0) < 0.02f);
    std::array<StormCell, 1> in_cloud{c};
    in_cloud[0].to_ground = false;
    in_cloud[0].ground_flash = 0.0f;
    GIANT_CHECK(lightning_on_land(in_cloud, 1500.0, -1750.0) == 0.25f);
    // (A bolt's last glow under a brighter flash in the cloud: the greater of the two.)
    in_cloud[0].ground_flash = 0.1f;
    GIANT_CHECK(lightning_on_land(in_cloud, 1500.0, -1750.0) == 0.25f);
    in_cloud[0].ground_flash = 0.6f;
    GIANT_CHECK(lightning_on_land(in_cloud, 1500.0, -1750.0) == 0.6f);
    in_cloud[0].ground_flash = std::numeric_limits<float>::quiet_NaN();
    in_cloud[0].flash = std::numeric_limits<float>::quiet_NaN();
    GIANT_CHECK(lightning_on_land(in_cloud, 1500.0, -1750.0) == 0.0f);
    GIANT_CHECK(lightning_on_land({}, 0.0, 0.0) == 0.0f);

    // The limiter: a lone strike passes whole, its later pulse levelled (it only fades).
    LightningLimit limit;
    std::array<StormCell, 2> two{c, c};
    two[1].x += 30000.0;
    two[1].flash = two[1].ground_flash = 0.0f;
    two[1].strike = two[1].ground_strike = 0;
    const auto show = [&](float flash, float ground, double dt) {
        std::array<StormCell, 2> now = two;
        now[0].flash = flash;
        now[0].ground_flash = ground;
        limit.step(now, dt);
        GIANT_CHECK(now[1].flash == 0.0f && now[1].ground_flash == 0.0f);
        return std::pair<float, float>{now[0].flash, now[0].ground_flash};
    };
    GIANT_CHECK(show(1.0f, 1.0f, 0.016) == (std::pair<float, float>{1.0f, 1.0f}));
    GIANT_CHECK(show(0.5f, 0.4f, 0.016) == (std::pair<float, float>{0.5f, 0.4f}));
    GIANT_CHECK(show(0.7f, 0.7f, 0.016) == (std::pair<float, float>{0.5f, 0.4f})); // (the second pulse: no brighter)
    GIANT_CHECK(show(0.2f, 0.0f, 0.016) == (std::pair<float, float>{0.2f, 0.0f}));
    GIANT_CHECK(limit.held_back() == 0);
    // A strobe (a new strike every 50 ms, each at full): two a second are shown, the rest not at all.
    limit.reset();
    int shown_strikes = 0;
    for (int i = 0; i < 1000; ++i) { // 10 s at 100 Hz
        two[0].strike = two[0].ground_strike = (static_cast<std::uint64_t>(i / 5) << 1) | 1u;
        const auto [flash, ground] = show(i % 5 == 0 ? 1.0f : 0.3f, i % 5 == 0 ? 1.0f : 0.3f, 0.01);
        GIANT_CHECK((flash == 0.0f) == (ground == 0.0f));
        shown_strikes += i % 5 == 0 && flash > 0.0f ? 1 : 0;
        if (i % 5 != 0) GIANT_CHECK(flash == 0.0f || flash == 0.3f);
    }
    GIANT_CHECK(shown_strikes >= 19 && shown_strikes <= 21 && limit.held_back() == 200u - static_cast<unsigned>(shown_strikes));
    // A real storm's own strikes through it (every cell listed, at 60 Hz for ten minutes): the
    // brightest cloud flash and the land's flash each brighten at most twice in any second.
    {
        Weather w = *weather_preset("thunderheads");
        w.storms = 1.0f;
        std::array<StormCell, k_storm_cells> near_cells{};
        GIANT_CHECK(storm_cells(w, 0.0, 0.0, {}, 4900.0, near_cells) >= 1);
        const double ex = near_cells[0].x, ez = near_cells[0].z;
        limit.reset();
        std::array<int, 60> cloud_window{}, land_window{};
        int total = 0, raw_total = 0, land_total = 0;
        FlashCounter cloud_eye, land_eye, raw_eye;
        for (int i = 0; i < 36000; ++i) {
            std::array<StormCell, k_storm_cells> now{};
            const std::size_t n = storm_cells(w, ex, ez, {}, 4000.0 + i / 60.0, now);
            float raw = 0.0f;
            for (std::size_t k = 0; k < n; ++k) {
                raw = std::max(raw, now[k].flash);
                // (The grounded strike's own light is one of the cell's.)
                GIANT_CHECK(now[k].ground_flash >= 0.0f && now[k].ground_flash <= now[k].flash);
                GIANT_CHECK((now[k].ground_flash > 0.0f) == (now[k].ground_strike != 0));
                if (now[k].to_ground) GIANT_CHECK(now[k].ground_strike == now[k].strike);
            }
            const std::array<StormCell, k_storm_cells> asked = now;
            limit.step(std::span<StormCell>(now.data(), n), 1.0 / 60.0);
            float cloud = 0.0f;
            int onsets = 0;
            for (std::size_t k = 0; k < n; ++k) {
                GIANT_CHECK(now[k].flash <= asked[k].flash && now[k].ground_flash <= asked[k].ground_flash);
                cloud = std::max(cloud, now[k].flash);
            }
            const float land = lightning_on_land(std::span<const StormCell>(now.data(), n), ex, ez);
            const std::size_t at = static_cast<std::size_t>(i % 60);
            cloud_window[at] = cloud_eye.step(cloud) ? 1 : 0;
            land_window[at] = land_eye.step(land) ? 1 : 0;
            for (int v : cloud_window) onsets += v;
            GIANT_CHECK(onsets <= k_lightning_onsets);
            onsets = 0;
            for (int v : land_window) onsets += v;
            GIANT_CHECK(onsets <= k_lightning_onsets);
            total += cloud_window[at];
            land_total += land_window[at];
            raw_total += raw_eye.step(raw) ? 1 : 0;
        }
        std::printf("ten minutes under the storms: %d flashes asked, %d shown in the clouds, %d on the land, %u strikes held back\n",
                    raw_total, total, land_total, limit.held_back());
        GIANT_CHECK(total >= 100 && total <= raw_total && land_total >= 20);
    }
    // Bad numbers: a granted strike's light of no number is 0, one past 1 is 1.
    limit.reset();
    two[0] = {};
    two[0].strike = 77;
    const auto odd_light = show(std::numeric_limits<float>::quiet_NaN(), std::numeric_limits<float>::infinity(),
                          std::numeric_limits<double>::quiet_NaN());
    GIANT_CHECK(odd_light.first == 0.0f && limit.held_back() == 0);
    two[0].strike = 79;
    two[0].flash = 5.0f;
    limit.step(two, 2.0);
    GIANT_CHECK(two[0].flash == 1.0f && limit.held_back() == 0);
    limit.step({}, 1.0);
}

GIANT_TEST("weather: no flash brightens without leave: a strike gone for a frame stays out, the bolt keeps its place, one bolt is drawn") {
    LightningLimit limit;
    const auto cell = [](std::uint64_t strike, float flash, std::uint64_t ground_strike = 0, float ground_flash = 0.0f) {
        StormCell c;
        c.radius = 6000.0f;
        c.base = 1200.0f;
        c.top = 9000.0f;
        c.strength = 1.0f;
        c.strike = strike;
        c.flash = flash;
        c.ground_strike = ground_strike;
        c.ground_flash = ground_flash;
        c.to_ground = ground_strike != 0 && ground_strike == strike;
        return c;
    };
    const double frame = 1.0 / 60.0;
    // A shown, then B takes the cell and is held back (two shown this second: A and Z).
    std::array<StormCell, 2> cells = {cell(11, 0.9f), cell(13, 0.8f)};
    limit.step(cells, frame);
    GIANT_CHECK(cells[0].flash == 0.9f && cells[1].flash == 0.8f);
    cells = {cell(15, 1.0f), cell(13, 0.7f)};
    limit.step(cells, frame);
    GIANT_CHECK(cells[0].flash == 0.0f && cells[1].flash == 0.7f && limit.held_back() == 1);
    // The clock put back (or B over before A): the cell is A's again. It stays out.
    for (int i = 0; i < 5; ++i) {
        cells = {cell(11, 0.6f), cell(13, 0.6f)};
        limit.step(cells, frame);
        GIANT_CHECK(cells[0].flash == 0.0f && cells[1].flash == 0.6f);
    }
    // A cell that leaves the list for a frame and comes back: out too.
    std::array<StormCell, 1> one = {cell(13, 0.5f)};
    limit.step(std::span<StormCell>(one.data(), 0), frame);
    limit.step(one, frame);
    GIANT_CHECK(one[0].flash == 0.0f);

    // Many new strikes (a clock thrown about) never push a lit one out of the limit's
    // memory: it only fades, and the held ones are held once each.
    limit.reset();
    std::array<StormCell, 12> many{};
    float last = 1.0f;
    for (int i = 0; i < 200; ++i) {
        const float asked = i % 7 == 0 ? 1.0f : 0.9f - 0.004f * static_cast<float>(i);
        many[0] = cell(1001, asked, 1001, asked);
        for (std::size_t k = 1; k < many.size(); ++k)
            many[k] = cell(5000 + static_cast<std::uint64_t>(i) * 16 + k, 1.0f);
        limit.step(many, frame);
        GIANT_CHECK(many[0].flash <= last && many[0].flash > 0.0f && many[0].ground_flash == many[0].flash);
        last = many[0].flash;
    }
    GIANT_CHECK(limit.held_back() >= 200 * 11 - 8 && limit.held_back() <= 200 * 11);

    // The bolt's light on the land stays where the bolt is when a later strike flashes
    // elsewhere in the cloud (even one held back).
    StormCell far_cloud = cell(21, 0.0f, 19, 0.8f);
    far_cloud.ground_at = {0.0f, 1500.0f, 0.0f};
    far_cloud.flash_at = {5500.0f, 3000.0f, 0.0f};
    const float before = lightning_on_land(std::span<const StormCell>(&far_cloud, 1), 5500.0, 0.0);
    StormCell same_place = far_cloud;
    same_place.flash_at = far_cloud.ground_at;
    GIANT_CHECK(before == lightning_on_land(std::span<const StormCell>(&same_place, 1), 5500.0, 0.0));
    GIANT_CHECK(before < 0.8f * 0.25f && before > 0.0f);
    GIANT_CHECK(std::abs(lightning_on_land(std::span<const StormCell>(&far_cloud, 1), 0.0, 0.0) - 0.8f) < 1e-6f);

    // One bolt: the one drawn stays while it is lit; one lit meanwhile is never drawn late;
    // a new one is.
    limit.reset();
    std::array<StormCell, 3> g = {cell(31, 1.0f, 31, 1.0f), cell(33, 1.0f, 33, 1.0f), cell(0, 0.0f)};
    limit.step(g, 2.0);
    std::array<std::uint64_t, 2> lit = {31, 33};
    GIANT_CHECK(limit.bolt(lit) == 31);
    lit = {33, 31}; // (33 is the better one now: no matter)
    GIANT_CHECK(limit.bolt(lit) == 31);
    GIANT_CHECK(limit.bolt(std::span<const std::uint64_t>(lit.data(), 1)) == 0); // 31 out: 33 not taken up
    GIANT_CHECK(limit.bolt({}) == 0);
    g = {cell(0, 0.0f), cell(33, 0.5f, 33, 0.5f), cell(35, 1.0f, 35, 1.0f)};
    limit.step(g, 2.0);
    GIANT_CHECK(g[2].ground_flash == 1.0f);
    lit = {33, 35};
    GIANT_CHECK(limit.bolt(lit) == 35);
    // (One the limit never showed, or never saw, is none.)
    const std::array<std::uint64_t, 1> unknown = {999};
    GIANT_CHECK(limit.bolt(unknown) == 0);
}

GIANT_TEST("weather: light, haze, ground and storms stay numbers in range whatever the weather holds (a fuzz)") {
    std::uint64_t seed = 0x2545f4914f6cdd1dull;
    const auto next = [&seed] {
        seed ^= seed << 13;
        seed ^= seed >> 7;
        seed ^= seed << 17;
        return seed;
    };
    const float nan = std::numeric_limits<float>::quiet_NaN();
    const float inf = std::numeric_limits<float>::infinity();
    const std::array<float, 9> odd = {0.0f, -1.0f, 1.0f, 1e30f, -1e30f, nan, inf, -inf, 1e-30f};
    const auto value = [&](float low, float high) {
        if (next() % 6 == 0) return odd[next() % odd.size()];
        return low + (high - low) * static_cast<float>(next() >> 40) / 16777216.0f;
    };
    const auto fine = [](float v, float low, float high) { return std::isfinite(v) && v >= low && v <= high; };
    Ground ground;
    for (int i = 0; i < 20000; ++i) {
        Weather w;
        w.cloud_cover = value(0.0f, 1.0f);
        w.cloud_density = value(0.0f, 1.0f);
        w.high_clouds = value(0.0f, 1.0f);
        w.rainbow = value(0.0f, 1.0f);
        w.aurora = value(0.0f, 1.0f);
        w.cloud_base = value(100.0f, 10000.0f);
        w.cloud_thickness = value(100.0f, 10000.0f);
        w.haze = value(0.0f, 10.0f);
        w.fog_density = value(0.0f, 1.0f);
        w.wind_speed = value(0.0f, 200.0f);
        w.precipitation = value(0.0f, 1.0f);
        w.temperature = value(-40.0f, 45.0f);
        w.storms = value(0.0f, 1.0f);
        w.ground_level = value(-500.0f, 5000.0f);
        Lighting l;
        l.sun_elevation_degrees = value(-90.0f, 90.0f);
        l.sun_intensity = value(0.0f, 10.0f);
        l.moon = next() % 4 == 0;
        // (What check_weather passes is what must hold; the rest must at least not crash.)
        const bool sound = !check_weather(w).has_value() && std::isfinite(l.sun_elevation_degrees) &&
                           l.sun_intensity >= 0.0f && l.sun_intensity <= 100.0f; // (a scene's limits)
        const WeatherLight light = weather_light(l, w);
        const float lit_snow = weather_light(l, w, std::nullopt, value(-1.0f, 2.0f)).gloom;
        GIANT_CHECK(fine(lit_snow, -k_snow_lift, 1.0f));
        const SnowHaze haze = snow_haze(w, value(0.0f, 1.0f));
        const Falling f = falling(w);
        ground = weather_ground(ground, w, static_cast<double>(value(0.0f, 600.0f)));
        GIANT_CHECK(fine(ground.wetness, 0.0f, 1.0f) && fine(ground.snow_cover, 0.0f, 1.0f) && fine(ground.ice, 0.0f, 1.0f));
        GIANT_CHECK(fine(light.gloom, 0.0f, 1.0f));
        if (sound) {
            GIANT_CHECK(fine(light.sun_light.x, 0.0f, 1e3f) && fine(light.sun_light.z, 0.0f, 1e3f));
            GIANT_CHECK(fine(light.sky_light.y, 0.0f, 1e3f) && fine(light.ground_light.y, 0.0f, 1e3f));
            GIANT_CHECK(fine(haze.density, 0.0f, 1.0f) && fine(haze.falloff, 0.0f, 1.0f) && fine(haze.blown, 0.0f, 1.0f));
            GIANT_CHECK(fine(f.rain, 0.0f, 1.0f) && fine(f.snow, 0.0f, 1.0f));
            std::array<StormCell, k_storm_cells> cells{};
            const std::size_t n = storm_cells(w, static_cast<double>(value(-1e6f, 1e6f)), 0.0, {}, static_cast<double>(i) * 7.3, cells);
            for (std::size_t k = 0; k < n; ++k) {
                GIANT_CHECK(std::isfinite(cells[k].x) && std::isfinite(cells[k].z) && fine(cells[k].flash, 0.0f, 1.0f));
                GIANT_CHECK(std::isfinite(cells[k].flash_at.x) && std::isfinite(cells[k].flash_at.y));
            }
        }
    }
}

GIANT_TEST("weather: the sea freezes slower than a pond, stays open under wind, and extreme cold is a switch") {
    Weather frost;
    frost.wind_speed = 2.0f;
    frost.temperature = -10.0f;
    // A third as fast as still water, and from -1.8 degrees only.
    const Ground one = weather_ground({}, frost, 3600.0);
    GIANT_CHECK(std::fabs(one.sea_ice - 8.2f / 30.0f) < 0.01f && one.ice > 0.99f);
    frost.temperature = -1.0f;
    GIANT_CHECK(weather_ground({}, frost, 7200.0).sea_ice == 0.0f && weather_ground({}, frost, 7200.0).ice > 0.1f);
    Ground closed;
    closed.sea_ice = 1.0f;
    GIANT_CHECK(weather_ground(closed, frost, 3600.0).sea_ice < 1.0f); // (at -1 it already thaws)
    // Wind keeps leads open, and breaks up a sea it finds closed.
    Weather gale = frost;
    gale.temperature = -30.0f;
    gale.wind_speed = 25.0f;
    const float most = sea_ice_most(gale);
    GIANT_CHECK(most >= 0.6f && most < 0.7f && sea_ice_most(frost) == 1.0f);
    GIANT_CHECK(std::fabs(weather_ground({}, gale, 86400.0).sea_ice - most) < 1e-3f);
    const float breaking = weather_ground(closed, gale, 1800.0).sea_ice;
    GIANT_CHECK(breaking < 0.95f && breaking > most && std::fabs(weather_ground(closed, gale, 7200.0).sea_ice - most) < 1e-3f);
    // Extreme cold over a warm rain: -35 degrees, snow, a pond over in a minute, the sea in about three.
    Weather deep = *weather_preset("rain");
    deep.wind_speed = 2.0f;
    GIANT_CHECK(falling(deep).rain > 0.0f && air_temperature(deep) == deep.temperature && sea_smoke(deep) == 0.0f);
    deep.extreme_cold = 1.0f;
    GIANT_CHECK(air_temperature(deep) == k_extreme_cold && falling(deep).rain == 0.0f && falling(deep).snow > 0.0f);
    GIANT_CHECK(sea_smoke(deep) == 1.0f);
    GIANT_CHECK(weather_ground({}, deep, 60.0).ice == 1.0f);
    GIANT_CHECK(weather_ground({}, deep, 60.0).sea_ice < 0.5f && weather_ground({}, deep, 180.0).sea_ice > 0.99f);
    deep.temperature = -45.0f; // (colder already: left as it is)
    GIANT_CHECK(air_temperature(deep) == -45.0f);
    // Any step size: about the same ice.
    Ground steps;
    for (int i = 0; i < 6000; ++i) steps = weather_ground(steps, gale, 1.0 / 60.0);
    GIANT_CHECK(std::fabs(steps.sea_ice - weather_ground({}, gale, 100.0).sea_ice) < 2e-3f);
    // Halfway through a blend it is halfway cold; saved and loaded; checked; the arctic is cold with an iced sea.
    const Weather half = blend(*weather_preset("clear"), deep, 0.5f);
    GIANT_CHECK(std::fabs(half.extreme_cold - 0.5f) < 1e-6f);
    Weather back;
    GIANT_CHECK(!load_weather(save_weather(deep), back).has_value() && back == deep);
    for (const float v : {-0.1f, 1.1f, std::nanf("")}) {
        Weather bad;
        bad.sea_ice = v;
        GIANT_CHECK(check_weather(bad).has_value());
        bad = Weather{};
        bad.extreme_cold = v;
        GIANT_CHECK(check_weather(bad).has_value());
        const float share = open_sea(v);
        GIANT_CHECK(share >= 0.0f && share <= 1.0f);
        const Ground g = weather_ground({v, v, v, v}, bad, 5.0); // (never out of range, whatever comes in)
        GIANT_CHECK(g.sea_ice >= 0.0f && g.sea_ice <= 1.0f && g.ice >= 0.0f && g.wetness >= 0.0f && g.snow_cover >= 0.0f);
    }
    const Weather arctic = *weather_preset("arctic");
    GIANT_CHECK(arctic.sea_ice > 0.5f && arctic.sea_ice <= sea_ice_most(arctic) && sea_smoke(arctic) > 0.9f);
}

GIANT_TEST("weather: dust hides what is far, dims and colours the sun, and rain washes it out") {
    const Weather storm = *weather_preset("sandstorm");
    GIANT_CHECK(!check_weather(storm) && storm.dust > 0.5f && dust_density(Weather{}) == 0.0f && dust_sun_share(Weather{}, 45.0f) == 1.0f);
    // Three optical depths off, things are mostly hidden: the metres the settings promise.
    const auto sight = [](float dust) {
        Weather w;
        w.dust = dust;
        return 3.0f / dust_density(w);
    };
    GIANT_CHECK(sight(1.0f) > 90.0f && sight(1.0f) < 170.0f && sight(0.5f) > 400.0f && sight(0.5f) < 700.0f && sight(0.2f) > 2000.0f);
    Weather wet = storm;
    wet.precipitation = 1.0f;
    wet.temperature = 20.0f;
    GIANT_CHECK(dust_density(wet) < 0.3f * dust_density(storm));
    // The light: less sun the more dust and the lower it stands; redder; never more light in all than without.
    Lighting l;
    l.sun_elevation_degrees = 45.0f;
    const auto lum = [](const Vec3& c) { return 0.2126f * c.x + 0.7152f * c.y + 0.0722f * c.z; };
    float last = 2.0f, last_all = 1e9f;
    for (int i = 0; i <= 20; ++i) {
        Weather w = *weather_preset("clear");
        w.dust = static_cast<float>(i) / 20.0f;
        const WeatherLight got = weather_light(l, w);
        const float through = dust_sun_share(w, 45.0f), all = lum(got.sun_light) * 0.7f + lum(got.sky_light) * 3.14159f;
        GIANT_CHECK(through <= last && through > 0.0f && dust_sun_share(w, 10.0f) <= through && all <= last_all * 1.02f);
        GIANT_CHECK(got.gloom >= 0.0f && got.gloom <= 1.0f && got.sky_light.x >= 0.0f && got.sky_light.z >= 0.0f);
        last = through;
        last_all = all;
    }
    const WeatherLight clear = weather_light(l, *weather_preset("clear")), dusty = weather_light(l, storm);
    GIANT_CHECK(lum(dusty.sun_light) < 0.35f * lum(clear.sun_light) && dusty.gloom > 0.3f);
    GIANT_CHECK(dusty.sun_light.z / dusty.sun_light.x < 0.7f * clear.sun_light.z / clear.sun_light.x && dusty.sky_light.x > dusty.sky_light.z);
    // Never lighter all round for it, at any sun, under clouds, whatever its colour.
    for (const float sun : {3.0f, 10.0f, 30.0f, 60.0f, 90.0f}) {
        for (const float cover : {0.0f, 1.0f}) {
            for (const Vec3 color : {Vec3{0.72f, 0.5f, 0.29f}, Vec3{1.0f, 1.0f, 1.0f}}) {
                Weather w = *weather_preset("clear");
                w.cloud_cover = cover;
                w.cloud_density = 1.0f;
                w.dust_color = color;
                l.sun_elevation_degrees = sun;
                const auto total = [&](float dust) {
                    w.dust = dust;
                    const WeatherLight got = weather_light(l, w);
                    return lum(got.sun_light) * std::sin(degrees_to_radians(sun)) + lum(got.sky_light) * 3.14159f;
                };
                const float none = total(0.0f);
                for (const float dust : {0.2f, 0.5f, 1.0f}) GIANT_CHECK(total(dust) <= none * 1.001f);
            }
        }
    }
    l.sun_elevation_degrees = 45.0f;
    // Over it the sun is as without it.
    const WeatherLight above = weather_light(l, storm, std::nullopt, 0.0f, 4000.0f);
    Weather without = storm;
    without.dust = 0.0f;
    GIANT_CHECK(lum(above.sun_light) > 0.98f * lum(weather_light(l, without).sun_light) && above.gloom < 0.03f);
    // Blended, saved, checked; a zone may have it.
    const Weather half = blend(*weather_preset("clear"), storm, 0.5f);
    GIANT_CHECK(std::fabs(half.dust - 0.5f * storm.dust) < 1e-6f);
    Weather red = storm, back;
    red.dust_color = {0.6f, 0.25f, 0.125f};
    GIANT_CHECK(!load_weather(save_weather(red), back).has_value() && back == red);
    GIANT_CHECK(with_local(Weather{}, local_weather(red)).dust == red.dust);
    for (const float v : {-0.1f, 1.1f, std::nanf("")}) {
        Weather bad;
        bad.dust = v;
        GIANT_CHECK(check_weather(bad).has_value() && std::isfinite(dust_density(bad)) && std::isfinite(dust_sun_share(bad, v)));
        bad = Weather{};
        bad.dust_color.y = v;
        GIANT_CHECK(check_weather(bad).has_value());
    }
}

GIANT_TEST("weather: the northern lights light the land green, less through cloud, coming out with the stars") {
    const Lighting l;
    Weather none;
    none.cloud_cover = 0.0f;
    Weather full = none;
    full.aurora = 1.0f;
    const auto lit = [&](const Weather& w, float share, float out) { return weather_light(l, w, share, 0.0f, 0.0f, out); };
    const auto added = [&](Weather w, float share, float out) {
        const Vec3 with = lit(w, share, out).sky_light;
        w.aurora = 0.0f;
        const Vec3 without = lit(w, share, out).sky_light;
        return Vec3{with.x - without.x, with.y - without.y, with.z - without.z};
    };
    const Vec3 night = added(full, k_star_light, 1.0f);
    const Vec3 stars = lit(none, k_star_light, 1.0f).sky_light;
    GIANT_CHECK(night.y > stars.y && night.y < 4.0f * stars.y);
    GIANT_CHECK(night.y > 1.5f * night.x && night.y > 1.5f * night.z && night.x > 0.0f);
    GIANT_CHECK(lit(full, k_star_light, 1.0f).ground_light.y > lit(none, k_star_light, 1.0f).ground_light.y);
    // Their share of the light: most of a dark night's, little of a full moon's, none without them.
    GIANT_CHECK(lit(full, k_star_light, 1.0f).aurora > 0.5f && lit(full, k_star_light, 1.0f).aurora < 0.9f);
    GIANT_CHECK(lit(full, k_moon_light + k_star_light, 1.0f).aurora < 0.3f && lit(none, k_star_light, 1.0f).aurora == 0.0f);
    Weather half = full;
    half.aurora = 0.5f;
    GIANT_CHECK(std::abs(added(half, k_star_light, 1.0f).y * 4.0f - night.y) < 0.02f * night.y);
    Weather shut = full;
    shut.cloud_cover = 1.0f;
    shut.cloud_density = 1.0f;
    GIANT_CHECK(added(shut, k_star_light, 1.0f).y < 0.2f * night.y);
    // With the stars, evenly; none before them, nor for bad numbers.
    GIANT_CHECK(added(full, k_star_light, 0.0f).y == 0.0f && std::abs(added(full, k_star_light, 0.5f).y * 2.0f - night.y) < 0.02f * night.y);
    GIANT_CHECK(added(full, k_star_light, std::nanf("")).y == 0.0f && lit(full, k_star_light, std::nanf("")).aurora == 0.0f);
    Weather bad = full;
    bad.aurora = std::nanf("");
    GIANT_CHECK(lit(bad, k_star_light, 1.0f).sky_light == stars && lit(bad, k_star_light, 1.0f).aurora == 0.0f);
}
