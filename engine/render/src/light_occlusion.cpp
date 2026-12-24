#include "light_occlusion.h"

#include <algorithm>
#include <cmath>
#include <iterator>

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

void light_occlusion_nearest(DepthSnapshot& s) {
    s.nearest.clear();
    if (s.levels == 0 || s.first >= s.levels || s.depths.size() < light_occlusion_texels(s.width, s.height, s.first, s.levels)) {
        return;
    }
    s.nearest.resize(s.depths.size());
    const u64 first = u64{level_side(s.width, s.first)} * level_side(s.height, s.first);
    for (u64 i = 0; i < first; ++i) s.nearest[i] = std::isfinite(s.depths[i]) ? s.depths[i] : 0.0f;
    u64 child = 0;
    u64 at = first;
    for (u32 m = s.first + 1; m < s.levels; ++m) {
        const u32 w = level_side(s.width, m);
        const u32 h = level_side(s.height, m);
        const u32 cw = level_side(s.width, m - 1);
        const u32 ch = level_side(s.height, m - 1);
        for (u32 y = 0; y < h; ++y) {
            for (u32 x = 0; x < w; ++x) {
                // (Reverse Z: the nearest is the largest depth; the children as the HZB took them.)
                float d = 0.0f;
                for (u32 cy = y * ch / h; cy < std::min((y + 1) * ch / h + ((y + 1) * ch % h != 0 ? 1u : 0u), ch); ++cy) {
                    for (u32 cx = x * cw / w; cx < std::min((x + 1) * cw / w + ((x + 1) * cw % w != 0 ? 1u : 0u), cw); ++cx) {
                        d = std::max(d, s.nearest[child + u64{cy} * cw + cx]);
                    }
                }
                s.nearest[at + u64{y} * w + x] = d;
            }
        }
        child = at;
        at += u64{w} * h;
    }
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

namespace {

// A box in the snapshot's view space (+z forward): centre and three half axes.
struct ViewBox {
    Vec3 c;
    Vec3 a[3];
};

// Whether the box meets what lies over the texel's uv [u0, u1] x [v0, v1] from the near plane
// out to `zf` metres (the texel's farthest drawn): every face of that truncated pyramid, then
// the box's own axes (conservative: a near miss along an edge counts as meeting).
bool box_meets_texel(const DepthSnapshot& s, const ViewBox& b, float u0, float u1, float v0, float v1, float zf) {
    const float x0 = (2.0f * u0 - 1.0f) / s.p00;
    const float x1 = (2.0f * u1 - 1.0f) / s.p00;
    const float y0 = (1.0f - 2.0f * v1) / s.p11;
    const float y1 = (1.0f - 2.0f * v0) / s.p11;
    const float zn = s.near_plane * 0.5f; // (k_light_box_near: a turned view's eye sees a little nearer)
    const auto reach = [&](const Vec3& n) {
        return std::fabs(dot(n, b.a[0])) + std::fabs(dot(n, b.a[1])) + std::fabs(dot(n, b.a[2]));
    };
    // Inside: n . p <= d on every face.
    const auto outside = [&](const Vec3& n, float d) { return dot(n, b.c) - reach(n) > d; };
    if (outside({1.0f, 0.0f, -x1}, 0.0f) || outside({-1.0f, 0.0f, x0}, 0.0f) || outside({0.0f, 1.0f, -y1}, 0.0f) ||
        outside({0.0f, -1.0f, y0}, 0.0f) || outside({0.0f, 0.0f, 1.0f}, zf) || outside({0.0f, 0.0f, -1.0f}, -zn)) {
        return false;
    }
    if (!(zf < 1e29f)) return true; // (the sky over it: no far face, its corners unbounded)
    const Vec3 corners[8] = {{x0 * zn, y0 * zn, zn}, {x1 * zn, y0 * zn, zn}, {x0 * zn, y1 * zn, zn},
                             {x1 * zn, y1 * zn, zn}, {x0 * zf, y0 * zf, zf}, {x1 * zf, y0 * zf, zf},
                             {x0 * zf, y1 * zf, zf}, {x1 * zf, y1 * zf, zf}};
    for (const Vec3& axis : b.a) {
        const float len2 = dot(axis, axis);
        if (!(len2 > 1e-12f)) continue;
        const float mid = dot(axis, b.c);
        float lo = 1e30f, hi = -1e30f;
        for (const Vec3& k : corners) {
            const float t = dot(axis, k);
            lo = std::min(lo, t);
            hi = std::max(hi, t);
        }
        if (lo > mid + len2 || hi < mid - len2) return false;
    }
    return true;
}

// The box's part ahead of the near plane, as a box on the view's axes round it (false: none).
bool ahead_of_near(const ViewBox& b, float near_plane, ViewBox& out) {
    Vec3 corner[8];
    for (u32 k = 0; k < 8; ++k) {
        corner[k] = b.c + b.a[0] * ((k & 1u) ? 1.0f : -1.0f) + b.a[1] * ((k & 2u) ? 1.0f : -1.0f) +
                    b.a[2] * ((k & 4u) ? 1.0f : -1.0f);
    }
    Vec3 lo{1e30f, 1e30f, 1e30f};
    Vec3 hi{-1e30f, -1e30f, -1e30f};
    const auto take = [&](const Vec3& p) {
        lo = {std::min(lo.x, p.x), std::min(lo.y, p.y), std::min(lo.z, p.z)};
        hi = {std::max(hi.x, p.x), std::max(hi.y, p.y), std::max(hi.z, p.z)};
    };
    for (const Vec3& p : corner) {
        if (p.z >= near_plane) take(p);
    }
    // Where its edges (corners one bit apart) cross the plane.
    for (u32 k = 0; k < 8; ++k) {
        for (u32 bit = 1; bit < 8; bit <<= 1) {
            if ((k & bit) != 0u) continue;
            const Vec3& a = corner[k];
            const Vec3& c = corner[k | bit];
            if ((a.z < near_plane) == (c.z < near_plane)) continue;
            const float t = (near_plane - a.z) / (c.z - a.z);
            take(a + (c - a) * t);
        }
    }
    if (!(lo.x <= hi.x && lo.y <= hi.y && lo.z <= hi.z)) return false;
    lo.z = std::max(lo.z, near_plane); // (rounding)
    const Vec3 h = (hi - lo) * 0.5f;
    out = ViewBox{(lo + hi) * 0.5f, {{h.x, 0.0f, 0.0f}, {0.0f, h.y, 0.0f}, {0.0f, 0.0f, h.z}}};
    return true;
}

// The box wholly behind what the snapshot drew, texel by texel from the finest level that
// spans it in 2 x 2 down to the finest copied, where it meets one. The camera gone `gone`
// metres since: what a texel drew at z has moved across the view by up to gone / z against
// what lies behind it, so each texel stands for the farthest drawn that near it (its
// neighbours that far round; too far for a few: tried finer, or shown).
bool view_box_behind_drawn(const DepthSnapshot& s, const ViewBox& whole, bool edges_seen, float gone, u32& tests_left) {
    ViewBox b = whole;
    const float zn = s.near_plane * 0.5f;
    const float zmin = b.c.z - (std::fabs(b.a[0].z) + std::fabs(b.a[1].z) + std::fabs(b.a[2].z));
    if (!(zmin >= zn)) {
        // Round the camera (the room above, below, beside): the part ahead of that frame's eye,
        // when the view now looks nowhere that frame did not.
        if (!edges_seen || !std::isfinite(zmin)) return false;
        if (!ahead_of_near(whole, zn, b)) return true; // (wholly behind that frame's eye: and this one's)
    }
    // Its screen rectangle (uv): its corners, all ahead.
    float aabb[4] = {1e30f, 1e30f, -1e30f, -1e30f};
    for (u32 k = 0; k < 8; ++k) {
        const Vec3 p = b.c + b.a[0] * ((k & 1u) ? 1.0f : -1.0f) + b.a[1] * ((k & 2u) ? 1.0f : -1.0f) +
                       b.a[2] * ((k & 4u) ? 1.0f : -1.0f);
        const float u = p.x / p.z * s.p00 * 0.5f + 0.5f;
        const float v = -(p.y / p.z * s.p11) * 0.5f + 0.5f;
        aabb[0] = std::min(aabb[0], u);
        aabb[1] = std::min(aabb[1], v);
        aabb[2] = std::max(aabb[2], u);
        aabb[3] = std::max(aabb[3], v);
    }
    if (!std::isfinite(aabb[0] + aabb[1] + aabb[2] + aabb[3])) return false;
    if (!(aabb[0] >= 0.0f && aabb[1] >= 0.0f && aabb[2] <= 1.0f && aabb[3] <= 1.0f)) {
        if (!edges_seen) return false;
        aabb[0] = std::max(aabb[0], 0.0f);
        aabb[1] = std::max(aabb[1], 0.0f);
        aabb[2] = std::min(aabb[2], 1.0f);
        aabb[3] = std::min(aabb[3], 1.0f);
        if (!(aabb[0] < aabb[2] && aabb[1] < aabb[3])) return true; // (wholly off it: off this view too)
    }
    if (s.levels > 32) return false;
    u64 start[32] = {};
    for (u32 m = s.first + 1; m < s.levels; ++m) {
        start[m] = start[m - 1] + u64{level_side(s.width, m - 1)} * level_side(s.height, m - 1);
    }
    // The finest level spanning it in 2 x 2 texels.
    u32 level = s.levels - 1;
    for (u32 m = s.first; m < s.levels; ++m) {
        const u32 w = level_side(s.width, m);
        const u32 h = level_side(s.height, m);
        const u32 x0 = std::min(static_cast<u32>(aabb[0] * float(w)), w - 1);
        const u32 x1 = std::min(static_cast<u32>(aabb[2] * float(w)), w - 1);
        const u32 y0 = std::min(static_cast<u32>(aabb[1] * float(h)), h - 1);
        const u32 y1 = std::min(static_cast<u32>(aabb[3] * float(h)), h - 1);
        if (x1 - x0 <= 1 && y1 - y0 <= 1) {
            level = m;
            break;
        }
    }
    struct Texel {
        u32 level, x, y;
    };
    // (Depth first: at most 4 to start, then 9 a level down.)
    Texel todo[4 + 9 * 32];
    u32 count = 0;
    {
        const u32 w = level_side(s.width, level);
        const u32 h = level_side(s.height, level);
        const u32 x0 = std::min(static_cast<u32>(aabb[0] * float(w)), w - 1);
        const u32 x1 = std::min(static_cast<u32>(aabb[2] * float(w)), w - 1);
        const u32 y0 = std::min(static_cast<u32>(aabb[1] * float(h)), h - 1);
        const u32 y1 = std::min(static_cast<u32>(aabb[3] * float(h)), h - 1);
        for (u32 y = y0; y <= y1; ++y) {
            for (u32 x = x0; x <= x1; ++x) todo[count++] = {level, x, y};
        }
    }
    // The distance drawn at a texel (the sky: far beyond anything).
    const auto drawn = [&](u32 m, u32 x, u32 y) {
        const float d = s.depths[start[m] + u64{y} * level_side(s.width, m) + x];
        return std::isfinite(d) && d > 0.0f ? s.near_plane / d : 1e30f;
    };
    const auto nearer = [&](u32 m, u32 x, u32 y) {
        const float d = s.nearest[start[m] + u64{y} * level_side(s.width, m) + x];
        return d > 0.0f ? s.near_plane / d : 1e30f;
    };
    if (gone > 0.0f && s.nearest.size() != s.depths.size()) return false; // (no nearest made: unsure)
    // Texels the parallax swings across round a texel at level m drawn as near as z: gone / z
    // of the view (x / z), in texels.
    const auto round = [&](u32 m, float z) {
        if (!(gone > 0.0f)) return 0.0f;
        const float across = gone / std::max(z, 1e-3f) * std::max(s.p00, s.p11) * 0.5f;
        return across * float(std::max(level_side(s.width, m), level_side(s.height, m)));
    };
    u32 tests = 0;
    while (count > 0) {
        const Texel t = todo[--count];
        if (++tests > k_light_box_tests || tests_left == 0) return false;
        --tests_left;
        const u32 w = level_side(s.width, t.level);
        const u32 h = level_side(s.height, t.level);
        // Its farthest drawn, and (moved) its neighbours' within the parallax of the nearest
        // among them.
        float zf = drawn(t.level, t.x, t.y);
        bool too_far = false;
        if (gone > 0.0f) {
            // Moved: a ray from here to the box crosses the surface drawn round its way (so is
            // stopped) where that surface runs on unbroken; at an edge (a door's jamb before the
            // room beyond, the sky past a roof) it may slip past. Round the texel as far as the
            // nearest there swings (gone / its distance), looked at on the level where that is a
            // texel either way: an edge there (the farthest past twice the nearest) leaves this
            // texel unsure (tried finer, or shown); else it stands for its own farthest.
            float nearest = nearer(t.level, t.x, t.y);
            for (u32 pass = 0; pass < 2 && !too_far; ++pass) {
                u32 m = t.level;
                u32 x = t.x;
                u32 y = t.y;
                while (round(m, nearest) > 1.0f && m + 1 < s.levels) {
                    x = x * level_side(s.width, m + 1) / level_side(s.width, m);
                    y = y * level_side(s.height, m + 1) / level_side(s.height, m);
                    ++m;
                }
                if (round(m, nearest) > 1.0f) {
                    too_far = true; // (the whole view: no level small enough)
                    break;
                }
                const u32 mw = level_side(s.width, m);
                const u32 mh = level_side(s.height, m);
                float near_round = 1e30f;
                float far_round = 0.0f;
                for (u32 j = y > 0 ? y - 1 : 0; j <= std::min(y + 1, mh - 1); ++j) {
                    for (u32 i = x > 0 ? x - 1 : 0; i <= std::min(x + 1, mw - 1); ++i) {
                        near_round = std::min(near_round, nearer(m, i, j));
                        far_round = std::max(far_round, drawn(m, i, j));
                    }
                }
                if (!(far_round <= near_round * k_light_edge_ratio)) too_far = true;
                if (!(near_round < nearest)) break; // (nothing nearer swings further: done)
                nearest = near_round;
            }
        }
        const float u0 = float(t.x) / float(w);
        const float u1 = float(t.x + 1) / float(w);
        const float v0 = float(t.y) / float(h);
        const float v1 = float(t.y + 1) / float(h);
        if (!too_far && !box_meets_texel(s, b, u0, u1, v0, v1, zf)) continue; // (this texel hides its part)
        if (too_far && !box_meets_texel(s, b, u0, u1, v0, v1, 1e30f)) continue; // (not over it at all)
        if (t.level == s.first) return false; // (meets what the finest copied drew: may show)
        // The finer texels under it (a level of odd size: three across where it rounds).
        const u32 cw = level_side(s.width, t.level - 1);
        const u32 ch = level_side(s.height, t.level - 1);
        const u32 cx0 = t.x * cw / w;
        const u32 cx1 = std::min((t.x + 1) * cw / w + ((t.x + 1) * cw % w != 0 ? 1u : 0u), cw) - 1;
        const u32 cy0 = t.y * ch / h;
        const u32 cy1 = std::min((t.y + 1) * ch / h + ((t.y + 1) * ch % h != 0 ? 1u : 0u), ch) - 1;
        // (Only those under its rectangle.)
        const u32 rx0 = std::min(static_cast<u32>(aabb[0] * float(cw)), cw - 1);
        const u32 rx1 = std::min(static_cast<u32>(aabb[2] * float(cw)), cw - 1);
        const u32 ry0 = std::min(static_cast<u32>(aabb[1] * float(ch)), ch - 1);
        const u32 ry1 = std::min(static_cast<u32>(aabb[3] * float(ch)), ch - 1);
        for (u32 y = std::max(cy0, ry0); y <= std::min(cy1, ry1); ++y) {
            for (u32 x = std::max(cx0, rx0); x <= std::min(cx1, rx1); ++x) {
                if (count == std::size(todo)) return false; // (never: 3 x 3 at most a level)
                todo[count++] = {t.level - 1, x, y};
            }
        }
    }
    return true;
}

} // namespace

bool light_view_within(const DepthSnapshot& s, const Vec3& right, const Vec3& up, const Vec3& forward, float p00,
                       float p11, float near_plane) {
    if (!s.valid || !(p00 > 0.0f) || !(p11 > 0.0f) || !(near_plane >= s.near_plane)) return false;
    for (u32 k = 0; k < 4; ++k) {
        const Vec3 d = forward + right * (((k & 1u) ? 1.0f : -1.0f) / p00) + up * (((k & 2u) ? 1.0f : -1.0f) / p11);
        const Vec4 v4 = s.view * Vec4{d.x, d.y, d.z, 0.0f};
        const float z = -v4.z;
        if (!(z > 0.0f)) return false;
        // (Its edges, give or take rounding: a camera that only moved is within.)
        if (!(std::fabs(v4.x / z) * s.p00 <= 1.0001f && std::fabs(v4.y / z) * s.p11 <= 1.0001f)) return false;
    }
    return true;
}

bool light_hidden_box(const DepthSnapshot& s, const DVec3& camera, const Vec3& lo, const Vec3& hi, bool edges_seen,
                      u32* tests_left) {
    u32 unlimited = ~0u;
    u32& left = tests_left != nullptr ? *tests_left : unlimited;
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
    // In the snapshot's view: the box's centre, and its world axes there.
    const Vec3 p = (lo + hi) * 0.5f + moved;
    const Vec3 e = (hi - lo) * 0.5f;
    const Vec4 v4 = s.view * Vec4{p.x, p.y, p.z, 1.0f};
    const auto axis = [&](int col, float half) {
        return Vec3{s.view.at(0, col) * half, s.view.at(1, col) * half, -s.view.at(2, col) * half};
    };
    const auto widened = [&](float by) {
        return ViewBox{{v4.x, v4.y, -v4.z}, {axis(0, e.x + by), axis(1, e.y + by), axis(2, e.z + by)}};
    };
    // (Where it is from that frame's eye exactly: the move since is in each texel's parallax.)
    return view_box_behind_drawn(s, widened(k_light_box_margin), edges_seen, gone, left);
}

} // namespace giant::render
