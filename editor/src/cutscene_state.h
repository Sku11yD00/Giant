// Playing a cutscene (timeline piece 1; world/cutscene.h). One plays at a
// time, a copy of it taken when it starts (play it again to see an edit;
// set_cutscene, the key commands and their undo do that for the one
// playing, keeping its time).
//
// While it plays its camera keys drive the view (the editor's camera or
// play's eyes), handed back when it ends, each part by itself (where it is,
// where it looks, its field of view: one someone else set since is theirs);
// its tracks move their entities in the view only (poses(): drawn there,
// never written into the scene or the undo history; gone when it ends; while physics simulates
// their bodies follow, kinematic: PhysicsState::drive_posed); and
// its clip and sound events fire once each as time passes them, also when a
// long frame or a seek jumps over them. Events are put by in a queue made
// once, at its cap, and run by run_fired as the commands they stand for
// (play_animation, speak, play_sound), from the main loop, off the undo
// history, at most k_events_per_frame a frame (the rest wait, in order).
//
// Camera keys that look at an entity face where it is drawn at that moment,
// in the renderer's order (drawn_pose.h): grown, its track's pose when the
// cutscene moves it, the physics', its ragdoll's, its walker's, its
// swing's (`drawn_poses`: set by main), else where the scene has it; aimed
// at the middle of a skinned character's body (`meshes`) unless the key
// gives an offset. Posed after the tracks, and aimed again (aim) once the
// others have posed their entities for the frame drawn, so the camera
// follows the entity in that frame. One not there leaves the key's own yaw
// and pitch (look_missing()).
//
// Time moves by the frame's seconds times the speed (update), or by a fixed
// step (advance: frames exported one by one, always posed at exactly the
// time). While frames step over half a loop or more (update), the view and
// entities stay where they were shown (shown_time). A frame costs a binary
// search and a curve per track, however many times a loop goes round in it;
// once its entities are posed nothing is allocated
// on a frame that fires no events (an event runs as a command, with its
// arguments as JSON).
#pragma once

#include "drawn_pose.h"

#include "giant/core/math.h"
#include "giant/core/types.h"
#include "giant/world/cutscene.h"
#include "giant/world/scene.h"

#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace giant::ai {
class CommandRegistry;
}

namespace giant::editor {

struct EditorCamera;
class LiveReport;
class MeshLibrary;

// Where an entity a camera key looks at is drawn (world::CameraLookTargets): the first of `drawn`
// that poses it (drawn_pose.h: the renderer's order), else where the scene has it; not in the scene:
// not there. With `tracks` (a cutscene not playing, or a time other than the one shown), that
// cutscene's track pose at the time asked stands in for drawn.cutscene. `centre` (no offset given):
// a skinned character (its mesh in `meshes`) is aimed at the middle of its box, not its feet.
class CutsceneLookTargets final : public world::CameraLookTargets {
public:
    CutsceneLookTargets(const world::Scene& scene, const DrawnPoseMaps& drawn, const MeshLibrary* meshes,
                        const world::Cutscene* tracks = nullptr)
        : m_scene(scene), m_drawn(drawn), m_meshes(meshes), m_tracks(tracks) {}
    std::optional<DVec3> look_target(u64 entity, double t, bool centre) const override;

private:
    const world::Scene& m_scene;
    DrawnPoseMaps m_drawn;
    const MeshLibrary* m_meshes;
    const world::Cutscene* m_tracks;
};

class CutsceneState {
public:
    static constexpr float k_max_speed = 16.0f;
    // Events put by and not yet run. A step fires each event once at most
    // (its clips and sounds: 2048 at most), so two steps' worth (a
    // step_cutscene and the frame's own) fit before any is dropped.
    static constexpr usize k_max_fired = 4 * world::k_max_cutscene_events;
    // Events run a frame (each a command: a clip, a sound heard through the world); the rest wait.
    static constexpr usize k_events_per_frame = 32;
    // Entities noted as moved, or to draw again, between clear_moved calls:
    // two cutscenes' tracks (one let go, another posed). Past it, redraw_all().
    static constexpr usize k_max_noted = 2 * world::k_max_cutscene_tracks;
    // A loop's view and entities kept where shown (update) from frames stepping this share of it
    // on, until they step less than k_unfreeze_share (so frames wavering about half do not flip it).
    static constexpr double k_freeze_share = 0.5;
    static constexpr double k_unfreeze_share = 0.4;

    CutsceneState();

