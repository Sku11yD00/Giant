// Camera rigs while the world is played (world::CameraRig, kept with the
// scene: set_camera_rig, remove_camera_rig, get_camera_rigs, use_camera_rig,
// shake_camera). Cinemachine's virtual cameras for Giant: one rig at a time
// sets the view in place of the player's own eyes (follow, orbit, fixed),
// lagging as it is told (damping), kept out of walls and the ground, blended
// in and back out over seconds (eased, angles the short way round); and a
// shake on top of whatever sets the view (a blast, a stomp near), as trauma
// that fades: smooth noise in where it looks and stands.
//
// Applied each play frame after the player's camera and before a cutscene's
// (a cutscene playing has the view, unshaken). One ray a frame at most (a
// colliding rig), nothing allocated a frame.
#pragma once

#include "drawn_pose.h"
#include "editor_commands.h"

#include "giant/core/types.h"
#include "giant/world/scene.h"

#include <optional>
#include <string>

namespace giant::sim {
class PhysicsWorld;
}

namespace giant::editor {

// What the rigs follow, a frame.
struct RigTargets {
    std::optional<DVec3> player_feet; // while one plays: where it is drawn (between the physics' steps)
    float player_yaw = 0.0f;          // where the player looks (degrees, as a camera's)
    DrawnPoseMaps drawn;              // where entities are drawn when something other than the scene poses them
    const sim::PhysicsWorld* physics = nullptr; // the fixed world a colliding rig is kept out of (null: none)
};

class CameraRigs {
public:
    CameraRigs() { m_active.reserve(world::k_max_name_bytes); } // (nothing allocated when a rig is used)
    struct Pose {
        DVec3 position{};
        float yaw = 0.0f;   // degrees, as a camera's
        float pitch = 0.0f;
        float fov = 60.0f;
    };
    static constexpr float k_most_blend = 30.0f;     // seconds
    static constexpr float k_shake_degrees = 4.0f;   // where it looks, at full trauma
    static constexpr float k_shake_metres = 0.12f;   // where it stands, at full trauma
    static constexpr float k_clear = 0.3f;           // metres a colliding rig keeps from what stops it
    static constexpr float k_nearest = 0.2f;         // and never nearer what it looks at than this

    // Turns the view to the rig `name` (empty: back to the player's eyes),
    // blended over `blend` seconds (0: at once) from where the view is now.
    // False: no such rig (nothing changes).
    bool use(const world::Scene& scene, const std::string& name, float blend);
    // Shakes the view: `strength` (0 to 1) added to the trauma left (at
    // most 1), which fades to nothing over `seconds`; `hz` how fast it
    // shakes. Felt as trauma squared (small knocks barely move it).
    void shake(float strength, float seconds, float hz);

    // Each play frame, after the player's camera is set: the view set by
    // the rig in use and the blend under way, then shaken.
    void apply(const world::Scene& scene, const RigTargets& targets, EditorCamera& camera, double seconds);
    // Play stopped (or a game loaded): back to the player's eyes, no shake.
    void stop();

    // The rig in use (empty: the player's eyes) and how far the blend to it
    // has come (1: done).
    const std::string& active() const { return m_active; }
    float blended() const;
    // A rig sets the view now (in use, or blending out of one).
    bool drives() const { return m_shown || (m_from && m_from_driven && blended() < 1.0f); }
    float trauma() const { return m_trauma; }
    // Where the view was put by the last apply (none before one).
    const std::optional<Pose>& last() const { return m_last; }
    // The view's own field of view (what it hands back), once one apply has run.
    const std::optional<float>& view_fov() const { return m_base_fov; }

private:
    std::optional<Pose> rig_pose(const world::Scene& scene, const world::CameraRig& rig, const RigTargets& targets, float dt);

    std::string m_active;
    std::optional<Pose> m_from;   // where the blend started (none: no blend)
    bool m_from_pending = false;  // (used before any apply: the blend starts from the next frame's view)
    bool m_from_driven = false;   // a rig had the view where the blend started
    std::optional<float> m_to_yaw; // the blend's goal yaw, unwrapped (its way round chosen once)
    float m_from_sway = 0.0f;     // the sway blended out of
    float m_sway_now = 0.0f;      // the sway the view has now
    bool m_shown = false;         // the rig in use set the view this frame
    float m_blend = 0.0f;         // its seconds
    float m_blend_t = 0.0f;       // seconds into it
    std::optional<Pose> m_last;   // what the last apply put the view at
    // The rig's own, lagging (where it is, where it looks), started afresh on its first frame.
    bool m_rig_started = false;
    DVec3 m_rig_at{};             // follow, orbit: what it follows (lagging); fixed: where it stands
    float m_rig_facing = 0.0f;    // follow: which way what it follows faces (lagging)
    float m_rig_clear = 1.0f;     // the share of the way out a colliding rig may stand (in at once, easing out)
    float m_rig_yaw = 0.0f;
    float m_rig_pitch = 0.0f;
    double m_rig_time = 0.0;      // seconds in use (an orbit's turn)
    std::optional<Pose> m_rig_last; // where it last put the view (held when what it follows is gone)
    // The view's own field of view, handed back when the rigs let go.
    std::optional<float> m_base_fov;
    float m_written_fov = 0.0f;
    float m_trauma = 0.0f;
    float m_trauma_fade = 1.0f;   // per second
    float m_shake_hz = 10.0f;
    double m_shake_phase = 0.0;   // radians of the shake's noise (moved on by its rate: no jump when it changes)
    double m_sway_phase = 0.0;
};

} // namespace giant::editor
