// Photo mode: begun and ended by command (refused out of play), the view
// flown by keys and mouse within its reach, zoomed, tilted, focused, handed
// back as it was; bad numbers held; a frame's work small.
#include "../src/cutscene_state.h"
#include "../src/editor_commands.h"
#include "../src/large_photo.h"
#include "../src/photo_mode.h"
#include "../src/viewport_camera.h"

#include "giant_test.h"

#include <chrono>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <limits>
#include <vector>

using namespace giant;
using namespace giant::editor;
using ai::Json;
using platform::InputEvent;
using platform::Key;

namespace {

bool near(double a, double b, double within = 1e-3) { return std::abs(a - b) <= within; }

InputEvent key(Key k, bool down, bool repeat = false) {
    InputEvent e;
    e.type = InputEvent::Type::key;
    e.key = k;
    e.down = down;
    e.repeat = repeat;
    return e;
}
InputEvent mouse(float dx, float dy) {
    InputEvent e;
    e.type = InputEvent::Type::mouse_move;
    e.dx = dx;
    e.dy = dy;
    return e;
}
InputEvent wheel(float y) {
    InputEvent e;
    e.type = InputEvent::Type::mouse_wheel;
    e.y = y;
    return e;
}

EditorCamera eyes() {
    EditorCamera c;
    c.position = {10.0, 1.7, -4.0};
    c.yaw_degrees = 0.0f; // down -Z
    c.pitch_degrees = 0.0f;
    c.vertical_fov_degrees = 70.0f;
    return c;
}

} // namespace

GIANT_TEST("photo mode: begins at the view, flies within its reach, hands the view back as it was") {
    PhotoMode photo;
    EditorCamera camera = eyes();
    GIANT_CHECK(!photo.on());
    photo.update(1.0f); // (off: nothing)
    GIANT_CHECK(photo.view(camera).position == eyes().position && photo.tilted(Quat{}) == Quat{});
    photo.begin(camera, 10.0f);
    GIANT_CHECK(photo.on() && photo.shot().position == camera.position && photo.shot().fov == 70.0f && photo.reach() == 10.0f);
    // Forward for half a second at its speed (by its reach).
    const double speed = static_cast<double>(photo.speed());
    GIANT_CHECK(near(speed, 0.55 * std::sqrt(10.0), 1e-5));
    (void)photo.handle_input({key(Key::w, true)});
    photo.update(0.25f);
    photo.update(0.25f);
    GIANT_CHECK(near(photo.shot().position.z, -4.0 - 0.5 * speed) && near(photo.shot().position.x, 10.0));
    // Shift: faster. Up and right too.
    (void)photo.handle_input({key(Key::w, false), key(Key::left_shift, true), key(Key::e, true)});
    photo.update(0.2f);
    GIANT_CHECK(near(photo.shot().position.y, 1.7 + speed * 4.0 * 0.2));
    (void)photo.handle_input({key(Key::left_shift, false), key(Key::e, false), key(Key::d, true)});
    photo.update(0.1f);
    GIANT_CHECK(photo.shot().position.x > 10.05);
    // Held far longer than the reach allows: stopped at its edge.
    for (int i = 0; i < 2000; ++i) photo.update(0.1f);
    const DVec3 off = photo.shot().position - photo.anchor();
    GIANT_CHECK(near(std::sqrt(off.x * off.x + off.y * off.y + off.z * off.z), 10.0, 1e-6));
    // The window losing focus lets the keys go.
    InputEvent lost;
    lost.type = InputEvent::Type::focus;
    lost.down = false;
    (void)photo.handle_input({lost});
    const DVec3 at = photo.shot().position;
    photo.update(0.1f);
    GIANT_CHECK(photo.shot().position == at);
    // The picture's view: the game's camera is its own but while a frame is drawn (PhotoView).
    GIANT_CHECK(photo.view(camera).position == at && camera.position == eyes().position);
    {
        const PhotoView drawn(photo, camera);
        GIANT_CHECK(camera.position == at && camera.vertical_fov_degrees == photo.shot().fov);
    }
    GIANT_CHECK(camera.position == eyes().position && camera.vertical_fov_degrees == 70.0f && camera.yaw_degrees == 0.0f);
    photo.end();
    GIANT_CHECK(!photo.on());
    {
        const PhotoView drawn(photo, camera); // (off: nothing)
        GIANT_CHECK(camera.position == eyes().position);
    }
    photo.end(); // (again: nothing)
}

