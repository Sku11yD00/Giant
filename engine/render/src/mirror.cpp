#include "mirror.h"

#include <algorithm>
#include <cmath>

namespace giant::render {

namespace {

bool finite(const Vec3& v) { return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z); }

struct Candidate {
    Vec3 center{};
    Vec3 across{}; // unit
    Vec3 up{};     // unit
    Vec3 normal{}; // unit: the side that reflects
    float half_width = 0.0f;
    float half_height = 0.0f;
    float height = 0.0f;   // of the camera over the plane, metres
    float distance = 0.0f; // from the camera to the nearest of it
    float x0 = 0.0f, y0 = 0.0f, x1 = 0.0f, y1 = 0.0f;
    float area = 0.0f;     // of the screen it may cover (its box's)
    bool clipped = false;  // some of it is off the screen or behind the camera: its box is the tighter bound
};

// The camera's axes and the tangents of its half angles.
struct Lens {
    Vec3 right{}, above{}, forward{};
    float tan_x = 0.0f, tan_y = 0.0f, near_plane = 0.0f, fov = 0.0f;
    Quat q{};
};

Lens lens_of(const View& view, float aspect) {
    Lens l;
    l.q = normalize(view.orientation);
    l.fov = degrees_to_radians(std::clamp(view.vertical_fov_degrees, 1.0f, 170.0f));
    l.tan_y = std::tan(l.fov * 0.5f);
    l.tan_x = l.tan_y * aspect;
    l.near_plane = std::max(view.near_plane, 1e-4f);
    l.right = rotate(l.q, {1, 0, 0});
    l.above = rotate(l.q, {0, 1, 0});
    l.forward = rotate(l.q, {0, 0, -1});
    return l;
}

// What a reflector is to the view (false: it gets none).
bool measure(const Reflector& r, const View& view, const Lens& lens, float distance, Candidate& k) {
    const Vec3& right = lens.right;
    const Vec3& above = lens.above;
    const Vec3& forward = lens.forward;
    const float tan_x = lens.tan_x;
    const float tan_y = lens.tan_y;
    const float near_plane = lens.near_plane;
    const Vec3 c = to_camera_relative(r.center, view.position);
    if (!finite(c) || !finite(r.across) || !finite(r.up)) {
        return false;
    }
    k = Candidate{};
    k.half_width = length(r.across);
    k.half_height = length(r.up);
    if (!(k.half_width > 1e-3f) || !(k.half_height > 1e-3f)) {
        return false;
    }
    k.center = c;
    k.across = r.across / k.half_width;
    // (`up` taken at right angles to `across`: a slanted one is straightened.)
    const Vec3 straight = r.up - k.across * dot(r.up, k.across);
    k.half_height = length(straight);
    if (!(k.half_height > 1e-3f)) {
        return false;
    }
    k.up = straight / k.half_height;
    k.normal = cross(k.across, k.up);
    // Facing the camera, and the camera not in its surface.
    k.height = -dot(k.normal, c);
    if (!(k.height > 2.0f * k_mirror_margin)) {
        return false;
    }
    // The nearest of it.
    const float a = std::clamp(-dot(c, k.across), -k.half_width, k.half_width);
    const float b = std::clamp(-dot(c, k.up), -k.half_height, k.half_height);
    k.distance = length(c + k.across * a + k.up * b);
    if (!(k.distance < distance)) {
        return false;
    }
    // What of it lies ahead of the camera, on the screen: its box (its
    // outline cut at the camera's near plane first, so a floor or a sea
    // the camera stands on covers the screen up to its horizon, no more).
    bool any_ahead = false;
    k.x0 = k.y0 = 3.0e38f;
    k.x1 = k.y1 = -3.0e38f;
    Vec3 corners[4];
    float depths[4];
    for (u32 corner = 0; corner < 4; ++corner) {
        const bool east = corner == 1 || corner == 2;
        const bool north = corner >= 2;
        corners[corner] = c + k.across * (east ? k.half_width : -k.half_width) +
                          k.up * (north ? k.half_height : -k.half_height);
        depths[corner] = dot(corners[corner], forward);
    }
    const auto cover = [&](const Vec3& p, float depth) {
        any_ahead = true;
        const float x = dot(p, right) / (depth * tan_x);
        const float y = dot(p, above) / (depth * tan_y);
        k.x0 = std::min(k.x0, x);
        k.x1 = std::max(k.x1, x);
        k.y0 = std::min(k.y0, y);
        k.y1 = std::max(k.y1, y);
    };
    for (u32 corner = 0; corner < 4; ++corner) {
        const u32 next = (corner + 1) % 4;
        const bool ahead = depths[corner] > near_plane;
        if (ahead) {
            cover(corners[corner], depths[corner]);
        }
        k.clipped = k.clipped || !ahead;
        if (ahead != (depths[next] > near_plane)) {
            // The edge's point on the near plane.
            const float t = (near_plane - depths[corner]) / (depths[next] - depths[corner]);
            cover(corners[corner] + (corners[next] - corners[corner]) * t, near_plane);
        }
    }
    if (!any_ahead) {
        return false; // behind the camera
    }
    k.clipped = k.clipped || k.x0 < -1.0f || k.y0 < -1.0f || k.x1 > 1.0f || k.y1 > 1.0f;
    k.x0 = std::max(k.x0, -1.0f);
    k.y0 = std::max(k.y0, -1.0f);
    k.x1 = std::min(k.x1, 1.0f);
    k.y1 = std::min(k.y1, 1.0f);
    if (!(k.x1 > k.x0) || !(k.y1 > k.y0)) {
        return false; // out of view
    }
    k.area = (k.x1 - k.x0) * (k.y1 - k.y0);
    return true;
}

bool usable(float aspect, float distance) { return aspect > 0.0f && distance > 0.0f && std::isfinite(distance); }

} // namespace

