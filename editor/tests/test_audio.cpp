// The editor's sound: the terrain marched for echoes (a slope met where
// it rises), a cube met through the physics; play_sound heard at the
// camera with the cliff's answer; record_audio's file; load_sound.
#include "../src/audio_state.h"
#include "../src/editor_commands.h"
#include "../src/mesh_library.h"
#include "../src/physics_state.h"

#include "giant_test.h"

#include "giant/core/text.h"

#include "giant/audio/lipsync.h"
#include "giant/audio/sounds.h"
#include "giant/world/scene.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <limits>
#include <memory>
#include <span>
#include <filesystem>
#include <fstream>
#include <random>
#include <string>
#include <vector>

using namespace giant;
using namespace giant::editor;
using ai::Json;

namespace {

struct Fixture {
    PhysicsState physics;
    AudioState audio;
    ai::CommandRegistry commands;
    EditorState state;
    explicit Fixture(bool with_physics = false) {
        if (with_physics) state.physics = &physics;
        state.audio = &audio;
        register_scene_commands(commands, state);
        register_audio_commands(commands, state);
    }
    ai::CommandResult run(const char* name, const Json& args = Json::object()) {
        return commands.execute(name, args, ai::ExecuteOptions{});
    }
    // Flat ground at 0 over cells 0..5 on x, a cliff 300 m high from cell 4 on (x 256 on).
    void valley() {
        world::Terrain& t = state.scene.terrain;
        t.set_samples(8);
        for (int x = 0; x < 6; ++x)
            for (int z = -1; z <= 1; ++z) t.set({x, z}, world::Terrain::Heights(64, x >= 4 ? 300.0f : 0.0f));
    }
};

} // namespace

GIANT_TEST("editor audio: the terrain is met where it rises; nothing where there is none; a body through the physics") {
    Fixture f;
    f.valley();
    const world::Terrain& t = f.state.scene.terrain;
    // Level at 10 m toward +x: the rise from 0 at x 248 to 300 at x 256 is met near x 248.3.
    const auto hit = march_terrain(t, {10.0, 10.0, 32.0}, {1, 0, 0}, 1000.0);
    GIANT_CHECK(hit.has_value());
    if (hit) {
        GIANT_CHECK(std::fabs(hit->distance - (248.0 + 8.0 * 10.0 / 300.0 - 10.0)) < 0.05);
        GIANT_CHECK(hit->normal.x < -0.9f); // facing back at the ray
        GIANT_CHECK(hit->hardness > 0.7f);  // a cliff: bare and hard
    }
    // Down onto the flat: soft.
    const auto down = march_terrain(t, {100.0, 50.0, 32.0}, {0, -1, 0}, 1000.0);
    GIANT_CHECK(down && std::fabs(down->distance - 50.0) < 0.05 && down->hardness < 0.35f);
    // Up: nothing; short of the cliff: nothing; off the tiles: nothing.
    GIANT_CHECK(!march_terrain(t, {100.0, 10.0, 32.0}, {0, 1, 0}, 1000.0));
    GIANT_CHECK(!march_terrain(t, {10.0, 10.0, 32.0}, {1, 0, 0}, 100.0));
    GIANT_CHECK(!march_terrain(t, {10.0, 10.0, 500.0}, {0, 0, 1}, 1000.0));
    // Under the ground: met at once.
    const auto under = march_terrain(t, {100.0, -5.0, 32.0}, {1, 0, 0}, 1000.0);
    GIANT_CHECK(under && under->distance == 0.0);
    // Just under it (rounding), heading down: met at once, not a step on.
    const auto just = march_terrain(t, {100.0, -0.03, 32.0}, {0.7071f, -0.7071f, 0}, 1000.0);
    GIANT_CHECK(just && just->distance < 0.1);
    // A narrow ridge 1 km off (one sample, 16 m across its foot, 50 m high): met from any start.
    {
        world::Terrain ridge;
        ridge.set_samples(8);
        for (int x = 0; x < 20; ++x) {
            world::Terrain::Heights h(64, 0.0f);
            if (x == 16)
                for (int j = 0; j < 8; ++j) h[static_cast<usize>(j * 8 + 4)] = 50.0f; // x = 1056 (from 1048, met at 10 m high near 1049.6)
            ridge.set({x, 0}, h);
        }
        int met = 0;
        for (int k = 0; k < 40; ++k) {
            const auto r = march_terrain(ridge, {k * 0.5, 10.0, 32.0}, {1, 0, 0}, 1500.0);
            if (r && std::fabs(r->distance + k * 0.5 - 1049.6) < 0.1) ++met;
        }
        GIANT_CHECK(met == 40);
    }

    // A concrete wall through the physics: hard, met first.
    Fixture g(true);
    const ai::CommandResult made = g.run("create_entity", {{"shape", "cube"}, {"position", {20.0, 2.0, 0.0}},
                                                          {"scale", {1.0, 4.0, 10.0}}, {"body", "fixed"},
                                                          {"surface", "concrete"}});
    GIANT_CHECK(made.ok);
    g.physics.flush(g.state.scene);
    const audio::RayCast cast = g.audio.ray_cast(g.state.scene, &g.physics);
    const audio::RayHit h = cast({0.0, 2.0, 0.0}, {1, 0, 0}, 1000.0);
    GIANT_CHECK(h.hit && std::fabs(h.distance - 19.5) < 0.05 && h.hardness == hardness_of(world::Surface::concrete));
    GIANT_CHECK(h.normal.x < -0.9f);
    GIANT_CHECK(!cast({0.0, 2.0, 0.0}, {-1, 0, 0}, 1000.0).hit);
}

GIANT_TEST("editor audio: a shot in the valley is heard late from its side, the cliff answering after it") {
    Fixture f;
    f.valley();
    f.state.camera.position = {50.0, 1.7, 32.0};
    f.state.camera.yaw_degrees = 0.0f; // looking -Z: +X on the right
    f.audio.update(f.state.camera, 0.0);
    ai::CommandResult r = f.run("play_sound", {{"at", {150.0, 1.7, 32.0}}, {"loudness", 100.0}, {"rays", 128}});
    GIANT_CHECK(r.ok);
    GIANT_CHECK(std::fabs(r.value["distance"].get<double>() - 100.0) < 1e-6);
    const Json taps = r.value["taps"]; // (r is reused below)
    GIANT_CHECK(taps.size() >= 2);
    GIANT_CHECK(std::fabs(taps[0]["delay"].get<double>() - 100.0 / 343.0) < 1e-6);
    GIANT_CHECK(taps[0]["direction"][0].get<double>() > 0.99);
    GIANT_CHECK(r.value["occluded"] == false);
    // The cliff (x 248) answers: 98 m out, 198 m back.
    bool cliff = false;
    for (usize k = 1; k < taps.size(); ++k) {
        const double d = taps[k]["delay"].get<double>();
        if (std::fabs(d - 296.0 / 343.0) < 0.06 && taps[k]["direction"][0].get<double>() > 0.7) cliff = true;
    }
    GIANT_CHECK(cliff);
    GIANT_CHECK(r.value["openness"].get<double>() > 0.2 && r.value["openness"].get<double>() < 0.9);
    GIANT_CHECK(f.audio.played() == 1);
    f.audio.update(f.state.camera, 0.25); // no speakers: rendered with the frames
    r = f.run("get_audio");
    GIANT_CHECK(r.ok && r.value["played"] == 1 && r.value["frames"].get<u64>() == audio::k_sample_rate / 4);
    GIANT_CHECK(r.value["voices"].get<u32>() == 1); // still to be heard
    GIANT_CHECK(r.value["heard"]["taps"].size() == taps.size());

    // High over the cliff top: seen. Beyond its edge, low: the direct way through rock, muffled.
    r = f.run("play_sound", {{"at", {300.0, 600.0, 32.0}}, {"rays", 0}});
    GIANT_CHECK(r.ok && r.value["occluded"] == false && r.value["taps"].size() == 1);
    r = f.run("play_sound", {{"at", {300.0, 320.0, 32.0}}, {"rays", 0}});
    GIANT_CHECK(r.ok && r.value["occluded"] == true);
    GIANT_CHECK(r.value["taps"][0]["lowpass"].get<double>() <= 900.0);
}

GIANT_TEST("editor audio: the player's capsule round the listener neither muffles nor swallows the echoes") {
    Fixture f(true);
    f.valley();
    f.state.camera.position = {50.0, 1.65, 32.0};
    f.physics.world().add_character({.position = {50.0, 0.0, 32.0}}); // the eyes inside it
    f.physics.flush(f.state.scene);
    ai::CommandResult r = f.run("play_sound", {{"at", {100.0, 1.65, 32.0}}, {"rays", 0}});
    GIANT_CHECK(r.ok && r.value["occluded"] == false);
    // A shot made at the eyes: its rays leave the capsule and meet the valley.
    r = f.run("play_sound", {{"at", {50.0, 1.6, 32.0}}, {"rays", 64}});
    GIANT_CHECK(r.ok && r.value["openness"].get<double>() > 0.2 && r.value["mean_free_path"].get<double>() > 1.0);
}

