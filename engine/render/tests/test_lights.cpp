// Local light binning (src/lights.h): which lights each cluster lists.
#include "lights.h"

#include "giant/render/renderer.h"
#include "giant_test.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
#include <random>
#include <vector>

using namespace giant;
using namespace giant::render;

namespace {

constexpr u32 k_width = 320;
constexpr u32 k_height = 180;

struct Camera {
    View view;
    float aspect = static_cast<float>(k_width) / static_cast<float>(k_height);
    Mat4 view_proj;
    geometry::Frustum frustum;
    explicit Camera(const View& v = {}) : view(v) {
        view_proj = Renderer::view_projection(view, aspect);
        frustum = geometry::frustum_from_view_projection(view_proj);
    }
    void bin(std::span<const LocalLight> lights, LightBins& out) const {
        bin_lights(lights, view, aspect, frustum, out);
    }
    // The cluster a point shows in, as the shader finds it (false: off
    // screen or behind the camera).
    bool cluster_of(const DVec3& p, u32& cluster) const {
        const Vec3 rel = to_camera_relative(p, view.position);
        const Vec4 clip = view_proj * Vec4{rel.x, rel.y, rel.z, 1.0f};
        if (!(clip.w > view.near_plane)) {
            return false;
        }
        const float sx = (clip.x / clip.w * 0.5f + 0.5f) * static_cast<float>(k_width);
        const float sy = (0.5f - clip.y / clip.w * 0.5f) * static_cast<float>(k_height);
        if (sx < 0.0f || sy < 0.0f || sx >= static_cast<float>(k_width) || sy >= static_cast<float>(k_height)) {
            return false;
        }
        const float depth = -dot(rel, rotate(view.orientation, {0.0f, 0.0f, 1.0f}));
        const u32 slice = light_slice(depth);
        if (slice >= k_light_slices) {
            return false;
        }
        const u32 x = std::min(static_cast<u32>(sx * k_light_columns / k_width), k_light_columns - 1);
        const u32 y = std::min(static_cast<u32>(sy * k_light_rows / k_height), k_light_rows - 1);
        cluster = light_cluster(x, y, slice);
        return true;
    }
};

std::vector<u32> listed(const LightBins& b, u32 cluster) {
    const u32 first = b.clusters[usize{cluster} * 2];
    const u32 count = b.clusters[usize{cluster} * 2 + 1];
    return {b.entries.begin() + first, b.entries.begin() + first + count};
}

bool lists(const LightBins& b, u32 cluster, u32 light) {
    const std::vector<u32> l = listed(b, cluster);
    return std::find(l.begin(), l.end(), light) != l.end();
}

LocalLight point_at(const DVec3& p, float range) {
    LocalLight l;
    l.position = p;
    l.range = range;
    return l;
}

} // namespace

GIANT_TEST("lights: slices run in log depth from near to far") {
    GIANT_CHECK(light_slice(0.0f) == 0 && light_slice(k_light_near) == 0);
    GIANT_CHECK(light_slice(k_light_far * 0.999f) == k_light_slices - 1);
    GIANT_CHECK(light_slice(k_light_far * 1.001f) == k_light_slices);
    u32 last = 0;
    for (float d = 0.1f; d < k_light_far; d *= 1.1f) {
        const u32 s = light_slice(d);
        GIANT_CHECK(s >= last && s < k_light_slices);
        last = s;
    }
    GIANT_CHECK(last == k_light_slices - 1);
}

