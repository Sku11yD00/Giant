// Lamps in the voxel world (src/voxel_lamps.h): which lamps each voxel
// brick lit this frame takes.
#include "voxel_lamps.h"
#include "lights.h"

#include "giant_test.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <vector>

using namespace giant;
using namespace giant::render;

namespace {

LocalLight lamp(const DVec3& p, float range, float intensity = 3.0f) {
    LocalLight l;
    l.position = p;
    l.range = range;
    l.intensity = intensity;
    return l;
}

// A job for the brick holding `p` on `level`.
gpu::LightJob job_at(const voxel::Clipmap& c, u32 level, const DVec3& p) {
    const voxel::BrickCoord b = c.brick_at(level, p);
    gpu::LightJob j{};
    j.index = 7;
    j.level = level;
    j.brick[0] = b.x;
    j.brick[1] = b.y;
    j.brick[2] = b.z;
    return j;
}

std::vector<u32> sources(const VoxelLamps& v, const gpu::LightJob& j, const std::vector<LocalLight>& lights,
                         const DVec3& camera) {
    // The lamps listed, as indices into `lights` (matched by position).
    std::vector<u32> out;
    for (u32 k = 0; k < j.lamp_count; ++k) {
        const gpu::Light& g = v.lights()[v.entries()[j.lamp_first + k]];
        for (u32 i = 0; i < lights.size(); ++i) {
            const Vec3 rel = to_camera_relative(lights[i].position, camera);
            if (std::fabs(rel.x - g.position[0]) < 1e-3f && std::fabs(rel.y - g.position[1]) < 1e-3f &&
                std::fabs(rel.z - g.position[2]) < 1e-3f) {
                out.push_back(i);
            }
        }
    }
    return out;
}

} // namespace

GIANT_TEST("voxel lamps: a brick takes the lamps reaching it, camera-relative, and not those that do not") {
    const voxel::Clipmap clip;
    const DVec3 camera{5000.0, 10.0, -3000.0};
    std::vector<LocalLight> lights{lamp({5001.0, 1.0, -3001.0}, 4.0f), lamp({5040.0, 1.0, -3001.0}, 4.0f),
                                   lamp({5001.0, 1.0, -2950.0}, 100.0f)};
    lights.push_back(lamp({5001.5, 1.0, -3001.0}, 4.0f, 0.0f)); // dark
    lights.push_back(lamp({std::numeric_limits<double>::quiet_NaN(), 0.0, 0.0}, 4.0f));
    std::vector<gpu::LightJob> jobs{job_at(clip, 0, {5001.0, 0.5, -3001.0}), job_at(clip, 0, {5040.0, 0.5, -3001.0}),
                                    job_at(clip, 0, {5020.0, 0.5, -3020.0})};
    VoxelLamps v;
    v.list(lights, jobs, clip, camera);
    GIANT_CHECK(v.jobs().size() == 3 && v.jobs()[0].index == 7);
    std::vector<u32> a = sources(v, v.jobs()[0], lights, camera);
    std::sort(a.begin(), a.end());
    GIANT_CHECK((a == std::vector<u32>{0, 2})); // its own, and the big one 50 m off
    GIANT_CHECK((sources(v, v.jobs()[1], lights, camera) == std::vector<u32>{2, 1}) ||
                (sources(v, v.jobs()[1], lights, camera) == std::vector<u32>{1, 2}));
    GIANT_CHECK((sources(v, v.jobs()[2], lights, camera) == std::vector<u32>{2}));
    GIANT_CHECK(v.lit() == 3); // each lamp's record once
    // A lamp's record is the renderer's (camera-relative).
    const gpu::Light& g = v.lights()[v.entries()[v.jobs()[2].lamp_first]];
    GIANT_CHECK(std::fabs(g.position[0] - 1.0f) < 1e-4f && std::fabs(g.range - 100.0f) < 1e-4f);
    // Nothing in reach: no lamps; no jobs: nothing.
    const std::vector<gpu::LightJob> far{job_at(clip, 0, {9000.0, 0.5, 0.0})};
    v.list(lights, far, clip, camera);
    GIANT_CHECK(v.jobs()[0].lamp_count == 0 && v.lit() == 0);
    v.list(lights, {}, clip, camera);
    GIANT_CHECK(v.jobs().empty() && v.lit() == 0);
}

