// Cutscene export (timeline piece 3): frame times, file names, ffmpeg's
// arguments, folder and size checks and the sound track mixed (pure), and the
// export driven a frame at a time as main does it, with the frames made up
// (the null backend draws nothing): each frame at exactly its time, events
// fired on the frames that pass them, at most three frames held, cancel and
// a cutscene stopped by something else. With ffmpeg on PATH, a real .mp4. At
// the caps, the exporter's own main-thread cost, its memory bound and the
// sound mix's time are printed.
#include "../src/audio_state.h"
#include "../src/cutscene_export.h"
#include "../src/cutscene_state.h"
#include "../src/editor_commands.h"
#include "../src/mesh_library.h"
#include "../src/timeline_rows.h"

#include "giant_test.h"

#include "giant/audio/sounds.h"
#include "giant/core/text.h"
#include "giant/platform/process.h"
#include "giant/world/cutscene.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <random>
#include <string>
#include <vector>

using namespace giant;
using namespace giant::editor;
using ai::Json;
namespace fs = std::filesystem;

namespace {

fs::path fresh_dir(const char* what) {
    const fs::path dir = fs::temp_directory_path() / ("giant_export_" + std::string(what) + "_" + std::to_string(std::random_device{}()));
    std::error_code ec;
    fs::remove_all(dir, ec);
    fs::create_directories(dir);
    return dir;
}

std::shared_ptr<const audio::Sound> sound_of(std::vector<float> samples) {
    auto s = std::make_shared<audio::Sound>();
    s->samples = std::move(samples);
    return s;
}

// The frames as the null backend cannot draw them: each made up, filled with its number, and the
// cutscene's time when it was read kept.
struct MadeUpFrames final : ExportFrames {
    const CutsceneState* cutscenes = nullptr;
    u32 width = 0, height = 0;
    bool began = false, ended = false, fail_begin = false;
    std::vector<double> times;
    std::vector<DVec3> cameras;
    const EditorCamera* camera = nullptr;
    bool begin(u32 w, u32 h) override {
        if (fail_begin) return false;
        width = w;
        height = h;
        began = true;
        ended = false;
        times.clear();
        cameras.clear();
        return true;
    }
    bool read(std::vector<u8>& pixels) override {
        pixels.resize(static_cast<usize>(width) * height * 4);
        std::fill(pixels.begin(), pixels.end(), static_cast<u8>(times.size() * 7));
        times.push_back(cutscenes != nullptr ? cutscenes->time() : -1.0);
        if (camera != nullptr) cameras.push_back(camera->position);
        return true;
    }
    void end() override { ended = true; }
};

// Runs the export commands with the working folder a fresh one (put back after).
struct Fixture {
    fs::path was = fs::current_path();
    fs::path dir;
    ai::CommandRegistry commands;
    MeshLibrary meshes{nullptr};
    EditorState state;
    CutsceneState cutscenes;
    CutsceneExport exporter;
    MadeUpFrames frames;
    std::vector<std::string> ran; // the events' commands, in order, with the frame each ran in
    std::vector<u64> ran_at;
    bool arriving = false;
    explicit Fixture(const char* what) : dir(fresh_dir(what)) {
        fs::current_path(dir);
        state.meshes = &meshes;
        state.cutscenes = &cutscenes;
        state.cutscene_export = &exporter;
        state.export_frames = &frames;
        frames.cutscenes = &cutscenes;
        frames.camera = &state.camera;
        exporter.find_ffmpeg = [] { return fs::path(); }; // (none, unless a test says)
        register_scene_commands(commands, state);
        register_cutscene_commands(commands, state);
        for (const char* name : {"play_animation", "speak", "play_sound"}) {
            const bool added = commands.add({name, "stand-in", Json{{"type", "object"}}, false,
                                             [this, name](const Json&, ai::CommandContext&) {
                                                 ran.emplace_back(name);
                                                 ran_at.push_back(exporter.taken());
                                                 return ai::CommandResult::success(Json::object());
                                             }});
            GIANT_CHECK(added);
        }
    }
    ~Fixture() {
        exporter.cancel(&cutscenes);
        exporter.finish();
        fs::current_path(was);
        std::error_code ec;
        fs::remove_all(dir, ec);
    }
    ai::CommandResult run(const char* name, const Json& args = Json::object()) { return commands.execute(name, args, {}); }
    world::EntityId entity(const DVec3& at) {
        const ai::CommandResult r = run("create_entity", {{"position", {at.x, at.y, at.z}}});
        GIANT_CHECK(r.ok);
        return r.value["id"].get<world::EntityId>();
    }
    // A frame as main has it: the export's step (or the real frame's), the camera, the events, drawn.
    void frame(double real_seconds = 1.0 / 7.0) {
        const std::optional<double> step = exporter.begin_frame(cutscenes);
        exporter.hold_for_world(arriving);
        if (step) {
            cutscenes.advance(state.scene, *step);
        } else {
            cutscenes.update(state.scene, real_seconds);
        }
        cutscenes.apply_camera(state.camera);
        (void)cutscenes.run_fired(commands);
        if (exporter.capturing()) exporter.frame_drawn();
    }
    // Frames until it takes no more (at most `most`), then its workers waited for.
    u64 run_out(u64 most = 100000) {
        u64 n = 0;
        while (exporter.taking_frames() && n < most) {
            frame();
            ++n;
            GIANT_CHECK(exporter.held() <= CutsceneExport::k_frames_in_flight);
        }
        frame(); // (the one that finds them all taken: the cutscene stopped)
        exporter.finish();
        return n;
    }
};

Json simple_cut(world::EntityId id, double seconds = 2.0) {
    return {{"name", "walk"},
            {"seconds", seconds},
            {"camera", {{{"t", 0}, {"position", {0, 2, 10}}}, {{"t", seconds}, {"position", {10, 2, 10}}}}},
            {"tracks", {{{"entity", id}, {"keys", {{{"t", 0}, {"position", {0, 0, 0}}}, {{"t", seconds}, {"position", {10, 0, 0}}}}}}}},
            {"clips", {{{"t", 0.5}, {"entity", id}, {"clip", "wave"}}, {{"t", 1.0}, {"entity", id}, {"clip", "sit"}}}}};
}

bool near(double a, double b, double eps = 1e-9) { return std::fabs(a - b) <= eps; }

} // namespace

