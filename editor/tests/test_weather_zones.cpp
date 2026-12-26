// Weather zones in the editor: set, changed, listed and removed by command
// with undo; the view's weather and ground by where it stands; changes over
// seconds; and a storm of random orders that leaves it whole.
#include "../src/editor_commands.h"
#include "../src/mesh_library.h"
#include "../src/weather_state.h"

#include "giant_test.h"

#include "giant/world/weather.h"

#include <chrono>
#include <cmath>
#include <cstdio>
#include <random>
#include <string>

using namespace giant;
using namespace giant::editor;
using ai::Json;

namespace {

struct Fixture {
    ai::CommandRegistry commands;
    MeshLibrary meshes{nullptr};
    WeatherState weather;
    EditorState state;
    Fixture() {
        state.meshes = &meshes;
        state.weather = &weather;
        register_scene_commands(commands, state);
        register_weather_commands(commands, state);
        register_weather_zone_commands(commands, state);
    }
    ai::CommandResult run(const char* name, const Json& args = Json::object()) { return commands.execute(name, args, {}); }
    void step(double seconds) {
        weather.update(state.scene.weather, seconds, state.camera.position, state.scene_generation, state.scene.weather_zones,
                       !state.scene.weather_everywhere);
    }
    void steps(int count, double seconds) {
        for (int i = 0; i < count; ++i) step(seconds);
    }
};

} // namespace

GIANT_TEST("weather zones: set, changed, listed and removed by command, with undo") {
    Fixture f;
    GIANT_CHECK(f.run("set_weather", {{"preset", "fair"}}).ok);
    f.state.camera.position = {100.0, 5.0, -50.0};
    const auto made = f.run("set_weather_zone", {{"name", "pass"}, {"preset", "blizzard"}, {"radius", 300}});
    GIANT_CHECK(made.ok && made.value["x"] == 100.0 && made.value["z"] == -50.0 && made.value["edge"] == 100.0 &&
                made.value["view_in"] == 1.0 && made.value["ground"].is_null() && made.value["weather"]["precipitation"] == 1.0);
    GIANT_CHECK(f.run("set_weather_zone", {{"name", "pass"}, {"temperature", -30}}).ok);
    GIANT_CHECK(f.state.scene.weather_zones[0].weather.temperature == -30.0f && f.state.scene.weather_zones[0].weather.precipitation == 1.0f);
    // A smaller radius takes its edge with it; an edge past it is refused.
    GIANT_CHECK(f.run("set_weather_zone", {{"name", "pass"}, {"radius", 50}}).ok && f.state.scene.weather_zones[0].edge == 50.0f);
    GIANT_CHECK(!f.run("set_weather_zone", {{"name", "pass"}, {"edge", 60}}).ok);
    GIANT_CHECK(!f.run("set_weather_zone", {{"name", "pass"}, {"storms", 1}}).ok && !f.run("set_weather_zone", {{"name", "x"}, {"preset", "frogs"}}).ok);
    GIANT_CHECK(!f.run("set_weather_zone", {{"preset", "rain"}}).ok && f.state.scene.weather_zones.size() == 1);
    // One without a preset starts as the scene's weather.
    GIANT_CHECK(f.run("set_weather_zone", {{"name", "same"}, {"x", 5000}, {"z", 0}}).ok);
    GIANT_CHECK(f.state.scene.weather_zones[1].weather == world::local_weather(*f.state.scene.weather));
    auto report = f.run("get_weather_zones");
    GIANT_CHECK(report.value["count"] == 2 && report.value["view_in"] == 1 && report.value["scene_has_weather"] == true);
    GIANT_CHECK(f.run("get_weather_zones", {{"name", "same"}}).value["zones"].size() == 1 && !f.run("get_weather_zones", {{"name", "no"}}).ok);
    GIANT_CHECK(!f.run("remove_weather_zone").ok && !f.run("remove_weather_zone", {{"name", "no"}}).ok);
    GIANT_CHECK(f.run("remove_weather_zone", {{"name", "pass"}}).value["count"] == 1);
    GIANT_CHECK(f.run("undo").ok && f.state.scene.weather_zones.size() == 2 && f.state.scene.weather_zones[0].name == "pass");
    GIANT_CHECK(f.run("undo").ok && f.run("undo").ok && f.state.scene.weather_zones[0].radius == 300.0f);
    GIANT_CHECK(f.run("redo").ok && f.state.scene.weather_zones[0].radius == 50.0f);
    GIANT_CHECK(f.run("remove_weather_zone", {{"all", true}}).value["count"] == 0);
    for (usize i = 0; i < world::k_max_weather_zones; ++i) {
        GIANT_CHECK(f.run("set_weather_zone", {{"name", "z" + std::to_string(i)}}).ok);
    }
    GIANT_CHECK(!f.run("set_weather_zone", {{"name", "one more"}}).ok);
}