GIANT_TEST("lights: a light is listed where it shines, not behind the camera or too far") {
    const Camera cam;
    std::vector<LocalLight> lights = {point_at({0.0, 0.0, -10.0}, 2.0f), point_at({0.0, 0.0, 10.0}, 2.0f),
                                      point_at({0.0, 0.0, -6000.0}, 100.0f)};
    lights[2].intensity = 5.0f;
    LightBins bins;
    cam.bin(lights, bins);
    GIANT_CHECK(bins.lights.size() == 1 && !bins.overflow);
    u32 cluster = 0;
    GIANT_CHECK(cam.cluster_of({0.0, 0.0, -10.0}, cluster));
    GIANT_CHECK(lists(bins, cluster, 0));
    // Far from it on screen and in depth: not listed.
    GIANT_CHECK(cam.cluster_of({8.0, 4.0, -12.0}, cluster));
    GIANT_CHECK(!lists(bins, cluster, 0));
    GIANT_CHECK(cam.cluster_of({0.0, 0.0, -100.0}, cluster));
    GIANT_CHECK(!lists(bins, cluster, 0));
    u32 total = 0;
    for (usize i = 1; i < bins.clusters.size(); i += 2) total += bins.clusters[i];
    GIANT_CHECK(total == bins.entries.size());
    // Dark or broken lights are left out.
    lights = {point_at({0.0, 0.0, -10.0}, 2.0f), point_at({0.0, 0.0, -10.0}, 2.0f),
              point_at({0.0, std::nan(""), -10.0}, 2.0f)};
    lights[0].intensity = 0.0f;
    lights[1].color = {0.0f, 0.0f, 0.0f};
    cam.bin(lights, bins);
    GIANT_CHECK(bins.lights.empty());
    lights = {point_at({0.0, 0.0, -10.0}, 2.0f), point_at({0.0, 0.0, -10.0}, 2.0f)};
    lights[0].intensity = std::numeric_limits<float>::infinity();
    lights[1].intensity = 1e30f;
    lights[1].color = {1e30f, 1.0f, 1.0f};
    cam.bin(lights, bins);
    GIANT_CHECK(bins.lights.size() == 1);
    if (!bins.lights.empty()) GIANT_CHECK(std::isfinite(bins.lights[0].color[0]));
}

GIANT_TEST("lights: a light round the camera covers the whole screen near by") {
    const Camera cam;
    const std::vector<LocalLight> lights = {point_at({0.0, 0.0, 0.0}, 3.0f)};
    LightBins bins;
    cam.bin(lights, bins);
    GIANT_CHECK(bins.lights.size() == 1);
    if (bins.lights.size() != 1) return;
    for (u32 y = 0; y < k_light_rows; ++y) {
        for (u32 x = 0; x < k_light_columns; ++x) {
            GIANT_CHECK(lists(bins, light_cluster(x, y, 0), 0));
        }
    }
    GIANT_CHECK(!lists(bins, light_cluster(0, 0, light_slice(10.0f)), 0));
}

GIANT_TEST("lights: every point a light reaches finds it in its cluster") {
    // The CPU reference: random lights (points and spots, from many views),
    // random points within their reach, the cluster each shows in.
    std::mt19937 rng(7);
    std::uniform_real_distribution<float> u(-1.0f, 1.0f);
    for (u32 round = 0; round < 40; ++round) {
        View v;
        v.position = {u(rng) * 50.0, u(rng) * 10.0, u(rng) * 50.0};
        v.orientation = normalize(Quat{u(rng) * 0.3f, u(rng), u(rng) * 0.3f, 1.0f});
        v.vertical_fov_degrees = 40.0f + 40.0f * (u(rng) * 0.5f + 0.5f);
        const Camera cam(v);
        std::vector<LocalLight> lights(64);
        for (LocalLight& l : lights) {
            l.position = v.position + DVec3{u(rng) * 60.0, u(rng) * 20.0, u(rng) * 60.0};
            l.range = 0.5f + 20.0f * (u(rng) * 0.5f + 0.5f);
            if (u(rng) > 0.0f) {
                l.kind = LightKind::spot;
                l.direction = {u(rng), u(rng), u(rng)};
                l.outer_angle = 0.05f + 1.5f * (u(rng) * 0.5f + 0.5f);
                l.inner_angle = l.outer_angle * 0.5f;
            }
        }
        LightBins bins;
        cam.bin(lights, bins);
        GIANT_CHECK(!bins.overflow);
        // Which bin index each light got (by its GPU position).
        for (const LocalLight& l : lights) {
            const gpu::Light g = to_gpu(l, v.position);
            u32 index = ~0u;
            for (u32 i = 0; i < bins.lights.size(); ++i) {
                if (std::memcmp(&bins.lights[i], &g, sizeof(g)) == 0) index = i;
            }
            const Vec3 dir = l.kind == LightKind::spot ? normalize_or_zero(l.direction) : Vec3{};
            for (u32 k = 0; k < 64; ++k) {
                Vec3 off{u(rng), u(rng), u(rng)};
                if (length(off) > 1.0f || length(off) < 1e-3f) continue;
                off = off * (l.range * 0.999f);
                if (l.kind == LightKind::spot &&
                    dot(normalize_or_zero(off), dir) < std::cos(std::min(l.outer_angle, 1.553f)) + 1e-4f) {
                    continue; // outside the cone
                }
                u32 cluster = 0;
                if (!cam.cluster_of(l.position + DVec3{off.x, off.y, off.z}, cluster)) continue;
                GIANT_CHECK(index != ~0u);
                if (index != ~0u) GIANT_CHECK(lists(bins, cluster, index));
            }
        }
    }
}

