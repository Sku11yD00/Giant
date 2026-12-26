// The Weather panel drawn without a window: every preset has a button that sets it, a slider is one undo
// step however long it is held, and the panel stands whatever the scene's weather and zones are.
#include "../src/editor_commands.h"
#include "../src/mesh_library.h"
#include "../src/ui/weather_panel.h"
#include "../src/weather_state.h"

#include "giant_test.h"

#include "giant/world/weather.h"

#include <imgui.h>

#include <set>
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
    WeatherPanel panel{commands, state};
    ImGuiContext* ctx = ImGui::CreateContext();
    float width = 300.0f;
    float scrolled = 0.0f; // how far it can scroll sideways
    float height = 0.0f;   // of what is in it
    Fixture() {
        ImGui::GetIO().BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
        ImGui::GetIO().IniFilename = nullptr;
        state.meshes = &meshes;
        state.weather = &weather;
        register_scene_commands(commands, state);
        register_weather_commands(commands, state);
        register_weather_zone_commands(commands, state);
    }
    ~Fixture() { ImGui::DestroyContext(ctx); }
    Fixture(const Fixture&) = delete;
    Fixture& operator=(const Fixture&) = delete;

    void frame(ImVec2 mouse, bool down) {
        ImGuiIO& io = ImGui::GetIO();
        io.DisplaySize = ImVec2(1000, 2000);
        io.DeltaTime = 1.0f / 60.0f;
        io.AddMousePosEvent(mouse.x, mouse.y);
        io.AddMouseButtonEvent(0, down);
        ImGui::NewFrame();
        ImGui::SetNextWindowPos(ImVec2(0, 0));
        ImGui::SetNextWindowSize(ImVec2(width, 2000));
        ImGui::Begin("panel test", nullptr, ImGuiWindowFlags_NoDecoration);
        panel.draw();
        scrolled = ImGui::GetScrollMaxX();
        height = ImGui::GetCursorPosY();
        ImGui::End();
        ImGui::Render();
    }
    void click(ImVec2 at) {
        frame(at, false);
        frame(at, true);
        frame(at, false);
    }
    // The preset the scene's weather is, if it is one.
    std::string preset() const {
        if (!state.scene.weather) return "";
        const world::Weather& w = *state.scene.weather;
        for (const std::string_view name : world::weather_preset_names()) {
            const world::Weather p = *world::weather_preset(name);
            if (p.cloud_cover == w.cloud_cover && p.precipitation == w.precipitation && p.temperature == w.temperature &&
                p.fog_density == w.fog_density && p.wind_speed == w.wind_speed && p.dust == w.dust && p.storms == w.storms) {
                return std::string(name);
            }
        }
        return "";
    }
};

constexpr ImVec2 k_away{-100, -100};

} // namespace

GIANT_TEST("weather panel: every preset has a button that sets it, in a narrow panel too") {
    for (const float width : {260.0f, 300.0f, 700.0f}) {
        Fixture f;
        f.width = width;
        for (int i = 0; i < 3; ++i) f.frame(k_away, false);
        std::set<std::string> reached;
        // (The buttons are the panel's first rows: clicked all over, each click starting from no weather.)
        for (float y = 12.0f; y < 260.0f; y += 11.0f) {
            for (float x = 20.0f; x < width; x += 30.0f) {
                f.state.scene.weather.reset();
                f.frame(k_away, false);
                f.click(ImVec2(x, y));
                if (const std::string name = f.preset(); !name.empty()) reached.insert(name);
            }
        }
        GIANT_CHECK(reached.size() == world::weather_preset_names().size());
        f.state.scene.weather.reset();
        for (int i = 0; i < 3; ++i) f.frame(k_away, false);
        GIANT_CHECK(f.scrolled <= 0.0f); // (with no weather too)
        GIANT_CHECK(f.commands.execute("set_weather", {{"preset", "sandstorm"}}, {}).ok);
        for (int i = 0; i < 3; ++i) f.frame(k_away, false);
        GIANT_CHECK(f.scrolled <= 0.0f); // nothing runs out of its side
    }
}

GIANT_TEST("weather panel: a slider held and dragged is one undo step") {
    Fixture f;
    GIANT_CHECK(f.commands.execute("set_weather", {{"preset", "fair"}}, {}).ok);
    const float before = f.state.scene.weather->cloud_cover;
    for (int i = 0; i < 3; ++i) f.frame(k_away, false);
    // The first row, looked for from the top, that changes the cloud cover while the mouse is held (a preset's
    // button does so only once let go).
    bool found = false;
    for (float y = 40.0f; y < 500.0f && !found; y += 6.0f) {
        f.frame(ImVec2(30.0f, y), false);
        f.frame(ImVec2(30.0f, y), true);
        std::set<float> values;
        for (float x = 40.0f; x <= 130.0f; x += 10.0f) {
            f.frame(ImVec2(x, y), true);
            values.insert(f.state.scene.weather->cloud_cover);
        }
        found = values.size() > 5;
        f.frame(ImVec2(found ? 130.0f : -100.0f, y), false); // (let go off a button: not pressed)
        if (!found) f.state.scene.weather = world::weather_preset("fair");
    }
    GIANT_CHECK(found);
    GIANT_CHECK(f.commands.execute("undo", Json::object(), {}).ok);
    GIANT_CHECK(f.state.scene.weather && f.state.scene.weather->cloud_cover == before);
}

GIANT_TEST("weather panel: opening and folding the groups changes nothing") {
    Fixture f;
    GIANT_CHECK(f.commands.execute("set_weather", {{"preset", "fair"}}, {}).ok);
    f.state.scene.weather->storms = 0.123f; // (a value no slider lands on)
    for (int i = 0; i < 3; ++i) f.frame(k_away, false);
    // Every group's header, clicked at its left end, twice over: open to shut and back. (A row clicked there
    // that is a slider or a button changes the weather and is not one.)
    int folded = 0;
    for (float y = 20.0f; y < 900.0f; y += 7.0f) {
        const world::Weather was = *f.state.scene.weather;
        const float tall = f.height;
        f.frame(ImVec2(200.0f, y), false);
        f.frame(ImVec2(200.0f, y), true);
        const bool stormy = f.state.scene.weather->storms != was.storms;
        f.frame(ImVec2(200.0f, y), false);
        f.frame(k_away, false);
        const bool toggled = f.height != tall;
        folded += toggled ? 1 : 0;
        GIANT_CHECK(!(toggled && stormy));
        f.state.scene.weather = was;
        f.frame(k_away, false);
    }
    GIANT_CHECK(folded >= 5);
}

GIANT_TEST("weather panel: it stands with no weather, with zones and none, and with the most zones there can be") {
    Fixture f;
    f.frame(k_away, false);
    GIANT_CHECK(f.commands.execute("set_weather", {{"preset", "sandstorm"}}, {}).ok);
    for (usize i = 0; i < world::k_max_weather_zones; ++i) {
        GIANT_CHECK(f.commands.execute("set_weather_zone", {{"name", "z" + std::to_string(i)}, {"preset", "rain"}}, {}).ok);
    }
    f.frame(k_away, false);
    f.frame(k_away, false);
    GIANT_CHECK(f.scrolled <= 0.0f);
    f.state.scene.weather.reset(); // the zones stay: to be seen and taken away
    f.frame(k_away, false);
    f.state.weather = nullptr;
    f.frame(k_away, false);
    GIANT_CHECK(f.state.scene.weather_zones.size() == world::k_max_weather_zones);
}
