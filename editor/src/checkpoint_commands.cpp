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
             {"falls", c.falls()},
             {"respawn_at", nullptr},
             {"from", nullptr}};
    if (const std::optional<CheckpointState::Place> to = c.place(state)) {
        out["respawn_at"] = place_json(to->at);
        out["from"] = to->from;
    }
    return out;
}

Json fall_limit_report(const EditorState& state) {
    const std::optional<world::FallLimit>& f = state.scene.fall_limit;
    Json out{{"set", f.has_value()}, {"falls", state.checkpoints != nullptr ? state.checkpoints->falls() : 0u}};
    if (f) {
        out["height"] = f->height;
        out["fade"] = f->fade_seconds;
    }
    return out;
}

} // namespace

void register_checkpoint_commands(ai::CommandRegistry& registry, EditorState& state) {
    add(registry,
        {"set_checkpoint",
         "While playing, marks a place as reached: `respawn` (and the pause menu's Respawn) puts the player back "
         "there. For a trigger zone's `on_enter`, a use point's action or a key (`bind_key`). `position` ([x, y, z]: "
         "where the player's eyes would be, so a point over the place) and `yaw` (degrees, kept as -180 to 180: the "
         "way it looks when put back): give both for a zone, so the player comes back in a good spot facing the "
         "right way. Left out, where the player stands and looks now; in the air, on a wall or carried, where it "
         "last stood on ground this play (refused if it has not stood yet). `name` (optional, at most 128 bytes) "
         "tells checkpoints apart: set again under the name it has with no `position` or `yaw`, nothing changes "
         "and nothing is said (a zone walked into twice; with no name every entry is a new one). The last one set "
         "is the one held: walking back through an earlier zone makes that the checkpoint again. `toast` (default "
         "true) says \"Checkpoint reached\" in the player's language when it is a new one. `clear` true (alone) "
         "forgets it (a respawn then goes to the world's start). Kept by game saves (a zone that lists "
         "set_checkpoint before save_game saves it; loading that save runs the zone the player stands in again); "
         "forgotten when play stops. Returns get_checkpoint with `changed`.",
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
             const std::string name = args.value("name", std::string());
             const bool placed = args.contains("position");
             if (placed) {
                 const Json& p = args["position"];
                 c.position = {p[0].get<double>(), p[1].get<double>(), p[2].get<double>()};
                 c.yaw_degrees = state.play->yaw();
             } else if (state.checkpoints->held(name) && !args.contains("yaw")) {
                 // The one it has, where the player stands again: nothing changes (and nothing is asked of where it stands).
                 Json out = report(state);
                 out["changed"] = false;
                 return CommandResult::success(std::move(out));
             } else {
                 // (The one it has, turned: its place stays.)
                 const std::optional<Checkpoint> stands =
                     state.checkpoints->held(name) ? state.checkpoints->reached() : state.checkpoints->standing(state);
                 if (!stands) {
                     return CommandResult::failure("the player has not stood on ground yet this play (in the air, on a wall or "
                                                   "carried, a checkpoint is where it last stood): give a position");
                 }
                 c = *stands;
             }
             c.name = name;
             if (!std::isfinite(c.position.x) || !std::isfinite(c.position.y) || !std::isfinite(c.position.z) ||
                 std::abs(c.position.x) > k_world_reach || std::abs(c.position.y) > k_world_reach || std::abs(c.position.z) > k_world_reach) {
                 return CommandResult::failure("position is no place (numbers within 100,000 km)");
             }
             float yaw = args.contains("yaw") ? args["yaw"].get<float>() : c.yaw_degrees;
             if (!std::isfinite(yaw)) yaw = 0.0f;
             yaw = std::remainder(yaw, 360.0f); // -180 to 180
             c.yaw_degrees = yaw;
             const bool changed = state.checkpoints->reach(c, placed || args.contains("yaw"));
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
         "times the player was put back (`respawns`; `falls`: how many of them for falling under the world's "
         "fall limit, set_fall_limit, since this play began or was loaded), and where a respawn would put it now (`respawn_at`, `from`: "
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
         "player start (set_player_start), else where this play began: standing still, off any wall, carrier or "
         "ride, looking level the way the checkpoint says, as travel_player puts it. The view fades in from black "
         "over `fade` seconds (default 0.6, 0: none; not over a fade the game has standing from ui_fade). In a game, "
         "from more than 64 m off the loading screen stands instead while the world there comes in. "
         "For a use point, a key, a zone (`set_trigger` with `on_enter` respawn) or a game's own rules; the pause "
         "menu has it as a button. Falling out of the world needs no zone: set_fall_limit. Refused while a menu or the "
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

    add(registry,
        {"set_fall_limit",
         "Falling out of the world: while the world is played, a player whose feet come under `height` (metres, "
         "the world's y; left out: 100 m under the view now, while playing under the player's feet) is put back as "
         "`respawn` does (the last checkpoint, else the world's start, else where the play began), the view fading "
         "in from black over `fade` seconds (default 0.6, 0: none). Off a map's edge, through a hole, thrown out: "
         "one number covers the whole world, where a zone under the map covers only where it lies. A checkpoint "
         "that itself lies under the limit: the player put there falls on, and is put back again only once it "
         "has been over the limit. While a menu, the loading screen or photo mode is up it waits. `fade` alone keeps "
         "the height set, `height` alone the fade. Only the player: walkers "
         "and bodies that fall out of the world are seen to by themselves, 200 m under the lowest ground there "
         "was (get_physics' `fall_floor`, get_walker's `fell`). `clear` true (alone) takes the limit away (the default: none). Saved with the "
         "scene or world. Undoable. Returns get_fall_limit's report.",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"properties",
               {{"height", {{"type", "number"}}},
                {"fade", {{"type", "number"}, {"minimum", 0}, {"maximum", CheckpointState::k_most_fade}}},
                {"clear", {{"type", "boolean"}}}}}},
         false,
         [&state](const Json& args, CommandContext& context) {
             std::optional<world::FallLimit> to;
             if (!args.value("clear", false)) {
                 world::FallLimit f;
                 if (state.scene.fall_limit) f = *state.scene.fall_limit; // (a fade alone keeps the height)
                 if (args.contains("height")) {
                     f.height = args["height"].get<double>();
                 } else if (!state.scene.fall_limit) {
                     if (args.contains("existing")) return CommandResult::failure("the limit is gone"); // (again_with below)
                     const bool playing = state.play != nullptr && state.play->playing();
                     const std::optional<sim::CharacterState> c = playing ? state.play->player() : std::nullopt;
                     f.height = (c ? c->position.y : state.camera.position.y) - 100.0;
                 }
                 if (!std::isfinite(f.height) || std::abs(f.height) > k_world_reach) {
                     return CommandResult::failure("height is no place (a number within 100,000 km)");
                 }
                 if (args.contains("fade")) f.fade_seconds = args["fade"].get<float>();
                 if (!std::isfinite(f.fade_seconds)) return CommandResult::failure("fade is no number");
                 to = f;
             } else if (args.contains("height") || args.contains("fade")) {
                 return CommandResult::failure("clear takes the limit away: give it alone");
             }
             const std::optional<world::FallLimit> before = state.scene.fall_limit;
             if (to == before) return CommandResult::success(fall_limit_report(state)); // (nothing to undo)
             const auto put = [&state](const std::optional<world::FallLimit>& limit) { state.scene.fall_limit = limit; };
             put(to);
             if (to && !args.contains("height")) {
                 Json filled = args;
                 if (before) filled["existing"] = true; // (the game's own goes with the game)
                 else filled["height"] = to->height; // (from where the player was)
                 context.again_with(std::move(filled));
             }
             context.record(whole_change(state, "fall limit", [put, before] { put(before); }, [put, to] { put(to); }));
             return CommandResult::success(fall_limit_report(state));
         }});

    add(registry,
        {"get_fall_limit",
         "How far down the player may fall while the world is played (set_fall_limit): `set`, and when set "
         "`height` and `fade`; `falls`: how often this play's player was put back for it.",
         Json{{"type", "object"}, {"additionalProperties", false}},
         true,
         [&state](const Json&, CommandContext&) { return CommandResult::success(fall_limit_report(state)); }});
}

} // namespace giant::editor
