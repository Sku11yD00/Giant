#include "lights.h"

#include "local_shadows.h"

#include <algorithm>
#include <cmath>
#include <unordered_map>

namespace giant::render {

namespace {

constexpr float k_pi = 3.14159265358979f;
constexpr float k_max_outer = 89.0f * k_pi / 180.0f;
constexpr float k_max_light = 1e9f; // colour x intensity, per channel

bool finite(const Vec3& v) { return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z); }

float clamped_range(float range) { return std::isfinite(range) ? std::clamp(range, 0.01f, 1000.0f) : 0.01f; }

float rect_size(float metres) { return std::isfinite(metres) ? std::clamp(metres, 0.01f, 100.0f) : 1.0f; }

// A light's reach: a rect's at least its own size across (its light is cut
// off by distance from its middle: a long strip must light all along it).
float light_range(const LocalLight& light) {
    const float range = clamped_range(light.range);
    if (light.kind != LightKind::rect) return range;
    const float w = rect_size(light.width), h = rect_size(light.height);
    return std::min(std::max(range, std::sqrt(w * w + h * h)), 1000.0f);
}

// The source's size as the shading softens with it (a rect: its stand-in where lit as a point).
Vec3 spot_direction(const LocalLight& light) {
    const Vec3 d = light.direction;
    const float len = finite(d) ? length(d) : 0.0f;
    return len > 1e-6f ? d * (1.0f / len) : Vec3{0.0f, -1.0f, 0.0f};
}

// A rect's width's way, square to its facing `d` (any such where `right` is
// along it or not given).
Vec3 rect_right(const LocalLight& light, const Vec3& d) {
    Vec3 r = finite(light.right) ? light.right - d * dot(light.right, d) : Vec3{};
    float len = length(r);
    if (!(len > 1e-4f)) {
        r = std::abs(d.y) < 0.9f ? cross(Vec3{0.0f, 1.0f, 0.0f}, d) : cross(d, Vec3{1.0f, 0.0f, 0.0f});
        len = length(r);
    }
    return r * (1.0f / len);
}

float outer_angle(const LocalLight& light) {
    return std::isfinite(light.outer_angle) ? std::clamp(light.outer_angle, 0.001f, k_max_outer) : k_max_outer;
}

// The light a lamp of unit power (range, source radius) sheds on the
// ground k_ground_drop below it, summed over the ground (the shading's
// falloff, lights.slang: window^2 / (d^2 + source^2), times the cosine).
// Merged lamps are made as bright as to light the ground as much.
constexpr float k_ground_drop = 1.5f; // metres: a lamp's height over what it lights
float ground_light(float range, float source) {
    const float h = std::min(k_ground_drop, range * 0.5f);
    const float out = std::sqrt(std::max(range * range - h * h, 0.0f));
    constexpr int k_steps = 48;
    const float step = out / static_cast<float>(k_steps);
    float sum = 0.0f;
    for (int k = 0; k < k_steps; ++k) {
        const float rho = (static_cast<float>(k) + 0.5f) * step;
        const float d2 = rho * rho + h * h;
        const float q = d2 / (range * range);
        const float window = std::clamp(1.0f - q * q, 0.0f, 1.0f);
        sum += 2.0f * k_pi * rho * step * window * window / (d2 + source * source) * (h / std::sqrt(d2));
    }
    return sum;
}

// The share of a point light's light on the ground a spot sends: its cone
// (cone^2 in the shading, ramping in cos from outer to inner) over the
// sphere, all of it landing near, seen from far.
float spot_share(const LocalLight& l) {
    if (l.kind == LightKind::rect) return 0.5f; // (cos over its half: half a full-half cone's)
    if (l.kind != LightKind::spot) return 1.0f;
    const float outer = outer_angle(l);
    const float inner = std::isfinite(l.inner_angle) ? std::clamp(l.inner_angle, 0.0f, outer) : 0.0f;
    return 1.0f - (2.0f * std::cos(inner) + std::cos(outer)) / 3.0f;
}

} // namespace

