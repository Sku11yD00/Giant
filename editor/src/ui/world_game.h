// The game a world is (world::GameRules), for the person making it: "This game" and "How the player moves"
// on the Game panel, and File > Export game..., which makes it a folder to hand out. Each through its
// commands (set_game_rules, save_world, package_game).
#pragma once

#include "../editor_commands.h"

#include <array>
#include <functional>
#include <string>
#include <vector>

namespace giant::editor {

// False when one was there already.
bool add_world_game_sections(EditorState& state);

// `text` as a game's name can be (package_game's rule: letters, digits, spaces, - and _; 1 to 64).
std::string game_name_of(std::string_view text);

class ExportWindow {
public:
    struct Work {
        std::function<bool()> unsaved;  // something would be lost
        std::function<bool()> in_world; // the scene is an open world's
        std::function<void()> save_as;  // asks for a folder
    };
    ExportWindow(ai::CommandRegistry& commands, EditorState& state, Work work) : m_commands(commands), m_state(state), m_work(std::move(work)) {}

    void open(); // (drawn from the next draw on)
    void draw(); // each frame
    bool showing() const { return m_showing; }
    // What the button does: the name and version kept, the world saved, the game written. True: it is there.
    bool make();
    const std::string& error() const { return m_error; }

private:
    bool run(const char* command, const ai::Json& args, ai::Json* out = nullptr);
    std::string free_folder(const std::string& name) const;

    ai::CommandRegistry& m_commands;
    EditorState& m_state;
    Work m_work;
    std::array<char, 65> m_name{};
    std::array<char, 33> m_version{};
    std::array<char, 1025> m_folder{};
    bool m_ask = false, m_showing = false, m_own_folder = false; // (the folder was typed: the name no longer changes it)
    int m_go = 0; // frames until it is made ("Exporting..." is drawn first)
    std::string m_error, m_made, m_made_as, m_what; // (m_made: in full; m_made_as: as it was asked for)
    bool m_made_shown = false;                      // Show in Explorer finds it (it is under the working folder)
    std::vector<std::string> m_notes;
};

} // namespace giant::editor
