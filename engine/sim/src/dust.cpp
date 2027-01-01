#include "giant/sim/dust.h"

#include <algorithm>
#include <cmath>

namespace giant::sim {

namespace {

bool finite(const DVec3& v) { return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z); }

// What is left of a puff to see: its density now over the rest of its life.
float strength(const DustPuff& p) {
    return p.density * p.radius * std::max(0.0f, 1.0f - p.age / std::max(p.life, 1e-3f));
}

// Density times radius of a puff swelled by others at most: what one collapse throws up (through its
// middle that hides four parts in five; twice it would hide all).
constexpr float k_most_merged = 1.5f;
// A wood going down (a crowd): so many thin puffs of earth in the last second or so. Counted up to three times
// that, so a tree felled two seconds after it has its own dust again.
constexpr float k_crowd = 24.0f;
constexpr float k_most_crowd_count = 3.0f * k_crowd;
constexpr float k_crowd_seconds = 1.5f;
// Thin: density times radius under this (a tree's; a crater's or a building's is over it).
constexpr float k_thin = 1.0f;
// Density times radius of a crowd's cloud at most: one looks through several at once.
constexpr float k_most_crowd = 0.25f;
// A crowd's cloud takes in what comes within this many times its radius of the cloud's middle, and grows to
// that many times it at most by it, by this much a step.
constexpr float k_crowd_reach = 6.0f;
constexpr float k_crowd_swell = 1.25f;
constexpr float k_crowd_age = 0.4f; // (for this share of the cloud's life)
constexpr float k_crowd_apart = 3.0f; // (leaves fly from this many times the radius off the middle)

} // namespace

void Dust::emit(const DVec3& at, float radius, float density, const Vec3& color, DustSource source, float raised) {
    if (!finite(at) || !std::isfinite(radius) || !std::isfinite(density) || radius <= 0.0f || density <= 0.0f) return;
    if (m_settings.max_puffs == 0) return;
    if (m_emits >= m_settings.emits_per_step) {
        ++m_dropped;
        return;
    }
    ++m_emits;
    radius = std::min(radius, m_settings.max_radius);
    density = std::min(density, 10.0f);
    const Vec3 c{std::clamp(color.x, 0.0f, 1.0f), std::clamp(color.y, 0.0f, 1.0f), std::clamp(color.z, 0.0f, 1.0f)};
    // An event: a new puff (not one dropped), or a tree landing well off the middle of the crowd's cloud it goes
    // into (its leaves fly all the same).
    const auto record = [&] {
        if (m_events.size() < k_max_dust_events) {
            const float lift = std::isfinite(raised) ? std::clamp(raised, 0.0f, 1000.0f) : 0.0f;
            m_events.push_back({at - DVec3{0.0, static_cast<double>(lift), 0.0}, radius, source});
        } else {
            ++m_events_dropped;
        }
    };
    // Inside a young puff: it swells to take this one in. In a crowd it goes into the nearest thin one about it,
    // which swells no further than a part of the wood: a puff for each of a thousand trees was a wall. A crater's
    // or a building's keeps out of both: its dust is its own.
    const bool thin = source != DustSource::rubble && density * radius < k_thin;
    const bool crowd = thin && m_crowd >= k_crowd;
    if (thin) m_crowd = std::min(m_crowd + 1.0f, k_most_crowd_count);
    DustPuff* into = nullptr;
    double into_dist = 0.0;
    for (DustPuff& p : m_puffs) {
        if (crowd ? !p.thin : p.crowd) continue;
        if (p.age > (crowd ? std::max(m_settings.merge_age, k_crowd_age * p.life) : m_settings.merge_age)) continue;
        const DVec3 d = at - p.position;
        const double dist = std::sqrt(dot(d, d));
        if (dist > static_cast<double>(crowd ? std::max(p.radius, (k_crowd_reach - 1.0f) * radius) : p.radius)) continue;
        if (into != nullptr && dist >= into_dist) continue;
        into = &p;
        into_dist = dist;
        if (!crowd) break; // (the first)
    }
    if (into != nullptr) {
        DustPuff& p = *into;
        p.crowd = p.crowd || crowd;
        float reach = std::max(p.radius, static_cast<float>(into_dist) + radius);
        if (crowd) reach = std::max(p.radius, std::min({reach, k_crowd_reach * radius, k_crowd_swell * p.step_radius}));
        reach = std::min(m_settings.max_radius, reach);
        // As much dust as both, spread over the bigger ball (by its cross-section).
        const float r2 = reach * reach;
        const float dust = p.density * p.radius * p.radius + density * radius * radius;
        // (No thicker than one collapse's, though: a building of many parts coming down throws up a puff
        // for each, and they are one cloud, not a wall. What the puff had is spread over the bigger ball.)
        const float own = p.density * p.radius * p.radius / r2;
        const float most = crowd ? std::max(k_most_crowd, density * radius * radius / reach) : k_most_merged;
        p.density = std::min(10.0f, std::clamp(dust / r2, own, std::max(own, most / reach)));
        p.radius = reach;
        // Its growth goes on from here: as if it had started as big as
        // this needs at its age (not grown again on top of it).
        const float t = std::clamp(p.age / std::max(p.life, 1e-3f), 0.0f, 1.0f);
        p.start_radius = reach / (1.0f + m_settings.grow * std::sqrt(t));
        const float spread = p.start_radius / reach;
        p.start_density = p.density / std::max(spread * spread, 1e-6f);
        p.life = std::max(p.life, std::clamp(6.0f + reach, 8.0f, 30.0f));
        ++m_merged;
        if (crowd && source == DustSource::tree && into_dist > static_cast<double>(k_crowd_apart * radius)) record();
        return;
    }
    DustPuff p;
    p.position = at;
    p.radius = radius;
    p.density = density;
    p.color = c;
    p.life = std::clamp(6.0f + radius, 8.0f, 30.0f);
    p.start_radius = radius;
    p.start_density = density;
    p.step_radius = radius;
    p.thin = thin;
    if (m_puffs.size() < m_settings.max_puffs) {
        m_puffs.push_back(p);
        ++m_emitted;
        record();
        return;
    }
    // Full: the faintest gives way, if fainter than this one.
    auto weakest = std::min_element(m_puffs.begin(), m_puffs.end(),
                                    [](const DustPuff& a, const DustPuff& b) { return strength(a) < strength(b); });
    if (strength(*weakest) >= strength(p)) {
        ++m_dropped;
        return;
    }
    *weakest = p;
    ++m_emitted;
    record();
}

