// What the viewport's mouse and keys do, as commands (rule 7): pick what is
// under a point of the view, select one, frame the camera on it, and copy
// entities. Selection and the camera are view state; duplicate_entities is an
// undoable scene change.
#include "editor_commands.h"
#include "physics_state.h"
#include "play_state.h"
#include "viewport_pick.h"

#include "giant/core/assert.h"
#include "giant/world/prefab.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <unordered_map>
#include <unordered_set>

namespace giant::editor {

namespace {

using ai::CommandContext;
using ai::CommandResult;
using ai::Json;
using world::Entity;
using world::EntityId;

void add(ai::CommandRegistry& registry, ai::CommandDesc desc) {
    const bool added = registry.add(std::move(desc));
    GIANT_ASSERT(added, "viewport command could not be registered");
}

Json triple(double limit, const char* description) {
    return {{"type", "array"},
            {"minItems", 3},
            {"maxItems", 3},
            {"items", {{"type", "number"}, {"minimum", -limit}, {"maximum", limit}}},
            {"description", description}};
}

DVec3 dvec3(const Json& j) { return {j[0].get<double>(), j[1].get<double>(), j[2].get<double>()}; }
Json json(const DVec3& v) { return Json::array({v.x, v.y, v.z}); }

constexpr std::array<const char*, 4> k_tool_names = {"pick", "position", "rotation", "scale"};

} // namespace

const char* tool_name(ViewportTool::Kind kind) { return k_tool_names[static_cast<usize>(kind)]; }

namespace {

Json tool_json(const ViewportTool& t) {
    return {{"tool", tool_name(t.kind)}, {"local", t.local}, {"snap", t.snap},
            {"snap_position", t.snap_position}, {"snap_rotation", t.snap_rotation}, {"snap_scale", t.snap_scale}};
}

Json pause_json(const EditorState& state) {
    const bool playing = state.play != nullptr && state.play->playing();
    const bool simulating = state.physics != nullptr && state.physics->simulating();
    return {{"paused", state.pause.on}, {"steps_left", state.pause.steps}, {"playing", playing}, {"simulating", simulating}};
}

} // namespace

void register_viewport_commands(ai::CommandRegistry& registry, EditorState& state) {
    add(registry,
        {"select_entity",
         "Selects one entity (what the Details panel and the move handles show), or none with id 0. View state: "
         "not undoable.",
         Json::parse(R"({"type": "object", "additionalProperties": false, "required": ["id"],
             "properties": {"id": {"type": "integer", "minimum": 0, "maximum": 9007199254740991}}})"),
         false,
         [&state](const Json& args, CommandContext&) {
             const EntityId id = args["id"].get<EntityId>();
             if (id != 0 && state.scene.find(id) == nullptr) {
                 return CommandResult::failure("no entity with id " + std::to_string(id));
             }
             state.selected = id;
             return CommandResult::success({{"selected", id}});
         }});