GIANT_TEST("export pure: frame counts and times, file names, stems, folders and sizes checked") {
    GIANT_CHECK(export_frame_count(0.0, 2.0, 30) == 60);
    GIANT_CHECK(export_frame_count(0.0, 2.0, 24) == 48);
    GIANT_CHECK(export_frame_count(0.5, 2.0, 60) == 90);
    GIANT_CHECK(export_frame_count(0.0, 0.01, 30) == 1);     // (a frame at least)
    GIANT_CHECK(export_frame_count(0.0, 1.0 / 30.0 + 1e-3, 30) == 2);
    GIANT_CHECK(export_frame_count(0.0, 600.0, 60) == 36000);
    GIANT_CHECK(near(export_frame_time(1.0, 30, 30), 2.0));
    GIANT_CHECK(near(export_frame_time(0.0, 24, 35999), 35999.0 / 24.0));
    GIANT_CHECK(export_frame_name(0) == "frame_000000.png");
    GIANT_CHECK(export_frame_name(35999) == "frame_035999.png");
    GIANT_CHECK(export_file_stem("Intro scene/2") == "Intro_scene_2");
    GIANT_CHECK(export_file_stem("") == "cutscene");
    GIANT_CHECK(check_export_folder("exports/intro").empty());
    GIANT_CHECK(check_export_folder("my world/cuts").empty());
    for (const char* bad : {"", "../out", "/tmp/out", "a/../b", "./a", "a/./b", "C:/out", "c:out", "a\\b", "a/", "/", "giant_cache/x",
                            "GIANT_CACHE", "out%d", "a//b", "con."}) {
        GIANT_CHECK(!check_export_folder(bad).empty());
    }
    GIANT_CHECK(check_export_size(1920, 1080).empty());
    GIANT_CHECK(check_export_size(7680, 4320).empty());
    GIANT_CHECK(check_export_size(16, 16).empty());
    GIANT_CHECK(!check_export_size(7682, 4320).empty());
    GIANT_CHECK(!check_export_size(1920, 4322).empty());
    GIANT_CHECK(!check_export_size(14, 16).empty());
    GIANT_CHECK(!check_export_size(1921, 1080).empty()); // (odd: yuv420p)
}

