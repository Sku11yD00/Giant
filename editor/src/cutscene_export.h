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
//                 (the workers still have every frame buffer, the folder is
//                 being readied, the events of its step still run, or the
//                 world is coming in round a camera cut: hold_for_world;
//                 or, with `settle`, streaming near the camera is still
//                 busy: settle). A frame is only drawn at its time exactly:
//                 the cutscene moved by anything else fails it.
//                 With `preroll`, before frame 0: that many seconds of
//                 fixed 1/fps steps of the game alone (preroll_frame: the
//                 cutscene held at `from`, nothing fired, nothing captured;
//                 drawn into the export's image so what the renderer steps
//                 settles too), once the world at `from` is in (held, time
//                 0, while hold_for_world last said it is arriving; the
//                 first frame is held to find out).
//                 Settling, each frame is first drawn once not captured
//                 after its step (the renderer's counts are then this
//                 view's), and held while what comes in near the camera
//                 still drops; a frame where it stops dropping for
//                 k_export_settle_stall_frames is taken as it is, and after
//                 k_export_settle_stuck_frames such frames in a row what is
//                 left is taken as never coming (settle_stuck): frames after
//                 settle only on what is more. Settled frames have had more
//                 frames of the world-space light gathering over them than a
//                 game frame would (the voxel light, the probes): steadier,
//                 and their noise may differ from one frame to the next.
//   capturing     the frame is drawn for the export (without the panels).
//   frame_drawn   after it was drawn, before the frame ends: its pixels'
//                 copy into a GPU readback buffer recorded in the frame
//                 (ExportFrames::capture). Nothing waits for the GPU.
//   (each frame)  begin_frame's poll reads the frames whose GPU work is
//                 done (ExportFrames::read, never waiting), oldest first,
//                 each into a free buffer, handed to a worker: in frame
//                 order whatever the GPU's pace.
//
// So the game draws and steps the frames after one while its readback is
// in flight: at most k_readbacks_in_flight captured and not yet read (a
// frame waits, the game held still, while that many are), and at most
// k_frames_in_flight held (read and not yet written): a readback waits on
// the GPU side until a worker frees a buffer. Memory is bounded; nothing is
// dropped. Once every frame is captured the cutscene stops (the view handed
// back) and the readbacks still in flight are read on the frames after,
// then the image and the readback buffers given back (ExportFrames::end;
// cancelled or failed, at once: the device frees them once the GPU is done
// with them). The main thread never encodes. The
// sound track (soundtrack_voices: the cutscene's sounds and lines, each
// heard from where the cutscene's camera is when it is made, softly limited
// below full scale) is mixed on a worker into a 48 kHz stereo WAV, a second
// at a time.
//
// Two ways to the video (`png`):
//   piped (default with ffmpeg)  the sound is mixed first, then ffmpeg (found
//                 on PATH, run by its argument vector, never a shell) is fed
//                 each frame's RGB pixels through its input as it is drawn:
//                 no PNG made or read, little disk.
//   png           each frame a PNG (RGB) on one of two workers; once every
//                 frame and the sound are written, ffmpeg (when there is one)
//                 makes the video of them. Without ffmpeg the frames and the
//                 WAV are left.
// ffmpeg writes <name>.part.mp4, renamed <name>.mp4 once it succeeded (gone
// when it failed or was cancelled). cancel() stops it all (ffmpeg killed),
// leaving what was written.
//
// Files: the folder must be new, empty or one an export made (it holds
// k_export_marker); old frames in it are cleared first. Nothing is written
// through a link at a file's path.
//
// The pure parts (frame times, file names, ffmpeg's arguments, folder, size
// and disk checks, the sound mix) are free functions, tested headless;
// frames come through ExportFrames, which tests stand in for.
#pragma once

