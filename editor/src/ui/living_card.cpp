#include "living_card.h"

#include "icons.h"
#include "look.h"
#include "viewport_pen.h"

#include "../building_commands.h"
#include "../living_building.h"
#include "../play_state.h"

#include "giant/core/assert.h"

#include <imgui.h>

#include <algorithm>
#include <array>
#include <cstring>
#include <memory>

namespace giant::editor {

using ai::Json;

void add_living_building_card(ai::CommandRegistry& commands, EditorState& state) {
    EditorState* s = &state;
    struct Naming {
        u64 building = 0;
        std::array<char, world::k_max_name_bytes + 1> text{};
        bool editing = false;
    };
    const auto naming = std::make_shared<Naming>();
    const bool added = state.details_cards.add(
        {.title = "Living building",
         .icon = icons::house,
         .about = "A building that keeps its shape and look: change either and its pieces follow, here or with its squares in the viewport.",
         .settings = {"Building name", "Building set", "Storeys", "Roof", "Pitch", "Overhang", "Roof edges", "Separate tiles", "Sag", "Grab", "Push and pull", "Smooth", "Brush off", "Brush size", "Brush strength", "Clear sculpting", "Floors", "Windows", "Front door", "Stairs between storeys", "Turn",
                      "New variation", "Copy look", "Paste look", "This piece alone", "Forget changes by hand", "Let go"},
         .order = 40,
         .shows = [s](const world::Entity& e) { return building_of(s->scene, e) != nullptr; },
         .draw = [s, &commands, naming](const world::Entity& e, DetailsEdit& edit) {
             const world::Building* of = building_of(s->scene, e);
             if (of == nullptr) return;
             // (A command below may change either while the card is drawn.)
             const world::Building b = *of;
             const world::EntityId picked = e.id;
             const bool waits = building_waits(*s, b.name);
             if (waits) ImGui::TextDisabled("Loading its pieces...");
             ImGui::BeginDisabled(waits);
             const auto run = [&](const char* command, Json args) {
                 if (s->play != nullptr && s->play->playing()) edit.run(command, std::move(args));
                 else build_next_frame(commands, *s, command, std::move(args));
             };
             const auto set = [&](const char* what, Json value) { run("set_building", {{"building", b.name}, {what, std::move(value)}}); };
             if (naming->building != b.id || !naming->editing) {
                 naming->building = b.id;
                 const usize n = std::min(b.name.size(), naming->text.size() - 1);
                 std::memcpy(naming->text.data(), b.name.data(), n);
                 naming->text[n] = '\0';
             }
             ImGui::InputText("Building name", naming->text.data(), naming->text.size());
             naming->editing = ImGui::IsItemActive();
             if (ImGui::IsItemDeactivatedAfterEdit() && naming->text[0] != '\0' && b.name != naming->text.data()) set("name", std::string(naming->text.data()));
             item_help("Building name", "What commands and the coordinator call it.");
             if (ImGui::BeginCombo("Building set", b.look.set.c_str())) {
                 for (const world::BuildingSet& other : s->scene.building_sets) {
                     if (ImGui::Selectable(other.name.c_str(), other.name == b.look.set) && other.name != b.look.set) set("set", other.name);
                 }
                 ImGui::EndCombo();
             }
             item_help("Building set", "The modular pieces it is built from: another set dresses the same shape in other pieces.");
             int storeys = static_cast<int>(b.storeys);
             if (held_edit("Storeys", storeys, [](int& v) { ImGui::SliderInt("Storeys", &v, 1, 20, "%d", ImGuiSliderFlags_None); }) && storeys >= 1) {
                 set("storeys", std::min(storeys, static_cast<int>(world::k_max_building_storeys)));
             }
             item_help("Storeys", "How many floors (or drag the square on its top).");
             if (ImGui::BeginCombo("Roof", b.look.roof.c_str())) {
                 for (const char* roof : {"auto", "gable", "hip", "flat", "none"}) {
                     if (ImGui::Selectable(roof, b.look.roof == roof) && b.look.roof != roof) set("roof", roof);
                 }
                 ImGui::EndCombo();
             }
             item_help("Roof", "Its roof's shape (auto: a gable on a rectangle, else flat).");
             if ((b.look.roof == "gable" || b.look.roof == "hip") && !gable_fits(building_outline(b))) ImGui::TextDisabled("Flat on this shape: a %s needs four square corners.", b.look.roof.c_str());
             float pitch = b.look.pitch, overhang = b.look.overhang;
             if (held_edit("Pitch", pitch, [](float& v) { ImGui::SliderFloat("Pitch", &v, 5.0f, 75.0f, "%.0f degrees", ImGuiSliderFlags_AlwaysClamp); })) set("pitch", pitch);
             item_help("Pitch", "How steep a gable or hip roof is.");
             if (held_edit("Overhang", overhang, [](float& v) { ImGui::SliderFloat("Overhang", &v, 0.0f, 2.0f, "%.2f m", ImGuiSliderFlags_AlwaysClamp); })) set("overhang", overhang);
             item_help("Overhang", "How far the roof reaches past the walls.");
             const auto tick = [&](const char* label, const char* what, bool value, const char* about) {
                 if (ImGui::Checkbox(label, &value)) set(what, value);
                 item_help(label, about);
             };
             tick("Roof edges", "roof_edges", b.look.roof_edges, "The set's trim or gutter along the roof.");
             if (const bool slopes = (b.look.roof == "gable" || b.look.roof == "hip" || b.look.roof == "auto") && gable_fits(building_outline(b)); slopes) {
                 tick("Separate tiles", "roof_tiles", b.look.roof_tiles, "Its slopes covered with tiles laid in rows, when the set has a tile piece or is a grey box. They are laid again whenever its shape changes, and break off in handfuls.");
                 float sag = b.look.sag;
                 if (held_edit("Sag", sag, [](float& v) { ImGui::SliderFloat("Sag", &v, 0.0f, 1.5f, "%.2f m", ImGuiSliderFlags_AlwaysClamp); })) set("sag", sag);
                 item_help("Sag", "How far the ridge hangs in its middle, as an old roof's does. The tiles, the boards and the gables go with it.");
                 const RoofBrushSettings& brush = s->roof_brush;
                 const auto take = [&](const char* label, RoofBrushSettings::Kind kind, const char* name, const char* about) {
                     const bool on = brush.kind == kind;
                     if (on) ImGui::PushStyleColor(ImGuiCol_Button, ImGui::GetStyleColorVec4(ImGuiCol_ButtonActive));
                     if (ImGui::Button(label)) edit.run("set_roof_brush", {{"brush", on ? "none" : name}});
                     if (on) ImGui::PopStyleColor();
                     item_help(label, about);
                 };
                 take("Grab", RoofBrushSettings::Kind::grab, "grab", "Then drag the roof in the viewport: an eave's corner up, the middle down. Esc puts the brush away.");
                 ImGui::SameLine();
                 take("Push and pull", RoofBrushSettings::Kind::raise, "raise", "Hold on the roof in the viewport to push it up, with Ctrl to pull it down.");
                 ImGui::SameLine();
                 take("Smooth", RoofBrushSettings::Kind::smooth, "smooth", "Hold on the roof in the viewport to even it out.");
                 if (brush.kind != RoofBrushSettings::Kind::none) {
                     ImGui::SameLine();
                     if (ImGui::Button("Brush off")) edit.run("set_roof_brush", {{"brush", "none"}});
                     item_help("Brush off", "The mouse picks and drags the building again.", "Esc");
                     float radius = brush.radius, strength = brush.strength;
                     if (ImGui::SliderFloat("Brush size", &radius, 0.5f, 15.0f, "%.1f m", ImGuiSliderFlags_AlwaysClamp)) edit.run("set_roof_brush", {{"radius", radius}});
                     item_help("Brush size", "How far round the pointer the roof goes with it.");
                     if (brush.kind != RoofBrushSettings::Kind::grab) {
                         if (ImGui::SliderFloat("Brush strength", &strength, 0.05f, 1.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp)) edit.run("set_roof_brush", {{"strength", strength}});
                         item_help("Brush strength", "How fast it works while it is held.");
                     }
                 }
                 if (!b.roof_shape.empty()) {
                     if (ImGui::Button("Clear sculpting")) set("roof_shape", Json::array());
                     item_help("Clear sculpting", "The roof straight again, but for its sag.");
                 }
             }
             tick("Floors", "floors", b.look.floors, "A floor on every storey.");
             int windows = static_cast<int>(b.look.windows);
             if (held_edit("Windows", windows, [](int& v) { ImGui::SliderInt("Windows", &v, 0, 16, v == 0 ? "none" : "every %d walls", ImGuiSliderFlags_AlwaysClamp); })) set("windows", windows);
             item_help("Windows", "How often a wall is a window.");
             tick("Front door", "door", b.look.door, "A door in its longest side.");
             tick("Stairs between storeys", "stairs", b.look.stairs, "Stairs, and the holes they come through.");
             float yaw = b.yaw;
             if (held_edit("Turn", yaw, [](float& v) { ImGui::SliderFloat("Turn", &v, -180.0f, 180.0f, "%.0f degrees", ImGuiSliderFlags_AlwaysClamp); })) set("yaw", yaw);
             item_help("Turn", "Turns the whole building.");
             if (ImGui::Button("New variation")) set("seed", other_building_seed(b.seed));
             item_help("New variation", "Another mix of the set's variants in the same shape.", "V");
             ImGui::SameLine();
             if (ImGui::Button("Copy look")) s->building_look = b.look;
             item_help("Copy look", "Takes this building's set, roof, windows and the rest along, to paste on another.");
             ImGui::SameLine();
             ImGui::BeginDisabled(!s->building_look || *s->building_look == b.look);
             if (ImGui::Button("Paste look") && s->building_look) {
                 const world::BuildingLook& l = *s->building_look;
                 run("set_building", {{"building", b.name}, {"set", l.set}, {"roof", l.roof}, {"pitch", l.pitch}, {"overhang", l.overhang}, {"roof_edges", l.roof_edges},
                                      {"floors", l.floors}, {"windows", l.windows}, {"door", l.door}, {"stairs", l.stairs}, {"roof_tiles", l.roof_tiles}, {"sag", l.sag}});
             }
             ImGui::EndDisabled();
             item_help("Paste look", "Gives it the look copied from another; its shape stays.");
             bool alone = s->building_part == picked;
             if (ImGui::Checkbox("This piece alone", &alone)) edit.run("pick_building_part", {{"alone", alone}});
             item_help("This piece alone", "Move, swap or delete only the picked piece (or double click it). What you change by hand stays when the building is made again.");
             if (ImGui::Button("Forget changes by hand")) run("set_building", {{"building", b.name}, {"forget", true}});
             item_help("Forget changes by hand", "Every piece back to what the building makes of itself, deleted ones too.");
             ImGui::SameLine();
             if (ImGui::Button("Let go")) edit.run("release_building", {{"building", b.name}});
             item_help("Let go", "Its pieces stay as plain placed pieces and no longer follow.");
             ImGui::EndDisabled();
         }});
    GIANT_ASSERT(added, "a Details card named Living building already");
}

} // namespace giant::editor
