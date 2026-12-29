// What the editor draws for placed things (placed_things.h): their rows in the
// Outliner by group, their settings in Details, their entries in + Add, and
// their markers, outlines and handles in the viewport. Everything comes from
// the registry: a new kind needs no change here.
#pragma once

#include "../editor_commands.h"
#include "cards.h"
#include "command_form.h"

#include <imgui.h>

#include <string>
#include <string_view>
#include <vector>

namespace giant::editor {

class PlacedView {
public:
    PlacedView(ai::CommandRegistry& commands, EditorState& state) : m_commands(commands), m_state(state), m_form(commands, state) {}

    // Each frame, before the rest: a pick whose thing is gone, or that an entity took over, is let go.
    void begin_frame();
    // The Outliner's groups of them, above the entities; `filter`: the search's words. How many rows were found.
    usize draw_rows(std::string_view filter);
    // The picked one's settings in Details: false when none is picked.
    bool draw_details(Cards& cards);
    // + Add's entries (inside its popup). `title`: a heading like the menu's others.
    void draw_add_entries();
    // The viewport's marks, under the panels, and the picked one's handle. `over`: the pointer is in the viewport.
    void draw_viewport(ImVec2 view_min, ImVec2 view_max, bool over);
    // The one whose marker is under the pointer (draw_viewport's last frame), nearer than `than` metres: picked. False: none.
    bool pick_marker(double than);
    // The one whose own surface is under the pointer (PlacedKind::hit), nearer than `than`: picked. False: none.
    bool pick_surface(ImVec2 mouse, double than);
    // F, Delete and Ctrl+D on the picked one.
    void frame_picked();
    void delete_picked();
    void copy_picked();
    bool can_copy();
    // Puts a new one ahead of the camera and picks it.
    void add_new(const PlacedKind& kind, const PlacedKind::Ready* ready = nullptr);
    // The handles have the mouse.
    bool dragging() const { return m_dragging; }

private:
    bool run(const PlacedCommand& command, u64 merge_group = 0);
    void run(const char* command, const ai::Json& args) { (void)run(PlacedCommand{command, args}); }
    // Picks what the last command made or renamed: once it is there, when it waits for its ground (ground_wait.h).
    void pick_made(ai::Json args);
    void pick_made(const std::string& kind, const std::string& name) { pick_made(ai::Json{{"kind", kind}, {"name", name}}); }
    bool m_waits = false; // the last command does
    // What to pick once it is there, and what was picked when it was asked for: something else by then, it is left.
    struct ToPick {
        ai::Json args;
        std::optional<PlacedPick> was;
        u64 entity = 0;
        usize parts = 0; // it had then: a point asked for is there once it has more
    };
    std::optional<ToPick> m_to_pick;
    // The picked thing's points last frame: another number of them, and the picked one is no longer known to be the same.
    std::optional<PlacedPick> m_parts_of;
    usize m_parts = 0;
    void draw_handle(const PlacedFound& found);

    ai::CommandRegistry& m_commands;
    EditorState& m_state;
    CommandForm m_form;
    struct Marker {
        const PlacedKind* kind = nullptr;
        usize index = 0;
        std::optional<usize> part;
        bool between = false; // the + between `part` and the next: a click puts a point there
        double distance = 0.0;
        ImVec2 at{};
    };
    std::vector<Marker> m_near;    // those a marker is drawn of
    // Found again now and then, some thousand rows a frame (a world may have tens of thousands of places).
    void look_near(const EditorCamera& camera);
    std::vector<Marker> m_gathered;
    usize m_look_kind = 0, m_look_row = 0;
    bool m_looking = false;
    double m_near_at = -1.0;
    u64 m_near_changes = 0, m_near_scene = 0;
    const PlacedKind* m_near_kinds = nullptr; // (the list of kinds they point into)
    usize m_near_kinds_count = 0;
    DVec3 m_near_from{};
    const ai::Json& fields_of(const PlacedFound& found); // the picked one's settings now
    std::vector<Marker> m_markers; // this frame's, nearest last (drawn over)
    std::optional<Marker> m_hovered;
    // The rows a search finds, a kind at a time, found again when the search or the scene changes.
    struct Found {
        std::vector<usize> rows;
        u64 changes = 0;
        u64 scene = 0;
        usize of = 0;
        std::string filter;
        double at = 0.0; // when
    };
    std::vector<Found> m_found;
    ai::Json m_fields; // the picked one's settings, read again when something changed
    bool m_copies = false; // the picked one can be copied (asked with its fields)
    PlacedPick m_fields_of;
    u64 m_fields_changes = 0, m_fields_scene = 0;
    std::string m_new_name; // the name box
    bool m_dragging = false;
    // A kind changed only when its handle is let go (PlacedKind::on_release): where the handle has it meanwhile.
    std::optional<world::Transform> m_held;
    Vec3 m_size_from{1.0f, 1.0f, 1.0f}; // as the drag now began
    PlacedPick m_held_pick;
    PlacedCommand handle_command(const PlacedFound& found, const DVec3& from, const world::Transform& to) const;
    u64 m_drag = 0;
    u64 m_edit_epoch = 0;
    u32 m_edit_active = 0;   // the control held in the last frame
    int m_details_frame = -1; // when Details last showed one
};

} // namespace giant::editor