GIANT_TEST("voxel lamps: a brick takes at most eight, the brightest there first") {
    const voxel::Clipmap clip;
    std::vector<LocalLight> lights;
    for (int i = 0; i < 20; ++i) lights.push_back(lamp({0.5 + 0.05 * i, 1.0, 0.5}, 10.0f, 1.0f + float(i)));
    const std::vector<gpu::LightJob> jobs{job_at(clip, 0, {0.5, 0.5, 0.5})};
    VoxelLamps v;
    v.list(lights, jobs, clip, {});
    GIANT_CHECK(v.jobs()[0].lamp_count == k_max_voxel_lamps);
    std::vector<u32> got = sources(v, v.jobs()[0], lights, {});
    std::sort(got.begin(), got.end());
    GIANT_CHECK((got == std::vector<u32>{12, 13, 14, 15, 16, 17, 18, 19}));
    v.drop();
    GIANT_CHECK(v.jobs()[0].lamp_count == 0 && v.lit() == 0);
}

GIANT_TEST("voxel lamps: what glows has places of its own beside the lamps', and is never one with a lamp") {
    const voxel::Clipmap clip;
    std::vector<LocalLight> lights;
    for (int i = 0; i < 24; ++i) {
        lights.push_back(lamp({1.0 + 0.2 * i, 1.0, 2.0}, 3.0f, i % 2 == 0 ? 3.0f : 30.0f));
        lights.back().glow = i % 2 == 0; // (the dimmer ones)
    }
    for (const u32 level : {0u, 3u}) {
        const std::vector<gpu::LightJob> jobs{job_at(clip, level, {2.0, 1.0, 2.0})};
        VoxelLamps v;
        v.list(lights, jobs, clip, {});
        const gpu::LightJob& j = v.jobs()[0];
        u32 glows = 0, listed = 0;
        for (u32 k = 0; k < j.lamp_count; ++k) {
            const u32 entry = v.entries()[j.lamp_first + k];
            if ((entry & gpu::k_lamp_entry_own) != 0) continue; // (for its own voxels' glow only)
            const gpu::Light& g = v.lights()[entry];
            glows += g.glow != 0 ? 1u : 0u;
            ++listed;
            // (A merged light's strength says of which it was made: a multiple of 3 under 30, or of 30.)
            GIANT_CHECK(g.glow != 0 ? g.color[0] < 37.0f : g.color[0] > 29.0f);
        }
        GIANT_CHECK(glows > 0 && glows < listed && listed - glows <= k_max_voxel_lamps);
        GIANT_CHECK(glows <= k_max_voxel_lamps + k_max_voxel_near_glows);
    }
}

GIANT_TEST("voxel lamps: coarse bricks and lamps bigger than the grid still find each other") {
    const voxel::Clipmap clip;
    std::vector<LocalLight> lights;
    // A town of lamps 2 km out, and one floodlight reaching 900 m.
    for (int i = 0; i < 50; ++i) lights.push_back(lamp({2000.0 + 7.0 * i, 3.0, 40.0 * (i % 5)}, 8.0f));
    lights.push_back(lamp({-500.0, 20.0, 0.0}, 900.0f, 50.0f));
    const std::vector<gpu::LightJob> jobs{job_at(clip, 9, {2100.0, 0.0, 50.0}), job_at(clip, 0, {-100.0, 0.5, 0.0})};
    VoxelLamps v;
    v.list(lights, jobs, clip, {});
    // The coarse brick holds 44 of the town's lamps (those from x = 2042 m
    // on): merged by eighths of it, all their light is there.
    const gpu::LightJob& coarse = v.jobs()[0];
    GIANT_CHECK(coarse.lamp_count >= 1 && coarse.lamp_count <= k_max_voxel_lamps && v.merged() >= 1);
    float total = 0.0f;
    for (u32 k = 0; k < coarse.lamp_count; ++k) {
        const gpu::Light& g = v.lights()[v.entries()[coarse.lamp_first + k]];
        total += std::max({g.color[0], g.color[1], g.color[2]});
        GIANT_CHECK(g.position[0] > 2040.0f && g.position[0] < 2350.0f && g.range >= 8.0f);
    }
    GIANT_CHECK(std::fabs(total - 44.0f * 3.0f) < 1e-2f);
    GIANT_CHECK((sources(v, v.jobs()[1], lights, {}) == std::vector<u32>{50}));
    GIANT_CHECK(v.lit() == 45); // the 44 merged and the floodlight
    // The same again (grid cells kept from before): the same lists.
    const std::vector<u32> first = v.entries();
    v.list(lights, jobs, clip, {});
    GIANT_CHECK(v.entries().size() == first.size());
}

