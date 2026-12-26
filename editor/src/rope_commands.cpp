// Rope commands: how the rope entities hang and move (rope_state.h), and
// pushing them as a blast or a hand would. View state, not undoable.
#include "rope_state.h"
#include "editor_commands.h"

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
    GIANT_ASSERT(added, "rope command could not be registered");
}

Json triple(double minimum, double maximum, const char* description) {
    return {{"type", "array"},
            {"items", {{"type", "number"}, {"minimum", minimum}, {"maximum", maximum}}},
            {"minItems", 3},
            {"maxItems", 3},
            {"description", description}};
}

} // namespace

void register_rope_commands(ai::CommandRegistry& registry, EditorState& state) {
    add(registry,
        {"get_ropes",
         "The rope entities (shape rope: ropes and chains) and how they move: `lines` in all, how many moved in the last "
         "step (the nearest within `distance` metres of the camera, at most `max_simulated`, and at most "
         "`max_points` points between them; farther ones hold still; when more are awake than that the nearest move "
         "every frame and the rest take turns, `unmoved` of them without one last step), how many rest asleep (calm air, "
         "nothing pushing), fixed steps taken, `grounded` points lying on the ground, `touching` points against a solid "
         "(of the `solids` known: the scene's cubes and evenly scaled spheres whose `body` is fixed, hidden ones "
         "too, planes and kits' pieces, at most 32768, which keep ropes out; `movers`: the cubes and spheres that fall or "
         "swing and kits' loose pieces near a rope, which push it and carry it, at most 1024; meshes do not yet; a rope made "
         "running through a box stays threaded through it), `pressed` points against a body (of the `bodies` known: "
         "every character's limbs as posed and the player while playing, which push ropes aside; `tight`: lines a body pulled "
         "tight this step and went through, having no slack left to go round it), lines put back at rest after "
         "going wrong, meshes drawn and waiting, poses handed to the renderer. With `id`, that line too: how long it is "
         "(`metres`), its points' `spacing`, whether it is asleep, how many of its points lie on the ground and against solids (`touching`; `solids`: those "
         "in its reach it minds, the nearest 48 at most) and bodies (`pressed`), whether a body pulled it `tight`, and where its "
         "points are (`points`, in its entity's own space, from the end at its origin), and the entities its two ends "
         "are tied to (`tied_to`; 0: none, or not there).",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"properties", {{"id", {{"type", "integer"}, {"minimum", 1}, {"maximum", 9007199254740991.0}}}}}},
         false, // follows the scene's latest edits first (view state)
         [&state](const Json& args, CommandContext&) {
             if (state.ropes == nullptr) return CommandResult::failure("ropes are not available");
             state.ropes->catch_up(state.scene, state.scene.untaken_changes()); // the latest edits first
             const sim::Ropes& ropes = state.ropes->ropes();
             const sim::RopeStats s = ropes.stats();
             const sim::RopeSettingsSim& settings = ropes.settings();
             Json out = {{"lines", s.lines},
                         {"simulated", s.simulated},
                         {"unmoved", s.waiting},
                         {"asleep", s.asleep},
                         {"steps", s.steps},
                         {"grounded", s.grounded},
                         {"touching", s.touching},
                         {"solids", s.solids},
                         {"movers", s.movers},
                         {"bodies", s.bodies},
                         {"pressed", s.pressed},
                         {"tight", s.tight},
                         {"resets", s.resets},
                         {"drawn", state.ropes->meshes().size()},
                         {"waiting", state.ropes->waiting()},
                         {"poses", state.ropes->poses()},
                         {"distance", settings.distance},
                         {"max_simulated", settings.max_simulated},
                         {"max_points", settings.max_points}};
             if (args.contains("id")) {
                 const world::EntityId id = args["id"].get<world::EntityId>();
                 const sim::Ropes::Line* line = ropes.find(id);
                 if (line == nullptr) {
                     return CommandResult::failure("entity " + std::to_string(id) + " is no rope shown");
                 }
                 Json points = Json::array();
                 for (const Vec3& p : line->points()) points.push_back({p.x, p.y, p.z});
                 out["line"] = {{"id", id},
                                {"metres", line->metres()},
                                {"spacing", line->spacing()},
                                {"asleep", line->asleep()},
                                {"grounded", line->grounded()},
                                {"touching", line->touching()},
                                {"solids", line->solids()},
                                {"pressed", line->pressed()},
                                {"tight", line->tight()},
                                {"drawn", state.ropes->meshes().count(id) != 0},
                                {"tied_to", state.ropes->tied_to(id)},
                                {"points", std::move(points)}};
             }
             return CommandResult::success(std::move(out));
         }});
    add(registry,
        {"push_ropes",
         "Pushes the ropes and chains near a point as a hand, a gust or a passing shot would: every free point of every "
         "line within `radius` metres of `position` gains `velocity` (m/s, world), less towards the edge; "
         "sleeping lines wake. They move on the next steps and swing back. View state, not undoable.",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"required", Json::array({"position", "radius", "velocity"})},
              {"properties",
               {{"position", triple(-1e8, 1e8, "World metres [x, y, z].")},
                {"radius", {{"type", "number"}, {"minimum", 0.001}, {"maximum", 1000}, {"description", "Metres."}}},
                {"velocity", triple(-1000, 1000, "The change of speed at the centre, m/s [x, y, z].")}}}},
         false,
         [&state](const Json& args, CommandContext&) {
             if (state.ropes == nullptr) return CommandResult::failure("ropes are not available");
             state.ropes->catch_up(state.scene, state.scene.untaken_changes()); // a rope made just now too
             const Json& p = args["position"];
             const Json& v = args["velocity"];
             state.ropes->ropes().push({p[0].get<double>(), p[1].get<double>(), p[2].get<double>()}, args["radius"].get<float>(),
                                       {v[0].get<float>(), v[1].get<float>(), v[2].get<float>()});
             return CommandResult::success(Json{{"pushed", true}});
         }});
}

} // namespace giant::editor
