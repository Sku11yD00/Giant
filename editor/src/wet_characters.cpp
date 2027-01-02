#include "wet_characters.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace giant::editor {

namespace {

constexpr float k_near_pixels = 150.0f;   // as big on screen (its radius): marked 20 times a second
constexpr double k_near_wait = 0.05;
constexpr double k_far_wait = 0.25;
constexpr float k_finest_cell = 2.0f;     // metres between the water's heights under a giant
constexpr usize k_low_joints = 32;        // of a giant's, the water looked for at
constexpr float k_most_seconds = 1e6f;    // what a save takes

float unit(double v) { return static_cast<float>(std::clamp(v, 0.0, 1.0)); }

} // namespace

bool WetCharacters::Wet::dry(float dry_seconds) const {
    const float longest = dry_seconds * render::k_wet_longest;
    return !(line > 0.0f && since < longest) && !(rain > 0.0f && rain_since < longest) && !(snow > 0.0f);
}

const WetCharacters::Wet* WetCharacters::find(world::EntityId id) const {
    const auto it = m_characters.find(id);
    return it != m_characters.end() ? &it->second.wet : nullptr;
}

bool WetCharacters::has(world::EntityId id) const {
    const auto it = m_characters.find(id);
    return it != m_characters.end() && it->second.drawn == m_updates;
}