GIANT_TEST("lights: the nearest are kept when a cluster or the frame is full") {
    const Camera cam;
    // More than a cluster holds, all at the same place on screen: the
    // nearest k_max_lights_per_cluster stay.
    std::vector<LocalLight> lights;
    for (u32 i = 0; i < k_max_lights_per_cluster + 40; ++i) {
        // Further along the view ray each time, overlapping in depth.
        lights.push_back(point_at({0.0, 0.0, -20.0 - 0.01 * (k_max_lights_per_cluster + 40 - i)}, 5.0f));
    }
    LightBins bins;
    cam.bin(lights, bins);
    GIANT_CHECK(bins.overflow);
    u32 cluster = 0;
    if (!cam.cluster_of({0.0, 0.0, -20.0}, cluster)) {
        GIANT_CHECK(false);
        return;
    }
    const std::vector<u32> l = listed(bins, cluster);
    GIANT_CHECK(l.size() == k_max_lights_per_cluster);
    // The list is nearest first: bins.lights[0] is the last one added.
    GIANT_CHECK(bins.lights[0].position[2] > -20.02f);
    for (const u32 i : l) GIANT_CHECK(i < k_max_lights_per_cluster);
    // More than the frame holds (all nearer than lamps merge): the nearest k_max_lights stay (and are counted).
    lights.clear();
    for (u32 i = 0; i < k_max_lights + 10; ++i) {
        lights.push_back(point_at({0.0, 0.0, -10.0 - 0.05 * i}, 0.1f));
    }
    cam.bin(lights, bins);
    GIANT_CHECK(bins.overflow && bins.lights.size() == k_max_lights && bins.merged == 0);
    GIANT_CHECK(bins.lamps == k_max_lights);
    float furthest = 0.0f;
    for (const gpu::Light& g : bins.lights) furthest = std::min(furthest, g.position[2]);
    GIANT_CHECK(furthest > -10.0f - 0.05f * k_max_lights);
}

GIANT_TEST("lights: GPU records clamp and shape the cone") {
    LocalLight l;
    l.position = {10.0, 2.0, 0.0};
    l.color = {1.0f, 0.5f, 0.25f};
    l.intensity = 4.0f;
    l.range = 5000.0f;
    l.source_radius = 9000.0f;
    gpu::Light g = to_gpu(l, {10.0, 0.0, 0.0});
    GIANT_CHECK(g.position[0] == 0.0f && g.position[1] == 2.0f);
    GIANT_CHECK(g.range == 1000.0f && g.source_radius == 500.0f);
    GIANT_CHECK(g.color[0] == 4.0f && g.color[1] == 2.0f && g.color[2] == 1.0f);
    GIANT_CHECK(g.spot_scale == 0.0f && g.spot_offset == 1.0f); // a point: all round
    l.kind = LightKind::spot;
    l.direction = {0.0f, -2.0f, 0.0f};
    l.inner_angle = 0.3f;
    l.outer_angle = 0.5f;
    g = to_gpu(l, {});
    GIANT_CHECK(std::fabs(g.direction[1] + 1.0f) < 1e-6f);
    const auto cone = [&](float angle) {
        return std::clamp(std::cos(angle) * g.spot_scale + g.spot_offset, 0.0f, 1.0f);
    };
    GIANT_CHECK(std::fabs(cone(0.3f) - 1.0f) < 1e-4f && cone(0.1f) == 1.0f);
    GIANT_CHECK(std::fabs(cone(0.5f)) < 1e-4f && cone(0.7f) == 0.0f);
    GIANT_CHECK(cone(0.4f) > 0.2f && cone(0.4f) < 0.8f);
    // A very narrow cone still reaches full light at its middle.
    l.inner_angle = 0.005f;
    l.outer_angle = 0.01f;
    g = to_gpu(l, {});
    GIANT_CHECK(g.spot_scale + g.spot_offset >= 0.999f);
    // Inner past outer: a hard edge, never a division by zero.
    l.inner_angle = 0.9f;
    g = to_gpu(l, {});
    GIANT_CHECK(std::isfinite(g.spot_scale) && std::isfinite(g.spot_offset));
}

