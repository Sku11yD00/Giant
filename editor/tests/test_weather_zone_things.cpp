// Weather zones as things in the scene (ui/weather_zone_things.h): what the Outliner, the handles, a copy and
// the cards are given is what set_weather_zone takes, and the cards change the zone they are drawn for.
#include "../src/editor_commands.h"
#include "../src/mesh_library.h"
#include "../src/ui/weather_zone_things.h"
#include "../src/weather_state.h"

#include "giant_test.h"

#include "giant/world/weather.h"
#include "giant/world/weather_zone.h"

#include <imgui.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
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
    PlacedKind kind = weather_zone_kind(state);
    std::vector<PlacedCard> cards = weather_zone_cards(state);
    ImGuiContext* ctx = ImGui::CreateContext();
    int failed = 0;      // commands a card ran that were refused
    float scrolled = 0.0f;
    Fixture() {
        ImGui::GetIO().BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
        ImGui::GetIO().IniFilename = nullptr;
        state.meshes = &meshes;
        state.weather = &weather;
        register_scene_commands(commands, state);
        register_weather_commands(commands, state);
        register_weather_zone_commands(commands, state);
        GIANT_CHECK(run("set_weather", {{"preset", "fair"}}).ok);
    }
    ~Fixture() { ImGui::DestroyContext(ctx); }
    Fixture(const Fixture&) = delete;
    Fixture& operator=(const Fixture&) = delete;

    ai::CommandResult run(const std::string& name, const Json& args = Json::object(), u64 group = 0) {
        return commands.execute(name, args, {group, true});
    }
    const std::vector<world::WeatherZone>& zones() const { return state.scene.weather_zones; }
    ai::CommandResult make(const char* name, const DVec3& at) {
        Json args = kind.fresh(at);
        args["name"] = name;
        return run(kind.set, args);
    }
    // Zone `i`'s card, as Details draws it (merge group 7: one hold).
    void frame(usize card, usize i, ImVec2 mouse, bool down, float width = 300.0f) {
        ImGuiIO& io = ImGui::GetIO();
        io.DisplaySize = ImVec2(1000, 2000);
        io.DeltaTime = 1.0f / 60.0f;
        io.AddMousePosEvent(mouse.x, mouse.y);
        io.AddMouseButtonEvent(0, down);
        ImGui::NewFrame();
        ImGui::SetNextWindowPos(ImVec2(0, 0));
        ImGui::SetNextWindowSize(ImVec2(width, 2000));
        ImGui::Begin("card test", nullptr, ImGuiWindowFlags_NoDecoration);
        const std::string name = i < zones().size() ? zones()[i].name : "gone";
        const Json fields = i < zones().size() ? kind.fields(i) : Json::object();
        DetailsEdit edit;
        edit.run = [this](std::string_view command, Json args) { failed += run(std::string(command), args, 7).ok ? 0 : 1; };
        cards[card].draw(PlacedItem{kind.kind, name, i, fields, std::nullopt}, edit);
        scrolled = ImGui::GetScrollMaxX();
        ImGui::End();
        ImGui::Render();
    }
};

constexpr ImVec2 k_away{-100, -100};

} // namespace

GIANT_TEST("weather zone things: one put down from + Add, listed, moved, sized, copied, renamed and taken away") {
    Fixture f;
    GIANT_CHECK(f.kind.count() == 0 && f.kind.refuses().empty());
    GIANT_CHECK(f.make("Weather zone 1", {30, 5, -40}).ok);
    GIANT_CHECK(f.zones().size() == 1 && f.zones()[0].x == 30.0 && f.zones()[0].z == -40.0 && f.zones()[0].weather.precipitation > 0.0f);
    const PlacedRow row = f.kind.row(0);
    GIANT_CHECK(row.name == "Weather zone 1" && row.on && row.at && row.at->x == 30.0 && row.at->z == -40.0);
    GIANT_CHECK(f.kind.shape(0).form == PlacedShape::Form::ring && f.kind.shape(0).size.x == 2.0f * f.zones()[0].radius);
    // The handles: `fields`' position and size, changed and given back.
    GIANT_CHECK(f.run(f.kind.set, {{"name", "Weather zone 1"}, {"position", {100, 0, 200}}}).ok && f.zones()[0].x == 100.0 && f.zones()[0].z == 200.0);
    Json size = f.kind.fields(0)["size"];
    for (Json& side : size) side = side.get<double>() * 2.5;
    const float before = f.zones()[0].radius;
    GIANT_CHECK(f.run(f.kind.set, {{"name", "Weather zone 1"}, {"size", size}}).ok && f.zones()[0].radius == before * 2.5f);
    // A copy: all its fields under another name are the same zone, odd values too.
    GIANT_CHECK(f.run(f.kind.set, {{"name", "Weather zone 1"}, {"radius", 333.33}, {"edge", 77.7}, {"strength", 0.7}, {"enabled", false}, {"wind_speed", 7.3},
                                   {"temperature", -11.1}, {"dust", 0.13}, {"ice", 0.9}, {"snow_cover", 0.31}, {"fog_height", 41.7}}).ok);
    Json copy = f.kind.fields(0);
    copy["name"] = "Weather zone 2";
    GIANT_CHECK(f.run(f.kind.set, copy).ok);
    world::WeatherZone same = f.zones()[0];
    same.name = "Weather zone 2";
    GIANT_CHECK(f.zones()[1] == same);
    GIANT_CHECK(!f.kind.row(1).on); // (off: dimmed)
    GIANT_CHECK(f.run(f.kind.set, {{"name", "Weather zone 2"}, {f.kind.rename_field, "pass"}}).ok && f.zones()[1].name == "pass");
    GIANT_CHECK(f.run(f.kind.remove, {{"name", "pass"}}).ok && f.kind.count() == 1);
}

