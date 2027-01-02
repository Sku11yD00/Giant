// Water's surfaces (water plan W2a): packing what the caller gives (bad
// triangles dropped, looks kept in range, the caps), the waves (the same
// at a place whatever the camera, moving with time), the pass on the null
// device, and on the software adapter: shallow water shows its bed, deep
// water its own colour, and seen flat it mirrors the sky. Under water (W3):
// the camera's water dims the view where the near plane is under it,
// the surface from below shows Snell's window, waves gather caustics.
#include "measured_frame.h"

#include "giant/render/renderer.h"

#include "giant_test.h"
#include "foam_pictures.h"
#include "sea_ice.h"
#include "water.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <bit>
#include <cmath>
#include <cstdlib>
#include <cstdio>
#include <limits>
#include <thread>
#include <utility>
#include <vector>

using namespace giant;
using namespace giant::render;

namespace {

// A square of water `half` metres each way round (x, z) at `level`.
void square(std::vector<WaterVertex>& v, std::vector<u32>& idx, DVec3 centre, double half, u32 look = 0) {
    const u32 base = static_cast<u32>(v.size());
    for (const auto& [dx, dz] : {std::pair{-half, -half}, std::pair{half, -half}, std::pair{half, half}, std::pair{-half, half}}) {
        WaterVertex w;
        w.position = centre + DVec3{dx, 0.0, dz};
        w.look = look;
        v.push_back(w);
    }
    idx.insert(idx.end(), {base, base + 2, base + 1, base, base + 3, base + 2});
}

// The waves' height at world (x, z), from a set made for `camera`.
double height(const std::array<gpu::WaterWave, k_water_waves>& waves, const DVec3& camera, double x, double z) {
    double h = 0.0;
    for (const gpu::WaterWave& w : waves) {
        const double rx = x - camera.x, rz = z - camera.z;
        h += w.steepness / w.k * std::sin(w.k * (w.dir_x * rx + w.dir_z * rz) + w.phase);
    }
    return h;
}

} // namespace

GIANT_TEST("water render: packed camera-relative; bad triangles dropped, looks kept in range, past the caps left out") {
    std::vector<WaterVertex> v;
    std::vector<u32> idx;
    const DVec3 camera{1000.0, 5.0, -2000.0};
    square(v, idx, {1000.0, 0.0, -2010.0}, 5.0, 1);
    std::vector<WaterLook> looks(2);
    looks[1].color = {2.0f, -1.0f, std::nanf("")}; // out of range, and bad
    looks[1].absorption = {20.0f, 0.5f, 0.1f};
    looks[1].waves = 9.0f;
    WaterBatch b = pack_water(v, idx, looks, camera);
    GIANT_CHECK(b.vertices.size() == 4 && b.indices.size() == 6 && b.dropped == 0 && !b.overflow);
    GIANT_CHECK(b.looks.size() == 3); // the two, and the default last
    GIANT_CHECK(std::fabs(b.vertices[0].position[0] - -5.0f) < 1e-4f && std::fabs(b.vertices[0].position[1] - -5.0f) < 1e-4f);
    GIANT_CHECK(std::fabs(b.vertices[0].position[2] - -15.0f) < 1e-4f && b.vertices[0].look == 1);
    const WaterLook d;
    GIANT_CHECK(b.looks[1].color[0] == 1.0f && b.looks[1].color[1] == 0.0f && b.looks[1].color[2] == d.color.z);
    GIANT_CHECK(b.looks[1].absorption[0] == 10.0f && b.looks[1].waves == 4.0f);
    // A look past those given: the default; an index past the vertices, or a
    // bad vertex: its triangle dropped (the others kept).
    v[0].look = 7;
    idx.insert(idx.end(), {0, 1, 99});
    b = pack_water(v, idx, looks, camera);
    GIANT_CHECK(b.vertices[0].look == 2 && b.indices.size() == 6 && b.dropped == 1);
    v[3].position.y = std::numeric_limits<double>::quiet_NaN();
    b = pack_water(v, idx, looks, camera);
    GIANT_CHECK(b.indices.size() == 3 && b.dropped == 2); // (the second triangle used vertex 3)
    // An incomplete last triangle is no triangle.
    v[3].position.y = 0.0;
    idx.push_back(1);
    b = pack_water(v, idx, looks, camera);
    GIANT_CHECK(b.indices.size() == 6 && b.dropped == 1);
    // Past the vertex cap: those left out, and their triangles, are overflow (not dropped).
    std::vector<WaterVertex> many(k_max_water_vertices + 3);
    std::vector<u32> tri{0, 1, 2, k_max_water_vertices, k_max_water_vertices + 1, k_max_water_vertices + 2};
    b = pack_water(many, tri, {}, {});
    GIANT_CHECK(b.overflow && b.dropped == 0 && b.indices.size() == 3 && b.vertices.size() == k_max_water_vertices);
    GIANT_CHECK(b.looks.size() == 1);
    // Past the triangle cap.
    std::vector<u32> lots(static_cast<usize>(k_max_water_triangles + 1) * 3, 0);
    b = pack_water(many, lots, {}, {});
    GIANT_CHECK(b.overflow && b.indices.size() == static_cast<usize>(k_max_water_triangles) * 3);
}

GIANT_TEST("water render: waves are the same at a place whatever the camera, move with time, and grow with the wind") {
    const Vec3 breeze{4.0f, 0.0f, 3.0f}; // 5 m/s
    const DVec3 near{10.0, 2.0, 20.0};
    const auto a = water_waves(breeze, 100.0, near);
    // The same point's height from two cameras a few hundred metres apart,
    // near the origin and far out (the phase holds the camera's place).
    for (const DVec3 base : {near, DVec3{1'000'000.0, 2.0, -3'000'000.0}}) {
        const DVec3 other = base + DVec3{310.0, 0.0, -170.0};
        const auto wa = water_waves(breeze, 100.0, base);
        const auto wb = water_waves(breeze, 100.0, other);
        for (const auto& [x, z] : {std::pair{12.0, 25.0}, std::pair{150.0, -90.0}}) {
            const double ha = height(wa, base, base.x + x, base.z + z);
            const double hb = height(wb, other, base.x + x, base.z + z);
            GIANT_CHECK(std::fabs(ha - hb) < 1e-3);
        }
    }
    for (const gpu::WaterWave& w : a) {
        GIANT_CHECK(w.phase >= 0.0f && w.phase < 6.2832f && w.k > 0.0f && w.steepness > 0.0f);
        GIANT_CHECK(std::fabs(w.dir_x * w.dir_x + w.dir_z * w.dir_z - 1.0f) < 1e-4f);
    }
    // The longest wave runs with the wind.
    GIANT_CHECK(a[0].dir_x > 0.79f && a[0].dir_z > 0.59f);
    // Later: each wave has moved on by its speed (deep water: omega = sqrt(g k)).
    const auto later = water_waves(breeze, 101.0, near);
    for (u32 i = 0; i < k_water_waves; ++i) {
        const double moved = std::remainder(static_cast<double>(a[i].phase) - later[i].phase, 6.283185307179586);
        const double omega = std::sqrt(9.81 * a[i].k);
        GIANT_CHECK(std::fabs(moved - std::remainder(omega, 6.283185307179586)) < 1e-3);
    }
    // A storm's waves are longer and steeper than a calm's ripples; a bad wind is calm.
    const auto calm = water_waves({0.0f, 0.0f, 0.0f}, 0.0, near);
    const auto storm = water_waves({20.0f, 0.0f, 0.0f}, 0.0, near);
    GIANT_CHECK(storm[0].k < calm[0].k && storm[0].steepness > calm[0].steepness && calm[0].steepness > 0.0f);
    const auto bad = water_waves({std::nanf(""), 0.0f, 0.0f}, std::numeric_limits<double>::infinity(), near);
    GIANT_CHECK(bad[0].k == calm[0].k && std::isfinite(bad[0].phase));
}

GIANT_TEST("water render: drawn after shading in lit views, two passes, only with water (null device)") {
    rhi::DeviceDesc desc;
    desc.backend = rhi::Backend::null;
    auto device = rhi::create_device(desc);
    auto renderer = Renderer::create(*device);
    GIANT_CHECK(renderer != nullptr);
    if (renderer == nullptr) return;
    rhi::TextureDesc target_desc;
    target_desc.width = 32;
    target_desc.height = 16;
    target_desc.format = rhi::Format::rgba8_srgb;
    target_desc.usage = rhi::TextureUsage::render_target;
    const rhi::TextureHandle target = device->create_texture(target_desc);
    std::vector<Instance> instances(1);
    instances[0].mesh = renderer->builtin(BuiltinMesh::cube);
    instances[0].position = {0.0, -2.0, -6.0};
    std::vector<WaterVertex> v;
    std::vector<u32> idx;
    square(v, idx, {0.0, -1.0, -6.0}, 20.0);
    FrameInput frame = measured_frame();
    frame.instances = instances;
    const auto draw = [&] {
        rhi::CommandList* cmd = device->begin_frame(nullptr);
        GIANT_CHECK(cmd != nullptr);
        if (cmd != nullptr) {
            renderer->render(*cmd, target, frame);
            device->end_frame();
        }
        return renderer->last_stats();
    };
    const u32 without = draw().post_draws;
    GIANT_CHECK(draw().water_triangles == 0);
    frame.water_vertices = v;
    frame.water_indices = idx;
    RenderStats s = draw();
    GIANT_CHECK(s.water_triangles == 2 && s.post_draws == without + 2 && !s.water_overflow && s.water_dropped == 0);
    // Timed as its own pass.
    bool timed = false;
    for (const rhi::GpuTiming& t : device->gpu_timings()) timed = timed || std::string(t.name) == "water";
    GIANT_CHECK(timed || device->gpu_timings().empty());
    // Off, or a view that is not lit: none.
    frame.settings.water = false;
    s = draw();
    GIANT_CHECK(s.water_triangles == 0 && s.post_draws == without);
    frame.settings.water = true;
    frame.settings.debug_view = DebugView::clusters;
    GIANT_CHECK(draw().water_triangles == 0);
    frame.settings.debug_view = DebugView::lit;
    // Only bad triangles: none drawn, counted.
    std::vector<u32> bad{0, 1, 77};
    frame.water_indices = bad;
    s = draw();
    GIANT_CHECK(s.water_triangles == 0 && s.water_dropped == 1 && s.post_draws == without);
    GIANT_CHECK(!device->device_lost());
    device->destroy(target);
}

GIANT_TEST("water render: d3d12 shallow water shows its bed, deep water its own colour, and seen flat it mirrors the sky") {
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
    // A white floor; the water over it 0.3 m deep (x < 500) or 30 m deep (x >= 500, the floor lower).
    std::vector<Instance> instances(4);
    instances[0].mesh = renderer->builtin(BuiltinMesh::plane);
    instances[0].position = DVec3{400.0, 0.0, 0.0};
    instances[0].scale = {100.0f, 1.0f, 100.0f};
    instances[1].mesh = renderer->builtin(BuiltinMesh::plane);
    instances[1].position = DVec3{600.0, -29.7, 0.0};
    instances[1].scale = {100.0f, 1.0f, 100.0f};
    // A glowing post standing in the deep water ahead and to the left of the
    // flat view (reflected), and a dark bed 0.02 m under the surface (foam: a lake's or river's
    // shore foam fades out by k_foam_still_depth, 0.2 m, over a level bed by k_foam_bank_least of that).
    instances[2].mesh = renderer->builtin(BuiltinMesh::cube);
    instances[2].position = DVec3{588.0, 3.0, -40.0};
    instances[2].scale = {4.0f, 6.0f, 1.0f};
    instances[2].material = 1;
    instances[3].mesh = renderer->builtin(BuiltinMesh::plane);
    instances[3].position = DVec3{200.0, 0.28, 0.0};
    instances[3].scale = {100.0f, 1.0f, 100.0f};
    instances[3].material = 2;
    std::vector<Material> materials(3);
    materials[0].base_color = {0.8f, 0.8f, 0.8f};
    materials[0].roughness = 0.9f;
    materials[1].base_color = {0.0f, 0.0f, 0.0f};
    materials[1].emissive = {4.0f, 4.0f, 4.0f};
    materials[2].base_color = {0.03f, 0.03f, 0.03f};
    materials[2].roughness = 0.9f;
    std::vector<WaterVertex> v;
    std::vector<u32> idx;
    square(v, idx, {500.0, 0.3, 0.0}, 400.0);
    std::vector<WaterLook> looks(1);
    looks[0].waves = 0.0f; // still: a clean mirror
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
    frame.instances = instances;
    frame.materials = materials;
    frame.water_vertices = v;
    frame.water_indices = idx;
    frame.water_looks = looks;
    frame.lighting.background = {0.5f, 0.5f, 0.5f};
    frame.lighting.sun_direction = {0.0f, 1.0f, 0.0f};
    frame.lighting.sun_light = {0.0f, 0.0f, 0.0f};
    frame.lighting.sky_light = {0.6f, 0.6f, 0.6f};
    frame.lighting.ground_light = {0.02f, 0.02f, 0.02f};
    const auto draw = [&] {
        int quiet = 0;
        for (int i = 0; i < 64 && (i < 3 || quiet < 4); ++i) {
            rhi::CommandList* cmd = device->begin_frame(nullptr);
            GIANT_CHECK(cmd != nullptr);
            if (cmd != nullptr) {
                renderer->render(*cmd, target, frame);
                device->end_frame();
            }
            const RenderStats& st = renderer->last_stats();
            quiet = st.streamed_in == 0 && st.waiting == 0 ? quiet + 1 : 0;
        }
        GIANT_CHECK(renderer->last_stats().water_triangles == 2);
        device->wait_idle();
        return device->read_texture(target);
    };
    const auto green = [](const std::vector<u8>& image, u32 x, u32 y) {
        const usize i = (static_cast<usize>(y) * k_w + x) * 4;
        return i + 3 < image.size() ? static_cast<int>(image[i + 1]) : -1;
    };
    // Straight down from 10 m over the shallow, then the deep.
    frame.view.orientation = quat_from_axis_angle({1.0f, 0.0f, 0.0f}, -1.5707963f);
    frame.view.position = {400.0, 10.0, 0.0};
    const std::vector<u8> shallow = draw();
    frame.view.position = {600.0, 10.0, 0.0};
    const std::vector<u8> deep = draw();
    // Over the deep, looking out nearly flat (a few degrees down): the sky mirrored.
    frame.view.position = {600.0, 2.0, 0.0};
    frame.view.orientation = quat_from_axis_angle({1.0f, 0.0f, 0.0f}, -0.12f);
    const std::vector<u8> flat = draw();
    // The same with screen reflections: the post shows in the water under it.
    frame.settings.reflections = true; // (screen reflections need both; GI off: no voxel cones)
    frame.settings.screen_space_reflections = true;
    const std::vector<u8> mirrored = draw();
    frame.settings.reflections = false;
    frame.settings.screen_space_reflections = false;
    // A low sun ahead, still water then waves: the waves move the view,
    // which stays lit, and catch the sun.
    frame.wind.velocity = {6.0f, 0.0f, 2.0f};
    frame.water_seconds = 12.5;
    frame.lighting.sun_direction = normalize_or_zero(Vec3{0.0f, 0.25f, -1.0f});
    frame.lighting.sun_light = {3.0f, 3.0f, 3.0f};
    const std::vector<u8> still = draw();
    looks[0].waves = 1.0f;
    const std::vector<u8> wavy = draw();
    int brightest = 0;
    usize differing = 0, dark = 0;
    for (u32 y = 34; y < k_h; ++y) {
        for (u32 x = 0; x < k_w; ++x) {
            differing += std::abs(green(wavy, x, y) - green(still, x, y)) > 2 ? usize{1} : usize{0};
            brightest = std::max(brightest, green(wavy, x, y));
            dark += green(wavy, x, y) <= 0 ? usize{1} : usize{0};
        }
    }
    std::printf("    shallow %d, deep %d, flat (near the horizon) %d, wavy differing %zu dark %zu brightest %d\n",
                green(shallow, 32, 32), green(deep, 32, 32), green(flat, 32, 34), differing, dark, brightest);
    GIANT_CHECK(green(shallow, 32, 32) > 3 * green(deep, 32, 32));
    GIANT_CHECK(green(shallow, 32, 32) > 60);
    // Near the horizon Fresnel mirrors much of the sky.
    GIANT_CHECK(green(flat, 32, 34) > 2 * green(deep, 32, 32));
    GIANT_CHECK(differing > 64 && dark == 0 && brightest > 200);
    // The post's reflection (rows 28 to 35 under it, column 16): only with
    // screen reflections, and not on the other side.
    int post_with = 0, post_without = 0, other_side = 0;
    for (u32 y = 29; y <= 34; ++y) {
        post_with = std::max(post_with, green(mirrored, 16, y));
        post_without = std::max(post_without, green(flat, 16, y));
        other_side = std::max(other_side, green(mirrored, 48, y));
    }
    std::printf("    post reflected %d, without screen reflections %d, other side %d\n", post_with, post_without,
                other_side);
    GIANT_CHECK(post_with > post_without + 40 && post_with > other_side + 40);
    // Straight down over the dark bed 0.06 m under: still water shows it
    // dark; with waves, foam (bright patches) breaks out.
    looks[0].waves = 0.0f;
    frame.view.orientation = quat_from_axis_angle({1.0f, 0.0f, 0.0f}, -1.5707963f);
    frame.view.position = {200.0, 10.0, 0.0};
    frame.lighting.sun_direction = normalize_or_zero(Vec3{0.6f, 0.8f, 0.0f}); // its glint off the screen
    const std::vector<u8> bare = draw();
    looks[0].waves = 1.0f;
    const std::vector<u8> foamy = draw();
    usize bright = 0;
    for (u32 y = 0; y < k_h; ++y) {
        for (u32 x = 0; x < k_w; ++x) {
            bright += green(foamy, x, y) > 2 * green(bare, x, y) + 20 ? usize{1} : usize{0};
        }
    }
    std::printf("    bed %d, foam pixels %zu\n", green(bare, 32, 32), bright);
    GIANT_CHECK(bright > 64);
    // The northern lights in still water by night: green, none under a shut deck, and none by day.
    looks[0].waves = 0.0f;
    frame.view.position = {600.0, 2.0, 0.0};
    frame.lighting.sun_direction = {0.0f, -1.0f, 0.0f};
    frame.lighting.sun_light = {0.0f, 0.0f, 0.0f};
    frame.lighting.sky_light = {0.0f, 0.0f, 0.0f};
    frame.lighting.ground_light = {0.0f, 0.0f, 0.0f};
    frame.lighting.exposure = 4.0f;
    frame.sky.on = true;
    frame.sky.time = 100.0;
    const auto lit_green = [&](float stars, float cover, float share = 1.0f) { // what they add to the water, over four ways round
        long sum = 0;
        frame.sky.aurora_share = share;
        frame.sky.stars = stars;
        frame.sky.cloud_cover = cover;
        for (int way = 0; way < 4; ++way) {
            frame.view.orientation = quat_from_axis_angle({0.0f, 1.0f, 0.0f}, 1.5707963f * static_cast<float>(way)) *
                                     quat_from_axis_angle({1.0f, 0.0f, 0.0f}, -0.5f);
            frame.sky.aurora = 0.0f;
            const std::vector<u8> without = draw();
            frame.sky.aurora = 1.0f;
            const std::vector<u8> with = draw();
            for (u32 y = 40; y < k_h; ++y) {
                for (u32 x = 0; x < k_w; ++x) sum += green(with, x, y) - green(without, x, y);
            }
        }
        return sum;
    };
    const long lights = lit_green(100.0f, 0.0f), covered = lit_green(100.0f, 1.0f), by_day = lit_green(0.0f, 0.0f), paled = lit_green(100.0f, 0.0f, 0.25f);
    std::printf("    northern lights in the water: %ld, under a shut deck %ld, by day %ld, paled %ld\n", lights, covered, by_day, paled);
    GIANT_CHECK(lights > 4L * 24 * k_w && covered * 10 < lights && by_day * 10 < lights && paled > 0 && paled * 10 < lights * 7);
    GIANT_CHECK(!device->device_lost() && device->validation_errors() == 0);
    device->destroy(target);
}

