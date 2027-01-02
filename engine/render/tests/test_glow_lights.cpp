// What glows as lights for the voxel world (src/glow_lights.h).
#include "glow_lights.h"

#include <memory>

#include "giant/geometry/mesh.h"

#include "giant_test.h"

#include <cmath>
#include <vector>

using namespace giant;
using namespace giant::render;

namespace {

constexpr MeshId k_cube = 1, k_plane = 2;

struct Scene {
    std::vector<Instance> instances;
    std::vector<Material> materials{Material{}};
    std::vector<LocalLight> lamps;
    std::vector<CellRange> cells;
    using Mesh = std::shared_ptr<const geometry::ClusterMesh>;
    Mesh cube = std::make_shared<const geometry::ClusterMesh>(geometry::build_clusters(geometry::make_cube()));
    Mesh plane = std::make_shared<const geometry::ClusterMesh>(geometry::build_clusters(geometry::make_plane()));
    u64 meshes = 1; // (their version)
    DVec3 camera{};
    GlowLights glow;

    u32 material(const Vec3& emissive, bool lights = true) {
        Material m;
        m.emissive = emissive;
        m.glow_light = lights;
        materials.push_back(m);
        return static_cast<u32>(materials.size() - 1);
    }
    void add(const DVec3& at, const Vec3& size, u32 look, MeshId mesh = k_cube) {
        Instance i;
        i.position = at;
        i.scale = size;
        i.material = look;
        i.mesh = mesh;
        instances.push_back(i);
    }
    const std::vector<LocalLight>& find() {
        glow.find(instances, cells, materials, lamps, meshes,
                  [this](MeshId id) { return id == k_cube ? cube : id == k_plane ? plane : Mesh{}; },
                  [this](const DVec3&, const DVec3&, std::vector<u32>& out) {
                      for (u32 i = 0; i < instances.size(); ++i) out.push_back(i);
                  },
                  camera);
        return glow.lights();
    }
};

float sent(const std::vector<LocalLight>& lights) {
    float all = 0.0f;
    for (const LocalLight& l : lights) all += l.intensity;
    return all;
}

} // namespace

GIANT_TEST("glow: a sign lights both ways from its faces, only outward against a wall, and nothing with a lamp in it") {
    Scene s;
    const u32 red = s.material({4.0f, 1.0f, 0.0f});
    s.add({10.0, 2.0, -5.0}, {2.0f, 1.0f, 0.05f}, red);
    std::vector<LocalLight> lit = s.find();
    GIANT_CHECK(lit.size() == 4); // (two panels a side: 2 m by 1 m in patches of 1.5 m at least)
    for (const LocalLight& l : lit) {
        GIANT_CHECK(l.glow && l.kind == LightKind::rect && std::fabs(std::fabs(l.direction.z) - 1.0f) < 1e-4f);
        GIANT_CHECK((l.position.z + 5.0) * l.direction.z > 0.02);
        GIANT_CHECK(std::fabs(l.color.x - 1.0f) < 1e-5f && std::fabs(l.color.y - 0.25f) < 1e-5f);
    }
    GIANT_CHECK(std::fabs(sent(lit) - 2.0f * 4.0f * 2.0f) < 0.4f); // brightness times area, a side (its thin edges a little)
    GIANT_CHECK(!s.glow.changes().empty());
    s.find();
    GIANT_CHECK(s.glow.changes().empty()); // the same again: nothing to light again
    // A wall behind it (towards -z).
    s.add({10.0, 2.0, -5.13}, {6.0f, 5.0f, 0.2f}, 0);
    for (int i = 0; i < 120; ++i) lit = s.find();
    GIANT_CHECK(lit.size() == 2 && lit[0].direction.z > 0.99f && lit[1].direction.z > 0.99f);
    LocalLight lamp;
    lamp.position = {10.0, 2.0, -5.0};
    s.lamps.push_back(lamp);
    for (int i = 0; i < 120; ++i) lit = s.find();
    GIANT_CHECK(lit.empty());
}

