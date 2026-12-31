// The voxel world on its own (src/voxel_scene.h), on the null device: LOD
// cuts, which bricks get built, rebuilt and dropped, budgets and the pool.
#include "giant/core/free_later.h"
#include "giant/geometry/clusters.h"
#include "giant/geometry/mesh.h"
#include "giant/render/renderer.h"
#include "giant/rhi/rhi.h"
#include "giant_test.h"
#include "gpu_layout.h"
#include "voxel_scene.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <memory>
#include <thread>
#include <vector>

using namespace giant;
using namespace giant::render;

namespace {

float area_of(const geometry::ClusterMesh& m, const std::vector<u32>& clusters) {
    double total = 0.0;
    for (const u32 ci : clusters) {
        const geometry::Cluster& c = m.clusters[ci];
        for (u32 t = 0; t < c.triangle_count; ++t) {
            const u32* i = &m.indices[c.first_index + t * 3];
            const Vec3 a = m.vertices[i[0]].position;
            total += 0.5 * length(cross(m.vertices[i[1]].position - a, m.vertices[i[2]].position - a));
        }
    }
    return static_cast<float>(total);
}

u32 triangles_of(const geometry::ClusterMesh& m, const std::vector<u32>& clusters) {
    u32 n = 0;
    for (const u32 ci : clusters) n += m.clusters[ci].triangle_count;
    return n;
}

struct Bench {
    std::unique_ptr<rhi::Device> device;
    geometry::ClusterMesh cube = geometry::build_clusters(geometry::make_cube());
    std::shared_ptr<const geometry::ClusterMesh> held; // mesh 1, when set
    u32 lookups[3] = {}; // of mesh 0, 1, any other
    MeshId cubes_below = 0; // meshes 2 up to this are the cube too
    std::unique_ptr<VoxelScene> voxels; // after cube: its workers' builds may still read it
    std::vector<Instance> instances;
    std::vector<Material> materials;
    u64 version = 1;
    DVec3 camera{0.0, 1.0, 0.0};

    explicit Bench(u32 capacity = 1024, u32 more_workers = VoxelScene::k_auto, float voxel_size = 0.25f) {
        rhi::DeviceDesc desc;
        desc.backend = rhi::Backend::null;
        device = rhi::create_device(desc);
        voxel::ClipmapDesc clip;
        clip.levels = 2;
        clip.voxel_size = voxel_size; // (0.25: bricks of 2 m and 4 m)
        clip.bricks_per_axis = 8;
        voxels = std::make_unique<VoxelScene>(*device, clip, capacity, more_workers);
    }
    std::vector<CellRange> cells; // empty: none handed over
    void step(float budget_ms = 1000.0f) {
        rhi::CommandList* cmd = device->begin_frame(nullptr);
        voxels->update(*cmd, camera, instances, cells, materials, version,
                       [this](MeshId id) {
                           ++lookups[id < 2 ? id : 2];
                           return id == 0 || (id >= 2 && id < cubes_below)
                                      ? std::shared_ptr<const geometry::ClusterMesh>(std::shared_ptr<void>(), &cube)
                                  : id == 1 ? held
                                            : nullptr;
                       },
                       budget_ms);
        device->end_frame();
        if (budget_ms < 4.0f) {
            // Bricks are built on workers: a frame's worth of time for them (a frame of a tight
            // budget is otherwise microseconds, and a test counting frames would race them).
            std::this_thread::sleep_for(std::chrono::microseconds(200));
        }
    }
    // A voxel of the brick holding world point `p` at `level`, read back
    // from the GPU copy: occupied, and its packed value.
    bool voxel_at(const DVec3& p, u32& packed, u32 level = 0) {
        const voxel::Clipmap& clip = voxels->clipmap();
        const voxel::BrickCoord b = clip.brick_at(level, p);
        const u32 index = voxels->brick_index(level, b);
        if (index == gpu::k_no_brick) return false;
        device->wait_idle();
        const std::vector<u8> pool = device->read_buffer(voxels->pool());
        const std::vector<u8> table = device->read_buffer(voxels->table());
        u32 slot_value = 0;
        std::memcpy(&slot_value, table.data() + (u64{level} * clip.slots_per_level() + clip.slot(level, b)) * 4, 4);
        if (slot_value != index) return false; // the GPU table agrees
        voxel::Brick brick;
        std::memcpy(&brick, pool.data() + u64{index} * sizeof(voxel::Brick), sizeof(brick));
        const DVec3 lo = clip.brick_min(level, b);
        const double vs = clip.voxel_size(level);
        const u32 x = static_cast<u32>((p.x - lo.x) / vs);
        const u32 y = static_cast<u32>((p.y - lo.y) / vs);
        const u32 z = static_cast<u32>((p.z - lo.z) / vs);
        const u32 i = voxel::voxel_index(x, y, z);
        packed = brick.voxels[i];
        stand_in = brick.stands_in(i);
        return brick.occupied(i);
    }
    bool stand_in = false; // the last voxel_at's stand-in bit
};

} // namespace

GIANT_TEST("voxel scene: LOD cuts cover the whole surface at every error") {
    const geometry::ClusterMesh sphere = geometry::build_clusters(geometry::make_sphere(128, 64));
    const VoxelScene::Cut whole = VoxelScene::cut(sphere, 0.0f);
    const std::vector<u32>& finest = whole.clusters;
    GIANT_CHECK(triangles_of(sphere, finest) == sphere.source_triangles);
    const float area = area_of(sphere, finest);
    // What a point stands for: its triangles, their area, and their facings summed (a closed
    // surface's: about none).
    GIANT_CHECK(whole.triangles == sphere.source_triangles && std::fabs(whole.area - area) < area * 1e-3f);
    GIANT_CHECK(length(whole.normals) < 0.01f * static_cast<float>(whole.triangles));
    u32 previous = triangles_of(sphere, finest);
    bool covers = true;
    bool fewer = true;
    for (float e = 1e-4f; e < 10.0f; e *= 2.0f) {
        const std::vector<u32> c = VoxelScene::cut(sphere, e).clusters;
        covers = covers && !c.empty() && std::fabs(area_of(sphere, c) - area) < area * 0.1f;
        const u32 t = triangles_of(sphere, c);
        fewer = fewer && t <= previous;
        previous = t;
    }
    GIANT_CHECK(covers);
    GIANT_CHECK(fewer);
    GIANT_CHECK(previous < sphere.source_triangles / 8); // coarse cuts really are coarse
}

GIANT_TEST("voxel scene: a cube becomes a shell of coloured voxels facing out") {
    Bench b;
    GIANT_CHECK(b.voxels->init());
    Instance cube;
    cube.mesh = 0;
    cube.position = {0.3, 1.1, 0.2}; // off the voxel grid
    cube.scale = {2.0f, 2.0f, 2.0f};
    b.instances = {cube};
    b.materials = {Material{{0.8f, 0.1f, 0.1f}}};
    b.step();
    const VoxelStats& s = b.voxels->stats();
    GIANT_CHECK(s.pending == 0 && s.bricks > 0 && s.built > 0 && !s.overflow);
    u32 packed = 0;
    // The +X face is at x = 1.3: occupied, facing +X, red.
    GIANT_CHECK(b.voxel_at({1.3, 1.0, 0.0}, packed));
    GIANT_CHECK(dot(voxel::unpack_normal(packed), {1, 0, 0}) > 0.9f);
    const Vec3 c = voxel::unpack_color(packed);
    GIANT_CHECK(c.x > 0.6f && c.y < 0.2f && c.z < 0.2f);
    GIANT_CHECK(b.voxel_at({0.3, 2.1, 0.2}, packed)); // the top, facing up
    GIANT_CHECK(dot(voxel::unpack_normal(packed), {0, 1, 0}) > 0.9f);
    // Inside and outside: empty.
    GIANT_CHECK(!b.voxel_at({0.3, 1.1, 0.2}, packed));
    GIANT_CHECK(!b.voxel_at({2.0, 1.0, 0.0}, packed));
    // Nothing changes: nothing is built again.
    b.step();
    GIANT_CHECK(b.voxels->stats().built == 0 && b.voxels->stats().uploaded == 0);
}

GIANT_TEST("voxel scene: moving, recolouring and removing rebuild what they touch") {
    Bench b;
    GIANT_CHECK(b.voxels->init());
    Instance cube;
    cube.mesh = 0;
    cube.position = {0.3, 1.1, 0.2};
    b.instances = {cube, cube};
    b.instances[1].position = {-3.0, 1.1, -3.0};
    b.step();
    const u32 bricks = b.voxels->stats().bricks;
    GIANT_CHECK(bricks > 0);
    u32 packed = 0;
    GIANT_CHECK(b.voxel_at({0.8, 1.0, 0.2}, packed)); // the first cube's +X face (unit cube)
    // Move the first: its old bricks empty, new ones fill; the second is untouched.
    b.instances[0].position = {3.3, 1.1, 0.2};
    b.step();
    GIANT_CHECK(b.voxels->stats().pending == 0);
    GIANT_CHECK(!b.voxel_at({0.8, 1.0, 0.2}, packed));
    GIANT_CHECK(b.voxel_at({3.8, 1.0, 0.2}, packed));
    GIANT_CHECK(b.voxel_at({-2.5, 1.0, -3.0}, packed));
    // A new material colour rebuilds what uses it.
    b.materials = {Material{{0.1f, 0.1f, 0.9f}}};
    b.step();
    GIANT_CHECK(b.voxel_at({3.8, 1.0, 0.2}, packed));
    GIANT_CHECK(voxel::unpack_color(packed).z > 0.6f);
    // Removing every instance empties the pool.
    b.instances.clear();
    b.step();
    GIANT_CHECK(b.voxels->stats().bricks == 0);
    GIANT_CHECK(!b.voxel_at({3.8, 1.0, 0.2}, packed));
}

GIANT_TEST("voxel scene: a texture's average colour and a cut-out's coverage reach the voxels") {
    Bench b;
    GIANT_CHECK(b.voxels->init());
    Instance cube;
    cube.mesh = 0;
    cube.position = {0.3, 1.1, 0.2};
    cube.scale = {2.0f, 2.0f, 2.0f};
    b.instances = {cube};
    // In a cell that never changes: the material rows are compared anyway.
    b.cells = {CellRange{.first = 0, .count = 1, .version = 7}};
    Material m{{1.0f, 1.0f, 1.0f}};
    b.materials = {m};
    b.step();
    u32 packed = 0;
    GIANT_CHECK(b.voxel_at({1.3, 1.0, 0.0}, packed));
    GIANT_CHECK(voxel::unpack_color(packed).z > 0.8f); // white
    // Its texture arrives: the voxels take its average (green here).
    m.base_color_texture = 3;
    m.base_color_average = {0.1f, 0.7f, 0.1f};
    b.materials = {m};
    b.step();
    GIANT_CHECK(b.voxels->stats().built > 0);
    GIANT_CHECK(b.voxel_at({1.3, 1.0, 0.0}, packed));
    Vec3 c = voxel::unpack_color(packed);
    GIANT_CHECK(c.y > 0.5f && c.x < 0.2f && c.z < 0.2f);
    // Coverage alone does nothing without a cutoff...
    m.coverage = 0.0f;
    b.materials = {m};
    b.step();
    GIANT_CHECK(b.voxels->stats().built == 0);
    GIANT_CHECK(b.voxel_at({1.3, 1.0, 0.0}, packed));
    // ...with one, a surface its texture cuts wholly away leaves no voxels,
    m.alpha_cutoff = 0.5f;
    b.materials = {m};
    b.step();
    GIANT_CHECK(b.voxels->stats().pending == 0);
    GIANT_CHECK(b.voxels->stats().bricks == 0);
    GIANT_CHECK(!b.voxel_at({1.3, 1.0, 0.0}, packed));
    // Partly covered: some voxels; barely covered, the dither leaves none,
    // and a brick thinned to nothing takes no room in the pool.
    m.coverage = 0.5f;
    b.materials = {m};
    b.step();
    GIANT_CHECK(b.voxels->stats().pending == 0 && b.voxels->stats().bricks > 0);
    m.coverage = 1.0e-7f;
    b.materials = {m};
    b.step();
    GIANT_CHECK(b.voxels->stats().pending == 0);
    GIANT_CHECK(b.voxels->stats().bricks == 0);
    // ...and without the texture (gone, or not there yet) it is solid.
    m.base_color_texture = k_no_texture;
    m.base_color_average = {1.0f, 1.0f, 1.0f};
    m.coverage = 1.0f;
    b.materials = {m};
    b.step();
    GIANT_CHECK(b.voxel_at({1.3, 1.0, 0.0}, packed));
    // A NaN coverage counts as solid too.
    m.base_color_texture = 3;
    m.coverage = std::nanf("");
    b.materials = {m};
    b.step();
    GIANT_CHECK(b.voxel_at({1.3, 1.0, 0.0}, packed));
    // Nothing changes: nothing is built again (NaN is no change).
    b.step();
    GIANT_CHECK(b.voxels->stats().built == 0);
    m.base_color_average = {std::nanf(""), 0.5f, 0.5f};
    b.materials = {m};
    b.step();
    b.step();
    GIANT_CHECK(b.voxels->stats().built == 0);
}

GIANT_TEST("voxel scene: a canopy material's voxels face out from the instance's middle") {
    Bench b;
    GIANT_CHECK(b.voxels->init());
    Instance cube;
    cube.mesh = 0;
    cube.position = {0.3, 1.1, 0.2};
    cube.scale = {2.0f, 2.0f, 2.0f};
    b.instances = {cube};
    b.cells = {CellRange{.first = 0, .count = 1, .version = 3}};
    Material m{{0.3f, 0.6f, 0.2f}};
    b.materials = {m};
    b.step();
    // Near the top of the +X face: as modelled it faces +X; as a crown,
    // out from the middle, so up as well.
    const DVec3 high{1.3, 1.95, 0.2};
    u32 packed = 0;
    GIANT_CHECK(b.voxel_at(high, packed));
    GIANT_CHECK(voxel::unpack_normal(packed).y < 0.1f);
    m.canopy = 1.0f;
    b.materials = {m};
    b.step(); // a changed row, in an unchanged cell
    GIANT_CHECK(b.voxels->stats().built > 0);
    GIANT_CHECK(b.voxel_at(high, packed));
    // Out from the cube's middle through each triangle's centroid (a leaf
    // card's is its place; the cube's two big triangles per face lean the
    // voxel towards their own): turned up, off the face's own +x.
    const Vec3 full = voxel::unpack_normal(packed);
    GIANT_CHECK(full.x > 0.7f && full.y > 0.2f);
    // Half bent: between its own facing (+x) and the full bend.
    m.canopy = 0.5f;
    b.materials = {m};
    b.step();
    GIANT_CHECK(b.voxel_at(high, packed));
    const Vec3 half = voxel::unpack_normal(packed);
    GIANT_CHECK(half.x > full.x && half.y > 0.05f && half.y < full.y);
    // Mirrored (its triangles wound the other way, its middle placed by
    // the negative scale too): the same.
    b.instances[0].scale = {-2.0f, 2.0f, 2.0f};
    b.step();
    GIANT_CHECK(b.voxel_at(high, packed));
    GIANT_CHECK(dot(voxel::unpack_normal(packed), half) > 0.97f);
    m.canopy = 1.0f;
    b.materials = {m};
    b.step();
    // Out of range is kept to 0 to 1 (as the renderer reads it): no rebuild.
    m.canopy = 4.0f;
    b.materials = {m};
    b.step();
    GIANT_CHECK(b.voxels->stats().built == 0);
    // Leaves made as triangles (two-sided as well): a voxel of them is darker and deeper in colour
    // than a leaf, as a crown that shades itself is (leaves_from_afar); a closed crown's was its own.
    GIANT_CHECK(b.voxel_at(high, packed));
    const Vec3 closed = voxel::unpack_color(packed);
    GIANT_CHECK(std::fabs(closed.y - 0.6f) < 0.05f);
    m.two_sided = true;
    b.materials = {m};
    b.step();
    GIANT_CHECK(b.voxels->stats().built > 0);
    GIANT_CHECK(b.voxel_at(high, packed));
    const Vec3 leaves = voxel::unpack_color(packed);
    const Vec3 wanted = leaves_from_afar({0.3f, 0.6f, 0.2f});
    GIANT_CHECK(std::fabs(leaves.x - wanted.x) < 0.03f && std::fabs(leaves.y - wanted.y) < 0.03f && std::fabs(leaves.z - wanted.z) < 0.03f);
    GIANT_CHECK(leaves.y < 0.7f * closed.y && leaves.y / leaves.x > closed.y / closed.x);
}

