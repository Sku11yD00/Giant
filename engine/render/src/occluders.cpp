#include "occluders.h"

#include <algorithm>
#include <cmath>

namespace giant::render {

namespace {

bool finite(const DVec3& v) { return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z); }

u32 pack_albedo(const Vec3& c) {
    const auto byte = [](float v) {
        const float x = std::isfinite(v) ? std::clamp(v, 0.0f, 1.0f) : 0.5f;
        return static_cast<u32>(std::lround(x * 255.0f));
    };
    return byte(c.x) | (byte(c.y) << 8) | (byte(c.z) << 16);
}

} // namespace

void pick_cover_bodies(std::span<const Occluder> occluders, const DVec3& camera, const float origin[2], float size,
                       std::vector<gpu::GpuCoverBody>& out) {
    out.clear();
    for (const Occluder& o : occluders) {
        if (!finite(o.a) || !finite(o.b) || !std::isfinite(o.radius) || !(o.radius >= k_cover_body_radius)) continue;
        const float radius = std::min(o.radius, 1000.0f);
        const Vec3 a = to_camera_relative(o.a, camera);
        const Vec3 b = to_camera_relative(o.b, camera);
        if (!std::isfinite(length(b - a)) || length(b - a) > 20000.0f) continue;
        if (std::max(a.x, b.x) + radius < origin[0] || std::min(a.x, b.x) - radius > origin[0] + size ||
            std::max(a.z, b.z) + radius < origin[1] || std::min(a.z, b.z) - radius > origin[1] + size) {
            continue;
        }
        gpu::GpuCoverBody g{};
        g.a[0] = a.x;
        g.a[1] = a.y;
        g.a[2] = a.z;
        g.radius = radius;
        g.b[0] = b.x;
        g.b[1] = b.y;
        g.b[2] = b.z;
        g.pad = static_cast<float>(out.size()); // (the order it came in, for the cut below)
        out.push_back(g);
    }
    if (out.size() > k_cover_bodies) {
        // The thickest: they shelter the most (in the order they came among equals, so the same
        // ones from frame to frame).
        std::sort(out.begin(), out.end(), [](const gpu::GpuCoverBody& x, const gpu::GpuCoverBody& y) {
            return x.radius != y.radius ? x.radius > y.radius : x.pad < y.pad;
        });
        out.resize(k_cover_bodies);
    }
}

void pick_cloud_bodies(std::span<const Occluder> occluders, const DVec3& camera, float low, float high, float reach,
                       std::vector<gpu::GpuCoverBody>& out) {
    out.clear();
    if (!(high > low)) return;
    for (const Occluder& o : occluders) {
        if (!finite(o.a) || !finite(o.b) || !std::isfinite(o.radius) || !(o.radius >= k_cloud_body_radius)) continue;
        const float radius = std::min(o.radius, 1000.0f);
        Vec3 a = to_camera_relative(o.a, camera);
        Vec3 b = to_camera_relative(o.b, camera);
        if (!std::isfinite(length(b - a)) || length(b - a) > 20000.0f) continue;
        // The part within the layer (widened by the radius, so a fingertip
        // just under the base still dents it).
        const float lo = low - radius;
        const float hi = high + radius;
        if (std::max(a.y, b.y) < lo || std::min(a.y, b.y) > hi) continue;
        const float dy = b.y - a.y;
        if (std::abs(dy) > 1e-3f) {
            const float t0 = std::clamp((lo - a.y) / dy, 0.0f, 1.0f);
            const float t1 = std::clamp((hi - a.y) / dy, 0.0f, 1.0f);
            const Vec3 d = b - a;
            const Vec3 a2 = a + d * std::min(t0, t1);
            b = a + d * std::max(t0, t1);
            a = a2;
        }
        const float near_x = std::max({0.0f, std::min(a.x, b.x) - radius, -(std::max(a.x, b.x) + radius)});
        const float near_z = std::max({0.0f, std::min(a.z, b.z) - radius, -(std::max(a.z, b.z) + radius)});
        if (near_x > reach || near_z > reach) continue;
        gpu::GpuCoverBody g{};
        g.a[0] = a.x;
        g.a[1] = a.y;
        g.a[2] = a.z;
        g.radius = radius;
        g.b[0] = b.x;
        g.b[1] = b.y;
        g.b[2] = b.z;
        g.pad = static_cast<float>(out.size());
        out.push_back(g);
    }
    if (out.size() > k_cloud_bodies) {
        std::sort(out.begin(), out.end(), [](const gpu::GpuCoverBody& x, const gpu::GpuCoverBody& y) {
            return x.radius != y.radius ? x.radius > y.radius : x.pad < y.pad;
        });
        out.resize(k_cloud_bodies);
    }
}

