// Weather zones: how much of one is at a place, the weather there, what is
// refused, saving, and a fuzz of all of it.
#include "giant/world/scene.h"
#include "giant/world/weather.h"
#include "giant/world/weather_zone.h"

#include "giant_test.h"

#include <cmath>
#include <limits>
#include <random>
#include <string>
#include <vector>

using namespace giant;
using namespace giant::world;

namespace {

WeatherZone zone(const char* name, const char* preset, double x, double z, float radius, float edge) {
    WeatherZone out;
    out.name = name;
    out.x = x;
    out.z = z;
    out.radius = radius;
    out.edge = edge;
    out.weather = local_weather(*weather_preset(preset));
    return out;
}

} // namespace

GIANT_TEST("weather zones: none outside, all inside, smooth between; the sky's own shape stays the scene's") {
    const Weather fair = *weather_preset("fair");
    std::vector<WeatherZone> zones{zone("pass", "blizzard", 1000.0, -500.0, 600.0f, 200.0f)};
    GIANT_CHECK(local_weather(Weather{}) == LocalWeather{}); // (one set of defaults)
    GIANT_CHECK(weather_at(fair, zones, 0.0, 0.0) == fair && weather_at(fair, zones, 1600.0, -500.0) == fair);
    const Weather in = weather_at(fair, zones, 1000.0, -500.0);
    GIANT_CHECK(local_weather(in) == zones[0].weather);
    GIANT_CHECK(in.cloud_base == fair.cloud_base && in.cloud_thickness == fair.cloud_thickness && in.cloud_scale == fair.cloud_scale &&
                in.storms == fair.storms && in.changes == fair.changes && in.high_clouds == fair.high_clouds && in.aurora == fair.aurora &&
                in.rainbow == fair.rainbow && in.ground_level == fair.ground_level);
    GIANT_CHECK(weather_zone_weight(zones[0], 1400.0, -500.0) == 1.0f && std::abs(weather_zone_weight(zones[0], 1500.0, -500.0) - 0.5f) < 1e-6f);
    // Walked across a metre at a time: no step, only rising to the middle and falling after it.
    float last = 0.0f, steepest = 0.0f;
    for (int x = 300; x <= 1700; ++x) {
        const float w = weather_zone_weight(zones[0], x, -500.0);
        GIANT_CHECK(x <= 1000 ? w >= last : w <= last);
        steepest = std::max(steepest, std::abs(w - last));
        last = w;
    }
    GIANT_CHECK(steepest < 1.6f / 200.0f);
    // Off, or without strength: not there. Half strength: half the snow.
    zones[0].strength = 0.5f;
    GIANT_CHECK(std::abs(weather_at(fair, zones, 1000.0, -500.0).precipitation - 0.5f) < 1e-6f);
    zones[0].enabled = false;
    GIANT_CHECK(weather_at(fair, zones, 1000.0, -500.0) == fair);
    // Where two meet, the later over the earlier.
    zones[0].enabled = true;
    zones[0].strength = 1.0f;
    zones.push_back(zone("camp", "clear", 1000.0, -500.0, 50.0f, 10.0f));
    GIANT_CHECK(weather_at(fair, zones, 1000.0, -500.0).precipitation == 0.0f && weather_at(fair, zones, 1100.0, -500.0).precipitation == 1.0f);
}