GIANT_TEST("voxel scene: building keeps to its budget and coarse levels go first") {
    Bench b;
    GIANT_CHECK(b.voxels->init());
    for (int i = 0; i < 6; ++i) {
        Instance cube;
        cube.mesh = 0;
        cube.position = {static_cast<double>(i) * 2.5 - 6.0, 1.1, 0.0};
        b.instances.push_back(cube);
    }
    // A zero budget still makes progress: one step of finding bricks, and
    // bricks handed to the workers and one built copied to the pool a frame
    // (one with something in it: those with nothing just free their slots,
    // and none is here), coarse level first; the fine level reads
    // "building" until its bricks are done (the coarse one stands in).
    const DVec3 face{-5.5, 1.0, 0.0};
    b.step(0.0f);
    GIANT_CHECK(b.voxels->stats().built <= 1);
    GIANT_CHECK(b.voxels->stats().pending > 1);
    GIANT_CHECK(b.voxels->probe(0, face) == VoxelProbe::building);
    const voxel::BrickCoord coarse = b.voxels->clipmap().brick_at(1, {-6.0, 1.1, 0.0});
    const voxel::BrickCoord fine = b.voxels->clipmap().brick_at(0, {-6.0, 1.1, 0.0});
    GIANT_CHECK(b.voxels->brick_index(0, fine) == gpu::k_no_brick);
    bool at_most_one = true;
    int frames = 0;
    while (b.voxels->stats().pending > 0 && frames < 2000) {
        b.step(0.0f);
        at_most_one = at_most_one && b.voxels->stats().built <= 1;
        ++frames;
    }
    GIANT_CHECK(at_most_one);
    GIANT_CHECK(b.voxels->stats().pending == 0);
    GIANT_CHECK(b.voxels->brick_index(0, fine) != gpu::k_no_brick);
    GIANT_CHECK(b.voxels->brick_index(1, coarse) != gpu::k_no_brick);
    GIANT_CHECK(b.voxels->probe(0, face) == VoxelProbe::solid);
    GIANT_CHECK(b.voxels->probe(0, {-6.0, 1.1, 0.0}) == VoxelProbe::empty); // inside the cube
    GIANT_CHECK(b.voxels->probe(0, {500.0, 1.0, 0.0}) == VoxelProbe::outside);
}

GIANT_TEST("voxel scene: a mesh removed while bricks are built from it is kept until they are done") {
    Bench b;
    GIANT_CHECK(b.voxels->init());
    b.held = std::make_shared<const geometry::ClusterMesh>(geometry::build_clusters(geometry::make_sphere(64, 32)));
    const std::weak_ptr<const geometry::ClusterMesh> watch = b.held;
    for (int i = 0; i < 8; ++i) {
        Instance in;
        in.mesh = 1;
        in.scale = {1.5f, 1.5f, 1.5f};
        in.position = {static_cast<double>(i) * 2.0 - 8.0, 1.0, 0.0};
        b.instances.push_back(in);
    }
    // Under way: bricks being built (on the workers) from the mesh when the renderer drops it.
    for (int frame = 0; frame < 4; ++frame) {
        b.step(0.0f);
    }
    GIANT_CHECK(b.voxels->stats().pending > 0);
    b.held.reset();
    b.voxels->forget_mesh(1);
    ++b.version;
    // The builds finish from their own hold on it (the address sanitizer would see it freed
    // under them), then let it go; with it gone, nothing is left in the voxels.
    for (int frame = 0; frame < 200 && b.voxels->stats().pending > 0; ++frame) {
        b.step();
    }
    GIANT_CHECK(b.voxels->stats().pending == 0);
    wait_for_freed(); // (the cache's hold goes on free_later's thread)
    GIANT_CHECK(watch.expired());
    GIANT_CHECK(b.voxels->probe(0, {-8.0, 1.0, 0.75}) != VoxelProbe::solid);
    GIANT_CHECK(b.voxels->stats().bricks == 0);
}

GIANT_TEST("voxel scene: a mesh that arrives after its instances fills them in, and only missing ones are looked up again") {
    Bench b;
    GIANT_CHECK(b.voxels->init());
    Instance in;
    in.mesh = 1; // not there yet
    in.position = {0.0, 1.1, 0.0};
    b.instances.push_back(in);
    b.instances.push_back(Instance{}); // the cube (mesh 0), at the origin
    b.instances.back().position = {-6.0, 1.1, 0.0};
    for (int frame = 0; frame < 100 && (frame == 0 || b.voxels->stats().pending > 0); ++frame) {
        b.step();
    }
    GIANT_CHECK(b.voxels->probe(0, {0.5, 1.1, 0.0}) != VoxelProbe::solid);
    GIANT_CHECK(b.voxels->probe(0, {-5.5, 1.0, 0.0}) == VoxelProbe::solid);
    // Many other meshes come meanwhile (the version changes every frame): only the missing one
    // is looked up again, and nothing is built.
    const u32 cube_lookups = b.lookups[0];
    const u32 missing_lookups = b.lookups[1];
    for (int frame = 0; frame < 10; ++frame) {
        ++b.version;
        b.step();
        GIANT_CHECK(b.voxels->stats().built == 0);
    }
    GIANT_CHECK(b.lookups[0] == cube_lookups);
    GIANT_CHECK(b.lookups[1] == missing_lookups + 10);
    // It arrives: its instance is built.
    b.held = std::make_shared<const geometry::ClusterMesh>(geometry::build_clusters(geometry::make_cube()));
    ++b.version;
    for (int frame = 0; frame < 100 && (frame == 0 || b.voxels->stats().pending > 0); ++frame) {
        b.step();
    }
    GIANT_CHECK(b.voxels->probe(0, {0.5, 1.0, 0.0}) == VoxelProbe::solid);
    GIANT_CHECK(b.voxels->probe(0, {-5.5, 1.0, 0.0}) == VoxelProbe::solid);
}

GIANT_TEST("voxel scene: something far smaller than a voxel on a brick's face is in one brick") {
    // A 0.1 m cube is a point at level 1 (0.5 m voxels, 4 m bricks), its middle a hair under
    // the face at y = 0: in the brick under it, though in that brick's frame (a float) it
    // rounds to the top face, just outside.
    Bench b;
    GIANT_CHECK(b.voxels->init());
    Instance in;
    in.mesh = 0;
    in.scale = {0.1f, 0.1f, 0.1f};
    in.position = {4.25, -1e-7, 1.25};
    b.instances.push_back(in);
    for (int frame = 0; frame < 200 && b.voxels->stats().pending > 0; ++frame) {
        b.step();
    }
    b.step();
    GIANT_CHECK(b.voxels->stats().pending == 0);
    GIANT_CHECK(b.voxels->probe(1, {4.25, -0.25, 1.25}) == VoxelProbe::solid);
    GIANT_CHECK(b.voxels->probe(1, {4.25, 0.25, 1.25}) != VoxelProbe::solid);
}

GIANT_TEST("voxel scene: a full pool says so, keeps what it has and fills as room frees up") {
    Bench b(3);
    GIANT_CHECK(b.voxels->init());
    Instance ground;
    ground.mesh = 0;
    ground.scale = {40.0f, 0.1f, 40.0f};
    b.instances = {ground};
    b.step();
    GIANT_CHECK(b.voxels->stats().overflow && b.voxels->stats().missing > 0);
    GIANT_CHECK(b.voxels->stats().bricks == 3 && b.voxels->stats().capacity == 3);
    b.step();
    GIANT_CHECK(b.voxels->stats().overflow); // lasts while bricks are missing
    // The ground goes and a small cube comes (one brick on each level):
    // room for it, nothing missing.
    Instance cube;
    cube.mesh = 0;
    cube.position = {1.0, 1.1, 1.0};
    b.instances = {cube};
    for (int i = 0; i < 100 && (b.voxels->stats().pending > 0 || b.voxels->stats().missing > 0); ++i) b.step();
    GIANT_CHECK(b.voxels->stats().pending == 0);
    GIANT_CHECK(!b.voxels->stats().overflow && b.voxels->stats().missing == 0);
    u32 packed = 0;
    GIANT_CHECK(b.voxel_at({1.5, 1.0, 1.0}, packed));
    GIANT_CHECK(b.voxels->stats().bricks == 2);
}

GIANT_TEST("voxel scene: instances moving every frame never stall the rest") {
    Bench b;
    GIANT_CHECK(b.voxels->init());
    Instance cube;
    cube.mesh = 0;
    cube.position = {0.3, 1.1, 0.2};
    b.instances = {cube, cube};
    b.instances[1].position = {-3.0, 1.1, -3.0};
    b.step();
    for (int i = 0; i < 60; ++i) {
        b.instances[0].position.x = 0.3 + 0.05 * i;
        b.step(0.2f);
    }
    for (int i = 0; i < 200 && b.voxels->stats().pending > 0; ++i) b.step();
    GIANT_CHECK(b.voxels->stats().pending == 0);
    u32 packed = 0;
    const double x = b.instances[0].position.x;
    GIANT_CHECK(b.voxel_at({x + 0.5, 1.0, 0.2}, packed));  // where it ended up
    GIANT_CHECK(!b.voxel_at({0.8, 1.0, 0.2}, packed));     // not where it started
    GIANT_CHECK(b.voxel_at({-2.5, 1.0, -3.0}, packed));    // the other one, untouched
}

GIANT_TEST("voxel scene: an instance that moves is never held, so moving it costs nothing") {
    Bench b;
    GIANT_CHECK(b.voxels->init());
    Instance cube;
    cube.mesh = 0;
    cube.position = {0.3, 1.1, 0.2};
    b.instances = {cube, cube};
    b.instances[1].position = {-3.0, 1.1, -3.0};
    b.instances[0].moves = true;
    b.step();
    u32 packed = 0;
    GIANT_CHECK(!b.voxel_at({0.8, 1.0, 0.2}, packed));  // not held
    GIANT_CHECK(b.voxel_at({-2.5, 1.0, -3.0}, packed)); // the still one is
    const u32 bricks = b.voxels->stats().bricks;
    for (int i = 0; i < 30; ++i) {
        b.instances[0].position.x = 0.3 + 0.05 * i;
        b.step(0.0f); // no budget: nothing would be built anyway
        GIANT_CHECK(b.voxels->stats().pending == 0);
    }
    GIANT_CHECK(b.voxels->stats().bricks == bricks);
    // Nor does growing it (live growth): the scene is not written at all.
    const u64 writes = b.voxels->writes();
    for (int i = 0; i < 30; ++i) {
        const float size = 1.0f + 1.4f * static_cast<float>(i + 1) / 30.0f;
        b.instances[0].scale = {size, size, size};
        b.step(0.0f);
        GIANT_CHECK(b.voxels->stats().pending == 0);
    }
    GIANT_CHECK(b.voxels->stats().bricks == bricks && b.voxels->writes() == writes);
    // Still again, it is held, at the size it has now.
    b.instances[0].moves = false;
    for (int i = 0; i < 20 && (i == 0 || b.voxels->stats().pending > 0); ++i) b.step();
    GIANT_CHECK(b.voxel_at({b.instances[0].position.x + 1.2, 1.0, 0.2}, packed)); // (its face, 2.4 times as far out)
}

GIANT_TEST("voxel scene: many changes at once rebuild everything, and it settles") {
    Bench b(4096);
    GIANT_CHECK(b.voxels->init());
    for (int i = 0; i < 400; ++i) {
        Instance cube;
        cube.mesh = 0;
        cube.scale = {0.2f, 0.2f, 0.2f};
        cube.position = {static_cast<double>(i % 20) * 0.7 - 7.0, 1.1, static_cast<double>(i / 20) * 0.7 - 7.0};
        b.instances.push_back(cube);
    }
    b.step();
    // Every one moves up, every frame for a while (a rebuild at a time).
    for (int f = 0; f < 10; ++f) {
        for (Instance& in : b.instances) in.position.y += 0.1;
        b.step(0.5f);
    }
    for (int i = 0; i < 500 && b.voxels->stats().pending > 0; ++i) b.step();
    GIANT_CHECK(b.voxels->stats().pending == 0);
    const double y = b.instances[0].position.y;
    GIANT_CHECK(b.voxels->probe(0, {-7.0, y + 0.1, -7.0}) == VoxelProbe::solid);
    GIANT_CHECK(b.voxels->probe(0, {-7.0, 1.2, -7.0}) == VoxelProbe::empty);
}

// A cleared scene leaves every brick it filled to empty: those are emptied
// as they are reached, with no build each, so even a tight budget drains
// them in a few frames (and the one brick still filled is rebuilt as usual).
GIANT_TEST("voxel scene: bricks left with nothing over them are emptied a lot at a time") {
    Bench b(4096);
    GIANT_CHECK(b.voxels->init());
    for (int i = 0; i < 400; ++i) {
        Instance cube;
        cube.mesh = 0;
        cube.scale = {0.2f, 0.2f, 0.2f};
        cube.position = {static_cast<double>(i % 20) * 0.7 - 7.0, 1.1, static_cast<double>(i / 20) * 0.7 - 7.0};
        b.instances.push_back(cube);
    }
    b.step();
    GIANT_CHECK(b.voxels->stats().pending == 0);
    const u32 filled = b.voxels->stats().bricks;
    GIANT_CHECK(filled > 50);
    b.instances.resize(1); // the one at (-7, 1.1, -7) stays
    u32 built = 0, most = 0;
    int frames = 0, worked = 0;
    for (; frames < 200 && (frames == 0 || b.voxels->stats().pending > 0); ++frames) {
        b.step(0.5f);
        built += b.voxels->stats().built;
        most = std::max(most, b.voxels->stats().built);
        worked += b.voxels->stats().built > 0 ? 1 : 0;
    }
    GIANT_CHECK(b.voxels->stats().pending == 0);
    // (By the frames that emptied any, not by all it took: a frame whose half millisecond went to another
    // program on a busy machine begins nothing, and there may be several of those. A slow build empties
    // fewer in its half millisecond, 35 of 83 at most under the sanitizers, in a handful of frames still.)
    std::printf("voxel scene: %u bricks emptied in %d frames, %d of them emptying, %u at most in one\n", built, frames, worked, most);
    GIANT_CHECK(worked <= 10);
    GIANT_CHECK(built + 2 >= filled); // each emptied counts as built
    GIANT_CHECK(b.voxels->stats().bricks > 0 && b.voxels->stats().bricks <= 4);
    GIANT_CHECK(b.voxels->probe(0, {-7.0, 1.2, -7.0}) == VoxelProbe::solid);
    GIANT_CHECK(b.voxels->probe(0, {-6.3, 1.2, -7.0}) == VoxelProbe::empty);
}

// Behind a loading screen (a budget of 4 ms or more) more workers build bricks: the same world,
// and none of them once the budget is play's again.
GIANT_TEST("voxel scene: a loading screen's extra workers build the same world") {
    u32 bricks[2] = {};
    for (const u32 more : {0u, 3u}) {
        Bench b(4096, more);
        GIANT_CHECK(b.voxels->init());
        // (Each brick over more than a few instances: built on the workers.)
        for (int i = 0; i < 2000; ++i) {
            Instance cube;
            cube.mesh = 0;
            cube.scale = {0.2f, 0.2f, 0.2f};
            cube.position = {static_cast<double>(i % 50) * 0.3 - 7.0, 1.1, static_cast<double>(i / 50) * 0.3 - 6.0};
            b.instances.push_back(cube);
        }
        b.step(); // (a loading screen's budget)
        for (int i = 0; i < 100 && b.voxels->stats().pending > 0; ++i) b.step();
        GIANT_CHECK(b.voxels->stats().pending == 0);
        bricks[more != 0] = b.voxels->stats().bricks;
        GIANT_CHECK(b.voxels->probe(0, {-7.0, 1.2, -6.0}) == VoxelProbe::solid);
        const u64 handed = b.voxels->handed_to_more_workers();
        GIANT_CHECK((handed != 0) == (more != 0));
        // Play's budget: built all the same, on the usual workers.
        for (Instance& in : b.instances) in.position.y += 2.0;
        for (int i = 0; i < 20000 && (i < 2 || b.voxels->stats().pending > 0); ++i) b.step(0.5f);
        GIANT_CHECK(b.voxels->stats().pending == 0);
        GIANT_CHECK(b.voxels->probe(0, {-7.0, 3.2, -6.0}) == VoxelProbe::solid);
        GIANT_CHECK(b.voxels->probe(0, {-7.0, 1.2, -6.0}) == VoxelProbe::empty);
        GIANT_CHECK(b.voxels->handed_to_more_workers() == handed);
    }
    GIANT_CHECK(bricks[0] > 20 && bricks[0] == bricks[1]);
}

namespace {
// A street of boxes down +x, a few hundred metres of it.
void add_street(Bench& b) {
    for (int i = 0; i < 480; ++i) {
        Instance box;
        box.mesh = 0;
        box.scale = {1.0f, 1.0f + static_cast<float>(i % 3), 1.0f};
        box.position = {static_cast<double>(i / 4) * 2.5 - 20.0, 0.5, static_cast<double>(i % 4) * 3.0 - 4.5};
        b.instances.push_back(box);
    }
}
// What both levels hold on a grid round the camera, and the bricks in the pool.
std::vector<VoxelProbe> looked_at(Bench& b, u32& bricks) {
    std::vector<VoxelProbe> seen;
    for (u32 level = 0; level < 2; ++level) {
        for (double z = -7.9; z < 8.0; z += 0.8) {
            for (double y = -3.9; y < 6.0; y += 0.8) {
                for (double x = -7.9; x < 8.0; x += 0.8) {
                    seen.push_back(b.voxels->probe(level, b.camera + DVec3{x, y, z}));
                }
            }
        }
    }
    bricks = b.voxels->stats().bricks;
    return seen;
}
// The most bricks that wait at once when the street is built from nothing round `camera`, a
// brick begun a frame: all that a window there can want.
u32 most_waiting_from_nothing(const DVec3& camera) {
    Bench b(4096);
    GIANT_CHECK(b.voxels->init());
    b.voxels->set_preparing_on_workers(false);
    add_street(b);
    b.camera = camera;
    u32 most = 0;
    for (int frame = 0; frame < 8; ++frame) {
        b.step(0.0f);
        most = std::max(most, b.voxels->stats().waiting);
    }
    return most;
}
void settle(Bench& b) {
    b.step();
    for (int i = 0; i < 400 && b.voxels->stats().pending > 0; ++i) b.step();
    GIANT_CHECK(b.voxels->stats().pending == 0);
}
} // namespace