GIANT_TEST("photo mode: the mouse turns it (finer zoomed in), the wheel zooms, keys tilt, focus and hide; Enter takes, Esc leaves") {
    PhotoMode photo;
    EditorCamera camera = eyes();
    photo.begin(camera);
    (void)photo.handle_input({mouse(100.0f, -50.0f)});
    photo.update(0.016f);
    const float turn = PhotoMode::k_degrees_per_point * 70.0f / 60.0f;
    GIANT_CHECK(near(photo.shot().yaw, -100.0 * turn) && near(photo.shot().pitch, 50.0 * turn));
    (void)photo.handle_input({mouse(0.0f, -100000.0f)});
    photo.update(0.016f);
    GIANT_CHECK(photo.shot().pitch == 89.0f);
    // Zoom in ten notches, then far past its ends.
    (void)photo.handle_input({wheel(10.0f)});
    photo.update(0.016f);
    GIANT_CHECK(near(photo.shot().fov, 70.0 * std::pow(0.9, 10.0), 1e-2));
    (void)photo.handle_input({wheel(1000.0f)});
    photo.update(0.016f);
    GIANT_CHECK(photo.shot().fov == PhotoMode::k_min_fov);
    (void)photo.handle_input({wheel(-1000.0f)});
    photo.update(0.016f);
    (void)photo.handle_input({wheel(-1000.0f)});
    photo.update(0.016f);
    GIANT_CHECK(photo.shot().fov == PhotoMode::k_max_fov);
    // Tilt: V clockwise, held within its most; X level.
    (void)photo.handle_input({key(Key::v, true)});
    photo.update(0.2f);
    GIANT_CHECK(near(photo.shot().tilt, 9.0));
    for (int i = 0; i < 100; ++i) photo.update(0.25f);
    GIANT_CHECK(photo.shot().tilt == PhotoMode::k_max_tilt);
    const Quat level = to_view(camera).orientation;
    {
        // The picture turned clockwise: the camera's right-hand side dips (its right vector points down).
        const Vec3 right = rotate(photo.tilted(level), {1.0f, 0.0f, 0.0f});
        const Vec3 forward = rotate(photo.tilted(level), {0.0f, 0.0f, -1.0f});
        const Vec3 was = rotate(level, {0.0f, 0.0f, -1.0f});
        GIANT_CHECK(right.y > 0.99f && near(forward.x, was.x, 1e-4) && near(forward.y, was.y, 1e-4) && near(forward.z, was.z, 1e-4));
    }
    (void)photo.handle_input({key(Key::v, false), key(Key::x, true), key(Key::x, false)});
    GIANT_CHECK(photo.shot().tilt == 0.0f && photo.tilted(level) == level);
    // Depth of field: F on at its first focus; ] pulls it farther by ratio; = blurs more; F off.
    (void)photo.handle_input({key(Key::left_bracket, true)});
    photo.update(0.25f);
    GIANT_CHECK(photo.shot().focus == 0.0f); // (off: the keys do nothing)
    (void)photo.handle_input({key(Key::left_bracket, false), key(Key::f, true), key(Key::f, false), key(Key::right_bracket, true), key(Key::equals, true)});
    GIANT_CHECK(photo.shot().focus == PhotoMode::k_first_focus);
    for (int i = 0; i < 4; ++i) photo.update(0.25f);
    GIANT_CHECK(near(photo.shot().focus, 10.0, 1e-3) && near(photo.shot().focus_blur, 1.0));
    for (int i = 0; i < 400; ++i) photo.update(0.25f);
    GIANT_CHECK(photo.shot().focus == PhotoMode::k_max_focus);
    (void)photo.handle_input({key(Key::right_bracket, false), key(Key::equals, false), key(Key::left_bracket, true)});
    photo.update(0.25f);
    const float pulled = photo.shot().focus;
    (void)photo.handle_input({key(Key::left_bracket, false), key(Key::f, true), key(Key::f, false)});
    GIANT_CHECK(photo.shot().focus == 0.0f);
    (void)photo.handle_input({key(Key::f, true), key(Key::f, false)}); // (on again where it was)
    GIANT_CHECK(photo.shot().focus == pulled && pulled < PhotoMode::k_max_focus);
    (void)photo.handle_input({key(Key::f, true)});
    // H hides the game's UI and shows it again; a held key's repeats do not flip it back.
    (void)photo.handle_input({key(Key::h, true), key(Key::h, true, true), key(Key::h, true, true)});
    GIANT_CHECK(photo.shot().hide_ui);
    // Enter asks for a picture (once, repeats not); Esc to leave.
    PhotoMode::Asked asked = photo.handle_input({key(Key::enter, true), key(Key::enter, true, true)});
    GIANT_CHECK(asked.take && !asked.leave && photo.take_waiting() && photo.pictures() == 0);
    photo.taken();
    GIANT_CHECK(!photo.take_waiting() && photo.pictures() == 1);
    asked = photo.handle_input({key(Key::escape, true)});
    GIANT_CHECK(asked.leave && !asked.take);
    photo.ask_take();
    photo.end();
    GIANT_CHECK(!photo.take_waiting()); // (none taken after it ends)
    // The player's own keys fly it: forward moved to the up arrow, W then nothing; a move's key is
    // not photo mode's (F put on jump goes up, and does not turn depth of field on).
    PlayerKeys keys = PlayerKeys::defaults();
    GIANT_CHECK(keys.set_action(PlayerAction::forward, 0, Key::up, {}).empty() && keys.set_action(PlayerAction::forward, 1, Key::unknown, {}).empty());
    GIANT_CHECK(keys.set_action(PlayerAction::jump, 0, Key::f, {}).empty());
    photo.begin(camera);
    (void)photo.handle_input({key(Key::w, true)}, keys);
    photo.update(0.25f);
    GIANT_CHECK(photo.shot().position == camera.position);
    (void)photo.handle_input({key(Key::w, false), key(Key::up, true), key(Key::f, true)}, keys);
    photo.update(0.25f);
    GIANT_CHECK(photo.shot().position.z < camera.position.z && photo.shot().position.y > camera.position.y && photo.shot().focus == 0.0f);
    // The key the world binds to photo mode leaves it (moved by the player: the key it is on now).
    std::vector<world::KeyBind> binds(2);
    binds[0].key = "p";
    binds[0].command = "set_photo_mode";
    binds[0].args = R"({"toggle": true})";
    binds[1].key = "g";
    binds[1].command = "grow";
    GIANT_CHECK(!photo.handle_input({key(Key::g, true)}, keys, binds).leave && photo.handle_input({key(Key::p, true)}, keys, binds).leave);
    GIANT_CHECK(!photo.handle_input({key(Key::p, true, true)}, keys, binds).leave && !photo.handle_input({key(Key::p, false)}, keys, binds).leave);
    GIANT_CHECK(keys.set_bind("p", Key::o, binds).empty());
    GIANT_CHECK(!photo.handle_input({key(Key::p, true)}, keys, binds).leave && photo.handle_input({key(Key::o, true)}, keys, binds).leave);
    // On a pad's B (the player freed it and put it there): it leaves, and is not the size.
    std::vector<world::KeyBind> on_pad(1);
    on_pad[0].key = "pad_b";
    on_pad[0].command = "set_photo_mode";
    PlayerKeys freed = PlayerKeys::defaults();
    for (auto& of : freed.actions) {
        for (Key& k : of) {
            if (k == Key::pad_b) k = Key::unknown;
        }
    }
    const PhotoMode::Asked by_pad = photo.handle_input({key(Key::pad_b, true)}, freed, on_pad);
    GIANT_CHECK(by_pad.leave && !by_pad.sized);
    // The mouse at the player's own speed.
    photo.end();
    photo.begin(camera);
    (void)photo.handle_input({mouse(10.0f, 0.0f)});
    photo.update(0.016f, 2.0f);
    GIANT_CHECK(near(photo.shot().yaw, -10.0 * 2.0 * PhotoMode::k_degrees_per_point * 70.0 / 60.0));
}

