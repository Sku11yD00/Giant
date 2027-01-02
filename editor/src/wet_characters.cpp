#include "wet_characters.h"

#include <algorithm>
#include <cmath>

namespace giant::editor {

namespace {

constexpr float k_near_pixels = 150.0f;   // as big on screen (its radius): marked 20 times a second
constexpr double k_near_wait = 0.05;
constexpr double k_far_wait = 0.25;
constexpr float k_grid_cell = 2.0f;       // metres between the water's heights at most fine
constexpr u64 k_keep_gone = 600;          // updates one not drawn is remembered for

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
    return it != m_characters.end() && it->second.drawn == m_updates && it->second.copy != render::k_no_mesh;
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
    Kept& k = m_characters[id];
    k.wiped = true;
    const auto held = [](float v, float most) { return std::isfinite(v) ? std::clamp(v, 0.0f, most) : 0.0f; };
    k.wet.line = held(wet.line, 1e5f);
    k.wet.since = held(wet.since, 1e6f);
    k.wet.rain = held(wet.rain, 1.0f);
    k.wet.rain_since = held(wet.rain_since, 1e6f);
    k.wet.snow = held(wet.snow, 1.0f);
    k.wet.frost = held(wet.frost, 1.0f);
    k.wet.in_water = false;
    k.copy = render::k_no_mesh; // (laid anew)
    k.met = true;
    k.drawn = m_updates;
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

void WetCharacters::update(const AnimationState& animation, render::Renderer* renderer, double seconds, float dry_seconds,
                           const Surface& surface, const SkyAt& sky, const Sheltered& sheltered) {
    m_soaks = 0;
    ++m_updates;
    if (!std::isfinite(seconds) || seconds < 0.0) seconds = 0.0;
    seconds = std::min(seconds, 60.0);
    m_clock += seconds;
    dry_seconds = std::clamp(dry_seconds, 1.0f, 3600.0f);
    if (renderer != nullptr) renderer->set_wet_clock(m_clock + 1.0);
    m_due.clear();
    for (const auto& [id, a] : animation.all()) {
        if (!a->posed || a->copy == render::k_no_mesh) continue;
        Kept& k = m_characters[id];
        k.drawn = m_updates;
        if (k.wiped || m_wipe) {
            k.wiped = false;
            if (renderer != nullptr) {
                renderer->forget_wetness(a->copy);
                for (const render::MeshId part : a->part_copies) renderer->forget_wetness(part);
            }
        }
        const DVec3 at = a->drawn_at.value_or(a->at.position);
        k.wet.since += static_cast<float>(seconds);
        k.look -= seconds;
        if (k.look <= 0.0 || !k.met) {
            // (Staggered by its id from the first look on.)
            k.look = k.met ? k_look_seconds : k_look_seconds * static_cast<double>(id % 8 + 1) / 8.0;
            const Vec3 s = a->at.scale;
            const Vec3 c = a->bounds.center;
            const double r = static_cast<double>(a->bounds.radius * std::max({std::fabs(s.x), std::fabs(s.y), std::fabs(s.z)}));
            const DVec3 middle = to_world(rotate(a->at.rotation, Vec3{c.x * s.x, c.y * s.y, c.z * s.z}), at);
            k.under_roof = sheltered && sheltered({middle.x, middle.y + r, middle.z});
        }
        const Sky here = sky ? sky(at) : Sky{};
        if (!k.met) {
            // Seen first in rain that has fallen a while: wet already, as the ground is.
            k.met = true;
            if (!k.under_roof && here.rain > 0.0f) k.wet.rain = unit(4.0 * static_cast<double>(here.wetness));
        }
        if (seconds > 0.0) fall_on(k, here, seconds, dry_seconds);
        k.wait -= seconds;
        // (A new copy: what it was goes on it at once.)
        const bool anew = a->copy != k.copy;
        if (anew || k.wait <= 0.0) m_due.push_back({id, anew ? -1e9 : k.wait});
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
    // The water, for those whose turn it is.
    std::sort(m_due.begin(), m_due.end(), [](const Due& a, const Due& b) { return a.wait != b.wait ? a.wait < b.wait : a.id < b.id; });
    u64 vertices = 0;
    for (const Due& due : m_due) {
        if (m_soaks >= k_soaks_a_frame || vertices >= k_soak_vertices) break;
        const AnimationState::Animated& a = *animation.all().at(due.id);
        Kept& k = m_characters[due.id];
        const bool anew = a.copy != k.copy;
        k.wait = a.pixels >= k_near_pixels ? k_near_wait : k_far_wait;
        k.copy = a.copy;
        const Vec3 s = a.at.scale;
        const float most = std::max({std::fabs(s.x), std::fabs(s.y), std::fabs(s.z)});
        const DVec3 at = a.drawn_at.value_or(a.at.position);
        render::WaterOver over;
        over.rotation = a.at.rotation;
        over.scale = s;
        const auto soak = [&] {
            ++m_soaks;
            if (renderer == nullptr) return;
            renderer->soak(a.copy, over);
            vertices += renderer->soak_vertices(a.copy);
            for (const render::MeshId part : a.part_copies) {
                renderer->soak(part, over);
                vertices += renderer->soak_vertices(part);
            }
        };
        const float up = std::fabs(s.y);
        if (anew && k.wet.line > 0.0f && k.wet.since < dry_seconds * render::k_wet_longest) {
            over.across = 1;
            over.heights[0] = k.wet.line * up;
            over.ago = k.wet.since;
            soak();
            k.wait = 0.0; // (and the water it stands in now, next frame: one soak a frame)
            continue;
        }
        const Vec3 c = rotate(a.at.rotation, Vec3{a.bounds.center.x * s.x, a.bounds.center.y * s.y, a.bounds.center.z * s.z});
        const float r = a.bounds.radius * most;
        if (!(r > 0.0f) || !std::isfinite(r) || !surface) continue;
        over.across = std::clamp(static_cast<u32>(std::ceil(std::min(2.0f * r / k_grid_cell, 1000.0f))) + 1u, 2u, render::WaterOver::k_most_across);
        over.cell = 2.0f * r / static_cast<float>(over.across - 1);
        over.x0 = c.x - r;
        over.z0 = c.z - r;
        const double middle = at.y + static_cast<double>(c.y);
        const float bottom = c.y - r;
        // Someone small: dry unless there is water at its middle.
        const std::optional<double> centre = surface(at.x + static_cast<double>(c.x), middle, at.z + static_cast<double>(c.z));
        bool any = false;
        if (centre || over.across > 2) {
            for (u32 z = 0; z < over.across; ++z) {
                for (u32 x = 0; x < over.across; ++x) {
                    const double wx = at.x + static_cast<double>(over.x0 + over.cell * static_cast<float>(x));
                    const double wz = at.z + static_cast<double>(over.z0 + over.cell * static_cast<float>(z));
                    // (A person by the bank: their water's level where the corner is off it.)
                    std::optional<double> level = surface(wx, middle, wz);
                    if (!level && over.across == 2) level = centre;
                    const float h = level && std::isfinite(*level) ? static_cast<float>(*level - at.y) : render::WaterOver::k_none;
                    over.heights[z * over.across + x] = h;
                    any = any || h > bottom;
                }
            }
        }
        k.wet.in_water = any;
        if (!any) continue;
        float top = render::WaterOver::k_none;
        for (u32 i = 0; i < over.across * over.across; ++i) top = std::max(top, over.heights[i]);
        if (centre) top = static_cast<float>(*centre - at.y);
        const float line = std::clamp(top, 0.0f, c.y + r) / std::max(up, 1e-6f);
        if (k.wet.since > 0.1f * dry_seconds) k.wet.line = 0.0f; // (dried a while: from the new waterline)
        if (line > 0.0f) {
            k.wet.line = std::max(k.wet.line, line);
            k.wet.since = 0.0f;
        }
        k.wet.snow = std::min(k.wet.snow, 0.5f); // (what lay under the water is gone)
        soak();
    }
    // Gone ones are forgotten (one whose copy is being made again is kept a while: it comes back as wet).
    std::erase_if(m_characters, [&](const auto& kept) { return m_updates - kept.second.drawn > k_keep_gone; });
}

} // namespace giant::editor
