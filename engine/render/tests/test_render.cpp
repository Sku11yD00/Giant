#include "measured_frame.h"

#include "giant/geometry/mesh.h"
#include "giant/render/renderer.h"

#include "giant_test.h"
#include "gpu_layout.h"
#include "season_color.h"
#include "instance_store.h"
#include "shadow_pages.h"
#include "streaming.h"

#include <algorithm>
#include <utility>
#include <array>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdlib>
#include <cstdio>
#include <cstring>
#include <limits>
#include <optional>
#include <set>
#include <string>
#include <vector>

using namespace giant;
using namespace giant::render;

namespace {

Vec3 project(const Mat4& m, const Vec3& p) {
    const Vec4 c = m * Vec4{p.x, p.y, p.z, 1.0f};
    return {c.x / c.w, c.y / c.w, c.z / c.w};
}

} // namespace

GIANT_TEST("render: the camera projects reverse-Z with no far plane") {
    View view;
    view.near_plane = 0.5f;
    view.vertical_fov_degrees = 90.0f;
    const Mat4 vp = Renderer::view_projection(view, 2.0f);
    // Straight ahead (-Z) lands in the centre; depth is near / distance.
    const Vec3 ahead = project(vp, {0, 0, -10});
    GIANT_CHECK_NEAR(ahead.x, 0.0, 1e-6);
    GIANT_CHECK_NEAR(ahead.y, 0.0, 1e-6);
    GIANT_CHECK_NEAR(ahead.z, 0.05, 1e-6);
    GIANT_CHECK_NEAR(project(vp, {0, 0, -0.5f}).z, 1.0, 1e-6);
    GIANT_CHECK(project(vp, {0, 0, -1e7f}).z > 0.0f); // 10 000 km away is still in front
    // 90 degrees vertically: 45 degrees up is the top edge; aspect 2 widens x.
    GIANT_CHECK_NEAR(project(vp, {0, 10, -10}).y, 1.0, 1e-5);
    GIANT_CHECK_NEAR(project(vp, {20, 0, -10}).x, 1.0, 1e-5);

    // Turning the camera 90 degrees left (yaw +90) makes -X the view direction.
    view.orientation = quat_from_euler({0.0f, 90.0f, 0.0f});
    const Vec3 left = project(Renderer::view_projection(view, 1.0f), {-10, 0, 0});
    GIANT_CHECK_NEAR(left.x, 0.0, 1e-5);
    GIANT_CHECK_NEAR(left.z, 0.05, 1e-5);
}

GIANT_TEST("render: the scene is one raster draw, the samples sorted and one shading pass on the null device") {
    rhi::DeviceDesc desc;
    desc.backend = rhi::Backend::null;
    auto device = rhi::create_device(desc);
    auto renderer = Renderer::create(*device);
    GIANT_CHECK(renderer != nullptr);
    if (renderer == nullptr) {
        return;
    }
    rhi::TextureDesc target_desc;
    target_desc.width = 64;
    target_desc.height = 32;
    target_desc.format = rhi::Format::rgba8_srgb;
    target_desc.usage = rhi::TextureUsage::render_target;
    const rhi::TextureHandle target = device->create_texture(target_desc);

    std::vector<Instance> instances(4);
    instances[0].mesh = renderer->builtin(BuiltinMesh::cube);
    instances[1].mesh = renderer->builtin(BuiltinMesh::sphere);
    instances[2].mesh = renderer->builtin(BuiltinMesh::cube);
    instances[3].mesh = 999; // unknown: skipped
    for (usize i = 0; i < instances.size(); ++i) {
        instances[i].position = {static_cast<double>(i) * 2.0 - 3.0, 0.0, -6.0}; // in view
    }
    FrameInput frame = measured_frame();
    frame.instances = instances;
    frame.lighting.background = {0.5f, 0.0f, 0.0f};
    frame.settings.gpu_culling = false; // exact stats on the CPU

    for (int i = 0; i < 2; ++i) { // the second frame reuses the targets
        rhi::CommandList* cmd = device->begin_frame(nullptr);
        renderer->render(*cmd, target, frame);
        device->end_frame();
    }
    GIANT_CHECK(renderer->last_stats().draws == 3); // clusters, multisampling's sorting, then shading
    GIANT_CHECK(renderer->last_stats().multisampled);
    GIANT_CHECK(renderer->last_stats().instances == 3);
    GIANT_CHECK(renderer->last_stats().clusters >= 3);
    GIANT_CHECK(!renderer->last_stats().from_gpu);
    // The near light; screen reflections; exposure and tone mapping; SMAA: edges, weights, blend.
    GIANT_CHECK(renderer->last_stats().near_light);
    GIANT_CHECK(renderer->last_stats().post_draws == 6);
    GIANT_CHECK(device->last_frame_stats().draws == 3 + 6);
    // The background is cleared as linear colour: 0.5 is sRGB byte 188.
    const auto pixels = device->read_texture(target);
    GIANT_CHECK(pixels.size() == 64 * 32 * 4 && pixels[0] == 188 && pixels[1] == 0);

    // A resized target gets a matching depth target (the null device checks).
    device->destroy(target);
    target_desc.width = 100;
    const rhi::TextureHandle bigger = device->create_texture(target_desc);
    rhi::CommandList* cmd = device->begin_frame(nullptr);
    renderer->render(*cmd, bigger, frame);
    device->end_frame();
    device->destroy(bigger);
}

namespace {
// A material texture's description.
rhi::TextureDesc material_desc(u32 width, u32 height, rhi::Format format) {
    rhi::TextureDesc d;
    d.width = width;
    d.height = height;
    d.format = format;
    d.usage = rhi::TextureUsage::sampled;
    return d;
}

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
        t.width = 1920; // LOD depends on the pixel size
        t.height = 1080;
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
    // Draws until streaming has loaded what the view asks for (CPU culling:
    // requests load the next frame).
    RenderStats settle(const FrameInput& frame) {
        RenderStats s = draw(frame);
        for (int i = 0; i < 16 && (s.streamed_in > 0 || s.waiting > 0); ++i) {
            s = draw(frame);
        }
        return draw(frame);
    }
};
} // namespace

GIANT_TEST("render: detail follows distance, the error setting and the view") {
    NullScene s;
    GIANT_CHECK(s.renderer != nullptr);
    if (s.renderer == nullptr) return;
    std::vector<Instance> instances(1);
    instances[0].mesh = s.renderer->builtin(BuiltinMesh::sphere);
    instances[0].scale = {10, 10, 10};
    FrameInput frame = measured_frame();
    frame.instances = instances;
    frame.settings.gpu_culling = false; // the CPU cut, with same-frame stats
    const auto at = [&](double distance, float error = 1.0f) {
        instances[0].position = {0.0, 0.0, -distance};
        frame.settings.lod_error_pixels = error;
        return s.settle(frame);
    };
    const RenderStats near = at(8.0);
    const RenderStats mid = at(80.0);
    const RenderStats far = at(2000.0);
    GIANT_CHECK(near.triangles > mid.triangles && mid.triangles > far.triangles && far.triangles > 0);
    GIANT_CHECK(near.draws == 3 && far.draws == 3 && near.instances == 1);
    GIANT_CHECK(at(80.0, 8.0f).triangles < mid.triangles); // more error allowed: fewer triangles
    // Behind the camera: nothing drawn (only the shading pass runs).
    instances[0].position = {0.0, 0.0, 50.0};
    const RenderStats behind = s.draw(frame);
    GIANT_CHECK(behind.draws == 2 && behind.clusters == 0 && behind.triangles == 0);
    // Debug views draw the same clusters.
    instances[0].position = {0.0, 0.0, -80.0};
    frame.settings.lod_error_pixels = 1.0f;
    for (const DebugView v : {DebugView::clusters, DebugView::lod_levels, DebugView::triangles}) {
        frame.settings.debug_view = v;
        GIANT_CHECK(s.draw(frame).clusters == mid.clusters);
    }
}

GIANT_TEST("render: an always-mesh instance is never left to the far field") {
    NullScene s;
    if (s.renderer == nullptr) return;
    std::vector<Instance> instances(2);
    instances[0].mesh = s.renderer->builtin(BuiltinMesh::sphere);
    instances[0].scale = {10, 10, 10};
    instances[0].position = {0.0, 0.0, -1000.0};
    instances[1] = instances[0];
    instances[1].position = {20.0, 0.0, -1000.0};
    instances[1].always_mesh = true; // a terrain tile, say
    FrameInput frame = measured_frame();
    frame.instances = instances;
    frame.settings.gpu_culling = false;
    frame.settings.far_field_distance = 500.0f;
    frame.settings.voxel_ms_per_frame = 50.0f;
    RenderStats st = s.settle(frame);
    for (int i = 0; i < 200 && st.voxel_pending > 0; ++i) st = s.draw(frame);
    st = s.draw(frame);
    // Both are in the voxel world; only the ordinary one is left to it.
    GIANT_CHECK(st.far_field && st.far_culled == 1 && st.instances == 1);
    bool solid = false;
    for (const VoxelProbeLevel& l : s.renderer->probe_voxels({20.0, 0.0, -1000.0})) {
        solid = solid || std::string(l.state) == "solid";
    }
    GIANT_CHECK(solid);
    instances[0].always_mesh = true;
    st = s.draw(frame);
    GIANT_CHECK(st.far_culled == 0 && st.instances == 2);
}

GIANT_TEST("render: small instances past the far-field distance are left to the voxel world") {
    NullScene s;
    if (s.renderer == nullptr) return;
    std::vector<Instance> instances(2);
    instances[0].mesh = s.renderer->builtin(BuiltinMesh::sphere);
    instances[0].scale = {10, 10, 10};
    instances[0].position = {0.0, 0.0, -1000.0};
    instances[1] = instances[0];
    instances[1].position = {0.0, 0.0, -100.0};
    FrameInput frame = measured_frame();
    frame.instances = instances;
    frame.settings.gpu_culling = false;
    frame.settings.far_field_distance = 500.0f;
    frame.settings.voxel_ms_per_frame = 50.0f;
    // Draws until streaming and the voxel world have caught up.
    const auto settle = [&] {
        RenderStats st = s.settle(frame);
        for (int i = 0; i < 200 && st.voxel_pending > 0; ++i) {
            st = s.draw(frame);
        }
        return s.draw(frame);
    };
    // The first frame: its voxels are not built yet, so it stays a mesh.
    frame.settings.voxel_ms_per_frame = 0.0f;
    RenderStats st = s.draw(frame);
    GIANT_CHECK(st.far_field && st.far_culled == 0);
    frame.settings.voxel_ms_per_frame = 50.0f;
    st = settle();
    GIANT_CHECK(st.far_field && st.far_culled == 1 && st.instances == 1);
    // Straddling the distance: still a mesh.
    instances[0].position = {0.0, 0.0, -503.0};
    st = s.draw(frame);
    GIANT_CHECK(st.far_culled == 0 && st.instances == 2);
    // Moved far out: a mesh until its voxels are rebuilt where it went
    // (with no time to spare, that takes frames).
    instances[0].position = {0.0, 0.0, -1000.0};
    frame.settings.voxel_ms_per_frame = 0.0f;
    GIANT_CHECK(s.draw(frame).far_culled == 0);
    frame.settings.voxel_ms_per_frame = 50.0f;
    GIANT_CHECK(settle().far_culled == 1);
    // Too large to be left to the voxels: a mesh however far.
    instances[0].scale = {120, 120, 120}; // radius 60 m (the sphere's is 0.5)
    st = settle();
    GIANT_CHECK(st.far_culled == 0 && st.instances == 2);
    frame.settings.far_field_max_radius = 100.0f; // rebuilds the voxel world with it a stand-in
    frame.settings.voxel_ms_per_frame = 0.0f; // (which takes frames)
    GIANT_CHECK(s.draw(frame).far_culled == 0);
    frame.settings.voxel_ms_per_frame = 50.0f;
    GIANT_CHECK(settle().far_culled == 1);
    // Past the voxel world's coarsest window (about 30 km): a mesh, or it would vanish.
    instances[0].scale = {10, 10, 10};
    instances[0].position = {0.0, 0.0, -40000.0};
    st = settle();
    GIANT_CHECK(st.far_culled == 0 && st.instances == 2);
    // Off, with the voxel world frozen or in a debug view: every instance is a mesh.
    instances[0].position = {0.0, 0.0, -1000.0};
    GIANT_CHECK(settle().far_culled == 1);
    frame.settings.voxel_far_field = false;
    st = s.draw(frame);
    GIANT_CHECK(!st.far_field && st.far_culled == 0 && st.instances == 2);
    frame.settings.voxel_far_field = true;
    frame.settings.voxel_world = false;
    GIANT_CHECK(s.draw(frame).far_culled == 0);
    frame.settings.voxel_world = true;
    for (const DebugView v : {DebugView::clusters, DebugView::lod_levels, DebugView::triangles, DebugView::voxels}) {
        frame.settings.debug_view = v;
        GIANT_CHECK(s.draw(frame).far_culled == 0);
    }
    // GPU culling leaves the same instances out (it never sees them).
    frame.settings.debug_view = DebugView::lit;
    frame.settings.gpu_culling = true;
    GIANT_CHECK(settle().far_culled == 1);
}

GIANT_TEST("render: instances by world cell are drawn and left to the far field as one by one") {
    // Cells near (drawn whole), far (each asked only whether the voxel world holds it) and straddling the
    // far field's distance, with instances of no mesh among them and an always-mesh one far off: the same
    // instances drawn and left to the voxel world with the cells given as without them.
    NullScene s;
    if (s.renderer == nullptr) return;
    std::vector<Instance> instances;
    std::vector<CellRange> cells;
    const MeshId sphere = s.renderer->builtin(BuiltinMesh::sphere);
    const auto cell = [&](double x, double z, u32 count, u64 version) {
        const u32 first = static_cast<u32>(instances.size());
        for (u32 i = 0; i < count; ++i) {
            Instance in;
            in.mesh = i % 5 == 3 ? k_no_mesh : sphere;
            in.scale = {4, 4, 4};
            in.position = {x + 6.0 * (i % 4), 0.0, z - 6.0 * (i / 4)};
            instances.push_back(in);
        }
        CellRange c;
        c.first = first;
        c.count = count;
        c.version = version;
        cells.push_back(c);
    };
    cell(0.0, -60.0, 12, 1);     // near
    cell(0.0, -1000.0, 12, 2);   // far
    cell(-510.0, 0.0, 96, 3);    // straddling 500 m: by square, some within, some across, some past
    cell(300.0, -1200.0, 12, 4); // far, one always a mesh
    instances[cells[3].first + 1].always_mesh = true;
    cell(40.0, -900.0, 12, 6); // far, of several materials
    for (u32 i = 0; i < 12; ++i) instances[cells[4].first + i].material = std::array<u32, 5>{0, 2, 3, 4, 5}[i % 5];
    cell(-40.0, -80.0, 8, 7); // near, with glass
    instances[cells[5].first + 2].material = 1;
    cell(60.0, -2000.0, 4, 10); // far, always meshes only (a ground tile alone): drawn whole, never the voxel world's
    for (u32 i = 0; i < 4; ++i) instances[cells[6].first + i].always_mesh = true;
    cell(-200.0, -40.0, 90, 40); // near, more materials than a cell's look keeps (64): one by one
    for (u32 i = 0; i < 90; ++i) instances[cells[7].first + i].material = 6 + i;
    std::vector<Material> materials(96);
    materials[1].glass = true;
    FrameInput frame = measured_frame();
    frame.instances = instances;
    frame.materials = materials;
    frame.settings.far_field_distance = 500.0f;
    frame.settings.voxel_ms_per_frame = 50.0f;
    const auto settle = [&] {
        RenderStats st = s.settle(frame);
        for (int i = 0; i < 200 && st.voxel_pending > 0; ++i) st = s.draw(frame);
        return s.draw(frame);
    };
    // The same instances drawn, casting and left to the voxel world, and glass seen the same.
    std::vector<u32> drawn;
    std::vector<u8> casting;
    const auto keep = [&] {
        drawn.assign(s.renderer->drawn_instances().begin(), s.renderer->drawn_instances().end());
        casting.assign(s.renderer->casting_instances().begin(), s.renderer->casting_instances().end());
    };
    const auto same = [&](const RenderStats& a, const RenderStats& b) {
        const std::span<const u32> d = s.renderer->drawn_instances();
        const std::span<const u8> c = s.renderer->casting_instances();
        return a.far_culled == b.far_culled && a.glass == b.glass &&
               std::equal(d.begin(), d.end(), drawn.begin(), drawn.end()) &&
               std::equal(c.begin(), c.end(), casting.begin(), casting.end());
    };
    const RenderStats alone = settle();
    keep();
    GIANT_CHECK(alone.far_field && alone.far_culled > 10 && drawn.size() > 15 && alone.glass);
    GIANT_CHECK(alone.cells_whole == 0 && alone.cells_past == 0 && !casting.empty());
    frame.cells = cells;
    RenderStats by_cell = s.draw(frame);
    GIANT_CHECK(same(by_cell, alone));
    GIANT_CHECK(by_cell.cells_whole >= 2 && by_cell.cells_past >= 1 && by_cell.cells_split >= 1); // (split: by square)
    GIANT_CHECK(by_cell.cells_looked == cells.size());
    by_cell = s.draw(frame); // (the cells' looks kept from the frame before)
    GIANT_CHECK(same(by_cell, alone) && by_cell.cells_held >= 1); // (a far cell held whole: asked once)
    GIANT_CHECK(by_cell.cells_looked == 0);
    {
        // A cell comes in before the others (here the near one handed over as two new ones), so every
        // cell after it is one further on in the list: each keeps what was known of it, only the new
        // ones looked over; the same drawn and left to the voxel world.
        std::vector<CellRange> more = cells;
        more[0].count = 6;
        more[0].version = 20;
        CellRange second = cells[0];
        second.first += 6;
        second.count = 6;
        second.version = 21;
        more.insert(more.begin() + 1, second);
        frame.cells = more;
        u32 looked = 0;
        RenderStats st;
        for (int i = 0; i < 2; ++i) { // (in the frame or the next: the cell list changed, so not before the mesh tables are)
            st = s.draw(frame);
            looked += st.cells_looked;
        }
        GIANT_CHECK(looked == 2 && same(st, alone));
        // ...and as before: the near one looked over again (gone from the list, what was known of it went).
        frame.cells = cells;
        looked = 0;
        for (int i = 0; i < 2; ++i) looked += s.draw(frame).cells_looked;
        GIANT_CHECK(looked == 1);
    }
    by_cell = s.draw(frame);
    GIANT_CHECK(same(by_cell, alone) && by_cell.cells_looked == 0);
    // Only the cell of too many materials was looked at one by one: the one of five is held or split as any.
    GIANT_CHECK(by_cell.cells_whole + by_cell.cells_past + by_cell.cells_split == cells.size() - 1);
    {
        // A cell changed only in an always mesh (a ground tile made finer under a tower): made new from that
        // one alone, and all as when the whole cell is looked over.
        const Instance was = instances[cells[3].first + 1];
        Instance& tile = instances[cells[3].first + 1];
        u64 version = 30;
        const auto change = [&](u32 first, u32 count, bool promised) {
            cells[3].prev_version = promised ? cells[3].version : 0;
            cells[3].changed_first = first;
            cells[3].changed_count = count;
            cells[3].version = version++;
            frame.cells = cells;
            return s.draw(frame);
        };
        const auto as_afresh = [&](const RenderStats& renewed) {
            keep();
            const RenderStats afresh = change(0, 0, false);
            return afresh.cells_looked == 1 && afresh.cells_renewed == 0 && same(afresh, renewed) &&
                   afresh.cells_past == renewed.cells_past && afresh.cells_whole == renewed.cells_whole;
        };
        tile.mesh = s.renderer->builtin(BuiltinMesh::cube);
        tile.material = 3; // (new to the cell, as the mesh is)
        RenderStats st = change(1, 1, true);
        GIANT_CHECK(st.cells_renewed == 1 && st.cells_looked == 0 && as_afresh(st));
        // (Glass now: it casts no more. The materials' slots follow it.)
        tile.material = 1;
        st = change(1, 1, true);
        GIANT_CHECK(st.cells_renewed == 1 && st.cells_looked == 0);
        GIANT_CHECK(s.renderer->casting_instances()[cells[3].first + 1] == 0 && as_afresh(st));
        tile.material = 3;
        st = change(1, 1, true);
        GIANT_CHECK(st.cells_renewed == 1 && s.renderer->casting_instances()[cells[3].first + 1] == 1 && as_afresh(st));
        // A piece moved among the cell's places, and the tile with it: from the two alone too.
        const Instance piece = instances[cells[3].first];
        instances[cells[3].first].position.x += 3.0;
        st = change(0, 2, true);
        GIANT_CHECK(st.cells_renewed == 1 && st.cells_looked == 0);
        instances[cells[3].first] = piece;
        st = change(0, 2, true);
        GIANT_CHECK(st.cells_renewed == 1 && st.cells_looked == 0);
        // One of a material not its own before, or that starts to move, comes to rest: the whole cell.
        instances[cells[3].first].material = 4;
        st = change(0, 1, true);
        GIANT_CHECK(st.cells_renewed == 0 && st.cells_looked == 1);
        instances[cells[3].first] = piece;
        change(0, 1, false);
        instances[cells[3].first].moves = true;
        st = change(0, 1, true);
        GIANT_CHECK(st.cells_renewed == 0 && st.cells_looked == 1);
        instances[cells[3].first] = piece;
        st = change(0, 1, true);
        GIANT_CHECK(st.cells_renewed == 0 && st.cells_looked == 1);
        // One no longer an always mesh, gone, or out of the cell's places: the whole cell looked over.
        tile.always_mesh = false;
        st = change(1, 1, true);
        GIANT_CHECK(st.cells_renewed == 0 && st.cells_looked == 1);
        tile = was;
        change(1, 1, false);
        tile.position.x += 500.0;
        st = change(1, 1, true);
        GIANT_CHECK(st.cells_renewed == 0 && st.cells_looked == 1);
        tile = was;
        change(1, 1, false);
        tile.mesh = k_no_mesh;
        st = change(1, 1, true);
        GIANT_CHECK(st.cells_renewed == 0 && st.cells_looked == 1);
        tile = was;
        change(1, 1, false);
        st = change(1, 1000, true); // (a promise past the cell's end: not taken)
        GIANT_CHECK(st.cells_renewed == 0 && st.cells_looked == 1);
    }
    by_cell = settle();
    GIANT_CHECK(by_cell.cells_looked == 0);
    // Never a tree missing, even before the voxel world has caught up: each with a mesh drawn or held.
    u32 with_mesh = 0;
    for (const Instance& in : instances) with_mesh += in.mesh != k_no_mesh ? 1u : 0u;
    const auto all_there = [&](const RenderStats& st) {
        return s.renderer->drawn_instances().size() + st.far_culled == with_mesh;
    };
    GIANT_CHECK(all_there(by_cell) && by_cell.far_culled > alone.far_culled / 2);
    // One far tree of the straddling cell and one of a far cell moved a little (new versions): drawn as
    // meshes with their squares until the voxel world has them again (never missing), then as before.
    instances[cells[2].first + 95].position.x += 0.5;
    instances[cells[1].first + 1].position.x += 0.5;
    cells[1].version = 11;
    cells[2].version = 12;
    frame.instances = instances;
    frame.cells = cells;
    by_cell = s.draw(frame);
    GIANT_CHECK(all_there(by_cell) && by_cell.far_culled <= alone.far_culled); // (the voxel world may have them already)
    by_cell = settle();
    GIANT_CHECK(all_there(by_cell) && by_cell.far_culled == alone.far_culled);
    // The glass made solid: none, by cell and not.
    instances[cells[5].first + 2].material = 0;
    frame.instances = instances;
    frame.cells = {};
    const RenderStats no_glass = s.draw(frame);
    keep();
    cells[5].version = 8;
    frame.cells = cells;
    by_cell = s.draw(frame);
    GIANT_CHECK(!no_glass.glass && same(by_cell, no_glass));
    // The camera turned and moved: the same again, by cell and not.
    frame.view.position = {-300.0, 20.0, -400.0};
    by_cell = settle();
    keep();
    frame.cells = {};
    const RenderStats moved = s.draw(frame);
    GIANT_CHECK(same(moved, by_cell));
    // A cell changed (a new version): looked at again. Its far instances brought near are meshes.
    frame.view.position = {};
    for (u32 i = cells[1].first; i < cells[1].first + cells[1].count; ++i) instances[i].position.z += 900.0;
    cells[1].version = 5;
    frame.cells = cells;
    by_cell = settle();
    keep();
    frame.cells = {};
    const RenderStats changed = s.draw(frame);
    GIANT_CHECK(same(changed, by_cell) && changed.far_culled < alone.far_culled);
    // A mesh made again under the same id with larger bounds, the cell unchanged: looked at again (a cell
    // wholly within the far field's distance with the small mesh is no longer with the large one).
    const MeshId small = s.renderer->add_mesh(geometry::build_clusters(geometry::make_cube()));
    for (u32 i = cells[0].first; i < cells[0].first + cells[0].count; ++i) {
        if (instances[i].mesh != k_no_mesh) instances[i].mesh = small;
        instances[i].position.z -= 400.0; // about 460 to 480 m off
    }
    cells[0].version = 9;
    frame.instances = instances;
    frame.cells = cells;
    settle();
    const u32 whole_small = s.draw(frame).cells_whole;
    s.renderer->remove_mesh(small);
    auto big = geometry::make_cube();
    for (geometry::Vertex& v : big.vertices) v.position = v.position * 80.0f;
    GIANT_CHECK(s.renderer->add_mesh(geometry::build_clusters(big)) == small);
    frame.cells = {};
    const RenderStats rebuilt = settle();
    keep();
    frame.cells = cells;
    by_cell = s.draw(frame);
    GIANT_CHECK(same(by_cell, rebuilt) && by_cell.cells_whole + 1 == whole_small);
}

GIANT_TEST("render: a cell of up to 64 meshes and materials is drawn whole, each instance casting by its own") {
    NullScene s;
    if (s.renderer == nullptr) return;
    std::vector<Material> materials(100);
    materials[63].glass = true; // (casts no shadow)
    materials[70].glass = true;
    std::vector<Instance> instances;
    std::vector<CellRange> cells(1);
    FrameInput frame = measured_frame();
    frame.materials = materials;
    u64 version = 1;
    // Pieces of `count` materials, in runs and out of order, and a ground tile (always a mesh) of `tile`.
    const auto build = [&](u32 count, u32 tile) {
        instances.clear();
        for (u32 i = 0; i < count * 3; ++i) {
            Instance in;
            in.mesh = s.renderer->builtin(i % 2 == 0 ? BuiltinMesh::sphere : BuiltinMesh::cube);
            in.material = i < count ? i : (i * 7) % count;
            in.position = {static_cast<double>(i % 16) - 8.0, static_cast<double>(i / 16), -30.0};
            instances.push_back(in);
        }
        Instance ground;
        ground.mesh = s.renderer->builtin(BuiltinMesh::cube);
        ground.material = tile;
        ground.always_mesh = true;
        ground.position = {0.0, 1.0, -30.0};
        instances.push_back(ground);
        cells[0] = {};
        cells[0].count = static_cast<u32>(instances.size());
        cells[0].version = version++;
        frame.instances = instances;
        frame.cells = cells;
    };
    const auto casts_right = [&] {
        const std::span<const u8> casting = s.renderer->casting_instances();
        bool right = casting.size() == instances.size();
        for (usize i = 0; right && i < instances.size(); ++i) {
            right = (casting[i] != 0) == !materials[instances[i].material].glass;
        }
        return right && s.renderer->drawn_instances().size() == instances.size();
    };
    build(64, 5);
    s.settle(frame);
    RenderStats st = s.draw(frame);
    GIANT_CHECK(st.cells_whole == 1 && casts_right());
    // The tile of a 65th material: too many, one by one and drawn the same.
    build(64, 70);
    st = s.draw(frame);
    GIANT_CHECK(st.cells_whole == 0 && casts_right());
    build(65, 5);
    st = s.draw(frame);
    GIANT_CHECK(st.cells_whole == 0 && casts_right());
    // 40 materials, the tile's one of theirs, then glass of its own, then theirs again: renewed alone.
    build(40, 5);
    st = s.draw(frame);
    GIANT_CHECK(st.cells_whole == 1 && casts_right());
    for (const u32 tile : {70u, 6u, 63u, 80u}) {
        instances.back().material = tile;
        cells[0].prev_version = cells[0].version;
        cells[0].version = version++;
        cells[0].changed_first = cells[0].count - 1;
        cells[0].changed_count = 1;
        st = s.draw(frame);
        GIANT_CHECK(st.cells_whole == 1 && st.cells_renewed == 1 && st.cells_looked == 0 && casts_right());
    }
}

GIANT_TEST("render: with the voxel pool full, far instances stay meshes") {
    rhi::DeviceDesc desc;
    desc.backend = rhi::Backend::null;
    std::unique_ptr<rhi::Device> device = rhi::create_device(desc);
    RendererDesc rd;
    rd.voxel_bricks = 4; // far too few
    std::unique_ptr<Renderer> renderer = Renderer::create(*device, rd);
    GIANT_CHECK(renderer != nullptr);
    if (renderer == nullptr) return;
    rhi::TextureDesc t;
    t.width = 640;
    t.height = 360;
    t.format = rhi::Format::rgba8_srgb;
    t.usage = rhi::TextureUsage::render_target;
    const rhi::TextureHandle target = device->create_texture(t);
    std::vector<Instance> instances(30);
    for (usize i = 0; i < instances.size(); ++i) {
        instances[i].mesh = renderer->builtin(BuiltinMesh::sphere);
        instances[i].scale = {10, 10, 10};
        instances[i].position = {static_cast<double>(i) * 300.0 - 4500.0, 0.0, -5000.0};
    }
    FrameInput frame = measured_frame();
    frame.instances = instances;
    frame.settings.gpu_culling = false;
    frame.settings.far_field_distance = 500.0f;
    frame.settings.voxel_ms_per_frame = 50.0f;
    RenderStats st;
    for (int i = 0; i < 100; ++i) {
        rhi::CommandList* cmd = device->begin_frame(nullptr);
        renderer->render(*cmd, target, frame);
        device->end_frame();
        st = renderer->last_stats();
    }
    GIANT_CHECK(st.voxel_overflow && st.voxel_missing > 0);
    // Only instances whose bricks all made it into the pool are left out.
    GIANT_CHECK(st.far_culled < instances.size());
    device->destroy(target);
}

GIANT_TEST("render: detail streams in as the camera nears") {
    NullScene s;
    if (s.renderer == nullptr) return;
    const geometry::ClusterMesh* sphere = s.renderer->mesh(s.renderer->builtin(BuiltinMesh::sphere));
    GIANT_CHECK(sphere != nullptr);
    if (sphere == nullptr) return;
    std::vector<Instance> instances(1);
    instances[0].mesh = s.renderer->builtin(BuiltinMesh::sphere);
    instances[0].scale = {10, 10, 10};
    instances[0].position = {0.0, 0.0, -2000.0};
    FrameInput frame = measured_frame();
    frame.instances = instances;
    frame.settings.gpu_culling = false;
    const RenderStats far = s.settle(frame);
    GIANT_CHECK(far.resident_groups < far.total_groups); // far away, little is loaded
    GIANT_CHECK(far.pool_used_bytes > 0 && far.pool_used_bytes <= far.pool_bytes);
    // Close up: the first frame draws what is loaded, coarse but whole...
    instances[0].position = {0.0, 0.0, -8.0};
    const RenderStats first = s.draw(frame);
    GIANT_CHECK(first.clusters > 0 && first.waiting == 0);
    // ...then the detail arrives, matching the cut with everything loaded.
    const RenderStats near = s.settle(frame);
    GIANT_CHECK(near.triangles > first.triangles && near.resident_groups > far.resident_groups);
    geometry::LodView lod;
    lod.position = {0.0f, 0.0f, -8.0f};
    lod.scale = {10, 10, 10};
    lod.pixels_per_unit = 0.5f / std::tan(degrees_to_radians(frame.view.vertical_fov_degrees) * 0.5f) * 1080.0f;
    lod.near_plane = std::max(frame.view.near_plane, 1e-4f);
    lod.threshold_pixels = 1.0f;
    const Mat4 vp = Renderer::view_projection(frame.view, 1920.0f / 1080.0f);
    const geometry::Frustum frustum = geometry::frustum_from_view_projection(vp);
    lod.frustum = &frustum;
    std::vector<u32> reference;
    geometry::select_clusters(*sphere, lod, reference);
    GIANT_CHECK(near.clusters == reference.size());
}

GIANT_TEST("render: meshes can be added and removed") {
    NullScene s;
    if (s.renderer == nullptr) return;
    GIANT_CHECK(s.renderer->add_mesh(geometry::ClusterMesh{}) == k_no_mesh);
    const MeshId id = s.renderer->add_mesh(geometry::build_clusters(geometry::make_sphere(64, 32)));
    GIANT_CHECK(id != k_no_mesh && s.renderer->mesh(id) != nullptr);
    std::vector<Instance> instances(1);
    instances[0].mesh = id;
    instances[0].position = {0.0, 0.0, -5.0};
    FrameInput frame = measured_frame();
    frame.instances = instances;
    frame.settings.gpu_culling = false;
    GIANT_CHECK(s.draw(frame).draws == 3);
    s.renderer->remove_mesh(id);
    GIANT_CHECK(s.renderer->mesh(id) == nullptr);
    GIANT_CHECK(s.draw(frame).draws == 2); // a removed id draws nothing; the sorting and shading still run
    const MeshId next = s.renderer->add_mesh(geometry::build_clusters(geometry::make_cube()));
    GIANT_CHECK(next == id && s.renderer->mesh(next) != nullptr); // the slot is reused
    GIANT_CHECK(s.draw(frame).draws == 3);                       // so the old instance draws the new mesh
    // Built-in meshes cannot be removed.
    s.renderer->remove_mesh(s.renderer->builtin(BuiltinMesh::cube));
    GIANT_CHECK(s.renderer->mesh(s.renderer->builtin(BuiltinMesh::cube)) != nullptr);
}

GIANT_TEST("render: GPU culling records valid work on the null device") {
    // The null device checks every barrier, pipeline and argument buffer
    // (an assert fails the test); it cannot run shaders, so counts are 0.
    NullScene s(false);
    if (s.renderer == nullptr) return;
    std::vector<Instance> instances(3);
    instances[0].mesh = s.renderer->builtin(BuiltinMesh::sphere);
    instances[1].mesh = s.renderer->builtin(BuiltinMesh::cube);
    instances[2].mesh = s.renderer->add_mesh(geometry::build_clusters(geometry::make_sphere(64, 32)));
    for (usize i = 0; i < instances.size(); ++i) {
        instances[i].position = {static_cast<double>(i) * 3.0 - 3.0, 0.0, -10.0};
    }
    FrameInput frame = measured_frame();
    frame.instances = instances;
    for (const bool occlusion : {true, false}) {
        for (const bool mesh_shaders : {true, false}) {
            frame.settings.occlusion_culling = occlusion;
            frame.settings.mesh_shaders = mesh_shaders;
            for (int f = 0; f < 2; ++f) { // the second frame tests against the first's HZB
                const RenderStats stats = s.draw(frame);
                GIANT_CHECK(stats.from_gpu);
                // A raster pass per culling pass, multisampling's sorting, then shading.
                GIANT_CHECK(stats.draws == (occlusion ? 4u : 3u));
                GIANT_CHECK(s.device->last_frame_stats().draws == stats.draws + stats.post_draws);
                GIANT_CHECK(s.device->last_frame_stats().dispatches > 4);
            }
        }
    }
    // Switching to the CPU and back.
    frame.settings.gpu_culling = false;
    GIANT_CHECK(!s.draw(frame).from_gpu);
    frame.settings.gpu_culling = true;
    GIANT_CHECK(s.draw(frame).from_gpu);
    // A removed mesh, an empty scene, and the GPU counts read after a wait.
    s.renderer->remove_mesh(instances[2].mesh);
    GIANT_CHECK(s.draw(frame).draws == 3); // occlusion is off after the loop
    frame.instances = {};
    GIANT_CHECK(s.draw(frame).draws == 2);
    s.device->wait_idle();
    s.renderer->read_gpu_stats();
    GIANT_CHECK(s.renderer->last_stats().clusters == 0); // the null device ran no shaders
}

GIANT_TEST("render: passes are timed on the GPU, in order") {
    NullScene s;
    if (s.renderer == nullptr) return;
    std::vector<Instance> instances(1);
    instances[0].mesh = s.renderer->builtin(BuiltinMesh::sphere);
    instances[0].position = {0.0, 0.0, -5.0};
    FrameInput frame = measured_frame();
    frame.instances = instances;
    const auto names = [&s] {
        std::vector<std::string> out;
        for (const rhi::GpuTiming& t : s.device->gpu_timings()) out.push_back(t.name);
        return out;
    };
    frame.settings.gpu_culling = false;
    s.draw(frame);
    GIANT_CHECK(names() == (std::vector<std::string>{"streaming", "voxels", "gi", "raster", "multisampling", "ambient occlusion", "contact shadows", "bounce light", "edge list", "edge surfaces", "shading", "near light", "screen reflections", "post",
                                                     "anti-aliasing"}));
    frame.settings.gpu_culling = true;
    frame.settings.occlusion_culling = true;
    frame.settings.antialiasing = false;
    s.draw(frame);
    GIANT_CHECK(names() == (std::vector<std::string>{"streaming", "voxels", "gi", "culling", "raster", "HZB", "culling",
                                                     "raster", "HZB", "shadows", "multisampling", "ambient occlusion", "contact shadows", "bounce light", "sun shadows", "edge surfaces", "shading", "near light", "screen reflections", "post"}));
    GIANT_CHECK(s.renderer->last_stats().ambient_occlusion);
    GIANT_CHECK(s.renderer->last_stats().near_light);
    // Ambient occlusion off, or a debug view: no pass.
    frame.settings.ambient_occlusion = false;
    s.draw(frame);
    GIANT_CHECK(!s.renderer->last_stats().ambient_occlusion);
    GIANT_CHECK(!s.renderer->last_stats().near_light);
    GIANT_CHECK(names() == (std::vector<std::string>{"streaming", "voxels", "gi", "culling", "raster", "HZB", "culling",
                                                     "raster", "HZB", "shadows", "multisampling", "contact shadows", "bounce light", "sun shadows", "edge surfaces", "shading", "screen reflections", "post"}));
    frame.settings.ambient_occlusion = true;
    frame.settings.ambient_occlusion_radius = NAN; // (kept in range)
    frame.settings.debug_view = DebugView::clusters;
    s.draw(frame);
    GIANT_CHECK(!s.renderer->last_stats().ambient_occlusion);
    frame.settings.debug_view = DebugView::lit;
    s.draw(frame);
    GIANT_CHECK(s.renderer->last_stats().ambient_occlusion);
    // Contact shadows: a pass of their own before shading, lit views only.
    GIANT_CHECK(s.renderer->last_stats().contact_shadows);
    frame.settings.contact_shadow_length = NAN; // (kept in range)
    s.draw(frame);
    GIANT_CHECK(s.renderer->last_stats().contact_shadows);
    frame.settings.contact_shadows = false;
    s.draw(frame);
    GIANT_CHECK(!s.renderer->last_stats().contact_shadows);
    GIANT_CHECK(names() == (std::vector<std::string>{"streaming", "voxels", "gi", "culling", "raster", "HZB", "culling",
                                                     "raster", "HZB", "shadows", "multisampling", "ambient occlusion", "bounce light", "sun shadows", "edge surfaces", "shading", "near light", "screen reflections", "post"}));
    frame.settings.contact_shadows = true;
    // Screen reflections: timed apart from shading, only when on.
    frame.settings.screen_space_reflections = false;
    s.draw(frame);
    GIANT_CHECK(names() == (std::vector<std::string>{"streaming", "voxels", "gi", "culling", "raster", "HZB", "culling",
                                                     "raster", "HZB", "shadows", "multisampling", "ambient occlusion", "contact shadows",
                                                     "bounce light", "sun shadows", "edge surfaces", "shading", "near light", "post"}));
    frame.settings.screen_space_reflections = true;
    frame.settings.debug_view = DebugView::clusters;
    s.draw(frame);
    GIANT_CHECK(!s.renderer->last_stats().contact_shadows);
    // The near light off (or its strength 0): no pass. (Last: the passes' frames above as without it,
    // so the far field's march starts at the same frame.)
    frame.settings.debug_view = DebugView::lit;
    s.draw(frame);
    GIANT_CHECK(s.renderer->last_stats().near_light);
    frame.settings.near_light_strength = 0.0f;
    s.draw(frame);
    GIANT_CHECK(!s.renderer->last_stats().near_light);
    frame.settings.near_light_strength = NAN; // (kept in range: 1)
    s.draw(frame);
    GIANT_CHECK(s.renderer->last_stats().near_light);
}

GIANT_TEST("render: skin spreads its light in a pass of its own after shading, with a skin material and the setting on") {
    NullScene s;
    if (s.renderer == nullptr) return;
    std::vector<Instance> instances(1);
    instances[0].mesh = s.renderer->builtin(BuiltinMesh::sphere);
    instances[0].position = {0.0, 0.0, -5.0};
    instances[0].material = 1;
    std::vector<Material> materials(2);
    materials[1].skin_look = 0;
    std::vector<SkinLook> looks(1);
    looks[0].scatter = NAN; // (kept in range)
    looks[0].lobe_roughness[1] = -3.0f;
    FrameInput frame = measured_frame();
    frame.instances = instances;
    frame.materials = materials;
    frame.skin_looks = looks;
    frame.settings.gpu_culling = false;
    frame.settings.antialiasing = false;
    const auto names = [&s] {
        std::vector<std::string> out;
        for (const rhi::GpuTiming& t : s.device->gpu_timings()) out.push_back(t.name);
        return out;
    };
    s.draw(frame);
    GIANT_CHECK(s.renderer->last_stats().subsurface_scattering);
    GIANT_CHECK(names() == (std::vector<std::string>{"streaming", "voxels", "gi", "raster", "multisampling", "ambient occlusion",
                                                     "contact shadows", "bounce light", "edge list", "edge surfaces", "shading", "subsurface scattering",
                                                     "near light", "screen reflections", "post"}));
    // Without screen reflections: straight on to post.
    frame.settings.screen_space_reflections = false;
    s.draw(frame);
    GIANT_CHECK(names() == (std::vector<std::string>{"streaming", "voxels", "gi", "raster", "multisampling", "ambient occlusion",
                                                     "contact shadows", "bounce light", "edge list", "edge surfaces", "shading", "subsurface scattering", "near light", "post"}));
    frame.settings.screen_space_reflections = true;
    // The setting off, a debug view, no looks, or a look past them: no pass.
    frame.settings.subsurface_scattering = false;
    s.draw(frame);
    GIANT_CHECK(!s.renderer->last_stats().subsurface_scattering);
    frame.settings.subsurface_scattering = true;
    frame.settings.debug_view = DebugView::clusters;
    s.draw(frame);
    GIANT_CHECK(!s.renderer->last_stats().subsurface_scattering);
    frame.settings.debug_view = DebugView::lit;
    frame.skin_looks = {};
    s.draw(frame);
    GIANT_CHECK(!s.renderer->last_stats().subsurface_scattering);
    frame.skin_looks = looks;
    materials[1].skin_look = 1;
    s.draw(frame);
    GIANT_CHECK(!s.renderer->last_stats().subsurface_scattering);
    // Back again.
    materials[1].skin_look = 0;
    s.draw(frame);
    GIANT_CHECK(s.renderer->last_stats().subsurface_scattering);
    // None of it in the view: no pass.
    instances[0].position = {0.0, 0.0, 50.0};
    s.draw(frame);
    GIANT_CHECK(!s.renderer->last_stats().subsurface_scattering && !s.renderer->last_stats().people_pass);
    instances[0].position = {0.0, 0.0, -5.0};
    s.draw(frame);
    GIANT_CHECK(s.renderer->last_stats().subsurface_scattering && s.renderer->last_stats().people_pass);
    // A look that spreads nothing (strength 0): two lobes, no pass.
    looks[0].strength = 0.0f;
    s.draw(frame);
    GIANT_CHECK(!s.renderer->last_stats().subsurface_scattering);
    GIANT_CHECK(!s.device->device_lost());
}

GIANT_TEST("render: terrain layers stack by slope and height") {
    NullScene s;
    if (s.renderer == nullptr) return;
    std::vector<Instance> instances(1);
    instances[0].mesh = s.renderer->builtin(BuiltinMesh::plane);
    instances[0].scale = {50.0f, 1.0f, 50.0f};
    std::vector<Material> materials(1);
    materials[0].terrain = true;
    materials[0].base_color_texture = 12345; // ignored: the layers map their own
    std::vector<TerrainLayer> layers(k_max_terrain_layers + 3); // the rest left out
    layers[1].tiling = NAN;
    layers[1].far_tiling = NAN;
    layers[2].far_tiling = 1000.0f;
    layers[3].far_tiling = 1.0f; // off
    layers[1].min_slope = -INFINITY;
    layers[2].height_blend = NAN;
    FrameInput frame = measured_frame();
    frame.instances = instances;
    frame.materials = materials;
    frame.terrain_layers = layers;
    frame.view.position = {1.0e6, 2.0, -3.0e5}; // far out: uvs and variation continue from the camera
    const auto timed = [&s](const char* name) {
        for (const rhi::GpuTiming& t : s.device->gpu_timings()) {
            if (t.name == name) return true;
        }
        return false;
    };
    const auto before = [&s](const char* a, const char* b) {
        int at_a = -1, at_b = -1, i = 0;
        for (const rhi::GpuTiming& t : s.device->gpu_timings()) {
            if (t.name == a) at_a = i;
            if (t.name == b) at_b = i;
            ++i;
        }
        return at_a >= 0 && at_b >= 0 && at_a < at_b;
    };
    s.draw(frame);
    // Their own pass, just before shading.
    GIANT_CHECK(timed("terrain") && before("contact shadows", "terrain") && before("terrain", "shading"));
    frame.settings.debug_view = DebugView::clusters;
    s.draw(frame);
    GIANT_CHECK(!timed("terrain")); // lit views only
    frame.settings.debug_view = DebugView::lit;
    frame.terrain_layers = {};
    s.draw(frame); // none: the material's own values, and no pass
    GIANT_CHECK(!timed("terrain"));
    GIANT_CHECK(!s.device->device_lost());
}

GIANT_TEST("render: painted terrain tiles are kept by tile, checked, and uploaded within a budget") {
    NullScene s;
    if (s.renderer == nullptr) return;
    RendererDesc desc;
    desc.terrain_paint_bytes_per_frame = 1; // under a tile: one a frame
    s.renderer = Renderer::create(*s.device, desc);
    GIANT_CHECK(s.renderer != nullptr);
    if (s.renderer == nullptr) return;
    Renderer& r = *s.renderer;
    const std::vector<u8> tile(8 * 8 * k_terrain_paint_channels, 9);
    GIANT_CHECK(!r.set_terrain_paint(0, 0, tile)); // no grid yet
    r.set_terrain_paint_grid(64.0, 8);
    GIANT_CHECK(r.set_terrain_paint(0, 0, tile) && r.set_terrain_paint(-3, 7, tile));
    GIANT_CHECK(!r.set_terrain_paint(1, 0, std::vector<u8>(10, 1))); // the wrong size
    GIANT_CHECK(r.set_terrain_paint(0, 0, tile)); // again: still one tile
    GIANT_CHECK(r.terrain_paint_tiles() == 2 && r.terrain_paint_waiting() == 2);
    std::vector<Instance> instances(1);
    instances[0].mesh = r.builtin(BuiltinMesh::plane);
    instances[0].scale = {50.0f, 1.0f, 50.0f};
    std::vector<Material> materials(1);
    materials[0].terrain = true;
    std::vector<TerrainLayer> layers(3);
    FrameInput frame = measured_frame();
    frame.instances = instances;
    frame.materials = materials;
    frame.terrain_layers = layers;
    frame.view.position = {-2.0e5, 3.0, 9.0e5}; // far from the tiles: their table is still made
    s.draw(frame);
    GIANT_CHECK(r.terrain_paint_waiting() == 1);
    s.draw(frame);
    GIANT_CHECK(r.terrain_paint_waiting() == 0);
    for (i32 x = 10; x < 14; ++x) GIANT_CHECK(r.set_terrain_paint(x, 0, tile));
    GIANT_CHECK(r.terrain_paint_waiting() == 4);
    GIANT_CHECK(r.set_terrain_paint(11, 0, {}) && r.terrain_paint_waiting() == 3); // removed while waiting
    GIANT_CHECK(r.set_terrain_paint(99, 99, {}));                                    // never there: nothing
    GIANT_CHECK(r.terrain_paint_tiles() == 5);
    // Many tiles: the pool grows (its blocks copied on the GPU).
    for (i32 x = 0; x < 40; ++x) GIANT_CHECK(r.set_terrain_paint(x, 50, tile));
    for (int i = 0; i < 43; ++i) s.draw(frame);
    GIANT_CHECK(r.terrain_paint_tiles() == 45 && r.terrain_paint_waiting() == 0);
    // Another grid drops it all; so does clear.
    r.set_terrain_paint_grid(64.0, 16);
    GIANT_CHECK(r.terrain_paint_tiles() == 0 && !r.set_terrain_paint(0, 0, tile));
    GIANT_CHECK(r.set_terrain_paint(0, 0, std::vector<u8>(16 * 16 * 8, 1)));
    r.set_terrain_paint_grid(NAN, 8); // refused: kept
    GIANT_CHECK(r.terrain_paint_tiles() == 1);
    r.clear_terrain_paint();
    GIANT_CHECK(r.terrain_paint_tiles() == 0 && r.terrain_paint_waiting() == 0);
    s.draw(frame);
    GIANT_CHECK(!s.device->device_lost());
}

// A mesh's buffers are only read: no barrier is recorded for them (D3D12 promotes a buffer in
// common by its first use), so a frame's barriers do not grow with the meshes it draws. Three a
// mesh were the renderer's largest fixed cost on the main thread with a valley's tiles drawn.
GIANT_TEST("render: a frame records no more barriers for a hundred meshes than for one") {
    u32 barriers[2] = {};
    for (const u32 meshes : {1u, 100u}) {
        NullScene s;
        GIANT_CHECK(s.renderer != nullptr);
        if (s.renderer == nullptr) return;
        std::vector<Instance> instances;
        for (u32 i = 0; i < meshes; ++i) {
            Instance in;
            in.mesh = s.renderer->add_mesh(geometry::build_clusters(geometry::make_cube()));
            GIANT_CHECK(in.mesh != k_no_mesh);
            in.position = {static_cast<double>(i % 10) * 2.0 - 9.0, 0.5, -6.0 - static_cast<double>(i / 10) * 2.0};
            instances.push_back(in);
        }
        FrameInput frame = measured_frame();
        frame.instances = instances;
        frame.view.position = {0.0, 3.0, 4.0};
        frame.settings.voxel_world = false; // (the voxel world's own work comes and goes with what it builds)
        frame.settings.shadows = false;
        for (int settled = 0; settled < 30; ++settled) s.draw(frame); // (the meshes streamed in)
        const RenderStats st = s.draw(frame);
        GIANT_CHECK(st.draws > 0);
        barriers[meshes > 1] = s.device->last_frame_stats().barriers;
    }
    GIANT_CHECK(barriers[0] > 0 && barriers[0] == barriers[1]);
}

GIANT_TEST("render: reflections trace voxel cones with gi, and the screen in a pass after shading") {
    NullScene s;
    GIANT_CHECK(s.renderer != nullptr);
    if (s.renderer == nullptr) return;
    std::vector<Instance> instances(2);
    instances[0].mesh = s.renderer->builtin(BuiltinMesh::plane);
    instances[0].scale = {20.0f, 1.0f, 20.0f};
    instances[1].mesh = s.renderer->builtin(BuiltinMesh::cube);
    instances[1].position = {0.0, 1.0, -5.0};
    FrameInput frame = measured_frame();
    frame.instances = instances;
    frame.view.position = {0.0, 1.5, 0.0};
    frame.settings.antialiasing = false;
    RenderStats st = s.draw(frame);
    GIANT_CHECK(st.reflections && st.screen_reflections && st.glossy_reflections);
    // Shading, then the near light's and the pass that reflects, then exposure and tone mapping.
    GIANT_CHECK(st.near_light && st.post_draws == 3);
    // Blurry reflections: the light halved before that pass (compute: no draws more), or not.
    frame.settings.glossy_reflections = false;
    st = s.draw(frame);
    GIANT_CHECK(st.screen_reflections && !st.glossy_reflections && st.post_draws == 3);
    frame.settings.glossy_reflections = true;
    st = s.draw(frame);
    GIANT_CHECK(s.device->last_frame_stats().draws == st.draws + st.post_draws + st.shadow_draws);
    // Without global illumination, only the screen's.
    frame.settings.gi = false;
    st = s.draw(frame);
    GIANT_CHECK(!st.reflections && st.screen_reflections);
    frame.settings.gi = true;
    frame.settings.screen_space_reflections = false;
    st = s.draw(frame);
    GIANT_CHECK(st.reflections && !st.screen_reflections && !st.glossy_reflections && st.post_draws == 2); // the near light, exposure and tone mapping
    frame.settings.screen_space_reflections = true;
    frame.settings.debug_view = DebugView::lighting;
    st = s.draw(frame);
    GIANT_CHECK(st.reflections && st.screen_reflections);
    // Views of the geometry have none.
    frame.settings.debug_view = DebugView::clusters;
    st = s.draw(frame);
    GIANT_CHECK(!st.reflections && !st.screen_reflections && st.post_draws == 1); // shown as they are
    frame.settings.debug_view = DebugView::voxels;
    st = s.draw(frame);
    GIANT_CHECK(!st.reflections && !st.screen_reflections && st.post_draws == 0);
    frame.settings.debug_view = DebugView::lit;
    frame.settings.reflections = false;
    st = s.draw(frame);
    GIANT_CHECK(!st.reflections && !st.screen_reflections);
}

GIANT_TEST("render: shadow pages are drawn again as a new mesh's detail comes to show") {
    // A mesh made mid-game shows its coarsest groups first. A page drawn
    // from those must not be kept once the finer groups are in.
    NullScene s(false);
    if (s.renderer == nullptr) return;
    std::vector<Instance> instances(1);
    instances[0].mesh = s.renderer->builtin(BuiltinMesh::plane);
    instances[0].scale = {40.0f, 1.0f, 40.0f};
    FrameInput frame = measured_frame();
    frame.instances = instances;
    frame.view.position = {0.0, 2.0, 0.0};
    frame.lighting.sun_direction = {0.3f, 0.9f, 0.2f};
    frame.settings.antialiasing = false;
    s.draw(frame);
    Instance ball;
    ball.mesh = s.renderer->add_mesh(geometry::build_clusters(geometry::make_sphere(192, 96)));
    ball.position = {0.0, 1.0, -4.0};
    instances.push_back(ball);
    frame.instances = instances;
    ShadowPages& pages = s.renderer->shadow_pages();
    std::vector<u32> bits(pages.levels() * 8, 0u);
    const DVec3 l = pages.to_light(ball.position);
    const double size = pages.page_size(0);
    const u32 slot = pages.slot_of(i32(std::floor(l.x / size)), i32(std::floor(l.y / size)));
    bits[slot / 32] |= 1u << (slot % 32);
    pages.request(bits);
    RenderStats st = s.draw(frame);
    GIANT_CHECK(st.shadow_drawn == 1);
    GIANT_CHECK(st.resident_groups < st.total_groups); // drawn from the coarse groups
    const u32 coarse = st.resident_groups;
    // Nothing new shows: the page is kept, however long (past any age a new mesh is watched for:
    // a tree's leaves can come long after its pages were drawn).
    u32 kept = 0;
    for (u32 i = 0; i < 300; ++i) {
        kept += s.draw(frame).shadow_drawn == 0 ? 1u : 0u;
    }
    GIANT_CHECK(kept == 300);
    // The finer groups are asked for, as culling would (the null device
    // runs no culling shader), and come to show over the next frames.
    const geometry::ClusterMesh* data = s.renderer->mesh(ball.mesh);
    GIANT_CHECK(data != nullptr);
    if (data == nullptr) return;
    std::vector<u32> groups(data->groups.size());
    for (u32 g = 0; g < groups.size(); ++g) groups[g] = g;
    u32 again = 0;
    for (u32 i = 0; i < 60; ++i) {
        s.renderer->geometry_streamer().want(ball.mesh, groups);
        pages.request(bits); // (still asked for by shading: a dirty page nothing asks for waits)
        st = s.draw(frame);
        again += st.shadow_drawn;
    }
    GIANT_CHECK(st.resident_groups > coarse);
    GIANT_CHECK(again >= 1);
    // Settled: the page is kept once more.
    st = s.draw(frame);
    GIANT_CHECK(st.shadow_drawn == 0 && st.shadow_pages == 1);
}

GIANT_TEST("render: shadow pages asked for are drawn, a pass per level, and cached") {
    // The null device runs no shaders, so shading asks for nothing: the
    // test asks for pages itself, as the read-back requests would.
    NullScene s(false);
    if (s.renderer == nullptr) return;
    std::vector<Instance> instances(2);
    instances[0].mesh = s.renderer->builtin(BuiltinMesh::plane);
    instances[0].scale = {40.0f, 1.0f, 40.0f};
    instances[1].mesh = s.renderer->builtin(BuiltinMesh::cube);
    instances[1].position = {0.0, 1.0, -4.0};
    FrameInput frame = measured_frame();
    frame.instances = instances;
    frame.view.position = {0.0, 2.0, 0.0};
    frame.lighting.sun_direction = {0.3f, 0.9f, 0.2f};
    frame.settings.antialiasing = false;
    RenderStats st = s.draw(frame);
    GIANT_CHECK(st.shadows && st.shadow_capacity == 2048);
    GIANT_CHECK(st.shadow_pages == 0 && st.shadow_draws == 0);
    ShadowPages& pages = s.renderer->shadow_pages();
    const auto ask = [&](u32 level, const DVec3& world) {
        std::vector<u32> bits(pages.levels() * 8, 0u);
        const DVec3 l = pages.to_light(world);
        const double size = pages.page_size(level);
        const u32 slot = pages.slot_of(i32(std::floor(l.x / size)), i32(std::floor(l.y / size)));
        bits[level * 8 + slot / 32] |= 1u << (slot % 32);
        pages.request(bits);
    };
    ask(0, instances[1].position);
    ask(0, instances[1].position + DVec3{3.0, 0.0, 0.0});
    ask(4, instances[1].position);
    st = s.draw(frame);
    GIANT_CHECK(st.shadow_pages == 3 && st.shadow_drawn == 3 && st.shadow_waiting == 0);
    GIANT_CHECK(st.shadow_draws == 2); // levels 0 and 4
    GIANT_CHECK(st.draws == 4);        // the view's two raster passes, the sorting and shading: shadows apart
    GIANT_CHECK(s.device->last_frame_stats().draws == st.draws + st.post_draws + st.shadow_draws);
    // Cached: nothing to draw while nothing changes.
    st = s.draw(frame);
    GIANT_CHECK(st.shadow_drawn == 0 && st.shadow_draws == 0 && st.shadow_pages == 3);
    // The cube moves: the pages under it are drawn again.
    instances[1].position.x += 0.5;
    st = s.draw(frame);
    GIANT_CHECK(st.shadow_drawn >= 2 && st.shadow_draws == 2);
    // A cut-out material in the frame: every page is drawn again (they cast
    // by alpha now), each level twice (solid, then cut out by alpha); the
    // cube points at the material from before, so only the material changes.
    instances[1].material = 1;
    frame.instances = instances;
    std::vector<Material> cut(2);
    frame.materials = cut;
    s.draw(frame);
    st = s.draw(frame);
    GIANT_CHECK(st.shadow_draws == 0); // settled
    cut[1].alpha_cutoff = 0.5f;
    cut[1].base_color_texture =
        s.renderer->add_texture(material_desc(4, 4, rhi::Format::rgba8_srgb), std::vector<u8>(64, 255));
    frame.materials = cut;
    st = s.draw(frame);
    GIANT_CHECK(cut[1].base_color_texture != k_no_texture && st.shadow_drawn == 3 && st.shadow_draws == 4);
    st = s.draw(frame);
    GIANT_CHECK(st.shadow_draws == 0); // cached again
    cut[1].alpha_cutoff = 0.3f; // a new cutoff: drawn again
    frame.materials = cut;
    st = s.draw(frame);
    GIANT_CHECK(st.shadow_drawn == 3 && st.shadow_draws == 4);
    cut[1].alpha_cutoff = 0.0f; // solid again: drawn again, once a level
    frame.materials = cut;
    st = s.draw(frame);
    GIANT_CHECK(st.shadow_drawn == 3 && st.shadow_draws == 2);
    // One casting nothing (its image on its way) redraws no page; once it comes, they all are.
    cut[1].alpha_cutoff = 0.3f;
    cut[1].coverage = 0.0f;
    frame.materials = cut;
    st = s.draw(frame);
    GIANT_CHECK(st.shadow_drawn == 0);
    cut[1].coverage = 0.5f;
    frame.materials = cut;
    st = s.draw(frame);
    GIANT_CHECK(st.shadow_drawn == 3);
    cut[1].alpha_cutoff = 0.0f;
    frame.materials = cut;
    s.draw(frame);
    // The budget: one page a frame (coarse first), the rest wait.
    frame.settings.shadow_pages_per_frame = 1;
    pages.invalidate_all();
    st = s.draw(frame);
    GIANT_CHECK(st.shadow_drawn == 1 && st.shadow_waiting == 2 && st.shadow_draws == 1);
    // Off: nothing drawn, nothing asked; back on, the pages are drawn again.
    frame.settings.shadows = false;
    st = s.draw(frame);
    GIANT_CHECK(!st.shadows && st.shadow_draws == 0);
    GIANT_CHECK(!st.sun_pass); // (no sun to look up)
    frame.settings.shadows = true;
    frame.settings.shadow_pages_per_frame = 64;
    st = s.draw(frame);
    GIANT_CHECK(st.shadows && st.shadow_drawn == 3);
    // The CPU path and the debug views have no shadows.
    frame.settings.gpu_culling = false;
    GIANT_CHECK(!s.draw(frame).shadows);
    frame.settings.gpu_culling = true;
    frame.settings.debug_view = DebugView::clusters;
    GIANT_CHECK(!s.draw(frame).shadows);
}

GIANT_TEST("render: many meshes added in one frame draw once their coarsest levels are in") {
    // A per-frame budget of a few meshes: the rest wait, undrawn, on both
    // culling paths, and every mesh draws a few frames later.
    rhi::DeviceDesc desc;
    desc.backend = rhi::Backend::null;
    auto device = rhi::create_device(desc);
    RendererDesc renderer_desc;
    renderer_desc.stream_bytes_per_frame = 8 * 1024;
    auto renderer = Renderer::create(*device, renderer_desc);
    GIANT_CHECK(renderer != nullptr);
    if (renderer == nullptr) return;
    rhi::TextureDesc t;
    t.width = 320;
    t.height = 180;
    t.format = rhi::Format::rgba8_srgb;
    t.usage = rhi::TextureUsage::render_target;
    const rhi::TextureHandle target = device->create_texture(t);
    const auto draw = [&](const FrameInput& frame) {
        rhi::CommandList* cmd = device->begin_frame(nullptr);
        renderer->render(*cmd, target, frame);
        device->end_frame();
        return renderer->last_stats();
    };
    FrameInput frame = measured_frame();
    frame.settings.gpu_culling = false; // exact counts on the CPU
    draw(frame); // the built-in meshes' coarsest levels

    constexpr u32 k_meshes = 48;
    std::vector<Instance> instances(k_meshes);
    rhi::CommandList* cmd = device->begin_frame(nullptr);
    for (u32 i = 0; i < k_meshes; ++i) { // added inside a frame: the staged, unwaited path
        instances[i].mesh = renderer->add_mesh(geometry::build_clusters(geometry::make_sphere(96, 48)));
        GIANT_CHECK(instances[i].mesh != k_no_mesh);
        instances[i].position = {static_cast<double>(i % 8) * 2.5 - 9.0, static_cast<double>(i / 8) * 2.5 - 6.0,
                                 -30.0};
    }
    renderer->render(*cmd, target, frame);
    device->end_frame();
    GIANT_CHECK(device->last_frame_stats().upload_bytes > 0); // the meshes' metadata, staged
    frame.instances = instances;

    u32 drawn = 0;
    u32 frames = 0;
    bool within = true;
    while (frames < 200) {
        const RenderStats stats = draw(frame);
        ++frames;
        GIANT_CHECK(stats.instances >= drawn); // never back
        drawn = stats.instances;
        within = within && device->last_frame_stats().transient_bytes < 8u << 20;
        if (drawn == k_meshes && stats.waiting == 0) break;
    }
    GIANT_CHECK(within);
    GIANT_CHECK(drawn == k_meshes);
    GIANT_CHECK(frames > 3); // spread over frames, not all at once
    // The GPU path draws only meshes that are in, too (the null device
    // checks what it records).
    frame.settings.gpu_culling = true;
    GIANT_CHECK(draw(frame).from_gpu);
    device->destroy(target);
}

#if GIANT_RHI_HAS_D3D12
GIANT_TEST("render: d3d12 lights a scene on the software adapter") {
    rhi::DeviceDesc desc;
    desc.backend = rhi::Backend::d3d12;
    desc.software_adapter = true;
    desc.debug_layer = true;
    auto device = rhi::create_device(desc);
    GIANT_CHECK(device != nullptr);
    if (device == nullptr) {
        return;
    }
#if defined(GIANT_REQUIRE_VALIDATION)
    GIANT_CHECK(device->validation_enabled());
#endif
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

    // Far from the origin on purpose: camera-relative rendering keeps it exact.
    const DVec3 camera{250'000.0, 10.0, -125'000.0};
    std::vector<Instance> instances(2);
    // A white sphere 3 m ahead, lit from the right (+X).
    instances[0].mesh = renderer->builtin(BuiltinMesh::sphere);
    instances[0].position = camera + DVec3{0.0, 0.0, -3.0};
    instances[0].scale = {2.0f, 2.0f, 2.0f};
    std::vector<Material> materials(2);
    materials[0].base_color = {0.9f, 0.9f, 0.9f};
    materials[0].roughness = 0.6f;
    instances[0].material = 0;
    // A green emissive cube behind it, partly hidden: depth testing.
    instances[1].mesh = renderer->builtin(BuiltinMesh::cube);
    instances[1].position = camera + DVec3{0.0, 0.0, -8.0};
    instances[1].scale = {20.0f, 0.5f, 1.0f};
    materials[1].base_color = {0.0f, 0.0f, 0.0f};
    materials[1].emissive = {0.0f, 0.6f, 0.0f};
    instances[1].material = 1;

    FrameInput frame = measured_frame();
    frame.settings.auto_exposure = false; // (Lighting::exposure alone, no bloom: the colours checked hold)
    frame.settings.bloom = false;
    frame.view.position = camera;
    frame.instances = instances;
    frame.materials = materials;
    frame.lighting.sun_direction = {1.0f, 0.0f, 0.0f};
    frame.lighting.sun_light = {3.0f, 3.0f, 3.0f};
    frame.lighting.sky_light = {0.02f, 0.02f, 0.02f};
    frame.lighting.ground_light = {0.02f, 0.02f, 0.02f};
    frame.lighting.background = {0.0f, 0.0f, 1.0f};
    frame.settings.shadows = false; // the CPU path has none: compared below
    frame.settings.gi = false;      // checked apart (it lights over many frames)

    // Renders frames until streaming settles (occlusion uses the last frame's depth) and reads
    // the image back, with the GPU's counts for the last frame.
    const auto draw = [&](bool gpu, bool occlusion, bool mesh) {
        frame.settings.gpu_culling = gpu;
        frame.settings.occlusion_culling = occlusion;
        frame.settings.mesh_shaders = mesh;
        // Enough frames for streaming to load what the view asks for: GPU
        // requests reach the CPU two frames late. Done once nothing has
        // loaded or waited for a few frames in a row.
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
        device->wait_idle();
        renderer->read_gpu_stats();
        return device->read_texture(target);
    };
    const auto pixels = draw(false, false, false);
    const RenderStats cpu = renderer->last_stats();
    GIANT_CHECK(cpu.draws == 3 && !cpu.from_gpu && cpu.instances == 2); // clusters, multisampling's sorting, shading
    GIANT_CHECK(pixels.size() == k_w * k_h * 4);
    if (pixels.size() == k_w * k_h * 4) {
        const auto at = [&pixels](u32 x, u32 y) {
            const usize i = (static_cast<usize>(y) * k_w + x) * 4;
            return std::array<int, 4>{pixels[i], pixels[i + 1], pixels[i + 2], pixels[i + 3]};
        };
        // Sphere: about 18 degrees wide each side of the centre at this fov.
        const auto lit = at(k_w / 2 + 12, k_h / 2);
        const auto dark = at(k_w / 2 - 12, k_h / 2);
        GIANT_CHECK(lit[0] > 150 && lit[0] == lit[1]);  // grey, brightly lit
        GIANT_CHECK(dark[0] < 60);                       // facing away from the sun
        const auto bar = at(4, k_h / 2);                 // the cube, beside the sphere
        GIANT_CHECK(bar[1] > 100 && bar[0] < 30 && bar[2] < 30);
        const auto sky = at(2, 2);
        GIANT_CHECK(sky[0] == 0 && sky[1] == 0 && sky[2] == 255);
    }
    // Every GPU path draws the same picture as the CPU path.
    const auto differing = [&pixels](const std::vector<u8>& other) {
        usize n = 0;
        for (usize i = 0; i < pixels.size() && i < other.size(); ++i) {
            n += std::abs(int{pixels[i]} - int{other[i]}) > 2 ? 1 : 0;
        }
        return other.size() == pixels.size() ? n : pixels.size();
    };
    const bool mesh_shaders = device->adapter().mesh_shaders;
    for (const bool mesh : {false, true}) {
        if (mesh && !mesh_shaders) {
            continue; // WARP may lack mesh shaders: the vertex path stands in
        }
        const auto plain = draw(true, false, mesh);
        const RenderStats g = renderer->last_stats();
        GIANT_CHECK(g.from_gpu && !g.overflow);
        GIANT_CHECK(g.instances == cpu.instances);
        // The same cut, give or take a group on a float rounding edge.
        GIANT_CHECK(std::abs(int(g.clusters) - int(cpu.clusters)) <= int(cpu.clusters / 20 + 1));
        GIANT_CHECK(std::abs(int(g.triangles) - int(cpu.triangles)) <= int(cpu.triangles / 20 + 1));
        GIANT_CHECK(g.draws == 3);
        GIANT_CHECK(differing(plain) <= pixels.size() / 200);
        const auto culled = draw(true, true, mesh);
        const RenderStats o = renderer->last_stats();
        GIANT_CHECK(o.from_gpu && !o.overflow && o.draws == 4);
        GIANT_CHECK(o.clusters <= g.clusters && o.clusters > 0);
        GIANT_CHECK(differing(culled) <= pixels.size() / 200); // nothing visible lost
        // The GPU timed each pass of the newest frame (read after the wait).
        const auto timings = device->gpu_timings();
        GIANT_CHECK(timings.size() == 19); // streaming, voxels, 2 x (culling, raster, HZB), multisampling, AO, contact shadows, edge list, far field, edge surfaces, shading, near light, screen reflections, post, AA
        bool timed = true;
        for (const rhi::GpuTiming& t : timings) {
            timed = timed && t.ms >= 0.0f && t.ms <= device->gpu_frame_ms() + 1e-4f;
        }
        GIANT_CHECK(timed && device->gpu_frame_ms() > 0.0f);
        const char* const from_samples[] = {"multisampling", "ambient occlusion", "contact shadows", "edge list", "far field",
                                            "edge surfaces", "shading", "near light", "screen reflections", "post"};
        GIANT_CHECK(timings.size() == 19 && timings[2].name == "culling");
        for (usize i = 0; timings.size() == 19 && i < std::size(from_samples); ++i) GIANT_CHECK(timings[8 + i].name == from_samples[i]);
    }
    // A glowing red decal stamped on the sphere's front, facing the camera
    // (its +Y turned to +Z), on the CPU and GPU paths alike.
    std::vector<Decal> decals(1);
    decals[0].position = camera + DVec3{0.0, 0.0, -2.0};
    decals[0].rotation = Quat{0.70710678f, 0.0f, 0.0f, 0.70710678f};
    decals[0].size = {0.6f, 1.0f, 0.6f};
    decals[0].base_color = {0.0f, 0.0f, 0.0f};
    decals[0].emissive = {1.0f, 0.0f, 0.0f};
    frame.decals = decals;
    for (const bool gpu : {false, true}) {
        const auto stamped = draw(gpu, false, false);
        GIANT_CHECK(renderer->last_stats().decals == 1);
        if (stamped.size() == k_w * k_h * 4) {
            const usize centre = (static_cast<usize>(k_h / 2) * k_w + k_w / 2) * 4;
            GIANT_CHECK(stamped[centre] > 150 && stamped[centre + 1] < 40);
            const usize lit = (static_cast<usize>(k_h / 2) * k_w + k_w / 2 + 12) * 4;
            GIANT_CHECK(std::abs(int{stamped[lit]} - int{pixels[lit]}) <= 2); // outside the stamp: unchanged
        }
    }
    // The sphere's lower half wet (a wet decal's box from below it up to
    // its middle): darker there, untouched above, on both paths.
    decals[0] = Decal{};
    decals[0].position = camera + DVec3{0.0, -0.6, -3.0};
    decals[0].size = {3.0f, 1.2f, 3.0f};
    decals[0].shape = DecalShape::wet;
    decals[0].softness = 0.05f;
    decals[0].base_color = {1.0f, 0.0f, 0.0f}; // (a wet decal's colour is not used)
    frame.decals = decals;
    for (const bool gpu : {false, true}) {
        const auto wet = draw(gpu, false, false);
        GIANT_CHECK(renderer->last_stats().decals == 1);
        if (wet.size() == k_w * k_h * 4 && pixels.size() == wet.size()) {
            const usize below = (static_cast<usize>(k_h / 2 + 6) * k_w + k_w / 2 + 8) * 4;
            const usize above = (static_cast<usize>(k_h / 2 - 6) * k_w + k_w / 2 + 8) * 4;
            GIANT_CHECK(pixels[below] > 60);
            GIANT_CHECK(int{wet[below]} * 100 < int{pixels[below]} * 85); // darker
            GIANT_CHECK(wet[below] == wet[below + 1] && wet[below] == wet[below + 2]); // still grey
            GIANT_CHECK(std::abs(int{wet[above]} - int{pixels[above]}) <= 2);
        }
    }
    // A wet sole on its front, toes down: behind its ball the outer side of the arch is wet, the inner dry (toward
    // +X, here the right, a left foot's outer side).
    for (const bool gpu : {false, true}) {
        for (const i8 foot : {i8{1}, i8{-1}}) {
            decals[0] = Decal{};
            decals[0].position = camera + DVec3{0.0, 0.0, -2.0};
            decals[0].rotation = Quat{0.70710678f, 0.0f, 0.0f, 0.70710678f};
            decals[0].size = {0.6f, 1.0f, 0.9f};
            decals[0].shape = DecalShape::wet;
            decals[0].patch = true;
            decals[0].foot = foot;
            frame.decals = decals;
            const auto wet = draw(gpu, false, false);
            if (wet.size() != k_w * k_h * 4 || pixels.size() != wet.size()) continue;
            int to_left = 0, to_right = 0;
            for (usize y = 0; y < k_h / 2; ++y) {
                for (usize x = 0; x < k_w; ++x) {
                    const usize at = (y * k_w + x) * 4;
                    if (int{wet[at]} * 100 < int{pixels[at]} * 92) ++(x < k_w / 2 ? to_left : to_right);
                }
            }
            GIANT_CHECK(to_left > 0 && to_right > 0);
            GIANT_CHECK(foot > 0 ? to_right > to_left : to_left > to_right);
        }
    }
    // A picture decal on the sphere's front: its colour image shows (green
    // on the grey sphere), nothing where the image's alpha is 0, and none of
    // it past its reach.
    {
        std::vector<u8> green(64), clear(64, 0);
        for (usize i = 0; i < 64; i += 4) {
            green[i] = 0;
            green[i + 1] = 255;
            green[i + 2] = 0;
            green[i + 3] = 255;
        }
        const TextureId green_map = renderer->add_texture(material_desc(4, 4, rhi::Format::rgba8_srgb), green);
        const TextureId clear_map = renderer->add_texture(material_desc(4, 4, rhi::Format::rgba8_srgb), clear);
        GIANT_CHECK(green_map != k_no_texture && clear_map != k_no_texture);
        decals[0] = Decal{};
        decals[0].position = camera + DVec3{0.0, 0.0, -2.0};
        decals[0].rotation = Quat{0.70710678f, 0.0f, 0.0f, 0.70710678f};
        decals[0].size = {0.6f, 1.0f, 0.6f};
        decals[0].shape = DecalShape::image;
        decals[0].base_color = {1.0f, 1.0f, 1.0f};
        const usize centre = (static_cast<usize>(k_h / 2) * k_w + k_w / 2) * 4;
        for (const bool gpu : {false, true}) {
            decals[0].color_map = green_map;
            decals[0].reach = 0.0f;
            frame.decals = decals;
            const auto shown = draw(gpu, false, false);
            GIANT_CHECK(renderer->last_stats().decals == 1);
            if (shown.size() == k_w * k_h * 4 && pixels.size() == shown.size()) {
                GIANT_CHECK(int{shown[centre + 1]} > int{shown[centre]} + 40 && int{shown[centre + 1]} > int{shown[centre + 2]} + 40);
                const usize beside = centre + 12 * 4;
                GIANT_CHECK(std::abs(int{shown[beside]} - int{pixels[beside]}) <= 2);
            }
            decals[0].color_map = clear_map;
            frame.decals = decals;
            const auto unseen = draw(gpu, false, false);
            if (unseen.size() == k_w * k_h * 4 && pixels.size() == unseen.size()) {
                GIANT_CHECK(std::abs(int{unseen[centre + 1]} - int{pixels[centre + 1]}) <= 2);
            }
            decals[0].color_map = green_map;
            decals[0].reach = 1.5f; // (it is 2 m off)
            frame.decals = decals;
            const auto far_off = draw(gpu, false, false);
            GIANT_CHECK(renderer->last_stats().decals == 0);
            if (far_off.size() == k_w * k_h * 4 && pixels.size() == far_off.size()) {
                GIANT_CHECK(std::abs(int{far_off[centre + 1]} - int{pixels[centre + 1]}) <= 2);
            }
        }
    }
    // A picture decal's height map with no normal map: its holes' walls are lit by the map's slope,
    // and its own lip shades it (stripes, level and sunk by turns, against the same picture flat).
    {
        std::vector<u8> grey(static_cast<usize>(16 * 16 * 4), 255), stripes(static_cast<usize>(16 * 16 * 4), 255);
        for (usize i = 0; i < stripes.size(); i += 4) {
            const usize row = i / 4 / 16;
            const u8 h = row % 8 < 4 ? u8{255} : u8{0};
            stripes[i] = stripes[i + 1] = stripes[i + 2] = h;
        }
        decals[0] = Decal{};
        decals[0].position = camera + DVec3{0.0, 0.0, -2.0};
        decals[0].rotation = Quat{0.70710678f, 0.0f, 0.0f, 0.70710678f};
        decals[0].size = {0.6f, 1.0f, 0.6f};
        decals[0].shape = DecalShape::image;
        decals[0].base_color = {0.5f, 0.5f, 0.5f};
        decals[0].color_map = renderer->add_texture(material_desc(16, 16, rhi::Format::rgba8_srgb), grey);
        const TextureId height_map = renderer->add_texture(material_desc(16, 16, rhi::Format::rgba8_unorm), stripes);
        GIANT_CHECK(decals[0].color_map != k_no_texture && height_map != k_no_texture);
        const Vec3 side_sun = frame.lighting.sun_direction;
        const Vec3 dim_sky = frame.lighting.sky_light, dim_ground = frame.lighting.ground_light;
        frame.lighting.sun_direction = {0.0f, 0.5f, 0.8660254f}; // (over the camera, across the stripes)
        frame.lighting.sky_light = frame.lighting.ground_light = {0.2f, 0.2f, 0.2f}; // (what is left in full shade: not black)
        for (const bool gpu : {false, true}) {
            decals[0].height_map = k_no_texture;
            decals[0].depth = 0.0f;
            frame.decals = decals;
            const auto flat = draw(gpu, false, false);
            decals[0].height_map = height_map;
            decals[0].depth = 0.2f; // (a pixel is near 4 cm here: a shallower hole's shade is under one, and left out)
            frame.decals = decals;
            const auto sunk = draw(gpu, false, false);
            GIANT_CHECK(flat.size() == k_w * k_h * 4 && sunk.size() == flat.size());
            if (flat.size() == k_w * k_h * 4 && sunk.size() == flat.size()) {
                // Down the middle, over the decal: some of it darker by more than the floor's lost sky
                // alone (half at the most), and none of it black.
                int darkest = 100;
                for (u32 y = k_h / 2 - 8; y <= k_h / 2 + 8; ++y) {
                    const usize at = (static_cast<usize>(y) * k_w + k_w / 2) * 4;
                    if (flat[at] > 40) {
                        darkest = std::min(darkest, int{sunk[at]} * 100 / int{flat[at]});
                    }
                }
                GIANT_CHECK(darkest < 60);
                GIANT_CHECK(darkest > 0);
            }
        }
        frame.lighting.sun_direction = side_sun;
        frame.lighting.sky_light = dim_sky;
        frame.lighting.ground_light = dim_ground;
        decals[0].height_map = k_no_texture;
    }
    // Anti-aliasing (on by default) only softens edges: with it off the
    // silhouettes are hard steps, and every pixel SMAA changed sits on one.
    frame.decals = {};
    frame.settings.antialiasing = false;
    const auto aliased = draw(false, false, false);
    GIANT_CHECK(renderer->last_stats().post_draws == 3); // the near light, the screen reflections pass, then tone mapping
    frame.settings.antialiasing = true;
    const auto smoothed = draw(false, false, false);
    GIANT_CHECK(renderer->last_stats().post_draws == 6);
    if (aliased.size() == k_w * k_h * 4 && smoothed.size() == aliased.size()) {
        // How far apart two pixels are: their largest channel difference
        // (luma alone misses a dark grey against the blue background).
        const auto apart = [&aliased](u32 x, u32 y, u32 x2, u32 y2) {
            const usize i = (static_cast<usize>(y) * k_w + x) * 4;
            const usize j = (static_cast<usize>(y2) * k_w + x2) * 4;
            int most = 0;
            for (usize c = 0; c < 3; ++c) most = std::max(most, std::abs(int{aliased[i + c]} - int{aliased[j + c]}));
            return static_cast<double>(most);
        };
        usize changed = 0;
        usize off_edge = 0;
        for (u32 y = 1; y + 1 < k_h; ++y) {
            for (u32 x = 1; x + 1 < k_w; ++x) {
                const usize i = (static_cast<usize>(y) * k_w + x) * 4;
                bool differs = false;
                for (usize c = 0; c < 3; ++c) {
                    differs = differs || std::abs(int{aliased[i + c]} - int{smoothed[i + c]}) > 2;
                }
                if (!differs) {
                    continue;
                }
                ++changed;
                const double step = std::max({apart(x, y, x - 1, y), apart(x, y, x + 1, y), apart(x, y, x, y - 1),
                                              apart(x, y, x, y + 1)});
                if (step < 8.0) {
                    ++off_edge;
                    std::printf("smaa changed a pixel off the edges: (%u, %u) %u %u %u -> %u %u %u, step %.1f\n", x, y,
                                aliased[i], aliased[i + 1], aliased[i + 2], smoothed[i], smoothed[i + 1],
                                smoothed[i + 2], step);
                }
            }
        }
        GIANT_CHECK(changed > 10);                     // the silhouettes were smoothed
        GIANT_CHECK(changed < aliased.size() / 4 / 8); // ...and only they
        GIANT_CHECK(off_edge == 0);
        const usize sky = (2 * k_w + 2) * 4;
        GIANT_CHECK(smoothed[sky] == aliased[sky] && smoothed[sky + 2] == aliased[sky + 2]);
    }
    // Specular anti-aliasing only widens highlights where normals bend
    // faster than a pixel shows: on this large smooth sphere, barely at all.
    frame.settings.specular_antialiasing = false;
    const auto unfiltered = draw(false, false, false);
    frame.settings.specular_antialiasing = true;
    GIANT_CHECK(differing(unfiltered) <= pixels.size() / 50);
    // A small, mirror-like sphere a few pixels wide: its normals turn fast
    // across each pixel, so the filter must widen its highlight (here it
    // lights pixels whose centres the sharp highlight missed).
    std::vector<Instance> shiny(1);
    shiny[0].mesh = renderer->builtin(BuiltinMesh::sphere);
    shiny[0].position = camera + DVec3{0.0, 0.0, -12.0};
    shiny[0].scale = {0.8f, 0.8f, 0.8f};
    std::vector<Material> mirror(1);
    mirror[0].base_color = {0.05f, 0.05f, 0.05f};
    mirror[0].roughness = 0.05f;
    mirror[0].metallic = 1.0f;
    frame.instances = shiny;
    frame.materials = mirror;
    frame.lighting.sun_direction = {0.0f, 0.0f, 1.0f}; // behind the camera: the highlight faces it
    frame.settings.specular_antialiasing = false;
    const auto sharp = draw(false, false, false);
    frame.settings.specular_antialiasing = true;
    const auto filtered = draw(false, false, false);
    usize widened = 0;
    for (usize i = 0; i < sharp.size() && i < filtered.size(); ++i) {
        widened += std::abs(int{sharp[i]} - int{filtered[i]}) > 2 ? 1 : 0;
    }
    GIANT_CHECK(widened > 0);
    // No shadows: no pass for the sun's.
    GIANT_CHECK(!renderer->last_stats().shadows && !renderer->last_stats().sun_pass);
    device->destroy(target);
    renderer.reset();
    device->wait_idle();
    GIANT_CHECK(!device->device_lost());
    GIANT_CHECK(device->validation_errors() == 0);
}
#endif

GIANT_TEST("render: shadow pages are drawn again when the detail error changes") {
    // Pages hold their casters at the detail error they were drawn with.
    NullScene s(false);
    if (s.renderer == nullptr) return;
    std::vector<Instance> instances(2);
    instances[0].mesh = s.renderer->builtin(BuiltinMesh::plane);
    instances[0].scale = {40.0f, 1.0f, 40.0f};
    instances[1].mesh = s.renderer->builtin(BuiltinMesh::cube);
    instances[1].position = {0.0, 1.0, -4.0};
    FrameInput frame = measured_frame();
    frame.instances = instances;
    frame.view.position = {0.0, 2.0, 0.0};
    frame.lighting.sun_direction = {0.3f, 0.9f, 0.2f};
    frame.settings.antialiasing = false;
    s.draw(frame);
    ShadowPages& pages = s.renderer->shadow_pages();
    std::vector<u32> bits(pages.levels() * 8, 0u);
    const DVec3 l = pages.to_light(instances[1].position);
    const double size = pages.page_size(0);
    const u32 slot = pages.slot_of(i32(std::floor(l.x / size)), i32(std::floor(l.y / size)));
    bits[slot / 32] |= 1u << (slot % 32);
    pages.request(bits);
    RenderStats st = s.draw(frame);
    GIANT_CHECK(st.shadow_drawn == 1);
    st = s.draw(frame);
    GIANT_CHECK(st.shadow_drawn == 0);
    frame.settings.lod_error_pixels = 0.5f;
    st = s.draw(frame);
    GIANT_CHECK(st.shadow_drawn == 1);
    st = s.draw(frame);
    GIANT_CHECK(st.shadow_drawn == 0);
}

GIANT_TEST("render: d3d12 casts sun shadows from shadow pages") {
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

    // Ground, and a cube floating over it; the camera 6 m up looking
    // straight down (screen right is +X, screen up is -Z), far from the origin.
    const DVec3 origin{-40'000.0, 120.0, 70'000.0};
    std::vector<Instance> instances(2);
    instances[0].mesh = renderer->builtin(BuiltinMesh::plane);
    instances[0].position = origin;
    instances[0].scale = {40.0f, 1.0f, 40.0f};
    instances[1].mesh = renderer->builtin(BuiltinMesh::cube);
    instances[1].position = origin + DVec3{0.0, 1.5, 0.0};
    std::vector<Material> materials(1);
    materials[0].base_color = {0.7f, 0.7f, 0.7f};
    materials[0].roughness = 0.9f;
    FrameInput frame = measured_frame();
    frame.settings.auto_exposure = false; // (Lighting::exposure alone, no bloom: the colours checked hold)
    frame.settings.bloom = false;
    frame.view.position = origin + DVec3{0.0, 6.0, 0.0};
    frame.view.orientation = quat_from_axis_angle({1.0f, 0.0f, 0.0f}, -k_pi * 0.5f);
    frame.instances = instances;
    frame.materials = materials;
    // The sun to the +X side: the cube's shadow falls towards -X, from
    // about x = -2 to -0.25 (the cube hides x in [-0.75, 0.75] from above).
    frame.lighting.sun_direction = normalize_or_zero(Vec3{0.6f, 0.8f, 0.0f});
    frame.lighting.sun_light = {3.0f, 3.0f, 3.0f};
    frame.lighting.sky_light = {0.1f, 0.1f, 0.1f};
    frame.lighting.ground_light = {0.1f, 0.1f, 0.1f};
    frame.settings.antialiasing = false;
    frame.settings.gi = false; // the light here is the sun's alone (gi is tested below)
    // Shading asks for pages; they are read back two frames on and drawn.
    const auto draw = [&](bool shadows) {
        frame.settings.shadows = shadows;
        for (int i = 0; i < 16; ++i) {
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
    const auto plain = draw(false);
    const auto shadowed = draw(true);
    const RenderStats st = renderer->last_stats();
    GIANT_CHECK(st.shadows && st.shadow_pages > 0 && st.shadow_waiting == 0 && st.shadow_missing == 0);
    GIANT_CHECK(plain.size() == k_w * k_h * 4 && shadowed.size() == plain.size());
    if (plain.size() == k_w * k_h * 4 && shadowed.size() == plain.size()) {
        const auto at = [](const std::vector<u8>& p, u32 x, u32 y) { return int{p[(static_cast<usize>(y) * k_w + x) * 4]}; };
        // About 0.108 m a pixel on the ground; the centre is x = 0.
        const u32 shade_x = k_w / 2 - 13; // x = -1.4 m: in the shadow
        const u32 open_x = k_w / 2 + 16;  // x = +1.7 m: in the sun
        GIANT_CHECK(at(shadowed, shade_x, k_h / 2) < at(plain, shade_x, k_h / 2) / 2);
        // No shadow acne: open ground is as bright as without shadows.
        for (u32 y = 4; y < k_h - 4; y += 6) {
            GIANT_CHECK(std::abs(at(shadowed, open_x, y) - at(plain, open_x, y)) <= 3);
            GIANT_CHECK(std::abs(at(shadowed, k_w - 3, y) - at(plain, k_w - 3, y)) <= 3);
        }
        // The cube's lit top is unchanged too.
        GIANT_CHECK(std::abs(at(shadowed, k_w / 2, k_h / 2) - at(plain, k_w / 2, k_h / 2)) <= 3);
    }
    // Moving the cube moves its shadow (its pages are drawn again).
    instances[1].position.z += 3.0; // 28 pixels down the screen
    const auto moved = draw(true);
    if (moved.size() == k_w * k_h * 4 && plain.size() == moved.size()) {
        const auto at = [](const std::vector<u8>& p, u32 x, u32 y) { return int{p[(static_cast<usize>(y) * k_w + x) * 4]}; };
        const u32 shade_x = k_w / 2 - 13;
        GIANT_CHECK(std::abs(at(moved, shade_x, k_h / 2) - at(plain, shade_x, k_h / 2)) <= 3); // sunlit again
    }
    // The sun turned a degree (a clock running): the next frame, with one
    // page drawn a frame, still shows the shadow (the previous view stands
    // in while the new view's pages are drawn), and it settles in the new.
    instances[1].position.z -= 3.0;
    const auto settled = draw(true);
    frame.settings.shadow_pages_per_frame = 1;
    frame.lighting.sun_direction = normalize_or_zero(Vec3{0.6f, 0.8f, 0.014f});
    {
        rhi::CommandList* cmd = device->begin_frame(nullptr);
        GIANT_CHECK(cmd != nullptr);
        if (cmd != nullptr) {
            renderer->render(*cmd, target, frame);
            device->end_frame();
        }
        device->wait_idle();
    }
    const auto stepped = device->read_texture(target);
    GIANT_CHECK(renderer->last_stats().shadow_waiting > 0); // (the new view not drawn yet)
    if (stepped.size() == k_w * k_h * 4 && settled.size() == stepped.size() && plain.size() == stepped.size()) {
        const auto at = [](const std::vector<u8>& p, u32 x, u32 y) { return int{p[(static_cast<usize>(y) * k_w + x) * 4]}; };
        const u32 shade_x = k_w / 2 - 13;
        std::printf("sun step: shadow %d, just after the step %d, lit %d\n", at(settled, shade_x, k_h / 2),
                    at(stepped, shade_x, k_h / 2), at(plain, shade_x, k_h / 2));
        GIANT_CHECK(at(settled, shade_x, k_h / 2) < at(plain, shade_x, k_h / 2) / 2);
        GIANT_CHECK(std::abs(at(stepped, shade_x, k_h / 2) - at(settled, shade_x, k_h / 2)) <= 6);
    }
    frame.settings.shadow_pages_per_frame = RenderSettings{}.shadow_pages_per_frame;
    const auto after = draw(true);
    GIANT_CHECK(renderer->last_stats().shadow_waiting == 0);
    if (after.size() == k_w * k_h * 4 && plain.size() == after.size()) {
        const auto at = [](const std::vector<u8>& p, u32 x, u32 y) { return int{p[(static_cast<usize>(y) * k_w + x) * 4]}; };
        GIANT_CHECK(at(after, k_w / 2 - 13, k_h / 2) < at(plain, k_w / 2 - 13, k_h / 2) / 2);
    }
    GIANT_CHECK(!device->device_lost());
    GIANT_CHECK(device->validation_errors() == 0);
    device->destroy(target);
}

GIANT_TEST("render: d3d12 copies of one material differ in brightness by their seeds; none at copy_tone 0 or with no seed") {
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
    // Seeds whose tones are near the darkest and the brightest.
    u32 dark = 1, bright = 1;
    for (u32 seed = 1; seed < 20000; ++seed) {
        if (copy_tone_of(seed) < copy_tone_of(dark)) dark = seed;
        if (copy_tone_of(seed) > copy_tone_of(bright)) bright = seed;
    }
    GIANT_CHECK(copy_tone_of(dark) < 16 && copy_tone_of(bright) > gpu::k_copy_tones - 16);
    // Three plates seen from above, left to right, one material: the dark seed, no seed, the bright seed.
    const DVec3 origin{-40'000.0, 120.0, 70'000.0};
    std::vector<Instance> instances(3);
    const u32 seeds[3] = {dark, 0, bright};
    for (u32 k = 0; k < 3; ++k) {
        instances[k].mesh = renderer->builtin(BuiltinMesh::plane);
        instances[k].position = origin + DVec3{(static_cast<double>(k) - 1.0) * 2.2, 0.0, 0.0};
        instances[k].scale = {2.0f, 1.0f, 4.0f};
        instances[k].seed = seeds[k];
    }
    std::vector<Material> materials(1);
    materials[0].base_color = {0.4f, 0.4f, 0.4f};
    materials[0].roughness = 0.9f;
    FrameInput frame = measured_frame();
    frame.settings.auto_exposure = false;
    frame.settings.bloom = false;
    frame.settings.antialiasing = false;
    frame.settings.gi = false;
    frame.settings.shadows = false;
    frame.settings.contact_shadows = false;
    frame.view.position = origin + DVec3{0.0, 5.0, 0.0};
    frame.view.orientation = quat_from_axis_angle({1.0f, 0.0f, 0.0f}, -k_pi * 0.5f);
    frame.instances = instances;
    frame.lighting.sun_direction = normalize_or_zero(Vec3{0.0f, 1.0f, 0.0f});
    frame.lighting.sun_light = {2.0f, 2.0f, 2.0f};
    frame.lighting.sky_light = {0.1f, 0.1f, 0.1f};
    frame.lighting.ground_light = {0.1f, 0.1f, 0.1f};
    const auto draw = [&](float copy_tone) {
        materials[0].copy_tone = copy_tone;
        frame.materials = materials;
        for (int i = 0; i < 8; ++i) {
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
    const auto off = draw(0.0f);
    const auto on = draw(1.0f);
    GIANT_CHECK(off.size() == k_w * k_h * 4 && on.size() == off.size());
    if (off.size() == k_w * k_h * 4 && on.size() == off.size()) {
        const auto at = [](const std::vector<u8>& p, u32 x) { return int{p[(static_cast<usize>(k_h / 2) * k_w + x) * 4]}; };
        // (The plates' middles across the view: 2.2 m apart, 5 m below the eye.)
        const u32 left = k_w / 2 - 20, middle = k_w / 2, right = k_w / 2 + 20;
        std::printf("copy tones: off %d %d %d, on %d %d %d\n", at(off, left), at(off, middle), at(off, right), at(on, left),
                    at(on, middle), at(on, right));
        // Off: all alike. On: the dark seed darker, the bright one brighter, no seed as off.
        GIANT_CHECK(std::abs(at(off, left) - at(off, middle)) <= 2 && std::abs(at(off, right) - at(off, middle)) <= 2);
        GIANT_CHECK(at(on, left) < at(off, left) - 20 && at(on, right) > at(off, right) + 15);
        GIANT_CHECK(std::abs(at(on, middle) - at(off, middle)) <= 2);
    }
    GIANT_CHECK(!device->device_lost());
    GIANT_CHECK(device->validation_errors() == 0);
    device->destroy(target);
}

GIANT_TEST("render: d3d12 grime's blotches lie in the world without a seam at its wrap, and ride with what can move") {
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
    std::vector<Material> materials(1);
    materials[0].base_color = {0.4f, 0.4f, 0.4f};
    materials[0].roughness = 0.9f;
    materials[0].grime_noise_size = 3.0f; // (1365 cells round the wrap: no power of two)
    std::vector<Instance> instances(1);
    instances[0].mesh = renderer->builtin(BuiltinMesh::plane);
    instances[0].scale = {40.0f, 1.0f, 40.0f};
    instances[0].seed = 77;
    FrameInput frame = measured_frame();
    frame.settings.auto_exposure = false;
    frame.settings.bloom = false;
    frame.settings.antialiasing = false;
    frame.settings.gi = false;
    frame.settings.shadows = false;
    frame.settings.contact_shadows = false;
    frame.view.orientation = quat_from_axis_angle({1.0f, 0.0f, 0.0f}, -k_pi * 0.5f);
    frame.lighting.sun_direction = normalize_or_zero(Vec3{0.0f, 1.0f, 0.0f});
    frame.lighting.sun_light = {2.0f, 2.0f, 2.0f};
    frame.lighting.sky_light = {0.1f, 0.1f, 0.1f};
    frame.lighting.ground_light = {0.1f, 0.1f, 0.1f};
    // The plate at `at`, seen from 6 m over it.
    const auto draw = [&](const DVec3& at, float noise, Blotches blotches) {
        materials[0].grime_noise = noise;
        instances[0].position = at;
        instances[0].blotches = blotches;
        frame.materials = materials;
        frame.instances = instances;
        frame.view.position = at + DVec3{0.0, 6.0, 0.0};
        for (int i = 0; i < 8; ++i) {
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
    // The red channel's spread over the view, and the largest and mean difference of two views.
    const auto spread = [](const std::vector<u8>& p) {
        int lo = 255, hi = 0;
        for (usize i = 0; i + 3 < p.size(); i += 4) {
            lo = std::min<int>(lo, p[i]);
            hi = std::max<int>(hi, p[i]);
        }
        return hi - lo;
    };
    const auto differ = [](const std::vector<u8>& a, const std::vector<u8>& b) {
        int most = 0;
        double sum = 0.0;
        for (usize i = 0; i + 3 < a.size() && i + 3 < b.size(); i += 4) {
            const int d = std::abs(int{a[i]} - int{b[i]});
            most = std::max(most, d);
            sum += d;
        }
        return std::pair<int, double>{most, sum / static_cast<double>(a.size() / 4)};
    };
    const DVec3 origin{-40'000.0, 120.0, 70'000.0};
    const auto plain = draw(origin, 0.0f, Blotches::world);
    const auto dirty = draw(origin, 1.0f, Blotches::world);
    // Either side of the wrap (gpu::k_grime_wrap), 1 m apart: the same blotches where the views
    // overlap, those read from past its end and from before its start.
    const DVec3 edge{-10.0 * gpu::k_grime_wrap, 120.0, 100.0};
    const auto before = draw(edge - DVec3{0.5, 0.0, 0.0}, 1.0f, Blotches::world);
    const auto after = draw(edge + DVec3{0.5, 0.0, 0.0}, 1.0f, Blotches::world);
    // What bends out of shape takes none.
    const auto none = draw(origin, 1.0f, Blotches::none);
    // How unlike `after` is to `before` slid by `by` pixels across, over the middle row (mean).
    const auto slid = [&](int by) {
        double sum = 0.0;
        int n = 0;
        for (int x = 0; x < static_cast<int>(k_w); ++x) {
            const int from = x + by;
            if (from < 0 || from >= static_cast<int>(k_w)) continue;
            const usize row = static_cast<usize>(k_h / 2) * k_w;
            sum += std::abs(int{after[(row + static_cast<usize>(x)) * 4]} - int{before[(row + static_cast<usize>(from)) * 4]});
            ++n;
        }
        return n > 0 ? sum / n : 255.0;
    };
    // 3 m on: the world's blotches stay behind; its own come along.
    const auto moved = draw(origin + DVec3{3.0, 0.0, 0.0}, 1.0f, Blotches::world);
    const auto own = draw(origin, 1.0f, Blotches::own);
    const auto own_moved = draw(origin + DVec3{3.0, 0.0, 0.0}, 1.0f, Blotches::own);
    GIANT_CHECK(plain.size() == k_w * k_h * 4 && dirty.size() == plain.size());
    if (plain.size() == k_w * k_h * 4 && dirty.size() == plain.size()) {
        // (1 m across, 6 m below the eye, is this many pixels; a seam would leave no slide that fits.)
        const double pixels = 0.5 * k_h / (6.0 * std::tan(degrees_to_radians(frame.view.vertical_fov_degrees) * 0.5));
        double w = 255.0;
        for (int by = static_cast<int>(pixels) - 1; by <= static_cast<int>(pixels) + 2; ++by) w = std::min(w, slid(by));
        const auto m = differ(dirty, moved);
        const auto o = differ(own, own_moved);
        std::printf("grime noise: spread plain %d dirty %d own %d; over the wrap mean %.2f, moved mean %.2f, own moved most %d\n",
                    spread(plain), spread(dirty), spread(own), w, m.second, o.first);
        GIANT_CHECK(spread(plain) <= 6);
        GIANT_CHECK(spread(dirty) >= 25 && spread(own) >= 25);
        GIANT_CHECK(w <= 2.5 && spread(before) >= 25);
        GIANT_CHECK(spread(none) <= 6);
        GIANT_CHECK(m.second >= 3.0);
        GIANT_CHECK(o.first <= 2);
    }
    GIANT_CHECK(!device->device_lost());
    GIANT_CHECK(device->validation_errors() == 0);
    device->destroy(target);
}

GIANT_TEST("render: d3d12 dirt splashed up from the ground darkens the foot of what stands on it, over the ground's own heights") {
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
    constexpr u32 k_w = 64, k_h = 96;
    rhi::TextureDesc target_desc;
    target_desc.width = k_w;
    target_desc.height = k_h;
    target_desc.format = rhi::Format::rgba8_srgb;
    target_desc.usage = rhi::TextureUsage::render_target;
    const rhi::TextureHandle target = device->create_texture(target_desc);
    // Ground 100 m up over the tiles round the place (none drawn: only its heights).
    const DVec3 foot{-6'400.0 + 20.0, 100.0, 640.0 + 20.0};
    renderer->set_foliage_ground_grid(64.0, 64);
    const auto ground = [&](float height) {
        for (i32 z = 9; z <= 11; ++z) {
            for (i32 x = -101; x <= -99; ++x) {
                GIANT_CHECK(renderer->set_foliage_heights(x, z, std::vector<float>(usize{64} * 64, height)));
            }
        }
    };
    ground(100.0f);
    std::vector<Material> materials(1);
    materials[0].base_color = {0.5f, 0.5f, 0.5f};
    materials[0].roughness = 0.8f;
    materials[0].grime_ground_height = 1.0f;
    // A wall 4 m high, its foot on the ground, seen square on.
    std::vector<Instance> instances(1);
    instances[0].mesh = renderer->builtin(BuiltinMesh::cube);
    instances[0].position = foot + DVec3{0.0, 2.0, 0.0};
    instances[0].scale = {6.0f, 4.0f, 0.4f};
    FrameInput frame = measured_frame();
    frame.settings.auto_exposure = false;
    frame.settings.bloom = false;
    frame.settings.antialiasing = false;
    frame.settings.gi = false;
    frame.settings.shadows = false;
    frame.settings.contact_shadows = false;
    frame.settings.ambient_occlusion = false;
    frame.view.position = foot + DVec3{0.0, 2.0, 5.0};
    frame.lighting.sun_direction = normalize_or_zero(Vec3{0.0f, 0.3f, 1.0f});
    frame.lighting.sun_light = {2.0f, 2.0f, 2.0f};
    frame.lighting.sky_light = {0.1f, 0.1f, 0.1f};
    frame.lighting.ground_light = {0.1f, 0.1f, 0.1f};
    const auto draw = [&](float amount, Blotches blotches) {
        materials[0].grime_ground = amount;
        instances[0].blotches = blotches;
        frame.materials = materials;
        frame.instances = instances;
        for (int i = 0; i < 12; ++i) { // (the heights' tiles uploaded within the frames' budget)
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
    // The wall's red `up` metres over its foot, in the middle of the view.
    const auto at = [&](const std::vector<u8>& p, double up) {
        const double across = std::tan(degrees_to_radians(frame.view.vertical_fov_degrees) * 0.5);
        const double y = (0.5 - 0.5 * (up - 2.0) / (4.8 * across)) * k_h; // (its face 0.2 m nearer than its middle)
        const usize row = static_cast<usize>(std::clamp(y, 0.0, k_h - 1.0));
        return p.size() == usize{k_w} * k_h * 4 ? int{p[(row * k_w + k_w / 2) * 4]} : -1;
    };
    const auto off = draw(0.0f, Blotches::world);
    const auto on = draw(1.0f, Blotches::world);
    const auto rides = draw(1.0f, Blotches::own); // (what can move takes none)
    ground(98.0f);
    const auto high = draw(1.0f, Blotches::world); // (the ground 2 m under its foot: clean)
    std::printf("ground dirt: foot off %d on %d own %d high %d; 2.5 m up off %d on %d\n", at(off, 0.1), at(on, 0.1), at(rides, 0.1),
                at(high, 0.1), at(off, 2.5), at(on, 2.5));
    GIANT_CHECK(at(off, 0.1) > 40 && at(on, 0.1) >= 0 && at(on, 0.1) < at(off, 0.1) - 20);
    GIANT_CHECK(std::abs(at(on, 2.5) - at(off, 2.5)) <= 2);
    GIANT_CHECK(std::abs(at(rides, 0.1) - at(off, 0.1)) <= 2);
    GIANT_CHECK(std::abs(at(high, 0.1) - at(off, 0.1)) <= 2);
    GIANT_CHECK(!device->device_lost());
    GIANT_CHECK(device->validation_errors() == 0);
    device->destroy(target);
}

GIANT_TEST("render: d3d12 the ground lies at the foot of what stands on it as dirt does, soil, specks and a film; not on a flat top, nor what can move") {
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
    constexpr u32 k_w = 64, k_h = 96;
    rhi::TextureDesc target_desc;
    target_desc.width = k_w;
    target_desc.height = k_h;
    target_desc.format = rhi::Format::rgba8_srgb;
    target_desc.usage = rhi::TextureUsage::render_target;
    const rhi::TextureHandle target = device->create_texture(target_desc);
    // Green ground (a terrain layer) 100 m up, its heights over the tiles round the place.
    const DVec3 foot{-6'400.0 + 20.0, 100.0, 640.0 + 20.0};
    renderer->set_foliage_ground_grid(64.0, 64);
    const auto ground = [&](float height) {
        for (i32 z = 9; z <= 11; ++z) {
            for (i32 x = -101; x <= -99; ++x) {
                GIANT_CHECK(renderer->set_foliage_heights(x, z, std::vector<float>(usize{64} * 64, height)));
            }
        }
    };
    ground(100.0f);
    std::vector<Material> materials(2);
    materials[0].terrain = true;
    materials[0].base_color = {0.05f, 0.5f, 0.05f};
    materials[1].base_color = {0.9f, 0.03f, 0.03f};
    materials[1].roughness = 0.9f;
    std::vector<TerrainLayer> layers(1);
    layers[0].base_color = {0.05f, 0.5f, 0.05f};
    // A red wall 4 m high, its foot on the ground, seen square on.
    std::vector<Instance> instances(2);
    instances[0].mesh = renderer->builtin(BuiltinMesh::plane);
    instances[0].position = foot;
    instances[0].scale = {200.0f, 1.0f, 200.0f};
    instances[0].always_mesh = true;
    instances[1].mesh = renderer->builtin(BuiltinMesh::cube);
    instances[1].position = foot + DVec3{0.0, 2.0, 0.0};
    instances[1].scale = {8.0f, 4.0f, 0.4f};
    instances[1].material = 1;
    instances[1].always_mesh = true;
    FrameInput frame = measured_frame();
    frame.settings.auto_exposure = false;
    frame.settings.bloom = false;
    frame.settings.antialiasing = false;
    frame.settings.gi = false;
    frame.settings.shadows = false;
    frame.settings.contact_shadows = false;
    frame.settings.voxel_world = false;
    frame.settings.multisampling = false; // (each pixel one surface)
    frame.settings.tone_mapper = ToneMapper::linear;
    frame.settings.ambient_occlusion = false;
    frame.view.position = foot + DVec3{0.0, 1.0, 3.0};
    frame.lighting.sun_direction = normalize_or_zero(Vec3{0.0f, 1.0f, 1.0f});
    frame.lighting.sun_light = {1.0f, 1.0f, 1.0f};
    frame.lighting.sky_light = {0.1f, 0.1f, 0.1f};
    frame.lighting.ground_light = {0.1f, 0.1f, 0.1f};
    const auto draw = [&](float amount, Blotches blotches) {
        materials[1].grime_seam = amount;
        instances[1].blotches = blotches;
        frame.materials = materials;
        frame.instances = instances;
        frame.terrain_layers = layers;
        for (int i = 0; i < 12; ++i) { // (the heights' tiles uploaded within the frames' budget)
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
    // How many of the rows' pixels between two heights over the wall's foot are green, in hundredths.
    const auto greens = [&](const std::vector<u8>& p, double low, double high) {
        if (p.size() != usize{k_w} * k_h * 4) return -1;
        const double across = std::tan(degrees_to_radians(frame.view.vertical_fov_degrees) * 0.5);
        const auto row = [&](double up) { return (0.5 - 0.5 * (up - 1.0) / (2.8 * across)) * k_h; }; // (its face 0.2 m nearer)
        int seen = 0, green = 0;
        for (u32 y = 0; y < k_h; ++y) {
            if (y < row(high) || y + 1.0 > row(low)) continue;
            for (u32 x = 0; x < k_w; ++x) {
                const usize i = (usize{y} * k_w + x) * 4;
                ++seen;
                green += p[i + 1] > p[i] ? 1 : 0;
            }
        }
        return seen > 0 ? green * 100 / seen : -1;
    };
    const auto off = draw(0.0f, Blotches::world);
    const auto on = draw(0.5f, Blotches::world);
    const auto rides = draw(0.5f, Blotches::own); // (what can move takes none)
    // How many of them differ from the bare wall's at all (a film or a speck of the ground on them), in hundredths;
    // and by how much they do, the mean of their red.
    const auto rows_of = [&](double low, double high, auto&& each) {
        const double across = std::tan(degrees_to_radians(frame.view.vertical_fov_degrees) * 0.5);
        const auto row = [&](double up) { return (0.5 - 0.5 * (up - 1.0) / (2.8 * across)) * k_h; };
        for (u32 y = 0; y < k_h; ++y) {
            if (y < row(high) || y + 1.0 > row(low)) continue;
            for (u32 x = 0; x < k_w; ++x) each((usize{y} * k_w + x) * 4);
        }
    };
    const auto touched = [&](const std::vector<u8>& p, const std::vector<u8>& bare_wall, double low, double high) {
        if (p.size() != usize{k_w} * k_h * 4 || bare_wall.size() != p.size()) return -1;
        int seen = 0, other = 0;
        rows_of(low, high, [&](usize i) {
            ++seen;
            other += std::abs(int{p[i]} - int{bare_wall[i]}) > 4 || std::abs(int{p[i + 1]} - int{bare_wall[i + 1]}) > 4 ? 1 : 0;
        });
        return seen > 0 ? other * 100 / seen : -1;
    };
    const auto strength = [&](const std::vector<u8>& p, const std::vector<u8>& bare_wall, double low, double high) {
        if (p.size() != usize{k_w} * k_h * 4 || bare_wall.size() != p.size()) return -1.0;
        int seen = 0, sum = 0;
        rows_of(low, high, [&](usize i) {
            ++seen;
            sum += std::abs(int{p[i]} - int{bare_wall[i]});
        });
        return seen > 0 ? double(sum) / seen : -1.0;
    };
    std::printf("ground at its foot: off %d; on, the join %d, over it touched %d, middle green %d touched %d, strength low %.1f high %.1f, "
                "past the lip %d; own %d\n",
                greens(off, 0.0, 0.5), greens(on, -0.02, 0.03), touched(on, off, 0.0, 0.07), greens(on, 0.12, 0.38),
                touched(on, off, 0.12, 0.38), strength(on, off, 0.02, 0.2), strength(on, off, 0.3, 0.5), touched(on, off, 0.55, 1.5),
                greens(rides, 0.0, 0.5));
    GIANT_CHECK(greens(off, 0.0, 0.5) == 0);
    // Where they meet it is the ground's (soil against it); just over that all of it has the ground on it.
    GIANT_CHECK(greens(on, -0.02, 0.03) >= 80 && touched(on, off, 0.0, 0.07) >= 80);
    // Not a band: higher the wall shows through, the ground a film and specks on it, less and less upwards, and
    // none at all from the lip up.
    GIANT_CHECK(greens(on, 0.12, 0.38) <= 25 && touched(on, off, 0.12, 0.38) >= 10);
    GIANT_CHECK(strength(on, off, 0.3, 0.5) < strength(on, off, 0.02, 0.2) * 0.5);
    GIANT_CHECK(greens(on, 0.55, 1.5) == 0 && touched(on, off, 0.45, 1.5) == 0);
    GIANT_CHECK(greens(rides, 0.0, 0.5) == 0);
    // Plain ground, without layers and so without their pass: its one colour lies there the same way.
    {
        const std::vector<TerrainLayer> kept = std::exchange(layers, {});
        materials[0].terrain = false;
        frame.plain_ground = kept[0];
        const auto plain_off = draw(0.0f, Blotches::world), plain = draw(0.5f, Blotches::world);
        frame.plain_ground.reset();
        const auto untold = draw(0.5f, Blotches::world);
        // Ground still marked as having layers (its cells wait to be made anew) shows its own colour meanwhile.
        materials[0].terrain = true;
        frame.plain_ground = kept[0];
        GIANT_CHECK(greens(draw(0.5f, Blotches::world), -0.4, -0.1) == 100);
        frame.plain_ground.reset();
        std::printf("plain ground at its foot: the join %d, over it touched %d, middle green %d, past the lip %d; not told of %d\n",
                    greens(plain, -0.02, 0.03), touched(plain, plain_off, 0.0, 0.07), greens(plain, 0.12, 0.38),
                    touched(plain, plain_off, 0.55, 1.5), greens(untold, 0.03, 0.5));
        GIANT_CHECK(greens(plain, -0.02, 0.03) >= 80 && touched(plain, plain_off, 0.0, 0.07) >= 80);
        GIANT_CHECK(greens(plain, 0.12, 0.38) <= 25 && touched(plain, plain_off, 0.45, 1.5) == 0);
        GIANT_CHECK(greens(untold, 0.03, 0.5) == 0);
        materials[0].terrain = true;
        layers = kept;
    }
    frame.settings.grime = false;
    GIANT_CHECK(greens(draw(0.5f, Blotches::world), 0.0, 0.5) == 0);
    frame.settings.grime = true;
    // Under snow a drift lies banked against its foot, white where the bare wall is red, and none past its reach;
    // none without the ground at its foot (grime_seam 0), nor on what can move.
    {
        const auto whites = [&](const std::vector<u8>& p, double low, double high) {
            if (p.size() != usize{k_w} * k_h * 4) return -1;
            int seen = 0, white = 0;
            rows_of(low, high, [&](usize i) {
                ++seen;
                const int most = std::max({int{p[i]}, int{p[i + 1]}, int{p[i + 2]}});
                const int least = std::min({int{p[i]}, int{p[i + 1]}, int{p[i + 2]}});
                white += most > 150 && least * 100 >= most * 75 ? 1 : 0;
            });
            return seen > 0 ? white * 100 / seen : -1;
        };
        frame.sky.on = true;
        frame.settings.physical_sky = false;
        frame.sky.snow_cover = 1.0f;
        const auto snowed = draw(0.5f, Blotches::world);
        const RenderStats st = renderer->last_stats();
        const auto snowed_bare = draw(0.0f, Blotches::world);
        const auto snowed_rides = draw(0.5f, Blotches::own);
        frame.sky.snow_cover = 0.1f;
        const auto dusted = draw(0.5f, Blotches::world);
        std::printf("under snow: at its foot white %d, bare %d, own %d, past the lip %d touched %d; a dusting: low %d, a hand up %d\n",
                    whites(snowed, 0.01, 0.06), whites(snowed_bare, 0.01, 0.5), whites(snowed_rides, 0.01, 0.5),
                    whites(snowed, 1.15, 1.5), touched(snowed, snowed_bare, 1.15, 1.5), whites(dusted, 0.0, 0.012),
                    whites(dusted, 0.15, 0.5));
        GIANT_CHECK(st.sky);
        GIANT_CHECK(whites(snowed, 0.01, 0.06) >= 90);
        GIANT_CHECK(whites(snowed_bare, 0.01, 0.5) == 0 && whites(snowed_rides, 0.01, 0.5) == 0);
        // (It reaches higher than the soil does, the deepest of it to half a metre; clumps of it cling over that, thin
        // out upwards, and none is past 1.1 m.)
        GIANT_CHECK(whites(snowed, 0.6, 0.8) < 80);
        // (Its upper edge is no straight line: along 40 m of such walls some half metres have it high up, others hardly
        // over the drift. By green: the wall is red, and so is snow's own red.)
        {
            const DVec3 eye = frame.view.position;
            const DVec3 wall = instances[1].position;
            int most = 0, least = 1 << 20;
            frame.sky.snow_cover = 1.0f; // (deep again: a dusting clings no higher than a hand or two)
            for (int place = 0; place < 5; ++place) {
                const DVec3 by{place * 8.0, 0.0, 0.0};
                frame.view.position = eye + by;
                instances[1].position = wall + by;
                const auto here = draw(0.5f, Blotches::world);
                if (here.size() != usize{k_w} * k_h * 4 || snowed_bare.size() != here.size()) continue;
                int parts[4] = {};
                usize nth = 0;
                rows_of(0.6, 0.9, [&](usize i) {
                    parts[nth++ % k_w * 4 / k_w] += int{here[i + 1]} - int{snowed_bare[i + 1]} > 20 ? 1 : 0;
                });
                std::printf("clinging 0.6 to 0.9 m up, %d m along: %d %d %d %d pixels of a quarter\n", place * 8, parts[0], parts[1], parts[2], parts[3]);
                for (const int part : parts) {
                    most = std::max(most, part);
                    least = std::min(least, part);
                }
            }
            frame.view.position = eye;
            instances[1].position = wall;
            GIANT_CHECK(most > 10 && most > 3 * least);
        }
        GIANT_CHECK(whites(snowed, 1.15, 1.5) == 0 && touched(snowed, snowed_bare, 1.15, 1.5) == 0);
        GIANT_CHECK(touched(snowed, snowed_bare, 0.27, 0.45) > 0);
        // (A dusting: a couple of centimetres of it, not the wall a hand up.)
        GIANT_CHECK(whites(dusted, 0.15, 0.5) <= 10);
        frame.sky = {};
        frame.settings.physical_sky = FrameInput{}.settings.physical_sky;
    }
    // From a pace off (7 mm a pixel) its specks are drawn: along a row the wall is not one colour, as bare it is.
    {
        const DVec3 back = frame.view.position;
        frame.view.position = foot + DVec3{0.0, 0.3, 0.8};
        const auto near_on = draw(0.5f, Blotches::world);
        const auto near_bare = draw(0.0f, Blotches::world);
        const auto spread = [&](const std::vector<u8>& p) { // (the widest a row's red is apart, rows 0.05 to 0.3 m up)
            if (p.size() != usize{k_w} * k_h * 4) return -1;
            const double across = std::tan(degrees_to_radians(frame.view.vertical_fov_degrees) * 0.5);
            int widest = 0;
            for (u32 y = 0; y < k_h; ++y) {
                const double up = 0.3 + (0.5 - (y + 0.5) / k_h) * 2.0 * 0.6 * across;
                if (up < 0.05 || up > 0.3) continue;
                int low = 255, high = 0;
                for (u32 x = 0; x < k_w; ++x) {
                    low = std::min(low, int{p[(usize{y} * k_w + x) * 4]});
                    high = std::max(high, int{p[(usize{y} * k_w + x) * 4]});
                }
                widest = std::max(widest, high - low);
            }
            return widest;
        };
        std::printf("from a pace off: a row's red apart by %d on, %d bare\n", spread(near_on), spread(near_bare));
        GIANT_CHECK(spread(near_bare) >= 0 && spread(near_bare) <= 3 && spread(near_on) >= 10);
        frame.view.position = back;
    }
    // Multisampled, no dotted line of bare wall where the two meet (pixels most of the ground's).
    frame.settings.multisampling = true;
    const auto smooth = draw(0.5f, Blotches::world);
    const auto smooth_bare = draw(0.0f, Blotches::world);
    std::printf("multisampled: the join %d, over it touched %d, past the lip %d\n", greens(smooth, -0.02, 0.03),
                touched(smooth, smooth_bare, 0.0, 0.07), touched(smooth, smooth_bare, 0.55, 1.5));
    GIANT_CHECK(greens(smooth, -0.02, 0.03) >= 80 && touched(smooth, smooth_bare, 0.0, 0.07) >= 80 &&
                touched(smooth, smooth_bare, 0.55, 1.5) == 0);
    // Then up at the wall's top edge against the sky, where its foot was in the picture: nothing left of that.
    const Quat level = frame.view.orientation;
    frame.view.orientation = quat_from_axis_angle({1.0f, 0.0f, 0.0f}, 1.08f);
    const auto top = draw(0.5f, Blotches::world);
    const auto bare = draw(0.0f, Blotches::world);
    int worst = 0;
    for (usize i = 0; i < top.size() && i < bare.size(); ++i) worst = std::max(worst, std::abs(int{top[i]} - int{bare[i]}));
    std::printf("top edge: worst %d\n", worst);
    GIANT_CHECK(top.size() == usize{k_w} * k_h * 4 && worst <= 2);
    frame.view.orientation = level;
    frame.settings.multisampling = false;
    // A slab a hand high, seen from straight above: its flat top stays its own.
    instances[1].position = foot + DVec3{0.0, 0.05, 0.0};
    instances[1].scale = {20.0f, 0.1f, 20.0f};
    frame.view.position = foot + DVec3{0.0, 3.1, 0.0};
    frame.view.orientation = quat_from_axis_angle({1.0f, 0.0f, 0.0f}, -1.5707963f);
    const auto slab = draw(0.5f, Blotches::world);
    usize lost = 0;
    for (usize i = 0; i + 3 < slab.size(); i += 4) lost += slab[i + 1] > slab[i] ? 1u : 0u;
    GIANT_CHECK(slab.size() == usize{k_w} * k_h * 4 && lost == 0);
    frame.view = {};
    frame.view.position = foot + DVec3{0.0, 1.0, 3.0};
    instances[1].position = foot + DVec3{0.0, 2.0, 0.0};
    instances[1].scale = {8.0f, 4.0f, 0.4f};
    ground(98.0f); // (the ground's heights 2 m under its foot: clean)
    GIANT_CHECK(greens(draw(0.5f, Blotches::world), 0.0, 0.5) == 0);
    GIANT_CHECK(!device->device_lost());
    GIANT_CHECK(device->validation_errors() == 0);
    device->destroy(target);
}

GIANT_TEST("render: d3d12 a material that casts no shadow (eyelashes) leaves none; made to cast, it does") {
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
    // As the test above: ground, a cube over it (its own material), the sun to +X.
    const DVec3 origin{-40'000.0, 120.0, 70'000.0};
    std::vector<Instance> instances(2);
    instances[0].mesh = renderer->builtin(BuiltinMesh::plane);
    instances[0].position = origin;
    instances[0].scale = {40.0f, 1.0f, 40.0f};
    instances[1].mesh = renderer->builtin(BuiltinMesh::cube);
    instances[1].position = origin + DVec3{0.0, 1.5, 0.0};
    instances[1].material = 1;
    std::vector<Material> materials(2);
    for (Material& m : materials) {
        m.base_color = {0.7f, 0.7f, 0.7f};
        m.roughness = 0.9f;
    }
    materials[1].casts_shadow = false;
    FrameInput frame = measured_frame();
    frame.settings.auto_exposure = false;
    frame.settings.bloom = false;
    frame.settings.antialiasing = false;
    frame.settings.gi = false;
    frame.settings.contact_shadows = false; // (the sun's shadow pages alone)
    frame.view.position = origin + DVec3{0.0, 6.0, 0.0};
    frame.view.orientation = quat_from_axis_angle({1.0f, 0.0f, 0.0f}, -k_pi * 0.5f);
    frame.instances = instances;
    frame.lighting.sun_direction = normalize_or_zero(Vec3{0.6f, 0.8f, 0.0f});
    frame.lighting.sun_light = {3.0f, 3.0f, 3.0f};
    frame.lighting.sky_light = {0.1f, 0.1f, 0.1f};
    frame.lighting.ground_light = {0.1f, 0.1f, 0.1f};
    const auto draw = [&](bool shadows) {
        frame.settings.shadows = shadows;
        frame.materials = materials;
        for (int i = 0; i < 16; ++i) {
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
    const auto plain = draw(false);
    const auto none = draw(true);
    materials[1].casts_shadow = true; // (its pages drawn again)
    const auto cast = draw(true);
    GIANT_CHECK(plain.size() == k_w * k_h * 4 && none.size() == plain.size() && cast.size() == plain.size());
    if (plain.size() == k_w * k_h * 4 && none.size() == plain.size() && cast.size() == plain.size()) {
        const auto at = [](const std::vector<u8>& p, u32 x, u32 y) { return int{p[(static_cast<usize>(y) * k_w + x) * 4]}; };
        const u32 shade_x = k_w / 2 - 13; // x = -1.4 m: where the cube's shadow falls
        std::printf("no-shadow cube: ground %d (no shadows %d), casting %d\n", at(none, shade_x, k_h / 2), at(plain, shade_x, k_h / 2),
                    at(cast, shade_x, k_h / 2));
        GIANT_CHECK(std::abs(at(none, shade_x, k_h / 2) - at(plain, shade_x, k_h / 2)) <= 3);
        GIANT_CHECK(at(cast, shade_x, k_h / 2) < at(plain, shade_x, k_h / 2) / 2);
        // Its own lit top is drawn either way.
        GIANT_CHECK(std::abs(at(none, k_w / 2, k_h / 2) - at(plain, k_w / 2, k_h / 2)) <= 3);
    }
    GIANT_CHECK(!device->device_lost());
    GIANT_CHECK(device->validation_errors() == 0);
    device->destroy(target);
}

GIANT_TEST("render: d3d12 a shadow's edge is soft far from what casts it and sharp by it; softness 0 is hard") {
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

    // Ground; the camera 1 m up looking straight down (screen right is +X,
    // screen down is +Z; about 1.8 cm of ground a pixel). A plate 30 m up
    // whose shadow's edge runs along x = -0.3 m (the sun to the +X side, 37 m
    // of light between the plate and the ground: an edge some 0.35 m wide
    // under the real sun, 0.43 m on the ground), and a small block standing
    // on the ground in that edge at x = -0.05 m, z = 0.4 m, its own shadow
    // falling 15 cm towards -X (x from -0.30 to -0.15; the block's top hides
    // the ground from -0.19 on).
    const DVec3 origin{-40'000.0, 120.0, 70'000.0};
    std::vector<Instance> instances(3);
    instances[0].mesh = renderer->builtin(BuiltinMesh::plane);
    instances[0].position = origin;
    instances[0].scale = {40.0f, 1.0f, 40.0f};
    instances[1].mesh = renderer->builtin(BuiltinMesh::cube);
    instances[1].position = origin + DVec3{18.125, 30.0, 0.0};
    instances[1].scale = {8.0f, 0.2f, 8.0f};
    instances[2].mesh = renderer->builtin(BuiltinMesh::cube);
    instances[2].position = origin + DVec3{-0.05, 0.1, 0.4};
    instances[2].scale = {0.2f, 0.2f, 0.2f};
    std::vector<Material> materials(1);
    materials[0].base_color = {0.7f, 0.7f, 0.7f};
    materials[0].roughness = 0.9f;
    FrameInput frame = measured_frame();
    frame.settings.auto_exposure = false;
    frame.settings.bloom = false;
    frame.settings.antialiasing = false;
    frame.settings.gi = false;
    frame.settings.ambient_occlusion = false; // (the sun's shadow alone)
    frame.settings.contact_shadows = false;
    frame.view.position = origin + DVec3{0.0, 1.0, 0.0};
    frame.view.orientation = quat_from_axis_angle({1.0f, 0.0f, 0.0f}, -k_pi * 0.5f);
    frame.instances = instances;
    frame.materials = materials;
    frame.lighting.sun_direction = normalize_or_zero(Vec3{0.6f, 0.8f, 0.0f});
    frame.lighting.sun_light = {3.0f, 3.0f, 3.0f};
    frame.lighting.sky_light = {0.1f, 0.1f, 0.1f};
    frame.lighting.ground_light = {0.1f, 0.1f, 0.1f};
    const auto draw = [&](float softness) {
        frame.settings.shadow_softness = softness;
        for (int i = 0; i < 40; ++i) { // (pages are asked for, read back and drawn; the wider filters' after)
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
    const auto hard = draw(0.0f);
    const auto slight = draw(0.25f);
    const auto soft = draw(1.0f);
    const auto hazy = draw(NAN); // (not a number: the real sun's)
    GIANT_CHECK(renderer->last_stats().shadows && renderer->last_stats().shadow_waiting == 0);
    GIANT_CHECK(renderer->last_stats().sun_pass);
    GIANT_CHECK(hard.size() == k_w * k_h * 4 && soft.size() == hard.size() && hazy.size() == hard.size());
    if (hard.size() == k_w * k_h * 4 && soft.size() == hard.size() && hazy.size() == hard.size()) {
        const auto at = [](const std::vector<u8>& p, u32 x, u32 y) { return int{p[(static_cast<usize>(y) * k_w + x) * 4]}; };
        const u32 row = k_h / 2 - 8; // (clear of the block)
        const int dark = at(hard, 2, row);        // x = -0.83 m: under the plate
        const int lit = at(hard, k_w / 2 + 8, row); // x = +0.14 m: in the sun
        GIANT_CHECK(dark < lit / 2);
        // How many pixels of the row lie between shade and sun.
        const auto edge = [&](const std::vector<u8>& p) {
            u32 n = 0;
            for (u32 x = 0; x < k_w; ++x) {
                const int v = at(p, x, row);
                n += v > dark + (lit - dark) / 8 && v < lit - (lit - dark) / 8 ? 1u : 0u;
            }
            return n;
        };
        std::printf("soft shadows: dark %d, lit %d, edge %u pixels hard, %u at a quarter, %u soft\n", dark, lit, edge(hard),
                    edge(slight), edge(soft));
        GIANT_CHECK(edge(hard) <= 5);
        GIANT_CHECK(edge(soft) >= 8 && edge(soft) <= 30);
        GIANT_CHECK(edge(slight) + 3 <= edge(soft)); // (a quarter of the sun: a narrower edge)
        // It rises from shade to sun without a step back or a jump, and its ends are the hard shadow's.
        bool rising = true;
        int jump = 0;
        for (u32 x = 1; x < k_w / 2 + 16; ++x) {
            rising = rising && at(soft, x, row) >= at(soft, x - 1, row) - 2;
            jump = std::max(jump, at(soft, x, row) - at(soft, x - 1, row));
        }
        std::printf("soft shadows: the largest step between two pixels of the edge is %d\n", jump);
        GIANT_CHECK(rising && jump <= (lit - dark) / 4);
        GIANT_CHECK(std::abs(at(soft, 2, row) - dark) <= 4 && std::abs(at(soft, k_w / 2 + 16, row) - lit) <= 4);
        // The block's own shadow, cast from a hand's width, is sharp and dark in the plate's soft
        // edge: at x = -0.23 m (inside it) as dark as under the plate, where the row clear of the
        // block is well lit; at x = -0.36 m (6 cm outside it) the plate's soft edge as on that row.
        const u32 block_row = k_h / 2 + 22;
        const u32 inside = k_w / 2 - 13, outside = k_w / 2 - 20;
        std::printf("soft shadows: in the block's shadow %d (the clear row there %d), beside it %d (the clear row %d)\n",
                    at(soft, inside, block_row), at(soft, inside, row), at(soft, outside, block_row), at(soft, outside, row));
        GIANT_CHECK(at(soft, inside, row) > dark + (lit - dark) / 4);
        GIANT_CHECK(at(soft, inside, block_row) <= dark + 8);
        GIANT_CHECK(std::abs(at(soft, outside, block_row) - at(soft, outside, row)) <= (lit - dark) / 8);
        // Not a number is the real sun (softness 1).
        bool same = true;
        for (u32 x = 0; x < k_w; ++x) same = same && std::abs(at(hazy, x, row) - at(soft, x, row)) <= 2;
        GIANT_CHECK(same);
    }
    GIANT_CHECK(!device->device_lost());
    GIANT_CHECK(device->validation_errors() == 0);
    device->destroy(target);
}


GIANT_TEST("render: d3d12 a soft shadow crosses the seam of two ground pieces without a line") {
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

    // The soft edge of the test above (the camera 1 m over the ground looking down, screen down
    // +Z; the plate's edge some 0.43 m wide along x = -0.3 m), on ground made of two pieces that
    // meet along a line across the screen, three quarters down the pixels of one row: each piece
    // an instance, so multisampling takes every pixel of that row for an edge of two surfaces.
    // The smaller share's shadow used to be looked up without the soft edge: in the soft edge
    // the row stood out from the rows beside it.
    FrameInput frame = measured_frame();
    const double pixel = 2.0 * std::tan(0.5 * double(frame.view.vertical_fov_degrees) * 3.14159265358979 / 180.0) / k_h;
    const u32 seam_row = k_h / 2 - 8;
    const double seam = (double(seam_row) + 0.75 - 0.5 * k_h) * pixel;
    const DVec3 origin{-40'000.0, 120.0, 70'000.0};
    std::vector<Instance> instances(3);
    instances[0].mesh = renderer->builtin(BuiltinMesh::plane);
    instances[0].position = origin + DVec3{0.0, 0.0, 0.5 * (seam - 20.0)};
    instances[0].scale = {40.0f, 1.0f, static_cast<float>(seam + 20.0)};
    instances[1].mesh = renderer->builtin(BuiltinMesh::plane);
    instances[1].position = origin + DVec3{0.0, 0.0, 0.5 * (seam + 20.0)};
    instances[1].scale = {40.0f, 1.0f, static_cast<float>(20.0 - seam)};
    instances[2].mesh = renderer->builtin(BuiltinMesh::cube);
    instances[2].position = origin + DVec3{18.125, 30.0, 0.0};
    instances[2].scale = {8.0f, 0.2f, 8.0f};
    std::vector<Material> materials(1);
    materials[0].base_color = {0.7f, 0.7f, 0.7f};
    materials[0].roughness = 0.9f;
    frame.settings.auto_exposure = false;
    frame.settings.bloom = false;
    frame.settings.antialiasing = false;
    frame.settings.gi = false;
    frame.settings.ambient_occlusion = false;
    frame.settings.contact_shadows = false;
    frame.settings.shadow_softness = 1.0f;
    frame.view.position = origin + DVec3{0.0, 1.0, 0.0};
    frame.view.orientation = quat_from_axis_angle({1.0f, 0.0f, 0.0f}, -k_pi * 0.5f);
    frame.instances = instances;
    frame.materials = materials;
    frame.lighting.sun_direction = normalize_or_zero(Vec3{0.6f, 0.8f, 0.0f});
    frame.lighting.sun_light = {3.0f, 3.0f, 3.0f};
    frame.lighting.sky_light = {0.1f, 0.1f, 0.1f};
    frame.lighting.ground_light = {0.1f, 0.1f, 0.1f};
    // `drop`: the piece further down the screen lies so many metres lower (a step), reaching a
    // metre under the upper one (or the eye would see past the step's edge to the background
    // between the two: a step seen from above shows its lower face from right under the edge).
    const auto draw = [&](DebugView view, double drop) {
        const double from = drop > 0.0 ? seam - 1.0 : seam;
        instances[1].position = origin + DVec3{0.0, -drop, 0.5 * (from + 20.0)};
        instances[1].scale = {40.0f, 1.0f, static_cast<float>(20.0 - from)};
        frame.instances = instances;
        frame.settings.debug_view = view;
        for (int i = 0; i < 40; ++i) { // (pages are asked for, read back and drawn; the wider filters' after)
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
    const auto lit = draw(DebugView::lit, 0.0);
    GIANT_CHECK(renderer->last_stats().multisampled);
    GIANT_CHECK(renderer->last_stats().shadows && renderer->last_stats().shadow_waiting == 0);
    const auto search = draw(DebugView::shadow_search, 0.0);
    // (The view shows the sun pass's own lookups, which it hands on in the sun's place.)
    GIANT_CHECK(!renderer->last_stats().screen_reflections && renderer->last_stats().sun_pass);
    // A step of 10 cm at the seam (five pixels and more from the upper piece's plane): two faces,
    // the lower of which may lie in the upper's shadow, so its share keeps its own lookup.
    const auto step = draw(DebugView::shadow_search, 0.1);
    const auto filter = draw(DebugView::shadow_filter, 0.0);
    GIANT_CHECK(lit.size() == k_w * k_h * 4 && search.size() == lit.size() && step.size() == lit.size() && filter.size() == lit.size());
    if (lit.size() == k_w * k_h * 4 && search.size() == lit.size() && step.size() == lit.size() && filter.size() == lit.size()) {
        const auto at = [](const std::vector<u8>& p, u32 x, u32 y, u32 channel) {
            return int{p[(static_cast<usize>(y) * k_w + x) * 4 + channel]};
        };
        // The row of the seam against the rows above and below it, all across the picture (shade,
        // soft edge and sun): the light of their mean (the edge's small ripple along the shadow
        // texels, which lie at 45 degrees to it, goes evenly from row to row), and in the shadow
        // search's view the same blue (the level the pixel reads, the same all over this ground,
        // which a surface without the soft edge left at 0; red and green ripple with the texels).
        int apart = 0, apart_view = 0, edge = 0, blue = 0;
        const int dark = at(lit, 2, seam_row - 2, 0), sunny = at(lit, k_w / 2 + 16, seam_row - 2, 0);
        for (u32 x = 0; x < k_w; ++x) {
            const int beside = at(lit, x, seam_row - 2, 0);
            edge += beside > dark + (sunny - dark) / 8 && beside < sunny - (sunny - dark) / 8 ? 1 : 0;
            blue = std::max(blue, at(search, x, seam_row - 2, 2));
            apart = std::max(apart, std::abs(2 * at(lit, x, seam_row, 0) - at(lit, x, seam_row - 1, 0) - at(lit, x, seam_row + 1, 0)) / 2);
            for (const u32 other : {seam_row - 1, seam_row + 1}) {
                apart_view = std::max(apart_view, std::abs(at(search, x, seam_row, 2) - at(search, x, other, 2)));
            }
        }
        std::printf("ground seam: dark %d, sunny %d, the soft edge %d pixels; the seam's row is %d apart from the rows beside it, "
                    "%d in the search view's blue (blue up to %d)\n",
                    dark, sunny, edge, apart, apart_view, blue);
        GIANT_CHECK(dark < sunny / 2 && edge >= 8);
        GIANT_CHECK(apart <= 4);
        GIANT_CHECK(apart_view <= 3);
        // The step: the seam's row is its own surface's three samples of four in the search
        // view's blue (the other's share, looked up without the soft edge, shows nothing there).
        int stepped = 0;
        for (u32 x = 0; x < k_w; ++x) {
            stepped = std::max(stepped, at(step, x, seam_row - 1, 2) - at(step, x, seam_row, 2));
        }
        std::printf("ground seam: with a step the seam's row is up to %d under the row above it in the search view\n", stepped);
        GIANT_CHECK(stepped >= 6);
        // What the views say under the plate and in the open sun: the search finds the plate (red the
        // edge's width, green its weight) or nothing, and the filter view's blue is the hard shadow.
        const u32 shade_x = 2, sun_x = k_w / 2 + 16, row = seam_row - 2;
        std::printf("ground seam: views under the plate: search %d %d %d, filter %d %d %d; in the sun: search %d %d %d, filter %d %d %d\n",
                    at(search, shade_x, row, 0), at(search, shade_x, row, 1), at(search, shade_x, row, 2),
                    at(filter, shade_x, row, 0), at(filter, shade_x, row, 1), at(filter, shade_x, row, 2),
                    at(search, sun_x, row, 0), at(search, sun_x, row, 1), at(search, sun_x, row, 2),
                    at(filter, sun_x, row, 0), at(filter, sun_x, row, 1), at(filter, sun_x, row, 2));
        GIANT_CHECK(at(search, shade_x, row, 0) > 200 && at(search, shade_x, row, 1) > 200);
        GIANT_CHECK(at(search, sun_x, row, 1) < 40);
        GIANT_CHECK(at(filter, shade_x, row, 2) < 40 && at(filter, sun_x, row, 2) > 200);
    }
    GIANT_CHECK(!device->device_lost());
    GIANT_CHECK(device->validation_errors() == 0);
    device->destroy(target);
}

GIANT_TEST("render: d3d12 a soft shadow's slanting edge is a straight line, not a staircase of shadow texels") {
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

    // As the test above (the camera 1 m over the ground looking down, about
    // 1.8 cm a pixel; a plate 30 m up casting an edge some 0.43 m wide
    // through x = -0.3 m at z = 0), with the plate turned 20 degrees about
    // the vertical: its edge slants across the screen, crossing the shadow
    // levels' texels (some 8 pixels on the level the edge's width picks)
    // at a slant. Their steps used to show through the soft edge.
    const DVec3 origin{-40'000.0, 120.0, 70'000.0};
    const float turn = 20.0f * k_pi / 180.0f;
    std::vector<Instance> instances(2);
    instances[0].mesh = renderer->builtin(BuiltinMesh::plane);
    instances[0].position = origin;
    instances[0].scale = {40.0f, 1.0f, 40.0f};
    instances[1].mesh = renderer->builtin(BuiltinMesh::cube);
    instances[1].position = origin + DVec3{18.125 + 4.0 - 4.0 / std::cos(turn), 30.0, 0.0};
    instances[1].rotation = quat_from_axis_angle({0.0f, 1.0f, 0.0f}, turn);
    instances[1].scale = {8.0f, 0.2f, 8.0f};
    std::vector<Material> materials(1);
    materials[0].base_color = {0.7f, 0.7f, 0.7f};
    materials[0].roughness = 0.9f;
    FrameInput frame = measured_frame();
    frame.settings.auto_exposure = false;
    frame.settings.bloom = false;
    frame.settings.antialiasing = false;
    frame.settings.gi = false;
    frame.settings.ambient_occlusion = false;
    frame.settings.contact_shadows = false;
    frame.settings.shadow_softness = 1.0f; // (the real sun's edge: the default is half as wide)
    frame.view.position = origin + DVec3{0.0, 1.0, 0.0};
    frame.view.orientation = quat_from_axis_angle({1.0f, 0.0f, 0.0f}, -k_pi * 0.5f);
    frame.instances = instances;
    frame.materials = materials;
    frame.lighting.sun_direction = normalize_or_zero(Vec3{0.6f, 0.8f, 0.0f});
    frame.lighting.sun_light = {3.0f, 3.0f, 3.0f};
    frame.lighting.sky_light = {0.1f, 0.1f, 0.1f};
    frame.lighting.ground_light = {0.1f, 0.1f, 0.1f};
    for (int i = 0; i < 40; ++i) { // (pages are asked for, read back and drawn; the wider filters' after)
        rhi::CommandList* cmd = device->begin_frame(nullptr);
        GIANT_CHECK(cmd != nullptr);
        if (cmd != nullptr) {
            renderer->render(*cmd, target, frame);
            device->end_frame();
        }
    }
    device->wait_idle();
    const auto image = device->read_texture(target);
    GIANT_CHECK(renderer->last_stats().shadows && renderer->last_stats().shadow_waiting == 0);
    GIANT_CHECK(image.size() == k_w * k_h * 4);
    if (image.size() == k_w * k_h * 4) {
        const auto at = [&](u32 x, u32 y) { return float(image[(static_cast<usize>(y) * k_w + x) * 4]); };
        // Where each row crosses halfway between shade and sun (to a fraction
        // of a pixel), and the straight line through them.
        std::vector<double> ys, xs;
        for (u32 y = 4; y + 4 < k_h; ++y) {
            const float dark = at(2, y), lit = at(k_w - 3, y);
            if (!(dark < lit / 2.0f)) {
                continue;
            }
            const float half = 0.5f * (dark + lit);
            for (u32 x = 1; x < k_w; ++x) {
                if (at(x - 1, y) < half && at(x, y) >= half) {
                    ys.push_back(double(y));
                    xs.push_back(double(x - 1) + double((half - at(x - 1, y)) / (at(x, y) - at(x - 1, y))));
                    break;
                }
            }
        }
        GIANT_CHECK(ys.size() >= 40);
        if (ys.size() >= 40) {
            double my = 0.0, mx = 0.0;
            for (usize i = 0; i < ys.size(); ++i) {
                my += ys[i];
                mx += xs[i];
            }
            my /= double(ys.size());
            mx /= double(ys.size());
            double syy = 0.0, sxy = 0.0;
            for (usize i = 0; i < ys.size(); ++i) {
                syy += (ys[i] - my) * (ys[i] - my);
                sxy += (ys[i] - my) * (xs[i] - mx);
            }
            const double slope = sxy / syy;
            double worst = 0.0, squares = 0.0;
            for (usize i = 0; i < ys.size(); ++i) {
                const double off = xs[i] - (mx + slope * (ys[i] - my));
                worst = std::max(worst, std::abs(off));
                squares += off * off;
            }
            const double rms = std::sqrt(squares / double(ys.size()));
            std::printf("soft shadow staircase: %zu rows, slope %.3f pixels a row, off the line %.2f at most, %.2f rms\n",
                        ys.size(), slope, worst, rms);
            GIANT_CHECK(std::abs(std::abs(slope) - std::tan(double(turn))) < 0.1); // (the edge slants as the plate)
            GIANT_CHECK(worst < 1.0 && rms < 0.4);
        }
    }
    GIANT_CHECK(!device->device_lost());
    GIANT_CHECK(device->validation_errors() == 0);
    device->destroy(target);
}
GIANT_TEST("render: d3d12 a sharp shadow's edge close up is a straight line, the sun's and a lamp's; a wire's thin shadow stays") {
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

    // The camera 0.5 m over the ground looking down through a narrow lens: about 1.8 mm a pixel, the
    // finest shadow texel (7.8 mm) over four of them. A plate 0.6 m up, turned, casts an edge through
    // the middle, sharp at that height; its steps were teeth two pixels deep. Then the plate gone and
    // a wire 6 mm thick in its place.
    const DVec3 origin{-40'000.0, 120.0, 70'000.0};
    std::vector<Instance> instances(2);
    instances[0].mesh = renderer->builtin(BuiltinMesh::plane);
    instances[0].position = origin;
    instances[0].scale = {40.0f, 1.0f, 40.0f};
    instances[1].mesh = renderer->builtin(BuiltinMesh::cube);
    std::vector<Material> materials(1);
    materials[0].base_color = {0.7f, 0.7f, 0.7f};
    materials[0].roughness = 0.9f;
    FrameInput frame = measured_frame();
    frame.settings.auto_exposure = false;
    frame.settings.bloom = false;
    frame.settings.antialiasing = false;
    frame.settings.gi = false;
    frame.settings.ambient_occlusion = false;
    frame.settings.contact_shadows = false;
    frame.view.position = origin + DVec3{0.0, 0.5, 0.0};
    frame.view.orientation = quat_from_axis_angle({1.0f, 0.0f, 0.0f}, -k_pi * 0.5f);
    frame.view.vertical_fov_degrees = 13.2f;
    frame.instances = instances;
    frame.materials = materials;
    frame.lighting.sun_direction = normalize_or_zero(Vec3{0.6f, 0.8f, 0.0f});
    frame.lighting.sun_light = {3.0f, 3.0f, 3.0f};
    frame.lighting.sky_light = {0.1f, 0.1f, 0.1f};
    frame.lighting.ground_light = {0.1f, 0.1f, 0.1f};
    const auto draw = [&] {
        for (int i = 0; i < 24; ++i) {
            rhi::CommandList* cmd = device->begin_frame(nullptr);
            GIANT_CHECK(cmd != nullptr);
            if (cmd != nullptr) {
                renderer->render(*cmd, target, frame);
                device->end_frame();
            }
        }
        device->wait_idle();
        GIANT_CHECK(renderer->last_stats().shadows && renderer->last_stats().shadow_waiting == 0);
        return device->read_texture(target);
    };
    // How far the shadow's edge lies off the straight line through it, in pixels (rms).
    const auto off_line = [&](const std::vector<u8>& image, const char* what, float degrees) {
        GIANT_CHECK(image.size() == k_w * k_h * 4);
        if (image.size() != k_w * k_h * 4) {
            return 99.0;
        }
        const auto at = [&](u32 x, u32 y) { return double(image[(static_cast<usize>(y) * k_w + x) * 4]); };
        std::vector<double> ys, xs;
        for (u32 y = 2; y + 2 < k_h; ++y) {
            const double left = at(1, y), right = at(k_w - 2, y);
            const double half = 0.5 * (left + right);
            for (u32 x = 1; std::abs(left - right) > 40.0 && x < k_w; ++x) {
                if ((at(x - 1, y) < half) != (at(x, y) < half)) {
                    ys.push_back(double(y));
                    xs.push_back(double(x - 1) + (half - at(x - 1, y)) / (at(x, y) - at(x - 1, y)));
                    break;
                }
            }
        }
        GIANT_CHECK(ys.size() >= 50);
        if (ys.size() < 50) {
            return 99.0;
        }
        double my = 0.0, mx = 0.0, syy = 0.0, sxy = 0.0, squares = 0.0;
        for (usize i = 0; i < ys.size(); ++i) {
            my += ys[i] / double(ys.size());
            mx += xs[i] / double(ys.size());
        }
        for (usize i = 0; i < ys.size(); ++i) {
            syy += (ys[i] - my) * (ys[i] - my);
            sxy += (ys[i] - my) * (xs[i] - mx);
        }
        for (usize i = 0; i < ys.size(); ++i) {
            const double off = xs[i] - (mx + sxy / syy * (ys[i] - my));
            squares += off * off;
        }
        const double rms = std::sqrt(squares / double(ys.size()));
        std::printf("%s, turned %.0f: %zu rows, slope %.3f, off the line %.2f pixels rms\n", what, double(degrees), ys.size(), sxy / syy, rms);
        GIANT_CHECK(std::abs(std::abs(sxy / syy) - std::tan(double(degrees * k_pi / 180.0f))) < 0.04);
        return rms;
    };
    // A wire's shadow: the darkest pixel a row against the lit ground, in the row where it shows least, percent.
    const auto faintest = [&](const std::vector<u8>& image, const char* what) {
        int faint = image.size() == k_w * k_h * 4 ? 0 : 100;
        for (u32 y = 2; faint < 100 && y + 2 < k_h; ++y) {
            int least = 255, most = 0;
            for (u32 x = 0; x < k_w; ++x) {
                least = std::min(least, int(image[(static_cast<usize>(y) * k_w + x) * 4]));
                most = std::max(most, int(image[(static_cast<usize>(y) * k_w + x) * 4]));
            }
            faint = std::max(faint, least * 100 / std::max(most, 1));
        }
        std::printf("%s: %d %% of the lit ground's value where it is faintest\n", what, faint);
        return faint;
    };
    const auto turned = [](float degrees) { return quat_from_axis_angle({0.0f, 1.0f, 0.0f}, degrees * k_pi / 180.0f); };
    for (const float degrees : {5.0f, 8.0f, 17.0f}) {
        // (The plate's edge towards -x, its middle over where the sun through the picture's middle meets it.)
        instances[1].position = origin + DVec3{0.45 + 1.0 / std::cos(double(degrees * k_pi / 180.0f)), 0.6, 0.0};
        instances[1].rotation = turned(degrees);
        instances[1].scale = {2.0f, 0.004f, 2.0f};
        // (The 3 x 3 filter alone: 0.35 to 0.76; laid along the edge 0.00 to 0.30, worked out over where the texels fall.)
        GIANT_CHECK(off_line(draw(), "the sun's shadow", degrees) < 0.34);
    }
    instances[1].position = origin + DVec3{0.45, 0.6, 0.0};
    instances[1].rotation = turned(17.0f);
    instances[1].scale = {0.006f, 0.006f, 2.0f};
    GIANT_CHECK(faintest(draw(), "a wire in the sun") < 75);
    // The same by a lamp 2 m up, plate and wire half way: a texel of its tile is 16 mm there (31 in a
    // far lamp's), nine pixels.
    std::vector<LocalLight> lights(1);
    lights[0].position = origin + DVec3{-0.3, 2.0, 0.1};
    lights[0].range = 8.0f;
    lights[0].color = {12.0f, 12.0f, 12.0f};
    lights[0].shadow_id = 77;
    frame.lights = lights;
    frame.lighting.sun_light = {0.0f, 0.0f, 0.0f};
    for (const float degrees : {8.0f, 17.0f}) {
        const double turn = double(degrees * k_pi / 180.0f);
        instances[1].position = origin + DVec3{-0.15 + std::cos(turn), 1.0, 0.05 - std::sin(turn)};
        instances[1].rotation = turned(degrees);
        instances[1].scale = {2.0f, 0.004f, 2.0f};
        // (Four taps alone: 0.5 to 2.2; laid along the edge 0.07 to 0.19, both worked out.)
        GIANT_CHECK(off_line(draw(), "a lamp's shadow", degrees) < 0.8);
    }
    instances[1].position = origin + DVec3{-0.15, 1.0, 0.05};
    instances[1].scale = {0.014f, 0.014f, 2.0f};
    GIANT_CHECK(faintest(draw(), "a wire by a lamp") < 75);
    GIANT_CHECK(!device->device_lost());
    GIANT_CHECK(device->validation_errors() == 0);
    device->destroy(target);
}

GIANT_TEST("render: d3d12 shadows move with the sun between the sun's steps, each as far as its caster, and do not jump at a step") {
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

    // Ground; the camera 0.2 m up looking straight down (screen right is
    // +X, screen down is +Z; 3.6 mm of ground a pixel, the middle pixel is
    // x = 0), the sun to the +X side, hard edges. Three casters, their
    // shadows' right edges on rows of their own:
    // - a plate 7.9 m up (9.9 m along the light): edge at x = -0.04 m on
    //   the middle row. The sun 0.24 degrees lower or higher (under its
    //   step of a quarter) moves it 5.2 cm (14 pixels) to -X or +X with no
    //   page drawn again; 0.3 degrees lower (a step: the pages are drawn
    //   again) 6.5 cm (18 pixels), every frame's edge on the way between;
    // - a block 1.2 m up (1.5 m along the light), under the plate's edge
    //   in the coarse texels: edge at x = +0.02 m on the row z = +0.1 m.
    //   It moves 0.8 cm (2 pixels), not the plate's 14;
    // - a block 6 cm tall standing on the ground at x from 0.10 to 0.16 m:
    //   its shadow from x = 0.055 m on the row z = -0.09 m. It stays, and
    //   the open ground beside it at x = 0.035 m stays lit, though the
    //   plate's shadow 5 cm away leans by more than that.
    const DVec3 origin{-40'000.0, 120.0, 70'000.0};
    std::vector<Instance> instances(4);
    instances[0].mesh = renderer->builtin(BuiltinMesh::plane);
    instances[0].position = origin;
    instances[0].scale = {40.0f, 1.0f, 40.0f};
    instances[1].mesh = renderer->builtin(BuiltinMesh::cube);
    instances[1].position = origin + DVec3{1.885, 8.0, 0.0}; // (its edge x = 5.885, 7.9 m up: 5.885 - 7.9 * 0.75)
    instances[1].scale = {8.0f, 0.2f, 8.0f};
    instances[2].mesh = renderer->builtin(BuiltinMesh::cube);
    instances[2].position = origin + DVec3{0.62, 1.3, 0.2}; // (x to 0.92, 1.2 m up; z from 0.05 to 0.35)
    instances[2].scale = {0.6f, 0.2f, 0.3f};
    instances[3].mesh = renderer->builtin(BuiltinMesh::cube);
    instances[3].position = origin + DVec3{0.13, 0.03, -0.09};
    instances[3].scale = {0.06f, 0.06f, 0.06f};
    std::vector<Material> materials(1);
    materials[0].base_color = {0.7f, 0.7f, 0.7f};
    materials[0].roughness = 0.9f;
    FrameInput frame = measured_frame();
    frame.settings.auto_exposure = false;
    frame.settings.bloom = false;
    frame.settings.antialiasing = false;
    frame.settings.gi = false;
    frame.settings.ambient_occlusion = false; // (the sun's shadow alone)
    frame.settings.contact_shadows = false;
    frame.settings.shadow_softness = 0.0f;
    frame.view.position = origin + DVec3{0.0, 0.2, 0.0};
    frame.view.orientation = quat_from_axis_angle({1.0f, 0.0f, 0.0f}, -k_pi * 0.5f);
    frame.instances = instances;
    frame.materials = materials;
    frame.lighting.sun_light = {3.0f, 3.0f, 3.0f};
    frame.lighting.sky_light = {0.1f, 0.1f, 0.1f};
    frame.lighting.ground_light = {0.1f, 0.1f, 0.1f};
    const double from_up = std::atan2(0.6, 0.8);
    const auto sun_at = [&](double degrees) { // (lower, towards +X)
        const double a = from_up + degrees * 3.14159265358979323846 / 180.0;
        frame.lighting.sun_direction = Vec3{static_cast<float>(std::sin(a)), static_cast<float>(std::cos(a)), 0.0f};
    };
    u32 drawn = 0; // pages drawn over the frames of a draw
    const auto draw = [&](int frames) {
        drawn = 0;
        for (int i = 0; i < frames; ++i) {
            rhi::CommandList* cmd = device->begin_frame(nullptr);
            GIANT_CHECK(cmd != nullptr);
            if (cmd != nullptr) {
                renderer->render(*cmd, target, frame);
                device->end_frame();
            }
            drawn += renderer->last_stats().shadow_drawn;
        }
        device->wait_idle();
        return device->read_texture(target);
    };
    const u32 plate_row = k_h / 2, block_row = k_h / 2 + 28, low_row = k_h / 2 - 25;
    const u32 low_shade = k_w / 2 + 22, low_open = k_w / 2 + 10; // x = 0.08 m and 0.035 m
    const auto at = [](const std::vector<u8>& p, u32 x, u32 y) { return int{p[(static_cast<usize>(y) * k_w + x) * 4]}; };
    // The first pixel of a row past the shadow on its left (k_w: none).
    int dark = 0, lit = 0;
    const auto edge = [&](const std::vector<u8>& p, u32 row) {
        u32 x = 0;
        while (x < k_w && at(p, x, row) <= (dark + lit) / 2) ++x;
        return int(x);
    };
    sun_at(0.0);
    const auto still = draw(40);
    GIANT_CHECK(renderer->last_stats().shadows && renderer->last_stats().shadow_waiting == 0);
    GIANT_CHECK(still.size() == k_w * k_h * 4);
    if (still.size() == k_w * k_h * 4) {
        dark = at(still, 2, plate_row);
        lit = at(still, k_w - 3, plate_row);
        GIANT_CHECK(dark < lit / 2);
        const int plate0 = edge(still, plate_row), block0 = edge(still, block_row);
        std::printf("sun between steps: the plate's edge at pixel %d, the block's at %d; by the low block %d in its shadow, %d beside\n",
                    plate0, block0, at(still, low_shade, low_row), at(still, low_open, low_row));
        GIANT_CHECK(plate0 > 31 && plate0 < 43);  // (x = -0.04 m: 11 pixels left of the middle)
        GIANT_CHECK(block0 > 48 && block0 < 60);  // (x = +0.02 m: 5.5 right)
        GIANT_CHECK(at(still, low_shade, low_row) < (dark + lit) / 2 && at(still, low_open, low_row) > (dark + lit) / 2);
        // (All drawn before the sun moves, so what follows moves no page. How
        // many frames that takes depends on how the light's texel grid is
        // turned against the town's axes: a few more frames of pages at most.)
        u32 settling = 0;
        for (int tries = 0; tries < 6; ++tries) {
            draw(6);
            if (drawn == 0) break;
            settling += drawn;
        }
        std::printf("sun between steps: %u pages drawn after the first 40 frames\n", settling);
        GIANT_CHECK(drawn == 0);
        int plate_low = plate0;
        for (int turn = 0; turn < 2; ++turn) {
            const double degrees = turn == 0 ? -0.24 : 0.24;
            sun_at(degrees);
            const u32 pages_before = renderer->last_stats().shadow_pages;
            const auto leant = draw(10);
            // (Under a step no page is drawn again. Lookups leant after the sun can
            // reach a page first asked for now, drawn once, as the light's grid is
            // turned against the town's axes: every page drawn is a new one.)
            const u32 first_drawn = renderer->last_stats().shadow_pages - pages_before;
            std::printf("sun between steps: %.2f degrees: %u pages drawn, %u of them new\n", degrees, drawn, first_drawn);
            GIANT_CHECK(drawn == first_drawn);
            if (leant.size() != still.size()) {
                continue;
            }
            const int towards = turn == 0 ? 1 : -1; // (a higher sun: shorter shadows, edges to +X)
            const int plate = edge(leant, plate_row), block = edge(leant, block_row);
            std::printf("sun between steps: %.2f degrees lower: the plate's edge at %d, the block's at %d; by the low block %d and %d\n",
                        degrees, plate, block, at(leant, low_shade, low_row), at(leant, low_open, low_row));
            // (7.9 m along the light at 0.24 degrees: 3.3 cm, 9 pixels and the edge's rounding; 10 and 12 on the software adapter.)
            GIANT_CHECK((plate - plate0) * towards >= 8 && (plate - plate0) * towards <= 18);
            // (Its own 2 pixels, not the plate's 10. Outwards, beside the plate's edge, it may wait for the step.)
            GIANT_CHECK((block - block0) * towards >= (turn == 0 ? 0 : 1) && (block - block0) * towards <= 4);
            // Clean edges still: dark on the left, lit on the right.
            if (plate > 6 && plate + 6 < int(k_w)) {
                GIANT_CHECK(std::abs(at(leant, u32(plate - 5), plate_row) - dark) <= 8);
                GIANT_CHECK(std::abs(at(leant, u32(plate + 5), plate_row) - lit) <= 8);
            }
            // The low block's shadow where it was, the ground beside it lit.
            GIANT_CHECK(std::abs(at(leant, low_shade, low_row) - at(still, low_shade, low_row)) <= 8);
            GIANT_CHECK(std::abs(at(leant, low_open, low_row) - at(still, low_open, low_row)) <= 8);
            plate_low = plate;
        }
        // Over the step: every frame's edge lies between where it was and where it ends.
        sun_at(0.3);
        int least = plate_low, most = plate_low;
        u32 redrawn = 0;
        for (int i = 0; i < 40; ++i) {
            const auto one = draw(1);
            redrawn += drawn;
            if (one.size() == still.size()) {
                const int e = edge(one, plate_row);
                least = std::min(least, e);
                most = std::max(most, e);
            }
        }
        const auto ended = draw(1);
        const int plate_end = ended.size() == still.size() ? edge(ended, plate_row) : -1;
        std::printf("sun between steps: after the step the plate's edge at %d (between %d and %d on the way), %u pages drawn\n",
                    plate_end, least, most, redrawn);
        GIANT_CHECK(redrawn > 0); // (a step: the pages were drawn again)
        GIANT_CHECK(plate0 - plate_end >= 14 && plate0 - plate_end <= 22);
        GIANT_CHECK(most <= plate_low + 1 && least >= plate_end - 1);
    }
    GIANT_CHECK(!device->device_lost());
    GIANT_CHECK(device->validation_errors() == 0);
    device->destroy(target);
}

GIANT_TEST("render: d3d12 sways what the wind moves, as the CPU works it out, near the camera only") {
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

    // Grey ground and a red pole 4 m tall (a cube: its middle is its
    // origin, so its top 2 m bend), seen from 8 m straight down (screen
    // right is +X), far from the origin.
    const DVec3 origin{-40'000.0, 120.0, 70'000.0};
    std::vector<Instance> instances(2);
    instances[0].mesh = renderer->builtin(BuiltinMesh::plane);
    instances[0].position = origin;
    instances[0].scale = {40.0f, 1.0f, 40.0f};
    instances[1].mesh = renderer->builtin(BuiltinMesh::cube);
    instances[1].position = origin + DVec3{0.0, 2.0, 0.0};
    instances[1].scale = {0.3f, 4.0f, 0.3f};
    instances[1].material = 1;
    std::vector<Material> materials(2);
    materials[0].base_color = {0.5f, 0.5f, 0.5f};
    materials[1].base_color = {0.9f, 0.05f, 0.05f};
    materials[1].sway = 4.0f;
    FrameInput frame = measured_frame();
    frame.settings.auto_exposure = false; // (Lighting::exposure alone, no bloom: the colours checked hold)
    frame.settings.bloom = false;
    frame.view.position = origin + DVec3{0.0, 8.0, 0.0};
    frame.view.orientation = quat_from_axis_angle({1.0f, 0.0f, 0.0f}, -k_pi * 0.5f);
    frame.instances = instances;
    frame.materials = materials;
    frame.lighting.sun_direction = normalize_or_zero(Vec3{0.0f, 1.0f, 0.2f});
    frame.lighting.sun_light = {3.0f, 3.0f, 3.0f};
    frame.lighting.sky_light = {0.3f, 0.3f, 0.3f};
    frame.lighting.ground_light = {0.1f, 0.1f, 0.1f};
    frame.settings.antialiasing = false;
    frame.settings.gi = false;
    frame.settings.shadows = false;
    // A steady gale along +X: the pole's top leans the most it can, 30%
    // of the 2 m that bend.
    WindClock clock;
    // (1 s in: a moment its rock is all along the wind, none across.)
    clock.advance({{30.0f, 0.0f, 0.0f}, 0.0f}, 1.0);
    const auto draw = [&](const WindState& wind) {
        frame.wind = wind;
        for (int i = 0; i < 8; ++i) {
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
    // The red pixels' rightmost column (the pole's top, seen from above).
    const auto right_edge = [&](const std::vector<u8>& p) {
        int edge = -1;
        if (p.size() != k_w * k_h * 4) return edge;
        for (u32 y = 0; y < k_h; ++y) {
            for (u32 x = 0; x < k_w; ++x) {
                const u8* c = &p[(static_cast<usize>(y) * k_w + x) * 4];
                if (c[0] > 2 * c[1] + 20) edge = std::max(edge, static_cast<int>(x));
            }
        }
        return edge;
    };
    const int still = right_edge(draw(WindState{}));
    const int blown = right_edge(draw(clock.state()));
    // About 0.072 m a pixel at the top (4 m away): 0.6 m is 8 pixels.
    const Vec3 expect = sway_offset(clock.state(), instances[1].position, 2.0f,
                                    instances[1].position + DVec3{0.15, 2.0, 0.0}, 4.0f, 0.0f);
    GIANT_CHECK(std::abs(expect.x - 0.6f) < 0.01f);
    GIANT_CHECK(still > static_cast<int>(k_w / 2) && blown >= still + 6 && blown <= still + 10);
    // The CPU's cut grows its sphere the same way: the same image.
    frame.settings.gpu_culling = false;
    GIANT_CHECK(right_edge(draw(clock.state())) == blown);
    frame.settings.gpu_culling = true;
    // Past wind_distance (or with it 0) it stands still.
    frame.settings.wind_distance = 0.0f;
    GIANT_CHECK(right_edge(draw(clock.state())) == still);
    frame.settings.wind_distance = 3.0f;
    GIANT_CHECK(right_edge(draw(clock.state())) == still);
    // A still material does not move in the gale.
    frame.settings.wind_distance = 150.0f;
    materials[1].sway = 0.0f;
    GIANT_CHECK(right_edge(draw(clock.state())) == still);
    GIANT_CHECK(!device->device_lost());
    GIANT_CHECK(device->validation_errors() == 0);
    device->destroy(target);
}

GIANT_TEST("render: d3d12 swings what hangs from where it hangs, as the CPU works it out, its shadow still") {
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

    // A red block 2 m tall hanging from 4 m over pale ground, seen from 8 m straight down (screen right is
    // +X); the sun low from +X throws its shadow to the left, clear of it.
    geometry::TriangleMesh hung = geometry::make_cube();
    for (geometry::Vertex& v : hung.vertices) v.position.y -= 0.5f;
    const DVec3 origin{-40'000.0, 120.0, 70'000.0};
    std::vector<Instance> instances(2);
    instances[0].mesh = renderer->builtin(BuiltinMesh::plane);
    instances[0].position = origin;
    instances[0].scale = {40.0f, 1.0f, 40.0f};
    instances[1].mesh = renderer->add_mesh(Renderer::prepare_mesh(geometry::build_clusters(hung), -1.0f));
    instances[1].position = origin + DVec3{0.0, 4.0, 0.0};
    instances[1].scale = {0.3f, 2.0f, 0.3f};
    instances[1].material = 1;
    instances[1].moves = true;
    std::vector<Material> materials(2);
    materials[0].base_color = {0.8f, 0.8f, 0.8f};
    materials[1].base_color = {0.9f, 0.05f, 0.05f};
    materials[1].sway = 4.0f;
    FrameInput frame;
    frame.settings.auto_exposure = false;
    frame.settings.bloom = false;
    frame.view.position = origin + DVec3{0.0, 8.0, 0.0};
    frame.view.orientation = quat_from_axis_angle({1.0f, 0.0f, 0.0f}, -k_pi * 0.5f);
    frame.instances = instances;
    frame.materials = materials;
    frame.lighting.sun_direction = normalize_or_zero(Vec3{1.0f, 1.0f, 0.0f});
    frame.lighting.sun_light = {3.0f, 3.0f, 3.0f};
    frame.lighting.sky_light = {0.2f, 0.2f, 0.2f};
    frame.lighting.ground_light = {0.1f, 0.1f, 0.1f};
    frame.settings.antialiasing = false;
    frame.settings.gi = false;
    WindClock clock;
    clock.advance({{30.0f, 0.0f, 0.0f}, 0.0f}, 1.0);
    // The block's rightmost column, and its shadow's leftmost and rightmost.
    struct Seen {
        int block = -1, dark_left = 1000, dark_right = -1;
    };
    const auto draw = [&](const WindState& wind) {
        frame.wind = wind;
        for (int i = 0; i < 12; ++i) {
            rhi::CommandList* cmd = device->begin_frame(nullptr);
            GIANT_CHECK(cmd != nullptr);
            if (cmd != nullptr) {
                renderer->render(*cmd, target, frame);
                device->end_frame();
            }
        }
        device->wait_idle();
        const std::vector<u8> p = device->read_texture(target);
        Seen s;
        if (p.size() != k_w * k_h * 4) return s;
        const u8 lit = p[4 * (k_w * 2 + k_w - 3) + 1];
        for (u32 y = 0; y < k_h; ++y) {
            for (u32 x = 0; x < k_w; ++x) {
                const u8* c = &p[(static_cast<usize>(y) * k_w + x) * 4];
                const int at = static_cast<int>(x);
                if (c[0] > 2 * c[1] + 20) {
                    s.block = std::max(s.block, at);
                } else if (at < static_cast<int>(k_w) / 2 - 6 && c[1] < lit * 7 / 10) {
                    s.dark_left = std::min(s.dark_left, at);
                    s.dark_right = std::max(s.dark_right, at);
                }
            }
        }
        return s;
    };
    const Seen still = draw(WindState{});
    const Seen blown = draw(clock.state());
    // Its foot, 6 m away (55.4 pixels a metre at 1 m), out by a third of its 2 m.
    const Vec3 out = hang_offset(clock.state(), instances[1].position, {0.0f, 1.0f, 0.0f}, 2.0f, instances[1].position + DVec3{0.15, -2.0, 0.0}, 4.0f);
    const int expect = static_cast<int>(48.0f + 55.4f * (0.15f + out.x) / (6.0f - out.y));
    std::fprintf(stderr, "    hanging: block's edge %d still, %d blown (expected %d); shadow %d to %d, %d to %d\n", still.block, blown.block, expect,
                 still.dark_left, still.dark_right, blown.dark_left, blown.dark_right);
    GIANT_CHECK(out.x > 0.3f && still.block > 48 && blown.block >= still.block + 2 && std::abs(blown.block - expect) <= 1);
    GIANT_CHECK(still.dark_right >= still.dark_left && blown.dark_left == still.dark_left && blown.dark_right == still.dark_right);
    frame.settings.gpu_culling = false;
    GIANT_CHECK(draw(clock.state()).block == blown.block);
    GIANT_CHECK(!device->device_lost());
    GIANT_CHECK(device->validation_errors() == 0);
    device->destroy(target);
}

GIANT_TEST("render: d3d12 global illumination bounces colour and shuts out the sky") {
    rhi::DeviceDesc desc;
    desc.backend = rhi::Backend::d3d12;
    desc.software_adapter = true;
    desc.debug_layer = true;
    auto device = rhi::create_device(desc);
    if (device == nullptr) {
        return; // not on Windows
    }
    // A small voxel world, so the software GPU lights it quickly.
    RendererDesc rd;
    rd.voxel_clipmap.levels = 6;
    rd.voxel_clipmap.bricks_per_axis = 16;
    rd.voxel_bricks = 4096;
    auto renderer = Renderer::create(*device, rd);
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

    // White ground and a red wall standing on it (x from 1.8 to 2.2 m, 2 m
    // tall); the camera 6 m up looking straight down (screen right is +X),
    // the sun low from -X: it lights the wall's -X face and the ground
    // before it, and the wall shades the ground behind it out to x = 4.9.
    const DVec3 origin{-40'000.0, 120.0, 70'000.0};
    std::vector<Instance> instances(2);
    instances[0].mesh = renderer->builtin(BuiltinMesh::plane);
    instances[0].position = origin;
    instances[0].scale = {12.0f, 1.0f, 12.0f};
    instances[0].material = 0;
    instances[1].mesh = renderer->builtin(BuiltinMesh::cube);
    instances[1].position = origin + DVec3{2.0, 1.0, 0.0};
    instances[1].scale = {0.4f, 2.0f, 8.0f};
    instances[1].material = 1;
    std::vector<Material> materials(2);
    materials[0].base_color = {0.8f, 0.8f, 0.8f};
    materials[0].roughness = 0.9f;
    materials[1].base_color = {0.9f, 0.05f, 0.05f};
    materials[1].roughness = 0.9f;
    FrameInput frame = measured_frame();
    frame.settings.auto_exposure = false; // (Lighting::exposure alone, no bloom: the colours checked hold)
    frame.settings.bloom = false;
    frame.view.position = origin + DVec3{0.0, 6.0, 0.0};
    frame.view.orientation = quat_from_axis_angle({1.0f, 0.0f, 0.0f}, -k_pi * 0.5f);
    frame.instances = instances;
    frame.materials = materials;
    frame.lighting.sun_direction = normalize_or_zero(Vec3{-0.8f, 0.6f, 0.0f});
    frame.lighting.sun_light = {3.0f, 3.0f, 3.0f};
    frame.lighting.sky_light = {0.4f, 0.4f, 0.4f};
    frame.lighting.ground_light = {0.4f, 0.4f, 0.4f};
    frame.settings.antialiasing = false;
    frame.settings.near_light = false; // (the voxels' bounce alone: the near light has its own test)
    frame.settings.voxel_ms_per_frame = 1000.0f;
    frame.settings.gi_bricks_per_frame = 4096;
    const auto draw = [&](bool gi) {
        frame.settings.gi = gi;
        for (int i = 0; i < 12; ++i) {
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
    const auto flat = draw(false);
    const auto lit = draw(true);
    const RenderStats st = renderer->last_stats();
    GIANT_CHECK(st.gi && st.gi_lit > 0 && st.gi_waiting == 0 && st.voxel_pending == 0);
    GIANT_CHECK(flat.size() == k_w * k_h * 4 && lit.size() == flat.size());
    if (flat.size() == k_w * k_h * 4 && lit.size() == flat.size()) {
        const auto at = [](const std::vector<u8>& p, u32 x, u32 y, u32 c) {
            return int{p[(static_cast<usize>(y) * k_w + x) * 4 + c]};
        };
        // About 0.108 m a pixel on the ground; the centre is x = 0.
        const auto column = [](double x) { return static_cast<u32>(static_cast<int>(k_w / 2) + static_cast<int>(x / 0.108)); };
        const u32 y = k_h / 2;
        // Before the wall (x = 1.2): red light bounced off its lit face.
        const u32 before = column(1.2);
        GIANT_CHECK(at(flat, before, y, 0) == at(flat, before, y, 1)); // grey without
        GIANT_CHECK(at(lit, before, y, 0) > at(lit, before, y, 1) + 6);
        // Behind it, in its shadow (x = 3.5): the wall hides much of the sky.
        const u32 behind = column(3.5);
        GIANT_CHECK(at(lit, behind, y, 1) < at(flat, behind, y, 1) * 19 / 20);
        // Open ground far from the wall (x = -4): about the same either way.
        const u32 open = column(-4.0);
        GIANT_CHECK(std::abs(at(lit, open, y, 1) - at(flat, open, y, 1)) <= at(flat, open, y, 1) / 8 + 2);
    }
    // The bounce light worked out at half size (the default) and taken up by the pixels round
    // each, against every pixel its own: the same picture, but for a level here and there (the
    // light changes over metres; a pixel at the wall's edge works its own out).
    GIANT_CHECK(st.half_size_bounce);
    frame.settings.half_size_bounce = false;
    const auto own = draw(true);
    GIANT_CHECK(!renderer->last_stats().half_size_bounce);
    frame.settings.half_size_bounce = true;
    if (own.size() == lit.size() && lit.size() == k_w * k_h * 4) {
        int most = 0;
        double total = 0.0;
        for (usize i = 0; i < lit.size(); ++i) {
            if (i % 4 == 3) continue;
            const int d = std::abs(int{lit[i]} - int{own[i]});
            most = std::max(most, d);
            total += d;
        }
        const double mean = total / (static_cast<double>(k_w) * k_h * 3.0);
        std::printf("half size bounce against each pixel's own: largest step %d, mean %.3f levels\n", most, mean);
        GIANT_CHECK(most <= 6);
        GIANT_CHECK(mean <= 0.5);
    }
    // The light alone: plain white-grey surfaces, open ground grey and lit.
    frame.settings.debug_view = DebugView::lighting;
    const auto light_only = draw(true);
    if (light_only.size() == k_w * k_h * 4) {
        const usize i = (static_cast<usize>(k_h / 2) * k_w + (k_w / 2 - 37)) * 4; // x = -4: open ground
        // Grey and lit (green and blue alike: the wall's bounce may add a
        // little red even this far off, its cones being wide).
        std::printf("lighting view at x = -4: %d %d %d\n", int{light_only[i]}, int{light_only[i + 1]},
                    int{light_only[i + 2]});
        GIANT_CHECK(light_only[i + 1] > 60 && std::abs(int{light_only[i + 1]} - int{light_only[i + 2]}) <= 3);
        GIANT_CHECK(light_only[i] >= light_only[i + 1]);
    }
    // A pane of glass lying over the ground beside the wall, under snow: its film's light at half size
    // (cs_bounce_glass) against each pixel's own, the same picture likewise.
    frame.settings.debug_view = DebugView::lit;
    frame.settings.clouds = false;
    frame.sky.on = true;
    frame.sky.snow_cover = 1.0f;
    instances.push_back(instances[1]);
    instances[2].position = origin + DVec3{-1.0, 1.0, 0.0};
    instances[2].scale = {4.0f, 0.02f, 4.0f};
    instances[2].material = 2;
    materials.emplace_back();
    materials[2].glass = true;
    materials[2].roughness = 0.05f;
    frame.instances = instances;
    frame.materials = materials;
    const auto film = draw(true);
    GIANT_CHECK(renderer->last_stats().glass && renderer->last_stats().glass_film_pass);
    frame.settings.half_size_bounce = false;
    const auto film_own = draw(true);
    GIANT_CHECK(renderer->last_stats().glass && !renderer->last_stats().glass_film_pass);
    if (film.size() == k_w * k_h * 4 && film_own.size() == film.size()) {
        int most = 0;
        double total = 0.0;
        for (usize i = 0; i < film.size(); ++i) {
            if (i % 4 == 3) continue;
            const int d = std::abs(int{film[i]} - int{film_own[i]});
            most = std::max(most, d);
            total += d;
        }
        const double mean = total / (static_cast<double>(k_w) * k_h * 3.0);
        std::printf("snowed on glass at half size against each pixel's own: largest step %d, mean %.3f levels\n", most, mean);
        GIANT_CHECK(most <= 8);
        GIANT_CHECK(mean <= 0.5);
    }
    GIANT_CHECK(!device->device_lost());
    GIANT_CHECK(device->validation_errors() == 0);
    device->destroy(target);
}

GIANT_TEST("render: d3d12 a shut room is dark inside by day, an open one lit") {
    rhi::DeviceDesc desc;
    desc.backend = rhi::Backend::d3d12;
    desc.software_adapter = true;
    desc.debug_layer = true;
    auto device = rhi::create_device(desc);
    if (device == nullptr) {
        return; // not on Windows
    }
    RendererDesc rd;
    rd.voxel_clipmap.levels = 6;
    rd.voxel_clipmap.bricks_per_axis = 16;
    rd.voxel_bricks = 4096;
    auto renderer = Renderer::create(*device, rd);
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

    // A room 3 x 3 m inside and 2.6 m tall, walls, floor and roof 0.25 m thick (a voxel near the
    // camera: the thin walls whose sunlit outer faces lit the inside of a shut box almost as daylight,
    // the indoor/outdoor probe on the owner's machine, 2026-12-24), on white ground, the sun high
    // from -Z. The camera inside, looking at the far (-Z) wall's foot. Shut, then with no roof: that
    // wall's inner face and the floor before it then in the wall's shadow, lit by the sky alone.
    const DVec3 origin{25'000.0, 40.0, -18'000.0};
    const float t = 0.25f, half = 1.5f, tall = 2.6f;
    std::vector<Instance> instances;
    const auto cube = [&](double x, double y, double z, float sx, float sy, float sz) {
        Instance i;
        i.mesh = renderer->builtin(BuiltinMesh::cube);
        i.position = origin + DVec3{x, y, z};
        i.scale = {sx, sy, sz};
        i.material = 1;
        instances.push_back(i);
    };
    Instance ground;
    ground.mesh = renderer->builtin(BuiltinMesh::plane);
    ground.position = origin;
    ground.scale = {30.0f, 1.0f, 30.0f};
    ground.material = 0;
    instances.push_back(ground);
    const float outer = 2.0f * (half + t);
    cube(0.0, t / 2.0, 0.0, outer, t, outer);                                   // floor
    cube(-(half + t / 2.0), t + tall / 2.0, 0.0, t, tall, outer);                // walls
    cube(half + t / 2.0, t + tall / 2.0, 0.0, t, tall, outer);
    cube(0.0, t + tall / 2.0, -(half + t / 2.0), 2.0f * half, tall, t);
    cube(0.0, t + tall / 2.0, half + t / 2.0, 2.0f * half, tall, t);
    cube(0.0, t + tall + t / 2.0, 0.0, outer, t, outer);                         // roof
    std::vector<Material> materials(2);
    materials[0].base_color = {0.8f, 0.8f, 0.8f};
    materials[0].roughness = 0.9f;
    materials[1].base_color = {0.7f, 0.7f, 0.7f};
    materials[1].roughness = 0.9f;
    FrameInput frame = measured_frame();
    frame.settings.auto_exposure = false;
    frame.settings.bloom = false;
    frame.settings.antialiasing = false;
    frame.settings.voxel_ms_per_frame = 1000.0f;
    frame.settings.gi_bricks_per_frame = 4096;
    frame.settings.gi_ms_per_frame = 0.0f; // (every brick lit each frame: a software GPU is slow)
    frame.settings.gi = true;
    frame.settings.debug_view = DebugView::lighting; // (the light alone)
    frame.materials = materials;
    frame.lighting.sun_direction = normalize_or_zero(Vec3{0.3f, 0.85f, -0.4f});
    frame.lighting.sun_light = {3.0f, 3.0f, 3.0f};
    frame.lighting.sky_light = {0.4f, 0.45f, 0.55f};
    frame.lighting.ground_light = {0.3f, 0.3f, 0.3f};
    const auto draw = [&](const DVec3& eye, const EulerDegrees& look) {
        frame.instances = instances;
        frame.view.position = eye;
        frame.view.orientation = quat_from_euler(look);
        for (int i = 0; i < 16; ++i) {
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
    // The middle half of the picture's green, as a mean of its linear light (the walls' and
    // floor's light there: ratios of it are ratios of light, as stops are).
    const auto middle = [](const std::vector<u8>& p) {
        if (p.size() != k_w * k_h * 4) return -1.0;
        double sum = 0.0;
        int n = 0;
        for (u32 y = k_h / 4; y < 3 * k_h / 4; ++y) {
            for (u32 x = k_w / 4; x < 3 * k_w / 4; ++x) {
                const double c = p[(static_cast<usize>(y) * k_w + x) * 4 + 1] / 255.0;
                sum += c <= 0.04045 ? c / 12.92 : std::pow((c + 0.055) / 1.055, 2.4);
                ++n;
            }
        }
        return sum / n;
    };
    const DVec3 inside = origin + DVec3{0.6, t + 1.6, 0.9};
    const EulerDegrees at_wall{-20.0f, 15.0f, 0.0f};
    const double shut = middle(draw(inside, at_wall));
    // The far wall just under the roof (4 to 14 cm), looked at level: a row or two of the picture, its
    // middle half. The voxels there face between wall and roof and see the sky behind it: a bright line
    // along a room's edges (the owner's machine, 2026-12-24).
    const std::vector<u8> level_view = draw(inside, EulerDegrees{});
    const auto rows = [&](double from, double to) { // (metres down from the roof)
        const double away = inside.z - origin.z + half;
        const auto row = [&](double down) {
            const double up = (origin.y + t + tall - down - inside.y) / away / std::tan(k_pi / 6.0); // (60 degrees tall)
            return static_cast<u32>(std::clamp(0.5 * (1.0 - up) * k_h, 0.0, k_h - 1.0));
        };
        double sum = 0.0;
        int n = 0;
        for (u32 y = row(from); level_view.size() == k_w * k_h * 4 && y <= row(to); ++y) {
            for (u32 x = k_w / 4; x < 3 * k_w / 4; ++x) {
                const double c = level_view[(static_cast<usize>(y) * k_w + x) * 4 + 1] / 255.0;
                sum += c <= 0.04045 ? c / 12.92 : std::pow((c + 0.055) / 1.055, 2.4);
                ++n;
            }
        }
        return n > 0 ? sum / n : -1.0;
    };
    const double edge = rows(0.04, 0.14);
    const double below = rows(0.6, 1.0);
    // The same room seen from outside, on the ground before its sunlit (-Z) wall, the middle half of
    // the view on the wall: daylight.
    const double outside = middle(draw(origin + DVec3{0.0, 1.6, -4.5}, EulerDegrees{5.0f, 180.0f, 0.0f}));
    // The wall behind the camera gone (a hole blown in it): its light reaches the far wall.
    const Instance behind = instances[5];
    instances.erase(instances.begin() + 5);
    const double hole = middle(draw(inside, at_wall));
    instances.insert(instances.begin() + 5, behind);
    // Thick fog outside: none of it in the shut room (its glow filled one, lit by the sky outside, on
    // the owner's machine, 2026-12-25), and as it was in the open and under a roof on two posts of wall.
    frame.settings.debug_view = DebugView::lit;
    frame.settings.clouds = false;
    frame.sky.on = true;
    const auto fogged = [&](const DVec3& eye, const EulerDegrees& look, bool sheltered) {
        frame.sky.fog_density = 0.1f;
        frame.settings.weather_cover = sheltered;
        return middle(draw(eye, look));
    };
    frame.sky.fog_density = 0.0f;
    const double no_fog = middle(draw(inside, at_wall));
    const double fog_in = fogged(inside, at_wall, true);
    const double fog_in_was = fogged(inside, at_wall, false);
    frame.settings.shadows = false; // (the room is told by its voxels, not by its shadow)
    const double unshadowed_no_fog = [&] { frame.sky.fog_density = 0.0f; return middle(draw(inside, at_wall)); }();
    const double unshadowed = fogged(inside, at_wall, true);
    frame.settings.shadows = true;
    const DVec3 on_ground = origin + DVec3{8.0, 1.6, 8.0};
    const double fog_out = fogged(on_ground, EulerDegrees{}, true);
    const double fog_out_was = fogged(on_ground, EulerDegrees{}, false);
    const std::vector<Instance> room = instances;
    instances.erase(instances.begin() + 4, instances.begin() + 6); // (the walls across Z gone: a roofed passage)
    const double fog_porch = fogged(inside, EulerDegrees{}, true);
    const double fog_porch_was = fogged(inside, EulerDegrees{}, false);
    instances = room;
    std::printf("fog: the shut room %.4f (without fog %.4f, let in %.4f), the open ground %.4f (%.4f), a roofed passage %.4f (%.4f)\n",
                fog_in, no_fog, fog_in_was, fog_out, fog_out_was, fog_porch, fog_porch_was);
    GIANT_CHECK(fog_in >= 0.0 && no_fog >= 0.0 && fog_out > 0.02 && fog_porch > 0.02);
    std::printf("without shadows: the shut room %.4f (without fog %.4f)\n", unshadowed, unshadowed_no_fog);
    GIANT_CHECK(std::abs(unshadowed - unshadowed_no_fog) < 0.15 * unshadowed_no_fog + 0.002);
    // (Let in, two stops more than the room has: 0.0026 over 0.0006 here, 2.3 stops on an RTX 5090. Else nothing is tested.)
    GIANT_CHECK(fog_in_was > 2.5 * no_fog);
    GIANT_CHECK(std::abs(fog_in - no_fog) < 0.25 * (fog_in_was - no_fog));
    GIANT_CHECK(std::abs(fog_out - fog_out_was) < 0.02 * fog_out_was);
    GIANT_CHECK(fog_porch > 0.75 * fog_porch_was);
    frame.sky = {};
    frame.settings.weather_cover = true;
    frame.settings.debug_view = DebugView::lighting;
    // A window in the far wall, 1 m wide and 1.2 m tall, the wall beside it looked at level: its last voxel
    // faces half into the opening and sees the day. A pale rim a voxel wide was round each window of a dim
    // room (the owner's machine, 2026-12-31). The room and the eye stand off the voxels' grid by 0.1 and 0.2 m: with
    // the wall's face on it that voxel lies before the wall and looks past the opening, and there is no rim to find.
    const float side = half - 0.5f, sill = 0.9f, head = tall - sill - 1.2f;
    const double wall_z = -(half + t / 2.0);
    instances.erase(instances.begin() + 4);
    cube(-(0.5 + side / 2.0), t + tall / 2.0, wall_z, side, tall, t);
    cube(0.5 + side / 2.0, t + tall / 2.0, wall_z, side, tall, t);
    cube(0.0, t + sill / 2.0, wall_z, 1.0f, sill, t);
    cube(0.0, t + tall - head / 2.0, wall_z, 1.0f, head, t);
    const DVec3 off_grid{0.1, 0.0, 0.2};
    for (usize i = 1; i < instances.size(); ++i) {
        instances[i].position = instances[i].position + off_grid;
    }
    const std::vector<u8> window_view = draw(inside + off_grid, EulerDegrees{});
    instances = room;
    // (The wall from `from` to `to` metres off the opening, on its near side and its far one, level with its middle.)
    const auto beside_window = [&](double from, double to) {
        const double away = inside.z - origin.z + half;
        double sum = 0.0;
        int n = 0;
        for (u32 y = 0; window_view.size() == k_w * k_h * 4 && y < k_h; ++y) {
            for (u32 x = 0; x < k_w; ++x) {
                const double tall_half = away * std::tan(k_pi / 6.0);
                const double at_x = inside.x - origin.x + ((x + 0.5) / k_w * 2.0 - 1.0) * tall_half * k_w / k_h;
                const double at_y = inside.y - origin.y - t + (1.0 - (y + 0.5) / k_h * 2.0) * tall_half;
                const double off = std::abs(at_x) - 0.5;
                if (off < from || off > to || at_y < 1.1 || at_y > 1.9) continue;
                const double c = window_view[(static_cast<usize>(y) * k_w + x) * 4 + 1] / 255.0;
                sum += c <= 0.04045 ? c / 12.92 : std::pow((c + 0.055) / 1.055, 2.4);
                ++n;
            }
        }
        return n > 0 ? sum / n : -1.0;
    };
    const double rim = beside_window(0.02, 0.10);
    const double wall_off = beside_window(0.35, 0.65);
    std::printf("the wall beside a window %.4f, half a metre off %.4f\n", rim, wall_off);
    GIANT_CHECK(rim >= 0.0 && wall_off > 0.0);
    GIANT_CHECK(rim < wall_off * 2.0 + 0.005);
    instances.pop_back(); // no roof
    const double open = middle(draw(inside, at_wall));
    std::printf("shut room's far wall under the roof %.4f, lower down %.4f\n", edge, below);
    std::printf("shut room inside %.4f, a wall gone %.4f, open to the sky %.4f, its sunlit wall outside %.4f "
                "(lighting view, green, linear)\n",
                shut, hole, open, outside);
    GIANT_CHECK(shut >= 0.0 && hole >= 0.0 && open >= 0.0 && outside >= 0.0);
    GIANT_CHECK(shut * 1.5 < hole);
    GIANT_CHECK(hole > 0.003); // (not a step of the picture's 8 bits over black)
    GIANT_CHECK(edge >= 0.0 && below >= 0.0);
    GIANT_CHECK(edge < below * 2.0 + 0.01); // (the sky behind the roof is some 0.1 and more)
    GIANT_CHECK(outside > 0.12);
    // Shut: little light (none can get in; what shows is the little that gets past the cones'
    // walls): 3 stops or more under the sunlit wall (4 on the Windows
    // software GPU, 2026-12-24; before the facing rule about 2). Open to the sky, in shade: the sky
    // lights it, half again as much at least (1.9 times there).
    GIANT_CHECK(shut * 8.0 < outside);
    GIANT_CHECK(shut * 1.5 < open);

    // A tunnel 5 m high and 6.4 m wide, 15 m under the ground, no lamp in it, its far part in voxels as
    // coarse as its walls are thick: their cones start in the void round it. The land's heights given,
    // no sky's light is there; without, the open sky's was (the owner's machine, 2026-12-25).
    struct Level final : GroundHeights {
        double y = 0.0;
        double drop_from = -1.0e30; // z before which the land lies 20 m lower
        At height(double, double z, double& h) const override {
            h = z < drop_from ? y - 20.0 : y;
            return At::land;
        }
        u64 version() const override { return drop_from > -1.0e29 ? 2 : 1; }
    } level;
    level.y = origin.y;
    instances.resize(1);
    instances[0].scale = {300.0f, 1.0f, 300.0f};
    const float half_long = 70.0f;
    const double floor_at = -15.0;
    cube(0.0, floor_at - 0.5, 0.0, 8.2f, 1.0f, 2.0f * half_long);
    cube(-3.5, floor_at + 2.5, 0.0, 0.6f, 5.0f, 2.0f * half_long);
    cube(3.5, floor_at + 2.5, 0.0, 0.6f, 5.0f, 2.0f * half_long);
    cube(0.0, floor_at + 5.3, 0.0, 8.2f, 0.6f, 2.0f * half_long);
    cube(0.0, floor_at + 2.5, -half_long, 8.2f, 6.2f, 0.6f);
    cube(0.0, floor_at + 2.5, half_long, 8.2f, 6.2f, 0.6f);
    const DVec3 below_ground = origin + DVec3{0.0, floor_at + 1.7, 60.0};
    frame.settings.air_light = false;
    frame.lighting.exposure = 16.0f; // (the picture's 8 bits hold a 16th of the light)
    const double void_sky = middle(draw(below_ground, EulerDegrees{})) / 16.0;
    frame.ground = &level;
    const double dark = middle(draw(below_ground, EulerDegrees{})) / 16.0;
    frame.lighting.exposure = 1.0f;
    const double land = middle(draw(origin + DVec3{0.0, 1.6, 60.0}, EulerDegrees{-60.0f, 0.0f, 0.0f}));
    // Its far end open in a hillside, the land beyond 20 m lower: daylight comes in level through the mouth.
    instances.erase(instances.end() - 2);
    level.drop_from = origin.z - half_long - 2.0;
    frame.lighting.exposure = 16.0f;
    const double mouth = middle(draw(origin + DVec3{0.0, floor_at + 1.7, -half_long + 6.0}, EulerDegrees{-60.0f, 180.0f, 0.0f})) / 16.0;
    std::printf("the floor in its mouth in a hillside %.5f\n", mouth);
    GIANT_CHECK(mouth > dark * 4.0 + 0.002);
    std::printf("tunnel 15 m under the ground %.5f, the land not given %.5f, the ground over it %.4f\n", dark, void_sky, land);
    GIANT_CHECK(dark >= 0.0 && land > 0.12); // (the open land as light as ever)
    GIANT_CHECK(dark * 100.0 < land);
    GIANT_CHECK(dark <= void_sky + 1e-4);
    GIANT_CHECK(!device->device_lost());
    GIANT_CHECK(device->validation_errors() == 0);
    device->destroy(target);
}

GIANT_TEST("render: d3d12 light that falls at once leaves no bright grid of old light along the bricks' edges") {
    rhi::DeviceDesc desc;
    desc.backend = rhi::Backend::d3d12;
    desc.software_adapter = true;
    desc.debug_layer = true;
    auto device = rhi::create_device(desc);
    if (device == nullptr) {
        return; // not on Windows
    }
    RendererDesc rd;
    rd.voxel_clipmap.levels = 6;
    rd.voxel_clipmap.bricks_per_axis = 16;
    rd.voxel_bricks = 4096;
    auto renderer = Renderer::create(*device, rd);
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

    // Open ground from 6 m above, several bricks across, under a bare sky that falls to a fortieth from one frame
    // to the next. A brick's faces by its edge are averaged with what the next brick alone made of its
    // light the round before (voxel_light.slang, surface_average), twice over and held to 1.5 times their own: at a
    // corner, where that is 45 of the tent's 81, at most 1.6 times the new light. One round on it is new there
    // too, and all of the old is gone; given the next brick's light as shown, it went to and fro for rounds.
    const DVec3 origin{30'000.0, 60.0, 50'000.0};
    std::vector<Instance> instances(1);
    instances[0].mesh = renderer->builtin(BuiltinMesh::plane);
    instances[0].position = origin;
    instances[0].scale = {30.0f, 1.0f, 30.0f};
    instances[0].material = 0;
    std::vector<Material> materials(1);
    materials[0].base_color = {0.5f, 0.5f, 0.5f};
    materials[0].roughness = 0.9f;
    FrameInput frame = measured_frame();
    frame.settings.auto_exposure = false;
    frame.settings.bloom = false;
    frame.settings.antialiasing = false;
    frame.settings.ambient_occlusion = false; // (the voxels' light alone)
    frame.settings.contact_shadows = false;
    frame.settings.voxel_ms_per_frame = 1000.0f;
    frame.settings.gi = true;
    frame.settings.gi_bricks_per_frame = 4096;
    frame.settings.gi_ms_per_frame = 0.0f; // (every brick lit each frame)
    frame.settings.tone_mapper = ToneMapper::linear; // (ratios of the picture are ratios of light)
    frame.settings.debug_view = DebugView::lighting;
    frame.view.position = origin + DVec3{0.0, 6.0, 0.0};
    frame.view.orientation = quat_from_axis_angle({1.0f, 0.0f, 0.0f}, -k_pi * 0.5f);
    frame.instances = instances;
    frame.materials = materials;
    frame.lighting.sun_light = {0.0f, 0.0f, 0.0f};
    const auto sky = [&](float light) {
        frame.lighting.sky_light = {light, light, light};
        frame.lighting.ground_light = {light, light, light};
    };
    // The picture's green as linear light, least first.
    const auto draw = [&](int frames) {
        for (int i = 0; i < frames; ++i) {
            rhi::CommandList* cmd = device->begin_frame(nullptr);
            GIANT_CHECK(cmd != nullptr);
            if (cmd != nullptr) {
                renderer->render(*cmd, target, frame);
                device->end_frame();
            }
        }
        device->wait_idle();
        std::vector<double> light;
        const std::vector<u8> p = device->read_texture(target);
        for (usize i = 1; p.size() == k_w * k_h * 4 && i < p.size(); i += 4) {
            const double c = p[i] / 255.0;
            light.push_back(c <= 0.04045 ? c / 12.92 : std::pow((c + 0.055) / 1.055, 2.4));
        }
        std::sort(light.begin(), light.end());
        return light;
    };
    sky(4.0f);
    const std::vector<double> bright = draw(16);
    sky(0.1f);
    const std::vector<double> first = draw(1); // (each brick lit once since)
    const std::vector<double> second = draw(1);
    const std::vector<double> settled = draw(16);
    GIANT_CHECK(bright.size() == k_w * k_h && first.size() == bright.size() && settled.size() == bright.size() &&
                second.size() == bright.size());
    if (second.size() == k_w * k_h && first.size() == k_w * k_h && settled.size() == first.size() && bright.size() == first.size()) {
        const usize middle = first.size() / 2;
        std::printf("light falls: before %.3f, a frame after %.3f to %.3f (middle %.3f), two %.3f to %.3f, settled %.3f to %.3f\n",
                    bright[middle], first.front(), first.back(), first[middle], second.front(), second.back(),
                    settled.front(), settled.back());
        GIANT_CHECK(settled[middle] > 0.02 && settled[middle] < 0.5 * bright[middle]); // (the light did fall)
        GIANT_CHECK(first.back() < 2.0 * settled[middle]);
        GIANT_CHECK(second.back() < 1.15 * settled.back()); // (no old light left)
    }
    GIANT_CHECK(!device->device_lost());
    GIANT_CHECK(device->validation_errors() == 0);
    device->destroy(target);
}

GIANT_TEST("render: d3d12 bounce light on shaded ground changes smoothly, not in voxel-wide steps") {
    rhi::DeviceDesc desc;
    desc.backend = rhi::Backend::d3d12;
    desc.software_adapter = true;
    desc.debug_layer = true;
    auto device = rhi::create_device(desc);
    if (device == nullptr) {
        return; // not on Windows
    }
    RendererDesc rd;
    rd.voxel_clipmap.levels = 6;
    rd.voxel_clipmap.bricks_per_axis = 16;
    rd.voxel_bricks = 4096;
    auto renderer = Renderer::create(*device, rd);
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

    // A street: grey ground between two long white walls (their inner
    // faces at x = -3.1 and x = 3.3), the sun low from -X. The 4 m wall on
    // that side shades the ground out to x = 2.2; the 6 m wall across is
    // lit and bounces the sun back onto the shaded ground. Each ground
    // voxel gathers that light with cones whose samples, a few steps out,
    // are in coarser voxels: taking the nearest one alone gave neighbours
    // whose samples fell in different coarse voxels very different light (a
    // third more or less from one 0.25 m voxel to the next), which showed
    // as squares on a shaded road.
    const DVec3 origin{-40'000.0, 120.0, 70'000.0};
    std::vector<Instance> instances(3);
    instances[0].mesh = renderer->builtin(BuiltinMesh::plane);
    instances[0].position = origin;
    instances[0].scale = {12.0f, 1.0f, 12.0f};
    instances[0].material = 0;
    instances[1].mesh = renderer->builtin(BuiltinMesh::cube);
    instances[1].position = origin + DVec3{-3.3, 2.0, 0.0};
    instances[1].scale = {0.4f, 4.0f, 11.0f};
    instances[1].material = 1;
    instances[2].mesh = renderer->builtin(BuiltinMesh::cube);
    instances[2].position = origin + DVec3{3.5, 3.0, 0.0};
    instances[2].scale = {0.4f, 6.0f, 11.0f};
    instances[2].material = 1;
    std::vector<Material> materials(2);
    materials[0].base_color = {0.8f, 0.8f, 0.8f};
    materials[0].roughness = 0.9f;
    materials[1].base_color = {0.9f, 0.9f, 0.9f};
    materials[1].roughness = 0.9f;
    FrameInput frame = measured_frame();
    frame.settings.auto_exposure = false;
    frame.settings.bloom = false;
    frame.settings.ambient_occlusion = false; // (the voxels' light alone)
    frame.settings.contact_shadows = false;
    frame.view.position = origin + DVec3{0.0, 6.0, 0.0};
    frame.view.orientation = quat_from_axis_angle({1.0f, 0.0f, 0.0f}, -k_pi * 0.5f);
    frame.instances = instances;
    frame.materials = materials;
    frame.lighting.sun_direction = normalize_or_zero(Vec3{-0.8f, 0.6f, 0.0f});
    frame.lighting.sun_light = {6.0f, 6.0f, 6.0f};
    frame.lighting.sky_light = {0.3f, 0.3f, 0.3f};
    frame.lighting.ground_light = {0.3f, 0.3f, 0.3f};
    frame.settings.antialiasing = false;
    frame.settings.voxel_ms_per_frame = 1000.0f;
    frame.settings.gi = true;
    frame.settings.gi_bricks_per_frame = 4096;
    frame.settings.gi_ms_per_frame = 0.0f; // (every brick lit each frame: a software GPU is slow)
    // The light across the shaded street (about 0.108 m a pixel on the
    // ground, the centre x = 0: from x = -2 to x = 1.7, clear of the walls'
    // feet and of the shadow's edge): the darkest and brightest pixel, and
    // the largest difference between pixels three (a voxel and a bit) apart.
    // the largest change of slope from one pixel to the next: a step
    // between flat stretches (the light of one voxel, then another's) shows
    // as a sharp change of slope, a smooth gradient as none.
    struct Street {
        int least = 255;
        int most = 0;
        int kink = 0;
        bool read = false;
    };
    const auto street = [&](bool smooth, int frames) {
        frame.settings.gi_smooth_cones = smooth;
        // (Rounds enough for the light to settle: each lights every brick again.)
        for (int i = 0; i < frames; ++i) {
            rhi::CommandList* cmd = device->begin_frame(nullptr);
            GIANT_CHECK(cmd != nullptr);
            if (cmd != nullptr) {
                renderer->render(*cmd, target, frame);
                device->end_frame();
            }
        }
        device->wait_idle();
        const auto lit = device->read_texture(target);
        const RenderStats st = renderer->last_stats();
        GIANT_CHECK(st.gi && st.gi_lit > 0 && st.gi_waiting == 0 && st.voxel_pending == 0);
        Street found;
        GIANT_CHECK(lit.size() == k_w * k_h * 4);
        if (lit.size() != k_w * k_h * 4) {
            return found;
        }
        found.read = true;
        const u32 first = k_w / 2 - 18;
        const u32 last = k_w / 2 + 16;
        for (const u32 y : {k_h / 2 - 9, k_h / 2, k_h / 2 + 7}) {
            std::printf("street (%s, %d frames), row %u:", smooth ? "smooth" : "nearest", frames, y);
            const auto at = [&](u32 x) { return int{lit[(static_cast<usize>(y) * k_w + x) * 4 + 1]}; };
            for (u32 x = first; x <= last; ++x) {
                std::printf(" %d", at(x));
                found.least = std::min(found.least, at(x));
                found.most = std::max(found.most, at(x));
                if (x + 2 <= last) {
                    found.kink = std::max(found.kink, std::abs(at(x + 2) - 2 * at(x + 1) + at(x)));
                }
            }
            std::printf("\n");
        }
        std::printf("street (%s): levels %d to %d, the largest change of slope %d\n", smooth ? "smooth" : "nearest",
                    found.least, found.most, found.kink);
        return found;
    };
    // Smooth: no steps. The nearest voxel alone (gi_smooth_cones off) is only printed: its steps (a
    // change of slope of 13 on the Windows software GPU, against 4) are averaged over the surface since.
    const Street nearest = street(false, 16);
    const Street smooth = street(true, 16);
    if (nearest.read && smooth.read) {
        GIANT_CHECK(nearest.least >= 24 && nearest.most <= 250); // lit, and not burnt out
        GIANT_CHECK(smooth.least >= 24 && smooth.most <= 250);
        GIANT_CHECK(smooth.kink <= 6);
    }
    GIANT_CHECK(!device->device_lost());
    GIANT_CHECK(device->validation_errors() == 0);
    device->destroy(target);
}

GIANT_TEST("render: d3d12 a small thing left to the far field shades the ground drawn there; strength 0, not") {
    rhi::DeviceDesc desc;
    desc.backend = rhi::Backend::d3d12;
    desc.software_adapter = true;
    desc.debug_layer = true;
    auto device = rhi::create_device(desc);
    if (device == nullptr) {
        return; // not on Windows
    }
    RendererDesc rd;
    rd.voxel_clipmap.levels = 6;
    rd.voxel_clipmap.bricks_per_axis = 16;
    rd.voxel_bricks = 4096;
    auto renderer = Renderer::create(*device, rd);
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

    // A wide floor (always a mesh, as a terrain tile is) and a 4 m block on it 40 m ahead, the
    // far field beginning 20 m out and taking things up to 5 m in radius: the block is left to
    // the voxel world, in no shadow page. The camera 15 m up looks down at it through a narrow
    // view (a quarter of a metre a pixel there); the sun, from the right and 45 degrees up,
    // throws the block's shadow 4 m to the left of it.
    const DVec3 origin{25'000.0, 40.0, -60'000.0};
    std::vector<Instance> instances(2);
    instances[0].mesh = renderer->builtin(BuiltinMesh::plane);
    instances[0].position = origin;
    instances[0].scale = {400.0f, 1.0f, 400.0f};
    instances[0].material = 0;
    instances[0].always_mesh = true;
    instances[1].mesh = renderer->builtin(BuiltinMesh::cube);
    instances[1].position = origin + DVec3{0.0, 2.0, -40.0};
    instances[1].scale = {4.0f, 4.0f, 4.0f};
    instances[1].material = 1;
    std::vector<Material> materials(2);
    materials[0].base_color = {0.6f, 0.6f, 0.6f};
    materials[0].roughness = 0.9f;
    materials[1].base_color = {0.05f, 0.5f, 0.05f};
    materials[1].roughness = 0.9f;
    FrameInput frame = measured_frame();
    frame.settings.auto_exposure = false;
    frame.settings.bloom = false;
    frame.settings.antialiasing = false;
    frame.settings.multisampling = false;
    frame.settings.reflections = false;
    frame.settings.voxel_ms_per_frame = 1000.0f;
    frame.settings.gi_bricks_per_frame = 4096;
    frame.settings.far_field_distance = 20.0f;
    frame.settings.far_field_max_radius = 5.0f;
    frame.view.position = origin + DVec3{0.0, 15.0, 0.0};
    frame.view.orientation = quat_from_axis_angle({1.0f, 0.0f, 0.0f}, -std::atan2(15.0f, 40.0f));
    frame.view.vertical_fov_degrees = 20.0f;
    frame.instances = instances;
    frame.materials = materials;
    frame.lighting.sun_direction = normalize_or_zero(Vec3{1.0f, 1.0f, 0.0f});
    frame.lighting.sun_light = {3.0f, 3.0f, 3.0f};
    frame.lighting.sky_light = {0.4f, 0.4f, 0.4f};
    frame.lighting.ground_light = {0.4f, 0.4f, 0.4f};
    const auto draw = [&](int frames) {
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
    // Until the voxel world holds the block and it is left to it (the sun's shadows off till
    // then, so no page holds the block's mesh).
    frame.settings.shadows = false;
    for (int i = 0; i < 40 && renderer->last_stats().far_culled == 0; ++i) draw(2);
    GIANT_CHECK(renderer->last_stats().far_field && renderer->last_stats().far_culled == 1);
    frame.settings.shadows = true;
    frame.settings.far_field_shadows = 0.0f;
    const auto off = draw(12);
    frame.settings.far_field_shadows = 0.7f;
    const auto on = draw(12);
    GIANT_CHECK(renderer->last_stats().far_culled == 1 && renderer->last_stats().shadows);
    const usize size = usize{k_w} * k_h * 4;
    GIANT_CHECK(off.size() == size && on.size() == size);
    if (off.size() == size && on.size() == size) {
        // Darker pixels: some, none far to the right of the block (the shadow lies to its
        // left); no pixel is brighter.
        u32 darker = 0, right = 0, brighter = 0;
        u32 x0 = k_w, x1 = 0, y0 = k_h, y1 = 0;
        for (u32 y = 0; y < k_h; ++y) {
            for (u32 x = 0; x < k_w; ++x) {
                const usize at = (usize{y} * k_w + x) * 4;
                const int was = int{off[at]} + int{off[at + 1]} + int{off[at + 2]};
                const int now = int{on[at]} + int{on[at + 1]} + int{on[at + 2]};
                if (now > was + 6) ++brighter;
                if (now < was - 30) {
                    ++darker;
                    right += x > k_w / 2 + 18 ? 1u : 0u; // (the block's own voxels reach a voxel past its side)
                    x0 = std::min(x0, x);
                    x1 = std::max(x1, x);
                    y0 = std::min(y0, y);
                    y1 = std::max(y1, y);
                }
            }
        }
        std::printf("far shadow: %u darker pixels (%u far right of the block), columns %u to %u, rows %u to %u, %u brighter\n",
                    darker, right, x0, x1, y0, y1, brighter);
        GIANT_CHECK(darker >= 12 && darker < k_w * k_h / 4);
        GIANT_CHECK(right == 0 && brighter == 0);
        GIANT_CHECK(x0 >= 8); // (4 m of shadow and a voxel: 20 pixels or so from the block's side, not to the edge)
    }
    GIANT_CHECK(!device->device_lost());
    GIANT_CHECK(device->validation_errors() == 0);
    device->destroy(target);
}

GIANT_TEST("render: d3d12 a far wood's outline against the sky is a row of crowns, not a flat box top") {
    rhi::DeviceDesc desc;
    desc.backend = rhi::Backend::d3d12;
    desc.software_adapter = true;
    desc.debug_layer = true;
    auto device = rhi::create_device(desc);
    if (device == nullptr) {
        return; // not on Windows
    }
    RendererDesc rd;
    rd.voxel_clipmap.levels = 6;
    rd.voxel_clipmap.voxel_size = 0.5f; // (level 3: 4 m voxels, reaching 256 m each way)
    rd.voxel_clipmap.bricks_per_axis = 16;
    rd.voxel_bricks = 4096;
    auto renderer = Renderer::create(*device, rd);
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

    // A strip of far wood 6 m high, 8 m deep and 64 m wide, 152 m ahead (in level 3's 4 m voxels:
    // a whole voxel under one its top cuts at half height; crowns carved 4 m down, into both). The
    // camera, 3 m up, looks straight at it through a narrow view (a third of a metre a pixel
    // there): the wood's top is some 9 pixels above the middle row, sky over it, and the outline
    // (the highest crown along each column's ray across the strip) some 4 rows deep. With a flat
    // slab every column's top is the same row.
    FarTile strip;
    strip.key = {0, -3}; // (z from -192 to -128; row 4 is z -160 to -152)
    for (u32 i = 0; i < k_far_tile_columns; ++i) {
        FarTileColumn& c = strip.columns[4 * k_far_tile_columns + i];
        c.ground = 0.0f;
        c.height = 6.0f;
        c.color = {0.1f, 0.5f, 0.1f};
        c.cover = 1.0f;
    }
    GIANT_CHECK(renderer->set_far_tiles({&strip, 1}, {}) == 0);
    FrameInput frame = measured_frame();
    frame.settings.auto_exposure = false;
    frame.settings.bloom = false;
    frame.settings.antialiasing = false;
    frame.settings.multisampling = false;
    frame.settings.reflections = false;
    frame.settings.voxel_ms_per_frame = 1000.0f;
    frame.settings.gi_bricks_per_frame = 4096;
    frame.settings.far_field_distance = 20.0f;
    frame.view.position = DVec3{32.0, 3.0, 0.0};
    frame.view.vertical_fov_degrees = 8.0f;
    frame.lighting.sun_direction = normalize_or_zero(Vec3{0.3f, 1.0f, 0.6f});
    frame.lighting.sun_light = {3.0f, 3.0f, 3.0f};
    frame.lighting.sky_light = {0.4f, 0.4f, 0.4f};
    frame.lighting.ground_light = {0.4f, 0.4f, 0.4f};
    const auto draw = [&](int frames) {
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
    draw(2);
    for (int i = 0; i < 40 && renderer->last_stats().voxel_pending > 0; ++i) draw(2);
    GIANT_CHECK(renderer->last_stats().voxel_pending == 0);
    const auto image = draw(4);
    const usize size = usize{k_w} * k_h * 4;
    GIANT_CHECK(image.size() == size);
    // Each column's top wood row: the first, from the top, unlike the sky in the top row.
    std::set<u32> tops;
    u32 highest = k_h, lowest = 0, bare = 0;
    for (u32 x = 0; x < k_w && image.size() == size; ++x) {
        const usize sky = usize{x} * 4;
        u32 top = k_h;
        for (u32 y = 1; y < k_h && top == k_h; ++y) {
            const usize at = (usize{y} * k_w + x) * 4;
            int off = 0;
            for (usize ch = 0; ch < 3; ++ch) off += std::abs(int{image[at + ch]} - int{image[sky + ch]});
            if (off > 60) top = y;
        }
        if (top == k_h || top >= k_h / 2) {
            ++bare; // (no wood above the middle row: the crowns don't all but vanish)
            continue;
        }
        tops.insert(top);
        highest = std::min(highest, top);
        lowest = std::max(lowest, top);
    }
    std::printf("far wood outline: top rows %u to %u, %zu different, %u columns bare\n", highest, lowest,
                tops.size(), bare);
    GIANT_CHECK(bare == 0);
    GIANT_CHECK(highest + 3 <= lowest && tops.size() >= 3); // (a flat slab: one row)
    GIANT_CHECK(highest >= 16); // (no crown above the slab's 6 m: 9 pixels over the middle row)
    // The crowns are lit all over: between them, at their feet and on a voxel's face cutting one
    // they are darker, never next to black (as a slope turned from the sun would leave them: dark
    // rims and boxes over a far wood). Of the wood's pixels down to the middle row, next to none
    // are under a quarter of their median.
    std::vector<int> wood_sums;
    for (u32 x = 0; x < k_w && image.size() == size; ++x) {
        const usize sky = usize{x} * 4;
        bool in_wood = false;
        for (u32 y = 1; y < k_h / 2; ++y) {
            const usize at = (usize{y} * k_w + x) * 4;
            int off = 0;
            for (usize ch = 0; ch < 3; ++ch) off += std::abs(int{image[at + ch]} - int{image[sky + ch]});
            in_wood = in_wood || off > 60;
            if (in_wood) wood_sums.push_back(int{image[at]} + int{image[at + 1]} + int{image[at + 2]});
        }
    }
    GIANT_CHECK(wood_sums.size() > 100);
    if (wood_sums.size() > 100) {
        std::vector<int> sorted = wood_sums;
        std::sort(sorted.begin(), sorted.end());
        const int middle = sorted[sorted.size() / 2];
        const auto dark = std::count_if(wood_sums.begin(), wood_sums.end(), [&](int v) { return v * 4 < middle; });
        std::printf("far wood crowns: median %d, darkest %d, %td of %zu under a quarter of the median\n", middle,
                    sorted.front(), dark, wood_sums.size());
        GIANT_CHECK(static_cast<usize>(dark) * 20 < wood_sums.size());
    }
    GIANT_CHECK(!device->device_lost());
    GIANT_CHECK(device->validation_errors() == 0);
    device->destroy(target);
}

GIANT_TEST("render: d3d12 a far wood, met from above, through its side or from inside, is never lit by its voxels' light") {
    rhi::DeviceDesc desc;
    desc.backend = rhi::Backend::d3d12;
    desc.software_adapter = true;
    desc.debug_layer = true;
    auto device = rhi::create_device(desc);
    if (device == nullptr) {
        return; // not on Windows
    }
    RendererDesc rd;
    rd.voxel_clipmap.levels = 6;
    rd.voxel_clipmap.voxel_size = 0.5f;
    rd.voxel_clipmap.bricks_per_axis = 16;
    rd.voxel_bricks = 4096;
    auto renderer = Renderer::create(*device, rd);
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

    // A far wood 6 m high over a whole tile (z from -64 to 0; level 0's half-metre voxels: the top
    // one from 5.5 m, lit by the sky, the one under it nearly so, those deeper in the dark), the
    // far field beginning 12 m out. The camera, 7 m up, looks down so its middle ray is at 5.5 m
    // where it meets the wood: from z 4, where the far field begins, inside it (between the last
    // trees drawn); from z 20, at its side (where the trees drawn end, 20 m out). The rows just
    // over the middle meet the top voxel, those near the bottom (under 5 m) the ones in the dark.
    // Each is lit the same with the voxels' light (GI) on and off: the voxel met gives it none (else
    // the top voxels' light and the dark under them make a checker of cubes).
    FarTile wood;
    wood.key = {0, -1};
    for (FarTileColumn& c : wood.columns) {
        c.ground = 0.0f;
        c.height = 6.0f;
        c.color = {0.1f, 0.5f, 0.1f};
        c.cover = 1.0f;
    }
    GIANT_CHECK(renderer->set_far_tiles({&wood, 1}, {}) == 0);
    FrameInput frame = measured_frame();
    frame.settings.auto_exposure = false;
    frame.settings.bloom = false;
    frame.settings.antialiasing = false;
    frame.settings.multisampling = false;
    frame.settings.reflections = false;
    frame.settings.voxel_ms_per_frame = 1000.0f;
    frame.settings.gi_bricks_per_frame = 4096;
    frame.settings.gi_ms_per_frame = 0.0f; // (every brick lit each frame: a software GPU is slow)
    frame.settings.far_field_distance = 12.0f;
    frame.view.vertical_fov_degrees = 8.0f; // (some 2.6 cm a row 12 m out, 4.4 cm 20 m out)
    frame.lighting.sun_direction = normalize_or_zero(Vec3{0.3f, 1.0f, 0.6f});
    frame.lighting.sun_light = {3.0f, 3.0f, 3.0f};
    frame.lighting.sky_light = {0.4f, 0.4f, 0.4f};
    frame.lighting.ground_light = {0.4f, 0.4f, 0.4f};
    const auto draw = [&](int frames) {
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
    const usize size = usize{k_w} * k_h * 4;
    // The middle of a band of rows (the median over its middle columns: a few rays in the top voxel
    // pass between its crowns and meet one further on, lit as usual).
    const auto median = [&](const std::vector<u8>& image, u32 y0, u32 y1) {
        std::vector<int> sums;
        for (u32 y = y0; y < y1 && image.size() == size; ++y) {
            for (u32 x = 24; x < k_w - 24; ++x) {
                const usize at = (usize{y} * k_w + x) * 4;
                sums.push_back(int{image[at]} + int{image[at + 1]} + int{image[at + 2]});
            }
        }
        if (sums.empty()) {
            return -1;
        }
        std::nth_element(sums.begin(), sums.begin() + static_cast<std::ptrdiff_t>(sums.size() / 2), sums.end());
        return sums[sums.size() / 2];
    };
    for (const double from : {4.0, 20.0}) {
        const float reach = from < 10.0 ? 12.0f : 20.0f; // (where the far field begins; the side)
        frame.view.position = DVec3{32.0, 7.0, from};
        frame.view.orientation = quat_from_axis_angle({1.0f, 0.0f, 0.0f}, -std::asin(1.5f / reach));
        frame.settings.gi = true;
        draw(2);
        for (int i = 0; i < 40 && renderer->last_stats().voxel_pending > 0; ++i) draw(2);
        GIANT_CHECK(renderer->last_stats().voxel_pending == 0);
        const auto lit = draw(8);
        frame.settings.gi = false;
        const auto unlit = draw(4);
        GIANT_CHECK(lit.size() == size && unlit.size() == size);
        const int top_lit = median(lit, 29, 32), top_unlit = median(unlit, 29, 32);
        const int under_lit = median(lit, 52, 64), under_unlit = median(unlit, 52, 64);
        std::printf("far wood met from z %.0f: top voxel %d (GI off %d), deeper %d (GI off %d)\n", from, top_lit,
                    top_unlit, under_lit, under_unlit);
        GIANT_CHECK(top_lit > 0 && under_lit > 0);
        GIANT_CHECK(std::abs(top_lit - top_unlit) <= 6 && std::abs(under_lit - under_unlit) <= 6);
        // Its side is a wall of leaves (crowns standing out of it): the far_woods view tints it
        // orange (more red than green, some green). From inside (the far field beginning among
        // the trees) it is as under trees: yellow (more green than red).
        frame.settings.debug_view = DebugView::far_woods;
        const auto tinted = draw(4);
        frame.settings.debug_view = DebugView::lit;
        GIANT_CHECK(tinted.size() == size);
        int red = 0, green = 0;
        for (u32 y = 52; y < k_h && tinted.size() == size; ++y) {
            for (u32 x = 24; x < k_w - 24; ++x) {
                const usize at = (usize{y} * k_w + x) * 4;
                red += tinted[at];
                green += tinted[at + 1];
            }
        }
        std::printf("far wood under its top in the far_woods view, from z %.0f: red %d, green %d\n", from, red, green);
        GIANT_CHECK(from > 10.0 ? red > green && green > red / 4 : green > red);
    }
    // A post close by, before the wood (multisampled: at its edges the pixel's own surface or another of
    // its is the far field's, whose light comes from one march a pixel): nowhere lighter or darker than
    // the picture without multisampling is right around, so no hole and no ring along the post.
    // (With it a bar across where the far field begins, so drawn, and in the voxels too: they do not cover it.)
    std::vector<Instance> post(2);
    post[1].mesh = renderer->builtin(BuiltinMesh::cube);
    post[1].position = DVec3{32.6, 6.2, 7.7};
    post[1].rotation = quat_from_axis_angle({0.0f, 0.0f, 1.0f}, 0.4f);
    post[1].scale = {1.0f, 0.3f, 0.1f};
    post[0].mesh = renderer->builtin(BuiltinMesh::cube);
    post[0].position = DVec3{32.05, 6.4, 14.0};
    post[0].rotation = quat_from_axis_angle({0.0f, 0.0f, 1.0f}, 0.3f);
    post[0].scale = {0.2f, 0.9f, 0.2f};
    std::vector<Material> materials(1);
    materials[0].base_color = {0.7f, 0.1f, 0.1f};
    frame.instances = post;
    frame.materials = materials;
    draw(2);
    for (int i = 0; i < 40 && renderer->last_stats().voxel_pending > 0; ++i) draw(2);
    const auto single = draw(4);
    GIANT_CHECK(renderer->last_stats().far_culled == 0);
    frame.settings.multisampling = true;
    {
        const auto smooth = draw(4);
        GIANT_CHECK(single.size() == size && smooth.size() == size);
        int mixed = 0, worst = 0;
        for (u32 y = 1; y + 1 < k_h && smooth.size() == size && single.size() == size; ++y) {
            for (u32 x = 1; x + 1 < k_w; ++x) {
                for (usize c = 0; c < 3; ++c) {
                    int least = 255, most = 0;
                    for (u32 k = 0; k < 9; ++k) {
                        const int v = single[(usize{y + k / 3 - 1} * k_w + x + k % 3 - 1) * 4 + c];
                        least = std::min(least, v);
                        most = std::max(most, v);
                    }
                    const usize at = (usize{y} * k_w + x) * 4 + c;
                    worst = std::max({worst, least - int{smooth[at]}, int{smooth[at]} - most});
                    if (c == 0 && std::abs(int{smooth[at]} - int{single[at]}) > 12) ++mixed;
                }
            }
        }
        std::printf("far wood behind a post: %d mixed pixels, at most %d outside what is around them\n", mixed, worst);
        GIANT_CHECK(renderer->last_stats().edge_pass);
        GIANT_CHECK(renderer->last_stats().far_field && mixed > 10 && worst <= 16); // (8 as measured; a hole, the background, some 100)
    }
    // A pane of glass on a wall that is left to the voxels: the wall's voxels, half a metre and more,
    // reach out over the pane, but do not hide it.
    std::vector<Instance> house(2);
    house[0].mesh = renderer->builtin(BuiltinMesh::cube);
    house[0].position = DVec3{32.0, 6.2, 4.0};
    house[0].scale = {1.2f, 1.2f, 1.2f};
    house[1] = house[0];
    house[1].position = DVec3{32.0, 6.2, 4.65};
    house[1].scale = {0.8f, 0.8f, 0.02f};
    house[1].material = 1;
    materials.push_back({});
    materials[1].base_color = {0.05f, 0.05f, 0.9f};
    materials[1].glass = true;
    frame.materials = materials;
    const auto at_the_wall = [&](usize things) {
        frame.instances = std::span<const Instance>{house.data(), things};
        draw(4);
        for (int i = 0; i < 40 && renderer->last_stats().voxel_pending > 0; ++i) draw(2);
        const auto image = draw(4);
        GIANT_CHECK(renderer->last_stats().far_culled == 1);
        long red = 0;
        for (u32 y = 28; y < 40 && image.size() == size; ++y) {
            for (u32 x = 42; x < 54; ++x) red += image[(usize{y} * k_w + x) * 4];
        }
        return red;
    };
    const long bare = at_the_wall(1), paned = at_the_wall(2);
    std::printf("far wood: a wall left to the voxels, red %ld, behind blue glass %ld\n", bare, paned);
    GIANT_CHECK(bare > 1000 && paned * 10 < bare * 8); // (0.68 as measured; 1 with the pane lost)
    GIANT_CHECK(!device->device_lost());
    GIANT_CHECK(device->validation_errors() == 0);
    device->destroy(target);
}

GIANT_TEST("render: d3d12 reflects a block in a mirror floor, from the voxels and the screen") {
    rhi::DeviceDesc desc;
    desc.backend = rhi::Backend::d3d12;
    desc.software_adapter = true;
    desc.debug_layer = true;
    auto device = rhi::create_device(desc);
    if (device == nullptr) {
        return; // not on Windows
    }
    RendererDesc rd;
    rd.voxel_clipmap.levels = 6;
    rd.voxel_clipmap.bricks_per_axis = 16;
    rd.voxel_bricks = 4096;
    auto renderer = Renderer::create(*device, rd);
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

    // A mirror-smooth metal floor and a green block on it, 5 to 7 m ahead
    // (-Z); the camera 1.5 m up, looking 15 degrees down; the sun behind
    // and above it lights the block's face. The floor between 2.1 and 5 m
    // ahead shows the block's reflection: at the screen's centre column,
    // rows 34 to 52 or so (row 44: 2.9 m ahead, the block 1.1 m up).
    const DVec3 origin{25'000.0, 40.0, -60'000.0};
    std::vector<Instance> instances(2);
    instances[0].mesh = renderer->builtin(BuiltinMesh::plane);
    instances[0].position = origin;
    instances[0].scale = {20.0f, 1.0f, 20.0f};
    instances[0].material = 0;
    instances[1].mesh = renderer->builtin(BuiltinMesh::cube);
    instances[1].position = origin + DVec3{0.0, 1.0, -6.0};
    instances[1].scale = {2.0f, 2.0f, 2.0f};
    instances[1].material = 1;
    std::vector<Material> materials(2);
    materials[0].base_color = {0.9f, 0.9f, 0.9f};
    materials[0].roughness = 0.05f;
    materials[0].metallic = 1.0f;
    materials[1].base_color = {0.05f, 0.8f, 0.05f};
    materials[1].roughness = 0.9f;
    FrameInput frame = measured_frame();
    frame.settings.auto_exposure = false; // (Lighting::exposure alone, no bloom: the colours checked hold)
    frame.settings.bloom = false;
    frame.view.position = origin + DVec3{0.0, 1.5, 0.0};
    frame.view.orientation = quat_from_axis_angle({1.0f, 0.0f, 0.0f}, -k_pi / 12.0f);
    frame.instances = instances;
    frame.materials = materials;
    frame.lighting.sun_direction = normalize_or_zero(Vec3{0.0f, 0.7f, 0.7f});
    frame.lighting.sun_light = {3.0f, 3.0f, 3.0f};
    frame.lighting.sky_light = {0.4f, 0.4f, 0.4f};
    frame.lighting.ground_light = {0.4f, 0.4f, 0.4f};
    frame.settings.antialiasing = false;
    frame.settings.voxel_ms_per_frame = 1000.0f;
    frame.settings.gi_bricks_per_frame = 4096;
    const auto draw = [&] {
        for (int i = 0; i < 12; ++i) {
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
    frame.settings.reflections = false;
    const auto off = draw();
    frame.settings.reflections = true;
    frame.settings.screen_space_reflections = false;
    const auto voxel = draw();
    GIANT_CHECK(renderer->last_stats().reflections && !renderer->last_stats().screen_reflections);
    frame.settings.screen_space_reflections = true;
    const auto both = draw();
    GIANT_CHECK(renderer->last_stats().reflections && renderer->last_stats().screen_reflections);
    // The same floor with soft reflections: no picture of the block, a wide glow at most (seen this low along a
    // floor the cone's voxels are the floor's own by the time they reach it, and the sky's light is left).
    materials[0].soft_reflections = true;
    const auto soft = draw();
    materials[0].soft_reflections = false;
    // The screen alone (no voxel world to trace).
    frame.settings.gi = false;
    const auto screen = draw();
    GIANT_CHECK(!renderer->last_stats().reflections && renderer->last_stats().screen_reflections);
    // Moving: the screen's reflection is this frame's, wherever the camera
    // is (one frame drawn after the move).
    frame.view.position = frame.view.position + DVec3{0.4, 0.0, 0.0};
    const auto moved = [&] {
        rhi::CommandList* cmd = device->begin_frame(nullptr);
        GIANT_CHECK(cmd != nullptr);
        if (cmd != nullptr) {
            renderer->render(*cmd, target, frame);
            device->end_frame();
        }
        device->wait_idle();
        return device->read_texture(target);
    }();
    const usize size = usize{k_w} * k_h * 4;
    GIANT_CHECK(off.size() == size && voxel.size() == size && both.size() == size && screen.size() == size &&
                moved.size() == size);
    if (off.size() == size && voxel.size() == size && both.size() == size && screen.size() == size &&
        moved.size() == size) {
        const auto px = [](const std::vector<u8>& p, u32 y, u32 c) {
            return int{p[(static_cast<usize>(y) * k_w + k_w / 2) * 4 + c]};
        };
        for (const u32 y : {40u, 44u, 48u}) {
            std::printf("mirror floor row %u: off %d %d %d, voxel %d %d %d, both %d %d %d, screen %d %d %d\n", y,
                        px(off, y, 0), px(off, y, 1), px(off, y, 2), px(voxel, y, 0), px(voxel, y, 1),
                        px(voxel, y, 2), px(both, y, 0), px(both, y, 1), px(both, y, 2), px(screen, y, 0),
                        px(screen, y, 1), px(screen, y, 2));
        }
        const u32 y = 44;
        // Without reflections the floor shows the grey sky; with them, the
        // green block.
        GIANT_CHECK(std::abs(px(off, y, 1) - px(off, y, 0)) <= 3);
        GIANT_CHECK(px(voxel, y, 1) > px(voxel, y, 0) + 10);
        GIANT_CHECK(px(both, y, 1) > px(both, y, 0) + 10);
        GIANT_CHECK(px(screen, y, 1) > px(screen, y, 0) + 10);
        GIANT_CHECK(px(moved, y, 1) > px(moved, y, 0) + 10);
        std::printf("mirror floor, soft: %d %d %d\n", px(soft, y, 0), px(soft, y, 1), px(soft, y, 2));
        GIANT_CHECK(soft.size() == size && px(soft, y, 1) >= px(soft, y, 0) - 1 && px(soft, y, 0) > 20);
        GIANT_CHECK((px(soft, y, 1) - px(soft, y, 0)) * 2 < px(both, y, 1) - px(both, y, 0));
        // Well to the side, the mirror direction misses the block: the sky
        // reflects (column 78: about 3 m to the side where it passes it).
        const auto side = [](const std::vector<u8>& p, u32 c) {
            return int{p[(static_cast<usize>(44) * k_w + 78) * 4 + c]};
        };
        std::printf("mirror floor to the side: %d %d %d\n", side(both, 0), side(both, 1), side(both, 2));
        GIANT_CHECK(std::abs(side(both, 1) - side(both, 0)) <= 4);
    }
    GIANT_CHECK(!device->device_lost());
    GIANT_CHECK(device->validation_errors() == 0);
    device->destroy(target);
}

GIANT_TEST("render: d3d12 a block mirrored in a rough floor is a soft glow, not voxel squares") {
    rhi::DeviceDesc desc;
    desc.backend = rhi::Backend::d3d12;
    desc.software_adapter = true;
    desc.debug_layer = true;
    auto device = rhi::create_device(desc);
    if (device == nullptr) {
        return; // not on Windows
    }
    RendererDesc rd;
    rd.voxel_clipmap.levels = 6;
    rd.voxel_clipmap.bricks_per_axis = 16;
    rd.voxel_bricks = 4096;
    auto renderer = Renderer::create(*device, rd);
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

    // The mirror floor's scene (the test above), the floor as rough as a road: a sunlit green
    // block 5 to 7 m ahead, the camera 1.5 m up, looking 15 degrees down. The floor's rows under
    // the block (38 and down) show its reflection as a wide glow, from voxels of the coarser
    // levels: the nearest alone, in steps where a ray's samples pass from one voxel to the next.
    const DVec3 origin{25'000.0, 40.0, -60'000.0};
    std::vector<Instance> instances(2);
    instances[0].mesh = renderer->builtin(BuiltinMesh::plane);
    instances[0].position = origin;
    instances[0].scale = {20.0f, 1.0f, 20.0f};
    instances[0].material = 0;
    instances[1].mesh = renderer->builtin(BuiltinMesh::cube);
    instances[1].position = origin + DVec3{0.0, 1.0, -6.0};
    instances[1].scale = {2.0f, 2.0f, 2.0f};
    instances[1].material = 1;
    std::vector<Material> materials(2);
    materials[0].base_color = {0.9f, 0.9f, 0.9f};
    materials[0].roughness = 0.5f;
    materials[0].metallic = 1.0f;
    materials[1].base_color = {0.05f, 0.8f, 0.05f};
    materials[1].roughness = 0.9f;
    FrameInput frame = measured_frame();
    frame.settings.auto_exposure = false;
    frame.settings.bloom = false;
    frame.view.position = origin + DVec3{0.0, 1.5, 0.0};
    frame.view.orientation = quat_from_axis_angle({1.0f, 0.0f, 0.0f}, -k_pi / 12.0f);
    frame.instances = instances;
    frame.materials = materials;
    frame.lighting.sun_direction = normalize_or_zero(Vec3{0.0f, 0.7f, 0.7f});
    frame.lighting.sun_light = {3.0f, 3.0f, 3.0f};
    frame.lighting.sky_light = {0.4f, 0.4f, 0.4f};
    frame.lighting.ground_light = {0.4f, 0.4f, 0.4f};
    frame.settings.antialiasing = false;
    frame.settings.voxel_ms_per_frame = 1000.0f;
    frame.settings.gi_bricks_per_frame = 4096;
    frame.settings.screen_space_reflections = false; // (the voxels' alone)
    frame.settings.ambient_occlusion = false;
    const auto draw = [&](bool smooth) {
        frame.settings.smooth_reflections = smooth;
        for (int i = 0; i < 12; ++i) {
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
    const auto nearest = draw(false);
    GIANT_CHECK(renderer->last_stats().reflections);
    const auto smooth = draw(true);
    const usize size = usize{k_w} * k_h * 4;
    GIANT_CHECK(nearest.size() == size && smooth.size() == size);
    if (nearest.size() == size && smooth.size() == size) {
        // The green over the red, from pixel to pixel along the floor's rows: the largest step,
        // and how much green the floor shows in all.
        const auto steps = [](const std::vector<u8>& p, int& most, int& green) {
            most = 0;
            green = 0;
            for (u32 y = 40; y < 60; ++y) {
                for (u32 x = 4; x + 5 < k_w; ++x) {
                    const u8* a = &p[(static_cast<usize>(y) * k_w + x) * 4];
                    const int here = int{a[1]} - int{a[0]};
                    const int next = int{a[5]} - int{a[4]};
                    most = std::max(most, std::abs(next - here));
                    green += here;
                }
            }
        };
        int most_nearest = 0, green_nearest = 0, most_smooth = 0, green_smooth = 0;
        steps(nearest, most_nearest, green_nearest);
        steps(smooth, most_smooth, green_smooth);
        std::printf("rough floor: largest step nearest %d, smooth %d; green nearest %d, smooth %d\n", most_nearest,
                    most_smooth, green_nearest, green_smooth);
        // The block shows in both, and the smooth one steps no more than the nearest's does.
        GIANT_CHECK(green_nearest > 0 && green_smooth > 0);
        GIANT_CHECK(most_smooth <= most_nearest + 2);
        // (And it is another picture: the blend ran.)
        usize differ = 0;
        for (usize i = 0; i < size; ++i) {
            differ += nearest[i] != smooth[i] ? usize{1} : usize{0};
        }
        GIANT_CHECK(differ > 0);
    }
    // Cones that end once mostly filled (RenderSettings::quick_reflections): a rough floor as good as
    // the same with no line where they end, a smooth one not touched. The bounce light settles first.
    const auto apart = [](const std::vector<u8>& a, const std::vector<u8>& b, long long& sum) {
        int most = 0;
        sum = 0;
        for (usize i = 0; i < std::min(a.size(), b.size()); ++i) {
            const int by = std::abs(int{a[i]} - int{b[i]});
            most = std::max(most, by);
            sum += by;
        }
        return most;
    };
    // The largest step from a pixel to the next of the floor in `b` that is not in `a` (a line).
    const auto new_step = [&](const std::vector<u8>& a, const std::vector<u8>& b) {
        int most = 0;
        for (u32 y = 40; y + 1 < k_h; ++y) {
            for (u32 x = 4; x + 5 < k_w; ++x) {
                const usize at = (static_cast<usize>(y) * k_w + x) * 4;
                for (usize c = 0; c < 3; ++c) {
                    for (const usize next : {at + 4, at + usize{k_w} * 4}) {
                        most = std::max(most, std::abs((int{b[next + c]} - int{b[at + c]}) - (int{a[next + c]} - int{a[at + c]})));
                    }
                }
            }
        }
        return most;
    };
    frame.settings.gi_ms_per_frame = 0.0f; // (every brick lit each frame: a software GPU is slow)
    long long sum = 0;
    const auto settled = [&](bool quick) {
        frame.settings.quick_reflections = quick;
        auto last = draw(true);
        int off = 255;
        for (int turn = 0; off > 1 && turn < 12; ++turn) {
            auto next = draw(true);
            off = apart(last, next, sum);
            last = std::move(next);
        }
        GIANT_CHECK(off <= 1 && last.size() == size);
        return last;
    };
    for (const float roughness : {0.5f, 0.4f, 0.25f}) {
        materials[0].roughness = roughness;
        const auto whole = settled(false);
        const auto quick = settled(true);
        if (whole.size() != size || quick.size() != size) break;
        const int most = apart(whole, quick, sum);
        std::printf("quick reflections, a floor %.2f rough: %d levels off at most, %.3f on average, new steps of %d\n",
                    static_cast<double>(roughness), most, static_cast<double>(sum) / static_cast<double>(size), new_step(whole, quick));
        if (roughness < 0.3f) {
            GIANT_CHECK(most <= 1);
        } else {
            GIANT_CHECK(most > 0 && most <= 24);
            GIANT_CHECK(sum < static_cast<long long>(size) * 2);
            GIANT_CHECK(new_step(whole, quick) <= 6);
        }
    }
    // No line across a floor whose roughness changes, where the cones start to end early and where
    // they do so in full.
    for (const float roughness : {0.3162f, 0.5f}) {
        materials[0].roughness = roughness - 0.0005f;
        const auto under = settled(true);
        materials[0].roughness = roughness + 0.0005f;
        const auto over = settled(true);
        const int most = apart(under, over, sum);
        std::printf("quick reflections, a floor about %.3f rough: %d levels apart either side\n", static_cast<double>(roughness), most);
        GIANT_CHECK(most <= 3);
    }
    // What voxels send back worked out once, when lit (RenderSettings::stored_reflections), or at each
    // sample: the same picture, and again once the sun has moved and the bricks been lit for it.
    for (const bool moved : {false, true}) {
        if (moved) frame.lighting.sun_direction = normalize_or_zero(Vec3{-0.5f, 0.6f, 0.4f});
        for (const float roughness : {0.5f, 0.3f, 0.1f}) {
            materials[0].roughness = roughness;
            frame.settings.stored_reflections = false;
            const auto anew = settled(true);
            frame.settings.stored_reflections = true;
            const auto stored = settled(true);
            if (anew.size() != size || stored.size() != size) break;
            const int most = apart(anew, stored, sum);
            std::printf("stored reflections, a floor %.2f rough%s: %d levels off at most, %.4f on average\n", static_cast<double>(roughness),
                        moved ? ", the sun moved" : "", most, static_cast<double>(sum) / static_cast<double>(size));
            GIANT_CHECK(most <= 2);
            GIANT_CHECK(sum < static_cast<long long>(size) / 10);
        }
    }
    GIANT_CHECK(!device->device_lost());
    GIANT_CHECK(device->validation_errors() == 0);
    device->destroy(target);
}

GIANT_TEST("render: d3d12 a rougher floor's screen reflection is blurred, a block's edge spread over more pixels") {
    rhi::DeviceDesc desc;
    desc.backend = rhi::Backend::d3d12;
    desc.software_adapter = true;
    desc.debug_layer = true;
    auto device = rhi::create_device(desc);
    if (device == nullptr) return; // not on Windows
    RendererDesc rd;
    rd.voxel_clipmap.levels = 6;
    rd.voxel_clipmap.bricks_per_axis = 16;
    rd.voxel_bricks = 4096;
    auto renderer = Renderer::create(*device, rd);
    GIANT_CHECK(renderer != nullptr);
    if (renderer == nullptr) return;
    constexpr u32 k_w = 192, k_h = 128;
    rhi::TextureDesc target_desc;
    target_desc.width = k_w;
    target_desc.height = k_h;
    target_desc.format = rhi::Format::rgba8_srgb;
    target_desc.usage = rhi::TextureUsage::render_target;
    const rhi::TextureHandle target = device->create_texture(target_desc);
    // The mirror floor test's scene, the floor a brushed metal (roughness
    // 0.3: its highlight's cone is 0.18 as wide as it is long), no voxel
    // reflections. Row 88 of the centre column (2.9 m ahead) reflects the
    // green block some 2.4 m on; the block's side edges are 1 m either side.
    const DVec3 origin{25'000.0, 40.0, -60'000.0};
    std::vector<Instance> instances(2);
    instances[0].mesh = renderer->builtin(BuiltinMesh::plane);
    instances[0].position = origin;
    instances[0].scale = {20.0f, 1.0f, 20.0f};
    instances[0].material = 0;
    instances[1].mesh = renderer->builtin(BuiltinMesh::cube);
    instances[1].position = origin + DVec3{0.0, 1.0, -6.0};
    instances[1].scale = {2.0f, 2.0f, 2.0f};
    instances[1].material = 1;
    std::vector<Material> materials(2);
    materials[0].base_color = {0.9f, 0.9f, 0.9f};
    materials[0].roughness = 0.3f;
    materials[0].metallic = 1.0f;
    materials[1].base_color = {0.05f, 0.8f, 0.05f};
    materials[1].roughness = 0.9f;
    FrameInput frame = measured_frame();
    frame.settings.auto_exposure = false;
    frame.settings.bloom = false;
    frame.settings.antialiasing = false;
    frame.settings.multisampling = false;
    frame.settings.gi = false; // the screen's reflections alone
    frame.view.position = origin + DVec3{0.0, 1.5, 0.0};
    frame.view.orientation = quat_from_axis_angle({1.0f, 0.0f, 0.0f}, -k_pi / 12.0f);
    frame.instances = instances;
    frame.materials = materials;
    frame.lighting.sun_direction = normalize_or_zero(Vec3{0.0f, 0.7f, 0.7f});
    frame.lighting.sun_light = {3.0f, 3.0f, 3.0f};
    frame.lighting.sky_light = {0.4f, 0.4f, 0.4f};
    frame.lighting.ground_light = {0.4f, 0.4f, 0.4f};
    const auto draw = [&](bool glossy) {
        frame.settings.glossy_reflections = glossy;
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
    const std::vector<u8> sharp = draw(false);
    GIANT_CHECK(renderer->last_stats().screen_reflections && !renderer->last_stats().glossy_reflections);
    const std::vector<u8> blurred = draw(true);
    GIANT_CHECK(renderer->last_stats().glossy_reflections);
    const usize size = usize{k_w} * k_h * 4;
    GIANT_CHECK(sharp.size() == size && blurred.size() == size);
    if (sharp.size() == size && blurred.size() == size) {
        constexpr u32 k_row = 88;
        // How green over red each pixel of the row is, and over how many pixels the reflection's
        // right edge goes from most of the block's green to little of it.
        const auto green = [](const std::vector<u8>& p, u32 x) {
            const usize i = (usize{k_row} * k_w + x) * 4;
            return int{p[i + 1]} - int{p[i]};
        };
        const auto edge = [&](const std::vector<u8>& p) {
            const int full = green(p, k_w / 2);
            u32 across = 0;
            for (u32 x = k_w / 2; x < k_w; ++x) {
                const int g = green(p, x);
                if (g * 5 < full * 4 && g * 5 > full) ++across;
            }
            return across;
        };
        std::printf("    brushed floor, row %u: green over red at the centre: sharp %d, blurred %d; the block's edge across "
                    "%u pixels sharp, %u blurred\n",
                    k_row, green(sharp, k_w / 2), green(blurred, k_w / 2), edge(sharp), edge(blurred));
        GIANT_CHECK(green(sharp, k_w / 2) > 10 && green(blurred, k_w / 2) > 10); // both reflect the block
        GIANT_CHECK(edge(sharp) <= 2);
        GIANT_CHECK(edge(blurred) >= edge(sharp) + 2);
        // Far to the side neither reflects it.
        GIANT_CHECK(std::abs(green(blurred, k_w - 8)) <= 4 && std::abs(green(sharp, k_w - 8)) <= 4);
    }
    GIANT_CHECK(!device->device_lost());
    GIANT_CHECK(device->validation_errors() == 0);
    device->destroy(target);
}

GIANT_TEST("render: the sky's passes run before shading in lit views, the clouds only with some") {
    NullScene s;
    if (s.renderer == nullptr) return;
    std::vector<Instance> instances(1);
    instances[0].mesh = s.renderer->builtin(BuiltinMesh::plane);
    instances[0].scale = {100.0f, 1.0f, 100.0f};
    FrameInput frame = measured_frame();
    frame.instances = instances;
    frame.view.position = {0.0, 2.0, 0.0};
    frame.lighting.sun_direction = normalize_or_zero(Vec3{0.3f, 0.8f, -0.4f});
    frame.settings.gpu_culling = false;
    frame.settings.antialiasing = false;
    const auto names = [&s] {
        std::vector<std::string> out;
        for (const rhi::GpuTiming& t : s.device->gpu_timings()) out.push_back(t.name);
        return out;
    };
    RenderStats st = s.draw(frame);
    GIANT_CHECK(!st.sky && !st.clouds); // off: the flat background
    frame.sky.on = true;
    st = s.draw(frame); // no cover: the air alone
    GIANT_CHECK(st.sky && st.physical_sky && !st.clouds && !st.cloud_shadows);
    GIANT_CHECK(names() == (std::vector<std::string>{"streaming", "voxels", "gi", "raster", "multisampling", "sky", "ambient occlusion", "contact shadows", "bounce light", "edge list", "air light", "edge surfaces", "shading", "near light", "screen reflections", "post"}));
    // The physical sky's passes run inside "sky"; off, the single-scattered sky and the flat ambient colours.
    frame.settings.physical_sky = false;
    st = s.draw(frame);
    GIANT_CHECK(st.sky && !st.physical_sky);
    GIANT_CHECK(names() == (std::vector<std::string>{"streaming", "voxels", "gi", "raster", "multisampling", "sky", "ambient occlusion", "contact shadows", "bounce light", "edge list", "air light", "edge surfaces", "shading", "near light", "screen reflections", "post"}));
    frame.settings.physical_sky = true;
    frame.settings.aerial_distance = NAN; // (kept in range)
    st = s.draw(frame);
    GIANT_CHECK(st.physical_sky);
    frame.settings.aerial_distance = 32000.0f;
    frame.sky.cloud_cover = 0.6f;
    st = s.draw(frame);
    GIANT_CHECK(st.sky && st.clouds && st.cloud_shadows);
    GIANT_CHECK(names() ==
                (std::vector<std::string>{"streaming", "voxels", "gi", "raster", "multisampling", "sky", "clouds", "ambient occlusion", "contact shadows", "bounce light", "edge list", "air light", "edge surfaces", "shading", "near light", "screen reflections", "post"}));
    // A bolt to the ground: drawn while it is lit, has a length and is near; not with the setting off.
    GIANT_CHECK(!st.lightning);
    frame.sky.bolt_top = {500.0, 1300.0, -3000.0};
    frame.sky.bolt_foot = {560.0, 0.0, -3000.0};
    frame.sky.bolt_light = 1.0f;
    GIANT_CHECK(s.draw(frame).lightning);
    frame.settings.lightning = false;
    GIANT_CHECK(!s.draw(frame).lightning);
    frame.settings.lightning = true;
    frame.sky.bolt_light = NAN;
    GIANT_CHECK(!s.draw(frame).lightning);
    frame.sky.bolt_light = 1.0f;
    frame.sky.bolt_foot = frame.sky.bolt_top; // (no length)
    GIANT_CHECK(!s.draw(frame).lightning);
    frame.sky.bolt_foot = {560.0, 0.0, 1e9}; // (past any horizon)
    GIANT_CHECK(!s.draw(frame).lightning);
    frame.sky.bolt_light = 0.0f;
    // Settings turn them off; a sun below the horizon casts no cloud shadows.
    frame.settings.cloud_shadows = false;
    st = s.draw(frame);
    GIANT_CHECK(st.clouds && !st.cloud_shadows);
    frame.settings.cloud_shadows = true;
    frame.lighting.sun_direction = {0.0f, -1.0f, 0.0f};
    st = s.draw(frame);
    GIANT_CHECK(st.clouds && !st.cloud_shadows);
    frame.settings.clouds = false;
    st = s.draw(frame);
    GIANT_CHECK(st.sky && !st.clouds);
    // Views of the geometry have no sky; nor do odd values break it.
    frame.settings.clouds = true;
    frame.settings.debug_view = DebugView::triangles;
    st = s.draw(frame);
    GIANT_CHECK(!st.sky);
    frame.settings.debug_view = DebugView::lit;
    frame.sky.cloud_base = NAN;
    frame.sky.cloud_tile = -5.0f;
    frame.sky.cloud_offset = {1e300, 0.0, -1e300};
    frame.view.position = {-3.0e7, 2.0, 1.0e9};
    st = s.draw(frame);
    GIANT_CHECK(st.sky);
}

GIANT_TEST("render: d3d12 draws a blue sky, grey under overcast clouds that shade the ground, and fog") {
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
    constexpr u32 k_w = 64, k_h = 48;
    rhi::TextureDesc target_desc;
    target_desc.width = k_w;
    target_desc.height = k_h;
    target_desc.format = rhi::Format::rgba8_srgb;
    target_desc.usage = rhi::TextureUsage::render_target;
    const rhi::TextureHandle target = device->create_texture(target_desc);
    // A grey ground to the horizon; the camera looks out level, a little up.
    std::vector<Instance> instances(1);
    instances[0].mesh = renderer->builtin(BuiltinMesh::plane);
    instances[0].scale = {40000.0f, 1.0f, 40000.0f};
    instances[0].always_mesh = true;
    std::vector<Material> materials(1);
    materials[0].base_color = {0.5f, 0.5f, 0.5f};
    materials[0].roughness = 0.9f;
    FrameInput frame = measured_frame();
    frame.settings.auto_exposure = false; // (Lighting::exposure alone, no bloom: the colours checked hold)
    frame.settings.bloom = false;
    frame.view.position = {1000.0, 2.0, -500.0};
    frame.view.orientation = quat_from_axis_angle({1.0f, 0.0f, 0.0f}, degrees_to_radians(10.0f));
    frame.view.vertical_fov_degrees = 70.0f;
    frame.instances = instances;
    frame.materials = materials;
    frame.lighting.sun_direction = normalize_or_zero(Vec3{0.2f, 0.7f, -0.6f});
    frame.lighting.sun_light = {2.6f, 2.5f, 2.3f};
    frame.lighting.sky_light = {0.15f, 0.25f, 0.45f};
    frame.lighting.ground_light = {0.08f, 0.07f, 0.06f};
    frame.sky.on = true;
    frame.sky.sun_top = {3.0f, 3.0f, 3.0f};
    frame.settings.physical_sky = false; // (the single-scattered sky and flat ambient this was set for; its own test below)
    frame.settings.gi = false;
    frame.settings.voxel_world = false;
    frame.settings.shadows = false;
    frame.settings.antialiasing = false;
    frame.settings.cloud_steps = 24;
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
    const auto clear = draw();
    GIANT_CHECK(renderer->last_stats().sky && !renderer->last_stats().clouds);
    frame.sky.cloud_cover = 1.0f;
    frame.sky.cloud_density = 1.0f;
    frame.sky.cloud_base = 600.0f;
    frame.sky.cloud_top = 2500.0f;
    const auto overcast = draw();
    GIANT_CHECK(renderer->last_stats().clouds && renderer->last_stats().cloud_shadows);
    frame.sky.cloud_cover = 0.0f;
    frame.sky.fog_density = 0.05f;
    frame.sky.fog_falloff = 1.0f / 100.0f;
    const auto fog = draw();
    // Thin ground fog seen from 8 km up, looking down: a finite, misty
    // ground (the fog's two exponents once made 0 * inf, NaN, black).
    frame.sky.fog_density = 0.02f;
    frame.sky.fog_falloff = std::log(2.0f) / 60.0f;
    frame.view.position = {1000.0, 8000.0, -500.0};
    frame.view.orientation = quat_from_axis_angle({1.0f, 0.0f, 0.0f}, degrees_to_radians(-60.0f));
    const auto high = draw();
    const usize size = usize{k_w} * k_h * 4;
    GIANT_CHECK(high.size() == size);
    if (high.size() == size) {
        const usize i = (static_cast<usize>(k_h / 2) * k_w + k_w / 2) * 4;
        std::printf("sky high fog: ground %d %d %d\n", high[i], high[i + 1], high[i + 2]);
        GIANT_CHECK(high[i] + high[i + 1] + high[i + 2] > 60);
    }
    GIANT_CHECK(clear.size() == size && overcast.size() == size && fog.size() == size);
    if (clear.size() == size && overcast.size() == size && fog.size() == size) {
        const auto px = [](const std::vector<u8>& p, u32 x, u32 y) {
            const usize i = (static_cast<usize>(y) * k_w + x) * 4;
            return std::array<int, 3>{p[i], p[i + 1], p[i + 2]};
        };
        const auto print = [&](const char* what, const std::vector<u8>& p) {
            const auto up = px(p, k_w / 2, 2);
            const auto down = px(p, k_w / 2, k_h - 2);
            const auto mid = px(p, k_w / 2, k_h / 2 + 4);
            std::printf("sky %s: up %d %d %d, ground near %d %d %d, ground far %d %d %d\n", what, up[0], up[1], up[2],
                        down[0], down[1], down[2], mid[0], mid[1], mid[2]);
        };
        print("clear", clear);
        print("overcast", overcast);
        print("fog", fog);
        // Clear: the sky overhead is blue.
        const auto up = px(clear, k_w / 2, 2);
        GIANT_CHECK(up[2] > up[0] + 20);
        // Overcast: grey, and the ground in the clouds' shadow is darker.
        const auto grey = px(overcast, k_w / 2, 2);
        GIANT_CHECK(std::abs(grey[2] - grey[0]) < (up[2] - up[0]) / 2);
        GIANT_CHECK(px(overcast, k_w / 2, k_h - 2)[1] < px(clear, k_w / 2, k_h - 2)[1]);
        // Fog: the far ground fades towards the sky; the near ground barely.
        const auto far_clear = px(clear, k_w / 2, k_h / 2 + 4);
        const auto far_fog = px(fog, k_w / 2, k_h / 2 + 4);
        GIANT_CHECK(std::abs(far_fog[1] - far_clear[1]) > 8);
        const auto near_clear = px(clear, k_w / 2, k_h - 2);
        const auto near_fog = px(fog, k_w / 2, k_h - 2);
        GIANT_CHECK(std::abs(near_fog[1] - near_clear[1]) < std::abs(far_fog[1] - far_clear[1]));
    }
    GIANT_CHECK(!device->device_lost());
    GIANT_CHECK(device->validation_errors() == 0);
    device->destroy(target);
}

GIANT_TEST("render: d3d12 an overcast deck hides the sun's disc (no crisp ball through it)") {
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
    // The camera looks straight at a sun 25 degrees up through a narrow view
    // (5 degrees: the half-degree disc some pixels across).
    FrameInput frame = measured_frame();
    frame.settings.auto_exposure = false;
    frame.settings.bloom = false;
    frame.settings.gi = false;
    frame.settings.voxel_world = false;
    frame.settings.shadows = false;
    frame.settings.antialiasing = false;
    frame.settings.physical_sky = false;
    frame.settings.cloud_steps = 32;
    frame.view.position = {0.0, 2.0, 0.0};
    frame.view.orientation = quat_from_axis_angle({1.0f, 0.0f, 0.0f}, degrees_to_radians(25.0f));
    frame.view.vertical_fov_degrees = 5.0f;
    frame.lighting.sun_direction = normalize_or_zero(Vec3{0.0f, std::sin(degrees_to_radians(25.0f)), -std::cos(degrees_to_radians(25.0f))});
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
    const auto clear = draw();
    frame.sky.cloud_cover = 0.95f;
    frame.sky.cloud_density = 0.7f;
    frame.sky.cloud_base = 800.0f;
    frame.sky.cloud_top = 2300.0f;
    const auto overcast = draw();
    GIANT_CHECK(renderer->last_stats().clouds);
    const usize size = usize{k_w} * k_h * 4;
    GIANT_CHECK(clear.size() == size && overcast.size() == size);
    if (clear.size() == size && overcast.size() == size) {
        const auto sum = [](const std::vector<u8>& p, u32 x, u32 y) {
            const usize i = (static_cast<usize>(y) * k_w + x) * 4;
            return p[i] + p[i + 1] + p[i + 2];
        };
        const int disc_clear = sum(clear, k_w / 2, k_h / 2);
        const int disc = sum(overcast, k_w / 2, k_h / 2);
        const int beside = sum(overcast, 4, k_h / 2);
        std::printf("sun through overcast: clear disc %d; overcast disc %d, beside it %d\n", disc_clear, disc, beside);
        GIANT_CHECK(disc_clear > 600);              // the disc seen in a clear sky
        GIANT_CHECK(std::abs(disc - beside) < 40);  // under the deck, grey like the rest
    }
    GIANT_CHECK(!device->device_lost());
    GIANT_CHECK(device->validation_errors() == 0);
    device->destroy(target);
}

GIANT_TEST("render: d3d12 a lamp lights the snow falling round it at night, and only the snow") {
    rhi::DeviceDesc desc;
    desc.backend = rhi::Backend::d3d12;
    desc.software_adapter = true;
    desc.debug_layer = true;
    auto device = rhi::create_device(desc);
    if (device == nullptr) return; // not on Windows
    auto renderer = Renderer::create(*device);
    GIANT_CHECK(renderer != nullptr);
    if (renderer == nullptr) return;
    constexpr u32 k_w = 96, k_h = 64;
    rhi::TextureDesc target_desc;
    target_desc.width = k_w;
    target_desc.height = k_h;
    target_desc.format = rhi::Format::rgba8_srgb;
    target_desc.usage = rhi::TextureUsage::render_target;
    const rhi::TextureHandle target = device->create_texture(target_desc);
    // Nothing but the night sky ahead; a lamp 2 m in front of the camera.
    std::vector<LocalLight> lights(1);
    lights[0].position = {0.0, 2.0, -2.0};
    lights[0].range = 12.0f;
    lights[0].intensity = 40.0f;
    FrameInput frame = measured_frame();
    frame.settings.auto_exposure = false;
    frame.settings.bloom = false;
    frame.settings.gi = false;
    frame.settings.voxel_world = false;
    frame.settings.shadows = false;
    frame.settings.antialiasing = false;
    frame.settings.physical_sky = false;
    frame.settings.air_light = false; // (the lamp's glow in the air is not what this checks)
    frame.settings.air_dust = 0.0f;
    frame.view.position = {0.0, 2.0, 0.0};
    frame.view.orientation = quat_from_axis_angle({1.0f, 0.0f, 0.0f}, degrees_to_radians(5.0f));
    frame.view.vertical_fov_degrees = 60.0f;
    frame.lighting.sun_direction = normalize_or_zero(Vec3{0.3f, -0.8f, 0.2f});
    frame.lighting.sun_light = {0.0f, 0.0f, 0.0f};
    frame.lighting.sky_light = {0.004f, 0.005f, 0.008f};
    frame.lighting.ground_light = {0.002f, 0.002f, 0.002f};
    frame.lighting.exposure = 4.0f;
    frame.sky.on = true;
    frame.sky.snow = 1.0f;
    frame.sky.time = 10.0;
    const auto draw = [&](bool lamp) {
        frame.lights = lamp ? std::span<const LocalLight>(lights) : std::span<const LocalLight>();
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
    const auto total = [](const std::vector<u8>& p) {
        long sum = 0;
        for (usize i = 0; i + 3 < p.size(); i += 4) sum += p[i] + p[i + 1] + p[i + 2];
        return sum;
    };
    const auto dark = draw(false);
    const auto lit = draw(true);
    GIANT_CHECK(renderer->last_stats().falling);
    frame.sky.snow = 0.0f;
    const auto bare_dark = draw(false);
    const auto bare_lit = draw(true);
    std::printf("lamp in the snow: snow %ld -> %ld lit; no snow %ld -> %ld lit\n", total(dark), total(lit),
                total(bare_dark), total(bare_lit));
    GIANT_CHECK(total(lit) > total(dark) + 1000);                 // the flakes near it shine
    GIANT_CHECK(std::abs(total(bare_lit) - total(bare_dark)) < 200); // the empty sky does not
    GIANT_CHECK(!device->device_lost());
    GIANT_CHECK(device->validation_errors() == 0);
    device->destroy(target);
}

GIANT_TEST("render: d3d12 snow and rain fall in the middle of the view looking straight up and straight down, as they do round it") {
    rhi::DeviceDesc desc;
    desc.backend = rhi::Backend::d3d12;
    desc.software_adapter = true;
    desc.debug_layer = true;
    auto device = rhi::create_device(desc);
    if (device == nullptr) return; // not on Windows
    auto renderer = Renderer::create(*device);
    GIANT_CHECK(renderer != nullptr);
    if (renderer == nullptr) return;
    constexpr u32 k_w = 96, k_h = 96;
    rhi::TextureDesc target_desc;
    target_desc.width = k_w;
    target_desc.height = k_h;
    target_desc.format = rhi::Format::rgba8_srgb;
    target_desc.usage = rhi::TextureUsage::render_target;
    const rhi::TextureHandle target = device->create_texture(target_desc);
    // Night, a lamp at the eye: what falls shines against the dark, the empty sky does not.
    std::vector<LocalLight> lights(1);
    lights[0].position = {0.0, 2.0, 0.0};
    lights[0].range = 20.0f;
    lights[0].intensity = 40.0f;
    FrameInput frame = measured_frame();
    frame.settings.auto_exposure = false;
    frame.settings.bloom = false;
    frame.settings.gi = false;
    frame.settings.voxel_world = false;
    frame.settings.shadows = false;
    frame.settings.antialiasing = false;
    frame.settings.physical_sky = false;
    frame.settings.air_light = false;
    frame.settings.air_dust = 0.0f;
    frame.view.position = {0.0, 2.0, 0.0};
    frame.view.vertical_fov_degrees = 60.0f;
    frame.lighting.sun_direction = normalize_or_zero(Vec3{0.3f, -0.8f, 0.2f});
    frame.lighting.sun_light = {0.0f, 0.0f, 0.0f};
    frame.lighting.sky_light = {0.004f, 0.005f, 0.008f};
    frame.lighting.ground_light = {0.002f, 0.002f, 0.002f};
    frame.lighting.exposure = 4.0f;
    frame.lights = lights;
    frame.sky.on = true;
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
    // What falls adds, a pixel, in the view's middle (within 6 degrees of the vertical: the
    // upright cylinders the drops are drawn on show nothing there) and in a ring 14 to 28
    // degrees out, over a few moments.
    const auto fallen = [&](float pitch, bool snow, double& middle, double& ring) {
        frame.view.orientation = quat_from_axis_angle({1.0f, 0.0f, 0.0f}, degrees_to_radians(pitch));
        long sum_middle = 0, sum_ring = 0, n_middle = 0, n_ring = 0;
        for (const double time : {10.0, 11.3, 12.7, 14.9}) {
            frame.sky.time = time;
            frame.sky.snow = snow ? 1.0f : 0.0f;
            frame.sky.rain = snow ? 0.0f : 1.0f;
            const std::vector<u8> with = draw();
            GIANT_CHECK(renderer->last_stats().falling);
            frame.sky.snow = 0.0f;
            frame.sky.rain = 0.0f;
            const std::vector<u8> bare = draw();
            GIANT_CHECK(with.size() == usize{k_w} * k_h * 4 && bare.size() == with.size());
            if (with.size() != usize{k_w} * k_h * 4 || bare.size() != with.size()) return;
            for (u32 y = 0; y < k_h; ++y) {
                for (u32 x = 0; x < k_w; ++x) {
                    const float dx = static_cast<float>(x) + 0.5f - k_w * 0.5f;
                    const float dy = static_cast<float>(y) + 0.5f - k_h * 0.5f;
                    const float r = std::sqrt(dx * dx + dy * dy); // (1.6 pixels a degree near the middle)
                    const usize i = (usize{y} * k_w + x) * 4;
                    const int more = std::max(with[i] + with[i + 1] + with[i + 2] - bare[i] - bare[i + 1] - bare[i + 2], 0);
                    if (r < 9.0f) {
                        sum_middle += more;
                        ++n_middle;
                    } else if (r > 22.0f && r < 44.0f) {
                        sum_ring += more;
                        ++n_ring;
                    }
                }
            }
        }
        middle = static_cast<double>(sum_middle) / static_cast<double>(std::max(n_middle, 1L));
        ring = static_cast<double>(sum_ring) / static_cast<double>(std::max(n_ring, 1L));
    };
    for (const bool snow : {true, false}) {
        for (const float pitch : {90.0f, -90.0f}) {
            double middle = 0.0, ring = 0.0;
            fallen(pitch, snow, middle, ring);
            std::printf("%s looking %s: %.3f a pixel in the middle, %.3f in the ring\n", snow ? "snow" : "rain",
                        pitch > 0.0f ? "up" : "down", middle, ring);
            GIANT_CHECK(ring > 0.0);
            GIANT_CHECK(middle > ring * 0.25); // not a hole in the middle
        }
    }
    GIANT_CHECK(!device->device_lost());
    GIANT_CHECK(device->validation_errors() == 0);
    device->destroy(target);
}

GIANT_TEST("render: d3d12 rain at the feet is no dry circle: as much falls straight under the eye as 25 degrees out, at a PC's pixel size") {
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
    // Night, a lamp at the eye: what falls shines against the dark.
    std::vector<LocalLight> lights(1);
    lights[0].position = {0.0, 2.0, 0.0};
    lights[0].range = 20.0f;
    lights[0].intensity = 40.0f;
    FrameInput frame = measured_frame();
    frame.settings.auto_exposure = false;
    frame.settings.bloom = false;
    frame.settings.gi = false;
    frame.settings.voxel_world = false;
    frame.settings.shadows = false;
    frame.settings.antialiasing = false;
    frame.settings.physical_sky = false;
    frame.settings.air_light = false;
    frame.settings.air_dust = 0.0f;
    frame.view.position = {0.0, 2.0, 0.0};
    // (A pixel as small as one of a 1080 line picture at 60 degrees: the drops' cells and
    // widths go by the pixel's size, and in a small wide picture the circle never showed.)
    frame.view.vertical_fov_degrees = 7.0f;
    frame.lighting.sun_direction = normalize_or_zero(Vec3{0.3f, -0.8f, 0.2f});
    frame.lighting.sun_light = {0.0f, 0.0f, 0.0f};
    frame.lighting.sky_light = {0.004f, 0.005f, 0.008f};
    frame.lighting.ground_light = {0.002f, 0.002f, 0.002f};
    frame.lighting.exposure = 4.0f;
    frame.lights = lights;
    frame.sky.on = true;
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
    // The share of the picture's pixels a drop is drawn on, over a dozen moments.
    const auto drawn_on = [&](float pitch) {
        frame.view.orientation = quat_from_axis_angle({1.0f, 0.0f, 0.0f}, degrees_to_radians(pitch));
        frame.sky.rain = 0.0f;
        const std::vector<u8> bare = draw();
        if (bare.size() != usize{k_w} * k_h * 4) return -1.0;
        long on = 0;
        for (int moment = 0; moment < 12; ++moment) {
            frame.sky.time = 10.0 + 1.37 * moment;
            frame.sky.rain = 1.0f;
            const std::vector<u8> with = draw();
            GIANT_CHECK(renderer->last_stats().falling);
            GIANT_CHECK(with.size() == bare.size());
            if (with.size() != bare.size()) return -1.0;
            for (usize i = 0; i < with.size(); i += 4) {
                on += with[i] + with[i + 1] + with[i + 2] > bare[i] + bare[i + 1] + bare[i + 2] + 6 ? 1 : 0;
            }
        }
        return static_cast<double>(on) / (12.0 * k_w * k_h);
    };
    const double under = drawn_on(-90.0f);
    const double out = drawn_on(-65.0f);
    std::printf("rain at the feet: drawn on %.4f of the pixels straight down, %.4f 25 degrees out\n", under, out);
    GIANT_CHECK(under > 0.0 && out > 0.0);
    // (In a model of the sheets at this pixel size: 0.23 of the share out there with the specks
    // the streaks at the feet once were, 0.82 with streaks as long as overhead.)
    GIANT_CHECK(under > out * 0.5);
    GIANT_CHECK(!device->device_lost());
    GIANT_CHECK(device->validation_errors() == 0);
    device->destroy(target);
}

GIANT_TEST("render: d3d12 snow at the feet does not pulse: as much is seen over the ground at every moment of the sheets' pass") {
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
    // Night, dark ground 1.7 m under the eye (the sheets' 2 m span is cut short), a lamp far
    // overhead: near flakes and far ones are lit alike, so their light counts them.
    std::vector<Material> materials(1);
    materials[0].base_color = {0.02f, 0.02f, 0.02f};
    std::vector<Instance> instances(1);
    instances[0].mesh = renderer->builtin(BuiltinMesh::plane);
    instances[0].scale = {128.0f, 1.0f, 128.0f};
    instances[0].material = 0;
    std::vector<LocalLight> lights(1);
    lights[0].range = 200.0f;
    lights[0].intensity = 0.4f * 26.0f * 26.0f; // (0.4 at the flakes: the ground, 0.02 of it back, stays dark)
    FrameInput frame = measured_frame();
    frame.settings.auto_exposure = false;
    frame.settings.bloom = false;
    frame.settings.gi = false;
    frame.settings.voxel_world = false;
    frame.settings.shadows = false;
    frame.settings.antialiasing = false;
    frame.settings.physical_sky = false;
    frame.settings.air_light = false;
    frame.settings.air_dust = 0.0f;
    frame.view.vertical_fov_degrees = 50.0f;
    frame.view.orientation = quat_from_axis_angle({1.0f, 0.0f, 0.0f}, degrees_to_radians(-90.0f));
    frame.lighting.sun_direction = normalize_or_zero(Vec3{0.3f, -0.8f, 0.2f});
    frame.lighting.sun_light = {0.0f, 0.0f, 0.0f};
    frame.lighting.sky_light = {0.004f, 0.005f, 0.008f};
    frame.lighting.ground_light = {0.002f, 0.002f, 0.002f};
    frame.lighting.exposure = 4.0f;
    frame.instances = instances;
    frame.materials = materials;
    frame.sky.on = true;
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
    // The flakes' light over the bare ground's at eight moments 0.06 s apart (the sheets are a
    // quarter of their pass apart, 0.42 s: every stage of it), summed over ten places, so the
    // luck of which flakes fall where evens out.
    constexpr int k_moments = 8, k_places = 10;
    double seen[k_moments] = {};
    for (int place = 0; place < k_places; ++place) {
        frame.view.position = {7.3 * place - 30.0, 1.7, 3.1 * place};
        lights[0].position = frame.view.position + DVec3{0.0, 25.0, 0.0};
        frame.lights = lights;
        frame.sky.snow = 0.0f;
        const std::vector<u8> bare = draw();
        GIANT_CHECK(bare.size() == usize{k_w} * k_h * 4);
        if (bare.size() != usize{k_w} * k_h * 4) return;
        // (Ground dim enough that a flake over it adds light.)
        long ground = 0;
        for (usize i = 0; i < bare.size(); i += 4) ground += bare[i] + bare[i + 1] + bare[i + 2];
        if (place == 0) std::printf("snow at the feet: bare ground %.1f of 255\n", static_cast<double>(ground) / (3.0 * k_w * k_h));
        GIANT_CHECK(ground < 96L * 3 * k_w * k_h);
        for (int moment = 0; moment < k_moments; ++moment) {
            frame.sky.time = 10.0 + 0.06 * moment;
            frame.sky.snow = 1.0f;
            const std::vector<u8> with = draw();
            GIANT_CHECK(renderer->last_stats().falling);
            GIANT_CHECK(with.size() == bare.size());
            if (with.size() != bare.size()) return;
            for (usize i = 0; i < with.size(); i += 4) {
                seen[moment] += std::max(with[i] + with[i + 1] + with[i + 2] - (bare[i] + bare[i + 1] + bare[i + 2]), 0);
            }
        }
    }
    double least = seen[0], most = seen[0];
    for (const double s : seen) {
        std::printf("snow at the feet: %.0f\n", s);
        least = std::min(least, s);
        most = std::max(most, s);
    }
    GIANT_CHECK(least > 0.0);
    // (The sheets' weights summed: 2 to 3 over a pass when a sheet met the ground whole, one
    // number now. What is left is the luck of the flakes.)
    GIANT_CHECK(most < least * 1.3);
    GIANT_CHECK(!device->device_lost());
    GIANT_CHECK(device->validation_errors() == 0);
    device->destroy(target);
}

GIANT_TEST("render: d3d12 snow in a gale looking straight up or down is not in rows: the smeared flakes lie as freely as calm ones") {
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
    // Night, a lamp at the eye: what falls shines against the dark.
    std::vector<LocalLight> lights(1);
    lights[0].position = {0.0, 2.0, 0.0};
    lights[0].range = 20.0f;
    lights[0].intensity = 40.0f;
    FrameInput frame = measured_frame();
    frame.settings.auto_exposure = false;
    frame.settings.bloom = false;
    frame.settings.gi = false;
    frame.settings.voxel_world = false;
    frame.settings.shadows = false;
    frame.settings.antialiasing = false;
    frame.settings.physical_sky = false;
    frame.settings.air_light = false;
    frame.settings.air_dust = 0.0f;
    frame.view.position = {0.0, 2.0, 0.0};
    frame.view.vertical_fov_degrees = 40.0f;
    frame.lighting.sun_direction = normalize_or_zero(Vec3{0.3f, -0.8f, 0.2f});
    frame.lighting.sun_light = {0.0f, 0.0f, 0.0f};
    frame.lighting.sky_light = {0.004f, 0.005f, 0.008f};
    frame.lighting.ground_light = {0.002f, 0.002f, 0.002f};
    frame.lighting.exposure = 4.0f;
    frame.lights = lights;
    frame.sky.on = true;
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
    // How unevenly what falls is shared out over the lines (the rows, and the columns; the more
    // uneven of the two) of the picture's middle, where only the level sheets draw, summed over
    // several moments: flakes pinned to the middles of their cells pile up on the same lines,
    // free ones fill every line alike.
    constexpr u32 k_from = 32, k_to = 96;
    const auto uneven = [&](float pitch, Vec3 wind) {
        frame.view.orientation = quat_from_axis_angle({1.0f, 0.0f, 0.0f}, degrees_to_radians(pitch));
        frame.sky.wind = wind;
        frame.sky.snow = 0.0f;
        const std::vector<u8> bare = draw();
        std::vector<double> rows(k_to - k_from, 0.0), columns(k_to - k_from, 0.0);
        if (bare.size() != usize{k_w} * k_h * 4) return -1.0;
        for (int moment = 0; moment < 8; ++moment) {
            frame.sky.time = 10.0 + 1.37 * moment;
            frame.sky.snow = 1.0f;
            const std::vector<u8> with = draw();
            GIANT_CHECK(renderer->last_stats().falling);
            GIANT_CHECK(with.size() == bare.size());
            if (with.size() != bare.size()) return -1.0;
            for (u32 y = k_from; y < k_to; ++y) {
                for (u32 x = k_from; x < k_to; ++x) {
                    const usize i = (usize{y} * k_w + x) * 4;
                    const int more = std::max(with[i] + with[i + 1] + with[i + 2] - bare[i] - bare[i + 1] - bare[i + 2], 0);
                    rows[y - k_from] += more;
                    columns[x - k_from] += more;
                }
            }
        }
        const auto spread = [](const std::vector<double>& lines) {
            double mean = 0.0;
            for (const double v : lines) mean += v;
            mean /= static_cast<double>(lines.size());
            double var = 0.0;
            for (const double v : lines) var += (v - mean) * (v - mean);
            return mean > 0.0 ? std::sqrt(var / static_cast<double>(lines.size())) / mean : -1.0;
        };
        return std::max(spread(rows), spread(columns));
    };
    // (The wind along the cells and at 45 degrees to them. In a model of the sheets the pinned
    // flakes came out about twice as uneven as calm ones, free ones 1.2 to 1.4 times.)
    for (const float pitch : {90.0f, -90.0f}) {
        const double calm = uneven(pitch, {0.0f, 0.0f, 0.0f});
        const double gale = uneven(pitch, {20.0f, 0.0f, 0.0f});
        const double aslant = uneven(pitch, {14.0f, 0.0f, 14.0f});
        std::printf("gale snow looking %s: lines uneven by %.3f calm, %.3f in a gale, %.3f in one aslant\n", pitch > 0.0f ? "up" : "down", calm,
                    gale, aslant);
        GIANT_CHECK(calm > 0.0 && gale > 0.0 && aslant > 0.0);
        GIANT_CHECK(gale < calm * 1.5 + 0.05);
        GIANT_CHECK(aslant < calm * 1.5 + 0.05);
    }
    GIANT_CHECK(!device->device_lost());
    GIANT_CHECK(device->validation_errors() == 0);
    device->destroy(target);
}

GIANT_TEST("render: d3d12 snowflakes keep their size in a middling wind: no slabs between a calm fall and a gale's streaks") {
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
    // Night, a lamp at the eye: what falls shines against the dark.
    std::vector<LocalLight> lights(1);
    lights[0].position = {0.0, 2.0, 0.0};
    lights[0].range = 20.0f;
    lights[0].intensity = 40.0f;
    FrameInput frame = measured_frame();
    frame.settings.auto_exposure = false;
    frame.settings.bloom = false;
    frame.settings.gi = false;
    frame.settings.voxel_world = false;
    frame.settings.shadows = false;
    frame.settings.antialiasing = false;
    frame.settings.physical_sky = false;
    frame.settings.air_light = false;
    frame.settings.air_dust = 0.0f;
    frame.view.position = {0.0, 2.0, 0.0};
    frame.view.vertical_fov_degrees = 40.0f;
    frame.lighting.sun_direction = normalize_or_zero(Vec3{0.3f, -0.8f, 0.2f});
    frame.lighting.sun_light = {0.0f, 0.0f, 0.0f};
    frame.lighting.sky_light = {0.004f, 0.005f, 0.008f};
    frame.lighting.ground_light = {0.002f, 0.002f, 0.002f};
    frame.lighting.exposure = 4.0f;
    frame.lights = lights;
    frame.sky.on = true;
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
    // The share of a level view that falling snow lights, over several moments.
    const auto lit = [&](float wind) {
        frame.sky.wind = {wind, 0.0f, 0.0f};
        frame.sky.snow = 0.0f;
        const std::vector<u8> bare = draw();
        if (bare.size() != usize{k_w} * k_h * 4) return -1.0;
        usize count = 0;
        constexpr int k_moments = 4;
        for (int moment = 0; moment < k_moments; ++moment) {
            frame.sky.time = 10.0 + 1.37 * moment;
            frame.sky.snow = 1.0f;
            const std::vector<u8> with = draw();
            GIANT_CHECK(renderer->last_stats().falling);
            GIANT_CHECK(with.size() == bare.size());
            if (with.size() != bare.size()) return -1.0;
            for (usize i = 0; i < with.size(); i += 4) {
                const int more = with[i] + with[i + 1] + with[i + 2] - bare[i] - bare[i + 1] - bare[i + 2];
                if (more > 9) ++count;
            }
        }
        return static_cast<double>(count) / (static_cast<double>(k_w) * k_h * k_moments);
    };
    const double calm = lit(0.0f), breeze = lit(12.0f), strong = lit(15.0f), gale = lit(22.0f);
    std::printf("  snow lights %.3f of the view calm, %.3f at 12 m/s, %.3f at 15, %.3f in a gale\n", calm, breeze, strong, gale);
    GIANT_CHECK(calm > 0.01);
    GIANT_CHECK(gale > calm); // (streaks four times a flake's length)
    // A flake on its way to being a streak covers no more than the streak does (blended by their
    // coordinates, the two shapes cancelled out: slabs seven times a flake's size at 12 m/s).
    GIANT_CHECK(breeze <= gale * 1.1);
    GIANT_CHECK(strong <= gale * 1.1);
    GIANT_CHECK(!device->device_lost());
    GIANT_CHECK(device->validation_errors() == 0);
    device->destroy(target);
}

GIANT_TEST("render: d3d12 rain and snow by day can be told from the sky behind them looking up") {
    rhi::DeviceDesc desc;
    desc.backend = rhi::Backend::d3d12;
    desc.software_adapter = true;
    desc.debug_layer = true;
    auto device = rhi::create_device(desc);
    if (device == nullptr) return; // not on Windows
    auto renderer = Renderer::create(*device);
    GIANT_CHECK(renderer != nullptr);
    if (renderer == nullptr) return;
    constexpr u32 k_w = 192, k_h = 128;
    rhi::TextureDesc target_desc;
    target_desc.width = k_w;
    target_desc.height = k_h;
    target_desc.format = rhi::Format::rgba8_srgb;
    target_desc.usage = rhi::TextureUsage::render_target;
    const rhi::TextureHandle target = device->create_texture(target_desc);
    // A grey day: no sun, no lamp, the sky's own light on the drops and the sky behind them.
    // (Drawn at the sky's own brightness, as they were, rain and snow could not be seen
    // against it from 45 degrees up: a PC look at noon.)
    FrameInput frame = measured_frame();
    frame.settings.auto_exposure = false;
    frame.settings.bloom = false;
    frame.settings.gi = false;
    frame.settings.voxel_world = false;
    frame.settings.shadows = false;
    frame.settings.antialiasing = false;
    frame.settings.physical_sky = false;
    frame.settings.air_light = false;
    frame.settings.air_dust = 0.0f;
    frame.view.position = {0.0, 2.0, 0.0};
    frame.view.vertical_fov_degrees = 60.0f;
    frame.lighting.sun_direction = normalize_or_zero(Vec3{0.3f, 0.8f, 0.2f}); // (towards the sun: day)
    frame.lighting.sun_light = {0.0f, 0.0f, 0.0f};
    // (The sky's light on the drops a little under the sky's own brightness as it is drawn
    // here, without the sun's light: 35 of 255, 0.017 in light. On the first run, at thirty
    // times that, the drops were far brighter than the sky and rightly drawn light.)
    frame.lighting.sky_light = {0.017f, 0.018f, 0.02f};
    frame.lighting.ground_light = {0.004f, 0.004f, 0.004f};
    frame.lighting.exposure = 1.0f;
    frame.sky.on = true;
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
    for (const bool snow : {false, true}) {
        for (const float pitch : {45.0f, 80.0f}) {
            frame.view.orientation = quat_from_axis_angle({1.0f, 0.0f, 0.0f}, degrees_to_radians(pitch));
            long changed = 0, darker = 0, pixels = 0, sky = 0;
            for (const double time : {10.0, 11.3, 12.7}) {
                frame.sky.time = time;
                frame.sky.snow = snow ? 1.0f : 0.0f;
                frame.sky.rain = snow ? 0.0f : 1.0f;
                const std::vector<u8> with = draw();
                GIANT_CHECK(renderer->last_stats().falling);
                frame.sky.snow = 0.0f;
                frame.sky.rain = 0.0f;
                const std::vector<u8> bare = draw();
                GIANT_CHECK(with.size() == usize{k_w} * k_h * 4 && bare.size() == with.size());
                if (with.size() != usize{k_w} * k_h * 4 || bare.size() != with.size()) return;
                for (usize i = 0; i + 3 < with.size(); i += 4) {
                    const int d = with[i] + with[i + 1] + with[i + 2] - bare[i] - bare[i + 1] - bare[i + 2];
                    changed += std::abs(d);
                    darker += d < -8 ? 1 : 0;
                    sky += bare[i] + bare[i + 1] + bare[i + 2];
                    ++pixels;
                }
            }
            const double a_pixel = static_cast<double>(changed) / static_cast<double>(std::max(pixels, 1L));
            std::printf("%s by day looking %.0f up: %.3f a pixel off the sky's %.1f, %ld of %ld pixels plainly darker\n",
                        snow ? "snow" : "rain", static_cast<double>(pitch), a_pixel,
                        static_cast<double>(sky) / static_cast<double>(std::max(pixels, 1L)), darker, pixels);
            GIANT_CHECK(a_pixel > 0.05); // seen (darker or lighter than the sky)
            // (Rain: plainly darker pixels. Drawn in its own light, a little under the sky's, as
            // it was, no pixel was this much darker: its streaks cover a sixth of a pixel.)
            // (Snow straight overhead too: flakes seen from under, their shaded side, grey
            // against the sky. Under a pixel across and at the sky's brightness, they were lost.)
            if (!snow || pitch > 60.0f) {
                GIANT_CHECK(darker > 20);
            }
        }
    }
    GIANT_CHECK(!device->device_lost());
    GIANT_CHECK(device->validation_errors() == 0);
    device->destroy(target);
}

GIANT_TEST("render: d3d12 after rain the flat ground holds mirror puddles that grow as it gets wetter") {
    rhi::DeviceDesc desc;
    desc.backend = rhi::Backend::d3d12;
    desc.software_adapter = true;
    desc.debug_layer = true;
    auto device = rhi::create_device(desc);
    if (device == nullptr) return; // not on Windows
    auto renderer = Renderer::create(*device);
    GIANT_CHECK(renderer != nullptr);
    if (renderer == nullptr) return;
    constexpr u32 k_w = 192, k_h = 128; // (the near pools a few pixels each)
    rhi::TextureDesc target_desc;
    target_desc.width = k_w;
    target_desc.height = k_h;
    target_desc.format = rhi::Format::rgba8_srgb;
    target_desc.usage = rhi::TextureUsage::render_target;
    const rhi::TextureHandle target = device->create_texture(target_desc);
    // Dark rough ground to the horizon, seen from eye height looking a little down: in the
    // band just under the horizon (a skimming view, where water mirrors most) the puddles'
    // mirror shows the bright sky over it, which the screen shows too.
    std::vector<Instance> instances(1);
    instances[0].mesh = renderer->builtin(BuiltinMesh::plane);
    instances[0].scale = {400.0f, 1.0f, 400.0f};
    instances[0].always_mesh = true;
    std::vector<Material> materials(1);
    materials[0].base_color = {0.12f, 0.12f, 0.12f};
    materials[0].roughness = 0.85f;
    FrameInput frame = measured_frame();
    frame.settings.auto_exposure = false;
    frame.settings.bloom = false;
    frame.settings.gi = false;
    frame.settings.voxel_world = false;
    frame.settings.shadows = false;
    frame.settings.antialiasing = false;
    frame.settings.physical_sky = false;
    frame.view.position = {36.0, 1.7, 28.0};
    frame.view.orientation = quat_from_axis_angle({1.0f, 0.0f, 0.0f}, degrees_to_radians(-12.0f));
    frame.view.vertical_fov_degrees = 50.0f;
    frame.instances = instances;
    frame.materials = materials;
    frame.lighting.sun_direction = normalize_or_zero(Vec3{0.5f, 0.4f, 0.6f});
    frame.lighting.sun_light = {2.0f, 1.9f, 1.8f};
    frame.lighting.sky_light = {0.5f, 0.6f, 0.8f};
    frame.lighting.ground_light = {0.1f, 0.1f, 0.1f};
    frame.sky.on = true;
    frame.sky.sun_top = {3.0f, 3.0f, 3.0f};
    const auto draw = [&](float wet) {
        frame.sky.wetness = wet;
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
    const auto dry = draw(0.0f);
    // The near ground (rows 64 to 120: 8 m off to 3 m, a pixel a quarter of a metre and
    // less; the horizon is at about row 33). Damp ground (0.3: its film of water whole, no
    // puddles yet) is one even sheen; wetter, the pools stand out of it (darker ground
    // under a sharper mirror), counted as the pixels that differ from the damp ground's by
    // a margin. The far ground (rows 38 to 50) has their share blended in: no sheet of mirror.
    constexpr u32 k_from = 64, k_to = 120, k_far_from = 38, k_far_to = 50;
    const auto at = [](const std::vector<u8>& p, u32 x, u32 y) {
        const usize i = (static_cast<usize>(y) * k_w + x) * 4;
        return i + 2 < p.size() ? p[i] + p[i + 1] + p[i + 2] : 0;
    };
    const auto damp = draw(0.3f);
    const auto wet = draw(0.7f);
    const auto soaked = draw(1.0f);
    const auto pools = [&](const std::vector<u8>& p, u32 from, u32 to) {
        int n = 0;
        for (u32 y = from; y <= to; ++y)
            for (u32 x = 0; x < k_w; ++x) n += std::abs(at(p, x, y) - at(damp, x, y)) > 20 ? 1 : 0;
        return n;
    };
    const auto mean = [&](const std::vector<u8>& p) {
        int sum = 0;
        for (u32 y = k_from; y <= k_to; ++y)
            for (u32 x = 0; x < k_w; ++x) sum += at(p, x, y);
        return sum / static_cast<int>(k_w * (k_to - k_from + 1));
    };
    const auto far_mean = [&](const std::vector<u8>& p) {
        int sum = 0;
        for (u32 y = k_far_from; y <= k_far_to; ++y)
            for (u32 x = 0; x < k_w; ++x) sum += at(p, x, y);
        return sum / static_cast<int>(k_w * (k_far_to - k_far_from + 1));
    };
    const int band = static_cast<int>(k_w * (k_to - k_from + 1));
    const int far_band = static_cast<int>(k_w * (k_far_to - k_far_from + 1));
    std::printf("puddles: near mean dry %d, damp %d, wet %d, soaked %d; pool pixels wet %d, soaked %d of %d; far soaked %d of %d, "
                "far mean damp %d, soaked %d\n",
                mean(dry), mean(damp), mean(wet), mean(soaked), pools(wet, k_from, k_to), pools(soaked, k_from, k_to), band,
                pools(soaked, k_far_from, k_far_to), far_band, far_mean(damp), far_mean(soaked));
    // (Measured on WARP at the first try: wet 30 pool pixels, soaked 827 of 10944: at 0.7 the
    // first pools are a few pixels, soaked about a thirteenth of the ground.)
    GIANT_CHECK(std::abs(mean(damp) - mean(dry)) >= 3);                          // the film shows (darker ground, a sheen)
    GIANT_CHECK(pools(wet, k_from, k_to) >= 10);                                  // wet: the first pools
    GIANT_CHECK(pools(soaked, k_from, k_to) > band / 50);                         // soaked: pools over a good part of it
    GIANT_CHECK(pools(soaked, k_from, k_to) > pools(wet, k_from, k_to) * 3 / 2);  // they spread as it gets wetter
    GIANT_CHECK(pools(soaked, k_from, k_to) < band * 2 / 5);                      // separate pools, never the road one sheet
    // Far off the pools' share is blended in (most pixels change a little), but the ground
    // is no sheet of mirror: on the whole it stays near the damp ground's brightness.
    GIANT_CHECK(std::abs(far_mean(soaked) - far_mean(damp)) < 120);
    // From straight above, where the water mirrors next to nothing, a puddle shows its bed:
    // about as dark as the wet ground round it, never a black hole in the road (its bed at
    // 0.45 of the wet ground's colour drew at about seven tenths of its brightness).
    frame.view.position = {36.0, 6.0, 28.0};
    frame.view.orientation = quat_from_axis_angle({1.0f, 0.0f, 0.0f}, degrees_to_radians(-89.0f));
    const auto damp_down = draw(0.3f);
    const auto soaked_down = draw(1.0f);
    // (Against the damp ground's median: the sun's broad sheen on it lifts a corner's mean.)
    std::vector<int> damp_levels;
    damp_levels.reserve(k_w * k_h);
    for (u32 y = 0; y < k_h; ++y)
        for (u32 x = 0; x < k_w; ++x) damp_levels.push_back(at(damp_down, x, y));
    std::nth_element(damp_levels.begin(), damp_levels.begin() + static_cast<std::ptrdiff_t>(damp_levels.size() / 2), damp_levels.end());
    const int damp_level = damp_levels[damp_levels.size() / 2];
    int differ = 0, holes = 0;
    for (u32 y = 0; y < k_h; ++y) {
        for (u32 x = 0; x < k_w; ++x) {
            differ += std::abs(at(soaked_down, x, y) - at(damp_down, x, y)) > 4 ? 1 : 0;
            holes += at(soaked_down, x, y) * 100 < damp_level * 75 ? 1 : 0;
        }
    }
    std::printf("puddles from above: damp ground %d, %d pixels differ soaked, %d of them under three quarters of it\n", damp_level,
                differ, holes);
    GIANT_CHECK(damp_level > 30);
    GIANT_CHECK(differ > 50); // (the pools are there)
    GIANT_CHECK(holes == 0);
    GIANT_CHECK(!device->device_lost());
    GIANT_CHECK(device->validation_errors() == 0);
    device->destroy(target);
}

GIANT_TEST("render: d3d12 on a road rain gathers in its tracks, sides and holes, freezes there, and snow is packed where wheels run") {
    rhi::DeviceDesc desc;
    desc.backend = rhi::Backend::d3d12;
    desc.software_adapter = true;
    desc.debug_layer = true;
    auto device = rhi::create_device(desc);
    if (device == nullptr) return; // not on Windows
    auto renderer = Renderer::create(*device);
    GIANT_CHECK(renderer != nullptr);
    if (renderer == nullptr) return;
    constexpr u32 k_w = 192, k_h = 128;
    rhi::TextureDesc target_desc;
    target_desc.width = k_w;
    target_desc.height = k_h;
    target_desc.format = rhi::Format::rgba8_srgb;
    target_desc.usage = rhi::TextureUsage::render_target;
    const rhi::TextureHandle target = device->create_texture(target_desc);
    // A road 8 m wide along z (two lanes: wheels 1.2 m and 2.8 m from its middle), a repeat of its
    // texture 4 m, seen from 7.5 m straight above: a pixel is 5.5 cm.
    constexpr float k_side = 4.0f;
    constexpr double k_height = 7.5;
    geometry::TriangleMesh slab;
    for (const float z : {-40.0f, 40.0f}) {
        for (const float x : {-k_side, k_side}) {
            geometry::Vertex v;
            v.position = {x, 0.0f, z};
            v.normal = {0.0f, 1.0f, 0.0f};
            v.uv = {x * 0.25f, z * 0.25f};
            slab.vertices.push_back(v);
        }
    }
    slab.indices = {0, 2, 1, 1, 2, 3};
    geometry::ClusterMesh road = geometry::build_clusters(slab);
    road.grow.assign(road.vertices.size(), geometry::pack_laid(k_side, false));
    const MeshId mesh = renderer->add_mesh(road);
    GIANT_CHECK(mesh != k_no_mesh);
    std::vector<Instance> instances(1);
    instances[0].mesh = mesh;
    instances[0].laid = true;
    instances[0].always_mesh = true;
    std::vector<Material> materials(1);
    materials[0].base_color = {0.12f, 0.12f, 0.12f};
    materials[0].roughness = 0.85f;
    materials[0].road_repeat = 4.0f;
    FrameInput frame = measured_frame();
    frame.settings.auto_exposure = false;
    frame.settings.bloom = false;
    frame.settings.gi = false;
    frame.settings.voxel_world = false;
    frame.settings.shadows = false;
    frame.settings.antialiasing = false;
    frame.settings.physical_sky = false;
    frame.settings.tone_mapper = ToneMapper::linear;
    frame.view.position = {0.0, k_height, 0.0};
    frame.view.orientation = quat_from_axis_angle({1.0f, 0.0f, 0.0f}, -1.5707963f);
    frame.view.vertical_fov_degrees = 50.0f;
    frame.instances = instances;
    frame.materials = materials;
    frame.lighting.sun_direction = normalize_or_zero(Vec3{0.0f, 0.5f, 0.8f});
    frame.lighting.sun_light = {1.0f, 1.0f, 1.0f};
    frame.lighting.sky_light = {0.3f, 0.3f, 0.3f};
    frame.lighting.ground_light = {0.1f, 0.1f, 0.1f};
    frame.sky.on = true;
    const auto draw = [&](float wet, float snow, float ice, float puddles, float tracks) {
        frame.sky.wetness = wet;
        frame.sky.snow_cover = snow;
        frame.sky.ice = ice;
        materials[0].road_puddles = puddles;
        materials[0].road_tracks = tracks;
        for (int i = 0; i < 4; ++i) {
            rhi::CommandList* cmd = device->begin_frame(nullptr);
            GIANT_CHECK(cmd != nullptr);
            if (cmd != nullptr) {
                renderer->render(*cmd, target, frame);
                device->end_frame();
            }
        }
        device->wait_idle();
        auto pixels = device->read_texture(target);
        GIANT_CHECK(pixels.size() == usize{k_w} * k_h * 4);
        pixels.resize(usize{k_w} * k_h * 4);
        return pixels;
    };
    const auto level = [&](const std::vector<u8>& p, u32 x, u32 y) {
        const usize i = (usize{y} * k_w + x) * 4;
        return int{p[i]} + int{p[i + 1]} + int{p[i + 2]};
    };
    // Metres from the road's middle at a column, and the mean over the columns `from` to `to` of it.
    const double metre = 2.0 * k_height * std::tan(degrees_to_radians(25.0f)) / k_h;
    const auto over = [&](double from, double to, const auto& value) {
        double sum = 0.0;
        int n = 0;
        for (u32 x = 0; x < k_w; ++x) {
            const double off = std::abs((static_cast<double>(x) + 0.5 - 0.5 * k_w) * metre);
            if (off < from || off > to) continue;
            for (u32 y = 0; y < k_h; ++y) {
                sum += value(x, y);
                ++n;
            }
        }
        return n > 0 ? sum / n : 0.0;
    };
    // Snow. Deep, the four tracks are only pressed: a little darker than between them, nearly white.
    // Light, they are worn to the road, in streaks along it (not blots). With no tracks, even.
    const auto shade_of = [&](const std::vector<u8>& p) { return [&p, &level](u32 x, u32 y) { return level(p, x, y); }; };
    const auto in_tracks_of = [&](const std::vector<u8>& p) {
        return 0.5 * (over(1.1, 1.3, shade_of(p)) + over(2.7, 2.9, shade_of(p)));
    };
    const auto between_of = [&](const std::vector<u8>& p) {
        return 0.5 * (over(0.0, 0.3, shade_of(p)) + over(1.9, 2.1, shade_of(p)));
    };
    const auto deep = draw(0.0f, 0.9f, 0.0f, 1.0f, 1.0f);
    const auto untouched = draw(0.0f, 0.9f, 0.0f, 1.0f, 0.0f);
    const auto light = draw(0.0f, 0.35f, 0.0f, 1.0f, 1.0f);
    std::printf("road snow: deep: tracks %.0f, between %.0f, no tracks there %.0f; light: tracks %.0f, between %.0f\n",
                in_tracks_of(deep), between_of(deep), in_tracks_of(untouched), in_tracks_of(light), between_of(light));
    GIANT_CHECK(in_tracks_of(deep) < between_of(deep) * 0.97 && in_tracks_of(deep) > between_of(deep) * 0.7);
    GIANT_CHECK(std::abs(in_tracks_of(untouched) - between_of(deep)) < between_of(deep) * 0.08);
    GIANT_CHECK(in_tracks_of(light) < between_of(light) * 0.85);
    // (How much a track changes a third of a metre further along it, beside what sets it off from the snow.)
    const double broken = over(1.1, 1.3, [&](u32 x, u32 y) { return std::abs(level(light, x, y) - level(light, x, y + 6 < k_h ? y + 6 : y - 6)); });
    std::printf("road snow: a track changes by %.1f along it\n", broken);
    GIANT_CHECK(broken < 0.1 * (between_of(light) - in_tracks_of(light))); // (round blots: about 0.2)
    // Seen low along a road of many rows of points, an edge pixel's other triangles lie on the road where
    // the pixel does: its tracks look the same with multisampling as without (pale ticks crossed them).
    {
        geometry::TriangleMesh rows;
        for (int r = 0; r <= 40; ++r) {
            for (int c = 0; c <= 4; ++c) {
                geometry::Vertex v;
                v.position = {(static_cast<float>(c) - 2.0f) * 2.0f, 0.0f, (static_cast<float>(r) - 20.0f) * 2.0f};
                v.normal = {0.0f, 1.0f, 0.0f};
                v.uv = {v.position.x * 0.25f, v.position.z * 0.25f};
                rows.vertices.push_back(v);
            }
        }
        for (u32 r = 0; r < 40; ++r) {
            for (u32 c = 0; c < 4; ++c) {
                const u32 k = r * 5 + c;
                rows.indices.insert(rows.indices.end(), {k, k + 5, k + 1, k + 1, k + 5, k + 6});
            }
        }
        geometry::ClusterMesh in_rows = geometry::build_clusters(rows);
        in_rows.grow.assign(in_rows.vertices.size(), geometry::pack_laid(k_side, false));
        const View above = frame.view;
        instances[0].mesh = renderer->add_mesh(in_rows);
        GIANT_CHECK(instances[0].mesh != k_no_mesh);
        frame.view.position = {0.0, 1.7, 36.0};
        frame.view.orientation = quat_from_axis_angle({1.0f, 0.0f, 0.0f}, -0.12f);
        frame.view.vertical_fov_degrees = 20.0f;
        for (const float snow : {0.35f, 0.9f}) {
            frame.settings.multisampling = false;
            const auto plain = draw(0.0f, snow, 0.0f, 0.0f, 1.0f);
            frame.settings.multisampling = true;
            const auto sampled = draw(0.0f, snow, 0.0f, 0.0f, 1.0f);
            // (Paler than the brightest beside it without: a tick, not a softened side of a track.)
            int ticks = 0;
            for (u32 y = k_h / 5; y + 1 < k_h; ++y) { // (from some 100 m off, metres of road a pixel, to right below)
                for (u32 x = 1; x + 1 < k_w; ++x) {
                    int brightest = 0;
                    for (u32 q = y - 1; q <= y + 1; ++q) {
                        for (u32 w = x - 1; w <= x + 1; ++w) brightest = std::max(brightest, level(plain, w, q));
                    }
                    ticks += level(sampled, x, y) > brightest + 12 ? 1 : 0;
                }
            }
            std::printf("road rows: snow %.2f: %d pale ticks with multisampling\n", static_cast<double>(snow), ticks);
            GIANT_CHECK(ticks < (snow < 0.5f ? 16 : 5)); // (9 and 0; 23 and 9 with the texture coordinates of a pixel off its triangle)
        }
        frame.view = above;
        instances[0].mesh = mesh;
    }
    // A tyre's print close up, the sun along the road: the same road with its texture run the other way along
    // it, and the sun from the other end, is the mirrored picture (its cuts were lit from the wrong end on
    // a mesh whose +v lies on +u's other side, as a road's own does).
    {
        const View above = frame.view;
        const Vec3 sun = frame.lighting.sun_direction;
        geometry::TriangleMesh turned = slab;
        for (geometry::Vertex& v : turned.vertices) v.uv.v = -v.uv.v;
        geometry::generate_tangents(turned);
        geometry::ClusterMesh turned_road = geometry::build_clusters(turned);
        turned_road.grow.assign(turned_road.vertices.size(), geometry::pack_laid(k_side, false));
        const MeshId turned_mesh = renderer->add_mesh(turned_road);
        GIANT_CHECK(turned_mesh != k_no_mesh);
        frame.view.position = {1.2, 0.7, 0.0};
        const auto print = draw(0.0f, 1.0f, 0.0f, 0.0f, 1.0f);
        instances[0].mesh = turned_mesh;
        const auto wrong_end = draw(0.0f, 1.0f, 0.0f, 0.0f, 1.0f);
        frame.lighting.sun_direction = {sun.x, sun.y, -sun.z};
        const auto mirrored = draw(0.0f, 1.0f, 0.0f, 0.0f, 1.0f);
        const auto apart = [&](const std::vector<u8>& other) {
            long sum = 0;
            for (u32 y = 0; y < k_h; ++y) {
                for (u32 x = 0; x < k_w; ++x) sum += std::abs(level(print, x, y) - level(other, x, k_h - 1 - y));
            }
            return static_cast<double>(sum) / (k_w * k_h);
        };
        const double same = apart(mirrored), lit_wrong = apart(wrong_end);
        std::printf("tyre print: %.2f from its mirrored picture, %.2f lit from the other end\n", same, lit_wrong);
        GIANT_CHECK(lit_wrong > 1.0 && same * 4.0 < lit_wrong);
        frame.view = above;
        frame.lighting.sun_direction = sun;
        instances[0].mesh = mesh;
    }
    // Rain, just before level ground has any puddle (the same road with no section to gather it): water
    // stands along its sides and in its tracks, none on its crown.
    const auto gathered = draw(0.34f, 0.0f, 0.0f, 2.0f, 1.0f);
    const auto level_road = draw(0.34f, 0.0f, 0.0f, 0.0f, 1.0f);
    const auto more = [&](u32 x, u32 y) { return std::abs(level(gathered, x, y) - level(level_road, x, y)) > 4 ? 1.0 : 0.0; };
    const double sides = over(3.4, 3.8, more), in_tracks = 0.5 * (over(1.1, 1.3, more) + over(2.7, 2.9, more)), crown = over(0.0, 0.4, more);
    std::printf("road rain: share changed by its section: sides %.3f, tracks %.3f, crown %.3f\n", sides, in_tracks, crown);
    // (By the shader's own numbers: about 0.48, 0.25 and 0.)
    GIANT_CHECK(sides > 0.2 && in_tracks > 0.08 && crown < 0.02);
    // A hole holds water while the road round it has none (a little wet), seen as it freezes: pale
    // ice in the hole, and nothing changed on the road.
    std::vector<Decal> decals(1);
    decals[0].position = {0.0, 0.0, 0.0};
    decals[0].size = {2.0f, 1.0f, 2.0f};
    decals[0].shape = DecalShape::disc;
    decals[0].base_color = {0.05f, 0.05f, 0.05f};
    decals[0].softness = 0.3f;
    decals[0].depth = 0.12f;
    frame.decals = decals;
    const auto pool = draw(0.25f, 0.0f, 0.0f, 0.0f, 1.0f);
    const auto frozen = draw(0.25f, 0.0f, 1.0f, 0.0f, 1.0f);
    int iced = 0, elsewhere = 0;
    for (u32 y = 0; y < k_h; ++y) {
        for (u32 x = 0; x < k_w; ++x) {
            const double dx = (x + 0.5 - 0.5 * k_w) * metre, dy = (y + 0.5 - 0.5 * k_h) * metre;
            const double r = std::sqrt(dx * dx + dy * dy);
            const bool paler = level(frozen, x, y) > level(pool, x, y) + 20;
            iced += r < 0.6 && paler ? 1 : 0;
            elsewhere += r > 1.3 && std::abs(level(frozen, x, y) - level(pool, x, y)) > 4 ? 1 : 0;
        }
    }
    const int hole_pixels = static_cast<int>(3.14159 * 0.36 / (metre * metre));
    std::printf("road hole: iced %d of %d, on the road %d\n", iced, hole_pixels, elsewhere);
    GIANT_CHECK(iced > hole_pixels / 2);
    GIANT_CHECK(elsewhere < 20);
    // From so high that a pixel is a metre across, a broad deep hole in dry ground holds none (a dusting of
    // snow keeps the weather on): nothing there to freeze. Damp, it does.
    {
        const View near_view = frame.view;
        frame.view.position.y = 137.0;
        decals[0].size = {7.0f, 1.0f, 7.0f};
        decals[0].depth = 0.15f;
        const auto freezes = [&](float wet) {
            const auto thawed = draw(wet, 0.001f, 0.0f, 0.0f, 0.0f);
            const auto iced_over = draw(wet, 0.001f, 1.0f, 0.0f, 0.0f);
            int most = 0;
            for (u32 y = 0; y < k_h; ++y) {
                for (u32 x = 0; x < k_w; ++x) most = std::max(most, std::abs(level(iced_over, x, y) - level(thawed, x, y)));
            }
            return most;
        };
        const int dry_hole = freezes(0.0f), damp_hole = freezes(0.3f);
        std::printf("road hole from high up: ice changes it by %d when dry, %d when damp\n", dry_hole, damp_hole);
        GIANT_CHECK(dry_hole <= 3 && damp_hole > 15);
        decals[0].size = {2.0f, 1.0f, 2.0f};
        frame.view = near_view;
    }
    // A hole with steep walls, seen shallowly towards the sun, where only its far wall shows, in its own
    // shade: dark on the bare road, and buried in deep snow (it stayed a black speck there).
    const View above = frame.view;
    decals[0].depth = 0.18f;
    decals[0].softness = 0.15f;
    frame.view.position = {0.0, 1.5, -7.0};
    frame.view.orientation = quat_from_axis_angle({0.0f, 1.0f, 0.0f}, 3.1415927f) * quat_from_axis_angle({1.0f, 0.0f, 0.0f}, -0.21f);
    frame.view.vertical_fov_degrees = 25.0f;
    long shade = 0; // how much darker the hole made the picture, all told
    const auto darker = [&](float wet, float snow) {
        frame.decals = decals;
        const auto holed = draw(wet, snow, 0.0f, 0.0f, 0.0f);
        frame.decals = {};
        const auto whole = draw(wet, snow, 0.0f, 0.0f, 0.0f);
        int n = 0;
        shade = 0;
        for (u32 y = 0; y < k_h; ++y) {
            for (u32 x = 0; x < k_w; ++x) {
                n += level(holed, x, y) * 10 < level(whole, x, y) * 7 ? 1 : 0;
                shade += std::max(level(whole, x, y) - level(holed, x, y), 0);
            }
        }
        return n;
    };
    // (The same where the snow fell on soaked ground, the hole full of water.)
    const int bare_dark = darker(0.0f, 0.0f), buried_dark = darker(0.0f, 1.0f), soaked_dark = darker(1.0f, 1.0f);
    frame.view = above;
    // A crater 2 m deep the snow only lines: its walls still shade its floor.
    decals[0].depth = 2.0f;
    const int crater_dark = darker(0.0f, 1.0f);
    std::printf("road hole seen shallowly: dark on the bare road %d pixels, under deep snow %d, on soaked ground %d; a crater from above %d, %ld darker\n",
                bare_dark, buried_dark, soaked_dark, crater_dark, shade);
    GIANT_CHECK(bare_dark > 100);
    GIANT_CHECK(buried_dark < 5 && soaked_dark < 5);
    GIANT_CHECK(crater_dark > 100 && shade > 145'000); // (164,564; 126,354 with its floor in the sun, as if filled)
    // A ground layer that turns to mud (seen in place of the road, level ground under 0.35 wet: no
    // puddles): darker than the same ground only wetted, not when dry or frozen, nor where a layer
    // muddy only where it is painted is not.
    frame.decals = {};
    materials.assign(1, Material{});
    materials[0].terrain = true;
    frame.materials = materials;
    instances[0] = Instance{};
    instances[0].mesh = renderer->builtin(BuiltinMesh::plane);
    instances[0].scale = {200.0f, 1.0f, 200.0f};
    std::vector<TerrainLayer> layers(1);
    layers[0].base_color = {0.4f, 0.4f, 0.4f};
    layers[0].roughness = 0.9f;
    frame.terrain_layers = layers;
    const auto ground = [&](float wet, float ice, float mud, bool painted) {
        layers[0].mud = mud;
        layers[0].mud_painted = painted;
        return over(0.0, 4.0, shade_of(draw(wet, 0.0f, ice, 1.0f, 1.0f)));
    };
    const double wetted = ground(0.34f, 0.0f, 0.0f, false), muddy = ground(0.34f, 0.0f, 1.0f, false);
    const double unpainted = ground(0.34f, 0.0f, 1.0f, true), firm = ground(0.34f, 1.0f, 1.0f, false);
    const double dry = ground(0.0f, 0.0f, 0.0f, false), dry_soil = ground(0.0f, 0.0f, 1.0f, false);
    std::printf("mud: wetted %.0f, muddy %.0f, unpainted %.0f, frozen %.0f, dry %.0f and %.0f\n", wetted, muddy, unpainted, firm, dry, dry_soil);
    GIANT_CHECK(muddy < wetted * 0.95);
    GIANT_CHECK(std::abs(unpainted - wetted) < 2.0 && std::abs(firm - wetted) < 2.0 && std::abs(dry_soil - dry) < 2.0);
    GIANT_CHECK(!device->device_lost());
    GIANT_CHECK(device->validation_errors() == 0);
    device->destroy(target);
}

GIANT_TEST("render: d3d12 a picture of a road lies on it as a tile of the same road does, bumps too, and its lines stop where a road crosses") {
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
    constexpr float k_side = 8.0f, k_repeat = 16.0f; // half the road's width; metres a uv repeat
    constexpr float k_long = 20.0f;                  // metres of road a picture covers along it (not a repeat)
    rhi::TextureDesc target_desc;
    target_desc.width = k_w;
    target_desc.height = k_h;
    target_desc.format = rhi::Format::rgba8_srgb;
    target_desc.usage = rhi::TextureUsage::render_target;
    const rhi::TextureHandle target = device->create_texture(target_desc);
    geometry::TriangleMesh slab;
    for (const float z : {-40.0f, 40.0f}) {
        for (const float x : {-k_side, k_side}) {
            geometry::Vertex v;
            v.position = {x, 0.0f, z};
            v.normal = {0.0f, 1.0f, 0.0f};
            v.uv = {x / k_repeat, z / k_repeat};
            slab.vertices.push_back(v);
        }
    }
    slab.indices = {0, 2, 1, 1, 2, 3};
    geometry::generate_tangents(slab);
    const auto road_mesh = [&](bool left, bool right) {
        geometry::ClusterMesh road = geometry::build_clusters(slab);
        road.grow.assign(road.vertices.size(), geometry::pack_laid(k_side, left ? 1.0f : 0.0f, right ? 1.0f : 0.0f));
        const MeshId id = renderer->add_mesh(road);
        GIANT_CHECK(id != k_no_mesh);
        return id;
    };
    const MeshId open = road_mesh(false, false), crossed = road_mesh(true, true), joined = road_mesh(false, true);
    // The road as it should look `x` metres right of its middle and `z` along it: grey, a line in its middle and one
    // each side, brown verges, and a blue mark along part of it. `lopsided`: and a green mark on its right alone.
    const auto color = [](float x, float z, bool lopsided) {
        const float off = std::abs(x);
        if (lopsided && x > 1.5f && x < 3.0f && z > 10.0f && z < 13.0f) return Vec3{0.1f, 0.8f, 0.1f};
        if (off < 0.4f || (off > 4.6f && off < 5.2f)) return Vec3{0.95f, 0.95f, 0.95f};
        if (off > 5.7f) return Vec3{0.6f, 0.35f, 0.1f};
        if (off > 1.5f && off < 3.0f && z > 3.0f && z < 6.0f) return Vec3{0.1f, 0.1f, 0.9f};
        return Vec3{0.4f, 0.4f, 0.4f};
    };
    // Its bumps: how its surface leans right and along, the same on both sides but mirrored.
    const auto lean = [](float x, float z) {
        const float off = std::abs(x);
        const float out = off > 1.0f && off < 4.0f ? 0.5f : 0.0f;
        return Vec3{x < 0.0f ? -out : out, z > 7.0f && z < 12.0f ? 0.4f : 0.0f, 0.0f};
    };
    // (Every image has 8 texels a metre, so what is told apart is where things lie, not how fine an image is.)
    struct Size {
        u32 w, h;
    };
    constexpr u32 k_across = 128, k_along = 160;
    const auto texture = [&](Size size, const auto& texel, rhi::Format format = rhi::Format::rgba8_unorm) {
        const auto [w, h] = size;
        std::vector<u8> texels(usize{w} * h * 4, 255);
        for (u32 r = 0; r < h; ++r) {
            for (u32 c = 0; c < w; ++c) {
                const Vec3 v = texel((static_cast<float>(c) + 0.5f) / static_cast<float>(w), (static_cast<float>(r) + 0.5f) / static_cast<float>(h));
                u8* t = &texels[(usize{r} * w + c) * 4];
                t[0] = static_cast<u8>(v.x * 255.0f + 0.5f);
                t[1] = static_cast<u8>(v.y * 255.0f + 0.5f);
                t[2] = static_cast<u8>(v.z * 255.0f + 0.5f);
            }
        }
        const TextureId id = renderer->add_texture(material_desc(w, h, format), texels);
        GIANT_CHECK(id != k_no_texture);
        return id;
    };
    const auto picture = [&](Size size, const auto& texel) { return texture(size, texel, rhi::Format::rgba8_srgb); }; // (colours)
    // (A normal map's red leans right in its image and its green up it.)
    const auto normal = [](float right, float up) { return Vec3{0.5f + 0.5f * right, 0.5f + 0.5f * up, 1.0f}; };
    // As a tile: u from the road's middle on, round to its left.
    const auto of_tile = [&](float u) { return u < 0.5f ? u * k_repeat : (u - 1.0f) * k_repeat; };
    struct Maps {
        TextureId color, bumps;
        Material::RoadImage how;
    };
    const auto tile = [&](bool lopsided) {
        return Maps{picture(Size{k_across, k_across}, [&](float u, float v) { return color(of_tile(u), v * k_repeat, lopsided); }),
                    texture(Size{k_across, k_across}, [&](float u, float v) { const Vec3 l = lean(of_tile(u), v * k_repeat); return normal(l.x, -l.y); }), {}};
    };
    const Maps tiled = tile(false), tiled_lopsided = tile(true);
    // Half of it, running left to right, its middle at the top; the same upside down; running up.
    const float bare0 = 0.6f / k_side, bare1 = 4.4f / k_side;
    const Maps half_turned{picture(Size{k_along, k_across / 2}, [&](float u, float v) { return color(v * k_side, u * k_long, false); }),
                           texture(Size{k_along, k_across / 2}, [&](float u, float v) { const Vec3 l = lean(v * k_side, u * k_long); return normal(l.y, -l.x); }),
                           {true, true, true, k_long, 0.0f, 1.0f, bare0, bare1}};
    const Maps half_flipped{picture(Size{k_along, k_across / 2}, [&](float u, float v) { return color((1.0f - v) * k_side, u * k_long, false); }),
                            texture(Size{k_along, k_across / 2}, [&](float u, float v) { const Vec3 l = lean((1.0f - v) * k_side, u * k_long); return normal(l.y, l.x); }),
                            {true, true, true, k_long, 1.0f, 0.0f, 1.0f - bare1, 1.0f - bare0}};
    const Maps half_up{picture(Size{k_across / 2, k_along}, [&](float u, float v) { return color(u * k_side, v * k_long, false); }),
                       texture(Size{k_across / 2, k_along}, [&](float u, float v) { const Vec3 l = lean(u * k_side, v * k_long); return normal(l.x, -l.y); }),
                       {true, true, false, k_long, 0.0f, 1.0f, bare0, bare1}};
    // All of it, up and lying; and in the middle half of its image alone.
    const auto whole_x = [&](float a) { return (a * 2.0f - 1.0f) * k_side; };
    const float lane0 = 0.5f + 0.5f * bare0, lane1 = 0.5f + 0.5f * bare1;
    const Maps whole_up{picture(Size{k_across, k_along}, [&](float u, float v) { return color(whole_x(u), v * k_long, true); }),
                        texture(Size{k_across, k_along}, [&](float u, float v) { const Vec3 l = lean(whole_x(u), v * k_long); return normal(l.x, -l.y); }),
                        {true, false, false, k_long, 0.0f, 1.0f, lane0, lane1}};
    const Maps whole_turned{picture(Size{k_along, k_across}, [&](float u, float v) { return color(whole_x(v), u * k_long, true); }),
                            texture(Size{k_along, k_across}, [&](float u, float v) { const Vec3 l = lean(whole_x(v), u * k_long); return normal(l.y, -l.x); }),
                            {true, false, true, k_long, 0.0f, 1.0f, lane0, lane1}};
    const Maps whole_inner{picture(Size{k_across * 2, k_along}, [&](float u, float v) { return color(whole_x(u * 2.0f - 0.5f), v * k_long, true); }),
                           texture(Size{k_across * 2, k_along}, [&](float u, float v) { const Vec3 l = lean(whole_x(u * 2.0f - 0.5f), v * k_long); return normal(l.x, -l.y); }),
                           {true, false, false, k_long, 0.25f, 0.75f, 0.25f + 0.5f * lane0, 0.25f + 0.5f * lane1}};
    std::vector<Instance> instances(1);
    instances[0].laid = true;
    instances[0].always_mesh = true;
    std::vector<Material> materials(1);
    materials[0].roughness = 1.0f;
    materials[0].road_repeat = k_repeat;
    FrameInput frame;
    frame.settings.auto_exposure = false;
    frame.settings.bloom = false;
    frame.settings.gi = false;
    frame.settings.voxel_world = false;
    frame.settings.shadows = false;
    frame.settings.antialiasing = false;
    frame.settings.physical_sky = false;
    frame.settings.reflections = false;
    frame.settings.tone_mapper = ToneMapper::linear;
    // From straight above, up the picture along -z, its middle at z = 8: about 7.4 m to each side.
    frame.view.position = {0.0, 16.0, 8.0};
    frame.view.orientation = quat_from_axis_angle({1.0f, 0.0f, 0.0f}, -1.5707963f);
    frame.view.vertical_fov_degrees = 50.0f;
    frame.instances = instances;
    frame.materials = materials;
    const Vec3 sun{0.6f, 0.7f, 0.35f};
    frame.lighting.sun_direction = sun * (1.0f / length(sun)); // (from the right and along: bumps tell both ways)
    frame.lighting.sun_light = {0.8f, 0.8f, 0.8f};
    frame.lighting.sky_light = {0.1f, 0.1f, 0.1f};
    frame.lighting.ground_light = {0.05f, 0.05f, 0.05f};
    const auto draw = [&](const Maps& maps, bool colored, MeshId mesh) {
        instances[0].mesh = mesh;
        materials[0].base_color = colored ? Vec3{1.0f, 1.0f, 1.0f} : Vec3{0.5f, 0.5f, 0.5f};
        materials[0].base_color_texture = colored ? maps.color : k_no_texture;
        materials[0].normal_texture = colored ? k_no_texture : maps.bumps;
        materials[0].road_image = maps.how;
        for (int i = 0; i < 4; ++i) {
            rhi::CommandList* cmd = device->begin_frame(nullptr);
            GIANT_CHECK(cmd != nullptr);
            if (cmd != nullptr) {
                renderer->render(*cmd, target, frame);
                device->end_frame();
            }
        }
        device->wait_idle();
        auto pixels = device->read_texture(target);
        GIANT_CHECK(pixels.size() == usize{k_w} * k_h * 4);
        pixels.resize(usize{k_w} * k_h * 4);
        return pixels;
    };
    // The share of pixels that differ by more than an edge's softness does.
    const auto apart = [&](const std::vector<u8>& a, const std::vector<u8>& b) {
        usize n = 0;
        for (usize i = 0; i < a.size(); i += 4) {
            int most = 0;
            for (usize c = 0; c < 3; ++c) most = std::max(most, std::abs(static_cast<int>(a[i + c]) - static_cast<int>(b[i + c])));
            n += most > 24 ? 1 : 0;
        }
        return static_cast<double>(n) / static_cast<double>(a.size() / 4);
    };
    for (const bool colored : {true, false}) {
        const std::vector<u8> as_tile = draw(tiled, colored, open), as_lopsided = draw(tiled_lopsided, colored, open);
        std::vector<u8> mirrored = as_tile;
        for (u32 y = 0; y < k_h; ++y) {
            for (u32 x = 0; x < k_w; ++x) std::copy_n(&as_tile[(usize{y} * k_w + k_w - 1 - x) * 4], 4, &mirrored[(usize{y} * k_w + x) * 4]);
        }
        const double differs = colored ? apart(as_tile, as_lopsided) : apart(as_tile, mirrored);
        const double a = apart(draw(half_turned, colored, open), as_tile), b = apart(draw(half_flipped, colored, open), as_tile),
                     c = apart(draw(half_up, colored, open), as_tile), d = apart(draw(whole_up, colored, open), as_lopsided),
                     e = apart(draw(whole_turned, colored, open), as_lopsided), g = apart(draw(whole_inner, colored, open), as_lopsided);
        std::printf("a road's picture against its tile, %s: half lying %.3f, upside down %.3f, up %.3f; whole up %.3f, lying %.3f, inner %.3f "
                    "(what a wrong side would be: %.3f)\n", colored ? "colour" : "bumps", a, b, c, d, e, g, differs);
        GIANT_CHECK(differs > (colored ? 0.015 : 0.1)); // (the check sees a side swapped)
        for (const double share : {a, b, c, d, e, g}) GIANT_CHECK(share < 0.012);
    }
    // Across a crossing its bumps too are the bare surface's, mirrored where it is folded: a tile
    // of that road, for the half's bare part (0.6 m to 4.4 m from its middle).
    {
        const auto folded = [&](float x) {
            float d = (std::abs(x) - 0.6f) / 3.8f, way = x < 0.0f ? -1.0f : 1.0f;
            if (d < 0.0f) d = -d, way = -way;
            if (d > 1.0f) d = 2.0f - d, way = -way;
            return Vec3{0.6f + 3.8f * d, way, 0.0f};
        };
        const Maps as_crossed{picture(Size{k_across, k_across}, [&](float u, float v) { return color(folded(of_tile(u)).x, v * k_repeat, false); }),
                              texture(Size{k_across, k_across}, [&](float u, float v) {
                                  const Vec3 at = folded(of_tile(u)), l = lean(at.x, v * k_repeat);
                                  return normal(l.x * at.y, -l.y);
                              }),
                              {}};
        for (const bool colored : {true, false}) {
            const std::vector<u8> as_tile = draw(as_crossed, colored, open);
            const double a = apart(draw(half_turned, colored, crossed), as_tile), b = apart(draw(half_up, colored, crossed), as_tile),
                         c = apart(draw(half_flipped, colored, crossed), as_tile);
            std::printf("a picture's bare surface at a crossing against its tile, %s: %.3f %.3f %.3f\n", colored ? "colour" : "bumps", a, b, c);
            for (const double share : {a, b, c}) GIANT_CHECK(share < 0.015);
        }
    }
    // Where it lies on another road: no line, no verge, its bare surface's own marks kept.
    // (Told by the brightest there is: its lines.)
    int line = 0;
    {
        const std::vector<u8> seen = draw(tiled, true, open);
        for (usize i = 0; i < seen.size(); i += 4) line = std::max(line, static_cast<int>(std::min(seen[i], seen[i + 2])));
    }
    const auto kinds = [&](const std::vector<u8>& p, u32 x0, u32 x1) {
        std::array<double, 3> of{}; // white, brown, blue
        for (u32 y = 0; y < k_h; ++y) {
            for (u32 x = x0; x < x1; ++x) {
                const u8* t = &p[(usize{y} * k_w + x) * 4];
                const int r = t[0], b = t[2];
                of[0] += std::min(b, r) * 100 > line * 85 ? 1 : 0;
                of[1] += r * 100 > b * 135 ? 1 : 0;
                of[2] += b * 100 > r * 135 ? 1 : 0;
            }
        }
        for (double& v : of) v /= static_cast<double>((x1 - x0) * k_h);
        return of;
    };
    for (const Maps* maps : {&half_turned, &half_flipped, &whole_up}) {
        const auto before = draw(*maps, true, open), over = draw(*maps, true, crossed), beside = draw(*maps, true, joined);
        const auto was = kinds(before, 0, k_w), is = kinds(over, 0, k_w);
        // (A side road joining on the right: the left half and the middle's line as they were.)
        const auto left_was = kinds(before, 0, k_w / 2 + 6), left_is = kinds(beside, 0, k_w / 2 + 6);
        const auto right_is = kinds(beside, k_w / 2 + 24, k_w);
        std::printf("crossing (white, brown, blue): %.3f %.3f %.3f -> %.3f %.3f %.3f; joined on the right: left %.3f %.3f -> %.3f %.3f, right %.3f %.3f\n", was[0],
                    was[1], was[2], is[0], is[1], is[2], left_was[0], left_was[1], left_is[0], left_is[1], right_is[0], right_is[1]);
        GIANT_CHECK(was[0] > 0.08 && was[1] > 0.1 && was[2] > 0.02);
        GIANT_CHECK(is[0] < 0.002 && is[1] < 0.002 && is[2] >= was[2] * 0.95);
        GIANT_CHECK(std::abs(left_is[0] - left_was[0]) < 0.004 && std::abs(left_is[1] - left_was[1]) < 0.004);
        GIANT_CHECK(right_is[0] < 0.004 && right_is[1] < 0.004);
        // (With no bare part known, the picture as it is.)
        Maps bald = *maps;
        bald.how.plain_from = bald.how.plain_to = 0.0f;
        GIANT_CHECK(apart(draw(bald, true, crossed), before) < 0.002);
    }
    // A picture lighter and darker along the road: even where it lies on another, at its mean,
    // and as it is elsewhere.
    {
        constexpr float k_mean = 0.3f;
        const auto shade = [&](float along, float across) {
            const float grain = static_cast<int>(along * 160.0f) % 2 == static_cast<int>(across * 64.0f) % 2 ? 0.02f : -0.02f;
            const float v = k_mean * (1.0f + 0.3f * std::sin(along * 6.2831853f)) + grain;
            const float s = v <= 0.0031308f ? v * 12.92f : 1.055f * std::pow(v, 1.0f / 2.4f) - 0.055f;
            return Vec3{s, s, s};
        };
        Maps streaky{picture(Size{k_along, k_across / 2}, [&](float u, float v) { return shade(u, v); }), half_turned.bumps, half_turned.how};
        // Each row's mean, over the right half of the road (in from its edge), and how far they are apart.
        const auto rows = [&](const std::vector<u8>& p) {
            std::array<double, 3> of{255.0, 0.0, 0.0}; // least, most, mean
            for (u32 y = 0; y + 8 <= k_h; y += 8) {
                double sum = 0.0;
                for (u32 r = y; r < y + 8; ++r) {
                    for (u32 x = k_w / 2 + 24; x < k_w - 24; ++x) sum += p[(usize{r} * k_w + x) * 4 + 1];
                }
                sum /= 8.0 * (k_w / 2 - 48);
                of = {std::min(of[0], sum), std::max(of[1], sum), of[2] + sum / (k_h / 8)};
            }
            return of;
        };
        const auto was = rows(draw(streaky, true, crossed));
        const std::vector<u8> own = draw(streaky, true, open);
        streaky.how.plain_color = {k_mean, k_mean, k_mean};
        const auto is = rows(draw(streaky, true, crossed)), beside = rows(draw(streaky, true, joined));
        std::printf("a picture light and dark along the road, on another: rows %.1f to %.1f (mean %.1f), evened %.1f to %.1f (mean %.1f), a side road's %.1f to %.1f\n",
                    was[0], was[1], was[2], is[0], is[1], is[2], beside[0], beside[1]);
        GIANT_CHECK(was[1] - was[0] > 15.0);
        GIANT_CHECK(is[1] - is[0] < 0.25 * (was[1] - was[0]) && std::abs(is[2] - was[2]) < 0.1 * was[2]);
        GIANT_CHECK(beside[1] - beside[0] < 0.35 * (was[1] - was[0]));
        GIANT_CHECK(apart(draw(streaky, true, open), own) < 0.001);
        // Near one, not on it: as far evened as it is near, its lines as they are.
        const auto nearly = [&](float near) {
            geometry::ClusterMesh road = geometry::build_clusters(slab);
            road.grow.assign(road.vertices.size(), geometry::pack_laid(k_side, near, near));
            return rows(draw(streaky, true, renderer->add_mesh(road)));
        };
        const auto some = nearly(4.0f / 15.0f), most = nearly(0.9f);
        std::printf("  near another: a quarter %.1f to %.1f, most of the way %.1f to %.1f\n", some[0], some[1], most[0], most[1]);
        GIANT_CHECK(most[1] - most[0] < 0.4 * (was[1] - was[0]));
        GIANT_CHECK(some[1] - some[0] < 0.75 * (was[1] - was[0]) && some[1] - some[0] > most[1] - most[0] + 2.0);
    }
    GIANT_CHECK(!device->device_lost());
    GIANT_CHECK(device->validation_errors() == 0);
    device->destroy(target);
}

GIANT_TEST("render: d3d12 a road's roughness image shifted to a dry road's is as dull as a dull image, its slabs too, and still shines in rain") {
    rhi::DeviceDesc desc;
    desc.backend = rhi::Backend::d3d12;
    desc.software_adapter = true;
    desc.debug_layer = true;
    auto device = rhi::create_device(desc);
    if (device == nullptr) return; // not on Windows
    auto renderer = Renderer::create(*device);
    GIANT_CHECK(renderer != nullptr);
    if (renderer == nullptr) return;
    constexpr u32 k_w = 96, k_h = 96;
    rhi::TextureDesc target_desc;
    target_desc.width = k_w;
    target_desc.height = k_h;
    target_desc.format = rhi::Format::rgba8_srgb;
    target_desc.usage = rhi::TextureUsage::render_target;
    const rhi::TextureHandle target = device->create_texture(target_desc);
    // A road seen from straight above with the sun straight above too: the middle of the picture
    // is the sun's mirror point. A smooth road has a bright spot there; a dull one is even.
    geometry::TriangleMesh slab;
    for (const float z : {-40.0f, 40.0f}) {
        for (const float x : {-40.0f, 40.0f}) {
            geometry::Vertex v;
            v.position = {x, 0.0f, z};
            v.normal = {0.0f, 1.0f, 0.0f};
            v.uv = {x * 0.25f, z * 0.25f};
            slab.vertices.push_back(v);
        }
    }
    slab.indices = {0, 2, 1, 1, 2, 3};
    geometry::ClusterMesh road = geometry::build_clusters(slab);
    road.grow.assign(road.vertices.size(), geometry::pack_laid(40.0f, false));
    const MeshId mesh = renderer->add_mesh(road);
    GIANT_CHECK(mesh != k_no_mesh);
    // Roughness images of one value each (red: roughness; green: metal, none).
    const auto image = [&](float roughness) {
        std::vector<u8> texels(64, 0);
        for (usize i = 0; i < 16; ++i) {
            texels[i * 4] = static_cast<u8>(roughness * 255.0f + 0.5f);
            texels[i * 4 + 3] = 255;
        }
        const TextureId id = renderer->add_texture(material_desc(4, 4, rhi::Format::rgba8_unorm), texels);
        GIANT_CHECK(id != k_no_texture);
        return id;
    };
    const TextureId glossy = image(0.3f);
    const TextureId dull = image(0.8f);
    std::vector<Instance> instances(1);
    instances[0].mesh = mesh;
    instances[0].laid = true;
    instances[0].always_mesh = true;
    std::vector<Material> materials(1);
    materials[0].base_color = {0.12f, 0.12f, 0.12f};
    materials[0].roughness = 1.0f;
    FrameInput frame = measured_frame();
    frame.settings.auto_exposure = false;
    frame.settings.bloom = false;
    frame.settings.gi = false;
    frame.settings.voxel_world = false;
    frame.settings.shadows = false;
    frame.settings.antialiasing = false;
    frame.settings.physical_sky = false;
    frame.settings.reflections = false;
    frame.settings.tone_mapper = ToneMapper::linear;
    frame.view.position = {0.0, 7.5, 0.0};
    frame.view.orientation = quat_from_axis_angle({1.0f, 0.0f, 0.0f}, -1.5707963f);
    frame.view.vertical_fov_degrees = 50.0f;
    frame.instances = instances;
    frame.materials = materials;
    frame.lighting.sun_direction = {0.0f, 1.0f, 0.0f};
    frame.lighting.sun_light = {0.25f, 0.25f, 0.25f};
    frame.lighting.sky_light = {0.05f, 0.05f, 0.05f};
    frame.lighting.ground_light = {0.02f, 0.02f, 0.02f};
    frame.sky.on = true;
    // The middle's brightness over the corners' (how much of a mirror spot there is), and the middle's own.
    struct Seen {
        double spot = 0.0;
        double middle = 0.0;
    };
    const auto draw = [&](TextureId roughness, float repeat, float shift, float wet, bool laid = true) {
        materials[0].roughness_metal_texture = roughness;
        materials[0].road_repeat = repeat;
        materials[0].road_dry_shift = shift;
        instances[0].laid = laid;
        frame.sky.wetness = wet;
        for (int i = 0; i < 4; ++i) {
            rhi::CommandList* cmd = device->begin_frame(nullptr);
            GIANT_CHECK(cmd != nullptr);
            if (cmd != nullptr) {
                renderer->render(*cmd, target, frame);
                device->end_frame();
            }
        }
        device->wait_idle();
        auto pixels = device->read_texture(target);
        GIANT_CHECK(pixels.size() == usize{k_w} * k_h * 4);
        pixels.resize(usize{k_w} * k_h * 4);
        const auto mean = [&](u32 x0, u32 y0) {
            double sum = 0.0;
            for (u32 y = y0; y < y0 + 8; ++y) {
                for (u32 x = x0; x < x0 + 8; ++x) {
                    const usize i = (usize{y} * k_w + x) * 4;
                    sum += pixels[i] + pixels[i + 1] + pixels[i + 2];
                }
            }
            return sum / 64.0;
        };
        Seen seen;
        seen.middle = mean(k_w / 2 - 4, k_h / 2 - 4);
        const double corners = (mean(2, 2) + mean(k_w - 10, 2) + mean(2, k_h - 10) + mean(k_w - 10, k_h - 10)) / 4.0;
        seen.spot = seen.middle / std::max(corners, 1.0);
        return seen;
    };
    // (An image of 0.3 is 77 / 255: shifted by this it is the image of 0.8, 204 / 255, to the bit.)
    const float to_dry = (204.0f - 77.0f) / 255.0f;
    const Seen as_is = draw(glossy, 4.0f, 0.0f, 0.0f);           // the image as it is: a wet road's shine
    const Seen shifted = draw(glossy, 4.0f, to_dry, 0.0f);       // shifted to a dry road's
    const Seen made_dull = draw(dull, 4.0f, 0.0f, 0.0f);         // what an image of 0.8 gives
    const Seen part = draw(glossy, 4.0f, 0.25f, 0.0f);           // part of the way
    const Seen down = draw(dull, 4.0f, -to_dry, 0.0f);           // and the other way: a dull image made to shine
    const Seen thrown = draw(glossy, 0.0f, to_dry, 0.0f, false);   // a slab off the road: not laid, no section, as dull
    const Seen slab_as_is = draw(glossy, 0.0f, 0.0f, 0.0f, false);
    const Seen bare = draw(k_no_texture, 4.0f, to_dry, 0.0f);    // no roughness image: nothing to shift
    const Seen bare_as_is = draw(k_no_texture, 4.0f, 0.0f, 0.0f);
    const Seen rained = draw(glossy, 4.0f, to_dry, 1.0f);        // rain on the dulled road
    std::printf("dry road shine (middle over corners; middle): as the image %.2f %.0f, shifted %.2f %.0f, an image of 0.8 %.2f %.0f, "
                "part way %.2f, down %.2f, a slab %.2f (as it is %.2f), no image %.0f / %.0f, in rain %.2f %.0f\n",
                as_is.spot, as_is.middle, shifted.spot, shifted.middle, made_dull.spot, made_dull.middle, part.spot, down.spot, thrown.spot,
                slab_as_is.spot, bare.middle, bare_as_is.middle, rained.spot, rained.middle);
    GIANT_CHECK(as_is.spot > 1.5);                                    // (the glossy image does shine as it is)
    GIANT_CHECK(shifted.spot < 0.6 * as_is.spot);                     // (shifted: far less of a spot)
    GIANT_CHECK(std::abs(shifted.middle - made_dull.middle) <= 3.0);  // (the same as an image of 0.8)
    GIANT_CHECK(std::abs(shifted.spot - made_dull.spot) <= 0.05);
    GIANT_CHECK(part.spot < as_is.spot && part.spot > shifted.spot);  // (between the two)
    GIANT_CHECK(std::abs(down.middle - as_is.middle) <= 3.0);         // (a shift down as well as up)
    // (What is not laid takes it too: against itself as it is, since a laid road's own shading differs.)
    GIANT_CHECK(slab_as_is.spot > 1.5 && thrown.spot < 0.6 * slab_as_is.spot);
    GIANT_CHECK(std::abs(bare.middle - bare_as_is.middle) <= 1.0);    // (nothing without an image)
    GIANT_CHECK(rained.middle > shifted.middle + 6.0);                // (rain still makes it shine)
    GIANT_CHECK(!device->device_lost());
    GIANT_CHECK(device->validation_errors() == 0);
    device->destroy(target);
}

GIANT_TEST("render: d3d12 high clouds are pale feathers over a clear sky, the same whatever the wind, off with the clouds and from above them") {
    rhi::DeviceDesc desc;
    desc.backend = rhi::Backend::d3d12;
    desc.software_adapter = true;
    desc.debug_layer = true;
    auto device = rhi::create_device(desc);
    if (device == nullptr) return; // not on Windows
    auto renderer = Renderer::create(*device);
    GIANT_CHECK(renderer != nullptr);
    if (renderer == nullptr) return;
    constexpr u32 k_w = 192, k_h = 128;
    rhi::TextureDesc target_desc;
    target_desc.width = k_w;
    target_desc.height = k_h;
    target_desc.format = rhi::Format::rgba8_srgb;
    target_desc.usage = rhi::TextureUsage::render_target;
    const rhi::TextureHandle target = device->create_texture(target_desc);
    FrameInput frame = measured_frame();
    frame.settings.auto_exposure = false;
    frame.settings.bloom = false;
    frame.settings.gi = false;
    frame.settings.voxel_world = false;
    frame.settings.shadows = false;
    frame.settings.antialiasing = false;
    frame.settings.air_light = false;
    frame.settings.air_dust = 0.0f;
    frame.view.position = {0.0, 2.0, 0.0};
    frame.view.vertical_fov_degrees = 60.0f;
    // (Looking straight up, the sun well off to one side: no disc in view.)
    frame.view.orientation = quat_from_axis_angle({1.0f, 0.0f, 0.0f}, degrees_to_radians(89.0f));
    frame.lighting.sun_direction = normalize_or_zero(Vec3{0.8f, 0.5f, 0.3f});
    frame.lighting.sun_light = {2.0f, 1.9f, 1.8f};
    frame.lighting.sky_light = {0.5f, 0.6f, 0.8f};
    frame.lighting.ground_light = {0.1f, 0.1f, 0.1f};
    frame.sky.on = true;
    frame.sky.sun_top = {3.0f, 3.0f, 3.0f};
    frame.sky.cloud_cover = 0.0f; // (a clear sky: the high clouds are there without the layer)
    frame.sky.time = 10.0;
    frame.sky.wind = {12.0f, 0.0f, 0.0f};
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
    const auto at = [](const std::vector<u8>& p, u32 x, u32 y) {
        const usize i = (static_cast<usize>(y) * k_w + x) * 4;
        return i + 2 < p.size() ? p[i] + p[i + 1] + p[i + 2] : 0;
    };
    struct Seen {
        long differ = 0;  // pixels plainly not the bare sky's
        long lighter = 0; // of them, lighter than it
        long plain = 0;   // plainly cloud: 30 levels over it
        long across = 0;  // the steps between neighbours along the picture's x
        long down = 0;    // and along its y
    };
    const auto compare = [&](const std::vector<u8>& with, const std::vector<u8>& bare) {
        Seen seen;
        if (with.size() != usize{k_w} * k_h * 4 || bare.size() != with.size()) return seen;
        for (u32 y = 0; y + 1 < k_h; ++y) {
            for (u32 x = 0; x + 1 < k_w; ++x) {
                const int d = at(with, x, y) - at(bare, x, y);
                seen.differ += std::abs(d) > 6 ? 1 : 0;
                seen.lighter += d > 6 ? 1 : 0;
                seen.plain += d > 30 ? 1 : 0;
                // (Of what the clouds add, less two levels: the bare sky's own grain, a level
                // a pixel on the first run, was most of both sums.)
                const int right = at(with, x + 1, y) - at(bare, x + 1, y);
                const int below = at(with, x, y + 1) - at(bare, x, y + 1);
                seen.across += std::max(std::abs(right - d) - 2, 0);
                seen.down += std::max(std::abs(below - d) - 2, 0);
            }
        }
        return seen;
    };
    frame.sky.high_clouds = 0.0f;
    const std::vector<u8> bare = draw();
    // (Their map is made in rows by now, a renderer that starts with them makes it at once: the same map.)
    frame.sky.high_clouds = 1.0f;
    draw();
    draw();
    const std::vector<u8> full = draw();
    std::vector<u8> from_start;
    if (auto other = Renderer::create(*device)) {
        std::swap(renderer, other);
        from_start = draw();
        std::swap(renderer, other);
    }
    frame.sky.high_clouds = 0.25f;
    const std::vector<u8> some = draw();
    GIANT_CHECK(bare.size() == usize{k_w} * k_h * 4);
    const long pixels = long{k_w - 1} * (k_h - 1); // (those compared)
    const Seen all = compare(full, bare);
    const Seen few = compare(some, bare);
    // At the full amount no place is darker than the bare sky (the erosion took a power of nothing
    // to the nothing where no feather lay, and those places drew black: seen on the owner's card).
    long darker = 0;
    int worst = 0;
    for (usize i = 0; i + 3 < full.size() && i + 3 < bare.size(); i += 4) {
        const int d = full[i] + full[i + 1] + full[i + 2] - (bare[i] + bare[i + 1] + bare[i + 2]);
        darker += d < -12 ? 1 : 0;
        worst = std::min(worst, d);
    }
    std::printf("high clouds: %ld pixels at the full amount darker than the bare sky, by %d levels at most\n", darker, -worst);
    GIANT_CHECK(darker == 0);
    // The ground's wind turned a quarter: the feathers keep their lie (the high winds' own).
    frame.sky.high_clouds = 1.0f;
    frame.sky.wind = {0.0f, 0.0f, 12.0f};
    const Seen turned = compare(draw(), full);
    frame.sky.wind = {12.0f, 0.0f, 0.0f};
    // Closer, feathers with their fibres, not a few smooth bodies: lighter and darker again
    // many times over down a column (8 in a model of the pattern; smears of the clouds' pattern, 2).
    frame.view.vertical_fov_degrees = 30.0f;
    const std::vector<u8> near_hairs = draw();
    frame.sky.high_clouds = 0.0f;
    const std::vector<u8> near_bare = draw();
    frame.view.vertical_fov_degrees = 60.0f;
    frame.sky.high_clouds = 1.0f;
    long hairs = 0, columns = 0;
    for (u32 x = 8; x < k_w; x += 16, ++columns) {
        int low = at(near_hairs, x, 0) - at(near_bare, x, 0), high = low;
        bool rising = true;
        for (u32 y = 1; y < k_h; ++y) {
            const int d = at(near_hairs, x, y) - at(near_bare, x, y);
            high = std::max(high, d);
            low = std::min(low, d);
            if (rising ? d < high - 8 : d > low + 8) {
                rising = !rising;
                hairs += rising ? 0 : 1;
                low = high = d;
            }
        }
    }
    std::printf("high clouds: %.1f hairs a column of the closer view\n", static_cast<double>(hairs) / static_cast<double>(columns));
    GIANT_CHECK(hairs >= columns * 2); // (2.7 to 3.9 in a model of feathers alone in this small view, 8.6 with the round fields that fill half of it)
    // And as much light of them closer still (the map with all its fibres is read here, a texel a
    // pixel; the wide view below reads the broad kinds only): the four kinds are of one mean.
    double light_close = 0.0, light_centre = 0.0;
    if (near_hairs.size() == full.size() && near_bare.size() == full.size() && bare.size() == full.size()) {
        for (u32 y = 0; y < k_h; ++y) {
            for (u32 x = 0; x < k_w; ++x) light_close += at(near_hairs, x, y) - at(near_bare, x, y);
        }
        for (u32 y = k_h / 4; y < k_h - k_h / 4; ++y) {
            for (u32 x = k_w / 4; x < k_w - k_w / 4; ++x) light_centre += 4.0 * (at(full, x, y) - at(bare, x, y));
        }
    }
    std::printf("high clouds: the light they add in the middle %.0f, the same sky at half the pixel %.0f\n", light_centre, light_close);
    GIANT_CHECK(light_centre > 0.0 && light_close > light_centre * 0.6 && light_close < light_centre * 1.5); // (0.98 of it in a model)
    // Their own shade: the sun low on one side and then on the other, the middle of the picture is
    // as far from both (the same sky behind, the same glow): what differs is the ice lying toward
    // the sun. (212 of the 256 pixels in a model; none without the shade.)
    const Vec3 sun_before = frame.lighting.sun_direction;
    frame.lighting.sun_direction = normalize_or_zero(Vec3{0.995f, 0.1f, 0.0f});
    const std::vector<u8> sun_east = draw();
    frame.lighting.sun_direction = normalize_or_zero(Vec3{-0.995f, 0.1f, 0.0f});
    const std::vector<u8> sun_west = draw();
    frame.lighting.sun_direction = sun_before;
    long shaded = 0;
    for (u32 y = 0; y < k_h; ++y) {
        for (u32 x = k_w / 2 - 1; x <= k_w / 2; ++x) shaded += std::abs(at(sun_east, x, y) - at(sun_west, x, y)) > 6 ? 1 : 0;
    }
    std::printf("high clouds: %ld of %u pixels of the middle columns differ with the low sun on the other side\n", shaded, k_h * 2);
    GIANT_CHECK(shaded > long{k_h} * 2 / 8);
    // The same sky with each pixel twice as wide (the map's kinds without the finest fibres are read
    // there): as much light of it, on the whole. (The kinds are of one mean by constants measured on
    // a model; this catches a kind left out or a constant a third off, not a tenth: the light is no
    // straight sum of the ice.)
    frame.view.vertical_fov_degrees = 98.2f; // (twice the tangent of 30 degrees)
    const std::vector<u8> wide_with = draw();
    frame.sky.high_clouds = 0.0f;
    const std::vector<u8> wide_bare = draw();
    frame.view.vertical_fov_degrees = 60.0f;
    frame.sky.high_clouds = 1.0f;
    double light_near = 0.0, light_wide = 0.0;
    if (wide_with.size() == full.size() && wide_bare.size() == full.size() && bare.size() == full.size()) {
        for (u32 y = 0; y < k_h; ++y) {
            for (u32 x = 0; x < k_w; ++x) {
                light_near += at(full, x, y) - at(bare, x, y);
            }
        }
        for (u32 y = k_h / 4; y < k_h - k_h / 4; ++y) {
            for (u32 x = k_w / 4; x < k_w - k_w / 4; ++x) {
                light_wide += 4.0 * (at(wide_with, x, y) - at(wide_bare, x, y));
            }
        }
    }
    std::printf("high clouds: the light they add %.0f, the same sky at twice the pixel %.0f\n", light_near, light_wide);
    GIANT_CHECK(light_near > 0.0 && light_wide > light_near * 0.7 && light_wide < light_near * 1.3);
    // Off with the clouds; nothing of them from above their height.
    frame.settings.clouds = false;
    const std::vector<u8> with_off = draw();
    frame.sky.high_clouds = 0.0f;
    const Seen off = compare(with_off, draw());
    frame.sky.high_clouds = 1.0f;
    frame.settings.clouds = true;
    frame.view.position = {0.0, 9500.0, 0.0};
    frame.sky.high_clouds = 0.0f;
    const std::vector<u8> bare_above = draw();
    frame.sky.high_clouds = 1.0f;
    const Seen above = compare(draw(), bare_above);
    std::printf("high clouds: of %ld pixels %ld differ at 1 (%ld lighter), %ld at 0.25; steps across %ld down %ld; wind turned %ld, "
                "clouds off %ld, from above %ld\n",
                pixels, all.differ, all.lighter, few.differ, all.across, all.down, turned.differ, off.differ, above.differ);
    GIANT_CHECK(all.differ > pixels / 10);           // there, over a good part of the sky
    std::printf("high clouds: at 0.25 plainly cloud %ld pixels (at 1: %ld)\n", few.plain, all.plain);
    // At 0.25 gaps of blue, not one even sheet, and not nothing either. (Plainly cloud a quarter in
    // a model; counting every faint trace it was 0.4 to 0.55 against a mark of two thirds: review.)
    GIANT_CHECK(few.plain < pixels / 2);
    GIANT_CHECK(few.differ > pixels / 50); // (a twelfth in a model of the textures)
    GIANT_CHECK(all.lighter * 10 >= all.differ * 9); // pale against the blue, not dark
    GIANT_CHECK(few.differ < all.differ);            // fewer of them at less
    // Feathers, each a fan of fibres turned its own way within some 26 degrees of the high wind
    // (the owner's photographs of real cirrus, 2026-12-30): steps both along the picture and down
    // it, neither many times the other. (This place of the sky: bands all one way could pass it
    // too; the look itself is judged on a PC.)
    GIANT_CHECK(all.across > 0 && all.down > 0 && all.across < all.down * 4 && all.down < all.across * 4);
    long started_apart = 0;
    for (usize i = 0; i < from_start.size() && i < full.size(); ++i) started_apart += from_start[i] != full[i] ? 1 : 0;
    std::printf("high clouds: %ld bytes apart in a renderer that starts with them\n", started_apart);
    GIANT_CHECK(from_start == full);
    GIANT_CHECK(turned.differ == 0);
    GIANT_CHECK(off.differ == 0);
    GIANT_CHECK(above.differ == 0);
    GIANT_CHECK(!device->device_lost());
    GIANT_CHECK(device->validation_errors() == 0);
    device->destroy(target);
}

GIANT_TEST("render: d3d12 a rainbow stands round the point opposite the sun where rain falls in its light: red outside, none without rain, at 0, or by the moon") {
    rhi::DeviceDesc desc;
    desc.backend = rhi::Backend::d3d12;
    desc.software_adapter = true;
    desc.debug_layer = true;
    auto device = rhi::create_device(desc);
    if (device == nullptr) return; // not on Windows
    auto renderer = Renderer::create(*device);
    GIANT_CHECK(renderer != nullptr);
    if (renderer == nullptr) return;
    constexpr u32 k_w = 192, k_h = 128;
    rhi::TextureDesc target_desc;
    target_desc.width = k_w;
    target_desc.height = k_h;
    target_desc.format = rhi::Format::rgba8_srgb;
    target_desc.usage = rhi::TextureUsage::render_target;
    const rhi::TextureHandle target = device->create_texture(target_desc);
    FrameInput frame = measured_frame();
    frame.settings.auto_exposure = false;
    frame.settings.bloom = false;
    frame.settings.gi = false;
    frame.settings.voxel_world = false;
    frame.settings.shadows = false;
    frame.settings.antialiasing = false;
    frame.settings.air_light = false;
    frame.settings.air_dust = 0.0f;
    frame.view.position = {0.0, 2.0, 0.0};
    frame.view.vertical_fov_degrees = 100.0f;
    // (The sun straight overhead and the view straight down: the point opposite the sun is
    // the picture's middle, the bow a ring round it, 42 degrees out: 47 pixels of the 64 to
    // the picture's top at this field of view.)
    frame.view.orientation = quat_from_axis_angle({1.0f, 0.0f, 0.0f}, degrees_to_radians(-90.0f));
    frame.lighting.sun_direction = {0.0f, 1.0f, 0.0f};
    frame.lighting.sun_light = {2.0f, 1.9f, 1.8f};
    frame.lighting.sky_light = {0.5f, 0.6f, 0.8f};
    frame.lighting.ground_light = {0.1f, 0.1f, 0.1f};
    frame.sky.on = true;
    frame.sky.sun_top = {3.0f, 3.0f, 3.0f};
    frame.sky.cloud_cover = 0.0f;
    frame.sky.time = 10.0;
    frame.sky.rain = 0.6f;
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
    struct Seen {
        long differ = 0;   // pixels plainly not as without the bow
        long lighter = 0;  // of them, lighter
        long inside = 0;   // of them, well inside the ring (under 30 pixels from the middle)
        double red_at = 0.0;  // how far out the bow's red lies, in pixels (weighted by red over blue)
        double blue_at = 0.0; // and its blue
    };
    const auto compare = [&](const std::vector<u8>& with, const std::vector<u8>& bare) {
        Seen seen;
        if (with.size() != usize{k_w} * k_h * 4 || bare.size() != with.size()) return seen;
        double red = 0.0, blue = 0.0;
        for (u32 y = 0; y < k_h; ++y) {
            for (u32 x = 0; x < k_w; ++x) {
                const usize i = (static_cast<usize>(y) * k_w + x) * 4;
                const int dr = with[i] - bare[i], dg = with[i + 1] - bare[i + 1], db = with[i + 2] - bare[i + 2];
                const int d = dr + dg + db;
                const double out = std::hypot(static_cast<double>(x) + 0.5 - k_w * 0.5, static_cast<double>(y) + 0.5 - k_h * 0.5);
                seen.differ += std::abs(d) > 6 ? 1 : 0;
                seen.lighter += d > 6 ? 1 : 0;
                seen.inside += std::abs(d) > 6 && out < 30.0 ? 1 : 0;
                // (The first bow alone, 40 to 56 pixels out: the second's colours run the other way.)
                if (out > 40.0 && out < 56.0) {
                    const double r = std::max(dr - db, 0), b = std::max(db - dr, 0);
                    red += r;
                    blue += b;
                    seen.red_at += r * out;
                    seen.blue_at += b * out;
                }
            }
        }
        seen.red_at = red > 0.0 ? seen.red_at / red : 0.0;
        seen.blue_at = blue > 0.0 ? seen.blue_at / blue : 0.0;
        return seen;
    };
    // Where the bow's red crosses the picture's middle column: the reddest row, and the reddest
    // at least 40 rows from it (the ring's other side).
    struct Crossing {
        int first = -1, second = -1;
    };
    const auto crossing = [&](const std::vector<u8>& with, const std::vector<u8>& bare) {
        Crossing c;
        if (with.size() != usize{k_w} * k_h * 4 || bare.size() != with.size()) return c;
        const auto red = [&](int y) {
            int sum = 0;
            for (u32 x = k_w / 2 - 2; x < k_w / 2 + 2; ++x) {
                const usize i = (static_cast<usize>(y) * k_w + x) * 4;
                sum += (with[i] - bare[i]) - (with[i + 2] - bare[i + 2]);
            }
            return sum;
        };
        int best = 0;
        for (int y = 0; y < static_cast<int>(k_h); ++y) {
            if (red(y) > best) best = red(y), c.first = y;
        }
        best = 0;
        for (int y = 0; y < static_cast<int>(k_h); ++y) {
            if (c.first >= 0 && std::abs(y - c.first) >= 40 && red(y) > best) best = red(y), c.second = y;
        }
        return c;
    };
    frame.sky.rainbow = 0.0f;
    const std::vector<u8> none = draw();
    frame.sky.rainbow = 1.0f;
    const std::vector<u8> full = draw();
    GIANT_CHECK(none.size() == usize{k_w} * k_h * 4);
    const Seen bow = compare(full, none);
    const Crossing level = crossing(full, none);
    // The camera tilted 5 degrees: the bow stays where it is in the sky (its crossings of the middle column at
    // tan 47.2 and tan 37.2 degrees from the view's middle: 58.0 and 40.8 rows, the ring's
    // middle 8.6 rows off the picture's).
    frame.view.orientation = quat_from_axis_angle({1.0f, 0.0f, 0.0f}, degrees_to_radians(-85.0f));
    const std::vector<u8> tilted_with = draw();
    frame.sky.rainbow = 0.0f;
    const Crossing tilted = crossing(tilted_with, draw());
    frame.sky.rainbow = 1.0f;
    frame.view.orientation = quat_from_axis_angle({1.0f, 0.0f, 0.0f}, degrees_to_radians(-90.0f));
    // No rain: none. (Against the same sky with the rainbow at 0.)
    frame.sky.rain = 0.0f;
    const std::vector<u8> dry_with = draw();
    frame.sky.rainbow = 0.0f;
    const Seen dry = compare(dry_with, draw());
    // By the moon: none.
    frame.sky.rain = 0.6f;
    frame.sky.moon = true;
    const std::vector<u8> moon_none = draw();
    frame.sky.rainbow = 1.0f;
    const Seen moon = compare(draw(), moon_none);
    std::printf("rainbow: %ld pixels differ (%ld lighter, %ld inside the ring), red %.1f pixels out, blue %.1f; without rain %ld, by the moon %ld\n",
                bow.differ, bow.lighter, bow.inside, bow.red_at, bow.blue_at, dry.differ, moon.differ);
    GIANT_CHECK(bow.differ > 300);            // a ring of it (the first bow alone is some 600 pixels)
    // Light added on the whole (a band holds back a little of the other colours behind it, and
    // a drop before the bow is drawn by what is behind it: some pixels may come out darker).
    GIANT_CHECK(bow.lighter * 2 >= bow.differ);
    GIANT_CHECK(bow.inside == 0);             // a ring, not a disc
    GIANT_CHECK(bow.red_at > bow.blue_at + 0.5 && bow.blue_at > 40.0); // red on the outside
    std::printf("rainbow: the red crosses the middle column at rows %d and %d; tilted 5 degrees at %d and %d\n", level.first, level.second,
                tilted.first, tilted.second);
    // Fixed in the sky: straight down the ring is round the picture's middle, 97.5 rows across;
    // tilted, its middle is 8.6 rows off (tan 47.2 and tan 37.2 degrees either side).
    GIANT_CHECK(level.first >= 0 && level.second >= 0 && tilted.first >= 0 && tilted.second >= 0);
    GIANT_CHECK(std::abs(level.first + level.second - static_cast<int>(k_h) + 1) <= 3);
    GIANT_CHECK(std::abs(std::abs(level.first - level.second) - 97) <= 4);
    GIANT_CHECK(std::abs(std::abs(tilted.first + tilted.second - static_cast<int>(k_h) + 1) - 17) <= 5);
    GIANT_CHECK(std::abs(std::abs(tilted.first - tilted.second) - 99) <= 4);
    GIANT_CHECK(dry.differ == 0);
    GIANT_CHECK(moon.differ == 0);
    GIANT_CHECK(!device->device_lost());
    GIANT_CHECK(device->validation_errors() == 0);
    device->destroy(target);
}

GIANT_TEST("render: d3d12 ground above a cloud deck is not in its shadow; fog stands on its floor") {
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
    constexpr u32 k_w = 64, k_h = 48;
    rhi::TextureDesc target_desc;
    target_desc.width = k_w;
    target_desc.height = k_h;
    target_desc.format = rhi::Format::rgba8_srgb;
    target_desc.usage = rhi::TextureUsage::render_target;
    const rhi::TextureHandle target = device->create_texture(target_desc);
    // A plateau 3 km up (a mountain top, a giant's shoulders), the camera on it looking down at it.
    std::vector<Instance> instances(1);
    instances[0].mesh = renderer->builtin(BuiltinMesh::plane);
    instances[0].position = {0.0, 3000.0, 0.0};
    instances[0].scale = {4000.0f, 1.0f, 4000.0f};
    instances[0].always_mesh = true;
    std::vector<Material> materials(1);
    materials[0].base_color = {0.5f, 0.5f, 0.5f};
    materials[0].roughness = 0.9f;
    FrameInput frame = measured_frame();
    frame.settings.auto_exposure = false;
    frame.settings.bloom = false;
    frame.view.position = {0.0, 3010.0, 0.0};
    frame.view.orientation = quat_from_axis_angle({1.0f, 0.0f, 0.0f}, degrees_to_radians(-50.0f));
    frame.view.vertical_fov_degrees = 50.0f;
    frame.instances = instances;
    frame.materials = materials;
    frame.lighting.sun_direction = normalize_or_zero(Vec3{0.2f, 0.7f, -0.6f});
    frame.lighting.sun_light = {2.6f, 2.5f, 2.3f};
    frame.lighting.sky_light = {0.15f, 0.25f, 0.45f};
    frame.lighting.ground_light = {0.08f, 0.07f, 0.06f};
    frame.sky.on = true;
    frame.sky.sun_top = {3.0f, 3.0f, 3.0f};
    frame.settings.physical_sky = false;
    frame.settings.gi = false;
    frame.settings.voxel_world = false;
    frame.settings.shadows = false;
    frame.settings.antialiasing = false;
    frame.settings.cloud_steps = 24;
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
    const auto clear = draw();
    // An overcast deck from 600 m to 2500 m, all below the plateau.
    frame.sky.cloud_cover = 1.0f;
    frame.sky.cloud_density = 1.0f;
    frame.sky.cloud_base = 600.0f;
    frame.sky.cloud_top = 2500.0f;
    const auto under = draw();
    GIANT_CHECK(renderer->last_stats().clouds && renderer->last_stats().cloud_shadows);
    // The same deck over it (3.2 to 5 km): its shadow falls on it.
    frame.sky.cloud_base = 3200.0f;
    frame.sky.cloud_top = 5000.0f;
    const auto over = draw();
    // Fog 60 m deep on the plateau (its floor there) hides it; on a floor at 0 it is 2^-50 as thick there.
    frame.sky.cloud_cover = 0.0f;
    frame.sky.fog_density = 0.3f;
    frame.sky.fog_falloff = std::log(2.0f) / 60.0f;
    const auto fog_low = draw();
    frame.sky.fog_floor = 3000.0f;
    const auto fog_here = draw();
    const usize size = usize{k_w} * k_h * 4;
    GIANT_CHECK(clear.size() == size && under.size() == size && over.size() == size && fog_low.size() == size &&
                fog_here.size() == size);
    if (clear.size() == size && under.size() == size && over.size() == size && fog_low.size() == size &&
        fog_here.size() == size) {
        const auto green = [](const std::vector<u8>& p) {
            const usize i = (static_cast<usize>(k_h - 6) * k_w + k_w / 2) * 4; // (the plateau near the camera)
            return static_cast<int>(p[i + 1]);
        };
        std::printf("plateau: clear %d, deck under %d, deck over %d, fog floor 0 %d, fog floor 3000 %d\n", green(clear),
                    green(under), green(over), green(fog_low), green(fog_here));
        GIANT_CHECK(std::abs(green(under) - green(clear)) < 12); // (the sky's light greys a little; no shadow)
        GIANT_CHECK(green(over) < green(clear) - 20);
        GIANT_CHECK(std::abs(green(fog_low) - green(clear)) < 4);
        GIANT_CHECK(std::abs(green(fog_here) - green(clear)) > 12);
    }
    GIANT_CHECK(!device->device_lost());
    GIANT_CHECK(device->validation_errors() == 0);
    device->destroy(target);
}

GIANT_TEST("render: d3d12 fair-weather clouds have shaded sides and gaps of blue, and do not jump where their pattern wraps") {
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
    constexpr u32 k_w = 128, k_h = 96;
    rhi::TextureDesc target_desc;
    target_desc.width = k_w;
    target_desc.height = k_h;
    target_desc.format = rhi::Format::rgba8_srgb;
    target_desc.usage = rhi::TextureUsage::render_target;
    const rhi::TextureHandle target = device->create_texture(target_desc);
    FrameInput frame = measured_frame();
    frame.settings.auto_exposure = false;
    frame.settings.bloom = false;
    // Looking up: the whole view above the horizon (its lower edge 5 degrees up).
    frame.view.position = {26207999.0, 2.0, 0.0}; // (just short of a whole number of both wraps below)
    frame.view.orientation = quat_from_axis_angle({1.0f, 0.0f, 0.0f}, degrees_to_radians(50.0f));
    frame.view.vertical_fov_degrees = 90.0f;
    frame.lighting.sun_direction = normalize_or_zero(Vec3{0.3f, 0.6f, 0.5f});
    frame.lighting.sun_light = {2.6f, 2.5f, 2.3f};
    frame.lighting.sky_light = {0.15f, 0.25f, 0.45f};
    frame.lighting.ground_light = {0.08f, 0.07f, 0.06f};
    frame.sky.on = true;
    frame.sky.sun_top = {3.0f, 3.0f, 3.0f};
    frame.sky.cloud_cover = 0.5f;
    frame.sky.cloud_density = 0.6f;
    frame.sky.cloud_base = 1500.0f;
    frame.sky.cloud_top = 3500.0f;
    frame.settings.physical_sky = false;
    frame.settings.gi = false;
    frame.settings.voxel_world = false;
    frame.settings.shadows = false;
    frame.settings.antialiasing = false;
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
    const std::vector<u8> image = draw();
    GIANT_CHECK(renderer->last_stats().clouds);
    // Two metres on, both the camera's place in the clouds' pattern (32 km a
    // tile) and its place in their billows (327.6 km, renderer.cpp
    // k_billow_period) wrap round at once: the clouds must stay where they were (the billows
    // once repeated a fraction of a time a tile and jumped).
    frame.view.position = {26208001.0, 2.0, 0.0};
    const std::vector<u8> wrapped = draw();
    GIANT_CHECK(image.size() == usize{k_w} * k_h * 4 && wrapped.size() == image.size());
    if (image.size() == usize{k_w} * k_h * 4 && wrapped.size() == image.size()) {
        // Cloud: about as red as blue; sky: far bluer.
        usize cloud = 0;
        usize blue = 0;
        double sum = 0.0;
        double square = 0.0;
        double moved = 0.0;
        for (usize i = 0; i < image.size(); i += 4) {
            const int r = image[i], g = image[i + 1], b = image[i + 2];
            moved += std::abs(r - wrapped[i]) + std::abs(g - wrapped[i + 1]) + std::abs(b - wrapped[i + 2]);
            if (b - r < 25) {
                ++cloud;
                const double l = 0.2126 * r + 0.7152 * g + 0.0722 * b;
                sum += l;
                square += l * l;
            } else {
                ++blue;
            }
        }
        const double pixels = static_cast<double>(image.size() / 4);
        const double mean = cloud > 0 ? sum / static_cast<double>(cloud) : 0.0;
        const double spread = cloud > 0 ? std::sqrt(std::max(square / static_cast<double>(cloud) - mean * mean, 0.0)) : 0.0;
        std::printf("fair clouds: %zu cloud pixels, %zu sky, brightness %.1f +- %.1f, %.2f levels apart across the wrap\n",
                    cloud, blue, mean, spread, moved / pixels / 3.0);
        GIANT_CHECK(cloud > image.size() / 4 / 20); // some cloud...
        GIANT_CHECK(blue > image.size() / 4 / 20);  // ...and some sky between
        GIANT_CHECK(mean > 60.0);                   // lit, not dark lumps
        // Shaded, not cut out of one flat colour.
        GIANT_CHECK(spread > 6.0);
        GIANT_CHECK(moved / pixels / 3.0 < 2.0);
    }
    GIANT_CHECK(!device->device_lost());
    GIANT_CHECK(device->validation_errors() == 0);
    device->destroy(target);
}

GIANT_TEST("render: d3d12 a haze of drifting snow under a shut deck is grey as the deck, not the open sky's blue") {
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
    constexpr u32 k_w = 64, k_h = 64;
    rhi::TextureDesc target_desc;
    target_desc.width = k_w;
    target_desc.height = k_h;
    target_desc.format = rhi::Format::rgba8_srgb;
    target_desc.usage = rhi::TextureUsage::render_target;
    const rhi::TextureHandle target = device->create_texture(target_desc);
    FrameInput frame = measured_frame();
    frame.settings.auto_exposure = false;
    frame.settings.bloom = false;
    frame.settings.gi = false;
    frame.settings.voxel_world = false;
    frame.settings.shadows = false;
    frame.settings.antialiasing = false;
    frame.view.position = {0.0, 2.0, 0.0};
    frame.view.orientation = quat_from_axis_angle({1.0f, 0.0f, 0.0f}, degrees_to_radians(20.0f));
    frame.view.vertical_fov_degrees = 20.0f;
    frame.lighting.sun_direction = normalize_or_zero(Vec3{0.3f, 0.9f, 0.5f});
    frame.lighting.sun_light = {3.0f, 2.85f, 2.6f};
    frame.lighting.exposure = 1.5f;
    frame.sky.on = true;
    frame.sky.sun_top = {3.4f, 3.4f, 3.4f};
    frame.sky.cloud_cover = 1.0f;
    frame.sky.cloud_density = 0.8f;
    frame.sky.cloud_base = 1200.0f;
    frame.sky.cloud_top = 2800.0f;
    // How much bluer than red the sky is, a share of its light.
    const auto blue = [&](float fog) {
        frame.sky.fog_density = fog;
        frame.sky.fog_falloff = 0.0116f; // (half as thick 60 m up: snow blown off the ground)
        for (int i = 0; i < 4; ++i) {
            rhi::CommandList* cmd = device->begin_frame(nullptr);
            GIANT_CHECK(cmd != nullptr);
            if (cmd != nullptr) {
                renderer->render(*cmd, target, frame);
                device->end_frame();
            }
        }
        device->wait_idle();
        const std::vector<u8> p = device->read_texture(target);
        double red = 0.0, more = 0.0;
        for (usize i = 0; i + 3 < p.size(); i += 4) {
            red += p[i];
            more += static_cast<double>(p[i + 2]) - static_cast<double>(p[i]);
        }
        GIANT_CHECK(red > 0.0);
        return more / std::max(red, 1.0);
    };
    const double without = blue(0.0f), with = blue(0.01f);
    std::printf("drifting snow under a deck: bluer by %.3f without, %.3f with\n", without, with);
    GIANT_CHECK(with < without + 0.08);
    frame.sky.cloud_cover = 0.0f; // (under an open sky the haze has its blue as before)
    GIANT_CHECK(blue(0.003f) > with + 0.1);
    GIANT_CHECK(!device->device_lost());
    GIANT_CHECK(device->validation_errors() == 0);
    device->destroy(target);
}

GIANT_TEST("render: d3d12 dust in the air is its own colour, round the camera and in a zone's bank seen from outside") {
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
    constexpr u32 k_w = 64, k_h = 64;
    rhi::TextureDesc target_desc;
    target_desc.width = k_w;
    target_desc.height = k_h;
    target_desc.format = rhi::Format::rgba8_srgb;
    target_desc.usage = rhi::TextureUsage::render_target;
    const rhi::TextureHandle target = device->create_texture(target_desc);
    FrameInput frame = measured_frame();
    frame.settings.auto_exposure = false;
    frame.settings.bloom = false;
    frame.settings.gi = false;
    frame.settings.voxel_world = false;
    frame.settings.shadows = false;
    frame.settings.antialiasing = false;
    frame.view.position = {0.0, 2.0, 0.0};
    frame.view.orientation = quat_from_axis_angle({1.0f, 0.0f, 0.0f}, degrees_to_radians(20.0f));
    frame.view.vertical_fov_degrees = 20.0f;
    frame.lighting.sun_direction = normalize_or_zero(Vec3{0.3f, 0.9f, 0.5f});
    frame.lighting.sun_light = {3.0f, 2.85f, 2.6f};
    frame.lighting.exposure = 1.5f;
    frame.sky.on = true;
    frame.sky.sun_top = {3.4f, 3.4f, 3.4f};
    // How much bluer than red the sky is, a share of its light.
    const auto blue = [&] {
        for (int i = 0; i < 4; ++i) {
            rhi::CommandList* cmd = device->begin_frame(nullptr);
            GIANT_CHECK(cmd != nullptr);
            if (cmd != nullptr) {
                renderer->render(*cmd, target, frame);
                device->end_frame();
            }
        }
        device->wait_idle();
        const std::vector<u8> p = device->read_texture(target);
        double red = 0.0, more = 0.0;
        for (usize i = 0; i + 3 < p.size(); i += 4) {
            red += p[i];
            more += static_cast<double>(p[i + 2]) - static_cast<double>(p[i]);
        }
        GIANT_CHECK(red > 0.0);
        return more / std::max(red, 1.0);
    };
    frame.sky.fog_density = 0.017f;
    frame.sky.fog_falloff = 0.002f;
    const double fog = blue();
    frame.sky.dust = 1.0f;
    const double dust = blue();
    // The same from two kilometres outside, a zone's.
    frame.sky.dust = 0.0f;
    frame.sky.fog_density = frame.sky.outside.fog_density = 1e-5f;
    frame.sky.outside.fog_falloff = 0.002f;
    frame.sky.zone_count = 1;
    SkyZone& z = frame.sky.zones[0];
    z.z = -4000.0;
    z.radius = 2000.0f;
    z.edge = 400.0f;
    z.bank = 1.0f;
    z.here.fog_density = z.here.rest_density = 0.017f;
    z.here.fog_falloff = z.here.rest_falloff = 0.002f;
    frame.view.orientation = quat_from_axis_angle({1.0f, 0.0f, 0.0f}, degrees_to_radians(4.0f));
    frame.view.vertical_fov_degrees = 6.0f;
    const double bank = blue();
    z.here.dust = 1.0f;
    const double dust_bank = blue();
    std::printf("dust: bluer by %.3f in fog, %.3f in dust; a bank of fog %.3f, of dust %.3f\n", fog, dust, bank, dust_bank);
    GIANT_CHECK(dust < -0.2 && fog > dust + 0.2);
    GIANT_CHECK(dust_bank < -0.15 && bank > dust_bank + 0.15);
    GIANT_CHECK(!device->device_lost());
    GIANT_CHECK(device->validation_errors() == 0);
    device->destroy(target);
}

GIANT_TEST("render: d3d12 a storm's sky through its rain is no even grey: the deck's patches show, palest towards the horizon") {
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
    FrameInput frame = measured_frame();
    frame.settings.auto_exposure = false;
    frame.settings.bloom = false;
    frame.settings.gi = false;
    frame.settings.voxel_world = false;
    frame.settings.shadows = false;
    frame.settings.antialiasing = false;
    frame.settings.precipitation = false; // (no streaks: the sky behind them alone)
    frame.view.position = {0.0, 2.0, 0.0};
    frame.view.orientation = quat_from_axis_angle({1.0f, 0.0f, 0.0f}, degrees_to_radians(30.0f));
    frame.view.vertical_fov_degrees = 60.0f;
    frame.lighting.sun_direction = normalize_or_zero(Vec3{0.3f, 0.9f, 0.5f});
    frame.lighting.sun_light = {3.0f, 2.85f, 2.6f};
    frame.lighting.exposure = 1.5f;
    frame.sky.on = true;
    frame.sky.sun_top = {3.4f, 3.4f, 3.4f};
    frame.sky.cloud_cover = 1.0f;
    frame.sky.cloud_density = 1.0f;
    frame.sky.cloud_base = 700.0f;
    frame.sky.cloud_top = 7700.0f;
    frame.sky.fog_density = 0.05f;
    frame.sky.fog_falloff = 0.0025f;
    frame.sky.rain = 1.0f;
    frame.sky.wind = {30.0f, 0.0f, 0.0f};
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
        std::vector<u8> p = device->read_texture(target);
        GIANT_CHECK(p.size() == usize{k_w} * k_h * 4);
        p.resize(usize{k_w} * k_h * 4);
        return p;
    };
    const auto apart = [&](const std::vector<u8>& a, const std::vector<u8>& b) {
        long n = 0;
        for (usize i = 0; i < a.size() && i < b.size(); i += 4) n += std::abs(a[i + 1] - b[i + 1]) > 3 ? 1 : 0;
        return n;
    };
    const long pixels = static_cast<long>(k_w) * k_h;
    const std::vector<u8> storm = draw();
    const std::vector<u8> again = draw();
    // The same deck and haze with no rain: the even grey the storm's sky is measured against.
    frame.sky.rain = 0.0f;
    const std::vector<u8> even = draw();
    frame.sky.rain = 1.0f;
    // Against it: darker and paler places side by side high up (the upper half, 30 degrees up and
    // more), and the lowest rows paler than the highest.
    long darker = 0, paler = 0;
    double low = 0.0, high = 0.0;
    for (u32 y = 0; y < k_h; ++y) {
        for (u32 x = 0; x < k_w; ++x) {
            const double ratio = (storm[(y * k_w + x) * 4 + 1] + 1.0) / (even[(y * k_w + x) * 4 + 1] + 1.0);
            if (y < k_h / 2) {
                darker += ratio < 0.94 ? 1 : 0;
                paler += ratio > 1.04 ? 1 : 0;
            }
            if (y < 8) high += ratio / (8.0 * k_w);
            if (y >= k_h - 8) low += ratio / (8.0 * k_w);
        }
    }
    // A dull day's thinner deck in the same rain: as it was, to the pixel.
    frame.sky.cloud_density = 0.55f;
    const std::vector<u8> dull = draw();
    frame.sky.rain = 0.0f;
    const std::vector<u8> dull_even = draw();
    frame.sky.rain = 1.0f;
    frame.sky.cloud_density = 1.0f;
    // The patches stand in the world: no other picture a step across where the camera's place wraps
    // (the world's origin along the wind), and another one 600 m on.
    frame.view.position = {-0.05, 2.0, 0.0};
    const std::vector<u8> before = draw();
    frame.view.position = {0.05, 2.0, 0.0};
    const std::vector<u8> after = draw();
    frame.view.position = {600.0, 2.0, 0.0};
    const std::vector<u8> moved = draw();
    // And none in still air.
    frame.sky.wind = {};
    long calm_darker = 0;
    {
        const std::vector<u8> calm = draw();
        for (u32 y = 0; y < k_h / 2; ++y)
            for (u32 x = 0; x < k_w; ++x) calm_darker += (calm[(y * k_w + x) * 4 + 1] + 1.0) / (even[(y * k_w + x) * 4 + 1] + 1.0) < 0.94 ? 1 : 0;
    }
    std::printf("storm sky: %ld darker, %ld paler of %ld high pixels; low rows %.2f, high %.2f of the even sky; %ld other under a dull deck, %ld across the wrap, "
                "%ld 600 m on, %ld drawn again, %ld darker in still air\n",
                darker, paler, pixels / 2, low, high, apart(dull, dull_even), apart(before, after), apart(moved, after), apart(storm, again), calm_darker);
    GIANT_CHECK(darker * 20 > pixels / 2 && paler * 20 > pixels / 2);
    GIANT_CHECK(low > high * 1.06);
    GIANT_CHECK(apart(dull, dull_even) == 0);
    GIANT_CHECK(apart(before, after) * 50 < pixels);
    GIANT_CHECK(apart(moved, after) * 20 > pixels);
    GIANT_CHECK(apart(storm, again) == 0);
    GIANT_CHECK(calm_darker == 0);
    GIANT_CHECK(!device->device_lost());
    GIANT_CHECK(device->validation_errors() == 0);
    device->destroy(target);
}

GIANT_TEST("render: d3d12 a sandstorm is no even fog: sand streams by on the wind, and a wall of dust has billows") {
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
    FrameInput frame = measured_frame();
    frame.settings.auto_exposure = false;
    frame.settings.bloom = false;
    frame.settings.gi = false;
    frame.settings.voxel_world = false;
    frame.settings.shadows = false;
    frame.settings.antialiasing = false;
    frame.view.position = {0.0, 2.0, 0.0};
    frame.view.orientation = quat_from_axis_angle({1.0f, 0.0f, 0.0f}, degrees_to_radians(10.0f));
    frame.view.vertical_fov_degrees = 50.0f;
    frame.lighting.sun_direction = normalize_or_zero(Vec3{0.3f, 0.9f, 0.5f});
    frame.lighting.sun_light = {3.0f, 2.85f, 2.6f};
    frame.lighting.exposure = 1.5f;
    frame.sky.on = true;
    frame.sky.sun_top = {3.4f, 3.4f, 3.4f};
    frame.sky.fog_density = 0.017f;
    frame.sky.fog_falloff = 0.002f;
    frame.sky.dust = 1.0f;
    frame.sky.dust_color = {0.72f, 0.5f, 0.29f};
    frame.sky.time = 12.0;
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
        std::vector<u8> p = device->read_texture(target);
        GIANT_CHECK(p.size() == usize{k_w} * k_h * 4);
        p.resize(usize{k_w} * k_h * 4);
        return p;
    };
    // How uneven a picture is: the mean step of its green from one pixel to the one 4 on.
    const auto uneven = [&](const std::vector<u8>& p) {
        double sum = 0.0;
        for (u32 y = 0; y < k_h; ++y)
            for (u32 x = 0; x + 4 < k_w; ++x) sum += std::abs(p[(y * k_w + x) * 4 + 1] - p[(y * k_w + x + 4) * 4 + 1]);
        return sum / (k_h * (k_w - 4));
    };
    const auto apart = [&](const std::vector<u8>& a, const std::vector<u8>& b) {
        long n = 0;
        for (usize i = 0; i < a.size() && i < b.size(); i += 4) n += std::abs(a[i + 1] - b[i + 1]) > 3 ? 1 : 0;
        return n;
    };
    // Dust in still air: an even murk. Blown on a gale: streamers of it in the air, another
    // picture a second on (they stream by), in the dust's own colour (no bluer), and the same
    // picture again at the same time (nothing kept from frame to frame, no flicker).
    const std::vector<u8> still = draw();
    frame.sky.dust_blown = 1.0f;
    frame.sky.wind = {22.0f, 0.0f, 0.0f};
    const std::vector<u8> blown = draw();
    const std::vector<u8> again = draw();
    frame.sky.time = 13.0;
    const std::vector<u8> later = draw();
    // (No wind: nothing streams, whatever is said to be blown.)
    frame.sky.wind = {};
    const std::vector<u8> calm = draw();
    frame.sky.time = 21.0;
    const long pixels = static_cast<long>(k_w) * k_h;
    std::printf("sandstorm: uneven by %.2f still, %.2f blown; %ld of %ld pixels another a second on, %ld drawn again, %ld calm against still\n",
                uneven(still), uneven(blown), apart(blown, later), pixels, apart(blown, again), apart(calm, still));
    // (Measured on the software card, with an older pattern: 0.06 still, 0.39 blown (a model of this one:
    // 0.28 to 0.38 by the moment); 84 of 6144
    // pixels another by over 3 levels a second on. Veils are soft: a tenth of the murk's light, not stripes.)
    GIANT_CHECK(uneven(blown) > uneven(still) * 2.0 + 0.1);
    GIANT_CHECK(apart(blown, later) * 150 > pixels);
    GIANT_CHECK(apart(blown, again) == 0);
    GIANT_CHECK(apart(calm, still) * 50 < pixels);
    long red = 0, blue = 0;
    for (usize i = 0; i < blown.size(); i += 4) {
        red += blown[i];
        blue += blown[i + 2];
    }
    GIANT_CHECK(red > blue + blue / 5);
    // None with what falls switched off (the bit a mirror's view clears too: the frame's veils are over
    // the mirror already), and none high over the storm, where the air is clear (they were drawn
    // as strong the thinner the dust was).
    {
        const FrameInput gale = frame;
        frame.sky.wind = {22.0f, 0.0f, 0.0f};
        frame.settings.precipitation = false;
        const std::vector<u8> off = draw();
        frame.settings.precipitation = true;
        frame.view.position = {0.0, 3000.0, 0.0};
        const std::vector<u8> high = draw();
        frame.sky.dust_blown = 0.0f;
        const std::vector<u8> high_still = draw();
        std::printf("sandstorm: %ld pixels of veils with falling off, %ld from 3 km up\n", apart(off, still), apart(high, high_still));
        GIANT_CHECK(apart(off, still) * 50 < pixels);
        GIANT_CHECK(apart(high, high_still) * 50 < pixels);
        frame = gale;
    }
    // At a low sun the storm takes nearly all of its light: no white glare stands in the dust where the
    // sun is (the open horizon's glow lit it there), and the clouds before the sun are as hidden as the
    // rest (they alone were marched through the dust: a blue patch).
    {
        const FrameInput noon = frame;
        frame.sky.dust_blown = 0.0f;
        frame.sky.haze = 4.0f;
        frame.lighting.sun_light = {0.003f, 0.002f, 0.001f};
        const auto mean = [&](const std::vector<u8>& p) {
            double sum = 0.0;
            for (usize i = 0; i < p.size(); i += 4) sum += p[i + 1];
            return sum / static_cast<double>(pixels);
        };
        frame.lighting.sun_direction = normalize_or_zero(Vec3{0.0f, 0.05f, -1.0f});
        const std::vector<u8> to_sun = draw();
        frame.lighting.sun_direction = normalize_or_zero(Vec3{0.0f, 0.05f, 1.0f});
        const std::vector<u8> from_sun = draw();
        frame.lighting.sun_direction = normalize_or_zero(Vec3{0.0f, 0.05f, -1.0f});
        frame.view.orientation = quat_from_axis_angle({1.0f, 0.0f, 0.0f}, degrees_to_radians(3.0f));
        frame.view.vertical_fov_degrees = 12.0f;
        const std::vector<u8> bare = draw();
        frame.sky.cloud_cover = 0.6f;
        frame.sky.cloud_density = 0.6f;
        const std::vector<u8> clouded = draw();
        std::printf("sandstorm at a low sun: mean %.1f towards it, %.1f away; %ld of %ld pixels other with clouds before it\n", mean(to_sun),
                    mean(from_sun), apart(clouded, bare), pixels);
        GIANT_CHECK(mean(to_sun) < mean(from_sun) * 1.5 + 4.0);
        GIANT_CHECK(apart(clouded, bare) * 100 < pixels);
        frame = noon;
    }
    // Sand blown over the ground snakes: from 4 m straight over it, its light changes along the wind
    // too, not only across it (it lay in straight rays), and one slide later (4 s) it is not the
    // same picture over again.
    {
        const FrameInput storm = frame;
        std::vector<Instance> ground(1);
        ground[0].mesh = renderer->builtin(BuiltinMesh::plane);
        ground[0].scale = {16.0f, 1.0f, 16.0f};
        std::vector<Material> grey(1);
        grey[0].base_color = {0.1f, 0.1f, 0.1f};
        grey[0].roughness = 0.9f;
        frame.instances = ground;
        frame.materials = grey;
        frame.view.position = {0.0, 4.0, 0.0};
        frame.view.orientation = quat_from_axis_angle({1.0f, 0.0f, 0.0f}, -k_pi * 0.5f);
        frame.settings.precipitation = false; // (no veils in the air before it)
        frame.settings.ambient_occlusion = false;
        frame.sky.fog_density = 1e-5f;
        frame.sky.wind = {22.0f, 0.0f, 0.0f};
        frame.sky.dust_blown = 1.0f;
        double along = 0.0, across = 0.0;
        std::vector<u8> first, slide_on;
        for (int t = 0; t < 5; ++t) {
            frame.sky.time = 20.0 + t;
            const std::vector<u8> p = draw();
            for (u32 y = 0; y + 4 < k_h; ++y)
                for (u32 x = 0; x + 4 < k_w; ++x) {
                    const int here = p[(y * k_w + x) * 4 + 1];
                    along += std::abs(here - p[(y * k_w + x + 4) * 4 + 1]);
                    across += std::abs(here - p[((y + 4) * k_w + x) * 4 + 1]);
                }
            if (t == 0) first = p;
            if (t == 4) slide_on = p;
        }
        const double steps = 5.0 * (k_h - 4) * (k_w - 4);
        std::printf("blown sand: steps of %.2f along the wind, %.2f across it; %ld of %ld pixels other a slide on\n", along / steps, across / steps,
                    apart(first, slide_on), pixels);
        // (A model of the shader: 0.28 of the step across; the straight rays 0.11.)
        GIANT_CHECK(across / steps > 2.0);
        GIANT_CHECK(along > across * 0.2);
        GIANT_CHECK(along < across * 0.7);
        GIANT_CHECK(apart(first, slide_on) * 4 > pixels);
        frame = storm;
    }
    // A wall of dust seen from outside: its face in billows, where a bank of fog is smooth.
    frame.sky.dust = 0.0f;
    frame.sky.dust_blown = 0.0f;
    frame.sky.fog_density = frame.sky.outside.fog_density = 1e-5f;
    frame.sky.outside.fog_falloff = 0.002f;
    frame.sky.zone_count = 1;
    SkyZone& z = frame.sky.zones[0];
    z.z = -9000.0;
    z.radius = 6000.0f;
    z.edge = 400.0f;
    z.bank = 1.0f;
    z.here.fog_density = z.here.rest_density = 0.017f;
    z.here.fog_falloff = z.here.rest_falloff = 0.002f;
    frame.view.orientation = quat_from_axis_angle({1.0f, 0.0f, 0.0f}, degrees_to_radians(4.0f));
    frame.view.vertical_fov_degrees = 12.0f;
    const std::vector<u8> fog_bank = draw();
    z.here.dust = 1.0f;
    const std::vector<u8> dust_wall = draw();
    std::printf("dust wall: uneven by %.2f, a bank of fog %.2f\n", uneven(dust_wall), uneven(fog_bank));
    GIANT_CHECK(uneven(dust_wall) > uneven(fog_bank) + 0.5);
    GIANT_CHECK(!device->device_lost());
    GIANT_CHECK(device->validation_errors() == 0);
    device->destroy(target);
}

GIANT_TEST("render: d3d12 a giant's leg through an overcast deck clears a hole in it that stays a while, then closes") {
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
    constexpr u32 k_w = 64, k_h = 64;
    rhi::TextureDesc target_desc;
    target_desc.width = k_w;
    target_desc.height = k_h;
    target_desc.format = rhi::Format::rgba8_srgb;
    target_desc.usage = rhi::TextureUsage::render_target;
    const rhi::TextureHandle target = device->create_texture(target_desc);
    FrameInput frame = measured_frame();
    frame.settings.auto_exposure = false;
    frame.settings.bloom = false;
    // Straight up from the ground at a leg standing 200 m off, 300 m thick,
    // through a shut deck 600 to 2500 m up: the middle of the view looks up
    // inside the leg's column.
    frame.view.position = {200.0, 2.0, 0.0};
    frame.view.orientation = quat_from_axis_angle({1.0f, 0.0f, 0.0f}, degrees_to_radians(89.0f));
    frame.view.vertical_fov_degrees = 30.0f;
    frame.lighting.sun_direction = normalize_or_zero(Vec3{0.3f, 0.7f, 0.5f});
    frame.lighting.sun_light = {2.6f, 2.5f, 2.3f};
    frame.lighting.sky_light = {0.15f, 0.25f, 0.45f};
    frame.lighting.ground_light = {0.08f, 0.07f, 0.06f};
    frame.sky.on = true;
    frame.sky.sun_top = {3.0f, 3.0f, 3.0f};
    frame.sky.cloud_cover = 1.0f;
    frame.sky.cloud_density = 1.0f;
    frame.sky.cloud_base = 600.0f;
    frame.sky.cloud_top = 2500.0f;
    frame.settings.physical_sky = false;
    frame.settings.gi = false;
    frame.settings.voxel_world = false;
    frame.settings.shadows = false;
    frame.settings.antialiasing = false;
    std::vector<Occluder> leg(1);
    leg[0].a = {0.0, 0.0, 0.0};
    leg[0].b = {0.0, 4000.0, 0.0};
    leg[0].radius = 300.0f;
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
        const std::vector<u8> p = device->read_texture(target);
        // The middle of the view: how much bluer than red (sky through a hole) it is.
        if (p.size() != usize{k_w} * k_h * 4) return -1000;
        const usize i = (static_cast<usize>(k_h / 2) * k_w + k_w / 2) * 4;
        return static_cast<int>(p[i + 2]) - static_cast<int>(p[i]);
    };
    frame.sky.time = 10.0;
    const int shut = draw();
    frame.occluders = leg;
    frame.sky.time = 11.0;
    const int open = draw();
    // She steps away: the hole is still there a few seconds on...
    frame.occluders = {};
    frame.sky.time = 15.0;
    const int after = draw();
    // ...and long after, the deck is shut again.
    frame.sky.time = 15.0 + 600.0;
    const int healed = draw();
    std::printf("deck stirred: blue-red shut %d, leg in it %d, 4 s after %d, 10 min after %d\n", shut, open, after, healed);
    GIANT_CHECK(open > shut + 20);
    GIANT_CHECK(after > shut + 15);
    GIANT_CHECK(healed < shut + 5);
    GIANT_CHECK(!device->device_lost());
    GIANT_CHECK(device->validation_errors() == 0);
    device->destroy(target);
}

GIANT_TEST("render: d3d12 the aurora: green curtains in the night sky, none at 0, by day's sky or under the horizon, moving with the time") {
    rhi::DeviceDesc desc;
    desc.backend = rhi::Backend::d3d12;
    desc.software_adapter = true;
    desc.debug_layer = true;
    auto device = rhi::create_device(desc);
    if (device == nullptr) return; // not on Windows
    auto renderer = Renderer::create(*device);
    GIANT_CHECK(renderer != nullptr);
    if (renderer == nullptr) return;
    constexpr u32 k_w = 128, k_h = 96;
    rhi::TextureDesc target_desc;
    target_desc.width = k_w;
    target_desc.height = k_h;
    target_desc.format = rhi::Format::rgba8_srgb;
    target_desc.usage = rhi::TextureUsage::render_target;
    const rhi::TextureHandle target = device->create_texture(target_desc);
    // Nothing but sky, wide, 50 degrees up; a black sky with the sun down: only what the night adds.
    FrameInput frame = measured_frame();
    frame.settings.auto_exposure = false;
    frame.settings.bloom = false;
    frame.settings.physical_sky = false;
    frame.settings.gi = false;
    frame.settings.voxel_world = false;
    frame.settings.shadows = false;
    frame.settings.antialiasing = false;
    frame.view.position = {0.0, 2.0, 0.0};
    frame.view.vertical_fov_degrees = 80.0f;
    frame.lighting.sun_direction = {0.0f, -1.0f, 0.0f};
    frame.lighting.sun_light = {0.0f, 0.0f, 0.0f};
    frame.lighting.sky_light = {0.0f, 0.0f, 0.0f};
    frame.lighting.ground_light = {0.0f, 0.0f, 0.0f};
    frame.lighting.exposure = 4.0f;
    frame.sky.on = true;
    frame.sky.stars = 10.0f; // (the night's brightness times ten, at a day's exposure)
    const auto draw = [&](float pitch, float yaw, int frames = 3) {
        frame.view.orientation = quat_from_axis_angle({0.0f, 1.0f, 0.0f}, degrees_to_radians(yaw)) *
                                 quat_from_axis_angle({1.0f, 0.0f, 0.0f}, degrees_to_radians(pitch));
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
    struct Seen {
        long lit = 0, red = 0, green = 0, blue = 0;
    };
    // What the aurora adds to the stars' sky, over four ways round.
    const auto seen = [&](float aurora, double time, float pitch, int first = 0, int ways = 4) {
        Seen out;
        for (int way = first; way < first + ways; ++way) {
            frame.sky.time = time;
            frame.sky.aurora = 0.0f;
            const std::vector<u8> bare = draw(pitch, 90.0f * static_cast<float>(way));
            frame.sky.aurora = aurora;
            const std::vector<u8> with = draw(pitch, 90.0f * static_cast<float>(way));
            GIANT_CHECK(bare.size() == usize{k_w} * k_h * 4 && with.size() == bare.size());
            if (bare.size() != usize{k_w} * k_h * 4 || with.size() != bare.size()) return out;
            for (usize i = 0; i < with.size(); i += 4) {
                const int r = with[i] - bare[i], g = with[i + 1] - bare[i + 1], b = with[i + 2] - bare[i + 2];
                // (It only adds light; told by the green, as the tone mapper's toe takes a little of a
                // pixel's blue or red where the green grows.)
                GIANT_CHECK(g >= -2);
                out.lit += g > 24 ? 1 : 0;
                out.red += std::max(r, 0);
                out.green += std::max(g, 0);
                out.blue += std::max(b, 0);
            }
        }
        return out;
    };
    const long pixels = 4L * k_w * k_h;
    const Seen full = seen(1.0f, 100.0, 50.0f);
    std::printf("aurora: full lit %ld of %ld, red %ld green %ld blue %ld\n", full.lit, pixels, full.red, full.green, full.blue);
    // Curtains: some of the sky, not all of it; green before red and blue.
    GIANT_CHECK(full.lit * 100 > pixels && full.lit * 10 < pixels * 8);
    GIANT_CHECK(full.green * 10 > full.red * 13 && full.green * 10 > full.blue * 13);
    // None at 0.
    const Seen none = seen(0.0f, 100.0, 50.0f);
    GIANT_CHECK(none.lit == 0 && none.green == 0 && none.red == 0);
    // A faint one: less of it than a full one.
    const Seen faint = seen(0.3f, 100.0, 50.0f);
    std::printf("aurora: faint lit %ld, green %ld\n", faint.lit, faint.green);
    GIANT_CHECK(faint.green < full.green);
    // None under the horizon.
    const Seen under = seen(1.0f, 100.0, -50.0f);
    GIANT_CHECK(under.lit == 0 && under.green == 0);
    // None without the night's stars (the day's sky).
    frame.sky.stars = 0.0f;
    const Seen day = seen(1.0f, 100.0, 50.0f);
    GIANT_CHECK(day.lit == 0 && day.green == 0);
    frame.sky.stars = 10.0f;
    // It lies towards the pole of the stars' frame: with the pole 60 degrees up over -z (north), a
    // faint display stands in the north's sky and not the south's.
    const float pole_up = degrees_to_radians(60.0f);
    frame.sky.celestial = {Vec3{1.0f, 0.0f, 0.0f}, Vec3{0.0f, -std::cos(pole_up), -std::sin(pole_up)},
                           Vec3{0.0f, std::sin(pole_up), -std::cos(pole_up)}};
    const Seen north = seen(0.3f, 100.0, 25.0f, 0, 1);
    const Seen south = seen(0.3f, 100.0, 25.0f, 2, 1);
    std::printf("aurora: faint green to the north %ld, to the south %ld\n", north.green, south.green);
    GIANT_CHECK(north.green > 0 && north.green > south.green * 2);
    // Looking along the curtains (east), where they fold back over each other: no dark specks in
    // them (a pixel under half of the lit ones over and under it), which a crossing search that
    // stalls leaves.
    frame.sky.aurora = 1.0f;
    const std::vector<u8> along = draw(25.0f, 90.0f);
    long specks = 0, bright = 0;
    for (u32 y = 1; y + 1 < k_h && along.size() == usize{k_w} * k_h * 4; ++y) {
        for (u32 x = 0; x < k_w; ++x) {
            const int over = along[((y - 1) * k_w + x) * 4 + 1], here = along[(y * k_w + x) * 4 + 1],
                      below = along[((y + 1) * k_w + x) * 4 + 1];
            if (over > 80 && below > 80) {
                ++bright;
                specks += here * 2 < std::min(over, below) ? 1 : 0;
            }
        }
    }
    std::printf("aurora: along the curtains %ld lit pixels, %ld specks\n", bright, specks);
    GIANT_CHECK(bright > 50 && specks * 50 < bright);
    frame.sky.celestial = {Vec3{1.0f, 0.0f, 0.0f}, Vec3{0.0f, 1.0f, 0.0f}, Vec3{0.0f, 0.0f, 1.0f}};
    // It moves: a quarter of an hour on, the curtains hang elsewhere.
    frame.sky.aurora = 1.0f;
    frame.sky.time = 100.0;
    const std::vector<u8> then = draw(50.0f, 0.0f);
    frame.sky.time = 1000.0;
    const std::vector<u8> later = draw(50.0f, 0.0f);
    GIANT_CHECK(then.size() == later.size());
    long moved = 0;
    for (usize i = 0; i < then.size() && i < later.size(); i += 4) moved += std::abs(then[i + 1] - later[i + 1]) > 24 ? 1 : 0;
    std::printf("aurora: %ld pixels changed over 900 s\n", moved);
    // And it is alive from one second to the next, as a real one is: the rays stream along the
    // curtains and brighten and fade, so two seconds on a good part of the lit sky is another
    // (they swung about one place once, and over two seconds next to nothing changed). Over a
    // fifth of a second it is still nearly the same picture (no flicker), across the clock's wrap
    // (3584 s) as anywhere: no jump there.
    const auto changed = [&](double from, double to, int by) {
        frame.sky.time = from;
        const std::vector<u8> a = draw(50.0f, 0.0f);
        frame.sky.time = to;
        const std::vector<u8> b = draw(50.0f, 0.0f);
        long n = 0;
        for (usize i = 0; i < a.size() && i < b.size(); i += 4) n += std::abs(a[i + 1] - b[i + 1]) > by ? 1 : 0;
        return n;
    };
    const long lit_now = changed(100.0, 100.0, 12) + [&] {
        frame.sky.aurora = 0.0f;
        const std::vector<u8> bare = draw(50.0f, 0.0f);
        frame.sky.aurora = 1.0f;
        frame.sky.time = 100.0;
        const std::vector<u8> with = draw(50.0f, 0.0f);
        long n = 0;
        for (usize i = 0; i < bare.size() && i < with.size(); i += 4) n += with[i + 1] - bare[i + 1] > 12 ? 1 : 0;
        return n;
    }();
    const long in_two = changed(100.0, 102.0, 12);
    const long in_fifth = changed(100.0, 100.2, 12);
    const long over_wrap = changed(3583.9, 0.1, 12);
    std::printf("aurora: of %ld lit pixels %ld changed in 2 s, %ld in 0.2 s, %ld in 0.2 s over the clock's wrap\n", lit_now, in_two, in_fifth, over_wrap);
    // (A tenth of it on the software card, 173 of 1707, since the rays are soft and few as in real
    // footage: a comb of hard rays streaming changed an eighth and more, and looked stiff. The
    // curtains' own movement is told below.)
    GIANT_CHECK(lit_now > 200 && in_two * 16 > lit_now);
    GIANT_CHECK(in_fifth * 4 < in_two && over_wrap * 4 < in_two + 40);
    // The curtains themselves move, not only the rays along them: they ripple and kink as a drape
    // does, the kinks travelling (the owner: "still looks stiff"; in real-time footage a second
    // apart the line itself changes). Told by where each column's light lies (its mean row),
    // evened over nine columns: six seconds on it has shifted, far more than in a fifth of a
    // second (no jitter, no torn edge jumping about), and no more across the clock's wrap. (It
    // guards that the form moves smoothly; how much it should was judged by eye on films at real
    // speed against footage, as taller stretches and brightenings shift this measure too.)
    const auto lies = [&](double time) {
        frame.sky.time = time;
        const std::vector<u8> now = draw(50.0f, 0.0f);
        std::vector<float> row(k_w, -1.0f);
        if (now.size() != usize{k_w} * k_h * 4) return row;
        for (u32 x = 0; x < k_w; ++x) {
            double sum = 0.0, at = 0.0;
            for (u32 y = 0; y < k_h; ++y) {
                const double g = std::max(static_cast<int>(now[(usize{y} * k_w + x) * 4 + 1]) - 30, 0);
                sum += g;
                at += g * y;
            }
            row[x] = sum > 50.0 ? static_cast<float>(at / sum) : -1.0f;
        }
        return row;
    };
    const auto shifted = [&](double from, double to) {
        const std::vector<float> a = lies(from), b = lies(to);
        double total = 0.0;
        int count = 0;
        for (u32 x = 4; x + 4 < k_w; ++x) {
            double d = 0.0;
            bool whole = true;
            for (u32 i = x - 4; i <= x + 4; ++i) {
                whole = whole && a[i] >= 0.0f && b[i] >= 0.0f;
                d += a[i] - b[i];
            }
            if (!whole) continue;
            total += std::abs(d) / 9.0;
            ++count;
        }
        return count > 16 ? total / count : -1.0;
    };
    const double shape_six = shifted(100.0, 106.0);
    const double shape_fifth = shifted(100.0, 100.2);
    const double shape_wrap = shifted(3583.9, 0.1);
    std::printf("aurora: the curtains' light lies %.3f rows elsewhere 6 s on, %.3f in 0.2 s, %.3f in 0.2 s over the wrap\n", shape_six, shape_fifth, shape_wrap);
    GIANT_CHECK(shape_six > 0.25 && shape_fifth >= 0.0 && shape_six > shape_fifth * 4.0);
    GIANT_CHECK(shape_wrap >= 0.0 && shape_wrap < std::max(shape_fifth * 3.0, 0.12) && shape_wrap * 2.0 < shape_six);
    frame.sky.time = 1000.0;
    // Kept up an eighth a frame (src/aurora_map.h), it is the picture drawn whole at that time:
    // no seams between strips of different ages. (12 s in steps under the age that makes it whole:
    // rows never drawn would be 12 s old, some twenty times over the bound.)
    std::vector<u8> kept;
    for (int i = 0; i < 60; ++i) {
        frame.sky.time += 0.2;
        kept = draw(50.0f, 0.0f);
    }
    frame.sky.aurora = 0.5f; // (another strength: the map is made whole again, and again back at 1)
    draw(50.0f, 0.0f);
    frame.sky.aurora = 1.0f;
    const std::vector<u8> fresh = draw(50.0f, 0.0f);
    long apart = 0;
    for (usize i = 0; i < kept.size() && i < fresh.size(); i += 4) apart += std::abs(kept[i + 1] - fresh[i + 1]) > 12 ? 1 : 0;
    std::printf("aurora: %ld pixels of the map kept up apart from the map made whole\n", apart);
    GIANT_CHECK(kept.size() == fresh.size() && apart * 200 < static_cast<long>(k_w * k_h));
    // While its strength turns the soft map is seen (one frame, a pause: it alone): the same lights in
    // the same places.
    frame.sky.aurora = 0.995f;
    const std::vector<u8> soft = draw(50.0f, 0.0f, 1);
    long off = 0, total = 0, total_soft = 0;
    for (usize i = 0; i < soft.size() && i < fresh.size(); i += 4) {
        off += std::abs(soft[i + 1] - fresh[i + 1]) > 32 ? 1 : 0;
        total += fresh[i + 1];
        total_soft += soft[i + 1];
    }
    std::printf("aurora: the soft map %ld pixels off the sharp one, its light %ld to %ld\n", off, total_soft, total);
    GIANT_CHECK(soft.size() == fresh.size() && off * 25 < static_cast<long>(k_w * k_h) && std::abs(total_soft - total) * 20 < total);
    GIANT_CHECK(moved * 200 > static_cast<long>(k_w * k_h));
    GIANT_CHECK(!device->device_lost());
    GIANT_CHECK(device->validation_errors() == 0);
    device->destroy(target);
}

GIANT_TEST("render: d3d12 night sky: stars that turn with the sky, a moon lit by its phase") {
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
    constexpr u32 k_w = 96, k_h = 96;
    rhi::TextureDesc target_desc;
    target_desc.width = k_w;
    target_desc.height = k_h;
    target_desc.format = rhi::Format::rgba8_srgb;
    target_desc.usage = rhi::TextureUsage::render_target;
    const rhi::TextureHandle target = device->create_texture(target_desc);
    // Nothing but sky: the camera looks up, 30 degrees across.
    FrameInput frame = measured_frame();
    frame.settings.auto_exposure = false;
    frame.settings.bloom = false;
    frame.settings.physical_sky = false; // (a black sky with the sun down: only what the night adds)
    frame.settings.gi = false;
    frame.settings.voxel_world = false;
    frame.settings.shadows = false;
    frame.settings.antialiasing = false;
    frame.view.position = {0.0, 2.0, 0.0};
    frame.view.orientation = quat_from_axis_angle({1.0f, 0.0f, 0.0f}, degrees_to_radians(80.0f));
    frame.view.vertical_fov_degrees = 30.0f;
    frame.lighting.sun_direction = {0.0f, -1.0f, 0.0f};
    frame.lighting.sun_light = {0.0f, 0.0f, 0.0f};
    frame.lighting.sky_light = {0.0f, 0.0f, 0.0f};
    frame.lighting.ground_light = {0.0f, 0.0f, 0.0f};
    frame.lighting.exposure = 40.0f;
    frame.sky.on = true;
    // The sky's frame turned so overhead is the galactic pole (no Milky Way there: stars alone).
    const Vec3 pole{-0.8676f, -0.1981f, 0.4560f};
    const Vec3 across = normalize_or_zero(cross(pole, Vec3{0.0f, 0.0f, 1.0f}));
    const Vec3 third = cross(across, pole);
    // Columns: where the world's x, y (up) and z go; the rows are what the sky takes.
    const auto rows = [](const Vec3& c0, const Vec3& c1, const Vec3& c2) {
        return std::array<Vec3, 3>{Vec3{c0.x, c1.x, c2.x}, Vec3{c0.y, c1.y, c2.y}, Vec3{c0.z, c1.z, c2.z}};
    };
    frame.sky.celestial = rows(across, pole, third);
    const auto draw = [&] {
        for (int i = 0; i < 3; ++i) {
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
    const usize size = usize{k_w} * k_h * 4;
    const auto lit = [&](const std::vector<u8>& p) {
        // Pixels clearly lit, and the sum of their light.
        int count = 0;
        long sum = 0;
        for (usize i = 0; i + 3 < p.size(); i += 4) {
            const int v = p[i] + p[i + 1] + p[i + 2];
            count += v > 60 ? 1 : 0;
            sum += v;
        }
        return std::pair<int, long>{count, sum};
    };
    const auto none = draw();
    frame.sky.stars = 100.0f; // (a day's exposure here: the night's brightness times a hundred)
    const auto stars = draw();
    // The sky turned a little about the world's up: the stars move.
    const float turn = degrees_to_radians(15.0f);
    frame.sky.celestial = rows(across * std::cos(turn) + third * std::sin(turn), pole,
                               third * std::cos(turn) - across * std::sin(turn));
    const auto turned = draw();
    GIANT_CHECK(none.size() == size && stars.size() == size && turned.size() == size);
    if (none.size() == size && stars.size() == size && turned.size() == size) {
        const auto [none_count, none_sum] = lit(none);
        const auto [star_count, star_sum] = lit(stars);
        const auto [turned_count, turned_sum] = lit(turned);
        std::printf("night sky: lit pixels none %d, stars %d (sum %ld), turned %d (sum %ld)\n", none_count, star_count,
                    star_sum, turned_count, turned_sum);
        GIANT_CHECK(none_count == 0);
        // Points of light: some, on a dark sky.
        GIANT_CHECK(star_count >= 3 && star_count < static_cast<int>(k_w * k_h / 4));
        GIANT_CHECK(turned_count >= 3);
        // Somewhere they moved.
        int moved = 0;
        for (usize i = 0; i + 3 < size; i += 4) {
            const int a = stars[i] + stars[i + 1] + stars[i + 2];
            const int b = turned[i] + turned[i + 1] + turned[i + 2];
            moved += (a > 60) != (b > 60) ? 1 : 0;
        }
        GIANT_CHECK(moved > 0);
    }
    // The moon ahead, half lit from the right (+X): its right side bright, its left faint.
    frame.sky.stars = 0.0f;
    frame.sky.celestial = {Vec3{1.0f, 0.0f, 0.0f}, Vec3{0.0f, 1.0f, 0.0f}, Vec3{0.0f, 0.0f, 1.0f}};
    frame.view.orientation = quat_from_axis_angle({1.0f, 0.0f, 0.0f}, degrees_to_radians(30.0f));
    frame.view.vertical_fov_degrees = 2.0f;
    const Vec3 ahead = rotate(frame.view.orientation, Vec3{0.0f, 0.0f, -1.0f});
    frame.lighting.sun_direction = ahead;
    frame.lighting.sun_light = {0.08f, 0.08f, 0.08f};
    frame.lighting.exposure = 0.01f; // (the disc is drawn 2000 times its light: the moon's face just white)
    frame.sky.moon = true;
    frame.sky.moon_sun = {1.0f, 0.0f, 0.0f};
    frame.sky.moon_lit = 0.5f;
    const auto moon = draw();
    GIANT_CHECK(moon.size() == size);
    if (moon.size() == size) {
        const auto px = [&](u32 x, u32 y) {
            const usize i = (static_cast<usize>(y) * k_w + x) * 4;
            return moon[i] + moon[i + 1] + moon[i + 2];
        };
        const u32 c = k_w / 2;
        // The disc is about 0.52 degrees across: some 25 pixels at 2 degrees over 96.
        const int right = px(c + 6, c), left = px(c - 6, c), centre = px(c, c), outside = px(c + 30, c);
        std::printf("moon: left %d centre %d right %d outside %d\n", left, centre, right, outside);
        GIANT_CHECK(right > 150 && right > left + 100);
        GIANT_CHECK(outside < 30);
        GIANT_CHECK(px(c + 14, c) < 30); // its true size: 0.26 degrees in radius
    }
    // A thin crescent: less light, but its lit face as bright (the phase counted once).
    frame.sky.moon_lit = 0.1f;
    frame.lighting.sun_light = {0.016f, 0.016f, 0.016f};
    frame.sky.moon_sun = normalize_or_zero(Vec3{1.0f, 0.0f, 0.0f} + ahead); // (the sun beyond it, to the right)
    const auto crescent = draw();
    GIANT_CHECK(crescent.size() == size);
    if (crescent.size() == size) {
        // The lit edge on the right.
        const usize i = (static_cast<usize>(k_h / 2) * k_w + k_w / 2 + 10) * 4;
        std::printf("crescent: edge %d %d %d\n", crescent[i], crescent[i + 1], crescent[i + 2]);
        GIANT_CHECK(crescent[i] + crescent[i + 1] + crescent[i + 2] > 150);
    }
    frame.sky.sun_top = {0.0f, 0.0f, 0.0f}; // (no air lit: the discs alone)
    // The sun, the moon coming over it from the upper right: the lower left still shines as bright as the whole
    // sun; at the full the moon's face is dark, the corona round it paler outwards. No stars on either.
    frame.sky.moon = false;
    frame.sky.moon_lit = 1.0f;
    const auto sun_with = [&](float eclipse, float light, float dark, float exposure) {
        frame.sky.eclipse = eclipse;
        frame.sky.eclipse_light = light;
        frame.sky.eclipse_dark = dark;
        frame.lighting.sun_light = Vec3{0.08f, 0.08f, 0.08f} * light;
        frame.lighting.exposure = exposure;
        const auto image = draw();
        GIANT_CHECK(image.size() == size);
        return [image](int x, int y) {
            const usize i = (static_cast<usize>(48 - y) * k_w + static_cast<usize>(48 + x)) * 4;
            return i + 2 < image.size() ? image[i] + image[i + 1] + image[i + 2] : -1;
        };
    };
    const auto whole = sun_with(0.0f, 1.0f, 0.0f, 0.01f), half = sun_with(0.5f, 0.58f, 0.0f, 0.01f), other = sun_with(-0.5f, 0.58f, 0.0f, 0.01f);
    std::printf("eclipse: whole %d %d, half %d %d, from the other side %d %d\n", whole(-8, -4), whole(8, 4), half(-8, -4), half(8, 4), other(-8, -4), other(8, 4));
    GIANT_CHECK(whole(-8, -4) > 150 && whole(8, 4) > 150);
    GIANT_CHECK(half(-8, -4) >= whole(-8, -4) - 6 && half(8, 4) < 30);
    GIANT_CHECK(other(8, 4) >= whole(8, 4) - 6 && other(-8, -4) < 30);
    const auto full = sun_with(1.0f, 0.002f, 1.0f, 40.0f);
    std::printf("eclipse: total, middle %d, corona %d and %d, further %d and %d\n", full(0, 0), full(17, 0), full(-17, 0), full(34, 0), full(-34, 0));
    GIANT_CHECK(full(0, 0) < 60 && full(17, 0) > full(0, 0) + 60 && full(-17, 0) > full(0, 0) + 60);
    GIANT_CHECK(full(34, 0) + 20 < full(17, 0) && full(-34, 0) + 20 < full(-17, 0));
    // As a player sees it, pixels wider than the two discs' edges are apart: no ring of the sun shines round the moon.
    frame.view.vertical_fov_degrees = 20.0f;
    const auto seen_small = sun_with(1.0f, 0.002f, 1.0f, 0.4f);
    int brightest = 0;
    for (int y = -8; y <= 8; ++y) {
        for (int x = -8; x <= 8; ++x) brightest = std::max(brightest, seen_small(x, y));
    }
    std::printf("eclipse: total, 20 degrees across, brightest %d\n", brightest);
    GIANT_CHECK(brightest < 120);
    frame.sky.eclipse = std::nanf(""); // (nothing it is given breaks the sky)
    frame.sky.eclipse_light = 0.0f;
    (void)draw();
    GIANT_CHECK(!device->device_lost());
    GIANT_CHECK(device->validation_errors() == 0);
    device->destroy(target);
}

GIANT_TEST("render: d3d12 physical sky: a brighter sky, far ground fading blue through the air, ambient from the sky") {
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
    constexpr u32 k_w = 64, k_h = 48;
    rhi::TextureDesc target_desc;
    target_desc.width = k_w;
    target_desc.height = k_h;
    target_desc.format = rhi::Format::rgba8_srgb;
    target_desc.usage = rhi::TextureUsage::render_target;
    const rhi::TextureHandle target = device->create_texture(target_desc);
    // A dark ground 20 km out each way; the camera 300 m up looking 10 degrees down: the sky at
    // the top, the ground about 7 km off a little under the middle, about 440 m off at the bottom.
    // (Dark, so the air shows as a blue haze over it: a sunlit ground brighter than the horizon sky
    // would fade toward that dimmer sky, losing as much blue as the air adds.)
    std::vector<Instance> instances(1);
    instances[0].mesh = renderer->builtin(BuiltinMesh::plane);
    instances[0].scale = {40000.0f, 1.0f, 40000.0f};
    instances[0].always_mesh = true;
    std::vector<Material> materials(1);
    materials[0].base_color = {0.1f, 0.1f, 0.1f};
    materials[0].roughness = 0.9f;
    FrameInput frame = measured_frame();
    frame.settings.auto_exposure = false; // (Lighting::exposure alone, no bloom: the colours checked hold)
    frame.settings.bloom = false;
    frame.view.position = {1000.0, 300.0, -500.0};
    frame.view.orientation = quat_from_axis_angle({1.0f, 0.0f, 0.0f}, degrees_to_radians(-10.0f));
    frame.view.vertical_fov_degrees = 70.0f;
    frame.instances = instances;
    frame.materials = materials;
    frame.lighting.sun_direction = normalize_or_zero(Vec3{0.2f, 0.7f, -0.6f});
    frame.lighting.sun_light = {2.6f, 2.5f, 2.3f};
    frame.lighting.sky_light = {0.15f, 0.25f, 0.45f};
    frame.lighting.ground_light = {0.08f, 0.07f, 0.06f};
    frame.sky.on = true;
    frame.sky.sun_top = {3.0f, 3.0f, 3.0f};
    frame.settings.gi = false;
    frame.settings.voxel_world = false;
    frame.settings.shadows = false;
    frame.settings.antialiasing = false;
    const auto draw = [&] {
        for (int i = 0; i < 4; ++i) { // (the ambient table is read from the frame after it is first filled)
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
    frame.settings.physical_sky = false;
    const auto flat = draw();
    GIANT_CHECK(!renderer->last_stats().physical_sky);
    frame.settings.physical_sky = true;
    const auto physical = draw();
    GIANT_CHECK(renderer->last_stats().physical_sky);
    // The same with no light from the sky at all: the ambient is the sky's, not sky_light's.
    frame.lighting.sky_light = {0.0f, 0.0f, 0.0f};
    frame.lighting.ground_light = {0.0f, 0.0f, 0.0f};
    const auto unlit_flat = draw();
    const usize size = usize{k_w} * k_h * 4;
    GIANT_CHECK(flat.size() == size && physical.size() == size && unlit_flat.size() == size);
    if (flat.size() == size && physical.size() == size && unlit_flat.size() == size) {
        const auto px = [](const std::vector<u8>& p, u32 x, u32 y) {
            const usize i = (static_cast<usize>(y) * k_w + x) * 4;
            return std::array<int, 3>{p[i], p[i + 1], p[i + 2]};
        };
        const auto print = [&](const char* what, const std::vector<u8>& p) {
            const auto up = px(p, k_w / 2, 2);
            const auto near = px(p, k_w / 2, k_h - 2);
            const auto far = px(p, k_w / 2, 19);
            std::printf("physical sky %s: up %d %d %d, ground near %d %d %d, ground far %d %d %d\n", what, up[0], up[1],
                        up[2], near[0], near[1], near[2], far[0], far[1], far[2]);
        };
        print("off", flat);
        print("on", physical);
        print("on, no flat colours", unlit_flat);
        const auto sum = [](const std::array<int, 3>& c) { return c[0] + c[1] + c[2]; };
        // The sky overhead: still blue, and no darker for the light scattered many times.
        const auto up_on = px(physical, k_w / 2, 2);
        const auto up_off = px(flat, k_w / 2, 2);
        GIANT_CHECK(up_on[2] > up_on[0] + 20);
        GIANT_CHECK(sum(up_on) >= sum(up_off));
        // The far ground: bluer than the near ground through the air (more than without it).
        const auto near_on = px(physical, k_w / 2, k_h - 2);
        const auto far_on = px(physical, k_w / 2, 19);
        const auto near_off = px(flat, k_w / 2, k_h - 2);
        const auto far_off = px(flat, k_w / 2, 19);
        GIANT_CHECK((far_on[2] - far_on[0]) - (near_on[2] - near_on[0]) >
                    (far_off[2] - far_off[0]) - (near_off[2] - near_off[0]));
        // The ambient light is the sky's: without the flat colours the near ground is as lit as with them.
        const auto near_unlit = px(unlit_flat, k_w / 2, k_h - 2);
        GIANT_CHECK(std::abs(sum(near_unlit) - sum(near_on)) <= 6);
        GIANT_CHECK(sum(near_on) > 60);
    }
    // With no ground of the scene's at all: under the horizon is the land the sky itself stands over,
    // sunlit (not the near black of the little air between: what showed past a world's edge from high up).
    frame.instances = {};
    const auto bare = draw();
    // Of the colour given, and dark once the sun is well down.
    frame.sky.ground_color = {0.1f, 0.5f, 0.1f};
    const auto green = draw();
    frame.lighting.sun_direction = normalize_or_zero(Vec3{0.2f, -0.3f, -0.6f});
    frame.lighting.sky_light = {0.012f, 0.016f, 0.02f}; // (the night's: the stars')
    const auto night = draw();
    GIANT_CHECK(bare.size() == size && green.size() == size && night.size() == size);
    if (bare.size() == size && green.size() == size && night.size() == size) {
        const usize under = (static_cast<usize>(k_h - 2) * k_w + k_w / 2) * 4;
        std::printf("physical sky, no ground: under the horizon %d %d %d, green land %d %d %d, sun down %d %d %d\n",
                    bare[under], bare[under + 1], bare[under + 2], green[under], green[under + 1], green[under + 2],
                    night[under], night[under + 1], night[under + 2]);
        GIANT_CHECK(bare[under] + bare[under + 1] + bare[under + 2] > 60);
        GIANT_CHECK(green[under + 1] > green[under] + 20 && green[under + 1] > green[under + 2] + 10);
        GIANT_CHECK(night[under] + night[under + 1] + night[under + 2] < (bare[under] + bare[under + 1] + bare[under + 2]) / 3);
        // At night the sky shows the light it gives: the land under it is the darker of the two.
        // (Its glow is brightest along the horizon and falls away overhead, but not to black.)
        const usize over = (usize{2} * k_w + k_w / 2) * 4;
        int brightest = 0;
        for (u32 y = 0; y < k_h; ++y) {
            const usize i = (static_cast<usize>(y) * k_w + k_w / 2) * 4;
            brightest = std::max(brightest, night[i] + night[i + 1] + night[i + 2]);
        }
        std::printf("physical sky at night: sky overhead %d %d %d, the brightest down the middle %d\n", night[over],
                    night[over + 1], night[over + 2], brightest);
        GIANT_CHECK(brightest * 3 > (night[under] + night[under + 1] + night[under + 2]) * 4);
        GIANT_CHECK(night[over] + night[over + 1] + night[over + 2] > 0);
    }
    GIANT_CHECK(!device->device_lost());
    GIANT_CHECK(device->validation_errors() == 0);
    device->destroy(target);
}

GIANT_TEST("render: dust puffs given are counted, bad ones and those past the cap left out (null device)") {
    rhi::DeviceDesc desc;
    desc.backend = rhi::Backend::null;
    auto device = rhi::create_device(desc);
    auto renderer = Renderer::create(*device);
    GIANT_CHECK(renderer != nullptr);
    if (renderer == nullptr) {
        return;
    }
    rhi::TextureDesc target_desc;
    target_desc.width = 32;
    target_desc.height = 16;
    target_desc.format = rhi::Format::rgba8_srgb;
    target_desc.usage = rhi::TextureUsage::render_target;
    const rhi::TextureHandle target = device->create_texture(target_desc);
    std::vector<Instance> instances(1);
    instances[0].mesh = renderer->builtin(BuiltinMesh::cube);
    instances[0].position = {0.0, 0.0, -6.0};
    std::vector<DustPuff> dust(40);
    for (usize i = 0; i < dust.size(); ++i) dust[i].center = {0.0, 0.0, -10.0 - static_cast<double>(i)};
    dust[1].radius = std::numeric_limits<float>::quiet_NaN();
    dust[2].density = 0.0f;
    FrameInput frame = measured_frame();
    frame.instances = instances;
    frame.dust = dust;
    const auto draw = [&] {
        rhi::CommandList* cmd = device->begin_frame(nullptr);
        GIANT_CHECK(cmd != nullptr);
        if (cmd != nullptr) {
            renderer->render(*cmd, target, frame);
            device->end_frame();
        }
    };
    draw();
    GIANT_CHECK(renderer->last_stats().dust_puffs == k_max_dust_puffs - 2); // the first 32, two of them bad
    frame.settings.debug_view = DebugView::clusters; // not lit: no dust
    draw();
    GIANT_CHECK(renderer->last_stats().dust_puffs == 0);
    device->destroy(target);
}

GIANT_TEST("render: local lights in view are counted, lit views only, and can be turned off (null device)") {
    rhi::DeviceDesc desc;
    desc.backend = rhi::Backend::null;
    auto device = rhi::create_device(desc);
    auto renderer = Renderer::create(*device);
    GIANT_CHECK(renderer != nullptr);
    if (renderer == nullptr) {
        return;
    }
    rhi::TextureDesc target_desc;
    target_desc.width = 32;
    target_desc.height = 16;
    target_desc.format = rhi::Format::rgba8_srgb;
    target_desc.usage = rhi::TextureUsage::render_target;
    const rhi::TextureHandle target = device->create_texture(target_desc);
    std::vector<Instance> instances(1);
    instances[0].mesh = renderer->builtin(BuiltinMesh::cube);
    instances[0].position = {0.0, 0.0, -6.0};
    std::vector<LocalLight> lights(3);
    lights[0].position = {0.0, 1.0, -5.0};
    lights[1].position = {0.0, 1.0, 50.0}; // behind the camera
    lights[2].position = {2.0, 0.0, -8.0};
    lights[2].kind = LightKind::spot;
    FrameInput frame = measured_frame();
    frame.instances = instances;
    frame.lights = lights;
    const auto draw = [&] {
        rhi::CommandList* cmd = device->begin_frame(nullptr);
        GIANT_CHECK(cmd != nullptr);
        if (cmd != nullptr) {
            renderer->render(*cmd, target, frame);
            device->end_frame();
        }
    };
    draw();
    GIANT_CHECK(renderer->last_stats().lights == 2 && !renderer->last_stats().light_overflow);
    frame.settings.debug_view = DebugView::lighting; // the light alone: lamps too
    draw();
    GIANT_CHECK(renderer->last_stats().lights == 2);
    frame.settings.debug_view = DebugView::clusters; // not lit: none
    draw();
    GIANT_CHECK(renderer->last_stats().lights == 0);
    frame.settings.debug_view = DebugView::lit;
    frame.settings.local_lights = false;
    draw();
    GIANT_CHECK(renderer->last_stats().lights == 0);
    device->destroy(target);
}

GIANT_TEST("render: lamps hidden behind walls: none on a device that draws nothing (null device)") {
    rhi::DeviceDesc desc;
    desc.backend = rhi::Backend::null;
    auto device = rhi::create_device(desc);
    auto renderer = Renderer::create(*device);
    GIANT_CHECK(renderer != nullptr);
    if (renderer == nullptr) return;
    rhi::TextureDesc target_desc;
    target_desc.width = 64;
    target_desc.height = 32;
    target_desc.format = rhi::Format::rgba8_srgb;
    target_desc.usage = rhi::TextureUsage::render_target;
    const rhi::TextureHandle target = device->create_texture(target_desc);
    std::vector<Instance> instances(1);
    instances[0].mesh = renderer->builtin(BuiltinMesh::cube);
    instances[0].position = {0.0, 0.0, -3.0};
    instances[0].scale = {20.0f, 6.0f, 0.3f};
    std::vector<LocalLight> lights(2);
    lights[0].position = {0.0, 1.0, -2.0};
    lights[1].position = {0.0, 1.0, -20.0};
    FrameInput frame = measured_frame();
    frame.instances = instances;
    frame.lights = lights;
    for (int i = 0; i < 8; ++i) {
        rhi::CommandList* cmd = device->begin_frame(nullptr);
        GIANT_CHECK(cmd != nullptr);
        if (cmd == nullptr) break;
        renderer->render(*cmd, target, frame);
        device->end_frame();
        // (The null device's depth reads as the sky: nothing is ever hidden behind it.)
        GIANT_CHECK(renderer->last_stats().lights == 2 && renderer->last_stats().lights_hidden == 0);
    }
    device->destroy(target);
}

GIANT_TEST("render: d3d12 a lamp shines out of its own bulb and lantern, and a wall close by still stops it") {
    rhi::DeviceDesc desc;
    desc.backend = rhi::Backend::d3d12;
    desc.software_adapter = true;
    desc.debug_layer = true;
    auto device = rhi::create_device(desc);
    if (device == nullptr) return; // not on Windows
    auto renderer = Renderer::create(*device);
    GIANT_CHECK(renderer != nullptr);
    if (renderer == nullptr) return;
    constexpr u32 k_w = 128, k_h = 64;
    rhi::TextureDesc target_desc;
    target_desc.width = k_w;
    target_desc.height = k_h;
    target_desc.format = rhi::Format::rgba8_srgb;
    target_desc.usage = rhi::TextureUsage::render_target;
    const rhi::TextureHandle target = device->create_texture(target_desc);
    // Looking straight down at a floor: a wall across its middle (x 700), a lamp 0.4 m to its left in
    // what may house it. The picture's left is lit when the light comes out, its right when it leaks.
    std::vector<Instance> instances(2);
    instances[0].mesh = renderer->builtin(BuiltinMesh::plane);
    instances[0].position = DVec3{700.0, 0.0, -20.0};
    instances[0].scale = {40.0f, 1.0f, 40.0f};
    instances[1].mesh = renderer->builtin(BuiltinMesh::cube);
    instances[1].position = DVec3{700.0, 2.0, -20.0};
    instances[1].scale = {0.1f, 4.0f, 40.0f};
    std::vector<Material> materials(1);
    materials[0].base_color = {0.8f, 0.8f, 0.8f};
    materials[0].roughness = 0.9f;
    std::vector<LocalLight> lights(1);
    lights[0].position = {699.6, 1.0, -20.0};
    lights[0].intensity = 30.0f;
    lights[0].range = 8.0f;
    lights[0].shadow_id = 9;
    FrameInput frame = measured_frame();
    frame.settings.auto_exposure = false;
    frame.settings.bloom = false;
    frame.settings.gi = false;
    frame.settings.physical_sky = false;
    frame.settings.reflections = false;
    frame.settings.screen_space_reflections = false;
    frame.settings.antialiasing = false;
    frame.view.position = {700.0, 9.0, -20.0};
    frame.view.orientation = {-0.70710678f, 0.0f, 0.0f, 0.70710678f}; // (x, y, z, w: a quarter turn down)
    frame.materials = materials;
    frame.lights = lights;
    frame.lighting.background = {0.0f, 0.0f, 0.0f};
    frame.lighting.sun_direction = {0.0f, 1.0f, 0.0f};
    frame.lighting.sun_light = {0.0f, 0.0f, 0.0f};
    frame.lighting.sky_light = {0.0f, 0.0f, 0.0f};
    frame.lighting.ground_light = {0.0f, 0.0f, 0.0f};
    struct Sides {
        double left = 0.0, right = 0.0;
    };
    // The floor's mean green 2.6 to 6.5 m either side of the wall (the lantern, by the wall, not in it).
    int frames = 6, edge = 0; // (edge: where the floor turns from lit to dark most, columns from the wall)
    const auto sides = [&](const char* what) {
        for (int i = 0; i < frames; ++i) {
            frame.lights = lights;
            frame.instances = instances;
            rhi::CommandList* cmd = device->begin_frame(nullptr);
            GIANT_CHECK(cmd != nullptr);
            if (cmd != nullptr) {
                renderer->render(*cmd, target, frame);
                device->end_frame();
            }
        }
        device->wait_idle();
        const std::vector<u8> p = device->read_texture(target);
        Sides s;
        u32 n = 0;
        for (u32 y = k_h / 4; y < k_h * 3 / 4; ++y) {
            for (u32 d = 16; d < 40; ++d, ++n) {
                s.left += p[(usize{y} * k_w + k_w / 2 - d) * 4 + 1];
                s.right += p[(usize{y} * k_w + k_w / 2 + d) * 4 + 1];
            }
        }
        s.left /= n;
        s.right /= n;
        int most = 0;
        for (u32 d = 20; d < 50; ++d) {
            const auto at = [&](u32 c) { return int(p[(usize{k_h / 2} * k_w + k_w / 2 - c) * 4 + 1]); };
            if (at(d + 1) - at(d) > most) {
                most = at(d + 1) - at(d);
                edge = int(d);
            }
        }
        std::printf("    %s: this side of the wall %.1f, past it %.1f\n", what, s.left, s.right);
        return s;
    };
    const Sides bare = sides("a bare lamp");
    GIANT_CHECK(bare.left > 20.0 && bare.right < 1.0);
    // In a box: dark, unless the box is its housing. Turned and stretched, the same.
    instances.push_back(instances[1]);
    instances[2].position = lights[0].position;
    instances[2].scale = {0.3f, 0.4f, 0.3f};
    const Sides shut = sides("shut in a box");
    GIANT_CHECK(shut.left < 1.0 && shut.right < 1.0);
    lights[0].shadow_housing = 0.5f;
    instances[2].position.y += 0.01; // (moved: its shadows are drawn again)
    const Sides lantern = sides("in its lantern");
    GIANT_CHECK(lantern.left > bare.left * 0.9 && lantern.right < 1.0);
    instances[2].rotation = {0.0f, 0.38268343f, 0.0f, 0.92387953f};
    instances[2].scale = {0.2f, -0.5f, 0.35f};
    const Sides turned = sides("in a turned one");
    GIANT_CHECK(turned.left > bare.left * 0.9 && turned.right < 1.0);
    // Moved, its shadow still the one drawn before (another lamp comes and takes the turn): looked
    // up from where it was drawn. A low wall between ends its shadow at the same place on the
    // floor, and past the tall one it stays dark.
    instances.push_back(instances[1]);
    instances[3].position = {698.6, 0.4, -20.0};
    instances[3].scale = {0.05f, 0.8f, 40.0f};
    sides("behind a low wall");
    const int still = edge;
    lights.push_back(lights[0]);
    lights[1].position = {699.6, 1.0, -8.0};
    lights[1].shadow_id = 10;
    lights[0].position.x -= 0.38;
    instances[2].position = lights[0].position;
    frame.settings.local_shadow_faces_per_frame = 1;
    frames = 1;
    const Sides swinging = sides("the same, moved, its old shadow standing in");
    std::printf("    the low wall's shadow ends %d columns from the tall one, then %d\n", still, edge);
    GIANT_CHECK(swinging.right < 1.0 && std::abs(edge - still) <= 1);
    frame.settings.local_shadow_faces_per_frame = 24;
    frames = 6;
    const Sides after = sides("the same, drawn again");
    std::printf("    drawn again: %d\n", edge);
    GIANT_CHECK(after.right < 1.0 && edge < still - 4);
    lights.pop_back();
    instances.pop_back();
    // A long panel, its lamp inside, along the wall and 5 cm from it: the wall still casts.
    instances[2].rotation = {};
    instances[2].position = lights[0].position = {699.85, 1.0, -20.0};
    instances[2].scale = {0.1f, 0.05f, 3.0f};
    lights[0].shadow_near = 0.05f;
    lights[0].shadow_housing = 2.63f; // (its radius 2.598)
    const Sides panel = sides("in a long panel by the wall");
    GIANT_CHECK(panel.left > 20.0 && panel.right < 1.0);
    // One mesh round them both, a room somewhat smaller than the panel is long: it casts.
    instances.push_back(instances[2]);
    instances[3].position = {699.6, 1.0, -20.0};
    instances[3].scale = {0.9f, 1.9f, 0.9f};
    const Sides room = sides("in a long panel in a closed room");
    GIANT_CHECK(room.left < 1.0 && room.right < 1.0);
    instances.pop_back();
    // The same panel, the lamp on its underside: it is not in it, and the panel casts upwards only.
    lights[0].position.y -= 0.025;
    lights[0].shadow_near = 0.02f;
    const Sides under = sides("on a panel's underside");
    GIANT_CHECK(under.left > 20.0 && under.right < 1.0);
    // No larger than told: a larger box it is in casts.
    instances[2].position = lights[0].position = {699.6, 1.0, -20.0};
    instances[2].scale = {0.6f, 0.6f, 0.6f};
    lights[0].shadow_near = 0.1f;
    lights[0].shadow_housing = 0.5f;
    const Sides larger = sides("in a box past its housing");
    GIANT_CHECK(larger.left < 1.0 && larger.right < 1.0);
    device->destroy(target);
}

GIANT_TEST("render: d3d12 a lamp behind a wall is left out, the picture the same; out from behind it, back at once") {
    rhi::DeviceDesc desc;
    desc.backend = rhi::Backend::d3d12;
    desc.software_adapter = true;
    desc.debug_layer = true;
    auto device = rhi::create_device(desc);
    if (device == nullptr) return; // not on Windows
    auto renderer = Renderer::create(*device);
    GIANT_CHECK(renderer != nullptr);
    if (renderer == nullptr) return;
    constexpr u32 k_w = 128, k_h = 64;
    rhi::TextureDesc target_desc;
    target_desc.width = k_w;
    target_desc.height = k_h;
    target_desc.format = rhi::Format::rgba8_srgb;
    target_desc.usage = rhi::TextureUsage::render_target;
    const rhi::TextureHandle target = device->create_texture(target_desc);
    // A floor, a wall 6 m ahead across the whole view, a lamp before it and three in the room behind.
    std::vector<Instance> instances(2);
    instances[0].mesh = renderer->builtin(BuiltinMesh::plane);
    instances[0].position = DVec3{700.0, 0.0, -20.0};
    instances[0].scale = {80.0f, 1.0f, 80.0f};
    instances[1].mesh = renderer->builtin(BuiltinMesh::cube);
    instances[1].position = DVec3{700.0, 4.0, -6.0};
    instances[1].scale = {60.0f, 8.0f, 0.4f};
    std::vector<Material> materials(1);
    materials[0].base_color = {0.8f, 0.8f, 0.8f};
    materials[0].roughness = 0.9f;
    std::vector<LocalLight> lights(4);
    lights[0].position = {700.0, 1.0, -3.0};
    lights[0].range = 2.5f;
    for (u32 i = 1; i < 4; ++i) {
        lights[i].position = {698.0 + 2.0 * i - 2.0, 1.5, -12.0};
        lights[i].range = 3.0f;
        lights[i].shadow_id = 40 + i;
    }
    FrameInput frame = measured_frame();
    frame.settings.auto_exposure = false;
    frame.settings.bloom = false;
    frame.settings.gi = false;
    frame.settings.physical_sky = false;
    frame.settings.reflections = false;
    frame.settings.screen_space_reflections = false;
    frame.settings.antialiasing = false;
    frame.view.position = {700.0, 1.6, 0.0};
    frame.instances = instances;
    frame.materials = materials;
    frame.lights = lights;
    frame.lighting.background = {0.0f, 0.0f, 0.0f};
    frame.lighting.sun_direction = {0.0f, 1.0f, 0.0f};
    frame.lighting.sun_light = {0.0f, 0.0f, 0.0f};
    frame.lighting.sky_light = {0.0f, 0.0f, 0.0f};
    frame.lighting.ground_light = {0.0f, 0.0f, 0.0f};
    const auto draw = [&](int frames) {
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
    const std::vector<u8> hiding = draw(12);
    const RenderStats hid = renderer->last_stats();
    std::printf("    behind the wall: lights %u, hidden %u\n", hid.lights, hid.lights_hidden);
    GIANT_CHECK(hid.lights == 1 && hid.lights_hidden == 3);
    frame.settings.light_occlusion = false;
    const std::vector<u8> every = draw(12);
    GIANT_CHECK(renderer->last_stats().lights == 4 && renderer->last_stats().lights_hidden == 0);
    // The same picture: the hidden lamps lit nothing that shows.
    int worst = 0;
    for (usize i = 0; i < hiding.size() && i < every.size(); ++i) worst = std::max(worst, std::abs(int(hiding[i]) - int(every[i])));
    std::printf("    picture with and without hiding: at most %d apart\n", worst);
    GIANT_CHECK(hiding.size() == every.size() && worst <= 1);
    // Occlusion culling off: nothing is hidden.
    frame.settings.light_occlusion = true;
    frame.settings.occlusion_culling = false;
    draw(6);
    GIANT_CHECK(renderer->last_stats().lights == 4 && renderer->last_stats().lights_hidden == 0);
    frame.settings.occlusion_culling = true;
    draw(12);
    GIANT_CHECK(renderer->last_stats().lights_hidden == 3);
    // The camera through the wall's plane in one frame (a teleport): never hidden from a copy
    // drawn on the other side; seen in the first frame.
    frame.view.position = {700.0, 1.6, -10.0};
    draw(1);
    GIANT_CHECK(renderer->last_stats().lights_hidden == 0 && renderer->last_stats().lights >= 3);
    // The window changes size: copies of the old size are never read.
    target_desc.width = 96;
    const rhi::TextureHandle smaller = device->create_texture(target_desc);
    frame.view.position = {700.0, 1.6, 0.0};
    for (int i = 0; i < 12; ++i) {
        rhi::CommandList* cmd = device->begin_frame(nullptr);
        if (cmd == nullptr) break;
        renderer->render(*cmd, (i & 1) != 0 ? smaller : target, frame);
        device->end_frame();
    }
    device->wait_idle();
    GIANT_CHECK(renderer->last_stats().lights + renderer->last_stats().lights_hidden == 4);
    device->destroy(smaller);
    device->destroy(target);
}

GIANT_TEST("render: d3d12 a lamp in a closed room whose reach comes through the wall is hidden once its shadow is read") {
    rhi::DeviceDesc desc;
    desc.backend = rhi::Backend::d3d12;
    desc.software_adapter = true;
    desc.debug_layer = true;
    auto device = rhi::create_device(desc);
    if (device == nullptr) return; // not on Windows
    auto renderer = Renderer::create(*device);
    GIANT_CHECK(renderer != nullptr);
    if (renderer == nullptr) return;
    rhi::TextureDesc target_desc;
    target_desc.width = 128;
    target_desc.height = 64;
    target_desc.format = rhi::Format::rgba8_srgb;
    target_desc.usage = rhi::TextureUsage::render_target;
    const rhi::TextureHandle target = device->create_texture(target_desc);
    // A floor; a room 12 m wide, 4 m tall and 12 m deep behind a wall 6 m ahead (its front wall
    // across the whole view), closed all round; a lamp in it whose 10 m reach comes through the
    // front wall to 2 m from the camera (its sphere is never hidden).
    std::vector<Instance> instances;
    const auto add = [&](BuiltinMesh m, const DVec3& p, const Vec3& scale) {
        Instance i;
        i.mesh = renderer->builtin(m);
        i.position = p;
        i.scale = scale;
        instances.push_back(i);
    };
    add(BuiltinMesh::plane, {500.0, 0.0, -20.0}, {80.0f, 1.0f, 80.0f});
    add(BuiltinMesh::cube, {500.0, 4.0, -6.0}, {60.0f, 8.0f, 0.4f});   // front wall
    add(BuiltinMesh::cube, {500.0, 2.0, -18.2}, {12.4f, 4.0f, 0.4f});  // back
    add(BuiltinMesh::cube, {493.8, 2.0, -12.0}, {0.4f, 4.0f, 12.4f});  // sides
    add(BuiltinMesh::cube, {506.2, 2.0, -12.0}, {0.4f, 4.0f, 12.4f});
    add(BuiltinMesh::cube, {500.0, 4.2, -12.0}, {12.8f, 0.4f, 12.8f}); // ceiling
    std::vector<Material> materials(1);
    materials[0].base_color = {0.8f, 0.8f, 0.8f};
    materials[0].roughness = 0.9f;
    std::vector<LocalLight> lights(1);
    lights[0].position = {500.0, 2.0, -12.0};
    lights[0].range = 10.0f;
    lights[0].shadow_id = 77;
    FrameInput frame = measured_frame();
    frame.settings.auto_exposure = false;
    frame.settings.bloom = false;
    frame.settings.gi = false;
    frame.settings.physical_sky = false;
    frame.settings.reflections = false;
    frame.settings.screen_space_reflections = false;
    frame.settings.antialiasing = false;
    frame.view.position = {500.0, 1.6, 0.0};
    frame.instances = instances;
    frame.materials = materials;
    frame.lights = lights;
    frame.lighting.background = {0.0f, 0.0f, 0.0f};
    frame.lighting.sun_direction = {0.0f, 1.0f, 0.0f};
    frame.lighting.sun_light = {0.0f, 0.0f, 0.0f};
    frame.lighting.sky_light = {0.0f, 0.0f, 0.0f};
    frame.lighting.ground_light = {0.0f, 0.0f, 0.0f};
    const auto draw = [&](int frames) {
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
    const std::vector<u8> hiding = draw(24);
    const RenderStats hid = renderer->last_stats();
    std::printf("    in its room: lights %u, hidden %u\n", hid.lights, hid.lights_hidden);
    GIANT_CHECK(hid.lights == 0 && hid.lights_hidden == 1);
    // The same picture with it shaded: its light never came through the wall.
    frame.settings.light_occlusion = false;
    const std::vector<u8> every = draw(24);
    GIANT_CHECK(renderer->last_stats().lights == 1);
    int worst = 0;
    for (usize i = 0; i < hiding.size() && i < every.size(); ++i) worst = std::max(worst, std::abs(int(hiding[i]) - int(every[i])));
    std::printf("    picture with and without: at most %d apart\n", worst);
    GIANT_CHECK(hiding.size() == every.size() && worst <= 1);
    // The front wall taken away: shaded again within a few frames (its box grows by all the
    // wall may have shadowed; the depth the CPU tests against is two frames old).
    frame.settings.light_occlusion = true;
    draw(24);
    GIANT_CHECK(renderer->last_stats().lights_hidden == 1);
    instances[1].position = DVec3{500.0, 4.0, 30.0};
    frame.instances = instances;
    const std::vector<u8> opened = draw(6);
    GIANT_CHECK(renderer->last_stats().lights == 1);
    // ...lighting the floor before the room as it does with lit boxes off (shading clips it to
    // its box: the box grew with the wall's going).
    frame.settings.light_occlusion = false;
    const std::vector<u8> plain = draw(6);
    worst = 0;
    for (usize i = 0; i < opened.size() && i < plain.size(); ++i) worst = std::max(worst, std::abs(int(opened[i]) - int(plain[i])));
    std::printf("    opened, with and without lit boxes: at most %d apart\n", worst);
    GIANT_CHECK(opened.size() == plain.size() && worst <= 1);
    device->destroy(target);
}

GIANT_TEST("render: d3d12 a long thin thing wholly behind a wall is culled by its box, though its sphere reaches past the wall") {
    rhi::DeviceDesc desc;
    desc.backend = rhi::Backend::d3d12;
    desc.software_adapter = true;
    desc.debug_layer = true;
    auto device = rhi::create_device(desc);
    if (device == nullptr) return; // not on Windows
    auto renderer = Renderer::create(*device);
    GIANT_CHECK(renderer != nullptr);
    if (renderer == nullptr) return;
    rhi::TextureDesc target_desc;
    target_desc.width = 128;
    target_desc.height = 64;
    target_desc.format = rhi::Format::rgba8_srgb;
    target_desc.usage = rhi::TextureUsage::render_target;
    const rhi::TextureHandle target = device->create_texture(target_desc);
    // A floor, a wall 6 m ahead across the whole view; behind it a plank 40 m long and 5 cm
    // thin (its sphere, 35 m round, reaches back past the camera: never hidden by a sphere),
    // and a small cube (hidden by its sphere as by its box).
    std::vector<Instance> instances(4);
    instances[0].mesh = renderer->builtin(BuiltinMesh::plane);
    instances[0].position = DVec3{-300.0, 0.0, -20.0};
    instances[0].scale = {80.0f, 1.0f, 80.0f};
    instances[1].mesh = renderer->builtin(BuiltinMesh::cube);
    instances[1].position = DVec3{-300.0, 4.0, -6.0};
    instances[1].scale = {60.0f, 8.0f, 0.4f};
    instances[2].mesh = renderer->builtin(BuiltinMesh::cube);
    instances[2].position = DVec3{-300.0, 2.0, -7.5};
    instances[2].scale = {40.0f, 0.05f, 0.3f};
    instances[3].mesh = renderer->builtin(BuiltinMesh::cube);
    instances[3].position = DVec3{-300.0, 2.0, -7.0};
    instances[3].scale = {0.5f, 0.5f, 0.5f};
    std::vector<Material> materials(1);
    materials[0].base_color = {0.8f, 0.8f, 0.8f};
    FrameInput frame = measured_frame();
    frame.settings.auto_exposure = false;
    frame.settings.gi = false;
    frame.view.position = {-300.0, 1.6, 0.0};
    frame.instances = instances;
    frame.materials = materials;
    const auto draw = [&]() {
        frame.instances = instances;
        for (int i = 0; i < 12; ++i) {
            rhi::CommandList* cmd = device->begin_frame(nullptr);
            GIANT_CHECK(cmd != nullptr);
            if (cmd != nullptr) {
                renderer->render(*cmd, target, frame);
                device->end_frame();
            }
        }
        device->wait_idle();
        return renderer->last_stats();
    };
    RenderStats s = draw();
    std::printf("    behind the wall: instances %u, occluded %u\n", s.instances, s.occluded_instances);
    GIANT_CHECK(s.from_gpu && s.instances == 2); // the floor and the wall
    // Before the wall: drawn.
    instances[2].position = DVec3{-300.0, 2.0, -5.0};
    GIANT_CHECK(draw().instances == 3);
    // Turned a quarter round y (40 m deep), its near end before the wall: drawn.
    instances[2].rotation = quat_from_axis_angle({0.0f, 1.0f, 0.0f}, 1.5707964f);
    instances[2].position = DVec3{-300.0, 2.0, -24.0};
    GIANT_CHECK(draw().instances == 3);
    // Turned and wholly behind: culled.
    instances[2].position = DVec3{-300.0, 2.0, -28.0};
    GIANT_CHECK(draw().instances == 2);
    // Looking down on a floor slab: a slab hanging under it is culled (its sphere, 10 m round,
    // reaches up past the camera), as is the ground far under it; one lying on it is drawn.
    instances[0].position = DVec3{-300.0, -100.0, -2.0};
    instances[1].position = DVec3{-300.0, 0.0, -2.0};
    instances[1].scale = {60.0f, 0.3f, 60.0f};
    instances[2].rotation = Quat{};
    instances[2].scale = {12.0f, 0.1f, 12.0f};
    instances[2].position = DVec3{-300.0, -0.5, -2.0};
    instances[3].position = DVec3{-300.0, -3.0, -2.0};
    frame.view.position = {-300.0, 1.6, -2.0};
    frame.view.orientation = quat_from_axis_angle({1.0f, 0.0f, 0.0f}, -1.5707964f);
    s = draw();
    std::printf("    under the floor: instances %u\n", s.instances);
    GIANT_CHECK(s.instances == 1);
    instances[2].position = DVec3{-300.0, 0.2, -2.0};
    GIANT_CHECK(draw().instances == 2);
    device->destroy(target);
}

GIANT_TEST("render: d3d12 a lamp lights the floor round it, fading to nothing at its range; a spot only its cone") {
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
    // The camera 10 m above a dark floor looking straight down (60 degree
    // view: some 9 cm a pixel, +x to the right of the image).
    std::vector<Instance> instances(1);
    instances[0].mesh = renderer->builtin(BuiltinMesh::plane);
    instances[0].position = DVec3{300.0, 0.0, 0.0};
    instances[0].scale = {40.0f, 1.0f, 40.0f};
    std::vector<Material> materials(1);
    materials[0].base_color = {0.8f, 0.8f, 0.8f};
    materials[0].roughness = 0.9f;
    std::vector<LocalLight> lights(1);
    lights[0].position = {300.0, 1.0, 0.0};
    lights[0].range = 4.0f;
    lights[0].intensity = 3.0f;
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
    frame.view.position = {300.0, 10.0, 0.0};
    frame.view.orientation = quat_from_axis_angle({1.0f, 0.0f, 0.0f}, -1.5707963f);
    frame.instances = instances;
    frame.materials = materials;
    frame.lights = lights;
    frame.lighting.background = {0.0f, 0.0f, 0.0f};
    frame.lighting.sun_direction = {0.0f, 1.0f, 0.0f};
    frame.lighting.sun_light = {0.0f, 0.0f, 0.0f};
    frame.lighting.sky_light = {0.0f, 0.0f, 0.0f};
    frame.lighting.ground_light = {0.0f, 0.0f, 0.0f};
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
        GIANT_CHECK(renderer->last_stats().lights == 1);
        device->wait_idle();
        return device->read_texture(target);
    };
    const auto green = [](const std::vector<u8>& image, u32 x) {
        const usize i = (static_cast<usize>(k_h / 2) * k_w + x) * 4;
        return i + 3 < image.size() ? static_cast<int>(image[i + 1]) : -1;
    };
    // Columns: 64 under the lamp, 86 some 2 m out, 114 some 4.5 m out
    // (past its range).
    const std::vector<u8> point = draw();
    lights[0].kind = LightKind::spot; // 3 m up, a narrow cone straight down: some 0.9 m in radius on the floor
    lights[0].position = {300.0, 3.0, 0.0};
    lights[0].range = 6.0f;
    lights[0].intensity = 9.0f;
    lights[0].direction = {0.0f, -1.0f, 0.0f};
    lights[0].inner_angle = 0.2f;
    lights[0].outer_angle = 0.3f;
    const std::vector<u8> spot = draw();
    std::printf("    point: under %d, 2 m out %d, past range %d; spot: under %d, 2 m out %d\n", green(point, 64),
                green(point, 86), green(point, 114), green(spot, 64), green(spot, 86));
    GIANT_CHECK(green(point, 64) > 90);
    GIANT_CHECK(green(point, 86) > 10 && green(point, 86) * 2 < green(point, 64));
    GIANT_CHECK(green(point, 114) >= 0 && green(point, 114) <= 2);
    GIANT_CHECK(green(spot, 64) > 90);
    GIANT_CHECK(green(spot, 86) >= 0 && green(spot, 86) <= 2);
    GIANT_CHECK(!device->device_lost() && device->validation_errors() == 0);
    device->destroy(target);
}

GIANT_TEST("render: d3d12 a rect lamp lights the floor along its length, none behind it, and shows its shape in a gloss") {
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
    // The camera 10 m above a dark floor looking straight down (60 degree
    // view: some 9 cm a pixel, +x to the right of the image).
    std::vector<Instance> instances(1);
    instances[0].mesh = renderer->builtin(BuiltinMesh::plane);
    instances[0].position = DVec3{300.0, 0.0, 0.0};
    instances[0].scale = {40.0f, 1.0f, 40.0f};
    std::vector<Material> materials(1);
    materials[0].base_color = {0.8f, 0.8f, 0.8f};
    materials[0].roughness = 0.9f;
    std::vector<LocalLight> lights(1);
    lights[0].position = {300.0, 1.0, 0.0};
    lights[0].range = 6.0f;
    lights[0].intensity = 3.0f;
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
    frame.view.position = {300.0, 10.0, 0.0};
    frame.view.orientation = quat_from_axis_angle({1.0f, 0.0f, 0.0f}, -1.5707963f);
    frame.instances = instances;
    frame.materials = materials;
    frame.lights = lights;
    frame.lighting.background = {0.0f, 0.0f, 0.0f};
    frame.lighting.sun_direction = {0.0f, 1.0f, 0.0f};
    frame.lighting.sun_light = {0.0f, 0.0f, 0.0f};
    frame.lighting.sky_light = {0.0f, 0.0f, 0.0f};
    frame.lighting.ground_light = {0.0f, 0.0f, 0.0f};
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
        GIANT_CHECK(renderer->last_stats().lights == 1);
        device->wait_idle();
        return device->read_texture(target);
    };
    const auto green = [](const std::vector<u8>& image, u32 x) {
        const usize i = (static_cast<usize>(k_h / 2) * k_w + x) * 4;
        return i + 3 < image.size() ? static_cast<int>(image[i + 1]) : -1;
    };
    // Columns (9 cm a pixel, +x to the right): 64 under the lamp, 77 some
    // 1.2 m out along x. A point lamp first, then a 3 m x 0.3 m panel along
    // x facing the floor, as bright straight out of its face.
    const std::vector<u8> point = draw();
    lights[0].kind = LightKind::rect;
    lights[0].direction = {0.0f, -1.0f, 0.0f};
    lights[0].right = {1.0f, 0.0f, 0.0f};
    lights[0].width = 3.0f;
    lights[0].height = 0.3f;
    const std::vector<u8> panel = draw();
    // Across it (along z) it is narrow: it falls off much as a point's.
    lights[0].right = {0.0f, 0.0f, 1.0f};
    const std::vector<u8> across = draw();
    // Turned to face up, away from the floor: nothing.
    lights[0].direction = {0.0f, 1.0f, 0.0f};
    const std::vector<u8> away = draw();
    std::printf("    point: under %d, 1.2 m out %d; panel along: %d, %d; across: %d, %d; facing away: %d\n", green(point, 64),
                green(point, 77), green(panel, 64), green(panel, 77), green(across, 64), green(across, 77),
                green(away, 64));
    GIANT_CHECK(green(panel, 64) > 40 && green(across, 64) > 40);
    // Along its length the floor stays lit further out than a point's does.
    GIANT_CHECK(green(panel, 77) * green(point, 64) > green(point, 77) * green(panel, 64) * 6 / 5);
    GIANT_CHECK(green(panel, 77) > green(across, 77) + 5);
    GIANT_CHECK(green(away, 64) >= 0 && green(away, 64) <= 2 && green(away, 77) <= 2);
    // A glossy floor seen from straight above: the panel's highlight is
    // long along x, short along z (its shape, not a round point's).
    materials[0].roughness = 0.15f;
    materials[0].base_color = {0.05f, 0.05f, 0.05f};
    lights[0].direction = {0.0f, -1.0f, 0.0f};
    lights[0].right = {1.0f, 0.0f, 0.0f};
    lights[0].position = {300.0, 2.0, 0.0};
    const std::vector<u8> gloss = draw();
    const auto at = [&](u32 x, u32 y) {
        const usize i = (static_cast<usize>(y) * k_w + x) * 4;
        return i + 3 < gloss.size() ? static_cast<int>(gloss[i + 1]) : -1;
    };
    std::printf("    gloss: middle %d, 0.6 m along %d, 0.6 m across %d\n", at(64, 64), at(71, 64), at(64, 71));
    GIANT_CHECK(at(64, 64) > 40);
    GIANT_CHECK(at(71, 64) > at(64, 71) + 15);
    GIANT_CHECK(!device->device_lost() && device->validation_errors() == 0);
    device->destroy(target);
}

GIANT_TEST("render: d3d12 a rod a fifth of a pixel wide is on every row wherever it stands; ungrown it drops out") {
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
    // The camera 10 m above a pale rod lying along z, looking straight down
    // (60 degree view: some 9 cm a pixel, +x to the right of the image, the
    // rod up and down it). The rod is 2 cm wide, a fifth of a pixel: as it
    // is, it covers a pixel's centre in one place out of five. It is four
    // lengths of 2 m end to end: where two meet, their corners are at one
    // place and move alike, so no row between them is left out.
    std::vector<Instance> instances(4);
    for (Instance& in : instances) {
        in.mesh = renderer->builtin(BuiltinMesh::cube);
        in.scale = {0.02f, 0.02f, 2.0f};
    }
    std::vector<Material> materials(1);
    materials[0].base_color = {0.9f, 0.9f, 0.9f};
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
    frame.settings.voxel_far_field = false;
    frame.settings.multisampling = false; // growing on its own (one look a pixel)
    frame.view.position = {300.0, 10.0, 0.0};
    frame.view.orientation = quat_from_axis_angle({1.0f, 0.0f, 0.0f}, -1.5707963f);
    frame.instances = instances;
    frame.materials = materials;
    frame.lighting.background = {0.0f, 0.0f, 0.0f};
    frame.lighting.sun_direction = {0.0f, 1.0f, 0.0f};
    frame.lighting.sun_light = {2.0f, 2.0f, 2.0f};
    frame.lighting.sky_light = {1.0f, 1.0f, 1.0f};
    frame.lighting.ground_light = {1.0f, 1.0f, 1.0f};
    // The rows of the image's middle half with any of the rod on them (it
    // runs well past them both ways), and the most pixels of it on a row.
    struct Seen {
        u32 rows = 0;
        u32 widest = 0;
    };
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
        device->wait_idle();
        const std::vector<u8> image = device->read_texture(target);
        Seen seen;
        GIANT_CHECK(image.size() == usize{k_w} * k_h * 4);
        if (image.size() != usize{k_w} * k_h * 4) return seen;
        for (u32 y = k_h / 4; y < k_h * 3 / 4; ++y) {
            u32 on_row = 0;
            for (u32 x = 0; x < k_w; ++x) {
                on_row += image[(usize{y} * k_w + x) * 4 + 1] > 16 ? 1u : 0u;
            }
            seen.rows += on_row > 0 ? 1u : 0u;
            seen.widest = std::max(seen.widest, on_row);
        }
        return seen;
    };
    // Sixteen places a sixteenth of a pixel apart, across one pixel.
    constexpr u32 k_rows = k_h / 2;
    const double pixel = 2.0 * 10.0 * std::tan(0.5 * double(frame.view.vertical_fov_degrees) * 3.14159265358979 / 180.0) / k_h;
    u32 grown_least = k_rows, grown_widest = 0, bare_least = k_rows, bare_most = 0;
    for (u32 step = 0; step < 16; ++step) {
        for (usize i = 0; i < instances.size(); ++i) {
            instances[i].position = DVec3{300.0 + 0.4 + pixel * (double(step) + 0.5) / 16.0, 0.0, -3.0 + 2.0 * double(i)};
        }
        frame.settings.grow_pixels = 0.5f;
        const Seen grown = draw();
        frame.settings.grow_pixels = 0.0f;
        const Seen bare = draw();
        grown_least = std::min(grown_least, grown.rows);
        grown_widest = std::max(grown_widest, grown.widest);
        bare_least = std::min(bare_least, bare.rows);
        bare_most = std::max(bare_most, bare.rows);
    }
    std::printf("    rows of %u with the rod on them: grown %u at the least (%u pixels at the widest); as it is %u to %u\n",
                k_rows, grown_least, grown_widest, bare_least, bare_most);
    // Grown, it is on every row wherever it stands, and never over two pixels wide.
    GIANT_CHECK(grown_least == k_rows);
    GIANT_CHECK(grown_widest >= 1 && grown_widest <= 2);
    // As it is, it is there in some places (so the test sees it) and gone in others.
    GIANT_CHECK(bare_most == k_rows);
    GIANT_CHECK(bare_least == 0);
    GIANT_CHECK(!device->device_lost() && device->validation_errors() == 0);
    device->destroy(target);
}

GIANT_TEST("render: supersampling adds one pass and keeps the detail the target's pixels ask for (null device)") {
    NullScene s;
    if (s.renderer == nullptr) return;
    // A small target of its own (the larger frame is up to four times it).
    rhi::TextureDesc t;
    t.width = 480;
    t.height = 270;
    t.format = rhi::Format::rgba8_srgb;
    t.usage = rhi::TextureUsage::render_target;
    const rhi::TextureHandle target = s.device->create_texture(t);
    // Spheres at many distances: their LOD follows the pixels they cover.
    std::vector<Instance> instances(24);
    for (usize i = 0; i < instances.size(); ++i) {
        instances[i].mesh = s.renderer->builtin(BuiltinMesh::sphere);
        instances[i].position = {double(i % 6) * 0.5 - 1.25, 1.0, -1.5 - 1.5 * double(i)};
    }
    FrameInput frame = measured_frame();
    frame.instances = instances;
    frame.view.position = {0.0, 1.5, 0.0};
    frame.settings.gpu_culling = false; // the counts are this frame's
    const auto settle = [&] {
        RenderStats st;
        for (int i = 0; i < 20; ++i) {
            rhi::CommandList* cmd = s.device->begin_frame(nullptr);
            s.renderer->render(*cmd, target, frame);
            s.device->end_frame();
            st = s.renderer->last_stats();
            if (i >= 2 && st.streamed_in == 0 && st.waiting == 0) break;
        }
        return st;
    };
    const RenderStats plain = settle();
    GIANT_CHECK(plain.triangles > 0 && plain.post_draws > 0);
    // (The cut does follow the error allowed here: twice it is coarser.)
    frame.settings.lod_error_pixels = 2.0f;
    GIANT_CHECK(settle().triangles < plain.triangles);
    frame.settings.lod_error_pixels = 1.0f;
    frame.settings.supersampling = 2.0f;
    const RenderStats twice = settle();
    GIANT_CHECK(twice.post_draws == plain.post_draws + 1); // the averaging down
    // Twice the pixels down the frame and twice the error allowed, both exact: the same cut.
    GIANT_CHECK(twice.clusters == plain.clusters && twice.triangles == plain.triangles);
    GIANT_CHECK(s.device->last_frame_stats().draws == twice.draws + twice.post_draws + twice.shadow_draws);
    frame.settings.supersampling = 1.5f;
    const RenderStats half_more = settle();
    GIANT_CHECK(half_more.post_draws == plain.post_draws + 1 && half_more.triangles > 0);
    // No number, or out of range: held to 1 to 2.
    frame.settings.supersampling = std::numeric_limits<float>::quiet_NaN();
    GIANT_CHECK(settle().post_draws == plain.post_draws);
    frame.settings.supersampling = 9.0f;
    GIANT_CHECK(settle().post_draws == plain.post_draws + 1);
    frame.settings.supersampling = 1.0f;
    const RenderStats again = settle();
    GIANT_CHECK(again.post_draws == plain.post_draws && again.triangles == plain.triangles);
    s.device->destroy(target);
    // A target so wide that twice it is past what a texture may be: both sides by the most that fits, still drawn.
    t.width = 10000;
    t.height = 8;
    const rhi::TextureHandle wide = s.device->create_texture(t);
    frame.settings.supersampling = 2.0f;
    RenderStats st;
    for (int i = 0; i < 4; ++i) {
        rhi::CommandList* cmd = s.device->begin_frame(nullptr);
        s.renderer->render(*cmd, wide, frame);
        s.device->end_frame();
        st = s.renderer->last_stats();
    }
    GIANT_CHECK(st.post_draws == plain.post_draws + 1);
    s.device->destroy(wide);
}

GIANT_TEST("render: d3d12 supersampled, an edge crossing a pixel fades in by steps; as it is, it jumps") {
    rhi::DeviceDesc desc;
    desc.backend = rhi::Backend::d3d12;
    desc.software_adapter = true;
    desc.debug_layer = true;
    auto device = rhi::create_device(desc);
    if (device == nullptr) return; // not on Windows
    auto renderer = Renderer::create(*device);
    GIANT_CHECK(renderer != nullptr);
    if (renderer == nullptr) return;
    constexpr u32 k_w = 96, k_h = 96;
    rhi::TextureDesc target_desc;
    target_desc.width = k_w;
    target_desc.height = k_h;
    target_desc.format = rhi::Format::rgba8_srgb;
    target_desc.usage = rhi::TextureUsage::render_target;
    const rhi::TextureHandle target = device->create_texture(target_desc);
    // The camera 10 m above a pale sheet on black, looking straight down
    // (some 12 cm a pixel). The sheet is moved to the right across one
    // pixel in sixteen steps: its two edges up the image each cross pixels.
    std::vector<Instance> instances(1);
    instances[0].mesh = renderer->builtin(BuiltinMesh::plane);
    instances[0].scale = {1.0f, 1.0f, 4.0f};
    std::vector<Material> materials(1);
    materials[0].base_color = {0.9f, 0.9f, 0.9f};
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
    frame.settings.voxel_far_field = false;
    frame.settings.multisampling = false; // supersampling on its own
    frame.settings.grow_pixels = 0.0f;
    frame.view.position = {300.0, 10.0, 0.0};
    frame.view.orientation = quat_from_axis_angle({1.0f, 0.0f, 0.0f}, -1.5707963f);
    frame.instances = instances;
    frame.materials = materials;
    frame.lighting.background = {0.0f, 0.0f, 0.0f};
    frame.lighting.sun_direction = {0.0f, 1.0f, 0.0f};
    frame.lighting.sun_light = {2.0f, 2.0f, 2.0f};
    frame.lighting.sky_light = {1.0f, 1.0f, 1.0f};
    frame.lighting.ground_light = {1.0f, 1.0f, 1.0f};
    // The middle row's pixels (green).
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
        device->wait_idle();
        const std::vector<u8> image = device->read_texture(target);
        std::vector<int> row(k_w, 0);
        GIANT_CHECK(image.size() == usize{k_w} * k_h * 4);
        if (image.size() != usize{k_w} * k_h * 4) return row;
        for (u32 x = 0; x < k_w; ++x) {
            row[x] = image[(usize{k_h / 2} * k_w + x) * 4 + 1];
        }
        return row;
    };
    const double pixel = 2.0 * 10.0 * std::tan(0.5 * double(frame.view.vertical_fov_degrees) * 3.14159265358979 / 180.0) / k_h;
    // For a scale: the sheet's own brightness, how many pixels over the
    // steps were neither the sheet's nor black, and the most the row's
    // summed brightness changed from one step to the next.
    struct Seen {
        int sheet = 0;
        u32 between = 0;
        int jump = 0;
    };
    const auto sweep = [&](float scale) {
        frame.settings.supersampling = scale;
        Seen seen;
        int before = -1;
        for (u32 step = 0; step < 16; ++step) {
            // (A quarter of a step on: no edge sits on a look's place at a step, whichever scale.)
            instances[0].position = DVec3{300.0 + pixel * (double(step) + 0.25) / 16.0, 0.0, 0.0};
            const std::vector<int> row = draw();
            seen.sheet = std::max(seen.sheet, row[k_w / 2]);
            int sum = 0;
            for (u32 x = 0; x < k_w; ++x) {
                const int v = row[x];
                sum += x < k_w / 2 ? v : 0;
                if (v > 16 && v < row[k_w / 2] - 16) ++seen.between;
            }
            if (before >= 0) seen.jump = std::max(seen.jump, std::abs(sum - before));
            before = sum;
        }
        return seen;
    };
    const Seen plain = sweep(1.0f);
    const Seen twice = sweep(2.0f);
    const Seen half_more = sweep(1.5f);
    std::printf("    the sheet %d, %d, %d bright; pixels in between %u, %u, %u; the row's biggest jump %d, %d, %d (as it is, twice, one and a half times)\n",
                plain.sheet, twice.sheet, half_more.sheet, plain.between, twice.between, half_more.between, plain.jump,
                twice.jump, half_more.jump);
    // The sheet itself looks the same however it is drawn.
    GIANT_CHECK(plain.sheet > 100 && std::abs(twice.sheet - plain.sheet) <= 2 && std::abs(half_more.sheet - plain.sheet) <= 2);
    // As it is, a pixel is the sheet or it is not, and an edge crossing a pixel is one jump of a whole pixel.
    GIANT_CHECK(plain.between == 0);
    GIANT_CHECK(plain.jump >= plain.sheet - 2);
    // Supersampled, edge pixels are part-way, and no step changes the row by a whole pixel.
    GIANT_CHECK(twice.between > 0 && half_more.between > 0);
    GIANT_CHECK(twice.jump > 0 && twice.jump <= plain.sheet * 17 / 20);
    GIANT_CHECK(half_more.jump > 0 && half_more.jump <= plain.sheet * 9 / 10); // (two thirds of a pixel at the most)
    GIANT_CHECK(!device->device_lost() && device->validation_errors() == 0);
    device->destroy(target);
}

GIANT_TEST("render: multisampling adds its sorting pass after the raster passes, and goes with the setting (null device)") {
    NullScene s;
    if (s.renderer == nullptr) return;
    std::vector<Instance> instances(2);
    instances[0].mesh = s.renderer->builtin(BuiltinMesh::sphere);
    instances[0].position = {0.0, 0.0, -5.0};
    instances[1].mesh = s.renderer->builtin(BuiltinMesh::plane);
    instances[1].scale = {40.0f, 1.0f, 40.0f};
    instances[1].position = {0.0, -1.0, 0.0};
    FrameInput frame = measured_frame();
    frame.instances = instances;
    const auto names = [&s] {
        std::vector<std::string> out;
        for (const rhi::GpuTiming& t : s.device->gpu_timings()) out.push_back(t.name);
        return out;
    };
    const auto count = [&](const char* name) {
        const std::vector<std::string> all = names();
        return std::count(all.begin(), all.end(), std::string(name));
    };
    // On as it comes, with either culling, mesh or vertex shaders, occlusion or not: one pass more.
    for (const bool gpu : {true, false}) {
        for (const bool mesh_shaders : {true, false}) {
            for (const bool occlusion : {true, false}) {
                frame.settings = RenderSettings{};
                frame.settings.gpu_culling = gpu;
                frame.settings.mesh_shaders = mesh_shaders;
                frame.settings.occlusion_culling = occlusion;
                const RenderStats on = s.settle(frame);
                GIANT_CHECK(on.multisampled && on.samples == 4 && count("multisampling") == 1);
                frame.settings.multisampling_samples = 8;
                const RenderStats eight = s.settle(frame);
                GIANT_CHECK(eight.multisampled && eight.samples == 8 && count("multisampling") == 1);
                GIANT_CHECK(eight.draws == on.draws && eight.clusters == on.clusters);
                frame.settings.multisampling_samples = 4;
                GIANT_CHECK(s.settle(frame).samples == 4); // and back: the targets are made again
                GIANT_CHECK(s.device->last_frame_stats().draws == on.draws + on.post_draws + on.shadow_draws);
                frame.settings.multisampling = false;
                const RenderStats off = s.settle(frame);
                GIANT_CHECK(!off.multisampled && off.samples == 1 && count("multisampling") == 0);
                GIANT_CHECK(off.draws + 1 == on.draws && off.post_draws == on.post_draws);
                GIANT_CHECK(off.clusters == on.clusters && off.triangles == on.triangles); // the same cut
            }
        }
    }
    // After the last raster pass and the depth pyramid built from it, before anything reads the depth.
    frame.settings = RenderSettings{};
    s.settle(frame);
    const std::vector<std::string> order = names();
    const auto at = [&](const char* name) {
        return std::find(order.rbegin(), order.rend(), std::string(name)).base() - order.begin(); // one past its last
    };
    GIANT_CHECK(at("multisampling") > at("raster") && at("multisampling") > at("HZB"));
    GIANT_CHECK(at("multisampling") < at("ambient occlusion") && at("multisampling") < at("shading"));
    // With supersampling too (the four-sample targets at the larger frame's size), and in debug views.
    frame.settings.supersampling = 1.5f;
    GIANT_CHECK(s.settle(frame).multisampled && count("multisampling") == 1);
    frame.settings.supersampling = 1.0f;
    frame.settings.debug_view = DebugView::clusters;
    GIANT_CHECK(s.settle(frame).multisampled && count("multisampling") == 1);
    // The voxel view shows no meshes: nothing to sort.
    frame.settings.debug_view = DebugView::voxels;
    s.settle(frame);
    GIANT_CHECK(count("multisampling") == 0);
    // Another target size: the targets are made again and it carries on.
    frame.settings.debug_view = DebugView::lit;
    rhi::TextureDesc t;
    t.width = 320;
    t.height = 200;
    t.format = rhi::Format::rgba8_srgb;
    t.usage = rhi::TextureUsage::render_target;
    const rhi::TextureHandle small = s.device->create_texture(t);
    for (int i = 0; i < 3; ++i) {
        rhi::CommandList* cmd = s.device->begin_frame(nullptr);
        s.renderer->render(*cmd, small, frame);
        s.device->end_frame();
        GIANT_CHECK(s.renderer->last_stats().multisampled);
    }
    s.device->destroy(small);
}

GIANT_TEST("render: a picture larger than the screen: detail by its own pixels, memory by their number (null device)") {
    NullScene s;
    if (s.renderer == nullptr) return;
    const auto target_of = [&](u32 scale) {
        rhi::TextureDesc t;
        t.width = 320 * scale;
        t.height = 180 * scale;
        t.format = rhi::Format::rgba8_srgb;
        t.usage = rhi::TextureUsage::render_target;
        return s.device->create_texture(t);
    };
    std::vector<Instance> instances(24);
    for (usize i = 0; i < instances.size(); ++i) {
        instances[i].mesh = s.renderer->builtin(BuiltinMesh::sphere);
        instances[i].position = {double(i % 6) * 0.5 - 1.25, 1.0, -1.5 - 1.5 * double(i)};
    }
    FrameInput frame = measured_frame();
    frame.instances = instances;
    frame.view.position = {0.0, 1.5, 0.0};
    frame.settings.gpu_culling = false; // the counts are this frame's
    frame.settings.depth_of_field = true;
    frame.settings.dof_focus = 3.0f;
    const auto settle = [&](rhi::TextureHandle target, float scale) {
        frame.picture_scale = scale;
        RenderStats st;
        for (int i = 0; i < 20; ++i) {
            rhi::CommandList* cmd = s.device->begin_frame(nullptr);
            s.renderer->render(*cmd, target, frame);
            s.device->end_frame();
            st = s.renderer->last_stats();
            if (i >= 2 && st.streamed_in == 0 && st.waiting == 0) break;
        }
        return st;
    };
    const rhi::TextureHandle screen = target_of(1);
    const RenderStats plain = settle(screen, 1.0f);
    const u64 bytes = s.renderer->target_bytes();
    GIANT_CHECK(plain.triangles > 0 && bytes > u64{320} * 180 * 60);
    for (const u32 scale : {2u, 3u, 4u, 8u}) {
        const rhi::TextureHandle large = target_of(scale);
        const RenderStats st = settle(large, static_cast<float>(scale));
        // Finer than the screen's, and as fine as any target of its size.
        GIANT_CHECK(st.triangles > plain.triangles && st.post_draws == plain.post_draws);
        // (Its memory is known before from the screen's: by the pixels, bloom's levels and the like within a tenth.)
        const double grown = double(s.renderer->target_bytes()) / double(bytes) / double(scale * scale);
        GIANT_CHECK(grown > 0.9 && grown < 1.1);
        // Its scale alone changed, the size as it was: bloom's levels made again, nothing else.
        const u64 before = s.renderer->target_bytes();
        const RenderStats as_screen = settle(large, 1.0f);
        GIANT_CHECK(as_screen.triangles == st.triangles && s.renderer->target_bytes() < before + before / 10);
        s.device->destroy(large);
    }
    // No number, or out of range: held to 1 to 8.
    for (const float odd : {std::numeric_limits<float>::quiet_NaN(), -3.0f, 0.0f, 1.0f}) GIANT_CHECK(settle(screen, odd).triangles == plain.triangles);
    GIANT_CHECK(settle(screen, 1.0e9f).triangles == plain.triangles);
    // With supersampling on top, as deep as it goes; and back.
    frame.settings.supersampling = 2.0f;
    GIANT_CHECK(settle(screen, 8.0f).post_draws == plain.post_draws + 1);
    frame.settings.supersampling = 1.0f;
    GIANT_CHECK(settle(screen, 1.0f).post_draws == plain.post_draws && s.renderer->target_bytes() == bytes);
    s.device->destroy(screen);
    // A mirror's targets are the frame's size: counted as well (the device holds at least so much more).
    const auto held = [&] {
        u64 sum = 0;
        for (const rhi::LiveResourceGroup& g : s.device->live_resources()) sum += g.texture ? g.bytes : 0;
        return sum;
    };
    const rhi::TextureHandle again = target_of(1);
    frame.settings.gpu_culling = true;
    frame.settings.planar_reflections = false;
    (void)settle(again, 1.0f);
    const u64 without = s.renderer->target_bytes(), held_before = held();
    frame.settings.planar_reflections = true;
    (void)settle(again, 1.0f);
    const u64 more = s.renderer->target_bytes() - without;
    // (Visibility, depth, light: 20 bytes a pixel, and as much of a sea's at half the size.)
    GIANT_CHECK(more >= u64{320} * 180 * 20 && more <= held() - held_before);
    s.device->destroy(again);
}

GIANT_TEST("render: d3d12 a picture larger than the screen glows, blurs and reflects as wide as on the screen") {
    rhi::DeviceDesc desc;
    desc.backend = rhi::Backend::d3d12;
    desc.software_adapter = true;
    desc.debug_layer = true;
    auto device = rhi::create_device(desc);
    if (device == nullptr) return; // not on Windows
    auto renderer = Renderer::create(*device);
    GIANT_CHECK(renderer != nullptr);
    if (renderer == nullptr) return;
    constexpr u32 k_w = 320, k_h = 192;
    // A bright ball before dark ones over a half shiny floor: its glow, its reflection's blur, and
    // those off the focus.
    std::vector<Instance> instances(5);
    for (usize i = 0; i < 4; ++i) {
        instances[i].mesh = renderer->builtin(BuiltinMesh::sphere);
        instances[i].position = {double(i) * 1.4 - 2.1, 1.0, i == 1 ? -5.0 : -4.0 - 2.0 * double(i)};
        instances[i].material = i == 1 ? 1 : 0;
    }
    instances[4].mesh = renderer->builtin(BuiltinMesh::plane);
    instances[4].scale = {40.0f, 1.0f, 40.0f};
    instances[4].material = 2;
    std::vector<Material> materials(3);
    materials[0].base_color = {0.3f, 0.3f, 0.3f};
    materials[1].base_color = {1.0f, 1.0f, 1.0f};
    materials[1].emissive = {12.0f, 12.0f, 12.0f};
    materials[2].base_color = {0.05f, 0.05f, 0.05f};
    materials[2].roughness = 0.35f;
    FrameInput frame = measured_frame();
    frame.settings.auto_exposure = false;
    frame.settings.shadows = false;
    frame.settings.gi = false;
    frame.settings.physical_sky = false;
    frame.settings.voxel_far_field = false;
    frame.settings.film_grain = 0.0f;
    frame.settings.bloom = true;
    frame.settings.bloom_strength = 0.4f;
    frame.settings.depth_of_field = true;
    frame.settings.dof_focus = 5.0f;
    frame.settings.dof_blur = 1.0f;
    frame.settings.dof_falloff = 3.0f;
    frame.view.position = {0.0, 1.6, 1.0};
    frame.instances = instances;
    frame.materials = materials;
    frame.lighting.sun_light = {0.4f, 0.4f, 0.4f};
    // The picture drawn `scale` times finer than k_w x k_h, each block of its pixels averaged into one (green, 0 to 255).
    const auto draw = [&](u32 scale, float told) {
        rhi::TextureDesc t;
        t.width = k_w * scale;
        t.height = k_h * scale;
        t.format = rhi::Format::rgba8_srgb;
        t.usage = rhi::TextureUsage::render_target;
        const rhi::TextureHandle target = device->create_texture(t);
        frame.picture_scale = told;
        for (int i = 0, quiet = 0; i < 64 && (i < 3 || quiet < 4); ++i) {
            rhi::CommandList* cmd = device->begin_frame(nullptr);
            GIANT_CHECK(cmd != nullptr);
            if (cmd == nullptr) break;
            renderer->render(*cmd, target, frame);
            device->end_frame();
            const RenderStats& st = renderer->last_stats();
            quiet = st.streamed_in == 0 && st.waiting == 0 ? quiet + 1 : 0;
        }
        device->wait_idle();
        const std::vector<u8> image = device->read_texture(target);
        device->destroy(target);
        std::vector<double> out(usize{k_w} * k_h, 0.0);
        GIANT_CHECK(image.size() == usize{t.width} * t.height * 4);
        if (image.size() != usize{t.width} * t.height * 4) return out;
        for (u32 y = 0; y < t.height; ++y) {
            for (u32 x = 0; x < t.width; ++x) {
                out[usize{y / scale} * k_w + x / scale] += double(image[(usize{y} * t.width + x) * 4 + 1]) / double(scale * scale);
            }
        }
        return out;
    };
    const auto apart = [](const std::vector<double>& a, const std::vector<double>& b) {
        double sum = 0.0;
        for (usize i = 0; i < a.size(); ++i) sum += std::abs(a[i] - b[i]);
        return sum / double(a.size());
    };
    const std::vector<double> screen = draw(1, 1.0f);
    const double told = apart(screen, draw(4, 4.0f));
    const double untold = apart(screen, draw(4, 1.0f));
    std::printf("    four times finer: %.2f of 255 from the screen's picture, %.2f with its pixels taken for the screen's\n", told, untold);
    GIANT_CHECK(told < 2.5);
    GIANT_CHECK(told < 0.6 * untold);
    GIANT_CHECK(apart(screen, draw(1, 1.0f)) < 0.01); // (and the screen's own after it as before)
    // Off the focus alone: the bright ball, in focus, throws no halo on the blurred ones and floor round it.
    frame.settings.bloom = false;
    frame.settings.reflections = false;
    frame.settings.dof_focus = 6.0f;
    frame.settings.dof_falloff = 1.0f;
    const std::vector<double> blurred = draw(1, 1.0f), blurred_large = draw(4, 4.0f);
    const auto worst_row = [&](const std::vector<double>& a, const std::vector<double>& b) {
        double most = 0.0; // of the means of blocks of 8 x 8, the most brighter
        for (u32 y = 0; y + 8 <= k_h; y += 8) {
            for (u32 x = 0; x + 8 <= k_w; x += 8) {
                double sum = 0.0;
                for (u32 j = 0; j < 64; ++j) sum += b[usize{y + j / 8} * k_w + x + j % 8] - a[usize{y + j / 8} * k_w + x + j % 8];
                most = std::max(most, sum / 64.0);
            }
        }
        return most;
    };
    const double halo = worst_row(blurred, blurred_large);
    std::printf("    blur alone: %.2f of 255 apart, a block at most %.2f brighter\n", apart(blurred, blurred_large), halo);
    GIANT_CHECK(apart(blurred, blurred_large) < 2.5 && halo < 12.0);
    // The picture shown on the window while it is taken: its colours, on an sRGB screen and an HDR10 one.
    for (const bool hdr : {false, true}) {
        rhi::TextureDesc t;
        t.width = k_w * 4;
        t.height = k_h * 4;
        t.format = rhi::Format::rgba8_srgb;
        t.usage = rhi::TextureUsage::render_target | rhi::TextureUsage::sampled;
        const rhi::TextureHandle picture = device->create_texture(t);
        t.width = k_w;
        t.height = k_h;
        if (hdr) t.format = rhi::Format::rgb10a2_unorm;
        const rhi::TextureHandle window = device->create_texture(t);
        rhi::CommandList* cmd = device->begin_frame(nullptr);
        GIANT_CHECK(cmd != nullptr);
        if (cmd == nullptr) return;
        rhi::RenderPassDesc clear;
        clear.colors[0] = {picture, rhi::LoadOp::clear, {1.0f, 0.5f, 0.0f, 1.0f}};
        cmd->begin_render_pass(clear);
        cmd->end_render_pass();
        renderer->show_picture(*cmd, picture, window, 200.0f);
        device->end_frame();
        device->wait_idle();
        const std::vector<u8> seen = device->read_texture(window);
        GIANT_CHECK(seen.size() == usize{k_w} * k_h * 4);
        if (seen.size() == usize{k_w} * k_h * 4) {
            for (const usize at : {usize{0}, usize{k_w} * k_h / 2 + 7, usize{k_w} * k_h - 1}) {
                if (hdr) {
                    u32 bits = 0;
                    std::memcpy(&bits, seen.data() + at * 4, 4);
                    // (By hand 568, 526, 322: the wide gamut takes some of red's share to green.)
                    const u32 red = bits & 1023u, green = (bits >> 10) & 1023u, blue = (bits >> 20) & 1023u;
                    GIANT_CHECK(red > 540 && red < 600 && green > 480 && green < red && blue < green);
                } else {
                    GIANT_CHECK(seen[at * 4] == 255 && std::abs(int(seen[at * 4 + 1]) - 188) <= 1 && seen[at * 4 + 2] == 0);
                }
            }
        }
        device->destroy(picture);
        device->destroy(window);
    }
}

GIANT_TEST("render: d3d12 multisampled, an edge crossing a pixel fades in by quarter steps, lit or over the plain background") {
    rhi::DeviceDesc desc;
    desc.backend = rhi::Backend::d3d12;
    desc.software_adapter = true;
    desc.debug_layer = true;
    auto device = rhi::create_device(desc);
    if (device == nullptr) return; // not on Windows
    auto renderer = Renderer::create(*device);
    GIANT_CHECK(renderer != nullptr);
    if (renderer == nullptr) return;
    constexpr u32 k_w = 96, k_h = 96;
    rhi::TextureDesc target_desc;
    target_desc.width = k_w;
    target_desc.height = k_h;
    target_desc.format = rhi::Format::rgba8_srgb;
    target_desc.usage = rhi::TextureUsage::render_target;
    const rhi::TextureHandle target = device->create_texture(target_desc);
    // As the supersampling test: the camera 10 m above a pale sheet,
    // looking straight down, the sheet moved to the right across one pixel
    // in sixteen steps. Over the plain background (shown as it is), and
    // over a dark floor a metre under it (lit, as the sheet is).
    std::vector<Instance> instances(2);
    instances[0].mesh = renderer->builtin(BuiltinMesh::plane);
    instances[0].scale = {1.0f, 1.0f, 4.0f};
    instances[1].mesh = renderer->builtin(BuiltinMesh::plane);
    instances[1].scale = {200.0f, 1.0f, 200.0f};
    instances[1].position = {300.0, -1.0, 0.0};
    instances[1].material = 1;
    std::vector<Material> materials(2);
    // (Dim enough that the tone mapper leaves the part-way brightnesses well apart.)
    materials[0].base_color = {0.5f, 0.5f, 0.5f};
    materials[0].roughness = 0.9f;
    materials[1].base_color = {0.05f, 0.05f, 0.05f};
    materials[1].roughness = 0.9f;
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
    frame.settings.voxel_far_field = false;
    frame.settings.grow_pixels = 0.0f;
    frame.view.position = {300.0, 10.0, 0.0};
    frame.view.orientation = quat_from_axis_angle({1.0f, 0.0f, 0.0f}, -1.5707963f);
    frame.materials = materials;
    frame.lighting.background = {0.0f, 0.0f, 0.0f};
    frame.lighting.sun_direction = {0.0f, 1.0f, 0.0f};
    frame.lighting.sun_light = {1.0f, 1.0f, 1.0f};
    frame.lighting.sky_light = {0.5f, 0.5f, 0.5f};
    frame.lighting.ground_light = {0.5f, 0.5f, 0.5f};
    // The middle row's pixels (green).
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
        device->wait_idle();
        const std::vector<u8> image = device->read_texture(target);
        std::vector<int> row(k_w, 0);
        GIANT_CHECK(image.size() == usize{k_w} * k_h * 4);
        if (image.size() != usize{k_w} * k_h * 4) return row;
        for (u32 x = 0; x < k_w; ++x) {
            row[x] = image[(usize{k_h / 2} * k_w + x) * 4 + 1];
        }
        return row;
    };
    const double pixel = 2.0 * 10.0 * std::tan(0.5 * double(frame.view.vertical_fov_degrees) * 3.14159265358979 / 180.0) / k_h;
    // The sheet's own brightness and what is round it, how many different
    // brightnesses in between were seen over the steps, and the most the
    // row's left half's summed brightness changed from one step to the next
    // (one of the sheet's two edges: both together could cancel).
    struct Seen {
        int sheet = 0;
        int round = 0;
        std::set<int> between;
        int jump = 0;
    };
    const auto sweep = [&](bool multisampled, bool floor, float grow, u32 samples = 4) {
        frame.settings.multisampling = multisampled;
        frame.settings.multisampling_samples = samples;
        frame.settings.grow_pixels = grow;
        frame.instances = std::span<const Instance>(instances).first(floor ? 2 : 1);
        Seen seen;
        int before = -1;
        for (u32 step = 0; step < 16; ++step) {
            // (A quarter of a step on: no edge sits on a sample's place at a step.)
            instances[0].position = DVec3{300.0 + pixel * (double(step) + 0.25) / 16.0, 0.0, 0.0};
            const std::vector<int> row = draw();
            GIANT_CHECK(renderer->last_stats().multisampled == multisampled);
            GIANT_CHECK(renderer->last_stats().samples == (multisampled ? samples : 1u));
            seen.sheet = std::max(seen.sheet, row[k_w / 2]);
            seen.round = row[2];
            int sum = 0;
            for (const int v : row) {
                sum += v;
                if (v > row[2] + 5 && v < row[k_w / 2] - 5) seen.between.insert(v / 4);
            }
            if (before >= 0) seen.jump = std::max(seen.jump, std::abs(sum - before));
            before = sum;
        }
        return seen;
    };
    // (The last: with growing as it comes, every edge half a pixel further out.)
    struct Case {
        bool floor;
        float grow;
        const char* name;
    };
    for (const Case& c : {Case{false, 0.0f, "over the background"}, Case{true, 0.0f, "over a lit floor"},
                          Case{true, RenderSettings{}.grow_pixels, "over a lit floor, grown"}}) {
        const Seen plain = sweep(false, c.floor, c.grow);
        const Seen smooth = sweep(true, c.floor, c.grow);
        std::printf("    %s: the sheet %d, %d bright, round it %d, %d; brightnesses in between %u, %u; the row's biggest jump %d, %d (as it is, multisampled)\n",
                    c.name, plain.sheet, smooth.sheet, plain.round, smooth.round,
                    static_cast<u32>(plain.between.size()), static_cast<u32>(smooth.between.size()), plain.jump, smooth.jump);
        // The sheet itself and what is round it look the same either way.
        GIANT_CHECK(plain.sheet > 60 && std::abs(smooth.sheet - plain.sheet) <= 2);
        GIANT_CHECK(std::abs(smooth.round - plain.round) <= 2 && plain.round < plain.sheet / 2);
        // One look a pixel: the sheet or not, and an edge crossing a pixel is one jump of a whole pixel.
        GIANT_CHECK(plain.between.empty());
        GIANT_CHECK(plain.jump >= plain.sheet - plain.round - 2);
        // Four samples: three brightnesses part-way, and no step changes the row by most of a pixel.
        GIANT_CHECK(smooth.between.size() >= 3);
        GIANT_CHECK(smooth.jump > 0 && smooth.jump <= (plain.sheet - plain.round) * 7 / 10);
        // Eight samples: more brightnesses part-way, and smaller steps.
        const Seen finer = sweep(true, c.floor, c.grow, 8);
        std::printf("    %s, eight samples: the sheet %d, round it %d; brightnesses in between %u; the row's biggest jump %d\n",
                    c.name, finer.sheet, finer.round, static_cast<u32>(finer.between.size()), finer.jump);
        GIANT_CHECK(std::abs(finer.sheet - plain.sheet) <= 2 && std::abs(finer.round - plain.round) <= 2);
        GIANT_CHECK(finer.between.size() >= 5);
        GIANT_CHECK(finer.jump > 0 && finer.jump < smooth.jump);
    }
    GIANT_CHECK(!device->device_lost() && device->validation_errors() == 0);
    device->destroy(target);
}

GIANT_TEST("render: d3d12 multisampled, a pixel that holds three surfaces shows the third only when it is shaded too") {
    rhi::DeviceDesc desc;
    desc.backend = rhi::Backend::d3d12;
    desc.software_adapter = true;
    desc.debug_layer = true;
    auto device = rhi::create_device(desc);
    if (device == nullptr) return; // not on Windows
    auto renderer = Renderer::create(*device);
    GIANT_CHECK(renderer != nullptr);
    if (renderer == nullptr) return;
    constexpr u32 k_w = 96, k_h = 96;
    rhi::TextureDesc target_desc;
    target_desc.width = k_w;
    target_desc.height = k_h;
    target_desc.format = rhi::Format::rgba8_srgb;
    target_desc.usage = rhi::TextureUsage::render_target;
    const rhi::TextureHandle target = device->create_texture(target_desc);
    // From 10 m straight above: a pale sheet whose long edge runs down the
    // middle of a column of pixels, a second pale sheet half a metre under
    // it whose edge runs along the middle of a row, and a dark floor under
    // both. In the pixel where the edges cross, the upper sheet has two of
    // the four samples (the pixel's own surface), the lower sheet one and
    // the floor one (reviewed by hand: pixel 56, 48).
    FrameInput frame = measured_frame();
    const double pixel = 2.0 * 10.0 * std::tan(0.5 * double(frame.view.vertical_fov_degrees) * 3.14159265358979 / 180.0) / k_h;
    std::vector<Instance> instances(3);
    instances[0].mesh = renderer->builtin(BuiltinMesh::plane);
    instances[0].scale = {1.0f, 1.0f, 4.0f};
    instances[0].position = DVec3{300.0 + pixel * 8.5 - 0.5, 0.0, 0.0};
    instances[1].mesh = renderer->builtin(BuiltinMesh::plane);
    instances[1].scale = {4.0f, 1.0f, 4.0f};
    instances[1].position = DVec3{301.0, -0.5, pixel * 0.5 + 2.0};
    instances[2].mesh = renderer->builtin(BuiltinMesh::plane);
    instances[2].scale = {200.0f, 1.0f, 200.0f};
    instances[2].position = {300.0, -1.0, 0.0};
    instances[2].material = 1;
    std::vector<Material> materials(2);
    materials[0].base_color = {0.5f, 0.5f, 0.5f};
    materials[0].roughness = 0.9f;
    materials[1].base_color = {0.05f, 0.05f, 0.05f};
    materials[1].roughness = 0.9f;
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
    frame.settings.voxel_far_field = false;
    frame.settings.grow_pixels = 0.0f;
    frame.view.position = {300.0, 10.0, 0.0};
    frame.view.orientation = quat_from_axis_angle({1.0f, 0.0f, 0.0f}, -1.5707963f);
    frame.materials = materials;
    frame.instances = instances;
    frame.lighting.background = {0.0f, 0.0f, 0.0f};
    frame.lighting.sun_direction = {0.0f, 1.0f, 0.0f};
    frame.lighting.sun_light = {1.0f, 1.0f, 1.0f};
    frame.lighting.sky_light = {0.5f, 0.5f, 0.5f};
    frame.lighting.ground_light = {0.5f, 0.5f, 0.5f};
    // The picture's green, with so many of an edge pixel's surfaces shaded.
    const auto draw = [&](u32 surfaces) {
        frame.settings.multisampling_surfaces = surfaces;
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
        device->wait_idle();
        GIANT_CHECK(renderer->last_stats().multisampled);
        const std::vector<u8> image = device->read_texture(target);
        std::vector<int> green(usize{k_w} * k_h, 0);
        GIANT_CHECK(image.size() == green.size() * 4);
        if (image.size() != green.size() * 4) return green;
        for (usize i = 0; i < green.size(); ++i) {
            green[i] = image[i * 4 + 1];
        }
        return green;
    };
    const std::vector<int> two = draw(2);
    const std::vector<int> three = draw(3);
    const std::vector<int> four = draw(4);
    // As the setting comes: three.
    const std::vector<int> usual = draw(RenderSettings{}.multisampling_surfaces);
    int from_three = 0;
    for (usize i = 0; i < usual.size(); ++i) {
        from_three = std::max(from_three, std::abs(usual[i] - three[i]));
    }
    GIANT_CHECK(RenderSettings{}.multisampling_surfaces == 3 && from_three <= 1);
    // Where two and four differ: the pixels that hold three surfaces (the
    // crossing, and the upper sheet's other long edge where it crosses the
    // lower one's, if that edge parts a pixel's samples too).
    u32 changed = 0;
    int most = 0;
    usize where = 0;
    int apart = 0; // three against four: no pixel here holds four surfaces
    int sheet = 0;
    int floor_seen = 255;
    for (usize i = 0; i < two.size(); ++i) {
        const int differs = std::abs(two[i] - four[i]);
        changed += differs > 3 ? 1u : 0u;
        if (differs > most) {
            most = differs;
            where = i;
        }
        apart = std::max(apart, std::abs(three[i] - four[i]));
        sheet = std::max(sheet, four[i]);
        floor_seen = std::min(floor_seen, four[i]);
    }
    std::printf("    the sheets %d bright, the floor %d; %u pixels differ between two and four surfaces shaded, the most at %u, %u: %d against %d; three against four %d apart at most\n",
                sheet, floor_seen, changed, static_cast<u32>(where % k_w), static_cast<u32>(where / k_w), two[where], four[where], apart);
    GIANT_CHECK(sheet > 60 && floor_seen < sheet / 2);
    // Two shaded: the lower sheet's sample or the floor's is left out
    // (whichever comes later among the pixel's samples), and the pixel is
    // the upper sheet with a third of the other. All shaded: half the
    // upper sheet, a quarter of each of the others, which is another
    // brightness, between the floor's and the sheets'.
    GIANT_CHECK(changed >= 1 && changed <= 6);
    GIANT_CHECK(most >= 5);
    GIANT_CHECK(four[where] > floor_seen + 5 && four[where] < sheet - 5);
    GIANT_CHECK(apart <= 2);
    // The sheets as leaves (two-sided, with `canopy`: leaves made as triangles): a pixel whose
    // own surface is a leaf lists one other surface at most, however many are asked for
    // (samples.slang), so the crossing is the same picture with two shaded and with four.
    materials.push_back(materials[0]);
    materials[2].two_sided = true;
    materials[2].canopy = 0.5f;
    instances[0].material = 2;
    instances[1].material = 2;
    frame.materials = materials;
    frame.instances = instances;
    const std::vector<int> leaf_two = draw(2);
    const std::vector<int> leaf_four = draw(4);
    u32 leaf_changed = 0;
    for (usize i = 0; i < leaf_two.size(); ++i) {
        leaf_changed += std::abs(leaf_two[i] - leaf_four[i]) > 3 ? 1u : 0u;
    }
    const usize crossing = usize{48} * k_w + 56; // (the pixel reviewed by hand above: the upper sheet its own surface)
    std::printf("    as leaves: %u pixels differ between two and four; the crossing %d against %d (plain sheets %d against %d)\n",
                leaf_changed, leaf_two[crossing], leaf_four[crossing], two[crossing], four[crossing]);
    GIANT_CHECK(leaf_changed <= changed);
    if (std::abs(two[crossing] - four[crossing]) > 3) {
        GIANT_CHECK(std::abs(leaf_two[crossing] - leaf_four[crossing]) <= 2);
    }
    // Two leaves at their own depths under a plain upper sheet (a branch with leaves behind its
    // edge: the lower sheet, and the floor as a dark leaf): a pixel whose own surface is no leaf
    // lists one leaf among its others at most, so again the same picture with two shaded and four.
    materials.push_back(materials[1]);
    materials[3].two_sided = true;
    materials[3].canopy = 0.5f;
    instances[0].material = 0;
    instances[2].material = 3;
    frame.materials = materials;
    frame.instances = instances;
    const std::vector<int> under_two = draw(2);
    const std::vector<int> under_four = draw(4);
    u32 under_changed = 0;
    for (usize i = 0; i < under_two.size(); ++i) {
        under_changed += std::abs(under_two[i] - under_four[i]) > 3 ? 1u : 0u;
    }
    std::printf("    two leaves under a plain sheet: %u pixels differ between two and four; the crossing %d against %d\n",
                under_changed, under_two[crossing], under_four[crossing]);
    // (Every pixel here that holds three surfaces holds the upper sheet over both leaves, or the
    // lower sheet, a leaf, its own over the floor alone: none differs.)
    GIANT_CHECK(under_changed == 0);
    // Blades (GPU foliage's two-sided materials, gpu::k_material_blades): the two sheets, two
    // instances of one plain two-sided material, the lower now a tenth of a metre under the upper
    // (a 1% step in depth), that material a foliage kind's (growing nothing: no density). Blades
    // of one material and any instances this near in depth are one surface, so the crossing is the
    // upper sheet's three quarters and the floor's quarter, the same with two shaded and four;
    // as plain two-sided sheets, two shaded leave the floor out there (as above) and show it pale.
    instances[1].position.y = -0.1;
    instances[2].material = 1;
    materials.push_back(materials[0]);
    materials[4].two_sided = true;
    materials.push_back(materials[4]);
    materials[5].base_color = {0.9f, 0.9f, 0.9f};
    instances[0].material = 4;
    instances[1].material = 4;
    frame.materials = materials;
    frame.instances = instances;
    const std::vector<int> plain_two = draw(2);
    const std::vector<int> plain_four = draw(4);
    renderer->set_foliage_ground_grid(64.0, 2);
    GIANT_CHECK(renderer->set_foliage_heights(100, 100, std::vector<float>(4, 0.0f)));
    std::vector<FoliageKind> kinds(2);
    kinds[0].mesh = renderer->builtin(BuiltinMesh::plane);
    kinds[0].material = 4;
    kinds[0].density = 0.0f;
    kinds[1] = kinds[0];
    kinds[1].material = 5;
    frame.foliage = kinds;
    const std::vector<int> blade_two = draw(2);
    const std::vector<int> blade_four = draw(4);
    std::printf("    as blades: the crossing %d with two shaded, %d with four (plain two-sided sheets %d and %d)\n",
                blade_two[crossing], blade_four[crossing], plain_two[crossing], plain_four[crossing]);
    GIANT_CHECK(std::abs(blade_two[crossing] - blade_four[crossing]) <= 2);
    GIANT_CHECK(std::abs(blade_four[crossing] - plain_four[crossing]) <= 2);
    if (std::abs(plain_two[crossing] - plain_four[crossing]) > 3) {
        GIANT_CHECK(std::abs(blade_two[crossing] - plain_two[crossing]) > 3); // (merged: the floor's quarter shaded too)
    }
    // Blades of two kinds (a paler lower sheet, a material of its own) stay apart: the crossing as
    // plain sheets with two shaded (a pixel whose own surface is a blade lists one other at most).
    instances[1].material = 5;
    frame.instances = instances;
    const std::vector<int> kinds_four = draw(4);
    frame.foliage = {};
    const std::vector<int> unkind_two = draw(2);
    std::printf("    blades of two kinds: the crossing %d (plain, two shaded, %d)\n", kinds_four[crossing], unkind_two[crossing]);
    GIANT_CHECK(std::abs(kinds_four[crossing] - unkind_two[crossing]) <= 2);
    GIANT_CHECK(std::abs(kinds_four[crossing] - blade_four[crossing]) > 3); // (not merged as one kind's)
    GIANT_CHECK(!device->device_lost() && device->validation_errors() == 0);
    device->destroy(target);
}

GIANT_TEST("render: d3d12 multisampled, edge pixels' other surfaces shaded in their own pass smooth the edges, whatever is on and however many there are") {
    rhi::DeviceDesc desc;
    desc.backend = rhi::Backend::d3d12;
    desc.software_adapter = true;
    desc.debug_layer = true;
    auto device = rhi::create_device(desc);
    if (device == nullptr) return; // not on Windows
    constexpr u32 k_w = 96, k_h = 96;
    constexpr u32 k_finer = 4; // (the reference: so many pixels a pixel each way, averaged)
    rhi::TextureDesc target_desc;
    target_desc.width = k_w;
    target_desc.height = k_h;
    target_desc.format = rhi::Format::rgba8_srgb;
    target_desc.usage = rhi::TextureUsage::render_target;
    const rhi::TextureHandle target = device->create_texture(target_desc);
    target_desc.width = k_w * k_finer;
    target_desc.height = k_h * k_finer;
    const rhi::TextureHandle fine_target = device->create_texture(target_desc);
    // Sheets over a floor in the sun, seen from above and a little aslant, so edges cross
    // pixels everywhere along them and the sheets' shadows fall on the floor: shading
    // itself shades a pixel's own surface alone, the others come from the edge pass.
    FrameInput frame = measured_frame();
    std::vector<Instance> instances(4);
    for (u32 i = 0; i < 3; ++i) {
        instances[i].scale = {1.3f, 1.0f, 2.1f};
        instances[i].position = DVec3{299.3 + 0.9 * i, 0.4 * i, 0.3 * i - 0.2};
        instances[i].rotation = quat_from_axis_angle({0.0f, 1.0f, 0.0f}, 0.37f * float(i + 1));
    }
    instances[3].scale = {200.0f, 1.0f, 200.0f};
    instances[3].position = {300.0, -1.0, 0.0};
    instances[3].material = 1;
    std::vector<Material> materials(2);
    materials[0].base_color = {0.6f, 0.5f, 0.4f};
    materials[0].roughness = 0.4f;
    materials[1].base_color = {0.1f, 0.15f, 0.05f};
    materials[1].roughness = 0.9f;
    frame.settings.auto_exposure = false;
    frame.settings.bloom = false;
    frame.settings.gi = false;
    frame.settings.physical_sky = false;
    frame.settings.reflections = false;
    frame.settings.screen_space_reflections = false;
    frame.settings.antialiasing = false;
    frame.settings.voxel_far_field = false;
    frame.settings.grow_pixels = 0.0f;
    frame.view.position = {300.0, 8.0, 3.0};
    frame.view.orientation = quat_from_axis_angle({1.0f, 0.0f, 0.0f}, -1.25f);
    frame.materials = materials;
    frame.instances = instances;
    frame.lighting.background = {0.0f, 0.0f, 0.0f};
    frame.lighting.sun_direction = {0.357f, 0.894f, 0.268f};
    frame.lighting.sun_light = {1.0f, 1.0f, 1.0f};
    frame.lighting.sky_light = {0.4f, 0.4f, 0.4f};
    frame.lighting.ground_light = {0.3f, 0.3f, 0.3f};
    int frames_least = 3;
    const auto draw = [&](Renderer& r, bool multisampled, bool fine) {
        frame.settings.multisampling = multisampled;
        int quiet = 0;
        for (int i = 0; i < 60 + frames_least && (i < frames_least || quiet < 4); ++i) {
            rhi::CommandList* cmd = device->begin_frame(nullptr);
            GIANT_CHECK(cmd != nullptr);
            if (cmd != nullptr) {
                r.render(*cmd, fine ? fine_target : target, frame);
                device->end_frame();
            }
            const RenderStats& st = r.last_stats();
            quiet = st.streamed_in == 0 && st.waiting == 0 && st.voxel_pending == 0 ? quiet + 1 : 0;
        }
        device->wait_idle();
        GIANT_CHECK(r.last_stats().multisampled == multisampled);
        GIANT_CHECK(r.last_stats().edge_pass == multisampled);
        return device->read_texture(fine ? fine_target : target);
    };
    // How far a picture is from the reference, over all its bytes; and how far a pixel of it lies
    // outside what the plain picture shows right round it (a wrong light would: a hole, another's).
    struct Apart {
        double mean = 0.0;
        int outside = 0;
    };
    std::vector<u8> plain, reference;
    const auto apart = [&](const std::vector<u8>& image) {
        Apart a;
        if (image.size() != usize{k_w} * k_h * 4 || plain.size() != image.size() || reference.size() != image.size()) {
            GIANT_CHECK(false);
            return a;
        }
        for (u32 y = 1; y + 1 < k_h; ++y) {
            for (u32 x = 1; x + 1 < k_w; ++x) {
                for (usize c = 0; c < 3; ++c) {
                    const usize at = (usize{y} * k_w + x) * 4 + c;
                    int least = reference[at], most = reference[at];
                    for (u32 k = 0; k < 9; ++k) {
                        const int v = plain[(usize{y + k / 3 - 1} * k_w + x + k % 3 - 1) * 4 + c];
                        least = std::min(least, v);
                        most = std::max(most, v);
                    }
                    const int v = image[at];
                    a.outside = std::max({a.outside, least - v, v - most});
                    a.mean += std::abs(v - int{reference[at]}) / double(3 * (k_w - 2) * (k_h - 2));
                }
            }
        }
        return a;
    };
    const auto look = [&](Renderer& r) { // the plain picture and the reference, as `frame` is set
        for (usize i = 0; i < instances.size(); ++i) {
            instances[i].mesh = r.builtin(i == 2 && instances.size() == 4 ? BuiltinMesh::sphere : BuiltinMesh::plane);
        }
        plain = draw(r, false, false);
        const std::vector<u8> fine = draw(r, false, true);
        reference.assign(plain.size(), 0);
        for (usize i = 0; i < reference.size() && fine.size() == reference.size() * k_finer * k_finer; ++i) {
            const usize x = i / 4 % k_w, y = i / 4 / k_w;
            double sum = 0.0; // (of light, not of sRGB's numbers)
            for (usize k = 0; k < k_finer * k_finer; ++k) {
                sum += std::pow(fine[((y * k_finer + k / k_finer) * k_w * k_finer + x * k_finer + k % k_finer) * 4 + i % 4] / 255.0, 2.2);
            }
            reference[i] = static_cast<u8>(std::lround(std::pow(sum / (k_finer * k_finer), 1.0 / 2.2) * 255.0));
        }
    };
    {
        auto renderer = Renderer::create(*device);
        GIANT_CHECK(renderer != nullptr);
        if (renderer == nullptr) return;
        // With shadows; with none (the list alone made in the sun's pass); with bounce light each
        // looks up itself (no pass of its own to lend it), then with that pass.
        for (int i = 0; i < 4; ++i) {
            frame.settings.shadows = i != 1;
            frame.settings.gi = i >= 2;
            frame.settings.half_size_bounce = i == 3;
            if (i == 2) { // (the light settles over many frames: not between the pictures compared)
                frames_least = 200;
                draw(*renderer, false, false);
                frames_least = 3;
            }
            look(*renderer);
            const Apart jagged = apart(plain);
            const Apart smooth = apart(draw(*renderer, true, false));
            GIANT_CHECK(renderer->last_stats().sun_pass == (i != 1));
            GIANT_CHECK(renderer->last_stats().edge_room == std::max(k_w * k_h, 1024u));
            std::printf("    edges %s: %.2f levels from the reference, %.2f without multisampling; at most %d outside what is round them\n",
                        i == 0 ? "with shadows" : i == 1 ? "without shadows" : i == 2 ? "with bounce light" : "with the bounce pass", smooth.mean, jagged.mean, smooth.outside);
            GIANT_CHECK(jagged.mean > 0.2 && smooth.mean < jagged.mean * 0.75);
            GIANT_CHECK(smooth.outside <= 8);
        }
        // The flat colours of a debug view, and how the shadows were found: a pixel's others there too.
        frame.settings.shadows = true;
        frame.settings.gi = false;
        for (const DebugView view : {DebugView::clusters, DebugView::shadow_filter}) {
            frame.settings.debug_view = view;
            look(*renderer);
            const Apart jagged = apart(plain);
            const Apart smooth = apart(draw(*renderer, true, false));
            std::printf("    edges in a debug view: %.2f levels from the reference, %.2f without multisampling; at most %d outside\n",
                        smooth.mean, jagged.mean, smooth.outside);
            // (How the shadows were found differs with the taps taken: the others' fewer than the pixel's own.)
            const bool flat = view == DebugView::clusters;
            GIANT_CHECK(smooth.mean <= jagged.mean + (flat ? 0.01 : 0.3) && (!flat || smooth.outside <= 8));
        }
        frame.settings.debug_view = DebugView::lit;
    }
    // Two layers of narrow strips across each other, seen straight down: some 2,900 edge pixels, 600
    // of them with two others (a crossing's corners, and a strip's two triangles). Room for less than
    // those all: each pixel's largest alone, so only those 600 change, and hardly. Room for hardly any: most
    // edges jagged. Never a wrong light.
    const Instance ground = instances[3];
    instances.assign(27, ground);
    for (u32 i = 0; i < 26; ++i) {
        const bool upper = i < 13;
        const float turn = upper ? 0.2f : 1.37f; // (from x towards z)
        const double along = 0.6 * (double(i % 13) - 6.0);
        instances[i].position = DVec3{300.0 + along * std::cos(turn), upper ? 1.0 : 0.0, along * std::sin(turn)};
        instances[i].rotation = quat_from_axis_angle({0.0f, 1.0f, 0.0f}, -turn);
        instances[i].scale = {0.17f, 1.0f, 40.0f};
        instances[i].material = upper ? 0u : 2u;
    }
    materials.resize(3);
    materials[2].base_color = {0.1f, 0.2f, 0.7f};
    frame.materials = materials;
    frame.instances = instances;
    frame.view.position = {300.0, 8.0, 0.0};
    frame.view.orientation = quat_from_axis_angle({1.0f, 0.0f, 0.0f}, -1.5707963f);
    // (Flat colours alone, whatever the size it is drawn at.)
    frame.settings.shadows = false;
    frame.settings.ambient_occlusion = false;
    frame.settings.contact_shadows = false;
    std::vector<u8> all;
    double all_mean = 0.0;
    for (const u32 room : {0u, 3300u, 16u}) {
        RendererDesc rd;
        rd.edge_surfaces = room;
        auto renderer = Renderer::create(*device, rd);
        GIANT_CHECK(renderer != nullptr);
        if (renderer == nullptr) return;
        look(*renderer);
        const Apart jagged = apart(plain);
        const std::vector<u8> image = draw(*renderer, true, false);
        const Apart some = apart(image);
        GIANT_CHECK(room == 0u || renderer->last_stats().edge_room == room);
        if (room == 0u) {
            all = image;
            all_mean = some.mean;
        }
        // (Strips under two pixels wide are missing from the plain picture in places: held against
        // all it shows, which has no black and nothing brighter.)
        int beyond = 0;
        for (usize c = 0; c < 3; ++c) {
            int least = 255, most = 0;
            for (usize i = c; i < plain.size(); i += 4) {
                least = std::min(least, int{plain[i]});
                most = std::max(most, int{plain[i]});
            }
            for (usize i = c; i < image.size(); i += 4) beyond = std::max({beyond, least - int{image[i]}, int{image[i]} - most});
        }
        u32 changed = 0;
        for (usize i = 0; i < all.size() && image.size() == all.size(); i += 4) {
            changed += std::abs(int{all[i]} - int{image[i]}) > 2 || std::abs(int{all[i + 2]} - int{image[i + 2]}) > 2 ? 1u : 0u;
        }
        std::printf("    strips, room for %u: %.2f levels from the reference (jagged %.2f), at most %d beyond its colours, %u pixels not as with room for all\n",
                    room, some.mean, jagged.mean, beyond, changed);
        GIANT_CHECK(beyond <= 4);
        if (room != 16u) {
            GIANT_CHECK(some.mean < jagged.mean * 0.7);
            GIANT_CHECK(room == 0u || (changed > 100 && changed < 900 && some.mean < all_mean * 1.6));
        } else {
            GIANT_CHECK(changed > 2000 && some.mean <= jagged.mean * 1.1);
        }
    }
    GIANT_CHECK(!device->device_lost() && device->validation_errors() == 0);
    device->destroy(target);
    device->destroy(fine_target);
}

GIANT_TEST("render: d3d12 a masked foliage kind grows only where its bit of the ground's mask is set, none without one") {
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
    // From 10 m straight above (0, 0): flat ground at 0 on the four tiles meeting there, a floor
    // under it, and one kind of blades growing everywhere it may.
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
    frame.settings.voxel_far_field = false;
    frame.settings.grow_pixels = 0.0f;
    frame.view.position = {0.0, 10.0, 0.0};
    frame.view.orientation = quat_from_axis_angle({1.0f, 0.0f, 0.0f}, -1.5707963f);
    std::vector<Instance> instances(1);
    instances[0].mesh = renderer->builtin(BuiltinMesh::plane);
    instances[0].scale = {200.0f, 1.0f, 200.0f};
    instances[0].position = {0.0, -1.0, 0.0};
    std::vector<Material> materials(1);
    materials[0].base_color = {0.5f, 0.5f, 0.5f};
    frame.materials = materials;
    frame.instances = instances;
    frame.lighting.background = {0.0f, 0.0f, 0.0f};
    frame.lighting.sun_direction = {0.0f, 1.0f, 0.0f};
    frame.lighting.sun_light = {1.0f, 1.0f, 1.0f};
    renderer->set_foliage_ground_grid(64.0, 2);
    for (i32 z = -1; z <= 0; ++z) {
        for (i32 x = -1; x <= 0; ++x) GIANT_CHECK(renderer->set_foliage_heights(x, z, std::vector<float>(4, 0.0f)));
    }
    std::vector<FoliageKind> kinds(1);
    kinds[0].mesh = renderer->builtin(BuiltinMesh::plane);
    kinds[0].density = 1.0f;
    kinds[0].spacing = 0.5f;
    kinds[0].reach = 20.0f;
    // What a few frames grow (counted on the GPU, read back a frame or two late).
    const auto grown = [&] {
        frame.foliage = kinds;
        int quiet = 0;
        for (int i = 0; i < 64 && (i < 3 || quiet < 3); ++i) {
            rhi::CommandList* cmd = device->begin_frame(nullptr);
            GIANT_CHECK(cmd != nullptr);
            if (cmd != nullptr) {
                renderer->render(*cmd, target, frame);
                device->end_frame();
            }
            const RenderStats& st = renderer->last_stats();
            quiet = st.streamed_in == 0 && st.waiting == 0 && st.foliage_ground_waiting == 0 ? quiet + 1 : 0;
        }
        device->wait_idle();
        return renderer->last_stats().foliage_grown;
    };
    const u32 unmasked = grown();
    GIANT_CHECK(unmasked > 100);
    // Masked, no mask tiles: none.
    kinds[0].mask = 0;
    const u32 no_tiles = grown();
    // Every bit set: as unmasked.
    const usize texels = usize{k_foliage_mask_side} * k_foliage_mask_side;
    for (i32 z = -1; z <= 0; ++z) {
        for (i32 x = -1; x <= 0; ++x) GIANT_CHECK(renderer->set_foliage_mask(x, z, std::vector<u16>(texels, 0xFFFFu)));
    }
    const u32 all_set = grown();
    // Bit 0 west of x = 0 alone (east: the other bits): about half.
    for (i32 z = -1; z <= 0; ++z) {
        GIANT_CHECK(renderer->set_foliage_mask(-1, z, std::vector<u16>(texels, 1u)));
        GIANT_CHECK(renderer->set_foliage_mask(0, z, std::vector<u16>(texels, 0xFFFEu)));
    }
    const u32 west = grown();
    std::printf("    grown: %u unmasked, %u masked without tiles, %u all bits set, %u with bit 0 west only\n", unmasked,
                no_tiles, all_set, west);
    GIANT_CHECK(no_tiles == 0);
    GIANT_CHECK(all_set == unmasked);
    GIANT_CHECK(std::abs(static_cast<double>(west) - 0.5 * unmasked) <= 0.1 * unmasked);
    GIANT_CHECK(!device->device_lost() && device->validation_errors() == 0);
    device->destroy(target);
}

GIANT_TEST("render: d3d12 the grass's shade darkens the ground between blades, not their tops, and only with blades") {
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
    // From 10 m straight above (0, 0), the sun overhead: a floor at 0, and cubes 0.3 m across grown
    // on it every half metre (a blade kind: a two-sided material), their tops at 0.15 m.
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
    frame.settings.voxel_far_field = false;
    frame.settings.grow_pixels = 0.0f;
    frame.settings.tone_mapper = ToneMapper::linear; // (so light's ratios are the image's, sRGB undone)
    frame.view.position = {0.0, 10.0, 0.0};
    frame.view.orientation = quat_from_axis_angle({1.0f, 0.0f, 0.0f}, -1.5707963f);
    std::vector<Instance> instances(1);
    instances[0].mesh = renderer->builtin(BuiltinMesh::plane);
    instances[0].scale = {200.0f, 1.0f, 200.0f};
    std::vector<Material> materials(2);
    materials[0].base_color = {0.5f, 0.5f, 0.5f};
    materials[1].base_color = {0.5f, 0.5f, 0.5f};
    materials[1].two_sided = true;
    frame.materials = materials;
    frame.instances = instances;
    frame.lighting.background = {0.0f, 0.0f, 0.0f};
    frame.lighting.sun_direction = {0.0f, 1.0f, 0.0f};
    frame.lighting.sun_light = {1.0f, 1.0f, 1.0f};
    renderer->set_foliage_ground_grid(64.0, 2);
    for (i32 z = -1; z <= 0; ++z) {
        for (i32 x = -1; x <= 0; ++x) GIANT_CHECK(renderer->set_foliage_heights(x, z, std::vector<float>(4, 0.0f)));
    }
    std::vector<FoliageKind> kinds(1);
    kinds[0].mesh = renderer->builtin(BuiltinMesh::cube);
    kinds[0].material = 1;
    kinds[0].density = 1.0f;
    kinds[0].spacing = 0.5f;
    kinds[0].jitter = 0.0f;
    kinds[0].scale_min = 0.3f;
    kinds[0].scale_max = 0.3f;
    kinds[0].reach = 30.0f;
    frame.foliage = kinds;
    const auto draw = [&](float shade) {
        frame.settings.grass_shade = shade;
        int quiet = 0;
        for (int i = 0; i < 64 && (i < 4 || quiet < 3); ++i) {
            rhi::CommandList* cmd = device->begin_frame(nullptr);
            GIANT_CHECK(cmd != nullptr);
            if (cmd != nullptr) {
                renderer->render(*cmd, target, frame);
                device->end_frame();
            }
            const RenderStats& st = renderer->last_stats();
            quiet = st.streamed_in == 0 && st.waiting == 0 && st.foliage_ground_waiting == 0 ? quiet + 1 : 0;
        }
        device->wait_idle();
        return device->read_texture(target);
    };
    const std::vector<u8> plain = draw(0.0f);
    const std::vector<u8> shaded = draw(4.0f);
    GIANT_CHECK(renderer->last_stats().foliage_grown > 100);
    GIANT_CHECK(plain.size() == k_w * k_h * 4 && shaded.size() == plain.size());
    if (plain.size() == k_w * k_h * 4 && shaded.size() == plain.size()) {
        // The cubes' tops (at 0.15 m, their own top: none over them) keep the sun's full light; the
        // floor between them takes exp(-0.5 x 4 x 0.156) of it, about 73% (linear; 87% in sRGB's steps).
        const auto linear = [](int v) {
            const double c = v / 255.0;
            return c <= 0.04045 ? c / 12.92 : std::pow((c + 0.055) / 1.055, 2.4);
        };
        u32 darker = 0, brighter = 0, kept = 0, as_expected = 0;
        for (usize i = 0; i < k_w * k_h; ++i) {
            const int a = plain[i * 4], b = shaded[i * 4];
            brighter += b > a + 2 ? 1u : 0u;
            kept += std::abs(a - b) <= 2 ? 1u : 0u;
            if (b < a - 4 && a > 40) {
                ++darker;
                const double ratio = linear(b) / linear(a);
                as_expected += ratio > 0.66 && ratio < 0.80 ? 1u : 0u;
            }
        }
        std::printf("    of %u pixels: %u darker with the grass's shade (%u by 66 to 80%%), %u kept, %u brighter\n", k_w * k_h,
                    darker, as_expected, kept, brighter);
        GIANT_CHECK(brighter == 0);
        GIANT_CHECK(darker > k_w * k_h / 3);
        GIANT_CHECK(as_expected > darker * 9 / 10);
        GIANT_CHECK(kept > k_w * k_h / 6);
    }
    // Not blades (a one-sided material): no shade.
    kinds[0].material = 0;
    frame.foliage = kinds;
    const std::vector<u8> opaque_plain = draw(0.0f);
    const std::vector<u8> opaque_shaded = draw(4.0f);
    GIANT_CHECK(opaque_plain == opaque_shaded);
    GIANT_CHECK(!device->device_lost() && device->validation_errors() == 0);
    device->destroy(target);
}

GIANT_TEST("render: d3d12 past where grass grows the ground takes its colour; far_grass 0, bare ground") {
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
    // From 10 m straight above (0, 0), 60 degrees: grey terrain ground out to the frame's corners (about
    // 8 m), and a red kind reaching 4 m (its ground's colour from 2.7 m out, all of it past 4 m): half
    // metre cubes a quarter metre apart, about 1.7 of leaf a square metre (most of the ground hidden).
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
    frame.settings.voxel_far_field = false;
    frame.settings.grass_shade = 0.0f;
    frame.settings.grow_pixels = 0.0f;
    frame.settings.tone_mapper = ToneMapper::linear;
    frame.view.position = {0.0, 10.0, 0.0};
    frame.view.orientation = quat_from_axis_angle({1.0f, 0.0f, 0.0f}, -1.5707963f);
    std::vector<Instance> instances(1);
    instances[0].mesh = renderer->builtin(BuiltinMesh::plane);
    instances[0].scale = {200.0f, 1.0f, 200.0f};
    std::vector<Material> materials(2);
    materials[0].terrain = true;
    materials[1].base_color = {1.0f, 0.0f, 0.0f};
    materials[1].two_sided = true;
    std::vector<TerrainLayer> layers(1);
    layers[0].base_color = {0.5f, 0.5f, 0.5f};
    frame.materials = materials;
    frame.instances = instances;
    frame.terrain_layers = layers;
    frame.lighting.background = {0.0f, 0.0f, 0.0f};
    frame.lighting.sun_direction = {0.0f, 1.0f, 0.0f};
    frame.lighting.sun_light = {1.0f, 1.0f, 1.0f};
    renderer->set_foliage_ground_grid(64.0, 2);
    for (i32 z = -1; z <= 0; ++z) {
        for (i32 x = -1; x <= 0; ++x) GIANT_CHECK(renderer->set_foliage_heights(x, z, std::vector<float>(4, 0.0f)));
    }
    std::vector<FoliageKind> kinds(1);
    kinds[0].mesh = renderer->builtin(BuiltinMesh::cube);
    kinds[0].material = 1;
    kinds[0].density = 1.0f;
    kinds[0].spacing = 0.25f;
    kinds[0].scale_min = 0.5f;
    kinds[0].scale_max = 0.5f;
    kinds[0].reach = 4.0f;
    frame.foliage = kinds;
    const auto draw = [&](float far) {
        frame.settings.far_grass = far;
        int quiet = 0;
        for (int i = 0; i < 64 && (i < 4 || quiet < 3); ++i) {
            rhi::CommandList* cmd = device->begin_frame(nullptr);
            GIANT_CHECK(cmd != nullptr);
            if (cmd != nullptr) {
                renderer->render(*cmd, target, frame);
                device->end_frame();
            }
            const RenderStats& st = renderer->last_stats();
            quiet = st.streamed_in == 0 && st.waiting == 0 && st.foliage_ground_waiting == 0 ? quiet + 1 : 0;
        }
        device->wait_idle();
        return device->read_texture(target);
    };
    const std::vector<u8> bare = draw(0.0f);
    const std::vector<u8> grassy = draw(1.0f);
    GIANT_CHECK(renderer->last_stats().foliage_grown > 10);
    GIANT_CHECK(bare.size() == k_w * k_h * 4 && grassy.size() == bare.size());
    if (bare.size() == k_w * k_h * 4 && grassy.size() == bare.size()) {
        // Within 1.7 m of under the camera (the middle): unchanged (the same cubes). Past 4.3 m: red over
        // grey (ground, or the last grown cubes, red too).
        u32 middle_kept = 0, middle = 0, far_red = 0, far = 0;
        for (u32 y = 0; y < k_h; ++y) {
            for (u32 x = 0; x < k_w; ++x) {
                const double dx = (x + 0.5) / k_w * 2.0 - 1.0, dy = (y + 0.5) / k_h * 2.0 - 1.0;
                const double r = std::sqrt(dx * dx + dy * dy); // 1: 5.8 m out (10 m x tan 30)
                const usize i = (usize{y} * k_w + x) * 4;
                if (r < 0.3) {
                    ++middle;
                    middle_kept += std::abs(int(bare[i]) - int(grassy[i])) <= 2 && std::abs(int(bare[i + 1]) - int(grassy[i + 1])) <= 2 ? 1u : 0u;
                } else if (r > 0.75) {
                    ++far;
                    far_red += grassy[i] > grassy[i + 1] + 15 && grassy[i + 1] + 30 < bare[i + 1] ? 1u : 0u; // (red, not grey: darker too)
                }
            }
        }
        std::printf("    middle: %u of %u kept; far: %u of %u red\n", middle_kept, middle, far_red, far);
        GIANT_CHECK(middle > 0 && middle_kept > middle * 9 / 10);
        GIANT_CHECK(far > 0 && far_red > far * 9 / 10);
    }
    GIANT_CHECK(!device->device_lost() && device->validation_errors() == 0);
    device->destroy(target);
}

GIANT_TEST("render: d3d12 multisampled, a hairstyle's layers of cards are one surface: a pixel of hair shades one other at most") {
    rhi::DeviceDesc desc;
    desc.backend = rhi::Backend::d3d12;
    desc.software_adapter = true;
    desc.debug_layer = true;
    auto device = rhi::create_device(desc);
    if (device == nullptr) return; // not on Windows
    auto renderer = Renderer::create(*device);
    GIANT_CHECK(renderer != nullptr);
    if (renderer == nullptr) return;
    constexpr u32 k_w = 96, k_h = 96;
    rhi::TextureDesc target_desc;
    target_desc.width = k_w;
    target_desc.height = k_h;
    target_desc.format = rhi::Format::rgba8_srgb;
    target_desc.usage = rhi::TextureUsage::render_target;
    const rhi::TextureHandle target = device->create_texture(target_desc);
    // The three-surfaces test's place (from 10 m straight above, the crossing at pixel 56, 48),
    // but both sheets are cards of one hair instance, the lower 10 cm under the upper (1% of the
    // distance: further apart than one surface's depths run on, nearer than a hairstyle's layers),
    // over a dark floor. In the crossing the upper card has two samples (0 and 2), the lower one (3),
    // the floor one (1). Apart, the lower card's sample is not taken for the upper card's by the
    // depths running on: the upper sample's slope across the screen is the floor's step to the
    // right (pixel 57 sees the floor there), which carries it 2.3% of the depth past the lower card,
    // not onto it (the rule takes half a percent).
    FrameInput frame = measured_frame();
    const float pixel = static_cast<float>(2.0 * 10.0 * std::tan(0.5 * double(frame.view.vertical_fov_degrees) * 3.14159265358979 / 180.0) / k_h);
    geometry::TriangleMesh cards;
    const auto card = [&](float x0, float x1, float z0, float z1, float y) {
        const u32 first = static_cast<u32>(cards.vertices.size());
        const Vec3 up{0.0f, 1.0f, 0.0f};
        cards.vertices.push_back({{x0, y, z1}, up, {0.0f, 1.0f}});
        cards.vertices.push_back({{x1, y, z1}, up, {1.0f, 1.0f}});
        cards.vertices.push_back({{x1, y, z0}, up, {1.0f, 0.0f}});
        cards.vertices.push_back({{x0, y, z0}, up, {0.0f, 0.0f}});
        for (const u32 i : {0u, 1u, 2u, 0u, 2u, 3u}) {
            cards.indices.push_back(first + i);
        }
    };
    card(pixel * 8.5f - 1.0f, pixel * 8.5f, -2.0f, 2.0f, 0.0f);
    card(-1.0f, 3.0f, pixel * 0.5f, pixel * 0.5f + 4.0f, -0.1f);
    geometry::generate_tangents(cards);
    std::vector<Instance> instances(2);
    instances[0].mesh = renderer->add_mesh(geometry::build_clusters(cards));
    GIANT_CHECK(instances[0].mesh != k_no_mesh);
    instances[0].position = DVec3{300.0, 0.0, 0.0};
    instances[1].mesh = renderer->builtin(BuiltinMesh::plane);
    instances[1].scale = {200.0f, 1.0f, 200.0f};
    // (Its middle, where its two triangles meet, well off the picture: under the crossing it split
    // pixel 47, 48's floor in two surfaces, and a pixel of hair shades one other at most.)
    instances[1].position = {330.0, -1.0, 30.0};
    instances[1].material = 1;
    std::vector<Material> materials(2);
    materials[0].base_color = {0.5f, 0.5f, 0.5f};
    materials[0].roughness = 0.9f;
    materials[0].hair_card_look = 0;
    materials[1].base_color = {0.05f, 0.05f, 0.05f};
    materials[1].roughness = 0.9f;
    // Lit alike wherever they are (no highlights, no strands apart, no darker roots).
    std::vector<HairCardLook> looks(1);
    looks[0].shine = 0.0f;
    looks[0].second_shine = 0.0f;
    looks[0].backlight = 0.0f;
    looks[0].root_darkness = 0.0f;
    looks[0].variation = 0.0f;
    looks[0].depth_shade = 0.0f;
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
    frame.settings.voxel_far_field = false;
    frame.settings.grow_pixels = 0.0f;
    frame.view.position = {300.0, 10.0, 0.0};
    frame.view.orientation = quat_from_axis_angle({1.0f, 0.0f, 0.0f}, -1.5707963f);
    frame.materials = materials;
    frame.instances = instances;
    frame.hair_card_looks = looks;
    frame.lighting.background = {0.0f, 0.0f, 0.0f};
    frame.lighting.sun_direction = {0.0f, 1.0f, 0.0f};
    frame.lighting.sun_light = {2.0f, 2.0f, 2.0f}; // (hair's diffuse light wraps: two thirds of a sheet's from straight above)
    frame.lighting.sky_light = {0.5f, 0.5f, 0.5f};
    frame.lighting.ground_light = {0.5f, 0.5f, 0.5f};
    // The picture's green, with so many of an edge pixel's surfaces shaded and the hair in layers or not.
    const auto draw = [&](u32 surfaces, bool layers) {
        frame.settings.multisampling_surfaces = surfaces;
        frame.settings.multisampling_hair_layers = layers;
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
        device->wait_idle();
        GIANT_CHECK(renderer->last_stats().multisampled);
        const std::vector<u8> image = device->read_texture(target);
        std::vector<int> green(usize{k_w} * k_h, 0);
        GIANT_CHECK(image.size() == green.size() * 4);
        if (image.size() != green.size() * 4) return green;
        for (usize i = 0; i < green.size(); ++i) {
            green[i] = image[i * 4 + 1];
        }
        return green;
    };
    GIANT_CHECK(RenderSettings{}.multisampling_hair_layers);
    const std::vector<int> apart_two = draw(2, false);
    const std::vector<int> apart_four = draw(4, false);
    const std::vector<int> layers_two = draw(2, true);
    const std::vector<int> layers_four = draw(4, true);
    u32 apart_changed = 0;
    u32 layers_changed = 0;
    int looks_apart = 0; // the layers as one surface against every layer shaded apart
    usize looks_at = 0;
    int hair = 0;
    int floor_seen = 255;
    for (usize i = 0; i < apart_two.size(); ++i) {
        apart_changed += std::abs(apart_two[i] - apart_four[i]) > 3 ? 1u : 0u;
        layers_changed += std::abs(layers_two[i] - layers_four[i]) > 3 ? 1u : 0u;
        if (std::abs(layers_four[i] - apart_four[i]) > looks_apart) {
            looks_apart = std::abs(layers_four[i] - apart_four[i]);
            looks_at = i;
        }
        hair = std::max(hair, apart_four[i]);
        floor_seen = std::min(floor_seen, apart_four[i]);
    }
    const usize crossing = usize{48} * k_w + 56;
    std::printf("    hair %d bright, the floor %d; apart: %u pixels differ between two and four surfaces (the crossing %d "
                "against %d); in layers: %u (the crossing %d against %d); layers against apart, four shaded: %d at most\n",
                hair, floor_seen, apart_changed, apart_two[crossing], apart_four[crossing], layers_changed,
                layers_two[crossing], layers_four[crossing], looks_apart);
    std::printf("    most apart at pixel %u, %u: apart %d %d, in layers %d %d (two, four)\n", static_cast<u32>(looks_at % k_w),
                static_cast<u32>(looks_at / k_w), apart_two[looks_at], apart_four[looks_at], layers_two[looks_at],
                layers_four[looks_at]);
    GIANT_CHECK(hair > 40 && floor_seen < hair / 2);
    // Apart, the crossing holds three surfaces: two shaded leave the lower card's sample or the
    // floor's out, and the picture is another than with all of them (as for plain sheets).
    GIANT_CHECK(apart_changed >= 1);
    // In layers the two cards are one surface: no pixel holds more than two, so two shaded is the
    // whole picture.
    GIANT_CHECK(layers_changed == 0);
    // And it is the picture every layer shaded apart gives, the layers being lit alike: the
    // hair's edge over the floor as smooth as before.
    GIANT_CHECK(looks_apart <= 3);
    GIANT_CHECK(!device->device_lost() && device->validation_errors() == 0);
    device->destroy(target);
}

GIANT_TEST("render: lamp shadows are drawn once, again when a caster near moves, a few faces a frame (null device)") {
    NullScene s(false);
    if (s.renderer == nullptr) return;
    std::vector<Instance> instances(2);
    instances[0].mesh = s.renderer->builtin(BuiltinMesh::plane);
    instances[0].scale = {40.0f, 1.0f, 40.0f};
    instances[1].mesh = s.renderer->builtin(BuiltinMesh::cube);
    instances[1].position = {0.0, 1.0, -4.0};
    std::vector<LocalLight> lights(2);
    lights[0].position = {0.0, 2.5, -4.0};
    lights[0].shadow_id = 1;
    lights[1].position = {3.0, 2.5, -6.0};
    lights[1].kind = LightKind::spot;
    lights[1].shadow_id = 2;
    FrameInput frame = measured_frame();
    frame.instances = instances;
    frame.lights = lights;
    frame.view.position = {0.0, 2.0, 0.0};
    frame.settings.antialiasing = false;
    RenderStats st = s.draw(frame);
    GIANT_CHECK(st.lights == 2 && st.local_shadows == 2);
    GIANT_CHECK(st.local_shadow_drawn == 7 && st.local_shadow_waiting == 0 && st.local_shadow_tiles == 7);
    GIANT_CHECK(st.shadow_draws == 7); // a pass a face (the sun's pages asked for nothing)
    GIANT_CHECK(st.local_shadow_culls == 2); // one a light: the point light's six faces share theirs
    st = s.draw(frame);
    GIANT_CHECK(st.local_shadows == 2 && st.local_shadow_drawn == 0 && st.shadow_draws == 0); // kept
    GIANT_CHECK(st.local_shadow_culls == 0);
    // The cube moves: both lights reach it, both drawn again; the budget
    // leaves some for later, the old depths shading meanwhile.
    frame.settings.local_shadow_faces_per_frame = 4;
    instances[1].position.x += 0.5;
    st = s.draw(frame);
    GIANT_CHECK(st.local_shadows == 2 && st.local_shadow_drawn == 4 && st.local_shadow_waiting == 3);
    st = s.draw(frame);
    GIANT_CHECK(st.local_shadow_drawn == 3 && st.local_shadow_waiting == 0);
    // Without an id a light casts nothing; turned off, none do (tiles kept).
    lights[1].shadow_id = 0;
    st = s.draw(frame);
    GIANT_CHECK(st.lights == 2 && st.local_shadows == 1 && st.local_shadow_drawn == 0);
    frame.settings.local_shadows = false;
    st = s.draw(frame);
    GIANT_CHECK(st.lights == 2 && st.local_shadows == 0 && st.shadow_draws == 0 && st.local_shadow_tiles == 7);
    // Back on: drawn again (casters may have changed unseen).
    frame.settings.local_shadows = true;
    frame.settings.local_shadow_faces_per_frame = 24;
    st = s.draw(frame);
    GIANT_CHECK(st.local_shadows == 1 && st.local_shadow_drawn == 6);
    // The last casters gone: drawn again (empty), not left holding them.
    frame.instances = {};
    st = s.draw(frame);
    GIANT_CHECK(st.local_shadows == 1 && st.local_shadow_drawn == 6 && st.shadow_draws == 0);
    frame.instances = instances;
    s.draw(frame);
    // They go with the sun's shadows.
    frame.settings.shadows = false;
    st = s.draw(frame);
    GIANT_CHECK(st.lights == 2 && st.local_shadows == 0 && st.local_shadow_drawn == 0);
}

GIANT_TEST("render: a reflector in view gets a mirrored view, with the lamps behind the camera (null device)") {
    NullScene s;
    if (s.renderer == nullptr) return;
    // A wall 3 m ahead with a mirror on it, a block and a lamp behind the camera.
    std::vector<Instance> instances(2);
    instances[0].mesh = s.renderer->builtin(BuiltinMesh::cube);
    instances[0].position = {0.0, 1.5, -3.05};
    instances[0].scale = {4.0f, 3.0f, 0.1f};
    instances[1].mesh = s.renderer->builtin(BuiltinMesh::cube);
    instances[1].position = {1.0, 1.5, 2.0};
    std::vector<LocalLight> lights(1);
    lights[0].position = {0.0, 2.5, 6.0};
    lights[0].range = 4.0f; // (not reaching the camera's own view)
    lights[0].shadow_id = 9;
    std::vector<Reflector> reflectors(1);
    reflectors[0].center = {0.0, 1.5, -3.0};
    reflectors[0].across = {2.0f, 0.0f, 0.0f};
    reflectors[0].up = {0.0f, 1.5f, 0.0f};
    FrameInput frame = measured_frame();
    frame.instances = instances;
    frame.lights = lights;
    frame.view.position = {0.0, 1.5, 0.0};
    frame.settings.antialiasing = false;
    // Without: the lamp is behind the camera, shaded nowhere, casting nothing.
    RenderStats st = s.draw(frame);
    GIANT_CHECK(!st.planar_reflection && st.lights == 0 && st.local_shadows == 0);
    const u32 plain_draws = st.draws;
    frame.reflectors = reflectors;
    st = s.draw(frame);
    GIANT_CHECK(st.planar_reflection && st.planar_reflector == 0);
    GIANT_CHECK(st.draws == plain_draws + 2); // its raster and its shading
    // Timed on its own, before the frame's shading.
    std::vector<std::string> timed;
    for (const rhi::GpuTiming& t : s.device->gpu_timings()) timed.push_back(t.name);
    const auto mirror_at = std::find(timed.begin(), timed.end(), "mirror");
    GIANT_CHECK(mirror_at != timed.end() && std::find(mirror_at, timed.end(), "shading") != timed.end());
    // The lamp lights what the mirror shows, and casts there.
    GIANT_CHECK(st.lights == 0 && st.local_shadows == 1 && st.local_shadow_drawn == 6);
    st = s.draw(frame);
    GIANT_CHECK(st.planar_reflection && st.local_shadows == 1 && st.local_shadow_drawn == 0); // kept
    // Off by the setting, in a view that is not lit, with CPU culling, too far off, or
    // from behind the mirror.
    frame.settings.planar_reflections = false;
    GIANT_CHECK(!s.draw(frame).planar_reflection);
    frame.settings.planar_reflections = true;
    frame.settings.debug_view = DebugView::clusters;
    GIANT_CHECK(!s.draw(frame).planar_reflection);
    frame.settings.debug_view = DebugView::lit;
    frame.settings.gpu_culling = false;
    GIANT_CHECK(!s.draw(frame).planar_reflection);
    frame.settings.gpu_culling = true;
    frame.settings.planar_reflection_distance = 2.0f;
    GIANT_CHECK(!s.draw(frame).planar_reflection);
    frame.settings.planar_reflection_distance = std::numeric_limits<float>::quiet_NaN();
    GIANT_CHECK(!s.draw(frame).planar_reflection);
    frame.settings.planar_reflection_distance = 60.0f;
    frame.settings.planar_reflection_scale = std::numeric_limits<float>::quiet_NaN(); // (taken as 1)
    GIANT_CHECK(s.draw(frame).planar_reflection);
    frame.settings.planar_reflection_scale = 0.5f;
    GIANT_CHECK(s.draw(frame).planar_reflection);
    frame.view.position = {0.0, 1.5, -8.0};
    frame.view.orientation = quat_from_axis_angle({0.0f, 1.0f, 0.0f}, k_pi);
    GIANT_CHECK(!s.draw(frame).planar_reflection);
}

GIANT_TEST("render: d3d12 a mirror shows what is behind the camera, on the side it is on; without a reflector, not") {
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

    // A polished metal wall 3 m ahead (its face at z = -2.95), 4 m wide and 3 m tall, and a
    // glowing red block a metre across behind the camera, 1.5 m to its right: in the wall's
    // mirror image it stands 0.56 m right of the middle (about column 58 of 96), 0.37 m
    // across there (7 pixels). Nothing on screen or in the voxels' reflections can show it.
    const DVec3 origin{-30'000.0, 80.0, 45'000.0};
    std::vector<Instance> instances(2);
    instances[0].mesh = renderer->builtin(BuiltinMesh::cube);
    instances[0].position = origin + DVec3{0.0, 1.5, -3.0};
    instances[0].scale = {4.0f, 3.0f, 0.1f};
    instances[0].material = 0;
    instances[1].mesh = renderer->builtin(BuiltinMesh::cube);
    instances[1].position = origin + DVec3{1.5, 1.5, 2.0};
    instances[1].material = 1;
    std::vector<Material> materials(2);
    materials[0].base_color = {0.9f, 0.9f, 0.9f};
    materials[0].roughness = 0.03f;
    materials[0].metallic = 1.0f;
    materials[1].base_color = {0.8f, 0.02f, 0.02f};
    materials[1].roughness = 0.9f;
    materials[1].emissive = {1.0f, 0.0f, 0.0f};
    std::vector<Reflector> reflectors(1);
    reflectors[0].center = origin + DVec3{0.0, 1.5, -2.95};
    reflectors[0].across = {2.0f, 0.0f, 0.0f};
    reflectors[0].up = {0.0f, 1.5f, 0.0f};
    FrameInput frame = measured_frame();
    frame.settings.auto_exposure = false;
    frame.settings.bloom = false;
    frame.settings.antialiasing = false;
    frame.settings.multisampling = false;
    frame.settings.reflections = false; // (the voxels' and the screen's: the mirror's image alone)
    frame.settings.screen_space_reflections = false;
    frame.settings.gi = false;
    frame.view.position = origin + DVec3{0.0, 1.5, 0.0};
    frame.instances = instances;
    frame.materials = materials;
    frame.lighting.sun_direction = normalize_or_zero(Vec3{0.2f, 1.0f, 0.5f});
    frame.lighting.sun_light = {1.0f, 1.0f, 1.0f};
    frame.lighting.sky_light = {0.2f, 0.2f, 0.2f};
    frame.lighting.ground_light = {0.2f, 0.2f, 0.2f};
    const auto draw = [&] {
        for (int i = 0; i < 3; ++i) {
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
    const auto plain = draw();
    GIANT_CHECK(!renderer->last_stats().planar_reflection);
    frame.reflectors = reflectors;
    const auto mirrored = draw();
    GIANT_CHECK(renderer->last_stats().planar_reflection);
    frame.settings.planar_reflection_scale = 0.5f; // a smaller image shows it at the same place
    const auto half = draw();
    GIANT_CHECK(renderer->last_stats().planar_reflection);
    const usize size = usize{k_w} * k_h * 4;
    GIANT_CHECK(plain.size() == size && mirrored.size() == size && half.size() == size);
    if (plain.size() == size && mirrored.size() == size && half.size() == size) {
        const auto red = [](const std::vector<u8>& p, u32 x, u32 y) {
            const usize at = (usize{y} * k_w + x) * 4;
            return int{p[at]} - std::max(int{p[at + 1]}, int{p[at + 2]});
        };
        std::printf("mirror: red at (58, 32) %d plain, %d mirrored, %d at half size; at (38, 32) %d mirrored\n",
                    red(plain, 58, 32), red(mirrored, 58, 32), red(half, 58, 32), red(mirrored, 38, 32));
        // The block in the mirror, right of the middle; nothing red without the reflector,
        // nor at the same place left of the middle (a mirror does not swap sides).
        GIANT_CHECK(red(mirrored, 58, 32) > 80 && red(half, 58, 32) > 80);
        GIANT_CHECK(red(plain, 58, 32) < 20 && red(mirrored, 38, 32) < 20);
        // All of the red in the image: about the block's size there, and nowhere far from it.
        u32 count = 0, stray = 0;
        for (u32 y = 0; y < k_h; ++y) {
            for (u32 x = 0; x < k_w; ++x) {
                if (red(mirrored, x, y) > 80) {
                    ++count;
                    stray += x < 52 || x > 65 || y < 26 || y > 38 ? 1u : 0u;
                }
            }
        }
        std::printf("mirror: %u red pixels, %u away from the block's image\n", count, stray);
        GIANT_CHECK(count >= 25 && count <= 90 && stray == 0);
    }
    // A view that stops short draws nothing past its distance: the block, 8 m from the
    // mirrored camera, is gone from the image at 5 m.
    frame.settings.planar_reflection_scale = 1.0f;
    frame.settings.planar_reflection_far = 5.0f;
    const auto cut = draw();
    GIANT_CHECK(renderer->last_stats().planar_reflection);
    frame.settings.planar_reflection_far = 250.0f;
    // A lamp behind the camera, shaded nowhere in the frame's own view, lights what the
    // mirror shows: a white block left of the camera, green from the lamp in front of it.
    instances.push_back(instances[1]);
    instances[2].position = origin + DVec3{-1.5, 1.5, 2.0};
    instances[2].material = 2;
    materials.push_back({});
    materials[2].base_color = {0.8f, 0.8f, 0.8f};
    materials[2].roughness = 0.9f;
    frame.instances = instances;
    frame.materials = materials;
    const auto unlit = draw();
    std::vector<LocalLight> lamps(1);
    lamps[0].position = origin + DVec3{-1.5, 1.5, 0.9};
    lamps[0].color = {0.0f, 1.0f, 0.0f};
    lamps[0].intensity = 6.0f;
    lamps[0].range = 1.4f;
    frame.lights = lamps;
    const auto lamped = draw();
    GIANT_CHECK(renderer->last_stats().planar_reflection && renderer->last_stats().lights == 0);
    GIANT_CHECK(cut.size() == size && unlit.size() == size && lamped.size() == size);
    if (cut.size() == size && unlit.size() == size && lamped.size() == size) {
        const auto tint = [](const std::vector<u8>& p, u32 x, u32 y, u32 channel) {
            const usize at = (usize{y} * k_w + x) * 4;
            return int{p[at + channel]} - std::max(int{p[at + (channel + 1) % 3]}, int{p[at + (channel + 2) % 3]});
        };
        std::printf("mirror: red at (58, 32) %d cut at 5 m; green at (38, 32) %d without the lamp, %d with it\n",
                    tint(cut, 58, 32, 0), tint(unlit, 38, 32, 1), tint(lamped, 38, 32, 1));
        GIANT_CHECK(tint(cut, 58, 32, 0) < 20);
        GIANT_CHECK(tint(unlit, 38, 32, 1) < 20 && tint(lamped, 38, 32, 1) > 40);
        GIANT_CHECK(tint(lamped, 58, 32, 0) > 80); // (the red block still where it was)
    }
    GIANT_CHECK(!device->device_lost());
    GIANT_CHECK(device->validation_errors() == 0);
    device->destroy(target);
}

GIANT_TEST("render: d3d12 a lamp's shadow falls behind a block; a spot's too; without an id light goes through") {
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
    // The camera 10 m above the floor looking straight down (some 9 cm a
    // pixel, +x to the right); a lamp 1.5 m up and a block 1.2 m tall
    // standing 0.85-1.15 m to its right (+x): the floor past the block is
    // in its shadow out to some 5.7 m.
    std::vector<Instance> instances(2);
    instances[0].mesh = renderer->builtin(BuiltinMesh::plane);
    instances[0].position = DVec3{300.0, 0.0, 0.0};
    instances[0].scale = {40.0f, 1.0f, 40.0f};
    instances[1].mesh = renderer->builtin(BuiltinMesh::cube);
    instances[1].position = DVec3{301.0, 0.6, 0.0};
    instances[1].scale = {0.3f, 1.2f, 2.0f}; // (the cube is 1 m, centred)
    std::vector<Material> materials(1);
    materials[0].base_color = {0.8f, 0.8f, 0.8f};
    materials[0].roughness = 0.9f;
    std::vector<LocalLight> lights(1);
    lights[0].position = {300.0, 1.5, 0.0};
    lights[0].range = 6.0f;
    lights[0].intensity = 12.0f;
    lights[0].shadow_id = 1;
    FrameInput frame = measured_frame();
    frame.settings.auto_exposure = false;
    frame.settings.bloom = false;
    frame.settings.gi = false;
    frame.settings.physical_sky = false;
    frame.settings.reflections = false;
    frame.settings.screen_space_reflections = false;
    frame.settings.antialiasing = false;
    frame.settings.ambient_occlusion = false;
    frame.settings.contact_shadows = false;
    frame.view.position = {300.0, 10.0, 0.0};
    frame.view.orientation = quat_from_axis_angle({1.0f, 0.0f, 0.0f}, -1.5707963f);
    frame.instances = instances;
    frame.materials = materials;
    frame.lights = lights;
    frame.lighting.background = {0.0f, 0.0f, 0.0f};
    frame.lighting.sun_direction = {0.0f, 1.0f, 0.0f};
    frame.lighting.sun_light = {0.0f, 0.0f, 0.0f};
    frame.lighting.sky_light = {0.0f, 0.0f, 0.0f};
    frame.lighting.ground_light = {0.0f, 0.0f, 0.0f};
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
            quiet = st.streamed_in == 0 && st.waiting == 0 && st.local_shadow_waiting == 0 ? quiet + 1 : 0;
        }
        GIANT_CHECK(renderer->last_stats().lights == 1);
        device->wait_idle();
        return device->read_texture(target);
    };
    const auto green = [](const std::vector<u8>& image, u32 x) {
        const usize i = (static_cast<usize>(k_h / 2) * k_w + x) * 4;
        return i + 3 < image.size() ? static_cast<int>(image[i + 1]) : -1;
    };
    // Columns (some 9 cm each, 64 under the lamp): 41 is 2 m to the left
    // (open floor), 86 is 2 m to the right (behind the block).
    const std::vector<u8> point = draw();
    const u32 point_shadows = renderer->last_stats().local_shadows;
    lights[0].shadow_id = 0;
    const std::vector<u8> through = draw();
    // A spot 2 m up, 1 m to the left, looking down and to the right (its
    // block's shadow reaches out to some 3.6 m).
    lights[0].kind = LightKind::spot;
    lights[0].shadow_id = 5;
    lights[0].position = {299.0, 2.0, 0.0};
    lights[0].direction = {0.6f, -0.8f, 0.0f};
    lights[0].inner_angle = 0.6f;
    lights[0].outer_angle = 0.9f;
    const std::vector<u8> spot = draw();
    const u32 spot_shadows = renderer->last_stats().local_shadows;
    std::printf("    point: open %d, behind %d; no id: open %d, behind %d; spot: before %d, behind %d\n",
                green(point, 41), green(point, 86), green(through, 41), green(through, 86), green(spot, 64),
                green(spot, 86));
    GIANT_CHECK(point_shadows == 1 && spot_shadows == 1);
    GIANT_CHECK(green(point, 41) > 40);
    GIANT_CHECK(green(point, 86) >= 0 && green(point, 86) * 4 < green(point, 41));
    GIANT_CHECK(green(through, 86) > 40); // without shadows the light reaches behind
    GIANT_CHECK(std::abs(green(through, 41) - green(point, 41)) <= 2);
    GIANT_CHECK(green(spot, 64) > 40);
    GIANT_CHECK(green(spot, 86) >= 0 && green(spot, 86) * 4 < green(spot, 64));
    GIANT_CHECK(!device->device_lost() && device->validation_errors() == 0);
    device->destroy(target);
}

GIANT_TEST("render: lamps light the voxel world's bricks under global illumination (null device)") {
    NullScene s;
    if (s.renderer == nullptr) return;
    std::vector<Instance> instances(1);
    instances[0].mesh = s.renderer->builtin(BuiltinMesh::plane);
    instances[0].scale = {20.0f, 1.0f, 20.0f};
    std::vector<LocalLight> lights(2);
    lights[0].position = {0.0, 1.0, -3.0};
    lights[0].range = 4.0f;
    lights[1].position = {0.0, 1.0, 9000.0}; // reaches no brick
    FrameInput frame = measured_frame();
    frame.instances = instances;
    frame.lights = lights;
    frame.view.position = {0.0, 3.0, 0.0};
    frame.settings.antialiasing = false;
    frame.settings.voxel_ms_per_frame = 1000.0f;
    RenderStats st = s.draw(frame);
    for (int i = 0; i < 64 && (st.voxel_pending > 0 || st.gi_waiting > 0 || st.gi_lamps == 0); ++i) st = s.draw(frame);
    GIANT_CHECK(st.gi && st.gi_lamps == 1);
    frame.settings.local_lights = false; // lamps off: their words lit to nothing
    st = s.draw(frame);
    GIANT_CHECK(st.gi && st.gi_lamps == 0);
    frame.settings.local_lights = true;
    frame.settings.gi = false;
    st = s.draw(frame);
    GIANT_CHECK(!st.gi && st.gi_lamps == 0);
}

GIANT_TEST("render: what glows lights the voxel world's bricks under global illumination, and not once told not to (null device)") {
    NullScene s;
    if (s.renderer == nullptr) return;
    std::vector<Instance> instances(2);
    instances[0].mesh = s.renderer->builtin(BuiltinMesh::plane);
    instances[0].scale = {20.0f, 1.0f, 20.0f};
    instances[1].mesh = s.renderer->builtin(BuiltinMesh::cube);
    instances[1].position = {0.0, 1.0, -3.0};
    instances[1].scale = {0.3f, 0.3f, 0.3f};
    instances[1].material = 1;
    std::vector<Material> materials(2);
    materials[1].emissive = {4.0f, 2.0f, 1.0f};
    FrameInput frame = measured_frame();
    frame.instances = instances;
    frame.materials = materials;
    frame.view.position = {0.0, 3.0, 0.0};
    frame.settings.antialiasing = false;
    frame.settings.voxel_ms_per_frame = 1000.0f;
    RenderStats st = s.draw(frame);
    for (int i = 0; i < 64 && (st.voxel_pending > 0 || st.gi_waiting > 0 || st.gi_lamps == 0); ++i) st = s.draw(frame);
    GIANT_CHECK(st.gi && st.gi_lamps == 1 && st.glowing == 1 && st.glow_lights == 1);
    frame.settings.glow_light = false;
    st = s.draw(frame);
    GIANT_CHECK(st.gi && st.gi_lamps == 0 && st.glowing == 0 && st.glow_lights == 0);
    frame.settings.glow_light = true;
    materials[1].glow_light = false;
    st = s.draw(frame);
    GIANT_CHECK(st.glow_lights == 0);
    materials[1].glow_light = true;
    st = s.draw(frame);
    GIANT_CHECK(st.glow_lights == 1);
    frame.settings.gi = false;
    st = s.draw(frame);
    GIANT_CHECK(st.glow_lights == 0);
}

GIANT_TEST("render: d3d12 shaded ground at a trunk's foot is no paler than the ground about it") {
    rhi::DeviceDesc desc;
    desc.backend = rhi::Backend::d3d12;
    desc.software_adapter = true;
    desc.debug_layer = true;
    auto device = rhi::create_device(desc);
    if (device == nullptr) {
        return; // not on Windows
    }
    RendererDesc rd;
    rd.voxel_clipmap.levels = 6;
    rd.voxel_clipmap.bricks_per_axis = 16;
    rd.voxel_bricks = 4096;
    auto renderer = Renderer::create(*device, rd);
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

    // Grey ground in the shade of a long wall (the sun low from -X, the shadow out to x = 2.2),
    // under a bright sky, and a dark post half a metre thick and a metre high
    // (seen from above it hides little of the ground at its foot) standing in that shade. The ground's
    // voxels at the post's foot are the post's on every level that holds it, facing sideways: the
    // ground there found no voxel facing its way and took the sky's light for what was missing, a
    // pale rim round every trunk in a shaded wood (the owner's machine, 2026-12-23).
    const DVec3 origin{-40'000.0, 120.0, 70'000.0};
    std::vector<Instance> instances(3);
    instances[0].mesh = renderer->builtin(BuiltinMesh::plane);
    instances[0].position = origin;
    instances[0].scale = {12.0f, 1.0f, 12.0f};
    instances[0].material = 0;
    instances[1].mesh = renderer->builtin(BuiltinMesh::cube);
    instances[1].position = origin + DVec3{-3.3, 2.0, 0.0};
    instances[1].scale = {0.4f, 4.0f, 11.0f};
    instances[1].material = 1;
    instances[2].mesh = renderer->builtin(BuiltinMesh::cube);
    instances[2].position = origin + DVec3{0.0, 0.5, 0.0};
    instances[2].scale = {0.5f, 1.0f, 0.5f};
    instances[2].material = 1;
    std::vector<Material> materials(2);
    materials[0].base_color = {0.5f, 0.5f, 0.5f};
    materials[0].roughness = 0.9f;
    materials[1].base_color = {0.2f, 0.15f, 0.1f};
    materials[1].roughness = 0.9f;
    FrameInput frame = measured_frame();
    frame.settings.auto_exposure = false;
    frame.settings.bloom = false;
    frame.settings.ambient_occlusion = false; // (the voxels' light alone)
    frame.settings.contact_shadows = false;
    frame.view.position = origin + DVec3{0.0, 6.0, 0.0};
    frame.view.orientation = quat_from_axis_angle({1.0f, 0.0f, 0.0f}, -k_pi * 0.5f);
    frame.instances = instances;
    frame.materials = materials;
    frame.lighting.sun_direction = normalize_or_zero(Vec3{-0.8f, 0.6f, 0.0f});
    frame.lighting.sun_light = {6.0f, 6.0f, 6.0f};
    frame.lighting.sky_light = {1.0f, 1.2f, 1.5f};
    frame.lighting.ground_light = {0.3f, 0.3f, 0.3f};
    frame.settings.antialiasing = false;
    frame.settings.voxel_ms_per_frame = 1000.0f;
    frame.settings.gi = true;
    frame.settings.gi_bricks_per_frame = 4096;
    for (int i = 0; i < 16; ++i) {
        rhi::CommandList* cmd = device->begin_frame(nullptr);
        GIANT_CHECK(cmd != nullptr);
        if (cmd != nullptr) {
            renderer->render(*cmd, target, frame);
            device->end_frame();
        }
    }
    device->wait_idle();
    const auto lit = device->read_texture(target);
    const RenderStats st = renderer->last_stats();
    GIANT_CHECK(st.gi && st.gi_lit > 0 && st.gi_waiting == 0 && st.voxel_pending == 0);
    GIANT_CHECK(!device->device_lost() && device->validation_errors() == 0);
    GIANT_CHECK(lit.size() == k_w * k_h * 4);
    if (lit.size() == k_w * k_h * 4) {
        // About 0.108 m a pixel on the ground, the post's middle at the picture's: the ground on
        // the voxel beside the post's faces away from the sun's side and along the wall (0.38 m
        // from its middle), and the open shaded ground a metre and a half off.
        const auto blue = [&](u32 x, u32 y) {
            return int{lit[(static_cast<usize>(y) * k_w + x) * 4 + 2]};
        };
        const u32 cx = k_w / 2, cy = k_h / 2;
        const int foot = std::max(blue(cx - 4, cy), blue(cx, cy - 4));
        int open = 0;
        for (const u32 d : {13u, 14u, 15u}) {
            open = std::max({open, blue(cx - d, cy), blue(cx, cy - d), blue(cx, cy + d)});
        }
        // (To be read on the Windows software GPU: the numbers without the fix are not known.)
        std::printf("trunk foot: the ground at the foot %d, the open shaded ground %d (blue, of 255)\n",
                    foot, open);
        GIANT_CHECK(open > 0 && open < 250);
        GIANT_CHECK(foot <= open + 4);
        GIANT_CHECK(foot >= open / 2); // (nor a dark ring in its place)
    }
    device->destroy(target);
}

GIANT_TEST("render: d3d12 a lamp lights the voxel world, shadowed by it, and bounces its light") {
    rhi::DeviceDesc desc;
    desc.backend = rhi::Backend::d3d12;
    desc.software_adapter = true;
    desc.debug_layer = true;
    auto device = rhi::create_device(desc);
    if (device == nullptr) return; // not on Windows
    RendererDesc rd;
    rd.voxel_clipmap.levels = 6;
    rd.voxel_clipmap.bricks_per_axis = 16;
    rd.voxel_bricks = 4096;
    auto renderer = Renderer::create(*device, rd);
    GIANT_CHECK(renderer != nullptr);
    if (renderer == nullptr) return;
    constexpr u32 k_w = 96, k_h = 64;
    rhi::TextureDesc target_desc;
    target_desc.width = k_w;
    target_desc.height = k_h;
    target_desc.format = rhi::Format::rgba8_srgb;
    target_desc.usage = rhi::TextureUsage::render_target;
    const rhi::TextureHandle target = device->create_texture(target_desc);
    // Night: white ground and a red wall (x from 1.8 to 2.2 m, 2 m tall);
    // a lamp 1 m up at x = 1.2 before it. The camera 6 m up looking down
    // (screen right is +X, some 0.108 m a pixel).
    const DVec3 origin{-40'000.0, 120.0, 70'000.0};
    std::vector<Instance> instances(2);
    instances[0].mesh = renderer->builtin(BuiltinMesh::plane);
    instances[0].position = origin;
    instances[0].scale = {12.0f, 1.0f, 12.0f};
    instances[0].material = 0;
    instances[1].mesh = renderer->builtin(BuiltinMesh::cube);
    instances[1].position = origin + DVec3{2.0, 1.0, 0.0};
    instances[1].scale = {0.4f, 2.0f, 8.0f};
    instances[1].material = 1;
    std::vector<Material> materials(2);
    materials[0].base_color = {0.8f, 0.8f, 0.8f};
    materials[0].roughness = 0.9f;
    materials[1].base_color = {0.9f, 0.05f, 0.05f};
    materials[1].roughness = 0.9f;
    std::vector<LocalLight> lights(1);
    lights[0].position = origin + DVec3{1.2, 1.0, 0.0};
    lights[0].range = 3.0f;
    lights[0].intensity = 4.0f;
    lights[0].color = {1.0f, 1.0f, 1.0f};
    FrameInput frame = measured_frame();
    frame.settings.auto_exposure = false;
    frame.settings.bloom = false;
    frame.settings.antialiasing = false;
    frame.settings.physical_sky = false;
    frame.settings.ambient_occlusion = false;
    frame.settings.contact_shadows = false;
    frame.settings.voxel_ms_per_frame = 1000.0f;
    frame.settings.gi_bricks_per_frame = 4096;
    frame.view.position = origin + DVec3{0.0, 6.0, 0.0};
    frame.view.orientation = quat_from_axis_angle({1.0f, 0.0f, 0.0f}, -k_pi * 0.5f);
    frame.instances = instances;
    frame.materials = materials;
    frame.lights = lights;
    frame.lighting.background = {0.0f, 0.0f, 0.0f};
    frame.lighting.sun_direction = {0.0f, 1.0f, 0.0f};
    frame.lighting.sun_light = {0.0f, 0.0f, 0.0f};
    frame.lighting.sky_light = {0.0f, 0.0f, 0.0f};
    frame.lighting.ground_light = {0.0f, 0.0f, 0.0f};
    const auto draw = [&](bool gi, DebugView view) {
        frame.settings.gi = gi;
        frame.settings.debug_view = view;
        for (int i = 0; i < 16; ++i) {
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
    const auto at = [](const std::vector<u8>& p, double x, u32 c) {
        const u32 col = static_cast<u32>(static_cast<int>(k_w / 2) + static_cast<int>(x / 0.108));
        const usize i = (static_cast<usize>(k_h / 2) * k_w + col) * 4 + c;
        return i < p.size() ? int{p[i]} : -1;
    };
    // The voxel world as it is lit: the ground under the lamp bright, the
    // ground behind the wall in its shadow, past its reach dark.
    const std::vector<u8> voxels = draw(true, DebugView::voxels);
    GIANT_CHECK(renderer->last_stats().gi && renderer->last_stats().gi_lamps == 1);
    // The lit view: the lamp's light bounced off the red wall reddens the
    // ground before it (with global illumination, not without).
    const std::vector<u8> lit = draw(true, DebugView::lit);
    const std::vector<u8> flat = draw(false, DebugView::lit);
    std::printf("    voxels: under %d, behind the wall %d, far %d; red-green at x = 1.5: gi %d, none %d\n",
                at(voxels, 1.2, 1), at(voxels, 3.5, 1), at(voxels, -4.0, 1), at(lit, 1.5, 0) - at(lit, 1.5, 1),
                at(flat, 1.5, 0) - at(flat, 1.5, 1));
    GIANT_CHECK(at(voxels, 1.2, 1) > 40);
    GIANT_CHECK(at(voxels, 3.5, 1) >= 0 && at(voxels, 3.5, 1) * 4 < at(voxels, 1.2, 1));
    GIANT_CHECK(at(voxels, -4.0, 1) >= 0 && at(voxels, -4.0, 1) <= 6);
    GIANT_CHECK(at(lit, 1.5, 0) - at(lit, 1.5, 1) > at(flat, 1.5, 0) - at(flat, 1.5, 1) + 2);
    GIANT_CHECK(!device->device_lost() && device->validation_errors() == 0);
    device->destroy(target);
}

GIANT_TEST("render: d3d12 what glows lights the ground near it, not behind a wall, and nothing once told not to") {
    rhi::DeviceDesc desc;
    desc.backend = rhi::Backend::d3d12;
    desc.software_adapter = true;
    desc.debug_layer = true;
    auto device = rhi::create_device(desc);
    if (device == nullptr) return; // not on Windows
    RendererDesc rd;
    rd.voxel_clipmap.levels = 6;
    rd.voxel_clipmap.bricks_per_axis = 16;
    rd.voxel_bricks = 4096;
    auto renderer = Renderer::create(*device, rd);
    GIANT_CHECK(renderer != nullptr);
    if (renderer == nullptr) return;
    constexpr u32 k_w = 96, k_h = 64;
    rhi::TextureDesc target_desc;
    target_desc.width = k_w;
    target_desc.height = k_h;
    target_desc.format = rhi::Format::rgba8_srgb;
    target_desc.usage = rhi::TextureUsage::render_target;
    const rhi::TextureHandle target = device->create_texture(target_desc);
    // Night: white ground, a green sign (3 m along z, 1 m tall, 5 cm thick) at x = 0.6 facing -X and +X,
    // and a grey wall behind it (x from 1.8 to 2.2 m, 2 m tall). The camera 6 m up looking down
    // (screen right is +X, some 0.108 m a pixel).
    const DVec3 origin{-40'000.0, 120.0, 70'000.0};
    std::vector<Instance> instances(3);
    instances[0].mesh = renderer->builtin(BuiltinMesh::plane);
    instances[0].position = origin;
    instances[0].scale = {12.0f, 1.0f, 12.0f};
    instances[1].mesh = renderer->builtin(BuiltinMesh::cube);
    instances[1].position = origin + DVec3{2.0, 1.0, 0.0};
    instances[1].scale = {0.4f, 2.0f, 8.0f};
    instances[2].mesh = renderer->builtin(BuiltinMesh::cube);
    instances[2].position = origin + DVec3{0.6, 0.6, 0.0};
    instances[2].scale = {0.05f, 1.0f, 3.0f};
    instances[2].material = 1;
    std::vector<Material> materials(2);
    materials[0].base_color = {0.8f, 0.8f, 0.8f};
    materials[0].roughness = 0.9f;
    materials[1].base_color = {0.1f, 0.1f, 0.1f};
    materials[1].emissive = {0.0f, 3.0f, 0.3f};
    FrameInput frame = measured_frame();
    frame.settings.auto_exposure = false;
    frame.settings.bloom = false;
    frame.settings.antialiasing = false;
    frame.settings.physical_sky = false;
    frame.settings.ambient_occlusion = false;
    frame.settings.contact_shadows = false;
    frame.settings.voxel_ms_per_frame = 1000.0f;
    frame.settings.gi_bricks_per_frame = 4096;
    frame.view.position = origin + DVec3{0.0, 6.0, 0.0};
    frame.view.orientation = quat_from_axis_angle({1.0f, 0.0f, 0.0f}, -k_pi * 0.5f);
    frame.instances = instances;
    frame.materials = materials;
    frame.lighting.background = {0.0f, 0.0f, 0.0f};
    frame.lighting.sun_direction = {0.0f, 1.0f, 0.0f};
    frame.lighting.sun_light = {0.0f, 0.0f, 0.0f};
    frame.lighting.sky_light = {0.0f, 0.0f, 0.0f};
    frame.lighting.ground_light = {0.0f, 0.0f, 0.0f};
    const auto draw = [&](bool gi, DebugView view) {
        frame.settings.gi = gi;
        frame.settings.debug_view = view;
        for (int i = 0; i < 16; ++i) {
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
    const auto at = [](const std::vector<u8>& p, double x, u32 c) {
        const u32 col = static_cast<u32>(static_cast<int>(k_w / 2) + static_cast<int>(x / 0.108));
        const usize i = (static_cast<usize>(k_h / 2) * k_w + col) * 4 + c;
        return i < p.size() ? int{p[i]} : -1;
    };
    const std::vector<u8> lit = draw(true, DebugView::lit);
    const RenderStats with = renderer->last_stats();
    GIANT_CHECK(with.gi && with.glowing == 1 && with.glow_lights >= 2 && with.gi_lamps >= 2);
    materials[1].glow_light = false;
    const std::vector<u8> alone = draw(true, DebugView::lit);
    GIANT_CHECK(renderer->last_stats().glow_lights == 0);
    materials[1].glow_light = true;
    frame.settings.glow_light = false;
    const std::vector<u8> off = draw(true, DebugView::lit);
    std::printf("    green on the ground: 0.6 m before the sign %d, 2 m %d, behind the wall %d; told not to %d, off %d\n",
                at(lit, 0.0, 1), at(lit, -1.4, 1), at(lit, 3.2, 1), at(alone, 0.0, 1), at(off, 0.0, 1));
    GIANT_CHECK(at(lit, 0.0, 1) > 60 && at(lit, 0.0, 1) > 2 * at(lit, 0.0, 0));
    GIANT_CHECK(at(lit, -1.4, 1) > 15 && at(lit, -1.4, 1) < at(lit, 0.0, 1));
    GIANT_CHECK(at(lit, 3.2, 1) >= 0 && at(lit, 3.2, 1) * 4 < at(lit, 0.0, 1));
    GIANT_CHECK(at(alone, 0.0, 1) >= 0 && at(alone, 0.0, 1) < 6 && at(off, 0.0, 1) >= 0 && at(off, 0.0, 1) < 6);
    GIANT_CHECK(!device->device_lost() && device->validation_errors() == 0);
    device->destroy(target);
}

GIANT_TEST("render: d3d12 a laid instance a few centimetres under the ground's triangles shows over them; not laid, or far under, hidden") {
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
    constexpr u32 k_w = 64, k_h = 48;
    rhi::TextureDesc target_desc;
    target_desc.width = k_w;
    target_desc.height = k_h;
    target_desc.format = rhi::Format::rgba8_srgb;
    target_desc.usage = rhi::TextureUsage::render_target;
    const rhi::TextureHandle target = device->create_texture(target_desc);
    // A dark ground, and a red road 3 cm under it (as under a far ground triangle that cuts a
    // corner over it); the camera 2 m up looks a little down at them.
    std::vector<Instance> instances(2);
    instances[0].mesh = renderer->builtin(BuiltinMesh::plane);
    instances[0].scale = {400.0f, 1.0f, 400.0f};
    instances[0].always_mesh = true;
    instances[1] = instances[0];
    instances[1].position = {0.0, -0.03, 0.0};
    instances[1].material = 1;
    instances[1].laid = true;
    std::vector<Material> materials(2);
    materials[0].base_color = {0.05f, 0.05f, 0.05f};
    materials[0].roughness = 0.9f;
    // (Red enough that the grain of a laid mesh with no images, laid_grain, leaves every pixel
    // of it red: its paler stones not washed out, its bitumen not too dim to tell.)
    materials[1].base_color = {0.6f, 0.02f, 0.02f};
    materials[1].roughness = 0.9f;
    FrameInput frame = measured_frame();
    frame.settings.auto_exposure = false;
    frame.settings.bloom = false;
    frame.view.position = {0.0, 2.0, 0.0};
    frame.view.orientation = quat_from_axis_angle({1.0f, 0.0f, 0.0f}, degrees_to_radians(-10.0f));
    frame.instances = instances;
    frame.materials = materials;
    frame.lighting.sun_direction = normalize_or_zero(Vec3{0.2f, 0.7f, -0.6f});
    frame.lighting.sun_light = {2.6f, 2.5f, 2.3f};
    frame.lighting.sky_light = {0.15f, 0.25f, 0.45f};
    frame.lighting.ground_light = {0.08f, 0.07f, 0.06f};
    frame.settings.gi = false;
    frame.settings.voxel_world = false;
    frame.settings.shadows = false; // (the ground over the road would shade it here)
    frame.settings.antialiasing = false;
    const auto draw = [&] {
        for (int i = 0; i < 3; ++i) {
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
    const auto laid = draw();
    instances[1].laid = false;
    const auto plain = draw();
    // Laid, but two metres under: more than a few pixels at any distance in the lower half.
    instances[1].laid = true;
    instances[1].position = {0.0, -2.0, 0.0};
    const auto deep = draw();
    const usize size = usize{k_w} * k_h * 4;
    GIANT_CHECK(laid.size() == size && plain.size() == size && deep.size() == size);
    if (laid.size() == size && plain.size() == size && deep.size() == size) {
        usize red_laid = 0, red_plain = 0, red_deep = 0;
        int shown = 0;
        for (u32 y = k_h / 2; y < k_h; ++y) {
            for (u32 x = 0; x < k_w; ++x) {
                const usize i = (static_cast<usize>(y) * k_w + x) * 4;
                // (Red against the grey ground, by a margin its grain keeps: a laid mesh with no
                // images has tarmac's grain, laid_grain, whose bitumen is dim and whose stones
                // shine a little.)
                const auto red = [i](const std::vector<u8>& p) { return int{p[i]} > int{p[i + 1]} * 3 / 2 + 10 ? usize{1} : usize{0}; };
                if (red(laid) == 0 && shown < 4) {
                    std::printf("laid: not red at %u, %u: %d %d %d\n", x, y, int{laid[i]}, int{laid[i + 1]}, int{laid[i + 2]});
                    ++shown;
                }
                red_laid += red(laid);
                red_plain += red(plain);
                red_deep += red(deep);
            }
        }
        const usize half = usize{k_w} * (k_h / 2);
        std::printf("laid: red pixels of %zu: laid %zu, not %zu, deep %zu\n", half, red_laid, red_plain, red_deep);
        GIANT_CHECK(red_laid == half && red_plain == 0 && red_deep == 0);
    }
    // A road's bank (its u marked as a soft edge's: laid_uv) as it goes in under the ground, with the sun's
    // shadows on: as bright as with none, not in the shadow of the ground it shows over, however soft
    // the road's edge is set.
    for (const float soft : {7.0f, 2.0f}) {
        geometry::TriangleMesh bank;
        for (const float z : {-200.0f, 200.0f}) {
            for (const float x : {-200.0f, 200.0f}) {
                geometry::Vertex v;
                v.position = {x, 0.0f, z};
                v.normal = {0.0f, 1.0f, 0.0f};
                v.uv = {4096.0f * soft + x * 0.25f, z * 0.25f};
                bank.vertices.push_back(v);
            }
        }
        bank.indices = {0, 2, 1, 1, 2, 3};
        instances[1].mesh = renderer->add_mesh(geometry::build_clusters(bank));
        GIANT_CHECK(instances[1].mesh != k_no_mesh);
        instances[1].scale = {1.0f, 1.0f, 1.0f};
        // (15 cm under: drawn over the ground from some way off, and well in its shadow.)
        instances[1].position = {0.0, -0.15, 0.0};
        frame.settings.shadows = false;
        const auto lit = draw();
        frame.settings.shadows = true;
        for (int i = 0; i < 12; ++i) draw(); // (the shadows' pages are asked for, read back and drawn)
        const auto shadowed = draw();
        GIANT_CHECK(renderer->last_stats().shadows && renderer->last_stats().shadow_waiting == 0);
        GIANT_CHECK(lit.size() == size && shadowed.size() == size);
        if (lit.size() != size || shadowed.size() != size) continue;
        long with = 0, without = 0;
        int seen = 0;
        for (usize i = size / 2; i < size; i += 4) {
            if (int{lit[i]} <= int{lit[i + 1]} * 3 / 2 + 10) continue; // (the ground over it)
            ++seen;
            without += lit[i];
            with += shadowed[i];
        }
        std::printf("laid: a bank under the ground's edge, softness %.0f of 7: %d pixels of it, red %ld lit, %ld with shadows on\n",
                    static_cast<double>(soft), seen, without, with);
        GIANT_CHECK(seen > 100 && with * 1000 > without * 997); // (the same; 1 in 100 less in the ground's shadow)
    }
    GIANT_CHECK(!device->device_lost());
    GIANT_CHECK(device->validation_errors() == 0);
    device->destroy(target);
}

GIANT_TEST("render: d3d12 a low sun's shadow runs straight on from the ground onto a laid road") {
    rhi::DeviceDesc desc;
    desc.backend = rhi::Backend::d3d12;
    desc.software_adapter = true;
    desc.debug_layer = true;
    auto device = rhi::create_device(desc);
    if (device == nullptr) return; // not on Windows
    auto renderer = Renderer::create(*device);
    GIANT_CHECK(renderer != nullptr);
    if (renderer == nullptr) return;
    constexpr u32 k_w = 128, k_h = 96;
    rhi::TextureDesc target_desc;
    target_desc.width = k_w;
    target_desc.height = k_h;
    target_desc.format = rhi::Format::rgba8_srgb;
    target_desc.usage = rhi::TextureUsage::render_target;
    const rhi::TextureHandle target = device->create_texture(target_desc);
    // A road 1 cm over the ground, from 8 m ahead on, and a wall a metre high along both, to the right,
    // the sun low beyond it: its shadow's edge runs away from the camera, over the ground and the road.
    std::vector<Instance> instances(3);
    instances[0].mesh = renderer->builtin(BuiltinMesh::plane);
    instances[0].scale = {80.0f, 1.0f, 80.0f};
    instances[1] = instances[0];
    instances[1].position = {0.0, 0.01, -28.0};
    instances[1].scale = {40.0f, 1.0f, 40.0f};
    instances[2].mesh = renderer->builtin(BuiltinMesh::cube);
    instances[2].position = {5.0, 0.5, -15.0};
    instances[2].scale = {0.3f, 1.0f, 40.0f};
    std::vector<Material> materials(1);
    materials[0].base_color = {0.5f, 0.5f, 0.5f};
    materials[0].roughness = 0.9f;
    FrameInput frame = measured_frame();
    frame.settings.auto_exposure = false;
    frame.settings.bloom = false;
    frame.settings.gi = false;
    frame.settings.voxel_world = false;
    frame.settings.physical_sky = false;
    frame.settings.reflections = false;
    frame.settings.screen_space_reflections = false;
    frame.settings.ambient_occlusion = false;
    frame.settings.contact_shadows = false;
    frame.settings.antialiasing = false;
    frame.view.position = {0.0, 2.0, 0.0};
    frame.view.orientation = quat_from_axis_angle({1.0f, 0.0f, 0.0f}, degrees_to_radians(-10.0f));
    frame.instances = instances;
    frame.materials = materials;
    frame.lighting.sun_direction = normalize_or_zero(Vec3{1.0f, 0.27f, 0.0f}); // some 15 degrees up
    frame.lighting.sun_light = {3.0f, 3.0f, 3.0f};
    frame.lighting.sky_light = {0.1f, 0.1f, 0.1f};
    frame.lighting.ground_light = {0.1f, 0.1f, 0.1f};
    const auto draw = [&](bool laid, bool shadows) {
        instances[1].laid = laid;
        frame.settings.shadows = shadows;
        for (int i = 0; i < (shadows ? 16 : 3); ++i) { // (the shadows' pages are asked for, read back and drawn)
            rhi::CommandList* cmd = device->begin_frame(nullptr);
            GIANT_CHECK(cmd != nullptr);
            if (cmd != nullptr) {
                renderer->render(*cmd, target, frame);
                device->end_frame();
            }
        }
        GIANT_CHECK(!shadows || renderer->last_stats().shadow_waiting == 0);
        device->wait_idle();
        return device->read_texture(target);
    };
    // How many of a row's pixels are in shadow, against the same picture without shadows.
    const auto shade = [&](const std::vector<u8>& with, const std::vector<u8>& without, u32 y) {
        int dark = 0;
        for (u32 x = 0; x < k_w; ++x) {
            const usize i = (static_cast<usize>(y) * k_w + x) * 4 + 1;
            if (i < with.size() && i < without.size() && int{with[i]} * 10 < int{without[i]} * 7) ++dark;
        }
        return dark;
    };
    const std::vector<u8> plain_lit = draw(false, false), plain = draw(false, true);
    const std::vector<u8> road_lit = draw(true, false), road = draw(true, true);
    int most = 0, least = static_cast<int>(k_w);
    for (u32 y = 42; y < 90; y += 4) { // (from some 20 m ahead to the ground before the road)
        const int as = shade(plain, plain_lit, y), is = shade(road, road_lit, y);
        std::printf("    road in a low sun's shadow, row %u: %d pixels, not laid %d\n", y, is, as);
        most = std::max(most, std::abs(is - as));
        least = std::min(least, as);
    }
    GIANT_CHECK(least > 4 && most <= 2);
    GIANT_CHECK(!device->device_lost() && device->validation_errors() == 0);
    device->destroy(target);
}

GIANT_TEST("render: d3d12 a laid mesh with no images has a grain up close, and nearly one colour from far (nothing finer than a pixel)") {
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
    constexpr u32 k_w = 96, k_h = 48;
    rhi::TextureDesc target_desc;
    target_desc.width = k_w;
    target_desc.height = k_h;
    target_desc.format = rhi::Format::rgba8_srgb;
    target_desc.usage = rhi::TextureUsage::render_target;
    const rhi::TextureHandle target = device->create_texture(target_desc);
    // A grey slab 800 m square, a repeat of its texture coordinates 4 m, seen from straight above.
    geometry::TriangleMesh slab;
    for (const float z : {-400.0f, 400.0f}) {
        for (const float x : {-400.0f, 400.0f}) {
            geometry::Vertex v;
            v.position = {x, 0.03f, z};
            v.normal = {0.0f, 1.0f, 0.0f};
            v.uv = {x * 0.25f, z * 0.25f};
            slab.vertices.push_back(v);
        }
    }
    slab.indices = {0, 2, 1, 1, 2, 3};
    const MeshId mesh = renderer->add_mesh(geometry::build_clusters(slab));
    GIANT_CHECK(mesh != k_no_mesh);
    std::vector<Instance> instances(1);
    instances[0].mesh = mesh;
    instances[0].laid = true;
    instances[0].always_mesh = true;
    std::vector<Material> materials(1);
    materials[0].base_color = {0.2f, 0.2f, 0.2f};
    materials[0].roughness = 0.9f;
    FrameInput frame = measured_frame();
    frame.settings.auto_exposure = false;
    frame.settings.bloom = false;
    frame.settings.gi = false;
    frame.settings.voxel_world = false;
    frame.settings.shadows = false;
    frame.settings.antialiasing = false;
    frame.settings.multisampling = false;
    frame.settings.tone_mapper = ToneMapper::linear;
    frame.view.orientation = quat_from_axis_angle({1.0f, 0.0f, 0.0f}, -1.5707963f);
    frame.instances = instances;
    frame.materials = materials;
    frame.lighting.sun_direction = {0.0f, 1.0f, 0.0f};
    frame.lighting.sun_light = {1.0f, 1.0f, 1.0f};
    frame.lighting.sky_light = {0.1f, 0.1f, 0.1f};
    frame.lighting.ground_light = {0.05f, 0.05f, 0.05f};
    // How far the picture's greens spread (the greatest less the least), from `height` up.
    const auto spread = [&](double height) {
        frame.view.position = {0.0, height, 0.0};
        for (int i = 0; i < 3; ++i) {
            rhi::CommandList* cmd = device->begin_frame(nullptr);
            GIANT_CHECK(cmd != nullptr);
            if (cmd != nullptr) {
                renderer->render(*cmd, target, frame);
                device->end_frame();
            }
        }
        device->wait_idle();
        const auto pixels = device->read_texture(target);
        GIANT_CHECK(pixels.size() == usize{k_w} * k_h * 4);
        int least = 255, most = 0;
        for (usize i = 1; i < pixels.size(); i += 4) {
            least = std::min(least, int{pixels[i]});
            most = std::max(most, int{pixels[i]});
        }
        return pixels.empty() ? -1 : most - least;
    };
    // (From 0.15 m a pixel is under 4 mm: the blotches and some of the stones show. From 300 m it
    // is metres: nothing does.)
    const int close = spread(0.15), far = spread(300.0);
    std::printf("laid grain: spread %d from 0.15 m, %d from 300 m\n", close, far);
    GIANT_CHECK(close >= 6); // (a flat colour spreads 0 or 1)
    // (From far only the widest stretches of older and newer surface are left, tens of metres
    // across: a few levels over the whole picture, none of the stones' contrast.)
    GIANT_CHECK(far >= 0 && far <= 8 && far * 4 <= close);
    GIANT_CHECK(!device->device_lost());
    GIANT_CHECK(device->validation_errors() == 0);
    device->destroy(target);
}

GIANT_TEST("render: d3d12 a laid mesh's soft edge shows the ground's layers through it, frayed; its hard edge and its middle stay its own") {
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
    constexpr u32 k_w = 96, k_h = 48;
    rhi::TextureDesc target_desc;
    target_desc.width = k_w;
    target_desc.height = k_h;
    target_desc.format = rhi::Format::rgba8_srgb;
    target_desc.usage = rhi::TextureUsage::render_target;
    const rhi::TextureHandle target = device->create_texture(target_desc);
    // A red road 4 m wide along z, three points across, seen from straight above on green ground
    // (a terrain layer). Its +x edge's vertices carry a soft edge's mark (their u a whole 4096
    // repeats out a level: common.slang's laid_uv); its -x edge is hard.
    const auto road = [](float level) {
        geometry::TriangleMesh mesh;
        for (const float z : {-40.0f, 40.0f}) {
            for (const float x : {-2.0f, 0.0f, 2.0f}) {
                geometry::Vertex v;
                v.position = {x, 0.03f, z};
                v.normal = {0.0f, 1.0f, 0.0f};
                v.uv = {x * 0.25f + (x > 1.0f ? level * 4096.0f : 0.0f), z * 0.25f};
                mesh.vertices.push_back(v);
            }
        }
        for (const u32 c : {0u, 1u}) {
            const u32 a = c, b = c + 1, d = c + 3, e = c + 4;
            mesh.indices.insert(mesh.indices.end(), {a, d, b, b, d, e});
        }
        return mesh;
    };
    const MeshId soft_mesh = renderer->add_mesh(geometry::build_clusters(road(7.0f)));
    const MeshId hard_mesh = renderer->add_mesh(geometry::build_clusters(road(0.0f)));
    GIANT_CHECK(soft_mesh != k_no_mesh && hard_mesh != k_no_mesh);
    std::vector<Instance> instances(2);
    instances[0].mesh = renderer->builtin(BuiltinMesh::plane);
    instances[0].scale = {400.0f, 1.0f, 400.0f};
    instances[0].always_mesh = true;
    instances[1].mesh = soft_mesh;
    instances[1].material = 1;
    instances[1].laid = true;
    instances[1].always_mesh = true;
    std::vector<Material> materials(2);
    materials[0].terrain = true;
    materials[0].base_color = {0.05f, 0.5f, 0.05f};
    materials[1].base_color = {0.9f, 0.03f, 0.03f};
    materials[1].roughness = 0.9f;
    std::vector<TerrainLayer> layers(1);
    layers[0].base_color = {0.05f, 0.5f, 0.05f};
    FrameInput frame = measured_frame();
    frame.settings.auto_exposure = false;
    frame.settings.bloom = false;
    frame.settings.gi = false;
    frame.settings.voxel_world = false;
    frame.settings.shadows = false;
    frame.settings.antialiasing = false;
    frame.settings.multisampling = false; // (each pixel one surface: the checks are to the pixel)
    frame.settings.tone_mapper = ToneMapper::linear;
    frame.view.position = {0.0, 6.0, 0.0};
    frame.view.orientation = quat_from_axis_angle({1.0f, 0.0f, 0.0f}, -1.5707963f);
    frame.instances = instances;
    frame.materials = materials;
    frame.terrain_layers = layers;
    frame.lighting.sun_direction = {0.0f, 1.0f, 0.0f};
    frame.lighting.sun_light = {1.0f, 1.0f, 1.0f};
    frame.lighting.sky_light = {0.1f, 0.1f, 0.1f};
    frame.lighting.ground_light = {0.05f, 0.05f, 0.05f};
    const auto draw = [&] {
        for (int i = 0; i < 3; ++i) {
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
    const auto soft = draw();
    instances[1].mesh = hard_mesh;
    const auto hard = draw();
    const usize size = usize{k_w} * k_h * 4;
    GIANT_CHECK(soft.size() == size && hard.size() == size);
    if (soft.size() == size && hard.size() == size) {
        const auto red = [](const std::vector<u8>& p, usize i) { return int{p[i]} > 2 * int{p[i + 1]} + 20; };
        const auto green = [](const std::vector<u8>& p, usize i) { return int{p[i + 1]} > int{p[i]}; };
        // The hard road: a red band across every row, green either side. Where it is (columns).
        u32 first = k_w, last = 0;
        for (u32 x = 0; x < k_w; ++x) {
            if (red(hard, (usize{k_h / 2} * k_w + x) * 4)) {
                first = std::min(first, x);
                last = std::max(last, x);
            }
        }
        GIANT_CHECK(first > 2 && last + 3 < k_w && last >= first + 16);
        if (first > 2 && last + 3 < k_w && last >= first + 16) {
            const u32 middle = (first + last) / 2;
            usize hard_edge_red = 0, soft_edge_red = 0, soft_edge_green = 0, kept = 0, own = 0, lost = 0, inner = 0;
            for (u32 y = 0; y < k_h; ++y) {
                const usize row = usize{y} * k_w;
                // (Its outermost pixel column on the soft side: the ground there, not the road.)
                hard_edge_red += red(hard, (row + last - 1) * 4) ? usize{1} : usize{0};
                soft_edge_red += red(soft, (row + last - 1) * 4) ? usize{1} : usize{0};
                soft_edge_green += green(soft, (row + last - 1) * 4) ? usize{1} : usize{0};
                // (The hard side and the half next to it: the road's own, to the pixel.)
                for (u32 x = first; x + 1 < middle; ++x) {
                    ++own;
                    kept += red(soft, (row + x) * 4) ? usize{1} : usize{0};
                }
                // (The soft half: some of it frayed away, more than a little, not all.)
                for (u32 x = middle + 1; x <= last; ++x) {
                    ++inner;
                    lost += red(soft, (row + x) * 4) ? usize{0} : usize{1};
                }
            }
            std::printf("soft edge: columns %u to %u; edge red hard %zu soft %zu (green %zu) of %u; own %zu of %zu; soft half lost %zu of %zu\n",
                        first, last, hard_edge_red, soft_edge_red, soft_edge_green, k_h, kept, own, lost, inner);
            GIANT_CHECK(hard_edge_red == k_h);
            GIANT_CHECK(soft_edge_red == 0 && soft_edge_green * 4 >= usize{k_h} * 3); // (greener than red nearly all along)
            GIANT_CHECK(kept == own);
            GIANT_CHECK(lost * 10 >= inner * 2 && lost * 10 <= inner * 8);
        }
    }
    GIANT_CHECK(!device->device_lost());
    GIANT_CHECK(device->validation_errors() == 0);
    device->destroy(target);
}

GIANT_TEST("render: d3d12 a dust puff hides what is behind it, lit; one behind the ground shows nothing") {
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
    constexpr u32 k_w = 64, k_h = 48;
    rhi::TextureDesc target_desc;
    target_desc.width = k_w;
    target_desc.height = k_h;
    target_desc.format = rhi::Format::rgba8_srgb;
    target_desc.usage = rhi::TextureUsage::render_target;
    const rhi::TextureHandle target = device->create_texture(target_desc);
    // A dark ground; the camera 2 m up looks a little down at it.
    std::vector<Instance> instances(1);
    instances[0].mesh = renderer->builtin(BuiltinMesh::plane);
    instances[0].scale = {400.0f, 1.0f, 400.0f};
    instances[0].always_mesh = true;
    std::vector<Material> materials(1);
    materials[0].base_color = {0.05f, 0.05f, 0.05f};
    materials[0].roughness = 0.9f;
    FrameInput frame = measured_frame();
    frame.settings.auto_exposure = false; // (Lighting::exposure alone, no bloom: the colours checked hold)
    frame.settings.bloom = false;
    frame.view.position = {0.0, 2.0, 0.0};
    frame.view.orientation = quat_from_axis_angle({1.0f, 0.0f, 0.0f}, degrees_to_radians(-10.0f));
    frame.instances = instances;
    frame.materials = materials;
    frame.lighting.sun_direction = normalize_or_zero(Vec3{0.2f, 0.7f, -0.6f});
    frame.lighting.sun_light = {2.6f, 2.5f, 2.3f};
    frame.lighting.sky_light = {0.15f, 0.25f, 0.45f};
    frame.lighting.ground_light = {0.08f, 0.07f, 0.06f};
    frame.settings.gi = false;
    frame.settings.voxel_world = false;
    frame.settings.shadows = false;
    frame.settings.antialiasing = false;
    const auto draw = [&] {
        for (int i = 0; i < 3; ++i) {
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
    const auto bare = draw();
    // A pale puff 6 m across about 9 m ahead, low over the ground: its middle hides the ground.
    std::vector<DustPuff> dust(1);
    const Vec3 ahead = rotate(frame.view.orientation, Vec3{0.0f, 0.0f, -1.0f});
    const double along = 2.0 / -ahead.y; // where the view's middle meets the ground
    dust[0].center = {ahead.x * along * 0.8, 2.0 + ahead.y * along * 0.8, ahead.z * along * 0.8};
    dust[0].radius = 3.0f;
    dust[0].density = 2.0f;
    dust[0].color = {0.8f, 0.75f, 0.7f};
    frame.dust = dust;
    const auto dusty = draw();
    GIANT_CHECK(renderer->last_stats().dust_puffs == 1);
    // The same puff under the ground, behind what the pixels show: nothing.
    dust[0].center = {ahead.x * along * 1.5, -20.0, ahead.z * along * 1.5};
    const auto buried = draw();
    const usize size = usize{k_w} * k_h * 4;
    GIANT_CHECK(bare.size() == size && dusty.size() == size && buried.size() == size);
    if (bare.size() == size && dusty.size() == size && buried.size() == size) {
        const auto px = [](const std::vector<u8>& p, u32 x, u32 y) {
            const usize i = (static_cast<usize>(y) * k_w + x) * 4;
            return std::array<int, 3>{p[i], p[i + 1], p[i + 2]};
        };
        const auto mid_bare = px(bare, k_w / 2, k_h / 2);
        const auto mid_dusty = px(dusty, k_w / 2, k_h / 2);
        const auto edge_bare = px(bare, 2, k_h - 2);
        const auto edge_dusty = px(dusty, 2, k_h - 2);
        std::printf("dust: middle %d %d %d -> %d %d %d, corner %d %d %d -> %d %d %d\n", mid_bare[0], mid_bare[1],
                    mid_bare[2], mid_dusty[0], mid_dusty[1], mid_dusty[2], edge_bare[0], edge_bare[1], edge_bare[2],
                    edge_dusty[0], edge_dusty[1], edge_dusty[2]);
        // Lit dust in front of the dark ground: brighter.
        GIANT_CHECK(mid_dusty[0] > mid_bare[0] + 30 && mid_dusty[1] > mid_bare[1] + 30);
        // Away from it, and with it behind the ground, the image as without.
        GIANT_CHECK(std::abs(edge_dusty[1] - edge_bare[1]) <= 2);
        usize differ = 0;
        for (usize i = 0; i < size; ++i) differ += std::abs(int{buried[i]} - int{bare[i]}) > 1 ? 1u : 0u;
        GIANT_CHECK(differ == 0);
    }
    GIANT_CHECK(!device->device_lost());
    GIANT_CHECK(device->validation_errors() == 0);
    device->destroy(target);
}

GIANT_TEST("render: d3d12 rain streaks, algae and the ground's dirt lie on a wall outdoors; under a roof, none") {
    rhi::DeviceDesc desc;
    desc.backend = rhi::Backend::d3d12;
    desc.software_adapter = true;
    desc.debug_layer = true;
    auto device = rhi::create_device(desc);
    if (device == nullptr) {
        return; // not on Windows
    }
    RendererDesc rd; // a small voxel world (the cover map is made from it)
    rd.voxel_clipmap.levels = 6;
    rd.voxel_clipmap.bricks_per_axis = 16;
    rd.voxel_bricks = 4096;
    auto renderer = Renderer::create(*device, rd);
    GIANT_CHECK(renderer != nullptr);
    if (renderer == nullptr) {
        return;
    }
    constexpr u32 k_w = 96, k_h = 96;
    rhi::TextureDesc target_desc;
    target_desc.width = k_w;
    target_desc.height = k_h;
    target_desc.format = rhi::Format::rgba8_srgb;
    target_desc.usage = rhi::TextureUsage::render_target;
    const rhi::TextureHandle target = device->create_texture(target_desc);
    // A pale wall 4 m high and 8 m long on flat ground, seen square on from the north (-z), its foot to its top.
    const DVec3 foot{-6'400.0 + 20.0, 100.0, 640.0 + 20.0};
    renderer->set_foliage_ground_grid(64.0, 64);
    for (i32 z = 9; z <= 11; ++z) {
        for (i32 x = -101; x <= -99; ++x) {
            GIANT_CHECK(renderer->set_foliage_heights(x, z, std::vector<float>(usize{64} * 64, 100.0f)));
        }
    }
    std::vector<Material> materials(2);
    materials[0].base_color = {0.3f, 0.3f, 0.3f};
    materials[1].base_color = {0.6f, 0.6f, 0.6f};
    materials[1].roughness = 0.9f;
    std::vector<Instance> instances(6);
    instances[0].mesh = renderer->builtin(BuiltinMesh::plane);
    instances[0].position = foot;
    instances[0].scale = {40.0f, 1.0f, 40.0f};
    instances[1].mesh = renderer->builtin(BuiltinMesh::cube);
    instances[1].scale = {8.0f, 4.0f, 1.0f};
    instances[1].material = 1;
    instances[2].mesh = renderer->builtin(BuiltinMesh::cube);
    // (A room's other three walls, 0.2 m thick: far off but where asked for.)
    for (usize k = 3; k < 6; ++k) {
        instances[k].mesh = renderer->builtin(BuiltinMesh::cube);
        instances[k].scale = k == 5 ? Vec3{8.4f, 4.0f, 0.2f} : Vec3{0.2f, 4.0f, 6.0f};
    }
    FrameInput frame;
    frame.settings.auto_exposure = false;
    frame.settings.bloom = false;
    frame.settings.antialiasing = false;
    frame.settings.gi = false;
    frame.settings.shadows = false; // (the roof's shade is not what this checks)
    frame.settings.contact_shadows = false;
    frame.settings.ambient_occlusion = false;
    frame.settings.multisampling = false;
    frame.settings.tone_mapper = ToneMapper::linear;
    frame.settings.physical_sky = false;
    frame.settings.voxel_ms_per_frame = 1000.0f;
    frame.sky.on = true;
    frame.view.position = foot + DVec3{0.0, 2.0, -4.5};
    frame.view.orientation = quat_from_axis_angle({0.0f, 1.0f, 0.0f}, k_pi);
    frame.view.vertical_fov_degrees = 50.0f;
    frame.lighting.sun_direction = normalize_or_zero(Vec3{0.0f, 1.0f, -1.0f});
    frame.lighting.sun_light = {2.5f, 2.5f, 2.5f};
    frame.lighting.sky_light = {0.2f, 0.2f, 0.2f};
    frame.lighting.ground_light = {0.2f, 0.2f, 0.2f};
    struct Given {
        float streaks = 0.0f, algae = 0.0f, ground = 0.0f;
        bool roof = false;
        bool room = false; // closed in: walls all round, a slab over it no wider than they stand
        float tall = 4.0f; // the wall
        Blotches blotches = Blotches::world;
        float seam = 0.0f;
    };
    const auto draw = [&](const Given& g) {
        materials[1].grime_streaks = g.streaks;
        materials[1].grime_algae = g.algae;
        materials[1].grime_ground = g.ground;
        materials[1].grime_seam = g.seam;
        instances[1].blotches = g.blotches;
        instances[1].position = foot + DVec3{0.0, g.tall * 0.5, 0.0};
        instances[1].scale.y = g.tall;
        instances[2].position = foot + (g.room ? DVec3{0.0, 4.15, -3.1} : DVec3{0.0, 4.5, g.roof ? 0.0 : 60.0});
        instances[2].scale = g.room ? Vec3{8.4f, 0.3f, 7.2f} : Vec3{14.0f, 0.6f, 14.0f};
        const double away = g.room ? 0.0 : 60.0;
        instances[3].position = foot + DVec3{-4.1, 2.0, -3.5 + away};
        instances[4].position = foot + DVec3{4.1, 2.0, -3.5 + away};
        instances[5].position = foot + DVec3{0.0, 2.0, -6.6 + away};
        frame.materials = materials;
        frame.instances = instances;
        for (int i = 0; i < 16; ++i) {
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
    // Between two heights up the wall: pixels darker than the bare wall's, and greener than they are red, in hundredths.
    struct Seen {
        int darker = -1, green = -1;
        double by = 0.0; // how much darker, the mean
    };
    const auto look = [&](const std::vector<u8>& p, const std::vector<u8>& bare, double low, double high) {
        Seen o;
        if (p.size() != usize{k_w} * k_h * 4 || bare.size() != p.size()) return o;
        const double across = std::tan(degrees_to_radians(frame.view.vertical_fov_degrees) * 0.5) * 4.0; // (its face 4 m off)
        int seen = 0, darker = 0, green = 0, by = 0;
        for (u32 y = 0; y < k_h; ++y) {
            const double up = 2.0 + (0.5 - (y + 0.5) / k_h) * 2.0 * across;
            if (up < low || up > high) continue;
            for (u32 x = 0; x < k_w; ++x) {
                const usize i = (usize{y} * k_w + x) * 4;
                ++seen;
                darker += int{p[i]} + 6 < int{bare[i]} ? 1 : 0;
                by += int{bare[i]} - int{p[i]};
                green += int{p[i + 1]} > int{p[i]} + 1 ? 1 : 0; // (the bare wall is grey)
            }
        }
        if (seen > 0) o = {darker * 100 / seen, green * 100 / seen, double(by) / seen};
        return o;
    };
    const auto bare = draw({});
    const auto streaks = draw({.streaks = 1.0f});
    const RenderStats st = renderer->last_stats();
    const auto algae = draw({.algae = 1.0f});
    const auto dirt = draw({.ground = 1.0f});
    const auto rides = draw({.streaks = 1.0f, .algae = 1.0f, .ground = 1.0f, .blotches = Blotches::own});
    const auto bare_under = draw({.roof = true});
    const auto under = draw({.streaks = 1.0f, .algae = 1.0f, .ground = 1.0f, .roof = true});
    const auto some = draw({.streaks = 0.4f}), tower = draw({.streaks = 0.4f, .tall = 16.0f}), tower_bare = draw({.tall = 16.0f});
    const Seen high = look(streaks, bare, 2.4, 3.6), below = look(streaks, bare, 0.4, 1.6);
    const double under_top = look(some, bare, 2.4, 3.6).by, far_under = look(tower, tower_bare, 2.4, 3.6).by;
    const Seen damp = look(algae, bare, 0.1, 0.5), dry = look(algae, bare, 0.8, 3.6);
    const Seen splashed = look(dirt, bare, 0.1, 0.3), roofed = look(under, bare_under, 0.1, 3.6), moving = look(rides, bare, 0.1, 3.6);
    std::printf("on a wall outdoors: streaks darken %d high up, %d low down (by %.1f under the top, %.1f with the top 12 m higher); algae greens %d of its foot, %d over it; dirt darkens %d; "
                "under a roof darker %d green %d; what moves %d\n",
                high.darker, below.darker, under_top, far_under, damp.green, dry.green, splashed.darker, roofed.darker, roofed.green, moving.darker);
    GIANT_CHECK(st.weather_cover && st.voxel_pending == 0); // (made in dry weather too: grime asks for it)
    // Runs with wall between them; the same place far under a higher top has less.
    GIANT_CHECK(high.darker >= 5 && high.darker <= 80 && below.darker >= 1);
    GIANT_CHECK(far_under > 0.0 && under_top > far_under * 1.2);
    GIANT_CHECK(damp.green >= 5 && dry.green == 0 && dry.darker == 0);
    GIANT_CHECK(splashed.darker >= 80);
    GIANT_CHECK(roofed.darker == 0 && roofed.green == 0 && moving.darker == 0);
    // A closed room's inside wall, seen from within: as clean, down to its foot.
    const auto bare_room = draw({.room = true});
    const Seen inside = look(draw({.streaks = 1.0f, .algae = 1.0f, .ground = 1.0f, .room = true}), bare_room, 0.0, 3.6);
    std::printf("in a closed room: darker %d green %d\n", inside.darker, inside.green);
    GIANT_CHECK(inside.darker == 0 && inside.green == 0);
    // Abandoned, the same wall under the same roof is dirty all over, and its floor dusty: outdoors rain keeps that off.
    materials[1].grime_abandoned = 1.0f;
    const Seen empty = look(draw({.ground = 0.5f, .roof = true}), bare_under, 0.1, 3.6);
    materials[1].grime_abandoned = 0.0f;
    const Quat level = frame.view.orientation;
    frame.view.orientation = quat_from_axis_angle({1.0f, 0.0f, 0.0f}, -k_pi * 0.5f);
    const auto floor = [&](float abandoned, bool roof) { // (the mean of the ground plate's red, seen from over it)
        materials[0].grime_abandoned = abandoned;
        const auto p = draw({.roof = roof});
        materials[0].grime_abandoned = 0.0f;
        double sum = 0.0;
        for (usize i = 0; i + 3 < p.size(); i += 4) sum += p[i];
        return p.empty() ? 0.0 : sum / (static_cast<double>(p.size()) / 4.0);
    };
    materials[0].base_color = {0.02f, 0.02f, 0.02f};
    const double swept = floor(0.0f, true), dusty = floor(1.0f, true), rained = floor(1.0f, false), open_floor = floor(0.0f, false);
    materials[0].base_color = {0.3f, 0.3f, 0.3f};
    frame.view.orientation = level;
    std::printf("abandoned: its wall under a roof darker %d; a dark floor %.1f, dusty %.1f; in the open %.1f, %.1f\n", empty.darker, swept,
                dusty, open_floor, rained);
    GIANT_CHECK(empty.darker >= 60);
    GIANT_CHECK(dusty > swept + 20.0 && rained < open_floor + 5.0);
    // With no map to tell a roof by: the ground's dirt as ever, nothing of what rain brings.
    frame.settings.weather_cover = false;
    const auto blind = draw({.streaks = 1.0f, .algae = 1.0f});
    const auto blind_dirt = draw({.ground = 1.0f});
    GIANT_CHECK(look(blind, bare, 0.1, 3.6).darker == 0 && look(blind_dirt, bare, 0.1, 0.3).darker >= 80);
    frame.settings.weather_cover = true;
    // With no sky (a scene with no weather) the map is made for them all the same.
    {
        frame.sky.on = false;
        const auto plain = draw({}), worn = draw({.streaks = 1.0f, .algae = 1.0f});
        const RenderStats alone = renderer->last_stats();
        const auto plain_under = draw({.roof = true});
        const auto worn_under = draw({.streaks = 1.0f, .algae = 1.0f, .ground = 1.0f, .roof = true});
        const Seen up_high = look(worn, plain, 2.4, 3.6), at_foot = look(worn, plain, 0.1, 0.5), indoors = look(worn_under, plain_under, 0.1, 3.6);
        std::printf("the same with no sky: streaks darken %d, algae greens %d; under a roof darker %d green %d\n", up_high.darker, at_foot.green,
                    indoors.darker, indoors.green);
        GIANT_CHECK(alone.weather_cover && !alone.sky);
        GIANT_CHECK(up_high.darker >= 5 && at_foot.green >= 5 && indoors.darker == 0 && indoors.green == 0);
        // (The ground's soil alone, no other grime in the scene: none under a roof either.)
        frame.plain_ground.emplace().base_color = {0.05f, 0.05f, 0.05f};
        const Seen soil = look(draw({.seam = 0.5f}), plain, 0.0, 0.2), soil_under = look(draw({.roof = true, .seam = 0.5f}), plain_under, 0.0, 0.5);
        std::printf("soil alone: outdoors darker %d, under a roof %d\n", soil.darker, soil_under.darker);
        GIANT_CHECK(soil.darker >= 20 && soil_under.darker == 0);
        frame.plain_ground.reset();
        frame.sky.on = true;
    }
    frame.settings.grime = false;
    GIANT_CHECK(look(draw({.streaks = 1.0f, .algae = 1.0f, .ground = 1.0f}), bare, 0.1, 3.6).darker == 0);
    // The map is made in dry weather only where it is asked: not for the ground's dirt where no ground is given.
    frame.settings.grime = true;
    for (i32 z = 9; z <= 11; ++z) {
        for (i32 x = -101; x <= -99; ++x) GIANT_CHECK(renderer->set_foliage_heights(x, z, {}));
    }
    draw({.algae = 1.0f, .ground = 1.0f});
    GIANT_CHECK(!renderer->last_stats().weather_cover);
    draw({.streaks = 1.0f});
    GIANT_CHECK(renderer->last_stats().weather_cover);
    device->destroy(target);
}

GIANT_TEST("render: d3d12 snow and wet ground under the weather, kept off where a roof shelters it, not round a box") {
    rhi::DeviceDesc desc;
    desc.backend = rhi::Backend::d3d12;
    desc.software_adapter = true;
    desc.debug_layer = true;
    auto device = rhi::create_device(desc);
    if (device == nullptr) {
        return; // not on Windows
    }
    RendererDesc rd; // a small voxel world (the cover map is made from it)
    rd.voxel_clipmap.levels = 6;
    rd.voxel_clipmap.bricks_per_axis = 16;
    rd.voxel_bricks = 4096;
    auto renderer = Renderer::create(*device, rd);
    GIANT_CHECK(renderer != nullptr);
    if (renderer == nullptr) {
        return;
    }
    constexpr u32 k_w = 64, k_h = 48;
    rhi::TextureDesc target_desc;
    target_desc.width = k_w;
    target_desc.height = k_h;
    target_desc.format = rhi::Format::rgba8_srgb;
    target_desc.usage = rhi::TextureUsage::render_target;
    const rhi::TextureHandle target = device->create_texture(target_desc);
    // Grey ground; a roof 3 m up over the camera (or moved far off); the
    // camera 1.5 m up looking straight down at the ground.
    const DVec3 origin{12'000.0, 40.0, -9'000.0};
    std::vector<Instance> instances(2);
    instances[0].mesh = renderer->builtin(BuiltinMesh::plane);
    instances[0].position = origin;
    instances[0].scale = {16.0f, 1.0f, 16.0f};
    instances[1].mesh = renderer->builtin(BuiltinMesh::cube);
    instances[1].scale = {8.0f, 0.3f, 8.0f};
    std::vector<Material> materials(1);
    materials[0].base_color = {0.35f, 0.35f, 0.35f};
    materials[0].roughness = 0.9f;
    FrameInput frame = measured_frame();
    frame.settings.auto_exposure = false; // (Lighting::exposure alone, no bloom: the colours checked hold)
    frame.settings.bloom = false;
    frame.view.position = origin + DVec3{0.0, 1.5, 0.0};
    frame.view.orientation = quat_from_axis_angle({1.0f, 0.0f, 0.0f}, -k_pi * 0.5f);
    frame.view.vertical_fov_degrees = 50.0f;
    frame.instances = instances;
    frame.materials = materials;
    frame.lighting.sun_direction = normalize_or_zero(Vec3{0.3f, 0.9f, 0.2f});
    frame.lighting.sun_light = {2.5f, 2.5f, 2.5f};
    frame.lighting.sky_light = {0.4f, 0.4f, 0.45f};
    frame.lighting.ground_light = {0.2f, 0.2f, 0.2f};
    frame.sky.on = true;
    frame.settings.physical_sky = false; // (the flat ambient these levels were set for)
    frame.settings.antialiasing = false;
    frame.settings.gi = false;
    frame.settings.shadows = false; // the roof's shade is not what this checks
    frame.settings.voxel_ms_per_frame = 1000.0f;
    const auto draw = [&](bool roof) {
        instances[1].position = origin + (roof ? DVec3{0.0, 3.0, 0.0} : DVec3{60.0, 3.0, 0.0});
        instances[1].scale = {8.0f, 0.3f, 8.0f};
        for (int i = 0; i < 16; ++i) {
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
    const auto dry = draw(false);
    frame.sky.wetness = 1.0f;
    const auto wet = draw(false);
    frame.sky.wetness = 0.0f;
    frame.sky.snow_cover = 1.0f;
    frame.sky.snow = 0.5f;
    const auto snowy = draw(false);
    const RenderStats st = renderer->last_stats();
    GIANT_CHECK(st.sky && st.wet_surfaces && st.weather_cover && st.falling && st.voxel_pending == 0 && st.open_pass);
    const auto sheltered = draw(true);
    // A 0.6 m box standing on the ground over a cover texel's centre (0.5, 0.5: the map's grid
    // is a metre's), its sides 0.15 m and more from the spots looked at: rain and snow fall
    // round it (the texel left a bare band round every box; the owner saw pale squares round
    // them after the weather). No ambient occlusion: the box's foot is near.
    frame.settings.ambient_occlusion = false;
    const auto beside_box = [&] {
        instances[1].position = origin + DVec3{0.6, 0.3, 0.6};
        instances[1].scale = {0.6f, 0.6f, 0.6f};
        for (int i = 0; i < 16; ++i) {
            rhi::CommandList* cmd = device->begin_frame(nullptr);
            GIANT_CHECK(cmd != nullptr);
            if (cmd != nullptr) {
                renderer->render(*cmd, target, frame);
                device->end_frame();
            }
        }
        device->wait_idle();
        return device->read_texture(target);
    }();
    // The same with crates stacked 2 m high, over the corner four of the map's texels share (all four
    // shut by it), its sides 0.2 m and more from the spots looked at: taller than what the map takes
    // for a thing outright (k_cover_low), the stack counted as a roof over its texels, and the ground
    // stayed bare in a rim round it to the texels' edge.
    const auto beside_stack = [&] {
        instances[1].position = origin + DVec3{1.0, 1.0, 1.0};
        instances[1].scale = {1.2f, 2.0f, 1.2f};
        for (int i = 0; i < 16; ++i) {
            rhi::CommandList* cmd = device->begin_frame(nullptr);
            GIANT_CHECK(cmd != nullptr);
            if (cmd != nullptr) {
                renderer->render(*cmd, target, frame);
                device->end_frame();
            }
        }
        device->wait_idle();
        return device->read_texture(target);
    }();
    // But a table 0.9 m high under the roof (its top is what the camera sees) is as bare as the floor:
    // low under a ceiling is not open (nothing round it is).
    const auto table_inside = [&] {
        instances[1].position = origin + DVec3{0.0, 3.0, 0.0};
        instances[1].scale = {8.0f, 0.3f, 8.0f};
        instances.push_back(instances[1]);
        instances[2].position = origin + DVec3{0.0, 0.45, 0.0};
        instances[2].scale = {1.6f, 0.9f, 1.6f};
        frame.instances = instances;
        for (int i = 0; i < 16; ++i) {
            rhi::CommandList* cmd = device->begin_frame(nullptr);
            GIANT_CHECK(cmd != nullptr);
            if (cmd != nullptr) {
                renderer->render(*cmd, target, frame);
                device->end_frame();
            }
        }
        device->wait_idle();
        auto read = device->read_texture(target);
        instances.pop_back();
        frame.instances = instances;
        return read;
    }();
    // A roof's edge on the ground under it, looked down on from below its height (the roof 3 m up, its
    // edge 0.3 m to the camera's side, in view): the snow ends in a ragged line a little way in, not along the
    // map's metre squares. Nothing falling (a flake is no edge).
    frame.sky.snow = 0.0f;
    const auto edge = [&] {
        instances[1].position = origin + DVec3{4.3, 3.0, 0.0}; // (its edge 0.3 m to the side: off the map's grid)
        instances[1].scale = {8.0f, 0.3f, 8.0f};
        for (int i = 0; i < 16; ++i) {
            rhi::CommandList* cmd = device->begin_frame(nullptr);
            GIANT_CHECK(cmd != nullptr);
            if (cmd != nullptr) {
                renderer->render(*cmd, target, frame);
                device->end_frame();
            }
        }
        device->wait_idle();
        return device->read_texture(target);
    }();
    // The same roof turned an eighth round, its edge running slantwise through the view.
    const auto slant = [&] {
        const double away = 4.13 / std::sqrt(2.0); // (its edge near the camera, off the map's texel centres)
        instances[1].position = origin + DVec3{away, 3.0, away};
        instances[1].rotation = quat_from_axis_angle({0.0f, 1.0f, 0.0f}, k_pi * 0.25f);
        for (int i = 0; i < 16; ++i) {
            rhi::CommandList* cmd = device->begin_frame(nullptr);
            GIANT_CHECK(cmd != nullptr);
            if (cmd != nullptr) {
                renderer->render(*cmd, target, frame);
                device->end_frame();
            }
        }
        device->wait_idle();
        instances[1].rotation = Quat{};
        return device->read_texture(target);
    }();
    // From 4 m up over four places with nothing falling: at a middling cover the snow lies whole in the
    // hollows and leaves the rest bare; it is no see-through white over all of it.
    frame.sky.snow = 0.0f;
    constexpr std::array<float, 5> k_covers{0.0f, 0.2f, 0.4f, 0.6f, 1.0f};
    std::array<double, 5> share{};
    double whole = 0.0, bare = 0.0; // at 0.4: how much of the ground is all white, and not white at all
    for (const DVec3& place : {DVec3{-5.0, 4.0, -5.0}, DVec3{5.0, 4.0, -5.0}, DVec3{-5.0, 4.0, 5.0}, DVec3{5.0, 4.0, 5.0}}) {
        frame.view.position = origin + place;
        std::array<std::vector<u8>, 5> lying;
        for (usize i = 0; i < k_covers.size(); ++i) {
            frame.sky.snow_cover = k_covers[i];
            lying[i] = draw(false);
            GIANT_CHECK(lying[i].size() == usize{k_w} * k_h * 4);
            if (lying[i].size() != usize{k_w} * k_h * 4) return;
        }
        for (usize k = 0; k < lying[0].size(); k += 4) {
            const double dark = lying[0][k + 1], white = lying[4][k + 1];
            for (usize i = 0; i < lying.size(); ++i) {
                const double at = (lying[i][k + 1] - dark) / std::max(white - dark, 1.0);
                share[i] += at / (4.0 * k_w * k_h);
                if (i == 2 && at > 0.9) whole += 1.0 / (4.0 * k_w * k_h);
                if (i == 2 && at < 0.35) bare += 1.0 / (4.0 * k_w * k_h);
            }
        }
    }
    std::printf("snow lying: %.2f %.2f %.2f of the ground white at 0.2, 0.4, 0.6; at 0.4 %.2f all white, %.2f bare\n", share[1], share[2],
                share[3], whole, bare);
    GIANT_CHECK(share[1] < share[2] && share[2] < share[3] && share[1] < 0.5 && share[3] > 0.6);
    GIANT_CHECK(whole > 0.05 && bare > 0.05); // (see-through snow: neither)
    const usize size = usize{k_w} * k_h * 4;
    // The roof from 40 m off, past the near square of the map (28 m): the ground under it is bare by the wide
    // square's guide, white without the roof, and bare still in the one frame after a step aside, when one
    // of the two squares is held from before it.
    {
        const View was = frame.view;
        frame.view.position = origin + DVec3{0.0, 2.6, 40.0};
        frame.view.orientation = quat_from_axis_angle({1.0f, 0.0f, 0.0f}, -std::atan(2.6f / 40.0f));
        frame.view.vertical_fov_degrees = 3.0f;
        frame.sky.snow_cover = 1.0f;
        instances[0].scale = {160.0f, 1.0f, 160.0f};
        const auto middle = [&](const std::vector<u8>& p) {
            int sum = 0;
            if (p.size() != size) return -1;
            for (u32 y = k_h / 2 - 2; y < k_h / 2 + 2; ++y) {
                for (u32 x = k_w / 2 - 6; x < k_w / 2 + 6; ++x) sum += p[(static_cast<usize>(y) * k_w + x) * 4 + 1];
            }
            return sum / 48;
        };
        const int far_open = middle(draw(false));
        const int far_shut = middle(draw(true));
        frame.view.position.x += 0.6;
        rhi::CommandList* cmd = device->begin_frame(nullptr);
        GIANT_CHECK(cmd != nullptr);
        if (cmd != nullptr) {
            renderer->render(*cmd, target, frame);
            device->end_frame();
        }
        device->wait_idle();
        const int far_stepped = middle(device->read_texture(target));
        std::printf("snow 40 m off: open %d, under the roof %d, a step aside %d\n", far_open, far_shut, far_stepped);
        GIANT_CHECK(far_open > far_shut + 40 && far_shut >= 0);
        GIANT_CHECK(std::abs(far_stepped - far_shut) < 15);
        instances[0].scale = {16.0f, 1.0f, 16.0f};
        frame.view = was;
    }
    GIANT_CHECK(dry.size() == size && wet.size() == size && snowy.size() == size && sheltered.size() == size);
    if (dry.size() == size && wet.size() == size && snowy.size() == size && sheltered.size() == size) {
        // The ground a little off centre (no flake on it: falling snow is
        // sparse; three pixels averaged).
        const auto px = [](const std::vector<u8>& p) {
            int sum = 0;
            for (const u32 x : {k_w / 2 - 6, k_w / 2, k_w / 2 + 6}) {
                const usize i = (static_cast<usize>(k_h / 2 + 5) * k_w + x) * 4;
                sum += p[i] + p[i + 1] + p[i + 2];
            }
            return sum / 9;
        };
        std::printf("weather ground: dry %d, wet %d, snow %d, snow under a roof %d, snow beside a box %d\n", px(dry),
                    px(wet), px(snowy), px(sheltered), beside_box.size() == size ? px(beside_box) : -1);
        GIANT_CHECK(px(wet) < px(dry) - 8);       // wet ground is darker
        GIANT_CHECK(px(snowy) > px(dry) + 40);    // snow is bright
        GIANT_CHECK(px(sheltered) < px(snowy) - 40); // none under the roof
        GIANT_CHECK(beside_box.size() == size && px(beside_box) > px(snowy) - 30); // but all round a box
        std::printf("snow beside a stack 2 m high: %d; on a table under the roof: %d\n", beside_stack.size() == size ? px(beside_stack) : -1,
                    table_inside.size() == size ? px(table_inside) : -1);
        GIANT_CHECK(beside_stack.size() == size && px(beside_stack) > px(snowy) - 30); // and round a stack of them
        GIANT_CHECK(table_inside.size() == size && px(table_inside) < px(snowy) - 40);  // none on a table indoors
        // The roof's edge: in each row the first pixel from the open side that is nearer the bare
        // ground's level than the snow's. It is in view, and not in one column all the way down
        // (a texel's edge was), nor do the rows all differ wildly (no speckle: it is one line).
        if (edge.size() == size) {
            const int open_level = px(snowy), shut_level = px(sheltered);
            const int middle = (open_level + shut_level) / 2;
            std::array<int, k_h> ends{};
            int found = 0, low = static_cast<int>(k_w), high = -1, jumps = 0;
            for (u32 y = 0; y < k_h; ++y) {
                const auto at = [&](u32 x) {
                    const usize i = (static_cast<usize>(y) * k_w + x) * 4;
                    return (edge[i] + edge[i + 1] + edge[i + 2]) / 3;
                };
                // (Which side is open is the view's business: from the brighter end.)
                const bool from_left = at(0) > at(k_w - 1);
                int end = -1;
                for (u32 k = 0; k < k_w; ++k) {
                    const u32 x = from_left ? k : k_w - 1 - k;
                    if (at(x) < middle) {
                        end = static_cast<int>(x);
                        break;
                    }
                }
                ends[y] = end;
                if (end > 0 && end < static_cast<int>(k_w) - 1) {
                    ++found;
                    low = std::min(low, end);
                    high = std::max(high, end);
                    if (y > 0 && ends[y - 1] >= 0 && std::abs(end - ends[y - 1]) > 8) ++jumps;
                }
            }
            std::printf("a roof's edge in the snow: found in %d of %u rows, between columns %d and %d, %d jumps over 8 pixels\n", found, k_h,
                        low, high, jumps);
            GIANT_CHECK(found > static_cast<int>(k_h) * 3 / 4); // an edge, in view
            // (A column or two: the view is 1.4 m of an edge that wanders a hand or two. A texel's edge: none.)
            GIANT_CHECK(high - low >= 1);                       // ragged, not ruled
            GIANT_CHECK(jumps <= static_cast<int>(k_h) / 6);     // one line, not speckle
        } else {
            GIANT_CHECK(edge.size() == size);
        }
        // The turned roof's: a slanting line, straight but for its rag (the map's metre squares made
        // steps of it). Each row's last snowy pixel from the snowy side, against the line through them.
        GIANT_CHECK(slant.size() == size);
        if (slant.size() == size) {
            const int middle = (px(snowy) + px(sheltered)) / 2;
            const auto at = [&](u32 x, u32 y) {
                const usize i = (static_cast<usize>(y) * k_w + x) * 4;
                return (slant[i] + slant[i + 1] + slant[i + 2]) / 3;
            };
            double n = 0.0, sy = 0.0, sx = 0.0, syy = 0.0, sxy = 0.0;
            std::vector<std::pair<double, double>> places;
            for (u32 y = 0; y < k_h; ++y) {
                const bool first = at(0, y) >= middle;
                u32 x = 1;
                while (x < k_w && (at(x, y) >= middle) == first) ++x;
                if (x >= k_w) continue; // (no edge in this row)
                places.emplace_back(y, x);
                n += 1.0, sy += y, sx += x, syy += double(y) * y, sxy += double(y) * x;
            }
            const double slope = n > 2.0 ? (n * sxy - sy * sx) / std::max(n * syy - sy * sy, 1e-6) : 0.0;
            double furthest = 0.0;
            for (const auto& [y, x] : places) furthest = std::max(furthest, std::abs(x - (sx / n + slope * (y - sy / n))));
            std::printf("a turned roof's edge in the snow: in %.0f rows, %.2f columns a row, at most %.1f from a line\n", n, slope, furthest);
            GIANT_CHECK(n > k_h / 2);
            GIANT_CHECK(std::abs(slope) > 0.7 && std::abs(slope) < 1.4); // (45 degrees)
            GIANT_CHECK(furthest < 9.0);                                 // 0.27 m, its rag's deepest: 0.03 m a pixel (metre steps: over 0.45 m)
        }
    }
    GIANT_CHECK(!device->device_lost());
    GIANT_CHECK(device->validation_errors() == 0);
    device->destroy(target);
}

GIANT_TEST("render: exposure, bloom and tone mapping after shading; auto exposure waits for a measurement (null device)") {
    NullScene s;
    GIANT_CHECK(s.renderer != nullptr);
    if (s.renderer == nullptr) return;
    std::vector<Instance> instances(1);
    instances[0].mesh = s.renderer->builtin(BuiltinMesh::cube);
    instances[0].position = {0.0, 0.0, -5.0};
    FrameInput frame = measured_frame();
    frame.instances = instances;
    frame.lighting.exposure = 2.0f;
    RenderStats st = s.draw(frame);
    // On by default; the null device reads nothing back, so Lighting::exposure alone.
    GIANT_CHECK(st.auto_exposure && st.bloom && !st.exposure_measured && st.exposure == 2.0f);
    for (int i = 0; i < 4; ++i) {
        st = s.draw(frame);
    }
    GIANT_CHECK(st.auto_exposure && !st.exposure_measured && st.exposure == 2.0f);
    // Off: the manual exposure; no bloom with it off or at no strength.
    frame.settings.auto_exposure = false;
    frame.settings.bloom = false;
    st = s.draw(frame);
    GIANT_CHECK(!st.auto_exposure && !st.bloom && st.exposure == 2.0f);
    frame.settings.bloom = true;
    frame.settings.bloom_strength = 0.0f;
    GIANT_CHECK(!s.draw(frame).bloom);
    frame.settings.bloom_strength = NAN;
    GIANT_CHECK(!s.draw(frame).bloom);
    // Local exposure: off by default; on with something to do; nothing with both amounts 0 or nonsense.
    GIANT_CHECK(!s.draw(frame).local_exposure);
    frame.settings.local_exposure = true;
    GIANT_CHECK(s.draw(frame).local_exposure);
    frame.settings.local_exposure_highlights = 0.0f;
    frame.settings.local_exposure_shadows = NAN;
    GIANT_CHECK(!s.draw(frame).local_exposure);
    frame.settings.local_exposure_shadows = 0.1f;
    GIANT_CHECK(s.draw(frame).local_exposure);
    {
        RenderSettings l;
        l.local_exposure = true;
        l.local_exposure_highlights = 7.0f;
        l.local_exposure_shadows = -INFINITY;
        const LocalExposure kept = local_exposure(l);
        GIANT_CHECK(kept.on && kept.highlights == 1.0f && kept.shadows == 0.0f);
        l.debug_view = DebugView::clusters;
        GIANT_CHECK(!local_exposure(l).on);
    }
    // Nonsense kept sane.
    frame.settings.bloom_strength = 0.04f;
    frame.settings.auto_exposure = true;
    frame.settings.exposure_compensation = NAN;
    frame.settings.exposure_min = NAN;
    frame.settings.exposure_speed_up = -INFINITY;
    frame.delta_seconds = NAN;
    frame.lighting.exposure = NAN;
    st = s.draw(frame);
    GIANT_CHECK(st.auto_exposure && st.bloom && st.exposure == 1.0f);
    // Views of the geometry: shown as they are, nothing measured or bloomed.
    frame.settings.debug_view = DebugView::clusters;
    st = s.draw(frame);
    GIANT_CHECK(!st.auto_exposure && !st.bloom && !st.local_exposure && st.post_draws == 1);
    frame.settings.debug_view = DebugView::voxels;
    st = s.draw(frame);
    GIANT_CHECK(!st.auto_exposure && !st.bloom && st.post_draws == 0);
    // A new size: bloom's levels are made again with the frame's targets.
    frame.settings.debug_view = DebugView::lit;
    rhi::TextureDesc t;
    t.width = 7;
    t.height = 3;
    t.format = rhi::Format::rgba8_srgb;
    t.usage = rhi::TextureUsage::render_target;
    s.device->destroy(s.target);
    s.target = s.device->create_texture(t);
    st = s.draw(frame);
    GIANT_CHECK(st.bloom);
    GIANT_CHECK(s.device->validation_errors() == 0);
}

namespace {
// A d3d12 renderer drawing into a small target on the software adapter
// (nullptr off Windows).
struct WarpScene {
    std::unique_ptr<rhi::Device> device;
    std::unique_ptr<Renderer> renderer;
    rhi::TextureHandle target;
    static constexpr u32 k_w = 64, k_h = 48;
    bool make() {
        rhi::DeviceDesc desc;
        desc.backend = rhi::Backend::d3d12;
        desc.software_adapter = true;
        desc.debug_layer = true;
        device = rhi::create_device(desc);
        if (device == nullptr) {
            return false;
        }
        renderer = Renderer::create(*device);
        GIANT_CHECK(renderer != nullptr);
        if (renderer == nullptr) {
            return false;
        }
        rhi::TextureDesc t;
        t.width = k_w;
        t.height = k_h;
        t.format = rhi::Format::rgba8_srgb;
        t.usage = rhi::TextureUsage::render_target;
        target = device->create_texture(t);
        return true;
    }
    // `frames` frames, each waited for (so measurements come back), then the image.
    std::vector<u8> draw(const FrameInput& frame, int frames) {
        for (int i = 0; i < frames; ++i) {
            rhi::CommandList* cmd = device->begin_frame(nullptr);
            GIANT_CHECK(cmd != nullptr);
            if (cmd != nullptr) {
                renderer->render(*cmd, target, frame);
                device->end_frame();
            }
            device->wait_idle();
        }
        return device->read_texture(target);
    }
    static std::array<int, 3> px(const std::vector<u8>& p, u32 x, u32 y) {
        const usize i = (static_cast<usize>(y) * k_w + x) * 4;
        if (p.size() < i + 4) {
            return {0, 0, 0};
        }
        return {p[i], p[i + 1], p[i + 2]};
    }
};
} // namespace

GIANT_TEST("render: d3d12 auto exposure brings a dim and a bright scene to the same brightness, eased") {
    WarpScene w;
    if (!w.make()) {
        return; // not on Windows
    }
    // A grey ground filling the view from 10 m up, lit by the sun alone.
    std::vector<Instance> instances(1);
    instances[0].mesh = w.renderer->builtin(BuiltinMesh::plane);
    instances[0].scale = {200.0f, 1.0f, 200.0f};
    instances[0].always_mesh = true;
    std::vector<Material> materials(1);
    materials[0].base_color = {0.5f, 0.5f, 0.5f};
    materials[0].roughness = 0.9f;
    FrameInput frame = measured_frame();
    frame.view.position = {0.0, 10.0, 0.0};
    frame.view.orientation = quat_from_axis_angle({1.0f, 0.0f, 0.0f}, -k_pi * 0.5f);
    frame.instances = instances;
    frame.materials = materials;
    frame.lighting.sun_direction = {0.0f, 1.0f, 0.0f};
    frame.lighting.sky_light = {0.0f, 0.0f, 0.0f};
    frame.lighting.ground_light = {0.0f, 0.0f, 0.0f};
    frame.settings.gi = false;
    frame.settings.voxel_world = false;
    frame.settings.shadows = false;
    frame.settings.antialiasing = false;
    frame.settings.bloom = false;
    frame.settings.exposure_speed_up = 100.0f; // (eased at once: a second a frame)
    frame.settings.exposure_speed_down = 100.0f;
    const float usual_max = frame.settings.exposure_max;
    frame.settings.exposure_max = 16.0f; // (the measuring itself: no limit in the way)
    frame.delta_seconds = 1.0f;
    const auto grey = [&](float sun, bool auto_exposure) {
        frame.lighting.sun_light = {sun, sun, sun};
        frame.settings.auto_exposure = auto_exposure;
        return WarpScene::px(w.draw(frame, 5), WarpScene::k_w / 2, WarpScene::k_h / 2)[1];
    };
    const int dim_fixed = grey(0.05f, false);
    const int bright_fixed = grey(5.0f, false);
    const int dim = grey(0.05f, true);
    const RenderStats dim_stats = w.renderer->last_stats();
    const int bright = grey(5.0f, true);
    const RenderStats bright_stats = w.renderer->last_stats();
    std::printf("auto exposure: fixed %d / %d, auto %d / %d (scene %.2f / %.2f stops, exposure %.3f / %.3f)\n",
                dim_fixed, bright_fixed, dim, bright, dim_stats.scene_stops, bright_stats.scene_stops,
                dim_stats.exposure, bright_stats.exposure);
    GIANT_CHECK(bright_fixed - dim_fixed > 100);
    GIANT_CHECK(dim_stats.exposure_measured && bright_stats.exposure_measured);
    // A hundred times the light: about 6.6 stops brighter measured, as much less exposure.
    GIANT_CHECK(std::abs((bright_stats.scene_stops - dim_stats.scene_stops) - std::log2(100.0f)) < 0.75f);
    GIANT_CHECK(std::abs(std::log2(dim_stats.exposure / bright_stats.exposure) - std::log2(100.0f)) < 0.75f);
    GIANT_CHECK(std::abs(bright - dim) <= 20); // (the histogram's bins are 0.38 stops wide)
    // As the limit comes, a dark place is brightened no further than it: the dim scene stays dim.
    frame.settings.exposure_max = usual_max;
    const int dim_limited = grey(0.05f, true);
    const float limited = w.renderer->last_stats().exposure;
    std::printf("auto exposure: with the usual limit of %.1f stops the dim scene %d at exposure %.3f\n", double(usual_max), dim_limited, double(limited));
    if (dim_stats.exposure > std::exp2(usual_max) * 1.1f) {
        GIANT_CHECK(std::abs(std::log2(limited) - usual_max) < 0.05f && dim_limited < dim);
    }
    frame.settings.exposure_max = 16.0f;
    GIANT_CHECK(std::abs(grey(0.05f, true) - dim) <= 2);
    GIANT_CHECK(std::abs(grey(5.0f, true) - bright) <= 2); // (and the eye on the bright scene again, for what follows)
    // Middle grey shows as middle grey does (about sRGB 105 under PBR Neutral).
    GIANT_CHECK(bright > 80 && bright < 160);
    // Eased: a slow eye has not caught up a frame after the light drops.
    frame.settings.exposure_speed_up = 1.0f;
    frame.delta_seconds = 1.0f / 60.0f;
    frame.lighting.sun_light = {0.05f, 0.05f, 0.05f};
    const int caught = WarpScene::px(w.draw(frame, 4), WarpScene::k_w / 2, WarpScene::k_h / 2)[1];
    GIANT_CHECK(caught < dim - 40);
    // Compensation: a stop brighter.
    frame.settings.exposure_speed_up = 100.0f;
    frame.delta_seconds = 1.0f;
    frame.settings.exposure_compensation = 1.0f;
    w.draw(frame, 5);
    GIANT_CHECK(std::abs(std::log2(w.renderer->last_stats().exposure / dim_stats.exposure) - 1.0f) < 0.1f);
    GIANT_CHECK(!w.device->device_lost());
    GIANT_CHECK(w.device->validation_errors() == 0);
}

GIANT_TEST("render: d3d12 bloom spreads a bright light round it; AgX keeps grey grey") {
    WarpScene w;
    if (!w.make()) {
        return; // not on Windows
    }
    // A small blazing ball on a dark ground, seen from above.
    std::vector<Instance> instances(2);
    instances[0].mesh = w.renderer->builtin(BuiltinMesh::plane);
    instances[0].scale = {200.0f, 1.0f, 200.0f};
    instances[0].always_mesh = true;
    instances[0].material = 0;
    instances[1].mesh = w.renderer->builtin(BuiltinMesh::sphere);
    instances[1].position = {0.0, 0.5, 0.0}; // 1 m wide: about 4 pixels
    instances[1].scale = {1.0f, 1.0f, 1.0f};
    instances[1].always_mesh = true;
    instances[1].material = 1;
    std::vector<Material> materials(2);
    materials[0].base_color = {0.18f, 0.18f, 0.18f};
    materials[0].roughness = 0.9f;
    materials[1].base_color = {0.0f, 0.0f, 0.0f};
    materials[1].emissive = {200.0f, 200.0f, 200.0f};
    FrameInput frame = measured_frame();
    frame.view.position = {0.0, 10.0, 0.0};
    frame.view.orientation = quat_from_axis_angle({1.0f, 0.0f, 0.0f}, -k_pi * 0.5f);
    frame.instances = instances;
    frame.materials = materials;
    frame.lighting.sun_direction = {0.0f, 1.0f, 0.0f};
    frame.lighting.sun_light = {0.0f, 0.0f, 0.0f};
    frame.lighting.sky_light = {0.3f, 0.3f, 0.3f};
    frame.lighting.ground_light = {0.0f, 0.0f, 0.0f};
    frame.settings.gi = false;
    frame.settings.voxel_world = false;
    frame.settings.shadows = false;
    frame.settings.antialiasing = false;
    frame.settings.reflections = false;
    frame.settings.auto_exposure = false;
    frame.settings.bloom = false;
    const auto off = w.draw(frame, 2);
    GIANT_CHECK(!w.renderer->last_stats().bloom);
    frame.settings.bloom = true;
    frame.settings.bloom_strength = 0.2f;
    const auto on = w.draw(frame, 2);
    GIANT_CHECK(w.renderer->last_stats().bloom);
    const u32 cx = WarpScene::k_w / 2, cy = WarpScene::k_h / 2;
    const auto near_off = WarpScene::px(off, cx + 6, cy);
    const auto near_on = WarpScene::px(on, cx + 6, cy);
    const auto corner_off = WarpScene::px(off, 2, 2);
    const auto corner_on = WarpScene::px(on, 2, 2);
    const auto centre_on = WarpScene::px(on, cx, cy);
    std::printf("bloom: near %d -> %d, corner %d -> %d, centre %d\n", near_off[1], near_on[1], corner_off[1],
                corner_on[1], centre_on[1]);
    GIANT_CHECK(near_on[1] > near_off[1] + 10); // the glow round the ball
    GIANT_CHECK(near_on[0] == near_on[2] || std::abs(near_on[0] - near_on[2]) <= 2); // white light, white glow
    GIANT_CHECK(near_on[1] - near_off[1] > corner_on[1] - corner_off[1]); // more near than far
    GIANT_CHECK(centre_on[1] > 240);                                         // the ball itself still blazes
    // AgX: different from PBR Neutral, grey kept grey.
    frame.settings.bloom = false;
    frame.settings.tone_mapper = ToneMapper::agx;
    const auto agx = w.draw(frame, 2);
    const auto ground_agx = WarpScene::px(agx, 2, 2);
    std::printf("AgX: ground %d %d %d (PBR Neutral %d)\n", ground_agx[0], ground_agx[1], ground_agx[2], corner_off[1]);
    GIANT_CHECK(std::abs(ground_agx[0] - ground_agx[1]) <= 2 && std::abs(ground_agx[1] - ground_agx[2]) <= 2);
    GIANT_CHECK(ground_agx[1] != corner_off[1]);
    GIANT_CHECK(ground_agx[1] > 20 && WarpScene::px(agx, cx, cy)[1] > 220);
    // Every built-in tone mapper, switched frame to frame: the blazing ball
    // shows bright, the ground is lit, and the ones without a tint keep
    // grey grey. The curves differ, so at least half the ground values do.
    std::vector<int> grounds;
    for (u32 i = 0; i < k_tone_mapper_count; ++i) {
        frame.settings.tone_mapper = static_cast<ToneMapper>(i);
        const auto shot = w.draw(frame, 2);
        const auto ground = WarpScene::px(shot, 2, 2);
        const auto ball = WarpScene::px(shot, cx, cy);
        std::printf("%s: ground %d %d %d, ball %d\n", k_tone_mapper_names[i], ground[0], ground[1], ground[2], ball[1]);
        if (frame.settings.tone_mapper == ToneMapper::exposure_bands) {
            GIANT_CHECK(ball[0] > 240 && ball[1] > 240 && ball[2] > 240); // blown: white
            continue;
        }
        GIANT_CHECK(ground[1] > 10 && ball[1] > 200);
        if (frame.settings.tone_mapper != ToneMapper::agx_golden) {
            GIANT_CHECK(std::abs(ground[0] - ground[1]) <= 3 && std::abs(ground[1] - ground[2]) <= 3);
        }
        if (std::find(grounds.begin(), grounds.end(), ground[1]) == grounds.end()) grounds.push_back(ground[1]);
    }
    GIANT_CHECK(grounds.size() >= (k_tone_mapper_count - 1) / 2);
    // The look: saturation 0 greys, contrast moves the ground away from
    // middle grey, a bad value (NaN) falls back instead of blacking out.
    frame.settings.tone_mapper = ToneMapper::aces;
    const auto aces_ground = WarpScene::px(w.draw(frame, 2), 2, 2);
    frame.settings.tone_contrast = 1.5f;
    const auto contrast_ground = WarpScene::px(w.draw(frame, 2), 2, 2);
    GIANT_CHECK(contrast_ground[1] != aces_ground[1]);
    frame.settings.tone_contrast = 0.75f;
    const auto soft_ground = WarpScene::px(w.draw(frame, 2), 2, 2);
    GIANT_CHECK(soft_ground[1] != aces_ground[1] && soft_ground[1] != contrast_ground[1]);
    frame.settings.tone_contrast = 1.0f;
    // AgX golden tints grey warm; saturation 0 takes the tint out again.
    frame.settings.tone_mapper = ToneMapper::agx_golden;
    const auto golden = WarpScene::px(w.draw(frame, 2), 2, 2);
    frame.settings.tone_saturation = 0.0f;
    const auto golden_grey = WarpScene::px(w.draw(frame, 2), 2, 2);
    std::printf("AgX golden: ground %d %d %d, saturation 0: %d %d %d\n", golden[0], golden[1], golden[2],
                golden_grey[0], golden_grey[1], golden_grey[2]);
    GIANT_CHECK(golden[0] > golden[2] + 3);
    GIANT_CHECK(std::abs(golden_grey[0] - golden_grey[2]) <= 2 && std::abs(golden_grey[0] - golden_grey[1]) <= 2);
    frame.settings.tone_saturation = 1.0f;
    frame.settings.tone_mapper = ToneMapper::aces;
    frame.settings.tone_contrast = NAN;
    frame.settings.tone_white = NAN;
    frame.settings.tone_saturation = NAN;
    const auto nan_ground = WarpScene::px(w.draw(frame, 2), 2, 2);
    GIANT_CHECK(std::abs(nan_ground[1] - aces_ground[1]) <= 1);
    frame.settings.tone_contrast = 1.0f;
    frame.settings.tone_white = 6.0f;
    frame.settings.tone_saturation = 1.0f;
    // The picture's look. Neutral: the image as it was. Warm: red over blue on the grey ground; a tint
    // the other way: green under both. Gain and lift a channel; a vignette darkens the corner and
    // not the middle; grain moves pixels a little, differently each frame, about their own value.
    const auto plain = w.draw(frame, 2);
    const auto plain_ground = WarpScene::px(plain, 2, 2);
    GIANT_CHECK(std::abs(plain_ground[1] - aces_ground[1]) <= 1);
    frame.settings.grade_temperature = 0.6f;
    const auto warm = WarpScene::px(w.draw(frame, 2), 2, 2);
    frame.settings.grade_temperature = -0.6f;
    const auto cool = WarpScene::px(w.draw(frame, 2), 2, 2);
    frame.settings.grade_temperature = 0.0f;
    frame.settings.grade_tint = 0.6f;
    const auto magenta = WarpScene::px(w.draw(frame, 2), 2, 2);
    frame.settings.grade_tint = 0.0f;
    std::printf("look: plain %d %d %d, warm %d %d %d, cool %d %d %d, magenta %d %d %d\n", plain_ground[0], plain_ground[1],
                plain_ground[2], warm[0], warm[1], warm[2], cool[0], cool[1], cool[2], magenta[0], magenta[1], magenta[2]);
    GIANT_CHECK(warm[0] > warm[2] + 6 && cool[2] > cool[0] + 6);
    GIANT_CHECK(magenta[1] + 4 < magenta[0] && magenta[1] + 4 < magenta[2]);
    frame.settings.grade_gain = {1.0f, 0.5f, 1.0f};
    const auto less_green = WarpScene::px(w.draw(frame, 2), 2, 2);
    frame.settings.grade_gain = {1.0f, 1.0f, 1.0f};
    frame.settings.grade_lift = {0.0f, 0.0f, 0.3f};
    const auto blue_darks = WarpScene::px(w.draw(frame, 2), 2, 2);
    frame.settings.grade_lift = {0.0f, 0.0f, 0.0f};
    frame.settings.grade_gamma = {2.0f, 2.0f, 2.0f};
    const auto brighter_middle = WarpScene::px(w.draw(frame, 2), 2, 2);
    frame.settings.grade_gamma = {1.0f, 1.0f, 1.0f};
    GIANT_CHECK(less_green[1] + 8 < plain_ground[1] && std::abs(less_green[0] - plain_ground[0]) <= 1);
    GIANT_CHECK(blue_darks[2] > plain_ground[2] + 8 && std::abs(blue_darks[0] - plain_ground[0]) <= 1);
    GIANT_CHECK(brighter_middle[1] > plain_ground[1] + 4);
    frame.settings.vignette = 0.8f;
    frame.settings.vignette_start = 0.3f;
    const auto dark_corners = w.draw(frame, 2);
    frame.settings.vignette = 0.0f;
    GIANT_CHECK(WarpScene::px(dark_corners, 2, 2)[1] + 8 < plain_ground[1]);
    GIANT_CHECK(std::abs(WarpScene::px(dark_corners, cx, cy)[1] - WarpScene::px(plain, cx, cy)[1]) <= 1);
    frame.settings.film_grain = 1.0f;
    const auto grain_a = w.draw(frame, 1);
    const auto grain_b = w.draw(frame, 1);
    frame.settings.film_grain = 0.0f;
    int moved = 0, differ = 0, sum = 0;
    for (u32 x = 2; x < 34; ++x) {
        const int a = WarpScene::px(grain_a, x, 2)[1], b = WarpScene::px(grain_b, x, 2)[1], was = WarpScene::px(plain, x, 2)[1];
        moved += a != was ? 1 : 0;
        differ += a != b ? 1 : 0;
        sum += a - was;
        GIANT_CHECK(std::abs(a - was) <= 40);
    }
    std::printf("grain: %d of 32 moved, %d differ frame to frame, mean %+.2f\n", moved, differ, sum / 32.0);
    GIANT_CHECK(moved >= 16 && differ >= 16 && std::abs(sum) <= 32 * 8);
    // Depth of field. Everything in its sharp band: the image as without it. The focus right at the
    // camera: the blazing ball's light spreads over the ground beside it, the flat ground far from
    // it stays as it was (a blur of one colour is that colour), and the pass is drawn.
    frame.settings.depth_of_field = true;
    frame.settings.dof_range = 100000.0f;
    const u32 draws_before = w.renderer->last_stats().post_draws;
    const auto all_sharp = w.draw(frame, 2);
    int sharp_differ = 0;
    for (u32 x = 0; x < WarpScene::k_w; ++x) sharp_differ += WarpScene::px(all_sharp, x, cy) != WarpScene::px(plain, x, cy) ? 1 : 0;
    GIANT_CHECK(sharp_differ == 0);
    frame.settings.dof_focus = 0.05f;
    frame.settings.dof_range = 0.0f;
    frame.settings.dof_falloff = 0.01f;
    frame.settings.dof_blur = 1.0f;
    const auto blurred = w.draw(frame, 2);
    int blur_differ = 0;
    for (u32 x = 0; x < WarpScene::k_w; ++x) blur_differ += std::abs(WarpScene::px(blurred, x, cy)[1] - WarpScene::px(plain, x, cy)[1]) > 1 ? 1 : 0;
    std::printf("depth of field: %d of %u pixels on the ball's row changed, %u draws against %u\n", blur_differ, WarpScene::k_w,
                w.renderer->last_stats().post_draws, draws_before);
    GIANT_CHECK(blur_differ >= 2 && w.renderer->last_stats().post_draws == draws_before + 1);
    GIANT_CHECK(std::abs(WarpScene::px(blurred, 2, 2)[1] - plain_ground[1]) <= 1);
    // (Bad numbers: as their defaults; off again: the draw gone.)
    frame.settings.dof_focus = NAN;
    frame.settings.dof_falloff = NAN;
    frame.settings.dof_range = NAN;
    w.draw(frame, 1);
    GIANT_CHECK(w.renderer->last_stats().post_draws == draws_before + 1);
    frame.settings.dof_blur = NAN; // (no blur: off)
    w.draw(frame, 1);
    GIANT_CHECK(w.renderer->last_stats().post_draws == draws_before);
    frame.settings.depth_of_field = false;
    frame.settings.dof_focus = 10.0f;
    frame.settings.dof_falloff = 10.0f;
    frame.settings.dof_blur = 0.5f;
    frame.settings.dof_range = 1.0f;
    w.draw(frame, 1);
    GIANT_CHECK(w.renderer->last_stats().post_draws == draws_before);
    // The weather on the lens: drops change some of the picture, the same at the same second and others later, and
    // nothing once dry; frost the corners and not the middle. No draw more, no bad number drawn.
    const auto unlike = [&](const auto& a, const auto& b) {
        int n = 0;
        for (u32 y = 0; y < WarpScene::k_h; ++y) {
            for (u32 x = 0; x < WarpScene::k_w; ++x) n += WarpScene::px(a, x, y) != WarpScene::px(b, x, y) ? 1 : 0;
        }
        return n;
    };
    const int lens_all = static_cast<int>(WarpScene::k_w * WarpScene::k_h);
    const auto dry = w.draw(frame, 2);
    GIANT_CHECK(!w.renderer->last_stats().lens);
    frame.lens_wet = 1.0f;
    frame.lens_seconds = frame.lens_run_seconds = 150.0; // (some 25 of these few pixels under drops)
    const auto drops = w.draw(frame, 1);
    GIANT_CHECK(w.renderer->last_stats().lens && w.renderer->last_stats().post_draws == draws_before);
    const auto drops_again = w.draw(frame, 1);
    frame.lens_seconds = frame.lens_run_seconds = 55.0;
    const auto drops_later = w.draw(frame, 1);
    frame.lens_wet = 0.0f;
    frame.lens_frost = 0.4f;
    const auto frosted = w.draw(frame, 1);
    int corner = 0, middle = 0;
    for (u32 k = 0; k < 6; ++k) {
        for (u32 j = 0; j < 6; ++j) {
            corner += WarpScene::px(frosted, k, WarpScene::k_h - 1 - j) != WarpScene::px(dry, k, WarpScene::k_h - 1 - j) ? 1 : 0;
            middle += WarpScene::px(frosted, cx + k - 3, cy + j - 3) != WarpScene::px(dry, cx + k - 3, cy + j - 3) ? 1 : 0;
        }
    }
    frame.lens_wet = NAN;
    frame.lens_frost = -1.0f;
    const auto lens_bad = w.draw(frame, 1);
    std::printf("the lens: drops on %d of %d pixels, %d changed later; frost %d of 36 in a corner, %d in the middle\n", unlike(drops, dry),
                lens_all, unlike(drops, drops_later), corner, middle);
    GIANT_CHECK(unlike(drops, dry) >= 5 && unlike(drops, dry) < lens_all / 2);
    GIANT_CHECK(unlike(drops, drops_again) == 0 && unlike(drops, drops_later) >= 5);
    GIANT_CHECK(corner > 12 && middle == 0);
    GIANT_CHECK(unlike(lens_bad, dry) == 0 && !w.renderer->last_stats().lens);
    // Frost before something black: white ice still, by the sky's light.
    const auto lens_materials = materials;
    const auto lens_light = frame.lighting;
    for (Material& m : materials) m.base_color = m.emissive = {0.0f, 0.0f, 0.0f};
    frame.lighting.sun_light = {0.0f, 0.0f, 0.0f};
    frame.lighting.sky_light = frame.lighting.ground_light = {0.5f, 0.5f, 0.5f};
    frame.lens_wet = frame.lens_frost = 0.0f;
    const auto black = w.draw(frame, 2);
    frame.lens_frost = 1.0f;
    const auto black_frosted = w.draw(frame, 1);
    int ice = 0, bare = 0;
    for (u32 k = 0; k < 6; ++k) {
        for (u32 j = 0; j < 6; ++j) {
            ice += WarpScene::px(black_frosted, k, WarpScene::k_h - 1 - j)[1];
            bare += WarpScene::px(black, k, WarpScene::k_h - 1 - j)[1];
        }
    }
    std::printf("frost before black: %d against %d\n", ice / 36, bare / 36);
    GIANT_CHECK(ice > bare + 36 * 15);
    materials = lens_materials;
    frame.materials = materials;
    frame.lighting = lens_light;
    // With bloom: drops still, and none brighter than the brightest light there was (each look held, none divided up).
    frame.lens_frost = 0.0f;
    frame.lens_wet = 0.0f;
    frame.settings.bloom = true;
    const auto bloomed_dry = w.draw(frame, 2);
    frame.lens_wet = 1.0f;
    frame.lens_seconds = frame.lens_run_seconds = 150.0;
    const auto bloomed_drops = w.draw(frame, 1);
    frame.settings.bloom = false;
    int brightest_dry = 0, brightest_drops = 0;
    for (u32 y = 0; y < WarpScene::k_h; ++y) {
        for (u32 x = 0; x < WarpScene::k_w; ++x) {
            brightest_dry = std::max(brightest_dry, static_cast<int>(WarpScene::px(bloomed_dry, x, y)[1]));
            brightest_drops = std::max(brightest_drops, static_cast<int>(WarpScene::px(bloomed_drops, x, y)[1]));
        }
    }
    GIANT_CHECK(unlike(bloomed_drops, bloomed_dry) >= 5 && brightest_drops <= brightest_dry + 1);
    frame.lens_wet = frame.lens_frost = 0.0f;
    // A colour-blind filter. The grey ground: as it was (greys lose nothing). The ground made red by a
    // gain: what a protanope loses of the red goes into green and blue. No strength: no filter.
    frame.settings.colour_filter = ColourFilter::protanopia;
    const auto filtered_grey = WarpScene::px(w.draw(frame, 2), 2, 2);
    GIANT_CHECK(std::abs(filtered_grey[0] - plain_ground[0]) <= 3 && std::abs(filtered_grey[1] - plain_ground[1]) <= 3 &&
                std::abs(filtered_grey[2] - plain_ground[2]) <= 3);
    frame.settings.colour_filter = ColourFilter::none;
    frame.settings.grade_gain = {1.0f, 0.25f, 0.25f};
    const auto red_ground = WarpScene::px(w.draw(frame, 2), 2, 2);
    frame.settings.colour_filter = ColourFilter::protanopia;
    const auto red_filtered = WarpScene::px(w.draw(frame, 2), 2, 2);
    frame.settings.colour_filter_strength = 0.0f;
    const auto red_no_strength = WarpScene::px(w.draw(frame, 2), 2, 2);
    frame.settings.colour_filter_strength = NAN; // (as 1)
    const auto red_bad_strength = WarpScene::px(w.draw(frame, 2), 2, 2);
    frame.settings.colour_filter = static_cast<ColourFilter>(9); // (no such filter: none)
    const auto red_bad_kind = WarpScene::px(w.draw(frame, 2), 2, 2);
    frame.settings.colour_filter = ColourFilter::none;
    frame.settings.colour_filter_strength = 1.0f;
    frame.settings.grade_gain = {1.0f, 1.0f, 1.0f};
    std::printf("colour filter: red %d %d %d, for a protanope %d %d %d\n", red_ground[0], red_ground[1], red_ground[2], red_filtered[0],
                red_filtered[1], red_filtered[2]);
    GIANT_CHECK(red_filtered[1] > red_ground[1] + 4 && red_filtered[2] > red_ground[2] + 4 && std::abs(red_filtered[0] - red_ground[0]) <= 1);
    GIANT_CHECK(red_no_strength == red_ground && red_bad_kind == red_ground && red_bad_strength == red_filtered);
    // Bad numbers: as the neutral values.
    frame.settings.grade_temperature = NAN;
    frame.settings.grade_gamma = {NAN, 100.0f, 100.0f};
    frame.settings.grade_gain = {NAN, NAN, NAN};
    frame.settings.vignette = NAN;
    frame.settings.film_grain = NAN;
    const auto bad = WarpScene::px(w.draw(frame, 2), 2, 2);
    GIANT_CHECK(bad[0] > 0 && bad[1] > 0 && bad[2] > 0);
    GIANT_CHECK(!w.device->device_lost());
    GIANT_CHECK(w.device->validation_errors() == 0);
}

// tone_map.slang's tone_map, on the CPU.
static Vec3 neutral_shown(Vec3 c, float toe) {
    const float x = std::min(c.x, std::min(c.y, c.z));
    const float offset = (x < 0.08f ? x - 6.25f * x * x : 0.04f) * toe;
    c = {c.x - offset, c.y - offset, c.z - offset};
    const float peak = std::max(c.x, std::max(c.y, c.z));
    if (peak < 0.76f) return c;
    const float d = 0.24f;
    const float top = 1.0f - d * d / (peak + d - 0.76f);
    const float g = 1.0f - 1.0f / (0.15f * (peak - top) + 1.0f);
    const auto over = [&](float v) { return v * (top / peak) * (1.0f - g) + top * g; };
    return {over(c.x), over(c.y), over(c.z)};
}

GIANT_TEST("render: PBR Neutral's toe: shade lighter and truer the less of it, never out of range or out of order") {
    // Any colour at any brightness: in range, no channel below where the whole toe puts it, and
    // (one colour made brighter) never darker for it.
    u32 seed = 7;
    const auto random = [&seed] {
        seed = seed * 1664525u + 1013904223u;
        return static_cast<float>(seed >> 8) / 16777216.0f;
    };
    for (int i = 0; i < 20000; ++i) {
        const Vec3 hue{random(), random(), random()};
        const float toe = random();
        float before = -1.0f;
        for (float light = 0.001f; light < 200.0f; light *= 1.7f) {
            const Vec3 c{hue.x * light, hue.y * light, hue.z * light};
            const Vec3 shown = neutral_shown(c, toe);
            const Vec3 whole = neutral_shown(c, 1.0f);
            const float peak = std::max(shown.x, std::max(shown.y, shown.z));
            const bool in_range = shown.x >= 0.0f && shown.y >= 0.0f && shown.z >= 0.0f && peak <= 1.0f;
            const bool lighter = peak >= std::max(whole.x, std::max(whole.y, whole.z)) - 1e-5f;
            GIANT_CHECK(in_range && lighter && peak >= before - 1e-5f);
            before = peak;
        }
    }
    WarpScene w;
    if (!w.make()) {
        return; // not on Windows
    }
    // Brown ground (a dark hair's colour) under grey light from dim to bright, seen from above.
    std::vector<Instance> instances(1);
    instances[0].mesh = w.renderer->builtin(BuiltinMesh::plane);
    instances[0].scale = {200.0f, 1.0f, 200.0f};
    instances[0].always_mesh = true;
    std::vector<Material> materials(1);
    materials[0].base_color = {0.45f, 0.29f, 0.21f};
    materials[0].roughness = 1.0f;
    FrameInput frame = measured_frame();
    frame.view.position = {0.0, 10.0, 0.0};
    frame.view.orientation = quat_from_axis_angle({1.0f, 0.0f, 0.0f}, -k_pi * 0.5f);
    frame.instances = instances;
    frame.materials = materials;
    frame.lighting.sun_direction = {0.0f, 1.0f, 0.0f};
    frame.lighting.sun_light = {0.0f, 0.0f, 0.0f};
    frame.lighting.ground_light = {0.0f, 0.0f, 0.0f};
    frame.settings.gi = false;
    frame.settings.voxel_world = false;
    frame.settings.shadows = false;
    frame.settings.antialiasing = false;
    frame.settings.reflections = false;
    frame.settings.auto_exposure = false;
    frame.settings.bloom = false;
    const auto shown = [&](float toe) {
        frame.settings.tone_toe = toe;
        return WarpScene::px(w.draw(frame, 2), WarpScene::k_w / 2, WarpScene::k_h / 2);
    };
    const auto linear = [](int v) {
        const float c = static_cast<float>(v) / 255.0f;
        return c <= 0.04045f ? c / 12.92f : std::pow((c + 0.055f) / 1.055f, 2.4f);
    };
    const auto srgb = [](float c) { return 255.0f * (c <= 0.0031308f ? c * 12.92f : 1.055f * std::pow(c, 1.0f / 2.4f) - 0.055f); };
    GIANT_CHECK(RenderSettings{}.tone_toe == 0.5f);
    for (const float light : {0.1f, 0.3f, 1.0f}) {
        frame.lighting.sky_light = {light, light, light};
        frame.settings.tone_mapper = ToneMapper::linear;
        const auto lit = shown(1.0f);
        const auto lit_none = shown(0.0f);
        GIANT_CHECK(lit[0] == lit_none[0] && lit[1] == lit_none[1] && lit[2] == lit_none[2]); // (the others have their own)
        frame.settings.tone_mapper = ToneMapper::pbr_neutral;
        for (const float toe : {1.0f, 0.5f, 0.25f, 0.0f}) {
            const auto got = shown(toe);
            const Vec3 want = neutral_shown({linear(lit[0]), linear(lit[1]), linear(lit[2])}, toe);
            std::printf("toe %.2f, light %.1f: %d %d %d (linear %d %d %d)\n", static_cast<double>(toe), static_cast<double>(light), got[0],
                        got[1], got[2], lit[0], lit[1], lit[2]);
            GIANT_CHECK(std::abs(static_cast<float>(got[0]) - srgb(want.x)) <= 3.0f && std::abs(static_cast<float>(got[1]) - srgb(want.y)) <= 3.0f &&
                        std::abs(static_cast<float>(got[2]) - srgb(want.z)) <= 3.0f);
        }
        const auto whole = shown(1.0f);
        const auto none = shown(-5.0f); // (held at 0)
        const auto bad = shown(NAN);    // (the default)
        const auto usual = shown(RenderSettings{}.tone_toe);
        GIANT_CHECK(bad[0] == usual[0] && bad[1] == usual[1] && bad[2] == usual[2]);
        GIANT_CHECK(none[0] == shown(0.0f)[0] && none[0] > whole[0] && none[2] > whole[2] + 5);
    }
    // Dim brown: with the whole toe its red over blue is more than twice what it is lit with; with none, the same.
    frame.lighting.sky_light = {0.1f, 0.1f, 0.1f};
    const auto ratio = [&](float toe) {
        const auto c = shown(toe);
        return linear(c[0]) / std::max(linear(c[2]), 1e-4f);
    };
    frame.settings.tone_mapper = ToneMapper::linear;
    const float lit = ratio(1.0f);
    frame.settings.tone_mapper = ToneMapper::pbr_neutral;
    std::printf("dim brown, red over blue: lit %.2f, whole toe %.2f, a quarter %.2f, none %.2f\n", static_cast<double>(lit),
                static_cast<double>(ratio(1.0f)), static_cast<double>(ratio(0.25f)), static_cast<double>(ratio(0.0f)));
    GIANT_CHECK(ratio(1.0f) > lit * 2.0f && ratio(0.25f) < lit * 1.5f && std::abs(ratio(0.0f) - lit) < lit * 0.1f);
    GIANT_CHECK(!w.device->device_lost());
    GIANT_CHECK(w.device->validation_errors() == 0);
}

GIANT_TEST("render: the picture's look is neutral by default, keeps a white's brightness, and holds bad numbers in range") {
    RenderSettings s;
    PictureLook look = picture_look(s);
    GIANT_CHECK(look.neutral && look.balance[0] == 1.0f && look.gain[1] == 1.0f && look.inverse_gamma[2] == 1.0f);
    s.grade_temperature = 1.0f;
    s.grade_tint = -0.5f;
    look = picture_look(s);
    GIANT_CHECK(!look.neutral && look.balance[0] > look.balance[1] && look.balance[1] > look.balance[2]);
    GIANT_CHECK(std::abs(0.2126f * look.balance[0] + 0.7152f * look.balance[1] + 0.0722f * look.balance[2] - 1.0f) < 1e-5f);
    s = RenderSettings{};
    s.grade_gamma = {NAN, 100.0f, 0.0f};
    s.grade_gain = {-1.0f, 9.0f, NAN};
    s.grade_lift = {NAN, 2.0f, -2.0f};
    s.vignette = 7.0f;
    s.vignette_start = 2.0f;
    s.film_grain = -3.0f;
    s.grade_temperature = NAN;
    s.grade_tint = 5.0f;
    look = picture_look(s);
    GIANT_CHECK(look.inverse_gamma[0] == 1.0f && look.inverse_gamma[1] == 0.25f && look.inverse_gamma[2] == 4.0f);
    GIANT_CHECK(look.gain[0] == 0.0f && look.gain[1] == 4.0f && look.gain[2] == 1.0f);
    GIANT_CHECK(look.lift[0] == 0.0f && look.lift[1] == 0.5f && look.lift[2] == -0.5f);
    GIANT_CHECK(look.vignette == 1.0f && look.vignette_start == 0.95f && look.grain == 0.0f && !look.neutral);
    for (const float b : look.balance) GIANT_CHECK(std::isfinite(b) && b > 0.0f);
    s = RenderSettings{};
    s.film_grain = 0.2f;
    GIANT_CHECK(!picture_look(s).neutral);
}

GIANT_TEST("render: a colour-blind filter leaves greys alone, tells apart what such eyes confuse, and is bits in the last pass") {
    RenderSettings s;
    GIANT_CHECK(colour_filter_bits(s) == 0);
    s.colour_filter = ColourFilter::deuteranopia;
    GIANT_CHECK(colour_filter_bits(s) == ((2u << 6) | (255u << 8)));
    s.colour_filter_strength = 0.5f;
    GIANT_CHECK(colour_filter_bits(s) == ((2u << 6) | (128u << 8)));
    s.colour_filter_strength = 0.0f;
    GIANT_CHECK(colour_filter_bits(s) == 0);
    s.colour_filter_strength = NAN;
    s.colour_filter = ColourFilter::tritanopia;
    GIANT_CHECK(colour_filter_bits(s) == ((3u << 6) | (255u << 8)));
    s.colour_filter = static_cast<ColourFilter>(7);
    GIANT_CHECK(colour_filter_bits(s) == 0 && (colour_filter_bits(RenderSettings{}) & 0x3fu) == 0); // (never the other passes' bits)
    const auto far = [](const Vec3& a, const Vec3& b) { return std::abs(a.x - b.x) + std::abs(a.y - b.y) + std::abs(a.z - b.z); };
    for (const ColourFilter kind : {ColourFilter::protanopia, ColourFilter::deuteranopia, ColourFilter::tritanopia}) {
        // Greys: seen as they are, so nothing is moved (white, a middle grey, an HDR highlight, black).
        for (const float g : {0.0f, 0.18f, 1.0f, 4.0f}) {
            const Vec3 out = colour_filtered({g, g, g}, kind, 1.0f);
            GIANT_CHECK(far(out, {g, g, g}) <= 0.01f * std::max(g, 1.0f));
        }
        // No strength, or no filter: the colour itself. Never a negative or a number that is none.
        const Vec3 c{0.8f, 0.2f, 0.1f};
        GIANT_CHECK(far(colour_filtered(c, kind, 0.0f), c) == 0.0f && far(colour_filtered(c, ColourFilter::none, 1.0f), c) == 0.0f);
        for (const Vec3& any : {Vec3{1, 0, 0}, Vec3{0, 1, 0}, Vec3{0, 0, 1}, Vec3{8, 0, 3}, Vec3{0, 0, 0}}) {
            const Vec3 out = colour_filtered(any, kind, 1.0f);
            GIANT_CHECK(std::isfinite(out.x) && std::isfinite(out.y) && std::isfinite(out.z) && out.x >= 0.0f && out.y >= 0.0f && out.z >= 0.0f);
            // Never brighter than the colour was (or the paper white), and no colour put out.
            const float top = std::max(1.0f, std::max(any.x, std::max(any.y, any.z)));
            GIANT_CHECK(out.x <= top && out.y <= top && out.z <= top);
            GIANT_CHECK(any.x + any.y + any.z == 0.0f || out.x + out.y + out.z >= 0.3f);
        }
        // No number for the strength: all of it (as the bits say); a kind there is none of: the colour itself.
        GIANT_CHECK(far(colour_filtered(c, kind, NAN), colour_filtered(c, kind, 1.0f)) == 0.0f);
        GIANT_CHECK(far(colour_filtered(c, static_cast<ColourFilter>(9), 1.0f), c) == 0.0f);
    }
    // A red and a green that a protanope and a deuteranope see as nearly one colour: with the filter they see them further apart.
    for (const ColourFilter kind : {ColourFilter::protanopia, ColourFilter::deuteranopia}) {
        const Vec3 red{0.6f, 0.15f, 0.05f};
        // (The green such eyes take for that red: the same seen colour, found by what they see of a green ramp.)
        Vec3 green{0.0f, 0.3f, 0.05f};
        float best = 1e9f;
        for (float g = 0.05f; g < 1.0f; g += 0.01f) {
            const Vec3 candidate{0.05f, g, 0.05f};
            const float d = far(colour_seen_by(candidate, kind), colour_seen_by(red, kind));
            if (d < best) {
                best = d;
                green = candidate;
            }
        }
        const float before = far(colour_seen_by(red, kind), colour_seen_by(green, kind));
        const float after = far(colour_seen_by(colour_filtered(red, kind, 1.0f), kind), colour_seen_by(colour_filtered(green, kind, 1.0f), kind));
        std::printf("    %s: a red and a green %.3f apart as seen, %.3f with the filter\n", k_colour_filter_names[static_cast<u32>(kind)],
                    static_cast<double>(before), static_cast<double>(after));
        GIANT_CHECK(after > before + 0.1f);
    }
    // A blue and a green-yellow for a tritanope, the same way.
    {
        const Vec3 blue{0.05f, 0.1f, 0.7f};
        const Vec3 teal{0.05f, 0.25f, 0.05f};
        const ColourFilter kind = ColourFilter::tritanopia;
        const float before = far(colour_seen_by(blue, kind), colour_seen_by(teal, kind));
        const float after = far(colour_seen_by(colour_filtered(blue, kind, 1.0f), kind), colour_seen_by(colour_filtered(teal, kind, 1.0f), kind));
        GIANT_CHECK(after > before + 0.1f);
    }
    // A view that checks the light, and the exposure's colour bands, keep their own colours.
    RenderSettings checking;
    checking.colour_filter = ColourFilter::protanopia;
    GIANT_CHECK(colour_filter_bits(checking) != 0);
    checking.tone_mapper = ToneMapper::exposure_bands;
    GIANT_CHECK(colour_filter_bits(checking) == 0);
    checking.tone_mapper = ToneMapper::pbr_neutral;
    checking.debug_view = DebugView::lighting;
    GIANT_CHECK(colour_filter_bits(checking) == 0);
}

GIANT_TEST("render: the UI's colour-blind filter is the picture's: the same bits by another layout, none where the picture has none") {
    RenderSettings s;
    GIANT_CHECK(ui_colour_filter(s) == 0);
    for (u32 kind = 1; kind < k_colour_filter_count; ++kind) {
        s.colour_filter = static_cast<ColourFilter>(kind);
        s.colour_filter_strength = 1.0f;
        GIANT_CHECK(ui_colour_filter(s) == (kind | (255u << 8)));
        s.colour_filter_strength = 0.5f;
        GIANT_CHECK(ui_colour_filter(s) == (kind | (128u << 8)));
        s.colour_filter_strength = NAN; // (as 1)
        GIANT_CHECK(ui_colour_filter(s) == (kind | (255u << 8)));
        s.colour_filter_strength = 0.0f;
        GIANT_CHECK(ui_colour_filter(s) == 0);
        s.colour_filter_strength = 1.0f;
        s.debug_view = DebugView::clusters; // (a view that checks the light: its UI keeps its colours too)
        GIANT_CHECK(ui_colour_filter(s) == 0);
        s.debug_view = DebugView::lit;
    }
    s.colour_filter = static_cast<ColourFilter>(9);
    GIANT_CHECK(ui_colour_filter(s) == 0);
}

GIANT_TEST("render: d3d12 a UI list's colour-blind filter changes its tints, images and blends as the picture's would, by kind and amount") {
    rhi::DeviceDesc desc;
    desc.backend = rhi::Backend::d3d12;
    desc.software_adapter = true;
    desc.debug_layer = true;
    const std::unique_ptr<rhi::Device> device = rhi::create_device(desc);
#if GIANT_RHI_HAS_D3D12
    GIANT_CHECK(device != nullptr);
#endif
    if (device == nullptr) {
        return; // not on Windows
    }
#if defined(GIANT_REQUIRE_VALIDATION)
    GIANT_CHECK(device->validation_enabled());
#endif
    constexpr u32 k_w = 96, k_h = 64;
    rhi::TextureDesc t;
    t.width = 4;
    t.height = 4;
    t.format = rhi::Format::rgba8_unorm;
    t.usage = rhi::TextureUsage::render_target | rhi::TextureUsage::sampled;
    const rhi::TextureHandle white = device->create_texture(t);
    const rhi::TextureHandle picture = device->create_texture(t); // an image a screen shows: an orange
    t.width = k_w;
    t.height = k_h;
    t.usage = rhi::TextureUsage::render_target;
    const rhi::TextureHandle target = device->create_texture(t);
    const auto rgba = [](u32 r, u32 g, u32 b, u32 a) { return r | (g << 8) | (b << 16) | (a << 24); };
    // A sheet of colours: two wide quads whose corners differ (every hue between, blended in gamma space as
    // the UI is), a row of flat tints, the image untinted and tinted, and a half-clear red over a green.
    std::vector<rhi::UiVertex> vertices;
    std::vector<u32> indices;
    std::vector<rhi::UiDrawCommand> commands;
    const auto quad = [&](float x0, float y0, float x1, float y1, u32 c00, u32 c10, u32 c11, u32 c01, rhi::TextureHandle texture) {
        const u32 base = static_cast<u32>(vertices.size());
        vertices.push_back({x0, y0, 0.0f, 0.0f, c00});
        vertices.push_back({x1, y0, 1.0f, 0.0f, c10});
        vertices.push_back({x1, y1, 1.0f, 1.0f, c11});
        vertices.push_back({x0, y1, 0.0f, 1.0f, c01});
        rhi::UiDrawCommand cmd;
        cmd.first_index = static_cast<u32>(indices.size());
        cmd.index_count = 6;
        cmd.clip_max_x = 1e9f;
        cmd.clip_max_y = 1e9f;
        cmd.texture = rhi::ui_texture_id(texture);
        for (const u32 i : {0u, 1u, 2u, 0u, 2u, 3u}) indices.push_back(base + i);
        commands.push_back(cmd);
    };
    quad(0, 0, 48, 32, rgba(255, 0, 0, 255), rgba(0, 255, 0, 255), rgba(0, 0, 255, 255), rgba(255, 255, 255, 255), white);
    quad(48, 0, 96, 32, rgba(255, 255, 0, 255), rgba(0, 255, 255, 255), rgba(255, 0, 255, 255), rgba(0, 0, 0, 255), white);
    const u32 tints[8] = {rgba(220, 40, 40, 255), rgba(40, 200, 60, 255), rgba(40, 60, 230, 255), rgba(128, 128, 128, 255),
                          rgba(255, 255, 255, 255), rgba(230, 200, 40, 255), rgba(20, 20, 20, 255), rgba(180, 80, 200, 255)};
    for (u32 k = 0; k < 8; ++k) quad(static_cast<float>(k * 8), 32, static_cast<float>(k * 8 + 8), 48, tints[k], tints[k], tints[k], tints[k], white);
    quad(64, 32, 80, 48, rgba(255, 255, 255, 255), rgba(255, 255, 255, 255), rgba(255, 255, 255, 255), rgba(255, 255, 255, 255), picture);
    quad(80, 32, 96, 48, rgba(120, 255, 120, 255), rgba(120, 255, 120, 255), rgba(120, 255, 120, 255), rgba(120, 255, 120, 255), picture);
    quad(0, 48, 96, 64, rgba(30, 180, 50, 255), rgba(30, 180, 50, 255), rgba(30, 180, 50, 255), rgba(30, 180, 50, 255), white);
    quad(16, 48, 80, 64, rgba(230, 30, 30, 128), rgba(230, 30, 30, 128), rgba(230, 30, 30, 128), rgba(230, 30, 30, 128), white);
    // (`second`: the sheet drawn once more over the first as another list of the same frame, with that filter.)
    const auto draw = [&](u32 filter, std::optional<u32> second = std::nullopt) {
        const rhi::UiDrawList lists[2] = {{vertices, indices, commands, filter}, {vertices, indices, commands, second.value_or(0u)}};
        // (Twice: the textures are cleared in the first frame's passes and read from then on.)
        for (int i = 0; i < 2; ++i) {
            rhi::CommandList* cmd = device->begin_frame(nullptr);
            GIANT_CHECK(cmd != nullptr);
            if (cmd == nullptr) break;
            rhi::RenderPassDesc pass;
            pass.colors[0] = {white, rhi::LoadOp::clear, {1, 1, 1, 1}};
            cmd->begin_render_pass(pass);
            cmd->end_render_pass();
            pass.colors[0] = {picture, rhi::LoadOp::clear, {0.9f, 0.45f, 0.1f, 1}};
            cmd->begin_render_pass(pass);
            cmd->end_render_pass();
            pass.colors[0] = {target, rhi::LoadOp::clear, {0, 0, 0, 1}};
            cmd->begin_render_pass(pass);
            cmd->end_render_pass();
            cmd->draw_ui(target, rhi::UiFrame{std::span<const rhi::UiDrawList>(lists, second ? 2u : 1u)});
            device->end_frame();
            device->wait_idle();
        }
        return device->read_texture(target);
    };
    const auto decode = [](u8 v) {
        const float c = static_cast<float>(v) / 255.0f;
        return c <= 0.04045f ? c / 12.92f : std::pow((c + 0.055f) / 1.055f, 2.4f);
    };
    const auto encode = [](float c) {
        c = std::clamp(c, 0.0f, 1.0f);
        return 255.0f * (c <= 0.0031308f ? c * 12.92f : 1.055f * std::pow(c, 1.0f / 2.4f) - 0.055f);
    };
    const std::vector<u8> plain = draw(0);
    GIANT_CHECK(plain.size() == static_cast<usize>(k_w) * k_h * 4);
    if (plain.size() != static_cast<usize>(k_w) * k_h * 4) return;
    // With no filter it is what was asked for: each flat tint its own bytes, the image its orange.
    for (u32 k = 0; k < 8; ++k) {
        const usize i = (static_cast<usize>(40) * k_w + k * 8 + 4) * 4;
        GIANT_CHECK(static_cast<u32>(plain[i]) == (tints[k] & 255u) && static_cast<u32>(plain[i + 1]) == ((tints[k] >> 8) & 255u) && static_cast<u32>(plain[i + 2]) == ((tints[k] >> 16) & 255u) && plain[i + 3] == 255);
    }
    {
        const usize i = (static_cast<usize>(40) * k_w + 72) * 4;
        GIANT_CHECK(std::abs(plain[i] - 230) <= 1 && std::abs(plain[i + 1] - 115) <= 1 && std::abs(plain[i + 2] - 26) <= 1);
    }
    // Bits that are no filter leave it as it was, to the bit: no kind (whatever the amount), a kind with no
    // amount, bits the list does not use.
    GIANT_CHECK(draw(255u << 8) == plain && draw(0xffff0000u) == plain && draw(0x000000fcu) == plain && draw(2u) == plain && draw(0x00ff0003u) == plain);
    for (u32 kind = 1; kind < k_colour_filter_count; ++kind) {
        for (const u32 amount : {255u, 128u, 26u}) {
            const u32 filter = kind | (amount << 8) | 0x00ab0000u; // (with bits the list does not use)
            const std::vector<u8> got = draw(filter);
            GIANT_CHECK(got.size() == plain.size());
            if (got.size() != plain.size()) return;
            // A list's filter is its own: the same sheet drawn over it by a list with none (the editor's panels
            // over a game's HUD) is as with no filter at all, and a filtered list over an unfiltered one is as
            // filtered. (Where the sheet is opaque: its top three quarters.)
            if (amount == 255u) {
                const usize opaque = static_cast<usize>(48) * k_w * 4;
                const std::vector<u8> under = draw(filter, 0u), over = draw(0u, filter);
                GIANT_CHECK(under.size() == plain.size() && over.size() == plain.size());
                if (under.size() != plain.size() || over.size() != plain.size()) return;
                GIANT_CHECK(std::equal(under.begin(), under.begin() + static_cast<std::ptrdiff_t>(opaque), plain.begin()));
                GIANT_CHECK(std::equal(over.begin(), over.begin() + static_cast<std::ptrdiff_t>(opaque), got.begin()));
            }
            // Every pixel: what colour_filtered makes of the colour drawn without the filter (as it was read
            // back, so half a step of rounding in what goes in: up to some 17 steps out where the curve is
            // steep, in the darkest of the blends, for under one pixel in a thousand).
            int worst = 0, changed = 0;
            usize far_off = 0, alpha_off = 0;
            for (u32 y = 0; y < 48; ++y) { // (the blend below is looked at apart)
                for (u32 x = 0; x < k_w; ++x) {
                    const usize i = (static_cast<usize>(y) * k_w + x) * 4;
                    const Vec3 shown{decode(plain[i]), decode(plain[i + 1]), decode(plain[i + 2])};
                    const Vec3 want = colour_filtered(shown, static_cast<ColourFilter>(kind), static_cast<float>(amount) / 255.0f);
                    const float wants[3] = {encode(want.x), encode(want.y), encode(want.z)};
                    int off = 0;
                    for (usize c = 0; c < 3; ++c) {
                        off = std::max(off, static_cast<int>(std::lround(std::fabs(static_cast<float>(got[i + c]) - wants[c]))));
                        changed += std::abs(static_cast<int>(got[i + c]) - static_cast<int>(plain[i + c])) > 8 ? 1 : 0;
                    }
                    alpha_off += got[i + 3] != plain[i + 3] ? 1u : 0u;
                    worst = std::max(worst, off);
                    far_off += off > 6 ? 1u : 0u;
                }
            }
            std::printf("    UI filter %s at %u/255: worst %d steps from colour_filtered over %u pixels, %zu over 6; %d channels changed by more than 8\n",
                        k_colour_filter_names[kind], amount, worst, k_w * 48, far_off, changed);
            GIANT_CHECK(worst <= 24 && far_off * 200 <= static_cast<usize>(k_w) * 48 && alpha_off == 0);
            // (And it does something: at full strength a good part of the sheet is another colour.)
            if (amount == 255u) GIANT_CHECK(changed > 1500);
            // The flat tints and the image, read at their middles: within two and a half steps. Grey and white are as they were.
            for (u32 k = 0; k < 11; ++k) {
                const u32 x = k < 8 ? k * 8 + 4 : (k < 10 ? 64 + (k - 8) * 16 + 8 : 8u);
                const u32 y = k < 10 ? 40u : 56u;
                const usize i = (static_cast<usize>(y) * k_w + x) * 4;
                const Vec3 shown{decode(plain[i]), decode(plain[i + 1]), decode(plain[i + 2])};
                const Vec3 want = colour_filtered(shown, static_cast<ColourFilter>(kind), static_cast<float>(amount) / 255.0f);
                const float wants[3] = {encode(want.x), encode(want.y), encode(want.z)};
                for (usize c = 0; c < 3; ++c) GIANT_CHECK(std::fabs(static_cast<float>(got[i + c]) - wants[c]) <= 2.5f);
                if (k == 3 || k == 4 || k == 6) {
                    for (usize c = 0; c < 3; ++c) GIANT_CHECK(std::abs(static_cast<int>(got[i + c]) - static_cast<int>(plain[i + c])) <= 1);
                }
            }
            // The half-clear red over the green: each is filtered as it is drawn and then blended as the UI
            // blends (in gamma space), so it is the blend of the two filtered colours.
            {
                const usize under = (static_cast<usize>(56) * k_w + 8) * 4, over = (static_cast<usize>(56) * k_w + 48) * 4;
                const Vec3 red = colour_filtered({decode(230), decode(30), decode(30)}, static_cast<ColourFilter>(kind), static_cast<float>(amount) / 255.0f);
                const float reds[3] = {encode(red.x), encode(red.y), encode(red.z)};
                const float a = 128.0f / 255.0f;
                for (usize c = 0; c < 3; ++c) {
                    GIANT_CHECK(std::fabs(static_cast<float>(got[over + c]) - (reds[c] * a + static_cast<float>(got[under + c]) * (1.0f - a))) <= 3.0f);
                }
            }
        }
    }
    device->destroy(white);
    device->destroy(picture);
    device->destroy(target);
    GIANT_CHECK(!device->device_lost() && device->validation_errors() == 0);
}

GIANT_TEST("render: depth of field is off by default; its sharp band, falloff and limits; bad numbers held") {
    RenderSettings s;
    GIANT_CHECK(!focus_look(s).on);
    s.depth_of_field = true;
    FocusLook look = focus_look(s); // focus 10, range 1, falloff 10, blur 0.5
    GIANT_CHECK(look.on && look.near_edge == 9.0f && look.far_edge == 11.0f && look.near_falloff == 9.0f && look.far_falloff == 10.0f);
    GIANT_CHECK(std::abs(look.radius - 0.0075f) < 1e-7f);
    GIANT_CHECK(focus_blur(look, 10.0f) == 0.0f && focus_blur(look, 9.0f) == 0.0f && focus_blur(look, 11.0f) == 0.0f);
    GIANT_CHECK(std::abs(focus_blur(look, 16.0f) - 0.5f) < 1e-6f && focus_blur(look, 21.0f) == 1.0f && focus_blur(look, 1e30f) == 1.0f);
    GIANT_CHECK(std::abs(focus_blur(look, 4.5f) - 0.5f) < 1e-6f && focus_blur(look, 0.0f) == 1.0f && focus_blur(look, NAN) == 0.0f);
    // No blur: off. A range past the focus: sharp from the camera on. Bad numbers: their defaults or limits.
    s.dof_blur = 0.0f;
    GIANT_CHECK(!focus_look(s).on);
    s.dof_blur = 1.0f;
    s.dof_range = 50.0f;
    look = focus_look(s);
    GIANT_CHECK(look.on && look.near_edge == 0.0f && look.near_falloff == 0.01f && focus_blur(look, 0.0f) == 0.0f);
    s.dof_focus = NAN;
    s.dof_range = -4.0f;
    s.dof_falloff = 0.0f;
    s.dof_blur = 9.0f;
    look = focus_look(s);
    GIANT_CHECK(look.on && look.near_edge == 10.0f && look.far_edge == 10.0f && look.far_falloff == 0.01f &&
                std::abs(look.radius - 0.015f) < 1e-7f);
    s.dof_blur = NAN;
    GIANT_CHECK(!focus_look(s).on);
}

namespace {
// An HDR10 pixel (rgb10a2_unorm, PQ) back to nits, its three channels.
std::array<float, 3> hdr10_nits(const std::vector<u8>& image, u32 width, u32 x, u32 y) {
    const usize i = (static_cast<usize>(y) * width + x) * 4;
    if (image.size() < i + 4) {
        return {0.0f, 0.0f, 0.0f};
    }
    u32 v = 0;
    std::memcpy(&v, image.data() + i, 4);
    std::array<float, 3> out{};
    for (u32 c = 0; c < 3; ++c) {
        const float e = static_cast<float>((v >> (10u * c)) & 1023u) / 1023.0f;
        const float p = std::pow(e, 1.0f / 78.84375f);
        const float y_ = std::pow(std::max(p - 0.8359375f, 0.0f) / (18.8515625f - 18.6875f * p), 1.0f / 0.1593017578125f);
        out[c] = y_ * 10000.0f;
    }
    return out;
}
} // namespace

GIANT_TEST("render: d3d12 a UI list's colour-blind filter on an HDR10 target: the filtered colour as light at the paper white") {
    rhi::DeviceDesc desc;
    desc.backend = rhi::Backend::d3d12;
    desc.software_adapter = true;
    desc.debug_layer = true;
    const std::unique_ptr<rhi::Device> device = rhi::create_device(desc);
    if (device == nullptr) {
        return; // not on Windows
    }
    rhi::TextureDesc t;
    t.width = 4;
    t.height = 4;
    t.format = rhi::Format::rgba8_unorm;
    t.usage = rhi::TextureUsage::render_target | rhi::TextureUsage::sampled;
    const rhi::TextureHandle white = device->create_texture(t);
    constexpr u32 k_tints = 6, k_w = k_tints * 8, k_h = 8;
    t.width = k_w;
    t.height = k_h;
    t.format = rhi::Format::rgb10a2_unorm;
    t.usage = rhi::TextureUsage::render_target;
    const rhi::TextureHandle target = device->create_texture(t);
    const u8 tints[k_tints][3] = {{220, 40, 40}, {40, 200, 60}, {40, 60, 230}, {128, 128, 128}, {255, 255, 255}, {230, 200, 40}};
    std::vector<rhi::UiVertex> vertices;
    std::vector<u32> indices;
    std::vector<rhi::UiDrawCommand> commands;
    for (u32 k = 0; k < k_tints; ++k) {
        const u32 c = static_cast<u32>(tints[k][0]) | (static_cast<u32>(tints[k][1]) << 8) | (static_cast<u32>(tints[k][2]) << 16) | (255u << 24);
        const float x0 = static_cast<float>(k * 8), x1 = x0 + 8.0f;
        const u32 base = static_cast<u32>(vertices.size());
        vertices.push_back({x0, 0.0f, 0.0f, 0.0f, c});
        vertices.push_back({x1, 0.0f, 1.0f, 0.0f, c});
        vertices.push_back({x1, 8.0f, 1.0f, 1.0f, c});
        vertices.push_back({x0, 8.0f, 0.0f, 1.0f, c});
        rhi::UiDrawCommand cmd;
        cmd.first_index = static_cast<u32>(indices.size());
        cmd.index_count = 6;
        cmd.clip_max_x = 1e9f;
        cmd.clip_max_y = 1e9f;
        cmd.texture = rhi::ui_texture_id(white);
        for (const u32 i : {0u, 1u, 2u, 0u, 2u, 3u}) indices.push_back(base + i);
        commands.push_back(cmd);
    }
    constexpr float k_paper = 200.0f;
    const auto draw = [&](u32 filter) {
        const rhi::UiDrawList list{vertices, indices, commands, filter};
        rhi::UiFrame ui{std::span<const rhi::UiDrawList>(&list, 1)};
        ui.paper_white_nits = k_paper;
        for (int i = 0; i < 2; ++i) {
            rhi::CommandList* cmd = device->begin_frame(nullptr);
            GIANT_CHECK(cmd != nullptr);
            if (cmd == nullptr) break;
            rhi::RenderPassDesc pass;
            pass.colors[0] = {white, rhi::LoadOp::clear, {1, 1, 1, 1}};
            cmd->begin_render_pass(pass);
            cmd->end_render_pass();
            pass.colors[0] = {target, rhi::LoadOp::clear, {0, 0, 0, 1}};
            cmd->begin_render_pass(pass);
            cmd->end_render_pass();
            cmd->draw_ui(target, ui);
            device->end_frame();
            device->wait_idle();
        }
        return device->read_texture(target);
    };
    const auto decode = [](u8 v) {
        const float c = static_cast<float>(v) / 255.0f;
        return c <= 0.04045f ? c / 12.92f : std::pow((c + 0.055f) / 1.055f, 2.4f);
    };
    // What the target should hold, nits a channel: the colour as light, filtered, in BT.2020, at the paper white.
    const auto wanted = [&](u32 k, u32 kind, float amount) {
        const Vec3 c = colour_filtered({decode(tints[k][0]), decode(tints[k][1]), decode(tints[k][2])}, static_cast<ColourFilter>(kind), amount);
        return std::array<float, 3>{k_paper * (0.6274040f * c.x + 0.3292820f * c.y + 0.0433136f * c.z), k_paper * (0.0690970f * c.x + 0.9195400f * c.y + 0.0113612f * c.z),
                                    k_paper * (0.0163916f * c.x + 0.0880132f * c.y + 0.8955950f * c.z)};
    };
    const std::vector<u8> plain = draw(0);
    GIANT_CHECK(plain.size() == static_cast<usize>(k_w) * k_h * 4);
    if (plain.size() != static_cast<usize>(k_w) * k_h * 4) return;
    GIANT_CHECK(draw(255u << 8) == plain && draw(2u) == plain);
    for (u32 kind = 0; kind < k_colour_filter_count; ++kind) {
        for (const u32 amount : {255u, 128u}) {
            if (kind == 0 && amount != 255u) continue;
            const std::vector<u8> got = kind == 0 ? plain : draw(kind | (amount << 8));
            GIANT_CHECK(got.size() == plain.size());
            if (got.size() != plain.size()) return;
            float worst = 0.0f;
            for (u32 k = 0; k < k_tints; ++k) {
                const std::array<float, 3> nits = hdr10_nits(got, k_w, k * 8 + 4, 4);
                const std::array<float, 3> want = wanted(k, kind, static_cast<float>(amount) / 255.0f);
                for (usize c = 0; c < 3; ++c) {
                    // (Ten bits of PQ: a step is about 1% of the light there; dark channels to within a nit.)
                    const float off = std::fabs(nits[c] - want[c]);
                    worst = std::max(worst, off / (0.04f * want[c] + 1.0f));
                    GIANT_CHECK(off <= 0.04f * want[c] + 1.0f);
                }
                // Grey and white are as they were.
                if (kind != 0 && (k == 3 || k == 4)) {
                    const usize i = (static_cast<usize>(4) * k_w + k * 8 + 4) * 4;
                    u32 a = 0, b = 0;
                    std::memcpy(&a, got.data() + i, 4);
                    std::memcpy(&b, plain.data() + i, 4);
                    for (u32 c = 0; c < 3; ++c) GIANT_CHECK(std::abs(static_cast<int>((a >> (10u * c)) & 1023u) - static_cast<int>((b >> (10u * c)) & 1023u)) <= 2);
                }
            }
            std::printf("    UI filter %s at %u/255 into HDR10: worst %.2f of what is allowed\n", k_colour_filter_names[kind], amount, static_cast<double>(worst));
        }
    }
    // (And it does something: red is another colour for a protanope.)
    const std::array<float, 3> red = hdr10_nits(plain, k_w, 4, 4), red_seen = hdr10_nits(draw(1u | (255u << 8)), k_w, 4, 4);
    GIANT_CHECK(red_seen[1] > red[1] * 1.3f + 1.0f);
    device->destroy(white);
    device->destroy(target);
    GIANT_CHECK(!device->device_lost() && device->validation_errors() == 0);
}

GIANT_TEST("render: d3d12 HDR10 output keeps the SDR picture's middle and carries highlights past paper white") {
    WarpScene w;
    if (!w.make()) {
        return; // not on Windows
    }
    // The bloom test's scene: a grey ground and a blazing white ball.
    std::vector<Instance> instances(2);
    instances[0].mesh = w.renderer->builtin(BuiltinMesh::plane);
    instances[0].scale = {200.0f, 1.0f, 200.0f};
    instances[0].always_mesh = true;
    instances[0].material = 0;
    instances[1].mesh = w.renderer->builtin(BuiltinMesh::sphere);
    instances[1].position = {0.0, 0.5, 0.0};
    instances[1].scale = {1.0f, 1.0f, 1.0f};
    instances[1].always_mesh = true;
    instances[1].material = 1;
    std::vector<Material> materials(2);
    materials[0].base_color = {0.5f, 0.5f, 0.5f};
    materials[0].roughness = 0.9f;
    materials[1].base_color = {0.0f, 0.0f, 0.0f};
    materials[1].emissive = {200.0f, 200.0f, 200.0f};
    FrameInput frame = measured_frame();
    frame.view.position = {0.0, 10.0, 0.0};
    frame.view.orientation = quat_from_axis_angle({1.0f, 0.0f, 0.0f}, -k_pi * 0.5f);
    frame.instances = instances;
    frame.materials = materials;
    frame.lighting.sun_direction = {0.0f, 1.0f, 0.0f};
    frame.lighting.sun_light = {0.0f, 0.0f, 0.0f};
    frame.lighting.sky_light = {0.3f, 0.3f, 0.3f};
    frame.lighting.ground_light = {0.0f, 0.0f, 0.0f};
    frame.settings.gi = false;
    frame.settings.voxel_world = false;
    frame.settings.shadows = false;
    frame.settings.reflections = false;
    frame.settings.auto_exposure = false;
    frame.settings.bloom = false;
    frame.settings.antialiasing = true; // SMAA into the HDR10 target too
    const auto sdr = w.draw(frame, 2);
    GIANT_CHECK(!w.renderer->last_stats().hdr);
    const u32 cx = WarpScene::k_w / 2, cy = WarpScene::k_h / 2;
    const auto ground_sdr = WarpScene::px(sdr, 2, 2);
    // The same into an HDR10 target: paper white 200 nits, the peak 1000.
    rhi::TextureDesc t;
    t.width = WarpScene::k_w;
    t.height = WarpScene::k_h;
    t.format = rhi::Format::rgb10a2_unorm;
    t.usage = rhi::TextureUsage::render_target;
    w.target = w.device->create_texture(t);
    GIANT_CHECK(w.target.valid());
    frame.settings.hdr_paper_white_nits = 200.0f;
    frame.display_peak_nits = 1000.0f;
    const auto hdr = w.draw(frame, 2);
    const RenderStats& stats = w.renderer->last_stats();
    GIANT_CHECK(stats.hdr && stats.hdr_peak_nits == 1000.0f && stats.hdr_paper_white_nits == 200.0f);
    const auto ground = hdr10_nits(hdr, WarpScene::k_w, 2, 2);
    const auto ball = hdr10_nits(hdr, WarpScene::k_w, cx, cy);
    // The SDR ground's sRGB byte as light, times the paper white.
    const float sdr_linear = std::pow((static_cast<float>(ground_sdr[1]) / 255.0f + 0.055f) / 1.055f, 2.4f);
    std::printf("HDR10: ground %.1f %.1f %.1f nits (SDR %d: %.1f), ball %.0f nits\n", ground[0], ground[1], ground[2],
                ground_sdr[1], sdr_linear * 200.0f, ball[1]);
    GIANT_CHECK(std::abs(ground[1] - sdr_linear * 200.0f) < 0.08f * sdr_linear * 200.0f + 1.0f); // the middle kept
    GIANT_CHECK(std::abs(ground[0] - ground[1]) < 0.03f * ground[1] + 0.5f &&
                std::abs(ground[2] - ground[1]) < 0.03f * ground[1] + 0.5f); // grey kept grey
    GIANT_CHECK(ball[1] > 400.0f && ball[1] <= 1000.0f * 1.02f); // past paper white, held under the peak
    // A peak set by hand wins over the screen's.
    frame.settings.hdr_peak_nits = 600.0f;
    const auto ball600 = hdr10_nits(w.draw(frame, 2), WarpScene::k_w, cx, cy);
    GIANT_CHECK(ball600[1] > 300.0f && ball600[1] <= 600.0f * 1.02f && w.renderer->last_stats().hdr_peak_nits == 600.0f);
    frame.settings.hdr_peak_nits = 0.0f;
    // Supersampling averages the light, not the PQ code: the ground stays as bright.
    frame.settings.supersampling = 2.0f;
    const auto ground_super = hdr10_nits(w.draw(frame, 2), WarpScene::k_w, 2, 2);
    std::printf("HDR10 supersampled: ground %.1f nits\n", ground_super[1]);
    GIANT_CHECK(std::abs(ground_super[1] - ground[1]) < 0.05f * ground[1] + 1.0f);
    frame.settings.supersampling = 1.0f;
    // A coloured highlight keeps its hue: a red lamp stays red, not pink.
    materials[1].emissive = {200.0f, 40.0f, 10.0f};
    const auto red = hdr10_nits(w.draw(frame, 2), WarpScene::k_w, cx, cy);
    std::printf("HDR10 red ball: %.0f %.0f %.0f nits\n", red[0], red[1], red[2]);
    GIANT_CHECK(red[0] > 400.0f && red[0] > 2.0f * red[1] && red[1] > red[2]);
    materials[1].emissive = {200.0f, 200.0f, 200.0f};
    // The exposure check and the voxel view (debug views) draw into it without trouble.
    frame.settings.tone_mapper = ToneMapper::exposure_bands;
    w.draw(frame, 1);
    frame.settings.tone_mapper = ToneMapper::pbr_neutral;
    frame.settings.voxel_world = true;
    frame.settings.debug_view = DebugView::voxels;
    w.draw(frame, 2);
    GIANT_CHECK(w.renderer->last_stats().hdr);
    GIANT_CHECK(!w.device->device_lost());
    GIANT_CHECK(w.device->validation_errors() == 0);
}

GIANT_TEST("render: d3d12 night vision greys the moon's and the night sky's light, not a day's shade or a lamp's") {
    WarpScene w;
    if (!w.make()) {
        return; // not on Windows
    }
    // A green field seen from above, exposed up a long way.
    std::vector<Instance> instances(1);
    instances[0].mesh = w.renderer->builtin(BuiltinMesh::plane);
    instances[0].scale = {200.0f, 1.0f, 200.0f};
    instances[0].always_mesh = true;
    instances[0].material = 0;
    std::vector<Material> materials(1);
    materials[0].base_color = {0.1f, 0.6f, 0.1f};
    materials[0].roughness = 0.9f;
    FrameInput frame = measured_frame();
    frame.view.position = {0.0, 10.0, 0.0};
    frame.view.orientation = quat_from_axis_angle({1.0f, 0.0f, 0.0f}, -k_pi * 0.5f);
    frame.instances = instances;
    frame.materials = materials;
    frame.lighting.ground_light = {0.0f, 0.0f, 0.0f};
    frame.settings.gi = false;
    frame.settings.voxel_world = false;
    frame.settings.shadows = false;
    frame.settings.antialiasing = false;
    frame.settings.reflections = false;
    frame.settings.auto_exposure = false;
    frame.settings.bloom = false;
    const u32 cx = WarpScene::k_w / 2, cy = WarpScene::k_h / 2;
    const auto shot = [&](float night, std::span<const LocalLight> lamps = {}) {
        frame.settings.night_vision = night;
        frame.lights = lamps;
        return WarpScene::px(w.draw(frame, 2), cx, cy);
    };
    // Night: the moon overhead (full moonlight) and the night sky's light.
    frame.lighting.sun_direction = {0.0f, 1.0f, 0.0f};
    frame.lighting.sun_light = {0.058f, 0.063f, 0.075f};
    frame.lighting.sky_light = {0.003f, 0.006f, 0.012f};
    frame.lighting.exposure = 12.0f;
    const auto moon = shot(1.0f);
    const auto moon_off = shot(0.0f);
    // Day, in shade: the sun from under the horizon of the field's face, the sky about as dim on it.
    frame.lighting.sun_direction = {0.0f, -1.0f, 0.0f};
    frame.lighting.sun_light = {3.0f, 3.0f, 3.0f};
    frame.lighting.sky_light = {0.15f, 0.25f, 0.45f};
    frame.lighting.exposure = 1.5f;
    const auto shade = shot(1.0f);
    const auto shade_off = shot(0.0f);
    // Night, a warm lamp over the field: its pool keeps its colour.
    frame.lighting.sun_direction = {0.0f, -1.0f, 0.0f};
    frame.lighting.sun_light = {0.0f, 0.0f, 0.0f};
    frame.lighting.sky_light = {0.0f, 0.0f, 0.0f}; // (a moonless, starless night: the lamp's light alone)
    frame.lighting.exposure = 12.0f;
    std::vector<LocalLight> lamp(1);
    lamp[0].position = {0.0, 3.0, 0.0};
    lamp[0].color = {1.0f, 0.7f, 0.4f};
    lamp[0].intensity = 0.4f;
    lamp[0].range = 12.0f;
    const auto lamplit = shot(1.0f, lamp);
    const auto lamplit_off = shot(0.0f, lamp);
    frame.lights = {};
    std::printf("night vision: moon %d %d %d (off %d %d %d), day shade %d %d %d (off %d %d %d), lamp %d %d %d (off %d %d %d)\n",
                moon[0], moon[1], moon[2], moon_off[0], moon_off[1], moon_off[2], shade[0], shade[1], shade[2],
                shade_off[0], shade_off[1], shade_off[2], lamplit[0], lamplit[1], lamplit[2], lamplit_off[0],
                lamplit_off[1], lamplit_off[2]);
    GIANT_CHECK(moon_off[1] > moon_off[0] + 30);                          // off: green under the moon
    GIANT_CHECK(moon[1] - moon[0] < (moon_off[1] - moon_off[0]) / 2);    // on: most of it gone
    GIANT_CHECK(moon[2] >= moon[0]);                                      // to a cool grey
    GIANT_CHECK(std::abs(moon[1] - moon_off[1]) < moon_off[1] / 2 + 10); // about as bright
    for (usize c = 0; c < 3; ++c) {
        GIANT_CHECK(shade[c] == shade_off[c]); // a day's shade untouched
        GIANT_CHECK(std::abs(lamplit[c] - lamplit_off[c]) <= 8); // the lamp's light keeps its colour
    }
    GIANT_CHECK(lamplit[0] > lamplit[2] + 20); // (and it is warm)
    GIANT_CHECK(!w.device->device_lost());
    GIANT_CHECK(w.device->validation_errors() == 0);
}

namespace {

// A 4x4 block of one colour per 4x4 texels, as D3D lays them out.
std::vector<u8> solid_bc1(u16 rgb565) {
    return {static_cast<u8>(rgb565 & 0xFF), static_cast<u8>(rgb565 >> 8), static_cast<u8>(rgb565 & 0xFF),
            static_cast<u8>(rgb565 >> 8), 0, 0, 0, 0};
}
std::vector<u8> solid_bc4(u8 value) { return {value, value, 0, 0, 0, 0, 0, 0}; }

} // namespace

GIANT_TEST("render: textures for materials are added, refused, removed and reused") {
    rhi::DeviceDesc desc;
    desc.backend = rhi::Backend::null;
    auto device = rhi::create_device(desc);
    auto renderer = Renderer::create(*device);
    GIANT_CHECK(renderer != nullptr);
    if (renderer == nullptr) return;

    const std::vector<u8> block = solid_bc1(0xF800);
    const TextureId red = renderer->add_texture(material_desc(4, 4, rhi::Format::bc1_srgb), block);
    GIANT_CHECK(red != k_no_texture);
    GIANT_CHECK(renderer->texture(red) != nullptr && renderer->texture(red)->format == rhi::Format::bc1_srgb);
    // Refused: no contents for a compressed texture, contents that do not
    // fit, an array, a render target, a size rhi refuses.
    GIANT_CHECK(renderer->add_texture(material_desc(4, 4, rhi::Format::bc1_srgb), {}) == k_no_texture);
    GIANT_CHECK(renderer->add_texture(material_desc(8, 4, rhi::Format::bc1_srgb), block) == k_no_texture);
    rhi::TextureDesc array = material_desc(4, 4, rhi::Format::bc1_srgb);
    array.array = true;
    GIANT_CHECK(renderer->add_texture(array, block) == k_no_texture);
    rhi::TextureDesc target = material_desc(4, 4, rhi::Format::rgba8_srgb);
    target.usage = rhi::TextureUsage::render_target;
    GIANT_CHECK(renderer->add_texture(target, {}) == k_no_texture);
    GIANT_CHECK(renderer->add_texture(material_desc(6, 4, rhi::Format::bc4_unorm), solid_bc4(9)) == k_no_texture);
    const std::vector<u8> plain(16 * 4, 200);
    const TextureId rgba = renderer->add_texture(material_desc(4, 4, rhi::Format::rgba8_srgb), plain);
    GIANT_CHECK(rgba != k_no_texture && rgba != red);

    // Materials using a live, a removed and an unknown texture all draw.
    rhi::TextureDesc t;
    t.width = 64;
    t.height = 64;
    t.format = rhi::Format::rgba8_srgb;
    t.usage = rhi::TextureUsage::render_target;
    const rhi::TextureHandle image = device->create_texture(t);
    std::vector<Material> materials(3);
    materials[0].base_color_texture = red;
    materials[0].normal_texture = rgba;
    materials[1].roughness_metal_texture = rgba;
    materials[1].occlusion_texture = 12345;
    std::vector<Instance> instances(3);
    for (u32 i = 0; i < 3; ++i) {
        instances[i].mesh = renderer->builtin(BuiltinMesh::cube);
        instances[i].position = {static_cast<double>(i) * 1.5 - 1.5, 0.0, -4.0};
        instances[i].material = i;
    }
    FrameInput frame = measured_frame();
    frame.instances = instances;
    frame.materials = materials;
    const auto draw = [&] {
        rhi::CommandList* cmd = device->begin_frame(nullptr);
        GIANT_CHECK(cmd != nullptr);
        if (cmd == nullptr) return;
        renderer->render(*cmd, image, frame);
        device->end_frame();
    };
    draw();
    renderer->remove_texture(red);
    GIANT_CHECK(renderer->texture(red) == nullptr);
    renderer->remove_texture(red); // again: ignored
    renderer->remove_texture(k_no_texture);
    draw(); // material 0 now has no base colour texture
    // The removed slot is handed out again.
    // The slot is handed out again under a new id: the old one stays dead.
    const TextureId again = renderer->add_texture(material_desc(4, 4, rhi::Format::bc4_unorm), solid_bc4(64));
    GIANT_CHECK(again != k_no_texture && again != red);
    GIANT_CHECK((again & 0xFFFFFu) == (red & 0xFFFFFu));
    GIANT_CHECK(renderer->texture(red) == nullptr && renderer->texture(again) != nullptr);
    renderer->remove_texture(red); // the old id does not remove the new texture
    GIANT_CHECK(renderer->texture(again) != nullptr);
    // A texture in the wrong colour space is left out (logged once): a
    // linear one as base colour, an sRGB one as a normal map.
    materials[2].base_color_texture = again;
    materials[2].normal_texture = rgba;
    draw();
    GIANT_CHECK(renderer->texture(12345) == nullptr && renderer->texture(k_no_texture) == nullptr);
    device->destroy(image);
}

GIANT_TEST("render: streamed textures change levels under a budget, oldest first, and report where they stand") {
    rhi::DeviceDesc desc;
    desc.backend = rhi::Backend::null;
    auto device = rhi::create_device(desc);
    RendererDesc rd;
    rd.texture_stream_bytes_per_frame = 64; // two rows of the top level a frame
    rd.texture_changes_per_frame = 1;
    auto renderer = Renderer::create(*device, rd);
    GIANT_CHECK(renderer != nullptr);
    if (renderer == nullptr) return;

    // Sizes: 8x8 rgba8 with 4 levels (256, 64, 16, 4 bytes).
    rhi::TextureDesc d = material_desc(8, 8, rhi::Format::rgba8_unorm);
    d.mips = 4;
    GIANT_CHECK(texture_from_mip(d, 2).width == 2 && texture_from_mip(d, 2).mips == 2);
    GIANT_CHECK(texture_from_mip(d, 9).width == 1 && texture_from_mip(d, 9).mips == 1);
    GIANT_CHECK(coarsest_first_mip(d) == 3);
    rhi::TextureDesc bc = material_desc(16, 16, rhi::Format::bc7_unorm);
    bc.mips = 5;
    GIANT_CHECK(coarsest_first_mip(bc) == 2); // 4x4: whole blocks
    bc.width = 24;                             // 24, 12, 6: level 2 is not whole blocks
    bc.mips = 4;
    GIANT_CHECK(coarsest_first_mip(bc) == 1);
    std::vector<u8> contents(rhi::texture_bytes(d));
    for (usize i = 0; i < contents.size(); ++i) contents[i] = static_cast<u8>(i);
    const std::span<const u8> all(contents);
    {
        // Refused: past the coarsest level, contents not of the levels given.
        GIANT_CHECK(renderer->add_texture(d, all.subspan(320), 4) == k_no_texture);
        GIANT_CHECK(renderer->add_texture(d, all, 2) == k_no_texture);
        GIANT_CHECK(renderer->add_texture(d, {}, 2) == k_no_texture);
    }
    const TextureId a = renderer->add_texture(d, all.subspan(320), 2); // 2x2 and 1x1
    const TextureId b = renderer->add_texture(d, all.subspan(256), 1);
    GIANT_CHECK(a != k_no_texture && b != k_no_texture);
    GIANT_CHECK(renderer->texture(a) != nullptr && renderer->texture(a)->width == 8 && renderer->texture(a)->mips == 4);
    std::optional<TextureResidency> r = renderer->texture_residency(a);
    GIANT_CHECK(r && r->first_mip == 2 && r->target_mip == 2 && r->bytes == 20 &&
                r->wanted_mip == TextureResidency::k_not_seen);

    // Refused changes: not finer, the wrong size, an unknown id, trims
    // past the coarsest level.
    GIANT_CHECK(!renderer->stream_texture(a, 2, {}));
    GIANT_CHECK(!renderer->stream_texture(a, 0, std::vector<u8>(100)));
    GIANT_CHECK(!renderer->stream_texture(12345, 0, {}));
    GIANT_CHECK(!renderer->trim_texture(a, 4) && !renderer->trim_texture(a, 1) && !renderer->trim_texture(777, 3));

    rhi::TextureDesc t;
    t.width = 32;
    t.height = 32;
    t.format = rhi::Format::rgba8_srgb;
    t.usage = rhi::TextureUsage::render_target;
    const rhi::TextureHandle image = device->create_texture(t);
    std::vector<Material> materials(2);
    materials[0].base_color_texture = k_no_texture;
    materials[0].roughness_metal_texture = a;
    materials[1].occlusion_texture = b;
    FrameInput frame = measured_frame();
    frame.materials = materials;
    const auto draw = [&] {
        rhi::CommandList* cmd = device->begin_frame(nullptr);
        GIANT_CHECK(cmd != nullptr);
        if (cmd == nullptr) return RenderStats{};
        renderer->render(*cmd, image, frame);
        device->end_frame();
        return renderer->last_stats();
    };
    RenderStats st = draw();
    GIANT_CHECK(st.textures == 2 && st.texture_bytes == 20 + 84 && st.textures_changing == 0);

    // a: levels 0 and 1 (320 bytes) at 64 a frame; b, queued after it,
    // waits. The top level's rows are 32 bytes, level 1's 16.
    GIANT_CHECK(renderer->stream_texture(a, 0, std::vector<u8>(contents.begin(), contents.begin() + 320)));
    GIANT_CHECK(renderer->stream_texture(b, 0, std::vector<u8>(contents.begin(), contents.begin() + 256)));
    r = renderer->texture_residency(a);
    GIANT_CHECK(r && r->first_mip == 2 && r->target_mip == 0);
    u32 frames = 0;
    u64 most = 0;
    while (renderer->texture_residency(a)->first_mip != 0 && frames < 20) {
        st = draw();
        most = std::max(most, st.texture_stream_bytes);
        ++frames;
        GIANT_CHECK(renderer->texture_residency(b)->first_mip == 1 || renderer->texture_residency(a)->first_mip == 0);
    }
    GIANT_CHECK(frames == 5 && most == 64); // 320 / 64
    r = renderer->texture_residency(a);
    GIANT_CHECK(r && r->first_mip == 0 && r->target_mip == 0 && r->bytes == 340);
    for (u32 i = 0; i < 10 && renderer->texture_residency(b)->first_mip != 0; ++i) draw();
    GIANT_CHECK(renderer->texture_residency(b)->first_mip == 0 && renderer->last_stats().texture_bytes == 680);

    // A ground layer's height image is wanted from the frame the layer names it, read or not (a
    // caller waits for it to be sharp before it has it read: unwanted until read, it never got
    // there), at 1024 texels a side: the whole of an image this small. Once no layer names it, it
    // is wanted no more.
    {
        const TextureId h = renderer->add_texture(d, all.subspan(320), 2);
        GIANT_CHECK(h != k_no_texture && renderer->texture_residency(h)->wanted_mip == TextureResidency::k_not_seen);
        std::vector<TerrainLayer> ground(1);
        ground[0].height_texture = h;
        ground[0].height_read = false;
        frame.terrain_layers = ground;
        for (u32 i = 0; i < 40 && renderer->texture_residency(h)->wanted_mip != 0; ++i) draw();
        GIANT_CHECK(renderer->texture_residency(h)->wanted_mip == 0);
        ground[0].height_read = true;
        frame.terrain_layers = ground;
        for (u32 i = 0; i < 4; ++i) draw();
        GIANT_CHECK(renderer->texture_residency(h)->wanted_mip == 0);
        frame.terrain_layers = {};
        for (u32 i = 0; i < 80 && renderer->texture_residency(h)->wanted_mip == 0; ++i) draw();
        GIANT_CHECK(renderer->texture_residency(h)->wanted_mip == TextureResidency::k_not_seen);
        renderer->remove_texture(h);
        draw();
    }

    // A trim waits for the next render(), then copies (no upload).
    GIANT_CHECK(renderer->trim_texture(a, 3));
    GIANT_CHECK(renderer->texture_residency(a)->first_mip == 0 && renderer->texture_residency(a)->target_mip == 3);
    st = draw();
    GIANT_CHECK(renderer->texture_residency(a)->first_mip == 3 && renderer->texture_residency(a)->bytes == 4);
    GIANT_CHECK(st.texture_stream_bytes == 0 && st.texture_bytes == 340 + 4);
    // A change given up: a stream replaced by a trim to where it is.
    GIANT_CHECK(renderer->stream_texture(a, 1, std::vector<u8>(contents.begin() + 256, contents.begin() + 336)));
    draw(); // under way: 64 of 80 bytes
    GIANT_CHECK(renderer->texture_residency(a)->first_mip == 3 && renderer->texture_residency(a)->target_mip == 1);
    GIANT_CHECK(renderer->trim_texture(a, 3));
    GIANT_CHECK(renderer->texture_residency(a)->target_mip == 3);
    st = draw();
    GIANT_CHECK(renderer->texture_residency(a)->first_mip == 3 && st.texture_stream_bytes == 0 &&
                st.textures_changing == 0);
    // A texture removed mid-change; its slot's next texture starts clean.
    GIANT_CHECK(renderer->stream_texture(a, 0, std::vector<u8>(contents.begin(), contents.begin() + 336)));
    draw();
    renderer->remove_texture(a);
    GIANT_CHECK(!renderer->texture_residency(a));
    const TextureId c = renderer->add_texture(d, all.subspan(320), 2);
    GIANT_CHECK((c & 0xFFFFFu) == (a & 0xFFFFFu));
    st = draw();
    GIANT_CHECK(renderer->texture_residency(c)->first_mip == 2 && st.texture_stream_bytes == 0);
    GIANT_CHECK(st.texture_bytes == 20 + 340);

    // Past the materials the GPU is asked about, a textured material's
    // textures count as wanting their finest level.
    std::vector<Material> many(65537);
    many.back().base_color_texture = c;
    frame.materials = many;
    draw();
    GIANT_CHECK(renderer->texture_residency(c)->wanted_mip == 0);
    GIANT_CHECK(renderer->texture_residency(b)->wanted_mip == TextureResidency::k_not_seen); // (the null GPU asks nothing)
    // Unused for two windows (64 frames), it is not wanted.
    frame.materials = materials;
    for (int i = 0; i < 70; ++i) draw();
    GIANT_CHECK(renderer->texture_residency(c)->wanted_mip == TextureResidency::k_not_seen);
    device->destroy(image);
}

#if GIANT_RHI_HAS_D3D12
GIANT_TEST("render: d3d12 materials sample colour, normal and occlusion textures") {
    rhi::DeviceDesc desc;
    desc.backend = rhi::Backend::d3d12;
    desc.software_adapter = true;
    desc.debug_layer = true;
    auto device = rhi::create_device(desc);
    GIANT_CHECK(device != nullptr);
    if (device == nullptr) return;
    auto renderer = Renderer::create(*device);
    GIANT_CHECK(renderer != nullptr);
    if (renderer == nullptr) return;
    constexpr u32 k_w = 96, k_h = 64;
    rhi::TextureDesc target_desc;
    target_desc.width = k_w;
    target_desc.height = k_h;
    target_desc.format = rhi::Format::rgba8_srgb;
    target_desc.usage = rhi::TextureUsage::render_target;
    const rhi::TextureHandle target = device->create_texture(target_desc);

    const auto bc1_blocks = [](std::initializer_list<u16> colours) {
        std::vector<u8> out;
        for (const u16 c : colours) {
            const auto b = solid_bc1(c);
            out.insert(out.end(), b.begin(), b.end());
        }
        return out;
    };
    // 8x8 BC1: red on the left half (u < 0.5), blue on the right.
    const TextureId colour = renderer->add_texture(material_desc(8, 8, rhi::Format::bc1_srgb),
                                                   bc1_blocks({0xF800, 0x001F, 0xF800, 0x001F}));
    // 16x16 with 3 mips: red, then green, then blue.
    rhi::TextureDesc mipped_desc = material_desc(16, 16, rhi::Format::bc1_srgb);
    mipped_desc.mips = 3;
    std::vector<u8> mipped = bc1_blocks({0xF800, 0xF800, 0xF800, 0xF800, 0xF800, 0xF800, 0xF800, 0xF800, 0xF800,
                                         0xF800, 0xF800, 0xF800, 0xF800, 0xF800, 0xF800, 0xF800, // 16x16
                                         0x07E0, 0x07E0, 0x07E0, 0x07E0,                         // 8x8
                                         0x001F});                                               // 4x4
    const TextureId levels = renderer->add_texture(mipped_desc, mipped);
    // Normal maps: tilted 45 degrees toward +u, -u and +v-up (green).
    const auto bc5 = [](u8 x, u8 y) {
        return std::vector<u8>{x, x, 0, 0, 0, 0, 0, 0, y, y, 0, 0, 0, 0, 0, 0};
    };
    const TextureId toward = renderer->add_texture(material_desc(4, 4, rhi::Format::bc5_unorm), bc5(217, 128));
    const TextureId away = renderer->add_texture(material_desc(4, 4, rhi::Format::bc5_unorm), bc5(38, 128));
    const TextureId up = renderer->add_texture(material_desc(4, 4, rhi::Format::bc5_unorm), bc5(128, 217));
    const TextureId dim = renderer->add_texture(material_desc(4, 4, rhi::Format::bc4_unorm), solid_bc4(64));
    GIANT_CHECK(colour != k_no_texture && levels != k_no_texture && toward != k_no_texture &&
                away != k_no_texture && up != k_no_texture && dim != k_no_texture);

    // A 2 m plane turned to face the camera: +u to the right, the image's
    // top (+v up the image) up.
    const DVec3 camera{1000.0, 5.0, -2000.0};
    std::vector<Instance> instances(1);
    instances[0].mesh = renderer->builtin(BuiltinMesh::plane);
    instances[0].rotation = Quat{0.70710678f, 0.0f, 0.0f, 0.70710678f};
    instances[0].scale = {2.0f, 2.0f, 2.0f};
    std::vector<Material> materials(1);
    Material plain;
    plain.base_color = {1.0f, 1.0f, 1.0f};
    plain.roughness = 0.9f;

    FrameInput frame = measured_frame();
    frame.settings.auto_exposure = false;
    frame.settings.bloom = false;
    frame.settings.shadows = false;
    frame.settings.gi = false;
    frame.settings.physical_sky = false; // the flat sky and ground light below
    frame.settings.reflections = false;
    frame.settings.screen_space_reflections = false;
    frame.settings.specular_antialiasing = false;
    frame.view.position = camera;
    frame.instances = instances;
    frame.materials = materials;
    frame.lighting.background = {0.0f, 0.0f, 0.0f};
    const auto draw = [&](const Material& m, double distance, const Vec3& sun_direction, float sun, float sky) {
        materials[0] = m;
        instances[0].position = camera + DVec3{0.0, 0.0, -distance};
        frame.lighting.sun_direction = sun_direction;
        frame.lighting.sun_light = {sun, sun, sun};
        frame.lighting.sky_light = {sky, sky, sky};
        frame.lighting.ground_light = {sky, sky, sky};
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
        device->wait_idle();
        return device->read_texture(target);
    };
    const auto pixel = [](const std::vector<u8>& image, u32 x, u32 y) {
        const usize i = (static_cast<usize>(y) * k_w + x) * 4;
        return i + 3 < image.size() ? std::array<int, 3>{image[i], image[i + 1], image[i + 2]}
                                    : std::array<int, 3>{-1, -1, -1};
    };
    const auto centre = [&](const Material& m, const Vec3& sun_direction, float sun, float sky) {
        return pixel(draw(m, 2.0, sun_direction, sun, sky), k_w / 2, k_h / 2)[0];
    };
    const Vec3 head_on{0.0f, 0.0f, 1.0f};

    // Colour: red left, blue right, sampled a quarter of the plane's width
    // (0.5 m) either side of the centre. 2 m off, the view (60 degrees
    // tall) is 2 tan(30) * 2 m * 96 / 64 = 3.46 m wide.
    Material coloured = plain;
    coloured.base_color_texture = colour;
    const auto halves = draw(coloured, 2.0, head_on, 3.0f, 0.02f);
    const double pixels_per_metre = k_w / (2.0 * std::tan(30.0 * 3.14159265 / 180.0) * 2.0 * k_w / k_h);
    const u32 quarter = static_cast<u32>(std::lround(0.5 * pixels_per_metre));
    const auto left = pixel(halves, k_w / 2 - quarter, k_h / 2);
    const auto right = pixel(halves, k_w / 2 + quarter, k_h / 2);
    std::printf("    quarter %u px: left %d %d %d, right %d %d %d\n", quarter, left[0], left[1], left[2], right[0],
                right[1], right[2]);
    GIANT_CHECK(left[0] > 120 && left[1] < 40 && left[2] < 40);
    GIANT_CHECK(right[2] > 120 && right[0] < 40 && right[1] < 40);

    // Mips from the pixel's footprint: near, the 16 texels span about 55
    // pixels (the full-size red level); 30 m off, about 3.7 (past the
    // smallest, blue).
    Material mip_test = plain;
    mip_test.base_color_texture = levels;
    const auto near = pixel(draw(mip_test, 2.0, head_on, 3.0f, 0.02f), k_w / 2, k_h / 2);
    const auto far = pixel(draw(mip_test, 30.0, head_on, 3.0f, 0.02f), k_w / 2, k_h / 2);
    std::printf("    mips: near %d %d %d, far %d %d %d\n", near[0], near[1], near[2], far[0], far[1], far[2]);
    GIANT_CHECK(near[0] > 120 && near[1] < 40 && near[2] < 40);
    GIANT_CHECK(far[2] > 60 && far[2] > far[0] * 2 && far[2] > far[1]);

    // Normal maps: with the sun 45 degrees right, tilted toward it the plane
    // is brighter than flat, away darker; with it 45 degrees above, a
    // tilt up the image (green) brightens it.
    const Vec3 sun_right{0.70710678f, 0.0f, 0.70710678f};
    const Vec3 sun_above{0.0f, 0.70710678f, 0.70710678f};
    Material bent = plain;
    bent.normal_texture = toward;
    Material turned = plain;
    turned.normal_texture = away;
    Material raised = plain;
    raised.normal_texture = up;
    const int flat_lum = centre(plain, sun_right, 3.0f, 0.02f);
    const int toward_lum = centre(bent, sun_right, 3.0f, 0.02f);
    const int away_lum = centre(turned, sun_right, 3.0f, 0.02f);
    const int flat_above = centre(plain, sun_above, 3.0f, 0.02f);
    const int up_lum = centre(raised, sun_above, 3.0f, 0.02f);
    const int up_right = centre(raised, sun_right, 3.0f, 0.02f);
    std::printf("    normal maps: flat %d, toward %d, away %d; above: flat %d, up %d; up lit from the right %d\n",
                flat_lum, toward_lum, away_lum, flat_above, up_lum, up_right);
    GIANT_CHECK(toward_lum * 100 > flat_lum * 105);
    GIANT_CHECK(away_lum * 2 < flat_lum);
    GIANT_CHECK(up_lum * 100 > flat_above * 105);
    GIANT_CHECK(up_right < flat_lum); // a tilt up is a tilt away from a sun on the right

    // Skin's detail normals (tiled 4 times) bend it as a normal map does,
    // on a material with no textures of its own; an sRGB one is none.
    const TextureId pores = renderer->add_texture(material_desc(4, 4, rhi::Format::bc5_unorm), bc5(217, 128));
    const TextureId pores_away = renderer->add_texture(material_desc(4, 4, rhi::Format::bc5_unorm), bc5(38, 128));
    GIANT_CHECK(pores != k_no_texture && pores_away != k_no_texture);
    GIANT_CHECK(renderer->texture_residency(pores)->wanted_mip == TextureResidency::k_not_seen);
    std::vector<SkinLook> looks(1);
    looks[0].detail_tiling = 4.0f;
    frame.skin_looks = looks;
    Material skin = plain;
    skin.skin_look = 0;
    const int skin_flat = centre(skin, sun_right, 3.0f, 0.02f);
    looks[0].detail_normal = pores;
    const int skin_toward = centre(skin, sun_right, 3.0f, 0.02f);
    // Streaming's feedback asks for the detail map too.
    GIANT_CHECK(renderer->texture_residency(pores)->wanted_mip == 0);
    looks[0].detail_normal = pores_away;
    const int skin_away = centre(skin, sun_right, 3.0f, 0.02f);
    looks[0].detail_normal = colour; // sRGB: left out
    const int skin_srgb = centre(skin, sun_right, 3.0f, 0.02f);
    std::printf("    skin detail normals: flat %d, toward %d, away %d, sRGB %d\n", skin_flat, skin_toward, skin_away,
                skin_srgb);
    GIANT_CHECK(skin_toward * 100 > skin_flat * 105);
    GIANT_CHECK(skin_away * 2 < skin_flat);
    GIANT_CHECK(std::abs(skin_srgb - skin_flat) <= 2);
    // Seen so close its texels are wider than a pixel (a giant's skin), finer copies of the
    // detail map fade in below it: a checker of tilts (16 texels over the 2 m plane, about
    // 0.3 a pixel) shows bumps inside one of its squares, where the map alone is one even
    // tilt; an even map gains none (the copies add its bumps less its mean, its smallest
    // level's), nor does the checker at no strength.
    rhi::TextureDesc checker_desc = material_desc(16, 16, rhi::Format::bc5_unorm);
    checker_desc.mips = 3;
    std::vector<u8> checker;
    for (u32 b = 0; b < 16; ++b) {
        const auto block = bc5((b % 4 + b / 4) % 2 == 0 ? 217 : 38, 128);
        checker.insert(checker.end(), block.begin(), block.end());
    }
    for (u32 b = 0; b < 5; ++b) { // (8x8 and 4x4: even, the mean)
        const auto block = bc5(128, 128);
        checker.insert(checker.end(), block.begin(), block.end());
    }
    const TextureId pores_checker = renderer->add_texture(checker_desc, checker);
    // An even tilt toward +u at every level (its mean the same): no copy adds anything.
    std::vector<u8> even;
    for (u32 b = 0; b < 21; ++b) {
        const auto block = bc5(217, 128);
        even.insert(even.end(), block.begin(), block.end());
    }
    const TextureId pores_even = renderer->add_texture(checker_desc, even);
    GIANT_CHECK(pores_checker != k_no_texture && pores_even != k_no_texture);
    looks[0].detail_tiling = 1.0f;
    const auto spread = [&](TextureId map, float strength) {
        looks[0].detail_normal = map;
        looks[0].detail_strength = strength;
        const auto image = draw(skin, 2.0, sun_right, 3.0f, 0.02f);
        // A window in the middle of one square: 0.25 m right of and up from the centre (a
        // square tilted away from the sun: lit edge-on, where a change of slope shows most).
        const u32 off = static_cast<u32>(std::lround(0.25 * pixels_per_metre));
        int lo = 255, hi = 0;
        for (u32 y = k_h / 2 - off - 3; y <= k_h / 2 - off + 3; ++y) {
            for (u32 x = k_w / 2 + off - 3; x <= k_w / 2 + off + 3; ++x) {
                lo = std::min(lo, pixel(image, x, y)[0]);
                hi = std::max(hi, pixel(image, x, y)[0]);
            }
        }
        return hi - lo;
    };
    const int checker_spread = spread(pores_checker, 1.0f);
    const int even_spread = spread(pores_even, 1.0f);
    const int none_spread = spread(pores_checker, 0.0f);
    std::printf("    skin detail up close: checker spread %d, even %d, no strength %d\n", checker_spread, even_spread,
                none_spread);
    GIANT_CHECK(checker_spread >= 10);
    GIANT_CHECK(even_spread <= 3 && none_spread <= 3);
    looks[0].detail_strength = 1.0f;
    looks[0].detail_tiling = 4.0f;
    looks[0].detail_normal = k_no_texture;
    // Skin's own normal map, its texels far wider than a pixel here, is read smoothly
    // (a cubic B-spline over its texels) and still bends it as a normal map does.
    Material skin_bent = skin;
    skin_bent.normal_texture = toward;
    const int skin_bent_lum = centre(skin_bent, sun_right, 3.0f, 0.02f);
    skin_bent.normal_texture = away;
    const int skin_turned_lum = centre(skin_bent, sun_right, 3.0f, 0.02f);
    std::printf("    skin's own normal map up close: toward %d, away %d (flat %d)\n", skin_bent_lum, skin_turned_lum,
                skin_flat);
    GIANT_CHECK(skin_bent_lum * 100 > skin_flat * 105);
    GIANT_CHECK(skin_turned_lum * 2 < skin_flat);

    // A face's expression wrinkles: a set's normal map bends the skin by the set's weight in
    // the grid over the uvs (none at 0, half way at 128), and its colour map shows where the
    // grid says: the grid's columns run along u as the maps' texels do.
    {
        const TextureId crease = renderer->add_texture(material_desc(4, 4, rhi::Format::bc5_unorm), bc5(217, 128));
        GIANT_CHECK(crease != k_no_texture);
        std::vector<u32> grid(usize{k_wrinkle_grid} * k_wrinkle_grid, 0u);
        std::vector<SkinWrinkles> faces(1);
        faces[0].normal[0] = crease;
        faces[0].base_color[1] = colour;
        faces[0].weights = grid;
        frame.skin_wrinkles = faces;
        looks[0].wrinkles = 0;
        const int at_rest = centre(skin, sun_right, 3.0f, 0.02f);
        // (At rest no set shows: its maps are not asked for.)
        GIANT_CHECK(renderer->texture_residency(crease)->wanted_mip == TextureResidency::k_not_seen);
        std::fill(grid.begin(), grid.end(), 255u);
        const int creased = centre(skin, sun_right, 3.0f, 0.02f);
        GIANT_CHECK(renderer->texture_residency(crease)->wanted_mip == 0);
        std::fill(grid.begin(), grid.end(), 128u);
        const int half_creased = centre(skin, sun_right, 3.0f, 0.02f);
        std::printf("    wrinkles: at rest %d (plain skin %d), creased %d, half %d\n", at_rest, skin_flat, creased,
                    half_creased);
        GIANT_CHECK(std::abs(at_rest - skin_flat) <= 2);
        GIANT_CHECK(creased * 100 > at_rest * 105);
        GIANT_CHECK(half_creased > at_rest + 1 && half_creased < creased - 1);
        // The second set's colour over the left half of the uvs only (red there in the map).
        for (u32 y = 0; y < k_wrinkle_grid; ++y) {
            for (u32 x = 0; x < k_wrinkle_grid; ++x) grid[usize{y} * k_wrinkle_grid + x] = x < k_wrinkle_grid / 2 ? 255u << 8 : 0u;
        }
        const auto flushed = draw(skin, 2.0, head_on, 3.0f, 0.02f);
        const auto flushed_left = pixel(flushed, k_w / 2 - quarter, k_h / 2);
        const auto flushed_right = pixel(flushed, k_w / 2 + quarter, k_h / 2);
        std::printf("    wrinkles' colour: left %d %d %d, right %d %d %d\n", flushed_left[0], flushed_left[1],
                    flushed_left[2], flushed_right[0], flushed_right[1], flushed_right[2]);
        GIANT_CHECK(flushed_left[0] > flushed_left[1] * 2 && flushed_left[0] > flushed_left[2] * 2);
        GIANT_CHECK(std::abs(flushed_right[0] - flushed_right[2]) <= 12);
        // The third set's (the top byte of the three) over the low-v half only: rows run along v.
        faces[0].base_color[1] = k_no_texture;
        faces[0].base_color[2] = colour;
        for (u32 y = 0; y < k_wrinkle_grid; ++y) {
            for (u32 x = 0; x < k_wrinkle_grid; ++x) grid[usize{y} * k_wrinkle_grid + x] = y < k_wrinkle_grid / 2 ? 255u << 16 : 0u;
        }
        const auto rows = draw(skin, 2.0, head_on, 3.0f, 0.02f);
        const auto rows_up = pixel(rows, k_w / 2 - quarter, k_h / 2 - quarter);
        const auto rows_down = pixel(rows, k_w / 2 - quarter, k_h / 2 + quarter);
        std::printf("    wrinkles' rows: up %d %d %d, down %d %d %d\n", rows_up[0], rows_up[1], rows_up[2], rows_down[0],
                    rows_down[1], rows_down[2]);
        const bool up_red = rows_up[0] > rows_up[1] * 2 && rows_up[0] > rows_up[2] * 2;
        const bool down_red = rows_down[0] > rows_down[1] * 2 && rows_down[0] > rows_down[2] * 2;
        GIANT_CHECK(up_red != down_red);
        GIANT_CHECK(std::abs(up_red ? rows_down[0] - rows_down[2] : rows_up[0] - rows_up[2]) <= 12);
        // A grid of another size, or a face past the list: no wrinkles, and nothing read out of range.
        faces[0].weights = std::span<const u32>(grid).first(16);
        GIANT_CHECK(std::abs(centre(skin, sun_right, 3.0f, 0.02f) - skin_flat) <= 2);
        looks[0].wrinkles = 7;
        GIANT_CHECK(std::abs(centre(skin, sun_right, 3.0f, 0.02f) - skin_flat) <= 2);
        looks[0].wrinkles = k_no_skin_wrinkles;
        frame.skin_wrinkles = {};
    }
    frame.skin_looks = {};

    // Occlusion dims the ambient light, never the sun's.
    Material occluded = plain;
    occluded.occlusion_texture = dim;
    const int open_lum = centre(plain, sun_right, 0.0f, 0.5f);
    const int shut_lum = centre(occluded, sun_right, 0.0f, 0.5f);
    const int sun_open = centre(plain, sun_right, 3.0f, 0.0f);
    const int sun_shut = centre(occluded, sun_right, 3.0f, 0.0f);
    std::printf("    occlusion: ambient %d -> %d, sun %d -> %d\n", open_lum, shut_lum, sun_open, sun_shut);
    GIANT_CHECK(open_lum > 40 && shut_lum * 100 < open_lum * 75);
    GIANT_CHECK(std::abs(sun_open - sun_shut) <= 3);

    // Streaming: the same three levels, only the smallest (blue) at first.
    const std::span<const u8> all_levels(mipped);
    const TextureId streamed = renderer->add_texture(mipped_desc, all_levels.subspan(20 * 8), 2);
    GIANT_CHECK(streamed != k_no_texture);
    Material streaming = plain;
    streaming.base_color_texture = streamed;
    // The feedback says which level the pixels need: 30 m off, 16 texels
    // over about 3.7 pixels want level 2 (4 texels); 2 m off, level 0.
    const auto far_streamed = pixel(draw(streaming, 30.0, head_on, 3.0f, 0.02f), k_w / 2, k_h / 2);
    const std::optional<TextureResidency> far_wanted = renderer->texture_residency(streamed);
    const auto near_blue = pixel(draw(streaming, 2.0, head_on, 3.0f, 0.02f), k_w / 2, k_h / 2);
    const std::optional<TextureResidency> near_wanted = renderer->texture_residency(streamed);
    GIANT_CHECK(far_wanted && near_wanted);
    if (far_wanted && near_wanted) {
        std::printf("    streaming: wanted far %u, near %u; first mip %u\n", far_wanted->wanted_mip,
                    near_wanted->wanted_mip, near_wanted->first_mip);
        GIANT_CHECK(far_wanted->wanted_mip == 2 && near_wanted->wanted_mip == 0 && near_wanted->first_mip == 2);
    }
    GIANT_CHECK(far_streamed[2] > 60 && near_blue[2] > 120 && near_blue[0] < 40); // only blue so far
    // Its finer levels streamed in: red near; trimmed to level 1: green.
    GIANT_CHECK(renderer->stream_texture(streamed, 0, std::vector<u8>(mipped.begin(), mipped.begin() + 20 * 8)));
    const auto near_red = pixel(draw(streaming, 2.0, head_on, 3.0f, 0.02f), k_w / 2, k_h / 2);
    GIANT_CHECK(renderer->texture_residency(streamed)->first_mip == 0);
    GIANT_CHECK(renderer->trim_texture(streamed, 1));
    const auto near_green = pixel(draw(streaming, 2.0, head_on, 3.0f, 0.02f), k_w / 2, k_h / 2);
    GIANT_CHECK(renderer->texture_residency(streamed)->first_mip == 1);
    std::printf("    streamed: red %d %d %d, trimmed %d %d %d\n", near_red[0], near_red[1], near_red[2],
                near_green[0], near_green[1], near_green[2]);
    GIANT_CHECK(near_red[0] > 120 && near_red[1] < 40 && near_red[2] < 40);
    GIANT_CHECK(near_green[1] > 120 && near_green[0] < 40 && near_green[2] < 40);
    GIANT_CHECK(!device->device_lost() && device->validation_errors() == 0);
    device->destroy(target);
}

GIANT_TEST("render: d3d12 rough metal keeps its light: the split sum with multi-scatter put back") {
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
    // A plane facing the camera in an even grey surround (sky and ground
    // alike), no sun: a white furnace for its reflections.
    const DVec3 camera{0.0, 5.0, 0.0};
    std::vector<Instance> instances(1);
    instances[0].mesh = renderer->builtin(BuiltinMesh::plane);
    instances[0].rotation = Quat{0.70710678f, 0.0f, 0.0f, 0.70710678f};
    instances[0].scale = {4.0f, 4.0f, 4.0f};
    instances[0].position = camera + DVec3{0.0, 0.0, -2.0};
    std::vector<Material> materials(1);
    FrameInput frame = measured_frame();
    frame.settings.auto_exposure = false;
    frame.settings.bloom = false;
    frame.settings.shadows = false;
    frame.settings.gi = false;
    frame.settings.physical_sky = false;
    frame.settings.reflections = false;
    frame.settings.screen_space_reflections = false;
    frame.settings.specular_antialiasing = false;
    frame.view.position = camera;
    frame.instances = instances;
    frame.materials = materials;
    frame.lighting.background = {0.0f, 0.0f, 0.0f};
    frame.lighting.sun_direction = {0.0f, 1.0f, 0.0f};
    frame.lighting.sun_light = {0.0f, 0.0f, 0.0f};
    frame.lighting.sky_light = {0.3f, 0.3f, 0.3f};
    frame.lighting.ground_light = {0.3f, 0.3f, 0.3f};
    const auto brightness = [&](float base, float roughness, float metal) {
        materials[0] = Material{};
        materials[0].base_color = {base, base, base};
        materials[0].roughness = roughness;
        materials[0].metallic = metal;
        for (int i = 0; i < 6; ++i) {
            rhi::CommandList* cmd = device->begin_frame(nullptr);
            GIANT_CHECK(cmd != nullptr);
            if (cmd != nullptr) {
                renderer->render(*cmd, target, frame);
                device->end_frame();
            }
        }
        device->wait_idle();
        const std::vector<u8> image = device->read_texture(target);
        const usize i = (static_cast<usize>(k_h / 2) * k_w + k_w / 2) * 4;
        return i + 3 < image.size() ? static_cast<int>(image[i + 1]) : -1;
    };
    const int smooth = brightness(1.0f, 0.1f, 1.0f);
    const int medium = brightness(1.0f, 0.5f, 1.0f);
    const int rough = brightness(1.0f, 1.0f, 1.0f);
    const int white = brightness(1.0f, 1.0f, 0.0f);
    const int grey_metal = brightness(0.5f, 1.0f, 1.0f);
    const int grey_smooth = brightness(0.5f, 0.1f, 1.0f);
    std::printf("    white metal: smooth %d, medium %d, rough %d; rough white dielectric %d; grey metal: rough %d, "
                "smooth %d\n",
                smooth, medium, rough, white, grey_metal, grey_smooth);
    GIANT_CHECK(smooth > 20);
    // A white metal reflects everything at any roughness (one bounce keeps
    // only 31% head on at roughness 1; the rest comes back).
    GIANT_CHECK(std::abs(rough - smooth) * 100 <= smooth * 8 && std::abs(medium - smooth) * 100 <= smooth * 8);
    // A white dielectric keeps about as much (diffuse takes what the
    // highlight leaves), never more.
    GIANT_CHECK(white <= smooth + 3 && white * 100 >= smooth * 85);
    // A grey metal (f0 0.5) loses light with roughness, as the table says:
    // head on at roughness 1 one bounce keeps 0.31 of f0, multi-scatter
    // adds about 0.09 (0.24 of the surround in all, some 51 in sRGB),
    // where smooth it keeps 0.5 (about 93; without the table both would).
    GIANT_CHECK(grey_metal < rough - 10);
    GIANT_CHECK(grey_metal >= 38 && grey_metal <= 66);
    GIANT_CHECK(grey_smooth - grey_metal > 20);
    GIANT_CHECK(!device->device_lost() && device->validation_errors() == 0);
    device->destroy(target);
}

GIANT_TEST("render: d3d12 ambient occlusion darkens the crease where a wall meets the floor, not the open wall") {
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
    // The camera 1.5 m up, 6 m from a wall whose foot meets the floor:
    // the crease about row 92 (60 degrees tall view).
    const DVec3 camera{500.0, 1.5, 4.0};
    std::vector<Instance> instances(2);
    instances[0].mesh = renderer->builtin(BuiltinMesh::plane);
    instances[0].position = DVec3{500.0, 0.0, 0.0};
    instances[0].scale = {20.0f, 1.0f, 20.0f};
    instances[1].mesh = renderer->builtin(BuiltinMesh::cube);
    instances[1].position = DVec3{500.0, 5.0, -3.0}; // its front face at z -2
    instances[1].scale = {20.0f, 10.0f, 2.0f};
    std::vector<Material> materials(1);
    materials[0].base_color = {0.8f, 0.8f, 0.8f};
    materials[0].roughness = 0.9f;
    FrameInput frame = measured_frame();
    frame.settings.auto_exposure = false;
    frame.settings.bloom = false;
    frame.settings.shadows = false;
    frame.settings.gi = false;
    frame.settings.near_light = false; // (its own test: near light's)
    frame.settings.physical_sky = false;
    frame.settings.reflections = false;
    frame.settings.screen_space_reflections = false;
    frame.settings.antialiasing = false;
    frame.view.position = camera;
    frame.instances = instances;
    frame.materials = materials;
    frame.lighting.background = {0.0f, 0.0f, 0.0f};
    frame.lighting.sun_direction = {0.0f, 1.0f, 0.0f};
    frame.lighting.sun_light = {0.0f, 0.0f, 0.0f};
    frame.lighting.sky_light = {0.5f, 0.5f, 0.5f};
    frame.lighting.ground_light = {0.5f, 0.5f, 0.5f};
    const auto draw = [&](bool ao) {
        frame.settings.ambient_occlusion = ao;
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
        GIANT_CHECK(renderer->last_stats().ambient_occlusion == ao);
        device->wait_idle();
        return device->read_texture(target);
    };
    const auto green = [](const std::vector<u8>& image, u32 y) {
        const usize i = (static_cast<usize>(y) * k_w + k_w / 2) * 4;
        return i + 3 < image.size() ? static_cast<int>(image[i + 1]) : -1;
    };
    const std::vector<u8> off = draw(false);
    const std::vector<u8> on = draw(true);
    // Rows: 40 the open wall (some 2.8 m above the floor), 90 the wall
    // some 7 cm above the crease (about row 91.7), 93 the floor some 30 cm
    // out from it, 115 the open floor (about 2.6 m out).
    std::printf("    open wall %d -> %d; wall by the crease %d -> %d; floor by it %d -> %d; open floor %d -> %d\n",
                green(off, 40), green(on, 40), green(off, 90), green(on, 90), green(off, 93), green(on, 93),
                green(off, 115), green(on, 115));
    GIANT_CHECK(green(off, 40) > 60 && green(off, 90) > 60 && green(off, 93) > 60 && green(off, 115) > 60);
    // Open surfaces stay as they were (no self-occlusion of a plane).
    GIANT_CHECK(std::abs(green(on, 40) - green(off, 40)) <= 4);
    GIANT_CHECK(std::abs(green(on, 115) - green(off, 115)) <= 4);
    // By the crease they darken (bytes are sRGB: a 5% drop is some 12% of the light).
    GIANT_CHECK(green(on, 90) * 100 < green(off, 90) * 95);
    GIANT_CHECK(green(on, 93) * 100 < green(off, 93) * 95);
    GIANT_CHECK(!device->device_lost() && device->validation_errors() == 0);
    device->destroy(target);
}


GIANT_TEST("render: d3d12 near light: a sunlit red floor tints the foot of a white wall, not the wall high up") {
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
    // As the ambient occlusion test: the camera 1.5 m up, 6 m from a wall whose foot meets the
    // floor about row 92; the floor red and in the sun from straight above, the wall white and
    // edge on to it, lit by the grey sky alone.
    const DVec3 camera{500.0, 1.5, 4.0};
    std::vector<Instance> instances(2);
    instances[0].mesh = renderer->builtin(BuiltinMesh::plane);
    instances[0].position = DVec3{500.0, 0.0, 0.0};
    instances[0].scale = {20.0f, 1.0f, 20.0f};
    instances[0].material = 0;
    instances[1].mesh = renderer->builtin(BuiltinMesh::cube);
    instances[1].position = DVec3{500.0, 5.0, -3.0}; // its front face at z -2
    instances[1].scale = {20.0f, 10.0f, 2.0f};
    instances[1].material = 1;
    std::vector<Material> materials(2);
    materials[0].base_color = {0.8f, 0.05f, 0.05f};
    materials[0].roughness = 0.9f;
    materials[1].base_color = {0.8f, 0.8f, 0.8f};
    materials[1].roughness = 0.9f;
    FrameInput frame = measured_frame();
    frame.settings.auto_exposure = false;
    frame.settings.bloom = false;
    frame.settings.shadows = false;
    frame.settings.gi = false;
    frame.settings.physical_sky = false;
    frame.settings.reflections = false;
    frame.settings.screen_space_reflections = false;
    frame.settings.antialiasing = false;
    frame.settings.contact_shadows = false;
    frame.view.position = camera;
    frame.instances = instances;
    frame.materials = materials;
    frame.lighting.background = {0.0f, 0.0f, 0.0f};
    frame.lighting.sun_direction = {0.0f, 1.0f, 0.0f};
    frame.lighting.sun_light = {2.0f, 2.0f, 2.0f};
    frame.lighting.sky_light = {0.15f, 0.15f, 0.15f};
    frame.lighting.ground_light = {0.15f, 0.15f, 0.15f};
    const auto draw = [&](bool near) {
        frame.settings.near_light = near;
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
        GIANT_CHECK(renderer->last_stats().near_light == near);
        device->wait_idle();
        return device->read_texture(target);
    };
    const auto channel = [](const std::vector<u8>& image, u32 y, u32 c) {
        const usize i = (static_cast<usize>(y) * k_w + k_w / 2) * 4 + c;
        return i < image.size() ? static_cast<int>(image[i]) : -1;
    };
    const std::vector<u8> off = draw(false);
    const std::vector<u8> on = draw(true);
    std::printf("    wall high up red %d -> %d; wall by the crease red %d -> %d, green %d -> %d; open floor red %d -> %d\n",
                channel(off, 40, 0), channel(on, 40, 0), channel(off, 90, 0), channel(on, 90, 0), channel(off, 90, 1),
                channel(on, 90, 1), channel(off, 115, 0), channel(on, 115, 0));
    GIANT_CHECK(channel(off, 90, 0) > 0 && channel(off, 40, 0) > 0);
    // The wall's foot takes the floor's red: redder, its green hardly changed.
    GIANT_CHECK(channel(on, 90, 0) >= channel(off, 90, 0) + 8);
    GIANT_CHECK(channel(on, 90, 0) - channel(off, 90, 0) > 2 * std::abs(channel(on, 90, 1) - channel(off, 90, 1)));
    // Some 2.8 m up, past the radius: as it was; the open floor (nothing near over it) too.
    GIANT_CHECK(std::abs(channel(on, 40, 0) - channel(off, 40, 0)) <= 2);
    GIANT_CHECK(std::abs(channel(on, 115, 0) - channel(off, 115, 0)) <= 3);
    GIANT_CHECK(!device->device_lost() && device->validation_errors() == 0);
    device->destroy(target);
}


GIANT_TEST("render: d3d12 contact shadows darken the floor by a low block towards the camera, not the open floor") {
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
    // The camera half a metre up, a block 20 cm tall 2 m ahead (its front
    // face at z -1.9, rows about 82 to 93, columns 36 to 92), a low sun
    // behind it: its shadow falls towards the camera. The shadow pages are
    // off, so only contact shadows can find it.
    const DVec3 camera{500.0, 0.5, 0.0};
    std::vector<Instance> instances(2);
    instances[0].mesh = renderer->builtin(BuiltinMesh::plane);
    instances[0].position = DVec3{500.0, 0.0, 0.0};
    instances[0].scale = {20.0f, 1.0f, 20.0f};
    instances[1].mesh = renderer->builtin(BuiltinMesh::cube);
    instances[1].position = DVec3{500.0, 0.1, -2.1};
    instances[1].scale = {1.0f, 0.2f, 0.4f};
    std::vector<Material> materials(1);
    materials[0].base_color = {0.8f, 0.8f, 0.8f};
    materials[0].roughness = 0.9f;
    FrameInput frame = measured_frame();
    frame.settings.auto_exposure = false;
    frame.settings.bloom = false;
    frame.settings.shadows = false;
    frame.settings.gi = false;
    frame.settings.physical_sky = false;
    frame.settings.reflections = false;
    frame.settings.screen_space_reflections = false;
    frame.settings.ambient_occlusion = false;
    frame.settings.antialiasing = false;
    frame.settings.contact_shadow_length = 1.0f; // (48 pixels there, some 70 cm: the bias is passed by mid-ray)
    frame.view.position = camera;
    frame.instances = instances;
    frame.materials = materials;
    frame.lighting.background = {0.0f, 0.0f, 0.0f};
    frame.lighting.sun_direction = normalize_or_zero(Vec3{0.0f, 0.3f, -1.0f}); // some 17 degrees up, beyond the block
    frame.lighting.sun_light = {3.0f, 3.0f, 3.0f};
    frame.lighting.sky_light = {0.1f, 0.1f, 0.1f};
    frame.lighting.ground_light = {0.1f, 0.1f, 0.1f};
    const auto draw = [&](bool contact) {
        frame.settings.contact_shadows = contact;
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
        GIANT_CHECK(renderer->last_stats().contact_shadows == contact);
        device->wait_idle();
        return device->read_texture(target);
    };
    const auto green = [](const std::vector<u8>& image, u32 x, u32 y) {
        const usize i = (static_cast<usize>(y) * k_w + x) * 4;
        return i + 3 < image.size() ? static_cast<int>(image[i + 1]) : -1;
    };
    const std::vector<u8> off = draw(false);
    const std::vector<u8> on = draw(true);
    // Row 98: the floor some 30 cm in front of the block (its shadow
    // reaches some 65 cm). Column 64 is behind it from the sun, column 10
    // the open floor to its side.
    std::printf("    floor by the block %d -> %d; open floor %d -> %d; block's face %d -> %d\n", green(off, 64, 98),
                green(on, 64, 98), green(off, 10, 98), green(on, 10, 98), green(off, 64, 88), green(on, 64, 88));
    GIANT_CHECK(green(off, 64, 98) > 60 && green(off, 10, 98) > 60);
    // The open floor and the block's own face (turned from the sun: unlit
    // by it either way) stay as they were.
    GIANT_CHECK(std::abs(green(on, 10, 98) - green(off, 10, 98)) <= 3);
    // A road there instead (laid 1 cm over the floor, but drawn raised toward the eye, some 15 cm of
    // depth nearer): the floor before its edge is in no shadow. Not laid it would be in none either, being so low.
    instances[1].mesh = renderer->builtin(BuiltinMesh::plane);
    instances[1].position = DVec3{500.0, 0.01, -6.9};
    instances[1].scale = {20.0f, 1.0f, 10.0f};
    instances[1].laid = true;
    const std::vector<u8> road_off = draw(false);
    const std::vector<u8> road_on = draw(true);
    int most = 0;
    for (u32 y = 86; y < 106; ++y) {
        const int drop = green(road_off, 64, y) - green(road_on, 64, y);
        most = std::max(most, drop);
        std::printf("    before a road's edge, row %u: %d -> %d\n", y, green(road_off, 64, y), green(road_on, 64, y));
    }
    GIANT_CHECK(green(road_off, 64, 98) > 60 && most <= 3);
    instances[1].laid = false;
    GIANT_CHECK(std::abs(green(on, 64, 88) - green(off, 64, 88)) <= 3);
    // By the block the sun is shut out.
    GIANT_CHECK(green(on, 64, 98) * 100 < green(off, 64, 98) * 70);
    GIANT_CHECK(!device->device_lost() && device->validation_errors() == 0);
    device->destroy(target);
}


GIANT_TEST("render: d3d12 skin spreads a lamp's light past its cone's edge, red furthest; plain floor stays sharp") {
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
    // The camera 1 m above a floor looking straight down (60 degree view:
    // some 9 mm a pixel, +x to the right); a spot 0.5 m up lights a disc
    // 25 cm in radius on the floor (its edge about column 92), sharp-edged.
    std::vector<Instance> instances(1);
    instances[0].mesh = renderer->builtin(BuiltinMesh::plane);
    instances[0].position = DVec3{300.0, 0.0, 0.0};
    instances[0].scale = {10.0f, 1.0f, 10.0f};
    std::vector<Material> materials(1);
    materials[0].base_color = {0.8f, 0.8f, 0.8f};
    materials[0].roughness = 0.9f;
    std::vector<SkinLook> looks(1);
    looks[0].scatter = 0.08f; // a broad spread (some 9 pixels), to see
    std::vector<LocalLight> lights(1);
    lights[0].kind = LightKind::spot;
    lights[0].position = {300.0, 0.5, 0.0};
    lights[0].range = 3.0f;
    lights[0].intensity = 2.0f;
    lights[0].direction = {0.0f, -1.0f, 0.0f};
    lights[0].inner_angle = 0.46f;
    lights[0].outer_angle = 0.465f;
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
    frame.view.position = {300.0, 1.0, 0.0};
    frame.view.orientation = quat_from_axis_angle({1.0f, 0.0f, 0.0f}, -1.5707963f);
    frame.instances = instances;
    frame.materials = materials;
    frame.lights = lights;
    frame.skin_looks = looks;
    frame.lighting.background = {0.0f, 0.0f, 0.0f};
    frame.lighting.sun_direction = {0.0f, 1.0f, 0.0f};
    frame.lighting.sun_light = {0.0f, 0.0f, 0.0f};
    frame.lighting.sky_light = {0.0f, 0.0f, 0.0f};
    frame.lighting.ground_light = {0.0f, 0.0f, 0.0f};
    const auto draw = [&](bool skin, bool spread) {
        materials[0].skin_look = skin ? 0u : k_no_skin_look;
        frame.settings.subsurface_scattering = spread;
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
        GIANT_CHECK(renderer->last_stats().subsurface_scattering == (skin && spread));
        device->wait_idle();
        return device->read_texture(target);
    };
    const auto at = [](const std::vector<u8>& image, u32 x, u32 c) {
        const usize i = (static_cast<usize>(k_h / 2) * k_w + x) * 4 + c;
        return i < image.size() ? static_cast<int>(image[i]) : -1;
    };
    const std::vector<u8> plain_off = draw(false, false);
    const std::vector<u8> plain_on = draw(false, true);
    const std::vector<u8> skin_off = draw(true, false);
    const std::vector<u8> skin_on = draw(true, true);
    // Columns: 64 under the lamp, 86 inside its edge, 94 just outside (a
    // quarter of the reach), 120 far out.
    std::printf("    skin red/blue: under %d/%d -> %d/%d, inside %d/%d -> %d/%d, outside %d/%d -> %d/%d, far %d -> %d\n",
                at(skin_off, 64, 0), at(skin_off, 64, 2), at(skin_on, 64, 0), at(skin_on, 64, 2), at(skin_off, 86, 0),
                at(skin_off, 86, 2), at(skin_on, 86, 0), at(skin_on, 86, 2), at(skin_off, 94, 0), at(skin_off, 94, 2),
                at(skin_on, 94, 0), at(skin_on, 94, 2), at(skin_off, 120, 0), at(skin_on, 120, 0));
    // A plain floor: the setting changes nothing.
    for (const u32 x : {64u, 86u, 94u, 120u}) {
        for (u32 c = 0; c < 3; ++c) GIANT_CHECK(std::abs(at(plain_on, x, c) - at(plain_off, x, c)) <= 1);
    }
    // Skin without the spread: lit inside, dark outside, sharp.
    GIANT_CHECK(at(skin_off, 64, 1) > 60 && at(skin_off, 86, 1) > 60);
    GIANT_CHECK(at(skin_off, 94, 0) <= 2 && at(skin_off, 120, 0) <= 2);
    // Spread: light past the edge, red most; under the lamp much the same;
    // far out still dark.
    GIANT_CHECK(at(skin_on, 94, 0) >= at(skin_off, 94, 0) + 10);
    GIANT_CHECK(at(skin_on, 94, 0) > at(skin_on, 94, 2) + 5);
    GIANT_CHECK(std::abs(at(skin_on, 64, 1) - at(skin_off, 64, 1)) <= 4);
    GIANT_CHECK(at(skin_on, 120, 0) <= 2);
    GIANT_CHECK(at(skin_on, 86, 0) <= at(skin_off, 86, 0) + 1); // (inside the edge: some goes out)
    // Close up (half as far, 8 times the pixels: some 140 of them in the reach, where 64 were
    // the most once), the light spreads as far over the skin, in small steps.
    constexpr u32 k_close = 1024;
    target_desc.width = k_close;
    target_desc.height = k_close;
    const rhi::TextureHandle close_target = device->create_texture(target_desc);
    frame.view.position.y = 0.5;
    lights[0].position.y = 0.4; // (not in the view's way; its disc 20 cm in radius)
    std::vector<u8> close;
    for (int i = 0; i < 8; ++i) {
        rhi::CommandList* cmd = device->begin_frame(nullptr);
        GIANT_CHECK(cmd != nullptr);
        if (cmd != nullptr) {
            renderer->render(*cmd, close_target, frame);
            device->end_frame();
        }
    }
    device->wait_idle();
    close = device->read_texture(close_target);
    const auto red = [&](double metres) { // along the row, from under the lamp
        const auto x = static_cast<usize>(512.0 + metres / (0.5 * std::tan(0.5235988)) * 512.0);
        const usize i = (static_cast<usize>(k_close / 2) * k_close + x) * 4;
        return i < close.size() ? static_cast<int>(close[i]) : -1;
    };
    int step = 0;
    for (double m = 0.206; m < 0.28; m += 0.0006) step = std::max(step, std::abs(red(m) - red(m + 0.0006)));
    std::printf("    close up, red: under %d, 1 cm past the edge %d, 2 cm %d, 3 cm %d, 7.5 cm %d; greatest step %d\n", red(0.0),
                red(0.21), red(0.22), red(0.23), red(0.275), step);
    GIANT_CHECK(red(0.22) > 45 && red(0.21) > red(0.22) && red(0.22) > red(0.23) && red(0.23) > 20);
    GIANT_CHECK(step <= 20);
    // An edge between two pieces of skin in the light that spreads there (a second floor 3 mm
    // over the first past 2 cm out, turned a little so its edge crosses the pixels every way):
    // its pixels take the spread light too (by the front surface's share, half of a pixel at
    // least), with no dark dots along it.
    instances.push_back(instances[0]);
    instances[1].scale = {1.0f, 1.0f, 1.0f};
    instances[1].rotation = quat_from_axis_angle({0.0f, 1.0f, 0.0f}, 0.12f);
    instances[1].position = DVec3{300.0 + 0.22 + 0.5 / std::cos(0.12), 0.003, 0.0};
    frame.instances = instances;
    for (int i = 0; i < 8; ++i) {
        rhi::CommandList* cmd = device->begin_frame(nullptr);
        GIANT_CHECK(cmd != nullptr);
        if (cmd != nullptr) {
            renderer->render(*cmd, close_target, frame);
            device->end_frame();
        }
    }
    device->wait_idle();
    close = device->read_texture(close_target);
    int darkest = 255, beside_it = 0, dots = 0;
    for (int y = 432; y < 592; ++y) {
        // The least red within 24 pixels of where the edge crosses this row, against the pixels
        // 3 to either side of it.
        const double out = 0.22 - std::tan(0.12) * (y - 512) * (0.5 * std::tan(0.5235988) / 512.0);
        const double other = 0.22 + std::tan(0.12) * (y - 512) * (0.5 * std::tan(0.5235988) / 512.0);
        for (const double edge : {out, other}) { // (whichever way it turns)
            const int x = static_cast<int>(512.0 + edge / (0.5 * std::tan(0.5235988)) * 512.0);
            const auto level = [&](int at_x) {
                const usize i = (static_cast<usize>(y) * k_close + static_cast<usize>(at_x)) * 4;
                return i < close.size() ? static_cast<int>(close[i]) : -1;
            };
            for (int at_x = x - 24; at_x <= x + 24; ++at_x) {
                const int round_it = std::min(level(at_x - 3), level(at_x + 3));
                if (level(at_x) * 2 < round_it) ++dots;
                if (level(at_x) - round_it < darkest - beside_it) {
                    darkest = level(at_x);
                    beside_it = round_it;
                }
            }
        }
    }
    std::printf("    an edge in the spread light: darkest %d beside %d, dark dots %d\n", darkest, beside_it, dots);
    GIANT_CHECK(beside_it > 0 && dots == 0);
    device->destroy(close_target);
    GIANT_CHECK(!device->device_lost() && device->validation_errors() == 0);
    device->destroy(target);
}

GIANT_TEST("render: d3d12 skin keeps its freckles under the spread light, and shines softly along its edges unless wet") {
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
    // Light and dark stripes, 4 texels each of 64 over 2 m: 125 mm, some 14 pixels from 1 m up.
    std::vector<u8> stripes(64 * 64 * 4, 255);
    for (usize i = 0; i < 64 * 64; ++i) {
        const u8 c = (i % 64) / 4 % 2 == 0 ? 220 : 130;
        for (usize k = 0; k < 3; ++k) stripes[i * 4 + k] = c;
    }
    const TextureId striped = renderer->add_texture(material_desc(64, 64, rhi::Format::rgba8_srgb), stripes);
    GIANT_CHECK(striped != k_no_texture);
    std::vector<Instance> instances(1);
    instances[0].mesh = renderer->builtin(BuiltinMesh::plane);
    instances[0].position = DVec3{300.0, 0.0, 0.0};
    instances[0].scale = {2.0f, 1.0f, 2.0f};
    std::vector<Material> materials(1);
    materials[0].base_color = {1.0f, 1.0f, 1.0f};
    materials[0].roughness = 1.0f;
    materials[0].base_color_texture = striped;
    std::vector<SkinLook> looks(1);
    looks[0].scatter = 0.6f; // (some 60 pixels: wider than a stripe)
    looks[0].lobe_roughness[0] = 1.0f;
    looks[0].lobe_mix = 0.0f;
    FrameInput frame = measured_frame();
    frame.settings.auto_exposure = false;
    frame.settings.tone_mapper = ToneMapper::linear;
    frame.settings.bloom = false;
    frame.settings.shadows = false;
    frame.settings.gi = false;
    frame.settings.physical_sky = false;
    frame.settings.reflections = false;
    frame.settings.screen_space_reflections = false;
    frame.settings.antialiasing = false;
    frame.settings.ambient_occlusion = false;
    frame.settings.contact_shadows = false;
    frame.view.position = {300.0, 1.0, 0.0};
    frame.view.orientation = quat_from_axis_angle({1.0f, 0.0f, 0.0f}, -1.5707963f);
    frame.instances = instances;
    frame.materials = materials;
    frame.skin_looks = looks;
    frame.lighting.background = {0.0f, 0.0f, 0.0f};
    frame.lighting.sun_direction = {0.0f, 1.0f, 0.0f};
    frame.lighting.sun_light = {2.5f, 2.5f, 2.5f};
    frame.lighting.sky_light = {0.0f, 0.0f, 0.0f};
    frame.lighting.ground_light = {0.0f, 0.0f, 0.0f};
    std::vector<u8> image;
    const auto draw = [&](bool skin, bool spread) {
        materials[0].skin_look = skin ? 0u : k_no_skin_look;
        frame.settings.subsurface_scattering = spread;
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
        device->wait_idle();
        image = device->read_texture(target);
        GIANT_CHECK(image.size() >= static_cast<usize>(k_w) * k_h * 4);
        image.resize(static_cast<usize>(k_w) * k_h * 4);
    };
    const auto light = [&](u32 x) { // the middle row's red, linear
        const double c = image[(static_cast<usize>(k_h / 2) * k_w + x) * 4] / 255.0;
        return c <= 0.04045 ? c / 12.92 : std::pow((c + 0.055) / 1.055, 2.4);
    };
    struct Stripes {
        double contrast;
        double mean;
    };
    const auto look_at_stripes = [&] {
        double least = 1.0, most = 0.0, sum = 0.0;
        for (u32 x = 36; x < 92; ++x) { // (two stripes of each, the floor's edges far off)
            least = std::min(least, light(x));
            most = std::max(most, light(x));
            sum += light(x);
        }
        return Stripes{(most - least) / std::max(most + least, 1e-6), sum / 56.0};
    };
    draw(true, false);
    const Stripes sharp = look_at_stripes();
    draw(true, true);
    const Stripes soft = look_at_stripes();
    std::printf("    stripes on skin: contrast %.3f, spread %.3f; mean %.3f, spread %.3f\n", sharp.contrast, soft.contrast,
                sharp.mean, soft.mean);
    // Half of the colour is laid on after the spread, so at least that much of its contrast stays
    // however far the light goes; some is lost, and the light is as much as it was.
    GIANT_CHECK(sharp.contrast > 0.3 && soft.contrast > 0.45 * sharp.contrast && soft.contrast < 0.9 * sharp.contrast);
    GIANT_CHECK(std::abs(soft.mean / std::max(sharp.mean, 1e-6) - 1.0) < 0.08);
    // The highlight alone (black skin), seen in the sun's mirror direction: face on, then 10
    // degrees over the floor, then so and wet.
    materials[0].base_color = {0.0f, 0.0f, 0.0f};
    materials[0].base_color_texture = k_no_texture;
    const auto shine = [&](double up_degrees, float rough, float sun) {
        const double up = up_degrees * 3.14159265358979 / 180.0;
        materials[0].roughness = rough;
        frame.view.position = {300.0, std::sin(up), std::cos(up)};
        frame.view.orientation = quat_from_axis_angle({1.0f, 0.0f, 0.0f}, static_cast<float>(-up));
        frame.lighting.sun_direction = {0.0f, static_cast<float>(std::sin(up)), static_cast<float>(-std::cos(up))};
        frame.lighting.sun_light = {sun, sun, sun};
        draw(false, true);
        const double plain = light(k_w / 2);
        draw(true, true);
        const double skin = light(k_w / 2);
        std::printf("    highlight %g degrees up, roughness %g: plain %.3f, skin %.3f\n", up_degrees, static_cast<double>(rough),
                    plain, skin);
        GIANT_CHECK(plain > 0.03 && plain < 0.99);
        return skin / std::max(plain, 1e-6);
    };
    const double face_on = shine(90.0, 0.6f, 10.0f);
    const double along = shine(10.0, 0.6f, 1.0f);
    const double wet = shine(10.0, 0.1f, 0.002f);
    GIANT_CHECK(face_on > 0.6 && face_on < 0.8);
    GIANT_CHECK(along > 0.4 && along < 0.62);
    GIANT_CHECK(wet > 0.9 && wet < 1.05);
    // Its shine in the roughness texture's second channel (0.4 here): that much of its highlight;
    // the same texture is metal to anything else, and to skin that says nothing of a shine.
    materials[0].roughness_metal_texture =
        renderer->add_texture(material_desc(4, 4, rhi::Format::rgba8_unorm), [] {
            std::vector<u8> texels(64, 255);
            for (usize i = 0; i < 16; ++i) texels[i * 4 + 1] = 102;
            return texels;
        }());
    looks[0].shine = true;
    const double kept = shine(90.0, 0.6f, 10.0f);
    looks[0].shine = false;
    const double all_of_it = shine(90.0, 0.6f, 10.0f);
    GIANT_CHECK(std::abs(kept / std::max(all_of_it, 1e-6) - 0.4) < 0.05);
    GIANT_CHECK(!device->device_lost() && device->validation_errors() == 0);
    device->destroy(target);
}

GIANT_TEST("render: d3d12 skin lets the sun and a shadowed lamp through a thin slab, red most; thick or plain stays dark") {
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
    // A slab of skin 15 mm thick seen from 0.5 m above, lit only from
    // below: its top is dark but for what comes through it. (Thick enough
    // for the sun's depths, a millimetre or two apart over their 40 km.)
    std::vector<Instance> instances(1);
    instances[0].mesh = renderer->builtin(BuiltinMesh::cube);
    instances[0].position = DVec3{300.0, 0.0, 0.0};
    instances[0].scale = {1.0f, 0.015f, 1.0f}; // (the cube is 1 m, centred)
    std::vector<Material> materials(1);
    materials[0].base_color = {0.8f, 0.8f, 0.8f};
    materials[0].roughness = 0.6f;
    materials[0].skin_look = 0;
    std::vector<SkinLook> looks(1);
    looks[0].scatter = 0.1f; // a broad look: 15 mm passes as 1.2 mm of the profile
    FrameInput frame = measured_frame();
    frame.settings.auto_exposure = false;
    frame.settings.bloom = false;
    frame.settings.gi = false;
    frame.settings.physical_sky = false;
    frame.settings.reflections = false;
    frame.settings.screen_space_reflections = false;
    frame.settings.antialiasing = false;
    frame.settings.ambient_occlusion = false;
    frame.settings.contact_shadows = false;
    frame.view.position = {300.0, 0.5, 0.0};
    frame.view.orientation = quat_from_axis_angle({1.0f, 0.0f, 0.0f}, -1.5707963f);
    frame.lighting.background = {0.0f, 0.0f, 0.0f};
    frame.lighting.sky_light = {0.0f, 0.0f, 0.0f};
    frame.lighting.ground_light = {0.0f, 0.0f, 0.0f};
    std::vector<LocalLight> lights(1);
    lights[0].position = {300.0, -0.3, 0.0};
    lights[0].range = 3.0f;
    lights[0].intensity = 0.3f;
    lights[0].shadow_id = 1;
    Vec3 sun_direction = normalize_or_zero(Vec3{0.1f, -1.0f, 0.05f});
    const auto draw = [&](bool sun, bool lamp) {
        frame.instances = instances;
        frame.materials = materials;
        frame.skin_looks = looks;
        frame.lighting.sun_direction = sun ? sun_direction : Vec3{0.0f, 1.0f, 0.0f};
        frame.lighting.sun_light = sun ? Vec3{3.0f, 3.0f, 3.0f} : Vec3{0.0f, 0.0f, 0.0f};
        frame.lights = lamp ? std::span<const LocalLight>(lights) : std::span<const LocalLight>();
        int quiet = 0;
        for (int i = 0; i < 64 && (i < 16 || quiet < 4); ++i) {
            rhi::CommandList* cmd = device->begin_frame(nullptr);
            GIANT_CHECK(cmd != nullptr);
            if (cmd != nullptr) {
                renderer->render(*cmd, target, frame);
                device->end_frame();
            }
            const RenderStats& st = renderer->last_stats();
            quiet = st.streamed_in == 0 && st.waiting == 0 && st.shadow_waiting == 0 && st.local_shadow_waiting == 0
                        ? quiet + 1
                        : 0;
        }
        device->wait_idle();
        const std::vector<u8> image = device->read_texture(target);
        const usize i = (static_cast<usize>(k_h / 2) * k_w + k_w / 2) * 4;
        return i + 2 < image.size() ? std::array<int, 3>{image[i], image[i + 1], image[i + 2]}
                                    : std::array<int, 3>{-1, -1, -1};
    };
    const auto sun_thin = draw(true, false);
    // On a slant (45 degrees) the path is longer: dimmer, still red.
    sun_direction = normalize_or_zero(Vec3{1.0f, -1.0f, 0.0f});
    const auto sun_slant = draw(true, false);
    sun_direction = normalize_or_zero(Vec3{0.1f, -1.0f, 0.05f});
    looks[0].transmission = 0.0f;
    const auto sun_none = draw(true, false);
    looks[0].transmission = 1.0f;
    materials[0].skin_look = k_no_skin_look;
    const auto sun_plain = draw(true, false);
    materials[0].skin_look = 0;
    instances[0].scale.y = 0.3f; // as thick as a body: nothing gets through
    instances[0].position.y = 0.0075 - 0.15;
    const auto sun_thick = draw(true, false);
    // A character's skin grown 10x (sized: its scatter grown with it), as thick as her thin
    // parts then: still her flesh's thickness to the light, so nothing gets through.
    materials[0].skin_sized = true;
    instances[0].scale = {10.0f, 0.15f, 10.0f};
    instances[0].position.y = 0.0075 - 0.075;
    const auto sun_grown = draw(true, false);
    materials[0].skin_sized = false;
    instances[0].scale = {1.0f, 0.015f, 1.0f};
    instances[0].position.y = 0.0;
    const auto lamp_thin = draw(false, true);
    lights[0].shadow_id = 0; // no tile: how thick it is is not known
    const auto lamp_unshadowed = draw(false, true);
    std::printf("    through skin: sun thin %d %d %d, slant %d %d %d, none %d, plain %d, thick %d, grown %d; lamp thin %d "
                "%d %d, no shadow %d\n",
                sun_thin[0], sun_thin[1], sun_thin[2], sun_slant[0], sun_slant[1], sun_slant[2], sun_none[0],
                sun_plain[0], sun_thick[0], sun_grown[0], lamp_thin[0], lamp_thin[1], lamp_thin[2], lamp_unshadowed[0]);
    GIANT_CHECK(sun_thin[0] > 40 && sun_thin[0] > sun_thin[1] + 15 && sun_thin[1] >= sun_thin[2]);
    GIANT_CHECK(sun_slant[0] > 25 && sun_slant[0] + 5 < sun_thin[0] && sun_slant[1] * 3 < sun_slant[0]);
    GIANT_CHECK(sun_none[0] <= 3 && sun_plain[0] <= 3 && sun_thick[0] <= 3 && sun_grown[0] <= 3);
    GIANT_CHECK(lamp_thin[0] > 40 && lamp_thin[0] > lamp_thin[1] + 15 && lamp_thin[1] >= lamp_thin[2]);
    GIANT_CHECK(lamp_unshadowed[0] <= 3);
    GIANT_CHECK(!device->device_lost() && device->validation_errors() == 0);
    device->destroy(target);
}

GIANT_TEST("render: d3d12 skin's transmission map lets the sun and a lamp through where it is white, the same at any "
           "size; black, thick or nothing let through stays dark") {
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
    // An ear's 5 mm of skin, a person's look (its profile alone lets almost nothing
    // through 5 mm: 3.4 mm of it), seen from 0.5 m above and lit only from below.
    const TextureId white = renderer->add_texture(material_desc(4, 4, rhi::Format::rgba8_unorm), std::vector<u8>(64, 255));
    const TextureId black = renderer->add_texture(material_desc(4, 4, rhi::Format::rgba8_unorm), std::vector<u8>(64, 0));
    const TextureId grey = renderer->add_texture(material_desc(4, 4, rhi::Format::rgba8_unorm), std::vector<u8>(64, 178));
    GIANT_CHECK(white != k_no_texture && black != k_no_texture && grey != k_no_texture);
    std::vector<Instance> instances(1);
    instances[0].mesh = renderer->builtin(BuiltinMesh::cube);
    instances[0].position = DVec3{300.0, 0.0, 0.0};
    instances[0].scale = {1.0f, 0.005f, 1.0f};
    std::vector<Material> materials(1);
    materials[0].base_color = {0.8f, 0.8f, 0.8f};
    materials[0].roughness = 0.6f;
    materials[0].skin_look = 0;
    std::vector<SkinLook> looks(1);
    looks[0].transmission_map = white;
    FrameInput frame = measured_frame();
    frame.settings.auto_exposure = false;
    frame.settings.bloom = false;
    frame.settings.gi = false;
    frame.settings.physical_sky = false;
    frame.settings.reflections = false;
    frame.settings.screen_space_reflections = false;
    frame.settings.antialiasing = false;
    frame.settings.ambient_occlusion = false;
    frame.settings.contact_shadows = false;
    frame.view.orientation = quat_from_axis_angle({1.0f, 0.0f, 0.0f}, -1.5707963f);
    frame.lighting.background = {0.0f, 0.0f, 0.0f};
    frame.lighting.sky_light = {0.0f, 0.0f, 0.0f};
    frame.lighting.ground_light = {0.0f, 0.0f, 0.0f};
    std::vector<LocalLight> lights(1);
    lights[0].range = 3.0f;
    lights[0].intensity = 0.8f;
    lights[0].shadow_id = 1;
    Vec3 sun_direction = normalize_or_zero(Vec3{0.1f, -1.0f, 0.05f});
    float sun_power = 8.0f;
    // `top`: the slab's top face's height; the camera 0.5 m over it (times `size`), the lamp
    // 0.3 m under its bottom.
    std::vector<u8> image;
    double camera_x = 300.0;
    double camera_up = 0.5;
    const auto draw = [&](bool sun, bool lamp, double top, double size) {
        frame.instances = instances;
        frame.materials = materials;
        frame.skin_looks = looks;
        frame.view.position = {camera_x, top + camera_up * size, 0.0};
        lights[0].position = {300.0, top - instances[0].scale.y - 0.3 * size, 0.0};
        lights[0].range = static_cast<float>(3.0 * size);
        lights[0].intensity = static_cast<float>(0.8 * size * size);
        frame.lighting.sun_direction = sun ? sun_direction : Vec3{0.0f, 1.0f, 0.0f};
        frame.lighting.sun_light = sun ? Vec3{sun_power, sun_power, sun_power} : Vec3{0.0f, 0.0f, 0.0f};
        frame.lights = lamp ? std::span<const LocalLight>(lights) : std::span<const LocalLight>();
        int quiet = 0;
        for (int i = 0; i < 64 && (i < 16 || quiet < 4); ++i) {
            rhi::CommandList* cmd = device->begin_frame(nullptr);
            GIANT_CHECK(cmd != nullptr);
            if (cmd != nullptr) {
                renderer->render(*cmd, target, frame);
                device->end_frame();
            }
            const RenderStats& st = renderer->last_stats();
            quiet = st.streamed_in == 0 && st.waiting == 0 && st.shadow_waiting == 0 && st.local_shadow_waiting == 0
                        ? quiet + 1
                        : 0;
        }
        device->wait_idle();
        image = device->read_texture(target);
        const usize i = (static_cast<usize>(k_h / 2) * k_w + k_w / 2) * 4;
        return i + 2 < image.size() ? std::array<int, 3>{image[i], image[i + 1], image[i + 2]}
                                    : std::array<int, 3>{-1, -1, -1};
    };
    const auto red_at = [&](int dx) {
        const usize i = (static_cast<usize>(k_h / 2) * k_w + static_cast<usize>(k_w / 2 + dx)) * 4;
        return i < image.size() ? int{image[i]} : -1;
    };
    // The least red down a column of 49 pixels (one stretch of the slab's edge).
    const auto least_red_at = [&](int dx) {
        int least = 255;
        for (int y = static_cast<int>(k_h / 2) - 24; y <= static_cast<int>(k_h / 2) + 24; ++y) {
            const usize i = (static_cast<usize>(y) * k_w + static_cast<usize>(k_w / 2 + dx)) * 4;
            least = i < image.size() ? std::min(least, int{image[i]}) : -1;
        }
        return least;
    };
    const double thin_top = 0.0025;
    // What comes through against what a lit side gives back, the sun turned round (its shine
    // aside: a rough face): some 0.38 of the red, as measured in Character Creator 5.
    const auto linear = [](int v) { return std::pow((static_cast<double>(v) / 255.0 + 0.055) / 1.055, 2.4); };
    frame.settings.tone_mapper = ToneMapper::linear;
    sun_power = 2.5f;
    const auto dim_map = draw(true, false, thin_top, 1.0);
    sun_direction = sun_direction * -1.0f;
    const auto lit = draw(true, false, thin_top, 1.0);
    sun_direction = sun_direction * -1.0f;
    // The same whichever way the far side faces the light (its lit side takes half at 60
    // degrees), as an ear's outer rim glows whole.
    const Vec3 above = sun_direction;
    sun_direction = normalize_or_zero(Vec3{0.866f, -0.5f, 0.0f});
    const auto slant_map = draw(true, false, thin_top, 1.0);
    sun_direction = above;
    // A finger's share of the map (0.7): nothing shows, as there.
    looks[0].transmission_map = grey;
    const auto finger_map = draw(true, false, thin_top, 1.0);
    looks[0].transmission_map = white;
    sun_power = 8.0f;
    frame.settings.tone_mapper = FrameInput{}.settings.tone_mapper;
    const double through_red = linear(dim_map[0]) / linear(lit[0]);
    std::printf("    through against lit: %d %d %d, lit %d %d %d: %.3f of the red\n", dim_map[0], dim_map[1], dim_map[2],
                lit[0], lit[1], lit[2], through_red);
    GIANT_CHECK(lit[0] < 250 && through_red > 0.2 && through_red < 0.42);
    GIANT_CHECK(linear(dim_map[1]) < 0.3 * linear(dim_map[0])); // (red, not salmon)
    std::printf("    at 60 degrees %d %d %d, a finger's share %d\n", slant_map[0], slant_map[1], slant_map[2], finger_map[0]);
    GIANT_CHECK(std::abs(slant_map[0] - dim_map[0]) <= 12);
    GIANT_CHECK(finger_map[0] <= 3);
    const auto sun_map = draw(true, false, thin_top, 1.0);
    const auto lamp_map = draw(false, true, thin_top, 1.0);
    // Up to the edge of the ear as the lamp sees it: the camera 10 cm over the slab, 1 cm in
    // from its edge (about 1.8 mm a pixel: the edge some 5 pixels right of the middle). The
    // glow holds to the edge (the lamp's tile taps past it are left out, not the pixel), and
    // fades by no more than its light does there.
    camera_x = 300.5 - 0.01;
    camera_up = 0.1;
    frame.view.near_plane = 0.01f;
    draw(false, true, thin_top, 1.0);
    const int lamp_inside = red_at(-16); // about 4 cm in
    const int lamp_by_edge = red_at(4);  // about 2 mm in
    // The sun's pages the same, all along the edge: their texels lie across it at a slant, so
    // the pixels down the column meet it at every part of a texel.
    draw(true, false, thin_top, 1.0);
    frame.view.near_plane = View{}.near_plane;
    const int sun_inside = least_red_at(-16);
    const int sun_by_edge = least_red_at(4);
    camera_x = 300.0;
    camera_up = 0.5;
    looks[0].transmission_map = k_no_texture; // the profile alone: next to nothing through 5 mm
    const auto sun_profile = draw(true, false, thin_top, 1.0);
    looks[0].transmission_map = black;
    const auto sun_black = draw(true, false, thin_top, 1.0);
    looks[0].transmission_map = white;
    looks[0].transmission = 0.0f;
    const auto sun_none = draw(true, false, thin_top, 1.0);
    looks[0].transmission = 1.0f;
    // As thick as a body (her head behind a backlit ear): nothing gets through, sun or lamp.
    instances[0].scale.y = 0.3f;
    instances[0].position.y = thin_top - 0.15;
    const auto sun_thick = draw(true, false, thin_top, 1.0);
    const auto lamp_thick = draw(false, true, thin_top, 1.0);
    // A character grown 10x (sized): her ear 50 mm thick glows as a person's 5 mm one does;
    // her 3 m thick body still lets nothing through.
    materials[0].skin_sized = true;
    instances[0].scale = {10.0f, 0.05f, 10.0f};
    instances[0].position.y = 0.025 - 0.025;
    const auto sun_grown = draw(true, false, 0.025, 10.0);
    const auto lamp_grown = draw(false, true, 0.025, 10.0);
    instances[0].scale.y = 3.0f;
    instances[0].position.y = 0.025 - 1.5;
    const auto sun_grown_thick = draw(true, false, 0.025, 10.0);
    std::printf("    transmission map: sun %d %d %d, lamp %d %d %d, profile %d, black %d, none %d, thick %d (lamp %d); "
                "grown sun %d %d %d, lamp %d, thick %d\n",
                sun_map[0], sun_map[1], sun_map[2], lamp_map[0], lamp_map[1], lamp_map[2], sun_profile[0], sun_black[0],
                sun_none[0], sun_thick[0], lamp_thick[0], sun_grown[0], sun_grown[1], sun_grown[2], lamp_grown[0],
                sun_grown_thick[0]);
    std::printf("    lamp's glow 4 cm in from the edge %d, by the edge %d\n", lamp_inside, lamp_by_edge);
    GIANT_CHECK(lamp_inside > 30 && lamp_by_edge * 2 > lamp_inside);
    std::printf("    the sun's: least 4 cm in %d, least by the edge %d\n", sun_inside, sun_by_edge);
    GIANT_CHECK(sun_inside > 30 && sun_by_edge * 2 > sun_inside);
    GIANT_CHECK(sun_map[0] > 60 && sun_map[0] > sun_map[1] + 15 && sun_map[1] >= sun_map[2]);
    GIANT_CHECK(lamp_map[0] > 40 && lamp_map[0] > lamp_map[1] + 15 && lamp_map[1] >= lamp_map[2]);
    GIANT_CHECK(sun_profile[0] * 2 < sun_map[0]);
    GIANT_CHECK(sun_black[0] <= 3 && sun_none[0] <= 3 && sun_thick[0] <= 3 && lamp_thick[0] <= 3);
    GIANT_CHECK(std::abs(sun_grown[0] - sun_map[0]) <= 12 && sun_grown[0] > sun_grown[1] + 15);
    GIANT_CHECK(lamp_grown[0] > 40 && sun_grown_thick[0] <= 3);
    GIANT_CHECK(!device->device_lost() && device->validation_errors() == 0);
    renderer->remove_texture(white);
    renderer->remove_texture(black);
    renderer->remove_texture(grey);
    device->destroy(target);
}

GIANT_TEST("render: d3d12 an eye: a black pupil in a coloured iris with a dark rim on the white, wet, the iris "
           "shifting under its cornea as the view turns") {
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
    // A 1 m square as the eye (its uvs 0 to 1: the iris in the middle, 0.2
    // wide each way), seen from 0.5 m.
    std::vector<Instance> instances(1);
    instances[0].mesh = renderer->builtin(BuiltinMesh::plane);
    instances[0].position = DVec3{300.0, 0.0, 0.0};
    std::vector<Material> materials(1);
    materials[0].base_color = {0.9f, 0.9f, 0.9f};
    materials[0].roughness = 0.9f;
    materials[0].eye_look = 0;
    std::vector<EyeLook> looks(1);
    looks[0].iris_radius = 0.2f;
    looks[0].iris_color = {0.1f, 0.3f, 0.9f};
    looks[0].shade = 0.0f;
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
    frame.view.position = {300.0, 0.5, 0.0};
    frame.view.orientation = quat_from_axis_angle({1.0f, 0.0f, 0.0f}, -1.5707963f);
    frame.lighting.background = {0.0f, 0.0f, 0.0f};
    frame.lighting.sun_direction = normalize_or_zero(Vec3{0.0f, 1.0f, 1.0f}); // (its highlight away from what is sampled)
    frame.lighting.sun_light = {3.0f, 3.0f, 3.0f};
    frame.lighting.sky_light = {0.0f, 0.0f, 0.0f};
    frame.lighting.ground_light = {0.0f, 0.0f, 0.0f};
    const auto draw = [&] {
        frame.instances = instances;
        frame.materials = materials;
        frame.eye_looks = looks;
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
    const auto at = [](const std::vector<u8>& image, u32 x, u32 y) {
        const usize i = (static_cast<usize>(y) * k_w + x) * 4;
        return i + 2 < image.size() ? std::array<int, 3>{image[i], image[i + 1], image[i + 2]}
                                    : std::array<int, 3>{-1, -1, -1};
    };
    // The first dark run down the middle column with lit rows above it
    // (not the background past the square's far edge): the pupil's rows.
    const auto pupil_rows = [&](const std::vector<u8>& image) {
        int first = -1, last = -1;
        bool lit = false;
        for (u32 y = 0; y < k_h; ++y) {
            const auto p = at(image, k_w / 2, y);
            const bool dark = p[0] >= 0 && std::max({p[0], p[1], p[2]}) < 24;
            if (!dark) {
                if (first >= 0) break;
                lit = true;
            } else if (lit) {
                if (first < 0) first = static_cast<int>(y);
                last = static_cast<int>(y);
            }
        }
        return std::array<int, 2>{first, last};
    };
    const std::vector<u8> on = draw();
    const auto centre = at(on, 32, 32);
    const auto iris = at(on, 20, 32); // about 0.6 of the iris radius out
    const auto white = at(on, 4, 32);
    const auto rows = pupil_rows(on);
    // The rim: the darkest of the iris's outer part and just past it.
    int rim = 255;
    for (u32 x = 8; x <= 16; ++x) rim = std::min(rim, at(on, x, 32)[2]);
    // Straight under the sun, seen from where its light mirrors: the wet
    // cornea's highlight over the black pupil.
    frame.lighting.sun_direction = {0.0f, 1.0f, 0.0f};
    const auto glint = at(draw(), 32, 32);
    frame.lighting.sun_direction = normalize_or_zero(Vec3{0.0f, 1.0f, 1.0f});
    // Not an eye: the plain white all over.
    materials[0].eye_look = k_no_eye_look;
    const auto plain = at(draw(), 32, 32);
    // A look that is not there: plain too. An eye that is also skin: an eye.
    materials[0].eye_look = 5;
    const auto missing = at(draw(), 32, 32);
    materials[0].eye_look = 0;
    materials[0].skin_look = 0;
    const std::vector<SkinLook> skins(1);
    frame.skin_looks = skins;
    const auto both = at(draw(), 32, 32);
    const auto both_iris = at(draw(), 20, 32);
    materials[0].skin_look = k_no_skin_look;
    frame.skin_looks = {};
    // The darkening's reach (Character Creator's Limbus Dark Scale): the iris darker toward its
    // edge from limbal_from on, the iris inside that and the white past the edge untouched.
    {
        looks[0].limbal_darkness = 0.0f;
        const std::vector<u8> none = draw();
        looks[0].limbal_darkness = 1.0f;
        looks[0].limbal_from = 0.4f;
        looks[0].limbal_to = 1.2f;
        const std::vector<u8> reach = draw();
        const int inner[2] = {at(none, 27, 32)[2], at(reach, 27, 32)[2]}; // about 0.25 of the radius out
        const int outer[2] = {at(none, 16, 32)[2], at(reach, 16, 32)[2]}; // about 0.8
        const int past[2] = {at(none, 4, 32)[2], at(reach, 4, 32)[2]};    // the white
        std::printf("    reach: inner %d -> %d, outer %d -> %d, white %d -> %d\n", inner[0], inner[1], outer[0], outer[1], past[0],
                    past[1]);
        GIANT_CHECK(std::abs(inner[0] - inner[1]) <= 3 && outer[1] + 15 < outer[0] && std::abs(past[0] - past[1]) <= 3);
        // (Stressed: a reach whose start is past its end, or out of range, draws and stays in range.)
        looks[0].limbal_from = 9.0f;
        looks[0].limbal_to = -1.0f;
        const std::vector<u8> odd = draw();
        GIANT_CHECK(std::abs(at(odd, 4, 32)[2] - past[0]) <= 3);
        looks[0].limbal_from = 0.0f;
        looks[0].limbal_to = 0.0f;
        looks[0].limbal_darkness = EyeLook{}.limbal_darkness;
    }
    // A painted iris's soft edge (Character Creator's iris fading into its white): over its band it
    // gives way to the white's colour, whole at white_to, and the painted colour comes back as far
    // past it; inside and far out untouched. (Painted here with no map: the material's white.)
    {
        looks[0].painted = true;
        const std::vector<u8> sharp = draw();
        looks[0].white_from = 0.6f;
        looks[0].white_to = 0.8f;
        looks[0].white_color = {0.05f, 0.05f, 0.6f};
        const std::vector<u8> soft = draw();
        const auto band = at(soft, 16, 32); // about 0.8 of the radius out: its middle
        const auto band_was = at(sharp, 16, 32);
        std::printf("    soft edge: band %d %d %d (was %d %d %d), inside %d -> %d, white %d -> %d\n", band[0], band[1], band[2],
                    band_was[0], band_was[1], band_was[2], at(sharp, 27, 32)[0], at(soft, 27, 32)[0], at(sharp, 4, 32)[0],
                    at(soft, 4, 32)[0]);
        GIANT_CHECK(band[0] + 40 < band_was[0] && band[2] > band[0] + 40);
        GIANT_CHECK(std::abs(at(sharp, 27, 32)[0] - at(soft, 27, 32)[0]) <= 3 && std::abs(at(sharp, 4, 32)[0] - at(soft, 4, 32)[0]) <= 3);
        // (Stressed: its start past its end, out of range or NaN: draws, the white far out untouched.)
        for (const float odd : {-1.0f, 9.0f, std::numeric_limits<float>::quiet_NaN()}) {
            looks[0].white_from = 9.0f;
            looks[0].white_to = odd;
            const std::vector<u8> stressed = draw();
            GIANT_CHECK(std::abs(at(stressed, 4, 32)[0] - at(sharp, 4, 32)[0]) <= 3);
        }
        // (A NaN or out-of-range white: the default's, in range.)
        looks[0].white_from = 0.6f;
        looks[0].white_to = 0.8f;
        looks[0].white_color = {std::numeric_limits<float>::quiet_NaN(), 9.0f, -1.0f};
        const auto odd_white = at(draw(), 16, 32);
        GIANT_CHECK(odd_white[1] >= odd_white[2] && std::abs(at(draw(), 4, 32)[0] - at(sharp, 4, 32)[0]) <= 3);
        looks[0].white_from = 0.0f;
        looks[0].white_to = 0.0f;
        looks[0].painted = false;
    }
    // From 45 degrees (the camera toward +Z of it): the pupil shows nearer
    // the viewer than it does with no depth under the cornea.
    frame.view.position = {300.0, 0.35, 0.35};
    frame.view.orientation = quat_from_axis_angle({1.0f, 0.0f, 0.0f}, -0.7853982f);
    frame.lighting.sun_direction = normalize_or_zero(Vec3{1.0f, 1.0f, 0.0f});
    looks[0].iris_depth = 0.45f;
    const auto deep = pupil_rows(draw());
    looks[0].iris_depth = 0.0f;
    const auto flat = pupil_rows(draw());
    // The same with the square turned a quarter round (its u along the
    // view now): the shift is the eye's, not the uvs'.
    instances[0].rotation = quat_from_axis_angle({0.0f, 1.0f, 0.0f}, 1.5707963f);
    const auto flat_turned = pupil_rows(draw());
    looks[0].iris_depth = 0.45f;
    const auto deep_turned = pupil_rows(draw());
    instances[0].rotation = Quat{};
    std::printf("    eye: centre %d %d %d, iris %d %d %d, rim %d, white %d %d %d, pupil rows %d-%d, glint %d, plain %d; "
                "from the side: rows %d-%d deep, %d-%d flat, turned %d-%d deep, %d-%d flat; missing %d, both %d\n",
                centre[0], centre[1], centre[2], iris[0], iris[1], iris[2], rim, white[0], white[1], white[2], rows[0],
                rows[1], glint[0], plain[0], deep[0], deep[1], flat[0], flat[1], deep_turned[0], deep_turned[1], flat_turned[0],
                flat_turned[1], missing[0], both[0]);
    GIANT_CHECK(std::max({centre[0], centre[1], centre[2]}) < 12);
    GIANT_CHECK(iris[2] > iris[0] + 40 && iris[2] > 60);
    GIANT_CHECK(rim + 15 < iris[2]);
    GIANT_CHECK(white[0] > 120 && std::abs(white[0] - white[2]) <= 3);
    GIANT_CHECK(rows[0] > 20 && rows[1] < 44 && rows[1] - rows[0] >= 6 && std::abs(rows[0] + rows[1] - 63) <= 2);
    GIANT_CHECK(glint[0] > 150);
    GIANT_CHECK(std::abs(plain[0] - white[0]) <= 3 && std::abs(plain[0] - plain[2]) <= 3);
    GIANT_CHECK(flat[0] >= 0 && deep[0] >= 0 && deep[0] + deep[1] >= flat[0] + flat[1] + 4);
    GIANT_CHECK(flat_turned[0] >= 0 && deep_turned[0] >= 0 &&
                deep_turned[0] + deep_turned[1] >= flat_turned[0] + flat_turned[1] + 4);
    GIANT_CHECK(std::abs(missing[0] - plain[0]) <= 3);
    GIANT_CHECK(std::max({both[0], both[1], both[2]}) < 12 && both_iris[2] > both_iris[0] + 40);
    // The tear line: beside skin drawn over the eye, on the one side the look has its lower lid,
    // wherever that edge is; nothing out on the eye, and nothing beside what is not skin.
    {
        frame.view.position = {300.0, 0.5, 0.0};
        frame.view.orientation = quat_from_axis_angle({1.0f, 0.0f, 0.0f}, -1.5707963f);
        frame.lighting.sun_direction = normalize_or_zero(Vec3{0.0f, 1.0f, -1.0f}); // (from over the eye: down on the line)
        const std::vector<SkinLook> lid_skin(1);
        frame.skin_looks = lid_skin;
        materials.push_back(Material{});
        materials[1].base_color = {0.0f, 0.0f, 0.0f};
        materials[1].roughness = 1.0f;
        materials[1].skin_look = 0;
        instances.push_back(instances[0]);
        instances[1].material = 1;
        looks[0].tear_width = 0.1f;
        // The rows down a column over the white where the picture with the line is brighter: how
        // many, and the last of them.
        const auto line = [&](double edge, float angle, float strength) {
            instances[1].position = DVec3{300.0, 0.005, edge + 0.5}; // (over the eye from z `edge` on)
            looks[0].lid_angle = angle;
            looks[0].tear_line = 0.0f;
            const std::vector<u8> none = draw();
            looks[0].tear_line = strength;
            const std::vector<u8> wet = draw();
            std::array<int, 4> out{0, -1, 0, 0}; // brighter rows, the last, the most, darker rows
            for (u32 y = 0; y < k_h; ++y) {
                const int by = at(wet, 5, y)[1] - at(none, 5, y)[1];
                if (by > 3) {
                    ++out[0];
                    out[1] = static_cast<int>(y);
                    out[2] = std::max(out[2], by);
                }
                if (by < -3) ++out[3];
            }
            return out;
        };
        int sides_lit = 0;
        float down = 0.0f;
        for (const float angle : {0.0f, 180.0f, 90.0f, -90.0f}) {
            const auto l = line(0.25, angle, 1.0f);
            std::printf("    tear line, lid at %g: %d rows to %d, by %d, darker %d\n", static_cast<double>(angle), l[0], l[1], l[2], l[3]);
            if (l[0] > 0) {
                ++sides_lit;
                down = angle;
            }
        }
        GIANT_CHECK(sides_lit == 1 && down != 90.0f && down != -90.0f);
        const auto low = line(0.25, down, 1.0f);
        const auto high = line(0.05, down, 1.0f); // (the lid risen, as in a blink)
        const auto faint = line(0.25, down, 0.05f); // (leans too little to catch this sun)
        // (Clear water: it shines, and the white under it is lit as it was. Its plain light alone.)
        frame.settings.debug_view = DebugView::diffuse_light;
        const auto plain_light = line(0.25, down, 1.0f);
        frame.settings.debug_view = DebugView::lit;
        std::printf("    tear line: open %d rows to %d, risen %d to %d, a twentieth as high by %d of %d; plain light %d rows brighter, %d darker\n",
                    low[0], low[1], high[0], high[1], faint[2], low[2], plain_light[0], plain_light[3]);
        GIANT_CHECK(low[0] >= 1 && low[0] <= 13 && low[3] == 0);
        GIANT_CHECK(high[0] >= 1 && high[0] <= 13 && high[1] + 8 <= low[1]);
        GIANT_CHECK(faint[2] < low[2]);
        GIANT_CHECK(plain_light[0] == 0 && plain_light[3] == 0);
        materials[1].skin_look = k_no_skin_look;
        GIANT_CHECK(line(0.25, down, 1.0f)[0] == 0);
        // (Nor beside skin of someone of another size: a person before a giantess's eye.)
        materials[1].skin_look = 0;
        instances[1].scale = {0.9f, 0.9f, 0.9f};
        GIANT_CHECK(line(0.2, down, 1.0f)[0] == 0);
        instances[1].scale = {1.0f, 1.0f, 1.0f};
        // (Small on screen, and seen along the eye: it draws.)
        materials[1].skin_look = 0;
        looks[0].tear_line = 1.0f;
        for (const DVec3& from : {DVec3{300.0, 30.0, 0.0}, DVec3{300.0, 0.001, 0.0}}) {
            frame.view.position = from;
            GIANT_CHECK(!draw().empty());
        }
        // (Two shaders share the screen, ps_people where skin and eyes may be and ps_main for the rest: a plain thing
        // is the same in either, and neither leaves a pixel out.)
        looks[0].tear_line = 0.0f;
        frame.view.position = {300.0, 0.5, 0.0};
        materials[1].base_color = {0.4f, 0.4f, 0.4f};
        frame.lighting.background = {1.0f, 0.0f, 1.0f};
        const RenderSettings before = frame.settings;
        for (const int kind : {0, 1, 2, 3}) { // (2 and 3 with every target shading has: gloss, reflections, skin's light set aside)
            const bool eye = (kind & 1) == 0;
            const bool all = kind >= 2;
            frame.settings.reflections = all;
            frame.settings.screen_space_reflections = all;
            frame.settings.subsurface_scattering = all;
            materials[0].eye_look = eye ? 0u : k_no_eye_look;
            instances[1].position = DVec3{300.0, 0.005, 50.0};
            const std::vector<u8> alone = draw();
            GIANT_CHECK(renderer->last_stats().people_pass == eye);
            instances[1].position = DVec3{300.0, 0.005, 0.25 + 0.5};
            materials[1].skin_look = k_no_skin_look;
            const std::vector<u8> by_plain = draw();
            materials[1].skin_look = 0;
            const std::vector<u8> by_skin = draw();
            GIANT_CHECK(renderer->last_stats().people_pass);
            int shared = 0; // pixels of the thing under the lid
            int other = 0;  // of those, not the same by skin as by a plain lid
            int lid = 0;
            int empty = 0; // background shown through
            for (u32 y = 1; y + 1 < k_h; ++y) {
                for (u32 x = 0; x < k_w; ++x) {
                    const auto far_off = [&](const std::vector<u8>& image, u32 row) {
                        const auto was = at(alone, x, row);
                        const auto now = at(image, x, row);
                        return std::max({std::abs(was[0] - now[0]), std::abs(was[1] - now[1]), std::abs(was[2] - now[2])}) > (all ? 8 : 1); // (reflections of the lid itself)
                    };
                    const auto p = at(by_skin, x, y);
                    empty += p[0] > 200 && p[1] < 30 && p[2] > 200 ? 1 : 0;
                    if (far_off(by_plain, y - 1) || far_off(by_plain, y) || far_off(by_plain, y + 1)) {
                        ++lid;
                    } else {
                        ++shared;
                        other += far_off(by_skin, y) ? 1 : 0;
                    }
                }
            }
            std::printf("    %s beside skin%s: %d pixels, %d not as beside a plain thing; lid %d, background through %d\n",
                        eye ? "an eye" : "a plain thing", all ? " (all targets)" : "", shared, other, lid, empty);
            GIANT_CHECK(shared > 500 && lid > 100 && other == 0 && empty == 0);
        }
        // (A speck of skin over a plain thing: a few squares of the screen are the other shader's, and the thing is the
        // same across their edges.)
        materials[0].eye_look = k_no_eye_look;
        for (const bool all : {false, true}) {
            frame.settings.reflections = all;
            frame.settings.screen_space_reflections = all;
            frame.settings.subsurface_scattering = all;
            instances[1].scale = {0.02f, 0.02f, 0.02f};
            instances[1].position = DVec3{300.0, 0.005, 50.0};
            const std::vector<u8> alone = draw();
            GIANT_CHECK(!renderer->last_stats().people_pass);
            instances[1].position = DVec3{300.1, 0.005, 0.1};
            const std::vector<u8> speck = draw();
            const u32 squares = renderer->last_stats().people_pixels;
            int changed = 0;
            int by_edges = 0; // of those, along the squares' edges or past them
            for (u32 y = 0; y < k_h; ++y) {
                for (u32 x = 0; x < k_w; ++x) {
                    const auto was = at(alone, x, y);
                    const auto now = at(speck, x, y);
                    const int one = std::max({std::abs(was[0] - now[0]), std::abs(was[1] - now[1]), std::abs(was[2] - now[2])}) > 2 ? 1 : 0;
                    changed += one;
                    by_edges += (x % 8 == 0 || x % 8 == 7) || (y % 8 == 0 || y % 8 == 7) ? one : 0;
                }
            }
            std::printf("    a speck of skin%s: %u of %u pixels by people's shader, %d changed, %d by the squares' edges\n", all ? " (all targets)" : "", squares, k_w * k_h, changed, by_edges);
            GIANT_CHECK(squares >= 64 && squares < k_w * k_h / 2);
            GIANT_CHECK(changed < 30 && by_edges == 0);
        }
        instances[1].scale = {1.0f, 1.0f, 1.0f};
        materials[0].eye_look = 0;
        frame.lighting.background = {};
        frame.settings = before;
        instances.pop_back();
        materials.pop_back();
        frame.skin_looks = {};
        looks[0].tear_line = 0.0f;
        looks[0].lid_angle = 0.0f;
    }
    // The upper lid's shade: the white darkened toward lid_color on the lid's side of the eye
    // alone, whichever way round the uvs the lid lies.
    {
        frame.view.position = {300.0, 0.5, 0.0};
        frame.view.orientation = quat_from_axis_angle({1.0f, 0.0f, 0.0f}, -1.5707963f);
        frame.lighting.sun_direction = normalize_or_zero(Vec3{0.0f, 1.0f, 1.0f});
        looks[0].iris_depth = 0.35f;
        constexpr std::array<std::array<u32, 2>, 4> k_sides{{{4, 32}, {59, 32}, {32, 4}, {32, 59}}};
        const auto sides = [&] {
            const std::vector<u8> image = draw();
            std::array<int, 4> out{};
            for (usize i = 0; i < 4; ++i) out[i] = at(image, k_sides[i][0], k_sides[i][1])[0];
            return out;
        };
        const std::array<int, 4> open = sides();
        looks[0].lid_shade = 0.8f;
        looks[0].lid_color = {0.0f, 0.0f, 0.0f};
        looks[0].lid_from = 0.05f;
        looks[0].lid_to = 0.3f;
        std::array<int, 4> darkest{}; // which side each angle darkened
        const std::array<float, 4> angles{0.0f, 180.0f, 90.0f, -90.0f};
        for (usize a = 0; a < 4; ++a) {
            looks[0].lid_angle = angles[a];
            const std::array<int, 4> lid = sides();
            int most = 0, others = 0;
            for (usize i = 0; i < 4; ++i) {
                const int drop = open[i] - lid[i];
                if (drop > open[static_cast<usize>(darkest[a])] - lid[static_cast<usize>(darkest[a])]) darkest[a] = static_cast<int>(i);
                most = std::max(most, drop);
            }
            for (usize i = 0; i < 4; ++i) {
                if (static_cast<int>(i) != darkest[a]) others = std::max(others, std::abs(open[i] - lid[i]));
            }
            std::printf("    lid at %.0f degrees: sides %d %d %d %d (open %d %d %d %d)\n", angles[a], lid[0], lid[1], lid[2], lid[3],
                        open[0], open[1], open[2], open[3]);
            GIANT_CHECK(most > 40 && others <= 4);
        }
        // (The plane's u runs along +x, its v along +z; looking down, the image's right is +x
        // and its bottom +z: 0 degrees (+v) the bottom, 180 the top, 90 (+u) the right, -90 the left.)
        std::printf("    lid sides darkened: %d %d %d %d\n", darkest[0], darkest[1], darkest[2], darkest[3]);
        GIANT_CHECK(darkest[0] == 3 && darkest[1] == 2 && darkest[2] == 1 && darkest[3] == 0);
    }
    GIANT_CHECK(!device->device_lost() && device->validation_errors() == 0);
    device->destroy(target);
}

GIANT_TEST("render: d3d12 hair cards: a highlight across the strands and not along them, light from behind "
           "glowing through, darker roots, strands apart that fade when finer than a pixel") {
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
    // A 1 m square as one card (its uvs 0 to 1), seen from 0.5 m straight above.
    std::vector<Instance> instances(1);
    instances[0].mesh = renderer->builtin(BuiltinMesh::plane);
    instances[0].position = DVec3{300.0, 0.0, 0.0};
    std::vector<Material> materials(1);
    materials[0].base_color = {0.5f, 0.3f, 0.1f};
    materials[0].roughness = 0.4f;
    materials[0].hair_card_look = 0;
    std::vector<HairCardLook> looks(1);
    looks[0].shine = 4.0f;
    looks[0].second_shine = 0.0f;
    looks[0].shift = 0.0f;
    looks[0].backlight = 0.0f;
    looks[0].root_darkness = 0.0f;
    looks[0].variation = 0.0f;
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
    frame.view.position = {300.0, 0.5, 0.0};
    frame.view.orientation = quat_from_axis_angle({1.0f, 0.0f, 0.0f}, -1.5707963f);
    frame.lighting.background = {0.0f, 0.0f, 0.0f};
    frame.lighting.sun_light = {3.0f, 3.0f, 3.0f};
    frame.lighting.sky_light = {0.0f, 0.0f, 0.0f};
    frame.lighting.ground_light = {0.0f, 0.0f, 0.0f};
    const auto draw = [&](Vec3 sun) {
        frame.lighting.sun_direction = normalize_or_zero(sun);
        frame.instances = instances;
        frame.materials = materials;
        frame.hair_card_looks = looks;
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
    // A pixel's three channels summed (-1: no image).
    const auto at = [](const std::vector<u8>& image, u32 x, u32 y) {
        const usize i = (static_cast<usize>(y) * k_w + x) * 4;
        return i + 2 < image.size() ? image[i] + image[i + 1] + image[i + 2] : -1;
    };
    const Vec3 over_x{1.0f, 1.0f, 0.0f}; // the sun 45 degrees off, toward +X
    const Vec3 over_z{0.0f, 1.0f, 1.0f}; // and toward +Z
    const Vec3 above{0.0f, 1.0f, 0.0f};
    // The highlight: seen from above, the half vector leans the sun's way.
    // Across the strands it stays square to them (the band is on the
    // middle); along them it does not (no highlight). Which of X and Z
    // the strands run along is the square's uvs' to say: `along_u` swaps them.
    const int v_x = at(draw(over_x), 32, 32);
    const int v_z = at(draw(over_z), 32, 32);
    looks[0].along_u = true;
    const int u_x = at(draw(over_x), 32, 32);
    const int u_z = at(draw(over_z), 32, 32);
    looks[0].along_u = false;
    // Not hair cards (or a look that is not there): the same from both.
    materials[0].hair_card_look = k_no_hair_card_look;
    const int plain_x = at(draw(over_x), 32, 32);
    const int plain_z = at(draw(over_z), 32, 32);
    materials[0].hair_card_look = 5;
    const int missing_x = at(draw(over_x), 32, 32);
    materials[0].hair_card_look = 0;
    // The sun behind the card: dark, but for the backlight.
    looks[0].shine = 0.0f;
    const int behind_dark = at(draw({0.0f, -1.0f, 0.0f}), 32, 32);
    looks[0].backlight = 1.0f;
    const int behind_lit = at(draw({0.0f, -1.0f, 0.0f}), 32, 32);
    looks[0].backlight = 0.0f;
    // A lamp 45 degrees off the middle lights it as the sun does (the band
    // across the strands); one under the card, casting no shadow, not at
    // all, whatever the backlight (nothing says what is in the way).
    looks[0].shine = 4.0f;
    const Vec3 sun_light = frame.lighting.sun_light;
    frame.lighting.sun_light = {0.0f, 0.0f, 0.0f};
    std::vector<LocalLight> lights(1);
    lights[0].range = 4.0f;
    lights[0].position = {300.5, 0.5, 0.0};
    frame.lights = lights;
    const int lamp_x = at(draw(above), 32, 32);
    lights[0].position = {300.0, 0.5, 0.5};
    const int lamp_z = at(draw(above), 32, 32);
    looks[0].backlight = 1.0f;
    lights[0].position = {300.0, -0.5, 0.0};
    const int lamp_under = at(draw(above), 32, 32);
    looks[0].backlight = 0.0f;
    looks[0].shine = 0.0f;
    frame.lights = {};
    frame.lighting.sun_light = sun_light;
    // The roots: one end of the strands' axis darker, the other with `flip`.
    looks[0].root_darkness = 1.0f;
    const std::vector<u8> rooted = draw(above);
    looks[0].flip = true;
    const std::vector<u8> flipped = draw(above);
    looks[0].flip = false;
    looks[0].root_darkness = 0.0f;
    const int root_x = at(rooted, 56, 32) - at(rooted, 8, 32);
    const int root_y = at(rooted, 32, 56) - at(rooted, 32, 8);
    const int flip_x = at(flipped, 56, 32) - at(flipped, 8, 32);
    const int flip_y = at(flipped, 32, 56) - at(flipped, 32, 8);
    // Strands apart: the middle row and column, the most a pixel differs
    // from the first (across the strands a lot, along them not).
    const auto spread = [&](const std::vector<u8>& image, bool row) {
        int most = 0;
        for (u32 i = 8; i < 56; ++i) {
            most = std::max(most, std::abs((row ? at(image, i, 32) : at(image, 32, i)) - (row ? at(image, 8, 32) : at(image, 32, 8))));
        }
        return most;
    };
    const std::vector<u8> even = draw(above);
    looks[0].variation = 1.0f;
    looks[0].strands = 16.0f;
    const std::vector<u8> streaked = draw(above);
    looks[0].strands = 1024.0f; // several strands a pixel: faded out
    const std::vector<u8> fine = draw(above);
    const int even_most = std::max(spread(even, true), spread(even, false));
    const int streak_across = std::max(spread(streaked, true), spread(streaked, false));
    const int streak_along = std::min(spread(streaked, true), spread(streaked, false));
    const int fine_most = std::max(spread(fine, true), spread(fine, false));
    std::printf("    hair cards: lamp over x %d, over z %d, under %d\n", lamp_x, lamp_z, lamp_under);
    GIANT_CHECK(std::abs(lamp_x - lamp_z) > 30 && (lamp_x > lamp_z) == (v_x > v_z) && lamp_under >= 0 && lamp_under < 12);
    std::printf("    hair cards: strands along v, sun over x %d, over z %d; along u %d, %d; plain %d, %d, missing %d; "
                "behind %d, with backlight %d; roots %d %d, flipped %d %d; strands: even %d, across %d, along %d, fine %d\n",
                v_x, v_z, u_x, u_z, plain_x, plain_z, missing_x, behind_dark, behind_lit, root_x, root_y, flip_x, flip_y,
                even_most, streak_across, streak_along, fine_most);
    GIANT_CHECK(v_x >= 0 && std::abs(v_x - v_z) > 60);
    GIANT_CHECK(std::abs(u_x - u_z) > 60 && (v_x > v_z) != (u_x > u_z));
    GIANT_CHECK(std::abs(plain_x - plain_z) <= 6 && std::abs(missing_x - plain_x) <= 3);
    GIANT_CHECK(behind_dark >= 0 && behind_dark < 12 && behind_lit > 150);
    GIANT_CHECK(std::max(std::abs(root_x), std::abs(root_y)) > 40 && std::min(std::abs(root_x), std::abs(root_y)) <= 9);
    GIANT_CHECK(std::abs(root_x) > std::abs(root_y) ? root_x * flip_x < 0 && std::abs(flip_x) > 40
                                                    : root_y * flip_y < 0 && std::abs(flip_y) > 40);
    GIANT_CHECK(even_most <= 9 && fine_most <= 9 && streak_across > 30 && streak_along <= 9);
    GIANT_CHECK(!device->device_lost() && device->validation_errors() == 0);
    device->destroy(target);
}

GIANT_TEST("render: d3d12 hair cards take the colour painted on their vertices, or on a mesh without bones as one") {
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
    // A 1 m square facing up on one bone, its -X edge painted black and its +X edge white; and the
    // same without bones, painted one mid grey.
    geometry::SkinnedTriangleMesh card;
    for (u32 i = 0; i < 4; ++i) {
        geometry::Vertex v;
        const float x = (i & 1u) != 0 ? 0.5f : -0.5f, z = (i & 2u) != 0 ? 0.5f : -0.5f;
        v.position = {x, 0.0f, z};
        v.normal = {0.0f, 1.0f, 0.0f};
        v.tangent = {1.0f, 0.0f, 0.0f};
        v.uv = {x + 0.5f, z + 0.5f};
        card.mesh.vertices.push_back(v);
        geometry::SkinWeights w{};
        w.weights[0] = 255;
        card.weights.push_back(w);
        card.colors.push_back(x < 0.0f ? 0xFF000000u : 0xFFFFFFFFu);
    }
    card.mesh.indices = {0, 2, 1, 1, 2, 3};
    const MeshId boned = renderer->add_skinned_mesh(geometry::build_skinned_clusters(card), 1);
    GIANT_CHECK(boned != k_no_mesh && renderer->set_pose(boned, std::array<Mat4, 1>{}, geometry::Sphere{{}, 1.0f}));
    geometry::ClusterMesh still = geometry::build_clusters(card.mesh);
    still.paint = geometry::pack_paint(0xFF808080u);
    const MeshId plain = renderer->add_mesh(std::move(still));
    GIANT_CHECK(plain != k_no_mesh);
    std::vector<Instance> instances(1);
    instances[0].position = DVec3{300.0, 0.0, 0.0};
    std::vector<Material> materials(1);
    materials[0].base_color = {0.5f, 0.5f, 0.0f};
    materials[0].roughness = 0.6f;
    materials[0].hair_card_look = 0;
    materials[0].two_sided = true;
    std::vector<HairCardLook> looks(1);
    looks[0].shine = 0.0f;
    looks[0].second_shine = 0.0f;
    looks[0].root_darkness = 0.0f;
    looks[0].variation = 0.0f;
    looks[0].painted_color = {0.0f, 0.0f, 0.5f};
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
    frame.view.position = {300.0, 0.5, 0.0};
    frame.view.orientation = quat_from_axis_angle({1.0f, 0.0f, 0.0f}, -1.5707963f);
    frame.lighting.background = {0.0f, 0.0f, 0.0f};
    frame.lighting.sun_direction = {0.0f, 1.0f, 0.0f};
    frame.lighting.sun_light = {3.0f, 3.0f, 3.0f};
    frame.lighting.sky_light = {0.0f, 0.0f, 0.0f};
    frame.lighting.ground_light = {0.0f, 0.0f, 0.0f};
    // The green and blue of a pixel left, in the middle and right.
    const auto draw = [&](MeshId id, float painted) {
        instances[0].mesh = id;
        looks[0].painted = painted;
        frame.instances = instances;
        frame.materials = materials;
        frame.hair_card_looks = looks;
        for (int i = 0; i < 6; ++i) {
            rhi::CommandList* cmd = device->begin_frame(nullptr);
            GIANT_CHECK(cmd != nullptr);
            if (cmd != nullptr) {
                renderer->render(*cmd, target, frame);
                device->end_frame();
            }
        }
        device->wait_idle();
        const std::vector<u8> image = device->read_texture(target);
        std::array<int, 6> out{};
        for (usize i = 0; i < 3; ++i) {
            const usize p = (usize{32} * k_w + std::array<usize, 3>{8, 32, 55}[i]) * 4;
            out[i * 2] = p + 2 < image.size() ? image[p + 1] : -1;
            out[i * 2 + 1] = p + 2 < image.size() ? image[p + 2] : -1;
        }
        std::printf("    painted %g: green, blue left %d %d, middle %d %d, right %d %d\n", static_cast<double>(painted), out[0], out[1],
                    out[2], out[3], out[4], out[5]);
        return out;
    };
    // Not used: one colour all over, whatever is painted.
    const auto off = draw(boned, 0.0f);
    GIANT_CHECK(off[0] > 100 && off[1] < 60 && std::abs(off[0] - off[4]) <= 3 && std::abs(off[1] - off[5]) <= 3);
    // Whole: the look's colour at the black edge, the hair's own at the white one, both between.
    const auto on = draw(boned, 1.0f);
    GIANT_CHECK(on[1] > on[0] && on[4] > on[5] + 40 && on[0] < on[2] && on[2] < on[4] && on[1] > on[3] && on[3] > on[5]);
    const auto half = draw(boned, 0.5f);
    GIANT_CHECK(half[0] > on[0] + 5 && half[0] < off[0] - 5);
    // Without bones: the one grey, all over; its vertices' own words (how they grow) not read as paint.
    const auto grey = draw(plain, 1.0f);
    GIANT_CHECK(std::abs(grey[0] - grey[4]) <= 3 && std::abs(grey[1] - grey[5]) <= 3 && std::abs(grey[2] - on[2]) <= 8);
    // And with each vertex its own: as the one with bones.
    geometry::ClusterMesh own = geometry::build_clusters(card.mesh);
    geometry::paint_vertices(own, card.mesh.vertices, card.colors);
    const auto stood = draw(renderer->add_mesh(std::move(own)), 1.0f);
    for (usize i = 0; i < 6; ++i) GIANT_CHECK(std::abs(stood[i] - on[i]) <= 2);
    // A mesh nobody painted: as it was.
    materials[0].two_sided = true;
    const auto white = draw(renderer->builtin(BuiltinMesh::plane), 1.0f);
    GIANT_CHECK(std::abs(white[0] - white[4]) <= 3 && std::abs(white[2] - off[2]) <= 3);
    GIANT_CHECK(!device->device_lost() && device->validation_errors() == 0);
    device->destroy(target);
}

GIANT_TEST("render: d3d12 hair cards from Character Creator's maps: the flow map turns the highlight, the root map "
           "places the roots, the ID map's strands take a dye") {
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
    // One linear texel colour over a 4 by 4 map.
    const auto solid = [&](u8 r, u8 g, u8 b) {
        std::vector<u8> texels(64);
        for (usize i = 0; i < 16; ++i) {
            texels[i * 4] = r;
            texels[i * 4 + 1] = g;
            texels[i * 4 + 2] = b;
            texels[i * 4 + 3] = 255;
        }
        return renderer->add_texture(material_desc(4, 4, rhi::Format::rgba8_unorm), texels);
    };
    const TextureId flow_u = solid(255, 128, 128); // the strands along +u
    const TextureId flow_v = solid(128, 255, 128); // along the bitangent, as the card's own
    const TextureId roots = solid(0, 0, 0);        // every texel a root
    const TextureId tips = solid(255, 255, 255);   // every texel a tip
    const TextureId middle = solid(128, 128, 128); // every strand ID 0.5
    GIANT_CHECK(flow_u != k_no_texture && flow_v != k_no_texture && roots != k_no_texture && middle != k_no_texture);
    // A 1 m square as one card (its uvs 0 to 1), seen from 0.5 m straight above.
    std::vector<Instance> instances(1);
    instances[0].mesh = renderer->builtin(BuiltinMesh::plane);
    instances[0].position = DVec3{300.0, 0.0, 0.0};
    std::vector<Material> materials(1);
    materials[0].base_color = {0.5f, 0.5f, 0.5f};
    materials[0].roughness = 0.4f;
    materials[0].hair_card_look = 0;
    std::vector<HairCardLook> looks(1);
    looks[0].shine = 4.0f;
    looks[0].second_shine = 0.0f;
    looks[0].shift = 0.0f;
    looks[0].backlight = 0.0f;
    looks[0].root_darkness = 0.0f;
    looks[0].variation = 0.0f;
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
    frame.view.position = {300.0, 0.5, 0.0};
    frame.view.orientation = quat_from_axis_angle({1.0f, 0.0f, 0.0f}, -1.5707963f);
    frame.lighting.background = {0.0f, 0.0f, 0.0f};
    frame.lighting.sun_light = {3.0f, 3.0f, 3.0f};
    frame.lighting.sky_light = {0.0f, 0.0f, 0.0f};
    frame.lighting.ground_light = {0.0f, 0.0f, 0.0f};
    const auto draw = [&](Vec3 sun) {
        frame.lighting.sun_direction = normalize_or_zero(sun);
        frame.instances = instances;
        frame.materials = materials;
        frame.hair_card_looks = looks;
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
    // The middle pixel's channel (-1: no image), and its three summed.
    const auto channel = [](const std::vector<u8>& image, u32 c) {
        const usize i = (static_cast<usize>(32) * k_w + 32) * 4 + c;
        return i < image.size() ? static_cast<int>(image[i]) : -1;
    };
    const auto sum = [&](const std::vector<u8>& image) { return channel(image, 0) + channel(image, 1) + channel(image, 2); };
    const Vec3 over_x{1.0f, 1.0f, 0.0f};
    const Vec3 over_z{0.0f, 1.0f, 1.0f};
    const Vec3 above{0.0f, 1.0f, 0.0f};
    // The flow map turns the band: along u it lies as `along_u` lays it, along the bitangent as the card's own.
    const int card_x = sum(draw(over_x));
    const int card_z = sum(draw(over_z));
    looks[0].flow_map = flow_u;
    const int u_x = sum(draw(over_x));
    const int u_z = sum(draw(over_z));
    looks[0].flow_map = flow_v;
    const int v_x = sum(draw(over_x));
    const int v_z = sum(draw(over_z));
    looks[0].flow_map = k_no_texture;
    // The root map in the uvs' place: all roots, darkened whole; all tips, not at all.
    looks[0].shine = 0.0f;
    looks[0].root_darkness = 1.0f;
    looks[0].root_map = roots;
    const int at_roots = sum(draw(above));
    looks[0].root_map = tips;
    const int at_tips = sum(draw(above));
    looks[0].root_darkness = 0.0f;
    // Recoloured: red at the roots, blue at the tips; then a green dye on strands of ID 0.5.
    looks[0].recolor = 1.0f;
    looks[0].root_color = {1.0f, 0.0f, 0.0f};
    looks[0].tip_color = {0.0f, 0.0f, 1.0f};
    looks[0].root_map = roots;
    const std::vector<u8> red = draw(above);
    looks[0].id_map = middle;
    looks[0].dyes[0].color = {0.0f, 1.0f, 0.0f};
    looks[0].dyes[0].strength = 1.0f;
    looks[0].dyes[0].from = 0.25f;
    looks[0].dyes[0].peak = 0.5f;
    looks[0].dyes[0].to = 0.75f;
    const std::vector<u8> green = draw(above);
    std::printf("    hair card maps: card %d %d, flow along u %d %d, along v %d %d; roots %d, tips %d; "
                "red %d %d %d, dyed %d %d %d\n",
                card_x, card_z, u_x, u_z, v_x, v_z, at_roots, at_tips, channel(red, 0), channel(red, 1), channel(red, 2),
                channel(green, 0), channel(green, 1), channel(green, 2));
    GIANT_CHECK(card_x >= 0 && std::abs(card_x - card_z) > 60);
    GIANT_CHECK(std::abs(u_x - u_z) > 60 && (u_x > u_z) != (card_x > card_z));
    GIANT_CHECK(std::abs(v_x - v_z) > 60 && (v_x > v_z) == (card_x > card_z));
    GIANT_CHECK(at_roots >= 0 && at_roots < 12 && at_tips > 100);
    // (The highlight straight back to the eye adds the same grey to every channel: red over it,
    // no blue from the tips.)
    GIANT_CHECK(channel(red, 0) > channel(red, 2) + 60 && std::abs(channel(red, 1) - channel(red, 2)) <= 12);
    GIANT_CHECK(channel(green, 1) > channel(green, 0) + 60 && channel(green, 1) > channel(green, 2) + 60);
    GIANT_CHECK(!device->device_lost() && device->validation_errors() == 0);
    device->destroy(target);
}

GIANT_TEST("render: d3d12 terrain layers: grass on the level, rock on the steep, snow up high") {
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
    // Level ground and a 2 m block 9 m ahead of the camera (its front face
    // about rows 64 to 89), all ground; drawn again 60 m higher.
    std::vector<Instance> instances(2);
    instances[0].mesh = renderer->builtin(BuiltinMesh::plane);
    instances[0].scale = {60.0f, 1.0f, 60.0f};
    instances[1].mesh = renderer->builtin(BuiltinMesh::cube);
    instances[1].scale = {2.0f, 2.0f, 2.0f};
    std::vector<Material> materials(1);
    materials[0].base_color = {1.0f, 0.0f, 1.0f}; // not shown: the layers are
    materials[0].terrain = true;
    std::vector<TerrainLayer> layers(3);
    layers[0].base_color = {0.08f, 0.4f, 0.08f}; // grass everywhere
    layers[1].base_color = {0.35f, 0.35f, 0.35f}; // rock where steep
    layers[1].min_slope = 40.0f;
    layers[2].base_color = {0.9f, 0.9f, 0.9f}; // snow up high
    layers[2].min_height = 50.0f;
    FrameInput frame = measured_frame();
    frame.settings.auto_exposure = false;
    frame.settings.bloom = false;
    frame.settings.shadows = false;
    frame.settings.gi = false;
    frame.settings.physical_sky = false;
    frame.settings.reflections = false;
    frame.settings.screen_space_reflections = false;
    frame.settings.ambient_occlusion = false;
    frame.settings.contact_shadows = false;
    frame.settings.antialiasing = false;
    frame.materials = materials;
    frame.terrain_layers = layers;
    frame.lighting.background = {0.0f, 0.0f, 0.0f};
    frame.lighting.sun_direction = normalize_or_zero(Vec3{0.3f, 0.8f, 0.5f}); // lights the block's front
    frame.lighting.sun_light = {2.0f, 2.0f, 2.0f};
    frame.lighting.sky_light = {0.3f, 0.3f, 0.3f};
    frame.lighting.ground_light = {0.3f, 0.3f, 0.3f};
    const auto draw = [&](double up) {
        instances[0].position = DVec3{500.0, up, 0.0};
        instances[1].position = DVec3{500.0, up + 1.0, -6.0}; // its front face at z -5
        frame.instances = instances;
        frame.view.position = DVec3{500.0, up + 2.0, 4.0};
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
        device->wait_idle();
        return device->read_texture(target);
    };
    struct Rgb {
        int r, g, b;
    };
    const auto at = [](const std::vector<u8>& image, u32 x, u32 y) {
        const usize i = (static_cast<usize>(y) * k_w + x) * 4;
        return i + 3 < image.size() ? Rgb{image[i], image[i + 1], image[i + 2]} : Rgb{-1, -1, -1};
    };
    const std::vector<u8> low = draw(0.0);
    const std::vector<u8> high = draw(60.0);
    // Row 115: the ground some 4 m ahead; (64, 80): the block's face, 0.7 m up.
    const Rgb ground = at(low, 64, 115), face = at(low, 64, 80), snow = at(high, 64, 115), snow_face = at(high, 64, 80);
    std::printf("    ground %d %d %d; block's face %d %d %d; 60 m up: ground %d %d %d, face %d %d %d\n", ground.r, ground.g,
                ground.b, face.r, face.g, face.b, snow.r, snow.g, snow.b, snow_face.r, snow_face.g, snow_face.b);
    // Level ground: the first layer (green), never the material's magenta.
    GIANT_CHECK(ground.g > ground.r + 20 && ground.g > ground.b + 20);
    // The block's steep face: rock (grey).
    GIANT_CHECK(face.r > 20 && std::abs(face.r - face.g) <= 12 && std::abs(face.b - face.g) <= 12);
    // Up high, snow covers both (white, brighter than the rock).
    GIANT_CHECK(snow.r > 150 && std::abs(snow.r - snow.g) <= 12 && std::abs(snow.b - snow.g) <= 12);
    GIANT_CHECK(snow_face.r > face.r + 30 && std::abs(snow_face.r - snow_face.g) <= 12);
    GIANT_CHECK(!device->device_lost() && device->validation_errors() == 0);
    device->destroy(target);
}

#endif

GIANT_TEST("render: d3d12 painted terrain: a painted layer covers the ground as far as it is painted") {
    rhi::DeviceDesc desc;
    desc.backend = rhi::Backend::d3d12;
    desc.software_adapter = true;
    desc.debug_layer = true;
    auto device = rhi::create_device(desc);
    if (device == nullptr) return; // not on Windows
    RendererDesc renderer_desc;
    renderer_desc.terrain_paint_bytes_per_frame = 1; // a tile a frame
    auto renderer = Renderer::create(*device, renderer_desc);
    GIANT_CHECK(renderer != nullptr);
    if (renderer == nullptr) return;
    constexpr u32 k_w = 128, k_h = 128;
    rhi::TextureDesc target_desc;
    target_desc.width = k_w;
    target_desc.height = k_h;
    target_desc.format = rhi::Format::rgba8_srgb;
    target_desc.usage = rhi::TextureUsage::render_target;
    const rhi::TextureHandle target = device->create_texture(target_desc);
    std::vector<Instance> instances(1);
    instances[0].mesh = renderer->builtin(BuiltinMesh::plane);
    instances[0].scale = {60.0f, 1.0f, 60.0f};
    instances[0].position = DVec3{500.0, 0.0, 0.0};
    std::vector<Material> materials(1);
    materials[0].terrain = true;
    std::vector<TerrainLayer> layers(2);
    layers[0].base_color = {0.08f, 0.4f, 0.08f}; // grass everywhere
    layers[1].base_color = {0.5f, 0.06f, 0.06f};  // red: only where painted (its bands never hold)
    layers[1].min_height = 9000.0f;
    FrameInput frame = measured_frame();
    frame.settings.auto_exposure = false;
    frame.settings.bloom = false;
    frame.settings.shadows = false;
    frame.settings.gi = false;
    frame.settings.physical_sky = false;
    frame.settings.reflections = false;
    frame.settings.screen_space_reflections = false;
    frame.settings.ambient_occlusion = false;
    frame.settings.contact_shadows = false;
    frame.settings.antialiasing = false;
    frame.instances = instances;
    frame.materials = materials;
    frame.terrain_layers = layers;
    frame.lighting.background = {0.0f, 0.0f, 0.0f};
    frame.lighting.sun_direction = normalize_or_zero(Vec3{0.3f, 0.8f, 0.5f});
    frame.lighting.sun_light = {2.0f, 2.0f, 2.0f};
    frame.lighting.sky_light = {0.3f, 0.3f, 0.3f};
    frame.lighting.ground_light = {0.3f, 0.3f, 0.3f};
    frame.view.position = DVec3{500.0, 2.0, 4.0}; // over tile (7, 0), looking along -z into (7, -1)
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
            quiet = st.streamed_in == 0 && st.waiting == 0 && renderer->terrain_paint_waiting() == 0 ? quiet + 1 : 0;
        }
        device->wait_idle();
        return device->read_texture(target);
    };
    struct Rgb {
        int r, g, b;
    };
    const auto at = [](const std::vector<u8>& image, u32 x, u32 y) {
        const usize i = (static_cast<usize>(y) * k_w + x) * 4;
        return i + 3 < image.size() ? Rgb{image[i], image[i + 1], image[i + 2]} : Rgb{-1, -1, -1};
    };
    constexpr u32 n = 16;
    renderer->set_terrain_paint_grid(64.0, n);
    const auto paint_all = [&](u8 weight) {
        std::vector<u8> tile(n * n * k_terrain_paint_channels, 0);
        for (usize s = 0; s < n * n; ++s) tile[s * k_terrain_paint_channels] = weight; // layer 1
        for (i32 z = -1; z <= 0; ++z) {
            for (i32 x = 7; x <= 8; ++x) GIANT_CHECK(renderer->set_terrain_paint(x, z, tile));
        }
    };
    // Tiles far off first, more than the pool starts with: it grows (copied on the GPU) as they arrive.
    for (i32 x = 100; x < 124; ++x) {
        GIANT_CHECK(renderer->set_terrain_paint(x, 100, std::vector<u8>(n * n * k_terrain_paint_channels, 255)));
    }
    const std::vector<u8> plain = draw();
    paint_all(255);
    const std::vector<u8> full = draw();
    paint_all(128);
    const std::vector<u8> half = draw();
    for (i32 z = -1; z <= 0; ++z) {
        for (i32 x = 7; x <= 8; ++x) GIANT_CHECK(renderer->set_terrain_paint(x, z, {}));
    }
    const std::vector<u8> cleared = draw();
    // Row 100: the ground ahead, in tile (7, -1) (row 115 is about its edge, z 0); row 125 nearer, in (7, 0).
    const Rgb p = at(plain, 64, 100), f = at(full, 64, 100), f2 = at(full, 64, 125), h = at(half, 64, 100),
              c = at(cleared, 64, 100);
    std::printf("    unpainted %d %d %d; painted %d %d %d (nearer %d %d %d); half %d %d %d; cleared %d %d %d\n", p.r, p.g,
                p.b, f.r, f.g, f.b, f2.r, f2.g, f2.b, h.r, h.g, h.b, c.r, c.g, c.b);
    GIANT_CHECK(p.g > p.r + 20);                    // grass
    GIANT_CHECK(f.r > f.g + 20 && f2.r > f2.g + 20); // red, across the tiles' edge
    GIANT_CHECK(h.r > p.r + 8 && h.g < p.g - 8 && h.r < f.r - 8 && h.g > f.g + 8); // between
    GIANT_CHECK(std::abs(c.r - p.r) <= 2 && std::abs(c.g - p.g) <= 2);           // back as it was
    // A textured layer, half painted: its edge follows its image's brightness (stripes across x, bright
    // and dark), so where it covers the grass goes in stripes too, not an even half.
    std::vector<u8> stripes;
    for (u32 size = 8; size >= 1; size /= 2) {
        for (u32 y = 0; y < size; ++y) {
            for (u32 x = 0; x < size; ++x) {
                const u8 v = size == 1 ? 150 : ((x * 8 / size) / 4 % 2 == 0 ? 255 : 40);
                stripes.insert(stripes.end(), {v, v, v, 255});
            }
        }
    }
    rhi::TextureDesc stripe_desc;
    stripe_desc.width = 8;
    stripe_desc.height = 8;
    stripe_desc.mips = 4;
    stripe_desc.format = rhi::Format::rgba8_srgb;
    stripe_desc.usage = rhi::TextureUsage::sampled;
    const TextureId stripe = renderer->add_texture(stripe_desc, stripes);
    GIANT_CHECK(stripe != k_no_texture);
    layers[1].base_color_texture = stripe;
    layers[1].tiling = 1.0f;
    frame.terrain_layers = layers;
    paint_all(128);
    const std::vector<u8> textured = draw();
    const auto green_spread = [&](const std::vector<u8>& image) {
        int lo = 255, hi = 0;
        for (u32 x = 16; x < 112; ++x) {
            lo = std::min(lo, at(image, x, 100).g);
            hi = std::max(hi, at(image, x, 100).g);
        }
        return hi - lo;
    };
    std::printf("    grass across row 100: even half %d, textured half %d\n", green_spread(half), green_spread(textured));
    GIANT_CHECK(green_spread(textured) > green_spread(half) + 15);
    GIANT_CHECK(!device->device_lost() && device->validation_errors() == 0);
    device->destroy(target);
}

GIANT_TEST("render: d3d12 terrain occlusion: far tiling's larger sizes leave the ground as dark as its own size") {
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
    // An even image: roughness 0.9, half the sky's light everywhere (so only the average counts).
    std::vector<u8> even;
    for (u32 size = 8; size >= 1; size /= 2) {
        for (u32 i = 0; i < size * size; ++i) even.insert(even.end(), {230, 128, 0, 255});
    }
    rhi::TextureDesc even_desc;
    even_desc.width = 8;
    even_desc.height = 8;
    even_desc.mips = 4;
    even_desc.format = rhi::Format::rgba8_unorm;
    even_desc.usage = rhi::TextureUsage::sampled;
    const TextureId hollows = renderer->add_texture(even_desc, even);
    GIANT_CHECK(hollows != k_no_texture);
    std::vector<Instance> instances(1);
    instances[0].mesh = renderer->builtin(BuiltinMesh::plane);
    instances[0].scale = {400.0f, 1.0f, 400.0f};
    std::vector<Material> materials(1);
    materials[0].terrain = true;
    std::vector<TerrainLayer> layers(1);
    layers[0].base_color = {0.5f, 0.5f, 0.5f};
    layers[0].roughness_metal_texture = hollows;
    layers[0].occlusion_packed = true;
    layers[0].tiling = 0.1f; // (so both larger sizes come in within a few tens of metres)
    layers[0].patches = false;
    FrameInput frame = measured_frame();
    frame.settings.auto_exposure = false;
    frame.settings.bloom = false;
    frame.settings.shadows = false;
    frame.settings.gi = false;
    frame.settings.physical_sky = false;
    frame.settings.reflections = false;
    frame.settings.screen_space_reflections = false;
    frame.settings.ambient_occlusion = false;
    frame.settings.contact_shadows = false;
    frame.settings.antialiasing = false;
    frame.instances = instances;
    frame.materials = materials;
    frame.lighting.background = {0.0f, 0.0f, 0.0f};
    frame.lighting.sun_light = {0.0f, 0.0f, 0.0f}; // the sky alone: what occlusion dims
    frame.lighting.sky_light = {1.0f, 1.0f, 1.0f};
    frame.lighting.ground_light = {1.0f, 1.0f, 1.0f};
    frame.view.position = DVec3{0.0, 2.0, 0.0}; // looking level along -z
    const auto draw = [&](float far_tiling, bool occlusion) {
        layers[0].far_tiling = far_tiling;
        layers[0].occlusion_packed = occlusion;
        frame.terrain_layers = layers;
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
        device->wait_idle();
        return device->read_texture(target);
    };
    const auto green = [](const std::vector<u8>& image, u32 y) {
        const usize i = (static_cast<usize>(y) * k_w + 64) * 4;
        return i + 3 < image.size() ? static_cast<int>(image[i + 1]) : -1;
    };
    const std::vector<u8> own = draw(1.0f, true);    // far tiling off: the layer's own size to the horizon
    const std::vector<u8> larger = draw(5.0f, true); // its larger sizes from a few metres on
    const std::vector<u8> open = draw(5.0f, false);  // no occlusion in the image
    // Rows from near the horizon (about 50 m off: the second larger size) down to the ground a few metres
    // ahead (row 112: the first).
    for (const u32 y : {68u, 70u, 74u, 80u, 92u, 112u}) {
        std::printf("    row %u: own size %d, larger sizes %d, without occlusion %d\n", y, green(own, y), green(larger, y),
                    green(open, y));
        GIANT_CHECK(green(own, y) > 0 && std::abs(green(larger, y) - green(own, y)) <= 4);
        GIANT_CHECK(green(open, y) > green(larger, y) + 15); // (the occlusion does count out there)
    }
    GIANT_CHECK(!device->device_lost() && device->validation_errors() == 0);
    device->destroy(target);
}

GIANT_TEST("render: d3d12 terrain patches: across an edge a layer's height image, not its brightness, says whose stones win") {
    rhi::DeviceDesc desc;
    desc.backend = rhi::Backend::d3d12;
    desc.software_adapter = true;
    desc.debug_layer = true;
    auto device = rhi::create_device(desc);
    if (device == nullptr) return; // not on Windows
    auto renderer = Renderer::create(*device);
    GIANT_CHECK(renderer != nullptr);
    if (renderer == nullptr) return;
    constexpr u32 k_w = 512, k_h = 512;
    rhi::TextureDesc target_desc;
    target_desc.width = k_w;
    target_desc.height = k_h;
    target_desc.format = rhi::Format::rgba8_srgb;
    target_desc.usage = rhi::TextureUsage::render_target;
    const rhi::TextureHandle target = device->create_texture(target_desc);
    // Stones a quarter of a repeat across, bright and dark in turn; `dark_high`: the heights say the dark ones stand up.
    const auto stones = [&](bool heights, bool dark_high) {
        std::vector<u8> texels;
        for (u32 size = 8; size >= 1; size /= 2) {
            for (u32 y = 0; y < size; ++y) {
                for (u32 x = 0; x < size; ++x) {
                    const bool bright = size < 4 ? false : ((x * 4 / size) + (y * 4 / size)) % 2 == 0;
                    u8 v = size < 4 ? u8{128} : (bright ? u8{230} : u8{40});
                    if (heights && size >= 4) v = bright != dark_high ? u8{200} : u8{60};
                    texels.insert(texels.end(), {v, v, v, 255});
                }
            }
        }
        rhi::TextureDesc d;
        d.width = 8;
        d.height = 8;
        d.mips = 4;
        d.format = heights ? rhi::Format::rgba8_unorm : rhi::Format::rgba8_srgb; // (a colour image is sRGB, or left out)
        d.usage = rhi::TextureUsage::sampled;
        return renderer->add_texture(d, texels);
    };
    const TextureId colour = stones(false, false);
    const TextureId dark_up = stones(true, true);
    const TextureId bright_up = stones(true, false);
    GIANT_CHECK(colour != k_no_texture && dark_up != k_no_texture && bright_up != k_no_texture);
    std::vector<Instance> instances(1);
    instances[0].mesh = renderer->builtin(BuiltinMesh::plane);
    instances[0].scale = {400.0f, 1.0f, 400.0f};
    std::vector<Material> materials(1);
    materials[0].terrain = true;
    std::vector<TerrainLayer> layers(1);
    layers[0].base_color = {1.0f, 1.0f, 1.0f};
    layers[0].base_color_texture = colour;
    layers[0].tiling = 4.0f;
    layers[0].far_tiling = 5.0f;
    layers[0].patches = true;
    FrameInput frame = measured_frame();
    frame.settings.auto_exposure = false;
    frame.settings.bloom = false;
    frame.settings.shadows = false;
    frame.settings.gi = false;
    frame.settings.physical_sky = false;
    frame.settings.reflections = false;
    frame.settings.screen_space_reflections = false;
    frame.settings.ambient_occlusion = false;
    frame.settings.contact_shadows = false;
    frame.settings.antialiasing = false;
    frame.instances = instances;
    frame.materials = materials;
    frame.lighting.background = {0.0f, 0.0f, 0.0f};
    frame.lighting.sun_light = {0.0f, 0.0f, 0.0f};
    frame.lighting.sky_light = {1.0f, 1.0f, 1.0f};
    frame.lighting.ground_light = {1.0f, 1.0f, 1.0f};
    // Straight down from 5 m: a patch and a half across the picture, its edges wide enough to be shared by height.
    frame.view.position = DVec3{3.0, 5.2, 7.0};
    frame.view.orientation = quat_from_axis_angle({1.0f, 0.0f, 0.0f}, -k_pi * 0.5f);
    const auto draw = [&](TextureId height, float low, float high, bool read = true) {
        layers[0].height_texture = height;
        layers[0].height_read = read;
        layers[0].height_low = low;
        layers[0].height_high = high;
        frame.terrain_layers = layers;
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
        device->wait_idle();
        return device->read_texture(target);
    };
    const auto mean = [](const std::vector<u8>& image) {
        double sum = 0.0;
        for (usize i = 1; i < image.size(); i += 4) sum += image[i];
        return image.empty() ? -1.0 : sum / static_cast<double>(image.size() / 4);
    };
    const auto differing = [](const std::vector<u8>& a, const std::vector<u8>& b) {
        usize n = 0;
        for (usize i = 1; i < a.size() && i < b.size(); i += 4) n += std::abs(static_cast<int>(a[i]) - static_cast<int>(b[i])) > 8 ? usize{1} : usize{0};
        return n;
    };
    const std::vector<u8> by_brightness = draw(k_no_texture, 0.0f, 1.0f);
    const std::vector<u8> by_dark = draw(dark_up, 60.0f / 255.0f, 200.0f / 255.0f);
    const std::vector<u8> by_bright = draw(bright_up, 60.0f / 255.0f, 200.0f / 255.0f);
    const std::vector<u8> no_range = draw(dark_up, 0.5f, 0.5f); // nothing between low and high: by brightness again
    const std::vector<u8> unread = draw(dark_up, 60.0f / 255.0f, 200.0f / 255.0f, false); // named, not read yet
    std::printf("    mean green: by brightness %.2f, dark stones high %.2f, bright stones high %.2f; pixels changed %zu, %zu, %zu\n",
                mean(by_brightness), mean(by_dark), mean(by_bright), differing(by_brightness, by_dark),
                differing(by_brightness, by_bright), differing(by_brightness, no_range));
    GIANT_CHECK(by_brightness.size() == usize{k_w} * k_h * 4);
    // Where the heights say the dark stones stand up, they win the edges the bright ones won by brightness:
    // the picture changes in a part of its pixels only (the edges: a model of this picture says about 4800
    // of them), and is darker than with the bright stones high (by about 0.9 of 255 over the whole picture).
    const usize changed = differing(by_brightness, by_dark);
    GIANT_CHECK(changed > 1000 && changed < usize{k_w} * k_h / 3);
    GIANT_CHECK(mean(by_dark) < mean(by_bright) - 0.25);
    // Heights that agree with the brightness change fewer pixels than heights that do not (about 1900).
    GIANT_CHECK(differing(by_brightness, by_bright) * 3 < changed * 2);
    GIANT_CHECK(differing(by_brightness, no_range) == 0);
    GIANT_CHECK(differing(by_brightness, unread) == 0);
    GIANT_CHECK(!device->device_lost() && device->validation_errors() == 0);
    device->destroy(target);
}

GIANT_TEST("render: two-sided materials draw visibility in a second pass, only when a frame has them") {
    NullScene s;
    if (s.renderer == nullptr) return;
    std::vector<Instance> instances(2);
    instances[0].mesh = s.renderer->builtin(BuiltinMesh::plane);
    instances[0].position = {0.0, 0.0, -5.0};
    instances[1].mesh = s.renderer->builtin(BuiltinMesh::cube);
    instances[1].position = {2.0, 0.0, -5.0};
    instances[1].material = 1;
    std::vector<Material> materials(2);
    FrameInput frame = measured_frame();
    frame.instances = instances;
    frame.materials = materials;
    frame.view.position = {0.0, 1.0, 0.0};
    const u32 one = s.settle(frame).draws;
    materials[1].two_sided = true;
    materials[1].translucency = 0.5f;
    frame.materials = materials;
    const u32 two = s.settle(frame).draws;
    GIANT_CHECK(two > one);
    materials[1].two_sided = false;
    frame.materials = materials;
    GIANT_CHECK(s.settle(frame).draws == one);
    GIANT_CHECK(!s.device->device_lost());
}

GIANT_TEST("render: d3d12 leaves: a two-sided sheet is seen from behind, and the sun shines through a translucent one") {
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
    // A sheet facing up (the plane), seen from 2 m under it, looking up; the sun above it.
    std::vector<Instance> instances(1);
    instances[0].mesh = renderer->builtin(BuiltinMesh::plane);
    instances[0].scale = {20.0f, 1.0f, 20.0f};
    instances[0].position = DVec3{0.0, 0.0, 0.0};
    std::vector<Material> materials(1);
    materials[0].base_color = {0.2f, 0.6f, 0.1f};
    FrameInput frame = measured_frame();
    frame.settings.auto_exposure = false;
    frame.settings.bloom = false;
    frame.settings.gi = false;
    frame.settings.physical_sky = false;
    frame.settings.reflections = false;
    frame.settings.screen_space_reflections = false;
    frame.settings.ambient_occlusion = false;
    frame.settings.contact_shadows = false;
    frame.settings.antialiasing = false;
    frame.instances = instances;
    frame.lighting.background = {0.0f, 0.0f, 1.0f}; // blue where nothing is drawn
    frame.lighting.sun_direction = normalize_or_zero(Vec3{0.2f, 1.0f, 0.1f});
    frame.lighting.sun_light = {3.0f, 3.0f, 3.0f};
    frame.lighting.sky_light = {0.1f, 0.1f, 0.1f};
    frame.lighting.ground_light = {0.1f, 0.1f, 0.1f};
    frame.view.position = DVec3{0.0, -2.0, 0.0};
    frame.view.orientation = quat_from_axis_angle({1.0f, 0.0f, 0.0f}, k_pi * 0.5f); // looking up
    const auto draw = [&] {
        frame.materials = materials;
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
        device->wait_idle();
        const std::vector<u8> image = device->read_texture(target);
        const usize i = (static_cast<usize>(k_h / 2) * k_w + k_w / 2) * 4;
        return std::array<int, 3>{image[i], image[i + 1], image[i + 2]};
    };
    const auto one_sided = draw();
    materials[0].two_sided = true;
    const auto two_sided = draw();
    materials[0].translucency = 0.6f;
    const auto lit_through = draw();
    materials[0].translucency = 1.0f;
    const auto all_through = draw();
    materials[0].translucency = 7.0f; // kept to 0 to 1
    const auto past_one = draw();
    materials[0].metallic = 1.0f; // metal lets no light through
    const auto metal_through = draw();
    materials[0].metallic = 0.0f;
    // The sun below, on the viewer's side: the underside is lit as the
    // side seen (its normal turned to the viewer), the sun not through it.
    frame.lighting.sun_direction = normalize_or_zero(Vec3{0.2f, -1.0f, 0.1f});
    materials[0].translucency = 0.0f;
    const auto sunlit_under = draw();
    std::printf("    from behind: one-sided %d %d %d, two-sided %d %d %d, translucent %d %d %d, sun below %d %d %d\n",
                one_sided[0], one_sided[1], one_sided[2], two_sided[0], two_sided[1], two_sided[2], lit_through[0],
                lit_through[1], lit_through[2], sunlit_under[0], sunlit_under[1], sunlit_under[2]);
    GIANT_CHECK(one_sided[2] > one_sided[1] + 100); // culled: the blue background
    GIANT_CHECK(two_sided[1] > two_sided[2]);       // the sheet's green underside, in shade
    GIANT_CHECK(lit_through[1] > two_sided[1] + 20 && lit_through[1] > lit_through[0]); // brighter, still green
    GIANT_CHECK(all_through[1] > lit_through[1] && past_one == all_through);
    GIANT_CHECK(metal_through[1] + 40 < lit_through[1]);
    GIANT_CHECK(sunlit_under[1] > two_sided[1] + 40); // the flipped normal faces the sun
    // A leaf made of triangles (two-sided, with `canopy`): one shadow lookup on its side towards
    // the sun does for both. Lit on the side seen as any sheet; facing away, no sun on the face
    // seen (whatever the crown's bent normal says), only what shines through.
    materials[0].canopy = 0.5f;
    const auto leaf_sunlit_under = draw();
    frame.lighting.sun_direction = normalize_or_zero(Vec3{0.2f, 1.0f, 0.1f});
    const auto leaf_shaded = draw();
    materials[0].translucency = 0.6f;
    const auto leaf_through = draw();
    std::printf("    a leaf (canopy): sun below %d %d %d, sun above %d %d %d, translucent %d %d %d\n", leaf_sunlit_under[0],
                leaf_sunlit_under[1], leaf_sunlit_under[2], leaf_shaded[0], leaf_shaded[1], leaf_shaded[2], leaf_through[0],
                leaf_through[1], leaf_through[2]);
    GIANT_CHECK(leaf_sunlit_under[1] > two_sided[1] + 40);
    GIANT_CHECK(std::abs(leaf_shaded[1] - two_sided[1]) <= 12);
    // (About a plain sheet's: on the software adapter 140 against 161. A leaf's one lookup has no
    // soft edge and is not leant to the real sun, the plain sheet's has both; which of the two
    // makes the difference on a sheet square to the sun is not known yet.)
    GIANT_CHECK(leaf_through[1] > leaf_shaded[1] + 20 && std::abs(leaf_through[1] - lit_through[1]) <= 30);
    // The year turns it: a leaf from green to redder than green, then brown (darker); an evergreen, and a
    // thing that is neither leaf nor grass, not at all; grass to straw.
    {
        const Material was = materials[0];
        const Vec3 sun = frame.lighting.sun_direction;
        frame.lighting.sun_direction = normalize_or_zero(Vec3{0.2f, -1.0f, 0.1f});
        materials[0].translucency = 0.0f;
        // (The sun has jumped: its shadows fade from the old view of it to the new one over some frames,
        // more than one draw waits for. The pictures under it are compared, so past that first.)
        for (int i = 0; i < 6; ++i) (void)draw();
        const auto summer = draw();
        frame.season_turned = 1.0f;
        const auto autumn = draw();
        materials[0].season = SeasonTurn::evergreen;
        const auto pine = draw();
        materials[0].season = SeasonTurn::automatic;
        frame.season_withered = 1.0f;
        const auto winter = draw();
        materials[0].season = SeasonTurn::grass;
        const auto straw = draw();
        materials[0].season = SeasonTurn::automatic;
        materials[0].canopy = 0.0f;
        const auto sheet = draw();
        frame.season_turned = frame.season_withered = 0.0f;
        const auto plain = draw();
        std::printf("    the year: summer %d %d %d, autumn %d %d %d, winter %d %d %d, evergreen %d %d %d, straw %d %d %d\n", summer[0], summer[1],
                    summer[2], autumn[0], autumn[1], autumn[2], winter[0], winter[1], winter[2], pine[0], pine[1], pine[2], straw[0], straw[1],
                    straw[2]);
        GIANT_CHECK(summer[1] > summer[0] + 20);
        GIANT_CHECK(autumn[0] > autumn[1] + 10 && autumn[1] > autumn[2]);
        GIANT_CHECK(winter[0] > winter[1] && winter[0] < autumn[0]);
        GIANT_CHECK(straw[0] > summer[0] + 10 && straw[2] > winter[2]);
        GIANT_CHECK(pine == summer && sheet == plain);
        // Fallen: a crown of 400 leaves is whole in summer, half bare as they come down, and all but bare after; what
        // stays green, and what is no leaf, keeps every one.
        std::vector<Instance> crown(400);
        for (usize i = 0; i < crown.size(); ++i) {
            crown[i].mesh = renderer->builtin(BuiltinMesh::plane);
            crown[i].scale = {0.12f, 1.0f, 0.12f};
            crown[i].position = DVec3{-1.14 + 0.12 * static_cast<double>(i % 20), 0.0, -1.14 + 0.12 * static_cast<double>(i / 20)};
            crown[i].seed = static_cast<u32>(i + 1);
        }
        materials[0].canopy = 0.5f;
        frame.instances = crown;
        const auto leaves_left = [&](float fallen) {
            frame.season_fallen = fallen;
            (void)draw();
            const std::vector<u8> image = device->read_texture(target);
            long left = 0;
            for (usize i = 0; i < image.size(); i += 4) left += image[i + 2] < image[i + 1] + 60 ? 1 : 0; // (not the blue behind)
            return left;
        };
        const long whole = leaves_left(0.0f), half = leaves_left(0.5f), bare = leaves_left(1.0f);
        materials[0].season = SeasonTurn::evergreen;
        const long pines = leaves_left(1.0f);
        materials[0].season = SeasonTurn::grass;
        const long blades = leaves_left(1.0f);
        std::printf("    leaves fallen: %ld pixels of leaves whole, %ld half fallen, %ld fallen; an evergreen's %ld, grass %ld\n", whole, half, bare,
                    pines, blades);
        GIANT_CHECK(whole > 3000 && pines == whole && blades == whole);
        GIANT_CHECK(half * 4 > whole && half * 4 < whole * 3);
        GIANT_CHECK(bare * 10 < whole);
        // Their shade on white ground 2 m under them, seen from below the crown: dappled as they come down, gone after.
        // (The pages kept are drawn again at each step, down and up.)
        materials[0].season = SeasonTurn::automatic;
        materials.push_back(Material{});
        materials[1].base_color = {0.7f, 0.7f, 0.7f};
        Instance ground = instances[0];
        ground.position = DVec3{0.0, -2.0, 0.0};
        ground.material = 1;
        crown.push_back(ground);
        frame.instances = crown;
        const DVec3 eye = frame.view.position;
        const Quat up = frame.view.orientation;
        frame.view.position = DVec3{-0.3, -0.6, -0.15};
        frame.view.orientation = quat_from_axis_angle({1.0f, 0.0f, 0.0f}, k_pi * -0.5f);
        frame.lighting.sun_direction = normalize_or_zero(Vec3{0.2f, 1.0f, 0.1f});
        const auto ground_light = [&](float fallen) {
            frame.season_fallen = fallen;
            (void)draw();
            const std::vector<u8> image = device->read_texture(target);
            long sum = 0, n = 0;
            for (usize y = 24; y < 40; ++y) {
                for (usize x = 24; x < 40; ++x, ++n) sum += image[(y * k_w + x) * 4 + 1];
            }
            return sum / n;
        };
        for (int i = 0; i < 6; ++i) (void)draw(); // (the sun has jumped again: past its shadows' fade)
        const long shade = ground_light(0.0f), dappled = ground_light(0.5f), open = ground_light(1.0f), shade_again = ground_light(0.0f);
        std::printf("    the ground under them: %ld in summer, %ld half fallen, %ld bare, %ld in summer again\n", shade, dappled, open,
                    shade_again);
        GIANT_CHECK(dappled > shade + 15 && open > dappled + 15);
        GIANT_CHECK(std::labs(shade_again - shade) <= 2);
        materials.pop_back();
        frame.view.position = eye;
        frame.view.orientation = up;
        frame.season_fallen = 0.0f;
        frame.instances = instances;
        materials[0] = was;
        frame.lighting.sun_direction = sun;
    }
    // Its own colour of the light through it, in its base colour's place, times a map (red here).
    const TextureId red = renderer->add_texture(material_desc(4, 4, rhi::Format::bc1_srgb), solid_bc1(0xF800));
    GIANT_CHECK(red != k_no_texture);
    materials[0].through_tinted = true;
    materials[0].through_color = {0.6f, 0.6f, 0.0f};
    const auto through_yellow = draw();
    materials[0].through_texture = red;
    const auto through_red = draw();
    materials[0].through_color = {0.0f, 0.0f, 0.0f}; // none comes through
    const auto through_none = draw();
    // Its glow: all over, then by a map (red), then with its map not here yet: none.
    materials[0].through_tinted = false;
    materials[0].translucency = 0.0f;
    const auto unlit = draw();
    materials[0].emissive = {0.5f, 0.5f, 0.5f};
    const auto glow_all = draw();
    materials[0].emissive_mapped = true;
    const auto glow_waiting = draw();
    materials[0].emissive_texture = red;
    const auto glow_red = draw();
    std::printf("    through its own colour: yellow %d %d %d, red map %d %d %d, none %d %d %d; glow: off %d %d %d, all over "
                "%d %d %d, waiting %d %d %d, red map %d %d %d\n",
                through_yellow[0], through_yellow[1], through_yellow[2], through_red[0], through_red[1], through_red[2],
                through_none[0], through_none[1], through_none[2], unlit[0], unlit[1], unlit[2], glow_all[0], glow_all[1],
                glow_all[2], glow_waiting[0], glow_waiting[1], glow_waiting[2], glow_red[0], glow_red[1], glow_red[2]);
    GIANT_CHECK(through_yellow[0] > leaf_through[0] + 20 && through_yellow[1] > leaf_shaded[1] + 20); // (its base has little red)
    // (The picture's tones may lend a bright channel's light to the others: far less than its own.)
    const auto only_red = [](const std::array<int, 3>& now, const std::array<int, 3>& before) {
        const int up = now[0] - before[0];
        return up > 20 && std::abs(now[1] - before[1]) * 3 < up && std::abs(now[2] - before[2]) * 3 < up;
    };
    GIANT_CHECK(only_red(through_red, leaf_shaded));
    GIANT_CHECK(through_none == leaf_shaded && unlit == leaf_shaded);
    GIANT_CHECK(glow_all[0] > unlit[0] + 40 && glow_all[1] > unlit[1] + 40 && glow_all[2] > unlit[2] + 40);
    GIANT_CHECK(glow_waiting == unlit);
    GIANT_CHECK(only_red(glow_red, unlit));
    // The ground barely wet, how open the sheet stands comes beside the sun's shares from one pass
    // (cs_sun_open): lit through from behind as when dry, and as dark under a block over it.
    materials[0] = {};
    materials[0].base_color = {0.2f, 0.6f, 0.1f};
    materials[0].two_sided = true;
    materials[0].translucency = 0.6f;
    frame.sky.on = true;
    frame.settings.clouds = false;
    const auto wet_or_dry = [&](float wetness) {
        frame.sky.wetness = wetness;
        const auto seen = draw();
        GIANT_CHECK(renderer->last_stats().sun_pass && renderer->last_stats().open_pass == (wetness > 0.0f));
        return seen;
    };
    const auto through_dry = wet_or_dry(0.0f), through_wet = wet_or_dry(0.001f);
    instances.resize(2);
    instances[1].mesh = renderer->builtin(BuiltinMesh::cube);
    instances[1].scale = {4.0f, 1.0f, 4.0f};
    instances[1].position = DVec3{0.0, 1.5, 0.0};
    frame.instances = instances;
    const auto under_dry = wet_or_dry(0.0f), under_wet = wet_or_dry(0.001f);
    std::printf("    through the sheet: dry %d %d %d, barely wet %d %d %d; under a block: %d %d %d, %d %d %d\n", through_dry[0], through_dry[1],
                through_dry[2], through_wet[0], through_wet[1], through_wet[2], under_dry[0], under_dry[1], under_dry[2], under_wet[0], under_wet[1], under_wet[2]);
    GIANT_CHECK(through_dry[1] > under_dry[1] + 20);
    for (usize c = 0; c < 3; ++c) {
        GIANT_CHECK(std::abs(through_dry[c] - through_wet[c]) <= 3 && std::abs(under_dry[c] - under_wet[c]) <= 3);
    }
    GIANT_CHECK(!device->device_lost() && device->validation_errors() == 0);
    device->destroy(target);
}

GIANT_TEST("render: d3d12 canopy: a crown's normals bend out from its middle, lit as one rounded mass") {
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
    // A flat sheet facing up, seen from above; the sun low from +x. Flat,
    // both sides of the image are lit alike; as a crown, the side towards
    // the sun is bright and the far side dark.
    std::vector<Instance> instances(1);
    instances[0].mesh = renderer->builtin(BuiltinMesh::plane);
    instances[0].scale = {20.0f, 1.0f, 20.0f};
    std::vector<Material> materials(1);
    materials[0].base_color = {0.2f, 0.6f, 0.1f};
    materials[0].roughness = 1.0f; // diffuse-like: highlights would blur the comparison
    FrameInput frame = measured_frame();
    frame.settings.auto_exposure = false;
    frame.settings.bloom = false;
    frame.settings.gi = false;
    frame.settings.physical_sky = false;
    frame.settings.reflections = false;
    frame.settings.screen_space_reflections = false;
    frame.settings.ambient_occlusion = false;
    frame.settings.contact_shadows = false;
    frame.settings.shadows = false;
    frame.settings.antialiasing = false;
    frame.instances = instances;
    frame.lighting.background = {0.0f, 0.0f, 1.0f};
    frame.lighting.sun_direction = normalize_or_zero(Vec3{1.0f, 0.2f, 0.0f});
    frame.lighting.sun_light = {3.0f, 3.0f, 3.0f};
    frame.lighting.sky_light = {0.05f, 0.05f, 0.05f};
    frame.lighting.ground_light = {0.05f, 0.05f, 0.05f};
    frame.view.position = DVec3{0.0, 6.0, 0.0};
    frame.view.orientation = quat_from_axis_angle({1.0f, 0.0f, 0.0f}, -k_pi * 0.5f); // looking down
    const auto draw = [&] {
        frame.materials = materials;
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
        device->wait_idle();
        const std::vector<u8> image = device->read_texture(target);
        const auto green = [&](u32 x) { return static_cast<int>(image[(static_cast<usize>(k_h / 2) * k_w + x) * 4 + 1]); };
        return std::array<int, 2>{green(k_w / 5), green(k_w - 1 - k_w / 5)};
    };
    const auto flat = draw();
    materials[0].canopy = 1.0f;
    const auto crown = draw();
    materials[0].canopy = 5.0f; // kept to 0 to 1
    const auto past_one = draw();
    materials[0].canopy = 0.5f;
    const auto half = draw();
    std::printf("    left/right: flat %d %d, crown %d %d, half %d %d\n", flat[0], flat[1], crown[0], crown[1], half[0],
                half[1]);
    // Image right is +x, towards the sun.
    GIANT_CHECK(std::abs(flat[0] - flat[1]) <= 2);
    GIANT_CHECK(crown[1] > crown[0] + 60); // one side to the sun, the other away
    GIANT_CHECK(crown[0] <= flat[0]);      // the far side turned from the sun
    GIANT_CHECK(past_one == crown);
    GIANT_CHECK(half[1] > flat[1] + 10 && half[1] < crown[1]); // half bent: between
    GIANT_CHECK(!device->device_lost() && device->validation_errors() == 0);
    device->destroy(target);
}

GIANT_TEST("render: cut-out materials draw visibility in a pass of their own, only with a texture to cut by") {
    NullScene s;
    if (s.renderer == nullptr) return;
    std::vector<Instance> instances(2);
    instances[0].mesh = s.renderer->builtin(BuiltinMesh::plane);
    instances[0].position = {0.0, 0.0, -5.0};
    instances[1].mesh = s.renderer->builtin(BuiltinMesh::cube);
    instances[1].position = {2.0, 0.0, -5.0};
    instances[1].material = 1;
    std::vector<Material> materials(2);
    FrameInput frame = measured_frame();
    frame.instances = instances;
    frame.view.position = {0.0, 1.0, 0.0};
    const auto draws = [&] {
        frame.materials = materials;
        return s.settle(frame).draws;
    };
    materials[1].alpha_cutoff = 0.5f; // no texture: solid, no pass of its own
    const u32 untextured = draws();
    materials[1].alpha_cutoff = 0.0f;
    GIANT_CHECK(draws() == untextured);
    std::vector<u8> texels(4 * 4 * 4, 255);
    materials[1].base_color_texture = s.renderer->add_texture(material_desc(4, 4, rhi::Format::rgba8_srgb), texels);
    GIANT_CHECK(materials[1].base_color_texture != k_no_texture);
    const u32 one = draws(); // textured, solid
    materials[1].alpha_cutoff = 0.5f;
    const u32 per_kind = draws() - one; // its pass's draws (once per raster pass of the frame)
    GIANT_CHECK(per_kind > 0 && per_kind <= 2);
    materials[1].two_sided = true; // a two-sided cut-out: still one pass of its own
    GIANT_CHECK(draws() == one + per_kind);
    materials[0].two_sided = true; // and the plane two-sided: another
    GIANT_CHECK(draws() == one + 2 * per_kind);
    materials[1].alpha_cutoff = 0.0f;
    materials[0].two_sided = false;
    GIANT_CHECK(draws() == one + per_kind); // the two-sided cube beside the default
    GIANT_CHECK(!s.device->device_lost());
}

GIANT_TEST("render: d3d12 cut-outs: cut-away texels show what is behind, and let the sun through") {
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
    // 4x4 white texels: opaque, cut away, and opaque on the left half
    // (u < 0.5) only.
    const auto texture = [&](auto&& alpha) {
        std::vector<u8> texels(4 * 4 * 4, 255);
        for (u32 i = 0; i < 16; ++i) texels[i * 4 + 3] = alpha(i % 4);
        return renderer->add_texture(material_desc(4, 4, rhi::Format::rgba8_srgb), texels);
    };
    const TextureId solid = texture([](u32) { return u8{255}; });
    const TextureId clear = texture([](u32) { return u8{0}; });
    const TextureId half = texture([](u32 x) { return x < 2 ? u8{255} : u8{0}; });
    GIANT_CHECK(solid != k_no_texture && clear != k_no_texture && half != k_no_texture);

    FrameInput frame = measured_frame();
    frame.settings.auto_exposure = false;
    frame.settings.bloom = false;
    frame.settings.gi = false;
    frame.settings.physical_sky = false;
    frame.settings.reflections = false;
    frame.settings.screen_space_reflections = false;
    frame.settings.ambient_occlusion = false;
    frame.settings.contact_shadows = false;
    frame.settings.antialiasing = false;
    frame.lighting.background = {0.0f, 0.0f, 1.0f}; // blue where nothing is drawn
    frame.lighting.sun_light = {3.0f, 3.0f, 3.0f};
    frame.lighting.sky_light = {0.1f, 0.1f, 0.1f};
    frame.lighting.ground_light = {0.1f, 0.1f, 0.1f};
    std::vector<Instance> instances;
    std::vector<Material> materials;
    const auto draw = [&] {
        frame.instances = instances;
        frame.materials = materials;
        int quiet = 0;
        for (int i = 0; i < 64 && (i < 8 || quiet < 4); ++i) {
            rhi::CommandList* cmd = device->begin_frame(nullptr);
            GIANT_CHECK(cmd != nullptr);
            if (cmd != nullptr) {
                renderer->render(*cmd, target, frame);
                device->end_frame();
            }
            const RenderStats& st = renderer->last_stats();
            quiet = st.streamed_in == 0 && st.waiting == 0 && st.shadow_waiting == 0 ? quiet + 1 : 0;
        }
        device->wait_idle();
        return device->read_texture(target);
    };
    const auto pixel = [](const std::vector<u8>& image, u32 x, u32 y) {
        const usize i = (static_cast<usize>(y) * k_w + x) * 4;
        return std::array<int, 3>{image[i], image[i + 1], image[i + 2]};
    };

    // A 2 m card facing the camera, cut out on one half: that half shows
    // the blue background, the other the white card.
    instances.assign(1, Instance{});
    instances[0].mesh = renderer->builtin(BuiltinMesh::plane);
    instances[0].rotation = Quat{0.70710678f, 0.0f, 0.0f, 0.70710678f};
    instances[0].scale = {2.0f, 2.0f, 2.0f};
    instances[0].position = DVec3{0.0, 0.0, -2.0};
    materials.assign(1, Material{});
    materials[0].base_color = {1.0f, 1.0f, 1.0f};
    materials[0].base_color_texture = half;
    materials[0].alpha_cutoff = 0.5f;
    frame.view.position = DVec3{0.0, 0.0, 0.0};
    frame.lighting.sun_direction = Vec3{0.0f, 0.0f, 1.0f};
    const auto card = draw();
    const auto left = pixel(card, k_w / 2 - 12, k_h / 2);
    const auto right = pixel(card, k_w / 2 + 12, k_h / 2);
    const auto is_blue = [](const std::array<int, 3>& p) { return p[2] > p[0] + 100; };
    const auto is_white = [](const std::array<int, 3>& p) { return p[0] > 100 && std::abs(p[0] - p[2]) < 30; };
    std::printf("    card: left %d %d %d, right %d %d %d\n", left[0], left[1], left[2], right[0], right[1], right[2]);
    GIANT_CHECK((is_blue(left) && is_white(right)) || (is_white(left) && is_blue(right)));
    materials[0].alpha_cutoff = 0.0f; // solid: both halves drawn
    const auto whole = draw();
    GIANT_CHECK(is_white(pixel(whole, k_w / 2 - 12, k_h / 2)) && is_white(pixel(whole, k_w / 2 + 12, k_h / 2)));

    // A card 1 m over the ground, the sun at 45 degrees: the ground where
    // its shadow falls, looked down at, is dark under a solid card and lit
    // under one cut away.
    instances.assign(2, Instance{});
    instances[0].mesh = renderer->builtin(BuiltinMesh::plane);
    instances[0].scale = {40.0f, 1.0f, 40.0f};
    instances[1].mesh = renderer->builtin(BuiltinMesh::plane);
    instances[1].position = DVec3{0.0, 1.0, 0.0};
    instances[1].material = 1;
    materials.assign(2, Material{});
    materials[0].base_color = {0.8f, 0.8f, 0.8f};
    materials[1].base_color = {1.0f, 1.0f, 1.0f};
    materials[1].alpha_cutoff = 0.5f;
    materials[1].two_sided = true;
    frame.view.position = DVec3{-1.0, 6.0, 0.0};
    frame.view.orientation = quat_from_axis_angle({1.0f, 0.0f, 0.0f}, -k_pi * 0.5f); // looking down
    frame.lighting.sun_direction = normalize_or_zero(Vec3{1.0f, 1.0f, 0.0f});
    const auto ground_at_shadow = [&](TextureId t) {
        materials[1].base_color_texture = t;
        return pixel(draw(), k_w / 2, k_h / 2);
    };
    const auto shaded = ground_at_shadow(solid);
    const auto through = ground_at_shadow(clear);
    instances.resize(1); // no card
    const auto open = pixel(draw(), k_w / 2, k_h / 2);
    std::printf("    ground: under a solid card %d, a cut-away one %d, none %d\n", shaded[0], through[0], open[0]);
    GIANT_CHECK(through[0] > shaded[0] + 40);
    GIANT_CHECK(std::abs(through[0] - open[0]) <= 3);
    GIANT_CHECK(!device->device_lost() && device->validation_errors() == 0);
    device->destroy(target);
}

GIANT_TEST("render: the light in the air is worked out before shading, with fog or dust and a light to show") {
    NullScene s;
    if (s.renderer == nullptr) return;
    std::vector<Instance> instances(1);
    instances[0].mesh = s.renderer->builtin(BuiltinMesh::plane);
    instances[0].scale = {100.0f, 1.0f, 100.0f};
    std::vector<LocalLight> lights(1);
    lights[0].position = {0.0, 2.0, -6.0};
    lights[0].range = 8.0f;
    lights[0].intensity = 5.0f;
    FrameInput frame = measured_frame();
    frame.instances = instances;
    frame.view.position = {0.0, 2.0, 0.0};
    frame.lighting.sun_direction = normalize_or_zero(Vec3{0.3f, 0.8f, -0.4f});
    frame.settings.antialiasing = false;
    const auto timed = [&s](const char* name) {
        const auto timings = s.device->gpu_timings();
        return std::any_of(timings.begin(), timings.end(), [name](const rhi::GpuTiming& t) { return t.name == name; });
    };
    const auto before = [&s](const char* a, const char* b) {
        usize at_a = 0, at_b = 0, i = 0;
        for (const rhi::GpuTiming& t : s.device->gpu_timings()) {
            ++i;
            if (t.name == a) at_a = i;
            if (t.name == b) at_b = i;
        }
        return at_a != 0 && at_b != 0 && at_a < at_b;
    };
    // Without a sky: none.
    RenderStats st = s.draw(frame);
    GIANT_CHECK(!st.air_light && !timed("air light"));
    // A clear day: the dust in the air shows the sun's shafts.
    frame.sky.on = true;
    st = s.draw(frame);
    GIANT_CHECK(st.air_light && before("sky", "air light") && before("air light", "shading"));
    // No dust and no fog: nothing to show it.
    frame.settings.air_dust = 0.0f;
    st = s.draw(frame);
    GIANT_CHECK(!st.air_light && !timed("air light"));
    // Fog, and the sun's shadows to fall through it; without them the sun alone changes nothing.
    frame.sky.fog_density = 0.02f;
    st = s.draw(frame);
    GIANT_CHECK(st.shadows && st.air_light && st.air_shelter);
    frame.settings.shadows = false;
    st = s.draw(frame);
    GIANT_CHECK(st.air_light && st.air_shelter); // (fog is dark in a closed room, whatever the sun)
    frame.settings.voxel_world = false; // (nothing to tell a room by)
    st = s.draw(frame);
    GIANT_CHECK(!st.air_light && !st.air_shelter);
    frame.settings.voxel_world = true;
    frame.settings.weather_cover = false;
    st = s.draw(frame);
    GIANT_CHECK(!st.air_light && !st.air_shelter);
    frame.settings.shadows = true;
    st = s.draw(frame);
    GIANT_CHECK(st.air_light);
    // No sun and no lamp: nothing to light it; a lamp alone does.
    frame.lighting.sun_light = {0.0f, 0.0f, 0.0f};
    st = s.draw(frame);
    GIANT_CHECK(!st.air_light);
    frame.lights = lights;
    st = s.draw(frame);
    GIANT_CHECK(st.lights == 1 && st.air_light);
    // Off; odd values are kept in range; views of the geometry have none.
    frame.settings.air_light = false;
    st = s.draw(frame);
    GIANT_CHECK(!st.air_light && !timed("air light"));
    frame.settings.air_light = true;
    frame.settings.air_light_distance = NAN;
    frame.settings.air_dust = NAN;
    st = s.draw(frame);
    GIANT_CHECK(st.air_light);
    frame.settings.debug_view = DebugView::triangles;
    st = s.draw(frame);
    GIANT_CHECK(!st.air_light);
}

GIANT_TEST("render: how open the ground stands is looked for only where rain or snow lies, shadows or none") {
    NullScene s;
    if (s.renderer == nullptr) return;
    std::vector<Instance> instances(1);
    instances[0].mesh = s.renderer->builtin(BuiltinMesh::plane);
    instances[0].scale = {100.0f, 1.0f, 100.0f};
    FrameInput frame;
    frame.instances = instances;
    frame.view.position = {0.0, 2.0, 0.0};
    frame.lighting.sun_direction = normalize_or_zero(Vec3{0.3f, 0.8f, -0.4f});
    frame.sky.on = true;
    // Dry: the sun's shadows alone.
    RenderStats st = s.draw(frame);
    GIANT_CHECK(!st.weather_cover && st.sun_pass && !st.open_pass);
    // Wet, snowy, both.
    for (const auto& [wetness, snow] : {std::pair{1.0f, 0.0f}, std::pair{0.0f, 1.0f}, std::pair{0.5f, 0.5f}, std::pair{0.001f, 0.0f}}) {
        frame.sky.wetness = wetness;
        frame.sky.snow_cover = snow;
        st = s.draw(frame);
        GIANT_CHECK(st.wet_surfaces && st.weather_cover && st.sun_pass && st.open_pass);
    }
    // No shadows (a low level, a night without a moon): the same.
    frame.settings.shadows = false;
    st = s.draw(frame);
    GIANT_CHECK(!st.shadows && st.sun_pass && st.open_pass);
    // Nothing that shelters, no wet surfaces, no sky, another view: not looked for.
    frame.settings.weather_cover = false;
    st = s.draw(frame);
    GIANT_CHECK(!st.sun_pass && !st.open_pass);
    frame.settings.weather_cover = true;
    frame.settings.wet_surfaces = false;
    st = s.draw(frame);
    GIANT_CHECK(!st.sun_pass && !st.open_pass);
    frame.settings.wet_surfaces = true;
    frame.sky.on = false;
    st = s.draw(frame);
    GIANT_CHECK(!st.sun_pass && !st.open_pass);
    frame.sky.on = true;
    frame.settings.debug_view = DebugView::triangles;
    st = s.draw(frame);
    GIANT_CHECK(!st.sun_pass && !st.open_pass);
    // The shadow views hold how the sun was looked up in its place.
    frame.settings.shadows = true;
    frame.settings.debug_view = DebugView::shadow_search;
    st = s.draw(frame);
    GIANT_CHECK(st.sun_pass && !st.open_pass);
    // Nor the light alone, which shows no weather.
    frame.settings.debug_view = DebugView::lighting;
    st = s.draw(frame);
    GIANT_CHECK(st.sun_pass && !st.open_pass);
    frame.settings.debug_view = DebugView::lit;
    st = s.draw(frame);
    GIANT_CHECK(st.sun_pass && st.open_pass);
}

GIANT_TEST("render: d3d12 light shafts: fog in a wall's shadow is darker; a lamp lights the fog round it") {
    rhi::DeviceDesc desc;
    desc.backend = rhi::Backend::d3d12;
    desc.software_adapter = true;
    desc.debug_layer = true;
    auto device = rhi::create_device(desc);
    if (device == nullptr) return; // not on Windows
    auto renderer = Renderer::create(*device);
    GIANT_CHECK(renderer != nullptr);
    if (renderer == nullptr) return;
    constexpr u32 k_w = 160, k_h = 90;
    rhi::TextureDesc target_desc;
    target_desc.width = k_w;
    target_desc.height = k_h;
    target_desc.format = rhi::Format::rgba8_srgb;
    target_desc.usage = rhi::TextureUsage::render_target;
    const rhi::TextureHandle target = device->create_texture(target_desc);
    // A dark ground; the sun from the right (+x), 37 degrees up. A wall on
    // the right (40 m tall, from 10 to 70 m ahead) shades the air the
    // camera looks through ahead: the fog there, 10 to 70 m off (over half
    // of what comes through of it).
    std::vector<Instance> instances(2);
    instances[0].mesh = renderer->builtin(BuiltinMesh::plane);
    instances[0].scale = {4000.0f, 1.0f, 4000.0f};
    instances[0].always_mesh = true;
    instances[1].mesh = renderer->builtin(BuiltinMesh::cube);
    instances[1].position = DVec3{20.0, 20.0, -40.0};
    instances[1].scale = {1.0f, 40.0f, 60.0f};
    instances[1].always_mesh = true;
    std::vector<Material> materials(1);
    materials[0].base_color = {0.2f, 0.2f, 0.2f};
    materials[0].roughness = 0.9f;
    FrameInput frame = measured_frame();
    frame.settings.auto_exposure = false;
    frame.settings.bloom = false;
    frame.settings.gi = false;
    frame.settings.voxel_world = false;
    frame.settings.antialiasing = false;
    frame.settings.ambient_occlusion = false;
    frame.settings.contact_shadows = false;
    frame.settings.reflections = false;
    frame.settings.physical_sky = false;
    frame.settings.air_dust = 0.0f; // (the fog alone first)
    frame.view.position = {0.0, 2.0, 0.0};
    frame.view.vertical_fov_degrees = 50.0f;
    frame.instances = instances;
    frame.materials = materials;
    frame.lighting.sun_direction = normalize_or_zero(Vec3{0.8f, 0.6f, 0.0f});
    frame.lighting.sun_light = {2.6f, 2.5f, 2.3f};
    frame.lighting.sky_light = {0.15f, 0.25f, 0.45f};
    frame.lighting.ground_light = {0.08f, 0.07f, 0.06f};
    frame.sky.on = true;
    frame.sky.sun_top = {3.0f, 3.0f, 3.0f};
    frame.sky.fog_density = 0.02f;
    frame.sky.fog_falloff = 1.0f / 200.0f;
    const auto draw = [&] {
        int quiet = 0;
        for (int i = 0; i < 64 && (i < 8 || quiet < 4); ++i) {
            rhi::CommandList* cmd = device->begin_frame(nullptr);
            GIANT_CHECK(cmd != nullptr);
            if (cmd != nullptr) {
                renderer->render(*cmd, target, frame);
                device->end_frame();
            }
            const RenderStats& st = renderer->last_stats();
            quiet = st.streamed_in == 0 && st.waiting == 0 && st.shadow_drawn == 0 && st.shadow_waiting == 0 ? quiet + 1 : 0;
        }
        device->wait_idle();
        return device->read_texture(target);
    };
    // The pixel looked at: straight ahead, a little over the horizon (fog, far off).
    const auto green = [](const std::vector<u8>& image, u32 x, u32 y) {
        const usize i = (static_cast<usize>(y) * k_w + x) * 4;
        return i + 3 < image.size() ? static_cast<int>(image[i + 1]) : -1;
    };
    const u32 x = k_w / 2, y = k_h / 2 - 4;
    const std::vector<u8> shaded = draw();
    GIANT_CHECK(renderer->last_stats().air_light);
    frame.settings.air_light = false;
    const std::vector<u8> plain = draw();
    GIANT_CHECK(!renderer->last_stats().air_light);
    // Without the wall the fog is as without the light in the air: open ground does not change.
    frame.settings.air_light = true;
    frame.instances = std::span<const Instance>(instances.data(), 1);
    const std::vector<u8> open = draw();
    frame.settings.air_light = false;
    const std::vector<u8> open_plain = draw();
    std::printf("    fog ahead: in the wall's shade %d, without the light in the air %d; open %d, plain %d\n",
                green(shaded, x, y), green(plain, x, y), green(open, x, y), green(open_plain, x, y));
    GIANT_CHECK(green(plain, x, y) > 40);
    GIANT_CHECK(green(shaded, x, y) + 10 < green(plain, x, y));
    GIANT_CHECK(std::abs(green(open, x, y) - green(open_plain, x, y)) <= 2);
    // Night, a lamp 8 m ahead over the ground: the fog round it glows, most
    // towards it; the dust alone gives a fainter glow.
    std::vector<LocalLight> lights(1);
    lights[0].position = {0.0, 2.0, -8.0};
    lights[0].range = 12.0f;
    lights[0].intensity = 40.0f;
    frame.lights = lights;
    frame.lighting.sun_light = {0.0f, 0.0f, 0.0f};
    frame.lighting.sky_light = {0.0f, 0.0f, 0.0f};
    frame.lighting.ground_light = {0.0f, 0.0f, 0.0f};
    frame.settings.shadows = false;
    frame.settings.air_light = true;
    const std::vector<u8> glow = draw();
    GIANT_CHECK(renderer->last_stats().air_light && renderer->last_stats().lights == 1);
    frame.settings.air_light = false;
    const std::vector<u8> dark = draw();
    frame.settings.air_light = true;
    frame.sky.fog_density = 0.0f;
    frame.settings.air_dust = 0.01f;
    const std::vector<u8> dusty = draw();
    const u32 up = k_h / 2 - 20; // over the lamp, well off the ground
    std::printf("    lamp in fog: at it %d, to the side %d, without %d; in dust %d\n", green(glow, x, up),
                green(glow, 8, up), green(dark, x, up), green(dusty, x, up));
    GIANT_CHECK(green(glow, x, up) > green(dark, x, up) + 6);
    GIANT_CHECK(green(glow, x, up) > green(glow, 8, up));
    GIANT_CHECK(green(dusty, x, up) > 0);
    GIANT_CHECK(!device->device_lost() && device->validation_errors() == 0);
    device->destroy(target);
}

GIANT_TEST("render: glass is drawn in a pass of its own after shading, only with glass in the frame and the setting on") {
    NullScene s;
    if (s.renderer == nullptr) return;
    std::vector<Instance> instances(2);
    instances[0].mesh = s.renderer->builtin(BuiltinMesh::plane);
    instances[0].scale = {100.0f, 1.0f, 100.0f};
    instances[1].mesh = s.renderer->builtin(BuiltinMesh::cube);
    instances[1].position = {0.0, 1.0, -5.0};
    instances[1].material = 1;
    std::vector<Material> materials(2);
    FrameInput frame = measured_frame();
    frame.instances = instances;
    frame.materials = materials;
    frame.view.position = {0.0, 1.0, 0.0};
    const auto timed = [&s](const char* name) {
        const auto timings = s.device->gpu_timings();
        return std::any_of(timings.begin(), timings.end(), [name](const rhi::GpuTiming& t) { return t.name == name; });
    };
    const auto before = [&s](const char* a, const char* b) {
        usize at_a = 0, at_b = 0, i = 0;
        for (const rhi::GpuTiming& t : s.device->gpu_timings()) {
            ++i;
            if (t.name == a) at_a = i;
            if (t.name == b) at_b = i;
        }
        return at_a != 0 && at_b != 0 && at_a < at_b;
    };
    // No glass: no pass.
    RenderStats st = s.settle(frame);
    const u32 solid_draws = st.draws;
    GIANT_CHECK(!st.glass && !timed("glass"));
    // Glass: its visibility drawn apart and the pass over the shaded frame.
    materials[1].glass = true;
    frame.materials = materials;
    st = s.settle(frame);
    GIANT_CHECK(st.glass && before("shading", "glass") && before("glass", "post"));
    GIANT_CHECK(st.draws > solid_draws);
    // None of it in the view (behind the camera): no pass, though the material is there.
    instances[1].position = {0.0, 1.0, 50.0};
    frame.instances = instances;
    st = s.settle(frame);
    GIANT_CHECK(!st.glass && !timed("glass"));
    instances[1].position = {0.0, 1.0, -5.0};
    frame.instances = instances;
    st = s.settle(frame);
    GIANT_CHECK(st.glass && timed("glass"));
    // Its far walls (on by default): glass drawn once more for its last surfaces (more draws), and not with the setting off.
    GIANT_CHECK(st.glass_back_walls);
    frame.settings.glass_back_walls = true;
    st = s.settle(frame);
    GIANT_CHECK(st.glass_back_walls);
    const u32 two_layers = st.draws;
    frame.settings.glass_back_walls = false;
    st = s.settle(frame);
    GIANT_CHECK(st.glass && !st.glass_back_walls && st.draws < two_layers);
    frame.settings.glass_back_walls = true;
    // Frosted or snowed on, its film's light in a pass at half size; not on a mild day, nor with half_size_bounce off.
    GIANT_CHECK(!st.glass_film_pass);
    frame.sky.on = true;
    st = s.settle(frame);
    GIANT_CHECK(st.glass && !st.glass_film_pass);
    frame.sky.frost = 1.0f;
    st = s.settle(frame);
    GIANT_CHECK(st.glass && st.half_size_bounce && st.glass_film_pass);
    frame.settings.half_size_bounce = false;
    st = s.settle(frame);
    GIANT_CHECK(st.glass && !st.glass_film_pass);
    frame.settings.half_size_bounce = true;
    frame.sky.frost = 0.0f;
    frame.sky.on = false;
    // The setting off, or a debug view: drawn solid, as before.
    frame.settings.glass = false;
    st = s.settle(frame);
    GIANT_CHECK(!st.glass && !timed("glass") && st.draws == solid_draws);
    frame.settings.glass = true;
    frame.settings.debug_view = DebugView::clusters;
    st = s.settle(frame);
    GIANT_CHECK(!st.glass && !timed("glass"));
    frame.settings.debug_view = DebugView::lit;
    st = s.settle(frame);
    GIANT_CHECK(st.glass && timed("glass"));
    // Hair, a cut-out or two sides set as well: still glass.
    materials[1].two_sided = true;
    materials[1].alpha_cutoff = 0.5f;
    frame.materials = materials;
    st = s.settle(frame);
    GIANT_CHECK(st.glass && timed("glass"));
    // Without multisampling too.
    frame.settings.multisampling = false;
    st = s.settle(frame);
    GIANT_CHECK(st.glass && timed("glass"));
    GIANT_CHECK(!s.device->device_lost());
}

GIANT_TEST("render: d3d12 glass: what is behind shows through it, tinted and frosted; glass behind a wall does not show") {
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

    FrameInput frame = measured_frame();
    frame.settings.auto_exposure = false;
    frame.settings.bloom = false;
    frame.settings.gi = false;
    frame.settings.voxel_world = false;
    frame.settings.physical_sky = false;
    frame.settings.reflections = false;
    frame.settings.screen_space_reflections = false;
    frame.settings.ambient_occlusion = false;
    frame.settings.contact_shadows = false;
    frame.settings.antialiasing = false;
    frame.lighting.background = {0.0f, 0.0f, 1.0f}; // blue where nothing is drawn
    frame.lighting.sun_light = {3.0f, 3.0f, 3.0f};
    frame.lighting.sky_light = {0.1f, 0.1f, 0.1f};
    frame.lighting.ground_light = {0.1f, 0.1f, 0.1f};
    // (From the side: its mirror image in the pane is off the view.)
    frame.lighting.sun_direction = normalize_or_zero(Vec3{0.6f, 0.5f, 0.6f});
    frame.view.position = DVec3{0.0, 0.0, 0.0};
    std::vector<Instance> instances;
    std::vector<Material> materials;
    bool glass_seen = false;
    const auto draw = [&] {
        frame.instances = instances;
        frame.materials = materials;
        int quiet = 0;
        for (int i = 0; i < 64 && (i < 8 || quiet < 4); ++i) {
            rhi::CommandList* cmd = device->begin_frame(nullptr);
            GIANT_CHECK(cmd != nullptr);
            if (cmd != nullptr) {
                renderer->render(*cmd, target, frame);
                device->end_frame();
            }
            const RenderStats& st = renderer->last_stats();
            quiet = st.streamed_in == 0 && st.waiting == 0 && st.shadow_waiting == 0 ? quiet + 1 : 0;
        }
        glass_seen = renderer->last_stats().glass;
        device->wait_idle();
        return device->read_texture(target);
    };
    const auto pixel = [](const std::vector<u8>& image, u32 x, u32 y) {
        const usize i = (static_cast<usize>(y) * k_w + x) * 4;
        return std::array<int, 3>{image[i], image[i + 1], image[i + 2]};
    };
    const auto is_blue = [](const std::array<int, 3>& p) { return p[2] > p[0] + 100; };
    const auto is_white = [](const std::array<int, 3>& p) { return p[0] > 100 && std::abs(p[0] - p[2]) < 30; };
    const Quat upright{0.70710678f, 0.0f, 0.0f, 0.70710678f}; // a plane facing the camera
    const u32 cx = k_w / 2, cy = k_h / 2;

    // A clear 2 m pane before the blue background: the background shows
    // through it; with the setting off it is a white card.
    instances.assign(1, Instance{});
    instances[0].mesh = renderer->builtin(BuiltinMesh::plane);
    instances[0].rotation = upright;
    instances[0].scale = {2.0f, 2.0f, 2.0f};
    instances[0].position = DVec3{0.0, 0.0, -2.0};
    materials.assign(1, Material{});
    materials[0].base_color = {1.0f, 1.0f, 1.0f};
    materials[0].roughness = 0.05f;
    materials[0].glass = true;
    const auto clear = pixel(draw(), cx - 6, cy);
    GIANT_CHECK(glass_seen);
    frame.settings.glass = false;
    const auto card = pixel(draw(), cx - 6, cy);
    GIANT_CHECK(!glass_seen);
    frame.settings.glass = true;
    std::printf("    pane before the background: glass %d %d %d, solid %d %d %d\n", clear[0], clear[1], clear[2], card[0],
                card[1], card[2]);
    GIANT_CHECK(is_blue(clear) && is_white(card));

    // A lit white wall 4 m off behind the pane: white through clear glass
    // (a little is lost to the pane's own reflection), red through red.
    const Instance pane = instances[0]; // (a copy: assign() may not be given one of the vector's own)
    instances.assign(2, pane);
    instances[1].scale = {12.0f, 12.0f, 12.0f};
    instances[1].position = DVec3{0.0, 0.0, -4.0};
    instances[1].material = 1;
    const Material pane_glass = materials[0];
    materials.assign(2, pane_glass);
    materials[1] = Material{};
    materials[1].base_color = {1.0f, 1.0f, 1.0f};
    materials[1].roughness = 0.9f;
    const auto through_clear = pixel(draw(), cx - 6, cy);
    materials[0].base_color = {1.0f, 0.1f, 0.1f};
    const auto through_red = pixel(draw(), cx - 6, cy);
    instances[0].position = DVec3{0.0, 0.0, -6.0}; // the pane behind the wall
    const auto hidden = pixel(draw(), cx - 6, cy);
    instances.erase(instances.begin());
    instances[0].material = 0;
    materials.erase(materials.begin());
    const auto bare = pixel(draw(), cx - 6, cy);
    GIANT_CHECK(!glass_seen);
    std::printf("    wall: bare %d %d %d, through clear %d %d %d, through red %d %d %d, pane behind it %d %d %d\n", bare[0],
                bare[1], bare[2], through_clear[0], through_clear[1], through_clear[2], through_red[0], through_red[1],
                through_red[2], hidden[0], hidden[1], hidden[2]);
    GIANT_CHECK(is_white(bare) && is_white(through_clear) && std::abs(through_clear[0] - bare[0]) <= 24);
    GIANT_CHECK(through_red[0] > 100 && through_red[1] < through_red[0] - 60 && through_red[2] < through_red[0] - 60);
    GIANT_CHECK(std::abs(hidden[0] - bare[0]) <= 2 && std::abs(hidden[1] - bare[1]) <= 2 && std::abs(hidden[2] - bare[2]) <= 2);

    // A dark wall with a glowing slab over its left half, behind the
    // pane: sharp through smooth glass, spread over the slab's edge through
    // frosted (rough) glass.
    instances.assign(3, Instance{});
    instances[0].mesh = renderer->builtin(BuiltinMesh::plane);
    instances[0].rotation = upright;
    instances[0].scale = {2.0f, 2.0f, 2.0f};
    instances[0].position = DVec3{0.0, 0.0, -2.0};
    instances[1] = instances[0];
    instances[1].scale = {12.0f, 12.0f, 12.0f};
    instances[1].position = DVec3{0.0, 0.0, -4.0};
    instances[1].material = 1;
    instances[2].mesh = renderer->builtin(BuiltinMesh::cube);
    instances[2].scale = {4.0f, 8.0f, 0.1f};
    instances[2].position = DVec3{-2.0, 0.0, -3.9};
    instances[2].material = 2;
    materials.assign(3, Material{});
    materials[0].base_color = {1.0f, 1.0f, 1.0f};
    materials[0].roughness = 0.05f;
    materials[0].glass = true;
    materials[1].base_color = {0.02f, 0.02f, 0.02f};
    materials[2].base_color = {0.0f, 0.0f, 0.0f};
    materials[2].emissive = {1.0f, 1.0f, 1.0f};
    frame.lighting.sun_light = {0.0f, 0.0f, 0.0f};
    frame.lighting.sky_light = {0.0f, 0.0f, 0.0f};
    frame.lighting.ground_light = {0.0f, 0.0f, 0.0f};
    // The light that crosses to the dark side of the slab's edge: the four pixels right of it.
    const auto spill = [&] {
        const auto image = draw();
        int sum = 0;
        for (u32 x = cx; x < cx + 4; ++x) sum += pixel(image, x, cy)[0];
        return sum;
    };
    const int sharp = spill();
    materials[0].roughness = 1.0f;
    const int frosted = spill();
    std::printf("    past the slab's edge: smooth glass %d, frosted %d\n", sharp, frosted);
    GIANT_CHECK(frosted > sharp + 20);

    // Wear on the pane (Material::glass_smudges and on), in the sun before the dark wall: its film
    // catches the light, so the pane reads paler than clean glass over the dark; none with grime off.
    instances.resize(2);
    materials[0].roughness = 0.05f;
    frame.lighting.sun_light = {3.0f, 3.0f, 3.0f};
    frame.lighting.sky_light = {0.3f, 0.3f, 0.3f};
    frame.lighting.ground_light = {0.1f, 0.1f, 0.1f};
    const auto mean = [&] {
        const auto image = draw();
        int sum = 0;
        for (u32 y = cy - 8; y < cy + 8; ++y) {
            for (u32 x = cx - 8; x < cx + 8; ++x) sum += pixel(image, x, y)[1];
        }
        return sum / 256;
    };
    const int clean = mean();
    materials[0].glass_smudges = 1.0f;
    materials[0].glass_prints = 1.0f;
    materials[0].glass_dust = 1.0f;
    materials[0].glass_spots = 1.0f;
    const int worn = mean();
    frame.settings.grime = false;
    const int worn_off = mean();
    frame.settings.grime = true;
    std::printf("    pane before the dark wall: clean %d, worn %d, worn with grime off %d\n", clean, worn, worn_off);
    GIANT_CHECK(worn > clean + 10 && std::abs(worn_off - clean) <= 2);
    GIANT_CHECK(!device->device_lost() && device->validation_errors() == 0);
    device->destroy(target);
}

GIANT_TEST("render: characters' capsules are taken by the voxel bricks lit, under global illumination (null device)") {
    NullScene s;
    if (s.renderer == nullptr) return;
    std::vector<Instance> instances(1);
    instances[0].mesh = s.renderer->builtin(BuiltinMesh::plane);
    instances[0].scale = {20.0f, 1.0f, 20.0f};
    std::vector<Occluder> bodies(2);
    bodies[0].a = {0.0, 1.0, -3.0};
    bodies[0].b = {0.0, 2.0, -3.0};
    bodies[0].radius = 2.0f;
    bodies[1].a = {0.0, 1.0, 9000.0}; // near no brick
    bodies[1].b = {0.0, 1.5, 9000.0};
    bodies[1].radius = 0.2f;
    FrameInput frame = measured_frame();
    frame.instances = instances;
    frame.occluders = bodies;
    frame.view.position = {0.0, 3.0, 0.0};
    frame.lighting.sun_direction = {0.0f, 0.0f, 0.0f}; // (no sun: the far one shades nothing either)
    frame.settings.antialiasing = false;
    frame.settings.voxel_ms_per_frame = 1000.0f;
    RenderStats st = s.draw(frame);
    for (int i = 0; i < 64 && (st.voxel_pending > 0 || st.gi_waiting > 0 || st.gi_bodies == 0); ++i) st = s.draw(frame);
    GIANT_CHECK(st.gi && st.gi_bodies == 1);
    frame.settings.gi_characters = false;
    st = s.draw(frame);
    GIANT_CHECK(st.gi && st.gi_bodies == 0);
    frame.settings.gi_characters = true;
    frame.settings.character_occlusion = false; // (the pixels' pass off: the voxel light's part stays)
    st = s.draw(frame);
    GIANT_CHECK(st.gi && st.gi_bodies == 1);
    frame.settings.gi = false;
    st = s.draw(frame);
    GIANT_CHECK(!st.gi && st.gi_bodies == 0);
    frame.settings.gi = true;
    frame.occluders = {};
    st = s.draw(frame);
    GIANT_CHECK(st.gi && st.gi_bodies == 0);
    GIANT_CHECK(!s.device->device_lost());
}

GIANT_TEST("render: d3d12 a character's body shades the voxel world's light from the sun and tints what is near it") {
    rhi::DeviceDesc desc;
    desc.backend = rhi::Backend::d3d12;
    desc.debug_layer = true;
    desc.software_adapter = true;
    auto device = rhi::create_device(desc);
    if (device == nullptr) return; // not on Windows
    RendererDesc rd;
    rd.voxel_clipmap.levels = 6;
    rd.voxel_clipmap.bricks_per_axis = 16;
    rd.voxel_bricks = 4096;
    auto renderer = Renderer::create(*device, rd);
    GIANT_CHECK(renderer != nullptr);
    if (renderer == nullptr) return;
    constexpr u32 k_w = 96, k_h = 64;
    rhi::TextureDesc target_desc;
    target_desc.width = k_w;
    target_desc.height = k_h;
    target_desc.format = rhi::Format::rgba8_srgb;
    target_desc.usage = rhi::TextureUsage::render_target;
    const rhi::TextureHandle target = device->create_texture(target_desc);
    // White ground under a sun 37 degrees up in the east (+X), no sky. A red
    // body 3 m wide (a capsule, with no mesh: nothing draws or shadows the
    // pixels) hangs with its middle 1.6 m up: its shadow lies on the ground
    // from x = -4.6 to 0.4. The camera 6 m up looks down (screen right is
    // +X, some 0.108 m a pixel).
    const DVec3 origin{-40'000.0, 120.0, 70'000.0};
    std::vector<Instance> instances(1);
    instances[0].mesh = renderer->builtin(BuiltinMesh::plane);
    instances[0].position = origin;
    instances[0].scale = {12.0f, 1.0f, 12.0f};
    std::vector<Material> materials(1);
    materials[0].base_color = {0.8f, 0.8f, 0.8f};
    materials[0].roughness = 0.9f;
    std::vector<Occluder> bodies(1);
    bodies[0].a = origin + DVec3{0.0, 1.6, -0.3};
    bodies[0].b = origin + DVec3{0.0, 1.6, 0.3};
    bodies[0].radius = 1.5f;
    bodies[0].albedo = {1.0f, 0.0f, 0.0f};
    FrameInput frame = measured_frame();
    frame.settings.auto_exposure = false;
    frame.settings.bloom = false;
    frame.settings.antialiasing = false;
    frame.settings.physical_sky = false;
    frame.settings.ambient_occlusion = false;
    frame.settings.contact_shadows = false;
    frame.settings.voxel_ms_per_frame = 1000.0f;
    frame.settings.gi_bricks_per_frame = 4096;
    frame.settings.debug_view = DebugView::voxels;
    frame.view.position = origin + DVec3{0.0, 6.0, 0.0};
    frame.view.orientation = quat_from_axis_angle({1.0f, 0.0f, 0.0f}, -k_pi * 0.5f);
    frame.instances = instances;
    frame.materials = materials;
    frame.occluders = bodies;
    frame.lighting.background = {0.0f, 0.0f, 0.0f};
    frame.lighting.sun_direction = {0.8f, 0.6f, 0.0f};
    frame.lighting.sun_light = {3.0f, 3.0f, 3.0f};
    frame.lighting.sky_light = {0.0f, 0.0f, 0.0f};
    frame.lighting.ground_light = {0.0f, 0.0f, 0.0f};
    const auto draw = [&](bool characters) {
        frame.settings.gi_characters = characters;
        for (int i = 0; i < 16; ++i) {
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
    const auto at = [](const std::vector<u8>& p, double x, u32 c) {
        const u32 col = static_cast<u32>(static_cast<int>(k_w / 2) + static_cast<int>(x / 0.108));
        const usize i = (static_cast<usize>(k_h / 2) * k_w + col) * 4 + c;
        return i < p.size() ? int{p[i]} : -1;
    };
    // The voxel world as it is lit (the voxel view): with the body, the
    // ground in its shadow is dark and the sunlit ground east of it, which
    // sees its lit side, is redder; without, neither.
    const std::vector<u8> with = draw(true);
    GIANT_CHECK(renderer->last_stats().gi && renderer->last_stats().gi_bodies == 1);
    const std::vector<u8> without = draw(false);
    GIANT_CHECK(renderer->last_stats().gi_bodies == 0);
    std::printf("    voxels' green in the body's shadow (x = -2.1): with %d, without %d; red-green east of it (x = 1.6): with %d, "
                "without %d; far from it (x = 4.6) green: with %d, without %d\n",
                at(with, -2.1, 1), at(without, -2.1, 1), at(with, 1.6, 0) - at(with, 1.6, 1),
                at(without, 1.6, 0) - at(without, 1.6, 1), at(with, 4.6, 1), at(without, 4.6, 1));
    GIANT_CHECK(at(without, -2.1, 1) > 40);
    GIANT_CHECK(at(with, -2.1, 1) >= 0 && at(with, -2.1, 1) * 2 < at(without, -2.1, 1));
    GIANT_CHECK(at(with, 1.6, 0) - at(with, 1.6, 1) > at(without, 1.6, 0) - at(without, 1.6, 1) + 3);
    GIANT_CHECK(at(with, 4.6, 1) > 40 && std::abs(at(with, 4.6, 1) - at(without, 4.6, 1)) <= 12);
    GIANT_CHECK(!device->device_lost() && device->validation_errors() == 0);
    device->destroy(target);
}

GIANT_TEST("render: the sun's cover pages are there and drawn from the first frame, with nothing asking") {
    NullScene s;
    if (s.renderer == nullptr) return;
    std::vector<Instance> instances(1);
    instances[0].mesh = s.renderer->builtin(BuiltinMesh::plane);
    instances[0].scale = {40.0f, 1.0f, 40.0f};
    FrameInput frame = measured_frame();
    frame.instances = instances;
    frame.view.position = {0.0, 2.0, 0.0};
    frame.lighting.sun_direction = {0.3f, 0.9f, 0.2f};
    frame.settings.antialiasing = false;
    RenderStats st = s.draw(frame);
    GIANT_CHECK(st.shadows && st.shadow_pages == 27 && st.shadow_drawn == 27 && st.shadow_waiting == 0);
    GIANT_CHECK(st.shadow_draws == 3); // a pass for each of the three levels
    st = s.draw(frame);
    GIANT_CHECK(st.shadow_pages == 27 && st.shadow_drawn == 0 && st.shadow_draws == 0);
    GIANT_CHECK(!st.shadow_previous && st.shadow_current_weight == 1.0f);
    // A sun step: the view before it is held, shown first, while the new one's pages are drawn.
    frame.lighting.sun_direction = {0.3f, 0.9f, 0.22f};
    st = s.draw(frame);
    GIANT_CHECK(st.shadow_previous && st.shadow_current_weight < 1.0f && st.shadow_drawn == 27);
    for (u32 i = 0; i < 20; ++i) {
        st = s.draw(frame);
    }
    GIANT_CHECK(!st.shadow_previous && st.shadow_current_weight == 1.0f && st.shadow_pages == 27);
    frame.lighting.sun_direction = {0.3f, 0.9f, 0.2f};
    // Without: none (the null device's shading asks for nothing).
    NullScene bare(false);
    if (bare.renderer == nullptr) return;
    frame.instances = instances;
    instances[0].mesh = bare.renderer->builtin(BuiltinMesh::plane);
    st = bare.draw(frame);
    GIANT_CHECK(st.shadow_pages == 0 && st.shadow_drawn == 0);
}

GIANT_TEST("render: d3d12 a thunderstorm far off stands grey against a clear sky, and its lightning lights it at night") {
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
    constexpr u32 k_w = 128, k_h = 96;
    rhi::TextureDesc target_desc;
    target_desc.width = k_w;
    target_desc.height = k_h;
    target_desc.format = rhi::Format::rgba8_srgb;
    target_desc.usage = rhi::TextureUsage::render_target;
    const rhi::TextureHandle target = device->create_texture(target_desc);
    FrameInput frame = measured_frame();
    frame.settings.auto_exposure = false;
    frame.settings.bloom = false;
    frame.settings.physical_sky = false;
    frame.settings.gi = false;
    frame.settings.voxel_world = false;
    frame.settings.shadows = false;
    frame.settings.antialiasing = false;
    // Looking north (-z), a little up: the storm 40 km off fills the middle.
    frame.view.position = {0.0, 2.0, 0.0};
    frame.view.orientation = quat_from_axis_angle({1.0f, 0.0f, 0.0f}, degrees_to_radians(10.0f));
    frame.view.vertical_fov_degrees = 40.0f;
    frame.lighting.sun_direction = normalize_or_zero(Vec3{0.3f, 0.6f, 0.5f});
    frame.lighting.sun_light = {2.6f, 2.5f, 2.3f};
    frame.lighting.sky_light = {0.15f, 0.25f, 0.45f};
    frame.lighting.ground_light = {0.08f, 0.07f, 0.06f};
    frame.sky.on = true;
    frame.sky.sun_top = {3.0f, 3.0f, 3.0f};
    frame.sky.cloud_cover = 0.0f; // no layer: the storm alone
    frame.sky.storm_count = 1;
    StormCloud& storm = frame.sky.storms[0];
    storm.center = {0.0, 0.0, -40000.0};
    storm.radius = 5000.0f;
    storm.base = 1200.0f;
    storm.top = 12000.0f;
    storm.anvil = 12000.0f;
    storm.strength = 1.0f;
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
    const auto at = [&](const std::vector<u8>& image, u32 x, u32 y, int c) {
        return static_cast<int>(image[(usize{y} * k_w + x) * 4 + static_cast<usize>(c)]);
    };
    const std::vector<u8> day = draw();
    GIANT_CHECK(renderer->last_stats().clouds);
    frame.sky.storm_count = 0;
    const std::vector<u8> clear = draw();
    GIANT_CHECK(day.size() == usize{k_w} * k_h * 4 && clear.size() == day.size());
    if (day.size() == usize{k_w} * k_h * 4 && clear.size() == day.size()) {
        // The middle of the view (the tower): grey where the clear sky is blue.
        const u32 mx = k_w / 2, my = k_h / 2;
        std::printf("storm: middle %d/%d/%d against clear %d/%d/%d; edge %d/%d/%d against %d/%d/%d\n", at(day, mx, my, 0),
                    at(day, mx, my, 1), at(day, mx, my, 2), at(clear, mx, my, 0), at(clear, mx, my, 1),
                    at(clear, mx, my, 2), at(day, 2, 2, 0), at(day, 2, 2, 1), at(day, 2, 2, 2), at(clear, 2, 2, 0),
                    at(clear, 2, 2, 1), at(clear, 2, 2, 2));
        GIANT_CHECK(at(clear, mx, my, 2) - at(clear, mx, my, 0) > 25);       // clear: blue
        GIANT_CHECK(at(day, mx, my, 2) - at(day, mx, my, 0) < 25);           // the storm: grey
        GIANT_CHECK(std::abs(at(day, 2, 2, 2) - at(clear, 2, 2, 2)) <= 3);   // the sky beside it untouched
    }
    // Night: moonlight and a dark sky; a flash lights the storm from inside.
    frame.sky.storm_count = 1;
    frame.lighting.sun_light = {0.05f, 0.055f, 0.065f};
    frame.lighting.sky_light = {0.003f, 0.006f, 0.012f};
    frame.lighting.ground_light = {0.002f, 0.002f, 0.002f};
    frame.sky.sun_top = {0.0f, 0.0f, 0.0f};
    frame.lighting.exposure = 12.0f;
    storm.flash = 0.0f;
    const std::vector<u8> dark = draw();
    storm.flash = 1.0f;
    storm.flash_at = {0.0f, 6000.0f, 3000.0f}; // a third up, on the side toward the camera
    const std::vector<u8> lit = draw();
    if (dark.size() == usize{k_w} * k_h * 4 && lit.size() == dark.size()) {
        const u32 mx = k_w / 2, my = k_h / 2;
        std::printf("storm at night: middle %d without lightning, %d with\n", at(dark, mx, my, 1), at(lit, mx, my, 1));
        GIANT_CHECK(at(lit, mx, my, 1) > at(dark, mx, my, 1) + 8);
    }
}

// Thin, torn cloud stepped a few hundred metres at a time: some texels' steps miss a wisp
// whole. Left clear among their neighbours (the filter kept every clear texel as marched)
// they were a grid of dots over the cloud, lighter by night and darker under a flash
// (pictures of 12-19); and each texel's cloud lay as far off as its own dithered steps met it.
GIANT_TEST("render: d3d12 thin cloud stepped coarsely has no grid of dots (clear texels among cloudy ones are smoothed with them)") {
    rhi::DeviceDesc desc;
    desc.backend = rhi::Backend::d3d12;
    desc.software_adapter = true;
    desc.debug_layer = true;
    auto device = rhi::create_device(desc);
    if (device == nullptr) return; // not on Windows
    auto renderer = Renderer::create(*device);
    GIANT_CHECK(renderer != nullptr);
    if (renderer == nullptr) return;
    constexpr u32 k_w = 192, k_h = 128;
    rhi::TextureDesc target_desc;
    target_desc.width = k_w;
    target_desc.height = k_h;
    target_desc.format = rhi::Format::rgba8_srgb;
    target_desc.usage = rhi::TextureUsage::render_target;
    const rhi::TextureHandle target = device->create_texture(target_desc);
    FrameInput frame = measured_frame();
    frame.settings.auto_exposure = false;
    frame.settings.bloom = false;
    frame.settings.physical_sky = false;
    frame.settings.gi = false;
    frame.settings.voxel_world = false;
    frame.settings.shadows = false;
    frame.settings.antialiasing = false;
    frame.settings.cloud_steps = 8; // (long steps: wisps are missed)
    frame.view.position = {0.0, 2.0, 0.0};
    frame.view.orientation = quat_from_axis_angle({1.0f, 0.0f, 0.0f}, degrees_to_radians(25.0f));
    frame.view.vertical_fov_degrees = 50.0f;
    frame.lighting.sun_direction = normalize_or_zero(Vec3{0.3f, 0.6f, 0.5f});
    frame.lighting.sun_light = {2.6f, 2.5f, 2.3f};
    frame.lighting.sky_light = {0.15f, 0.25f, 0.45f};
    frame.lighting.ground_light = {0.08f, 0.07f, 0.06f};
    frame.lighting.background = {0.05f, 0.1f, 0.3f}; // a dark blue sky: white cloud stands well off it
    frame.sky.on = true;
    frame.sky.sun_top = {3.0f, 3.0f, 3.0f};
    frame.sky.cloud_cover = 0.3f;
    frame.sky.cloud_density = 0.5f;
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
    const std::vector<u8> image = draw();
    GIANT_CHECK(renderer->last_stats().clouds);
    frame.settings.clouds = false;
    const std::vector<u8> bare = draw();
    GIANT_CHECK(image.size() == usize{k_w} * k_h * 4 && bare.size() == image.size());
    if (image.size() == usize{k_w} * k_h * 4 && bare.size() == image.size()) {
        const auto grey = [&](u32 x, u32 y) {
            const usize i = (usize{y} * k_w + x) * 4;
            return (image[i] + image[i + 1] + image[i + 2]) / 3;
        };
        // A dot: a pixel that stands off four pixels three to each side of it (past its own
        // cloud texel's 2x2 pixels) that agree with one another.
        int dots = 0, cloudy = 0, low = 255, high = 0;
        for (u32 y = 3; y + 3 < k_h; ++y) {
            for (u32 x = 3; x + 3 < k_w; ++x) {
                const int g = grey(x, y);
                const int n[4] = {grey(x - 3, y), grey(x + 3, y), grey(x, y - 3), grey(x, y + 3)};
                const int least = std::min({n[0], n[1], n[2], n[3]}), most = std::max({n[0], n[1], n[2], n[3]});
                low = std::min(low, g);
                high = std::max(high, g);
                if (most - least <= 5 && (g > most + 8 || g < least - 8)) ++dots;
                const usize at = (usize{y} * k_w + x) * 4;
                if (std::abs(g - (bare[at] + bare[at + 1] + bare[at + 2]) / 3) > 10) ++cloudy;
            }
        }
        std::printf("thin cloud: %d dots of %u pixels, %d cloudy, grey %d to %d\n", dots, (k_w - 6) * (k_h - 6), cloudy, low, high);
        // There is cloud in it, and sky (against the same view with the clouds off).
        GIANT_CHECK(high > low + 30);
        GIANT_CHECK(cloudy * 20 > static_cast<int>((k_w - 6) * (k_h - 6)) && cloudy * 10 < static_cast<int>((k_w - 6) * (k_h - 6)) * 9);
        GIANT_CHECK(dots * 400 < static_cast<int>((k_w - 6) * (k_h - 6))); // under a quarter of a hundredth
    }
    GIANT_CHECK(!device->device_lost());
    GIANT_CHECK(device->validation_errors() == 0);
}

GIANT_TEST("render: d3d12 a storm seen from in its rain through haze and fog is there and even, not a grain of dark and pale blocks (the air and the fog are taken at each sample of its march)") {
    rhi::DeviceDesc desc;
    desc.backend = rhi::Backend::d3d12;
    desc.software_adapter = true;
    desc.debug_layer = true;
    auto device = rhi::create_device(desc);
    if (device == nullptr) return; // not on Windows
    auto renderer = Renderer::create(*device);
    GIANT_CHECK(renderer != nullptr);
    if (renderer == nullptr) return;
    constexpr u32 k_w = 192, k_h = 128;
    rhi::TextureDesc target_desc;
    target_desc.width = k_w;
    target_desc.height = k_h;
    target_desc.format = rhi::Format::rgba8_srgb;
    target_desc.usage = rhi::TextureUsage::render_target;
    const rhi::TextureHandle target = device->create_texture(target_desc);
    FrameInput frame = measured_frame();
    frame.settings.auto_exposure = false;
    frame.settings.bloom = false;
    frame.settings.physical_sky = true; // (the air between the camera and the clouds)
    frame.settings.gi = false;
    frame.settings.voxel_world = false;
    frame.settings.shadows = false;
    frame.settings.antialiasing = false;
    // Half way out from a storm's middle, under its tower and in its rain, looking up at its base.
    frame.view.position = {0.0, 60.0, 0.0};
    frame.view.orientation = quat_from_axis_angle({1.0f, 0.0f, 0.0f}, degrees_to_radians(25.0f));
    frame.view.vertical_fov_degrees = 50.0f;
    frame.lighting.sun_direction = normalize_or_zero(Vec3{0.3f, 0.7f, 0.5f});
    frame.lighting.sun_light = {2.6f, 2.5f, 2.3f};
    frame.lighting.sky_light = {0.15f, 0.25f, 0.45f};
    frame.lighting.ground_light = {0.08f, 0.07f, 0.06f};
    frame.sky.on = true;
    frame.sky.sun_top = {3.0f, 3.0f, 3.0f};
    frame.sky.haze = 3.0f; // (hazy: a few kilometres of sunlit air are as bright as the sky)
    // (Rain's haze, as the weather lays it: sight about 1.7 km, half as thick every 200 m up.)
    frame.sky.fog_density = 0.0018f;
    frame.sky.fog_falloff = 0.693f / 200.0f;
    frame.sky.cloud_cover = 0.0f; // no layer: the storm alone
    frame.sky.storm_count = 1;
    StormCloud& storm = frame.sky.storms[0];
    storm.center = {0.0, 0.0, -3000.0};
    storm.radius = 6000.0f;
    storm.base = 1500.0f;
    storm.top = 11000.0f;
    storm.anvil = 15000.0f;
    storm.strength = 1.0f;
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
    const std::vector<u8> image = draw();
    GIANT_CHECK(renderer->last_stats().clouds);
    frame.sky.storm_count = 0;
    const std::vector<u8> bare = draw();
    GIANT_CHECK(image.size() == usize{k_w} * k_h * 4 && bare.size() == image.size());
    if (image.size() == usize{k_w} * k_h * 4 && bare.size() == image.size()) {
        const auto grey = [&](const std::vector<u8>& from, u32 x, u32 y) {
            const usize i = (usize{y} * k_w + x) * 4;
            return (from[i] + from[i + 1] + from[i + 2]) / 3;
        };
        // The upper half: the storm's base. A pixel is out of line where it stands off the
        // middle two of four pixels eight to each side of it (past a cloud texel's 3x3
        // smoothing, 6 pixels) that agree among themselves.
        int odd = 0, pixels = 0, seen = 0;
        for (u32 y = 8; y < k_h / 2; ++y) {
            for (u32 x = 8; x + 8 < k_w; ++x) {
                const int g = grey(image, x, y);
                int n[4] = {grey(image, x - 8, y), grey(image, x + 8, y), grey(image, x, y - 8), grey(image, x, y + 8)};
                std::sort(n, n + 4);
                ++pixels;
                if (n[2] - n[1] <= 6 && (g > n[2] + 12 || g < n[1] - 12)) ++odd;
                if (std::abs(g - grey(bare, x, y)) > 8) ++seen;
            }
        }
        std::printf("storm overhead: %d of %d pixels out of line, %d not the sky's grey\n", odd, pixels, seen);
        GIANT_CHECK(odd * 50 < pixels);   // under a fiftieth
        GIANT_CHECK(seen * 2 > pixels);   // its base, not the bare sky's grey behind the haze
    }
    // Under its middle the base is darker than out by its side (the middle of a storm takes
    // less of the sky's light: the dark base a storm is known by). Clear air, looking up.
    {
        frame.sky.fog_density = 0.0f;
        frame.sky.haze = 1.0f;
        frame.sky.storm_count = 1;
        frame.view.orientation = quat_from_axis_angle({1.0f, 0.0f, 0.0f}, degrees_to_radians(85.0f));
        const auto mean = [&](double z) {
            frame.sky.storms[0].center = {0.0, 0.0, z};
            const std::vector<u8> up = draw();
            long sum = 0;
            for (usize i = 0; i + 3 < up.size(); i += 4) sum += up[i] + up[i + 1] + up[i + 2];
            return static_cast<double>(sum) / static_cast<double>(std::max<usize>(up.size() / 4 * 3, 1));
        };
        const double middle = mean(0.0);
        const double side = mean(-4400.0);
        std::printf("storm base from under it: %.1f under its middle, %.1f by its side\n", middle, side);
        GIANT_CHECK(middle < side * 0.92);
    }
    GIANT_CHECK(!device->device_lost());
    GIANT_CHECK(device->validation_errors() == 0);
}

GIANT_TEST("render: d3d12 a cloud deck seen from over it through the air does not take on the colour of the land under it") {
    rhi::DeviceDesc desc;
    desc.backend = rhi::Backend::d3d12;
    desc.software_adapter = true;
    desc.debug_layer = true;
    auto device = rhi::create_device(desc);
    if (device == nullptr) return; // not on Windows
    auto renderer = Renderer::create(*device);
    GIANT_CHECK(renderer != nullptr);
    if (renderer == nullptr) return;
    constexpr u32 k_w = 96, k_h = 64;
    rhi::TextureDesc target_desc;
    target_desc.width = k_w;
    target_desc.height = k_h;
    target_desc.format = rhi::Format::rgba8_srgb;
    target_desc.usage = rhi::TextureUsage::render_target;
    const rhi::TextureHandle target = device->create_texture(target_desc);
    FrameInput frame = measured_frame();
    frame.settings.auto_exposure = false;
    frame.settings.bloom = false;
    frame.settings.physical_sky = true;
    frame.settings.gi = false;
    frame.settings.voxel_world = false;
    frame.settings.shadows = false;
    frame.settings.antialiasing = false;
    // From 6 km up, looking 40 degrees down on a shut deck 3 km under the camera.
    frame.view.position = {0.0, 6000.0, 0.0};
    frame.view.orientation = quat_from_axis_angle({1.0f, 0.0f, 0.0f}, degrees_to_radians(-40.0f));
    frame.view.vertical_fov_degrees = 40.0f;
    frame.lighting.sun_direction = normalize_or_zero(Vec3{0.3f, 0.7f, 0.5f});
    frame.lighting.sun_light = {2.6f, 2.5f, 2.3f};
    frame.lighting.sky_light = {0.15f, 0.25f, 0.45f};
    frame.lighting.ground_light = {0.08f, 0.07f, 0.06f};
    frame.sky.on = true;
    frame.sky.sun_top = {3.0f, 3.0f, 3.0f};
    frame.sky.haze = 3.0f;
    frame.sky.cloud_cover = 1.0f;
    frame.sky.cloud_density = 1.0f;
    const auto draw = [&](Vec3 ground) {
        frame.sky.ground_color = ground;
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
    // The same deck over green land and over red: the air before it is the air's light alone
    // (taken from the sky's table along the ray it was the land's too, under the horizon).
    const std::vector<u8> green = draw({0.05f, 0.6f, 0.05f});
    GIANT_CHECK(renderer->last_stats().clouds);
    const std::vector<u8> red = draw({0.6f, 0.05f, 0.05f});
    GIANT_CHECK(green.size() == usize{k_w} * k_h * 4 && red.size() == green.size());
    if (green.size() == usize{k_w} * k_h * 4 && red.size() == green.size()) {
        long off = 0;
        for (usize i = 0; i + 3 < green.size(); i += 4) {
            off += std::abs(green[i] - red[i]) + std::abs(green[i + 1] - red[i + 1]);
        }
        const double mean = static_cast<double>(off) / (2.0 * k_w * k_h);
        std::printf("deck from over it: red and green %.2f apart a pixel over red land against green\n", mean);
        GIANT_CHECK(mean < 8.0);
    }
    GIANT_CHECK(!device->device_lost());
    GIANT_CHECK(device->validation_errors() == 0);
    device->destroy(target);
}

GIANT_TEST("render: d3d12 a lightning bolt is a bright jagged line from the cloud to the ground, hidden behind a wall, off with its setting") {
    rhi::DeviceDesc desc;
    desc.backend = rhi::Backend::d3d12;
    desc.software_adapter = true;
    desc.debug_layer = true;
    auto device = rhi::create_device(desc);
    if (device == nullptr) return; // not on Windows
    auto renderer = Renderer::create(*device);
    GIANT_CHECK(renderer != nullptr);
    if (renderer == nullptr) return;
    constexpr u32 k_w = 128, k_h = 96;
    rhi::TextureDesc target_desc;
    target_desc.width = k_w;
    target_desc.height = k_h;
    target_desc.format = rhi::Format::rgba8_srgb;
    target_desc.usage = rhi::TextureUsage::render_target;
    const rhi::TextureHandle target = device->create_texture(target_desc);
    FrameInput frame = measured_frame();
    frame.settings.auto_exposure = false;
    frame.settings.bloom = false;
    frame.settings.physical_sky = false;
    frame.settings.gi = false;
    frame.settings.voxel_world = false;
    frame.settings.shadows = false;
    frame.settings.antialiasing = false;
    // Dusk, looking north (-z) a little up: the bolt 3 km off, from 1300 m up to the ground
    // (the view spans 530 m under the eye's level to 1730 m over it there).
    frame.view.position = {0.0, 2.0, 0.0};
    frame.view.orientation = quat_from_axis_angle({1.0f, 0.0f, 0.0f}, degrees_to_radians(10.0f));
    frame.view.vertical_fov_degrees = 40.0f;
    frame.lighting.sun_direction = normalize_or_zero(Vec3{0.3f, 0.1f, 0.5f});
    frame.lighting.sun_light = {0.2f, 0.2f, 0.2f};
    frame.lighting.sky_light = {0.02f, 0.03f, 0.05f};
    frame.lighting.ground_light = {0.01f, 0.01f, 0.01f};
    frame.lighting.background = {0.02f, 0.03f, 0.05f};
    frame.sky.on = true;
    frame.sky.sun_top = {0.2f, 0.2f, 0.2f};
    frame.sky.cloud_cover = 0.0f;
    frame.sky.bolt_top = {0.0, 1300.0, -3000.0};
    frame.sky.bolt_foot = {100.0, 0.0, -3000.0};
    frame.sky.bolt_seed = 12345u;
    std::vector<Instance> instances;
    std::vector<Material> materials(1);
    materials[0].base_color = {0.2f, 0.2f, 0.2f};
    const auto draw = [&] {
        frame.instances = instances;
        frame.materials = materials;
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
    const usize size = usize{k_w} * k_h * 4;
    const auto dark = draw();
    frame.sky.bolt_light = 1.0f;
    const auto lit = draw();
    GIANT_CHECK(renderer->last_stats().lightning);
    frame.settings.lightning = false;
    const auto off = draw();
    frame.settings.lightning = true;
    // A wall 3 m before the eye, across all the view.
    instances.resize(1);
    instances[0].mesh = renderer->builtin(BuiltinMesh::cube);
    instances[0].position = {0.0, 2.0, -3.0};
    instances[0].scale = {40.0f, 40.0f, 0.2f};
    instances[0].always_mesh = true;
    const auto walled = draw();
    frame.sky.bolt_light = 0.0f;
    const auto wall = draw();
    // The land's flash: the wall lit by it for the frame (and no more than the exposure's cap lets).
    frame.lighting.flash = 0.15f;
    const auto flashed = draw();
    frame.lighting.flash = 1e9f;
    const auto capped = draw();
    frame.lighting.flash = 0.0f;
    if (wall.size() == size && flashed.size() == size && capped.size() == size) {
        const usize mid = (usize{k_h / 2} * k_w + k_w / 2) * 4;
        std::printf("flash on the wall: %d without, %d with, %d at the cap\n", wall[mid + 1], flashed[mid + 1], capped[mid + 1]);
        GIANT_CHECK(flashed[mid + 1] > wall[mid + 1] + 2);
        GIANT_CHECK(capped[mid + 1] > flashed[mid + 1] && capped[mid + 1] < 100); // (0.35 x half x albedo 0.2: far from white)
    }
    GIANT_CHECK(dark.size() == size && lit.size() == size && off.size() == size && walled.size() == size && wall.size() == size);
    if (dark.size() == size && lit.size() == size && off.size() == size && walled.size() == size && wall.size() == size) {
        const auto sum = [](const std::vector<u8>& p, u32 x, u32 y) {
            const usize i = (static_cast<usize>(y) * k_w + x) * 4;
            return p[i] + p[i + 1] + p[i + 2];
        };
        // Pixels far brighter than without it: a thin line, on most rows between the cloud and
        // the ground (rows 17 to 69: 1300 m up is row 16, the ground row 71), its columns
        // wandering (jagged), none at the picture's sides.
        int bright = 0, rows = 0, sides = 0, changed_off = 0, through_wall = 0;
        u32 leftmost = k_w, rightmost = 0;
        for (u32 y = 0; y < k_h; ++y) {
            bool row = false;
            for (u32 x = 0; x < k_w; ++x) {
                const bool on = sum(lit, x, y) > sum(dark, x, y) + 150;
                bright += on ? 1 : 0;
                row = row || on;
                if (on) {
                    leftmost = std::min(leftmost, x);
                    rightmost = std::max(rightmost, x);
                }
                sides += on && (x < 16 || x >= k_w - 16) ? 1 : 0;
                changed_off += std::abs(sum(off, x, y) - sum(dark, x, y)) > 6 ? 1 : 0;
                through_wall += std::abs(sum(walled, x, y) - sum(wall, x, y)) > 6 ? 1 : 0;
            }
            rows += row && y >= 17 && y <= 69 ? 1 : 0;
        }
        std::printf("bolt: %d bright pixels on %d rows, columns %u to %u, %d at the sides; off %d changed; through a wall %d\n",
                    bright, rows, leftmost, rightmost, sides, changed_off, through_wall);
        GIANT_CHECK(rows >= 42);                          // top to bottom, few gaps
        GIANT_CHECK(bright >= rows && bright < 1500);     // a line with a halo, not a wash
        GIANT_CHECK(rightmost >= leftmost + 12);          // not straight (the line is some 4 wide, its foot 4 aside)
        GIANT_CHECK(sides == 0);
        GIANT_CHECK(changed_off == 0);                    // the setting: as if none
        GIANT_CHECK(through_wall == 0);                   // hidden by what stands before it
    }
    GIANT_CHECK(!device->device_lost());
    GIANT_CHECK(device->validation_errors() == 0);
    device->destroy(target);
}

GIANT_TEST("render: an assembly takes only plain live meshes and sane placements, and goes with its meshes") {
    NullScene s;
    if (s.renderer == nullptr) return;
    const MeshId far = s.renderer->add_mesh(geometry::build_clusters(geometry::make_cube()));
    const MeshId part = s.renderer->add_mesh(geometry::build_clusters(geometry::make_sphere(16, 8)));
    std::vector<AssemblyPart> parts(3);
    for (usize i = 0; i < parts.size(); ++i) {
        parts[i].mesh = part;
        parts[i].position = {float(i), 0.0f, 0.0f};
    }
    GIANT_CHECK(s.renderer->set_assembly(far, parts, 0.05f));
    GIANT_CHECK(s.renderer->is_assembly(far));
    // Refused: no error, a dead or built-in part, a part that isn't finite, a dead far mesh.
    GIANT_CHECK(!s.renderer->set_assembly(far, parts, 0.0f));
    std::vector<AssemblyPart> bad = parts;
    bad[1].mesh = MeshId{9999};
    GIANT_CHECK(!s.renderer->set_assembly(far, bad, 0.05f));
    bad = parts;
    bad[1].mesh = s.renderer->builtin(BuiltinMesh::sphere);
    GIANT_CHECK(!s.renderer->set_assembly(far, bad, 0.05f));
    bad = parts;
    bad[2].position.x = std::numeric_limits<float>::infinity();
    GIANT_CHECK(!s.renderer->set_assembly(far, bad, 0.05f));
    GIANT_CHECK(!s.renderer->set_assembly(MeshId{9999}, parts, 0.05f));
    // A refusal leaves the earlier assembly in place; frames draw (the null device runs no shaders).
    GIANT_CHECK(s.renderer->is_assembly(far));
    std::vector<Instance> instances(1);
    instances[0].mesh = far;
    instances[0].position = {0.0, 0.0, -10.0};
    FrameInput frame = measured_frame();
    frame.instances = instances;
    const auto plants = [&] {
        s.settle(frame);
        return s.draw(frame).assembly_plants;
    };
    GIANT_CHECK(plants() == 1); // 10 m off: its 5 cm shows (~5 pixels at 1080)
    instances[0].position = {0.0, 0.0, -5000.0};
    GIANT_CHECK(plants() == 0); // past the reach
    instances[0].position = {0.0, 0.0, -10.0};
    frame.settings.assembly_reach = 0.0f;
    GIANT_CHECK(plants() == 0); // reach 0: always the far mesh
    frame.settings.assembly_reach = 400.0f;
    frame.settings.assemblies = false;
    GIANT_CHECK(plants() == 0);
    frame.settings.assemblies = true;
    GIANT_CHECK(plants() == 1);
    // Removing a part removes the assembly; the far mesh stays a plain mesh.
    s.renderer->remove_mesh(part);
    GIANT_CHECK(!s.renderer->is_assembly(far));
    s.draw(frame);
    s.renderer->remove_assembly(far); // nothing left: no-op
}

GIANT_TEST("render: d3d12 a near assembly draws its parts, a far one or one switched off its far mesh") {
    rhi::DeviceDesc desc;
    desc.backend = rhi::Backend::d3d12;
    desc.software_adapter = true;
    desc.debug_layer = true;
    auto device = rhi::create_device(desc);
    if (device == nullptr) return; // not on Windows
    auto renderer = Renderer::create(*device);
    GIANT_CHECK(renderer != nullptr);
    if (renderer == nullptr) return;
    rhi::TextureDesc target_desc;
    target_desc.width = 64;
    target_desc.height = 64;
    target_desc.format = rhi::Format::rgba8_srgb;
    target_desc.usage = rhi::TextureUsage::render_target;
    const rhi::TextureHandle target = device->create_texture(target_desc);
    const MeshId far = renderer->add_mesh(geometry::build_clusters(geometry::make_cube()));
    const MeshId part = renderer->add_mesh(geometry::build_clusters(geometry::make_sphere(16, 8)));
    std::vector<AssemblyPart> parts(40);
    for (usize i = 0; i < parts.size(); ++i) {
        parts[i].mesh = part;
        parts[i].position = {float(i % 8) * 0.2f - 0.8f, float(i / 8) * 0.2f - 0.4f, 0.0f};
        parts[i].scale = {0.1f, 0.1f, 0.1f};
    }
    GIANT_CHECK(renderer->set_assembly(far, parts, 0.05f));
    FrameInput frame = measured_frame();
    frame.settings.shadows = false;
    frame.settings.gi = false;
    frame.settings.voxel_far_field = false;
    std::vector<Instance> instances(1);
    instances[0].mesh = far;
    std::vector<Material> materials(1);
    frame.materials = materials;
    const auto parts_drawn = [&](double distance) {
        instances[0].position = {0.0, 0.0, -distance};
        frame.instances = instances;
        for (int i = 0; i < 8; ++i) {
            rhi::CommandList* cmd = device->begin_frame(nullptr);
            GIANT_CHECK(cmd != nullptr);
            if (cmd == nullptr) break;
            renderer->render(*cmd, target, frame);
            device->end_frame();
        }
        device->wait_idle();
        return renderer->last_stats();
    };
    // (At 2 m the far mesh's 5 cm shows ~2.4 pixels on 64; at 50 m a tenth of one.)
    const RenderStats near = parts_drawn(2.0);
    GIANT_CHECK(near.assembly_plants == 1 && near.assembly_parts == 40 && near.assembly_wanted == 40);
    GIANT_CHECK(near.instances > 1); // the parts drawn (and culled) as instances
    GIANT_CHECK(parts_drawn(50.0).assembly_parts == 0); // its error too small to see: the far mesh
    frame.settings.assemblies = false;
    GIANT_CHECK(parts_drawn(2.0).assembly_parts == 0);
    device->destroy(target);
}

GIANT_TEST("render: the shore map is read when it is whole and the settings want it (null device)") {
    NullScene s;
    GIANT_CHECK(s.renderer != nullptr);
    if (s.renderer == nullptr) return;
    std::vector<Instance> instances(1);
    instances[0].mesh = s.renderer->builtin(BuiltinMesh::plane);
    instances[0].scale = {16.0f, 1.0f, 16.0f};
    std::vector<Material> materials(1);
    FrameInput frame = measured_frame();
    frame.view.position = {0.0, 1.5, 0.0};
    frame.view.orientation = quat_from_axis_angle({1.0f, 0.0f, 0.0f}, -k_pi * 0.5f);
    frame.instances = instances;
    frame.materials = materials;
    GIANT_CHECK(!s.draw(frame).water_shore); // none given
    std::vector<float> levels(static_cast<usize>(k_water_shore_cells) * k_water_shore_cells, 0.5f);
    frame.water_shore.levels = levels;
    frame.water_shore.origin_x = -128.0;
    frame.water_shore.origin_z = -128.0;
    frame.water_shore.version = 1;
    GIANT_CHECK(s.draw(frame).water_shore);
    // A new map is taken a few frames after the last at the soonest (the one in use until then).
    frame.water_shore.version = 2;
    for (int i = 0; i < 6; ++i) GIANT_CHECK(s.draw(frame).water_shore);
    // Off by its setting, by the water's, by version 0, by the wrong count of levels (never read past).
    frame.settings.wet_shores = false;
    GIANT_CHECK(!s.draw(frame).water_shore);
    frame.settings.wet_shores = true;
    frame.settings.water = false;
    GIANT_CHECK(!s.draw(frame).water_shore);
    frame.settings.water = true;
    frame.water_shore.version = 0;
    GIANT_CHECK(!s.draw(frame).water_shore);
    frame.water_shore.version = 3;
    frame.water_shore.levels = std::span<const float>(levels.data(), levels.size() - 1);
    GIANT_CHECK(!s.draw(frame).water_shore);
    frame.water_shore.levels = levels;
    frame.water_shore.cell = std::numeric_limits<float>::quiet_NaN();
    frame.water_shore.origin_x = std::numeric_limits<double>::infinity();
    for (int i = 0; i < 6; ++i) s.draw(frame);
    GIANT_CHECK(!s.device->device_lost());
}

GIANT_TEST("render: d3d12 the ground under the water's level and just over it is wet by the shore map, dry higher up and with wet_shores off") {
    rhi::DeviceDesc desc;
    desc.backend = rhi::Backend::d3d12;
    desc.software_adapter = true;
    desc.debug_layer = true;
    auto device = rhi::create_device(desc);
    if (device == nullptr) {
        return; // not on Windows
    }
    auto renderer = Renderer::create(*device, RendererDesc{});
    GIANT_CHECK(renderer != nullptr);
    if (renderer == nullptr) {
        return;
    }
    constexpr u32 k_w = 64, k_h = 48;
    rhi::TextureDesc target_desc;
    target_desc.width = k_w;
    target_desc.height = k_h;
    target_desc.format = rhi::Format::rgba8_srgb;
    target_desc.usage = rhi::TextureUsage::render_target;
    const rhi::TextureHandle target = device->create_texture(target_desc);
    // Rough grey ground far from the world's middle, the camera 1.5 m up looking straight down.
    const DVec3 origin{12'000.0, 40.0, -9'000.0};
    std::vector<Instance> instances(1);
    instances[0].mesh = renderer->builtin(BuiltinMesh::plane);
    instances[0].position = origin;
    instances[0].scale = {16.0f, 1.0f, 16.0f};
    std::vector<Material> materials(1);
    materials[0].base_color = {0.35f, 0.35f, 0.35f};
    materials[0].roughness = 0.9f;
    FrameInput frame = measured_frame();
    frame.settings.auto_exposure = false;
    frame.settings.bloom = false;
    frame.view.position = origin + DVec3{0.0, 1.5, 0.0};
    frame.view.orientation = quat_from_axis_angle({1.0f, 0.0f, 0.0f}, -k_pi * 0.5f);
    frame.view.vertical_fov_degrees = 50.0f;
    frame.instances = instances;
    frame.materials = materials;
    frame.lighting.sun_direction = normalize_or_zero(Vec3{0.3f, 0.9f, 0.2f});
    frame.lighting.sun_light = {2.5f, 2.5f, 2.5f};
    frame.lighting.sky_light = {0.4f, 0.4f, 0.45f};
    frame.lighting.ground_light = {0.2f, 0.2f, 0.2f};
    frame.settings.physical_sky = false;
    frame.settings.antialiasing = false;
    frame.settings.gi = false;
    frame.settings.shadows = false;
    frame.settings.ambient_occlusion = false;
    // The map round the camera: every cell's water `over` metres over the ground (under it: negative).
    std::vector<float> levels(static_cast<usize>(k_water_shore_cells) * k_water_shore_cells);
    frame.water_shore.origin_x = origin.x - 128.0;
    frame.water_shore.origin_z = origin.z - 128.0;
    frame.water_shore.base = 0.0;
    u64 version = 0;
    // (A level's two lowest bits: how many cells off its water is. `ring` 0: under it.)
    const auto cell = [&](float over, u32 ring) {
        return std::bit_cast<float>((std::bit_cast<u32>(static_cast<float>(origin.y) + over) & ~u32{3}) | ring);
    };
    // `split` 1: water only over the cells west of the camera (x less); 2: only north of it (z less).
    const auto draw = [&](float over, bool none = false, u32 ring = 0, int split = 0) {
        for (u32 z = 0; z < k_water_shore_cells; ++z) {
            for (u32 x = 0; x < k_water_shore_cells; ++x) {
                const bool dry = none || (split == 1 && x >= k_water_shore_cells / 2) || (split == 2 && z >= k_water_shore_cells / 2);
                levels[static_cast<usize>(z) * k_water_shore_cells + x] = dry ? k_water_shore_none * 10.0f : cell(over, ring);
            }
        }
        frame.water_shore.levels = levels;
        frame.water_shore.version = ++version;
        for (int i = 0; i < 8; ++i) {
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
    const auto under = draw(0.5f);    // the ground half a metre under the water
    const auto lapped = draw(-0.03f); // 3 cm over it: wholly wet still, the film on it thinning
    const auto damp = draw(-0.2f);    // 20 cm over it: damp
    const auto high = draw(-1.0f);    // a metre over it: dry
    const auto nothing = draw(0.0f, true); // no water near
    const auto far_damp = draw(-0.2f, false, 3);  // 20 cm over water three cells off: the band has thinned to nothing there
    const auto far_under = draw(0.5f, false, 3);  // under the level three cells from the water: not its bed
    const auto west = draw(0.5f, false, 0, 1);
    const auto north = draw(0.5f, false, 0, 2);
    frame.settings.wet_shores = false;
    const auto off = draw(0.5f);
    // Ground with grass on it: green over the water, silt under it; sand stays sand.
    frame.settings.wet_shores = true;
    materials[0].terrain = true;
    std::vector<TerrainLayer> layers(1);
    layers[0].base_color = {0.10f, 0.30f, 0.06f};
    frame.terrain_layers = layers;
    const auto lawn = draw(-1.0f), bed = draw(0.5f);
    layers[0].base_color = {0.45f, 0.36f, 0.22f};
    const auto sand = draw(-1.0f), sand_bed = draw(0.5f);
    // (The same green ground under the level three cells from the water, a hollow behind a dam: still a lawn. And
    // under a sea's swash or swell but over its still level: no bed either.)
    layers[0].base_color = {0.10f, 0.30f, 0.06f};
    const auto hollow = draw(0.5f, false, 3);
    frame.water_shore.sea_level = origin.y - 0.2;
    frame.water_shore.swash = 0.7f;
    const auto beach = draw(0.5f);
    frame.water_shore.swash = -0.7f;
    const auto swell = draw(0.5f);
    frame.water_shore.sea_level = 0.0;
    frame.water_shore.swash = 0.0f;
    frame.terrain_layers = {};
    materials[0].terrain = false;
    const usize size = usize{k_w} * k_h * 4;
    bool whole = true;
    for (const auto* p : {&under, &lapped, &damp, &high, &nothing, &off, &far_damp, &far_under, &west, &north, &lawn, &bed, &sand, &sand_bed, &hollow, &beach, &swell}) whole = whole && p->size() == size;
    GIANT_CHECK(whole);
    if (whole) {
        const auto px = [](const std::vector<u8>& p) {
            int sum = 0;
            for (const u32 x : {k_w / 2 - 6, k_w / 2, k_w / 2 + 6}) {
                const usize i = (static_cast<usize>(k_h / 2 + 5) * k_w + x) * 4;
                sum += p[i] + p[i + 1] + p[i + 2];
            }
            return sum / 9;
        };
        std::printf("shore ground: under %d, lapped %d, damp %d, high %d, none %d, off %d\n", px(under), px(lapped), px(damp),
                    px(high), px(nothing), px(off));
        GIANT_CHECK(px(under) < px(high) - 8);  // wet ground is darker
        // (As dark by its pores as the bed; half filmed there, so some of the light's shine on it too.)
        GIANT_CHECK(px(lapped) >= px(under) - 1 && px(lapped) <= px(under) + 12 && px(lapped) < px(damp) - 8);
        GIANT_CHECK(px(damp) > px(under) + 2 && px(damp) < px(high) - 2); // between
        GIANT_CHECK(std::abs(px(nothing) - px(high)) <= 1 && std::abs(px(off) - px(high)) <= 1);
        GIANT_CHECK(std::abs(px(far_damp) - px(high)) <= 1 && std::abs(px(far_under) - px(high)) <= 1);
        // (How much greener than red the middle is.)
        const auto greener = [](const std::vector<u8>& p) {
            const usize i = (static_cast<usize>(k_h / 2 + 5) * k_w + k_w / 2) * 4;
            return static_cast<int>(p[i + 1]) - static_cast<int>(p[i]);
        };
        std::printf("shore grass: greener by %d over the water, %d under it; sand %d and %d\n", greener(lawn), greener(bed), greener(sand), greener(sand_bed));
        GIANT_CHECK(greener(lawn) > 25 && greener(bed) < 5);
        // (Silt has less yellow in it than this sand: red over blue, as shares of the red.)
        const auto yellow = [](const std::vector<u8>& p) {
            const usize i = (static_cast<usize>(k_h / 2 + 5) * k_w + k_w / 2) * 4;
            return 1.0 - static_cast<double>(p[i + 2]) / std::max<double>(p[i], 1.0);
        };
        std::printf("shore grass: greener by %d in a hollow, %d under a swash, %d under a swell; sand yellow %.2f and %.2f\n", greener(hollow), greener(beach), greener(swell), yellow(sand), yellow(sand_bed));
        GIANT_CHECK(greener(hollow) > 25 && greener(beach) > 15 && greener(swell) > 15);
        GIANT_CHECK(std::abs(yellow(sand) - yellow(sand_bed)) < 0.06);
        // The map lies the right way round: water west of the camera wets the screen's left (the camera looks
        // straight down, its up to the north: -z), water north of it the screen's top; the other side dry.
        const auto at = [](const std::vector<u8>& p, u32 x, u32 y) {
            const usize i = (static_cast<usize>(y) * k_w + x) * 4;
            return (p[i] + p[i + 1] + p[i + 2]) / 3;
        };
        std::printf("shore sides: west %d | %d, north %d / %d\n", at(west, 6, k_h / 2), at(west, k_w - 7, k_h / 2), at(north, k_w / 2, 5),
                    at(north, k_w / 2, k_h - 6));
        GIANT_CHECK(at(west, 6, k_h / 2) < at(west, k_w - 7, k_h / 2) - 8 && std::abs(at(west, k_w - 7, k_h / 2) - px(high)) <= 2);
        GIANT_CHECK(at(north, k_w / 2, 5) < at(north, k_w / 2, k_h - 6) - 8 && std::abs(at(north, k_w / 2, k_h - 6) - px(high)) <= 2);
    }
    GIANT_CHECK(!device->device_lost());
    GIANT_CHECK(device->validation_errors() == 0);
    device->destroy(target);
}

GIANT_TEST("render: d3d12 a weather zone is where it stands: its snow, fog and clouds seen from outside, none past it, and the whole weather from within") {
    WarpScene w;
    if (!w.make()) {
        return; // not on Windows
    }
    std::vector<Instance> instances(1);
    instances[0].mesh = w.renderer->builtin(BuiltinMesh::plane);
    instances[0].scale = {4000.0f, 1.0f, 4000.0f};
    instances[0].always_mesh = true;
    std::vector<Material> materials(1);
    materials[0].base_color = {0.1f, 0.1f, 0.1f};
    materials[0].roughness = 0.9f;
    FrameInput frame = measured_frame();
    frame.instances = instances;
    frame.materials = materials;
    frame.lighting.sun_direction = {0.3f, 0.9f, 0.2f};
    frame.settings.auto_exposure = false;
    frame.settings.gi = false;
    frame.settings.voxel_world = false;
    frame.settings.shadows = false;
    frame.settings.antialiasing = false;
    frame.settings.bloom = false;
    frame.sky.on = true;
    const auto look = [&](const DVec3& from, float yaw, float pitch) {
        frame.view.position = from;
        frame.view.orientation = quat_from_axis_angle({0.0f, 1.0f, 0.0f}, degrees_to_radians(yaw)) *
                                 quat_from_axis_angle({1.0f, 0.0f, 0.0f}, degrees_to_radians(pitch));
        return w.draw(frame, 3);
    };
    constexpr usize k_size = usize{WarpScene::k_w} * WarpScene::k_h * 4;
    // How far two pictures are apart (green), and how many pixels by more than 6 levels, in columns from..to.
    struct Apart {
        int most = 0;
        int many = 0;
    };
    const auto apart = [&](const std::vector<u8>& a, const std::vector<u8>& b, u32 from = 0, u32 to = WarpScene::k_w) {
        Apart out;
        GIANT_CHECK(a.size() == k_size && b.size() == k_size);
        if (a.size() != k_size || b.size() != k_size) return out;
        for (u32 y = 0; y < WarpScene::k_h; ++y) {
            for (u32 x = from; x < to; ++x) {
                const int d = std::abs(WarpScene::px(a, x, y)[1] - WarpScene::px(b, x, y)[1]);
                out.most = std::max(out.most, d);
                out.many += d > 6 ? 1 : 0;
            }
        }
        return out;
    };
    // Snow over the east half, seen from above: white there, bare ground west of it.
    frame.sky.zone_count = 1;
    frame.sky.zones[0] = {1000.0, 0.0, 1000.0f, 5.0f, 1.0f, {}};
    frame.sky.zones[0].here.snow_cover = 1.0f;
    const std::vector<u8> down = look({0.0, 60.0, 0.0}, 0.0f, -90.0f);
    const int west = WarpScene::px(down, 8, 24)[1], east = WarpScene::px(down, 56, 24)[1];
    std::printf("weather zone: ground %d outside, %d under its snow\n", west, east);
    GIANT_CHECK(east > west + 60);
    // A bank of fog 600 m off to the north: hides what is that way, nothing to its sides nor behind the eye.
    frame.sky.zones[0] = {0.0, -600.0, 100.0f, 50.0f, 1.0f, {}};
    const DVec3 eye{0.0, 2.0, 0.0};
    const std::vector<u8> plain_north = look(eye, 0.0f, 0.0f), plain_south = look(eye, 180.0f, 0.0f);
    frame.sky.zones[0].here.fog_density = 0.05f;
    frame.sky.zones[0].here.fog_falloff = 0.01f;
    const std::vector<u8> bank = look(eye, 0.0f, 0.0f), away = look(eye, 180.0f, 0.0f);
    const Apart middle = apart(bank, plain_north, 26, 38), sides = apart(bank, plain_north, 0, 14), behind = apart(away, plain_south);
    std::printf("weather zone: fog bank changes %d pixels of the middle, %d of the side, %d behind (most %d, %d, %d)\n", middle.many, sides.many,
                behind.many, middle.most, sides.most, behind.most);
    GIANT_CHECK(middle.many > 20 && sides.many == 0 && behind.many == 0);
    // A great thin bank laid over that one: its own fog there, not none at all, nor the dense one's.
    frame.sky.zone_count = 2;
    frame.sky.zones[1] = {0.0, -600.0, 5000.0f, 50.0f, 1.0f, {}};
    frame.sky.zones[1].here.fog_density = 0.002f;
    frame.sky.zones[1].here.fog_falloff = 0.01f;
    const std::vector<u8> both = look(eye, 0.0f, 0.0f);
    frame.sky.zones[0] = frame.sky.zones[1];
    frame.sky.zone_count = 1;
    const std::vector<u8> thin = look(eye, 0.0f, 0.0f);
    const Apart over = apart(both, thin), some = apart(thin, plain_north);
    std::printf("weather zone: a thin bank over a dense one, %d pixels off the thin one alone; it changes %d\n", over.many, some.many);
    GIANT_CHECK(over.many == 0 && some.many > 100);
    // Zones in it (a part of the way strong, over each other and over its rim's inside) of the very same
    // fog change nothing of it: every piece of the ray is some zone's, once.
    frame.sky.zone_count = 4;
    for (u32 i = 1; i < 4; ++i) {
        frame.sky.zones[i] = frame.sky.zones[0];
        frame.sky.zones[i].x = 150.0 * i - 300.0;
        frame.sky.zones[i].z = -250.0 * i;
        frame.sky.zones[i].radius = 300.0f + 100.0f * static_cast<float>(i);
        frame.sky.zones[i].edge = 200.0f;
        frame.sky.zones[i].strength = 0.3f * static_cast<float>(i);
    }
    const Apart within = apart(look(eye, 0.0f, 0.0f), thin);
    std::printf("weather zones: three of the same fog in a bank, %d pixels off it alone (most %d)\n", within.many, within.most);
    GIANT_CHECK(within.many == 0);
    // Snow falling 6 km to the north, and none of it fog: curtains from the clouds' base to the ground
    // that way, nothing over the base, nothing the other way. Without the cloud pass it is fog again.
    frame.sky.zone_count = 1;
    frame.sky.zones[0] = {0.0, -6000.0, 800.0f, 250.0f, 1.0f, {}, 1.0f};
    const std::vector<u8> none_north = look(eye, 0.0f, 5.0f), none_up = look(eye, 0.0f, 50.0f), none_south = look(eye, 180.0f, 5.0f);
    SkyPlace& snowing = frame.sky.zones[0].here;
    snowing.fog_density = 0.01f;
    snowing.fog_falloff = 0.001f;
    snowing.falling_snow = 0.01f;
    const Apart falls = apart(look(eye, 0.0f, 5.0f), none_north), over_it = apart(look(eye, 0.0f, 50.0f), none_up),
                past_it = apart(look(eye, 180.0f, 5.0f), none_south);
    std::printf("weather zone: snow falling far off changes %d pixels that way (most %d), %d over the clouds' base, %d the other way\n", falls.many,
                falls.most, over_it.many, past_it.many);
    GIANT_CHECK(falls.many > 60 && over_it.many == 0 && past_it.many == 0);
    frame.settings.clouds = false;
    const std::vector<u8> as_fog = look(eye, 0.0f, 5.0f);
    snowing = {};
    const Apart fog_alone = apart(as_fog, look(eye, 0.0f, 5.0f));
    std::printf("weather zone: with clouds off its snow is fog, %d pixels\n", fog_alone.many);
    GIANT_CHECK(fog_alone.many > 60);
    frame.settings.clouds = true;
    // Cloud over a place to the north alone, looking up that way; blue the other way.
    frame.sky.zones[0] = {0.0, -4000.0, 2000.0f, 200.0f, 1.0f, {}};
    const std::vector<u8> clear_north = look(eye, 0.0f, 25.0f), clear_south = look(eye, 180.0f, 25.0f);
    frame.sky.zones[0].here.cloud_cover = 1.0f;
    frame.sky.zones[0].here.cloud_density = 0.7f;
    const Apart cloud = apart(look(eye, 0.0f, 25.0f), clear_north), blue = apart(look(eye, 180.0f, 25.0f), clear_south);
    std::printf("weather zone: its clouds change %d pixels that way (most %d), %d the other (most %d)\n", cloud.many, cloud.most, blue.many, blue.most);
    GIANT_CHECK(cloud.many > 100 && blue.many == 0);
    // Fog over a wide soft edge comes on evenly: never less of it farther in (rings on the ground at
    // the edge's rims, where a pixel's own distance hid the next rim from its fog; upright lines in
    // the sky, where a ray only just missed one).
    const auto falls_back = [&](const std::vector<u8>& foggy, const std::vector<u8>& without, bool across) {
        int most = 0, fell = 0;
        const u32 count = across ? WarpScene::k_w : WarpScene::k_h;
        for (u32 i = 0; i < count; ++i) {
            const u32 x = across ? i : WarpScene::k_w / 2, y = across ? WarpScene::k_h / 2 : WarpScene::k_h - 1 - i;
            int changed = 0;
            for (usize c = 0; c < 3; ++c) changed += std::abs(WarpScene::px(foggy, x, y)[c] - WarpScene::px(without, x, y)[c]);
            most = std::max(most, changed);
            fell = std::max(fell, most - changed);
        }
        std::printf("weather zone: fog over a soft edge, %d levels at most, %d back down on the way in\n", most, fell);
        GIANT_CHECK(most > 12 && fell * 12 < most); // (fog of the sky's own light: 37 and 12 levels at a half and a quarter of it)
    };
    frame.view.vertical_fov_degrees = 8.0f;
    frame.sky.zones[0] = {0.0, -2000.0, 1000.0f, 600.0f, 1.0f, {}};
    const DVec3 high{0.0, 300.0, 0.0};
    const std::vector<u8> bare_ground = look(high, 0.0f, -13.0f);
    frame.sky.zones[0].here.fog_density = 0.004f;
    frame.sky.zones[0].here.fog_falloff = 1e-5f;
    falls_back(look(high, 0.0f, -13.0f), bare_ground, false); // (1000 to 1900 m off, from the picture's foot up)
    frame.sky.zones[0] = {0.0, -5000.0, 3000.0f, 900.0f, 1.0f, {}};
    const std::vector<u8> bare_sky = look(eye, 30.0f, 20.0f);
    frame.sky.zones[0].here.fog_density = 0.002f;
    frame.sky.zones[0].here.fog_falloff = 1e-5f;
    falls_back(look(eye, 30.0f, 20.0f), bare_sky, true); // (past its side, from without at the left to well in at the right)
    frame.view.vertical_fov_degrees = 60.0f;
    // Deep in a zone wider than can be seen: the same picture as that weather everywhere.
    SkyPlace all;
    all.cloud_cover = 0.95f;
    all.cloud_density = 0.7f;
    all.fog_density = 0.002f;
    all.fog_falloff = 0.004f;
    all.wetness = 0.6f;
    all.snow_cover = 0.4f;
    frame.sky.cloud_cover = all.cloud_cover;
    frame.sky.cloud_density = all.cloud_density;
    frame.sky.fog_density = all.fog_density;
    frame.sky.fog_falloff = all.fog_falloff;
    frame.sky.wetness = all.wetness;
    frame.sky.snow_cover = all.snow_cover;
    frame.sky.zone_count = 0;
    const std::vector<u8> everywhere = look(eye, 30.0f, 5.0f);
    frame.sky.zone_count = 1;
    frame.sky.zones[0] = {0.0, 0.0, 200000.0f, 1000.0f, 1.0f, all};
    frame.sky.outside.snow_cover = all.snow_cover; // (the land past the scene's ground is outside every zone)
    const Apart same = apart(look(eye, 30.0f, 5.0f), everywhere);
    std::printf("weather zone: within one, %d pixels apart from its weather everywhere (most %d)\n", same.many, same.most);
    GIANT_CHECK(same.many == 0);
    // And from high over a fog that lies low: its table's marks run on under the ground, where it is
    // thicker without end, and none of that may come up into the picture (rings on the ground).
    frame.sky.zone_count = 0;
    frame.sky.cloud_cover = 0.0f;
    frame.sky.fog_density = 0.018f;
    frame.sky.fog_falloff = 1.0f / 60.0f;
    const std::vector<u8> low_everywhere = look({0.0, 800.0, 0.0}, 0.0f, -45.0f);
    frame.sky.zone_count = 1;
    frame.sky.zones[0].here.cloud_cover = 0.0f;
    frame.sky.zones[0].here.fog_density = 0.018f;
    frame.sky.zones[0].here.fog_falloff = 1.0f / 60.0f;
    const Apart from_high = apart(look({0.0, 800.0, 0.0}, 0.0f, -45.0f), low_everywhere);
    std::printf("weather zone: low fog from high over it, %d pixels apart from the same everywhere (most %d)\n", from_high.many, from_high.most);
    GIANT_CHECK(from_high.many == 0);
    GIANT_CHECK(w.device->validation_errors() == 0);
}

GIANT_TEST("render: the voxel brick pool by the GPU's memory unless set") {
    constexpr u64 gib = u64{1} << 30;
    GIANT_CHECK(voxel_bricks_for(0) == 32768);       // (unknown: the least)
    GIANT_CHECK(voxel_bricks_for(8 * gib) == 32768); // an 8 GB card
    GIANT_CHECK(voxel_bricks_for(12 * gib) == 49152); // an RTX 3060's 12 GB
    GIANT_CHECK(voxel_bricks_for(32 * gib) == 65536);
}

GIANT_TEST("render: the year turns what is green, each tree its own colour, and leaves bark, flowers and summer as they are") {
    const Vec3 leaf{0.10f, 0.17f, 0.04f}, bark{0.12f, 0.09f, 0.06f}, flower{0.5f, 0.1f, 0.1f}, snow{0.8f, 0.82f, 0.85f}, black{};
    for (const Vec3& c : {leaf, bark, flower, snow, black}) {
        for (const float tone : {0.0f, 0.3f, 0.7f, 1.0f}) GIANT_CHECK(season_color(c, 0.0f, 0.0f, tone, season_when(tone), false) == c);
        GIANT_CHECK(season_color(c, 0.0f, 0.0f, 0.0f, 0.0f, true) == c);
    }
    for (const Vec3& c : {bark, flower, snow, black}) {
        for (const bool grass : {false, true}) {
            const Vec3 d = season_color(c, 1.0f, 1.0f, 0.5f, 0.5f, grass) - c;
            GIANT_CHECK(std::fabs(d.x) + std::fabs(d.y) + std::fabs(d.z) < 1e-5f);
        }
    }
    const auto light = [](const Vec3& v) { return dot(v, Vec3{0.2126f, 0.7152f, 0.0722f}); };
    float redness_least = 100.0f, redness_most = 0.0f;
    for (int i = 0; i <= 255; ++i) {
        const float tone = static_cast<float>(i) / 255.0f;
        const Vec3 autumn = season_color(leaf, 1.0f, 0.0f, tone, season_when(tone), false);
        GIANT_CHECK(autumn.x > autumn.y && autumn.y > autumn.z && light(autumn) > light(leaf) && light(autumn) < 1.7f * light(leaf));
        redness_least = std::min(redness_least, autumn.x / autumn.y);
        redness_most = std::max(redness_most, autumn.x / autumn.y);
        const Vec3 winter = season_color(leaf, 1.0f, 1.0f, tone, season_when(tone), false);
        GIANT_CHECK(winter.x > winter.y && light(winter) < light(autumn));
        // Day by day, no jump.
        Vec3 before = leaf;
        for (int k = 1; k <= 200; ++k) {
            const float t = static_cast<float>(k) / 100.0f;
            const Vec3 now = season_color(leaf, std::min(t, 1.0f), std::max(t - 1.0f, 0.0f), tone, season_when(tone), false);
            GIANT_CHECK(length(now - before) < 0.02f);
            before = now;
        }
    }
    GIANT_CHECK(redness_least < 1.8f && redness_most > 4.0f); // (yellow ones and red ones)
    const Vec3 straw = season_color(leaf, 1.0f, 1.0f, 0.0f, 0.0f, true);
    GIANT_CHECK(straw.x > straw.y && straw.y > 2.0f * straw.z && light(straw) > light(leaf));
    // Over a wood from afar tone and start drift smoothly, and so does the colour, at every stage of the turn
    // (the start taken from the tone there ran in hard stripes).
    float most = 0.0f, stripes = 0.0f;
    for (const float turned : {0.2f, 0.5f, 0.8f, 1.0f}) {
        for (int i = 0; i < 400; ++i) {
            const float a = 0.1f + 0.002f * static_cast<float>(i), b = 0.5f + 0.5f * std::sin(0.02f * static_cast<float>(i));
            const float a2 = a + 0.002f, b2 = 0.5f + 0.5f * std::sin(0.02f * static_cast<float>(i + 1));
            most = std::max(most, length(season_color(leaf, turned, 0.0f, a2, b2, false) - season_color(leaf, turned, 0.0f, a, b, false)));
            stripes = std::max(stripes, length(season_color(leaf, turned, 0.0f, a2, season_when(a2), false) - season_color(leaf, turned, 0.0f, a, season_when(a), false)));
        }
    }
    GIANT_CHECK(most < 0.01f && stripes > 0.05f);
    // Nothing gives back more light than it gets, however bright a green it was.
    for (const Vec3& c : {Vec3{0.2f, 0.6f, 0.1f}, Vec3{0.5f, 1.0f, 0.3f}}) {
        for (const float withered : {0.0f, 1.0f}) {
            for (const float tone : {0.0f, 0.4f, 1.0f}) {
                for (const bool grass : {false, true}) {
                    const Vec3 v = season_color(c, 1.0f, withered, tone, 0.0f, grass);
                    GIANT_CHECK(std::max(v.x, std::max(v.y, v.z)) <= 1.0f);
                }
            }
        }
    }
}

GIANT_TEST("render: d3d12 local exposure: a sunlit floor comes down, a shaded wall up, the wall the same by the floor as high up") {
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
    // The camera 1.5 m up, 6 m from a white wall whose foot meets the floor about row 92; the floor
    // white too and in the sun from straight above, the wall edge on to it, lit by a dim sky alone.
    std::vector<Instance> instances(2);
    instances[0].mesh = renderer->builtin(BuiltinMesh::plane);
    instances[0].position = DVec3{500.0, 0.0, 0.0};
    instances[0].scale = {20.0f, 1.0f, 20.0f};
    instances[1].mesh = renderer->builtin(BuiltinMesh::cube);
    instances[1].position = DVec3{500.0, 5.0, -3.0}; // its front face at z -2
    instances[1].scale = {20.0f, 10.0f, 2.0f};
    std::vector<Material> materials(1);
    materials[0].base_color = {0.7f, 0.7f, 0.7f};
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
    frame.settings.tone_mapper = ToneMapper::linear;
    frame.view.position = DVec3{500.0, 1.5, 4.0};
    frame.instances = instances;
    frame.materials = materials;
    frame.lighting.exposure = 1.0f;
    frame.lighting.background = {0.0f, 0.0f, 0.0f};
    frame.lighting.sun_direction = {0.0f, 1.0f, 0.0f};
    frame.lighting.sun_light = {2.0f, 2.0f, 2.0f};
    frame.lighting.sky_light = {0.1f, 0.1f, 0.1f};
    frame.lighting.ground_light = {0.0f, 0.0f, 0.0f};
    const auto draw = [&](bool local) {
        frame.settings.local_exposure = local;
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
        GIANT_CHECK(renderer->last_stats().local_exposure == local);
        device->wait_idle();
        return device->read_texture(target);
    };
    // A pixel's light again (the linear tone mapper's sRGB undone), the middle column.
    const auto light = [](const std::vector<u8>& image, u32 y) {
        const usize i = (static_cast<usize>(y) * k_w + k_w / 2) * 4 + 1;
        if (i >= image.size()) return -1.0;
        const double v = image[i] / 255.0;
        return v <= 0.04045 ? v / 12.92 : std::pow((v + 0.055) / 1.055, 2.4);
    };
    const std::vector<u8> off = draw(false);
    const std::vector<u8> on = draw(true);
    std::printf("    wall high up %.4f -> %.4f; wall by the floor %.4f -> %.4f; sunlit floor %.4f -> %.4f\n", light(off, 40),
                light(on, 40), light(off, 86), light(on, 86), light(off, 115), light(on, 115));
    GIANT_CHECK(light(off, 40) > 0.0 && light(off, 86) > 0.0 && light(off, 115) > 0.0 && light(off, 115) < 0.99);
    // The bright floor comes down and the dim wall up.
    GIANT_CHECK(light(on, 115) < light(off, 115) * 0.9);
    GIANT_CHECK(light(on, 40) > light(off, 40) * 1.1);
    // No halo: the wall by the bright floor is lifted as much as high up (within a tenth), not darkened by it.
    const double high = light(on, 40) / light(off, 40);
    const double low = light(on, 86) / light(off, 86);
    GIANT_CHECK(std::abs(low / high - 1.0) < 0.1);
}