void pick_occluders(std::span<const Occluder> occluders, const DVec3& camera, const Mat4& view,
                    const geometry::Frustum& frustum, std::vector<gpu::GpuOccluder>& out,
                    std::vector<std::pair<float, u32>>& scratch) {
    const auto to_view = [&view](const Vec3& p) {
        return Vec3{view.at(0, 0) * p.x + view.at(0, 1) * p.y + view.at(0, 2) * p.z,
                    view.at(1, 0) * p.x + view.at(1, 1) * p.y + view.at(1, 2) * p.z,
                    view.at(2, 0) * p.x + view.at(2, 1) * p.y + view.at(2, 2) * p.z};
    };
    out.clear();
    scratch.clear();
    for (usize i = 0; i < occluders.size(); ++i) {
        const Occluder& o = occluders[i];
        if (!finite(o.a) || !finite(o.b) || !std::isfinite(o.radius) || !(o.radius > 0.0f)) continue;
        const float radius = std::min(o.radius, 1000.0f);
        const Vec3 a = to_camera_relative(o.a, camera);
        const Vec3 b = to_camera_relative(o.b, camera);
        const Vec3 mid = (a + b) * 0.5f;
        const float half = length(b - a) * 0.5f;
        if (!std::isfinite(half) || half > 10000.0f) continue; // (a capsule this long is no body part, even a giant's)
        const float reach = half + radius * k_occluder_reach;
        // The nearest point of its reach to the camera.
        const float t = std::clamp(-dot(a, b - a) / std::max(dot(b - a, b - a), 1e-12f), 0.0f, 1.0f);
        const float distance = std::max(length(a + (b - a) * t) - radius * k_occluder_reach, 0.0f);
        // As far as a person's limb counts, times how much thicker it is (a giant's shade on the
        // ground is as wide in the image from a kilometre as a person's from ten metres); and
        // chosen by how near it looks, so a crowd at her feet does not take her places.
        const float size = std::max(radius / k_occluder_limb, 1.0f);
        if (!(distance <= k_occluder_distance * size)) continue;
        if (!geometry::sphere_in_frustum(frustum, mid, reach)) continue;
        scratch.emplace_back(distance / size, static_cast<u32>(i));
    }
    if (scratch.size() > k_max_occluders) {
        std::nth_element(scratch.begin(), scratch.begin() + k_max_occluders, scratch.end());
        scratch.resize(k_max_occluders);
    }
    // Listed nearest first by distance itself, to each one's reach (a tile keeps the first 64
    // that touch it: the people standing in it before a giant's limbs far behind them; limbs
    // of hers whose reach holds the camera come first, as a person's own would).
    for (auto& [looks, i] : scratch) {
        const Occluder& o = occluders[i];
        const Vec3 a = to_camera_relative(o.a, camera);
        const Vec3 b = to_camera_relative(o.b, camera);
        const float t = std::clamp(-dot(a, b - a) / std::max(dot(b - a, b - a), 1e-12f), 0.0f, 1.0f);
        looks = std::max(length(a + (b - a) * t) - std::min(o.radius, 1000.0f) * k_occluder_reach, 0.0f);
    }
    std::sort(scratch.begin(), scratch.end());
    for (const auto& [looks, i] : scratch) {
        const Occluder& o = occluders[i];
        const Vec3 a = to_view(to_camera_relative(o.a, camera));
        const Vec3 b = to_view(to_camera_relative(o.b, camera));
        gpu::GpuOccluder g{};
        g.a[0] = a.x;
        g.a[1] = a.y;
        g.a[2] = a.z;
        g.radius = std::min(o.radius, 1000.0f);
        g.b[0] = b.x;
        g.b[1] = b.y;
        g.b[2] = b.z;
        g.albedo = pack_albedo(o.albedo);
        out.push_back(g);
    }
}

} // namespace giant::render
