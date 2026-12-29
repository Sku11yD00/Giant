// What breaks, in the editor's windows: the Destruction panel (the world's
// amounts, and how much of it this PC shows) and the Details card "Breaking"
// (one thing made to break, one building's own strength). Both only run
// commands (set_break_effects, set_damage_marks, set_smoke, set_fire,
// set_destruction_quality, make_breakable, set_kit_breakable).
#pragma once

#include "cards.h"

#include "../editor_commands.h"

#include "giant/ai/commands.h"

#include <map>
#include <optional>
#include <string>
#include <vector>

namespace giant::editor {

class DestructionPanel {
public:
    static constexpr const char* k_name = "Destruction";

    DestructionPanel(ai::CommandRegistry& commands, EditorState& state) : m_commands(commands), m_state(state) {}

    void draw(); // the panel's contents

private:
    // Refused: why, shown in its card until the next that is not (and in the log).
    void run(const char* command, const ai::Json& args, u64 merge_group = 0);
    // The last item drawn's changes while it is held, one undo step.
    u64 edit_group() const;
    // A number that is times what happens by itself (1): dragged, or put back by its dot.
    void times(const char* label, const char* command, const char* field, float value, float most, const char* about);
    void draw_quality();
    void draw_show();
    void draw_marks();
    void draw_smoke_and_fire();
    void draw_make_breakable();

    ai::CommandRegistry& m_commands;
    EditorState& m_state;
    Cards m_cards;
    void error_in(const char* card); // what was refused, in the card it was asked in
    std::string m_error;
    std::string m_error_in; // the card's title
    std::string m_card;     // being drawn

    // Everything made breakable, a few files a frame (a file takes up to seconds to cut): one undo step.
    struct Making {
        std::vector<std::vector<world::EntityId>> groups; // the things of one file each
        usize next = 0;
        u64 made = 0;
        std::map<std::string, u64> left; // make_breakable's `skipped`
        std::string problem;             // the first
        u64 undo_group = 0;
        u64 generation = 0; // the scene's
    };
    void begin_making();
    void make_some();
    std::optional<Making> m_making;
    bool m_sets_too = false; // building sets not made to break yet, too
    u32 m_makings = 0;
    std::string m_made; // what it did
    u32 m_epoch = 1;    // another whenever nothing is held (edit_group)
};

// Adds the card "Breaking" to the Details panel (EditorState::details_cards).
void add_breaking_card(ai::CommandRegistry& commands, EditorState& state);

} // namespace giant::editor