GIANT_TEST("weather zones: what falls over an edge is the zone's kind, no sleet between a warm day and a blizzard, and no jump") {
    const auto walk = [](const char* scene, const char* in, bool snow) {
        const Weather from = *weather_preset(scene);
        const std::vector<WeatherZone> zones{zone("z", in, 0.0, 0.0, 600.0f, 200.0f)};
        Weather last = weather_at(from, zones, 601.0, 0.0);
        float other = 0.0f, one = 0.0f;
        for (double x = 601.0; x > 390.0; x -= 0.25) {
            const Weather here = weather_at(from, zones, x, 0.0);
            GIANT_CHECK(std::abs(here.temperature - last.temperature) < 0.75f && std::abs(here.precipitation - last.precipitation) < 0.01f);
            const Falling f = falling(here);
            one = std::max(one, snow ? f.snow : f.rain);
            other = std::max(other, snow ? f.rain : f.snow);
            last = here;
        }
        std::printf("%s to %s: the wrong kind falls %.3f at most\n", scene, in, static_cast<double>(other));
        GIANT_CHECK(one > 0.2f && other < 0.06f);
        GIANT_CHECK(last.temperature == weather_preset(in)->temperature);
    };
    walk("fair", "blizzard", true);
    walk("clear", "snow", true);
    walk("blizzard", "clear", true); // (a warm clearing in the snow)
    walk("storm", "fair", false);
}

GIANT_TEST("weather zones: saved with scenes and worlds, strictly; bad ones refused") {
    Scene s;
    s.weather_zones = {zone("pass", "blizzard", 1000.5, -500.25, 600.0f, 200.0f), zone("wood", "fog", -3.0, 4.0, 90.0f, 90.0f)};
    s.weather_zones[1].enabled = false;
    s.weather_zones[1].strength = 0.25f;
    s.weather_everywhere = true;
    s.weather_on_lens = 0.75f;
    s.icicles = 0.25f;
    const std::string text = save_scene(s);
    Scene back;
    GIANT_CHECK(!load_scene(text, back) && back.weather_zones == s.weather_zones && save_scene(back) == text);
    Scene copy(back);
    GIANT_CHECK(back.icicles == 0.25f && copy.icicles == 0.25f && Scene{}.icicles == 1.0f && save_scene(Scene{}).find("icicles") == std::string::npos);
    GIANT_CHECK(back.weather_on_lens == 0.75f && copy.weather_on_lens == 0.75f && save_scene(Scene{}).find("weather_on_lens") == std::string::npos);
    GIANT_CHECK(back.weather_everywhere && copy.weather_everywhere && copy.weather_zones == s.weather_zones);
    Scene moved;
    moved = std::move(copy);
    GIANT_CHECK(moved.icicles == 0.25f && moved.weather_on_lens == 0.75f && moved.weather_everywhere && moved.weather_zones == s.weather_zones);
    Scene built(std::move(moved));
    GIANT_CHECK(built.icicles == 0.25f && built.weather_on_lens == 0.75f && built.weather_everywhere && !Scene{}.weather_everywhere && save_scene(Scene{}).find("weather_everywhere") == std::string::npos);
    GIANT_CHECK(save_scene(Scene{}).find("weather_zones") == std::string::npos);
    WorldIndex w;
    w.weather_zones = s.weather_zones;
    w.weather_everywhere = true;
    w.weather_on_lens = 0.5f;
    w.icicles = 0.0f;
    WorldIndex world_back;
    GIANT_CHECK(!load_world_index(save_world_index(w), world_back) && world_back.weather_zones == s.weather_zones && world_back.weather_everywhere && world_back.weather_on_lens == 0.5f && world_back.icicles == 0.0f);
    Scene none;
    std::string number = text;
    number.replace(number.find("\"weather_everywhere\": true"), 26, "\"weather_everywhere\": 1");
    GIANT_CHECK(load_scene(number, none).has_value());
    number = text;
    number.replace(number.find("\"weather_on_lens\": 0.75"), 23, "\"weather_on_lens\": 1.75");
    GIANT_CHECK(load_scene(number, none).has_value());
    // Damaged text: refused, and named.
    const auto refused = [&](const std::string& from, const std::string& to) {
        std::string bad = text;
        const usize at = bad.find(from);
        GIANT_CHECK(at != std::string::npos);
        bad.replace(at, from.size(), to);
        Scene into;
        const auto e = load_scene(bad, into);
        return e.has_value() && e->message.find("weather_zones") != std::string::npos;
    };
    GIANT_CHECK(refused("\"radius\": 600.0", "\"radius\": 5.0") && refused("\"radius\": 600.0", "\"radius\": 100.0")); // (edge past it)
    GIANT_CHECK(refused("\"name\": \"wood\"", "\"name\": \"pass\"") && refused("\"x\": 1000.5", "\"at\": 1000.5"));
    GIANT_CHECK(refused("\"cloud_cover\": 1.0", "\"cloud_cover\": 2.0") && refused("\"cloud_cover\": 1.0", "\"frogs\": 1.0"));
    // The rules by themselves.
    const WeatherZone good = s.weather_zones[0];
    GIANT_CHECK(weather_zone_problem(good).empty());
    const auto bad = [&](auto change) {
        WeatherZone z = good;
        change(z);
        return !weather_zone_problem(z).empty();
    };
    constexpr float nan = std::numeric_limits<float>::quiet_NaN();
    GIANT_CHECK(bad([](WeatherZone& z) { z.name = ""; }) && bad([](WeatherZone& z) { z.name = "a\nb"; }));
    GIANT_CHECK(bad([](WeatherZone& z) { z.x = std::nan(""); }) && bad([](WeatherZone& z) { z.z = 1e9; }));
    GIANT_CHECK(bad([](WeatherZone& z) { z.radius = nan; }) && bad([](WeatherZone& z) { z.edge = 0.0f; }) && bad([](WeatherZone& z) { z.edge = nan; }));
    GIANT_CHECK(bad([](WeatherZone& z) { z.strength = 1.5f; }) && bad([](WeatherZone& z) { z.weather.temperature = nan; }));
}

