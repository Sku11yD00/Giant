// The weather on the camera's lens: wetted by rain, dried under a roof, soaked coming up out of water, frosted in
// the cold; by command, with undo; and a storm of random steps that keeps it in range.
#include "../src/editor_commands.h"
#include "../src/mesh_library.h"
#include "../src/weather_lens.h"
#include "../src/weather_state.h"

#include "giant_test.h"

#include "giant/world/weather.h"

#include <cmath>
#include <limits>
#include <random>

using namespace giant;
using namespace giant::editor;
using ai::Json;

namespace {

std::optional<world::Weather> weather_of(float precipitation, float temperature) {
    world::Weather w;
    w.precipitation = precipitation;
    w.temperature = temperature;
    return w;
}

} // namespace

GIANT_TEST("weather on the lens: rain wets it in seconds, more looking up; a roof dries it; none asked for, none kept") {
    const auto rain = weather_of(1.0f, 12.0f), dry = weather_of(0.0f, 12.0f);
    WeatherLens lens;
    WeatherLens::Camera camera;
    camera.position = {5.0, 2.0, 5.0};
    const auto run = [&](const std::optional<world::Weather>& w, double seconds) {
        for (double t = 0.0; t < seconds - 1e-9; t += 1.0 / 60.0) lens.update(1.0f, w, {}, camera, 1.0 / 60.0);
    };
    run(dry, 1.0);
    GIANT_CHECK(lens.wet() == 0.0f && lens.frost() == 0.0f);
    run(rain, 1.0);
    const float soon = lens.wet();
    run(rain, 20.0);
    const float level = lens.wet();
    GIANT_CHECK(soon > 0.05f && soon < level && level > 0.35f && level < 0.45f);
    camera.forward = {0.0f, 1.0f, 0.0f};
    const double ran = lens.run_clock();
    run(rain, 20.0);
    GIANT_CHECK(lens.wet() > 0.99f && lens.run_clock() == ran); // (looking straight up: nothing runs down)
    camera.forward = {0.0f, -1.0f, 0.0f};
    run(rain, 80.0);
    GIANT_CHECK(std::fabs(lens.wet() - level) < 0.02f);
    // Paused: as it is. Half asked for: half.
    const float wet = lens.wet();
    lens.update(1.0f, rain, {}, camera, 0.0);
    GIANT_CHECK(lens.wet() == wet);
    lens.update(0.5f, rain, {}, camera, 0.0);
    GIANT_CHECK(lens.wet() == wet * 0.5f);
    // Walked under a roof: it dries, not at once.
    camera.roof = 1.0f;
    run(rain, 2.0);
    GIANT_CHECK(lens.wet() > 0.5f * wet);
    run(rain, 90.0);
    GIANT_CHECK(lens.wet() == 0.0f);
    // A cut from there out into the rain, looking up, the roof known to be gone a few frames later: wet as it would be
    // within a second. And a cut 10 m into a house: dry as soon.
    camera.forward = {0.0f, 1.0f, 0.0f};
    camera.position.x += 500.0;
    run(rain, 5.0 / 60.0);
    camera.roof = 0.0f;
    run(rain, 1.0);
    GIANT_CHECK(lens.wet() > 0.99f);
    camera.position.x += 10.0;
    run(rain, 5.0 / 60.0);
    camera.roof = 1.0f;
    run(rain, 1.2);
    GIANT_CHECK(lens.wet() < 0.01f);
    // Fast, 200 m a second, is no cut.
    camera.roof = 0.0f;
    run(rain, 20.0);
    camera.roof = 1.0f;
    for (int i = 0; i < 60; ++i) {
        camera.position.x += 200.0 / 60.0;
        run(rain, 1.0 / 60.0);
    }
    GIANT_CHECK(lens.wet() > 0.9f);
    lens.update(0.0f, rain, {}, camera, 1.0);
    GIANT_CHECK(lens.wet() == 0.0f && lens.clock() == 0.0);
}

