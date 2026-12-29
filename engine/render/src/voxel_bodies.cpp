#include "voxel_bodies.h"

#include <algorithm>
#include <cmath>

namespace giant::render {

namespace {

i64 cell_of(double v) { return static_cast<i64>(std::floor(v / k_voxel_body_cell)); }

u64 key(i64 x, i64 y, i64 z) {
    // 21 bits a side: cells repeat every 33,000 km (a false match is only a capsule looked at for nothing).
    const u64 m = (u64{1} << 21) - 1;
    return (static_cast<u64>(x) & m) | ((static_cast<u64>(y) & m) << 21) | ((static_cast<u64>(z) & m) << 42);
}

// The points of segment a-b and of the ray from `o` along unit `d` (as far
// as `most`) nearest each other: their distance, and how far along the ray.
double segment_ray_distance(const DVec3& a, const DVec3& b, const DVec3& o, const DVec3& d, double most, double& along) {
    const DVec3 u = b - a;
    const DVec3 w = a - o;
    const double uu = dot(u, u);
    const double ud = dot(u, d);
    const double uw = dot(u, w);
    const double dw = dot(d, w);
    const double det = uu - ud * ud; // (d is unit)
    double s = det > 1e-12 * std::max(uu, 1.0) ? std::clamp((ud * dw - uw) / det, 0.0, 1.0) : 0.0;
    double t = std::clamp(dw + s * ud, 0.0, most);
    // The segment's point nearest that point of the ray, then the ray's again.
    if (uu > 1e-12) s = std::clamp((t * ud - uw) / uu, 0.0, 1.0);
    t = std::clamp(dw + s * ud, 0.0, most);
    along = t;
    return length(a + u * s - (o + d * t));
}

double segment_point_distance(const DVec3& a, const DVec3& b, const DVec3& p) {
    const DVec3 u = b - a;
    const double uu = dot(u, u);
    const double s = uu > 1e-12 ? std::clamp(dot(p - a, u) / uu, 0.0, 1.0) : 0.0;
    return length(a + u * s - p);
}

bool finite(const DVec3& v) { return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z); }

} // namespace

void VoxelBodies::forget() {
    m_anchors.clear();
    m_changes.clear();
}