GIANT_TEST("voxel lamps: a coarse brick merges its small lamps by eighth; big or outside lamps keep their own") {
    const voxel::Clipmap clip; // level 3: 2 m voxels, 16 m bricks; level 2: 1 m, 8 m
    std::vector<LocalLight> lights;
    for (int i = 0; i < 6; ++i) { // red, in the eighth nearest the origin
        LocalLight l = lamp({1.0 + i, 1.0, 2.0}, 3.0f);
        l.color = {1.0f, 0.0f, 0.0f};
        lights.push_back(l);
    }
    for (int i = 0; i < 6; ++i) { // blue spots shining down, in the +x eighth
        LocalLight l = lamp({9.0 + i, 1.0, 2.0}, 3.0f);
        l.color = {0.0f, 0.0f, 1.0f};
        l.kind = LightKind::spot;
        l.direction = {0.0f, -1.0f, 0.0f};
        l.outer_angle = 1.0471976f; // 60 degrees: half the light of a point
        lights.push_back(l);
    }
    LocalLight odd = lamp({3.0, 1.0, 3.0}, 3.0f);
    odd.range = std::numeric_limits<float>::infinity(); // (clamped: must not darken the rest)
    odd.color = {1.0f, 0.0f, 0.0f};
    lights.push_back(odd);
    lights.push_back(lamp({-700.0, 20.0, 0.0}, 900.0f, 50.0f)); // a floodlight from outside
    const std::vector<gpu::LightJob> jobs{job_at(clip, 3, {4.0, 1.0, 2.0})};
    VoxelLamps v;
    v.list(lights, jobs, clip, {});
    const gpu::LightJob& j = v.jobs()[0];
    GIANT_CHECK(j.lamp_count == 3 && v.merged() == 2 && v.lit() == 14);
    bool red = false, blue = false, flood = false;
    for (u32 k = 0; k < j.lamp_count; ++k) {
        const gpu::Light& g = v.lights()[v.entries()[j.lamp_first + k]];
        if (std::fabs(g.position[0] + 700.0f) < 1e-3f) {
            flood = g.range == 900.0f && std::fabs(g.color[0] - 50.0f) < 1e-3f; // its own, as it is
        } else if (g.color[0] > 0.0f) {
            // 7 red lamps of 3: 21; reaching each lamp's own reach from the centre.
            red = std::fabs(g.color[0] - 21.0f) < 1e-3f && g.color[2] == 0.0f && g.range >= 3.0f + 2.5f &&
                  g.position[0] > 1.0f && g.position[0] < 6.0f && g.spot_scale == 0.0f;
        } else {
            // 6 blue spots of 3, each as a point light of half: 9.
            blue = std::fabs(g.color[2] - 9.0f) < 1e-2f && g.position[0] > 9.0f && g.position[0] < 14.0f;
        }
    }
    GIANT_CHECK(red && blue && flood);
    // Finer bricks (1 m voxels) never merge: the brightest eight.
    const std::vector<gpu::LightJob> fine{job_at(clip, 2, {4.0, 1.0, 2.0})};
    v.list(lights, fine, clip, {});
    GIANT_CHECK(v.merged() == 0 && v.jobs()[0].lamp_count <= k_max_voxel_lamps);
}

