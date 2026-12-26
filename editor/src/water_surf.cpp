#include "water_surf.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace giant::editor {
namespace {

u32 mix(u32 v) {
    v ^= v >> 16;
    v *= 0x7feb352du;
    v ^= v >> 15;
    v *= 0x846ca68bu;
    v ^= v >> 16;
    return v;
}
double unit(u32 seed, u32 salt) { return static_cast<double>(mix(seed ^ (salt * 0x9e3779b9u)) & 0xffffffu) / 16777216.0; }

} // namespace

void WaterSurf::update(EffectsState& effects, const Ground& ground, double level, const render::WaterBreakers& breakers,
                       const DVec3& camera, double seconds) {
    const u64 given = m_stats.given;
    m_stats = {};
    m_stats.given = given;
    const double depth = static_cast<double>(breakers.depth);
    const double height = static_cast<double>(breakers.height);
    const double spacing = static_cast<double>(breakers.spacing);
    if (!(seconds > 0.0) || !ground || !(height >= k_least) || !(spacing > 0.0) || !std::isfinite(level) ||
        !std::isfinite(camera.x) || !std::isfinite(camera.z)) {
        m_carry = 0.0;
        return;
    }
    m_carry += k_tries * std::min(seconds, 0.1);
    const u32 tries = static_cast<u32>(std::min(std::floor(m_carry), static_cast<double>(k_most_tries)));
    m_carry -= std::floor(m_carry);
    for (u32 t = 0; t < tries; ++t) {
        const u32 seed = mix(static_cast<u32>(m_count) ^ mix(static_cast<u32>(m_count >> 32) + 0x51u));
        ++m_count;
        ++m_stats.tried;
        // (Evenly over the ground: by distance they lay ten deep at the camera's feet.)
        const double r = k_reach * std::sqrt(unit(seed, 1));
        const double angle = 6.283185307179586 * unit(seed, 2);
        const double x = camera.x + r * std::cos(angle);
        const double z = camera.z + r * std::sin(angle);
        const std::optional<double> here = ground(x, z);
        if (!here) continue;
        const double water = level - *here;
        const double lands = static_cast<double>(breakers.lands);
        if (!(water > lands * depth) || !(water < (lands + k_band) * depth)) continue;
        // The bed's rise over a few metres: the way to the shore, and whether a wave stands up on it.
        const double span = 3.0;
        const std::optional<double> east = ground(x + span, z);
        const std::optional<double> west = ground(x - span, z);
        const std::optional<double> south = ground(x, z + span);
        const std::optional<double> north = ground(x, z - span);
        if (!east || !west || !south || !north) continue;
        const double rise_x = (*east - *west) / (2.0 * span);
        const double rise_z = (*south - *north) / (2.0 * span);
        const double shelving = std::sqrt(rise_x * rise_x + rise_z * rise_z);
        if (!(shelving >= k_shelving) || !(shelving <= k_steep)) continue;
        // (As the shader: no lip where the sea's triangles are too coarse for the wave, and a wave no
        // steeper than k_steepest of its length.)
        const double wavelength = spacing / shelving;
        if (!(2.2 * (0.03 * r + 0.02) / wavelength < k_coarse)) continue;
        const double stands = std::min(height, k_steepest * wavelength);
        if (!(stands >= k_least)) continue;
        // A crest here now? (Crests stand where depth / spacing + cycles is whole.)
        const double cycles = water / spacing + static_cast<double>(breakers.cycles);
        double a = cycles - std::floor(cycles);
        if (a > 0.5) a -= 1.0;
        if (!(std::abs(a) < k_crest)) continue;
        // (As the shader's breaker_room: none where the bed out to sea rises again as high, a channel's side.)
        double highest = -std::numeric_limits<double>::infinity(), last = highest;
        for (const double out : k_room) {
            const double there = ground(x - rise_x / shelving * out, z - rise_z / shelving * out).value_or(-std::numeric_limits<double>::infinity());
            highest = std::max(highest, std::min(last, there));
            last = there;
        }
        if (highest > *here - 0.5 * std::clamp(5.0 * shelving, 0.02, 0.1)) continue;
        // (As its breaker_turn: none where the bed rises steeply across the way to the shore as a whole, by the ground
        // the waves run over.)
        const auto rise = [&](double way_x, double way_z) -> std::optional<double> { // (its breaker_rise)
            const std::optional<double> ahead = ground(x + way_x * k_shore, z + way_z * k_shore), back = ground(x - way_x * k_shore, z - way_z * k_shore);
            if (!ahead && !back) return std::nullopt;
            const auto under = [&](double h) { return std::clamp(h, level - 2.5 * depth, level); };
            return (under(ahead.value_or(*here)) - under(back.value_or(*here))) / (k_shore * (ahead && back ? 2.0 : 1.0));
        };
        const std::optional<double> up = rise(rise_x / shelving, rise_z / shelving), aside = rise(-rise_z / shelving, rise_x / shelving);
        if (up && aside) {
            const double rises = std::hypot(*up, *aside);
            if (rises > 0.008 && shelving * (*up < 0.0 ? rises : std::fabs(*aside)) > k_turn * rises * rises) continue;
        }
        const float shore_x = static_cast<float>(rise_x / shelving);
        const float shore_z = static_cast<float>(rise_z / shelving);
        const float h = static_cast<float>(stands);
        // (What a lip throws up as it lands: by the root of the height it fell.)
        const float speed = std::sqrt(2.0f * 9.81f * h);
        render::ParticleBurst b;
        // (Half a thin veil of fine spray off the crest, half a handful of drops.)
        const bool drops = (seed >> 7) % 2u == 0u;
        b.count = drops ? 12 : 6;
        b.spread = 0.35f * h + 0.15f;
        // Where the lip lands: ahead of the crest by its lean and its throw, if that is still over water.
        const double on = k_lean * wavelength + k_throw * stands;
        const double ax = x + static_cast<double>(shore_x) * on;
        const double az = z + static_cast<double>(shore_z) * on;
        const std::optional<double> ahead = ground(ax, az);
        const bool wet = ahead && *ahead < level - 0.05;
        // (Born over the water, its spread with it: none under it.)
        b.position = {wet ? ax : x, level + static_cast<double>(b.spread), wet ? az : z};
        const float lean = 0.7f; // (up, and on toward the shore as the wave runs)
        const float len = std::sqrt(1.0f + lean * lean);
        b.direction = {shore_x * lean / len, 1.0f / len, shore_z * lean / len};
        b.cone_degrees = 40.0f;
        b.speed_min = 0.35f * speed;
        b.speed_max = 0.8f * speed;
        // (The veil's puffs by the wave's size.)
        b.size_scale = drops ? 1.0f : std::clamp(0.7f * h, 0.3f, 1.0f);
        b.ground = level - 0.02;
        b.seed = seed;
        if (effects.add_burst(drops ? "spray" : "surf_spray", b, EffectsState::Share::water)) {
            ++m_stats.bursts;
            ++m_stats.given;
            m_stats.spray += b.count;
        } else {
            m_stats.cut += b.count;
        }
    }
}

} // namespace giant::editor