void VoxelBodies::changed(const Anchor& at, const DVec3& from_sun) {
    const double radius = static_cast<double>(at.radius);
    const double half = length(at.b - at.a) * 0.5;
    const DVec3 mid = (at.a + at.b) * 0.5;
    VoxelBodyChange change;
    // Its cell: a person's is 32 m; a giant's limb takes one twice its length (with its ends) fits
    // in, so her body is a few boxes, not one a limb.
    double cell = k_voxel_body_track_cell;
    while (change.size < k_voxel_body_track_sizes && cell < 4.0 * (half + radius)) {
        cell *= 2.0;
        ++change.size;
    }
    const auto c = [cell](double v) { return static_cast<i64>(std::floor(v / cell)); };
    change.cell = key(c(mid.x), c(mid.y), c(mid.z));
    // What it reaches, and the ground the nearer part of its shadow falls on.
    const double reach = radius * static_cast<double>(k_voxel_body_reach);
    const DVec3 pad{reach, reach, reach};
    change.lo = DVec3{std::min(at.a.x, at.b.x), std::min(at.a.y, at.b.y), std::min(at.a.z, at.b.z)} - pad;
    change.hi = DVec3{std::max(at.a.x, at.b.x), std::max(at.a.y, at.b.y), std::max(at.a.z, at.b.z)} + pad;
    const DVec3 shadow = mid + from_sun * std::min(k_voxel_body_shadow_box + 6.0 * (half + radius), 1e5);
    if (dot(from_sun, from_sun) > 0.0) {
        change.lo = DVec3{std::min(change.lo.x, shadow.x - radius), std::min(change.lo.y, shadow.y - radius),
                          std::min(change.lo.z, shadow.z - radius)};
        change.hi = DVec3{std::max(change.hi.x, shadow.x + radius), std::max(change.hi.y, shadow.y + radius),
                          std::max(change.hi.z, shadow.z + radius)};
    }
    change.voxel = radius / static_cast<double>(k_voxel_body_least);
    change.first = change.voxel * k_voxel_body_first;
    change.until = m_track + k_voxel_body_change_frames;
    // Its cell's box from before grows; else a new one, or (full) in place of another (below),
    // whose bricks are the round's again.
    for (VoxelBodyChange& into : m_changes) {
        if (into.cell != change.cell || into.size != change.size) continue;
        into.lo = DVec3{std::min(into.lo.x, change.lo.x), std::min(into.lo.y, change.lo.y), std::min(into.lo.z, change.lo.z)};
        into.hi = DVec3{std::max(into.hi.x, change.hi.x), std::max(into.hi.y, change.hi.y), std::max(into.hi.z, change.hi.z)};
        into.voxel = std::max(into.voxel, change.voxel);
        into.first = std::max(into.first, change.first);
        into.until = change.until;
        return;
    }
    if (m_changes.size() < k_voxel_body_changes) {
        m_changes.push_back(change);
        return;
    }
    // In place of the smallest body's box, if smaller than this one's (the oldest of them); else of
    // the oldest of its own size from an earlier frame; else, while larger bodies hold more than half
    // the places, of the oldest of theirs from an earlier frame (a crowd on the move does not take a
    // giant's few boxes in the frames between her steps; a herd of giants does not keep everyone
    // else out). None of those: this one is the round's.
    VoxelBodyChange* smaller = nullptr;
    VoxelBodyChange* same = nullptr;
    VoxelBodyChange* larger = nullptr;
    u32 larger_ones = 0;
    for (VoxelBodyChange& held : m_changes) {
        if (held.size < change.size) {
            if (!smaller || held.size < smaller->size || (held.size == smaller->size && held.until < smaller->until)) smaller = &held;
        } else if (held.size == change.size) {
            if (held.until < change.until && (!same || held.until < same->until)) same = &held;
        } else {
            ++larger_ones;
            if (held.until < change.until && (!larger || held.until < larger->until)) larger = &held;
        }
    }
    if (larger_ones <= k_voxel_body_changes / 2) larger = nullptr;
    if (VoxelBodyChange* out = smaller ? smaller : same ? same : larger) *out = change;
}

void VoxelBodies::track(std::span<const Occluder> occluders, const Vec3& sun) {
    ++m_track;
    if (m_track == 0) { // wrapped
        m_changes.clear();
        m_track = 1;
    }
    std::erase_if(m_changes, [this](const VoxelBodyChange& c) { return c.until < m_track; });
    const bool sun_up = std::isfinite(sun.x + sun.y + sun.z) && dot(sun, sun) > 0.25f;
    const DVec3 from_sun = sun_up ? DVec3{sun.x, sun.y, sun.z} * (-1.0 / static_cast<double>(length(sun))) : DVec3{};
    // Each body against where it was last noted (its anchor), in the order they come: the same while
    // within a quarter metre of it, or a quarter of its radius if that is more (a giant's breath
    // moves her chest a metre, far less than the shade of a limb 30 m thick is soft),
    // and about as thick (one growing is noted again each quarter it gains), so one breathing where
    // it stands is no change. Bodies come in the
    // same order from frame to frame but for those that came or went, which are looked for a little
    // way on in either list.
    constexpr double k_same = 0.25, k_moved = 2.0, k_thick = 0.25;
    constexpr usize k_ahead = 64;
    const auto apart = [](const Anchor& x, const Anchor& y) {
        const DVec3 da = x.a - y.a, db = x.b - y.b;
        return std::max(dot(da, da), dot(db, db));
    };
    const auto within = [&](const Anchor& x, const Anchor& y, double least) {
        const double size = static_cast<double>(std::max(x.radius, y.radius));
        const double by = std::max(least, size * 0.25 * (least / k_same));
        return static_cast<double>(std::fabs(x.radius - y.radius)) <= size * k_thick && apart(x, y) <= by * by;
    };
    const auto same = [&](const Anchor& x, const Anchor& y) { return within(x, y, k_same); };
    m_anchors_next.clear();
    usize j = 0;
    for (usize i = 0; i < occluders.size(); ++i) {
        const Occluder& o = occluders[i];
        if (!finite(o.a) || !finite(o.b) || !std::isfinite(o.radius) || !(o.radius > 0.0f)) continue;
        if (!(length(o.b - o.a) * 0.5 <= static_cast<double>(k_voxel_body_max_half))) continue;
        const Anchor now{o.a, o.b, std::min(o.radius, k_voxel_body_max_radius)};
        const usize m = m_anchors.size();
        if (j < m && same(now, m_anchors[j])) {
            m_anchors_next.push_back(m_anchors[j++]);
            continue;
        }
        if (j < m && !within(now, m_anchors[j], k_moved)) {
            // Not this one moved: bodies went (its anchor is further on), or it is new (the anchor's is).
            usize k = j + 1;
            while (k < m && k <= j + k_ahead && !same(now, m_anchors[k])) ++k;
            if (k < m && k <= j + k_ahead) {
                for (; j < k; ++j) changed(m_anchors[j], from_sun);
                m_anchors_next.push_back(m_anchors[j++]);
                continue;
            }
            changed(now, from_sun);
            m_anchors_next.push_back(now);
            continue; // (the anchor waits for its own, or goes at the end)
        }
        if (j < m) changed(m_anchors[j++], from_sun); // moved: where it was, and where it is
        changed(now, from_sun);
        m_anchors_next.push_back(now);
    }
    for (; j < m_anchors.size(); ++j) changed(m_anchors[j], from_sun);
    std::swap(m_anchors, m_anchors_next);
}