GIANT_TEST("export pure: ffmpeg's arguments are a vector, each path one argument whatever it holds") {
    const fs::path folder = fs::path("/work/my exports/a \"quoted\"; rm -rf ~");
    const fs::path video = folder / "walk.mp4";
    const std::vector<std::string> a = ffmpeg_arguments(folder, 24, 48, true, video);
    const std::vector<std::string> expected = {
        "-hide_banner", "-nostdin", "-y", "-loglevel", "warning", "-framerate", "24", "-start_number", "0", "-i",
        path_to_utf8(folder / "frame_%06d.png"), "-i", path_to_utf8(folder / "sound.wav"), "-map", "0:v:0", "-map", "1:a:0",
        "-frames:v", "48", "-c:v", "libx264", "-preset", "medium", "-crf", "18", "-pix_fmt", "yuv420p", "-r", "24", "-c:a",
        "aac", "-b:a", "192k", "-movflags", "+faststart", path_to_utf8(video)};
    GIANT_CHECK(a == expected);
    const std::vector<std::string> quiet = ffmpeg_arguments(folder, 30, 10, false, video);
    GIANT_CHECK(std::find(quiet.begin(), quiet.end(), "1:a:0") == quiet.end());
    GIANT_CHECK(std::find(quiet.begin(), quiet.end(), "aac") == quiet.end());
    GIANT_CHECK(quiet.back() == path_to_utf8(video));
}

GIANT_TEST("export sound: voices mixed at their frames, read at their rate, panned; the WAV written a second at a time") {
    // A click: one sample at 1, then a ramp to read between samples.
    std::vector<float> samples(100, 0.0f);
    samples[0] = 1.0f;
    for (usize i = 10; i < 20; ++i) samples[i] = static_cast<float>(i - 10) / 10.0f;
    SoundtrackVoice v{sound_of(samples), 0.5, 1.0f, 0.25f, 0.75f};
    std::vector<float> out(2 * 48000, 0.0f);
    mix_soundtrack(std::span<const SoundtrackVoice>(&v, 1), 0, 48000, out.data());
    GIANT_CHECK_NEAR(out[2 * 24000], 0.25f, 1e-6f);
    GIANT_CHECK_NEAR(out[2 * 24000 + 1], 0.75f, 1e-6f);
    GIANT_CHECK(out[2 * 23999] == 0.0f && out[2 * 24001] == 0.0f);
    // At rate 0.5 each sample lasts two frames, the ramp read between its samples.
    v.rate = 0.5f;
    std::fill(out.begin(), out.end(), 0.0f);
    mix_soundtrack(std::span<const SoundtrackVoice>(&v, 1), 0, 48000, out.data());
    GIANT_CHECK_NEAR(out[2 * (24000 + 21)], 0.25f * 0.05f, 1e-6f); // (sample 10.5: half way from 0 to 0.1)
    GIANT_CHECK_NEAR(out[2 * (24000 + 199)], 0.0f, 1e-6f);
    // A block boundary inside it: the same samples as mixed whole.
    std::vector<float> whole(2 * 48000, 0.0f), parts(2 * 48000, 0.0f);
    mix_soundtrack(std::span<const SoundtrackVoice>(&v, 1), 0, 48000, whole.data());
    mix_soundtrack(std::span<const SoundtrackVoice>(&v, 1), 0, 24050, parts.data());
    mix_soundtrack(std::span<const SoundtrackVoice>(&v, 1), 24050, 48000 - 24050, parts.data() + 2 * 24050);
    GIANT_CHECK(whole == parts);
    // Under way when the track starts (a negative start): the rest heard from frame 0.
    v.rate = 1.0f;
    v.start = -10.0 / 48000.0;
    std::fill(out.begin(), out.end(), 0.0f);
    mix_soundtrack(std::span<const SoundtrackVoice>(&v, 1), 0, 100, out.data());
    GIANT_CHECK_NEAR(out[2 * 5], 0.25f * 0.5f, 1e-6f);

    const fs::path dir = fresh_dir("wav");
    v.start = 1.25;
    const std::string error = write_soundtrack(dir / "sound.wav", std::span<const SoundtrackVoice>(&v, 1), 48000 * 2 + 300);
    GIANT_CHECK(error.empty());
    std::ifstream in(dir / "sound.wav", std::ios::binary);
    const std::string bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    GIANT_CHECK(bytes.size() == 44 + (48000 * 2 + 300) * 4);
    const usize at = 44 + 60000 * 4; // (1.25 s: frame 60000, its left sample)
    const i16 left = static_cast<i16>(static_cast<u8>(bytes[at]) | (static_cast<u8>(bytes[at + 1]) << 8));
    GIANT_CHECK(std::abs(left - static_cast<int>(std::lround(0.25 * 32767))) <= 1);
    std::atomic<bool> stop{true};
    GIANT_CHECK(write_soundtrack(dir / "stopped.wav", std::span<const SoundtrackVoice>(&v, 1), 48000 * 4, &stop) == "stopped");
    in.close();
    std::error_code ec;
    fs::remove_all(dir, ec);
}

