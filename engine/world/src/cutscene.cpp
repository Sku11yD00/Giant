#include "giant/world/cutscene.h"
#include "giant/world/scene.h"

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace giant::world {

// Clips and speeds as play_animation takes them.
static_assert(k_max_cutscene_clip_bytes == k_max_name_bytes);
static_assert(k_max_cutscene_clip_speed == k_max_animation_speed);

namespace {

std::string range_text(double minimum, double maximum) {
    char text[64];
    std::snprintf(text, sizeof(text), "from %g to %g", minimum, maximum);
    return text;
}

// Empty when `v` is finite and within [minimum, maximum]; else `what` and why.
// (What is wrong is said only when something is: a valid cutscene builds no text.)
std::string number(const char* what, double v, double minimum, double maximum) {
    if (!std::isfinite(v) || v < minimum || v > maximum) return std::string(what) + " must be " + range_text(minimum, maximum);
    return {};
}

std::string point(const char* what, const DVec3& v) {
    for (const double c : {v.x, v.y, v.z}) {
        if (!std::isfinite(c) || std::fabs(c) > k_max_cutscene_reach) {
            return std::string(what) + " values must be " + range_text(-k_max_cutscene_reach, k_max_cutscene_reach);
        }
    }
    return {};
}

// What is wrong with a look_at: an entity's id, or a point within reach.
std::string look(const CameraLook& l) {
    if (l.kind == CameraLook::Kind::entity && l.entity == 0) return ".look_at must be an entity's id";
    if (l.kind == CameraLook::Kind::entity && l.offset) return point(".look_at.offset", *l.offset);
    if (l.kind == CameraLook::Kind::point) return point(".look_at", l.point);
    return {};
}

// A key's time: within the cutscene, after the one before.
std::string key_time(double t, double seconds, const double* before) {
    if (std::string bad = number(".t", t, 0.0, seconds); !bad.empty()) return bad + " (the cutscene's seconds)";
    if (before != nullptr && !(t > *before)) return ".t must be later than the key before (keys in time order, no two at once)";
    return {};
}

std::string event_time(double t, double seconds, const double* before) {
    if (std::string bad = number(".t", t, 0.0, seconds); !bad.empty()) return bad + " (the cutscene's seconds)";
    if (before != nullptr && t < *before) return ".t must not be before the one before (events in time order)";
    return {};
}

// "list[i]" (and ".keys[k]"), for a message about one.
std::string where(const char* list, usize i) { return std::string(list) + "[" + std::to_string(i) + "]"; }

double eased(CutsceneEase ease, double u) {
    u = std::clamp(u, 0.0, 1.0);
    return ease == CutsceneEase::smooth ? u * u * (3.0 - 2.0 * u) : u;
}

// The stretch `t` is in and how far along it (eased); `u` 0 holds the key
// (before the first, at or after the last).
template <typename Key>
usize locate(std::span<const Key> keys, double t, double& u) {
    const usize i = cutscene_segment(keys, t);
    u = 0.0;
    if (i + 1 < keys.size() && t > keys[i].t) {
        const double span = keys[i + 1].t - keys[i].t;
        u = eased(keys[i].ease, span > 0.0 ? (t - keys[i].t) / span : 1.0);
    }
    return i;
}

// The keys' positions round the stretch from i to i + 1 (the ends reflected).
template <typename Key>
DVec3 curve(std::span<const Key> keys, usize i, double u) {
    if (i + 1 >= keys.size() || u <= 0.0) return keys[i].position;
    const DVec3& p1 = keys[i].position;
    const DVec3& p2 = keys[i + 1].position;
    const DVec3 p0 = i > 0 ? keys[i - 1].position : p1 * 2.0 - p2;
    const DVec3 p3 = i + 2 < keys.size() ? keys[i + 2].position : p2 * 2.0 - p1;
    return centripetal_catmull_rom(p0, p1, p2, p3, u);
}

// The shortest way from a to b (degrees), wrapped to -180 to 180.
float turn_between(float a, float b, double u) {
    const double d = std::remainder(static_cast<double>(b) - static_cast<double>(a), 360.0);
    return static_cast<float>(std::remainder(static_cast<double>(a) + d * u, 360.0));
}

Quat slerp(const Quat& a, Quat b, float u) {
    float d = a.x * b.x + a.y * b.y + a.z * b.z + a.w * b.w;
    if (d < 0.0f) { // the short way round
        b = {-b.x, -b.y, -b.z, -b.w};
        d = -d;
    }
    float wa = 1.0f - u, wb = u;
    if (d < 0.9995f) {
        const float angle = std::acos(std::clamp(d, -1.0f, 1.0f));
        const float s = std::sin(angle);
        wa = std::sin(wa * angle) / s;
        wb = std::sin(wb * angle) / s;
    }
    return normalize(Quat{a.x * wa + b.x * wb, a.y * wa + b.y * wb, a.z * wa + b.z * wb, a.w * wa + b.w * wb});
}

} // namespace

const char* to_string(CutsceneEase ease) { return ease == CutsceneEase::smooth ? "smooth" : "linear"; }

std::optional<CutsceneEase> cutscene_ease_from_string(std::string_view name) {
    if (name == "linear") return CutsceneEase::linear;
    if (name == "smooth") return CutsceneEase::smooth;
    return std::nullopt;
}

const char* to_string(CutsceneEnd end) {
    switch (end) {
    case CutsceneEnd::hold: return "hold";
    case CutsceneEnd::loop: return "loop";
    case CutsceneEnd::stop: break;
    }
    return "stop";
}

std::optional<CutsceneEnd> cutscene_end_from_string(std::string_view name) {
    if (name == "stop") return CutsceneEnd::stop;
    if (name == "hold") return CutsceneEnd::hold;
    if (name == "loop") return CutsceneEnd::loop;
    return std::nullopt;
}

bool cutscene_name_ok(std::string_view name) { return !name.empty() && name.size() <= k_max_cutscene_name_bytes; }

std::optional<std::string> check_cutscene(const Cutscene& c) {
    if (!cutscene_name_ok(c.name)) return "name must be 1 to " + std::to_string(k_max_cutscene_name_bytes) + " bytes";
    if (!std::isfinite(c.seconds) || c.seconds < k_min_cutscene_seconds || c.seconds > k_max_cutscene_seconds) {
        return "seconds must be " + range_text(k_min_cutscene_seconds, k_max_cutscene_seconds);
    }
    if (std::string bad = look(c.look_at); !bad.empty()) return bad.substr(1);
    if (c.look_at.kind == CameraLook::Kind::own) return "look_at \"own\" is a camera key's (the cutscene's is an entity, a point or none)";
    if (c.camera.size() > k_max_cutscene_keys) return "camera must have at most " + std::to_string(k_max_cutscene_keys) + " keys";
    for (usize i = 0; i < c.camera.size(); ++i) {
        const CameraKey& k = c.camera[i];
        std::string bad = key_time(k.t, c.seconds, i > 0 ? &c.camera[i - 1].t : nullptr);
        if (bad.empty()) bad = point(".position", k.position);
        if (bad.empty()) bad = number(".yaw", k.yaw_degrees, -360, 360);
        if (bad.empty()) bad = number(".pitch", k.pitch_degrees, -89, 89);
        if (bad.empty() && (!std::isfinite(k.fov_degrees) ||
                            (k.fov_degrees != 0.0f && (k.fov_degrees < k_min_cutscene_fov || k.fov_degrees > k_max_cutscene_fov)))) {
            bad = ".vertical_fov_degrees must be " + range_text(k_min_cutscene_fov, k_max_cutscene_fov);
        }
        if (bad.empty() && (k.fov_degrees != 0.0f) != (c.camera[0].fov_degrees != 0.0f)) {
            bad = ".vertical_fov_degrees must be given on every camera key or none";
        }
        if (bad.empty() && (!std::isfinite(k.focus) ||
                            (k.focus != 0.0f && (k.focus < k_min_cutscene_focus || k.focus > k_max_cutscene_focus)))) {
            bad = ".focus must be " + range_text(k_min_cutscene_focus, k_max_cutscene_focus);
        }
        if (bad.empty() && (k.focus != 0.0f) != (c.camera[0].focus != 0.0f)) {
            bad = ".focus must be given on every camera key or none";
        }
        if (bad.empty()) bad = number(".focus_blur", k.focus_blur, 0, 1);
        if (bad.empty() && k.focus == 0.0f && k.focus_blur != CameraKey{}.focus_blur) bad = ".focus_blur needs focus";
        if (bad.empty()) bad = look(k.look_at);
        if (!bad.empty()) return where("camera", i) + bad;
    }
    if (c.tracks.size() > k_max_cutscene_tracks) return "tracks must be at most " + std::to_string(k_max_cutscene_tracks);
    usize keys = 0;
    for (usize i = 0; i < c.tracks.size(); ++i) {
        const EntityTrack& tr = c.tracks[i];
        if (tr.entity == 0) return where("tracks", i) + ".entity must be an entity's id";
        for (usize j = 0; j < i; ++j) {
            if (c.tracks[j].entity == tr.entity) return where("tracks", i) + ".entity " + std::to_string(tr.entity) + " has a track already";
        }
        if (tr.keys.empty() || tr.keys.size() > k_max_cutscene_keys) {
            return where("tracks", i) + ".keys must be 1 to " + std::to_string(k_max_cutscene_keys);
        }
        keys += tr.keys.size();
        if (keys > k_max_cutscene_track_keys) {
            return "tracks must have at most " + std::to_string(k_max_cutscene_track_keys) + " keys in all";
        }
        for (usize k = 0; k < tr.keys.size(); ++k) {
            const EntityKey& key = tr.keys[k];
            std::string bad = key_time(key.t, c.seconds, k > 0 ? &tr.keys[k - 1].t : nullptr);
            if (bad.empty()) bad = point(".position", key.position);
            const Quat& q = key.rotation;
            const float len = std::sqrt(q.x * q.x + q.y * q.y + q.z * q.z + q.w * q.w);
            if (bad.empty() && (!std::isfinite(len) || std::fabs(len - 1.0f) > 1e-3f)) bad = ".rotation must be a unit quaternion";
            for (const float s : {key.scale.x, key.scale.y, key.scale.z}) {
                if (bad.empty() && (!std::isfinite(s) || s < 0.0001f || s > 1e6f)) bad = ".scale values must be from 0.0001 to 1e+06";
            }
            if (!bad.empty()) return where("tracks", i) + where(".keys", k) + bad;
        }
    }
    if (c.clips.size() > k_max_cutscene_events) return "clips must be at most " + std::to_string(k_max_cutscene_events);
    for (usize i = 0; i < c.clips.size(); ++i) {
        const ClipEvent& e = c.clips[i];
        std::string bad = event_time(e.t, c.seconds, i > 0 ? &c.clips[i - 1].t : nullptr);
        if (bad.empty() && e.entity == 0) bad = ".entity must be an entity's id";
        if (bad.empty() && (e.clip.empty() || e.clip.size() > k_max_cutscene_clip_bytes)) {
            bad = ".clip must be 1 to " + std::to_string(k_max_cutscene_clip_bytes) + " bytes";
        }
        if (bad.empty()) bad = number(".blend_seconds", e.blend_seconds, 0, k_max_cutscene_blend);
        if (bad.empty()) bad = number(".speed", e.speed, -k_max_cutscene_clip_speed, k_max_cutscene_clip_speed);
        if (!bad.empty()) return where("clips", i) + bad;
    }
    if (c.sounds.size() > k_max_cutscene_events) return "sounds must be at most " + std::to_string(k_max_cutscene_events);
    for (usize i = 0; i < c.sounds.size(); ++i) {
        const SoundEvent& e = c.sounds[i];
        std::string bad = event_time(e.t, c.seconds, i > 0 ? &c.sounds[i - 1].t : nullptr);
        if (bad.empty() && (e.sound.empty() || e.sound.size() > k_max_cutscene_sound_bytes)) {
            bad = ".sound must be 1 to " + std::to_string(k_max_cutscene_sound_bytes) + " bytes";
        }
        if (bad.empty()) bad = point(".at", e.at);
        if (bad.empty()) bad = number(".loudness", e.loudness, 0, k_max_cutscene_loudness);
        if (bad.empty() && e.rate != 0.0f) bad = number(".rate", e.rate, k_min_cutscene_sound_rate, k_max_cutscene_sound_rate);
        if (!bad.empty()) return where("sounds", i) + bad;
    }
    return std::nullopt;
}

usize cutscene_keys(const Cutscene& c) {
    usize keys = c.camera.size();
    for (const EntityTrack& t : c.tracks) keys += t.keys.size();
    return keys;
}

usize cutscene_events(const Cutscene& c) { return c.clips.size() + c.sounds.size(); }

std::optional<std::string> check_cutscene_totals(std::span<const Cutscene> cutscenes) {
    usize keys = 0, events = 0;
    for (const Cutscene& c : cutscenes) {
        keys += cutscene_keys(c);
        events += cutscene_events(c);
    }
    if (keys > k_max_scene_cutscene_keys) {
        return "a scene's cutscenes have at most " + std::to_string(k_max_scene_cutscene_keys) + " keys in all (this would be " +
               std::to_string(keys) + ")";
    }
    if (events > k_max_scene_cutscene_events) {
        return "a scene's cutscenes have at most " + std::to_string(k_max_scene_cutscene_events) +
               " clips and sounds in all (this would be " + std::to_string(events) + ")";
    }
    return std::nullopt;
}

DVec3 centripetal_catmull_rom(const DVec3& p0, const DVec3& p1, const DVec3& p2, const DVec3& p3, double u) {
    // Worked out about p1 (positions far out keep their millimetres).
    const DVec3 b = p2 - p1;
    const double d12 = length(b);
    if (!(d12 > 1e-9)) return p1;
    DVec3 a = p0 - p1;
    DVec3 c = p3 - p1;
    // A point on top of its neighbour is taken as an end (reflected).
    if (!(length(a) > 1e-6 * d12)) a = b * -1.0;
    if (!(length(c - b) > 1e-6 * d12)) c = b * 2.0;
    // Knots spaced by the square root of each stretch's length (Barry and Goldman's pyramid).
    const double t0 = 0.0;
    const double t1 = t0 + std::sqrt(length(a));
    const double t2 = t1 + std::sqrt(d12);
    const double t3 = t2 + std::sqrt(length(c - b));
    const double s = t1 + (t2 - t1) * std::clamp(u, 0.0, 1.0);
    const DVec3 o{};
    const DVec3 a1 = a * ((t1 - s) / (t1 - t0)) + o * ((s - t0) / (t1 - t0));
    const DVec3 a2 = o * ((t2 - s) / (t2 - t1)) + b * ((s - t1) / (t2 - t1));
    const DVec3 a3 = b * ((t3 - s) / (t3 - t2)) + c * ((s - t2) / (t3 - t2));
    const DVec3 b1 = a1 * ((t2 - s) / (t2 - t0)) + a2 * ((s - t0) / (t2 - t0));
    const DVec3 b2 = a2 * ((t3 - s) / (t3 - t1)) + a3 * ((s - t1) / (t3 - t1));
    const DVec3 r = b1 * ((t2 - s) / (t2 - t1)) + b2 * ((s - t1) / (t2 - t1));
    return p1 + r;
}

std::optional<std::pair<float, float>> camera_facing(const DVec3& from, const DVec3& target, float yaw) {
    const DVec3 d = target - from;
    const double flat = std::sqrt(d.x * d.x + d.z * d.z);
    const double height = std::fabs(d.y);
    if (!std::isfinite(flat) || !std::isfinite(d.y) || (flat < 1e-9 && height < 1e-9)) return std::nullopt;
    // (As set_camera's look_at: yaw 0 looks down -Z, 90 to -X. Straight up or down, by how far
    // across against how far up, at any distance: the yaw it had.)
    const bool vertical = flat <= 1e-6 * height;
    const float facing_yaw = vertical ? yaw : radians_to_degrees(static_cast<float>(std::atan2(-d.x, -d.z)));
    const float pitch = radians_to_degrees(static_cast<float>(std::atan2(d.y, flat)));
    return std::pair{facing_yaw, std::clamp(pitch, -89.0f, 89.0f)};
}

std::pair<float, float> camera_key_facing(const CameraKey& k, const CameraLook& fallback, const DVec3& from, double t,
                                          const CameraLookTargets* targets, bool* missing) {
    const CameraLook& l = k.look_at.on() ? k.look_at : fallback;
    const std::pair<float, float> own{k.yaw_degrees, k.pitch_degrees};
    if (!l.aims()) return own; // (none, or the key's own)
    std::optional<DVec3> at;
    if (l.kind == CameraLook::Kind::point) {
        at = l.point;
    } else if (targets != nullptr) {
        at = targets->look_target(l.entity, t, !l.offset.has_value());
        if (at && l.offset) *at += *l.offset;
    }
    std::optional<std::pair<float, float>> facing;
    if (at) facing = camera_facing(from, *at, k.yaw_degrees);
    if (!facing) {
        if (missing != nullptr) *missing = true;
        return own;
    }
    return *facing;
}

CameraPose sample_camera(std::span<const CameraKey> keys, double t) { return sample_camera(keys, t, CameraLook{}, nullptr); }

CameraPose sample_camera(std::span<const CameraKey> keys, double t, const CameraLook& fallback,
                         const CameraLookTargets* targets, bool* missing) {
    double u = 0.0;
    const usize i = locate(keys, t, u);
    const CameraKey& k = keys[i];
    bool lost = false;
    CameraPose pose{k.position, 0.0f, 0.0f, k.fov_degrees, k.focus, k.focus != 0.0f ? k.focus_blur : 0.0f};
    if (u > 0.0) pose.position = curve(keys, i, u);
    // Each key's look from where the camera is now (a target the camera follows stays faced).
    const auto [yaw, pitch] = camera_key_facing(k, fallback, pose.position, t, targets, &lost);
    pose.yaw_degrees = static_cast<float>(std::remainder(static_cast<double>(yaw), 360.0));
    pose.pitch_degrees = pitch;
    if (u > 0.0) {
        const CameraKey& n = keys[i + 1];
        const auto [next_yaw, next_pitch] = camera_key_facing(n, fallback, pose.position, t, targets, &lost);
        pose.yaw_degrees = turn_between(yaw, next_yaw, u);
        pose.pitch_degrees = static_cast<float>(pitch + (next_pitch - pitch) * u);
        pose.fov_degrees = static_cast<float>(k.fov_degrees + (n.fov_degrees - k.fov_degrees) * u);
        if (k.focus > 0.0f && n.focus > 0.0f) {
            // (A focus pull: by ratio, so from 1 m to 100 m passes 10 m half way, as a lens's ring does.)
            pose.focus = static_cast<float>(static_cast<double>(k.focus) * std::pow(static_cast<double>(n.focus) / k.focus, u));
            pose.focus_blur = static_cast<float>(k.focus_blur + (n.focus_blur - k.focus_blur) * u);
        }
    }
    if (missing != nullptr) *missing = lost;
    return pose;
}

CameraPose sample_camera(const Cutscene& cutscene, double t, const CameraLookTargets* targets, bool* missing) {
    return sample_camera(cutscene.camera, t, cutscene.look_at, targets, missing);
}

void sample_track(const EntityTrack& track, double t, TrackPose& out) {
    const std::span<const EntityKey> keys = track.keys;
    double u = 0.0;
    const usize i = locate(keys, t, u);
    const EntityKey& k = keys[i];
    out.position = curve(keys, i, u);
    if (u > 0.0) {
        const EntityKey& n = keys[i + 1];
        const float f = static_cast<float>(u);
        if (track.turns) out.rotation = slerp(k.rotation, n.rotation, f);
        if (track.scales) out.scale = k.scale + (n.scale - k.scale) * f;
    } else {
        if (track.turns) out.rotation = k.rotation;
        if (track.scales) out.scale = k.scale;
    }
}

} // namespace giant::world
