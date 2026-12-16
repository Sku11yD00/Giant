#include "foliage.h"

#include <algorithm>
#include <cmath>

namespace giant::render {

namespace {

constexpr float k_most_lean = 80.0f; // degrees, flat
constexpr float k_squash = 0.85f;    // of its height a flat one loses
constexpr float k_most_grow = 2.0f;  // a thinned point covers for at most this many
constexpr u32 k_salt_pick = 0, k_salt_x = 1, k_salt_z = 2, k_salt_yaw = 3, k_salt_scale = 4, k_salt_fade = 5,
              k_salt_lean = 6;

float smooth(float t) { return t * t * (3.0f - 2.0f * t); }

Vec3 unit(const Vec3& v) {
    const float l = length(v);
    return l > 0.0f ? v * (1.0f / l) : Vec3{0.0f, 1.0f, 0.0f};
}

// A noise knot's value (0 to 1).
float knot(u32 seed, i32 i, i32 j) { return foliage_unit(seed ^ 0x5bd1e995u, i, j, 7); }

} // namespace

u32 foliage_hash(u32 x) {
    x ^= x >> 16;
    x *= 0x7feb352du;
    x ^= x >> 15;
    x *= 0x846ca68bu;
    x ^= x >> 16;
    return x;
}

float foliage_unit(u32 seed, i32 i, i32 j, u32 k) {
    const u32 h = foliage_hash(foliage_hash(foliage_hash(seed ^ (k * 0x9E3779B9u)) ^ static_cast<u32>(i)) ^
                               static_cast<u32>(j) * 0x85EBCA77u);
    return static_cast<float>(h >> 8) * (1.0f / 16777216.0f); // 24 bits: exact in float
}

float foliage_clump(u32 seed, double x, double z, float size) {
    if (!(size > 0.0f)) return 1.0f;
    const double gx = x / size, gz = z / size;
    const double fx = std::floor(gx), fz = std::floor(gz);
    const i32 i = static_cast<i32>(fx), j = static_cast<i32>(fz);
    const float tx = smooth(static_cast<float>(gx - fx)), tz = smooth(static_cast<float>(gz - fz));
    const float a = knot(seed, i, j), b = knot(seed, i + 1, j), c = knot(seed, i, j + 1), d = knot(seed, i + 1, j + 1);
    return (a + (b - a) * tx) + ((c + (d - c) * tx) - (a + (b - a) * tx)) * tz;
}

u32 foliage_side(const FoliageKind& kind, float scale) {
    const float spacing = std::max(kind.spacing, k_min_foliage_spacing);
    const float reach = std::min(std::clamp(kind.reach * scale, 0.0f, k_max_foliage_reach), 512.0f * spacing);
    return static_cast<u32>(std::ceil(2.0f * reach / spacing)) + 1;
}

float foliage_bent(u32 texel, u32 now) {
    const u32 up = texel & 0xFFFFu;
    if (up == 0 || now == 0) return 0.0f;
    const u32 left = (up + k_foliage_crush_ticks - now) % k_foliage_crush_ticks;
    if (left > k_foliage_stand_ticks) return 0.0f;
    return static_cast<float>(left) / static_cast<float>(k_foliage_stand_ticks);
}

std::optional<FoliagePoint> foliage_point(const FoliageKind& kind, i32 i, i32 j, const DVec3& eye, float scale,
                                          const std::function<std::optional<FoliageGround>(double, double)>& ground,
                                          const std::function<FoliageCrush(double, double)>& crush,
                                          const std::function<std::optional<u16>(double, double)>& mask) {
    const double s = std::max(kind.spacing, k_min_foliage_spacing);
    const u32 seed = kind.seed;
    const float jitter = std::clamp(kind.jitter, 0.0f, 1.0f);
    const double x = (i + 0.5 + jitter * (foliage_unit(seed, i, j, k_salt_x) - 0.5f)) * s;
    const double z = (j + 0.5 + jitter * (foliage_unit(seed, i, j, k_salt_z) - 0.5f)) * s;
    // (As the renderer holds it: at most 512 spacings, 1024 points a side.)
    const float reach = std::min(std::clamp(kind.reach * scale, 0.0f, k_max_foliage_reach), static_cast<float>(512.0 * s));
    const float d = static_cast<float>(std::hypot(x - eye.x, z - eye.z));
    if (!(d < reach)) return std::nullopt;
    // Taken by chance, thinned in clumps.
    float take = std::clamp(kind.density, 0.0f, 1.0f);
    const float clumping = std::clamp(kind.clumping, 0.0f, 1.0f);
    if (clumping > 0.0f) take *= 1.0f - clumping + clumping * foliage_clump(seed, x, z, kind.clump_size);
    if (!(foliage_unit(seed, i, j, k_salt_pick) < take)) return std::nullopt;
    // Thinned over the last third of the reach, the rest grown to cover.
    float grow = 1.0f;
    const float fade_from = reach * (2.0f / 3.0f);
    if (d > fade_from) {
        const float keep = 1.0f - (d - fade_from) / (reach - fade_from);
        if (!(foliage_unit(seed, i, j, k_salt_fade) < keep)) return std::nullopt;
        grow = std::min(k_most_grow, 1.0f / std::sqrt(std::max(keep, 1e-6f)));
    }
    const std::optional<FoliageGround> g = ground(x, z);
    if (!g) return std::nullopt;
    if (!(g->height >= kind.height_min && g->height <= kind.height_max)) return std::nullopt;
    const Vec3 n = unit(g->normal);
    // (As cosines, as the shader does: steeper is a smaller y.)
    const float most_y = std::cos(degrees_to_radians(std::clamp(kind.slope_min, 0.0f, 90.0f)));
    const float least_y = std::cos(degrees_to_radians(std::clamp(kind.slope_max, 0.0f, 90.0f)));
    if (!(n.y <= most_y + 1e-5f && n.y >= least_y - 1e-5f)) return std::nullopt;
    if (kind.mask < k_max_foliage_kinds) {
        const std::optional<u16> texel = mask ? mask(x, z) : std::nullopt;
        if (!texel || ((static_cast<u32>(*texel) >> kind.mask) & 1u) == 0) return std::nullopt;
    }
    const FoliageCrush c = crush(x, z);
    if (c.gone) return std::nullopt;
    const float bent = std::clamp(c.bent, 0.0f, 1.0f);
    // Turned, set along the ground (align), leant over where bent.
    const float yaw = foliage_unit(seed, i, j, k_salt_yaw) * 2.0f * k_pi;
    const Quat turn = quat_from_axis_angle({0.0f, 1.0f, 0.0f}, yaw);
    const float align = std::clamp(kind.align, 0.0f, 1.0f);
    Quat q = turn;
    const Vec3 tilt = cross(Vec3{0.0f, 1.0f, 0.0f}, n);
    if (align > 0.0f && length(tilt) > 1e-6f) {
        q = quat_from_axis_angle(unit(tilt), std::acos(std::clamp(n.y, -1.0f, 1.0f)) * align) * q;
    }
    if (bent > 0.0f) {
        const float way = foliage_unit(seed, i, j, k_salt_lean) * 2.0f * k_pi;
        const Vec3 axis{std::cos(way), 0.0f, std::sin(way)};
        q = quat_from_axis_angle(axis, degrees_to_radians(k_most_lean) * bent) * q;
    }
    const float lo = std::max(0.0f, std::min(kind.scale_min, kind.scale_max)), hi = std::max(kind.scale_min, kind.scale_max);
    const float size = (lo + (hi - lo) * foliage_unit(seed, i, j, k_salt_scale)) * grow;
    FoliagePoint p;
    const float sink = std::isfinite(kind.sink) ? kind.sink : 0.0f;
    p.position = {x, static_cast<double>(g->height) - static_cast<double>(sink * size), z};
    p.rotation = normalize(q);
    p.scale = {size, size * (1.0f - k_squash * bent), size};
    return p;
}

} // namespace giant::render
