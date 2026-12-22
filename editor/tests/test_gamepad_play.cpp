// A gamepad in the game: its sticks walk and look in play (and fly photo
// mode), its buttons are keys for moves, binds and menus, and its rumble
// follows the player's setting.
#include "../src/editor_commands.h"
#include "../src/key_binds.h"
#include "../src/photo_mode.h"
#include "../src/physics_state.h"
#include "../src/play_state.h"
#include "../src/player_keys.h"

#include "giant_test.h"

#include <chrono>
#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

using namespace giant;
using namespace giant::editor;
using ai::Json;
using platform::InputEvent;
using platform::Key;

namespace {

bool near(double a, double b, double within = 1e-4) { return std::abs(a - b) <= within; }

InputEvent key(Key k, bool down) {
    InputEvent e;
    e.type = InputEvent::Type::key;
    e.key = k;
    e.down = down;
    return e;
}

struct Fixture {
    PhysicsState physics;
    PlayState play{physics};
    EditorState state;
    Fixture() { GIANT_CHECK(play.start(state.scene, state.camera, state.scene_generation)); }
};

// A pad that remembers what it was last told to shake with.
class FakePad final : public platform::Gamepad {
public:
    platform::GamepadState now;
    float low = -1.0f, high = -1.0f, seconds = -1.0f;
    int rumbles = 0;
    void poll(std::vector<InputEvent>&, double, bool) override {}
    const platform::GamepadState& state() const override { return now; }
    bool rumble(float l, float h, float s) override {
        low = l, high = h, seconds = s;
        ++rumbles;
        return now.connected;
    }
};

} // namespace

GIANT_TEST("gamepad keys: every pad button has a name a bind can use, read back to the same key; the defaults give the pad its moves") {
    for (u32 i = 0; i < platform::k_pad_buttons; ++i) {
        const Key k = platform::pad_button_key(i);
        const std::string_view name = key_name(k);
        GIANT_CHECK(platform::is_pad_key(k) && !name.empty() && name.size() <= 16 && name.starts_with("pad_"));
        world::KeyBind bind;
        bind.key = std::string(name);
        bind.command = "grow";
        GIANT_CHECK(world::key_bind_problem(bind).empty());
        GIANT_CHECK(key_from_name(name) == k);
    }
    GIANT_CHECK(!platform::is_pad_key(Key::right_super) && !platform::is_pad_key(Key::a) && !platform::is_pad_key(Key::count));
    const PlayerKeys keys = PlayerKeys::defaults();
    GIANT_CHECK(keys.action_of(Key::pad_a) == PlayerAction::jump && keys.action_of(Key::pad_b) == PlayerAction::down &&
                keys.action_of(Key::pad_left_stick) == PlayerAction::run && keys.action_of(Key::left_shift) == PlayerAction::run &&
                keys.action_of(Key::right_shift) == PlayerAction::run && keys.actions[static_cast<usize>(PlayerAction::jump)][2] == Key::pad_a &&
                keys.action_of(Key::pad_x) == PlayerAction::use && keys == keys.cleaned());
    // A world's bind on a pad button, and the player moving a move onto another.
    std::vector<world::KeyBind> binds(1);
    binds[0].key = "pad_x";
    binds[0].command = "grow";
    GIANT_CHECK(keys.bind_of(Key::pad_x, binds) == &binds[0]);
    PlayerKeys moved = keys;
    GIANT_CHECK(moved.set_action(PlayerAction::jump, 2, Key::pad_y, binds).empty() && moved.action_of(Key::pad_y) == PlayerAction::jump &&
                !moved.action_of(Key::pad_a));
    // The pad's own buttons are not a world's to bind (the move would win): refused as the player's keys are.
    GIANT_CHECK(key_kept_from_binds(Key::pad_a) && key_kept_from_binds(Key::pad_b) && key_kept_from_binds(Key::pad_left_stick) &&
                !key_kept_from_binds(Key::pad_x) && !key_kept_from_binds(Key::pad_up));
}

