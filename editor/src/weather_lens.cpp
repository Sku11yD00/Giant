#include "weather_lens.h"

#include <algorithm>
#include <cmath>

namespace giant::editor {

namespace {

constexpr float k_rain_fall = 8.0f;   // metres a second a drop falls at
constexpr double k_wetting = 3.0;     // seconds to most of the way
constexpr double k_drying = 14.0;
constexpr double k_frosting = 45.0;
constexpr double k_melting = 12.0;
constexpr double k_settling = 1.5;    // after a cut: this long at k_quick
constexpr double k_quick = 0.15;
constexpr float k_frost_from = -3.0f; // degrees: none above; all of it at k_frost_whole
constexpr float k_frost_whole = -20.0f;

float toward(float now, float to, double seconds, double takes) {
    const float next = now + (to - now) * static_cast<float>(1.0 - std::exp(-seconds / takes));
    return std::fabs(to - next) < 1e-3f ? to : next;
}

float unit(float v) { return std::isfinite(v) ? std::clamp(v, 0.0f, 1.0f) : 0.0f; }

} // namespace

void WeatherLens::update(float amount, const std::optional<world::Weather>& shown, const Vec3& wind, const Camera& camera, double seconds) {
    const float share = unit(amount);
    if (share <= 0.0f) {
        *this = {};
        return;
    }
    const double dt = std::isfinite(seconds) ? std::clamp(seconds, 0.0, 60.0) : 0.0;
    const Vec3& way = camera.forward;
    const bool sound = std::isfinite(way.x) && std::isfinite(way.y) && std::isfinite(way.z) && std::fabs(way.x) + std::fabs(way.y) + std::fabs(way.z) < 1e6f;
    const Vec3 ahead = sound ? normalize_or_zero(way) : Vec3{};
    const float open = 1.0f - unit(camera.roof);

    float wet = 0.0f, frost = 0.0f;
    if (shown) {
        const world::Falling f = world::falling(*shown);
        const Vec3 blown = std::isfinite(wind.x) && std::isfinite(wind.z) ? wind : Vec3{};
        const Vec3 falls = normalize_or_zero(Vec3{blown.x, -k_rain_fall, blown.z});
        const float faced = std::max(-dot(falls, ahead), 0.0f);
        const float hit = 0.4f + 0.6f * faced;
        const float air = world::air_temperature(*shown);
        // (Flakes that melt on it are drops too, few; in a hard frost they blow off.)
        const float melted = 0.3f * f.snow * unit((air + 8.0f) / 6.0f);
        wet = unit((std::sqrt(f.rain) + melted) * hit) * open;
        const float speed = std::sqrt(blown.x * blown.x + blown.z * blown.z);
        const float driven = std::max(f.snow, 0.5f * unit(speed / 15.0f));
        frost = unit((k_frost_from - air) / (k_frost_from - k_frost_whole)) * (0.35f + 0.65f * driven) * open;
    }

    if (!m_was || length(camera.position - *m_was) > k_cut + k_fastest * dt) {
        m_settling = k_settling;
        if (!m_was) m_wet = wet, m_frost = frost;
    }
    m_was = camera.position;
    const bool quick = m_settling > 0.0;
    m_settling = std::max(m_settling - dt, 0.0);
    m_wet = toward(m_wet, wet, dt, quick ? k_quick : wet > m_wet ? k_wetting : k_drying);
    m_frost = toward(m_frost, frost, dt, quick ? k_quick : frost > m_frost ? k_frosting : k_melting);
    if (camera.under_water) { // (nothing to see on it down there; streaming with water as it comes up)
        m_wet = 1.0f;
        m_frost = toward(m_frost, 0.0f, dt, 2.0);
    }
    m_wet_shown = camera.under_water ? 0.0f : share * m_wet;
    m_frost_shown = share * m_frost;
    const float level = std::sqrt(std::max(1.0f - ahead.y * ahead.y, 0.0f));
    m_clock = std::fmod(m_clock + dt, k_round);
    m_run = std::fmod(m_run + dt * static_cast<double>(level), k_round);
}

} // namespace giant::editor
