// The land over the voxel world's bricks (src/voxel_ground.h): what is under it, and never what is not.
#include "voxel_ground.h"

#include "giant_test.h"

#include <algorithm>
#include <cmath>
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

GIANT_TEST("voxel ground: hills and cliffs are never taken for under the ground") {
    const voxel::Clipmap clip;
    Land land;
    land.rule = [](double x, double z) {
        return 30.0 * std::sin(x * 0.021) * std::cos(z * 0.017) + 6.0 * std::sin(x * 0.11 + z * 0.07) + (x > 40.0 ? 25.0 : 0.0);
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
    // (Between the heights asked it may stand a little over: less than the half voxel a cone starts over it.)
    GIANT_CHECK(worst < 0.5);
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
