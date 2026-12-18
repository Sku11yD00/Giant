#include "camera_rigs.h"

#include "giant/core/math.h"
#include "giant/sim/physics.h"

#include <algorithm>
#include <cmath>

namespace giant::editor {

namespace {

constexpr double k_pi = 3.14159265358979323846;
constexpr double k_rad = k_pi / 180.0;

// -180 to 180.
float wrap(float degrees) {
    float d = std::fmod(degrees, 360.0f);
    if (d > 180.0f) d -= 360.0f;
    if (d < -180.0f) d += 360.0f;
    return d;
}

// Where a camera at yaw and pitch (degrees) looks.
DVec3 forward(double yaw, double pitch) {
    const double cp = std::cos(pitch * k_rad);
    return {-std::sin(yaw * k_rad) * cp, std::sin(pitch * k_rad), -std::cos(yaw * k_rad) * cp};
}

// The yaw and pitch that look along `d`.
std::pair<float, float> look_along(const DVec3& d, float yaw_now, float pitch_now) {
    const double flat = std::sqrt(d.x * d.x + d.z * d.z);
    if (!(flat > 1e-6) && !(std::abs(d.y) > 1e-6)) return {yaw_now, pitch_now};
    // (Within 5 degrees of straight up or down the yaw is kept: one passing under a fixed rig does not spin it.)
    const float yaw = flat > 0.087 * std::abs(d.y) ? static_cast<float>(std::atan2(-d.x, -d.z) / k_rad) : yaw_now;
    const float pitch = static_cast<float>(std::atan2(d.y, flat) / k_rad);
    return {yaw, std::clamp(pitch, -89.0f, 89.0f)};
}

// How far a lag of `seconds` comes in `dt` (1: all the way).
double ease(float seconds, float dt) { return seconds > 0.0f ? 1.0 - std::exp(-static_cast<double>(dt) / seconds) : 1.0; }

// Smooth noise about -1 to 1 (a few sines at unrelated rates; `k` picks the channel).
float noise(double t, double k) {
    return static_cast<float>(0.5 * std::sin(t * 1.00 + k * 1.7) + 0.3 * std::sin(t * 2.31 + k * 4.1) + 0.2 * std::sin(t * 4.77 + k * 2.3));
}

bool finite(const DVec3& p) { return std::isfinite(p.x) && std::isfinite(p.y) && std::isfinite(p.z); }

float smooth(float t) {
    t = std::clamp(t, 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}

// (`b_yaw`: b's yaw unwrapped against a's, its way round chosen once for the whole blend.)
CameraRigs::Pose mix(const CameraRigs::Pose& a, const CameraRigs::Pose& b, float b_yaw, float w) {
    CameraRigs::Pose p;
    p.position = a.position + (b.position - a.position) * static_cast<double>(w);
    p.yaw = wrap(a.yaw + (b_yaw - a.yaw) * w);
    p.pitch = a.pitch + (b.pitch - a.pitch) * w;
    p.fov = a.fov + (b.fov - a.fov) * w;
    return p;
}

const world::CameraRig* find(const world::Scene& scene, const std::string& name) {
    for (const world::CameraRig& r : scene.camera_rigs) {
        if (r.name == name) return &r;
    }
    return nullptr;
}

} // namespace

float CameraRigs::blended() const {
    if (m_from_pending) return 0.0f;
    if (!m_from || m_blend <= 0.0f) return 1.0f;
    return std::clamp(m_blend_t / m_blend, 0.0f, 1.0f);
}

bool CameraRigs::use(const world::Scene& scene, const std::string& name, float blend) {
    if (!name.empty() && find(scene, name) == nullptr) return false;
    if (name == m_active) return true; // (already: its blend goes on)
    m_from_driven = drives();
    m_active.assign(name);
    m_from = m_last; // (from where the view is: before the first apply, from the next frame's)
    m_from_pending = !m_last.has_value();
    m_to_yaw.reset();
    m_from_sway = m_sway_now;
    m_blend = std::clamp(blend, 0.0f, k_most_blend);
    m_blend_t = 0.0f;
    m_rig_started = false;
    m_rig_time = 0.0;
    m_rig_last.reset();
    return true;
}

void CameraRigs::shake(float strength, float seconds, float hz) {
    if (!std::isfinite(strength) || !std::isfinite(seconds) || !std::isfinite(hz)) return;
    // (Over whichever ends later: a knock while a longer shake goes on does not cut that one short, nor is it
    // stretched by one nearly over.)
    const float left = m_trauma > 0.0f ? m_trauma / m_trauma_fade : 0.0f;
    const float now = std::min(1.0f, m_trauma + std::clamp(strength, 0.0f, 1.0f));
    m_trauma_fade = now > 0.0f ? now / std::max(left, std::clamp(seconds, 0.05f, 10.0f)) : m_trauma_fade;
    m_trauma = now;
    m_shake_hz = std::clamp(hz, 1.0f, 60.0f);
}

void CameraRigs::stop() {
    m_active.clear();
    m_from.reset();
    m_from_pending = false;
    m_to_yaw.reset();
    m_from_sway = 0.0f;
    m_sway_now = 0.0f;
    m_shown = false;
    m_last.reset();
    m_rig_started = false;
    m_rig_last.reset();
    m_base_fov.reset();
    m_trauma = 0.0f;
}

std::optional<CameraRigs::Pose> CameraRigs::rig_pose(const world::Scene& scene, const world::CameraRig& rig,
                                                     const RigTargets& targets, float dt) {
    // What it follows: where its origin is drawn, which way it faces, how big it is.
    std::optional<DVec3> at;
    float facing = 0.0f;
    double size = 1.0;
    if (rig.target == 0) {
        at = targets.player_feet;
        facing = targets.player_yaw;
    } else {
        const world::Transform* t = drawn_pose(targets.drawn, rig.target);
        if (t == nullptr) {
            if (const world::Entity* e = scene.find(rig.target)) t = &e->transform;
        }
        if (t != nullptr) {
            at = t->position;
            const Vec3 front = rotate(t->rotation, Vec3{0.0f, 0.0f, 1.0f}); // (an entity's front is its +z)
            facing = look_along({front.x, 0.0, front.z}, 0.0f, 0.0f).first;
            const double s = std::abs(static_cast<double>(t->scale.y));
            if (std::isfinite(s)) size = std::clamp(s, 0.01, 100000.0);
        }
    }
    if (!rig.scale_with_target) size = 1.0;
    if (!std::isfinite(facing)) facing = m_rig_facing;
    if (rig.kind == world::CameraRigKind::fixed && !rig.look_at) {
        at = at.value_or(rig.position); // (looking its own way: what it follows is not needed)
    }
    if (!at || !finite(*at)) return m_rig_last; // (gone, or no player: held where it was)
    const DVec3 lift{rig.look_offset.x * size, rig.look_offset.y * size, rig.look_offset.z * size};
    // What it follows, lagging (follow: its place and its facing apart, so a quick turn swings the camera
    // round it rather than through it; orbit: its place). A fixed rig stands where it is put.
    if (!m_rig_started) {
        m_rig_at = *at;
        m_rig_facing = facing;
        m_rig_clear = 1.0f;
    } else {
        const double k = ease(rig.damping, dt);
        m_rig_at = m_rig_at + (*at - m_rig_at) * k;
        m_rig_facing = wrap(m_rig_facing + wrap(facing - m_rig_facing) * static_cast<float>(k));
    }
    DVec3 pivot = m_rig_at + lift;
    DVec3 want{};
    switch (rig.kind) {
    case world::CameraRigKind::follow: {
        const DVec3 ahead = forward(m_rig_facing, 0.0);
        const DVec3 right{-ahead.z, 0.0, ahead.x};
        want = m_rig_at + (right * static_cast<double>(rig.offset.x) + DVec3{0.0, rig.offset.y, 0.0} + ahead * static_cast<double>(rig.offset.z)) * size;
        break;
    }
    case world::CameraRigKind::orbit: {
        const double round = static_cast<double>(rig.yaw_degrees) + static_cast<double>(rig.orbit_speed) * m_rig_time;
        want = pivot - forward(round, -static_cast<double>(rig.pitch_degrees)) * (static_cast<double>(rig.distance) * size);
        break;
    }
    case world::CameraRigKind::fixed:
        want = rig.position;
        pivot = *at + lift; // (looked at where it is: the look's own lag is enough)
        break;
    }
    DVec3 stand = want;
    // Kept out of the fixed world between what it looks at and itself, not its target's own bodies: in at once
    // (never through a wall), easing back out (no pop as a pillar goes by). A hit where the ray starts (what it looks
    // at is inside something) is not one.
    if (rig.collide && rig.kind != world::CameraRigKind::fixed && targets.physics != nullptr) {
        const DVec3 along = want - pivot;
        const double span = std::sqrt(along.x * along.x + along.y * along.y + along.z * along.z);
        float clear = 1.0f;
        if (span > static_cast<double>(k_nearest)) {
            const Vec3 way{static_cast<float>(along.x / span), static_cast<float>(along.y / span), static_cast<float>(along.z / span)};
            sim::PhysicsWorld::RayFilter fixed;
            fixed.fixed_only = true;
            const u64 own = rig.target;
            if (own != 0) fixed.accept = [own](sim::BodyId, u64 user) { return user != own; };
            if (const auto hit = targets.physics->raycast(pivot, way, span + 1.5, fixed); hit && hit->distance > 1e-3) {
                // (Further off along a line that meets the face at a shallow angle: k_clear off the face itself.)
                const float square = std::abs(way.x * hit->normal.x + way.y * hit->normal.y + way.z * hit->normal.z);
                const double keep = std::min(static_cast<double>(k_clear) / static_cast<double>(std::max(square, 1e-3f)), 1.5);
                const double room = std::max(static_cast<double>(k_nearest), hit->distance - keep);
                clear = static_cast<float>(std::clamp(room / span, 0.0, 1.0));
            }
        }
        m_rig_clear = !m_rig_started || clear < m_rig_clear
                          ? clear
                          : m_rig_clear + (clear - m_rig_clear) * static_cast<float>(ease(std::max(rig.damping, 0.25f), dt));
        stand = pivot + along * static_cast<double>(m_rig_clear);
    } else {
        m_rig_clear = 1.0f; // (turned back on: from no hit, not from what it last had)
    }
    // Where it would look.
    float yaw = rig.yaw_degrees;
    float pitch = rig.pitch_degrees;
    if (rig.kind != world::CameraRigKind::fixed || rig.look_at) {
        const auto [y, p] = look_along(pivot - stand, m_rig_started ? m_rig_yaw : 0.0f, m_rig_started ? m_rig_pitch : 0.0f);
        yaw = y;
        pitch = p;
    }
    if (!m_rig_started) {
        m_rig_yaw = yaw;
        m_rig_pitch = pitch;
        m_rig_started = true;
    } else {
        const float k = static_cast<float>(ease(rig.look_damping, dt));
        m_rig_yaw = wrap(m_rig_yaw + wrap(yaw - m_rig_yaw) * k);
        m_rig_pitch += (pitch - m_rig_pitch) * k;
    }
    m_rig_time += static_cast<double>(dt);
    Pose pose{stand, m_rig_yaw, m_rig_pitch, rig.fov_degrees};
    m_rig_last = pose;
    return pose;
}

void CameraRigs::apply(const world::Scene& scene, const RigTargets& targets, EditorCamera& camera, double seconds) {
    const float dt = static_cast<float>(std::isfinite(seconds) ? std::clamp(seconds, 0.0, 0.25) : 0.0);
    // The view's own field of view: what it had before the rigs took it, or what someone set since.
    if (!m_base_fov || camera.vertical_fov_degrees != m_written_fov) m_base_fov = camera.vertical_fov_degrees;
    const Pose player{camera.position, camera.yaw_degrees, camera.pitch_degrees, *m_base_fov};
    if (m_from_pending) {
        m_from = player;
        m_from_pending = false;
        m_from_driven = false;
    }
    // (Taken away while in use: back to the player's eyes, quickly.)
    if (!m_active.empty() && find(scene, m_active) == nullptr) (void)use(scene, {}, 0.5f);
    Pose to = player;
    float sway = 0.0f;
    m_shown = false;
    if (!m_active.empty()) {
        const world::CameraRig& rig = *find(scene, m_active);
        if (const auto pose = rig_pose(scene, rig, targets, dt)) {
            to = *pose;
            if (to.fov <= 0.0f) to.fov = *m_base_fov;
            sway = rig.sway;
            m_shown = true;
        }
    }
    m_blend_t += dt;
    Pose out = to;
    if (m_from) {
        // The goal's yaw kept on the side it was first reached on (one going round past behind does not flip the blend).
        m_to_yaw = m_to_yaw ? *m_to_yaw + wrap(to.yaw - *m_to_yaw) : m_from->yaw + wrap(to.yaw - m_from->yaw);
        const float w = smooth(blended());
        out = mix(*m_from, to, *m_to_yaw, w);
        sway = m_from_sway + (sway - m_from_sway) * w;
        if (blended() >= 1.0f) {
            m_from.reset();
            m_to_yaw.reset();
        }
    }
    m_sway_now = sway;
    m_last = out; // (unshaken: a blend starts from here)
    // Shaken: trauma squared at its rate, and a rig's steady sway (about once a second).
    const float felt = m_trauma * m_trauma;
    m_trauma = std::max(0.0f, m_trauma - m_trauma_fade * dt);
    m_shake_phase = std::fmod(m_shake_phase + static_cast<double>(dt) * static_cast<double>(m_shake_hz) * 2.0 * k_pi, 2.0e4 * k_pi);
    m_sway_phase = std::fmod(m_sway_phase + static_cast<double>(dt) * 2.0 * k_pi, 2.0e4 * k_pi);
    if (felt > 0.0f || sway > 0.0f) {
        const double t = m_shake_phase;
        const double slow = m_sway_phase;
        out.yaw = wrap(out.yaw + k_shake_degrees * felt * noise(t, 1.0) + sway * noise(slow, 5.0));
        out.pitch = std::clamp(out.pitch + k_shake_degrees * felt * noise(t, 2.0) + sway * noise(slow, 6.0), -89.0f, 89.0f);
        out.position = out.position + DVec3{noise(t, 3.0), noise(t, 4.0), noise(t, 7.0)} * static_cast<double>(k_shake_metres * felt);
    }
    camera.position = out.position;
    camera.yaw_degrees = out.yaw;
    camera.pitch_degrees = out.pitch;
    camera.vertical_fov_degrees = out.fov;
    m_written_fov = out.fov;
}

} // namespace giant::editor
