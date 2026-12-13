#include "viewport_pick.h"

#include <algorithm>
#include <cmath>
#include <limits>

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

// Where a built-in shape or an imported mesh meets the ray (its own space).
std::optional<float> hit_shape(world::Shape shape, const std::string& mesh, const MeshLibrary* meshes, const LocalRay& r) {
    switch (shape) {
    case world::Shape::sphere: return ray_sphere(r.origin, r.direction, 0.5f);
    case world::Shape::plane: return ray_box(r.origin, r.direction, {-0.5f, -0.01f, -0.5f}, {0.5f, 0.01f, 0.5f});
    case world::Shape::mesh: {
        const MeshLibrary::Mesh* m = meshes != nullptr ? meshes->find(mesh) : nullptr;
        if (m == nullptr || !(m->box_min.x <= m->box_max.x)) return std::nullopt; // not imported: nothing to meet
        if (!ray_box(r.origin, r.direction, m->box_min, m->box_max)) return std::nullopt;
        if (m->pick_triangles.empty()) return ray_box(r.origin, r.direction, m->box_min, m->box_max);
        std::optional<float> best;
        for (usize i = 0; i + 2 < m->pick_triangles.size(); i += 3) {
            const std::optional<float> t = ray_triangle(r.origin, r.direction, m->pick_triangles[i], m->pick_triangles[i + 1], m->pick_triangles[i + 2]);
            if (t && (!best || *t < *best)) best = t;
        }
        // (The coarsest triangles may miss what the drawn ones cover: then its box.)
        return best ? best : ray_box(r.origin, r.direction, m->box_min, m->box_max);
    }
    case world::Shape::kit: return std::nullopt; // (pieces: pick)
    case world::Shape::cube:
    case world::Shape::decal:
    case world::Shape::cloth: return ray_box(r.origin, r.direction, -k_half, k_half);
    }
    return std::nullopt;
}

std::optional<float> hit_entity(const world::Scene& scene, const world::Entity& e, const MeshLibrary* meshes, const Ray& ray) {
    const std::optional<LocalRay> r = to_local(ray, e.transform.position, e.transform.rotation, e.transform.scale);
    if (!r) return std::nullopt;
    if (e.shape != world::Shape::kit) return hit_shape(e.shape, e.mesh, meshes, *r);
    const world::Kit* kit = scene.find_kit(e.kit);
    if (kit == nullptr) return std::nullopt;
    // Each piece, in the kit's space (the local ray is a ray there: its parameter is still metres).
    std::optional<float> best;
    const Ray in_kit{DVec3{r->origin.x, r->origin.y, r->origin.z}, r->direction};
    for (const world::KitPiece& piece : kit->pieces) {
        const std::optional<LocalRay> p = to_local(in_kit, piece.transform.position, piece.transform.rotation, piece.transform.scale);
        if (!p) continue;
        const std::optional<float> t = hit_shape(piece.shape, piece.mesh, meshes, *p);
        if (t && (!best || *t < *best)) best = t;
    }
    return best;
}

} // namespace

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
    for (const world::Entity& e : scene.entities()) {
        if (!e.visible) continue;
        const std::optional<float> t = hit_entity(scene, e, meshes, ray);
        if (!t || static_cast<double>(*t) > max_distance) continue;
        if (!best || static_cast<double>(*t) < best->distance) {
            const double d = static_cast<double>(*t);
            best = PickHit{e.id, d, ray.origin + DVec3{ray.direction.x * d, ray.direction.y * d, ray.direction.z * d}};
        }
    }
    return best;
}

} // namespace giant::editor

namespace giant::editor {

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
