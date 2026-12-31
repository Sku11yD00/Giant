#include "water_movers.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <optional>

namespace giant::editor {

namespace {

constexpr u64 k_character_key = u64{1} << 63;

u64 key_of(const sim::InWater& w) { return w.character != sim::k_no_character ? k_character_key | w.character : static_cast<u64>(w.body); }

std::optional<world::WakeSource> source_of(const sim::PhysicsWorld& physics, const sim::InWater& w) {
    world::WakeSource out;
    out.key = key_of(w);
    if (w.character != sim::k_no_character) {
        const std::optional<sim::CharacterState> s = physics.character_state(w.character);
        const std::optional<sim::CharacterDesc> d = physics.character_desc(w.character);
        if (!s || !d || !(d->height > 0.0f) || d->height > WaterMovers::k_tallest) return std::nullopt;
        const float over = static_cast<float>(w.level - s->position.y); // the water over its feet
        out.x = s->position.x;
        out.z = s->position.z;
        out.half_along = out.half_across = d->radius;
        out.depth = std::min(over, d->height);
        out.under = std::max(over - d->height, 0.0f);
        if (s->swimming) {
            // Lying along its way through the water, near the surface.
            const float speed = std::hypot(s->velocity.x, s->velocity.z);
            if (speed > 0.2f) {
                out.yaw = std::atan2(s->velocity.x, s->velocity.z);
                out.half_along = std::max(0.45f * d->height * std::min(speed, 1.0f), d->radius);
                out.depth = std::min(out.depth, 1.5f * d->radius);
            }
        }
        return out;
    }
    const std::optional<sim::BodyState> s = physics.state(w.body);
    const std::optional<sim::LocalBounds> b = physics.local_bounds(w.body);
    if (!s || !b) return std::nullopt;
    const Quat r = normalize(s->rotation);
    const Vec3 half = (b->max - b->min) * 0.5f;
    const Vec3 middle = rotate(r, (b->min + b->max) * 0.5f);
    // Its three half sides as they lie: the one most up is its height, the others the oval it is from above.
    std::array<Vec3, 3> sides = {rotate(r, Vec3{half.x, 0.0f, 0.0f}), rotate(r, Vec3{0.0f, half.y, 0.0f}), rotate(r, Vec3{0.0f, 0.0f, half.z})};
    const float reach_y = std::fabs(sides[0].y) + std::fabs(sides[1].y) + std::fabs(sides[2].y);
    std::sort(sides.begin(), sides.end(), [](const Vec3& p, const Vec3& q) {
        return std::fabs(p.y) * length(q) < std::fabs(q.y) * length(p);
    });
    const auto level_reach = [](const Vec3& v) { return std::hypot(v.x, v.z); };
    if (level_reach(sides[1]) > level_reach(sides[0])) std::swap(sides[0], sides[1]);
    // (Leaning, its height's side reaches out over the water as well.)
    out.half_along = std::hypot(level_reach(sides[0]), level_reach(sides[2]));
    out.half_across = std::max(level_reach(sides[1]), 0.01f);
    out.yaw = std::atan2(sides[0].x, sides[0].z);
    out.x = s->position.x + static_cast<double>(middle.x);
    out.z = s->position.z + static_cast<double>(middle.z);
    const double centre = s->position.y + static_cast<double>(middle.y);
    out.depth = static_cast<float>(std::min(w.level - (centre - static_cast<double>(reach_y)), 2.0 * static_cast<double>(reach_y)));
    out.under = static_cast<float>(std::max(w.level - (centre + static_cast<double>(reach_y)), 0.0));
    return out;
}

} // namespace

void WaterMovers::after_step(const sim::PhysicsWorld& physics, u32 steps) {
    if (steps == 0) return;
    m_steps = std::min(m_steps + steps, 1000u);
    m_list.assign(physics.in_water().begin(), physics.in_water().end());
    // (One in several of the call's steps: as it was in the last of them.)
    std::stable_sort(m_list.begin(), m_list.end(), [](const sim::InWater& a, const sim::InWater& b) { return key_of(a) < key_of(b); });
    m_next.clear();
    for (usize i = 0; i < m_list.size() && m_next.size() < k_most; ++i) {
        if (i + 1 < m_list.size() && key_of(m_list[i + 1]) == key_of(m_list[i])) continue;
        const std::optional<world::WakeSource> s = source_of(physics, m_list[i]);
        if (s && s->depth > 0.0f) m_next.push_back(*s);
    }
    // One gone to sleep in the water is not listed but still in it, as it was.
    const usize listed = m_next.size();
    for (const world::WakeSource& was : m_sources) {
        if (m_next.size() >= k_most || (was.key & k_character_key) != 0) continue;
        const auto at = std::lower_bound(m_next.begin(), m_next.begin() + static_cast<std::ptrdiff_t>(listed), was.key,
                                         [](const world::WakeSource& s, u64 key) { return s.key < key; });
        if (at != m_next.begin() + static_cast<std::ptrdiff_t>(listed) && at->key == was.key) continue;
        const std::optional<sim::BodyState> s = physics.state(static_cast<sim::BodyId>(was.key));
        if (s && !s->active) m_next.push_back(was);
    }
    std::sort(m_next.begin(), m_next.end(), [](const world::WakeSource& a, const world::WakeSource& b) { return a.key < b.key; });
    m_sources.swap(m_next);
}

void WaterMovers::clear() {
    m_sources.clear();
    m_steps = 0;
    ++m_starts;
}

u32 WaterMovers::take_steps() {
    const u32 steps = m_steps;
    m_steps = 0;
    return steps;
}

void WaterMovers::current(const sim::PhysicsWorld& physics, double x, double z, float& flow_x, float& flow_z) const {
    double best = 60.0 * 60.0;
    double at_x = x, at_z = z;
    for (const world::WakeSource& s : m_sources) {
        const double off = (s.x - x) * (s.x - x) + (s.z - z) * (s.z - z);
        if (off < best) {
            best = off;
            at_x = s.x;
            at_z = s.z;
        }
    }
    const std::optional<world::WaterHere> here = physics.water_at(at_x, at_z);
    flow_x = here ? here->flow_x : 0.0f;
    flow_z = here ? here->flow_z : 0.0f;
}

} // namespace giant::editor