GIANT_TEST("export sound: each event heard from the cutscene's camera then: late, quieter, panned; lines from the mouth on its track") {
    Fixture f("voices");
    const world::EntityId id = f.entity({0, 0, 0});
    Json c = {{"name", "talk"},
              {"seconds", 10},
              // The camera at x = 0 looking down -Z (its right +X) until 4 s, then turned to look down +X from 5 s.
              {"camera", {{{"t", 0}, {"position", {0, 0, 0}}}, {{"t", 4}, {"position", {0, 0, 0}}},
                          {{"t", 5}, {"position", {0, 0, 0}}, {"yaw", -90}}, {{"t", 10}, {"position", {0, 0, 0}}, {"yaw", -90}}}},
              {"tracks", {{{"entity", id}, {"keys", {{{"t", 0}, {"position", {-34.3, 0, 0}}}, {{"t", 10}, {"position", {-34.3, 0, 0}}}}}}}},
              {"sounds", {{{"t", 1}, {"sound", "boom"}, {"at", {343, 0, 0}}, {"loudness", 2}},
                          {{"t", 2}, {"sound", "hello"}, {"entity", id}, {"rate", 1.0}},
                          {{"t", 3}, {"sound", "nothing"}, {"at", {0, 0, 0}}},
                          {{"t", 6}, {"sound", "boom"}, {"at", {0, 0, -10}}},
                          {{"t", 9.5}, {"sound", "boom"}, {"at", {0, 0, 1}}}}}};
    c["camera"][0]["yaw"] = 0;
    GIANT_CHECK(f.run("set_cutscene", c).ok);
    const auto boom = sound_of(std::vector<float>(480, 0.5f));
    const auto hello = sound_of(std::vector<float>(480, 0.25f));
    SoundtrackSource source;
    source.sound = [&](const std::string& name) -> std::shared_ptr<const audio::Sound> {
        if (name == "boom") return boom;
        if (name == "hello") return hello;
        return nullptr;
    };
    u32 missing = 0;
    const std::vector<SoundtrackVoice> v = soundtrack_voices(f.state.scene.cutscenes[0], f.state.scene, 0.5, 9.0, source, &missing);
    GIANT_CHECK(missing == 1); // ("nothing" is not loaded; 9.5 s is past `to`)
    GIANT_CHECK(v.size() == 3);
    // 343 m to the right: a second late, at 1/343 of its loudness, all right.
    GIANT_CHECK_NEAR(v[0].start, 1.0 + 1.0 - 0.5, 1e-6);
    GIANT_CHECK(v[0].left < 1e-6f);
    GIANT_CHECK_NEAR(v[0].right, 2.0f * audio::distance_gain(343.0), 1e-5f);
    // Said by the entity where its track has it (34.3 m to the left, its mouth 1.55 m up): left.
    const double d = std::sqrt(34.3 * 34.3 + 1.55 * 1.55);
    GIANT_CHECK_NEAR(v[1].start, 2.0 + d / audio::k_speed_of_sound - 0.5, 1e-6);
    GIANT_CHECK(v[1].left > v[1].right * 10.0f);
    GIANT_CHECK(v[1].rate == 1.0f);
    // At 6 s the camera looks down +X (its right +Z): a sound at -Z is on its left.
    GIANT_CHECK(v[2].left > v[2].right * 10.0f);
    GIANT_CHECK(std::is_sorted(v.begin(), v.end(), [](const SoundtrackVoice& a, const SoundtrackVoice& b) { return a.start < b.start; }));
}

