// Which voxel bricks get lit each frame (src/voxel_light.h), on the null
// device: new bricks cleared and lit first, the rest in turn, budgets, and
// starting afresh after global illumination was off. (What the light is
// runs on the GPU: test_render.cpp's d3d12 test.)
#include "giant/geometry/clusters.h"
#include "giant/geometry/mesh.h"
#include "giant/render/renderer.h"
#include "giant/rhi/rhi.h"
#include "giant_test.h"
#include "gpu_layout.h"
#include "voxel_light.h"
#include "voxel_scene.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <limits>
#include <memory>
#include <set>
#include <string>
#include <utility>
#include <vector>

using namespace giant;
using namespace giant::render;

namespace {

struct Bench {
    std::unique_ptr<rhi::Device> device;
    geometry::ClusterMesh cube = geometry::build_clusters(geometry::make_cube());
    std::unique_ptr<VoxelScene> voxels; // after cube: its workers' builds may still read it
    std::vector<Instance> instances;
    std::vector<Material> materials;
    DVec3 camera{0.0, 1.0, 0.0};

    Bench() {
        rhi::DeviceDesc desc;
        desc.backend = rhi::Backend::null;
        device = rhi::create_device(desc);
        voxel::ClipmapDesc clip;
        clip.levels = 2;
        clip.voxel_size = 0.25f;
        clip.bricks_per_axis = 8;
        voxels = std::make_unique<VoxelScene>(*device, clip, 1024);
    }
    void step() {
        rhi::CommandList* cmd = device->begin_frame(nullptr);
        voxels->update(*cmd, camera, instances, {}, materials, 1,
                       [this](MeshId id) { return id == 0 ? std::shared_ptr<const geometry::ClusterMesh>(std::shared_ptr<void>(), &cube) : nullptr; }, 1000.0f);
        device->end_frame();
    }
    // Frames until the voxel world has nothing left to build (bricks are prepared on worker
    // threads and arrive over the frames: on a busy machine not all with the first).
    void settle() {
        step();
        for (int frame = 0; frame < 2000 && voxels->stats().pending > 0; ++frame) step();
        GIANT_CHECK(voxels->stats().pending == 0);
    }
    std::set<u32> owned() const {
        std::set<u32> out;
        u32 level = 0;
        voxel::BrickCoord brick;
        for (u32 i = 0; i < voxels->capacity(); ++i) {
            if (voxels->pool_brick(i, level, brick)) out.insert(i);
        }
        return out;
    }
};

std::vector<u32> indices_of(std::span<const gpu::LightJob> jobs) {
    std::vector<u32> out;
    for (const gpu::LightJob& j : jobs) out.push_back(j.index);
    return out;
}

} // namespace

GIANT_TEST("gi light: pool bricks know their slot, and say what was placed or rebuilt") {
    Bench b;
    GIANT_CHECK(b.voxels->init());
    Instance cube;
    cube.mesh = 0;
    cube.position = {0.3, 1.1, 0.2};
    b.instances = {cube};
    b.step();
    const std::set<u32> owned = b.owned();
    GIANT_CHECK(!owned.empty() && owned.size() == b.voxels->stats().bricks);
    GIANT_CHECK(b.voxels->placed().size() == owned.size() && b.voxels->rebuilt().empty());
    for (const u32 i : owned) {
        u32 level = 0;
        voxel::BrickCoord brick;
        GIANT_CHECK(b.voxels->pool_brick(i, level, brick));
        GIANT_CHECK(b.voxels->brick_index(level, brick) == i);
    }
    // Nothing changes: nothing placed or rebuilt.
    b.step();
    GIANT_CHECK(b.voxels->placed().empty() && b.voxels->rebuilt().empty());
    // Recoloured: rebuilt in place.
    b.materials = {Material{{0.1f, 0.1f, 0.9f}}};
    b.step();
    GIANT_CHECK(b.voxels->placed().empty() && !b.voxels->rebuilt().empty());
    // Removed: the bricks are free, and say so.
    b.instances.clear();
    b.step();
    GIANT_CHECK(b.owned().empty());
    u32 level = 0;
    voxel::BrickCoord brick;
    GIANT_CHECK(!b.voxels->pool_brick(*owned.begin(), level, brick));
    GIANT_CHECK(!b.voxels->pool_brick(b.voxels->capacity(), level, brick)); // out of range
}

GIANT_TEST("gi light: a brick's faces are gathered in groups of a march or two a thread, none left out or done twice") {
    using Faces = std::array<u8, 16>;
    std::vector<Faces> bricks(5);
    bricks[0].fill(32);                                       // full
    bricks[1].fill(64);                                       // full of thin voxels
    bricks[2] = {3, 0, 0, 8, 0, 9, 1, 0, 0, 0, 0, 0, 0, 0, 0, 7}; // a little of a wall
    bricks[4] = {0, 0, 40, 2, 1, 30, 20, 12, 10, 1, 0, 0, 64, 0, 0, 1};
    std::vector<gpu::LightJob> jobs(6);
    for (u32 j = 0; j < 5; ++j) jobs[j].index = j;
    jobs[5].index = 2;
    jobs[5].lamp_count = 200; // (more lamps than threads: each 32 voxels by itself)
    std::vector<u32> groups{7, 7}; // (what was there goes)
    gather_groups(jobs, [&](u32 i) -> const Faces& { return bricks[i]; }, groups);
    std::vector<Faces> done(jobs.size());
    u32 of_job[6] = {};
    u32 last = 0;
    for (const u32 g : groups) {
        const u32 job = g >> 9, first = (g >> 5) & 15u, count = g & 31u;
        GIANT_CHECK(job < jobs.size() && job >= last && count >= 1 && first + count <= 16);
        last = job;
        if (job >= jobs.size()) continue;
        ++of_job[job];
        const Faces& faces = bricks[jobs[job].index];
        u32 held = 0;
        for (u32 w = first; w < first + count; ++w) {
            held += faces[w];
            ++done[job][w];
        }
        GIANT_CHECK(held > 0 && held <= k_gather_faces);
        if (count > 1) {
            GIANT_CHECK(held * k_gather_rays <= k_gather_turns * k_gather_threads);
            GIANT_CHECK(k_gather_threads / held * k_gather_turns >= jobs[job].lamp_count);
        }
    }
    for (usize j = 0; j < jobs.size(); ++j) {
        for (u32 w = 0; w < 16; ++w) GIANT_CHECK(done[j][w] == 1 || (done[j][w] == 0 && bricks[jobs[j].index][w] == 0));
    }
    GIANT_CHECK(of_job[0] == 16 && of_job[1] == 16); // (32 faces twice over are more than two marches a thread)
    GIANT_CHECK(of_job[2] == 1 && of_job[3] == 0 && of_job[5] == 5);
}

