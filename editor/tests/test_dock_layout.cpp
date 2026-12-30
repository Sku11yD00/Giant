// The docked places around the viewport: big enough to use in any window, at any size of the UI, and in
// proportion when either changes (a headless ImGui: no window, no GPU).
#include "../src/ui/dock_layout.h"
#include "../src/ui/look.h"

#include "giant_test.h"

#include <imgui.h>
#include <imgui_internal.h>

#include <cmath>
#include <initializer_list>

using namespace giant;
using namespace giant::editor;

namespace {

struct Headless {
    ImGuiContext* context = ImGui::CreateContext();
    ImVec2 size{1600.0f, 900.0f};
    float scale = 1.0f;
    ImGuiID dockspace = 0;

    Headless() {
        ImGui::GetIO().BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
        ImGui::GetIO().ConfigFlags |= ImGuiConfigFlags_DockingEnable;
        ImGui::GetIO().IniFilename = nullptr;
    }
    ~Headless() { ImGui::DestroyContext(context); }

    template <typename InFrame>
    void frame(InFrame&& in_frame) {
        ImGuiIO& io = ImGui::GetIO();
        io.DisplaySize = size;
        io.DeltaTime = 1.0f / 60.0f;
        ImGui::GetStyle().FontSizeBase = 15.0f;
        ImGui::GetStyle().FontScaleMain = scale;
        ImGui::NewFrame();
        dockspace = ImGui::DockSpaceOverViewport(0, nullptr, ImGuiDockNodeFlags_PassthruCentralNode);
        in_frame();
        for (const char* name : {"Outliner", "Details", "Assets"}) {
            ImGui::Begin(name);
            ImGui::End();
        }
        ImGui::EndFrame();
    }
    void frames(int count) {
        for (int i = 0; i < count; ++i) frame([] {});
    }
    DockFrame now() const { return {size.x, size.y, 15.0f * scale}; }
};

// Left, right and bottom as the editor's default layout has them, at these sizes.
void build(ImGuiID dockspace, ImVec2 size, const DockSizes& sizes) {
    ImGui::DockBuilderRemoveNode(dockspace);
    ImGui::DockBuilderAddNode(dockspace, ImGuiDockNodeFlags_DockSpace);
    ImGui::DockBuilderSetNodeSize(dockspace, size);
    ImGuiID center = dockspace;
    const ImGuiID left = ImGui::DockBuilderSplitNode(center, ImGuiDir_Left, 0.2f, nullptr, &center);
    const ImGuiID right = ImGui::DockBuilderSplitNode(center, ImGuiDir_Right, 0.2f, nullptr, &center);
    const ImGuiID bottom = ImGui::DockBuilderSplitNode(center, ImGuiDir_Down, 0.2f, nullptr, &center);
    ImGui::DockBuilderGetNode(left)->SizeRef.x = sizes.left;
    ImGui::DockBuilderGetNode(right)->SizeRef.x = sizes.right;
    ImGui::DockBuilderGetNode(bottom)->SizeRef.y = sizes.bottom;
    ImGui::DockBuilderDockWindow("Outliner", left);
    ImGui::DockBuilderDockWindow("Details", right);
    ImGui::DockBuilderDockWindow("Assets", bottom);
    ImGui::DockBuilderFinish(dockspace);
}

// What the panels are drawn at.
DockSizes drawn() {
    return {ImGui::FindWindowByName("Outliner")->Size.x, ImGui::FindWindowByName("Details")->Size.x,
            ImGui::FindWindowByName("Assets")->Size.y};
}

bool about(const DockSizes& a, const DockSizes& b, float by = 2.0f) {
    return std::fabs(a.left - b.left) <= by && std::fabs(a.right - b.right) <= by && std::fabs(a.bottom - b.bottom) <= by;
}

// Kept by the editor on the first day of the new look: made in a 1600x900 window, kept from a 4K one.
constexpr const char* k_kept_small = R"([Window][Outliner]
Pos=74,111
Size=319,900
DockId=0x00000001,0

[Window][Details]
Pos=3506,111
Size=333,1098
DockId=0x00000006,0

[Window][Assets]
Pos=396,1880
Size=3107,234
DockId=0x0000000A,0

[Docking][Data]
DockSpace       ID=0x08BD597D Window=0x1BBC0F80 Pos=74,111 Size=3765,2003 Split=X
  DockNode      ID=0x00000001 Parent=0x08BD597D SizeRef=319,900
  DockNode      ID=0x00000002 Parent=0x08BD597D SizeRef=1279,900 Split=X
    DockNode    ID=0x00000005 Parent=0x00000002 SizeRef=944,900 Split=Y
      DockNode  ID=0x00000009 Parent=0x00000005 SizeRef=944,664 CentralNode=1
      DockNode  ID=0x0000000A Parent=0x00000005 SizeRef=944,234
    DockNode    ID=0x00000006 Parent=0x00000002 SizeRef=333,900
)";

} // namespace

