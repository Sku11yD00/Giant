// How big the docked places around the viewport are: the default sizes, and keeping a layout in
// proportion when the window or the UI's size changes. ImGui keeps a side place's size in points
// whatever the window does, so a layout made in the small window the editor starts in would stay
// that small in a 4K one, with its text grown.
#pragma once

#include "../editor_layout.h"

namespace giant::editor {

struct DockSizes {
    float left = 0.0f;   // the left column's width
    float right = 0.0f;  // the right column's
    float bottom = 0.0f; // the height of the strip under the viewport
};

// A share of the window each, held between what its panels need to be read (in font heights) and
// what they can use, and never so much that the viewport is squeezed out.
DockSizes default_dock_sizes(const DockFrame& frame);
// Below these a place's labels, or a row of asset tiles, are cut off.
DockSizes smallest_dock_sizes(const DockFrame& frame);

// The places around the viewport of a dock space, sized anew for `to`: each keeps its proportion to
// the default size, so a default layout stays the default and one arranged by hand stays as arranged.
void fit_docks(unsigned int dockspace_id, const DockFrame& from, const DockFrame& to);
// Places too small to use in `frame` get their default size: a layout kept by an editor from before
// fit_docks may have been squeezed so.
void widen_small_docks(unsigned int dockspace_id, const DockFrame& frame);
// When to do so: once a resized window has held still as long as the UI's size waits (the places keep
// their size while an edge is dragged), and at once when only the UI's size or the bars changed.
class DockFollower {
public:
    // Once a frame. `made_for`: what the places were last sized for, brought up to `now` when they are
    // sized anew. `kept`: what a layout file that does not say was made for (first frame only; else not
    // valid()). `now` not valid(): minimised, nothing to fit. True if a place's size may have changed.
    bool follow(unsigned int dockspace_id, DockFrame& made_for, const DockFrame& now, const DockFrame& kept, float window_width,
                float window_height, double time);

private:
    float m_width = 0.0f, m_height = 0.0f; // the window last seen, and since when
    double m_since = 0.0;
    bool m_seen = false;
};
// A place with more tabs than fit scrolls them (ImGui's own way), which leaves half a name at an edge
// ("ain" of Terrain). Once a frame, after the panels: each such strip is moved on to where a tab begins,
// if the picked tab stays in sight; and a tab an edge still cuts (with the last tab picked the strip is
// at its end, and its left edge falls where it falls) is covered whole in the strip's colour, with a small
// arrow for "more this way". So no name is ever seen in part. The count of strips that scroll.
int tidy_tab_strips(unsigned int dockspace_id);
// Where a strip scrolled to `scroll` should rest: at the first of `starts` (each tab's left edge, rising)
// at or past it, unless that is past `most` (the last tab at the right edge) or would put the picked tab,
// which begins at `picked`, out of sight to the left. Else `scroll` itself.
float tab_strip_rest(float scroll, const float* starts, int count, float most, float picked);
// How much of a strip `width` wide, scrolled to `from`, to cover at each end so that no tab is seen in
// part: from its left edge to where the tab cut there ends, and from where the one cut at the right
// begins. The tab at `picked` (-1: none) is left alone when it is wider than the strip.
struct TabStripCovers {
    float left = 0.0f, right = 0.0f;
};
TabStripCovers tab_strip_covers(float from, float width, const float* starts, const float* widths, int count, int picked);

// The size a dock space from the layout's file had when it was kept (0, 0 if there is none).
void kept_dockspace_size(float& width, float& height);

} // namespace giant::editor