// At speed the windows move off bricks still waiting to be built. Those are forgotten as their
// slots are taken (nothing walks the queues), so what waits is never more than the windows hold,
// and the world where the camera stops is the one built there from nothing.
GIANT_TEST("voxel scene: bricks still waiting when their window moves on are forgotten, and the world is whole where it stops") {
    Bench flown(4096);
    GIANT_CHECK(flown.voxels->init());
    flown.voxels->set_preparing_on_workers(false); // (one brick begun a frame: far behind, its queues popped slowly)
    add_street(flown);
    // (The street is the same all along: what a window can want is much the same anywhere.)
    const u32 window = most_waiting_from_nothing(flown.camera + DVec3{120.0, 0.0, 0.0});
    GIANT_CHECK(window > 20);
    u32 most = 0;
    for (int stop = 0; stop < 60; ++stop) {
        flown.camera.x += 4.0; // two of the fine level's bricks a frame
        flown.step(0.0f);
        most = std::max(most, flown.voxels->stats().waiting);
    }
    // Never more waiting than a window can want (and a slab's worth for where it stood):
    // the bricks of the windows it has left are not counted on.
    GIANT_CHECK(most > 20 && most <= window + window / 4);
    flown.voxels->set_preparing_on_workers(true);
    settle(flown);
    Bench fresh(4096);
    GIANT_CHECK(fresh.voxels->init());
    add_street(fresh);
    fresh.camera = flown.camera;
    settle(fresh);
    u32 bricks[2] = {};
    const std::vector<VoxelProbe> a = looked_at(flown, bricks[0]);
    const std::vector<VoxelProbe> b = looked_at(fresh, bricks[1]);
    GIANT_CHECK(a == b);
    GIANT_CHECK(bricks[0] > 20 && bricks[0] == bricks[1]);
    GIANT_CHECK(std::count(a.begin(), a.end(), VoxelProbe::solid) > 20);
    GIANT_CHECK(std::count(a.begin(), a.end(), VoxelProbe::building) == 0);
}

// A brick that leaves the window and comes back while its key still waits in a queue is built
// (once: the key left behind finds nothing to do), and going back and forth for long does not
// grow the queues: keys of bricks gone, and repeated ones, are taken out.
GIANT_TEST("voxel scene: going there and back with bricks waiting builds each once and keeps the queues short") {
    Bench b(4096);
    GIANT_CHECK(b.voxels->init());
    b.voxels->set_preparing_on_workers(false); // (one brick begun a frame: the queues are popped slowly)
    add_street(b);
    const DVec3 home = b.camera;
    const DVec3 away = home + DVec3{40.0, 0.0, 0.0}; // (past both windows)
    const u32 window = std::max(most_waiting_from_nothing(home), most_waiting_from_nothing(away));
    const usize slots = b.voxels->clipmap().slots_per_level();
    u32 most = 0;
    usize longest = 0;
    for (int trip = 0; trip < 150; ++trip) {
        b.camera = trip % 2 == 0 ? away : home;
        b.step(0.0f);
        const VoxelStats s = b.voxels->stats();
        most = std::max(most, s.waiting);
        // (Twice the bricks waiting and a level's worth, and what one frame can mark besides.)
        GIANT_CHECK(b.voxels->longest_queue() <= 2 * usize{s.waiting} + slots + 2 * slots);
        longest = std::max(longest, b.voxels->longest_queue());
    }
    // Only the window it is in is waited for, never the one it left as well.
    GIANT_CHECK(most > 20 && most <= window);
    GIANT_CHECK(longest > 0);
    b.voxels->set_preparing_on_workers(true);
    settle(b);
    Bench fresh(4096);
    GIANT_CHECK(fresh.voxels->init());
    add_street(fresh);
    fresh.camera = b.camera;
    settle(fresh);
    u32 bricks[2] = {};
    const std::vector<VoxelProbe> there = looked_at(b, bricks[0]);
    GIANT_CHECK(there == looked_at(fresh, bricks[1]));
    GIANT_CHECK(bricks[0] > 20 && bricks[0] == bricks[1]);
    GIANT_CHECK(std::count(there.begin(), there.end(), VoxelProbe::building) == 0);
    // Idle (the voxel world switched off): the frame's figures are none.
    b.voxels->idle();
    const VoxelStats idle = b.voxels->stats();
    GIANT_CHECK(idle.cpu_ms == 0.0f && idle.shift_ms == 0.0f && idle.changes_ms == 0.0f && idle.find_ms == 0.0f &&
                idle.bricks_ms == 0.0f && idle.begun_here == 0 && idle.marked == 0 && idle.stalled_ms == 0.0f &&
                idle.handoff_ms == 0.0f);
}

// Where a frame's time went adds up to the time it took.
GIANT_TEST("voxel scene: the parts of a frame's time add up to it") {
    Bench b(4096);
    GIANT_CHECK(b.voxels->init());
    add_street(b);
    bool handed = false;
    for (int frame = 0; frame < 30; ++frame) {
        b.camera.x += 2.0;
        b.step(frame % 2 == 0 ? 0.5f : 1000.0f);
        const VoxelStats s = b.voxels->stats();
        const float parts = s.shift_ms + s.changes_ms + s.find_ms + s.bricks_ms;
        GIANT_CHECK(s.shift_ms >= 0.0f && s.changes_ms >= 0.0f && s.find_ms >= 0.0f && s.bricks_ms >= 0.0f);
        GIANT_CHECK(parts <= s.cpu_ms + 0.001f && parts >= s.cpu_ms - 0.05f - 0.01f * s.cpu_ms);
        // What it spent not running, and handing bricks to the workers, is some of that time.
        GIANT_CHECK(s.stalled_ms >= 0.0f && s.stalled_ms <= s.cpu_ms);
        GIANT_CHECK(s.handoff_ms >= 0.0f && s.handoff_ms <= s.cpu_ms + 0.001f);
        handed = handed || s.handoff_ms > 0.0f;
    }
    GIANT_CHECK(handed); // (the workers prepare the bricks: handing them over was timed)
}

// Most bricks under an instance's bounds hold none of its triangles (the air over a slope and the
// earth under it): they are emptied from the mesh's grid without a build, and the world built is
// the same as with every one of them built.
GIANT_TEST("voxel scene: bricks with no triangle near are emptied without a build, the world the same") {
    std::vector<VoxelProbe> seen[2];
    u32 bricks[2] = {};
    for (const bool ruling : {false, true}) {
        Bench b(4096);
        GIANT_CHECK(b.voxels->init());
        b.voxels->set_ruling_out(ruling);
        b.held = std::make_shared<const geometry::ClusterMesh>(geometry::build_clusters(geometry::make_plane()));
        // A slope across both windows, a wall mirrored and stretched, and a box (hollow inside).
        Instance slope;
        slope.mesh = 1;
        slope.scale = {30.0f, 1.0f, 30.0f};
        slope.rotation = quat_from_axis_angle({0, 0, 1}, 0.5f) * quat_from_axis_angle({0, 1, 0}, 0.3f);
        slope.position = {0.3, 1.0, -0.2};
        b.instances.push_back(slope);
        Instance wall;
        wall.mesh = 1;
        wall.scale = {-6.0f, 1.0f, 9.0f};
        wall.rotation = quat_from_axis_angle({1, 0, 0}, 1.4f);
        wall.position = {-3.0, 2.0, 4.0};
        b.instances.push_back(wall);
        Instance box;
        box.mesh = 0;
        box.scale = {5.0f, 7.0f, 5.0f};
        box.position = {4.0, 0.0, -5.0};
        b.instances.push_back(box);
        b.step();
        for (int i = 0; i < 200 && b.voxels->stats().pending > 0; ++i) b.step();
        GIANT_CHECK(b.voxels->stats().pending == 0);
        // (Many: the slope's bounds are a box 30 m a side, its triangles a sheet through it.)
        GIANT_CHECK(ruling ? b.voxels->ruled_out() > 100 : b.voxels->ruled_out() == 0);
        bricks[ruling] = b.voxels->stats().bricks;
        for (u32 level = 0; level < 2; ++level) {
            for (double z = -15.9; z < 16.0; z += 0.4) {
                for (double y = -15.9; y < 16.0; y += 0.4) {
                    for (double x = -15.9; x < 16.0; x += 0.4) seen[ruling].push_back(b.voxels->probe(level, {x, y, z}));
                }
            }
        }
        // Moved: the bricks it left and those it is over now, the same again.
        b.instances[0].position.y += 3.3;
        b.instances[1].position.x += 1.7;
        ++b.version;
        for (int i = 0; i < 20000 && (i < 2 || b.voxels->stats().pending > 0); ++i) b.step(0.5f);
        GIANT_CHECK(b.voxels->stats().pending == 0);
        for (double z = -7.9; z < 8.0; z += 0.4) {
            for (double y = -7.9; y < 8.0; y += 0.4) {
                for (double x = -7.9; x < 8.0; x += 0.4) seen[ruling].push_back(b.voxels->probe(0, {x, y, z}));
            }
        }
    }
    GIANT_CHECK(bricks[0] > 50 && bricks[0] == bricks[1]);
    GIANT_CHECK(seen[0].size() == seen[1].size() && seen[0] == seen[1]);
    GIANT_CHECK(std::count(seen[1].begin(), seen[1].end(), VoxelProbe::solid) > 500);
}

// The same with a round mesh whose coarser level is built from a simplified cut (off its original
// triangles by up to the cut's error), stretched and mirrored, its rotation told at any length,
// and with a corner that is not a number (its triangles add nothing, either way).
GIANT_TEST("voxel scene: ruling bricks out keeps the world the same for simplified, mirrored and broken meshes") {
    for (const int kind : {0, 1, 2}) {
        std::vector<VoxelProbe> seen[2];
        u64 ruled = 0;
        for (const bool ruling : {false, true}) {
            Bench b(4096);
            GIANT_CHECK(b.voxels->init());
            b.voxels->set_ruling_out(ruling);
            geometry::ClusterMesh ball = geometry::build_clusters(geometry::make_sphere(96, 48));
            if (kind == 2) ball.vertices[ball.vertices.size() / 2].position.y = std::numeric_limits<float>::quiet_NaN();
            b.held = std::make_shared<const geometry::ClusterMesh>(std::move(ball));
            Instance in;
            in.mesh = 1;
            in.scale = {-13.0f, 9.0f, 15.0f};
            in.rotation = quat_from_axis_angle({0.6f, 0.0f, 0.8f}, 0.7f);
            if (kind == 1) in.rotation = {in.rotation.x * 1.3f, in.rotation.y * 1.3f, in.rotation.z * 1.3f, in.rotation.w * 1.3f};
            in.position = {0.4, 1.3, -0.6};
            b.instances.push_back(in);
            b.step();
            for (int i = 0; i < 400 && b.voxels->stats().pending > 0; ++i) b.step();
            GIANT_CHECK(b.voxels->stats().pending == 0);
            if (ruling) ruled = b.voxels->ruled_out();
            for (u32 level = 0; level < 2; ++level) {
                for (double z = -15.9; z < 16.0; z += 0.3) {
                    for (double y = -15.9; y < 16.0; y += 0.3) {
                        for (double x = -15.9; x < 16.0; x += 0.3) seen[ruling].push_back(b.voxels->probe(level, {x, y, z}));
                    }
                }
            }
        }
        // (A rotation of another length is no rotation: nothing under it is ruled out.)
        GIANT_CHECK(kind == 1 ? ruled == 0 : ruled > 20);
        GIANT_CHECK(seen[0] == seen[1]);
        GIANT_CHECK(std::count(seen[1].begin(), seen[1].end(), VoxelProbe::solid) > 500);
    }
}

// A mesh of too many triangles to walk in a frame has no grid: nothing under it is ruled out
// (its bricks are built, and come out empty where it has nothing).
GIANT_TEST("voxel scene: a mesh too dense for a grid rules nothing out") {
    Bench b(4096);
    GIANT_CHECK(b.voxels->init());
    b.held = std::make_shared<const geometry::ClusterMesh>(geometry::build_clusters(geometry::make_sphere(256, 128)));
    Instance ball;
    ball.mesh = 1;
    ball.scale = {12.0f, 12.0f, 12.0f};
    ball.position = {0.0, 1.0, 0.0};
    b.instances.push_back(ball);
    b.step();
    for (int i = 0; i < 400 && b.voxels->stats().pending > 0; ++i) b.step();
    GIANT_CHECK(b.voxels->stats().pending == 0 && b.voxels->ruled_out() == 0);
    GIANT_CHECK(b.voxels->probe(0, {0.0, 6.9, 0.0}) == VoxelProbe::solid); // its shell
    GIANT_CHECK(b.voxels->probe(0, {0.0, 1.0, 0.0}) == VoxelProbe::empty); // its inside
}

// The workers find what is over each brick, rule out what has no triangle near, copy the rest and
// build it; the main thread only hands them the bricks and looks up the meshes they have not met
// (water's bricks and those under more instances than one share of the scene holds are theirs
// too). The world is the same as with every brick prepared on the main thread, through moves and
// removals made while bricks are under way.
GIANT_TEST("voxel scene: bricks prepared on the workers build the same world as on the main thread") {
    std::vector<VoxelProbe> seen[2];
    u32 bricks[2] = {};
    for (const bool workers : {false, true}) {
        Bench b(4096);
        GIANT_CHECK(b.voxels->init());
        b.voxels->set_preparing_on_workers(workers);
        b.voxels->set_main_thread_helping(!workers); // (so that which thread took a brick is no race)
        b.held = std::make_shared<const geometry::ClusterMesh>(geometry::build_clusters(geometry::make_plane()));
        Instance slope;
        slope.mesh = 1;
        slope.scale = {30.0f, 1.0f, 30.0f};
        slope.rotation = quat_from_axis_angle({0, 0, 1}, 0.5f) * quat_from_axis_angle({0, 1, 0}, 0.3f);
        slope.position = {0.3, 1.0, -0.2};
        b.instances.push_back(slope);
        Instance box;
        box.mesh = 0;
        box.scale = {5.0f, 7.0f, 5.0f};
        box.position = {4.0, 0.0, -5.0};
        b.instances.push_back(box);
        // A heap of 3000 in one brick (more than a worker copies in one share), and a row of small ones.
        for (int i = 0; i < 3000; ++i) {
            Instance cube;
            cube.mesh = 0;
            cube.scale = {0.1f, 0.1f, 0.1f};
            cube.position = {-5.0 + (i % 10) * 0.07, 3.0 + (i / 10 % 10) * 0.07, 5.0 + (i / 100) * 0.02};
            b.instances.push_back(cube);
        }
        for (int i = 0; i < 400; ++i) {
            Instance cube;
            cube.mesh = 0;
            cube.scale = {0.2f, 0.2f, 0.2f};
            cube.position = {static_cast<double>(i % 20) * 0.6 - 6.0, 6.1, static_cast<double>(i / 20) * 0.6 - 6.0};
            b.instances.push_back(cube);
        }
        // A pond.
        std::vector<WaterVertex> v(4);
        v[0].position = {-3.0, 4.6, -3.0};
        v[1].position = {3.0, 4.6, -3.0};
        v[2].position = {3.0, 4.6, 3.0};
        v[3].position = {-3.0, 4.6, 3.0};
        const std::vector<u32> idx{0, 2, 1, 0, 3, 2};
        std::vector<WaterLook> looks(1);
        looks[0].color = {0.1f, 0.3f, 0.2f};
        b.voxels->set_water(v, idx, looks);
        const auto look = [&] {
            GIANT_CHECK(b.voxels->stats().pending == 0);
            for (u32 level = 0; level < 2; ++level) {
                for (double z = -15.9; z < 16.0; z += 0.4) {
                    for (double y = -15.9; y < 16.0; y += 0.4) {
                        for (double x = -15.9; x < 16.0; x += 0.4) seen[workers].push_back(b.voxels->probe(level, {x, y, z}));
                    }
                }
            }
        };
        b.step();
        for (int i = 0; i < 100000 && b.voxels->stats().pending > 0; ++i) b.step(workers ? 0.5f : 1000.0f);
        look();
        bricks[workers] = b.voxels->stats().bricks;
        // Every brick was a worker's, the pond's and the heap's too (or, switched off, none was):
        // the main thread began none.
        const u64 prepared = b.voxels->prepared_on_workers();
        const u64 begun = b.voxels->begun_on_main_thread();
        GIANT_CHECK(workers ? prepared > 500 : prepared == 0);
        GIANT_CHECK(workers ? begun == 0 : begun > 500);
        GIANT_CHECK(b.voxels->most_instances_in_a_brick() == 3001); // (the heap and the slope: none missed or twice)
        u32 packed = 0;
        GIANT_CHECK(b.voxel_at({0.1, 4.6, 0.1}, packed) && voxel::water_voxel(packed));
        GIANT_CHECK(b.voxels->probe(0, {-4.7, 3.3, 5.3}) == VoxelProbe::solid); // the heap
        // Changes every frame at play's budget, bricks under way all the while: the slope moves,
        // the row goes one by one from its middle, the pond rises.
        for (int frame = 0; frame < 40; ++frame) {
            b.instances[0].position.y += 0.11;
            if (frame % 4 == 0) b.instances.erase(b.instances.begin() + 3100);
            if (frame == 20) {
                for (WaterVertex& w : v) w.position.y = 5.4;
                b.voxels->set_water(v, idx, looks);
            }
            ++b.version;
            b.step(0.5f);
        }
        for (int i = 0; i < 20000 && (i < 2 || b.voxels->stats().pending > 0); ++i) b.step(0.5f);
        look();
        GIANT_CHECK(b.voxel_at({0.1, 5.4, 0.1}, packed) && voxel::water_voxel(packed));
        // The cubes' mesh forgotten with no word of it, and the slope over them moved: a worker
        // meets a mesh never looked up, which only the main thread may do. It looks it up and the
        // brick goes back to the workers, begun here no more than before.
        b.voxels->set_most_sent_back(2); // (the way back to the main thread first, off by default)
        const u64 begun_before = b.voxels->begun_on_main_thread();
        GIANT_CHECK(b.voxels->sent_back_to_workers() == 0);
        const u32 looked_up = b.lookups[0];
        b.voxels->forget_mesh(0);
        b.instances[0].position.y += 0.11;
        for (int i = 0; i < 20000 && (i < 2 || b.voxels->stats().pending > 0); ++i) b.step(0.5f);
        GIANT_CHECK(b.voxels->stats().pending == 0 && b.lookups[0] == looked_up + 1);
        GIANT_CHECK(workers ? b.voxels->sent_back_to_workers() >= 1 && b.voxels->begun_on_main_thread() == 0
                            : b.voxels->sent_back_to_workers() == 0 && b.voxels->begun_on_main_thread() > begun_before);
        GIANT_CHECK(b.voxels->probe(0, {-4.7, 3.3, 5.3}) == VoxelProbe::solid); // the heap, still
        {
            // Once a brick has gone back as often as it may (none, the default: as if the mesh
            // had been forgotten again each time, cells streaming in and out under a fast flight), a worker
            // builds it without the instances of the mesh never looked up; the main thread looks
            // it up as the brick is placed, and the brick is built again whole. Never begun on the
            // main thread (which took milliseconds of one frame at 90 m/s). The world after is
            // the one the main thread builds (compared below, as `seen`).
            b.voxels->set_most_sent_back(0);
            const u64 sent_back_before = b.voxels->sent_back_to_workers();
            const u64 begun_then = b.voxels->begun_on_main_thread();
            const u32 looked = b.lookups[0];
            b.voxels->forget_mesh(0);
            b.instances[0].position.y += 0.11;
            for (int i = 0; i < 20000 && (i < 2 || b.voxels->stats().pending > 0); ++i) b.step(0.5f);
            GIANT_CHECK(b.voxels->stats().pending == 0 && b.lookups[0] == looked + 1);
            if (workers) {
                GIANT_CHECK(b.voxels->built_without_unknown_meshes() >= 1);
                GIANT_CHECK(b.voxels->sent_back_to_workers() == sent_back_before);
                GIANT_CHECK(b.voxels->begun_on_main_thread() == begun_then);
            } else {
                GIANT_CHECK(b.voxels->built_without_unknown_meshes() == 0);
            }
            GIANT_CHECK(b.voxels->probe(0, {-4.7, 3.3, 5.3}) == VoxelProbe::solid); // the heap, built again whole
            look();
        }
    }
    GIANT_CHECK(bricks[0] > 50 && bricks[0] == bricks[1]);
    GIANT_CHECK(seen[0].size() == seen[1].size() && seen[0] == seen[1]);
    GIANT_CHECK(std::count(seen[1].begin(), seen[1].end(), VoxelProbe::solid) > 500);
}

