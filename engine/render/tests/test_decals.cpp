// Decal binning (src/decals.h) and decals and materials through a frame.
#include "decals.h"

#include "giant/render/renderer.h"
#include "giant/render/wet_soles.h"
#include "giant/rhi/rhi.h"
#include "giant_test.h"

#include <algorithm>
#include <cmath>
#include <vector>

using namespace giant;
using namespace giant::render;

namespace {

struct Camera {
    Mat4 view_proj;
    geometry::Frustum frustum;
    explicit Camera(u32 width, u32 height) {
        View view; // at the origin, looking down -Z
        view_proj = Renderer::view_projection(view, static_cast<float>(width) / static_cast<float>(height));
        frustum = geometry::frustum_from_view_projection(view_proj);
    }
};

// The decals listed in tile (x, y).
std::vector<u32> in_tile(const DecalBins& b, u32 x, u32 y) {
    const usize at = (usize{y} * b.columns + x) * 2;
    return {b.entries.begin() + b.tiles[at], b.entries.begin() + b.tiles[at] + b.tiles[at + 1]};
}

} // namespace

GIANT_TEST("decals: a decal is listed in the tiles it covers, in order") {
    const Camera cam(320, 160);
    std::vector<Decal> decals(3);
    decals[0].position = {0.0, 0.0, -10.0}; // the centre
    decals[1].position = {0.0, 0.0, -10.0}; // the same place, drawn over it
    decals[2].position = {0.0, 0.0, 10.0};  // behind the camera: left out
    DecalBins bins;
    bin_decals(decals, {}, cam.view_proj, cam.frustum, 320, 160, bins);
    GIANT_CHECK(bins.columns == 20 && bins.rows == 10);
    GIANT_CHECK(bins.decals.size() == 2 && !bins.overflow);
    const std::vector<u32> centre = in_tile(bins, 10, 5);
    GIANT_CHECK(centre.size() == 2 && centre[0] == 0 && centre[1] == 1);
    GIANT_CHECK(in_tile(bins, 0, 0).empty() && in_tile(bins, 19, 9).empty());
    // Every listed pair is real: count matches the entries.
    u32 total = 0;
    for (usize i = 1; i < bins.tiles.size(); i += 2) total += bins.tiles[i];
    GIANT_CHECK(total == bins.entries.size());
}

GIANT_TEST("decals: a box around the camera covers the whole screen") {
    const Camera cam(64, 64);
    std::vector<Decal> decals(1);
    decals[0].size = {4.0f, 4.0f, 4.0f}; // the camera is inside it
    DecalBins bins;
    bin_decals(decals, {}, cam.view_proj, cam.frustum, 64, 64, bins);
    GIANT_CHECK(bins.decals.size() == 1);
    for (u32 y = 0; y < bins.rows; ++y) {
        for (u32 x = 0; x < bins.columns; ++x) {
            GIANT_CHECK(in_tile(bins, x, y).size() == 1);
        }
    }
}

GIANT_TEST("decals: the GPU record maps the box to the unit cube") {
    Decal d;
    d.position = {100.0, 5.0, -3.0};
    d.rotation = normalize(Quat{0.0f, 0.3826834f, 0.0f, 0.9238795f}); // 45 degrees about Y
    d.size = {2.0f, 0.5f, 4.0f};
    const DVec3 camera{90.0, 0.0, 0.0};
    const gpu::Decal g = to_gpu(d, camera);
    const auto local = [&g](const Vec3& p) {
        float out[3];
        for (int i = 0; i < 3; ++i) {
            out[i] = g.rows[i * 4] * p.x + g.rows[i * 4 + 1] * p.y + g.rows[i * 4 + 2] * p.z + g.rows[i * 4 + 3];
        }
        return Vec3{out[0], out[1], out[2]};
    };
    const Vec3 centre = to_camera_relative(d.position, camera);
    const Vec3 c = local(centre);
    GIANT_CHECK(std::fabs(c.x) < 1e-5f && std::fabs(c.y) < 1e-5f && std::fabs(c.z) < 1e-5f);
    // Half a size along the decal's own x axis is the box face.
    const Vec3 face = centre + rotate(d.rotation, {1.0f, 0.0f, 0.0f});
    GIANT_CHECK(std::fabs(local(face).x - 0.5f) < 1e-5f);
    const Vec3 top = centre + rotate(d.rotation, {0.0f, 0.25f, 0.0f});
    GIANT_CHECK(std::fabs(local(top).y - 0.5f) < 1e-5f);
}

