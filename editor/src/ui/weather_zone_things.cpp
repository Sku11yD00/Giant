#include "weather_zone_things.h"

#include "../editor_commands.h"
#include "../weather_state.h"
#include "icons.h"
#include "look.h"
#include "weather_controls.h"

#include "giant/world/weather.h"
#include "giant/world/weather_zone.h"

#include <imgui.h>

#include <algorithm>
#include <string>
#include <utility>

namespace giant::editor {

namespace {

constexpr float k_new_radius = 200.0f; // metres: its rim is in sight from where it is put

// Its middle, on the ground there.
DVec3 middle(const EditorState& state, const world::WeatherZone& z) {
    return {z.x, state.scene.terrain.height_at(z.x, z.z).value_or(0.0), z.z};
}

ai::Json fields_of(const EditorState& state, const world::WeatherZone& z) {
    const DVec3 at = middle(state, z);
    const double across = 2.0 * static_cast<double>(z.radius);
    const world::LocalWeather& w = z.weather;
    return {{"position", {at.x, at.y, at.z}},
            {"size", {across, across, across}},
            {"edge", z.edge},
            {"strength", z.strength},
            {"enabled", z.enabled},
            {"cloud_cover", w.cloud_cover},
            {"cloud_density", w.cloud_density},
            {"wind_direction_degrees", w.wind_direction_degrees},
            {"wind_speed", w.wind_speed},
            {"fog_density", w.fog_density},
            {"fog_height", w.fog_height},
            {"haze", w.haze},
            {"dust", w.dust},
            {"precipitation", w.precipitation},
            {"temperature", w.temperature},
            {"wetness", w.wetness},
            {"snow_cover", w.snow_cover},
            {"ice", w.ice}};
}

// The zone a card draws (a copy: a command it runs changes the list).
std::optional<world::WeatherZone> zone_of(const EditorState& state, const PlacedItem& item) {
    if (item.index >= state.scene.weather_zones.size()) return std::nullopt;
    return state.scene.weather_zones[item.index];
}

// Sets one field of it. A change under way goes on over what is left of it, as the scene's weather's does.
void change(const EditorState& state, const PlacedItem& item, DetailsEdit& edit, const char* field, ai::Json value) {
    ai::Json args{{"name", item.name}, {field, std::move(value)}};
    if (const double left = state.weather != nullptr ? state.weather->zone_remaining(item.name) : 0.0; left > 0.0) args["over_seconds"] = left;
    edit.run("set_weather_zone", std::move(args));
}

struct Sliders {
    const EditorState& state;
    const PlacedItem& item;
    DetailsEdit& edit;
    void operator()(const char* label, const char* field, float value, float lo, float hi, const char* help, const char* format = "%.2f",
                    ImGuiSliderFlags flags = 0) const {
        if (ImGui::SliderFloat(label, &value, lo, hi, format, flags)) change(state, item, edit, field, std::clamp(value, lo, hi));
        item_note(help);
    }
};

void draw_place(const EditorState& state, const PlacedItem& item, DetailsEdit& edit) {
    const std::optional<world::WeatherZone> z = zone_of(state, item);
    if (!z) return;
    const Sliders slider{state, item, edit};
    if (bool on = z->enabled; ImGui::Checkbox("On", &on)) change(state, item, edit, "enabled", on);
    item_note("Off: kept, but its weather is not there.");
    beside(button_width("Move here"));
    if (ImGui::Button("Move here")) {
        edit.run("set_weather_zone", {{"name", item.name}, {"x", state.camera.position.x}, {"z", state.camera.position.z}});
    }
    item_note("Puts its middle under the view.");
    ImGui::PushItemWidth(weather_slider_width());
    slider("Radius", "radius", z->radius, world::k_least_zone_radius, world::k_most_zone_radius, "From its middle to where the last of it ends.",
           "%.0f m", ImGuiSliderFlags_Logarithmic);
    slider("Edge", "edge", z->edge, 1.0f, z->radius, "How far in from the rim it comes in over.", "%.0f m", ImGuiSliderFlags_Logarithmic);
    slider("Strength", "strength", z->strength, 0.0f, 1.0f, "How much of it there is over the scene's weather at most.");
    ImGui::PopItemWidth();
    const auto note = [](const char* text) {
        ImGui::PushStyleColor(ImGuiCol_Text, look().text3);
        ImGui::TextWrapped("%s", text);
        ImGui::PopStyleColor();
    };
    if (!weather_zones_on(state)) {
        note("Not shown: the Weather panel is set to the same weather everywhere.");
    } else if (!weather_round_zones(state)) {
        note("Not shown: the scene has no weather (Weather panel).");
    } else if (state.weather != nullptr) {
        for (const WeatherState::Zone& shown : state.weather->zones()) {
            if (shown.zone.name == item.name && shown.here > 0.0f) note("You are in it.");
        }
    }
}

void draw_weather(const EditorState& state, const PlacedItem& item, DetailsEdit& edit) {
    if (const auto picked = weather_preset_buttons("Its weather becomes this over 5 seconds, its ground (wet, snowed over) at once. "
                                                   "The sliders below then change it further.")) {
        // (A preset alone leaves the ground to its weather: snow would take a quarter of an hour to lie.)
        const world::LocalWeather to = world::local_weather(world::weather_preset(*picked).value_or(world::Weather{}));
        edit.run("set_weather_zone", {{"name", item.name}, {"preset", std::string(*picked)}, {"wetness", to.wetness},
                                      {"snow_cover", to.snow_cover}, {"ice", to.ice}, {"over_seconds", 5.0}});
    }
    const std::optional<world::WeatherZone> z = zone_of(state, item);
    if (!z) return;
    const world::LocalWeather& w = z->weather;
    const Sliders slider{state, item, edit};
    ImGui::PushItemWidth(weather_slider_width());
    slider("Cloud cover", "cloud_cover", w.cloud_cover, 0.0f, 1.0f, "How much of the sky over it the clouds fill: 1 shuts it.");
    slider("Cloud density", "cloud_density", w.cloud_density, 0.0f, 1.0f, "Thin and see-through, or thick and dark below.");
    slider("Wind direction", "wind_direction_degrees", w.wind_direction_degrees, -360.0f, 360.0f, "Where it blows to.", "%.0f deg");
    slider("Wind speed", "wind_speed", w.wind_speed, 0.0f, 200.0f, "Near the ground about half of it. The clouds drift with the scene's.", "%.1f m/s",
           ImGuiSliderFlags_Logarithmic);
    slider("Fog", "fog_density", w.fog_density, 0.0f, 1.0f, "Fog lying on the ground.");
    slider("Fog height", "fog_height", w.fog_height, 1.0f, 10000.0f, "It thins with height: half as thick this far up.", "%.0f m",
           ImGuiSliderFlags_Logarithmic);
    slider("Haze", "haze", w.haze, 0.0f, 10.0f, "How milky the air is far off.");
    slider("Dust", "dust", w.dust, 0.0f, 1.0f, "Dust or sand in the air: a sandstorm at 1. Its colour is the scene's.");
    slider("Rain / snow", "precipitation", w.precipitation, 0.0f, 1.0f, "How hard it falls: rain, or snow below freezing.");
    slider("Temperature", "temperature", w.temperature, -50.0f, 50.0f, "Rain above 2, sleet about 0, snow below.", "%.0f C");
    slider("Ground wet", "wetness", w.wetness, 0.0f, 1.0f, "Puts its ground there now; its weather then wets or dries it.");
    slider("Snow lying", "snow_cover", w.snow_cover, 0.0f, 1.0f, "Puts it there now; its weather then adds to it or melts it.");
    slider("Ice", "ice", w.ice, 0.0f, 1.0f, "On its ponds and lakes.");
    ImGui::PopItemWidth();
}

} // namespace

PlacedKind weather_zone_kind(EditorState& state) {
    const auto zone = [&state](usize i) -> const world::WeatherZone& { return state.scene.weather_zones[i]; };
    PlacedKind k;
    k.kind = "weather_zone";
    k.title = "Weather zone";
    k.group = "Zones";
    k.order = 130;
    k.icon = icons::cloud;
    k.hue = {0x7f, 0xc4, 0xe8};
    k.about = "A place with a weather of its own in the scene's: a snowed-in pass, a wood always in fog, a rainy coast. "
              "Seen from afar and walked into. A new one rains until its Weather card is given another.";
    k.count = [&state] { return state.scene.weather_zones.size(); };
    k.row = [&state, zone](usize i) {
        const world::WeatherZone& z = zone(i);
        return PlacedRow{z.name, middle(state, z), z.enabled && weather_zones_on(state)};
    };
    k.fields = [&state, zone](usize i) { return fields_of(state, zone(i)); };
    k.shape = [&state, zone](usize i) { return PlacedShape::ring(middle(state, zone(i)), 2.0f * zone(i).radius); };
    k.set = "set_weather_zone";
    k.remove = "remove_weather_zone";
    k.rename_field = "new_name";
    k.sizes = true;
    k.fresh = [](const DVec3& at) {
        return ai::Json{{"position", {at.x, at.y, at.z}}, {"radius", k_new_radius}, {"preset", "rain"}, {"over_seconds", 5.0}};
    };
    k.refuses = [&state]() -> std::string {
        if (!weather_round_zones(state)) return "The scene has no weather for it to stand in: pick one on the Weather panel first.";
        if (!weather_zones_on(state)) return "The Weather panel is set to the same weather everywhere.";
        if (state.scene.weather_zones.size() >= world::k_max_weather_zones) {
            return "There are " + std::to_string(world::k_max_weather_zones) + " weather zones, the most there can be.";
        }
        return {};
    };
    // (What is not a setting of it but a way to set it.)
    k.hidden = {"x", "z", "size", "radius", "preset", "over_seconds", "new_name"};
    return k;
}

std::vector<PlacedCard> weather_zone_cards(EditorState& state) {
    std::vector<PlacedCard> cards(2);
    cards[0].title = "Place";
    cards[0].icon = icons::circle;
    cards[0].about = "How wide it is, how soft its rim, how strong.";
    cards[0].settings = {"On", "Move here", "Radius", "Edge", "Strength"};
    cards[0].covers = {"radius", "edge", "strength", "enabled"};
    cards[0].order = 10;
    cards[0].draw = [&state](const PlacedItem& item, DetailsEdit& edit) { draw_place(state, item, edit); };
    cards[1].title = "Weather";
    cards[1].icon = icons::cloud;
    cards[1].about = "The weather there: a preset, then its own clouds, wind, fog, rain or snow, and ground.";
    cards[1].settings = {"Cloud cover", "Cloud density", "Wind direction", "Wind speed", "Fog", "Fog height", "Haze", "Dust",
                         "Rain / snow", "Temperature", "Ground wet", "Snow lying", "Ice"};
    cards[1].covers = {"cloud_cover", "cloud_density", "wind_direction_degrees", "wind_speed", "fog_density", "fog_height", "haze", "dust",
                       "precipitation", "temperature", "wetness", "snow_cover", "ice"};
    cards[1].order = 20;
    cards[1].draw = [&state](const PlacedItem& item, DetailsEdit& edit) { draw_weather(state, item, edit); };
    return cards;
}

} // namespace giant::editor