GIANT_TEST("editor audio: heard from the right in the right ear, as the camera turns") {
    Fixture f;
    f.state.camera.position = {0.0, 1.7, 0.0};
    const auto ears = [&](float yaw) {
        f.state.camera.yaw_degrees = yaw;
        const std::string path = (std::filesystem::temp_directory_path() /
                                  ("giant_audio_pan_" + std::to_string(std::random_device{}()) + ".wav")).string();
        const ai::CommandResult r = f.run("record_audio", {{"at", {20.0, 1.7, 0.0}}, {"seconds", 0.3}, {"path", path},
                                                           {"rays", 0}, {"loudness", 20.0}});
        GIANT_CHECK(r.ok);
        const std::optional<audio::Sound> mono = audio::load_wav(path); // (read back only to see it is there)
        GIANT_CHECK(mono.has_value());
        std::filesystem::remove(path);
        const AudioState::Recording rec =
            f.audio.record(f.state.scene, nullptr, *f.audio.find("gunshot"), {20.0, 1.7, 0.0}, 20.0f, {}, 0.3);
        double l = 0, rr = 0;
        for (usize k = 0; k + 1 < rec.frames.size(); k += 2) {
            l += rec.frames[k] * rec.frames[k];
            rr += rec.frames[k + 1] * rec.frames[k + 1];
        }
        return std::pair{l, rr};
    };
    const auto [l0, r0] = ears(0.0f);    // looking -Z: +X is right
    GIANT_CHECK(r0 > l0 * 100.0);
    const auto [l1, r1] = ears(180.0f);  // looking +Z: +X is left
    GIANT_CHECK(l1 > r1 * 100.0);
    const auto [l2, r2] = ears(90.0f);   // looking -X, at it: both alike
    GIANT_CHECK(std::fabs(l2 - r2) < 0.05 * (l2 + r2));
}

GIANT_TEST("editor audio: record_audio writes what arrives when; load_sound reads it back; bad names refused") {
    Fixture f;
    f.valley();
    f.state.camera.position = {50.0, 1.7, 32.0};
    f.audio.update(f.state.camera, 0.0);
    const std::string path =
        (std::filesystem::temp_directory_path() / ("giant_audio_test_" + std::to_string(std::random_device{}()) + ".wav")).string();
    ai::CommandResult r = f.run("record_audio", {{"at", {150.0, 1.7, 32.0}}, {"loudness", 100.0}, {"seconds", 2.0},
                                                 {"path", path}});
    GIANT_CHECK(r.ok);
    GIANT_CHECK(std::fabs(r.value["first_heard"].get<double>() - 100.0 / 343.0) < 0.003);
    GIANT_CHECK(r.value["peak"].get<double>() > 0.05 && r.value["peak"].get<double>() <= 1.0);
    GIANT_CHECK(std::filesystem::file_size(path) == 44 + 2 * 2 * 2 * audio::k_sample_rate);
    // Not on the speakers.
    GIANT_CHECK(f.audio.played() == 0);

    r = f.run("load_sound", {{"name", "shot_in_valley"}, {"path", path}});
    GIANT_CHECK(r.ok && std::fabs(r.value["seconds"].get<double>() - 2.0) < 1e-6);
    // (The same file by its name again is there; another file's is not taken for it.)
    GIANT_CHECK(f.run("load_sound", {{"name", "shot_in_valley"}, {"path", path}}).ok);
    GIANT_CHECK(!f.run("load_sound", {{"name", "shot_in_valley"}, {"path", path + ".other"}}).ok);
    // (A world's sound takes its name over from another world's, and gives it back; not one made here.)
    const std::string copy = path + ".copy.wav";
    std::error_code copied;
    std::filesystem::copy_file(path, copy, std::filesystem::copy_options::overwrite_existing, copied);
    const auto first = f.audio.find("shot_in_valley");
    GIANT_CHECK(f.audio.load_in_place("shot_in_valley", copy).empty() && f.audio.find("shot_in_valley") != first && f.audio.loaded_from("shot_in_valley", copy));
    GIANT_CHECK(!f.audio.load_in_place("shot_in_valley", path + ".missing").empty() && f.audio.loaded_from("shot_in_valley", copy));
    GIANT_CHECK(f.audio.load_in_place("shot_in_valley", path).empty() && f.audio.find("shot_in_valley") == first);
    GIANT_CHECK(!f.audio.load_in_place("thud", path).empty());
    // Recorded again under the same name: read again.
    std::filesystem::last_write_time(path_from_utf8(copy), std::filesystem::last_write_time(path_from_utf8(copy)) + std::chrono::seconds(5));
    GIANT_CHECK(f.audio.load_in_place("shot_in_valley", copy).empty());
    const auto again = f.audio.find("shot_in_valley");
    std::filesystem::last_write_time(path_from_utf8(copy), std::filesystem::last_write_time(path_from_utf8(copy)) + std::chrono::seconds(5));
    GIANT_CHECK(f.audio.load_in_place("shot_in_valley", copy).empty() && f.audio.find("shot_in_valley") != again);
    GIANT_CHECK(f.audio.load_in_place("shot_in_valley", path).empty());
    std::filesystem::remove(copy, copied);
    GIANT_CHECK(!f.run("load_sound", {{"name", "nothing"}, {"path", path + ".missing"}}).ok);
    r = f.run("get_audio");
    bool listed = false;
    for (const Json& n : r.value["sounds"]) listed = listed || n == "shot_in_valley";
    GIANT_CHECK(listed);
    GIANT_CHECK(r.value["device"] == "");
    GIANT_CHECK(f.run("play_sound", {{"sound", "shot_in_valley"}, {"at", {60.0, 1.7, 32.0}}}).ok);
    GIANT_CHECK(!f.run("play_sound", {{"sound", "no_such"}, {"at", {60.0, 1.7, 32.0}}}).ok);
    GIANT_CHECK(f.run("stop_sounds").ok);
    std::filesystem::remove(path);

    // No audio: refused.
    EditorState none;
    ai::CommandRegistry commands;
    register_audio_commands(commands, none);
    GIANT_CHECK(!commands.execute("get_audio", Json::object(), ai::ExecuteOptions{}).ok);
}

GIANT_TEST("editor audio: mute_sounds mutes the mixer and says so; with no audio it still keeps the setting") {
    Fixture f;
    ai::CommandResult r = f.run("mute_sounds");
    GIANT_CHECK(r.ok && r.value["muted"] == true && f.state.layout.muted() && f.audio.mixer().muted.load());
    r = f.run("get_audio");
    GIANT_CHECK(r.ok && r.value["muted"] == true && r.value.contains("gain"));
    r = f.run("mute_sounds", {{"on", false}});
    GIANT_CHECK(r.ok && r.value["muted"] == false && !f.state.layout.muted() && !f.audio.mixer().muted.load());
    // A run started muted (--muted) is let go by the command.
    f.state.layout.mute_for_run();
    r = f.run("mute_sounds", {{"on", false}});
    GIANT_CHECK(r.ok && !f.state.layout.muted());
    GIANT_CHECK(!f.run("mute_sounds", {{"on", "yes"}}).ok);
    GIANT_CHECK(!f.commands.can_undo()); // view state

    EditorState none;
    ai::CommandRegistry commands;
    register_audio_commands(commands, none);
    GIANT_CHECK(commands.execute("mute_sounds", Json::object(), ai::ExecuteOptions{}).ok && none.layout.muted());
}

namespace {

// A voice-like line, `seconds` long: a 140 Hz buzz swelling and fading as syllables do.
std::vector<float> voice_like(double seconds) {
    std::vector<float> samples(static_cast<usize>(seconds * audio::k_sample_rate));
    for (usize i = 0; i < samples.size(); ++i) {
        const double t = static_cast<double>(i) / audio::k_sample_rate;
        const double syllable = std::max(0.0, std::sin(2.0 * 3.14159265358979 * 3.0 * t));
        double buzz = 0.0;
        for (int h = 1; h <= 8; ++h) buzz += std::sin(2.0 * 3.14159265358979 * 140.0 * h * t) / h;
        samples[i] = static_cast<float>(0.15 * syllable * buzz);
    }
    return samples;
}

usize lipsync_files(const std::filesystem::path& dir) {
    usize n = 0;
    std::error_code ec;
    for (std::filesystem::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
        n += it->path().extension() == ".lipsync" ? 1u : 0u;
    }
    return n;
}

} // namespace