GIANT_TEST("weather zones: the view has the weather and the ground of where it stands, and a zone's ground goes on unseen") {
    Fixture f;
    GIANT_CHECK(f.run("set_weather", {{"preset", "fair"}, {"wind_direction_degrees", 90}}).ok);
    GIANT_CHECK(f.run("set_weather_zone", {{"name", "pass"}, {"preset", "blizzard"}, {"x", 2000}, {"z", 0}, {"radius", 500}, {"edge", 200},
                                           {"snow_cover", 0}, {"wind_direction_degrees", 0}}).ok);
    f.step(0.1);
    GIANT_CHECK(*f.weather.shown() == *f.state.scene.weather && f.weather.zones().size() == 1 && f.weather.zones()[0].here == 0.0f);
    // An hour of a blizzard over there, seen by nobody: it is snowed in; here it stays bare.
    f.steps(3600, 1.0);
    GIANT_CHECK(f.weather.zones()[0].ground.snow_cover > 0.9f && f.weather.ground().snow_cover == 0.0f);
    GIANT_CHECK(f.weather.ground_at(2000.0, 0.0).snow_cover > 0.9f && f.weather.ground_at(0.0, 0.0).snow_cover == 0.0f);
    // Walked in: the snow falls and lies, and nothing jumps on the way; the clouds drift as they did.
    const DVec3 before = f.weather.cloud_offset();
    float last = 0.0f, most = 0.0f;
    for (int x = 1400; x <= 2000; x += 2) {
        f.state.camera.position = {static_cast<double>(x), 0.0, 0.0};
        f.step(0.1);
        const float snow = f.weather.shown()->precipitation;
        most = std::max(most, std::abs(snow - last));
        last = snow;
    }
    const DVec3 after = f.weather.cloud_offset();
    GIANT_CHECK(most < 0.02f && last == 1.0f && f.weather.shown()->temperature == -12.0f && f.weather.ground().snow_cover > 0.9f);
    GIANT_CHECK(after.x - before.x > 100.0 && std::abs(after.z - before.z) < 1e-3); // (the scene's wind, not the zone's)
    GIANT_CHECK(f.weather.scene_ground().snow_cover == 0.0f);
    // Setting the scene's wet ground from inside does not take the zone's snow for the scene's.
    GIANT_CHECK(f.run("set_weather", {{"wetness", 0.5}}).ok);
    GIANT_CHECK(f.weather.scene_ground().wetness == 0.5f && f.weather.scene_ground().snow_cover == 0.0f && f.weather.ground().snow_cover > 0.9f);
    // The zone's own: there now.
    GIANT_CHECK(f.run("set_weather_zone", {{"name", "pass"}, {"snow_cover", 0.25}}).ok && f.weather.ground().snow_cover == 0.25f);
    // Without a weather there is no zone; back with one, its ground starts again.
    GIANT_CHECK(f.run("clear_weather").ok);
    f.step(0.1);
    GIANT_CHECK(!f.weather.shown() && f.weather.zones().empty() && f.weather.ground() == world::Ground{});
    GIANT_CHECK(f.run("set_weather", {{"preset", "clear"}}).ok);
    f.step(0.1);
    GIANT_CHECK(f.weather.ground().snow_cover == 0.25f);
}

GIANT_TEST("weather zones: the sea's ice is the scene's, in a zone as out of it") {
    Fixture f;
    GIANT_CHECK(f.run("set_weather", {{"preset", "fair"}, {"temperature", -20}, {"wind_speed", 0}, {"sea_ice", 0.5}}).ok);
    GIANT_CHECK(f.run("set_weather_zone", {{"name", "warm"}, {"preset", "rain"}, {"temperature", 20}, {"x", 0}, {"z", 0}, {"radius", 500}, {"edge", 100}}).ok);
    f.step(0.01);
    GIANT_CHECK(f.weather.zones()[0].here == 1.0f && f.weather.shown()->temperature == 20.0f);
    GIANT_CHECK(std::abs(f.weather.ground().sea_ice - 0.5f) < 0.01f);
    // Two hours in the warm zone, by the scene's frost: it closes, seen from in there and from outside alike.
    f.steps(7200, 1.0);
    const float inside = f.weather.ground().sea_ice;
    GIANT_CHECK(inside > 0.9f && f.weather.ground().ice == 0.0f && f.weather.scene_ground().ice > 0.9f);
    GIANT_CHECK(f.weather.scene_ground().sea_ice == inside && f.weather.ground_at(9000.0, 0.0).sea_ice == inside);
}

GIANT_TEST("weather zones: a change comes in over its seconds, travels, and ends where it is going") {
    Fixture f;
    GIANT_CHECK(f.run("set_weather", {{"preset", "clear"}}).ok);
    f.step(0.1);
    GIANT_CHECK(f.run("set_weather_zone", {{"name", "rain"}, {"preset", "storm"}, {"radius", 400}, {"over_seconds", 10}}).ok);
    f.step(0.0);
    GIANT_CHECK(f.weather.shown()->precipitation == 0.0f); // (up from nothing)
    f.steps(5, 1.0);
    GIANT_CHECK(std::abs(f.weather.shown()->precipitation - 0.125f) < 1e-3f);
    f.steps(6, 1.0);
    GIANT_CHECK(f.weather.shown()->precipitation == 1.0f);
    // It moves off: over its seconds, not at once.
    GIANT_CHECK(f.run("set_weather_zone", {{"name", "rain"}, {"x", 1000}, {"over_seconds", 100}}).ok);
    f.steps(20, 1.0);
    GIANT_CHECK(f.weather.shown()->precipitation == 1.0f && std::abs(f.weather.zones()[0].zone.x - 200.0) < 1e-6);
    f.steps(20, 1.0);
    GIANT_CHECK(f.weather.shown()->precipitation == 0.0f);
    // Switched off half way: goes on from there, down to nothing; undone at once: back.
    GIANT_CHECK(f.run("set_weather_zone", {{"name", "rain"}, {"x", 0}}).ok);
    f.step(0.1);
    GIANT_CHECK(f.weather.shown()->precipitation == 1.0f);
    GIANT_CHECK(f.run("set_weather_zone", {{"name", "rain"}, {"enabled", false}, {"over_seconds", 4}}).ok);
    f.steps(2, 1.0);
    GIANT_CHECK(std::abs(f.weather.shown()->precipitation - 0.125f) < 1e-3f);
    f.steps(3, 1.0);
    GIANT_CHECK(f.weather.shown()->precipitation == 0.0f);
    GIANT_CHECK(f.run("undo").ok);
    f.step(0.1);
    GIANT_CHECK(f.weather.shown()->precipitation == 1.0f);
}

