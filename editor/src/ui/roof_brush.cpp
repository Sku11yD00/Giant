// The brush that sculpts a living building's roof in the viewport (EditorState::roof_brush, set on its card): grab drags the
// place under the pointer up or down, raise pushes up while it is held (Ctrl: down), smooth evens out. One stroke is one
// undo step, made as the other drags of a living building are (ui/living_tool.cpp).
#include "viewport_pen.h"
#include "viewport_tools.h"

#include "../living_building.h"

#include <imgui.h>

#include <algorithm>
#include <cmath>

namespace giant::editor {

namespace {
constexpr f64 k_dab_seconds = 0.05; // between two dabs of a brush held
}

bool ViewportTools::roof_brush_ready(const world::Building& b) {
    // (Worked out again only when more than its sculpting changed: it is planned for that.)
    world::Building of = b;
    of.roof_shape.clear();
    of.look.sag = 0.0f;
    const world::BuildingSet module = module_of(m_state.scene, b);
    if (!(of == m_roof_of) || module.width != m_roof_module[0] || module.height != m_roof_module[1]) {
        m_roof = LivingRoof(m_state, b);
        m_roof_of = std::move(of);
        m_roof_module[0] = module.width;
        m_roof_module[1] = module.height;
    }
    return m_roof.there();
}

void ViewportTools::draw_roof_brush(const world::Building& b, bool in_view) {
    const ImGuiIO& io = ImGui::GetIO();
    const EditorCamera& camera = m_state.camera;
    m_roof.follow(b);
    m_roof_over = in_view && m_roof.hit(camera.position, camera_ray(camera, io.MousePos.x, io.MousePos.y, io.DisplaySize.x, io.DisplaySize.y), m_roof_along, m_roof_across);
    if (!m_roof_over) return;
    const Pen pen{camera, io.DisplaySize.x, io.DisplaySize.y, ImGui::GetFontSize() / 13.0f, ImGui::GetBackgroundDrawList()};
    constexpr int k_points = 40;
    const double radius = static_cast<double>(m_state.roof_brush.radius);
    const auto on_ring = [&](int i) {
        const double a = 2.0 * 3.14159265358979323846 * i / k_points;
        return m_roof.at(std::clamp(m_roof_along + std::cos(a) * radius / m_roof.wide(), 0.0, 1.0), std::clamp(m_roof_across + std::sin(a) * radius / m_roof.deep(), 0.0, 1.0));
    };
    for (int i = 0; i < k_points; ++i) pen.line(on_ring(i), on_ring(i + 1), k_drawing, 2.0f);
}

void ViewportTools::begin_sculpt(const world::Building& b) {
    m_roof.follow(b);
    m_roof_dab = ImGui::GetTime();
    m_roof_kind = m_state.roof_brush.kind;
    m_roof_grabbed = m_roof.at(m_roof_along, m_roof_across);
}

void ViewportTools::sculpt(world::Building& next, double up) {
    const RoofBrushSettings& brush = m_state.roof_brush;
    if (m_roof_kind == RoofBrushSettings::Kind::grab) {
        // (From what it was: dragged back, nothing is left of it.)
        next.roof_shape = std::abs(up) < 0.002 ? m_living_from.roof_shape
                                               : brushed(m_roof.frame(), m_living_from.roof_shape, RoofBrush::raise, m_roof_along, m_roof_across, static_cast<double>(brush.radius), up);
        m_roof.follow(next);
        return;
    }
    const ImGuiIO& io = ImGui::GetIO();
    const EditorCamera& camera = m_state.camera;
    // (A slow frame is a few dabs, no more: the brush waits for the eye.)
    for (int i = 0; i < 4 && ImGui::GetTime() >= m_roof_dab; ++i) {
        m_roof_dab = i == 3 ? ImGui::GetTime() + k_dab_seconds : m_roof_dab + k_dab_seconds;
        m_roof.follow(next);
        if (!m_roof.hit(camera.position, camera_ray(camera, io.MousePos.x, io.MousePos.y, io.DisplaySize.x, io.DisplaySize.y), m_roof_along, m_roof_across)) continue;
        const double strength = static_cast<double>(brush.strength);
        const bool smooth = m_roof_kind == RoofBrushSettings::Kind::smooth;
        next.roof_shape = brushed(m_roof.frame(), next.roof_shape, smooth ? RoofBrush::smooth : RoofBrush::raise, m_roof_along, m_roof_across, static_cast<double>(brush.radius),
                                  smooth ? strength : strength * k_dab_seconds * (io.KeyCtrl ? -1.0 : 1.0));
    }
    m_roof.follow(next);
}

// The roof's shape as lines over it: a big building's pieces only follow when the brush is let go.
void ViewportTools::draw_roof_net() const {
    const ImGuiIO& io = ImGui::GetIO();
    const Pen pen{m_state.camera, io.DisplaySize.x, io.DisplaySize.y, ImGui::GetFontSize() / 13.0f, ImGui::GetBackgroundDrawList()};
    constexpr int k_lines = 12, k_parts = 24;
    for (int line = 0; line <= k_lines; ++line) {
        const double at = static_cast<double>(line) / k_lines;
        for (int i = 0; i < k_parts; ++i) {
            const double a = static_cast<double>(i) / k_parts, c = static_cast<double>(i + 1) / k_parts;
            pen.line(m_roof.at(a, at), m_roof.at(c, at), k_quiet, 1.0f);
            pen.line(m_roof.at(at, a), m_roof.at(at, c), k_quiet, 1.0f);
        }
    }
}

} // namespace giant::editor
