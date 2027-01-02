#include "water_drips.h"

#include <algorithm>
#include <cmath>
#include <numbers>
#include <utility>

namespace giant::editor {

namespace {

constexpr double k_foot = 0.26; // metres: a person's foot
constexpr double k_person = 1.8;     // metres tall: a person (size 1)
constexpr double k_run_off = 12.0;   // seconds the drips fall to a third in
constexpr double k_still = 0.25;     // m/s: slower stands still
constexpr double k_rim = 0.68;       // of its stamp a patch reaches (decals.slang's splat)
constexpr double k_patch_after = 0.6; // seconds stood before a patch begins
constexpr double k_spread = 0.12;    // of the way a second it spreads at first
constexpr double k_jump = 3.0;       // metres a person moves in a frame at most: farther, put there, not walked
constexpr float k_mark_tall = 0.16f; // metres a person's print's box is tall, half of it under the ground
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
    m_steps.clear();
}

void WaterDrips::step(const DVec3& at, const Vec3& way, double length, bool left) {
    if (on && m_steps.size() < k_most_steps && std::hypot(way.x, way.z) > 1e-4f && length > 0.01) m_steps.push_back({at, way, length, left});
}

u64 WaterDrips::lay(const sim::PhysicsWorld& physics, const DVec3& at, double down, double yaw, float across, float along, float wet,
                    double size, i8 foot) {
    if (!(wet > k_least_mark)) return 0;
    sim::PhysicsWorld::RayFilter filter;
    filter.fixed_only = true;
    filter.surfaces_only = true;
    const std::optional<sim::RayHit> hit = physics.raycast(at, {0.0f, -1.0f, 0.0f}, down, filter);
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
    m.decal.size = {across, k_mark_tall * static_cast<float>(size), along};
    m.decal.softness = foot != 0 ? 0.12f : 0.35f;
    m.decal.patch = true;
    m.decal.foot = foot;
    m.decal.seed = m_random;
    next();
    m.decal.reach = static_cast<float>(k_reach * size);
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
    const std::vector<Step> steps = std::exchange(m_steps, {});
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
        double away = 0.0; // to the nearest of it, over its size
        if (w.character != sim::k_no_character) {
            const std::optional<sim::CharacterState> s = physics.character_state(w.character);
            const std::optional<sim::CharacterDesc> d = physics.character_desc(w.character);
            if (!s || !d) continue;
            const double tall = static_cast<double>(d->height);
            DVec3 near = s->position;
            near.y += std::clamp(eye.y - near.y, 0.0, tall);
            away = length(near - eye) / std::max(1.0, tall / k_person);
        } else {
            const std::optional<sim::BodyState> s = physics.state(w.body);
            const std::optional<sim::LocalBounds> b = physics.local_bounds(w.body);
            if (!s || !b) continue;
            away = length(s->position - eye) - 0.5 * static_cast<double>(length(b->max - b->min));
        }
        if (away < k_reach) m_near.push_back({away, key});
    }
    std::sort(m_near.begin(), m_near.end());
    if (m_near.size() > k_most_things) m_near.resize(k_most_things);
    for (const auto& [away, key] : m_near) {
        const WetThings::Wet& w = wet.things().at(key);
        Run& run = m_runs[key];
        run.seen = m_calls;
        // Seconds since it left the water, by how far it has dried.
        const double out = static_cast<double>(1.0f - w.amount) * static_cast<double>(std::clamp(wet.dry_seconds, 1.0f, 3600.0f));
        if (out > k_drip_seconds || !(w.line > 0.0f)) continue;
        const float fresh = static_cast<float>(std::exp(-out / k_run_off)); // 1 as it comes out

        // Where it is and how big: its feet or its bottom, and the box its drops leave from.
        const bool person = w.character != sim::k_no_character;
        DVec3 foot;                      // the middle of its underside
        DVec3 over;                      // from where the ground under it is looked for, and how far down
        double down = 0.0;
        double across = 0.0, along = 0.0; // metres it covers: along its longest way, and across it
        double yaw = 0.0;                 // that way
        double size = 1.0;                // times a person's
        bool stands = false;
        bool moves = false;
        DVec3 let_go;
        if (person) {
            const std::optional<sim::CharacterState> s = physics.character_state(w.character);
            const std::optional<sim::CharacterDesc> d = physics.character_desc(w.character);
            if (!s || !d) continue;
            foot = s->position;
            across = along = 2.0 * static_cast<double>(d->radius);
            const double tall = static_cast<double>(d->height);
            size = tall / k_person;
            over = foot + DVec3{0.0, 0.2 * std::max(size, 1.0), 0.0};
            down = 0.5 * std::max(size, 1.0);
            stands = s->on_ground && !s->ground_moving && s->carrier == sim::k_no_body;
            moves = std::hypot(static_cast<double>(s->velocity.x), static_cast<double>(s->velocity.z)) > k_still;
            const double turn = 2.0 * std::numbers::pi * static_cast<double>(next());
            const double up = (0.08 + 0.85 * static_cast<double>(next()) * static_cast<double>(w.line)) * tall;
            let_go = foot + DVec3{0.4 * across * std::cos(turn), up, 0.4 * across * std::sin(turn)};
        } else {
            const std::optional<sim::BodyState> s = physics.state(w.body);
            const std::optional<sim::LocalBounds> b = physics.local_bounds(w.body);
            if (!s || !b) continue;
            const Quat r = normalize(s->rotation);
            const Vec3 half = (b->max - b->min) * 0.5f;
            const Vec3 middle = (b->min + b->max) * 0.5f;
            // Its box as it lies: half its height over its middle, and what it covers of the ground, along the
            // longest of its sides seen from above and across that.
            const Vec3 sides[3] = {rotate(r, {half.x, 0.0f, 0.0f}), rotate(r, {0.0f, half.y, 0.0f}), rotate(r, {0.0f, 0.0f, half.z})};
            double high = 0.0, longest = 0.0;
            double lx = 0.0, lz = 1.0;
            for (const Vec3& v : sides) {
                high += static_cast<double>(std::fabs(v.y));
                const double flat = std::hypot(static_cast<double>(v.x), static_cast<double>(v.z));
                if (flat > longest) {
                    longest = flat;
                    lx = static_cast<double>(v.x) / flat;
                    lz = static_cast<double>(v.z) / flat;
                }
            }
            for (const Vec3& v : sides) {
                along += 2.0 * std::fabs(static_cast<double>(v.x) * lx + static_cast<double>(v.z) * lz);
                across += 2.0 * std::fabs(static_cast<double>(v.z) * lx - static_cast<double>(v.x) * lz);
            }
            yaw = std::atan2(lx, lz);
            // (From its middle: the bottom of a ball's or a leaning crate's box is under the ground.)
            over = to_world(rotate(r, middle), s->position);
            down = high + 0.3;
            foot = over - DVec3{0.0, high, 0.0};
            stands = true;
            moves = s->active && length(s->linear_velocity) > static_cast<float>(k_still);
            // From a side of it, up to its wet line.
            const u32 up = w.axis >> 1;
            const u32 face = (up + 1 + (next() < 0.5f ? 1u : 0u)) % 3;
            Vec3 p{half.x * (2.0f * next() - 1.0f), half.y * (2.0f * next() - 1.0f), half.z * (2.0f * next() - 1.0f)};
            Vec3 h = half;
            part(p, face) = part(h, face) * (next() < 0.5f ? -1.0f : 1.0f);
            part(p, up) = part(h, up) * (2.0f * next() * w.line - 1.0f) * ((w.axis & 1u) != 0 ? -1.0f : 1.0f);
            let_go = to_world(rotate(r, middle + p), s->position);
        }
        if (!std::isfinite(foot.x) || !std::isfinite(foot.y) || !std::isfinite(foot.z)) continue;

        const double scale = std::max(size, 1.0);

        // Drops: some nine lots a second off a soaked person, a big thing more.
        run.owed += seconds * 9.0 * static_cast<double>(fresh * w.line) * std::clamp(0.5 * (across + along) / scale, 0.2, 3.0) / 0.6;
        if (run.owed >= 1.0) {
            run.owed = std::min(run.owed - 1.0, 1.0); // (one lot a frame)
            ++m_drops;
            if (drop) drop(let_go, static_cast<float>(scale));
        }

        // Marks: what touches the ground is soaked however shallow it waded.
        const DVec3 moved = run.placed ? foot - run.last : DVec3{};
        const double far = std::hypot(moved.x, moved.z);
        const bool jumped = far > k_jump * scale;
        run.last = foot;
        run.placed = true;
        if (jumped || !stands || moves) {
            run.stood = 0.0;
            run.patch = 0;
        }
        if (jumped || !stands) {
            run.walked = 0.0;
            continue;
        }
        const float soaked = 0.95f * std::min(1.0f, 1.6f * fresh);
        // (By foot: a little longer and wider than the shoe's, as its water spreads.)
        const auto print = [&](const DVec3& at, double deep, double fx, double fz, double foot_long, bool left) {
            lay(physics, at, deep, std::atan2(fx, fz), static_cast<float>(0.48 * foot_long), static_cast<float>(1.19 * foot_long), soaked,
                std::max(foot_long / k_foot, 1.0), left ? i8{1} : i8{-1});
        };
        if (person && w.character == m_stepper) {
            for (const Step& s : steps) {
                // (Ahead up a slope or a stair its ground is higher than under the middle of them, behind lower.)
                const double off = std::hypot(s.at.x - foot.x, s.at.z - foot.z);
                if (!(off < k_stride * std::max(s.length / k_foot, scale))) continue;
                print({s.at.x, over.y + off, s.at.z}, down + 2.0 * off, static_cast<double>(s.way.x), static_cast<double>(s.way.z), s.length,
                      s.left);
            }
            if (moves) continue;
        }
        if (moves) {
            if (!person || !(far > 0.0)) continue; // (sliding: its patch once it rests)
            run.walked += far;
            if (run.walked >= k_stride * size) {
                run.walked = 0.0;
                run.left = !run.left;
                const double fx = moved.x / far, fz = moved.z / far;
                const double aside = (run.left ? -0.09 : 0.09) * size;
                print(over + DVec3{-fz * aside, 0.0, fx * aside}, down, fx, fz, k_foot * size, run.left);
            }
            continue;
        }
        run.stood += seconds;
        if (run.stood < k_patch_after) continue;
        if (run.patch == 0) {
            // From most of what it covers, spreading out round it.
            const double a = across / k_rim, b = along / k_rim;
            run.patch = lay(physics, over, down, yaw, static_cast<float>(0.75 * a), static_cast<float>(0.75 * b), soaked, scale);
            run.most_across = static_cast<float>(1.1 * a + 0.5 * scale);
            run.most_along = static_cast<float>(1.1 * b + 0.5 * scale);
            if (run.patch == 0) run.stood = 0.0; // (nothing under it: looked for again in a while)
            continue;
        }
        const auto mark = std::find_if(m_marks.begin(), m_marks.end(), [&run](const Mark& m) { return m.id == run.patch; });
        if (mark == m_marks.end()) {
            run.patch = 0;
            continue;
        }
        // (A share of the way there each second, faster while it runs off.)
        const float share = 1.0f - std::exp(-static_cast<float>(k_spread * seconds) * (0.3f + fresh));
        mark->decal.size.x += (run.most_across - mark->decal.size.x) * share;
        mark->decal.size.z += (run.most_along - mark->decal.size.z) * share;
        mark->wet = std::max(mark->wet, soaked);
    }
    std::erase_if(m_runs, [this](const auto& r) { return r.second.seen != m_calls; });
}

void WaterDrips::decals(std::vector<render::Decal>& out) const {
    for (const Mark& m : m_marks) {
        out.push_back(m.decal);
        out.back().opacity = std::clamp(m.wet, 0.0f, 1.0f);
        if (m.decal.foot != 0) out.back().height_map = pictures[static_cast<usize>(sole)];
    }
}

} // namespace giant::editor