// A worker holds its share of the scene for 2,048 instances found at most, then lets go and takes
// the walk up where it left it: a brick over a forest's worth is still its to prepare, every
// instance copied once. In bricks far smaller than the 32 m cells the instances are filed in (all
// 20,000 in one list), and in bricks of 128 m and 256 m over many cells, with instances too big
// to file by cell and a pond filed in several pieces among them.
GIANT_TEST("voxel scene: a brick over far more instances than one share holds is a worker's, whole") {
    for (const bool coarse : {false, true}) {
        u32 most[2] = {};
        u32 bricks[2] = {};
        for (const bool workers : {false, true}) {
            Bench b(4096, VoxelScene::k_auto, coarse ? 16.0f : 0.25f);
            GIANT_CHECK(b.voxels->init());
            b.voxels->set_preparing_on_workers(workers);
            b.voxels->set_main_thread_helping(!workers); // (so that which thread took a brick is no race)
            // In the middle of one brick of each level: within 1.2 m, or 100 m.
            const double step = coarse ? 3.7 : 0.045;
            const DVec3 from = coarse ? DVec3{-120.0, 8.0, 12.0} : DVec3{-5.6, 2.4, 4.4};
            for (int i = 0; i < 20000; ++i) {
                Instance cube;
                cube.mesh = 0;
                cube.scale = coarse ? Vec3{2.0f, 2.0f, 2.0f} : Vec3{0.04f, 0.04f, 0.04f};
                cube.position = {from.x + (i % 27) * step, from.y + (i / 27 % 27) * step, from.z + (i / 729) * step};
                b.instances.push_back(cube);
            }
            if (coarse) {
                // Five 300 m wide, across the whole brick (over more than 64 cells: kept in a list
                // of their own, walked after the cells'), and a pond of two triangles 110 m wide.
                for (int i = 0; i < 5; ++i) {
                    Instance wide;
                    wide.mesh = 0;
                    wide.scale = {300.0f, 1.0f, 300.0f};
                    wide.position = {-64.0, 20.0 + i * 15.0, 64.0};
                    b.instances.push_back(wide);
                }
                std::vector<WaterVertex> v(4);
                v[0].position = {-120.0, 60.0, 10.0};
                v[1].position = {-10.0, 60.0, 10.0};
                v[2].position = {-10.0, 60.0, 120.0};
                v[3].position = {-120.0, 60.0, 120.0};
                const std::vector<u32> idx{0, 2, 1, 0, 3, 2};
                std::vector<WaterLook> looks(1);
                b.voxels->set_water(v, idx, looks);
            }
            b.step();
            for (int i = 0; i < 100000 && b.voxels->stats().pending > 0; ++i) b.step(workers ? 0.5f : 1000.0f);
            GIANT_CHECK(b.voxels->stats().pending == 0);
            most[workers] = b.voxels->most_instances_in_a_brick();
            bricks[workers] = b.voxels->stats().bricks;
            GIANT_CHECK(workers ? b.voxels->begun_on_main_thread() == 0 : b.voxels->prepared_on_workers() == 0);
            GIANT_CHECK(b.voxels->probe(0, from + DVec3{0.01, 0.01, 0.01}) == VoxelProbe::solid);
            GIANT_CHECK(b.voxels->probe(1, from + DVec3{0.01, 0.01, 0.01}) == VoxelProbe::solid);
            // Each of the pond's triangles once, though it is filed in every 64 m square it reaches.
            GIANT_CHECK(b.voxels->most_water_triangles_in_a_brick() == (coarse ? 2u : 0u));
        }
        const u32 all = coarse ? 20005u : 20000u;
        GIANT_CHECK(most[0] == all && most[1] == all);
        GIANT_CHECK(bricks[0] > 0 && bricks[0] == bricks[1]);
    }
}

// What can happen to bricks handed to the workers and not yet built: the camera jumps away (those
// left behind are dropped, the new window is built whole), their mesh is forgotten and comes back,
// the voxel world is switched off for a while, and the scene goes with hundreds still waiting.
GIANT_TEST("voxel scene: bricks waiting on the workers survive a jump, a mesh forgotten, idling and the scene's end") {
    Bench b(4096);
    GIANT_CHECK(b.voxels->init());
    const std::shared_ptr<const geometry::ClusterMesh> plane =
        std::make_shared<const geometry::ClusterMesh>(geometry::build_clusters(geometry::make_plane()));
    b.held = plane;
    for (int i = 0; i < 9; ++i) { // ground under both places, a tile each 30 m
        Instance tile;
        tile.mesh = 1;
        tile.scale = {30.0f, 1.0f, 30.0f};
        tile.position = {static_cast<double>(i % 3) * 30.0 - 30.0 + 300.0 * (i / 3 == 1 ? 1.0 : 0.0), 1.0,
                         static_cast<double>(i / 3) * 30.0 - 30.0};
        b.instances.push_back(tile);
    }
    for (int i = 0; i < 600; ++i) {
        Instance cube;
        cube.mesh = 0;
        cube.scale = {0.3f, 0.3f, 0.3f};
        cube.position = {static_cast<double>(i % 30) * 0.5 - 7.0 + (i >= 300 ? 300.0 : 0.0), 1.3,
                         static_cast<double>(i / 30 % 10) * 0.5 - 2.0};
        b.instances.push_back(cube);
    }
    // A zero budget hands bricks over and takes back only what was done by the next frame: some
    // are under way after any frame that started one (how many is the machine's: the bricks are
    // found a step a frame, and a fast worker has built each by the next).
    const auto until_some_wait = [&] {
        for (int i = 0; i < 2000 && b.voxels->stats().building == 0; ++i) b.step(0.0f);
        GIANT_CHECK(b.voxels->stats().building > 0);
    };
    until_some_wait();
    // A jump 300 m away with them waiting, then the mesh under them forgotten and back.
    b.camera = {300.0, 0.0, 0.0};
    b.step(0.0f);
    b.voxels->forget_mesh(1);
    b.held = nullptr;
    ++b.version;
    b.step(0.0f);
    b.step(0.0f);
    b.held = plane;
    ++b.version;
    b.step(0.0f);
    // Switched off for a few frames (the workers go on), then on again.
    for (int i = 0; i < 3; ++i) b.voxels->idle();
    for (int i = 0; i < 20000 && (i < 2 || b.voxels->stats().pending > 0); ++i) b.step(0.5f);
    GIANT_CHECK(b.voxels->stats().pending == 0 && b.voxels->stats().building == 0);
    GIANT_CHECK(b.voxels->probe(0, {300.0 - 6.9, 1.3, -1.9}) == VoxelProbe::solid); // a cube there
    GIANT_CHECK(b.voxels->probe(0, {300.0 + 2.0, 1.0, 3.0}) == VoxelProbe::solid);  // the ground there
    GIANT_CHECK(b.voxels->probe(0, {300.0, 4.0, 0.0}) == VoxelProbe::empty);
    // Back, and gone with bricks waiting (the workers stop first; nothing is read after).
    b.camera = {0.0, 0.0, 0.0};
    until_some_wait();
    b.voxels.reset();
}

// Scatter arrives a cell at a time: thousands of placements over a few
// frames, each frame under the bulk limit. They wait gathered by region, so
// the backlog never overflows into rebuilding every window.
GIANT_TEST("voxel scene: thousands of placements arriving wait by region, no rebuild") {
    Bench b(4096);
    GIANT_CHECK(b.voxels->init());
    b.step();
    const u32 rebuilds = b.voxels->stats().rebuilds;
    for (int f = 0; f < 40; ++f) {
        for (int i = 0; i < 200; ++i) {
            Instance cube;
            cube.mesh = 0;
            cube.scale = {0.05f, 0.05f, 0.05f};
            const int k = f * 200 + i;
            cube.position = {static_cast<double>(k % 90) * 0.13 - 6.0, 0.6 + 0.01 * (k % 7),
                             static_cast<double>((k / 90) % 90) * 0.13 - 6.0};
            b.instances.push_back(cube);
        }
        b.step(0.2f);
    }
    GIANT_CHECK(b.voxels->stats().rebuilds == rebuilds); // 8000 changes, never over the backlog
    // A run from the middle goes while its region's jobs are still queued:
    // the indices after it shift down under them.
    b.instances.erase(b.instances.begin() + 7000, b.instances.begin() + 7400);
    b.step(0.2f);
    for (int i = 0; i < 2000 && b.voxels->stats().pending > 0; ++i) b.step();
    GIANT_CHECK(b.voxels->stats().pending == 0);
    // The last one placed is in the voxel world.
    const Instance& last = b.instances.back();
    GIANT_CHECK(b.voxels->probe(0, last.position) == VoxelProbe::solid);
}

GIANT_TEST("voxel scene: removing one from the middle keeps the rest") {
    Bench b;
    GIANT_CHECK(b.voxels->init());
    Instance cube;
    cube.mesh = 0;
    b.instances = {cube, cube, cube};
    b.instances[0].position = {-3.0, 1.1, 0.0};
    b.instances[1].position = {0.0, 1.1, 0.0};
    b.instances[2].position = {3.0, 1.1, 0.0};
    b.step();
    b.instances.erase(b.instances.begin() + 1);
    b.step();
    GIANT_CHECK(b.voxels->stats().pending == 0);
    u32 packed = 0;
    GIANT_CHECK(b.voxel_at({-2.5, 1.0, 0.0}, packed));
    GIANT_CHECK(!b.voxel_at({0.5, 1.0, 0.0}, packed));
    GIANT_CHECK(b.voxel_at({3.5, 1.0, 0.0}, packed));
    // Moving the last one now (its index shifted) still finds it.
    b.instances[1].position = {3.0, 4.1, 0.0};
    b.step();
    GIANT_CHECK(!b.voxel_at({3.5, 1.0, 0.0}, packed));
    GIANT_CHECK(b.voxel_at({3.5, 4.0, 0.0}, packed));
}

GIANT_TEST("voxel scene: bricks left behind by the camera are dropped, new ones built") {
    Bench b;
    GIANT_CHECK(b.voxels->init());
    Instance ground;
    ground.mesh = 0;
    ground.position = {0.0, -0.05, 0.0};
    ground.scale = {1000.0f, 0.1f, 1000.0f};
    b.instances = {ground};
    b.step();
    GIANT_CHECK(b.voxels->stats().pending == 0 && !b.voxels->stats().overflow);
    const u32 full = b.voxels->stats().bricks;
    const voxel::BrickCoord start = b.voxels->clipmap().brick_at(0, {-7.0, -0.05, 0.0});
    GIANT_CHECK(b.voxels->brick_index(0, start) != gpu::k_no_brick);
    b.camera = {40.0, 1.0, 0.0};
    b.step(0.0f);
    GIANT_CHECK(b.voxels->probe(0, {40.0, -0.05, 0.0}) == VoxelProbe::building); // the coarse level stands in
    for (int i = 0; i < 2000 && b.voxels->stats().pending > 0; ++i) b.step(0.0f);
    GIANT_CHECK(b.voxels->stats().pending == 0);
    GIANT_CHECK(b.voxels->brick_index(0, start) == gpu::k_no_brick);
    GIANT_CHECK(b.voxels->brick_index(0, b.voxels->clipmap().brick_at(0, {40.0, -0.05, 0.0})) != gpu::k_no_brick);
    GIANT_CHECK(b.voxels->stats().bricks == full); // a flat ground fills each window alike
}

GIANT_TEST("voxel scene: the renderer draws the voxel view in one pass") {
    rhi::DeviceDesc desc;
    desc.backend = rhi::Backend::null;
    auto device = rhi::create_device(desc);
    RendererDesc rd;
    auto renderer = Renderer::create(*device, rd);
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
    instances[0].mesh = renderer->builtin(BuiltinMesh::sphere);
    instances[0].position = {0.0, 0.0, -5.0};
    FrameInput frame;
    frame.instances = instances;
    frame.settings.debug_view = DebugView::voxels;
    frame.settings.gpu_culling = false; // one raster pass
    frame.settings.voxel_ms_per_frame = 1000.0f;
    for (int i = 0; i < 2; ++i) {
        rhi::CommandList* cmd = device->begin_frame(nullptr);
        renderer->render(*cmd, target, frame);
        device->end_frame();
    }
    const RenderStats s = renderer->last_stats();
    GIANT_CHECK(s.voxel_bricks > 0 && s.voxel_pending == 0 && s.voxel_capacity == voxel_bricks_for(device->adapter().dedicated_video_memory));
    GIANT_CHECK(s.draws == 2); // the raster pass, then the voxel view in place of shading
    GIANT_CHECK(s.post_draws == 0);
    // Off, the voxel world stays as it was.
    frame.settings.voxel_world = false;
    instances.clear();
    frame.instances = instances;
    rhi::CommandList* cmd = device->begin_frame(nullptr);
    renderer->render(*cmd, target, frame);
    device->end_frame();
    GIANT_CHECK(renderer->last_stats().voxel_bricks == s.voxel_bricks);
}

GIANT_TEST("voxel scene: constant bulk change still builds the whole view") {
    Bench b(4096);
    GIANT_CHECK(b.voxels->init());
    for (int i = 0; i < 2000; ++i) {
        Instance cube;
        cube.mesh = 0;
        cube.scale = {0.05f, 0.05f, 0.05f};
        cube.position = {static_cast<double>(i % 40) * 0.1 - 2.0, 1.1, static_cast<double>(i / 40) * 0.1 - 2.0};
        b.instances.push_back(cube);
    }
    std::vector<DVec3> fixed;
    for (int i = 0; i < 16; ++i) {
        Instance cube;
        cube.mesh = 0;
        cube.scale = {0.5f, 0.5f, 0.5f};
        cube.position = {static_cast<double>(i % 4) * 6.0 - 9.0 + 0.1, 1.1, static_cast<double>(i / 4) * 6.0 - 9.0 + 0.1};
        fixed.push_back(cube.position);
        b.instances.push_back(cube);
    }
    // Every small cube moves every frame (a bulk change each frame).
    for (int f = 0; f < 400; ++f) {
        for (usize i = 0; i < 2000; ++i) b.instances[i].position.y = 1.1 + 0.01 * (f % 50);
        b.step(0.0f);
    }
    u32 building = 0;
    for (const DVec3& p : fixed) {
        building += b.voxels->probe(1, p) == VoxelProbe::building ? 1u : 0u;
    }
    GIANT_CHECK(building == 0);
}