GIANT_TEST("weather zone things: every setting the command has is on a card, in the fields, or meant to be left out") {
    Fixture f;
    GIANT_CHECK(f.make("a", {}).ok);
    const Json fields = f.kind.fields(0);
    std::set<std::string> shown;
    for (const PlacedCard& card : f.cards) shown.insert(card.covers.begin(), card.covers.end());
    const Json* schema = nullptr;
    for (const ai::CommandDesc& c : f.commands.commands()) {
        if (c.name == f.kind.set) schema = &c.input_schema;
    }
    GIANT_CHECK(schema != nullptr);
    if (schema == nullptr) return;
    for (const auto& [name, unused] : (*schema)["properties"].items()) {
        const bool hidden = std::find(f.kind.hidden.begin(), f.kind.hidden.end(), name) != f.kind.hidden.end();
        GIANT_CHECK(name == "name" || hidden || fields.contains(name));
        GIANT_CHECK(name == "name" || name == "position" || hidden || shown.contains(name));
    }
    for (const auto& [name, unused] : fields.items()) GIANT_CHECK((*schema)["properties"].contains(name));
}

GIANT_TEST("weather zone things: another cannot be added where it would not be seen, and the row says one is not there") {
    Fixture f;
    GIANT_CHECK(f.make("a", {}).ok && f.kind.row(0).on);
    GIANT_CHECK(f.run("use_weather_zones", {{"on", false}}).ok && !f.kind.refuses().empty() && !f.kind.row(0).on);
    GIANT_CHECK(f.run("use_weather_zones", {{"on", true}}).ok && f.kind.refuses().empty());
    for (usize i = 1; i < world::k_max_weather_zones; ++i) GIANT_CHECK(f.make(("z" + std::to_string(i)).c_str(), {}).ok);
    GIANT_CHECK(!f.kind.refuses().empty() && !f.make("more", {}).ok);
    f.state.scene.weather.reset();
    GIANT_CHECK(!f.kind.refuses().empty());
}

GIANT_TEST("weather zone things: the cards' buttons and sliders change the zone they are drawn for, and no other") {
    for (const float width : {240.0f, 300.0f, 700.0f}) {
        Fixture f;
        GIANT_CHECK(f.make("other", {900, 0, 0}).ok && f.make("a", {}).ok);
        const world::WeatherZone other = f.zones()[0];
        std::set<std::string> changed;
        const auto differs = [&](const Json& was) {
            const Json now = f.kind.fields(1);
            std::vector<std::string> these;
            for (const auto& [name, value] : now.items()) {
                if (was[name] != value) these.push_back(name);
            }
            // (Only what changed alone: a preset's button changes most, a radius made small its edge.)
            std::erase(these, these.size() == 2 && was["size"] != now["size"] ? "edge" : "");
            if (these.size() == 1) changed.insert(these[0]);
        };
        for (usize card = 0; card < 2; ++card) {
            for (int i = 0; i < 3; ++i) f.frame(card, 1, k_away, false, width);
            GIANT_CHECK(f.scrolled <= 0.0f);
            for (float y = 12.0f; y < 760.0f; y += 9.0f) {
                for (const float x : {16.0f, 40.0f, 0.4f * width}) {
                    const Json was = f.kind.fields(1);
                    f.frame(card, 1, ImVec2(x, y), false, width);
                    f.frame(card, 1, ImVec2(x, y), true, width);
                    f.frame(card, 1, ImVec2(x + 3.0f, y), true, width);
                    f.frame(card, 1, ImVec2(x + 3.0f, y), false, width);
                    differs(was);
                }
            }
        }
        GIANT_CHECK(f.failed == 0);
        GIANT_CHECK(f.zones().size() == 2 && f.zones()[0] == other);
        for (const PlacedCard& card : f.cards) {
            for (const std::string& field : card.covers) {
                if (!changed.contains(field == "radius" ? "size" : field)) std::printf("not reached: %s\n", field.c_str());
                GIANT_CHECK(changed.contains(field == "radius" ? "size" : field));
            }
        }
    }
}

