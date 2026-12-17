// The Timeline panel (cutscene piece 2): one of the scene's cutscenes as rows
// of markers along a time ruler: the camera's keys, a row a track (named for
// its entity), its clips and its sounds. The wheel zooms about the pointer,
// the middle button (or shift and the wheel sideways) pans, shift and the
// wheel scrolls the rows. Dragging on the ruler or an empty part of a row
// moves the playhead and holds the cutscene there in the view (a preview:
// play_cutscene at speed 0, so the camera and the entities show that moment
// and no events fire; snapped to frames unless Alt is held); Step and the
// Right key move it on a frame (step_cutscene, events fired), Left back a
// frame (the scrub's way: nothing fired). Click a marker to pick it (the
// playhead goes there): its inspector edits its time, ease and position;
// Delete takes it out; drag it to move it in time (snapped to frames, the
// playhead and other markers, Alt for none; one move_cutscene_key or
// move_cutscene_event on release: one undo step). "Add event" puts a clip or
// a sound at the playhead (add_cutscene_event). With the panel focused:
// Space plays or pauses, Left/Right a frame, Home/End the ends, K keys the
// camera, Delete takes the picked marker out (the focused route: before the
// viewport's own keys). Every edit is a command, none sending the cutscene
// whole, run after the panel has drawn, so it draws from the scene's
// cutscene without a copy a frame. The rows are laid out again only when the
// cutscene's data changed (EditorState::cutscene_edits, the scene's
// generation); markers off the visible span are never looked at. Closing the
// panel, another scene or editor Play ends a preview it holds (follow). The
// logic is in timeline_rows.h; this file only draws. show_timeline
// (TimelineView) lets the AI open it on a cutscene and move the playhead.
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
    // Open but not shown (a tab behind another), or closed: a scrub or drag in hand is let go (a play
    // scrubbed over goes on from the playhead).
    void hidden();
    // Each frame, open or not: a preview it holds is ended when the panel was closed, another scene
    // came or editor Play started (settle_timeline_preview).
    void follow(bool panel_open);

    static constexpr int k_frame_rates[] = {24, 30, 60}; // what snapping and stepping go by

