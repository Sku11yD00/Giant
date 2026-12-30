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

float tab_strip_rest(float scroll, const float* starts, int count, float most, float picked) {
    if (scroll <= 0.5f || scroll >= most - 0.5f) return scroll; // (at an end: its own edge is whole)
    for (int i = 0; i < count; ++i) {
        if (starts[i] < scroll - 0.5f) continue;
        return starts[i] <= most && starts[i] <= picked + 0.5f ? starts[i] : scroll;
    }
    return scroll;
}

TabStripCovers tab_strip_covers(float from, float width, const float* starts, const float* widths, int count, int picked) {
    TabStripCovers covers;
    const float to = from + width;
    for (int i = 0; i < count; ++i) {
        if (i == picked && widths[i] > width) continue; // (wider than the strip, the picked one is never whole: not hidden)
        const float begins = starts[i], ends = starts[i] + widths[i];
        if (begins < from - 1.0f && ends > from + 1.0f) covers.left = std::max(covers.left, std::min(ends - from, width));
        if (begins < to - 1.0f && ends > to + 1.0f) covers.right = std::max(covers.right, std::min(to - begins, width));
    }
    if (covers.left + covers.right > width) covers.right = std::max(width - covers.left, 0.0f);
    return covers;
}

namespace {

int tidy_strips_of(ImGuiDockNode* node) {
    if (node == nullptr) return 0;
    if (node->IsSplitNode()) return tidy_strips_of(node->ChildNodes[0]) + tidy_strips_of(node->ChildNodes[1]);
    ImGuiTabBar* bar = node->TabBar;
    if (bar == nullptr || node->HostWindow == nullptr || !node->IsVisible || bar->Tabs.Size < 2) return 0;
    const float most = bar->WidthAllTabs - bar->BarRect.GetWidth();
    if (most <= 0.5f) return 0;
    // (Docked tabs have no leading or trailing ones: an offset is a place in what scrolls.)
    ImVector<float> starts;
    float picked = 0.0f;
    for (const ImGuiTabItem& tab : bar->Tabs) {
        starts.push_back(tab.Offset);
        if (tab.ID == bar->SelectedTabId) picked = tab.Offset;
    }
    std::sort(starts.begin(), starts.end());
    bar->ScrollingTarget = tab_strip_rest(bar->ScrollingTarget, starts.Data, starts.Size, most, picked);
    // A tab an edge still cuts (at a strip's far end the left one must be) is covered whole, with an arrow for
    // "more this way": no half name is left to read as a fault.
    ImVector<float> widths;
    int picked_at = -1;
    starts.resize(0);
    for (const ImGuiTabItem& tab : bar->Tabs) {
        if (tab.ID == bar->SelectedTabId) picked_at = starts.Size;
        starts.push_back(tab.Offset);
        widths.push_back(tab.Width);
    }
    const ImRect& r = bar->BarRect;
    const TabStripCovers covers = tab_strip_covers(bar->ScrollingAnim, r.GetWidth(), starts.Data, widths.Data, starts.Size, picked_at);
    const ImU32 strip = ImGui::GetColorU32(node->IsFocused ? ImGuiCol_TitleBgActive : ImGuiCol_TitleBg) | IM_COL32_A_MASK;
    const ImU32 arrow = ImGui::GetColorU32(ImGuiCol_TextDisabled);
    const float size = ImGui::GetFontSize();
    const float bottom = r.Max.y - ImGui::GetStyle().TabBarBorderSize; // (the line under the tabs stays)
    ImDrawList* draw = node->HostWindow->DrawList;
    draw->PushClipRect(r.Min, r.Max, false);
    const auto cover = [&](float from, float to, ImGuiDir way) {
        if (to - from < 0.5f) return;
        draw->AddRectFilled(ImVec2(from, r.Min.y), ImVec2(to, bottom), strip);
        if (to - from >= size * 0.8f) {
            const float scale = 0.6f;
            ImGui::RenderArrow(draw, ImVec2((from + to - size * scale) * 0.5f, (r.Min.y + bottom - size * scale) * 0.5f), arrow, way, scale);
        }
    };
    cover(r.Min.x, r.Min.x + covers.left, ImGuiDir_Left);
    cover(r.Max.x - covers.right, r.Max.x, ImGuiDir_Right);
    draw->PopClipRect();
    return 1;
}

} // namespace

int tidy_tab_strips(unsigned int dockspace_id) { return tidy_strips_of(ImGui::DockBuilderGetNode(dockspace_id)); }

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
