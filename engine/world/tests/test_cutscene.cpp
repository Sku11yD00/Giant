// Cutscenes as world data: checked, sampled (the camera through its keys,
// eased, turning the short way; entities along their tracks), saved and
// loaded with the scene and the world, and hostile text refused.
#include "giant_test.h"

#include "giant/world/cutscene.h"
#include "giant/world/scene.h"

#include <cmath>
#include <cstdio>
#include <string>

using namespace giant;
using namespace giant::world;

namespace {

Cutscene intro() {
    Cutscene c;
    c.name = "intro";
    c.seconds = 8.0;
    c.end = CutsceneEnd::hold;
    c.camera = {{0.0, {0, 2, 10}, 350.0f, -10.0f, 60.0f, CutsceneEase::linear},
                {4.0, {10, 3, 0}, 10.0f, 0.0f, 40.0f, CutsceneEase::smooth},
                {8.0, {0, 4, -10}, 90.0f, 10.0f, 50.0f, CutsceneEase::linear}};
    EntityTrack t;
    t.entity = 7;
    t.turns = true;
    t.keys = {{0.0, {0, 0, 0}, {}, {1, 1, 1}, CutsceneEase::linear},
              {2.0, {4, 0, 0}, quat_from_euler({0, 90, 0}), {1, 1, 1}, CutsceneEase::linear}};
    c.tracks.push_back(t);
    c.clips = {{1.0, 7, "wave", 0.3f, false}};
    c.sounds = {{0.5, "hello", 7, {}, 1.0f}, {3.0, "boom", 0, {5, 0, 5}, 50.0f}};
    return c;
}

bool near(double a, double b, double eps = 1e-4) { return std::fabs(a - b) <= eps; }

} // namespace

GIANT_TEST("cutscenes: checked: names, lengths, key order, fov on every key or none, unique tracks") {
    GIANT_CHECK(!check_cutscene(intro()));
    Cutscene c = intro();
    c.name.clear();
    GIANT_CHECK(check_cutscene(c).has_value());
    c = intro();
    c.seconds = 0.0;
    GIANT_CHECK(check_cutscene(c).has_value());
    c.seconds = 0.005; // (under the shortest, 0.01)
    GIANT_CHECK(check_cutscene(c)->find("seconds must be from 0.01") != std::string::npos);
    c.seconds = std::nan("");
    GIANT_CHECK(check_cutscene(c).has_value());
    c = intro();
    c.camera[1].t = 0.0; // two keys at once
    GIANT_CHECK(check_cutscene(c)->find("later") != std::string::npos);
    c = intro();
    c.camera[2].t = 9.0; // past its end
    GIANT_CHECK(check_cutscene(c).has_value());
    c = intro();
    c.camera[1].fov_degrees = 0.0f;
    GIANT_CHECK(check_cutscene(c)->find("every camera key or none") != std::string::npos);
    c = intro();
    c.tracks.push_back(c.tracks[0]);
    GIANT_CHECK(check_cutscene(c)->find("has a track already") != std::string::npos);
    c = intro();
    c.clips.push_back({0.5, 7, "sit", 0.2f, false}); // before the one before
    GIANT_CHECK(check_cutscene(c).has_value());
    c = intro();
    c.camera[0].position.x = 1e9;
    GIANT_CHECK(check_cutscene(c).has_value());
}

GIANT_TEST("cutscenes: the camera runs through its keys, eased, turning the short way round") {
    const Cutscene c = intro();
    // At the keys, the keys; before the first and after the last, held.
    CameraPose p = sample_camera(c.camera, 0.0);
    GIANT_CHECK(near(p.position.z, 10) && near(p.yaw_degrees, -10) && near(p.fov_degrees, 60));
    p = sample_camera(c.camera, -1.0);
    GIANT_CHECK(near(p.position.z, 10));
    p = sample_camera(c.camera, 4.0);
    GIANT_CHECK(near(p.position.x, 10) && near(p.position.y, 3) && near(p.yaw_degrees, 10) && near(p.fov_degrees, 40));
    p = sample_camera(c.camera, 100.0);
    GIANT_CHECK(near(p.position.z, -10) && near(p.yaw_degrees, 90));
    // 350 to 10 goes the 20 degrees through 0, not 340 the other way.
    p = sample_camera(c.camera, 2.0);
    GIANT_CHECK(near(p.yaw_degrees, 0.0, 1e-3) && near(p.fov_degrees, 50) && near(p.pitch_degrees, -5));
    // 359 to 1 likewise.
    const std::vector<CameraKey> wrap = {{0.0, {}, 359.0f, 0, 0, CutsceneEase::linear}, {1.0, {}, 1.0f, 0, 0, CutsceneEase::linear}};
    GIANT_CHECK(near(sample_camera(wrap, 0.5).yaw_degrees, 0.0, 1e-3));
    GIANT_CHECK(near(sample_camera(wrap, 0.25).yaw_degrees, -0.5, 1e-3));
    // Smooth: from 4 to 8 a quarter of the way in time is 0.15625 of the way in angle (smoothstep).
    p = sample_camera(c.camera, 5.0);
    GIANT_CHECK(near(p.yaw_degrees, 10 + 80 * 0.15625, 1e-3) && near(p.fov_degrees, 40 + 10 * 0.15625, 1e-3));
    // The curve passes through the middle key smoothly: on either side close to it, near the key.
    const CameraPose a = sample_camera(c.camera, 3.999);
    const CameraPose b = sample_camera(c.camera, 4.001);
    GIANT_CHECK(length(a.position - DVec3{10, 3, 0}) < 0.05 && length(b.position - DVec3{10, 3, 0}) < 0.05);
    // Points in a line stay on it (no overshoot), evenly spaced ones evenly.
    const std::vector<CameraKey> line = {{0.0, {0, 0, 0}, 0, 0, 0, CutsceneEase::linear},
                                         {1.0, {1, 0, 0}, 0, 0, 0, CutsceneEase::linear},
                                         {2.0, {2, 0, 0}, 0, 0, 0, CutsceneEase::linear},
                                         {3.0, {3, 0, 0}, 0, 0, 0, CutsceneEase::linear}};
    for (double t = 0.0; t <= 3.0; t += 0.125) {
        const DVec3 q = sample_camera(line, t).position;
        GIANT_CHECK(near(q.x, t, 1e-9) && near(q.y, 0, 1e-12) && near(q.z, 0, 1e-12));
    }
    // Repeated points do not blow up the curve; far from the origin it keeps its millimetres.
    const std::vector<CameraKey> still = {{0.0, {1e7, 5, 1e7}, 0, 0, 0, CutsceneEase::linear},
                                          {1.0, {1e7, 5, 1e7}, 0, 0, 0, CutsceneEase::linear},
                                          {2.0, {1e7 + 1, 5, 1e7}, 0, 0, 0, CutsceneEase::linear},
                                          {3.0, {1e7 + 1, 5, 1e7}, 0, 0, 0, CutsceneEase::linear}};
    for (double t = 0.0; t <= 3.0; t += 0.1) {
        const DVec3 q = sample_camera(still, t).position;
        GIANT_CHECK(std::isfinite(q.x) && q.x >= 1e7 - 1e-6 && q.x <= 1e7 + 1 + 1e-6 && near(q.y, 5, 1e-9));
    }
    GIANT_CHECK(near(sample_camera(still, 0.5).position.x, 1e7, 1e-9));
    // A key alone holds.
    GIANT_CHECK(near(sample_camera(std::span(still).first(1), 2.0).position.x, 1e7));
}

