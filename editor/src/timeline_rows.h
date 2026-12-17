// The Timeline panel's logic (cutscene piece 2), apart from ImGui so tests can
// drive it: a cutscene laid out as rows of markers (the camera's keys, each
// track's keys, its clips, its sounds), the ruler that maps seconds to
// pixels and back (zoom about a point, pan, tick spacing), the markers worth
// drawing in a row (those within the view, at most one a pixel column) and
// the one under the pointer, snapping a drag and stepping by frames, and the
// commands an edit on the timeline runs (a key or event moved or taken out,
// a key's position or ease, the selected entity keyed). The panel
// (ui/timeline_panel.h) builds the rows again only when the cutscene's data
// changed (EditorState::cutscene_edits, the scene's generation), so a frame
// that changes nothing costs a binary search a row it shows and allocates
// nothing.
#pragma once

#include "giant/ai/commands.h"
#include "giant/core/types.h"
#include "giant/world/cutscene.h"
#include "giant/world/scene.h"

#include <array>
#include <optional>
#include <string>
#include <vector>

namespace giant::editor {

class CutsceneExport;

struct EditorState;

inline constexpr const char* k_timeline_panel = "Timeline"; // the panel's name (show_panel, show_timeline)

enum class TimelineRowKind : u8 { camera, track, clips, sounds };

struct TimelineRow {
    TimelineRowKind kind = TimelineRowKind::camera;
    u32 track = 0;              // a track's row: its place in the cutscene's tracks
    world::EntityId entity = 0; // a track's row: the entity it moves
    std::string label;          // what the row is called at its left
    std::vector<double> times;  // its markers' times, in order, as the cutscene has its keys or events
};

// A cutscene's rows: the camera's, one a track (in the cutscene's order), the clips', the sounds'.
struct TimelineRows {
    std::vector<TimelineRow> rows;
    double seconds = 0.0; // the cutscene's length
    usize markers = 0;    // in all rows
};

// Lays `cutscene` out into `out` (its storage reused: once grown, building it again allocates
// nothing but for labels longer than before). Track rows are labelled from the scene's entities.
void build_timeline_rows(const world::Cutscene& cutscene, const world::Scene& scene, TimelineRows& out);
// Names the track rows again from the scene's entities (renamed or deleted since), not touching the times.
void label_timeline_rows(TimelineRows& rows, const world::Scene& scene);

// Seconds across a strip of pixels. `start` is the time at its left edge.
struct TimeRuler {
    static constexpr double k_most_pixels_per_second = 20000.0; // a pixel a 50 microseconds
    double start = 0.0;
    double pixels_per_second = 100.0;
    float left = 0.0f;  // the strip's left edge (screen pixels)
    float width = 0.0f; // its width