GIANT_TEST("photo mode: numbers that are none are held as they were; a shot set is put within its ranges and reach") {
    PhotoMode photo;
    EditorCamera camera = eyes();
    photo.begin(camera, 5.0f);
    const PhotoShot was = photo.shot();
    PhotoShot bad = was;
    const float nan = std::nanf("");
    bad.position = {std::numeric_limits<double>::infinity(), 0.0, 0.0};
    bad.yaw = bad.pitch = bad.tilt = bad.fov = bad.focus = bad.focus_blur = nan;
    photo.set_shot(bad);
    GIANT_CHECK(photo.shot() == was);
    PhotoShot far = was;
    far.position = {1e6, 1.7, -4.0};
    far.yaw = 725.0f;
    far.pitch = 200.0f;
    far.tilt = -500.0f;
    far.fov = 1.0f;
    far.focus = 1e9f;
    far.focus_blur = 7.0f;
    photo.set_shot(far);
    const PhotoShot& s = photo.shot();
    GIANT_CHECK(near(s.position.x, 15.0, 1e-6) && near(s.yaw, 5.0) && s.pitch == 89.0f && s.tilt == -90.0f &&
                s.fov == PhotoMode::k_min_fov && s.focus == PhotoMode::k_max_focus && s.focus_blur == 1.0f);
    // The reach drawn in pulls the view in with it; a bad one is not taken.
    photo.set_reach(2.0f);
    GIANT_CHECK(near(photo.shot().position.x, 12.0, 1e-6));
    photo.set_reach(nan);
    photo.set_reach(-3.0f);
    GIANT_CHECK(photo.reach() == 0.5f && near(photo.shot().position.x, 10.5, 1e-6));
    // Bad input and bad frame times.
    (void)photo.handle_input({mouse(nan, std::numeric_limits<float>::infinity()), wheel(nan)});
    photo.update(nan);
    photo.update(-1.0f);
    photo.update(1e9f);
    const PhotoShot& after = photo.shot();
    GIANT_CHECK(std::isfinite(after.yaw) && std::isfinite(after.pitch) && std::isfinite(after.fov) && std::isfinite(after.position.x));
}

