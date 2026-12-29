// The Game panel's sections for where a game begins, the player's keys and
// the languages of the game's text: the player start (set_player_start), a
// key list that listens for the key pressed (set_player_keys), and a table
// of languages and their strings (set_language, remove_language). Each
// changes things only through its command.
#pragma once

#include "../editor_commands.h"
#include "../player_keys.h"

#include "giant/ai/json.h"
#include "giant/world/scene.h"

#include <optional>
#include <span>
#include <string>
#include <vector>

namespace giant::editor {

// Adds the three sections to the Game panel (false: one was there already).
bool add_game_sections(EditorState& state);

// The key list: a row a move with a cell a slot, a row a bind of the world's. A cell clicked listens
// for the next key pressed (Esc leaves it as it was); the third slot, a gamepad's button, is picked
// from a list. What it returns is set_player_keys' arguments, asked of a copy of the keys first: a
// change the keys would refuse is not returned, and `refused` says why until the next click.
class KeyList {
public:
    std::optional<ai::Json> draw(const PlayerKeys& keys, std::span<const world::KeyBind> binds);
    bool listening() const { return m_listening; }
    const std::string& refused() const { return m_refused; }

private:
    std::optional<ai::Json> change(const PlayerKeys& keys, std::span<const world::KeyBind> binds, platform::Key key);
    bool cell(const char* id, platform::Key now, bool mine);

    bool m_listening = false;
    int m_frame = 0;         // the frame it was last drawn in
    bool m_fresh = false;    // begun this frame: the click's own key is not the answer
    bool m_bind = false;     // what listens: a bind (m_what its authored key), else a move (m_what its name)
    std::string m_what;
    usize m_slot = 0;
    std::string m_refused;
};

// The keys of a language as its table lists them: its own, then those the game's own language has that it
// lacks (`missing` from there on), only those holding `filter` (in the key or its text; empty: all).
struct LanguageRows {
    std::vector<std::string> keys;
    usize missing = 0; // keys[missing...] are not in it yet
};
LanguageRows language_rows(const world::Scene& scene, usize language, std::string_view filter);

} // namespace giant::editor
