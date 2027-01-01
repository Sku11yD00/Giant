#include <limits>
// Weather in the editor: set, blended over seconds, cleared, undone; the
// clouds drift on the wind; the renderer's sky and light follow.
#include "../src/editor_commands.h"
#include "../src/mesh_library.h"
#include "../src/weather_state.h"

#include "giant_test.h"

#include "giant/world/weather.h"

#include <algorithm>
#include <utility>
#include <vector>
#include <array>
#include <cmath>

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
    }
    ai::CommandResult run(const char* name, const Json& args = Json::object()) {
        return commands.execute(name, args, {});
    }
};

} // namespace

GIANT_TEST("weather commands: set from a preset and fields, get, clear, all undoable") {
    Fixture f;
    GIANT_CHECK(!f.state.scene.weather.has_value());
    GIANT_CHECK(f.run("get_weather").ok && f.run("get_weather").value["weather"].is_null());
    ai::CommandResult r = f.run("set_weather", {{"preset", "storm"}, {"wind_speed", 12}});
    GIANT_CHECK(r.ok);
    GIANT_CHECK(f.state.scene.weather && f.state.scene.weather->cloud_cover == 1.0f &&
                f.state.scene.weather->wind_speed == 12.0f);
    // Fields alone change the weather now.
    GIANT_CHECK(f.run("set_weather", {{"fog_density", 0.5}}).ok);
    GIANT_CHECK(f.state.scene.weather->fog_density == 0.5f && f.state.scene.weather->cloud_cover == 1.0f);
    GIANT_CHECK(!f.run("set_weather", {{"preset", "sunny with frogs"}}).ok);
    GIANT_CHECK(!f.run("set_weather", {{"cloud_cover", 3}}).ok);
    GIANT_CHECK(!f.run("set_weather", {{"weather", 1}}).ok);
    // The rainbow: the same.
    GIANT_CHECK(f.run("set_weather", {{"rainbow", 0.5}}).ok && f.state.scene.weather->rainbow == 0.5f);
    GIANT_CHECK(f.run("get_weather").value["weather"]["rainbow"].get<float>() == 0.5f);
    GIANT_CHECK(!f.run("set_weather", {{"rainbow", -0.5}}).ok && f.state.scene.weather->rainbow == 0.5f);
    GIANT_CHECK(f.run("undo").ok && f.state.scene.weather->rainbow == 1.0f);
    // The aurora: the same, and handed to the sky.
    GIANT_CHECK(f.run("set_weather", {{"aurora", 0.5}}).ok && f.state.scene.weather->aurora == 0.5f);
    GIANT_CHECK(f.run("get_weather").value["weather"]["aurora"].get<float>() == 0.5f);
    GIANT_CHECK(weather_sky(world::Lighting{}, f.state.scene.weather, {}).aurora == 0.5f);
    GIANT_CHECK(!f.run("set_weather", {{"aurora", 1.5}}).ok && f.state.scene.weather->aurora == 0.5f);
    GIANT_CHECK(f.run("undo").ok && f.state.scene.weather->aurora == 0.0f);
    // The high clouds: a field as the rest, read back, refused out of range, undone.
    GIANT_CHECK(f.run("set_weather", {{"high_clouds", 0.75}}).ok && f.state.scene.weather->high_clouds == 0.75f);
    GIANT_CHECK(f.run("get_weather").value["weather"]["high_clouds"].get<float>() == 0.75f);
    GIANT_CHECK(!f.run("set_weather", {{"high_clouds", 1.5}}).ok && f.state.scene.weather->high_clouds == 0.75f);
    GIANT_CHECK(f.run("undo").ok && f.state.scene.weather->high_clouds == world::Weather{}.high_clouds);
    GIANT_CHECK(f.state.scene.weather->fog_density == 0.5f);
    r = f.run("get_weather");
    GIANT_CHECK(r.ok && r.value["weather"]["fog_density"].get<float>() == 0.5f && r.value["presets"].size() == world::weather_preset_names().size());
    GIANT_CHECK(f.run("undo").ok && f.state.scene.weather->fog_density == world::weather_preset("storm")->fog_density);
    GIANT_CHECK(f.run("redo").ok && f.state.scene.weather->fog_density == 0.5f);
    GIANT_CHECK(f.run("clear_weather").ok && !f.state.scene.weather);
    GIANT_CHECK(!f.run("clear_weather").ok);
    GIANT_CHECK(f.run("undo").ok && f.state.scene.weather && f.state.scene.weather->fog_density == 0.5f);
    // Saved with the scene.
    world::Scene loaded;
    GIANT_CHECK(!world::load_scene(world::save_scene(f.state.scene), loaded).has_value());
    GIANT_CHECK(loaded.weather == f.state.scene.weather);
}

GIANT_TEST("weather state: a change blends in over its seconds, the clouds drift on the wind") {
    Fixture f;
    GIANT_CHECK(f.run("set_weather", {{"preset", "clear"}}).ok);
    f.weather.update(f.state.scene.weather, 0.1);
    GIANT_CHECK(f.weather.shown() == f.state.scene.weather && f.weather.progress() == 1.0);
    GIANT_CHECK(f.run("set_weather", {{"preset", "overcast"}, {"over_seconds", 10}}).ok);
    f.weather.update(f.state.scene.weather, 0.0);
    GIANT_CHECK(f.weather.shown()->cloud_cover == 0.0f); // just begun
    for (int i = 0; i < 50; ++i) f.weather.update(f.state.scene.weather, 0.1); // 5 s
    GIANT_CHECK(std::fabs(f.weather.shown()->cloud_cover - 0.475f) < 0.01f);
    GIANT_CHECK(std::fabs(f.weather.progress() - 0.5) < 0.01);
    for (int i = 0; i < 60; ++i) f.weather.update(f.state.scene.weather, 0.1);
    GIANT_CHECK(f.weather.shown() == f.state.scene.weather && f.weather.progress() == 1.0);
    // Without over_seconds: at once.
    GIANT_CHECK(f.run("set_weather", {{"preset", "fog"}}).ok);
    f.weather.update(f.state.scene.weather, 0.016);
    GIANT_CHECK(f.weather.shown() == f.state.scene.weather);
    // The same weather again at once ends a blend under way.
    GIANT_CHECK(f.run("set_weather", {{"preset", "overcast"}, {"over_seconds", 100}}).ok);
    f.weather.update(f.state.scene.weather, 0.1);
    GIANT_CHECK(f.weather.progress() < 0.01);
    GIANT_CHECK(f.run("set_weather", {{"preset", "overcast"}}).ok);
    f.weather.update(f.state.scene.weather, 0.016);
    GIANT_CHECK(f.weather.shown() == f.state.scene.weather && f.weather.progress() == 1.0);
    // The wind: east at 10 m/s carries the clouds 10 m a second east.
    GIANT_CHECK(f.run("set_weather", {{"wind_direction_degrees", 90}, {"wind_speed", 10}}).ok);
    f.weather.update(f.state.scene.weather, 0.0);
    const DVec3 before = f.weather.cloud_offset();
    for (int i = 0; i < 10; ++i) f.weather.update(f.state.scene.weather, 0.5);
    const DVec3 moved = f.weather.cloud_offset() - before;
    GIANT_CHECK(std::fabs(moved.x - 50.0) < 1e-3 && std::fabs(moved.z) < 1e-3);
    // A stall of seconds does not jump it.
    f.weather.update(f.state.scene.weather, 30.0);
    GIANT_CHECK(f.weather.cloud_offset().x - before.x < 61.0);
    // Cleared: nothing shown.
    GIANT_CHECK(f.run("clear_weather").ok);
    f.weather.update(f.state.scene.weather, 0.1);
    GIANT_CHECK(!f.weather.shown().has_value());
}

