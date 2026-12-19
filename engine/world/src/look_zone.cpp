#include "giant/world/look_zone.h"

#include "giant/world/scene.h"

#include <algorithm>
#include <cmath>

namespace giant::world {

namespace {

bool within(float v, float lo, float hi) { return v >= lo && v <= hi; } // (false for NaN)

bool each_within(const Vec3& v, float lo, float hi) { return within(v.x, lo, hi) && within(v.y, lo, hi) && within(v.z, lo, hi); }

ReverbZone volume_of(const LookZone& zone) {
    ReverbZone v;
    v.shape = zone.shape;
    v.position = zone.position;
    v.yaw_degrees = zone.yaw_degrees;
    v.size = zone.size;
    v.blend = zone.blend;
    return v;
}

float mix(float a, float b, float t) { return a + (b - a) * t; }

} // namespace

std::string look_zone_problem(const LookZone& z) {
    ReverbZone volume = volume_of(z);
    volume.name = z.name;
    if (std::string bad = reverb_zone_problem(volume); !bad.empty()) return bad; // (name, place, size, yaw, blend)
    if (!within(z.strength, 0.0f, 1.0f)) return "its strength must be 0 to 1";
    const ZoneLook& l = z.look;
    if (!within(l.temperature, -1.0f, 1.0f)) return "its temperature must be -1 to 1";
    if (!within(l.tint, -1.0f, 1.0f)) return "its tint must be -1 to 1";
    if (!each_within(l.lift, -0.5f, 0.5f)) return "its lift must be -0.5 to 0.5 a channel";
    if (!each_within(l.gamma, 0.25f, 4.0f)) return "its gamma must be 0.25 to 4 a channel";
    if (!each_within(l.gain, 0.0f, 4.0f)) return "its gain must be 0 to 4 a channel";
    if (!within(l.vignette, 0.0f, 1.0f)) return "its vignette must be 0 to 1";
    if (!within(l.vignette_start, 0.0f, 0.95f)) return "its vignette_start must be 0 to 0.95";
    if (!within(l.film_grain, 0.0f, 1.0f)) return "its film_grain must be 0 to 1";
    if (!within(l.exposure, -8.0f, 8.0f)) return "its exposure must be -8 to 8 stops";
    if (!within(l.saturation, 0.0f, 2.0f)) return "its saturation must be 0 to 2";
    if (!within(l.contrast, 0.5f, 2.0f)) return "its contrast must be 0.5 to 2";
    return {};
}

float look_zone_weight(const LookZone& zone, const DVec3& point) {
    if (!zone.enabled || !(zone.strength > 0.0f)) return 0.0f;
    // (Most zones are nowhere near the camera: past its corners' reach, out, before any turning.)
    const DVec3 d = point - zone.position;
    const double reach = zone.shape == ReverbShape::sphere
                             ? 0.25 * static_cast<double>(zone.size.x) * zone.size.x
                             : 0.25 * (static_cast<double>(zone.size.x) * zone.size.x + static_cast<double>(zone.size.y) * zone.size.y +
                                       static_cast<double>(zone.size.z) * zone.size.z);
    if (!(d.x * d.x + d.y * d.y + d.z * d.z <= reach)) return 0.0f; // (and not a number: out)
    return reverb_zone_weight(volume_of(zone), point) * std::min(zone.strength, 1.0f);
}

namespace {

// `look` with `weight` (0 to 1) of `zone` laid over it; the vignettes' starts summed by their vignettes into `starts`.
void lay_look(ZoneLook& look, const ZoneLook& zone, float weight, float& vignettes, float& starts) {
    const float w = std::clamp(weight, 0.0f, 1.0f);
    if (!(w > 0.0f)) return;
    look.temperature += zone.temperature * w;
    look.tint += zone.tint * w;
    look.lift = look.lift + zone.lift * w;
    const auto times = [w](Vec3& to, const Vec3& by) {
        to.x *= mix(1.0f, by.x, w);
        to.y *= mix(1.0f, by.y, w);
        to.z *= mix(1.0f, by.z, w);
    };
    times(look.gamma, zone.gamma);
    times(look.gain, zone.gain);
    // (Laid over: two half vignettes make three quarters, never past 1.)
    const float vignette = zone.vignette * w;
    if (vignette > 0.0f) {
        look.vignette = 1.0f - (1.0f - look.vignette) * (1.0f - vignette);
        vignettes += vignette;
        starts += vignette * zone.vignette_start;
    }
    if (zone.film_grain > 0.0f) look.film_grain = 1.0f - (1.0f - look.film_grain) * (1.0f - zone.film_grain * w);
    look.exposure += zone.exposure * w;
    look.saturation *= mix(1.0f, zone.saturation, w);
    look.contrast *= mix(1.0f, zone.contrast, w);
}

void hold(Vec3& v, float lo, float hi) {
    v.x = std::clamp(v.x, lo, hi);
    v.y = std::clamp(v.y, lo, hi);
    v.z = std::clamp(v.z, lo, hi);
}

} // namespace

ZoneLook look_at(std::span<const LookZone> zones, const DVec3& point, usize* inside) {
    ZoneLook look;
    usize count = 0;
    float vignettes = 0.0f, starts = 0.0f;
    for (const LookZone& zone : zones) {
        const float w = look_zone_weight(zone, point);
        if (w > 0.0f) {
            lay_look(look, zone.look, w, vignettes, starts);
            ++count;
        }
    }
    if (count > 0) {
        // (Where the vignette begins: each zone's by its share of the darkening. And all of it within what one zone may ask.)
        if (vignettes > 0.0f) look.vignette_start = std::clamp(starts / vignettes, 0.0f, 0.95f);
        look.temperature = std::clamp(look.temperature, -1.0f, 1.0f);
        look.tint = std::clamp(look.tint, -1.0f, 1.0f);
        hold(look.lift, -0.5f, 0.5f);
        hold(look.gamma, 0.25f, 4.0f);
        hold(look.gain, 0.0f, 4.0f);
        look.vignette = std::clamp(look.vignette, 0.0f, 1.0f);
        look.film_grain = std::clamp(look.film_grain, 0.0f, 1.0f);
        look.exposure = std::clamp(look.exposure, -8.0f, 8.0f);
        look.saturation = std::clamp(look.saturation, 0.0f, 2.0f);
        look.contrast = std::clamp(look.contrast, 0.5f, 2.0f);
    }
    if (inside) *inside = count;
    return look;
}

} // namespace giant::world