GIANT_TEST("glow: a small thing sends a quarter of its surface's light all round, a long one from along it, a sheet from its face") {
    Scene s;
    const u32 white = s.material({2.0f, 2.0f, 2.0f});
    s.add({0.0, 1.0, 0.0}, {0.2f, 0.2f, 0.2f}, white);
    std::vector<LocalLight> lit = s.find();
    GIANT_CHECK(lit.size() == 1 && lit[0].kind == LightKind::point);
    GIANT_CHECK(std::fabs(sent(lit) - 2.0f * 0.24f / 4.0f) < 1e-4f);
    s.instances[0].scale = {4.0f, 0.1f, 0.1f}; // a tube
    lit = s.find();
    GIANT_CHECK(lit.size() == 4);
    GIANT_CHECK(std::fabs(sent(lit) - 2.0f * (4.0f * 0.4f + 0.02f) / 4.0f) < 1e-3f);
    s.instances[0].mesh = k_plane; // facing up
    s.instances[0].scale = {1.0f, 1.0f, 1.0f};
    lit = s.find();
    GIANT_CHECK(lit.size() == 1 && lit[0].kind == LightKind::rect && lit[0].direction.y > 0.99f);
    GIANT_CHECK(std::fabs(sent(lit) - 2.0f) < 1e-3f);
    s.materials[white].two_sided = true;
    GIANT_CHECK(s.find().size() == 2);
    s.instances[0].mesh = k_cube; // a big body: its six sides
    s.instances[0].scale = {1.0f, 1.0f, 1.0f};
    GIANT_CHECK(s.find().size() == 6);
}

GIANT_TEST("glow: off by material, by its map not there; one that comes on lights at once and what is round it again") {
    Scene s;
    const u32 dark = s.material({}), off = s.material({3.0f, 3.0f, 3.0f}, false);
    const u32 mapped = s.material({3.0f, 3.0f, 3.0f});
    s.materials[mapped].emissive_mapped = true;
    u32 k = 0;
    for (const u32 m : {dark, off, mapped}) s.add({5.0 * k++, 1.0, 0.0}, {0.3f, 0.3f, 0.3f}, m);
    s.cells = {{0, 3, 7}};
    GIANT_CHECK(s.find().empty() && s.glow.glowing() == 0);
    s.materials[dark].emissive = {0.0f, 2.0f, 0.0f}; // (its cell as it was)
    GIANT_CHECK(s.find().size() == 1 && s.glow.changes().size() == 1);
    s.materials[dark].emissive = {0.0f, 4.0f, 0.0f};
    s.find();
    GIANT_CHECK(s.glow.changes().size() == 1);
    s.materials[mapped].emissive_texture = 3;
    s.materials[mapped].emissive_average = {0.5f, 0.0f, 0.0f};
    GIANT_CHECK(s.find().size() == 2);
    // The second one's place taken by another in its cell, and one gone from the end.
    s.instances[0].material = off;
    s.cells[0].version = 8;
    GIANT_CHECK(s.find().size() == 1 && s.glow.glowing() == 1 && !s.glow.changes().empty());
    s.instances.clear();
    s.cells.clear();
    GIANT_CHECK(s.find().empty() && s.glow.changes().size() == 1);
}

GIANT_TEST("glow: many small ones together cost a few lights and send as much; no more than the most, the nearest first") {
    Scene s;
    const u32 white = s.material({5.0f, 5.0f, 5.0f});
    for (int i = 0; i < 400; ++i) s.add({(i % 20) * 0.1, (i / 20) * 0.1, 0.0}, {0.04f, 0.04f, 0.04f}, white);
    const std::vector<LocalLight>* lit = nullptr;
    for (int i = 0; i < 20; ++i) lit = &s.find(); // (looked at 32 a frame)
    GIANT_CHECK(lit->size() <= 16);
    GIANT_CHECK(std::fabs(sent(*lit) - 400.0f * 5.0f * 6.0f * 0.0016f / 4.0f) < 0.05f);
    s.instances.clear();
    for (int i = 0; i < 20000; ++i) s.add({(i % 200) * 3.0, 0.0, (i / 200) * 3.0}, {0.2f, 0.2f, 0.2f}, white);
    for (int i = 0; i < 20; ++i) lit = &s.find();
    GIANT_CHECK(!lit->empty() && lit->size() <= k_max_glow_lights && s.glow.used() == k_max_glows);
    bool here = false;
    for (const LocalLight& l : *lit) here = here || length(l.position) < 0.5;
    GIANT_CHECK(here);
    // Broken numbers do no harm.
    s.instances[0].position.x = NAN;
    s.instances[1].scale = {0.0f, NAN, 1.0f};
    s.materials[white].emissive.x = INFINITY;
    for (const LocalLight& l : s.find()) GIANT_CHECK(std::isfinite(l.intensity) && std::isfinite(l.position.x));
}

