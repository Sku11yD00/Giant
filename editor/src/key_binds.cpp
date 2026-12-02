#include "key_binds.h"

#include "giant/core/log.h"

#include <array>

namespace giant::editor {

namespace {

using platform::Key;

// In the order of platform::Key.
constexpr std::array<std::string_view, static_cast<usize>(Key::count)> k_names = {
    "",
    "tab", "left", "right", "up", "down", "page_up", "page_down", "home", "end", "insert", "delete", "backspace",
    "space", "enter", "escape",
    "apostrophe", "comma", "minus", "period", "slash", "semicolon", "equals", "left_bracket", "backslash",
    "right_bracket", "grave",
    "0", "1", "2", "3", "4", "5", "6", "7", "8", "9",
    "a", "b", "c", "d", "e", "f", "g", "h", "i", "j", "k", "l", "m", "n", "o", "p", "q", "r", "s", "t", "u", "v", "w", "x", "y", "z",
    "f1", "f2", "f3", "f4", "f5", "f6", "f7", "f8", "f9", "f10", "f11", "f12",
    "left_ctrl", "left_shift", "left_alt", "left_super", "right_ctrl", "right_shift", "right_alt", "right_super",
};
static_assert(k_names[static_cast<usize>(Key::right_super)] == "right_super" && k_names[static_cast<usize>(Key::z)] == "z" &&
              k_names[static_cast<usize>(Key::n0)] == "0" && k_names[static_cast<usize>(Key::f12)] == "f12");

} // namespace

std::optional<Key> key_from_name(std::string_view name) {
    if (name.empty()) return std::nullopt;
    for (usize i = 1; i < k_names.size(); ++i) {
        if (k_names[i] == name) return static_cast<Key>(i);
    }
    return std::nullopt;
}

std::string_view key_name(Key key) {
    const usize i = static_cast<usize>(key);
    return i < k_names.size() ? k_names[i] : std::string_view{};
}

bool key_kept_from_binds(Key key) {
    switch (key) {
    case Key::w:
    case Key::a:
    case Key::s:
    case Key::d:
    case Key::c:
    case Key::space:
    case Key::escape:
    case Key::left_ctrl:
    case Key::left_shift:
    case Key::left_alt:
    case Key::left_super:
    case Key::right_ctrl:
    case Key::right_shift:
    case Key::right_alt:
    case Key::right_super: return true;
    default: return false;
    }
}

u32 KeyBinds::handle_input(const std::vector<platform::InputEvent>& events, const world::Scene& scene,
                           ai::CommandRegistry& commands, bool ui_has_keyboard) {
    if (ui_has_keyboard || scene.key_binds.empty()) return 0;
    constexpr u8 k_held = platform::modifier::ctrl | platform::modifier::alt | platform::modifier::super;
    u32 ran = 0;
    for (const platform::InputEvent& e : events) {
        if (e.type != platform::InputEvent::Type::key || !e.down || e.repeat || (e.modifiers & k_held) != 0) continue;
        const std::string_view name = key_name(e.key);
        if (name.empty()) continue;
        // (A copy: the command may change the binds.)
        std::optional<world::KeyBind> bind;
        for (const world::KeyBind& b : scene.key_binds) {
            if (b.key == name) {
                bind = b;
                break;
            }
        }
        if (!bind) continue;
        Pressed pressed{bind->key, bind->command, false, {}};
        const ai::Json args = ai::Json::parse(bind->args, nullptr, false);
        if (!args.is_object()) {
            pressed.error = "its args are not an object";
        } else {
            ai::ExecuteOptions options;
            options.record_history = false;
            const ai::CommandResult result = commands.execute(bind->command, args, options);
            pressed.ok = result.ok;
            pressed.error = result.error;
        }
        // (Said once, not at every press of a key that cannot do its thing.)
        if (!pressed.ok && !(m_last && !m_last->ok && m_last->key == pressed.key && m_last->error == pressed.error)) {
            log_warning("editor", "key " + pressed.key + " (" + pressed.command + "): " + pressed.error);
        }
        m_last = std::move(pressed);
        ++m_presses;
        ++ran;
    }
    return ran;
}

} // namespace giant::editor