GIANT_TEST("dock layout: at 1080p, 1440p and 4K, at any display scaling, a row of asset tiles and the labels fit") {
    struct Screen {
        float width, height;
    };
    for (const Screen screen : {Screen{1920, 1080}, Screen{2560, 1440}, Screen{3840, 2160}, Screen{3440, 1440}, Screen{1600, 900}}) {
        for (const float system : {1.0f, 1.25f, 1.5f, 1.75f, 2.0f, 2.25f, 3.0f}) {
            const float em = 15.0f * EditorLayout::auto_ui_scale(screen.height, system);
            // (Less the rail at the left, the bars and the window's own title.)
            const DockFrame frame{screen.width - em * 3.0f, screen.height - em * 9.0f, em};
            const DockSizes s = default_dock_sizes(frame);
            const DockSizes least = smallest_dock_sizes(frame);
            // Tabs, the asset bar, a tile of 5.5 font heights and its name: 12 of them.
            GIANT_CHECK(s.bottom >= em * 12.0f);
            GIANT_CHECK(s.left >= em * 15.0f && s.right >= em * 15.0f);
            // The viewport keeps most of the window.
            GIANT_CHECK(frame.width - s.left - s.right >= frame.width * 0.45f);
            GIANT_CHECK(frame.height - s.bottom >= frame.height * 0.55f);
            GIANT_CHECK(least.left <= s.left && least.right <= s.right && least.bottom <= s.bottom);
        }
    }
}

GIANT_TEST("dock layout: a default layout made in a small window is the default one when the window grows to 4K, and back") {
    Headless h;
    h.frame([&] { build(h.dockspace, h.size, default_dock_sizes(h.now())); });
    h.frames(3);
    const DockFrame small = h.now();
    GIANT_CHECK(about(drawn(), default_dock_sizes(small)));

    h.size = ImVec2(3840.0f, 2160.0f);
    h.scale = 1.8f;
    h.frames(3);
    GIANT_CHECK(drawn().bottom < h.now().em * 9.0f); // ImGui alone: the strip stays as high as it was, half a tile
    h.frame([&] { fit_docks(h.dockspace, small, h.now()); });
    h.frames(3);
    GIANT_CHECK(about(drawn(), default_dock_sizes(h.now())));

    const DockFrame big = h.now();
    h.size = ImVec2(1600.0f, 900.0f);
    h.scale = 1.0f;
    h.frame([&] { fit_docks(h.dockspace, big, h.now()); });
    h.frames(3);
    GIANT_CHECK(about(drawn(), default_dock_sizes(small)));
}

GIANT_TEST("dock layout: places sized by hand keep their proportion, however often the window changes") {
    Headless h;
    const DockSizes mine{400.0f, 250.0f, 350.0f};
    h.frame([&] { build(h.dockspace, h.size, mine); });
    h.frames(3);
    GIANT_CHECK(about(drawn(), mine));
    DockFrame was = h.now();
    const DockFrame first = was;
    const auto change = [&](float width, float height, float scale) {
        h.size = ImVec2(width, height);
        h.scale = scale;
        h.frame([&] { fit_docks(h.dockspace, was, h.now()); });
        h.frames(2);
        was = h.now();
    };
    change(3840.0f, 2160.0f, 1.8f);
    const DockSizes usual = default_dock_sizes(was);
    const DockSizes before = default_dock_sizes(first);
    GIANT_CHECK(about(drawn(), {usual.left * mine.left / before.left, usual.right * mine.right / before.right, usual.bottom * mine.bottom / before.bottom}));
    for (int i = 0; i < 20; ++i) {
        change(1280.0f, 720.0f, 1.0f);
        change(2560.0f, 1440.0f, 2.0f);
    }
    change(1600.0f, 900.0f, 1.0f);
    GIANT_CHECK(about(drawn(), mine));
    // Nothing to go by: left alone.
    h.frame([&] {
        fit_docks(h.dockspace, {}, h.now());
        fit_docks(h.dockspace, h.now(), {});
        widen_small_docks(h.dockspace, {});
        fit_docks(12345u, first, h.now());
    });
    h.frames(2);
    GIANT_CHECK(about(drawn(), mine));
}