GIANT_TEST("voxel scene: a rebuild started by a full backlog loses no changes") {
    Bench b(8192);
    GIANT_CHECK(b.voxels->init());
    for (int i = 0; i < 100; ++i) {
        Instance cube;
        cube.mesh = 0;
        cube.scale = {0.05f, 0.05f, 0.05f};
        cube.position = {0.5 + (i % 10) * 0.3, 0.5 + (i / 10) * 0.3, 0.5};
        b.instances.push_back(cube);
    }
    for (int i = 0; i < 16800; ++i) {
        Instance far;
        far.mesh = 0;
        far.scale = {0.05f, 0.05f, 0.05f};
        far.position = {5000.0 + i, 0.0, 5000.0};
        b.instances.push_back(far);
    }
    b.step(0.0f); // the coarse window's find job is part-way through
    b.instances[0].position = {-9.0, -5.0, -9.0};
    b.instances[0].scale = {1.0f, 1.0f, 1.0f};
    for (usize i = 0; i < 2100; ++i) b.instances[100 + i].position.y += 1.0; // a backlog over the limit
    for (int i = 0; i < 5000 && b.voxels->stats().pending > 0; ++i) b.step();
    GIANT_CHECK(b.voxels->stats().pending == 0);
    GIANT_CHECK(b.voxels->probe(1, {-9.45, -5.0, -9.0}) == VoxelProbe::solid); // its -X face, where it went
}

GIANT_TEST("voxel scene: missing bricks are retried even at a zero budget") {
    Bench b(48);
    GIANT_CHECK(b.voxels->init());
    Instance ground;
    ground.mesh = 0;
    ground.scale = {6.0f, 0.1f, 6.0f}; // about 40 bricks: fits on its own, with room to spare
    Instance tower;
    tower.mesh = 0;
    tower.position = {0.0, 6.0, 0.0};
    tower.scale = {3.0f, 12.0f, 3.0f};
    b.instances = {ground, tower};
    b.step();
    GIANT_CHECK(b.voxels->stats().missing > 0);
    b.instances.pop_back(); // room frees up
    for (int i = 0; i < 3000 && (b.voxels->stats().pending > 0 || b.voxels->stats().missing > 0); ++i) b.step(0.0f);
    GIANT_CHECK(b.voxels->stats().missing == 0 && b.voxels->stats().pending == 0);
}

namespace {

// 16 fixed cubes around the window plus 1,000 small ones that `change`
// edits each frame, 200 frames at a zero budget: how many fixed cubes
// still read "building" on level 1 (0 when no search is starved).
template <typename Change>
u32 still_building_under(const Change& change) {
    Bench b(4096);
    GIANT_CHECK(b.voxels->init());
    std::vector<DVec3> fixed;
    for (int i = 0; i < 16; ++i) {
        Instance cube;
        cube.mesh = 0;
        cube.scale = {0.5f, 0.5f, 0.5f};
        cube.position = {static_cast<double>(i % 4) * 6.0 - 9.0 + 0.1, 1.1, static_cast<double>(i / 4) * 6.0 - 9.0 + 0.1};
        fixed.push_back(cube.position);
        b.instances.push_back(cube);
    }
    for (int i = 0; i < 1000; ++i) {
        Instance cube;
        cube.mesh = 0;
        cube.scale = {0.05f, 0.05f, 0.05f};
        cube.position = {static_cast<double>(i % 40) * 0.1 - 2.0, 1.1, static_cast<double>(i / 40) * 0.1 - 2.0};
        b.instances.push_back(cube);
    }
    for (int f = 0; f < 200; ++f) {
        change(b.instances, f);
        b.step(0.0f);
    }
    u32 building = 0;
    for (const DVec3& p : fixed) {
        building += b.voxels->probe(1, p) == VoxelProbe::building ? 1u : 0u;
    }
    return building;
}

} // namespace

GIANT_TEST("voxel scene: bulk changes with the count going up and down still build the whole view") {
    GIANT_CHECK(still_building_under([](std::vector<Instance>& in, int f) {
                    for (usize i = 16; i < in.size(); ++i) in[i].position.y = 1.1 + 0.01 * (f % 50);
                    if (f % 2 != 0) {
                        in.pop_back();
                    } else {
                        in.push_back(in.back());
                    }
                }) == 0);
}

GIANT_TEST("voxel scene: one removed every other frame still builds the whole view") {
    // (Every frame at a zero budget only queues removals faster than one
    // job a frame works them off: a throughput limit, not a stall.)
    GIANT_CHECK(still_building_under([](std::vector<Instance>& in, int f) {
                    if (f % 2 == 0) in.pop_back();
                }) == 0);
}

GIANT_TEST("voxel scene: small instances are stand-ins, held once built; big ones never") {
    Bench b;
    GIANT_CHECK(b.voxels->init());
    b.voxels->set_stand_in_radius(1.0f);
    b.instances.resize(2);
    b.instances[0].position = {0.3, 1.1, 0.2}; // off the voxel grid; the cube's sphere: radius about 0.87
    b.instances[1].position = {-5.3, 2.1, -5.2};
    b.instances[1].scale = {3.0f, 3.0f, 3.0f}; // radius about 2.6
    b.step(0.0f);
    GIANT_CHECK(!b.voxels->holds(0)); // not built yet
    for (int i = 0; i < 50 && b.voxels->stats().pending > 0; ++i) b.step();
    GIANT_CHECK(b.voxels->stats().pending == 0);
    GIANT_CHECK(b.voxels->holds(0) && !b.voxels->holds(1) && !b.voxels->holds(2));
    {
        // Asked one after another with the bricks seen kept: the same answers (what is kept is of the bricks,
        // not of the instance: the big one over bricks seen there is still no stand-in).
        VoxelScene::Seen seen;
        GIANT_CHECK(b.voxels->holds(0, seen) && b.voxels->holds(0, seen) && !b.voxels->holds(1, seen) && !b.voxels->holds(2, seen) &&
                    b.voxels->holds(0, seen));
        GIANT_CHECK(seen.there[0].count() > 0);
        // Asked of many at once: all held, or not (the big one; one past the instances); a hole is passed over.
        VoxelScene::Seen all;
        const std::array<u32, 1> second{1};
        GIANT_CHECK(b.voxels->holds_all(0, 1, {}, {}, all) && !b.voxels->holds_all(0, 2, {}, {}, all) &&
                    b.voxels->holds_all(0, 2, second, {}, all) && b.voxels->holds_all(0, 2, {}, second, all) &&
                    !b.voxels->holds_all(0, 3, second, {}, all));
        // In two steps (a far cell's square): the box round the copies, then the bricks under it.
        const std::array<u32, 1> first{0};
        const std::array<u32, 2> both{0, 1};
        DVec3 lo{}, hi{};
        GIANT_CHECK(!b.voxels->stand_ins_box(both, lo, hi)); // (the big one is no stand-in)
        GIANT_CHECK(b.voxels->stand_ins_box(first, lo, hi) && lo.x < 0.3 && hi.x > 0.3);
        GIANT_CHECK(b.voxels->holds_these_in(first, lo, hi, all) == b.voxels->holds_these(first, all));
        GIANT_CHECK(b.voxels->holds_these_in(first, lo, hi, all));
    }
    const u64 stamp = b.voxels->copies_stamp();
    u32 packed = 0;
    GIANT_CHECK(b.voxel_at({0.8, 1.1, 0.2}, packed) && b.stand_in);   // the small cube's +X face
    GIANT_CHECK(b.voxel_at({-3.8, 2.1, -5.2}, packed) && !b.stand_in); // the big one's
    // Moved: not held until rebuilt where it went.
    b.instances[0].position = {1.3, 1.1, 0.2};
    b.step(0.0f);
    GIANT_CHECK(!b.voxels->holds(0));
    GIANT_CHECK(b.voxels->copies_stamp() != stamp); // (a box worked out before is not to be used again)
    {
        // While its bricks are built again: not held, by the two steps either (whatever box is asked).
        VoxelScene::Seen seen;
        const std::array<u32, 1> first{0};
        DVec3 lo{}, hi{};
        GIANT_CHECK(b.voxels->stand_ins_box(first, lo, hi) && !b.voxels->holds_these_in(first, lo, hi, seen));
    }
    {
        VoxelScene::Seen seen;
        GIANT_CHECK(!b.voxels->holds(0, seen) && !b.voxels->holds(0, seen));
        const std::array<u32, 1> second{1};
        GIANT_CHECK(!b.voxels->holds_all(0, 2, second, {}, seen));
    }
    for (int i = 0; i < 50 && b.voxels->stats().pending > 0; ++i) b.step();
    GIANT_CHECK(b.voxels->holds(0));
    // A larger radius makes the big one a stand-in too, after a rebuild.
    b.voxels->set_stand_in_radius(5.0f);
    b.step(0.0f);
    GIANT_CHECK(!b.voxels->holds(1));
    for (int i = 0; i < 100 && b.voxels->stats().pending > 0; ++i) b.step();
    GIANT_CHECK(b.voxels->holds(1));
    GIANT_CHECK(b.voxel_at({-3.8, 2.1, -5.2}, packed) && b.stand_in);
}

GIANT_TEST("voxel scene: a stand-in lower than a level's voxel is no stand-in there") {
    Bench b(1024, VoxelScene::k_auto, 1.0f); // (voxels of 1 m and 2 m)
    GIANT_CHECK(b.voxels->init());
    b.voxels->set_stand_in_radius(1.0f);
    b.instances.resize(1);
    b.instances[0].position = {0.5, 4.5, 0.5}; // the cube: 1.73 m across its bounds
    for (int i = 0; i < 100 && b.voxels->stats().pending > 0; ++i) b.step();
    b.step();
    for (int i = 0; i < 100 && b.voxels->stats().pending > 0; ++i) b.step();
    GIANT_CHECK(b.voxels->stats().pending == 0 && b.voxels->holds(0));
    // In 1 m voxels a stand-in (the far field draws it); in 2 m ones still a voxel, for the light
    // and shade, but not one the far field draws as a 2 m cube.
    u32 packed = 0;
    GIANT_CHECK(b.voxel_at({0.5, 4.95, 0.5}, packed, 0) && b.stand_in);
    GIANT_CHECK(b.voxel_at({0.5, 4.5, 0.5}, packed, 1) && !b.stand_in);
}

// A tree's leaves standing in (a material with flutter or canopy) are a far wood's voxels only in
// levels as coarse as the far field shows (voxel::k_crown_voxel): finer ones keep their own normal
// and light, for what is drawn beside them.
GIANT_TEST("voxel scene: leafy stand-ins are far woods' voxels only in levels of crown size") {
    Bench b(1024, VoxelScene::k_auto, 0.5f * voxel::k_crown_voxel); // (voxels of 2 m and 4 m)
    GIANT_CHECK(b.voxels->init());
    b.voxels->set_stand_in_radius(8.0f);
    Material leafy{{0.2f, 0.5f, 0.2f}};
    leafy.flutter = 1.0f;
    b.materials = {leafy};
    b.instances.resize(1);
    b.instances[0].position = {4.9, 6.9, 4.9}; // the cube: from 0.9 to 8.9 m along x and z
    b.instances[0].scale = {8.0f, 8.0f, 8.0f};
    const auto settle = [&] {
        b.step();
        for (int i = 0; i < 200 && b.voxels->stats().pending > 0; ++i) b.step();
        b.step();
        for (int i = 0; i < 200 && b.voxels->stats().pending > 0; ++i) b.step();
    };
    settle();
    GIANT_CHECK(b.voxels->stats().pending == 0);
    // Its -x face: in a 2 m voxel a plain one facing out, in the 4 m one a far wood's.
    const DVec3 face{1.0, 6.9, 4.9};
    u32 packed = 0;
    GIANT_CHECK(b.voxel_at(face, packed, 0) && b.stand_in && !voxel::cut_voxel(packed));
    GIANT_CHECK(voxel::unpack_normal(packed).x < -0.9f);
    GIANT_CHECK(b.voxel_at(face, packed, 1) && b.stand_in && voxel::cut_voxel(packed));
    // No longer leafy: plain in both.
    b.materials[0].flutter = 0.0f;
    ++b.version;
    settle();
    GIANT_CHECK(b.voxels->stats().pending == 0);
    GIANT_CHECK(b.voxel_at(face, packed, 0) && !voxel::cut_voxel(packed));
    GIANT_CHECK(b.voxel_at(face, packed, 1) && !voxel::cut_voxel(packed));
    // Its wood, which only sways: a plain voxel that air passes through, as nothing that stands still is.
    GIANT_CHECK((packed & voxel::k_leaf_bit) == 0);
    b.materials[0].sway = 0.15f;
    ++b.version;
    settle();
    GIANT_CHECK(b.voxel_at(face, packed, 0) && !voxel::cut_voxel(packed) && (packed & voxel::k_leaf_bit) != 0);
    // Said to turn otherwise: built again, and it says so.
    // (By itself a one-sided thing with sway stays green near by, so here too.)
    GIANT_CHECK(voxel::turn_of(packed) == voxel::Turn::stays);
    for (const SeasonTurn t : {SeasonTurn::leaves, SeasonTurn::grass, SeasonTurn::evergreen}) {
        b.materials[0].season = t;
        ++b.version;
        settle();
        GIANT_CHECK(b.voxel_at(face, packed, 0) &&
                    voxel::turn_of(packed) == (t == SeasonTurn::leaves ? voxel::Turn::leaves : t == SeasonTurn::grass ? voxel::Turn::grass : voxel::Turn::stays));
    }
    b.materials[0].season = SeasonTurn::automatic;
    b.materials[0].sway = 0.0f;
    // With canopy as well.
    b.materials[0].canopy = 0.5f;
    ++b.version;
    settle();
    GIANT_CHECK(b.voxel_at(face, packed, 0) && !voxel::cut_voxel(packed));
    GIANT_CHECK(b.voxel_at(face, packed, 1) && voxel::cut_voxel(packed));
}

GIANT_TEST("voxel scene: levels say whether the far field need look at them") {
    Bench b;
    GIANT_CHECK(b.voxels->init());
    b.voxels->set_stand_in_radius(1.0f);
    b.instances.resize(1);
    b.instances[0].position = {-5.3, 2.1, -5.2};
    b.instances[0].scale = {3.0f, 3.0f, 3.0f}; // too big: a mesh, never a stand-in
    const auto settle = [&] {
        for (int i = 0; i < 100 && b.voxels->stats().pending > 0; ++i) b.step();
    };
    const auto stands = [&] {
        std::vector<gpu::VoxelLevel> levels(b.voxels->levels());
        b.voxels->write_levels(levels.data(), b.camera);
        u32 n = 0;
        for (const gpu::VoxelLevel& l : levels) n += l.brick[3] != 0 ? 1u : 0u;
        return n;
    };
    b.step(0.0f);
    settle();
    GIANT_CHECK(b.voxels->stats().bricks > 0 && stands() == 0); // nothing for the far field
    // A small one: every level holding it has stand-in bricks.
    b.instances.push_back({});
    b.instances[1].position = {0.3, 1.1, 0.2};
    b.step();
    settle();
    GIANT_CHECK(stands() == b.voxels->levels());
    // Gone again: the levels empty of stand-ins.
    b.instances.pop_back();
    b.step();
    settle();
    GIANT_CHECK(stands() == 0);
}

GIANT_TEST("voxel scene: each level says the top of its filled bricks and every coarser level's") {
    Bench b;
    GIANT_CHECK(b.voxels->init());
    std::vector<gpu::VoxelLevel> levels(b.voxels->levels());
    const auto check_tops = [&] {
        b.voxels->write_levels(levels.data(), b.camera);
        float top = -1.0e30f;
        bool all = true;
        for (size_t i = levels.size(); i-- > 0;) {
            const gpu::VoxelLevel& l = levels[i];
            if (l.filled_min[1] <= l.filled_max[1]) top = std::max(top, l.filled_max[1]);
            all = all && l.filled_max[3] == top;
        }
        return all;
    };
    b.step(0.0f);
    for (int i = 0; i < 100 && b.voxels->stats().pending > 0; ++i) b.step();
    GIANT_CHECK(check_tops());
    // Nothing there: no top anywhere (a rising ray meets nothing at once).
    for (const gpu::VoxelLevel& l : levels) GIANT_CHECK(l.filled_max[3] <= -1.0e29f);
    // A cube: every level's top at or over the cube's (1.6 m up, camera-relative).
    b.instances.resize(1);
    b.instances[0].position = {0.3, 1.1, 0.2};
    b.step();
    for (int i = 0; i < 100 && b.voxels->stats().pending > 0; ++i) b.step();
    GIANT_CHECK(check_tops());
    for (const gpu::VoxelLevel& l : levels) GIANT_CHECK(l.filled_max[3] >= float(1.6 - b.camera.y) - 1e-3f);
    // One high up, outside the finest window: its top reaches the finest
    // level from a coarser one's bricks.
    b.instances.resize(2);
    b.instances[1].position = {12.0, 10.0, 0.0};
    b.step();
    for (int i = 0; i < 100 && b.voxels->stats().pending > 0; ++i) b.step();
    GIANT_CHECK(check_tops());
    GIANT_CHECK(levels[0].filled_max[1] < float(10.0 - b.camera.y));
    GIANT_CHECK(levels[0].filled_max[3] >= float(10.0 - b.camera.y));
}

