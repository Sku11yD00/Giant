// The land over the voxel world's bricks (src/voxel_ground.h): what is under it, and never what is not.
#include "voxel_ground.h"

#include "giant_test.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <functional>
#include <vector>

using namespace giant;
using namespace giant::render;

namespace {

// A land by a rule: NaN is a hole, no land past `edge`.
struct Land final : GroundHeights {
    std::function<double(double, double)> rule;
    double edge = 1.0e9;
    u64 edited = 1;
    At height(double x, double z, double& height) const override {
        if (std::abs(x) > edge || std::abs(z) > edge) return At::none;
        const double h = rule(x, z);
        if (std::isnan(h)) return At::hole;
        height = h;
        return At::land;
    }
    u64 version() const override { return edited; }
};

gpu::LightJob job_at(const voxel::Clipmap& c, u32 level, const DVec3& p) {
    const voxel::BrickCoord b = c.brick_at(level, p);
    gpu::LightJob j{};
    j.level = level;
    j.brick[0] = b.x;
    j.brick[1] = b.y;
    j.brick[2] = b.z;
    return j;
}

// The land's height over a job's brick at (x, z), as voxel_light.slang blends it.
double over(const voxel::Clipmap& c, const gpu::LightJob& j, double x, double z) {
    const DVec3 lo = c.brick_min(j.level, {j.brick[0], j.brick[1], j.brick[2]});
    const double u = (x - lo.x) / c.brick_size(j.level);
    const double v = (z - lo.z) / c.brick_size(j.level);
    return lo.y + (j.ground[0] * (1 - u) + j.ground[1] * u) * (1 - v) + (j.ground[2] * (1 - u) + j.ground[3] * u) * v;
}

} // namespace

GIANT_TEST("voxel ground: level land lies over a tunnel's bricks at every level, and under none on it") {
    const voxel::Clipmap clip;
    Land land;
    land.rule = [](double, double) { return 1.5; };
    VoxelGround ground;
    std::vector<gpu::LightJob> jobs;
    for (u32 level = 0; level < clip.levels(); ++level) {
        jobs.push_back(job_at(clip, level, {-100.3, -15.0, 220.7}));
        jobs.push_back(job_at(clip, level, {-100.3, 8.0, 220.7}));
    }
    ground.fill(jobs, clip, &land);
    for (const gpu::LightJob& j : jobs) {
        const DVec3 lo = clip.brick_min(j.level, {j.brick[0], j.brick[1], j.brick[2]});
        for (const float g : j.ground) GIANT_CHECK(std::abs(lo.y + g - 1.5) < 1e-3);
    }
    // Kept: the same bricks ask nothing again until the land changes, and then the new land.
    const u64 asked = ground.asked();
    GIANT_CHECK(asked > 0);
    ground.fill(jobs, clip, &land);
    GIANT_CHECK(ground.asked() == asked);
    land.rule = [](double, double) { return -20.0; };
    ++land.edited;
    ground.fill(jobs, clip, &land);
    GIANT_CHECK(ground.asked() > asked);
    GIANT_CHECK(std::abs(over(clip, jobs[0], -100.3, 220.7) + 20.0) < 1e-3);
    // No land given, or past its edge: nothing is under it.
    ground.fill(jobs, clip, nullptr);
    for (const gpu::LightJob& j : jobs) GIANT_CHECK(j.ground[0] == VoxelGround::k_none && j.ground[3] == VoxelGround::k_none);
    land.edge = 50.0;
    ++land.edited;
    ground.fill(jobs, clip, &land);
    GIANT_CHECK(jobs[0].ground[0] == VoxelGround::k_none);
}

GIANT_TEST("land map: a hole's cells are the land round it, told apart") {
    Land land;
    land.rule = [](double x, double z) { return x * x + z * z < 30.0 * 30.0 ? std::nan("") : 12.0; };
    LandMap map;
    std::vector<float> out(usize{LandMap::k_side} * LandMap::k_side);
    const DVec3 eye{1.0, 40.0, -2.0};
    for (int k = 0; k < 16; ++k) map.update(&land, eye);
    map.write(eye, out);
    float cx = 0.0f, cz = 0.0f;
    map.corner(eye, cx, cz);
    u32 holes = 0;
    for (u32 j = 0; j < LandMap::k_side; ++j) {
        for (u32 i = 0; i < LandMap::k_side; ++i) {
            const double x = eye.x + cx + i * LandMap::k_cell, z = eye.z + cz + j * LandMap::k_cell;
            const bool hole = x * x + z * z < 30.0 * 30.0;
            holes += hole ? 1u : 0u;
            GIANT_CHECK(std::abs(out[usize{j} * LandMap::k_side + i] - (hole ? LandMap::k_hole : 0.0f) + 28.0f) < 0.1f);
        }
    }
    GIANT_CHECK(holes > 100);
}