void Dust::step(float seconds, const Vec3& wind) {
    m_emits = 0;
    if (!std::isfinite(seconds) || seconds <= 0.0f) return;
    m_crowd *= std::exp(-seconds / k_crowd_seconds);
    const Vec3 w{std::isfinite(wind.x) ? wind.x : 0.0f, 0.0f, std::isfinite(wind.z) ? wind.z : 0.0f};
    const DVec3 move{static_cast<double>(w.x * m_settings.drift * seconds),
                     static_cast<double>(m_settings.rise * seconds),
                     static_cast<double>(w.z * m_settings.drift * seconds)};
    for (DustPuff& p : m_puffs) {
        p.age += seconds;
        p.position = p.position + move;
        const float t = std::clamp(p.age / std::max(p.life, 1e-3f), 0.0f, 1.0f);
        // Grows fast at first, then slower; thins as it spreads (the dust
        // across it kept), and fades away over the last 40% of its life.
        const float grown = std::min(m_settings.max_radius, p.start_radius * (1.0f + m_settings.grow * std::sqrt(t)));
        p.radius = std::max(p.radius, grown);
        p.step_radius = p.radius;
        const float spread = p.start_radius / p.radius;
        const float fade = t < 0.6f ? 1.0f : std::max(0.0f, 1.0f - (t - 0.6f) / 0.4f);
        p.density = p.start_density * spread * spread * fade;
    }
    std::erase_if(m_puffs, [](const DustPuff& p) { return p.age >= p.life; });
}

void Dust::clear() {
    m_puffs.clear();
    m_events.clear();
    m_emits = 0;
    m_crowd = 0.0f;
}

void Dust::nearest(const DVec3& camera, u32 count, std::vector<DustPuff>& out) const {
    out.clear();
    if (count == 0 || m_puffs.empty()) return;
    std::vector<std::pair<double, u32>>& by = m_by; // kept: no allocation a frame
    by.clear();
    for (u32 i = 0; i < m_puffs.size(); ++i) {
        const DVec3 d = m_puffs[i].position - camera;
        by.push_back({std::max(0.0, std::sqrt(dot(d, d)) - static_cast<double>(m_puffs[i].radius)), i});
    }
    const usize n = std::min<usize>(count, by.size());
    std::partial_sort(by.begin(), by.begin() + static_cast<std::ptrdiff_t>(n), by.end());
    out.reserve(n);
    for (usize k = 0; k < n; ++k) out.push_back(m_puffs[by[k].second]);
}

DustStats Dust::stats() const {
    DustStats s;
    s.puffs = static_cast<u32>(m_puffs.size());
    s.emitted = m_emitted;
    s.merged = m_merged;
    s.dropped = m_dropped;
    s.events_dropped = m_events_dropped;
    return s;
}

} // namespace giant::sim