GIANT_TEST("voxel scene: lakes and rivers become water voxels, rebuilt when they change, gone when they go") {
    Bench b;
    GIANT_CHECK(b.voxels->init());
    // A pond 6 m square at 0.6 m, its own colour; the sea's vertices are left out.
    std::vector<WaterVertex> v(4);
    v[0].position = {-3.0, 0.6, -3.0};
    v[1].position = {3.0, 0.6, -3.0};
    v[2].position = {3.0, 0.6, 3.0};
    v[3].position = {-3.0, 0.6, 3.0};
    std::vector<u32> idx{0, 2, 1, 0, 3, 2};
    std::vector<WaterLook> looks(1);
    looks[0].color = {0.1f, 0.3f, 0.2f};
    b.voxels->set_water(v, idx, looks);
    b.step();
    GIANT_CHECK(b.voxels->water_bodies() == 1 && b.voxels->stats().pending == 0);
    u32 packed = 0;
    GIANT_CHECK(b.voxel_at({0.1, 0.6, 0.1}, packed) && voxel::water_voxel(packed));
    GIANT_CHECK(std::fabs(voxel::unpack_color(packed).y - 0.3f) < 0.03f);
    GIANT_CHECK(b.voxel_at({-2.9, 0.6, 2.9}, packed) && voxel::water_voxel(packed));
    // Raised: the old level empties, the new one fills.
    for (WaterVertex& w : v) w.position.y = 1.4;
    b.voxels->set_water(v, idx, looks);
    b.step();
    GIANT_CHECK(!b.voxel_at({0.1, 0.6, 0.1}, packed));
    GIANT_CHECK(b.voxel_at({0.1, 1.4, 0.1}, packed) && voxel::water_voxel(packed));
    // The same again: nothing to do.
    b.voxels->set_water(v, idx, looks);
    b.step();
    GIANT_CHECK(b.voxels->stats().built == 0);
    // Over a cube's top: water there, the cube's sides below as they were.
    Instance cube;
    cube.mesh = 0;
    cube.position = {0.0, 1.0, 0.0}; // (a unit cube: its top at 1.5)
    b.instances = {cube};
    b.step();
    GIANT_CHECK(b.voxel_at({0.1, 1.4, 0.1}, packed) && voxel::water_voxel(packed));
    GIANT_CHECK(b.voxel_at({0.5, 0.8, 0.0}, packed) && !voxel::water_voxel(packed));
    // Riding the swell (a sea's), or gone: no water voxels.
    for (WaterVertex& w : v) w.swell = true;
    b.voxels->set_water(v, idx, looks);
    b.step();
    GIANT_CHECK(b.voxels->water_bodies() == 0);
    GIANT_CHECK(!b.voxel_at({-2.9, 1.4, 2.9}, packed));
    b.instances.clear();
    b.voxels->set_water({}, {}, {});
    b.step();
    GIANT_CHECK(b.voxels->stats().bricks == 0);
}

namespace {
// A square pond `half` metres from its middle each way, at `level`, of look `look`.
void add_pond(std::vector<WaterVertex>& v, std::vector<u32>& idx, double x, double z, double half, double level,
              u32 look) {
    const u32 first = static_cast<u32>(v.size());
    const double corners[4][2] = {{-half, -half}, {half, -half}, {half, half}, {-half, half}};
    for (const auto& c : corners) {
        WaterVertex w;
        w.position = {x + c[0], level, z + c[1]};
        w.look = look;
        v.push_back(w);
    }
    for (const u32 k : {0u, 2u, 1u, 0u, 3u, 2u}) {
        idx.push_back(first + k);
    }
}
} // namespace

GIANT_TEST("voxel scene: only the water body that changed is built again") {
    Bench b;
    GIANT_CHECK(b.voxels->init());
    std::vector<WaterVertex> v;
    std::vector<u32> idx;
    add_pond(v, idx, -5.0, 0.0, 1.5, 0.6, 0);
    add_pond(v, idx, 5.0, 0.0, 1.5, 0.6, 1);
    std::vector<WaterLook> looks(2);
    b.voxels->set_water(v, idx, looks);
    b.step();
    const u32 both = b.voxels->stats().built;
    GIANT_CHECK(b.voxels->water_bodies() == 2 && both > 0);
    // The second raised: only the bricks under it (both levels) again.
    for (usize i = 4; i < 8; ++i) v[i].position.y = 0.9;
    b.voxels->set_water(v, idx, looks);
    b.step();
    const u32 one = b.voxels->stats().built;
    GIANT_CHECK(one > 0 && one < both);
    u32 packed = 0;
    GIANT_CHECK(b.voxel_at({-5.0, 0.6, 0.0}, packed) && voxel::water_voxel(packed));
    GIANT_CHECK(b.voxel_at({5.0, 0.9, 0.0}, packed) && voxel::water_voxel(packed));
    // Water off (none passed): every water brick goes.
    b.voxels->set_water({}, {}, {});
    b.step();
    GIANT_CHECK(b.voxels->water_bodies() == 0 && b.voxels->stats().bricks == 0);
}

GIANT_TEST("voxel scene: water bricks that waited for room in the pool come back") {
    Bench b(3); // the cube's four bricks fill it
    GIANT_CHECK(b.voxels->init());
    std::vector<WaterVertex> v;
    std::vector<u32> idx;
    add_pond(v, idx, 1.0, 1.0, 0.9, 0.6, 0); // (in one brick a level)
    std::vector<WaterLook> looks(1);
    Instance cube;
    cube.mesh = 0;
    cube.position = {5.0, 4.0, 5.0};
    b.instances = {cube};
    b.step();
    b.voxels->set_water(v, idx, looks);
    for (int i = 0; i < 5; ++i) b.step();
    GIANT_CHECK(b.voxels->stats().missing > 0);
    b.instances.clear(); // room again
    for (int i = 0; i < 10; ++i) b.step();
    GIANT_CHECK(b.voxels->stats().missing == 0);
    int holes = 0;
    for (double x = 0.2; x < 2.0; x += 0.5) {
        for (double z = 0.2; z < 2.0; z += 0.5) {
            u32 p = 0;
            holes += b.voxel_at({x, 0.6, z}, p) && voxel::water_voxel(p) ? 0 : 1;
        }
    }
    GIANT_CHECK(holes == 0);
}

GIANT_TEST("voxel scene: water comes into view with the window, and goes if removed while away") {
    Bench b;
    GIANT_CHECK(b.voxels->init());
    std::vector<WaterVertex> v;
    std::vector<u32> idx;
    add_pond(v, idx, 0.0, 0.0, 3.0, 0.6, 0);
    std::vector<WaterLook> looks(1);
    b.camera = {500.0, 1.0, 0.0};
    b.voxels->set_water(v, idx, looks);
    for (int i = 0; i < 3; ++i) b.step();
    b.camera = {0.0, 1.0, 0.0};
    for (int i = 0; i < 3; ++i) b.step();
    int holes = 0;
    for (double x = -2.9; x < 3.0; x += 1.0) {
        for (double z = -2.9; z < 3.0; z += 1.0) {
            u32 p = 0;
            holes += b.voxel_at({x, 0.6, z}, p) && voxel::water_voxel(p) ? 0 : 1;
        }
    }
    GIANT_CHECK(holes == 0);
    b.camera = {500.0, 1.0, 0.0};
    b.voxels->set_water({}, {}, {});
    for (int i = 0; i < 3; ++i) b.step();
    b.camera = {0.0, 1.0, 0.0};
    for (int i = 0; i < 3; ++i) b.step();
    GIANT_CHECK(b.voxels->stats().bricks == 0);
}

GIANT_TEST("voxel scene: a lake of thousands of slivers is built a few at a time, whole in the end") {
    // A fan of 2000 slivers round a point: a round lake 12 m across at 0.6 m.
    std::vector<WaterVertex> v(1);
    v[0].position = {0.0, 0.6, 0.0};
    constexpr u32 k_slivers = 2000;
    for (u32 i = 0; i < k_slivers; ++i) {
        const double a = 6.283185307179586 * static_cast<double>(i) / k_slivers;
        WaterVertex w;
        w.position = {6.0 * std::cos(a), 0.6, 6.0 * std::sin(a)};
        v.push_back(w);
    }
    std::vector<u32> idx;
    for (u32 i = 0; i < k_slivers; ++i) {
        idx.insert(idx.end(), {0u, 1u + i, 1u + (i + 1) % k_slivers});
    }
    // Twice: still, and with a pond far away (out of view) raised every frame meanwhile.
    for (const bool busy : {false, true}) {
        Bench b;
        GIANT_CHECK(b.voxels->init());
        std::vector<WaterLook> looks(2);
        int frames = 0;
        // Work spread over frames: no frame builds all of it. (Not "some frame built nothing while
        // bricks waited": the workers of a fast machine finish some every frame.)
        u32 built = 0;
        u32 most = 0;
        for (; frames < 20000; ++frames) {
            std::vector<WaterVertex> all = v;
            std::vector<u32> all_idx = idx;
            if (busy) {
                add_pond(all, all_idx, 1000.0, 0.0, 2.0, 0.01 * frames, 1);
            }
            b.voxels->set_water(all, all_idx, looks);
            b.step(0.05f); // a sliver of a millisecond: a few looks at the clock each frame
            built += b.voxels->stats().built;
            most = std::max(most, b.voxels->stats().built);
            if (b.voxels->stats().pending == 0 && frames > 0) {
                break;
            }
        }
        GIANT_CHECK(frames < 20000);
        GIANT_CHECK(built > 8 && most * 2 <= built);
        u32 packed = 0;
        GIANT_CHECK(b.voxel_at({0.1, 0.6, 0.1}, packed) && voxel::water_voxel(packed));
        GIANT_CHECK(b.voxel_at({-4.0, 0.6, 3.0}, packed) && voxel::water_voxel(packed));
    }
}

GIANT_TEST("index set: ranges in and out, counted once, found in order") {
    IndexSet set;
    GIANT_CHECK(set.empty() && set.next(0) == IndexSet::k_none && !set.has(5));
    set.add_range(60, 70); // across two words
    set.add_range(64, 200); // overlapping: each index once
    set.add(3);
    set.add(3);
    set.add_range(9, 9); // none
    GIANT_CHECK(set.count() == 141);
    GIANT_CHECK(set.has(3) && set.has(60) && set.has(199) && !set.has(200) && !set.has(59) && !set.has(100000));
    GIANT_CHECK(set.next(0) == 3 && set.next(4) == 60 && set.next(199) == 199 && set.next(200) == IndexSet::k_none);
    set.remove(60);
    set.remove(60);
    set.remove(100000);
    GIANT_CHECK(set.count() == 140 && set.next(4) == 61);
    set.keep_below(130); // mid-word
    GIANT_CHECK(set.count() == 70 && set.has(129) && !set.has(130) && set.next(130) == IndexSet::k_none);
    set.keep_below(64); // on a word's edge
    GIANT_CHECK(set.count() == 4 && set.has(63) && !set.has(64));
    set.add_range(0, 64); // a whole word
    GIANT_CHECK(set.count() == 64);
    set.clear();
    GIANT_CHECK(set.empty() && set.next(0) == IndexSet::k_none);
}

namespace {

// `count` small cubes in rows from x = -6, 0.13 m apart, 90 a row.
void add_cubes(std::vector<Instance>& instances, u32 count, double y, MeshId mesh = 0) {
    const u32 from = static_cast<u32>(instances.size());
    for (u32 i = 0; i < count; ++i) {
        Instance cube;
        cube.mesh = mesh;
        cube.scale = {0.05f, 0.05f, 0.05f};
        const u32 k = from + i;
        cube.position = {static_cast<double>(k % 90) * 0.13 - 6.0, y, static_cast<double>((k / 90) % 90) * 0.13 - 6.0};
        instances.push_back(cube);
    }
}

CellRange cell_of(u32 first, u32 count, u64 version) {
    CellRange c;
    c.first = first;
    c.count = count;
    c.version = version;
    return c;
}

} // namespace

// A cell arriving with thousands of instances (others than were there: here
// all new) is taken in whole, a share a frame, its bricks built as one region
// (VoxelScene::Bulk), not looked at one by one; a cell another version with
// most of it as it was is looked at, one by one: what may have changed is owed
// a look, and each frame takes its share (1,024 looks at least, or 64 that did
// differ, then while its quarter of the budget lasts).
GIANT_TEST("voxel scene: a cell's thousands of instances are taken in a share a frame") {
    Bench b(4096, 0); // (no spare workers, whatever the machine: shares of 256)
    GIANT_CHECK(b.voxels->init());
    add_cubes(b.instances, 100, 0.6);
    b.cells = {cell_of(0, 100, 1)};
    b.step();
    for (int i = 0; i < 200 && b.voxels->stats().pending > 0; ++i) b.step();
    GIANT_CHECK(b.voxels->stats().pending == 0 && b.voxels->stats().owed == 0);
    const u32 rebuilds = b.voxels->stats().rebuilds;
    // Nothing changed: nothing looked at.
    b.step(0.0f);
    GIANT_CHECK(b.voxels->stats().looks == 0);

    add_cubes(b.instances, 5000, 0.6);
    b.cells.push_back(cell_of(100, 5000, 1));
    b.step(0.0f); // (no time at all: the least a frame takes)
    GIANT_CHECK(b.voxels->stats().looks == 0 && b.voxels->stats().owed == 0); // none looked at one by one
    GIANT_CHECK(b.voxels->stats().bulk == 5000 - 256); // a share taken in
    GIANT_CHECK(b.voxels->stats().pending >= 5000); // (changed until their bricks' jobs are made: a loading screen waits)
    // One still waiting moves meanwhile (its cell is another version, most of it not taken in
    // yet: others still): taken in where it is, the cell again once this pass is done.
    b.instances[5099].position = {5.0, 3.0, 5.0};
    b.cells[1].version = 2;
    b.step(0.0f);
    GIANT_CHECK(b.voxels->stats().looks == 0 && b.voxels->stats().owed == 0);
    GIANT_CHECK(b.voxels->stats().bulk == 5000); // (the same instances, counted once)
    int frames = 0;
    for (; frames < 200 && b.voxels->stats().bulk > 0; ++frames) b.step(0.0f);
    GIANT_CHECK(frames == 38); // the rest of the first pass (18 shares) and all of the second (20)
    GIANT_CHECK(b.voxels->stats().owed == 0);
    // The cell is another version with nothing in it changed: looked at, 1,024 a frame, none taken in.
    b.cells[1].version = 3;
    b.step(0.0f);
    GIANT_CHECK(b.voxels->stats().looks == 1024 && b.voxels->stats().owed == 5000 - 1024);
    b.step(1000.0f); // with time: far more than the least (all the rest, 16 looks at least past it)
    GIANT_CHECK(b.voxels->stats().looks >= 1040 || b.voxels->stats().owed == 0);
    for (int i = 0; i < 100 && b.voxels->stats().owed > 0; ++i) b.step(1000.0f);
    GIANT_CHECK(b.voxels->stats().owed == 0);
    for (int i = 0; i < 2000 && b.voxels->stats().pending > 0; ++i) b.step();
    GIANT_CHECK(b.voxels->stats().pending == 0);
    GIANT_CHECK(b.voxels->stats().rebuilds == rebuilds); // by region: never every window again
    GIANT_CHECK(b.voxels->probe(0, {5.0, 3.0, 5.0}) == VoxelProbe::solid);
    GIANT_CHECK(b.voxels->probe(0, b.instances[100].position) == VoxelProbe::solid);
    GIANT_CHECK(b.voxels->probe(0, b.instances[5098].position) == VoxelProbe::solid);
    // Every one moves in a frame: the big cell (all of it others now) taken in whole, as one
    // region where it was and one where it is, not one by one (nor every window built again).
    for (Instance& in : b.instances) in.position.y += 1.0;
    b.cells[0].version = 9;
    b.cells[1].version = 9;
    b.step(1000.0f);
    for (int i = 0; i < 100 && (b.voxels->stats().owed > 0 || b.voxels->stats().bulk > 0); ++i) b.step(1000.0f);
    GIANT_CHECK(b.voxels->stats().owed == 0 && b.voxels->stats().bulk == 0);
    GIANT_CHECK(b.voxels->stats().rebuilds == rebuilds);
    for (int i = 0; i < 2000 && b.voxels->stats().pending > 0; ++i) b.step();
    GIANT_CHECK(b.voxels->probe(0, {5.0, 4.0, 5.0}) == VoxelProbe::solid);
    GIANT_CHECK(b.voxels->probe(0, {5.0, 3.0, 5.0}) == VoxelProbe::empty);
}

// Streaming hands a cell's place in the list on: the trees of a cell that went
// become holes (instances of no mesh), and a cell that came later fills them.
// Each is a big cell of others, taken in whole: no look one by one, no window
// built again, the bricks where they were emptied and those where they are built.
GIANT_TEST("voxel scene: a streamed cell's place handed on is taken in whole") {
    // Without spare workers, and with two sharing the copying.
    for (const u32 more : {0u, 2u}) {
        Bench b(4096, more);
        GIANT_CHECK(b.voxels->init());
        add_cubes(b.instances, 3000, 0.6);
        b.cells = {cell_of(0, 3000, 1)};
        b.step();
        for (int i = 0; i < 2000 && b.voxels->stats().pending > 0; ++i) b.step();
        GIANT_CHECK(b.voxels->stats().pending == 0);
        const DVec3 first_spot = b.instances[1500].position;
        GIANT_CHECK(b.voxels->probe(0, first_spot) == VoxelProbe::solid);
        const u32 rebuilds = b.voxels->stats().rebuilds;
        const auto settle = [&b] {
            bool by_one = false;
            for (int i = 0; i < 2000 && b.voxels->stats().pending > 0; ++i) {
                b.step(0.0f); // (the least a frame takes: a share at a time)
                by_one = by_one || b.voxels->stats().looks > 0 || b.voxels->stats().owed > 0;
            }
            return !by_one && b.voxels->stats().pending == 0 && b.voxels->stats().bulk == 0;
        };
        // The cell went: holes.
        Instance hole;
        hole.mesh = k_no_mesh;
        std::fill(b.instances.begin(), b.instances.end(), hole);
        b.cells = {cell_of(0, 3000, 2)};
        b.step(0.0f);
        GIANT_CHECK(b.voxels->stats().bulk > 0 && b.voxels->stats().owed == 0);
        GIANT_CHECK(settle());
        GIANT_CHECK(b.voxels->probe(0, first_spot) == VoxelProbe::empty);
        // Another came in its place, three metres up.
        b.instances.clear();
        add_cubes(b.instances, 3000, 3.6);
        b.cells = {cell_of(0, 3000, 3)};
        b.step(0.0f);
        GIANT_CHECK(settle());
        GIANT_CHECK(b.voxels->probe(0, b.instances[1500].position) == VoxelProbe::solid);
        GIANT_CHECK(b.voxels->probe(0, first_spot) == VoxelProbe::empty);
        GIANT_CHECK(b.voxels->stats().rebuilds == rebuilds);
        // The same trees as another version (a cell placed again as it was): looked at one by one, as
        // before, and nothing built.
        b.cells = {cell_of(0, 3000, 4)};
        b.step(0.0f);
        GIANT_CHECK(b.voxels->stats().bulk == 0 && b.voxels->stats().looks == 1024);
        for (int i = 0; i < 100 && b.voxels->stats().owed > 0; ++i) b.step();
        // The cell moves while it is being taken in, and is then split in two other cells over
        // the same places: every instance is taken in as it is in the end, none waits for ever.
        for (Instance& in : b.instances) in.position.y += 1.0; // (4.6)
        b.cells = {cell_of(0, 3000, 5)};
        b.step(0.0f);
        GIANT_CHECK(b.voxels->stats().bulk > 0);
        for (Instance& in : b.instances) in.position.y += 1.0; // (5.6)
        b.cells = {cell_of(0, 1000, 6), cell_of(1000, 2000, 7)};
        b.step(0.0f);
        GIANT_CHECK(settle());
        GIANT_CHECK(b.voxels->probe(0, b.instances[1500].position) == VoxelProbe::solid);
        GIANT_CHECK(b.voxels->probe(0, b.instances[500].position) == VoxelProbe::solid);
        GIANT_CHECK(b.voxels->probe(0, b.instances[1500].position - DVec3{0.0, 1.0, 0.0}) == VoxelProbe::empty);
    }
}

