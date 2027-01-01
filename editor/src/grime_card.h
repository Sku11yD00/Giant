// The Grime card of the Details panel (details_cards.h): what a thing's surface gives it by itself
// (world::grime_of), each value changeable on this one thing and put back to automatic. Its rows are
// shared with a scatter layer's things (ui/scatter_items.h), so both read and work the same.
#pragma once

#include "giant/ai/json.h"
#include "giant/world/scene.h"

#include <functional>

namespace giant::editor {

struct EditorState;

// Which of the values a thing takes: `brightness` its copy's tone alone (what bends out of shape, grass
// grown by the GPU), `blotches` those too but nothing from the ground (what can move), `all`.
enum class GrimeRows { brightness, blotches, all };

// Given what one row changed: {field: value}, null for automatic (apply_grime).
using SetGrime = std::function<void(ai::Json)>;

// False for what has no grime of its own (a kit's pieces and decals have their own looks; skin,
// eyes and hair take none).
bool takes_grime(world::Shape shape, const world::Material& m);

// The rows, inside a card (ui/cards.h: their reset dots go in its margin). Glass has its own wear's, whatever `rows`.
void grime_rows(const world::Material& material, GrimeRows rows, const SetGrime& set);
// How abandoned it is alone (a kit's placement takes it for all its pieces).
void abandoned_row(const world::Material& material, const SetGrime& set);
// In their place on a kit: where its pieces' grime comes from.
void kit_grime_line();

void add_grime_card(EditorState& state);

} // namespace giant::editor