GIANT_TEST("gamepad play: the left stick walks as far as it is pushed, the right looks by its square; at rest the keys are left alone") {
    Fixture f;
    PlayState& play = f.play;
    const float yaw0 = play.yaw();
    play.handle_sticks(0.0f, 0.0f, 0.0f, 0.0f, 0.1f);
    GIANT_CHECK(play.input().forward == 0.0f && play.yaw() == yaw0);
    // Half forward, a little right.
    play.handle_sticks(0.25f, 0.5f, 0.0f, 0.0f, 0.016f);
    GIANT_CHECK(play.input().forward == 0.5f && play.input().right == 0.25f && !play.input().sprint);
    // Run's pad button clicked while it walks (the left stick pressed): runs until the stick rests.
    play.handle_input({key(Key::pad_left_stick, true)}, false);
    play.handle_sticks(0.0f, 1.0f, 0.0f, 0.0f, 0.016f);
    GIANT_CHECK(play.input().forward == 1.0f && play.input().sprint);
    play.handle_input({key(Key::pad_left_stick, false)}, false);
    play.handle_sticks(0.0f, 0.6f, 0.0f, 0.0f, 0.016f);
    GIANT_CHECK(play.input().sprint); // (let go of: still running)
    // Let go: stands still, and walks next time.
    play.handle_sticks(0.0f, 0.0f, 0.0f, 0.0f, 0.016f);
    GIANT_CHECK(play.input().forward == 0.0f && play.input().right == 0.0f && !play.input().sprint);
    play.handle_sticks(0.0f, 1.0f, 0.0f, 0.0f, 0.016f);
    GIANT_CHECK(!play.input().sprint);
    // The keyboard's shift runs the stick too; a pad button pressed meanwhile does not drop a held right shift.
    InputEvent shift = key(Key::right_shift, true);
    shift.modifiers = platform::modifier::shift;
    play.handle_input({shift}, false);
    play.handle_input({key(Key::pad_x, true)}, false);
    play.handle_sticks(0.0f, 1.0f, 0.0f, 0.0f, 0.016f);
    GIANT_CHECK(play.input().sprint);
    play.handle_input({key(Key::right_shift, false), key(Key::pad_x, false)}, false);
    // A cutscene that locks the player lets the keys go: a stick held as it began walks nobody through it.
    play.handle_sticks(1.0f, 1.0f, 0.0f, 0.0f, 0.016f);
    play.release_keys();
    GIANT_CHECK(play.input().forward == 0.0f && play.input().right == 0.0f && !play.input().sprint);
    play.handle_sticks(0.0f, 0.0f, 0.0f, 0.0f, 0.016f);
    GIANT_CHECK(play.input().forward == 0.0f);
    // The keys walk while the stick rests, and the stick at rest does not stop them.
    play.handle_input({key(Key::w, true)}, false);
    play.handle_sticks(0.0f, 0.0f, 0.0f, 0.0f, 0.016f);
    GIANT_CHECK(play.input().forward == 1.0f);
    play.handle_input({key(Key::w, false)}, false);
    GIANT_CHECK(play.input().forward == 0.0f);
    // The keys held while the stick walks and rests again: the keys walk on, with no frame stood still.
    play.handle_input({key(Key::w, true)}, false);
    play.handle_sticks(-1.0f, 0.0f, 0.0f, 0.0f, 0.016f);
    GIANT_CHECK(play.input().right == -1.0f);
    play.handle_input({}, false);
    play.handle_sticks(0.0f, 0.0f, 0.0f, 0.0f, 0.016f);
    GIANT_CHECK(play.input().forward == 1.0f && play.input().right == 0.0f);
    play.handle_input({key(Key::w, false)}, false);
    // set_input's walk is not stopped by a stick that never moved, and comes back after one that did.
    PlayerInput told;
    told.forward = 0.7f;
    play.set_input(told);
    play.handle_sticks(0.0f, 0.0f, 0.0f, 0.0f, 0.016f);
    GIANT_CHECK(near(play.input().forward, 0.7));
    play.handle_sticks(1.0f, 0.0f, 0.0f, 0.0f, 0.016f);
    GIANT_CHECK(play.input().forward == 0.0f && play.input().right == 1.0f);
    play.handle_sticks(0.0f, 0.0f, 0.0f, 0.0f, 0.016f);
    GIANT_CHECK(near(play.input().forward, 0.7) && play.input().right == 0.0f);
    play.set_input({});
    // Look: right turns right (yaw down), pushed home a second turns k_stick_degrees_per_second; half pushed a quarter.
    play.handle_sticks(0.0f, 0.0f, 1.0f, 0.0f, 0.1f);
    GIANT_CHECK(near(std::remainder(play.yaw() - yaw0, 360.0f), -0.1 * PlayState::k_stick_degrees_per_second, 1e-3));
    const float yaw1 = play.yaw();
    play.handle_sticks(0.0f, 0.0f, -0.5f, 0.0f, 0.1f);
    GIANT_CHECK(near(std::remainder(play.yaw() - yaw1, 360.0f), 0.25 * 0.1 * PlayState::k_stick_degrees_per_second, 1e-3));
    // Up looks up, held at the top; the player's look speed scales it.
    const float pitch0 = play.pitch();
    play.stick_sensitivity = 2.0f;
    play.look_sensitivity = 0.25f; // (the mouse's: not the stick's)
    play.handle_sticks(0.0f, 0.0f, 0.0f, 1.0f, 0.05f);
    GIANT_CHECK(near(play.pitch() - pitch0, 2.0 * 0.05 * PlayState::k_stick_degrees_per_second, 1e-3));
    play.stick_inverted = true;
    play.handle_sticks(0.0f, 0.0f, 0.0f, 1.0f, 0.05f);
    GIANT_CHECK(near(play.pitch(), pitch0, 1e-3));
    play.stick_inverted = false;
    for (int i = 0; i < 100; ++i) play.handle_sticks(0.0f, 0.0f, 0.0f, 1.0f, 0.25f);
    GIANT_CHECK(play.pitch() == 89.0f);
    // Bad numbers and bad times: nothing moves, nothing breaks.
    const float nan = std::nanf("");
    const float yaw2 = play.yaw();
    play.handle_sticks(nan, nan, nan, nan, 0.1f);
    play.handle_sticks(0.0f, 0.0f, 1.0f, 1.0f, nan);
    play.handle_sticks(0.0f, 0.0f, 1.0f, 1.0f, -5.0f);
    GIANT_CHECK(play.yaw() == yaw2 && std::isfinite(play.pitch()) && play.input().forward == 0.0f);
    play.handle_sticks(50.0f, -50.0f, 0.0f, 0.0f, 0.016f);
    GIANT_CHECK(play.input().right == 1.0f && play.input().forward == -1.0f);
    // The jump button is a key like any other (no crash without ground; it is the press that counts).
    play.handle_input({key(Key::pad_a, true), key(Key::pad_a, false)}, false);
    // Not playing: nothing.
    play.stop(f.state.camera);
    play.handle_sticks(1.0f, 1.0f, 1.0f, 1.0f, 0.1f);
    GIANT_CHECK(!play.playing());
}