GIANT_TEST("weather on the lens: up out of water it streams; frost grows in the cold, further in a blizzard, and melts indoors") {
    WeatherLens lens;
    WeatherLens::Camera camera;
    const auto run = [&](const std::optional<world::Weather>& w, const Vec3& wind, double seconds) {
        for (double t = 0.0; t < seconds - 1e-9; t += 0.05) lens.update(1.0f, w, wind, camera, 0.05);
    };
    const auto fair = weather_of(0.0f, 15.0f), cold = weather_of(0.0f, -20.0f), blizzard = weather_of(1.0f, -20.0f);
    run(fair, {}, 1.0);
    camera.under_water = true;
    run(fair, {}, 1.0);
    GIANT_CHECK(lens.wet() == 0.0f); // (nothing seen on it down there)
    camera.under_water = false;
    run(fair, {}, 0.05);
    GIANT_CHECK(lens.wet() > 0.98f);
    run(fair, {}, 120.0);
    GIANT_CHECK(lens.wet() == 0.0f);
    run(cold, {}, 10.0);
    GIANT_CHECK(lens.frost() > 0.02f && lens.frost() < 0.15f);
    run(cold, {}, 400.0);
    const float still = lens.frost();
    run(blizzard, {15.0f, 0.0f, 0.0f}, 400.0);
    GIANT_CHECK(still > 0.3f && still < 0.4f && lens.frost() > 0.95f);
    GIANT_CHECK(lens.wet() == 0.0f); // (flakes do not melt on it at -20)
    camera.roof = 1.0f;
    run(blizzard, {}, 100.0);
    GIANT_CHECK(lens.frost() == 0.0f);
    camera.roof = 0.0f;
    run(weather_of(1.0f, 0.0f), {}, 30.0);
    GIANT_CHECK(lens.frost() == 0.0f && lens.wet() > 0.0f);
}

GIANT_TEST("weather on the lens: whatever it is given it stays in range, and its clocks in their round") {
    std::mt19937 rng(7);
    const float bad[] = {0.0f, 1.0f, -3.0f, 1e30f, std::numeric_limits<float>::quiet_NaN(), std::numeric_limits<float>::infinity()};
    const auto pick = [&] { return rng() % 3 == 0 ? bad[rng() % 6] : static_cast<float>(rng() % 1000) / 500.0f - 1.0f; };
    WeatherLens lens;
    for (int i = 0; i < 20000; ++i) {
        WeatherLens::Camera camera;
        camera.position = {static_cast<double>(pick()) * 20.0, 0.0, 0.0};
        camera.forward = {pick(), pick(), pick()};
        camera.roof = pick();
        camera.under_water = rng() % 5 == 0;
        auto w = weather_of(static_cast<float>(rng() % 100) / 99.0f, static_cast<float>(rng() % 60) - 40.0f);
        if (rng() % 9 == 0) w.reset();
        const double seconds = rng() % 20 == 0 ? static_cast<double>(pick()) * 1e4 : 0.02;
        lens.update(rng() % 10 == 0 ? pick() : 1.0f, w, {pick(), pick(), pick()}, camera, seconds);
        GIANT_CHECK(lens.wet() >= 0.0f && lens.wet() <= 1.0f && lens.frost() >= 0.0f && lens.frost() <= 1.0f);
        GIANT_CHECK(lens.clock() >= 0.0 && lens.clock() < WeatherLens::k_round && lens.run_clock() >= 0.0 && lens.run_clock() < WeatherLens::k_round);
    }
}

GIANT_TEST("weather on the lens: set by command, with undo, told by get_weather") {
    ai::CommandRegistry commands;
    MeshLibrary meshes{nullptr};
    WeatherState weather;
    WeatherLens lens;
    EditorState state;
    state.meshes = &meshes;
    state.weather = &weather;
    state.weather_lens = &lens;
    register_scene_commands(commands, state);
    register_weather_commands(commands, state);
    const auto run = [&](const char* name, const Json& args = Json::object()) { return commands.execute(name, args, {}); };
    GIANT_CHECK(run("get_weather").value["on_lens"]["amount"] == 0.0f);
    GIANT_CHECK(run("set_weather_lens", {{"amount", 0.75}}).ok && state.scene.weather_on_lens == 0.75f);
    lens.update(state.scene.weather_on_lens, weather_of(1.0f, 12.0f), {}, {{}, {0.0f, 1.0f, 0.0f}, 0.0f, false}, 0.0);
    const Json told = run("get_weather").value["on_lens"];
    GIANT_CHECK(told["amount"] == 0.75f && told["wet"] == 0.75f && told["frost"] == 0.0f && told["drawn"] == false);
    GIANT_CHECK(run("undo").ok && state.scene.weather_on_lens == 0.0f && run("redo").ok && state.scene.weather_on_lens == 0.75f);
    GIANT_CHECK(!run("set_weather_lens").ok && !run("set_weather_lens", {{"amount", 1.5}}).ok && !run("set_weather_lens", {{"amount", "much"}}).ok);
    GIANT_CHECK(state.scene.weather_on_lens == 0.75f);
}