GIANT_TEST("weather zones: whatever zones meet, the weather at any place is one that could be set (a fuzz)") {
    std::mt19937 rng(20261224);
    const auto pick = [&rng](double lo, double hi) { return std::uniform_real_distribution<double>(lo, hi)(rng); };
    const auto names = weather_preset_names();
    int inside = 0;
    for (int round = 0; round < 300; ++round) {
        std::vector<WeatherZone> zones;
        for (usize i = 0; i < k_max_weather_zones; ++i) {
            const float radius = static_cast<float>(std::exp(pick(std::log(10.0), std::log(100000.0))));
            WeatherZone z = zone("z", std::string(names[rng() % names.size()]).c_str(), pick(-5000, 5000), pick(-5000, 5000), radius,
                                 static_cast<float>(pick(1.0, radius)));
            z.strength = static_cast<float>(pick(0, 1));
            z.enabled = rng() % 5 != 0;
            z.weather.wind_direction_degrees = static_cast<float>(pick(-360, 360));
            GIANT_CHECK(weather_zone_problem(z).empty());
            zones.push_back(z);
        }
        const Weather scene = *weather_preset(names[rng() % names.size()]);
        for (int at = 0; at < 20; ++at) {
            const double x = pick(-6000, 6000), z = pick(-6000, 6000);
            const Weather w = weather_at(scene, zones, x, z);
            GIANT_CHECK(!check_weather(w));
            // A step of 10 cm never changes the weather much (nothing pops underfoot).
            const Weather near = weather_at(scene, zones, x + 0.1, z);
            bool narrow = false; // (an edge under 5 m may)
            for (const WeatherZone& one : zones) narrow = narrow || (one.edge < 20.0f && weather_zone_weight(one, x, z) != weather_zone_weight(one, x + 0.1, z));
            if (!narrow) GIANT_CHECK(std::abs(near.precipitation - w.precipitation) < 0.05f && std::abs(near.fog_density - w.fog_density) < 0.05f);
            inside += w == scene ? 0 : 1;
        }
    }
    GIANT_CHECK(inside > 3000);
    // Places that are none: the scene's weather.
    const std::vector<WeatherZone> one{zone("z", "storm", 0, 0, 100.0f, 10.0f)};
    const Weather fair = *weather_preset("fair");
    GIANT_CHECK(weather_at(fair, one, std::nan(""), 0.0) == fair && weather_at(fair, one, std::numeric_limits<double>::infinity(), 0.0) == fair);
}
