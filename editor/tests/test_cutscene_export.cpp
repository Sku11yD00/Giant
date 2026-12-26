// Cutscene export (timeline piece 3): frame times, file names, ffmpeg's
// arguments, folder and size checks and the sound track mixed (pure), and the
// export driven a frame at a time as main does it, with the frames made up
// (the null backend draws nothing): each frame at exactly its time, events
// fired on the frames that pass them, at most three frames held, cancel and
// a cutscene stopped by something else. Through the GPU readback ring on the
// null device too (each frame cleared to its number's colour): read a frame
// or more later in order, at most three in flight, the GPU held back for a
// number of looks, cancelled mid-flight, drained at the end. With ffmpeg on
// PATH, a real .mp4 (its frames through the ring). At
// the caps, the exporter's own main-thread cost, its memory bound and the
// sound mix's time are printed.
#include "../src/audio_state.h"
#include "../src/cutscene_export.h"
#include "../src/cutscene_state.h"
#include "../src/editor_commands.h"
#include "../src/mesh_library.h"
#include "../src/terrain_meshes.h"
#include "../src/timeline_rows.h"

#include "giant_test.h"

#include "giant/audio/sounds.h"
#include "giant/core/text.h"
#include "giant/core/png.h"
#include "giant/platform/process.h"
#include "giant/rhi/rhi.h"
#include "giant/world/cutscene.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <functional>
#include <random>
#include <string>
#include <thread>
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
// cutscene's time when it was captured kept. Read back as soon as asked (the GPU never behind).
struct MadeUpFrames final : ExportFrames {
    const CutsceneState* cutscenes = nullptr;
    u32 width = 0, height = 0;
    bool began = false, ended = false, fail_begin = false;
    std::vector<double> times;
    std::vector<DVec3> cameras;
    u64 read_count = 0;
    u32 most_in_flight = 0;
    const EditorCamera* camera = nullptr;
    bool begin(u32 w, u32 h) override {
        if (fail_begin) return false;
        width = w;
        height = h;
        began = true;
        ended = false;
        times.clear();
        cameras.clear();
        read_count = 0;
        most_in_flight = 0;
        return true;
    }
    bool capture() override {
        if (times.size() - read_count >= k_export_readbacks) return false; // (as the GPU's ring)
        times.push_back(cutscenes != nullptr ? cutscenes->time() : -1.0);
        if (camera != nullptr) cameras.push_back(camera->position);
        most_in_flight = std::max(most_in_flight, static_cast<u32>(times.size() - read_count));
        return true;
    }
    Read read(std::vector<u8>& pixels, bool) override {
        if (read_count >= times.size()) return Read::failed;
        pixels.resize(static_cast<usize>(width) * height * 4);
        std::fill(pixels.begin(), pixels.end(), static_cast<u8>(read_count * 7));
        ++read_count;
        return Read::ready;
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
    u64 busy = 0;              // streaming near the camera still busy (settle's), as main works it out
    u64 settle_asks = 0;       // frames main would have worked it out on
    u64 drawn_not_captured = 0; // frames drawn into the export's image, not captured (pre-roll, settle)
    double game_seconds = 0.0; // the game's time moved by the export's steps
    // use_gpu: the frames drawn on the null device and read back through GpuExportFrames, as main
    // does (each frame a render pass clearing the export's image to its number's colour, its copy
    // recorded before the frame ends).
    std::unique_ptr<rhi::Device> device;
    std::unique_ptr<GpuExportFrames> gpu;
    bool gpu_behind = false; // the GPU a frame behind: a frame's copy done once the next is ended
    u32 most_readbacks = 0;  // the exporter's readbacks in flight, at most, seen after a frame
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
                                                 ran_at.push_back(exporter.captured());
                                                 return ai::CommandResult::success(Json::object());
                                             }});
            GIANT_CHECK(added);
        }
    }
    ~Fixture() {
        exporter.cancel(&cutscenes);
        exporter.finish();
        state.export_frames = &frames;
        gpu.reset();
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
    void use_gpu() {
        rhi::DeviceDesc desc;
        desc.backend = rhi::Backend::null;
        device = rhi::create_device(desc);
        gpu = std::make_unique<GpuExportFrames>(*device);
        state.export_frames = gpu.get();
    }
    // The colour frame `n` is drawn in on the GPU: its number's three low bits as red, green and blue
    // (0 or 1: exact through sRGB), and its RGB pixels as read back.
    static rhi::Color color_of(u64 n) {
        return {static_cast<float>(n & 1), static_cast<float>((n >> 1) & 1), static_cast<float>((n >> 2) & 1), 1.0f};
    }
    static std::vector<u8> rgb_of(u64 n, u32 width, u32 height) {
        std::vector<u8> rgb(static_cast<usize>(width) * height * 3);
        for (usize i = 0; i < rgb.size(); i += 3) {
            rgb[i] = (n & 1) != 0 ? 255 : 0;
            rgb[i + 1] = ((n >> 1) & 1) != 0 ? 255 : 0;
            rgb[i + 2] = ((n >> 2) & 1) != 0 ? 255 : 0;
        }
        return rgb;
    }
    // The frame's drawing as main does it after the update: the export's image (when it captures),
    // its readback started before the frame ends.
    void draw() {
        rhi::CommandList* cmd = device != nullptr ? device->begin_frame(nullptr) : nullptr;
        if (exporter.capturing()) {
            if (cmd != nullptr && gpu->target().valid()) {
                rhi::RenderPassDesc pass;
                pass.colors[0] = {gpu->target(), rhi::LoadOp::clear, color_of(exporter.captured())};
                cmd->begin_render_pass(pass);
                cmd->end_render_pass();
                gpu->list = cmd;
            }
            exporter.frame_drawn();
            if (gpu != nullptr) gpu->list = nullptr;
        }
        if (cmd != nullptr) {
            if (gpu_behind) device->hold_gpu_for_polls(1000); // (this frame not done until the next ends)
            device->end_frame();
            GIANT_CHECK(gpu->in_flight() <= k_export_readbacks);
        }
        most_readbacks = std::max(most_readbacks, exporter.readbacks_in_flight());
        GIANT_CHECK(exporter.readbacks_in_flight() <= CutsceneExport::k_readbacks_in_flight);
    }
    // Live GPU resources of the export (its image and readback buffers).
    u32 gpu_live() const {
        u32 n = 0;
        if (device == nullptr) return 0;
        for (const rhi::LiveResourceGroup& g : device->live_resources()) {
            if (std::string_view(g.name) == "cutscene export" || std::string_view(g.name) == "texture readbacks") n += g.count;
        }
        return n;
    }
    // Frame `i`'s PNG in `folder` is the picture drawn for frame i.
    bool png_is_frame(const fs::path& folder, u64 i, u32 width, u32 height) const {
        std::ifstream file(folder / export_frame_name(i), std::ios::binary);
        const std::string bytes((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
        return !bytes.empty() && bytes == encode_png_rgb(width, height, rgb_of(i, width, height));
    }
    // A frame as main has it: the export's step (or the real frame's), commands run in it (`during`:
    // chat, a panel's button: after begin_frame, before the update), the camera, the events, drawn.
    void frame(double real_seconds = 1.0 / 7.0, const std::function<void()>& during = {}) {
        const std::optional<double> step = exporter.begin_frame(cutscenes);
        if (during) during();
        exporter.hold_for_world(arriving);
        if (exporter.settling()) {
            ++settle_asks;
            exporter.settle(busy);
        }
        if (exporter.drawn_not_captured()) ++drawn_not_captured;
        if (exporter.taking_frames()) {
            game_seconds += step.value_or(0.0);
            // (Started in this frame: no step yet. A pre-roll frame: the game steps, the cutscene not.)
            cutscenes.advance(state.scene, exporter.preroll_frame() ? 0.0 : step.value_or(0.0));
        } else {
            cutscenes.update(state.scene, real_seconds);
        }
        cutscenes.apply_camera(state.camera);
        (void)cutscenes.run_fired(commands);
        draw();
    }
    // Frames until it takes no more (at most `most`), then its workers waited for.
    u64 run_out(u64 most = 100000) {
        u64 n = 0;
        const auto began = std::chrono::steady_clock::now();
        while (exporter.taking_frames() && n < most) {
            const u64 taken = exporter.taken(), waits = exporter.waits();
            frame();
            // (Held still for the workers, or while one readies the folder: loop frames are not counted, only a minute
            // in all. On a busy machine a hundred thousand of them pass before a worker has its turn.)
            if (exporter.taken() == taken && (exporter.held() == CutsceneExport::k_frames_in_flight || exporter.waits() != waits) &&
                std::chrono::steady_clock::now() - began < std::chrono::seconds(60)) {
                std::this_thread::sleep_for(std::chrono::microseconds(100));
                continue;
            }
            ++n;
            GIANT_CHECK(exporter.held() <= CutsceneExport::k_frames_in_flight);
        }
        frame(); // (the one that finds them all taken: the cutscene stopped)
        exporter.finish();
        return n;
    }
    // Frames until `done` holds, waiting on the workers by the clock (a slow runner's workers may
    // not have readied the folder in a set number of frames), ten seconds at most.
    template <class Done> void frames_until(const Done& done) {
        const auto began = std::chrono::steady_clock::now();
        while (!done() && std::chrono::steady_clock::now() - began < std::chrono::seconds(10)) {
            frame();
            std::this_thread::sleep_for(std::chrono::microseconds(200));
        }
    }
};

Json simple_cut(world::EntityId id, double seconds = 2.0) {
    // (Its clips at 0.5 s and 1 s, those within its seconds.)
    Json clips = Json::array();
    for (const double t : {0.5, 1.0}) {
        if (t < seconds) clips.push_back({{"t", t}, {"entity", id}, {"clip", t < 0.75 ? "wave" : "sit"}});
    }
    return {{"name", "walk"},
            {"seconds", seconds},
            {"camera", {{{"t", 0}, {"position", {0, 2, 10}}}, {{"t", seconds}, {"position", {10, 2, 10}}}}},
            {"tracks", {{{"entity", id}, {"keys", {{{"t", 0}, {"position", {0, 0, 0}}}, {{"t", seconds}, {"position", {10, 0, 0}}}}}}}},
            {"clips", std::move(clips)}};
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

GIANT_TEST("export pure: ffmpeg's arguments are a vector, each path one argument whatever it holds; BT.709 tagged") {
    ExportJob job;
    job.folder = fs::path("/work/my exports/a \"quoted\"; rm -rf ~");
    job.fps = 24;
    job.width = 1920;
    job.height = 1080;
    job.png = true;
    const fs::path video = job.folder / "walk.part.mp4";
    const std::vector<std::string> colour = {"-vf", "scale=out_color_matrix=bt709:out_range=tv", "-c:v", "libx264", "-preset",
                                             "medium", "-crf", "18", "-pix_fmt", "yuv420p", "-colorspace", "bt709",
                                             "-color_primaries", "bt709", "-color_trc", "iec61966-2-1", "-color_range", "tv"};
    std::vector<std::string> expected = {"-hide_banner", "-nostdin", "-y", "-loglevel", "warning", "-framerate", "24",
                                         "-start_number", "0", "-i", path_to_utf8(job.folder / "frame_%06d.png"), "-i",
                                         path_to_utf8(job.folder / "sound.wav"), "-map", "0:v:0", "-map", "1:a:0", "-frames:v", "48"};
    expected.insert(expected.end(), colour.begin(), colour.end());
    expected.insert(expected.end(), {"-r", "24", "-c:a", "aac", "-b:a", "192k", "-movflags", "+faststart", path_to_utf8(video)});
    GIANT_CHECK(ffmpeg_arguments(job, 48, true, video) == expected);
    const std::vector<std::string> quiet = ffmpeg_arguments(job, 10, false, video);
    GIANT_CHECK(std::find(quiet.begin(), quiet.end(), "1:a:0") == quiet.end());
    GIANT_CHECK(std::find(quiet.begin(), quiet.end(), "aac") == quiet.end());
    GIANT_CHECK(quiet.back() == path_to_utf8(video));
    // Piped: raw RGB frames of its size through ffmpeg's input, the same colour tags.
    job.png = false;
    const std::vector<std::string> piped = ffmpeg_arguments(job, 48, true, video);
    std::vector<std::string> piped_expected = {"-hide_banner", "-nostdin", "-y", "-loglevel", "warning", "-f", "rawvideo", "-pix_fmt",
                                               "rgb24", "-s", "1920x1080", "-framerate", "24", "-i", "pipe:0", "-i",
                                               path_to_utf8(job.folder / "sound.wav"), "-map", "0:v:0", "-map", "1:a:0",
                                               "-frames:v", "48"};
    piped_expected.insert(piped_expected.end(), colour.begin(), colour.end());
    piped_expected.insert(piped_expected.end(), {"-r", "24", "-c:a", "aac", "-b:a", "192k", "-movflags", "+faststart", path_to_utf8(video)});
    GIANT_CHECK(piped == piped_expected);
}

GIANT_TEST("export pure: frame names known, the disk room needed, the limiter round full scale") {
    GIANT_CHECK(is_export_frame_name("frame_000000.png") && is_export_frame_name("frame_1234567.png"));
    for (const char* other : {"frame_00000.png", "frame_00000a.png", "frame_000000.png.bak", "xframe_000000.png", "sound.wav", ".giant_export"}) {
        GIANT_CHECK(!is_export_frame_name(other));
    }
    // PNG frames: half their RGB bytes each; the video a tenth of a byte a pixel a frame; the sound 4 bytes a sample.
    const u64 sound = 60 * 1600 * 4 + 44;
    GIANT_CHECK(export_bytes_needed(100, 100, 60, 30, true, false) == 60 * 15000 + sound);
    GIANT_CHECK(export_bytes_needed(100, 100, 60, 30, false, true) == 60 * 1000 + sound);
    GIANT_CHECK(export_bytes_needed(7680, 4320, 36000, 60, true, true) > u64{500} << 30); // (8K PNGs for 10 minutes: past half a terabyte)
    // Up to -1 dBFS as it is; above, bent towards full scale, never past it, always rising.
    GIANT_CHECK(soft_limit(0.5f) == 0.5f && soft_limit(-0.8f) == -0.8f && soft_limit(k_soft_limit_knee) == k_soft_limit_knee);
    float last = 0.0f;
    for (float x = 0.0f; x < 8.0f; x += 0.01f) {
        const float y = soft_limit(x);
        GIANT_CHECK(y >= last && y <= 1.0f && y <= x + 1e-6f);
        GIANT_CHECK(soft_limit(-x) == -y);
        last = y;
    }
    GIANT_CHECK(soft_limit(1.0f) > 0.95f && soft_limit(1.0f) < 1.0f);
    GIANT_CHECK(soft_limit(std::nanf("")) == 0.0f);
    // (Continuous at the knee: just past it, barely bent.)
    GIANT_CHECK(std::fabs(soft_limit(k_soft_limit_knee + 1e-4f) - (k_soft_limit_knee + 1e-4f)) < 1e-6f);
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
    f.frames_until([&] { return f.exporter.world_waits() >= 5; }); // (after its folder is readied on a worker)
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

GIANT_TEST("export on the GPU (null device): each frame read back a frame later, in order, drained after the last; its buffers let go") {
    Fixture f("gpu_order");
    f.use_gpu();
    f.gpu_behind = true; // (as D3D12: a frame's copy is done once the next frame is sent)
    const world::EntityId id = f.entity({0, 0, 0});
    GIANT_CHECK(f.run("set_cutscene", simple_cut(id)).ok);
    GIANT_CHECK(f.gpu_live() == 0);
    GIANT_CHECK(f.run("export_cutscene", {{"name", "walk"}, {"fps", 30}, {"width", 34}, {"height", 18}, {"video", false}}).ok);
    // The image and three readback buffers made as it starts (none on a frame).
    GIANT_CHECK(f.gpu_live() == 1 + k_export_readbacks);
    GIANT_CHECK(f.gpu->readback_bytes() == k_export_readbacks * rhi::readback_bytes(rhi::Format::rgba8_srgb, 34, 18));
    bool behind = false;
    u64 loop_frames = 0;
    while (f.exporter.taking_frames() && loop_frames < 100000) {
        f.frame();
        ++loop_frames;
        behind = behind || f.exporter.taken() < f.exporter.captured();
        GIANT_CHECK(f.exporter.held() <= CutsceneExport::k_frames_in_flight);
        if (f.exporter.taking_frames() && f.exporter.held() == CutsceneExport::k_frames_in_flight) {
            std::this_thread::sleep_for(std::chrono::microseconds(100)); // (the workers behind)
        }
    }
    GIANT_CHECK(behind); // (frames were drawn while one was still on its way back)
    // Every frame captured: the cutscene stopped and the view handed back, while the last readback
    // is still in flight; it is read on a frame after, then the image and buffers let go.
    GIANT_CHECK(!f.cutscenes.playing());
    GIANT_CHECK(f.exporter.captured() == 60);
    const u64 taken_at_stop = f.exporter.taken();
    GIANT_CHECK(taken_at_stop < 60 && f.exporter.phase() == CutsceneExport::Phase::finishing);
    GIANT_CHECK(f.gpu_live() == 1 + k_export_readbacks);
    for (int i = 0; i < 200 && f.exporter.running(); ++i) {
        f.frame();
        std::this_thread::sleep_for(std::chrono::microseconds(200));
    }
    GIANT_CHECK(f.exporter.phase() == CutsceneExport::Phase::done);
    GIANT_CHECK(f.exporter.taken() == 60 && f.exporter.written() == 60 && f.exporter.readbacks_in_flight() == 0);
    GIANT_CHECK(f.gpu_live() == 0 && !f.gpu->target().valid());
    // Each PNG is its own frame's picture: handed on in frame order.
    const fs::path folder = f.dir / "exports" / "walk";
    for (u64 i = 0; i < 60; ++i) GIANT_CHECK(f.png_is_frame(folder, i, 34, 18));
    GIANT_CHECK(f.run("get_export_state").value["readbacks"] == 0);
}

GIANT_TEST("export on the GPU (null device): a readback not done for K looks waits; at most three in flight; nothing dropped") {
    Fixture f("gpu_held");
    f.use_gpu();
    const world::EntityId id = f.entity({0, 0, 0});
    GIANT_CHECK(f.run("set_cutscene", simple_cut(id, 1.0)).ok);
    GIANT_CHECK(f.run("export_cutscene", {{"name", "walk"}, {"fps", 30}, {"width", 16}, {"height", 16}, {"video", false}}).ok);
    f.frames_until([&] { return f.exporter.captured() >= 1; }); // (its folder readied on a worker first)
    f.frame(); // (frame 0 read; time stepped to frame 1's)
    GIANT_CHECK(f.exporter.readbacks_in_flight() == 0);
    // The GPU stuck for the next 40 looks: frames go on being drawn and stepped while three are in
    // flight, then the game is held still (no fourth captured), none read.
    f.device->hold_gpu_for_polls(40);
    const u64 taken = f.exporter.taken();
    const u64 waits = f.exporter.waits();
    for (int i = 0; i < 12; ++i) f.frame();
    GIANT_CHECK(f.exporter.taken() == taken);
    GIANT_CHECK(f.exporter.readbacks_in_flight() == CutsceneExport::k_readbacks_in_flight);
    GIANT_CHECK(f.gpu->in_flight() == k_export_readbacks);
    GIANT_CHECK(f.exporter.waits() > waits);
    const double held_at = f.cutscenes.time();
    f.frame();
    GIANT_CHECK(f.cutscenes.time() == held_at); // (held still: no step past three in flight)
    // Once the GPU passed them they are read, oldest first, and it goes on to the end.
    f.run_out();
    GIANT_CHECK(f.exporter.phase() == CutsceneExport::Phase::done);
    GIANT_CHECK(f.exporter.written() == 30 && f.most_readbacks == CutsceneExport::k_readbacks_in_flight);
    for (u64 i = 0; i < 30; ++i) GIANT_CHECK(f.png_is_frame(f.dir / "exports" / "walk", i, 16, 16));
}

GIANT_TEST("export on the GPU (null device): cancelled with readbacks in flight, they are dropped and their buffers let go") {
    Fixture f("gpu_cancel");
    f.use_gpu();
    const world::EntityId id = f.entity({0, 0, 0});
    GIANT_CHECK(f.run("set_cutscene", simple_cut(id)).ok);
    GIANT_CHECK(f.run("export_cutscene", {{"name", "walk"}, {"width", 32}, {"height", 32}, {"video", false}}).ok);
    f.frames_until([&] { return f.exporter.captured() >= 2; });
    f.device->hold_gpu_for_polls(1000000); // (the GPU stuck: what is in flight stays so)
    f.frames_until([&] { return f.exporter.readbacks_in_flight() == CutsceneExport::k_readbacks_in_flight; });
    GIANT_CHECK(f.exporter.readbacks_in_flight() == CutsceneExport::k_readbacks_in_flight);
    const u64 taken = f.exporter.taken();
    GIANT_CHECK(f.run("cancel_export").value["cancelled"] == true);
    GIANT_CHECK(!f.cutscenes.playing());
    // At once: no wait for the GPU; the device frees the buffers once it is done with them.
    GIANT_CHECK(f.gpu_live() == 0 && f.gpu->in_flight() == 0 && !f.gpu->target().valid());
    // The state says none are on their way back: they were dropped.
    GIANT_CHECK(f.exporter.readbacks_in_flight() == 0);
    GIANT_CHECK(f.run("get_export_state").value["readbacks"] == 0);
    f.exporter.finish();
    GIANT_CHECK(f.exporter.phase() == CutsceneExport::Phase::cancelled);
    GIANT_CHECK(f.exporter.taken() == taken && f.exporter.written() <= taken);
    for (int i = 0; i < 5; ++i) f.frame(); // (frames go on; nothing of it read or written later)
    GIANT_CHECK(f.exporter.taken() == taken && f.exporter.written() <= taken);
    // Another export after it starts clean.
    f.device->wait_idle();
    GIANT_CHECK(f.run("export_cutscene", {{"name", "walk"}, {"to", 0.5}, {"width", 32}, {"height", 32}, {"folder", "again"}, {"video", false}}).ok);
    f.run_out();
    GIANT_CHECK(f.exporter.phase() == CutsceneExport::Phase::done && f.exporter.written() == 15);
    for (u64 i = 0; i < 15; ++i) GIANT_CHECK(f.png_is_frame(f.dir / "again", i, 32, 32));
    GIANT_CHECK(f.gpu_live() == 0);
}

GIANT_TEST("export on the GPU (null device): the readbacks still in flight at the end are waited for only by finish") {
    Fixture f("gpu_drain");
    f.use_gpu();
    const world::EntityId id = f.entity({0, 0, 0});
    GIANT_CHECK(f.run("set_cutscene", simple_cut(id)).ok);
    // Three frames: all in flight at once with the GPU stuck.
    GIANT_CHECK(f.run("export_cutscene", {{"name", "walk"}, {"fps", 30}, {"to", 0.1}, {"width", 16}, {"height", 16}, {"video", false}}).ok);
    GIANT_CHECK(f.exporter.frames() == 3);
    f.device->hold_gpu_for_polls(1000000);
    f.frames_until([&] { return !f.exporter.taking_frames(); });
    GIANT_CHECK(f.exporter.captured() == 3 && f.exporter.taken() == 0 && !f.cutscenes.playing());
    for (int i = 0; i < 10; ++i) f.frame(); // (game frames never wait: it stays finishing)
    GIANT_CHECK(f.exporter.phase() == CutsceneExport::Phase::finishing && f.exporter.taken() == 0);
    GIANT_CHECK(f.gpu_live() == 1 + k_export_readbacks);
    f.exporter.finish(); // (tools and tests: waits for the GPU, then the workers)
    GIANT_CHECK(f.exporter.phase() == CutsceneExport::Phase::done);
    GIANT_CHECK(f.exporter.taken() == 3 && f.exporter.written() == 3 && f.gpu_live() == 0);
    for (u64 i = 0; i < 3; ++i) GIANT_CHECK(f.png_is_frame(f.dir / "exports" / "walk", i, 16, 16));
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
    // main drives it, the frames drawn on the null device with the GPU a frame behind (as D3D12): the
    // exporter's work on the main thread timed (begin_frame: the frames the GPU is done with read
    // into buffers and handed over; frame_drawn: the readback recorded), the frames held and the
    // readbacks in flight counted.
    f.use_gpu();
    f.gpu_behind = true;
    const ai::CommandResult r = f.run("export_cutscene", {{"name", "huge"}, {"fps", 60}, {"width", 16}, {"height", 16}, {"video", false}});
    GIANT_CHECK(r.ok);
    if (!r.ok) return;
    GIANT_CHECK(r.value["frames"] == 36000);
    double most_ms = 0.0, total_ms = 0.0;
    u64 timed = 0;
    std::vector<double> each;
    each.reserve(80000);
    u32 most_held = 0, most_readbacks = 0;
    usize most_bytes = 0;
    const auto all_began = std::chrono::steady_clock::now();
    while (f.exporter.taking_frames()) {
        const auto t0 = std::chrono::steady_clock::now();
        const std::optional<double> step = f.exporter.begin_frame(f.cutscenes);
        const auto t1 = std::chrono::steady_clock::now();
        if (step) f.cutscenes.advance(f.state.scene, *step);
        f.cutscenes.apply_camera(f.state.camera);
        (void)f.cutscenes.run_fired(f.commands);
        rhi::CommandList* cmd = f.device->begin_frame(nullptr);
        const bool capturing = f.exporter.capturing() && cmd != nullptr;
        if (capturing) {
            rhi::RenderPassDesc pass;
            pass.colors[0] = {f.gpu->target(), rhi::LoadOp::clear, Fixture::color_of(f.exporter.captured())};
            cmd->begin_render_pass(pass);
            cmd->end_render_pass();
            f.gpu->list = cmd;
        }
        const auto t2 = std::chrono::steady_clock::now();
        if (capturing) f.exporter.frame_drawn();
        const auto t3 = std::chrono::steady_clock::now();
        f.gpu->list = nullptr;
        if (cmd != nullptr) {
            f.device->hold_gpu_for_polls(1000); // (a frame behind)
            f.device->end_frame();
        }
        most_readbacks = std::max(most_readbacks, f.exporter.readbacks_in_flight());
        const double ms = std::chrono::duration<double, std::milli>((t1 - t0) + (t3 - t2)).count();
        each.push_back(ms);
        most_ms = std::max(most_ms, ms);
        total_ms += ms;
        ++timed;
        most_held = std::max(most_held, f.exporter.held());
        most_bytes = std::max(most_bytes, f.exporter.held_bytes());
    }
    const u64 drain_began = timed;
    // (The last readbacks read on the frames after the cutscene stopped, as the workers free buffers.)
    const auto drain_start = std::chrono::steady_clock::now();
    while (f.exporter.taken() < f.exporter.frames() && f.exporter.running() &&
           std::chrono::steady_clock::now() - drain_start < std::chrono::seconds(60)) {
        f.frame();
        ++timed;
        if (f.exporter.held() == CutsceneExport::k_frames_in_flight) std::this_thread::sleep_for(std::chrono::microseconds(100));
    }
    const u64 drain_frames = timed - drain_began;
    GIANT_CHECK(f.exporter.taken() == 36000);
    f.exporter.finish();
    const double all_s = std::chrono::duration<double>(std::chrono::steady_clock::now() - all_began).count();
    std::sort(each.begin(), each.end());
    const double p99 = each.empty() ? 0.0 : each[each.size() * 99 / 100];
    std::printf("  export at the caps: 36000 frames over %llu loop frames (%.2f a frame; %llu after the last was drawn) in "
                "%.1f s; the exporter on the main thread %.4f ms a frame on average, %.4f ms at the 99th percentile, %.3f ms "
                "at most; %u frames held at most (%zu bytes of pixels kept), %u readbacks in flight at most; %llu waits for "
                "a readback; %zu events run\n",
                static_cast<unsigned long long>(timed), static_cast<double>(timed) / 36000.0,
                static_cast<unsigned long long>(drain_frames), all_s, total_ms / static_cast<double>(std::max<usize>(each.size(), 1)), p99,
                most_ms, most_held, most_bytes, most_readbacks, static_cast<unsigned long long>(f.exporter.waits()), f.ran.size());
    GIANT_CHECK(f.exporter.phase() == CutsceneExport::Phase::done);
    GIANT_CHECK(f.exporter.written() == 36000);
    GIANT_CHECK(most_held <= CutsceneExport::k_frames_in_flight);
    GIANT_CHECK(most_readbacks >= 1 && most_readbacks <= CutsceneExport::k_readbacks_in_flight);
    GIANT_CHECK(f.gpu_live() == 0); // (the image and readbacks let go once drained)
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
    f.frames_until([&] { return f.exporter.taken() >= 2; }); // (its folder readied on a worker first)
    const ExportProgress during = export_progress(f.exporter);
    GIANT_CHECK(std::string(during.words.data()).starts_with("frame ") && during.done > 0.0f && during.done < 1.0f);
    f.run_out();
    const ExportProgress done = export_progress(f.exporter);
    GIANT_CHECK(done.done == 1.0f && std::string(done.words.data()).starts_with("done"));
    GIANT_CHECK(fs::exists(f.dir / "from panel" / "frame_000089.png"));
}

GIANT_TEST("export sound: one made before `from` still sounding is heard from its middle; one over by then is not") {
    Fixture f("before");
    Json c = {{"name", "late"},
              {"seconds", 4},
              {"camera", {{{"t", 0}, {"position", {0, 0, 0}}}, {{"t", 4}, {"position", {0, 0, 0}}}}},
              {"sounds", {{{"t", 0.2}, {"sound", "short"}, {"at", {0, 0, 0}}},   // over at 0.21 s
                          {{"t", 0.3}, {"sound", "long"}, {"at", {0, 0, 0}}},    // sounds until 0.8 s
                          {{"t", 0.4}, {"sound", "nothing"}, {"at", {0, 0, 0}}}, // (not loaded: before `from`, not counted)
                          {{"t", 1.0}, {"sound", "short"}, {"at", {0, 0, 0}}}}}};
    GIANT_CHECK(f.run("set_cutscene", c).ok);
    const auto short_sound = sound_of(std::vector<float>(480, 0.5f));
    std::vector<float> ramp(24000);
    for (usize i = 0; i < ramp.size(); ++i) ramp[i] = static_cast<float>(i) / 24000.0f;
    const auto long_sound = sound_of(ramp);
    SoundtrackSource source;
    source.sound = [&](const std::string& name) -> std::shared_ptr<const audio::Sound> {
        if (name == "short") return short_sound;
        if (name == "long") return long_sound;
        return nullptr;
    };
    u32 missing = 7;
    const std::vector<SoundtrackVoice> v = soundtrack_voices(f.state.scene.cutscenes[0], f.state.scene, 0.5, 4.0, source, &missing);
    GIANT_CHECK(missing == 0);
    GIANT_CHECK(v.size() == 2);
    if (v.size() != 2) return;
    GIANT_CHECK(v[0].sound == long_sound && near(v[0].start, -0.2, 1e-9));
    GIANT_CHECK(v[1].sound == short_sound && near(v[1].start, 0.5, 1e-9));
    // Mixed from its middle: frame 0 of the track is 0.2 s into it.
    std::vector<float> out(2 * 4, 0.0f);
    mix_soundtrack(v, 0, 4, out.data());
    GIANT_CHECK_NEAR(out[0] / v[0].left, 9600.0f / 24000.0f, 1e-4f);
}

GIANT_TEST("export sound: a loud mix is limited softly below full scale, not clipped") {
    const fs::path dir = fresh_dir("limit");
    SoundtrackVoice v{sound_of(std::vector<float>(4800, 0.5f)), 0.0, 1.0f, 2.0f, 0.5f}; // (left 1.0 mixed, right 0.25)
    GIANT_CHECK(write_soundtrack(dir / "sound.wav", std::span<const SoundtrackVoice>(&v, 1), 4800).empty());
    std::ifstream in(dir / "sound.wav", std::ios::binary);
    const std::string bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    const auto sample = [&](usize i) { return static_cast<i16>(static_cast<u8>(bytes[44 + 2 * i]) | (static_cast<u8>(bytes[45 + 2 * i]) << 8)); };
    GIANT_CHECK(std::abs(sample(200) - static_cast<int>(std::lround(soft_limit(1.0f) * 32767.0f))) <= 1);
    GIANT_CHECK(sample(200) < 32000);                                         // (not at full scale)
    GIANT_CHECK(std::abs(sample(201) - static_cast<int>(std::lround(0.25 * 32767))) <= 1); // (quiet: untouched)
    in.close();
    std::error_code ec;
    fs::remove_all(dir, ec);
}

GIANT_TEST("export started inside a frame (a command after begin_frame): frame 0 at `from`, nothing fired live, no frame repeated") {
    Fixture f("midframe");
    const world::EntityId id = f.entity({0, 0, 0});
    GIANT_CHECK(f.run("set_cutscene", simple_cut(id)).ok);
    for (int i = 0; i < 3; ++i) f.frame(); // (the editor running before)
    bool started = false;
    // A frame of a fifth of a second (long: past the clip at 0.5 s if it were played from 0.4).
    f.frame(0.2, [&] {
        started = f.run("export_cutscene", {{"name", "walk"}, {"from", 0.4}, {"width", 32}, {"height", 32}, {"video", false}}).ok;
    });
    GIANT_CHECK(started);
    GIANT_CHECK(near(f.cutscenes.time(), 0.4, 0.0)); // (not moved by the frame's own seconds)
    GIANT_CHECK(f.ran.empty());
    f.run_out();
    GIANT_CHECK(f.exporter.phase() == CutsceneExport::Phase::done);
    GIANT_CHECK(f.frames.times.size() == 48);
    for (usize i = 0; i < f.frames.times.size(); ++i) GIANT_CHECK(f.frames.times[i] == export_frame_time(0.4, 30, i));
    // Each clip ran on the step that passed it (a step from a to b fires [a, b)), drawn in that frame.
    const auto passing = [](double t) {
        u64 i = 0;
        while (export_frame_time(0.4, 30, i) <= t) ++i;
        return i;
    };
    GIANT_CHECK(f.ran.size() == 2 && f.ran_at.size() == 2);
    if (f.ran_at.size() == 2) GIANT_CHECK(f.ran_at[0] == passing(0.5) && f.ran_at[1] == passing(1.0));
}

GIANT_TEST("export: a frame is drawn only at its time; the cutscene moved by anything else fails it, said why") {
    Fixture f("moved");
    const world::EntityId id = f.entity({0, 0, 0});
    GIANT_CHECK(f.run("set_cutscene", simple_cut(id)).ok);
    GIANT_CHECK(f.run("export_cutscene", {{"name", "walk"}, {"width", 32}, {"height", 32}, {"video", false}}).ok);
    for (int i = 0; i < 6; ++i) f.frame();
    const u64 taken = f.exporter.taken();
    f.cutscenes.advance(f.state.scene, 0.2); // (as a step from outside the export would: past its next frame)
    f.run_out();
    if (f.exporter.last_error().find("moved by") == std::string::npos) std::printf("  moved: %s\n", f.exporter.last_error().c_str());
    GIANT_CHECK(f.exporter.phase() == CutsceneExport::Phase::failed);
    GIANT_CHECK(f.exporter.taken() <= taken + 1);
    GIANT_CHECK(f.exporter.last_error().find("moved by something other than the export") != std::string::npos);
    GIANT_CHECK(!f.cutscenes.playing());
}

GIANT_TEST("export: step_cutscene and the cutscene edits are refused while it takes frames, allowed after") {
    Fixture f("refused");
    const world::EntityId id = f.entity({0, 0, 0});
    GIANT_CHECK(f.run("set_cutscene", simple_cut(id, 0.5)).ok);
    GIANT_CHECK(f.run("export_cutscene", {{"name", "walk"}, {"width", 32}, {"height", 32}, {"video", false}}).ok);
    f.frame();
    const std::vector<std::pair<const char*, Json>> edits = {
        {"step_cutscene", {{"seconds", 0.1}}},
        {"set_cutscene", simple_cut(id, 0.5)},
        {"change_cutscene", {{"name", "walk"}, {"seconds", 3.0}}},
        {"set_cutscene_key", {{"name", "walk"}, {"t", 0.25}, {"position", {1, 2, 3}}}},
        {"remove_cutscene_key", {{"name", "walk"}, {"t", 0.0}}},
        {"key_camera_here", {{"name", "walk"}, {"t", 0.1}}},
        {"remove_cutscene", {{"name", "walk"}}}};
    for (const auto& [name, args] : edits) {
        const ai::CommandResult r = f.run(name, args);
        GIANT_CHECK(!r.ok);
        GIANT_CHECK(r.error.find("export") != std::string::npos);
        if (r.error.find("export") == std::string::npos) std::printf("  %s: %s\n", name, r.error.c_str());
    }
    GIANT_CHECK(f.state.scene.cutscenes.size() == 1 && f.state.scene.cutscenes[0].seconds == 0.5);
    f.run_out();
    GIANT_CHECK(f.exporter.phase() == CutsceneExport::Phase::done);
    GIANT_CHECK(f.run("change_cutscene", {{"name", "walk"}, {"seconds", 3.0}}).ok);
}

GIANT_TEST("export: an undo or redo of its cutscene while it takes frames fails it, said why; another's does not") {
    Fixture f("undone");
    const world::EntityId id = f.entity({0, 0, 0});
    GIANT_CHECK(f.run("set_cutscene", simple_cut(id, 0.5)).ok);
    GIANT_CHECK(f.run("change_cutscene", {{"name", "walk"}, {"seconds", 1.0}}).ok);
    GIANT_CHECK(f.run("export_cutscene", {{"name", "walk"}, {"width", 32}, {"height", 32}, {"video", false}}).ok);
    for (int i = 0; i < 6; ++i) f.frame();
    GIANT_CHECK(f.exporter.taking_frames());
    GIANT_CHECK(f.run("undo").ok); // (not refused: undo is the scene's)
    GIANT_CHECK(f.state.scene.cutscenes[0].seconds == 0.5);
    f.exporter.finish();
    GIANT_CHECK(f.exporter.phase() == CutsceneExport::Phase::failed);
    GIANT_CHECK(f.exporter.last_error().find("the cutscene was changed while its frames were taken") != std::string::npos);
    GIANT_CHECK(!f.cutscenes.playing());
    // Redo, the same.
    GIANT_CHECK(f.run("export_cutscene", {{"name", "walk"}, {"width", 32}, {"height", 32}, {"video", false}}).ok);
    f.frame();
    GIANT_CHECK(f.run("redo").ok && f.state.scene.cutscenes[0].seconds == 1.0);
    f.exporter.finish();
    GIANT_CHECK(f.exporter.phase() == CutsceneExport::Phase::failed);
    GIANT_CHECK(f.exporter.last_error().find("changed while its frames were taken") != std::string::npos);
    // Another cutscene's undo: the export goes on.
    GIANT_CHECK(f.run("set_cutscene", [&] {
                     Json c = simple_cut(id, 0.5);
                     c["name"] = "other";
                     return c;
                 }())
                    .ok);
    GIANT_CHECK(f.run("export_cutscene", {{"name", "walk"}, {"width", 32}, {"height", 32}, {"video", false}}).ok);
    f.frame();
    GIANT_CHECK(f.run("undo").ok && f.state.scene.cutscenes.size() == 1);
    f.run_out();
    GIANT_CHECK(f.exporter.phase() == CutsceneExport::Phase::done);
}

GIANT_TEST("export: the events its step passed all run before its frame is drawn (more than a frame's 32)") {
    Fixture f("queued");
    const world::EntityId id = f.entity({0, 0, 0});
    Json c = simple_cut(id);
    c["clips"] = Json::array();
    for (int i = 0; i < 70; ++i) c["clips"].push_back({{"t", 0.5}, {"entity", id}, {"clip", "wave"}});
    GIANT_CHECK(f.run("set_cutscene", c).ok);
    GIANT_CHECK(f.run("export_cutscene", {{"name", "walk"}, {"width", 32}, {"height", 32}, {"video", false}}).ok);
    f.run_out();
    GIANT_CHECK(f.exporter.phase() == CutsceneExport::Phase::done);
    GIANT_CHECK(f.ran.size() == 70);
    // (All on the frame at 0.5 s: frame 15's step passes it... frame 16 drawn after every one ran.)
    GIANT_CHECK(std::all_of(f.ran_at.begin(), f.ran_at.end(), [](u64 at) { return at == 16; }));
    GIANT_CHECK(f.frames.times.size() == 60);
}

GIANT_TEST("export folders: new, empty or an export's (marked); another's refused; old frames cleared; supersampling") {
    Fixture f("folders");
    const world::EntityId id = f.entity({0, 0, 0});
    GIANT_CHECK(f.run("set_cutscene", simple_cut(id, 0.2)).ok);
    // Someone's files: refused, nothing written there.
    fs::create_directories(f.dir / "mine");
    {
        std::ofstream(f.dir / "mine" / "notes.txt") << "mine";
    }
    const ai::CommandResult refused = f.run("export_cutscene", {{"name", "walk"}, {"folder", "mine"}, {"width", 32}, {"height", 32}});
    GIANT_CHECK(!refused.ok && refused.error.find("other files") != std::string::npos);
    GIANT_CHECK(!fs::exists(f.dir / "mine" / k_export_marker) && !fs::exists(f.dir / "mine" / "sound.wav"));
    // An empty one: taken, and marked.
    fs::create_directories(f.dir / "empty");
    GIANT_CHECK(f.run("export_cutscene", {{"name", "walk"}, {"folder", "empty"}, {"width", 32}, {"height", 32}, {"video", false}}).ok);
    f.run_out();
    GIANT_CHECK(fs::is_regular_file(f.dir / "empty" / k_export_marker));
    GIANT_CHECK(fs::exists(f.dir / "empty" / "frame_000005.png") && !fs::exists(f.dir / "empty" / "frame_000006.png"));
    // Marked: an old frame past this export's last is cleared first; other files stay.
    {
        std::ofstream(f.dir / "empty" / "frame_000099.png") << "old";
        std::ofstream(f.dir / "empty" / "notes.txt") << "kept";
    }
    const ai::CommandResult again =
        f.run("export_cutscene", {{"name", "walk"}, {"folder", "empty"}, {"width", 32}, {"height", 32}, {"video", false}, {"supersampling", 1.5}});
    GIANT_CHECK(again.ok);
    if (again.ok) GIANT_CHECK(again.value["supersampling"] == 1.5 && again.value["frames_kept"] == "png");
    f.run_out();
    GIANT_CHECK(f.exporter.phase() == CutsceneExport::Phase::done);
    GIANT_CHECK(!fs::exists(f.dir / "empty" / "frame_000099.png") && fs::exists(f.dir / "empty" / "notes.txt"));
    GIANT_CHECK(!f.run("export_cutscene", {{"name", "walk"}, {"folder", "x"}, {"supersampling", 3}}).ok);
    // frames "none" needs ffmpeg and video.
    GIANT_CHECK(!f.run("export_cutscene", {{"name", "walk"}, {"folder", "y"}, {"frames", "none"}, {"width", 32}, {"height", 32}}).ok);
    // PNGs are RGB (colour type 2).
    std::ifstream png(f.dir / "empty" / "frame_000000.png", std::ios::binary);
    const std::string head((std::istreambuf_iterator<char>(png)), std::istreambuf_iterator<char>());
    GIANT_CHECK(head.size() > 26 && static_cast<u8>(head[25]) == 2);
}

#if !defined(_WIN32)
GIANT_TEST("export: nothing is written through a link at a file's path (sound.wav, a frame, ffmpeg.log)") {
    Fixture f("links");
    const world::EntityId id = f.entity({0, 0, 0});
    GIANT_CHECK(f.run("set_cutscene", simple_cut(id, 0.2)).ok);
    GIANT_CHECK(f.run("export_cutscene", {{"name", "walk"}, {"folder", "out"}, {"width", 32}, {"height", 32}, {"video", false}}).ok);
    f.run_out();
    const fs::path out = f.dir / "out";
    const fs::path outside = fresh_dir("links_target");
    {
        std::ofstream(outside / "precious") << "precious";
    }
    const auto untouched = [&] {
        std::ifstream in(outside / "precious");
        const std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        return text == "precious";
    };
    // sound.wav a link out: refused when written.
    fs::remove(out / "sound.wav");
    fs::create_symlink(outside / "precious", out / "sound.wav");
    GIANT_CHECK(f.run("export_cutscene", {{"name", "walk"}, {"folder", "out"}, {"width", 32}, {"height", 32}, {"video", false}}).ok);
    f.run_out();
    GIANT_CHECK(f.exporter.phase() == CutsceneExport::Phase::failed && f.exporter.last_error().find("link") != std::string::npos);
    GIANT_CHECK(untouched());
    fs::remove(out / "sound.wav");
    // A frame's name a link: left by the clearing, refused when written.
    fs::remove(out / "frame_000002.png");
    fs::create_symlink(outside / "precious", out / "frame_000002.png");
    GIANT_CHECK(f.run("export_cutscene", {{"name", "walk"}, {"folder", "out"}, {"width", 32}, {"height", 32}, {"video", false}}).ok);
    f.run_out();
    GIANT_CHECK(f.exporter.phase() == CutsceneExport::Phase::failed && f.exporter.last_error().find("link") != std::string::npos);
    GIANT_CHECK(untouched());
    fs::remove(out / "frame_000002.png");
    // The marker a link: refused at the start.
    fs::remove(out / k_export_marker);
    fs::create_symlink(outside / "precious", out / k_export_marker);
    GIANT_CHECK(!f.run("export_cutscene", {{"name", "walk"}, {"folder", "out"}, {"width", 32}, {"height", 32}, {"video", false}}).ok);
    fs::remove(out / k_export_marker);
    {
        std::ofstream(out / k_export_marker) << "marked";
    }
    // ffmpeg.log a link (the video made after the frames): refused.
    fs::create_symlink(outside / "precious", out / "ffmpeg.log");
    const fs::path fake = f.dir / "fake_ffmpeg";
    {
        std::ofstream(fake) << "#!/bin/sh\nexit 0\n";
    }
    fs::permissions(fake, fs::perms::owner_all);
    f.exporter.find_ffmpeg = [fake] { return fake; };
    GIANT_CHECK(f.run("export_cutscene", {{"name", "walk"}, {"folder", "out"}, {"width", 32}, {"height", 32}, {"frames", "png"}}).ok);
    f.run_out();
    GIANT_CHECK(f.exporter.phase() == CutsceneExport::Phase::failed && f.exporter.last_error().find("link") != std::string::npos);
    GIANT_CHECK(untouched());
    std::error_code ec;
    fs::remove_all(outside, ec);
}

GIANT_TEST("export video: ffmpeg writes <name>.part.mp4, renamed once it succeeded, removed when it failed") {
    Fixture f("part");
    const world::EntityId id = f.entity({0, 0, 0});
    GIANT_CHECK(f.run("set_cutscene", simple_cut(id, 0.3)).ok);
    // A stand-in: reads what it is fed to the end, writes its last argument (the video), exits as told.
    const auto stand_in = [&](const char* name, int code) {
        const fs::path script = f.dir / name;
        std::ofstream(script) << "#!/bin/sh\nfor a; do last=\"$a\"; done\ncat > /dev/null\necho video > \"$last\"\nexit " << code << "\n";
        fs::permissions(script, fs::perms::owner_all);
        return script;
    };
    const fs::path fails = stand_in("fails", 1), works = stand_in("works", 0);
    f.exporter.find_ffmpeg = [fails] { return fails; };
    ai::CommandResult r = f.run("export_cutscene", {{"name", "walk"}, {"width", 32}, {"height", 32}});
    GIANT_CHECK(r.ok && r.value["frames_kept"] == "none"); // (ffmpeg there: piped by default)
    f.run_out();
    GIANT_CHECK(f.exporter.phase() == CutsceneExport::Phase::failed && f.exporter.video() == CutsceneExport::Video::failed);
    GIANT_CHECK(f.exporter.last_error().find("exit code 1") != std::string::npos);
    const fs::path folder = f.dir / "exports" / "walk";
    GIANT_CHECK(!fs::exists(folder / "walk.part.mp4") && !fs::exists(folder / "walk.mp4"));
    GIANT_CHECK(!fs::exists(folder / "frame_000000.png")); // (piped: no frame files)
    GIANT_CHECK(f.exporter.written() == 9 && f.exporter.held() == 0);
    f.exporter.find_ffmpeg = [works] { return works; };
    GIANT_CHECK(f.run("export_cutscene", {{"name", "walk"}, {"width", 32}, {"height", 32}}).ok);
    f.run_out();
    GIANT_CHECK(f.exporter.phase() == CutsceneExport::Phase::done && f.exporter.video() == CutsceneExport::Video::made);
    GIANT_CHECK(fs::exists(folder / "walk.mp4") && !fs::exists(folder / "walk.part.mp4"));
    // Cancelled while piping: ffmpeg killed, no video left.
    GIANT_CHECK(fs::remove(folder / "walk.mp4"));
    GIANT_CHECK(f.run("export_cutscene", {{"name", "walk"}, {"width", 32}, {"height", 32}}).ok);
    for (int i = 0; i < 4; ++i) f.frame();
    GIANT_CHECK(f.run("cancel_export").ok);
    f.exporter.finish();
    GIANT_CHECK(f.exporter.phase() == CutsceneExport::Phase::cancelled);
    GIANT_CHECK(!fs::exists(folder / "walk.part.mp4") && !fs::exists(folder / "walk.mp4"));
    GIANT_CHECK(f.exporter.held() == 0);
}

GIANT_TEST("export video: cancelled while ffmpeg reads nothing and runs on, it is killed at once (no hang)") {
    Fixture f("deaf");
    const world::EntityId id = f.entity({0, 0, 0});
    GIANT_CHECK(f.run("set_cutscene", simple_cut(id, 1.0)).ok);
    // A stand-in that never reads the frames, nor ends (a frame fills the pipe: its write waits).
    const fs::path deaf = f.dir / "deaf";
    std::ofstream(deaf) << "#!/bin/sh\nexec sleep 30\n";
    fs::permissions(deaf, fs::perms::owner_all);
    f.exporter.find_ffmpeg = [deaf] { return deaf; };
    GIANT_CHECK(f.run("export_cutscene", {{"name", "walk"}, {"width", 256}, {"height", 256}}).ok);
    f.frames_until([&] { return f.exporter.taken() >= 1; });
    GIANT_CHECK(f.exporter.taken() >= 1);
    const auto began = std::chrono::steady_clock::now();
    GIANT_CHECK(f.run("cancel_export").ok);
    f.exporter.finish();
    const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - began).count();
    std::printf("  cancel with ffmpeg stuck: done in %.1f ms\n", ms);
    GIANT_CHECK(ms < 2000.0);
    GIANT_CHECK(f.exporter.phase() == CutsceneExport::Phase::cancelled);
    GIANT_CHECK(!fs::exists(f.dir / "exports" / "walk" / "walk.part.mp4"));
    // Its destructor too: one under way with ffmpeg stuck goes at once.
    const auto again = std::chrono::steady_clock::now();
    {
        CutsceneExport e;
        e.find_ffmpeg = [deaf] { return deaf; };
        f.state.cutscene_export = &e;
        GIANT_CHECK(f.run("export_cutscene", {{"name", "walk"}, {"width", 256}, {"height", 256}}).ok);
        for (int i = 0; i < 20; ++i) {
            const std::optional<double> step = e.begin_frame(f.cutscenes);
            f.cutscenes.advance(f.state.scene, step.value_or(0.0));
            if (e.capturing()) e.frame_drawn();
        }
        f.state.cutscene_export = &f.exporter;
    }
    GIANT_CHECK(std::chrono::steady_clock::now() - again < std::chrono::seconds(3));
}
#endif

namespace {

// What ffprobe says of a video's first video stream and its length (key=value lines), or "".
std::string probe(const fs::path& video, const fs::path& log) {
    const fs::path ffprobe = platform::find_on_path("ffprobe");
    if (ffprobe.empty()) return {};
    const std::vector<std::string> args = {"-v", "error", "-select_streams", "v:0", "-show_entries",
                                           "stream=width,height,r_frame_rate,nb_frames,pix_fmt,color_space,color_transfer,"
                                           "color_primaries,color_range:format=duration",
                                           "-of", "default=noprint_wrappers=1", path_to_utf8(video)};
    const platform::ProcessResult r = platform::run_process(ffprobe, args, log);
    if (!r.started || r.exit_code != 0) return {};
    std::ifstream in(log);
    return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

} // namespace

GIANT_TEST("export video with the real ffmpeg: frames piped (default) and from PNGs; size, rate, length and colour tags") {
    const fs::path ffmpeg = platform::find_on_path("ffmpeg");
    if (ffmpeg.empty()) {
        std::printf("  (no ffmpeg on PATH: not run here)\n");
        return;
    }
    Fixture f("realpipe");
    f.use_gpu(); // (the frames through the GPU readbacks, a frame behind)
    f.gpu_behind = true;
    f.exporter.find_ffmpeg = [ffmpeg] { return ffmpeg; };
    const world::EntityId id = f.entity({0, 0, 0});
    GIANT_CHECK(f.run("set_cutscene", simple_cut(id, 2.0)).ok);
    for (const char* frames : {"none", "png"}) {
        const std::string folder = std::string("real ") + frames;
        const auto began = std::chrono::steady_clock::now();
        const ai::CommandResult r =
            f.run("export_cutscene", {{"name", "walk"}, {"fps", 24}, {"width", 320}, {"height", 180}, {"folder", folder}, {"frames", frames}});
        GIANT_CHECK(r.ok);
        if (!r.ok) continue;
        f.run_out();
        const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - began).count();
        GIANT_CHECK(f.exporter.phase() == CutsceneExport::Phase::done && f.exporter.video() == CutsceneExport::Video::made);
        if (f.exporter.video() != CutsceneExport::Video::made) {
            std::printf("  phase %s, video %s: %s (taken %llu, waits %llu, held %u, fired %zu, written %llu)\n", CutsceneExport::to_string(f.exporter.phase()), CutsceneExport::to_string(f.exporter.video()),
                        f.exporter.last_error().c_str(), static_cast<unsigned long long>(f.exporter.taken()), static_cast<unsigned long long>(f.exporter.waits()), f.exporter.held(), f.cutscenes.fired().size(), static_cast<unsigned long long>(f.exporter.written()));
        }
        const fs::path mp4 = f.dir / folder / "walk.mp4";
        GIANT_CHECK(fs::exists(mp4) && !fs::exists(f.dir / folder / "walk.part.mp4"));
        GIANT_CHECK(fs::exists(f.dir / folder / "frame_000000.png") == (std::string(frames) == "png"));
        std::printf("  real ffmpeg, frames %s: 48 frames of 320 x 180 in %.2f s\n", frames, seconds);
        const std::string p = probe(mp4, f.dir / "probe.txt");
        if (p.empty()) {
            std::printf("  (no ffprobe: the video is not looked into)\n");
            continue;
        }
        for (const char* want : {"width=320", "height=180", "r_frame_rate=24/1", "nb_frames=48", "pix_fmt=yuv420p", "color_space=bt709",
                                 "color_transfer=iec61966-2-1", "color_primaries=bt709", "color_range=tv", "duration=2.0"}) {
            if (p.find(want) == std::string::npos) std::printf("  ffprobe lacks %s in:\n%s\n", want, p.c_str());
            GIANT_CHECK(p.find(want) != std::string::npos);
        }
    }
}

GIANT_TEST("timeline panel export: sizes typed are made even within bounds; Keep PNG frames sends frames png") {
    GIANT_CHECK(export_side(1921, k_export_widest) == 1920);
    GIANT_CHECK(export_side(1080, k_export_tallest) == 1080);
    GIANT_CHECK(export_side(3, k_export_widest) == k_export_least_side);
    GIANT_CHECK(export_side(99999, k_export_tallest) == k_export_tallest);
    GIANT_CHECK(export_side(-5, k_export_tallest) == k_export_least_side);
    TimelineExport e;
    GIANT_CHECK(!timeline_export_args("a", e).contains("frames"));
    e.png = true;
    GIANT_CHECK(timeline_export_args("a", e)["frames"] == "png");
}

GIANT_TEST("export preroll: the game steps 1/fps for its seconds with the cutscene held at from (nothing fired or captured), then as without") {
    Fixture f("preroll");
    const world::EntityId id = f.entity({0, 0, 0});
    GIANT_CHECK(f.run("set_cutscene", simple_cut(id)).ok);
    const Json plain = {{"name", "walk"}, {"fps", 30}, {"from", 0.5}, {"to", 1.5}, {"width", 32}, {"height", 32}, {"video", false}};
    GIANT_CHECK(f.run("export_cutscene", plain).ok);
    f.run_out();
    const std::vector<double> without = f.frames.times;
    const std::vector<std::string> ran_without = f.ran;
    GIANT_CHECK(without.size() == 30 && f.exporter.prerolled() == 0 && f.exporter.preroll_frames() == 0);
    f.ran.clear();
    f.ran_at.clear();

    Json args = plain;
    args["preroll"] = 1.5;
    const ai::CommandResult r = f.run("export_cutscene", args);
    GIANT_CHECK(r.ok);
    if (!r.ok) return;
    GIANT_CHECK(r.value["preroll"] == 1.5 && r.value["preroll_frames"] == 45 && r.value["prerolled"] == 0);
    const world::CameraPose at_from = world::sample_camera(f.state.scene.cutscenes[0].camera, 0.5);
    f.game_seconds = 0.0;
    // (Its first frame held, nothing stepped: whether the world at `from` is in is heard on it.)
    f.frame();
    GIANT_CHECK(f.exporter.prerolled() == 0 && f.exporter.world_waits() == 1 && f.game_seconds == 0.0);
    f.drawn_not_captured = 0;
    for (u64 i = 1; i <= 45; ++i) {
        f.frame();
        GIANT_CHECK(f.exporter.prerolled() == i && f.exporter.captured() == 0 && f.frames.times.empty());
        GIANT_CHECK(f.cutscenes.time() == 0.5 && f.ran.empty());                     // (held at from, nothing fired)
        GIANT_CHECK(near(f.state.camera.position.x, at_from.position.x, 1e-9));       // (its camera at from's pose)
        GIANT_CHECK(near(f.game_seconds, static_cast<double>(i) / 30.0, 1e-12));      // (the game a 1/30 s step a frame)
        if (i == 15) {
            const ExportProgress p = export_progress(f.exporter);
            GIANT_CHECK(std::string(p.words.data()) == "pre-roll: 15 of 45 steps" && near(p.done, 1.0 / 3.0, 1e-6));
        }
    }
    GIANT_CHECK(f.drawn_not_captured == 45); // (each drawn, none captured)
    {
        // (The panel's bar shows the pre-roll's steps until it is over.)
        const ExportProgress done_steps = export_progress(f.exporter);
        GIANT_CHECK(std::string(done_steps.words.data()).starts_with("frame "));
    }
    f.run_out();
    GIANT_CHECK(f.exporter.phase() == CutsceneExport::Phase::done);
    GIANT_CHECK(f.exporter.prerolled() == 45 && f.frames.times == without && f.ran == ran_without);
    const Json s = f.run("get_export_state").value;
    GIANT_CHECK(s["prerolled"] == 45 && s["preroll_frames"] == 45 && s["preroll"] == 1.5);

    // Out of range: refused (the command, and the exporter itself).
    for (const double bad : {-0.5, 10.5}) {
        Json a = plain;
        a["preroll"] = bad;
        GIANT_CHECK(!f.run("export_cutscene", a).ok);
    }
    ExportJob job;
    job.fps = 30;
    job.width = job.height = 32;
    job.preroll = std::nan("");
    GIANT_CHECK(f.exporter.start(job, f.frames).find("preroll") != std::string::npos);
}

GIANT_TEST("export preroll waits for the world at from: held (time 0, drawn, not captured, loading rates) while it is arriving, capped") {
    Fixture f("preroll_world");
    const world::EntityId id = f.entity({0, 0, 0});
    GIANT_CHECK(f.run("set_cutscene", simple_cut(id)).ok);
    const Json args = {{"name", "walk"}, {"fps", 30}, {"from", 0.5}, {"to", 0.6}, {"width", 32}, {"height", 32},
                       {"video", false}, {"preroll", 0.5}};
    f.arriving = true; // (the camera cut to `from`: the world there coming in)
    GIANT_CHECK(f.run("export_cutscene", args).ok);
    f.game_seconds = 0.0;
    for (u64 i = 1; i <= 20; ++i) {
        f.frame();
        GIANT_CHECK(f.exporter.prerolled() == 0 && f.exporter.world_waits() == i && f.game_seconds == 0.0);
        GIANT_CHECK(f.exporter.drawn_not_captured() && f.exporter.settled_last_frame() && f.cutscenes.time() == 0.5);
    }
    // In: the frame after hears it (hold_for_world's word is the frame before's), then the pre-roll steps.
    f.arriving = false;
    f.frame();
    GIANT_CHECK(f.exporter.prerolled() == 0 && f.exporter.world_waits() == 21);
    f.frame();
    GIANT_CHECK(f.exporter.prerolled() == 1 && near(f.game_seconds, 1.0 / 30.0, 1e-12) && f.exporter.world_waits() == 21);
    GIANT_CHECK(f.exporter.settled_last_frame()); // (sticky: the frame before was held)
    f.frame();
    GIANT_CHECK(f.exporter.prerolled() == 2 && !f.exporter.settled_last_frame()); // (pre-roll steps stream as ever)
    f.run_out();
    GIANT_CHECK(f.exporter.phase() == CutsceneExport::Phase::done && f.exporter.prerolled() == 15 && f.frames.times.size() == 3);

    // Arriving for good: the pre-roll goes on after k_export_most_world_waits frames.
    f.arriving = true;
    GIANT_CHECK(f.run("export_cutscene", args).ok);
    for (u32 i = 0; i < k_export_most_world_waits; ++i) f.frame();
    GIANT_CHECK(f.exporter.prerolled() == 0 && f.exporter.world_waits() == k_export_most_world_waits);
    f.frame();
    GIANT_CHECK(f.exporter.prerolled() == 1);
    f.arriving = false;
    f.run_out();
    GIANT_CHECK(f.exporter.phase() == CutsceneExport::Phase::done && f.exporter.prerolled() == 15);
}

GIANT_TEST("export settle: each frame drawn once after its step, then held while what is busy drops; stalls taken, stuck counted; settle false never waits") {
    Fixture f("settle");
    const world::EntityId id = f.entity({0, 0, 0});
    GIANT_CHECK(f.run("set_cutscene", simple_cut(id)).ok);
    const Json args = {{"name", "walk"}, {"fps", 30}, {"from", 0.0}, {"to", 0.2}, {"width", 32}, {"height", 32}, {"video", false}};
    GIANT_CHECK(f.run("export_cutscene", args).ok);
    // All in from the start: still drawn once, not captured, after each step (the renderer's counts
    // are then this view's), then taken.
    f.busy = 0;
    f.frames_until([&] { return f.exporter.settle_waits() >= 1; }); // (after its folder is readied on a worker)
    GIANT_CHECK(f.exporter.settle_waits() == 1 && f.exporter.captured() == 0 && f.exporter.drawn_not_captured());
    GIANT_CHECK(f.exporter.settled_last_frame());
    f.frame();
    GIANT_CHECK(f.exporter.captured() == 1 && f.exporter.settle_waits() == 1);
    f.frame(); // (stepped to frame 1)
    f.frame(); // (its first look: held)
    GIANT_CHECK(f.exporter.captured() == 1 && f.exporter.settle_waits() == 2);
    // Busy and dropping a little each loop frame: held until it is all in, never given up.
    f.busy = 30;
    u64 looks = 0;
    while (f.exporter.captured() == 1 && looks < 100) {
        f.frame();
        if (f.busy > 0) --f.busy;
        ++looks;
    }
    GIANT_CHECK(f.exporter.captured() == 2 && f.exporter.settle_gave_up() == 0 && f.exporter.settle_waits() == 2 + 30);
    // Busy and not dropping: taken once it has not dropped for k_export_settle_stall_frames (the
    // first look, then the one setting its least, then the stall).
    f.busy = 9;
    const u64 waits = f.exporter.settle_waits();
    f.frames_until([&] { return f.exporter.captured() >= 3; });
    GIANT_CHECK(f.exporter.settle_gave_up() == 1 && f.exporter.settle_stuck() == 0);
    GIANT_CHECK(f.exporter.settle_waits() == waits + 1 + k_export_settle_stall_frames);
    const Json s = f.run("get_export_state").value;
    GIANT_CHECK(s["settle"] == true && s["settle_gave_up"] == 1 && s["settle_stuck"] == 0);
    for (usize i = 0; i < f.frames.times.size(); ++i) GIANT_CHECK(f.frames.times[i] == static_cast<double>(i) / 30.0); // (exactly)

    // Over k_export_settle_stuck_frames frames in a row so: what is left is stuck, and frames after
    // settle only on what is more (one look, then taken).
    f.busy = 0;
    f.run_out();
    GIANT_CHECK(f.exporter.phase() == CutsceneExport::Phase::done && f.frames.times.size() == 6);
    const std::string folder = "stuck";
    Json longer = args;
    longer["to"] = 0.5;
    longer["folder"] = folder;
    GIANT_CHECK(f.run("export_cutscene", longer).ok);
    f.busy = 9;
    f.frames_until([&] { return f.exporter.captured() >= k_export_settle_stuck_frames; });
    GIANT_CHECK(f.exporter.settle_gave_up() == k_export_settle_stuck_frames && f.exporter.settle_stuck() == 9);
    const u64 stuck_waits = f.exporter.settle_waits();
    f.frames_until([&] { return f.exporter.captured() >= k_export_settle_stuck_frames + 1; });
    GIANT_CHECK(f.exporter.settle_waits() == stuck_waits + 1 && f.exporter.settle_gave_up() == k_export_settle_stuck_frames);
    // More than what is stuck: held for the rest while it drops; less: what is stuck lowered.
    f.busy = 14;
    const u64 before_more = f.exporter.settle_waits();
    const u64 captured = f.exporter.captured();
    looks = 0;
    while (f.exporter.captured() == captured && looks < 100) {
        f.frame();
        if (f.busy > 9) --f.busy;
        ++looks;
    }
    GIANT_CHECK(f.exporter.settle_waits() > before_more + 1 && f.exporter.settle_gave_up() == k_export_settle_stuck_frames);
    f.busy = 4;
    f.frames_until([&] { return f.exporter.captured() >= captured + 2; });
    GIANT_CHECK(f.exporter.settle_stuck() == 4);
    GIANT_CHECK(f.run("get_export_state").value["settle_stuck"] == 4);
    f.busy = 0;
    f.run_out();
    GIANT_CHECK(f.exporter.phase() == CutsceneExport::Phase::done);

    // Busy and dropping too slowly: taken at k_export_most_settle_waits.
    GIANT_CHECK(f.run("export_cutscene", args).ok);
    f.busy = 100000;
    const auto began = std::chrono::steady_clock::now();
    while (f.exporter.captured() == 0 && std::chrono::steady_clock::now() - began < std::chrono::seconds(10)) {
        f.frame(); // (its folder readied on a worker first)
        --f.busy;
        std::this_thread::sleep_for(std::chrono::microseconds(200));
    }
    GIANT_CHECK(f.exporter.captured() == 1 && f.exporter.settle_gave_up() == 1 && f.exporter.settle_waits() == k_export_most_settle_waits);
    f.busy = 0;
    f.run_out();

    // settle false: never asked, never waits.
    Json off = args;
    off["settle"] = false;
    f.settle_asks = 0;
    GIANT_CHECK(f.run("export_cutscene", off).ok);
    f.run_out();
    GIANT_CHECK(f.exporter.phase() == CutsceneExport::Phase::done && f.exporter.settle_waits() == 0 && f.settle_asks == 0);
    GIANT_CHECK(f.frames.times.size() == 6 && !f.exporter.settled_last_frame());
    // The panel sends both as asked (preroll when over 0, settle when off).
    TimelineExport e;
    GIANT_CHECK(!timeline_export_args("a", e).contains("preroll") && !timeline_export_args("a", e).contains("settle"));
    e.preroll = 2.5f;
    e.settle = false;
    const Json panel = timeline_export_args("a", e);
    GIANT_CHECK(panel["preroll"] == 2.5 && panel["settle"] == false);
}

GIANT_TEST("export settle stress: the check's main-thread cost a frame (the exporter's part, and a ground walk of 4096 tiles)") {
    Fixture f("settle_stress");
    const world::EntityId id = f.entity({0, 0, 0});
    GIANT_CHECK(f.run("set_cutscene", simple_cut(id, 20.0)).ok);
    // 600 frames, each after the first made to wait one loop frame (busy on the first look of a frame, then not).
    GIANT_CHECK(f.run("export_cutscene", {{"name", "walk"}, {"fps", 30}, {"width", 16}, {"height", 16}, {"video", false}}).ok);
    f.frames_until([&] { return f.exporter.captured() >= 1; }); // (its folder readied; frame 0 taken)
    using clock = std::chrono::steady_clock;
    double exporter_ms = 0.0;
    u64 looks = 0;
    u64 last_captured = f.exporter.captured();
    bool waited = false;
    while (f.exporter.taking_frames()) {
        const auto step = f.exporter.begin_frame(f.cutscenes);
        f.exporter.hold_for_world(false);
        if (f.exporter.captured() != last_captured) {
            last_captured = f.exporter.captured();
            waited = false;
        }
        const auto t0 = clock::now();
        if (f.exporter.settling()) {
            f.exporter.settle(waited ? 0 : 3);
            waited = true;
            ++looks;
        }
        exporter_ms += std::chrono::duration<double, std::milli>(clock::now() - t0).count();
        if (f.exporter.taking_frames()) f.cutscenes.advance(f.state.scene, f.exporter.preroll_frame() ? 0.0 : step.value_or(0.0));
        (void)f.cutscenes.run_fired(f.commands);
        f.draw();
        if (f.exporter.held() == CutsceneExport::k_frames_in_flight) std::this_thread::sleep_for(std::chrono::microseconds(50));
    }
    f.frame();
    f.exporter.finish();
    GIANT_CHECK(f.exporter.phase() == CutsceneExport::Phase::done && f.exporter.written() == 600);
    // (Each frame drawn once after its step, frame 0 too, then taken: the second look finds it all in.)
    GIANT_CHECK(f.exporter.settle_waits() == 600 && f.exporter.settle_gave_up() == 0);
    // The ground's part of what main asks (terrain tiles walked, as ViewJump's count): 64 x 64 tiles.
    world::Terrain t;
    t.set_samples(8);
    for (i32 z = 0; z < 64; ++z) {
        for (i32 x = 0; x < 64; ++x) t.set({x, z}, world::Terrain::Heights(64, 1.0f));
    }
    TerrainMeshes ground(nullptr);
    ground.finish(t);
    GIANT_CHECK(ground.stats().tiles == 4096);
    const auto w0 = clock::now();
    u64 sum = 0;
    for (int i = 0; i < 200; ++i) sum += ground.stats().building;
    const double walk_ms = std::chrono::duration<double, std::milli>(clock::now() - w0).count() / 200.0;
    GIANT_CHECK(sum == 0);
    std::printf("[stress] export settle: exporter %.5f ms a look (%llu looks), terrain stats over 4096 tiles %.4f ms a frame\n",
                exporter_ms / static_cast<double>(std::max<u64>(looks, 1)), static_cast<unsigned long long>(looks), walk_ms);
}
