#include "smoke_state.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <unordered_map>

#include "break_effects.h"
#include "destruction_quality.h"
#include "editor_commands.h"
#include "effects_state.h"
#include "physics_state.h"

namespace giant::editor {

namespace {

constexpr float k_blast_smoke = 25.0f;   // cubic metres a kilogram
constexpr float k_seam_dust = 0.22f;     // a square metre torn, of what is dusty (more, and a fall is lost in flat fog)
constexpr float k_landed_dust = 2.2e-4f; // a N s of what lands
constexpr float k_least_dust = 1.0f;     // under it the seams' own puffs are enough
constexpr double k_place = 4.0;          // metres: what breaks nearer is one place
constexpr float k_puff_life = 2.5f;      // seconds, about ("room_smoke", "room_dust")
constexpr float k_least_puff = 1.2f;     // metres across
constexpr float k_far_puff = 0.04f;      // and by its distance: an equal size on the screen
constexpr float k_covers = 7.0f;         // puffs alive a cubic metre, by their size squared

bool good(const DVec3& p) { return std::isfinite(p.x) && std::isfinite(p.y) && std::isfinite(p.z); }

u32 mix(u32 v) {
    v = (v ^ (v >> 16)) * 0x45d9f3bu;
    v = (v ^ (v >> 16)) * 0x45d9f3bu;
    return v ^ (v >> 16);
}
float unit(u32 v) { return static_cast<float>(v >> 8) / static_cast<float>(1u << 24); }

// How dusty it breaks: by the dust its seams throw, against concrete's.
float dusty(world::Surface surface) {
    const BreakLook& look = break_look(surface);
    const float most = break_look(world::Surface::concrete).dust_a_metre;
    return look.dust != nullptr && most > 0.0f ? std::min(look.dust_a_metre / most, 2.0f) : 0.0f;
}

// Beside what is solid there: of the point and those half a metre about it, the one with most room round it.
DVec3 clear_place(const sim::PhysicsWorld& world, const DVec3& at) {
    constexpr std::array<Vec3, 6> ways{{{0, 1, 0}, {1, 0, 0}, {-1, 0, 0}, {0, 0, 1}, {0, 0, -1}, {0, -1, 0}}};
    constexpr double k_room = 0.6;
    const auto room = [&](const DVec3& p) {
        int open = 0;
        for (const Vec3& w : ways) open += world.raycast(p, w, k_room) ? 0 : 1;
        return open;
    };
    DVec3 best = at;
    int most = room(at);
    for (const Vec3& w : ways) {
        if (most >= 5) break;
        const DVec3 p = at + DVec3{0.6 * static_cast<double>(w.x), 0.6 * static_cast<double>(w.y), 0.6 * static_cast<double>(w.z)};
        if (const int open = room(p); open > most) {
            most = open;
            best = p;
        }
    }
    return best;
}

} // namespace

void SmokeState::notice(const EditorState& state) {
    const u64 run = state.physics != nullptr && state.physics->simulating() ? state.physics->runs() : 0;
    if (run == m_run && state.scene.identity() == m_scene && run != 0) return;
    m_run = run;
    m_scene = state.scene.identity();
    m_smoke.clear();
}

sim::SmokeId SmokeState::puff(const EditorState& state, Kind kind, const DVec3& at, float volume, float seconds) {
    notice(state);
    if (m_run == 0 || !good(at) || !(volume > 0.0f) || volume > k_most_volume || !(seconds >= 0.0f) || seconds > k_most_seconds) return 0;
    const DVec3 place = clear_place(state.physics->world(), at);
    if (seconds == 0.0f) {
        if (const sim::SmokeId there = m_smoke.give(place, volume, static_cast<u32>(kind)); there != 0) return there;
    }
    sim::SmokeDesc d;
    d.at = place;
    d.volume = volume;
    d.seconds = seconds;
    d.kind = static_cast<u32>(kind);
    if (kind == Kind::dust) {
        // (A building comes down over seconds, more and more of it: wide enough cells for what is yet to come.)
        d.cell = std::clamp(std::cbrt(volume / 40.0f), 0.5f, sim::Smoke::k_most_cell);
        d.rise = -0.4f; // (it comes down)
        d.fades = 9.0f;
    }
    return m_smoke.add(d);
}

sim::SmokeId SmokeState::feed(const EditorState& state, sim::SmokeId id, const DVec3& at, float volume_a_second, float seconds) {
    notice(state);
    const float volume = volume_a_second * settings.amount;
    if (m_run == 0 || !good(at) || !(volume > 0.0f) || !(seconds > 0.0f)) return 0;
    const DVec3 place = clear_place(state.physics->world(), at); // (over a burning wall there may be the floor above)
    if (id != 0 && m_smoke.feed(id, place, volume, seconds)) return id;
    sim::SmokeDesc d;
    d.at = place;
    d.volume = std::min(volume * seconds, k_most_volume);
    d.seconds = seconds;
    d.cell = std::clamp(std::cbrt(volume / 40.0f), 0.5f, sim::Smoke::k_most_cell); // (some twenty seconds' worth in a thousand cells)
    d.rise = 1.5f;
    return m_smoke.add(d);
}

void SmokeState::blast(const EditorState& state, const DVec3& at, float kilograms, float radius) {
    if (!(kilograms > 0.0f) || !(settings.amount > 0.0f)) return;
    notice(state);
    m_smoke.changed(at, static_cast<double>(radius));
    (void)puff(state, Kind::smoke, at, std::min(k_blast_smoke * kilograms * settings.amount, k_most_volume));
}

void SmokeState::broke(EditorState& state) {
    const std::vector<sim::BreakEvent>& events = state.physics->breaks_told().events();
    m_places.clear();
    std::unordered_map<world::EntityId, float> scales;
    for (const sim::BreakEvent& e : events) {
        const auto [scale, fresh] = scales.emplace(e.entity, 1.0f);
        if (fresh) {
            const world::Entity* of = state.scene.find_here(e.entity);
            const world::Kit* kit = of != nullptr ? state.scene.kit_of(*of) : nullptr;
            if (kit != nullptr) scale->second = kit->break_effects;
        }
        const float raw = e.kind == sim::BreakKind::landed ? k_landed_dust * e.impulse : e.kind == sim::BreakKind::torn ? k_seam_dust * e.area : 0.0f;
        const float dust = raw * dusty(e.surface) * scale->second * settings.amount;
        const double reach = static_cast<double>(e.spread + e.size);
        Place* nearest = nullptr;
        double least = 0.0;
        for (Place& p : m_places) {
            const DVec3 d = p.at - e.at;
            if (const double off = dot(d, d); nearest == nullptr || off < least) {
                nearest = &p;
                least = off;
            }
        }
        if (nearest == nullptr || (least > k_place * k_place && m_places.size() < k_places)) {
            m_places.push_back({e.at, reach, dust});
        } else {
            nearest->reach = std::max(nearest->reach, std::sqrt(least) + reach);
            nearest->dust += dust;
        }
    }
    for (const Place& p : m_places) {
        m_smoke.changed(p.at, p.reach);
        if (p.dust >= k_least_dust && std::isfinite(p.dust)) (void)puff(state, Kind::dust, p.at, std::min(p.dust, k_most_volume));
    }
}

void SmokeState::step(const EditorState& state, double seconds) {
    notice(state);
    // (Moved on at once, all of it; a frame, no more than is not felt.)
    if (m_run != 0) m_smoke.update(seconds, state.physics->world(), m_wind, 60);
}

void SmokeState::update(EditorState& state, double seconds, const Vec3& wind) {
    m_drawn = 0;
    if (state.physics == nullptr) return;
    notice(state);
    if (m_run == 0 || !(seconds > 0.0)) return;
    broke(state);
    m_wind = wind;
    m_smoke.update(seconds, state.physics->world(), wind);
    draw(state, seconds, wind);
}

void SmokeState::draw(EditorState& state, double seconds, const Vec3& wind) {
    if (state.effects == nullptr || m_smoke.cells().empty()) return;
    ++m_frame;
    const float share = state.physics->destruction().amounts().effects;
    const float each = static_cast<float>(std::min(seconds, 0.25)) / k_puff_life;
    // (A first look for how many there would be: too many, and every place gives fewer, not the last ones none.)
    const u32 room = std::min(static_cast<u32>(static_cast<float>(state.effects->smoke_births_per_frame) * std::min(share, 1.0f)), state.effects->smoke_births_left()); // (a fire's flames came first)
    const auto puffs = [&](const sim::Smoke::Cell& c, float& across) {
        const DVec3 way = c.at - state.camera.position;
        const double far_off = std::sqrt(dot(way, way));
        if (far_off > k_reach) return 0.0f;
        across = std::max({k_least_puff, 1.6f * c.size, k_far_puff * static_cast<float>(far_off)});
        return std::min(c.density, 1.5f) * c.size * c.size * c.size * k_covers / (across * across) * each * std::min(share, 1.5f);
    };
    float all = 0.0f, across = 0.0f;
    for (const sim::Smoke::Cell& c : m_smoke.cells()) all += puffs(c, across);
    const float thin = std::min(1.0f, 0.9f * static_cast<float>(room) / std::max(all, 1.0f));
    u32 i = 0;
    for (const sim::Smoke::Cell& c : m_smoke.cells()) {
        ++i;
        const float want = puffs(c, across) * thin;
        if (!(want > 0.0f)) continue;
        const u32 seed = mix(i * 0x9E3779B9u ^ mix(m_frame));
        const u32 count = static_cast<u32>(want) + (unit(seed) < want - std::floor(want) ? 1u : 0u);
        if (count == 0) continue;
        render::ParticleBurst b;
        b.position = c.at;
        b.spread = 0.5f * c.size;
        b.count = count;
        b.cone_degrees = 180.0f;
        b.speed_min = 0.0f;
        b.speed_max = 0.15f;
        b.velocity = c.outside ? Vec3{0.8f * wind.x, 0.0f, 0.8f * wind.z} : Vec3{};
        b.size_scale = across * (0.75f + 0.55f * unit(mix(seed + 2u))); // (big and small: billows, not a haze)
        b.seed = mix(seed + 1u);
        if (state.effects->add_burst(c.kind == static_cast<u32>(Kind::dust) ? "room_dust" : "room_smoke", b, EffectsState::Share::smoke)) m_drawn += count;
    }
}

} // namespace giant::editor
