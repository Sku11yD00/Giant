// Cutscene export (timeline piece 3): a cutscene rendered to disk at a fixed
// frame rate, the same whatever the editor's own frame rate is.
//
// export_cutscene plays the cutscene (from `from`, not skippable, the player
// held) and hands it here. From then on it is a state machine the main loop
// drives a frame at a time, never a loop that blocks one frame:
//
//   begin_frame   before the game's update: how far time moves this frame:
//                 on one frame exactly the next export frame's step (the
//                 cutscene by CutsceneState::advance, the game's seconds by
//                 as much), then 0 on the frames after until it is drawn
//                 (the workers still have every frame buffer, or the world
//                 is coming in round a camera cut: hold_for_world).
//   capturing     the frame is drawn for the export (without the panels).
//   frame_drawn   after it was drawn: its pixels read (ExportFrames) into a
//                 free buffer, handed to a worker that writes the PNG.
//
// At most k_frames_in_flight frames are held (read and not yet written), so
// memory is bounded: a frame waits (the game held still) until a worker
// frees a buffer; nothing is dropped. The main thread never encodes. The
// sound track (soundtrack_voices: the cutscene's sounds and lines, each
// heard from where the cutscene's camera is when it is made) is mixed on a
// worker into a 48 kHz stereo WAV, a second at a time. Once every frame and
// the sound are written, ffmpeg (found on PATH, run on a worker by its
// argument vector, never a shell) makes an H.264 .mp4 of them; without it the
// frames and the WAV are left (`ffmpeg` false). cancel() stops it all
// (ffmpeg killed), leaving what was written.
//
// The pure parts (frame times, file names, ffmpeg's arguments, folder and
// size checks, the sound mix) are free functions, tested headless; frames
// come through ExportFrames, which tests stand in for.
#pragma once

#include "giant/audio/mixer.h"
#include "giant/core/jobs.h"
#include "giant/core/math.h"
#include "giant/core/types.h"
#include "giant/world/cutscene.h"
#include "giant/world/scene.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace giant::editor {

class CutsceneState;

inline constexpr std::array<u32, 3> k_export_frame_rates = {24, 30, 60};
// Frame sizes (even: H.264's yuv420p halves both): as set_window_size's largest, 8K UHD.
inline constexpr u32 k_export_least_side = 16, k_export_widest = 7680, k_export_tallest = 4320;
// Frames a waiting export holds still for the world round a camera cut before it goes on anyway.
inline constexpr u32 k_export_most_world_waits = 600;

// The frames an export covers [from, to) at `fps`: one at from + i / fps for each i under it (at least one).
u64 export_frame_count(double from, double to, u32 fps);
// The cutscene's time at frame `i`.
double export_frame_time(double from, u32 fps, u64 i);
// "frame_000042.png" (six digits and more past a million; ffmpeg's pattern frame_%06d.png reads both).
std::string export_frame_name(u64 i);
// A cutscene's name made a file name's stem: letters, digits, - and _ kept, others '_' (empty: "cutscene").
std::string export_file_stem(std::string_view cutscene);
// What is wrong with an export folder as given (a path from the working folder: '/' between parts, no
// "." or "..", no drive, not the editor's own giant_cache, no '%': ffmpeg's frame pattern), or "".
std::string check_export_folder(std::string_view folder);
// What is wrong with a frame size, or "".
std::string check_export_size(u32 width, u32 height);
// ffmpeg's arguments (after its own name): the frames in `folder` at `fps` (`frames` of them) and with
// `sound` its sound.wav, into `video` as H.264 (yuv420p, crf 18) and AAC. Paths are absolute, each one
// argument (never parsed by a shell). Pure.
std::vector<std::string> ffmpeg_arguments(const std::filesystem::path& folder, u32 fps, u64 frames, bool sound,
                                          const std::filesystem::path& video);