GIANT_TEST("editor audio: drop-in lip sync: baked once into the cache and read from it after; a .lipsync beside the sound wins") {
    const std::filesystem::path dir =
        std::filesystem::temp_directory_path() / ("giant_audio_lips_" + std::to_string(std::random_device{}()));
    std::filesystem::create_directories(dir);
    const std::filesystem::path cache = dir / "cache";
    const std::string wav = (dir / "line.wav").string();
    GIANT_CHECK(audio::save_wav(wav, voice_like(1.0), 1));
    const audio::LipSync expected = audio::bake_lipsync(*audio::load_wav(wav));
    // First load: baked on the worker, kept in the cache, nothing written beside the sound.
    {
        AudioState a(cache);
        GIANT_CHECK(a.load("line", wav).empty() && a.lips("line") == AudioState::Lips::baking && a.lipsync("line") == nullptr);
        a.finish_lip_bakes();
        GIANT_CHECK(a.lips("line") == AudioState::Lips::ready && a.lips_baked() == 1 && a.lips_cached() == 0);
        GIANT_CHECK(a.lipsync("line") != nullptr && *a.lipsync("line") == expected && a.lipsync("line")->lines.empty());
        GIANT_CHECK(lipsync_files(cache) == 1 && lipsync_files(dir) == 0);
        // Another name for the same file: read from the cache.
        GIANT_CHECK(a.load("again", wav).empty());
        a.finish_lip_bakes();
        GIANT_CHECK(a.lips_baked() == 1 && a.lips_cached() == 1 && *a.lipsync("again") == expected);
    }
    // A second run: read from the cache, not baked.
    {
        AudioState b(cache);
        GIANT_CHECK(b.load("line", wav).empty());
        b.finish_lip_bakes();
        GIANT_CHECK(b.lips_baked() == 0 && b.lips_cached() == 1 && b.lipsync("line") != nullptr && *b.lipsync("line") == expected);
    }
    // The file changed: baked again, its old entry gone.
    GIANT_CHECK(audio::save_wav(wav, voice_like(1.5), 1));
    {
        AudioState c(cache);
        GIANT_CHECK(c.load("line", wav).empty());
        c.finish_lip_bakes();
        GIANT_CHECK(c.lips_baked() == 1 && c.lips_cached() == 0 && lipsync_files(cache) == 1);
        GIANT_CHECK(c.lipsync("line") != nullptr && std::fabs(c.lipsync("line")->seconds() - 1.5) < 0.02);
    }
    // Another take of the same length and the same time written (a size and a time can match):
    // its bytes differ, so baked again.
    {
        std::error_code ec;
        const auto when = std::filesystem::last_write_time(wav, ec);
        std::vector<float> take = voice_like(1.5);
        for (float& x : take) x *= 0.5f;
        GIANT_CHECK(audio::save_wav(wav, take, 1) && !ec);
        std::filesystem::last_write_time(wav, when, ec);
        GIANT_CHECK(!ec);
        AudioState h(cache);
        GIANT_CHECK(h.load("line", wav).empty());
        h.finish_lip_bakes();
        GIANT_CHECK(h.lips_baked() == 1 && h.lips_cached() == 0 && lipsync_files(cache) == 1);
    }
    // A temp file an editor stopped mid-write left (over an hour old) goes with the next bake;
    // a fresh one (being written now) stays.
    {
        std::ofstream(cache / "left.lipsync.0123.tmp") << "half";
        std::ofstream(cache / "fresh.lipsync.4567.tmp") << "half";
        std::error_code ec;
        std::filesystem::last_write_time(cache / "left.lipsync.0123.tmp",
                                         std::filesystem::file_time_type::clock::now() - std::chrono::hours(2), ec);
        GIANT_CHECK(!ec);
        GIANT_CHECK(audio::save_wav(wav, voice_like(1.0), 1));
        AudioState k(cache);
        GIANT_CHECK(k.load("line", wav).empty());
        k.finish_lip_bakes();
        GIANT_CHECK(k.lips_baked() == 1 && !std::filesystem::exists(cache / "left.lipsync.0123.tmp") &&
                    std::filesystem::exists(cache / "fresh.lipsync.4567.tmp"));
    }
    // Turned off: none.
    {
        AudioState d(cache);
        GIANT_CHECK(d.load("line", wav, false).empty() && d.lips("line") == AudioState::Lips::none);
        d.finish_lip_bakes();
        GIANT_CHECK(d.lips("line") == AudioState::Lips::none && d.lips_baked() == 0 && d.lips_cached() == 0);
    }
    // A .lipsync beside it (a manual bake, with subtitles) wins: taken at once, nothing baked.
    {
        audio::LipSync beside = audio::bake_lipsync(*audio::load_wav(wav), "Open the gate.", "Guard");
        std::ofstream(audio::lipsync_path_for(wav), std::ios::binary) << audio::save_lipsync(beside);
        AudioState e(cache);
        GIANT_CHECK(e.load("line", wav).empty() && e.lips("line") == AudioState::Lips::ready);
        e.finish_lip_bakes();
        GIANT_CHECK(e.lips_baked() == 0 && e.lips_cached() == 0 && e.lipsync("line") != nullptr &&
                    e.lipsync("line")->lines.size() == 1 && e.lipsync("line")->speaker == "Guard");
    }
    std::filesystem::remove(audio::lipsync_path_for(wav));
    // A lip sync set while the bake is under way (bake_lip_sync's) stays; the bake is dropped.
    {
        AudioState g;
        g.hold_lip_bakes(true);
        GIANT_CHECK(g.load("line", wav).empty() && g.lips("line") == AudioState::Lips::baking);
        auto manual = std::make_shared<const audio::LipSync>(audio::bake_lipsync(*audio::load_wav(wav), "Halt.", "Guard"));
        g.set_lipsync("line", manual);
        g.hold_lip_bakes(false);
        g.finish_lip_bakes();
        GIANT_CHECK(g.lipsync("line") == manual && g.lips_baked() == 0 && g.lips("line") == AudioState::Lips::ready);
    }
    // Through the commands: load_sound and get_audio say how it stands.
    {
        Fixture f;
        ai::CommandResult r = f.run("load_sound", {{"name", "line"}, {"path", wav}});
        GIANT_CHECK(r.ok && r.value["lip_sync"] == "baking");
        f.audio.finish_lip_bakes();
        r = f.run("get_audio");
        GIANT_CHECK(r.ok && r.value["lip_sync"]["line"] == "ready" && r.value["lip_sync_baked"] == 1 && !r.value["lip_sync"].contains("tone"));
        r = f.run("load_sound", {{"name", "quiet"}, {"path", wav}, {"auto_lips", false}});
        GIANT_CHECK(r.ok && r.value["lip_sync"] == "none");
    }
    std::error_code ignored;
    std::filesystem::remove_all(dir, ignored);
}

GIANT_TEST("editor audio: a rifle shot past the camera cracks before its report; a pistol's only bangs; hits knock") {
    Fixture f(true);
    f.state.camera.position = {300.0, 1.7, 20.0};
    register_physics_commands(f.commands, f.state);
    connect_sounds(f.state);
    // Fired along +x from the origin, passing 20 m off the camera 300 m down range.
    ai::CommandResult r = f.run("fire", {{"origin", {0.0, 1.7, 0.0}}, {"direction", {1.0, 0.0, 0.0}}, {"resolve", true}});
    GIANT_CHECK(r.ok && r.value.contains("heard"));
    const Json& heard = r.value["heard"];
    GIANT_CHECK(heard["crack"]["heard"] == true);
    const double report = heard["report"]["taps"][0]["delay"].get<double>();
    GIANT_CHECK(std::fabs(report - std::hypot(300.0, 20.0) / audio::k_speed_of_sound) < 1e-6);
    GIANT_CHECK(heard["crack"]["delay"].get<double>() < report - 0.3);
    GIANT_CHECK(heard["crack"]["direction"][2].get<double>() < -0.5); // from the flight's side
    GIANT_CHECK(std::fabs(heard["report_loudness"].get<double>() - 100.0) < 3.0);
    GIANT_CHECK(f.audio.shots() == 1);
    // A subsonic pistol round (300 m/s): the bang, no crack.
    r = f.run("fire", {{"origin", {0.0, 1.7, 0.0}}, {"direction", {1.0, 0.0, 0.0}}, {"speed", 300.0}, {"resolve", true}});
    GIANT_CHECK(r.ok && r.value["heard"]["crack"]["heard"] == false);
    GIANT_CHECK(r.value["heard"]["report_loudness"].get<double>() < 50.0);
    // A wall in the way at 50 m: the flight is cut there, so no crack reaches the camera at 300 m.
    GIANT_CHECK(f.run("create_entity", {{"shape", "cube"}, {"position", {50.0, 2.0, 0.0}}, {"scale", {1.0, 4.0, 4.0}},
                                       {"body", "fixed"}, {"surface", "concrete"}}).ok);
    r = f.run("fire", {{"origin", {0.0, 1.7, 0.0}}, {"direction", {1.0, 0.0, 0.0}}, {"resolve", true}});
    GIANT_CHECK(r.ok && r.value["heard"]["crack"]["heard"] == false);
    GIANT_CHECK(std::fabs(r.value["heard"]["range"].get<double>() - 49.5) < 0.1);
    // Simulating, its hit on the wall knocks (heard).
    GIANT_CHECK(f.run("simulate", {{"on", true}}).ok);
    const u64 before = f.audio.impacts();
    r = f.run("fire", {{"origin", {0.0, 1.7, 0.0}}, {"direction", {1.0, 0.0, 0.0}}, {"resolve", true}});
    GIANT_CHECK(r.ok && r.value["hits"].size() >= 1);
    GIANT_CHECK(f.audio.impacts() > before);
    r = f.run("get_audio");
    GIANT_CHECK(r.value["shots"] == 4 && r.value["impacts"].get<u64>() >= 1);
    // Flying (not resolved): a wall made this frame at 30 m is met by the aim, so the flight ends there.
    GIANT_CHECK(f.run("create_entity", {{"shape", "cube"}, {"position", {30.0, 2.0, 5.0}}, {"scale", {1.0, 4.0, 4.0}},
                                       {"body", "fixed"}, {"surface", "concrete"}}).ok);
    r = f.run("fire", {{"origin", {0.0, 1.7, 5.0}}, {"direction", {1.0, 0.0, 0.0}}});
    GIANT_CHECK(r.ok && std::fabs(r.value["heard"]["range"].get<double>() - 29.5) < 0.1);
    GIANT_CHECK(r.value["heard"]["crack"]["heard"] == false);
}