    // Starts `name` (the scene's) from `from` seconds at `speed` (0 to
    // k_max_speed; 0 holds it there). Events before `from` do not fire;
    // those of the one before still waiting are dropped (counted). While it
    // drives the view in play, `lock_player` keeps the player's keys and
    // mouse from moving them; `skippable`: Esc (or stop_cutscene with
    // `skip`) ends it. Each play is a new serial(); the camera is taken
    // again (camera_given_up() cleared). Empty: playing; else why not.
    //
    // The same cutscene again in the same scene while it plays (a scrub: one
    // a frame) neither copies it nor lets its entities go: its copy is
    // current already (every edit of it is followed by refresh), so it is
    // only moved to `from` (no events fired), its speed set and posed.
    // Rule: every in-place write to scene.cutscenes calls follow_edit (cutscene_commands.cpp) or replaces the Scene.
    std::string play(const world::Scene& scene, std::string_view name, double from, float speed,
                     bool lock_player = true, bool skippable = true);
    // Replaces the one playing with its edited copy, at the same time (events
    // already passed do not fire again, those at its end neither when it is
    // there). Its time is kept within its length.
    void refresh(const world::Cutscene& cutscene);
    // Ends it (its end reached): the view handed back at the next
    // apply_camera, its entities back where the scene has them. Events
    // waiting still run.
    void stop();
    // Ends it now (stop_cutscene, a skip, another scene): as stop, and the
    // events waiting are dropped (counted).
    void cancel();
    bool playing() const { return m_playing; }
    // Moved to `seconds` without firing what lies between (events from there on fire as time passes them).
    void seek(double seconds);
    void set_speed(float speed) { m_speed = speed; }

    // Before the scene is drawn each frame: another scene loaded since it
    // started (or since the events waiting were fired): cancelled.
    void follow(const world::Scene& scene);
    // Each frame: time moved on by `frame_seconds` times the speed, then the
    // view and the tracks posed. Another scene loaded since play: cancelled.
    void update(const world::Scene& scene, double frame_seconds);
    // Time moved on by exactly `seconds` (not times the speed), events
    // passed fired, posed. Another scene: cancelled.
    void advance(const world::Scene& scene, double seconds);
    // Drives the camera while it has camera keys, and hands it back after:
    // each part (position; yaw and pitch; field of view, when its keys set
    // one) as it was, or as someone else has set it since (play's eyes
    // rewrite position and look every frame, set_camera). Call after the
    // camera's own update each frame.
    void apply_camera(EditorCamera& camera);
    // The camera sampled again at the time shown (nothing else moves): keys looking at entities face
    // where the others posed them since (growth, walkers, ragdolls, swing: the frame about to be drawn,
    // the exported one too). Then apply_camera. Nothing when it is not playing or has no camera keys.
    void aim(const world::Scene& scene);
    // Runs the events put by, in order, as commands (off the undo history),
    // at most k_events_per_frame. Returns how many ran (failed ones counted,
    // their last error kept).
    u32 run_fired(ai::CommandRegistry& commands);

    // Where its tracks' entities are drawn now (empty when nothing plays).
    const std::unordered_map<world::EntityId, world::Transform>& poses() const { return m_poses; }
    // Entities moved since the last clear_moved (drawn elsewhere, moved in place), and those
    // that started or stopped being posed (their cells drawn again: kept out of the voxel world while posed).
    // Each once. More than k_max_noted: redraw_all() (draw every cell again).
    std::span<const world::EntityId> moved() const { return m_moved; }
    std::span<const world::EntityId> redraw() const { return m_redraw; }
    bool redraw_all() const { return m_redraw_all; }
    void clear_moved() {
        m_moved.clear();
        m_redraw.clear();
        m_redraw_all = false;
    }

    struct Fired {
        enum class Kind : u8 { clip, sound };
        Kind kind = Kind::clip;
        u32 index = 0; // in the playing copy's clips or sounds
    };
    // Those waiting to run, in order.
    std::span<const Fired> fired() const { return m_fired; }

    // What it is doing, for get_cutscene_state.
    const world::Cutscene& cutscene() const { return m_cutscene; }
    double time() const { return m_time; }
    // The moment the view and its tracks' entities are posed at: time(), except while frames
    // (update) step over half a loop or more: what it showed before is kept. advance: always time().
    double shown_time() const { return m_shown; }
    float speed() const { return m_speed; }
    bool held() const { return m_held; }       // at its end, held there (end: hold)
    bool drives_camera() const { return m_playing && !m_cutscene.camera.empty() && !m_camera_given_up; }
    // The player's keys and mouse kept from moving them (in play): it drives the view and was played with lock_player.
    bool locks_player() const { return drives_camera() && m_lock_player && !m_held; } // (held at its end: the player is free again)
    bool skippable() const { return m_playing && m_skippable; }
    // The flags it was played with (playing or not: those of the last played once it has ended).
    bool lock_player() const { return m_lock_player; }
    bool skippable_flag() const { return m_skippable; }
    // Counts play() calls: which play this is (the Timeline panel's preview is the one it started).
    u64 serial() const { return m_serial; }

