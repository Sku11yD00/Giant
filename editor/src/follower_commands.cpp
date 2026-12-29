// Follower commands: entities that follow the player, or another entity,
// at whatever size they are (follower_state.h). View state, not undoable.
#include "editor_commands.h"
#include "follower_state.h"
#include "game_saves.h"
#include "hand_state.h"
#include "kick_state.h"
#include "order_state.h"
#include "ride_state.h"
#include "physics_state.h"
#include "play_state.h"
#include "ragdoll_state.h"
#include "walker_state.h"

#include "giant/core/assert.h"

#include <string>

namespace giant::editor {

namespace {

using ai::CommandContext;
using ai::CommandResult;
using ai::Json;

void add(ai::CommandRegistry& registry, ai::CommandDesc desc) {
    const bool added = registry.add(std::move(desc));
    GIANT_ASSERT(added, "follower command could not be registered");
}

Json id_schema() { return {{"type", "integer"}, {"minimum", 1}, {"maximum", 9007199254740991.0}}; }

Json follower_json(const FollowerState::Follower& f) {
    Json out = {{"id", f.entity},
                {"leader", f.leader != 0 ? Json(f.leader) : Json("player")},
                {"distance", f.settings.distance},
                {"speed", f.settings.speed},
                {"run_speed", f.settings.run_speed},
                {"run_from", f.settings.run_from},
                {"back_off", f.settings.back_off},
                {"state", FollowerState::to_string(f.state)},
                {"running", f.running},
                {"apart", f.apart},
                {"stands_off", f.stand},
                {"plans", f.plans}};
    if (!f.why.empty()) out["why"] = f.why;
    return out;
}

Json followers_json(const FollowerState& followers) {
    Json list = Json::array();
    for (const FollowerState::Follower& f : followers.followers()) list.push_back(follower_json(f));
    return {{"followers", std::move(list)},
            {"max", FollowerState::k_max_followers},
            {"plans", followers.plans()},
            {"plans_per_second", FollowerState::k_plans_per_second},
            {"replan_seconds", FollowerState::k_replan_seconds}};
}

// Who the player is now (none: nobody plays).
bool player_of(const EditorState& state, FollowerState::Leader& out) {
    if (state.play == nullptr || !state.play->playing()) return false;
    const auto p = state.play->player();
    if (!p) return false;
    out.feet = p->position;
    out.radius = state.play->settings().body.radius;
    return true;
}

} // namespace

void connect_followers(EditorState& state) {
    if (state.physics == nullptr || state.walkers == nullptr || state.followers == nullptr) return;
    // (A ragdoll, one a loading game has still to put back where it was, or one reaching is not sent walking.)
    state.followers->busy = [&state](world::EntityId id) {
        if (state.saves != nullptr && state.saves->holds(id)) return true;
        // (One with a hand down, or holding its leader before its chest, does not walk off or back away.)
        if (state.hands != nullptr && state.hands->find(id) != nullptr) return true;
        if (state.kicks != nullptr && state.kicks->find(id) != nullptr) return true; // (it stands on one leg)
        // (Nor one told what to do, or ridden: who rides it steers it.)
        if (state.orders != nullptr && state.orders->busy(id)) return true;
        if (state.rides != nullptr && state.rides->rides(id)) return true;
        // (Nor one the player stands on: it would back away from under them.)
        if (state.play != nullptr && state.play->playing()) {
            if (const auto p = state.play->player(); p && p->on_ground && p->ground != sim::k_no_body &&
                                                     state.physics->entity_of(p->ground) == id) {
                return true;
            }
        }
        return state.ragdolls != nullptr && state.ragdolls->current(state.scene) && state.ragdolls->find(id) != nullptr;
    };
    // With each fixed step run by hand (step_physics), before the walkers are steered.
    state.physics->before_fixed_step = [&state, before = std::move(state.physics->before_fixed_step)](double seconds) {
        FollowerState::Leader player;
        const bool playing = player_of(state, player);
        state.followers->update(state.scene, *state.physics, *state.walkers, playing ? &player : nullptr, seconds);
        if (before) before(seconds);
    };
}

void register_follower_commands(ai::CommandRegistry& registry, EditorState& state) {
    add(registry,
        {"follow",
         "Tells an entity to follow the player, or another entity (`leader`: its id; left out or \"player\": "
         "the player), while simulating (simulate on first), at whatever size it is. It walks as walk_to "
         "sends one (body \"none\"; one grown walks at its size, faster by the root of it, and strides when "
         "wide), sent again as its leader moves without stopping. It stands off from its leader by its own "
         "width, its leader's, and `distance` metres for each time its size (default 1: a hundred-metre "
         "giant keeps a hundred times a person's distance, and does not put her feet down on who she "
         "follows), walks at `speed` (m/s at the scene's size, default 1.4) once its leader is a third "
         "further than that, runs at `run_speed` (default 4) when further than `run_from` times it (default "
         "3), backs off when its leader is inside 0.6 of where it stands off (unless `back_off` is false: "
         "one that grew where it stood, a leader that walked up to it), and standing turns to face its "
         "leader. Others in its way: it stays as near as it gets until its leader moves. While nobody "
         "plays, its leader is not in, or it is a ragdoll, it waits. Telling one that follows again changes "
         "who or how. At most 64 follow; each asks for its way again at most every half second, 16 ways a "
         "second over all. View state, not "
         "undoable: game saves keep who follows whom; stopping the simulation lets all go. Returns the "
         "follower as get_followers lists it.",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"required", Json::array({"id"})},
              {"properties",
               {{"id", id_schema()},
                {"leader", {{"oneOf", Json::array({id_schema(), Json{{"type", "string"}, {"enum", Json::array({"player"})}}})}}},
                {"distance", {{"type", "number"}, {"minimum", 0.25}, {"maximum", 100}}},
                {"back_off", {{"type", "boolean"}}},
                {"speed", {{"type", "number"}, {"minimum", 0.1}, {"maximum", 20}}},
                {"run_speed", {{"type", "number"}, {"minimum", 0.1}, {"maximum", 20}}},
                {"run_from", {{"type", "number"}, {"minimum", 1}, {"maximum", 100}}}}}},
         false,
         [&state](const Json& args, CommandContext&) {
             if (state.followers == nullptr || state.physics == nullptr || state.walkers == nullptr) {
                 return CommandResult::failure("following is not available");
             }
             const world::EntityId id = args["id"].get<world::EntityId>();
             if (args.contains("leader") && !args["leader"].is_number_unsigned() && args["leader"] != "player") {
                 return CommandResult::failure("`leader` is an entity's id, or \"player\"");
             }
             const world::EntityId leader =
                 args.contains("leader") && args["leader"].is_number() ? args["leader"].get<world::EntityId>() : 0;
             state.followers->current(state.scene, *state.physics);
             const FollowerState::Follower* was = state.followers->find(id);
             FollowerState::Settings s = was != nullptr ? was->settings : FollowerState::Settings{};
             if (args.contains("distance")) s.distance = args["distance"].get<float>();
             if (args.contains("speed")) s.speed = args["speed"].get<float>();
             if (args.contains("run_speed")) s.run_speed = args["run_speed"].get<float>();
             if (args.contains("run_from")) s.run_from = args["run_from"].get<float>();
             if (args.contains("back_off")) s.back_off = args["back_off"].get<bool>();
             const std::string why = state.followers->follow(state.scene, *state.physics, id, leader, s);
             if (!why.empty()) return CommandResult::failure(why);
             return CommandResult::success(follower_json(*state.followers->find(id)));
         }});
    add(registry,
        {"stop_following",
         "Tells a follower (follow) to follow no more: it stands where it is (still a walker: walk_to sends "
         "it on, stop_walker lets it go). View state.",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"required", Json::array({"id"})},
              {"properties", {{"id", id_schema()}}}},
         false,
         [&state](const Json& args, CommandContext&) {
             if (state.followers == nullptr) return CommandResult::failure("following is not available");
             const world::EntityId id = args["id"].get<world::EntityId>();
             if (!state.followers->stop(id)) return CommandResult::failure("entity " + std::to_string(id) + " is not following");
             // Walking still: no further than where it is.
             if (state.walkers != nullptr && state.walkers->current(state.scene)) {
                 const WalkerState::Walker* w = state.walkers->find(id);
                 if (w != nullptr && (w->phase == WalkerState::Phase::walking || w->phase == WalkerState::Phase::searching)) {
                     static_cast<void>(state.walkers->halt(id));
                 }
             }
             return CommandResult::success(Json{{"stopped", id}});
         }});
    add(registry,
        {"get_followers",
         "The followers (follow): each `id`, its `leader` (an id, or \"player\"), `distance`, `speed`, "
         "`run_speed`, `run_from`, `back_off`, its `state` (waiting, with `why`; beside its leader, or as near as it gets with others in its "
         "way; walking to it; lost, with `why`: it looks again after 2 s), `running`, how far `apart` they are over the ground and "
         "where it `stands_off` (metres), and the ways it has asked for (`plans`); and `max`, `plans` over "
         "all, `plans_per_second`, `replan_seconds`.",
         Json{{"type", "object"}, {"additionalProperties", false}},
         true,
         [&state](const Json&, CommandContext&) {
             if (state.followers == nullptr) return CommandResult::failure("following is not available");
             if (state.physics != nullptr) state.followers->current(state.scene, *state.physics);
             return CommandResult::success(followers_json(*state.followers));
         }});
}

} // namespace giant::editor