GIANT_TEST("water render: d3d12 far water fades into the fog as the ground does") {
    rhi::DeviceDesc desc;
    desc.backend = rhi::Backend::d3d12;
    desc.software_adapter = true;
    desc.debug_layer = true;
    auto device = rhi::create_device(desc);
    if (device == nullptr) return; // not on Windows
    auto renderer = Renderer::create(*device);
    GIANT_CHECK(renderer != nullptr);
    if (renderer == nullptr) return;
    constexpr u32 k_w = 64, k_h = 48;
    rhi::TextureDesc target_desc;
    target_desc.width = k_w;
    target_desc.height = k_h;
    target_desc.format = rhi::Format::rgba8_srgb;
    target_desc.usage = rhi::TextureUsage::render_target;
    const rhi::TextureHandle target = device->create_texture(target_desc);
    // A grey ground; the water (when given) 10 km across, 0.5 m over it.
    std::vector<Instance> instances(1);
    instances[0].mesh = renderer->builtin(BuiltinMesh::plane);
    instances[0].scale = {40000.0f, 1.0f, 40000.0f};
    instances[0].always_mesh = true;
    std::vector<Material> materials(1);
    materials[0].base_color = {0.5f, 0.5f, 0.5f};
    materials[0].roughness = 0.9f;
    std::vector<WaterVertex> v;
    std::vector<u32> idx;
    square(v, idx, {0.0, 0.5, 0.0}, 5000.0);
    FrameInput frame = measured_frame();
    frame.settings.auto_exposure = false;
    frame.settings.bloom = false;
    frame.settings.physical_sky = false;
    frame.settings.gi = false;
    frame.settings.voxel_world = false;
    frame.settings.shadows = false;
    frame.settings.antialiasing = false;
    frame.view.position = {0.0, 2.0, 0.0};
    frame.view.orientation = Quat{}; // level: the horizon on row 24
    frame.instances = instances;
    frame.materials = materials;
    frame.lighting.sun_direction = normalize_or_zero(Vec3{0.2f, 0.7f, -0.6f});
    frame.lighting.sun_light = {2.6f, 2.5f, 2.3f};
    frame.lighting.sky_light = {0.15f, 0.25f, 0.45f};
    frame.lighting.ground_light = {0.08f, 0.07f, 0.06f};
    frame.sky.on = true;
    frame.sky.sun_top = {3.0f, 3.0f, 3.0f};
    const auto draw = [&] {
        for (int i = 0; i < 6; ++i) {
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
    const auto pixel = [](const std::vector<u8>& image, u32 x, u32 y, u32 c) {
        const usize i = (static_cast<usize>(y) * k_w + x) * 4 + c;
        return i < image.size() ? static_cast<int>(image[i]) : -1000;
    };
    // Row 40 looks steeply down (the water mirrors little), 4 to 6 m out,
    // in a fog of 1 a metre all but hidden.
    constexpr u32 k_row = 40;
    const auto clear_ground = draw();
    const auto clear_water = [&] {
        frame.water_vertices = v;
        frame.water_indices = idx;
        return draw();
    }();
    GIANT_CHECK(renderer->last_stats().water_triangles == 2);
    frame.sky.fog_density = 1.0f;
    frame.sky.fog_falloff = 1.0f / 100.0f;
    const auto fogged_water = draw();
    frame.water_vertices = {};
    frame.water_indices = {};
    const auto fogged_ground = draw();
    int fog_change = 0, versus_ground = 0, water_shows = 0;
    for (u32 c = 0; c < 3; ++c) {
        water_shows = std::max(water_shows, std::abs(pixel(clear_water, 32, k_row, c) - pixel(clear_ground, 32, k_row, c)));
        fog_change = std::max(fog_change, std::abs(pixel(fogged_water, 32, k_row, c) - pixel(clear_water, 32, k_row, c)));
        versus_ground = std::max(versus_ground, std::abs(pixel(fogged_water, 32, k_row, c) - pixel(fogged_ground, 32, k_row, c)));
    }
    std::printf("    far water: unlike the clear ground by %d, fog changed it by %d, from the fogged ground by %d\n",
                water_shows, fog_change, versus_ground);
    GIANT_CHECK(water_shows > 12 && fog_change > 12 && versus_ground <= 8);
    GIANT_CHECK(!device->device_lost() && device->validation_errors() == 0);
    device->destroy(target);
}

GIANT_TEST("water render: rapids packed in range; running water's clock cycles") {
    std::vector<WaterVertex> v(3);
    v[0].rapids = 2.0f;
    v[1].rapids = -1.0f;
    v[2].rapids = std::nanf("");
    std::vector<u32> idx{0, 1, 2};
    const WaterBatch b = pack_water(v, idx, {}, {});
    GIANT_CHECK(b.vertices[0].rapids == 1.0f && b.vertices[1].rapids == 0.0f && b.vertices[2].rapids == 0.0f);
    // Slopes: snorm16 of 10 each, x low; past it kept to it; a bad one level.
    v[0].slope_x = 0.5f;
    v[0].slope_z = -20.0f;
    v[1].slope_x = std::nanf("");
    const WaterBatch s = pack_water(v, idx, {}, {});
    const auto unpack = [](u32 bits) { return static_cast<float>(static_cast<i16>(static_cast<u16>(bits))) * (10.0f / 32767.0f); };
    GIANT_CHECK(std::fabs(unpack(s.vertices[0].slope) - 0.5f) < 1e-3f && unpack(s.vertices[0].slope >> 16) == -10.0f);
    GIANT_CHECK(s.vertices[1].slope == 0u && s.vertices[2].slope == 0u);
    // What rides the swell lies as the sea: in the slope's place how far it has thinned out over it, kept in 0
    // to 1, a bad one not at all; its slope not used. Off the swell: in the last eight bits of its flow's x.
    std::vector<WaterVertex> plume(3);
    for (WaterVertex& c : plume) c.swell = true;
    plume[0].thinned = 0.5f;
    plume[0].slope_x = 3.0f;
    plume[1].thinned = 7.0f;
    plume[2].thinned = std::nanf("");
    const WaterBatch thin = pack_water(plume, idx, {}, {});
    GIANT_CHECK(thin.vertices[0].slope == 32768u && thin.vertices[1].slope == 65535u && thin.vertices[2].slope == 0u);
    for (WaterVertex& c : plume) c.flow_x = -0.7f;
    for (const gpu::WaterVertex& c : pack_water(plume, idx, {}, {}).vertices) GIANT_CHECK((std::bit_cast<u32>(c.flow[0]) & 0xffu) == 0u);
    for (WaterVertex& c : plume) c.swell = false;
    const WaterBatch off = pack_water(plume, idx, {}, {});
    GIANT_CHECK(off.vertices[1].slope == 0u);
    const u32 gone[3] = {128u, 255u, 0u};
    for (usize k = 0; k < 3; ++k) {
        const u32 bits = std::bit_cast<u32>(off.vertices[k].flow[0]);
        GIANT_CHECK((bits & 0xffu) == gone[k] && std::fabs(std::bit_cast<float>(bits & ~0xffu) + 0.7f) < 1e-4f);
    }
    GIANT_CHECK(b.indices.size() == 3);
    // A fall's sheet: marked, where across it (fifteenths of its width) and how long fallen (256ths of a second)
    // in its look's spare bits, its width for its rapids; the look's index and the swell's bit kept; numbers
    // out of range kept in it; one that is no sheet (its time under 0, or none) left as it was.
    v[0] = {};
    v[0].look = 0;
    v[0].swell = true;
    v[0].fall_time = 1.5f;
    v[0].fall_across = 3.2f;
    v[0].fall_width = 8.0f;
    v[1] = {};
    v[1].fall_time = 1.0e6f;
    v[1].fall_across = 5000.0f;
    v[1].fall_width = 5000.0f;
    v[2] = {};
    v[2].rapids = 0.5f;
    v[2].fall_time = std::nanf("");
    v[2].fall_width = 8.0f;
    const WaterBatch sheet = pack_water(v, idx, {}, {});
    const auto across = [](u32 look) {
        return static_cast<float>((look >> k_water_fall_across_shift) & k_water_fall_across_most) / static_cast<float>(k_water_fall_across_most);
    };
    const auto fallen = [](u32 look) { return static_cast<float>((look >> k_water_fall_time_shift) & k_water_fall_time_mask) / 256.0f; };
    GIANT_CHECK((sheet.vertices[0].look & k_water_fall_bit) != 0u && (sheet.vertices[0].look & k_water_swell_bit) != 0u);
    GIANT_CHECK((sheet.vertices[0].look & k_water_look_mask) == 0u && sheet.vertices[0].rapids == 8.0f);
    GIANT_CHECK(std::fabs(across(sheet.vertices[0].look) - 0.4f) < 1e-3f && fallen(sheet.vertices[0].look) == 1.5f);
    GIANT_CHECK((sheet.vertices[1].look & k_water_fall_bit) != 0u && (sheet.vertices[1].look & k_water_swell_bit) == 0u);
    GIANT_CHECK(sheet.vertices[1].rapids == k_water_fall_width_most && fallen(sheet.vertices[1].look) == k_water_fall_time_most);
    GIANT_CHECK(across(sheet.vertices[1].look) == 1.0f);
    GIANT_CHECK(sheet.vertices[2].look == 0u && sheet.vertices[2].rapids == 0.5f);
    // (Half a minute down a long chute: still counted, to a 256th of a second.)
    v[0].fall_time = 30.75f;
    GIANT_CHECK(fallen(pack_water(v, idx, {}, {}).vertices[0].look) == 30.75f);
    // (One of no width, or none: the river's white water, not a sheet; its far edge the whole way across.)
    v[0].fall_width = 0.0f;
    v[1].fall_width = std::nanf("");
    v[2] = {};
    v[2].fall_time = 0.0f;
    v[2].fall_across = 6.0f;
    v[2].fall_width = 6.0f;
    const WaterBatch none = pack_water(v, idx, {}, {});
    GIANT_CHECK((none.vertices[0].look & k_water_fall_bit) == 0u && none.vertices[0].rapids == 1.0f);
    GIANT_CHECK((none.vertices[1].look & k_water_fall_bit) == 0u && none.vertices[1].rapids == 1.0f);
    GIANT_CHECK(across(none.vertices[2].look) == 1.0f && fallen(none.vertices[2].look) == 0.0f && none.vertices[2].rapids == 6.0f);
    // A river's own place: metres down it (8191ths of the period) and across it (quarters, one more than
    // they are: none is 0) in its look's spare bits, never with a sheet's; its rapids, index and swell kept.
    v[0] = {};
    v[0].look = 0;
    v[0].swell = true;
    v[0].rapids = 0.25f;
    v[0].course_along = 100.3125f;
    v[0].course_across = 7.25f;
    v[1] = {};
    v[1].course_along = 1.0e6f;
    v[1].course_across = 1.0e6f;
    v[2] = {};
    v[2].course_along = 0.0f;
    v[2].course_across = std::nanf("");
    const WaterBatch coursed = pack_water(v, idx, {}, {});
    const auto down = [](u32 look) {
        return static_cast<float>((look >> k_water_course_along_shift) & k_water_course_along_mask) *
               (k_water_course_period / static_cast<float>(k_water_course_along_mask));
    };
    const auto over = [](u32 look) {
        return (static_cast<float>((look >> k_water_course_across_shift) & k_water_course_across_mask) - 1.0f) / 4.0f;
    };
    GIANT_CHECK((coursed.vertices[0].look & k_water_fall_bit) == 0u && (coursed.vertices[0].look & k_water_swell_bit) != 0u);
    GIANT_CHECK((coursed.vertices[0].look & k_water_look_mask) == 0u && (static_cast<u32>(coursed.vertices[0].rapids) & 0xffu) == 64u);
    GIANT_CHECK(std::fabs(down(coursed.vertices[0].look) - 100.3125f) <= 0.5f * k_water_course_period / 8191.0f + 1e-4f && over(coursed.vertices[0].look) == 7.25f);
    // (Past the period: its end, never wrapped back to its start; too far across: the most.)
    GIANT_CHECK(down(coursed.vertices[1].look) == k_water_course_period);
    GIANT_CHECK(over(coursed.vertices[1].look) == k_water_course_across_most && (coursed.vertices[1].look & k_water_fall_bit) == 0u);
    GIANT_CHECK(down(coursed.vertices[2].look) == 0.0f && over(coursed.vertices[2].look) == 0.0f);
    // Across it to a millimetre: what the quarters leave is in the rapids' fraction, the rapids whole beside it.
    for (int k = 0; k <= 6350; k += 7) {
        const float wide = static_cast<float>(k) * 0.01f, white = static_cast<float>(k % 101) / 100.0f;
        for (WaterVertex& w : v) w.course_along = 1.0f, w.course_across = wide, w.course_width = wide, w.rapids = white;
        const WaterBatch fine = pack_water(v, idx, {}, {});
        const float word = fine.vertices[1].rapids;
        const float left = (word - std::floor(word) - 0.5f) / 0.98f;
        const u32 whole = static_cast<u32>(word);
        GIANT_CHECK(std::fabs(over(fine.vertices[1].look) + left / 4.0f - wide) < 2.0e-3f);
        GIANT_CHECK(std::fabs(static_cast<float>(whole & 0xffu) / 255.0f - white) <= 0.5f / 255.0f + 1e-5f);
        GIANT_CHECK(std::fabs(static_cast<float>(whole >> 8) / 4.0f - wide) <= 0.126f);
    }
    // (None: its bits all clear; a sheet's corner keeps the sheet's.)
    v[0].course_along = -1.0f;
    v[1].course_along = std::nanf("");
    v[2].fall_time = 2.0f;
    v[2].fall_width = 4.0f;
    const WaterBatch uncoursed = pack_water(v, idx, {}, {});
    GIANT_CHECK(uncoursed.vertices[0].look == k_water_swell_bit && uncoursed.vertices[1].look == 0u);
    GIANT_CHECK((uncoursed.vertices[2].look & k_water_fall_bit) != 0u && fallen(uncoursed.vertices[2].look) == 2.0f);
    for (WaterVertex& w : v) w = {};
    GIANT_CHECK(std::fabs(water_flow_clock(5.5) - 1.5f) < 1e-6f);
    GIANT_CHECK(std::fabs(water_flow_clock(1.0e9 + 0.25) - 0.25f) < 1e-4f);
    GIANT_CHECK(water_flow_clock(std::numeric_limits<double>::infinity()) == 0.0f);
    GIANT_CHECK(water_flow_clock(-0.5) >= 0.0f && water_flow_clock(-0.5) < k_water_flow_period);
    GIANT_CHECK(std::fabs(water_clock(13.0, k_water_surf_period) - 1.0f) < 1e-6f && water_clock(1.0, 0.0f) == 0.0f);
    GIANT_CHECK(water_clock(-1e-12, 6.0f) < 6.0f);
    // The surf: a calm laps, a strong wind breaks; bad numbers are calm.
    GIANT_CHECK(water_surf({}) == 0.15f && water_surf({8.0f, 0.0f, 6.0f}) == 1.0f);
    GIANT_CHECK(std::fabs(water_surf({4.0f, 9.0f, 0.0f}) - 0.5f) < 1e-6f && water_surf({std::nanf(""), 0.0f, 0.0f}) == 0.15f);
    // Whitecaps: none in a breeze, about 1 % at 10 m/s and 10 % at 20, at most 0.3; bad numbers calm.
    GIANT_CHECK(water_whitecaps({}) == 0.0f && water_whitecaps({2.9f, 0.0f, 0.0f}) == 0.0f);
    GIANT_CHECK(std::fabs(water_whitecaps({6.0f, 0.0f, 8.0f}) - 0.0099f) < 0.001f);
    GIANT_CHECK(std::fabs(water_whitecaps({20.0f, 0.0f, 0.0f}) - 0.106f) < 0.005f);
    GIANT_CHECK(water_whitecaps({100.0f, 0.0f, 0.0f}) == 0.3f && water_whitecaps({std::nanf(""), 0.0f, 0.0f}) == 0.0f);
    GIANT_CHECK(std::fabs(water_clock(65.5, k_water_rain_period) - 1.5f) < 1e-6f);
    // The whitecaps' line: the normal deviate of the upper tail.
    GIANT_CHECK(water_whitecap_z(0.0f) == 0.0f && std::fabs(water_whitecap_z(0.5f)) < 1e-3f);
    GIANT_CHECK(std::fabs(water_whitecap_z(0.1f) - 1.2816f) < 1e-3f && std::fabs(water_whitecap_z(0.01f) - 2.3263f) < 1e-3f);
}

GIANT_TEST("water render: the little waves of the sun's shafts are the wind's cut to a breath of it") {
    const Vec3 calm{0.4f, 0.0f, -0.3f};
    GIANT_CHECK(still_water_wind(calm).x == calm.x && still_water_wind(calm).z == calm.z);
    const Vec3 gale = still_water_wind({-30.0f, 2.0f, 40.0f});
    GIANT_CHECK(std::fabs(std::hypot(gale.x, gale.z) - 1.5f) < 1e-4f && gale.x < 0.0f && std::fabs(gale.x / gale.z + 0.75f) < 1e-4f);
    const float nan = std::numeric_limits<float>::quiet_NaN(), inf = std::numeric_limits<float>::infinity();
    for (const Vec3 bad : {Vec3{nan, 0.0f, 1.0f}, Vec3{inf, 0.0f, 1.0f}}) GIANT_CHECK(still_water_wind(bad).x == 0.0f && still_water_wind(bad).z == 0.0f);
    for (const gpu::WaterWave& w : water_waves(gale, 5.0, {100.0, 0.0, 7.0})) GIANT_CHECK(6.2831853f / w.k < 2.01f && 6.2831853f / w.k > 0.1f);
}

GIANT_TEST("water render: the sun's shafts, looked up by their angle round the sun, are the waves' own where each beam came in") {
    // As the shader takes them: a view, the place on a wall it goes through, its beam followed back up to the
    // surface and the waves bent there, against the angle's two neighbours in the list mixed.
    const auto waves = water_waves(still_water_wind({3.0f, 0.0f, 1.0f}), 7.3, {512.0, 3.0, -90.0});
    for (const Vec3 to_sun : {Vec3{0.0f, 1.0f, 0.0f}, Vec3{0.6f, 0.64f, -0.48f}, Vec3{-0.99f, 0.14f, 0.0f}}) {
        const float level = 2.5f;
        std::vector<float> beams(k_shaft_beams);
        water_shaft_beams(waves, to_sun, level, beams);
        const float down = std::sqrt(1.0f - (1.0f - to_sun.y * to_sun.y) / (1.33f * 1.33f));
        const Vec3 t{-to_sun.x / 1.33f, -down, -to_sun.z / 1.33f};
        const Vec3 side = normalize_or_zero(cross(t, {0.0f, 0.0f, 1.0f})), other = cross(t, side);
        double off = 0.0, size = 0.0;
        for (u32 i = 0; i < 400; ++i) {
            const float yaw = 2.399963f * static_cast<float>(i), y = 0.9f - 1.8f * static_cast<float>(i) / 400.0f;
            const Vec3 v{std::sqrt(1.0f - y * y) * std::cos(yaw), y, std::sqrt(1.0f - y * y) * std::sin(yaw)};
            const float mu = -dot(v, t), across = std::sqrt(std::max(1.0f - mu * mu, 1e-5f));
            float turns = std::atan2(dot(v, other), dot(v, side)) / 6.2831853f;
            turns = (turns - std::floor(turns)) * static_cast<float>(k_shaft_angles);
            const u32 first = static_cast<u32>(turns);
            const float mix = turns - static_cast<float>(first);
            for (u32 w = 0; w < k_shaft_walls.size(); ++w) {
                const Vec3 q = v * (k_shaft_walls[w] / across);
                const float back = (level - q.y) / t.y;
                const float x = q.x + t.x * back, z = q.z + t.z * back;
                float bend = 0.0f;
                for (const gpu::WaterWave& wave : waves) {
                    const float seen = std::clamp((6.2831853f / wave.k) / (0.08f * k_shaft_walls[w]) - 1.0f, 0.0f, 1.0f);
                    bend += wave.steepness * wave.k * seen * std::sin(wave.k * (wave.dir_x * x + wave.dir_z * z) + wave.phase);
                }
                const float a = beams[(first % k_shaft_angles) * 8 + w], b = beams[((first + 1) % k_shaft_angles) * 8 + w];
                off += std::pow(static_cast<double>(a + (b - a) * mix - bend), 2.0);
                size += std::pow(static_cast<double>(bend), 2.0);
            }
        }
        std::printf("    the sun at %.2f: off by %.1f %% of what they are\n", to_sun.y, 100.0 * std::sqrt(off / size));
        GIANT_CHECK(size > 0.0 && std::sqrt(off / size) < 0.15);
    }
}

GIANT_TEST("water render: under water where the near plane dips under the camera's water; looks packed in range") {
    // Level: the lower half of the near plane is under a surface at the camera.
    const Quat level{};
    GIANT_CHECK(near_plane_under(level, 0.577f, 1.0f, 0.1f, 0.0));
    GIANT_CHECK(near_plane_over(level, 0.577f, 1.0f, 0.1f, 0.05) && !near_plane_over(level, 0.577f, 1.0f, 0.1f, 0.06));
    GIANT_CHECK(near_plane_over(level, 0.577f, 1.0f, 0.1f, -5.0) &&
                !near_plane_over(level, 0.577f, 1.0f, 0.1f, std::numeric_limits<double>::quiet_NaN()));
    GIANT_CHECK(!near_plane_under(level, 0.577f, 1.0f, 0.1f, -0.06)); // its lowest corner is 0.0577 m down
    GIANT_CHECK(near_plane_under(level, 0.577f, 1.0f, 0.1f, -0.05));
    // Looking straight down: all of it 0.1 m down; straight up: 0.1 m up.
    const Quat down = quat_from_axis_angle({1.0f, 0.0f, 0.0f}, -1.5707963f);
    const Quat up = quat_from_axis_angle({1.0f, 0.0f, 0.0f}, 1.5707963f);
    GIANT_CHECK(near_plane_under(down, 0.577f, 1.0f, 0.1f, -0.09) && !near_plane_under(down, 0.577f, 1.0f, 0.1f, -0.11));
    GIANT_CHECK(near_plane_under(up, 0.577f, 1.0f, 0.1f, 0.11) && !near_plane_under(up, 0.577f, 1.0f, 0.1f, 0.09));
    GIANT_CHECK(!near_plane_under(level, 0.577f, 1.0f, 0.1f, std::numeric_limits<double>::quiet_NaN()));
    WaterLook l;
    l.absorption = {-1.0f, 50.0f, std::nanf("")};
    const gpu::WaterLook g = pack_water_look(l);
    GIANT_CHECK(g.absorption[0] == 0.0f && g.absorption[1] == 10.0f && g.absorption[2] == WaterLook{}.absorption.z);
    GIANT_CHECK(g.surf == 1.0f); // (the default: all of it)
    l.surf = 2.0f;
    GIANT_CHECK(pack_water_look(l).surf == 1.0f);
    l.surf = -1.0f;
    GIANT_CHECK(pack_water_look(l).surf == 0.0f);
    l.surf = std::nanf("");
    GIANT_CHECK(pack_water_look(l).surf == 1.0f);
    // Its litter, and how far the river has carried it: wrapped as its course's place is, smooth days on, never
    // a bad number.
    GIANT_CHECK(g.litter == 0.0f && g.carried == -1.0f); // (it does not run)
    l.litter = 3.0f;
    l.flow = 2.0f;
    GIANT_CHECK(pack_water_look(l, 10.0).litter == 1.0f && pack_water_look(l, 10.0).carried == 20.0f);
    GIANT_CHECK(pack_water_look(l, 257.0).carried == 2.0f);
    const double days = 256.0 * 4000.0;
    GIANT_CHECK(std::abs(pack_water_look(l, days + 1.0 / 60.0).carried - pack_water_look(l, days).carried - 2.0f / 60.0f) < 1.0e-4f);
    const float before = pack_water_look(l, -1.0).carried;
    GIANT_CHECK(before == k_water_course_period - 2.0f);
    GIANT_CHECK(pack_water_look(l, std::numeric_limits<double>::quiet_NaN()).carried == 0.0f);
    l.lilies = 2.0f;
    l.plankton = -1.0f;
    l.level = 7.5;
    GIANT_CHECK(pack_water_look(l).level == 7.5f && pack_water({}, {}, std::span<const WaterLook>(&l, 1), {0.0, 5.0, 0.0}).looks[0].level == 2.5f);
    GIANT_CHECK(pack_water_look(l).lilies == 1.0f && pack_water_look(l).plankton == 0.0f);
    l.litter = std::nanf("");
    l.flow = std::nanf("");
    GIANT_CHECK(pack_water_look(l, 10.0).litter == 0.0f && pack_water_look(l, 10.0).carried == -1.0f);
}

GIANT_TEST("water render: the camera's water dims the view with no surfaces drawn, only where the near plane is under (null device)") {
    rhi::DeviceDesc desc;
    desc.backend = rhi::Backend::null;
    auto device = rhi::create_device(desc);
    auto renderer = Renderer::create(*device);
    GIANT_CHECK(renderer != nullptr);
    if (renderer == nullptr) return;
    rhi::TextureDesc target_desc;
    target_desc.width = 32;
    target_desc.height = 16;
    target_desc.format = rhi::Format::rgba8_srgb;
    target_desc.usage = rhi::TextureUsage::render_target;
    const rhi::TextureHandle target = device->create_texture(target_desc);
    FrameInput frame = measured_frame();
    frame.view.position = {0.0, 5.0, 0.0};
    const auto draw = [&] {
        rhi::CommandList* cmd = device->begin_frame(nullptr);
        GIANT_CHECK(cmd != nullptr);
        if (cmd != nullptr) {
            renderer->render(*cmd, target, frame);
            device->end_frame();
        }
        return renderer->last_stats();
    };
    const u32 without = draw().post_draws;
    frame.underwater.on = true;
    frame.underwater.level = 10.0;
    RenderStats s = draw();
    GIANT_CHECK(s.underwater && s.post_draws == without + 1 && s.water_triangles == 0);
    GIANT_CHECK(!s.water_line);
    // Half under: the line across the lens too, unless off (or bad); not where all of the view is under.
    const double eye = frame.view.position.y;
    frame.underwater.level = eye;
    s = draw();
    GIANT_CHECK(s.underwater && s.water_line && s.post_draws == without + 2);
    for (const float off : {0.0f, -1.0f, std::numeric_limits<float>::quiet_NaN()}) {
        frame.settings.water_line = off;
        s = draw();
        GIANT_CHECK(s.underwater && !s.water_line && s.post_draws == without + 1);
    }
    frame.settings.water_line = 1.0f;
    // The surface well under the near plane: nothing.
    frame.underwater.level = 4.0;
    s = draw();
    GIANT_CHECK(!s.underwater && s.post_draws == without);
    // Off, a bad level, water off, a view not lit: nothing.
    frame.underwater.level = std::numeric_limits<double>::infinity();
    GIANT_CHECK(!draw().underwater);
    frame.underwater.level = 10.0;
    frame.underwater.on = false;
    GIANT_CHECK(!draw().underwater);
    frame.underwater.on = true;
    frame.settings.water = false;
    GIANT_CHECK(!draw().underwater && draw().post_draws == without);
    frame.settings.water = true;
    frame.settings.debug_view = DebugView::clusters;
    GIANT_CHECK(!draw().underwater);
    frame.settings.debug_view = DebugView::lit;
    // With surfaces too: both passes.
    std::vector<WaterVertex> v;
    std::vector<u32> idx;
    square(v, idx, {0.0, 10.0, 0.0}, 50.0);
    frame.water_vertices = v;
    frame.water_indices = idx;
    s = draw();
    GIANT_CHECK(s.underwater && s.post_draws == without + 2 && s.water_triangles == 2);
    GIANT_CHECK(!device->device_lost());
    device->destroy(target);
}

GIANT_TEST("water render: d3d12 under water: far things hidden, near seen, split at the near plane, Snell's window, caustics") {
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
    // A white floor at 0.
    std::vector<Instance> instances(1);
    instances[0].mesh = renderer->builtin(BuiltinMesh::plane);
    instances[0].scale = {2000.0f, 1.0f, 2000.0f};
    instances[0].always_mesh = true;
    std::vector<Material> materials(1);
    materials[0].base_color = {0.8f, 0.8f, 0.8f};
    materials[0].roughness = 0.9f;
    FrameInput frame = measured_frame();
    frame.settings.auto_exposure = false;
    frame.settings.bloom = false;
    frame.settings.shadows = false;
    frame.settings.gi = false;
    frame.settings.voxel_world = false;
    frame.settings.physical_sky = false;
    frame.settings.reflections = false;
    frame.settings.screen_space_reflections = false;
    frame.settings.antialiasing = false;
    frame.settings.ambient_occlusion = false;
    frame.settings.contact_shadows = false;
    frame.instances = instances;
    frame.materials = materials;
    frame.lighting.background = {0.5f, 0.5f, 0.5f};
    frame.lighting.sun_direction = {0.0f, 1.0f, 0.0f};
    frame.lighting.sun_light = {2.0f, 2.0f, 2.0f};
    frame.lighting.sky_light = {0.4f, 0.4f, 0.4f};
    frame.lighting.ground_light = {0.02f, 0.02f, 0.02f};
    frame.wind.velocity = {6.0f, 0.0f, 2.0f};
    frame.water_seconds = 7.0;
    frame.underwater.level = 10.0;
    frame.settings.water_shafts = 0.0f; // (looked at by themselves, at the end)
    frame.settings.water_specks = 0.0f;
    frame.underwater.look.waves = 0.0f;
    const auto draw = [&] {
        for (int i = 0; i < 6; ++i) {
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
    const auto pixel = [](const std::vector<u8>& image, u32 x, u32 y, u32 c) {
        const usize i = (static_cast<usize>(y) * k_w + x) * 4 + c;
        return i < image.size() ? static_cast<int>(image[i]) : -1000;
    };
    // Level, 5 m under: row 44 sees the floor about 22 m out, row 63 about 8 m.
    frame.view.position = {0.0, 5.0, 0.0};
    frame.view.orientation = Quat{};
    const auto dry = draw();
    frame.underwater.on = true;
    const auto wet = draw();
    GIANT_CHECK(renderer->last_stats().underwater);
    // Straight down from a metre over the floor: seen through a metre of water.
    frame.view.position = {0.0, 1.0, 0.0};
    frame.view.orientation = quat_from_axis_angle({1.0f, 0.0f, 0.0f}, -1.5707963f);
    const auto near_wet = draw();
    frame.underwater.on = false;
    const auto near_dry = draw();
    std::printf("    far floor red %d -> %d, green %d -> %d; near floor green %d -> %d\n", pixel(dry, 32, 44, 0),
                pixel(wet, 32, 44, 0), pixel(dry, 32, 44, 1), pixel(wet, 32, 44, 1), pixel(near_dry, 32, 32, 1),
                pixel(near_wet, 32, 32, 1));
    // Far: red (absorbed first) all but gone, and dimmer than near.
    GIANT_CHECK(pixel(wet, 32, 44, 0) < pixel(dry, 32, 44, 0) / 3);
    GIANT_CHECK(pixel(wet, 32, 63, 1) > pixel(wet, 32, 44, 1));
    // Near: still seen.
    GIANT_CHECK(pixel(near_wet, 32, 32, 1) > pixel(near_dry, 32, 32, 1) / 2 && pixel(near_wet, 32, 32, 1) > 40);
    // The camera at the surface, level: the sky above as it is, the floor under dimmed.
    frame.underwater.on = true;
    frame.view.position = {0.0, 10.0, 0.0};
    frame.view.orientation = Quat{};
    const auto split = draw();
    frame.underwater.on = false;
    const auto split_dry = draw();
    int top_change = 0;
    for (u32 c = 0; c < 3; ++c) top_change = std::max(top_change, std::abs(pixel(split, 32, 8, c) - pixel(split_dry, 32, 8, c)));
    std::printf("    at the surface: top changed by %d, bottom red %d -> %d\n", top_change, pixel(split_dry, 32, 60, 0),
                pixel(split, 32, 60, 0));
    GIANT_CHECK(top_change <= 2 && pixel(split, 32, 60, 0) < pixel(split_dry, 32, 60, 0) / 2);
    // Its line across the lens: a band of water at the middle of the picture, nothing of it off the line.
    frame.underwater.on = true;
    frame.underwater.look.waves = 1.0f; // (it laps)
    frame.settings.water_line = 3.0f;
    const auto lined = draw();
    GIANT_CHECK(renderer->last_stats().water_line);
    frame.settings.water_line = 0.0f;
    const auto bare = draw();
    frame.settings.water_line = 1.0f;
    frame.underwater.look.waves = 0.0f;
    int at_line = 0, off_line = 0;
    for (u32 y = 0; y < k_h; ++y) {
        for (u32 x = 0; x < k_w; ++x) {
            int differs = 0;
            for (u32 c = 0; c < 3; ++c) differs = std::max(differs, std::abs(pixel(lined, x, y, c) - pixel(bare, x, y, c)));
            (y + 6 >= k_h / 2 && y < k_h / 2 + 6 ? at_line : off_line) += differs > 8 ? 1 : 0;
        }
    }
    std::printf("    the line across the lens: %d pixels changed at it, %d off it\n", at_line, off_line);
    GIANT_CHECK(at_line > static_cast<int>(k_w) && off_line == 0);
    // Looking up at the surface from 5 m under, a wide view: the sky through
    // the window overhead, the water mirrored past it (outside 48.75 degrees).
    std::vector<WaterVertex> v;
    std::vector<u32> idx;
    square(v, idx, {0.0, 10.0, 0.0}, 400.0);
    std::vector<WaterLook> looks(1);
    looks[0].waves = 0.0f;
    frame.water_vertices = v;
    frame.water_indices = idx;
    frame.water_looks = looks;
    frame.underwater.on = true;
    frame.view.position = {0.0, 5.0, 0.0};
    frame.view.orientation = quat_from_axis_angle({1.0f, 0.0f, 0.0f}, 1.5707963f);
    frame.view.vertical_fov_degrees = 120.0f;
    const auto up = draw();
    GIANT_CHECK(renderer->last_stats().water_triangles == 2);
    std::printf("    from below: overhead %d, past the window %d\n", pixel(up, 32, 32, 1), pixel(up, 32, 1, 1));
    GIANT_CHECK(pixel(up, 32, 32, 1) > pixel(up, 32, 1, 1) + 40);
    // Straight down at the floor 3 m under, 6 m of water over it: still
    // water lights it evenly, waves gather the sun into caustics.
    frame.water_vertices = {};
    frame.water_indices = {};
    frame.view.vertical_fov_degrees = 60.0f;
    frame.view.position = {0.0, 3.0, 0.0};
    frame.view.orientation = quat_from_axis_angle({1.0f, 0.0f, 0.0f}, -1.5707963f);
    frame.underwater.level = 6.0;
    const auto even = draw();
    frame.underwater.look.waves = 2.0f;
    const auto gathered = draw();
    int even_low = 255, even_high = 0, low = 255, high = 0;
    for (u32 y = 8; y < k_h - 8; ++y) {
        for (u32 x = 8; x < k_w - 8; ++x) {
            even_low = std::min(even_low, pixel(even, x, y, 1));
            even_high = std::max(even_high, pixel(even, x, y, 1));
            low = std::min(low, pixel(gathered, x, y, 1));
            high = std::max(high, pixel(gathered, x, y, 1));
        }
    }
    std::printf("    caustics: still %d to %d, waves %d to %d\n", even_low, even_high, low, high);
    GIANT_CHECK(high - low > even_high - even_low + 30);
    // The sun's shafts, level and toward the sun from 5 m under: light and dark across the picture where there was
    // an even haze, more at 2 than at 1, and than at a third of it (from where the darkest have little left to lose); still water (no waves) gathers none; nor is there any with the sun down.
    frame.underwater.level = 10.0;
    frame.underwater.look.waves = 1.0f;
    frame.view.position = {3.0, 5.0, -7.0};
    frame.view.orientation = quat_from_axis_angle({1.0f, 0.0f, 0.0f}, 0.3f);
    frame.lighting.sun_direction = {0.0f, 0.8f, -0.6f};
    const auto uneven = [&](const std::vector<u8>& with, const std::vector<u8>& without) {
        // (Along each row: how far neighbours eight pixels apart differ in what was added.)
        double sum = 0.0;
        for (u32 y = 0; y < k_h; ++y) {
            for (u32 x = 0; x + 8 < k_w; ++x) {
                sum += std::abs((pixel(with, x, y, 1) - pixel(without, x, y, 1)) - (pixel(with, x + 8, y, 1) - pixel(without, x + 8, y, 1)));
            }
        }
        return sum / (k_h * (k_w - 8));
    };
    const auto haze = draw();
    frame.settings.water_shafts = 0.33f;
    const auto faint = draw();
    frame.settings.water_shafts = 1.0f;
    const auto shafts = draw();
    frame.settings.water_shafts = 2.0f;
    const auto strong = draw();
    frame.underwater.look.waves = 0.0f;
    const auto still = draw();
    frame.settings.water_shafts = 0.0f;
    const auto still_haze = draw();
    frame.underwater.look.waves = 1.0f;
    const Vec3 day = frame.lighting.sun_direction;
    frame.lighting.sun_direction = {0.0f, -0.3f, -0.95f};
    const auto night_haze = draw();
    frame.settings.water_shafts = 2.0f;
    GIANT_CHECK(uneven(draw(), night_haze) == 0.0);
    frame.settings.water_shafts = 0.0f;
    frame.lighting.sun_direction = day;
    // Specks: a few pixels brighter, most as they were.
    frame.underwater.look.waves = 1.0f;
    frame.settings.water_specks = 3.0f;
    const auto specks = draw();
    usize specked = 0;
    for (u32 y = 0; y < k_h; ++y) {
        for (u32 x = 0; x < k_w; ++x) specked += pixel(specks, x, y, 1) > pixel(haze, x, y, 1) + 1 ? usize{1} : usize{0};
    }
    std::printf("    shafts: uneven by %.2f, a third as strong %.2f, twice as strong %.2f, still water %.2f; %zu pixels with a speck\n", uneven(shafts, haze),
                uneven(faint, haze), uneven(strong, haze), uneven(still, still_haze), specked);
    GIANT_CHECK(uneven(shafts, haze) > 1.0 && uneven(shafts, haze) > 1.2 * uneven(faint, haze) && uneven(strong, haze) > uneven(shafts, haze) && uneven(still, still_haze) < 0.1);
    GIANT_CHECK(specked > 3 && specked < k_w * k_h / 4);
    GIANT_CHECK(!device->device_lost() && device->validation_errors() == 0);
    device->destroy(target);
}

GIANT_TEST("water render: d3d12 running water carries its waves; rapids foam; a falling surface leans") {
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
    // A dark floor 30 m down; the water over it at 0.
    std::vector<Instance> instances(1);
    instances[0].mesh = renderer->builtin(BuiltinMesh::plane);
    instances[0].position = {0.0, -30.0, 0.0};
    instances[0].scale = {500.0f, 1.0f, 500.0f};
    std::vector<Material> materials(1);
    materials[0].base_color = {0.05f, 0.05f, 0.05f};
    materials[0].roughness = 0.9f;
    std::vector<WaterVertex> v;
    std::vector<u32> idx;
    square(v, idx, {0.0, 0.0, 0.0}, 200.0);
    FrameInput frame = measured_frame();
    frame.settings.auto_exposure = false;
    frame.settings.bloom = false;
    frame.settings.shadows = false;
    frame.settings.gi = false;
    frame.settings.voxel_world = false;
    frame.settings.physical_sky = false;
    frame.settings.reflections = false;
    frame.settings.screen_space_reflections = false;
    frame.settings.antialiasing = false;
    frame.settings.ambient_occlusion = false;
    frame.settings.contact_shadows = false;
    frame.instances = instances;
    frame.materials = materials;
    frame.water_vertices = v;
    frame.water_indices = idx;
    frame.lighting.background = {0.5f, 0.5f, 0.5f};
    frame.lighting.sun_direction = normalize_or_zero(Vec3{0.6f, 0.8f, 0.0f}); // its glint on the right
    frame.lighting.sun_light = {2.0f, 2.0f, 2.0f};
    frame.lighting.sky_light = {0.5f, 0.5f, 0.5f};
    frame.lighting.ground_light = {0.02f, 0.02f, 0.02f};
    frame.wind.velocity = {3.0f, 0.0f, 1.0f};
    frame.water_seconds = 10.3;
    // Looking down from 15 m, a little forward.
    frame.view.position = {0.0, 15.0, 0.0};
    frame.view.orientation = quat_from_axis_angle({1.0f, 0.0f, 0.0f}, -1.3f);
    const auto draw = [&] {
        for (int i = 0; i < 6; ++i) {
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
    const auto green = [](const std::vector<u8>& image, u32 x, u32 y) {
        const usize i = (static_cast<usize>(y) * k_w + x) * 4 + 1;
        return i < image.size() ? static_cast<int>(image[i]) : -1000;
    };
    const auto differing = [&](const std::vector<u8>& a, const std::vector<u8>& b) {
        usize n = 0;
        for (u32 y = 0; y < k_h; ++y) {
            for (u32 x = 0; x < k_w; ++x) n += std::abs(green(a, x, y) - green(b, x, y)) > 2 ? usize{1} : usize{0};
        }
        return n;
    };
    const auto still = draw();
    frame.water_seconds = 10.4;
    const auto still_later = draw();
    // Running at 3 m/s: a tenth of a second on, its waves have moved further
    // (carried 0.3 m) than still water's.
    for (WaterVertex& w : v) {
        w.flow_x = 0.0f;
        w.flow_z = 3.0f;
    }
    const auto running_later = draw();
    frame.water_seconds = 10.3;
    const auto running = draw();
    // In rapids: foam breaks out.
    for (WaterVertex& w : v) w.rapids = 1.0f;
    const auto white = draw();
    usize bright = 0;
    for (u32 y = 0; y < k_h; ++y) {
        for (u32 x = 0; x < k_w; ++x) bright += green(white, x, y) > green(running, x, y) + 40 ? usize{1} : usize{0};
    }
    // Its foam is broken up by where it lies, sky or no sky (this scene has none): with the waves left out, so
    // that every crest is the same, half-white rapids are still patches of white and of clear water.
    // (The place was the sky's alone: with no sky the foam was the waves' crests and nothing else, a grid of
    // white dots down every river of a new scene, and one flat sheet with the waves left out: PC water_place3.)
    for (WaterVertex& w : v) w.rapids = 0.5f;
    frame.settings.water_parts_off = 2;
    const auto patched = draw();
    frame.settings.water_parts_off = 0;
    int darkest = 255, brightest = 0;
    for (u32 y = 0; y < k_h; ++y) {
        for (u32 x = 0; x < k_w; ++x) {
            darkest = std::min(darkest, green(patched, x, y));
            brightest = std::max(brightest, green(patched, x, y));
        }
    }
    usize patches = 0;
    for (u32 y = 0; y < k_h; ++y) {
        for (u32 x = 0; x < k_w; ++x) patches += green(patched, x, y) > (darkest + brightest) / 2 ? usize{1} : usize{0};
    }
    // (Patches, not one smooth slope of light across the picture: neighbours that differ.)
    usize edges = 0;
    for (u32 y = 0; y < k_h; ++y) {
        for (u32 x = 0; x + 1 < k_w; ++x) edges += std::abs(green(patched, x, y) - green(patched, x + 1, y)) > 15 ? usize{1} : usize{0};
    }
    std::printf("    with no sky and no waves, half-white rapids run from %d to %d, %zu pixels the brighter half, %zu edges\n", darkest, brightest,
                patches, edges);
    GIANT_CHECK(brightest - darkest > 40 && patches > k_w * k_h / 20 && patches < k_w * k_h * 19 / 20 && edges > 60);
    // On a river's own course (across, the square's 200 m are told as the most a course has) its foam is drawn
    // through the foam's pictures, or through the pattern worked out with RenderSettings::water_foam_pictures off.
    // From 3 m at rapids 0.25 CI's software GPU drew both as flat water (run 52760903460: a few metres of a
    // river are all foam or all clear), so it is looked at from further off and whiter too. The foam must show
    // from 15 m, broken into white and clear, and differ between the two: a river without its foam, or a
    // setting that does nothing, fails here (and prints what all of them showed).
    // (The square is 400 m over a course of 63 m, so little of the pattern is in sight. Run 52888670440: at rapids
    // 0.5 from 15 m 457 pixels white through the pictures and 454 through the pattern, 162 differing.)
    usize shown = 0;
    const auto spread = [&](const std::vector<u8>& image) {
        int low = 255, high = 0;
        for (u32 y = 0; y < k_h; ++y) {
            for (u32 x = 0; x < k_w; ++x) {
                low = std::min(low, green(image, x, y));
                high = std::max(high, green(image, x, y));
            }
        }
        return high - low;
    };
    for (WaterVertex& w : v) {
        w.course_along = static_cast<float>(w.position.z + 100.0);
        w.course_across = w.position.x > 0.0 ? k_water_course_across_most : 0.0f;
        w.course_width = k_water_course_across_most;
    }
    for (const double height : {3.0, 15.0, 40.0}) {
        for (const float rapids : {0.25f, 0.5f, 0.8f}) {
            for (WaterVertex& w : v) w.rapids = rapids;
            frame.view.position = {0.0, height, 0.0};
            const auto pictured = draw();
            frame.settings.water_foam_pictures = false;
            const auto worked_out = draw();
            frame.settings.water_foam_pictures = true;
            const auto pictured_again = draw();
            // The same water with no white in it (still, level, the same waves): what of a picture is over it is foam.
            for (WaterVertex& w : v) w.rapids = 0.0f, w.flow_z = 0.0f;
            const auto clear = draw();
            for (WaterVertex& w : v) w.flow_z = 3.0f;
            const auto foamed = [&](const std::vector<u8>& image) {
                usize n = 0;
                for (u32 y = 0; y < k_h; ++y)
                    for (u32 x = 0; x < k_w; ++x) n += green(image, x, y) > green(clear, x, y) + 40 ? usize{1} : usize{0};
                return n;
            };
            const usize by_pictures = foamed(pictured), by_pattern = foamed(worked_out);
            std::printf("    a river's foam from %.0f m at rapids %.2f, through the pictures and through the pattern: %zu pixels differ; "
                        "from dark to bright %d and %d; white %zu and %zu; the pictures again %zu\n", height, static_cast<double>(rapids),
                        differing(pictured, worked_out), spread(pictured), spread(worked_out), by_pictures, by_pattern, differing(pictured, pictured_again));
            GIANT_CHECK(differing(pictured, pictured_again) == 0);
            const auto broken = [](usize n) { return n > k_w * k_h / 20 && n < k_w * k_h * 19 / 20; };
            if (height == 15.0 && differing(pictured, worked_out) > 50 && broken(by_pictures) && broken(by_pattern)) ++shown;
        }
    }
    GIANT_CHECK(shown > 0);
    // A level river's strands of foam: as much of it halfway from one of the two patterns the current carries to the
    // other as when one shows alone. (Drawn from the two blended, half of it was gone by then and every river's foam
    // faded and came back: PC water_place10.) At 2 m/s, where a river has its strands in full and neither mats of froth
    // nor standing waves yet; on a strip told its course as it lies, a metre a metre. A few metres of a river may have
    // none: sixteen places together.
    double strands[4] = {};
    {
        const std::vector<WaterVertex> before = v;
        frame.settings.water_parts_off = 2; // (no waves: what is over the still water is foam)
        for (WaterVertex& w : v) {
            w.position.x = w.position.x > 0.0 ? 31.5 : -31.5;
            w.course_along = static_cast<float>(w.position.z + 200.0);
            w.course_across = static_cast<float>(w.position.x + 31.5);
            w.course_width = 63.0f;
            w.rapids = 0.0f;
        }
        for (int place = 0; place < 16; ++place) {
            frame.view.position = {-18.0 + 12.0 * (place % 4), 5.0, -150.0 + 20.0 * place};
            for (WaterVertex& w : v) w.flow_z = 0.0f;
            const auto clear = draw();
            for (WaterVertex& w : v) w.flow_z = 2.0f;
            for (int when = 0; when < 4; ++when) {
                frame.water_seconds = 12.0 + 1.5 * when; // (one pattern, halfway, the other, halfway)
                const auto run = draw();
                for (u32 y = 0; y < k_h; ++y)
                    for (u32 x = 0; x < k_w; ++x) strands[when] += std::max(0, green(run, x, y) - green(clear, x, y));
            }
        }
        v = before;
    }
    frame.water_seconds = 10.3;
    frame.settings.water_parts_off = 0;
    std::printf("    strands of foam on a level river, sixteen places: %.0f of one pattern, %.0f halfway, %.0f of the other, %.0f halfway\n",
                strands[0], strands[1], strands[2], strands[3]);
    GIANT_CHECK(strands[0] + strands[2] > 4000.0 && strands[1] + strands[3] > 0.6 * (strands[0] + strands[2]));
    // Leaves and twigs on a slow river (no foam at its speed), from a metre up: none at a litter of 0, some at 1;
    // and followed down the river at its own speed they are the same ones, the river's place seen through them
    // another (left where the eye was, they have gone by).
    {
        const std::vector<WaterVertex> before = v;
        const DVec3 eyes = frame.view.position;
        const Quat looked = frame.view.orientation;
        frame.view.orientation = quat_from_axis_angle({1.0f, 0.0f, 0.0f}, -1.5707f);
        frame.settings.water_parts_off = 2;
        for (WaterVertex& w : v) {
            w.position.x = w.position.x > 0.0 ? 31.5 : -31.5;
            w.course_along = static_cast<float>(w.position.z + 200.0);
            w.course_across = static_cast<float>(w.position.x + 31.5);
            w.course_width = 63.0f;
            w.rapids = 0.0f;
            w.flow_z = 0.4f;
            w.look = 0;
        }
        std::vector<WaterLook> littered(1);
        littered[0].flow = 0.4f;
        const auto kept_looks = frame.water_looks;
        frame.water_looks = littered;
        const auto leaves = [&](double z, double seconds, double x) {
            frame.view.position = {x, 1.0, z};
            frame.water_seconds = seconds;
            littered[0].litter = 0.0f;
            const auto bare = draw();
            littered[0].litter = 1.0f;
            const auto some = draw();
            std::vector<int> over(usize{k_w} * k_h);
            for (u32 y = 0; y < k_h; ++y)
                for (u32 x_at = 0; x_at < k_w; ++x_at) over[static_cast<usize>(y) * k_w + x_at] = green(some, x_at, y) - green(bare, x_at, y);
            return over;
        };
        double shown_by = 0.0, followed = 0.0, left = 0.0;
        for (int place = 0; place < 12; ++place) {
            const double x = -20.0 + 3.3 * place, z = -60.0 + 9.7 * place;
            const auto now = leaves(z, 100.0, x), with = leaves(z + 2.0, 105.0, x), behind = leaves(z, 105.0, x);
            for (usize i = 0; i < now.size(); ++i) {
                shown_by += std::abs(now[i]);
                followed += std::abs(now[i] - with[i]);
                left += std::abs(now[i] - behind[i]);
            }
        }
        std::printf("    leaves on a slow river, twelve places: %.0f over the bare water; five seconds on %.0f apart followed, %.0f left behind\n",
                    shown_by, followed, left);
        GIANT_CHECK(shown_by > 2000.0 && followed < 0.7 * left);
        v = before;
        frame.water_looks = kept_looks;
        frame.view.position = eyes;
        frame.view.orientation = looked;
        frame.water_seconds = 10.3;
        frame.settings.water_parts_off = 0;
    }
    // A wake drawn where it lies in the world, from either square: tilted or foaming over one half of a square,
    // the picture changes on that side of the view (which stands at a corner where the squares repeat, off from
    // 0) and nowhere else; past the squares' edge nothing.
    {
        const auto half = [](bool by_z, float slope, float foam) {
            std::vector<u16> field(usize{k_water_wake_samples} * 4, u16{0});
            const auto bits = [](float f) { return f == 0.0f ? u16{0} : static_cast<u16>((std::bit_cast<u32>(f) - 0x38000000u) >> 13); };
            usize from = 0;
            for (u32 side = k_water_wake_size; side > 0; side /= 2) {
                for (u32 j = 0; j < side; ++j) {
                    for (u32 i = 0; i < side; ++i) {
                        if ((by_z ? j : i) >= side / 2) continue;
                        field[from + (static_cast<usize>(j) * side + i) * 4] = bits(slope);
                        field[from + (static_cast<usize>(j) * side + i) * 4 + 2] = bits(foam);
                    }
                }
                from += static_cast<usize>(side) * side * 4;
            }
            return field;
        };
        const DVec3 eyes = frame.view.position;
        frame.view.position = {-80.0, 5.0, -160.0};
        frame.water_wakes.sides = {40.0f, 80.0f};
        frame.water_wakes.centre_x = frame.view.position.x;
        frame.water_wakes.centre_z = frame.view.position.z;
        const auto calm = draw();
        const std::vector<u16> none(usize{k_water_wake_samples} * 4, u16{0});
        // How far apart from the calm picture on each side of its middle: left, right, top, bottom.
        const auto apart = [&](const auto& shot) {
            std::array<double, 4> sum{};
            for (u32 y = 0; y < k_h; ++y) {
                for (u32 x = 0; x < k_w; ++x) {
                    const double off = std::abs(green(shot, x, y) - green(calm, x, y));
                    if (x + 4 < k_w / 2) sum[0] += off;
                    if (x > k_w / 2 + 4) sum[1] += off;
                    if (y + 4 < k_h / 2) sum[2] += off;
                    if (y > k_h / 2 + 4) sum[3] += off;
                }
            }
            return sum;
        };
        for (int kind = 0; kind < 8; ++kind) {
            const bool by_z = (kind & 1) != 0, coarse = (kind & 2) != 0, foaming = (kind & 4) != 0;
            const std::vector<u16> field = half(by_z, foaming ? 0.0f : 0.3f, foaming ? 0.9f : 0.0f);
            if (coarse) frame.water_wakes.field = {none, field};
            else frame.water_wakes.field = {field, none};
            // (The coarser alone: where the finer square lies its foam is all there is.)
            frame.water_wakes.sides[0] = coarse ? 1.0f : 40.0f;
            ++frame.water_wakes.version;
            const std::array<double, 4> sum = apart(draw());
            const double a = sum[by_z ? 2 : 0], c = sum[by_z ? 3 : 1];
            std::printf("    a wake over half the view (%s, the %s square, %s): %.0f and %.0f\n", by_z ? "z" : "x", coarse ? "coarser" : "finer",
                        foaming ? "foam" : "tilted", a, c);
            GIANT_CHECK(std::max(a, c) > 1000.0 && std::min(a, c) < 0.05 * std::max(a, c));
        }
        frame.water_wakes.centre_x += 1000.0; // (the squares stand elsewhere)
        const std::array<double, 4> away = apart(draw());
        GIANT_CHECK(away[0] + away[1] + away[2] + away[3] == 0.0);
        frame.water_wakes = {};
        frame.view.position = eyes;
    }
    for (WaterVertex& w : v) {
        w.course_along = -1.0f;
        w.course_across = 0.0f;
        w.course_width = 0.0f;
        w.rapids = 0.5f;
    }
    frame.view.position = {0.0, 15.0, 0.0};
    // Calm again, its slope falling 1 m in 10 towards +x: lit as it leans.
    for (WaterVertex& w : v) {
        w.flow_z = 0.0f;
        w.rapids = 0.0f;
        w.slope_x = -0.1f;
    }
    const auto leaning = draw();
    const usize still_moved = differing(still, still_later);
    const usize moved = differing(running, running_later);
    const usize leaned = differing(still, leaning);
    std::printf("    in a tenth of a second still water differs at %zu pixels, running at %zu; rapids foam at %zu, "
                "leaning differs at %zu\n", still_moved, moved, bright, leaned);
    GIANT_CHECK(moved > still_moved + 100 && bright > 64 && leaned > 256);
    // A rock standing in the running water under the view's middle parts it: the picture changes round it.
    // One far out of sight changes nothing; and with both, the near one still does (the far one widens the
    // circle round all of them that a pixel must be in to read any).
    for (WaterVertex& w : v) {
        w.flow_z = 3.0f;
        w.slope_x = 0.0f;
    }
    std::vector<WaterObstacle> rocks(1);
    rocks[0].position = {0.0, 0.0, -4.0};
    rocks[0].radius = 1.5f;
    rocks[0].flow_z = 3.0f;
    frame.water_obstacles = rocks;
    const auto parted = draw();
    rocks[0].position = {0.0, 0.0, -4000.0};
    const auto parted_far = draw();
    rocks.resize(2);
    rocks[1] = rocks[0];
    rocks[0].position = {0.0, 0.0, -4.0};
    frame.water_obstacles = rocks;
    const auto parted_both = draw();
    frame.water_obstacles = {};
    std::printf("    a rock in the current changes %zu pixels, one 4 km off %zu, both %zu\n", differing(running, parted),
                differing(running, parted_far), differing(running, parted_both));
    GIANT_CHECK(differing(running, parted) > 8 && differing(running, parted_far) == 0);
    GIANT_CHECK(differing(parted, parted_both) == 0);
    // Riding a swell as a river's plume does, thinned out to nothing: what lies under it as if it were not
    // there; half thinned out, its white is between that and its own.
    for (WaterVertex& w : v) {
        w.flow_z = 0.0f;
        w.rapids = 1.0f;
        w.swell = true;
    }
    const auto whole = draw();
    for (WaterVertex& w : v) w.thinned = 0.5f;
    const auto half = draw();
    for (WaterVertex& w : v) w.thinned = 1.0f;
    const auto gone = draw();
    frame.water_vertices = {};
    frame.water_indices = {};
    const auto none = draw();
    const u32 mx = k_w / 2, my = k_h / 2;
    double sums[3] = {};
    for (u32 y = 0; y < k_h; ++y) {
        for (u32 x = 0; x < k_w; ++x) {
            sums[0] += green(whole, x, y);
            sums[1] += green(half, x, y);
            sums[2] += green(none, x, y);
        }
    }
    std::printf("    a plume whole %.0f, half thinned out %.0f, none of it %.0f; thinned out it differs from none at %zu (middle %d, %d)\n",
                sums[0], sums[1], sums[2], differing(gone, none), green(gone, mx, my), green(none, mx, my));
    GIANT_CHECK(differing(gone, none) == 0);
    GIANT_CHECK(sums[0] > sums[1] && sums[1] > sums[2]);
    GIANT_CHECK(!device->device_lost() && device->validation_errors() == 0);
    device->destroy(target);
}

GIANT_TEST("water render: d3d12 a fall's sheet goes over its lip whole and breaks into strands lower down, what is behind showing between them, falling with the clock") {
    rhi::DeviceDesc desc;
    desc.backend = rhi::Backend::d3d12;
    desc.software_adapter = true;
    desc.debug_layer = true;
    auto device = rhi::create_device(desc);
    if (device == nullptr) return; // not on Windows
    auto renderer = Renderer::create(*device);
    GIANT_CHECK(renderer != nullptr);
    if (renderer == nullptr) return;
    constexpr u32 k_w = 128, k_h = 128;
    rhi::TextureDesc target_desc;
    target_desc.width = k_w;
    target_desc.height = k_h;
    target_desc.format = rhi::Format::rgba8_srgb;
    target_desc.usage = rhi::TextureUsage::render_target;
    const rhi::TextureHandle target = device->create_texture(target_desc);
    // A dark floor far below; the sheet a wall 8 m wide and 6 m high, falling towards the camera 7 m off.
    std::vector<Instance> instances(1);
    instances[0].mesh = renderer->builtin(BuiltinMesh::plane);
    instances[0].position = {0.0, -30.0, 0.0};
    instances[0].scale = {500.0f, 1.0f, 500.0f};
    std::vector<Material> materials(1);
    materials[0].base_color = {0.05f, 0.05f, 0.05f};
    materials[0].roughness = 0.9f;
    std::vector<WaterVertex> v;
    std::vector<u32> idx;
    constexpr u32 k_rows = 12;
    const double whole = std::sqrt(2.0 * 6.0 / 9.81);
    for (u32 k = 0; k <= k_rows; ++k) {
        const double time = whole * k / k_rows;
        for (const bool left : {true, false}) {
            WaterVertex w;
            w.position = {left ? -4.0 : 4.0, 6.0 - 0.5 * 9.81 * time * time, 0.02 * k};
            w.rapids = 1.0f;
            w.slope_z = -10.0f;
            w.fall_time = static_cast<float>(time);
            w.fall_across = left ? 0.0f : 8.0f;
            w.fall_width = 8.0f;
            v.push_back(w);
        }
    }
    for (u32 k = 0; k < k_rows; ++k) {
        const u32 at = 2 * k;
        idx.insert(idx.end(), {at, at + 2, at + 1, at + 1, at + 2, at + 3});
    }
    FrameInput frame = measured_frame();
    frame.settings.auto_exposure = false;
    frame.settings.bloom = false;
    frame.settings.shadows = false;
    frame.settings.gi = false;
    frame.settings.voxel_world = false;
    frame.settings.physical_sky = false;
    frame.settings.reflections = false;
    frame.settings.screen_space_reflections = false;
    frame.settings.antialiasing = false;
    frame.settings.ambient_occlusion = false;
    frame.settings.contact_shadows = false;
    frame.instances = instances;
    frame.materials = materials;
    frame.lighting.background = {0.5f, 0.5f, 0.5f};
    frame.lighting.sun_direction = normalize_or_zero(Vec3{0.3f, 0.8f, 0.5f});
    frame.lighting.sun_light = {2.0f, 2.0f, 2.0f};
    frame.lighting.sky_light = {0.5f, 0.5f, 0.5f};
    frame.lighting.ground_light = {0.02f, 0.02f, 0.02f};
    frame.water_seconds = 10.3;
    frame.view.position = {0.0, 3.03, 7.0}; // (the lip between two rows of pixels, not on one's middle)
    const auto draw = [&] {
        for (int i = 0; i < 6; ++i) {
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
    const auto differs = [](const std::vector<u8>& a, const std::vector<u8>& b, u32 x, u32 y) {
        const usize i = (static_cast<usize>(y) * k_w + x) * 4;
        if (i + 2 >= a.size() || i + 2 >= b.size()) return false;
        return std::abs(a[i] - b[i]) > 2 || std::abs(a[i + 1] - b[i + 1]) > 2 || std::abs(a[i + 2] - b[i + 2]) > 2;
    };
    const auto bare = draw(); // (no water)
    frame.water_vertices = v;
    frame.water_indices = idx;
    const auto fall = draw();
    frame.water_seconds = 10.5;
    const auto later = draw();
    // Where the sheet shows at all: its box on the screen.
    u32 x0 = k_w, x1 = 0, y0 = k_h, y1 = 0;
    for (u32 y = 0; y < k_h; ++y) {
        for (u32 x = 0; x < k_w; ++x) {
            if (!differs(fall, bare, x, y)) continue;
            x0 = std::min(x0, x);
            x1 = std::max(x1, x);
            y0 = std::min(y0, y);
            y1 = std::max(y1, y);
        }
    }
    GIANT_CHECK(x1 > x0 + 40 && y1 > y0 + 30);
    if (!(x1 > x0 + 40 && y1 > y0 + 30)) {
        device->destroy(target);
        return;
    }
    // At the lip (its first whole row of pixels: some 0.14 s fallen, hardly broken yet) all of its
    // width is water; over its lower half strands and gaps, the bare view showing between them; and a
    // fifth of a second on the strands have fallen (the lower half differs). (The box's outermost
    // columns left out: the sheet's foot, nearer the camera, is drawn wider than its lip.)
    const auto share = [&](const std::vector<u8>& a, const std::vector<u8>& b, u32 from, u32 to) {
        usize n = 0, of = 0;
        for (u32 y = from; y <= to; ++y) {
            for (u32 x = x0 + 3; x + 3 <= x1; ++x) {
                ++of;
                n += differs(a, b, x, y) ? usize{1} : usize{0};
            }
        }
        return of > 0 ? static_cast<double>(n) / static_cast<double>(of) : 0.0;
    };
    const u32 half = (y0 + y1) / 2;
    const double lip = share(fall, bare, y0 + 1, y0 + 1);
    const double low = share(fall, bare, half, y1);
    const double moved = share(fall, later, half, y1);
    // How much of the lower half is mostly water: at least half as much light over the bare view as its whitest
    // twentieth. (Between the strands hang threads and drops: nearly every pixel there holds a trace of water.)
    const auto light = [](const std::vector<u8>& a, usize i) { return i < a.size() ? std::pow(static_cast<double>(a[i]) / 255.0, 2.2) : 0.0; };
    std::vector<double> gains;
    for (u32 y = half; y <= y1; ++y) {
        for (u32 x = x0 + 3; x + 3 <= x1; ++x) {
            const usize i = (static_cast<usize>(y) * k_w + x) * 4 + 1;
            gains.push_back(std::abs(light(fall, i) - light(bare, i)));
        }
    }
    std::sort(gains.begin(), gains.end());
    const double white = gains[gains.size() - 1 - gains.size() / 20];
    const double solid = static_cast<double>(gains.end() - std::lower_bound(gains.begin(), gains.end(), 0.5 * white)) / static_cast<double>(gains.size());
    std::printf("    the sheet's box %u..%u x %u..%u: water over %.2f of it under the lip, %.2f of its lower half, "
                "mostly water over %.2f of that; 0.2 s on %.2f of the lower half differs\n", x0, x1, y0, y1, lip, low, solid, moved);
    GIANT_CHECK(lip > 0.85 && low > 0.1 && moved > 0.08);
    GIANT_CHECK(white > 0.05 && solid > 0.1 && solid < 0.8);
    GIANT_CHECK(!device->device_lost() && device->validation_errors() == 0);
    device->destroy(target);
}

GIANT_TEST("water render: lily pads ask for the ground's heights with no sea there; without them nothing does (null device)") {
    rhi::DeviceDesc desc;
    desc.backend = rhi::Backend::null;
    auto device = rhi::create_device(desc);
    auto renderer = Renderer::create(*device);
    GIANT_CHECK(renderer != nullptr);
    if (renderer == nullptr) return;
    rhi::TextureDesc target_desc;
    target_desc.width = 32;
    target_desc.height = 32;
    target_desc.format = rhi::Format::rgba8_srgb;
    target_desc.usage = rhi::TextureUsage::render_target;
    const rhi::TextureHandle target = device->create_texture(target_desc);
    renderer->set_foliage_ground_grid(64.0, 2);
    GIANT_CHECK(renderer->set_foliage_heights(0, 0, std::vector<float>(4, -1.0f)));
    std::vector<WaterVertex> v;
    std::vector<u32> idx;
    square(v, idx, {0.0, 0.0, 0.0}, 50.0);
    std::vector<WaterLook> looks(2);
    FrameInput frame = measured_frame();
    frame.water_vertices = v;
    frame.water_indices = idx;
    frame.water_looks = looks;
    frame.view.position = {5.0, 3.0, 5.0};
    const auto grounded = [&] {
        rhi::CommandList* cmd = device->begin_frame(nullptr);
        GIANT_CHECK(cmd != nullptr);
        if (cmd != nullptr) {
            renderer->render(*cmd, target, frame);
            device->end_frame();
        }
        return renderer->last_stats().water_ground;
    };
    GIANT_CHECK(!grounded());
    looks[1].lilies = 0.5f;
    GIANT_CHECK(grounded() && !renderer->last_stats().water_bed);
    frame.settings.water_shoaling = false;
    frame.settings.water_breakers = false;
    GIANT_CHECK(grounded());
    looks[1].lilies = 0.0f;
    GIANT_CHECK(!grounded());
    device->destroy(target);
}

GIANT_TEST("water render: d3d12 lily pads lie on a lake's shallows, not its deeps; plankton glows by night where a wake is") {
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
    std::vector<Instance> instances(1);
    instances[0].mesh = renderer->builtin(BuiltinMesh::plane);
    instances[0].position = {0.0, -8.0, 0.0};
    instances[0].scale = {500.0f, 1.0f, 500.0f};
    std::vector<Material> materials(1);
    materials[0].base_color = {0.05f, 0.05f, 0.05f};
    std::vector<WaterVertex> v;
    std::vector<u32> idx;
    square(v, idx, {0.0, 0.0, 0.0}, 60.0);
    std::vector<WaterLook> looks(1);
    looks[0].waves = 0.0f;
    FrameInput frame = measured_frame();
    frame.settings.auto_exposure = false;
    frame.settings.bloom = false;
    frame.settings.shadows = false;
    frame.settings.gi = false;
    frame.settings.voxel_world = false;
    frame.settings.physical_sky = false;
    frame.settings.reflections = false;
    frame.settings.screen_space_reflections = false;
    frame.settings.antialiasing = false;
    frame.settings.ambient_occlusion = false;
    frame.settings.contact_shadows = false;
    frame.instances = instances;
    frame.materials = materials;
    frame.water_vertices = v;
    frame.water_indices = idx;
    frame.water_looks = looks;
    frame.water_seconds = 10.0;
    frame.view.orientation = quat_from_axis_angle({1.0f, 0.0f, 0.0f}, -1.5707f);
    renderer->set_foliage_ground_grid(64.0, 2);
    const auto ground = [&](float height) {
        for (i32 z = -2; z <= 1; ++z) {
            for (i32 x = -2; x <= 1; ++x) GIANT_CHECK(renderer->set_foliage_heights(x, z, std::vector<float>(4, height)));
        }
    };
    const auto draw = [&] {
        for (int i = 0; i < 6; ++i) {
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
    // How many pixels differ, over nine places of the lake.
    const auto padded = [&] {
        usize n = 0;
        for (int place = 0; place < 9; ++place) {
            frame.view.position = {-20.0 + 20.0 * (place % 3), 4.0, -20.0 + 20.0 * (place / 3)};
            looks[0].lilies = 0.0f;
            const auto bare = draw();
            looks[0].lilies = 1.0f;
            const auto some = draw();
            for (usize i = 1; i < std::min(bare.size(), some.size()); i += 4) n += std::abs(static_cast<int>(bare[i]) - static_cast<int>(some[i])) > 6 ? 1u : 0u;
        }
        return n;
    };
    ground(-1.0f);
    const usize shallow = padded();
    looks[0].level = 3.0; // (the lake's own level elsewhere: this is what it flooded)
    const usize flooded = padded();
    looks[0].level = 0.0;
    ground(-6.0f);
    const usize deep = padded();
    std::printf("    lily pads over nine places: %zu pixels a metre deep, %zu six metres deep, %zu on what the lake floods\n", shallow, deep, flooded);
    GIANT_CHECK(shallow > 9u * k_w * k_h / 50u && deep == 0 && flooded == 0);
    // Plankton: with a wake foaming over all the water in sight, brighter and bluer at night; by day as good as
    // the same.
    looks[0].lilies = 0.0f;
    frame.view.position = {0.0, 4.0, 0.0};
    std::vector<u16> field(usize{k_water_wake_samples} * 4, u16{0});
    for (usize i = 2; i < field.size(); i += 4) field[i] = u16{0x3800}; // (half)
    frame.water_wakes.sides = {40.0f, 80.0f};
    frame.water_wakes.field[0] = field;
    frame.water_wakes.field[1] = field;
    ++frame.water_wakes.version;
    double brightest = 0.0, dimmest = 0.0;
    const auto brighter = [&] {
        looks[0].plankton = 0.0f;
        const auto plain = draw();
        looks[0].plankton = 1.0f;
        const auto glowing = draw();
        std::array<double, 2> more{};
        brightest = 0.0, dimmest = 255.0;
        for (usize i = 0; i + 2 < std::min(plain.size(), glowing.size()); i += 4) {
            more[0] += static_cast<double>(glowing[i]) - static_cast<double>(plain[i]);
            const double blue = static_cast<double>(glowing[i + 2]) - static_cast<double>(plain[i + 2]);
            more[1] += blue;
            brightest = std::max(brightest, blue);
            dimmest = std::min(dimmest, blue);
        }
        return more;
    };
    frame.lighting.sun_direction = {0.0f, 1.0f, 0.0f};
    frame.lighting.sun_light = {3.0f, 3.0f, 3.0f};
    const auto day = brighter();
    frame.lighting.sun_light = {0.0f, 0.0f, 0.0f};
    frame.lighting.sky_light = {0.002f, 0.002f, 0.003f};
    const auto night = brighter();
    std::printf("    plankton in a wake: %.0f red and %.0f blue more by night, %.0f and %.0f by day; by night from %.0f to %.0f a pixel\n",
                night[0], night[1], day[0], day[1], dimmest, brightest);
    GIANT_CHECK(night[1] > 10000.0 && night[1] > 2.0 * night[0] && std::abs(day[1]) < 0.05 * night[1]);
    // (In clouds: under an even wake no even glow. And from close by, where a spark is wider than a pixel, sparks.)
    GIANT_CHECK(brightest > 3.0 * std::max(dimmest, 1.0));
    const double clouds = brightest;
    frame.view.position = {0.0, 0.5, 0.0};
    brighter();
    std::printf("    from half a metre up at most %.0f a pixel\n", brightest);
    GIANT_CHECK(brightest > 1.5 * clouds);
    device->destroy(target);
}

GIANT_TEST("water render: d3d12 surf runs in and breaks where the bed shelves, not over a level one") {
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
    // A dark bed shelving 5 cm a metre, a metre under the water below the camera.
    std::vector<Instance> instances(1);
    instances[0].mesh = renderer->builtin(BuiltinMesh::plane);
    instances[0].position = {0.0, -1.0, 0.0};
    instances[0].rotation = quat_from_axis_angle({0.0f, 0.0f, 1.0f}, 0.05f);
    instances[0].scale = {500.0f, 1.0f, 500.0f};
    std::vector<Material> materials(1);
    materials[0].base_color = {0.03f, 0.03f, 0.03f};
    materials[0].roughness = 0.9f;
    std::vector<WaterVertex> v;
    std::vector<u32> idx;
    square(v, idx, {0.0, 0.0, 0.0}, 200.0);
    FrameInput frame = measured_frame();
    frame.settings.auto_exposure = false;
    frame.settings.bloom = false;
    frame.settings.shadows = false;
    frame.settings.gi = false;
    frame.settings.voxel_world = false;
    frame.settings.physical_sky = false;
    frame.settings.reflections = false;
    frame.settings.screen_space_reflections = false;
    frame.settings.antialiasing = false;
    frame.settings.ambient_occlusion = false;
    frame.settings.contact_shadows = false;
    frame.instances = instances;
    frame.materials = materials;
    frame.water_vertices = v;
    frame.water_indices = idx;
    frame.lighting.background = {0.5f, 0.5f, 0.5f};
    frame.lighting.sun_direction = normalize_or_zero(Vec3{0.95f, 0.31f, 0.0f}); // low: its glint off the screen
    frame.lighting.sun_light = {2.0f, 2.0f, 2.0f};
    frame.lighting.sky_light = {0.5f, 0.5f, 0.5f};
    frame.lighting.ground_light = {0.02f, 0.02f, 0.02f};
    frame.wind.velocity = {10.0f, 0.0f, 0.0f};
    frame.view.position = {0.0, 10.0, 0.0};
    frame.view.orientation = quat_from_axis_angle({1.0f, 0.0f, 0.0f}, -1.5707963f);
    const auto draw = [&] {
        for (int i = 0; i < 6; ++i) {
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
    const auto green = [](const std::vector<u8>& image, u32 x, u32 y) {
        const usize i = (static_cast<usize>(y) * k_w + x) * 4 + 1;
        return i < image.size() ? static_cast<int>(image[i]) : -1000;
    };
    const auto brighter = [&](const std::vector<u8>& a, const std::vector<u8>& b) {
        usize n = 0;
        for (u32 y = 0; y < k_h; ++y) {
            for (u32 x = 0; x < k_w; ++x) n += green(a, x, y) > green(b, x, y) + 30 ? usize{1} : usize{0};
        }
        return n;
    };
    // The band of surf at a metre deep breaking at the start of a wave's
    // run, half a run on between two there (the shallower and deeper
    // water then in theirs).
    frame.water_seconds = 12.0;
    const auto breaking = draw();
    frame.water_seconds = 15.0;
    const auto between = draw();
    // A calm: it only laps.
    frame.water_seconds = 12.0;
    frame.wind.velocity = {0.5f, 0.0f, 0.0f};
    const auto lapping = draw();
    // Over a level bed a metre down: no surf (a pool's water does not run in).
    frame.wind.velocity = {10.0f, 0.0f, 0.0f};
    instances[0].rotation = Quat{};
    const auto level = draw();
    // Running water over the shelving bed (a river's, a metre a second: under what foams of
    // itself): no surf runs in to its banks, at the start of a wave's run as between two.
    instances[0].rotation = quat_from_axis_angle({0.0f, 0.0f, 1.0f}, 0.05f);
    for (WaterVertex& w : v) w.flow_z = 1.0f;
    frame.water_vertices = v;
    const auto running_breaking = draw();
    frame.water_seconds = 15.0;
    const auto running_between = draw();
    const usize surf = brighter(breaking, between);
    const usize calm = brighter(breaking, lapping);
    const usize pool = brighter(level, between);
    const usize running = brighter(running_breaking, running_between);
    std::printf("    surf: breaking brighter than between waves at %zu pixels, than a calm's at %zu; over a level bed %zu; "
                "on running water %zu\n",
                surf, calm, pool, running);
    GIANT_CHECK(surf > 400 && calm > 400 && pool < 16);
    GIANT_CHECK(running * 4 < surf);
    GIANT_CHECK(!device->device_lost() && device->validation_errors() == 0);
    device->destroy(target);
}

GIANT_TEST("water render: the swell is the caller's at a place whatever the camera; sea vertices marked; bad waves left out") {
    std::array<SwellWave, k_swell_waves> swell{};
    swell[0] = {0.6f, 0.8f, 0.1f, 1.5f, 0.4f};
    swell[1] = {std::nanf(""), 0.0f, 0.2f, 1.0f, 0.0f}; // bad: left out
    swell[2] = {-1.0f, 0.0f, 0.05f, 0.7f, 2.0f};
    swell[3] = {0.0f, 0.0f, 0.3f, 0.5f, 0.0f}; // no direction: left out
    // The caller's sum (world::swell_at's), in world coordinates.
    const auto caller = [&](double x, double z, double t) {
        double h = 0.0;
        for (const SwellWave& w : {swell[0], swell[2]}) {
            const double k = w.k;
            h += w.amplitude * std::sin(k * (w.dir_x * x + w.dir_z * z) - std::sqrt(9.81 * k) * t + w.phase);
        }
        return h;
    };
    for (const DVec3 camera : {DVec3{0.0, 0.0, 0.0}, DVec3{4.0e6, 10.0, -2.5e6}}) {
        const double t = 3.0e5;
        u32 count = 0;
        const auto g = water_swell(swell, t, camera, count);
        GIANT_CHECK(count == 2);
        for (const auto& [dx, dz] : {std::pair{0.0, 0.0}, std::pair{37.0, -12.0}, std::pair{-150.0, 400.0}}) {
            double h = 0.0;
            for (u32 i = 0; i < count; ++i) {
                // As the GPU works it out (floats, camera-relative).
                h += g[i].amplitude * std::sin(static_cast<float>(g[i].k * (g[i].dir_x * static_cast<float>(dx) +
                                                                           g[i].dir_z * static_cast<float>(dz)) +
                                                                  g[i].phase));
                GIANT_CHECK(g[i].phase >= 0.0f && g[i].phase < 6.2832f);
            }
            GIANT_CHECK(std::fabs(h - caller(camera.x + dx, camera.z + dz, t)) < 2e-3);
        }
    }
    u32 none = 7;
    water_swell(std::array<SwellWave, k_swell_waves>{}, 1.0, {}, none);
    GIANT_CHECK(none == 0);
    // A sea's vertex carries the swell bit over its look.
    std::vector<WaterVertex> v(3);
    v[1].swell = true;
    v[1].look = 1;
    const std::vector<WaterLook> looks(2);
    const std::vector<u32> idx{0, 1, 2};
    const WaterBatch b = pack_water(v, idx, looks, {});
    GIANT_CHECK(b.vertices[0].look == 0 && b.vertices[1].look == (1u | k_water_swell_bit));
    v[1].look = 99; // (past the looks: the default's, still marked)
    GIANT_CHECK(pack_water(v, idx, looks, {}).vertices[1].look == (2u | k_water_swell_bit));
}

GIANT_TEST("water render: d3d12 the sea rises with the swell over the horizon; the camera in a trough's crest is under it") {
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
    // A white floor 8 m under the still sea.
    std::vector<Instance> instances(1);
    instances[0].mesh = renderer->builtin(BuiltinMesh::plane);
    instances[0].position = {0.0, -8.0, 0.0};
    instances[0].scale = {2000.0f, 1.0f, 2000.0f};
    instances[0].always_mesh = true;
    std::vector<Material> materials(1);
    materials[0].base_color = {0.8f, 0.8f, 0.8f};
    materials[0].roughness = 0.9f;
    FrameInput frame = measured_frame();
    frame.settings.auto_exposure = false;
    frame.settings.bloom = false;
    frame.settings.shadows = false;
    frame.settings.gi = false;
    frame.settings.voxel_world = false;
    frame.settings.physical_sky = false;
    frame.settings.reflections = false;
    frame.settings.screen_space_reflections = false;
    frame.settings.antialiasing = false;
    frame.settings.ambient_occlusion = false;
    frame.settings.contact_shadows = false;
    frame.instances = instances;
    frame.materials = materials;
    frame.lighting.background = {0.9f, 0.9f, 0.9f};
    frame.lighting.sun_direction = {0.0f, 1.0f, 0.0f};
    frame.lighting.sun_light = {2.0f, 2.0f, 2.0f};
    frame.lighting.sky_light = {0.4f, 0.4f, 0.4f};
    frame.lighting.ground_light = {0.02f, 0.02f, 0.02f};
    frame.water_seconds = 0.0;
    const auto draw = [&] {
        for (int i = 0; i < 6; ++i) {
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
    const auto pixel = [](const std::vector<u8>& image, u32 x, u32 y, u32 c) {
        const usize i = (static_cast<usize>(y) * k_w + x) * 4 + c;
        return i < image.size() ? static_cast<int>(image[i]) : -1000;
    };
    // The sea, the renderer's own rings round the camera.
    std::vector<WaterLook> looks(1);
    looks[0].waves = 1.0f;
    const std::vector<SeaSurface> seas{{0.0, 0}};
    frame.seas = seas;
    frame.settings.planar_water = false; // (the sea's own mirror: the mirrored view has its test below)
    frame.water_looks = looks;
    // One wave 60 m long, 2.5 m up and down, its crest 15 m ahead (-z).
    const float k = 6.2831853f / 60.0f;
    SwellWave wave{0.0f, 1.0f, k, 2.5f, 1.5707963f + 15.0f * k};
    // Level, half a metre over the still sea, looking along -z.
    frame.view.position = {0.0, 0.5, 0.0};
    frame.view.orientation = Quat{};
    const auto flat = draw();
    frame.swell[0] = wave;
    const auto swollen = draw();
    GIANT_CHECK(renderer->last_stats().water_triangles == sea_triangles());
    // The crest rises over the horizon (its near face about 10 degrees up
    // from the eye, about 10 rows over the middle), seen from above (a face
    // towards the eye, though looked up at); the sky high up is as it was.
    int crest_change = 0, sky_change = 0;
    for (u32 y = 26; y < 31; ++y) {
        for (u32 c = 0; c < 3; ++c) crest_change = std::max(crest_change, std::abs(pixel(swollen, 32, y, c) - pixel(flat, 32, y, c)));
    }
    for (u32 c = 0; c < 3; ++c) sky_change = std::max(sky_change, std::abs(pixel(swollen, 32, 4, c) - pixel(flat, 32, 4, c)));
    std::printf("    swell: rows over the horizon changed by %d, the sky by %d\n", crest_change, sky_change);
    GIANT_CHECK(crest_change > 10 && sky_change <= 2);
    // The chop: fields that lift the sea a quarter metre everywhere and lean it along z change what is seen
    // of it (the swell off), and no more with water_chop off.
    {
        frame.swell[0] = {};
        std::vector<float> move(static_cast<usize>(k_water_chop_size) * k_water_chop_size * 4, 0.0f);
        std::vector<float> lean(move.size(), 0.0f);
        for (usize i = 0; i < move.size(); i += 4) {
            move[i + 1] = 0.25f;
            lean[i + 1] = 0.4f;
        }
        const std::vector<float> none(move.size(), 0.0f);
        frame.water_chop.move = {move, none, none};
        frame.water_chop.lean = {lean, none, none};
        frame.water_chop.tiles = {97.0f, 17.0f, 3.1f};
        frame.water_chop.version = 1;
        const auto chopped = draw();
        GIANT_CHECK(renderer->last_stats().water_chop);
        frame.settings.water_chop = false;
        const auto unchopped = draw();
        GIANT_CHECK(!renderer->last_stats().water_chop);
        frame.settings.water_chop = true;
        frame.water_chop = {};
        int chop_change = 0, off_change = 0;
        for (u32 y = 34; y < 64; ++y) {
            for (u32 c = 0; c < 3; ++c) {
                chop_change = std::max(chop_change, std::abs(pixel(chopped, 32, y, c) - pixel(flat, 32, y, c)));
                off_change = std::max(off_change, std::abs(pixel(unchopped, 32, y, c) - pixel(flat, 32, y, c)));
            }
        }
        std::printf("    chop: the sea below the horizon changed by %d with the fields, %d with them off\n", chop_change, off_change);
        GIANT_CHECK(chop_change > 6 && off_change <= 2);
        frame.swell[0] = wave;
    }
    // What other water covers of a sea is not drawn (k_water_part_hiding: drawn after all): the picture is the same,
    // over water that lies over it whole, half thinned out, under it at one side, behind the ground, and in the
    // swell's own troughs, from over the sea and level with it.
    {
        std::vector<WaterVertex> v;
        std::vector<u32> idx;
        square(v, idx, {-6.0, 0.3, -14.0}, 6.0);
        square(v, idx, {6.0, 0.3, -14.0}, 5.0);
        for (usize i = 4; i < 8; ++i) v[i].thinned = i % 2 == 0 ? 0.0f : 0.8f;
        square(v, idx, {2.0, -20.0, -30.0}, 6.0); // (under the floor)
        square(v, idx, {0.0, 4.0, -40.0}, 9.0);
        const auto view = frame.view;
        for (const double up : {0.5, 3.0, 14.0}) {
            frame.view.position = {0.0, up, 0.0};
            frame.view.orientation = quat_from_axis_angle({1.0f, 0.0f, 0.0f}, up > 10.0 ? -0.7f : 0.0f);
            const auto alone = draw();
            frame.water_vertices = v;
            frame.water_indices = idx;
            const auto hidden = draw();
            const u32 draws = renderer->last_stats().post_draws;
            frame.settings.water_parts_off = k_water_part_hiding;
            const auto all = draw();
            GIANT_CHECK(renderer->last_stats().post_draws + 1 == draws);
            frame.settings.water_parts_off = 0;
            frame.water_vertices = {};
            frame.water_indices = {};
            int most = 0;
            usize over = 0;
            for (usize i = 0; i < std::min(hidden.size(), all.size()); ++i) {
                most = std::max(most, std::abs(static_cast<int>(hidden[i]) - static_cast<int>(all[i])));
                over += i < alone.size() && std::abs(static_cast<int>(alone[i]) - static_cast<int>(all[i])) > 4 ? 1u : 0u;
            }
            std::printf("    covered sea left out, from %.1f m up: differs by %d at most (other water over %zu bytes)\n", up, most, over);
            GIANT_CHECK(!hidden.empty() && hidden.size() == all.size() && most <= 1 && over > 100); // (156 bytes of it from 0.5 m up, nearly edge on)
        }
        frame.view = view;
    }
    // Shoaling: with the ground's heights given (the foliage's tiles) and standing over the sea's level all
    // round, the swell has died away there and the sea lies as flat as with no swell; with water_shoaling
    // off it swells as over deep water again.
    GIANT_CHECK(!renderer->last_stats().water_bed);
    renderer->set_foliage_ground_grid(64.0, 2);
    for (i32 z = -3; z <= 2; ++z) {
        for (i32 x = -3; x <= 2; ++x) GIANT_CHECK(renderer->set_foliage_heights(x, z, std::vector<float>(4, 1.0f)));
    }
    const auto shoaled = draw();
    GIANT_CHECK(renderer->last_stats().water_bed);
    frame.settings.water_shoaling = false;
    frame.settings.water_breakers = false;
    const auto unshoaled = draw();
    GIANT_CHECK(!renderer->last_stats().water_bed);
    frame.settings.water_shoaling = true;
    frame.settings.water_breakers = true;
    renderer->clear_foliage_ground();
    int shoaled_change = 0, unshoaled_change = 0;
    for (u32 y = 26; y < 31; ++y) {
        for (u32 c = 0; c < 3; ++c) {
            shoaled_change = std::max(shoaled_change, std::abs(pixel(shoaled, 32, y, c) - pixel(flat, 32, y, c)));
            unshoaled_change = std::max(unshoaled_change, std::abs(pixel(unshoaled, 32, y, c) - pixel(flat, 32, y, c)));
        }
    }
    std::printf("    shoaling: rows over the horizon changed by %d over dry ground, %d with it off\n", shoaled_change, unshoaled_change);
    GIANT_CHECK(shoaled_change <= 4 && unshoaled_change > 10);
    // Breakers: over a bed shelving up to a beach 6 m ahead (1 in 20), with no swell, the sea's surface is
    // shaped and foamed by the waves running in; with water_breakers off it lies flat (the foam's bands by the
    // drawn floor's depth are none: it is 8 m down).
    {
        const SwellWave swell_was = frame.swell[0];
        frame.swell[0] = SwellWave{};
        renderer->set_foliage_ground_grid(64.0, 16);
        const auto shore = [&](double wall) { // (the ground standing over the water from `wall` on out to sea)
            for (i32 z = -3; z <= 2; ++z) {
                for (i32 x = -3; x <= 2; ++x) {
                    std::vector<float> h(256);
                    for (i32 s = 0; s < 256; ++s) {
                        const i32 at = z * 64 + (s / 16) * 4;
                        h[static_cast<usize>(s)] = static_cast<double>(at) > wall ? 0.3f + 0.05f * static_cast<float>(at) : 3.0f;
                    }
                    GIANT_CHECK(renderer->set_foliage_heights(x, z, h));
                }
            }
        };
        shore(-1000.0);
        frame.water_seconds = 2.0;
        const auto broken = draw();
        GIANT_CHECK(renderer->last_stats().water_bed && renderer->last_stats().water_lips);
        frame.settings.water_breakers = false;
        const auto unbroken = draw();
        GIANT_CHECK(!renderer->last_stats().water_lips);
        // The same shore with the ground out to sea standing over the water again from 56 m out (a channel's
        // side): no wave has come in there, only what laps is left.
        shore(-56.0);
        frame.settings.water_breakers = true;
        const auto walled = draw();
        frame.settings.water_breakers = true;
        frame.water_seconds = 0.0;
        frame.swell[0] = swell_was;
        renderer->clear_foliage_ground();
        int breaker_change = 0;
        for (u32 y = 28; y < k_h; ++y) {
            for (u32 x = 8; x < 56; ++x) {
                for (u32 c = 0; c < 3; ++c) breaker_change = std::max(breaker_change, std::abs(pixel(broken, x, y, c) - pixel(unbroken, x, y, c)));
            }
        }
        std::printf("    breakers: the sea off a beach changed by up to %d\n", breaker_change);
        GIANT_CHECK(breaker_change > 10);
        const auto changed = [&](const std::vector<u8>& image) {
            usize count = 0;
            for (u32 y = 28; y < k_h; ++y) {
                for (u32 x = 8; x < 56; ++x) count += std::abs(pixel(image, x, y, 1) - pixel(unbroken, x, y, 1)) > 6 ? usize{1} : usize{0};
            }
            return count;
        };
        const usize open_sea = changed(broken), across_channel = changed(walled);
        std::printf("    breakers: %zu pixels off an open beach, %zu on a channel's side\n", open_sea, across_channel);
        GIANT_CHECK(across_channel < open_sea);
    }
    // The camera half a metre over the still level, but under a crest
    // there (2.5 m): under water, though the still sea is under it.
    frame.seas = {};
    frame.swell[0] = {0.0f, 1.0f, k, 2.5f, 1.5707963f};
    frame.underwater.on = true;
    frame.underwater.level = 0.0;
    frame.underwater.look = looks[0];
    frame.underwater.swell = false;
    const auto still = draw();
    GIANT_CHECK(!renderer->last_stats().underwater);
    frame.underwater.swell = true;
    const auto risen = draw();
    GIANT_CHECK(renderer->last_stats().underwater);
    std::printf("    under a crest: floor red %d -> %d\n", pixel(still, 32, 60, 0), pixel(risen, 32, 60, 0));
    GIANT_CHECK(pixel(risen, 32, 60, 0) < pixel(still, 32, 60, 0) / 2);
    GIANT_CHECK(!device->device_lost() && device->validation_errors() == 0);
    device->destroy(target);
}

GIANT_TEST("water render: the sea's rings are fine out to 2 km and reach past the horizon; seas drawn first (null device)") {
    const std::vector<float>& radii = sea_radii();
    GIANT_CHECK(radii.size() > 200 && radii[0] == 0.0f && radii[1] == static_cast<float>(k_sea_first) && radii.back() == static_cast<float>(k_sea_edge));
    for (usize i = 2; i < radii.size(); ++i) {
        GIANT_CHECK(radii[i] > radii[i - 1]);
        // Within 2 km: each about 3 % past the last, 256 round (water.slang's k_swell_mesh).
        // (Within 4 m of the eye about 5 %: centimetres.)
        if (radii[i] <= k_sea_fine) GIANT_CHECK(radii[i] / radii[i - 1] <= (radii[i] > k_sea_near ? 1.0301f : 1.0501f));
    }
    GIANT_CHECK(6.2831853 / k_sea_segments < 0.03 && sea_triangles() == (radii.size() - 2) * 512 + 256);
    rhi::DeviceDesc desc;
    desc.backend = rhi::Backend::null;
    auto device = rhi::create_device(desc);
    GIANT_CHECK(device != nullptr);
    if (device == nullptr) return;
    auto renderer = Renderer::create(*device);
    GIANT_CHECK(renderer != nullptr);
    if (renderer == nullptr) return;
    rhi::TextureDesc target_desc;
    target_desc.width = 32;
    target_desc.height = 32;
    target_desc.format = rhi::Format::rgba8_srgb;
    target_desc.usage = rhi::TextureUsage::render_target;
    const rhi::TextureHandle target = device->create_texture(target_desc);
    FrameInput frame = measured_frame();
    frame.settings.auto_exposure = false;
    frame.settings.bloom = false;
    frame.settings.antialiasing = false;
    const auto draw = [&] {
        rhi::CommandList* cmd = device->begin_frame(nullptr);
        GIANT_CHECK(cmd != nullptr);
        if (cmd == nullptr) return;
        renderer->render(*cmd, target, frame);
        device->end_frame();
    };
    draw();
    const u32 bare = renderer->last_stats().post_draws;
    // Two seas (one with a bad level, left out) and a lake's square: the copy, the sea, the square.
    std::vector<SeaSurface> seas{{0.0, 0}, {std::nan(""), 0}};
    std::vector<WaterVertex> v;
    std::vector<u32> idx;
    square(v, idx, {0.0, 1.0, 0.0}, 5.0);
    frame.seas = seas;
    frame.water_vertices = v;
    frame.water_indices = idx;
    draw();
    // (And first the square once more, where it covers the sea.)
    GIANT_CHECK(renderer->last_stats().post_draws == bare + 4);
    GIANT_CHECK(renderer->last_stats().water_triangles == sea_triangles() + 2 && !renderer->last_stats().water_overflow);
    // Water lower than the sea (its first triangle): drawn before it, the rest after.
    frame.water_indices_under_seas = 3;
    draw();
    GIANT_CHECK(renderer->last_stats().post_draws == bare + 5);
    GIANT_CHECK(renderer->last_stats().water_triangles == sea_triangles() + 2);
    frame.water_indices_under_seas = 6; // (all of it under: nothing covers the sea)
    draw();
    GIANT_CHECK(renderer->last_stats().post_draws == bare + 3);
    frame.water_indices_under_seas = 0;
    // The swash's run up a beach: 0.35 of a breaking wave's height (0.7 of 1.5 m in a strong wind), none
    // on a sea without waves or surf.
    GIANT_CHECK(std::abs(water_swash(1.0f, 1.0f, {8.0f, 0.0f, 0.0f}) - 0.3675f) < 1e-4f);
    GIANT_CHECK(std::abs(water_swash(4.0f, 1.0f, {0.0f, 0.0f, 0.0f}) - 0.3675f * 0.49f) < 1e-4f);
    GIANT_CHECK(water_swash(0.0f, 1.0f, {8.0f, 0.0f, 0.0f}) == 0.0f && water_swash(1.0f, 0.0f, {8.0f, 0.0f, 0.0f}) == 0.0f);
    GIANT_CHECK(water_swash(std::nanf(""), 1.0f, {8.0f, 0.0f, 0.0f}) == 0.0f);
    // The sea's bed: read by the swell once the ground's heights are given (the foliage's tiles, with no
    // foliage grown), not with water_shoaling off, nor without a sea.
    GIANT_CHECK(!renderer->last_stats().water_bed);
    renderer->set_foliage_ground_grid(64.0, 2);
    GIANT_CHECK(renderer->set_foliage_heights(0, 0, std::vector<float>(4, -3.0f)));
    draw();
    const u32 no_bed = renderer->last_stats().post_draws;
    draw();
    // (With the bed, the breakers' lips: the sea's rings drawn once more.)
    GIANT_CHECK(renderer->last_stats().water_bed && renderer->last_stats().water_lips);
    GIANT_CHECK(renderer->last_stats().post_draws == no_bed + 1 || renderer->last_stats().post_draws == no_bed);
    frame.settings.water_breakers = false;
    draw();
    GIANT_CHECK(renderer->last_stats().water_bed && !renderer->last_stats().water_lips);
    frame.settings.water_breakers = true;
    frame.settings.water_shoaling = false;
    draw();
    GIANT_CHECK(renderer->last_stats().water_bed && renderer->last_stats().water_lips);
    frame.settings.water_shoaling = true;
    frame.settings.water_shoaling = false;
    frame.settings.water_breakers = false;
    draw();
    GIANT_CHECK(!renderer->last_stats().water_bed);
    frame.settings.water_shoaling = true;
    frame.settings.water_breakers = true;
    frame.seas = {};
    draw();
    GIANT_CHECK(!renderer->last_stats().water_bed);
    frame.seas = seas;
    renderer->clear_foliage_ground();
    draw();
    GIANT_CHECK(!renderer->last_stats().water_bed);
    // The ripples: read once sound fields are given (copied once: later frames need not give them again in
    // full), not with water_ripples off, and not from spans of another size.
    {
        const std::vector<float> field(static_cast<usize>(k_water_chop_size) * k_water_chop_size * 4, 0.01f);
        GIANT_CHECK(!renderer->last_stats().water_ripples);
        frame.water_ripples.lean = {std::span<const float>(field).first(16), field};
        frame.water_ripples.tiles = {17.0f, 3.1f};
        draw();
        GIANT_CHECK(!renderer->last_stats().water_ripples);
        frame.water_ripples.lean = {field, field};
        frame.water_ripples.tiles = {17.0f, 0.0f};
        draw();
        GIANT_CHECK(!renderer->last_stats().water_ripples);
        frame.water_ripples.tiles = {17.0f, 3.1f};
        draw();
        GIANT_CHECK(renderer->last_stats().water_ripples);
        frame.settings.water_ripples = false;
        draw();
        GIANT_CHECK(!renderer->last_stats().water_ripples);
        frame.settings.water_ripples = true;
        frame.water_ripples = {};
        draw();
        GIANT_CHECK(renderer->last_stats().water_ripples);
    }
    // The waves of what moves in the water: only from whole squares, with a version, and with water_wakes on.
    {
        const std::vector<u16> field(usize{k_water_wake_samples} * 4, u16{0x2e66}); // (0.1)
        GIANT_CHECK(!renderer->last_stats().water_wakes);
        frame.water_wakes.field = {field, std::span<const u16>(field).first(16)};
        frame.water_wakes.sides = {16.0f, 80.0f};
        frame.water_wakes.version = 1;
        draw();
        GIANT_CHECK(!renderer->last_stats().water_wakes);
        frame.water_wakes.field = {field, field};
        frame.water_wakes.sides = {16.0f, std::numeric_limits<float>::quiet_NaN()};
        draw();
        GIANT_CHECK(!renderer->last_stats().water_wakes);
        frame.water_wakes.sides = {16.0f, 80.0f};
        frame.water_wakes.version = 0;
        draw();
        GIANT_CHECK(!renderer->last_stats().water_wakes);
        for (u64 version = 1; version < 6; ++version) {
            frame.water_wakes.version = version;
            draw();
            GIANT_CHECK(renderer->last_stats().water_wakes);
        }
        frame.settings.water_wakes = false;
        draw();
        GIANT_CHECK(!renderer->last_stats().water_wakes);
        frame.settings.water_wakes = true;
        frame.water_wakes = {};
        draw();
        GIANT_CHECK(!renderer->last_stats().water_wakes);
    }
    // The chop: drawn with once sound fields are given, not with water_chop off, without a sea, or from
    // fields of another size, a bad tile or no version.
    {
        GIANT_CHECK(!renderer->last_stats().water_chop);
        const std::vector<float> field(static_cast<usize>(k_water_chop_size) * k_water_chop_size * 4, 0.01f);
        WaterChopInput chop;
        for (u32 c = 0; c < k_water_chop_cascades; ++c) {
            chop.move[c] = field;
            chop.lean[c] = field;
        }
        chop.tiles = {97.0f, 17.0f, 3.1f};
        chop.version = 1;
        frame.water_chop = chop;
        draw();
        GIANT_CHECK(renderer->last_stats().water_chop);
        frame.water_chop.version = 2; // (new fields: written into the next textures)
        draw();
        GIANT_CHECK(renderer->last_stats().water_chop);
        frame.settings.water_chop = false;
        draw();
        GIANT_CHECK(!renderer->last_stats().water_chop);
        frame.settings.water_chop = true;
        frame.seas = {};
        draw();
        GIANT_CHECK(!renderer->last_stats().water_chop);
        frame.seas = seas;
        frame.water_chop.lean[1] = std::span<const float>(field).first(16);
        draw();
        GIANT_CHECK(!renderer->last_stats().water_chop);
        frame.water_chop = chop;
        frame.water_chop.tiles[2] = 0.0f;
        draw();
        GIANT_CHECK(!renderer->last_stats().water_chop);
        frame.water_chop = chop;
        frame.water_chop.tiles[0] = std::nanf("");
        draw();
        GIANT_CHECK(!renderer->last_stats().water_chop);
        frame.water_chop = chop;
        frame.water_chop.version = 0;
        draw();
        GIANT_CHECK(!renderer->last_stats().water_chop);
        frame.water_chop = chop;
        frame.water_chop.version = 3;
        draw();
        GIANT_CHECK(renderer->last_stats().water_chop);
        frame.water_chop = {};
    }
    // Packed: the split counts only what was kept before it.
    {
        std::vector<WaterVertex> three(3);
        const std::vector<u32> tris{0, 1, 2, 0, 1, 9, 0, 2, 1, 1, 2, 0};
        GIANT_CHECK(pack_water(three, tris, {}, {}, 9).under_seas == 6);  // (the second dropped)
        GIANT_CHECK(pack_water(three, tris, {}, {}, 0).under_seas == 0);
        GIANT_CHECK(pack_water(three, tris, {}, {}, 99).under_seas == 9); // (all of them)
    }
    // A sea alone draws; past k_max_seas the rest are left out.
    frame.water_vertices = {};
    frame.water_indices = {};
    seas.assign(k_max_seas + 2, SeaSurface{});
    frame.seas = seas;
    draw();
    GIANT_CHECK(renderer->last_stats().water_triangles == k_max_seas * sea_triangles());
    GIANT_CHECK(renderer->last_stats().water_overflow);
    device->destroy(target);
}

GIANT_TEST("water render: d3d12 rain rings the water near by and roughens it; a storm's crests foam, a breeze's do not") {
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
    std::vector<WaterVertex> v;
    std::vector<u32> idx;
    square(v, idx, {0.0, 0.0, 0.0}, 200.0);
    std::vector<WaterLook> looks(1);
    looks[0].color = {0.01f, 0.02f, 0.03f};
    FrameInput frame = measured_frame();
    frame.settings.auto_exposure = false;
    frame.settings.bloom = false;
    frame.settings.shadows = false;
    frame.settings.gi = false;
    frame.settings.voxel_world = false;
    frame.settings.physical_sky = false;
    frame.settings.reflections = false;
    frame.settings.screen_space_reflections = false;
    frame.settings.antialiasing = false;
    frame.settings.ambient_occlusion = false;
    frame.settings.contact_shadows = false;
    frame.water_vertices = v;
    frame.water_indices = idx;
    frame.water_looks = looks;
    frame.lighting.background = {0.3f, 0.3f, 0.3f};
    frame.lighting.sun_light = {4.0f, 4.0f, 4.0f};
    frame.lighting.sky_light = {0.5f, 0.5f, 0.5f};
    frame.lighting.ground_light = {0.02f, 0.02f, 0.02f};
    frame.view.orientation = quat_from_axis_angle({1.0f, 0.0f, 0.0f}, -1.5707963f); // straight down
    const auto draw = [&] {
        for (int i = 0; i < 4; ++i) {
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
    const auto green = [](const std::vector<u8>& image, u32 x, u32 y) {
        const usize i = (static_cast<usize>(y) * k_w + x) * 4 + 1;
        return i < image.size() ? static_cast<int>(image[i]) : -1000;
    };
    // Rain: half a metre over calm water, the sun's glint under the eye;
    // the rings scatter it. Compared with no rain at the same moments.
    frame.sky.on = true;
    frame.sky.fog_density = 0.0f;
    frame.wind.velocity = {0.2f, 0.0f, 0.0f};
    frame.view.position = {0.0, 0.5, 0.0};
    frame.view.vertical_fov_degrees = 20.0f; // pixels of about 3 mm: the rings made out
    frame.lighting.sun_direction = normalize_or_zero(Vec3{0.03f, 1.0f, 0.0f});
    usize rings = 0;
    usize dry_change = 0;
    std::vector<u8> before;
    for (const double t : {10.1, 10.35, 10.6, 10.85}) {
        frame.water_seconds = t;
        frame.sky.rain = 0.0f;
        const auto dry = draw();
        frame.sky.rain = 1.0f;
        const auto wet = draw();
        for (u32 y = 0; y < k_h; ++y) {
            for (u32 x = 0; x < k_w; ++x) {
                rings += std::abs(green(wet, x, y) - green(dry, x, y)) > 6 ? usize{1} : usize{0};
            }
        }
        before = dry;
    }
    // Rain not drawn falling: no rings.
    frame.settings.precipitation = false;
    const auto off = draw(); // (at the last moment, raining)
    for (u32 y = 0; y < k_h; ++y) {
        for (u32 x = 0; x < k_w; ++x) {
            dry_change += std::abs(green(off, x, y) - green(before, x, y)) > 6 ? usize{1} : usize{0};
        }
    }
    frame.settings.precipitation = true;
    frame.view.vertical_fov_degrees = 60.0f;
    frame.sky.rain = 0.0f;
    frame.sky.on = false;
    // Whitecaps: 10 m over deep dark water, the sun low behind (its glint off the screen).
    frame.view.position = {0.0, 10.0, 0.0};
    frame.lighting.sun_direction = normalize_or_zero(Vec3{0.95f, 0.31f, 0.0f});
    const auto white = [&](const std::vector<u8>& image) {
        usize n = 0;
        for (u32 y = 0; y < k_h; ++y) {
            for (u32 x = 0; x < k_w; ++x) n += green(image, x, y) > 120 ? usize{1} : usize{0};
        }
        return n;
    };
    usize storm = 0;
    usize breeze = 0;
    usize fresh = 0;
    for (const double t : {20.0, 21.3, 22.6}) {
        frame.water_seconds = t;
        frame.wind.velocity = {25.0f, 0.0f, 0.0f};
        storm += white(draw());
        frame.wind.velocity = {2.5f, 0.0f, 0.0f};
        breeze += white(draw());
        frame.wind.velocity = {4.5f, 0.0f, 0.0f}; // a few caps, a hundredth of a percent
        fresh += white(draw());
    }
    // The same storm over a river (its look has none) and over a sheltered lake (a quarter): none, and far less white.
    usize river = 0, pond = 0;
    for (const double t : {20.0, 21.3, 22.6}) {
        frame.water_seconds = t;
        frame.wind.velocity = {25.0f, 0.0f, 0.0f};
        looks[0].caps = 0.25f;
        pond += white(draw());
        looks[0].waves = 1.0f;
        looks[0].caps = 0.0f;
        river += white(draw());
        looks[0].caps = 1.0f;
    }
    std::printf("    white pixels in that storm on a river %zu, on a sheltered lake %zu\n", river, pond);
    GIANT_CHECK(4 * river < storm && 2 * pond < storm);
    std::printf("    rain changed %zu pixels (not falling: %zu); white pixels in a storm %zu, at 4.5 m/s %zu, in a breeze %zu\n",
                rings, dry_change, storm, fresh, breeze);
    GIANT_CHECK(rings > 40 && dry_change == 0);
    GIANT_CHECK(storm > 1000 && fresh < 40 && breeze == 0);
    GIANT_CHECK(!device->device_lost() && device->validation_errors() == 0);
    device->destroy(target);
}

GIANT_TEST("water render: a sea or a lake's reflector gets the mirrored view, water's own (null device)") {
    rhi::DeviceDesc desc;
    desc.backend = rhi::Backend::null;
    auto device = rhi::create_device(desc);
    auto renderer = Renderer::create(*device);
    GIANT_CHECK(renderer != nullptr);
    if (renderer == nullptr) return;
    rhi::TextureDesc target_desc;
    target_desc.width = 32;
    target_desc.height = 16;
    target_desc.format = rhi::Format::rgba8_srgb;
    target_desc.usage = rhi::TextureUsage::render_target;
    const rhi::TextureHandle target = device->create_texture(target_desc);
    std::vector<Instance> instances(1);
    instances[0].mesh = renderer->builtin(BuiltinMesh::cube);
    instances[0].position = {0.0, 2.0, -6.0};
    std::vector<SeaSurface> seas(1);
    seas[0].level = -1.0;
    FrameInput frame = measured_frame();
    frame.instances = instances;
    const auto draw = [&] {
        rhi::CommandList* cmd = device->begin_frame(nullptr);
        GIANT_CHECK(cmd != nullptr);
        if (cmd != nullptr) {
            renderer->render(*cmd, target, frame);
            device->end_frame();
        }
        return renderer->last_stats();
    };
    RenderStats s = draw();
    GIANT_CHECK(!s.planar_reflection && !s.planar_water);
    const u32 plain = s.draws;
    // The sea under the camera: its surface is the frame's reflector (past the frame's own).
    frame.seas = seas;
    s = draw();
    GIANT_CHECK(s.planar_reflection && s.planar_water && s.planar_reflector == 0);
    GIANT_CHECK(s.draws == plain + 2); // the mirrored view's raster and shading
    // A lake's rectangle, given by the caller, covering less: the sea still.
    std::vector<Reflector> reflectors(1);
    reflectors[0].center = {0.0, -0.5, -30.0};
    reflectors[0].across = {5.0f, 0.0f, 0.0f};
    reflectors[0].up = {0.0f, 0.0f, -5.0f};
    reflectors[0].water = true;
    frame.reflectors = reflectors;
    s = draw();
    GIANT_CHECK(s.planar_reflection && s.planar_water && s.planar_reflector == 1);
    frame.seas = {};
    s = draw();
    GIANT_CHECK(s.planar_reflection && s.planar_water && s.planar_reflector == 0);
    // Further than water's distance: none; nor with water's mirror off, water off or mirrors off.
    frame.settings.planar_water_distance = 10.0f;
    GIANT_CHECK(!draw().planar_reflection);
    frame.settings.planar_water_distance = 150.0f;
    frame.settings.planar_water = false;
    GIANT_CHECK(!draw().planar_reflection);
    frame.settings.planar_water = true;
    frame.settings.water = false;
    GIANT_CHECK(!draw().planar_reflection);
    frame.settings.water = true;
    frame.settings.planar_reflections = false;
    GIANT_CHECK(!draw().planar_reflection);
    frame.settings.planar_reflections = true;
    frame.settings.planar_water_scale = std::numeric_limits<float>::quiet_NaN(); // (taken as a half)
    GIANT_CHECK(draw().planar_water);
    // (On this device nothing is drawn to count: water counts for all its box.)
    // Under the sea: its surface reflects on its upper side only.
    frame.reflectors = {};
    frame.seas = seas;
    frame.view.position = {0.0, -3.0, 0.0};
    GIANT_CHECK(!draw().planar_reflection);
    GIANT_CHECK(!device->device_lost());
    device->destroy(target);
}

GIANT_TEST("water render: d3d12 still water mirrors a glowing post by the mirrored view, on the side it stands") {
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
    // Deep still water at y = 0 over a dark bed, and a red glowing post 4 m wide and 6 m
    // tall standing in it 40 m ahead, 6 m to the right. The camera 2 m up looks out
    // nearly flat: the post's image in the water lies under it, about columns 37 to 43
    // and rows 28 to 36 of 64. The screen's and the voxels' reflections are off: only
    // the mirrored view can show it.
    const DVec3 origin{12'000.0, 30.0, -7'000.0};
    std::vector<Instance> instances(2);
    instances[0].mesh = renderer->builtin(BuiltinMesh::plane);
    instances[0].position = origin + DVec3{0.0, -30.0, 0.0};
    instances[0].scale = {400.0f, 1.0f, 400.0f};
    instances[1].mesh = renderer->builtin(BuiltinMesh::cube);
    instances[1].position = origin + DVec3{6.0, 3.0, -40.0};
    instances[1].scale = {4.0f, 6.0f, 1.0f};
    instances[1].material = 1;
    std::vector<Material> materials(2);
    materials[0].base_color = {0.03f, 0.03f, 0.03f};
    materials[0].roughness = 0.9f;
    materials[1].base_color = {0.0f, 0.0f, 0.0f};
    materials[1].emissive = {2.0f, 0.0f, 0.0f};
    std::vector<WaterVertex> v;
    std::vector<u32> idx;
    square(v, idx, origin, 300.0);
    std::vector<WaterLook> looks(1);
    looks[0].waves = 0.0f;
    std::vector<Reflector> reflectors(1);
    reflectors[0].center = origin;
    reflectors[0].across = {300.0f, 0.0f, 0.0f};
    reflectors[0].up = {0.0f, 0.0f, -300.0f};
    reflectors[0].water = true;
    FrameInput frame = measured_frame();
    frame.settings.auto_exposure = false;
    frame.settings.bloom = false;
    frame.settings.shadows = false;
    frame.settings.gi = false;
    frame.settings.physical_sky = false;
    frame.settings.reflections = false;
    frame.settings.screen_space_reflections = false;
    frame.settings.antialiasing = false;
    frame.settings.multisampling = false;
    frame.settings.ambient_occlusion = false;
    frame.settings.contact_shadows = false;
    frame.instances = instances;
    frame.materials = materials;
    frame.water_vertices = v;
    frame.water_indices = idx;
    frame.water_looks = looks;
    frame.reflectors = reflectors;
    frame.lighting.background = {0.3f, 0.3f, 0.3f};
    frame.lighting.sun_direction = {0.0f, 1.0f, 0.0f};
    frame.lighting.sun_light = {0.0f, 0.0f, 0.0f};
    frame.lighting.sky_light = {0.3f, 0.3f, 0.3f};
    frame.lighting.ground_light = {0.02f, 0.02f, 0.02f};
    frame.view.position = origin + DVec3{0.0, 2.0, 0.0};
    frame.view.orientation = quat_from_axis_angle({1.0f, 0.0f, 0.0f}, -0.12f);
    const auto draw = [&] {
        int quiet = 0;
        for (int i = 0; i < 64 && (i < 3 || quiet < 4); ++i) {
            rhi::CommandList* cmd = device->begin_frame(nullptr);
            GIANT_CHECK(cmd != nullptr);
            if (cmd != nullptr) {
                renderer->render(*cmd, target, frame);
                device->end_frame();
            }
            const RenderStats& st = renderer->last_stats();
            // (With GI on, the voxel world built and lit too.)
            quiet = st.streamed_in == 0 && st.waiting == 0 && st.voxel_pending == 0 && st.gi_waiting == 0 ? quiet + 1 : 0;
        }
        device->wait_idle();
        return device->read_texture(target);
    };
    // Red pixels below the waterline's row (the post itself stands above it), right and left of the middle.
    const auto reds = [](const std::vector<u8>& image, u32 x0, u32 x1) {
        u32 n = 0;
        for (u32 y = 30; y < k_h; ++y) {
            for (u32 x = x0; x < x1; ++x) {
                const usize i = (static_cast<usize>(y) * k_w + x) * 4;
                n += i + 3 < image.size() && int{image[i]} - std::max(int{image[i + 1]}, int{image[i + 2]}) > 50 ? 1u : 0u;
            }
        }
        return n;
    };
    frame.settings.planar_water = false;
    const std::vector<u8> without = draw();
    GIANT_CHECK(!renderer->last_stats().planar_reflection);
    frame.settings.planar_water = true;
    const std::vector<u8> half = draw();
    GIANT_CHECK(renderer->last_stats().planar_reflection && renderer->last_stats().planar_water);
    frame.settings.planar_water_scale = 1.0f;
    const std::vector<u8> full = draw();
    GIANT_CHECK(renderer->last_stats().planar_water);
    std::printf("    red water pixels right of the middle: %u without, %u at half size, %u at full; left: %u, %u\n",
                reds(without, 32, 64), reds(half, 32, 64), reds(full, 32, 64), reds(half, 0, 32), reds(full, 0, 32));
    GIANT_CHECK(reds(without, 0, 64) == 0);
    GIANT_CHECK(reds(half, 34, 47) >= 12 && reds(full, 34, 47) >= 12);
    GIANT_CHECK(reds(half, 0, 32) == 0 && reds(full, 0, 32) == 0 && reds(full, 48, 64) == 0);
    // Seen from steeply above (30 m up, 15 m short of the post, looking down at the water at its foot), where
    // water mirrors a fiftieth and the screen's ray and the voxel cone are not traced at all (water.slang's
    // traced_share): the mirrored view's image is still there, its fiftieth of the post's glow.
    {
        const auto redness = [](const std::vector<u8>& image) {
            u64 sum = 0;
            for (usize i = 0; i + 3 < image.size(); i += 4) {
                sum += static_cast<u64>(std::max(0, int{image[i]} - std::max(int{image[i + 1]}, int{image[i + 2]})));
            }
            return sum;
        };
        const auto view_was = frame.view;
        frame.view.position = origin + DVec3{6.0, 30.0, -25.0};
        frame.view.orientation = quat_from_axis_angle({1.0f, 0.0f, 0.0f}, -1.148f);
        const u64 steep_with = redness(draw());
        GIANT_CHECK(renderer->last_stats().planar_water);
        frame.settings.planar_water = false;
        const u64 steep_without = redness(draw());
        frame.settings.planar_water = true;
        frame.view = view_was;
        std::printf("    from steeply above: redness %llu with water's mirror, %llu without\n",
                    static_cast<unsigned long long>(steep_with), static_cast<unsigned long long>(steep_without));
        GIANT_CHECK(steep_with >= steep_without + 40);
    }
    // Past its reach the mirrored view draws nothing, and where it drew nothing the water
    // keeps what it had: with the sky on (the image's sky is not taken for something
    // drawn) and the screen's reflections, the post, 40 m off with a reach of 20 m, shows
    // by the screen's ray, as it does with water's mirror off.
    frame.settings.planar_water_scale = 0.5f;
    frame.settings.planar_water_far = 20.0f;
    frame.settings.reflections = true; // (screen reflections need both; GI off: no voxel cones)
    frame.settings.screen_space_reflections = true;
    frame.sky.on = true;
    frame.sky.fog_density = 0.0f;
    const std::vector<u8> beyond = draw();
    GIANT_CHECK(renderer->last_stats().planar_reflection && renderer->last_stats().planar_water);
    frame.settings.planar_water = false;
    const std::vector<u8> screen_only = draw();
    GIANT_CHECK(!renderer->last_stats().planar_reflection);
    std::printf("    past its reach, by the screen's ray: %u red water pixels with water's mirror, %u without\n",
                reds(beyond, 32, 64), reds(screen_only, 32, 64));
    GIANT_CHECK(reds(screen_only, 34, 47) >= 8 && reds(beyond, 34, 47) + 4 >= reds(screen_only, 34, 47));
    // Within reach again, the sky still on: the mirrored view's image.
    frame.settings.planar_water = true;
    frame.settings.planar_water_far = 200.0f;
    frame.settings.reflections = false;
    frame.settings.screen_space_reflections = false;
    const std::vector<u8> under_sky = draw();
    GIANT_CHECK(renderer->last_stats().planar_water && reds(under_sky, 34, 47) >= 12 && reds(under_sky, 0, 32) == 0);
    // Where the mirrored view drew nothing along the still surface's mirror direction, the voxel
    // cone starts out where the view's reach ends: what lies past it still shows by the cone as
    // much with water's mirror as without. The post red and lit (the voxels hold no glow), past
    // a reach of 30 m; the screen's reflections off. (A guard: how red the cone's post comes out
    // on the software adapter is printed, not asked.)
    materials[1].base_color = {0.9f, 0.0f, 0.0f};
    materials[1].emissive = {0.0f, 0.0f, 0.0f};
    frame.materials = materials;
    frame.lighting.sky_light = {3.0f, 3.0f, 3.0f};
    frame.settings.planar_water_far = 30.0f;
    frame.settings.gi = true;
    frame.settings.reflections = true;
    frame.settings.planar_water = false;
    const std::vector<u8> cone_only = draw();
    frame.settings.planar_water = true;
    frame.settings.planar_water_cone = true; // (asked for: water with the mirrored view leaves the cone out otherwise)
    const std::vector<u8> cone_mirror = draw();
    GIANT_CHECK(renderer->last_stats().planar_water && renderer->last_stats().gi);
    frame.settings.planar_water_cone = false;
    const std::vector<u8> cone_left_out = draw();
    std::printf("    and with the cone left to water without the view: %u\n", reds(cone_left_out, 32, 64));
    // (Fewer, not none: past the view's reach the cone is traced as before.)
    GIANT_CHECK(reds(cone_left_out, 32, 64) + 40 <= reds(cone_mirror, 32, 64));
    std::printf("    past its reach, by the voxel cone: %u red water pixels with water's mirror, %u without\n",
                reds(cone_mirror, 32, 64), reds(cone_only, 32, 64));
    GIANT_CHECK(reds(cone_mirror, 34, 47) + 4 >= reds(cone_only, 34, 47));
    // Past its reach what is big still draws (a hill, the ground's tiles: 32 m in radius or
    // more, 12 pixels across in the image): a green block 60 m wide, 150 m off to the left,
    // mirrors in the water with a reach of 20 m; one the size of the post there does not.
    // (Only the mirror: the screen's and the voxels' reflections off.)
    const auto greens = [](const std::vector<u8>& image, u32 x0, u32 x1) {
        u32 n = 0;
        for (u32 y = 30; y < k_h; ++y) {
            for (u32 x = x0; x < x1; ++x) {
                const usize i = (static_cast<usize>(y) * k_w + x) * 4;
                n += i + 3 < image.size() && int{image[i + 1]} - std::max(int{image[i]}, int{image[i + 2]}) > 50 ? 1u : 0u;
            }
        }
        return n;
    };
    materials[1].base_color = {0.0f, 0.0f, 0.0f};
    materials[1].emissive = {0.0f, 2.0f, 0.0f};
    frame.materials = materials;
    frame.settings.gi = false;
    frame.settings.reflections = false;
    frame.settings.screen_space_reflections = false;
    frame.settings.planar_water = true;
    frame.settings.planar_water_scale = 0.5f;
    frame.settings.planar_water_far = 20.0f;
    instances[1].position = origin + DVec3{-60.0, 20.0, -150.0};
    instances[1].scale = {60.0f, 40.0f, 60.0f};
    frame.instances = instances;
    const std::vector<u8> big = draw();
    GIANT_CHECK(renderer->last_stats().planar_water);
    instances[1].scale = {4.0f, 6.0f, 4.0f};
    instances[1].position = origin + DVec3{-60.0, 3.0, -150.0};
    frame.instances = instances;
    const std::vector<u8> small = draw();
    std::printf("    past its reach: %u green water pixels left of the middle for the big block, %u for a small one\n",
                greens(big, 0, 32), greens(small, 0, 32));
    GIANT_CHECK(greens(big, 0, 32) >= 12 && greens(small, 0, 64) == 0);
    GIANT_CHECK(!device->device_lost() && device->validation_errors() == 0);
    device->destroy(target);
}

GIANT_TEST("water render: the foam's pictures: whole, tiling, a sea's lace thin and a river's white water streaked along x") {
    const std::vector<float> p = foam_pictures();
    const u32 n = k_foam_pictures_size;
    GIANT_CHECK(p.size() == static_cast<usize>(n) * n * 4);
    if (p.size() != static_cast<usize>(n) * n * 4) return;
    const auto at = [&p](u32 x, u32 y, u32 c) { return p[(static_cast<usize>(y % k_foam_pictures_size) * k_foam_pictures_size + x % k_foam_pictures_size) * 4 + c]; };
    double mean[4] = {};
    bool in_range = true;
    for (u32 y = 0; y < n; ++y) {
        for (u32 x = 0; x < n; ++x) {
            for (u32 c = 0; c < 4; ++c) {
                mean[c] += at(x, y, c);
                in_range = in_range && at(x, y, c) >= 0.0f && at(x, y, c) <= 1.0f;
            }
        }
    }
    for (double& m : mean) m /= static_cast<double>(n) * n;
    // Each tiles: across its edges samples differ no more than neighbours inside do, on the whole.
    // And the river's streaks run along x: it changes less along x than along y.
    double inside[3] = {}, seam[3] = {}, along_x = 0.0, along_y = 0.0;
    for (u32 c = 0; c < 3; ++c) {
        for (u32 y = 0; y < n; ++y) {
            for (u32 x = 0; x + 1 < n; ++x) inside[c] += std::fabs(at(x + 1, y, c) - at(x, y, c)) + std::fabs(at(y, x + 1, c) - at(y, x, c));
            seam[c] += std::fabs(at(0, y, c) - at(n - 1, y, c)) + std::fabs(at(y, 0, c) - at(y, n - 1, c));
        }
        inside[c] /= 2.0 * n * (n - 1);
        seam[c] /= 2.0 * n;
    }
    for (u32 y = 0; y < n; ++y) {
        for (u32 x = 0; x < n; ++x) {
            along_x += std::fabs(at(x + 16, y, 2) - at(x, y, 2));
            along_y += std::fabs(at(x, y + 16, 2) - at(x, y, 2));
        }
    }
    std::printf("    the foam's pictures: means %.3f %.3f %.3f %.3f; seams to inside %.2f %.2f %.2f; the river's over 16 samples %.3f along x, %.3f along y\n",
                mean[0], mean[1], mean[2], mean[3], seam[0] / inside[0], seam[1] / inside[1], seam[2] / inside[2],
                along_x / (static_cast<double>(n) * n), along_y / (static_cast<double>(n) * n));
    GIANT_CHECK(in_range);
    // (The lace's share is what the shader's gains were set by; the body is the pattern's, 0.72 to 1.)
    GIANT_CHECK(mean[0] > 0.25 && mean[0] < 0.4 && mean[1] > 0.72 && mean[1] < 1.0 && mean[2] > 0.4 && mean[2] < 0.6 && mean[3] == 1.0);
    // (The body is the pattern's own, whose cells are a few samples wide: its seam is as its inside, within twice.)
    for (u32 c = 0; c < 3; ++c) GIANT_CHECK(seam[c] < 2.5 * inside[c]);
    GIANT_CHECK(along_x < along_y);
}

GIANT_TEST("water render: the sea ice's pattern: floes of many sizes, tiling, there one after another as the sea freezes") {
    const std::vector<u8> floes = sea_ice_floes();
    const std::vector<u8> cakes = sea_ice_cakes();
    constexpr int n = static_cast<int>(k_sea_ice_size);
    GIANT_CHECK(floes.size() == static_cast<usize>(n) * n * 4 && cakes.size() == floes.size());
    GIANT_CHECK(floes == sea_ice_floes()); // (the same every time)
    const auto at = [&](const std::vector<u8>& p, int x, int y, usize c) {
        return static_cast<int>(p[(static_cast<usize>((y + n) % n) * static_cast<usize>(n) + static_cast<usize>((x + n) % n)) * 4 + c]);
    };
    // Its smaller levels: each the mean of the last, down to one sample.
    const std::vector<u8> levels = sea_ice_levels(floes);
    GIANT_CHECK(levels.size() == (floes.size() * 4 - 4) / 3 && std::equal(floes.begin(), floes.end(), levels.begin()));
    double mean = 0.0;
    for (usize i = 0; i < floes.size(); i += 4) mean += floes[i];
    GIANT_CHECK(std::fabs(mean / static_cast<double>(floes.size() / 4) - levels[levels.size() - 4]) < 3.0);
    // It tiles: over its seams the distance to an edge steps no more than anywhere inside.
    const auto steepest = [&](const std::vector<u8>& p, usize c, int column) {
        int most = 0;
        for (int i = 0; i < n; ++i) {
            most = std::max({most, std::abs(at(p, column, i, c) - at(p, column - 1, i, c)), std::abs(at(p, i, column, c) - at(p, i, column - 1, c))});
        }
        return most;
    };
    for (const usize c : {usize{1}, usize{3}}) {
        int inside = 0;
        for (int column = 1; column < n; ++column) inside = std::max(inside, steepest(floes, c, column));
        GIANT_CHECK(steepest(floes, c, 0) <= inside);
    }
    for (const usize c : {usize{1}, usize{2}, usize{3}}) {
        int inside = 0;
        for (int column = 1; column < n; ++column) inside = std::max(inside, steepest(cakes, c, column));
        GIANT_CHECK(steepest(cakes, c, 0) <= inside);
    }
    // The cells' own numbers are spread evenly enough that floes come one after another, not all at once;
    // and every cell has an inside and an edge.
    for (const std::vector<u8>* p : {&floes, &cakes}) {
        std::array<usize, 8> spread{};
        int deepest = 0, shallowest = 255;
        for (usize i = 0; i < p->size(); i += 4) {
            ++spread[(*p)[i] / 32u];
            deepest = std::max(deepest, static_cast<int>((*p)[i + 1]));
            shallowest = std::min(shallowest, static_cast<int>((*p)[i + 1]));
        }
        for (const usize s : spread) GIANT_CHECK(s > p->size() / 4 / 40 && s < p->size() / 4 / 3);
        GIANT_CHECK(shallowest < 4 && deepest > 150);
    }
}

GIANT_TEST("water render: ice on the seas once its pattern is in, none without frost; the wind raises less over it (null device)") {
    rhi::DeviceDesc desc;
    desc.backend = rhi::Backend::null;
    auto device = rhi::create_device(desc);
    auto renderer = Renderer::create(*device);
    GIANT_CHECK(renderer != nullptr);
    if (renderer == nullptr) return;
    rhi::TextureDesc target_desc;
    target_desc.width = 32;
    target_desc.height = 16;
    target_desc.format = rhi::Format::rgba8_srgb;
    target_desc.usage = rhi::TextureUsage::render_target;
    const rhi::TextureHandle target = device->create_texture(target_desc);
    const std::vector<SeaSurface> seas{{0.0, 0}, {-3.0, 0}, {-4.0, 99}}; // (two of one look, one of none)
    std::vector<WaterLook> looks(1);
    FrameInput frame = measured_frame();
    frame.view.position = {0.0, 5.0, 0.0};
    frame.seas = seas;
    frame.water_looks = looks;
    frame.sky.on = true;
    frame.sky.sea_ice = 0.7f;
    frame.sky.sea_smoke = 1.0f;
    const auto draw = [&] {
        rhi::CommandList* cmd = device->begin_frame(nullptr);
        GIANT_CHECK(cmd != nullptr);
        if (cmd != nullptr) {
            renderer->render(*cmd, target, frame);
            device->end_frame();
        }
        return renderer->last_stats();
    };
    bool iced = false;
    for (int i = 0; i < 3000 && !iced; ++i) {
        iced = draw().water_sea_ice;
        if (!iced) std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    GIANT_CHECK(iced);
    for (const float bad : {0.0f, -3.0f, std::numeric_limits<float>::quiet_NaN()}) {
        frame.sky.sea_ice = bad;
        GIANT_CHECK(!draw().water_sea_ice);
    }
    frame.sky.sea_ice = 40.0f; // (as closed)
    GIANT_CHECK(draw().water_sea_ice);
    frame.sky.on = false;
    GIANT_CHECK(!draw().water_sea_ice);
    const Vec3 wind{10.0f, 0.0f, -4.0f};
    GIANT_CHECK(water_open_wind(wind, 0.0f) == wind && water_open_wind(wind, 1.0f) == Vec3{} && water_open_wind(wind, 2.0f) == Vec3{});
    GIANT_CHECK(water_open_wind(wind, std::numeric_limits<float>::quiet_NaN()) == wind);
    GIANT_CHECK(water_surf(water_open_wind(wind, 0.8f)) < water_surf(wind) && water_whitecaps(water_open_wind(wind, 0.8f)) < water_whitecaps(wind));
    GIANT_CHECK(!device->device_lost());
    device->destroy(target);
}

GIANT_TEST("water render: d3d12 a sea part frozen is floes and dark water, a closed one white near and far; sea smoke pales open water") {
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
    std::vector<WaterLook> looks(1);
    looks[0].color = {0.01f, 0.02f, 0.03f};
    const std::vector<SeaSurface> seas{{0.0, 0}};
    FrameInput frame = measured_frame();
    frame.settings.auto_exposure = false;
    frame.settings.bloom = false;
    frame.settings.shadows = false;
    frame.settings.gi = false;
    frame.settings.voxel_world = false;
    frame.settings.physical_sky = false;
    frame.settings.reflections = false;
    frame.settings.screen_space_reflections = false;
    frame.settings.planar_water = false;
    frame.settings.antialiasing = false;
    frame.settings.ambient_occlusion = false;
    frame.settings.contact_shadows = false;
    frame.seas = seas;
    frame.water_looks = looks;
    frame.sky.on = true;
    frame.sky.fog_density = 0.0f;
    frame.sky.snow_cover = 1.0f;
    frame.lighting.background = {0.1f, 0.1f, 0.1f};
    frame.lighting.sun_direction = normalize_or_zero(Vec3{0.6f, 0.8f, 0.0f});
    frame.lighting.sun_light = {2.0f, 2.0f, 2.0f};
    frame.lighting.sky_light = {0.3f, 0.3f, 0.3f};
    frame.lighting.ground_light = {0.02f, 0.02f, 0.02f};
    frame.view.orientation = quat_from_axis_angle({1.0f, 0.0f, 0.0f}, -1.5707963f); // straight down
    const auto draw = [&] {
        for (int i = 0; i < 4; ++i) {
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
    // The share of the picture brighter than `over`, and darker than `under`.
    const auto shares = [&](const std::vector<u8>& image, int under, int over) {
        std::pair<double, double> s{0.0, 0.0};
        for (usize i = 1; i < image.size(); i += 4) {
            s.first += image[i] < under ? 1.0 : 0.0;
            s.second += image[i] > over ? 1.0 : 0.0;
        }
        s.first /= static_cast<double>(k_w * k_h);
        s.second /= static_cast<double>(k_w * k_h);
        return s;
    };
    frame.sky.sea_ice = 0.5f;
    for (int i = 0; i < 600 && !renderer->last_stats().water_sea_ice; ++i) {
        draw();
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    GIANT_CHECK(renderer->last_stats().water_sea_ice);
    for (const double up : {40.0, 2000.0}) { // (floes made out, and their even share)
        frame.view.position = {0.0, up, 0.0};
        frame.sky.sea_ice = 0.0f;
        const auto open = shares(draw(), 100, 150);
        // (In five places: the floes gather and part, one alone may be a floe from side to side.)
        frame.sky.sea_ice = 0.5f;
        std::pair<double, double> half{0.0, 0.0};
        for (const auto& [x, z] : {std::pair{0.0, 0.0}, {200.0, 90.0}, {-310.0, 150.0}, {90.0, -420.0}, {700.0, 700.0}}) {
            frame.view.position = {x, up, z};
            const auto one = shares(draw(), 100, 150);
            half.first += 0.2 * one.first;
            half.second += 0.2 * one.second;
        }
        frame.view.position = {0.0, up, 0.0};
        frame.sky.sea_ice = 1.0f;
        const auto closed = shares(draw(), 100, 150);
        std::printf("    from %.0f m: dark/bright share open %.2f/%.2f, half frozen %.2f/%.2f, closed %.2f/%.2f\n", up, open.first,
                    open.second, half.first, half.second, closed.first, closed.second);
        GIANT_CHECK(open.first > 0.9 && open.second < 0.02 && closed.second > 0.85);
        if (up < 100.0) GIANT_CHECK(half.first > 0.06 && half.second > 0.1);
    }
    // Smoke over open water: paler, not hidden whole; none asked for, none. (Looked at toward the horizon, 1 to 10
    // degrees down, through tens of metres of it: straight in front there are only a few.)
    frame.view.position = {0.0, 6.0, 0.0};
    frame.view.orientation = quat_from_axis_angle({1.0f, 0.0f, 0.0f}, -0.3f);
    frame.sky.sea_ice = 0.0f;
    const auto mean = [&](const std::vector<u8>& image) {
        double sum = 0.0;
        for (usize i = static_cast<usize>(k_w) * (k_h * 5 / 16) * 4 + 1; i < static_cast<usize>(k_w) * (k_h / 2) * 4; i += 4) sum += image[i];
        return sum / static_cast<double>(k_w * (k_h * 3 / 16));
    };
    const double clear = mean(draw());
    frame.sky.sea_smoke = 1.0f;
    const double smoked = mean(draw());
    std::printf("    smoke: the far water %.1f -> %.1f\n", clear, smoked);
    GIANT_CHECK(smoked > clear + 8.0 && smoked < 235.0);
    GIANT_CHECK(!device->device_lost() && device->validation_errors() == 0);
    device->destroy(target);
}