    // Held (speed 0) its camera may be given up: the person flies the editor camera (any fly input
    // while it is held), and from then on until the next play() it poses its entities but leaves
    // the camera's position and look where the person puts them (its field of view still keyed).
    // Nothing is handed back for them when it ends: the person has the camera.
    bool camera_yields() const { return drives_camera() && m_speed == 0.0f; }
    void give_up_camera();
    bool camera_given_up() const { return m_camera_given_up; }
    u32 passes() const { return m_passes; }    // times a looping one went round
    u32 posed() const { return m_posed; }      // entities its tracks posed last update
    u32 missing() const { return m_missing; }  // tracks whose entity is not in the scene (deleted, or a cell not loaded)
    // A camera key in use (the one at or before the time shown, or the next) looks at an entity not
    // there: its own yaw and pitch were used.
    bool look_missing() const { return m_look_missing; }
    // Where entities are drawn other than by the scene (set by main, its `cutscene` left null: this
    // one's poses() stand there; cleared by main before those it points at go): for an entity a
    // camera key looks at.
    DrawnPoseMaps drawn_poses;
    const MeshLibrary* meshes = nullptr; // (set by main: skinned characters aimed at their middle)
    // What a camera key looks at, where it is drawn now (drawn_poses, with this one's track poses).
    CutsceneLookTargets look_targets(const world::Scene& scene) const;
    u64 clips_fired() const { return m_clips_fired; }   // since play
    u64 sounds_fired() const { return m_sounds_fired; } // since play
    u64 dropped() const { return m_dropped; }  // events not run: past the queue's cap, or waiting when it was cancelled or replaced
    u64 failed() const { return m_failed; }    // events whose command failed (since play)
    const std::string& last_error() const { return m_last_error; }
    const world::CameraPose& camera_pose() const { return m_camera; }

    // What it holds, for take_live_snapshot.
    void report_live(LiveReport& report) const;

private:
    void fire_until(double to, bool inclusive);
    void step(double seconds);
    // advance and update: stepped (keep_shown: posed where shown before), posed. Another scene: cancelled.
    void move_on(const world::Scene& scene, double seconds, bool keep_shown);
    void pose(const world::Scene& scene);
    void let_go();
    void drop_fired();
    void note(std::vector<world::EntityId>& list, world::EntityId id);

    world::Cutscene m_cutscene;
    u64 m_scene = 0; // the scene's identity when it started
    bool m_playing = false;
    bool m_held = false;
    bool m_lock_player = true;
    bool m_skippable = true;
    bool m_camera_given_up = false;
    u64 m_serial = 0;
    double m_time = 0.0;
    double m_shown = 0.0; // posed at (shown_time)
    bool m_frozen = false; // update keeps m_shown: frames step over half the loop (k_freeze_share)
    float m_speed = 1.0f;
    u32 m_passes = 0;
    usize m_next_clip = 0;
    usize m_next_sound = 0;

    world::CameraPose m_camera;
    // Each part of the camera to hand back (none: not taken), and the one
    // last written there (another seen there: someone set it, and theirs is kept).
    struct Look {
        float yaw = 0.0f, pitch = 0.0f;
        bool operator==(const Look&) const = default;
    };
    std::optional<DVec3> m_saved_position;
    std::optional<Look> m_saved_look;
    std::optional<float> m_saved_fov;
    DVec3 m_written_position{};
    Look m_written_look;
    float m_written_fov = 0.0f;

    std::unordered_map<world::EntityId, world::Transform> m_poses;
    std::vector<world::EntityId> m_moved;
    std::vector<world::EntityId> m_redraw;
    bool m_redraw_all = false;
    std::vector<Fired> m_fired;
    u32 m_posed = 0;
    u32 m_missing = 0;
    bool m_look_missing = false;
    u64 m_clips_fired = 0;
    u64 m_sounds_fired = 0;
    u64 m_dropped = 0;
    u64 m_failed = 0;
    std::string m_last_error;
};

} // namespace giant::editor
