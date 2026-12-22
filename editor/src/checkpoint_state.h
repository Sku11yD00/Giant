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
    // A respawn from further than this shows a game's loading screen while the world there comes in (nearer,
    // the world is in already).
    static constexpr double k_near = 64.0;

    // The checkpoint reached last (none: not yet, this play).
    const std::optional<Checkpoint>& reached() const { return m_reached; }
    // Reached: true when it is another than the one held. `placed`: its place was given (then any change of it
    // counts); else it is where the player stood, and one under the name already held changes nothing (a zone
    // walked into again, a step further in).
    bool reach(const Checkpoint& checkpoint, bool placed);
    // Whether reach would change nothing for a checkpoint of this name taken where the player stands.
    bool held(const std::string& name) const { return m_reached && !name.empty() && m_reached->name == name; }
    void clear() { m_reached.reset(); }
    // As a game save had it, for the play that load started (`state.play` playing now); a load that left nothing
    // playing: none.
    void restore(const EditorState& state, const std::optional<Checkpoint>& saved, u32 respawns);
    // Each frame, after play's step: another play than last seen (PlayState::plays), or none, forgets the last
    // one's (but what a load restored for this very play). Also notes where the player last stood on ground.
    void update(const EditorState& state);
    // A new game, a game closed: nothing of the last.
    void reset();
    // Where the player's eyes are if it stands on ground now (or is being put down there), else where they
    // were when it last did this play (in the air, on a wall, carried: a checkpoint taken there would put it
    // back under that place); none: it has not stood yet.
    std::optional<Checkpoint> standing(const EditorState& state) const;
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
    std::optional<Checkpoint> m_began;  // where this play's player first stood
    std::optional<Checkpoint> m_stood;  // and where it last stood on ground
    u32 m_respawns = 0;
    u64 m_play = 0;         // the play last seen (PlayState::plays; 0: none)
    u64 m_restored_for = 0; // the play a load's checkpoint is for
};

// Puts the player back at CheckpointState::place, the view fading in from black over `fade_seconds` (0: none).
// Returns why not ("": done): not playing, no checkpoints, or the player could not be put there. Not under a
// menu (the caller closes it first).
std::string respawn_player(EditorState& state, float fade_seconds);

} // namespace giant::editor
