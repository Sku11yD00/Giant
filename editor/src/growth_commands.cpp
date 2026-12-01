// Growth commands: entities grown (or shrunk) on screen while the physics
// simulates (growth_state.h). View state, not undoable.
#include "editor_commands.h"
#include "growth_state.h"
#include "physics_state.h"

#include "giant/core/assert.h"

#include <algorithm>
#include <cmath>
#include <string>

namespace giant::editor {

namespace {

using ai::CommandContext;
using ai::CommandResult;
using ai::Json;

void add(ai::CommandRegistry& registry, ai::CommandDesc desc) {
    const bool added = registry.add(std::move(desc));
    GIANT_ASSERT(added, "growth command could not be registered");
}

Json id_schema() { return {{"type", "integer"}, {"minimum", 1}, {"maximum", 9007199254740991.0}}; }

Json growth_json(const world::Scene& scene, world::EntityId id, const GrowthState::Growth& g) {
    Json out = {{"id", id},
                {"size", g.size},
                {"growing", g.growing()},
                {"from", g.from},
                {"to", g.to},
                {"seconds", g.seconds},
                {"elapsed", g.elapsed},
                {"linear", g.linear}};
    if (const world::Entity* e = scene.find(id); e != nullptr) {
        const Vec3 s = e->transform.scale * g.size;
        out["scale"] = Json::array({s.x, s.y, s.z});
    }
    return out;
}

// (Stopped, started again or another scene since the last frame: what grew before is gone
// before it is read.)
void follow(EditorState& state) {
    state.growth->follow(state.scene, state.physics != nullptr && state.physics->simulating(),
                         state.physics != nullptr ? state.physics->runs() : 0);
}

} // namespace

void connect_growth(EditorState& state) {
    if (state.physics == nullptr || state.growth == nullptr) return;
    // With each fixed step run by hand (step_physics), after what was connected before.
    state.physics->before_fixed_step = [&state, before = std::move(state.physics->before_fixed_step)](double seconds) {
        if (before) before(seconds);
        state.growth->update(state.scene, state.physics->simulating(), state.physics->runs(), seconds);
    };
}

void register_growth_commands(ai::CommandRegistry& registry, EditorState& state) {
    add(registry,
        {"grow",
         "Grows (or shrinks) an entity on screen while simulating (simulate on first): over `seconds` "
         "(default 8; 0: at once) it goes from the size it has to `size` times the scale the scene gives it, "
         "or `by` times the size it has now (one of the two), about its origin (a character's feet). It "
         "grows by the same share each moment, eased in and out unless `linear`. Nothing is made again as "
         "it grows: it is moved in place, its skin, hit shapes, shadows and the shade it casts on the "
         "world follow (a character's hair too), and a character's cell stays loaded from as far as it is "
         "seen. One walking (walk_to) walks at its size. Its own body and a ragdoll stay the scene's size, "
         "and the camera is not pushed out of it. A cloth and a mirror are refused; at most 256 at once. Growing one already "
         "growing goes on from the size it has. View state, not undoable: the scene keeps the scale it was "
         "given; game saves keep the size; stopping the simulation puts everything back. Returns it as "
         "get_growth's `growing` lists it.",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"required", Json::array({"id"})},
              {"properties",
               {{"id", id_schema()},
                {"size", {{"type", "number"}, {"minimum", 0.01}, {"maximum", 1000}, {"description", "Times the scene's scale."}}},
                {"by", {{"type", "number"}, {"minimum", 0.001}, {"maximum", 1000}, {"description", "Times the size it has now."}}},
                {"seconds", {{"type", "number"}, {"minimum", 0}, {"maximum", 3600}}},
                {"linear", {{"type", "boolean"}}}}}},
         false,
         [&state](const Json& args, CommandContext&) {
             if (state.growth == nullptr || state.physics == nullptr) return CommandResult::failure("growing is not available");
             if (!state.physics->simulating()) return CommandResult::failure("not simulating (simulate on first)");
             if (args.contains("size") == args.contains("by")) return CommandResult::failure("give one of size or by");
             const world::EntityId id = args["id"].get<world::EntityId>();
             // (Another scene or run of the simulation since: what grew in the last is gone before its sizes are read.)
             state.growth->follow(state.scene, true, state.physics->runs());
             const float to = args.contains("size") ? args["size"].get<float>()
                                                    : state.growth->size(id) * args["by"].get<float>();
             if (!std::isfinite(to) || to < GrowthState::k_least_size || to > GrowthState::k_most_size) {
                 return CommandResult::failure("that would be " + std::to_string(to) + " times the scene's scale (0.01 to 1000)");
             }
             const double seconds = args.contains("seconds") ? args["seconds"].get<double>() : 8.0;
             const bool linear = args.contains("linear") && args["linear"].get<bool>();
             const std::string error = state.growth->grow(state.scene, id, to, seconds, linear);
             if (!error.empty()) return CommandResult::failure(error);
             const GrowthState::Growth* g = state.growth->find(id); // (none: the scene's size at once)
             return CommandResult::success(growth_json(state.scene, id, g != nullptr ? *g : GrowthState::Growth{}));
         }});
    add(registry,
        {"stop_growth",
         "Ends a growing entity's spurt at the size it has now; with `reset`, puts it back to the scene's "
         "size at once (one whose entity is gone too). Without `id`: every one. Returns `stopped` (their "
         "ids) and `reset`. View state.",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"properties", {{"id", id_schema()}, {"reset", {{"type", "boolean"}}}}}},
         false,
         [&state](const Json& args, CommandContext&) {
             if (state.growth == nullptr) return CommandResult::failure("growing is not available");
             follow(state);
             const bool reset = args.contains("reset") && args["reset"].get<bool>();
             std::vector<world::EntityId> ids;
             if (args.contains("id")) {
                 const world::EntityId id = args["id"].get<world::EntityId>();
                 if (state.growth->find(id) == nullptr) return CommandResult::failure("entity " + std::to_string(id) + " has not grown");
                 ids.push_back(id);
             } else {
                 for (const auto& [id, g] : state.growth->growing()) ids.push_back(id);
             }
             Json stopped = Json::array();
             for (const world::EntityId id : ids) {
                 if (reset) {
                     if (state.growth->reset(id)) stopped.push_back(id);
                 } else if (state.growth->stop(id)) {
                     stopped.push_back(id);
                 }
             }
             return CommandResult::success(Json{{"stopped", std::move(stopped)}, {"reset", reset}});
         }});
    add(registry,
        {"get_growth",
         "What has grown: `growing`, each entity given a size of its own (one whose entity is gone for now "
         "too), with its `size` (times the scene's scale), the `scale` it is drawn at (while its entity is "
         "in), whether a spurt is under way (`growing`) and the spurt (`from`, `to`, `seconds`, `elapsed`, "
         "`linear`). With `id`, that one alone (size 1 for one that has not grown).",
         Json{{"type", "object"}, {"additionalProperties", false}, {"properties", {{"id", id_schema()}}}},
         true,
         [&state](const Json& args, CommandContext&) {
             if (state.growth == nullptr) return CommandResult::failure("growing is not available");
             follow(state);
             Json list = Json::array();
             if (args.contains("id")) {
                 const world::EntityId id = args["id"].get<world::EntityId>();
                 const GrowthState::Growth* g = state.growth->find(id);
                 if (g == nullptr && state.scene.find(id) == nullptr) return CommandResult::failure("no such entity");
                 list.push_back(growth_json(state.scene, id, g != nullptr ? *g : GrowthState::Growth{}));
             } else {
                 for (const auto& [id, g] : state.growth->growing()) list.push_back(growth_json(state.scene, id, g));
             }
             return CommandResult::success(Json{{"growing", std::move(list)}});
         }});
}

} // namespace giant::editor