GIANT_TEST("export: each frame at exactly its time whatever the real frames; events on the frames that pass them; files written") {
    Fixture f("frames");
    const world::EntityId id = f.entity({0, 0, 0});
    GIANT_CHECK(f.run("set_cutscene", simple_cut(id)).ok);
    const ai::CommandResult r = f.run("export_cutscene", {{"name", "walk"}, {"fps", 30}, {"width", 64}, {"height", 36}, {"video", false}});
    GIANT_CHECK(r.ok);
    if (!r.ok) return;
    GIANT_CHECK(r.value["exporting"] == true && r.value["frames"] == 60 && r.value["folder"] == "exports/walk");
    GIANT_CHECK(f.cutscenes.playing() && !f.cutscenes.skippable());
    GIANT_CHECK(!f.run("export_cutscene", {{"name", "walk"}}).ok); // (one at a time)
    f.run_out();
    GIANT_CHECK(f.exporter.phase() == CutsceneExport::Phase::done);
    GIANT_CHECK(f.frames.times.size() == 60 && f.frames.ended);
    for (usize i = 0; i < f.frames.times.size(); ++i) GIANT_CHECK(near(f.frames.times[i], static_cast<double>(i) / 30.0, 1e-9));
    // The camera where its keys have it at each frame's time.
    GIANT_CHECK(f.frames.cameras.size() == 60);
    GIANT_CHECK(near(f.frames.cameras[15].x, 2.5, 1e-6));
    // The clips at 0.5 s and 1 s ran as time passed them (as in play: a step from a to b fires
    // [a, b)): on the steps to frames 16 and 31, drawn there.
    GIANT_CHECK(f.ran.size() == 2);
    if (f.ran.size() == 2) {
        GIANT_CHECK(f.ran_at[0] == 16 && f.ran_at[1] == 31);
    }
    for (usize i = 0; i < f.frames.times.size(); ++i) GIANT_CHECK(f.frames.times[i] == static_cast<double>(i) / 30.0); // (exactly)
    // The cutscene stopped and the view handed back once every frame was taken.
    GIANT_CHECK(!f.cutscenes.playing());
    const fs::path folder = f.dir / "exports" / "walk";
    GIANT_CHECK(fs::exists(folder / "frame_000000.png") && fs::exists(folder / "frame_000059.png") && !fs::exists(folder / "frame_000060.png"));
    GIANT_CHECK(fs::exists(folder / "sound.wav"));
    GIANT_CHECK(fs::file_size(folder / "sound.wav") == 44 + 2 * 48000 * 4);
    const Json s = f.run("get_export_state").value;
    GIANT_CHECK(s["phase"] == "done" && s["written"] == 60 && s["sound_written"] == true && s["video"] == "off" && s["ffmpeg"].is_null());
    GIANT_CHECK(s["held"] == 0);
    // The same export again: the same frames at the same times (whatever frames ran between).
    const std::vector<double> before = f.frames.times;
    GIANT_CHECK(f.run("export_cutscene", {{"name", "walk"}, {"fps", 30}, {"width", 64}, {"height", 36}, {"video", false}}).ok);
    f.run_out();
    GIANT_CHECK(f.frames.times == before);
}

GIANT_TEST("export: from and to, 24 and 60 fps; the world arriving and busy workers hold a frame still, nothing dropped") {
    Fixture f("partial");
    const world::EntityId id = f.entity({0, 0, 0});
    GIANT_CHECK(f.run("set_cutscene", simple_cut(id, 4.0)).ok);
    GIANT_CHECK(f.run("export_cutscene", {{"name", "walk"}, {"fps", 24}, {"from", 1.0}, {"to", 2.5}, {"width", 32}, {"height", 32}, {"video", false}}).ok);
    // The world coming in: the frame waits (time does not move), then goes on once it is in.
    f.arriving = true;
    for (int i = 0; i < 5; ++i) f.frame();
    GIANT_CHECK(f.exporter.taken() == 0 && f.exporter.world_waits() == 5 && near(f.cutscenes.time(), 1.0));
    f.arriving = false;
    f.run_out();
    GIANT_CHECK(f.exporter.phase() == CutsceneExport::Phase::done);
    GIANT_CHECK(f.frames.times.size() == 36);
    GIANT_CHECK(near(f.frames.times.front(), 1.0) && near(f.frames.times.back(), 1.0 + 35.0 / 24.0, 1e-9));
    GIANT_CHECK(f.ran.size() == 1); // (the clip at 1 s: at `from`, so it fires; 0.5 s does not)

    // Large frames: the workers fall behind and frames wait for a buffer; every frame is still written.
    GIANT_CHECK(f.run("export_cutscene", {{"name", "walk"}, {"fps", 60}, {"from", 0.0}, {"to", 0.25}, {"width", 1280}, {"height", 720},
                                          {"folder", "big"}, {"video", false}}).ok);
    usize most_held = 0;
    while (f.exporter.taking_frames()) {
        f.frame();
        most_held = std::max<usize>(most_held, f.exporter.held_bytes());
        GIANT_CHECK(f.exporter.held() <= CutsceneExport::k_frames_in_flight);
    }
    f.frame();
    f.exporter.finish();
    GIANT_CHECK(f.exporter.waits() > 0); // (a 720p PNG takes a worker far longer than a loop frame here)
    GIANT_CHECK(f.exporter.written() == 15);
    GIANT_CHECK(most_held <= CutsceneExport::k_frames_in_flight * usize{1280} * 720 * 4);
}