GIANT_TEST("voxel ground: coarse bricks under a hole in the land are told, and no others") {
    const voxel::Clipmap clip;
    Land land;
    land.rule = [](double x, double z) { return x * x + z * z < 20.0 * 20.0 ? std::nan("") : 1.5; };
    VoxelGround ground;
    std::vector<gpu::LightJob> jobs;
    for (u32 level = 0; level < clip.levels(); ++level) {
        jobs.push_back(job_at(clip, level, {3.0, -15.0, 3.0}));
        jobs.push_back(job_at(clip, level, {-3000.0, -15.0, 3.0}));
    }
    for (int again = 0; again < 2; ++again) { // (and told again the same from what was kept)
        ground.fill(jobs, clip, &land);
        for (u32 level = 0; level < clip.levels(); ++level) {
            const u32 over_hole = jobs[usize{level} * 2].level;
            const u32 whole = jobs[usize{level} * 2 + 1].level;
            GIANT_CHECK(gpu::light_job_level(jobs[usize{level} * 2]) == level && gpu::light_job_level(jobs[usize{level} * 2 + 1]) == level);
            GIANT_CHECK(((over_hole & gpu::k_light_job_holes) != 0) == (level >= VoxelGround::k_holes_from));
            if (clip.brick_size(level) < 2000.0) GIANT_CHECK((whole & gpu::k_light_job_holes) == 0);
        }
    }
}

GIANT_TEST("voxel ground: hills and cliffs are never taken for under the ground") {
    const voxel::Clipmap clip;
    Land land;
    land.rule = [](double x, double z) {
        return 30.0 * std::sin(x * 0.021) * std::cos(z * 0.017) + 6.0 * std::sin(x * 0.11 + z * 0.07) + 25.0 * std::clamp(x - 41.0, 0.0, 1.0);
    };
    VoxelGround ground;
    std::vector<gpu::LightJob> jobs;
    for (u32 level = 0; level < std::min(clip.levels(), 6u); ++level) {
        for (int k = 0; k < 40; ++k) {
            const double x = -300.0 + 15.7 * k;
            const double z = 211.0 - 11.3 * k;
            jobs.push_back(job_at(clip, level, {x, land.rule(x, z), z}));
        }
    }
    ground.fill(jobs, clip, &land);
    double worst = 0.0; // how far over the land the blend stands, in voxels
    for (const gpu::LightJob& j : jobs) {
        const DVec3 lo = clip.brick_min(j.level, {j.brick[0], j.brick[1], j.brick[2]});
        const double size = clip.brick_size(j.level);
        for (int b = 0; b <= 16; ++b) {
            for (int a = 0; a <= 16; ++a) {
                const double x = lo.x + size * a / 16.0;
                const double z = lo.z + size * b / 16.0;
                worst = std::max(worst, (over(clip, j, x, z) - land.rule(x, z)) / (size / 8.0));
            }
        }
    }
    // (Between the heights asked it may stand a little over: less than the voxel that is not taken for under.)
    std::printf("the blend over the land at most %.2f voxels\n", worst);
    GIANT_CHECK(worst < 1.0);
}

GIANT_TEST("voxel ground: land under a brush is asked for again a share a frame, the old heights meanwhile") {
    const voxel::Clipmap clip;
    Land land;
    land.rule = [](double, double) { return 2.0; };
    VoxelGround ground;
    std::vector<gpu::LightJob> jobs;
    for (int k = 0; k < 400; ++k) jobs.push_back(job_at(clip, 0, {2.0 * k + 0.5, 0.5, 0.5}));
    ground.fill(jobs, clip, &land);
    ++land.edited;
    land.rule = [](double, double) { return 1.0; };
    const u64 before = ground.asked();
    ground.fill(jobs, clip, &land);
    GIANT_CHECK(ground.asked() - before >= u64{VoxelGround::k_again} * 9);
    GIANT_CHECK(ground.asked() - before < 250u * 9u); // (two columns in one place take turns)
    for (int k = 0; k < 6; ++k) ground.fill(jobs, clip, &land);
    for (const gpu::LightJob& j : jobs) {
        GIANT_CHECK(std::abs(clip.brick_min(0, {j.brick[0], j.brick[1], j.brick[2]}).y + j.ground[0] - 1.0) < 1e-3);
    }
}