GIANT_TEST("dock layout: a layout kept squeezed before this is widened as it is read; one with room is kept") {
    // Opened in the small window the editor starts in, then at 4K: the default sizes in both.
    Headless h;
    ImGui::LoadIniSettingsFromMemory(k_kept_small);
    float width = 0.0f, height = 0.0f;
    bool asked = false;
    const auto open = [&](Headless& in) {
        ImGuiIO& io = ImGui::GetIO();
        io.DisplaySize = in.size;
        io.DeltaTime = 1.0f / 60.0f;
        ImGui::GetStyle().FontSizeBase = 15.0f;
        ImGui::GetStyle().FontScaleMain = in.scale;
        ImGui::NewFrame();
        kept_dockspace_size(width, height); // before the dock space takes this window's size
        asked = true;
        in.dockspace = ImGui::DockSpaceOverViewport(0, nullptr, ImGuiDockNodeFlags_PassthruCentralNode);
        const DockFrame kept{width, height, 27.0f};
        widen_small_docks(in.dockspace, kept);
        fit_docks(in.dockspace, kept, in.now());
        ImGui::EndFrame();
        in.frames(3);
    };
    open(h);
    GIANT_CHECK(asked && width == 3765.0f && height == 2003.0f);
    GIANT_CHECK(about(drawn(), default_dock_sizes(h.now())));
    // A place someone made smaller, but with room for what it shows, is left as it is.
    const float em = h.now().em;
    h.frame([&] {
        build(h.dockspace, h.size, {em * 16.0f, em * 16.0f, em * 12.5f});
        widen_small_docks(h.dockspace, h.now());
    });
    h.frames(3);
    GIANT_CHECK(about(drawn(), {em * 16.0f, em * 16.0f, em * 12.5f}));
}

GIANT_TEST("dock layout: followed at once on opening, once a resize holds still, and at once when only the text changes") {
    Headless h;
    const DockSizes mine{321.0f, 333.0f, 247.0f};
    DockFollower follower;
    DockFrame made_for = h.now();
    double time = 0.0;
    int changes = 0;
    const auto step = [&](double seconds, const DockFrame& now, const DockFrame& kept = {}) {
        time += seconds;
        h.frame([&] {
            if (follower.follow(h.dockspace, made_for, now, kept, h.size.x, h.size.y, time)) ++changes;
        });
    };
    h.frame([&] { build(h.dockspace, h.size, mine); });
    // Opened again in the same window: nothing moves, and the file is not written again.
    for (int i = 0; i < 60; ++i) step(0.02, h.now());
    GIANT_CHECK(changes == 0 && about(drawn(), mine, 0.0f));
    // An edge dragged: held, then fitted once.
    for (int i = 1; i <= 50; ++i) {
        h.size.x = 1600.0f + 20.0f * static_cast<float>(i);
        step(0.02, h.now());
    }
    GIANT_CHECK(changes == 0 && drawn().left == mine.left);
    for (int i = 0; i < 30; ++i) step(0.02, h.now());
    GIANT_CHECK(changes == 1 && made_for == h.now() && drawn().left > mine.left);
    // The text alone: the next frame.
    h.scale = 1.5f;
    step(0.02, h.now());
    GIANT_CHECK(changes == 2 && made_for == h.now());
    // Minimised: left alone.
    step(0.02, {});
    GIANT_CHECK(changes == 2 && made_for == h.now());
    // Opened again and again, small and then big: not a point lost to the file's whole numbers.
    h.size = ImVec2(1600.0f, 900.0f);
    h.scale = 1.0f;
    step(1.0, h.now());
    step(1.0, h.now());
    const ImGuiID bottom = ImGui::FindWindowByName("Assets")->DockId;
    ImGui::DockBuilderGetNode(bottom)->SizeRef.y = 247.0f;
    for (int i = 0; i < 40; ++i) {
        h.size = ImVec2(3840.0f, 2160.0f);
        h.scale = 1.8f;
        step(1.0, h.now());
        step(1.0, h.now());
        h.size = ImVec2(1600.0f, 900.0f);
        h.scale = 1.0f;
        step(1.0, h.now());
        step(1.0, h.now());
        float& size = ImGui::DockBuilderGetNode(bottom)->SizeRef.y;
        size = std::trunc(size); // (as kept and read)
    }
    GIANT_CHECK(ImGui::DockBuilderGetNode(bottom)->SizeRef.y == 247.0f);
    // A layout file that does not say what it was made for, opened minimised: kept in mind until there is a window.
    DockFollower other;
    DockFrame none;
    const DockFrame kept{3765.0f, 2003.0f, 27.0f};
    h.frame([&] {
        GIANT_CHECK(other.follow(h.dockspace, none, {}, kept, 0.0f, 0.0f, 0.0));
        GIANT_CHECK(none == kept);
        GIANT_CHECK(other.follow(h.dockspace, none, h.now(), {}, h.size.x, h.size.y, 0.1) && none == h.now());
    });
}

