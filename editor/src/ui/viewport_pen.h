// What the viewport's drawing tools share (the Blockout tool, a living building's handles): a pen over the scene, where
// the pointer's ray meets a level or a line, steps of a grid, and a slider made only when let go.
#pragma once

#include "../blockout.h"
#include "../terrain_brush_tool.h"
#include "../viewport_pick.h"
#include "giant/core/math.h"

#include <imgui.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <optional>
#include <string>
#include <type_traits>

namespace giant::editor {

inline constexpr ImU32 k_drawing = IM_COL32(110, 220, 140, 235);
inline constexpr ImU32 k_pushing = IM_COL32(250, 200, 90, 240);
inline constexpr ImU32 k_quiet = IM_COL32(210, 215, 225, 200);
inline constexpr float k_square_reach = 10.0f; // points from a square's middle it is still grabbed (times the UI's size)

// A slider or drag whose value is made only when it is let go: every size is a mesh of its own, so making one each
// frame of a drag would build and upload a mesh a frame. The value dragged to is shown meanwhile (kept in ImGui's
// storage, so it needs no state of its own).
template <typename T, typename Draw>
bool held_edit(const char* label, T& value, const Draw& draw) {
    ImGuiStorage* storage = ImGui::GetStateStorage();
    const ImGuiID held = ImGui::GetID(label);
    const ImGuiID kept = held ^ 0x9e3779b9u;
    if (storage->GetBool(held)) {
        if constexpr (std::is_same_v<T, float>) value = storage->GetFloat(kept, value);
        else value = storage->GetInt(kept, value);
    }
    draw(value);
    const bool active = ImGui::IsItemActive();
    storage->SetBool(held, active);
    if (active) {
        if constexpr (std::is_same_v<T, float>) storage->SetFloat(kept, value);
        else storage->SetInt(kept, value);
    }
    return ImGui::IsItemDeactivatedAfterEdit();
}

inline double snap(double v, double step, bool free) { return free || !(step > 0.0) ? v : std::round(v / step) * step; }

inline std::string metres_text(double m) {
    char text[32];
    std::snprintf(text, sizeof text, std::abs(m - std::round(m * 10.0) / 10.0) < 1e-4 ? "%.1f" : "%.2f", m);
    return text;
}

// Draws into the viewport (under the panels).
struct Pen {
    const EditorCamera& camera;
    float width, height, ui;
    ImDrawList* draw;
    std::optional<ImVec2> at(const DVec3& p) const {
        const std::optional<WindowPoint> w = project_to_window(camera, p, width, height);
        return w ? std::optional<ImVec2>(ImVec2(w->x, w->y)) : std::nullopt;
    }
    void line(const DVec3& a, const DVec3& b, ImU32 colour, float thick) const {
        auto pa = at(a), pb = at(b);
        if (!pa && !pb) return;
        if (!pa || !pb) { // (one end behind the camera: as far as can be seen)
            DVec3 seen = pa ? a : b, behind = pa ? b : a;
            for (int i = 0; i < 20; ++i) {
                const DVec3 half = (seen + behind) * 0.5;
                (at(half) ? seen : behind) = half;
            }
            (pa ? pb : pa) = at(seen);
            if (!pa || !pb) return;
        }
        draw->AddLine(*pa, *pb, colour, thick * ui);
    }
    // A box's twelve edges: corner i lies high along x, y, z by its bits 1, 2, 4.
    void edges(const std::array<DVec3, 8>& c, ImU32 colour, float thick) const {
        constexpr int ends[12][2] = {{0, 1}, {2, 3}, {4, 5}, {6, 7}, {0, 2}, {1, 3}, {4, 6}, {5, 7}, {0, 4}, {1, 5}, {2, 6}, {3, 7}};
        for (const auto& e : ends) line(c[static_cast<usize>(e[0])], c[static_cast<usize>(e[1])], colour, thick);
    }
    // A square to drag (a face to push), at `p` in the window.
    void square(const ImVec2& p, bool over) const {
        const float r = 5.0f * ui;
        draw->AddRectFilled(ImVec2(p.x - r, p.y - r), ImVec2(p.x + r, p.y + r), over ? k_pushing : IM_COL32(240, 240, 245, 230), 2.0f * ui);
        draw->AddRect(ImVec2(p.x - r, p.y - r), ImVec2(p.x + r, p.y + r), IM_COL32(20, 20, 24, 230), 2.0f * ui, 0, 1.5f * ui);
    }
    void label(const ImVec2& p, const std::string& text, ImU32 colour) const {
        const ImVec2 size = ImGui::CalcTextSize(text.c_str());
        const float pad = ImGui::GetStyle().FramePadding.x;
        draw->AddRectFilled(ImVec2(p.x - pad, p.y - pad * 0.5f), ImVec2(p.x + size.x + pad, p.y + size.y + pad * 0.5f), IM_COL32(20, 20, 24, 210),
                            ImGui::GetStyle().FrameRounding);
        draw->AddText(p, colour, text.c_str());
    }
    void label_at(const DVec3& p, const std::string& text, ImU32 colour) const {
        if (const auto w = at(p)) label(ImVec2(w->x - ImGui::CalcTextSize(text.c_str()).x * 0.5f, w->y - ImGui::GetFontSize() * 0.5f), text, colour);
    }
    // A person's height standing at `feet`: a line up to the head, shoulders, the head, and its height.
    void figure(const DVec3& feet) const {
        const ImU32 c = IM_COL32(120, 210, 235, 220);
        const Vec3 right = rotate(quat_from_euler({0.0f, camera.yaw_degrees, 0.0f}), Vec3{1.0f, 0.0f, 0.0f});
        const DVec3 r{right.x, right.y, right.z};
        const DVec3 up{0.0, 1.0, 0.0};
        const double h = k_player_height;
        line(feet + r * 0.12, feet + r * 0.12 + up * (h * 0.5), c, 2.0f);
        line(feet - r * 0.12, feet - r * 0.12 + up * (h * 0.5), c, 2.0f);
        line(feet + up * (h * 0.5) + r * 0.2, feet + up * (h * 0.82) + r * 0.2, c, 2.0f);
        line(feet + up * (h * 0.5) - r * 0.2, feet + up * (h * 0.82) - r * 0.2, c, 2.0f);
        line(feet + up * (h * 0.82) - r * 0.2, feet + up * (h * 0.82) + r * 0.2, c, 2.0f);
        line(feet + up * (h * 0.5) - r * 0.2, feet + up * (h * 0.5) + r * 0.2, c, 2.0f);
        const auto head = at(feet + up * (h - 0.11)), top = at(feet + up * h);
        if (head && top) draw->AddCircle(*head, std::max(std::abs(top->y - head->y), 2.0f), c, 0, 2.0f * ui);
        if (top) draw->AddText(ImVec2(top->x + 6.0f * ui, top->y), c, "1.8 m");
    }
};

// Where the pointer's ray meets the level y (none: it goes away from it).
inline std::optional<DVec3> on_level(const EditorCamera& camera, const Vec3& dir, double y) {
    if (std::abs(dir.y) < 1e-6f) return std::nullopt;
    const double t = (y - camera.position.y) / static_cast<double>(dir.y);
    if (t <= 0.0 || t > 1e6) return std::nullopt;
    return camera.position + DVec3{dir.x, dir.y, dir.z} * t;
}

// How far along the line through `o` along unit `d` the point nearest the ray (from `r`, along unit `rd`) lies.
inline std::optional<double> along_line(const DVec3& o, const Vec3& d, const DVec3& r, const Vec3& rd) {
    const DVec3 w = o - r;
    const double b = static_cast<double>(dot(d, rd));
    const double denom = 1.0 - b * b;
    if (denom < 1e-6) return std::nullopt; // (looking straight along it)
    const double dw = static_cast<double>(d.x) * w.x + static_cast<double>(d.y) * w.y + static_cast<double>(d.z) * w.z;
    const double ew = static_cast<double>(rd.x) * w.x + static_cast<double>(rd.y) * w.y + static_cast<double>(rd.z) * w.z;
    return (b * ew - dw) / denom;
}

} // namespace giant::editor