GIANT_TEST("voxel lamps: bricks of every size find the lamps reaching them through the grids, small and big") {
    const voxel::Clipmap clip;
    const DVec3 camera{-700.0, 40.0, 900.0};
    // Few enough that no brick has more than it takes (nothing merges):
    // small lamps on cell edges, one reaching 300 m (too big for the fine
    // grids' cells), one 3 km off.
    std::vector<LocalLight> lights{lamp({-704.0, 2.0, 896.0}, 6.0f), lamp({-640.0, 1.0, 960.0}, 3.0f),
                                   lamp({-512.0, 31.9, 1024.0}, 1.0f), lamp({-700.0, 10.0, 600.0}, 300.0f),
                                   lamp({2300.0, 5.0, 900.0}, 20.0f), lamp({-1100.0, 64.0, 1300.0}, 40.0f)};
    lights.push_back(lamp({-31000.0, 3.0, -30500.0}, 8.0f)); // far out
    const DVec3 spots[] = {{-704.0, 2.0, 896.0}, {-640.0, 1.0, 960.0}, {-512.0, 31.0, 1024.0},
                           {-700.0, 10.0, 640.0}, {2300.0, 5.0, 900.0}, {-1100.0, 64.0, 1300.0},
                           {-900.0, 20.0, 700.0}, {-31000.0, 3.0, -30500.0}};
    VoxelLamps v;
    // Every level at once, then (the same lists kept) only the coarse ones,
    // then only the fine ones with the lamps moved: the grids used change.
    for (const int pass : {0, 1, 2}) {
        if (pass == 2) {
            for (LocalLight& l : lights) l.position = l.position + DVec3{3.0, 0.0, -2.0};
        }
        std::vector<gpu::LightJob> jobs;
        for (u32 level = 0; level < clip.levels(); ++level) {
            if ((pass == 1 && level < 6) || (pass == 2 && level >= 6)) continue;
            for (const DVec3& p : spots) jobs.push_back(job_at(clip, level, p + (pass == 2 ? DVec3{3.0, 0.0, -2.0} : DVec3{})));
        }
        v.list(lights, jobs, clip, camera);
        GIANT_CHECK(v.jobs().size() == jobs.size() && v.merged() == 0);
        for (const gpu::LightJob& j : v.jobs()) {
            // By hand: every lamp whose sphere (its range round it) touches the brick.
            const DVec3 lo = clip.brick_min(j.level, {j.brick[0], j.brick[1], j.brick[2]});
            const double size = clip.brick_size(j.level);
            std::vector<u32> want;
            for (u32 i = 0; i < lights.size(); ++i) {
                const DVec3 p = lights[i].position;
                const double dx = std::max({lo.x - p.x, 0.0, p.x - lo.x - size});
                const double dy = std::max({lo.y - p.y, 0.0, p.y - lo.y - size});
                const double dz = std::max({lo.z - p.z, 0.0, p.z - lo.z - size});
                if (std::sqrt(dx * dx + dy * dy + dz * dz) < double(lights[i].range) * 0.999) want.push_back(i);
            }
            std::vector<u32> got = sources(v, j, lights, camera);
            std::sort(got.begin(), got.end());
            // (A lamp just past its range may be listed: bounds are padded.)
            GIANT_CHECK(std::includes(got.begin(), got.end(), want.begin(), want.end()));
            GIANT_CHECK(got.size() <= want.size() + 1);
        }
    }
}