GIANT_TEST("voxel ground: the land round the camera fills in, follows it and its changes, and rests") {
    Land land;
    land.rule = [](double x, double z) { return 0.1 * x - 0.05 * z; };
    LandMap map;
    std::vector<float> out(usize{LandMap::k_side} * LandMap::k_side);
    DVec3 eye{5000.3, 90.0, -7000.9};
    const auto settle = [&] {
        for (int k = 0; k < 9; ++k) {
            const u64 before = map.asked();
            map.update(&land, eye);
            GIANT_CHECK(map.asked() - before <= LandMap::k_a_frame);
        }
    };
    const auto right = [&] {
        map.write(eye, out);
        float cx = 0.0f, cz = 0.0f;
        map.corner(eye, cx, cz);
        for (u32 j = 0; j < LandMap::k_side; ++j) {
            for (u32 i = 0; i < LandMap::k_side; ++i) {
                const double want = land.rule(eye.x + cx + i * LandMap::k_cell, eye.z + cz + j * LandMap::k_cell) - eye.y;
                if (std::abs(out[usize{j} * LandMap::k_side + i] - want) > 1e-2) return false;
            }
        }
        return std::abs(cx + 256.0f) <= 4.0f && std::abs(cz + 256.0f) <= 4.0f;
    };
    GIANT_CHECK(!map.on());
    map.update(&land, eye);
    GIANT_CHECK(map.on());
    map.write(eye, out);
    GIANT_CHECK(out.back() == LandMap::k_unknown); // (not asked for yet)
    settle();
    GIANT_CHECK(right());
    const u64 rest = map.asked();
    map.update(&land, eye);
    GIANT_CHECK(map.asked() == rest);
    eye = eye + DVec3{9.0, 0.0, -13.0}; // two or three cells and three or four rows
    map.update(&land, eye);
    GIANT_CHECK(map.asked() - rest <= 7u * LandMap::k_side && right());
    land.rule = [](double x, double z) { return 7.0 + 0.01 * (x + z); };
    ++land.edited;
    settle();
    GIANT_CHECK(right());
    eye = {-90000.0, 20.0, 41000.0}; // a jump: nothing of the old place
    map.update(&land, eye);
    map.write(eye, out);
    GIANT_CHECK(out.back() == LandMap::k_unknown);
    settle();
    GIANT_CHECK(right());
    // Edited every frame: it still comes round to every cell.
    for (int k = 0; k < 9; ++k) {
        ++land.edited;
        if (k == 0) land.rule = [](double, double) { return -3.0; };
        map.update(&land, eye);
    }
    GIANT_CHECK(right());
    map.update(nullptr, eye);
    GIANT_CHECK(!map.on());
    map.update(&land, eye); // given again, nothing changed: known still
    GIANT_CHECK(map.on() && right());
}

GIANT_TEST("voxel ground: a hole takes the land round it, and the eye is under it only well down") {
    const voxel::Clipmap clip;
    Land land;
    land.rule = [](double x, double z) { return std::abs(x) < 6.0 && std::abs(z) < 6.0 ? std::nan("") : 4.0; };
    VoxelGround ground;
    std::vector<gpu::LightJob> jobs{job_at(clip, 0, {0.5, -10.0, 0.5}), job_at(clip, 2, {0.5, -10.0, 0.5})};
    ground.fill(jobs, clip, &land);
    GIANT_CHECK(std::abs(over(clip, jobs[0], 0.5, 0.5) - 4.0) < 1e-3);
    GIANT_CHECK(std::abs(over(clip, jobs[1], 0.5, 0.5) - 4.0) < 1e-3);
    GIANT_CHECK(under_ground(&land, {0.0, -11.0, 0.0}) == 1.0f);
    GIANT_CHECK(under_ground(&land, {0.0, 5.7, 0.0}) == 0.0f);
    GIANT_CHECK(under_ground(&land, {0.0, 3.5, 0.0}) == 0.0f); // (a cellar's top step)
    const float half = under_ground(&land, {20.0, 1.5, 0.0});
    GIANT_CHECK(std::abs(half - 0.5f) < 1e-4f);
    GIANT_CHECK(under_ground(nullptr, {0.0, -11.0, 0.0}) == 0.0f);
    land.edge = 10.0;
    GIANT_CHECK(under_ground(&land, {30.0, -11.0, 0.0}) == 0.0f);
}
