#include "weather_panel.h"

#include "../weather_state.h"
#include "look.h"
#include "weather_controls.h"

#include "giant/core/log.h"
#include "giant/world/weather.h"
#include "giant/world/weather_zone.h"

#include <imgui.h>

#include <algorithm>
#include <optional>
#include <string>

namespace giant::editor {

void WeatherPanel::run(const char* command, const ai::Json& args, u64 merge_group) {
    const ai::CommandResult result = m_commands.execute(command, args, {merge_group, true});
    if (!result.ok) log_warning("editor", std::string(command) + ": " + result.error);
}

u64 WeatherPanel::edit_group() const { return (static_cast<u64>(ImGui::GetItemID()) << 32) | m_edit_epoch; }

void WeatherPanel::draw() {
    if (!ImGui::IsAnyItemActive()) ++m_edit_epoch;
    draw_presets();
    if (const std::optional<world::Weather> w = m_state.scene.weather) { // (a copy: a command may take it away)
        draw_groups(*w);
        if (ImGui::Button("Clear weather")) run("clear_weather");
        item_note("Takes the weather away: the flat sky colours of the Lighting panel show.");
    } else {
        ImGui::PushStyleColor(ImGuiCol_Text, look().text3);
        ImGui::TextWrapped("No weather: the flat sky colours show. Pick one above.");
        ImGui::PopStyleColor();
    }
    // (Without a weather there is nothing to stand in, but those kept are still in the Outliner.)
    if (m_state.scene.weather || !m_state.scene.weather_zones.empty()) draw_zones();
}

void WeatherPanel::draw_presets() {
    const auto picked = weather_preset_buttons("Blends in over 5 seconds (at once where there was no weather). The sliders below then change it further.");
    if (picked) run("set_weather", {{"preset", std::string(*picked)}, {"over_seconds", 5.0}});
}

void WeatherPanel::draw_groups(const world::Weather& w) {
    const auto set = [this](const char* field, float value) {
        ai::Json args = {{field, value}};
        // During a preset's blend, a slider keeps blending (over what is left).
        if (m_state.weather != nullptr && m_state.weather->remaining() > 0.0) args["over_seconds"] = m_state.weather->remaining();
        run("set_weather", args, edit_group());
    };
    const auto slider = [&set](const char* label, const char* field, float value, float lo, float hi, const char* help,
                               const char* format = "%.2f", ImGuiSliderFlags flags = 0) {
        if (ImGui::SliderFloat(label, &value, lo, hi, format, flags)) set(field, std::clamp(value, lo, hi));
        item_note(help);
    };
    ImGui::PushItemWidth(weather_slider_width());
    if (ImGui::CollapsingHeader("Clouds", ImGuiTreeNodeFlags_DefaultOpen)) {
        slider("Cloud cover", "cloud_cover", w.cloud_cover, 0.0f, 1.0f, "How much of the sky the clouds fill: 1 shuts it.");
        slider("Cloud density", "cloud_density", w.cloud_density, 0.0f, 1.0f, "Thin and see-through, or thick and dark below.");
        slider("Cloud size", "cloud_scale", w.cloud_scale, 0.25f, 4.0f, "How wide the clouds are.");
        slider("Cloud base", "cloud_base", w.cloud_base, 100.0f, 10000.0f, "How high they start.", "%.0f m");
        slider("Cloud thickness", "cloud_thickness", w.cloud_thickness, 100.0f, 10000.0f, "How tall they are from base to top.", "%.0f m");
        slider("High clouds", "high_clouds", w.high_clouds, 0.0f, 1.0f, "Thin ice clouds some 9 km up.");
        slider("Rainbow", "rainbow", w.rainbow, 0.0f, 1.0f, "How strong, where sun and rain make one.");
        slider("Aurora", "aurora", w.aurora, 0.0f, 1.0f, "Northern lights, seen at night.");
    }
    if (ImGui::CollapsingHeader("Wind and fog", ImGuiTreeNodeFlags_DefaultOpen)) {
        slider("Wind direction", "wind_direction_degrees", w.wind_direction_degrees, -360.0f, 360.0f, "Where it blows to.", "%.0f deg");
        slider("Wind speed", "wind_speed", w.wind_speed, 0.0f, 200.0f, "Of the clouds; near the ground about half of it.", "%.1f m/s",
               ImGuiSliderFlags_Logarithmic);
        slider("Fog", "fog_density", w.fog_density, 0.0f, 1.0f, "Fog lying on the ground.");
        slider("Fog height", "fog_height", w.fog_height, 1.0f, 10000.0f, "It thins with height: half as thick this far up.", "%.0f m", ImGuiSliderFlags_Logarithmic);
        slider("Haze", "haze", w.haze, 0.0f, 10.0f, "How milky the air is far off.");
        slider("Dust", "dust", w.dust, 0.0f, 1.0f, "Dust or sand in the air: a sandstorm at 1.");
        if (float rgb[3] = {w.dust_color.x, w.dust_color.y, w.dust_color.z};
            w.dust > 0.0f && ImGui::ColorEdit3("Dust colour", rgb, ImGuiColorEditFlags_Float)) {
            run("set_weather", {{"dust_color", {std::clamp(rgb[0], 0.0f, 1.0f), std::clamp(rgb[1], 0.0f, 1.0f), std::clamp(rgb[2], 0.0f, 1.0f)}}},
                edit_group());
        }
        if (w.dust > 0.0f) item_note("The colour of the dust in the air and of what it leaves on the ground: sand, red earth, grey ash.");
        slider("Ground level", "ground_level", w.ground_level, -10000.0f, 10000.0f, "The land's own height: clouds, storms, fog and dust are measured from it.", "%.0f m");
    }
    if (ImGui::CollapsingHeader("Rain and snow", ImGuiTreeNodeFlags_DefaultOpen)) {
        slider("Rain / snow", "precipitation", w.precipitation, 0.0f, 1.0f, "How hard it falls: rain, or snow below freezing.");
        slider("Temperature", "temperature", w.temperature, -50.0f, 50.0f, "Rain above 2, sleet about 0, snow below. Water freezes in the cold too, the sea later than ponds.", "%.0f C");
        if (bool deep = w.extreme_cold > 0.5f; ImGui::Checkbox("Extreme cold", &deep)) set("extreme_cold", deep ? 1.0f : 0.0f);
        item_note("Arctic cold: the sea smokes and freezes.");
        if (bool cover = m_state.render_settings.weather_cover; ImGui::Checkbox("Roofs keep the weather out", &cover)) {
            run("set_render_settings", {{"weather_cover", cover}});
        }
        item_note("Rain, snow, puddles and the haze of fog stay out of closed rooms. Off: they come in everywhere.");
        if (float lens = m_state.scene.weather_on_lens; ImGui::SliderFloat("On the lens", &lens, 0.0f, 1.0f, "%.2f")) {
            run("set_weather_lens", {{"amount", std::clamp(lens, 0.0f, 1.0f)}}, edit_group());
        }
        item_note("Rain drops on the camera's lens, running down and drying, and frost from the edges in the cold. 0: none.");
        if (float icicles = m_state.scene.icicles; ImGui::SliderFloat("Icicles", &icicles, 0.0f, 1.0f, "%.2f")) {
            run("set_icicles", {{"amount", std::clamp(icicles, 0.0f, 1.0f)}}, edit_group());
        }
        item_note("They hang from roof edges by themselves while snow lies and it freezes. 0: none.");
    }
    if (ImGui::CollapsingHeader("Storms###storms_group")) {
        slider("Storms", "storms", w.storms, 0.0f, 1.0f, "Thunderstorms that drift by, each with its own rain and lightning.");
        slider("Changes", "changes", w.changes, 0.0f, 1.0f, "Lets the weather wander by itself, from fair to stormy and back.");
    }
    if (ImGui::CollapsingHeader("Ground and glass now###ground_now")) {
        // The ground's start values: setting one puts the ground there now.
        slider("Ground wet", "wetness", w.wetness, 0.0f, 1.0f, "Puts the ground there now; the weather then wets or dries it.");
        slider("Snow lying", "snow_cover", w.snow_cover, 0.0f, 1.0f, "Puts it there now; the weather then adds to it or melts it.");
        slider("Ice", "ice", w.ice, 0.0f, 1.0f, "On ponds and lakes.");
        slider("Sea ice", "sea_ice", w.sea_ice, 0.0f, 1.0f, "On the sea.");
        if (m_state.weather != nullptr) {
            const world::Ground g = m_state.weather->ground();
            const world::Falling f = world::falling(m_state.weather->shown() ? *m_state.weather->shown() : w);
            ImGui::PushStyleColor(ImGuiCol_Text, look().text3);
            ImGui::TextWrapped("Now: ground %.0f%% wet, %.0f%% snow, %.0f%% ice, sea %.0f%% ice; falling: rain %.2f, snow %.2f",
                               g.wetness * 100.0f, g.snow_cover * 100.0f, g.ice * 100.0f, g.sea_ice * 100.0f, f.rain, f.snow);
            ImGui::PopStyleColor();
            // What the weather has done to what stands in the open (glass's wear reads it): worked out by
            // itself as the weather runs; set here to see a state now, or run the weather ahead.
            const auto worn = [this](const char* label, const char* field, float value, const char* help) {
                if (ImGui::SliderFloat(label, &value, 0.0f, 1.0f, "%.2f")) run("set_weather", {{field, std::clamp(value, 0.0f, 1.0f)}}, edit_group());
                item_note(help);
            };
            worn("Rinsed by rain", "rinsed", g.rinsed, "How much rain has washed dust and smudges off windows in the open. Fades over dry days.");
            worn("Spots left by rain", "spotted", g.spotted, "Dried drops left on glass after rain. Rain washes them off again.");
            worn("Frost on glass", "frost", g.frost, "Frost on glass: grows on cold, damp, still nights and melts in the sun.");
            if (ImGui::Button("Run ahead 1 hour")) run("set_weather", {{"advance_seconds", 3600.0}});
            item_note("Lets this weather work on the ground and on glass for an hour, at once. Not undone by Undo: set the sliders back.");
            ImGui::SameLine();
            if (ImGui::Button("Run ahead 1 day")) run("set_weather", {{"advance_seconds", 86400.0}});
            item_note("Lets this weather work on the ground and on glass for a whole day, at once. Not undone by Undo: set the sliders back.");
        }
    }
    ImGui::PopItemWidth();
}

// Whether the places with a weather of their own are there. Each is a thing in the scene
// (weather_zone_things.h), picked and changed as any other.
void WeatherPanel::draw_zones() {
    ImGui::SeparatorText("Weather zones");
    const bool there = weather_zones_on(m_state);
    if (ImGui::RadioButton("Zones", there) && !there) run("use_weather_zones", {{"on", true}, {"over_seconds", 3.0}});
    ImGui::SetItemTooltip("Places can have a weather of their own, seen from afar and walked into.");
    beside(checkbox_width("Same weather everywhere"));
    if (ImGui::RadioButton("Same weather everywhere", !there) && there) run("use_weather_zones", {{"on", false}, {"over_seconds", 3.0}});
    ImGui::SetItemTooltip("The weather above is round you wherever you go. The zones are kept, but not shown.");
    const usize count = m_state.scene.weather_zones.size();
    ImGui::PushStyleColor(ImGuiCol_Text, look().text3);
    if (count == 0) {
        ImGui::TextWrapped("None yet: + Add > Zones > Weather zone makes one.");
    } else {
        ImGui::TextWrapped("%s: pick one in the Outliner, under Zones, to change it.",
                           count == 1 ? "1 zone" : (std::to_string(count) + " zones").c_str());
    }
    ImGui::PopStyleColor();
}

} // namespace giant::editor
