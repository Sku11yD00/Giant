// What the mouse and keys do in the viewport itself (between the panels):
// click to pick, the position, rotation and scale handles on what is picked (ImGuizmo),
// and the keys Q, W, E, R (the tool: EditorState::tool, set_viewport_tool; its
// buttons are the toolbar's), F (frame it), Delete and Ctrl+D (copy). Every change is a
// command (select_entity, pick_entity, set_entity, focus_entity,
// delete_entities, duplicate_entities), so it is one undo step a drag.
// An asset dragged from the Assets panel over the viewport shows where it
// would land (a ring on the ground or the thing under the pointer, and what
// letting go does); letting go runs its kind's drop command (AssetType::drop).
// While snapping (the toolbar's Snap; Ctrl held does the other), moves along
// the world's axes and drops land on the world grid, a moved thing clicks
// flush with the pieces near it, turns land on whole steps, and the grid is
// drawn under what is moved or dropped (grid_snap.h). The build tool (B) draws
// walls and rooms from a building set: clicks put points on its module grid,
// finishing runs build_walls or build_building (building_commands.h).
#pragma once

#include "../living_building.h"
#include "../asset_index.h"
#include "../editor_commands.h"
#include "../nav_link_view.h"
#include "../viewport_pick.h"

#include "giant/ai/commands.h"

#include <cmath>
#include "placed_view.h"

#include <imgui.h>

#include "../model_mesh.h"

#include <optional>
#include <string>
#include <vector>

namespace giant::editor {

// Whether the pointer is over the viewport itself, not a panel or the strip.
// (Not io.WantCaptureMouse: the handles set that for the next frame while the
// pointer is over them. The dock space's central node lets the pointer
// through, so no window is hovered there.)
// Never while a menu or popup is open: the click that closes it is not a pick.
inline bool any_popup() { return ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel); }
inline bool over_viewport() { return !ImGui::IsWindowHovered(ImGuiHoveredFlags_AnyWindow) && !ImGui::IsAnyItemActive() && !any_popup(); }
// A key for the viewport: wherever the keyboard focus is, unless a focused
// item (a text field) takes that key itself.
inline bool viewport_key(ImGuiKeyChord key) { return ImGui::Shortcut(key, ImGuiInputFlags_RouteGlobal); }

// The blockout tool's options (the arrow beside it on the toolbar) and the Block card in Details (blockout_tool.cpp).
void draw_blockout_options(ai::CommandRegistry& commands, EditorState& state);
void add_block_card(EditorState& state);

class ViewportTools {
public:
    ViewportTools(ai::CommandRegistry& commands, EditorState& state) : m_commands(commands), m_state(state), m_placed(commands, state) {}

    // Between ImGui's NewFrame and Render, after the dock space: `view_min`
    // and `view_max` are the viewport's free area (its central dock node).
    void draw(float view_min_x, float view_min_y, float view_max_x, float view_max_y);

    // Zones, sounds, places and the like (placed_things.h): their marks here, their rows and settings elsewhere.
    PlacedView& placed() { return m_placed; }

    // What the keys F, Ctrl+D and Delete do, for the Edit menu too: to the placed thing or entity picked.
    enum class Do : u8 { look_at, copy, remove };
    [[nodiscard]] bool can_do() const;
    void do_to_picked(Do what);

private:
    void run(const char* command, const ai::Json& args = ai::Json::object(), u64 merge_group = 0);
    void draw_handles();
    void draw_links();
    void keys();
    void draw_drop(float view_min_x, float view_min_y, float view_max_x, float view_max_y);
    void draw_build(bool in_view);
    // The blockout tool (ui/blockout_tool.cpp): drawing blocks and pushing the picked one's faces.
    void draw_blockout(bool in_view);
    bool blockout_face_press(const ImVec2& mouse); // a press on a face square of the picked block: its drag begins
    void blockout_keys();
    // Its modeling mode (ui/model_tool.cpp): a model's points, edges and faces picked and edited (Tab).
    void draw_model(bool in_view);
    void model_keys();
    void enter_model(bool on);
    void model_panel();
    bool model_op(const char* op, ai::Json args);
    // The living building picked (ui/living_tool.cpp): its outline, sizes and the squares that push its sides, its top
    // and the whole of it; true when it took the press. Its handles stand in for the picked piece's own.
    bool draw_living(bool in_view);
    bool living_double_click(const ImVec2& mouse);
    // The brush on its roof (ui/roof_brush.cpp; EditorState::roof_brush). True: there is a roof to sculpt and a brush in hand;
    // `b` picked, no drag going: where the pointer is on it is drawn, and a press begins (m_living_do).
    bool roof_brush_ready(const world::Building& b);
    void draw_roof_brush(const world::Building& b, bool in_view);
    void begin_sculpt(const world::Building& b);
    void sculpt(world::Building& next, double up); // the drag's shape now; `up`: how far a grabbed place is dragged
    void draw_roof_net() const;
    enum class LivingKey : u8 { remove, copy, vary };
    bool living_do(LivingKey key); // false: no living building is picked as a whole
    // The grid round `centre` on the level of its height (show_grid), faded with distance.
    void draw_grid(const DVec3& centre, double step) const;

