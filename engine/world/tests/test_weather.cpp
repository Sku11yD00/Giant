// Weather: presets, blending, checks, saving, and the light it gives.
#include "giant/world/weather.h"
#include "giant/world/wind.h"

#include "giant_test.h"

#include <algorithm>
#include <array>
#include <cmath>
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
    const float dull = weather_light(l, overcast).gloom;
    const float stormy = weather_light(l, *weather_preset("storm")).gloom;
    GIANT_CHECK(dull > 0.25f && dull < 0.6f);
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
    GIANT_CHECK(std::log(2.0f) / blizzard.falloff > 100.0f); // the low drift does not squash the falling snow down
    // Rain greys the distance too, thinner than snow: a storm's downpour a kilometre or so
    // of sight, steady rain several, and none of it counted as blown snow.
    const SnowHaze pouring = snow_haze(*weather_preset("storm"), 0.0f);
    const SnowHaze raining = snow_haze(*weather_preset("rain"), 0.0f);
    GIANT_CHECK(pouring.density > 0.002f && pouring.density < 0.003f);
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
