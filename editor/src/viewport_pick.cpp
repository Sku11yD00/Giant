#include "viewport_pick.h"

#include "viewport_camera.h"

#include "giant/sim/cloth.h"
#include "giant/sim/rope.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <map>
#include <string_view>
#include <utility>
#include <unordered_map>
#include <unordered_set>

namespace giant::editor {

namespace {

// A ray in a thing's own space: its parameter is the world ray's (metres), the direction not unit length.
struct LocalRay {
    Vec3 origin;
    Vec3 direction;
};

std::optional<LocalRay> to_local(const Ray& ray, const DVec3& position, const Quat& rotation, const Vec3& scale) {
    if (std::abs(scale.x) < 1e-9f || std::abs(scale.y) < 1e-9f || std::abs(scale.z) < 1e-9f) return std::nullopt;
    const Quat back = conjugate(rotation);
    const DVec3 d = ray.origin - position;
    const Vec3 o = rotate(back, Vec3{static_cast<float>(d.x), static_cast<float>(d.y), static_cast<float>(d.z)});
    const Vec3 v = rotate(back, ray.direction);
    return LocalRay{{o.x / scale.x, o.y / scale.y, o.z / scale.z}, {v.x / scale.x, v.y / scale.y, v.z / scale.z}};
}

std::optional<float> ray_sphere(const Vec3& o, const Vec3& v, float radius) {
    const float a = dot(v, v);
    const float b = dot(o, v);
    const float c = dot(o, o) - radius * radius;
    const float disc = b * b - a * c;
    if (a <= 0.0f || disc < 0.0f) return std::nullopt;
    const float s = std::sqrt(disc);
    const float near = (-b - s) / a;
    const float far = (-b + s) / a;
    if (far < 0.0f) return std::nullopt;
    return std::max(near, 0.0f);
}

constexpr Vec3 k_half{0.5f, 0.5f, 0.5f};
constexpr float k_cloth_depth = 0.02f; // how thick a sheet of cloth is to a click

// A convex shape is met where the ray enters it; from inside, it is not met
// (as a camera inside a cube sees through its walls).
std::optional<float> enter_box(const LocalRay& r, const Vec3& lo, const Vec3& hi) {
    const std::optional<float> t = ray_box(r.origin, r.direction, lo, hi);
    return t && *t > 0.0f ? t : std::nullopt;
}

// The local box of a cloth sheet: hung from the origin, `width` across and `height` down (cloth.cpp).
void cloth_box(const world::ClothSettings& settings, Vec3& lo, Vec3& hi) {
    const world::ClothSettings c = sim::clean(settings); // (as simulated and drawn)
    lo = {-c.width * 0.5f, -c.height, -k_cloth_depth * 0.5f};
    hi = {c.width * 0.5f, 0.0f, k_cloth_depth * 0.5f};
}

const MeshLibrary::Mesh* imported(const std::string& mesh, const MeshLibrary* meshes) {
    // (Entity and kit piece paths are kept normalised: no path work per entity.)
    const MeshLibrary::Mesh* m = meshes != nullptr ? meshes->find_normalized(mesh) : nullptr;
    return m != nullptr && m->box_min.x <= m->box_max.x ? m : nullptr;
}

// Where a built-in shape or an imported mesh meets the ray (its own space),
// no farther than `limit` (metres: the nearest hit so far).
std::optional<float> hit_shape(world::Shape shape, const std::string& mesh, const world::ClothSettings& cloth,
                               const MeshLibrary* meshes, const LocalRay& r, float limit) {
    std::optional<float> t;
    switch (shape) {
    case world::Shape::sphere: {
        t = ray_sphere(r.origin, r.direction, 0.5f);
        if (t && *t <= 0.0f) t.reset(); // from inside
        break;
    }
    case world::Shape::plane: t = enter_box(r, {-0.5f, -0.01f, -0.5f}, {0.5f, 0.01f, 0.5f}); break;
    case world::Shape::mesh: {
        const MeshLibrary::Mesh* m = imported(mesh, meshes);
        if (m == nullptr) return std::nullopt; // not imported: nothing to meet
        if (m->pick_triangles.empty()) { // too many to keep (over k_max_pick_triangles): its box
            t = enter_box(r, m->box_min, m->box_max);
            break;
        }
        // The box first (from inside too: a camera in a house meets its walls), then the triangles.
        const std::optional<float> box = ray_box(r.origin, r.direction, m->box_min, m->box_max);
        if (!box || *box > limit) return std::nullopt;
        for (usize i = 0; i + 2 < m->pick_triangles.size(); i += 3) {
            const std::optional<float> h = ray_triangle(r.origin, r.direction, m->pick_triangles[i], m->pick_triangles[i + 1], m->pick_triangles[i + 2]);
            if (h && (!t || *h < *t)) t = h;
        }
        break; // (all missed: a miss, so a click through a doorway or branches finds what is behind)
    }
    case world::Shape::cloth: {
        Vec3 lo, hi;
        cloth_box(cloth, lo, hi);
        t = enter_box(r, lo, hi);
        break;
    }
    case world::Shape::rope: // (along its curve: hit_entity)
    case world::Shape::kit: return std::nullopt; // (pieces: hit_entity)
    case world::Shape::cube:
    case world::Shape::decal: t = enter_box(r, -k_half, k_half); break;
    }
    return t && *t <= limit ? t : std::nullopt;
}

// How far a shape reaches from its origin, in its own space (unscaled).
float shape_reach(world::Shape shape, const std::string& mesh, const world::ClothSettings& cloth, const MeshLibrary* meshes) {
    const auto corner = [](const Vec3& lo, const Vec3& hi) {
        return length(Vec3{std::max(std::abs(lo.x), std::abs(hi.x)), std::max(std::abs(lo.y), std::abs(hi.y)),
                           std::max(std::abs(lo.z), std::abs(hi.z))});
    };
    switch (shape) {
    case world::Shape::sphere: return 0.5f;
    case world::Shape::mesh: {
        const MeshLibrary::Mesh* m = imported(mesh, meshes);
        return m != nullptr ? corner(m->box_min, m->box_max) : 0.0f;
    }
    case world::Shape::cloth: {
        Vec3 lo, hi;
        cloth_box(cloth, lo, hi);
        return corner(lo, hi);
    }
    case world::Shape::rope:
    case world::Shape::kit: return 0.0f;
    case world::Shape::cube:
    case world::Shape::plane:
    case world::Shape::decal: return corner(-k_half, k_half);
    }
    return 0.0f;
}

// What a pick looks up once, not once an entity.
struct Looked {
    KitReaches kits;
    // The entities of prefab instances, by instance and part: for ropes tied to a part of theirs.
    std::optional<std::map<std::pair<world::EntityId, u64>, const world::Entity*>> parts;
};

// A rope as it hangs at rest, for clicks and for framing it: as it is made (rope.cpp), or between the things
// its ends are tied to, where the scene has them. In a space of its own.
constexpr usize k_rope_pick_points = 13;
struct HungRope {
    DVec3 position;
    Quat rotation;
    std::array<Vec3, k_rope_pick_points> curve;
};
HungRope hung_rope(const world::Scene& scene, const world::Entity& e, Looked& looked) {
    HungRope out{e.transform.position, normalize(e.transform.rotation), {}};
    std::optional<DVec3> held[2];
    for (u32 k = 0; k < 2; ++k) {
        const world::RopeTie& tie = k == 0 ? e.rope.tie_start : e.rope.tie_end;
        const world::Entity* thing = tie.to != 0 ? scene.find(tie.to) : nullptr;
        if (tie.part != 0 && !e.prefab.name.empty()) {
            if (!looked.parts) {
                looked.parts.emplace();
                for (const world::Entity& o : scene.entities()) {
                    if (!o.prefab.name.empty() && o.person == 0) looked.parts->try_emplace({o.prefab.instance, o.prefab.part}, &o);
                }
            }
            const auto it = looked.parts->find({e.prefab.instance, tie.part});
            if (it != looked.parts->end() && it->second->prefab.name == e.prefab.name) thing = it->second;
        }
        if (thing == nullptr || thing == &e || world::hangs(thing->shape)) continue;
        const world::Transform& t = thing->transform;
        const Vec3 off = rotate(t.rotation, Vec3{tie.at.x * t.scale.x, tie.at.y * t.scale.y, tie.at.z * t.scale.z});
        held[k] = t.position + DVec3{static_cast<double>(off.x), static_cast<double>(off.y), static_cast<double>(off.z)};
    }
    if (!held[0] && !held[1]) {
        sim::rope_at_rest(e.rope, rotate(conjugate(out.rotation), Vec3{0.0f, -1.0f, 0.0f}), out.curve);
        return out;
    }
    const world::RopeSettings settings = sim::clean(e.rope);
    const Vec3 end = rotate(out.rotation, settings.end);
    const DVec3 far_end = held[1] ? *held[1] : out.position + DVec3{static_cast<double>(end.x), static_cast<double>(end.y), static_cast<double>(end.z)};
    out.rotation = {};
    if (held[0]) out.position = *held[0];
    const DVec3 d = far_end - out.position;
    const float metres = sim::rope_length(settings);
    const bool both = settings.hold_end || held[1].has_value();
    const Vec3 span = both ? Vec3{static_cast<float>(d.x), static_cast<float>(d.y), static_cast<float>(d.z)} : Vec3{0.0f, -metres, 0.0f};
    const float sag = both ? 0.45f * std::sqrt(std::max(metres * metres - dot(span, span), 0.0f)) : 0.0f;
    for (usize i = 0; i < out.curve.size(); ++i) {
        const float t = static_cast<float>(i) / static_cast<float>(out.curve.size() - 1);
        out.curve[i] = span * t + Vec3{0.0f, -4.0f * sag * t * (1.0f - t), 0.0f};
    }
    return out;
}

// Where the ray passes within `radius` of the piece a to b (its own space; the ray's direction a unit there): how far along the ray.
std::optional<float> ray_near_piece(const Vec3& origin, const Vec3& direction, const Vec3& a, const Vec3& b, float radius) {
    const Vec3 u = b - a, w = origin - a;
    const float uu = dot(u, u), ud = dot(u, direction), dd = dot(direction, direction), wu = dot(w, u), wd = dot(w, direction);
    const float denom = uu * dd - ud * ud;
    float s = denom > 1e-9f ? std::clamp((wu * dd - wd * ud) / denom, 0.0f, 1.0f) : 0.0f; // along the piece
    const float t = dd > 1e-12f ? (s * ud - wd) / dd : 0.0f;                                   // along the ray
    if (t <= 0.0f) return std::nullopt;
    const Vec3 apart = (origin + direction * t) - (a + u * s);
    return dot(apart, apart) <= radius * radius ? std::optional<float>(t) : std::nullopt;
}

float largest(const Vec3& v) { return std::max({std::abs(v.x), std::abs(v.y), std::abs(v.z)}); }

// A piece placed in the world as the renderer places it (scene_render.cpp's
// place(): the kit's scale applies to the piece's position and multiplies its
// scale; the turns compose).
world::Transform placed(const world::Transform& kit, const world::Transform& piece) {
    world::Transform out;
    const Vec3 scaled{static_cast<float>(piece.position.x) * kit.scale.x, static_cast<float>(piece.position.y) * kit.scale.y,
                      static_cast<float>(piece.position.z) * kit.scale.z};
    const Vec3 offset = rotate(kit.rotation, scaled);
    out.position = kit.position + DVec3{offset.x, offset.y, offset.z};
    out.rotation = normalize(kit.rotation * piece.rotation);
    out.scale = {kit.scale.x * piece.scale.x, kit.scale.y * piece.scale.y, kit.scale.z * piece.scale.z};
    return out;
}

// The kits by name, each with how far its pieces reach: built once a pick, not once an entity.
KitReach kit_info(const world::Scene& scene, const MeshLibrary* meshes, const world::Entity& e, KitReaches& cache) {
    const world::Kit* const kit = scene.kit_of(e);
    const std::string_view name = kit != nullptr ? std::string_view{kit->name} : std::string_view{e.kit};
    if (const auto found = cache.find(name); found != cache.end()) return found->second;
    KitReach info;
    info.kit = kit;
    if (info.kit != nullptr) {
        for (const world::KitPiece& p : info.kit->pieces) {
            const Vec3 at{static_cast<float>(p.transform.position.x), static_cast<float>(p.transform.position.y),
                          static_cast<float>(p.transform.position.z)};
            const float r = shape_reach(p.shape, p.mesh, world::ClothSettings{}, meshes) * largest(p.transform.scale);
            info.reach = std::max(info.reach, length(at) + r);
        }
    }
    cache.emplace(name, info);
    return info;
}

// Whether a ball round an entity can hold a hit nearer than `limit`.
bool may_hit(const Ray& ray, const DVec3& centre, double reach, double limit) {
    const DVec3 d = centre - ray.origin;
    const double along = d.x * ray.direction.x + d.y * ray.direction.y + d.z * ray.direction.z;
    if (along + reach < 0.0 || along - reach > limit) return false; // behind, or beyond the nearest so far
    const double off = d.x * d.x + d.y * d.y + d.z * d.z - along * along;
    return off <= reach * reach;
}

std::optional<float> hit_entity(const world::Scene& scene, const world::Entity& e, const MeshLibrary* meshes, const Ray& ray,
                                double limit, Looked& looked) {
    const float lim = static_cast<float>(std::min(limit, 1e30));
    if (e.shape == world::Shape::rope) {
        // Along the curve it hangs in at rest, a little wider than it is (a thin line is hard to click).
        const bool tied = e.rope.tie_start.tied() || e.rope.tie_end.tied();
        if (!tied && !may_hit(ray, e.transform.position, static_cast<double>(sim::rope_length(e.rope)), limit)) return std::nullopt;
        const HungRope hung = hung_rope(scene, e, looked);
        const std::optional<LocalRay> r = to_local(ray, hung.position, hung.rotation, Vec3{1.0f, 1.0f, 1.0f});
        if (!r) return std::nullopt;
        const std::array<Vec3, k_rope_pick_points>& curve = hung.curve;
        // (Between things its ends are only about where physics leaves them: a little wider yet.)
        const float radius = std::max(sim::clean(e.rope).thickness, tied ? std::clamp(0.04f * sim::rope_length(e.rope), 0.08f, 0.4f) : 0.06f);
        std::optional<float> best;
        for (usize i = 0; i + 1 < curve.size(); ++i) {
            const std::optional<float> h = ray_near_piece(r->origin, r->direction, curve[i], curve[i + 1], radius);
            if (h && *h <= lim && (!best || *h < *best)) best = h;
        }
        return best;
    }
    if (e.shape != world::Shape::kit) {
        // Cloth is sized by its own settings: its scale is unused (as drawn).
        const Vec3 scale = world::hangs(e.shape) ? Vec3{1.0f, 1.0f, 1.0f} : e.transform.scale;
        const float reach = shape_reach(e.shape, e.mesh, e.cloth, meshes) * largest(scale);
        if (reach <= 0.0f || !may_hit(ray, e.transform.position, static_cast<double>(reach), limit)) return std::nullopt;
        const std::optional<LocalRay> r = to_local(ray, e.transform.position, e.transform.rotation, scale);
        return r ? hit_shape(e.shape, e.mesh, e.cloth, meshes, *r, lim) : std::nullopt;
    }
    const KitReach info = kit_info(scene, meshes, e, looked.kits);
    if (info.kit == nullptr ||
        !may_hit(ray, e.transform.position, static_cast<double>(info.reach * largest(e.transform.scale)), limit)) {
        return std::nullopt;
    }
    std::optional<float> best;
    for (const world::KitPiece& piece : info.kit->pieces) {
        const world::Transform t = placed(e.transform, piece.transform);
        const std::optional<LocalRay> p = to_local(ray, t.position, t.rotation, t.scale);
        if (!p) continue;
        const std::optional<float> h = hit_shape(piece.shape, piece.mesh, world::ClothSettings{}, meshes, *p, best ? *best : lim);
        if (h && (!best || *h < *best)) best = h;
    }
    return best;
}

} // namespace

struct KitPicker::Known {
    Looked looked;
};

KitPicker::KitPicker(const world::Scene& scene, const MeshLibrary* meshes)
    : m_scene(scene), m_meshes(meshes), m_known(std::make_unique<Known>()) {
    m_stand.shape = world::Shape::kit;
}
KitPicker::~KitPicker() = default;

std::optional<double> KitPicker::hit(const std::string& kit, const world::Transform& at, const Ray& ray, double limit) {
    if (m_scene.find_kit(kit) == nullptr) return std::nullopt;
    m_stand.kit = kit;
    m_stand.transform = at;
    const std::optional<float> h = hit_entity(m_scene, m_stand, m_meshes, ray, limit, m_known->looked);
    return h ? std::optional<double>(static_cast<double>(*h)) : std::nullopt;
}

DropHit drop_point(const world::Scene& scene, const MeshLibrary* meshes, const Ray& ray, double max_distance, double fallback) {
    const DVec3 d{ray.direction.x, ray.direction.y, ray.direction.z};
    const auto along = [&](double s) { return DVec3{ray.origin.x + d.x * s, ray.origin.y + d.y * s, ray.origin.z + d.z * s}; };
    const std::optional<PickHit> hit = pick(scene, meshes, ray, max_distance);
    // The ground only nearer than the thing met (its march is the dearer of the two), and not where the ray
    // starts (a camera under the ground).
    const double ground_reach = hit ? hit->distance : max_distance;
    if (const std::optional<DVec3> ground = terrain_ray_hit(scene.terrain, ray.origin, ray.direction, ground_reach)) {
        const DVec3 g = *ground - ray.origin;
        const double distance = std::sqrt(g.x * g.x + g.y * g.y + g.z * g.z);
        if (distance > 1e-3 && (!hit || distance < hit->distance)) return {*ground, 0, false};
    }
    if (hit) return {hit->point, hit->entity, false};
    if (d.y < -1e-6) {
        const double s = -ray.origin.y / d.y;
        if (s >= 0.0 && s <= 2000.0) return {along(s), 0, !scene.terrain.empty()}; // (with no ground at all, the level is the floor)
    }
    return {along(fallback), 0, true};
}

AssetDrop drop_target(const world::Scene& scene, const MeshLibrary* meshes, const DropHit& hit) {
    AssetDrop drop;
    drop.point = hit.point;
    drop.entity = hit.entity;
    drop.in_air = hit.in_air;
    const world::Entity* e = scene.find(hit.entity);
    if (e == nullptr) {
        drop.entity = 0;
        return drop;
    }
    drop.entity_name = e->name.empty() ? world::to_string(e->shape) : e->name;
    drop.glows = !(e->material.emissive == Vec3{});
    drop.packed_map = !e->material.maps.roughness_metal.empty();
    if (e->person != 0) {
        drop.unpaintable = drop.entity_name + " is a person: set_person_look changes how people look";
    } else if (e->shape == world::Shape::kit) {
        drop.unpaintable = drop.entity_name + "'s pieces have their own looks (paint the kit's pieces)";
    } else if (e->shape == world::Shape::decal || world::hangs(e->shape)) {
        drop.unpaintable = std::string("A ") + world::to_string(e->shape) + " draws no maps";
    } else if (e->shape == world::Shape::mesh) {
        const MeshLibrary::Mesh* m = meshes != nullptr ? meshes->find_normalized(e->mesh) : nullptr;
        if (m != nullptr && !m->has_uvs) drop.unpaintable = drop.entity_name + "'s file has no uvs: maps cannot show on it";
        drop.in_parts = m != nullptr && !m->parts.empty();
    }
    return drop;
}

AssetUse plan_asset_drop(const world::Scene& scene, const MeshLibrary* meshes, const AssetType& type, const std::string& path,
                         const Ray& ray, AssetDrop* where, double grid) {
    DropHit hit = drop_point(scene, meshes, ray);
    if (grid > 0.0 && type.lands_on_grid && !hit.in_air) {
        // On the grid across, and on what is there at that spot (on a slope the height under the grid point,
        // not where the pointer met it): found straight down from a step above, within two steps of it.
        const DVec3 on{to_step(hit.point.x, grid), hit.point.y, to_step(hit.point.z, grid)};
        const DropHit below = drop_point(scene, meshes, Ray{{on.x, on.y + grid, on.z}, {0.0f, -1.0f, 0.0f}}, 2.0 * grid);
        if (!below.in_air && std::abs(below.point.y - on.y) <= grid) {
            hit = {{on.x, below.point.y, on.z}, below.entity, false};
        } else {
            hit.point = on;
        }
    }
    const AssetDrop drop = drop_target(scene, meshes, hit);
    AssetUse use = asset_drop(type, path, drop);
    if (where != nullptr) *where = drop;
    return use;
}

std::optional<WindowPoint> project_to_window(const EditorCamera& camera, const DVec3& point, float width, float height) {
    if (width <= 0.0f || height <= 0.0f) return std::nullopt;
    const render::View view = to_view(camera);
    const Vec3 v = rotate(conjugate(view.orientation), to_camera_relative(point, camera.position));
    if (v.z > -1e-3f) return std::nullopt;
    const float t = std::tan(view.vertical_fov_degrees * 0.5f * 3.14159265358979f / 180.0f);
    const float nx = v.x / (-v.z) / (t * (width / height));
    const float ny = v.y / (-v.z) / t;
    return WindowPoint{(nx + 1.0f) * 0.5f * width, (1.0f - ny) * 0.5f * height};
}

std::optional<NearestOn> nearest_on(const world::Scene& scene, const MeshLibrary* meshes, const world::Entity& e, const DVec3& point,
                                    float within, KitReaches& kits) {
    if (world::hangs(e.shape) || e.shape == world::Shape::decal) return std::nullopt;
    const auto apart = [](const DVec3& a, const DVec3& b) {
        return Vec3{static_cast<float>(a.x - b.x), static_cast<float>(a.y - b.y), static_cast<float>(a.z - b.z)};
    };
    const Vec3 from = apart(point, e.transform.position);
    // On one shape, placed at `t`, in its own space.
    const auto on_shape = [&](world::Shape shape, const std::string& mesh, const world::Transform& t) -> std::optional<NearestOn> {
        Vec3 lo = -k_half, hi = k_half;
        if (shape == world::Shape::plane) lo.y = hi.y = 0.0f;
        if (shape == world::Shape::mesh) {
            if (const MeshLibrary::Mesh* m = imported(mesh, meshes)) {
                lo = m->box_min;
                hi = m->box_max;
            }
        }
        const Vec3 v = rotate(conjugate(normalize(t.rotation)), apart(point, t.position));
        const auto unscaled = [](float x, float scale) { return std::abs(scale) > 1e-9f ? x / scale : 0.0f; };
        const Vec3 own{unscaled(v.x, t.scale.x), unscaled(v.y, t.scale.y), unscaled(v.z, t.scale.z)};
        NearestOn out;
        if (shape == world::Shape::sphere) {
            const float r = length(own);
            out.at = r > 0.5f ? own * (0.5f / r) : own;
        } else {
            out.at = {std::clamp(own.x, lo.x, hi.x), std::clamp(own.y, lo.y, hi.y), std::clamp(own.z, lo.z, hi.z)};
        }
        out.off = length(v - Vec3{out.at.x * t.scale.x, out.at.y * t.scale.y, out.at.z * t.scale.z});
        const Vec3 across = hi - lo;
        out.size = length(Vec3{across.x * t.scale.x, across.y * t.scale.y, across.z * t.scale.z});
        return out.off <= within ? std::optional<NearestOn>(out) : std::nullopt;
    };
    if (e.shape != world::Shape::kit) return on_shape(e.shape, e.mesh, e.transform);
    const KitReach info = kit_info(scene, meshes, e, kits);
    if (info.kit == nullptr || length(from) > info.reach * largest(e.transform.scale) + within) return std::nullopt;
    std::optional<NearestOn> best;
    for (const world::KitPiece& piece : info.kit->pieces) {
        // (A piece cut from another is not there while that stands.)
        if (piece.parent != world::k_no_parent || piece.shape == world::Shape::decal || world::hangs(piece.shape)) continue;
        const world::Transform t = placed(e.transform, piece.transform);
        const std::optional<NearestOn> on = on_shape(piece.shape, piece.mesh, t);
        if (!on || (best && on->off >= best->off)) continue;
        // (From the piece's own space to the kit's: turned and sized as the piece is, before the kit's own.)
        const Vec3 off = rotate(t.rotation, Vec3{on->at.x * t.scale.x, on->at.y * t.scale.y, on->at.z * t.scale.z});
        const DVec3 there = t.position + DVec3{static_cast<double>(off.x), static_cast<double>(off.y), static_cast<double>(off.z)};
        const Vec3 v = rotate(conjugate(normalize(e.transform.rotation)), apart(there, e.transform.position));
        const Vec3& scale = e.transform.scale;
        if (std::abs(scale.x) < 1e-9f || std::abs(scale.y) < 1e-9f || std::abs(scale.z) < 1e-9f) continue;
        best = NearestOn{{v.x / scale.x, v.y / scale.y, v.z / scale.z}, on->off, on->size};
    }
    return best;
}

Reach entity_reach(const world::Scene& scene, const MeshLibrary* meshes, const world::Entity& e) {
    const world::Transform& t = e.transform;
    Looked looked;
    if (e.shape == world::Shape::kit) {
        const float reach = std::max(kit_info(scene, meshes, e, looked.kits).reach, 0.5f);
        return {t.position, static_cast<double>(reach * largest(t.scale))};
    }
    DVec3 position = t.position;
    Quat rotation = t.rotation;
    Vec3 lo = -k_half, hi = k_half, scale = t.scale;
    if (e.shape == world::Shape::mesh) {
        if (const MeshLibrary::Mesh* m = imported(e.mesh, meshes)) {
            lo = m->box_min;
            hi = m->box_max;
        }
    } else if (e.shape == world::Shape::cloth) {
        cloth_box(e.cloth, lo, hi);
        scale = {1.0f, 1.0f, 1.0f};
    } else if (e.shape == world::Shape::rope) {
        const HungRope hung = hung_rope(scene, e, looked);
        position = hung.position;
        rotation = hung.rotation;
        lo = hi = hung.curve[0];
        for (const Vec3& c : hung.curve) {
            lo = {std::min(lo.x, c.x), std::min(lo.y, c.y), std::min(lo.z, c.z)};
            hi = {std::max(hi.x, c.x), std::max(hi.y, c.y), std::max(hi.z, c.z)};
        }
        scale = {1.0f, 1.0f, 1.0f};
    }
    const Vec3 mid = (lo + hi) * 0.5f;
    const Vec3 offset = rotate(rotation, Vec3{mid.x * scale.x, mid.y * scale.y, mid.z * scale.z});
    return {position + DVec3{offset.x, offset.y, offset.z}, static_cast<double>(length((hi - lo) * 0.5f) * largest(scale))};
}

namespace {

// A built-in shape's or imported mesh's own box (none: it does not line up).
std::optional<std::pair<Vec3, Vec3>> own_box(world::Shape shape, const std::string& mesh, const MeshLibrary* meshes) {
    switch (shape) {
    case world::Shape::cube:
    case world::Shape::sphere: return std::pair{-k_half, k_half};
    case world::Shape::plane: return std::pair{Vec3{-0.5f, 0.0f, -0.5f}, Vec3{0.5f, 0.0f, 0.5f}};
    case world::Shape::mesh: {
        const MeshLibrary::Mesh* m = imported(mesh, meshes);
        if (m == nullptr) return std::nullopt;
        return std::pair{m->box_min, m->box_max};
    }
    case world::Shape::kit:
    case world::Shape::decal:
    case world::Shape::cloth:
    case world::Shape::rope: return std::nullopt;
    }
    return std::nullopt;
}

} // namespace

namespace {

void grow(std::optional<WorldBox>& all, const WorldBox& b) {
    if (!all) {
        all = b;
        return;
    }
    all->lo = {std::min(all->lo.x, b.lo.x), std::min(all->lo.y, b.lo.y), std::min(all->lo.z, b.lo.z)};
    all->hi = {std::max(all->hi.x, b.hi.x), std::max(all->hi.y, b.hi.y), std::max(all->hi.z, b.hi.z)};
}

// A kit's box in its own space: the box round its pieces as they stand in it.
std::optional<std::pair<Vec3, Vec3>> kit_box(const world::Kit& kit, const MeshLibrary* meshes) {
    std::optional<WorldBox> all;
    for (const world::KitPiece& piece : kit.pieces) {
        const std::optional<std::pair<Vec3, Vec3>> own = own_box(piece.shape, piece.mesh, meshes);
        if (!own) continue;
        const world::Transform& p = piece.transform;
        grow(all, world_box(p.position, p.rotation, p.scale, own->first, own->second));
    }
    if (!all) return std::nullopt;
    const auto f = [](const DVec3& v) { return Vec3{static_cast<float>(v.x), static_cast<float>(v.y), static_cast<float>(v.z)}; };
    return std::pair{f(all->lo), f(all->hi)};
}

} // namespace

std::optional<WorldBox> entity_box(const world::Scene& scene, const MeshLibrary* meshes, const world::Entity& e, KitBoxes* kits) {
    if (e.person != 0) return std::nullopt;
    const world::Transform& t = e.transform;
    std::optional<std::pair<Vec3, Vec3>> own;
    if (e.shape != world::Shape::kit) {
        own = own_box(e.shape, e.mesh, meshes);
    } else if (kits != nullptr) {
        auto found = kits->find(e.kit);
        if (found == kits->end()) {
            const world::Kit* kit = scene.find_kit(e.kit);
            found = kits->emplace(e.kit, kit != nullptr ? kit_box(*kit, meshes) : std::nullopt).first;
        }
        own = found->second;
    } else if (const world::Kit* kit = scene.find_kit(e.kit)) {
        own = kit_box(*kit, meshes);
    }
    if (!own) return std::nullopt;
    // (A kit's scale scales its pieces' places and sizes alike: its own box scales with them.)
    return world_box(t.position, t.rotation, t.scale, own->first, own->second);
}

SnapNeighbours snap_neighbours(const world::Scene& scene, const MeshLibrary* meshes, const WorldBox& around, double radius,
                               std::span<const world::EntityId> skip) {
    SnapNeighbours out(std::max(8.0, radius * 0.5));
    out.around = around;
    out.radius = radius;
    std::unordered_set<world::EntityId> skipped;
    if (skip.size() > 8) skipped.insert(skip.begin(), skip.end());
    const auto skips = [&](world::EntityId id) {
        return skip.size() > 8 ? skipped.count(id) != 0 : std::find(skip.begin(), skip.end(), id) != skip.end();
    };
    const DVec3 r{radius, radius, radius};
    const WorldBox wide{around.lo - r, around.hi + r};
    KitBoxes kits;
    for (const world::Entity& e : scene.entities()) {
        if (!e.visible || e.person != 0 || e.shape == world::Shape::decal || world::hangs(e.shape) || skips(e.id)) continue;
        const std::optional<WorldBox> b = entity_box(scene, meshes, e, &kits);
        if (b && b->lo.x <= wide.hi.x && b->hi.x >= wide.lo.x && b->lo.y <= wide.hi.y && b->hi.y >= wide.lo.y &&
            b->lo.z <= wide.hi.z && b->hi.z >= wide.lo.z) {
            out.add(*b);
        }
    }
    return out;
}

DVec3 snapped_position(const ViewportTool& tool, const std::optional<WorldBox>& box, const DVec3& from, const DVec3& to,
                       std::array<bool, 3> axes, const SnapNeighbours* neighbours) {
    const std::optional<WorldBox> there = box ? std::optional<WorldBox>(moved(*box, to - from)) : std::nullopt;
    const DVec3 on_grid = to + grid_offset(to, there, grid_step(tool.snap_position), tool.grid_anchor, axes);
    if (!there || !tool.snap_pieces || neighbours == nullptr || neighbours->size() == 0) return on_grid;
    const double reach = grid_step(tool.snap_reach);
    const WorldBox placed_box = moved(*there, on_grid - to);
    thread_local std::vector<WorldBox> near;
    neighbours->near(placed_box, reach, near);
    const PieceSnap flush = snap_to_pieces(placed_box, near, reach, axes);
    return on_grid + flush.offset;
}

Quat snapped_yaw(const Quat& rotation, float step_degrees) {
    const EulerDegrees r = euler_from_quat(normalize(rotation));
    constexpr float k_upright = 0.05f; // degrees of pitch or roll still upright (float turns leave ~1e-5)
    if (std::abs(r.pitch) > k_upright || std::abs(r.roll) > k_upright) return rotation;
    const float yaw = static_cast<float>(to_step(static_cast<double>(r.yaw), static_cast<double>(step_degrees)));
    return normalize(quat_from_euler({0.0f, yaw, 0.0f}));
}

std::optional<float> ray_box(const Vec3& o, const Vec3& v, const Vec3& lo, const Vec3& hi) {
    float near = 0.0f;
    float far = std::numeric_limits<float>::max();
    const float os[3] = {o.x, o.y, o.z};
    const float vs[3] = {v.x, v.y, v.z};
    const float los[3] = {lo.x, lo.y, lo.z};
    const float his[3] = {hi.x, hi.y, hi.z};
    for (int i = 0; i < 3; ++i) {
        if (std::abs(vs[i]) < 1e-12f) {
            if (os[i] < los[i] || os[i] > his[i]) return std::nullopt;
            continue;
        }
        float t0 = (los[i] - os[i]) / vs[i];
        float t1 = (his[i] - os[i]) / vs[i];
        if (t0 > t1) std::swap(t0, t1);
        near = std::max(near, t0);
        far = std::min(far, t1);
        if (near > far) return std::nullopt;
    }
    return near;
}

std::optional<float> ray_triangle(const Vec3& o, const Vec3& v, const Vec3& a, const Vec3& b, const Vec3& c) {
    // Möller-Trumbore, both faces.
    const Vec3 e1 = b - a;
    const Vec3 e2 = c - a;
    const Vec3 p = cross(v, e2);
    const float det = dot(e1, p);
    if (std::abs(det) < 1e-12f) return std::nullopt;
    const float inv = 1.0f / det;
    const Vec3 s = o - a;
    const float u = dot(s, p) * inv;
    if (u < 0.0f || u > 1.0f) return std::nullopt;
    const Vec3 q = cross(s, e1);
    const float w = dot(v, q) * inv;
    if (w < 0.0f || u + w > 1.0f) return std::nullopt;
    const float t = dot(e2, q) * inv;
    if (t < 0.0f) return std::nullopt;
    return t;
}

std::optional<PickHit> pick(const world::Scene& scene, const MeshLibrary* meshes, const Ray& ray, double max_distance) {
    std::optional<PickHit> best;
    Looked looked;
    for (const world::Entity& e : scene.entities()) {
        if (!e.visible) continue;
        const double limit = best ? best->distance : max_distance;
        const std::optional<float> t = hit_entity(scene, e, meshes, ray, limit, looked);
        if (!t || static_cast<double>(*t) > limit || (best && static_cast<double>(*t) >= limit)) continue; // (a tie: the first)
        const double d = static_cast<double>(*t);
        best = PickHit{e.id, d, ray.origin + DVec3{ray.direction.x * d, ray.direction.y * d, ray.direction.z * d}};
    }
    return best;
}

} // namespace giant::editor