GIANT_TEST("photo commands: refused out of play and when off; toggled; get reports it") {
    ai::CommandRegistry commands;
    EditorState state;
    PhotoMode photo;
    state.photo = &photo;
    register_photo_commands(commands, state);
    const auto run = [&](const char* name, const Json& args = Json::object()) { return commands.execute(name, args, {}); };
    ai::CommandResult r = run("get_photo_mode");
    GIANT_CHECK(r.ok && r.value["on"] == false && r.value["pictures"] == 0 && !r.value.contains("position"));
    r = run("set_photo_mode", {{"on", true}});
    GIANT_CHECK(!r.ok && r.error.find("not playing") != std::string::npos && !photo.on());
    GIANT_CHECK(!run("set_photo_mode", {{"toggle", true}}).ok);
    GIANT_CHECK(!run("set_photo_mode", {{"on", true}, {"toggle", true}}).ok);
    GIANT_CHECK(!run("set_photo_mode", {{"fov", 30}}).ok); // (off: nothing to set)
    GIANT_CHECK(run("set_photo_mode", {{"on", false}}).ok); // (off already: fine)
    GIANT_CHECK(!run("set_photo_mode", {{"fov", 300}}).ok && !run("set_photo_mode", {{"nope", 1}}).ok);
    // On (begun here as main's frame would have it): the fields set it, within its ranges.
    state.camera = eyes();
    photo.begin(state.camera);
    r = run("set_photo_mode", {{"position", {11, 2, -4}}, {"yaw", 90}, {"tilt", 15}, {"fov", 35}, {"focus", 3}, {"focus_blur", 0.8}, {"hide_ui", true}, {"reach", 100}});
    GIANT_CHECK(r.ok && r.value["on"] == true && r.value["position"][0] == 11.0 && r.value["tilt"] == 15.0 && r.value["fov"] == 35.0 &&
                r.value["focus"] == 3.0 && r.value["hide_ui"] == true && r.value["reach"] == 100.0 && r.value["from"][0] == 10.0);
    // (The game's camera is not moved: the picture's view alone.)
    GIANT_CHECK(state.camera.position == eyes().position && photo.view(state.camera).position == DVec3(11, 2, -4) &&
                photo.view(state.camera).yaw_degrees == 90.0f && photo.view(state.camera).vertical_fov_degrees == 35.0f);
    r = run("set_photo_mode", {{"focus", nullptr}});
    GIANT_CHECK(r.ok && r.value["focus"].is_null() && photo.shot().tilt == 15.0f);
    r = run("set_photo_mode", {{"position", {5000, 2, -4}}});
    GIANT_CHECK(r.ok && near(r.value["position"][0].get<double>(), 110.0, 1e-3)); // (held within reach)
    r = run("set_photo_mode", {{"toggle", true}});
    GIANT_CHECK(r.ok && r.value["on"] == false && r.value["writing"] == 0 && r.value["folder"] == "photos" &&
                state.camera.position == eyes().position && state.camera.vertical_fov_degrees == 70.0f);
    // No window here: a picture cannot be taken, and says so.
    GIANT_CHECK(!run("take_photo").ok && !run("take_photo", {{"name", "../x"}}).ok);
}

