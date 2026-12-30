// A character's own cards in the Details panel (details_cards.h): Skin, Eyes and hair cards,
// Face and body shapes, Jiggle and growth. Shown on what has them: a material that is skin, an
// eye or hair cards; a skinned mesh with shapes or soft parts.
//
// A character is drawn in parts, each a material of its file (head, arms, legs; two eyes). A look
// card changes one part or all of its kind at once, in one undo step. What the file brought is a
// setting's automatic value (a plain material's: the look's default), shown dimmed until another is
// chosen; the dot beside it puts each part's own file value back.
#pragma once

#include "giant/ai/json.h"
#include "giant/world/scene.h"

#include "../mesh_library.h"

#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace giant::editor {

struct EditorState;

// (colour_shade: a part whose colour texture has shading worked into it, world::ColourShade: a
// mouth's teeth and tongue, a head's hollows.)
enum class CharacterLook : u8 { skin, eye, hair_cards, colour_shade };
const char* look_key(CharacterLook look); // its name in set_entity: "skin", "eye", "hair_cards", "maps"

// One part of an entity drawn with a look of a kind.
struct CharacterPart {
    std::string name;                      // the part's (the file's material); "" for a mesh in one piece
    bool own = false;                      // the first part (or the only one): the entity's own material
    const world::Material* now = nullptr;  // as drawn
    const world::Material* file = nullptr; // as the file has it; null when that is not of the kind
};
// The parts of `e` (its mesh `mesh`, null when not imported or not a mesh) drawn as `look`, in the
// file's order. They point into `e` and `mesh`: use them at once.
std::vector<CharacterPart> character_parts(const world::Entity& e, const MeshLibrary::Mesh* mesh, CharacterLook look);

// A part's look as set_entity reads it back; its file's (or the look's defaults).
ai::Json look_now(const CharacterPart& part, CharacterLook look);
ai::Json look_automatic(const CharacterPart& part, CharacterLook look);

// set_entity's arguments (but `id`) setting one field of the look on each of `parts`; no value: back
// to its automatic one. `field` may be nested once ("shine.cavity").
ai::Json look_edit(std::span<const CharacterPart> parts, CharacterLook look, std::string_view field,
                   const std::optional<ai::Json>& value);

// Whether the mesh has soft parts that jiggle (joints named for one, or parts sprung by morphs).
bool has_jiggle(const MeshLibrary::Mesh& mesh);
// Whether a morph target is one a person sets (not one the import made for swelling and jiggle).
bool shown_shape(std::string_view name);

// Adds the four cards (once: a second call adds nothing).
void add_character_cards(EditorState& state);

} // namespace giant::editor
