#include "break_effects.h"

#include "audio_state.h"
#include "editor_commands.h"
#include "effects_state.h"
#include "explosives.h"
#include "physics_state.h"
#include "play_state.h"

#include <algorithm>
#include <cmath>
#include <optional>
#include <string_view>
#include <unordered_map>

namespace giant::editor {

namespace {

constexpr double k_gap = 0.055;     // seconds between two of one sound
constexpr float k_heard_most = 0.9f; // at the listener, however near
constexpr float k_shake_reach = 60.0f;

const char* kind_name(sim::BreakKind k) {
    switch (k) {
    case sim::BreakKind::torn: return "torn";
    case sim::BreakKind::gave: return "gave";
    case sim::BreakKind::landed: return "landed";
    }
    return "torn";
}

// How much there is of it to see and hear: square metres of seam; a landing by its blow, about what
// tears as much (2 t from 5 m: a square metre or so).
float amount(const sim::BreakEvent& e) {
    switch (e.kind) {
    case sim::BreakKind::torn: return e.area;
    case sim::BreakKind::gave: return 0.25f * e.area;
    case sim::BreakKind::landed: return e.impulse / 20000.0f;
    }
    return 0.0f;
}

float loudness(const sim::BreakEvent& e, const BreakLook& look) {
    return std::clamp(11.0f * look.loud * std::sqrt(std::max(amount(e), 0.0f)), 0.0f, 120.0f);
}

// Seconds of the sound for something so big (m across): a pebble's quick and high, a floor's slow and low.
float rate_of(const sim::BreakEvent& e, const BreakLook& look, u32 seed) {
    const float size = std::clamp(e.size, 0.02f, 50.0f);
    const float vary = 1.0f + 0.12f * (static_cast<float>(seed % 1000u) / 999.0f - 0.5f); // (no two alike)
    return std::clamp(look.pitch * std::pow(size / 0.6f, -0.3f) * vary, 0.35f, 2.5f);
}

u32 mix(u32 x) {
    x ^= x >> 16;
    x *= 0x7feb352du;
    x ^= x >> 15;
    x *= 0x846ca68bu;
    return x ^ (x >> 16);
}

} // namespace

const BreakLook& break_look(world::Surface surface) {
    static const BreakLook masonry{"debris_chips", "break_dust", 26.0f, 9.0f, "crumble", "creak", "thud", 1.0f, 1.0f};
    static const BreakLook stone{"debris_chips", "break_dust", 22.0f, 6.0f, "crumble", "creak", "thud", 1.1f, 0.9f};
    static const BreakLook brick{"brick_chips", "brick_dust", 34.0f, 10.0f, "crumble", "creak", "thud", 0.9f, 1.2f};
    static const BreakLook plaster{"plaster_chips", "plaster_dust", 24.0f, 12.0f, "crumble", "creak", "thud", 0.45f, 1.6f};
    static const BreakLook wood{"splinters", "break_dust", 40.0f, 1.5f, "snap", "creak", "thud", 1.0f, 1.0f};
    static const BreakLook glass{"glass_shards", nullptr, 160.0f, 0.0f, "shatter", "shatter", "shatter", 2.2f, 1.0f};
    static const BreakLook metal{"sparks", nullptr, 14.0f, 0.0f, "clang", "creak", "clang", 0.9f, 0.9f};
    static const BreakLook dirt{"dust_kick", nullptr, 6.0f, 0.0f, "thud", nullptr, "thud", 0.5f, 0.8f};
    static const BreakLook foliage{"leaves", nullptr, 12.0f, 0.0f, "snap", nullptr, nullptr, 0.3f, 1.3f};
    static const BreakLook none{};
    switch (surface) {
    case world::Surface::stone: return stone;
    case world::Surface::brick: return brick;
    case world::Surface::plaster:
    case world::Surface::drywall: return plaster;
    case world::Surface::wood: return wood;
    case world::Surface::glass: return glass;
    case world::Surface::metal: return metal;
    case world::Surface::dirt: return dirt;
    case world::Surface::foliage: return foliage;
    case world::Surface::flesh: return none;
    case world::Surface::concrete:
    case world::Surface::standard: return masonry;
    }
    return masonry;
}

void BreakEffects::update(EditorState& state, double seconds) {
    if (state.physics == nullptr) return;
    const std::vector<sim::BreakEvent>& events = state.physics->breaks_told().events();
    if (!(seconds > 0.0)) { // (paused; none come then but a command's steps', kept to the most by themselves)
        return;
    }
    if (state.explosives != nullptr) state.explosives->draw(state);
    for (auto it = m_quiet.begin(); it != m_quiet.end();) {
        it->second.left -= seconds;
        it = it->second.left > 0.0 ? std::next(it) : m_quiet.erase(it);
    }
    const float left = static_cast<float>(std::exp(-seconds / 2.5)); // (about as long as a puff is thick)
    std::erase_if(m_haze, [left](auto& cell) { return (cell.second *= left) < 0.5f; });
    if (events.empty()) return;
    m_told.clear();
    std::unordered_map<world::EntityId, float> scales;
    for (const sim::BreakEvent& e : events) {
        const auto [scale, fresh] = scales.emplace(e.entity, 1.0f);
        if (fresh) {
            const world::Entity* of = state.scene.find_here(e.entity);
            const world::Kit* kit = of != nullptr ? state.scene.kit_of(*of) : nullptr;
            if (kit != nullptr) scale->second = kit->break_effects;
        }
        if (!(scale->second > 0.0f)) continue;
        const DVec3 way = e.at - state.camera.position;
        const double distance = std::max(std::sqrt(dot(way, way)), 1.0);
        m_told.push_back({e, scale->second, distance, static_cast<float>(std::sqrt(static_cast<double>(std::max(amount(e), 0.0f))) / distance)});
    }
    m_counts.told += events.size();
    state.physics->clear_breaks();
    std::stable_sort(m_told.begin(), m_told.end(), [](const Told& a, const Told& b) { return a.score > b.score; });
    if (state.effects != nullptr && (settings.dust > 0.0f || settings.chips > 0.0f)) {
        const float share = state.physics != nullptr ? state.physics->destruction().amounts().effects : 1.0f;
        const usize seen = std::max<usize>(static_cast<usize>(static_cast<float>(k_seen_a_frame) * share), 1);
        for (usize k = 0; k < std::min(m_told.size(), seen); ++k) draw(state, m_told[k].event, m_told[k].scale, m_told[k].distance);
    }
    hear(state, seconds);
    shake(state);
}

float BreakEffects::thinned(const DVec3& at, float puffs) {
    const auto cell = [](double v) { return static_cast<u64>(static_cast<i64>(std::floor(std::clamp(v / k_haze, -1.0e6, 1.0e6))) + 0x100000) & 0x1fffffu; };
    float& there = m_haze[cell(at.x) | cell(at.y) << 21 | cell(at.z) << 42];
    const float given = puffs / (1.0f + there / k_haze_much);
    there += given;
    return given;
}

void BreakEffects::draw(EditorState& state, const sim::BreakEvent& e, float scale, double distance) {
    const BreakLook& look = break_look(e.surface);
    const float much = amount(e);
    if (!(much > 0.0f)) return;
    const u32 seed = mix(++m_seed * 0x9E3779B9u);
    render::ParticleBurst b;
    b.position = e.at;
    b.spread = std::clamp(e.spread, 0.02f, 20.0f);
    b.ground = -1.0e30; // (they meet the world itself)
    b.seed = seed;
    const bool landed = e.kind == sim::BreakKind::landed;
    // Out of the seam both ways; a joint that gives sifts down; what lands throws up a low ring.
    b.direction = landed ? Vec3{0.0f, 1.0f, 0.0f} : e.kind == sim::BreakKind::gave ? Vec3{0.0f, -1.0f, 0.0f} : e.out;
    const float rate = scale * std::sqrt(much); // (a big one's are bigger, not only more)
    const float blow = landed ? std::clamp(std::cbrt(e.impulse / 2000.0f), 0.4f, 4.0f) : 1.0f;
    bool drawn = false;
    if (look.dust != nullptr && settings.dust > 0.0f && distance < k_dust_reach) {
        b.count = static_cast<u32>(std::lround(thinned(e.at, std::clamp(look.dust_a_metre * settings.dust * rate, 0.0f, 48.0f))));
        b.cone_degrees = landed ? 85.0f : 70.0f;
        b.speed_min = 0.3f * blow;
        b.speed_max = (e.kind == sim::BreakKind::gave ? 0.8f : 2.4f) * blow;
        b.size_scale = std::clamp((0.35f + 0.5f * std::sqrt(much)) * (0.7f + 0.6f * static_cast<float>(seed % 997u) / 996.0f), 0.3f, 3.2f);
        for (const float side : {1.0f, -1.0f}) {
            if (side < 0.0f && (landed || e.kind == sim::BreakKind::gave)) break;
            render::ParticleBurst half = b;
            half.direction = b.direction * side;
            half.seed = seed ^ (side < 0.0f ? 0x5bd1e995u : 0u);
            if (half.count > 0) drawn = state.effects->add_burst(look.dust, half, EffectsState::Share::breaks) || drawn;
        }
    }
    if (look.chips != nullptr && settings.chips > 0.0f && distance < k_chips_reach) {
        // (Metal only sparks when it is struck or torn hard.)
        const float near = distance < 60.0 ? 1.0f : 0.4f;
        b.count = static_cast<u32>(std::lround(std::clamp(look.chips_a_metre * settings.chips * rate * near * (landed ? 0.5f : 1.0f), 0.0f, 96.0f)));
        b.cone_degrees = landed ? 75.0f : 60.0f;
        b.speed_min = 0.8f * blow;
        b.speed_max = (e.kind == sim::BreakKind::gave ? 1.5f : 4.5f) * blow;
        b.size_scale = std::clamp(0.7f + 0.6f * e.size, 0.7f, 3.0f);
        b.seed = mix(seed);
        if (b.count > 0) drawn = state.effects->add_burst(look.chips, b, EffectsState::Share::breaks) || drawn;
    }
    m_counts.drawn += drawn ? 1 : 0;
}

void BreakEffects::hear(EditorState& state, double) {
    if (state.audio == nullptr || !(settings.sound > 0.0f)) return;
    // By how loud each would be here, not by how it looks.
    std::stable_sort(m_told.begin(), m_told.end(), [](const Told& a, const Told& b) {
        return static_cast<double>(loudness(a.event, break_look(a.event.surface)) * a.scale) / a.distance >
               static_cast<double>(loudness(b.event, break_look(b.event.surface)) * b.scale) / b.distance;
    });
    usize heard = 0;
    for (const Told& t : m_told) {
        if (heard == k_heard_a_frame) break;
        const BreakLook& look = break_look(t.event.surface);
        const float loud = loudness(t.event, look) * t.scale * settings.sound;
        const float here = static_cast<float>(static_cast<double>(loud) / t.distance);
        if (here < AudioState::k_unheard) break;
        const char* made = t.event.kind == sim::BreakKind::torn ? look.tears : t.event.kind == sim::BreakKind::gave ? look.gives : look.lands;
        std::string name = made != nullptr ? made : "";
        if (!settings.sounds.empty()) {
            const std::string surface(world::to_string(t.event.surface));
            auto own = settings.sounds.find(surface + "/" + kind_name(t.event.kind));
            if (own == settings.sounds.end()) own = settings.sounds.find(surface);
            if (own != settings.sounds.end()) name = own->second;
        }
        if (name.empty()) continue;
        // (One of a sound at a time, unless this one drowns it.)
        const auto quiet = m_quiet.find(name);
        if (quiet != m_quiet.end() && here < 2.0f * quiet->second.heard) continue;
        const std::optional<audio::SoundId> sound = state.audio->find(name);
        if (!sound) continue;
        const u32 seed = mix(++m_seed * 0x9E3779B9u);
        if (!state.audio->breaking(state.scene, state.physics, *sound, t.event.at, loud, rate_of(t.event, look, seed), k_heard_most)) continue;
        m_quiet[name] = {k_gap * (1.0 + static_cast<double>(seed % 100u) / 100.0), here};
        ++heard;
        ++m_counts.heard;
    }
}

void BreakEffects::shake(EditorState& state) {
    if (state.play == nullptr || !state.play->playing() || !(settings.shake > 0.0f)) return;
    const std::optional<sim::CharacterState> player = state.play->player();
    if (!player) return;
    // The hardest landing under the player's feet: 10 t from 5 m, ten metres off, about a centimetre.
    float most = 0.0f;
    for (const Told& t : m_told) {
        if (t.event.kind != sim::BreakKind::landed) continue;
        const DVec3 way = t.event.at - player->position;
        const float far_off = std::max(static_cast<float>(std::sqrt(dot(way, way))), 2.0f);
        if (far_off > k_shake_reach) continue;
        most = std::max(most, 3.2e-4f * std::sqrt(t.event.impulse) / far_off * t.scale);
    }
    most *= settings.shake;
    if (most < 0.002f) return;
    state.play->shake(std::min(most, 0.04f));
    ++m_counts.shakes;
}

} // namespace giant::editor
