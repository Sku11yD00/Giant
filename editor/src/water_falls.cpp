#include "water_falls.h"

#include "water_meshes.h"

#include <algorithm>
#include <cmath>
#include <limits>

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
    if (!(carry >= 0.0)) carry = 0.0; // (a rate gone wrong: none owed)
    const double whole = std::floor(carry);
    carry -= whole;
    return static_cast<u32>(std::min(whole, static_cast<double>(most)));
}

constexpr double k_gravity = 9.81;

} // namespace

void WaterFalls::set_settings(const Settings& settings) {
    m_settings = settings;
    m_settings.amount = std::isfinite(settings.amount) ? std::clamp(settings.amount, 0.0f, 4.0f) : 1.0f;
}

std::vector<WaterFalls::Fall> WaterFalls::find(std::span<const world::Water> water) {
    std::vector<Fall> out;
    // (Falls as the rivers are drawn: none under the sea.)
    const std::optional<std::vector<world::Water>> met = WaterMeshes::meet_still(water);
    if (met) water = *met;
    for (usize i = 0; i < water.size(); ++i) {
        const world::Water& w = water[i];
        if (w.kind != world::WaterKind::river || !w.visible || !(w.flow > 0.0f) || w.path.size() < 2) continue;
        const std::vector<world::RiverPoint>& path = w.path;
        const usize n = path.size();
        const auto along = [&](usize p) { return std::hypot(path[p + 1].x - path[p].x, path[p + 1].z - path[p].z); };
        const auto drop_of = [&](usize p) {
            return static_cast<double>(path[p].level) - static_cast<double>(path[p + 1].level);
        };
        // Where each fall's sheet comes down (WaterMeshes::fall_sheets: thrown off its lips, running
        // down the rock between): a fall of its own wherever it lands after k_fall_least or more of
        // drop (a shorter landing's drop goes on to the next), and at its end what is left.
        for (const WaterMeshes::FallSheet& sheet : WaterMeshes::fall_sheets(water, w)) {
            if (sheet.rows.size() < 2) continue;
            double from = sheet.rows.front().y;
            usize from_point = sheet.top;
            bool any = false;
            for (usize k = 1; k < sheet.rows.size(); ++k) {
                const WaterMeshes::FallRow& r = sheet.rows[k];
                const bool last = k + 1 == sheet.rows.size();
                if (!last) {
                    // Part way down: only where it comes down out of the air on to water running
                    // gently enough to be a foot (steeper, it is the same fall going on down the rock).
                    if (!(sheet.rows[k - 1].air && !r.air) || r.stretch + 1 >= n) continue;
                    const double run = along(r.stretch);
                    if (!(run > 1e-6) || drop_of(r.stretch) / run > k_fall_foot_slope) continue;
                }
                const double drop = from - r.y;
                if (!(drop >= k_fall_least) && !(last && !any)) continue;
                if (!(drop > 0.0)) continue;
                Fall f;
                f.water = static_cast<u32>(i);
                const usize top = std::min(from_point, n - 2);
                f.top = static_cast<u32>(top);
                // (Its foot: the path point at or after where it lands, within the fall's own.)
                const usize under = std::min(r.stretch, n - 2);
                f.foot = static_cast<u32>(std::clamp(std::min(under + 1, sheet.foot), top + 1, n - 1));
                f.at = {r.x, r.y, r.z};
                f.dir_x = static_cast<float>(r.tx);
                f.dir_z = static_cast<float>(r.tz);
                f.drop = static_cast<float>(drop);
                f.width = std::max(static_cast<float>(2.0 * r.half), 0.1f);
                f.flow = w.flow;
                // (How far it flew: from the last rock it ran on.)
                double left = sheet.rows.front().along;
                for (usize j = 0; j < k; ++j)
                    if (!sheet.rows[j].air) left = sheet.rows[j].along;
                f.thrown = static_cast<float>(std::max(r.along - left, 0.0));
                f.shortest = along(f.top);
                for (usize q = f.top; q < f.foot; ++q) f.shortest = std::min(f.shortest, along(q));
                // Where its spray falls back: the lowest water within two widths downstream of where it lands.
                f.land = f.at.y;
                const double limit = 2.0 * static_cast<double>(f.width);
                double gone = 0.0;
                for (usize q = under; q + 1 < n; ++q) {
                    // (Its first stretch: what is left of it past the landing.)
                    const double share = q == under ? 1.0 - std::clamp(r.part, 0.0, 1.0) : 1.0;
                    const double a = along(q) * share;
                    const double falls_by = std::max(drop_of(q), 0.0) * share;
                    const double level = static_cast<double>(path[q + 1].level) + falls_by;
                    if (gone + a >= limit) { // (the level part way along this stretch)
                        const double t = a > 1e-9 ? (limit - gone) / a : 1.0;
                        f.land = std::min(f.land, std::min(level, f.at.y) - t * falls_by);
                        break;
                    }
                    gone += a;
                    f.land = std::min(f.land, static_cast<double>(path[q + 1].level));
                }
                f.land -= 0.02;
                out.push_back(f);
                any = true;
                from = r.y;
                from_point = under;
            }
        }
    }
    return out;
}