void join_glass(std::vector<Reflector>& reflectors, const View& view, float distance) {
    // A reflector's unit sides and normal as measure() takes them (false: it has none).
    const auto sides = [](const Reflector& r, Vec3& across, Vec3& up, float& half_width, float& half_height) {
        if (!finite(r.across) || !finite(r.up)) return false;
        half_width = length(r.across);
        if (!(half_width > 1e-3f)) return false;
        across = r.across / half_width;
        const Vec3 straight = r.up - across * dot(r.up, across);
        half_height = length(straight);
        if (!(half_height > 1e-3f)) return false;
        up = straight / half_height;
        return true;
    };
    usize kept = 0;
    for (usize i = 0; i < reflectors.size(); ++i) {
        const Reflector r = reflectors[i];
        if (!r.glass) {
            reflectors[kept++] = r;
            continue;
        }
        Vec3 across, up;
        float half_width = 0.0f, half_height = 0.0f;
        if (!(distance > 0.0f) || !sides(r, across, up, half_width, half_height)) continue;
        const Vec3 c = to_camera_relative(r.center, view.position);
        if (!finite(c) || !(length(c) < distance + half_width + half_height)) continue;
        const Vec3 normal = cross(across, up);
        bool joined = false;
        for (usize g = 0; g < kept && !joined; ++g) {
            Reflector& group = reflectors[g];
            if (!group.glass) continue;
            Vec3 a, u;
            float w = 0.0f, h = 0.0f;
            sides(group, a, u, w, h); // (one kept: it has them)
            if (!(dot(cross(a, u), normal) > 0.9999f)) continue;
            const DVec3 apart = r.center - group.center;
            const Vec3 d{static_cast<float>(apart.x), static_cast<float>(apart.y), static_cast<float>(apart.z)};
            if (!(std::abs(dot(d, cross(a, u))) < k_glass_plane)) continue;
            // The box round both, along the group's sides (this one's may be turned in the plane).
            const float along = dot(d, a);
            const float above = dot(d, u);
            const float reach_a = std::abs(dot(across, a)) * half_width + std::abs(dot(up, a)) * half_height;
            const float reach_u = std::abs(dot(across, u)) * half_width + std::abs(dot(up, u)) * half_height;
            const float a0 = std::min(-w, along - reach_a), a1 = std::max(w, along + reach_a);
            const float u0 = std::min(-h, above - reach_u), u1 = std::max(h, above + reach_u);
            const Vec3 shift = a * (0.5f * (a0 + a1)) + u * (0.5f * (u0 + u1));
            group.center = group.center + DVec3{shift.x, shift.y, shift.z};
            group.across = a * (0.5f * (a1 - a0));
            group.up = u * (0.5f * (u1 - u0));
            joined = true;
        }
        if (!joined) {
            Reflector first = r;
            first.across = across * half_width;
            first.up = up * half_height;
            reflectors[kept++] = first;
        }
    }
    reflectors.resize(kept);
}

