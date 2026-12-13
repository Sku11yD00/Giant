// What the mouse and keys do in the viewport itself (between the panels):
// click to pick, the move, turn and size handles on what is picked (ImGuizmo),
// and the keys W, E, R (handles), F (frame it), Delete and Ctrl+D (copy), with
// a small strip of the same over the viewport's corner. Every change is a
// command (select_entity, pick_entity, set_entity, focus_entity,
// delete_entities, duplicate_entities), so it is one undo step a drag.
// An asset dragged from the Assets panel over the viewport shows where it
// would land (a ring on the ground or the thing under the pointer, and what
// letting go does); letting go runs its kind's drop command (AssetType::drop).
#pragma once

#include "../asset_index.h"
#include "../editor_commands.h"

#include "giant/ai/commands.h"

#include <string>

namespace giant::editor {

class ViewportTools {
public:
    ViewportTools(ai::CommandRegistry& commands, EditorState& state) : m_commands(commands), m_state(state) {}

    // Between ImGui's NewFrame and Render, after the dock space: `view_min`
    // and `view_max` are the viewport's free area (its central dock node).
    void draw(float view_min_x, float view_min_y, float view_max_x, float view_max_y);

    enum class Handles { move, turn, size };

private:
    void run(const char* command, const ai::Json& args = ai::Json::object(), u64 merge_group = 0);
    void draw_strip(float x, float y);
    void draw_handles();
    void keys();
    void draw_drop(float view_min_x, float view_min_y, float view_max_x, float view_max_y);

    ai::CommandRegistry& m_commands;
    EditorState& m_state;
    Handles m_handles = Handles::move;
    bool m_local = false;    // handles along the entity's own axes (else the world's)
    bool m_snap = false;     // Ctrl held snaps too
    float m_snap_move = 0.5f;   // metres
    float m_snap_turn = 15.0f;  // degrees
    float m_snap_size = 0.1f;   // of the size
    bool m_dragging = false;
    u64 m_drag = 0;          // the undo group of the drag now
    float m_press_x = 0.0f, m_press_y = 0.0f;
    bool m_pressed_in_view = false;
    bool m_pressed_on_handles = false;
    // The drop under the pointer, found again only when the pointer, the camera, the asset or the scene moved.
    struct DropLook {
        float x = -1.0f, y = -1.0f, width = 0.0f, height = 0.0f;
        DVec3 camera{};
        float yaw = 0.0f, pitch = 0.0f, fov = 0.0f;
        u64 changes = 0, scene = 0, meshes = 0;
        std::string path;
        AssetDrop where;
        AssetUse use;
        bool valid = false;
        bool same_place(const DropLook& o) const {
            return x == o.x && y == o.y && width == o.width && height == o.height && camera == o.camera && yaw == o.yaw &&
                   pitch == o.pitch && fov == o.fov && changes == o.changes && scene == o.scene && meshes == o.meshes &&
                   path == o.path;
        }
    };
    DropLook m_drop;
};

} // namespace giant::editor