float light_reach(const LocalLight& light) { return light_range(light); }

float light_slice_scale() {
    return static_cast<float>(k_light_slices) / std::log2(k_light_far / k_light_near);
}

u32 light_slice(float depth) {
    if (!(depth > k_light_near)) {
        return 0;
    }
    const float s = std::floor(std::log2(depth / k_light_near) * light_slice_scale());
    return s >= static_cast<float>(k_light_slices) ? k_light_slices : static_cast<u32>(s);
}

float light_source(const LocalLight& light, float range) {
    if (light.kind == LightKind::rect) {
        return std::min(0.5f * std::sqrt(rect_size(light.width) * rect_size(light.height)), range * 0.5f);
    }
    return std::isfinite(light.source_radius) ? std::clamp(light.source_radius, 0.0f, range * 0.5f) : 0.0f;
}

gpu::Light to_gpu(const LocalLight& light, const DVec3& camera) {
    gpu::Light out{};
    const Vec3 t = to_camera_relative(light.position, camera);
    out.position[0] = t.x;
    out.position[1] = t.y;
    out.position[2] = t.z;
    out.range = light_range(light);
    const float intensity = std::isfinite(light.intensity) ? std::max(light.intensity, 0.0f) : 0.0f;
    const Vec3 c = finite(light.color) ? light.color : Vec3{};
    // (Kept finite: an overflow would turn the pixel's light to NaN.)
    out.color[0] = std::min(std::max(c.x, 0.0f) * intensity, k_max_light);
    out.color[1] = std::min(std::max(c.y, 0.0f) * intensity, k_max_light);
    out.color[2] = std::min(std::max(c.z, 0.0f) * intensity, k_max_light);
    out.source_radius = light_source(light, out.range);
    out.glow = light.glow ? 1u : 0u;
    if (light.kind == LightKind::rect) {
        const Vec3 d = spot_direction(light);
        out.direction[0] = d.x;
        out.direction[1] = d.y;
        out.direction[2] = d.z;
        out.spot_scale = 0.0f;
        out.spot_offset = 1.0f;
        const Vec3 r = rect_right(light, d);
        out.right[0] = r.x;
        out.right[1] = r.y;
        out.right[2] = r.z;
        out.half_width = rect_size(light.width) * 0.5f;
        out.half_height = rect_size(light.height) * 0.5f;
    } else if (light.kind == LightKind::spot) {
        const Vec3 d = spot_direction(light);
        out.direction[0] = d.x;
        out.direction[1] = d.y;
        out.direction[2] = d.z;
        const float outer = outer_angle(light);
        const float inner = std::isfinite(light.inner_angle) ? std::clamp(light.inner_angle, 0.0f, outer) : 0.0f;
        const float cos_outer = std::cos(outer);
        // (A relative floor: the narrowest cones still reach full light.)
        const float scale = 1.0f / std::max(std::cos(inner) - cos_outer, 1e-4f * (1.0f - cos_outer));
        out.spot_scale = scale;
        out.spot_offset = -cos_outer * scale;
    } else {
        out.direction[1] = -1.0f;
        out.spot_scale = 0.0f;
        out.spot_offset = 1.0f;
    }
    return out;
}

void light_bounds(const LocalLight& light, const DVec3& camera, Vec3& center, float& radius) {
    const Vec3 t = to_camera_relative(light.position, camera);
    const float range = light_range(light);
    center = t;
    radius = range;
    if (light.kind != LightKind::spot) {
        return;
    }
    // The sphere around the cone out to `range` (and its round cap).
    const Vec3 d = spot_direction(light);
    const float angle = outer_angle(light);
    if (angle <= k_pi * 0.25f) {
        radius = range / (2.0f * std::cos(angle));
        center = t + d * radius;
    } else {
        radius = range * std::sin(angle);
        center = t + d * (range * std::cos(angle));
    }
}

