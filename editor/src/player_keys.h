// The player's keys (Godot's InputMap, Unity's Input System rebinding): what
// each of the player's own moves is pressed with (two keys each at most),
// and the keys the player moved the world's binds to (world::KeyBind: the
// world keeps the key it was authored with; the player's choice is a
// setting, kept with the game's settings, not with the world). Set in the
// Controls page (click a key, press the new one) or with set_player_keys.
//
// No key does two things: a key put on a move or a bind that another move
// or bind has is swapped (that one takes the key this one had), or refused
// when it cannot take it (a bind never takes a modifier: binds do not run
// with ctrl, alt or super held). Esc is the menus' and is never moved.
// Should a world bind a key the player has since taken for a move, the
// move wins (the bind is not run on it).
#pragma once

#include "giant/core/types.h"
#include "giant/platform/input.h"
#include "giant/world/scene.h"

#include <array>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace giant::editor {

// (`use`: what is looked at, use_state.h. Its key still runs a world's bind while no use point is shown.)
enum class PlayerAction : u8 { forward, back, left, right, run, jump, down, use, count };
inline constexpr usize k_player_actions = static_cast<usize>(PlayerAction::count);

std::string_view player_action_name(PlayerAction action); // "forward", "back", ...
std::optional<PlayerAction> player_action_from_name(std::string_view name);

// Keys no move takes: Esc (the menus') and none at all.
bool key_kept_from_player(platform::Key key);
// Keys no bind takes by the player's moving it: those, and the modifiers.
bool key_kept_from_moved_binds(platform::Key key);

// Why set_action or set_bind refused, apart from its English text, for a menu to say it in the
// player's language: the key pressed, and for bind_cannot_take the bind (`what`) that has it and
// the key (`other`) it cannot take in its place. `other`: nothing a player's menu can run into.
enum class KeyRefusalCode : u8 { other, not_for_move, not_for_bind, bind_cannot_take, too_many };
struct KeyRefusal {
    KeyRefusalCode code = KeyRefusalCode::other;
    platform::Key key = platform::Key::unknown, other = platform::Key::unknown;
    std::string what; // the bind's label (its command when it has none)
};

struct PlayerKeys {
    static constexpr usize k_slots = 3;    // keys a move may have (as the game makes them: two for the keyboard, the third a gamepad's button)
    static constexpr usize k_most_moved = 64; // binds moved (world::k_max_key_binds)

    // Each move's keys (Key::unknown: none in that slot).
    std::array<std::array<platform::Key, k_slots>, k_player_actions> actions{};
    // A world bind authored on `from` (its key name) is pressed with `to` (Key::unknown: with none).
    struct Moved {
        std::string from;
        platform::Key to = platform::Key::unknown;
        bool operator==(const Moved&) const = default;
    };
    std::vector<Moved> moved;

    static PlayerKeys defaults(); // W S A D, Shift (either), Space, C, E; a gamepad: its left stick pressed, A, B, X
    bool operator==(const PlayerKeys&) const = default;

    // The move `key` presses (none: no move's).
    std::optional<PlayerAction> action_of(platform::Key key) const;
    bool held(PlayerAction action, platform::Key key) const;
    bool moves(platform::Key key) const; // any of them has it
    // The key a bind authored on `authored` is pressed with now (unknown: none, or no such key).
    platform::Key bind_key(std::string_view authored) const;
    // The bind `key` presses among `binds` (by the keys they are pressed with now: one the player moved onto it first,
    // else one authored on it not moved away; none: a move's key but use's, or no bind's).
    const world::KeyBind* bind_of(platform::Key key, std::span<const world::KeyBind> binds) const;

    // Puts `key` (unknown: none) on `action`'s `slot`; where it was (a move's slot, a bind among
    // `binds`), that one takes this slot's key. Empty: done; else why not (nothing changed).
    // `refusal`: why not as a code and its parts, for a menu to say it in the player's language (KeyRefusal).
    std::string set_action(PlayerAction action, usize slot, platform::Key key, std::span<const world::KeyBind> binds,
                           KeyRefusal* refusal = nullptr);
    // Puts `key` (unknown: none) on the bind authored on `authored` (one of `binds`), the same way.
    std::string set_bind(std::string_view authored, platform::Key key, std::span<const world::KeyBind> binds,
                         KeyRefusal* refusal = nullptr);

    // As they can be used: keys no move takes are none, a key on two slots is kept on the first,
    // moved binds past k_most_moved, of no key name, twice, onto a kept key or a key taken are let go.
    PlayerKeys cleaned() const;

private:
    void move_bind(std::string_view authored, platform::Key to);
};

} // namespace giant::editor
