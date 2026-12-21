#include "giant/platform/gamepad.h"

#include "giant/core/log.h"

#include <SDL3/SDL.h>

#include <algorithm>
#include <cmath>

namespace giant::platform {

namespace {

InputEvent key_event(Key key, bool down) {
    InputEvent e;
    e.type = InputEvent::Type::key;
    e.key = key;
    e.down = down;
    return e;
}

// With hysteresis: down from `press`, up again from `release`.
bool held_with_slack(float value, bool was, float press, float release) { return value >= (was ? release : press); }

} // namespace

void stick_past_dead_zone(i32 raw_x, i32 raw_y, float& x, float& y) {
    const float fx = std::clamp(static_cast<float>(raw_x) / 32767.0f, -1.0f, 1.0f);
    const float fy = std::clamp(static_cast<float>(raw_y) / 32767.0f, -1.0f, 1.0f);
    const float length = std::sqrt(fx * fx + fy * fy);
    if (!(length > k_stick_dead_zone)) {
        x = y = 0.0f;
        return;
    }
    const float past = std::min((length - k_stick_dead_zone) / (1.0f - k_stick_dead_zone), 1.0f);
    x = fx / length * past;
    y = fy / length * past;
}

void read_pad(const RawPad& raw, bool stick_as_dpad, GamepadState& state, bool& start_held, u32& flick,
              std::vector<InputEvent>& events) {
    stick_past_dead_zone(raw.left_x, -raw.left_y, state.left_x, state.left_y); // (SDL's y is down)
    stick_past_dead_zone(raw.right_x, -raw.right_y, state.right_x, state.right_y);
    state.left_trigger = std::clamp(static_cast<float>(raw.left_trigger) / 32767.0f, 0.0f, 1.0f);
    state.right_trigger = std::clamp(static_cast<float>(raw.right_trigger) / 32767.0f, 0.0f, 1.0f);
    const u32 left_bit = pad_button_bit(Key::pad_left_trigger);
    const u32 right_bit = pad_button_bit(Key::pad_right_trigger);
    u32 now = raw.buttons & ((1u << k_pad_buttons) - 1u) & ~(left_bit | right_bit);
    if (held_with_slack(state.left_trigger, (state.buttons & left_bit) != 0, k_trigger_pressed, k_trigger_released)) now |= left_bit;
    if (held_with_slack(state.right_trigger, (state.buttons & right_bit) != 0, k_trigger_pressed, k_trigger_released)) now |= right_bit;
    // The left stick as the d-pad (a menu): its flicks are presses of the d-pad's keys, beside the pad's own.
    u32 flicked = 0;
    if (stick_as_dpad) {
        const float rx = std::clamp(static_cast<float>(raw.left_x) / 32767.0f, -1.0f, 1.0f);
        const float ry = std::clamp(static_cast<float>(-raw.left_y) / 32767.0f, -1.0f, 1.0f);
        const auto way = [&](float value, Key key) {
            const u32 bit = pad_button_bit(key);
            if (held_with_slack(value, (flick & bit) != 0, k_flick_pressed, k_flick_released)) flicked |= bit;
        };
        way(ry, Key::pad_up);
        way(-ry, Key::pad_down);
        way(-rx, Key::pad_left);
        way(rx, Key::pad_right);
    }
    const u32 was = state.buttons | flick;
    const u32 is = now | flicked;
    for (u32 i = 0; i < k_pad_buttons; ++i) {
        const u32 bit = 1u << i;
        if ((was & bit) != (is & bit)) events.push_back(key_event(pad_button_key(i), (is & bit) != 0));
    }
    state.buttons = now;
    flick = flicked;
    if (raw.start != start_held) {
        start_held = raw.start;
        events.push_back(key_event(Key::escape, raw.start));
    }
}

void release_pad(GamepadState& state, bool& start_held, u32& flick, std::vector<InputEvent>& events) {
    read_pad(RawPad{}, false, state, start_held, flick, events);
}

namespace {

class NoGamepad final : public Gamepad {
public:
    void poll(std::vector<InputEvent>&, double, bool) override {}
    const GamepadState& state() const override { return m_state; }
    bool rumble(float, float, float) override { return false; }

private:
    GamepadState m_state;
};

class SdlGamepad final : public Gamepad {
public:
    ~SdlGamepad() override {
        if (m_pad != nullptr) SDL_CloseGamepad(m_pad);
        SDL_QuitSubSystem(SDL_INIT_GAMEPAD);
    }

