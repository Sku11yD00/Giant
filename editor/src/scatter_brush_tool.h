// The editor's scatter brush: with it on (EditorState::scatter_brush, set in
// the Scatter graph panel), dragging the left mouse button over the ground
// erases, paints or restores a scatter layer's points (brush_scatter). A
// drag's points are batched (ScatterStroke) and sent a few times a second
// under one merge group, so a drag is one undo step and only the cells near
// it are placed again.
#pragma once

#include "editor_commands.h"

#include "giant/ai/commands.h"
#include "giant/platform/input.h"
#include "giant/world/scene.h"

#include <optional>
#include <string_view>
#include <vector>

namespace giant::editor {

// A drag's points, batched: kept half a radius apart (brush_scatter puts a dab every half radius
// between them anyway), handed out a batch at a time.
class ScatterStroke {
public:
    static constexpr double k_send_seconds = 0.125; // a batch at most this often while dragging
    static constexpr usize k_most_waiting = 64;     // or as soon as this many points wait
    static constexpr usize k_most_points = 256;     // brush_scatter's most a call

    // A new drag `radius` metres wide.
    void begin(float radius);
    // The pointer met the ground at (x, z): kept when half a radius or more from the last kept
    // (the first always). Whether it was kept. (None while a lifted run's points still wait.)
    bool add(double x, double z);
    // The pointer left the ground mid-drag: the run so far ends at the last point it met (kept
    // even when nearer than half a radius), and the next point starts a new run, not joined to it.
    void lift();
    // The points to send now: those kept since the last batch, led by the last point sent (so the
    // stroke runs on unbroken), when the drag `ended` (its last point met then kept too), a run was
    // lifted, k_send_seconds have passed since the last batch (`now`, seconds) or k_most_waiting
    // wait. Empty: nothing to send. At most k_most_points (the rest, in order, in the calls after).
    std::vector<world::GroundPoint> take(double now, bool ended);
    bool drawing() const { return m_drawing; }
    // A lifted run's points wait to be sent (take them before adding more).
    bool lifted() const { return m_lifted; }
    float radius() const { return m_radius; }

private:
    void keep_last_seen();

    bool m_drawing = false;
    bool m_lifted = false;
    float m_radius = 1.0f;
    std::vector<world::GroundPoint> m_waiting;
    std::optional<world::GroundPoint> m_last_seen, m_last_kept, m_last_sent;
    std::optional<double> m_sent_at;
};

// The brush is the Scatter graph panel's: it goes off when the panel is not shown (closed, or
// hidden behind another tab), so no brush is left on that nothing shows.
void keep_scatter_brush_with_panel(ScatterBrushSettings& brush, bool panel_shown);
// The brush follows paint node `from` of layer `layer` renamed to `to`.
void rename_brushed_node(ScatterBrushSettings& brush, std::string_view layer, std::string_view from, std::string_view to);

class ScatterBrushTool {
public:
    // Once a frame, after the UI took its input (as TerrainBrushTool::update): while the brush is on,
    // keeps where the pointer meets the ground (ScatterBrushSettings::hover, for its circle) and,
    // with the left button held over the viewport (not a panel), sends the drag's strokes.
    void update(const std::vector<platform::InputEvent>& events, bool ui_has_mouse, float window_width,
                float window_height, float delta_seconds, EditorState& state, ai::CommandRegistry& commands);
    bool stroking() const { return m_stroke.drawing(); }
    // The undo group of a drag (apart from the panels', the handles' and the terrain brush's).
    static constexpr u64 k_groups = 0x5c00000000000000ull;

private:
    void send(bool ended, EditorState& state, ai::CommandRegistry& commands);

    ScatterStroke m_stroke;
    u64 m_group = 0;
    u64 m_drags = 0;
    double m_now = 0.0;
    float m_x = -1.0f, m_y = -1.0f;
    // What the last ray was cast from: none is cast again until one changes.
    DVec3 m_camera{};
    float m_yaw = 0.0f, m_pitch = 0.0f;
    float m_cast_x = -2.0f, m_cast_y = -2.0f;
    u64 m_ground = 0; // the terrain's identity and edits, mixed
};

} // namespace giant::editor
