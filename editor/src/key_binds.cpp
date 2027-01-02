#include "key_binds.h"

#include "giant/core/log.h"

#include <algorithm>
#include <array>
#include <iterator>
#include <utility>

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
    // (A pad's: short, within a bind's 16 characters. lb/rb the shoulders, lt/rt the triggers, ls/rs the sticks pressed.)
    "pad_a", "pad_b", "pad_x", "pad_y", "pad_lb", "pad_rb", "pad_lt", "pad_rt",
    "pad_back", "pad_ls", "pad_rs", "pad_up", "pad_down", "pad_left", "pad_right",
};
static_assert(k_names[static_cast<usize>(Key::pad_a)] == "pad_a" && k_names[static_cast<usize>(Key::pad_right)] == "pad_right" &&
              k_names[static_cast<usize>(Key::pad_back)] == "pad_back");
static_assert(k_names[static_cast<usize>(Key::right_super)] == "right_super" && k_names[static_cast<usize>(Key::z)] == "z" &&
              k_names[static_cast<usize>(Key::n0)] == "0" && k_names[static_cast<usize>(Key::f12)] == "f12" &&
              k_names[static_cast<usize>(Key::tab)] == "tab" && k_names[static_cast<usize>(Key::del)] == "delete" &&
              k_names[static_cast<usize>(Key::space)] == "space" && k_names[static_cast<usize>(Key::escape)] == "escape" &&
              k_names[static_cast<usize>(Key::grave)] == "grave" && k_names[static_cast<usize>(Key::a)] == "a" &&
              k_names[static_cast<usize>(Key::f1)] == "f1" && k_names[static_cast<usize>(Key::left_ctrl)] == "left_ctrl" &&
              k_names[static_cast<usize>(Key::apostrophe)] == "apostrophe" && k_names[static_cast<usize>(Key::n9)] == "9");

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
    case Key::pad_a:          // (a gamepad's own: jump, down, run)
    case Key::pad_b:
    case Key::pad_left_stick:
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

namespace {

constexpr std::string_view k_key_commands[] = {
    "grow", "stop_growth", "growth_pulse", "order", "ride", "dismount", "follow", "stop_following", "offer_hand", "pick_up",
    "put_down", "withdraw_hand", "speak", "play_sound", "stop_sounds", "walk_to", "stop_walker", "play_animation",
    "blend_animations", "set_morphs", "set_footfalls", "set_limbs", "ragdoll_entity", "get_up", "stop_ragdoll",
    "impact", "swing", "kick", "explode", "plant_explosive", "detonate", "chop_tree", "fire", "dent_ground", "spawn_effect", "push_cloth", "push_ropes", "push_swing", "make_noise", "carry_player",
    "show_toast", "ui_set_values", "ui_fade", "save_game", "load_game", "open_menu", "set_player_view",
    "play_cutscene", "stop_cutscene", "play_sound_emitter", "use_camera_rig", "shake_camera", "enable_trigger",
    "set_photo_mode", "rumble_gamepad", "enable_use", "set_checkpoint", "respawn", "emit_event", "set_game_values",
};

// (With the args read already.)
std::string refusal(const world::KeyBind& bind, const ai::Json& args) {
    const std::optional<Key> key = key_from_name(bind.key);
    if (!key) return "no key is named '" + bind.key + "' (a letter, a digit, f1 to f12, tab, enter, left, right, up, down, a gamepad's pad_x, pad_y, pad_lb, pad_rt, pad_up, ...)";
    if (key_kept_from_binds(*key)) return "'" + bind.key + "' is the player's own key (w a s d, space, c, shift, escape; a gamepad's pad_a, pad_b, pad_ls) or a modifier";
    if (!key_may_run(bind.command)) {
        return bind.command + " is not for a key (a key runs what a game does as it is played: grow, order, ride, speak, show_toast, save_game, ...)";
    }
    if (!args.is_object()) return "its args are not an object";
    // What makes a command do all its work at once (a save waited for, a
    // bullet flown to its end), or take another world's save.
    for (const char* no : {"wait", "force", "resolve"}) {
        if (args.contains(no)) return std::string("`") + no + "` is not for a key";
    }
    return {};
}

} // namespace

std::span<const std::string_view> key_commands() { return k_key_commands; }

bool key_may_run(std::string_view command) {
    return std::find(std::begin(k_key_commands), std::end(k_key_commands), command) != std::end(k_key_commands);
}

std::string key_bind_refusal(const world::KeyBind& bind) {
    return refusal(bind, ai::Json::parse(bind.args, nullptr, false));
}

void KeyBinds::answer(Key key, const world::Scene& scene, ai::CommandRegistry& commands, u32& answered) {
    // (A copy: the command may change the scene. Pressed with the key the player moved it to.)
    const world::KeyBind* found = keys.bind_of(key, scene.key_binds);
    if (found == nullptr) return;
    const std::optional<world::KeyBind> bind = *found;
    Pressed pressed{bind->key, bind->command, false, {}};
    const ai::Json args = ai::Json::parse(bind->args, nullptr, false);
    if (std::string why = refusal(*bind, args); !why.empty()) {
        pressed.error = std::move(why);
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
    ++answered;
}

bool KeyBinds::press(Key key) {
    if (m_waiting.size() >= k_most_waiting) return false;
    if (m_waiting.capacity() == 0) m_waiting.reserve(k_most_waiting);
    m_waiting.push_back(key);
    return true;
}

u32 KeyBinds::handle_input(const std::vector<platform::InputEvent>& events, const world::Scene& scene,
                           ai::CommandRegistry& commands, bool ui_has_keyboard, const std::function<bool()>& may_run) {
    u32 answered = 0;
    constexpr u8 k_held = platform::modifier::ctrl | platform::modifier::alt | platform::modifier::super;
    const auto may = [&] { return !may_run || may_run(); };
    if (!ui_has_keyboard && !scene.key_binds.empty()) {
        for (const platform::InputEvent& e : events) {
            if (e.type != platform::InputEvent::Type::key || !e.down || e.repeat || (e.modifiers & k_held) != 0) continue;
            if (use_shown && keys.held(PlayerAction::use, e.key)) continue;
            if (!may()) break;
            answer(e.key, scene, commands, answered);
        }
    }
    // What press_key put by (told, not typed: a text field with the keys does not hold it).
    for (usize i = 0; i < m_waiting.size() && may(); ++i) {
        if (use_shown && keys.held(PlayerAction::use, m_waiting[i])) continue; // (as a real press: the use point has it)
        answer(m_waiting[i], scene, commands, answered);
    }
    m_waiting.clear();
    return answered;
}

} // namespace giant::editor
