#include "photo_mode.h"

#include "viewport_camera.h"

#include <algorithm>
#include <bit>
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
    shot.size = std::clamp(shot.size, 1u, k_most_size);
    return shot;
}

void PhotoMode::begin(const EditorCamera& camera, float reach) {
    m_on = true;
    m_last_focus = k_first_focus;
    m_anchor = camera.position;
    m_reach = k_default_reach;
    set_reach(reach);
    const u32 size = m_shot.size;
    m_shot = PhotoShot{};
    m_shot.position = camera.position;
    PhotoShot from;
    from.size = size;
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

void PhotoMode::end() {
    m_on = false;
    m_take = false;
}

void PhotoMode::set_shot(const PhotoShot& shot) { m_shot = clamped(shot); }

void PhotoMode::set_reach(float reach) {
    if (std::isfinite(reach)) m_reach = std::clamp(reach, 0.5f, k_max_reach);
    if (m_on) m_shot = clamped(m_shot);
}

PhotoMode::Asked PhotoMode::handle_input(const std::vector<platform::InputEvent>& events, const PlayerKeys& keys,
                                         std::span<const world::KeyBind> binds) {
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
            const auto next_size = [&] {
                m_shot.size = m_shot.size >= k_most_size ? 1 : std::bit_ceil(m_shot.size + 1);
                asked.sized = true;
            };
            // (A pad's B is the size, also with a move on it: its triggers sink and rise here.)
            // (Not when it is the key photo mode is left by, below.)
            const world::KeyBind* const on_it = e.key == Key::pad_b ? keys.bind_of(e.key, binds) : nullptr;
            if (e.key == Key::pad_b && (on_it == nullptr || on_it->command != "set_photo_mode")) {
                if (e.down && !e.repeat) next_size();
                break;
            }
            // The player's own moves first: a key they put a move on flies the view with it.
            // (Use is not one of them: its key is whatever it is here, E up or a pad's X.)
            if (const std::optional<PlayerAction> move = keys.action_of(e.key); move && *move != PlayerAction::use) {
                switch (*move) {
                case PlayerAction::forward: hold(0); break;
                case PlayerAction::back: hold(1); break;
                case PlayerAction::left: hold(2); break;
                case PlayerAction::right: hold(3); break;
                case PlayerAction::down: hold(4); break;
                case PlayerAction::jump: hold(5); break;
                case PlayerAction::run: m_fast = e.down; break;
                case PlayerAction::use:
                case PlayerAction::count: break;
                }
                break;
            }
            switch (e.key) {
            case Key::q: hold(4); break;
            case Key::e: hold(5); break;
            case Key::pad_left_shoulder:
            case Key::z: hold(6); break;
            case Key::pad_right_shoulder:
            case Key::v: hold(7); break;
            case Key::pad_left:
            case Key::left_bracket: hold(8); break;
            case Key::pad_right:
            case Key::right_bracket: hold(9); break;
            case Key::pad_up: hold(12); break;
            case Key::pad_down: hold(13); break;
            case Key::minus: hold(10); break;
            case Key::equals: hold(11); break;
            default: break;
            }
            if (!e.down || e.repeat) break;
            // (The world's key for photo mode leaves it as it began it: binds do not run meanwhile.)
            if (const world::KeyBind* bind = keys.bind_of(e.key, binds); bind != nullptr && bind->command == "set_photo_mode") {
                asked.leave = true;
                break;
            }
            switch (e.key) {
            case Key::escape: asked.leave = true; break;
            case Key::pad_y:
            case Key::enter: asked.take = true; break;
            case Key::pad_back:
            case Key::x: m_shot.tilt = 0.0f; break;
            case Key::pad_x:
            case Key::h: m_shot.hide_ui = !m_shot.hide_ui; break;
            case Key::p: next_size(); break;
            case Key::pad_right_stick:
            case Key::f:
                if (m_shot.focus > 0.0f) {
                    m_last_focus = m_shot.focus;
                    m_shot.focus = 0.0f;
                } else {
                    m_shot.focus = m_last_focus;
                }
                break;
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

float PhotoMode::speed() const { return 0.55f * std::sqrt(m_reach); }

void PhotoMode::update(float seconds, float look) {
    if (!m_on) return;
    const float dt = std::isfinite(seconds) ? std::clamp(seconds, 0.0f, 0.25f) : 0.0f;
    PhotoShot s = m_shot;
    // (Zoomed in, the mouse turns it less: the picture moves as far under the hand.)
    const float turn = k_degrees_per_point * s.fov / 60.0f * (std::isfinite(look) ? std::clamp(look, 0.05f, 10.0f) : 1.0f);
    s.yaw -= m_look_x * turn;
    s.pitch -= m_look_y * turn;
    if (m_wheel != 0.0f) s.fov *= std::pow(k_wheel_zoom, std::clamp(m_wheel, -20.0f, 20.0f));
    if (m_held[12] != m_held[13]) s.fov *= std::pow(k_zoom_per_second, m_held[12] ? -dt : dt);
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
    const double step = static_cast<double>(speed() * (m_fast ? k_fast : 1.0f) * dt);
    s.position += DVec3{move.x * step, move.y * step, move.z * step};
    m_shot = clamped(s);
}

void PhotoMode::fly_by_sticks(float move_x, float move_y, float look_x, float look_y, float rise, float seconds, float look) {
    if (!m_on) return;
    const auto stick = [](float v) { return std::isfinite(v) ? std::clamp(v, -1.0f, 1.0f) : 0.0f; };
    move_x = stick(move_x), move_y = stick(move_y), look_x = stick(look_x), look_y = stick(look_y), rise = stick(rise);
    if (move_x == 0.0f && move_y == 0.0f && look_x == 0.0f && look_y == 0.0f && rise == 0.0f) return; // (at rest)
    const float dt = std::isfinite(seconds) ? std::clamp(seconds, 0.0f, 0.25f) : 0.0f;
    PhotoShot s = m_shot;
    const float turn = k_stick_degrees_per_second * dt * s.fov / 60.0f * (std::isfinite(look) ? std::clamp(look, 0.05f, 10.0f) : 1.0f);
    s.yaw -= look_x * std::abs(look_x) * turn;
    s.pitch += look_y * std::abs(look_y) * turn;
    s = clamped(s);
    EditorCamera facing;
    facing.yaw_degrees = s.yaw;
    facing.pitch_degrees = s.pitch;
    const Quat q = to_view(facing).orientation;
    const Vec3 forward = rotate(q, {0.0f, 0.0f, -1.0f});
    const Vec3 right = rotate(q, {1.0f, 0.0f, 0.0f});
    const Vec3 move = forward * move_y + right * move_x + Vec3{0.0f, rise, 0.0f};
    const double step = static_cast<double>(speed() * (m_fast ? k_fast : 1.0f) * dt);
    s.position += DVec3{move.x * step, move.y * step, move.z * step};
    m_shot = clamped(s);
}

EditorCamera PhotoMode::view(const EditorCamera& camera) const {
    EditorCamera seen = camera;
    if (!m_on) return seen;
    seen.position = m_shot.position;
    seen.yaw_degrees = m_shot.yaw;
    seen.pitch_degrees = m_shot.pitch;
    seen.vertical_fov_degrees = m_shot.fov;
    return seen;
}

Quat PhotoMode::tilted(const Quat& orientation) const {
    // (The camera rolled anticlockwise about the way it looks: the picture turned clockwise.)
    if (!m_on || m_shot.tilt == 0.0f) return orientation;
    return orientation * quat_from_axis_angle({0.0f, 0.0f, 1.0f}, degrees_to_radians(m_shot.tilt));
}

} // namespace giant::editor