GIANT_TEST("export: cancel stops it (the cutscene with it), what was written stays; stopped by anything else it fails") {
    Fixture f("cancel");
    const world::EntityId id = f.entity({0, 0, 0});
    GIANT_CHECK(f.run("set_cutscene", simple_cut(id)).ok);
    GIANT_CHECK(f.run("export_cutscene", {{"name", "walk"}, {"width", 32}, {"height", 32}}).ok);
    for (int i = 0; i < 20; ++i) f.frame();
    const ai::CommandResult c = f.run("cancel_export");
    GIANT_CHECK(c.ok && c.value["cancelled"] == true);
    GIANT_CHECK(!f.cutscenes.playing());
    f.exporter.finish();
    GIANT_CHECK(f.exporter.phase() == CutsceneExport::Phase::cancelled);
    GIANT_CHECK(f.frames.ended);
    const u64 written = f.exporter.written();
    GIANT_CHECK(written <= f.exporter.taken() && f.exporter.taken() < 60);
    for (int i = 0; i < 5; ++i) f.frame();
    GIANT_CHECK(f.exporter.written() == written);
    GIANT_CHECK(f.run("cancel_export").value["cancelled"] == false);

    // stop_cutscene under it: failed, said why.
    GIANT_CHECK(f.run("export_cutscene", {{"name", "walk"}, {"width", 32}, {"height", 32}, {"folder", "again"}}).ok);
    for (int i = 0; i < 4; ++i) f.frame();
    GIANT_CHECK(f.run("stop_cutscene").ok);
    f.frame();
    f.exporter.finish();
    GIANT_CHECK(f.exporter.phase() == CutsceneExport::Phase::failed);
    GIANT_CHECK(f.exporter.last_error().find("stopped") != std::string::npos);
    GIANT_CHECK(f.run("get_export_state").value["last_error"].is_string());
}

GIANT_TEST("export_cutscene refuses: no such cutscene, fps, sizes, from and to, folders out of the working folder") {
    Fixture f("refuse");
    const world::EntityId id = f.entity({0, 0, 0});
    GIANT_CHECK(f.run("set_cutscene", simple_cut(id)).ok);
    GIANT_CHECK(!f.run("export_cutscene", {{"name", "nope"}}).ok);
    GIANT_CHECK(!f.run("export_cutscene", {{"name", "walk"}, {"fps", 25}}).ok);
    GIANT_CHECK(!f.run("export_cutscene", {{"name", "walk"}, {"width", 640}}).ok);
    GIANT_CHECK(!f.run("export_cutscene", {{"name", "walk"}, {"width", 641}, {"height", 480}}).ok);
    GIANT_CHECK(!f.run("export_cutscene", {{"name", "walk"}, {"width", 8000}, {"height", 480}}).ok);
    GIANT_CHECK(!f.run("export_cutscene", {{"name", "walk"}, {"from", 1.5}, {"to", 1.0}}).ok);
    GIANT_CHECK(!f.run("export_cutscene", {{"name", "walk"}, {"to", 3.0}}).ok);
    for (const char* bad : {"../out", "/tmp/out", "a/../../b", "giant_cache/x", "x%d"}) {
        const ai::CommandResult r = f.run("export_cutscene", {{"name", "walk"}, {"folder", bad}});
        GIANT_CHECK(!r.ok);
    }
    GIANT_CHECK(!fs::exists(f.dir / ".." / "out"));
#if !defined(_WIN32)
    // A link inside the working folder that leads out of it: refused, nothing made through it.
    const fs::path outside = fresh_dir("outside");
    fs::create_directory_symlink(outside, f.dir / "link");
    GIANT_CHECK(!f.run("export_cutscene", {{"name", "walk"}, {"folder", "link/frames"}}).ok);
    GIANT_CHECK(!fs::exists(outside / "frames"));
    std::error_code ec;
    fs::remove_all(outside, ec);
#endif
    // The frames that cannot be drawn: refused, the cutscene not left playing.
    f.frames.fail_begin = true;
    GIANT_CHECK(!f.run("export_cutscene", {{"name", "walk"}, {"width", 32}, {"height", 32}}).ok);
    GIANT_CHECK(!f.cutscenes.playing());
    GIANT_CHECK(f.run("get_export_state").value["phase"] == "idle");
}

