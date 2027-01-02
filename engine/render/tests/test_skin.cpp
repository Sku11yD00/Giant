// Skinned meshes (renderer.h: add_skinned_mesh, set_pose): refused when
// unsound, posed on the GPU only when the pose changes, culled by the
// pose, kept out of the voxel world, and drawn where the pose puts them.
#include "measured_frame.h"

#include "giant/geometry/clusters.h"
#include "giant/geometry/mesh.h"
#include "giant/render/renderer.h"

#include "giant_test.h"
#include "screen_box.h"
#include "shadow_pages.h"
#include "skin_lod.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <limits>
#include <string>
#include <utility>
#include <vector>

using namespace giant;
using namespace giant::render;

namespace {

// Two balls 1 m wide, each cut into many clusters: one at the origin moved
// by joint 0, one at (0, 3, 0) moved by joint 1 (the "hand").
geometry::SkinnedClusterMesh two_balls(bool levels = false) {
    geometry::SkinnedTriangleMesh m;
    for (u16 joint = 0; joint < 2; ++joint) {
        const geometry::TriangleMesh ball = geometry::make_sphere(64, 32);
        const u32 base = static_cast<u32>(m.mesh.vertices.size());
        for (geometry::Vertex v : ball.vertices) {
            v.position.y += 3.0f * joint;
            m.mesh.vertices.push_back(v);
            geometry::SkinWeights w;
            w.joints = {joint, 0, 0, 0};
            w.weights = {255, 0, 0, 0};
            m.weights.push_back(w);
        }
        for (const u32 i : ball.indices) {
            m.mesh.indices.push_back(base + i);
        }
    }
    return geometry::build_skinned_clusters(m, levels);
}

// The two balls with morph targets: "reach" takes the hand ball 3 m along
// +x and 3 m down (to where bent() turns it), its normals turned toward +x;
// "still" moves nothing, resting at 0.5; "grow" swells the root ball to 5
// times its size (each vertex its own move).
geometry::SkinnedClusterMesh morphed_balls(bool levels = false) {
    geometry::SkinnedTriangleMesh m;
    for (u16 joint = 0; joint < 2; ++joint) {
        const geometry::TriangleMesh ball = geometry::make_sphere(64, 32);
        const u32 base = static_cast<u32>(m.mesh.vertices.size());
        for (geometry::Vertex v : ball.vertices) {
            v.position.y += 3.0f * joint;
            m.mesh.vertices.push_back(v);
            geometry::SkinWeights w;
            w.joints = {joint, 0, 0, 0};
            w.weights = {255, 0, 0, 0};
            m.weights.push_back(w);
        }
        for (const u32 i : ball.indices) m.mesh.indices.push_back(base + i);
    }
    geometry::MorphTarget reach{"reach", 0.0f, {}};
    for (u32 v = 0; v < m.mesh.vertices.size(); ++v) {
        if (m.weights[v].joints[0] == 1) reach.deltas.push_back({v, {3.0f, -3.0f, 0.0f}, {0.5f, 0.0f, 0.0f}});
    }
    geometry::MorphTarget grow{"grow", 0.0f, {}};
    for (u32 v = 0; v < m.mesh.vertices.size(); ++v) {
        if (m.weights[v].joints[0] == 0) grow.deltas.push_back({v, m.mesh.vertices[v].position * 4.0f, {}});
    }
    m.morphs = {reach, geometry::MorphTarget{"still", 0.5f, {}}, grow};
    return geometry::build_skinned_clusters(m, levels);
}

// Three balls, a joint each: the root's at the origin, the hand's at (0, 3, 0), a third at
// (0, -3, 0); and one thin triangle from the root ball to the hand ball, so joints 0 and 1
// share a triangle (no vertex), and joint 2 none with either.
geometry::SkinnedClusterMesh linked_balls() {
    geometry::SkinnedTriangleMesh m;
    std::array<u32, 3> base{};
    for (u16 joint = 0; joint < 3; ++joint) {
        const geometry::TriangleMesh ball = geometry::make_sphere(32, 16);
        base[joint] = static_cast<u32>(m.mesh.vertices.size());
        for (geometry::Vertex v : ball.vertices) {
            v.position.y += joint == 1 ? 3.0f : joint == 2 ? -3.0f : 0.0f;
            m.mesh.vertices.push_back(v);
            geometry::SkinWeights w;
            w.joints = {joint, 0, 0, 0};
            w.weights = {255, 0, 0, 0};
            m.weights.push_back(w);
        }
        for (const u32 i : ball.indices) m.mesh.indices.push_back(base[joint] + i);
    }
    m.mesh.indices.insert(m.mesh.indices.end(), {base[0], base[1], base[1] + 1});
    return geometry::build_skinned_clusters(m, false);
}

// Joint 1 turned -90 degrees about z round the origin: the hand goes from
// (0, 3, 0) to (3, 0, 0).
std::array<Mat4, 2> bent() {
    return {Mat4{}, mat4_from_transform({}, quat_from_axis_angle({0.0f, 0.0f, 1.0f}, -k_pi * 0.5f), {1.0f, 1.0f, 1.0f})};
}
constexpr geometry::Sphere k_bent_bounds{{1.5f, 0.0f, 0.0f}, 2.2f};
std::array<Mat4, 2> two_balls_bind() { return {}; }

struct NullScene {
    std::unique_ptr<rhi::Device> device;
    std::unique_ptr<Renderer> renderer;
    rhi::TextureHandle target;
    // `cover`: RendererDesc::shadow_cover (off for tests that count the sun's shadow pages).
    explicit NullScene(bool cover = true) {
        rhi::DeviceDesc desc;
        desc.backend = rhi::Backend::null;
        device = rhi::create_device(desc);
        RendererDesc rd;
        rd.shadow_cover = cover;
        renderer = Renderer::create(*device, rd);
        rhi::TextureDesc t;
        t.width = 320;
        t.height = 180;
        t.format = rhi::Format::rgba8_srgb;
        t.usage = rhi::TextureUsage::render_target;
        target = device->create_texture(t);
    }
    RenderStats draw(const FrameInput& frame) {
        rhi::CommandList* cmd = device->begin_frame(nullptr);
        renderer->render(*cmd, target, frame);
        device->end_frame();
        return renderer->last_stats();
    }
};

} // namespace

GIANT_TEST("skin: unsound skinned meshes and poses are refused") {
    NullScene s;
    GIANT_CHECK(s.renderer != nullptr);
    if (s.renderer == nullptr) return;
    Renderer& r = *s.renderer;
    GIANT_CHECK(r.add_skinned_mesh({}, 2) == k_no_mesh);
    GIANT_CHECK(r.add_skinned_mesh(two_balls(), 0) == k_no_mesh);
    GIANT_CHECK(r.add_skinned_mesh(two_balls(), k_max_skin_joints + 1) == k_no_mesh);
    GIANT_CHECK(r.add_skinned_mesh(two_balls(), 1) == k_no_mesh); // joint 1 is used
    geometry::SkinnedClusterMesh short_weights = two_balls();
    short_weights.weights.pop_back();
    GIANT_CHECK(r.add_skinned_mesh(std::move(short_weights), 2) == k_no_mesh);
    geometry::SkinnedClusterMesh light = two_balls();
    light.weights[5].weights = {0, 0, 0, 0}; // would fall to the origin
    GIANT_CHECK(r.add_skinned_mesh(std::move(light), 2) == k_no_mesh);
    geometry::SkinnedClusterMesh heavy = two_balls();
    heavy.weights[5].weights = {200, 100, 0, 0};
    GIANT_CHECK(r.add_skinned_mesh(std::move(heavy), 2) == k_no_mesh);
    // Clusters not group by group (the pose pass takes runs of them by depth).
    geometry::SkinnedClusterMesh shuffled = two_balls(true);
    GIANT_CHECK(shuffled.mesh.levels > 1 && shuffled.mesh.groups.size() > 2);
    std::swap(shuffled.mesh.groups[0], shuffled.mesh.groups.back());
    GIANT_CHECK(r.add_skinned_mesh(std::move(shuffled), 2) == k_no_mesh);
    // With levels of detail, it is taken.
    const MeshId levels = r.add_skinned_mesh(two_balls(true), 2);
    GIANT_CHECK(levels != k_no_mesh && r.skinned(levels) && r.mesh(levels)->levels > 1);
    r.remove_mesh(levels);
    // An unused joint slot may name anything (its weight is 0).
    geometry::SkinnedClusterMesh spare = two_balls();
    spare.weights[0].joints[3] = 999;
    const MeshId id = r.add_skinned_mesh(std::move(spare), 2);
    GIANT_CHECK(id != k_no_mesh && r.skinned(id) && !r.skinned(r.builtin(BuiltinMesh::cube)));

    const std::array<Mat4, 2> pose = bent();
    GIANT_CHECK(r.set_pose(id, pose, k_bent_bounds));
    GIANT_CHECK(!r.set_pose(id, std::span<const Mat4>(pose).first(1), k_bent_bounds)); // a joint short
    GIANT_CHECK(!r.set_pose(r.builtin(BuiltinMesh::cube), {}, k_bent_bounds));          // not skinned
    GIANT_CHECK(!r.set_pose(k_no_mesh, pose, k_bent_bounds));
    std::array<Mat4, 2> broken = pose;
    broken[1].at(0, 3) = std::numeric_limits<float>::quiet_NaN();
    GIANT_CHECK(!r.set_pose(id, broken, k_bent_bounds));
    GIANT_CHECK(!r.set_pose(id, pose, {{0, 0, 0}, -1.0f}));
    GIANT_CHECK(!r.set_pose(id, pose, {{0, std::numeric_limits<float>::infinity(), 0}, 1.0f}));
    r.remove_mesh(id);
    GIANT_CHECK(!r.skinned(id) && !r.set_pose(id, pose, k_bent_bounds));
}

GIANT_TEST("skin: a pose is put on the GPU once, after the mesh loads, and again when it changes") {
    NullScene s;
    if (s.renderer == nullptr) return;
    Renderer& r = *s.renderer;
    const MeshId id = r.add_skinned_mesh(two_balls(), 2);
    GIANT_CHECK(id != k_no_mesh);
    std::vector<Instance> instances(1);
    instances[0].mesh = id;
    instances[0].position = {0.0, 1.5, -10.0};
    FrameInput frame = measured_frame();
    frame.instances = instances;
    frame.settings.gpu_culling = false;
    RenderStats st = s.draw(frame);
    for (int i = 0; i < 8 && !r.mesh_ready(id); ++i) st = s.draw(frame);
    GIANT_CHECK(r.mesh_ready(id));
    GIANT_CHECK(st.posed == 1 && st.skinned_meshes == 1); // the bind pose, once loaded
    st = s.draw(frame);
    GIANT_CHECK(st.posed == 0);
    const u32 dispatches = s.device->last_frame_stats().dispatches + 1; // (with one to pose it)
    GIANT_CHECK(r.set_pose(id, bent(), k_bent_bounds));
    st = s.draw(frame);
    GIANT_CHECK(st.posed == 1 && s.device->last_frame_stats().dispatches == dispatches);
    st = s.draw(frame);
    GIANT_CHECK(st.posed == 0);
    // Posed even when not in view (another instance of it may be, or a shadow).
    instances[0].position = {0.0, 0.0, 1000.0};
    GIANT_CHECK(r.set_pose(id, bent(), k_bent_bounds));
    st = s.draw(frame);
    GIANT_CHECK(st.posed == 1 && st.instances == 0);
    r.remove_mesh(id);
    st = s.draw(frame);
    GIANT_CHECK(st.posed == 0 && st.skinned_meshes == 0);
}

GIANT_TEST("skin: the CPU cut takes every cluster when the pose is in view, none when it is out") {
    NullScene s;
    if (s.renderer == nullptr) return;
    Renderer& r = *s.renderer;
    const MeshId id = r.add_skinned_mesh(two_balls(), 2);
    const usize clusters = r.mesh(id)->clusters.size();
    GIANT_CHECK(clusters > 16);
    std::vector<Instance> instances(1);
    instances[0].mesh = id;
    instances[0].position = {0.0, 0.0, -1000.0}; // far: a plain mesh would draw a few coarse clusters
    FrameInput frame = measured_frame();
    frame.instances = instances;
    frame.settings.gpu_culling = false;
    frame.view.vertical_fov_degrees = 30.0f;
    RenderStats st = s.draw(frame);
    for (int i = 0; i < 8 && !r.mesh_ready(id); ++i) st = s.draw(frame);
    st = s.draw(frame);
    GIANT_CHECK(st.instances == 1 && st.clusters == clusters);
    // Looking at where the hand is bent to, from close by: the bind pose
    // is out of view, the pose in it.
    instances[0].position = {0.0, 0.0, 0.0};
    frame.view.position = {4.0, 0.0, 3.0};
    st = s.draw(frame);
    GIANT_CHECK(st.instances == 0 && st.clusters == 0);
    GIANT_CHECK(r.set_pose(id, bent(), k_bent_bounds));
    st = s.draw(frame);
    GIANT_CHECK(st.instances == 1 && st.clusters == clusters);
}

GIANT_TEST("skin: a skinned mesh is never left to the far field nor held by the voxel world") {
    NullScene s;
    if (s.renderer == nullptr) return;
    Renderer& r = *s.renderer;
    const MeshId id = r.add_skinned_mesh(two_balls(), 2);
    std::vector<Instance> instances(2);
    instances[0].mesh = id;
    instances[0].scale = {10, 10, 10};
    instances[0].position = {0.0, 0.0, -1000.0};
    instances[1].mesh = r.builtin(BuiltinMesh::sphere);
    instances[1].scale = {10, 10, 10};
    instances[1].position = {300.0, 0.0, -1000.0};
    FrameInput frame = measured_frame();
    frame.instances = instances;
    frame.settings.gpu_culling = false;
    frame.settings.far_field_distance = 500.0f;
    frame.settings.voxel_ms_per_frame = 50.0f;
    RenderStats st = s.draw(frame);
    for (int i = 0; i < 200 && (st.voxel_pending > 0 || !r.mesh_ready(id)); ++i) st = s.draw(frame);
    st = s.draw(frame);
    GIANT_CHECK(st.far_field && st.far_culled == 1 && st.instances == 1); // the plain ball alone
    const auto solid_at = [&](const DVec3& p) {
        bool solid = false;
        for (const VoxelProbeLevel& l : r.probe_voxels(p)) solid = solid || std::string(l.state) == "solid";
        return solid;
    };
    GIANT_CHECK(solid_at({300.0, 0.0, -1000.0}));
    GIANT_CHECK(!solid_at({0.0, 0.0, -1000.0}));
}

