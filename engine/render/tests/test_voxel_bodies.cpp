// Characters in the voxel world's light (src/voxel_bodies.h): which
// capsules each voxel brick lit this frame takes.
#include "voxel_bodies.h"

#include "occluders.h"

#include "giant_test.h"

#include <algorithm>
#include <cmath>
#include <vector>

using namespace giant;
using namespace giant::render;

namespace {

Occluder capsule(const DVec3& a, const DVec3& b, float radius, const Vec3& albedo = {0.5f, 0.5f, 0.5f}) {
    Occluder o;
    o.a = a;
    o.b = b;
    o.radius = radius;
    o.albedo = albedo;
    return o;
}

// A job for the brick holding `p` on `level`.
gpu::LightJob job_at(const voxel::Clipmap& c, u32 level, const DVec3& p) {
    const voxel::BrickCoord b = c.brick_at(level, p);
    gpu::LightJob j{};
    j.index = 7;
    j.level = level;
    j.lamp_first = 3;
    j.lamp_count = 2;
    j.brick[0] = b.x;
    j.brick[1] = b.y;
    j.brick[2] = b.z;
    return j;
}

u32 count_of(const gpu::LightJob& j) { return static_cast<u32>(j.brick[3]) & 15u; }

// The radii of the bodies a job lists, in its order.
std::vector<float> radii(const VoxelBodies& v, const gpu::LightJob& j) {
    std::vector<float> out;
    const u32 first = static_cast<u32>(j.brick[3]) >> 4;
    for (u32 k = 0; k < count_of(j); ++k) out.push_back(v.bodies()[v.entries()[first + k]].radius);
    return out;
}

} // namespace

GIANT_TEST("voxel bodies: a brick takes the capsules near it, camera-relative, and no others") {
    const voxel::Clipmap clipmap;
    const DVec3 camera{1000.0, 0.0, -500.0};
    const DVec3 here = camera + DVec3{3.0, 1.0, 3.0};
    VoxelBodies bodies;
    std::vector<gpu::LightJob> jobs{job_at(clipmap, 0, here)};
    // None: the jobs as they were.
    bodies.list({}, jobs, clipmap, camera, {0.0f, 1.0f, 0.0f});
    GIANT_CHECK(bodies.jobs().size() == 1 && bodies.jobs()[0].brick[3] == 0 && bodies.entries().empty() && bodies.listed() == 0);
    // A leg in the brick (radius 0.1), one 30 m off to the side, and one that is no number.
    std::vector<Occluder> list{capsule(here, here + DVec3{0.0, 0.5, 0.0}, 0.1f, {1.0f, 0.25f, 2.0f}),
                               capsule(here + DVec3{30.0, 0.0, 0.0}, here + DVec3{30.0, 0.5, 0.0}, 0.1f),
                               capsule(here, here + DVec3{0.0, std::nan(""), 0.0}, 0.1f), capsule(here, here, 0.0f)};
    bodies.list(list, jobs, clipmap, camera, {});
    const gpu::LightJob& j = bodies.jobs()[0];
    GIANT_CHECK(count_of(j) == 1 && bodies.listed() == 1 && bodies.bodies().size() == 1);
    GIANT_CHECK(j.index == 7 && j.lamp_first == 3 && j.lamp_count == 2); // the rest of the job kept
    if (bodies.bodies().size() == 1) {
        const gpu::VoxelBody& g = bodies.bodies()[0];
        GIANT_CHECK(std::fabs(g.a[0] - 3.0f) < 1e-4f && std::fabs(g.a[1] - 1.0f) < 1e-4f && std::fabs(g.b[1] - 1.5f) < 1e-4f);
        GIANT_CHECK(g.radius == 0.1f && g.weight == 0.0f);
        GIANT_CHECK(g.albedo[0] == 1.0f && g.albedo[1] == 0.25f && g.albedo[2] == 1.0f); // held within 0 to 1
    }
    // Two bricks sharing a body list it once.
    jobs.push_back(job_at(clipmap, 0, here + DVec3{0.0, 2.0, 0.0}));
    bodies.list(list, jobs, clipmap, camera, {});
    GIANT_CHECK(count_of(bodies.jobs()[0]) == 1 && count_of(bodies.jobs()[1]) == 1 && bodies.bodies().size() == 1 &&
                bodies.entries().size() == 2);
}

