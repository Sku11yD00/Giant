// Playing a cutscene (timeline piece 1; world/cutscene.h). One plays at a
// time, a copy of it taken when it starts (play it again to see an edit;
// set_cutscene does that for the one playing, keeping its time).
//
// While it plays its camera keys drive the view (the editor's camera or
// play's eyes), handed back when it ends; its tracks move their entities in
// the view only (poses(): drawn there, never written into the scene or the
// undo history; gone when it ends); and its clip and sound events fire once
// each as time passes them, also when a long frame or a seek jumps over
// them. Events are put by in a queue made once, at its cap, and run by
// run_fired as the commands they stand for (play_animation, speak,
// play_sound), from the main loop, off the undo history.
//
// Time moves by the frame's seconds times the speed (update), or by a fixed
// step (advance: frames exported one by one). A frame costs a binary search
// and a curve per track: nothing is made in it.
#pragma once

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

class CutsceneState {
public:
    static constexpr float k_max_speed = 16.0f;
    // Events put by and not yet run (two passes of a looping one's).
    static constexpr usize k_max_fired = 4 * world::k_max_cutscene_events;

    CutsceneState();

    // Starts `name` (the scene's) from `from` seconds at `speed` (0 to
    // k_max_speed; 0 holds it there). Events before `from` do not fire.
    // Empty: playing; else why not.
    std::string play(const world::Scene& scene, std::string_view name, double from, float speed);
    // Replaces the one playing with its edited copy, at the same time (events
    // already passed do not fire again). Its time is kept within its length.
    void refresh(const world::Cutscene& cutscene);
    // Ends it: the view handed back at the next apply_camera, its entities back where the scene has them.
    void stop();
    bool playing() const { return m_playing; }
    // Moved to `seconds` without firing what lies between (events from there on fire as time passes them).
    void seek(double seconds);
    void set_speed(float speed) { m_speed = speed; }

    // Each frame: time moved on by `frame_seconds` times the speed, then the
    // view and the tracks posed. Another scene loaded since play: stopped.
    void update(const world::Scene& scene, double frame_seconds);
    // Time moved on by exactly `seconds` (not times the speed), events
    // passed fired, posed. Another scene: stopped.
    void advance(const world::Scene& scene, double seconds);
    // Drives the camera while it has camera keys, and hands it back after
    // (the camera as it was, or as someone else has set it since: play's eyes,
    // set_camera). Call after the camera's own update each frame.
    void apply_camera(EditorCamera& camera);
    // Runs the events put by, in order, as commands (off the undo history).
    // Returns how many ran (failed ones counted, their last error kept).
    u32 run_fired(ai::CommandRegistry& commands);

    // Where its tracks' entities are drawn now (empty when nothing plays).
    const std::unordered_map<world::EntityId, world::Transform>& poses() const { return m_poses; }
    // Entities moved since the last clear_moved (drawn elsewhere, moved in place), and those
    // that started or stopped being posed (their cells drawn again: kept out of the voxel world while posed).
    std::span<const world::EntityId> moved() const { return m_moved; }
    std::span<const world::EntityId> redraw() const { return m_redraw; }
    void clear_moved() {
        m_moved.clear();
        m_redraw.clear();
    }

    struct Fired {
        enum class Kind : u8 { clip, sound };
        Kind kind = Kind::clip;
        u32 index = 0; // in the playing copy's clips or sounds
    };
    std::span<const Fired> fired() const { return m_fired; }

    // What it is doing, for get_cutscene_state.
    const world::Cutscene& cutscene() const { return m_cutscene; }
    double time() const { return m_time; }
    float speed() const { return m_speed; }
    bool held() const { return m_held; }       // at its end, held there (end: hold)
    bool drives_camera() const { return m_playing && !m_cutscene.camera.empty(); }
    u32 passes() const { return m_passes; }    // times a looping one went round
    u32 posed() const { return m_posed; }      // entities its tracks posed last update
    u32 missing() const { return m_missing; }  // tracks whose entity is not in the scene (deleted, or a cell not loaded)
    u64 clips_fired() const { return m_clips_fired; }   // since play
    u64 sounds_fired() const { return m_sounds_fired; } // since play
    u64 dropped() const { return m_dropped; }  // events past the queue's cap (not run)
    u64 failed() const { return m_failed; }    // events whose command failed (since play)
    const std::string& last_error() const { return m_last_error; }
    const world::CameraPose& camera_pose() const { return m_camera; }

private:
    void fire_until(double to, bool inclusive);
    void step(double seconds);
    void pose(const world::Scene& scene);
    void let_go();
    void note(std::vector<world::EntityId>& list, world::EntityId id);

    world::Cutscene m_cutscene;
    u64 m_scene = 0; // the scene's identity when it started
    bool m_playing = false;
    bool m_held = false;
    double m_time = 0.0;
    float m_speed = 1.0f;
    u32 m_passes = 0;
    usize m_next_clip = 0;
    usize m_next_sound = 0;

    world::CameraPose m_camera;
    // The camera to hand back, and the one last written (another seen there: someone set it).
    struct View {
        DVec3 position{};
        float yaw = 0.0f, pitch = 0.0f, fov = 0.0f;
        bool operator==(const View&) const = default;
    };
    std::optional<View> m_saved;
    View m_written;

    std::unordered_map<world::EntityId, world::Transform> m_poses;
    std::vector<world::EntityId> m_moved;
    std::vector<world::EntityId> m_redraw;
    std::vector<Fired> m_fired;
    u32 m_posed = 0;
    u32 m_missing = 0;
    u64 m_clips_fired = 0;
    u64 m_sounds_fired = 0;
    u64 m_dropped = 0;
    u64 m_failed = 0;
    std::string m_last_error;
};

} // namespace giant::editor
