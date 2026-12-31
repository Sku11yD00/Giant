// Edits of the ground waiting for ground that is not loaded yet. In an open
// world a command that moves far ground (set_ground_recipe, set_path,
// change_path_point) asks for it and fails with "loading ground"; given again
// once it is in, it is taken. What people do in the editor waits here and is
// given again by itself; the AI and scripts get the answer and do so themselves.
//
// One edit waits at a time (with what goes with it: `after`). Another edit of the ground meanwhile is refused with the
// reason: it would be made on what is shown, which is not what it would be given to (a point's
// place in its line, a road's name). Undo takes the waiting one back, after what was done since. It is dropped, with a line in the log, once
// the scene or its ground recipe is no longer what it was made on (another scene, an edit from elsewhere).
#pragma once

#include "giant/ai/commands.h"
#include "giant/ai/json.h"
#include "giant/core/types.h"
#include "giant/world/ground_recipe.h"

#include <chrono>
#include <string>
#include <string_view>
#include <vector>

namespace giant::editor {

struct EditorState;

class GroundWait {
public:
    // Runs a command; one that must wait for its ground is kept. Its result, or success with {"waiting": true}. While one
    // waits, the same drag's (`merge_group`) next value takes its place, "undo" drops it, and any other edit of the
    // ground recipe fails.
    ai::CommandResult run(EditorState& state, ai::CommandRegistry& commands, std::string_view command, const ai::Json& args,
                          ai::ExecuteOptions options = {});
    // Runs a command that belongs to the edit just run (a new road's roadside), or keeps it to go right after that one.
    ai::CommandResult after(EditorState&, ai::CommandRegistry& commands, std::string_view command, const ai::Json& args);
    // Once a frame: gives the waiting one again when the ground asked for is in; what goes with it a frame later.
    void update(EditorState& state, ai::CommandRegistry& commands);
    bool waiting() const { return !m_edits.empty(); }
    // Drops them all and lets go of the ground asked for.
    void give_up(EditorState& state);

    static bool refused_for_ground(const ai::CommandResult& result);

private:
    struct Edit {
        std::string command;
        ai::Json args;
        ai::ExecuteOptions options;
    };
    // Drops what waits if the scene or recipe is no longer what it was made on.
    void check(EditorState& state);

    std::vector<Edit> m_edits; // the one waiting, then what goes with it
    std::chrono::steady_clock::time_point m_asked{}; // when the first began to wait
    u64 m_undo_step = 0;       // the last one when the first began to wait: a later one is undone before it
    u64 m_scene = 0;           // the scene and recipe they were made on
    world::GroundRecipe m_on;
    u32 m_frames = 0; // since the first was last given
};

} // namespace giant::editor
