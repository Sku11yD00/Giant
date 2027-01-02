// Playing leaves the level as it was. A game's logic (C# scripts, keys, trigger zones, use points, cutscene
// events) changes the scene through the commands a person uses, outside the undo history: a gate opened, a
// lantern taken. All of it is taken back as play stops, so that the level saved afterwards is the one that was
// made, and so that a game's next new game begins on it. What a person edited while it was played stays, on
// the level as it was, and can be undone as ever.
//
// Entities are kept by the scene (world::Scene::keep_entities: one copy for each touched, however often); all
// else by the changes the commands record (ai::CommandRegistry::keep_play).
#include "editor_commands.h"

#include "living_building.h"
#include "play_state.h"

#include <memory>
#include <optional>

namespace giant::editor {

using ai::Json;

void leave_level_as_it_was(ai::CommandRegistry& registry, EditorState& state) {
    if (state.play == nullptr) return;
    state.play_changes = [&registry, &state] { return state.scene.entities_by_game() + registry.play_changes(); };
    state.play->begun = [&registry, &state] {
        state.scene.forget_entities();
        state.play_scene_generation = state.scene_generation;
        state.logic.values = ai::Json::object(); // (a saved game's are put back once it is begun)
        state.logic.from_save.clear();
        if (!state.logic.loading) state.logic.happened("game.started");
        using By = ai::CommandRegistry::By;
        registry.keep_play({[&state](By by) { state.scene.keep_entities(by != By::nobody, by == By::game); },
                            [&registry, &state] {
                                const PhysicsState::GroundAsSaved as_authored(state.physics, state.scene);
                                world::Scene::Journal was = state.scene.take_journal();
                                for (const auto& [id, kept] : was.kept) {
                                    if (!kept.by_game || !kept.before || kept.before->building.building == 0) continue;
                                    registry.game_changed(k_living_buildings);
                                    break;
                                }
                                state.scene.put_back(std::move(was));
                                if (state.scene.find(state.selected) == nullptr) state.selected = 0;
                            },
                            [&state](const ai::Change& step) -> std::optional<ai::Change> {
                                state.scene.forget_entities();
                                state.scene.keep_entities(true, false);
                                step.redo();
                                auto was = std::make_shared<const world::Scene::Journal>(state.scene.take_journal());
                                if (was->kept.empty()) return std::nullopt;
                                return entity_change(
                                    state,
                                    [&state, was] {
                                        state.scene.put_back(*was);
                                        if (state.scene.find(state.selected) == nullptr) state.selected = 0;
                                    },
                                    step.redo);
                            },
                            [&state](const Json& args) -> Json {
                                const auto ids = args.find("ids");
                                if (ids == args.end() || !ids->is_array()) return nullptr;
                                Json here = Json::array();
                                for (const Json& id : *ids)
                                    if (id.is_number_integer() && state.scene.find(id.get<world::EntityId>()) != nullptr) here.push_back(id);
                                if (here.empty() || here.size() == ids->size()) return nullptr;
                                Json left = args;
                                left["ids"] = std::move(here);
                                return left;
                            },
                            [&state] {
                                if (state.scene.game_touched()) return false;
                                state.scene.forget_entities();
                                return true;
                            },
                            [&state] { state.play->stop(state.camera); }});
    };
    state.play->ended = [&registry, &state] {
        state.logic.happened("game.stopped");
        // (Ended by another scene: the changes were to the one that is gone.)
        if (state.scene_generation != state.play_scene_generation) {
            registry.forget_play();
            state.scene.forget_entities();
            return;
        }
        registry.take_back_play();
    };
}

std::optional<std::string> unsavable_while_played(const EditorState& state) {
    const usize changed = state.play_changes ? state.play_changes() : 0;
    if (changed == 0) return std::nullopt;
    return "the game being played has changed " + std::to_string(changed) + (changed == 1 ? " thing" : " things") +
           " in the level, which would be saved too: stop playing first (the level is then as it was, with what you edited)";
}

} // namespace giant::editor
