// ride, dismount, get_ride (ride_state.h); order, get_orders (order_state.h): riding a giant
// and telling it what to do. View state, not undoable.
#include "editor_commands.h"
#include "follower_state.h"
#include "hand_state.h"
#include "kick_state.h"
#include "order_state.h"
#include "physics_state.h"
#include "play_state.h"
#include "ride_state.h"
#include "walker_state.h"

#include "giant/core/assert.h"

#include <string>
#include <utility>

namespace giant::editor {

namespace {

using ai::CommandContext;
using ai::CommandResult;
using ai::Json;

void add(ai::CommandRegistry& registry, ai::CommandDesc desc) {
    const bool added = registry.add(std::move(desc));
    GIANT_ASSERT(added, "a ride command is registered twice");
}

Json id_schema() { return {{"type", "integer"}, {"minimum", 1}, {"maximum", 9007199254740991.0}}; }

Json point_schema() {
    return {{"type", "array"}, {"minItems", 3}, {"maxItems", 3}, {"items", {{"type", "number"}, {"minimum", -1e8}, {"maximum", 1e8}}}};
}

Json point_json(const DVec3& p) { return Json::array({p.x, p.y, p.z}); }

bool read_point(const Json& j, DVec3& out) {
    if (!j.is_array() || j.size() != 3 || !j[0].is_number() || !j[1].is_number() || !j[2].is_number()) return false;
    out = {j[0].get<double>(), j[1].get<double>(), j[2].get<double>()};
    return true;
}

// False: not "left" or "right".
bool read_side(const Json& args, std::optional<usize>& side) {
    if (!args.contains("shoulder")) return true;
    if (args["shoulder"] != "left" && args["shoulder"] != "right") return false;
    side = args["shoulder"] == "left" ? 0u : 1u;
    return true;
}

Json ride_json(const RideState& rides) {
    const RideState::Ride* r = rides.riding();
    if (r == nullptr) return Json{{"riding", false}};
    Json out = {{"riding", true},
                {"id", r->entity},
                {"shoulder", r->side == 0 ? "left" : "right"},
                {"stage", RideState::to_string(r->stage)},
                {"steer", r->steer},
                {"steered", r->steered},
                {"size", r->size}};
    if (r->seat_known) out["seat"] = {{"at", point_json(r->seat_at)}, {"wide", r->seat_wide}, {"solid", r->seat_made}};
    if (!r->why.empty()) out["why"] = r->why;
    return out;
}

Json order_json(const OrderState::Order& o) {
    Json out = {{"id", o.entity}, {"order", OrderState::to_string(o.kind)}, {"state", OrderState::to_string(o.state)}, {"speed", o.speed}};
    if (o.to) out["to"] = point_json(*o.to);
    if (o.kind == OrderState::Kind::ride) {
        if (o.side) out["shoulder"] = *o.side == 0 ? "left" : "right";
        out["steer"] = o.steer;
    }
    if (o.kind == OrderState::Kind::come || o.kind == OrderState::Kind::pick_up || o.kind == OrderState::Kind::ride) {
        out["apart"] = o.apart;
        out["within"] = o.within;
        out["tries"] = o.tries;
    }
    if (!o.why.empty()) out["why"] = o.why;
    return out;
}

Json orders_json(const OrderState& orders) {
    Json list = Json::array();
    for (const OrderState::Order& o : orders.orders()) list.push_back(order_json(o));
    return {{"orders", std::move(list)}, {"max", OrderState::k_max_orders}};
}

} // namespace

std::optional<RideState::Around> rides_around(EditorState& state) {
    const auto hands = hands_around(state);
    if (!hands || state.rides == nullptr) return std::nullopt;
    return RideState::Around{*hands, *state.hands, state.walkers};
}

void connect_orders(EditorState& state) {
    if (state.rides == nullptr) return;
    // (Who rides does not steer one that walks by an order.)
    // (One kicking stands on one leg: it is not steered off it.)
    state.rides->ordered = [&state](world::EntityId id) {
        return (state.orders != nullptr && state.orders->walking(id)) || (state.kicks != nullptr && state.kicks->find(id) != nullptr);
    };
}

void register_ride_commands(ai::CommandRegistry& registry, EditorState& state) {
    add(registry,
        {"ride",
         "Sets the player on a character's shoulder, while simulating and playing, at whatever size it is: "
         "from its hand (pick_up first: the hand that holds them is brought by its shoulder, then they are "
         "lifted across), or from wherever they stand on it (a limb climbed: set_limbs). They stand level on "
         "a seat over the shoulder (`shoulder`: left or right; left out: the side of the hand that holds "
         "them, else the one nearer where they stand) and are carried as it walks, turns and grows; a shoulder too narrow seats nobody "
         "(about three times a person's size and up). While riding the player's own keys walk it (`steer`, "
         "default true): forward is where the player looks, sprint runs, let go of it stops; an order that "
         "walks it (order) has it first. One rides at once. The order `ride` does all of it from the ground "
         "(it comes, picks the player up, sets them on). View state, not undoable: game saves keep who is "
         "ridden; stopping the simulation lets go. Returns the ride as get_ride gives it.",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"required", Json::array({"id"})},
              {"properties",
               {{"id", id_schema()},
                {"shoulder", {{"type", "string"}, {"enum", Json::array({"left", "right"})}}},
                {"steer", {{"type", "boolean"}}}}}},
         false,
         [&state](const Json& args, CommandContext&) {
             const auto around = rides_around(state);
             if (!around) return CommandResult::failure("riding is not available");
             std::optional<usize> side;
             if (!read_side(args, side)) return CommandResult::failure("`shoulder` is left or right");
             if (args.contains("steer") && !args["steer"].is_boolean()) return CommandResult::failure("`steer` is true or false");
             const std::string why = state.rides->ride(*around, args["id"].get<world::EntityId>(), side,
                                                       args.value("steer", true));
             if (!why.empty()) return CommandResult::failure(why);
             return CommandResult::success(ride_json(*state.rides));
         }});
    add(registry,
        {"dismount",
         "Who rides (ride) gets off. `to` \"hand\" (the default): its hand comes by its shoulder and takes "
         "them, then holds them before its chest as pick_up leaves them (put_down lays them on the ground; "
         "the order `put_down` does both); `to` \"shoulder\": they are let go where they stand, free to walk "
         "and climb down its limbs (refused while its hand has them or is taking them). View state.",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"properties", {{"to", {{"type", "string"}, {"enum", Json::array({"hand", "shoulder"})}}}}}},
         false,
         [&state](const Json& args, CommandContext&) {
             const auto around = rides_around(state);
             if (!around) return CommandResult::failure("riding is not available");
             if (args.contains("to") && args["to"] != "hand" && args["to"] != "shoulder") {
                 return CommandResult::failure("`to` is \"hand\" or \"shoulder\"");
             }
             const std::string why = state.rides->dismount(*around, !args.contains("to") || args["to"] == "hand");
             if (!why.empty()) return CommandResult::failure(why);
             return CommandResult::success(ride_json(*state.rides));
         }});
    add(registry,
        {"get_ride",
         "Who the player rides (ride): `riding` (false: nobody), the character's `id`, which `shoulder`, the "
         "`stage` (handing: its hand brings them by its shoulder; mounting: lifted across; riding; leaving: "
         "its hand comes for them), whether the player's keys `steer` it and it is `steered` now, its "
         "`size`, the `seat` (`at`: the middle of its top, where one stands; `wide`; `solid`), and `why` "
         "the last thing asked did not happen.",
         Json{{"type", "object"}, {"additionalProperties", false}},
         true,
         [&state](const Json&, CommandContext&) {
             const auto around = rides_around(state);
             if (!around) return CommandResult::failure("riding is not available");
             state.rides->current(*around);
             return CommandResult::success(ride_json(*state.rides));
         }});
    add(registry,
        {"order",
         "Tells a character what to do with the player, while simulating, at whatever size it is; it works "
         "the order through over the frames it takes (get_orders says how far it is). `order`: \"stay\" (it "
         "stands where it is; one that follows waits), \"come\" (it walks to within its hand's reach of the "
         "player, faces them and stays), \"go\" (it walks `to` [x, y, z] and stays there, the player aboard "
         "or not), \"pick_up\" (it comes, lays its hand by the player, takes them and holds them before its "
         "chest), \"ride\" (it picks them up if they are not on it and sets them on its `shoulder`, left or "
         "right; `steer` as ride), \"put_down\" (it takes them off its shoulder into its hand if they ride, "
         "lays the hand on the ground, at `to` when given, and takes it back once they step off), \"follow\" "
         "(its order is dropped and it follows the player: follow, as it followed before or by the "
         "defaults), \"none\" (its order is dropped). How near it comes is its own reach at the size it "
         "has, nearer each time its hand falls short; a player who walks off while it reaches is come to "
         "again; one that cannot be done fails with `why` (8 tries, about a minute not walking, or stopped "
         "short three times over; its hand's moves add 12 s by the root of its size) and what it was doing "
         "is stopped; pick_up and ride are refused while another character has the player. `speed`: m/s at the "
         "scene's size it walks at (default 1.4; a grown one is faster by the root of its size). At most 16 "
         "orders at once. A new order takes the place of the one it had. View state, not undoable, not "
         "saved. Returns the order as get_orders lists it.",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"required", Json::array({"id", "order"})},
              {"properties",
               {{"id", id_schema()},
                {"order",
                 {{"type", "string"},
                  {"enum", Json::array({"stay", "come", "go", "pick_up", "ride", "put_down", "follow", "none"})}}},
                {"to", point_schema()},
                {"shoulder", {{"type", "string"}, {"enum", Json::array({"left", "right"})}}},
                {"steer", {{"type", "boolean"}}},
                {"speed", {{"type", "number"}, {"minimum", 0.1}, {"maximum", 20}}}}}},
         false,
         [&state](const Json& args, CommandContext&) {
             const auto rides = rides_around(state);
             if (!rides || state.orders == nullptr || state.walkers == nullptr) return CommandResult::failure("orders are not available");
             const OrderState::Around around{*rides, *state.rides};
             const world::EntityId id = args["id"].get<world::EntityId>();
             if (!args["order"].is_string()) return CommandResult::failure("`order` is a name");
             const std::string name = args["order"].get<std::string>();
             state.orders->current(around);
             if (name == "none" || name == "follow") {
                 const bool had = state.orders->drop(around, id);
                 if (name == "none") {
                     if (!had) return CommandResult::failure("entity " + std::to_string(id) + " has no order");
                     return CommandResult::success(Json{{"id", id}, {"order", "none"}});
                 }
                 if (state.followers == nullptr || state.physics == nullptr) return CommandResult::failure("following is not available");
                 state.followers->current(state.scene, *state.physics);
                 const FollowerState::Follower* was = state.followers->find(id);
                 if (was == nullptr || was->leader != 0) {
                     const std::string why = state.followers->follow(state.scene, *state.physics, id, 0,
                                                                     was != nullptr ? was->settings : FollowerState::Settings{});
                     if (!why.empty()) return CommandResult::failure(why);
                 }
                 return CommandResult::success(Json{{"id", id}, {"order", "follow"}});
             }
             const auto kind = OrderState::kind_of(name);
             if (!kind) return CommandResult::failure("`order` is stay, come, go, pick_up, ride, put_down, follow or none");
             OrderState::Give give;
             give.kind = *kind;
             if (args.contains("to")) {
                 DVec3 to{};
                 if (!read_point(args["to"], to)) return CommandResult::failure("`to` is [x, y, z]");
                 give.to = to;
             }
             if (!read_side(args, give.side)) return CommandResult::failure("`shoulder` is left or right");
             if (args.contains("steer") && !args["steer"].is_boolean()) return CommandResult::failure("`steer` is true or false");
             give.steer = args.value("steer", true);
             if (args.contains("speed") && !args["speed"].is_number()) return CommandResult::failure("`speed` is a number");
             if (args.contains("speed")) give.speed = args["speed"].get<float>();
             const std::string why = state.orders->give(around, id, give);
             if (!why.empty()) return CommandResult::failure(why);
             return CommandResult::success(order_json(*state.orders->find(id)));
         }});
    add(registry,
        {"get_orders",
         "The orders given (order): each character's `id`, its `order`, its `state` (walking; reaching: "
         "its hand is down for the player or lifting them; mounting: they are being set on its shoulder; "
         "lowering; staying; done; failed, with `why`), `speed`, `to` when it has one, for `ride` its "
         "`shoulder` and `steer`, and for one that "
         "comes to the player how far `apart` they are, how near it comes (`within`, metres) and its "
         "`tries`; and `max`.",
         Json{{"type", "object"}, {"additionalProperties", false}},
         true,
         [&state](const Json&, CommandContext&) {
             const auto rides = rides_around(state);
             if (!rides || state.orders == nullptr) return CommandResult::failure("orders are not available");
             state.orders->current(OrderState::Around{*rides, *state.rides});
             return CommandResult::success(orders_json(*state.orders));
         }});
}

} // namespace giant::editor