GIANT_TEST("dock layout: a row of controls wraps in a narrow panel, and labels and numbers keep their room") {
    Headless h;
    const auto on_one_line = [&](float width) {
        bool same = false;
        h.frame([&] {
            ImGui::SetNextWindowSize(ImVec2(width, 200.0f));
            ImGui::Begin("Row", nullptr, ImGuiWindowFlags_NoSavedSettings);
            ImGui::SmallButton("Apply to all");
            const float y = ImGui::GetItemRectMin().y;
            beside(button_width("Unpack"));
            ImGui::SmallButton("Unpack");
            same = ImGui::GetItemRectMin().y == y;
            // Never cut off when there is room for it on a line of its own.
            GIANT_CHECK(ImGui::GetItemRectMax().x <= ImGui::GetWindowPos().x + width);
            ImGui::End();
        });
        return same;
    };
    GIANT_CHECK(on_one_line(400.0f));
    GIANT_CHECK(!on_one_line(130.0f));

    GIANT_CHECK(labelled_width(1000.0f, 15.0f) == 650.0f); // wide: ImGui's share
    GIANT_CHECK(labelled_width(270.0f, 15.0f) == 120.0f);  // narrow: the label's 10 font heights
    GIANT_CHECK(labelled_width(60.0f, 15.0f) == 75.0f);    // too narrow for both: still something to drag
    h.frame([&] {
        ImGui::SetNextWindowSize(ImVec2(19.0f * 15.0f, 200.0f)); // the right column at its narrowest
        ImGui::Begin("Numbers", nullptr, ImGuiWindowFlags_NoSavedSettings);
        ImGui::PushItemWidth(labelled_width(ImGui::GetContentRegionAvail().x, ImGui::GetFontSize()));
        float v[3] = {123.456f, 123.456f, 123.456f};
        room_for_numbers("Position");
        ImGui::DragFloat3("Position", v);
        const float label = ImGui::GetStyle().ItemInnerSpacing.x + ImGui::CalcTextSize("Position").x;
        const float each = (ImGui::GetItemRectSize().x - label - 2.0f * ImGui::GetStyle().ItemInnerSpacing.x) / 3.0f;
        GIANT_CHECK(each >= ImGui::CalcTextSize("123.456").x);
        GIANT_CHECK(ImGui::GetItemRectMax().x <= ImGui::GetWindowPos().x + ImGui::GetWindowSize().x);
        ImGui::PopItemWidth();
        ImGui::End();
    });
}