GIANT_TEST("skin: d3d12 draws the pose, culled by refit clusters, and moves its shadow") {
    rhi::DeviceDesc desc;
    desc.backend = rhi::Backend::d3d12;
    desc.software_adapter = true;
    desc.debug_layer = true;
    auto device = rhi::create_device(desc);
    if (device == nullptr) {
        return; // not on Windows
    }
    auto renderer = Renderer::create(*device);
    GIANT_CHECK(renderer != nullptr);
    if (renderer == nullptr) {
        return;
    }
    constexpr u32 k_w = 96, k_h = 64;
    rhi::TextureDesc target_desc;
    target_desc.width = k_w;
    target_desc.height = k_h;
    target_desc.format = rhi::Format::rgba8_srgb;
    target_desc.usage = rhi::TextureUsage::render_target;
    const rhi::TextureHandle target = device->create_texture(target_desc);
    const auto render = [&](FrameInput& frame, int frames) {
        for (int i = 0; i < frames; ++i) {
            rhi::CommandList* cmd = device->begin_frame(nullptr);
            GIANT_CHECK(cmd != nullptr);
            if (cmd != nullptr) {
                renderer->render(*cmd, target, frame);
                device->end_frame();
            }
        }
        device->wait_idle();
        return device->read_texture(target);
    };
    const auto green = [&](const std::vector<u8>& p, u32 x, u32 y) {
        const usize i = (static_cast<usize>(y) * k_w + x) * 4;
        return p.size() == k_w * k_h * 4 && p[i + 1] > 100 && p[i + 2] < 60;
    };

    // The hand, emissive green on blue, seen where the pose bends it to:
    // its bind place is out of view, so only clusters refit to the pose
    // pass culling.
    const MeshId id = renderer->add_skinned_mesh(two_balls(), 2);
    GIANT_CHECK(id != k_no_mesh);
    const DVec3 origin{-30'000.0, 50.0, 90'000.0};
    std::vector<Instance> instances(1);
    instances[0].mesh = id;
    instances[0].position = origin;
    std::vector<Material> materials(1);
    materials[0].base_color = {0.0f, 0.0f, 0.0f};
    materials[0].emissive = {0.0f, 0.8f, 0.0f};
    FrameInput frame = measured_frame();
    frame.settings.auto_exposure = false; // (Lighting::exposure alone, no bloom: the colours checked hold)
    frame.settings.bloom = false;
    frame.view.position = origin + DVec3{3.0, 0.0, 4.0};
    frame.view.vertical_fov_degrees = 30.0f;
    frame.instances = instances;
    frame.materials = materials;
    frame.lighting.background = {0.0f, 0.0f, 1.0f};
    frame.settings.shadows = false;
    frame.settings.gi = false;
    frame.settings.antialiasing = false;
    const std::array<bool, 3> gpu = {false, true, true};
    const std::array<bool, 3> mesh_shaders = {false, false, true};
    for (usize mode = 0; mode < gpu.size(); ++mode) {
        frame.settings.gpu_culling = gpu[mode];
        frame.settings.mesh_shaders = mesh_shaders[mode];
        GIANT_CHECK(renderer->set_pose(id, std::array<Mat4, 2>{}, two_balls().mesh.bounds)); // bind
        const auto bind = render(frame, 8);
        GIANT_CHECK(!green(bind, k_w / 2, k_h / 2));
        GIANT_CHECK(renderer->set_pose(id, bent(), k_bent_bounds));
        const auto posed = render(frame, 8);
        GIANT_CHECK(green(posed, k_w / 2, k_h / 2)); // the hand, ahead
        GIANT_CHECK(!green(posed, 2, 2));            // the corner: background
    }
    // Morphs: unposed, the hand's "reach" target takes it to the same place
    // (its bounds, given without morphs, widened by the renderer).
    const MeshId morphed = renderer->add_skinned_mesh(morphed_balls(), 2);
    GIANT_CHECK(morphed != k_no_mesh && renderer->morph_targets(morphed) == 3);
    instances[0].mesh = morphed;
    for (usize mode = 0; mode < gpu.size(); ++mode) {
        frame.settings.gpu_culling = gpu[mode];
        frame.settings.mesh_shaders = mesh_shaders[mode];
        const geometry::Sphere at_bind = morphed_balls().mesh.bounds;
        GIANT_CHECK(renderer->set_pose(morphed, std::array<Mat4, 2>{}, at_bind, std::array<float, 3>{0.0f, 0.0f, 0.0f}));
        const auto base = render(frame, 8);
        GIANT_CHECK(!green(base, k_w / 2, k_h / 2) && !green(base, 20, k_h / 2));
        GIANT_CHECK(renderer->set_pose(morphed, std::array<Mat4, 2>{}, at_bind, std::array<float, 3>{1.0f, 0.0f, 0.0f}));
        const auto reached = render(frame, 8);
        GIANT_CHECK(green(reached, k_w / 2, k_h / 2));
        GIANT_CHECK(!green(reached, 2, 2));
        // Half way: the hand at (1.5, 1.5, 0), above the middle and left of it.
        GIANT_CHECK(renderer->set_pose(morphed, std::array<Mat4, 2>{}, at_bind, std::array<float, 3>{0.5f, 0.0f, 0.0f}));
        GIANT_CHECK(!green(render(frame, 8), k_w / 2, k_h / 2));
        // Grown, the root ball (2.5 m round, 3 m left of the view's axis)
        // reaches in from the left: each vertex moved by its own delta.
        GIANT_CHECK(renderer->set_pose(morphed, std::array<Mat4, 2>{}, at_bind, std::array<float, 3>{0.0f, 0.0f, 1.0f}));
        const auto grown = render(frame, 8);
        GIANT_CHECK(green(grown, 20, k_h / 2) && !green(grown, k_w - 3, k_h / 2));
    }
    instances[0].mesh = id;
    renderer->remove_mesh(morphed);

    // Shadows: the hand over ground, seen from above, the sun to +X. Moved
    // 3 m by the pose, its shadow goes with it.
    instances.resize(2);
    instances[1].mesh = renderer->builtin(BuiltinMesh::plane);
    instances[1].position = origin + DVec3{0.0, -1.5, 0.0};
    instances[1].scale = {40.0f, 1.0f, 40.0f};
    instances[1].material = 1;
    instances[0].position = origin + DVec3{0.0, -3.0, 0.0}; // the hand 1.5 m over the ground, the other ball under it
    materials.resize(2);
    materials[1].base_color = {0.7f, 0.7f, 0.7f};
    materials[1].roughness = 0.9f;
    materials[0] = materials[1];
    frame.instances = instances;
    frame.materials = materials;
    frame.view.position = origin + DVec3{0.0, 4.5, 0.0};
    frame.view.orientation = quat_from_axis_angle({1.0f, 0.0f, 0.0f}, -k_pi * 0.5f);
    frame.view.vertical_fov_degrees = 60.0f;
    frame.lighting.sun_direction = normalize_or_zero(Vec3{0.6f, 0.8f, 0.0f});
    frame.lighting.sun_light = {3.0f, 3.0f, 3.0f};
    frame.lighting.sky_light = {0.1f, 0.1f, 0.1f};
    frame.lighting.ground_light = {0.1f, 0.1f, 0.1f};
    frame.settings.gpu_culling = true;
    frame.settings.mesh_shaders = true;
    GIANT_CHECK(renderer->set_pose(id, std::array<Mat4, 2>{}, two_balls().mesh.bounds));
    frame.settings.shadows = false;
    const auto plain = render(frame, 16);
    frame.settings.shadows = true;
    const auto shadowed = render(frame, 16);
    // The hand pushed 3 m to -Z (up the screen): the shadow leaves.
    const Mat4 away = mat4_from_transform({0.0f, 0.0f, -3.0f}, Quat{}, {1.0f, 1.0f, 1.0f});
    GIANT_CHECK(renderer->set_pose(id, std::array<Mat4, 2>{Mat4{}, away}, {{0.0f, 1.5f, -1.5f}, 3.0f}));
    const auto moved = render(frame, 16);
    if (plain.size() == k_w * k_h * 4 && shadowed.size() == plain.size() && moved.size() == plain.size()) {
        const auto at = [](const std::vector<u8>& p, u32 x, u32 y) { return int{p[(static_cast<usize>(y) * k_w + x) * 4]}; };
        // About 0.108 m a pixel on the ground; the hand's shadow falls about
        // 1.1 m to -X of it.
        const u32 shade_x = k_w / 2 - 10;
        GIANT_CHECK(at(shadowed, shade_x, k_h / 2) < at(plain, shade_x, k_h / 2) / 2);
        GIANT_CHECK(std::abs(at(moved, shade_x, k_h / 2) - at(plain, shade_x, k_h / 2)) <= 3); // sunlit again
    }
    GIANT_CHECK(!device->device_lost());
    GIANT_CHECK(device->validation_errors() == 0);
    device->destroy(target);
}

GIANT_TEST("skin: poses set before loading are put on once; slots go between skinned and plain meshes") {
    NullScene s;
    if (s.renderer == nullptr) return;
    Renderer& r = *s.renderer;
    const MeshId id = r.add_skinned_mesh(two_balls(), 2);
    GIANT_CHECK(r.set_pose(id, bent(), k_bent_bounds));
    GIANT_CHECK(r.set_pose(id, bent(), k_bent_bounds));
    std::vector<Instance> instances(1);
    instances[0].mesh = id;
    instances[0].position = {0.0, 0.0, -10.0};
    FrameInput frame = measured_frame();
    frame.instances = instances;
    // GPU culling, with shadows (their tracking of skinned meshes runs).
    frame.settings.gpu_culling = true;
    u32 posed = 0;
    for (int i = 0; i < 12; ++i) {
        posed += s.draw(frame).posed;
    }
    GIANT_CHECK(r.mesh_ready(id) && posed == 1);
    GIANT_CHECK(r.set_pose(id, two_balls_bind(), two_balls().mesh.bounds));
    GIANT_CHECK(s.draw(frame).posed == 1);
    // Its slot goes to a plain mesh, then to a skinned one again.
    r.remove_mesh(id);
    GIANT_CHECK(s.draw(frame).skinned_meshes == 0);
    const MeshId plain = r.add_mesh(geometry::build_clusters(geometry::make_cube()));
    GIANT_CHECK(plain == id && !r.skinned(plain) && !r.set_pose(plain, bent(), k_bent_bounds));
    r.remove_mesh(plain);
    const MeshId again = r.add_skinned_mesh(two_balls(), 2);
    GIANT_CHECK(again == id && r.skinned(again));
    posed = 0;
    for (int i = 0; i < 12; ++i) {
        posed += s.draw(frame).posed;
    }
    GIANT_CHECK(posed == 1 && s.renderer->last_stats().skinned_meshes == 1);
}

GIANT_TEST("skin: a pose changing under a lamp draws the lamp's shadow again") {
    NullScene s;
    if (s.renderer == nullptr) return;
    Renderer& r = *s.renderer;
    const MeshId id = r.add_skinned_mesh(two_balls(), 2);
    std::vector<Instance> instances(1);
    instances[0].mesh = id;
    instances[0].position = {0.0, 0.0, -4.0};
    std::vector<LocalLight> lights(1);
    lights[0].position = {0.0, 2.0, -4.0};
    lights[0].range = 8.0f;
    lights[0].shadow_id = 3;
    FrameInput frame = measured_frame();
    frame.instances = instances;
    frame.lights = lights;
    RenderStats st = s.draw(frame);
    for (int i = 0; i < 8 && !r.mesh_ready(id); ++i) st = s.draw(frame);
    s.draw(frame);
    st = s.draw(frame);
    GIANT_CHECK(st.local_shadows == 1 && st.local_shadow_drawn == 0); // settled
    // Posed in place (its instance unmoved): drawn again.
    GIANT_CHECK(r.set_pose(id, bent(), k_bent_bounds));
    st = s.draw(frame);
    GIANT_CHECK(st.local_shadow_drawn == 6);
    st = s.draw(frame);
    GIANT_CHECK(st.local_shadow_drawn == 0);
}

