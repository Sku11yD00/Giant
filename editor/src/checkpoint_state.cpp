#include "checkpoint_state.h"

#include "editor_commands.h"
#include "game_menus.h"
#include "game_ui.h"
#include "large_photo.h"
#include "photo_mode.h"
#include "play_state.h"

#include <cmath>

namespace giant::editor {

namespace {

Checkpoint at_eyes(const PlayState& play, const sim::CharacterState& c) {
    return Checkpoint{"", {c.position.x, c.position.y + static_cast<double>(play.settings().eye_height), c.position.z}, play.yaw()};
}

} // namespace

bool CheckpointState::reach(const Checkpoint& checkpoint, bool placed) {
    if (m_reached && *m_reached == checkpoint) return false;
    if (!placed && held(checkpoint.name)) return false;
    m_reached = checkpoint;
    return true;
}

void CheckpointState::reset() {
    m_reached.reset();
    m_began.reset();
    m_stood.reset();
    m_respawns = 0;
    m_falls = 0;
    m_under = false;
    m_restored_for = 0;
}

void CheckpointState::restore(const EditorState& state, const std::optional<Checkpoint>& saved, u32 respawns) {
    const bool playing = state.play != nullptr && state.play->playing();
    m_reached = playing ? saved : std::nullopt;
    m_respawns = playing ? respawns : 0;
    m_restored_for = playing ? state.play->plays() : 0;
    m_began.reset(); // (where the loaded play first stands)
    m_stood.reset();
    m_falls = 0;
    m_under = false;
}

void CheckpointState::update(const EditorState& state) {
    const PlayState* play = state.play;
    const bool playing = play != nullptr && play->playing();
    const u64 now = playing ? play->plays() : 0;
    if (now != m_play) {
        if (now == 0 || m_restored_for != now) {
            m_reached.reset();
            m_respawns = 0;
            m_restored_for = 0;
        }
        m_began.reset();
        m_stood.reset();
        m_falls = 0;
        m_under = false;
        m_play = now;
    }
    if (!playing) return;
    if (play->waiting_for_ground() || play->travelling()) {
        m_stood.reset(); // (put somewhere else: where it stood before is no place to take a checkpoint from)
        return;
    }
    const std::optional<sim::CharacterState> c = play->player();
    if (!c) return;
    // Where it first stood: once it is put down (not while the world under it is still coming).
    // (Not under the world's fall limit: a game loaded in mid fall has not begun there, and a fall would be
    // put back to where it is.)
    const bool under = state.scene.fall_limit && !(c->position.y >= state.scene.fall_limit->height);
    if (!m_began && !under) m_began = at_eyes(*play, *c);
    if (c->on_ground && !c->climbing && play->carrier() == sim::k_no_body) m_stood = at_eyes(*play, *c);
}

std::optional<Checkpoint> CheckpointState::standing(const EditorState& state) const {
    const PlayState* play = state.play;
    if (play == nullptr || !play->playing()) return std::nullopt;
    const std::optional<sim::CharacterState> c = play->player();
    if (!c) return std::nullopt;
    // Being put down: where it is held is where it will stand.
    if (play->waiting_for_ground() || play->travelling()) return at_eyes(*play, *c);
    if (c->on_ground && !c->climbing && play->carrier() == sim::k_no_body) return at_eyes(*play, *c);
    if (m_stood && m_play == play->plays()) {
        Checkpoint last = *m_stood;
        last.yaw_degrees = play->yaw(); // (looking as it looks now)
        return last;
    }
    return std::nullopt;
}

bool CheckpointState::fell(const EditorState& state) {
    const PlayState* play = state.play;
    if (play == nullptr || !play->playing() || !state.scene.fall_limit) {
        m_under = false;
        return false;
    }
    // Being put down: where it is held is not where it fell to.
    if (play->waiting_for_ground() || play->travelling()) return false;
    const std::optional<sim::CharacterState> c = play->player();
    if (!c) return false;
    // (A place that is no number is under any limit: a player thrown to nowhere comes back too.)
    const bool under = !(c->position.y >= state.scene.fall_limit->height);
    if (!under) {
        m_under = false;
        return false;
    }
    return !m_under;
}

std::optional<CheckpointState::Place> CheckpointState::place(const EditorState& state) const {
    if (state.play == nullptr || !state.play->playing()) return std::nullopt;
    if (m_reached) return Place{*m_reached, "checkpoint"};
    if (state.scene.player_start) {
        return Place{Checkpoint{"", state.scene.player_start->position, state.scene.player_start->yaw_degrees}, "start"};
    }
    if (m_began && m_play == state.play->plays()) return Place{*m_began, "began"};
    return std::nullopt;
}

std::string respawn_player(EditorState& state, float fade_seconds) {
    if (state.checkpoints == nullptr || state.play == nullptr) return "play is not available";
    if (!state.play->playing()) return "not playing: start with the play command";
    const std::optional<CheckpointState::Place> to = state.checkpoints->place(state);
    if (!to) return "the player is still being put down: there is nowhere to go back to yet";
    // How far it goes: a long way, a game's loading screen stands while the world there comes in.
    double far = 0.0;
    if (const std::optional<sim::CharacterState> c = state.play->player()) {
        const DVec3 d = to->at.position - c->position;
        far = std::sqrt(d.x * d.x + d.y * d.y + d.z * d.z);
    }
    if (!state.play->travel(state.scene, state.camera, to->at.position)) return "the player could not be put there";
    state.play->look(to->at.yaw_degrees, 0.0f);
    state.checkpoints->count_respawn();
    const bool screen = state.menus != nullptr && state.game_mode && state.game_ui != nullptr && far > CheckpointState::k_near;
    if (screen) state.menus->player_travelled();
    // Black at once, then the view comes back; not over a fade the game itself has standing (ui_fade), nor
    // over the loading screen.
    if (!screen && state.game_ui != nullptr && std::isfinite(fade_seconds) && fade_seconds > 0.0f &&
        state.game_ui->fade_target() <= 0.0f) {
        state.game_ui->fade_to(0x000000u, 1.0f, 0.0);
        state.game_ui->fade_to(0x000000u, 0.0f, static_cast<double>(std::min(fade_seconds, CheckpointState::k_most_fade)));
    }
    return "";
}

bool respawn_fallen(EditorState& state) {
    if (state.checkpoints == nullptr || !state.checkpoints->fell(state)) return false;
    if (state.menus != nullptr && state.menus->menu() != GameMenus::Menu::none) return false;
    if (state.photo != nullptr && state.photo->on()) return false; // (as triggers and keys wait: the picture is not moved)
    if (state.large_photo != nullptr && state.large_photo->taking()) return false;
    if (!respawn_player(state, state.scene.fall_limit->fade_seconds).empty()) return false; // (tried again next frame)
    state.checkpoints->count_fall();
    return true;
}

} // namespace giant::editor