GIANT_TEST("lights: a rect's GPU record: its half sizes, its width's way square to its face, all round no cone") {
    LocalLight l;
    l.kind = LightKind::rect;
    l.position = {0.0, 3.0, 0.0};
    l.intensity = 8.0f;
    l.direction = {0.0f, -3.0f, 0.0f};
    l.right = {1.0f, 1.0f, 0.0f}; // leans into its facing: made square to it
    l.width = 2.0f;
    l.height = 0.5f;
    gpu::Light g = to_gpu(l, {});
    GIANT_CHECK(std::fabs(g.direction[1] + 1.0f) < 1e-6f);
    GIANT_CHECK(std::fabs(g.right[0] - 1.0f) < 1e-5f && std::fabs(g.right[1]) < 1e-5f && std::fabs(g.right[2]) < 1e-5f);
    GIANT_CHECK(g.half_width == 1.0f && g.half_height == 0.25f);
    GIANT_CHECK(g.spot_scale == 0.0f && g.spot_offset == 1.0f);
    GIANT_CHECK(g.color[0] == 8.0f); // colour x intensity, as a point light's (the shader spreads it over the face)
    // Its width along its facing, or none: some way square to it.
    l.right = {0.0f, 1.0f, 0.0f};
    g = to_gpu(l, {});
    const float along = g.right[0] * g.direction[0] + g.right[1] * g.direction[1] + g.right[2] * g.direction[2];
    const float len = std::sqrt(g.right[0] * g.right[0] + g.right[1] * g.right[1] + g.right[2] * g.right[2]);
    GIANT_CHECK(std::fabs(along) < 1e-5f && std::fabs(len - 1.0f) < 1e-5f);
    l.right = {NAN, 0.0f, 0.0f};
    l.width = NAN;
    l.height = 1000.0f;
    g = to_gpu(l, {});
    GIANT_CHECK(std::isfinite(g.right[0] + g.right[1] + g.right[2]));
    GIANT_CHECK(g.half_width == 0.5f && g.half_height == 50.0f);
    // A long strip lights all along it: its reach is at least its size across.
    l.width = 30.0f;
    l.height = 0.2f;
    l.range = 5.0f;
    g = to_gpu(l, {});
    GIANT_CHECK(g.range >= 30.0f && g.range < 30.1f);
    Vec3 c;
    float r = 0.0f;
    light_bounds(l, {}, c, r);
    GIANT_CHECK(r >= 30.0f);
    // Points and spots are not rects.
    l.kind = LightKind::point;
    GIANT_CHECK(to_gpu(l, {}).half_width == 0.0f);
}

GIANT_TEST("lights: a spot's bounding sphere holds its cone") {
    std::mt19937 rng(3);
    std::uniform_real_distribution<float> u(-1.0f, 1.0f);
    for (float angle : {0.05f, 0.3f, 0.78f, 0.8f, 1.2f, 1.55f}) {
        LocalLight l;
        l.kind = LightKind::spot;
        l.range = 7.0f;
        l.outer_angle = angle;
        l.direction = {0.3f, -1.0f, 0.2f};
        Vec3 c;
        float r;
        light_bounds(l, {}, c, r);
        GIANT_CHECK(r <= l.range * 1.0001f); // never more than the point light's
        const Vec3 d = normalize_or_zero(l.direction);
        for (u32 k = 0; k < 4000; ++k) {
            const Vec3 p = Vec3{u(rng), u(rng), u(rng)} * l.range;
            if (length(p) > l.range || length(p) < 1e-4f || dot(normalize_or_zero(p), d) < std::cos(angle)) continue;
            GIANT_CHECK(length(p - c) <= r * 1.0001f + 1e-4f);
        }
    }
}