GIANT_TEST("weather: the renderer's sky and light follow it, and stay flat without one") {
    world::Lighting l;
    const render::Sky none = weather_sky(l, std::nullopt, {});
    GIANT_CHECK(!none.on);
    const render::Lighting flat = weather_lighting(l, std::nullopt);
    GIANT_CHECK(flat.sun_light.x == l.sun_color.x * l.sun_intensity);
    world::Weather w = *world::weather_preset("storm");
    const render::Sky sky = weather_sky(l, w, {5.0, 0.0, 7.0});
    GIANT_CHECK(sky.on && sky.cloud_cover == 1.0f && sky.cloud_top == w.cloud_base + w.cloud_thickness);
    GIANT_CHECK(sky.cloud_offset.x == 5.0 && sky.fog_density > 0.0f && sky.fog_falloff > 0.0f);
    const render::Lighting under = weather_lighting(l, w);
    GIANT_CHECK(under.sun_light.z < flat.sun_light.z); // through the air
    GIANT_CHECK(std::fabs(under.sky_light.z - under.sky_light.x) < std::fabs(flat.sky_light.z - flat.sky_light.x));
    // A storm's day is held darker (its gloom, about a stop); a fair day is not, nor a scene with no weather.
    // (Handed to auto exposure, which aims that much lower within its limits: not the manual exposure.)
    GIANT_CHECK(flat.gloom == 0.0f && flat.exposure == l.exposure && under.exposure == l.exposure);
    GIANT_CHECK(under.gloom > 0.9f && under.gloom <= 1.0f);
    GIANT_CHECK(weather_lighting(l, *world::weather_preset("fair")).gloom < 0.03f);
    // Snow on the ground holds a fair day lighter (under 0), and a scene with no weather not at all.
    GIANT_CHECK(weather_lighting(l, *world::weather_preset("fair"), std::nullopt, 1.0f).gloom < -0.95f * world::k_snow_lift_clear);
    GIANT_CHECK(weather_lighting(l, std::nullopt, std::nullopt, 1.0f).gloom == 0.0f);
    // The snow in view: the ground's cover in the open, none under a roof or with snow not drawn.
    GIANT_CHECK(snow_in_view(0.8f, 0.0f, true) == 0.8f);
    GIANT_CHECK(snow_in_view(0.8f, 1.0f, true) == 0.0f);
    GIANT_CHECK(std::abs(snow_in_view(0.8f, 0.5f, true) - 0.4f) < 1e-6f);
    GIANT_CHECK(snow_in_view(0.8f, 0.0f, false) == 0.0f);
    GIANT_CHECK(snow_in_view(7.0f, -3.0f, true) == 1.0f);
    GIANT_CHECK(snow_in_view(std::numeric_limits<float>::quiet_NaN(), 0.0f, true) == 0.0f);
    GIANT_CHECK(snow_in_view(1.0f, std::numeric_limits<float>::quiet_NaN(), true) == 0.0f);
    // Dusk: the sun 3 degrees under the horizon lights the ground no more, the air overhead still
    // (the sky is not black between sunset and the night's light), and more than all of it,
    // as the dusk's glow is drawn against a night far lighter than a real one (weather.h); it
    // lasts as a real dusk's does, to 10 under, and is none from there.
    w = *world::weather_preset("fair");
    l.sun_elevation_degrees = -3.0f;
    GIANT_CHECK(weather_lighting(l, w).sun_light.x == 0.0f);
    // (Above the air: the scene's colour is the sun's on the ground, the air's share put back.)
    const float top = world::sun_above_air(l).x * l.sun_intensity;
    GIANT_CHECK(top > l.sun_color.x * l.sun_intensity);
    const float at3 = weather_sky(l, w, {}).sun_top.x;
    GIANT_CHECK(at3 > top * 2.5f && at3 < top * 3.2f);
    l.sun_elevation_degrees = -6.0f; // (the old end of it: a real dusk is still light enough to see by)
    GIANT_CHECK(weather_sky(l, w, {}).sun_top.x > at3);
    l.sun_elevation_degrees = -9.5f;
    const float dusk = weather_sky(l, w, {}).sun_top.x;
    GIANT_CHECK(dusk > 0.0f);
    l.sun_elevation_degrees = -10.0f;
    GIANT_CHECK(weather_sky(l, w, {}).sun_top.x == 0.0f);
    GIANT_CHECK(world::twilight_share(10.0f) == 1.0f && world::twilight_share(0.0f) == 1.0f && world::twilight_share(-90.0f) == 0.0f);
    // Never a jump on the way down.
    for (float e = 0.0f; e > -12.0f; e -= 0.05f) {
        GIANT_CHECK(std::fabs(world::twilight_share(e) - world::twilight_share(e - 0.05f)) < 0.35f);
    }
    GIANT_CHECK(world::twilight_share(std::numeric_limits<float>::quiet_NaN()) == 0.0f);
}

GIANT_TEST("weather state: a change of cloud size keeps the clouds over the camera where they are") {
    Fixture f;
    const DVec3 camera{50000.0, 300.0, -20000.0};
    GIANT_CHECK(f.run("set_weather", {{"preset", "fair"}, {"wind_speed", 0}, {"cloud_scale", 1}}).ok);
    f.weather.update(f.state.scene.weather, 0.1, camera);
    const auto phase = [&] {
        const double tile = cloud_tile_metres(*f.weather.shown());
        const DVec3 o = f.weather.cloud_offset();
        return DVec3{(camera.x - o.x) / tile, 0.0, (camera.z - o.z) / tile};
    };
    const DVec3 start = phase();
    GIANT_CHECK(f.run("set_weather", {{"cloud_scale", 2}, {"over_seconds", 5}}).ok);
    for (int i = 0; i < 30; ++i) {
        f.weather.update(f.state.scene.weather, 0.25, camera);
        const DVec3 now = phase();
        GIANT_CHECK(std::fabs(now.x - start.x) < 1e-9 && std::fabs(now.z - start.z) < 1e-9);
        if (i == 4) GIANT_CHECK(f.weather.remaining() > 3.0 && f.weather.remaining() < 4.0);
    }
    GIANT_CHECK(f.weather.shown()->cloud_scale == 2.0f && f.weather.remaining() == 0.0);
    // A slider during a blend keeps blending over what is left.
    GIANT_CHECK(f.run("set_weather", {{"preset", "storm"}, {"over_seconds", 10}}).ok);
    f.weather.update(f.state.scene.weather, 0.5, camera);
    const double left = f.weather.remaining();
    GIANT_CHECK(f.run("set_weather", {{"fog_density", 0.5}, {"over_seconds", left}}).ok);
    f.weather.update(f.state.scene.weather, 0.5, camera);
    GIANT_CHECK(f.weather.progress() < 0.2 && f.weather.remaining() > 8.0);
}

