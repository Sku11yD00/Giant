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
