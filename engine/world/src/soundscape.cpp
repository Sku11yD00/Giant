#include "giant/world/soundscape.h"

#include "giant/world/scene.h"

#include <algorithm>
#include <cmath>

namespace giant::world {

namespace {

std::string name_problem(const std::string& name, usize most = k_max_name_bytes, const char* what = "name") {
    if (name.empty() || name.size() > most) {
        return std::string("a ") + what + " of 1 to " + std::to_string(most) + " bytes is needed";
    }
    if (std::any_of(name.begin(), name.end(), [](char c) { return static_cast<unsigned char>(c) < 0x20 || c == 0x7f; })) {
        return std::string("its ") + what + " must be one line, without control characters";
    }
    return {};
}

bool place_ok(const DVec3& p) {
    return std::isfinite(p.x) && std::isfinite(p.y) && std::isfinite(p.z) && std::abs(p.x) <= 1e8 && std::abs(p.y) <= 1e8 &&
           std::abs(p.z) <= 1e8;
}

bool within(float v, float lo, float hi) { return v >= lo && v <= hi; } // (false for NaN)

} // namespace

const char* to_string(ReverbShape shape) { return shape == ReverbShape::box ? "box" : "sphere"; }

std::optional<ReverbShape> reverb_shape_from_string(std::string_view name) {
    if (name == "box") return ReverbShape::box;
    if (name == "sphere") return ReverbShape::sphere;
    return std::nullopt;
}

std::string sound_emitter_problem(const SoundEmitter& e) {
    if (std::string bad = name_problem(e.name); !bad.empty()) return bad;
    if (std::string bad = name_problem(e.sound, k_max_sound_name_bytes, "sound's name"); !bad.empty()) return bad;
    if (!place_ok(e.position)) return "its position must be finite, within 1e8 m";
    if (e.entity > k_max_any_entity_id) return "its entity id is too large";
    if (!within(e.loudness, 0.0f, k_max_sound_loudness)) return "its loudness must be 0 to 100";
    if (!within(e.reach, 1.0f, k_max_sound_reach)) return "its reach must be 1 to 5000 m";
    if (!within(e.size, 0.0f, 100.0f)) return "its size must be 0 to 100 m";
    if (!within(e.through, 0.0f, 1.0f)) return "`through` must be 0 to 1";
    return {};
}

std::string reverb_zone_problem(const ReverbZone& z) {
    if (std::string bad = name_problem(z.name); !bad.empty()) return bad;
    if (!place_ok(z.position)) return "its position must be finite, within 1e8 m";
    for (const float v : {z.size.x, z.size.y, z.size.z}) {
        if (!within(v, 0.01f, k_max_reverb_zone_size)) return "its size must be 0.01 to 100000 m";
    }
    if (!within(z.yaw_degrees, -360.0f, 360.0f)) return "its yaw must be -360 to 360 degrees";
    if (!within(z.seconds, 0.1f, k_max_reverb_seconds)) return "its seconds must be 0.1 to 12";
    if (!within(z.wet, 0.0f, 2.0f)) return "its wet must be 0 to 2";
    if (!within(z.blend, 0.0f, 100.0f)) return "its blend must be 0 to 100 m";
    return {};
}

double reverb_zone_depth(const ReverbZone& zone, const DVec3& point) {
    const DVec3 d = point - zone.position;
    if (zone.shape == ReverbShape::sphere) {
        return 0.5 * static_cast<double>(zone.size.x) - std::sqrt(d.x * d.x + d.y * d.y + d.z * d.z);
    }
    // (Turned back by its yaw, about up: +yaw turns -Z towards -X, as a camera's.)
    const double a = static_cast<double>(zone.yaw_degrees) * 3.14159265358979323846 / 180.0;
    const double c = std::cos(a), s = std::sin(a);
    const double x = c * d.x - s * d.z;
    const double z = s * d.x + c * d.z;
    return std::min({0.5 * zone.size.x - std::abs(x), 0.5 * zone.size.y - std::abs(d.y), 0.5 * zone.size.z - std::abs(z)});
}

float reverb_zone_weight(const ReverbZone& zone, const DVec3& point) {
    const double depth = reverb_zone_depth(zone, point);
    if (!(depth >= 0.0)) return 0.0f; // (outside, or not a number)
    // (Its middle is as deep as it gets: a blend past that is cut to it.)
    const double middle = zone.shape == ReverbShape::sphere ? 0.5 * zone.size.x
                                                            : 0.5 * std::min({zone.size.x, zone.size.y, zone.size.z});
    const double blend = std::min(static_cast<double>(zone.blend), middle);
    if (blend <= 0.0) return 1.0f;
    return static_cast<float>(std::min(depth / blend, 1.0));
}

} // namespace giant::world