GIANT_TEST("weather zones: asked again mid-change, remade in one frame, brought back by an undo; the sky is given the nearest") {
    Fixture f;
    GIANT_CHECK(f.run("set_weather", {{"preset", "clear"}}).ok);
    GIANT_CHECK(f.run("set_weather_zone", {{"name", "pass"}, {"preset", "blizzard"}, {"snow_cover", 0}}).ok);
    f.step(0.1);
    // The same end over other seconds: those count, from here.
    GIANT_CHECK(f.run("set_weather_zone", {{"name", "pass"}, {"strength", 0}, {"over_seconds", 60}}).ok);
    f.step(1.0);
    GIANT_CHECK(std::abs(f.weather.zone_remaining("pass") - 59.0) < 1e-6 && f.run("get_weather_zones").value["view_in"] == 1);
    GIANT_CHECK(f.run("set_weather_zone", {{"name", "pass"}, {"strength", 0}, {"over_seconds", 2}}).ok);
    f.steps(2, 1.0);
    GIANT_CHECK(f.weather.shown()->precipitation == 0.0f && f.weather.zone_remaining("pass") == 0.0 && f.weather.zone_remaining("no") == 0.0);
    // Snowed in, taken away and brought back by an undo: its snow still lies.
    f.weather.set_zone_ground("pass", {0.0f, 0.8f, 0.0f});
    GIANT_CHECK(f.run("remove_weather_zone", {{"name", "pass"}}).ok);
    f.step(0.1);
    GIANT_CHECK(f.weather.zones().empty() && f.run("undo").ok);
    f.step(0.0);
    GIANT_CHECK(f.weather.zones().size() == 1 && std::abs(f.weather.zones()[0].ground.snow_cover - 0.8f) < 0.01f);
    // Taken away and another of its name made before the next frame: a new one, up from nothing where it stands.
    GIANT_CHECK(f.run("remove_weather_zone", {{"name", "pass"}}).ok);
    GIANT_CHECK(f.run("set_weather_zone", {{"name", "pass"}, {"preset", "snow"}, {"x", 9000}, {"snow_cover", 0.1}, {"over_seconds", 10}}).ok);
    f.step(0.0);
    GIANT_CHECK(f.weather.zones()[0].zone.x == 9000.0 && f.weather.zones()[0].zone.strength == 0.0f && f.weather.zones()[0].ground.snow_cover == 0.1f);
    // Undone back past it, step by step or at once: the first one with its own snow, not the second's.
    f.weather.set_zone_ground("pass", {0.0f, 0.3f, 0.0f});
    GIANT_CHECK(f.run("undo").ok && f.run("undo").ok);
    f.step(0.0);
    GIANT_CHECK(f.weather.zones().size() == 1 && f.weather.zones()[0].zone.x == 0.0 && std::abs(f.weather.zones()[0].ground.snow_cover - 0.8f) < 0.01f);
    GIANT_CHECK(f.run("redo").ok);
    f.step(0.0);
    GIANT_CHECK(f.weather.zones().empty() && f.run("redo").ok);
    f.step(0.0);
    GIANT_CHECK(f.weather.zones()[0].zone.x == 9000.0 && std::abs(f.weather.zones()[0].ground.snow_cover - 0.3f) < 0.01f);
    // Made and changed again before a frame: the ground given last. Set as it is now, and told so at once.
    f.weather.set_ground({0.5f, 0.0f, 0.0f});
    GIANT_CHECK(f.run("set_weather_zone", {{"name", "twice"}}).ok && f.run("set_weather_zone", {{"name", "twice"}, {"snow_cover", 1}}).ok);
    f.step(0.0);
    GIANT_CHECK(f.weather.zones()[1].ground.snow_cover == 1.0f && f.weather.zones()[1].ground.wetness == 0.5f);
    GIANT_CHECK(f.run("set_weather_zone", {{"name", "twice"}, {"enabled", false}}).value["view_in"] == 0.0f);
    GIANT_CHECK(f.run("remove_weather_zone", {{"name", "twice"}}).ok);
    f.step(0.0);
    // One made as the weather there is has the ground there is, not a bare circle.
    f.weather.set_ground({0.5f, 0.25f, 0.0f});
    GIANT_CHECK(f.run("set_weather_zone", {{"name", "same"}}).ok);
    f.step(0.0);
    GIANT_CHECK(f.weather.ground().wetness == 0.5f && f.weather.ground().snow_cover == 0.25f);
    // More than a frame draws: the nearest, in the scene's order, the one stood in always.
    GIANT_CHECK(f.run("remove_weather_zone", {{"all", true}}).ok);
    for (int i = 0; i < 12; ++i) {
        GIANT_CHECK(f.run("set_weather_zone", {{"name", "z" + std::to_string(i)}, {"x", 100 * i}, {"radius", 5000 - 400 * i}, {"preset", "fog"}}).ok);
    }
    GIANT_CHECK(f.run("set_weather_zone", {{"name", "small"}, {"x", 0}, {"z", 0}, {"radius", 20}, {"preset", "clear"}}).ok);
    f.step(0.1);
    render::Sky sky = weather_sky(f.state.scene.lighting, f.weather.shown(), {}, f.weather.ground(), 0.0);
    weather_sky_zones(sky, f.weather, {});
    GIANT_CHECK(sky.zone_count == render::k_max_sky_zones && sky.zones[sky.zone_count - 1].radius == 20.0f);
    for (u32 i = 1; i + 1 < sky.zone_count; ++i) GIANT_CHECK(sky.zones[i].radius < sky.zones[i - 1].radius);
    GIANT_CHECK(sky.zones[0].here.fog_density > 0.01f && sky.outside.fog_density < 0.001f);
    GIANT_CHECK(f.run("remove_weather_zone", {{"all", true}}).ok);
    f.step(0.1);
    weather_sky_zones(sky, f.weather, {});
    GIANT_CHECK(sky.zone_count == 0);
    // What falls in one is told apart from its fog, whose height is its own again.
    GIANT_CHECK(f.run("set_weather_zone", {{"name", "squall"}, {"x", 3000}, {"preset", "blizzard"}}).ok);
    f.step(0.1);
    weather_sky_zones(sky, f.weather, {});
    const render::SkyPlace& squall = sky.zones[0].here;
    GIANT_CHECK(sky.zone_count == 1 && sky.zones[0].bank == 1.0f && squall.falling_snow > 0.01f && squall.falling_rain == 0.0f);
    GIANT_CHECK(std::abs(squall.falling_snow + squall.rest_density - squall.fog_density) < 1e-5f && squall.rest_falloff > squall.fog_falloff);
}

