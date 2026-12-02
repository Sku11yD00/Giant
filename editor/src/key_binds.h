// Keys that run commands while playing (world::KeyBind, kept with the
// scene: bind_key, unbind_key, get_key_binds). How a game gives its player
// something to press: grow her, call her, ride, speak.
#pragma once

#include "giant/ai/commands.h"
#include "giant/core/types.h"
#include "giant/platform/input.h"
#include "giant/world/scene.h"

#include <optional>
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
    // while `ui_has_keyboard`), as a game's own logic does: nothing goes on
    // the undo history. Call only while playing with no menu open. Returns
    // how many ran.
    u32 handle_input(const std::vector<platform::InputEvent>& events, const world::Scene& scene,
                     ai::CommandRegistry& commands, bool ui_has_keyboard);

    const std::optional<Pressed>& last() const { return m_last; }
    u64 presses() const { return m_presses; }

private:
    std::optional<Pressed> m_last;
    u64 m_presses = 0;
};

} // namespace giant::editor