GIANT_TEST("cutscenes: entity tracks move, turn and keep what they do not key") {
    const Cutscene c = intro();
    TrackPose pose;
    pose.scale = {2, 2, 2};
    sample_track(c.tracks[0], 1.0, pose);
    GIANT_CHECK(near(pose.position.x, 2.0, 1e-9));
    const EulerDegrees e = euler_from_quat(pose.rotation);
    GIANT_CHECK(near(e.yaw, 45.0, 1e-2));
    GIANT_CHECK(pose.scale == Vec3(2, 2, 2)); // not scaled: its own
    sample_track(c.tracks[0], 5.0, pose);
    GIANT_CHECK(near(pose.position.x, 4.0) && near(euler_from_quat(pose.rotation).yaw, 90.0, 1e-2));
    // The binary search finds each stretch.
    std::vector<EntityKey> keys(100);
    for (usize i = 0; i < keys.size(); ++i) keys[i].t = static_cast<double>(i);
    GIANT_CHECK(cutscene_segment(std::span<const EntityKey>(keys), -1.0) == 0);
    GIANT_CHECK(cutscene_segment(std::span<const EntityKey>(keys), 37.5) == 37);
    GIANT_CHECK(cutscene_segment(std::span<const EntityKey>(keys), 99.0) == 99);
    GIANT_CHECK(cutscene_segment(std::span<const EntityKey>(keys), 1e9) == 99);
}

GIANT_TEST("cutscenes: saved and loaded with the scene and the world, events put in time order") {
    Scene scene;
    scene.cutscenes.push_back(intro());
    Cutscene second = intro();
    second.name = "outro";
    second.camera.clear();
    second.tracks[0].turns = false;
    second.tracks[0].scales = true;
    second.tracks[0].keys[1].rotation = {};
    second.tracks[0].keys[1].scale = {2, 3, 4};
    second.end = CutsceneEnd::loop;
    scene.cutscenes.push_back(second);
    Scene back;
    const auto bad = load_scene(save_scene(scene), back);
    GIANT_CHECK(!bad);
    GIANT_CHECK(back.cutscenes == scene.cutscenes);
    GIANT_CHECK(save_scene(back) == save_scene(scene));

    WorldIndex index;
    index.cutscenes = scene.cutscenes;
    WorldIndex index_back;
    GIANT_CHECK(!load_world_index(save_world_index(index), index_back));
    GIANT_CHECK(index_back.cutscenes == index.cutscenes);

    // One alone, and events given out of order put in order (equal times as given).
    Cutscene one;
    const char* text = R"({"name": "x", "seconds": 5,
        "sounds": [{"t": 3, "sound": "b", "at": [0, 0, 0]}, {"t": 1, "sound": "a", "entity": 4},
                   {"t": 3, "sound": "c", "at": [1, 1, 1]}]})";
    GIANT_CHECK(!load_cutscene(text, one));
    GIANT_CHECK(one.sounds.size() == 3 && one.sounds[0].sound == "a" && one.sounds[1].sound == "b" &&
                one.sounds[2].sound == "c" && one.end == CutsceneEnd::stop);
    Cutscene again;
    GIANT_CHECK(!load_cutscene(save_cutscene(one), again) && again == one);

    // Two of one name are refused.
    Scene twice;
    twice.cutscenes = {intro(), intro()};
    GIANT_CHECK(load_scene(save_scene(twice), back)->message.find("used twice") != std::string::npos);
}