GIANT_TEST("photo stress: a frame of photo mode with every key held and a storm of mouse moves stays tiny") {
    PhotoMode photo;
    EditorCamera camera = eyes();
    photo.begin(camera, 1000.0f);
    std::vector<InputEvent> events;
    for (const Key k : {Key::w, Key::d, Key::e, Key::v, Key::right_bracket, Key::equals, Key::left_shift}) events.push_back(key(k, true));
    events.push_back(key(Key::f, true));
    for (int i = 0; i < 1000; ++i) events.push_back(mouse(static_cast<float>(i % 7) - 3.0f, static_cast<float>(i % 5) - 2.0f));
    const auto start = std::chrono::steady_clock::now();
    const int frames = 20000;
    for (int i = 0; i < frames; ++i) {
        (void)photo.handle_input(events);
        photo.update(1.0f / 240.0f);
        const PhotoView drawn(photo, camera);
        if (i == 0) events.erase(events.begin(), events.begin() + 8); // (the keys stay held; F pressed once)
    }
    const double us = std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - start).count() / frames;
    std::printf("photo mode frame: %.2f us with 1000 mouse moves\n", us);
    const DVec3 off = photo.shot().position - photo.anchor();
    GIANT_CHECK(std::sqrt(off.x * off.x + off.y * off.y + off.z * off.z) <= 1000.0 + 1e-6 && std::isfinite(photo.shot().yaw));
    GIANT_CHECK(us < 500.0);
}

GIANT_TEST("photo writer: pictures are encoded and written on its thread, all there once waited for; a bad path only logged") {
    const std::filesystem::path folder = std::filesystem::temp_directory_path() / "giant_photo_writer_test";
    std::error_code error;
    std::filesystem::remove_all(folder, error);
    std::filesystem::create_directories(folder, error);
    {
        PhotoWriter writer;
        const u32 w = 640, h = 360;
        for (int i = 0; i < 8; ++i) {
            std::vector<u8> pixels(static_cast<usize>(w) * h * 4, static_cast<u8>(40 * i));
            writer.write(folder / ("p" + std::to_string(i) + ".png"), w, h, std::move(pixels));
        }
        writer.write(folder / "no_such_folder" / "p.png", 4, 4, std::vector<u8>(64, 0));
        writer.wait();
        GIANT_CHECK(writer.waiting() == 0);
        for (int i = 0; i < 8; ++i) {
            const std::filesystem::path p = folder / ("p" + std::to_string(i) + ".png");
            GIANT_CHECK(std::filesystem::exists(p) && std::filesystem::file_size(p) > 8);
        }
        GIANT_CHECK(!std::filesystem::exists(folder / "no_such_folder" / "p.png"));
        // A 4K picture: what the main thread no longer waits for.
        std::vector<u8> big(static_cast<usize>(3840) * 2160 * 4);
        for (usize i = 0; i < big.size(); ++i) big[i] = static_cast<u8>((i * 2654435761u) >> 13);
        const auto start = std::chrono::steady_clock::now();
        writer.write(folder / "big.png", 3840, 2160, std::move(big));
        const double handed_ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
        writer.wait();
        const double all_ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
        std::printf("photo writer: a 4K picture handed over in %.3f ms, on disk after %.0f ms\n", handed_ms, all_ms);
        GIANT_CHECK(std::filesystem::exists(folder / "big.png") && handed_ms < 50.0);
    }
    std::filesystem::remove_all(folder, error);
}

