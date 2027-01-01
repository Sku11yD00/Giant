#include "grime_card.h"

#include "editor_commands.h"
#include "mesh_library.h"
#include "ui/cards.h"
#include "ui/icons.h"
#include "ui/look.h"
#include "ui/setting_tips.h" // (its Checkbox: a box with a border, seen when off)

#include <imgui.h>

#include <optional>
#include <string>
#include <string_view>
#include <utility>

namespace giant::editor {

namespace {

// One value: the automatic one dimmed until it is chosen; null puts it back (apply_grime).
void value(const SetGrime& set, std::string_view label, const char* field, float automatic, std::optional<float> chosen,
           float min, float max, const char* format, std::string_view about) {
    const AutoEdit<float> v = Cards::auto_float(label, automatic, chosen, min, max, format, about);
    if (!v.changed) return;
    set({{field, v.value ? ai::Json(*v.value) : ai::Json(nullptr)}});
}

// Cloth, ropes and skinned files.
bool bends_out_of_shape(const EditorState& state, world::Shape shape, const std::string& mesh) {
    if (world::hangs(shape)) return true;
    const MeshLibrary::Mesh* file = shape == world::Shape::mesh && state.meshes != nullptr ? state.meshes->find(mesh) : nullptr;
    return file != nullptr && file->skinned != nullptr;
}

} // namespace

bool takes_grime(world::Shape shape, const world::Material& m) {
    return shape != world::Shape::kit && shape != world::Shape::decal && !m.skin && !m.eye && !m.hair_cards;
}

void abandoned_row(const world::Material& material, const SetGrime& set) {
    value(set, "Abandoned", "abandoned", 0.0f, material.grime.abandoned, 0.0f, 1.0f, "%.2f",
          "How long it has stood empty: dust on floors and ledges, stained and dirty inside walls, earth in from doorways, "
          "grimy glass. 0: kept clean indoors.");
}

void grime_rows(const world::Material& material, GrimeRows rows, const SetGrime& set) {
    const world::Grime given = material.grime; // (a copy: `set` may change the material)
    world::Material plain = material;
    plain.grime = {};
    plain.grime.abandoned = given.abandoned; // (the longer empty the dustier its glass)
    const world::GrimeValues automatic = world::grime_of(plain);
    if (material.glass) { // (its own wear alone, on whatever shape)
        value(set, "Smudges", "smudges", automatic.smudges, given.smudges, 0.0f, 1.0f, "%.2f",
              "Greasy wipes and smears that haze its reflections and a little of what shows through.");
        value(set, "Fingerprints", "prints", automatic.prints, given.prints, 0.0f, 1.0f, "%.2f",
              "Fingerprints: ridged up close, a faint haze further off. Many more on what is held (cups, bottles) "
              "than on windows.");
        value(set, "Dust", "dust", automatic.dust, given.dust, 0.0f, 1.0f, "%.2f",
              "A pale dry film, heaviest on faces turned up, dimming what shows through.");
        value(set, "Water spots", "spots", automatic.spots, given.spots, 0.0f, 1.0f, "%.2f",
              "Dried water drops: chalky rings a few millimetres across.");
        abandoned_row(material, set);
        return;
    }
    value(set, "Brightness spread", "copy_tone", automatic.copy_tone, given.copy_tone, 0.0f, 1.0f, "%.2f",
          "How much copies of the same thing differ in brightness.");
    if (rows == GrimeRows::brightness) return;
    value(set, "Blotches", "noise", automatic.noise, given.noise, 0.0f, 1.0f, "%.2f",
          "Large soft patches of dirt, running on from one piece to the next (what can move carries its own).");
    value(set, "Blotch size", "noise_size", automatic.noise_size, given.noise_size, world::k_grime_noise_size_min,
          world::k_grime_noise_size_max, "%.2f m", "How large the patches are.");
    if (rows == GrimeRows::blotches) return;
    value(set, "Ground dirt", "ground", automatic.ground, given.ground, 0.0f, 1.0f, "%.2f",
          "Dirt splashed up its sides from the terrain. None under a roof.");
    value(set, "Ground dirt height", "ground_height", automatic.ground_height, given.ground_height,
          world::k_grime_ground_height_min, world::k_grime_ground_height_max, "%.2f m", "How far up the dirt reaches.");
    value(set, "Ground creep", "seam", automatic.seam, given.seam, 0.0f, world::k_grime_seam_max, "%.2f m",
          "How far up its foot the ground reaches: soil against it, earth splashed in specks above, ending at this height. "
          "Under snow a drift banks against it instead, higher in deep snow. "
          "Less on small things, none on what stands on a road, none under a roof.");
    value(set, "Rain streaks", "streaks", automatic.streaks, given.streaks, 0.0f, 1.0f, "%.2f",
          "Dark runs that rainwater leaves down outside walls, strongest under their tops. None indoors.");
    value(set, "Algae", "algae", automatic.algae, given.algae, 0.0f, 1.0f, "%.2f",
          "Green patches at the damp foot of outside walls, more on the sides turned north. None indoors.");
    abandoned_row(material, set);
}

void kit_grime_line() {
    ImGui::PushTextWrapPos(0.0f);
    ImGui::TextDisabled("Each piece keeps the grime of the thing it was made from. To change it, make the kit again from things with "
                        "the grime you want.");
    ImGui::PopTextWrapPos();
}

void add_grime_card(EditorState& state) {
    DetailsCardSpec card;
    card.title = "Grime";
    card.icon = icons::layers;
    card.about = "Dirt and wear laid over its look, worked out from its surface (brick, wood, metal...).";
    card.settings = {"Brightness spread", "Blotches", "Blotch size", "Ground dirt", "Ground dirt height", "Ground creep",
                     "Rain streaks", "Algae", "Abandoned", "Smudges", "Fingerprints", "Dust", "Water spots"};
    card.order = 300;
    // (A decal has a look of its own; skin, eyes and hair take no grime, glass its own wear: grime_of. A kit says where its pieces' is.)
    card.shows = [](const world::Entity& e) { return e.shape == world::Shape::kit || takes_grime(e.shape, e.material); };
    card.draw = [&state](const world::Entity& e, DetailsEdit& edit) {
        if (e.shape == world::Shape::kit) {
            // (All its pieces', but those with a value of their own.)
            abandoned_row(e.material, [&edit](ai::Json values) { edit.set("grime", std::move(values)); });
            if (ImGui::Button("Whole building")) {
                edit.run("set_building_abandoned", {{"id", e.id}, {"abandoned", e.material.grime.abandoned ? ai::Json(*e.material.grime.abandoned) : ai::Json(nullptr)}});
            }
            item_help("Whole building", "Gives every building piece that touches it, and every one that touches those, the same Abandoned as this one. "
                                        "Houses built wall to wall count as one building.");
            kit_grime_line();
            return;
        }
        // As scene_render draws it (emit, entity_blotches): what bends takes only its copy's brightness,
        // what can move no dirt from ground it may leave.
        const bool stays = e.body != world::BodyKind::dynamic && !e.swing.on;
        const GrimeRows rows = bends_out_of_shape(state, e.shape, e.mesh) ? GrimeRows::brightness
                               : stays                                    ? GrimeRows::all
                                                                          : GrimeRows::blotches;
        grime_rows(e.material, rows, [&edit](ai::Json values) { edit.set("grime", std::move(values)); });
    };
    state.details_cards.add(std::move(card));

    // The whole view's switch, on the Picture panel.
    PanelSection whole;
    whole.title = "Grime";
    whole.icon = icons::layers;
    whole.about = "Dirt and wear laid over everything in the view. Each thing's own is on its Details.";
    whole.settings = {"Show grime"};
    whole.order = 300;
    whole.draw = [&state](DetailsEdit& edit) {
        bool on = state.render_settings.grime;
        if (Cards::reset_dot(!on, "Show grime", "Grime is off. Click the dot to show it again.")) edit.run("set_render_settings", {{"grime", true}});
        if (ImGui::Checkbox("Show grime", &on)) edit.run("set_render_settings", {{"grime", on}});
        item_help("Show grime", "Brightness spread, blotches, ground dirt, ground creep, rain streaks and algae. Off shows every surface clean, "
                                "to compare, and saves a little graphics time. Each thing keeps its values.");
    };
    state.sections.add("Picture", std::move(whole));
}

} // namespace giant::editor