#include "giant/audio/mixer.h"
#include "giant/core/jobs.h"
#include "giant/core/math.h"
#include "giant/core/types.h"
#include "giant/platform/process.h"
#include "giant/rhi/rhi.h"
#include "giant/world/cutscene.h"
#include "giant/world/scene.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <condition_variable>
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
// Seconds of pre-roll before frame 0 at most (ExportJob::preroll).
inline constexpr double k_export_most_preroll = 10.0;
// Loop frames an export frame is held still at most while streaming near the camera is busy (settle).
inline constexpr u32 k_export_most_settle_waits = 120;
// Loop frames without what is busy dropping after which a frame settles no longer (taken as it is).
inline constexpr u32 k_export_settle_stall_frames = 8;
// Frames in a row taken still busy after which what is left counts as stuck (never settled on).
inline constexpr u32 k_export_settle_stuck_frames = 3;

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
// A frame file's name as export_frame_name makes them ("frame_" six digits or more ".png").
bool is_export_frame_name(std::string_view name);
// The file an export writes into its folder first: the folder is one an export made (and may write
// over), not someone's other files.
inline constexpr const char* k_export_marker = ".giant_export";
// Readies `folder` (absolute, made) for an export: new or empty (then marked), or marked already.
// Empty: ready; else why not (it holds other files, or the marker is a link).
std::string claim_export_folder(const std::filesystem::path& folder);
// The old frame files in a marked folder removed (links at their names left: not written through
// later). How many.
u64 clear_export_frames(const std::filesystem::path& folder);
// What is wrong with writing `path`: a link (or reparse point) there, written through, could write
// elsewhere. Empty: nothing.
std::string link_at(const std::filesystem::path& path);
// Bytes an export leaves on the disk, about: PNG frames (half the RGB bytes), the video (a tenth of
// a byte a pixel a frame: crf 18 is far less) and the sound.
u64 export_bytes_needed(u32 width, u32 height, u64 frames, u32 fps, bool png, bool video);
// Kept free on the disk past that.
inline constexpr u64 k_export_spare_bytes = u64{256} << 20;

struct ExportJob;
// ffmpeg's arguments (after its own name) for `job`'s `frames` frames, with `sound` its sound.wav,
// into `video` as H.264 (yuv420p, crf 18, BT.709 tagged: matrix, primaries, sRGB's transfer, limited
// range) and AAC. The frames: raw RGB through its input (job.png false) or job.folder's PNGs. Paths are
// absolute, each one argument (never parsed by a shell). Pure.
std::vector<std::string> ffmpeg_arguments(const ExportJob& job, u64 frames, bool sound, const std::filesystem::path& video);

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
// A sample past the limiter: as it is up to -1 dBFS, above it bent smoothly (tanh) towards full
// scale, never past it: a loud mix rounds off instead of clipping hard.
float soft_limit(float x);
inline constexpr float k_soft_limit_knee = 0.891251f; // -1 dBFS
// The whole track, `frames` long, written as a 16-bit 48 kHz stereo WAV a second at a time (never
// held whole), each sample through soft_limit. `stop` looked at between seconds. Not through a
// link at `path`. Empty: written; else why not.
std::string write_soundtrack(const std::filesystem::path& path, std::span<const SoundtrackVoice> voices, u64 frames,
                             const std::atomic<bool>* stop = nullptr);
inline constexpr const char* k_soundtrack_file = "sound.wav";

// Frames an export holds captured on the GPU and not yet read back (CutsceneExport waits for one
// to be read before it captures past them).
inline constexpr u32 k_export_readbacks = 3;

// Where an export's frames are drawn and read from (main: GpuExportFrames; tests: that on the null
// device, or made up).
class ExportFrames {
public:
    enum class Read : u8 { ready, pending, failed };
    virtual ~ExportFrames() = default;
    // The export starts: frames of `width` x `height` from now. False: none can be drawn.
    virtual bool begin(u32 width, u32 height) = 0;
    // The frame being drawn (its scene recorded, the frame not yet ended): its pixels' copy started,
    // read later (k_export_readbacks at most in flight). False: it could not be.
    virtual bool capture() = 0;
    // The oldest frame captured and not yet read: its RGBA8 sRGB pixels, rows top down (width x
    // height x 4), into `pixels` (its storage kept from frame to frame: no allocation once it is
    // large enough) once the GPU is done with it: ready. pending: not yet (`pixels` left); never
    // waits, unless `wait` (the export's end in tests and tools, never a game frame). failed: none.
    virtual Read read(std::vector<u8>& pixels, bool wait) = 0;
    // The export's frames are all read (or it stopped: those in flight dropped).
    virtual void end() = 0;
};

// The editor's frames: an image of the export's size the scene is drawn into (instead of the
// window), and k_export_readbacks GPU readback buffers its frames are copied into in the frame that
// drew them (rhi::TextureReadbacks), read on a later frame once the GPU finished it: no wait for
// the GPU. Both made when the export starts, given back when it ends (the device frees the buffers
// once the GPU is done with them, so a cancel with copies in flight is safe).
class GpuExportFrames final : public ExportFrames {
public:
    explicit GpuExportFrames(rhi::Device& device) : m_device(device) {}
    ~GpuExportFrames() override { end(); }
    GpuExportFrames(const GpuExportFrames&) = delete;
    GpuExportFrames& operator=(const GpuExportFrames&) = delete;

    bool begin(u32 width, u32 height) override;
    bool capture() override;
    Read read(std::vector<u8>& pixels, bool wait) override;
    void end() override;