GIANT_TEST("voxel lamps: of a street's signs none is left out, so a wall full of them is lit by those across from it") {
    const voxel::Clipmap clip;
    const DVec3 camera{-40.0, 1.7, -2.0};
    u32 seed = 7;
    const auto random = [&](double lo, double hi) {
        seed = seed * 1664525u + 1013904223u;
        return lo + (hi - lo) * double(seed >> 8) / double(1u << 24);
    };
    std::vector<LocalLight> signs;
    for (u32 i = 0; i < 160; ++i) {
        const float side = i % 2 == 0 ? 1.0f : -1.0f;
        LocalLight l = lamp({random(-58.0, 10.0), random(2.6, 9.0), side * 4.87}, 0.0f, float(random(1.0, 15.0)));
        l.kind = LightKind::rect;
        l.direction = {0.0f, 0.0f, -side};
        l.width = l.height = 0.8f;
        l.glow = true;
        l.range = std::sqrt(l.intensity / (3.14159f * 0.004f));
        l.color = i % 3 == 0 ? Vec3{1.0f, 0.1f, 0.4f} : Vec3{0.1f, 0.7f, 1.0f};
        signs.push_back(l);
    }
    // What lights a point (voxel_light.slang's lamp_on_voxel, nothing between), from a brick's list and from all.
    const auto lit = [&](const gpu::Light& g, const DVec3& p, const Vec3& n) {
        const Vec3 to = Vec3{g.position[0], g.position[1], g.position[2]} - to_camera_relative(p, camera);
        const float d2 = std::max(dot(to, to), 0.02f), d = std::sqrt(d2), q = d2 / (g.range * g.range);
        const float window = std::clamp(1.0f - q * q, 0.0f, 1.0f);
        const float cone = std::max(-dot(to, Vec3{g.direction[0], g.direction[1], g.direction[2]}) / d, 0.0f);
        return Vec3{g.color[0], g.color[1], g.color[2]} *
               (window * window * cone * std::max(dot(to, n) / d, 0.0f) / (d2 + g.source_radius * g.source_radius));
    };
    std::vector<gpu::Light> all;
    for (const LocalLight& l : signs) all.push_back(to_gpu(l, camera));
    VoxelLamps lists;
    double off = 0.0, sum = 0.0, hottest = 0.0;
    for (u32 wall = 0; wall < 3; ++wall) {
        const Vec3 n = wall == 0 ? Vec3{0.0f, 1.0f, 0.0f} : Vec3{0.0f, 0.0f, wall == 1 ? -1.0f : 1.0f};
        for (double x = -50.0; x < 0.0; x += 0.77) {
            for (double a = 0.3; a < 9.0; a += 1.3) {
                const DVec3 p = wall == 0 ? DVec3{x, 0.1, a - 4.4} : DVec3{x, a, wall == 1 ? 5.1 : -5.1};
                const std::vector<gpu::LightJob> jobs{job_at(clip, 0, p)};
                lists.list(signs, jobs, clip, camera);
                const gpu::LightJob& j = lists.jobs()[0];
                Vec3 by_list{}, by_all{};
                u32 listed = 0;
                for (u32 k = 0; k < j.lamp_count; ++k) {
                    const u32 entry = lists.entries()[j.lamp_first + k];
                    if ((entry & gpu::k_lamp_entry_own) != 0) continue;
                    by_list = by_list + lit(lists.lights()[entry], p, n);
                    ++listed;
                }
                GIANT_CHECK(listed <= k_max_voxel_lamps);
                for (const gpu::Light& g : all) by_all = by_all + lit(g, p, n);
                const double was = by_all.x + by_all.y + by_all.z, is = by_list.x + by_list.y + by_list.z;
                off += std::fabs(is - was);
                sum += was;
                hottest = std::max(hottest, is / std::max(was, 0.05));
            }
        }
    }
    GIANT_CHECK(off < 0.15 * sum); // (0.81 with the eight brightest at the brick)
    GIANT_CHECK(hottest < 4.0);    // no spot by where several stand as one

    // A sign lies in its own brick's list even where it lights nothing of it: its voxels glow by it.
    for (usize i = 0; i < signs.size(); i += 7) {
        const std::vector<gpu::LightJob> jobs{job_at(clip, 0, signs[i].position)};
        lists.list(signs, jobs, clip, camera);
        const gpu::LightJob& j = lists.jobs()[0];
        bool found = false;
        const Vec3 at = to_camera_relative(signs[i].position, camera);
        for (u32 k = 0; k < j.lamp_count; ++k) {
            const gpu::Light& g = lists.lights()[lists.entries()[j.lamp_first + k] & ~gpu::k_lamp_entry_own];
            found = found || (g.glow == 1 && std::fabs(g.position[0] - at.x) + std::fabs(g.position[1] - at.y) + std::fabs(g.position[2] - at.z) < 1e-3f);
        }
        GIANT_CHECK(found);
    }
}
