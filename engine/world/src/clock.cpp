#include "giant/world/clock.h"

#include "giant/world/weather.h"

#include <algorithm>
#include <cmath>

namespace giant::world {

// The sky's last light of the sun ends where the moon begins to lead: no jump at the hand-over.
static_assert(k_moon_leads_below == k_twilight_ends);

namespace {

constexpr double k_pi_d = 3.14159265358979323846;
constexpr double k_obliquity = 23.44 * k_pi_d / 180.0;
constexpr double k_year_days = 365.2422;

bool in(double v, double lo, double hi) { return std::isfinite(v) && v >= lo && v <= hi; }

struct D3 {
    double x, y, z;
};

// A point on the ecliptic at longitude `l` (radians), in the equatorial frame.
D3 ecliptic(double l) {
    return {std::cos(l), std::cos(k_obliquity) * std::sin(l), std::sin(k_obliquity) * std::sin(l)};
}

// The rows of the equatorial-to-world rotation (each row: a world axis's
// components in the equatorial frame), for latitude `lat` and local
// sidereal angle `lst` (radians), the world turned by `north` (radians).
struct Frame {
    D3 x, y, z; // world +X, +Y, +Z as equatorial vectors
};

Frame frame_of(double lat, double lst, double north) {
    const double sl = std::sin(lat), cl = std::cos(lat), st = std::sin(lst), ct = std::cos(lst);
    // East, north and up as equatorial vectors.
    const D3 east{-st, ct, 0.0};
    const D3 nth{-sl * ct, -sl * st, cl};
    const D3 up{cl * ct, cl * st, sl};
    // The world's -Z heads `north` round from north (towards east), +X a
    // quarter turn on: world = (E cos n - N sin n, U, -(N cos n + E sin n)).
    const double cn = std::cos(north), sn = std::sin(north);
    Frame f;
    f.x = {east.x * cn - nth.x * sn, east.y * cn - nth.y * sn, east.z * cn - nth.z * sn};
    f.y = up;
    f.z = {-(nth.x * cn + east.x * sn), -(nth.y * cn + east.y * sn), -(nth.z * cn + east.z * sn)};
    return f;
}

double dot(const D3& a, const D3& b) { return a.x * b.x + a.y * b.y + a.z * b.z; }

Vec3 to_world(const Frame& f, const D3& e) {
    return normalize_or_zero(Vec3{static_cast<float>(dot(f.x, e)), static_cast<float>(dot(f.y, e)),
                                  static_cast<float>(dot(f.z, e))});
}

// Elevation and compass azimuth (as Lighting's: the world's own compass,
// north = -Z) of a world direction.
void angles_of(const Vec3& d, float& elevation, float& azimuth) {
    elevation = static_cast<float>(std::asin(std::clamp(static_cast<double>(d.y), -1.0, 1.0)) * 180.0 / k_pi_d);
    double a = std::atan2(static_cast<double>(d.x), static_cast<double>(-d.z)) * 180.0 / k_pi_d;
    if (a < 0.0) a += 360.0;
    azimuth = static_cast<float>(a);
}

float smooth(float edge0, float edge1, float x) {
    const float t = std::clamp((x - edge0) / (edge1 - edge0), 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}

// The day sky's light by the sun's elevation, as weather_light's dusk down
// to the horizon; under it the light falls by an even ratio a degree (as
// the real dusk's does: a straight fall to nothing drops many times over
// in its last minutes, which shows as a jump), down to as much as the
// stars' at k_dusk_ends, and on.
float daylight(float elevation_degrees) {
    if (elevation_degrees >= 0.0f) return std::min((elevation_degrees + 6.0f) / 16.0f, 1.0f);
    const float at_horizon = 6.0f / 16.0f;
    return at_horizon * std::pow(k_star_light / at_horizon, std::min(elevation_degrees / k_dusk_ends, 2.0f));
}

// The share of the moon's light in the sky by its elevation: none until
// it is nearly up (its glow leads it by a degree), whole from 10 degrees.
float moon_up(float elevation_degrees) { return std::clamp((elevation_degrees + 1.0f) / 11.0f, 0.0f, 1.0f); }

} // namespace

double tide_share(const Clock& clock) {
    if (!clock.on || !std::isfinite(clock.hours)) return 0.0;
    const double sun = 2.0 * k_pi_d * clock.hours / 24.0; // (from midnight: twice round, it is as from noon)
    const double age = (static_cast<double>(clock.day) - 1.0 + clock.hours / 24.0) / static_cast<double>(k_lunar_month_days);
    return (std::cos(2.0 * (sun - 2.0 * k_pi_d * age)) + 0.4 * std::cos(2.0 * sun)) / 1.4;
}

SkyBodies sky_bodies(const Clock& clock) {
    SkyBodies b;
    const double hours = std::isfinite(clock.hours) ? std::clamp(clock.hours, 0.0, 24.0) : 12.0;
    const double day = static_cast<double>(std::clamp(clock.day, 1, 365));
    const double lat = (std::isfinite(clock.latitude) ? std::clamp(static_cast<double>(clock.latitude), -90.0, 90.0) : 0.0) *
                       k_pi_d / 180.0;
    const double north = (std::isfinite(clock.north_degrees) ? static_cast<double>(clock.north_degrees) : 0.0) * k_pi_d / 180.0;
    const double days = day - 1.0 + hours / 24.0;
    // The sun: on the ecliptic, at the spring equinox on day 80.
    const double sun_l = 2.0 * k_pi_d * (day - 80.0 + hours / 24.0) / k_year_days;
    const D3 sun = ecliptic(sun_l);
    // Local solar time: the sun's hour angle is 15 degrees an hour from noon,
    // so the sky's (sidereal) angle is that plus the sun's right ascension.
    const double sun_ra = std::atan2(sun.y, sun.x);
    const double lst = (hours - 12.0) * k_pi_d / 12.0 + sun_ra;
    const Frame f = frame_of(lat, lst, north);
    // The moon: its phase's angle on from the sun along the ecliptic (new on day 1).
    const double age = days / static_cast<double>(k_lunar_month_days);
    b.moon_age = static_cast<float>(age - std::floor(age));
    b.moon_lit = static_cast<float>(0.5 * (1.0 - std::cos(2.0 * k_pi_d * b.moon_age)));
    const D3 moon = ecliptic(sun_l + 2.0 * k_pi_d * b.moon_age);
    b.sun = to_world(f, sun);
    b.moon = to_world(f, moon);
    angles_of(b.sun, b.sun_elevation_degrees, b.sun_azimuth_degrees);
    angles_of(b.moon, b.moon_elevation_degrees, b.moon_azimuth_degrees);
    // World to equatorial: the world axes' equatorial vectors are the
    // columns of that rotation; its rows are what the shader dots with.
    b.to_celestial = {Vec3{static_cast<float>(f.x.x), static_cast<float>(f.y.x), static_cast<float>(f.z.x)},
                      Vec3{static_cast<float>(f.x.y), static_cast<float>(f.y.y), static_cast<float>(f.z.y)},
                      Vec3{static_cast<float>(f.x.z), static_cast<float>(f.y.z), static_cast<float>(f.z.z)}};
    return b;
}

Clock advance(const Clock& clock, double game_seconds) {
    if (!std::isfinite(game_seconds) || game_seconds <= 0.0 || !std::isfinite(clock.hours)) return clock;
    Clock c = clock;
    const double total = c.hours + game_seconds / 3600.0;
    const double whole_days = std::floor(total / 24.0);
    c.hours = total - whole_days * 24.0;
    if (c.hours >= 24.0) c.hours = 0.0; // rounding
    const double day = static_cast<double>(std::clamp(c.day, 1, 365)) - 1.0 + whole_days;
    c.day = static_cast<i32>(day - std::floor(day / 365.0) * 365.0) + 1;
    return c;
}

Clock midnight_wrapped(const Clock& clock) {
    Clock c = clock;
    if (std::isfinite(c.hours) && c.hours >= 24.0) {
        c.hours = 0.0;
        c.day = std::clamp(c.day, 1, 365) % 365 + 1;
    }
    return c;
}

std::optional<std::string> check_clock(const Clock& c) {
    if (!in(c.hours, 0.0, 24.0)) return "hours must be 0 to 24";
    if (c.day < 1 || c.day > 365) return "day must be 1 to 365";
    if (!in(c.latitude, -90.0, 90.0)) return "latitude must be -90 to 90";
    if (!in(c.north_degrees, 0.0, 360.0)) return "north_degrees must be 0 to 360";
    if (!in(c.speed, 0.0, 86400.0)) return "speed must be 0 to 86400";
    if (!in(c.seasons, 0.0, 1.0)) return "seasons must be 0 to 1";
    if (c.season_day < 0 || c.season_day > 365) return "season_day must be 0 to 365";
    return std::nullopt;
}

Season season_of(const Clock& c) {
    const bool held = c.season_day >= 1 && c.season_day <= 365;
    if ((!c.on && !held) || !in(c.seasons, 0.0, 1.0) || !in(c.hours, 0.0, 24.0)) return {};
    // (By the hour too: a fast clock's leaves turn evenly, not a step a day.)
    double day = held ? c.season_day : c.day + c.hours / 24.0;
    float amount = c.seasons;
    if (!held) {
        if (!in(c.latitude, -90.0, 90.0)) return {};
        if (c.latitude < 0.0f) day += 182.5;
        amount *= smooth(15.0f, 35.0f, std::fabs(c.latitude));
    }
    if (day > 366.0) day -= 365.0; // (day 365's last hour runs on into day 1)
    const auto d = static_cast<float>(day);
    const float greened = smooth(15.0f, 55.0f, d); // spring (before the leaves are back: fallen)
    Season out;
    out.turned = amount * (d < 180.0f ? 1.0f - greened : smooth(255.0f, 300.0f, d));
    out.withered = amount * (d < 180.0f ? 1.0f - greened : smooth(300.0f, 340.0f, d));
    out.fallen = amount * (d < 180.0f ? 1.0f - smooth(42.0f, 75.0f, d) : smooth(300.0f, 335.0f, d));
    return out;
}

EclipseLight eclipse_light(float eclipse, float sun_elevation_degrees) {
    EclipseLight out;
    const double e = std::isfinite(eclipse) ? std::min(std::abs(static_cast<double>(eclipse)), 1.0) : 0.0;
    if (!(e > 0.0)) return out;
    constexpr double rs = static_cast<double>(k_sun_radius), rm = static_cast<double>(k_eclipse_moon_radius);
    const double apart = (1.0 - e) * (rs + rm);
    double hidden = 0.0;
    if (apart <= rm - rs) {
        hidden = 1.0;
    } else if (apart < rs + rm) {
        // (Two circles' overlap, over the sun's.)
        const double a = std::acos(std::clamp((apart * apart + rs * rs - rm * rm) / (2.0 * apart * rs), -1.0, 1.0));
        const double b = std::acos(std::clamp((apart * apart + rm * rm - rs * rs) / (2.0 * apart * rm), -1.0, 1.0));
        const double area = rs * rs * (a - std::sin(2.0 * a) * 0.5) + rm * rm * (b - std::sin(2.0 * b) * 0.5);
        hidden = std::clamp(area / (rs * rs * 3.14159265358979323846), 0.0, 1.0);
    }
    out.seen = static_cast<float>(1.0 - hidden);
    out.sun = out.seen + k_corona_light * (1.0f - out.seen);
    out.sky = out.seen + k_eclipse_sky * (1.0f - out.seen);
    const float up = std::isfinite(sun_elevation_degrees) ? smooth(-6.0f, 0.0f, sun_elevation_degrees) : 1.0f;
    out.sun = 1.0f + (out.sun - 1.0f) * up;
    out.sky = 1.0f + (out.sky - 1.0f) * up;
    out.dark = (1.0f - smooth(0.0f, 0.05f, out.seen)) * up;
    return out;
}

Lighting clock_lighting(const Lighting& lighting, const Clock& clock) {
    if (!clock.on) return lighting;
    const SkyBodies b = sky_bodies(clock);
    Lighting out = lighting;
    if (!moon_leads(b)) {
        out.sun_elevation_degrees = b.sun_elevation_degrees;
        out.sun_azimuth_degrees = b.sun_azimuth_degrees;
        return out;
    }
    // Night: the moon is the light (under the horizon it lights nothing,
    // as the sun), faded in as the dusk deepens (the sun gave the ground
    // none from 2 degrees under and the sky none from here, weather.h's
    // twilight_share, so the handover shows no jump).
    out.sun_elevation_degrees = b.moon_elevation_degrees;
    out.sun_azimuth_degrees = b.moon_azimuth_degrees;
    out.sun_color = {0.78f, 0.84f, 1.0f};
    out.moon = true;
    const float dusk = smooth(k_moon_leads_below, k_moon_leads_below - 6.0f, b.sun_elevation_degrees);
    out.sun_intensity = lighting.sun_intensity * k_moon_light * b.moon_lit * dusk;
    return out;
}

bool moon_leads(const SkyBodies& b) { return !(b.sun_elevation_degrees > k_moon_leads_below); }

float stars_out(const SkyBodies& b) { return smooth(-6.0f, -13.0f, b.sun_elevation_degrees); }

float star_brightness(const SkyBodies& b) {
    // Under a moon up, brighter: the sky it lights would hide them (the
    // moon's light is far brighter against the stars' than the real one's).
    return stars_out(b) * (1.0f + 4.0f * b.moon_lit * moon_up(b.moon_elevation_degrees));
}

float aurora_share(const SkyBodies& b) {
    const float moon = b.moon_lit * moon_up(b.moon_elevation_degrees);
    return (1.0f + 1.5f * moon) / (1.0f + 4.0f * moon); // (star_brightness's: all of that is as plain as before)
}

float ambient_scale(const SkyBodies& b) {
    const float sun = daylight(b.sun_elevation_degrees);
    // The moon's share comes in slowly as the dusk deepens (as its own light does, clock_lighting):
    // a full moon's night is brighter than the last of the dusk, and all at once it would show
    // as the evening brightening again.
    const float deep = smooth(k_dusk_ends, k_moon_leads_below - 6.0f, b.sun_elevation_degrees);
    const float moon = k_moon_light * b.moon_lit * moon_up(b.moon_elevation_degrees) * deep;
    return std::min(sun + moon + k_star_light, 1.0f);
}

} // namespace giant::world