    rhi::TextureHandle target() const { return m_target; } // (invalid: no export)
    u32 in_flight() const { return m_readbacks.in_flight(); }
    u64 readback_bytes() const { return m_readbacks.bytes(); }
    // The frame being recorded, set round CutsceneExport::frame_drawn (capture records into it).
    rhi::CommandList* list = nullptr;

private:
    rhi::Device& m_device;
    rhi::TextureHandle m_target;
    rhi::TextureReadbacks m_readbacks;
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
    // Each frame kept as a PNG (else piped to ffmpeg, none kept: needs `ffmpeg` and `video`).
    bool png = true;
    std::filesystem::path ffmpeg; // found when it started (empty: none, or video off)
    float supersampling = 1.0f;   // the renderer's while it takes frames (RenderSettings::supersampling)
    // Seconds the game runs at fixed 1/fps steps before frame 0, the cutscene held at `from` (0 to
    // k_export_most_preroll): cloth, hair, particles, physics and water come to rest. Nothing captured.
    double preroll = 0.0;
    // Each frame held (time 0) while streaming near the camera is still busy (settle), at most
    // k_export_most_settle_waits loop frames a frame.
    bool settle = true;
    std::vector<SoundtrackVoice> voices;
    u32 sounds_missing = 0;
    u64 serial = 0; // the play of the cutscene it drives (CutsceneState::serial)
};

class CutsceneExport {
public:
    static constexpr u32 k_frames_in_flight = 3; // read back, not yet written (CPU buffers)
    static constexpr u32 k_readbacks_in_flight = k_export_readbacks; // captured, not yet read (GPU buffers)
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
    // k_export_most_world_waits frames a frame). Call every frame: its word is kept for the next
    // begin_frame, which holds the pre-roll while the world at `from` is arriving.
    void hold_for_world(bool world_arriving);
    // Settling: this frame would be drawn for it and the job settles: the caller works out how busy
    // the streaming near the camera is (settle's `busy`). Asked only then (a walk over the tiles).
    bool settling() const { return m_capturing && m_job.settle; }
    // After hold_for_world: `busy` (what is still coming in near the camera: tiles, plants, voxel
    // bricks and their light, textures changing; 0 when all is in) holds the frame still, drawn but
    // not captured: always once after its step (the renderer's counts were the view before's), then
    // while busy is above what is stuck (settle_stuck) and still drops, up to
    // k_export_most_settle_waits loop frames a frame; a frame where it has not dropped for
    // k_export_settle_stall_frames, or past the cap, is taken as it is (counted: settle_gave_up).
    // After k_export_settle_stuck_frames such frames in a row, what is left is stuck.
    void settle(u64 busy);
    // The frame before (or this one, so far) was held settling or for the world before the
    // pre-roll: the world streams at loading rates (no one sees these frames).
    bool settled_last_frame() const { return m_held_now || m_held_last; }
    bool capturing() const { return m_capturing; }
    // This frame is a pre-roll's: the game steps by begin_frame's seconds, the cutscene by none.
    bool preroll_frame() const { return m_preroll_frame; }
    // The scene is drawn into the export's image this frame though it is not captured (a pre-roll or
    // settle frame: what the renderer streams and steps goes on as it will in the frames taken).
    bool drawn_not_captured() const { return m_drawn_not_captured; }
    // After a capturing frame was drawn, before the frame ends: its readback started (read and
    // handed over on a later frame).
    void frame_drawn();
    // Stops it (ffmpeg killed; what was written stays) and the cutscene with it when it is still its own.
    void cancel(CutsceneState* cutscenes);
    // (While taking frames) fails it for `why` (something changed its cutscene: an undo or redo of
    // it), stopped as cancel stops it.
    void fail(std::string why, CutsceneState* cutscenes);
    // The frames the GPU is done with read and handed over (in order, as buffers are free); the
    // workers' news taken: a failure, the frames and sound all written (ffmpeg started), the end.
    void poll();
    // Waits until the readbacks are read and the workers are done (tests, tools; a frame never waits).
    void finish();

