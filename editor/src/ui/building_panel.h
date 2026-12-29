// The Building panel (Scene > Building; the editor map's place for modular buildings): the building
// sets (pick, make from a folder or as grey boxes, their module and each piece's role and weight) and
// what the Build tool's next building gets (storeys, roof, windows, door, stairs). Everything runs a
// command (make_building_set, make_grey_box_set, set_building_set, remove_building_set,
// set_viewport_tool). It also adds the Details card "Building piece" (order 400): a picked piece's set,
// role and variant, changed in place with swap_building_pieces.
#pragma once

#include "../editor_commands.h"

#include "giant/ai/commands.h"

#include <array>
#include <string>

namespace giant::editor {

class BuildingPanel {
public:
    BuildingPanel(ai::CommandRegistry& commands, EditorState& state);

    static constexpr const char* k_name = "Building";
    void draw();

private:
    void draw_sets();
    void draw_pieces(const world::BuildingSet& set);
    void draw_new_buildings();
    // Runs a command; a failure is said at the panel's top (and logged). `value` gets its result.
    bool run(const char* command, const ai::Json& args = ai::Json::object(), ai::Json* value = nullptr);
    void made(const ai::Json& set);
    bool module_drag(const char* label, float& value, float speed, float lo, float hi, const char* format);

    ai::CommandRegistry& m_commands;
    EditorState& m_state;
    std::array<char, 1024> m_folder{};
    std::string m_note; // what the last make did, or why a command failed
    bool m_note_bad = false;
    u32 m_drag = 0; // the drag going on (ImGuiID) and its value
    float m_drag_value = 0.0f;
};

} // namespace giant::editor
