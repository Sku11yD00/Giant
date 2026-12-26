// A panel section (panel_sections.h) made from a pair of commands: one that
// changes settings and one that says what they are now. Its controls come from
// the first one's schema (ui/command_form.h), their values from the second's
// answer, so a system whose settings had only commands gets its place in the
// editor with one entry:
//
//   add_command_section(commands, state, "Game", {.title = "Falling out of the world", .icon = icons::circle_alert,
//                                                 .about = "...", .set = "set_fall_limit", .get = "get_fall_limit"});
#pragma once

#include "../editor_commands.h"

#include "giant/ai/commands.h"
#include "giant/ai/json.h"

#include <string>
#include <string_view>
#include <vector>

namespace giant::editor {

struct CommandSection {
    std::string title{};
    const char* icon = "";
    std::string about{};
    std::string set{};                         // the command its controls run, with one field at a time
    std::string get{};                         // the command that says the values now, by the same names
    ai::Json get_args = ai::Json::object();
    std::vector<std::string> at{};             // where in its answer they are ({"settings"}; empty: at its top)
    std::vector<std::string> skip{};           // the set command's fields not shown
    // Said under the settings, when it is not as with others (not kept with the world).
    std::string note{};
    // Runs `set` with these to put it back to nothing ("Clear"); shown while `reset_shows` is in the answer and not null.
    std::string reset{};
    ai::Json reset_args{};
    std::string reset_shows{};
    i32 order = 1000;
};
// False when a command is not there, or the title is taken in the panel.
bool add_command_section(ai::CommandRegistry& commands, EditorState& state, std::string_view panel, CommandSection section);

// The Game panel's and the Test menu's own entries for what the engine has (engine_sections.cpp).
void add_engine_sections(ai::CommandRegistry& commands, EditorState& state);
// Cards of the engine's own placed things, where a control for each field is not enough.
void add_engine_placed_cards(ai::CommandRegistry& commands, EditorState& state);

} // namespace giant::editor