GIANT_TEST("weather zones: switched to the same weather everywhere and back, at once or over seconds") {
    Fixture f;
    GIANT_CHECK(f.run("set_weather", {{"preset", "fair"}}).ok);
    GIANT_CHECK(f.run("set_weather_zone", {{"name", "pass"}, {"preset", "blizzard"}, {"x", 0}, {"z", 0}, {"radius", 500}, {"snow_cover", 0.5}}).ok);
    f.step(0.1);
    render::Sky sky;
    sky.on = true;
    const auto drawn = [&] {
        weather_sky_zones(sky, f.weather, f.state.camera.position);
        return sky.zone_count;
    };
    GIANT_CHECK(f.weather.shown()->precipitation == 1.0f && drawn() == 1 && sky.zones[0].strength == 1.0f);
    // Off at once: the scene's weather and ground in the zone's middle, nothing to draw; the zone is kept, snowed on unseen.
    auto r = f.run("use_weather_zones", {{"on", false}});
    GIANT_CHECK(r.ok && r.value["on"] == false && r.value["count"] == 1 && r.value["view_in"] == 0 && r.value["zones"][0]["view_in"] == 0.0);
    f.step(0.1);
    GIANT_CHECK(*f.weather.shown() == *f.state.scene.weather && f.weather.ground().snow_cover == 0.0f && drawn() == 0);
    GIANT_CHECK(f.weather.ground_at(0.0, 0.0).snow_cover == 0.0f);
    const float before = f.weather.zones()[0].ground.snow_cover;
    f.steps(600, 1.0);
    GIANT_CHECK(f.weather.zones()[0].ground.snow_cover > before && f.weather.ground().snow_cover == 0.0f);
    // The same again changes nothing, and is no step to undo; an undo has the zones back, a redo takes them.
    GIANT_CHECK(f.run("use_weather_zones", {{"on", false}}).ok && f.run("undo").ok && !f.state.scene.weather_everywhere);
    f.step(0.1);
    GIANT_CHECK(f.weather.shown()->precipitation == 1.0f && drawn() == 1);
    GIANT_CHECK(f.run("redo").ok && f.state.scene.weather_everywhere);
    f.step(0.1);
    // Back over four seconds: up without a jump, the drawn zone with it, turned round halfway.
    GIANT_CHECK(f.run("use_weather_zones", {{"on", true}, {"over_seconds", 4}}).ok);
    float last = 0.0f, most = 0.0f, thick = 0.0f, clouds = 0.0f, clouds_most = 0.0f;
    // What a ray through the middle of the zone's snowfall loses, seen from outside.
    const auto depth = [&] { return sky.zones[0].strength * (sky.zones[0].here.falling_snow - sky.outside.falling_snow) * 1000.0f; };
    const float whole = [&] {
        WeatherState other;
        other.update(f.state.scene.weather, 0.1, {}, 1, f.state.scene.weather_zones);
        weather_sky_zones(sky, other, {});
        return depth();
    }();
    const auto watch = [&](int steps) {
        for (int i = 0; i < steps; ++i) {
            f.step(0.1);
            most = std::max(most, std::abs(f.weather.zones_share() - last));
            last = f.weather.zones_share();
            GIANT_CHECK((drawn() == 1) == (last > 0.0f) && (last == 0.0f || sky.zones[0].strength == last));
            if (last > 0.0f) thick = depth();
            // (Its clouds evenly all the way: with the cube they closed in the last tenth.)
            const float now = last <= 0.0f ? 0.0f : sky.zones[0].cloud_strength < 0.0f ? 1.0f : sky.zones[0].cloud_strength;
            clouds_most = std::max(clouds_most, std::abs(now - clouds));
            clouds = now;
        }
    };
    watch(20);
    GIANT_CHECK(std::abs(last - 0.125f) < 0.01f && f.weather.zones_on_remaining() > 1.9);
    // Half way, a snowfall nothing is seen through when whole lets some light by, and hides some.
    GIANT_CHECK(whole > 5.0f && thick < 2.0f && thick > 0.01f * whole);
    GIANT_CHECK(std::abs(clouds - 0.5f) < 0.01f);
    GIANT_CHECK(std::abs(f.run("get_weather_zones").value["zones"][0]["view_in"].get<float>() - 0.125f) < 0.01f);
    GIANT_CHECK(f.run("use_weather_zones", {{"on", false}, {"over_seconds", 2}}).ok);
    watch(10);
    GIANT_CHECK(std::abs(last - 0.0156f) < 0.005f);
    GIANT_CHECK(f.run("use_weather_zones", {{"on", true}, {"over_seconds", 2}}).ok);
    watch(25);
    GIANT_CHECK(clouds == 1.0f && clouds_most < 0.045f); // (0.0375 a step, coming back from a quarter in 2 s)
    GIANT_CHECK(last == 1.0f && most < 0.12f && f.weather.zones_on_remaining() == 0.0 && f.weather.shown()->precipitation == 1.0f);
    // Without a weather a change under way is over; so it is told.
    GIANT_CHECK(f.run("use_weather_zones", {{"on", false}, {"over_seconds", 100}}).ok);
    f.step(1.0);
    GIANT_CHECK(f.weather.zones_on_remaining() > 0.0 && f.run("clear_weather").ok);
    f.step(0.1);
    GIANT_CHECK(f.weather.zones_on_remaining() == 0.0 && f.run("get_weather_zones").value["zones"][0]["view_in"] == 0.0);
    GIANT_CHECK(f.run("use_weather_zones", {{"on", true}}).ok && f.run("set_weather", {{"preset", "fair"}}).ok);
    f.step(0.1);
    GIANT_CHECK(f.weather.zones_share() == 1.0f);
    // A scene that opens with it off starts so, whatever was on its way.
    GIANT_CHECK(f.run("use_weather_zones", {{"on", false}, {"over_seconds", 100}}).ok);
    ++f.state.scene_generation;
    f.step(0.1);
    GIANT_CHECK(f.weather.zones_share() == 0.0f && f.weather.zones_on_remaining() == 0.0);
    GIANT_CHECK(!f.run("use_weather_zones").ok && !f.run("use_weather_zones", {{"on", 1}}).ok && !f.run("use_weather_zones", {{"on", true}, {"over_seconds", -1}}).ok);
}

