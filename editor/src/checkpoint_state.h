// Checkpoints and respawn (Unity's and Godot's games write this by hand;
// s&box has spawn points): while the world is played, the last place the
// game marked as reached (set_checkpoint: a trigger zone's or a use
// point's action, a key, a script) and putting the player back there
// (respawn: the same; the pause menu's button). With no checkpoint yet a
// respawn goes to the world's player start (set_player_start), else to
// where this play began.
//
// View state of a play: forgotten when play stops, kept by game saves (a
// load brings back the checkpoint the save had). Putting the player back is
// PlayState::travel (off any wall or carrier, standing still; the world
// there waited for), with a fade from black over it.
#pragma once

#include "giant/core/math.h"
#include "giant/core/types.h"

#include <optional>
#include <string>

namespace giant::editor {

struct EditorState;

struct Checkpoint {
    std::string name;      // may be empty
    DVec3 position{};      // where the player's eyes would be (as set_player_start and travel_player take it)
    float yaw_degrees = 0.0f;
    bool operator==(const Checkpoint&) const = default;
};

class CheckpointState {
public:
    static constexpr float k_default_fade = 0.6f; // seconds a respawn fades in from black
    static constexpr float k_most_fade = 10.0f;

    // The checkpoint reached last (none: not yet, this play).
    const std::optional<Checkpoint>& reached() const { return m_reached; }
    // Reached: true when it is another than the one held (a zone walked into again changes nothing).
    bool reach(const Checkpoint& checkpoint);
    void clear() { m_reached.reset(); }
    // As a game save had it (kept over the play that load starts).
    void restore(const std::optional<Checkpoint>& saved, u32 respawns);
    // Each frame, after play's step: a play that starts or stops forgets the last one's (but what a load restored).
    void update(const EditorState& state);
    // Where a respawn would put the player now (the checkpoint, the world's start, where play began) and which
    // ("checkpoint", "start", "began"); none while not playing.
    struct Place {
        Checkpoint at;
        const char* from = "began";
    };
    std::optional<Place> place(const EditorState& state) const;
    u32 respawns() const { return m_respawns; } // this play
    void count_respawn() { ++m_respawns; }

private:
    std::optional<Checkpoint> m_reached;
    std::optional<Checkpoint> m_began; // where this play's player first stood
    u32 m_respawns = 0;
    bool m_was_playing = false;
    bool m_restored = false;
};

// Puts the player back at CheckpointState::place, the view fading in from black over `fade_seconds` (0: none).
// Returns why not ("": done): not playing, no checkpoints, or the player could not be put there. Not under a
// menu (the caller closes it first).
std::string respawn_player(EditorState& state, float fade_seconds);

} // namespace giant::editor
