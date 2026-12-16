// The Timeline panel (cutscene piece 2): one of the scene's cutscenes as rows
// of markers along a time ruler: the camera's keys, a row a track (named for
// its entity), its clips and its sounds. The wheel zooms about the pointer,
// the middle button (or shift and the wheel sideways) pans, shift and the
// wheel scrolls the rows. Dragging on the ruler or an empty part of a row
// moves the playhead and holds the cutscene there in the view (a preview:
// play_cutscene at speed 0, so the camera and the entities show that moment
// and no events fire); Step moves a playing one on a frame (step_cutscene,
// events fired). Click a marker to pick it, Delete takes it out, drag it to
// move it in time (one move_cutscene_key or move_cutscene_event on release:
// one undo step). Every edit is a command (set_cutscene, remove_cutscene,
// change_cutscene, set_cutscene_key, remove_cutscene_key, move_cutscene_key,
// move_cutscene_event, remove_cutscene_event, key_camera_here, play_cutscene,
// stop_cutscene, step_cutscene), none sending the cutscene whole, run after
// the panel has drawn, so it draws from the
// scene's cutscene without a copy a frame. The rows are laid out again only
// when the cutscene's data changed (EditorState::cutscene_edits, the scene's
// generation); markers off the visible span are never looked at. Closing the
// panel or another scene ends a preview it holds (follow). The logic is in
// timeline_rows.h; this file only draws. show_timeline (TimelineView) lets
// the AI open it on a cutscene and move the playhead.
#pragma once

#include "../editor_commands.h"
#include "../timeline_rows.h"

#include "giant/ai/commands.h"

#include <array>
#include <optional>
#include <string>
#include <vector>

namespace giant::editor {

class TimelinePanel {
public:
    TimelinePanel(ai::CommandRegistry& commands, EditorState& state);

    static constexpr const char* k_name = k_timeline_panel;

    void draw(); // the panel's contents
    void hidden(); // open but not shown (a tab behind another): a scrub or drag in hand is let go
    // Each frame, open or not: a preview it holds is ended when the panel was closed or another
    // scene came (settle_timeline_preview).
    void follow(bool panel_open);

private:
    const world::Cutscene* shown() const;
    // The rows laid out again when the cutscene or the scene changed; their labels when anything did.
    void refresh_rows(const world::Cutscene& c);
    void draw_picker();
    void draw_transport(const world::Cutscene& c);
    void draw_edit_buttons(const world::Cutscene& c);
    void draw_timeline(const world::Cutscene& c);
    void draw_row(const world::Cutscene& c, usize i, float row_height);
    // The playhead moved to `t` (by a drag), the cutscene held there (a preview command when it moved).
    void begin_scrub(const world::Cutscene& c);
    void scrub_to(const world::Cutscene& c, double t);
    void end_gestures(const world::Cutscene& c);

    enum class Then : u8 { nothing, previewing, played, select, show_new };
    void run(const char* command, ai::Json args, Then then = Then::nothing);
    void run_queued();

    ai::CommandRegistry& m_commands;
    EditorState& m_state;

    TimelineRows m_rows;
    // What the rows were laid out from: the scene's generation and identity, the cutscene edits
    // count and the cutscene's name (none: not yet).
    struct RowsKey {
        u64 generation = 0, identity = 0, edits = 0;
        bool operator==(const RowsKey&) const = default;
    };
    std::optional<RowsKey> m_rows_for;
    std::string m_rows_name;
    u64 m_labels_for = 0; // the commands' changes() when the labels were made
    u64 m_seen_generation = 0;

    TimeRuler m_ruler;
    bool m_fit = true; // fit the whole cutscene across at the next draw
    std::vector<u32> m_visible; // a row's markers drawn this frame (reserved once)

    struct Picked {
        TimelineMarker marker;
        world::EntityId entity = 0; // a track's key: its entity (found again by it after an edit)
        double t = 0.0;
    };
    std::optional<Picked> m_picked;
    // A marker being dragged, from where and to.
    struct Drag {
        Picked what;
        double to = 0.0;
        float pressed_x = 0.0f;
    };
    std::optional<Drag> m_drag;
    bool m_scrubbing = false;
    double m_scrub_sent = -1.0;  // the time last held at while scrubbing
    float m_resume_speed = 0.0f; // a play scrubbed over goes on at this speed on release (0: held)
    float m_speed = 1.0f;        // the speed Play plays at
    bool m_panning = false;

    std::array<char, 129> m_new_name{};
    std::string m_new_pending; // the name of the cutscene New made (shown once it is)
    std::string m_error;       // why the last command was refused

    struct Queued {
        const char* command = "";
        ai::Json args;
        Then then = Then::nothing;
        std::optional<Picked> select;
    };
    std::vector<Queued> m_queued;
};

} // namespace giant::editor
