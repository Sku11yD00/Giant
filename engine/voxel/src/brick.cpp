#include "giant/voxel/brick.h"

#include <algorithm>
#include <bit>
#include <cmath>

namespace giant::voxel {

namespace {

u32 to_bits(float v, float steps) {
    return static_cast<u32>(std::lround(std::clamp(v, 0.0f, 1.0f) * steps));
}

float sign_not_zero(float v) { return v < 0.0f ? -1.0f : 1.0f; }

// The area of the triangle's part inside the box [0, edge]^3 (clipped
// against its six planes, Sutherland-Hodgman).
float area_inside(const Vec3& a, const Vec3& b, const Vec3& c, float edge) {
    std::array<Vec3, 9> poly{a, b, c};
    std::array<Vec3, 9> next{};
    u32 count = 3;
    const auto comp = [](const Vec3& v, u32 axis) { return axis == 0 ? v.x : axis == 1 ? v.y : v.z; };
    for (u32 plane = 0; plane < 6 && count > 0; ++plane) {
        const u32 axis = plane / 2;
        const bool upper = plane % 2 == 1;
        // Signed distance inside the plane: >= 0 keeps.
        const auto inside = [&](const Vec3& v) { return upper ? edge - comp(v, axis) : comp(v, axis); };
        u32 kept = 0;
        for (u32 i = 0; i < count; ++i) {
            const Vec3& p = poly[i];
            const Vec3& q = poly[(i + 1) % count];
            const float dp = inside(p);
            const float dq = inside(q);
            if (dp >= 0.0f && kept < next.size()) {
                next[kept++] = p;
            }
            if ((dp >= 0.0f) != (dq >= 0.0f) && kept < next.size()) {
                next[kept++] = p + (q - p) * (dp / (dp - dq));
            }
        }
        poly = next;
        count = kept;
    }
    Vec3 twice{};
    for (u32 i = 1; i + 1 < count; ++i) {
        twice += cross(poly[i] - poly[0], poly[i + 1] - poly[0]);
    }
    return 0.5f * length(twice);
}

} // namespace

u32 pack_voxel(const Vec3& color, const Vec3& normal) {
    // std::max returns its first argument when a comparison fails, so a
    // NaN colour comes out as 0.
    const auto root = [](float c) { return std::sqrt(std::max(0.0f, c)); };
    const u32 rgb = to_bits(root(color.x), 31.0f) << 11 | to_bits(root(color.y), 31.0f) << 6 |
                    to_bits(root(color.z), 31.0f);
    Vec3 n = normalize_or_zero(normal);
    if (!(n.x == n.x && n.y == n.y && n.z == n.z) || n == Vec3{}) {
        n = {0.0f, 1.0f, 0.0f};
    }
    const float l1 = std::fabs(n.x) + std::fabs(n.y) + std::fabs(n.z);
    float u = n.x / l1;
    float v = n.y / l1;
    if (n.z < 0.0f) {
        const float fu = (1.0f - std::fabs(v)) * sign_not_zero(u);
        const float fv = (1.0f - std::fabs(u)) * sign_not_zero(v);
        u = fu;
        v = fv;
    }
    const u32 nu = to_bits(u * 0.5f + 0.5f, 255.0f);
    const u32 nv = to_bits(v * 0.5f + 0.5f, 255.0f);
    // (0, 0) is water's: the same -Z every way round, as 255, 255. (0, v) is a cut voxel's: as (1, v).
    if (nu == 0 && nv == 0) {
        return rgb | 255u << 16 | 255u << 24;
    }
    // (127, 253 to 255) are thin voxels' (pack_thin_voxel): as (128, ...), all but the same.
    if (nu == 127 && nv >= 253) {
        return rgb | 128u << 16 | nv << 24;
    }
    return rgb | std::max(nu, 1u) << 16 | nv << 24;
}

u32 mark_turn(u32 voxel, Turn turn) {
    const u32 shift = cut_voxel(voxel) ? 5u : 0u, most = cut_voxel(voxel) ? 63u : 31u;
    const u32 was = (voxel >> shift) & most;
    const u32 up = (static_cast<u32>(turn) + 3u - was % 3u) % 3u; // steps up to the next that is so (2: one down)
    const u32 now = up == 0 ? was : up == 1 ? (was + 1u <= most ? was + 1u : was - 2u) : (was >= 1u ? was - 1u : was + 2u);
    return (voxel & ~(most << shift)) | now << shift;
}

Turn turn_of(u32 voxel) {
    if (cut_voxel(voxel)) return static_cast<Turn>(((voxel >> 5) & 63u) % 3u);
    return (voxel & k_leaf_bit) != 0u ? static_cast<Turn>((voxel & 31u) % 3u) : Turn::stays;
}

u32 pack_thin_voxel(const Vec3& color, u32 axis) {
    const u32 code = axis == 0 ? 253u : axis == 1 ? 255u : 254u;
    return (pack_voxel(color, {0.0f, 1.0f, 0.0f}) & 0xFFFFu) | 127u << 16 | code << 24;
}

u32 pack_faced_voxel(const Vec3& color, const Vec3& normal, float weight, const Vec3& spread) {
    // (Faces mostly cancelling, a wall or floor thinner than the voxel: a thin voxel, across the
    // axis its faces' normals mostly lie along; ties go to y, then x. Not where they had little
    // facing to cancel: a tree's crowns added as points face nowhere, and lighting them for two
    // faces would double a forest's lighting for nothing.)
    const float most = std::max(spread.x, std::max(spread.y, spread.z));
    if (weight > 0.0f && length(normal) < k_thin_normal * weight && most >= k_thin_facing * weight) {
        const u32 axis = spread.y >= spread.x && spread.y >= spread.z ? 1u : spread.x >= spread.z ? 0u : 2u;
        return pack_thin_voxel(color, axis);
    }
    return pack_voxel(color, normal);
}

u32 pack_water_voxel(const Vec3& color) { return pack_voxel(color, {0.0f, 1.0f, 0.0f}) & 0xFFFFu; }

u32 pack_cut_voxel(const Vec3& color, float bottom, float top, float keep) {
    // (NaN: a whole voxel's slab.)
    const float lo = bottom >= 0.0f ? std::min(bottom, 1.0f) : 0.0f;
    const float hi = top <= 1.0f ? std::max(top, 0.0f) : 1.0f;
    const u32 b = std::min(static_cast<u32>(lo * 16.0f), 15u);
    u32 t = std::min(static_cast<u32>(std::max(std::ceil(hi * 16.0f), 1.0f)), 16u) - 1u; // sixteenths less one
    t = std::max(t, b);
    if (b == 0 && t == 0) {
        t = 1; // (0, 0) is water's: an eighth for the least slab
    }
    // Kept crowns: quarters (1 to 3; 0 for all) in red's lowest bit (high) and blue's (low); red
    // and blue in the 4 bits over them (RGB 4-6-4: rounded alike whatever is kept, so woods kept
    // by different shares side by side are the same colour).
    const auto root = [](float c) { return std::sqrt(std::max(0.0f, c)); }; // (NaN: 0)
    const auto bits4 = [&](float c) { return static_cast<u32>(std::lround(std::min(root(c), 1.0f) * 15.0f)); };
    const u32 quarters = keep >= 0.125f && keep < 0.875f ? static_cast<u32>(std::lround(keep * 4.0f)) : 0u;
    const u32 rgb = (bits4(color.x) << 1 | quarters >> 1) << 11 | to_bits(root(color.y), 63.0f) << 5 |
                    (bits4(color.z) << 1 | (quarters & 1u));
    return rgb | (b << 4 | t) << 24;
}

float cut_keep(u32 voxel) {
    const u32 quarters = (voxel >> 11 & 1u) << 1 | (voxel & 1u);
    return cut_voxel(voxel) && quarters != 0u ? static_cast<float>(quarters) * 0.25f : 1.0f;
}

float cut_bottom(u32 voxel) { return cut_voxel(voxel) ? static_cast<float>(voxel >> 28) / 16.0f : 0.0f; }

float cut_top(u32 voxel) { return cut_voxel(voxel) ? static_cast<float>((voxel >> 24 & 15u) + 1u) / 16.0f : 1.0f; }

Vec3 unpack_color(u32 voxel) {
    // (A cut voxel's red and blue: 4 bits each over the kept crowns' bits, pack_cut_voxel.)
    const bool cut = cut_voxel(voxel);
    const float r = cut ? static_cast<float>(voxel >> 12 & 15u) / 15.0f : static_cast<float>(voxel >> 11 & 31u) / 31.0f;
    const float g = cut ? static_cast<float>(voxel >> 5 & 63u) / 63.0f : static_cast<float>(voxel >> 6 & 31u) / 31.0f;
    const float b = cut ? static_cast<float>(voxel >> 1 & 15u) / 15.0f : static_cast<float>(voxel & 31u) / 31.0f;
    return {r * r, g * g, b * b};
}

u32 pack_light(const Vec3& light, bool sun) {
    // Mantissa m and exponent e (1 to 15) stand for m / 512 * 2^(e - 9).
    const auto clean = [](float c) { return std::min(std::max(0.0f, c), k_max_light); }; // NaN: 0
    const float r = clean(light.x);
    const float g = clean(light.y);
    const float b = clean(light.z);
    const float peak = std::max(r, std::max(g, b));
    int e = 1;
    while (e < 15 && peak >= std::ldexp(1.0f, e - 9)) {
        ++e;
    }
    float scale = std::ldexp(512.0f, 9 - e);
    if (std::lround(peak * scale) > 511 && e < 15) {
        ++e; // rounds up into the next exponent
        scale *= 0.5f;
    }
    const auto mantissa = [scale](float c) { return static_cast<u32>(std::min<long>(std::lround(c * scale), 511)); };
    return mantissa(r) | mantissa(g) << 9 | mantissa(b) << 18 | static_cast<u32>(e) << 27 | (sun ? 1u << 31 : 0u);
}

Vec3 unpack_light(u32 light) {
    const u32 e = light >> 27 & 15u;
    if (e == 0) {
        return {};
    }
    const float scale = std::ldexp(1.0f / 512.0f, static_cast<int>(e) - 9);
    return {static_cast<float>(light & 511u) * scale, static_cast<float>(light >> 9 & 511u) * scale,
            static_cast<float>(light >> 18 & 511u) * scale};
}

Vec3 unpack_normal(u32 voxel) {
    if (water_voxel(voxel) || cut_voxel(voxel)) {
        return {0.0f, 1.0f, 0.0f};
    }
    if (thin_voxel(voxel)) {
        const u32 axis = thin_axis(voxel);
        return {axis == 0 ? 1.0f : 0.0f, axis == 1 ? 1.0f : 0.0f, axis == 2 ? 1.0f : 0.0f};
    }
    const float u = static_cast<float>(voxel >> 16 & 255u) / 255.0f * 2.0f - 1.0f;
    const float v = static_cast<float>(voxel >> 24 & 255u) / 255.0f * 2.0f - 1.0f;
    Vec3 n{u, v, 1.0f - std::fabs(u) - std::fabs(v)};
    if (n.z < 0.0f) {
        const float x = (1.0f - std::fabs(v)) * sign_not_zero(u);
        const float y = (1.0f - std::fabs(u)) * sign_not_zero(v);
        n.x = x;
        n.y = y;
    }
    const Vec3 unit = normalize_or_zero(n);
    return unit == Vec3{} ? Vec3{0.0f, 1.0f, 0.0f} : unit;
}

u32 Brick::count() const {
    u32 n = 0;
    for (const u32 word : occupancy) {
        n += static_cast<u32>(std::popcount(word));
    }
    return n;
}

bool triangle_overlaps_box(const Vec3& box_center, const Vec3& half_size, const Vec3& a, const Vec3& b,
                           const Vec3& c) {
    const Vec3 v0 = a - box_center;
    const Vec3 v1 = b - box_center;
    const Vec3 v2 = c - box_center;
    const Vec3 e0 = v1 - v0;
    const Vec3 e1 = v2 - v1;
    const Vec3 e2 = v0 - v2;
    const float h[3] = {half_size.x, half_size.y, half_size.z};
    const auto comp = [](const Vec3& v, int i) { return i == 0 ? v.x : i == 1 ? v.y : v.z; };

    // The box's three axes.
    for (int i = 0; i < 3; ++i) {
        const float p0 = comp(v0, i);
        const float p1 = comp(v1, i);
        const float p2 = comp(v2, i);
        if (std::min({p0, p1, p2}) > h[i] || std::max({p0, p1, p2}) < -h[i]) {
            return false;
        }
    }
    // The triangle's plane.
    const Vec3 n = cross(e0, e1);
    const float r_plane = h[0] * std::fabs(n.x) + h[1] * std::fabs(n.y) + h[2] * std::fabs(n.z);
    if (std::fabs(dot(n, v0)) > r_plane) {
        return false;
    }
    // The nine cross products of box axes and triangle edges.
    const Vec3 axes[3] = {{1, 0, 0}, {0, 1, 0}, {0, 0, 1}};
    const Vec3 edges[3] = {e0, e1, e2};
    for (const Vec3& u : axes) {
        for (const Vec3& e : edges) {
            const Vec3 axis = cross(u, e);
            const float p0 = dot(v0, axis);
            const float p1 = dot(v1, axis);
            const float p2 = dot(v2, axis);
            const float r = h[0] * std::fabs(axis.x) + h[1] * std::fabs(axis.y) + h[2] * std::fabs(axis.z);
            if (std::min({p0, p1, p2}) > r || std::max({p0, p1, p2}) < -r) {
                return false;
            }
        }
    }
    return true;
}

void BrickBuilder::reset(float voxel_size, u32 seed) {
    for (u32 i = 0; i < m_touched; ++i) {
        m_sums[m_list[i]] = {};
    }
    m_voxel_size = voxel_size > 0.0f ? voxel_size : 1.0f;
    m_seed = seed;
    m_touched = 0;
    m_canopy = false;
    m_airy = false;
    m_turn = Turn::leaves;
    m_leaves = false;
    m_bare = false;
    m_brick_leaves = 0.0f;
    m_brick_leaf_color = {};
    m_brick_leaf_turns = {};
}

float BrickBuilder::threshold(u32 index) const {
    // A hash of the seed and the voxel (lowbias32), to (0, 1].
    u32 h = m_seed * 0x9E3779B9u ^ index;
    h ^= h >> 16;
    h *= 0x7FEB352Du;
    h ^= h >> 15;
    h *= 0x846CA68Bu;
    h ^= h >> 16;
    return static_cast<float>((h >> 8) + 1u) / 16777216.0f;
}

void BrickBuilder::add(u32 index, const Vec3& color, const Vec3& normal, float coverage, float cover,
                       bool stand_in, bool ground) {
    Sum& sum = m_sums[index];
    if (!sum.touched) {
        sum.touched = true;
        m_list[m_touched++] = static_cast<u16>(index);
    }
    Part& part = m_water ? sum.water : stand_in ? sum.stand : ground ? sum.ground : sum.own;
    sum.shapes = sum.shapes || (stand_in && !m_water);
    part.color += color * coverage;
    part.normal += normal * coverage;
    part.spread += Vec3{std::fabs(normal.x), std::fabs(normal.y), std::fabs(normal.z)} * coverage;
    part.weight += coverage;
    part.turns.add(m_turn, coverage);
    if (stand_in && m_canopy && !m_water) {
        sum.canopy += coverage;
        sum.bare += m_bare ? coverage : 0.0f;
        if (m_leaves) {
            sum.leaves += coverage;
            sum.leaf_color += color * coverage;
            sum.leaf_turns.add(m_turn, coverage);
            m_brick_leaves += coverage;
            m_brick_leaf_color += color * coverage;
            m_brick_leaf_turns.add(m_turn, coverage);
        }
    }
    if (m_water) {
        part.cover += cover; // its share of the voxel's plan, whole triangles too
    } else if (coverage >= 1.0f) {
        part.solid = true;
        part.hard = part.hard || !m_airy;
    } else {
        part.cover += cover;
    }
}

u32 BrickBuilder::add_triangle(const Vec3& a, const Vec3& b, const Vec3& c, const Vec3& color, bool stand_in,
                               float coverage, const Vec3& facing, bool ground) {
    if (!(coverage > 0.0f)) {
        return 0; // also NaN: cut away entirely
    }
    coverage = std::min(coverage, 1.0f);
    const Vec3 face = cross(b - a, c - a);
    Vec3 normal = normalize_or_zero(face);
    if (normal == Vec3{}) {
        return 0; // degenerate: no area, no facing
    }
    if (const Vec3 bent = normalize_or_zero(facing);
        bent != Vec3{} && std::isfinite(bent.x) && std::isfinite(bent.y) && std::isfinite(bent.z)) {
        normal = bent;
    }
    const float s = m_voxel_size;
    const auto range = [s](float lo, float hi, u32& first, u32& last) {
        // Voxels whose cell [i, i + 1) * s meets [lo, hi]; empty if outside.
        const float f = std::floor(lo / s);
        const float l = std::floor(hi / s);
        if (!(l >= 0.0f) || !(f < static_cast<float>(k_brick_edge))) {
            return false; // also catches NaN
        }
        first = static_cast<u32>(std::max(f, 0.0f));
        last = static_cast<u32>(std::min(l, static_cast<float>(k_brick_edge - 1)));
        return true;
    };
    u32 x0 = 0, x1 = 0, y0 = 0, y1 = 0, z0 = 0, z1 = 0;
    if (!range(std::min({a.x, b.x, c.x}), std::max({a.x, b.x, c.x}), x0, x1) ||
        !range(std::min({a.y, b.y, c.y}), std::max({a.y, b.y, c.y}), y0, y1) ||
        !range(std::min({a.z, b.z, c.z}), std::max({a.z, b.z, c.z}), z0, z1)) {
        return 0;
    }
    const Vec3 half{s * 0.5f, s * 0.5f, s * 0.5f};
    // Cut-outs share their area among the voxels they touch, so they are
    // gathered first (a solid triangle fills each at once).
    std::array<u16, k_brick_voxels> hit;
    u32 hits = 0;
    u32 tested = 0;
    for (u32 z = z0; z <= z1; ++z) {
        for (u32 y = y0; y <= y1; ++y) {
            for (u32 x = x0; x <= x1; ++x) {
                ++tested;
                const Vec3 center{(static_cast<float>(x) + 0.5f) * s, (static_cast<float>(y) + 0.5f) * s,
                                  (static_cast<float>(z) + 0.5f) * s};
                if (triangle_overlaps_box(center, half, a, b, c)) {
                    hit[hits++] = static_cast<u16>(voxel_index(x, y, z));
                }
            }
        }
    }
    if (hits == 0) {
        return tested;
    }
    // Its area inside the brick, shared among the voxels it touches here,
    // and never more than a plane can cut through one (sqrt 2 faces).
    float cover = 0.0f;
    if (coverage < 1.0f) {
        const float edge = s * static_cast<float>(k_brick_edge);
        // (The cap first: std::min returns it when the area is NaN, from an infinite corner.)
        const float share = std::min(1.41421356f * s * s, area_inside(a, b, c, edge) / static_cast<float>(hits));
        cover = coverage * share / (s * s);
    }
    // Solid, facing up and not the ground's: how much of each voxel it lies across (build). Fine
    // voxels only (a road's, a floor's): in a coarse one a building or a buried floor would take
    // a whole stretch of hillside. Downward faces (a slab's underside, a cave's roof) never count.
    const Vec3 flat_normal = normalize_or_zero(face);
    const bool lying = !m_water && !stand_in && !ground && coverage >= 1.0f && flat_normal.y >= 0.7f &&
                       m_voxel_size <= k_lying_max_voxel;
    // Solid and facing down, an object's: an underside (build).
    // (Its own facing, not a bent one: a crown's are not faces.)
    const bool underside = !m_water && !ground && coverage >= 1.0f && flat_normal.y <= -0.7f && normal == flat_normal;
    // What an underside may rest on: the ground, or a floor lying flat.
    const bool rest = !m_water && !stand_in && coverage >= 1.0f && flat_normal.y >= 0.7f && (ground || lying);
    // The triangle's plane over a voxel's middle, kept within the voxel.
    const auto height = [&](u32 i) {
        const float cx = (static_cast<float>(i % k_brick_edge) + 0.5f) * s;
        const float cz = (static_cast<float>(i / (k_brick_edge * k_brick_edge)) + 0.5f) * s;
        const float y0v = static_cast<float>((i / k_brick_edge) % k_brick_edge) * s;
        const float y = a.y - (flat_normal.x * (cx - a.x) + flat_normal.z * (cz - a.z)) / flat_normal.y;
        return std::isfinite(y) ? std::clamp(y, y0v, y0v + s) : y0v + s;
    };
    for (u32 k = 0; k < hits; ++k) {
        if (lying) {
            const u32 i = hit[k];
            const Vec3 corner{static_cast<float>(i % k_brick_edge) * s,
                              static_cast<float>((i / k_brick_edge) % k_brick_edge) * s,
                              static_cast<float>(i / (k_brick_edge * k_brick_edge)) * s};
            const float area = area_inside(a - corner, b - corner, c - corner, s);
            if (std::isfinite(area)) {
                m_sums[i].own.lying += std::min(area / (s * s), 1.41421356f);
            }
        }
        if (m_water) {
            // Water: how much of this voxel it covers (its area in it over a face).
            const u32 i = hit[k];
            const Vec3 corner{static_cast<float>(i % k_brick_edge) * s,
                              static_cast<float>((i / k_brick_edge) % k_brick_edge) * s,
                              static_cast<float>(i / (k_brick_edge * k_brick_edge)) * s};
            const float area = area_inside(a - corner, b - corner, c - corner, s);
            cover = std::isfinite(area) ? std::min(area / (s * s), 1.41421356f) : 1.0f;
        }
        add(hit[k], color, normal, coverage, cover, stand_in, ground && !stand_in);
        if (stand_in && m_canopy && !m_water) {
            const float y0v = static_cast<float>((hit[k] / k_brick_edge) % k_brick_edge) * s;
            Sum& sum = m_sums[hit[k]];
            sum.canopy_top = std::max(sum.canopy_top, std::clamp(std::max({a.y, b.y, c.y}), y0v, y0v + s));
        }
        if (underside) {
            Sum& sum = m_sums[hit[k]];
            (stand_in ? sum.under_stand : sum.under) += normal * coverage;
            sum.under_top = std::max(sum.under_top, height(hit[k]));
        } else if (rest) {
            Sum& sum = m_sums[hit[k]];
            float& top = ground ? sum.ground_top : sum.floor_top;
            top = std::max(top, height(hit[k]));
        }
    }
    return tested;
}

u32 BrickBuilder::add_point(const Vec3& at, u32 triangles, float area, const Vec3& normals, const Vec3& color,
                            bool stand_in, float coverage, bool ground, float top) {
    if (!(coverage > 0.0f) || triangles == 0 || m_water) {
        return 0; // also NaN
    }
    coverage = std::min(coverage, 1.0f);
    const float s = m_voxel_size;
    const float edge = s * static_cast<float>(k_brick_edge);
    if (!(at.x >= 0.0f && at.x < edge && at.y >= 0.0f && at.y < edge && at.z >= 0.0f && at.z < edge)) {
        return 0; // also catches NaN
    }
    const auto cell = [s](float v) { return std::min(static_cast<u32>(v / s), k_brick_edge - 1); };
    const u32 index = voxel_index(cell(at.x), cell(at.y), cell(at.z));
    const float n = static_cast<float>(triangles);
    // As `triangles` triangles in this voxel each: coverage-weighted colour and facing, and a
    // cut-out's area over the voxel's face (each triangle's share capped as add_triangle's is).
    const float cover = coverage < 1.0f && std::isfinite(area) ? coverage * std::min(n * 1.41421356f * s * s, std::max(area, 0.0f)) / (s * s) : 0.0f;
    Sum& sum = m_sums[index];
    if (!sum.touched) {
        sum.touched = true;
        m_list[m_touched++] = static_cast<u16>(index);
    }
    Part& part = stand_in ? sum.stand : ground ? sum.ground : sum.own;
    sum.shapes = sum.shapes || stand_in;
    part.color += color * (coverage * n);
    const bool facing = std::isfinite(normals.x) && std::isfinite(normals.y) && std::isfinite(normals.z);
    part.normal += (facing ? normals : Vec3{}) * coverage;
    part.spread += (facing ? Vec3{std::fabs(normals.x), std::fabs(normals.y), std::fabs(normals.z)} : Vec3{}) * coverage;
    part.weight += coverage * n;
    part.turns.add(m_turn, coverage * n);
    if (stand_in && m_canopy) {
        // (Its top, not its middle: a crown added as a point reaches half its height over it. Past
        // the voxel's top: whole.)
        sum.canopy_top = std::max(sum.canopy_top, std::isfinite(top) ? std::max(top, at.y) : at.y);
        sum.canopy += coverage * n;
        sum.bare += m_bare ? coverage * n : 0.0f;
        if (m_leaves) {
            sum.leaves += coverage * n;
            sum.leaf_color += color * (coverage * n);
            sum.leaf_turns.add(m_turn, coverage * n);
            m_brick_leaves += coverage * n;
            m_brick_leaf_color += color * (coverage * n);
            m_brick_leaf_turns.add(m_turn, coverage * n);
        }
    }
    if (coverage >= 1.0f) {
        part.solid = true;
        part.hard = part.hard || !m_airy;
    } else {
        part.cover += cover;
    }
    return 1;
}

u32 BrickBuilder::add_water_triangle(const Vec3& a, const Vec3& b, const Vec3& c, const Vec3& color) {
    m_water = true;
    const u32 tested = add_triangle(a, b, c, color);
    m_water = false;
    return tested;
}

u32 BrickBuilder::add_block(const Vec3& lo, const Vec3& hi, const Vec3& color, float cover, const Turns& turns) {
    if (!(cover > 0.0f) || m_water) {
        return 0; // also NaN
    }
    cover = std::min(cover, 1.0f);
    const float s = m_voxel_size;
    const float edge = s * static_cast<float>(k_brick_edge);
    const Vec3 a{std::max(lo.x, 0.0f), std::max(lo.y, 0.0f), std::max(lo.z, 0.0f)};
    const Vec3 b{std::min(hi.x, edge), std::min(hi.y, edge), std::min(hi.z, edge)};
    if (!(a.x < b.x && a.y < b.y && a.z < b.z)) {
        return 0; // outside, empty or NaN
    }
    const auto first = [s](float v) { return std::min(static_cast<u32>(v / s), k_brick_edge - 1); };
    const auto last = [s](float v) { return std::min(static_cast<u32>(std::ceil(v / s)), k_brick_edge); };
    u32 tested = 0;
    for (u32 z = first(a.z); z < last(b.z); ++z) {
        const float lz = std::min(b.z, static_cast<float>(z + 1) * s) - std::max(a.z, static_cast<float>(z) * s);
        for (u32 x = first(a.x); x < last(b.x); ++x) {
            const float lx = std::min(b.x, static_cast<float>(x + 1) * s) - std::max(a.x, static_cast<float>(x) * s);
            const float share = cover * std::max(lx, 0.0f) * std::max(lz, 0.0f) / (s * s);
            if (!(share > 0.0f)) {
                continue;
            }
            for (u32 y = first(a.y); y < last(b.y); ++y) {
                ++tested;
                // The slab of the voxel the block fills (a cut voxel where only blocks fill it).
                const float floor_y = static_cast<float>(y) * s;
                const float bottom = (std::max(a.y, floor_y) - floor_y) / s;
                const float top = (std::min(b.y, floor_y + s) - floor_y) / s;
                // (A sliver of a voxel, under a sixteenth, where the block goes on past it into the next:
                // left to that one, not a stray thin slab of its own.)
                const bool goes_on = (bottom <= 0.0f && lo.y < floor_y) || (top >= 1.0f && hi.y > floor_y + s);
                if (!(top > bottom) || (top - bottom < 1.0f / 16.0f && goes_on)) {
                    continue;
                }
                const u32 index = voxel_index(x, y, z);
                Sum& sum = m_sums[index];
                if (!sum.touched) {
                    sum.touched = true;
                    m_list[m_touched++] = static_cast<u16>(index);
                }
                sum.stand.color += color * share;
                sum.stand.normal += Vec3{0.0f, 1.0f, 0.0f} * share;
                sum.stand.spread += Vec3{0.0f, 1.0f, 0.0f} * share;
                sum.stand.weight += share;
                const auto part_of = [](float v) { return v > 0.0f ? std::min(v, 1.0f) : 0.0f; };
                sum.stand.turns.add(Turn::stays, share * part_of(turns.stays));
                sum.stand.turns.add(Turn::grass, share * part_of(turns.grass));
                sum.block += share;
                sum.block_bottom = std::min(sum.block_bottom, bottom);
                sum.block_thick += (top - bottom) * share;
                sum.stand.cover += share;
            }
        }
    }
    return tested;
}

bool BrickBuilder::fills(const Part& part, u32 index) const {
    return part.weight > 0.0f && (part.solid || part.cover >= threshold(index));
}

bool BrickBuilder::fills_wood(const Part& part, u32 index, bool blocks) const {
    // A far wood (blocks alone): filled wherever its cover is over k_wood_whole (whole from k_wood_closed, wood_keep); a thin one from a
    // quarter of that whole too (the march keeps its share of crowns, wood_keep: so a thin wood is
    // crowns with the ground between, not a field of 4 m squares standing as pale blocks, the
    // owner's PC 2026-12-17); thinner, a sparse field by squares (the threshold of the voxel's
    // column, the same up it, times a quarter of k_wood_whole: those filled keep a quarter of the
    // crowns), never a field of single voxels filled and left out at random, in height too: seen
    // from afar that was a checker of light and dark cubes and steps.
    // (Leafy crowns standing in, not blocks: whole from k_wood_whole, else by squares.)
    const u32 column = index & ~(7u << 3); // (voxel_index: x + 8 * (y + 8 * z); y taken out)
    const float thin = blocks ? 0.25f * k_wood_whole : 1.0f;
    return part.weight > 0.0f && (part.solid || part.cover >= std::min(thin, k_wood_whole) || part.cover >= thin * threshold(column));
}

float BrickBuilder::wood_keep(const Part& part) {
    // (Quarters, rounded. All only from k_wood_closed: under it a square of a thin wood with two
    // trees on it stood whole among its neighbours' crowns, a pale flat panel, the owner's PC
    // 2026-12-18.)
    if (part.solid || part.cover >= k_wood_closed) return 1.0f;
    return std::clamp(part.cover / k_wood_whole, 0.25f, 0.75f);
}

Brick BrickBuilder::build() const {
    Brick brick;
    for (u32 k = 0; k < m_touched; ++k) {
        const u32 i = m_list[k];
        const Sum& sum = m_sums[i];
        // The ground counts with the rest unless something lies flat
        // across the voxel (half its plan or more): then that alone (a road
        // over it, a floor).
        Part own = sum.own;
        // Undersides at the height of the ground in their voxel or sunk in it, or on a floor lying
        // in it (a tenth of a voxel off at most, 0.1 m at most, and none of them higher), rest on
        // that (a wall's or a crate's foot): buried, never seen, so they give the voxel no facing.
        // (Counted, a foot's voxel faced down and out, its light the dark under it: the ground
        // beside a wall found no voxel of its own there and took the open sky's colours, a strip a
        // voxel wide.) An eave, a bench or a bridge over the ground in the same voxel stays an
        // underside, and so does a thin slab's under its own top.
        const float off = std::min(0.1f * m_voxel_size, 0.1f);
        const bool buried = sum.under_top <= sum.ground_top + off || std::abs(sum.under_top - sum.floor_top) <= off;
        if (buried) {
            own.normal -= sum.under;
        }
        if (!(own.lying >= 0.5f) && sum.ground.weight > 0.0f) {
            own.color += sum.ground.color;
            own.normal += sum.ground.normal;
            own.spread += sum.ground.spread;
            own.weight += sum.ground.weight;
            own.turns.add(Turn::stays, sum.ground.turns.stays);
            own.turns.add(Turn::grass, sum.ground.turns.grass);
            own.cover += sum.ground.cover;
            own.solid = own.solid || sum.ground.solid;
            own.hard = own.hard || sum.ground.hard;
        }
        // Blocks alone (no far tree's triangles in it): a slab of the voxel, from their lowest
        // bottom as thick as they are on the whole (so on a slope it sits on the low side's ground,
        // not floating over it), down to the voxel's floor where its ground is in it too (its
        // ground stays hit), and lost to water (a lake under a tile's mean height is no wood).
        // (A far tree's triangles in it as well, an instance's standing in at the edge of a tile: a
        // wood still, so it is shaded as the woods around it, not a square of its own.)
        const bool blocks = sum.block > 0.0f;
        // Leafy crowns standing in (most of the voxel's stand-in weight): a far wood's voxel too.
        // (Only in voxels as coarse as the far field shows, k_crown_voxel.)
        const bool leafy = !blocks && sum.shapes && sum.canopy >= 0.5f * sum.stand.weight;
        const bool crowns = leafy && m_voxel_size >= k_crown_voxel;
        const bool water = sum.water.weight > 0.0f && sum.water.cover >= k_water_share;
        if ((blocks || crowns ? fills_wood(sum.stand, i, blocks) : fills(sum.stand, i)) && !(blocks && water)) {
            Vec3 color = sum.stand.color / sum.stand.weight;
            // (As its colour is found: where that is its leaves' alone, by them, not by the wood in it too.)
            const Turn turn = leafy && sum.leaves > 0.0f ? sum.leaf_turns.most(sum.leaves) : sum.stand.turns.most(sum.stand.weight);
            const float bottom = blocks && !fills(own, i) ? std::min(sum.block_bottom, 1.0f) : 0.0f;
            float top = blocks ? std::min(std::min(sum.block_bottom, 1.0f) + sum.block_thick / sum.block, 1.0f) : 1.0f;
            if (blocks) {
                float keep = wood_keep(sum.stand);
                if (keep < 1.0f && m_voxel_size >= k_thin_voxel) {
                    // A thin wood in a voxel as coarse as k_thin_voxel (some 2 km out and on): its
                    // crowns there a few pixels wide, the march shows no gaps (they would sparkle),
                    // so a lower slab, its colour taken towards its ground's by what is not wood:
                    // not a whole wood standing (darker, greener) nor whole columns (blocks).
                    if (sum.ground.weight > 0.0f) {
                        color = lerp(sum.ground.color / sum.ground.weight, color, keep);
                    }
                    // (Only the wood's top voxel: one it goes on up from stays whole to it, so the
                    // two meet and no gap opens between them on a slope.)
                    const float floor = std::min(sum.block_bottom, 1.0f);
                    if (top < 31.0f / 32.0f) {
                        top = std::max(floor + (top - floor) * keep, std::min(floor + 1.0f / 16.0f, 1.0f));
                    }
                    keep = 1.0f;
                }
                // (Even a whole one: a far wood's voxels are known by it, so the march can find
                // the wood's top over a slab too thin for its crowns, voxel_march.slang.)
                brick.set(i, mark_turn(pack_cut_voxel(color, bottom > 1.0f / 32.0f ? bottom : 0.0f, top < 31.0f / 32.0f ? top : 1.0f, keep), turn),
                          true);
            } else if (crowns) {
                // (Darker, as a far tile's: the leaves' shade and the gaps between them, lost in one
                // voxel, are not in its colour; the far woods beside it match.)
                // (Leaves made as triangles in it: theirs alone. The wood that carries them is
                // many triangles and next to nothing seen from afar; summed in, some crowns stood
                // in bark's colour among the green.)
                // (None in it but some in its brick, and what is leafy in it all bare wood, a trunk
                // under its crown: the brick's leaves'. A closed crown keeps its own colour.)
                const bool bare = sum.bare >= 0.99f * sum.canopy;
                const Vec3 crown = sum.leaves > 0.0f               ? sum.leaf_color / sum.leaves
                                   : bare && m_brick_leaves > 0.0f ? m_brick_leaf_color / m_brick_leaves
                                                                   : color;
                // (Up to the crowns' highest point in it, the march carving crowns under that.)
                const float y0v = static_cast<float>((i / k_brick_edge) % k_brick_edge) * m_voxel_size;
                // (Whole under more crowns in the voxel over it: a wood's top is its top voxel's alone,
                // the march takes a slab under 1 for the wood's top and carves it, and a gap between
                // the two would let a low ray through.)
                const u32 up = i + k_brick_edge;
                const bool crowned_over = (i / k_brick_edge) % k_brick_edge + 1 < k_brick_edge && m_sums[up].touched &&
                                          m_sums[up].canopy > 0.0f;
                const float high = !crowned_over && std::isfinite(sum.canopy_top) && sum.canopy_top > -1e29f
                                       ? std::clamp((sum.canopy_top - y0v) / m_voxel_size, 1.0f / 16.0f, 1.0f)
                                       : 1.0f;
                const Turn crowns_turn = sum.leaves > 0.0f || !bare || !(m_brick_leaves > 0.0f) ? turn : m_brick_leaf_turns.most(m_brick_leaves);
                brick.set(i, mark_turn(pack_cut_voxel(crown * k_leaf_voxel_shade, 0.0f, high < 31.0f / 32.0f ? high : 1.0f), crowns_turn), true);
            } else {
                // (Opposite faces in one voxel, a thin wall, cancel: a thin voxel, lit for each
                // face.) A stand-in's voxel is its own alone, the ground in it left out: where its
                // underside is buried, what it rests on faces up in the underside's place (a house's wall and a crate are
                // stand-ins: their foot's voxels face up and out, the ground's beside them too).
                // (A crown's finer voxel, plain: still its leaves' colour alone where it has leaves
                // made as triangles, so the light it gives back is not bark's.)
                // (Leaves on a roof or over the ground in the same voxel: a roof, and ground.)
                const bool passed = !own.hard && !sum.stand.hard;
                const Vec3 plain = leafy && sum.leaves > 0.0f ? sum.leaf_color / sum.leaves : color;
                const u32 packed = pack_faced_voxel(plain, buried ? sum.stand.normal - sum.under_stand * 2.0f : sum.stand.normal, sum.stand.weight, sum.stand.spread);
                brick.set(i, passed ? mark_turn(packed | k_leaf_bit, turn) : packed, true);
            }
        } else if (sum.water.weight > 0.0f && (sum.water.cover >= k_water_share || (sum.water.cover > 1e-3f && !fills(own, i)))) {
            brick.set(i, pack_water_voxel(sum.water.color / sum.water.weight));
        } else if (fills(own, i)) {
            const u32 packed = pack_faced_voxel(own.color / own.weight, own.normal, own.weight, own.spread);
            brick.set(i, own.hard ? packed : mark_turn(packed | k_leaf_bit, own.turns.most(own.weight)));
        }
    }
    return brick;
}

} // namespace giant::voxel
