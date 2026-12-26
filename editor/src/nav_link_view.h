#pragma once

// Nav links drawn in the editor's viewport (set_nav_view): each link the way a walker crosses it
// (a jump's arc as walkers hop it, a drop's walk off the edge and fall, a climb's straight line), an
// arrow head where it lands (both ends of one taken both ways), a tick at each end and, near
// the camera, its name. Coloured by kind; grey when switched off. Worked out as lines in window
// points, which the viewport hands to ImGui: nothing here draws, so it is tested without a window.
//
// View state: not saved. Links within `distance` metres of the camera are drawn, `max_links` at
// most (the first of the list that are: the list is gone through once a frame).
// Nothing is made per frame: the lists are the caller's, kept between frames.

#include "editor_commands.h"
#include "viewport_camera.h"

#include "giant/core/types.h"
#include "giant/world/scene.h"

#include <vector>

namespace giant::editor {

struct NavLinkLine {
    float x0 = 0.0f, y0 = 0.0f, x1 = 0.0f, y1 = 0.0f; // window points
    u32 colour = 0;                                   // 0xAABBGGRR, as ImGui takes it
};
struct NavLinkLabel {
    float x = 0.0f, y = 0.0f; // window points: the middle of its way
    u32 link = 0;             // its place in the scene's list
    u32 colour = 0;
};

inline constexpr u32 k_nav_link_arc_pieces = 12; // lines a jump's arc is drawn with
inline constexpr float k_nav_link_label_metres = 40.0f; // names are shown this near
inline constexpr float k_nav_link_head = 9.0f;          // an arrow head's length, window points

// A link's colour as drawn (full strength): by kind, or grey when it is switched off.
u32 nav_link_colour(const world::NavLink& link);
// The way a walker takes over the link from `from`, as world points (`out` cleared first): two
// ends for a climb or a drop that rises, k_nav_link_arc_pieces + 1 along a jump's arc or a drop's fall.
void nav_link_way(const world::NavLink& link, std::vector<DVec3>& out);

// The lines and names for the scene's links as the camera sees them in a window `width` x
// `height` points; `lines` and `labels` are cleared first. Sets view.drawn and view.lines.
struct NavLinkScratch {
    std::vector<DVec3> way; // one link's, in the world
    std::vector<Vec3> seen; // and as the camera sees it
};
void nav_link_lines(const world::Scene& scene, const EditorCamera& camera, float width, float height, NavLinkView& view,
                    std::vector<NavLinkLine>& lines, std::vector<NavLinkLabel>& labels, NavLinkScratch& scratch);

} // namespace giant::editor
