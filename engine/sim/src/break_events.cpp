#include "giant/sim/break_events.h"

#include <algorithm>
#include <cmath>
#include <optional>

namespace giant::sim {

namespace {

bool sound(const BreakEvent& e) {
    return std::isfinite(e.at.x) && std::isfinite(e.at.y) && std::isfinite(e.at.z) && std::isfinite(e.out.x) && std::isfinite(e.out.y) &&
           std::isfinite(e.out.z) && std::isfinite(e.spread) && std::isfinite(e.area) && std::isfinite(e.size) && std::isfinite(e.impulse) &&
           std::fabs(e.at.x) < 1e12 && std::fabs(e.at.y) < 1e12 && std::fabs(e.at.z) < 1e12;
}

// How much one counts for in the middle of several.
float weight(const BreakEvent& e) {
    return std::max(e.kind == BreakKind::landed ? e.impulse : e.area, 1e-6f);
}

void join(BreakEvent& into, const BreakEvent& e) {
    const float a = weight(into), b = weight(e);
    const DVec3 way = e.at - into.at;
    const float share = b / (a + b);
    const float apart = static_cast<float>(std::sqrt(dot(way, way)));
    // (A ball round both.)
    const float reach = std::max(into.spread + share * apart, e.spread + (1.0f - share) * apart);
    into.at = into.at + way * static_cast<double>(share);
    into.spread = reach;
    // (Seams have two sides: turned the same way before they are averaged.)
    const Vec3 out = e.kind != BreakKind::landed && dot(into.out, e.out) < 0.0f ? e.out * -1.0f : e.out;
    const Vec3 sum = into.out * a + out * b;
    if (length(sum) > 1e-3f * (a + b)) into.out = normalize_or_zero(sum);
    into.area += e.area;
    into.size = std::max(into.size, e.size);
    into.impulse += e.impulse;
    into.count += e.count;
}

} // namespace

usize BreakEvents::KeyHash::operator()(const Key& k) const {
    u64 h = k.entity * 0x9E3779B97F4A7C15ull;
    for (const u64 v : {static_cast<u64>(k.x), static_cast<u64>(k.y), static_cast<u64>(k.z), static_cast<u64>(k.what)}) {
        h = (h ^ v) * 0xBF58476D1CE4E5B9ull;
        h ^= h >> 29;
    }
    return static_cast<usize>(h);
}

void BreakEvents::add(const BreakEvent& event) {
    if (!sound(event)) return;
    ++m_told;
    const auto key = [&event](double cell) {
        return Key{event.entity, static_cast<i64>(std::floor(event.at.x / cell)), static_cast<i64>(std::floor(event.at.y / cell)),
                   static_cast<i64>(std::floor(event.at.z / cell)), static_cast<u32>(event.kind) << 8 | static_cast<u32>(event.surface)};
    };
    const Key near = key(k_cell), far = key(k_far_cell);
    if (const auto it = m_near.find(near); it != m_near.end()) {
        join(m_events[it->second], event);
        return;
    }
    if (m_events.size() < k_most) {
        const u32 index = static_cast<u32>(m_events.size());
        m_near.emplace(near, index);
        m_far.try_emplace(far, index);
        m_events.push_back(event);
        return;
    }
    // Full: told with one like it in the same wide cell, or else the nearest like it.
    if (const auto it = m_far.find(far); it != m_far.end()) {
        join(m_events[it->second], event);
        return;
    }
    constexpr u32 k_searches = 2048;
    if (++m_searched > k_searches) {
        ++m_lost;
        return;
    }
    std::optional<u32> best;
    double nearest = 0.0;
    for (u32 i = 0; i < m_events.size(); ++i) {
        const BreakEvent& e = m_events[i];
        if (e.kind != event.kind || e.surface != event.surface || e.entity != event.entity) continue;
        const DVec3 way = e.at - event.at;
        const double d = dot(way, way);
        if (!best || d < nearest) {
            best = i;
            nearest = d;
        }
    }
    if (!best) {
        ++m_lost;
        return;
    }
    m_far.emplace(far, *best);
    join(m_events[*best], event);
}

void BreakEvents::clear() {
    m_events.clear();
    m_near.clear();
    m_far.clear();
    m_searched = 0;
}

} // namespace giant::sim