GIANT_TEST("cutscenes: hostile text refused with what is wrong and where") {
    Cutscene c;
    const auto refused = [&](const char* text, const char* says) {
        const auto bad = load_cutscene(text, c);
        if (!bad) return false;
        if (bad->message.find(says) == std::string::npos) {
            std::printf("    said: %s\n", bad->message.c_str());
            return false;
        }
        return true;
    };
    GIANT_CHECK(refused(R"({"seconds": 5})", "name is missing"));
    GIANT_CHECK(refused(R"({"name": "a"})", "seconds is missing"));
    GIANT_CHECK(refused(R"({"name": "a", "seconds": 0})", "seconds must be from 0.01 to 600"));
    GIANT_CHECK(refused(R"({"name": "a", "seconds": 0.001})", "seconds must be from 0.01 to 600"));
    GIANT_CHECK(refused(R"({"name": "a", "seconds": 601})", "seconds must be from 0.01 to 600"));
    GIANT_CHECK(refused(R"({"name": "a", "seconds": 1e300})", "seconds must be"));
    GIANT_CHECK(refused(R"({"name": "a", "seconds": -1e300})", "seconds must be"));
    GIANT_CHECK(refused(R"({"name": "a", "seconds": null})", "finite number"));
    GIANT_CHECK(refused(R"({"name": "a", "seconds": 5, "colour": 1})", "colour is not a known key"));
    GIANT_CHECK(refused(R"({"name": "a", "seconds": 5, "end": "forever"})", "stop, hold or loop"));
    GIANT_CHECK(refused(R"({"name": "a", "seconds": 5, "camera": [{"t": 2, "position": [0,0,0]}, {"t": 1, "position": [0,0,0]}]})",
                        "camera[1].t must be later"));
    GIANT_CHECK(refused(R"({"name": "a", "seconds": 5, "camera": [{"t": 1, "position": [0,0,0]}, {"t": 1, "position": [0,0,0]}]})",
                        "camera[1].t must be later"));
    GIANT_CHECK(refused(R"({"name": "a", "seconds": 5, "camera": [{"t": 1, "position": [0,1e300,0]}]})", "camera[0].position"));
    GIANT_CHECK(refused(R"({"name": "a", "seconds": 5, "camera": [{"t": 1}]})", "camera[0].position is missing"));
    GIANT_CHECK(refused(R"({"name": "a", "seconds": 5, "camera": [{"t": 1, "position": [0,0,0], "ease": "bouncy"}]})",
                        "linear or smooth"));
    GIANT_CHECK(refused(R"({"name": "a", "seconds": 5, "camera": [{"t": 6, "position": [0,0,0]}]})", "cutscene's seconds"));
    GIANT_CHECK(refused(R"({"name": "a", "seconds": 5, "camera": "x"})", "camera must be an array"));
    GIANT_CHECK(refused(R"({"name": "a", "seconds": 5, "tracks": [{"entity": 0, "keys": [{"t": 0, "position": [0,0,0]}]}]})",
                        "entity must be a whole number"));
    GIANT_CHECK(refused(R"({"name": "a", "seconds": 5, "tracks": [{"entity": 3, "keys": []}]})", "1 to 1024 keys"));
    GIANT_CHECK(refused(R"({"name": "a", "seconds": 5, "tracks": [{"entity": 3, "keys": [{"t": 0, "position": [0,0,0],
        "rotation": [0,0,0,1]}, {"t": 1, "position": [0,0,0]}]}]})", "every key of a track or none"));
    GIANT_CHECK(refused(R"({"name": "a", "seconds": 5, "tracks": [{"entity": 3, "keys": [{"t": 0, "position": [0,0,0],
        "rotation": [0,0,0,0]}]}]})", "must not be all zeros"));
    GIANT_CHECK(refused(R"({"name": "a", "seconds": 5, "tracks": [{"entity": 3, "keys": [{"t": 0, "position": [0,0,0],
        "scale": [0,1,1]}]}]})", "scale values"));
    GIANT_CHECK(refused(R"({"name": "a", "seconds": 5, "clips": [{"t": 0, "entity": 3}]})", "clip is missing"));
    GIANT_CHECK(refused(R"({"name": "a", "seconds": 5, "clips": [{"t": 0, "entity": 3, "clip": "w", "blend_seconds": 61}]})",
                        "blend_seconds"));
    GIANT_CHECK(refused(R"({"name": "a", "seconds": 5, "sounds": [{"t": 0, "sound": "s"}]})", "an entity (who says it) or at"));
    GIANT_CHECK(refused(R"({"name": "a", "seconds": 5, "sounds": [{"t": 0, "sound": "s", "entity": 2, "at": [0,0,0]}]})",
                        "not both"));
    GIANT_CHECK(refused(R"({"name": "a", "seconds": 5, "sounds": [{"t": -1, "sound": "s", "entity": 2}]})", "sounds[0].t"));
    GIANT_CHECK(refused(R"({"name": "a", "seconds": 5, "tracks": [{"entity": 1.5, "keys": [{"t": 0, "position": [0,0,0]}]}]})",
                        "entity must be a whole number"));
    GIANT_CHECK(refused(R"({"name": "a", "seconds": 5, "tracks": [{"entity": 9007199254740993, "keys": [{"t": 0, "position": [0,0,0]}]}]})",
                        "entity must be a whole number"));
    GIANT_CHECK(refused(R"({"name": "a", "seconds": 5, "clips": [{"t": "1", "entity": 3, "clip": "w"}]})", "finite number"));
    GIANT_CHECK(refused((R"({"name": ")" + std::string(200, 'n') + R"(", "seconds": 5})").c_str(), "at most 128 bytes"));
    GIANT_CHECK(refused(R"({"name": "a", "seconds": 5, "camera": [{"t": 0, "position": [0,0,0], "pitch": 90}]})",
                        "camera[0].pitch must be from -89 to 89"));
    GIANT_CHECK(refused(R"({"name": "a", "seconds": 5, "camera": [{"t": 0, "position": [0,0,0], "vertical_fov_degrees": 0}]})",
                        "vertical_fov_degrees must be from 10 to 120"));
    GIANT_CHECK(refused(R"({"name": "a", "seconds": 5, "camera": [{"t": 0, "position": [0,0,0], "focus": 0.01}]})",
                        "camera[0].focus must be from 0.05 to 100000"));
    GIANT_CHECK(refused(R"({"name": "a", "seconds": 5, "camera": [{"t": 0, "position": [0,0,0], "focus": 2, "focus_blur": 1.5}]})",
                        "camera[0].focus_blur"));
    GIANT_CHECK(refused(R"({"name": "a", "seconds": 5, "camera": [{"t": 0, "position": [0,0,0], "focus_blur": 0.9}]})",
                        "camera[0].focus_blur needs focus"));
    GIANT_CHECK(refused(R"({"name": "a", "seconds": 5, "camera": [{"t": 0, "position": [0,0,0], "focus": 2},
        {"t": 1, "position": [0,0,0]}]})", "camera[1].focus must be given on every camera key or none"));
    GIANT_CHECK(refused(R"({"name": "a", "seconds": 5, "camera": [{"t": 0, "position": [0,0,0], "yaw_degrees": 9}]})",
                        "yaw_degrees is not a known key"));
    GIANT_CHECK(refused(R"({"name": "a", "seconds": 5, "clips": [{"t": 0, "entity": 3, "clip": "w", "speed": 101}]})",
                        "clips[0].speed"));
    GIANT_CHECK(refused(R"({"name": "a", "seconds": 5, "sounds": [{"t": 0, "sound": "s", "entity": 2, "rate": 5}]})",
                        "sounds[0].rate"));
    GIANT_CHECK(refused(R"({"name": "a", "seconds": 5, "tracks": [{"entity": 3, "keys": [{"t": 0, "position": [0,0,0],
        "rotation": {"yaw": 400}}]}]})", "tracks[0].keys[0].rotation.yaw must be from -360 to 360"));
    GIANT_CHECK(refused(R"({"name": "a", "seconds": 5, "tracks": [{"entity": 3, "keys": [{"t": 0, "position": [0,0,0],
        "rotation": {"turn": 4}}]}]})", "tracks[0].keys[0].rotation.turn is not a known key"));
    GIANT_CHECK(refused((R"({"name": "a", "seconds": 5, "clips": [{"t": 0, "entity": 3, "clip": ")" + std::string(129, 'c') + R"("}]})").c_str(),
                        "clip must be at most 128 bytes"));
    GIANT_CHECK(refused(R"([1, 2])", "must be an object"));
    GIANT_CHECK(refused(R"({"name": "a", "seconds": 5, "camera": [)", "")); // not JSON at all
    // Refused text leaves what was there.
    GIANT_CHECK(c.name.empty());
    // A huge rotation is made unit (not overflowed into zeros).
    GIANT_CHECK(!load_cutscene(R"({"name": "a", "seconds": 5, "tracks": [{"entity": 3, "keys": [{"t": 0, "position": [0,0,0],
        "rotation": [0, 1e300, 0, 1e300]}]}]})", c));
    const Quat q = c.tracks[0].keys[0].rotation;
    GIANT_CHECK(near(q.y, std::sqrt(0.5), 1e-6) && near(q.w, std::sqrt(0.5), 1e-6) && q.x == 0.0f);
}