GIANT_TEST("weather zones: one coming up or going, turned round on its way, has no jump in its fog or its clouds") {
    Fixture f;
    GIANT_CHECK(f.run("set_weather", {{"preset", "fair"}}).ok);
    f.step(0.1);
    render::Sky sky;
    sky.on = true;
    float fog = 0.0f, clouds = 0.0f, fog_most = 0.0f, clouds_most = 0.0f;
    const auto watch = [&](int steps) {
        for (int i = 0; i < steps; ++i) {
            f.step(0.1);
            weather_sky_zones(sky, f.weather, {});
            const bool there = sky.zone_count == 1;
            const render::SkyZone& z = sky.zones[0];
            const float fog_now = there ? z.strength * (z.here.fog_density - sky.outside.fog_density) : 0.0f;
            const float clouds_now = !there ? 0.0f : z.cloud_strength < 0.0f ? z.strength : z.cloud_strength;
            fog_most = std::max(fog_most, std::abs(fog_now - fog));
            clouds_most = std::max(clouds_most, std::abs(clouds_now - clouds));
            fog = fog_now;
            clouds = clouds_now;
        }
    };
    const auto order = [&](bool on, double seconds) {
        return f.run("set_weather_zone", {{"name", "z"}, {"preset", "fog"}, {"x", 0}, {"z", 0}, {"radius", 500}, {"enabled", on}, {"over_seconds", seconds}}).ok;
    };
    GIANT_CHECK(order(true, 5.0));
    watch(60);
    const float whole = fog;
    GIANT_CHECK(whole > 0.0f && clouds == 1.0f && clouds_most < 0.025f && fog_most < 0.12f * whole);
    GIANT_CHECK(order(false, 5.0));
    watch(20);
    GIANT_CHECK(std::abs(clouds - 0.6f) < 0.02f);
    GIANT_CHECK(order(true, 5.0));
    watch(20);
    GIANT_CHECK(order(false, 5.0));
    watch(60);
    GIANT_CHECK(fog == 0.0f && clouds == 0.0f && clouds_most < 0.05f && fog_most < 0.12f * whole);
}