GIANT_TEST("skin: a giant's shadows are tracked joint by joint: a pose dirties under what moved, not under all of her") {
    NullScene s;
    if (s.renderer == nullptr) return;
    Renderer& r = *s.renderer;
    const MeshId id = r.add_skinned_mesh(two_balls(), 2);
    // Ten times the size: the root ball 10 m wide at the origin, the hand's at (0, 30, 0).
    std::vector<Instance> instances(1);
    instances[0].mesh = id;
    instances[0].position = {0.0, 0.0, -100.0};
    instances[0].scale = {10.0f, 10.0f, 10.0f};
    // A lamp by the root ball, far from the hand's wherever it goes; one behind where the hand
    // is, and one behind where it will be.
    std::vector<LocalLight> lights(1);
    lights[0].position = {0.0, 8.0, -100.0};
    lights[0].range = 8.0f;
    lights[0].shadow_id = 3;
    FrameInput frame = measured_frame();
    frame.instances = instances;
    frame.lights = lights;
    const auto settle = [&] {
        RenderStats st = s.draw(frame);
        for (int i = 0; i < 8 && !r.mesh_ready(id); ++i) st = s.draw(frame);
        for (int i = 0; i < 4; ++i) st = s.draw(frame);
        return st;
    };
    RenderStats st = settle();
    GIANT_CHECK(st.local_shadows == 1 && st.local_shadow_drawn == 0);
    GIANT_CHECK(st.shadow_skin_tracked == 1 && st.shadow_skin_moved == 0);
    // The hand swung round: one joint moved, and the lamp by the root ball draws nothing again.
    GIANT_CHECK(r.set_pose(id, bent(), k_bent_bounds));
    u32 moved = 0;
    u32 lamp = 0;
    for (int i = 0; i < 4; ++i) {
        st = s.draw(frame);
        moved += st.shadow_skin_moved;
        lamp += st.local_shadow_drawn;
        GIANT_CHECK(st.shadow_skin_tracked == 1);
    }
    GIANT_CHECK(moved == 1 && lamp == 0);
    // Swung back with a lamp behind where it comes to: that lamp's shadow is drawn again; and
    // away again with one where it goes: both are (where it was, and where it is).
    lights[0].position = {0.0, 30.0, -108.0};
    frame.lights = lights;
    settle();
    GIANT_CHECK(r.set_pose(id, two_balls_bind(), two_balls().mesh.bounds));
    lamp = 0;
    for (int i = 0; i < 4; ++i) lamp += s.draw(frame).local_shadow_drawn;
    GIANT_CHECK(lamp == 6);
    lights.push_back(lights[0]);
    lights[1].position = {30.0, 0.0, -108.0};
    lights[1].shadow_id = 4;
    frame.lights = lights;
    settle();
    GIANT_CHECK(r.set_pose(id, bent(), k_bent_bounds));
    lamp = 0;
    for (int i = 0; i < 4; ++i) lamp += s.draw(frame).local_shadow_drawn;
    GIANT_CHECK(lamp == 12);
    lights.resize(1);
    lights[0].position = {0.0, 8.0, -100.0};
    frame.lights = lights;
    settle();
    // The root ball turned where it stands (its middle and size as they were): it moved, and
    // the lamp by it draws again.
    std::array<Mat4, 2> pose = bent();
    pose[0] = mat4_from_transform({}, quat_from_axis_angle({0.0f, 1.0f, 0.0f}, 0.5f), {1.0f, 1.0f, 1.0f});
    GIANT_CHECK(r.set_pose(id, pose, k_bent_bounds));
    moved = 0;
    lamp = 0;
    for (int i = 0; i < 4; ++i) {
        st = s.draw(frame);
        moved += st.shadow_skin_moved;
        lamp += st.local_shadow_drawn;
    }
    GIANT_CHECK(moved == 1 && lamp == 6);
    // A move under half a texel of the finest pages (3.9 mm) dirtied nothing; drifting on, it
    // does each time it adds up: a millimetre a step, at the fourth and the eighth.
    moved = 0;
    u32 first_at = 0;
    for (u32 step = 1; step <= 8; ++step) {
        pose[1] = mat4_from_transform({0.0f, 0.0f, 0.0001f * static_cast<float>(step)}, {}, {1.0f, 1.0f, 1.0f}) * bent()[1];
        GIANT_CHECK(r.set_pose(id, pose, k_bent_bounds));
        for (int i = 0; i < 3; ++i) moved += s.draw(frame).shadow_skin_moved;
        if (moved != 0 && first_at == 0) first_at = step;
    }
    GIANT_CHECK(moved == 2 && first_at == 4);
    // The root ball moved (by the lamp): the lamp's shadow is drawn again.
    pose[0] = mat4_from_transform({0.5f, 0.0f, 0.0f}, {}, {1.0f, 1.0f, 1.0f});
    GIANT_CHECK(r.set_pose(id, pose, k_bent_bounds));
    lamp = 0;
    for (int i = 0; i < 4; ++i) lamp += s.draw(frame).local_shadow_drawn;
    GIANT_CHECK(lamp == 6);
    // The widest soft edge of the sun's shadows: the least for her at this size (a ball of
    // some 20 m), as for a person.
    GIANT_CHECK(s.renderer->last_stats().shadow_soft_reach == k_shadow_soft_least);
    static_assert(shadow_soft_reach(0.0, 1.0f) == k_shadow_soft_least && shadow_soft_reach(20.0, 1.0f) == k_shadow_soft_least);
    static_assert(shadow_soft_reach(100.0, 1.0f) > 1.85f && shadow_soft_reach(100.0, 1.0f) < 1.87f); // 200 m of her, by the sun's width
    static_assert(shadow_soft_reach(100.0, 0.0f) == k_shadow_soft_least && shadow_soft_reach(100.0, 0.5f) < 0.94f);
    static_assert(shadow_soft_reach(1000.0, 1.0f) == k_shadow_soft_most && shadow_soft_reach(100.0, 9.0f) == k_shadow_soft_most);
    // She moved whole: every joint did.
    instances[0].position.x += 5.0;
    frame.instances = instances;
    st = s.draw(frame);
    GIANT_CHECK(st.shadow_skin_tracked == 1 && st.shadow_skin_moved == 2);
    // Grown tenfold again (a ball of some 200 m): her shadow's edge may be metres wide
    // (under the real sun: the default softness is half of it).
    frame.settings.shadow_softness = 1.0f;
    instances[0].scale = {100.0f, 100.0f, 100.0f};
    frame.instances = instances;
    st = s.draw(frame);
    GIANT_CHECK(st.shadow_soft_reach > 2.0f && st.shadow_soft_reach <= k_shadow_soft_most);
    // A person's size: tracked by its one box, as it was.
    instances[0].scale = {1.0f, 1.0f, 1.0f};
    frame.instances = instances;
    s.draw(frame);
    st = s.draw(frame);
    GIANT_CHECK(st.shadow_skin_tracked == 0 && st.shadow_skin_moved == 0);
    // Two of her drawn: by the box too (a ball is one place).
    instances[0].scale = {10.0f, 10.0f, 10.0f};
    instances.push_back(instances[0]);
    instances[1].position.x += 200.0;
    frame.instances = instances;
    s.draw(frame);
    st = s.draw(frame);
    GIANT_CHECK(st.shadow_skin_tracked == 0);
}

GIANT_TEST("skin: a giant's joint dirties round the joints it shares triangles with, and each tier of shadow levels in its turn") {
    NullScene s(false);
    if (s.renderer == nullptr) return;
    Renderer& r = *s.renderer;
    const MeshId id = r.add_skinned_mesh(linked_balls(), 3);
    GIANT_CHECK(id != k_no_mesh);
    if (id == k_no_mesh) return;
    std::vector<Instance> instances(1);
    instances[0].mesh = id;
    instances[0].position = {0.0, 0.0, -100.0};
    instances[0].scale = {10.0f, 10.0f, 10.0f};
    // A lamp beside the root ball, out of reach of the others'.
    std::vector<LocalLight> lights(1);
    lights[0].position = {10.0, 0.0, -100.0};
    lights[0].range = 6.0f;
    lights[0].shadow_id = 3;
    FrameInput frame = measured_frame();
    frame.instances = instances;
    frame.lights = lights;
    frame.lighting.sun_direction = {0.0f, 1.0f, 0.0f};
    const geometry::Sphere wide{{0.0f, 0.0f, 0.0f}, 6.0f};
    std::array<Mat4, 3> pose{};
    GIANT_CHECK(r.set_pose(id, pose, wide));
    RenderStats st = s.draw(frame);
    for (int i = 0; i < 8 && !r.mesh_ready(id); ++i) st = s.draw(frame);
    for (int i = 0; i < 4; ++i) st = s.draw(frame);
    GIANT_CHECK(st.local_shadows == 1 && st.local_shadow_drawn == 0 && st.shadow_skin_tracked == 1);
    const auto posed = [&](u32& moved, u32& lamp, u32& pages) {
        GIANT_CHECK(r.set_pose(id, pose, wide));
        moved = lamp = pages = 0;
        for (int i = 0; i < 4; ++i) {
            st = s.draw(frame);
            moved += st.shadow_skin_moved;
            lamp += st.local_shadow_drawn;
            pages += st.shadow_drawn;
        }
    };
    u32 moved = 0, lamp = 0, pages = 0;
    // The third ball moves: it shares no triangle with the root ball, whose lamp draws nothing.
    pose[2] = mat4_from_transform({0.0f, 0.0f, 0.3f}, {}, {1.0f, 1.0f, 1.0f});
    posed(moved, lamp, pages);
    GIANT_CHECK(moved == 1 && lamp == 0);
    // The hand ball moves: the triangle to the root ball changed, all along it, so the lamp
    // beside the root ball draws again.
    pose[1] = mat4_from_transform({0.0f, 0.0f, 0.3f}, {}, {1.0f, 1.0f, 1.0f});
    posed(moved, lamp, pages);
    GIANT_CHECK(moved == 1 && lamp == 6);
    // Shadow pages under the third ball, on a finer level (4: the finest reaching 100 m from the
    // camera) and on coarse ones.
    ShadowPages& sun = r.shadow_pages();
    const DVec3 under = instances[0].position + DVec3{0.0, -30.0, 3.0};
    const auto ask = [&](u32 level) {
        std::vector<u32> bits(sun.levels() * 8, 0u);
        const DVec3 l = sun.to_light(under);
        const double size = sun.page_size(level);
        const u32 slot = sun.slot_of(i32(std::floor(l.x / size)), i32(std::floor(l.y / size)));
        bits[level * 8 + slot / 32] |= 1u << (slot % 32);
        sun.request(bits);
    };
    ask(4);
    ask(7);
    ask(10);
    pages = 0;
    for (int i = 0; i < 4; ++i) pages += s.draw(frame).shadow_drawn;
    GIANT_CHECK(pages == 3 && s.renderer->last_stats().shadow_waiting == 0);
    // It moves 5 cm: over half a texel of level 3 (31 mm), under half of level 6 (0.25 m), so
    // level 4's page only.
    pose[2] = mat4_from_transform({0.0f, 0.0f, 0.305f}, {}, {1.0f, 1.0f, 1.0f});
    posed(moved, lamp, pages);
    GIANT_CHECK(moved == 1 && pages == 1);
    // On to 60 cm from where levels 6 to 8 last saw it: level 7's page too, level 10's not (2 m).
    pose[2] = mat4_from_transform({0.0f, 0.0f, 0.36f}, {}, {1.0f, 1.0f, 1.0f});
    posed(moved, lamp, pages);
    GIANT_CHECK(moved == 1 && pages == 2);
    // And 3 m on: all three.
    pose[2] = mat4_from_transform({0.0f, 0.0f, 0.66f}, {}, {1.0f, 1.0f, 1.0f});
    posed(moved, lamp, pages);
    GIANT_CHECK(moved == 1 && pages == 3);
    // Turned where she stands (about her middle: the box round her is the same): every joint moved.
    instances[0].rotation = quat_from_axis_angle({0.0f, 1.0f, 0.0f}, 0.4f);
    frame.instances = instances;
    st = s.draw(frame);
    GIANT_CHECK(st.shadow_skin_tracked == 1 && st.shadow_skin_moved == 3);
}

GIANT_TEST("skin: a giant's face shapes dirty under the joints they move, and add up like moves") {
    NullScene s;
    if (s.renderer == nullptr) return;
    Renderer& r = *s.renderer;
    const MeshId id = r.add_skinned_mesh(morphed_balls(), 2);
    std::vector<Instance> instances(1);
    instances[0].mesh = id;
    instances[0].position = {0.0, 0.0, -100.0};
    instances[0].scale = {10.0f, 10.0f, 10.0f};
    // A lamp by the root ball, one behind the hand's.
    std::vector<LocalLight> lights(2);
    lights[0].position = {0.0, 8.0, -100.0};
    lights[0].range = 8.0f;
    lights[0].shadow_id = 3;
    lights[1] = lights[0];
    lights[1].position = {0.0, 30.0, -108.0};
    lights[1].shadow_id = 4;
    FrameInput frame = measured_frame();
    frame.instances = instances;
    frame.lights = lights;
    const geometry::Sphere wide{{0.0f, 1.5f, 0.0f}, 8.0f};
    std::array<float, 3> weights = {0.0f, 0.5f, 0.0f};
    GIANT_CHECK(r.set_pose(id, two_balls_bind(), wide, weights));
    RenderStats st = s.draw(frame);
    for (int i = 0; i < 8 && !r.mesh_ready(id); ++i) st = s.draw(frame);
    for (int i = 0; i < 4; ++i) st = s.draw(frame);
    GIANT_CHECK(st.local_shadows == 2 && st.local_shadow_drawn == 0 && st.shadow_skin_tracked == 1);
    const auto pose = [&](u32& moved, u32& lamp) {
        GIANT_CHECK(r.set_pose(id, two_balls_bind(), wide, weights));
        moved = 0;
        lamp = 0;
        for (int i = 0; i < 4; ++i) {
            st = s.draw(frame);
            moved += st.shadow_skin_moved;
            lamp += st.local_shadow_drawn;
        }
    };
    u32 moved = 0;
    u32 lamp = 0;
    // "reach" moves the hand ball's vertices (joint 1) only: 4 m at her size. The lamp behind
    // the hand draws again, the one by the root ball does not.
    weights[0] = 0.1f;
    pose(moved, lamp);
    GIANT_CHECK(moved == 1 && lamp == 6);
    // "grow" swells the root ball (joint 0): the lamp by it.
    weights[2] = 0.01f;
    pose(moved, lamp);
    GIANT_CHECK(moved == 1 && lamp == 6);
    // A change too small to show (0.4 mm) dirties nothing, until such changes add up.
    weights[0] += 0.00001f;
    pose(moved, lamp);
    GIANT_CHECK(moved == 0 && lamp == 0);
    u32 sum = 0;
    for (int i = 0; i < 20; ++i) {
        weights[0] += 0.00001f;
        pose(moved, lamp);
        sum += moved;
    }
    GIANT_CHECK(sum >= 2 && sum <= 6); // (some 0.85 mm a step, with what the ball widens: every fifth or so)
    // A weight held while its joint moves: the ball is as wide as the shape makes it, so
    // the lamp the swollen root ball reaches is drawn again (the ball alone would not reach it).
    weights[2] = 1.0f;
    pose(moved, lamp);
    lights.resize(1);
    lights[0].position = {30.0, 0.0, -100.0}; // 30 m off: the ball is 5 m, swollen 25 m
    frame.lights = lights;
    for (int i = 0; i < 4; ++i) s.draw(frame);
    std::array<Mat4, 2> at = two_balls_bind();
    at[0] = mat4_from_transform({0.0f, 0.0f, 0.5f}, {}, {1.0f, 1.0f, 1.0f});
    GIANT_CHECK(r.set_pose(id, at, wide, weights));
    lamp = 0;
    for (int i = 0; i < 4; ++i) lamp += s.draw(frame).local_shadow_drawn;
    GIANT_CHECK(lamp == 6);
}

