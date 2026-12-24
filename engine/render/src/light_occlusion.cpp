#include "light_occlusion.h"

#include <algorithm>
#include <cmath>

namespace giant::render {

namespace {

u32 level_side(u32 side, u32 level) { return std::max(side >> level, 1u); }

// The sphere's screen rectangle in uv (0..1, y down), as common.slang's
// project_sphere (Mara and McGuire 2013); false when it reaches the near
// plane. `c` in view space with +z forward.
bool project_sphere(const Vec3& c, float r, float near_plane, float p00, float p11, float aabb[4]) {
    if (c.z < r + near_plane) return false;
    const Vec3 cr = c * r;
    const float czr2 = c.z * c.z - r * r;
    const float vx = std::sqrt(c.x * c.x + czr2);
    const float minx = (vx * c.x - cr.z) / (vx * c.z + cr.x);
    const float maxx = (vx * c.x + cr.z) / (vx * c.z - cr.x);
    const float vy = std::sqrt(c.y * c.y + czr2);
    const float miny = (vy * c.y - cr.z) / (vy * c.z + cr.y);
    const float maxy = (vy * c.y + cr.z) / (vy * c.z - cr.y);
    // (x, -y) to uv: x from minx, y down from maxy.
    aabb[0] = minx * p00 * 0.5f + 0.5f;
    aabb[1] = -(maxy * p11) * 0.5f + 0.5f;
    aabb[2] = maxx * p00 * 0.5f + 0.5f;
    aabb[3] = -(miny * p11) * 0.5f + 0.5f;
    return std::isfinite(aabb[0] + aabb[1] + aabb[2] + aabb[3]);
}


// A rectangle (uv) whose nearest point is `nearest_z` metres ahead wholly behind what the
// snapshot holds; `occluder`: the farthest distance drawn over it, metres.
bool rect_behind_drawn(const DepthSnapshot& s, const float aabb[4], float nearest_z, float& occluder);

// The sphere (view space of the snapshot, +z forward) wholly behind what it holds.
bool behind_drawn(const DepthSnapshot& s, const Vec3& v, float r, float& occluder) {
    float aabb[4];
    if (!project_sphere(v, r, s.near_plane, s.p00, s.p11, aabb)) {
        return false;
    }
    return rect_behind_drawn(s, aabb, v.z - r, occluder);
}

// A view-space box (centre `v`, half sizes `h`, +z forward) wholly behind what it holds.
bool box_behind_drawn(const DepthSnapshot& s, const Vec3& v, const Vec3& h, float& occluder) {
    const Vec3 lo = v - h;
    const Vec3 hi = v + h;
    if (!(lo.z >= s.near_plane)) return false;
    const float minx = lo.x >= 0.0f ? lo.x / hi.z : lo.x / lo.z;
    const float maxx = hi.x >= 0.0f ? hi.x / lo.z : hi.x / hi.z;
    const float miny = lo.y >= 0.0f ? lo.y / hi.z : lo.y / lo.z;
    const float maxy = hi.y >= 0.0f ? hi.y / lo.z : hi.y / hi.z;
    float aabb[4] = {minx * s.p00 * 0.5f + 0.5f, -(maxy * s.p11) * 0.5f + 0.5f, maxx * s.p00 * 0.5f + 0.5f,
                     -(miny * s.p11) * 0.5f + 0.5f};
    if (!std::isfinite(aabb[0] + aabb[1] + aabb[2] + aabb[3])) return false;
    return rect_behind_drawn(s, aabb, lo.z, occluder);
}

bool rect_behind_drawn(const DepthSnapshot& s, const float aabb[4], float nearest_z, float& occluder) {
    // Wholly within that frame's view, or it may reach what that frame did not see.
    if (!(aabb[0] >= 0.0f && aabb[1] >= 0.0f && aabb[2] <= 1.0f && aabb[3] <= 1.0f)) {
        return false;
    }
    const float w = (aabb[2] - aabb[0]) * static_cast<float>(s.width);
    const float h = (aabb[3] - aabb[1]) * static_cast<float>(s.height);
    u32 level = static_cast<u32>(std::clamp(std::ceil(std::log2(std::max({w, h, 1.0f}))), 0.0f,
                                            static_cast<float>(s.levels - 1)));
    level = std::max(level, s.first);
    // At most 2 x 2 texels at that level; coarser while rounding spans more (never guess).
    u32 lo[2] = {}, hi[2] = {}, size[2] = {1, 1};
    bool fits = false;
    for (; level < s.levels; ++level) {
        size[0] = level_side(s.width, level);
        size[1] = level_side(s.height, level);
        for (int a = 0; a < 2; ++a) {
            lo[a] = std::min(static_cast<u32>(aabb[a] * static_cast<float>(size[a])), size[a] - 1);
            hi[a] = std::min(static_cast<u32>(aabb[a + 2] * static_cast<float>(size[a])), size[a] - 1);
        }
        if (hi[0] - lo[0] <= 1 && hi[1] - lo[1] <= 1) {
            fits = true;
            break;
        }
    }
    if (!fits) {
        return false;
    }
    const u64 base = light_occlusion_texels(s.width, s.height, s.first, level);
    float farthest = 1.0f;
    for (u32 y = lo[1]; y <= hi[1]; ++y) {
        for (u32 x = lo[0]; x <= hi[0]; ++x) {
            const float d = s.depths[base + u64{y} * size[0] + x];
            farthest = std::min(farthest, std::isfinite(d) ? d : 0.0f);
        }
    }
    // Reverse Z: the nearest point is hidden when farther (smaller depth) than all there.
    const float nearest = s.near_plane / nearest_z;
    if (!(farthest > 0.0f) || !(nearest < farthest)) {
        return false;
    }
    occluder = s.near_plane / farthest;
    return true;
}

} // namespace

u32 light_occlusion_first_level(u32 width, u32 height, u32 levels) {
    u32 first = 0;
    while (first + 1 < levels &&
           (level_side(width, first) > k_light_occlusion_width || level_side(height, first) > k_light_occlusion_width)) {
        ++first;
    }
    return first;
}

u64 light_occlusion_texels(u32 width, u32 height, u32 first, u32 levels) {
    u64 n = 0;
    for (u32 m = first; m < levels; ++m) n += u64{level_side(width, m)} * level_side(height, m);
    return n;
}

u64 light_occlusion_offset(u32 width, u32 height, u32 first) { return light_occlusion_texels(width, height, 0, first); }

bool light_hidden(const DepthSnapshot& s, const DVec3& camera, const Vec3& center, float radius) {
    if (!s.valid || s.levels == 0 || s.first >= s.levels || s.width == 0 || s.height == 0 ||
        s.depths.size() < light_occlusion_texels(s.width, s.height, s.first, s.levels)) {
        return false;
    }
    const Vec3 moved = to_camera_relative(camera, s.camera);
    const float gone = length(moved);
    if (!(gone <= k_light_occlusion_reach) || !std::isfinite(radius) || !(radius >= 0.0f)) {
        return false;
    }
    // Where the sphere was from the snapshot's camera, widened by the way gone since.
    const Vec3 p = center + moved;
    const Vec4 v4 = s.view * Vec4{p.x, p.y, p.z, 1.0f};
    const Vec3 v{v4.x, v4.y, -v4.z}; // +z forward
    float occluder = 0.0f;
    if (!behind_drawn(s, v, radius + gone + k_light_occlusion_margin, occluder)) {
        return false;
    }
    // Parallax: what was drawn at `occluder` metres moved across the view by gone / occluder
    // as the camera went on, the sphere only by gone / its distance; widened by the difference
    // at its distance and tested again (round a wall's edge near the eye, a moving camera
    // hides nothing).
    if (gone > 0.0f) {
        const float wider = radius + gone * std::max(1.0f, (v.z + radius) / std::max(occluder, 1e-3f)) +
                            k_light_occlusion_margin;
        if (wider > radius + gone + k_light_occlusion_margin) {
            return std::isfinite(wider) && behind_drawn(s, v, wider, occluder);
        }
    }
    return true;
}

bool light_hidden_box(const DepthSnapshot& s, const DVec3& camera, const Vec3& lo, const Vec3& hi) {
    if (!s.valid || s.levels == 0 || s.first >= s.levels || s.width == 0 || s.height == 0 ||
        s.depths.size() < light_occlusion_texels(s.width, s.height, s.first, s.levels)) {
        return false;
    }
    if (!(lo.x <= hi.x && lo.y <= hi.y && lo.z <= hi.z) || !std::isfinite(lo.x + lo.y + lo.z + hi.x + hi.y + hi.z)) {
        return false;
    }
    const Vec3 moved = to_camera_relative(camera, s.camera);
    const float gone = length(moved);
    if (!(gone <= k_light_occlusion_reach)) {
        return false;
    }
    // In the snapshot's view: the box's centre, and its half sizes along the view's axes.
    const Vec3 p = (lo + hi) * 0.5f + moved;
    const Vec3 e = (hi - lo) * 0.5f;
    const Vec4 v4 = s.view * Vec4{p.x, p.y, p.z, 1.0f};
    const Vec3 v{v4.x, v4.y, -v4.z}; // +z forward
    const auto across = [&](int row) {
        return std::fabs(s.view.at(row, 0)) * e.x + std::fabs(s.view.at(row, 1)) * e.y + std::fabs(s.view.at(row, 2)) * e.z;
    };
    const Vec3 h{across(0), across(1), across(2)};
    // Widened by the way gone since, then (parallax, as light_hidden) by the difference at its
    // distance.
    const float grow = gone + k_light_occlusion_margin;
    float occluder = 0.0f;
    if (!box_behind_drawn(s, v, h + Vec3{grow, grow, grow}, occluder)) {
        return false;
    }
    if (gone > 0.0f) {
        const float wider = gone * std::max(1.0f, (v.z + h.z) / std::max(occluder, 1e-3f)) + k_light_occlusion_margin;
        if (wider > grow) {
            return std::isfinite(wider) && box_behind_drawn(s, v, h + Vec3{wider, wider, wider}, occluder);
        }
    }
    return true;
}

} // namespace giant::render
