// Kick commands: a character of any size kicking what stands before it
// (kick_state.h). View state, not undoable.
#include "editor_commands.h"
#include "audio_state.h"
#include "break_effects.h"
#include "kick_state.h"
#include "order_state.h"
#include "physics_state.h"

#include "giant/core/assert.h"

#include <cmath>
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
    GIANT_ASSERT(added, "kick command could not be registered");
}

Json id_schema() { return {{"type", "integer"}, {"minimum", 1}, {"maximum", 9007199254740991.0}}; }
Json point_json(const DVec3& p) { return Json::array({p.x, p.y, p.z}); }

Json kick_json(const KickState::Kick& k, bool over) {
    Json out = {{"id", k.entity},      {"number", k.number}, {"stage", over ? "done" : KickState::to_string(k.stage)},
                {"foot", k.side == 0 ? "left" : "right"}, {"at", point_json(k.at)}, {"power", k.power},
                {"hit", k.hit}};
    if (k.hit) {
        out["held"] = k.held;
        out["point"] = point_json(k.point);
        out["entity"] = k.entity_hit;
        out["piece"] = k.piece ? Json(*k.piece) : Json(nullptr);
        out["surface"] = world::to_string(k.surface);
        out["impulse"] = k.impulse;
        out["loosened"] = k.loosened;
    }
    if (k.speed > 0.0f) out["speed"] = k.speed;
    if (!k.why.empty()) out["why"] = k.why;
    return out;
}

} // namespace

std::optional<KickState::Around> kicks_around(EditorState& state) {
    const auto base = hands_around(state);
    if (!base || state.kicks == nullptr) return std::nullopt;
    return KickState::Around{*base, state.walkers};
}

float swing_loudness(float tall, float speed) {
    if (!std::isfinite(tall) || !(tall > 0.0f) || !std::isfinite(speed)) return 0.0f;
    // A person's leg is a breath of air at arm's length (as loud as its step, about), a giant's a gust
    // over the street; a quick one louder.
    const float fast = std::clamp(speed / (12.0f * std::sqrt(tall)), 0.25f, 4.0f);
    return std::min(0.3f * std::pow(std::min(tall, 1000.0f), 1.3f) * fast, 120.0f);
}

usize sound_kicks(EditorState& state) {
    if (state.kicks == nullptr || state.kicks->sounds().empty()) return 0;
    usize heard = 0;
    const std::optional<audio::SoundId> swing = state.audio != nullptr ? state.audio->find("swing") : std::nullopt;
    // (Turned up and down with what breaks: set_break_effects `sound`.)
    const float turned = state.break_effects != nullptr ? state.break_effects->settings.sound : 1.0f;
    if (swing && turned > 0.0f) {
        for (const KickState::Sound& s : state.kicks->sounds()) {
            const float loud = swing_loudness(s.tall, s.speed) * turned;
            if (state.audio->breaking(state.scene, state.physics, *swing, s.at, loud, AudioState::size_rate(s.tall), 0.5f)) ++heard;
        }
    }
    state.kicks->clear_sounds();
    return heard;
}

void register_kick_commands(ai::CommandRegistry& registry, EditorState& state) {
    if (state.kicks != nullptr) state.kicks->busy = [&state](world::EntityId id) { return state.orders != nullptr && state.orders->busy(id); };
    add(registry,
        {"kick",
         "While simulating, a character (a skinned mesh whose joints are named as Mixamo's, Unreal's or Character "
         "Creator's are) kicks, at whatever size it is: draws a leg back, swings it through and sets it down, with no "
         "clip of kicking (its own play on above). `at`: [x, y, z], where its foot is to land; or `target`: an entity (a "
         "building at about its knee's height); neither: what is before it. Too far off or not facing there, it walks up "
         "and turns first, unless `walk` is false (then it is an error). What its foot meets takes its leg's mass (a "
         "sixth of a body's: 14 kg for a person, by the cube of its height) times the foot's speed (about 12 m/s for a "
         "person, by the root of its height): a person breaks a window and marks nothing of brick; one twice as tall "
         "cracks a wall panel, or puts a foot through it; a giantess goes through a storey, and what stood on it comes "
         "down. What gives is gone through, what holds stops the foot. People where it lands are knocked over. `power` (0.125 to 4, default 1): times the foot's "
         "speed. `foot`: left or right (default: the nearer). One kick at a time each, 32 in all. View state, not undoable, "
         "not in saves. Returns the kick as get_kicks lists it; what came of it is in get_kicks `done` once it is over.",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"required", Json::array({"id"})},
              {"properties",
               {{"id", id_schema()},
                {"at", {{"type", "array"}, {"minItems", 3}, {"maxItems", 3}, {"items", {{"type", "number"}, {"minimum", -1e8}, {"maximum", 1e8}}}}},
                {"target", id_schema()},
                {"foot", {{"type", "string"}, {"enum", Json::array({"left", "right"})}}},
                {"power", {{"type", "number"}, {"minimum", KickState::k_least_power}, {"maximum", KickState::k_most_power}}},
                {"walk", {{"type", "boolean"}}}}}},
         false,
         [&state](const Json& args, CommandContext&) {
             const auto around = kicks_around(state);
             if (!around) return CommandResult::failure("kicks are not available");
             if (args.contains("at") && args.contains("target")) return CommandResult::failure("`at` or `target`, not both");
             KickState::Order order;
             if (args.contains("at")) {
                 const Json& p = args["at"];
                 if (!p.is_array() || p.size() != 3 || !p[0].is_number() || !p[1].is_number() || !p[2].is_number()) {
                     return CommandResult::failure("`at` is [x, y, z]");
                 }
                 order.at = DVec3{p[0].get<double>(), p[1].get<double>(), p[2].get<double>()};
             }
             if (args.contains("target")) order.target = args["target"].get<world::EntityId>();
             if (args.contains("foot")) order.side = args["foot"] == "left" ? 0u : 1u;
             order.power = args.value("power", 1.0f);
             order.walk = args.value("walk", true);
             const world::EntityId id = args["id"].get<world::EntityId>();
             state.physics->flush(state.scene);
             const std::string why = state.kicks->kick(*around, id, order);
             if (!why.empty()) return CommandResult::failure(why);
             return CommandResult::success(kick_json(*state.kicks->find(id), false));
         }});
    add(registry,
        {"get_kicks",
         "The kicks under way (kick), and the last 16 `done`, the newest last: each its `id`, `number`, `stage` (approaching, "
         "turning, winding, striking, recovering, done), `foot`, where it is aimed (`at`), `power`, whether its foot `hit` "
         "anything and then whether that `held` (stopped it), the `point`, `entity`, `piece` and `surface`, its first blow's "
         "`impulse` (N s) and the pieces the foot brought `loosened` (what its leg's limb bodies break besides, and what fell "
         "with them, is in get_physics); the fastest the foot went (`speed`, m/s); and `why` when it ended without kicking.",
         Json{{"type", "object"}, {"additionalProperties", false}},
         true,
         [&state](const Json&, CommandContext&) {
             const auto around = kicks_around(state);
             if (!around) return CommandResult::failure("kicks are not available");
             state.kicks->current(*around);
             Json kicks = Json::array(), done = Json::array();
             for (const auto& [id, k] : state.kicks->kicks()) kicks.push_back(kick_json(k, false));
             for (const KickState::Kick& k : state.kicks->done()) done.push_back(kick_json(k, true));
             return CommandResult::success({{"kicks", std::move(kicks)}, {"done", std::move(done)}, {"max", KickState::k_max_kicks}});
         }});
}

} // namespace giant::editor
