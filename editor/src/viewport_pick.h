// Picking in the viewport: the ray under the pointer, and the entity it meets
// first. Built-in shapes by their own form (a 1 m cube, a 1 m wide sphere, a
// 1 m square), imported meshes by their coarsest triangles (kept at import:
// MeshLibrary::Mesh::pick_triangles), kits by their pieces. A box round each
// rejects most entities before any triangle is tried. Plain functions: the
// pick_entity command and the panels' click both use them.
#pragma once

#include "editor_commands.h"
#include "mesh_library.h"
#include "terrain_brush_tool.h"

#include "giant/core/math.h"
#include "giant/world/scene.h"

#include <optional>

namespace giant::editor {

struct Ray {
    DVec3 origin;
    Vec3 direction; // unit length
};

// (The ray's direction under a point of the view: terrain_brush_tool.h's camera_ray.)

struct PickHit {
    world::EntityId entity = 0;
    double distance = 0.0; // metres along the ray
    DVec3 point;
};

// The first visible entity the ray meets within max_distance (none: nullopt).
// `meshes` may be null (imported meshes are then picked by their box).
std::optional<PickHit> pick(const world::Scene& scene, const MeshLibrary* meshes, const Ray& ray,
                            double max_distance = 1e6);

// The distance along a ray (in the shape's own space, any length) where it
// meets a 1 m cube centred on the origin, a 1 m wide sphere, or a box.
std::optional<float> ray_box(const Vec3& origin, const Vec3& direction, const Vec3& lo, const Vec3& hi);
std::optional<float> ray_triangle(const Vec3& origin, const Vec3& direction, const Vec3& a, const Vec3& b, const Vec3& c);

} // namespace giant::editor

namespace giant::editor {

// The move handles' matrices (column-major, as ImGuizmo takes them), all
// relative to the camera (rule 3): an entity's, back to a transform, and an
// OpenGL-style perspective with a far plane (the handles need only where
// things fall on the screen).
Mat4 handle_matrix(const world::Transform& transform, const DVec3& camera);
world::Transform transform_from_handle(const Mat4& m, const DVec3& camera);
Mat4 handle_view(const EditorCamera& camera);
Mat4 handle_projection(const EditorCamera& camera, float aspect);
Quat quat_from_rotation_columns(const Vec3& x, const Vec3& y, const Vec3& z);

} // namespace giant::editor
