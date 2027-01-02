#include "event_effects.h"

#include "clock_state.h"
#include "editor_commands.h"
#include "effects_state.h"
#include "footfall_state.h"
#include "physics_state.h"
#include "play_state.h"
#include "weather_state.h"

#include <algorithm>
#include <cmath>

namespace giant::editor {

namespace {

constexpr float k_rifle_joules = 3000.0f; // a rifle round's energy: the effects' bursts as built
constexpr double k_stride = 1.6;          // metres between the steps that kick dust
constexpr float k_running = 3.0f;         // m/s: slower kicks none

void spawn(EditorState& state, const char* effect, const DVec3& at, const Quat& turn, float bursts) {
    if (effect == nullptr || state.effects == nullptr || !(bursts > 0.0f)) return;
    if (!state.effects->spawn(state.scene, effect, at, turn, 1.0f, std::min(bursts, world::k_max_effect_rate_scale))) {
        ++state.effects->events.refused;
    }
}

// (Bubbles are drawn over the water: seen from above they would show through its surface.)
bool camera_under_water(const EditorState& state) {
    const DVec3& eyes = state.camera.position;
    const std::optional<world::WaterHere> water = state.physics->world().water_at(eyes.x, eyes.z);
    // (Not in a dry room or tunnel under it.)
    return water && eyes.y < static_cast<double>(water->level) - 0.05 && state.physics->world().water_reaches(eyes, water->level);
}

constexpr float k_foot_falls = 2.5f;   // m/s: a person's size's foot into water (a bigger one's by the root of its size)
constexpr double k_breath = 3.5;        // seconds between a diver's breaths out
constexpr double k_breath_under = 0.5; // metres of water over the mouth, at least: less and they would rise out into the air

} // namespace

HitEffect hit_effect(world::Surface surface, float energy) {
    const float share = energy >= 0.0f ? std::clamp(energy / k_rifle_joules, 0.3f, 2.0f) : 0.3f; // (NaN: the least)
    switch (surface) {
    case world::Surface::metal: return {"sparks", nullptr, share, 0.0f};
    case world::Surface::concrete:
    case world::Surface::brick:
    case world::Surface::stone:
    case world::Surface::plaster:
    case world::Surface::drywall:
    case world::Surface::standard: return {"debris_chips", "dust_kick", share, 0.5f * share};
    case world::Surface::glass: return {"debris_chips", nullptr, 0.5f * share, 0.0f};
    case world::Surface::wood: return {"splinters", nullptr, share, 0.0f};
    case world::Surface::foliage: return {"leaves", nullptr, 0.15f * share, 0.0f};
    case world::Surface::dirt: return {"dust_kick", "debris_chips", share, 0.3f * share};
    case world::Surface::flesh: return {};
    }
    return {};
}

Quat turn_up_to(const Vec3& n) {
    const float d = n.y;
    if (!std::isfinite(d) || d > 0.99999f) return {};
    if (d < -0.99999f) return {1.0f, 0.0f, 0.0f, 0.0f}; // upside down: half a turn about x
    return normalize(Quat{n.z, 0.0f, -n.x, 1.0f + d});
}

std::vector<SplashBurst> splash_bursts(const DVec3& at, float size, float speed, u32 seed) {
    std::vector<SplashBurst> out;
    if (!std::isfinite(at.x) || !std::isfinite(at.y) || !std::isfinite(at.z) || !std::isfinite(size) || !(speed > 0.0f) ||
        !std::isfinite(speed)) {
        return out;
    }
    const float s = std::clamp(size, 0.05f, 60.0f);
    const float fast = std::min(speed, 60.0f);
    constexpr float g = 9.81f;
    const float carried = fast * fast / (2.0f * g); // metres: as high as it fell from
    const float drops_up = std::sqrt(2.0f * g * std::min({0.7f * carried, 3.0f * s, 8.0f}));
    const float crown_high = std::min(0.3f * carried, s);
    const float crown_up = std::sqrt(2.0f * g * crown_high);
    // (Slow or small: a few drops. Two of the largest fit one frame's share of landing births.)
    const float much = std::clamp(s * fast / 4.0f, 0.0f, 4.0f);
    const u32 places = static_cast<u32>(static_cast<float>(k_splash_places) * std::clamp(std::sqrt(s), 0.5f, 2.0f));
    const u32 drops = std::clamp(static_cast<u32>(3.0f * std::sqrt(much) * static_cast<float>(k_splash_places) / static_cast<float>(places) + 0.5f), 1u, 6u);
    // (The crown's shreds as big as it is high, and no gaps between them.)
    const float shred = std::max(crown_high, 3.1415927f * s / static_cast<float>(places));
    const float wide = std::min(0.08f * s, 1.0f); // metres round its place on the rim (and that high over it: none starts under)
    const float turn = 6.2831853f * static_cast<float>(seed % 1024u) / 1024.0f;
    for (u32 k = 0; k < places; ++k) {
        // (Uneven round it: a crown has its high and its low sides.)
        const float a = turn + 6.2831853f * static_cast<float>(k) / static_cast<float>(places);
        const float rise = 0.75f + 0.14f * std::sin(2.0f * a + 1.7f * turn) + 0.11f * std::sin(5.0f * a + 3.1f * turn); // (1 at most)
        const float x = std::cos(a), z = std::sin(a);
        SplashBurst b;
        b.burst.position = {at.x + static_cast<double>(0.5f * s * x), at.y + 0.01 + static_cast<double>(wide), at.z + static_cast<double>(0.5f * s * z)};
        b.burst.ground = at.y - 0.02;
        b.burst.spread = wide;
        b.burst.seed = seed * 64u + 2u * k;
        b.crown = true;
        b.burst.count = 1;
        b.burst.direction = normalize_or_zero(Vec3{0.45f * x, 1.0f, 0.45f * z});
        b.burst.cone_degrees = 12.0f;
        b.burst.speed_min = 0.5f * rise * crown_up;
        b.burst.speed_max = rise * crown_up;
        b.burst.size_scale = std::clamp(shred / 0.22f, 0.15f, 20.0f);
        out.push_back(b);
        b.crown = false;
        b.burst.seed = seed * 64u + 2u * k + 1u;
        b.burst.count = drops;
        b.burst.direction = normalize_or_zero(Vec3{0.6f * x, 1.0f, 0.6f * z});
        b.burst.cone_degrees = 24.0f;
        b.burst.speed_min = 0.35f * rise * drops_up;
        b.burst.speed_max = rise * drops_up;
        b.burst.size_scale = std::clamp(std::sqrt(s), 0.4f, 6.0f);
        out.push_back(b);
    }
    return out;
}

void event_splashes(EffectsState& effects, const DVec3& camera) {
    u32 seed = static_cast<u32>(effects.events.splashes - std::min<u64>(effects.events.splashes, effects.went_in.size()));
    const auto away = [&camera](const EffectsState::WentIn& w) { return length(w.at - camera); };
    std::stable_sort(effects.went_in.begin(), effects.went_in.end(),
                     [&away](const EffectsState::WentIn& a, const EffectsState::WentIn& b) { return away(a) < away(b); });
    for (const EffectsState::WentIn& w : effects.went_in) {
        if (!(away(w) <= effects.reach)) break;
        bool all = true;
        for (const SplashBurst& b : splash_bursts(w.at, w.size, w.speed, seed++))
            all = effects.add_burst(b.crown ? "splash_crown" : "splash_drops", b.burst, EffectsState::Share::water) && all;
        if (!all) ++effects.events.refused;
    }
    effects.went_in.clear();
}

bool breath_out(double& breath, double under, double seconds) {
    if (!(under > k_breath_under) || !std::isfinite(seconds) || seconds < 0.0) {
        breath = 0.0;
        return false;
    }
    breath += seconds;
    if (breath < k_breath) return false;
    breath = 0.0; // (one, however long the frame)
    return true;
}

std::optional<DVec3> running_step(double& walked, const sim::CharacterState& player, world::Surface under,
                                  const world::Ground& ground, double seconds) {
    if (!player.on_ground || player.climbing || player.swimming || player.water_depth > 0.05f ||
        player.carrier != sim::k_no_body || under != world::Surface::dirt || !std::isfinite(walked)) {
        walked = 0.0;
        return std::nullopt;
    }
    const float speed = std::sqrt(player.velocity.x * player.velocity.x + player.velocity.z * player.velocity.z);
    if (!std::isfinite(seconds) || !(seconds > 0.0) || !std::isfinite(speed) || !(speed >= k_running) ||
        ground.wetness > 0.3f || ground.snow_cover > 0.2f) {
        return std::nullopt;
    }
    walked += static_cast<double>(speed) * seconds;
    if (walked < k_stride) return std::nullopt;
    walked = std::fmod(walked, k_stride);
    return player.position + DVec3{0.0, 0.05, 0.0};
}

namespace {
// The bubbles what went in takes down: a person jumping in, 1 m at 4 m/s, as built; a boulder more.
float bubble_bursts(float size, float speed) { return std::clamp(std::max(size, 0.1f) * speed / 4.0f, 0.3f, 2.5f); }
} // namespace

void connect_event_effects(EditorState& state) {
    if (state.physics == nullptr || state.effects == nullptr || state.effects->events_connected) return;
    state.effects->events_connected = true;
    std::function<void(std::span<const PhysicsState::ShotHit>)> before = state.physics->on_hits;
    state.physics->on_hits = [&state, before](std::span<const PhysicsState::ShotHit> hits) {
        if (before) before(hits);
        if (state.effects == nullptr) return;
        for (const PhysicsState::ShotHit& h : hits) {
            const HitEffect fx = hit_effect(h.character ? world::Surface::flesh : h.hit.surface, h.hit.energy);
            if (fx.effect == nullptr) continue;
            ++state.effects->events.hits;
            const Vec3 n = normalize_or_zero(h.hit.normal);
            const Quat turn = turn_up_to(n);
            // (A little off the surface, so what is born there and meets the world starts in front of it.)
            const DVec3 at = h.hit.point + DVec3{n.x, n.y, n.z} * 0.02;
            spawn(state, fx.effect, at, turn, fx.bursts);
            spawn(state, fx.second, at, turn, fx.second_bursts);
        }
    };
    std::function<void(std::span<const sim::WaterEntry>)> before_splash = state.physics->on_splashes;
    state.physics->on_splashes = [&state, before_splash](std::span<const sim::WaterEntry> entries) {
        if (before_splash) before_splash(entries);
        if (state.effects == nullptr) return;
        const bool eyes_under = camera_under_water(state);
        for (const sim::WaterEntry& e : entries) {
            ++state.effects->events.splashes;
            // (Seen from under it, what flies over the water would show through it: its bubbles alone.)
            if (eyes_under) {
                spawn(state, "bubbles", e.point, {}, bubble_bursts(e.size, e.speed));
                continue;
            }
            if (state.effects->went_in.size() < EffectsState::k_max_went_in) state.effects->went_in.push_back({e.point, e.round > 0.0f ? e.round : e.size, e.speed});
            else ++state.effects->events.refused;
        }
    };
    // A giant's foot put down in water is no body of the physics': its splash by its size.
    if (state.footfalls == nullptr) return;
    std::function<void(const FootfallState::Footfall&)> before_fall = state.footfalls->on_footfall;
    state.footfalls->on_footfall = [&state, before_fall](const FootfallState::Footfall& fall) {
        if (before_fall) before_fall(fall);
        if (state.effects == nullptr || state.footfalls == nullptr || state.physics == nullptr) return;
        const sim::PhysicsWorld& world = state.physics->world();
        const std::optional<world::WaterHere> water = world.water_at(fall.at.x, fall.at.z);
        if (!water) return;
        const FootfallState::Blow foot = FootfallState::blow(state.footfalls->settings(), fall.size);
        const double length = 2.0 * foot.half_width * static_cast<double>(foot.stretch);
        const double deep = static_cast<double>(water->level) - fall.at.y;
        // (Deeper than its foot is long, the leg stood in it already: it only stirs.)
        if (!(deep > 0.01 * length) || !(deep < length) || !world.water_reaches({fall.at.x, static_cast<double>(water->level) - 0.01, fall.at.z}, water->level)) return;
        ++state.effects->events.splashes;
        // (As wide as its sole is round; it comes down from a third of its leg's height.)
        const DVec3 at{fall.at.x, static_cast<double>(water->level), fall.at.z};
        const float wide = static_cast<float>(2.0 * foot.half_width * std::sqrt(static_cast<double>(foot.stretch)));
        const float speed = k_foot_falls * std::sqrt(std::max(fall.size, 0.0f));
        if (camera_under_water(state)) {
            spawn(state, "bubbles", at, {}, bubble_bursts(wide, speed));
            return;
        }
        if (state.effects->went_in.size() >= EffectsState::k_max_went_in) {
            ++state.effects->events.refused;
            return;
        }
        state.effects->went_in.push_back({at, wide, speed});
    };
}

void event_effects_frame(EditorState& state, double seconds) {
    if (state.physics == nullptr) return;
    if (state.effects != nullptr) {
        for (const sim::DustEvent& d : state.physics->dust().events()) {
            ++state.effects->events.dust;
            switch (d.source) {
            case sim::DustSource::rubble: break; // (its chips fly out of the seams: BreakEffects)
            case sim::DustSource::tree: {
                // (Few off a tree felled in winter: not none, as it may be an evergreen, which the event does not say.)
                const float fallen = state.clock != nullptr ? world::season_of(state.clock->shown()).fallen : 0.0f;
                spawn(state, "leaves", d.at, {}, std::clamp(d.radius / 4.0f, 0.5f, 2.0f) * (1.0f - 0.7f * fallen));
                break;
            }
            case sim::DustSource::ground:
                spawn(state, "dust_kick", d.at, {}, std::clamp(d.radius / 3.0f, 0.5f, 4.0f));
                spawn(state, "debris_chips", d.at, {}, 0.5f);
                break;
            }
        }
    }
    state.physics->clear_dust_events();
    // What came out of the water drips, and wets the ground under it.
    state.physics->drips().update(state.physics->world(), state.physics->wet(), state.camera.position, seconds,
                                  [&state](const DVec3& at, float size) {
                                      // (Off a giant, water falls in gouts, not drops.)
                                      if (size > 4.0f) spawn(state, "spray", at, {}, std::clamp(size / 40.0f, 0.1f, 1.0f));
                                      else spawn(state, "drips", at, {}, size);
                                  });
    // The player's feet: running on dry, bare ground kicks a little dust every stride.
    if (state.effects == nullptr || state.play == nullptr || !state.play->playing() || !(seconds > 0.0)) return;
    const std::optional<sim::CharacterState> p = state.play->player();
    if (!p) {
        state.effects->walked = 0.0;
        state.effects->breath = 0.0;
        return;
    }
    // A diver's breath: from the mouth, a hand ahead of the face.
    const double yaw = static_cast<double>(degrees_to_radians(state.play->yaw()));
    const DVec3 mouth = p->position + DVec3{0.35 * -std::sin(yaw), 0.9 * static_cast<double>(state.play->settings().body.height), 0.35 * -std::cos(yaw)};
    const std::optional<world::WaterHere> over = p->water_depth > 0.0f ? state.physics->world().water_at(mouth.x, mouth.z) : std::nullopt;
    if (breath_out(state.effects->breath, over ? static_cast<double>(over->level) - mouth.y : 0.0, seconds) && camera_under_water(state)) {
        ++state.effects->events.breaths;
        spawn(state, "bubbles", mouth + DVec3{0.0, 0.4, 0.0}, {}, 0.11f); // (the effect starts that far under)
    }
    const world::Ground ground = state.weather != nullptr ? state.weather->ground_at(p->position.x, p->position.z) : world::Ground{};
    sim::RayHit stood;
    stood.body = p->ground; // (none: the ground's tiles)
    const world::Surface under = state.physics->surface_of(stood);
    const std::optional<DVec3> step = running_step(state.effects->walked, *p, under, ground, seconds);
    if (!step) return;
    ++state.effects->events.steps;
    spawn(state, "dust_kick", *step, {}, 0.25f);
}

} // namespace giant::editor