GIANT_TEST("editor audio: a resolved shot through a thin board still cracks past the camera") {
    Fixture f(true);
    f.state.camera.position = {300.0, 1.7, 20.0};
    register_physics_commands(f.commands, f.state);
    connect_sounds(f.state);
    // A 2 cm wooden board at 50 m: a rifle round goes through it, and on past the camera.
    GIANT_CHECK(f.run("create_entity", {{"shape", "cube"}, {"position", {50.0, 2.0, 0.0}}, {"scale", {0.02, 4.0, 4.0}},
                                       {"body", "fixed"}, {"surface", "wood"}}).ok);
    const ai::CommandResult r =
        f.run("fire", {{"origin", {0.0, 1.7, 0.0}}, {"direction", {1.0, 0.0, 0.0}}, {"resolve", true}});
    GIANT_CHECK(r.ok && r.value["hits"].size() >= 1);
    GIANT_CHECK(r.value["hits"][0]["outcome"] == "passed");
    GIANT_CHECK(r.value["heard"]["crack"]["heard"] == true);
    GIANT_CHECK(r.value["heard"]["range"].get<double>() > 300.0);
}

GIANT_TEST("editor audio: knocks and full shots are bounded a frame; a knock past 1 km is not made") {
    Fixture f;
    f.valley();
    f.state.camera.position = {60.0, 1.7, 0.0};
    f.audio.update(f.state.camera, 0.0);
    for (u32 k = 0; k < 20; ++k) f.audio.impact(f.state.scene, nullptr, {40.0, 0.0, 0.0}, 100.0f);
    GIANT_CHECK(f.audio.impacts() == AudioState::k_max_impacts);
    f.audio.update(f.state.camera, 1.0 / 60.0); // the next frame
    f.audio.impact(f.state.scene, nullptr, {40.0, 0.0, 0.0}, 100.0f);
    GIANT_CHECK(f.audio.impacts() == AudioState::k_max_impacts + 1);
    f.audio.impact(f.state.scene, nullptr, {2000.0, 0.0, 0.0}, 100.0f);
    GIANT_CHECK(f.audio.impacts() == AudioState::k_max_impacts + 1);
    // Shots: the first k_full_shots traced in full (echoes), the rest with the direct way only.
    f.audio.update(f.state.camera, 1.0 / 60.0);
    for (u32 k = 0; k < AudioState::k_full_shots + 2; ++k) {
        const AudioState::ShotHeard h =
            f.audio.shot(f.state.scene, nullptr, {0.0, 1.7, 0.0}, {300.0f, 0.0f, 0.0f}, 0.008f, 0.0f, 100.0);
        if (k < AudioState::k_full_shots) GIANT_CHECK(h.report.casts > 8);
        else GIANT_CHECK(h.report.casts <= 1 && h.report.taps.size() == 1);
    }
}

GIANT_TEST("editor audio: snow and fog take the highs sooner; snow on the ground deadens its echo") {
    Fixture f;
    f.valley();
    world::Weather w;
    GIANT_CHECK(f.audio.air() == 1.0f);
    w.fog_density = 1.0f;
    w.precipitation = 1.0f;
    w.temperature = -10.0f; // snow
    f.audio.set_weather(&w, world::Ground{0.0f, 1.0f});
    GIANT_CHECK(f.audio.air() > 3.5f && f.audio.snow_cover() == 1.0f);
    const audio::RayHit snowy = f.audio.ray_cast(f.state.scene, nullptr)({100.0, 50.0, 32.0}, {0, -1, 0}, 100.0);
    GIANT_CHECK(snowy.hit && snowy.hardness < 0.1f);
    f.state.camera.position = {50.0, 1.7, 32.0};
    ai::CommandResult r = f.run("play_sound", {{"at", {230.0, 1.7, 32.0}}, {"rays", 0}});
    const double dull = r.value["taps"][0]["lowpass"].get<double>();
    f.audio.set_weather(nullptr, world::Ground{});
    r = f.run("play_sound", {{"at", {230.0, 1.7, 32.0}}, {"rays", 0}});
    GIANT_CHECK(r.value["taps"][0]["lowpass"].get<double>() > dull * 2.0);
    GIANT_CHECK(f.run("get_audio").value["air"] == 1.0);
}

GIANT_TEST("editor audio: rain and wind are heard with the weather; under cover the roof drums and the wind is fainter") {
    Fixture f;
    world::Weather w;
    w.precipitation = 0.0f;
    f.audio.set_weather(&w, world::Ground{}, Vec3{1.0f, 0.0f, 0.0f});
    AudioState::WeatherHeard h = f.audio.weather_heard();
    GIANT_CHECK(h.rain == 0.0f && h.roof == 0.0f && h.wind == 0.0f); // dry, a breath of wind: silent
    w.precipitation = 0.25f;
    w.temperature = 12.0f;
    f.audio.set_weather(&w, world::Ground{}, Vec3{0.0f, 0.0f, 10.0f});
    const AudioState::WeatherHeard light = f.audio.weather_heard();
    w.precipitation = 1.0f;
    f.audio.set_weather(&w, world::Ground{}, Vec3{0.0f, 0.0f, 25.0f});
    const AudioState::WeatherHeard heavy = f.audio.weather_heard();
    GIANT_CHECK(light.rain > 0.2f && heavy.rain > light.rain * 1.5f && heavy.rain <= 0.5f);
    GIANT_CHECK(light.roof == 0.0f && heavy.roof == 0.0f); // open sky: no roof
    GIANT_CHECK(light.wind > 0.1f && heavy.wind > light.wind * 1.5f && heavy.wind <= 0.45f);
    // Under a roof: the open rain a quarter, the roof heard, the wind less.
    f.audio.set_weather(&w, world::Ground{}, Vec3{0.0f, 0.0f, 25.0f}, 1.0f);
    const AudioState::WeatherHeard indoors = f.audio.weather_heard();
    GIANT_CHECK(indoors.rain < heavy.rain * 0.3f && indoors.roof > 0.4f && indoors.wind < heavy.wind * 0.2f);
    // Under a cliff high overhead: sheltered the same, no drumming.
    f.audio.set_weather(&w, world::Ground{}, Vec3{0.0f, 0.0f, 25.0f}, 1.0f, 0.0f);
    GIANT_CHECK(f.audio.weather_heard().roof == 0.0f && f.audio.weather_heard().rain == indoors.rain);
    // Up through the clouds: the rain fades out by their base (it falls from there), the wind
    // thins with the air and is gone in space; back on the ground both are as they were.
    w.ground_level = 100.0f;
    w.cloud_base = 1000.0f;
    const auto on_ground = f.state.camera;
    const auto at_height = [&](double y) {
        f.state.camera.position.y = y;
        f.audio.update(f.state.camera, 0.0);
        f.audio.set_weather(&w, world::Ground{}, Vec3{0.0f, 0.0f, 25.0f});
        return f.audio.weather_heard();
    };
    GIANT_CHECK(at_height(100.0 + 800.0).rain == heavy.rain);
    const float in_base = at_height(100.0 + 925.0).rain;
    GIANT_CHECK(in_base > heavy.rain * 0.6f && in_base < heavy.rain * 0.8f);
    GIANT_CHECK(at_height(100.0 + 1000.0).rain == 0.0f && at_height(20000.0).rain == 0.0f);
    GIANT_CHECK(at_height(5600.0).wind < heavy.wind * 0.55f && at_height(5600.0).wind > heavy.wind * 0.45f);
    GIANT_CHECK(at_height(150000.0).wind < 1e-6f);
    f.state.camera = on_ground;
    f.audio.update(f.state.camera, 0.0);
    w.ground_level = 0.0f;
    // Snow falls silent (the wind still blows); bad numbers are no sound.
    w.temperature = -10.0f;
    f.audio.set_weather(&w, world::Ground{}, Vec3{0.0f, 0.0f, 25.0f});
    GIANT_CHECK(f.audio.weather_heard().rain == 0.0f && f.audio.weather_heard().wind > 0.4f);
    const float nan = std::numeric_limits<float>::quiet_NaN();
    w.precipitation = nan;
    f.audio.set_weather(&w, world::Ground{}, Vec3{nan, 0.0f, nan}, nan);
    h = f.audio.weather_heard();
    GIANT_CHECK(h.rain == 0.0f && h.roof == 0.0f && h.wind == 0.0f);
    // No weather: nothing, and get_audio says so.
    w = {};
    w.precipitation = 1.0f;
    w.temperature = 12.0f;
    f.audio.set_weather(&w, world::Ground{}, Vec3{0.0f, 0.0f, 25.0f});
    GIANT_CHECK(f.run("get_audio").value["rain_heard"].get<double>() > 0.45);
    f.audio.set_weather(nullptr, world::Ground{}, Vec3{0.0f, 0.0f, 25.0f});
    const ai::CommandResult r = f.run("get_audio");
    GIANT_CHECK(r.value["rain_heard"] == 0.0 && r.value["wind_heard"] == 0.0 && r.value["roof_heard"] == 0.0);
}

