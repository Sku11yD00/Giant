// A gamepad's reading: dead zones, triggers and stick flicks as buttons
// (with their slack), button changes as key events, everything let go when
// it is pulled out; and the pad itself with none plugged in.
#include "giant/platform/gamepad.h"

#include "giant_test.h"

#include <cmath>
#include <vector>

using namespace giant;
using namespace giant::platform;

namespace {

bool near(double a, double b, double within = 1e-4) { return std::abs(a - b) <= within; }

struct Pad {
    GamepadState state;
    bool start = false;
    u32 flick = 0;
    std::vector<InputEvent> events;
    void read(const RawPad& raw, bool dpad = false) {
        events.clear();
        read_pad(raw, dpad, state, start, flick, events);
    }
    bool said(Key key, bool down) const {
        for (const InputEvent& e : events) {
            if (e.type == InputEvent::Type::key && e.key == key && e.down == down && !e.repeat) return true;
        }
        return false;
    }
};

} // namespace

GIANT_TEST("gamepad: a stick is nothing inside its dead zone, grows smoothly from its edge, keeps its direction, y up") {
    float x = 9.0f, y = 9.0f;
    stick_past_dead_zone(0, 0, x, y);
    GIANT_CHECK(x == 0.0f && y == 0.0f);
    stick_past_dead_zone(4000, -3000, x, y); // (a worn stick at rest)
    GIANT_CHECK(x == 0.0f && y == 0.0f);
    stick_past_dead_zone(static_cast<i32>(32767 * (k_stick_dead_zone + 0.001f)), 0, x, y);
    GIANT_CHECK(x > 0.0f && x < 0.01f && y == 0.0f); // (no jump at the edge)
    stick_past_dead_zone(32767, 0, x, y);
    GIANT_CHECK(near(x, 1.0) && y == 0.0f);
    stick_past_dead_zone(-32768, 0, x, y);
    GIANT_CHECK(near(x, -1.0));
    stick_past_dead_zone(32767, 32767, x, y); // (a corner: no longer than 1, still diagonal)
    GIANT_CHECK(near(x, y) && near(std::sqrt(x * x + y * y), 1.0));
    stick_past_dead_zone(16384, 16384, x, y);
    GIANT_CHECK(near(x, y) && x > 0.3f && x < 0.6f);
    Pad p;
    RawPad raw;
    raw.left_y = -32768; // (SDL: pushed forward)
    raw.right_y = 32767;
    p.read(raw);
    GIANT_CHECK(near(p.state.left_y, 1.0) && near(p.state.right_y, -1.0) && p.events.empty());
}

GIANT_TEST("gamepad: buttons are key events on change only; triggers are buttons with slack; Start is Esc") {
    Pad p;
    RawPad raw;
    raw.buttons = pad_button_bit(Key::pad_a) | pad_button_bit(Key::pad_up);
    p.read(raw);
    GIANT_CHECK(p.events.size() == 2 && p.said(Key::pad_a, true) && p.said(Key::pad_up, true));
    p.read(raw);
    GIANT_CHECK(p.events.empty()); // (held: said once)
    raw.buttons = pad_button_bit(Key::pad_up) | pad_button_bit(Key::pad_right_stick);
    p.read(raw);
    GIANT_CHECK(p.events.size() == 2 && p.said(Key::pad_a, false) && p.said(Key::pad_right_stick, true));
    // A trigger: down past half, up again only well under it. Its raw button bit is not read.
    raw.buttons = pad_button_bit(Key::pad_left_trigger);
    raw.left_trigger = static_cast<i32>(32767 * 0.45f);
    p.read(raw);
    GIANT_CHECK(!p.said(Key::pad_left_trigger, true) && (p.state.buttons & pad_button_bit(Key::pad_left_trigger)) == 0);
    raw.buttons = 0;
    raw.left_trigger = static_cast<i32>(32767 * 0.55f);
    p.read(raw);
    GIANT_CHECK(p.said(Key::pad_left_trigger, true) && near(p.state.left_trigger, 0.55, 1e-3));
    raw.left_trigger = static_cast<i32>(32767 * 0.45f);
    p.read(raw);
    GIANT_CHECK(p.events.empty()); // (not chattering round the half)
    raw.left_trigger = static_cast<i32>(32767 * 0.30f);
    p.read(raw);
    GIANT_CHECK(p.said(Key::pad_left_trigger, false));
    // Start: Esc, down and up once each.
    raw.start = true;
    p.read(raw);
    GIANT_CHECK(p.events.size() == 1 && p.said(Key::escape, true));
    p.read(raw);
    GIANT_CHECK(p.events.empty());
    raw.start = false;
    p.read(raw);
    GIANT_CHECK(p.said(Key::escape, false));
    // Bits past the buttons there are mean nothing.
    raw.buttons = 0xffff8000u;
    p.read(raw);
    GIANT_CHECK(p.events.empty() && p.state.buttons == 0);
}

GIANT_TEST("gamepad: the left stick flicks as the d-pad in a menu only, with slack, and beside the d-pad itself") {
    Pad p;
    RawPad raw;
    raw.left_y = -32768; // forward
    p.read(raw, false);
    GIANT_CHECK(p.events.empty()); // (play: the stick walks, it presses nothing)
    p.read(raw, true);
    GIANT_CHECK(p.events.size() == 1 && p.said(Key::pad_up, true));
    p.read(raw, true);
    GIANT_CHECK(p.events.empty());
    raw.left_y = static_cast<i32>(-32767 * 0.5f); // (eased back, not let go)
    p.read(raw, true);
    GIANT_CHECK(p.events.empty());
    raw.left_y = 0;
    p.read(raw, true);
    GIANT_CHECK(p.said(Key::pad_up, false));
    // The d-pad held while the stick flicks the same way: one press, let go when both are.
    raw.buttons = pad_button_bit(Key::pad_down);
    p.read(raw, true);
    GIANT_CHECK(p.said(Key::pad_down, true));
    raw.left_y = 32767;
    p.read(raw, true);
    GIANT_CHECK(p.events.empty());
    raw.buttons = 0;
    p.read(raw, true);
    GIANT_CHECK(p.events.empty());
    // The menu closes with the stick still pushed: its press is let go.
    p.read(raw, false);
    GIANT_CHECK(p.said(Key::pad_down, false) && p.flick == 0);
}

GIANT_TEST("gamepad: pulled out, everything held is let go; with no pad there is nothing, and rumble says so") {
    Pad p;
    RawPad raw;
    raw.buttons = pad_button_bit(Key::pad_x) | pad_button_bit(Key::pad_left_shoulder);
    raw.right_trigger = 32767;
    raw.start = true;
    raw.left_x = 32767;
    p.read(raw, true);
    GIANT_CHECK(p.events.size() == 5);
    p.events.clear();
    release_pad(p.state, p.start, p.flick, p.events);
    GIANT_CHECK(p.events.size() == 5 && p.said(Key::pad_x, false) && p.said(Key::pad_right_trigger, false) && p.said(Key::escape, false) &&
                p.said(Key::pad_right, false) && p.state.buttons == 0 && p.state.left_x == 0.0f && !p.start);
    // The real thing with none plugged in (the tests' machines have none).
    const std::unique_ptr<Gamepad> pad = Gamepad::create();
    GIANT_CHECK(pad != nullptr);
    std::vector<InputEvent> events;
    for (int i = 0; i < 200; ++i) pad->poll(events, 0.016, i % 2 == 0);
    if (!pad->state().connected) {
        GIANT_CHECK(events.empty() && !pad->rumble(1.0f, 1.0f, 0.2f) && pad->state().buttons == 0);
    }
}
