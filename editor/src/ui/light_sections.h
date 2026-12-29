// The Lighting panel's sections for how the world's light is worked out: bounce
// light, shadows, and light shafts (panel_sections.h). The panel's own content
// is the sun, the lamps and the sky; the Engine panel keeps what a frame spends
// on them and what it measured.
#pragma once

namespace giant::editor {

struct EditorState;

// Once, where the panels are made.
void add_light_sections(EditorState& state);

} // namespace giant::editor
