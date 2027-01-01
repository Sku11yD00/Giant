#include "water_movers.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <optional>

namespace giant::editor {

namespace {

constexpr u64 k_character_key = u64{1} << 63; // (a character's id is another's body's)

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
        out.depth = over;
        out.under = std::max(over - d->height, 0.0f);
        out.fall = s->on_ground ? 0.0f : std::max(-s->velocity.y, 0.0f); // (one that walks in falls down no bank)
        if (s->swimming) {
            // The faster it goes through the water (not carried by it), the more it lies along its way.
            const std::optional<world::WaterHere> here = physics.water_at(s->position.x, s->position.z);
            const float way_x = s->velocity.x - (here ? here->flow_x : 0.0f), way_z = s->velocity.z - (here ? here->flow_z : 0.0f);
            const float speed = std::hypot(way_x, way_z);
            const float lying = std::clamp(speed / 0.8f, 0.0f, 1.0f);
            if (lying > 0.0f) out.yaw = std::atan2(way_x, way_z);
            out.half_along = std::max(0.45f * d->height * lying, d->radius);
            out.depth += lying * (std::min(out.under + 1.5f * d->radius, over) - over);
        }
        return out;
    }
    const std::optional<sim::BodyState> s = physics.state(w.body);
    const std::optional<sim::LocalBounds> b = physics.local_bounds(w.body);
    if (!s || !b) return std::nullopt;
    const Quat r = normalize(s->rotation);
    const Vec3 half = (b->max - b->min) * 0.5f;
    const Vec3 middle = rotate(r, (b->min + b->max) * 0.5f);
    // Its half sides as they lie. (Three alike: a ball, or a cube, which is near enough one, the same whichever
    // way it is turned: a ball turning in place moves no water.)
    const float least = std::min({half.x, half.y, half.z}), most = std::max({half.x, half.y, half.z});
    const bool round = most - least < 0.03f * most;
    const Quat as_lies = round ? Quat{} : r;
    const std::array<Vec3, 3> sides = {rotate(as_lies, Vec3{half.x, 0.0f, 0.0f}), rotate(as_lies, Vec3{0.0f, half.y, 0.0f}),
                                       rotate(as_lies, Vec3{0.0f, 0.0f, half.z})};
    const float reach_y = std::fabs(sides[0].y) + std::fabs(sides[1].y) + std::fabs(sides[2].y);
    // From above, the oval of all three together: its square's long and short ways (lying level, its own sides).
    float xx = 0.0f, xz = 0.0f, zz = 0.0f;
    for (const Vec3& v : sides) {
        xx += v.x * v.x;
        xz += v.x * v.z;
        zz += v.z * v.z;
    }
    const float mean = 0.5f * (xx + zz), apart = std::hypot(0.5f * (zz - xx), xz);
    out.half_along = std::max(std::sqrt(mean + apart), 0.01f);
    out.half_across = std::max(std::sqrt(std::max(mean - apart, 0.0f)), 0.01f);
    out.yaw = 0.5f * std::atan2(xz, 0.5f * (zz - xx));
    out.x = s->position.x + static_cast<double>(middle.x);
    out.z = s->position.z + static_cast<double>(middle.z);
    const double centre = s->position.y + static_cast<double>(middle.y);
    out.depth = static_cast<float>(w.level - (centre - static_cast<double>(reach_y)));
    out.under = static_cast<float>(std::max(w.level - (centre + static_cast<double>(reach_y)), 0.0));
    out.fall = std::max(-s->linear_velocity.y, 0.0f);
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
    for (usize i = 0; i < m_list.size(); ++i) {
        if (i + 1 < m_list.size() && key_of(m_list[i + 1]) == key_of(m_list[i])) continue;
        const std::optional<world::WakeSource> s = source_of(physics, m_list[i]);
        if (s && s->depth > 0.0f) m_next.push_back(*s);
    }
    // One gone to sleep in the water is not listed but still in it, as it was.
    const usize listed = m_next.size();
    for (const world::WakeSource& was : m_sources) {
        if ((was.key & k_character_key) != 0) continue;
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