GIANT_TEST("decals: the wet footprints' pictures: a right foot's, toes at the top, its grooves and its arch dry, each level half the last") {
    for (const WetSole sole : {WetSole::shoe, WetSole::boot, WetSole::bare}) {
        rhi::TextureDesc desc;
        const std::vector<u8> bytes = wet_sole_picture(sole, desc);
        GIANT_CHECK(desc.width == k_wet_sole_width && desc.height == k_wet_sole_height && desc.mips == 10);
        usize all = 0;
        for (u32 m = 0; m < desc.mips; ++m) all += usize{std::max(desc.width >> m, 1u)} * std::max(desc.height >> m, 1u);
        GIANT_CHECK(bytes.size() == all);
        if (bytes.size() != all) continue;
        const auto at = [&](u32 x, u32 y) { return bytes[usize{y} * desc.width + x]; };
        usize wet = 0, rim = 0, inner = 0, outer = 0; // (the waist's: a right foot's inner side is the left)
        for (u32 y = 0; y < desc.height; ++y) {
            for (u32 x = 0; x < desc.width; ++x) {
                const bool w = at(x, y) > 40;
                wet += w ? 1 : 0;
                if (y < 2 || y + 2 >= desc.height || x < 1 || x + 1 >= desc.width) rim += w ? 1 : 0;
                if (y > desc.height / 2 && y < desc.height * 65 / 100) (x < desc.width / 2 ? inner : outer) += w ? 1 : 0;
            }
        }
        const usize texels = usize{desc.width} * desc.height;
        GIANT_CHECK(rim == 0);
        GIANT_CHECK(wet > texels / 6 && wet < texels * 3 / 4);
        if (sole != WetSole::boot) GIANT_CHECK(outer > inner);
        GIANT_CHECK(bytes.back() > 20 && bytes.back() < 200); // (the whole print's mean)
    }
}

GIANT_TEST("decals: a wet decal keeps its shape; unknown shapes are cracks") {
    Decal d;
    d.shape = DecalShape::wet;
    GIANT_CHECK(to_gpu(d, {}).shape == 5);
    d.patch = true;
    GIANT_CHECK(to_gpu(d, {}).shape == (5u | k_decal_patch_bit));
    d.foot = 1;
    GIANT_CHECK(to_gpu(d, {}).shape == (5u | k_decal_patch_bit | k_decal_foot_bit | k_decal_left_bit));
    d.foot = -1;
    GIANT_CHECK(to_gpu(d, {}).shape == (5u | k_decal_patch_bit | k_decal_foot_bit));
    // A foot's picture goes with it (a linear one's), and with a foot's alone.
    d.height_map = 7;
    const DecalTexture texture = [](TextureId id, bool srgb, float) { return id == 7 && !srgb ? 70u : 1u; };
    GIANT_CHECK(to_gpu(d, {}, texture).maps[3] == 70u && to_gpu(d, {}, texture).maps[0] == rhi::k_no_descriptor);
    GIANT_CHECK(to_gpu(d, {}, texture).shape == (5u | k_decal_patch_bit | k_decal_foot_bit));
    // Near the end of its reach it fades as it is, no drier.
    d.opacity = 0.5f;
    d.reach = 10.0f;
    d.position = {0.0, 0.0, 9.0};
    GIANT_CHECK(to_gpu(d, {}, texture).color_opacity[3] == 0.5f);
    GIANT_CHECK(to_gpu(d, {}, texture).color_opacity[0] == decal_fade(10.0f, 9.0f) && decal_fade(10.0f, 9.0f) < 1.0f);
    GIANT_CHECK(to_gpu(d, {}).color_opacity[3] < 0.5f); // (an outline: all in one)
    d.opacity = 1.0f;
    d.reach = 0.0f;
    d.position = {};
    d.foot = 0;
    GIANT_CHECK(to_gpu(d, {}, texture).maps[3] == rhi::k_no_descriptor);
    d.height_map = k_no_texture;
    d.shape = DecalShape::web; // (a wet one's alone)
    GIANT_CHECK(to_gpu(d, {}).shape == 8);
    d.shape = DecalShape::fracture;
    GIANT_CHECK(to_gpu(d, {}).shape == 9);
    d.shape = static_cast<DecalShape>(40);
    GIANT_CHECK(to_gpu(d, {}).shape == static_cast<u32>(DecalShape::cracks));
}