    add(registry,
        {"pick_entity",
         "The visible entity under a point of the view (x and y in the window's points from its top left, as a mouse "
         "click), or along a ray (origin and direction). Built-in shapes are met by their form, imported meshes by "
         "their coarsest triangles, kits by their pieces, where the scene puts them (not as simulated, swung, grown or posed); the ground is not picked, nor a shape the ray starts inside. Selects what it finds unless select "
         "is false (nothing found: nothing selected). Returns hit, the entity, the point and the distance.",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"properties",
               {{"x", {{"type", "number"}, {"minimum", -100000}, {"maximum", 100000}}},
                {"y", {{"type", "number"}, {"minimum", -100000}, {"maximum", 100000}}},
                {"origin", triple(1e8, "World metres.")},
                {"direction", triple(1e6, "Need not be unit length; not zero.")},
                {"max_distance", {{"type", "number"}, {"minimum", 0}, {"maximum", 1e7}}},
                {"select", {{"type", "boolean"}, {"description", "Default true."}}}}}},
         false,
         [&state](const Json& args, CommandContext&) {
             Ray ray;
             if (args.contains("origin") || args.contains("direction")) {
                 if (!args.contains("origin") || !args.contains("direction")) {
                     return CommandResult::failure("give origin and direction together");
                 }
                 const DVec3 d = dvec3(args["direction"]);
                 const Vec3 dir = normalize_or_zero(Vec3{static_cast<float>(d.x), static_cast<float>(d.y), static_cast<float>(d.z)});
                 if (dir == Vec3{}) return CommandResult::failure("direction is zero");
                 ray = {dvec3(args["origin"]), dir};
             } else if (args.contains("x") && args.contains("y")) {
                 if (state.window == nullptr || state.window->point_width() == 0 || state.window->point_height() == 0) {
                     return CommandResult::failure("no window to pick in: give origin and direction");
                 }
                 ray = {state.camera.position, camera_ray(state.camera, args["x"].get<float>(), args["y"].get<float>(),
                                                          static_cast<float>(state.window->point_width()),
                                                          static_cast<float>(state.window->point_height()))};
             } else {
                 return CommandResult::failure("give x and y, or origin and direction");
             }
             const std::optional<PickHit> hit = pick(state.scene, state.meshes, ray, args.value("max_distance", 1e6));
             if (args.value("select", true)) state.selected = hit ? hit->entity : 0;
             if (!hit) return CommandResult::success({{"hit", false}});
             return CommandResult::success({{"hit", true}, {"id", hit->entity}, {"point", json(hit->point)}, {"distance", hit->distance}});
         }});

    add(registry,
        {"focus_entity",
         "Moves the viewport camera to look at an entity from where all of it is seen (the F key), keeping the "
         "direction it looks in. View state, like set_camera: not undoable. Refused while playing.",
         Json::parse(R"({"type": "object", "additionalProperties": false, "required": ["id"],
             "properties": {"id": {"type": "integer", "minimum": 1, "maximum": 9007199254740991}}})"),
         false,
         [&state](const Json& args, CommandContext&) {
             if (state.play != nullptr && state.play->playing()) {
                 return CommandResult::failure("playing: the camera is the player's eyes");
             }
             const EntityId id = args["id"].get<EntityId>();
             const Entity* e = state.scene.find(id);
             if (e == nullptr) return CommandResult::failure("no entity with id " + std::to_string(id));
             const Vec3 forward = rotate(quat_from_euler({state.camera.pitch_degrees, state.camera.yaw_degrees, 0.0f}), Vec3{0.0f, 0.0f, -1.0f});
             // Far enough that the ball holding all of it fits the view, with room.
             const Reach reach = entity_reach(state.scene, state.meshes, *e);
             const double half_fov = static_cast<double>(degrees_to_radians(state.camera.vertical_fov_degrees)) * 0.5;
             const double back = std::max(1.0, reach.radius / std::max(std::sin(half_fov), 0.1) * 1.15 + 0.25);
             state.camera.position = reach.centre - DVec3{forward.x * back, forward.y * back, forward.z * back};
             return CommandResult::success({{"position", json(state.camera.position)}});
         }});

    add(registry,
        {"duplicate_entities",
         "Copies entities (every field; a person's entity cannot be copied) and moves each copy by offset (metres, "
         "default none), in one undo step. Selects the last copy. Returns the copies' ids in order.",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"required", {"ids"}},
              {"properties",
               {{"ids", {{"type", "array"}, {"minItems", 1}, {"maxItems", 10000}, {"items", {{"type", "integer"}, {"minimum", 1}, {"maximum", 9007199254740991.0}}}}},
                {"offset", triple(1e6, "Metres each copy is moved by.")}}}},
         false,
         [&state](const Json& args, CommandContext& context) {
             const DVec3 offset = args.contains("offset") ? dvec3(args["offset"]) : DVec3{};
             std::vector<Entity> copies;
             for (const Json& j : args["ids"]) {
                 const EntityId id = j.get<EntityId>();
                 const Entity* e = state.scene.find(id);
                 if (e == nullptr) return CommandResult::failure("no entity with id " + std::to_string(id));
                 if (e->person != 0) return CommandResult::failure("entity " + std::to_string(id) + " stands for a person: it cannot be copied");
                 Entity copy = *e;
                 copy.id = 0;
                 copy.transform.position = copy.transform.position + offset;
                 copies.push_back(std::move(copy));
             }
             // A copy of a prefab instance's entity stays in an instance only when its whole instance is
             // copied (a new one, named by its first copy); a lone copy is a plain entity.
             // (Counted in one pass over the scene, distinct entities only: a whole instance is every one of them.)
             struct Count {
                 std::string name; // the prefab (an instance is its name and id together)
                 usize copied = 0; // its distinct members copied
                 usize whole = 0;  // its members
             };
             std::unordered_map<world::EntityId, Count> counts; // by instance
             {
                 std::unordered_set<world::EntityId> seen;
                 for (const Json& j : args["ids"]) {
                     const world::EntityId id = j.get<world::EntityId>();
                     if (!seen.insert(id).second) continue;
                     const Entity& e = *state.scene.find(id);
                     if (!e.prefab.name.empty()) {
                         Count& n = counts[e.prefab.instance];
                         n.name = e.prefab.name;
                         ++n.copied;
                     }
                 }
                 if (!counts.empty()) {
                     for (const Entity& e : state.scene.entities()) {
                         if (e.person != 0 || e.prefab.name.empty()) continue;
                         if (const auto it = counts.find(e.prefab.instance); it != counts.end() && it->second.name == e.prefab.name) {
                             ++it->second.whole;
                         }
                     }
                 }
             }
             std::set<std::pair<world::EntityId, u64>> taken; // (instance, part) copied as linked already
             // The entities of the instances copied from, by instance and part: made for the first rope that asks.
             std::optional<std::map<std::pair<world::EntityId, u64>, const Entity*>> parts;
             const auto part_id = [&](const Entity& rope, u64 part) -> EntityId {
                 if (!parts) {
                     parts.emplace();
                     for (const Entity& e : state.scene.entities()) {
                         if (e.person == 0 && !e.prefab.name.empty() && counts.contains(e.prefab.instance)) parts->try_emplace({e.prefab.instance, e.prefab.part}, &e);
                     }
                 }
                 const auto it = parts->find({rope.prefab.instance, part});
                 return it != parts->end() && it->second->prefab.name == rope.prefab.name ? it->second->id : 0;
             };
             for (Entity& c : copies) {
                 if (c.prefab.name.empty()) continue;
                 // (An id listed twice is copied twice: the second copy is a plain entity.)
                 const bool again = !taken.insert({c.prefab.instance, c.prefab.part}).second;
                 const Count& n = counts[c.prefab.instance];
                 if (again || n.name != c.prefab.name || n.copied != n.whole) {
                     for (world::RopeTie* tie : {&c.rope.tie_start, &c.rope.tie_end}) { // (its part, by its id from here)
                         if (tie->part == 0) continue;
                         const EntityId to = part_id(c, tie->part);
                         *tie = to != 0 ? world::RopeTie{to, 0, tie->at} : world::RopeTie{};
                     }
                     c.prefab = {};
                 } else {
                     c.prefab.origin.position = c.prefab.origin.position + offset;
                 }
             }
             auto created = std::make_shared<std::vector<Entity>>();
             Json ids = Json::array();
             for (Entity& copy : copies) {
                 const EntityId id = state.scene.add(std::move(copy));
                 if (id == 0) {
                     std::vector<EntityId> added;
                     for (const Entity& c : *created) added.push_back(c.id);
                     state.scene.remove_many(added);
                     return CommandResult::failure("no entity ids are left");
                 }
                 created->push_back(*state.scene.find(id));
                 ids.push_back(id);
             }
             // A copied rope is tied to the copy of what it was tied to, if that was copied with it.
             {
                 std::unordered_map<EntityId, EntityId> copy_of;
                 usize i = 0;
                 for (const Json& j : args["ids"]) copy_of.try_emplace(j.get<EntityId>(), (*created)[i++].id);
                 for (Entity& c : *created) {
                     bool tied = false;
                     for (world::RopeTie* tie : {&c.rope.tie_start, &c.rope.tie_end}) {
                         const auto it = tie->to != 0 ? copy_of.find(tie->to) : copy_of.end();
                         if (it == copy_of.end()) continue;
                         tie->to = it->second;
                         tied = true;
                     }
                     if (tied) state.scene.modify(c.id)->rope = c.rope;
                 }
             }
             // (Each copied instance named afresh by its first copy's id.)
             std::unordered_map<world::EntityId, world::EntityId> renamed;
             for (Entity& c : *created) {
                 if (c.prefab.name.empty()) continue;
                 const auto [it, fresh] = renamed.try_emplace(c.prefab.instance, c.id);
                 (void)fresh;
                 c.prefab.instance = it->second;
                 state.scene.modify(c.id)->prefab.instance = it->second;
             }
             const world::EntityId selected_before = state.selected;
             state.selected = created->back().id;
             auto created_ids = std::make_shared<std::vector<EntityId>>();
             for (const Entity& c : *created) created_ids->push_back(c.id);
             context.record(scene_change(
                 state,
                 [&state, created_ids, selected_before] {
                     state.scene.remove_many(*created_ids);
                     state.selected = state.scene.find(selected_before) ? selected_before : 0;
                 },
                 [&state, created] {
                     for (const Entity& c : *created) {
                         if (state.scene.find(c.id) == nullptr) state.scene.add(c);
                     }
                     if (state.scene.find(created->back().id) != nullptr) state.selected = created->back().id;
                 }));
             return CommandResult::success({{"ids", std::move(ids)}});
         }});

    add(registry,
        {"set_viewport_tool",
         "Sets the viewport's tool (the toolbar's Pick, Position, Rotation and Scale; keys Q, W, E, R): pick only picks what is "
         "clicked, the others show their handles on it. Also `local` (the handles along the thing's own axes, else "
         "the world's), `snap` (drag in steps; Ctrl held while dragging does the other) and the steps: `snap_position` "
         "(metres), `snap_rotation` (degrees), `snap_scale` (a part of the scale). Any part, all checked first. View state: not "
         "undoable. Returns the tool as it is now.",
         Json::parse(R"({"type": "object", "additionalProperties": false, "properties": {
             "tool": {"type": "string", "enum": ["pick", "position", "rotation", "scale"]},
             "local": {"type": "boolean"},
             "snap": {"type": "boolean"},
             "snap_position": {"type": "number", "minimum": 0.001, "maximum": 100},
             "snap_rotation": {"type": "number", "minimum": 1, "maximum": 90},
             "snap_scale": {"type": "number", "minimum": 0.001, "maximum": 10}}})"),
         false,
         [&state](const Json& args, CommandContext&) {
             ViewportTool t = state.tool;
             if (args.contains("tool")) {
                 const std::string name = args["tool"].get<std::string>();
                 const auto it = std::find_if(k_tool_names.begin(), k_tool_names.end(), [&](const char* n) { return name == n; });
                 if (it == k_tool_names.end()) return CommandResult::failure("no tool " + name);
                 t.kind = static_cast<ViewportTool::Kind>(it - k_tool_names.begin());
             }
             if (args.contains("local")) t.local = args["local"].get<bool>();
             if (args.contains("snap")) t.snap = args["snap"].get<bool>();
             if (args.contains("snap_position")) t.snap_position = args["snap_position"].get<float>();
             if (args.contains("snap_rotation")) t.snap_rotation = args["snap_rotation"].get<float>();
             if (args.contains("snap_scale")) t.snap_scale = args["snap_scale"].get<float>();
             state.tool = t;
             return CommandResult::success(tool_json(t));
         }});

    add(registry,
        {"pause_game",
         "Pauses (`on` true) or resumes (false) play and simulating, as the toolbar's Pause (F7): while paused "
         "nothing moves, scripts wait and in play the mouse is the editor's, so settings can be changed. `step` "
         "(1 to 600) lets that many frames of 1/60 s through and pauses again (the toolbar's Step, F8); it pauses "
         "first if not paused. Refused when neither plays nor simulates; the pause is forgotten once both have "
         "stopped. View state: not undoable. Returns whether it is paused, steps left, playing, simulating.",
         Json::parse(R"({"type": "object", "additionalProperties": false, "properties": {
             "on": {"type": "boolean"},
             "step": {"type": "integer", "minimum": 1, "maximum": 600}}})"),
         false,
         [&state](const Json& args, CommandContext&) {
             const bool playing = state.play != nullptr && state.play->playing();
             const bool simulating = state.physics != nullptr && state.physics->simulating();
             if (!playing && !simulating) return CommandResult::failure("nothing to pause: neither playing nor simulating");
             if (args.contains("on") && args.contains("step") && !args["on"].get<bool>()) {
                 return CommandResult::failure("step pauses: it cannot go with on false");
             }
             if (args.contains("on")) {
                 state.pause.on = args["on"].get<bool>();
                 state.pause.steps = 0;
             }
             if (args.contains("step")) {
                 state.pause.on = true;
                 state.pause.steps = std::min(state.pause.steps + args["step"].get<u32>(), 600u); // (steps asked again add up)
             }
             return CommandResult::success(pause_json(state));
         }});
}

} // namespace giant::editor