GIANT_TEST("editor audio: an open door lets the rain in; a porch hears it as outside, with its roof") {
    Fixture f;
    world::Weather w;
    w.precipitation = 1.0f;
    w.temperature = 12.0f;
    const Vec3 wind{0.0f, 0.0f, 12.0f};
    f.audio.set_weather(&w, world::Ground{}, wind);
    const AudioState::WeatherHeard open = f.audio.weather_heard();
    f.audio.set_weather(&w, world::Ground{}, wind, 1.0f, 1.0f, 0.0f);
    const AudioState::WeatherHeard shut = f.audio.weather_heard();
    f.audio.set_weather(&w, world::Ground{}, wind, 1.0f, 1.0f, 1.0f / 16.0f); // one way of sixteen: a door
    const AudioState::WeatherHeard door = f.audio.weather_heard();
    f.audio.set_weather(&w, world::Ground{}, wind, 1.0f, 1.0f, 1.0f); // a roof on posts
    const AudioState::WeatherHeard porch = f.audio.weather_heard();
    GIANT_CHECK(door.rain > shut.rain * 1.5f && door.rain < open.rain * 0.7f);
    GIANT_CHECK(door.wind > shut.wind && door.wind < open.wind);
    GIANT_CHECK(porch.rain == open.rain && porch.wind == open.wind);
    GIANT_CHECK(porch.roof == shut.roof && door.roof == shut.roof && shut.roof > 0.4f);

    // The shelter found by rays: a room 8 m square with a 3 m ceiling and a door in its east wall.
    const auto room = [](bool door_open) {
        return [door_open](const DVec3& from, const Vec3& d, double reach) -> std::optional<double> {
            const bool inside = std::fabs(from.x) < 4.0 && std::fabs(from.z) < 4.0;
            if (d.y > 0.5f) { // up: the ceiling over the room only
                if (!inside || from.y > 3.0) return std::nullopt;
                return 3.0 - from.y;
            }
            if (!inside) return std::nullopt;
            // Level: the nearest wall, but for the doorway (east wall, z within 0.6 m of the middle).
            double best = reach + 1.0;
            if (d.x > 1e-6f) {
                const double t = (4.0 - from.x) / d.x;
                const double z = from.z + d.z * t;
                if (!(door_open && std::fabs(z) < 0.6)) best = std::min(best, t);
            }
            if (d.x < -1e-6f) best = std::min(best, (-4.0 - from.x) / d.x);
            if (d.z > 1e-6f) best = std::min(best, (4.0 - from.z) / d.z);
            if (d.z < -1e-6f) best = std::min(best, (-4.0 - from.z) / d.z);
            if (best > reach) return std::nullopt;
            return best;
        };
    };
    u32 casts = 0;
    const auto counted = [&](bool door_open) {
        return [&casts, r = room(door_open)](const DVec3& from, const Vec3& d, double reach) {
            ++casts;
            return r(from, d, reach);
        };
    };
    WeatherShelter shelter;
    // Stood 2.5 m inside the door: all under the roof, near overhead; the ways are owed, a few a call.
    const DVec3 by_door{1.5, 1.7, 0.0};
    WeatherShelter::Found found = shelter.update(counted(true), by_door, 100.0);
    GIANT_CHECK(casts <= 5 + 2 * WeatherShelter::k_catch_up); // never all at once (rule 9)
    GIANT_CHECK(found.cover > 0.99f && found.roof_near > 0.99f);
    for (int i = 0; i < 4; ++i) found = shelter.update(counted(true), by_door, 100.0);
    std::printf("    by an open door: cover %.2f roof %.2f open %.3f\n", found.cover, found.roof_near, found.open);
    GIANT_CHECK(found.open >= 1.0f / 16.0f - 1e-4f && found.open <= 4.0f / 16.0f + 1e-4f);
    // Caught up: two ways a call.
    casts = 0;
    shelter.update(counted(true), by_door, 0.016);
    GIANT_CHECK(casts <= 5 + 4);
    // From across the room (5.5 m off, the door 12 degrees wide: between two ways of one sweep) the
    // turning sweeps still meet it.
    WeatherShelter across;
    float most = 0.0f;
    for (int i = 0; i < 40; ++i) most = std::max(most, across.update(counted(true), {-1.5, 1.7, 0.0}, 100.0).open);
    GIANT_CHECK(most >= 1.0f / 16.0f - 1e-4f);
    // The door shut: after every way has been looked along again, none is open.
    for (int i = 0; i < 16; ++i) found = shelter.update(counted(false), by_door, 1.0);
    GIANT_CHECK(found.open < 0.01f && found.cover > 0.99f);
    // Outside: no cover, all open, and only the casts up.
    casts = 0;
    for (int i = 0; i < 16; ++i) found = shelter.update(counted(true), {30.0, 1.7, 0.0}, 1.0);
    GIANT_CHECK(found.cover < 0.01f && found.open > 0.99f && casts == 16 * 5);
    // A long tunnel (roof over its far end too) is not open.
    WeatherShelter in_tunnel;
    const auto tunnel = [](const DVec3&, const Vec3& d, double) -> std::optional<double> {
        if (d.y > 0.5f) return 4.0; // roofed everywhere
        return std::nullopt;        // nothing level within reach
    };
    for (int i = 0; i < 8; ++i) found = in_tunnel.update(tunnel, {0.0, 1.7, 0.0}, 100.0);
    GIANT_CHECK(found.open < 0.01f);
    // A porch facing a house 10 m across the street: the ways that meet that house are open
    // (the sky is over the street before it), the ways into the porch's own back wall are not.
    WeatherShelter on_porch;
    const auto porch_rays = [](const DVec3& from, const Vec3& d, double reach) -> std::optional<double> {
        if (d.y > 0.5f) return std::fabs(from.x) < 3.0 && std::fabs(from.z) < 3.0 ? std::optional<double>(2.5 - 1.7) : std::nullopt;
        std::optional<double> best;
        const auto wall = [&](double t) {
            if (t > 0.0 && t <= reach && (!best || t < *best)) best = t;
        };
        if (d.x < -1e-6f) wall((-1.0 - from.x) / d.x); // its back wall, 1 m behind
        if (d.x > 1e-6f) wall((10.0 - from.x) / d.x);   // the house across
        return best;
    };
    for (int i = 0; i < 8; ++i) found = on_porch.update(porch_rays, {0.0, 1.7, 0.0}, 100.0);
    std::printf("    on a porch facing a house: open %.2f\n", found.open);
    GIANT_CHECK(found.open > 0.4f && found.open < 0.6f);
}

