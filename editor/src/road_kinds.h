// Trails, roads and the props beside them as things of the editor
// (placed_things.h): roads listed in the Outliner and in + Add, picked by a
// click anywhere on them, their points moved by handles; a pole, sign or rail
// picked by a click on it, moved and turned as any other thing.
//
// A road is called by its name (path_names), a prop by its road's, its rule
// and its slot ("Road 2 / 0 / 14").
#pragma once

#include "giant/ai/commands.h"

namespace giant::editor {

struct EditorState;

// Adds the kinds and their cards to EditorState::placed. `state` and `commands` must outlive it.
void add_road_kinds(EditorState& state, const ai::CommandRegistry& commands);

} // namespace giant::editor