GIANT_TEST("decals: a hole's depth rides in the shape's high bits, in centimetres, for the shapes that show one") {
    Decal d;
    d.shape = DecalShape::splat;
    d.depth = 0.35f;
    const u32 packed = to_gpu(d, {}).shape;
    GIANT_CHECK((packed & 0xffffu) == static_cast<u32>(DecalShape::splat) && (packed >> 16) == 35);
    d.depth = 1000.0f; // (held to the most)
    GIANT_CHECK((to_gpu(d, {}).shape >> 16) == static_cast<u32>(k_max_decal_depth * 100.0f));
    for (const DecalShape flat : {DecalShape::cracks, DecalShape::ring, DecalShape::wet}) {
        d.shape = flat;
        GIANT_CHECK(to_gpu(d, {}).shape == static_cast<u32>(flat));
    }
    d.shape = DecalShape::disc;
    d.depth = 0.0f;
    GIANT_CHECK(to_gpu(d, {}).shape == 0);
    d.depth = 0.004f; // (under half a centimetre: flat)
    GIANT_CHECK(to_gpu(d, {}).shape == 0);
}

GIANT_TEST("decals: a press (a print) is marked, its depth in millimetres; only an image with its height map presses") {
    Decal d;
    d.shape = DecalShape::image;
    d.press = true;
    d.depth = 0.0123f;
    const DecalTexture texture = [](TextureId id, bool, float) { return id + 100; };
    gpu::Decal g = to_gpu(d, {}, texture, 64.0f); // (no height map: neither sunk nor a press, and shows nothing)
    GIANT_CHECK(g.shape == static_cast<u32>(DecalShape::image) && g.color_opacity[3] == 0.0f);
    // Its picture gone (no descriptor): nothing shown, not a grey card.
    d.height_map = 7;
    const DecalTexture gone = [](TextureId, bool, float) { return rhi::k_no_descriptor; };
    GIANT_CHECK(to_gpu(d, {}, gone, 64.0f).color_opacity[3] == 0.0f);
    d.height_map = k_no_texture;
    d.height_map = 7;
    g = to_gpu(d, {}, texture, 64.0f);
    GIANT_CHECK((g.shape & 0xffu) == static_cast<u32>(DecalShape::image) && (g.shape & k_decal_press_bit) != 0 && (g.shape >> 16) == 12);
    d.depth = 1000.0f; // (held to the most a press holds)
    GIANT_CHECK((to_gpu(d, {}, texture, 64.0f).shape >> 16) == static_cast<u32>(k_max_press_depth * 1000.0f));
    d.depth = NAN;
    GIANT_CHECK((to_gpu(d, {}, texture, 64.0f).shape >> 16) == 0);
    // Not a press: a hole's centimetres, no mark.
    GIANT_CHECK(to_gpu(d, {}, texture, 64.0f).color_opacity[3] > 0.0f);
    d.press = false;
    d.depth = 0.2f;
    g = to_gpu(d, {}, texture, 64.0f);
    GIANT_CHECK((g.shape & k_decal_press_bit) == 0 && (g.shape >> 16) == 20);
    // Another shape marked a press: not one.
    d.shape = DecalShape::disc;
    d.press = true;
    GIANT_CHECK((to_gpu(d, {}).shape & k_decal_press_bit) == 0 && (to_gpu(d, {}).shape >> 16) == 20);
    // A print with no picture is not even binned.
    const Camera cam(64, 64);
    std::vector<Decal> prints(2);
    for (Decal& p : prints) {
        p.position = {0.0, 0.0, -10.0};
        p.shape = DecalShape::image;
        p.press = true;
    }
    prints[1].height_map = 3;
    DecalBins bins;
    bin_decals(prints, {}, cam.view_proj, cam.frustum, 64, 64, bins, texture);
    GIANT_CHECK(bins.decals.size() == 1 && (bins.decals[0].shape & k_decal_press_bit) != 0);
}

