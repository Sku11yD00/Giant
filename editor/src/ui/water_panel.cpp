// The Water panel: what goes for all water (moving water, the sea and its surf, waterfalls). One lake, river or sea has
// its settings on its Details cards (water_things.cpp).
#include "../physics_state.h"
#include "panels.h"

#include "../editor_commands.h"
#include "../water_falls.h"
#include "../water_rocks.h"
#include "../water_wake.h"
#include "look.h"

#include <imgui.h>

#include <algorithm>

namespace giant::editor {

void EditorPanels::draw_water() {
    if (m_state.scene.water.empty()) {
        hint("No water yet: + Add, Water puts down a lake, a river or the sea.");
    }
    ImGui::SeparatorText("Moving water");
    if (m_state.water_wake != nullptr) {
        // Live water: an edit moves the water to its new shape, then it bakes (set_live_water, settle_water).
        const WaterWake& wake = *m_state.water_wake;
        bool live = wake.settings().on && wake.settings().live_edits;
        if (ImGui::Checkbox("Live water (edits flow, then bake)", &live)) run("set_live_water", {{"on", live}}, 0);
        if (wake.editing()) {
            ImGui::SameLine();
            if (wake.ready_to_bake()) {
                ImGui::TextDisabled("baking");
            } else {
                // (Still for the water's own seconds, which run edit_speed times as fast.)
                hint("water moving (still %.1f s)",
                                    wake.still_for() / static_cast<double>(std::max(wake.settings().edit_speed, 1.0f)));
            }
        } else if (wake.bakes() > 0) {
            ImGui::SameLine();
            ImGui::TextDisabled("baked");
        }
        if (live) {
            float speed = wake.settings().edit_speed;
            ImGui::SetNextItemWidth(ImGui::GetFontSize() * 11.0f);
            if (ImGui::SliderFloat("Settle speed", &speed, 1.0f, 16.0f, "%.0fx")) {
                run("set_live_water", {{"edit_speed", speed}}, 0);
            }
            item_help("How many times real time an edit's water runs before it bakes");
        }
    }
    if (m_state.water_rocks != nullptr) {
        bool on = m_state.water_rocks->settings().on;
        if (ImGui::Checkbox("Flow round rocks", &on)) run("set_water_rocks", {{"on", on}}, 0);
        item_help("Flow round rocks", "Water parts round rocks and posts standing in it: bow wave, eddies, foam.");
        if (on) {
            const WaterRocks::Stats& r = m_state.water_rocks->stats();
            ImGui::SameLine();
            ImGui::TextDisabled("%u near (%u drawn)", r.found, r.given);
        }
    }
    // The sea's shape and the fine waves of all water (set_render_settings).
    ImGui::SeparatorText("Sea and surf");
    const render::RenderSettings& r = m_state.render_settings;
    const auto toggle = [this](const char* label, bool on, const char* field, const char* about) {
        if (ImGui::Checkbox(label, &on)) run("set_render_settings", {{field, on}}, 0);
        item_help(label, about);
    };
    toggle("Waves break on the shore", r.water_breakers, "water_breakers", "The sea's waves run in as breakers that curl over, fall and leave foam.");
    toggle("Waves feel the bottom", r.water_shoaling, "water_shoaling", "The swell rises, slows and dies away over shallows instead of running through the beach.");
    toggle("Short waves from the wind", r.water_chop, "water_chop", "Thousands of shorter waves over the sea's swell, higher and rougher in more wind.");
    toggle("Fine ripples on lakes and rivers", r.water_ripples, "water_ripples", "Real ripples sliding over still water and running down rivers.");
    toggle("Ripples and wakes of what moves", r.water_wakes, "water_wakes", "Rings round what falls in, and wakes behind whoever wades or swims and whatever floats by.");
    toggle("Foam from pictures of real foam", r.water_foam_pictures, "water_foam_pictures", "Foam is drawn through pictures of a sea's lace and a river's white water. Off: through a pattern worked out.");
    hint("Swell and wind come from the weather.");
    ImGui::SeparatorText("Under water");
    const auto slide = [this](const char* label, float now, const char* field, const char* about) {
        if (ImGui::SliderFloat(label, &now, 0.0f, 3.0f, "%.2f")) run("set_render_settings", {{field, std::clamp(now, 0.0f, 3.0f)}}, 0);
        item_help(label, about);
    };
    slide("Sun shafts", r.water_shafts, "water_shafts", "Beams of sunlight coming down through the water. 1 is as the eye sees them; 0 is none.");
    slide("Drifting specks", r.water_specks, "water_specks", "Silt and life hanging in the water, more in murky water. 0 is none.");
    slide("Waterline on the lens", r.water_line, "water_line", "With the view half under, the band of water that clings to the lens. 1 is as real; 0 is a hard edge.");
    if (m_state.physics != nullptr) {
        ImGui::SeparatorText("What comes out of the water");
        bool drips = m_state.physics->drips().on;
        if (ImGui::Checkbox("Drips and wet footprints", &drips)) run("set_wet_things", {{"drips", drips}}, 0);
        item_help("Drips and wet footprints", "Water runs off what was in it, and it leaves wet marks where it walks and stands.");
        if (drips) {
            constexpr const char* k_names[render::k_wet_soles] = {"Shoes", "Boots", "Bare feet"};
            constexpr const char* k_values[render::k_wet_soles] = {"shoe", "boot", "bare"};
            int sole = static_cast<int>(m_state.physics->drips().sole);
            if (ImGui::Combo("Footprints of", &sole, k_names, static_cast<int>(render::k_wet_soles))) run("set_wet_things", {{"footprints", k_values[sole]}}, 0);
            item_help("Footprints of", "What people's wet prints look like: a shoe's tread, a boot's, or bare toes.");
        }
        float dry = m_state.physics->wet().dry_seconds;
        if (ImGui::SliderFloat("Seconds to dry", &dry, 10.0f, 600.0f, "%.0f", ImGuiSliderFlags_Logarithmic)) {
            run("set_wet_things", {{"dry_seconds", std::clamp(dry, 1.0f, 3600.0f)}}, 0);
        }
        item_help("Seconds to dry", "How long people and things stay dark and shiny after they leave the water.");
    }
    if (m_state.water_falls != nullptr) {
        ImGui::SeparatorText("Waterfalls");
        const WaterFalls::Stats& f = m_state.water_falls->stats();
        bool on = m_state.water_falls->settings().on;
        if (ImGui::Checkbox("Mist and spray", &on)) run("set_water_falls", {{"on", on}}, 0);
        item_help("Mist and spray", "Made by themselves at the foot of every steep drop on a river: more for a higher, wider, faster fall. The spray of the sea's breakers too.");
        if (on) {
            float amount = m_state.water_falls->settings().amount;
            if (ImGui::SliderFloat("How much", &amount, 0.0f, 4.0f, "%.2f")) run("set_water_falls", {{"amount", std::clamp(amount, 0.0f, 4.0f)}}, 0);
            item_help("How much", "Times the mist and spray a fall that size gives (and, up to 1, a breaker).");
            hint("%u falls (%u near): mist %u, spray %u, %u cut", f.falls, f.near, f.mist, f.spray, f.cut);
        }
    }
}

} // namespace giant::editor