GIANT_TEST("gi light: the voxel world knows how many faces to light each of its bricks has") {
    Bench b;
    GIANT_CHECK(b.voxels->init());
    Instance cube;
    cube.mesh = 0;
    cube.position = {0.3, 1.1, 0.2};
    b.instances = {cube};
    // By hand: a voxel one, a thin one two.
    voxel::Brick made;
    for (const u32 v : {0u, 31u, 33u, 34u, 500u, 511u}) made.set(v, voxel::pack_voxel({0.5f, 0.5f, 0.5f}, {0.0f, 1.0f, 0.0f}));
    for (const u32 v : {1u, 32u, 501u}) made.set(v, voxel::pack_thin_voxel({0.5f, 0.5f, 0.5f}, 2));
    GIANT_CHECK((VoxelScene::faces_of(made) == VoxelScene::BrickFaces{4, 4, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 4}));
    // As the pool got them: a cube has no thin voxel, a sheet thinner than one has.
    const auto check = [&](bool thin) {
        b.settle();
        u32 bricks = 0, twice = 0;
        for (const u32 i : b.owned()) {
            u32 level = 0;
            voxel::BrickCoord brick;
            GIANT_CHECK(b.voxels->pool_brick(i, level, brick));
            const voxel::Clipmap& clip = b.voxels->clipmap();
            const DVec3 lo = clip.brick_min(level, brick);
            const double size = clip.brick_size(level) / 8.0;
            for (u32 w = 0; w < 16; ++w) {
                u32 filled = 0;
                for (u32 v = w * 32; v < w * 32 + 32; ++v) {
                    filled += b.voxels->probe(level, {lo.x + (v % 8 + 0.5) * size, lo.y + (v / 8 % 8 + 0.5) * size, lo.z + (v / 64 + 0.5) * size}) == VoxelProbe::solid ? 1u : 0u;
                }
                const u32 faces = b.voxels->faces(i)[w];
                GIANT_CHECK(faces >= filled && faces <= 2 * filled);
                twice += faces - filled;
            }
            ++bricks;
        }
        GIANT_CHECK(bricks > 0 && (twice > 0) == thin);
    };
    check(false);
    // Built again in place, and in pool indices others had before.
    b.instances[0].scale = {0.02f, 1.0f, 1.0f};
    check(true);
    b.instances[0].position = {3.3, 1.1, 0.2};
    b.instances[0].scale = {1.5f, 1.5f, 1.5f};
    check(false);
}

GIANT_TEST("gi light: new bricks are cleared and lit first, then every brick in turn") {
    Bench b;
    GIANT_CHECK(b.voxels->init());
    Instance ground;
    ground.mesh = 0;
    ground.position = {0.0, -0.05, 0.0};
    ground.scale = {1000.0f, 0.1f, 1000.0f};
    b.instances = {ground};
    b.step();
    const std::set<u32> owned = b.owned();
    GIANT_CHECK(owned.size() > 20);
    VoxelLight light(b.voxels->capacity());
    constexpr u32 k_budget = 8;
    light.plan(*b.voxels, k_budget);
    // The first frame clears every brick and starts lighting them.
    GIANT_CHECK(std::set<u32>(light.clears().begin(), light.clears().end()) == owned);
    GIANT_CHECK(light.stats().lit == k_budget && light.stats().waiting == owned.size() - k_budget);
    for (const gpu::LightJob& j : light.jobs()) {
        u32 level = 0;
        voxel::BrickCoord brick;
        GIANT_CHECK(b.voxels->pool_brick(j.index, level, brick));
        GIANT_CHECK(j.level == level && j.brick[0] == brick.x && j.brick[1] == brick.y && j.brick[2] == brick.z);
    }
    // Each one lit once while the new ones drain, never twice in a frame.
    std::set<u32> lit;
    for (const u32 i : indices_of(light.jobs())) lit.insert(i);
    for (int frame = 0; frame < 1000 && light.stats().waiting > 0; ++frame) {
        b.step();
        light.plan(*b.voxels, k_budget);
        GIANT_CHECK(light.clears().empty());
        const std::vector<u32> now = indices_of(light.jobs());
        GIANT_CHECK(std::set<u32>(now.begin(), now.end()).size() == now.size());
        for (const u32 i : now) lit.insert(i);
    }
    GIANT_CHECK(lit == owned);
    // Then the round: every brick again within bricks / budget frames.
    std::set<u32> round;
    const u32 frames = static_cast<u32>((owned.size() + k_budget - 1) / k_budget);
    for (u32 frame = 0; frame < frames; ++frame) {
        b.step();
        light.plan(*b.voxels, k_budget);
        GIANT_CHECK(light.stats().lit == k_budget || frame + 1 == frames);
        for (const u32 i : indices_of(light.jobs())) round.insert(i);
    }
    GIANT_CHECK(round == owned);
}