// One sound of the track: `sound` from `start` seconds (after the export's first frame; may be
// negative: under way when it starts) at `rate`, `left` and `right` its gains.
struct SoundtrackVoice {
    std::shared_ptr<const audio::Sound> sound;
    double start = 0.0;
    float rate = 1.0f;
    float left = 0.0f, right = 0.0f;
};
// How the track's voices are worked out (main thread, at the start).
struct SoundtrackSource {
    // A sound by name (null: not loaded).
    std::function<std::shared_ptr<const audio::Sound>(const std::string& name)> sound;
    // How much an entity has grown (1: not grown; none: 1).
    std::function<float(world::EntityId)> size;
    float voice_pitch = -0.15f; // speak's (AudioState::voice_pitch)
    // Where the listener is when the cutscene has no camera keys (the view when it starts).
    DVec3 listener{};
    float listener_yaw = 0.0f;
};
// The cutscene's sound events within [from, to) as heard: each from its `at` or its entity's mouth
// (where the cutscene's track has the entity then, else where the scene has it; 1.55 m over its
// feet, times its height and growth), heard where the cutscene's camera is at that time: late by
// the distance over the speed of sound, quieter by it (audio::distance_gain), panned left to right
// by the camera's yaw; a line said louder and at the rate of the speaker's size (as speak). No
// echoes, walls or air filtering. Sorted by start. `missing`: events whose sound is not loaded.
std::vector<SoundtrackVoice> soundtrack_voices(const world::Cutscene& c, const world::Scene& scene, double from, double to,
                                               const SoundtrackSource& source, u32* missing = nullptr);
// Stereo frames [first, first + count) of the track into `out` (2 x count, interleaved; added to
// zeros). Each voice read at its rate between its samples (linear).
void mix_soundtrack(std::span<const SoundtrackVoice> voices, u64 first, u32 count, float* out);
// The whole track, `frames` long, written as a 16-bit 48 kHz stereo WAV a second at a time (never
// held whole). `stop` looked at between seconds. Empty: written; else why not.
std::string write_soundtrack(const std::filesystem::path& path, std::span<const SoundtrackVoice> voices, u64 frames,
                             const std::atomic<bool>* stop = nullptr);
inline constexpr const char* k_soundtrack_file = "sound.wav";

// Where an export's frames are drawn and read from (main: an image the size of the export drawn
// into instead of the window; tests: made up).
class ExportFrames {
public:
    virtual ~ExportFrames() = default;
    // The export starts: frames of `width` x `height` from now. False: none can be drawn.
    virtual bool begin(u32 width, u32 height) = 0;
    // The frame just drawn: its RGBA8 sRGB pixels, rows top down (width x height x 4), into
    // `pixels` (its storage may be kept). False: none.
    virtual bool read(std::vector<u8>& pixels) = 0;
    // The export's frames are all taken (or it stopped).
    virtual void end() = 0;
};

// What export_cutscene starts.
struct ExportJob {
    std::string cutscene;
    std::filesystem::path folder; // absolute, made
    std::string folder_shown;     // as given (from the working folder)
    u32 fps = 30;
    u32 width = 0, height = 0;
    double from = 0.0, to = 0.0;
    bool video = true;
    std::vector<SoundtrackVoice> voices;
    u32 sounds_missing = 0;
    u64 serial = 0; // the play of the cutscene it drives (CutsceneState::serial)
};

class CutsceneExport {
public:
    static constexpr u32 k_frames_in_flight = 3;
    static constexpr u32 k_workers = 2;

    enum class Phase : u8 { idle, frames, finishing, done, failed, cancelled };
    static const char* to_string(Phase phase);
    // ffmpeg: not looked for yet, not found, running, made the video, failed (or killed).
    enum class Video : u8 { not_yet, missing, running, made, failed, off };
    static const char* to_string(Video video);

    CutsceneExport();  // its workers made here, at start-up (none on first use)
    ~CutsceneExport(); // one under way is stopped, its workers finish
    CutsceneExport(const CutsceneExport&) = delete;
    CutsceneExport& operator=(const CutsceneExport&) = delete;

