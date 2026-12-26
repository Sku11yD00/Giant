#include "dock_layout.h"

#include <algorithm>
#include <cmath>

#include <imgui.h>
#include <imgui_internal.h>

namespace giant::editor {

namespace {

float held(float share, float least, float most, float cap) { return std::min(std::clamp(share, least, most), cap); }

bool holds_viewport(const ImGuiDockNode* node) {
    if (node == nullptr) return false;
    return node->IsCentralNode() || holds_viewport(node->ChildNodes[0]) || holds_viewport(node->ChildNodes[1]);
}

// Calls size(place's size in points, its DockSizes member) for each place beside the viewport, outermost first.
template <typename Size>
void each_place(ImGuiID dockspace_id, const Size& size) {
    ImGuiDockNode* node = ImGui::DockBuilderGetNode(dockspace_id);
    while (node != nullptr && node->IsSplitNode()) {
        const bool first = holds_viewport(node->ChildNodes[0]);
        if (!first && !holds_viewport(node->ChildNodes[1])) return; // (no viewport in it: nothing gives way)
        ImGuiDockNode* beside = node->ChildNodes[first ? 1 : 0];
        if (node->SplitAxis == ImGuiAxis_X) {
            size(beside->SizeRef.x, first ? &DockSizes::right : &DockSizes::left);
        } else {
            size(beside->SizeRef.y, &DockSizes::bottom); // (a strip over the viewport too)
        }
        node = node->ChildNodes[first ? 0 : 1];
    }
}

} // namespace

DockSizes default_dock_sizes(const DockFrame& f) {
    return {held(f.width * 0.2f, f.em * 18.0f, f.em * 30.0f, f.width * 0.26f),
            held(f.width * 0.208f, f.em * 19.0f, f.em * 32.0f, f.width * 0.27f),
            held(f.height * 0.26f, f.em * 14.5f, f.em * 24.0f, f.height * 0.4f)};
}

DockSizes smallest_dock_sizes(const DockFrame& f) {
    // (Never over the default: a window too small for these has what it can.)
    const DockSizes usual = default_dock_sizes(f);
    return {std::min(f.em * 15.0f, usual.left), std::min(f.em * 15.0f, usual.right), std::min(f.em * 12.0f, usual.bottom)};
}

void fit_docks(unsigned int dockspace_id, const DockFrame& from, const DockFrame& to) {
    if (!from.valid() || !to.valid() || from == to) return;
    const DockSizes was = default_dock_sizes(from);
    const DockSizes now = default_dock_sizes(to);
    each_place(dockspace_id, [&](float& size, float DockSizes::* place) {
        if (size <= 0.0f) return;
        size = std::max(size * (now.*place) / (was.*place), 1.0f);
        // Back at a whole number of points, less float's error: the layout file cuts the fraction off,
        // and a place would lose a point now and then.
        if (std::fabs(size - std::round(size)) < 0.02f) size = std::round(size);
    });
}

void widen_small_docks(unsigned int dockspace_id, const DockFrame& frame) {
    if (!frame.valid()) return;
    const DockSizes least = smallest_dock_sizes(frame);
    const DockSizes usual = default_dock_sizes(frame);
    each_place(dockspace_id, [&](float& size, float DockSizes::* place) {
        if (size < least.*place) size = usual.*place;
    });
}

bool DockFollower::follow(unsigned int dockspace_id, DockFrame& made_for, const DockFrame& now, const DockFrame& kept,
                          float window_width, float window_height, double time) {
    bool changed = false;
    if (const DockFrame& first = kept.valid() ? kept : now; first.valid() && (kept.valid() || !made_for.valid())) {
        widen_small_docks(dockspace_id, first); // (before a minimised first frame is left: `kept` comes once)
        made_for = first;
        changed = true;
    }
    if (!now.valid()) return changed;
    const bool opening = !m_seen;
    if (opening || window_width != m_width || window_height != m_height) {
        m_seen = true;
        m_width = window_width;
        m_height = window_height;
        m_since = time;
    }
    if (made_for == now || (!opening && time - m_since < EditorLayout::k_resize_settle_seconds)) return changed;
    fit_docks(dockspace_id, made_for, now);
    made_for = now;
    return true;
}

void kept_dockspace_size(float& width, float& height) {
    width = height = 0.0f;
    const ImGuiContext* g = ImGui::GetCurrentContext();
    if (g == nullptr) return;
    for (const ImGuiStoragePair& pair : g->DockContext.Nodes.Data) {
        const auto* node = static_cast<const ImGuiDockNode*>(pair.val_p);
        if (node == nullptr || !node->IsRootNode() || !node->IsDockSpace()) continue;
        width = node->Size.x;
        height = node->Size.y;
        return;
    }
}

} // namespace giant::editor