    void poll(std::vector<InputEvent>& events, double seconds, bool stick_as_dpad) override {
        if (m_pad != nullptr && !SDL_GamepadConnected(m_pad)) {
            log_info("platform", "gamepad gone: " + m_state.name);
            SDL_CloseGamepad(m_pad);
            m_pad = nullptr;
            release_pad(m_state, m_start, m_flick, events);
            m_state = GamepadState{};
        }
        if (m_pad == nullptr) {
            // Looked for twice a second (the list is SDL's to make: not every frame).
            m_until_look -= std::isfinite(seconds) ? std::max(seconds, 0.0) : 0.0;
            if (m_until_look > 0.0) return;
            m_until_look = 0.5;
            int count = 0;
            SDL_JoystickID* ids = SDL_GetGamepads(&count);
            if (ids != nullptr && count > 0) m_pad = SDL_OpenGamepad(ids[0]);
            SDL_free(ids);
            if (m_pad == nullptr) return;
            const char* name = SDL_GetGamepadName(m_pad);
            m_state.name = name != nullptr ? name : "gamepad";
            m_state.connected = true;
            log_info("platform", "gamepad: " + m_state.name);
        }
        RawPad raw;
        raw.left_x = SDL_GetGamepadAxis(m_pad, SDL_GAMEPAD_AXIS_LEFTX);
        raw.left_y = SDL_GetGamepadAxis(m_pad, SDL_GAMEPAD_AXIS_LEFTY);
        raw.right_x = SDL_GetGamepadAxis(m_pad, SDL_GAMEPAD_AXIS_RIGHTX);
        raw.right_y = SDL_GetGamepadAxis(m_pad, SDL_GAMEPAD_AXIS_RIGHTY);
        raw.left_trigger = SDL_GetGamepadAxis(m_pad, SDL_GAMEPAD_AXIS_LEFT_TRIGGER);
        raw.right_trigger = SDL_GetGamepadAxis(m_pad, SDL_GAMEPAD_AXIS_RIGHT_TRIGGER);
        const auto button = [&](SDL_GamepadButton b, Key key) {
            if (SDL_GetGamepadButton(m_pad, b)) raw.buttons |= pad_button_bit(key);
        };
        button(SDL_GAMEPAD_BUTTON_SOUTH, Key::pad_a);
        button(SDL_GAMEPAD_BUTTON_EAST, Key::pad_b);
        button(SDL_GAMEPAD_BUTTON_WEST, Key::pad_x);
        button(SDL_GAMEPAD_BUTTON_NORTH, Key::pad_y);
        button(SDL_GAMEPAD_BUTTON_LEFT_SHOULDER, Key::pad_left_shoulder);
        button(SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER, Key::pad_right_shoulder);
        button(SDL_GAMEPAD_BUTTON_BACK, Key::pad_back);
        button(SDL_GAMEPAD_BUTTON_LEFT_STICK, Key::pad_left_stick);
        button(SDL_GAMEPAD_BUTTON_RIGHT_STICK, Key::pad_right_stick);
        button(SDL_GAMEPAD_BUTTON_DPAD_UP, Key::pad_up);
        button(SDL_GAMEPAD_BUTTON_DPAD_DOWN, Key::pad_down);
        button(SDL_GAMEPAD_BUTTON_DPAD_LEFT, Key::pad_left);
        button(SDL_GAMEPAD_BUTTON_DPAD_RIGHT, Key::pad_right);
        raw.start = SDL_GetGamepadButton(m_pad, SDL_GAMEPAD_BUTTON_START);
        read_pad(raw, stick_as_dpad, m_state, m_start, m_flick, events);
    }

    const GamepadState& state() const override { return m_state; }

    bool rumble(float low, float high, float seconds) override {
        if (m_pad == nullptr) return false;
        const auto strength = [](float v) { return static_cast<Uint16>(std::isfinite(v) ? std::clamp(v, 0.0f, 1.0f) * 65535.0f : 0.0f); };
        const float time = std::isfinite(seconds) ? std::clamp(seconds, 0.0f, 5.0f) : 0.0f;
        const Uint32 ms = static_cast<Uint32>(time * 1000.0f);
        // (SDL: no time is for ever. Here no time stops it.)
        if (ms == 0) return SDL_RumbleGamepad(m_pad, 0, 0, 0);
        return SDL_RumbleGamepad(m_pad, strength(low), strength(high), ms);
    }

private:
    SDL_Gamepad* m_pad = nullptr;
    GamepadState m_state;
    bool m_start = false;
    u32 m_flick = 0;
    double m_until_look = 0.0;
};

} // namespace

std::unique_ptr<Gamepad> Gamepad::create() {
    if (!SDL_InitSubSystem(SDL_INIT_GAMEPAD)) {
        log_warning("platform", std::string("gamepads are not available: ") + SDL_GetError());
        return std::make_unique<NoGamepad>();
    }
    return std::make_unique<SdlGamepad>();
}

} // namespace giant::platform
