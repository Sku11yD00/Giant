#pragma once
// Prefabs (Scene::prefabs): reusable groups of whole entities placed as
// instances, each instance's entities linked to the prefab (PrefabLink).
// What an instance's entity has made its own is not stored: it is whatever
// field group differs from the prefab's part placed at the instance's
// origin (an override). So a change to a prefab reaches each instance's
// entities for the field groups that matched the part before the change,
// and leaves the others alone. Pure functions over the scene's data: the
// editor's prefab commands use them and record the undo.

#include "giant/world/scene.h"

#include <optional>
#include <span>
#include <string_view>
#include <vector>

namespace giant::world {

// The groups of an entity's fields an instance's entity can make its own.
enum class PrefabField : u8 {
    name,
    transform, // its place relative to the instance's origin
    shape,     // shape, mesh and kit
    material,  // material and its parts' looks
    decal,
    cloth,
    swing,
    lamp,
    mirror,
    effect,
    hair,
    visible,
    body,      // body and mass
    animation,
    rope,
    character, // its shapes and jiggle
};
constexpr usize k_prefab_field_count = 16;
using PrefabFields = u32; // a bit (1 << field) for each
constexpr PrefabFields k_all_prefab_fields = (PrefabFields{1} << k_prefab_field_count) - 1;
constexpr PrefabFields prefab_bit(PrefabField f) { return PrefabFields{1} << static_cast<u32>(f); }
const char* to_string(PrefabField field);
std::optional<PrefabField> prefab_field_from_string(std::string_view name);

// `local` placed at `origin` (as a kit's piece in its placement: scaled,
// turned, moved), and back: the place relative to `origin` of what is at `placed`.
Transform place_at(const Transform& origin, const Transform& local);
Transform relative_to(const Transform& origin, const Transform& placed);
// Two places the same but for rounding (a millimetre's hundredth, a hair of turn).
bool same_place(const Transform& a, const Transform& b);

// The field groups in which `member` differs from `part` placed at the member's origin.
PrefabFields prefab_overrides(const Entity& member, const Entity& part);
// Copies one field group from `from` to `to` (the transform as it stands: give placed ones).
void copy_prefab_field(PrefabField field, const Entity& from, Entity& to);
// The entity `part` makes at `link`'s origin, linked by `link` (part = the part's key), id 0;
// with `own`, the groups in `keep` taken from it (and its id).
Entity prefab_member(const Entity& part, const PrefabLink& link, const Entity* own = nullptr, PrefabFields keep = 0);
// `entity` as a part: its place relative to `origin`, no id, no link.
Entity prefab_part(const Entity& entity, const Transform& origin, u64 key);
// The ends of `rope` tied to one of `members` (each an entity's id and its part's key) tied to that part
// instead: a part, or a member, whose rope goes with its own instance. And back: tied to the entity that
// is that part.
struct PartOf {
    EntityId id = 0;
    u64 part = 0;
};
void tie_to_parts(RopeSettings& rope, std::span<const PartOf> members);
void tie_to_entities(RopeSettings& rope, std::span<const PartOf> members);
// The entity an end of the rope `rope` is tied to: its id, 0 for one not tied or whose part is not there.
// (A tie by part looks through the scene's list.)
EntityId tied_to(const Scene& scene, const Entity& rope, const RopeTie& tie);
// The key a new part takes: never one used before (Prefab::next_key, past every key in use).
u64 next_part_key(const Prefab& prefab);
const Entity* find_part(const Prefab& prefab, u64 key);

// A prefab's instances in the scene, by instance in the order first met,
// their entities in list order.
struct PrefabInstance {
    EntityId instance = 0;
    Transform origin; // the first member's
    std::vector<EntityId> members;
};
std::vector<PrefabInstance> prefab_instances(const Scene& scene, std::string_view name);
// The members of one instance (its entities linked to `name` with that instance id).
PrefabInstance prefab_instance(const Scene& scene, std::string_view name, EntityId instance);

// What brings the instances of a prefab changed from `before` to `after`
// in line: entities to change (whole, with their ids), entities to remove
// (their parts are gone), entities to add (id 0; parts new to it). An
// entity's groups that differed from the `before` part stay its own.
// `only`: that instance alone (0: every instance).
struct PrefabUpdate {
    std::vector<Entity> changed;
    std::vector<EntityId> removed;
    std::vector<Entity> added;
    bool empty() const { return changed.empty() && removed.empty() && added.empty(); }
};
PrefabUpdate update_instances(const Scene& scene, const Prefab& before, const Prefab& after, EntityId only = 0);

} // namespace giant::world
