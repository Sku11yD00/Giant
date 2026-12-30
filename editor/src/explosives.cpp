#include "explosives.h"

#include "audio_state.h"
#include "damage_marks.h"
#include "editor_commands.h"
#include "effects_state.h"
#include "fire_state.h"
#include "physics_state.h"
#include "play_state.h"
#include "smoke_state.h"

#include <algorithm>
#include <cmath>

namespace giant::editor {

namespace {

// A blast's reach goes by the cube root of its charge, its impulse by the square of that
// (Hopkinson and Cranz). At 1 kg on a wall of the usual strength: a hole some 2.5 m to each side.
constexpr float k_radius = 3.0f;      // m, 1 kg
constexpr float k_impulse = 12000.0f; // N s, 1 kg
constexpr float k_least_crater = 0.2f;

float root(float kilograms) { return std::cbrt(std::max(kilograms, 0.0f)); }

bool good(const Explosives::Power& p) {
    return std::isfinite(p.kilograms) && p.kilograms > 0.0f && p.kilograms <= Explosives::k_most_kilograms &&
           (!p.radius || (std::isfinite(*p.radius) && *p.radius > 0.0f)) && (!p.impulse || (std::isfinite(*p.impulse) && *p.impulse > 0.0f));
}
bool good(const DVec3& p) { return std::isfinite(p.x) && std::isfinite(p.y) && std::isfinite(p.z); }

bool named(std::span<const u32> ids, u32 id) { return ids.empty() || std::find(ids.begin(), ids.end(), id) != ids.end(); }

} // namespace

float Explosives::radius_of(const Power& p) { return std::min(p.radius.value_or(k_radius * root(p.kilograms)), 1000.0f); }
float Explosives::impulse_of(const Power& p) {
    return std::min(p.impulse.value_or(k_impulse * root(p.kilograms) * root(p.kilograms)), 1.0e9f);
}

void Explosives::notice(const EditorState& state) {
    const u64 run = state.physics != nullptr ? state.physics->runs() : 0, scene = state.scene.identity();
    if (state.physics != nullptr && state.physics->simulating() && run == m_run && scene == m_scene) return;
    m_run = run;
    m_scene = scene;
    m_charges.clear();
    m_fires.clear();
}

void Explosives::hold(const EditorState& state, Charge& c, const DVec3& at, world::EntityId on, std::optional<u32> piece) {
    c.at = at;
    c.on = 0;
    c.piece.reset();
    const auto frame = on != 0 ? DamageMarks::frame(state.scene, state.physics->bodies(), on, piece) : std::nullopt;
    if (!frame) return;
    const DVec3 off = at - frame->position;
    c.on = on;
    c.piece = piece;
    c.local = rotate(conjugate(frame->rotation), Vec3{static_cast<float>(off.x), static_cast<float>(off.y), static_cast<float>(off.z)});
    const world::Entity* e = state.scene.find_here(on);
    const world::Kit* kit = e != nullptr && piece ? state.scene.kit_of(*e) : nullptr;
    if (kit != nullptr && *piece < kit->pieces.size()) {
        c.piece_at = kit->pieces[*piece].transform.position;
        c.piece_size = kit->pieces[*piece].transform.scale;
    }
}

std::optional<u32> Explosives::plant(const EditorState& state, const Power& power, const DVec3& at, world::EntityId on,
                                     std::optional<u32> piece, double fuse) {
    notice(state);
    if (!good(power) || !good(at) || std::isnan(fuse) || m_charges.size() >= k_most_charges || state.physics == nullptr) return std::nullopt;
    Charge c;
    c.id = m_next++;
    c.power = power;
    c.fuse = std::max(fuse, 0.0);
    hold(state, c, at, on, piece);
    m_charges.push_back(c);
    return c.id;
}

usize Explosives::detonate(std::span<const u32> ids) {
    usize set = 0;
    for (Charge& c : m_charges) {
        if (!named(ids, c.id)) continue;
        c.fuse = 0.0;
        ++set;
    }
    return set;
}

usize Explosives::disarm(std::span<const u32> ids) {
    return static_cast<usize>(std::erase_if(m_charges, [&](const Charge& c) { return named(ids, c.id); }));
}

std::optional<Explosives::Blast> Explosives::explode(EditorState& state, const Power& power, const DVec3& at) {
    if (state.physics == nullptr || !state.physics->simulating() || !good(power) || !good(at)) return std::nullopt;
    notice(state);
    ++m_blasts;
    Blast out;
    out.at = at;
    out.kilograms = power.kilograms;
    out.radius = radius_of(power);
    out.impulse = impulse_of(power);
    const float size = root(power.kilograms);
    // (What lies loose first: what it breaks flies by that blow.)
    constexpr float k_thrown = 0.1f; // of its blow, N s a square metre
    (void)state.physics->throw_loose(at, out.radius, k_thrown * out.impulse);
    const PhysicsState::Impact hit = state.physics->impact(at, out.radius, out.impulse);
    out.loosened = hit.loosened;
    out.felled = hit.felled;
    // A crater, where it lies on open ground (0.5 m to each side at 1 kg).
    if (const std::optional<double> ground = state.scene.terrain.height_at(at.x, at.z);
        ground && 0.5f * size >= k_least_crater && std::fabs(at.y - *ground) < 0.8 * static_cast<double>(size)) {
        world::Dent crater;
        crater.radius = static_cast<double>(std::min(0.6f * size, 60.0f));
        crater.depth = std::min(0.22f * size, 20.0f);
        (void)state.physics->dent(state.scene, crater, at);
    }
    // Others near enough are set off by it, one after another as it reaches them.
    for (Charge& c : m_charges) {
        const DVec3 way = c.at - at;
        const double far_off = std::sqrt(dot(way, way));
        if (far_off > 0.6 * static_cast<double>(out.radius) || c.fuse <= 0.05 + far_off / 340.0) continue;
        c.fuse = 0.05 + far_off / 340.0;
        ++out.set_off;
    }
    // (What burns near it takes light, that right by it at once.)
    if (state.fire != nullptr && state.fire->settings.on) (void)state.fire->heat(state, at, 0.7f * out.radius, 2.0f);
    if (state.smoke != nullptr) state.smoke->blast(state, at, power.kilograms, out.radius);
    if (state.effects != nullptr) {
        const float bursts = std::clamp(size, 0.4f, 4.0f);
        (void)state.effects->spawn(state.scene, "explosion", at, {}, 1.0f, bursts);
        // (Bigger, not only more: the effect's own is as 1 kg makes it; and its tongues. draw() throws them.)
        const Fire fire{at, size, static_cast<u32>(m_blasts) * 0x9E3779B9u};
        if (m_fires.size() < k_most_fires) {
            m_fires.push_back(fire);
        } else if (const auto least = std::min_element(m_fires.begin(), m_fires.end(), [](const Fire& a, const Fire& b) { return a.size < b.size; });
                   least->size < size) {
            *least = fire;
        }
    }
    // 1 kg is as loud as some forty rifles at once; what is far hears it late and low.
    const float loudness = std::min(120.0f * size, 20000.0f);
    if (state.audio != nullptr) {
        if (const auto sound = state.audio->find("explosion")) {
            (void)state.audio->breaking(state.scene, state.physics, *sound, at + DVec3{0.0, 0.1, 0.0}, loudness,
                                        std::clamp(std::pow(size, -0.35f), 0.4f, 1.6f), 2.0f);
        }
    }
    // (Those near hear it by the blow: PhysicsState::on_impact.)
    if (state.play != nullptr && state.play->playing()) {
        if (const std::optional<sim::CharacterState> player = state.play->player()) {
            const DVec3 way = player->position - at;
            const float shake = 0.25f * size / std::max(static_cast<float>(std::sqrt(dot(way, way))), 1.0f);
            if (shake > 0.002f) state.play->shake(std::min(shake, PlayState::k_most_shake));
        }
    }
    return out;
}

namespace {

// No two blasts alike: a few tongues of fire out of the ball, each its own way, reach and size, and smoke
// that climbs over it.
// Returns how many particles were asked for.
u32 throw_tongues(EffectsState& effects, const DVec3& at, float size, u32 seed) {
    u32 drawn = seed | 1u;
    const auto next = [&drawn] { // 0 to 1
        drawn ^= drawn << 13;
        drawn ^= drawn >> 17;
        drawn ^= drawn << 5;
        return static_cast<float>(drawn >> 8) / static_cast<float>(1u << 24);
    };
    for (int k = 0; k < 4; ++k) (void)next(); // (seeds near each other part)
    const float root_of = std::sqrt(size);
    const u32 tongues = 3 + static_cast<u32>(next() * 3.0f);
    for (u32 k = 0; k < tongues; ++k) {
        const float round = 6.2831853f * next(), up = -0.1f + 0.95f * next(), flat = std::sqrt(std::max(1.0f - up * up, 0.0f));
        render::ParticleBurst b;
        b.position = at;
        b.spread = 0.25f * size;
        b.direction = {flat * std::cos(round), up, flat * std::sin(round)};
        b.cone_degrees = 14.0f + 20.0f * next();
        b.speed_max = (8.0f + 12.0f * next()) * root_of;
        b.speed_min = 0.25f * b.speed_max;
        b.size_scale = std::clamp((0.45f + 0.55f * next()) * size, 0.2f, 16.0f);
        b.count = 7;
        b.seed = drawn;
        (void)effects.add_burst("explosion", b, EffectsState::Share::breaks);
    }
    render::ParticleBurst b;
    b.position = at;
    b.spread = 0.35f * size;
    b.direction = normalize_or_zero(Vec3{0.5f * (next() - 0.5f), 1.0f, 0.5f * (next() - 0.5f)});
    b.cone_degrees = 16.0f;
    b.speed_min = 1.0f * root_of;
    b.speed_max = (5.0f + 4.0f * next()) * root_of;
    b.size_scale = std::clamp((0.7f + 0.4f * next()) * size, 0.3f, 18.0f);
    b.count = 14;
    b.seed = drawn;
    (void)effects.add_burst("blast_smoke", b, EffectsState::Share::breaks);
    return tongues * 7 + 14;
}

} // namespace

void Explosives::draw(EditorState& state) {
    if (state.effects != nullptr) {
        // The biggest first; every ball before any tongue, and the tongues no more than a quarter of what
        // may be born for breaking, so the dust and chips of what they broke are there too.
        std::stable_sort(m_fires.begin(), m_fires.end(), [](const Fire& a, const Fire& b) { return a.size > b.size; });
        for (const Fire& f : m_fires) {
            if (!(f.size > 1.5f)) break;
            render::ParticleBurst b;
            b.position = f.at;
            b.spread = 0.5f * f.size;
            b.direction = {0.0f, 1.0f, 0.0f};
            b.cone_degrees = 150.0f;
            b.speed_min = 1.5f * std::sqrt(f.size);
            b.speed_max = 7.0f * std::sqrt(f.size);
            b.size_scale = std::min(f.size, 20.0f);
            b.seed = f.seed;
            b.count = 48;
            (void)state.effects->add_burst("explosion", b, EffectsState::Share::breaks);
            b.count = 64;
            b.seed ^= 0x5bd1e995u;
            b.speed_max *= 0.6f;
            (void)state.effects->add_burst("blast_smoke", b, EffectsState::Share::breaks);
        }
    }
    if (state.effects != nullptr) {
        const float share = state.physics != nullptr ? std::min(state.physics->destruction().amounts().effects, 1.0f) : 1.0f;
        const u32 most = static_cast<u32>(0.25f * share * static_cast<float>(state.effects->break_births_per_frame));
        u32 thrown = 0;
        for (const Fire& f : m_fires) {
            if (thrown + 49 > most) break; // (as many as one throws at most)
            thrown += throw_tongues(*state.effects, f.at, f.size, f.seed);
        }
    }
    m_fires.clear();
}

void Explosives::update(EditorState& state, double seconds) {
    if (m_charges.empty()) return;
    notice(state);
    if (!(seconds > 0.0)) return;
    for (Charge& c : m_charges) {
        if (std::isfinite(c.fuse)) c.fuse -= seconds;
        if (c.on != 0) {
            const world::Entity* e = state.scene.find_here(c.on);
            const world::Kit* kit = e != nullptr && c.piece ? state.scene.kit_of(*e) : nullptr;
            const auto same = [&] {
                if (!c.piece) return true;
                if (kit == nullptr || *c.piece >= kit->pieces.size()) return false;
                const world::Transform& t = kit->pieces[*c.piece].transform;
                const DVec3 moved = t.position - c.piece_at;
                return dot(moved, moved) < 1e-8 && length(t.scale - c.piece_size) < 1e-4f;
            };
            const auto frame = same() ? DamageMarks::frame(state.scene, state.physics->bodies(), c.on, c.piece) : std::nullopt;
            if (frame) {
                const Vec3 off = rotate(frame->rotation, c.local);
                c.at = frame->position + DVec3{off.x, off.y, off.z};
                continue;
            }
            // What it was on came apart: on the bit it was on; or is not there: it falls to what is under it.
            float far_off = 0.0f;
            const std::optional<u32> bit =
                c.piece && same() ? DamageMarks::nearest_piece(state.scene, state.physics->bodies(), c.on, c.at, &far_off) : std::nullopt;
            if (bit && bit != c.piece && far_off < 0.5f) {
                hold(state, c, c.at, c.on, bit);
                continue;
            }
            c.on = 0;
            c.piece.reset();
            c.falls = true;
            c.speed = 0.0f;
        }
        if (!c.falls) continue;
        const float dt = static_cast<float>(std::min(seconds, 0.25));
        c.speed = std::min(c.speed + 9.81f * dt, 60.0f);
        const float way = c.speed * dt;
        constexpr double k_lies = 0.05; // off what it lies on
        const PhysicsState::Aim under = state.physics->aim(c.at + DVec3{0.0, k_lies, 0.0}, {0.0f, -1.0f, 0.0f}, way + 2.0f * static_cast<float>(k_lies));
        if (under.hit) {
            c.falls = false;
            hold(state, c, under.point + DVec3{0.0, k_lies, 0.0}, under.entity, under.piece);
        } else {
            c.at.y -= static_cast<double>(way);
            if (c.at.y < -1.0e6) c.falls = false; // (nothing under it at all)
        }
    }
    // (Oldest first; one's blast may set others off, and they wait their turn.)
    for (usize k = 0; k < k_blasts_a_frame; ++k) {
        const auto next = std::find_if(m_charges.begin(), m_charges.end(), [](const Charge& c) { return c.fuse <= 0.0; });
        if (next == m_charges.end()) break;
        const Charge c = *next;
        m_charges.erase(next);
        (void)explode(state, c.power, c.at);
    }
}

} // namespace giant::editor