GIANT_TEST("glow: a sign on a wall as thin as a sheet lights nothing behind it; one under a glass cover still shines out") {
    for (const float thick : {0.0f, 0.003f, 0.03f, 0.2f}) {
        Scene s;
        const u32 red = s.material({4.0f, 1.0f, 0.0f});
        s.add({0.0, 2.0, 0.0}, {1.0f, 0.5f, 0.04f}, red);
        s.add({0.0, 2.0, -0.02 - 0.5 * double(thick)}, {6.0f, 4.0f, thick}, 0); // (behind it: toward -z)
        const std::vector<LocalLight> lit = s.find();
        GIANT_CHECK(!lit.empty());
        for (const LocalLight& l : lit) GIANT_CHECK(l.direction.z > 0.9f && l.position.z > 0.0);
    }
    Scene s;
    const u32 red = s.material({4.0f, 1.0f, 0.0f});
    Material clear;
    clear.glass = true;
    s.materials.push_back(clear);
    s.add({0.0, 2.0, 0.0}, {1.0f, 0.5f, 0.04f}, red);
    s.add({0.0, 2.0, 0.05}, {1.2f, 0.7f, 0.01f}, static_cast<u32>(s.materials.size() - 1));
    bool out = false;
    for (const LocalLight& l : s.find()) out = out || l.direction.z > 0.9f;
    GIANT_CHECK(out);
}

GIANT_TEST("glow: pieces that share a place but are turned or sized apart stand still") {
    Scene s;
    const u32 red = s.material({4.0f, 1.0f, 0.0f});
    for (int i = 0; i < 4; ++i) {
        s.add({5.0, 2.0, 5.0}, {1.0f + 0.5f * static_cast<float>(i), 1.0f, 0.1f}, red);
        s.instances.back().rotation = quat_from_axis_angle({0.0f, 1.0f, 0.0f}, 0.7f * static_cast<float>(i));
    }
    s.find();
    for (int i = 0; i < 5; ++i) {
        s.find();
        GIANT_CHECK(s.glow.changes().empty());
    }
}

GIANT_TEST("glow: a mesh is measured once, however many others come and go, and again when it is another") {
    Scene s;
    s.add({0.0, 2.0, 0.0}, {1.0f, 1.0f, 1.0f}, s.material({4.0f, 1.0f, 0.0f}));
    s.find();
    const u32 first = s.glow.measured();
    for (int i = 0; i < 20; ++i) {
        ++s.meshes;
        GIANT_CHECK(!s.find().empty());
    }
    GIANT_CHECK(s.glow.measured() == first);
    s.cube = std::make_shared<const geometry::ClusterMesh>(geometry::build_clusters(geometry::make_cube()));
    ++s.meshes;
    s.find();
    GIANT_CHECK(s.glow.measured() == first + 1);
}

GIANT_TEST("glow: walking past thousands changes few of those lit by") {
    Scene s;
    const u32 red = s.material({4.0f, 1.0f, 0.0f});
    for (int i = 0; i < 3000; ++i) {
        s.add({static_cast<double>(i % 60) * 2.0 - 60.0, 1.0 + (i * 7 % 5), static_cast<double>(i / 60) * 2.4 - 60.0}, {0.3f, 0.3f, 0.3f}, red);
    }
    for (int i = 0; i < 40; ++i) s.find();
    usize changes = 0;
    for (int i = 0; i < 200; ++i) {
        s.camera.x += 0.1;
        s.find();
        changes += s.glow.changes().size();
    }
    GIANT_CHECK(changes < 20); // (516 with none kept and all announced)
}
