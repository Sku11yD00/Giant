// Characters in the voxel world's light (src/voxel_bodies.h): which
// capsules each voxel brick lit this frame takes.
#include "voxel_bodies.h"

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
        GIANT_CHECK(g.radius == 0.1f);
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

GIANT_TEST("voxel bodies: capsules far outside the levels they count on are left out, giants never") {
    const voxel::Clipmap clipmap;
    const DVec3 camera{0.0, 0.0, 0.0};
    VoxelBodies bodies;
    // An arm (5 cm) counts on the finest level only: 800 m away it is on no brick of it, and not listed
    // even by a brick there on a coarse level (which it is too thin for anyway).
    const DVec3 there{800.0, 1.0, 0.0};
    const std::vector<gpu::LightJob> jobs{job_at(clipmap, 0, {1.0, 1.0, 1.0}), job_at(clipmap, 5, there)};
    std::vector<Occluder> list{capsule(there, there + DVec3{0.0, 0.5, 0.0}, 0.05f)};
    bodies.list(list, jobs, clipmap, camera, {});
    GIANT_CHECK(bodies.entries().empty() && bodies.listed() == 0);
    // A leg (10 cm) is taken by the fine brick it shades from 60 m up-sun, at the window's edge.
    const Vec3 east = normalize_or_zero(Vec3{1.0f, 1.0f, 0.0f});
    const DVec3 edge{30.0, 1.0, 1.0};
    const std::vector<gpu::LightJob> at_edge{job_at(clipmap, 0, edge)};
    list = {capsule(edge + DVec3{42.0, 42.0, 0.0}, edge + DVec3{42.0, 42.5, 0.0}, 0.1f)};
    bodies.list(list, at_edge, clipmap, camera, east);
    GIANT_CHECK(count_of(bodies.jobs()[0]) == 1);
    // A giant's leg there is taken by the coarse brick it stands in.
    list = {capsule(there, there + DVec3{0.0, 60.0, 0.0}, 12.0f)};
    bodies.list(list, jobs, clipmap, camera, {});
    GIANT_CHECK(count_of(bodies.jobs()[0]) == 0 && count_of(bodies.jobs()[1]) == 1);
    // Sizes past the limits: held to 1000 m wide, left out when longer than 20 km.
    list = {capsule(there, there + DVec3{0.0, 60.0, 0.0}, 5000.0f), capsule(there, there + DVec3{0.0, 30'000.0, 0.0}, 12.0f)};
    bodies.list(list, jobs, clipmap, camera, {});
    GIANT_CHECK(bodies.bodies().size() == 1);
    if (bodies.bodies().size() == 1) GIANT_CHECK(bodies.bodies()[0].radius == k_voxel_body_max_radius);
}

GIANT_TEST("voxel bodies: where bodies changed is kept as boxes for a while; bodies standing still give none") {
    VoxelBodies bodies;
    const Vec3 sun = normalize_or_zero(Vec3{1.0f, 1.0f, 0.0f});
    const DVec3 here{100.0, 1.0, 100.0};
    std::vector<Occluder> list{capsule(here, here + DVec3{0.0, 0.5, 0.0}, 0.2f)};
    // New: a box round what it reaches (8 radii) and the ground its shadow falls on, down-sun.
    bodies.track(list, sun);
    GIANT_CHECK(bodies.changes().size() == 1);
    if (bodies.changes().size() == 1) {
        const VoxelBodyChange& c = bodies.changes()[0];
        GIANT_CHECK(c.lo.x <= here.x - 1.6 && c.hi.x >= here.x + 1.6 && c.hi.y >= here.y + 2.1 && c.lo.z <= here.z - 1.6);
        GIANT_CHECK(c.lo.x <= here.x - 7.0 && c.lo.y <= here.y - 7.0 && c.hi.x < here.x + 3.0); // the shadow's side; no wider
        GIANT_CHECK(std::fabs(c.voxel - 0.8) < 1e-6); // bricks with voxels up to four radii
    }
    // Standing still (breathing: a few centimetres): no new box, and the old one runs out.
    for (u32 i = 0; i < k_voxel_body_change_frames; ++i) {
        list[0].b.y = here.y + 0.49 + 0.01 * static_cast<double>(i % 3); // (1.49 to 1.51: across a round number)
        list[0].a.x = here.x - 0.02 + 0.02 * static_cast<double>(i % 3);
        bodies.track(list, sun);
        GIANT_CHECK(bodies.changes().size() == 1);
    }
    bodies.track(list, sun);
    GIANT_CHECK(bodies.changes().empty());
    // A step: a box round where it was and is.
    list[0].a.x += 1.0;
    list[0].b.x += 1.0;
    bodies.track(list, sun);
    GIANT_CHECK(bodies.changes().size() == 1);
    if (bodies.changes().size() == 1) GIANT_CHECK(bodies.changes()[0].hi.x >= here.x + 2.6 && bodies.changes()[0].lo.x <= here.x - 1.6);
    // One coming into the middle of the list, or leaving it, is a change where it is; the others are none.
    list.push_back(capsule(here + DVec3{500.0, 0.0, 0.0}, here + DVec3{500.0, 0.5, 0.0}, 0.2f));
    for (u32 i = 0; i <= k_voxel_body_change_frames + 1; ++i) bodies.track(list, sun);
    GIANT_CHECK(bodies.changes().empty());
    const DVec3 between = here + DVec3{200.0, 0.0, 0.0};
    list.insert(list.begin() + 1, capsule(between, between + DVec3{0.0, 0.5, 0.0}, 0.2f));
    bodies.track(list, sun);
    GIANT_CHECK(bodies.changes().size() == 1);
    if (bodies.changes().size() == 1) GIANT_CHECK(bodies.changes()[0].lo.x > here.x + 150.0 && bodies.changes()[0].hi.x < here.x + 250.0);
    for (u32 i = 0; i <= k_voxel_body_change_frames; ++i) bodies.track(list, sun);
    GIANT_CHECK(bodies.changes().empty());
    list.erase(list.begin());
    bodies.track(list, sun);
    GIANT_CHECK(bodies.changes().size() == 1);
    if (bodies.changes().size() == 1) GIANT_CHECK(bodies.changes()[0].hi.x < here.x + 50.0);
    bodies.track({}, sun);
    GIANT_CHECK(bodies.changes().size() == 3);
    // A crowd on the move: never more boxes than the limit.
    list.clear();
    for (int i = 0; i < 200; ++i) list.push_back(capsule({i * 50.0, 1.0, 0.0}, {i * 50.0, 1.5, 0.0}, 0.2f));
    bodies.track(list, sun);
    GIANT_CHECK(bodies.changes().size() == k_voxel_body_changes);
    for (const VoxelBodyChange& c : bodies.changes()) GIANT_CHECK(c.hi.x - c.lo.x < 40.0); // (none grown round the rest)
    // Forgotten (global illumination off): none; the next look takes every body as new.
    bodies.forget();
    GIANT_CHECK(bodies.changes().empty());
    list.resize(1);
    bodies.track(list, sun);
    GIANT_CHECK(bodies.changes().size() == 1);
    // A giant's limb (15 m thick): what is the same place for it is larger, a quarter of that.
    // Her breath (a metre) and a sway of 3 m are none; a step of 25 m is; grown a tenth is none, grown
    // on past a quarter is.
    bodies.forget();
    const DVec3 far_off{4000.0, 100.0, 0.0};
    list.assign(1, capsule(far_off, far_off + DVec3{0.0, 80.0, 0.0}, 15.0f));
    for (u32 i = 0; i <= k_voxel_body_change_frames + 1; ++i) bodies.track(list, sun);
    GIANT_CHECK(bodies.changes().empty());
    for (u32 i = 0; i < 6; ++i) {
        list[0].a.x = far_off.x + (i % 2 == 0 ? 1.0 : 3.0);
        list[0].b.y = far_off.y + 80.0 + static_cast<double>(i % 3);
        bodies.track(list, sun);
        GIANT_CHECK(bodies.changes().empty());
    }
    list[0].radius = 16.5f;
    bodies.track(list, sun);
    GIANT_CHECK(bodies.changes().empty());
    list[0].radius = 21.0f;
    bodies.track(list, sun);
    GIANT_CHECK(bodies.changes().size() == 1);
    for (u32 i = 0; i <= k_voxel_body_change_frames + 1; ++i) bodies.track(list, sun);
    GIANT_CHECK(bodies.changes().empty());
    list[0].a.x += 25.0;
    list[0].b.x += 25.0;
    bodies.track(list, sun);
    GIANT_CHECK(bodies.changes().size() >= 1);
}

GIANT_TEST("voxel bodies: a giant's limbs share a few boxes, and a crowd on the move does not take them") {
    const Vec3 sun = normalize_or_zero(Vec3{1.0f, 1.0f, 0.0f});
    // Her: thirty limbs 10 m thick and 50 m long (with their ends) over a body 100 m tall and 40 m wide.
    std::vector<Occluder> her;
    for (int i = 0; i < 30; ++i) {
        const DVec3 at{1000.0 + (i % 5) * 10.0, 5.0 + (i / 5) * 12.0, 1000.0 + (i % 3) * 8.0};
        her.push_back(capsule(at, at + DVec3{0.0, 40.0, 0.0}, 5.0f));
    }
    std::vector<Occluder> crowd;
    for (int i = 0; i < 200; ++i) crowd.push_back(capsule({i * 50.0, 1.0, 0.0}, {i * 50.0, 1.5, 0.0}, 0.2f));
    const auto hers = [](const VoxelBodies& bodies) {
        u32 n = 0;
        for (const VoxelBodyChange& c : bodies.changes()) n += c.size > 0 ? 1u : 0u;
        return n;
    };
    for (const bool her_first : {true, false}) {
        VoxelBodies bodies;
        std::vector<Occluder> list = her_first ? her : crowd;
        list.insert(list.end(), her_first ? crowd.begin() : her.begin(), her_first ? crowd.end() : her.end());
        bodies.track(list, sun);
        // Every place is taken, a few of them hers: cells of 128 m (twice a limb's 50 m fits), whichever came first.
        GIANT_CHECK(bodies.changes().size() == k_voxel_body_changes);
        const u32 boxes = hers(bodies);
        GIANT_CHECK(boxes >= 1 && boxes <= 8);
        for (const VoxelBodyChange& c : bodies.changes()) {
            if (c.size == 0) {
                GIANT_CHECK(c.hi.x - c.lo.x < 40.0);
                continue;
            }
            GIANT_CHECK(c.size == 2 && std::fabs(c.voxel - 20.0) < 1e-6 && std::fabs(c.first - 2.5) < 1e-6);
        }
        // A stride (30 m), the crowd walking on: still hers, as few.
        for (Occluder& o : list) {
            const double by = o.radius > 1.0f ? 30.0 : 1.0;
            o.a.x += by;
            o.b.x += by;
        }
        bodies.track(list, sun);
        GIANT_CHECK(bodies.changes().size() == k_voxel_body_changes);
        GIANT_CHECK(hers(bodies) >= boxes && hers(bodies) <= 8);
        // She stands; the crowd walks on for a second: her boxes are older than theirs and stay, as wide.
        const u32 standing = hers(bodies);
        double wide = 0.0;
        for (const VoxelBodyChange& c : bodies.changes()) wide += c.size > 0 ? c.hi.x - c.lo.x : 0.0;
        for (int frame = 0; frame < 60; ++frame) {
            for (Occluder& o : list) {
                if (o.radius > 1.0f) continue;
                o.a.x += 1.0;
                o.b.x += 1.0;
            }
            bodies.track(list, sun);
            double now = 0.0;
            for (const VoxelBodyChange& c : bodies.changes()) now += c.size > 0 ? c.hi.x - c.lo.x : 0.0;
            GIANT_CHECK(hers(bodies) == standing && now == wide);
        }
    }
    // A herd of giants in every place: people still get half of them (the oldest of the giants' make way),
    // but not those of the frame itself.
    VoxelBodies bodies;
    std::vector<Occluder> herd;
    for (int i = 0; i < 40; ++i) herd.push_back(capsule({i * 1000.0, 5.0, 5000.0}, {i * 1000.0, 45.0, 5000.0}, 5.0f));
    bodies.track(herd, sun);
    GIANT_CHECK(hers(bodies) == k_voxel_body_changes);
    std::vector<Occluder> all = herd;
    all.insert(all.end(), crowd.begin(), crowd.end());
    bodies.track(all, sun); // (the herd stands: its boxes are a frame old)
    GIANT_CHECK(bodies.changes().size() == k_voxel_body_changes && hers(bodies) == k_voxel_body_changes / 2);
    for (Occluder& o : all) {
        o.a.x += 30.0;
        o.b.x += 30.0;
    }
    bodies.track(all, sun); // (all move: the giants take the people's, and each other's from before)
    GIANT_CHECK(hers(bodies) == k_voxel_body_changes);
}
