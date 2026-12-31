// How the game runs, in the editor's panels: "Autosave" and "How far the world loads" on the Game panel,
// "Graphics level" on the Picture panel. Each through its command (set_autosave, set_world_streaming,
// set_graphics).
#pragma once

#include "../editor_commands.h"

namespace giant::editor {

// False when one was there already.
bool add_run_sections(EditorState& state);

} // namespace giant::editor