GIANT_TEST("skin: joint balls, which joints share triangles, and which balls moved") {
    // A joint's sphere at (0, 3, 0), radius 0.5, posed and placed.
    const float sphere[4] = {0.0f, 3.0f, 0.0f, 0.5f};
    const float none[4] = {0.0f, 0.0f, 0.0f, -1.0f};
    const auto rows = [](const Mat4& m) {
        std::vector<float> out(12);
        for (int r = 0; r < 3; ++r) {
            for (int c = 0; c < 4; ++c) out[static_cast<usize>(r * 4 + c)] = m.at(r, c);
        }
        return out;
    };
    SkinBall ball = skin_ball(rows(Mat4{}).data(), sphere, {100.0, 0.0, 0.0}, {}, {1.0f, 1.0f, 1.0f});
    GIANT_CHECK(std::fabs(ball.centre.x - 100.0) < 1e-6 && std::fabs(ball.centre.y - 3.0) < 1e-6);
    GIANT_CHECK(ball.radius >= 0.5 && ball.radius < 0.5 * 1.001); // a matrix that stretches nothing: its own radius
    // Turned a quarter about z by the joint, then sized 10 and turned a quarter about y by the instance.
    const Mat4 turn = mat4_from_transform({}, quat_from_axis_angle({0.0f, 0.0f, 1.0f}, -k_pi * 0.5f), {1.0f, 1.0f, 1.0f});
    ball = skin_ball(rows(turn).data(), sphere, {0.0, 0.0, 0.0}, quat_from_axis_angle({0.0f, 1.0f, 0.0f}, k_pi * 0.5f),
                     {10.0f, 10.0f, 10.0f}, 0.25f);
    GIANT_CHECK(std::fabs(ball.centre.x) < 1e-3 && std::fabs(ball.centre.y) < 1e-3 && std::fabs(ball.centre.z + 30.0) < 1e-3);
    GIANT_CHECK(ball.radius >= 7.5 && ball.radius < 7.5 * 1.001); // a turn stretches nothing either
    // A joint that sizes unevenly (1, 3, 2) and turns: its largest stretch, whatever the turn.
    const Mat4 uneven = mat4_from_transform({}, quat_from_axis_angle({0.6f, 0.0f, 0.8f}, 0.7f), {1.0f, 3.0f, 2.0f});
    ball = skin_ball(rows(uneven).data(), sphere, {}, {}, {1.0f, 1.0f, 1.0f});
    GIANT_CHECK(ball.radius >= 1.5 && ball.radius < 1.5 * 1.001);
    // A shear (x takes y): more than either axis alone, (1 + root 5) / 2.
    Mat4 shear{};
    shear.at(0, 1) = 1.0f;
    ball = skin_ball(rows(shear).data(), sphere, {}, {}, {1.0f, 1.0f, 1.0f});
    GIANT_CHECK(ball.radius >= 0.5 * 1.618 && ball.radius < 0.5 * 1.619);
    // Squashed flat, and a matrix of nothing: still a ball (of the stretch left, or none).
    const Mat4 flat = mat4_from_transform({}, {}, {2.0f, 0.0f, 2.0f});
    ball = skin_ball(rows(flat).data(), sphere, {}, {}, {1.0f, 1.0f, 1.0f});
    GIANT_CHECK(ball.radius >= 1.0 && ball.radius < 1.001);
    const std::vector<float> nothing(12, 0.0f);
    GIANT_CHECK(skin_ball(nothing.data(), sphere, {}, {}, {1.0f, 1.0f, 1.0f}).radius == 0.0);
    GIANT_CHECK(skin_ball(rows(Mat4{}).data(), none, {}, {}, {1.0f, 1.0f, 1.0f}).radius < 0.0);
    std::vector<float> broken = rows(Mat4{});
    broken[3] = std::numeric_limits<float>::quiet_NaN();
    GIANT_CHECK(skin_ball(broken.data(), sphere, {}, {}, {1.0f, 1.0f, 1.0f}).radius < 0.0);
    std::vector<SkinBall> balls;
    std::vector<float> two = rows(Mat4{});
    const std::vector<float> one = two; // (a list may not be put into itself)
    two.insert(two.end(), one.begin(), one.begin() + 12);
    const std::vector<float> spheres = {0.0f, 3.0f, 0.0f, 0.5f, 0.0f, 0.0f, 0.0f, -1.0f};
    skin_balls(two, spheres, {}, {}, {}, {1.0f, 1.0f, 1.0f}, balls);
    GIANT_CHECK(balls.size() == 2 && balls[0].radius > 0.0 && balls[1].radius < 0.0);
    // What morph targets add, per joint.
    const std::vector<float> more = {0.25f, 9.0f};
    skin_balls(two, spheres, more, {}, {}, {2.0f, 2.0f, 2.0f}, balls);
    GIANT_CHECK(balls[0].radius >= 1.5 && balls[0].radius < 1.5 * 1.001 && balls[0].reach == 0.75 && balls[1].radius < 0.0);

    // Vertices: one on joints 0 and 1, one on 1 and 2 (and 7 at weight 0: not counted), one on 3 alone.
    const std::vector<u16> joints = {0, 1, 0, 0, 1, 2, 7, 0, 3, 0, 0, 0};
    const std::vector<u8> weights = {128, 127, 0, 0, 200, 55, 0, 0, 255, 0, 0, 0};
    std::vector<u32> first;
    std::vector<u32> beside;
    // (Each vertex a triangle of its own.)
    const std::vector<u32> apart = {0, 0, 0, 1, 1, 1, 2, 2, 2};
    joints_beside(joints, weights, apart, 4, first, beside);
    GIANT_CHECK(first == (std::vector<u32>{0, 1, 3, 4, 4}) && beside == (std::vector<u32>{1, 0, 2, 1}));
    // A triangle from the first vertex to the third: joints 0, 1 and 3 share it, though no vertex does.
    std::vector<u32> first3;
    std::vector<u32> beside3;
    const std::vector<u32> joined = {0, 2, 2, 9, 9, 9};
    joints_beside(joints, weights, joined, 4, first3, beside3);
    GIANT_CHECK(first3 == (std::vector<u32>{0, 2, 4, 4, 6}) && beside3 == (std::vector<u32>{1, 3, 0, 3, 0, 1}));
    // Too many joints for the table: none.
    joints_beside(joints, weights, joined, k_max_beside_joints + 1, first3, beside3);
    GIANT_CHECK(first3.empty() && beside3.empty());

    // Four balls in a row, 10 m apart.
    const auto about = [](double a, double b) { return std::fabs(a - b) < 1e-9; };
    const auto ball_at = [](double x) {
        SkinBall b;
        b.centre = {x, 0.0, 0.0};
        b.radius = 1.0;
        b.reach = 1.0;
        b.stretch = 1.0;
        b.turn[0] = b.turn[4] = b.turn[8] = 1.0;
        return b;
    };
    std::vector<SkinBall> kept;
    std::vector<SkinBall> now(4);
    for (usize i = 0; i < 4; ++i) now[i] = ball_at(10.0 * static_cast<double>(i));
    std::vector<SkinBall> scratch;
    std::vector<std::pair<DVec3, DVec3>> dirty;
    const auto moved = [&](double slack = 0.1, std::span<const double> step = {}, u32 most = 64) {
        return moved_balls(kept, now, slack, step, first, beside, most, scratch, dirty);
    };
    // None kept yet: all of them, one box round them all (a slack larger: what was drawn may lie that far out).
    GIANT_CHECK(moved() == 4 && dirty.size() == 1 && kept.size() == 4);
    GIANT_CHECK(about(dirty[0].first.x, -1.1) && about(dirty[0].second.x, 31.1));
    dirty.clear();
    GIANT_CHECK(moved() == 0 && dirty.empty());
    // Under the slack: nothing, and what is kept stays, so drifting on adds up.
    now[3].centre.y = 0.06;
    GIANT_CHECK(moved() == 0 && kept[3].centre.y == 0.0);
    now[3].centre.y = 0.12;
    GIANT_CHECK(moved() == 1 && dirty.size() == 2 && kept[3].centre.y == 0.12);
    // Where it was, and where it is.
    GIANT_CHECK(about(dirty[0].first.x, 28.9) && about(dirty[0].second.x, 31.1) && about(dirty[0].first.y, -1.1) && about(dirty[0].second.y, 1.1));
    GIANT_CHECK(about(dirty[1].first.x, 28.9) && about(dirty[1].second.x, 31.1) && about(dirty[1].first.y, -0.98) && about(dirty[1].second.y, 1.22));
    dirty.clear();
    // Joint 1 moved: its boxes take in its neighbours 0 and 2 (a vertex blended between them lies between).
    now[1].centre.y = 5.0;
    GIANT_CHECK(moved() == 1 && dirty.size() == 2);
    GIANT_CHECK(about(dirty[0].first.x, -1.1) && about(dirty[0].second.x, 21.1) && about(dirty[0].first.y, -1.1) && about(dirty[0].second.y, 1.1));
    GIANT_CHECK(about(dirty[1].first.x, -1.1) && about(dirty[1].second.x, 21.1) && about(dirty[1].first.y, -1.1) && about(dirty[1].second.y, 6.1));
    dirty.clear();
    // Two neighbours moved at once: each one's boxes hold where the other was, and is.
    now[0].centre.z = 4.0;
    now[1].centre.z = 4.0;
    GIANT_CHECK(moved() == 2 && dirty.size() == 4);
    GIANT_CHECK(about(dirty[0].first.z, -1.1) && about(dirty[0].second.z, 1.1) && about(dirty[0].second.x, 11.1) && about(dirty[0].second.y, 6.1));
    GIANT_CHECK(about(dirty[1].first.z, 2.9) && about(dirty[1].second.z, 5.1) && about(dirty[1].second.x, 11.1));
    dirty.clear();
    // Turned in place (its centre and radius as they were): a point of its sphere went as far
    // as the turn takes it. A turn of 0.05 about z moves a point 1 m out some 5 cm: under the
    // slack; of 0.2, some 20 cm: moved.
    const auto turned = [&](double angle) {
        SkinBall b = ball_at(30.0);
        b.centre = kept[3].centre;
        b.turn[0] = b.turn[4] = std::cos(angle);
        b.turn[1] = -std::sin(angle);
        b.turn[3] = std::sin(angle);
        return b;
    };
    now[3] = turned(0.05);
    GIANT_CHECK(moved() == 0);
    now[3] = turned(0.2);
    GIANT_CHECK(moved() == 1 && dirty.size() == 2 && kept[3].turn[3] == std::sin(0.2));
    GIANT_CHECK(moved() == 0);
    // Mirrored in place: moved too.
    now[3].turn[8] = -1.0;
    GIANT_CHECK(moved() == 1);
    dirty.clear();
    // What morph targets moved since adds up against the slack, per joint, and is forgotten once taken.
    const std::vector<double> step = {0.0, 0.0, 0.04, 0.0};
    GIANT_CHECK(moved(0.1, step) == 0 && moved(0.1, step) == 0 && about(kept[2].drift, 0.08));
    GIANT_CHECK(moved(0.1, step) == 1 && dirty.size() == 2 && kept[2].drift == 0.0);
    // (Times how the joint stretches: twice the size, half the drift is enough.)
    now[2].stretch = 2.0;
    kept[2].stretch = 2.0;
    GIANT_CHECK(moved(0.1, step) == 0 && moved(0.1, step) == 1);
    now[2].stretch = 1.0;
    GIANT_CHECK(moved() == 0);
    dirty.clear();
    // Grown without moving, gone, and come back.
    now[2].radius = 1.5;
    GIANT_CHECK(moved() == 1);
    now[2].radius = -1.0;
    GIANT_CHECK(moved() == 1 && kept[2].radius < 0.0);
    GIANT_CHECK(moved() == 0);
    now[2].radius = 1.0;
    GIANT_CHECK(moved() == 1);
    // A slack that is no number: everything counts as moved (never silently nothing), the boxes not grown.
    dirty.clear();
    GIANT_CHECK(moved(std::numeric_limits<double>::quiet_NaN()) == 4 && dirty.size() == 8);
    GIANT_CHECK(std::isfinite(dirty[0].first.x) && std::isfinite(dirty[7].second.z));
    // More boxes than may be: one round them all, whatever comes after.
    dirty.assign(1, {DVec3{500.0, 500.0, 500.0}, DVec3{501.0, 501.0, 501.0}}); // (another's, left alone)
    for (usize i = 0; i < 4; ++i) now[i].centre.y += 50.0;
    GIANT_CHECK(moved(0.1, {}, 3) == 4 && dirty.size() == 2 && dirty[0].first.x == 500.0);
    GIANT_CHECK(about(dirty[1].first.x, -1.1) && about(dirty[1].second.x, 31.1) && about(dirty[1].first.y, -1.1) &&
                dirty[1].second.y > 55.0 && about(dirty[1].second.z, 5.1));
    // No neighbours given: each alone.
    dirty.clear();
    now[1].centre.y += 9.0;
    GIANT_CHECK(moved_balls(kept, now, 0.1, {}, {}, {}, 64, scratch, dirty) == 1 && about(dirty[0].first.x, 8.9) && about(dirty[0].second.x, 11.1));
}