GIANT_TEST("gi light: changed bricks go before the round; after a pause what was placed meanwhile is cleared") {
    Bench b;
    GIANT_CHECK(b.voxels->init());
    Instance ground;
    ground.mesh = 0;
    ground.position = {0.0, -0.05, 0.0};
    ground.scale = {1000.0f, 0.1f, 1000.0f};
    Instance cube;
    cube.mesh = 0;
    cube.position = {0.3, 1.1, 0.2};
    b.instances = {ground, cube};
    b.step();
    VoxelLight light(b.voxels->capacity());
    for (int i = 0; i < 1000; ++i) {
        light.plan(*b.voxels, 64);
        if (light.stats().waiting == 0) break;
        b.step();
    }
    GIANT_CHECK(light.stats().waiting == 0);
    // The cube moves: its new bricks are cleared, and they and the rebuilt
    // ones are lit first.
    b.instances[1].position.x += 1.7;
    b.step();
    const std::vector<u32> placed(b.voxels->placed().begin(), b.voxels->placed().end());
    const std::vector<u32> rebuilt(b.voxels->rebuilt().begin(), b.voxels->rebuilt().end());
    GIANT_CHECK(!placed.empty() || !rebuilt.empty());
    light.plan(*b.voxels, 64);
    GIANT_CHECK(std::vector<u32>(light.clears().begin(), light.clears().end()) == placed);
    const std::vector<u32> jobs = indices_of(light.jobs());
    std::set<u32> first;
    u32 level = 0;
    voxel::BrickCoord brick;
    for (const u32 i : placed) if (b.voxels->pool_brick(i, level, brick)) first.insert(i);
    for (const u32 i : rebuilt) if (b.voxels->pool_brick(i, level, brick)) first.insert(i);
    GIANT_CHECK(jobs.size() >= first.size());
    GIANT_CHECK(std::set<u32>(jobs.begin(), jobs.begin() + static_cast<std::ptrdiff_t>(first.size())) == first);
    // Off for a while (the world changes meanwhile): back on, the bricks
    // put in the pool meanwhile are cleared and lit first, the rest keep
    // their light.
    light.off();
    GIANT_CHECK(light.stats().lit == 0 && light.jobs().empty());
    const u64 before = b.voxels->placements();
    b.instances[1].position.y += 3.0; // up into bricks of its own (new in the pool)
    b.step();
    b.step();
    std::set<u32> meanwhile;
    for (const u32 i : b.owned()) if (b.voxels->placed_at(i) > before) meanwhile.insert(i);
    GIANT_CHECK(!meanwhile.empty() && meanwhile.size() < b.owned().size());
    light.plan(*b.voxels, 2); // one of them, and one for the round
    GIANT_CHECK(std::set<u32>(light.clears().begin(), light.clears().end()) == meanwhile);
    GIANT_CHECK(light.stats().lit == 2 && light.stats().waiting == meanwhile.size() - 1);
    // Clears lost (out of memory): the next plan clears them again.
    light.lost();
    b.step();
    light.plan(*b.voxels, 1);
    GIANT_CHECK(std::set<u32>(light.clears().begin(), light.clears().end()) == meanwhile);
    // A zero budget still lights one.
    b.step();
    light.plan(*b.voxels, 0);
    GIANT_CHECK(light.stats().lit == 1);
}

GIANT_TEST("gi light: a quarter of the budget goes round while new bricks keep coming") {
    Bench b;
    GIANT_CHECK(b.voxels->init());
    Instance ground;
    ground.mesh = 0;
    ground.position = {0.0, -0.05, 0.0};
    ground.scale = {1000.0f, 0.1f, 1000.0f};
    b.instances = {ground};
    b.step();
    VoxelLight light(b.voxels->capacity());
    // Many new bricks every frame (the camera flying on): the urgent ones
    // never drain, yet the round still reaches every brick.
    std::set<u32> round;
    u32 most_waiting = 0;
    for (int frame = 0; frame < 400; ++frame) {
        b.camera.x += 1.0; // a new slab of bricks every other frame (2 m bricks)
        b.step();
        light.plan(*b.voxels, 8);
        GIANT_CHECK(light.stats().lit == 8);
        most_waiting = std::max(most_waiting, light.stats().waiting);
        for (const u32 i : indices_of(light.jobs())) round.insert(i);
    }
    GIANT_CHECK(most_waiting > 64); // the new ones did pile up
    u32 owned_lit = 0;
    for (const u32 i : b.owned()) owned_lit += round.count(i) != 0 ? 1u : 0u;
    GIANT_CHECK(owned_lit == b.owned().size());
}