GIANT_TEST("weather zone things: a slider held during a change goes on with it, and a card outlives its zone") {
    Fixture f;
    GIANT_CHECK(f.make("a", {}).ok);
    for (int i = 0; i < 2; ++i) f.weather.update(f.state.scene.weather, 1.0, {}, f.state.scene_generation, f.state.scene.weather_zones, true);
    const double left = f.weather.zone_remaining("a");
    GIANT_CHECK(left > 1.0 && left < 5.0);
    for (float y = 12.0f; y < 200.0f; y += 6.0f) {
        f.frame(0, 0, ImVec2(100, y), false);
        f.frame(0, 0, ImVec2(100, y), true);
        f.frame(0, 0, ImVec2(100, y), false);
    }
    GIANT_CHECK(f.failed == 0);
    f.weather.update(f.state.scene.weather, 0.0, {}, f.state.scene_generation, f.state.scene.weather_zones, true);
    GIANT_CHECK(f.weather.zone_remaining("a") > 0.0);
    f.state.scene.weather.reset(); // (its note, with no weather, no weather state and the zone gone)
    f.frame(0, 0, k_away, false);
    f.state.weather = nullptr;
    for (usize card = 0; card < 2; ++card) f.frame(card, 0, k_away, false);
    GIANT_CHECK(f.run(f.kind.remove, {{"name", "a"}}).ok);
    for (usize card = 0; card < 2; ++card) f.frame(card, 0, k_away, false);
    GIANT_CHECK(f.failed == 0);
}

GIANT_TEST("weather zone things: a preset's button gives a zone that preset's ground too") {
    Fixture f;
    GIANT_CHECK(f.make("a", {}).ok);
    const auto step = [&] { f.weather.update(f.state.scene.weather, 0.1, {}, f.state.scene_generation, f.state.scene.weather_zones, true); };
    step();
    GIANT_CHECK(f.weather.zones()[0].ground.snow_cover == 0.0f);
    std::set<float> snow;
    for (int i = 0; i < 3; ++i) f.frame(1, 0, k_away, false);
    for (float y = 12.0f; y < 260.0f; y += 9.0f) {
        for (const float x : {60.0f, 200.0f}) {
            const world::LocalWeather was = f.zones()[0].weather;
            f.frame(1, 0, ImVec2(x, y), false);
            f.frame(1, 0, ImVec2(x, y), true);
            f.frame(1, 0, ImVec2(x, y), false);
            const world::LocalWeather& now = f.zones()[0].weather;
            if (was.cloud_cover == now.cloud_cover || was.temperature == now.temperature) continue; // (no preset's)
            step();
            GIANT_CHECK(std::abs(f.weather.zones()[0].ground.snow_cover - now.snow_cover) < 0.01f);
            snow.insert(now.snow_cover);
        }
    }
    GIANT_CHECK(snow.size() >= 2);
}

GIANT_TEST("weather zone things: in + Add, the Outliner's groups and Details by their registration, copied by it") {
    Fixture f;
    const PlacedKind* kind = f.state.placed.find("weather_zone");
    GIANT_CHECK(kind != nullptr);
    if (kind == nullptr) return;
    for (PlacedCard& card : weather_zone_cards(f.state)) GIANT_CHECK(f.state.placed.add_card("weather_zone", std::move(card)));
    GIANT_CHECK(f.state.placed.cards("weather_zone").size() == 2);
    const auto run = [&](const std::optional<PlacedCommand>& c) { return c && f.run(c->command, c->args).ok; };
    GIANT_CHECK(run(PlacedThings::make_new(*kind, {10, 0, 20})) && f.zones()[0].name == "Weather zone 1" && f.zones()[0].x == 10.0);
    GIANT_CHECK(f.run("set_weather_zone", {{"name", "Weather zone 1"}, {"edge", 33}, {"temperature", -7}}).ok);
    GIANT_CHECK(PlacedThings::may_copy(*kind) && run(PlacedThings::copy_of(*kind, 0, {100, 0, 0})));
    GIANT_CHECK(f.zones().size() == 2 && f.zones()[1].name == "Weather zone 2" && f.zones()[1].x == 110.0 && f.zones()[1].z == 20.0);
    GIANT_CHECK(f.zones()[1].edge == 33.0f && f.zones()[1].weather == f.zones()[0].weather && f.zones()[1].radius == f.zones()[0].radius);
    GIANT_CHECK(f.run(f.kind.remove, {{"name", PlacedThings::take_away(*kind, "Weather zone 1").args["name"]}}).ok);
    GIANT_CHECK(PlacedThings::index_of(*kind, "Weather zone 2") == usize{0} && f.state.placed.total() == 1);
}