GIANT_TEST("skin: how far a pose moves a vertex is bounded from the joints") {
    // Joint 0 moves a sphere at (0, 3, 0), radius 0.5; joint 1 nothing.
    const std::vector<float> spheres = {0.0f, 3.0f, 0.0f, 0.5f, 0.0f, 0.0f, 0.0f, -1.0f};
    const auto rows = [](const Mat4& m) {
        std::vector<float> out(12);
        for (int r = 0; r < 3; ++r) {
            for (int c = 0; c < 4; ++c) out[static_cast<usize>(r * 4 + c)] = m.at(r, c);
        }
        return out;
    };
    const auto both = [&](const Mat4& a, const Mat4& b) {
        std::vector<float> m = rows(a);
        const std::vector<float> n = rows(b);
        m.insert(m.end(), n.begin(), n.end());
        return m;
    };
    const Mat4 far_away = mat4_from_transform({100.0f, 0.0f, 0.0f}, {}, {1.0f, 1.0f, 1.0f});
    GIANT_CHECK(pose_reach(both(Mat4{}, Mat4{}), spheres) < 1e-4f); // bind
    GIANT_CHECK(pose_reach(both(Mat4{}, far_away), spheres) < 1e-4f); // the joint moving nothing
    const float moved = pose_reach(both(mat4_from_transform({0.0f, 0.0f, 2.0f}, {}, {1.0f, 1.0f, 1.0f}), Mat4{}),
                                   spheres);
    GIANT_CHECK(std::fabs(moved - 2.0f) < 1e-3f); // a shift moves everything by itself
    // A quarter turn about z: no point of the sphere moves further than the
    // bound, which is not far over the true most.
    const Mat4 turn = mat4_from_transform({}, quat_from_axis_angle({0.0f, 0.0f, 1.0f}, k_pi * 0.5f), {1.0f, 1.0f, 1.0f});
    const float reach = pose_reach(both(turn, Mat4{}), spheres);
    float most = 0.0f;
    for (int i = 0; i < 2000; ++i) {
        const float u = static_cast<float>(i) * 0.61803f, v = static_cast<float>(i % 97) / 96.0f * 2.0f - 1.0f;
        const float s = std::sqrt(std::max(0.0f, 1.0f - v * v));
        const Vec3 p = Vec3{0.0f, 3.0f, 0.0f} + Vec3{s * std::cos(u * 6.2832f), v, s * std::sin(u * 6.2832f)} * 0.5f;
        const Vec4 q = turn * Vec4{p.x, p.y, p.z, 1.0f};
        most = std::max(most, length(Vec3{q.x, q.y, q.z} - p));
    }
    GIANT_CHECK(reach >= most && reach < most * 1.5f);
    std::vector<float> broken = both(turn, Mat4{});
    broken[3] = std::numeric_limits<float>::quiet_NaN();
    GIANT_CHECK(pose_reach(broken, spheres) >= 1e30f && std::isfinite(pose_reach(broken, spheres)));
}

GIANT_TEST("skin: with levels, far draws and poses coarse, near fine, and the pose widens the cut") {
    NullScene s;
    if (s.renderer == nullptr) return;
    Renderer& r = *s.renderer;
    const MeshId id = r.add_skinned_mesh(two_balls(true), 2);
    GIANT_CHECK(id != k_no_mesh);
    const geometry::ClusterMesh& data = *r.mesh(id);
    const usize clusters = data.clusters.size();
    GIANT_CHECK(data.levels >= 3);
    usize originals = 0; // the clusters of depth 0
    for (const geometry::ClusterGroup& g : data.groups) originals += g.depth == 0 ? g.cluster_count : 0;
    std::vector<Instance> instances(1);
    instances[0].mesh = id;
    instances[0].position = {0.0, 1.5, -1000.0};
    FrameInput frame = measured_frame();
    frame.instances = instances;
    frame.settings.gpu_culling = false;
    frame.view.vertical_fov_degrees = 30.0f;
    RenderStats st = s.draw(frame);
    for (int i = 0; i < 8 && !r.mesh_ready(id); ++i) st = s.draw(frame);
    GIANT_CHECK(r.mesh_ready(id));
    // Far: a few coarse clusters drawn, and only the coarse depths posed.
    for (int i = 0; i < 4; ++i) st = s.draw(frame);
    GIANT_CHECK(st.instances == 1 && st.clusters > 0 && st.clusters < originals / 4);
    GIANT_CHECK(r.set_pose(id, two_balls_bind(), {{0.0f, 1.5f, 0.0f}, 2.2f}));
    st = s.draw(frame);
    GIANT_CHECK(st.posed == 1 && st.posed_clusters > 0 && st.posed_clusters < clusters - originals);
    const u32 far_clusters = st.clusters;

    // Near: the finest depth is asked for, shows and is posed a frame or
    // two later (the next update), then drawn.
    instances[0].position = {0.0, 0.0, -2.5}; // the lower ball fills the middle of the view
    for (int i = 0; i < 4; ++i) st = s.draw(frame);
    GIANT_CHECK(st.clusters > far_clusters);
    u32 depth0 = 0;
    {
        // Every pose since covers the whole mesh.
        GIANT_CHECK(r.set_pose(id, two_balls_bind(), {{0.0f, 1.5f, 0.0f}, 2.2f}));
        st = s.draw(frame);
        GIANT_CHECK(st.posed == 1 && st.posed_clusters == clusters);
        depth0 = st.clusters;
    }
    // Bent, at middle distances: the cut is never coarser than at bind and
    // somewhere finer (the spheres widen by how far the hand moved; where
    // exactly depends on the simplifier's levels, so a sweep).
    bool finer = false;
    for (const double z : {-12.0, -18.0, -25.0, -35.0, -50.0}) {
        instances[0].position = {0.0, 1.5, z};
        GIANT_CHECK(r.set_pose(id, two_balls_bind(), {{0.0f, 1.5f, 0.0f}, 2.2f}));
        for (int i = 0; i < 4; ++i) st = s.draw(frame);
        const u32 bind_triangles = st.triangles;
        GIANT_CHECK(r.set_pose(id, bent(), k_bent_bounds));
        for (int i = 0; i < 4; ++i) st = s.draw(frame);
        GIANT_CHECK(st.triangles >= bind_triangles);
        finer = finer || st.triangles > bind_triangles;
    }
    GIANT_CHECK(finer);
    GIANT_CHECK(depth0 > far_clusters);

    // Far again: once the fine depths go unused a while, they hide and the
    // pose pass skips them.
    instances[0].position = {0.0, 1.5, -1000.0};
    for (int i = 0; i < 60; ++i) st = s.draw(frame);
    GIANT_CHECK(r.set_pose(id, two_balls_bind(), {{0.0f, 1.5f, 0.0f}, 2.2f}));
    st = s.draw(frame);
    GIANT_CHECK(st.posed == 1 && st.posed_clusters < clusters - originals);
    GIANT_CHECK(st.clusters == far_clusters);
    // Not drawn at all: the coarsest only.
    instances[0].position = {0.0, 0.0, 1000.0};
    for (int i = 0; i < 60; ++i) st = s.draw(frame);
    GIANT_CHECK(r.set_pose(id, bent(), k_bent_bounds));
    st = s.draw(frame);
    GIANT_CHECK(st.posed == 1 && st.instances == 0 && st.posed_clusters < clusters - originals);
}

namespace {

// A ball skinned to joint 0 beside a second, smaller one whose vertices
// are all locked: its groups cannot simplify, so they are terminal at
// depth 0 (as stuck parts of a real mesh are).
geometry::SkinnedClusterMesh ball_and_stuck_ball() {
    geometry::TriangleMesh m = geometry::make_sphere(64, 32);
    std::vector<u8> locked(m.vertices.size(), 0);
    const geometry::TriangleMesh b = geometry::make_sphere(64, 32);
    const u32 base = static_cast<u32>(m.vertices.size());
    for (geometry::Vertex v : b.vertices) {
        v.position = v.position * 0.5f + Vec3{3.0f, 0.0f, 0.0f};
        m.vertices.push_back(v);
        locked.push_back(1);
    }
    for (const u32 i : b.indices) m.indices.push_back(base + i);
    geometry::SkinnedClusterMesh out;
    out.mesh = geometry::build_clusters(m, locked);
    out.weights.assign(out.mesh.vertices.size(), geometry::SkinWeights{{0, 0, 0, 0}, {255, 0, 0, 0}});
    return out;
}

} // namespace

GIANT_TEST("skin: terminal groups finer than the rest are always posed, and do not make far meshes pose everything") {
    const geometry::SkinnedClusterMesh stuck = ball_and_stuck_ball();
    const geometry::ClusterMesh& data = stuck.mesh;
    GIANT_CHECK(data.levels >= 3);
    usize shallow_terminal = 0;
    for (const geometry::ClusterGroup& g : data.groups) {
        shallow_terminal += geometry::is_root_group(g) && g.depth + 1 < data.levels ? g.cluster_count : 0;
    }
    GIANT_CHECK(shallow_terminal > 0);
    // The depths' bounds leave the terminal groups out: far away, only the
    // coarsest depth; near, the finest.
    const std::vector<geometry::LodBounds> depths = depth_bounds(data);
    geometry::LodView view;
    view.pixels_per_unit = 1000.0f;
    view.position = {0.0f, 0.0f, -5000.0f};
    GIANT_CHECK(finest_depth(depths, view) == data.levels - 1);
    view.position = {0.0f, 0.0f, -2.0f};
    GIANT_CHECK(finest_depth(depths, view) == 0);
    // The cut never takes a non-terminal cluster finer than finest_depth.
    for (const float z : {2.0f, 10.0f, 60.0f, 300.0f, 1000.0f}) {
        view.position = {0.0f, 0.0f, -z};
        std::vector<u32> cut;
        geometry::select_clusters(data, view, cut);
        const u32 finest = finest_depth(depths, view);
        for (const u32 c : cut) {
            const geometry::ClusterGroup& g = data.groups[data.clusters[c].group];
            GIANT_CHECK(geometry::is_root_group(g) || g.depth >= finest);
        }
    }

    NullScene s;
    if (s.renderer == nullptr) return;
    Renderer& r = *s.renderer;
    const MeshId id = r.add_skinned_mesh(stuck, 1);
    GIANT_CHECK(id != k_no_mesh);
    std::vector<Instance> instances(1);
    instances[0].mesh = id;
    instances[0].position = {0.0, 0.0, -1000.0};
    FrameInput frame = measured_frame();
    frame.instances = instances;
    frame.settings.gpu_culling = false;
    frame.view.vertical_fov_degrees = 30.0f;
    RenderStats st = s.draw(frame);
    for (int i = 0; i < 8 && !r.mesh_ready(id); ++i) st = s.draw(frame);
    for (int i = 0; i < 4; ++i) st = s.draw(frame);
    const Mat4 one[1] = {};
    GIANT_CHECK(r.set_pose(id, one, {{1.5f, 0.0f, 0.0f}, 2.5f}));
    st = s.draw(frame);
    // Far: the coarsest depth and the stuck ball's groups, nothing between.
    usize coarsest = 0;
    for (const geometry::ClusterGroup& g : data.groups) coarsest += g.depth + 1 == data.levels ? g.cluster_count : 0;
    GIANT_CHECK(st.posed == 1 && st.posed_clusters == coarsest + shallow_terminal);
    GIANT_CHECK(st.instances == 1 && st.clusters >= shallow_terminal);
}

GIANT_TEST("skin: copies share the geometry, pose on their own and outlive the original") {
    NullScene s;
    if (s.renderer == nullptr) return;
    Renderer& r = *s.renderer;
    GIANT_CHECK(r.add_skinned_copy(r.builtin(BuiltinMesh::cube)) == k_no_mesh); // not skinned
    GIANT_CHECK(r.add_skinned_copy(k_no_mesh) == k_no_mesh);
    const MeshId original = r.add_skinned_mesh(two_balls(true), 2);
    const MeshId a = r.add_skinned_copy(original);
    const MeshId b = r.add_skinned_copy(a);
    GIANT_CHECK(a != k_no_mesh && b != k_no_mesh && r.skinned(a) && r.skinned(b));
    GIANT_CHECK(r.mesh(a) == r.mesh(original) && r.mesh(b) == r.mesh(original)); // one CPU copy
    std::vector<Instance> instances(2);
    instances[0].mesh = a;
    instances[0].position = {-2.0, 0.0, -12.0};
    instances[1].mesh = b;
    instances[1].position = {2.0, 0.0, -12.0};
    FrameInput frame = measured_frame();
    frame.instances = instances;
    frame.settings.gpu_culling = false;
    frame.view.vertical_fov_degrees = 40.0f;
    RenderStats st = s.draw(frame);
    for (int i = 0; i < 8 && !(r.mesh_ready(a) && r.mesh_ready(b)); ++i) st = s.draw(frame);
    GIANT_CHECK(r.mesh_ready(a) && r.mesh_ready(b));
    for (int i = 0; i < 4; ++i) st = s.draw(frame);
    GIANT_CHECK(st.instances == 2 && st.skinned_meshes == 3);
    const u32 both = st.clusters;
    // Each its own pose: posing one poses that one alone, and its bent
    // hand widens its own cut only.
    GIANT_CHECK(r.set_pose(a, bent(), k_bent_bounds));
    st = s.draw(frame);
    GIANT_CHECK(st.posed == 1);
    for (int i = 0; i < 4; ++i) st = s.draw(frame);
    GIANT_CHECK(st.posed == 0 && st.clusters >= both);
    // The original goes; its copies stay drawn and posed.
    r.remove_mesh(original);
    GIANT_CHECK(r.skinned(a) && r.mesh(a) != nullptr && r.mesh(a)->clusters.size() > 0);
    GIANT_CHECK(r.set_pose(b, bent(), k_bent_bounds));
    st = s.draw(frame);
    GIANT_CHECK(st.posed == 1 && st.instances == 2 && st.skinned_meshes == 2);
    // A slot freed by the original is taken by a new copy of a copy.
    const MeshId c = r.add_skinned_copy(b);
    GIANT_CHECK(c == original && r.skinned(c));
    r.remove_mesh(a);
    r.remove_mesh(b);
    r.remove_mesh(c);
    st = s.draw(frame);
    GIANT_CHECK(st.skinned_meshes == 0 && st.instances == 0);
}