GIANT_TEST("editor audio: thunder follows each strike, late by its distance, a roll from afar, none past 20 km") {
    Fixture f;
    world::Weather w;
    f.audio.set_weather(&w, world::Ground{}); // dry air
    GIANT_CHECK(f.audio.find("thunder").has_value());
    world::StormCell cell;
    cell.x = 3430.0;
    cell.flash = 1.0f;
    cell.flash_at = {0.0f, 0.0f, 0.0f};
    cell.strike = 1001;
    const std::span<const world::StormCell> one(&cell, 1);
    const std::span<const world::StormCell> none_lit;
    // Seen: it waits (no voice held) until its sound is half a second off, 10 s after the flash.
    GIANT_CHECK(f.audio.thunder(one, 0.0) == 0 && f.audio.thunders_waiting() == 1 && f.audio.thunders() == 0);
    cell.flash = 0.4f; // (the same strike while it still glows: not met again)
    double waited = 0.0;
    u32 played = 0;
    while (played == 0 && waited < 20.0) {
        played = f.audio.thunder(one, 0.1);
        waited += 0.1;
    }
    const AudioState::ThunderHeard near_one = f.audio.last_thunder();
    std::printf("    3.4 km: given to the mixer after %.1f s, late %.2f s, gain %.3f, lowpass %.0f Hz\n", waited, near_one.delay,
                near_one.gain, near_one.lowpass);
    GIANT_CHECK(played == 1 && waited > 9.3 && waited < 9.8); // half a second before it is heard
    GIANT_CHECK(std::fabs(near_one.delay - 10.0) < 0.05 && std::fabs(near_one.distance - 3430.0) < 1.0);
    GIANT_CHECK(near_one.gain > 0.1f && near_one.gain < 0.4f);
    GIANT_CHECK(f.audio.thunders() == 1 && f.audio.thunders_waiting() == 0);
    const auto hear = [&](float sheltered = 0.0f) {
        u32 n = f.audio.thunder(one, 0.0, sheltered);
        for (int i = 0; i < 700 && n == 0; ++i) n = f.audio.thunder(none_lit, 0.1, sheltered);
        return n;
    };
    // The next one, in the cloud 3 km up overhead: seconds late, no blow.
    cell.strike = 1003;
    cell.x = 0.0;
    cell.flash_at = {0.0f, 3000.0f, 0.0f};
    GIANT_CHECK(hear() == 1);
    const AudioState::ThunderHeard overhead = f.audio.last_thunder();
    GIANT_CHECK(overhead.delay > 8.0 && overhead.gain < 0.3f);
    // One that comes down to the ground 300 m off: a blow at once, its crack kept.
    cell.strike = 1005;
    cell.x = 300.0;
    cell.to_ground = true;
    cell.ground_strike = cell.strike;
    cell.ground_at = cell.flash_at;
    cell.ground_flash = cell.flash;
    // (Heard from the nearest of its path, world::nearest_of_strike: the bolt that is drawn,
    // its foot up to 260 m aside of the 300.)
    GIANT_CHECK(hear() == 1);
    const AudioState::ThunderHeard close = f.audio.last_thunder();
    const DVec3 nearest = world::nearest_of_strike(cell, DVec3{});
    GIANT_CHECK(std::fabs(close.distance - std::max(length(nearest), 1.0)) < 1.0 && close.distance < 600.0);
    GIANT_CHECK(close.gain > 0.75f && close.gain <= 0.9f && close.delay < 1.8 && close.lowpass > near_one.lowpass);
    // Under a roof: fainter and duller.
    cell.strike = 1007;
    GIANT_CHECK(hear(1.0f) == 1);
    GIANT_CHECK(f.audio.last_thunder().gain < close.gain * 0.6f && f.audio.last_thunder().lowpass <= 900.0f);
    // Far: fainter and duller, most of a minute late; in rain duller still.
    cell.strike = 1009;
    cell.x = 15000.0;
    GIANT_CHECK(hear() == 1);
    const AudioState::ThunderHeard far_one = f.audio.last_thunder();
    GIANT_CHECK(far_one.gain < near_one.gain && far_one.gain > 0.02f && far_one.lowpass < near_one.lowpass && far_one.delay > 43.0);
    w.precipitation = 1.0f;
    w.temperature = 12.0f;
    f.audio.set_weather(&w, world::Ground{});
    cell.strike = 1011;
    GIANT_CHECK(hear() == 1 && f.audio.last_thunder().lowpass < far_one.lowpass);
    // Past 20 km: silent, and not asked for again.
    cell.strike = 1013;
    cell.x = 25000.0;
    const u64 heard = f.audio.thunders();
    GIANT_CHECK(hear() == 0 && f.audio.thunders() == heard && f.audio.thunders_waiting() == 0);
    // A flood (the clock set forward: new strikes every call): two met a call, eight wait at
    // most, the nearest kept; the mixer is given no more than those.
    for (int call = 0; call < 40; ++call) {
        std::array<world::StormCell, 12> many{};
        for (usize i = 0; i < many.size(); ++i) {
            many[i].x = 2000.0 + 1000.0 * static_cast<double>((static_cast<usize>(call) * 7 + i * 5) % 17);
            many[i].strike = 5001 + 2 * (static_cast<u64>(call) * 12 + i);
            many[i].flash = 1.0f;
        }
        f.audio.thunder(many, 0.0);
        GIANT_CHECK(f.audio.thunders_waiting() <= AudioState::k_max_thunders);
    }
    GIANT_CHECK(f.audio.thunders_waiting() == AudioState::k_max_thunders && f.audio.thunders() == heard);
    u32 arrived = 0;
    for (int i = 0; i < 700; ++i) arrived += f.audio.thunder(none_lit, 0.1);
    GIANT_CHECK(arrived == AudioState::k_max_thunders && f.audio.thunders_waiting() == 0);
    // No strike, bad numbers: nothing. get_audio counts them.
    world::StormCell none;
    GIANT_CHECK(f.audio.thunder(std::span<const world::StormCell>(&none, 1), 0.1) == 0);
    none.strike = 77;
    none.x = std::numeric_limits<double>::quiet_NaN();
    GIANT_CHECK(f.audio.thunder(std::span<const world::StormCell>(&none, 1), std::numeric_limits<double>::quiet_NaN()) == 0);
    GIANT_CHECK(f.audio.thunders_waiting() == 0);
    const ai::CommandResult r = f.run("get_audio");
    GIANT_CHECK(r.value["thunders"].get<u64>() == f.audio.thunders());
    GIANT_CHECK(r.value["thunders_waiting"].get<u64>() == 0);
}

GIANT_TEST("editor audio: a real storm overhead thunders without holding the mixer's voices") {
    // Three minutes under the thunderheads' nearest storm at full strength, 60 frames a second.
    Fixture f;
    world::Weather w = *world::weather_preset("thunderheads");
    w.storms = 1.0f;
    f.audio.set_weather(&w, world::Ground{});
    std::array<world::StormCell, world::k_storm_cells> cells{};
    std::size_t n = world::storm_cells(w, 0.0, 0.0, {}, 1000.0, cells);
    GIANT_CHECK(n > 0);
    const DVec3 under{cells[0].x, 1.7, cells[0].z};
    EditorCamera camera;
    camera.position = under;
    f.audio.update(camera, 0.0);
    u32 waiting_most = 0;
    u64 voices_most = 0;
    double nearest = 1e9;
    for (int frame = 0; frame < 10800; ++frame) {
        n = world::storm_cells(w, under.x, under.z, {}, 1000.0 + frame / 60.0, cells);
        if (f.audio.thunder(std::span<const world::StormCell>(cells.data(), n), 1.0 / 60.0) > 0)
            nearest = std::min(nearest, f.audio.last_thunder().distance);
        waiting_most = std::max(waiting_most, f.audio.thunders_waiting());
        if (frame % 6 == 0) {
            f.audio.update(camera, 0.1); // (the mix rendered: voices end)
            voices_most = std::max<u64>(voices_most, f.audio.mixer().stats().voices);
        }
    }
    std::printf("    3 minutes under a storm: %llu thunders, nearest %.0f m, %u waiting at most, %llu voices at most\n",
                static_cast<unsigned long long>(f.audio.thunders()), nearest, waiting_most,
                static_cast<unsigned long long>(voices_most));
    GIANT_CHECK(f.audio.thunders() > 10);
    GIANT_CHECK(nearest < 2500.0); // (some come down to the ground near by)
    GIANT_CHECK(waiting_most <= AudioState::k_max_thunders);
    GIANT_CHECK(voices_most <= 24); // (of the mixer's 64: the rest stay free for the game)
}