GIANT_TEST("weather state: the ground wets in rain, snows over in the cold, and jumps to values set") {
    Fixture f;
    GIANT_CHECK(f.run("set_weather", {{"preset", "rain"}, {"wetness", 0}, {"precipitation", 1}}).ok);
    f.weather.update(f.state.scene.weather, 0.1);
    GIANT_CHECK(f.weather.ground().wetness < 0.01f);
    for (int i = 0; i < 600; ++i) f.weather.update(f.state.scene.weather, 1.0); // ten minutes
    GIANT_CHECK(f.weather.ground().wetness > 0.8f && f.weather.ground().snow_cover == 0.0f);
    GIANT_CHECK(f.weather.time() > 599.0);
    // Other fields leave the ground as it is; a new start value jumps to it.
    GIANT_CHECK(f.run("set_weather", {{"fog_density", 0.2}}).ok);
    f.weather.update(f.state.scene.weather, 0.1);
    GIANT_CHECK(f.weather.ground().wetness > 0.8f);
    GIANT_CHECK(f.run("set_weather", {{"wetness", 0.1}, {"precipitation", 0}}).ok);
    f.weather.update(f.state.scene.weather, 0.1);
    GIANT_CHECK(std::fabs(f.weather.ground().wetness - 0.1f) < 1e-3f);
    // Another weather goes on from the ground as it is (a preset's start
    // values only start a new scene), blending in or at once.
    GIANT_CHECK(f.run("set_weather", {{"preset", "clear"}, {"over_seconds", 30}}).ok);
    f.weather.update(f.state.scene.weather, 0.1);
    GIANT_CHECK(std::fabs(f.weather.ground().wetness - 0.1f) < 1e-3f);
    GIANT_CHECK(f.run("set_weather", {{"preset", "storm"}}).ok);
    f.weather.update(f.state.scene.weather, 0.1);
    GIANT_CHECK(f.weather.ground().wetness < 0.2f);
    // A new scene starts the ground from its own start values.
    f.weather.update(f.state.scene.weather, 0.1, {}, 99);
    GIANT_CHECK(f.weather.ground().wetness == 1.0f);
    // Snow: from no weather the preset starts covered; it stays in the cold.
    GIANT_CHECK(f.run("clear_weather").ok);
    f.weather.update(f.state.scene.weather, 0.1, {}, 99);
    GIANT_CHECK(f.run("set_weather", {{"preset", "snow"}}).ok);
    f.weather.update(f.state.scene.weather, 0.1, {}, 99);
    GIANT_CHECK(f.weather.ground().snow_cover == 1.0f);
    const Json got = f.run("get_weather").value;
    GIANT_CHECK(got["falling"]["snow"].get<float>() > 0.0f && got["falling"]["rain"].get<float>() == 0.0f);
    GIANT_CHECK(got["ground"]["snow_cover"].get<float>() == 1.0f);
    // The snow preset's ice: out from the shores; set, it is there now.
    GIANT_CHECK(std::fabs(f.weather.ground().ice - 0.7f) < 1e-3f);
    GIANT_CHECK(f.run("set_weather", {{"ice", 0.25}}).ok);
    f.weather.update(f.state.scene.weather, 0.1, {}, 99);
    GIANT_CHECK(std::fabs(f.weather.ground().ice - 0.25f) < 0.01f && f.weather.ground().snow_cover == 1.0f);
    GIANT_CHECK(std::fabs(f.run("get_weather").value["ground"]["ice"].get<float>() - 0.25f) < 0.01f);
    GIANT_CHECK(!f.run("set_weather", {{"ice", 2}}).ok);
    // The sea's ice, its own; and the deep freeze: a switch a preset leaves on.
    GIANT_CHECK(f.weather.ground().sea_ice < 0.01f && f.run("set_weather", {{"sea_ice", 0.5}}).ok);
    f.weather.update(f.state.scene.weather, 0.1, {}, 99);
    GIANT_CHECK(std::fabs(f.weather.ground().sea_ice - 0.5f) < 0.01f && std::fabs(f.weather.ground().ice - 0.25f) < 0.01f);
    GIANT_CHECK(f.run("set_weather", {{"extreme_cold", 1}}).ok);
    GIANT_CHECK(f.run("set_weather", {{"preset", "rain"}}).value["weather"]["extreme_cold"].get<float>() == 1.0f);
    f.weather.update(f.state.scene.weather, 0.1, {}, 99);
    const Json deep = f.run("get_weather").value;
    GIANT_CHECK(deep["falling"]["rain"].get<float>() == 0.0f && deep["falling"]["snow"].get<float>() > 0.0f);
    GIANT_CHECK(deep["air_temperature"].get<float>() == -35.0f && deep["sea_smoke"].get<float>() == 1.0f);
    const render::Sky cold_sky = weather_sky(f.state.scene.lighting, f.weather.shown(), f.weather.cloud_offset(), f.weather.ground(), 0.0);
    GIANT_CHECK(cold_sky.sea_ice > 0.49f && cold_sky.sea_smoke == 1.0f);
    GIANT_CHECK(!f.run("set_weather", {{"extreme_cold", 2}}).ok && !f.run("set_weather", {{"sea_ice", -1}}).ok);
    GIANT_CHECK(f.run("set_weather", {{"preset", "snow"}, {"extreme_cold", 0}, {"ice", 0.25}, {"sea_ice", 0}, {"snow_cover", 1}}).ok);
    f.weather.update(f.state.scene.weather, 0.1, {}, 99);
    // One ground value given leaves the other where the weather took it.
    GIANT_CHECK(f.run("set_weather", {{"snow_cover", 0.3}}).ok);
    f.weather.update(f.state.scene.weather, 0.1, {}, 99);
    GIANT_CHECK(f.run("set_weather", {{"wetness", 0.5}}).ok);
    f.weather.update(f.state.scene.weather, 0.1, {}, 99);
    GIANT_CHECK(std::fabs(f.weather.ground().snow_cover - 0.3f) < 0.01f);
    GIANT_CHECK(std::fabs(f.weather.ground().wetness - 0.5f) < 0.01f);
    GIANT_CHECK(f.run("set_weather", {{"snow_cover", 1}}).ok);
    f.weather.update(f.state.scene.weather, 0.1, {}, 99);
    // The renderer is handed what falls and the ground.
    const render::Sky sky = weather_sky(f.state.scene.lighting, f.weather.shown(), f.weather.cloud_offset(),
                                        f.weather.ground(), f.weather.time());
    GIANT_CHECK(sky.snow > 0.0f && sky.rain == 0.0f && sky.snow_cover == 1.0f && sky.time > 599.0);
    GIANT_CHECK(std::fabs(sky.ice - 0.25f) < 0.01f && sky.blown == 0.0f); // (the snow preset's wind lifts none)
    GIANT_CHECK(sky.wind.x > 0.0f); // the preset's wind blows east
    // What the weather leaves on what stands out (glass's wear): set by hand, read back, handed on;
    // run on under rain, rinsed by itself; out of range refused.
    GIANT_CHECK(f.run("set_weather", {{"frost", 0.5}, {"spotted", 0.25}}).ok);
    f.weather.update(f.state.scene.weather, 0.01, {}, 99);
    const Json left = f.run("get_weather").value["ground"];
    GIANT_CHECK(std::fabs(left["frost"].get<float>() - 0.5f) < 0.01f && std::fabs(left["spotted"].get<float>() - 0.25f) < 0.01f &&
                left["rinsed"].get<float>() == 0.0f);
    const render::Sky weathered = weather_sky(f.state.scene.lighting, f.weather.shown(), f.weather.cloud_offset(),
                                              f.weather.ground(), f.weather.time());
    GIANT_CHECK(std::fabs(weathered.frost - 0.5f) < 0.01f && std::fabs(weathered.spotted - 0.25f) < 0.01f);
    GIANT_CHECK(f.run("set_weather", {{"preset", "rain"}, {"advance_seconds", 3600}}).ok);
    GIANT_CHECK(f.weather.ground().rinsed > 0.9f && f.weather.ground().spotted < 0.01f && f.weather.ground().frost < 0.01f);
    GIANT_CHECK(!f.run("set_weather", {{"frost", 1.5}}).ok && !f.run("set_weather", {{"advance_seconds", -1}}).ok);
    GIANT_CHECK(f.run("set_weather", {{"preset", "snow"}, {"snow_cover", 1}, {"frost", 0}}).ok);
    f.weather.update(f.state.scene.weather, 0.1, {}, 99);
    // No weather: no ground.
    GIANT_CHECK(f.run("clear_weather").ok);
    f.weather.update(f.state.scene.weather, 0.1, {}, 99);
    GIANT_CHECK(f.weather.ground() == world::Ground{});
    // From no weather, one value given: the other is the preset's start value.
    GIANT_CHECK(f.run("set_weather", {{"preset", "snow"}, {"wetness", 0.2}}).ok);
    f.weather.update(f.state.scene.weather, 0.1, {}, 99);
    GIANT_CHECK(f.weather.ground().snow_cover > 0.99f && std::fabs(f.weather.ground().wetness - 0.2f) < 0.01f);
    GIANT_CHECK(f.run("clear_weather").ok);
    f.weather.update(f.state.scene.weather, 0.1, {}, 99);
    // Out of range is refused.
    GIANT_CHECK(!f.run("set_weather", {{"temperature", 99}}).ok);
}

