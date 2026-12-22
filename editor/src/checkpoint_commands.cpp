// set_checkpoint, get_checkpoint, respawn: the last place a game marked as
// reached and putting the player back there (checkpoint_state.h).
#include "checkpoint_state.h"
#include "editor_commands.h"
#include "game_menus.h"
#include "game_ui.h"
#include "play_state.h"

#include "giant/core/assert.h"

#include <cmath>
#include <string>

namespace giant::editor {

namespace {

using ai::CommandContext;
using ai::CommandResult;
using ai::Json;

void add(ai::CommandRegistry& registry, ai::CommandDesc desc) {
    const bool added = registry.add(std::move(desc));
    GIANT_ASSERT(added, "a checkpoint command is registered twice");
}

Json place_json(const Checkpoint& c) {
    return {{"name", c.name}, {"position", Json::array({c.position.x, c.position.y, c.position.z})}, {"yaw", c.yaw_degrees}};
}

Json report(const EditorState& state) {
    const CheckpointState& c = *state.checkpoints;
    const bool playing = state.play != nullptr && state.play->playing();
    Json out{{"playing", playing},
             {"checkpoint", c.reached() ? place_json(*c.reached()) : Json(nullptr)},
             {"respawns", c.respawns()},
             {"respawn_at", nullptr},
             {"from", nullptr}};
    if (const std::optional<CheckpointState::Place> to = c.place(state)) {
        out["respawn_at"] = place_json(to->at);
        out["from"] = to->from;
    }
    return out;
}

} // namespace

void register_checkpoint_commands(ai::CommandRegistry& registry, EditorState& state) {
    add(registry,
        {"set_checkpoint",
         "While playing, marks a place as reached: `respawn` (and the pause menu's Respawn) puts the player back "
         "there. For a trigger zone's `on_enter`, a use point's action or a key (`bind_key`). `position` ([x, y, z]: "
         "where the player's eyes would be, so a point over the place) and `yaw` (degrees, the way it looks when "
         "put back); left out, where the player stands and looks now. `name` (optional) tells checkpoints apart: "
         "one set again under the name it already has changes nothing and shows nothing (a zone walked into twice). "
         "`toast` (default true) says \"Checkpoint reached\" in the player's language when it is a new one. `clear` "
         "true forgets it (a respawn then goes to the world's start). Kept by game saves; forgotten when play "
         "stops. Returns get_checkpoint with `changed`.",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"properties",
               {{"name", {{"type", "string"}, {"maxLength", world::k_max_name_bytes}}},
                {"position", {{"type", "array"}, {"items", {{"type", "number"}}}, {"minItems", 3}, {"maxItems", 3}}},
                {"yaw", {{"type", "number"}, {"minimum", -720}, {"maximum", 720}}},
                {"toast", {{"type", "boolean"}}},
                {"clear", {{"type", "boolean"}}}}}},
         false,
         [&state](const Json& args, CommandContext&) {
             if (state.checkpoints == nullptr || state.play == nullptr) return CommandResult::failure("play is not available");
             if (!state.play->playing()) return CommandResult::failure("not playing: start with the play command");
             if (args.value("clear", false)) {
                 if (args.contains("position") || args.contains("yaw") || args.contains("name")) {
                     return CommandResult::failure("clear takes nothing else");
                 }
                 const bool had = state.checkpoints->reached().has_value();
                 state.checkpoints->clear();
                 Json out = report(state);
                 out["changed"] = had;
                 return CommandResult::success(std::move(out));
             }
             Checkpoint c;
             c.name = args.value("name", std::string());
             if (args.contains("position")) {
                 const Json& p = args["position"];
                 c.position = {p[0].get<double>(), p[1].get<double>(), p[2].get<double>()};
             } else {
                 const std::optional<sim::CharacterState> player = state.play->player();
                 if (!player || state.play->waiting_for_ground()) {
                     return CommandResult::failure("the player is still being put down: give a position, or set it once it stands");
                 }
                 c.position = {player->position.x, player->position.y + static_cast<double>(state.play->settings().eye_height),
                               player->position.z};
             }
             if (!std::isfinite(c.position.x) || !std::isfinite(c.position.y) || !std::isfinite(c.position.z) ||
                 std::abs(c.position.x) > 1e7 || std::abs(c.position.y) > 1e7 || std::abs(c.position.z) > 1e7) {
                 return CommandResult::failure("position is no place (numbers within 10,000 km)");
             }
             float yaw = args.contains("yaw") ? args["yaw"].get<float>() : state.play->yaw();
             if (!std::isfinite(yaw)) yaw = 0.0f;
             yaw = std::remainder(yaw, 360.0f); // -180 to 180
             c.yaw_degrees = yaw;
             const bool changed = state.checkpoints->reach(c);
             if (changed && args.value("toast", true) && state.game_ui != nullptr) {
                 state.game_ui->toast("{#checkpoint.reached}", 2.5);
             }
             Json out = report(state);
             out["changed"] = changed;
             return CommandResult::success(std::move(out));
         }});

    add(registry,
        {"get_checkpoint",
         "The checkpoint reached this play (`checkpoint`: `name`, `position`, `yaw`; null: none yet), how many "
         "times the player was put back (`respawns`), and where a respawn would put it now (`respawn_at`, `from`: "
         "`checkpoint`, the world's `start` (set_player_start), or where this play `began`; null while not "
         "playing or still being put down).",
         Json{{"type", "object"}, {"additionalProperties", false}},
         true,
         [&state](const Json&, CommandContext&) {
             if (state.checkpoints == nullptr) return CommandResult::failure("play is not available");
             return CommandResult::success(report(state));
         }});

    add(registry,
        {"respawn",
         "While playing, puts the player back at the last checkpoint (set_checkpoint); with none, at the world's "
         "player start (set_player_start), else where this play began: standing still, off any wall or carrier, "
         "looking the way the checkpoint says, as travel_player puts it (the world there waited for; a game shows "
         "its loading screen meanwhile). The view fades in from black over `fade` seconds (default 0.6, 0: none). "
         "For a zone under the map (`set_trigger` with `on_enter` respawn: falling out of the world), a use "
         "point, a key or a game's own rules; the pause menu has it as a button. Refused while a menu or the "
         "loading screen is up. The world is not put back (use load_game for that). Returns get_checkpoint.",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"properties", {{"fade", {{"type", "number"}, {"minimum", 0}, {"maximum", CheckpointState::k_most_fade}}}}}},
         false,
         [&state](const Json& args, CommandContext&) {
             if (state.checkpoints == nullptr || state.play == nullptr) return CommandResult::failure("play is not available");
             if (state.menus != nullptr && state.menus->menu() != GameMenus::Menu::none) {
                 return CommandResult::failure("a menu or the loading screen is up: respawn once play goes on");
             }
             if (std::string why = respawn_player(state, args.value("fade", CheckpointState::k_default_fade)); !why.empty()) {
                 return CommandResult::failure(std::move(why));
             }
             return CommandResult::success(report(state));
         }});
}

} // namespace giant::editor