GIANT_TEST("voxel bodies: a capsule between a brick and the sun is taken first; one down-sun of it is not") {
    const voxel::Clipmap clipmap;
    const DVec3 camera{0.0, 0.0, 0.0};
    const DVec3 here{5.0, 1.0, 5.0};
    VoxelBodies bodies;
    const std::vector<gpu::LightJob> jobs{job_at(clipmap, 0, here)};
    const Vec3 sun = normalize_or_zero(Vec3{1.0f, 1.0f, 0.0f});
    const DVec3 up_sun = here + DVec3{20.0, 20.0, 0.0};
    const DVec3 down_sun = here - DVec3{20.0, 20.0, 0.0};
    // Small ones 28 m off (out of reach): the one towards the sun shades the brick.
    std::vector<Occluder> list{capsule(down_sun, down_sun + DVec3{0.0, 0.5, 0.0}, 0.3f),
                               capsule(up_sun, up_sun + DVec3{0.0, 0.5, 0.0}, 0.2f)};
    bodies.list(list, jobs, clipmap, camera, sun);
    GIANT_CHECK(radii(bodies, bodies.jobs()[0]) == std::vector<float>{0.2f});
    // Without a sun: neither.
    bodies.list(list, jobs, clipmap, camera, {});
    GIANT_CHECK(count_of(bodies.jobs()[0]) == 0);
    // Past the distance small shadows are looked for: not taken; a giant's limb is, however far.
    const DVec3 far_up = here + DVec3{300.0, 300.0, 0.0};
    list = {capsule(far_up, far_up + DVec3{0.0, 0.5, 0.0}, 0.2f)};
    bodies.list(list, jobs, clipmap, camera, sun);
    GIANT_CHECK(count_of(bodies.jobs()[0]) == 0);
    list = {capsule(far_up, far_up + DVec3{0.0, 40.0, 0.0}, 8.0f)};
    bodies.list(list, jobs, clipmap, camera, sun);
    GIANT_CHECK(radii(bodies, bodies.jobs()[0]) == std::vector<float>{8.0f});
    if (!bodies.bodies().empty()) GIANT_CHECK(bodies.bodies()[0].weight == 1.0f);
    // A shadow caster comes before a nearer capsule that only hides sky.
    list = {capsule(here, here + DVec3{0.0, 0.2, 0.0}, 0.3f), capsule(far_up, far_up + DVec3{0.0, 40.0, 0.0}, 8.0f)};
    // (the near one lies on the brick's own ray to the sun too: move it off it)
    list[0].a = here + DVec3{-1.5, 0.0, 1.5};
    list[0].b = here + DVec3{-1.5, 0.2, 1.5};
    bodies.list(list, jobs, clipmap, camera, sun);
    GIANT_CHECK(count_of(bodies.jobs()[0]) == 2);
    if (count_of(bodies.jobs()[0]) == 2) GIANT_CHECK(radii(bodies, bodies.jobs()[0])[0] == 8.0f);
}

GIANT_TEST("voxel bodies: thin capsules do not count on coarse levels, and a brick keeps the twelve that matter most") {
    const voxel::Clipmap clipmap;
    const DVec3 camera{0.0, 0.0, 0.0};
    const DVec3 here{5.0, 1.0, 5.0};
    VoxelBodies bodies;
    // Level 4: 4 m voxels. An arm (5 cm) does not count there, a 2 m limb does.
    std::vector<gpu::LightJob> jobs{job_at(clipmap, 4, here)};
    std::vector<Occluder> list{capsule(here, here + DVec3{0.0, 0.5, 0.0}, 0.05f), capsule(here, here + DVec3{0.0, 9.0, 0.0}, 2.0f)};
    bodies.list(list, jobs, clipmap, camera, {});
    GIANT_CHECK(radii(bodies, bodies.jobs()[0]) == std::vector<float>{2.0f});
    // Twenty in one fine brick: the twelve covering most (the widest, at the same place).
    jobs = {job_at(clipmap, 0, here)};
    list.clear();
    for (int i = 0; i < 20; ++i) {
        list.push_back(capsule(here, here + DVec3{0.0, 0.5, 0.0}, 0.1f + 0.01f * static_cast<float>(i)));
    }
    bodies.list(list, jobs, clipmap, camera, {});
    const std::vector<float> kept = radii(bodies, bodies.jobs()[0]);
    GIANT_CHECK(kept.size() == k_max_voxel_bodies);
    GIANT_CHECK(std::all_of(kept.begin(), kept.end(), [](float r) { return r > 0.175f; }));
    GIANT_CHECK(std::is_sorted(kept.begin(), kept.end(), [](float a, float b) { return a > b; }));
}

GIANT_TEST("voxel bodies: the voxel light takes a capsule's shade from the pixels' pass as it grows") {
    GIANT_CHECK(voxel_body_weight(0.1f) == 0.0f && voxel_body_weight(0.5f) == 0.0f && voxel_body_weight(1.5f) == 1.0f &&
                voxel_body_weight(50.0f) == 1.0f);
    GIANT_CHECK(std::fabs(voxel_body_weight(1.0f) - 0.5f) < 1e-6f);
    // The pixels' pass: a small capsule whole, a middling one weakened, a giant's left out.
    std::vector<Occluder> list{capsule({0.0, 0.0, -3.0}, {0.0, 0.5, -3.0}, 0.1f), capsule({1.0, 0.0, -3.0}, {1.0, 0.5, -3.0}, 1.0f),
                               capsule({0.0, 0.0, -6.0}, {0.0, 3.0, -6.0}, 3.0f)};
    const Mat4 view{};
    geometry::Frustum everything{};
    for (auto& plane : everything.planes) plane = {0.0f, 0.0f, 0.0f, 1.0f};
    std::vector<gpu::GpuOccluder> out;
    std::vector<std::pair<float, u32>> scratch;
    pick_occluders(list, {}, view, everything, out, scratch, false);
    GIANT_CHECK(out.size() == 3 && std::all_of(out.begin(), out.end(), [](const gpu::GpuOccluder& g) { return (g.albedo >> 24) == 0u; }));
    pick_occluders(list, {}, view, everything, out, scratch, true);
    GIANT_CHECK(out.size() == 2);
    if (out.size() == 2) {
        u32 weak[2] = {out[0].albedo >> 24, out[1].albedo >> 24};
        std::sort(weak, weak + 2);
        GIANT_CHECK(weak[0] == 0u && weak[1] == 63u);
    }
}