GIANT_TEST("cutscenes: written as the commands beside them have it: set_camera's angles, an entity's rotation, play_animation's defaults") {
    Cutscene c;
    GIANT_CHECK(!load_cutscene(R"({"name": "a", "seconds": 5,
        "camera": [{"t": 0, "position": [0, 1, 2], "yaw": 30, "pitch": -10, "vertical_fov_degrees": 50}],
        "tracks": [{"entity": 3, "keys": [{"t": 0, "position": [0, 0, 0], "rotation": {"yaw": 90}},
                                          {"t": 1, "position": [0, 0, 0], "rotation": [0, 0, 0, 1]}]}],
        "clips": [{"t": 0, "entity": 3, "clip": "w"}, {"t": 1, "entity": 3, "clip": "r", "loop": false, "speed": -2}],
        "sounds": [{"t": 0, "sound": "s", "entity": 3, "rate": 0.5}, {"t": 1, "sound": "b", "at": [0, 0, 0]}]})",
                                c));
    GIANT_CHECK(c.camera[0].yaw_degrees == 30.0f && c.camera[0].pitch_degrees == -10.0f && c.camera[0].fov_degrees == 50.0f);
    GIANT_CHECK(near(euler_from_quat(c.tracks[0].keys[0].rotation).yaw, 90.0, 1e-3) && c.tracks[0].turns);
    GIANT_CHECK(c.tracks[0].keys[1].rotation == Quat{});
    GIANT_CHECK(c.clips[0].loop && c.clips[0].speed == 1.0f && !c.clips[1].loop && c.clips[1].speed == -2.0f);
    GIANT_CHECK(c.sounds[0].rate == 0.5f && c.sounds[1].rate == 0.0f);
    // Saved with the same names, and read back the same.
    const std::string text = save_cutscene(c);
    GIANT_CHECK(text.find("\"vertical_fov_degrees\"") != std::string::npos && text.find("\"yaw\"") != std::string::npos &&
                text.find("yaw_degrees") == std::string::npos);
    Cutscene back;
    GIANT_CHECK(!load_cutscene(text, back) && back == c);
}