u32 choose_reflector(std::span<const Reflector> reflectors, const View& view, float aspect, float distance,
                     const DVec3* last, float water_distance, std::span<const float> cover) {
    if (reflectors.empty() || !(aspect > 0.0f)) {
        return ~0u;
    }
    const Lens lens = lens_of(view, aspect);
    Candidate best;
    u32 best_index = ~0u;
    Candidate kept;
    u32 kept_index = ~0u;
    for (usize i = 0; i < reflectors.size(); ++i) {
        Candidate k;
        const float reach = reflectors[i].water && water_distance >= 0.0f ? water_distance : distance;
        if (!usable(aspect, reach) || !measure(reflectors[i], view, lens, reach, k)) {
            continue;
        }
        // A window: none for a sliver of the screen, and a true mirror of a quarter its cover
        // comes first (the pane gives back a few hundredths of the light, the mirror all of it).
        if (reflectors[i].glass) {
            if (!(k.area > k_glass_cover)) {
                continue;
            }
            k.area *= k_glass_weight;
        }
        // (No more of the screen than it was seen to cover.)
        if (i < cover.size()) {
            if (!(cover[i] > 0.0f)) {
                continue;
            }
            k.area = std::min(k.area, cover[i]);
        }
        // The one covering most (the nearer of two that cover as much; the first given of two alike).
        if (best_index == ~0u || k.area > best.area || (k.area == best.area && k.distance < best.distance)) {
            best = k;
            best_index = static_cast<u32>(i);
        }
        // (Water's by its level near where it was: a sea's square follows the camera.)
        const DVec3& at = reflectors[i].center;
        // (A window group's by its plane and box: its middle moves as panes come into reach.)
        bool same_glass = false;
        if (last != nullptr && reflectors[i].glass) {
            const Vec3 d = to_camera_relative(*last, view.position) - k.center;
            same_glass = std::abs(dot(d, k.normal)) < 2.0f * k_glass_plane && std::abs(dot(d, k.across)) <= k.half_width &&
                         std::abs(dot(d, k.up)) <= k.half_height;
        }
        const bool same = last != nullptr &&
                          (at == *last || same_glass || (reflectors[i].water && at.y == last->y &&
                                           std::abs(at.x - last->x) + std::abs(at.z - last->z) < 64.0));
        if (same && kept_index == ~0u) {
            kept = k;
            kept_index = static_cast<u32>(i);
        }
    }
    // Last frame's keeps the view until another covers a good deal more.
    if (kept_index != ~0u && !(best.area > kept.area * k_mirror_takeover)) {
        return kept_index;
    }
    return best_index;
}

MirrorView plan_mirror(std::span<const Reflector> reflectors, const View& view, float aspect, float distance,
                       const DVec3* last, float water_distance, std::span<const float> cover) {
    const u32 chosen = choose_reflector(reflectors, view, aspect, distance, last, water_distance, cover);
    if (chosen == ~0u) {
        return {};
    }
    const float reach = reflectors[chosen].water && water_distance >= 0.0f ? water_distance : distance;
    MirrorView out = mirror_view(reflectors[chosen], view, aspect, reach);
    out.reflector = chosen;
    return out;
}

geometry::Frustum mirror_frustum(const MirrorView& m) {
    geometry::Frustum f;
    for (u32 i = 0; i < 5; ++i) {
        const Vec3 n{m.planes[i * 4], m.planes[i * 4 + 1], m.planes[i * 4 + 2]};
        f.planes[i] = {n.x, n.y, n.z, m.planes[i * 4 + 3] + dot(n, m.eye)};
    }
    return f;
}