GIANT_TEST("decals: an image keeps its shape and takes its maps' descriptors, the colour map as sRGB; it sinks only with a height map") {
    Decal d;
    d.shape = DecalShape::image;
    d.depth = 0.2f;
    d.color_map = 11;
    d.normal_map = 12;
    d.roughness_map = 13;
    d.height_surface = 0.75f;
    std::vector<std::pair<TextureId, bool>> asked;
    const DecalTexture texture = [&](TextureId id, bool srgb, float pixels) {
        asked.emplace_back(id, srgb);
        GIANT_CHECK(pixels == 64.0f);
        return id == 13 ? rhi::k_no_descriptor : id + 100; // (13: not loaded yet)
    };
    gpu::Decal g = to_gpu(d, {}, texture, 64.0f);
    GIANT_CHECK(g.shape == static_cast<u32>(DecalShape::image)); // (no height map: flat, whatever its depth)
    GIANT_CHECK(g.maps[0] == 111 && g.maps[1] == 112 && g.maps[2] == rhi::k_no_descriptor && g.maps[3] == rhi::k_no_descriptor);
    GIANT_CHECK(asked.size() == 3 && asked[0].first == 11 && asked[0].second && !asked[1].second && !asked[2].second);
    GIANT_CHECK(g.height_surface == 0.75f);
    d.height_map = 14;
    g = to_gpu(d, {}, texture, 64.0f);
    GIANT_CHECK((g.shape & 0xffffu) == static_cast<u32>(DecalShape::image) && (g.shape >> 16) == 20 && g.maps[3] == 114);
    // With no textures to ask (a test, a view without them): its colour alone, flat.
    g = to_gpu(d, {});
    GIANT_CHECK(g.shape == static_cast<u32>(DecalShape::image) && g.maps[0] == rhi::k_no_descriptor);
    // Another shape's maps are not read.
    d.shape = DecalShape::disc;
    asked.clear();
    g = to_gpu(d, {}, texture, 64.0f);
    GIANT_CHECK(asked.empty() && g.maps[0] == rhi::k_no_descriptor);
}

GIANT_TEST("decals: a reach fades a decal out over its last quarter and leaves it out past it") {
    GIANT_CHECK(decal_fade(0.0f, 1e6f) == 1.0f); // (none: any distance)
    GIANT_CHECK(decal_fade(100.0f, 0.0f) == 1.0f && decal_fade(100.0f, 75.0f) == 1.0f);
    GIANT_CHECK(decal_fade(100.0f, 100.0f) == 0.0f && decal_fade(100.0f, 500.0f) == 0.0f);
    float before = 1.0f;
    for (float at = 75.0f; at <= 100.0f; at += 1.0f) { // never up again, no step
        const float now = decal_fade(100.0f, at);
        GIANT_CHECK(now <= before && before - now < 0.07f);
        before = now;
    }
    Decal d;
    d.opacity = 0.8f;
    d.reach = 40.0f;
    d.position = {0.0, 0.0, -20.0};
    GIANT_CHECK(to_gpu(d, {}).color_opacity[3] == 0.8f);
    d.position = {0.0, 0.0, -35.0};
    const float faded = to_gpu(d, {}).color_opacity[3];
    GIANT_CHECK(faded > 0.3f && faded < 0.5f); // (half way through the fade)
    // Binned: the one past its reach is not there (nor asked for its textures), the others are.
    const Camera cam(320, 160);
    std::vector<Decal> decals(3, d);
    decals[0].position = {0.0, 0.0, -20.0};
    decals[1].position = {0.0, 0.0, -41.0};
    decals[2].position = {0.0, 0.0, -41.0};
    decals[2].reach = 0.0f;
    decals[1].shape = DecalShape::image;
    decals[1].color_map = 5;
    u32 asked = 0;
    DecalBins bins;
    bin_decals(decals, {}, cam.view_proj, cam.frustum, 320, 160, bins, [&](TextureId, bool, float) { return ++asked; });
    GIANT_CHECK(bins.decals.size() == 2 && asked == 0);
}

GIANT_TEST("decals: an image in view asks for its textures at the size it is on screen") {
    const Camera cam(320, 160);
    std::vector<Decal> decals(2);
    for (Decal& d : decals) {
        d.shape = DecalShape::image;
        d.color_map = 5;
    }
    decals[0].position = {0.0, 0.0, -4.0};
    decals[1].position = {0.0, 0.0, -40.0};
    std::vector<float> pixels;
    DecalBins bins;
    bin_decals(decals, {}, cam.view_proj, cam.frustum, 320, 160, bins, [&](TextureId, bool, float p) {
        pixels.push_back(p);
        return 7u;
    });
    GIANT_CHECK(bins.decals.size() == 2 && pixels.size() == 2);
    GIANT_CHECK(pixels[0] > 4.0f * pixels[1] && pixels[1] >= 1.0f && pixels[0] <= 320.0f);
    GIANT_CHECK(bins.decals[0].maps[0] == 7);
}