GIANT_TEST("play: run pressed once (a player's setting) runs the walk, or the next one, until pressed again or stood still; held as ever without it") {
    Fixture f;
    PlayState& play = f.play;
    const auto step = [&](double seconds) { (void)play.before_step(f.state.scene, f.state.camera, f.state.scene_generation, seconds); };
    const auto tap = [&](Key k) { play.handle_input({key(k, true), key(k, false)}, false); };
    // Without the setting: run is held.
    play.handle_input({key(Key::w, true), key(Key::left_shift, true)}, false);
    GIANT_CHECK(play.input().forward == 1.0f && play.input().sprint);
    play.handle_input({key(Key::left_shift, false)}, false);
    GIANT_CHECK(!play.input().sprint);
    // With it: a press and release runs on.
    play.run_toggles = true;
    tap(Key::left_shift);
    play.handle_input({}, false);
    step(0.016);
    GIANT_CHECK(play.input().forward == 1.0f && play.input().sprint);
    // The key repeating while held is no second press; a second press walks again.
    InputEvent again = key(Key::left_shift, true);
    again.repeat = true;
    play.handle_input({again}, false);
    GIANT_CHECK(play.input().sprint);
    play.handle_input({key(Key::left_shift, false)}, false);
    tap(Key::left_shift);
    GIANT_CHECK(!play.input().sprint);
    // One finger changing direction (W let go, then A): the moment between keeps the run.
    tap(Key::left_shift);
    step(0.016);
    play.handle_input({key(Key::w, false)}, false);
    for (int i = 0; i < 12; ++i) step(0.016); // (0.19 s with no key)
    play.handle_input({key(Key::a, true)}, false);
    step(0.016);
    GIANT_CHECK(play.input().right == -1.0f && play.input().sprint);
    // Stood still for longer than the rest: the next walk is a walk.
    play.handle_input({key(Key::a, false)}, false);
    for (int i = 0; i < 30; ++i) step(0.016);
    play.handle_input({key(Key::w, true)}, false);
    step(0.016);
    GIANT_CHECK(play.input().forward == 1.0f && !play.input().sprint);
    play.handle_input({key(Key::w, false)}, false);
    // Pressed while standing (a hand that presses one key at a time): it waits, however long, for the walk and runs it.
    tap(Key::left_shift);
    for (int i = 0; i < 200; ++i) step(0.016);
    play.handle_input({key(Key::w, true)}, false);
    step(0.016);
    GIANT_CHECK(play.input().sprint);
    // ...and a second press while it waited would have taken it back.
    play.handle_input({key(Key::w, false)}, false);
    for (int i = 0; i < 30; ++i) step(0.016);
    tap(Key::left_shift);
    tap(Key::left_shift);
    play.handle_input({key(Key::w, true)}, false);
    step(0.016);
    GIANT_CHECK(!play.input().sprint);
    // A pad's run button while the keys walk is a press as the keyboard's is.
    tap(Key::pad_left_stick);
    step(0.016);
    GIANT_CHECK(play.input().sprint);
    tap(Key::pad_left_stick);
    GIANT_CHECK(!play.input().sprint);
    play.handle_input({key(Key::w, false)}, false);
    // The stick's walk takes the keyboard's run press too, until it has rested.
    play.handle_sticks(0.0f, 1.0f, 0.0f, 0.0f, 0.016f);
    tap(Key::left_shift);
    play.handle_sticks(0.0f, 1.0f, 0.0f, 0.0f, 0.016f);
    step(0.016);
    GIANT_CHECK(play.input().sprint);
    play.handle_sticks(0.0f, 0.0f, 0.0f, 0.0f, 0.016f);
    for (int i = 0; i < 30; ++i) {
        play.handle_input({}, false);
        play.handle_sticks(0.0f, 0.0f, 0.0f, 0.0f, 0.016f);
        step(0.016);
    }
    play.handle_sticks(0.0f, 1.0f, 0.0f, 0.0f, 0.016f);
    GIANT_CHECK(!play.input().sprint);
    play.handle_sticks(0.0f, 0.0f, 0.0f, 0.0f, 0.016f);
    // A menu opening (the keys let go) ends it; the setting turned off mid-run means held again at once.
    play.handle_input({key(Key::w, true)}, false);
    tap(Key::left_shift);
    GIANT_CHECK(play.input().sprint);
    play.release_keys();
    play.handle_input({key(Key::w, true)}, false);
    GIANT_CHECK(!play.input().sprint);
    tap(Key::left_shift);
    GIANT_CHECK(play.input().sprint);
    play.run_toggles = false;
    play.handle_input({}, false);
    GIANT_CHECK(!play.input().sprint);
}

