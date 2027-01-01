#include "water.h"

#include <algorithm>
#include <bit>
#include <cmath>

namespace giant::render {

namespace {

bool finite(const DVec3& v) { return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z); }

float clamp_or(float v, float lo, float hi, float fallback) {
    return std::isfinite(v) ? std::clamp(v, lo, hi) : fallback;
}

gpu::WaterLook look_for_gpu(const WaterLook& l, double seconds, double eye_y = 0.0, double tide = 0.0) {
    const WaterLook d;
    gpu::WaterLook g{};
    g.color[0] = clamp_or(l.color.x, 0.0f, 1.0f, d.color.x);
    g.color[1] = clamp_or(l.color.y, 0.0f, 1.0f, d.color.y);
    g.color[2] = clamp_or(l.color.z, 0.0f, 1.0f, d.color.z);
    g.absorption[0] = clamp_or(l.absorption.x, 0.0f, 10.0f, d.absorption.x);
    g.absorption[1] = clamp_or(l.absorption.y, 0.0f, 10.0f, d.absorption.y);
    g.absorption[2] = clamp_or(l.absorption.z, 0.0f, 10.0f, d.absorption.z);
    g.turbidity = clamp_or(l.turbidity, 0.0f, 1.0f, d.turbidity);
    g.waves = clamp_or(l.waves, 0.0f, 4.0f, d.waves);
    g.surf = clamp_or(l.surf, 0.0f, 1.0f, d.surf);
    g.caps = clamp_or(l.caps, 0.0f, 1.0f, d.caps);
    g.litter = clamp_or(l.litter, 0.0f, 1.0f, d.litter);
    g.lilies = clamp_or(l.lilies, 0.0f, 1.0f, d.lilies);
    const double level = l.level - eye_y;
    g.level = std::isfinite(level) ? static_cast<float>(std::clamp(level, -1.0e6, 1.0e6)) : 0.0f;
    g.tide = l.tidal && std::isfinite(tide) ? static_cast<float>(std::clamp(tide, -100.0, 100.0)) : 0.0f;
    g.plankton = clamp_or(l.plankton, 0.0f, 1.0f, d.plankton);
    // (Worked out in double and wrapped, so it runs on smoothly however late it is.)
    const double gone = std::fmod(seconds * static_cast<double>(clamp_or(l.flow, 0.0f, 20.0f, 0.0f)), static_cast<double>(k_water_course_period));
    g.carried = !(l.flow > 0.0f) ? -1.0f
                : std::isfinite(gone) ? static_cast<float>(gone < 0.0 ? gone + static_cast<double>(k_water_course_period) : gone) : 0.0f;
    return g;
}

// A slope as a snorm16 of k_water_slope_most (a bad one: level).
u32 pack_slope(float slope) {
    const float s = std::isfinite(slope) ? std::clamp(slope / k_water_slope_most, -1.0f, 1.0f) : 0.0f;
    return static_cast<u32>(static_cast<u16>(static_cast<i16>(std::lround(s * 32767.0f))));
}

constexpr double k_two_pi = 6.283185307179586;
constexpr double k_gravity = 9.81;

} // namespace