    bool running() const { return m_phase == Phase::frames || m_phase == Phase::finishing; }
    bool taking_frames() const { return m_phase == Phase::frames; }
    Phase phase() const { return m_phase; }
    Video video() const { return m_video_state; }
    const ExportJob& job() const { return m_job; }
    u64 frames() const { return m_frames; }     // in all
    u64 captured() const { return m_captured; } // drawn and their readback started
    u64 taken() const { return m_taken; }       // read back and handed over
    // Captured and not yet read (k_readbacks_in_flight at most); 0 once the frames ended or it
    // stopped (those still in flight are dropped).
    u32 readbacks_in_flight() const {
        if (m_frames_ended || m_stop.load(std::memory_order_acquire)) return 0;
        return static_cast<u32>(m_captured - m_taken);
    }
    u64 written() const { return m_written.load(std::memory_order_acquire); }
    bool sound_written() const { return m_sound_done.load(std::memory_order_acquire); }
    u64 waits() const { return m_waits; }             // frames held still for a free readback or worker (or while the folder is readied)
    u64 world_waits() const { return m_world_waits; } // and for the world coming in
    u64 settle_waits() const { return m_settle_waits; }     // and for streaming near the camera (settle)
    u64 settle_gave_up() const { return m_settle_gave_up; } // frames taken still busy (stalled, or past the cap)
    u64 settle_stuck() const { return m_settle_stuck; }     // busy taken as never coming (0: none); frames settle on more
    u64 preroll_frames() const { return m_preroll_frames; } // the pre-roll's steps in all
    u64 prerolled() const { return m_prerolled; }           // and those taken
    u32 held() const; // buffers holding frames not yet written (k_frames_in_flight at most)
    usize held_bytes() const; // their pixels' storage
    const std::string& last_error() const { return m_error_shown; }
    std::filesystem::path video_path() const;
    std::filesystem::path video_part_path() const; // where ffmpeg writes it until it succeeded
    // The time the renderer eases over on a frame drawn for it (auto exposure): a frame's.
    float frame_seconds() const { return 1.0f / static_cast<float>(std::max<u32>(m_job.fps, 1)); }

    // Where ffmpeg is: find_ffmpeg, or looked for on PATH (a few file checks; export_cutscene asks
    // once as it starts). Tests stand another in.
    std::function<std::filesystem::path()> find_ffmpeg;
    std::filesystem::path ffmpeg() const;

private:
    void worker_failed(std::string why); // (any thread) the first failure kept, everything stopped
    // (Any thread) `m_stop` set, the feeder woken and the ffmpeg it feeds killed (a write it no
    // longer reads ends).
    void stop_workers();
    // (Main) the frames ended: the cutscene stopped when still its own.
    void stop_frames(CutsceneState* cutscenes);
    void end_frames();
    // (Main) the frames whose readback is done read into free buffers, oldest first, and handed over
    // (`wait`: waiting for the GPU: finish only).
    void collect(bool wait);
    // (Main) frame m_taken's pixels in `slot` handed to the workers.
    void hand_over(u32 slot);
    // (Main) once the frames are ended and every readback read (or it stopped): the source's end.
    void release_source();
    // (A worker) `body` run; anything it throws is the export's failure, not the editor's end.
    void guarded(const char* what, const std::function<void()>& body);
    // (A worker) the folder readied: old frames cleared, then captures may start.
    void prepare();
    // (A worker) the frames piped to ffmpeg as they come, after the sound.
    void feed_ffmpeg();
    // (A worker) ffmpeg's end: the .part.mp4 renamed (all well) or removed.
    Video video_ended(const platform::ProcessResult& r, bool complete);
    void free_slot(u32 slot);

    struct Slot {
        std::vector<u8> pixels;
        std::atomic<bool> busy{false};
    };
    std::array<Slot, k_frames_in_flight> m_slots;
    ExportJob m_job;
    ExportFrames* m_source = nullptr;
    Phase m_phase = Phase::idle;
    Video m_video_state = Video::not_yet;
    u64 m_frames = 0, m_captured = 0, m_taken = 0, m_waits = 0, m_world_waits = 0;
    u64 m_settle_waits = 0, m_settle_gave_up = 0, m_preroll_frames = 0, m_prerolled = 0;
    u32 m_world_waited = 0; // this frame's
    u32 m_settled = 0;      // this frame's settle waits
    u64 m_settle_least = 0; // this frame's least busy (above settle_stuck) seen
    u32 m_settle_flat = 0;  // loop frames since it last dropped
    u32 m_settle_stalls = 0; // frames in a row taken still busy
    u64 m_settle_stuck = 0;
    bool m_world_arriving = true; // hold_for_world's last word (true until it is said)
    bool m_held_now = false, m_held_last = false; // settled_last_frame
    bool m_preroll_frame = false;
    bool m_drawn_not_captured = false;
    bool m_stepped = true;   // time is at frame m_captured's (it is drawn next)
    bool m_capturing = false;
    bool m_frames_ended = false; // the source ended (every readback read, or stopped)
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
    std::atomic<bool> m_prepared{false}; // the folder readied (old frames cleared)
    std::mutex m_feed_mutex;             // a frame handed over or freed, stopped: the feeder woken
    std::condition_variable m_feed;
    std::mutex m_ffmpeg_mutex;               // (any thread) the ffmpeg fed frames, while it runs
    platform::Process* m_ffmpeg = nullptr;   // (m_ffmpeg_mutex) feed_ffmpeg's: killed by stop_workers
    WaitGroup m_work;  // frames and the sound
    WaitGroup m_video; // ffmpeg
    std::unique_ptr<JobSystem> m_jobs; // last: destroyed first (what is queued runs, stopped)
};

} // namespace giant::editor
