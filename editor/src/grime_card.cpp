#include "grime_card.h"

#include "editor_commands.h"
#include "mesh_library.h"
#include "ui/cards.h"
#include "ui/icons.h"

#include <optional>
#include <string_view>

namespace giant::editor {

namespace {

// One value: the automatic one dimmed until it is chosen; null puts it back (set_entity's grime).
void value(DetailsEdit& edit, std::string_view label, const char* field, float automatic, std::optional<float> chosen,
           float min, float max, const char* format, std::string_view about) {
    const AutoEdit<float> v = Cards::auto_float(label, automatic, chosen, min, max, format, about);
    if (!v.changed) return;
    edit.set("grime", {{field, v.value ? ai::Json(*v.value) : ai::Json(nullptr)}});
}

// What of it a thing takes, as scene_render draws it (emit, entity_blotches): what bends out of shape
// only its copy's brightness, what can move no dirt from ground it may leave.
bool bends(const EditorState& state, const world::Entity& e) {
    if (world::hangs(e.shape)) return true;
    const MeshLibrary::Mesh* file = e.shape == world::Shape::mesh && state.meshes != nullptr ? state.meshes->find(e.mesh) : nullptr;
    return file != nullptr && file->skinned != nullptr;
}
bool stays(const world::Entity& e) { return e.body != world::BodyKind::dynamic && !e.swing.on; }

} // namespace

void add_grime_card(EditorState& state) {
    DetailsCardSpec card;
    card.title = "Grime";
    card.icon = icons::layers;
    card.about = "Dirt and wear laid over its look, worked out from its surface (brick, wood, metal...).";
    card.settings = {"Brightness spread", "Blotches", "Blotch size", "Ground dirt", "Ground dirt height", "Ground creep",
                     "Smudges", "Fingerprints", "Dust", "Water spots"};
    // (A kit's pieces and a decal have materials of their own; skin, eyes and hair take no grime, glass its
    // own wear alone: grime_of.)
    card.shows = [](const world::Entity& e) {
        const world::Material& m = e.material;
        return e.shape != world::Shape::kit && e.shape != world::Shape::decal && !m.skin && !m.eye && !m.hair_cards;
    };
    card.draw = [&state](const world::Entity& e, DetailsEdit& edit) {
        const world::Grime& given = e.material.grime;
        world::Material plain = e.material;
        plain.grime = {};
        const world::GrimeValues automatic = world::grime_of(plain);
        if (e.material.glass) {
            value(edit, "Smudges", "smudges", automatic.smudges, given.smudges, 0.0f, 1.0f, "%.2f",
                  "Greasy wipes and smears that haze its reflections and a little of what shows through.");
            value(edit, "Fingerprints", "prints", automatic.prints, given.prints, 0.0f, 1.0f, "%.2f",
                  "Fingerprints: ridged up close, a faint haze further off. Many more on what is held (cups, bottles) "
                  "than on windows.");
            value(edit, "Dust", "dust", automatic.dust, given.dust, 0.0f, 1.0f, "%.2f",
                  "A pale dry film, heaviest on faces turned up, dimming what shows through.");
            value(edit, "Water spots", "spots", automatic.spots, given.spots, 0.0f, 1.0f, "%.2f",
                  "Dried water drops: chalky rings a few millimetres across.");
            return;
        }
        value(edit, "Brightness spread", "copy_tone", automatic.copy_tone, given.copy_tone, 0.0f, 1.0f, "%.2f",
              "How much copies of the same thing differ in brightness.");
        if (bends(state, e)) return;
        value(edit, "Blotches", "noise", automatic.noise, given.noise, 0.0f, 1.0f, "%.2f",
              "Large soft patches of dirt, running on from one piece to the next (what can move carries its own).");
        value(edit, "Blotch size", "noise_size", automatic.noise_size, given.noise_size, world::k_grime_noise_size_min,
              world::k_grime_noise_size_max, "%.2f m", "How large the patches are.");
        if (!stays(e)) return;
        value(edit, "Ground dirt", "ground", automatic.ground, given.ground, 0.0f, 1.0f, "%.2f",
              "Dirt splashed up its sides from the terrain. 0 on inside walls keeps them clean.");
        value(edit, "Ground dirt height", "ground_height", automatic.ground_height, given.ground_height,
              world::k_grime_ground_height_min, world::k_grime_ground_height_max, "%.2f m", "How far up the dirt reaches.");
        value(edit, "Ground creep", "seam", automatic.seam, given.seam, 0.0f, world::k_grime_seam_max, "%.2f m",
              "How far the terrain's own grass, sand or snow creeps up its foot, so it meets the ground in no hard line. "
              "Less on small things, none on what stands on a road. 0 on inside walls keeps them clean.");
    };
    state.details_cards.add(std::move(card));
}

} // namespace giant::editor
