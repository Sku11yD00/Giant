#include "ground_wait.h"

#include "building_commands.h"
#include "editor_commands.h"
#include "world_streaming.h"

#include "giant/core/log.h"

#include <algorithm>
#include <array>

namespace giant::editor {

namespace {

// The commands whose work is on the ground recipe: with one waiting, the next must not go before it.
bool of_the_recipe(std::string_view command) {
    static constexpr std::array<std::string_view, 11> k_commands = {
        "set_ground_recipe", "set_path",    "change_path_point", "remove_path", "copy_path", "dress_road",
        "bake_path",         "unbake_path", "change_road_prop",  "place_road_prop", "remove_road_prop"};
    return std::find(k_commands.begin(), k_commands.end(), command) != k_commands.end();
}

bool streams(const EditorState& state) { return state.world != nullptr && state.world->active(state.scene_generation); }

} // namespace

bool GroundWait::refused_for_ground(const ai::CommandResult& result) { return !result.ok && result.error.rfind("loading ground", 0) == 0; }

void GroundWait::check(EditorState& state) {
    if (m_edits.empty() || (m_scene == state.scene_generation && m_on == state.scene.recipe)) return;
    log_warning("editor", m_edits.front().command + " was waiting for its ground and is dropped: the scene or its ground recipe changed meanwhile");
    give_up(state);
}

ai::CommandResult GroundWait::run(EditorState& state, ai::CommandRegistry& commands, std::string_view command, const ai::Json& args,
                                  ai::ExecuteOptions options) {
    check(state);
    if (command == "undo") {
        if (const std::optional<std::string> dropped = undo_waiting_build(commands, state, m_edits.empty() ? std::chrono::steady_clock::time_point{} : m_asked)) return ai::CommandResult::success({{"dropped", *dropped}});
    }
    if (command == "undo" && !m_edits.empty() && commands.undo_step() <= m_undo_step) {
        // (Nothing was done since: the last thing done is the one that waits.)
        const std::string dropped = m_edits.front().command;
        give_up(state);
        return ai::CommandResult::success({{"dropped", dropped}});
    }
    if (!of_the_recipe(command)) return commands.execute(command, args, options);
    if (!m_edits.empty()) {
        Edit& first = m_edits.front();
        if (options.merge_group == 0 || first.options.merge_group != options.merge_group || first.command != command) {
            return ai::CommandResult::failure("the last change of the ground is still waiting for its ground to load: wait a moment, or undo it");
        }
        first.args = args;
        return ai::CommandResult::success({{"waiting", true}});
    }
    ai::CommandResult result = commands.execute(command, args, options);
    if (!refused_for_ground(result)) return result;
    m_scene = state.scene_generation;
    m_on = state.scene.recipe;
    m_undo_step = commands.undo_step();
    m_asked = std::chrono::steady_clock::now();
    m_frames = 0;
    m_edits.push_back({std::string(command), args, options});
    return ai::CommandResult::success({{"waiting", true}});
}

ai::CommandResult GroundWait::after(EditorState&, ai::CommandRegistry& commands, std::string_view command, const ai::Json& args) {
    if (m_edits.empty()) return commands.execute(command, args);
    m_edits.push_back({std::string(command), args, {}});
    return ai::CommandResult::success({{"waiting", true}});
}

void GroundWait::update(EditorState& state, ai::CommandRegistry& commands) {
    check(state);
    if (m_edits.empty()) return;
    // Given again only once the ground asked for is in (each try reads the recipe's maps again), and at most a
    // few times a second.
    if (++m_frames < 20) return;
    m_frames = 0;
    if (streams(state)) {
        for (const world::CellCoord c : state.world->brought()) {
            if (state.world->ground_coming(c)) return;
        }
    }
    const Edit edit = m_edits.front();
    const ai::CommandResult result = commands.execute(edit.command, edit.args, edit.options);
    if (refused_for_ground(result)) return;
    if (!result.ok) {
        log_warning("editor", edit.command + ": " + result.error);
        give_up(state); // (what goes with it has nothing to go with)
        return;
    }
    m_edits.erase(m_edits.begin());
    m_on = state.scene.recipe;
    m_frames = 19; // (the next frame)
}

void GroundWait::give_up(EditorState& state) {
    m_edits.clear();
    if (streams(state)) state.world->bring({});
}

} // namespace giant::editor
