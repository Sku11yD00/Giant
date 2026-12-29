// Lakes, rivers and the sea as things of the world: rows in the Outliner, entries in + Add (one for each ready-made
// look), handles on a shore's or a path's points, and their settings on Details cards. Added once, when the editor
// starts (main.cpp).
#pragma once

namespace giant::editor {

struct EditorState;

void add_water_things(EditorState& state);

} // namespace giant::editor