GIANT_TEST("decals: limits drop decals, not the frame") {
    const Camera cam(4096, 2048);
    std::vector<Decal> decals(k_max_decal_entries / (256 * 128) + 4);
    for (Decal& d : decals) d.size = {50.0f, 50.0f, 50.0f}; // each covers the screen
    DecalBins bins;
    bin_decals(decals, {}, cam.view_proj, cam.frustum, 4096, 2048, bins);
    GIANT_CHECK(bins.overflow);
    GIANT_CHECK(bins.entries.size() <= k_max_decal_entries);
    GIANT_CHECK(!bins.decals.empty());
}

GIANT_TEST("decals: a picture larger than the screen has the screen's tiles and room for as many") {
    std::vector<Decal> decals(100);
    for (Decal& d : decals) d.size = {50.0f, 50.0f, 50.0f}; // each covers the screen
    const Camera small(1920, 1080);
    DecalBins screen, large;
    bin_decals(decals, {}, small.view_proj, small.frustum, 1920, 1080, screen);
    GIANT_CHECK(!screen.overflow && screen.decals.size() == 100);
    for (const u32 halvings : {1u, 2u, 3u}) {
        const Camera cam(1920u << halvings, 1080u << halvings);
        bin_decals(decals, {}, cam.view_proj, cam.frustum, 1920u << halvings, 1080u << halvings, large, {}, halvings);
        GIANT_CHECK(!large.overflow && large.halvings == halvings && large.columns == screen.columns && large.rows == screen.rows);
        GIANT_CHECK(large.tiles == screen.tiles && large.entries == screen.entries);
    }
    // Small ones, each in the tiles of the pixels it covers, at whatever size.
    for (usize i = 0; i < decals.size(); ++i) {
        decals[i].size = {0.4f, 0.4f, 0.4f};
        decals[i].position = {double(i % 10) - 4.5, double(i / 10) * 0.5 - 2.25, -10.0};
    }
    bin_decals(decals, {}, small.view_proj, small.frustum, 1920, 1080, screen);
    const Camera cam(1920 * 4, 1080 * 4);
    bin_decals(decals, {}, cam.view_proj, cam.frustum, 1920 * 4, 1080 * 4, large, {}, 2);
    GIANT_CHECK(screen.decals.size() == 100 && large.tiles == screen.tiles && large.entries == screen.entries);
}

GIANT_TEST("decals: materials and decals reach the frame; draw calls stay the same") {
    rhi::DeviceDesc desc;
    desc.backend = rhi::Backend::null;
    auto device = rhi::create_device(desc);
    auto renderer = Renderer::create(*device);
    GIANT_CHECK(renderer != nullptr);
    rhi::TextureDesc t;
    t.width = 256;
    t.height = 128;
    t.format = rhi::Format::rgba8_srgb;
    t.usage = rhi::TextureUsage::render_target;
    const rhi::TextureHandle target = device->create_texture(t);
    const auto draw = [&](const FrameInput& frame) {
        rhi::CommandList* cmd = device->begin_frame(nullptr);
        renderer->render(*cmd, target, frame);
        device->end_frame();
        return renderer->last_stats();
    };
    // A kit-like crowd: 2,000 instances of 2 meshes sharing 3 materials.
    std::vector<Instance> instances(2000);
    for (usize i = 0; i < instances.size(); ++i) {
        instances[i].mesh = renderer->builtin(i % 2 ? BuiltinMesh::cube : BuiltinMesh::sphere);
        instances[i].position = {static_cast<double>(i % 50) - 25.0, 0.0, -20.0 - static_cast<double>(i / 50)};
        instances[i].material = static_cast<u32>(i % 4); // 3 is out of range: the default
    }
    std::vector<Material> materials(3);
    std::vector<Decal> decals(2);
    decals[0].position = {0.0, 0.0, -25.0};
    decals[0].size = {10.0f, 4.0f, 10.0f};
    decals[1].position = {0.0, 0.0, 40.0}; // behind: not in view
    FrameInput frame;
    frame.instances = instances;
    frame.materials = materials;
    frame.decals = decals;
    frame.settings.gpu_culling = false;
    RenderStats s = draw(frame);
    GIANT_CHECK(s.materials == 3 && s.decals == 1 && !s.decal_overflow);
    GIANT_CHECK(s.draws == 3); // clusters, multisampling's sorting, shading
    frame.instances = std::span<const Instance>(instances).first(10);
    GIANT_CHECK(draw(frame).draws == 3); // fewer instances, same passes
    frame.settings.debug_view = DebugView::clusters;
    GIANT_CHECK(draw(frame).decals == 0); // debug views show geometry only
    device->destroy(target);
    renderer.reset();
    device->wait_idle();
    GIANT_CHECK(device->validation_errors() == 0);
}
