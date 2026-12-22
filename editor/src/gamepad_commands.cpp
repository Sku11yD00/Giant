// get_gamepad, rumble_gamepad: the gamepad as the game has it
// (platform/gamepad.h). Its buttons are keys (bind_key "pad_a", the
// Controls page), its sticks walk and look in play and fly photo mode.
#include "editor_commands.h"
#include "game_menus.h"
#include "key_binds.h"

#include "giant/core/assert.h"
#include "giant/platform/gamepad.h"

#include <string>
#include <utility>

namespace giant::editor {

namespace {

using ai::CommandContext;
using ai::CommandResult;
using ai::Json;

void add(ai::CommandRegistry& registry, ai::CommandDesc desc) {
    const bool added = registry.add(std::move(desc));
    GIANT_ASSERT(added, "a gamepad command is registered twice");
}

} // namespace

bool rumble_gamepad(EditorState& state, float low, float high, float seconds) {
    if (state.gamepad == nullptr) return false;
    if (state.menus != nullptr && !state.menus->settings().vibration) return false;
    return state.gamepad->rumble(low, high, seconds);
}

void register_gamepad_commands(ai::CommandRegistry& registry, EditorState& state) {
    add(registry,
        {"get_gamepad",
         "The gamepad (the first one plugged in; found or let go while the program runs): `connected`, its `name`, "
         "the sticks `left` and `right` ([x, y], -1 to 1, y up, 0 inside their dead zones), `triggers` ([left, "
         "right], 0 to 1), the `buttons` held (their key names: pad_a, pad_b, pad_x, pad_y, pad_lb, pad_rb, pad_lt, "
         "pad_rt, pad_back, pad_ls, pad_rs, pad_up, pad_down, pad_left, pad_right) and `vibration` (the player's "
         "setting). A pad's buttons are keys: bind_key and set_player_keys take those names, the Controls page "
         "lists and moves them; Start is Esc (the pause menu). In play the left stick walks and the right looks; "
         "in a menu the d-pad or left stick moves the focus, A presses and B goes back.",
         Json{{"type", "object"}, {"additionalProperties", false}},
         true,
         [&state](const Json&, CommandContext&) {
             if (state.gamepad == nullptr) return CommandResult::failure("gamepads are not available here");
             const platform::GamepadState& g = state.gamepad->state();
             Json held = Json::array();
             for (u32 i = 0; i < platform::k_pad_buttons; ++i) {
                 if ((g.buttons & (1u << i)) != 0) held.push_back(std::string(key_name(platform::pad_button_key(i))));
             }
             return CommandResult::success({{"connected", g.connected},
                                            {"name", g.name},
                                            {"left", {g.left_x, g.left_y}},
                                            {"right", {g.right_x, g.right_y}},
                                            {"triggers", {g.left_trigger, g.right_trigger}},
                                            {"buttons", std::move(held)},
                                            {"vibration", state.menus == nullptr || state.menus->settings().vibration}});
         }});

    add(registry,
        {"rumble_gamepad",
         "Shakes the gamepad: `low` (its heavy motor: a stomp, a blast) and `high` (its light one: a buzz, a hit) "
         "0 to 1 (default 0.5 each), for `seconds` (0 to 5, default 0.25; 0 stops it). A later one replaces the "
         "one going. A game's logic: a key or a trigger zone may run it. Not felt, and no failure, when no pad is "
         "connected or the player turned vibration off (Settings). A shaken view (shake_camera) is felt on its "
         "own. Returns {felt}.",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"properties",
               {{"low", {{"type", "number"}, {"minimum", 0}, {"maximum", 1}}},
                {"high", {{"type", "number"}, {"minimum", 0}, {"maximum", 1}}},
                {"seconds", {{"type", "number"}, {"minimum", 0}, {"maximum", 5}}}}}},
         false,
         [&state](const Json& args, CommandContext&) {
             if (state.gamepad == nullptr) return CommandResult::failure("gamepads are not available here");
             const bool felt = rumble_gamepad(state, args.value("low", 0.5f), args.value("high", 0.5f), args.value("seconds", 0.25f));
             return CommandResult::success(Json{{"felt", felt}});
         }});
}

} // namespace giant::editor