GIANT_TEST("dock layout: a strip of more tabs than fit shows no tab in part: it rests where one begins, and one an edge cuts is covered") {
    // Tabs 80 wide, a strip 200 wide: the most it scrolls is 440.
    const float starts[] = {0.0f, 80.0f, 160.0f, 240.0f, 320.0f, 400.0f, 480.0f, 560.0f};
    const float widths[] = {80.0f, 80.0f, 80.0f, 80.0f, 80.0f, 80.0f, 80.0f, 80.0f};
    const auto rest = [&starts](float scroll, float picked) { return tab_strip_rest(scroll, starts, 8, 440.0f, picked); };
    GIANT_CHECK(rest(0.0f, 0.0f) == 0.0f);       // (at its start)
    GIANT_CHECK(rest(120.0f, 240.0f) == 160.0f); // ("ain" at the left: on to where the next begins)
    GIANT_CHECK(rest(160.0f, 240.0f) == 160.0f); // (there already)
    GIANT_CHECK(rest(120.0f, 80.0f) == 120.0f);  // (that would hide the picked one's start)
    GIANT_CHECK(rest(440.0f, 560.0f) == 440.0f); // (at its end, the last tab whole at the right)
    GIANT_CHECK(rest(410.0f, 560.0f) == 410.0f); // (the next start is past the end)
    const auto covers = [&](float from, int picked) { return tab_strip_covers(from, 200.0f, starts, widths, 8, picked); };
    GIANT_CHECK(covers(0.0f, 0).left == 0.0f && covers(0.0f, 0).right == 40.0f);     // (the third tab's first half)
    GIANT_CHECK(covers(160.0f, 2).left == 0.0f && covers(160.0f, 2).right == 40.0f); // (whole at the left)
    // At its end with the last picked (what the PC showed at 4K: "in" of Terrain): what is left of the cut tab goes.
    GIANT_CHECK(covers(440.0f, 7).left == 40.0f && covers(440.0f, 7).right == 0.0f);
    GIANT_CHECK(covers(120.0f, 1).left == 40.0f); // (the picked one too, scrolled half out of sight with the arrows)
    const float wide_tabs[] = {300.0f, 80.0f};
    const float wide_starts[] = {0.0f, 300.0f};
    GIANT_CHECK(tab_strip_covers(50.0f, 200.0f, wide_starts, wide_tabs, 2, 0).left == 0.0f); // (unless it is wider than the strip)
    GIANT_CHECK(covers(120.0f, 3).left == 40.0f && covers(120.0f, 3).right == 0.0f);

    // In a real place: eight panels in a narrow column, each brought forward in turn.
    Headless h;
    const char* names[] = {"Lighting", "Weather", "Picture", "Terrain", "Scatter", "Water", "Effects", "Building"};
    ImGuiID left = 0;
    const auto panels = [&] {
        for (const char* name : names) {
            ImGui::Begin(name);
            ImGui::End();
        }
        (void)tidy_tab_strips(h.dockspace);
    };
    h.frame([&] {
        build(h.dockspace, h.size, default_dock_sizes(h.now()));
        left = ImGui::DockBuilderGetNode(h.dockspace)->ChildNodes[0]->ID;
        for (const char* name : names) ImGui::DockBuilderDockWindow(name, left);
        ImGui::DockBuilderFinish(h.dockspace);
    });
    for (int i = 0; i < 5; ++i) h.frame(panels);
    int covered_at_the_end = 0;
    // True when, with `picked` in front and the strip at rest, every tab is whole or wholly covered, by what was drawn.
    // (`chosen` false: only scrolled to, as with the strip's arrows, the tab in front before staying so.)
    const auto nothing_in_part = [&](const char* picked, bool chosen = true) {
        ImGuiDockNode* node = ImGui::DockBuilderGetNode(left);
        ImGuiTabBar* bar = node->TabBar;
        GIANT_CHECK(bar != nullptr);
        ImGuiWindow* w = ImGui::FindWindowByName(picked);
        bar->NextScrollToTabId = w->TabId;
        if (chosen) {
            h.frame([&] {
                ImGui::FocusWindow(w);
                panels();
            });
        }
        for (int i = 0; i < 120; ++i) h.frame(panels);
        node = ImGui::DockBuilderGetNode(left);
        bar = node->TabBar;
        const ImRect r = bar->BarRect;
        const float from = bar->ScrollingAnim, to = from + r.GetWidth(), most = bar->WidthAllTabs - r.GetWidth();
        // What the strip's colour was laid over, last of all: the filled boxes in the host's drawing that
        // start at the strip's top (a box is four corners of one colour).
        const ImU32 strip = ImGui::GetColorU32(node->IsFocused ? ImGuiCol_TitleBgActive : ImGuiCol_TitleBg) | IM_COL32_A_MASK;
        const ImVector<ImDrawVert>& v = node->HostWindow->DrawList->VtxBuffer;
        float left_to = r.Min.x, right_from = r.Max.x;
        int box_at = -1;
        for (int i = 0; i + 3 < v.Size; ++i) {
            if (v[i].col != strip || v[i + 1].col != strip || v[i + 2].col != strip || v[i + 3].col != strip) continue;
            if (std::fabs(v[i].pos.y - r.Min.y) > 0.5f || v[i + 2].pos.y > r.Max.y + 0.5f || v[i + 2].pos.y < r.Max.y - 3.0f) continue;
            if (std::fabs(v[i].pos.x - r.Min.x) < 0.5f && v[i + 2].pos.x < r.Max.x - 1.0f) left_to = v[i + 2].pos.x, box_at = i;
            if (std::fabs(v[i + 2].pos.x - r.Max.x) < 0.5f && v[i].pos.x > r.Min.x + 1.0f) right_from = v[i].pos.x, box_at = i;
        }
        // Nothing but its arrow is drawn over a cover after it (a tab's text drawn later would show through).
        int over = 0;
        for (int i = box_at < 0 ? v.Size : box_at + 4; i < v.Size; ++i) {
            const bool in_left = v[i].pos.x > r.Min.x + 0.5f && v[i].pos.x < left_to - 0.5f;
            const bool in_right = v[i].pos.x > right_from + 0.5f && v[i].pos.x < r.Max.x - 0.5f;
            const bool arrow = ((v[i].col ^ ImGui::GetColorU32(ImGuiCol_TextDisabled)) & ~IM_COL32_A_MASK) == 0;
            if ((in_left || in_right) && v[i].pos.y > r.Min.y && v[i].pos.y < r.Max.y && v[i].col != strip && !arrow) ++over;
        }
        bool whole = true, seen = false;
        int cut = 0;
        for (const ImGuiTabItem& tab : bar->Tabs) {
            const float a = r.Min.x + tab.Offset - from, b = a + tab.Width; // where it is drawn
            const bool in_sight = b > r.Min.x + 1.0f && a < r.Max.x - 1.0f;
            const bool in_part = in_sight && (a < r.Min.x - 1.0f || b > r.Max.x + 1.0f);
            if (tab.ID == w->TabId) seen = !in_part && in_sight && (!chosen || bar->SelectedTabId == w->TabId);
            if (!in_part) continue;
            ++cut;
            // (Covered: from the strip's edge to past where the tab ends, or from before where it begins.)
            whole = whole && (a < r.Min.x ? left_to >= b - 1.0f : right_from <= a + 1.0f);
        }
        if (from >= most - 0.5f && left_to > r.Min.x + 1.0f) ++covered_at_the_end;
        std::printf("    %s in front: scrolled %.0f of %.0f; tabs an edge cuts: %d, covered %.0f at the left, %.0f at the right, drawn over: %d\n", picked, from,
                    most, cut, left_to - r.Min.x, r.Max.x - right_from, over);
        (void)to;
        if (!whole) {
            for (const ImGuiTabItem& tab : bar->Tabs) std::printf("      tab %.1f..%.1f%s\n", tab.Offset, tab.Offset + tab.Width, tab.ID == w->TabId ? " picked" : "");
            std::printf("      strip %.1f..%.1f, scrolled %.2f (to rest at %.2f), all tabs %.1f\n", r.Min.x, r.Max.x, from, bar->ScrollingTarget, bar->WidthAllTabs);
        }
        GIANT_CHECK(seen);
        GIANT_CHECK(over == 0);
        return whole;
    };
    for (const char* picked : {"Scatter", "Water", "Effects", "Building", "Terrain", "Lighting", "Picture"}) GIANT_CHECK(nothing_in_part(picked));
    for (const char* scrolled_to : {"Scatter", "Lighting", "Water", "Building", "Weather"}) GIANT_CHECK(nothing_in_part(scrolled_to, false));
    // At 4K, at the sizes of text Windows' display scaling gives, and in a column dragged to odd widths (at its
    // end with the last tab in front, the left edge falls anywhere in a tab).
    h.size = {3840.0f, 2160.0f};
    for (const float scale : {1.0f, 1.5f, 2.0f, 2.25f}) {
        h.scale = scale;
        for (const float wide : {0.0f, 37.0f, 81.0f, 133.0f}) {
            h.frame([&] {
                ImGui::DockBuilderGetNode(left)->SizeRef.x = default_dock_sizes(h.now()).left + wide;
                ImGui::DockBuilderSetNodeSize(h.dockspace, h.size);
                panels();
            });
            for (int i = 0; i < 5; ++i) h.frame(panels);
            for (const char* picked : {"Lighting", "Building", "Scatter", "Building"}) GIANT_CHECK(nothing_in_part(picked));
        }
    }
    GIANT_CHECK(covered_at_the_end >= 4); // (the case the PC showed was met, more than once)
}