// The looks go round from where the last frame's stopped, and the list may
// shrink and grow between: the looks start over then, and new instances are
// taken in whatever they compare as, so none is passed over, even one that
// is all defaults (as a copy of nothing is, were the copies to grow past it).
GIANT_TEST("voxel scene: an instance the copies grew past is still taken in") {
    Bench b(4096);
    GIANT_CHECK(b.voxels->init());
    add_cubes(b.instances, 1200, 0.6);
    b.cells = {cell_of(0, 1200, 1)};
    b.materials = {Material{{0.0f, 0.0f, 0.0f}}}; // black: a default instance compares as a copy of nothing does
    b.step();
    for (int i = 0; i < 500 && b.voxels->stats().pending > 0; ++i) b.step();
    // Looked at part of the way (nothing differs), so the next looks start at 1024.
    b.cells[0].version = 2;
    b.step(0.0f);
    GIANT_CHECK(b.voxels->stats().looks == 1024 && b.voxels->stats().owed == 176);
    // The list shrinks to 500, then grows to 1500 with default instances (unit cubes of mesh 0 at the origin).
    b.instances.resize(500);
    b.cells = {cell_of(0, 500, 3)};
    b.step(0.0f);
    GIANT_CHECK(b.voxels->stats().owed == 0);
    for (int i = 0; i < 1000; ++i) {
        Instance cube;
        cube.mesh = 0;
        b.instances.push_back(cube);
    }
    b.instances[700].position = {3.0, 4.0, 3.0};
    b.instances[1400].position = {-3.0, 4.0, -3.0};
    b.cells.push_back(cell_of(500, 1000, 1));
    for (int i = 0; i < 100 && b.voxels->stats().owed > 0; ++i) b.step(0.0f);
    GIANT_CHECK(b.voxels->stats().owed == 0);
    for (int i = 0; i < 2000 && b.voxels->stats().pending > 0; ++i) b.step();
    GIANT_CHECK(b.voxels->stats().pending == 0);
    // A unit cube's faces: at the origin (the defaults), and the two placed.
    GIANT_CHECK(b.voxels->probe(0, {0.5, 0.2, 0.2}) == VoxelProbe::solid);
    GIANT_CHECK(b.voxels->probe(0, {3.5, 4.2, 3.2}) == VoxelProbe::solid);
    GIANT_CHECK(b.voxels->probe(0, {-2.5, 4.2, -2.8}) == VoxelProbe::solid);
}

// A material row that looks different (its texture came) changes no cell:
// the instances using it are owed a look all the same, a share a frame.
GIANT_TEST("voxel scene: a material's new look reaches its instances a share a frame") {
    Bench b(4096);
    GIANT_CHECK(b.voxels->init());
    add_cubes(b.instances, 300, 0.6);
    for (u32 i = 0; i < 300; ++i) b.instances[i].material = i < 200 ? 1u : 0u;
    b.cells = {cell_of(0, 300, 1)};
    Material white{{1.0f, 1.0f, 1.0f}};
    b.materials = {white, white};
    b.step();
    for (int i = 0; i < 500 && b.voxels->stats().pending > 0; ++i) b.step();
    b.step(0.0f);
    GIANT_CHECK(b.voxels->stats().looks == 0);
    b.materials[1].base_color = {0.1f, 0.8f, 0.1f};
    b.step(0.0f);
    GIANT_CHECK(b.voxels->stats().looks == 64 && b.voxels->stats().owed == 200 - 64); // only its users
    for (int i = 0; i < 2000 && b.voxels->stats().pending > 0; ++i) b.step(0.0f);
    GIANT_CHECK(b.voxels->stats().pending == 0);
    u32 packed = 0;
    GIANT_CHECK(b.voxel_at(b.instances[0].position, packed));
    GIANT_CHECK(voxel::unpack_color(packed).y > 0.6f && voxel::unpack_color(packed).x < 0.3f); // green
    GIANT_CHECK(b.voxel_at(b.instances[299].position, packed));
    GIANT_CHECK(voxel::unpack_color(packed).x > 0.8f); // white still
}

// The looks go round from where the last frame's stopped: a cell early in
// the list changing every frame cannot keep a later one waiting for ever.
GIANT_TEST("voxel scene: a cell changing every frame does not starve the ones after it") {
    Bench b(4096);
    GIANT_CHECK(b.voxels->init());
    add_cubes(b.instances, 1000, 0.6);
    b.instances.push_back(Instance{});
    b.instances.back().mesh = 0;
    b.instances.back().scale = {0.05f, 0.05f, 0.05f};
    b.instances.back().position = {4.0, 3.0, 4.0};
    b.cells = {cell_of(0, 1000, 1), cell_of(1000, 1, 1)};
    b.step();
    for (int i = 0; i < 500 && b.voxels->stats().pending > 0; ++i) b.step();
    GIANT_CHECK(b.voxels->probe(0, {4.0, 3.0, 4.0}) == VoxelProbe::solid);
    // The first cell is another version every frame from now on, and the last one's instance moves once.
    b.instances[1000].position = {-4.0, 3.0, -4.0};
    b.cells[1].version = 2;
    // (1,001 owed at most and 1,024 looks a frame: with the first cell alone looked at first each frame,
    // from index 0, the last one's turn would never come at 256 looks a frame; here it is the frame's.)
    bool there = false;
    for (int f = 0; f < 3000 && !there; ++f) {
        b.cells[0].version = static_cast<u64>(10 + f);
        b.instances[static_cast<usize>(f % 1000)].position.y += 0.001;
        b.step(0.0f);
        there = b.voxels->probe(0, {-4.0, 3.0, -4.0}) == VoxelProbe::solid;
    }
    GIANT_CHECK(there); // while the first cell still changes
    for (int i = 0; i < 2000 && b.voxels->stats().pending > 0; ++i) b.step();
    GIANT_CHECK(b.voxels->probe(0, {4.0, 3.0, 4.0}) == VoxelProbe::empty);
}

// A mesh that comes after its instances changes none of them: every one
// using it is taken in all the same, a share a frame.
GIANT_TEST("voxel scene: a mesh that comes late is taken in for its instances a share a frame") {
    Bench b(4096);
    GIANT_CHECK(b.voxels->init());
    add_cubes(b.instances, 1000, 0.6, 1); // mesh 1: not there yet
    b.cells = {cell_of(0, 1000, 1)};
    b.step();
    for (int i = 0; i < 500 && b.voxels->stats().pending > 0; ++i) b.step();
    GIANT_CHECK(b.voxels->stats().pending == 0);
    GIANT_CHECK(b.voxels->probe(0, b.instances[999].position) == VoxelProbe::empty);
    b.held = std::make_shared<const geometry::ClusterMesh>(geometry::build_clusters(geometry::make_cube()));
    ++b.version;
    b.step(0.0f);
    GIANT_CHECK(b.voxels->stats().looks == 64 && b.voxels->stats().owed == 1000 - 64);
    // The list shrinks by a run while some wait: nothing is lost (every one is copied again).
    b.instances.erase(b.instances.begin() + 10, b.instances.begin() + 20);
    b.cells = {cell_of(0, 990, 2)};
    b.step(0.0f);
    GIANT_CHECK(b.voxels->stats().owed == 0);
    for (int i = 0; i < 2000 && b.voxels->stats().pending > 0; ++i) b.step();
    GIANT_CHECK(b.voxels->stats().pending == 0);
    GIANT_CHECK(b.voxels->probe(0, b.instances[0].position) == VoxelProbe::solid);
    GIANT_CHECK(b.voxels->probe(0, b.instances[989].position) == VoxelProbe::solid);
}

// Meshes that went (or came) leave their instances owed a look, over many
// frames: the meshes themselves are looked up at once all the same, so that
// no worker meets one never looked up over a brick meanwhile (it would hand
// the brick back for the main thread to look the meshes up, and after two
// such the main thread begins the brick itself, all in one frame).
GIANT_TEST("voxel scene: meshes that went are looked up before the workers meet them") {
    Bench b(4096);
    GIANT_CHECK(b.voxels->init());
    b.cubes_below = 602;
    add_cubes(b.instances, 600, 0.6);
    for (u32 i = 0; i < 600; ++i) b.instances[i].mesh = 2 + i; // each a mesh of its own, as terrain tiles are
    add_cubes(b.instances, 1, 0.6);
    b.cells = {cell_of(0, 600, 1), cell_of(600, 1, 1)};
    b.step();
    for (int i = 0; i < 2000 && b.voxels->stats().pending > 0; ++i) b.step();
    GIANT_CHECK(b.voxels->stats().pending == 0);
    const u64 sent_back = b.voxels->sent_back_to_workers();
    const u64 begun = b.voxels->begun_on_main_thread();
    // Every one of the meshes goes (their instances are as they were: the cell says nothing). The
    // bricks over them are built again as the first of them are taken in, with the rest still
    // waiting their looks (and one more instance changes each frame). (Without the look-up at
    // once this fails here: bricks are sent back to the workers.)
    b.cubes_below = 0;
    for (MeshId id = 2; id < 602; ++id) b.voxels->forget_mesh(id);
    ++b.version;
    for (int f = 0; f < 12; ++f) {
        b.instances[600].position.y += 0.01;
        b.cells[1].version = static_cast<u64>(2 + f);
        b.step(0.0f);
        if (f == 0) GIANT_CHECK(b.voxels->stats().owed >= 600 - 64);
    }
    for (int i = 0; i < 4000 && b.voxels->stats().pending > 0; ++i) b.step(0.0f);
    GIANT_CHECK(b.voxels->stats().pending == 0);
    GIANT_CHECK(b.voxels->sent_back_to_workers() == sent_back);
    GIANT_CHECK(b.voxels->begun_on_main_thread() == begun);
    GIANT_CHECK(b.voxels->probe(0, b.instances[0].position) == VoxelProbe::empty); // gone with its mesh
    GIANT_CHECK(b.voxels->probe(0, b.instances[600].position) == VoxelProbe::solid);
}

namespace {
// A far tile wholly covered by a wood `height` high over ground at `ground`.
FarTile wood(i32 x, i32 z, float ground, float height, float cover = 1.0f) {
    FarTile t;
    t.key = {x, z};
    for (FarTileColumn& c : t.columns) {
        c.ground = ground;
        c.height = height;
        c.color = {0.1f, 0.5f, 0.1f};
        c.cover = cover;
    }
    return t;
}
} // namespace

GIANT_TEST("voxel scene: far tiles become stand-in voxels with no instance, rebuilt when they change, gone when they go") {
    Bench b(1024, VoxelScene::k_auto, 2.0f); // (bricks of 16 m and 32 m: level 0 reaches 64 m each way)
    GIANT_CHECK(b.voxels->init());
    // A wood 12 m high on the tile [0, 64) x [0, 64), its ground at 2 m: no instance anywhere.
    const FarTile one = wood(0, 0, 2.0f, 12.0f);
    GIANT_CHECK(b.voxels->set_far_tiles({&one, 1}, {}) == 0 && b.voxels->far_tiles() == 1);
    b.step();
    GIANT_CHECK(b.voxels->stats().pending == 0 && b.voxels->stats().bricks > 0 && b.voxels->most_blocks_in_a_brick() > 0);
    u32 packed = 0;
    GIANT_CHECK(b.voxel_at({20.0, 8.0, 30.0}, packed) && !voxel::water_voxel(packed));
    // Its colour taken darker (its crowns' sides and shade, lost in one flat top), by a shade that
    // changes slowly from place to place: the column's (8 m squares; this one's middle is (20, 28)).
    const float green = 0.5f * far_canopy_shade(20.0, 28.0);
    GIANT_CHECK(far_canopy_shade(20.0, 28.0) < 0.97f); // (darker: its colour was 0.5)
    GIANT_CHECK(std::fabs(far_canopy_shade(20.0, 28.0) - far_canopy_shade(28.0, 28.0)) < 0.03f); // (no square shows)
    GIANT_CHECK(std::fabs(voxel::unpack_color(packed).y - green) < 0.03f && voxel::unpack_normal(packed).y > 0.9f);
    GIANT_CHECK(!b.voxel_at({20.0, 30.0, 30.0}, packed) && !b.voxel_at({-20.0, 8.0, 30.0}, packed) && !b.voxel_at({20.0, 8.0, 80.0}, packed));
    // Every level that holds it shows it, each as a stand-in.
    u32 levels_with = 0;
    for (u32 level = 0; level < b.voxels->levels(); ++level) {
        if (b.voxels->probe(level, {20.0, 8.0, 30.0}) == VoxelProbe::solid) ++levels_with;
    }
    GIANT_CHECK(levels_with == 2);
    // The same tile again: built again all the same (the caller sends only what changed); a taller one fills higher.
    const FarTile taller = wood(0, 0, 2.0f, 40.0f);
    b.voxels->set_far_tiles({&taller, 1}, {});
    b.step();
    GIANT_CHECK(b.voxels->far_tiles() == 1 && b.voxel_at({20.0, 30.0, 30.0}, packed));
    // A second tile beside it, and the first removed: only the second's voxels stay.
    const FarTile two = wood(-1, 0, 2.0f, 12.0f);
    const FarTileKey first{0, 0};
    b.voxels->set_far_tiles({&two, 1}, {&first, 1});
    b.step();
    GIANT_CHECK(b.voxels->far_tiles() == 1 && !b.voxel_at({20.0, 8.0, 30.0}, packed) && b.voxel_at({-40.0, 8.0, 30.0}, packed));
    // A tile with nothing standing on it removes the one held; columns that cannot be are none.
    FarTile bare = wood(-1, 0, 2.0f, 0.0f);
    bare.columns[3].height = std::numeric_limits<float>::quiet_NaN();
    bare.columns[4].ground = std::numeric_limits<float>::infinity();
    bare.columns[4].height = 5.0f;
    b.voxels->set_far_tiles({&bare, 1}, {});
    b.step();
    GIANT_CHECK(b.voxels->far_tiles() == 0 && b.voxels->stats().bricks == 0);
    // A thin wood: every voxel, keeping its share of crowns (the march's gaps: no pale blocks).
    const FarTile thin = wood(0, 0, 2.0f, 12.0f, 0.2f);
    b.voxels->set_far_tiles({&thin, 1}, {});
    b.step();
    for (int k = 0; k < 64; ++k) {
        GIANT_CHECK(b.voxel_at({0.5 + k, 8.0, 0.5 + (k * 7) % 64}, packed) && voxel::cut_keep(packed) == 0.5f);
    }
    // Thinner still: some voxels, not all, the same ones each time, keeping a quarter.
    const FarTile thinner = wood(0, 0, 2.0f, 12.0f, 0.04f);
    b.voxels->set_far_tiles({&thinner, 1}, {});
    b.step();
    u32 filled = 0;
    std::vector<u8> which;
    for (int k = 0; k < 64; ++k) {
        const bool at = b.voxel_at({0.5 + k, 8.0, 0.5 + (k * 7) % 64}, packed);
        which.push_back(at ? 1 : 0);
        filled += at ? 1u : 0u;
        GIANT_CHECK(!at || voxel::cut_keep(packed) == 0.25f);
    }
    GIANT_CHECK(filled > 4 && filled < 60);
    b.voxels->clear_far_tiles();
    b.step();
    GIANT_CHECK(b.voxels->far_tiles() == 0 && b.voxels->stats().bricks == 0);
    b.voxels->set_far_tiles({&thinner, 1}, {});
    b.step();
    for (int k = 0; k < 64; ++k) {
        GIANT_CHECK((which[static_cast<usize>(k)] != 0) == b.voxel_at({0.5 + k, 8.0, 0.5 + (k * 7) % 64}, packed));
    }
    // Under an instance's own voxels the wood still shows (a far wood stays green over its ground).
    Instance cube;
    cube.mesh = 0;
    cube.position = {20.0, 8.0, 30.0};
    b.instances = {cube};
    b.voxels->set_far_tiles({&one, 1}, {});
    b.step();
    GIANT_CHECK(b.voxel_at({20.0, 8.4, 30.0}, packed) && std::fabs(voxel::unpack_color(packed).y - green) < 0.03f);
}