GIANT_TEST("gi light: bricks where bodies changed are lit again ahead of the round, within their share") {
    Bench b;
    GIANT_CHECK(b.voxels->init());
    Instance ground;
    ground.mesh = 0;
    ground.position = {0.0, -0.05, 0.0};
    ground.scale = {1000.0f, 0.1f, 1000.0f};
    b.instances = {ground};
    b.step();
    const std::set<u32> owned = b.owned();
    VoxelLight light(b.voxels->capacity());
    constexpr u32 k_budget = 8;
    for (int frame = 0; frame < 1000 && (frame == 0 || light.stats().waiting > 0); ++frame) {
        light.plan(*b.voxels, k_budget);
        b.step();
    }
    GIANT_CHECK(light.stats().again == 0);
    // A box round a few fine bricks near the camera (level 0: 2 m bricks, 0.25 m voxels).
    VoxelBodyChange change;
    change.lo = {-1.0, -1.0, -1.0};
    change.hi = {1.0, 1.0, 1.0};
    change.voxel = 0.3;
    std::set<u32> in_box;
    for (const u32 i : owned) {
        u32 level = 0;
        voxel::BrickCoord brick;
        if (!b.voxels->pool_brick(i, level, brick) || level != 0) continue;
        const DVec3 lo = b.voxels->clipmap().brick_min(0, brick);
        if (lo.x <= 1.0 && lo.x + 2.0 >= -1.0 && lo.y <= 1.0 && lo.y + 2.0 >= -1.0 && lo.z <= 1.0 && lo.z + 2.0 >= -1.0) in_box.insert(i);
    }
    GIANT_CHECK(in_box.size() >= 4 && in_box.size() * 4 < owned.size());
    // While the box lasts each of them is lit again every dozen frames or so (the round alone would take
    // bricks / budget frames), never more than a quarter of the budget a frame, and the round goes on.
    std::vector<u32> times(b.voxels->capacity(), 0);
    std::set<u32> round;
    constexpr u32 k_frames = 30;
    for (u32 frame = 0; frame < k_frames; ++frame) {
        b.step();
        light.plan(*b.voxels, k_budget, std::span<const VoxelBodyChange>(&change, 1));
        GIANT_CHECK(light.stats().again <= k_budget / 4 && light.stats().lit == k_budget);
        const std::vector<u32> now = indices_of(light.jobs());
        GIANT_CHECK(std::set<u32>(now.begin(), now.end()).size() == now.size());
        for (const u32 i : now) {
            ++times[i];
            round.insert(i);
        }
    }
    GIANT_CHECK(owned.size() > k_frames * k_budget); // (the round: not once round in that time)
    for (const u32 i : in_box) GIANT_CHECK(times[i] >= 2);
    GIANT_CHECK(round.size() >= k_frames * (k_budget - k_budget / 4) / 2);
    // Coarser bricks in the box are left to the round (the bodies do not count on their voxels).
    u32 coarse_again = 0;
    for (const u32 i : owned) {
        u32 level = 0;
        voxel::BrickCoord brick;
        if (b.voxels->pool_brick(i, level, brick) && level != 0 && times[i] > 1) ++coarse_again;
    }
    GIANT_CHECK(coarse_again == 0);
    // A budget under four has no share for them: the round's, nothing queued.
    for (u32 frame = 0; frame < 20; ++frame) {
        b.step();
        light.plan(*b.voxels, 3, std::span<const VoxelBodyChange>(&change, 1));
        GIANT_CHECK(light.stats().again == 0 && light.stats().lit == 3);
    }
    // No boxes any more: only the round.
    light.plan(*b.voxels, k_budget);
    light.plan(*b.voxels, k_budget);
    GIANT_CHECK(light.stats().again == 0);
}

GIANT_TEST("gi light: what glows and changes in many places keeps the first of them, and never a change of the world out") {
    Bench b;
    GIANT_CHECK(b.voxels->init());
    Instance ground;
    ground.mesh = 0;
    ground.position = {0.0, -0.05, 0.0};
    ground.scale = {1000.0f, 0.1f, 1000.0f};
    Instance wall;
    wall.mesh = 0;
    wall.position = {0.3, 1.1, 0.2};
    b.instances = {ground, wall};
    b.settle();
    VoxelLight light(b.voxels->capacity());
    for (int frame = 0; frame < 1000 && (frame == 0 || light.stats().waiting > 0); ++frame) {
        light.plan(*b.voxels, 8);
        b.step();
    }
    b.instances.pop_back(); // (the wall goes, while a street of signs flickers round it)
    u32 at_wall = 0, at_first = 0;
    for (u32 frame = 0; frame < 400; ++frame) {
        b.step();
        for (int i = 0; i < 12; ++i) {
            const double x = 12.0 * (i + 1) * (i % 2 == 0 ? 1.0 : -1.0);
            light.changed({x - 2.0, -2.0, 10.0}, {x + 2.0, 2.0, 14.0});
        }
        light.plan(*b.voxels, 8);
        if (frame < 40) continue;
        for (u32 k = 0; k < light.stats().again; ++k) {
            const gpu::LightJob& job = light.jobs()[k];
            const DVec3 lo = b.voxels->clipmap().brick_min(job.level, {job.brick[0], job.brick[1], job.brick[2]});
            const double size = b.voxels->clipmap().brick_size(job.level);
            const auto near = [&](double x, double z, double reach) {
                return std::abs(lo.x + size / 2 - x) <= reach + size && std::abs(lo.z + size / 2 - z) <= reach + size;
            };
            at_wall += frame < 80 && near(0.0, 0.0, 14.0) ? 1u : 0u; // (while the signs flicker all along)
            at_first += frame > 200 && near(12.0, 12.0, 3.0) ? 1u : 0u;
        }
    }
    GIANT_CHECK(at_wall > 0 && at_first > 0);
}

GIANT_TEST("gi light: bricks round a change of the world are lit again ahead of the round, for a while") {
    Bench b;
    GIANT_CHECK(b.voxels->init());
    Instance ground;
    ground.mesh = 0;
    ground.position = {0.0, -0.05, 0.0};
    ground.scale = {1000.0f, 0.1f, 1000.0f};
    Instance wall;
    wall.mesh = 0;
    wall.position = {0.3, 1.1, 0.2};
    b.instances = {ground, wall};
    b.settle();
    VoxelLight light(b.voxels->capacity());
    constexpr u32 k_budget = 8;
    for (int frame = 0; frame < 1000 && (frame == 0 || light.stats().waiting > 0); ++frame) {
        light.plan(*b.voxels, k_budget);
        b.step();
    }
    GIANT_CHECK(light.stats().waiting == 0 && light.stats().again == 0);
    // The wall is gone: the ground's bricks under it are built again in place, and those beside them,
    // not built again themselves, are lit again soon.
    b.instances.pop_back();
    std::set<u32> rebuilt;
    u32 again = 0, beside = 0, away = 0; // (away: metres from the wall, not built again themselves)
    for (u32 frame = 0; frame < k_voxel_light_touched_frames; ++frame) {
        b.step();
        rebuilt.insert(b.voxels->rebuilt().begin(), b.voxels->rebuilt().end());
        light.plan(*b.voxels, k_budget);
        GIANT_CHECK(light.stats().again <= k_budget / 4 && light.stats().lit == k_budget);
        again += light.stats().again;
        // With nothing built again lately those ahead of the round come first in the jobs: within a
        // room's reach of the wall, all of them.
        if (frame < 40) continue;
        for (u32 k = 0; k < light.stats().again; ++k, ++beside) {
            const gpu::LightJob& job = light.jobs()[k];
            const DVec3 lo = b.voxels->clipmap().brick_min(job.level, {job.brick[0], job.brick[1], job.brick[2]});
            const double size = b.voxels->clipmap().brick_size(job.level);
            constexpr double k_most = k_voxel_light_touched_reach + 6.0; // (and the bricks built again: 4 m, the wall in two)
            if (!rebuilt.contains(job.index) && std::max(std::abs(lo.x + size / 2), std::abs(lo.z + size / 2)) > 4.0) ++away;
            GIANT_CHECK(lo.x <= k_most && lo.x + size >= -k_most && lo.z <= k_most && lo.z + size >= -k_most);
        }
    }
    GIANT_CHECK(!rebuilt.empty() && again >= k_voxel_light_touched_frames / 2 && beside > 0 && away > 0);
    // Nothing changing any more: only the round, once the box has run out.
    for (u32 frame = 0; frame < k_voxel_light_touched_frames + 60; ++frame) {
        b.step();
        light.plan(*b.voxels, k_budget);
    }
    GIANT_CHECK(light.stats().again == 0);
}

