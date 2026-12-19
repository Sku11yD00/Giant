// The editor's path pen: with it on (EditorState::path_draw, set in the
// Terrain panel's ground recipe), each left click on the ground lays the
// next point of a new trail or road; Backspace takes the last one back,
// Enter finishes it and Escape drops it and puts the pen away (keys only
// while no panel has the keyboard: click the viewport after a panel). Finishing adds a path step to the
// ground recipe through set_ground_recipe (the command people and the AI
// share), so it is one undo step and the ground, the paint and the grass
// follow it as they follow any recipe edit.
#pragma once

#include "editor_commands.h"

#include "giant/ai/commands.h"
#include "giant/platform/input.h"

#include <vector>

namespace giant::editor {

// Points closer than this (metres) to the last are not laid (a double click lays one).
inline constexpr double k_path_draw_least_gap = 0.5;

// The ground recipe with the drawn path added as its last step (as set_ground_recipe takes it), or
// an error: fewer than 2 points, or the recipe full.
struct DrawnPath {
    ai::Json steps;
    std::string error;
};
DrawnPath drawn_path_steps(const world::GroundRecipe& recipe, const PathDrawSettings& draw);

// Adds the drawn path (set_ground_recipe) and clears the points; leaves them and sets
// `draw.error` when refused. Whether it was added.
bool finish_path_draw(EditorState& state, ai::CommandRegistry& commands);

class PathDrawTool {
public:
    // Once a frame, after the UI took its input (as the brushes): while the pen is on, keeps where
    // the pointer meets the ground (PathDrawSettings::hover) and takes clicks and keys over the
    // viewport (not a panel).
    void update(const std::vector<platform::InputEvent>& events, bool ui_has_mouse, bool ui_has_keyboard,
                float window_width, float window_height, EditorState& state, ai::CommandRegistry& commands);

private:
    float m_x = -1.0f, m_y = -1.0f;
};

} // namespace giant::editor
