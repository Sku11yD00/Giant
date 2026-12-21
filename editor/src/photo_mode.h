// Photo mode while the world is played (set_photo_mode, get_photo_mode,
// take_photo): the game stands still as under a menu, and the view leaves
// the player's eyes to be flown round the moment: moved (W A S D, Q down,
// E up, Shift faster), turned with the mouse, zoomed with the wheel (its
// field of view), tilted (Z and C; X level again), given depth of field (F
// on and off; [ and ] focus nearer and farther, - and = blur less and
// more), the game's UI hidden or shown (H), a picture taken (Enter or
// Space) and left again (Esc). The view stays within `reach` metres of
// where it was when the mode began (a game says how far a player may
// look round).
//
// The camera is the frame's alone: leaving hands the view back as it was.
// Nothing is allocated a frame.
#pragma once

#include "editor_commands.h"

#include "giant/core/math.h"
#include "giant/core/types.h"
#include "giant/platform/input.h"

#include <vector>

namespace giant::editor {

struct PhotoShot {
    DVec3 position{};
    float yaw = 0.0f;   // degrees, as a camera's
    float pitch = 0.0f; // -89 to 89
    float tilt = 0.0f;  // degrees the picture is turned about the way it looks (clockwise positive), -90 to 90
    float fov = 60.0f;  // vertical, degrees: k_min_fov to k_max_fov
    float focus = 0.0f; // metres to what is sharp; 0: no depth of field of its own (the view's settings')
    float focus_blur = 0.5f; // 0 to 1
    bool hide_ui = false;    // the game's UI not drawn (the picture alone)
    bool operator==(const PhotoShot&) const = default;
};

class PhotoMode {
public:
    static constexpr float k_min_fov = 5.0f;
    static constexpr float k_max_fov = 120.0f;
    static constexpr float k_max_tilt = 90.0f;
    static constexpr float k_min_focus = 0.05f;
    static constexpr float k_max_focus = 100000.0f;
    static constexpr float k_default_reach = 30.0f; // metres
    static constexpr float k_max_reach = 10000.0f;
    static constexpr float k_degrees_per_point = 0.1f;  // the mouse, at a 60 degree field of view (finer zoomed in)
    static constexpr float k_tilt_per_second = 45.0f;   // degrees
    static constexpr float k_focus_per_second = 2.0f;   // times nearer or farther
    static constexpr float k_blur_per_second = 0.5f;
    static constexpr float k_wheel_zoom = 0.9f;         // the field of view times this a notch
    static constexpr float k_first_focus = 5.0f;        // metres, when F first turns depth of field on

    bool on() const { return m_on; }
    // Begins from where the view is; `reach` (0.5 to k_max_reach) how far from there it may go.
    void begin(const EditorCamera& camera, float reach = k_default_reach);
    // Ends: the view handed back as it was when it began.
    void end(EditorCamera& camera);
    const PhotoShot& shot() const { return m_shot; }
    float reach() const { return m_reach; }
    const DVec3& anchor() const { return m_anchor; }
    // `shot` within its ranges and the reach (numbers that are none: as they were).
    void set_shot(const PhotoShot& shot);
    void set_reach(float reach);

    // A frame's input while on. What it asked for beside moving the view.
    struct Asked {
        bool leave = false;
        bool take = false;
    };
    Asked handle_input(const std::vector<platform::InputEvent>& events);
    // The view moved by what is held, over `seconds` of the real clock (the game's stands still).
    void update(float seconds);
    // The view put where the shot has it (each frame while on, after everything else that sets it).
    void apply(EditorCamera& camera) const;
    // `orientation` (the camera's) with the shot's tilt.
    Quat tilted(const Quat& orientation) const;

    // A picture asked for by key, taken at the start of the next frame (take_photo).
    bool take_waiting() const { return m_take; }
    void taken() { m_take = false, ++m_taken; }
    void forget_take() { m_take = false; } // (it could not be taken)
    void ask_take() { m_take = true; }
    u32 pictures() const { return m_taken; }

private:
    PhotoShot clamped(PhotoShot shot) const;

    bool m_on = false;
    PhotoShot m_shot;
    EditorCamera m_before; // the view handed back
    DVec3 m_anchor{};
    float m_reach = k_default_reach;
    bool m_held[12] = {}; // forward, back, left, right, down, up, tilt left, tilt right, focus near, far, blur less, more
    bool m_fast = false;
    float m_look_x = 0.0f, m_look_y = 0.0f, m_wheel = 0.0f;
    bool m_take = false;
    u32 m_taken = 0;
};

} // namespace giant::editor
