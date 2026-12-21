#include "photo_mode.h"

#include "viewport_camera.h"

#include <algorithm>
#include <cmath>

namespace giant::editor {

namespace {

float kept(float value, float was, float lo, float hi) { return std::isfinite(value) ? std::clamp(value, lo, hi) : was; }

} // namespace

PhotoShot PhotoMode::clamped(PhotoShot shot) const {
    const PhotoShot& was = m_shot;
    if (!std::isfinite(shot.position.x) || !std::isfinite(shot.position.y) || !std::isfinite(shot.position.z)) {
        shot.position = was.position;
    }
    // Within reach of where it began (a ball round it).
    const DVec3 off = shot.position - m_anchor;
    const double far = std::sqrt(off.x * off.x + off.y * off.y + off.z * off.z);
    const double reach = static_cast<double>(m_reach);
    if (far > reach) shot.position = m_anchor + DVec3{off.x * reach / far, off.y * reach / far, off.z * reach / far};
    shot.yaw = std::isfinite(shot.yaw) ? std::remainder(shot.yaw, 360.0f) : was.yaw;
    shot.pitch = kept(shot.pitch, was.pitch, -89.0f, 89.0f);
    shot.tilt = kept(shot.tilt, was.tilt, -k_max_tilt, k_max_tilt);
    shot.fov = kept(shot.fov, was.fov, k_min_fov, k_max_fov);
    if (shot.focus != 0.0f) shot.focus = kept(shot.focus, was.focus, k_min_focus, k_max_focus);
    shot.focus_blur = kept(shot.focus_blur, was.focus_blur, 0.0f, 1.0f);
    return shot;
}

void PhotoMode::begin(const EditorCamera& camera, float reach) {
    m_on = true;
    m_before = camera;
    m_anchor = camera.position;
    m_reach = k_default_reach;
    set_reach(reach);
    m_shot = PhotoShot{};
    m_shot.position = camera.position;
    PhotoShot from;
    from.position = camera.position;
    from.yaw = camera.yaw_degrees;
    from.pitch = camera.pitch_degrees;
    from.fov = camera.vertical_fov_degrees;
    m_shot = clamped(from);
    std::fill(std::begin(m_held), std::end(m_held), false);
    m_fast = false;
    m_look_x = m_look_y = m_wheel = 0.0f;
    m_take = false;
}

void PhotoMode::end(EditorCamera& camera) {
    if (!m_on) return;
    m_on = false;
    m_take = false;
    camera = m_before;
}

void PhotoMode::set_shot(const PhotoShot& shot) { m_shot = clamped(shot); }

void PhotoMode::set_reach(float reach) {
    if (std::isfinite(reach)) m_reach = std::clamp(reach, 0.5f, k_max_reach);
    if (m_on) m_shot = clamped(m_shot);
}

PhotoMode::Asked PhotoMode::handle_input(const std::vector<platform::InputEvent>& events) {
    using platform::InputEvent;
    using platform::Key;
    Asked asked;
    if (!m_on) return asked;
    for (const InputEvent& e : events) {
        switch (e.type) {
        case InputEvent::Type::mouse_move:
            m_look_x += e.dx;
            m_look_y += e.dy;
            break;
        case InputEvent::Type::mouse_wheel: m_wheel += e.y; break;
        case InputEvent::Type::key: {
            const auto hold = [&](usize i) { m_held[i] = e.down; };
            switch (e.key) {
            case Key::w: hold(0); break;
            case Key::s: hold(1); break;
            case Key::a: hold(2); break;
            case Key::d: hold(3); break;
            case Key::q: hold(4); break;
            case Key::e: hold(5); break;
            case Key::z: hold(6); break;
            case Key::c: hold(7); break;
            case Key::left_bracket: hold(8); break;
            case Key::right_bracket: hold(9); break;
            case Key::minus: hold(10); break;
            case Key::equals: hold(11); break;
            case Key::left_shift:
            case Key::right_shift: m_fast = e.down; break;
            default: break;
            }
            if (!e.down || e.repeat) break;
            switch (e.key) {
            case Key::escape: asked.leave = true; break;
            case Key::enter:
            case Key::space: asked.take = true; break;
            case Key::x: m_shot.tilt = 0.0f; break;
            case Key::h: m_shot.hide_ui = !m_shot.hide_ui; break;
            case Key::f: m_shot.focus = m_shot.focus > 0.0f ? 0.0f : k_first_focus; break;
            default: break;
            }
            break;
        }
        case InputEvent::Type::focus:
            if (!e.down) { // (no releases will arrive)
                std::fill(std::begin(m_held), std::end(m_held), false);
                m_fast = false;
            }
            break;
        case InputEvent::Type::mouse_button:
        case InputEvent::Type::mouse_left:
        case InputEvent::Type::text:
        case InputEvent::Type::file_dropped: break;
        }
    }
    if (asked.take) m_take = true;
    return asked;
}

void PhotoMode::update(float seconds) {
    if (!m_on) return;
    const float dt = std::isfinite(seconds) ? std::clamp(seconds, 0.0f, 0.25f) : 0.0f;
    PhotoShot s = m_shot;
    // (Zoomed in, the mouse turns it less: the picture moves as far under the hand.)
    const float turn = k_degrees_per_point * s.fov / 60.0f;
    s.yaw -= m_look_x * turn;
    s.pitch -= m_look_y * turn;
    if (m_wheel != 0.0f) s.fov *= std::pow(k_wheel_zoom, std::clamp(m_wheel, -20.0f, 20.0f));
    m_look_x = m_look_y = m_wheel = 0.0f;
    s.tilt += (m_held[7] ? 1.0f : 0.0f) * k_tilt_per_second * dt - (m_held[6] ? 1.0f : 0.0f) * k_tilt_per_second * dt;
    if (s.focus > 0.0f) {
        const float pull = std::pow(k_focus_per_second, dt);
        if (m_held[8]) s.focus /= pull;
        if (m_held[9]) s.focus *= pull;
        s.focus = std::clamp(s.focus, k_min_focus, k_max_focus);
        s.focus_blur += ((m_held[11] ? 1.0f : 0.0f) - (m_held[10] ? 1.0f : 0.0f)) * k_blur_per_second * dt;
    }
    s = clamped(s);
    EditorCamera facing;
    facing.yaw_degrees = s.yaw;
    facing.pitch_degrees = s.pitch;
    const Quat q = to_view(facing).orientation;
    const Vec3 forward = rotate(q, {0.0f, 0.0f, -1.0f});
    const Vec3 right = rotate(q, {1.0f, 0.0f, 0.0f});
    Vec3 move{};
    if (m_held[0]) move += forward;
    if (m_held[1]) move -= forward;
    if (m_held[2]) move -= right;
    if (m_held[3]) move += right;
    if (m_held[4]) move -= Vec3{0.0f, 1.0f, 0.0f};
    if (m_held[5]) move += Vec3{0.0f, 1.0f, 0.0f};
    move = normalize_or_zero(move);
    // (Across its reach in ten seconds, four with Shift: a room and a valley both flown at a fair pace.)
    const double step = static_cast<double>(m_reach * 0.1f * (m_fast ? 2.5f : 1.0f) * dt);
    s.position += DVec3{move.x * step, move.y * step, move.z * step};
    m_shot = clamped(s);
}

void PhotoMode::apply(EditorCamera& camera) const {
    if (!m_on) return;
    camera.position = m_shot.position;
    camera.yaw_degrees = m_shot.yaw;
    camera.pitch_degrees = m_shot.pitch;
    camera.vertical_fov_degrees = m_shot.fov;
}

Quat PhotoMode::tilted(const Quat& orientation) const {
    if (!m_on || m_shot.tilt == 0.0f) return orientation;
    return orientation * quat_from_axis_angle({0.0f, 0.0f, 1.0f}, degrees_to_radians(-m_shot.tilt));
}

} // namespace giant::editor
