// Keys that run commands while playing (world::KeyBind, kept with the
// scene: bind_key, unbind_key, get_key_binds). How a game gives its player
// something to press: grow her, call her, ride, speak.
#pragma once

#include "player_keys.h"

#include "giant/ai/commands.h"
#include "giant/core/types.h"
#include "giant/platform/input.h"
#include "giant/world/scene.h"

#include <functional>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace giant::editor {

// A key by the name binds keep ("g", "1", "f5", "left", "tab"), and back
// (empty for Key::unknown and Key::count).
std::optional<platform::Key> key_from_name(std::string_view name);
std::string_view key_name(platform::Key key);
// Keys a bind may not take: the player's own (w a s d, space, c, shift,
// escape) and the modifiers.
bool key_kept_from_binds(platform::Key key);
// Whether a key may run `command`: only what a game does as it is played
// (grow, order, ride, speak, a toast, a quick save...), never what writes
// files where it is told, swaps the scene, ends the program, talks to
// Claude or changes the binds. A world's file is data from anywhere: what it
// binds is held to this when the key is pressed, not only when it is bound.
bool key_may_run(std::string_view command);
std::span<const std::string_view> key_commands(); // (all of them)
// Why a bind would not run (empty: it would): no such key, a key kept from
// binds, a command a key may not run, args that are no object or that
// have the command do all its work at once (`wait`, `force`, `resolve`).
std::string key_bind_refusal(const world::KeyBind& bind);

class KeyBinds {
public:
    // What the last bound key pressed did.
    struct Pressed {
        std::string key;
        std::string command;
        bool ok = false;
        std::string error; // when not ok
    };

    // Runs the command of each bound key pressed in `events` (a press, not
    // the system repeating a held key; none with ctrl, alt or super held, or
    // while `ui_has_keyboard`), then of each key press() put by, as a game's
    // own logic does: nothing goes on the undo history. `may_run` is asked
    // before each (a command may have stopped play or opened a menu): false
    // ends it, and what press() put by is dropped. Returns how many presses
    // were answered (run, or refused: last()).
    u32 handle_input(const std::vector<platform::InputEvent>& events, const world::Scene& scene,
                     ai::CommandRegistry& commands, bool ui_has_keyboard, const std::function<bool()>& may_run = {});

    // A press as the player's, answered by the next handle_input (press_key).
    // False: too many are waiting (k_most_waiting).
    bool press(platform::Key key);
    // Drops what press() put by (play stopped, a menu opened).
    void drop_waiting() { m_waiting.clear(); }
    usize waiting() const { return m_waiting.size(); }
    static constexpr usize k_most_waiting = 16;

    // The player's keys (the game's settings, player_keys.h): a bind is pressed with the key the
    // player moved it to, and a key the player's moves take runs no bind.
    PlayerKeys keys = PlayerKeys::defaults();
    // A use point is shown (use_state.h): the player's use key uses it and runs no bind this frame.
    bool use_shown = false;

    const std::optional<Pressed>& last() const { return m_last; }
    u64 presses() const { return m_presses; }

private:
    void answer(platform::Key key, const world::Scene& scene, ai::CommandRegistry& commands, u32& answered);

    std::vector<platform::Key> m_waiting;
    std::optional<Pressed> m_last;
    u64 m_presses = 0;
};

} // namespace giant::editor
