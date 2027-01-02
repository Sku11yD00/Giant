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

constexpr std::array<const char*, 6> k_tool_names = {"pick", "position", "rotation", "scale", "build", "blockout"};

} // namespace

const char* tool_name(ViewportTool::Kind kind) { return k_tool_names[static_cast<usize>(kind)]; }

namespace {

Json tool_json(const ViewportTool& t) {
    return {{"tool", tool_name(t.kind)}, {"local", t.local}, {"snap", t.snap},
            {"snap_position", t.snap_position}, {"snap_rotation", t.snap_rotation}, {"snap_scale", t.snap_scale},
            {"grid_anchor", to_string(t.grid_anchor)}, {"snap_pieces", t.snap_pieces}, {"snap_reach", t.snap_reach},
            {"show_grid", t.show_grid}, {"build_set", t.build_set}, {"build_mode", t.build_mode == ViewportTool::BuildMode::building ? "building" : "walls"},
            {"build_storeys", t.build_storeys}, {"build_roof", t.build_roof}, {"build_pitch", t.build_pitch}, {"build_overhang", t.build_overhang},
            {"build_roof_edges", t.build_roof_edges},
            {"build_roof_shape", t.build_roof_shape}, {"build_windows", t.build_windows}, {"build_door", t.build_door},
            {"build_stairs", t.build_stairs}, {"build_living", t.build_living}, {"blockout_shape", t.blockout_shape}, {"blockout_colour", t.blockout_colour},
            {"blockout_figure", t.blockout_figure}, {"blockout_height", t.blockout_height}};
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
             state.placed_pick.reset();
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
             if (args.value("select", true)) {
                 state.selected = hit ? hit->entity : 0;
                 state.placed_pick.reset();
             }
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
                 copy.building = {}; // (a plain piece: duplicate_building copies a living building)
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
             state.placed_pick.reset();
             auto created_ids = std::make_shared<std::vector<EntityId>>();
             for (const Entity& c : *created) created_ids->push_back(c.id);
             context.record(entity_change(
                 state,
                 [&state, created_ids, selected_before] {
                     state.scene.remove_many(*created_ids);
                     state.selected = state.scene.find(selected_before) ? selected_before : 0;
                     if (state.selected != 0) state.placed_pick.reset();
                 },
                 [&state, created] {
                     for (const Entity& c : *created) {
                         if (state.scene.find(c.id) == nullptr) state.scene.add(c);
                     }
                     if (state.scene.find(created->back().id) != nullptr) {
                         state.selected = created->back().id;
                         state.placed_pick.reset();
                     }
                 }));
             return CommandResult::success({{"ids", std::move(ids)}});
         }});

    add(registry,
        {"snap_to_grid",
         "Lines placed things up exactly, as the move handles do while snapping: each one's grid_anchor goes on the "
         "world grid (`step` metres apart, default the tool's snap_position; its grid_anchor unless `anchor` is given), an "
         "upright one's turn about the up axis on whole steps of the tool's snap_rotation (`turn`, default true; a "
         "pitched or leaning one keeps its turn), then (`pieces`, default the tool's snap_pieces) it clicks flush with "
         "the faces of things within the tool's snap_reach, in the order given (so a row of walls meets wall to wall). "
         "Decals, cloth, ropes and meshes not loaded have only their origin put on the grid, across (x and z), not up "
         "or down. People are refused. One undo step (none when nothing moved). Returns each one's id and position.",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"required", {"ids"}},
              {"properties",
               {{"ids", {{"type", "array"}, {"minItems", 1}, {"maxItems", 10000}, {"items", {{"type", "integer"}, {"minimum", 1}, {"maximum", 9007199254740991.0}}}}},
                {"step", {{"type", "number"}, {"minimum", 0.001}, {"maximum", 100}}},
                {"anchor", {{"type", "string"}, {"enum", {"automatic", "pivot", "corner"}}}},
                {"turn", {{"type", "boolean"}}},
                {"pieces", {{"type", "boolean"}}}}}},
         false,
         [&state](const Json& args, CommandContext& context) {
             ViewportTool tool = state.tool;
             if (args.contains("step")) tool.snap_position = args["step"].get<float>();
             if (args.contains("anchor")) tool.grid_anchor = *grid_anchor_from_string(args["anchor"].get<std::string>().c_str());
             if (args.contains("pieces")) tool.snap_pieces = args["pieces"].get<bool>();
             const bool turn = !args.contains("turn") || args["turn"].get<bool>();
             std::vector<EntityId> ids;
             std::unordered_set<EntityId> listed;
             for (const Json& j : args["ids"]) {
                 const EntityId id = j.get<EntityId>();
                 const Entity* e = state.scene.find(id);
                 if (e == nullptr) return CommandResult::failure("no entity with id " + std::to_string(id));
                 if (e->person != 0) return CommandResult::failure("entity " + std::to_string(id) + " stands for a person: set_person moves it");
                 if (listed.insert(id).second) ids.push_back(id);
             }
             // Each one's turn first (its box follows its turn), then its box, once.
             KitBoxes kits;
             std::vector<world::Transform> before;
             std::vector<std::optional<WorldBox>> boxes;
             before.reserve(ids.size());
             boxes.reserve(ids.size());
             std::optional<WorldBox> all;
             for (const EntityId id : ids) {
                 Entity& e = *state.scene.modify(id);
                 before.push_back(e.transform);
                 if (turn) e.transform.rotation = snapped_yaw(e.transform.rotation, tool.snap_rotation);
                 boxes.push_back(entity_box(state.scene, state.meshes, e, &kits));
                 if (const std::optional<WorldBox>& b = boxes.back()) {
                     all = all ? WorldBox{{std::min(all->lo.x, b->lo.x), std::min(all->lo.y, b->lo.y), std::min(all->lo.z, b->lo.z)},
                                          {std::max(all->hi.x, b->hi.x), std::max(all->hi.y, b->hi.y), std::max(all->hi.z, b->hi.z)}}
                               : *b;
                 }
             }
             // What they may click flush with: the things round them, gathered once (not those being lined up);
             // each joins once it is lined up, so each meets those before it.
             SnapNeighbours near;
             if (tool.snap_pieces && all) {
                 near = snap_neighbours(state.scene, state.meshes, *all, grid_step(tool.snap_reach) + grid_step(tool.snap_position), ids);
             }
             Json out = Json::array();
             bool moved_any = false;
             for (usize i = 0; i < ids.size(); ++i) {
                 Entity& e = *state.scene.modify(ids[i]);
                 const std::optional<WorldBox>& box = boxes[i];
                 const DVec3 from = e.transform.position;
                 e.transform.position = snapped_position(tool, box, from, from, {true, !!box, true}, tool.snap_pieces ? &near : nullptr);
                 if (box && tool.snap_pieces) near.add(moved(*box, e.transform.position - from));
                 moved_any = moved_any || !(e.transform == before[i]);
                 out.push_back({{"id", ids[i]}, {"position", json(e.transform.position)}});
             }
             if (moved_any) {
                 auto was = std::make_shared<std::vector<std::pair<EntityId, world::Transform>>>();
                 auto now = std::make_shared<std::vector<std::pair<EntityId, world::Transform>>>();
                 for (usize i = 0; i < ids.size(); ++i) {
                     was->push_back({ids[i], before[i]});
                     now->push_back({ids[i], state.scene.find(ids[i])->transform});
                 }
                 const auto put = [&state](const std::vector<std::pair<EntityId, world::Transform>>& to) {
                     for (const auto& [id, t] : to) {
                         if (Entity* e = state.scene.modify(id)) e->transform = t;
                     }
                 };
                 ai::Change step = entity_change(state, [put, was] { put(*was); }, [put, now] { put(*now); });
                 step.run_again = true;
                 Json filled = args; // (with the tool as it was)
                 filled["step"] = tool.snap_position;
                 filled["anchor"] = to_string(tool.grid_anchor);
                 filled["pieces"] = tool.snap_pieces;
                 context.again_with(std::move(filled));
                 context.record(std::move(step));
             }
             return CommandResult::success({{"entities", std::move(out)}});
         }});

    add(registry,
        {"set_viewport_tool",
         "Sets the viewport's tool (the toolbar's Pick, Position, Rotation and Scale; keys Q, W, E, R): pick only picks what is "
         "clicked, the others show their handles on it. Also `local` (the handles along the thing's own axes, else "
         "the world's), `snap` (drag in steps; Ctrl held while dragging does the other) and the steps: `snap_position` "
         "(metres: the world grid's spacing; moving along the world's axes, and dropping assets, lands on that grid, "
         "not steps from where the drag began), `snap_rotation` (degrees: turns land on whole steps), `snap_scale` (of the "
         "size). While snapping: `grid_anchor` (which point lands on the grid: automatic, the thing's origin where it "
         "lies on a face of its box, else the box's low face; pivot; corner, the box's low corner), `snap_pieces` (a "
         "moved thing clicks flush with the faces of things within `snap_reach` metres, so modular walls, floors and "
         "roofs meet edge to edge), `show_grid` (the grid drawn under what is moved or dropped). The build tool (key "
         "B): clicks on the ground put points on the module grid of the building set `build_set` (Ctrl held: off it), "
         "Enter or a double click builds walls through them (build_walls), or with `build_mode` building a building "
         "round them (build_building: `build_storeys` storeys, 1 to 50, floors, and a roof at `build_pitch` degrees "
         "unless `build_roof` is false, `build_roof_shape` auto, flat, gable or hip, `build_overhang` metres past the walls, with `build_roof_edges` the set's trim or gutter along its edges; windows every `build_windows`th wall, "
         "0 to 16, 0 none; `build_door`; `build_stairs`; with `build_living` a living one, add_building); clicking the first point again builds the room or closes the walls; Shift: sides at "
         "eighths of a turn, whole modules long; Backspace takes the last point back, Esc all. The blockout tool (key G, blockout.h): a drag on any surface draws a block's footprint on the grid (`snap_position` apart; Ctrl held: off it; Shift: square), the mouse then pulls its height and a click puts it down (add_block) as `blockout_shape` (box, ramp, stairs, cylinder, doorway, window, arch, room; keys 1 to 8) coloured `blockout_colour`, a person's height (1.8 m) drawn beside it while `blockout_figure`; `blockout_height` the height the next starts at. The picked block's faces carry squares: drag one to push or pull that face on the grid (set_block push), Shift-drag to pull a new box out of it; [ and ] halve and double the grid, T turns the picked block a quarter turn. Any part, all checked first. View state: not undoable. Returns the tool as it is now.",
         Json::parse(R"({"type": "object", "additionalProperties": false, "properties": {
             "tool": {"type": "string", "enum": ["pick", "position", "rotation", "scale", "build", "blockout"]},
             "blockout_shape": {"type": "string", "enum": ["box", "ramp", "stairs", "cylinder", "doorway", "window", "arch", "room"]},
             "blockout_colour": {"type": "string", "enum": ["grey", "floor", "wall", "cover", "climb", "hazard", "water", "goal"]},
             "blockout_figure": {"type": "boolean"},
             "blockout_height": {"type": "number", "minimum": 0.01, "maximum": 10000},
             "build_set": {"type": "string", "minLength": 1, "maxLength": 128},
             "build_mode": {"type": "string", "enum": ["walls", "building"]},
             "build_pitch": {"type": "number", "minimum": 5, "maximum": 75},
             "build_overhang": {"type": "number", "minimum": 0, "maximum": 2},
             "build_roof_edges": {"type": "boolean"},
             "build_storeys": {"type": "integer", "minimum": 1, "maximum": 50},
             "build_roof": {"type": "boolean"},
             "build_roof_shape": {"type": "string", "enum": ["auto", "flat", "gable", "hip"]},
             "build_windows": {"type": "integer", "minimum": 0, "maximum": 16},
             "build_door": {"type": "boolean"},
             "build_stairs": {"type": "boolean"},
             "build_living": {"type": "boolean"},
             "local": {"type": "boolean"},
             "snap": {"type": "boolean"},
             "snap_position": {"type": "number", "minimum": 0.001, "maximum": 100},
             "snap_rotation": {"type": "number", "minimum": 1, "maximum": 90},
             "snap_scale": {"type": "number", "minimum": 0.001, "maximum": 10},
             "grid_anchor": {"type": "string", "enum": ["automatic", "pivot", "corner"]},
             "snap_pieces": {"type": "boolean"},
             "snap_reach": {"type": "number", "minimum": 0.01, "maximum": 10},
             "show_grid": {"type": "boolean"}}})"),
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
             if (args.contains("grid_anchor")) {
                 const std::string name = args["grid_anchor"].get<std::string>();
                 const std::optional<GridAnchor> anchor = grid_anchor_from_string(name.c_str());
                 if (!anchor) return CommandResult::failure("no grid anchor " + name);
                 t.grid_anchor = *anchor;
             }
             if (args.contains("snap_pieces")) t.snap_pieces = args["snap_pieces"].get<bool>();
             if (args.contains("snap_reach")) t.snap_reach = args["snap_reach"].get<float>();
             if (args.contains("show_grid")) t.show_grid = args["show_grid"].get<bool>();
             if (args.contains("build_set")) {
                 const std::string name = args["build_set"].get<std::string>();
                 const bool known = std::any_of(state.scene.building_sets.begin(), state.scene.building_sets.end(),
                                                [&](const world::BuildingSet& b) { return b.name == name; });
                 if (!known) return CommandResult::failure("no building set named \"" + name + "\" (get_building_sets lists them)");
                 t.build_set = name;
             }
             if (args.contains("build_mode")) {
                 t.build_mode = args["build_mode"] == "building" ? ViewportTool::BuildMode::building : ViewportTool::BuildMode::walls;
             }
             if (args.contains("build_pitch")) t.build_pitch = args["build_pitch"].get<float>();
             if (args.contains("build_overhang")) t.build_overhang = args["build_overhang"].get<float>();
             if (args.contains("build_roof_edges")) t.build_roof_edges = args["build_roof_edges"].get<bool>();
             if (args.contains("build_storeys")) t.build_storeys = args["build_storeys"].get<u32>();
             if (args.contains("build_roof")) t.build_roof = args["build_roof"].get<bool>();
             if (args.contains("build_roof_shape")) t.build_roof_shape = args["build_roof_shape"].get<std::string>();
             if (args.contains("build_windows")) t.build_windows = args["build_windows"].get<u32>();
             if (args.contains("build_door")) t.build_door = args["build_door"].get<bool>();
             if (args.contains("build_stairs")) t.build_stairs = args["build_stairs"].get<bool>();
             if (args.contains("build_living")) t.build_living = args["build_living"].get<bool>();
             if (args.contains("blockout_shape")) t.blockout_shape = args["blockout_shape"].get<std::string>();
             if (args.contains("blockout_colour")) t.blockout_colour = args["blockout_colour"].get<std::string>();
             if (args.contains("blockout_figure")) t.blockout_figure = args["blockout_figure"].get<bool>();
             if (args.contains("blockout_height")) t.blockout_height = args["blockout_height"].get<float>();
             // (Building with no set named: the first there is.)
             const bool gone = std::none_of(state.scene.building_sets.begin(), state.scene.building_sets.end(),
                                            [&](const world::BuildingSet& b) { return b.name == t.build_set; });
             if (t.kind == ViewportTool::Kind::build && gone && !state.scene.building_sets.empty()) {
                 t.build_set = state.scene.building_sets.front().name;
             }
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