GIANT_TEST("large photo: the size chosen by P, kept from one time to the next; the scale that fits the card") {
    PhotoMode photo;
    EditorCamera camera = eyes();
    photo.begin(camera);
    GIANT_CHECK(photo.shot().size == 1);
    for (const u32 next : {2u, 4u, 8u, 1u, 2u}) {
        const PhotoMode::Asked asked = photo.handle_input({key(Key::p, true), key(Key::p, true, true), key(Key::p, false)});
        GIANT_CHECK(asked.sized && !asked.take && photo.shot().size == next);
    }
    // A pad's B goes through them too, though a move (down) is on it by default; not again while held.
    for (const u32 next : {4u, 8u, 1u, 2u}) {
        const PhotoMode::Asked asked =
            photo.handle_input({key(Key::pad_b, true), key(Key::pad_b, true, true), key(Key::pad_b, false)});
        GIANT_CHECK(asked.sized && !asked.take && photo.shot().size == next);
    }
    photo.end();
    photo.begin(camera);
    GIANT_CHECK(photo.shot().size == 2);
    PhotoShot odd = photo.shot();
    odd.size = 0;
    photo.set_shot(odd);
    GIANT_CHECK(photo.shot().size == 1);
    odd.size = 99;
    photo.set_shot(odd);
    GIANT_CHECK(photo.shot().size == PhotoMode::k_most_size);
    // Not known how much there is: all but a texture's most side.
    GIANT_CHECK(photo_scale_that_fits(8, 1920, 1080, 0, {}) == 8 && photo_scale_that_fits(8, 2560, 1440, 0, {}) == 6);
    GIANT_CHECK(photo_scale_that_fits(8, 3840, 2160, 0, {}) == 4 && photo_scale_that_fits(8, 20000, 100, 0, {}) == 1);
    GIANT_CHECK(photo_scale_that_fits(0, 1920, 1080, 0, {}) == 1 && photo_scale_that_fits(4, 0, 0, 0, {}) == 4);
    // An RTX 3060 (12 GB) with 4 in use, the frame 400 MB of them: 4 times (8K) fits, 8 does not. Full: none.
    const u64 gb = u64{1} << 30, frame = u64{400} << 20;
    GIANT_CHECK(photo_scale_that_fits(4, 1920, 1080, frame, {4 * gb, 12 * gb}) == 4);
    const u32 most = photo_scale_that_fits(8, 1920, 1080, frame, {4 * gb, 12 * gb});
    GIANT_CHECK(most >= 4 && most < 8);
    GIANT_CHECK(photo_scale_that_fits(8, 1920, 1080, frame, {13 * gb, 12 * gb}) == 1);
    // More room never fits less; what fits is within the room.
    for (u64 used = 0; used < 12; ++used) {
        const u32 fits = photo_scale_that_fits(8, 1920, 1080, frame, {used * gb, 12 * gb});
        GIANT_CHECK(fits >= photo_scale_that_fits(8, 1920, 1080, frame, {(used + 1) * gb, 12 * gb}));
        GIANT_CHECK(fits == 1 || frame * fits * fits <= (12 - used) * gb + frame);
    }
}

GIANT_TEST("large photo: settled once nothing came in for some frames; what never comes is not waited for") {
    ViewSettle s;
    // All in from the start: a few looks all the same (the first look's count is the view before's).
    u32 frames = 0;
    while (!s.settled(0)) ++frames;
    GIANT_CHECK(frames == ViewSettle::k_quiet && !s.gave_up());
    // Coming in slowly, with quiet frames between: only a run of them counts.
    s.begin();
    for (u32 left = 100; left > 0; --left) GIANT_CHECK(!s.settled(left) && !s.settled(left % 3 == 0 ? 0 : left));
    for (u32 i = 1; i < ViewSettle::k_quiet; ++i) GIANT_CHECK(!s.settled(0));
    GIANT_CHECK(s.settled(0) && !s.gave_up());
    // Stuck: given up after a while. Coming and going for ever: too.
    s.begin();
    for (frames = 1; !s.settled(7); ++frames) {}
    GIANT_CHECK(s.gave_up() && frames <= ViewSettle::k_stall + 3);
    s.begin();
    u64 left = 1000000;
    for (frames = 1; !s.settled(--left); ++frames) {}
    GIANT_CHECK(s.gave_up() && frames == ViewSettle::k_most);
}

