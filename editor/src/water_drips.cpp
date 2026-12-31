#include "water_drips.h"

#include <algorithm>
#include <cmath>
#include <numbers>

namespace giant::editor {

namespace {

constexpr double k_run_off = 12.0;   // seconds the drips fall to a third in
constexpr double k_still = 0.25;     // m/s: slower stands still
constexpr double k_patch_after = 0.6; // seconds stood before a patch begins
constexpr double k_spread = 0.12;    // m/s it spreads at first
constexpr double k_jump = 3.0;       // metres moved in a frame: put there, not walked
constexpr float k_mark_tall = 0.16f; // metres its box reaches over and under the ground (half each)
constexpr float k_least_mark = 0.08f;

Quat yaw_turn(double yaw) { return quat_from_axis_angle({0.0f, 1.0f, 0.0f}, static_cast<float>(yaw)); }

// Turns up to `n` (a floor's or a slope's: never near straight down).
Quat lean_to(const Vec3& n) {
    const Vec3 axis{n.z, 0.0f, -n.x}; // up x n
    const float s = std::hypot(axis.x, axis.z);
    if (!(s > 1e-5f)) return Quat{};
    return quat_from_axis_angle(axis * (1.0f / s), std::atan2(s, n.y));
}

float& part(Vec3& v, u32 axis) { return axis == 0 ? v.x : axis == 1 ? v.y : v.z; }

} // namespace

float WaterDrips::next() {
    m_random ^= m_random << 13;
    m_random ^= m_random >> 17;
    m_random ^= m_random << 5;
    return static_cast<float>(m_random >> 8) * (1.0f / 16777216.0f);
}

void WaterDrips::clear() {
    m_runs.clear();
    m_marks.clear();
}

u64 WaterDrips::lay(const sim::PhysicsWorld& physics, const DVec3& at, double yaw, float across, float along, float wet) {
    if (!(wet > k_least_mark)) return 0;
    sim::PhysicsWorld::RayFilter filter;
    filter.fixed_only = true;
    filter.surfaces_only = true;
    const std::optional<sim::RayHit> hit = physics.raycast(at + DVec3{0.0, 0.2, 0.0}, {0.0f, -1.0f, 0.0f}, 0.5, filter);
    if (!hit || !(hit->normal.y > 0.5f)) return 0;
    if (const std::optional<world::WaterHere> water = physics.water_at(hit->point.x, hit->point.z);
        water && static_cast<double>(water->level) > hit->point.y && physics.water_reaches(hit->point, water->level)) {
        return 0;
    }
    Mark m;
    m.id = ++m_ids;
    m.wet = std::min(wet, 1.0f);
    m.decal.shape = render::DecalShape::wet;
    m.decal.position = hit->point;
    m.decal.rotation = normalize(lean_to(hit->normal) * yaw_turn(yaw));
    m.decal.size = {across, k_mark_tall, along};
    m.decal.softness = 0.35f;
    m.decal.patch = true;
    m.decal.seed = m_random;
    next();
    m.decal.reach = static_cast<float>(k_reach);
    if (m_marks.size() >= k_most_marks) m_marks.pop_front();
    m_marks.push_back(m);
    return m.id;
}

void WaterDrips::update(const sim::PhysicsWorld& physics, const WetThings& wet, const DVec3& eye, double seconds, const Drop& drop) {
    if (!on) {
        clear();
        return;
    }
    if (!(seconds > 0.0) || !std::isfinite(seconds)) return;
    ++m_calls;
    // The marks dry.
    for (Mark& m : m_marks) m.wet -= static_cast<float>(seconds / k_mark_seconds);
    std::erase_if(m_marks, [](const Mark& m) { return !(m.wet > 0.0f); });
    // The nearest wet things out of the water.
    m_near.clear();
    for (const auto& [key, w] : wet.things()) {
        if (w.in_water) {
            m_runs.erase(key); // (from the start as it comes out)
            continue;
        }
        const bool person = w.character != sim::k_no_character;
        DVec3 at;
        if (person) {
            const std::optional<sim::CharacterState> s = physics.character_state(w.character);
            if (!s) continue;
            at = s->position;
        } else {
            const std::optional<sim::BodyState> s = physics.state(w.body);
            if (!s) continue;
            at = s->position;
        }
        const double away = length(at - eye);
        if (away < k_reach) m_near.push_back({away, key});
    }
    std::sort(m_near.begin(), m_near.end());
    if (m_near.size() > k_most_things) m_near.resize(k_most_things);
    for (const auto& [away, key] : m_near) {
        const WetThings::Wet& w = wet.things().at(key);
        Run& run = m_runs[key];
        // (One wet a while before it came near: as long out as it has dried.)
        if (run.seen == 0) run.out = static_cast<double>(1.0f - w.amount) * static_cast<double>(wet.dry_seconds);
        run.seen = m_calls;
        run.out += seconds;
        if (run.out > k_drip_seconds) continue;
        const float strong = static_cast<float>(std::exp(-run.out / k_run_off)) * w.line; // 1 as it comes out, wet all over

        // Where it is and how big: its feet or its bottom, and the box its drops leave from.
        const bool person = w.character != sim::k_no_character;
        DVec3 foot;     // the middle of its underside
        double wide = 0.0; // metres across it
        double tall = 1.8;
        bool stands = false;
        DVec3 let_go;
        if (person) {
            const std::optional<sim::CharacterState> s = physics.character_state(w.character);
            const std::optional<sim::CharacterDesc> d = physics.character_desc(w.character);
            if (!s || !d) continue;
            foot = s->position;
            wide = 2.0 * static_cast<double>(d->radius);
            tall = static_cast<double>(d->height);
            stands = s->on_ground && !s->ground_moving && s->carrier == sim::k_no_body;
            const double turn = 2.0 * std::numbers::pi * static_cast<double>(next());
            const double up = (0.08 + 0.85 * static_cast<double>(next()) * static_cast<double>(w.line)) * tall;
            let_go = foot + DVec3{0.4 * wide * std::cos(turn), up, 0.4 * wide * std::sin(turn)};
        } else {
            const std::optional<sim::BodyState> s = physics.state(w.body);
            const std::optional<sim::LocalBounds> b = physics.local_bounds(w.body);
            if (!s || !b) continue;
            const Quat r = normalize(s->rotation);
            const Vec3 half = (b->max - b->min) * 0.5f;
            const Vec3 middle = (b->min + b->max) * 0.5f;
            // Its box as it lies: half its height over its middle, half its breadth.
            const Vec3 x = rotate(r, {half.x, 0.0f, 0.0f}), y = rotate(r, {0.0f, half.y, 0.0f}), z = rotate(r, {0.0f, 0.0f, half.z});
            const double high = static_cast<double>(std::fabs(x.y) + std::fabs(y.y) + std::fabs(z.y));
            wide = static_cast<double>(std::fabs(x.x) + std::fabs(y.x) + std::fabs(z.x) + std::fabs(x.z) + std::fabs(y.z) + std::fabs(z.z));
            tall = 2.0 * high;
            const DVec3 centre = to_world(rotate(r, middle), s->position);
            foot = centre - DVec3{0.0, high, 0.0};
            stands = !s->active || length(s->linear_velocity) < static_cast<float>(k_still);
            // From a side of it, up to its wet line.
            const u32 up = w.axis >> 1;
            const u32 out = (up + 1 + (next() < 0.5f ? 1u : 0u)) % 3;
            Vec3 p{half.x * (2.0f * next() - 1.0f), half.y * (2.0f * next() - 1.0f), half.z * (2.0f * next() - 1.0f)};
            Vec3 h = half;
            part(p, out) = part(h, out) * (next() < 0.5f ? -1.0f : 1.0f);
            part(p, up) = part(h, up) * (2.0f * next() * w.line - 1.0f) * ((w.axis & 1u) != 0 ? -1.0f : 1.0f);
            let_go = to_world(rotate(r, middle + p), s->position);
        }
        if (!std::isfinite(foot.x) || !std::isfinite(foot.y) || !std::isfinite(foot.z)) continue;

        // Drops: some five lots a second off a soaked person, a big thing more.
        run.owed += seconds * 9.0 * static_cast<double>(strong) * std::clamp(wide, 0.2, 3.0) / 0.7;
        if (run.owed >= 1.0) {
            run.owed = std::min(run.owed - 1.0, 1.0); // (one lot a frame)
            ++m_drops;
            if (drop) drop(let_go);
        }

        // Marks.
        const DVec3 moved = run.placed ? foot - run.last : DVec3{};
        const double far = std::hypot(moved.x, moved.z);
        const bool jumped = far > k_jump;
        run.last = foot;
        run.placed = true;
        if (jumped || !stands || far > k_still * seconds) {
            run.stood = 0.0;
            run.patch = 0;
        }
        if (jumped || !stands) {
            run.walked = 0.0;
            continue;
        }
        const float soaked = 0.95f * std::min(1.0f, 1.6f * strong);
        if (far > k_still * seconds) {
            if (!person) continue; // (sliding: its patch once it rests)
            run.walked += far;
            const double size = tall / 1.8;
            if (run.walked >= k_stride * size) {
                run.walked = 0.0;
                run.left = !run.left;
                const double fx = moved.x / far, fz = moved.z / far;
                const double aside = (run.left ? -0.09 : 0.09) * size;
                lay(physics, foot + DVec3{-fz * aside, 0.0, fx * aside}, std::atan2(fx, fz), static_cast<float>(0.15 * size),
                    static_cast<float>(0.34 * size), soaked);
            }
            continue;
        }
        run.stood += seconds;
        if (run.stood < k_patch_after) continue;
        if (run.patch == 0) {
            run.patch = lay(physics, foot, 6.2831853 * static_cast<double>(next()), static_cast<float>(1.1 * wide), static_cast<float>(1.1 * wide), soaked);
            if (run.patch == 0) run.stood = 0.0; // (nothing under it: looked for again in a while)
            continue;
        }
        const auto mark = std::find_if(m_marks.begin(), m_marks.end(), [&run](const Mark& m) { return m.id == run.patch; });
        if (mark == m_marks.end()) {
            run.patch = 0;
            continue;
        }
        const float most = static_cast<float>(1.1 * wide + 0.8);
        const float grown = std::min(mark->decal.size.x + static_cast<float>(k_spread * seconds) * strong, std::max(most, mark->decal.size.x));
        mark->decal.size.x = mark->decal.size.z = grown;
        mark->wet = std::max(mark->wet, soaked);
    }
    std::erase_if(m_runs, [this](const auto& r) { return r.second.seen != m_calls; });
}

void WaterDrips::decals(std::vector<render::Decal>& out) const {
    for (const Mark& m : m_marks) {
        out.push_back(m.decal);
        out.back().opacity = std::clamp(m.wet, 0.0f, 1.0f);
    }
}

} // namespace giant::editor