GIANT_TEST("gi light: when the light outside jumps, the bricks round the eye come first for a while") {
    // What jumps: the clock set on, the weather cut to; not a clock or a cloud running, nor the dark.
    Lighting noon;
    Lighting dusk = noon;
    dusk.sun_light = {0.3f, 0.1f, 0.05f};
    dusk.sun_direction = {0.99f, 0.14f, 0.0f};
    dusk.sky_light = {0.02f, 0.03f, 0.06f};
    GIANT_CHECK(light_jumped(dusk, noon) && light_jumped(noon, dusk) && !light_jumped(noon, noon));
    Lighting later = noon;
    later.sun_direction = {0.0087f, 0.99996f, 0.0f}; // half a degree
    later.sun_light = noon.sun_light * 0.98f;
    later.flash = 5.0f; // (lightning is never in the voxel world)
    GIANT_CHECK(!light_jumped(noon, later));
    Lighting west = noon, east = noon;
    west.sun_direction = {-0.7071f, 0.7071f, 0.0f};
    east.sun_direction = {0.7071f, 0.7071f, 0.0f};
    GIANT_CHECK(light_jumped(west, east)); // as bright, the other way
    // Clear to overcast at noon: the sun's light given is the same, the sky's another.
    Lighting overcast = noon;
    overcast.sky_light = {0.27f, 0.3f, 0.34f};
    GIANT_CHECK(light_jumped(noon, overcast));
    Lighting dark;
    dark.sun_light = dark.sky_light = {};
    GIANT_CHECK(!light_jumped(dark, dark) && light_jumped(dark, noon));

    Bench b;
    GIANT_CHECK(b.voxels->init());
    Instance ground;
    ground.mesh = 0;
    ground.position = {0.0, -0.05, 0.0};
    ground.scale = {1000.0f, 0.1f, 1000.0f};
    b.instances = {ground};
    b.settle();
    VoxelLight light(b.voxels->capacity());
    constexpr u32 k_budget = 8;
    for (int frame = 0; frame < 1000 && (frame == 0 || light.stats().waiting > 0); ++frame) {
        light.plan(*b.voxels, k_budget);
        b.step();
    }
    GIANT_CHECK(light.stats().waiting == 0 && light.stats().again == 0);
    light.jumped({30.0, 1.0, 0.0}); // (the eye to one side, so its box leaves some out)
    u32 most = 0, again = 0;
    u32 round = 0;
    for (u32 frame = 0; frame < k_voxel_light_jump_frames; ++frame) {
        b.step();
        light.plan(*b.voxels, k_budget);
        GIANT_CHECK(light.stats().lit == k_budget);
        most = std::max(most, light.stats().again);
        again += light.stats().again;
        round += light.stats().lit - light.stats().again;
        // Those ahead of the round come first in the jobs (nothing new waits): near the eye, all of them.
        for (u32 k = 0; k < light.stats().again; ++k) {
            const gpu::LightJob& job = light.jobs()[k];
            const DVec3 lo = b.voxels->clipmap().brick_min(job.level, {job.brick[0], job.brick[1], job.brick[2]});
            const double size = b.voxels->clipmap().brick_size(job.level);
            GIANT_CHECK(lo.x + size >= 30.0 - k_voxel_light_jump_reach && lo.x <= 30.0 + k_voxel_light_jump_reach);
        }
        GIANT_CHECK(light.stats().again <= k_budget / 4 * 3);
    }
    GIANT_CHECK(most == k_budget / 4 * 3 && again > 0 && round >= k_voxel_light_jump_frames * k_budget / 4);
    for (u32 frame = 0; frame < 4; ++frame) {
        b.step();
        light.plan(*b.voxels, k_budget);
    }
    GIANT_CHECK(light.stats().again == 0); // the round's again
}

