// Weather in the editor: set, blended over seconds, cleared, undone; the
// clouds drift on the wind; the renderer's sky and light follow.
#include "../src/editor_commands.h"
#include "../src/mesh_library.h"
#include "../src/weather_state.h"

#include "giant_test.h"

#include "giant/world/weather.h"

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
    // Dusk: the sun 3 degrees under the horizon lights the ground no more, the air overhead still
    // (the sky is not black between sunset and the night's light); 6 under, neither.
    w = *world::weather_preset("fair");
    l.sun_elevation_degrees = -3.0f;
    GIANT_CHECK(weather_lighting(l, w).sun_light.x == 0.0f);
    // (Above the air: the scene's colour is the sun's on the ground, the air's share put back.)
    const float top = world::sun_above_air(l).x * l.sun_intensity;
    GIANT_CHECK(top > l.sun_color.x * l.sun_intensity);
    GIANT_CHECK(weather_sky(l, w, {}).sun_top.x == top);
    l.sun_elevation_degrees = -5.0f;
    const float dusk = weather_sky(l, w, {}).sun_top.x;
    GIANT_CHECK(dusk > 0.0f && dusk < top);
    l.sun_elevation_degrees = -6.0f;
    GIANT_CHECK(weather_sky(l, w, {}).sun_top.x == 0.0f);
    GIANT_CHECK(world::twilight_share(10.0f) == 1.0f && world::twilight_share(-90.0f) == 0.0f);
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