    // Starts `next`: `source` begun at its size, the sound track handed to a worker. The cutscene must
    // be playing as job.serial. Empty: started; else why not.
    std::string start(ExportJob next, ExportFrames& source);
    // Each frame, before the game's update (see the top). None: not taking frames (idle, or
    // finishing). The cutscene stopped by anything else (stop_cutscene, another scene): failed.
    // Once every frame is taken it stops the cutscene (the caller hands the view back).
    std::optional<double> begin_frame(CutsceneState& cutscenes);
    // Later in the frame, once it is known whether the world round the view is still coming in (a
    // camera cut: ViewJump): then this frame is not drawn for it (held still, up to
    // k_export_most_world_waits frames a frame).
    void hold_for_world(bool world_arriving);
    bool capturing() const { return m_capturing; }
    // After a capturing frame was drawn: read and handed over.
    void frame_drawn();
    // Stops it (ffmpeg killed; what was written stays) and the cutscene with it when it is still its own.
    void cancel(CutsceneState* cutscenes);
    // The workers' news taken: a failure, the frames and sound all written (ffmpeg started), the end.
    void poll();
    // Waits until the workers are done (tests, tools; a frame never waits).
    void finish();

    bool running() const { return m_phase == Phase::frames || m_phase == Phase::finishing; }
    bool taking_frames() const { return m_phase == Phase::frames; }
    Phase phase() const { return m_phase; }
    Video video() const { return m_video_state; }
    const ExportJob& job() const { return m_job; }
    u64 frames() const { return m_frames; }  // in all
    u64 taken() const { return m_taken; }    // read and handed over
    u64 written() const { return m_written.load(std::memory_order_acquire); }
    bool sound_written() const { return m_sound_done.load(std::memory_order_acquire); }
    u64 waits() const { return m_waits; }             // frames held still for a free buffer
    u64 world_waits() const { return m_world_waits; } // and for the world coming in
    u32 held() const; // buffers holding frames not yet written (k_frames_in_flight at most)
    usize held_bytes() const; // their pixels' storage
    const std::string& last_error() const { return m_error_shown; }
    std::filesystem::path video_path() const;
    // The time the renderer eases over on a frame drawn for it (auto exposure): a frame's.
    float frame_seconds() const { return 1.0f / static_cast<float>(std::max<u32>(m_job.fps, 1)); }

    // Where ffmpeg is (none set: looked for on PATH, on a worker). Tests stand another in. Not
    // changed while one runs.
    std::function<std::filesystem::path()> find_ffmpeg;

private:
    void worker_failed(std::string why); // (any thread) the first failure kept, everything stopped
    void end_frames();

    struct Slot {
        std::vector<u8> pixels;
        std::atomic<bool> busy{false};
    };
    std::array<Slot, k_frames_in_flight> m_slots;
    ExportJob m_job;
    ExportFrames* m_source = nullptr;
    Phase m_phase = Phase::idle;
    Video m_video_state = Video::not_yet;
    u64 m_frames = 0, m_taken = 0, m_waits = 0, m_world_waits = 0;
    u32 m_world_waited = 0; // this frame's
    bool m_stepped = true;   // time is at frame m_taken's (it is drawn next)
    bool m_capturing = false;
    bool m_frames_ended = false;
    bool m_cancelled = false;
    bool m_video_submitted = false;
    std::atomic<u64> m_written{0};
    std::atomic<bool> m_sound_done{false};
    std::atomic<bool> m_stop{false};
    std::atomic<bool> m_video_done{false};
    std::atomic<u8> m_video_result{0}; // a Video, set by its job
    std::mutex m_error_mutex;
    std::string m_error;      // (m_error_mutex) the first failure a worker met
    std::string m_error_shown; // the main thread's copy
    std::atomic<bool> m_failed{false};
    WaitGroup m_work;  // frames and the sound
    WaitGroup m_video; // ffmpeg
    std::unique_ptr<JobSystem> m_jobs; // last: destroyed first (what is queued runs, stopped)
};

} // namespace giant::editor