GIANT_TEST("gi light: a body's bricks do not wait behind those of a jump, during it or after") {
    Bench b;
    GIANT_CHECK(b.voxels->init());
    Instance ground;
    ground.mesh = 0;
    ground.position = {0.0, -0.05, 0.0};
    ground.scale = {1000.0f, 0.1f, 1000.0f};
    b.instances = {ground};
    b.settle();
    VoxelLight light(b.voxels->capacity());
    constexpr u32 k_budget = 16;
    for (int frame = 0; frame < 1000 && (frame == 0 || light.stats().waiting > 0); ++frame) {
        light.plan(*b.voxels, k_budget);
        b.step();
    }
    VoxelBodyChange walker;
    walker.lo = {-1.5, -1.0, -1.5};
    walker.hi = {1.5, 2.0, 1.5};
    walker.voxel = 0.5;
    walker.first = 0.0625;
    std::vector<VoxelBodyChange> bodies{walker};
    const auto is_hers = [&](u32 index) {
        u32 level = 0;
        voxel::BrickCoord brick;
        if (!b.voxels->pool_brick(index, level, brick)) return false;
        const DVec3 lo = b.voxels->clipmap().brick_min(level, brick);
        const double size = b.voxels->clipmap().brick_size(level);
        return lo.x <= walker.hi.x && lo.y <= walker.hi.y && lo.z <= walker.hi.z && lo.x + size >= walker.lo.x &&
               lo.y + size >= walker.lo.y && lo.z + size >= walker.lo.z;
    };
    // The longest any brick of hers waits in so many frames, whoever's turn lights it: how many times
    // they are lit ahead of the round is chance (the builds finish in any order, so the round comes
    // by hers sooner or later).
    const auto longest_wait = [&](u32 frames) {
        std::vector<u32> lit(b.voxels->capacity(), 0); // per pool index: the frame that last did, from 1
        u32 longest = 0, hers = 0;
        for (u32 frame = 1; frame <= frames; ++frame) {
            b.step();
            light.plan(*b.voxels, k_budget, bodies);
            GIANT_CHECK(light.stats().lit <= k_budget);
            for (const gpu::LightJob& job : light.jobs()) {
                longest = is_hers(job.index) ? std::max(longest, frame - lit[job.index]) : longest;
                lit[job.index] = frame;
            }
        }
        for (u32 i = 0; i < b.voxels->capacity(); ++i) {
            if (!is_hers(i)) continue;
            ++hers;
            longest = std::max(longest, frames + 1 - lit[i]); // (still waiting)
        }
        GIANT_CHECK(hers > 0);
        return longest;
    };
    // Each lit again as soon as it has rested, give or take the few frames all of hers take.
    constexpr u32 k_soon = k_voxel_light_rest + 4;
    longest_wait(40);
    GIANT_CHECK(longest_wait(40) <= k_soon);
    light.jumped({0.0, 1.0, 0.0});
    GIANT_CHECK(longest_wait(k_voxel_light_jump_frames) <= k_soon);
    GIANT_CHECK(longest_wait(40) <= k_soon);
    // She comes only once all round is waiting for the jump: hers no later for it.
    bodies.clear();
    longest_wait(20);
    light.jumped({0.0, 1.0, 0.0});
    longest_wait(3); // (the pool looked through: all of the box's bricks wait)
    bodies.push_back(walker);
    GIANT_CHECK(longest_wait(20) <= k_soon);
}

GIANT_TEST("gi light: a box's coarse bricks have a part of the share, its finer ones the rest") {
    Bench b;
    GIANT_CHECK(b.voxels->init());
    Instance ground;
    ground.mesh = 0;
    ground.position = {0.0, -0.05, 0.0};
    ground.scale = {1000.0f, 0.1f, 1000.0f};
    b.instances = {ground};
    // The pool's order as the main thread alone makes it, every brick there before they are counted:
    // how often a brick is lit again for a box goes by where the round is when its turn comes
    // (one the round just lit is left), so by the pool's order, which the workers' timing would
    // otherwise decide (on a busy machine the person's bricks could come out lit for the box
    // hardly at all, and the counts below fail).
    b.voxels->set_preparing_on_workers(false);
    b.settle();
    const std::set<u32> owned = b.owned();
    constexpr u32 k_budget = 8; // (their share: two a frame)
    std::set<u32> coarse;
    for (const u32 i : owned) {
        u32 level = 0;
        voxel::BrickCoord brick;
        if (b.voxels->pool_brick(i, level, brick) && level == 1) coarse.insert(i);
    }
    GIANT_CHECK(coarse.size() >= 32 && owned.size() - coarse.size() >= 32);
    // A giant's box: all of both levels (0.25 m and 0.5 m voxels), the coarser one coarse for it.
    VoxelBodyChange hers;
    hers.lo = {-1000.0, -1000.0, -1000.0};
    hers.hi = {1000.0, 1000.0, 1000.0};
    hers.voxel = 4.0;
    hers.first = 0.5;
    // A person's box in hers: a few fine bricks, coarse for it.
    VoxelBodyChange theirs;
    theirs.lo = {-1.0, -1.0, -1.0};
    theirs.hi = {1.0, 1.0, 1.0};
    theirs.voxel = 0.3;
    theirs.first = 0.0375;
    const auto lit_for_boxes = [&](std::span<const VoxelBodyChange> boxes, u32 frames, u32& coarse_again, u32& fine_again, u32& both) {
        VoxelLight light(b.voxels->capacity());
        for (int frame = 0; frame < 1000 && (frame == 0 || light.stats().waiting > 0); ++frame) {
            light.plan(*b.voxels, k_budget);
            b.step();
        }
        std::vector<u32> again(b.voxels->capacity(), 0);
        coarse_again = fine_again = both = 0;
        for (u32 frame = 0; frame < frames; ++frame) {
            b.step();
            light.plan(*b.voxels, k_budget, boxes);
            const std::vector<u32> now = indices_of(light.jobs());
            GIANT_CHECK(light.stats().again <= k_budget / 4 && now.size() == k_budget);
            // (The frame's first jobs are the boxes': nothing is new.)
            u32 c = 0, f = 0;
            for (u32 k = 0; k < light.stats().again && k < now.size(); ++k) {
                (coarse.count(now[k]) != 0 ? c : f) += 1;
                ++again[now[k]];
            }
            coarse_again += c;
            fine_again += f;
            both += c == 1 && f == 1 ? 1u : 0u;
        }
        // No box any more: both queues are the round's, and nothing of them is lit after.
        light.plan(*b.voxels, k_budget);
        light.plan(*b.voxels, k_budget);
        GIANT_CHECK(light.stats().again == 0);
        return again;
    };
    // Hers alone, for longer than the coarse ones take to come round again: a frame's two are one of each
    // (in the pool's order they would come in runs of a level), so neither kind waits for the other.
    u32 coarse_again = 0, fine_again = 0, both = 0;
    constexpr u32 k_frames = 60;
    (void)lit_for_boxes(std::span<const VoxelBodyChange>(&hers, 1), k_frames, coarse_again, fine_again, both);
    GIANT_CHECK(both >= k_frames - 4 && coarse_again >= k_frames - 4 && fine_again >= k_frames - 4);
    // With the person's box, before hers or after: its bricks are coarse for a box they are in either
    // way (lit alike, and again and again while the boxes last), not her fine ones in one order.
    std::set<u32> near_them;
    for (const u32 i : owned) {
        u32 level = 0;
        voxel::BrickCoord brick;
        if (!b.voxels->pool_brick(i, level, brick) || level != 0) continue;
        const DVec3 lo = b.voxels->clipmap().brick_min(0, brick);
        if (lo.x <= 1.0 && lo.x + 2.0 >= -1.0 && lo.y <= 1.0 && lo.y + 2.0 >= -1.0 && lo.z <= 1.0 && lo.z + 2.0 >= -1.0) near_them.insert(i);
    }
    GIANT_CHECK(near_them.size() >= 4 && near_them.size() <= 16);
    std::vector<u32> either[2];
    for (const bool hers_first : {true, false}) {
        const VoxelBodyChange boxes[2] = {hers_first ? hers : theirs, hers_first ? theirs : hers};
        either[hers_first ? 0 : 1] =
            lit_for_boxes(boxes, 4 * static_cast<u32>(coarse.size() + near_them.size()), coarse_again, fine_again, both);
        u32 sum = 0;
        for (const u32 i : near_them) sum += either[hers_first ? 0 : 1][i];
        GIANT_CHECK(sum >= 2 * near_them.size());
        GIANT_CHECK(fine_again > sum); // (and her fine ones theirs)
    }
    GIANT_CHECK(either[0] == either[1]);
}