GIANT_TEST("weather zones: thousands of random orders, jumps and steps leave a weather that could be set, for next to nothing") {
    Fixture f;
    GIANT_CHECK(f.run("set_weather", {{"preset", "rain"}}).ok);
    std::mt19937 rng(7);
    const auto pick = [&rng](double lo, double hi) { return std::uniform_real_distribution<double>(lo, hi)(rng); };
    const auto names = world::weather_preset_names();
    const auto unit = [](float v) { return v >= 0.0f && v <= 1.0f; };
    for (int i = 0; i < 4000; ++i) {
        const std::string name = "z" + std::to_string(rng() % 24);
        switch (rng() % 13) {
        case 0: (void)f.run("remove_weather_zone", {{"name", name}}); break;
        case 1: (void)f.run("undo"); break;
        case 2: (void)f.run("redo"); break;
        case 3: (void)f.run("set_weather", {{"preset", std::string(names[rng() % names.size()])}, {"over_seconds", pick(0, 5)}, {"changes", pick(0, 1)}}); break;
        case 4: (void)f.run("set_weather_zone", {{"name", name}, {"snow_cover", pick(0, 1)}, {"wetness", pick(0, 1)}}); break;
        case 5: if (rng() % 8 == 0) (void)f.run("clear_weather"); break;
        case 6: (void)f.run("set_weather_zone", {{"name", name}, {"enabled", rng() % 2 == 0}, {"over_seconds", pick(0, 3)}}); break;
        case 7: ++f.state.scene_generation; break;
        case 8: (void)f.run("use_weather_zones", {{"on", rng() % 2 == 0}, {"over_seconds", pick(-1, 3) < 0 ? 0.0 : 2.0}}); break;
        default:
            (void)f.run("set_weather_zone", {{"name", name}, {"preset", std::string(names[rng() % names.size()])}, {"x", pick(-2000, 2000)},
                                       {"z", pick(-2000, 2000)}, {"radius", pick(10, 3000)}, {"strength", pick(0, 1)}, {"over_seconds", pick(-1, 3) < 0 ? 0.0 : 2.0}});
        }
        f.state.camera.position = {pick(-3000, 3000), 0.0, pick(-3000, 3000)};
        f.step(pick(0, 1));
        GIANT_CHECK(f.weather.shown().has_value() == f.state.scene.weather.has_value());
        if (f.weather.shown()) {
            GIANT_CHECK(!world::check_weather(*f.weather.shown()));
            GIANT_CHECK(f.weather.zones().size() == f.state.scene.weather_zones.size());
            for (usize z = 0; z < f.weather.zones().size(); ++z) {
                GIANT_CHECK(f.weather.zones()[z].zone.name == f.state.scene.weather_zones[z].name);
                const world::Ground& g = f.weather.zones()[z].ground;
                GIANT_CHECK(unit(g.wetness) && unit(g.snow_cover) && unit(g.ice));
            }
        }
        GIANT_CHECK(unit(f.weather.zones_share()));
        const world::Ground g = f.weather.ground();
        GIANT_CHECK(unit(g.wetness) && unit(g.snow_cover) && unit(g.ice));
        const world::Ground here = f.weather.ground_at(f.state.camera.position.x, f.state.camera.position.z);
        GIANT_CHECK(here == g);
    }
    // Left alone, every zone arrives where the scene has it.
    if (!f.state.scene.weather) GIANT_CHECK(f.run("set_weather", {{"preset", "fair"}}).ok);
    f.steps(10, 1.0);
    GIANT_CHECK(f.weather.zones_share() == (f.state.scene.weather_everywhere ? 0.0f : 1.0f));
    for (usize z = 0; z < f.weather.zones().size(); ++z) {
        const world::WeatherZone& to = f.state.scene.weather_zones[z];
        const world::WeatherZone& is = f.weather.zones()[z].zone;
        GIANT_CHECK(is.x == to.x && is.radius == to.radius && is.weather == to.weather && is.strength == (to.enabled ? to.strength : 0.0f));
    }
    // The most zones there can be, all over the view: a frame's worth of them.
    for (usize i = 0; i < world::k_max_weather_zones; ++i) (void)f.run("set_weather_zone", {{"name", "most" + std::to_string(i)}, {"preset", "snow"}});
    const auto start = std::chrono::steady_clock::now();
    f.steps(1000, 0.01);
    const double us = std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - start).count() / 1000.0;
    std::printf("weather zones: %zu cost %.1f us a frame\n", f.weather.zones().size(), us);
    GIANT_CHECK(us < 3000.0); // (a debug build with checks on a busy machine: tens to hundreds)
}

GIANT_TEST("weather zones: moved and sized as a thing with handles is, by position and size") {
    Fixture f;
    GIANT_CHECK(f.run("set_weather", {{"preset", "fair"}}).ok);
    GIANT_CHECK(f.run("set_weather_zone", {{"name", "wood"}, {"preset", "fog"}, {"x", 10}, {"z", 20}, {"radius", 300}, {"edge", 100}}).ok);
    const auto zone = [&]() -> const world::WeatherZone& { return f.state.scene.weather_zones[0]; };
    GIANT_CHECK(f.run("set_weather_zone", {{"name", "wood"}, {"position", {500, 33, -700}}}).ok);
    GIANT_CHECK(zone().x == 500.0 && zone().z == -700.0 && zone().radius == 300.0f && zone().edge == 100.0f);
    // Whichever side across is pulled, it stays round, its edge in proportion; its height is nothing to it.
    GIANT_CHECK(f.run("set_weather_zone", {{"name", "wood"}, {"size", {1200, 600, 600}}}).ok && zone().radius == 600.0f && zone().edge == 200.0f);
    GIANT_CHECK(f.run("set_weather_zone", {{"name", "wood"}, {"size", {1200, 600, 300}}}).ok && zone().radius == 150.0f && zone().edge == 50.0f);
    GIANT_CHECK(f.run("set_weather_zone", {{"name", "wood"}, {"size", {300, 9000, 300}}}).ok && zone().radius == 150.0f && zone().edge == 50.0f);
    // Pulled through nothing, or past the widest: held.
    GIANT_CHECK(f.run("set_weather_zone", {{"name", "wood"}, {"size", {0, 0, 0}}}).ok && zone().radius == world::k_least_zone_radius && zone().edge >= 1.0f);
    GIANT_CHECK(f.run("set_weather_zone", {{"name", "wood"}, {"size", {200000, 1, 1}}}).ok && zone().radius == world::k_most_zone_radius &&
                zone().edge <= zone().radius);
    GIANT_CHECK(!f.run("set_weather_zone", {{"name", "wood"}, {"position", {0, 0, 0}}, {"x", 1}}).ok);
    GIANT_CHECK(!f.run("set_weather_zone", {{"name", "wood"}, {"size", {10, 10, 10}}, {"radius", 50}}).ok);
    GIANT_CHECK(!f.run("set_weather_zone", {{"name", "wood"}, {"position", {0, 0}}}).ok);
    GIANT_CHECK(f.run("undo").ok && f.run("undo").ok && f.run("undo").ok && zone().radius == 600.0f);
}

