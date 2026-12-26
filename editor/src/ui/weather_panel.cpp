#include "weather_panel.h"

#include "../weather_state.h"
#include "../game_saves.h"
#include "icons.h"
#include "look.h"

#include "giant/core/log.h"
#include "giant/world/weather.h"
#include "giant/world/weather_zone.h"

#include <imgui.h>

#include <algorithm>
#include <cctype>
#include <optional>
#include <string>
#include <vector>

namespace giant::editor {

namespace {

// (A preset without a line here shows its name alone.)
const char* preset_icon(std::string_view name) {
    struct Named {
        std::string_view name;
        const char* icon;
    };
    static constexpr Named k_icons[] = {
        {"clear", icons::sun},         {"fair", icons::sun},   {"cloudy", icons::cloud},    {"overcast", icons::cloud},
        {"rain", icons::droplet},      {"storm", icons::zap},  {"thunderheads", icons::zap}, {"snow", icons::snowflake},
        {"blizzard", icons::snowflake}, {"fog", icons::cloud}, {"arctic", icons::snowflake}, {"sandstorm", icons::wind},
    };
    for (const Named& n : k_icons) {
        if (n.name == name) return n.icon;
    }
    return "";
}

// A slider's width that leaves room for the longest label beside it.
float slider_width() {
    const float room = ImGui::GetContentRegionAvail().x;
    return std::max(room - ImGui::CalcTextSize("Cloud thickness").x - ImGui::GetStyle().ItemInnerSpacing.x, room * 0.3f);
}

// The next button, checkbox or radio button (`label`) goes beside the last item where there is room, else under it.
void beside(const char* label) {
    const ImGuiStyle& style = ImGui::GetStyle();
    const float wide = ImGui::GetFrameHeight() + style.ItemInnerSpacing.x + ImGui::CalcTextSize(label).x; // (the widest of the three)
    const float end = ImGui::GetItemRectMax().x + style.ItemSpacing.x + std::max(wide, ImGui::CalcTextSize(label).x + 2.0f * style.FramePadding.x);
    if (end <= ImGui::GetCursorScreenPos().x + ImGui::GetContentRegionAvail().x) ImGui::SameLine();
}

} // namespace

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
    // (Without a weather there is nothing to stand in, but those kept can be seen and taken away.)
    if (m_state.scene.weather || !m_state.scene.weather_zones.empty()) draw_zones();
}

// A button for each preset, as many beside each other as fit. It blends in over a few seconds.
void WeatherPanel::draw_presets() {
    const float gap = ImGui::GetStyle().ItemSpacing.x;
    const float room = ImGui::GetContentRegionAvail().x;
    float widest = 0.0f;
    std::vector<std::string> labels;
    for (const std::string_view name : world::weather_preset_names()) {
        std::string shown(name);
        shown[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(shown[0])));
        std::string label = std::string(preset_icon(name)) + "  " + shown + "###" + std::string(name);
        widest = std::max(widest, ImGui::CalcTextSize(label.c_str(), nullptr, true).x);
        labels.push_back(std::move(label));
    }
    widest += 2.0f * ImGui::GetStyle().FramePadding.x;
    const int across = std::max(static_cast<int>((room + gap) / (widest + gap)), 1);
    const float width = std::max((room - gap * static_cast<float>(across - 1)) / static_cast<float>(across), 1.0f);
    const auto names = world::weather_preset_names();
    for (usize i = 0; i < labels.size(); ++i) {
        if (static_cast<int>(i) % across != 0) ImGui::SameLine();
        if (ImGui::Button(labels[i].c_str(), ImVec2(width, 0.0f))) {
            run("set_weather", {{"preset", std::string(names[i])}, {"over_seconds", 5.0}});
        }
        item_note("Blends in over 5 seconds (at once where there was no weather). The sliders below then change it further.");
    }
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
    ImGui::PushItemWidth(slider_width());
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
        slider("Ground level", "ground_level", w.ground_level, -10000.0f, 10000.0f, "The land's own height: clouds, storms, fog and dust are measured from it.", "%.0f m");
    }
    if (ImGui::CollapsingHeader("Rain and snow", ImGuiTreeNodeFlags_DefaultOpen)) {
        slider("Rain / snow", "precipitation", w.precipitation, 0.0f, 1.0f, "How hard it falls: rain, or snow below freezing.");
        slider("Temperature", "temperature", w.temperature, -50.0f, 50.0f, "Rain above 2, sleet about 0, snow below. Water freezes in the cold too, the sea later than ponds.", "%.0f C");
        if (bool deep = w.extreme_cold > 0.5f; ImGui::Checkbox("Extreme cold", &deep)) set("extreme_cold", deep ? 1.0f : 0.0f);
        item_note("Arctic cold: the sea smokes and freezes.");
    }
    if (ImGui::CollapsingHeader("Storms###storms_group")) {
        slider("Storms", "storms", w.storms, 0.0f, 1.0f, "Thunderstorms that drift by, each with its own rain and lightning.");
        slider("Changes", "changes", w.changes, 0.0f, 1.0f, "Lets the weather wander by itself, from fair to stormy and back.");
    }
    if (ImGui::CollapsingHeader("Ground now")) {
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
        }
    }
    ImGui::PopItemWidth();
}