GIANT_TEST("skin: morph targets: unsound ones refused, weights checked, a change of weight poses again") {
    NullScene s;
    if (s.renderer == nullptr) return;
    Renderer& r = *s.renderer;
    // Unsound: a delta out of range, a vertex twice, a move not finite or
    // past a kilometre, too many targets.
    geometry::SkinnedClusterMesh bad = morphed_balls();
    bad.morphs[0].deltas.back().vertex = static_cast<u32>(bad.mesh.vertices.size());
    GIANT_CHECK(r.add_skinned_mesh(std::move(bad), 2) == k_no_mesh);
    bad = morphed_balls();
    bad.morphs[0].deltas.push_back(bad.morphs[0].deltas.front());
    GIANT_CHECK(r.add_skinned_mesh(std::move(bad), 2) == k_no_mesh);
    bad = morphed_balls();
    bad.morphs[0].deltas[3].normal.y = std::numeric_limits<float>::infinity();
    GIANT_CHECK(r.add_skinned_mesh(std::move(bad), 2) == k_no_mesh);
    bad = morphed_balls();
    bad.morphs[2].deltas[0].position.x = 2000.0f; // past a kilometre
    GIANT_CHECK(r.add_skinned_mesh(std::move(bad), 2) == k_no_mesh);
    bad = morphed_balls();
    bad.morphs.resize(geometry::k_max_morph_targets + 1);
    GIANT_CHECK(r.add_skinned_mesh(std::move(bad), 2) == k_no_mesh);
    // As many as a mesh may have (a Character Creator face with grafts, soft parts and swells):
    // taken, and a weight for each of them (the last one, index 2047, moving it) accepted.
    geometry::SkinnedClusterMesh many = morphed_balls();
    static_assert(geometry::k_max_morph_targets >= 2048);
    many.morphs.resize(geometry::k_max_morph_targets);
    many.morphs.back() = morphed_balls().morphs[0];
    many.morphs.back().name = "last";
    const geometry::Sphere many_bounds = many.mesh.bounds;
    const MeshId full = r.add_skinned_mesh(std::move(many), 2);
    GIANT_CHECK(full != k_no_mesh && r.morph_targets(full) == geometry::k_max_morph_targets);
    if (full != k_no_mesh) {
        std::vector<float> weights(geometry::k_max_morph_targets, 0.0f);
        weights.back() = 1.0f;
        GIANT_CHECK(r.set_pose(full, std::array<Mat4, 2>{}, many_bounds, weights));
        weights.push_back(0.0f); // (one too many)
        GIANT_CHECK(!r.set_pose(full, std::array<Mat4, 2>{}, many_bounds, weights));
        r.remove_mesh(full);
    }
    // The same vertex in two targets is fine.
    geometry::SkinnedClusterMesh twice = morphed_balls();
    twice.morphs[1].deltas = {twice.morphs[0].deltas.front()};
    twice.morphs.pop_back();
    const MeshId two = r.add_skinned_mesh(std::move(twice), 2);
    GIANT_CHECK(two != k_no_mesh);
    r.remove_mesh(two);

    const MeshId id = r.add_skinned_mesh(morphed_balls(), 2);
    GIANT_CHECK(id != k_no_mesh && r.morph_targets(id) == 3);
    GIANT_CHECK(r.morph_targets(r.builtin(BuiltinMesh::cube)) == 0 && r.morph_targets(k_no_mesh) == 0);
    const MeshId plain = r.add_skinned_mesh(two_balls(), 2);
    GIANT_CHECK(r.morph_targets(plain) == 0);
    const std::array<Mat4, 2> bind{};
    const geometry::Sphere bounds = morphed_balls().mesh.bounds;
    GIANT_CHECK(!r.set_pose(id, bind, bounds, std::array<float, 2>{1.0f, 0.0f})); // a weight short
    GIANT_CHECK(!r.set_pose(plain, bind, bounds, std::array<float, 1>{1.0f})); // it has none
    GIANT_CHECK(!r.set_pose(id, bind, bounds, std::array<float, 3>{std::numeric_limits<float>::quiet_NaN(), 0.0f, 0.0f}));
    GIANT_CHECK(!r.set_pose(id, bind, bounds, std::array<float, 3>{0.0f, -(k_max_morph_weight * 2.0f), 0.0f}));
    GIANT_CHECK(r.set_pose(id, bind, bounds, std::array<float, 3>{0.0f, k_max_morph_weight, 0.0f}));
    GIANT_CHECK(r.set_pose(plain, bind, two_balls().mesh.bounds, {}));

    std::vector<Instance> instances(1);
    instances[0].mesh = id;
    instances[0].position = {0.0, 1.5, -10.0};
    FrameInput frame = measured_frame();
    frame.instances = instances;
    frame.settings.gpu_culling = false;
    RenderStats st = s.draw(frame);
    for (int i = 0; i < 8 && !r.mesh_ready(id); ++i) st = s.draw(frame);
    GIANT_CHECK(r.mesh_ready(id));
    st = s.draw(frame);
    GIANT_CHECK(st.posed == 0);
    // A new weight alone poses it again (so does any set_pose).
    GIANT_CHECK(r.set_pose(id, bind, bounds, std::array<float, 3>{0.25f, -1.0f, 0.0f}));
    st = s.draw(frame);
    GIANT_CHECK(st.posed == 1);
    GIANT_CHECK(r.set_pose(id, bind, bounds));
    st = s.draw(frame);
    GIANT_CHECK(st.posed == 1);
    // Copies have the targets; the original goes, a copy stays drawn and posed.
    const MeshId copy = r.add_skinned_copy(id);
    GIANT_CHECK(copy != k_no_mesh && r.morph_targets(copy) == 3);
    GIANT_CHECK(r.set_pose(copy, bind, bounds, std::array<float, 3>{1.0f, 0.0f, 0.0f}));
    r.remove_mesh(id);
    instances[0].mesh = copy;
    frame.instances = instances;
    for (int i = 0; i < 8 && !r.mesh_ready(copy); ++i) st = s.draw(frame);
    GIANT_CHECK(r.mesh_ready(copy));
    st = s.draw(frame);
    GIANT_CHECK(st.instances == 1);
    r.remove_mesh(copy);
    r.remove_mesh(plain);
}

GIANT_TEST("skin: how far morphs move a vertex, posed, is bounded by their weights and the joints") {
    const std::vector<float> spheres = {0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, -1.0f};
    std::vector<float> identity(24, 0.0f);
    for (usize j = 0; j < 2; ++j) identity[j * 12] = identity[j * 12 + 5] = identity[j * 12 + 10] = 1.0f;
    const std::vector<float> most = {0.2f, 1.0f};
    GIANT_CHECK(morph_reach(identity, spheres, std::vector<float>{0.0f, 0.0f}, most) == 0.0f);
    GIANT_CHECK(morph_reach(identity, spheres, {}, most) == 0.0f);
    // Unturned joints keep a move's length: 0.2 + 0.5.
    const float one = morph_reach(identity, spheres, std::vector<float>{1.0f, -0.5f}, most);
    GIANT_CHECK(one >= 0.7f && one < 0.7f * 1.01f);
    // A turned joint keeps it too, give or take the bound (at most sqrt 2 over).
    std::vector<float> turned = identity;
    const float c = std::cos(0.7f), sn = std::sin(0.7f);
    turned[0] = c;
    turned[1] = -sn;
    turned[4] = sn;
    turned[5] = c;
    const float turn = morph_reach(turned, spheres, std::vector<float>{1.0f, -0.5f}, most);
    GIANT_CHECK(turn >= 0.7f && turn < 0.7f * 1.42f);
    // A joint scaling by 2 doubles it; one moving no vertex counts not.
    std::vector<float> scaled = identity;
    for (const usize i : {usize{0}, usize{5}, usize{10}}) scaled[i] = 2.0f;
    GIANT_CHECK(std::fabs(morph_reach(scaled, spheres, std::vector<float>{1.0f, -0.5f}, most) - 2.0f * one) < 1e-3f);
    std::vector<float> other = identity;
    for (const usize i : {usize{12}, usize{17}, usize{22}}) other[i] = 50.0f;
    GIANT_CHECK(std::fabs(morph_reach(other, spheres, std::vector<float>{1.0f, -0.5f}, most) - one) < 1e-5f);
    // Not finite: huge, never NaN.
    std::vector<float> broken = identity;
    broken[0] = std::numeric_limits<float>::infinity();
    const float huge = morph_reach(broken, spheres, std::vector<float>{1.0f, 0.0f}, most);
    GIANT_CHECK(huge >= 1e30f && std::isfinite(huge));
}

namespace {

// A coarse skinned ball (1 m wide), one joint: its flat facets are long on
// screen up close, so skin relief cuts and rounds them.
geometry::SkinnedClusterMesh coarse_ball() {
    geometry::SkinnedTriangleMesh m;
    m.mesh = geometry::make_sphere(12, 6);
    geometry::SkinWeights w;
    w.weights = {255, 0, 0, 0};
    m.weights.assign(m.mesh.vertices.size(), w);
    return geometry::build_skinned_clusters(m, false);
}

} // namespace

GIANT_TEST("skin: relief's passes run for skin with relief, with GPU culling and the setting on (null device)") {
    NullScene s;
    if (s.renderer == nullptr) return;
    const MeshId id = s.renderer->add_skinned_mesh(coarse_ball(), 1);
    GIANT_CHECK(id != k_no_mesh);
    GIANT_CHECK(s.renderer->set_pose(id, std::array<Mat4, 1>{}, coarse_ball().mesh.bounds));
    std::vector<Instance> instances(1);
    instances[0].mesh = id;
    instances[0].position = {0.0, 0.0, -1.5};
    std::vector<Material> materials(1);
    materials[0].skin_look = 0;
    std::vector<SkinLook> looks(1);
    FrameInput frame = measured_frame();
    frame.instances = instances;
    frame.materials = materials;
    frame.skin_looks = looks;
    const auto passes = [&s] {
        u32 n = 0;
        for (const rhi::GpuTiming& t : s.device->gpu_timings()) n += t.name == std::string("skin relief") ? 1u : 0u;
        return n;
    };
    for (int i = 0; i < 3; ++i) s.draw(frame);
    GIANT_CHECK(passes() >= 1); // (a pass for each raster pass: two with occlusion culling)
    // The setting off, no levels, no look, or CPU culling: none.
    frame.settings.skin_relief = false;
    s.draw(frame);
    GIANT_CHECK(passes() == 0);
    frame.settings.skin_relief = true;
    looks[0].relief_levels = 0;
    s.draw(frame);
    GIANT_CHECK(passes() == 0);
    looks[0].relief_levels = 5;
    materials[0].skin_look = k_no_skin_look;
    s.draw(frame);
    GIANT_CHECK(passes() == 0);
    materials[0].skin_look = 0;
    frame.settings.gpu_culling = false;
    s.draw(frame);
    GIANT_CHECK(passes() == 0);
    frame.settings.gpu_culling = true;
    s.draw(frame);
    GIANT_CHECK(passes() >= 1);
    GIANT_CHECK(!s.device->device_lost());
}

GIANT_TEST("skin: people get a draw of their own only with one of them in the view (null device)") {
    NullScene s;
    if (s.renderer == nullptr) return;
    std::vector<Instance> instances(2);
    for (Instance& i : instances) i.mesh = s.renderer->builtin(BuiltinMesh::cube);
    instances[0].position = {0.0, 0.0, -4.0};
    instances[1].position = {1.5, 0.0, -4.0};
    instances[1].material = 1;
    std::vector<Material> materials(2);
    const std::vector<SkinLook> skins(1);
    const std::vector<EyeLook> eyes(1);
    const std::vector<HairCardLook> hairs(1);
    FrameInput frame = measured_frame();
    frame.instances = instances;
    frame.materials = materials;
    const auto people = [&] {
        for (int i = 0; i < 2; ++i) s.draw(frame);
        return s.renderer->last_stats().people_pass;
    };
    GIANT_CHECK(!people());
    materials[1].skin_look = 0;
    GIANT_CHECK(!people()); // (no such look: a plain thing)
    const auto box = [&] { return s.renderer->last_stats().people_pixels; };
    GIANT_CHECK(box() == 0);
    frame.skin_looks = skins;
    frame.eye_looks = eyes;
    frame.hair_card_looks = hairs;
    GIANT_CHECK(people());
    const u32 with = s.renderer->last_stats().draws;
    instances[1].position = {1.5, 0.0, 40.0}; // behind
    GIANT_CHECK(!people());
    instances[1].position = {0.0, 0.0, -400.0}; // far ahead: a square or a few, not the screen
    GIANT_CHECK(people() && box() > 0 && box() <= 4u * 16u * 16u);
    instances[1].position = {0.0, 0.0, -0.5}; // round the eye
    GIANT_CHECK(people() && box() == 320u * 180u && s.renderer->last_stats().draws < with);
    instances[1].position = {1.5, 0.0, -4.0};
    materials[1].skin_look = k_no_skin_look;
    GIANT_CHECK(!people() && s.renderer->last_stats().draws < with);
    materials[1].eye_look = 0;
    GIANT_CHECK(people());
    materials[1].eye_look = k_no_eye_look;
    materials[1].hair_card_look = 0;
    GIANT_CHECK(people());
    // (A mesh without a pose, high over where it stands: in a wind it moves by that height, far past its bounds.)
    instances[1].position = {0.0, -2.0, -20.0};
    GIANT_CHECK(people());
    const u32 still = box();
    frame.wind.velocity = {12.0f, 0.0f, 0.0f};
    materials[1].sway = 4.0f;
    GIANT_CHECK(people() && box() > still);
    materials[1].sway = 0.0f;
    GIANT_CHECK(people() && box() == still);
    frame.wind = {};
    for (const DebugView view : {DebugView::lighting, DebugView::shadow_filter, DebugView::diffuse_light}) {
        frame.settings.debug_view = view;
        GIANT_CHECK(people());
    }
    // Plants the GPU grows, one kind of them with such a material: anywhere, so all of the screen.
    frame.settings.debug_view = DebugView::lit;
    instances[1].position = {1.5, 0.0, 40.0};
    GIANT_CHECK(!people());
    s.renderer->set_foliage_ground_grid(64.0, 2);
    GIANT_CHECK(s.renderer->set_foliage_heights(0, 0, std::vector<float>(4, 0.0f)));
    std::vector<FoliageKind> kinds(1);
    kinds[0].mesh = s.renderer->builtin(BuiltinMesh::plane);
    frame.foliage = kinds;
    GIANT_CHECK(!people());
    kinds[0].material = 1;
    GIANT_CHECK(people() && box() == 320u * 180u);
    GIANT_CHECK(!s.device->device_lost());
}

