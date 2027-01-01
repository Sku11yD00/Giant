#include "solids.h"

#include <algorithm>
#include <bit>
#include <cmath>

namespace giant::nav {

namespace {

constexpr float k_side = static_cast<float>(world::k_cell_size);
constexpr float k_step_slack = 0.05f; // a stair's second tread within the agent's radius is still a step
constexpr float k_error = 0.03f;      // metres a solid's triangles may be off

// A triangle's part between two heights, seen from above.
struct Slice {
    float x[6], z[6];
    int n = 0;
};

Slice slice(const Vec3& a, const Vec3& b, const Vec3& c, float lo, float hi) {
    Vec3 in[8] = {a, b, c}, out[8];
    int n = 3;
    for (int side = 0; side < 2 && n > 0; ++side) {
        const auto inside = [&](const Vec3& p) { return side == 0 ? p.y - lo : hi - p.y; };
        int m = 0;
        for (int k = 0; k < n; ++k) {
            const Vec3 &p = in[k], &q = in[(k + 1) % n];
            const float dp = inside(p), dq = inside(q);
            if (dp >= 0.0f) out[m++] = p;
            if ((dp >= 0.0f) != (dq >= 0.0f)) out[m++] = p + (q - p) * (dp / (dp - dq));
        }
        n = m;
        std::copy(out, out + n, in);
    }
    Slice s;
    s.n = std::min(n, 6);
    for (int k = 0; k < s.n; ++k) {
        s.x[k] = in[k].x;
        s.z[k] = in[k].z;
    }
    return s;
}

// How far (x, z) is from it along the ground, squared.
float distance2(const Slice& s, float x, float z) {
    float best = std::numeric_limits<float>::infinity();
    bool left = false, right = false;
    for (int k = 0; k < s.n; ++k) {
        const int l = k + 1 == s.n ? 0 : k + 1;
        const float ex = s.x[l] - s.x[k], ez = s.z[l] - s.z[k], px = x - s.x[k], pz = z - s.z[k];
        const float side = ex * pz - ez * px;
        left = left || side > 0.0f;
        right = right || side < 0.0f;
        const float along = ex * ex + ez * ez;
        const float t = along > 0.0f ? std::clamp((px * ex + pz * ez) / along, 0.0f, 1.0f) : 0.0f;
        const float dx = px - ex * t, dz = pz - ez * t;
        best = std::min(best, dx * dx + dz * dz);
    }
    return s.n >= 3 && left != right ? 0.0f : best;
}

float middle(u32 i) { return (static_cast<float>(i) + 0.5f) * static_cast<float>(k_nav_spacing); }

// The first and last samples whose middles are within lo to hi (none: first > last).
bool samples(float lo, float hi, u32& first, u32& last) {
    constexpr float h = static_cast<float>(k_nav_spacing);
    const float a = std::ceil(lo / h - 0.5f), b = std::floor(hi / h - 0.5f);
    if (!(b >= 0.0f) || !(a <= static_cast<float>(k_nav_side - 1)) || !(a <= b)) return false;
    first = static_cast<u32>(std::max(a, 0.0f));
    last = static_cast<u32>(std::min(b, static_cast<float>(k_nav_side - 1)));
    return true;
}

} // namespace

void TileSolids::add(const Obstacle& o, float bottom, float top) {
    const Vec3 s = o.scale;
    if (o.solid == nullptr || !std::isfinite(s.x) || !std::isfinite(s.y) || !std::isfinite(s.z) || s.x == 0.0f || s.y == 0.0f || s.z == 0.0f) return;
    if (!std::isfinite(o.origin.x) || !std::isfinite(o.origin.y) || !std::isfinite(o.origin.z)) return;
    const Quat turn = normalize(o.rotation), back = conjugate(turn);
    const float reach = m_settings.agent_radius + static_cast<float>(k_nav_spacing);
    const DVec3 corner{m_cell.x * world::k_cell_size, 0.0, m_cell.z * world::k_cell_size};
    // The tile's box in the solid's own space (the box round it there).
    constexpr float k_most = std::numeric_limits<float>::max();
    Vec3 lo{k_most, k_most, k_most}, hi{-k_most, -k_most, -k_most};
    for (int k = 0; k < 8; ++k) {
        const DVec3 p = corner + DVec3{(k & 1) != 0 ? k_side + reach : -reach, (k & 2) != 0 ? top : bottom, (k & 4) != 0 ? k_side + reach : -reach} - o.origin;
        const Vec3 l = rotate(back, Vec3{static_cast<float>(p.x), static_cast<float>(p.y), static_cast<float>(p.z)});
        const Vec3 q{l.x / s.x, l.y / s.y, l.z / s.z};
        lo = {std::min(lo.x, q.x), std::min(lo.y, q.y), std::min(lo.z, q.z)};
        hi = {std::max(hi.x, q.x), std::max(hi.y, q.y), std::max(hi.z, q.z)};
    }
    std::vector<Vec3> found;
    const usize one_sided = o.solid->triangles(lo, hi, k_error / std::max({std::fabs(s.x), std::fabs(s.y), std::fabs(s.z)}), found);
    const bool mirrored = (s.x < 0.0f) != ((s.y < 0.0f) != (s.z < 0.0f));
    const float walked = std::cos(degrees_to_radians(m_settings.max_slope_degrees));
    const DVec3 from = o.origin - corner;
    const auto place = [&](const Vec3& p) {
        const Vec3 r = rotate(turn, Vec3{p.x * s.x, p.y * s.y, p.z * s.z});
        return Vec3{static_cast<float>(from.x + r.x), static_cast<float>(from.y + r.y), static_cast<float>(from.z + r.z)};
    };
    const u32 solid = m_solids++;
    for (usize t = 0; t + 2 < found.size(); t += 3) {
        const Triangle tri{place(found[t]), place(found[t + 1]), place(found[t + 2]), 0.0f, 0.0f};
        const Vec3 &a = tri.a, &b = tri.b, &c = tri.c;
        const float x0 = std::min({a.x, b.x, c.x}), x1 = std::max({a.x, b.x, c.x});
        const float z0 = std::min({a.z, b.z, c.z}), z1 = std::max({a.z, b.z, c.z});
        if (!(x1 >= -reach) || !(z1 >= -reach) || !(x0 <= k_side + reach) || !(z0 <= k_side + reach)) continue; // (or not numbers)
        Triangle& kept = m_triangles.emplace_back(tri);
        kept.lo = std::min({a.y, b.y, c.y});
        kept.hi = std::max({a.y, b.y, c.y});
        // The samples right under or over it.
        const Vec3 n = cross(b - a, c - a);
        const float across = n.y; // twice its area seen from above, more or less
        const float size = length(n);
        if (!(size > 0.0f) || std::fabs(across) < 1e-4f * size) continue; // (a wall)
        const bool faces_up = (across > 0.0f) != mirrored, both = t >= one_sided;
        const bool flat = std::fabs(across) >= walked * size;
        kept.stood = flat && (faces_up || both);
        u32 i0 = 0, i1 = 0, j0 = 0, j1 = 0;
        if (!samples(x0, x1, i0, i1) || !samples(z0, z1, j0, j1)) continue;
        for (u32 j = j0; j <= j1; ++j) {
            for (u32 i = i0; i <= i1; ++i) {
                const float x = middle(i), z = middle(j);
                // (An edge shared by two is over both: seen twice, never missed.)
                const float u = ((c.x - b.x) * (z - b.z) - (c.z - b.z) * (x - b.x)) / -across;
                const float v = ((a.x - c.x) * (z - c.z) - (a.z - c.z) * (x - c.x)) / -across;
                const float w = 1.0f - u - v;
                constexpr float k_edge = -1e-5f;
                if (u < k_edge || v < k_edge || w < k_edge) continue;
                m_hits.push_back({j * k_nav_side + i, a.y * u + b.y * v + c.y * w, solid, faces_up || both, faces_up, both, flat});
            }
        }
    }
}

void TileSolids::sort() {
    if (m_triangles.empty()) return;
    std::sort(m_hits.begin(), m_hits.end(), [](const Hit& a, const Hit& b) {
        if (a.k != b.k) return a.k < b.k;
        if (a.y != b.y) return a.y < b.y;
        if (a.solid != b.solid) return a.solid < b.solid;
        return a.faces_up != b.faces_up ? b.faces_up : (a.flat != b.flat && b.flat);
    });
    m_first.assign(usize{k_nav_side} * k_nav_side + 1, 0);
    for (const Hit& h : m_hits) ++m_first[h.k + 1];
    for (usize k = 1; k < m_first.size(); ++k) m_first[k] += m_first[k - 1];
}

void TileSolids::tops(std::vector<Spot>& spots) const {
    // (By the sample each is in: a triangle looks at those of the samples it is over. Up to a sample past the tile's edge:
    // by the last sample in it.)
    constexpr u32 n = k_nav_side;
    const auto cell = [](float m) { return static_cast<u32>(std::clamp(m / static_cast<float>(k_nav_spacing), 0.0f, static_cast<float>(n - 1))); };
    std::vector<std::pair<u32, u32>> by; // (sample, spot)
    for (u32 k = 0; k < static_cast<u32>(spots.size()); ++k) by.push_back({cell(spots[k].z) * n + cell(spots[k].x), k});
    std::sort(by.begin(), by.end());
    if (by.empty()) return;
    for (const Triangle& t : m_triangles) {
        if (!t.stood) continue;
        const Vec3 &a = t.a, &b = t.b, &c = t.c;
        const float x0 = std::min({a.x, b.x, c.x}), x1 = std::max({a.x, b.x, c.x}), z0 = std::min({a.z, b.z, c.z}), z1 = std::max({a.z, b.z, c.z});
        constexpr float past = static_cast<float>(k_nav_spacing);
        if (x1 < -past || z1 < -past || x0 > k_side + past || z0 > k_side + past) continue;
        const float area = (b.z - a.z) * (c.x - a.x) - (b.x - a.x) * (c.z - a.z);
        for (u32 j = cell(z0); j <= cell(z1); ++j) {
            auto at = std::lower_bound(by.begin(), by.end(), std::pair<u32, u32>{j * n + cell(x0), 0u});
            for (; at != by.end() && at->first <= j * n + cell(x1); ++at) {
                Spot& s = spots[at->second];
                const float u = ((c.x - b.x) * (s.z - b.z) - (c.z - b.z) * (s.x - b.x)) / -area;
                const float v = ((a.x - c.x) * (s.z - c.z) - (a.z - c.z) * (s.x - c.x)) / -area;
                const float w = 1.0f - u - v;
                if (u < -1e-5f || v < -1e-5f || w < -1e-5f) continue;
                s.tops.push_back(a.y * u + b.y * v + c.y * w);
            }
        }
    }
}

void TileSolids::find_crossed(std::vector<Crossing>& ways) const {
    constexpr int k_parts = Crossing::k_parts;
    const float step = m_settings.step_height, high = m_settings.clearance;
    constexpr float h = static_cast<float>(k_nav_spacing), part = h / k_parts, close = 0.6f * part;
    if (ways.empty()) return;
    for (const Triangle& t : m_triangles) {
        u32 i0 = 0, i1 = 0, j0 = 0, j1 = 0;
        if (!samples(std::min({t.a.x, t.b.x, t.c.x}) - h, std::max({t.a.x, t.b.x, t.c.x}) + h, i0, i1) ||
            !samples(std::min({t.a.z, t.b.z, t.c.z}) - h, std::max({t.a.z, t.b.z, t.c.z}) + h, j0, j1)) {
            continue;
        }
        for (u32 j = j0; j <= j1; ++j) {
            auto at = std::lower_bound(ways.begin(), ways.end(), j * k_nav_side + i0, [](const Crossing& w, u32 k) { return w.k < k; });
            for (; at != ways.end() && at->k <= j * k_nav_side + i1; ++at) {
                const float lo = std::min(at->from, at->to) + step, hi = std::max(at->from, at->to) + high;
                if (at->crossed || !(t.hi > lo) || !(t.lo < hi)) continue;
                const Slice s = slice(t.a, t.b, t.c, lo, hi);
                if (s.n == 0) continue;
                const float x = middle(at->k % k_nav_side), z = middle(at->k / k_nav_side), on = at->way % 2 == 0 ? part : -part;
                for (int p = 0; p <= k_parts && !at->crossed; ++p) {
                    const float off = on * static_cast<float>(p);
                    const float px = at->way < 2 ? x + off : x, pz = at->way < 2 ? z : z + off, y = at->at(p);
                    if (!(t.hi > y + step) || !(distance2(s, px, pz) < close * close)) continue;
                    const Slice here = slice(t.a, t.b, t.c, y + step, y + high);
                    at->crossed = here.n != 0 && distance2(here, px, pz) < close * close;
                }
            }
        }
    }
}

TileSolids::Within TileSolids::within(u32 k, float y) const {
    const std::span<const Hit> hits = over(k);
    Within out = Within::no;
    const float at = y + m_settings.step_height;
    for (usize h = 0; h < hits.size(); ++h) {
        if (!(hits[h].y > at)) continue;
        const u32 solid = hits[h].solid;
        bool counted = false;
        for (usize l = 0; l < h && !counted; ++l) counted = hits[l].solid == solid && hits[l].y > at;
        if (counted) continue;
        // Of its faces over one, those that look up less those that look down (a ceiling and the roof on it are
        // none; the pieces of a rock put together, one in the other, still one); and the other way round of those
        // beneath. (An edge's two triangles are one face.)
        int over_one = 0, beneath = 0;
        const Hit* last[2] = {nullptr, nullptr};
        for (const Hit& f : hits) {
            if (f.solid != solid) continue;
            const Hit*& before = last[f.faces_up ? 1 : 0];
            const bool same = before != nullptr && f.y - before->y < 1e-4f;
            before = &f;
            if (same) continue;
            const int way = f.faces_up ? 1 : -1;
            if (f.y > at) over_one += way;
            else if (f.faces_up || !f.both || !(std::fabs(f.y - y) < 0.02f)) beneath -= way; // (a floor of one sheet, solid from both sides)
        }
        if (over_one <= 0) continue;
        if (beneath > 0) return Within::sure;
        if (beneath == 0) out = Within::perhaps;
    }
    return out;
}

bool among(const std::vector<std::pair<u32, float>>& at, u32 k, float y) {
    const auto it = std::lower_bound(at.begin(), at.end(), std::pair{k, y - 0.02f});
    return it != at.end() && it->first == k && it->second < y + 0.02f;
}

bool TileSolids::climbs(u32 k, const std::vector<float>& height, float step) {
    constexpr u32 n = k_nav_side;
    const u32 i = k % n, j = k / n;
    const auto up = [&](u32 q) { return height[q] > height[k] + 0.1f && height[q] <= height[k] + 2.0f * step; };
    return (i > 0 && up(k - 1)) || (i + 1 < n && up(k + 1)) || (j > 0 && up(k - n)) || (j + 1 < n && up(k + n));
}

template <typename Fn>
void TileSolids::each_near(const std::vector<u8>& ask, const std::vector<float>& height, float reach, Fn&& fn) const {
    const float step = m_settings.step_height, high = m_settings.clearance, r = m_settings.agent_radius;
    std::vector<u8> flight; // (the samples of `ask` on one)
    if (!m_flights.empty()) {
        flight.assign(ask.size(), 0);
        for (const auto& [k, y] : m_flights) flight[k] |= ask[k] != 0 && std::fabs(height[k] - y) < 0.02f ? u8{1} : u8{0};
    }
    for (const Triangle& t : m_triangles) {
        u32 i0 = 0, i1 = 0, j0 = 0, j1 = 0;
        if (!samples(std::min({t.a.x, t.b.x, t.c.x}) - reach, std::max({t.a.x, t.b.x, t.c.x}) + reach, i0, i1) ||
            !samples(std::min({t.a.z, t.b.z, t.c.z}) - reach, std::max({t.a.z, t.b.z, t.c.z}) + reach, j0, j1)) {
            continue;
        }
        const Slice whole = slice(t.a, t.b, t.c, t.lo, t.hi);
        const float limit = (reach + 0.01f) * (reach + 0.01f);
        Slice s;
        float sliced = std::numeric_limits<float>::quiet_NaN(); // the height `s` is for
        bool as_stairs = false;                                 // and how
        for (u32 j = j0; j <= j1; ++j) {
            for (u32 i = i0; i <= i1; ++i) {
                const u32 k = j * k_nav_side + i;
                if (ask[k] == 0) continue;
                const float g = height[k];
                if (!(t.hi > g + step) || !(t.lo < g + high) || !(distance2(whole, middle(i), middle(j)) < limit)) continue;
                if (!flight.empty() && flight[k] != 0) {
                    // (A quarter of the radius at a time: what is higher there than the flight goes up on the way.)
                    constexpr int k_rings = 4;
                    for (int ring = 1; ring <= k_rings; ++ring) {
                        const float near = r * static_cast<float>(ring) / k_rings, from = g + step + k_flight_rise * near;
                        if (!(t.hi > from)) break;
                        const Slice part = slice(t.a, t.b, t.c, from, g + high);
                        if (part.n != 0) fn(k, part, middle(i), middle(j), near);
                    }
                    continue;
                }
                // (Two treads up within the agent's radius is a flight of stairs still; a kerb that high is not stepped up.)
                const bool stairs = climbs(k, height, step);
                if (stairs && !(t.hi > g + step + k_step_slack)) continue;
                if (sliced != g || as_stairs != stairs) {
                    s = slice(t.a, t.b, t.c, g + step + (stairs ? k_step_slack : 0.0f), g + high);
                    sliced = g;
                    as_stairs = stairs;
                }
                if (s.n != 0) fn(k, s, middle(i), middle(j), r);
            }
        }
    }
}

void TileSolids::block(const std::vector<u8>& ask, const std::vector<float>& height, std::vector<u8>& out) const {
    const float r = m_settings.agent_radius;
    each_near(ask, height, r, [&](u32 k, const Slice& s, float x, float z, float near) {
        if (out[k] == 0 && distance2(s, x, z) < std::max(near * near, 1e-8f)) out[k] = 1;
    });
}

void TileSolids::block_spots(const std::vector<u8>& ask, const std::vector<float>& height, std::vector<u32>& out) const {
    const float r = m_settings.agent_radius, across = static_cast<float>(1.42 * k_spot_spacing * (k_spots / 2)); // the farthest spot
    each_near(ask, height, r + across, [&](u32 k, const Slice& s, float x, float z, float near) {
        if (out[k] == k_all_spots || distance2(s, x, z) >= (r + across) * (r + across)) return;
        for (int q = 0; q < k_spots * k_spots; ++q) {
            const u32 bit = 1u << q;
            if ((out[k] & bit) == 0 && distance2(s, x + static_cast<float>(spot_x(q)), z + static_cast<float>(spot_z(q))) < near * near) out[k] |= bit;
        }
    });
}

void find_joins(const std::vector<u8>& open, const std::vector<float>& height, const std::vector<u32>& spots, float step, std::vector<u8>& joins, const OtherFloor& other, const Climbed& climbed) {
    constexpr i64 n = k_nav_side;
    joins.assign(open.size(), 0);
    std::vector<u32> left;
    for (u32 k = 0; k < static_cast<u32>(open.size()); ++k) {
        if (open[k] != 0 || spots[k] == 0) continue;
        joins[k] = 1;
        left.push_back(k);
    }
    // All of them there at first, the narrowest taken away first: each that leaves what is round it as joined as
    // before (a wall's whole side goes so, from its ends in; the last line through a doorway stays).
    std::stable_sort(left.begin(), left.end(), [&](u32 a, u32 b) { return std::popcount(spots[a]) < std::popcount(spots[b]); });
    // (Round a sample, in turn: every other one a neighbour along x or z, from +x.)
    static constexpr int k_x[8] = {1, 1, 0, -1, -1, -1, 0, 1}, k_z[8] = {0, 1, 1, 1, 0, -1, -1, -1};
    const auto needed = [&](u32 k) {
        const i64 i = k % n, j = k / n;
        bool there[8];
        float at[8];
        u32 shut[8]; // (open ground: none)
        u32 of[8];
        bool past[8];
        for (int d = 0; d < 8; ++d) {
            const i64 x = i + k_x[d], z = j + k_z[d];
            // (Past the tile's edge the next tile's ground, unknown: as if open, as high as here.)
            const bool out = x < 0 || z < 0 || x >= n || z >= n;
            const usize q = out ? 0 : static_cast<usize>(z * n + x);
            past[d] = out;
            of[d] = static_cast<u32>(q);
            there[d] = out || open[q] != 0 || joins[q] != 0;
            at[d] = out ? height[k] : height[q];
            shut[d] = !out && joins[q] != 0 ? shut_ways(spots[q]) : 0;
            // (A storey up or down there, or nothing: what another floor has beside it. Cornerwise two steps off.)
            const float off = d % 2 == 0 && !climbed ? step : k_flight_steps * step;
            if (!out && other && !(there[d] && std::fabs(at[d] - height[k]) <= off)) {
                const float y = other(static_cast<u32>(q), height[k], off);
                if (!std::isfinite(y)) continue;
                there[d] = true;
                at[d] = y;
                shut[d] = 0;
            }
        }
        const u32 here = shut_ways(spots[k]);
        // From each round it to the next, and from it to each beside it: the way (0 to 3: +x, -x, +z, -z).
        static constexpr int k_on[8] = {2, 1, 1, 3, 3, 0, 0, 2}, k_to[8] = {0, 0, 2, 0, 1, 0, 3, 0};
        // (Two past the edge: nobody knows. A doorway along it is kept, and at most one too many where a wall goes over it.)
        const auto linked = [&](int a, int b) {
            return !(past[a] && past[b]) && there[a] && there[b] && (std::fabs(at[a] - at[b]) <= step || (climbed && !past[a] && !past[b] && climbed(of[a], of[b], at[a], at[b]))) && (shut[a] >> k_on[a] & 1u) == 0 && (shut[b] >> (k_on[a] ^ 1) & 1u) == 0;
        };
        const auto beside = [&](int d) {
            return there[d] && (std::fabs(at[d] - height[k]) <= step || (climbed && !past[d] && climbed(k, of[d], height[k], at[d]))) && (here >> k_to[d] & 1u) == 0 && (shut[d] >> (k_to[d] ^ 1) & 1u) == 0;
        };
        // The neighbours one walks to from here, as groups joined round it.
        int groups = 0;
        int first = -1;
        for (int d = 0; d < 8 && first < 0; ++d) {
            if (!linked(d, (d + 1) % 8)) first = (d + 1) % 8;
        }
        if (first < 0) return false; // (joined all the way round)
        bool counted = false;
        for (int m = 0; m < 8; ++m) {
            const int d = (first + m) % 8;
            if (m > 0 && !linked((d + 7) % 8, d)) counted = false;
            if (d % 2 == 0 && beside(d) && !counted) {
                counted = true;
                ++groups;
            }
        }
        return groups >= 2;
    };
    for (bool again = true; again;) {
        again = false;
        std::erase_if(left, [&](u32 k) {
            if (needed(k)) return false;
            joins[k] = 0;
            again = true;
            return true;
        });
    }
}

} // namespace giant::nav