GIANT_TEST("large photo: of one moment, no longer it once another scene opens or a cutscene begins, ends or is another") {
    EditorState state;
    CutsceneState cutscenes;
    state.cutscenes = &cutscenes;
    for (const char* name : {"a", "b"}) {
        world::Cutscene film;
        film.name = name;
        film.seconds = 5.0;
        state.scene.cutscenes.push_back(film);
    }
    LargePhotoJob still, filmed;
    note_photo_subject(state, still);
    GIANT_CHECK(photo_subject_gone(state, still) == nullptr);
    GIANT_CHECK(cutscenes.play(state.scene, "a", 0.0, 0.0f).empty());
    GIANT_CHECK(photo_subject_gone(state, still) != nullptr);
    note_photo_subject(state, filmed);
    GIANT_CHECK(photo_subject_gone(state, filmed) == nullptr);
    GIANT_CHECK(cutscenes.play(state.scene, "b", 0.0, 0.0f).empty());
    GIANT_CHECK(photo_subject_gone(state, filmed) != nullptr);
    cutscenes.cancel();
    GIANT_CHECK(photo_subject_gone(state, filmed) != nullptr && photo_subject_gone(state, still) == nullptr);
    ++state.scene_generation;
    GIANT_CHECK(photo_subject_gone(state, still) != nullptr);
}

