// Hand commands: a character reaching down, offering a hand, picking the
// player up, carrying and putting them down (hand_state.h). View state,
// not undoable.
#include "animation_state.h"
#include "editor_commands.h"
#include "hand_state.h"
#include "physics_state.h"
#include "play_state.h"

#include "giant/core/assert.h"

#include <optional>
#include <string>
#include <utility>

namespace giant::editor {

namespace {

using ai::CommandContext;
using ai::CommandResult;
using ai::Json;

void add(ai::CommandRegistry& registry, ai::CommandDesc desc) {
    const bool added = registry.add(std::move(desc));
    GIANT_ASSERT(added, "hand command could not be registered");
}

Json id_schema() { return {{"type", "integer"}, {"minimum", 1}, {"maximum", 9007199254740991.0}}; }

Json point_schema() {
    return {{"type", "array"}, {"minItems", 3}, {"maxItems", 3}, {"items", {{"type", "number"}, {"minimum", -1e8}, {"maximum", 1e8}}}};
}

Json point_json(const DVec3& p) { return Json::array({p.x, p.y, p.z}); }

Json hand_json(const HandState::Hand& h) {
    Json out = {{"id", h.entity},
                {"hand", h.side == 0 ? "left" : "right"},
                {"stage", HandState::to_string(h.stage)},
                {"to", point_json(h.to)},
                {"seconds", h.seconds},
                {"carrying", h.carrying},
                {"taking", h.taking || h.take_next},
                {"size", h.size},
                {"reach", h.reach},
                {"short_by", h.short_by}};
    if (h.palm_known) {
        out["palm"] = {{"at", point_json(h.palm_at)}, {"long", h.palm_long}, {"wide", h.palm_wide}, {"solid", h.palm_made}};
    }
    if (h.in_the_way) out["in_the_way"] = true;
    if (!h.why.empty()) out["why"] = h.why;
    return out;
}

Json hands_json(const HandState& hands) {
    Json list = Json::array();
    for (const auto& [id, h] : hands.hands()) list.push_back(hand_json(h));
    return {{"hands", std::move(list)}, {"max", HandState::k_max_hands}};
}

bool read_point(const Json& j, DVec3& out) {
    if (!j.is_array() || j.size() != 3 || !j[0].is_number() || !j[1].is_number() || !j[2].is_number()) return false;
    out = {j[0].get<double>(), j[1].get<double>(), j[2].get<double>()};
    return true;
}

} // namespace

std::optional<HandState::Around> hands_around(EditorState& state) {
    if (state.hands == nullptr || state.physics == nullptr || state.animation == nullptr || state.meshes == nullptr) {
        return std::nullopt;
    }
    return HandState::Around{state.scene, *state.physics, *state.animation, *state.meshes, state.growth, state.walkers, state.play};
}

void register_hand_commands(ai::CommandRegistry& registry, EditorState& state) {
    add(registry,
        {"offer_hand",
         "A character (a skinned mesh whose joints are named as Mixamo's, Unreal's or Character Creator's are) "
         "reaches down and lays a hand palm up on the ground, at whatever size it is, while simulating (simulate "
         "on first): it bows and crouches as far as that takes, its feet where they stood, with no clip of "
         "reaching (its own clips play on underneath). `to`: a point [x, y, z] on the ground where its wrist "
         "lies, or \"player\" (the default): its fingertips just short of where the player stands (the ground "
         "under them, if they are in the air). `hand`: left or right (default: the nearer, or the one it "
         "reaches with). `seconds`: each of its moves takes (default 1.2 times the root of its size). It must "
         "be near enough: the error says how far its hand reaches at its size, about 0.6 of its height "
         "(walk_to brings it nearer; one that follows comes that near with `distance` 0.3, not at the default "
         "1). Once it lies there (`stage` offered) its palm is solid (not while the player stands where it "
         "lies): the player can walk or climb onto it; pick_up lifts them. Told again, it reaches for the new place with the same "
         "hand. At most 16 reach at once, one hand each. View state, not undoable: game saves keep it; "
         "stopping the simulation, hiding it, or its falling as a ragdoll lets go. Returns the hand as "
         "get_hands lists it.",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"required", Json::array({"id"})},
              {"properties",
               {{"id", id_schema()},
                {"to", {{"oneOf", Json::array({point_schema(), Json{{"type", "string"}, {"enum", Json::array({"player"})}}})}}},
                {"hand", {{"type", "string"}, {"enum", Json::array({"left", "right"})}}},
                {"seconds", {{"type", "number"}, {"minimum", 0.1}, {"maximum", 60}}}}}},
         false,
         [&state](const Json& args, CommandContext&) {
             const auto around = hands_around(state);
             if (!around) return CommandResult::failure("hands are not available");
             const world::EntityId id = args["id"].get<world::EntityId>();
             std::optional<usize> side;
             if (args.contains("hand")) {
                 if (args["hand"] != "left" && args["hand"] != "right") return CommandResult::failure("`hand` is left or right");
                 side = args["hand"] == "left" ? 0u : 1u;
             }
             if (args.contains("seconds") && !args["seconds"].is_number()) return CommandResult::failure("`seconds` is a number");
             const float seconds = args.contains("seconds") ? args["seconds"].get<float>() : 0.0f;
             std::string why;
             if (args.contains("to") && !args["to"].is_string()) {
                 DVec3 to{};
                 if (!read_point(args["to"], to)) return CommandResult::failure("`to` is [x, y, z], or \"player\"");
                 why = state.hands->offer(*around, id, to, false, 0.0f, side, seconds);
             } else {
                 if (args.contains("to") && args["to"] != "player") return CommandResult::failure("`to` is [x, y, z], or \"player\"");
                 why = state.hands->offer_to_player(*around, id, side, seconds);
             }
             if (!why.empty()) return CommandResult::failure(why);
             return CommandResult::success(hand_json(*state.hands->find(id)));
         }});
    add(registry,
        {"pick_up",
         "A character picks the player up (`what`: \"player\", the default and all there is yet) and holds "
         "them before its chest on its open palm, where they ride as it stands, walks or grows: with a hand "
         "already offered (offer_hand) it takes the player standing on its palm, or lifts them onto it from "
         "beside it (within about its palm's length; up, then over, half a second to three by how far), then lifts; with none down it lays "
         "one by the player first (as offer_hand to \"player\") and takes them once it lies there. Its palm "
         "must be longer and wider than the player (about eight times a person's size: grow first); if not, "
         "or the player is too far from it, the hand stays offered and says `why`. The player is let go "
         "wherever they are if play stops, they travel, or the character is hidden or falls. Returns the "
         "hand as get_hands lists it (`taking` while it has still to take them, then `carrying`).",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"required", Json::array({"id"})},
              {"properties", {{"id", id_schema()}, {"what", {{"type", "string"}, {"enum", Json::array({"player"})}}}}}},
         false,
         [&state](const Json& args, CommandContext&) {
             const auto around = hands_around(state);
             if (!around) return CommandResult::failure("hands are not available");
             if (args.contains("what") && args["what"] != "player") return CommandResult::failure("`what` is \"player\"");
             const world::EntityId id = args["id"].get<world::EntityId>();
             const std::string why = state.hands->pick_up(*around, id);
             if (!why.empty()) return CommandResult::failure(why);
             return CommandResult::success(hand_json(*state.hands->find(id)));
         }});
    add(registry,
        {"put_down",
         "A character holding its hand lifted (pick_up) lowers it to the ground and lets the player step off: "
         "`at` [x, y, z] (the ground where its wrist lies; out of its reach is an error), or left out: where "
         "it was offered if it still reaches there, else the ground before it. Once down the player is free "
         "(they stand on its palm); unless `withdraw` is false the hand is taken back once they have stepped "
         "off, or after 4 s. Returns the hand as get_hands lists it.",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"required", Json::array({"id"})},
              {"properties", {{"id", id_schema()}, {"at", point_schema()}, {"withdraw", {{"type", "boolean"}}}}}},
         false,
         [&state](const Json& args, CommandContext&) {
             const auto around = hands_around(state);
             if (!around) return CommandResult::failure("hands are not available");
             const world::EntityId id = args["id"].get<world::EntityId>();
             DVec3 at{};
             if (args.contains("at") && !read_point(args["at"], at)) return CommandResult::failure("`at` is [x, y, z]");
             const bool withdraw = !args.contains("withdraw") || args["withdraw"].get<bool>();
             const std::string why = state.hands->put_down(*around, id, args.contains("at") ? &at : nullptr, withdraw);
             if (!why.empty()) return CommandResult::failure(why);
             return CommandResult::success(hand_json(*state.hands->find(id)));
         }});
    add(registry,
        {"withdraw_hand",
         "A character takes back the hand it offered (offer_hand), over its `seconds`, to what its clips give; "
         "its palm is solid no more at once. One holding the player is refused (put_down first). View state.",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"required", Json::array({"id"})},
              {"properties", {{"id", id_schema()}}}},
         false,
         [&state](const Json& args, CommandContext&) {
             const auto around = hands_around(state);
             if (!around) return CommandResult::failure("hands are not available");
             const world::EntityId id = args["id"].get<world::EntityId>();
             const std::string why = state.hands->withdraw(*around, id);
             if (!why.empty()) return CommandResult::failure(why);
             return CommandResult::success(hand_json(*state.hands->find(id)));
         }});
    add(registry,
        {"get_hands",
         "The hands reaching (offer_hand, pick_up): each character's `id`, which `hand`, its `stage` (reaching "
         "down, offered on the ground, lifting, holding before its chest, lowering, withdrawing), where its "
         "wrist lies offered (`to`), its moves' `seconds`, whether it is `carrying` the player or still "
         "`taking` them, its `size`, how far from its feet it can lay a hand at that size (`reach`, metres), "
         "how far its wrist is from where it should lie (`short_by`), its `palm` once it lies or is lifted "
         "(`at`: the middle of its top, where one stands; `long`, `wide`; `solid`: false while the player "
         "stands `in_the_way`, where it lies), and `why` it did not take the player when it did not; and "
         "`max`.",
         Json{{"type", "object"}, {"additionalProperties", false}},
         true,
         [&state](const Json&, CommandContext&) {
             const auto around = hands_around(state);
             if (!around) return CommandResult::failure("hands are not available");
             state.hands->current(*around);
             return CommandResult::success(hands_json(*state.hands));
         }});
}

} // namespace giant::editor
