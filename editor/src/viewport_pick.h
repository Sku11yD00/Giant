// Picking in the viewport: the ray under the pointer, and the entity it meets
// first. Built-in shapes by their own form (a 1 m cube, a 1 m wide sphere, a
// 1 m square), imported meshes by their coarsest triangles (kept at import:
// MeshLibrary::Mesh::pick_triangles), kits by their pieces, cloth by its
// sheet's settings. A ball round each rejects most entities before any shape
// is tried, and nothing farther than the nearest hit so far is tried. Shapes
// are met where the ray enters them (a camera inside a cube sees through it).
// Entities are met where the scene puts them: not as simulated, swung, grown or
// posed (a skinned mesh by its rest pose). Plain functions: the pick_entity
// command and the viewport's click both use them.
#pragma once

#include "asset_index.h"
#include "editor_commands.h"
#include "mesh_library.h"
#include "terrain_brush_tool.h"

#include "giant/core/math.h"
#include "giant/world/scene.h"

#include <memory>
#include <optional>
#include <string>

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
// `meshes` may be null: imported meshes are then not met.
std::optional<PickHit> pick(const world::Scene& scene, const MeshLibrary* meshes, const Ray& ray,
                            double max_distance = 1e6);

// Kits that stand where no entity does (a road's props): each kit's pieces looked up once.
class KitPicker {
public:
    KitPicker(const world::Scene& scene, const MeshLibrary* meshes);
    ~KitPicker();
    KitPicker(const KitPicker&) = delete;
    KitPicker& operator=(const KitPicker&) = delete;
    // Metres along the ray to the kit's first piece, within `limit` (no such kit, or not met: none).
    std::optional<double> hit(const std::string& kit, const world::Transform& at, const Ray& ray, double limit);

private:
    struct Known;
    const world::Scene& m_scene;
    const MeshLibrary* m_meshes;
    world::Entity m_stand; // the kit as an entity, moved from prop to prop
    std::unique_ptr<Known> m_known;
};

// Where something dropped along the ray lands: the nearer of the first
// entity it meets and the ground (the terrain) within max_distance; else the
// level y = 0 if the ray goes down to it within 2 km; else `fallback`
// metres ahead. `entity` 0 for the ground.
// `in_air`: nothing met (the level or the point ahead). A ray starting
// under the ground does not meet it where it starts.
struct DropHit {
    DVec3 point;
    world::EntityId entity = 0;
    bool in_air = false;
};
DropHit drop_point(const world::Scene& scene, const MeshLibrary* meshes, const Ray& ray, double max_distance = 5000.0,
                   double fallback = 10.0);
// What an asset dropped there lands on (AssetType::drop's AssetDrop): the
// entity's name, and why its look cannot be painted if it cannot (a
// person's, a kit's, a decal's or cloth's, a mesh with no uvs).
AssetDrop drop_target(const world::Scene& scene, const MeshLibrary* meshes, const DropHit& hit);
// Both, and what dropping that asset there does (the viewport's drop and
// the plan_asset_drop command share it); `where` (if given) gets the target.
AssetUse plan_asset_drop(const world::Scene& scene, const MeshLibrary* meshes, const AssetType& type, const std::string& path,
                         const Ray& ray, AssetDrop* where = nullptr);

// A ball holding all of an entity as the scene puts it (focus_entity frames it).
struct Reach {
    DVec3 centre;
    double radius = 0.0;
};
Reach entity_reach(const world::Scene& scene, const MeshLibrary* meshes, const world::Entity& e);

// The distance along a ray (in the shape's own space, any length) where it
// meets a box (0 when it starts inside), or a triangle (either face).
std::optional<float> ray_box(const Vec3& origin, const Vec3& direction, const Vec3& lo, const Vec3& hi);
std::optional<float> ray_triangle(const Vec3& origin, const Vec3& direction, const Vec3& a, const Vec3& b, const Vec3& c);

} // namespace giant::editor

namespace giant::editor {

// The move handles' matrices (column-major, as ImGuizmo takes them), all
// relative to the camera (rule 3): an entity's, back to a transform, and an
// OpenGL-style perspective with a far plane (the handles need only where
// things fall on the screen).
// Where a world point falls in a window `width` x `height` points (as
// camera_ray casts them, its inverse); none behind the camera.
struct WindowPoint {
    float x = 0.0f;
    float y = 0.0f;
};
std::optional<WindowPoint> project_to_window(const EditorCamera& camera, const DVec3& point, float width, float height);
// The point `metres` ahead of the camera, where new things are put (+ Add, the asset browser).
DVec3 ahead_of_camera(const EditorCamera& camera, double metres);
Mat4 handle_matrix(const world::Transform& transform, const DVec3& camera);
world::Transform transform_from_handle(const Mat4& m, const DVec3& camera);
Mat4 handle_view(const EditorCamera& camera);
Mat4 handle_projection(const EditorCamera& camera, float aspect);
Quat quat_from_rotation_columns(const Vec3& x, const Vec3& y, const Vec3& z);

} // namespace giant::editor