    float x_of(double t) const { return left + static_cast<float>((t - start) * pixels_per_second); }
    double t_of(float x) const { return start + static_cast<double>(x - left) / pixels_per_second; }
    double end() const { return start + static_cast<double>(width) / pixels_per_second; }
    // The whole of `seconds` across the width, with a little room either side.
    void fit(double seconds);
    // Zoomed by `factor` (more than 1: in) keeping the time under `x` where it is.
    void zoom_at(float x, double factor, double seconds);
    // Moved by `pixels` (positive: later times come into view).
    void pan(float pixels, double seconds);
    // Kept within sense: no further out than the whole cutscene twice over, no further in than
    // k_most_pixels_per_second, and some of the cutscene always in view.
    void clamp(double seconds);
};

// The step between the ruler's ticks: 1, 2 or 5 times a power of ten seconds, the smallest at least
// `min_pixels` apart.
double timeline_tick_step(double pixels_per_second, float min_pixels);

// The markers of `row` worth drawing: within the ruler's strip (`radius` pixels of slack either
// side), at most one a pixel column (the first there). Their places in `row.times` go into `out`
// (cleared first; reserve it once: it is never grown, so it holds at most its capacity, those
// furthest right left out past that). Bounded by the strip's width, whatever the row holds: a
// binary search for each column drawn.
void visible_timeline_markers(const TimelineRow& row, const TimeRuler& ruler, float radius, std::vector<u32>& out);

// The marker of `row` nearest `x` within `radius` pixels (none: none there).
std::optional<u32> timeline_marker_at(const TimelineRow& row, const TimeRuler& ruler, float x, float radius);

// A marker: the row it is on and its place there.
struct TimelineMarker {
    TimelineRowKind kind = TimelineRowKind::camera;
    u32 track = 0; // a track's key: the track's place
    u32 index = 0; // its place among the camera's keys, the track's keys, the clips or the sounds
    bool operator==(const TimelineMarker&) const = default;
};
// Its time (none: the cutscene has no such marker).
std::optional<double> timeline_marker_time(const world::Cutscene& cutscene, const TimelineMarker& marker);

// A command for the timeline to run.
struct TimelineEdit {
    const char* command = "";
    ai::Json args;
    std::optional<TimelineMarker> select; // the marker after it (a moved one's new place)
};

// Taking a marker out: a key by remove_cutscene_key (a track left with none goes), a clip or a sound
// by remove_cutscene_event (clip_event or sound_event: its place). None (and `why`): no such marker. Neither sends the cutscene whole.
std::optional<TimelineEdit> remove_timeline_marker(const world::Cutscene& cutscene, const TimelineMarker& marker, std::string& why);
// Moving a marker to `t` (kept within the cutscene's length), one command (one undo step): a key by
// move_cutscene_key, put back in time order (refused where another key of its row already is,
// within a microsecond), an event by move_cutscene_event, after those at its new time. None (and
// `why`): refused. `select` is where it will be.
std::optional<TimelineEdit> move_timeline_marker(const world::Cutscene& cutscene, const TimelineMarker& marker, double t,
                                                 std::string& why);
// Many markers (the timeline's multi-select): each as edit_cutscene_markers, copy_cutscene_markers and
// paste_cutscene_markers name one ({camera_key}, {track, track_key}, {clip_event}, {sound_event}).
ai::Json timeline_marker_json(const TimelineMarker& marker);
// One named so (none: not a marker of those four forms).
std::optional<TimelineMarker> timeline_marker_from(const ai::Json& j);
// All moved by `by` seconds (edit_cutscene_markers: one undo step; refused there where one would leave
// the cutscene or land on a key not moved), or taken out. None (and `why`): none given, one gone.
std::optional<TimelineEdit> shift_timeline_markers(const world::Cutscene& cutscene, const std::vector<TimelineMarker>& markers,
                                                   double by, std::string& why);
std::optional<TimelineEdit> remove_timeline_markers(const world::Cutscene& cutscene, const std::vector<TimelineMarker>& markers,
                                                    std::string& why);
// Every marker of `rows`, in row order.
std::vector<TimelineMarker> all_timeline_markers(const TimelineRows& rows);
// The markers of `rows` within seconds `from` to `to` on rows `first` to `last` (a box dragged).
std::vector<TimelineMarker> timeline_markers_within(const TimelineRows& rows, usize first, usize last, double from, double to);

// A key's position or ease changed (the key inspector): set_cutscene_key at its time (a track's by its
// place), the fields given. None (and `why`): not a key, gone, or nothing to change.
// A look_at as the commands take it: an entity's id ({entity, offset} with an offset), a point
// [x, y, z], "own", or (none) null.
ai::Json camera_look_args(const world::CameraLook& look);

struct TimelineKeyChange {
    std::optional<DVec3> position;
    std::optional<world::CutsceneEase> ease;
    std::optional<world::CameraLook> look_at; // a camera key's (kind none: taken off; own: its own yaw and pitch)
};
std::optional<TimelineEdit> change_timeline_key(const world::Cutscene& cutscene, const TimelineMarker& marker,
                                                const TimelineKeyChange& change, std::string& why);

// Snapping a marker dragged to `t` (rows.rows[`row`].times[`self`]): off (Alt held), to the
// millisecond; on, to the playhead (not where the marker started) or another marker within
// `reach_pixels` (the nearest: of any row, its own row's events too, not its own row's keys, where a
// key cannot go), else to the nearest frame at `fps`. Kept within 0 to `seconds`. A binary search a row.
struct TimelineSnap {
    bool on = true;
    double fps = 30.0;      // frames a second (0: no frames)
    double playhead = -1.0; // negative: not snapped to
    double pixels_per_second = 100.0;
    float reach_pixels = 6.0f;
};
double snap_timeline_time(double t, const TimelineRows& rows, usize row, u32 self, const TimelineSnap& snap, double seconds);
// `t` on the nearest frame at `fps` (`snap` false or no fps: the nearest millisecond), within 0 to
// `seconds` (`seconds` itself when nearer, a length not whole frames): where a scrub holds (a move
// within one frame sends nothing).
double timeline_frame_time(double t, double fps, bool snap, double seconds);
// The next frame's time after `t` at `fps` (direction 1) or the one before it (-1), on the frame
// grid (a time on a frame goes a whole frame), within 0 to `seconds`.
double timeline_step_frame(double t, double fps, int direction, double seconds);

// set_cutscene_key's arguments keying `entity` where the scene has it now at `t` (its rotation and
// scale too when its track keys them).
ai::Json key_entity_args(const world::Cutscene& cutscene, const world::Entity& entity, double t);

// The Timeline panel's Export: export_cutscene's arguments (whole cutscene; `folder` as typed, its
// spaces round it dropped; none: the command's default).
struct TimelineExport {
    u32 fps = 30;
    u32 width = 0, height = 0; // 0: the view's size
    std::string folder;
    bool video = true;
    bool png = false; // keep each frame as a PNG (else the command's default: piped to ffmpeg when it is there)
    float preroll = 0.0f; // seconds of the game before frame 0 (sent when over 0)
    bool settle = true;   // frames wait for streaming near the camera (sent when off)
};
ai::Json timeline_export_args(const std::string& cutscene, const TimelineExport& e);
// A width or height typed in the Export box: within k_export_least_side and `most`, rounded down to
// even (H.264's yuv420p halves both).
u32 export_side(int typed, u32 most);
// The progress bar's share (0 to 1) and its words: frames taken, then written, then ffmpeg.
struct ExportProgress {
    float done = 0.0f;
    std::array<char, 96> words{}; // (no allocation: drawn every frame while one runs)
};
ExportProgress export_progress(const CutsceneExport& e);

// The cutscene shown is held at the playhead for the timeline (TimelineView::previewing): the play
// it started (TimelineView::preview_serial, CutsceneState::serial: no play since, the AI's own at
// speed 0 neither) still plays so, at speed 0.
bool timeline_holds_preview(const EditorState& state);
// After the timeline played at speed 0 (a scrub, a pause, Preview): that play becomes its preview
// (TimelineView::previewing, its serial) unless the editor is in Play (`in_play`: settle would stop
// it the next frame, a game's play paused would be stopped) or it holds the player still (a game's
// play paused, not the timeline's to end). True when adopted.
bool adopt_timeline_preview(EditorState& state, bool in_play);
// Each frame (the panels', open or not): a preview the timeline holds is ended (stop_cutscene: the
// view handed back, the entities back) when its panel was closed, another scene came
// (`seen_generation`, the scene generation it last saw, is moved on) or the editor is in Play
// (`in_play`); one that is no longer held (played on, stopped, another played) is let go of. True
// when it stopped one.
bool settle_timeline_preview(EditorState& state, ai::CommandRegistry& commands, bool panel_open, bool in_play, u64& seen_generation);

} // namespace giant::editor
