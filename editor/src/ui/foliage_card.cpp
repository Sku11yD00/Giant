#include "foliage_card.h"

#include "../mesh_library.h"
#include "cards.h"
#include "icons.h"
#include "look.h"

#include <imgui.h>

#include <memory>

namespace giant::editor {

void add_foliage_card(EditorState& state) {
    // The thing it was last drawn on: it stays there when its last setting is dragged to 0.
    const auto shown = std::make_shared<world::EntityId>(0);
    state.details_cards.add(
        {.title = "Foliage",
         .icon = icons::trees,
         .about = "How a plant bends and shakes in the wind, how its crown is lit, and whether it turns in autumn.",
         .settings = {"Bends in wind", "Leaves shake", "Soft crown", "In autumn"},
         .order = 200,
         .shows =
             [&state, shown](const world::Entity& e) {
                 if (e.id != 0 && e.id == *shown && e.id == state.selected) return true;
                 const world::Material& m = e.material;
                 if (m.sway > 0.0f || m.flutter > 0.0f || m.canopy > 0.0f || m.season != world::SeasonTurn::automatic || m.surface == world::Surface::foliage) return true;
                 if (e.shape != world::Shape::mesh) return false;
                 if (m.alpha_cutoff > 0.0f) return true;
                 // (A person's hair and lashes are cut out too.)
                 const MeshLibrary::Mesh* const mesh = state.meshes != nullptr ? state.meshes->find(e.mesh) : nullptr;
                 if (mesh == nullptr || mesh->skinned != nullptr) return false;
                 for (const MeshLibrary::Part& part : mesh->parts) {
                     if (part.cut_out || (part.material && part.material->surface == world::Surface::foliage)) return true;
                 }
                 return false;
             },
         .draw =
             [shown](const world::Entity& e, DetailsEdit& edit) {
                 *shown = e.id;
                 const auto slider = [&](const char* label, const char* field, float value, float most, const char* about) {
                     if (Cards::reset_dot(value > 0.0f, label)) edit.set(field, 0.0);
                     if (ImGui::SliderFloat(label, &value, 0.0f, most, "%.2f", ImGuiSliderFlags_AlwaysClamp)) edit.set(field, value);
                     item_help(label, about);
                 };
                 slider("Bends in wind", "sway", e.material.sway, 4.0f,
                        "How far the wind bends it from its foot: 1 a tree, 2 to 3 bushes and grass, 0 still.");
                 slider("Leaves shake", "flutter", e.material.flutter, 4.0f, "How much its tips shake in the wind.");
                 slider("Soft crown", "canopy", e.material.canopy, 1.0f,
                        "Lights a leafy crown as one rounded mass instead of many flat leaves.");
                 int season = static_cast<int>(e.material.season);
                 if (Cards::reset_dot(season != 0, "In autumn")) edit.set("season", "automatic");
                 if (ImGui::Combo("In autumn", &season, k_season_names, IM_ARRAYSIZE(k_season_names))) {
                     edit.set("season", world::to_string(static_cast<world::SeasonTurn>(season)));
                 }
                 item_help("In autumn", k_season_help);
             }});
}

} // namespace giant::editor
