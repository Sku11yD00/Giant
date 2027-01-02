// Prefab commands (world/prefab.h): make a prefab from entities, place it,
// apply an instance's changes to it (and so to every instance), revert an
// instance's entities to it, move or unpack an instance, list, rename and
// delete prefabs. Every change is one undo step.
#include "editor_commands.h"
#include "world_streaming.h"

#include "giant/core/assert.h"
#include "giant/world/prefab.h"

#include <algorithm>
#include <memory>
#include <unordered_map>
#include <unordered_set>

namespace giant::editor {

namespace {

using ai::CommandContext;
using ai::CommandResult;
using ai::Json;
using world::Entity;
using world::EntityId;
using world::Prefab;
using world::PrefabFields;

void add(ai::CommandRegistry& registry, ai::CommandDesc desc) {
    const bool added = registry.add(std::move(desc));
    GIANT_ASSERT(added, "prefab command could not be registered");
}

Json dvec3_json(const DVec3& v) { return Json::array({v.x, v.y, v.z}); }
Json vec3_json(const Vec3& v) { return Json::array({v.x, v.y, v.z}); }
DVec3 dvec3_from(const Json& j) { return {j[0].get<double>(), j[1].get<double>(), j[2].get<double>()}; }

Json triple(double minimum, double maximum, const char* description) {
    return {{"type", "array"},
            {"minItems", 3},
            {"maxItems", 3},
            {"items", {{"type", "number"}, {"minimum", minimum}, {"maximum", maximum}}},
            {"description", description}};
}

Json id_schema(const char* description) {
    return {{"type", "integer"}, {"minimum", 1}, {"maximum", 9007199254740991.0}, {"description", description}};
}

Json fields_schema(const char* description) {
    Json names = Json::array();
    for (usize i = 0; i < world::k_prefab_field_count; ++i) names.push_back(world::to_string(static_cast<world::PrefabField>(i)));
    return {{"type", "array"},
            {"minItems", 1},
            {"maxItems", world::k_prefab_field_count},
            {"items", {{"type", "string"}, {"enum", names}}},
            {"description", description}};
}

Json rotation_schema() {
    return {{"type", "object"},
            {"additionalProperties", false},
            {"properties",
             {{"pitch", {{"type", "number"}, {"minimum", -360}, {"maximum", 360}}},
              {"yaw", {{"type", "number"}, {"minimum", -360}, {"maximum", 360}}},
              {"roll", {{"type", "number"}, {"minimum", -360}, {"maximum", 360}}}}},
            {"description", "Degrees."}};
}

PrefabFields fields_from(const Json& args, const char* key) {
    if (!args.contains(key)) return world::k_all_prefab_fields;
    PrefabFields out = 0;
    for (const Json& f : args[key]) out |= world::prefab_bit(*world::prefab_field_from_string(f.get<std::string>()));
    return out;
}

Json fields_json(PrefabFields fields) {
    Json out = Json::array();
    for (usize i = 0; i < world::k_prefab_field_count; ++i) {
        const auto f = static_cast<world::PrefabField>(i);
        if ((fields & world::prefab_bit(f)) != 0) out.push_back(world::to_string(f));
    }
    return out;
}

Json transform_json(const world::Transform& t) {
    const EulerDegrees r = euler_from_quat(t.rotation);
    return {{"position", dvec3_json(t.position)},
            {"rotation", {{"pitch", r.pitch}, {"yaw", r.yaw}, {"roll", r.roll}}},
            {"scale", vec3_json(t.scale)}};
}

// Instances in a streamed world's cells not loaded now cannot be reached: refused then.
std::optional<std::string> unreachable(const EditorState& state, const std::string& what) {
    if (state.world != nullptr && state.world->active(state.scene_generation) && !state.world->all_loaded()) {
        return "cells of the open world not loaded now may hold instances of \"" + what +
               "\": load them all (set_world_streaming load_radius) first";
    }
    return std::nullopt;
}

// An entity linked to a prefab the scene has (else none: its link is stale).
const Prefab* prefab_of(const EditorState& state, const Entity& e) {
    return e.prefab.name.empty() ? nullptr : state.scene.find_prefab(e.prefab.name);
}

// The members of the instance `id` is in, in list order.
std::vector<EntityId> members_of(const EditorState& state, const Entity& e) {
    return world::prefab_instance(state.scene, e.prefab.name, e.prefab.instance).members;
}

std::vector<world::PartOf> parts_of(const EditorState& state, const std::vector<EntityId>& members) {
    std::vector<world::PartOf> out;
    out.reserve(members.size());
    for (const EntityId id : members) out.push_back({id, state.scene.find(id)->prefab.part});
    return out;
}

// A change to entities and the prefab list in one undo step: entities set
// whole (by id), removed, added (their ids given when done).
struct Edit {
    bool prefabs_changed = false; // (only then are the lists kept: most steps change entities alone)
    std::vector<Prefab> prefabs_before;
    std::vector<Prefab> prefabs_after;
    std::vector<Entity> set_before;
    std::vector<Entity> set_after;
    std::vector<world::Scene::Removed> removed;
    std::vector<Entity> added;
};

// Does `edit` (its prefabs_after, set_after, removed ids in `remove`, added),
// filling in what undo needs; false (nothing changed) when ids ran out.
bool run(EditorState& state, Edit& edit, std::span<const EntityId> remove) {
    for (Entity& e : edit.added) {
        const EntityId id = state.scene.add(e);
        if (id == 0) {
            for (const Entity& done : edit.added) {
                if (done.id != 0) state.scene.remove(done.id);
            }
            return false;
        }
        e.id = id;
    }
    // (An added member of an instance made here takes the instance's id once known: the caller's.)
    for (const Entity& e : edit.set_after) {
        const Entity* now = state.scene.find(e.id);
        GIANT_ASSERT(now != nullptr, "a prefab edit sets an entity that is gone");
        edit.set_before.push_back(*now);
        *state.scene.modify(e.id) = e;
    }
    edit.removed = state.scene.remove_many(remove);
    if (edit.prefabs_changed) state.scene.prefabs = edit.prefabs_after;
    if (state.scene.find(state.selected) == nullptr) state.selected = 0;
    return true;
}

void record(EditorState& state, CommandContext& context, std::shared_ptr<const Edit> edit) {
    ai::Change change = scene_change(
        state,
        [&state, edit] {
            std::vector<EntityId> added;
            for (const Entity& e : edit->added) added.push_back(e.id);
            state.scene.remove_many(added);
            std::vector<world::Scene::Removed> back;
            for (const auto& r : edit->removed) {
                if (state.scene.find(r.entity.id) == nullptr) back.push_back(r);
            }
            state.scene.restore_many(std::move(back));
            for (const Entity& e : edit->set_before) {
                if (Entity* target = state.scene.modify(e.id)) *target = e;
            }
            if (edit->prefabs_changed) state.scene.prefabs = edit->prefabs_before;
            if (state.scene.find(state.selected) == nullptr) state.selected = 0;
        },
        [&state, edit] {
            for (const Entity& e : edit->set_after) {
                if (Entity* target = state.scene.modify(e.id)) *target = e;
            }
            std::vector<EntityId> removed;
            for (const auto& r : edit->removed) removed.push_back(r.entity.id);
            state.scene.remove_many(removed);
            for (const Entity& e : edit->added) {
                if (state.scene.find(e.id) == nullptr) state.scene.add(e);
            }
            if (edit->prefabs_changed) state.scene.prefabs = edit->prefabs_after;
            if (state.scene.find(state.selected) == nullptr) state.selected = 0;
        });
    change.entities_only = !edit->prefabs_changed;
    context.record(std::move(change));
}

// Adds `update` to `edit` (entities to set, remove, add).
void take(Edit& edit, std::vector<EntityId>& remove, world::PrefabUpdate update) {
    for (Entity& e : update.changed) edit.set_after.push_back(std::move(e));
    remove.insert(remove.end(), update.removed.begin(), update.removed.end());
    for (Entity& e : update.added) edit.added.push_back(std::move(e));
}

Json instance_json(const EditorState& state, const Prefab& prefab, const world::PrefabInstance& in) {
    Json members = Json::array();
    for (const EntityId id : in.members) {
        const Entity& e = *state.scene.find(id);
        Json m = {{"id", id}, {"part", e.prefab.part}, {"name", e.name}};
        if (const Entity* part = world::find_part(prefab, e.prefab.part)) {
            m["overrides"] = fields_json(world::prefab_overrides(e, *part));
        } else {
            m["overrides"] = Json::array();
            m["part_gone"] = true;
        }
        members.push_back(std::move(m));
    }
    std::unordered_set<u64> present;
    for (const EntityId id : in.members) present.insert(state.scene.find(id)->prefab.part);
    Json missing = Json::array();
    for (const Entity& p : prefab.parts) {
        if (!present.contains(p.id)) missing.push_back(p.id);
    }
    Json out = {{"instance", in.instance}, {"origin", transform_json(in.origin)}, {"members", std::move(members)}};
    if (!missing.empty()) out["missing_parts"] = std::move(missing);
    return out;
}

// Why `e` cannot become part of a prefab, if it cannot.
std::optional<std::string> refused_part(const Entity& e) {
    if (e.person != 0) return "entity " + std::to_string(e.id) + " stands for a person";
    if (!e.prefab.name.empty()) {
        return "entity " + std::to_string(e.id) + " is already in instance " + std::to_string(e.prefab.instance) +
               " of prefab \"" + e.prefab.name + "\" (an entity is in one instance at most, and prefabs do not nest: "
               "unpack_prefab it first)";
    }
    if (e.building.building != 0) {
        return "entity " + std::to_string(e.id) + " is a living building's piece (it is made again with its building): release_building it first, or duplicate the piece";
    }
    return std::nullopt;
}

// An entity still linked to a prefab of this name (one that is gone: undone, or a hand-edited file).
std::optional<EntityId> linked_to(const world::Scene& scene, const std::string& name) {
    for (const Entity& e : scene.entities()) {
        if (e.person == 0 && e.prefab.name == name) return e.id;
    }
    return std::nullopt;
}

} // namespace

void register_prefab_commands(ai::CommandRegistry& registry, EditorState& state) {
    const Json name_schema = {{"type", "string"}, {"minLength", 1}, {"maxLength", world::k_max_name_bytes}};

    add(registry,
        {"create_prefab",
         "Makes a prefab (Unity's and Godot's): a reusable group of whole entities (a lamp post with its lamp and "
         "sign, a camp) from_entities, every field kept (lamps, effects, bodies, swing, hair), their places "
         "relative to origin (default: the first entity's). Those entities become its first instance. "
         "place_prefab places more; apply_prefab takes an instance's changes into the prefab and so into every "
         "instance (what an instance's entity changed itself stays its own: an override); revert_prefab undoes "
         "an instance's own changes. Prefabs do not nest (an entity already in an instance is refused). Undoable.",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"required", {"name", "from_entities"}},
              {"properties",
               {{"name", name_schema},
                {"from_entities",
                 {{"type", "array"}, {"minItems", 1}, {"maxItems", world::k_max_prefab_parts}, {"items", id_schema("")}}},
                {"origin", triple(-1e8, 1e8, "The prefab's origin in the world (default: the first entity's position).")}}}},
         false,
         [&state](const Json& args, CommandContext& context) {
             const std::string name = args["name"].get<std::string>();
             if (state.scene.find_prefab(name) != nullptr) return CommandResult::failure("a prefab named \"" + name + "\" exists");
             if (const auto stale = linked_to(state.scene, name)) {
                 return CommandResult::failure("entity " + std::to_string(*stale) + " is still linked to a prefab named \"" + name +
                                               "\" that is gone: unpack_prefab it, or give another name");
             }
             if (state.scene.prefabs.size() >= world::k_max_prefabs) {
                 return CommandResult::failure("the scene has " + std::to_string(world::k_max_prefabs) + " prefabs, the most it can");
             }
             std::vector<EntityId> ids;
             for (const Json& j : args["from_entities"]) {
                 const EntityId id = j.get<EntityId>();
                 const Entity* e = state.scene.find(id);
                 if (e == nullptr) return CommandResult::failure("no entity with id " + std::to_string(id));
                 if (const auto why = refused_part(*e)) return CommandResult::failure(*why);
                 if (std::find(ids.begin(), ids.end(), id) == ids.end()) ids.push_back(id);
             }
             world::Transform origin;
             origin.position = args.contains("origin") ? dvec3_from(args["origin"]) : state.scene.find(ids[0])->transform.position;
             Prefab prefab;
             prefab.name = name;
             world::PrefabLink link{name, 0, ids[0], origin};
             Edit edit;
             edit.prefabs_before = state.scene.prefabs;
             u64 key = 1;
             std::vector<world::PartOf> part_of; // (a rope tied to another of them goes with its own instance's)
             for (usize i = 0; i < ids.size(); ++i) part_of.push_back({ids[i], i + 1});
             for (const EntityId id : ids) {
                 Entity e = *state.scene.find(id);
                 world::tie_to_parts(e.rope, part_of);
                 prefab.parts.push_back(world::prefab_part(e, origin, key));
                 Entity linked = e;
                 linked.prefab = link;
                 linked.prefab.part = key;
                 edit.set_after.push_back(std::move(linked));
                 ++key;
             }
             prefab.next_key = key;
             edit.prefabs_changed = true;
             edit.prefabs_after = edit.prefabs_before;
             edit.prefabs_after.push_back(prefab);
             run(state, edit, {});
             record(state, context, std::make_shared<const Edit>(std::move(edit)));
             return CommandResult::success({{"name", name}, {"parts", prefab.parts.size()}, {"instance", ids[0]}});
         }});

    add(registry,
        {"place_prefab",
         "Places a prefab: a new instance, its entities made from the prefab's parts at position (rotation, scale: "
         "the whole group's). Selects its first entity. Returns the instance (the id of its first entity, which "
         "names it) and its entities' ids. Undoable.",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"required", {"name", "position"}},
              {"properties",
               {{"name", name_schema},
                {"position", triple(-1e8, 1e8, "Where its origin goes, metres.")},
                {"rotation", rotation_schema()},
                {"scale", triple(0.0001, 1e6, "Times the prefab's size on each axis (default 1).")}}}},
         false,
         [&state](const Json& args, CommandContext& context) {
             const std::string name = args["name"].get<std::string>();
             const Prefab* prefab = state.scene.find_prefab(name);
             if (prefab == nullptr) return CommandResult::failure("no prefab named \"" + name + "\" (get_prefabs lists them)");
             world::PrefabLink link;
             link.name = name;
             link.origin.position = dvec3_from(args["position"]);
             if (args.contains("rotation")) {
                 const Json& r = args["rotation"];
                 link.origin.rotation = quat_from_euler({r.value("pitch", 0.0f), r.value("yaw", 0.0f), r.value("roll", 0.0f)});
             }
             if (args.contains("scale")) {
                 const Json& s = args["scale"];
                 link.origin.scale = {s[0].get<float>(), s[1].get<float>(), s[2].get<float>()};
             }
             Edit edit;
             for (const Entity& p : prefab->parts) edit.added.push_back(world::prefab_member(p, link));
             if (!run(state, edit, {})) return CommandResult::failure("no entity ids are left");
             // The instance is named by its first entity's id.
             const EntityId instance = edit.added.front().id;
             Json ids = Json::array();
             for (Entity& e : edit.added) {
                 e.prefab.instance = instance;
                 state.scene.modify(e.id)->prefab.instance = instance;
                 ids.push_back(e.id);
             }
             state.selected = instance;
             state.placed_pick.reset();
             record(state, context, std::make_shared<const Edit>(std::move(edit)));
             return CommandResult::success({{"name", name}, {"instance", instance}, {"ids", std::move(ids)}});
         }});

    add(registry,
        {"get_prefabs",
         "The scene's prefabs: name, parts (key, name, shape) and how many instances. With name: that prefab's "
         "parts in full and its instances, each with its origin, its entities and what each has made its own "
         "(`overrides`: field groups that differ from the prefab's part) and `missing_parts` (deleted from that "
         "instance alone). With id: the instance that entity is in.",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"properties",
               {{"name", name_schema},
                {"id", id_schema("An entity in an instance.")},
                {"limit", {{"type", "integer"}, {"minimum", 1}, {"maximum", 10000},
                           {"description", "With name: at most this many instances listed (default 100), from offset."}}},
                {"offset", {{"type", "integer"}, {"minimum", 0}, {"maximum", 1e9}}}}}},
         true,
         [&state](const Json& args, CommandContext&) {
             if (args.contains("id")) {
                 const EntityId id = args["id"].get<EntityId>();
                 const Entity* e = state.scene.find(id);
                 if (e == nullptr) return CommandResult::failure("no entity with id " + std::to_string(id));
                 const Prefab* prefab = prefab_of(state, *e);
                 if (prefab == nullptr) return CommandResult::success({{"id", id}, {"prefab", nullptr}});
                 Json out = instance_json(state, *prefab, world::prefab_instance(state.scene, prefab->name, e->prefab.instance));
                 out["prefab"] = prefab->name;
                 return CommandResult::success(std::move(out));
             }
             Json list = Json::array();
             for (const Prefab& p : state.scene.prefabs) {
                 if (args.contains("name") && args["name"].get<std::string>() != p.name) continue;
                 const auto instances = world::prefab_instances(state.scene, p.name);
                 Json parts = Json::array();
                 for (const Entity& part : p.parts) {
                     Json j = {{"key", part.id}, {"name", part.name}, {"shape", world::to_string(part.shape)}};
                     if (args.contains("name")) {
                         j["transform"] = transform_json(part.transform);
                         if (!part.mesh.empty()) j["mesh"] = part.mesh;
                         if (!part.kit.empty()) j["kit"] = part.kit;
                         j["lamp"] = part.lamp.on;
                         j["effect"] = part.effect.on ? Json(part.effect.effect) : Json(nullptr);
                         j["body"] = world::to_string(part.body);
                     }
                     parts.push_back(std::move(j));
                 }
                 Json item = {{"name", p.name}, {"parts", std::move(parts)}, {"instances", instances.size()}};
                 if (args.contains("name")) {
                     Json each = Json::array();
                     const usize from = args.value("offset", usize{0});
                     const usize most = args.value("limit", usize{100});
                     for (usize k = from; k < instances.size() && k < from + most; ++k) each.push_back(instance_json(state, p, instances[k]));
                     item["instance_count"] = instances.size();
                     item["instances"] = std::move(each);
                 }
                 list.push_back(std::move(item));
             }
             if (args.contains("name") && list.empty()) {
                 return CommandResult::failure("no prefab named \"" + args["name"].get<std::string>() + "\"");
             }
             return CommandResult::success({{"prefabs", std::move(list)}});
         }});

    add(registry,
        {"apply_prefab",
         "Takes the changes of the instance entity id is in into its prefab, and so into every other instance "
         "(each keeps what it made its own). Only the field groups in fields (default all). add: other entities "
         "(not in any instance) become new parts, here and in every instance. remove_missing: parts this instance "
         "deleted are removed from the prefab, and so from every instance. Undoable.",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"required", {"id"}},
              {"properties",
               {{"id", id_schema("An entity in the instance.")},
                {"fields", fields_schema("Which field groups to apply (default all).")},
                {"ids", {{"type", "array"}, {"minItems", 1}, {"maxItems", world::k_max_prefab_parts}, {"items", id_schema("")},
                         {"description", "Only these entities of the instance have their changes applied (default all of it)."}}},
                {"add", {{"type", "array"}, {"minItems", 1}, {"maxItems", world::k_max_prefab_parts}, {"items", id_schema("")}}},
                {"remove_missing", {{"type", "boolean"}}}}}},
         false,
         [&state](const Json& args, CommandContext& context) {
             const EntityId id = args["id"].get<EntityId>();
             const Entity* e = state.scene.find(id);
             if (e == nullptr) return CommandResult::failure("no entity with id " + std::to_string(id));
             const Prefab* found = prefab_of(state, *e);
             if (found == nullptr) return CommandResult::failure("entity " + std::to_string(id) + " is in no prefab's instance");
             if (const auto why = unreachable(state, found->name)) return CommandResult::failure(*why);
             const PrefabFields fields = fields_from(args, "fields");
             const Prefab before = *found;
             Prefab after = before;
             const std::vector<EntityId> members = members_of(state, *e);
             std::vector<EntityId> chosen = members;
             if (args.contains("ids")) {
                 chosen.clear();
                 for (const Json& j : args["ids"]) {
                     const EntityId c = j.get<EntityId>();
                     if (std::find(members.begin(), members.end(), c) == members.end()) {
                         return CommandResult::failure("entity " + std::to_string(c) + " is not in instance " +
                                                       std::to_string(e->prefab.instance));
                     }
                     chosen.push_back(c);
                 }
             }
             const world::Transform origin = e->prefab.origin;
             Edit edit;
             edit.prefabs_changed = true;
             edit.prefabs_before = state.scene.prefabs;
             // This instance's own changes go into the parts.
             std::vector<u64> present;
             std::vector<world::PartOf> part_of = parts_of(state, members);
             if (args.contains("add")) { // (those that join too: their keys in the order given, as below)
                 u64 key = world::next_part_key(after);
                 for (const Json& j : args["add"]) {
                     const EntityId a = j.get<EntityId>();
                     if (std::none_of(part_of.begin(), part_of.end(), [&](const world::PartOf& p) { return p.id == a; })) part_of.push_back({a, key++});
                 }
             }
             for (const EntityId m : members) {
                 Entity member = *state.scene.find(m);
                 world::tie_to_parts(member.rope, part_of);
                 present.push_back(member.prefab.part);
                 if (std::find(chosen.begin(), chosen.end(), m) == chosen.end()) continue;
                 for (Entity& part : after.parts) {
                     if (part.id != member.prefab.part) continue;
                     const PrefabFields own = world::prefab_overrides(member, part) & fields;
                     const Entity as_part = world::prefab_part(member, origin, part.id);
                     for (usize i = 0; i < world::k_prefab_field_count; ++i) {
                         const auto f = static_cast<world::PrefabField>(i);
                         if ((own & world::prefab_bit(f)) != 0) world::copy_prefab_field(f, as_part, part);
                     }
                 }
             }
             if (args.value("remove_missing", false)) {
                 std::erase_if(after.parts, [&](const Entity& p) {
                     return std::find(present.begin(), present.end(), p.id) == present.end();
                 });
                 if (after.parts.empty()) return CommandResult::failure("that would leave the prefab no parts");
             }
             std::vector<EntityId> joining;
             if (args.contains("add")) {
                 u64 key = world::next_part_key(after);
                 for (const Json& j : args["add"]) {
                     const EntityId a = j.get<EntityId>();
                     const Entity* other = state.scene.find(a);
                     if (other == nullptr) return CommandResult::failure("no entity with id " + std::to_string(a));
                     if (const auto why = refused_part(*other)) return CommandResult::failure(*why);
                     if (std::find(joining.begin(), joining.end(), a) != joining.end()) continue;
                     if (after.parts.size() >= world::k_max_prefab_parts) {
                         return CommandResult::failure("a prefab has at most " + std::to_string(world::k_max_prefab_parts) + " parts");
                     }
                     Entity linked = *other;
                     world::tie_to_parts(linked.rope, part_of);
                     after.parts.push_back(world::prefab_part(linked, origin, key));
                     linked.prefab = e->prefab;
                     linked.prefab.part = key;
                     edit.set_after.push_back(std::move(linked));
                     joining.push_back(a);
                     ++key;
                 }
                 after.next_key = key;
             }
             if (after == before) return CommandResult::success({{"name", before.name}, {"changed", 0}, {"applied", false}});
             // Every instance (this one too: its added entities are now its parts') follows.
             std::vector<EntityId> remove;
             world::PrefabUpdate update = world::update_instances(state.scene, before, after);
             // (A rope of this instance tied to one that joins is tied to it as a part from now on, as its own part is.)
             for (const EntityId m : members) {
                 Entity member = *state.scene.find(m);
                 const world::RopeSettings had = member.rope;
                 world::tie_to_parts(member.rope, part_of);
                 if (member.rope == had) continue;
                 const auto changed = std::find_if(update.changed.begin(), update.changed.end(), [&](const Entity& c) { return c.id == m; });
                 if (changed != update.changed.end()) world::tie_to_parts(changed->rope, part_of);
                 else update.changed.push_back(std::move(member));
             }
             // (The joining entities are not yet linked in the scene: the other instances gain them as new
             // parts; this instance has them already.)
             std::erase_if(update.added, [&](const Entity& n) { return n.prefab.instance == e->prefab.instance; });
             const usize touched = update.changed.size() + update.added.size() + update.removed.size();
             take(edit, remove, std::move(update));
             edit.prefabs_after = state.scene.prefabs;
             for (Prefab& p : edit.prefabs_after) {
                 if (p.name == before.name) p = after;
             }
             if (!run(state, edit, remove)) return CommandResult::failure("no entity ids are left");
             record(state, context, std::make_shared<const Edit>(std::move(edit)));
             return CommandResult::success({{"name", after.name}, {"parts", after.parts.size()}, {"changed", touched}, {"applied", true}});
         }});

    add(registry,
        {"revert_prefab",
         "Undoes what an instance's entity made its own: entity id goes back to its prefab part in the field "
         "groups in fields (default all). instance: every entity of id's instance, and parts deleted from that "
         "instance come back. Undoable.",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"required", {"id"}},
              {"properties",
               {{"id", id_schema("An entity in the instance.")},
                {"fields", fields_schema("Which field groups to revert (default all).")},
                {"instance", {{"type", "boolean"}, {"description", "The whole instance, its deleted parts brought back."}}}}}},
         false,
         [&state](const Json& args, CommandContext& context) {
             const EntityId id = args["id"].get<EntityId>();
             const Entity* e = state.scene.find(id);
             if (e == nullptr) return CommandResult::failure("no entity with id " + std::to_string(id));
             const Prefab* prefab = prefab_of(state, *e);
             if (prefab == nullptr) return CommandResult::failure("entity " + std::to_string(id) + " is in no prefab's instance");
             const PrefabFields fields = fields_from(args, "fields");
             const bool whole = args.value("instance", false);
             if (whole) {
                 if (const auto why = unreachable(state, prefab->name)) return CommandResult::failure(*why);
             } else if (world::find_part(*prefab, e->prefab.part) == nullptr) {
                 return CommandResult::failure("entity " + std::to_string(id) + "'s part was removed from \"" + prefab->name +
                                               "\": nothing to revert to (unpack_prefab or delete it)");
             }
             const std::vector<EntityId> members = whole ? members_of(state, *e) : std::vector<EntityId>{id};
             Edit edit;
             std::vector<u64> present;
             for (const EntityId m : members) {
                 const Entity& member = *state.scene.find(m);
                 present.push_back(member.prefab.part);
                 const Entity* part = world::find_part(*prefab, member.prefab.part);
                 if (part == nullptr) continue;
                 const PrefabFields own = world::prefab_overrides(member, *part);
                 if ((own & fields) == 0) continue;
                 edit.set_after.push_back(world::prefab_member(*part, member.prefab, &member, own & ~fields));
             }
             if (whole) {
                 for (const Entity& p : prefab->parts) {
                     if (std::find(present.begin(), present.end(), p.id) != present.end()) continue;
                     edit.added.push_back(world::prefab_member(p, e->prefab));
                 }
             }
             const usize touched = edit.set_after.size() + edit.added.size();
             if (touched == 0) return CommandResult::success({{"reverted", 0}});
             if (!run(state, edit, {})) return CommandResult::failure("no entity ids are left");
             record(state, context, std::make_shared<const Edit>(std::move(edit)));
             return CommandResult::success({{"reverted", touched}});
         }});

    add(registry,
        {"move_prefab",
         "Moves, turns or scales the whole instance entity id is in, by its origin: each of its entities keeps "
         "its place relative to it (those moved on their own too). Undoable.",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"required", {"id"}},
              {"properties",
               {{"id", id_schema("An entity in the instance.")},
                {"position", triple(-1e8, 1e8, "Where its origin goes, metres.")},
                {"rotation", rotation_schema()},
                {"scale", triple(0.0001, 1e6, "Times the prefab's size on each axis.")}}}},
         false,
         [&state](const Json& args, CommandContext& context) {
             const EntityId id = args["id"].get<EntityId>();
             const Entity* e = state.scene.find(id);
             if (e == nullptr) return CommandResult::failure("no entity with id " + std::to_string(id));
             if (e->prefab.name.empty()) return CommandResult::failure("entity " + std::to_string(id) + " is in no prefab's instance");
             if (!args.contains("position") && !args.contains("rotation") && !args.contains("scale")) {
                 return CommandResult::failure("give position, rotation or scale");
             }
             if (const auto why = unreachable(state, e->prefab.name)) return CommandResult::failure(*why);
             const world::Transform from = e->prefab.origin;
             world::Transform to = from;
             if (args.contains("position")) to.position = dvec3_from(args["position"]);
             if (args.contains("rotation")) {
                 const EulerDegrees was = euler_from_quat(from.rotation);
                 const Json& r = args["rotation"];
                 to.rotation = quat_from_euler({r.value("pitch", was.pitch), r.value("yaw", was.yaw), r.value("roll", was.roll)});
             }
             if (args.contains("scale")) {
                 const Json& s = args["scale"];
                 to.scale = {s[0].get<float>(), s[1].get<float>(), s[2].get<float>()};
             }
             Edit edit;
             for (const EntityId m : members_of(state, *e)) {
                 Entity moved = *state.scene.find(m);
                 moved.transform = world::place_at(to, world::relative_to(from, moved.transform));
                 moved.prefab.origin = to;
                 edit.set_after.push_back(std::move(moved));
             }
             const EntityId instance = e->prefab.instance;
             run(state, edit, {});
             const usize moved = edit.set_before.size();
             record(state, context, std::make_shared<const Edit>(std::move(edit)));
             return CommandResult::success({{"instance", instance}, {"origin", transform_json(to)}, {"moved", moved}});
         }});

    add(registry,
        {"unpack_prefab",
         "Unlinks the instance entity id is in from its prefab: its entities stay as they are, plain entities "
         "a prefab's changes no longer reach. Undoable.",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"required", {"id"}},
              {"properties", {{"id", id_schema("An entity in the instance.")}}}},
         false,
         [&state](const Json& args, CommandContext& context) {
             const EntityId id = args["id"].get<EntityId>();
             const Entity* e = state.scene.find(id);
             if (e == nullptr) return CommandResult::failure("no entity with id " + std::to_string(id));
             if (e->prefab.name.empty()) return CommandResult::failure("entity " + std::to_string(id) + " is in no prefab's instance");
             // (A link to a prefab that is gone can always be cleared.)
             if (prefab_of(state, *e) != nullptr) {
                 if (const auto why = unreachable(state, e->prefab.name)) return CommandResult::failure(*why);
             }
             Edit edit;
             const std::vector<EntityId> members = members_of(state, *e);
             const std::vector<world::PartOf> part_of = parts_of(state, members);
             for (const EntityId m : members) {
                 Entity plain = *state.scene.find(m);
                 world::tie_to_entities(plain.rope, part_of);
                 plain.prefab = {};
                 edit.set_after.push_back(std::move(plain));
             }
             run(state, edit, {});
             const usize n = edit.set_after.size();
             record(state, context, std::make_shared<const Edit>(std::move(edit)));
             return CommandResult::success({{"unpacked", n}});
         }});

    add(registry,
        {"rename_prefab",
         "Renames a prefab; its instances follow. Undoable.",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"required", {"name", "new_name"}},
              {"properties", {{"name", name_schema}, {"new_name", name_schema}}}},
         false,
         [&state](const Json& args, CommandContext& context) {
             const std::string name = args["name"].get<std::string>();
             const std::string to = args["new_name"].get<std::string>();
             if (state.scene.find_prefab(name) == nullptr) return CommandResult::failure("no prefab named \"" + name + "\"");
             if (name == to) return CommandResult::success({{"name", to}});
             if (state.scene.find_prefab(to) != nullptr) return CommandResult::failure("a prefab named \"" + to + "\" exists");
             if (const auto stale = linked_to(state.scene, to)) {
                 return CommandResult::failure("entity " + std::to_string(*stale) + " is still linked to a prefab named \"" + to +
                                               "\" that is gone: unpack_prefab it, or give another name");
             }
             if (const auto why = unreachable(state, name)) return CommandResult::failure(*why);
             Edit edit;
             edit.prefabs_changed = true;
             edit.prefabs_before = state.scene.prefabs;
             edit.prefabs_after = state.scene.prefabs;
             for (Prefab& p : edit.prefabs_after) {
                 if (p.name == name) p.name = to;
             }
             for (const Entity& member : state.scene.entities()) {
                 if (member.prefab.name != name || member.person != 0) continue;
                 Entity renamed = member;
                 renamed.prefab.name = to;
                 edit.set_after.push_back(std::move(renamed));
             }
             run(state, edit, {});
             record(state, context, std::make_shared<const Edit>(std::move(edit)));
             return CommandResult::success({{"name", to}});
         }});

    add(registry,
        {"delete_prefab",
         "Removes a prefab. Refused while instances of it stand, unless unpack: true (they become plain "
         "entities). Undoable.",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"required", {"name"}},
              {"properties", {{"name", name_schema}, {"unpack", {{"type", "boolean"}}}}}},
         false,
         [&state](const Json& args, CommandContext& context) {
             const std::string name = args["name"].get<std::string>();
             if (state.scene.find_prefab(name) == nullptr) return CommandResult::failure("no prefab named \"" + name + "\"");
             if (const auto why = unreachable(state, name)) return CommandResult::failure(*why);
             Edit edit;
             edit.prefabs_changed = true;
             edit.prefabs_before = state.scene.prefabs;
             edit.prefabs_after = state.scene.prefabs;
             std::erase_if(edit.prefabs_after, [&](const Prefab& p) { return p.name == name; });
             std::unordered_map<EntityId, std::vector<world::PartOf>> parts; // by instance
             for (const Entity& member : state.scene.entities()) {
                 if (member.prefab.name == name && member.person == 0) parts[member.prefab.instance].push_back({member.id, member.prefab.part});
             }
             for (const Entity& member : state.scene.entities()) {
                 if (member.prefab.name != name || member.person != 0) continue;
                 Entity plain = member;
                 if (plain.rope.tie_start.part != 0 || plain.rope.tie_end.part != 0) {
                     world::tie_to_entities(plain.rope, parts[member.prefab.instance]);
                 }
                 plain.prefab = {};
                 edit.set_after.push_back(std::move(plain));
             }
             if (!edit.set_after.empty() && !args.value("unpack", false)) {
                 return CommandResult::failure(std::to_string(world::prefab_instances(state.scene, name).size()) +
                                               " instances of \"" + name + "\" stand; give unpack: true to make them plain entities");
             }
             const usize n = edit.set_after.size();
             run(state, edit, {});
             record(state, context, std::make_shared<const Edit>(std::move(edit)));
             return CommandResult::success({{"deleted", name}, {"unpacked", n}});
         }});
}

} // namespace giant::editor