WaterBatch pack_water(std::span<const WaterVertex> vertices, std::span<const u32> indices,
                      std::span<const WaterLook> looks, const DVec3& camera, usize under_seas, double seconds, double tide) {
    WaterBatch out;
    const usize look_count = std::min<usize>(looks.size(), k_max_water_looks);
    out.looks.reserve(look_count + 1);
    for (usize i = 0; i < look_count; ++i) out.looks.push_back(look_for_gpu(looks[i], seconds, camera.y, tide));
    const u32 fallback_look = static_cast<u32>(out.looks.size());
    out.looks.push_back(look_for_gpu(WaterLook{}, seconds, camera.y, tide)); // the default, last
    if (vertices.size() > k_max_water_vertices) out.overflow = true;
    const usize vertex_count = std::min<usize>(vertices.size(), k_max_water_vertices);
    // Each vertex once, camera-relative; a bad one marked so its triangles go.
    std::vector<u8> bad(vertex_count, 0);
    out.vertices.resize(vertex_count);
    for (usize i = 0; i < vertex_count; ++i) {
        const WaterVertex& v = vertices[i];
        gpu::WaterVertex& g = out.vertices[i];
        const DVec3 p = v.position - camera;
        if (!finite(v.position) || !finite(p) || !std::isfinite(v.flow_x) || !std::isfinite(v.flow_z)) {
            bad[i] = 1;
            continue;
        }
        g.position[0] = static_cast<float>(p.x);
        g.position[1] = static_cast<float>(p.y);
        g.position[2] = static_cast<float>(p.z);
        // (How far other water than what rides the swell has thinned out: in the last eight bits of its flow's x, which
        // keeps sixteen of its own.)
        const u32 thinned = v.swell ? 0u : static_cast<u32>(std::lround(clamp_or(v.thinned, 0.0f, 1.0f, 0.0f) * 255.0f));
        g.flow[0] = std::bit_cast<float>((std::bit_cast<u32>(std::clamp(v.flow_x, -100.0f, 100.0f)) & ~0xffu) | thinned);
        g.flow[1] = std::clamp(v.flow_z, -100.0f, 100.0f);
        g.rapids = std::isfinite(v.rapids) ? std::clamp(v.rapids, 0.0f, 1.0f) : 0.0f;
        // (What rides the swell lies as the sea: how far it has thinned out over it in the slope's place.)
        g.slope = v.swell ? static_cast<u32>(std::lround(clamp_or(v.thinned, 0.0f, 1.0f, 0.0f) * 65535.0f))
                          : pack_slope(v.slope_x) | (pack_slope(v.slope_z) << 16);
        g.look = (v.look < fallback_look ? v.look : fallback_look) | (v.swell ? k_water_swell_bit : 0u);
        if (v.fall_time >= 0.0f && std::isfinite(v.fall_time)) {
            // A fall's sheet: where on it (the look's spare bits), its width for the rapids (all white).
            // (One of no width is drawn as the river's white water: the shader knows a sheet by its width.)
            const float width = clamp_or(v.fall_width, 0.0f, k_water_fall_width_most, 0.0f);
            const float across = width > 0.0f ? clamp_or(v.fall_across / width, 0.0f, 1.0f, 0.0f) : 0.0f;
            const float time = std::min(v.fall_time, k_water_fall_time_most);
            if (width > 0.0f) {
                g.look |= k_water_fall_bit |
                          (static_cast<u32>(std::lround(across * static_cast<float>(k_water_fall_across_most)))
                           << k_water_fall_across_shift) |
                          (static_cast<u32>(std::lround(time * 256.0f)) << k_water_fall_time_shift);
                g.rapids = width;
            } else {
                g.rapids = 1.0f;
            }
        } else if (v.course_along >= 0.0f && std::isfinite(v.course_along)) {
            // A river's own place: metres down it and across it (the look's spare bits).
            const float along = std::min(v.course_along, k_water_course_period);
            const float across = clamp_or(v.course_across, 0.0f, k_water_course_across_most, 0.0f);
            g.look |= (std::min(static_cast<u32>(std::lround(along * (static_cast<float>(k_water_course_along_mask) / k_water_course_period))), k_water_course_along_mask)
                       << k_water_course_along_shift) |
                      ((static_cast<u32>(std::lround(across * 4.0f)) + 1u) << k_water_course_across_shift);
            // What is left of the quarter metre goes in the rapids' fraction, the rapids and the width in its whole
            // part (a thread of white down a step ran in zigzags from corner to corner, each up to 12 cm off its place).
            const float left = across * 4.0f - static_cast<float>(std::lround(across * 4.0f)); // -0.5 to 0.5
            const float width = clamp_or(v.course_width, 0.0f, k_water_course_across_most, 0.0f);
            const u32 whole = static_cast<u32>(std::lround(g.rapids * static_cast<float>(k_water_course_rapids))) |
                              (static_cast<u32>(std::lround(width * 4.0f)) << 8);
            g.rapids = static_cast<float>(whole) + 0.5f + left * 0.98f;
        }
    }
    const usize triangles = indices.size() / 3;
    if (triangles > k_max_water_triangles) out.overflow = true;
    const usize kept = std::min<usize>(triangles, k_max_water_triangles);
    out.indices.reserve(kept * 3);
    for (usize t = 0; t < kept; ++t) {
        if (t * 3 <= under_seas) out.under_seas = out.indices.size(); // (kept before this one)
        const u32 a = indices[t * 3], b = indices[t * 3 + 1], c = indices[t * 3 + 2];
        const u32 most = std::max({a, b, c});
        if (most >= vertex_count && most < vertices.size()) continue; // its vertex left out: overflow's
        if (most >= vertex_count || bad[a] || bad[b] || bad[c]) {
            ++out.dropped;
            continue;
        }
        out.indices.insert(out.indices.end(), {a, b, c});
    }
    if (kept * 3 <= under_seas) out.under_seas = out.indices.size();
    return out;
}

