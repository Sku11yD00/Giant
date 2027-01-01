#include "event_effects.h"

#include "editor_commands.h"
#include "effects_state.h"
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
            // A person jumping in (1 m at 4 m/s) throws the effect as built; a boulder more.
            const float bursts = std::clamp(std::max(e.size, 0.1f) * e.speed / 4.0f, 0.3f, 4.0f);
            spawn(state, "spray", e.point, {}, bursts);
            if (eyes_under) spawn(state, "bubbles", e.point, {}, bursts);
        }
    };
}

void event_effects_frame(EditorState& state, double seconds) {
    if (state.physics == nullptr) return;
    if (state.effects != nullptr) {
        for (const sim::DustEvent& d : state.physics->dust().events()) {
            ++state.effects->events.dust;
            switch (d.source) {
            case sim::DustSource::rubble: break; // (its chips fly out of the seams: BreakEffects)
            case sim::DustSource::tree: spawn(state, "leaves", d.at, {}, std::clamp(d.radius / 4.0f, 0.5f, 2.0f)); break;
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
        spawn(state, "bubbles", mouth + DVec3{0.0, 0.4, 0.0}, {}, 0.3f); // (the effect starts that far under)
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