GIANT_TEST("large photo stress: taken, cancelled at every stage, refused twice at once; no file left empty, no memory kept (null device)") {
    rhi::DeviceDesc desc;
    desc.backend = rhi::Backend::null;
    auto device = rhi::create_device(desc);
    GIANT_CHECK(device != nullptr);
    if (device == nullptr) return;
    const std::filesystem::path folder = std::filesystem::temp_directory_path() / "giant_large_photo_test";
    std::error_code error;
    std::filesystem::remove_all(folder, error);
    std::filesystem::create_directories(folder, error);
    const auto held = [&] {
        u64 bytes = 0;
        for (const rhi::LiveResourceGroup& g : device->live_resources()) bytes += g.bytes;
        return bytes;
    };
    const auto frame = [&](LargePhoto& large, u64 busy) {
        large.settle(busy);
        rhi::CommandList* cmd = device->begin_frame(nullptr);
        GIANT_CHECK(cmd != nullptr);
        if (cmd != nullptr && large.taking()) {
            rhi::RenderPassDesc clear;
            clear.colors[0] = {large.target(), rhi::LoadOp::clear, {1.0f, 1.0f, 1.0f, 1.0f}};
            cmd->begin_render_pass(clear);
            cmd->end_render_pass();
        }
        if (cmd != nullptr) large.drawn(*cmd);
        device->end_frame();
    };
    const auto job = [&](const std::string& name) {
        LargePhotoJob j;
        j.path = folder / (name + ".png");
        j.width = 1280;
        j.height = 720;
        j.scale = 4;
        std::ofstream(j.path, std::ios::binary).flush();
        return j;
    };
    PhotoWriter writer;
    const u64 before = held();
    {
        LargePhoto large(*device);
        GIANT_CHECK(!large.poll(writer) && !large.taking());
        large.cancel("nothing"); // (none under way)
        GIANT_CHECK(large.last_error().empty());
        GIANT_CHECK(large.start(job("a")).empty() && large.taking() && held() > before);
        GIANT_CHECK(!large.start(job("b")).empty()); // (one at a time)
        int frames = 0;
        for (; large.running() && frames < 100; ++frames) {
            frame(large, frames < 10 ? 5 : 0);
            (void)large.poll(writer);
        }
        writer.wait();
        GIANT_CHECK(frames > 10 && frames < 30 && large.last_error().empty() && std::filesystem::file_size(folder / "a.png") > 100);
        // Cancelled after any number of frames, waiting for the GPU's copy too.
        for (int after = 0; after < 12; ++after) {
            const std::string name = "c" + std::to_string(after);
            GIANT_CHECK(large.start(job(name)).empty());
            for (int i = 0; i < after; ++i) frame(large, 0);
            large.cancel("changed their mind");
            GIANT_CHECK(!large.running() && large.last_error() == "changed their mind" && !std::filesystem::exists(folder / (name + ".png")));
        }
        // Slow frames with something coming for ever: taken once the seconds are over, not after hundreds of frames.
        GIANT_CHECK(large.start(job("slow")).empty());
        for (frames = 0; large.running() && frames < 100; ++frames) {
            large.settle(static_cast<u64>(100000 - frames), 1.0);
            rhi::CommandList* cmd = device->begin_frame(nullptr);
            large.drawn(*cmd);
            device->end_frame();
            if (large.taking()) GIANT_CHECK(!large.gave_up());
            (void)large.poll(writer);
        }
        writer.wait();
        GIANT_CHECK(!large.running() && large.gave_up() && frames >= 15 && frames < 25 && std::filesystem::file_size(folder / "slow.png") > 100);
        // A PC that slept in the middle of it: that is no time drawn.
        GIANT_CHECK(large.start(job("slept")).empty());
        large.settle(500, 3600.0);
        large.settle(400, 3600.0);
        GIANT_CHECK(large.taking() && !large.gave_up());
        large.cancel("enough");
        // The program ended: one drawn is written, one not leaves nothing; none under way is nothing to do.
        GIANT_CHECK(large.start(job("last")).empty());
        while (large.taking()) frame(large, 0);
        GIANT_CHECK(large.running());
        device->wait_idle();
        large.finish(writer);
        writer.wait();
        GIANT_CHECK(!large.running() && std::filesystem::file_size(folder / "last.png") > 100);
        GIANT_CHECK(large.start(job("undone")).empty());
        frame(large, 3);
        large.finish(writer);
        large.finish(writer);
        GIANT_CHECK(!large.running() && !std::filesystem::exists(folder / "undone.png"));
        // No such size: nothing begun.
        LargePhotoJob none = job("n");
        none.width = 0;
        GIANT_CHECK(!large.start(none).empty() && !large.running());
        none.width = k_photo_most_side + 1;
        GIANT_CHECK(!large.start(none).empty() && !large.running());
        // Ended with one under way: its memory is given back.
        GIANT_CHECK(large.start(job("z")).empty());
        frame(large, 3);
    }
    GIANT_CHECK(!std::filesystem::exists(folder / "z.png")); // (nor its empty file left)
    // The view held while it is recorded, and back whatever moved it.
    {
        EditorCamera live = eyes(), asked = eyes();
        asked.position.x += 500.0;
        const DVec3 was = live.position;
        {
            const CameraHeld held_there(live, &asked);
            GIANT_CHECK(live.position.x == asked.position.x);
            const CameraHeld nothing(live, nullptr);
        }
        GIANT_CHECK(live.position.x == was.x);
    }
    for (int i = 0; i < 4; ++i) {
        (void)device->begin_frame(nullptr);
        device->end_frame();
    }
    device->wait_idle();
    GIANT_CHECK(held() == before);
    // The game's UI as large in the picture: places and clips by the scale, all else as it was.
    const rhi::UiVertex vertices[] = {{1, 2, 0.5f, 0.25f, 7}, {3, 4, 0, 1, 8}, {5, 6, 1, 0, 9}};
    const u32 indices[] = {0, 1, 2};
    rhi::UiDrawCommand command;
    command.index_count = 3;
    command.clip_max_x = 10.0f;
    command.clip_max_y = 20.0f;
    std::vector<rhi::UiVertex> v;
    std::vector<rhi::UiDrawCommand> c;
    const rhi::UiDrawList list{vertices, indices, {&command, 1}};
    const rhi::UiDrawList large = scaled_ui(list, 4.0f, v, c);
    GIANT_CHECK(large.vertices.size() == 3 && large.vertices[1].x == 12.0f && large.vertices[1].y == 16.0f && large.vertices[0].u == 0.5f &&
                large.vertices[2].color == 9 && large.indices.size() == 3 && large.commands[0].clip_max_y == 80.0f && large.commands[0].index_count == 3);
    std::filesystem::remove_all(folder, error);
}
