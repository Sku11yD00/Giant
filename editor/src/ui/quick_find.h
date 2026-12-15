// The editor's quick ways in (editor UI plan, piece 7):
//  - Ctrl+P opens find anything: one box over the viewport's top that finds
//    things in the scene, assets, panels, layouts, the Add menu's things
//    and commands as letters are typed (EditorState::find_sources); Up and
//    Down pick, Enter chooses, Esc closes. The search runs a little each
//    frame (FindAnything::step), so it never holds a frame.
//  - Ctrl+Space opens the asset drawer: the Assets panel sliding up over
//    the foot of the viewport (as Unreal's content drawer), for a drag into
//    the world without giving a panel room for good. It closes on Esc,
//    Ctrl+Space, a click elsewhere, or an asset dropped in the world; once
//    an asset dragged from it leaves it, it fades and lets the pointer
//    through (let go over it then, the asset lands in the world under it).
// Both are commands too (show_find_anything, find_anything, show_asset_drawer).
#pragma once

#include "../editor_commands.h"
#include "../find_anything.h"
#include "asset_browser.h"

#include <array>

namespace giant::editor {

class QuickFind {
public:
    QuickFind(ai::CommandRegistry& commands, EditorState& state) : m_commands(commands), m_state(state), m_drawer(commands, state, true) {}

    // Once a frame, after the panels; the viewport's rectangle (the dock space's middle) in screen points.
    void draw(float view_min_x, float view_min_y, float view_max_x, float view_max_y);

private:
    void draw_find(float view_min_x, float view_min_y, float view_max_x);
    void draw_drawer(float view_min_x, float view_min_y, float view_max_x, float view_max_y);
    void choose(const FindHit& hit);
    void run(const char* command, const ai::Json& args = ai::Json::object());

    ai::CommandRegistry& m_commands;
    EditorState& m_state;
    FindAnything m_find;
    std::array<char, 256> m_text{};
    usize m_pick = 0;          // the hit Up and Down moved to
    bool m_open_find = false;  // opened this frame
    bool m_scroll_to_pick = false;

    AssetBrowser m_drawer;          // the drawer's own (sharing the panel's view: folder, search, pick)
    bool m_drawer_focused = false;  // it had the focus last frame (a click elsewhere then closes it)
    bool m_drawer_dragging = false; // an asset is being dragged out of it
    bool m_drawer_was_open = false;
    bool m_drag_left = false;       // that drag has left the drawer (it is going to the world)
};

} // namespace giant::editor