gpu::WaterLook pack_water_look(const WaterLook& look, double seconds) { return look_for_gpu(look, seconds); }

const std::vector<float>& sea_radii() {
    static const std::vector<float> radii = [] {
        std::vector<float> r{0.0f};
        double at = k_sea_first;
        for (; at < k_sea_near / 1.02; at *= k_sea_near_step) r.push_back(static_cast<float>(at));
        for (at = k_sea_near; at < k_sea_fine; at *= k_sea_fine_step) r.push_back(static_cast<float>(at));
        for (at = k_sea_fine; static_cast<double>(r.back()) < k_sea_radius; at *= 1.5) {
            r.push_back(static_cast<float>(std::min(at, k_sea_radius)));
        }
        r.push_back(static_cast<float>(k_sea_edge));
        return r;
    }();
    return radii;
}

u32 sea_triangles() {
    const u32 rings = static_cast<u32>(sea_radii().size());
    return (rings - 2) * 2 * k_sea_segments + k_sea_segments;
}

std::array<gpu::SwellWave, k_swell_waves> water_swell(std::span<const SwellWave, k_swell_waves> swell, double seconds,
                                                     const DVec3& camera, u32& count) {
    const double t = std::isfinite(seconds) ? seconds : 0.0;
    const double cx = std::isfinite(camera.x) ? camera.x : 0.0;
    const double cz = std::isfinite(camera.z) ? camera.z : 0.0;
    std::array<gpu::SwellWave, k_swell_waves> out{};
    count = 0;
    for (const SwellWave& w : swell) {
        const bool ok = std::isfinite(w.dir_x) && std::isfinite(w.dir_z) && std::isfinite(w.k) &&
                        std::isfinite(w.amplitude) && std::isfinite(w.phase) && w.k > 0.0f && w.amplitude > 0.0f;
        if (!ok) continue;
        const double k = w.k;
        const double length = std::sqrt(static_cast<double>(w.dir_x) * w.dir_x + static_cast<double>(w.dir_z) * w.dir_z);
        if (!(length > 1e-6)) continue;
        // As the caller gives them (world::swell_at's sum), the phase at
        // the camera folded into a turn (doubles: exact far out and late on).
        const double phase = std::fmod(k * (static_cast<double>(w.dir_x) * cx + static_cast<double>(w.dir_z) * cz) -
                                           std::sqrt(k_gravity * k) * t + static_cast<double>(w.phase),
                                       k_two_pi);
        gpu::SwellWave& g = out[count++];
        g.dir_x = w.dir_x;
        g.dir_z = w.dir_z;
        g.k = static_cast<float>(k);
        g.amplitude = w.amplitude;
        g.phase = static_cast<float>(phase < 0.0 ? phase + k_two_pi : phase);
    }
    return out;
}

float water_clock(double seconds, float period) {
    if (!std::isfinite(seconds) || !(period > 0.0f)) return 0.0f;
    const double t = std::fmod(seconds, static_cast<double>(period));
    const float folded = static_cast<float>(t < 0.0 ? t + period : t);
    return folded < period ? folded : 0.0f; // (a hair under the period rounds to it: the start)
}

float water_flow_clock(double seconds) { return water_clock(seconds, k_water_flow_period); }

Vec3 water_open_wind(const Vec3& velocity, float sea_ice) {
    return velocity * std::sqrt(1.0f - (std::isfinite(sea_ice) ? std::clamp(sea_ice, 0.0f, 1.0f) : 0.0f));
}

float water_surf(const Vec3& velocity) {
    const float x = std::isfinite(velocity.x) ? velocity.x : 0.0f;
    const float z = std::isfinite(velocity.z) ? velocity.z : 0.0f;
    return std::clamp(std::sqrt(x * x + z * z) / 8.0f, 0.15f, 1.0f);
}

