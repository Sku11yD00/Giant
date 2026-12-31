#include "clock_state.h"

#include <algorithm>
#include <cmath>

namespace giant::editor {

void ClockState::update(const world::Clock& clock, double game_seconds, bool running, u64 scene) {
    if (!m_seen || !(clock == m_scene) || scene != m_generation) {
        m_seen = true;
        m_scene = clock;
        m_shown = clock;
        m_generation = scene;
    }
    if (running && m_shown.on && std::isfinite(game_seconds) && game_seconds > 0.0 &&
        std::isfinite(m_shown.speed) && m_shown.speed > 0.0f) {
        m_shown = world::advance(m_shown, game_seconds * static_cast<double>(m_shown.speed));
    }
}

void ClockState::set_time(double hours, i32 day) {
    if (!std::isfinite(hours) || hours < 0.0 || hours > 24.0 || day < 1 || day > 365) return;
    m_shown.hours = hours;
    m_shown.day = day;
    m_shown = world::midnight_wrapped(m_shown);
}

void ClockState::show(const world::Clock& clock) {
    m_seen = true;
    m_scene = clock;
    m_shown = clock;
}

ClockLight clock_light(const world::Lighting& lighting, const world::Clock& clock) {
    ClockLight out;
    out.lighting = lighting;
    if (clock.on) {
        out.lighting = world::clock_lighting(lighting, clock);
        const world::SkyBodies b = world::sky_bodies(clock);
        out.daylight = world::ambient_scale(b);
        out.stars_out = world::stars_out(b);
    }
    if (!out.lighting.moon) out.eclipse = world::eclipse_light(out.lighting.eclipse, out.lighting.sun_elevation_degrees);
    out.lighting.ambient_intensity *= out.eclipse.sky;
    out.sky_lighting = out.lighting;
    out.sky_lighting.sun_intensity *= out.eclipse.sky;
    out.lighting.sun_intensity *= out.eclipse.sun;
    return out;
}

void clock_sky(render::Sky& sky, const world::Clock& clock, const ClockLight& light) {
    const bool eclipsed = !light.lighting.moon && light.eclipse.seen < 1.0f;
    sky.eclipse = eclipsed ? light.lighting.eclipse : 0.0f;
    sky.eclipse_light = light.eclipse.sun;
    sky.eclipse_dark = light.eclipse.dark;
    // (The brightest few alone come out in that dusk: a fainter field than the night's.)
    constexpr float k_eclipse_stars = 0.6f;
    if (!clock.on) {
        if (eclipsed) sky.stars = k_eclipse_stars * light.eclipse.dark;
        return;
    }
    const world::SkyBodies b = world::sky_bodies(clock);
    const float night = world::star_brightness(b);
    sky.stars = std::max(night, eclipsed ? k_eclipse_stars * light.eclipse.dark : 0.0f);
    // (The northern lights with the night's stars alone: they light no land by day either.)
    sky.aurora_share = world::aurora_share(b) * (sky.stars > night ? night / sky.stars : 1.0f);
    sky.celestial = b.to_celestial;
    sky.moon = world::moon_leads(b);
    sky.moon_lit = b.moon_lit;
    sky.moon_sun = b.sun;
}

} // namespace giant::editor