GIANT_TEST("export video: ffmpeg run by its argument vector on a worker; missing it leaves the frames (ffmpeg false)") {
    Fixture f("video");
    const world::EntityId id = f.entity({0, 0, 0});
    GIANT_CHECK(f.run("set_cutscene", simple_cut(id, 1.25)).ok);
    GIANT_CHECK(f.run("export_cutscene", {{"name", "walk"}, {"width", 32}, {"height", 32}}).ok);
    f.run_out();
    Json s = f.run("get_export_state").value;
    GIANT_CHECK(s["phase"] == "done" && s["ffmpeg"] == false && s["video"] == "no_ffmpeg");
    // The real one, when this machine has it: an .mp4 made.
    const fs::path ffmpeg = platform::find_on_path("ffmpeg");
    if (ffmpeg.empty()) {
        std::printf("  (no ffmpeg on PATH: the .mp4 is not made here)\n");
        return;
    }
    f.exporter.find_ffmpeg = [ffmpeg] { return ffmpeg; };
    GIANT_CHECK(f.run("export_cutscene", {{"name", "walk"}, {"width", 64}, {"height", 36}, {"folder", "with video"}}).ok);
    f.run_out();
    s = f.run("get_export_state").value;
    GIANT_CHECK(s["phase"] == "done" && s["ffmpeg"] == true && s["video"] == "made");
    const fs::path mp4 = f.dir / "with video" / "walk.mp4";
    GIANT_CHECK(fs::exists(mp4) && fs::file_size(mp4) > 1000);
    GIANT_CHECK(s["video_path"].is_string());
}

GIANT_TEST("export at the caps: the largest cutscene at 60 fps headless (main-thread cost, frames held) and 1024 sounds mixed") {
    Fixture f("caps");
    // The largest shape: 600 s, 1024 camera keys, 64 tracks of 128 keys, 1024 clips and 1024 sounds.
    std::vector<world::EntityId> ids;
    for (int i = 0; i < 64; ++i) ids.push_back(f.entity({static_cast<double>(i), 0, 0}));
    world::Cutscene c;
    c.name = "huge";
    c.seconds = 600.0;
    for (int k = 0; k < 1024; ++k) c.camera.push_back({k * 600.0 / 1024.0, DVec3{k * 0.1, 2.0, 10.0}, 0.0f, 0.0f, 0.0f, world::CutsceneEase::linear});
    for (int t = 0; t < 64; ++t) {
        world::EntityTrack track{ids[static_cast<usize>(t)], false, false, {}};
        for (int k = 0; k < 128; ++k) {
            track.keys.push_back({k * 600.0 / 128.0, DVec3{static_cast<double>(t), 0.0, k * 0.1}, Quat{}, Vec3{1, 1, 1}, world::CutsceneEase::linear});
        }
        c.tracks.push_back(std::move(track));
    }
    for (int e = 0; e < 1024; ++e) {
        world::ClipEvent clip;
        clip.t = e * 600.0 / 1024.0 + 0.01;
        clip.entity = ids[static_cast<usize>(e % 64)];
        clip.clip = "wave";
        c.clips.push_back(clip);
        world::SoundEvent sound;
        sound.t = e * 600.0 / 1024.0 + 0.02;
        sound.sound = "line";
        if (e % 2 == 0) {
            sound.entity = ids[static_cast<usize>(e % 64)];
        } else {
            sound.at = DVec3{e * 1.0, 0.0, -20.0};
        }
        c.sounds.push_back(sound);
    }
    GIANT_CHECK(!world::check_cutscene(c).has_value());
    f.state.scene.cutscenes.push_back(c);

    // 1024 sounds of 3 s each over 600 s, mixed into the WAV (a second at a time).
    std::vector<float> line(3 * 48000);
    for (usize i = 0; i < line.size(); ++i) line[i] = 0.2f * std::sin(static_cast<float>(i) * 0.05f);
    const auto shared = sound_of(line);
    SoundtrackSource source;
    source.sound = [&](const std::string&) -> std::shared_ptr<const audio::Sound> { return shared; };
    const auto voices_began = std::chrono::steady_clock::now();
    const std::vector<SoundtrackVoice> voices = soundtrack_voices(c, f.state.scene, 0.0, 600.0, source);
    const double voices_ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - voices_began).count();
    GIANT_CHECK(voices.size() == 1024);
    const auto mix_began = std::chrono::steady_clock::now();
    GIANT_CHECK(write_soundtrack(f.dir / "caps.wav", voices, u64{600} * 48000).empty());
    const double mix_ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - mix_began).count();
    std::printf("  export sound: 1024 voices worked out in %.2f ms; 600 s of 48 kHz stereo mixed and written in %.0f ms\n",
                voices_ms, mix_ms);
    GIANT_CHECK(fs::file_size(f.dir / "caps.wav") == 44 + u64{600} * 48000 * 4);

    // The whole 600 s at 60 fps (36000 frames, small: the exporter's own cost, not the PNG's), driven as
    // main drives it: the exporter's work on the main thread timed (begin_frame and frame_drawn: the
    // pixels read into a buffer and handed over), the frames held counted.
    const ai::CommandResult r = f.run("export_cutscene", {{"name", "huge"}, {"fps", 60}, {"width", 16}, {"height", 16}, {"video", false}});
    GIANT_CHECK(r.ok);
    if (!r.ok) return;
    GIANT_CHECK(r.value["frames"] == 36000);
    double most_ms = 0.0, total_ms = 0.0;
    u64 timed = 0;
    std::vector<double> each;
    each.reserve(80000);
    u32 most_held = 0;
    usize most_bytes = 0;
    const auto all_began = std::chrono::steady_clock::now();
    while (f.exporter.taking_frames()) {
        const auto t0 = std::chrono::steady_clock::now();
        const std::optional<double> step = f.exporter.begin_frame(f.cutscenes);
        const auto t1 = std::chrono::steady_clock::now();
        if (step) f.cutscenes.advance(f.state.scene, *step);
        f.cutscenes.apply_camera(f.state.camera);
        (void)f.cutscenes.run_fired(f.commands);
        const auto t2 = std::chrono::steady_clock::now();
        if (f.exporter.capturing()) f.exporter.frame_drawn();
        const auto t3 = std::chrono::steady_clock::now();
        const double ms = std::chrono::duration<double, std::milli>((t1 - t0) + (t3 - t2)).count();
        each.push_back(ms);
        most_ms = std::max(most_ms, ms);
        total_ms += ms;
        ++timed;
        most_held = std::max(most_held, f.exporter.held());
        most_bytes = std::max(most_bytes, f.exporter.held_bytes());
    }
    f.frame();
    f.exporter.finish();
    const double all_s = std::chrono::duration<double>(std::chrono::steady_clock::now() - all_began).count();
    std::sort(each.begin(), each.end());
    const double p99 = each.empty() ? 0.0 : each[each.size() * 99 / 100];
    std::printf("  export at the caps: 36000 frames over %llu loop frames in %.1f s; the exporter on the main thread "
                "%.4f ms a frame on average, %.4f ms at the 99th percentile, %.3f ms at most; %u frames held at most "
                "(%zu bytes of pixels kept); %llu waits for a buffer; %zu events run\n",
                static_cast<unsigned long long>(timed), all_s, total_ms / static_cast<double>(std::max<u64>(timed, 1)), p99,
                most_ms, most_held, most_bytes, static_cast<unsigned long long>(f.exporter.waits()), f.ran.size());
    GIANT_CHECK(f.exporter.phase() == CutsceneExport::Phase::done);
    GIANT_CHECK(f.exporter.written() == 36000);
    GIANT_CHECK(most_held <= CutsceneExport::k_frames_in_flight);
    GIANT_CHECK(most_bytes <= CutsceneExport::k_frames_in_flight * usize{16} * 16 * 4);
    GIANT_CHECK(f.exporter.held_bytes() == 0); // (let go when it ended)
    GIANT_CHECK(f.ran.size() == 2048); // (every clip and sound ran once, as its frame passed it)
}