GIANT_TEST("cutscenes: a camera's focus is pulled from key to key by ratio, its blur evenly; saved and read back; none without it") {
    Cutscene c;
    GIANT_CHECK(!load_cutscene(R"({"name": "pull", "seconds": 4,
        "camera": [{"t": 0, "position": [0, 0, 0], "focus": 1, "focus_blur": 0.2},
                   {"t": 2, "position": [0, 0, 0], "focus": 100, "focus_blur": 1},
                   {"t": 4, "position": [0, 0, 0], "focus": 100}]})", c));
    GIANT_CHECK(c.camera[0].focus == 1.0f && c.camera[1].focus_blur == 1.0f && c.camera[2].focus_blur == 0.5f);
    CameraPose p = sample_camera(c, 0.0, nullptr);
    GIANT_CHECK(p.focus == 1.0f && near(p.focus_blur, 0.2, 1e-6));
    p = sample_camera(c, 1.0, nullptr); // half way: 10 m, not 50.5
    GIANT_CHECK(near(p.focus, 10.0, 1e-3) && near(p.focus_blur, 0.6, 1e-5));
    p = sample_camera(c, 3.0, nullptr);
    GIANT_CHECK(near(p.focus, 100.0, 1e-3) && near(p.focus_blur, 0.75, 1e-5));
    p = sample_camera(c, 9.0, nullptr); // past the last key: held
    GIANT_CHECK(p.focus == 100.0f && p.focus_blur == 0.5f);
    for (int i = 0; i <= 400; ++i) { // never out of its keys' span, never a bad number
        const CameraPose q = sample_camera(c, i * 0.01, nullptr);
        GIANT_CHECK(q.focus >= 1.0f - 1e-4f && q.focus <= 100.0f + 1e-2f && q.focus_blur >= 0.2f - 1e-5f && q.focus_blur <= 1.0f);
    }
    const std::string text = save_cutscene(c);
    Cutscene back;
    GIANT_CHECK(text.find("\"focus\"") != std::string::npos && !load_cutscene(text, back) && back == c);
    // Eased: the pull follows the stretch's ease (smooth: slow at its ends, 10 m half way all the same).
    c.camera[0].ease = CutsceneEase::smooth;
    GIANT_CHECK(near(sample_camera(c, 1.0, nullptr).focus, 10.0, 1e-3) && sample_camera(c, 0.5, nullptr).focus < 3.0f);
    // The widest pull there can be stays finite.
    c.camera[0].focus = k_min_cutscene_focus;
    c.camera[1].focus = k_max_cutscene_focus;
    for (int i = 0; i <= 200; ++i) GIANT_CHECK(std::isfinite(sample_camera(c, i * 0.01, nullptr).focus));
    // A cutscene without focus: none in its pose, none in its text.
    Cutscene plain;
    GIANT_CHECK(!load_cutscene(R"({"name": "a", "seconds": 5, "camera": [{"t": 0, "position": [0, 1, 2]}]})", plain));
    p = sample_camera(plain, 1.0, nullptr);
    GIANT_CHECK(p.focus == 0.0f && p.focus_blur == 0.0f && save_cutscene(plain).find("focus") == std::string::npos);
}

GIANT_TEST("cutscenes: a scene's cutscenes are held within their totals") {
    Cutscene big;
    big.name = "big";
    big.seconds = 100.0;
    for (usize k = 0; k < k_max_cutscene_keys; ++k) big.camera.push_back({static_cast<double>(k) * 0.05, {}, 0, 0, 0, CutsceneEase::linear});
    GIANT_CHECK(cutscene_keys(big) == 1024 && cutscene_events(big) == 0);
    std::vector<Cutscene> list(64, big);
    for (usize i = 0; i < list.size(); ++i) list[i].name = "c" + std::to_string(i);
    GIANT_CHECK(!check_cutscene_totals(list)); // 65536 exactly
    list[0].sounds.push_back({1.0, "s", 0, {}, 1.0f});
    GIANT_CHECK(!check_cutscene_totals(list));
    EntityTrack one;
    one.entity = 1;
    one.keys.push_back({});
    list[0].tracks.push_back(one);
    GIANT_CHECK(check_cutscene_totals(list)->find("65536 keys") != std::string::npos);
    // A file past them is refused (the events' total: the smaller file).
    Cutscene loud;
    loud.seconds = 10.0;
    for (usize i = 0; i < k_max_cutscene_events; ++i) loud.sounds.push_back({0.0, "s", 0, {}, 1.0f});
    Scene scene;
    for (usize i = 0; i < k_max_scene_cutscene_events / k_max_cutscene_events; ++i) {
        scene.cutscenes.push_back(loud);
        scene.cutscenes.back().name = "loud" + std::to_string(i);
    }
    Scene back;
    GIANT_CHECK(!load_scene(save_scene(scene), back) && back.cutscenes.size() == 16);
    scene.cutscenes.push_back(Cutscene{"one_more", 1.0, CutsceneEnd::stop, {}, {}, {}, {{0.0, "s", 0, {}, 1.0f}}});
    back = Scene();
    const auto bad = load_scene(save_scene(scene), back);
    GIANT_CHECK(bad && bad->message.find("cutscenes a scene's cutscenes have at most 16384 clips and sounds") != std::string::npos);
    GIANT_CHECK(back.cutscenes.empty());
}