GIANT_TEST("skin: a screen box holds every point of the spheres put in it") {
    GIANT_CHECK(ScreenBox{}.empty() && ScreenBox{}.pixels(320, 180) == (std::array<u32, 4>{}));
    GIANT_CHECK(ScreenBox::all().whole() && ScreenBox::all().pixels(320, 180) == (std::array<u32, 4>{0, 0, 320, 180}));
    constexpr float k_x = 0.9f, k_y = 1.6f; // the projection's scales
    u32 state = 7;
    const auto random = [&state](float from, float to) {
        state = state * 1664525u + 1013904223u;
        return from + (to - from) * static_cast<float>(state >> 8) / 16777216.0f;
    };
    u32 small = 0;
    for (int i = 0; i < 400; ++i) {
        const Vec3 c{random(-30.0f, 30.0f), random(-20.0f, 20.0f), random(-60.0f, 2.0f)};
        const float r = random(0.01f, 6.0f);
        ScreenBox box;
        box.add(c, r, k_x, k_y, 0.1f);
        const auto p = box.pixels(3840, 2160);
        small += p[2] - p[0] < 1000 ? 1u : 0u;
        for (int k = 0; k < 40; ++k) {
            const Vec3 way = normalize_or_zero(Vec3{random(-1.0f, 1.0f), random(-1.0f, 1.0f), random(-1.0f, 1.0f)});
            const Vec3 at = c + way * r;
            if (!(at.z < -0.1f)) continue;
            const float x = (k_x * at.x / -at.z * 0.5f + 0.5f) * 3840.0f;
            const float y = (0.5f - k_y * at.y / -at.z * 0.5f) * 2160.0f;
            if (x < 0.0f || y < 0.0f || x >= 3840.0f || y >= 2160.0f) continue;
            GIANT_CHECK(x >= static_cast<float>(p[0]) && x < static_cast<float>(p[2]) && y >= static_cast<float>(p[1]) &&
                        y < static_cast<float>(p[3]));
        }
    }
    GIANT_CHECK(small > 100);
}

GIANT_TEST("skin: the screen's squares, marked and not, hold every pixel once between them") {
    u32 state = 11;
    const auto random = [&state](u32 under) {
        state = state * 1664525u + 1013904223u;
        return (state >> 8) % under;
    };
    for (const auto& [width, height] : {std::pair{3840u, 2160u}, std::pair{1920u, 1080u}, std::pair{321u, 183u}, std::pair{180u, 1000u}, std::pair{1u, 1u}, std::pair{7680u, 4320u}}) {
        std::vector<ScreenCells::Rect> some, others;
        const u32 size = ((std::max(width, height) + 31) / 32 + 7) / 8 * 8;
        const ScreenCells none(width, height);
        none.rects(true, some);
        none.rects(false, others);
        GIANT_CHECK(!none.any() && !none.all() && some.empty());
        GIANT_CHECK(others.size() == 1 && others[0] == (ScreenCells::Rect{0, 0, width, height}));
        ScreenCells full(width, height);
        full.mark_all();
        full.rects(true, some);
        full.rects(false, others);
        GIANT_CHECK(full.any() && full.all() && others.empty() && some.size() == 1 && some[0] == (ScreenCells::Rect{0, 0, width, height}));
        for (int round = 0; round < 12; ++round) {
            ScreenCells cells(width, height);
            std::vector<std::array<u32, 4>> boxes;
            for (u32 k = 0; k < 1 + random(4); ++k) {
                const auto at = [&](u32 v) { return static_cast<float>(v) / 1000.0f * 2.0f - 1.0f; };
                ScreenBox box;
                const u32 x = random(1000), y = random(1000);
                box.x0 = at(x);
                box.y0 = at(y);
                box.x1 = at(x + 1 + random(1000 - x));
                box.y1 = at(y + 1 + random(1000 - y));
                cells.mark(box);
                boxes.push_back(box.pixels(width, height));
            }
            cells.rects(true, some);
            cells.rects(false, others);
            // (Every 7th pixel both ways: whose it is, and that it is someone's once.)
            for (u32 y = 0; y < height; y += 7) {
                for (u32 x = 0; x < width; x += 7) {
                    const auto in = [&](const std::array<u32, 4>& r) { return x >= r[0] && y >= r[1] && x < r[0] + r[2] && y < r[1] + r[3]; };
                    const auto mine = std::count_if(some.begin(), some.end(), in);
                    GIANT_CHECK(mine + std::count_if(others.begin(), others.end(), in) == 1);
                    bool boxed = false; // this square meets one
                    for (const auto& b : boxes) {
                        GIANT_CHECK(mine == 1 || !(x >= b[0] && y >= b[1] && x < b[2] && y < b[3]));
                        boxed = boxed || (x / size < (b[2] + size - 1) / size && y / size < (b[3] + size - 1) / size && x / size >= b[0] / size && y / size >= b[1] / size);
                    }
                    GIANT_CHECK(boxed == (mine == 1));
                }
            }
            for (const auto* rects : {&some, &others}) {
                for (const ScreenCells::Rect& r : *rects) {
                    GIANT_CHECK(r[0] % 8 == 0 && r[1] % 8 == 0 && r[2] > 0 && r[3] > 0 && r[0] + r[2] <= width && r[1] + r[3] <= height);
                    GIANT_CHECK((r[2] % 8 == 0 || r[0] + r[2] == width) && (r[3] % 8 == 0 || r[1] + r[3] == height));
                }
            }
        }
    }
}

GIANT_TEST("skin: d3d12 relief rounds a coarse skinned ball up close, with no holes") {
    rhi::DeviceDesc desc;
    desc.backend = rhi::Backend::d3d12;
    desc.software_adapter = true;
    desc.debug_layer = true;
    auto device = rhi::create_device(desc);
    if (device == nullptr) {
        return; // not on Windows
    }
    auto renderer = Renderer::create(*device);
    GIANT_CHECK(renderer != nullptr);
    if (renderer == nullptr) {
        return;
    }
    constexpr u32 k_w = 96, k_h = 64;
    rhi::TextureDesc target_desc;
    target_desc.width = k_w;
    target_desc.height = k_h;
    target_desc.format = rhi::Format::rgba8_srgb;
    target_desc.usage = rhi::TextureUsage::render_target;
    const rhi::TextureHandle target = device->create_texture(target_desc);
    const auto render = [&](FrameInput& frame, int frames) {
        for (int i = 0; i < frames; ++i) {
            rhi::CommandList* cmd = device->begin_frame(nullptr);
            GIANT_CHECK(cmd != nullptr);
            if (cmd != nullptr) {
                renderer->render(*cmd, target, frame);
                device->end_frame();
            }
        }
        device->wait_idle();
        return device->read_texture(target);
    };
    const auto green = [&](const std::vector<u8>& p, u32 x, u32 y) {
        const usize i = (static_cast<usize>(y) * k_w + x) * 4;
        return p.size() == k_w * k_h * 4 && p[i + 1] > 100 && p[i + 2] < 60;
    };
    const MeshId id = renderer->add_skinned_mesh(coarse_ball(), 1);
    GIANT_CHECK(id != k_no_mesh);
    GIANT_CHECK(renderer->set_pose(id, std::array<Mat4, 1>{}, coarse_ball().mesh.bounds));
    const DVec3 origin{-30'000.0, 50.0, 90'000.0};
    std::vector<Instance> instances(1);
    instances[0].mesh = id;
    instances[0].position = origin;
    std::vector<Material> materials(1);
    materials[0].base_color = {0.0f, 0.0f, 0.0f};
    materials[0].emissive = {0.0f, 0.8f, 0.0f};
    materials[0].skin_look = 0;
    std::vector<SkinLook> looks(1);
    FrameInput frame = measured_frame();
    frame.settings.auto_exposure = false;
    frame.settings.bloom = false;
    frame.settings.shadows = false;
    frame.settings.gi = false;
    frame.settings.antialiasing = false;
    frame.settings.multisampling = false;
    frame.settings.subsurface_scattering = false;
    frame.view.position = origin + DVec3{0.0, 0.0, 1.1};
    frame.view.vertical_fov_degrees = 60.0f;
    frame.instances = instances;
    frame.materials = materials;
    frame.skin_looks = looks;
    frame.lighting.background = {0.0f, 0.0f, 1.0f};
    const auto covered = [&](const std::vector<u8>& p) {
        u32 n = 0;
        for (u32 y = 0; y < k_h; ++y) {
            for (u32 x = 0; x < k_w; ++x) n += green(p, x, y) ? 1u : 0u;
        }
        return n;
    };
    // No hole within the ball's middle (every pixel within 0.35 of its radius on screen).
    const auto whole = [&](const std::vector<u8>& p) {
        for (u32 y = 0; y < k_h; ++y) {
            for (u32 x = 0; x < k_w; ++x) {
                const float dx = static_cast<float>(x) + 0.5f - k_w * 0.5f;
                const float dy = static_cast<float>(y) + 0.5f - k_h * 0.5f;
                if (dx * dx + dy * dy < 14.0f * 14.0f && !green(p, x, y)) return false;
            }
        }
        return true;
    };
    for (const bool mesh_shaders : {false, true}) {
        frame.settings.mesh_shaders = mesh_shaders;
        frame.settings.skin_relief = false;
        const auto plain = render(frame, 6);
        frame.settings.skin_relief = true;
        const auto relief = render(frame, 6);
        const RenderStats stats = renderer->last_stats();
        GIANT_CHECK(stats.relief_clusters > 0 && stats.relief_triangles > 0 && stats.relief_plain == 0);
        GIANT_CHECK(stats.relief_step == 0);
        GIANT_CHECK(whole(plain) && whole(relief));
        // Rounded toward the sphere its corners lie on: wider than the flat facets.
        GIANT_CHECK(covered(relief) > covered(plain));
        GIANT_CHECK(!green(relief, 1, 1));
    }
    GIANT_CHECK(!device->device_lost());
    GIANT_CHECK(device->validation_errors() == 0);
    device->destroy(target);
}

GIANT_TEST("skin: wetness: refused when unsound, marks made only for what is in water, and gone when forgotten") {
    rhi::DeviceDesc desc;
    desc.backend = rhi::Backend::null;
    auto device = rhi::create_device(desc);
    auto renderer = Renderer::create(*device);
    geometry::SkinnedTriangleMesh card;
    for (u32 i = 0; i < 4; ++i) {
        geometry::Vertex v;
        v.position = {(i & 1u) != 0 ? 0.5f : -0.5f, (i & 2u) != 0 ? 1.0f : 0.0f, 0.0f};
        v.normal = {0.0f, 0.0f, 1.0f};
        card.mesh.vertices.push_back(v);
        geometry::SkinWeights w{};
        w.weights[0] = 255;
        card.weights.push_back(w);
    }
    card.mesh.indices = {0, 1, 2, 2, 1, 3};
    const MeshId a = renderer->add_skinned_mesh(geometry::build_skinned_clusters(card), 1);
    GIANT_CHECK(a != k_no_mesh && renderer->soak_vertices(a) >= 4);
    const MeshId b = renderer->add_skinned_copy(a);
    GIANT_CHECK(b != k_no_mesh && renderer->soak_vertices(b) == renderer->soak_vertices(a));
    WaterOver water;
    water.heights[0] = 0.5f;
    Wetness wet;
    GIANT_CHECK(!renderer->soak(k_no_mesh, water) && !renderer->set_wetness(k_no_mesh, wet) && renderer->soak_vertices(k_no_mesh) == 0);
    WaterOver bad = water;
    bad.across = 0;
    GIANT_CHECK(!renderer->soak(a, bad));
    bad.across = WaterOver::k_most_across + 1;
    GIANT_CHECK(!renderer->soak(a, bad));
    bad = water;
    bad.heights[0] = std::numeric_limits<float>::quiet_NaN();
    GIANT_CHECK(!renderer->soak(a, bad));
    bad = water;
    bad.cell = 0.0f;
    GIANT_CHECK(!renderer->soak(a, bad));
    wet.rain = std::numeric_limits<float>::infinity();
    GIANT_CHECK(!renderer->set_wetness(a, wet));
    rhi::TextureDesc t;
    t.width = 64;
    t.height = 64;
    t.format = rhi::Format::rgba8_srgb;
    t.usage = rhi::TextureUsage::render_target;
    const rhi::TextureHandle target = device->create_texture(t);
    std::vector<Instance> instances(2);
    instances[0].mesh = a;
    instances[1].mesh = b;
    instances[1].position.x = 2.0;
    const std::vector<Material> materials(1);
    FrameInput frame;
    frame.view.position = {0.0, 0.5, 3.0};
    frame.instances = instances;
    frame.materials = materials;
    const auto draw = [&] {
        rhi::CommandList* cmd = device->begin_frame(nullptr);
        renderer->render(*cmd, target, frame);
        device->end_frame();
    };
    GIANT_CHECK(renderer->set_wetness(a, Wetness{}) && renderer->set_wetness(b, Wetness{}));
    draw();
    GIANT_CHECK(renderer->soaks() == 0 && !renderer->soaked(a) && !renderer->soaked(b));
    GIANT_CHECK(renderer->soak(a, water));
    draw();
    GIANT_CHECK(renderer->soaks() == 1 && renderer->soaked(a) && !renderer->soaked(b));
    draw();
    GIANT_CHECK(renderer->soaks() == 0 && renderer->soaked(a));
    GIANT_CHECK(renderer->own_wetness(a) && renderer->soak_size(a) > 0.5f && renderer->soak_size(k_no_mesh) == 0.0f);
    renderer->forget_wetness(a);
    draw();
    GIANT_CHECK(!renderer->soaked(a) && !renderer->own_wetness(a));
    // Its marks go once all of it is dry (not before), for memory and the clock's turn.
    GIANT_CHECK(renderer->soak(a, water));
    draw();
    renderer->set_wet_clock(300.0);
    draw();
    GIANT_CHECK(renderer->soaked(a));
    renderer->set_wet_clock(400.0);
    draw();
    GIANT_CHECK(!renderer->soaked(a));
    GIANT_CHECK(renderer->soak(a, water));
    renderer->remove_mesh(a); // (with water waiting)
    draw();
    GIANT_CHECK(renderer->soaks() == 0);
}

