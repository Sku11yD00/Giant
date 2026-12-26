// Edits of the ground waiting for ground that is not loaded yet. In an open
// world a command that moves far ground (set_ground_recipe, set_path,
// change_path_point) asks for it and fails with "loading ground"; given again
// once it is in, it is taken. What people do in the editor waits here and is
// given again by itself; the AI and scripts get the answer and do so themselves.
//
// Edits are given in the order they were made. They are dropped, with a line in the log, once the
// scene or its ground recipe is no longer what they were made on (another scene,
// an undo, an edit from elsewhere): given late, they would undo what came since.
#pragma once

#include "giant/ai/commands.h"
#include "giant/ai/json.h"
#include "giant/core/types.h"
#include "giant/world/ground_recipe.h"

#include <string>
#include <string_view>
#include <vector>

namespace giant::editor {

struct EditorState;

class GroundWait {
public:
    // Runs a command; one that must wait for its ground is kept, and so is every one of the ground after it until
    // that one is taken. Its result, or success with {"waiting": true}. A drag (`merge_group`) keeps its last value only.
    ai::CommandResult run(EditorState& state, ai::CommandRegistry& commands, std::string_view command, const ai::Json& args,
                          ai::ExecuteOptions options = {});
    // Once a frame: gives the first waiting one again when the ground asked for is in.
    void update(EditorState& state, ai::CommandRegistry& commands);
    bool waiting() const { return !m_edits.empty(); }
    usize count() const { return m_edits.size(); }
    // Drops them all and lets go of the ground asked for.
    void give_up(EditorState& state);

    static bool refused_for_ground(const ai::CommandResult& result);

private:
    struct Edit {
        std::string command;
        ai::Json args;
        ai::ExecuteOptions options;
    };
    std::vector<Edit> m_edits; // in the order made
    u64 m_scene = 0;           // the scene and recipe they were made on
    world::GroundRecipe m_on;
    u32 m_frames = 0; // since the first was last given
};

} // namespace giant::editor
