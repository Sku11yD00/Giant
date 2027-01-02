#include "giant/world/prefab.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <unordered_map>
#include <unordered_set>

namespace giant::world {

namespace {

constexpr std::array<const char*, k_prefab_field_count> k_field_names = {
    "name", "transform", "shape", "material", "decal", "cloth", "swing",
    "lamp", "mirror",    "effect", "hair",    "visible", "body", "animation",
    "rope", "character",
};

bool same_field(PrefabField field, const Entity& a, const Entity& b) {
    switch (field) {
    case PrefabField::name: return a.name == b.name;
    case PrefabField::transform: return same_place(a.transform, b.transform);
    case PrefabField::shape: return a.shape == b.shape && a.mesh == b.mesh && a.kit == b.kit;
    case PrefabField::material: return a.material == b.material && a.parts == b.parts;
    case PrefabField::decal: return a.decal == b.decal;
    case PrefabField::cloth: return a.cloth == b.cloth;
    case PrefabField::rope: return a.rope == b.rope;
    case PrefabField::swing: return a.swing == b.swing;
    case PrefabField::lamp: return a.lamp == b.lamp;
    case PrefabField::mirror: return a.mirror == b.mirror;
    case PrefabField::effect: return a.effect == b.effect;
    case PrefabField::hair: return a.hair == b.hair;
    case PrefabField::visible: return a.visible == b.visible;
    case PrefabField::body: return a.body == b.body && a.mass == b.mass && a.collision == b.collision;
    case PrefabField::animation: return a.animation == b.animation;
    case PrefabField::character: return a.character == b.character;
    }
    return true;
}

} // namespace

const char* to_string(PrefabField field) { return k_field_names[static_cast<usize>(field)]; }

std::optional<PrefabField> prefab_field_from_string(std::string_view name) {
    for (usize i = 0; i < k_prefab_field_count; ++i) {
        if (name == k_field_names[i]) return static_cast<PrefabField>(i);
    }
    return std::nullopt;
}

namespace {

// A quaternion turn of a double vector, in double (a part kilometres from its origin keeps its millimetres).
DVec3 turn(const Quat& q, const DVec3& v) {
    // (Made unit in double first: a float quaternion a ten-millionth long or short would scale a 50 km
    // offset by centimetres.)
    const double n = std::sqrt(static_cast<double>(q.x) * q.x + static_cast<double>(q.y) * q.y +
                               static_cast<double>(q.z) * q.z + static_cast<double>(q.w) * q.w);
    if (!(n > 0.0)) return v;
    const double x = q.x / n, y = q.y / n, z = q.z / n, w = q.w / n;
    // v + 2w (q x v) + 2 q x (q x v)
    const DVec3 u{x, y, z};
    const DVec3 c{u.y * v.z - u.z * v.y, u.z * v.x - u.x * v.z, u.x * v.y - u.y * v.x};
    const DVec3 cc{u.y * c.z - u.z * c.y, u.z * c.x - u.x * c.z, u.x * c.y - u.y * c.x};
    return {v.x + 2.0 * (w * c.x + cc.x), v.y + 2.0 * (w * c.y + cc.y), v.z + 2.0 * (w * c.z + cc.z)};
}

} // namespace

Transform place_at(const Transform& origin, const Transform& local) {
    const DVec3 scaled{local.position.x * origin.scale.x, local.position.y * origin.scale.y, local.position.z * origin.scale.z};
    Transform out;
    out.position = origin.position + turn(origin.rotation, scaled);
    out.rotation = normalize(origin.rotation * local.rotation);
    out.scale = {origin.scale.x * local.scale.x, origin.scale.y * local.scale.y, origin.scale.z * local.scale.z};
    return out;
}

Transform relative_to(const Transform& origin, const Transform& placed) {
    const DVec3 back = turn(conjugate(origin.rotation), placed.position - origin.position);
    Transform out;
    out.position = {back.x / origin.scale.x, back.y / origin.scale.y, back.z / origin.scale.z};
    out.rotation = normalize(conjugate(origin.rotation) * placed.rotation);
    out.scale = {placed.scale.x / origin.scale.x, placed.scale.y / origin.scale.y, placed.scale.z / origin.scale.z};
    return out;
}

bool same_place(const Transform& a, const Transform& b) {
    const DVec3 d = a.position - b.position;
    if (!(std::abs(d.x) <= 1e-4 && std::abs(d.y) <= 1e-4 && std::abs(d.z) <= 1e-4)) return false;
    const Quat& p = a.rotation;
    const Quat& q = b.rotation;
    // (q and -q: the same turn.) 1 - |dot| about angle^2 / 8: within about a hundredth of a degree.
    // (Each measured to its own length: a float quaternion's is a ten-millionth off one.)
    const auto length = [](const Quat& r) {
        return std::sqrt(static_cast<double>(r.x) * r.x + static_cast<double>(r.y) * r.y + static_cast<double>(r.z) * r.z +
                         static_cast<double>(r.w) * r.w);
    };
    const double dot = (static_cast<double>(p.x) * q.x + static_cast<double>(p.y) * q.y + static_cast<double>(p.z) * q.z +
                        static_cast<double>(p.w) * q.w) / (length(p) * length(q));
    if (!(1.0 - std::abs(dot) <= 4e-9)) return false;
    const auto near = [](float x, float y) { return std::abs(x - y) <= 1e-5f * std::max(std::abs(x), std::abs(y)); };
    return near(a.scale.x, b.scale.x) && near(a.scale.y, b.scale.y) && near(a.scale.z, b.scale.z);
}

PrefabFields prefab_overrides(const Entity& member, const Entity& part) {
    const Entity placed = prefab_member(part, member.prefab);
    PrefabFields out = 0;
    for (usize i = 0; i < k_prefab_field_count; ++i) {
        const auto f = static_cast<PrefabField>(i);
        if (!same_field(f, member, placed)) out |= prefab_bit(f);
    }
    return out;
}

void copy_prefab_field(PrefabField field, const Entity& from, Entity& to) {
    switch (field) {
    case PrefabField::name: to.name = from.name; break;
    case PrefabField::transform: to.transform = from.transform; break;
    case PrefabField::shape:
        to.shape = from.shape;
        to.mesh = from.mesh;
        to.kit = from.kit;
        break;
    case PrefabField::material:
        to.material = from.material;
        to.parts = from.parts;
        break;
    case PrefabField::decal: to.decal = from.decal; break;
    case PrefabField::cloth: to.cloth = from.cloth; break;
    case PrefabField::rope: to.rope = from.rope; break;
    case PrefabField::swing: to.swing = from.swing; break;
    case PrefabField::lamp: to.lamp = from.lamp; break;
    case PrefabField::mirror: to.mirror = from.mirror; break;
    case PrefabField::effect: to.effect = from.effect; break;
    case PrefabField::hair: to.hair = from.hair; break;
    case PrefabField::visible: to.visible = from.visible; break;
    case PrefabField::body:
        to.body = from.body;
        to.mass = from.mass;
        to.collision = from.collision;
        break;
    case PrefabField::animation: to.animation = from.animation; break;
    case PrefabField::character: to.character = from.character; break;
    }
}

Entity prefab_member(const Entity& part, const PrefabLink& link, const Entity* own, PrefabFields keep) {
    Entity out = part;
    out.id = 0;
    out.person = 0;
    out.transform = place_at(link.origin, part.transform);
    out.prefab = link;
    out.prefab.part = part.id;
    if (own != nullptr) {
        out.id = own->id;
        for (usize i = 0; i < k_prefab_field_count; ++i) {
            const auto f = static_cast<PrefabField>(i);
            if ((keep & prefab_bit(f)) != 0) copy_prefab_field(f, *own, out);
        }
    }
    return out;
}

Entity prefab_part(const Entity& entity, const Transform& origin, u64 key) {
    Entity out = entity;
    out.id = key;
    out.person = 0;
    out.prefab = {};
    out.building = {}; // (a part is not the living building's)
    out.transform = relative_to(origin, entity.transform);
    return out;
}

void tie_to_parts(RopeSettings& rope, std::span<const PartOf> members) {
    for (RopeTie* tie : {&rope.tie_start, &rope.tie_end}) {
        if (tie->to == 0) continue;
        for (const PartOf& m : members) {
            if (m.id != tie->to) continue;
            tie->to = 0;
            tie->part = m.part;
            break;
        }
    }
}

void tie_to_entities(RopeSettings& rope, std::span<const PartOf> members) {
    for (RopeTie* tie : {&rope.tie_start, &rope.tie_end}) {
        if (tie->part == 0) continue;
        const auto it = std::find_if(members.begin(), members.end(), [&](const PartOf& m) { return m.part == tie->part; });
        // (A part not there: tied to nothing, now for good.)
        if (it == members.end()) *tie = {};
        else *tie = {it->id, 0, tie->at};
    }
}

EntityId tied_to(const Scene& scene, const Entity& rope, const RopeTie& tie) {
    if (tie.part == 0) return tie.to;
    if (rope.prefab.name.empty()) return 0;
    for (const Entity& e : scene.entities()) {
        if (e.prefab.part == tie.part && e.prefab.instance == rope.prefab.instance && e.person == 0 && e.prefab.name == rope.prefab.name) {
            return e.id;
        }
    }
    return 0;
}

u64 next_part_key(const Prefab& prefab) {
    u64 top = 0;
    for (const Entity& p : prefab.parts) top = std::max(top, p.id);
    return std::max(top + 1, prefab.next_key); // (a key once used is never handed out again)
}

const Entity* find_part(const Prefab& prefab, u64 key) {
    for (const Entity& p : prefab.parts) {
        if (p.id == key) return &p;
    }
    return nullptr;
}

std::vector<PrefabInstance> prefab_instances(const Scene& scene, std::string_view name) {
    std::vector<PrefabInstance> out;
    std::unordered_map<EntityId, usize> at;
    for (const Entity& e : scene.entities()) {
        if (e.prefab.name.empty() || e.prefab.name != name || e.person != 0) continue;
        const auto [it, fresh] = at.try_emplace(e.prefab.instance, out.size());
        if (fresh) out.push_back({e.prefab.instance, e.prefab.origin, {}});
        out[it->second].members.push_back(e.id);
    }
    return out;
}

PrefabInstance prefab_instance(const Scene& scene, std::string_view name, EntityId instance) {
    PrefabInstance out;
    out.instance = instance;
    for (const Entity& e : scene.entities()) {
        if (e.prefab.instance != instance || e.prefab.name != name || e.person != 0) continue;
        if (out.members.empty()) out.origin = e.prefab.origin;
        out.members.push_back(e.id);
    }
    return out;
}

PrefabUpdate update_instances(const Scene& scene, const Prefab& before, const Prefab& after, EntityId only) {
    PrefabUpdate out;
    // The parts the change touched (changed or gone): members of the others are left alone, the common
    // case, found once here instead of compared member by member.
    std::unordered_set<u64> touched;
    for (const Entity& p : before.parts) {
        const Entity* now = find_part(after, p.id);
        if (now == nullptr || !(*now == p)) touched.insert(p.id);
    }
    const bool renamed = before.name != after.name;
    const auto instances = only != 0 ? std::vector<PrefabInstance>{prefab_instance(scene, before.name, only)}
                                     : prefab_instances(scene, before.name);
    for (const PrefabInstance& in : instances) {
        if (in.members.empty()) continue;
        std::vector<u64> had;
        PrefabLink link;
        for (const EntityId id : in.members) {
            const Entity& e = *scene.find(id);
            link = e.prefab;
            had.push_back(e.prefab.part);
            if (!renamed && find_part(before, e.prefab.part) != nullptr && !touched.contains(e.prefab.part)) continue;
            const Entity* now = find_part(after, e.prefab.part);
            if (now == nullptr) {
                out.removed.push_back(id);
                continue;
            }
            const Entity* was = find_part(before, e.prefab.part);
            // (A part new under an old key, or none before: what the member is now is its own.)
            const PrefabFields own = was != nullptr ? prefab_overrides(e, *was) : k_all_prefab_fields;
            Entity next = prefab_member(*now, e.prefab, &e, own);
            next.prefab.name = after.name;
            if (!(next == e)) out.changed.push_back(std::move(next));
        }
        // Parts the instance lacks that are new to the prefab (a part it lacks that `before` had
        // too was removed from this instance alone: left out).
        for (const Entity& p : after.parts) {
            if (std::find(had.begin(), had.end(), p.id) != had.end()) continue;
            if (find_part(before, p.id) != nullptr) continue;
            link.name = after.name;
            link.origin = in.origin;
            link.instance = in.instance;
            out.added.push_back(prefab_member(p, link));
        }
    }
    return out;
}

} // namespace giant::world
