#include "water_falls.h"

#include <algorithm>
#include <cmath>

namespace giant::editor {

namespace {

// A well-mixed 32-bit hash (lowbias32), and 0 to 1 from one.
u32 mix(u32 x) {
    x ^= x >> 16;
    x *= 0x7feb352du;
    x ^= x >> 15;
    x *= 0x846ca68bu;
    x ^= x >> 16;
    return x;
}
float unit(u32 h) { return static_cast<float>(h >> 8) * (1.0f / 16777216.0f); }

u32 seed_of(u64 count, u32 kind) {
    return mix(mix(static_cast<u32>(count) ^ (kind * 0x9e3779b9u)) ^ static_cast<u32>(count >> 32));
}

// Owed a whole number this frame: the fraction carried, at most `most` (the rest dropped, not owed).
u32 owed(double& carry, double rate, double seconds, u32 most) {
    carry += rate * seconds;
    const double whole = std::floor(carry);
    carry -= whole;
    return static_cast<u32>(std::min(whole, static_cast<double>(most)));
}

constexpr double k_gravity = 9.81;

} // namespace

std::vector<WaterFalls::Fall> WaterFalls::find(std::span<const world::Water> water) {
    std::vector<Fall> out;
    for (usize i = 0; i < water.size(); ++i) {
        const world::Water& w = water[i];
        if (w.kind != world::WaterKind::river || !w.visible || !(w.flow > 0.0f) || w.path.size() < 2) continue;
        const std::vector<world::RiverPoint>& path = w.path;
        const usize n = path.size();
        // Whether stretch p (point p to p + 1) falls: k_fall_slope a metre along, or any drop over none.
        const auto steep = [&](usize p) {
            const double drop = static_cast<double>(path[p].level) - static_cast<double>(path[p + 1].level);
            if (!(drop > 0.0)) return false;
            const double along = std::hypot(path[p + 1].x - path[p].x, path[p + 1].z - path[p].z);
            return drop >= k_fall_slope * along;
        };
        // Downstream at point q: along the stretches beside it with any length (level, unit).
        const auto downstream = [&](usize q, float& dx, float& dz) {
            const usize from = q > 0 ? q - 1 : q, to = q + 1 < n ? q + 1 : q;
            double x = path[to].x - path[from].x, z = path[to].z - path[from].z;
            double len = std::hypot(x, z);
            if (!(len > 1e-6)) { // (both sides a hair: the whole river's way)
                x = path[n - 1].x - path[0].x;
                z = path[n - 1].z - path[0].z;
                len = std::hypot(x, z);
            }
            if (!(len > 1e-6)) {
                dx = 1.0f;
                dz = 0.0f;
                return;
            }
            dx = static_cast<float>(x / len);
            dz = static_cast<float>(z / len);
        };
        usize p = 0;
        while (p + 1 < n) {
            if (!steep(p)) {
                ++p;
                continue;
            }
            const usize top = p;
            while (p + 1 < n && steep(p)) ++p;
            const usize foot = p; // (the run's last point)
            const double drop = static_cast<double>(path[top].level) - static_cast<double>(path[foot].level);
            if (drop >= k_fall_least) {
                Fall f;
                f.water = static_cast<u32>(i);
                f.top = static_cast<u32>(top);
                f.foot = static_cast<u32>(foot);
                f.at = {path[foot].x, static_cast<double>(path[foot].level), path[foot].z};
                downstream(foot, f.dir_x, f.dir_z);
                f.drop = static_cast<float>(drop);
                f.width = std::max(path[foot].width, 0.1f);
                f.flow = w.flow;
                out.push_back(f);
            }
        }
    }
    return out;
}

void WaterFalls::update(EffectsState& effects, std::span<const world::Water> water, u64 version,
                        const DVec3& camera, double seconds) {
    if (!m_found || version != m_version) {
        std::vector<Fall> found = find(water);
        if (found.size() != m_falls.size()) { // (else each keeps its carry: the same falls, moved a little)
            m_mist_carry.assign(found.size(), 0.0);
            m_spray_carry.assign(found.size(), 0.0);
        }
        m_falls = std::move(found);
        m_version = version;
        m_found = true;
    }
    m_stats = {};
    m_stats.falls = static_cast<u32>(m_falls.size());
    if (!(seconds > 0.0) || !std::isfinite(seconds)) return;
    for (usize k = 0; k < m_falls.size(); ++k) {
        const Fall& f = m_falls[k];
        const double dx = f.at.x - camera.x, dy = f.at.y - camera.y, dz = f.at.z - camera.z;
        const double distance = std::sqrt(dx * dx + dy * dy + dz * dz);
        if (!(distance <= k_reach)) {
            m_mist_carry[k] = 0.0;
            m_spray_carry[k] = 0.0;
            continue;
        }
        ++m_stats.near;
        const double share = std::clamp(k_full_near / std::max(distance, 1.0), k_least_share, 1.0);
        const double power = static_cast<double>(f.power());
        const double fall_speed = std::sqrt(2.0 * k_gravity * static_cast<double>(f.drop)); // (at its foot)
        const double half = 0.5 * static_cast<double>(f.width);
        const double side_x = -static_cast<double>(f.dir_z), side_z = static_cast<double>(f.dir_x);
        // A point across the foot, up to `ahead` metres downstream of it (from a seed).
        const auto across = [&](u32 seed, double ahead, double up) {
            const double s = (2.0 * static_cast<double>(unit(mix(seed ^ 0x61u))) - 1.0) * half;
            const double a = ahead * static_cast<double>(unit(mix(seed ^ 0x62u)));
            return DVec3{f.at.x + side_x * s + static_cast<double>(f.dir_x) * a, f.at.y + up,
                         f.at.z + side_z * s + static_cast<double>(f.dir_z) * a};
        };

        // Mist: rising slowly off the foot and drifting downstream, on the wind.
        const float size = std::min(
            k_mist_size_from + k_mist_size_per * static_cast<float>(std::sqrt(static_cast<double>(f.drop * f.width))),
            k_mist_size_most);
        const u32 mists = owed(m_mist_carry[k], std::min(k_mist_per_power * power, k_mist_most) * share, seconds,
                               k_most_bursts);
        for (u32 m = 0; m < mists; ++m) {
            const u32 seed = seed_of(m_count++, 7);
            render::ParticleBurst b;
            b.count = 1;
            b.position = across(seed, half + 0.1 * static_cast<double>(f.drop), 0.3 * static_cast<double>(size));
            b.spread = 0.25f * size;
            b.direction = {0.0f, 1.0f, 0.0f};
            b.cone_degrees = 70.0f;
            b.speed_min = static_cast<float>(std::min(0.05 * fall_speed, 3.0));
            b.speed_max = static_cast<float>(std::min(0.15 * fall_speed, 8.0));
            const float drift = std::min(0.3f * f.flow, 3.0f);
            b.velocity = {f.dir_x * drift, 0.0f, f.dir_z * drift};
            b.size_scale = static_cast<float>(size / std::sqrt(share)); // (fewer far off: each bigger)
            b.seed = seed;
            if (effects.add_burst("mist", b)) {
                m_stats.mist += b.count;
            } else {
                m_stats.cut += b.count;
            }
        }

        // Spray: drops thrown up and out downstream, falling back onto the water.
        if (distance > k_spray_reach) {
            m_spray_carry[k] = 0.0;
            continue;
        }
        const u32 sprays = owed(m_spray_carry[k], std::min(k_spray_per_power * power, k_spray_most) * share,
                                seconds, k_most_bursts);
        const float speed = static_cast<float>(std::min(0.3 * fall_speed, 20.0));
        for (u32 m = 0; m < sprays; ++m) {
            const u32 seed = seed_of(m_count++, 8);
            render::ParticleBurst b;
            b.count = 3;
            b.position = across(seed, 0.25 * half, 0.1);
            b.spread = std::min(0.1f * f.width, 1.0f);
            const float lean = 0.6f; // (up, and out downstream)
            const float len = std::sqrt(1.0f + lean * lean);
            b.direction = {f.dir_x * lean / len, 1.0f / len, f.dir_z * lean / len};
            b.cone_degrees = 35.0f;
            b.speed_min = 0.6f * speed;
            b.speed_max = speed;
            b.size_scale = std::min(1.0f + 0.05f * f.drop, 3.0f);
            b.ground = f.at.y - 0.02; // (they end on the water)
            b.seed = seed;
            if (effects.add_burst("spray", b)) {
                m_stats.spray += b.count;
            } else {
                m_stats.cut += b.count;
            }
        }
    }
}

} // namespace giant::editor