GIANT_TEST("gamepad photo mode: the sticks fly and turn it, the triggers rise and sink, within its reach") {
    PhotoMode photo;
    EditorCamera camera;
    camera.position = {0.0, 2.0, 0.0};
    camera.yaw_degrees = 0.0f;
    camera.pitch_degrees = 0.0f;
    photo.fly_by_sticks(1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 0.1f); // (off: nothing)
    photo.begin(camera, 10.0f);
    const double speed = static_cast<double>(photo.speed());
    photo.fly_by_sticks(0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 0.1f);
    GIANT_CHECK(near(photo.shot().position.z, -0.1 * speed) && near(photo.shot().position.x, 0.0));
    photo.fly_by_sticks(0.5f, 0.0f, 0.0f, 0.0f, 1.0f, 0.1f);
    GIANT_CHECK(near(photo.shot().position.x, 0.05 * speed) && near(photo.shot().position.y, 2.0 + 0.1 * speed));
    photo.fly_by_sticks(0.0f, 0.0f, 1.0f, -1.0f, 0.0f, 0.1f);
    GIANT_CHECK(near(photo.shot().yaw, -0.1 * PhotoMode::k_stick_degrees_per_second, 1e-3) &&
                near(photo.shot().pitch, -0.1 * PhotoMode::k_stick_degrees_per_second, 1e-3));
    for (int i = 0; i < 1000; ++i) photo.fly_by_sticks(1.0f, 1.0f, 0.3f, 0.0f, 1.0f, 0.25f);
    const DVec3 off = photo.shot().position - photo.anchor();
    GIANT_CHECK(std::sqrt(off.x * off.x + off.y * off.y + off.z * off.z) <= 10.0 + 1e-6);
    const float nan = std::nanf("");
    const PhotoShot was = photo.shot();
    photo.fly_by_sticks(nan, nan, nan, nan, nan, nan, nan);
    GIANT_CHECK(photo.shot() == was);
}

