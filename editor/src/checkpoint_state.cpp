#include "checkpoint_state.h"

#include "editor_commands.h"
#include "game_menus.h"
#include "game_ui.h"
#include "play_state.h"

#include <cmath>

namespace giant::editor {

bool CheckpointState::reach(const Checkpoint& checkpoint) {
    if (m_reached && *m_reached == checkpoint) return false;
    // (By its name too: the same zone, the player standing a step further in.)
    if (m_reached && !checkpoint.name.empty() && m_reached->name == checkpoint.name) return false;
    m_reached = checkpoint;
    return true;
}

void CheckpointState::restore(const std::optional<Checkpoint>& saved, u32 respawns) {
    m_reached = saved;
    m_respawns = respawns;
    m_restored = true;
}

void CheckpointState::update(const EditorState& state) {
    const PlayState* play = state.play;
    const bool playing = play != nullptr && play->playing();
    if (playing != m_was_playing) {
        if (!m_restored) {
            m_reached.reset();
            m_respawns = 0;
        }
        if (playing) m_restored = false; // (a load's lasts into the play it starts, no further)
        m_began.reset();
        m_was_playing = playing;
    }
    // Where it first stood: once it is put down (not while the world under it is still coming).
    if (playing && !m_began && !play->waiting_for_ground()) {
        if (const std::optional<sim::CharacterState> c = play->player()) {
            m_began = Checkpoint{"", {c->position.x, c->position.y + static_cast<double>(play->settings().eye_height), c->position.z},
                                 play->yaw()};
        }
    }
}

std::optional<CheckpointState::Place> CheckpointState::place(const EditorState& state) const {
    if (state.play == nullptr || !state.play->playing()) return std::nullopt;
    if (m_reached) return Place{*m_reached, "checkpoint"};
    if (state.scene.player_start) {
        return Place{Checkpoint{"", state.scene.player_start->position, state.scene.player_start->yaw_degrees}, "start"};
    }
    if (m_began) return Place{*m_began, "began"};
    return std::nullopt;
}

std::string respawn_player(EditorState& state, float fade_seconds) {
    if (state.checkpoints == nullptr || state.play == nullptr) return "play is not available";
    if (!state.play->playing()) return "not playing: start with the play command";
    const std::optional<CheckpointState::Place> to = state.checkpoints->place(state);
    if (!to) return "the player is still being put down: there is nowhere to go back to yet";
    state.play->look(to->at.yaw_degrees, 0.0f);
    if (!state.play->travel(state.scene, state.camera, to->at.position)) return "the player could not be put there";
    state.checkpoints->count_respawn();
    if (state.menus != nullptr) state.menus->player_travelled();
    if (state.game_ui != nullptr && std::isfinite(fade_seconds) && fade_seconds > 0.0f) {
        // Black at once, then the view comes back.
        state.game_ui->fade_to(0x000000u, 1.0f, 0.0);
        state.game_ui->fade_to(0x000000u, 0.0f, static_cast<double>(std::min(fade_seconds, CheckpointState::k_most_fade)));
    }
    return "";
}

} // namespace giant::editor