GIANT_TEST("lights: far lamps packed together cast one shadow from their centre; spread wider, none") {
    const Camera cam;
    // A chandelier 600 m off (16 m cells there): six bulbs 0.5 m from its middle, reaching 6 m,
    // one of them casting. And two lamps 5 m apart reaching 4 m: too spread for one shadow.
    std::vector<LocalLight> lights;
    for (int k = 0; k < 6; ++k) {
        const double a = 1.0471975512 * k;
        LocalLight l = point_at({4.0 + 0.5 * std::cos(a), 3.0, -604.0 + 0.5 * std::sin(a)}, 6.0f);
        l.shadow_near = 0.2f;
        if (k == 2) l.shadow_id = 77;
        lights.push_back(l);
    }
    for (const double x : {-40.0, -35.0}) {
        LocalLight l = point_at({x, 3.0, -604.0}, 4.0f);
        l.shadow_id = x < -37.0 ? 5u : 6u;
        lights.push_back(l);
    }
    LightBins bins;
    cam.bin(lights, bins);
    GIANT_CHECK(bins.merged == 2 && bins.lights.size() == 2 && bins.lamps == 8);
    GIANT_CHECK(bins.merged_at.size() == 2 && bins.merged_lamps.size() == 2);
    u32 id = 0;
    for (u32 i = 0; i < bins.lights.size(); ++i) {
        GIANT_CHECK(bins.sources[i] == k_merged_light && bins.merged_at[i] < bins.merged_lamps.size());
        const LocalLight& m = bins.merged_lamps[bins.merged_at[i]];
        if (m.position.x > 0.0) {
            // The chandelier: from its middle, clear of its own bulbs, within its reach.
            GIANT_CHECK(m.shadow_id != 0 && (m.shadow_id & 0x80000000u) != 0);
            GIANT_CHECK(std::fabs(m.position.x - 4.0) < 1e-3 && std::fabs(m.position.z + 604.0) < 1e-3);
            GIANT_CHECK(m.shadow_near >= 0.7f && m.shadow_near <= 1.0f && m.shadow_near < m.range * 0.5f);
            GIANT_CHECK(m.range >= 6.5f - 1e-3f && m.range < 6.6f);
            id = m.shadow_id;
        } else {
            GIANT_CHECK(m.shadow_id == 0);
        }
    }
    GIANT_CHECK(id != 0);
    // The same id from a step aside or with the view turned (its tiles are kept); none once no
    // bulb casts.
    View v;
    v.position = {3.0, 1.0, 2.0};
    const Camera aside(v);
    LightBins again;
    aside.bin(lights, again);
    bool same = false;
    for (const LocalLight& m : again.merged_lamps) same = same || m.shadow_id == id;
    GIANT_CHECK(same);
    // A bulb flickering moves nothing of the shadow (it is not drawn again for that).
    const auto chandelier = [](const LightBins& b) {
        for (const LocalLight& m : b.merged_lamps)
            if (m.shadow_id != 0) return m;
        return LocalLight{};
    };
    const LocalLight before = chandelier(bins);
    lights[4].intensity *= 3.0f;
    cam.bin(lights, again);
    const LocalLight after = chandelier(again);
    GIANT_CHECK(after.shadow_id == id && after.position == before.position && after.range == before.range &&
                after.shadow_near == before.shadow_near && after.intensity > before.intensity);
    // Too small to see from 2 km: no shadow.
    View distant;
    distant.position = {0.0, 0.0, 1400.0};
    Camera(distant).bin(lights, again);
    GIANT_CHECK(again.merged >= 1);
    for (const LocalLight& m : again.merged_lamps) GIANT_CHECK(m.shadow_id == 0);
    lights[2].shadow_id = 0;
    cam.bin(lights, again);
    for (const LocalLight& m : again.merged_lamps) GIANT_CHECK(m.shadow_id == 0);
    // Not merged: no merged lamps are left from the frame before.
    lights.resize(1);
    lights[0].position = {0.0, 0.0, -20.0};
    cam.bin(lights, again);
    GIANT_CHECK(again.merged_lamps.empty() && again.merged_at.size() == 1 && again.merged_at[0] == k_merged_light);
}

