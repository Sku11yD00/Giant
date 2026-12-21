// A gamepad (the first one found; SDL's gamepad mapping, so an Xbox, a
// PlayStation or a Switch pad all read the same): its sticks and triggers
// as numbers, its buttons as key events (Key::pad_*, Start as
// Key::escape) put among the window's, so everything that takes keys
// (the player's moves, the world's binds, the Controls page, the menus)
// takes a pad's buttons with no code of its own. Rumble for what the game
// wants felt.
//
// Polled once a frame on the main thread, after the window's events. One
// that is plugged in or pulled out while the program runs is taken up or
// let go (looked for twice a second while there is none). Nothing is
// allocated a frame while one is held.
#pragma once

#include "giant/core/types.h"
#include "giant/platform/input.h"

#include <memory>
#include <string>
#include <vector>

namespace giant::platform {

// A pad as it is now. Sticks: -1 to 1, x right, y up (forward), past the dead zone (0 inside it,
// growing smoothly from its edge: no jump). Triggers: 0 to 1.
struct GamepadState {
    bool connected = false;
    float left_x = 0.0f, left_y = 0.0f;
    float right_x = 0.0f, right_y = 0.0f;
    float left_trigger = 0.0f, right_trigger = 0.0f;
    u32 buttons = 0; // bit i: pad_button_key(i) is held
    std::string name;
};

// What a pad reads raw, before dead zones (SDL's ranges: sticks -32768 to 32767 with y down,
// triggers 0 to 32767). `buttons`: bit i is pad_button_key(i) (the triggers' and Start's bits are
// worked out by read_pad from the rest).
struct RawPad {
    i32 left_x = 0, left_y = 0, right_x = 0, right_y = 0;
    i32 left_trigger = 0, right_trigger = 0;
    u32 buttons = 0;
    bool start = false;
};

inline constexpr u32 k_pad_buttons = 15;
inline constexpr float k_stick_dead_zone = 0.18f;  // of its travel, round the middle (worn sticks rest off it)
inline constexpr float k_trigger_pressed = 0.5f;   // a trigger is a button down from here
inline constexpr float k_trigger_released = 0.35f; // and up again from here (not chattering at the edge)
inline constexpr float k_flick_pressed = 0.6f;     // the left stick as the d-pad (menus): down from here
inline constexpr float k_flick_released = 0.35f;

// The key of button bit `i` (0 to k_pad_buttons - 1), in Key's order from pad_a.
constexpr Key pad_button_key(u32 i) { return static_cast<Key>(static_cast<u32>(Key::pad_a) + i); }
constexpr u32 pad_button_bit(Key key) { return 1u << (static_cast<u32>(key) - static_cast<u32>(Key::pad_a)); }

// A stick past its dead zone (a round one: the direction kept, the length from the zone's edge).
void stick_past_dead_zone(i32 raw_x, i32 raw_y, float& x, float& y);

// One frame's reading: `state` made from `raw` (the pad's name and `connected` left as they are),
// and what changed since `state` was last read put on `events` as key events: buttons, the triggers
// as buttons (with their hysteresis), Start as Key::escape, and with `stick_as_dpad` the left stick's
// flicks as the d-pad's keys (a menu's focus moved by the stick). `start_held`, `flick`: kept by the
// caller between frames (false and 0 at first).
void read_pad(const RawPad& raw, bool stick_as_dpad, GamepadState& state, bool& start_held, u32& flick,
              std::vector<InputEvent>& events);
// Every button the state holds let go (the pad pulled out, the window's focus lost): key-up events.
void release_pad(GamepadState& state, bool& start_held, u32& flick, std::vector<InputEvent>& events);

class Gamepad {
public:
    // Never null: with no pad support (SDL's could not start) it is one that never finds a pad.
    static std::unique_ptr<Gamepad> create();
    virtual ~Gamepad() = default;

    // Once a frame, after the window's events were taken: the pad read, its button changes put on
    // `events`. `seconds`: the frame's (how often a pad is looked for). `stick_as_dpad`: see read_pad.
    virtual void poll(std::vector<InputEvent>& events, double seconds, bool stick_as_dpad) = 0;
    virtual const GamepadState& state() const = 0;
    // Shakes it: `low` (the heavy motor) and `high` (the light one) 0 to 1, for `seconds` (0 to 5; 0
    // or both 0: stops). False: none connected, or it cannot.
    virtual bool rumble(float low, float high, float seconds) = 0;
};

} // namespace giant::platform