WaterBreakers water_breakers(float waves, float surf, const Vec3& wind_velocity, double water_seconds) {
    // (water.slang: breaker_size, k_break_depth, k_breaker_height, k_surf_spacing, k_lip_to, and the surf's phase.)
    const float w = std::isfinite(waves) ? std::clamp(waves, 0.0f, 1.0f) : 0.0f;
    const float s = std::isfinite(surf) ? std::clamp(surf, 0.0f, 1.0f) : 0.0f;
    WaterBreakers b;
    b.depth = k_water_break_depth * w * s * (0.4f + 0.6f * water_surf(wind_velocity));
    b.height = k_water_breaker_height * b.depth;
    b.cycles = water_clock(water_seconds, k_water_surf_period) / k_water_surf_period - 0.25f;
    return b;
}
float water_swash(float waves, float surf, const Vec3& wind_velocity) {
    // (water.slang: k_swash 0.35 of a breaking wave's height, k_breaker_height 0.7 of the breaking depth,
    // k_break_depth 1.5 m times breaker_size.)
    const float w = std::isfinite(waves) ? std::clamp(waves, 0.0f, 1.0f) : 0.0f;
    const float s = std::isfinite(surf) ? std::clamp(surf, 0.0f, 1.0f) : 0.0f;
    return k_water_swash * k_water_breaker_height * k_water_break_depth * w * s * (0.4f + 0.6f * water_surf(wind_velocity));
}

float water_whitecaps(const Vec3& velocity) {
    const float x = std::isfinite(velocity.x) ? velocity.x : 0.0f;
    const float z = std::isfinite(velocity.z) ? velocity.z : 0.0f;
    const float u = std::min(std::sqrt(x * x + z * z), 60.0f);
    if (u < 3.0f) {
        return 0.0f;
    }
    return std::min(3.84e-6f * std::pow(u, 3.41f), 0.3f);
}

float water_whitecap_z(float share) {
    if (!(share > 0.0f)) {
        return 0.0f;
    }
    const double p = std::min(static_cast<double>(share), 0.5);
    const double t = std::sqrt(-2.0 * std::log(p));
    return static_cast<float>(t - (2.515517 + 0.802853 * t + 0.010328 * t * t) /
                                      (1.0 + 1.432788 * t + 0.189269 * t * t + 0.001308 * t * t * t));
}

bool near_plane_under(const Quat& orientation, float tan_y, float aspect, float near_plane, double level_relative) {
    if (!std::isfinite(level_relative)) return false;
    const Vec3 right = rotate(orientation, {1.0f, 0.0f, 0.0f}) * (tan_y * aspect);
    const Vec3 up = rotate(orientation, {0.0f, 1.0f, 0.0f}) * tan_y;
    const Vec3 ahead = rotate(orientation, {0.0f, 0.0f, -1.0f});
    // The lowest corner: each axis's part taken downwards.
    const double lowest = (ahead.y - std::fabs(right.y) - std::fabs(up.y)) * static_cast<double>(near_plane);
    return lowest < level_relative;
}

bool near_plane_over(const Quat& orientation, float tan_y, float aspect, float near_plane, double level_relative) {
    if (!std::isfinite(level_relative)) return false;
    const Vec3 right = rotate(orientation, {1.0f, 0.0f, 0.0f}) * (tan_y * aspect);
    const Vec3 up = rotate(orientation, {0.0f, 1.0f, 0.0f}) * tan_y;
    const Vec3 ahead = rotate(orientation, {0.0f, 0.0f, -1.0f});
    return (ahead.y + std::fabs(right.y) + std::fabs(up.y)) * static_cast<double>(near_plane) > level_relative;
}

Vec3 still_water_wind(const Vec3& velocity) {
    constexpr float k_most = 1.5f; // m/s
    const float speed = std::hypot(velocity.x, velocity.z);
    if (!(speed > k_most) || !std::isfinite(speed)) return speed <= k_most ? velocity : Vec3{};
    return {velocity.x * (k_most / speed), 0.0f, velocity.z * (k_most / speed)};
}

