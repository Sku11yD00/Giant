#include "light_sections.h"

#include "../editor_commands.h"
#include "icons.h"
#include "look.h"
#include "setting_tips.h"

#include <imgui.h>

#include <algorithm>

namespace giant::editor {

using ai::Json;

namespace {

void check(DetailsEdit& edit, const char* label, const char* field, bool now) {
    if (ImGui::Checkbox(label, &now)) edit.run("set_render_settings", {{field, now}});
}

void slider(DetailsEdit& edit, const char* label, const char* field, float now, float min, float max, const char* format) {
    if (ImGui::SliderFloat(label, &now, min, max, format)) edit.run("set_render_settings", {{field, std::clamp(now, min, max)}});
}

void bounce_light(const render::RenderSettings& r, DetailsEdit& edit) {
    ImGui::BeginDisabled(!r.voxel_world);
    check(edit, "Global illumination", "gi", r.gi);
    ImGui::BeginDisabled(!r.gi);
    check(edit, "Characters in the bounce light", "gi_characters", r.gi_characters);
    ImGui::EndDisabled();
    ImGui::EndDisabled();
    if (!r.voxel_world) hint("Needs the voxel world (Engine panel).");
    ImGui::BeginDisabled(!r.ambient_occlusion);
    check(edit, "Near bounce", "near_light", r.near_light);
    ImGui::BeginDisabled(!r.near_light);
    slider(edit, "Near bounce strength", "near_light_strength", r.near_light_strength, 0.0f, 4.0f, "%.2f");
    ImGui::EndDisabled();
    ImGui::EndDisabled();
    if (!r.ambient_occlusion) hint("Near bounce needs ambient occlusion (Shadows).");
}

void glowing(const render::RenderSettings& r, DetailsEdit& edit) {
    ImGui::BeginDisabled(!r.voxel_world || !r.gi);
    check(edit, "Glowing things light up", "glow_light", r.glow_light);
    ImGui::EndDisabled();
    if (!r.voxel_world || !r.gi) hint("Needs the bounce light (above).");
}

void shadows(const render::RenderSettings& r, DetailsEdit& edit) {
    ImGui::BeginDisabled(!r.gpu_culling);
    check(edit, "Sun shadows", "shadows", r.shadows);
    ImGui::EndDisabled();
    slider(edit, "Shadow softness", "shadow_softness", r.shadow_softness, 0.0f, 4.0f, "%.2f");
    check(edit, "Contact shadows", "contact_shadows", r.contact_shadows);
    check(edit, "Ambient occlusion", "ambient_occlusion", r.ambient_occlusion);
}

void light_shafts(const render::RenderSettings& r, DetailsEdit& edit) {
    check(edit, "Light shafts and lamps in fog", "air_light", r.air_light);
    ImGui::BeginDisabled(!r.air_light);
    slider(edit, "Shafts reach", "air_light_distance", r.air_light_distance, 50.0f, 2000.0f, "%.0f m");
    item_help("How far from the camera shafts and lamps in fog are worked out. Shorter: finer near the camera.");
    float dust = r.air_dust * 10000.0f;
    if (ImGui::SliderFloat("Dust in the air", &dust, 0.0f, 100.0f, "%.1f")) {
        edit.run("set_render_settings", {{"air_dust", std::clamp(dust, 0.0f, 100.0f) / 10000.0f}});
    }
    item_help("Shows shafts and the lamps' glow on a clear day too. 0: only fog does. 1 is a clear day.");
    ImGui::EndDisabled();
}

} // namespace

void add_light_sections(EditorState& state) {
    const auto add = [&state](PanelSection s, void (*draw)(const render::RenderSettings&, DetailsEdit&)) {
        s.draw = [&state, draw](DetailsEdit& edit) { draw(state.render_settings, edit); };
        (void)state.sections.add("Lighting", std::move(s));
    };
    add({.title = "Bounce light", .icon = icons::sparkles, .about = "Light that comes back off walls, ground and characters and lights what is round them.",
         .settings = {"Global illumination", "Characters in the bounce light", "Near bounce", "Near bounce strength"}, .order = 200},
        bounce_light);
    add({.title = "Glowing things", .icon = icons::lightbulb, .about = "Screens, signs, lava: what glows lights what is round it, with no lamp to place. Each thing's own word is on its Glow.",
         .settings = {"Glowing things light up"}, .order = 205},
        glowing);
    add({.title = "Shadows", .icon = icons::sun, .about = "The sun's shadows and how soft they are, and the darker creases where things meet.",
         .settings = {"Sun shadows", "Shadow softness", "Contact shadows", "Ambient occlusion"}, .order = 210},
        shadows);
    add({.title = "Light shafts", .icon = icons::lightbulb, .about = "The sun cuts shafts through fog and dust where shadows fall, and lamps light the fog round them. Needs a weather.",
         .settings = {"Light shafts and lamps in fog", "Shafts reach", "Dust in the air"}, .order = 220},
        light_shafts);
}

} // namespace giant::editor