GIANT_TEST("timeline panel export: Export's arguments as export_cutscene takes them; the progress bar's share and words") {
    TimelineExport e;
    e.fps = 60;
    e.width = 1280;
    e.height = 720;
    e.folder = "  exports/my cut \t";
    e.video = false;
    const Json args = timeline_export_args("intro", e);
    GIANT_CHECK(args == Json({{"name", "intro"}, {"fps", 60}, {"video", false}, {"width", 1280}, {"height", 720}, {"folder", "exports/my cut"}}));
    e.width = 0;
    e.folder = "   ";
    const Json view_sized = timeline_export_args("intro", e);
    GIANT_CHECK(!view_sized.contains("width") && !view_sized.contains("height") && !view_sized.contains("folder"));

    Fixture f("panel");
    const world::EntityId id = f.entity({0, 0, 0});
    GIANT_CHECK(f.run("set_cutscene", simple_cut(id, 1.5)).ok);
    GIANT_CHECK(std::string(export_progress(f.exporter).words.data()).empty());
    // As the panel sends it, run through the command: the same export.
    e.width = 32;
    e.height = 32;
    e.folder = "from panel";
    GIANT_CHECK(f.run("export_cutscene", timeline_export_args("walk", e)).ok);
    for (int i = 0; i < 3; ++i) f.frame();
    const ExportProgress during = export_progress(f.exporter);
    GIANT_CHECK(std::string(during.words.data()).starts_with("frame ") && during.done > 0.0f && during.done < 1.0f);
    f.run_out();
    const ExportProgress done = export_progress(f.exporter);
    GIANT_CHECK(done.done == 1.0f && std::string(done.words.data()).starts_with("done"));
    GIANT_CHECK(fs::exists(f.dir / "from panel" / "frame_000089.png"));
}