std::array<gpu::WaterWave, k_water_waves> water_waves(const Vec3& velocity, double seconds, const DVec3& camera) {
    // The wind over the water (level); a calm keeps a breath of ripples.
    double wx = std::isfinite(velocity.x) ? velocity.x : 0.0;
    double wz = std::isfinite(velocity.z) ? velocity.z : 0.0;
    double speed = std::sqrt(wx * wx + wz * wz);
    if (!(speed > 1e-3)) {
        wx = 1.0;
        wz = 0.0;
        speed = 0.0;
    }
    const double angle = std::atan2(wz, wx);
    speed = std::min(speed, 40.0);
    // The longest wave: where a sea under this wind peaks (Pierson-Moskowitz,
    // 2 pi U^2 / (0.877^2 g)), at least 2 m and at most 200 m.
    const double longest = std::clamp(k_two_pi * speed * speed / (0.877 * 0.877 * k_gravity), 2.0, 200.0);
    // How rough: a calm's ripples, up to a gale's.
    const double rough = std::clamp(speed / 6.0, 0.15, 2.0);
    static constexpr double k_lengths[k_water_waves] = {1.0, 0.71, 0.5, 0.35, 0.24, 0.17, 0.11, 0.07};
    static constexpr double k_turns[k_water_waves] = {0.0, 0.55, -0.45, 1.05, -0.95, 0.3, -0.25, 1.5};
    static constexpr double k_steep[k_water_waves] = {0.05, 0.045, 0.04, 0.035, 0.03, 0.025, 0.02, 0.015};
    const double t = std::isfinite(seconds) ? seconds : 0.0;
    const double cx = std::isfinite(camera.x) ? camera.x : 0.0;
    const double cz = std::isfinite(camera.z) ? camera.z : 0.0;
    std::array<gpu::WaterWave, k_water_waves> out{};
    for (u32 i = 0; i < k_water_waves; ++i) {
        const double length = std::max(longest * k_lengths[i], 0.05);
        // As the GPU holds them (floats), so the phase below lines up with
        // what it computes from a camera anywhere.
        const double k = static_cast<float>(k_two_pi / length);
        const double dx = static_cast<float>(std::cos(angle + k_turns[i]));
        const double dz = static_cast<float>(std::sin(angle + k_turns[i]));
        const double omega = std::sqrt(k_gravity * k);
        // The phase at the camera, folded into a turn (doubles: exact far out and late on).
        const double phase = std::fmod(k * (dx * cx + dz * cz) - omega * t, k_two_pi);
        gpu::WaterWave& w = out[i];
        w.dir_x = static_cast<float>(dx);
        w.dir_z = static_cast<float>(dz);
        w.k = static_cast<float>(k);
        w.steepness = static_cast<float>(k_steep[i] * rough);
        w.phase = static_cast<float>(phase < 0.0 ? phase + k_two_pi : phase);
    }
    return out;
}

void water_shaft_beams(std::span<const gpu::WaterWave> waves, const Vec3& to_sun, float level, std::span<float> out) {
    // (As water.slang's sun_shafts: the bent sun's way down, and the two across it that its angle is counted from.)
    const float bend = 1.0f / 1.33f;
    const float up = std::clamp(to_sun.y, 0.0f, 1.0f);
    const float down = std::sqrt(1.0f - bend * bend * (1.0f - up * up));
    const Vec3 t = normalize_or_zero(Vec3{-to_sun.x * bend, -down, -to_sun.z * bend});
    const Vec3 a = normalize_or_zero(cross(t, {0.0f, 0.0f, 1.0f}));
    const Vec3 b = cross(t, a);
    for (u32 i = 0; i < k_shaft_angles; ++i) {
        const float turn = 6.2831853f * static_cast<float>(i) / static_cast<float>(k_shaft_angles);
        const Vec3 out_from = a * std::cos(turn) + b * std::sin(turn);
        for (u32 w = 0; w < k_shaft_walls.size(); ++w) {
            // Where the beam that runs down this wall at this angle came through the surface.
            const Vec3 p = out_from * k_shaft_walls[w];
            const float back = (level - p.y) / t.y;
            const float x = p.x + t.x * back, z = p.z + t.z * back;
            float sum = 0.0f;
            for (const gpu::WaterWave& wave : waves) {
                const float seen = std::clamp((6.2831853f / wave.k) / (0.08f * k_shaft_walls[w]) - 1.0f, 0.0f, 1.0f);
                if (seen > 0.0f) sum += wave.steepness * wave.k * seen * std::sin(wave.k * (wave.dir_x * x + wave.dir_z * z) + wave.phase);
            }
            out[i * k_shaft_walls.size() + w] = sum;
        }
    }
}

} // namespace giant::render