GIANT_TEST("voxel scene: a frame with the time for it takes in every waiting change, not a queue's worth") {
    // 196 cubes a region (64 m) apart inside the windows (voxels of 16 m: 1 km across), each changed
    // in one frame: 196 regions, a job a level each.
    Bench b(4096, VoxelScene::k_auto, 16.0f);
    GIANT_CHECK(b.voxels->init());
    for (int i = 0; i < 196; ++i) {
        Instance cube;
        cube.mesh = 0;
        cube.position = {static_cast<double>(i % 14 - 7) * 64.0 + 33.0, 1.1, static_cast<double>(i / 14 - 7) * 64.0 + 33.0};
        b.instances.push_back(cube);
    }
    for (int i = 0; i < 400 && (i == 0 || b.voxels->stats().pending > 0); ++i) b.step();
    GIANT_CHECK(b.voxels->stats().pending == 0);
    const u32 rebuilds = b.voxels->stats().rebuilds;
    for (Instance& cube : b.instances) cube.position.y += 0.5;
    ++b.version;
    // One frame of a loading screen's budget: all of them looked at and their bricks marked (which
    // wait to be built).
    b.step(1000.0f);
    GIANT_CHECK(b.voxels->stats().rebuilds == rebuilds); // (taken in as changes, not as a world made anew)
    GIANT_CHECK(b.voxels->stats().changes == 0);
    for (int i = 0; i < 400 && b.voxels->stats().pending > 0; ++i) b.step();
    GIANT_CHECK(b.voxels->stats().pending == 0);
    GIANT_CHECK(b.voxels->stats().bricks > 0); // (the cube by the camera, where it now is)
}

GIANT_TEST("voxel scene: far tiles are kept by group, and a voxel as wide as a tile takes each as one block") {
    Bench b(1024, VoxelScene::k_auto, 64.0f); // (voxels of 64 m and 128 m: a tile is one voxel of level 0)
    GIANT_CHECK(b.voxels->init());
    // Woods on every tile from -10 to 10 each way but (3, 3), over nine groups, on both sides of 0
    // (20 m woods from 2 m: in each 64 m voxel a slab cut at their top, 0 m to 24 m).
    std::vector<FarTile> tiles;
    for (i32 z = -10; z <= 10; ++z) {
        for (i32 x = -10; x <= 10; ++x) {
            if (x != 3 || z != 3) tiles.push_back(wood(x, z, 2.0f, 20.0f));
        }
    }
    GIANT_CHECK(b.voxels->set_far_tiles(tiles, {}) == 0 && b.voxels->far_tiles() == 440);
    settle(b);
    const auto at = [&](i32 x, i32 z) { return b.voxels->probe(0, {x * 64.0 + 32.0, 20.0, z * 64.0 + 32.0}) == VoxelProbe::solid; };
    GIANT_CHECK(b.voxels->stats().pending == 0 && at(0, 0) && at(-10, -10) && at(10, -9) && at(-1, 7) && at(-8, -1) && !at(3, 3) &&
                !at(11, 0) && !at(-11, -11));
    u32 packed = 0;
    GIANT_CHECK(b.voxel_at({-300.0, 20.0, -300.0}, packed) &&
                std::fabs(voxel::unpack_color(packed).y - 0.5f * far_canopy_shade(-288.0, -288.0)) < 0.03f); // (the tile's middle)
    GIANT_CHECK(voxel::cut_voxel(packed) && voxel::cut_bottom(packed) == 0.0f && voxel::cut_top(packed) == 6.0f / 16.0f);
    // One brick's tiles are one block each (never their 64 columns).
    GIANT_CHECK(b.voxels->most_blocks_in_a_brick() <= 64 * 4);
    // A whole group goes (tiles 0 to 7 each way), and one tile of another: only those.
    std::vector<FarTileKey> gone;
    for (i32 z = 0; z < 8; ++z) {
        for (i32 x = 0; x < 8; ++x) {
            if (x != 3 || z != 3) gone.push_back({x, z});
        }
    }
    gone.push_back({-1, -1});
    gone.push_back({40, 40}); // (not held: nothing)
    b.voxels->set_far_tiles({}, gone);
    settle(b);
    GIANT_CHECK(b.voxels->far_tiles() == 440 - 64 && !at(0, 0) && !at(7, 7) && !at(-1, -1) && at(8, 7) && at(-2, -1) && at(-9, -9));
    // Put back while the rest stay; then all cleared.
    const FarTile back = wood(-1, -1, 2.0f, 70.0f);
    b.voxels->set_far_tiles({&back, 1}, {});
    settle(b);
    GIANT_CHECK(b.voxels->far_tiles() == 440 - 63 && at(-1, -1) && !at(0, 0));
    b.voxels->clear_far_tiles();
    settle(b);
    GIANT_CHECK(b.voxels->far_tiles() == 0 && b.voxels->stats().bricks == 0 && !at(-9, -9));
}

// Stress: a fast flight over a field of thousands of instances of hundreds of meshes, with dozens
// of those meshes forgotten (with no word: as streaming drops and re-adds them) every frame, at
// play's budget, so the workers keep meeting meshes never looked up. The main thread begins
// none of them itself; bricks built without some of their instances are built again whole; and once the flight stops the world is the one a scene that
// never forgot a mesh builds.
GIANT_TEST("voxel scene: stress: meshes forgotten every frame of a fast flight never fall to the main thread") {
    constexpr u32 k_meshes = 400;
    const auto field = [](std::vector<Instance>& instances) {
        for (u32 i = 0; i < 6000; ++i) {
            Instance cube;
            cube.mesh = 2 + i % k_meshes;
            const float s = 0.3f + 0.2f * static_cast<float>(i % 7);
            cube.scale = {s, s * 1.5f, s};
            cube.position = {static_cast<double>(i % 300) * 0.4 - 10.0, 0.4 * static_cast<double>(i % 5),
                             static_cast<double>(i / 300) * 0.8 - 8.0};
            instances.push_back(cube);
        }
    };
    Bench a(4096);
    Bench b(4096);
    for (Bench* bench : {&a, &b}) {
        GIANT_CHECK(bench->voxels->init());
        bench->cubes_below = 2 + k_meshes;
        field(bench->instances);
    }
    u64 rng = 12345;
    const auto next = [&rng] {
        rng = rng * 6364136223846793005ull + 1442695040888963407ull;
        return static_cast<u32>(rng >> 33);
    };
    u32 most_begun = 0;
    u64 partial = 0;
    // 120 m along x at 0.5 m a frame (90 m/s at 180 frames a second), out and back.
    for (int frame = 0; frame < 480; ++frame) {
        const double t = frame < 240 ? frame * 0.5 : (480 - frame) * 0.5;
        a.camera = {t - 10.0, 1.0, 0.0};
        for (int k = 0; k < 40; ++k) a.voxels->forget_mesh(2 + next() % k_meshes);
        a.step(0.5f);
        most_begun = std::max(most_begun, a.voxels->stats().begun_here);
        partial += a.voxels->stats().partial;
    }
    for (int i = 0; i < 40000 && (i < 2 || a.voxels->stats().pending > 0); ++i) {
        a.step(0.5f);
        partial += a.voxels->stats().partial;
    }
    GIANT_CHECK(partial == a.voxels->built_without_unknown_meshes()); // (each frame's, for game_gate)
    GIANT_CHECK(a.voxels->stats().pending == 0);
    GIANT_CHECK(most_begun == 0 && a.voxels->begun_on_main_thread() == 0);
    GIANT_CHECK(a.voxels->sent_back_to_workers() == 0); // (built without them at once: the default)
    GIANT_CHECK(a.voxels->built_without_unknown_meshes() > 0);
    // The same camera, never a mesh forgotten: the same world.
    b.camera = a.camera;
    b.step();
    for (int i = 0; i < 40000 && b.voxels->stats().pending > 0; ++i) b.step();
    GIANT_CHECK(b.voxels->stats().pending == 0);
    u32 solid = 0;
    bool same = true;
    for (u32 level = 0; level < 2; ++level) {
        for (double z = -7.9; z < 8.0; z += 0.3) {
            for (double y = -1.0; y < 3.0; y += 0.3) {
                for (double x = -17.9; x < 8.0; x += 0.3) {
                    const VoxelProbe pa = a.voxels->probe(level, {x, y, z});
                    same = same && pa == b.voxels->probe(level, {x, y, z});
                    solid += pa == VoxelProbe::solid ? 1u : 0u;
                }
            }
        }
    }
    GIANT_CHECK(same);
    GIANT_CHECK(solid > 1000);
}

// Stress: a camera moving tens to hundreds of metres every frame (a fast cutscene, a script setting
// the camera each frame, cut after cut) over 60,000 instances, at play's budget, one of them moving
// every frame and a run of them removed now and then (the scene written while the windows' finds
// are taken up over frames): the
// slabs coming into view, the whole windows of the levels it jumps past, and the instances over
// them found a share a frame. Once it stops, the world is the one a scene that never moved builds
// (nothing lost to the windows moving under bricks being found or built).
GIANT_TEST("voxel scene: stress: a camera moving tens of metres a frame, then the same world") {
    const auto field = [](std::vector<Instance>& instances) {
        for (u32 i = 0; i < 60000; ++i) {
            Instance c;
            c.mesh = 0;
            c.scale = {1.0f, 3.0f, 1.0f};
            c.position = {static_cast<double>(i % 300) * 4.0 - 600.0, static_cast<double>(i % 3),
                          static_cast<double>(i / 300) * 4.0 - 400.0};
            instances.push_back(c);
        }
    };
    voxel::ClipmapDesc clip;
    clip.levels = 6;
    clip.bricks_per_axis = 16;
    const auto bench = [&](Bench& b) {
        b.voxels = std::make_unique<VoxelScene>(*b.device, clip, 16384);
        GIANT_CHECK(b.voxels->init());
        field(b.instances);
        b.cells = {cell_of(0, static_cast<u32>(b.instances.size()), 1)};
    };
    Bench a;
    Bench b;
    bench(a);
    bench(b);
    a.camera = {-500.0, 2.0, -300.0};
    for (int i = 0; i < 400 && (i < 2 || a.voxels->stats().pending > 0); ++i) a.step(8.0f);
    float worst = 0.0f;
    for (const double speed : {20.0, 60.0, 250.0}) {
        for (int f = 0; f < 40; ++f) {
            a.camera.x += speed;
            a.camera.z += speed * 0.4;
            if (a.camera.x > 600.0) a.camera.x -= 1100.0;
            if (a.camera.z > 400.0) a.camera.z -= 700.0;
            // (b's the same: it ends with what a has.)
            for (Bench* x : {&a, &b}) {
                x->instances[7].position.y = 2.0 + 0.1 * f;
                x->cells[0].version = static_cast<u64>(2 + f) + static_cast<u64>(speed) * 100;
                if (f % 13 == 5) {
                    x->instances.erase(x->instances.begin() + 1000, x->instances.begin() + 1300);
                    x->cells[0].count = static_cast<u32>(x->instances.size());
                }
            }
            a.step(1.0f);
            // (Not the scene's changes: a run removed from the middle is taken in at once, every
            // index shifting, as before. The editor's cells keep their places.)
            const VoxelStats& v = a.voxels->stats();
            worst = std::max(worst, v.shift_ms + v.find_ms + v.bricks_ms);
        }
    }
    a.camera = {37.0, 2.0, 11.0};
    for (int i = 0; i < 40000 && (i < 2 || a.voxels->stats().pending > 0); ++i) a.step(1.0f);
    GIANT_CHECK(a.voxels->stats().pending == 0);
    b.camera = a.camera;
    for (int i = 0; i < 40000 && (i < 2 || b.voxels->stats().pending > 0); ++i) b.step();
    GIANT_CHECK(b.voxels->stats().pending == 0);
    u32 solid = 0;
    bool same = true;
    for (u32 level = 0; level < clip.levels; ++level) {
        const double step = 0.37 * std::ldexp(1.0, static_cast<int>(level));
        for (double z = -20.0; z < 20.0; z += step) {
            for (double y = -1.0; y < 4.0; y += step * 0.5) {
                for (double x = -20.0; x < 20.0; x += step) {
                    const DVec3 p{37.0 + x * (1 + level), y, 11.0 + z * (1 + level)};
                    const VoxelProbe pa = a.voxels->probe(level, p);
                    same = same && pa == b.voxels->probe(level, p);
                    solid += pa == VoxelProbe::solid ? 1u : 0u;
                }
            }
        }
    }
    GIANT_CHECK(same);
    GIANT_CHECK(solid > 500);
    std::printf("    (the worst frame's voxel work in the flight, the windows following, finding and bricks: %.2f ms of a 1 ms budget)\n", static_cast<double>(worst));
}

GIANT_TEST("voxel scene: an instance given a mesh that stands for its removed one keeps its bricks; another mesh builds them again") {
    Bench b;
    GIANT_CHECK(b.voxels->init());
    b.cubes_below = 8; // meshes 2 to 7 are the cube too
    Instance in;
    in.mesh = 2;
    in.position = {0.0, 1.1, 0.0};
    b.instances.push_back(in);
    const auto settle = [&] {
        u32 built = 0;
        for (int frame = 0; frame < 400; ++frame) {
            b.step();
            built += b.voxels->stats().built;
            if (frame > 4 && b.voxels->stats().pending == 0) break;
        }
        return built;
    };
    GIANT_CHECK(settle() > 0);
    GIANT_CHECK(settle() == 0);
    const DVec3 face{0.5, 1.0, 0.0};
    GIANT_CHECK(b.voxels->probe(0, face) == VoxelProbe::solid);
    // Mesh 3 takes mesh 2's place, the same surface (Renderer::replace_mesh): nothing is built.
    b.voxels->stands_for(3, 2);
    b.instances[0].mesh = 3;
    ++b.version;
    GIANT_CHECK(settle() == 0);
    GIANT_CHECK(b.voxels->probe(0, face) == VoxelProbe::solid);
    // Twice before the instance is seen again (3 to 4, 4 to 5): still the surface it had.
    b.voxels->stands_for(4, 3);
    b.voxels->stands_for(5, 4);
    b.instances[0].mesh = 5;
    ++b.version;
    GIANT_CHECK(settle() == 0);
    // What is built there next is built from the mesh it has now: moved, its bricks are made
    // at the new place and cleared at the old.
    b.instances[0].position = {4.0, 1.1, 0.0};
    GIANT_CHECK(settle() > 0);
    GIANT_CHECK(b.voxels->probe(0, face) != VoxelProbe::solid && b.voxels->probe(0, {4.5, 1.0, 0.0}) == VoxelProbe::solid);
    // Another mesh without the word (removed, and one made in its place): built again.
    b.voxels->forget_mesh(5);
    b.instances[0].mesh = 2;
    ++b.version;
    GIANT_CHECK(settle() > 0);
    // The word given, but the instance moved too: not the same surface there, built again.
    b.voxels->stands_for(3, 2);
    b.instances[0].mesh = 3;
    b.instances[0].position = {0.0, 1.1, 0.0};
    ++b.version;
    GIANT_CHECK(settle() > 0);
    GIANT_CHECK(b.voxels->probe(0, face) == VoxelProbe::solid);
    // That miss does not spoil the next: the same surface again, nothing is built.
    b.voxels->stands_for(4, 3);
    b.instances[0].mesh = 4;
    ++b.version;
    GIANT_CHECK(settle() == 0);
    b.voxels->stands_for(5, 4);
    b.instances[0].mesh = 5;
    ++b.version;
    GIANT_CHECK(settle() == 0);
}

GIANT_TEST("voxel scene: a removed mesh's id taken by another mesh never shows the old one's voxels") {
    // Mesh 1 is what `held` is: a 1 m cube, replaced (Renderer::replace_mesh) by mesh 2, the same;
    // then id 1 is given to a sphere 3 m across before the copy was seen with mesh 2.
    Bench b;
    GIANT_CHECK(b.voxels->init());
    b.cubes_below = 4;
    b.held = std::make_shared<const geometry::ClusterMesh>(geometry::build_clusters(geometry::make_cube()));
    Instance in;
    in.mesh = 1;
    in.position = {0.0, 1.1, 0.0};
    b.instances.push_back(in);
    const auto settle = [&] {
        for (int frame = 0; frame < 400; ++frame) {
            b.step();
            if (frame > 4 && b.voxels->stats().pending == 0) break;
        }
    };
    settle();
    GIANT_CHECK(b.voxels->probe(0, {0.5, 1.0, 0.0}) == VoxelProbe::solid);
    b.voxels->stands_for(2, 1);
    geometry::TriangleMesh ball = geometry::make_sphere(32, 16);
    for (geometry::Vertex& v : ball.vertices) v.position = v.position * 3.0f;
    b.held = std::make_shared<const geometry::ClusterMesh>(geometry::build_clusters(ball));
    b.voxels->id_reused(1);
    // The first instance has mesh 2 now; another uses the new mesh 1, elsewhere.
    b.instances[0].mesh = 2;
    Instance other;
    other.mesh = 1;
    other.position = {0.0, 1.1, 3.0};
    b.instances.push_back(other);
    ++b.version;
    settle();
    GIANT_CHECK(b.voxels->probe(0, {0.5, 1.0, 0.0}) == VoxelProbe::solid); // the cube, as it was
    const float r = b.held->bounds.radius;
    GIANT_CHECK(r > 1.0f);
    // The ball's own surface, well outside where a 1 m cube there would end.
    GIANT_CHECK(b.voxels->probe(0, {0.0, 1.1, 3.0 + static_cast<double>(r) - 0.1}) == VoxelProbe::solid);
    GIANT_CHECK(b.voxels->probe(0, {0.5, 1.0, 3.0}) != VoxelProbe::solid);
}