std::vector<std::pair<world::EntityId, WetCharacters::Wet>> WetCharacters::all(float dry_seconds) const {
    std::vector<std::pair<world::EntityId, Wet>> out;
    for (const auto& [id, k] : m_characters) {
        if (!k.wet.dry(dry_seconds)) out.emplace_back(id, k.wet);
    }
    std::sort(out.begin(), out.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
    return out;
}

void WetCharacters::set(world::EntityId id, const Wet& wet) {
    set_weather(id, wet);
    Kept& k = m_characters[id];
    k.wiped = true;
    k.lay = true;
    k.wet.line = std::isfinite(wet.line) ? std::clamp(wet.line, 0.0f, 1e5f) : 0.0f;
    k.wet.since = std::isfinite(wet.since) ? std::clamp(wet.since, 0.0f, k_most_seconds) : 0.0f;
    k.wet.in_water = false;
    k.wait = 0.0;
}

void WetCharacters::set_weather(world::EntityId id, const Wet& wet) {
    Kept& k = m_characters[id];
    const auto held = [](float v, float most) { return std::isfinite(v) ? std::clamp(v, 0.0f, most) : 0.0f; };
    k.wet.rain = held(wet.rain, 1.0f);
    k.wet.rain_since = held(wet.rain_since, k_most_seconds);
    k.wet.snow = held(wet.snow, 1.0f);
    k.wet.frost = held(wet.frost, 1.0f);
    k.met = true;
    k.gone = 0.0;
}

world::Transform WetCharacters::placed(const AnimationState::Animated& a) {
    world::Transform t = a.at;
    t.position = a.drawn_at.value_or(a.at.position);
    return t;
}

void WetCharacters::clear() {
    m_characters.clear();
    m_wipe = true;
}

void WetCharacters::fall_on(Kept& k, const Sky& sky, double seconds, float dry_seconds) const {
    Wet& w = k.wet;
    const double longest = static_cast<double>(dry_seconds * render::k_wet_longest);
    const double rain = k.under_roof ? 0.0 : static_cast<double>(unit(sky.rain));
    const double snow = k.under_roof ? 0.0 : static_cast<double>(unit(sky.snow));
    const bool freezing = sky.temperature < 0.0f && !k.under_roof;
    if (rain > 0.0) {
        // (What had begun to dry is wetted over the same time, not at once.)
        const double share = std::sqrt(rain) * seconds / k_soak_seconds;
        w.rain = unit(static_cast<double>(w.rain) + share);
        w.rain_since = static_cast<float>(std::max(0.0, static_cast<double>(w.rain_since) - share * longest));
    } else if (w.rain > 0.0f) {
        w.rain_since += static_cast<float>(seconds);
        if (static_cast<double>(w.rain_since) >= longest) w.rain = w.rain_since = 0.0f;
    }
    if (snow > 0.0 && sky.temperature < 1.0f) w.snow = unit(static_cast<double>(w.snow) + snow * seconds / k_snow_seconds);
    if (w.snow > 0.0f && !freezing) {
        const double warm = k.under_roof ? 1.0 : 1.0 + static_cast<double>(std::max(sky.temperature, 0.0f)) / 5.0;
        const float gone = std::min(w.snow, static_cast<float>(seconds * (warm + 4.0 * rain) / k_melt_seconds));
        w.snow -= gone;
        // Melted into what it lay on.
        w.rain = unit(static_cast<double>(w.rain) + 0.5 * static_cast<double>(gone));
        w.rain_since = static_cast<float>(std::max(0.0, static_cast<double>(w.rain_since) - static_cast<double>(gone) * longest));
    }
    const bool cold = sky.temperature < -2.0f && !k.under_roof && !w.in_water;
    w.frost = unit(static_cast<double>(w.frost) + (cold ? seconds / k_freeze_seconds : -seconds / (0.25 * k_freeze_seconds)));
}

bool WetCharacters::water_about(const AnimationState::Animated& a, const world::Transform& at, const Surface& surface,
                                render::WaterOver& over, float& top) {
    const Vec3 s = at.scale;
    const float r = a.bounds.radius * std::max({std::fabs(s.x), std::fabs(s.y), std::fabs(s.z)});
    if (!(r > 0.0f) || !std::isfinite(r)) return false;
    const auto turned = [&](const Vec3& p) { return rotate(at.rotation, Vec3{p.x * s.x, p.y * s.y, p.z * s.z}); };
    const auto level_at = [&](const Vec3& p) -> std::optional<float> {
        ++m_lookups;
        const std::optional<double> level = surface(at.position.x + static_cast<double>(p.x), at.position.y + static_cast<double>(p.y),
                                                    at.position.z + static_cast<double>(p.z));
        if (!level || !std::isfinite(*level)) return std::nullopt;
        return static_cast<float>(*level - at.position.y);
    };
    const Vec3 c = turned(a.bounds.center);
    // The joints as posed, over where it stands: what is lowest may be in water.
    float lowest = a.model.empty() ? c.y - r : std::numeric_limits<float>::max();
    const auto joint = [&](usize j) { return turned({a.model[j].at(0, 3), a.model[j].at(1, 3), a.model[j].at(2, 3)}); };
    for (usize j = 0; j < a.model.size(); ++j) {
        const float y = joint(j).y;
        if (std::isfinite(y)) lowest = std::min(lowest, y);
    }
    lowest = std::clamp(lowest - 0.05f * r, c.y - r, c.y + r); // (the sole under an ankle)
    over.rotation = at.rotation;
    over.scale = s;
    top = render::WaterOver::k_none;
    if (r <= k_someone) {
        // Someone: in the water at its middle, if any, and sloping with it.
        const std::optional<float> centre = level_at(c);
        if (!centre || !(*centre > lowest)) return false;
        over.across = 2;
        over.cell = 2.0f * r;
        over.x0 = c.x - r;
        over.z0 = c.z - r;
        for (u32 i = 0; i < 4; ++i) {
            const std::optional<float> h = level_at({i % 2 == 0 ? c.x - r : c.x + r, c.y, i < 2 ? c.z - r : c.z + r});
            // (Another water beside this one, past a wall or a bank, is not about it.)
            over.heights[i] = h && std::fabs(*h - *centre) <= 0.5f * r ? *h : *centre;
        }
        top = *centre;
        return true;
    }
    // A giant: the water at each of her lowest joints (a narrow river under one foot is found, a higher
    // lake beside her is not), then its surface about those it reaches.
    const float low = lowest + 0.3f * r;
    const float clear = 0.1f * r; // (looked for from over the joint: a foot sunk in its bed is not under a roof)
    usize count = 0;
    for (usize j = 0; j < a.model.size(); ++j) count += joint(j).y <= low ? 1u : 0u;
    const usize step = count / k_low_joints + 1;
    usize seen = 0;
    for (usize j = 0; j < a.model.size(); ++j) {
        const Vec3 p = joint(j);
        if (!(p.y <= low) || seen++ % step != 0) continue;
        const std::optional<float> h = level_at({p.x, p.y + clear, p.z});
        if (h && *h > p.y - 0.05f * r) top = std::max(top, *h);
    }
    if (a.model.empty()) {
        const std::optional<float> h = level_at(c);
        if (h && *h > lowest) top = *h;
    }
    if (!(top > lowest)) return false;
    float x0 = c.x, x1 = c.x, z0 = c.z, z1 = c.z;
    bool first = true;
    for (usize j = 0; j < a.model.size(); ++j) {
        const Vec3 p = joint(j);
        if (!(p.y <= top + 0.1f * r)) continue;
        x0 = first ? p.x : std::min(x0, p.x);
        x1 = first ? p.x : std::max(x1, p.x);
        z0 = first ? p.z : std::min(z0, p.z);
        z1 = first ? p.z : std::max(z1, p.z);
        first = false;
    }
    const float across = std::min(std::max(x1 - x0, z1 - z0) + 0.4f * r, 2.0f * r);
    over.across = std::clamp(static_cast<u32>(std::ceil(std::min(across / k_finest_cell, 1000.0f))) + 1u, 2u, render::WaterOver::k_most_across);
    over.cell = across / static_cast<float>(over.across - 1);
    over.x0 = 0.5f * (x0 + x1) - 0.5f * across;
    over.z0 = 0.5f * (z0 + z1) - 0.5f * across;
    for (u32 z = 0; z < over.across; ++z) {
        for (u32 x = 0; x < over.across; ++x) {
            const std::optional<float> h =
                level_at({over.x0 + over.cell * static_cast<float>(x), lowest + clear, over.z0 + over.cell * static_cast<float>(z)});
            over.heights[z * over.across + x] = h.value_or(render::WaterOver::k_none);
        }
    }
    return true;
}

void WetCharacters::update(const AnimationState& animation, render::Renderer* renderer, double seconds, float dry_seconds,
                           const Surface& surface, const SkyAt& sky, const Sheltered& sheltered, const Place& place) {
    m_soaks = 0;
    m_lookups = 0;
    ++m_updates;
    if (!std::isfinite(seconds) || seconds < 0.0) seconds = 0.0;
    seconds = std::min(seconds, 60.0);
    m_clock += seconds;
    dry_seconds = std::clamp(dry_seconds, 1.0f, 3600.0f);
    if (renderer != nullptr) renderer->set_wet_clock(m_clock);
    m_due.clear();
    for (const auto& [id, a] : animation.all()) {
        if (!a->posed || (renderer != nullptr && a->copy == render::k_no_mesh)) continue;
        Kept& k = m_characters[id];
        k.drawn = m_updates;
        k.gone = 0.0;
        if (renderer != nullptr) {
            if (k.wiped || m_wipe) {
                renderer->forget_wetness(a->copy);
                for (const render::MeshId part : a->part_copies) renderer->forget_wetness(part);
            }
            // (A copy made anew: what it was goes on it at once.)
            if (!renderer->own_wetness(a->copy)) k.lay = true;
        }
        k.wiped = false;
        const world::Transform at = place ? place(*a) : placed(*a);
        k.wet.since = std::min(k.wet.since + static_cast<float>(seconds), k_most_seconds);
        k.look -= seconds;
        if (k.look <= 0.0 || !k.met) {
            // (Staggered by its id from the first look on.)
            k.look = k.look < 0.0 && k.drawn > 1 && k.met ? k_look_seconds : k_look_seconds * static_cast<double>(id % 8 + 1) / 8.0;
            k.sky = sky ? sky(at.position) : Sky{};
            // (Only where a roof would matter.)
            const bool asks = k.sky.rain > 0.0f || k.sky.snow > 0.0f || k.sky.temperature < 0.0f || k.wet.snow > 0.0f;
            if (asks && sheltered) {
                // From its highest joint, so a low roof over one sitting or lying is a roof.
                const Vec3 s = at.scale;
                const auto world_of = [&](const Vec3& p) { return rotate(at.rotation, Vec3{p.x * s.x, p.y * s.y, p.z * s.z}); };
                Vec3 highest = world_of(a->bounds.center);
                for (const Mat4& m : a->model) {
                    const Vec3 p = world_of({m.at(0, 3), m.at(1, 3), m.at(2, 3)});
                    if (std::isfinite(p.y) && p.y > highest.y) highest = p;
                }
                k.under_roof = sheltered(id, to_world(highest, at.position));
            } else {
                k.under_roof = false;
            }
        }
        if (!k.met) {
            // Seen first in rain that has fallen a while: wet already, as the ground is.
            k.met = true;
            if (!k.under_roof && k.sky.rain > 0.0f) k.wet.rain = unit(4.0 * static_cast<double>(k.sky.wetness));
            k.wait = k_far_wait * static_cast<double>(id % 8) / 8.0;
        }
        if (seconds > 0.0) fall_on(k, k.sky, seconds, dry_seconds);
        k.wait -= seconds;
        if (k.lay || k.wait <= 0.0) m_due.push_back({id, k.lay ? -1e9 : k.wait, a.get(), at});
        if (renderer != nullptr) {
            render::Wetness w;
            w.dry_seconds = dry_seconds;
            w.rain = k.wet.rain;
            w.rain_since = k.wet.rain_since;
            w.snow = k.wet.snow;
            w.frost = k.wet.frost;
            renderer->set_wetness(a->copy, w);
            for (const render::MeshId part : a->part_copies) renderer->set_wetness(part, w);
        }
    }
    m_wipe = false;
    // The water, for those whose turn it is, the longest waiting first.
    std::sort(m_due.begin(), m_due.end(), [](const Due& a, const Due& b) { return a.wait != b.wait ? a.wait < b.wait : a.id < b.id; });
    u64 vertices = 0;
    for (const Due& due : m_due) {
        if (m_soaks >= k_soaks_a_frame || vertices >= k_soak_vertices || m_lookups >= k_lookups_a_frame) break;
        const AnimationState::Animated& a = *due.animated;
        Kept& k = m_characters[due.id];
        const Vec3 s = due.at.scale;
        render::WaterOver over;
        const auto soak = [&] {
            ++m_soaks;
            if (renderer == nullptr) return;
            over.size = renderer->soak_size(a.copy);
            for (const render::MeshId part : a.part_copies) over.size = std::max(over.size, renderer->soak_size(part));
            over.size *= std::max({std::fabs(s.x), std::fabs(s.y), std::fabs(s.z)});
            renderer->soak(a.copy, over);
            vertices += renderer->soak_vertices(a.copy);
            for (const render::MeshId part : a.part_copies) {
                renderer->soak(part, over);
                vertices += renderer->soak_vertices(part);
            }
        };
        const float up = std::max(std::fabs(s.y), 1e-6f);
        if (k.lay) {
            k.lay = false;
            k.wait = 0.0; // (and the water it stands in now, next frame: one soak a frame)
            if (k.wet.line > 0.0f && k.wet.since < dry_seconds * render::k_wet_longest) {
                over.rotation = due.at.rotation;
                over.scale = s;
                over.across = 1;
                over.heights[0] = k.wet.line * up;
                over.ago = k.wet.since;
                soak();
            }
            continue;
        }
        k.wait = a.pixels >= k_near_pixels ? k_near_wait : k_far_wait;
        float top = 0.0f;
        k.wet.in_water = surface && water_about(a, due.at, surface, over, top);
        if (!k.wet.in_water) continue;
        if (k.wet.since > 0.1f * dry_seconds) k.wet.line = 0.0f; // (dried a while: from the new waterline)
        const float whole = std::max(rotate(due.at.rotation, Vec3{a.bounds.center.x * s.x, a.bounds.center.y * s.y, a.bounds.center.z * s.z}).y +
                                         a.bounds.radius * std::max({std::fabs(s.x), std::fabs(s.y), std::fabs(s.z)}), 0.0f);
        const float line = std::clamp(top, 0.0f, whole) / up;
        if (line > 0.0f) {
            k.wet.line = std::max(k.wet.line, line);
            k.wet.since = 0.0f;
        }
        k.wet.snow = std::min(k.wet.snow, 0.5f); // (what lay under the water is gone)
        soak();
    }
    // One not drawn (hidden, its copy being made again, not loaded yet) dries where it is, and is forgotten once dry.
    const double longest = static_cast<double>(dry_seconds * render::k_wet_longest);
    std::erase_if(m_characters, [&](auto& kept) {
        Kept& k = kept.second;
        if (k.drawn == m_updates) return false;
        k.gone += seconds;
        k.wet.since = std::min(k.wet.since + static_cast<float>(seconds), k_most_seconds);
        k.wet.rain_since = std::min(k.wet.rain_since + static_cast<float>(seconds), k_most_seconds);
        k.wet.in_water = false;
        return k.gone > longest || (k.gone > 1.0 && k.wet.dry(dry_seconds));
    });
}

} // namespace giant::editor