GIANT_TEST("cutscenes: the key at a time, within a microsecond, one left out on request") {
    std::vector<world::CameraKey> keys;
    for (const double t : {0.0, 1.0, 2.5, 4.0}) keys.push_back({t, {0, 0, 0}});
    GIANT_CHECK(world::cutscene_key_at(keys, 2.5) == 2u);
    GIANT_CHECK(world::cutscene_key_at(keys, 2.5 + 0.9e-6) == 2u && world::cutscene_key_at(keys, 2.5 - 0.9e-6) == 2u);
    GIANT_CHECK(!world::cutscene_key_at(keys, 2.5 + 2e-6) && !world::cutscene_key_at(keys, 3.0));
    GIANT_CHECK(world::cutscene_key_at(keys, 0.0) == 0u && world::cutscene_key_at(keys, 4.0) == 3u);
    // The key itself left out (a key moved onto its own time is not "another key there").
    GIANT_CHECK(!world::cutscene_key_at(keys, 1.0, 1) && world::cutscene_key_at(keys, 1.0, 0) == 1u);
    GIANT_CHECK(!world::cutscene_key_at(std::vector<world::CameraKey>{}, 0.0));
}

namespace {

// The yaw and pitch from `from` towards `to` (as set_camera's look_at works them out).
void facing(const DVec3& from, const DVec3& to, float& yaw, float& pitch) {
    const DVec3 d = to - from;
    yaw = radians_to_degrees(static_cast<float>(std::atan2(-d.x, -d.z)));
    pitch = radians_to_degrees(static_cast<float>(std::atan2(d.y, std::sqrt(d.x * d.x + d.z * d.z))));
}

// Angles the same, whatever turn of 360 apart.
bool same_angle(float a, float b, double eps = 1e-3) { return std::fabs(std::remainder(static_cast<double>(a) - b, 360.0)) <= eps; }

// An entity along a track (its keys), and another standing still; anything else is not there.
struct Targets final : CameraLookTargets {
    EntityTrack walker;
    DVec3 statue{0, 5, -30};
    mutable bool asked_centre = false; // (the last ask's)
    std::optional<DVec3> look_target(u64 entity, double t, bool centre) const override {
        asked_centre = centre;
        if (entity == walker.entity) {
            TrackPose p;
            sample_track(walker, t, p);
            return p.position;
        }
        if (entity == 2) return statue;
        return std::nullopt;
    }
};

} // namespace

GIANT_TEST("cutscene look_at: keys facing a point face it the whole way; their own yaw and pitch unused") {
    Cutscene c;
    c.name = "orbit";
    c.seconds = 4.0;
    const DVec3 tower{3, 20, -5};
    // Round the tower, each key's own angles nonsense: they are not used.
    for (int k = 0; k <= 4; ++k) {
        const double a = k * 0.5 * 3.14159265358979;
        CameraKey key{static_cast<double>(k), {tower.x + 40 * std::cos(a), 6, tower.z + 40 * std::sin(a)}, 123.0f, 45.0f, 0.0f,
                      k % 2 == 0 ? CutsceneEase::smooth : CutsceneEase::linear};
        key.look_at = {CameraLook::Kind::point, 0, tower, std::nullopt};
        c.camera.push_back(key);
    }
    GIANT_CHECK(!check_cutscene(c));
    for (double t = 0.0; t <= 4.0; t += 0.05) {
        bool missing = true;
        const CameraPose p = sample_camera(c, t, nullptr, &missing);
        float yaw = 0.0f, pitch = 0.0f;
        facing(p.position, tower, yaw, pitch);
        GIANT_CHECK(!missing && same_angle(p.yaw_degrees, yaw) && near(p.pitch_degrees, pitch, 1e-3));
    }
    // The cutscene's own look_at for keys without one; a key's own wins; a key half way turns between.
    for (CameraKey& k : c.camera) k.look_at = {};
    c.look_at = {CameraLook::Kind::point, 0, tower, std::nullopt};
    const CameraPose p = sample_camera(c, 1.3, nullptr);
    float yaw = 0.0f, pitch = 0.0f;
    facing(p.position, tower, yaw, pitch);
    GIANT_CHECK(same_angle(p.yaw_degrees, yaw) && near(p.pitch_degrees, pitch, 1e-3));
    // Keys 0 and 1 look with their own angles (a far point straight down -Z): from 0 to 1 the view
    // turns from facing the tower to that, the short way.
    c.look_at = {};
    c.camera[1].look_at = {CameraLook::Kind::point, 0, c.camera[1].position + DVec3{0, 0, -100}, std::nullopt};
    c.camera[0].look_at = {CameraLook::Kind::point, 0, tower, std::nullopt};
    const CameraPose start = sample_camera(c, 0.0, nullptr), end = sample_camera(c, 1.0, nullptr), mid = sample_camera(c, 0.5, nullptr);
    float y0 = 0.0f, p0 = 0.0f;
    facing(c.camera[0].position, tower, y0, p0);
    GIANT_CHECK(same_angle(start.yaw_degrees, y0) && same_angle(end.yaw_degrees, 0.0f) && near(end.pitch_degrees, 0.0, 1e-3));
    const double turned = std::remainder(static_cast<double>(mid.yaw_degrees) - y0, 360.0);
    const double whole = std::remainder(0.0 - y0, 360.0);
    GIANT_CHECK(std::fabs(turned) < std::fabs(whole) && turned * whole > 0.0); // (part way, the short way)
    // The old sampling (no targets) honours points too.
    GIANT_CHECK(same_angle(sample_camera(c.camera, 0.0).yaw_degrees, y0));
    // Straight down onto it: its own yaw kept, pitch -89.
    const std::optional<std::pair<float, float>> down = camera_facing({0, 10, 0}, {0, 0, 0}, 33.0f);
    GIANT_CHECK(down && down->first == 33.0f && down->second == -89.0f);
    GIANT_CHECK(!camera_facing({1, 2, 3}, {1, 2, 3}, 0.0f));
}