    ai::CommandRegistry& m_commands;
    EditorState& m_state;
    PlacedView m_placed;
    bool m_dragging = false;
    u64 m_drag = 0;          // the undo group of the drag now
    // While a move drag snaps to the grid: the handles' own (unsnapped) matrix, fed back to them each frame (so
    // the snapping never moves what they measure from), for the drag m_raw_drag; where the thing was and its box
    // when the drag began (which axes it moves; the box moves with it); what it may click flush with, gathered
    // for the drag m_neighbours_drag.
    Mat4 m_raw;
    u64 m_raw_drag = 0;
    DVec3 m_drag_from{};
    std::optional<WorldBox> m_box_from;
    SnapNeighbours m_neighbours;
    u64 m_neighbours_drag = 0;
    // The picked thing's box for the grid under it, found again only when it or the scene changed.
    struct GridLook {
        world::EntityId id = 0;
        world::Transform transform;
        u64 changes = 0, meshes = 0;
        std::optional<WorldBox> box;
        bool valid = false;
    };
    GridLook m_grid_look;
    float m_press_x = 0.0f, m_press_y = 0.0f;
    bool m_pressed_in_view = false;
    bool m_pressed_on_handles = false;
    // The drop under the pointer, found again only when the pointer, the camera, the asset or the scene moved.
    struct DropLook {
        float x = -1.0f, y = -1.0f, width = 0.0f, height = 0.0f;
        DVec3 camera{};
        float yaw = 0.0f, pitch = 0.0f, fov = 0.0f;
        double grid = 0.0; // the grid it lands on (0: none)
        u64 changes = 0, scene = 0, meshes = 0;
        std::string path;
        AssetDrop where;
        AssetUse use;
        bool valid = false;
        bool same_place(const DropLook& o) const {
            return x == o.x && y == o.y && width == o.width && height == o.height && camera == o.camera && yaw == o.yaw &&
                   pitch == o.pitch && fov == o.fov && grid == o.grid && changes == o.changes && scene == o.scene && meshes == o.meshes &&
                   path == o.path;
        }
    };
    DropLook m_drop;
    // Nav links' lines this frame (kept between frames: nothing made anew).
    std::vector<NavLinkLine> m_link_lines;
    std::vector<NavLinkLabel> m_link_labels;
    NavLinkScratch m_link_scratch;
    // The build tool's points so far, and the ground under the pointer (found again only when the pointer or
    // the camera moved).
    static constexpr usize k_max_build_points = 1024; // (build_walls' and build_building's most)
    void draw_waiting();
    bool m_popup_before = false; // the last frame ended with a popup open or a field typed in
    bool m_escape_taken = false; // so Esc is its, not the viewport's
    std::vector<DVec3> m_build_points;
    std::string m_build_refused; // why the last was not built, beside the pointer until the next click
    bool m_build_double = false; // the press was a double click
    struct BuildLook {
        float x = -1.0f, y = -1.0f, width = 0.0f, height = 0.0f;
        DVec3 camera{};
        float yaw = 0.0f, pitch = 0.0f;
        u64 changes = 0;
        double level = 0.0; // the first point's height (NaN: no point yet)
        DVec3 ground{};
        bool valid = false;
        bool same(const BuildLook& o) const {
            const bool levels = std::isnan(level) ? std::isnan(o.level) : level == o.level;
            return x == o.x && y == o.y && width == o.width && height == o.height && camera == o.camera && yaw == o.yaw &&
                   pitch == o.pitch && changes == o.changes && levels;
        }
    };
    BuildLook m_build_look;
    BuildLook m_block_look;  // the same, for the Blockout tool (level unused)
    // What finishing would build, for the words beside the pointer.
    struct BuildPlan {
        DVec3 at{1e300, 0.0, 0.0};
        usize points = 0;
        bool room = false;
        std::string set;
        float width = 0.0f;
        usize pieces = 0, cut = 0;
        double length = 0.0;
        u32 storeys = 1;
        bool roof = true;
        float pitch = 0.0f;
        std::string problem; // why it would not build
        std::string roof_shape;
        u32 windows = 0;
        bool door = false, stairs = false;
        u64 changes = 0; // the scene's (a set's pieces edited plan anew)
        float overhang = 0.0f;
        bool roof_edges = false;
    };
    BuildPlan m_build_plan;
    // The blockout tool: what the mouse is doing (drawing a footprint, pulling its height, pushing a face), the
    // surface it began on, the footprint's corners (on the plane of `m_block_from`'s height), where the height
    // pull began (the height then and the pointer's height on the pull's plane), and the face push under way.
    enum class BlockDo : u8 { nothing, pressed, footprint, height, face };
    BlockDo m_block_do = BlockDo::nothing;
    DVec3 m_block_from{}, m_block_to{};
    float m_block_height = 3.0f;
    double m_block_pull_from = 0.0;
    float m_block_height_from = 3.0f;
    world::EntityId m_face_block = 0;
    u8 m_face = 0;            // BlockFace
    bool m_face_extrude = false;
    double m_face_along_from = 0.0;
    float m_face_by = 0.0f;
    // A living building's drag: what of it, from what it was when the drag began.
    enum class LivingDo : u8 { nothing, side, top, move, sculpt };
    LivingDo m_living_do = LivingDo::nothing;
    u64 m_living = 0; // the building, by id
    usize m_living_side = 0;
    world::Building m_living_from;
    double m_living_along_from = 0.0;
    DVec3 m_living_ground_from{};
    double m_living_by = 0.0;    // how far its side or storeys are dragged
    DVec3 m_living_moved{};      // how far the whole
    bool m_living_screen = false; // seen nearly along its line: the pointer's way up and down the screen counts
    float m_living_per_point = 0.0f, m_living_press_y = 0.0f;
    double m_living_reach = 0.0; // the furthest one drag goes: a few times how far off it was taken hold of
    world::Building m_living_shown; // what the drag makes of it (the last that could be)
    world::Building m_living_stands; // what stands now
    f64 m_living_shown_by = 0.0;       // the `m_living_by` that was worked out for
    std::optional<world::Building> m_living_failed; // one that could not be made: not tried again
    bool m_living_refused = false;
    u64 m_living_step = 0; // the undo step this drag made (0: none yet): each of its steps is made in place of the one before
    u64 m_living_before = 0; // the undo step before it
    LivingRoof m_roof;            // the picked building's, for the brush
    world::Building m_roof_of;    // as it was worked out for (nothing of its sculpting)
    float m_roof_module[2] = {};
    double m_roof_along = 0.0, m_roof_across = 0.0; // where the pointer is on it
    bool m_roof_over = false;
    f64 m_roof_dab = 0.0;         // when the next dab is due
    RoofBrushSettings::Kind m_roof_kind = RoofBrushSettings::Kind::none; // the brush the stroke began with
    DVec3 m_roof_grabbed{};       // the place it took hold of, as it was
    std::optional<world::Building> m_living_asked; // the shape whose meshes are being made: it is shown before a newer one is asked for
    f64 m_living_again = 0.0; // when to ask again for one whose files are not read yet
    std::string m_living_note;  // why the last was refused, beside the pointer until the next press
    float m_living_ms = 0.0f;   // how long making it again took: a dear one is made when let go
    bool m_living_over = false; // the pointer is on a square
    // Makes the drag's shape in place of its step before; false: not yet (its files are on their way) or refused.
    bool living_make(const world::Building& to, bool wing, bool last);
    // Modeling: the entity, what is picked (by points, edges or faces), the handles' kind, and an edit being
    // dragged out before it is made (its preview a copy of the model with the edit done).
    enum class ModelPick : u8 { points, edges, faces };
    enum class ModelDo : u8 { nothing, handles, extrude, inset, bevel, loop_cut, knife, box };
    bool m_model_mode = false;
    world::EntityId m_model_entity = 0;
    std::string m_model_seen;            // the model's mesh when what is picked was picked
    ModelPick m_model_pick = ModelPick::faces;
    std::vector<u32> m_model_faces, m_model_points;
    std::vector<ModelEdge> m_model_edges;
    u8 m_model_handle = 0;               // 0 move, 1 turn, 2 size
    ModelDo m_model_do = ModelDo::nothing;
    float m_model_by = 0.0f;             // the edit dragged out: how far
    double m_model_along_from = 0.0;
    float m_model_mouse_from = 0.0f;
    u32 m_model_cuts = 1;
    bool m_model_has_a = false;          // the knife's first point
    ModelEdge m_model_knife_a{};
    float m_model_knife_at_a = 0.0f;
    ImVec2 m_model_box_from{};
    Mat4 m_model_handle_from{};          // where the handles began a drag
    Mat4 m_model_handle_now{};
    std::string m_model_note;            // why the last edit was not made
    float m_model_any_colour[3] = {0.5f, 0.5f, 0.5f};  // the panel's colour picker (sRGB), and what it was last shown for
    std::string m_model_any_colour_for;
    // Kept between frames (model_tool.cpp): the model's edges and what of it is seen from the eye, and the last
    // edit seen before it is made; each made again only when what it comes from changes.
    struct ModelLook {
        std::string mesh;
        Vec3 eye{};
        bool has_eye = false;
        std::vector<ModelEdge> edges;
        std::vector<u8> edge_seen, point_seen;
        std::string preview_key;
        world::Model preview;
        std::vector<ModelEdge> preview_edges;
        std::string preview_why;
    };
    ModelLook m_model_look;

};

} // namespace giant::editor