GIANT_TEST("gi light: the bricks a frame are held to the GPU time, between the least and the most") {
    VoxelLightBudget b;
    // Nothing measured, or no time cap: the most.
    GIANT_CHECK(b.bricks(256, 1.5f) == 256);
    GIANT_CHECK(b.ms_per_brick() == 0.0f && b.fixed_ms() == 0.0f);
    // Too few bricks to tell, or a bad time: left out.
    b.measured(1.0f, 4);
    b.measured(-1.0f, 100);
    b.measured(std::numeric_limits<float>::quiet_NaN(), 100);
    GIANT_CHECK(b.ms_per_brick() == 0.0f && b.bricks(256, 1.5f) == 256);
    // Nothing varied before the first measure.
    GIANT_CHECK(b.vary(100) == 100);
    // A first measure, before the fit: the time over the bricks.
    b.measured(1.28f, 256);
    GIANT_CHECK(std::abs(b.ms_per_brick() - 0.005f) < 1e-6f && b.fixed_ms() == 0.0f);
    GIANT_CHECK(b.bricks(256, 1.5f) == 256);
    GIANT_CHECK(b.bricks(256, 0.0f) == 256 && b.bricks(256, -1.0f) == 256);
    GIANT_CHECK(b.bricks(256, std::numeric_limits<float>::quiet_NaN()) == 256);
    // Never under the least, nor over the most.
    GIANT_CHECK(b.bricks(256, 0.001f) == k_voxel_light_least);
    GIANT_CHECK(b.bricks(16, 0.001f) == 16);
    GIANT_CHECK(b.bricks(256, 100.0f) == 256);
    b.forget();
    GIANT_CHECK(b.ms_per_brick() == 0.0f && b.bricks(256, 1.5f) == 256);

    // Frames as the renderer has them, the pass's time from `ms(bricks)`:
    // the bricks allowed at the end, and the count of each in the last 64.
    const auto run = [](VoxelLightBudget& budget, int frames, auto ms) {
        u32 allowed = 256;
        u32 doubled = 0;
        for (int i = 0; i < frames; ++i) {
            allowed = budget.bricks(256, 1.5f);
            const u32 lit = budget.vary(allowed);
            if (i >= frames - 64 && lit != allowed) ++doubled;
            budget.measured(ms(lit), lit);
        }
        return std::pair<u32, u32>{allowed, doubled};
    };
    // A town: 256 bricks in 1.28 ms fits 1.5 ms.
    {
        VoxelLightBudget town;
        const auto [allowed, varied] = run(town, 400, [](u32 n) { return 0.005f * static_cast<float>(n); });
        GIANT_CHECK(allowed == 256);
        GIANT_CHECK(varied == 4); // (half)
        GIANT_CHECK(std::abs(town.ms_per_brick() - 0.005f) < 5e-4f && town.fixed_ms() < 0.05f);
    }
    // A forest on a mainstream card: each brick dear, the time in step
    // with them (7.9 ms for 256): about 50 fit.
    {
        VoxelLightBudget forest;
        const auto [allowed, varied] = run(forest, 400, [](u32 n) { return 0.0309f * static_cast<float>(n); });
        GIANT_CHECK(allowed >= 46 && allowed <= 52);
        GIANT_CHECK(varied == 4);
        GIANT_CHECK(forest.fixed_ms() < 0.2f);
    }
    // A forest on a big GPU: the bricks lit side by side, the pass about
    // its slowest brick's time however few (5 ms, and a little a brick).
    // Fewer would save nothing: all of them (it sank to the least, 32,
    // when the time was split over the bricks).
    {
        VoxelLightBudget big;
        const auto [allowed, varied] = run(big, 400, [](u32 n) { return 5.0f + 0.001f * static_cast<float>(n); });
        GIANT_CHECK(allowed == 256);
        GIANT_CHECK(std::abs(big.fixed_ms() - 5.0f) < 0.1f && big.ms_per_brick() < 0.002f);
        (void)varied;
    }
    // Both: 1 ms fixed and 0.01 a brick: 50 bricks fill the other 0.5 ms.
    {
        VoxelLightBudget both;
        const auto [allowed, varied] = run(both, 400, [](u32 n) { return 1.0f + 0.01f * static_cast<float>(n); });
        GIANT_CHECK(allowed >= 45 && allowed <= 55);
        GIANT_CHECK(std::abs(both.fixed_ms() - 1.0f) < 0.15f);
        (void)varied;
    }
    // The dense wood on an RTX 5090: 1.4 ms fixed, 0.003 a brick, and timings that jitter with a long
    // frame now and then. (It read the noise as dear bricks and sat at the least, 32: a round of the
    // pool took up to 15 s.)
    {
        VoxelLightBudget wood;
        u32 seed = 1;
        u64 sum = 0;
        for (int i = 0; i < 3000; ++i) {
            const u32 lit = wood.vary(wood.bricks(256, 1.5f));
            seed = seed * 1664525u + 1013904223u;
            const float jitter = (static_cast<float>(seed >> 16) / 65535.0f - 0.5f) * 0.4f;
            wood.measured(1.4f + 0.003f * static_cast<float>(lit) + jitter + (i % 53 == 0 ? 0.8f : 0.0f), lit);
            if (i >= 1000) sum += lit;
        }
        std::printf("    in a dense wood: %.0f bricks a frame\n", static_cast<double>(sum) / 2000.0);
        GIANT_CHECK(sum / 2000 >= 90 && sum / 2000 <= 160);
    }
    // Out of a forest into a town, on a mainstream card, with only the frames whose count is the last
    // one's measured (as the renderer does): the bricks come back within seconds.
    {
        VoxelLightBudget walk;
        u32 seed = 7, last = 0;
        const auto go = [&](int frames, float fixed, float each) {
            u32 allowed = 0;
            for (int i = 0; i < frames; ++i) {
                allowed = walk.bricks(256, 1.5f);
                const u32 lit = walk.vary(allowed);
                seed = seed * 1664525u + 1013904223u;
                const float jitter = 1.0f + (static_cast<float>(seed >> 16) / 65535.0f - 0.5f) * 0.1f;
                if (lit == last) walk.measured((fixed + each * static_cast<float>(lit)) * jitter, lit);
                last = lit;
            }
            return allowed;
        };
        const u32 forest = go(1000, 1.4f, 0.03f);
        const u32 town = go(600, 0.5f, 0.005f);
        std::printf("    forest %u bricks a frame, then the town %u\n", forest, town);
        GIANT_CHECK(forest <= 40 && town >= 150);
    }
    // Over the time however few, and each brick dear: the least.
    {
        VoxelLightBudget dear;
        const auto [allowed, varied] = run(dear, 400, [](u32 n) { return 2.0f + 0.02f * static_cast<float>(n); });
        GIANT_CHECK(allowed == k_voxel_light_least);
        (void)varied;
    }
}