GIANT_TEST("cutscene look_at: keys facing an entity follow it as it moves; one not there keeps the key's own and is missing") {
    Cutscene c;
    c.name = "follow";
    c.seconds = 6.0;
    c.camera = {{0.0, {0, 3, 20}, 0.0f, 0.0f, 0.0f, CutsceneEase::linear}, {6.0, {30, 3, 20}, 0.0f, 0.0f, 0.0f, CutsceneEase::smooth}};
    for (CameraKey& k : c.camera) k.look_at = {CameraLook::Kind::entity, 9, {}, std::nullopt};
    Targets targets;
    targets.walker.entity = 9;
    targets.walker.keys = {{0.0, {-10, 0, 0}, {}, {1, 1, 1}, CutsceneEase::linear},
                           {3.0, {10, 1, -5}, {}, {1, 1, 1}, CutsceneEase::smooth},
                           {6.0, {40, 0, 0}, {}, {1, 1, 1}, CutsceneEase::linear}};
    for (double t = 0.0; t <= 6.0; t += 0.1) {
        bool missing = true;
        const CameraPose p = sample_camera(c, t, &targets, &missing);
        TrackPose where;
        sample_track(targets.walker, t, where);
        float yaw = 0.0f, pitch = 0.0f;
        facing(p.position, where.position, yaw, pitch);
        GIANT_CHECK(!missing && same_angle(p.yaw_degrees, yaw) && near(p.pitch_degrees, pitch, 1e-3));
    }
    // A second entity on the last key: the view turns from the walker to it.
    c.camera[1].look_at = {CameraLook::Kind::entity, 2, {}, std::nullopt};
    float yaw = 0.0f, pitch = 0.0f;
    facing(c.camera[1].position, targets.statue, yaw, pitch);
    const CameraPose last = sample_camera(c, 6.0, &targets);
    GIANT_CHECK(same_angle(last.yaw_degrees, yaw) && near(last.pitch_degrees, pitch, 1e-3));

    // Not there (deleted, or a cell not loaded): the key's own yaw and pitch, said missing.
    c.camera[0].look_at = {CameraLook::Kind::entity, 404, {}, std::nullopt};
    c.camera[0].yaw_degrees = 30.0f;
    c.camera[0].pitch_degrees = -12.0f;
    bool missing = false;
    const CameraPose lost = sample_camera(c, 0.0, &targets, &missing);
    GIANT_CHECK(missing && same_angle(lost.yaw_degrees, 30.0f) && lost.pitch_degrees == -12.0f);
    missing = false;
    (void)sample_camera(c, 3.0, nullptr, &missing); // (no targets at all: entities are not found)
    GIANT_CHECK(missing);
    missing = true;
    (void)sample_camera(c, 6.0, &targets, &missing); // (at the last key only it counts)
    GIANT_CHECK(!missing);
}

GIANT_TEST("cutscene look_at: saved and loaded (an entity's id or a point, on keys and the cutscene); bad ones refused") {
    Cutscene c = intro();
    c.camera[0].look_at = {CameraLook::Kind::entity, 7, {}, std::nullopt};
    c.camera[2].look_at = {CameraLook::Kind::point, 0, {1.5, -2.25, 1e7}, std::nullopt};
    c.look_at = {CameraLook::Kind::point, 0, {0, 1, 2}, std::nullopt};
    GIANT_CHECK(!check_cutscene(c));
    Cutscene back;
    const std::string text = save_cutscene(c);
    GIANT_CHECK(!load_cutscene(text, back) && back == c && save_cutscene(back) == text);
    GIANT_CHECK(text.find("\"look_at\":7") != std::string::npos || text.find("\"look_at\": 7") != std::string::npos);
    Scene scene;
    scene.cutscenes.push_back(c);
    Scene scene_back;
    GIANT_CHECK(!load_scene(save_scene(scene), scene_back) && scene_back.cutscenes == scene.cutscenes);
    // An entity as the cutscene's own.
    c.look_at = {CameraLook::Kind::entity, 7, {}, std::nullopt};
    GIANT_CHECK(!load_cutscene(save_cutscene(c), back) && back == c);

    const auto refused = [&](const char* text_in, const char* says) {
        Cutscene out;
        const auto bad = load_cutscene(text_in, out);
        if (!bad) return false;
        if (bad->message.find(says) == std::string::npos) {
            std::printf("    said: %s\n", bad->message.c_str());
            return false;
        }
        return true;
    };
    GIANT_CHECK(refused(R"({"name": "a", "seconds": 1, "camera": [{"t": 0, "position": [0, 0, 0], "look_at": "her"}]})",
                        "camera[0].look_at must be an entity's id, {entity, offset}, a point [x, y, z] or \"own\""));
    GIANT_CHECK(refused(R"({"name": "a", "seconds": 1, "camera": [{"t": 0, "position": [0, 0, 0], "look_at": 0}]})",
                        "camera[0].look_at must be a whole number"));
    GIANT_CHECK(refused(R"({"name": "a", "seconds": 1, "camera": [{"t": 0, "position": [0, 0, 0], "look_at": [1, 2]}]})",
                        "camera[0].look_at must be an array of 3"));
    GIANT_CHECK(refused(R"({"name": "a", "seconds": 1, "camera": [{"t": 0, "position": [0, 0, 0], "look_at": [1, 2, 1e9]}]})",
                        "camera[0].look_at values must be"));
    GIANT_CHECK(refused(R"({"name": "a", "seconds": 1, "look_at": "own"})", "look_at must be an entity's id, {entity, offset} or a point"));
    GIANT_CHECK(refused(R"({"name": "a", "seconds": 1, "look_at": {"offset": [0, 1, 0]}})", "look_at.entity is missing"));
    GIANT_CHECK(refused(R"({"name": "a", "seconds": 1, "look_at": {"entity": 3, "offset": [0, 1]}})", "look_at.offset must be an array of 3"));
    GIANT_CHECK(refused(R"({"name": "a", "seconds": 1, "look_at": {"entity": 3, "aim": 1}})", "look_at.aim is not a known key"));
    // check_cutscene: a point that is no number, an entity 0.
    Cutscene odd = intro();
    odd.camera[1].look_at = {CameraLook::Kind::point, 0, {std::nan(""), 0, 0}, std::nullopt};
    GIANT_CHECK(check_cutscene(odd).value_or("").find("camera[1].look_at values must be") != std::string::npos);
    odd.camera[1].look_at = {CameraLook::Kind::entity, 0, {}, std::nullopt};
    GIANT_CHECK(check_cutscene(odd).value_or("").find("camera[1].look_at must be an entity's id") != std::string::npos);
    odd.camera[1].look_at = {};
    odd.look_at = {CameraLook::Kind::point, 0, {0, 1e300, 0}, std::nullopt};
    GIANT_CHECK(check_cutscene(odd).value_or("").starts_with("look_at values must be"));
}