private:
    const world::Cutscene* shown() const;
    // The rows laid out again when the cutscene or the scene changed; their labels when anything did.
    void refresh_rows(const world::Cutscene& c);
    void draw_picker();
    void draw_transport(const world::Cutscene& c);
    void draw_edit_buttons(const world::Cutscene& c);
    void draw_add_event(const world::Cutscene& c);
    // Export...: a popup with the frame rate, size, folder and video, running export_cutscene; and
    // while one runs (or after), its progress and Cancel (cancel_export).
    void draw_export(const world::Cutscene& c);
    void draw_export_progress();
    void draw_inspector(const world::Cutscene& c);
    // A camera key's look_at shown, set from the selection or cleared: the change asked for, if any.
    std::optional<TimelineKeyChange> draw_look_at(const world::Cutscene& c, const world::CameraKey& key);
    void draw_timeline(const world::Cutscene& c);
    void draw_row(const world::Cutscene& c, usize i, float row_height);
    void keys(const world::Cutscene* c); // the panel's keys (the focused route), claimed with none shown too
    double fps() const { return static_cast<double>(k_frame_rates[m_fps]); }
    // Play from the playhead, or pause one playing (Space, the button).
    void toggle_play(const world::Cutscene& c);
    // A frame on (step_cutscene while it plays: events fired; else held there) or back (held there).
    void step_frame(const world::Cutscene& c, int direction);
    // The playhead put at `t` and the cutscene held there (a preview, nothing fired), as a scrub does.
    void hold_at(const world::Cutscene& c, double t);
    // The playhead put at `t` (a marker picked, Go to): held there when the timeline holds a preview.
    void move_playhead(const world::Cutscene& c, double t);
    void pick(const TimelineRow& row, u32 index);
    void remove_picked(const world::Cutscene& c);
    // Multi-select: Ctrl+click adds or takes one out, Shift+click adds, Shift+drag on an empty part
    // boxes them, Ctrl+A all; Delete takes them all out and a drag moves them all
    // (edit_cutscene_markers: one undo step); Ctrl+C copies them (copy_cutscene_markers, its text on
    // the clipboard), Ctrl+V puts them in at the playhead (paste_cutscene_markers, from the clipboard).
    std::vector<TimelineMarker> selection() const; // the picked one and the others
    usize selected_count() const { return m_picked ? 1 + m_more.size() : 0; }
    bool is_selected(const TimelineMarker& m) const;
    void toggle(const TimelineRow& row, u32 index, bool only_add);
    void select(const world::Cutscene& c, const std::vector<TimelineMarker>& markers); // (the first picked)
    void select_all(const world::Cutscene& c);
    void copy_selection(const world::Cutscene& c);
    void paste(const world::Cutscene& c);
    void begin_scrub(const world::Cutscene& c);
    void scrub_to(const world::Cutscene& c, double t);
    // play_cutscene's arguments going on with the play a scrub went over, from the playhead.
    ai::Json resume_args() const;
    void end_gestures(const world::Cutscene& c);

    enum class Then : u8 { nothing, previewing, played, select, select_many, copied, show_new };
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
    // A row's markers drawn this frame (reserved once, for an 8K-wide strip: never grown on a frame).
    std::vector<u32> m_visible;
    int m_fps = 1; // in k_frame_rates

    struct Picked {
        TimelineMarker marker;
        world::EntityId entity = 0; // a track's key: its entity (found again by it after an edit)
        double t = 0.0;
    };
    std::optional<Picked> m_picked;
    std::vector<Picked> m_more; // the others selected, in marker order (a binary search a row drawn)
    // A marker picked found again after an edit (by its row's kind and entity, and its time): false when gone.
    bool refind(Picked& p) const;
    // A box being dragged (Shift on an empty part of the rows): where it started, in seconds and rows.
    struct Box {
        double from = 0.0;
        double row_from = 0.0; // (fractional: the pointer's row)
        bool add = false;      // Ctrl held: added to the selection
        float pressed_x = 0.0f, pressed_y = 0.0f; // (a box smaller than a drag is a click: no box)
    };
    std::optional<Box> m_box;
    float m_rows_top = 0.0f; // the rows' first row's top this frame (screen, scrolled)
    // A marker being dragged, from where and to.
    struct Drag {
        Picked what;
        usize row = 0; // its row's place in m_rows
        double to = 0.0;
        float pressed_x = 0.0f;
        bool moved = false; // once past k_drag_pixels it follows the pointer (back near the start too)
        bool collapse = false; // a plain press on one of many selected: let go unmoved, it alone is selected
    };
    std::optional<Drag> m_drag;
    bool m_scrubbing = false;
    double m_scrub_sent = -1.0;  // the time last held at while scrubbing
    // A play scrubbed over goes on at this speed on release (0: held), as it was played.
    float m_resume_speed = 0.0f;
    bool m_resume_lock = true, m_resume_skippable = true;
    std::string m_scrub_name; // the cutscene scrubbed
    float m_speed = 1.0f;        // the speed Play plays at
    bool m_panning = false;

    // The key inspector's fields while one is typed in (else they show the picked marker's).
    double m_inspect_time = 0.0;
    DVec3 m_inspect_position{};
    bool m_inspect_time_editing = false, m_inspect_position_editing = false;

    // The Add event popup's choices (the names taken when it opens, not each frame).
    bool m_event_clip = true;
    std::array<char, 129> m_event_name{};
    std::vector<std::string> m_event_names; // the selected entity's clips, or the loaded sounds
    bool m_event_loop = true;
    float m_event_speed = 1.0f;
    bool m_event_said = true; // a sound said by the selected entity (else made where the view is)
    float m_event_loudness = 1.0f;

    // The Export popup's choices (the size taken from the view when it first opens).
    TimelineExport m_export;
    int m_export_fps = 1; // in k_export_frame_rates
    std::array<char, 1025> m_export_folder{};
    std::string m_export_folder_for; // the cutscene the folder was named for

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
    // A command run, and what follows it (a refusal shown).
    void ran(const ai::CommandResult& result, const Queued& q);
    // Runs now (not queued): the panel is going (hidden), so nothing waits for its next draw.
    void run_now(const char* command, const ai::Json& args, Then then);
};

} // namespace giant::editor
