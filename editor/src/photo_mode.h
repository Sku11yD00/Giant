// Photo mode while the world is played (set_photo_mode, get_photo_mode,
// take_photo; the pause menu's Photo mode): the game stands still as under
// a menu, and the picture is seen from a view of its own, flown round the
// moment: moved with the player's own keys (PlayerKeys: forward, back,
// left, right, run faster, jump up, down; Q and E down and up too), turned
// with the mouse, zoomed with the wheel (its field of view), tilted (Z and
// V; X level again), given depth of field (F on and off; [ and ] focus
// nearer and farther, - and = blur less and more), the game's UI hidden or
// shown (H), the picture's size chosen (P: as the window, 2, 4 or 8 times
// its pixels each way: large_photo.h), a picture taken (Enter) and left again (Esc, or the key the
// world binds to set_photo_mode). A gamepad: the sticks fly and turn, the
// triggers sink and rise, the shoulders tilt, the d-pad zooms (up, down)
// and pulls the focus (left, right), the right stick pressed turns depth
// of field on and off, the left stick pressed goes through the sizes, Back levels, X hides the UI, Y takes a picture and
// Start leaves. A key the player has put a move on is
// that move's, not one of these. The view stays within `reach` metres of
// where it was when the mode began (a game says how far a player may look
// round); it is not kept out of the ground or walls.
//
// The view is the picture's alone (PhotoView, round a frame's drawing):
// the game's camera stays at the player's eyes, so what follows it (the
// world streamed in round the player, what is heard, rigs, saves) is as it
// was, and leaving changes nothing. Flying allocates nothing a frame.
#pragma once

#include "editor_commands.h"
#include "player_keys.h"

#include "giant/core/math.h"
#include "giant/core/types.h"
#include "giant/platform/input.h"

#include <span>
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
    u32 size = 1;            // a picture's pixels, times the window's each way: 1 to k_most_size (kept from one time to the next)
    bool operator==(const PhotoShot&) const = default;
};

class PhotoMode {
public:
    static constexpr u32 k_most_size = 8;
    static constexpr float k_min_fov = 5.0f;
    static constexpr float k_max_fov = 120.0f;
    static constexpr float k_max_tilt = 90.0f;
    static constexpr float k_min_focus = 0.05f;
    static constexpr float k_max_focus = 100000.0f;
    static constexpr float k_default_reach = 100.0f; // metres (a giant framed whole)
    static constexpr float k_max_reach = 10000.0f;
    static constexpr float k_degrees_per_point = 0.1f;  // the mouse, at a 60 degree field of view (finer zoomed in)
    static constexpr float k_tilt_per_second = 45.0f;   // degrees
    static constexpr float k_focus_per_second = 2.0f;   // times nearer or farther
    static constexpr float k_blur_per_second = 0.5f;
    static constexpr float k_wheel_zoom = 0.9f;         // the field of view times this a notch
    static constexpr float k_zoom_per_second = 2.0f;    // a pad's d-pad held: times nearer or wider
    static constexpr float k_first_focus = 5.0f;        // metres, when F first turns depth of field on

    bool on() const { return m_on; }
    // Begins from where the view is; `reach` (0.5 to k_max_reach) how far from there it may go.
    void begin(const EditorCamera& camera, float reach = k_default_reach);
    // Ends (the game's camera was never moved: nothing to hand back).
    void end();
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
        bool sized = false; // another picture size chosen (shot().size)
    };
    // `keys`: the player's (their moves fly it); `binds`: the world's (the one that runs
    // set_photo_mode leaves it).
    Asked handle_input(const std::vector<platform::InputEvent>& events, const PlayerKeys& keys = PlayerKeys::defaults(),
                       std::span<const world::KeyBind> binds = {});
    // The view moved by what is held, over `seconds` of the real clock (the game's stands still);
    // `look` the player's mouse speed (GameMenus::Settings::look_sensitivity).
    void update(float seconds, float look = 1.0f);
    // A gamepad in photo mode (each -1 to 1, past dead zones): the left stick flies, the right
    // turns, `rise` (the right trigger less the left) goes up and down.
    void fly_by_sticks(float move_x, float move_y, float look_x, float look_y, float rise, float seconds, float look = 1.0f);
    static constexpr float k_stick_degrees_per_second = 120.0f;
    // `camera` as the picture sees it (off: as it is).
    EditorCamera view(const EditorCamera& camera) const;
    // Metres a second it flies (Shift: k_fast times): by its reach, a room and a valley both at a fair pace.
    float speed() const;
    static constexpr float k_fast = 4.0f;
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
    float m_last_focus = k_first_focus; // what F turns back on
    DVec3 m_anchor{};
    float m_reach = k_default_reach;
    bool m_held[14] = {}; // forward, back, left, right, down, up, tilt left, tilt right, focus near, far, blur less, more, zoom in, out
    bool m_fast = false;
    float m_look_x = 0.0f, m_look_y = 0.0f, m_wheel = 0.0f;
    bool m_take = false;
    u32 m_taken = 0;
};

// The game's camera as photo mode sees it while a frame is drawn, and as it was after.
class PhotoView {
public:
    // `from`: another camera to begin from (null: `camera` as it is).
    PhotoView(const PhotoMode& photo, EditorCamera& camera, const EditorCamera* from = nullptr)
        : m_camera(camera), m_kept(camera), m_on(photo.on() || from != nullptr) {
        if (m_on) camera = photo.view(from != nullptr ? *from : camera);
    }
    ~PhotoView() {
        if (m_on) m_camera = m_kept;
    }
    PhotoView(const PhotoView&) = delete;
    PhotoView& operator=(const PhotoView&) = delete;

private:
    EditorCamera& m_camera;
    EditorCamera m_kept;
    bool m_on;
};

} // namespace giant::editor