GIANT_TEST("skin: d3d12 what water touched is wet to its line, which goes with the body, and dries") {
    rhi::DeviceDesc desc;
    desc.backend = rhi::Backend::d3d12;
    desc.software_adapter = true;
    desc.debug_layer = true;
    auto device = rhi::create_device(desc);
    if (device == nullptr) return; // not on Windows
    auto renderer = Renderer::create(*device);
    GIANT_CHECK(renderer != nullptr);
    if (renderer == nullptr) return;
    constexpr u32 k_w = 64, k_h = 64;
    rhi::TextureDesc target_desc;
    target_desc.width = k_w;
    target_desc.height = k_h;
    target_desc.format = rhi::Format::rgba8_srgb;
    target_desc.usage = rhi::TextureUsage::render_target;
    const rhi::TextureHandle target = device->create_texture(target_desc);
    // A sheet of cloth 1 m across and 2 m high, facing +Z, a corner each 10 cm.
    geometry::SkinnedTriangleMesh sheet;
    for (u32 y = 0; y <= 20; ++y) {
        for (u32 x = 0; x <= 10; ++x) {
            geometry::Vertex v;
            v.position = {static_cast<float>(x) * 0.1f - 0.5f, static_cast<float>(y) * 0.1f, 0.0f};
            v.normal = {0.0f, 0.0f, 1.0f};
            v.uv = {static_cast<float>(x) * 0.1f, static_cast<float>(y) * 0.05f};
            sheet.mesh.vertices.push_back(v);
            geometry::SkinWeights w{};
            w.weights[0] = 255;
            sheet.weights.push_back(w);
        }
    }
    for (u32 y = 0; y < 20; ++y) {
        for (u32 x = 0; x < 10; ++x) {
            const u32 i = y * 11 + x;
            for (const u32 k : {i, i + 1, i + 11, i + 11, i + 1, i + 12}) sheet.mesh.indices.push_back(k);
        }
    }
    const MeshId id = renderer->add_skinned_mesh(geometry::build_skinned_clusters(sheet), 1);
    GIANT_CHECK(id != k_no_mesh);
    const auto pose = [&](float up) {
        Mat4 m;
        m.at(1, 3) = up;
        return renderer->set_pose(id, std::array<Mat4, 1>{m}, geometry::Sphere{{0.0f, 1.0f + up, 0.0f}, 1.2f});
    };
    GIANT_CHECK(pose(0.0f));
    std::vector<Instance> instances(1);
    instances[0].mesh = id;
    instances[0].position = DVec3{300.0, 0.0, 0.0};
    std::vector<Material> materials(1);
    materials[0].base_color = {0.5f, 0.5f, 0.5f};
    materials[0].roughness = 0.9f;
    FrameInput frame = measured_frame();
    frame.settings.auto_exposure = false;
    frame.settings.bloom = false;
    frame.settings.shadows = false;
    frame.settings.gi = false;
    frame.settings.physical_sky = false;
    frame.settings.reflections = false;
    frame.settings.screen_space_reflections = false;
    frame.settings.antialiasing = false;
    frame.settings.ambient_occlusion = false;
    frame.settings.contact_shadows = false;
    frame.view.position = {300.0, 1.0, 2.4};
    frame.view.vertical_fov_degrees = 50.0f;
    frame.lighting.background = {0.0f, 0.0f, 0.0f};
    frame.lighting.sun_direction = {0.0f, 0.8f, 0.6f};
    frame.lighting.sun_light = {3.0f, 3.0f, 3.0f};
    frame.lighting.sky_light = {0.0f, 0.0f, 0.0f};
    frame.lighting.ground_light = {0.0f, 0.0f, 0.0f};
    frame.instances = instances;
    frame.materials = materials;
    double clock = 0.0;
    // The mean green of a row, metres up (the view spans 2.24 m).
    std::vector<u8> image;
    const auto at = [&](double metres) {
        const usize row = static_cast<usize>(std::clamp(32.0 - (metres - 1.0) * 64.0 / 2.238, 0.0, 63.0));
        int sum = 0;
        for (usize x = 26; x < 38; ++x) sum += image.size() > (row * k_w + x) * 4 + 1 ? image[(row * k_w + x) * 4 + 1] : 0;
        return sum / 12;
    };
    const auto draw = [&](const char* what) {
        renderer->set_wet_clock(clock);
        for (int i = 0; i < 4; ++i) {
            rhi::CommandList* cmd = device->begin_frame(nullptr);
            GIANT_CHECK(cmd != nullptr);
            if (cmd == nullptr) return;
            renderer->render(*cmd, target, frame);
            device->end_frame();
        }
        device->wait_idle();
        image = device->read_texture(target);
        std::printf("    %s: at 0.3 m %d, 0.7 %d, 1.3 %d, 1.7 %d\n", what, at(0.3), at(0.7), at(1.3), at(1.7));
    };
    Wetness wet;
    GIANT_CHECK(renderer->set_wetness(id, wet));
    draw("dry");
    const int dry = at(0.3);
    GIANT_CHECK(dry > 60 && std::abs(at(1.7) - dry) <= 12);
    // In water to 1 m.
    WaterOver water;
    water.heights[0] = 1.0f;
    GIANT_CHECK(renderer->soak(id, water));
    draw("in to 1 m");
    GIANT_CHECK(at(0.3) < dry - 12 && at(0.7) < dry - 12 && std::abs(at(1.3) - dry) <= 12 && std::abs(at(1.7) - dry) <= 12);
    // Raised half a metre out of it: the line goes up with it, and the water's lower one leaves it.
    GIANT_CHECK(pose(0.5f));
    water.heights[0] = 0.6f;
    GIANT_CHECK(renderer->soak(id, water));
    draw("raised 0.5 m");
    GIANT_CHECK(at(1.3) < dry - 12 && std::abs(at(1.8) - dry) <= 14);
    const int soaked = at(1.0);
    // Laid again as it was four minutes ago, this soon after the clock began (a loaded save): mostly dry.
    renderer->forget_wetness(id);
    GIANT_CHECK(renderer->set_wetness(id, wet));
    water.heights[0] = 1.5f;
    water.ago = 200.0f;
    GIANT_CHECK(renderer->soak(id, water));
    draw("wet since 200 s ago");
    GIANT_CHECK(at(1.0) > soaked + 5 && at(1.0) < dry - 3);
    // Dry again, long after.
    clock += 200.0;
    draw("200 s on");
    GIANT_CHECK(std::abs(at(1.3) - dry) <= 12);
    // Rain all over.
    wet.rain = 1.0f;
    GIANT_CHECK(renderer->set_wetness(id, wet));
    draw("rained on");
    GIANT_CHECK(at(1.3) < dry - 12 && at(1.8) < dry - 12);
    GIANT_CHECK(device->validation_errors() == 0);
}

GIANT_TEST("skin: d3d12 skin, cloth and hair that were wet go back to what they were once dry") {
    rhi::DeviceDesc desc;
    desc.backend = rhi::Backend::d3d12;
    desc.software_adapter = true;
    desc.debug_layer = true;
    auto device = rhi::create_device(desc);
    if (device == nullptr) return; // not on Windows
    auto renderer = Renderer::create(*device);
    GIANT_CHECK(renderer != nullptr);
    if (renderer == nullptr) return;
    constexpr u32 k_w = 64, k_h = 64;
    rhi::TextureDesc target_desc;
    target_desc.width = k_w;
    target_desc.height = k_h;
    target_desc.format = rhi::Format::rgba8_srgb;
    target_desc.usage = rhi::TextureUsage::render_target;
    const rhi::TextureHandle target = device->create_texture(target_desc);
    // A sheet of cloth 1 m across and 2 m high, facing +Z, a corner each 10 cm.
    geometry::SkinnedTriangleMesh sheet;
    for (u32 y = 0; y <= 20; ++y) {
        for (u32 x = 0; x <= 10; ++x) {
            geometry::Vertex v;
            v.position = {static_cast<float>(x) * 0.1f - 0.5f, static_cast<float>(y) * 0.1f, 0.0f};
            v.normal = {0.0f, 0.0f, 1.0f};
            v.uv = {static_cast<float>(x) * 0.1f, static_cast<float>(y) * 0.05f};
            sheet.mesh.vertices.push_back(v);
            geometry::SkinWeights w{};
            w.weights[0] = 255;
            sheet.weights.push_back(w);
        }
    }
    for (u32 y = 0; y < 20; ++y) {
        for (u32 x = 0; x < 10; ++x) {
            const u32 i = y * 11 + x;
            for (const u32 k : {i, i + 1, i + 11, i + 11, i + 1, i + 12}) sheet.mesh.indices.push_back(k);
        }
    }
    const MeshId id = renderer->add_skinned_mesh(geometry::build_skinned_clusters(sheet), 1);
    GIANT_CHECK(id != k_no_mesh);
    GIANT_CHECK(renderer->set_pose(id, std::array<Mat4, 1>{Mat4{}}, geometry::Sphere{{0.0f, 1.0f, 0.0f}, 1.2f}));
    std::vector<Instance> instances(1);
    instances[0].mesh = id;
    instances[0].position = DVec3{300.0, 0.0, 0.0};
    std::vector<Material> materials(1);
    materials[0].base_color = {0.5f, 0.5f, 0.5f};
    materials[0].roughness = 0.9f;
    FrameInput frame = measured_frame();
    frame.settings.auto_exposure = false;
    frame.settings.bloom = false;
    frame.settings.shadows = false;
    frame.settings.gi = false;
    frame.settings.physical_sky = false;
    frame.settings.reflections = false;
    frame.settings.screen_space_reflections = false;
    frame.settings.antialiasing = false;
    frame.settings.ambient_occlusion = false;
    frame.settings.contact_shadows = false;
    frame.view.position = {300.0, 1.0, 2.4};
    frame.view.vertical_fov_degrees = 50.0f;
    frame.lighting.background = {0.0f, 0.0f, 0.0f};
    frame.lighting.sun_direction = {0.0f, 0.8f, 0.6f};
    frame.lighting.sun_light = {3.0f, 3.0f, 3.0f};
    frame.lighting.sky_light = {0.0f, 0.0f, 0.0f};
    frame.lighting.ground_light = {0.0f, 0.0f, 0.0f};
    frame.instances = instances;
    frame.materials = materials;
    const std::vector<SkinLook> skins(1);
    const std::vector<HairCardLook> hairs(1);
    frame.skin_looks = skins;
    frame.hair_card_looks = hairs;
    frame.settings.subsurface_scattering = false;
    frame.settings.skin_relief = false;
    double clock = 0.0;
    // The mean green of the sheet's middle: lit from above (how dark it is) and from behind the eye
    // (the sun's highlight in it: how it shines).
    struct Seen {
        int aside = 0, shine = 0;
    };
    const auto look = [&](const char* what, const char* when) {
        renderer->set_wet_clock(clock);
        Seen seen;
        for (const bool shine : {false, true}) {
            frame.lighting.sun_direction = shine ? Vec3{0.0f, 0.0f, 1.0f} : Vec3{0.0f, 0.8f, 0.6f};
            frame.lighting.sun_light = shine ? Vec3{1.5f, 1.5f, 1.5f} : Vec3{3.0f, 3.0f, 3.0f};
            for (int i = 0; i < 4; ++i) {
                rhi::CommandList* cmd = device->begin_frame(nullptr);
                GIANT_CHECK(cmd != nullptr);
                if (cmd == nullptr) return seen;
                renderer->render(*cmd, target, frame);
                device->end_frame();
            }
            device->wait_idle();
            const std::vector<u8> image = device->read_texture(target);
            GIANT_CHECK(image.size() >= k_w * k_h * 4);
            if (image.size() < k_w * k_h * 4) return seen;
            int sum = 0;
            for (usize y = 28; y < 36; ++y) {
                for (usize x = 28; x < 36; ++x) sum += image[(y * k_w + x) * 4 + 1];
            }
            (shine ? seen.shine : seen.aside) = sum / 64;
        }
        std::printf("    %s, %s: lit from above %d, highlight %d\n", what, when, seen.aside, seen.shine);
        return seen;
    };
    const auto same = [](const Seen& a, const Seen& b) { return std::abs(a.aside - b.aside) <= 2 && std::abs(a.shine - b.shine) <= 2; };
    Wetness wet;
    wet.dry_seconds = 20.0f;
    WaterOver water;
    water.heights[0] = 2.5f; // (all of it)
    for (const char* what : {"skin", "cloth", "hair"}) {
        const bool skin = what[0] == 's', hair = what[0] == 'h';
        materials[0].roughness = skin ? 0.5f : 0.9f;
        materials[0].skin_look = skin ? 0u : k_no_skin_look;
        materials[0].hair_card_look = hair ? 0u : k_no_hair_card_look;
        renderer->forget_wetness(id);
        GIANT_CHECK(renderer->set_wetness(id, wet));
        const Seen dry = look(what, "dry");
        GIANT_CHECK(dry.aside > 5 && dry.shine > 5);
        // In it for eight seconds: it dries from when it left.
        GIANT_CHECK(renderer->soak(id, water));
        look(what, "in the water");
        clock += 8.0;
        GIANT_CHECK(renderer->soak(id, water));
        const Seen soaked = look(what, "soaked");
        if (skin) GIANT_CHECK(soaked.shine > dry.shine + 15);
        else GIANT_CHECK(soaked.aside < dry.aside - 8);
        clock += 12.0;
        const Seen drying = look(what, "12 s on");
        GIANT_CHECK(!same(drying, dry));
        // Bare skin within 1.3 times the drying time, cloth and hair within four.
        clock += 28.0;
        const Seen later = look(what, "40 s on");
        if (skin) GIANT_CHECK(same(later, dry));
        clock += 39.0;
        GIANT_CHECK(same(look(what, "79 s on"), dry));
        GIANT_CHECK(renderer->soaked(id)); // (its marks are still there: it is the shading that dried)
        clock += 21.0;
        GIANT_CHECK(same(look(what, "100 s on"), dry));
        // Rained on, then out of the rain.
        wet.rain = 1.0f;
        GIANT_CHECK(renderer->set_wetness(id, wet));
        GIANT_CHECK(!same(look(what, "in the rain"), dry));
        wet.rain_since = 79.0f;
        GIANT_CHECK(renderer->set_wetness(id, wet));
        GIANT_CHECK(same(look(what, "79 s after the rain"), dry));
        wet.rain = wet.rain_since = 0.0f;
    }
    GIANT_CHECK(device->validation_errors() == 0);
}
