#include "scatter_brush_tool.h"

#include "terrain_brush_tool.h"

#include "giant/core/log.h"

#include <cmath>

namespace giant::editor {

void ScatterStroke::begin(float radius) {
    m_drawing = true;
    m_radius = radius;
    m_lifted = false;
    m_waiting.clear();
    m_last_seen.reset();
    m_last_kept.reset();
    m_last_sent.reset();
    m_sent_at.reset();
}

bool ScatterStroke::add(double x, double z) {
    if (!m_drawing || m_lifted || !std::isfinite(x) || !std::isfinite(z)) return false;
    m_last_seen = world::GroundPoint{x, z};
    if (m_last_kept && std::hypot(x - m_last_kept->x, z - m_last_kept->z) < 0.5 * static_cast<double>(m_radius)) {
        return false;
    }
    m_last_kept = m_last_seen;
    m_waiting.push_back(*m_last_kept);
    return true;
}

void ScatterStroke::keep_last_seen() {
    if (m_last_seen && m_last_seen != m_last_kept) {
        m_last_kept = m_last_seen;
        m_waiting.push_back(*m_last_kept);
    }
}

void ScatterStroke::lift() {
    if (!m_drawing || m_lifted) return;
    keep_last_seen();
    m_last_seen.reset();
    m_last_kept.reset();
    if (m_waiting.empty()) {
        m_last_sent.reset(); // (all sent: the next run starts afresh)
    } else {
        m_lifted = true;
    }
}

std::vector<world::GroundPoint> ScatterStroke::take(double now, bool ended) {
    std::vector<world::GroundPoint> out;
    if (!m_drawing) return out;
    if (ended) keep_last_seen();
    const bool due = ended || m_lifted || m_waiting.size() >= k_most_waiting || !m_sent_at || now - *m_sent_at >= k_send_seconds;
    if (ended) m_drawing = false;
    if (!due || m_waiting.empty()) return out;
    if (m_last_sent) out.push_back(*m_last_sent);
    const usize room = k_most_points - out.size();
    const usize n = std::min(room, m_waiting.size());
    out.insert(out.end(), m_waiting.begin(), m_waiting.begin() + static_cast<std::ptrdiff_t>(n));
    m_waiting.erase(m_waiting.begin(), m_waiting.begin() + static_cast<std::ptrdiff_t>(n));
    m_last_sent = out.back();
    m_sent_at = now;
    if (m_lifted && m_waiting.empty()) {
        m_lifted = false;
        m_last_sent.reset(); // (the next run is not joined to this one)
    }
    // (More than a call holds, at a drag's end: the rest go in the calls after.)
    if (ended && !m_waiting.empty()) m_drawing = true;
    return out;
}

void ScatterBrushTool::update(const std::vector<platform::InputEvent>& events, bool ui_has_mouse, float window_width,
                              float window_height, float delta_seconds, EditorState& state, ai::CommandRegistry& commands) {
    m_now += static_cast<double>(delta_seconds);
    ScatterBrushSettings& b = state.scatter_brush;
    bool released = false;
    bool pressed = false;
    for (const platform::InputEvent& e : events) {
        if (e.type == platform::InputEvent::Type::mouse_move || e.type == platform::InputEvent::Type::mouse_button) {
            m_x = e.x;
            m_y = e.y;
        }
        if (e.type == platform::InputEvent::Type::mouse_button && e.button == platform::MouseButton::left) {
            if (e.down && !ui_has_mouse && b.enabled && !b.layer.empty()) {
                pressed = true;
            } else if (!e.down) {
                released = true;
            }
        }
        if ((e.type == platform::InputEvent::Type::mouse_left || e.type == platform::InputEvent::Type::focus) && !e.down) {
            released = true;
        }
    }
    if (!b.enabled) {
        b.hover.reset();
        if (m_stroke.drawing()) send(true, state, commands);
        return;
    }
    if (pressed) {
        if (m_stroke.drawing()) send(true, state, commands);
        m_stroke.begin(std::clamp(b.radius, 0.1f, 256.0f));
        m_group = k_groups | ++m_drags;
        b.error.clear();
    }
    // Where the pointer meets the ground: cast again only when the pointer, the camera or the
    // ground moved.
    const world::Terrain& t = state.scene.terrain;
    const u64 ground = t.identity() * 0x9E3779B97F4A7C15ull ^ t.edits();
    const bool moved = state.camera.position.x != m_camera.x || state.camera.position.y != m_camera.y ||
                       state.camera.position.z != m_camera.z || state.camera.yaw_degrees != m_yaw ||
                       state.camera.pitch_degrees != m_pitch || m_x != m_cast_x || m_y != m_cast_y || ground != m_ground;
    if (moved || pressed) { // (a click held still dabs where it is)
        m_camera = state.camera.position;
        m_yaw = state.camera.yaw_degrees;
        m_pitch = state.camera.pitch_degrees;
        m_cast_x = m_x;
        m_cast_y = m_y;
        m_ground = ground;
        b.hover = m_x < 0.0f ? std::nullopt
                             : terrain_ray_hit(t, state.camera.position,
                                               camera_ray(state.camera, m_x, m_y, window_width, window_height), 20000.0);
        if (m_stroke.drawing()) {
            if (b.hover) {
                m_stroke.add(b.hover->x, b.hover->z);
            } else {
                m_stroke.lift(); // off the ground: no line across the gap
                send(false, state, commands);
            }
        }
    }
    if (m_stroke.drawing()) send(released, state, commands);
}

void ScatterBrushTool::send(bool ended, EditorState& state, ai::CommandRegistry& commands) {
    ScatterBrushSettings& b = state.scatter_brush;
    do {
        const std::vector<world::GroundPoint> points = m_stroke.take(m_now, ended);
        if (points.empty()) return;
        ai::Json path = ai::Json::array();
        for (const world::GroundPoint& p : points) path.push_back({p.x, p.z});
        ai::Json args = {{"layer", b.layer}, {"mode", b.mode}, {"points", std::move(path)}, {"radius", m_stroke.radius()}};
        if (b.mode == "paint" && !b.node.empty()) args["node"] = b.node;
        const ai::CommandResult result = commands.execute("brush_scatter", args, {m_group, true});
        if (!result.ok) {
            b.error = result.error;
            log_warning("editor", "brush_scatter: " + result.error);
            m_stroke.take(m_now, true); // the drag ends here
            while (m_stroke.drawing()) m_stroke.take(m_now, true);
            return;
        }
    } while (m_stroke.drawing() && (ended || m_stroke.lifted()));
}

void keep_scatter_brush_with_panel(ScatterBrushSettings& brush, bool panel_shown) {
    if (panel_shown) return;
    brush.enabled = false;
    brush.hover.reset();
}

void rename_brushed_node(ScatterBrushSettings& brush, std::string_view layer, std::string_view from, std::string_view to) {
    if (brush.layer == layer && !brush.node.empty() && brush.node == from) brush.node = std::string(to);
}

} // namespace giant::editor