GIANT_TEST("lights: far lamps merge by cell, keeping their light; near, big or lone ones stay themselves") {
    const Camera cam;
    std::vector<LocalLight> lights;
    // A far town: 30 x 30 lamps 10 m apart, 1.5 km off, more than its few clusters hold.
    for (int x = 0; x < 30; ++x) {
        for (int z = 0; z < 30; ++z) {
            LocalLight l = point_at({-150.0 + 10.0 * x, -5.0, -1500.0 - 10.0 * z}, 6.0f);
            l.intensity = 3.0f;
            l.shadow_id = 1 + u32(x * 30 + z); // (merged, spread wider than they reach: no shadows)
            lights.push_back(l);
        }
    }
    const u32 town = static_cast<u32>(lights.size());
    // A point and a spot sharing a cell 1 km off (16 m cells there): one light of 1.5 points.
    LocalLight a = point_at({1.0, 0.0, -1001.0}, 4.0f);
    a.intensity = 3.0f;
    a.color = {1.0f, 0.5f, 0.0f};
    LocalLight b = a;
    b.position = {2.0, 0.0, -1002.0};
    b.kind = LightKind::spot;
    b.direction = {0.0f, -1.0f, 0.0f};
    b.outer_angle = 1.0471976f; // 60 degrees: half a point light's light
    lights.push_back(a);
    lights.push_back(b);
    // Two street lights sharing a cell 1.1 km off (32 m cells there).
    const u32 spots = static_cast<u32>(lights.size());
    for (const double x : {100.0, 105.0}) {
        LocalLight l = point_at({x, 0.0, -1000.0 - x}, 16.0f);
        l.kind = LightKind::spot;
        l.direction = {0.0f, -1.0f, 0.0f};
        l.intensity = 12.0f;
        l.inner_angle = 0.6108652f; // 35 degrees
        l.outer_angle = 1.0471976f; // 60
        lights.push_back(l);
    }
    const u32 lone = static_cast<u32>(lights.size());
    lights.push_back(point_at({-40.0, 0.0, -700.0}, 4.0f)); // alone in its cell: itself
    const u32 big = static_cast<u32>(lights.size());
    lights.push_back(point_at({60.0, 0.0, -1200.0}, 200.0f)); // too big to merge
    const u32 near = static_cast<u32>(lights.size());
    lights.push_back(point_at({0.0, 0.0, -200.0}, 2.0f)); // too near
    lights.push_back(point_at({0.5, 0.0, -200.5}, 2.0f));
    LightBins bins;
    cam.bin(lights, bins);
    GIANT_CHECK(!bins.overflow);
    GIANT_CHECK(bins.lamps == lights.size());
    GIANT_CHECK(bins.merged >= 50 && bins.merged <= 160 && bins.lights.size() < 200);
    bool pair = false;
    for (u32 i = 0; i < bins.lights.size(); ++i) {
        const gpu::Light& g = bins.lights[i];
        if (bins.sources[i] != k_merged_light) continue;
        GIANT_CHECK(g.spot_scale == 0.0f && g.range >= 4.0f && g.shadow == 0);
        if (g.position[2] < -1400.0f) {
            GIANT_CHECK(g.range < 6.0f + 32.0f * 1.8f && g.source_radius > 0.0f);
        } else if (g.position[2] > -1050.0f) {
            // The pair: orange as both are, nearer the brighter point, reaching both lamps' reach.
            pair = std::fabs(g.color[0] - 2.0f * g.color[1]) < 1e-3f * g.color[0] && g.color[2] == 0.0f &&
                   g.position[0] > 1.0f && g.position[0] < 1.5f && g.range >= 4.0f;
        }
    }
    // The town lights its ground (1.5 m under the lamps) as much merged as
    // lamp by lamp: summed over the ground round it, as shading lights it.
    const auto ground = [](const std::vector<gpu::Light>& from) {
        double sum = 0.0;
        for (double x = -200.0; x <= 190.0; x += 2.0) {
            for (double z = -1460.0; z >= -1830.0; z -= 2.0) {
                for (const gpu::Light& g : from) {
                    if (g.position[2] > -1400.0f) continue;
                    const double dx = g.position[0] - x, dy = g.position[1] + 6.5, dz = g.position[2] - z;
                    const double d2 = dx * dx + dy * dy + dz * dz;
                    const double q = d2 / (double(g.range) * g.range);
                    const double w = std::clamp(1.0 - q * q, 0.0, 1.0);
                    sum += double(g.color[0]) * w * w / (d2 + double(g.source_radius) * g.source_radius) *
                           std::max(dy, 0.0) / std::sqrt(d2);
                }
            }
        }
        return sum;
    };
    std::vector<gpu::Light> each;
    for (u32 i = 0; i < town; ++i) each.push_back(to_gpu(lights[i], {}));
    const double ratio = ground(bins.lights) / ground(each);
    GIANT_CHECK(ratio > 0.85 && ratio < 1.15);
    // So do the street lights, their cones' soft edges counted as shading counts them.
    const auto lit = [](const gpu::Light& g) {
        double sum = 0.0;
        for (double x = 60.0; x <= 150.0; x += 0.5) {
            for (double z = -1060.0; z >= -1150.0; z -= 0.5) {
                const double dx = g.position[0] - x, dy = g.position[1] + 1.5, dz = g.position[2] - z;
                const double d2 = dx * dx + dy * dy + dz * dz;
                const double d = std::sqrt(d2);
                const double q = d2 / (double(g.range) * g.range);
                const double w = std::clamp(1.0 - q * q, 0.0, 1.0);
                // -l (light to surface) against the spot's direction.
                const double along = -(dx * g.direction[0] + dy * g.direction[1] + dz * g.direction[2]) / d;
                const double cone = std::clamp(along * g.spot_scale + g.spot_offset, 0.0, 1.0);
                sum += double(g.color[0]) * w * w / (d2 + double(g.source_radius) * g.source_radius) * cone * cone *
                       std::max(dy, 0.0) / d;
            }
        }
        return sum;
    };
    const double street = lit(to_gpu(lights[spots], {})) + lit(to_gpu(lights[spots + 1], {}));
    double street_merged = -1.0;
    for (u32 i = 0; i < bins.lights.size(); ++i) {
        const gpu::Light& g = bins.lights[i];
        if (bins.sources[i] == k_merged_light && g.position[2] < -1090.0f && g.position[2] > -1110.0f) {
            street_merged = lit(g);
        }
    }
    GIANT_CHECK(street_merged > 0.85 * street && street_merged < 1.15 * street);
    GIANT_CHECK(pair);
    for (const u32 kept : {lone, big, near, near + 1}) {
        GIANT_CHECK(std::find(bins.sources.begin(), bins.sources.end(), kept) != bins.sources.end());
    }
    for (u32 i = 0; i < town; ++i) {
        GIANT_CHECK(std::find(bins.sources.begin(), bins.sources.end(), i) == bins.sources.end());
    }
    // Every cluster the town shows in lists few lights.
    u32 most = 0;
    for (usize c = 0; c < k_light_clusters; ++c) most = std::max(most, bins.clusters[c * 2 + 1]);
    GIANT_CHECK(most < 100);
    // Seen from 100 m off, the town's nearest lamps are themselves again.
    const Camera close(View{DVec3{0.0, 0.0, -1400.0}});
    close.bin(lights, bins);
    GIANT_CHECK(std::find(bins.sources.begin(), bins.sources.end(), 15u * 30u) != bins.sources.end());
    GIANT_CHECK(!bins.overflow);
    GIANT_CHECK(bins.lamps > town / 2);
    // No lights: nothing, counts cleared.
    cam.bin({}, bins);
    GIANT_CHECK(bins.lights.empty() && bins.lamps == 0 && bins.merged == 0);
}