namespace giant::editor {

DVec3 ahead_of_camera(const EditorCamera& camera, double metres) {
    const Vec3 forward = rotate(quat_from_euler({camera.pitch_degrees, camera.yaw_degrees, 0.0f}), Vec3{0.0f, 0.0f, -1.0f});
    return camera.position + DVec3{forward.x * metres, forward.y * metres, forward.z * metres};
}

DVec3 place_ahead(const EditorCamera& camera, std::string_view command) {
    if (command != "add_grey_box_building") return ahead_of_camera(camera, 5.0);
    const Vec3 forward = rotate(quat_from_euler({0.0f, camera.yaw_degrees, 0.0f}), Vec3{0.0f, 0.0f, -1.0f});
    return camera.position + DVec3{forward.x * 16.0, 0.0, forward.z * 16.0};
}

Mat4 handle_matrix(const world::Transform& transform, const DVec3& camera) {
    return mat4_from_transform(to_camera_relative(transform.position, camera), transform.rotation, transform.scale);
}

Quat quat_from_rotation_columns(const Vec3& x, const Vec3& y, const Vec3& z) {
    // (Shepperd's method: the largest of w, x, y, z first, for precision.)
    const float m00 = x.x, m10 = x.y, m20 = x.z;
    const float m01 = y.x, m11 = y.y, m21 = y.z;
    const float m02 = z.x, m12 = z.y, m22 = z.z;
    const float trace = m00 + m11 + m22;
    Quat q;
    if (trace > 0.0f) {
        const float s = std::sqrt(trace + 1.0f) * 2.0f;
        q = {(m21 - m12) / s, (m02 - m20) / s, (m10 - m01) / s, 0.25f * s};
    } else if (m00 > m11 && m00 > m22) {
        const float s = std::sqrt(1.0f + m00 - m11 - m22) * 2.0f;
        q = {0.25f * s, (m01 + m10) / s, (m02 + m20) / s, (m21 - m12) / s};
    } else if (m11 > m22) {
        const float s = std::sqrt(1.0f + m11 - m00 - m22) * 2.0f;
        q = {(m01 + m10) / s, 0.25f * s, (m12 + m21) / s, (m02 - m20) / s};
    } else {
        const float s = std::sqrt(1.0f + m22 - m00 - m11) * 2.0f;
        q = {(m02 + m20) / s, (m12 + m21) / s, 0.25f * s, (m10 - m01) / s};
    }
    return normalize(q);
}

world::Transform transform_from_handle(const Mat4& m, const DVec3& camera) {
    const Vec4 c0 = m.column(0), c1 = m.column(1), c2 = m.column(2), c3 = m.column(3);
    Vec3 x{c0.x, c0.y, c0.z}, y{c1.x, c1.y, c1.z}, z{c2.x, c2.y, c2.z};
    world::Transform t;
    t.position = to_world(Vec3{c3.x, c3.y, c3.z}, camera);
    t.scale = {length(x), length(y), length(z)};
    const auto unit = [](const Vec3& v, float len) { return len > 1e-12f ? v / len : Vec3{}; };
    x = unit(x, t.scale.x);
    y = unit(y, t.scale.y);
    z = unit(z, t.scale.z);
    if (dot(cross(x, y), z) < 0.0f) { // mirrored: one size negative (z's), the rest a turn
        t.scale.z = -t.scale.z;
        z = -z;
    }
    t.rotation = quat_from_rotation_columns(x, y, z);
    return t;
}

Mat4 handle_view(const EditorCamera& camera) {
    return view_from_orientation(quat_from_euler({camera.pitch_degrees, camera.yaw_degrees, 0.0f}));
}

Mat4 handle_projection(const EditorCamera& camera, float aspect) {
    constexpr float near = 0.05f;
    constexpr float far = 100000.0f;
    const float f = 1.0f / std::tan(degrees_to_radians(camera.vertical_fov_degrees) * 0.5f);
    Mat4 p;
    p.m[0] = f / (aspect > 0.0f ? aspect : 1.0f);
    p.m[5] = f;
    p.m[10] = (far + near) / (near - far);
    p.m[11] = -1.0f;
    p.m[14] = 2.0f * far * near / (near - far);
    p.m[15] = 0.0f;
    return p;
}

} // namespace giant::editor