void VoxelBodies::list(std::span<const Occluder> occluders, std::span<const gpu::LightJob> in,
                       const voxel::Clipmap& clipmap, const DVec3& camera, const Vec3& sun) {
    m_jobs.assign(in.begin(), in.end());
    m_bodies.clear();
    m_big.clear();
    m_cells.clear();
    m_gpu.clear();
    m_entries.clear();
    m_listed = 0;
    for (int axis = 0; axis < 3; ++axis) {
        m_cell_lo[axis] = 0;
        m_cell_hi[axis] = -1;
    }
    for (gpu::LightJob& j : m_jobs) j.brick[3] = 0;
    if (m_jobs.empty() || occluders.empty()) return;
    // Only capsules that count on the finest level lit this frame.
    double finest = 1e300;
    for (const gpu::LightJob& j : m_jobs) {
        if (gpu::light_job_level(j) < clipmap.levels()) finest = std::min(finest, clipmap.voxel_size(gpu::light_job_level(j)));
    }
    for (u32 i = 0; i < occluders.size(); ++i) {
        const Occluder& o = occluders[i];
        if (!finite(o.a) || !finite(o.b) || !std::isfinite(o.radius) || !(o.radius > 0.0f)) continue;
        Body body;
        body.source = i;
        body.a = o.a;
        body.b = o.b;
        body.radius = static_cast<double>(std::min(o.radius, k_voxel_body_max_radius));
        if (!(body.radius >= static_cast<double>(k_voxel_body_least) * finest)) continue;
        body.mid = (o.a + o.b) * 0.5;
        body.half = length(o.b - o.a) * 0.5;
        if (!(body.half <= static_cast<double>(k_voxel_body_max_half))) continue;
        // Not one too far for any brick it counts on: the coarsest level whose voxels it counts on
        // reaches so far from the camera, and it that much farther (its reach, its shadow).
        u32 coarsest = 0;
        while (coarsest + 1 < clipmap.levels() &&
               body.radius >= static_cast<double>(k_voxel_body_least) * clipmap.voxel_size(coarsest + 1)) {
            ++coarsest;
        }
        const double window = clipmap.brick_size(coarsest) * (static_cast<double>(clipmap.desc().bricks_per_axis) * 0.5 + 1.0) * 1.7320508;
        const bool big_one = body.radius >= static_cast<double>(k_voxel_body_big_radius);
        if (!big_one && length(body.mid - camera) > window + body.half + body.radius * static_cast<double>(k_voxel_body_reach) +
                                                         k_voxel_body_shadow + k_voxel_body_cell) {
            continue;
        }
        const u32 at = static_cast<u32>(m_bodies.size());
        m_bodies.push_back(body);
        if (body.radius >= static_cast<double>(k_voxel_body_big_radius)) {
            m_big.push_back(at);
            continue;
        }
        const double reach = body.radius * static_cast<double>(k_voxel_body_reach);
        const i64 x0 = cell_of(std::min(o.a.x, o.b.x) - reach), x1 = cell_of(std::max(o.a.x, o.b.x) + reach);
        const i64 y0 = cell_of(std::min(o.a.y, o.b.y) - reach), y1 = cell_of(std::max(o.a.y, o.b.y) + reach);
        const i64 z0 = cell_of(std::min(o.a.z, o.b.z) - reach), z1 = cell_of(std::max(o.a.z, o.b.z) + reach);
        if ((x1 - x0 + 1) * (y1 - y0 + 1) * (z1 - z0 + 1) > 64) { // (a long thin one)
            m_big.push_back(at);
            continue;
        }
        for (i64 z = z0; z <= z1; ++z)
            for (i64 y = y0; y <= y1; ++y)
                for (i64 x = x0; x <= x1; ++x) m_cells.emplace_back(key(x, y, z), at);
        const i64 lo[3] = {x0, y0, z0}, hi[3] = {x1, y1, z1};
        for (int axis = 0; axis < 3; ++axis) {
            const bool first = m_cell_hi[axis] < m_cell_lo[axis];
            m_cell_lo[axis] = first ? lo[axis] : std::min(m_cell_lo[axis], lo[axis]);
            m_cell_hi[axis] = first ? hi[axis] : std::max(m_cell_hi[axis], hi[axis]);
        }
    }
    if (m_bodies.empty()) return;
    std::sort(m_cells.begin(), m_cells.end());

    const bool sun_up = std::isfinite(sun.x + sun.y + sun.z) && dot(sun, sun) > 0.25f;
    const DVec3 to_sun = sun_up ? DVec3{sun.x, sun.y, sun.z} * (1.0 / static_cast<double>(length(sun))) : DVec3{};
    std::vector<Pick>& picks = m_picks;
    for (gpu::LightJob& j : m_jobs) {
        if (gpu::light_job_level(j) >= clipmap.levels()) continue;
        const voxel::BrickCoord b{j.brick[0], j.brick[1], j.brick[2]};
        const double size = clipmap.brick_size(gpu::light_job_level(j));
        const double voxel = size / 8.0;
        const DVec3 centre = clipmap.brick_min(gpu::light_job_level(j), b) + DVec3{size, size, size} * 0.5;
        const double round = size * 0.8660254; // the brick's sphere
        ++m_stamp;
        picks.clear();
        const auto consider = [&](u32 at) {
            Body& body = m_bodies[at];
            if (body.stamp == m_stamp) return;
            body.stamp = m_stamp;
            if (!(body.radius >= static_cast<double>(k_voxel_body_least) * voxel)) return;
            const bool big = body.radius >= static_cast<double>(k_voxel_body_big_radius);
            // Out of reach, and off the brick's way to the sun: not looked at closer.
            {
                const DVec3 v = body.mid - centre;
                const double size_of = body.half + body.radius;
                const double towards = dot(v, to_sun);
                const DVec3 off = v - to_sun * towards;
                const bool near_it = dot(v, v) <= (size_of + round + body.radius * static_cast<double>(k_voxel_body_reach)) *
                                                      (size_of + round + body.radius * static_cast<double>(k_voxel_body_reach));
                const bool shades = sun_up && towards > -(size_of + round) && dot(off, off) <= (size_of + round) * (size_of + round);
                if (!near_it && !shades) return;
            }
            // Between the brick and the sun: before all else.
            if (sun_up) {
                double along = 0.0;
                const double d = segment_ray_distance(body.a, body.b, centre, to_sun, big ? 1e9 : k_voxel_body_shadow + round, along);
                if (d <= body.radius + round && along > 0.0) {
                    picks.push_back({at, 1e6 + body.radius / std::max(along, body.radius)});
                    return;
                }
            }
            // Or near enough to hide some of its sky and light it.
            const double d = std::max(segment_point_distance(body.a, body.b, centre) - round, 0.0);
            if (d > body.radius * static_cast<double>(k_voxel_body_reach)) return;
            const double q = body.radius / std::max(d, voxel * 0.5); // (the wider and the nearer first)
            picks.push_back({at, std::min(q * q, 1e5)});
        };
        for (const u32 at : m_big) consider(at);
        // The small ones: only bricks whose voxels they count on (up to 4 m: 32 m bricks, a few cells).
        if (!m_cells.empty() && voxel <= static_cast<double>(k_voxel_body_big_radius) / static_cast<double>(k_voxel_body_least)) {
            m_looked.clear();
            const auto look = [&](const DVec3& lo, const DVec3& hi) {
                // (Only the cells in use: a brick far from every body looks in none.)
                const i64 x0 = std::max(cell_of(lo.x), m_cell_lo[0]), x1 = std::min(cell_of(hi.x), m_cell_hi[0]);
                const i64 y0 = std::max(cell_of(lo.y), m_cell_lo[1]), y1 = std::min(cell_of(hi.y), m_cell_hi[1]);
                const i64 z0 = std::max(cell_of(lo.z), m_cell_lo[2]), z1 = std::min(cell_of(hi.z), m_cell_hi[2]);
                for (i64 z = z0; z <= z1; ++z)
                    for (i64 y = y0; y <= y1; ++y)
                        for (i64 x = x0; x <= x1; ++x) {
                            const u64 k = key(x, y, z);
                            if (std::find(m_looked.begin(), m_looked.end(), k) != m_looked.end()) continue;
                            m_looked.push_back(k);
                            auto it = std::lower_bound(m_cells.begin(), m_cells.end(), std::pair<u64, u32>{k, 0u});
                            for (; it != m_cells.end() && it->first == k; ++it) consider(it->second);
                        }
            };
            const DVec3 half{size * 0.5, size * 0.5, size * 0.5};
            look(centre - half, centre + half); // (their reach is in the cells they were put in)
            if (sun_up) {
                // Towards the sun, a cell's length at a time (a shadow caster's own cells may not reach here).
                const DVec3 pad = half + DVec3{1.0, 1.0, 1.0} * static_cast<double>(k_voxel_body_big_radius);
                for (double t = 0.0; t < k_voxel_body_shadow; t += k_voxel_body_cell) {
                    const DVec3 p0 = centre + to_sun * t;
                    const DVec3 p1 = centre + to_sun * (t + k_voxel_body_cell);
                    look(DVec3{std::min(p0.x, p1.x), std::min(p0.y, p1.y), std::min(p0.z, p1.z)} - pad,
                         DVec3{std::max(p0.x, p1.x), std::max(p0.y, p1.y), std::max(p0.z, p1.z)} + pad);
                }
            }
        }
        if (picks.empty()) continue;
        const usize keep = std::min<usize>(picks.size(), k_max_voxel_bodies);
        std::partial_sort(picks.begin(), picks.begin() + static_cast<std::ptrdiff_t>(keep), picks.end(),
                          [](const Pick& x, const Pick& y) { return x.score != y.score ? x.score > y.score : x.body < y.body; });
        const u32 first = static_cast<u32>(m_entries.size());
        if (first >= (1u << 27)) continue; // (never: the count's bits)
        for (usize k = 0; k < keep; ++k) {
            Body& body = m_bodies[picks[k].body];
            if (body.gpu == ~0u) {
                const Occluder& o = occluders[body.source];
                const Vec3 a = to_camera_relative(body.a, camera);
                const Vec3 e = to_camera_relative(body.b, camera);
                const float radius = static_cast<float>(body.radius);
                gpu::VoxelBody g{};
                g.a[0] = a.x;
                g.a[1] = a.y;
                g.a[2] = a.z;
                g.radius = radius;
                g.b[0] = e.x;
                g.b[1] = e.y;
                g.b[2] = e.z;
                const auto channel = [](float v) { return std::isfinite(v) ? std::clamp(v, 0.0f, 1.0f) : 0.0f; };
                g.albedo[0] = channel(o.albedo.x);
                g.albedo[1] = channel(o.albedo.y);
                g.albedo[2] = channel(o.albedo.z);
                body.gpu = static_cast<u32>(m_gpu.size());
                m_gpu.push_back(g);
                ++m_listed;
            }
            m_entries.push_back(body.gpu);
        }
        j.brick[3] = static_cast<i32>((first << 4) | static_cast<u32>(keep));
    }
}

} // namespace giant::render