GIANT_TEST("weather: the wind near the ground follows it, gusting harder in a storm, and swaying materials are set") {
    Fixture f;
    // No weather: the default's light breeze.
    f.weather.update(f.state.scene.weather, 0.1);
    const float breeze = length(f.weather.wind().velocity);
    GIANT_CHECK(std::fabs(breeze - 0.5f * world::Weather{}.wind_speed) < 1e-4f);
    GIANT_CHECK(f.run("set_weather", {{"preset", "storm"}}).ok);
    f.weather.update(f.state.scene.weather, 0.1);
    const WindState storm = f.weather.wind();
    GIANT_CHECK(length(storm.velocity) > 2.0f * breeze && storm.gustiness > 0.5f);
    // Its clocks run on.
    f.weather.update(f.state.scene.weather, 0.5);
    GIANT_CHECK(f.weather.wind().sway_clock != storm.sway_clock && f.weather.wind().gust_x != storm.gust_x);
    const ai::CommandResult r = f.run("get_weather");
    GIANT_CHECK(r.ok && r.value.contains("wind") &&
                std::fabs(r.value["wind"]["speed"].get<float>() - length(storm.velocity)) < 1e-3f &&
                r.value["wind"]["gustiness"].get<float>() == storm.gustiness);
    // Materials sway and flutter by command, kept by the scene, undoable.
    ai::CommandResult made = f.run("create_entity", {{"name", "Tree"}, {"sway", 1.0}, {"flutter", 2.0}});
    GIANT_CHECK(made.ok);
    const world::EntityId id = made.value["id"].get<world::EntityId>();
    GIANT_CHECK(f.state.scene.find(id) && f.state.scene.find(id)->material.sway == 1.0f &&
                f.state.scene.find(id)->material.flutter == 2.0f);
    GIANT_CHECK(!f.run("set_entity", {{"id", id}, {"sway", 5}}).ok);
    GIANT_CHECK(f.run("set_entity", {{"id", id}, {"sway", 3}}).ok && f.state.scene.find(id)->material.sway == 3.0f);
    GIANT_CHECK(f.run("get_entity", {{"id", id}}).value["sway"].get<float>() == 3.0f);
    GIANT_CHECK(f.run("undo").ok && f.state.scene.find(id)->material.sway == 1.0f);
    // Leaves: two-sided and translucent, by command, undoable.
    GIANT_CHECK(f.run("set_entity", {{"id", id}, {"two_sided", true}, {"translucency", 0.5}}).ok);
    GIANT_CHECK(f.state.scene.find(id)->material.two_sided && f.state.scene.find(id)->material.translucency == 0.5f);
    GIANT_CHECK(f.run("get_entity", {{"id", id}}).value["two_sided"] == true);
    GIANT_CHECK(!f.run("set_entity", {{"id", id}, {"translucency", 1.5}}).ok);
    GIANT_CHECK(f.run("undo").ok && !f.state.scene.find(id)->material.two_sided);
    // Glass: on the entity, drawn as glass with how far it bends; checked.
    const auto glazed = f.run("set_entity", {{"id", id}, {"glass", true}, {"refraction", 0.5}});
    GIANT_CHECK(glazed.ok && glazed.value["glass"] == true && glazed.value["refraction"].get<float>() == 0.5f);
    GIANT_CHECK(f.state.scene.find(id)->material.glass && f.state.scene.find(id)->material.refraction == 0.5f);
    GIANT_CHECK(!f.run("set_entity", {{"id", id}, {"refraction", 1.5}}).ok);
    GIANT_CHECK(f.run("set_entity", {{"id", id}, {"glass", false}}).ok && !f.state.scene.find(id)->material.glass);
    // Cut-outs: an alpha cutoff, by command, undoable.
    GIANT_CHECK(f.run("set_entity", {{"id", id}, {"alpha_cutoff", 0.5}}).ok);
    GIANT_CHECK(f.state.scene.find(id)->material.alpha_cutoff == 0.5f);
    GIANT_CHECK(f.run("get_entity", {{"id", id}}).value["alpha_cutoff"].get<float>() == 0.5f);
    GIANT_CHECK(!f.run("set_entity", {{"id", id}, {"alpha_cutoff", 1.5}}).ok);
    GIANT_CHECK(f.run("undo").ok && f.state.scene.find(id)->material.alpha_cutoff == 0.0f);
    // Crowns: canopy normals, by command, undoable.
    GIANT_CHECK(f.run("set_entity", {{"id", id}, {"canopy", 0.7}}).ok);
    GIANT_CHECK(f.state.scene.find(id)->material.canopy == 0.7f);
    GIANT_CHECK(f.run("get_entity", {{"id", id}}).value["canopy"].get<float>() == 0.7f);
    GIANT_CHECK(!f.run("set_entity", {{"id", id}, {"canopy", -0.1}}).ok);
    GIANT_CHECK(f.run("undo").ok && f.state.scene.find(id)->material.canopy == 0.0f);
    // The year's turn: automatic, evergreen, leaves or grass; saved when said, undoable.
    GIANT_CHECK(f.run("get_entity", {{"id", id}}).value["season"] == "automatic");
    GIANT_CHECK(f.run("set_entity", {{"id", id}, {"season", "evergreen"}}).ok && f.state.scene.find(id)->material.season == world::SeasonTurn::evergreen);
    {
        world::Scene back;
        GIANT_CHECK(!world::load_scene(world::save_scene(f.state.scene), back).has_value());
        GIANT_CHECK(back.find(id) != nullptr && back.find(id)->material.season == world::SeasonTurn::evergreen);
    }
    GIANT_CHECK(!f.run("set_entity", {{"id", id}, {"season", "spring"}}).ok);
    GIANT_CHECK(f.run("undo").ok && f.state.scene.find(id)->material.season == world::SeasonTurn::automatic);
    // Grime: automatic by surface, given by command (undoable), null automatic again; checked.
    auto read = f.run("get_entity", {{"id", id}}).value;
    GIANT_CHECK(read["grime_drawn"]["copy_tone"].get<float>() == 0.1f && read["grime"]["copy_tone"].is_null());
    GIANT_CHECK(f.run("set_entity", {{"id", id}, {"surface", "brick"}}).ok);
    GIANT_CHECK(f.run("get_entity", {{"id", id}}).value["grime_drawn"]["copy_tone"].get<float>() == 0.03f);
    GIANT_CHECK(f.run("set_entity", {{"id", id}, {"grime", {{"copy_tone", 0.4}}}}).ok);
    GIANT_CHECK(f.state.scene.find(id)->material.grime.copy_tone == 0.4f);
    read = f.run("get_entity", {{"id", id}}).value;
    GIANT_CHECK(read["grime"]["copy_tone"].get<float>() == 0.4f && read["grime_drawn"]["copy_tone"].get<float>() == 0.4f);
    // (What is read back can be given back.)
    GIANT_CHECK(f.run("set_entity", {{"id", id}, {"grime", read["grime"]}}).ok);
    GIANT_CHECK(f.run("set_entity", {{"id", id}, {"grime", {{"copy_tone", nullptr}}}}).ok);
    GIANT_CHECK(!f.state.scene.find(id)->material.grime.copy_tone.has_value());
    GIANT_CHECK(f.run("undo").ok && f.state.scene.find(id)->material.grime.copy_tone == 0.4f);
    GIANT_CHECK(!f.run("set_entity", {{"id", id}, {"grime", {{"copy_tone", 1.5}}}}).ok);
    GIANT_CHECK(!f.run("set_entity", {{"id", id}, {"grime", {{"tone", 0.1}}}}).ok);
    // Its blotches: automatic by surface (brick), given and read back, checked.
    read = f.run("get_entity", {{"id", id}}).value;
    GIANT_CHECK(read["grime"]["noise"].is_null() && read["grime_drawn"]["noise"].get<float>() == 0.25f &&
                read["grime_drawn"]["noise_size"].get<float>() == 3.0f);
    GIANT_CHECK(f.run("set_entity", {{"id", id}, {"grime", {{"noise", 0.6}, {"noise_size", 10}}}}).ok);
    GIANT_CHECK(f.state.scene.find(id)->material.grime.noise == 0.6f && f.state.scene.find(id)->material.grime.noise_size == 10.0f);
    GIANT_CHECK(f.run("set_entity", {{"id", id}, {"grime", {{"noise", nullptr}}}}).ok);
    GIANT_CHECK(f.run("get_entity", {{"id", id}}).value["grime_drawn"]["noise"].get<float>() == 0.25f);
    GIANT_CHECK(!f.run("set_entity", {{"id", id}, {"grime", {{"noise_size", 0.1}}}}).ok);
    GIANT_CHECK(!f.run("set_entity", {{"id", id}, {"grime", {{"noise", 2}}}}).ok);
    // Dirt from the ground: the same.
    GIANT_CHECK(read["grime_drawn"]["ground"].get<float>() == 0.5f && read["grime_drawn"]["ground_height"].get<float>() == 0.8f);
    GIANT_CHECK(f.run("set_entity", {{"id", id}, {"grime", {{"ground", 0.9}, {"ground_height", 2}}}}).ok);
    read = f.run("get_entity", {{"id", id}}).value;
    GIANT_CHECK(read["grime"]["ground"].get<float>() == 0.9f && read["grime"]["ground_height"].get<float>() == 2.0f);
    GIANT_CHECK(f.run("set_entity", {{"id", id}, {"grime", {{"ground", nullptr}}}}).ok);
    GIANT_CHECK(!f.state.scene.find(id)->material.grime.ground.has_value());
    GIANT_CHECK(!f.run("set_entity", {{"id", id}, {"grime", {{"ground_height", 11}}}}).ok);
    GIANT_CHECK(read["grime_drawn"]["seam"].get<float>() == 0.22f && read["grime"]["seam"].is_null());
    GIANT_CHECK(f.run("set_entity", {{"id", id}, {"grime", {{"seam", 0}}}}).ok && f.state.scene.find(id)->material.grime.seam == 0.0f);
    GIANT_CHECK(!f.run("set_entity", {{"id", id}, {"grime", {{"seam", 0.6}}}}).ok);
    // Rain streaks and algae: the same.
    GIANT_CHECK(read["grime_drawn"]["streaks"].get<float>() == 0.35f && read["grime_drawn"]["algae"].get<float>() == 0.35f);
    GIANT_CHECK(read["grime"]["streaks"].is_null() && read["grime"]["algae"].is_null());
    GIANT_CHECK(f.run("set_entity", {{"id", id}, {"grime", {{"streaks", 0}, {"algae", 1}}}}).ok);
    GIANT_CHECK(f.state.scene.find(id)->material.grime.streaks == 0.0f && f.state.scene.find(id)->material.grime.algae == 1.0f);
    GIANT_CHECK(f.run("set_entity", {{"id", id}, {"grime", {{"streaks", nullptr}, {"algae", nullptr}}}}).ok);
    GIANT_CHECK(!f.state.scene.find(id)->material.grime.streaks && !f.state.scene.find(id)->material.grime.algae);
    GIANT_CHECK(!f.run("set_entity", {{"id", id}, {"grime", {{"streaks", 1.5}}}}).ok);
    // Glass's wear: none on the brick; on glass automatic, given, read back and checked.
    GIANT_CHECK(read["grime_drawn"]["prints"].get<float>() == 0.0f);
    GIANT_CHECK(f.run("set_entity", {{"id", id}, {"glass", true}}).ok);
    read = f.run("get_entity", {{"id", id}}).value;
    GIANT_CHECK(read["grime_drawn"]["prints"].get<float>() == world::k_glass_prints &&
                read["grime_drawn"]["spots"].get<float>() == world::k_glass_spots && read["grime"]["prints"].is_null() &&
                read["grime_drawn"]["noise"].get<float>() == 0.0f);
    GIANT_CHECK(f.run("set_entity", {{"id", id}, {"grime", {{"prints", 0.9}, {"dust", 0}}}}).ok);
    GIANT_CHECK(f.state.scene.find(id)->material.grime.prints == 0.9f && f.state.scene.find(id)->material.grime.dust == 0.0f);
    GIANT_CHECK(f.run("get_entity", {{"id", id}}).value["grime_drawn"]["dust"].get<float>() == 0.0f);
    GIANT_CHECK(!f.run("set_entity", {{"id", id}, {"grime", {{"smudges", 1.2}}}}).ok);
    GIANT_CHECK(f.run("set_entity", {{"id", id}, {"glass", false}}).ok);
    // How far out things sway, and the shadow pages kept up for them.
    GIANT_CHECK(f.run("set_render_settings", {{"wind_distance", 80}, {"wind_shadow_pages_per_frame", 0}}).ok);
    GIANT_CHECK(f.state.render_settings.wind_distance == 80.0f && f.state.render_settings.wind_shadow_pages_per_frame == 0);
    GIANT_CHECK(f.run("get_render_settings").value["wind_distance"].get<float>() == 80.0f);
    GIANT_CHECK(!f.run("set_render_settings", {{"wind_distance", -1}}).ok);
    // A giant's shadow pages drawn past the budget: 96 as it comes, set and read back, held to 4096.
    GIANT_CHECK(f.run("get_render_settings").value["giant_shadow_pages_per_frame"].get<u32>() == 96);
    GIANT_CHECK(f.run("set_render_settings", {{"giant_shadow_pages_per_frame", 0}}).ok &&
                f.state.render_settings.giant_shadow_pages_per_frame == 0);
    GIANT_CHECK(f.run("get_render_settings").value["giant_shadow_pages_per_frame"].get<u32>() == 0);
    GIANT_CHECK(!f.run("set_render_settings", {{"giant_shadow_pages_per_frame", 5000}}).ok);
    GIANT_CHECK(f.run("set_render_settings", {{"giant_shadow_pages_per_frame", 96}}).ok);
    // Growing (nothing drawn thinner than a pixel): half a pixel as it comes, set and read back, held to 0 to 2.
    GIANT_CHECK(f.run("get_render_settings").value["grow_pixels"].get<float>() == 0.5f);
    GIANT_CHECK(f.run("set_render_settings", {{"grow_pixels", 0}}).ok && f.state.render_settings.grow_pixels == 0.0f);
    GIANT_CHECK(f.run("set_render_settings", {{"grow_pixels", 1.25}}).ok);
    GIANT_CHECK(f.run("get_render_settings").value["grow_pixels"].get<float>() == 1.25f);
    GIANT_CHECK(!f.run("set_render_settings", {{"grow_pixels", 2.5}}).ok && !f.run("set_render_settings", {{"grow_pixels", -0.1}}).ok);
    GIANT_CHECK(f.run("set_render_settings", {{"grow_pixels", 0.5}}).ok);
    // Supersampling: off as it comes, set and read back, held to 1 to 2.
    GIANT_CHECK(f.run("get_render_settings").value["supersampling"].get<float>() == 1.0f);
    GIANT_CHECK(f.run("set_render_settings", {{"supersampling", 1.5}}).ok && f.state.render_settings.supersampling == 1.5f);
    GIANT_CHECK(f.run("get_render_settings").value["supersampling"].get<float>() == 1.5f);
    GIANT_CHECK(!f.run("set_render_settings", {{"supersampling", 2.5}}).ok && !f.run("set_render_settings", {{"supersampling", 0.5}}).ok);
    // (The water's parts left out, for measuring them: bits, none by default, no bit past the last part's.)
    GIANT_CHECK(f.run("get_render_settings").value["water_parts_off"].get<u32>() == 0u);
    GIANT_CHECK(f.run("set_render_settings", {{"water_parts_off", 5}}).ok && f.state.render_settings.water_parts_off == 5u);
    GIANT_CHECK(f.run("get_render_settings").value["water_parts_off"].get<u32>() == 5u);
    GIANT_CHECK(!f.run("set_render_settings", {{"water_parts_off", render::k_water_parts + 1u}}).ok && !f.run("set_render_settings", {{"water_parts_off", -1}}).ok);
    GIANT_CHECK(f.run("set_render_settings", {{"water_parts_off", 0}}).ok && f.state.render_settings.water_parts_off == 0u);
    GIANT_CHECK(f.run("set_render_settings", {{"supersampling", 1}}).ok);
    // Multisampling: on as it comes, set and read back.
    GIANT_CHECK(f.run("get_render_settings").value["multisampling"].get<bool>());
    GIANT_CHECK(f.run("set_render_settings", {{"multisampling", false}}).ok && !f.state.render_settings.multisampling);
    GIANT_CHECK(!f.run("get_render_settings").value["multisampling"].get<bool>());
    GIANT_CHECK(!f.run("set_render_settings", {{"multisampling", 4}}).ok);
    GIANT_CHECK(f.run("set_render_settings", {{"multisampling", true}}).ok);
    GIANT_CHECK(f.run("get_render_settings").value["multisampling_surfaces"].get<int>() == 3);
    GIANT_CHECK(f.run("set_render_settings", {{"multisampling_surfaces", 4}}).ok && f.state.render_settings.multisampling_surfaces == 4);
    GIANT_CHECK(f.run("get_render_settings").value["multisampling_surfaces"].get<int>() == 4);
    GIANT_CHECK(!f.run("set_render_settings", {{"multisampling_surfaces", 1}}).ok && !f.run("set_render_settings", {{"multisampling_surfaces", 5}}).ok);
    GIANT_CHECK(f.run("set_render_settings", {{"multisampling_surfaces", 3}}).ok);
    GIANT_CHECK(f.run("get_render_settings").value["multisampling_samples"].get<int>() == 4);
    GIANT_CHECK(f.run("set_render_settings", {{"multisampling_samples", 8}}).ok && f.state.render_settings.multisampling_samples == 8);
    GIANT_CHECK(f.run("get_render_settings").value["multisampling_samples"].get<int>() == 8);
    GIANT_CHECK(!f.run("set_render_settings", {{"multisampling_samples", 6}}).ok && !f.run("set_render_settings", {{"multisampling_samples", 16}}).ok);
    GIANT_CHECK(f.run("set_render_settings", {{"multisampling_samples", 4}}).ok);
    // Hair cards in layers: on as it comes, set and read back.
    GIANT_CHECK(f.run("get_render_settings").value["multisampling_hair_layers"].get<bool>());
    GIANT_CHECK(f.run("set_render_settings", {{"multisampling_hair_layers", false}}).ok && !f.state.render_settings.multisampling_hair_layers);
    GIANT_CHECK(!f.run("get_render_settings").value["multisampling_hair_layers"].get<bool>());
    GIANT_CHECK(!f.run("set_render_settings", {{"multisampling_hair_layers", 2}}).ok);
    GIANT_CHECK(f.run("set_render_settings", {{"multisampling_hair_layers", true}}).ok && f.state.render_settings.multisampling_hair_layers);
}