// Places with a weather of their own, each folded away until opened.
void WeatherPanel::draw_zones() {
    ImGui::SeparatorText("Weather zones");
    const std::vector<world::WeatherZone>& zones = m_state.scene.weather_zones;
    const bool there = m_state.saves != nullptr ? m_state.saves->weather_zones_on(m_state.scene) : !m_state.scene.weather_everywhere;
    if (ImGui::RadioButton("Zones", there) && !there) run("use_weather_zones", {{"on", true}, {"over_seconds", 3.0}});
    ImGui::SetItemTooltip("Places can have a weather of their own, seen from afar and walked into.");
    beside("Same weather everywhere");
    if (ImGui::RadioButton("Same weather everywhere", !there) && there) run("use_weather_zones", {{"on", false}, {"over_seconds", 3.0}});
    ImGui::SetItemTooltip("The weather above is round you wherever you go. The zones below are kept, but not shown.");
    ImGui::BeginDisabled(!there || zones.size() >= world::k_max_weather_zones);
    ImGui::SetNextItemWidth(slider_width());
    if (ImGui::BeginCombo("Add here", "choose...")) {
        for (const std::string_view preset : world::weather_preset_names()) {
            if (!ImGui::Selectable(std::string(preset).c_str())) continue;
            // (Named after its weather, numbered from the second.)
            std::string name(preset);
            for (usize n = 2; std::any_of(zones.begin(), zones.end(), [&](const world::WeatherZone& z) { return z.name == name; }); ++n) {
                name = std::string(preset) + " " + std::to_string(n);
            }
            run("set_weather_zone", {{"name", name}, {"preset", std::string(preset)}, {"over_seconds", 5.0}});
        }
        ImGui::EndCombo();
    }
    ImGui::EndDisabled();
    ImGui::SetItemTooltip("A place round the view with this weather, inside the scene's own.");
    std::string remove;
    for (usize i = 0; i < zones.size(); ++i) {
        const world::WeatherZone z = zones[i]; // (a copy: a command below may change the list)
        float here = 0.0f;
        if (m_state.weather != nullptr) {
            for (const WeatherState::Zone& shown : m_state.weather->zones()) {
                if (shown.zone.name == z.name) here = shown.here;
            }
        }
        ImGui::PushID(static_cast<int>(i));
        const std::string title = z.name + (here > 0.0f ? "  (you are in it)" : "") + "###zone";
        if (ImGui::TreeNode(title.c_str())) {
            ImGui::PushItemWidth(slider_width());
            const auto set = [&](const char* field, ai::Json value) {
                ai::Json args{{"name", z.name}, {field, std::move(value)}};
                // (A change under way goes on over what is left of it, as the scene's weather's does.)
                if (const double left = m_state.weather != nullptr ? m_state.weather->zone_remaining(z.name) : 0.0; left > 0.0) {
                    args["over_seconds"] = left;
                }
                run("set_weather_zone", args, edit_group());
            };
            const auto slider = [&](const char* label, const char* field, float value, float lo, float hi, const char* format = "%.2f",
                                    ImGuiSliderFlags flags = 0) {
                if (ImGui::SliderFloat(label, &value, lo, hi, format, flags)) set(field, std::clamp(value, lo, hi));
            };
            bool on = z.enabled;
            if (ImGui::Checkbox("On", &on)) set("enabled", on);
            beside("Move here");
            if (ImGui::Button("Move here")) {
                run("set_weather_zone", {{"name", z.name}, {"x", m_state.camera.position.x}, {"z", m_state.camera.position.z}});
            }
            beside("Remove");
            if (ImGui::Button("Remove")) remove = z.name;
            slider("Radius", "radius", z.radius, world::k_least_zone_radius, world::k_most_zone_radius, "%.0f m", ImGuiSliderFlags_Logarithmic);
            slider("Edge", "edge", z.edge, 1.0f, z.radius, "%.0f m", ImGuiSliderFlags_Logarithmic);
            slider("Strength", "strength", z.strength, 0.0f, 1.0f);
            const world::LocalWeather& w = z.weather;
            slider("Cloud cover", "cloud_cover", w.cloud_cover, 0.0f, 1.0f);
            slider("Cloud density", "cloud_density", w.cloud_density, 0.0f, 1.0f);
            slider("Wind direction", "wind_direction_degrees", w.wind_direction_degrees, -360.0f, 360.0f, "%.0f deg");
            slider("Wind speed", "wind_speed", w.wind_speed, 0.0f, 200.0f, "%.1f m/s", ImGuiSliderFlags_Logarithmic);
            slider("Fog", "fog_density", w.fog_density, 0.0f, 1.0f);
            slider("Fog height", "fog_height", w.fog_height, 1.0f, 10000.0f, "%.0f m", ImGuiSliderFlags_Logarithmic);
            slider("Haze", "haze", w.haze, 0.0f, 10.0f);
            slider("Dust", "dust", w.dust, 0.0f, 1.0f);
            slider("Rain / snow", "precipitation", w.precipitation, 0.0f, 1.0f);
            slider("Temperature", "temperature", w.temperature, -50.0f, 50.0f, "%.0f C");
            slider("Ground wet", "wetness", w.wetness, 0.0f, 1.0f);
            slider("Snow lying", "snow_cover", w.snow_cover, 0.0f, 1.0f);
            slider("Ice", "ice", w.ice, 0.0f, 1.0f);
            ImGui::PopItemWidth();
            ImGui::TreePop();
        }
        ImGui::PopID();
    }
    if (!remove.empty()) run("remove_weather_zone", {{"name", remove}});
}

} // namespace giant::editor
