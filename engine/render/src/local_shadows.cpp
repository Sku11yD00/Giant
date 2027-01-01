#include "local_shadows.h"

#include "lights.h"

#include <algorithm>
#include <bit>
#include <cmath>

namespace giant::render {

namespace {

constexpr u64 k_forget_frames = 600; // an entry unused this long gives its tiles back
constexpr u64 k_retry_frames = 30;   // one with no room for the size it wants asks again this much later
constexpr float k_guard = 4.0f;      // texels of guard band round a cube face (its edges are read from 6 texels off)
constexpr double k_sway_margin = 2.0; // metres: what a swaying thing may move from its rest box

bool sphere_touches_box(const DVec3& c, double r, const DVec3& lo, const DVec3& hi) {
    const double dx = std::max({lo.x - c.x, 0.0, c.x - hi.x});
    const double dy = std::max({lo.y - c.y, 0.0, c.y - hi.y});
    const double dz = std::max({lo.z - c.z, 0.0, c.z - hi.z});
    return dx * dx + dy * dy + dz * dz <= r * r;
}

Vec3 unit_or(const Vec3& v, const Vec3& fallback) {
    const float len = length(v);
    return len > 1e-6f && std::isfinite(len) ? v * (1.0f / len) : fallback;
}

float clamped_near(const LocalLight& l, float range) {
    const float n = std::isfinite(l.shadow_near) ? l.shadow_near : 0.1f;
    return std::clamp(n, 0.01f, std::max(range * 0.5f, 0.01f));
}

// The near distance a lamp's lit box is measured from: its shadow's; a lamp casting none was never
// set for one (its own shade or fitting may sit inside the 0.1 m default and would close the box
// round it): at least 30 cm.
constexpr float k_room_near = 0.3f;
float box_near(const LocalLight& l, float range) {
    const float n = clamped_near(l, range);
    return l.shadow_id != 0 ? n : std::max(n, std::min(k_room_near, std::max(range * 0.5f, 0.01f)));
}

} // namespace

bool LocalShadows::face_sees_box(LightKind kind, const Vec3& direction, float outer, u32 face, const DVec3& light,
                                 const DVec3& lo, const DVec3& hi, u32 size) {
    if (!(lo.x <= hi.x && lo.y <= hi.y && lo.z <= hi.z)) return false;
    Vec3 forward;
    Vec3 right;
    face_axes(kind, direction, face, forward, right);
    const Vec3 up = cross(right, forward);
    const double t = tan_half(kind, outer, size);
    // The box's centre (from the light) and half extents.
    const DVec3 c{0.5 * (lo.x + hi.x) - light.x, 0.5 * (lo.y + hi.y) - light.y, 0.5 * (lo.z + hi.z) - light.z};
    const DVec3 e{0.5 * (hi.x - lo.x), 0.5 * (hi.y - lo.y), 0.5 * (hi.z - lo.z)};
    const auto side = [&](const Vec3& across, double sign) {
        // Inward normal of the side: forward * t + sign * across, through the
        // light; the box's corner farthest along it is inside (or on it).
        const DVec3 n{forward.x * t + sign * across.x, forward.y * t + sign * across.y,
                      forward.z * t + sign * across.z};
        const double reach = std::fabs(n.x) * e.x + std::fabs(n.y) * e.y + std::fabs(n.z) * e.z;
        return n.x * c.x + n.y * c.y + n.z * c.z >= -reach;
    };
    return side(right, 1.0) && side(right, -1.0) && side(up, 1.0) && side(up, -1.0);
}

void LocalShadows::face_axes(LightKind kind, const Vec3& direction, u32 face, Vec3& forward, Vec3& right) {
    if (kind == LightKind::spot) {
        forward = unit_or(direction, {0.0f, -1.0f, 0.0f});
        // Across the axis: the world axis least along it, made square to it.
        const Vec3 a = std::fabs(forward.x) < 0.9f ? Vec3{1.0f, 0.0f, 0.0f} : Vec3{0.0f, 0.0f, 1.0f};
        right = unit_or(a - forward * dot(a, forward), {0.0f, 0.0f, 1.0f});
        return;
    }
    const float s = (face & 1u) == 0u ? 1.0f : -1.0f;
    switch (face / 2) {
    case 0:
        forward = {s, 0.0f, 0.0f};
        right = {0.0f, 0.0f, 1.0f};
        break;
    case 1:
        forward = {0.0f, s, 0.0f};
        right = {1.0f, 0.0f, 0.0f};
        break;
    default:
        forward = {0.0f, 0.0f, s};
        right = {1.0f, 0.0f, 0.0f};
        break;
    }
}

float LocalShadows::tan_half(LightKind kind, float outer_angle, u32 size) {
    const float guard = 1.0f + 2.0f * k_guard / static_cast<float>(std::max(size, 1u));
    if (kind == LightKind::spot) {
        const float a = std::isfinite(outer_angle) ? std::clamp(outer_angle, 0.001f, 1.553f) : 1.553f;
        return std::tan(a) * guard;
    }
    // A little over 45 degrees: k_guard texels each side for filtering.
    return guard;
}

Mat4 LocalShadows::face_matrix(const Face& f, const DVec3& camera) {
    const Vec3 l = to_camera_relative(f.position, camera);
    const Vec3 up = cross(f.right, f.forward);
    const float inv = 1.0f / f.tan_half;
    Mat4 m;
    const auto row = [&m](int r, const Vec3& v, float w) {
        m.at(r, 0) = v.x;
        m.at(r, 1) = v.y;
        m.at(r, 2) = v.z;
        m.at(r, 3) = w;
    };
    row(0, f.right * inv, -dot(f.right, l) * inv);
    row(1, up * inv, -dot(up, l) * inv);
    row(2, Vec3{}, f.near);
    row(3, f.forward, -dot(f.forward, l));
    return m;
}

void LocalShadows::face_planes(const Face& f, const DVec3& camera, float out[20]) {
    const Vec3 l = to_camera_relative(f.position, camera);
    const Vec3 up = cross(f.right, f.forward);
    const auto plane = [&](u32 i, const Vec3& n_raw, float extra) {
        const Vec3 n = unit_or(n_raw, f.forward);
        out[i * 4 + 0] = n.x;
        out[i * 4 + 1] = n.y;
        out[i * 4 + 2] = n.z;
        out[i * 4 + 3] = -dot(n, l) - extra;
    };
    plane(0, f.forward * f.tan_half + f.right, 0.0f); // x >= -1
    plane(1, f.forward * f.tan_half - f.right, 0.0f); // x <= 1
    plane(2, f.forward * f.tan_half + up, 0.0f);
    plane(3, f.forward * f.tan_half - up, 0.0f);
    // Not the near plane (the four sides already keep to what is in front;
    // the projection clips what is nearer than `near`) but the far one: the
    // light reaches `range` and no further, so nothing past it is culled in
    // or drawn (a lamp's side faces would otherwise take in all the land to
    // the horizon).
    plane(4, -f.forward, -std::max(f.range, f.near));
}

void LocalShadows::light_planes(const Face& f, const DVec3& camera, float out[20]) {
    const Vec3 l = to_camera_relative(f.position, camera);
    const float r = std::max(f.range, f.near);
    const auto plane = [&](u32 i, const Vec3& n, float edge) { // inward n, n . p >= edge
        out[i * 4 + 0] = n.x;
        out[i * 4 + 1] = n.y;
        out[i * 4 + 2] = n.z;
        out[i * 4 + 3] = -edge;
    };
    plane(0, {1.0f, 0.0f, 0.0f}, l.x - r);
    plane(1, {-1.0f, 0.0f, 0.0f}, -(l.x + r));
    plane(2, {0.0f, 0.0f, 1.0f}, l.z - r);
    plane(3, {0.0f, 0.0f, -1.0f}, -(l.z + r));
    plane(4, {0.0f, 1.0f, 0.0f}, l.y - r);
}

u32 LocalShadows::tiles_used() const {
    u32 n = 0;
    for (const u32 o : m_owner) n += o != k_free ? 1u : 0u;
    return (n + 3) / 4;
}

bool LocalShadows::allocate(u32 count, bool top, u32& first) {
    const u32 room = static_cast<u32>(m_owner.size());
    if (count == 0 || count > room) return false;
    if (top) {
        for (u32 t = room - count + 1; t-- > 0;) {
            u32 k = count;
            while (k > 0 && m_owner[t + k - 1] == k_free) --k;
            if (k == 0) {
                first = t;
                return true;
            }
            if (t < count - k) break;
            t -= count - k; // (below the taken tile, with the loop's own step)
        }
        return false;
    }
    for (u32 t = 0; t + count <= room; ++t) {
        u32 k = 0;
        while (k < count && m_owner[t + k] == k_free) ++k;
        if (k == count) {
            first = t;
            return true;
        }
        t += k; // past the taken tile
    }
    return false;
}

bool LocalShadows::find_room(u32 count, bool top, u32 id, u32 rank, u32& first) {
    if (count >= m_failed) return false; // (a nearer light found none this plan)
    if (allocate(count, top, first)) return true;
    const u32 room = static_cast<u32>(m_owner.size());
    constexpr u32 k_never = ~0u;
    constexpr u32 k_wanted = 1024; // a wanted light's tiles against an unwanted one's
    constexpr u32 k_hidden = 64;   // a hidden one's (under every wanted one's: k_wanted - 4 x k_max_shadowed_lights)
    const auto cost_of = [&](u32 owner) {
        if (owner == k_free) return 0u;
        if (owner == id) return k_never;
        const auto at = std::lower_bound(m_rank.begin(), m_rank.end(), std::pair<u32, u32>{owner, 0u});
        if (at == m_rank.end() || at->first != owner) {
            // Not wanted: a light hidden behind a wall in the view gives its tiles up after those
            // of lights out of the view.
            return std::binary_search(m_hidden.begin(), m_hidden.end(), owner) ? k_hidden : 1u;
        }
        // (The furthest first: each place nearer costs a little more.)
        return at->second > rank ? k_wanted - std::min(at->second, k_max_shadowed_lights) * 4u : k_never;
    };
    u32 best = k_never;
    u32 best_at = 0;
    for (u32 t = 0; count <= room && t + count <= room; ++t) {
        u32 cost = 0;
        u32 before = k_free;
        u32 k = 0;
        for (; k < count; ++k) {
            const u32 owner = m_owner[t + k];
            if (owner == before) continue;
            before = owner;
            const u32 c = cost_of(owner);
            if (c == k_never) break;
            cost += c;
        }
        if (k < count) {
            t += k; // past the one that stays
            continue;
        }
        if (cost < best || (top && cost == best)) {
            best = cost;
            best_at = t;
        }
    }
    if (best == k_never) {
        m_failed = count;
        return false;
    }
    for (u32 k = 0; k < count; ++k) {
        if (m_owner[best_at + k] != k_free) release(m_owner[best_at + k]);
    }
    first = best_at;
    return true;
}

void LocalShadows::give_back(u32 first, u32 quarter_tiles) {
    for (u32 k = 0; k < quarter_tiles; ++k) m_owner[first + k] = k_free;
}

void LocalShadows::release(u32 id) {
    const auto it = m_entries.find(id);
    if (it == m_entries.end()) return;
    const Entry& e = it->second;
    give_back(e.first, e.count * quarters(e.size));
    if (e.was_size != 0) give_back(e.was_first, e.count * quarters(e.was_size));
    m_entries.erase(it);
}

void LocalShadows::undo_draws(usize from) {
    for (usize i = from; i < m_draws.size(); ++i) {
        const Face& f = m_draws[i];
        const u32 id = f.tile < m_owner.size() ? m_owner[f.tile] : k_free;
        const auto it = m_entries.find(id);
        if (it == m_entries.end()) continue;
        if (f.tile < it->second.first) continue;
        const u32 face = (f.tile - it->second.first) / quarters(it->second.size);
        if (face >= it->second.count) continue; // (the tiles it had before a change of size)
        it->second.dirty |= 1u << face;
        it->second.drawn &= ~(1u << face); // what the tile holds is unknown
    }
    m_draws.resize(std::min(from, m_draws.size()));
}

void LocalShadows::invalidate_all(bool bounds) {
    for (auto& [id, e] : m_entries) e.dirty = (1u << e.count) - 1u;
    if (bounds) forget_bounds();
}

void LocalShadows::forget_bounds() {
    if (!m_bounds.empty()) ++m_forgets; // (counted when there was something to forget)
    m_bounds.clear();
    m_change_log.clear();
    m_measured_at.clear(); // (their readings refused: measured again)
    m_bounds_cleared_at = m_frame; // (readings of plans up to this one may hold what changed unseen)
}

u32 LocalShadows::bounds_whole() const {
    u32 n = 0;
    for (const auto& [id, b] : m_bounds) {
        const u32 every = (1u << b.count) - 1u;
        if (b.count != 0 && (b.have & every) == every) ++n;
    }
    return n;
}

namespace {

constexpr u64 k_bound_forget_frames = 3600; // a lit box unasked this long is dropped
constexpr usize k_most_grown = 16;          // changes kept apart per lamp (more: the oldest two as one)
constexpr usize k_logged_plans = 8;         // changes kept by plan, for readings arriving late
constexpr usize k_logged_boxes = 64;        // a plan's changes kept apart (more: the rest as one)
// Plans a lamp measured alone waits before it is again (its reading on its way: the frames in
// flight and the ring of copies, with room to spare).
constexpr u64 k_measure_wait = 8;
constexpr u64 k_longest_wait = 30; // frames a moved light's faces wait for room in the budget
constexpr u64 k_measure_most_wait = 256; // (one moving every time it is measured)

bool shadow_id_merged(u32 id) { return (id & 0x80000000u) != 0u; } // (lights.cpp: far lamp groups' ids)

// What a caster box may have shadowed of a lamp at `p` reaching `range`: the space behind it
// from the lamp out to its reach (the box's corners and their rays cut where they are `range`
// along the way to its middle), or (the lamp in or beside it) all the lamp reaches.
void shadowed_by(const DVec3& p, double range, const DVec3& lo, const DVec3& hi, DVec3& out_lo, DVec3& out_hi) {
    out_lo = p - DVec3{range, range, range};
    out_hi = p + DVec3{range, range, range};
    const DVec3 mid = (lo + hi) * 0.5 - p;
    const double to_mid = length(mid);
    if (!(to_mid > 1e-6) || !std::isfinite(to_mid)) return;
    const DVec3 axis = mid * (1.0 / to_mid);
    DVec3 a{1e300, 1e300, 1e300};
    DVec3 b{-1e300, -1e300, -1e300};
    for (u32 k = 0; k < 8; ++k) {
        const DVec3 c{(k & 1u) != 0u ? hi.x : lo.x, (k & 2u) != 0u ? hi.y : lo.y, (k & 4u) != 0u ? hi.z : lo.z};
        const DVec3 d = c - p;
        const double along = dot(d, axis);
        // (A corner beside or behind the lamp: the box spans too wide an angle.)
        if (!(along > 0.25 * length(d))) return;
        const DVec3 far = p + d * (std::max(range, along) / along);
        a = {std::min({a.x, c.x, far.x}), std::min({a.y, c.y, far.y}), std::min({a.z, c.z, far.z})};
        b = {std::max({b.x, c.x, far.x}), std::max({b.y, c.y, far.y}), std::max({b.z, c.z, far.z})};
    }
    out_lo = {std::max(a.x, out_lo.x), std::max(a.y, out_lo.y), std::max(a.z, out_lo.z)};
    out_hi = {std::min(b.x, out_hi.x), std::min(b.y, out_hi.y), std::min(b.z, out_hi.z)};
}

DVec3 dmin(const DVec3& a, const DVec3& b) { return {std::min(a.x, b.x), std::min(a.y, b.y), std::min(a.z, b.z)}; }
DVec3 dmax(const DVec3& a, const DVec3& b) { return {std::max(a.x, b.x), std::max(a.y, b.y), std::max(a.z, b.z)}; }

} // namespace

// A changed caster box (sway margin in) grows the lamp's lit box by what it may have shadowed,
// marked with the faces that see it: gone once those are all read drawn at `stamp` or later.
void LocalShadows::grow_bound(Bound& b, u64 stamp, const DVec3& clo, const DVec3& chi) const {
    const DVec3 grow{k_sway_margin, k_sway_margin, k_sway_margin};
    const DVec3 lo = clo - grow;
    const DVec3 hi = chi + grow;
    const bool finite = std::isfinite(lo.x + lo.y + lo.z + hi.x + hi.y + hi.z);
    if (finite && !sphere_touches_box(b.position, b.range, lo, hi)) return;
    u32 mask = 0;
    for (u32 face = 0; face < b.count; ++face) {
        // (As plan marks faces to draw again: those it marks are among these, whatever their size.)
        if (!finite || face_sees_box(b.kind, b.direction, b.outer, face, b.position, lo, hi, k_local_shadow_size)) {
            mask |= 1u << face;
        }
    }
    if (mask == 0u) return; // (no face sees it: it shadows nothing the lamp lights)
    Grown g{stamp, mask, {}, {}};
    if (finite) {
        shadowed_by(b.position, b.range, lo, hi, g.lo, g.hi);
    } else {
        g.lo = b.position - DVec3{b.range, b.range, b.range};
        g.hi = b.position + DVec3{b.range, b.range, b.range};
    }
    b.grown.push_back(g);
    if (b.grown.size() > k_most_grown) {
        Grown& x = b.grown[0];
        const Grown& y = b.grown[1];
        x.stamp = std::max(x.stamp, y.stamp);
        x.mask |= y.mask;
        x.lo = dmin(x.lo, y.lo);
        x.hi = dmax(x.hi, y.hi);
        b.grown.erase(b.grown.begin() + 1);
    }
    b.fresh = false;
}

void LocalShadows::note_changes(std::span<const std::pair<DVec3, DVec3>> changed, bool all) {
    if (all) {
        forget_bounds();
        return;
    }
    // (This frame's plan, if any, is the next: what it draws holds these.)
    const u64 stamp = m_frame + 1;
    if ((++m_notes & 63u) == 0u) {
        for (auto it = m_bounds.begin(); it != m_bounds.end();) {
            it = it->second.used + k_bound_forget_frames < m_frame ? m_bounds.erase(it) : std::next(it);
        }
        std::erase_if(m_measured_at, [this](const auto& m) { return m.second.at + k_measure_most_wait * 2 < m_frame; });
    }
    if (changed.empty()) return;
    // Kept by plan for readings still on their way (their lamps' boxes get them on arrival).
    if (m_change_log.empty() || m_change_log.back().first != stamp) {
        m_change_log.push_back({stamp, {}});
        if (m_change_log.size() > k_logged_plans) m_change_log.erase(m_change_log.begin());
    }
    auto& logged = m_change_log.back().second;
    DVec3 all_lo{1e300, 1e300, 1e300};
    DVec3 all_hi{-1e300, -1e300, -1e300};
    for (const auto& [lo, hi] : changed) {
        all_lo = dmin(all_lo, lo);
        all_hi = dmax(all_hi, hi);
        if (logged.size() < k_logged_boxes) {
            logged.push_back({lo, hi});
        } else {
            logged.back() = {dmin(logged.back().first, lo), dmax(logged.back().second, hi)};
        }
    }
    if (m_bounds.empty()) return;
    const bool finite = std::isfinite(all_lo.x + all_lo.y + all_lo.z + all_hi.x + all_hi.y + all_hi.z);
    const DVec3 grow{k_sway_margin, k_sway_margin, k_sway_margin};
    for (auto& [id, b] : m_bounds) {
        // (Most lamps are nowhere near any of them.)
        if (finite && !sphere_touches_box(b.position, b.range, all_lo - grow, all_hi + grow)) continue;
        for (const auto& [lo, hi] : changed) grow_bound(b, stamp, lo, hi);
    }
}

void LocalShadows::read_bounds(u64 frame, std::span<const Face> faces, std::span<const float> boxes) {
    for (usize i = 0; i < faces.size() && (i + 1) * 6 <= boxes.size(); ++i) {
        const Face& f = faces[i];
        if (f.face >= 6 || f.count == 0 || f.count > 6 || f.id == 0 || shadow_id_merged(f.id)) continue;
        if (frame <= m_bounds_cleared_at) { // (drawn before what changed unseen)
            ++m_readings_refused;
            continue;
        }
        const float* v = &boxes[i * 6];
        bool finite = true;
        for (u32 k = 0; k < 6; ++k) finite = finite && std::isfinite(v[k]);
        Bound& b = m_bounds[f.id];
        if (!(b.position == f.position) || b.kind != f.kind || !(b.direction == f.direction) || b.outer != f.outer ||
            b.near != f.near || b.range != f.range || b.count != f.count) {
            b = Bound{};
            b.position = f.position;
            b.kind = f.kind;
            b.direction = f.direction;
            b.outer = f.outer;
            b.near = f.near;
            b.range = f.range;
            b.count = f.count;
            b.used = m_frame;
            // What changed since these were drawn (it reached no box of this lamp's then).
            for (const auto& [stamp, logged] : m_change_log) {
                if (stamp <= frame) continue;
                for (const auto& [lo, hi] : logged) grow_bound(b, stamp, lo, hi);
            }
        }
        if (frame < b.drawn[f.face] && (b.have & (1u << f.face)) != 0u) continue; // (an older reading)
        b.fresh = false;
        if (!finite) {
            b.have &= ~(1u << f.face);
            continue;
        }
        // Each way, a texel and a half more (lights.slang moves the point that far off its
        // surface before it looks; a small tile's texel, the larger: old tiles of another size
        // may stand in) at the farthest along the face's axis it reaches, and a little for rounding.
        const Vec3 lo{v[0], v[1], v[2]};
        const Vec3 hi{v[3], v[4], v[5]};
        const float along = std::max(lo.x * f.forward.x, hi.x * f.forward.x) + std::max(lo.y * f.forward.y, hi.y * f.forward.y) +
                            std::max(lo.z * f.forward.z, hi.z * f.forward.z);
        const float margin =
            1.6f * 2.0f * f.tan_half * std::max(along, 0.0f) / static_cast<float>(k_local_shadow_small) + 0.01f;
        b.lo[f.face] = lo - Vec3{margin, margin, margin};
        b.hi[f.face] = hi + Vec3{margin, margin, margin};
        b.drawn[f.face] = frame;
        b.have |= 1u << f.face;
        ++m_faces_read;
        // A change is in what every face that sees it holds once they are all drawn after it.
        std::erase_if(b.grown, [&b](const Grown& g) {
            for (u32 k = 0; k < b.count; ++k) {
                if ((g.mask & (1u << k)) != 0u && ((b.have & (1u << k)) == 0u || b.drawn[k] < g.stamp)) return false;
            }
            return true;
        });
    }
}

bool LocalShadows::bound(const LocalLight& l, DVec3& lo, DVec3& hi) const {
    const u32 key = box_key(l);
    if (key == 0) return false;
    const auto it = m_bounds.find(key);
    if (it == m_bounds.end()) return false;
    const Bound& b = it->second;
    b.used = m_frame;
    const u32 every = (1u << b.count) - 1u;
    if (b.count == 0 || (b.have & every) != every) return false;
    // Only for the light as its faces were drawn (moved, turned or changed: drawn again first).
    if (!(b.position == l.position) || b.kind != l.kind) return false;
    const float range = light_reach(l);
    const Vec3 direction = l.kind == LightKind::spot ? unit_or(l.direction, {0.0f, -1.0f, 0.0f}) : Vec3{};
    const float outer = l.kind == LightKind::spot ? l.outer_angle : 0.0f;
    if (!(b.direction == direction) || b.outer != outer || b.range != range || b.near != box_near(l, range) ||
        b.count != (l.kind == LightKind::spot ? 1u : 6u)) {
        return false;
    }
    if (!b.fresh) {
        // The faces' boxes, and round the lamp out to its shadow's near distance (nearer than
        // that a face sees nothing: lit); what changed since; within its reach.
        Vec3 a{-b.near, -b.near, -b.near};
        Vec3 c{b.near, b.near, b.near};
        for (u32 k = 0; k < b.count; ++k) {
            a = {std::min(a.x, b.lo[k].x), std::min(a.y, b.lo[k].y), std::min(a.z, b.lo[k].z)};
            c = {std::max(c.x, b.hi[k].x), std::max(c.y, b.hi[k].y), std::max(c.z, b.hi[k].z)};
        }
        DVec3 wlo = b.position + DVec3{a.x, a.y, a.z};
        DVec3 whi = b.position + DVec3{c.x, c.y, c.z};
        for (const Grown& g : b.grown) {
            wlo = dmin(wlo, g.lo);
            whi = dmax(whi, g.hi);
        }
        const double r = b.range;
        b.world_lo = dmax(wlo, b.position - DVec3{r, r, r});
        b.world_hi = dmin(whi, b.position + DVec3{r, r, r});
        b.fresh = true;
    }
    lo = b.world_lo;
    hi = b.world_hi;
    return lo.x <= hi.x && lo.y <= hi.y && lo.z <= hi.z;
}

u32 LocalShadows::faces_wanted(const LocalLight& l, u32 key) const {
    const u32 count = l.kind == LightKind::spot ? 1u : 6u;
    const u32 every = (1u << count) - 1u;
    const auto it = m_bounds.find(key);
    if (it == m_bounds.end()) return every;
    const Bound& b = it->second;
    const float range = light_reach(l);
    const Vec3 direction = l.kind == LightKind::spot ? unit_or(l.direction, {0.0f, -1.0f, 0.0f}) : Vec3{};
    const float outer = l.kind == LightKind::spot ? l.outer_angle : 0.0f;
    if (!(b.position == l.position) || b.kind != l.kind || !(b.direction == direction) || b.outer != outer ||
        b.range != range || b.near != box_near(l, range) || b.count != count) {
        return every; // (as the lamp is now: a reading resets it)
    }
    u32 want = every & ~b.have;
    for (const Grown& g : b.grown) {
        for (u32 k = 0; k < count; ++k) {
            if ((g.mask & (1u << k)) != 0u && b.drawn[k] < g.stamp) want |= 1u << k;
        }
    }
    return want;
}

void LocalShadows::measure(std::span<const ShadowCandidate> lamps, u32 budget) {
    m_measured = 0;
    budget = std::min(budget, k_lamp_measure_faces);
    const u32 scratch = m_tiles * 4; // (the quarter tiles past the shadow tiles)
    for (const ShadowCandidate& c : lamps) {
        if (m_measured >= budget) break;
        if (c.source == nullptr) continue;
        const LocalLight& l = *c.source;
        const u32 key = box_key(l);
        if (key == 0 || key == k_free || shadow_id_merged(key)) continue;
        // (Shadowed this plan: its own faces are read. A rect lamp's faces as a point's: plan's way.)
        const auto entry = m_entries.find(key);
        if (entry != m_entries.end() && entry->second.used == m_frame) continue;
        const auto at = m_measured_at.find(key);
        if (at != m_measured_at.end() && at->second.at + at->second.wait > m_frame) continue;
        if (!std::isfinite(l.position.x + l.position.y + l.position.z)) continue;
        const u32 want = faces_wanted(l, key);
        if (want == 0u) continue;
        if (static_cast<u32>(std::popcount(want)) > budget - m_measured) continue; // (a smaller one may fit)
        const u32 count = l.kind == LightKind::spot ? 1u : 6u;
        const float range = light_reach(l);
        const Vec3 direction = l.kind == LightKind::spot ? unit_or(l.direction, {0.0f, -1.0f, 0.0f}) : Vec3{};
        const float outer = l.kind == LightKind::spot ? l.outer_angle : 0.0f;
        const u32 first = scratch + m_measured;
        for (u32 face = 0; face < count; ++face) {
            if ((want & (1u << face)) == 0u) continue;
            Face f;
            f.tile = scratch + m_measured;
            f.size = k_local_shadow_small;
            f.position = l.position;
            face_axes(l.kind, direction, face, f.forward, f.right);
            f.tan_half = tan_half(l.kind, outer, k_local_shadow_small);
            f.near = box_near(l, range);
            f.housing = std::isfinite(l.shadow_housing) ? std::max(l.shadow_housing, 0.0f) : 0.0f;
            f.range = range;
            f.first_tile = first; // (its faces share one culling)
            f.id = key;
            f.face = face;
            f.count = count;
            f.kind = l.kind;
            f.direction = direction;
            f.outer = outer;
            m_draws.push_back(f);
            ++m_measured;
        }
        Measuring& m = m_measured_at[key];
        m.wait = m.at != 0 && !(m.position == l.position) ? std::min(std::max(m.wait, k_measure_wait) * 2, k_measure_most_wait)
                                                          : k_measure_wait;
        m.at = m_frame;
        m.position = l.position;
    }
}

void LocalShadows::plan(std::span<const ShadowCandidate> candidates, const DVec3& camera,
                        std::span<const std::pair<DVec3, DVec3>> changed, bool all, u32 budget,
                        std::span<const u32> hidden) {
    ++m_frame;
    m_hidden.assign(hidden.begin(), hidden.end());
    std::sort(m_hidden.begin(), m_hidden.end());
    for (const u32 id : m_hidden) {
        const auto it = m_entries.find(id);
        if (it != m_entries.end()) it->second.used = m_frame; // (kept: not forgotten while hidden)
    }
    m_draws.clear();
    m_shadowed.clear();
    m_waiting = 0;
    m_small = 0;
    m_no_room = 0;
    m_failed = ~0u;
    // Entries long unused give their tiles back.
    for (auto it = m_entries.begin(); it != m_entries.end();) {
        if (it->second.used + k_forget_frames < m_frame) {
            const Entry& e = it->second;
            give_back(e.first, e.count * quarters(e.size));
            if (e.was_size != 0) give_back(e.was_first, e.count * quarters(e.was_size));
            it = m_entries.erase(it);
        } else {
            ++it;
        }
    }
    // Casters near a light came, went or moved: drawn again (the old depths
    // stand in meanwhile), whether it is wanted this frame or not.
    for (auto& [id, e] : m_entries) {
        const u32 every = (1u << e.count) - 1u;
        if (all) {
            e.dirty = every;
            continue;
        }
        // Only the faces that see it (a caster beside a lantern changes the
        // face looking at it, not the other five).
        for (u32 i = 0; i < changed.size() && e.dirty != every; ++i) {
            // (Grown by what swaying things may move: their boxes are at rest,
            // the faces get them as they sway.)
            const DVec3 grow{k_sway_margin, k_sway_margin, k_sway_margin};
            const DVec3 lo = changed[i].first - grow;
            const DVec3 hi = changed[i].second + grow;
            if (!sphere_touches_box(e.position, e.range, lo, hi)) continue;
            const bool finite = std::isfinite(lo.x) && std::isfinite(lo.y) && std::isfinite(lo.z) &&
                                std::isfinite(hi.x) && std::isfinite(hi.y) && std::isfinite(hi.z);
            for (u32 face = 0; face < e.count; ++face) {
                if ((e.dirty & (1u << face)) != 0u) continue;
                if (!finite || face_sees_box(e.kind, e.direction, e.outer, face, e.position, lo, hi, e.size)) {
                    e.dirty |= 1u << face;
                }
            }
        }
    }
    struct Taken {
        u32 light;
        u32 id;
        LocalLight params;
        u32 count;
        u32 size;
        float range;
        float near_at;
        bool shadowed;
    };
    // This frame's lights, nearest first, and the size of tiles each is to have.
    std::vector<Taken> taken;
    u32 asked = 0; // quarter tiles
    for (const ShadowCandidate& c : candidates) {
        if (taken.size() >= k_max_shadowed_lights) break;
        if (c.source == nullptr || c.source->shadow_id == 0 || c.source->shadow_id == k_free) continue;
        const LocalLight& l = *c.source;
        const u32 id = l.shadow_id;
        const auto twice = std::find_if(taken.begin(), taken.end(), [id](const Taken& t) { return t.id == id; });
        if (twice != taken.end()) continue; // one shadow per id (the nearest light with it)
        Taken t{c.light, id, l, l.kind == LightKind::spot ? 1u : 6u, k_local_shadow_size, 0.0f, 0.0f, false};
        t.range = light_reach(l);
        t.near_at = clamped_near(l, t.range);
        // Small tiles where a texel of one, on what the light shows half its range away, is no
        // more than `small_texels` pixels of the view. One that has tiles keeps their size
        // until a quarter past that line either way.
        const float outer = l.kind == LightKind::spot ? l.outer_angle : 0.0f;
        const double per_pixel = double(pixel_angle) * double(small_texels) * double(k_local_shadow_small);
        if (per_pixel > 0.0 && std::isfinite(per_pixel)) {
            const double line = double(tan_half(l.kind, outer, k_local_shadow_small)) / per_pixel;
            const DVec3 off = l.position - camera;
            const double away = std::sqrt(off.x * off.x + off.y * off.y + off.z * off.z) / double(t.range);
            if (away > line) t.size = k_local_shadow_small;
            const auto it = m_entries.find(id);
            if (it != m_entries.end() && it->second.count == t.count && it->second.size != t.size) {
                const bool keep = it->second.size == k_local_shadow_small ? away > line * 0.75 : !(away > line * 1.25);
                if (keep) t.size = it->second.size;
            }
        }
        asked += t.count * quarters(t.size);
        taken.push_back(t);
    }
    // More than the atlas holds: the furthest of them take small tiles, so the nearest keep
    // their large ones and more of them have a shadow at all. The nearest, up to a quarter of
    // the atlas, keep large tiles whatever comes: what then does not fit goes without, the
    // furthest first (a coarse shadow beside the camera shows more than none far down the
    // street).
    usize kept = 0;
    for (u32 held = 0; kept < taken.size(); ++kept) {
        held += taken[kept].count * quarters(taken[kept].size);
        if (held > m_owner.size() / 4) break;
    }
    for (usize i = taken.size(); i-- > kept && asked > m_owner.size();) {
        if (taken[i].size == k_local_shadow_small) continue;
        asked -= taken[i].count * (quarters(taken[i].size) - 1u);
        taken[i].size = k_local_shadow_small;
    }
    m_rank.clear();
    for (u32 i = 0; i < taken.size(); ++i) m_rank.push_back({taken[i].id, i});
    std::sort(m_rank.begin(), m_rank.end());
    for (u32 order = 0; order < taken.size(); ++order) {
        Taken& t = taken[order];
        const LocalLight& l = t.params;
        const u32 id = t.id;
        const u32 count = t.count;
        const float range = t.range;
        const Vec3 direction = l.kind == LightKind::spot ? unit_or(l.direction, {0.0f, -1.0f, 0.0f}) : Vec3{};
        const float outer = l.kind == LightKind::spot ? l.outer_angle : 0.0f;
        const float near = t.near_at;
        auto it = m_entries.find(id);
        if (it != m_entries.end() && it->second.count != count) {
            release(id);
            it = m_entries.end();
        }
        const u32 every = (1u << count) - 1u;
        if (it != m_entries.end() && it->second.size != t.size && m_frame >= it->second.retry) {
            // A change of size: room for the new tiles is found while it holds the old, which
            // stand in until the new are drawn (no room: it keeps what it has for a while).
            Entry& e = it->second;
            if (e.was_size != 0) { // (a change not finished: what it has drawn of it is what it has)
                give_back(e.was_first, count * quarters(e.was_size));
                e.was_size = 0;
            }
            u32 first = 0;
            if (find_room(count * quarters(t.size), t.size == k_local_shadow_small, id, order, first)) {
                if (e.drawn != 0) {
                    e.was_first = e.first;
                    e.was_size = e.size;
                    e.was_drawn = e.drawn;
                    e.was_position = e.drawn_position;
                    e.was_direction = e.drawn_direction;
                    e.was_right = e.drawn_right;
                } else {
                    give_back(e.first, count * quarters(e.size));
                }
                e.first = first;
                e.size = t.size;
                e.drawn = 0;
                e.dirty = every;
                for (u32 k = 0; k < count * quarters(e.size); ++k) m_owner[first + k] = id;
            } else {
                e.retry = m_frame + k_retry_frames;
            }
        }
        if (it == m_entries.end()) {
            u32 first = 0;
            u32 size = t.size;
            bool ok = find_room(count * quarters(size), size == k_local_shadow_small, id, order, first);
            if (!ok && size != k_local_shadow_small) { // (no room for large ones: small ones)
                size = k_local_shadow_small;
                ok = find_room(count * quarters(size), true, id, order, first);
            }
            if (!ok) { // no room: unshadowed
                ++m_no_room;
                continue;
            }
            Entry e;
            e.first = first;
            e.count = count;
            e.size = size;
            e.dirty = every;
            if (size != t.size) e.retry = m_frame + k_retry_frames;
            for (u32 k = 0; k < count * quarters(size); ++k) m_owner[first + k] = id;
            it = m_entries.emplace(id, e).first;
        }
        t.shadowed = true;
        Entry& e = it->second;
        e.used = m_frame;
        const float housing = std::isfinite(l.shadow_housing) ? std::max(l.shadow_housing, 0.0f) : 0.0f;
        if (e.housing != housing) {
            e.housing = housing;
            e.dirty = every; // (drawn again; what was drawn standing in meanwhile)
        }
        // Changed: drawn again, unshadowed until then (old depths would put
        // shadows in the wrong places). Its range alone, or moved: drawn again, what was drawn
        // (to the old range; from near enough) standing in meanwhile.
        if (e.kind != l.kind || e.outer != outer || e.near != near) {
            e.kind = l.kind;
            e.outer = outer;
            e.near = near;
            e.drawn = 0;
            e.dirty = every;
            if (e.was_size != 0) {
                give_back(e.was_first, count * quarters(e.was_size));
                e.was_size = 0;
            }
        }
        if (e.range != range) {
            e.range = range;
            e.dirty = every;
        }
        if (!(e.position == l.position) || !(e.direction == direction)) {
            e.position = l.position;
            e.direction = direction;
            e.dirty = every;
            // Its old shadow stands in while it fits: looked up from where it was drawn, so a
            // lantern swinging in the wind casts a steady one, a frame or two late. Not from so
            // far that the light and its shadow would come from two places; a spot's one tile
            // covers little more than its cone, so less far.
            const double tolerance =
                l.kind == LightKind::spot ? std::max(0.01, 0.01 * double(range)) : std::max(0.1, 0.05 * double(range));
            const auto too_far = [&](const DVec3& from, const Vec3& axis) {
                const DVec3 d = from - l.position;
                return d.x * d.x + d.y * d.y + d.z * d.z > tolerance * tolerance ||
                       (l.kind == LightKind::spot && dot(axis, direction) < 0.9999f);
            };
            if (too_far(e.drawn_position, e.drawn_direction)) e.drawn = 0;
            if (too_far(e.was_position, e.was_direction)) e.was_drawn = 0;
        }
    }
    // Faces to draw: those with nothing to shade with first, then those
    // whose light has moved well away from where they were drawn (a torch
    // carried past swinging lanterns), then others whose old depths stand
    // in, each drawn longest ago first (never drawn
    // before all, nearest lights first), so lights changing every frame
    // share the budget and every face of theirs comes round. (While faces
    // with nothing drawn fill the budget, stale ones wait.)
    struct Want {
        u32 order; // in `taken`
        u32 face;
        u32 stale;  // 0: nothing drawn there, 1: old depths stand in, the light well away from there, 2: stand in
        u64 frame;  // when last drawn
        u64 age;    // frames since, a large tile's counted twice
    };
    // (A light's faces dirtied together tie, so they go together, one
    // culling for them; one cut short by the budget finishes first next
    // time, its rest then the oldest.)
    std::vector<Want> wants;
    for (u32 i = 0; i < taken.size(); ++i) {
        if (!taken[i].shadowed) continue;
        const Entry& e = m_entries.at(taken[i].id);
        const u32 stands = e.drawn | (e.was_size != 0 ? e.was_drawn : 0u);
        // (Stale faces of near lights, on large tiles, come round twice as often as far ones'
        // when there are more than the budget: a walker's shadow under the lamp beside the
        // camera moves more smoothly than one down the street needs to.)
        const DVec3 off = e.drawn_position - e.position;
        const double well = std::max(0.01, 0.01 * double(e.range));
        const u32 old = e.drawn != 0 && off.x * off.x + off.y * off.y + off.z * off.z > well * well ? 1u : 2u;
        const u64 weight = e.size == k_local_shadow_small ? 1u : 2u;
        for (u32 face = 0; face < e.count; ++face) {
            if ((e.dirty & (1u << face)) == 0u) continue;
            wants.push_back({i, face, ((stands >> face) & 1u) != 0u ? old : 0u, e.face_frame[face], (m_frame - e.face_frame[face]) * weight});
        }
    }
    std::stable_sort(wants.begin(), wants.end(), [](const Want& a, const Want& b) {
        if (a.stale != b.stale) return a.stale < b.stale;
        if (a.stale == 0u && a.frame != b.frame) return a.frame < b.frame; // (0: never drawn, first)
        if (a.stale != 0u && a.age != b.age) return a.age > b.age;
        return a.order < b.order;
    });
    // (A light moved since its faces were drawn has them all drawn at once, or waits: each is
    // looked up from the one place they were drawn from, and meets its neighbours there. One
    // a frame may take more than the budget: the first of all, or where it has waited long, so
    // that lights with nothing drawn, which go first, never leave it waiting for good.)
    std::vector<Want> picked;
    std::vector<u8> done(taken.size(), 0);
    bool over = budget == 0;
    for (const Want& w : wants) {
        if (picked.size() >= budget && over) break;
        if (done[w.order] != 0) continue;
        const Entry& e = m_entries.at(taken[w.order].id);
        const bool moved = e.drawn != 0 && (!(e.drawn_position == e.position) || !(e.drawn_direction == e.direction));
        if (!moved) {
            if (picked.size() < budget) picked.push_back(w);
            continue;
        }
        done[w.order] = 1;
        if (picked.size() + e.count > budget) {
            if (over || (!picked.empty() && m_frame - w.frame < k_longest_wait)) continue;
            over = true;
        }
        for (u32 face = 0; face < e.count; ++face) {
            picked.push_back({w.order, face, w.stale, w.frame, w.age});
        }
    }
    wants.swap(picked);
    // Drawn a light at a time (its faces share one culling), in face order.
    std::sort(wants.begin(), wants.end(),
              [](const Want& a, const Want& b) { return a.order != b.order ? a.order < b.order : a.face < b.face; });
    for (const Want& w : wants) {
        Entry& e = m_entries.at(taken[w.order].id);
        Face f;
        f.tile = e.first + w.face * quarters(e.size);
        f.size = e.size;
        f.position = e.position;
        face_axes(e.kind, e.direction, w.face, f.forward, f.right);
        f.tan_half = tan_half(e.kind, e.outer, e.size);
        f.near = e.near;
        f.housing = e.housing;
        f.range = e.range;
        f.first_tile = e.first;
        f.id = taken[w.order].id;
        f.face = w.face;
        f.count = e.count;
        f.kind = e.kind;
        f.direction = e.direction;
        f.outer = e.outer;
        m_draws.push_back(f);
        if (!(e.drawn_position == e.position) || !(e.drawn_direction == e.direction)) {
            e.drawn = 0; // (those drawn from where it was)
            e.drawn_position = e.position;
            e.drawn_direction = e.direction;
        }
        if (w.face == 0) e.drawn_right = f.right;
        e.face_frame[w.face] = m_frame;
        e.dirty &= ~(1u << w.face);
        e.drawn |= 1u << w.face;
    }
    for (const Taken& t : taken) {
        if (!t.shadowed) continue;
        Entry& e = m_entries.at(t.id);
        m_waiting += static_cast<u32>(std::popcount(e.dirty));
        // A change of size is done once every face the old tiles held is drawn on the new.
        if (e.was_size != 0 && (e.was_drawn & ~e.drawn) == 0u) {
            give_back(e.was_first, e.count * quarters(e.was_size));
            e.was_size = 0;
        }
        const bool was = e.was_size != 0;
        const u32 drawn = was ? e.was_drawn : e.drawn;
        const u32 size = was ? e.was_size : e.size;
        if (drawn == 0) continue; // nothing to shade with yet
        m_small += size == k_local_shadow_small ? 1u : 0u;
        Shadowed s;
        s.light = t.light;
        s.record.near = e.near;
        s.record.tile = (was ? e.was_first : e.first) & 0xffffu;
        s.record.drawn = drawn & 0x3fu;
        s.record.tan_half = tan_half(e.kind, e.outer, size);
        s.record.size = size & 0x3ffu;
        // (As its faces were drawn.)
        const Vec3& right = was ? e.was_right : e.drawn_right;
        const Vec3& forward = was ? e.was_direction : e.drawn_direction;
        const DVec3 offset = (was ? e.was_position : e.drawn_position) - e.position;
        s.record.right[0] = right.x;
        s.record.right[1] = right.y;
        s.record.right[2] = right.z;
        s.record.offset[0] = static_cast<float>(offset.x);
        s.record.offset[1] = static_cast<float>(offset.y);
        s.record.offset[2] = static_cast<float>(offset.z);
        s.record.forward[0] = forward.x;
        s.record.forward[1] = forward.y;
        s.record.forward[2] = forward.z;
        m_shadowed.push_back(s);
    }
}

} // namespace giant::render