GIANT_TEST("weather state: a changing weather wanders by its clock, and a storm overhead rains on the camera") {
    Fixture f;
    GIANT_CHECK(f.run("set_weather", {{"preset", "fair"}, {"changes", 1}}).ok);
    GIANT_CHECK(f.state.scene.weather->changes == 1.0f); // saved with the scene
    f.weather.update(f.state.scene.weather, 0.1);
    GIANT_CHECK(*f.weather.unchanged() == *f.state.scene.weather);
    // Jumping the clock: what shows is the wander there; the scene's stays.
    GIANT_CHECK(f.run("set_weather", {{"weather_seconds", 40000}}).ok);
    f.weather.update(f.state.scene.weather, 0.1);
    GIANT_CHECK(f.weather.time() > 39999.0 && f.weather.time() < 40001.0);
    const world::Weather expected = world::changing_weather(*f.state.scene.weather, f.weather.time());
    GIANT_CHECK(std::fabs(f.weather.shown()->cloud_cover - expected.cloud_cover) < 1e-4f);
    GIANT_CHECK(std::fabs(f.weather.shown()->cloud_cover - f.weather.unchanged()->cloud_cover) > 0.05f); // it moved
    const Json got = f.run("get_weather").value;
    GIANT_CHECK(got["changing"]["spell_seconds"].get<double>() == world::k_spell);
    // The clock alone is view state: no undo step, the scene's weather as it was.
    const world::Weather kept = *f.state.scene.weather;
    GIANT_CHECK(f.run("set_weather", {{"weather_seconds", 50000}}).ok);
    GIANT_CHECK(*f.state.scene.weather == kept && f.weather.time() == 50000.0);
    GIANT_CHECK(got["weather"]["changes"].get<float>() == 1.0f);
    GIANT_CHECK(!f.run("set_weather", {{"changes", 2}}).ok);
    // Under the nearest thunderstorm's core it rains, whatever the weather says.
    GIANT_CHECK(f.run("set_weather", {{"preset", "thunderheads"}, {"weather_seconds", 1000}}).ok);
    f.weather.update(f.state.scene.weather, 0.0);
    {
        // Its storms tell their lightning, and the bolt the last frame drew is told (none: null).
        const Json storm = f.run("get_weather").value;
        GIANT_CHECK(storm["storms"].is_array() && !storm["storms"].empty());
        for (const Json& c : storm["storms"]) {
            GIANT_CHECK(c["flash"].get<float>() >= 0.0f && c["flash"].get<float>() <= 1.0f);
            GIANT_CHECK(c["ground_flash"].get<float>() >= 0.0f && c["ground_flash"].get<float>() <= c["flash"].get<float>());
        }
        GIANT_CHECK(storm["bolt"].is_null());
        f.state.bolt_top = {10.0, 1500.0, 20.0};
        f.state.bolt_foot = {30.0, 5.0, 40.0};
        f.state.bolt_light = 0.5f;
        const Json lit = f.run("get_weather").value;
        GIANT_CHECK(lit["bolt"]["top"][1].get<double>() == 1500.0 && lit["bolt"]["foot"][2].get<double>() == 40.0 &&
                    lit["bolt"]["light"].get<float>() == 0.5f);
        f.state.bolt_light = 0.0f;
    }
    std::array<world::StormCell, 12> cells{};
    GIANT_CHECK(world::storm_cells(*f.weather.shown(), 0.0, 0.0, f.weather.storm_offset(), f.weather.time(), cells) > 0);
    const DVec3 under{cells[0].x, 0.0, cells[0].z};
    f.weather.update(f.state.scene.weather, 0.0, under);
    GIANT_CHECK(f.weather.storm_rain() > 0.1f);
    GIANT_CHECK(f.weather.shown()->precipitation >= f.weather.storm_rain());
    GIANT_CHECK(f.state.scene.weather->precipitation == 0.0f);
}