void bin_lights(std::span<const LocalLight> lights, const View& view, float aspect,
                const geometry::Frustum& frustum, LightBins& out, const DepthSnapshot* drawn_depth,
                const LocalShadows* lit_boxes) {
    out.lights.clear();
    out.sources.clear();
    out.merged_lamps.clear();
    out.merged_at.clear();
    out.entries.clear();
    out.overflow = false;
    out.lamps = 0;
    out.merged = 0;
    out.hidden = 0;
    out.boxed = 0;
    out.box_hidden = 0;
    out.box_untried = 0;
    out.hidden_shadows.clear();
    out.clusters.assign(usize{k_light_clusters} * 2, 0);
    if (lights.empty() || !(aspect > 0.0f)) {
        return;
    }
    const Quat q = normalize(view.orientation); // (as view_from_orientation)
    const Vec3 right = rotate(q, {1.0f, 0.0f, 0.0f});
    const Vec3 up = rotate(q, {0.0f, 1.0f, 0.0f});
    const Vec3 forward = rotate(q, {0.0f, 0.0f, -1.0f});
    const float fov = degrees_to_radians(std::clamp(view.vertical_fov_degrees, 1.0f, 170.0f));
    const float p11 = 1.0f / std::tan(fov * 0.5f);
    const float p00 = p11 / aspect;
    const float near_plane = std::max(view.near_plane, 1e-4f);

    struct Candidate {
        u32 index; // in the frame's lights, or (merged) in `merged`
        float key; // distance to the light's sphere (0 inside)
        Vec3 center;
        float radius;
        bool merged = false;
        u32 lamps = 1; // the lamps it stands for
        Vec3 half{};   // a lit box's half sizes (world axes; x < 0... none: the sphere)
        bool boxed = false;
    };
    std::vector<Candidate> candidates;
    // Far lamps by merge cell: (level, cell) -> their group.
    struct Group {
        std::vector<u32> lamps; // indices in the frame's lights
    };
    std::vector<Group> groups;
    std::unordered_map<u64, u32> group_of;
    // In the frustum, not wholly past the far distance, and not hidden behind what a
    // finished frame drew.
    const bool test_depth = drawn_depth != nullptr && drawn_depth->valid;
    // (The view looks nowhere that frame did not: a lit box's part off that frame's view is off this one's.)
    const bool edges_seen = test_depth && light_view_within(*drawn_depth, right, up, forward, p00, p11, near_plane);
    u32 box_tests_left = k_light_box_frame_tests;
    const auto seen = [&](const Vec3& c, float r, u32 shadow_id) {
        if (!geometry::sphere_in_frustum(frustum, c, r) || dot(c, forward) - r > k_light_far) return false;
        if (test_depth && light_hidden(*drawn_depth, view.position, c, r)) {
            ++out.hidden;
            if (shadow_id != 0) out.hidden_shadows.push_back(shadow_id);
            return false;
        }
        return true;
    };
    // A lamp's lit box (camera-relative, within its sphere), if its shadow (or its room's
    // measuring, LocalShadows::measure) tells one.
    const auto lit_box = [&](const LocalLight& l, const Vec3& c, float r, Vec3& lo, Vec3& hi) {
        DVec3 wlo, whi;
        if (lit_boxes == nullptr || LocalShadows::box_key(l) == 0 || !lit_boxes->bound(l, wlo, whi)) return false;
        lo = to_camera_relative(wlo, view.position);
        hi = to_camera_relative(whi, view.position);
        lo = {std::max(lo.x, c.x - r), std::max(lo.y, c.y - r), std::max(lo.z, c.z - r)};
        hi = {std::min(hi.x, c.x + r), std::min(hi.y, c.y + r), std::min(hi.z, c.z + r)};
        return finite(lo) && finite(hi);
    };
    // The same as `seen` for a box: in the frustum (each plane against its corner furthest in)
    // and not hidden.
    const auto seen_box = [&](const Vec3& lo, const Vec3& hi, u32 shadow_id) {
        if (!(lo.x <= hi.x && lo.y <= hi.y && lo.z <= hi.z)) return false; // (lights nothing in reach)
        for (const Vec4& p : frustum.planes) {
            const Vec3 far{p.x >= 0.0f ? hi.x : lo.x, p.y >= 0.0f ? hi.y : lo.y, p.z >= 0.0f ? hi.z : lo.z};
            if (p.x * far.x + p.y * far.y + p.z * far.z + p.w < 0.0f) return false;
        }
        const Vec3 e = (hi - lo) * 0.5f;
        const Vec3 m = (lo + hi) * 0.5f;
        const float ahead = dot(m, forward) - (std::fabs(forward.x) * e.x + std::fabs(forward.y) * e.y + std::fabs(forward.z) * e.z);
        if (ahead > k_light_far) return false;
        if (test_depth && box_tests_left == 0) ++out.box_untried;
        if (test_depth && light_hidden_box(*drawn_depth, view.position, lo, hi, edges_seen, &box_tests_left)) {
            ++out.hidden;
            ++out.box_hidden;
            if (shadow_id != 0) out.hidden_shadows.push_back(shadow_id);
            return false;
        }
        return true;
    };
    struct BoxedLamp {
        u32 index;
        u32 shadow_id;
        float key; // the box's distance (0 round the camera)
        Vec3 lo, hi;
    };
    std::vector<BoxedLamp> boxed_waiting;
    // A lamp near enough to stand alone: by its lit box where it has one, else its sphere.
    const auto take = [&](u32 i, const LocalLight& l, const Vec3& c, float r) {
        Vec3 lo, hi;
        // (Its sphere out of view: so is its box. Tested first, the box is looked up for few.)
        if (lit_boxes != nullptr && LocalShadows::box_key(l) != 0 &&
            (!geometry::sphere_in_frustum(frustum, c, r) || dot(c, forward) - r > k_light_far)) {
            return;
        }
        if (lit_box(l, c, r, lo, hi)) {
            ++out.boxed;
            // (Tried after all, nearest first: the frame's texel tests go to the lamps that matter most.)
            const Vec3 out_of{std::max({lo.x, 0.0f, -hi.x}), std::max({lo.y, 0.0f, -hi.y}), std::max({lo.z, 0.0f, -hi.z})};
            boxed_waiting.push_back({i, l.shadow_id, length(out_of), lo, hi});
            return;
        }
        if (seen(c, r, l.shadow_id)) candidates.push_back({i, std::max(length(c) - r, 0.0f), c, r});
    };
    for (u32 i = 0; i < lights.size(); ++i) {
        const LocalLight& l = lights[i];
        if (!std::isfinite(l.position.x + l.position.y + l.position.z) || !(l.intensity > 0.0f) || !std::isfinite(l.intensity) ||
            !finite(l.color) || !(std::max({l.color.x, l.color.y, l.color.z}) > 0.0f)) {
            continue;
        }
        Vec3 c;
        float r;
        light_bounds(l, view.position, c, r);
        r += r * 1e-3f + 1e-3f; // (the light itself can sit on the sphere: GPU rounding must not lose it)
        if (!finite(c)) {
            continue;
        }
        const float key = std::max(length(c) - r, 0.0f);
        if (key >= k_light_merge_distance) {
            // A far lamp small against its merge cell joins the cell's
            // group, in view or not (by distance alone: turning the view
            // must not change a group; the group is tested for view after).
            const float cell = std::exp2(std::floor(std::log2(length(c) * k_light_merge_angle)));
            if (r <= cell * 0.5f) {
                const auto at = [&](double v) {
                    return static_cast<u64>(static_cast<i64>(std::floor(v / double(cell)))) & 0x7ffffull;
                };
                const u64 level = static_cast<u64>(std::log2(cell)) & 0x3full;
                const u64 k = level | (at(l.position.x) << 6) | (at(l.position.y) << 25) | (at(l.position.z) << 44);
                const auto [it, added] = group_of.try_emplace(k, static_cast<u32>(groups.size()));
                if (added) {
                    groups.emplace_back();
                }
                groups[it->second].lamps.push_back(i);
                continue;
            }
        }
        take(i, l, c, r);
    }
    // Each group: one lamp alone stays itself; more are summed into one.
    std::vector<LocalLight> merged;
    std::vector<double> weights; // a group's lamps' powers (brightest channel)
    for (const Group& g : groups) {
        if (g.lamps.size() == 1) {
            const LocalLight& l = lights[g.lamps[0]];
            Vec3 c;
            float r;
            light_bounds(l, view.position, c, r);
            r += r * 1e-3f + 1e-3f;
            take(g.lamps[0], l, c, r);
            continue;
        }
        Vec3 total{};
        DVec3 centre{};
        double weight = 0.0;
        double ground = 0.0; // what they all light of the ground (power x ground_light)
        weights.clear();
        for (const u32 i : g.lamps) {
            const LocalLight& l = lights[i];
            const float power = std::max(l.intensity, 0.0f) * spot_share(l);
            const Vec3 c{std::min(std::max(l.color.x, 0.0f) * power, k_max_light),
                         std::min(std::max(l.color.y, 0.0f) * power, k_max_light),
                         std::min(std::max(l.color.z, 0.0f) * power, k_max_light)};
            total = total + c;
            const double w = std::max({c.x, c.y, c.z});
            weights.push_back(w);
            centre = centre + l.position * w;
            weight += w;
            const float range = light_range(l);
            ground += w * double(ground_light(range, light_source(l, range)));
        }
        const float peak = std::max({total.x, total.y, total.z});
        if (!(weight > 0.0) || !(peak > 0.0f) || !std::isfinite(peak)) continue;
        centre = centre * (1.0 / weight);
        // One shadow for lamps packed together (a chandelier's bulbs, a rack of candles) when
        // one of them casts: from their middle, the plain mean of their places (it stays put as
        // one flickers, so the shadow is not drawn again for that), where the light is then put
        // too. Lamps spread wider cast none, as before: a shadow from the wrong place is worse
        // than none. Nor does a group too small to see.
        DVec3 middle{};
        double least = 1.0e30; // the smallest range among them
        double clear = 0.0;    // the widest of their own shadows' near distances
        float housing = 0.0f;  // and the largest of their housings
        u32 caster = 0;        // the smallest shadow id among them (0: none casts)
        for (const u32 i : g.lamps) {
            const LocalLight& l = lights[i];
            middle = middle + l.position;
            least = std::min(least, double(light_range(l)));
            clear = std::max(clear, double(std::isfinite(l.shadow_near) ? std::clamp(l.shadow_near, 0.0f, 1000.0f) : 0.1f));
            if (std::isfinite(l.shadow_housing)) housing = std::max(housing, l.shadow_housing);
            if (l.shadow_id != 0 && (caster == 0 || l.shadow_id < caster)) caster = l.shadow_id;
        }
        middle = middle * (1.0 / double(g.lamps.size()));
        double apart = 0.0; // the furthest of them from the middle
        for (const u32 i : g.lamps) apart = std::max(apart, double(length(lights[i].position - middle)));
        const bool casts = caster != 0 && apart <= least * double(k_light_merge_shadow_spread);
        if (casts) centre = middle;
        double reach = 0.0;
        double spread = 0.0; // power-weighted mean squared distance from the centre
        for (usize k = 0; k < g.lamps.size(); ++k) {
            const LocalLight& l = lights[g.lamps[k]];
            const double d = length(l.position - centre);
            reach = std::max(reach, d + double(light_range(l)));
            spread += d * d * weights[k];
        }
        LocalLight m;
        m.position = centre;
        m.kind = LightKind::point;
        m.range = clamped_range(static_cast<float>(reach));
        m.source_radius = std::min(static_cast<float>(std::sqrt(std::max(spread / weight, 0.0))), m.range * 0.5f);
        // As bright as lights the ground as much as they all did: spread
        // wider and softer, the same light in all.
        const double own = double(ground_light(m.range, m.source_radius));
        const double scale = own > 0.0 ? ground / (weight * own) : 0.0;
        m.intensity = static_cast<float>(std::min(double(peak) * scale, double(k_max_light)));
        m.color = total * (1.0f / peak);
        if (!(m.intensity > 0.0f) || !std::isfinite(m.intensity)) continue;
        if (casts && double(m.range) >= double(length(to_camera_relative(centre, view.position))) * double(k_light_merge_shadow_size)) {
            // Its id is made of its lamps' smallest: the same while that lamp is in the group,
            // however far the camera goes (and not that lamp's own, whose tiles are kept for
            // when it is near again). The top bit keeps it from an entity's lamp's; from an
            // effect's or another group's, only chance does (the nearer of two then casts).
            u64 h = (u64{caster} + 1u) * 0x9E3779B97F4A7C15ull;
            h ^= h >> 29;
            m.shadow_id = static_cast<u32>(h) | 0x80000000u;
            if (m.shadow_id == ~0u) m.shadow_id = 0x80000001u; // (~0: the renderer's free tile)
            // Nothing among the lamps casts (their fittings): in steps, so lamps that swing do
            // not change it every frame (a change leaves the group unshadowed until drawn).
            const double step = least / 16.0;
            m.shadow_near = static_cast<float>(std::min(std::ceil(apart / step) * step + clear + double(std::min(housing, 0.5f)), double(m.range))); // (and their fittings)
            m.shadow_housing = housing;
        }
        Vec3 c;
        float r;
        light_bounds(m, view.position, c, r);
        r += r * 1e-3f + 1e-3f;
        if (!finite(c) || !seen(c, r, m.shadow_id)) continue;
        candidates.push_back({static_cast<u32>(merged.size()), std::max(length(c) - r, 0.0f), c, r, true,
                              static_cast<u32>(g.lamps.size())});
        merged.push_back(m);
    }
    std::stable_sort(boxed_waiting.begin(), boxed_waiting.end(),
                     [](const BoxedLamp& a, const BoxedLamp& b) { return a.key < b.key; });
    for (const BoxedLamp& b : boxed_waiting) {
        if (!seen_box(b.lo, b.hi, b.shadow_id)) continue;
        Candidate cand{b.index, b.key, (b.lo + b.hi) * 0.5f, length((b.hi - b.lo) * 0.5f)};
        cand.half = (b.hi - b.lo) * 0.5f;
        cand.boxed = true;
        candidates.push_back(cand);
    }
    std::stable_sort(candidates.begin(), candidates.end(),
                     [](const Candidate& a, const Candidate& b) { return a.key < b.key; });
    if (candidates.size() > k_max_lights) {
        candidates.resize(k_max_lights);
        out.overflow = true;
    }

    // The clusters each light may touch: tiles x0..x1, y0..y1, slices z0..z1 (inclusive).
    struct Box {
        u32 x0, x1, y0, y1, z0, z1;
    };
    std::vector<Box> boxes;
    boxes.reserve(candidates.size());
    const auto tile = [](float ndc01, u32 count) {
        const float v = std::floor(ndc01 * static_cast<float>(count));
        return static_cast<u32>(std::clamp(v, 0.0f, static_cast<float>(count - 1)));
    };
    for (const Candidate& c : candidates) {
        // Its reach along the view's axes: the sphere's radius, or a lit box's turned in.
        const auto across = [&](const Vec3& axis) {
            return c.boxed ? std::fabs(axis.x) * c.half.x + std::fabs(axis.y) * c.half.y + std::fabs(axis.z) * c.half.z
                           : c.radius;
        };
        const float hx = across(right);
        const float hy = across(up);
        const float hz = across(forward);
        const float depth = dot(c.center, forward);
        const float d0 = depth - hz;
        const float d1 = depth + hz;
        Box b{0, k_light_columns - 1, 0, k_light_rows - 1, 0, 0};
        if (d0 > near_plane) {
            // The corners of its view-space box, projected.
            const float cx = dot(c.center, right);
            const float cy = dot(c.center, up);
            const float x0 = p00 * std::min((cx - hx) / d0, (cx - hx) / d1);
            const float x1 = p00 * std::max((cx + hx) / d0, (cx + hx) / d1);
            const float y0 = p11 * std::min((cy - hy) / d0, (cy - hy) / d1);
            const float y1 = p11 * std::max((cy + hy) / d0, (cy + hy) / d1);
            if (x1 < -1.0f || x0 > 1.0f || y1 < -1.0f || y0 > 1.0f) {
                continue; // off screen
            }
            b.x0 = tile(x0 * 0.5f + 0.5f, k_light_columns);
            b.x1 = tile(x1 * 0.5f + 0.5f, k_light_columns);
            b.y0 = tile(0.5f - y1 * 0.5f, k_light_rows); // screen rows run down
            b.y1 = tile(0.5f - y0 * 0.5f, k_light_rows);
        }
        b.z0 = std::min(light_slice(d0), k_light_slices - 1);
        b.z1 = std::min(light_slice(d1), k_light_slices - 1);
        boxes.push_back(b);
        out.lights.push_back(to_gpu(c.merged ? merged[c.index] : lights[c.index], view.position));
        if (c.boxed) {
            // Its lit box from the light: shading lights nothing outside it (lights.slang).
            gpu::Light& g = out.lights.back();
            g.boxed = 1u;
            const Vec3 from{g.position[0], g.position[1], g.position[2]};
            const Vec3 lo = c.center - c.half - from;
            const Vec3 hi = c.center + c.half - from;
            g.box_lo[0] = lo.x;
            g.box_lo[1] = lo.y;
            g.box_lo[2] = lo.z;
            g.box_hi[0] = hi.x;
            g.box_hi[1] = hi.y;
            g.box_hi[2] = hi.z;
        }
        out.sources.push_back(c.merged ? k_merged_light : c.index);
        out.merged_at.push_back(c.merged ? c.index : k_merged_light);
        out.merged += c.merged ? 1u : 0u;
        out.lamps += c.lamps;
    }
    out.merged_lamps = std::move(merged);

    // Count per cluster (the first k_max_lights_per_cluster in order),
    // then place each light's index in its clusters in the same order.
    const auto each_cluster = [](const Box& b, auto&& fn) {
        for (u32 z = b.z0; z <= b.z1; ++z) {
            for (u32 y = b.y0; y <= b.y1; ++y) {
                for (u32 x = b.x0; x <= b.x1; ++x) {
                    fn(light_cluster(x, y, z));
                }
            }
        }
    };
    for (const Box& b : boxes) {
        each_cluster(b, [&](u32 cluster) {
            u32& count = out.clusters[usize{cluster} * 2 + 1];
            if (count < k_max_lights_per_cluster) {
                ++count;
            } else {
                out.overflow = true;
            }
        });
    }
    u32 running = 0;
    for (usize i = 0; i < out.clusters.size(); i += 2) {
        out.clusters[i] = running;
        running += out.clusters[i + 1];
    }
    out.entries.resize(running);
    std::vector<u32> filled(k_light_clusters, 0);
    for (u32 li = 0; li < boxes.size(); ++li) {
        each_cluster(boxes[li], [&](u32 cluster) {
            u32& n = filled[cluster];
            if (n < out.clusters[usize{cluster} * 2 + 1]) {
                out.entries[out.clusters[usize{cluster} * 2] + n++] = li;
            }
        });
    }
}

} // namespace giant::render