GIANT_TEST("gi light: the renderer lights voxels in the lit views and the voxel view only") {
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
    std::vector<Instance> instances(2);
    instances[0].mesh = renderer->builtin(BuiltinMesh::plane);
    instances[0].scale = {40.0f, 1.0f, 40.0f};
    instances[1].mesh = renderer->builtin(BuiltinMesh::cube);
    instances[1].position = {0.0, 1.0, -4.0};
    FrameInput frame;
    frame.instances = instances;
    frame.view.position = {0.0, 2.0, 0.0};
    frame.settings.voxel_ms_per_frame = 1000.0f;
    frame.settings.gi_bricks_per_frame = 4;
    const auto draw = [&] {
        rhi::CommandList* cmd = device->begin_frame(nullptr);
        renderer->render(*cmd, target, frame);
        device->end_frame();
        return renderer->last_stats();
    };
    // The scene's bricks made first, unlit: how many frames that takes goes by the clock (a busy machine).
    frame.settings.gi = false;
    RenderStats st = draw();
    for (int i = 0; i < 2000 && st.voxel_pending > 0; ++i) st = draw();
    GIANT_CHECK(!st.gi && st.voxel_pending == 0);
    frame.settings.gi = true;
    st = draw();
    GIANT_CHECK(st.gi && st.voxel_bricks > 4);
    GIANT_CHECK(st.gi_cleared == st.voxel_bricks && st.gi_lit == 4 && st.gi_waiting == st.voxel_bricks - 4);
    // (The most, under the default time cap: the null device's timings are 0, and 4 bricks are too few to tell by.)
    GIANT_CHECK(st.gi_allowed == 4 && st.gi_ms_per_brick == 0.0f);
    const auto timed = [&] {
        for (const rhi::GpuTiming& t : device->gpu_timings()) if (t.name == std::string("gi")) return true;
        return false;
    };
    GIANT_CHECK(timed());
    st = draw();
    GIANT_CHECK(st.gi && st.gi_cleared == 0 && st.gi_lit == 4);
    frame.settings.debug_view = DebugView::lighting;
    GIANT_CHECK(draw().gi);
    frame.settings.debug_view = DebugView::voxels;
    GIANT_CHECK(draw().gi);
    frame.settings.debug_view = DebugView::clusters;
    st = draw();
    GIANT_CHECK(!st.gi && st.gi_lit == 0 && !timed());
    // Back in the lit view, nothing was placed meanwhile: nothing cleared.
    frame.settings.debug_view = DebugView::lit;
    st = draw();
    GIANT_CHECK(st.gi && st.gi_cleared == 0 && st.gi_lit == 4);
    // Off, or with the voxel world off: none.
    frame.settings.gi = false;
    st = draw();
    GIANT_CHECK(!st.gi && st.gi_allowed == 0);
    frame.settings.gi = true;
    frame.settings.voxel_world = false;
    GIANT_CHECK(!draw().gi);
    device->destroy(target);
}