GIANT_TEST("weather: a ground level lifts the sky's clouds and fog floor; a preset keeps the map's") {
    world::Lighting l;
    world::Weather w = *world::weather_preset("snow");
    w.ground_level = 2000.0f;
    const render::Sky sky = weather_sky(l, w, {});
    GIANT_CHECK(sky.cloud_base == 2000.0f + w.cloud_base);
    GIANT_CHECK(sky.cloud_top == 2000.0f + w.cloud_base + w.cloud_thickness);
    GIANT_CHECK(sky.fog_floor == 2000.0f);
    // The billows ride the storms' carry (never rescaled with the clouds' size).
    render::Sky storms = sky;
    weather_storms(storms, w, {123.0, 0.0, -45.0}, {}, 10.0);
    GIANT_CHECK(storms.billow_offset.x == 123.0 && storms.billow_offset.z == -45.0);
    Fixture f;
    GIANT_CHECK(f.run("set_weather", {{"preset", "fair"}, {"ground_level", 1500.0}}).ok);
    GIANT_CHECK(f.state.scene.weather && f.state.scene.weather->ground_level == 1500.0f);
    GIANT_CHECK(f.run("set_weather", {{"preset", "blizzard"}}).ok); // (the map's level stays)
    GIANT_CHECK(f.state.scene.weather && f.state.scene.weather->ground_level == 1500.0f);
    GIANT_CHECK(!f.run("set_weather", {{"ground_level", 20000.0}}).ok);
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

GIANT_TEST("weather: a strike come down to the ground is the sky's bolt, from the cloud's base to the ground, and lights the land") {
    world::Lighting l;
    world::Weather w = *world::weather_preset("thunderheads");
    w.storms = 1.0f;
    w.ground_level = 300.0f;
    render::Sky sky = weather_sky(l, w, {});
    // Through half an hour of storms in tenths of a second: bolts come and go; each keeps
    // its shape while it lasts and stands where a lit, grounded cell's strike is.
    // (Stood under the nearest storm: the land's flash reaches a few kilometres.)
    DVec3 eye{};
    {
        std::array<world::StormCell, render::k_max_storms> near_cells{};
        GIANT_CHECK(world::storm_cells(w, 0.0, 0.0, {}, 4900.0, near_cells) >= 1);
        eye = {near_cells[0].x, 300.0, near_cells[0].z};
    }
    int bolts = 0, flashes = 0, onsets = 0;
    u32 last_seed = 0;
    float most = 0.0f;
    DVec3 last_offset{};
    world::LightningLimit limit;
    std::array<int, 10> window{}; // onsets in each of the last ten tenths
    std::array<int, 10> cloud_window{};
    FlashCounter cloud_eye, land_eye;
    for (int i = 0; i < 18000; ++i) {
        const double time = 4000.0 + i * 0.1;
        // (The land under it: a slope, so the foot stands on what the callback says.)
        const float glow = weather_storms(sky, w, {}, eye, time, [](double x, double) { return 300.0 + 0.001 * x; }, &limit, 0.1);
        GIANT_CHECK(std::isfinite(glow) && glow >= 0.0f && glow <= 1.0f);
        most = std::max(most, glow);
        // (What was asked, before the limiter: what is shown is never more.)
        std::array<world::StormCell, render::k_max_storms> cells{};
        const std::size_t n = world::storm_cells(w, eye.x, eye.z, {}, time, cells);
        bool lit = false, grounded = false;
        float cloud_now = 0.0f;
        GIANT_CHECK(sky.storm_count == n);
        for (std::size_t k = 0; k < n; ++k) {
            lit = lit || cells[k].flash > 0.0f;
            grounded = grounded || cells[k].ground_flash > 0.0f;
            GIANT_CHECK(sky.storms[k].flash >= 0.0f && sky.storms[k].flash <= cells[k].flash);
            cloud_now = std::max(cloud_now, sky.storms[k].flash);
        }
        GIANT_CHECK(glow <= 0.0f || lit);
        GIANT_CHECK(sky.bolt_light <= 0.0f || grounded);
        flashes += glow > 0.01f ? 1 : 0;
        // The clouds' flashes and the land's: each brightens at most twice in any second.
        const float shown = glow;
        cloud_window[static_cast<std::size_t>(i % 10)] = cloud_eye.step(cloud_now) ? 1 : 0;
        int cloud_in_second = 0;
        for (int v : cloud_window) cloud_in_second += v;
        GIANT_CHECK(cloud_in_second <= world::k_lightning_onsets);
        window[static_cast<std::size_t>(i % 10)] = land_eye.step(shown) ? 1 : 0;
        onsets += window[static_cast<std::size_t>(i % 10)];
        int in_second = 0;
        for (int v : window) in_second += v;
        GIANT_CHECK(in_second <= world::k_lightning_onsets);
        const bool bolt_lit = sky.bolt_light > 0.0f;
        if (bolt_lit) {
            const DVec3 offset = sky.bolt_foot - sky.bolt_top;
            if (sky.bolt_seed != last_seed) {
                ++bolts;
            } else {
                // The same strike: the same channel (its shape is by its seed and this line).
                GIANT_CHECK(length(offset - last_offset) < 1e-6);
            }
            last_seed = sky.bolt_seed;
            last_offset = offset;
            GIANT_CHECK(sky.bolt_light <= 1.0f);
            GIANT_CHECK(std::abs(sky.bolt_foot.y - (300.0 + 0.001 * sky.bolt_foot.x)) < 1e-6);
            GIANT_CHECK(sky.bolt_top.y > 300.0 + 600.0 && sky.bolt_top.y < 300.0 + 2200.0); // just inside the base
            const double aside = std::hypot(sky.bolt_foot.x - sky.bolt_top.x, sky.bolt_foot.z - sky.bolt_top.z);
            GIANT_CHECK(aside <= 0.3 * (sky.bolt_top.y - 300.0));
        }
    }
    std::printf("bolts: %d in half an hour, %d lit tenths, %d onsets shown, the land's flash %.2f at most\n", bolts, flashes,
                onsets, static_cast<double>(most));
    GIANT_CHECK(bolts >= 5 && onsets >= 5 && most > 0.5f);
    // Ten minutes frame by frame: a bolt only fades while it is drawn, one gone never comes
    // back (no bolt drawn late when a nearer one goes out), and the land's flash brightens at
    // most twice in any second.
    {
        world::LightningLimit fine;
        std::vector<u32> gone;
        u32 drawn = 0;
        float drawn_light = 0.0f;
        int drawn_bolts = 0;
        std::array<int, 60> second{};
        FlashCounter land;
        for (int i = 0; i < 36000; ++i) {
            const float glow = weather_storms(sky, w, {}, eye, 4000.0 + i / 60.0, {}, &fine, 1.0 / 60.0);
            second[static_cast<std::size_t>(i % 60)] = land.step(glow) ? 1 : 0;
            int in_second = 0;
            for (int v : second) in_second += v;
            GIANT_CHECK(in_second <= world::k_lightning_onsets);
            const u32 now = sky.bolt_light > 0.0f ? sky.bolt_seed : 0;
            if (now != drawn) {
                if (drawn != 0) gone.push_back(drawn);
                GIANT_CHECK(std::find(gone.begin(), gone.end(), now) == gone.end() || now == 0);
                drawn_bolts += now != 0 ? 1 : 0;
            } else if (now != 0) {
                GIANT_CHECK(sky.bolt_light <= drawn_light);
            }
            drawn = now;
            drawn_light = sky.bolt_light;
        }
        std::printf("bolts frame by frame: %d drawn in ten minutes, %u strikes held back\n", drawn_bolts, fine.held_back());
        GIANT_CHECK(drawn_bolts >= 3);
    }
    // No weather, or no storms: none.
    w.storms = 0.0f;
    const float none = weather_storms(sky, w, {}, {}, 4000.0);
    GIANT_CHECK(none == 0.0f && sky.bolt_light == 0.0f && sky.storm_count == 0);
    Fixture f;
    GIANT_CHECK(f.run("set_render_settings", {{"lightning", false}}).ok && !f.state.render_settings.lightning);
    GIANT_CHECK(f.run("get_render_settings").value["lightning"] == false);
}

GIANT_TEST("weather: the ground goes on at the same pace at any frame rate, a sea near its freezing point too") {
    const auto after = [](double step, float temperature, float start) {
        WeatherState state;
        world::Weather w;
        w.wind_speed = 2.0f;
        w.temperature = temperature;
        w.sea_ice = start;
        state.update(w, 0.0);
        const int steps = static_cast<int>(1200.0 / step);
        for (int i = 0; i < steps; ++i) state.update(w, step);
        return state.ground().sea_ice;
    };
    // (A 240 Hz screen's frames move it by less than a float near 1 can hold: added one by one it stood still.)
    for (const auto& [temperature, start] : {std::pair{-1.0f, 0.9f}, std::pair{-2.1f, 0.6f}, std::pair{-12.0f, 0.3f}}) {
        const float slow = after(0.5, temperature, start);
        const float fast = after(1.0 / 240.0, temperature, start);
        GIANT_CHECK(slow != start && std::fabs(fast - slow) < 0.05f * std::fabs(slow - start) + 1e-6f);
    }
}

GIANT_TEST("weather: dust by command, in the sky the renderer is given, over the ground only where it is dry and blows") {
    Fixture f;
    GIANT_CHECK(f.run("set_weather", {{"preset", "sandstorm"}, {"dust_color", {0.6, 0.3, 0.1}}}).ok);
    f.weather.update(f.state.scene.weather, 0.1, {}, 1);
    const auto sky = [&f] { return weather_sky(f.state.scene.lighting, f.weather.shown(), f.weather.cloud_offset(), f.weather.ground(), 0.0); };
    const render::Sky storm = sky();
    GIANT_CHECK(storm.dust > 0.95f && storm.dust <= 1.0f && storm.fog_density > 0.01f && storm.dust_blown > 0.7f && storm.dust_color.x == 0.6f);
    // As thick straight up as the dust alone is: 350 m to halve.
    GIANT_CHECK(std::fabs(std::log(2.0f) / storm.fog_falloff - 350.0f) < 5.0f);
    // Under a fog as thick it is a share; the colour is the land's: another preset keeps it.
    GIANT_CHECK(f.run("set_weather", {{"fog_density", 0.6}}).ok);
    f.weather.update(f.state.scene.weather, 0.1, {}, 1);
    const float share = sky().dust;
    GIANT_CHECK(share > 0.1f && share < 0.6f);
    GIANT_CHECK(f.run("set_weather", {{"preset", "sandstorm"}, {"wind_speed", 5}}).ok && f.state.scene.weather->dust_color.y == 0.3f);
    f.weather.update(f.state.scene.weather, 0.1, {}, 1);
    GIANT_CHECK(sky().dust_blown == 0.0f && sky().dust > 0.9f);
    GIANT_CHECK(f.run("set_weather", {{"wind_speed", 25}, {"wetness", 1}}).ok);
    f.weather.update(f.state.scene.weather, 0.1, {}, 1);
    GIANT_CHECK(sky().dust_blown == 0.0f);
    GIANT_CHECK(f.run("set_weather", {{"preset", "fair"}}).ok);
    f.weather.update(f.state.scene.weather, 0.1, {}, 1);
    GIANT_CHECK(sky().dust == 0.0f && sky().dust_blown == 0.0f);
    GIANT_CHECK(!f.run("set_weather", {{"dust", 2}}).ok && !f.run("set_weather", {{"dust_color", {0.5, 0.5}}}).ok && !f.run("set_weather", {{"dust_color", {0.5, 0.5, 4}}}).ok);
}