GIANT_TEST("cutscene look_at: an entity aimed with an offset, a key's own view under the cutscene's, both saved; own refused on the cutscene") {
    Cutscene c;
    c.name = "aim";
    c.seconds = 2.0;
    c.camera = {{0.0, {0, 2, 20}, 10.0f, -5.0f, 0.0f, CutsceneEase::linear}, {2.0, {20, 2, 20}, 20.0f, 7.0f, 0.0f, CutsceneEase::linear}};
    Targets targets;
    targets.walker.entity = 9;
    targets.walker.keys = {{0.0, {0, 0, 0}, {}, {1, 1, 1}, CutsceneEase::linear}};
    // No offset: the targets are asked for the middle (centre); with one: the position, the offset added.
    c.look_at = {CameraLook::Kind::entity, 9, {}, std::nullopt};
    (void)sample_camera(c, 0.0, &targets);
    GIANT_CHECK(targets.asked_centre);
    c.look_at.offset = DVec3{0, 1.6, 0};
    const CameraPose p = sample_camera(c, 0.0, &targets);
    GIANT_CHECK(!targets.asked_centre);
    float yaw = 0.0f, pitch = 0.0f;
    facing(c.camera[0].position, {0, 1.6, 0}, yaw, pitch);
    GIANT_CHECK(same_angle(p.yaw_degrees, yaw) && near(p.pitch_degrees, pitch, 1e-3));
    // A key's own view: its yaw and pitch whatever the cutscene's look_at; none: the cutscene's.
    c.camera[0].look_at = {CameraLook::Kind::own, 0, {}, std::nullopt};
    bool missing = true;
    const CameraPose own = sample_camera(c, 0.0, &targets, &missing);
    GIANT_CHECK(!missing && same_angle(own.yaw_degrees, 10.0f) && own.pitch_degrees == -5.0f);
    GIANT_CHECK(!c.camera[0].look_at.aims() && c.camera[0].look_at.on());
    const std::pair<float, float> second = camera_key_facing(c.camera[1], c.look_at, c.camera[1].position, 2.0, &targets);
    facing(c.camera[1].position, {0, 1.6, 0}, yaw, pitch);
    GIANT_CHECK(same_angle(second.first, yaw) && near(second.second, pitch, 1e-3));
    GIANT_CHECK(camera_key_facing(c.camera[0], c.look_at, c.camera[0].position, 0.0, &targets) == std::pair(10.0f, -5.0f));
    GIANT_CHECK(!check_cutscene(c));
    // Saved and read back (the offset as {entity, offset}, own as "own").
    Cutscene back;
    const std::string text = save_cutscene(c);
    GIANT_CHECK(!load_cutscene(text, back) && back == c && save_cutscene(back) == text);
    GIANT_CHECK(text.find("\"own\"") != std::string::npos && text.find("\"offset\"") != std::string::npos);
    // Own is a key's alone; an offset out of reach is refused.
    Cutscene odd = c;
    odd.look_at = {CameraLook::Kind::own, 0, {}, std::nullopt};
    GIANT_CHECK(check_cutscene(odd).value_or("").find("own") != std::string::npos);
    odd.look_at = {CameraLook::Kind::entity, 9, {}, DVec3{0, 1e300, 0}};
    GIANT_CHECK(check_cutscene(odd).value_or("").starts_with("look_at.offset values must be"));
}

GIANT_TEST("cutscene look_at: straight up or down by how far across against how far up, at any distance") {
    // Far above: a few metres across is still a direction (the old fixed 1e-9 m said so too).
    const auto steep = camera_facing({0, 0, 0}, {0.01, 1000, 0}, 45.0f);
    GIANT_CHECK(steep && near(steep->first, -90.0, 1e-3) && steep->second == 89.0f);
    // Within a millionth of the height across: straight up, its own yaw kept, at any distance.
    const auto up = camera_facing({0, 0, 0}, {1e-7, 1000, 0}, 45.0f);
    GIANT_CHECK(up && up->first == 45.0f && up->second == 89.0f);
    const auto down = camera_facing({5e5, 1e5, 5e5}, {5e5 + 1e-2, -1e5, 5e5}, -30.0f);
    GIANT_CHECK(down && down->first == -30.0f && down->second == -89.0f);
    // A level target a hair away is still faced (no height: never "straight up").
    const auto level = camera_facing({0, 0, 0}, {0, 0, -1e-6}, 45.0f);
    GIANT_CHECK(level && near(level->first, 0.0, 1e-3) && level->second == 0.0f);
}