GIANT_TEST("weather zones: another name leaves a zone as it is, its ground and a change under way too, there and back") {
    Fixture f;
    GIANT_CHECK(f.run("set_weather", {{"preset", "fair"}}).ok);
    GIANT_CHECK(f.run("set_weather_zone", {{"name", "a"}, {"preset", "blizzard"}, {"snow_cover", 0.25}}).ok);
    GIANT_CHECK(f.run("set_weather_zone", {{"name", "b"}, {"preset", "fog"}}).ok);
    f.steps(20, 1.0);
    GIANT_CHECK(f.run("set_weather_zone", {{"name", "a"}, {"strength", 0.5}, {"over_seconds", 100}}).ok);
    f.steps(40, 1.0);
    const float snow = f.weather.zones()[0].ground.snow_cover;
    const double left = f.weather.zone_remaining("a");
    const world::WeatherZone shown = f.weather.zones()[0].zone;
    GIANT_CHECK(snow > 0.25f && left > 50.0 && left < 70.0);
    const auto as_it_was = [&](const char* name) {
        f.step(0.0);
        const WeatherState::Zone& z = f.weather.zones()[0];
        return f.state.scene.weather_zones.size() == 2 && f.state.scene.weather_zones[0].name == name && z.zone.name == name &&
               z.ground.snow_cover == snow && f.weather.zone_remaining(name) == left && z.zone.strength == shown.strength;
    };
    GIANT_CHECK(f.run("set_weather_zone", {{"name", "a"}, {"new_name", "pass"}}).ok && as_it_was("pass"));
    GIANT_CHECK(f.run("undo").ok && as_it_was("a"));
    GIANT_CHECK(f.run("redo").ok && as_it_was("pass"));
    // Its own name again is no change; a taken one, none, or one given with other things is refused.
    GIANT_CHECK(f.run("set_weather_zone", {{"name", "pass"}, {"new_name", "pass"}}).ok);
    GIANT_CHECK(!f.run("set_weather_zone", {{"name", "pass"}, {"new_name", "b"}}).ok);
    GIANT_CHECK(!f.run("set_weather_zone", {{"name", "pass"}, {"new_name", ""}}).ok);
    GIANT_CHECK(!f.run("set_weather_zone", {{"name", "pass"}, {"new_name", "two\nlines"}}).ok);
    GIANT_CHECK(!f.run("set_weather_zone", {{"name", "a"}, {"new_name", "c"}}).ok);
    GIANT_CHECK(!f.run("set_weather_zone", {{"name", "pass"}, {"new_name", "c"}, {"radius", 50}}).ok);
    GIANT_CHECK(as_it_was("pass"));
    // Renamed before the weather was ever shown it.
    GIANT_CHECK(f.run("set_weather_zone", {{"name", "new"}, {"over_seconds", 10}}).ok && f.run("set_weather_zone", {{"name", "new"}, {"new_name", "newer"}}).ok);
    f.step(1.0);
    GIANT_CHECK(f.weather.zones()[2].zone.name == "newer" && f.weather.zone_remaining("newer") > 5.0);
}

GIANT_TEST("weather zones: a size dragged small and back gives the edge it had, and one too wide is held") {
    Fixture f;
    GIANT_CHECK(f.run("set_weather", {{"preset", "fair"}}).ok);
    GIANT_CHECK(f.run("set_weather_zone", {{"name", "a"}, {"radius", 600}, {"edge", 20}}).ok);
    const auto drag = [&](double across, u64 group) {
        return f.commands.execute("set_weather_zone", {{"name", "a"}, {"size", {across, across, across}}}, {group, true}).ok;
    };
    const auto zone = [&]() -> const world::WeatherZone& { return f.state.scene.weather_zones[0]; };
    for (double across = 1200.0; across > 0.0; across -= 37.0) GIANT_CHECK(drag(across, 5));
    GIANT_CHECK(zone().radius <= 20.0f && zone().edge == 1.0f);
    for (double across = 20.0; across <= 1200.0; across += 59.0) GIANT_CHECK(drag(across, 5));
    GIANT_CHECK(drag(1200.0, 5) && zone().radius == 600.0f && std::abs(zone().edge - 20.0f) < 0.01f);
    // The next drag begins from what it is then.
    GIANT_CHECK(f.run("set_weather_zone", {{"name", "a"}, {"edge", 300}}).ok && drag(600.0, 6) && std::abs(zone().edge - 150.0f) < 0.01f);
    GIANT_CHECK(drag(5e8, 6) && zone().radius == world::k_most_zone_radius);
    GIANT_CHECK(f.run("undo").ok && zone().radius == 600.0f && zone().edge == 300.0f);
    // A new one is as wide as its larger side.
    GIANT_CHECK(f.run("set_weather_zone", {{"name", "b"}, {"size", {1200, 1, 400}}}).ok && f.state.scene.weather_zones[1].radius == 600.0f);
}