GIANT_TEST("editor audio: the water is heard where it is: a lake's shore, a river by its speed, under the surface muffled") {
    // A lake from x 10 to 60 (z -40 to 40) at 0 m; a river along z = 30 from x -60 to -10, 8 m wide, at 0.5 m.
    std::vector<world::Water> water(2);
    water[0].name = "lake";
    water[0].kind = world::WaterKind::lake;
    water[0].outline = {{10.0, -40.0}, {60.0, -40.0}, {60.0, 40.0}, {10.0, 40.0}};
    water[1].name = "river";
    water[1].kind = world::WaterKind::river;
    water[1].path = {{-60.0, 30.0, 8.0f, 0.5f}, {-10.0, 30.0, 8.0f, 0.5f}};
    water[1].flow = 4.0f;
    const WaterLookup at = [&water](double x, double z) { return world::water_at(water, x, z); };
    const GroundLookup flat = [](double, double) -> std::optional<double> { return -1.0; }; // the ground under it all
    const auto hear = [&](const DVec3& listener, const std::function<bool(double)>& reached = {}) {
        WaterHearing h;
        return h.update(at, flat, listener, 4.0f, reached, k_water_ways); // every way at once
    };
    // 4 m west of the lake's shore: its lapping from the east, the river (30 m north-west) quieter.
    const WaterHeard shore = hear({6.0, 1.7, 0.0});
    std::printf("    by the shore: lapping %.2f from (%.2f %.2f %.2f) spread %.2f; river %.2f\n", shore.shore,
                shore.shore_dir.x, shore.shore_dir.y, shore.shore_dir.z, shore.shore_spread, shore.river);
    GIANT_CHECK(shore.shore > 0.3f && shore.shore_dir.x > 0.6f && shore.sea == 0.0f && !shore.under);
    // Further off it fades; past the reach, nothing.
    const WaterHeard back = hear({-5.0, 1.7, -20.0});
    GIANT_CHECK(back.shore > 0.0f && back.shore < shore.shore * 0.6f);
    const WaterHeard far = hear({-200.0, 1.7, -200.0});
    GIANT_CHECK(far.shore == 0.0f && far.river == 0.0f && far.sea == 0.0f);
    // By the river: heard from it, louder the faster it runs.
    const WaterHeard river = hear({-35.0, 1.7, 20.0});
    water[1].flow = 1.0f;
    const WaterHeard slow = hear({-35.0, 1.7, 20.0});
    std::printf("    by the river: %.2f at 4 m/s, %.2f at 1 m/s (from z %.2f)\n", river.river, slow.river, river.river_dir.z);
    GIANT_CHECK(river.river > 0.3f && river.river_dir.z > 0.6f && slow.river < river.river * 0.3f);
    // Standing in the river by its end: the lake's shore 22 m east still heard past the river's bank.
    water[1].flow = 4.0f;
    const WaterHeard in_river = hear({-12.0, 1.0, 30.0});
    std::printf("    in the river: lapping %.2f from x %.2f, river %.2f\n", in_river.shore, in_river.shore_dir.x,
                in_river.river);
    GIANT_CHECK(in_river.shore > 0.05f && in_river.shore_dir.x > 0.5f && in_river.river > 0.5f);
    // An island: the ground over the water there is dry (no water heard under foot).
    const GroundLookup island = [](double x, double z) -> std::optional<double> {
        return std::fabs(x - 35.0) < 5.0 && std::fabs(z) < 5.0 ? 2.0 : -1.0;
    };
    WaterHearing on_island;
    const WaterHeard isle = on_island.update(at, island, {35.0, 3.7, 0.0}, 4.0f, {}, k_water_ways);
    GIANT_CHECK(isle.shore > 0.3f && isle.shore_spread > 0.7f && !isle.under);
    // Under the lake: under, its depth; not where the water does not reach (a room under it).
    const WaterHeard under = hear({35.0, -2.0, 0.0});
    GIANT_CHECK(under.under && std::fabs(under.depth - 2.0f) < 1e-4f);
    const WaterHeard dry = hear({35.0, -2.0, 0.0}, [](double) { return false; });
    GIANT_CHECK(!dry.under);
    // A few ways a call: a quarter of them looked along each time, the rest kept.
    WaterHearing slowly;
    const WaterHeard part = slowly.update(at, flat, {6.0, 1.7, 0.0}, 4.0f, {}, 4);
    WaterHeard whole = part;
    for (int i = 0; i < 3; ++i) whole = slowly.update(at, flat, {6.0, 1.7, 0.0}, 4.0f, {}, 4);
    GIANT_CHECK(std::fabs(whole.shore - shore.shore) < 1e-5f && part.shore <= whole.shore);
    // Into the mixer: the lapping played round and round; under the surface, all of it muffled.
    AudioState audio;
    audio.set_water(shore);
    EditorCamera camera;
    for (int i = 0; i < 8; ++i) audio.update(camera, 0.1); // (no speakers: rendered and dropped)
    GIANT_CHECK(audio.mixer().stats().ambience == 2 && audio.mixer().stats().muffle > 19000.0f); // (the lake, the river)
    audio.set_water(under);
    for (int i = 0; i < 8; ++i) audio.update(camera, 0.1);
    std::printf("    under: %u ambience, muffle %.0f Hz\n", audio.mixer().stats().ambience, audio.mixer().stats().muffle);
    GIANT_CHECK(audio.mixer().stats().muffle < AudioState::k_under_muffle * 1.05f && audio.mixer().stats().ambience >= 1);
    // get_audio tells it.
    Fixture f;
    f.audio.set_water(under);
    for (int i = 0; i < 4; ++i) f.audio.update(f.state.camera, 0.1);
    const ai::CommandResult r = f.run("get_audio");
    GIANT_CHECK(r.ok && r.value["water"]["under"] == true && std::fabs(r.value["water"]["depth"].get<float>() - 2.0f) < 1e-4f);
    GIANT_CHECK(r.value["ambience"].get<u32>() >= 1 && r.value["muffle"].get<float>() < 1000.0f);
}

GIANT_TEST("editor audio: a crate dropped in the water splashes, a stone plops, as loud as their energy going in") {
    Fixture f(true);
    register_physics_commands(f.commands, f.state);
    register_water_commands(f.commands, f.state);
    connect_sounds(f.state);
    MeshLibrary meshes{nullptr};
    f.state.meshes = &meshes;
    GIANT_CHECK(f.run("create_entity", {{"shape", "plane"}, {"scale", {100, 1, 100}}}).ok);
    GIANT_CHECK(f.run("create_water", {{"name", "sea"}, {"kind", "sea"}, {"level", 3.0}, {"waves", 0.0}}).ok);
    // A 300 kg crate 4.5 m over the water (its bottom), a 1 kg stone 2 m over it, 0.2 m across.
    GIANT_CHECK(f.run("create_entity", {{"shape", "cube"}, {"position", {0, 8, 0}}, {"body", "dynamic"}, {"mass", 300}}).ok);
    GIANT_CHECK(f.run("create_entity", {{"shape", "cube"}, {"position", {10, 5.1, 0}}, {"scale", {0.2, 0.2, 0.2}},
                                        {"body", "dynamic"}, {"mass", 1}})
                    .ok);
    f.state.camera.position = {0.0, 6.0, -20.0};
    GIANT_CHECK(f.run("simulate", {{"on", true}}).ok);
    GIANT_CHECK(f.run("step_physics", {{"seconds", 3}}).ok);
    const Json a = f.run("get_audio").value;
    std::printf("    splashes %llu (the last %.2f loud), entries %llu\n",
                static_cast<unsigned long long>(a["splashes"].get<u64>()), a["splash_loudness"].get<double>(),
                static_cast<unsigned long long>(f.physics.water_entries()));
    GIANT_CHECK(a["splashes"] == 2 && f.physics.water_entries() == 2);
    // The last in was the crate (the stone, nearer the water, first): its splash, about 0.25 sqrt(300 * 9.4^2 / 2) = 29.
    GIANT_CHECK(std::fabs(a["splash_loudness"].get<double>() - 29.0) < 2.0 && a["splash_plop"] == false);
    f.audio.update(f.state.camera, 0.05); // (rendered: no speakers)
    GIANT_CHECK(f.audio.mixer().stats().voices >= 1);
    // Not simulating, nothing steps: none.
    GIANT_CHECK(f.run("simulate", {{"on", false}}).ok);
    GIANT_CHECK(f.run("get_audio").value["splashes"] == 2);
    // Straight to the audio: loudness by energy (a quarter of the speed across counted); a small thing plops;
    // bad numbers and the far off are not heard.
    const auto entry = [](float speed, float mass, float size, double z = 5.0, float across = 0.0f) {
        sim::WaterEntry e;
        e.point = {0.0, 0.0, z};
        e.speed = speed;
        e.across = across;
        e.mass = mass;
        e.size = size;
        return e;
    };
    AudioState audio;
    GIANT_CHECK(audio.splash(f.state.scene, nullptr, entry(9.4f, 300.0f, 1.0f)) && !audio.last_splash_small());
    GIANT_CHECK(std::fabs(audio.last_splash_loudness() - 0.25f * std::sqrt(0.5f * 300.0f * 9.4f * 9.4f)) < 0.01f);
    GIANT_CHECK(audio.splash(f.state.scene, nullptr, entry(6.3f, 1.0f, 0.2f)) && audio.last_splash_small());
    GIANT_CHECK(std::fabs(audio.last_splash_loudness() - 0.25f * std::sqrt(0.5f * 6.3f * 6.3f)) < 0.01f);
    GIANT_CHECK(audio.splash(f.state.scene, nullptr, entry(1.0f, 500.0f, 4.0f, 5.0, 10.0f))); // a boat off a bank
    GIANT_CHECK(std::fabs(audio.last_splash_loudness() - 0.25f * std::sqrt(0.5f * 500.0f * (1.0f + 25.0f))) < 0.01f);
    GIANT_CHECK(!audio.splash(f.state.scene, nullptr, entry(std::numeric_limits<float>::quiet_NaN(), 1.0f, 0.2f)));
    GIANT_CHECK(!audio.splash(f.state.scene, nullptr, entry(5.0f, 80.0f, 0.6f, 5000.0)));
    GIANT_CHECK(audio.splashes() == 3);
    // At most k_max_splashes of a step's, the loudest where the listener is first: a big one far off counts
    // for less than a small one near; bad entries are left out (not sorted among them).
    std::vector<sim::WaterEntry> many;
    for (u32 i = 0; i < AudioState::k_max_splashes + 4; ++i) many.push_back(entry(2.0f + static_cast<float>(i), 50.0f, 0.5f));
    many.push_back(entry(9.0f, 5000.0f, 3.0f, 900.0)); // far: 5000 * 81 / 2 / 900^2, quieter there than any near one
    many.push_back(entry(std::numeric_limits<float>::quiet_NaN(), 50.0f, 0.5f));
    AudioState busy;
    busy.splashes_from(f.state.scene, nullptr, many);
    GIANT_CHECK(busy.splashes() == AudioState::k_max_splashes);
    // (The last heard: the 8th loudest near one.)
    const float eighth = 2.0f + static_cast<float>(AudioState::k_max_splashes + 4 - AudioState::k_max_splashes);
    GIANT_CHECK(std::fabs(busy.last_splash_loudness() - 0.25f * std::sqrt(0.5f * 50.0f * eighth * eighth)) < 0.01f);
    // The next step's: heard too, up to k_max_splashes_frame in the frame; a frame on, again.
    busy.splashes_from(f.state.scene, nullptr, std::span<const sim::WaterEntry>(many).first(1));
    GIANT_CHECK(busy.splashes() == AudioState::k_max_splashes + 1);
    for (int i = 0; i < 4; ++i) busy.splashes_from(f.state.scene, nullptr, many);
    GIANT_CHECK(busy.splashes() == AudioState::k_max_splashes_frame);
    EditorCamera camera;
    busy.update(camera, 1.0 / 60.0);
    busy.splashes_from(f.state.scene, nullptr, many);
    GIANT_CHECK(busy.splashes() == AudioState::k_max_splashes_frame + AudioState::k_max_splashes);
}

