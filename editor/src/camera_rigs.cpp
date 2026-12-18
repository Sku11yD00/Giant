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
    const float yaw = flat > 1e-6 ? static_cast<float>(std::atan2(-d.x, -d.z) / k_rad) : yaw_now; // (straight up or down: kept)
    const float pitch = static_cast<float>(std::atan2(d.y, flat) / k_rad);
    return {yaw, std::clamp(pitch, -89.0f, 89.0f)};
}

// How far a lag of `seconds` comes in `dt` (1: all the way).
double ease(float seconds, float dt) { return seconds > 0.0f ? 1.0 - std::exp(-static_cast<double>(dt) / seconds) : 1.0; }

// Smooth noise about -1 to 1 (a few sines at unrelated rates; `k` picks the channel).
float noise(double t, double k) {
    return static_cast<float>(0.5 * std::sin(t * 1.00 + k * 1.7) + 0.3 * std::sin(t * 2.31 + k * 4.1) + 0.2 * std::sin(t * 4.77 + k * 2.3));
}

float smooth(float t) {
    t = std::clamp(t, 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}

CameraRigs::Pose mix(const CameraRigs::Pose& a, const CameraRigs::Pose& b, float w) {
    CameraRigs::Pose p;
    p.position = a.position + (b.position - a.position) * static_cast<double>(w);
    p.yaw = wrap(a.yaw + wrap(b.yaw - a.yaw) * w);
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
    if (!m_from || m_blend <= 0.0f) return 1.0f;
    return std::clamp(m_blend_t / m_blend, 0.0f, 1.0f);
}

bool CameraRigs::use(const world::Scene& scene, const std::string& name, float blend) {
    if (!name.empty() && find(scene, name) == nullptr) return false;
    if (name == m_active) return true; // (already: its blend goes on)
    m_active = name;
    m_from = m_last; // (from where the view is: none before the first apply, then it starts there)
    m_blend = std::clamp(blend, 0.0f, k_most_blend);
    m_blend_t = 0.0f;
    m_rig_started = false;
    m_rig_time = 0.0;
    m_rig_last.reset();
    return true;
}

void CameraRigs::shake(float strength, float seconds, float hz) {
    m_trauma = std::min(1.0f, m_trauma + std::clamp(strength, 0.0f, 1.0f));
    m_trauma_fade = 1.0f / std::clamp(seconds, 0.05f, 10.0f);
    m_shake_hz = std::clamp(hz, 1.0f, 60.0f);
}

void CameraRigs::stop() {
    m_active.clear();
    m_from.reset();
    m_last.reset();
    m_rig_started = false;
    m_rig_last.reset();
    m_base_fov.reset();
    m_trauma = 0.0f;
    m_time = 0.0;
}

std::optional<CameraRigs::Pose> CameraRigs::rig_pose(const world::Scene& scene, const world::CameraRig& rig,
                                                     const RigTargets& targets, float dt) {
    // What it follows: where its feet (origin) are and which way it faces.
    std::optional<DVec3> at;
    float facing = 0.0f;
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
        }
    }
    if (!at) return m_rig_last; // (gone, or no player: held where it was)
    const DVec3 pivot = *at + DVec3{rig.look_offset.x, rig.look_offset.y, rig.look_offset.z};
    // Where it would stand.
    DVec3 want{};
    switch (rig.kind) {
    case world::CameraRigKind::follow: {
        const DVec3 ahead = forward(facing, 0.0);
        const DVec3 right{-ahead.z, 0.0, ahead.x};
        want = *at + right * static_cast<double>(rig.offset.x) + DVec3{0.0, rig.offset.y, 0.0} + ahead * static_cast<double>(rig.offset.z);
        break;
    }
    case world::CameraRigKind::orbit: {
        const double round = static_cast<double>(rig.yaw_degrees) + static_cast<double>(rig.orbit_speed) * m_rig_time;
        want = pivot - forward(round, -static_cast<double>(rig.pitch_degrees)) * static_cast<double>(rig.distance);
        break;
    }
    case world::CameraRigKind::fixed: want = rig.position; break;
    }
    if (!m_rig_started) {
        m_rig_at = want;
    } else {
        m_rig_at = m_rig_at + (want - m_rig_at) * ease(rig.damping, dt);
    }
    DVec3 stand = m_rig_at;
    // Kept out of the fixed world between what it looks at and itself (at once: never through a wall).
    if (rig.collide && targets.physics != nullptr) {
        const DVec3 along = stand - pivot;
        const double span = std::sqrt(along.x * along.x + along.y * along.y + along.z * along.z);
        if (span > static_cast<double>(k_nearest)) {
            const Vec3 way{static_cast<float>(along.x / span), static_cast<float>(along.y / span), static_cast<float>(along.z / span)};
            sim::PhysicsWorld::RayFilter fixed;
            fixed.fixed_only = true;
            if (const auto hit = targets.physics->raycast(pivot, way, span + static_cast<double>(k_clear), fixed)) {
                const double keep = std::max(static_cast<double>(k_nearest), hit->distance - static_cast<double>(k_clear));
                if (keep < span) stand = pivot + along * (keep / span);
            }
        }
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
    const float dt = static_cast<float>(std::clamp(seconds, 0.0, 0.25));
    m_time += static_cast<double>(dt);
    // The view's own field of view: what it had before the rigs took it, or what someone set since.
    if (!m_base_fov || camera.vertical_fov_degrees != m_written_fov) m_base_fov = camera.vertical_fov_degrees;
    const Pose player{camera.position, camera.yaw_degrees, camera.pitch_degrees, *m_base_fov};
    // (Taken away while in use: back to the player's eyes, quickly.)
    if (!m_active.empty() && find(scene, m_active) == nullptr) (void)use(scene, {}, 0.5f);
    Pose to = player;
    float sway = 0.0f;
    if (!m_active.empty()) {
        const world::CameraRig& rig = *find(scene, m_active);
        if (const auto pose = rig_pose(scene, rig, targets, dt)) {
            to = *pose;
            if (to.fov <= 0.0f) to.fov = *m_base_fov;
        }
        sway = rig.sway;
    }
    m_blend_t += dt;
    Pose out = to;
    if (m_from) {
        const float w = smooth(blended());
        out = mix(*m_from, to, w);
        if (blended() >= 1.0f) m_from.reset();
    }
    m_last = out; // (unshaken: a blend starts from here)
    // Shaken: trauma squared, and a rig's steady sway.
    const float felt = m_trauma * m_trauma;
    m_trauma = std::max(0.0f, m_trauma - m_trauma_fade * dt);
    if (felt > 0.0f || sway > 0.0f) {
        const double t = m_time * static_cast<double>(m_shake_hz);
        const double slow = m_time * 0.6;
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
