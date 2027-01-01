// Walker commands: entities sent walking along the navigation's paths while
// the physics simulates (walker_state.h). View state, not undoable.
#include "editor_commands.h"
#include "nav_state.h"
#include "physics_state.h"
#include "ragdoll_state.h"
#include "link_clips.h"
#include "mesh_library.h"
#include "walker_state.h"

#include "giant/core/assert.h"

#include <algorithm>
#include <string>

namespace giant::editor {

namespace {

using ai::CommandContext;
using ai::CommandResult;
using ai::Json;

void add(ai::CommandRegistry& registry, ai::CommandDesc desc) {
    const bool added = registry.add(std::move(desc));
    GIANT_ASSERT(added, "walker command could not be registered");
}

Json point_schema(const char* description) {
    return {{"type", "array"},
            {"items", {{"type", "number"}, {"minimum", -1e8}, {"maximum", 1e8}}},
            {"minItems", 3},
            {"maxItems", 3},
            {"description", description}};
}

Json id_schema() { return {{"type", "integer"}, {"minimum", 1}, {"maximum", 9007199254740991.0}}; }
Json dvec(const DVec3& v) { return Json::array({v.x, v.y, v.z}); }

Json walker_json(const EditorState& state, world::EntityId id, const WalkerState::Walker& w) {
    Json path = Json::array();
    for (const DVec3& p : w.follow.path()) path.push_back(dvec(p));
    Json out = {{"id", id},
                {"phase", WalkerState::to_string(w.phase)},
                {"feet", dvec(w.feet)},
                {"target", dvec(w.target)},
                {"speed", w.settings.speed},
                {"velocity", Json::array({w.velocity.x, w.velocity.y, w.velocity.z})},
                {"path", std::move(path)},
                {"corner", w.follow.corner()},
                {"remaining", w.follow.remaining(w.feet)},
                {"searches", w.searches}};
    if (w.phase == WalkerState::Phase::failed) out["reason"] = w.reason;
    if (w.short_of != 0.0) out["short_of"] = w.short_of;
    if (w.crossing) {
        out["crossing"] = Json{{"link", w.crossing->link},
                               {"kind", world::to_string(w.crossing->kind)},
                               {"to", dvec(w.crossing->to)},
                               {"seconds", w.crossing->seconds},
                               {"done", w.crossing->done}};
        // (What its character plays for it, if anything: link_clips.h.)
        if (state.link_clips != nullptr && state.meshes != nullptr) {
            if (std::string clip = state.link_clips->playing(state.scene, *state.meshes, w.entity); !clip.empty()) {
                out["crossing"]["clip"] = std::move(clip);
            }
        }
    }
    if (w.fell > 0) out["fell"] = w.fell; // times it fell out of the world and was put back where it stood
    if (w.lost) out["lost"] = true;
    if (w.turn_wait > 0.0) out["waiting_turn"] = w.turn_wait; // seconds, at a link another is over
    // The links still ahead on its way (each its place in get_nav_links when the way was found).
    Json links = Json::array();
    for (const u32 link : w.rest_links) {
        if (link != nav::k_no_link) links.push_back(link);
    }
    if (w.crossing) {
        for (usize k = 1; k < w.crossing->rest_links.size(); ++k) {
            if (w.crossing->rest_links[k] != nav::k_no_link) links.push_back(w.crossing->rest_links[k]);
        }
    }
    if (!links.empty()) out["links"] = std::move(links);
    if (w.size != 1.0f) {
        out["size"] = w.size;
        out["pace"] = WalkerState::sized(w).speed; // m/s it walks at, at its size
        out["radius"] = w.radius();
        out["striding"] = w.striding;
    }
    return out;
}

} // namespace

void connect_walkers(EditorState& state) {
    if (state.physics == nullptr || state.walkers == nullptr) return;
    state.physics->before_fixed_step = [&state](double seconds) { state.walkers->before_step(state.scene, seconds); };
    state.physics->after_fixed_step = [&state] { state.walkers->after_step(); };
}

void register_walker_commands(ai::CommandRegistry& registry, EditorState& state) {
    add(registry,
        {"walk_to",
         "Sends an entity walking to `to` (world metres) at `speed` m/s (default 1.4, a walk; 3 a jog; 6 a "
         "run) while simulating (simulate on first): it becomes a character that walks the way find_path "
         "finds (found now when it takes no more than this frame's share of searching and building tiles, else "
         "over the next frames: phase \"searching\"), turning to face "
         "where it goes, walking up steps and slopes, stepping round other walkers, and stopping at the end. "
         "The entity must have body \"none\" (it walks as a character, not as its own body); a cube's or "
         "sphere's feet are its bottom, a mesh's or kit's its origin. Drawn where it walks; the scene keeps "
         "where it was put. Sending a walker again sends it on from where it is. A shot or raycast that meets "
         "it names its entity. One grown (grow) walks at its size: `speed` is its speed at the scene's size, "
         "and it walks the square root of its size times as fast, its clips that much slower (so its stride "
         "is its size times as long), as wide, tall and high-stepping as it now is. Wider than 3 m it strides: "
         "straight to `to`, up what is no higher than its step and stopped by fixed things that are, but walking right up "
         "to a breakable kit and pushing it with its weight until that gives (or some ten seconds); then it "
         "has no character (nothing is pushed by it, and a raycast meets its hit shapes only). View state, not undoable. Returns the walker as get_walker's `walker` gives it.",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"required", Json::array({"id", "to"})},
              {"properties",
               {{"id", id_schema()},
                {"to", point_schema("World metres [x, y, z].")},
                {"speed", {{"type", "number"}, {"exclusiveMinimum", 0}, {"maximum", 20}, {"description", "m/s."}}}}}},
         false,
         [&state](const Json& args, CommandContext&) {
             if (state.walkers == nullptr || state.nav == nullptr || state.physics == nullptr) {
                 return CommandResult::failure("walking is not available");
             }
             const world::EntityId id = args["id"].get<world::EntityId>();
             const Json& t = args["to"];
             const DVec3 to{t[0].get<double>(), t[1].get<double>(), t[2].get<double>()};
             const float speed = args.contains("speed") ? args["speed"].get<float>() : 1.4f;
             if (state.ragdolls != nullptr && state.ragdolls->current(state.scene) && state.ragdolls->find(id) != nullptr) {
                 return CommandResult::failure("entity " + std::to_string(id) + " is a ragdoll (stop_ragdoll first)");
             }
             state.nav->follow(state.scene, state.scene.untaken_changes());
             // The way now, if it is near enough to find at once.
             std::vector<DVec3> path;
             std::vector<u32> links;
             const std::optional<DVec3> feet = state.walkers->feet_of(state.scene, id);
             // Within the frame's share of searching at once: past it (many
             // sent in one frame, or a far or walled-in `to`) it searches over
             // the next frames as a walker does when sent on.
             // A tile built here counts as tile_now_work of it.
             const u64 now = state.nav->search_now_left();
             if (feet && now > 0 && state.physics->simulating() && !state.walkers->strides(state.scene, id)) {
                 bool stale = false;
                 u32 built = 0;
                 u64 work = 0;
                 // (The frame's first builds what it needs, as one command always has; those after
                 // it in the same frame only what is left of the share.)
                 const u32 tiles = state.nav->search_now_untouched()
                                       ? 64u
                                       : static_cast<u32>(std::min<u64>(64, now / std::max<u64>(1, state.nav->tile_now_work)));
                 const std::unique_ptr<nav::PathSearch> s =
                     state.nav->find_path_now(state.scene, *feet, to, tiles, &built, &stale, now, &work);
                 state.nav->spend_search_now(std::max<u64>(1, work + u64{built} * state.nav->tile_now_work));
                 if (s->state() == nav::SearchState::found && !stale) {
                     path = s->path(); // (stale: searched over frames)
                     links = s->path_links();
                 }
                 if (s->state() == nav::SearchState::failed) {
                     return CommandResult::failure(std::string("no way there: ") + s->reason());
                 }
             }
             const std::string error = state.walkers->walk_to(state.scene, id, to, speed, path.empty() ? nullptr : &path);
             if (!error.empty()) return CommandResult::failure(error);
             if (!path.empty()) state.walkers->set_path_links(state.scene, id, links);
             return CommandResult::success(walker_json(state, id, *state.walkers->find(id)));
         }});
    add(registry,
        {"stop_walker",
         "Stops a walker and lets it go: drawn where the scene has it again. View state.",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"required", Json::array({"id"})},
              {"properties", {{"id", id_schema()}}}},
         false,
         [&state](const Json& args, CommandContext&) {
             if (state.walkers == nullptr) return CommandResult::failure("walking is not available");
             const world::EntityId id = args["id"].get<world::EntityId>();
             if (!state.walkers->stop(id)) return CommandResult::failure("entity " + std::to_string(id) + " is not walking");
             return CommandResult::success(Json{{"stopped", id}});
         }});
    add(registry,
        {"get_walker",
         "The walkers: how many, and how many are searching for the way, walking, arrived or failed. With "
         "`id`, that one: `phase`, `feet` (where it stands), `target`, `speed`, `velocity`, its `path` "
         "(corners), the `corner` it walks to, metres `remaining`, `searches` (1, more when it got stuck "
         "and looked again), `fell` (times it fell out of the world, under get_physics' `fall_floor`, and was "
         "put back where it last stood; `lost` while no ground is left there: it is put back once there is) and, failed, the `reason` (it also fails, standing as near as it gets, where no way leads to the floor it was sent to: `short_of`, metres up, or down below 0); one grown also its `size`, its `pace` (m/s at that "
         "size), its `radius` and whether it is `striding`.",
         Json{{"type", "object"}, {"additionalProperties", false}, {"properties", {{"id", id_schema()}}}},
         true,
         [&state](const Json& args, CommandContext&) {
             if (state.walkers == nullptr) return CommandResult::failure("walking is not available");
             Json out = {{"walkers", state.walkers->size()}};
             usize by[4] = {};
             for (const auto& [id, w] : state.walkers->walkers()) ++by[static_cast<usize>(w.phase)];
             out["searching"] = by[0];
             out["walking"] = by[1];
             out["arrived"] = by[2];
             out["failed"] = by[3];
             if (args.contains("id")) {
                 const world::EntityId id = args["id"].get<world::EntityId>();
                 const WalkerState::Walker* w = state.walkers->find(id);
                 if (w == nullptr) return CommandResult::failure("entity " + std::to_string(id) + " is not walking");
                 out["walker"] = walker_json(state, id, *w);
             }
             return CommandResult::success(std::move(out));
         }});
}

} // namespace giant::editor
