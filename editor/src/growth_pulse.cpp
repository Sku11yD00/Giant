#include "growth_pulse.h"
#include "growth_state.h"

#include <algorithm>
#include <array>
#include <cmath>

namespace giant::editor {

namespace {

float within(float v, float lo, float hi, float fallback) { return std::isfinite(v) ? std::clamp(v, lo, hi) : fallback; }

constexpr double k_shape_seconds = 3.0; // the shape's own length: a pulse of other seconds is stretched to it
constexpr double k_two_pi = 6.283185307179586;

u32 mix(u32 h) {
    h ^= h >> 16;
    h *= 0x7feb352du;
    h ^= h >> 15;
    h *= 0x846ca68bu;
    h ^= h >> 16;
    return h;
}

} // namespace

void GrowthPulses::set_look(const Look& look) {
    const Look d;
    Look l;
    l.by = within(look.by, 0.5f, 4.0f, d.by);
    l.surge_seconds = within(look.surge_seconds, 0.05f, 10.0f, d.surge_seconds);
    l.seconds = within(look.seconds, 0.5f, 20.0f, d.seconds);
    l.color = {within(look.color.x, 0.0f, 1.0f, d.color.x), within(look.color.y, 0.0f, 1.0f, d.color.y),
               within(look.color.z, 0.0f, 1.0f, d.color.z)};
    l.glow = within(look.glow, 0.0f, 100.0f, d.glow);
    l.swell = within(look.swell, 0.0f, 1.0f, d.swell);
    l.jiggle = within(look.jiggle, 0.0f, 3.0f, d.jiggle);
    l.sparkles = within(look.sparkles, 0.0f, 4.0f, d.sparkles);
    l.debris = within(look.debris, 0.0f, 4.0f, d.debris);
    l.light = within(look.light, 0.0f, 4.0f, d.light);
    l.sound = within(look.sound, 0.0f, 4.0f, d.sound);
    l.shake = within(look.shake, 0.0f, 4.0f, d.shake);
    l.voices.assign(look.voices.begin(), look.voices.begin() + static_cast<std::ptrdiff_t>(std::min(look.voices.size(), k_most_voices)));
    l.voice = within(look.voice, 0.0f, 4.0f, d.voice);
    if (l.voices != m_look.voices) m_last_voice = -1;
    m_look = std::move(l);
}

GrowthPulses::Now GrowthPulses::shape(double age, double seconds) {
    Now n;
    if (!(seconds > 0.0) || !std::isfinite(age) || age < 0.0 || age >= seconds) return n;
    const double t = age * k_shape_seconds / seconds; // (on the 3-second shape)
    // Everything ends at its end: the last 0.3 s fade to nothing.
    const double end = std::clamp((k_shape_seconds - t) / 0.3, 0.0, 1.0);
    // The wash: in over 80 ms, held to a quarter second, dying over the rest.
    const double wash = std::min(t / 0.08, 1.0) * std::exp(-std::max(t - 0.25, 0.0) / 0.7) * end;
    // The lines come a little later and stay a little longer.
    const double lines = std::min(t / 0.2, 1.0) * std::exp(-std::max(t - 0.4, 0.0) / 0.9) * end;
    // The core glows longest.
    const double core = std::min(t / 0.12, 1.0) * std::exp(-std::max(t - 0.3, 0.0) / 1.2) * end;
    // The band climbs from her feet to her head in 0.9 s and fades past it.
    const double band_at = t / 0.9;
    const double band = std::clamp((1.15 - band_at) / 0.15, 0.0, 1.0) * std::min(t / 0.05, 1.0);
    // The swell: out in about 60 ms, wobbling as it settles over a second and a half.
    const double swell = (1.0 - std::exp(-t / 0.06)) * std::exp(-t / 0.5) * (1.0 + 0.25 * std::sin(k_two_pi * 2.2 * t)) * end;
    n.glow = static_cast<float>(wash);
    n.lines = static_cast<float>(lines);
    n.core = static_cast<float>(core);
    n.band = static_cast<float>(band);
    n.band_at = static_cast<float>(band_at);
    n.swell = static_cast<float>(swell);
    n.light = static_cast<float>(wash);
    n.pulses = 1;
    return n;
}

std::string GrowthPulses::pulse(const world::Scene& scene, GrowthState& growth, world::EntityId id, u64 run) {
    if (scene.identity() != m_scene || run != m_run) {
        clear();
        m_scene = scene.identity();
        m_run = run;
    }
    if (!m_glowing.contains(id) && m_glowing.size() >= k_max_pulsing) return "too many have pulsed (16 a run)";
    // From where the last pulse is heading (a press while it surges is one more step on top).
    const GrowthState::Growth* g = growth.find(id);
    const float heading = g != nullptr ? (g->growing() ? g->to : g->size) : 1.0f;
    const float to = std::clamp(heading * m_look.by, GrowthState::k_least_size, GrowthState::k_most_size);
    if (std::string error = growth.grow(scene, id, to, m_look.surge_seconds, false, true); !error.empty()) return error;
    if (m_glowing.insert(id).second) m_redraw.push_back(id); // (drawn able to glow from now)
    std::vector<Pulse>& pulses = m_pulses[id];
    if (pulses.size() >= k_most_pulses) pulses.erase(pulses.begin()); // (the oldest makes way)
    Pulse p;
    p.seconds = m_look.seconds;
    p.seed = mix(static_cast<u32>(id) * 2654435761u ^ static_cast<u32>(++m_count));
    p.next_sparkle = k_sparkle_every;
    pulses.push_back(p);
    // Her voice: one at random, never the last again (with more than one to pick from).
    i32 voice = -1;
    if (const usize n = m_look.voices.size(); n > 0) {
        const bool skip = n > 1 && m_last_voice >= 0 && static_cast<usize>(m_last_voice) < n;
        usize pick = mix(p.seed ^ 0x68e31da4u) % (skip ? n - 1 : n);
        if (skip && pick >= static_cast<usize>(m_last_voice)) ++pick;
        voice = static_cast<i32>(pick);
        m_last_voice = voice;
    }
    beat({id, BeatKind::start, 1.0f, p.seed, voice});
    add_up();
    return {};
}

void GrowthPulses::update(const world::Scene& scene, bool simulating, u64 run, double seconds) {
    if (!simulating || scene.identity() != m_scene || run != m_run) {
        clear();
        m_scene = scene.identity();
        m_run = run;
        return;
    }
    const double dt = std::isfinite(seconds) && seconds > 0.0 ? seconds : 0.0;
    for (auto it = m_pulses.begin(); it != m_pulses.end();) {
        std::vector<Pulse>& pulses = it->second;
        for (Pulse& p : pulses) {
            p.age += dt;
            // Sparkles every k_sparkle_every (of the shape) until k_sparkle_until, as many as its glow.
            const double t = p.age * k_shape_seconds / p.seconds;
            while (p.next_sparkle <= t && p.next_sparkle <= k_sparkle_until) {
                const float share = shape(p.next_sparkle * p.seconds / k_shape_seconds, p.seconds).glow;
                p.seed = mix(p.seed + 0x9e3779b9u);
                if (share > 0.02f) beat({it->first, BeatKind::sparkle, share, p.seed});
                p.next_sparkle += k_sparkle_every;
            }
        }
        std::erase_if(pulses, [](const Pulse& p) { return !(p.age < p.seconds); });
        if (pulses.empty()) {
            m_flow.erase(it->first);
            it = m_pulses.erase(it);
        } else {
            m_flow[it->first] += dt;
            ++it;
        }
    }
    add_up();
}

void GrowthPulses::add_up() {
    // (In place: an entity's entry is made once, as it starts, and dropped as it ends.)
    std::erase_if(m_now, [this](const auto& now) { return !m_pulses.contains(now.first); });
    for (const auto& [id, pulses] : m_pulses) {
        Now sum;
        double youngest = 1.0e30;
        for (const Pulse& p : pulses) {
            const Now n = shape(p.age, p.seconds);
            sum.glow += n.glow;
            sum.lines += n.lines;
            sum.core += n.core;
            sum.swell += n.swell;
            sum.light += n.light;
            if (n.band > 0.0f && p.age < youngest) { // (one band shows: the youngest's)
                youngest = p.age;
                sum.band = n.band;
                sum.band_at = n.band_at;
            }
        }
        sum.glow = std::min(sum.glow, k_most_glow);
        sum.lines = std::min(sum.lines, k_most_glow);
        sum.core = std::min(sum.core, k_most_glow);
        sum.light = std::min(sum.light, k_most_glow);
        sum.swell = std::min(sum.swell * m_look.swell, k_most_swell);
        const auto flow = m_flow.find(id);
        sum.flow = flow != m_flow.end() ? flow->second : 0.0;
        sum.pulses = pulses.size();
        m_now[id] = sum;
    }
}

void GrowthPulses::clear() {
    m_pulses.clear();
    m_now.clear();
    m_flow.clear();
    m_beats.clear(); // (what a pulse set off in a run gone is not heard in the next)
    m_redraw.insert(m_redraw.end(), m_glowing.begin(), m_glowing.end());
    m_glowing.clear();
}

std::vector<world::EntityId> GrowthPulses::take_redraw() {
    std::vector<world::EntityId> out;
    out.swap(m_redraw);
    return out;
}

void GrowthPulses::beat(const Beat& b) {
    if (m_beats.size() >= k_most_beats) m_beats.erase(m_beats.begin()); // (none taken for long: the oldest go)
    m_beats.push_back(b);
}

void GrowthPulses::take(std::vector<Beat>& beats) {
    beats.assign(m_beats.begin(), m_beats.end());
    m_beats.clear();
}

std::span<const std::pair<std::string_view, float>> GrowthPulses::swell_joints() {
    static constexpr std::array<std::pair<std::string_view, float>, 22> joints{{
        // Character Creator (CC3 to CC5).
        {"CC_Base_L_Breast", 1.0f},
        {"CC_Base_R_Breast", 1.0f},
        {"CC_Base_L_ThighTwist01", 0.45f},
        {"CC_Base_R_ThighTwist01", 0.45f},
        {"CC_Base_L_ThighTwist02", 0.35f},
        {"CC_Base_R_ThighTwist02", 0.35f},
        {"CC_Base_L_CalfTwist01", 0.25f},
        {"CC_Base_R_CalfTwist01", 0.25f},
        {"CC_Base_L_UpperarmTwist01", 0.25f},
        {"CC_Base_R_UpperarmTwist01", 0.25f},
        {"CC_Base_L_UpperarmTwist02", 0.2f},
        {"CC_Base_R_UpperarmTwist02", 0.2f},
        // Unreal's (its twist joints; breasts where a rig adds them) and other common names.
        {"thigh_twist_01_l", 0.45f},
        {"thigh_twist_01_r", 0.45f},
        {"calf_twist_01_l", 0.25f},
        {"calf_twist_01_r", 0.25f},
        {"upperarm_twist_01_l", 0.25f},
        {"upperarm_twist_01_r", 0.25f},
        {"breast_l", 1.0f},
        {"breast_r", 1.0f},
        {"LeftBreast", 1.0f},
        {"RightBreast", 1.0f},
    }};
    return joints;
}

void GrowthPulses::swell_factors(float swell, std::vector<std::pair<std::string_view, float>>& out) {
    out.clear();
    if (!std::isfinite(swell) || swell <= 0.0f) return;
    for (const auto& [name, share] : swell_joints()) out.emplace_back(name, 1.0f + swell * share);
}

} // namespace giant::editor