GIANT_TEST("weather zones: a rename among zones gone and brought back leaves each its own ground") {
    const auto snow_of = [](Fixture& f, const char* name) {
        for (const WeatherState::Zone& z : f.weather.zones()) {
            if (z.zone.name == name) return z.ground.snow_cover;
        }
        return -1.0f;
    };
    const auto make = [](Fixture& f, const char* name, double x, double snow) {
        GIANT_CHECK(f.run("set_weather_zone", {{"name", name}, {"preset", "clear"}, {"temperature", -20}, {"snow_cover", snow}, {"x", x}, {"z", 0}}).ok);
    };
    const auto lies = [](Fixture& f, const char* name, float snow) { // (as its weather has left it, not as it starts)
        f.weather.set_zone_ground(name, {0.0f, snow, 0.0f});
    };
    { // Renamed, taken away, and both undone with no frame between.
        Fixture f;
        GIANT_CHECK(f.run("set_weather", {{"preset", "clear"}}).ok);
        make(f, "a", 0, 0.2);
        f.step(0.0);
        lies(f, "a", 0.7f);
        GIANT_CHECK(f.run("set_weather_zone", {{"name", "a"}, {"new_name", "b"}}).ok);
        f.step(0.0);
        GIANT_CHECK(f.run("remove_weather_zone", {{"name", "b"}}).ok);
        f.step(0.0);
        GIANT_CHECK(f.run("undo").ok && f.run("undo").ok);
        f.step(0.0);
        GIANT_CHECK(snow_of(f, "a") == 0.7f);
    }
    { // Given the name of one taken away in the same place, then moved there and back.
        Fixture f;
        GIANT_CHECK(f.run("set_weather", {{"preset", "clear"}}).ok);
        make(f, "a", 0, 0.2);
        f.step(0.0);
        lies(f, "a", 0.7f);
        GIANT_CHECK(f.run("remove_weather_zone", {{"name", "a"}}).ok);
        f.step(0.0);
        make(f, "b", 0, 0.4);
        f.step(0.0);
        GIANT_CHECK(f.run("set_weather_zone", {{"name", "b"}, {"new_name", "a"}}).ok && f.run("set_weather_zone", {{"name", "a"}, {"x", 900}}).ok);
        f.step(0.0);
        GIANT_CHECK(f.run("undo").ok);
        f.step(0.0);
        GIANT_CHECK(snow_of(f, "a") == 0.4f);
    }
    { // Given the name of one taken away in the same frame.
        Fixture f;
        GIANT_CHECK(f.run("set_weather", {{"preset", "clear"}}).ok);
        make(f, "b", 5000, 0.2);
        make(f, "a", 0, 0.4);
        f.step(0.0);
        lies(f, "b", 0.9f);
        lies(f, "a", 0.6f);
        GIANT_CHECK(f.run("remove_weather_zone", {{"name", "b"}}).ok && f.run("set_weather_zone", {{"name", "a"}, {"new_name", "b"}}).ok);
        f.step(0.0);
        GIANT_CHECK(f.weather.zones().size() == 1 && snow_of(f, "b") == 0.6f);
        GIANT_CHECK(f.run("undo").ok && f.run("undo").ok);
        f.step(0.0);
        GIANT_CHECK(snow_of(f, "a") == 0.6f && snow_of(f, "b") == 0.9f);
    }
    { // A game saved under the old name, loaded; then the rename undone.
        Fixture f;
        GIANT_CHECK(f.run("set_weather", {{"preset", "clear"}}).ok);
        make(f, "a", 0, 0.2);
        GIANT_CHECK(f.run("set_weather_zone", {{"name", "a"}, {"new_name", "b"}}).ok);
        f.step(0.0);
        const std::vector<std::pair<std::string, world::Ground>> saved = {{"a", {0.0f, 0.8f, 0.0f}}};
        f.weather.keep_gone_zones(saved, f.state.scene.weather_zones);
        GIANT_CHECK(f.run("undo").ok);
        f.step(0.0);
        GIANT_CHECK(snow_of(f, "a") == 0.8f);
        GIANT_CHECK(f.run("set_weather_zone", {{"name", "a"}, {"x", 40}}).ok);
        f.step(0.0);
        GIANT_CHECK(snow_of(f, "a") == 0.8f);
    }
    { // Undone when its old name was taken meanwhile by one made with no undo step: never two of one name.
        Fixture f;
        GIANT_CHECK(f.run("set_weather", {{"preset", "clear"}}).ok);
        make(f, "a", 0, 0.2);
        GIANT_CHECK(f.run("set_weather_zone", {{"name", "a"}, {"new_name", "b"}}).ok);
        GIANT_CHECK(f.commands.execute("set_weather_zone", {{"name", "a"}, {"x", 9}}, {0, false}).ok);
        (void)f.run("undo").ok;
        GIANT_CHECK(f.state.scene.weather_zones.size() == 2 && f.state.scene.weather_zones[0].name != f.state.scene.weather_zones[1].name);
    }
}