MirrorView mirror_view(const Reflector& reflector, const View& view, float aspect, float distance) {
    MirrorView out;
    if (!usable(aspect, distance)) {
        return out;
    }
    const Lens lens = lens_of(view, aspect);
    Candidate best;
    if (!measure(reflector, view, lens, distance, best)) {
        return out;
    }
    const Quat q = lens.q;
    const float fov = lens.fov;
    const float tan_x = lens.tan_x;
    const float tan_y = lens.tan_y;
    const float near_plane = lens.near_plane;

    out.on = true;
    out.water = reflector.water;
    out.normal = best.normal;
    out.offset = best.height;
    out.center = best.center;
    out.across = best.across / best.half_width;
    out.up = best.up / best.half_height;
    out.distance = best.distance;
    out.fade = std::clamp((distance - best.distance) / (k_mirror_fade * distance), 0.0f, 1.0f);
    out.x0 = best.x0;
    out.y0 = best.y0;
    out.x1 = best.x1;
    out.y1 = best.y1;
    // The camera mirrored: its place through the plane, and its axes
    // mirrored with its right turned back (a half turn about the plane's
    // normal after a half turn about its own right: a rotation, whose image
    // is the reflection's flipped left to right).
    const Vec3 n = best.normal;
    out.eye = n * (-2.0f * best.height);
    out.view = view;
    out.view.position = view.position - DVec3{double(n.x), double(n.y), double(n.z)} * (2.0 * double(best.height));
    out.view.orientation = normalize(quat_from_axis_angle(n, k_pi) * q * quat_from_axis_angle({1, 0, 0}, k_pi));

    // Its culling: inside the planes through its eye and the reflector's
    // edges, and in front of the reflector's plane.
    const Vec3 corners[4] = {
        best.center - best.across * best.half_width - best.up * best.half_height,
        best.center + best.across * best.half_width - best.up * best.half_height,
        best.center + best.across * best.half_width + best.up * best.half_height,
        best.center - best.across * best.half_width + best.up * best.half_height,
    };
    const Vec3 to_middle = best.center - out.eye;
    for (u32 e = 0; e < 4; ++e) {
        Vec3 side = normalize_or_zero(cross(corners[e] - out.eye, corners[(e + 1) % 4] - out.eye));
        if (dot(side, to_middle) < 0.0f) {
            side = -side;
        }
        out.planes[e * 4 + 0] = side.x;
        out.planes[e * 4 + 1] = side.y;
        out.planes[e * 4 + 2] = side.z;
        out.planes[e * 4 + 3] = -dot(side, out.eye);
    }
    if (best.clipped) {
        // Not all of it shows: what the mirrored camera sees through its box on the screen
        // is the tighter bound (a sea's edges are kilometres off: the planes through them
        // would keep everything over the water, all round). Its image is the frame's
        // flipped left to right, so its box runs from -x1 to -x0.
        const Vec3 right = rotate(out.view.orientation, {1, 0, 0});
        const Vec3 above = rotate(out.view.orientation, {0, 1, 0});
        const Vec3 forward = rotate(out.view.orientation, {0, 0, -1});
        const Vec3 sides[4] = {
            right + forward * (best.x1 * tan_x),  // left of the image: x >= -x1
            forward * (-best.x0 * tan_x) - right, // right: x <= -x0
            above - forward * (best.y0 * tan_y),  // bottom: y >= y0
            forward * (best.y1 * tan_y) - above,  // top: y <= y1
        };
        for (u32 e = 0; e < 4; ++e) {
            const Vec3 side = normalize_or_zero(sides[e]);
            out.planes[e * 4 + 0] = side.x;
            out.planes[e * 4 + 1] = side.y;
            out.planes[e * 4 + 2] = side.z;
            out.planes[e * 4 + 3] = -dot(side, out.eye);
        }
    }
    out.planes[16] = n.x;
    out.planes[17] = n.y;
    out.planes[18] = n.z;
    out.planes[19] = best.height - k_mirror_margin;

    // Clip space: the mirrored camera's projection of positions relative to
    // the frame's camera, its depth 1 at the plane (a margin in front) and
    // falling with the distance in front of it. s keeps it above 0 anywhere
    // in the view: a point is no further in front of the plane than it is
    // from the eye.
    const Mat4 turned = perspective_reverse_z(fov, aspect, near_plane) * view_from_orientation(out.view.orientation);
    Mat4 m = turned;
    for (int row = 0; row < 4; ++row) {
        m.at(row, 3) = turned.at(row, 3) - (turned.at(row, 0) * out.eye.x + turned.at(row, 1) * out.eye.y +
                                            turned.at(row, 2) * out.eye.z);
    }
    const float s = 0.95f / std::sqrt(1.0f + tan_x * tan_x + tan_y * tan_y);
    m.at(2, 0) = m.at(3, 0) - s * n.x;
    m.at(2, 1) = m.at(3, 1) - s * n.y;
    m.at(2, 2) = m.at(3, 2) - s * n.z;
    m.at(2, 3) = m.at(3, 3) - s * (best.height - k_mirror_margin);
    out.view_proj = m;
    return out;
}

void mirror_scissor(const MirrorView& m, u32 width, u32 height, u32 out[4]) {
    // (The image is flipped left to right: the frame's x at -x.)
    const float w = static_cast<float>(width);
    const float h = static_cast<float>(height);
    const float left = std::floor((0.5f - 0.5f * m.x1) * w) - 1.0f;
    const float right = std::ceil((0.5f - 0.5f * m.x0) * w) + 1.0f;
    const float top = std::floor((0.5f - 0.5f * m.y1) * h) - 1.0f;
    const float bottom = std::ceil((0.5f - 0.5f * m.y0) * h) + 1.0f;
    const u32 px0 = static_cast<u32>(std::clamp(left, 0.0f, w));
    const u32 px1 = static_cast<u32>(std::clamp(right, 0.0f, w));
    const u32 py0 = static_cast<u32>(std::clamp(top, 0.0f, h));
    const u32 py1 = static_cast<u32>(std::clamp(bottom, 0.0f, h));
    out[0] = px0;
    out[1] = py0;
    out[2] = px1 > px0 ? px1 - px0 : 0u;
    out[3] = py1 > py0 ? py1 - py0 : 0u;
}

} // namespace giant::render