GIANT_TEST("gamepad photo mode: its buttons tilt, zoom, focus, hide the UI and take the picture") {
    PhotoMode photo;
    EditorCamera camera;
    camera.vertical_fov_degrees = 60.0f;
    photo.begin(camera);
    GIANT_CHECK(photo.handle_input({key(Key::pad_y, true)}).take && photo.take_waiting());
    (void)photo.handle_input({key(Key::pad_x, true), key(Key::pad_right_shoulder, true), key(Key::pad_up, true)});
    photo.update(0.25f);
    GIANT_CHECK(photo.shot().hide_ui && photo.shot().tilt > 10.0f && near(photo.shot().fov, 60.0 / std::pow(2.0, 0.25), 1e-2));
    (void)photo.handle_input({key(Key::pad_right_shoulder, false), key(Key::pad_up, false), key(Key::pad_down, true), key(Key::pad_back, true)});
    photo.update(0.25f);
    GIANT_CHECK(photo.shot().tilt == 0.0f && near(photo.shot().fov, 60.0, 1e-2));
    (void)photo.handle_input({key(Key::pad_down, false), key(Key::pad_right_stick, true), key(Key::pad_right, true)});
    photo.update(0.5f); // (clamped to a quarter second a frame)
    GIANT_CHECK(near(photo.shot().focus, PhotoMode::k_first_focus * std::pow(2.0, 0.25), 1e-3));
    // A and B (jump and down as the game makes them) rise and sink; the left stick pressed flies fast.
    const double y0 = photo.shot().position.y;
    (void)photo.handle_input({key(Key::pad_right, false), key(Key::pad_a, true)});
    photo.update(0.1f);
    GIANT_CHECK(photo.shot().position.y > y0);
}

GIANT_TEST("gamepad commands: get_gamepad says what is held; rumble is felt only with a pad and the player's leave") {
    ai::CommandRegistry commands;
    EditorState state;
    register_gamepad_commands(commands, state);
    const auto run = [&](const char* name, const Json& args = Json::object()) { return commands.execute(name, args, {}); };
    GIANT_CHECK(!run("get_gamepad").ok && !run("rumble_gamepad").ok); // (no pad support here)
    FakePad pad;
    state.gamepad = &pad;
    ai::CommandResult r = run("get_gamepad");
    GIANT_CHECK(r.ok && r.value["connected"] == false && r.value["buttons"] == Json::array() && r.value["vibration"] == true);
    r = run("rumble_gamepad");
    GIANT_CHECK(r.ok && r.value["felt"] == false && pad.rumbles == 1); // (none connected: asked, not felt)
    pad.now.connected = true;
    pad.now.name = "Test pad";
    pad.now.left_x = 0.5f;
    pad.now.right_trigger = 1.0f;
    pad.now.buttons = platform::pad_button_bit(Key::pad_a) | platform::pad_button_bit(Key::pad_right_trigger);
    r = run("get_gamepad");
    GIANT_CHECK(r.ok && r.value["connected"] == true && r.value["name"] == "Test pad" && r.value["left"][0] == 0.5 &&
                r.value["triggers"][1] == 1.0 && r.value["buttons"] == Json::array({"pad_a", "pad_rt"}));
    r = run("rumble_gamepad", {{"low", 1.0}, {"high", 0.25}, {"seconds", 2}});
    GIANT_CHECK(r.ok && r.value["felt"] == true && pad.low == 1.0f && pad.high == 0.25f && pad.seconds == 2.0f);
    r = run("rumble_gamepad");
    GIANT_CHECK(r.ok && pad.low == 0.5f && pad.seconds == 0.25f);
    GIANT_CHECK(!run("rumble_gamepad", {{"low", 2}}).ok && !run("rumble_gamepad", {{"seconds", 60}}).ok && !run("rumble_gamepad", {{"x", 1}}).ok);
    GIANT_CHECK(rumble_gamepad(state, 0.3f, 0.3f, 0.1f) && pad.low == 0.3f);
}

GIANT_TEST("gamepad stress: a frame of stick walking and looking stays tiny") {
    Fixture f;
    const auto start = std::chrono::steady_clock::now();
    const int frames = 200000;
    for (int i = 0; i < frames; ++i) {
        const float a = static_cast<float>(i % 200) / 100.0f - 1.0f;
        f.play.handle_sticks(a, -a, a * 0.5f, a * 0.25f, 1.0f / 240.0f);
    }
    const double us = std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - start).count() / frames;
    std::printf("gamepad sticks: %.3f us a frame\n", us);
    GIANT_CHECK(std::isfinite(f.play.yaw()) && us < 50.0);
}