void WaterFalls::update(EffectsState& effects, std::span<const world::Water> water, u64 version,
                        const DVec3& camera, double seconds, const RiverFlow& running) {
    if (!m_found || version != m_version) {
        std::vector<Fall> found = find(water);
        if (found.size() != m_falls.size()) { // (else each keeps its carry: the same falls, moved a little)
            m_mist_carry.assign(found.size(), 0.0);
            m_spray_carry.assign(found.size(), 0.0);
            m_splash_carry.assign(found.size(), 0.0);
        }
        m_falls = std::move(found);
        m_version = version;
        m_found = true;
    }
    m_stats = {};
    m_stats.falls = static_cast<u32>(m_falls.size());
    if (!m_settings.on || !(m_settings.amount > 0.0f) || !(seconds > 0.0) || !std::isfinite(seconds)) return;
    // The near ones, nearest first (a far one never takes the budget a near one wanted).
    m_order.clear();
    const double reach2 = k_reach * k_reach;
    for (usize k = 0; k < m_falls.size(); ++k) {
        const Fall& f = m_falls[k];
        const double dx = f.at.x - camera.x, dy = f.at.y - camera.y, dz = f.at.z - camera.z;
        const double d2 = dx * dx + dy * dy + dz * dz;
        if (d2 <= reach2) {
            m_order.emplace_back(std::sqrt(d2), static_cast<u32>(k));
        } else {
            m_mist_carry[k] = 0.0;
            m_spray_carry[k] = 0.0;
            m_splash_carry[k] = 0.0;
        }
    }
    std::sort(m_order.begin(), m_order.end());
    const double amount = static_cast<double>(m_settings.amount);
    for (const auto& [distance, k] : m_order) {
        const Fall& f = m_falls[k];
        // A river RiverBelow runs: what still comes down, and its step at the window's side no fall.
        double flowing = 1.0;
        if (!running.river.empty() && f.water < water.size() && water[f.water].name == running.river) {
            if (f.shortest < k_step_least) continue;
            const double got = running.share ? running.share(f.foot) : 1.0;
            flowing = std::isfinite(got) ? std::clamp(got, 0.0, 1.0) : 1.0;
        }
        ++m_stats.near;
        const double share = std::clamp(k_full_near / std::max(distance, 1.0), k_least_share, 1.0);
        const double power = static_cast<double>(f.power()) * flowing;
        const double fall_speed = std::sqrt(2.0 * k_gravity * static_cast<double>(f.drop)); // (at its foot)
        const double half = 0.5 * static_cast<double>(f.width);
        const double side_x = -static_cast<double>(f.dir_z), side_z = static_cast<double>(f.dir_x);
        // A point across the foot, up to `ahead` metres downstream of it and `up` over it (from a seed).
        const auto across = [&](u32 seed, double ahead, double up) {
            const double s = (2.0 * static_cast<double>(unit(mix(seed ^ 0x61u))) - 1.0) * half;
            const double a = ahead * static_cast<double>(unit(mix(seed ^ 0x62u)));
            const double h = up * static_cast<double>(unit(mix(seed ^ 0x63u)));
            return DVec3{f.at.x + side_x * s + static_cast<double>(f.dir_x) * a, f.at.y + h,
                         f.at.z + side_z * s + static_cast<double>(f.dir_z) * a};
        };

        // Mist: rising slowly off the foot and drifting downstream, on the wind; as thick as its foot is big.
        const float size = std::min(
            k_mist_size_from + k_mist_size_per * static_cast<float>(std::sqrt(static_cast<double>(f.drop * f.width))),
            k_mist_size_most);
        const double ahead = half + 0.25 * static_cast<double>(f.drop); // (a big fall's cloud rolls well out over its pool)
        // (The cloud is wider than the fall and hides its foot: born out past both sides by k_mist_wide of a
        // puff, and back over the foot, where the sheet comes down.)
        const double wide = k_mist_wide * static_cast<double>(size);
        // (Back no further than the sheet was thrown clear of the rock: none born inside the cliff.)
        const double back = std::min(wide, std::max(static_cast<double>(f.thrown), 0.0));
        const double ground = (static_cast<double>(f.width) + 2.0 * wide) * (ahead + back + static_cast<double>(size)); // (its cloud's)
        const double puff = 7.07 * static_cast<double>(size * size); // (one puff's, 3 sizes across on average)
        const double thick = k_mist_layers * ground / puff / k_mist_life; // (a second, to keep that many)
        // (`amount` past 1 thickens it only up to the most its foot holds.)
        const double mist_rate =
            std::min({k_mist_per_power * power * amount, thick * std::min(amount, 1.0), k_mist_most}) * share;
        const u32 mists = owed(m_mist_carry[k], mist_rate, seconds, k_most_bursts);
        for (u32 m = 0; m < mists; ++m) {
            const u32 seed = seed_of(m_count++, 7);
            render::ParticleBurst b;
            b.count = 1;
            {
                // (Evenly over all of it: across its width and `wide` past each side, from `back` behind where
                // it lands to `ahead` on.)
                const double s = (2.0 * static_cast<double>(unit(mix(seed ^ 0x61u))) - 1.0) * (half + wide);
                const double a = -back + (ahead + back) * static_cast<double>(unit(mix(seed ^ 0x62u)));
                const double h = (0.3 * static_cast<double>(size) + k_mist_climb * static_cast<double>(f.drop)) *
                                 static_cast<double>(unit(mix(seed ^ 0x63u)));
                b.position = DVec3{f.at.x + side_x * s + static_cast<double>(f.dir_x) * a, f.at.y + h,
                                   f.at.z + side_z * s + static_cast<double>(f.dir_z) * a};
            }
            b.spread = 0.25f * size;
            b.direction = {0.0f, 1.0f, 0.0f};
            b.cone_degrees = 70.0f;
            b.speed_min = static_cast<float>(std::min(0.05 * fall_speed, 3.0));
            b.speed_max = static_cast<float>(std::min(0.15 * fall_speed, 8.0));
            const float drift = std::min(0.3f * f.flow, 3.0f);
            b.velocity = {f.dir_x * drift, 0.0f, f.dir_z * drift};
            b.size_scale = static_cast<float>(size / std::sqrt(share)); // (fewer far off: each bigger)
            b.seed = seed;
            if (effects.add_burst("mist", b, EffectsState::Share::water)) {
                m_stats.mist += b.count;
            } else {
                m_stats.cut += b.count;
            }
        }

        // Spray: drops thrown up and out downstream, falling back onto the water.
        if (distance > k_spray_reach) {
            m_spray_carry[k] = 0.0;
            m_splash_carry[k] = 0.0;
            continue;
        }
        // Splash: the white water churned up where it lands, in thick billows all along its foot (the drops
        // alone, a few centimetres each, left a big fall's foot a thin flat strip).
        // (Along its foot by its width and the root of its drop, a trickle less, and never thicker than
        // k_splash_layers billows over the foot's water: the overdraw of standing in it bounded, as the mist's.)
        const double churn_speed = std::min(0.25 * fall_speed, 10.0);
        const float churn = static_cast<float>(churn_speed);
        const float billow = std::min(0.6f + 0.08f * static_cast<float>(std::sqrt(static_cast<double>(f.drop * f.width))), 3.0f);
        const double foot_ground = static_cast<double>(f.width) * (0.4 * half + 0.1 * static_cast<double>(f.drop) + billow);
        const double billow_area = 3.7 * static_cast<double>(billow * billow); // (its look 0.6 to 3 across: size squared over its life)
        const double splash_thick = k_splash_layers * foot_ground / billow_area / k_splash_life;
        const double splash_rate =
            std::min(k_splash_per_width * static_cast<double>(f.width) * std::sqrt(std::max(static_cast<double>(f.drop), 1.0)) *
                         std::min(static_cast<double>(f.flow) * flowing, 1.0) * amount,
                     splash_thick * std::min(amount, 1.0)) *
            share / 2.0; // (bursts of two)
        const u32 splashes = owed(m_splash_carry[k], splash_rate, seconds, k_most_bursts);
        for (u32 m = 0; m < splashes; ++m) {
            const u32 seed = seed_of(m_count++, 9);
            render::ParticleBurst b;
            b.count = 2;
            b.spread = 0.3f * billow;
            // (Born over the pool, its spread with it: none under the water.)
            b.position = across(seed, 0.4 * half + 0.1 * static_cast<double>(f.drop), 0.3 * static_cast<double>(billow));
            b.position.y += static_cast<double>(b.spread);
            const float lean = 0.4f; // (up, and rolling out downstream)
            const float len = std::sqrt(1.0f + lean * lean);
            b.direction = {f.dir_x * lean / len, 1.0f / len, f.dir_z * lean / len};
            b.cone_degrees = 55.0f;
            b.speed_min = 0.4f * churn;
            b.speed_max = churn;
            b.size_scale = static_cast<float>(billow / std::sqrt(share));
            b.ground = f.at.y - 0.02; // (its own pool: the spray's landing, two widths on, may lie metres lower)
            b.seed = seed;
            if (effects.add_burst("splash", b, EffectsState::Share::water)) {
                m_stats.splash += b.count;
            } else {
                m_stats.cut += b.count;
            }
        }
        const u32 sprays = owed(m_spray_carry[k], std::min(k_spray_per_power * power, k_spray_most) * amount * share,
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
            b.ground = f.land; // (they end on the water)
            b.seed = seed;
            if (effects.add_burst("spray", b, EffectsState::Share::water)) {
                m_stats.spray += b.count;
            } else {
                m_stats.cut += b.count;
            }
        }
    }
}

} // namespace giant::editor
