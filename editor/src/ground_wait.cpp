#include "ground_wait.h"

#include "editor_commands.h"
#include "world_streaming.h"

#include "giant/core/log.h"

#include <algorithm>
#include <array>

namespace giant::editor {

namespace {

// The commands whose work is on the ground recipe: with one waiting, the next must not go before it.
bool of_the_recipe(std::string_view command) {
    static constexpr std::array<std::string_view, 10> k_commands = {
        "set_ground_recipe", "set_path",    "change_path_point", "remove_path",     "dress_road",
        "bake_path",         "unbake_path", "change_road_prop",  "place_road_prop", "remove_road_prop"};
    return std::find(k_commands.begin(), k_commands.end(), command) != k_commands.end();
}

bool streams(const EditorState& state) { return state.world != nullptr && state.world->active(state.scene_generation); }

} // namespace

bool GroundWait::refused_for_ground(const ai::CommandResult& result) { return !result.ok && result.error.rfind("loading ground", 0) == 0; }

ai::CommandResult GroundWait::run(EditorState& state, ai::CommandRegistry& commands, std::string_view command, const ai::Json& args,
                                  ai::ExecuteOptions options) {
    if (!of_the_recipe(command)) return commands.execute(command, args, options);
    // The whole recipe given: made from the one of now, it stands for all that waited.
    if (command == "set_ground_recipe") m_edits.clear();
    if (!m_edits.empty() && (m_scene != state.scene_generation || !(m_on == state.scene.recipe))) give_up(state);
    if (m_edits.empty()) {
        ai::CommandResult result = commands.execute(command, args, options);
        if (!refused_for_ground(result)) return result;
        m_scene = state.scene_generation;
        m_on = state.scene.recipe;
        m_frames = 0;
    } else if (Edit& last = m_edits.back(); options.merge_group != 0 && last.options.merge_group == options.merge_group && last.command == command) {
        last.args = args;
        return ai::CommandResult::success({{"waiting", true}});
    }
    m_edits.push_back({std::string(command), args, options});
    return ai::CommandResult::success({{"waiting", true}});
}

void GroundWait::update(EditorState& state, ai::CommandRegistry& commands) {
    if (m_edits.empty()) return;
    if (m_scene != state.scene_generation || !(m_on == state.scene.recipe)) {
        log_info("editor", "an edit of the ground waiting for its ground was dropped: the scene or its recipe changed meanwhile");
        give_up(state);
        return;
    }
    // Given again only once the ground asked for is in (each try reads the recipe's maps again), and at most a
    // few times a second.
    if (++m_frames < 20) return;
    m_frames = 0;
    if (streams(state)) {
        for (const world::CellCoord c : state.world->brought()) {
            if (state.world->ground_coming(c)) return;
        }
    }
    while (!m_edits.empty()) {
        const Edit edit = m_edits.front();
        const ai::CommandResult result = commands.execute(edit.command, edit.args, edit.options);
        if (refused_for_ground(result)) return;
        m_edits.erase(m_edits.begin());
        if (!result.ok) log_warning("editor", edit.command + ": " + result.error);
        m_on = state.scene.recipe;
    }
}

void GroundWait::give_up(EditorState& state) {
    m_edits.clear();
    if (streams(state)) state.world->bring({});
}

} // namespace giant::editor
