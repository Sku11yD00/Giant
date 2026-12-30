// File > Import from Unreal project: a project (those opened lately, or a path), the folders of it to bring, and how the
// import goes (unreal_import.h). Closing it leaves the import running; the Assets panel says so and shows what came.
#pragma once

#include "../editor_commands.h"

#include "giant/ai/commands.h"

#include <array>
#include <memory>
#include <set>
#include <string>
#include <vector>

namespace giant::editor {

struct UnrealContent;

class UnrealPopup {
public:
    UnrealPopup(ai::CommandRegistry& commands, EditorState& state) : m_commands(commands), m_state(state) {}

    void open() { m_open = true; }
    void draw(); // once a frame, outside any panel

private:
    void draw_project();
    void draw_folders(const std::shared_ptr<const UnrealContent>& shown);
    void draw_progress();
    void draw_result();
    void pick(const std::string& project);
    bool run(const char* command, ai::Json args);

    ai::CommandRegistry& m_commands;
    EditorState& m_state;
    bool m_open = false;
    bool m_escape_taken = false; // last frame a box was typed in or the list of projects was open
    bool m_list_open = false;
    bool m_first_picked = false; // the project opened last in Unreal was put in the empty box (once)
    std::array<char, 1024> m_project{};
    std::array<char, 128> m_filter{};
    std::set<std::string> m_picked; // folders ticked, by content path
    std::string m_error;
    // The rows shown: of the content they were made from, by the filter they were made with.
    std::shared_ptr<const UnrealContent> m_rows_of;
    std::string m_rows_filter;
    std::vector<usize> m_rows;
};

} // namespace giant::editor