GIANT_TEST("editor audio: the shelter and the thunder stay sane under broken rays, places, cells and times (a fuzz)") {
    // Whatever the rays answer (nothing, hits beyond the reach, behind, not numbers), wherever the
    // ear goes (jumps, not numbers) and whatever the step, the cover found is a number from 0 to 1.
    std::uint64_t seed = 0x9e3779b97f4a7c15ull;
    const auto next = [&seed] {
        seed ^= seed << 13;
        seed ^= seed >> 7;
        seed ^= seed << 17;
        return seed;
    };
    const auto unit = [&next] { return static_cast<double>(next() >> 11) / 9007199254740992.0; };
    const double nan = std::numeric_limits<double>::quiet_NaN();
    const double inf = std::numeric_limits<double>::infinity();
    const std::array<double, 8> odd = {0.0, -1.0, 1e-9, 1e30, -1e30, nan, inf, -inf};
    WeatherShelter shelter;
    u32 casts = 0;
    for (int i = 0; i < 20000; ++i) {
        const u64 mode = next() % 6;
        const WeatherShelter::Ray ray = [&](const DVec3&, const Vec3&, double reach) -> std::optional<double> {
            ++casts;
            switch (mode) {
                case 0: return std::nullopt;
                case 1: return unit() * reach;
                case 2: return odd[next() % odd.size()];
                case 3: return unit() < 0.5 ? std::optional<double>(unit() * reach) : std::nullopt;
                case 4: return reach * 2.0;
                default: return 0.0;
            }
        };
        DVec3 ear{unit() * 100.0, unit() * 10.0, unit() * 100.0};
        if (next() % 16 == 0) ear.x = odd[next() % odd.size()];
        if (next() % 16 == 0) ear.y = odd[next() % odd.size()];
        const double seconds = next() % 8 == 0 ? odd[next() % odd.size()] : unit() * 0.1;
        const u32 before = casts;
        const u32 ways = static_cast<u32>(next() % 40);
        const WeatherShelter::Found found = shelter.update(ray, ear, seconds, next() % 4 == 0 ? ways : 2u);
        GIANT_CHECK(casts - before <= 5u + 2u * WeatherShelter::k_ways); // (never more than every way once)
        GIANT_CHECK(std::isfinite(found.cover) && found.cover >= 0.0f && found.cover <= 1.0f);
        GIANT_CHECK(std::isfinite(found.roof_near) && found.roof_near >= 0.0f && found.roof_near <= 1.0f);
        GIANT_CHECK(std::isfinite(found.open) && found.open >= 0.0f && found.open <= 1.0f);
        if (next() % 500 == 0) shelter.reset();
    }
    // Thunder: cells with broken places, heights and flashes, the same strike named by many, the
    // listener thrown about, steps of any size: voices and the waiting list stay in bounds and
    // every gain heard is a number.
    Fixture f;
    const float fnan = std::numeric_limits<float>::quiet_NaN();
    u32 most_waiting = 0;
    for (int i = 0; i < 1500; ++i) {
        std::array<world::StormCell, world::k_storm_cells> cells{};
        const std::size_t n = next() % (cells.size() + 1);
        for (std::size_t k = 0; k < n; ++k) {
            world::StormCell& c = cells[k];
            c.x = next() % 20 == 0 ? odd[next() % odd.size()] : (unit() - 0.5) * 60000.0;
            c.z = next() % 20 == 0 ? odd[next() % odd.size()] : (unit() - 0.5) * 60000.0;
            c.flash = next() % 10 == 0 ? fnan : static_cast<float>(unit() * 2.0 - 0.5);
            c.flash_at = {static_cast<float>((unit() - 0.5) * 8000.0),
                          next() % 10 == 0 ? fnan : static_cast<float>(unit() * 12000.0 - 1000.0),
                          static_cast<float>((unit() - 0.5) * 8000.0)};
            c.strike = next() % 3 == 0 ? next() % 8 : next(); // (few numbers: the same strike again and again)
            c.to_ground = next() % 2 == 0;
        }
        if (next() % 50 == 0) {
            f.state.camera.position = {next() % 4 == 0 ? odd[next() % odd.size()] : (unit() - 0.5) * 1e5,
                                       (unit() - 0.5) * 4e4, (unit() - 0.5) * 1e5};
            f.audio.update(f.state.camera, 0.0);
        }
        const double seconds = next() % 8 == 0 ? odd[next() % odd.size()] : unit() * 0.2;
        const float sheltered = next() % 8 == 0 ? fnan : static_cast<float>(unit() * 3.0 - 1.0);
        f.audio.thunder(std::span<const world::StormCell>(cells.data(), n), seconds, sheltered,
                        static_cast<float>(unit() * 3.0 - 1.0));
        most_waiting = std::max(most_waiting, f.audio.thunders_waiting());
        const auto last = f.audio.last_thunder();
        GIANT_CHECK(std::isfinite(last.gain) && last.gain >= 0.0f && last.gain <= 1.0f);
        GIANT_CHECK(std::isfinite(last.delay) && last.delay >= 0.0f && std::isfinite(last.distance));
        // (The mixer's time kept up with the thunder's: the same step, as a frame gives both.)
        f.audio.update(f.state.camera, std::isfinite(seconds) ? std::clamp(seconds, 0.0, 1.0) : 0.0);
    }
    GIANT_CHECK(most_waiting <= 8u);
    const ai::CommandResult r = f.run("get_audio");
    std::printf("thunder fuzz: voices %d, dropped %d, stolen %d, thunders %d, most waiting %u\n", r.value["voices"].get<int>(),
                r.value["dropped"].get<int>(), r.value["stolen"].get<int>(), r.value["thunders"].get<int>(), most_waiting);
    GIANT_CHECK(r.value["voices"].get<int>() <= 64 && r.value["dropped"].get<int>() == 0);
    GIANT_CHECK(std::isfinite(r.value["peak"].get<double>()));
}
